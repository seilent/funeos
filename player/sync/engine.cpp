#include "engine.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <tuple>
#include <unistd.h>
#include <unordered_set>

#include "../core/clock.h"
#include "../core/logevent.h"
#include "../lib/chglog.h"
#include "../lib/ident.h"
#include "../lib/m3u.h"
#include "../lib/taken.h"
#include "../lib/took.h"
#include "../lib/util.h"
#include "../link/proto.h"

namespace fd {

namespace {

uint64_t unfit_id(const SyncWork& w)
{
    return hash64(std::to_string(w.key) + " " + std::to_string(w.stamp), (uint64_t)w.kind);
}

}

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
    p.get.reset();
    p.sums.reset();
    p.names.clear();
    p.questions.clear();
    p.naming = 0;
    p.work.clear();
    p.work.shrink_to_fit();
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
            clear_unfit(p);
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
                p->give.reset();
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
    p.give.reset();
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
    } else if (f.type == m::SYNC_GET && f.flags & proto::flagReply) {
        if (!p.asks || (p.get && !p.get->gave(f)) || (p.sums && !p.sums->gave(f)))
            fail(p, "bad answer");
        else
            p.asks--;
    } else if (f.type == m::SYNC_GET) {
        give(p, f);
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
    bool newer = s.version > kSyncVersion, gave = p.say.takes && !s.takes;
    dirty_ = dirty_ || !p.heard || p.waits != s.waits || p.newer != newer;
    p.heard = true;
    p.say = s;
    p.time = s.time;
    p.waits = s.waits;
    p.newer = newer;
    p.time_at = now;
    judge(p, now);
    if (gave && !takes(p) && p.run && !(p.run->marks == marks()))
        reset(p);
    if (!takes(p) && p.run && p.run->asked && p.run->asked != s.run) {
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
    s.takes = takes(p);
    if (p.run) {
        s.run = p.run->id;
        s.summed = true;
        s.sums = p.run->sums;
    }
    uint64_t v[] = {s.unit, s.crc, s.songs, s.run, (uint64_t)s.takes << 2 | (uint64_t)s.whole << 1 | s.full, s.kinds, hash64(s.waits)};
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
    r->seen = o_.ident->hlc();
    r->id = ++runs_;
    r->mine = std::make_unique<SyncTable>(r->group, r->me, r->peer, r->kinds);
    if (r->mine->load(sources(r->me.set)) != 1) {
        fprintf(stderr, "funeos: sync with %s waits, %s\n", SyncKeys::ctr_name(p.key).c_str(),
                r->mine->why().empty() ? "the change log does not read" : r->mine->why().c_str());
        p.stuck = !stopping_;
        return false;
    }
    r->mine->sums(r->sums);
    r->local = r->mine->locals();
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
        if (p.run && !p.run->mine && !takes(p))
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

void SyncEngine::clear_unfit(Peer& p)
{
    p.unfit.clear();
    p.unnamed.clear();
    p.unasked.clear();
}

void SyncEngine::replaces(Peer& p, bool primary)
{
    const uint32_t page = o_.consent ? o_.consent->now() : 0;
    if (page != visit_) {
        visit_ = page;
        visited_.clear();
    }
    auto swaps = [](const SyncWork& w) { return w.kind == LogKind::File && w.step == SyncStep::Replace; };
    std::unordered_set<uint64_t> songs;
    for (const SyncWork& w : p.work)
        if (swaps(w) && !visited_.count(w.key))
            songs.insert(w.key);
    SyncCounts n, done;
    n.replace = (uint32_t)songs.size();
    done.replace = (uint32_t)visited_.size();
    p.limited = page && p.questions.empty() && sync_needs_take(n, done, songs_, primary);
    if (!page || !p.questions.empty() || p.limited)
        p.work.erase(std::remove_if(p.work.begin(), p.work.end(), swaps), p.work.end());
    p.judged.clear();
    for (const SyncWork& w : p.work) {
        LogRec r;
        if (w.kind == LogKind::File && (w.step == SyncStep::Replace || w.step == SyncStep::Stamp) &&
            o_.log->find(storage(w.at), LogKind::File, w.key, r))
            p.judged[w.key ^ (uint64_t)w.at] = {w.key, r.hlc, r.origin};
    }
}

void SyncEngine::plan(Peer& p, int64_t now)
{
    p.went = now;
    p.work.clear();
    p.names.clear();
    p.questions.clear();
    p.gone.clear();
    p.acts.clear();
    p.name_at = 0;
    p.name_wait = 0;
    p.name_in = 0;
    Run& r = *p.run;
    SyncRule rule;
    rule.full = p.say.full && !r.theirs->refused();
    rule.removes = r.me.set.removes;
    rule.area = r.me.set.area && (!r.me.set.card || serve_.to_area);
    rule.take = r.group.mode == SyncMode::Primary ? SyncTake::Primary
                : r.group.mode == SyncMode::Sync  ? SyncTake::Sync
                                                  : SyncTake::Fill;
    p.under = 0;
    if (rule.take == SyncTake::Primary) {
        std::string from((const char*)r.group.primary.data(), r.group.primary.size());
        p.under = hash64(from, r.group.stamp);
        p.under += !p.under;
    }
    SyncCounts n;
    uint32_t unfit = 0;
    if (r.group.mode != SyncMode::Primary || r.group.primary == p.key) {
        r.theirs->seal();
        r.mine->acts_against(*r.theirs);
        r.theirs->acts_against(*r.mine);
        std::vector<SyncRename> names = sync_names(rule.take, *r.mine, *r.theirs, r.differ,
                                                   [this](uint64_t k) { return name_of(k); });
        for (SyncRename& x : names)
            if (o_.desk && !p.unnamed.count(hash64(x.from)))
                p.names.push_back(std::move(x));
        SyncPlan plan = sync_plan(rule, *r.mine, *r.theirs, r.differ, p.answers);
        n = plan.n;
        n.rename += (uint32_t)p.names.size();
        for (const SyncAsk& a : plan.ask)
            if (o_.desk && o_.consent && o_.consent->now() && p.questions.size() < kSyncSumsMax && !p.unasked.count(a))
                p.questions.push_back(a);
        std::fill_n(p.need, 2, 0);
        std::fill_n(p.files, 2, 0);
        for (SyncWork& w : plan.work) {
            bool own = sync_own_kind(w.kind), mark = sync_mark_kind(w.kind), file = w.kind == LogKind::File;
            bool art = sync_store_kind(w.kind), loss = mark && o_.losses, swap = own || mark || art;
            bool on = w.step == SyncStep::Add || w.step == SyncStep::Stamp ||
                      (file && (w.step == SyncStep::Rename || w.step == SyncStep::Replace)) ||
                      (w.step == SyncStep::Replace &&
                       (loss || (art && o_.losses) || (swap && rule.take == SyncTake::Sync))) ||
                      (w.step == SyncStep::Remove && loss && w.kind != LogKind::Playlist);
            if (!o_.desk || (!swap && !file) || !on ||
                (w.own && !file && ((!mark && !art) || w.step == SyncStep::Stamp)))
                continue;
            if (file && w.step == SyncStep::Rename) {
                const SyncItem* old = r.theirs->find(LogKind::File, w.from);
                if (!old || p.unfit.count(unfit_id(w)))
                    continue;
                p.gone[w.from] = {old->stamp, old->origin};
            }
            if (mark || art)
                lands(r, w);
            p.work.push_back(w);
            const bool gone = w.kind == LogKind::PlRow && w.step == SyncStep::Remove;
            const SyncItem* t = gone || (file && (w.step == SyncStep::Add || w.step == SyncStep::Replace))
                                    ? r.theirs->find(w.kind, w.key)
                                    : nullptr;
            if (gone) {
                if (t && t->time > 0)
                    p.acts[w.key] = (uint64_t)t->time;
                continue;
            }
            p.need[w.at == SyncAt::Area] += t ? t->size : 0;
            p.files[w.at == SyncAt::Area] += t != nullptr;
        }
        replaces(p, rule.take == SyncTake::Primary);
        std::unordered_set<uint64_t> lists;
        for (const SyncWork& w : p.work)
            if (sync_list_kind(w.kind) && !p.unfit.count(unfit_id(w)))
                lists.insert(w.from);
        auto left = [&](const SyncWork& w) {
            if (!p.unfit.count(unfit_id(w)) || (sync_list_kind(w.kind) && lists.count(w.from)))
                return false;
            (w.kind == LogKind::Setting        ? n.settings
             : sync_text_kind(w.kind)          ? n.eq
             : w.step == SyncStep::Replace && !sync_fetched_kind(w.kind) ? n.marks_replace
             : w.step == SyncStep::Remove      ? n.marks_remove
                                               : n.other_add)--;
            unfit++;
            return true;
        };
        p.work.erase(std::remove_if(p.work.begin(), p.work.end(), left), p.work.end());
        auto rank = [](const SyncWork& w) {
            bool mark = sync_mark_kind(w.kind), list = sync_list_kind(w.kind);
            bool art = sync_store_kind(w.kind), photo = w.kind == LogKind::Artist || w.kind == LogKind::Source;
            if (w.kind == LogKind::File && (w.step == SyncStep::Rename || w.step == SyncStep::Replace))
                return std::make_tuple(w.step == SyncStep::Rename ? -1 : 5, false, (uint64_t)0, SyncAt::Own,
                                       LogKind::File, (uint64_t)0);
            int first = sync_text_kind(w.kind) ? 0 : sync_own_kind(w.kind) ? 1 : mark ? 4 : art ? 3 : 2;
            if (art)
                return std::make_tuple(first, photo, photo ? w.key : 0, SyncAt::Own,
                                       photo ? LogKind::Artist : w.kind, photo ? w.stamp : 0);
            return std::make_tuple(first, mark && !list, list ? w.from : 0, mark ? w.at : SyncAt::Own,
                                   mark ? w.kind : LogKind::File, w.kind == LogKind::History ? w.stamp : 0);
        };
        std::stable_sort(p.work.begin(), p.work.end(),
                         [&rank](const SyncWork& a, const SyncWork& b) { return rank(a) < rank(b); });
    }
    if (p.work.empty() && p.names.empty() && p.questions.empty() && !unfit) {
        p.nots.clear();
        p.landed = p.missed = 0;
        p.lacks = 0;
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
    auto open = [this](const Peer& p) { return runs(p) && pairs(p) && !done(p) && !p.say.takes; };
    Peer* taker = nullptr;
    for (Peer& p : peers_) {
        bool going = !taker && p.link && takes(p) && runs(p) && !pairing();
        if (going && !p.going)
            p.went = now;
        p.going = going;
        if (taker || !p.link || !takes(p))
            continue;
        if (now - p.went < kSyncTurnMs + (p.get ? p.get->slack() : p.sums ? p.sums->slack() : 0) ||
            (!going && std::none_of(peers_.begin(), peers_.end(), open))) {
            taker = &p;
            continue;
        }
        if (going) {
            fprintf(stderr, "funeos: sync with %s stood still, its songs wait\n", SyncKeys::ctr_name(p.key).c_str());
            p.rest = now + kSyncTurnMs;
        }
        reset(p);
        p.going = false;
    }
    if (taker)
        return taker;
    for (Peer& p : peers_) {
        if (!open(p))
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
    bool same = p.say.crc == crc_, go = false;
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
    } else if (takes(p)) {
        go = &p == turn && !pairing();
        p.phase = go ? SyncPhase::Taking : SyncPhase::Waiting;
    } else if (p.say.takes) {
        p.phase = SyncPhase::Giving;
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
    if (takes(p))
        take(p, go, now);
    if (p.run && !done(p) && !takes(p) && (!runs(p) || &p != turn))
        reset(p);
    dirty_ = dirty_ || was != p.phase;
}

uint64_t SyncEngine::storage(SyncAt at) const
{
    const SyncSet& s = record_->own();
    return at == SyncAt::Area ? s.area : at == SyncAt::Card ? s.card : 0;
}

bool SyncEngine::held(const Peer& p, const SyncAskOf& a, SyncFound& out) const
{
    const SyncMember *me = record_ ? record_->self() : nullptr, *other = me ? record_->group().live(p.key) : nullptr;
    if (!other)
        return false;
    SyncTable t(record_->group(), *me, *other, kSyncKindsAll);
    for (SyncAt at : {SyncAt::Card, SyncAt::Area, SyncAt::Own}) {
        SyncEntry x;
        LogEntry local;
        if (!mine(p, at, a.kind, a.key, &a.stamp, x, local) || x.state != SyncState::Live || !t.add(x))
            continue;
        out.area = at == SyncAt::Area;
        out.entry = std::move(x.e);
        return true;
    }
    return false;
}

bool SyncEngine::mine(const Peer& p, SyncAt at, LogKind kind, uint64_t key, const uint64_t* stamp,
                      SyncEntry& shared, LogEntry& local) const
{
    const SyncMember *me = record_->self(), *other = me ? record_->group().live(p.key) : nullptr;
    if (!other || (at == SyncAt::Own) != ((sync_bit(kind) & kSyncKindsOwn) != 0) ||
        (at != SyncAt::Own && !storage(at)))
        return false;
    SyncTable t(record_->group(), *me, *other, kSyncKindsAll);
    if (p.run && p.run->local)
        t.use(p.run->local);
    for (uint64_t k : {key, t.local(at, kind, key)}) {
        LogRec r;
        if (o_.log->find(storage(at), kind, k, r) && (!stamp || r.hlc == *stamp) && !r.tomb &&
            log_parse(r.entry, local) && t.entry(at, kind, r, shared) && shared.e.key == key)
            return true;
    }
    return false;
}

bool SyncEngine::lost(const Peer& p, const SyncWork& w, LogEntry& e) const
{
    SyncEntry x;
    LogEntry local;
    if (!mine(p, w.at, w.kind, w.key, nullptr, x, local) || x.state != SyncState::Live)
        return false;
    e = std::move(x.e);
    e.hlc = w.stamp;
    e.origin = w.origin;
    e.clock = 0;
    e.prov = {};
    e.item.flags = kLogGone;
    if (w.kind == LogKind::PlRow) {
        auto a = p.acts.find(w.key);
        e.item.moved = a == p.acts.end() ? 0 : a->second;
    }
    return true;
}

bool SyncEngine::in_area(const SyncWork& w, const LogEntry& e, bool& here) const
{
    const LogItem& i = e.item;
    std::string path, head;
    uint32_t n = 0;
    uint64_t before = 0;
    bool album = i.name.find('\n') != std::string::npos, both = storage(SyncAt::Card) && storage(SyncAt::Area);
    here = true;
    if (w.kind == LogKind::PlRow)
        (void)row_split(i.value, path, n, before);
    else if (w.kind == LogKind::Book && album)
        (void)book_split(i.value, head, path);
    else if (w.kind != LogKind::Playlist && (!sync_store_kind(w.kind) || w.kind == LogKind::Lyric) && !album &&
             (w.kind != LogKind::Pin || i.value == std::string(1, '\0')))
        path = i.name;
    bool area = w.at == SyncAt::Area || !storage(SyncAt::Card);
    if (path.empty() || (w.step == SyncStep::Remove && w.at != SyncAt::Own) ||
        (!both && w.kind != LogKind::Book && w.kind != LogKind::Lyric))
        return area;
    if (size_t cut = path.rfind('#'); cut != std::string::npos && cut + 1 < path.size() &&
                                      path.find_first_not_of("0123456789", cut + 1) == std::string::npos)
        path.resize(cut);
    for (SyncAt at : {SyncAt::Card, SyncAt::Area}) {
        LogRec r;
        LogEntry f;
        if (storage(at) && o_.log->find(storage(at), LogKind::File, hash64(path), r) && r.here && !r.tomb &&
            log_parse(r.entry, f) && !(f.item.flags & kLogGone))
            return at == SyncAt::Area;
    }
    here = false;
    return area;
}

void SyncEngine::lands(const Run& r, SyncWork& w) const
{
    if (w.kind == LogKind::History)
        return;
    const SyncItem* m = r.mine->find(w.kind, w.key);
    SyncAt at = r.me.set.card ? SyncAt::Card : SyncAt::Area;
    if (sync_list_kind(w.kind)) {
        w.from = w.kind == LogKind::Playlist ? w.key : r.theirs->list_of(w.key);
        w.from = w.from ? w.from : r.mine->list_of(w.key);
        const SyncItem* l = r.mine->find(LogKind::Playlist, w.from);
        at = l && l->live() ? l->at : at;
    }
    w.at = m && m->live() ? m->at : at;
}

std::vector<SyncEngine::Had> SyncEngine::had(const Peer& p) const
{
    std::vector<Had> v;
    if (!p.run || !p.run->mine)
        return v;
    std::unordered_set<uint64_t> lists;
    bool history = false;
    for (const SyncWork& w : p.work) {
        if (sync_list_kind(w.kind))
            lists.insert(w.from);
        history = history || w.kind == LogKind::History;
    }
    for (const SyncItem& i : p.run->mine->items()) {
        if (!i.live() || (i.kind != LogKind::PlRow && i.kind != LogKind::History))
            continue;
        uint64_t list = i.kind == LogKind::PlRow ? p.run->mine->list_of(i.key) : 0;
        if (list ? lists.count(list) != 0 : i.kind == LogKind::History && history)
            v.push_back({list, i.at, {i.key, i.stamp, i.origin}});
    }
    std::stable_sort(v.begin(), v.end(),
                     [](const Had& a, const Had& b) { return std::tie(a.list, a.at) < std::tie(b.list, b.at); });
    return v;
}

bool SyncEngine::good(const Peer& p, const SyncWork& w, const LogEntry& e) const
{
    const SyncMember *me = record_->self(), *other = me ? record_->group().live(p.key) : nullptr;
    if (!other || e.item.flags & kLogGone || e.item.mtime < 0)
        return false;
    SyncTable t(record_->group(), *other, *me, kSyncKindsAll, sync_stamp_limit(o_.pump.time(), p.time));
    SyncEntry x;
    x.e = e;
    x.at = w.at;
    x.state = SyncState::Live;
    return t.add(x);
}

bool SyncEngine::stamped(const Peer& p, const SyncWork& w, LogEntry e)
{
    SyncEntry x;
    LogEntry m;
    bool text = sync_text_kind(w.kind) || sync_store_kind(w.kind);
    if (!mine(p, w.at, w.kind, w.key, nullptr, x, m) || x.e.item.size != e.item.size ||
        x.e.item.value != e.item.value ||
        (text && m.item.crc && e.item.crc && m.item.crc != e.item.crc))
        return false;
    if (w.kind == LogKind::PlRow && !p.under && row_act(m) > row_act(e)) {
        m.item.moved = row_act(m);
        m.item.flags = 0;
        return o_.log->change(storage(w.at), w.kind, m.key, m.item, m.prov) == LogPut::Stored;
    }
    m.hlc = e.hlc;
    m.origin = e.origin;
    m.clock = e.clock;
    m.prov = std::move(e.prov);
    if (w.kind == LogKind::PlRow)
        m.item.moved = e.item.moved;
    m.item.flags = (uint8_t)((m.item.flags & ~(kLogSeed | kLogFound)) | (e.item.flags & kLogFound));
    return o_.log->apply(storage(w.at), log_bytes(m)) == LogPut::Stored;
}

bool SyncEngine::text_of(const LogEntry& e, std::string& out) const
{
    std::vector<uint8_t> b;
    if (!read_file(o_.data + "/" + e.item.name, b, kSyncOwnMax + 1) || b.size() != e.item.size ||
        crc32(b.data(), b.size()) != e.item.crc)
        return false;
    out.assign(b.begin(), b.end());
    return true;
}

void SyncEngine::begin(Peer& p)
{
    p.nots.clear();
    p.landed = p.missed = 0;
    p.lacks = 0;
    auto rows = std::make_shared<const std::vector<Had>>(had(p));
    if (p.run)
        p.run->mine.reset();
    for (int i = 0; i < 2; i++) {
        p.rooms[i] = p.files[i] ? ++ids_ : 0;
        if (!p.rooms[i])
            continue;
        SyncPass r;
        r.what = SyncHand::Room;
        r.id = p.rooms[i];
        r.area = i;
        r.offset = p.need[i];
        r.files = p.files[i];
        o_.desk->pass(std::move(r));
    }
    SyncGetOptions g;
    WebKey key = p.key;
    g.desk = o_.desk;
    g.id = [this] { return ++ids_; };
    g.seq = [this, key] { return ++peer(key)->seq; };
    g.room = [this, key] { return peer(key)->asks < kSyncAsksMax; };
    g.storage = [this](SyncAt at) { return storage(at); };
    g.send = [this, key](const std::vector<uint8_t>& f) {
        Peer& x = *peer(key);
        x.asks++;
        return pump_->send(x.link, f);
    };
    g.newer = [this](const SyncWork& w, const LogEntry& e) {
        return mine_later(*o_.log, storage(w.at), w.kind, w.key, e.hlc, e.origin);
    };
    g.good = [this, key](const SyncWork& w, const LogEntry& e) { return good(*peer(key), w, e); };
    g.stamp = [this, key](const SyncWork& w, LogEntry e) { return stamped(*peer(key), w, std::move(e)); };
    g.lost = [this, key](const SyncWork& w, LogEntry& e) { return lost(*peer(key), w, e); };
    g.area = [this](const SyncWork& w, const LogEntry& e, bool& here) { return in_area(w, e, here); };
    g.had = [rows](const SyncWork& w) {
        std::vector<RowHad> v;
        bool list = sync_list_kind(w.kind);
        if (!list && w.kind != LogKind::History)
            return v;
        auto at = std::make_pair(list ? w.from : 0, w.at);
        auto it = std::lower_bound(rows->begin(), rows->end(), at, [](const Had& h, const auto& k) {
            return std::tie(h.list, h.at) < std::tie(k.first, k.second);
        });
        for (; it != rows->end() && it->list == at.first && it->at == at.second; ++it)
            v.push_back(it->row);
        return v;
    };
    g.page = o_.consent ? o_.consent->now() : 0;
    g.mine = [this, key](const SyncWork& w, RowHad& had) {
        const Peer& x = *peer(key);
        auto it = x.judged.find(w.key ^ (uint64_t)w.at);
        had = it == x.judged.end() ? RowHad() : it->second;
        return it != x.judged.end();
    };
    g.old = [this, key](const SyncWork& w, SwapItem& i) {
        const Peer& x = *peer(key);
        auto it = x.gone.find(w.from);
        LogRec r;
        LogEntry e;
        i.pair.from = name_of(w.from);
        if (it == x.gone.end() || i.pair.from.empty() ||
            !o_.log->find(storage(w.at), LogKind::File, w.from, r) || !log_parse(r.entry, e))
            return false;
        i.size = e.item.size;
        i.mtime = e.item.mtime;
        i.hlc = r.hlc;
        i.origin = r.origin;
        std::tie(i.pair.gone_hlc, i.pair.gone_origin) = it->second;
        return true;
    };
    g.counts = [this, page = g.page](const SyncWork& w) {
        if (!o_.consent || !o_.consent->is(page) || page != visit_)
            return false;
        if (visited_.count(w.key))
            return true;
        SyncCounts n, done;
        n.replace = 1;
        done.replace = (uint32_t)visited_.size();
        if (sync_needs_take(n, done, songs_, false))
            return false;
        visited_.insert(w.key);
        return true;
    };
    g.under = p.under;
    g.seen = p.run ? p.run->seen : 0;
    g.run = ++takes_;
    p.get = std::make_unique<SyncGet>(std::move(g), std::exchange(p.work, {}));
    p.songs = (uint32_t)p.get->songs();
}

bool SyncEngine::settles(Peer& p, bool go, int64_t now)
{
    if (p.naming || now < p.name_wait)
        return true;
    while (go && p.name_at < p.names.size()) {
        const SyncAt at = p.name_in ? SyncAt::Area : SyncAt::Card;
        SyncPass s;
        size_t end = p.name_from = p.name_at, bytes = 0;
        for (; end < p.names.size() && end - p.name_at < kSwapPairs && bytes < kSwapBytes / 2; end++) {
            const SyncRename& x = p.names[end];
            SwapItem i;
            i.pair.from = x.from;
            i.pair.to = x.to;
            i.pair.dir = x.dir;
            bytes += 128 + x.from.size() + 2 * x.to.size();
            s.names.push_back(std::move(i));
        }
        if (++p.name_in > 1) {
            p.name_in = 0;
            p.name_at = end;
        }
        if (!storage(at))
            continue;
        s.what = SyncHand::Names;
        s.id = p.naming = ++ids_;
        s.area = at == SyncAt::Area;
        s.storage = storage(at);
        p.name_to = end;
        p.name_card = !s.area;
        o_.desk->pass(std::move(s));
        return true;
    }
    if (!p.names.empty()) {
        if (go)
            reset(p);
        return true;
    }
    if (p.questions.empty() && !p.sums)
        return false;
    if (!p.sums) {
        SyncAsksOptions o;
        WebKey key = p.key;
        o.desk = o_.desk;
        o.id = [this] { return ++ids_; };
        o.seq = [this, key] { return ++peer(key)->seq; };
        o.page = [this] { return o_.consent && o_.consent->now(); };
        o.send = [this, key](const std::vector<uint8_t>& f) {
            Peer& x = *peer(key);
            x.asks++;
            return pump_->send(x.link, f);
        };
        o.find = [this](const SyncAsk& a, SyncFound& f) {
            LogRec r;
            f.area = a.at == SyncAt::Area;
            return o_.log->find(storage(a.at), LogKind::File, a.key, r) && !r.tomb && r.hlc == a.mine &&
                   log_parse(r.entry, f.entry) && !(f.entry.item.flags & kLogGone);
        };
        p.sums = std::make_unique<SyncAsks>(std::move(o), std::exchange(p.questions, {}));
    }
    p.sums->step(go, true);
    if (p.sums->moved())
        p.went = now;
    if (p.sums->broken()) {
        fail(p, "not sent");
        return true;
    }
    if (!p.sums->done())
        return true;
    p.answers.same.insert(p.sums->same().begin(), p.sums->same().end());
    p.unasked.insert(p.sums->failed().begin(), p.sums->failed().end());
    p.sums.reset();
    reset(p);
    return true;
}

void SyncEngine::take(Peer& p, bool go, int64_t now)
{
    if (!p.get && settles(p, go, now))
        return;
    if (!go) {
        if (p.get)
            p.get->step(false, now);
        return;
    }
    if (!p.get)
        begin(p);
    p.get->step(true, now);
    if (p.get->moved())
        p.went = now;
    if (p.get->broken()) {
        fail(p, "not sent");
        return;
    }
    if (!p.get->done())
        return;
    size_t took = p.get->taken();
    p.landed = (uint32_t)p.get->landed();
    p.missed = (uint32_t)p.get->failed();
    p.nots = p.get->nots();
    if (took)
        clear_unfit(p);
    for (const SyncWork& w : p.get->unfit())
        if (!took)
            p.unfit.insert(unfit_id(w));
    p.get.reset();
    log_event("funeos: sync with %s: %u songs taken, %zu entries in all, %u not taken\n", SyncKeys::ctr_name(p.key).c_str(),
              p.landed, took, p.missed);
    own_till_ = now + kSyncOwnMs;
    if (took || (p.run && (!(p.run->marks == marks()) || p.run->asked != p.say.run)))
        reset(p);
    dirty_ = true;
}

void SyncEngine::give(Peer& p, const LinkFrame& f)
{
    if (!o_.desk) {
        fail(p, "a message out of the protocol");
        return;
    }
    if (!p.give) {
        SyncGiveOptions g;
        WebKey key = p.key;
        g.desk = o_.desk;
        g.id = [this] { return ++ids_; };
        g.find = [this, key](const SyncAskOf& a, SyncFound& out) { return held(*peer(key), a, out); };
        g.text = [this](const LogEntry& e, std::string& out) { return text_of(e, out); };
        g.send = [this, key](const std::vector<uint8_t>& b) { return pump_->send(peer(key)->link, b); };
        p.give = std::make_unique<SyncGive>(std::move(g));
    }
    if (!p.give->ask(f))
        fail(p, "bad request");
}

bool SyncEngine::gives(int64_t now, bool read)
{
    bool more = false;
    for (Peer& p : peers_) {
        if (!p.link || !p.give)
            continue;
        more = p.give->step(now, read) || more;
        if (p.give->broken())
            fail(p, "not sent");
    }
    return more;
}

void SyncEngine::on_back(const SyncBack& b, int64_t now)
{
    for (Peer& p : peers_) {
        if (b.what == SyncTell::Room && (b.id == p.rooms[0] || b.id == p.rooms[1])) {
            p.lacks += b.size;
            dirty_ = true;
        }
        if (p.naming && b.id == p.naming) {
            p.naming = 0;
            p.went = now;
            own_till_ = now + kSyncOwnMs;
            if (b.what != SyncTell::Named && b.held) {
                p.name_at = p.name_from;
                p.name_in = p.name_card ? 0 : 1;
                p.name_wait = now + kSyncHeldMs;
                continue;
            }
            for (size_t k = p.name_from; k < p.name_to && k < p.names.size(); k++) {
                const uint64_t from = hash64(p.names[k].from);
                if (b.what != SyncTell::Named || std::find(b.unfit.begin(), b.unfit.end(), from) != b.unfit.end() ||
                    std::find(b.busy.begin(), b.busy.end(), from) != b.busy.end())
                    p.unnamed.insert(from);
            }
            dirty_ = true;
            continue;
        }
        if (p.sums)
            p.sums->told(b);
        if (p.get)
            p.get->told(b);
        if (p.give)
            p.give->told(b, now);
    }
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
        r.settled = r.settled || (r.swap && o_.desk && (o_.desk->naming || (o_.swapping && o_.swapping(id))));
        whole = whole && r.settled;
        full = full && r.full;
        if (!r.settled && waits.empty())
            waits = id && id == record_->own().card && id != o_.log->card() ? "no card" : r.why;
    }
    whole = whole && !storages().empty();
    for (Peer& p : peers_)
        if (p.link && p.heard)
            judge(p, now);
    if (uint32_t songs = o_.songs ? o_.songs() : 0; songs != songs_) {
        songs_ = songs;
        for (Peer& p : peers_) {
            bool left = !p.unfit.empty() || p.limited;
            clear_unfit(p);
            if (left && p.run && !takes(p) && !p.say.takes)
                reset(p);
        }
    }
    if (uint32_t page = o_.consent ? o_.consent->now() : 0; page != page_) {
        page_ = page;
        for (Peer& p : peers_) {
            if (!page)
                continue;
            clear_unfit(p);
            if (p.run && !takes(p) && !p.say.takes)
                reset(p);
        }
    }
    if (std::any_of(peers_.begin(), peers_.end(),
                    [](const Peer& p) {
                        return p.get != nullptr || p.naming || !p.names.empty() || (p.link && p.say.takes);
                    }) ||
        (now < own_till_ && !whole))
        own_till_ = now + kSyncOwnMs;
    std::vector<Mark> m = marks();
    if (!(m == marks_) || ids != marked_) {
        if (ids == marked_ && now >= own_till_)
            quiet_ = now + kSyncQuietMs;
        marked_ = ids;
        marks_ = m;
        for (Peer& p : peers_) {
            p.stuck = false;
            if (now >= own_till_)
                clear_unfit(p);
            if (p.run && !(p.run->marks == m) && !takes(p) && !p.say.takes)
                reset(p);
        }
    }
    for (const Peer& p : peers_)
        dirty_ = dirty_ || p.get;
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
    if (o_.desk)
        for (const SyncBack& b : o_.desk->told())
            on_back(b, now);
    refresh(now);
    bool more = false;
    if (record_ && record_->self()) {
        Peer* t = turn(now);
        bool first = heavy_ && t && !t->run;
        heavy_ = pairing() || (!first && serve_one(now));
    }
    if (record_ && record_->self()) {
        const Peer* t = turn(now);
        for (size_t i = 0; i < peers_.size(); i++) {
            step(peers_[i], t, heavy_, now);
            more = more || peers_[i].wanted || !peers_[i].record.empty() || (peers_[i].sums && peers_[i].sums->reads());
        }
        more = gives(now, waits_.empty() && !pairing()) || (!pairing() && (more || (heavy_ && t && !t->run)));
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
                x.songs = p->songs;
                x.landed = p->get ? (uint32_t)p->get->landed() : p->landed;
                x.missed = p->get ? (uint32_t)p->get->failed() : p->missed;
                x.lacks = p->lacks;
                x.nots = p->nots;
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
