#include "engine.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unistd.h>

#include "../core/clock.h"
#include "../core/logevent.h"
#include "../lib/chglog.h"
#include "../lib/ident.h"
#include "../lib/util.h"

namespace fd {

SyncEngine::SyncEngine(SyncEngineOptions o) : o_(std::move(o)), path_(o_.dir + "/group")
{
    o_.pump.dir = o_.dir;
    o_.pump.time = [i = o_.ident] {
        SyncTime t;
        t.wall = i->reading().ms;
        t.highest = i->hlc();
        return t;
    };
    o_.pump.work = [this](int64_t now) { pass(now); };
    o_.pump.wake = nullptr;
    pump_ = std::make_unique<SyncPump>(o_.pump);
}

SyncEngine::~SyncEngine() { stop(); }

bool SyncEngine::start(std::string& err)
{
    stopping_ = false;
    return pump_->start(err);
}

void SyncEngine::stop()
{
    stopping_ = true;
    pump_->stop();
}

void SyncEngine::order(SyncOrder c)
{
    {
        std::lock_guard<std::mutex> l(mu_);
        orders_.push_back(std::move(c));
    }
    pump_->nudge();
}

SyncView SyncEngine::view() const
{
    std::lock_guard<std::mutex> l(mu_);
    return view_;
}

uint32_t SyncEngine::view_gen() const
{
    std::lock_guard<std::mutex> l(mu_);
    return view_gen_;
}

SyncEngine::Peer* SyncEngine::peer(const WebKey& key)
{
    for (Peer& p : peers_)
        if (p.key == key)
            return &p;
    return nullptr;
}

SyncEngine::Peer& SyncEngine::peer_made(const WebKey& key)
{
    if (Peer* p = peer(key))
        return *p;
    peers_.emplace_back();
    peers_.back().key = key;
    return peers_.back();
}

void SyncEngine::refuse(SyncNo no)
{
    no_ = no;
    no_gen_++;
    dirty_ = true;
}

bool SyncEngine::stamp(uint64_t& out)
{
    Stamp s;
    if (!o_.ident->stamp(s)) {
        refuse(SyncNo::NoStamp);
        return false;
    }
    out = s.hlc;
    return true;
}

std::vector<uint64_t> SyncEngine::storages() const
{
    std::vector<uint64_t> v;
    if (!record_)
        return v;
    for (uint64_t id : {record_->own().card, record_->own().area})
        if (id)
            v.push_back(id);
    return v;
}

std::vector<SyncSource> SyncEngine::sources(const SyncSet& s) const
{
    std::vector<SyncSource> v;
    auto add = [&](SyncAt at, uint64_t id) {
        SyncSource x;
        x.at = at;
        x.walk = [this, id](LogKind kind, uint64_t after, bool first, const std::function<bool(const LogRec&)>& fn) {
            int rc = o_.log->scan_from(id, kind, after, first,
                                       [&](const LogRec& r) { return !stopping_ && fn(r); });
            return stopping_ ? -1 : rc;
        };
        v.push_back(std::move(x));
    };
    add(SyncAt::Own, 0);
    if (s.card)
        add(SyncAt::Card, s.card);
    if (s.area)
        add(SyncAt::Area, s.area);
    return v;
}

std::vector<SyncEngine::Mark> SyncEngine::marks() const
{
    std::vector<Mark> v;
    std::vector<uint64_t> ids = storages();
    ids.push_back(0);
    for (uint64_t id : ids) {
        LogInfo i;
        Mark m;
        if (o_.log->info(id, i)) {
            m.epoch = i.epoch;
            m.pos = i.pos;
            m.pend = i.pend_pos;
        }
        v.push_back(m);
    }
    return v;
}

std::string SyncEngine::name_of(uint64_t key) const
{
    std::string name;
    if (!key || stopping_)
        return name;
    for (uint64_t id : storages()) {
        int rc = o_.log->scan_from(id, LogKind::File, key - 1, false, [&](const LogRec& r) {
            LogEntry e;
            if (r.key == key && !r.tomb && log_parse(r.entry, e) && !(e.item.flags & kLogGone))
                name = e.item.name;
            return false;
        });
        if (rc < 0 || !name.empty())
            break;
    }
    return name;
}

bool SyncEngine::save()
{
    std::string b;
    dirty_ = true;
    if (!sync_group_bytes(record_->group(), b)) {
        refuse(SyncNo::GroupFull);
        return false;
    }
    crc_ = crc32(b.data(), b.size());
    crc_ += !crc_;
    unsaved_ = !record_->save(path_);
    if (unsaved_)
        fprintf(stderr, "funeos: sync group not written: %s\n", strerror(errno));
    return !unsaved_;
}

void SyncEngine::changed()
{
    (void)save();
    for (Peer& p : peers_) {
        reset(p);
        p.stuck = false;
    }
    put_members();
    serve();
}

void SyncEngine::reset(Peer& p)
{
    p.run.reset();
    p.mine = p.theirs = SyncCounts{};
    p.counted = p.told = false;
}

void SyncEngine::joined(const std::string& name, bool here)
{
    joined_++;
    joined_name_ = name;
    joined_here_ = here;
}

void SyncEngine::own_changed()
{
    SyncSet s = record_->own();
    uint64_t at = 0;
    if (!stamp(at))
        return;
    s.stamp = at;
    s.unit = o_.ident->unit();
    s.note(record_->group().knows(record_->me()), at);
    record_->set_own(s);
    changed();
}

void SyncEngine::first_set(uint64_t at)
{
    SyncSet s;
    s.stamp = at;
    s.unit = o_.ident->unit();
    s.card = o_.log->card();
    s.area = o_.log->area();
    for (uint64_t id : {(uint64_t)0, s.card, s.area})
        if ((!id || s.holds(id)) && !s.join(id, at))
            fprintf(stderr, "funeos: sync storage not joined\n");
    if (!s.exclude("kind:history"))
        fprintf(stderr, "funeos: sync exclusion not set\n");
    s.note(record_->group().knows(record_->me()), at);
    record_->set_own(s);
}

void SyncEngine::put_members()
{
    const SyncGroup& g = record_->group();
    for (const SyncMember& m : g.members) {
        if (m.key == record_->me())
            continue;
        SyncPeer p;
        p.key = m.key;
        p.unit = m.set.unit;
        p.name = m.name;
        p.board = m.board;
        pump_->put(p);
    }
    for (const SyncPeer& p : pump_->state().peers)
        if (!g.live(p.key))
            for (const SyncGone& x : g.left)
                if (x.key == p.key)
                    pump_->drop(p.key);
}

void SyncEngine::serve()
{
    SyncServe s = serve_;
    s.unit = o_.ident->unit();
    s.grouped = record_ && record_->self();
    if (s.grouped)
        s.group = record_->group().id;
    if (!s.unit || bad_)
        s.on = false;
    pump_->serve(s);
}

void SyncEngine::out()
{
    for (const SyncPeer& p : pump_->state().peers)
        pump_->drop(p.key);
    WebKey me = record_->me();
    record_ = std::make_unique<SyncRecord>(me);
    if (unlink(path_.c_str()) != 0 && errno != ENOENT)
        fprintf(stderr, "funeos: sync group not removed: %s\n", strerror(errno));
    peers_.clear();
    crc_ = 0;
    dirty_ = true;
    serve();
}

void SyncEngine::paired(const SyncEvent& e)
{
    SyncGroup theirs;
    bool has = !e.box.record.empty() && sync_group_parse(e.box.record, theirs);
    uint64_t at = 0;
    if (!record_->self()) {
        record_->start(e.group);
        for (const SyncPeer& p : pump_->state().peers)
            if (p.key != e.key && !(has && theirs.id == e.group && theirs.live(p.key)))
                pump_->drop(p.key);
    }
    uint64_t limit = sync_stamp_limit(o_.pump.time(), SyncTime{e.box.wall, e.box.highest});
    size_t refused = 0;
    if (has && theirs.id == e.group) {
        (void)o_.ident->see(Stamp{std::min(theirs.highest(), limit), e.box.unit});
        if (!record_->merge(theirs, limit, refused))
            fprintf(stderr, "funeos: sync group of %s not taken\n", e.ip.c_str());
    }
    std::string name = e.text, board;
    for (const SyncPeer& p : pump_->state().peers)
        if (p.key == e.key) {
            name = p.name;
            board = p.board;
        }
    if (!stamp(at))
        return;
    if (!record_->self()) {
        if (!record_->admit(record_->me(), serve_.name, serve_.board, at))
            refuse(SyncNo::GroupFull);
        first_set(at);
    }
    if (!record_->admit(e.key, name, board, at))
        refuse(SyncNo::GroupFull);
    joined(name, true);
    SyncPairView none;
    none.gen = pair_.gen + 1;
    pair_ = none;
    out_ = false;
    changed();
}

void SyncEngine::start_over()
{
    SyncTime t = o_.pump.time();
    if (!sync_time_ahead(t))
        return;
    if (!o_.ident->start_over()) {
        refuse(SyncNo::NoStamp);
        return;
    }
    scans_++;
    if (record_->self() &&
        record_->start_over(o_.ident->hlc(), [this](uint64_t& at) { return stamp(at); }))
        changed();
}

void SyncEngine::on_order(const SyncOrder& c, int64_t now)
{
    dirty_ = true;
    if (c.act == SyncAct::Serve) {
        serve_ = c.serve;
        serve();
        return;
    }
    if (c.act == SyncAct::Waits) {
        main_waits_ = c.text;
        return;
    }
    if (c.act == SyncAct::Pair) {
        SyncPairView v;
        v.out = true;
        v.ip = c.text;
        v.gen = pair_.gen + 1;
        pair_ = v;
        pump_->pair(c.text);
        return;
    }
    if (c.act == SyncAct::Remake) {
        SyncPumpState st = pump_->state();
        std::string why;
        if ((!bad_ && (st.ready || st.keys.empty())) || why_ == kSyncNewer || st.keys == kSyncNewer)
            return;
        if (SyncRecord(WebKey{}).load(path_, why) == SyncGot::newer) {
            why_ = kSyncNewer;
            bad_ = true;
            return;
        }
        record_.reset();
        peers_.clear();
        why_.clear();
        bad_ = false;
        wipe_ = true;
        pump_->remake();
        return;
    }
    if (!record_)
        return;
    if (c.act == SyncAct::StartOver) {
        start_over();
        return;
    }
    if (c.act == SyncAct::Answer) {
        SyncBox b;
        b.unit = o_.ident->unit();
        b.highest = o_.ident->hlc();
        if (record_->self() && !sync_group_bytes(record_->group(), b.record))
            return;
        if (pair_.id == c.pair && pair_.digits == c.digits)
            pair_.pressed = c.on;
        pump_->pair_answer(c.on, c.pair, c.digits, b);
        return;
    }
    if (!record_->self())
        return;
    SyncSet s = record_->own();
    uint64_t at = 0;
    switch (c.act) {
    case SyncAct::Mode:
        if (stamp(at)) {
            record_->set_mode(c.mode, c.mode == SyncMode::Primary ? record_->me() : WebKey{}, at);
            own_changed();
        }
        break;
    case SyncAct::Removes:
        s.removes = c.on;
        record_->set_own(s);
        own_changed();
        break;
    case SyncAct::Exclude:
        if (s.exclude(c.text)) {
            record_->set_own(s);
            own_changed();
        } else {
            refuse(SyncNo::OutsFull);
        }
        break;
    case SyncAct::Lift:
        if (!stamp(at))
            break;
        if (s.lift(c.text, at)) {
            record_->set_own(s);
            own_changed();
        } else {
            refuse(SyncNo::OutsFull);
        }
        break;
    case SyncAct::ClearLifted:
        if (stamp(at)) {
            s.clear_lifted(at);
            record_->set_own(s);
            own_changed();
        }
        break;
    case SyncAct::Card:
        if (c.storage && !stamp(at))
            break;
        if (c.storage && !s.join(c.storage, at)) {
            refuse(SyncNo::CardsFull);
            break;
        }
        s.card = c.storage;
        record_->set_own(s);
        own_changed();
        break;
    case SyncAct::OtherCards: {
        std::vector<SyncSince> all = s.since;
        for (const SyncSince& x : all)
            if (x.storage && !s.holds(x.storage))
                s.leave(x.storage);
        record_->set_own(s);
        own_changed();
        break;
    }
    case SyncAct::Forget:
        if (stamp(at) && record_->remove(c.key, at)) {
            (void)save();
            for (Peer& p : peers_)
                if (p.link)
                    send_group(p);
            changed();
        }
        break;
    case SyncAct::Leave:
        if (stamp(at) && record_->remove(record_->me(), at)) {
            (void)save();
            for (Peer& p : peers_)
                if (p.link)
                    send_group(p);
            out();
        }
        break;
    case SyncAct::Now:
        marks_ = marks();
        quiet_ = now;
        for (Peer& p : peers_) {
            p.stuck = false;
            p.skip = p.rest = 0;
            reset(p);
        }
        break;
    default:
        break;
    }
}

void SyncEngine::on_event(const SyncEvent& e, int64_t now)
{
    dirty_ = dirty_ || e.what != SyncNote::Frame;
    switch (e.what) {
    case SyncNote::Paired:
        if (record_)
            paired(e);
        break;
    case SyncNote::Digits:
        pair_.open = true;
        pair_.out = e.told;
        pair_.pressed = false;
        pair_.digits = e.digits;
        pair_.id = e.link;
        pair_.name = e.text;
        pair_.ip = e.ip;
        pair_.end = SyncPairEnd::None;
        pair_.time = SyncTime{};
        pair_.gen++;
        break;
    case SyncNote::PairEnd:
        pair_.open = pair_.out = pair_.pressed = false;
        pair_.end = e.end;
        pair_.ip = e.ip;
        if (!e.text.empty())
            pair_.name = e.text;
        pair_.time = SyncTime{e.box.wall, e.box.highest};
        pair_.gen++;
        break;
    case SyncNote::Up: {
        Peer& p = peer_made(e.key);
        WebKey key = p.key;
        bool stuck = p.stuck;
        p = Peer{};
        p.key = key;
        p.stuck = stuck;
        p.link = e.link;
        p.phase = SyncPhase::Meeting;
        p.last = now;
        break;
    }
    case SyncNote::Down:
        if (Peer* p = peer(e.key))
            if (p->link == e.link) {
                p->link = 0;
                p->wanted = false;
                p->record.clear();
                reset(*p);
                p->phase = SyncPhase::Away;
                p->last = now;
            }
        break;
    case SyncNote::Stranger:
        peer_made(e.key).stranger = true;
        break;
    case SyncNote::Newer:
        peer_made(e.key).newer = true;
        break;
    case SyncNote::Frame:
        if (Peer* p = peer(e.key))
            if (p->link == e.link)
                on_frame(*p, e.frame, now);
        break;
    default:
        break;
    }
}

bool SyncEngine::sent(Peer& p, const std::vector<uint8_t>& frame)
{
    if (pump_->send(p.link, frame))
        return true;
    fail(p, "not sent");
    return false;
}

void SyncEngine::fail(Peer& p, const char* why)
{
    fprintf(stderr, "funeos: sync with %s ended, %s\n", SyncKeys::ctr_name(p.key).c_str(), why);
    reset(p);
    p.wanted = false;
    p.record.clear();
    p.phase = SyncPhase::Failed;
    if (p.link)
        pump_->close(p.link, SyncBye::End);
    p.link = 0;
    dirty_ = true;
}

void SyncEngine::on_frame(Peer& p, const LinkFrame& f, int64_t now)
{
    namespace m = proto::msg;
    if (f.type == m::SYNC_STATE) {
        SyncSay s;
        if (sync_say_parse(f, s))
            on_say(p, s, now);
        else
            fail(p, "bad state");
    } else if (f.type == m::SYNC_GROUP) {
        if (!sync_group_body(f, p.record))
            fail(p, "bad group");
    } else if (f.type == m::SYNC_LIST && f.flags & proto::flagReply) {
        on_list(p, f, now);
    } else if (f.type == m::SYNC_LIST) {
        p.want = f;
        p.wanted = true;
    } else if (f.type == m::SYNC_DONE) {
        uint32_t run = 0;
        SyncCounts n;
        if (!sync_done_parse(f, n, run)) {
            fail(p, "bad counts");
        } else if (p.run && run == p.run->id) {
            p.theirs = n;
            p.told = dirty_ = true;
            p.turn = now;
        }
    } else {
        fail(p, "a message out of the protocol");
    }
}

void SyncEngine::judge(Peer& p, int64_t now)
{
    SyncClash was = p.clash;
    SyncTime t = p.say.time;
    if (t.wall >= 0)
        t.wall += now - p.time_at;
    p.clash = p.say.unit == o_.ident->unit() ? SyncClash::Apart : sync_clash(o_.pump.time(), t);
    if (was != SyncClash::None && p.clash == SyncClash::None)
        p.group_sent = 0;
    dirty_ = dirty_ || was != p.clash;
}

void SyncEngine::on_say(Peer& p, const SyncSay& s, int64_t now)
{
    bool newer = s.version > kSyncVersion;
    dirty_ = dirty_ || !p.heard || p.waits != s.waits || p.newer != newer;
    p.heard = true;
    p.say = s;
    p.time = s.time;
    p.waits = s.waits;
    p.newer = newer;
    p.time_at = now;
    judge(p, now);
    if (p.run && p.run->asked && p.run->asked != s.run) {
        p.phase = SyncPhase::Waiting;
        dirty_ = true;
        if (!p.run->mine) {
            reset(p);
            return;
        }
        p.run->asked = 0;
        p.run->waiting = false;
        p.run->theirs.reset();
        p.counted = p.told = false;
    }
}

void SyncEngine::on_record(Peer& p, const std::string& b, int64_t now)
{
    SyncGroup g;
    size_t refused = 0;
    if (p.heard)
        judge(p, now);
    if (!p.heard || p.clash != SyncClash::None || !record_ || !record_->self() ||
        !record_->group().live(p.key))
        return;
    if (!sync_group_parse(b, g) || g.id != record_->group().id) {
        fail(p, "a group that does not read");
        return;
    }
    uint64_t limit = sync_stamp_limit(o_.pump.time(), p.time);
    if (!o_.ident->see(Stamp{std::min(g.highest(), limit), p.say.unit})) {
        fail(p, "no stamp");
        return;
    }
    uint32_t was = crc_;
    SyncGroup old = record_->group();
    if (!record_->merge(g, limit, refused)) {
        fail(p, "a group with no room");
        return;
    }
    if (refused)
        fprintf(stderr, "funeos: sync group of %s: %zu stamps ahead left out\n", SyncKeys::ctr_name(p.key).c_str(),
                refused);
    if (!record_->self()) {
        out_ = true;
        out();
        return;
    }
    if (record_->stale())
        own_changed();
    std::string bytes;
    if (sync_group_bytes(record_->group(), bytes) && crc32(bytes.data(), bytes.size()) != was)
        changed();
    if (record_->group().mode != old.mode || record_->group().primary != old.primary)
        mode_gen_++;
    for (const SyncMember& m : record_->group().members)
        if (!old.live(m.key))
            joined(m.name, false);
}

void SyncEngine::send_group(Peer& p)
{
    std::string b;
    if (!sync_group_bytes(record_->group(), b))
        return;
    p.group_sent = crc_;
    (void)sent(p, sync_group_frame(b, ++p.seq));
}

void SyncEngine::say(Peer& p)
{
    SyncSay s;
    s.time = o_.pump.time();
    s.unit = o_.ident->unit();
    s.crc = crc_;
    s.songs = o_.songs ? o_.songs() : 0;
    s.whole = whole_;
    s.full = full_;
    s.waits = waits_.empty() && p.stuck ? "failed" : waits_;
    s.kinds = kSyncKindsAll;
    if (!record_->own().card)
        s.kinds &= (uint16_t)~(sync_bit(LogKind::Artist) | sync_bit(LogKind::Source) | sync_bit(LogKind::ArtBlock));
    if (p.run) {
        s.run = p.run->id;
        s.summed = true;
        s.sums = p.run->sums;
    }
    uint64_t v[] = {s.unit, s.crc, s.songs, s.run, (uint64_t)s.whole << 1 | s.full, s.kinds, hash64(s.waits)};
    uint64_t sig = hash64(std::string_view((const char*)v, sizeof v));
    sig += !sig;
    bool timed = s.time.wall >= 0;
    int64_t off = timed ? s.time.wall - clock_ms(CLOCK_MONOTONIC) : 0;
    if (sig == p.said && timed == p.timed && std::abs(off - p.off) < kSyncWallMs)
        return;
    p.said = sig;
    p.timed = timed;
    p.off = off;
    (void)sent(p, sync_say_frame(s, ++p.seq));
}

bool SyncEngine::make_run(Peer& p)
{
    const SyncGroup& g = record_->group();
    const SyncMember *me = record_->self(), *other = g.live(p.key);
    if (!me || !other) {
        fail(p, "no member any more");
        return false;
    }
    auto r = std::make_unique<Run>();
    r->group = g;
    r->me = *me;
    r->peer = *other;
    r->kinds = p.say.kinds;
    if (!r->me.set.card)
        r->kinds &= (uint16_t)~(sync_bit(LogKind::Artist) | sync_bit(LogKind::Source) | sync_bit(LogKind::ArtBlock));
    r->marks = marks();
    r->id = ++runs_;
    r->mine = std::make_unique<SyncTable>(r->group, r->me, r->peer, r->kinds);
    if (r->mine->load(sources(r->me.set)) != 1) {
        fprintf(stderr, "funeos: sync with %s waits, %s\n", SyncKeys::ctr_name(p.key).c_str(),
                r->mine->why().empty() ? "the change log does not read" : r->mine->why().c_str());
        p.stuck = !stopping_;
        return false;
    }
    r->mine->sums(r->sums);
    p.run = std::move(r);
    return true;
}

void SyncEngine::ask(Peer& p, const SyncCursor& from)
{
    SyncWant w;
    w.run = p.run->asked;
    w.groups = p.run->differ;
    w.from = from;
    p.run->want = ++p.seq;
    p.run->waiting = true;
    (void)sent(p, sync_want_frame(w, p.seq));
}

void SyncEngine::on_want(Peer& p, const LinkFrame& f, int64_t now)
{
    SyncWant w;
    if (!sync_want_parse(f, w)) {
        fail(p, "bad request");
        return;
    }
    if (!runs(p) || !p.run || !p.run->mine || p.run->id != w.run || !(marks() == p.run->marks)) {
        if (p.run && !p.run->mine)
            reset(p);
        (void)sent(p, sync_list_stale(w.run, f.seq));
        return;
    }
    std::string out;
    SyncCursor at = w.from;
    int rc = sync_list_walk(sources(p.run->me.set), *p.run->mine, w.groups, p.run->kinds, at, out);
    p.turn = now;
    if (rc < 0) {
        reset(p);
        (void)sent(p, sync_list_stale(w.run, f.seq));
        return;
    }
    (void)sent(p, sync_list_frame(w.run, out, rc ? &at : nullptr, f.seq));
}

void SyncEngine::on_list(Peer& p, const LinkFrame& f, int64_t now)
{
    SyncGot1 g;
    if (!sync_list_parse(f, g)) {
        fail(p, "bad list");
        return;
    }
    Run* r = p.run.get();
    if (!r || !r->theirs || g.run != r->asked || !r->waiting || f.seq != r->want)
        return;
    r->waiting = false;
    p.turn = now;
    if (g.stale || !runs(p)) {
        p.counted = p.told = false;
        r->asked = 0;
        r->theirs.reset();
        p.say.summed = false;
        return;
    }
    for (const SyncEntry& e : g.entries)
        if (r->differ[sync_group_of(e.e.kind, e.e.key)])
            (void)r->theirs->add(e);
    r->got += g.entries.size();
    if (!r->theirs->why().empty() || r->got > kSyncItemsMax || (g.more && g.entries.empty())) {
        fprintf(stderr, "funeos: sync with %s waits, its list is too long\n", SyncKeys::ctr_name(p.key).c_str());
        reset(p);
        p.stuck = true;
        return;
    }
    if (g.more)
        ask(p, g.next);
    else
        plan(p, now);
}

void SyncEngine::plan(Peer& p, int64_t)
{
    Run& r = *p.run;
    SyncRule rule;
    rule.full = p.say.full && !r.theirs->refused();
    rule.removes = r.me.set.removes;
    rule.take = r.group.mode == SyncMode::Primary ? SyncTake::Primary
                : r.group.mode == SyncMode::Sync  ? SyncTake::Sync
                                                  : SyncTake::Fill;
    SyncCounts n;
    if (r.group.mode != SyncMode::Primary || r.group.primary == p.key) {
        r.theirs->seal();
        r.mine->acts_against(*r.theirs);
        r.theirs->acts_against(*r.mine);
        std::vector<SyncRename> names = sync_names(rule.take, *r.mine, *r.theirs, r.differ,
                                                   [this](uint64_t k) { return name_of(k); });
        SyncAnswers none;
        n = sync_plan(rule, *r.mine, *r.theirs, r.differ, none).n;
        n.rename += (uint32_t)names.size();
    }
    r.theirs.reset();
    p.mine = n;
    p.counted = true;
    p.phase = p.result = SyncPhase::Counted;
    log_event("funeos: sync with %s: %u to take, %u to replace, %u to remove, %u to rename, %u differ\n",
              SyncKeys::ctr_name(p.key).c_str(), n.add, n.replace + n.ask, n.remove, n.rename, n.differ);
    dirty_ = true;
    (void)sent(p, sync_done_frame(n, p.run->asked, ++p.seq));
}

bool SyncEngine::runs(const Peer& p) const
{
    return p.link && p.heard && !p.newer && !p.stuck && p.clash == SyncClash::None && record_ && record_->self() &&
           record_->group().live(p.key) && p.say.crc == crc_ && whole_ && waits_.empty() && p.say.whole &&
           p.say.waits.empty();
}

bool SyncEngine::pairs(const Peer& p) const
{
    const SyncGroup& g = record_->group();
    return g.mode != SyncMode::Primary || g.primary == p.key || g.primary == record_->me();
}

SyncEngine::Peer* SyncEngine::turn(int64_t now)
{
    Peer* best = nullptr;
    for (Peer& p : peers_) {
        if (!runs(p) || !pairs(p) || done(p))
            continue;
        if (p.run && p.say.run) {
            if (now - p.turn < kSyncTurnMs)
                return &p;
            p.rest = now + kSyncTurnMs;
            reset(p);
        }
        if (now >= p.rest && (now >= p.skip || p.say.run) && (!best || p.key < best->key))
            best = &p;
    }
    if (best && best->run && now - best->turn >= kSyncTurnMs) {
        best->skip = now + kSyncTurnMs;
        reset(*best);
        return nullptr;
    }
    return best;
}

bool SyncEngine::serve_one(int64_t now)
{
    for (size_t n = peers_.size(), i = 0; i < n; i++) {
        Peer& p = peers_[(served_ + i) % n];
        if (p.record.empty() && !p.wanted)
            continue;
        served_ = (served_ + i + 1) % n;
        if (!p.record.empty()) {
            std::string b = std::move(p.record);
            p.record.clear();
            on_record(p, b, now);
        } else {
            LinkFrame f = std::move(p.want);
            p.wanted = false;
            on_want(p, f, now);
        }
        return true;
    }
    return false;
}

void SyncEngine::step(Peer& p, const Peer* turn, bool heavy, int64_t now)
{
    if (!p.link)
        return;
    SyncPhase was = p.phase;
    say(p);
    if (!p.link || !p.heard)
        return;
    bool same = p.say.crc == crc_;
    if (p.newer || p.clash != SyncClash::None) {
        p.phase = SyncPhase::Waiting;
    } else if (!same) {
        p.phase = SyncPhase::Group;
        if (p.group_sent != crc_)
            send_group(p);
    } else if (p.stuck) {
        p.phase = SyncPhase::Failed;
    } else if (!runs(p)) {
        p.phase = SyncPhase::Waiting;
    } else if (!pairs(p)) {
        p.phase = SyncPhase::Same;
    } else if (done(p)) {
        p.phase = p.result;
        if (p.run)
            p.run->mine.reset();
    } else if (&p != turn || (!p.run && (heavy || now < quiet_))) {
        p.phase = SyncPhase::Waiting;
    } else if (!p.run) {
        p.turn = now;
        if (make_run(p)) {
            p.phase = SyncPhase::Summing;
            say(p);
        }
    } else if (!p.run->asked && p.say.summed) {
        p.run->differ = sync_differ(p.run->sums, p.say.sums);
        bool any = std::find(p.run->differ.begin(), p.run->differ.end(), true) != p.run->differ.end();
        p.run->asked = p.say.run;
        if (any) {
            p.phase = SyncPhase::Listing;
            p.run->got = 0;
            p.run->theirs = std::make_unique<SyncTable>(p.run->group, p.run->peer, p.run->me, p.run->kinds,
                                                        sync_stamp_limit(o_.pump.time(), p.time));
            p.run->theirs->names_against(p.run->mine.get());
            ask(p, SyncCursor{});
        } else {
            p.counted = true;
            p.mine = SyncCounts{};
            p.phase = p.result = SyncPhase::Same;
            (void)sent(p, sync_done_frame(p.mine, p.run->asked, ++p.seq));
        }
    }
    if (p.run && !done(p) && (!runs(p) || &p != turn))
        reset(p);
    dirty_ = dirty_ || was != p.phase;
}

void SyncEngine::refresh(int64_t now)
{
    if (now < tick_)
        return;
    tick_ = now + kSyncTickMs;
    bool whole = record_ && record_->self(), full = whole;
    std::string waits = main_waits_;
    std::vector<uint64_t> ids = storages();
    ids.push_back(0);
    for (uint64_t id : ids) {
        LogRest r = o_.log->rest(id);
        whole = whole && r.settled;
        full = full && r.full;
        if (!r.settled && waits.empty())
            waits = id && id == record_->own().card && id != o_.log->card() ? "no card" : r.why;
    }
    whole = whole && !storages().empty();
    for (Peer& p : peers_)
        if (p.link && p.heard)
            judge(p, now);
    std::vector<Mark> m = marks();
    if (!(m == marks_) || ids != marked_) {
        if (ids == marked_)
            quiet_ = now + kSyncQuietMs;
        marked_ = ids;
        marks_ = m;
        for (Peer& p : peers_) {
            p.stuck = false;
            if (p.run && !(p.run->marks == m))
                reset(p);
        }
    }
    bool ahead = sync_time_ahead(o_.pump.time());
    uint64_t card = o_.log->card();
    if (unsaved_ && record_ && now >= save_at_) {
        save_at_ = now + kSyncSaveMs;
        (void)save();
    }
    if (whole != whole_ || full != full_ || waits != waits_ || ahead != ahead_ || card != card_in_) {
        ahead_ = ahead;
        card_in_ = card;
        whole_ = whole;
        full_ = full;
        waits_ = waits;
        dirty_ = true;
    }
}

void SyncEngine::pass(int64_t now)
{
    SyncPumpState st = pump_->state();
    if (st.ready && !record_ && !bad_ && wipe_) {
        wipe_ = false;
        for (const SyncPeer& p : st.peers)
            pump_->drop(p.key);
        if (unlink(path_.c_str()) != 0 && errno != ENOENT)
            fprintf(stderr, "funeos: sync group not removed: %s\n", strerror(errno));
    }
    if (st.ready && !record_ && !bad_) {
        record_ = std::make_unique<SyncRecord>(st.key);
        std::string why;
        SyncGot got = record_->load(path_, why);
        if (got == SyncGot::newer || got == SyncGot::bad) {
            why_ = got == SyncGot::newer ? kSyncNewer : "group " + why;
            fprintf(stderr, "funeos: sync store group: %s\n", why_.c_str());
            record_.reset();
            bad_ = true;
            serve();
        } else {
            if (record_->self())
                changed();
            else
                serve();
        }
        dirty_ = true;
    }
    std::vector<SyncEvent> events;
    std::deque<SyncOrder> orders;
    pump_->take(events);
    {
        std::lock_guard<std::mutex> l(mu_);
        orders.swap(orders_);
    }
    for (const SyncOrder& c : orders)
        on_order(c, now);
    for (const SyncEvent& e : events)
        if (!stopping_ || e.what != SyncNote::Frame)
            on_event(e, now);
    if (stopping_)
        return;
    refresh(now);
    bool more = false;
    if (record_ && record_->self()) {
        Peer* t = turn(now);
        bool first = heavy_ && t && !t->run;
        bool pairs = pair_.open || pair_.out;
        heavy_ = pairs || (!first && serve_one(now));
    }
    if (record_ && record_->self()) {
        const Peer* t = turn(now);
        for (size_t i = 0; i < peers_.size(); i++) {
            step(peers_[i], t, heavy_, now);
            more = more || peers_[i].wanted || !peers_[i].record.empty();
        }
        more = !pair_.open && !pair_.out && (more || (heavy_ && t && !t->run));
    }
    publish();
    if (more)
        pump_->nudge();
}

void SyncEngine::publish()
{
    if (!dirty_)
        return;
    dirty_ = false;
    SyncPumpState st = pump_->state();
    SyncView v;
    v.ready = st.ready && !bad_;
    v.serving = st.serving;
    v.keys = st.keys.empty() || why_ == kSyncNewer ? why_ : st.keys;
    v.net = st.net;
    v.me = st.key;
    v.near = st.near;
    v.pair = pair_;
    v.waits = waits_;
    v.whole = whole_;
    v.full = full_;
    v.lost = out_;
    v.joined = joined_;
    v.joined_name = joined_name_;
    v.joined_here = joined_here_;
    v.mode_gen = mode_gen_;
    v.scans = scans_;
    v.card_in = card_in_;
    v.time = o_.pump.time();
    v.ahead = sync_time_ahead(v.time);
    v.unsaved = unsaved_;
    v.no = no_;
    v.no_gen = no_gen_;
    if (record_ && record_->self()) {
        const SyncGroup& g = record_->group();
        v.grouped = true;
        v.mode = g.mode;
        v.primary = g.primary;
        v.own = record_->own();
        for (const SyncMember& m : g.members) {
            SyncMemberView x;
            x.key = m.key;
            x.name = m.name;
            x.board = m.board;
            x.set = m.set;
            x.me = m.key == record_->me();
            for (const SyncPeer& p : st.peers)
                if (p.key == m.key)
                    x.seen = p.seen;
            if (const Peer* p = peer(m.key)) {
                x.linked = p->link != 0;
                x.stranger = p->stranger && !x.linked;
                x.newer = p->newer;
                x.phase = p->phase;
                x.clash = p->clash;
                x.time = p->time;
                x.waits = p->waits;
                x.mine = p->mine;
                x.theirs = p->theirs;
                x.counted = p->counted;
                x.told = p->told;
            }
            size_t twins = (size_t)std::count_if(g.members.begin(), g.members.end(), [&m](const SyncMember& o) {
                return o.name == m.name && o.key < m.key;
            });
            if (twins)
                x.name += " " + std::to_string(twins + 1);
            v.members.push_back(std::move(x));
        }
    }
    {
        std::lock_guard<std::mutex> l(mu_);
        view_ = std::move(v);
        view_gen_++;
    }
    if (o_.wake)
        o_.wake();
}

}
