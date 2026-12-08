#include "fetch.h"

#include <algorithm>
#include <cstdlib>
#include <sys/eventfd.h>
#include <unistd.h>

#include "../core/log.h"
#include "../core/rand.h"
#include "../lib/index.h"
#include "../lib/persist.h"
#include "../lib/playlog.h"
#include "../lib/util.h"
#include "../link/library.h"
#include "../link/proto.h"
#include "../link/server.h"
#include "../net/api.h"
#include "../net/url.h"
#include "../sys/sys.h"
#include "../ui/app.h"

namespace fd {

namespace {

uint64_t req_key(const HttpRequest& r)
{
    uint64_t h = 0xcbf29ce484222325ull;
    auto add = [&h](const std::string& s) {
        for (unsigned char c : s) {
            h ^= c;
            h *= 0x100000001b3ull;
        }
    };
    add(r.method + " " + r.url + "\n");
    add(r.body);
    return h;
}

int take_at(uint8_t bit)
{
    int i = 0;
    while (bit > 1) {
        bit >>= 1;
        i++;
    }
    return i;
}

uint8_t take_of(const std::string& name)
{
    if (name == "ride")
        return kTakeRide;
    if (name == "wake")
        return kTakeWake;
    if (name == "play")
        return kTakePlay;
    if (name == "search")
        return kTakeSearch;
    if (name == "charge")
        return kTakeCharge;
    return 0;
}

const char* take_name(uint8_t bit)
{
    switch (bit) {
    case kTakeRide:
        return "ride";
    case kTakeWake:
        return "wake";
    case kTakePlay:
        return "play";
    case kTakeSearch:
        return "search";
    case kTakeCharge:
        return "charge";
    }
    return "?";
}

bool fetch_wanted(LrcHave have, FetchSrc from)
{
    return have == LrcHave::None || (have == LrcHave::Plain && from != FetchSrc::None && from != FetchSrc::Hand);
}

}

FetchFacts fetch_facts(const App& app, const LinkServer& link, const NetService* net, const Sys* sys, int64_t now,
                       bool ring, bool playing)
{
    FetchFacts f;
    f.s = scrob_facts(app, link, net, sys, now, ring);
    f.playing = playing;
    f.snap = app.link_snapshot();
    auto lib = [&f](uint32_t t) { return f.snap && t < f.snap->tracks() && !f.snap->track(t).kind ? t : kNone; };
    uint32_t slot = app.link_queue_slot();
    if (slot != kNone) {
        f.track = lib(app.link_track_at(slot));
        for (uint32_t i = 1; i <= kFetchAhead; i++)
            f.ahead.push_back(lib(app.link_track_at(slot + i)));
    }
    f.history = app.link_history();
    f.history_rev = app.link_history_rev();
    f.lyrics = app.prefs().fetch_lyrics;
    f.screen = app.screen_on();
    f.power = sys && sys->external_power();
    if constexpr (board::kLpaSleep) {
        if (!f.screen) {
            f.lpa_off = now - app.screen_off_at() >= kSleepAfterMs;
            SleepBlock b = app.sleep_ready(now, false);
            f.lpa_drop = b == SleepBlock::Wifi || b == SleepBlock::Scan;
        }
    }
    f.phone_lyrics = link.window_linked(proto::feature::lyrics);
    return f;
}

Fetch::Inbox::~Inbox()
{
    if (fd >= 0)
        ::close(fd);
}

Fetch::Fetch(const FetchOptions& o) : o_(o), box_(std::make_shared<Inbox>())
{
    box_->fd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    std::string t = read_small(o_.dir + "/state");
    size_t at = 0;
    while (at < t.size()) {
        size_t end = t.find('\n', at);
        std::string line = t.substr(at, end == std::string::npos ? std::string::npos : end - at);
        at = end == std::string::npos ? t.size() : end + 1;
        size_t sp = line.rfind(' ');
        if (sp != std::string::npos && sp > 0)
            curs_[line.substr(0, sp)] = (uint32_t)strtoul(line.c_str() + sp + 1, nullptr, 10);
    }
}

Fetch::~Fetch()
{
    if (req_.id && o_.net)
        o_.net->cancel(req_.id);
    if (mask_ && o_.net)
        o_.net->hold(kNetHoldFetch, false);
    if (mask_ && o_.raise)
        o_.raise(0);
}

void Fetch::add(std::unique_ptr<FetchSource> s)
{
    if (s)
        srcs_.push_back(std::move(s));
}

void Fetch::set_dev(bool quiet, bool form)
{
    quiet_ = quiet;
    form_ = quiet && form;
    if (quiet)
        wake_wants_ = false;
}

void Fetch::drain()
{
    uint64_t v;
    if (box_ && box_->fd >= 0) {
        ssize_t r = read(box_->fd, &v, sizeof v);
        (void)r;
    }
}

void Fetch::woke(int64_t now)
{
    wake_ask_ = now;
    kick_ = true;
}

Fetch::Take& Fetch::take(uint8_t bit) { return takes_[take_at(bit)]; }

void Fetch::set_take(uint8_t bit, int64_t now, const FetchFacts& f)
{
    if ((mask_ & bit) || !o_.net)
        return;
    if (!mask_) {
        if (bit == kTakeRide) {
            if (!o_.net->hold_beside(kNetHoldFetch))
                return;
        } else {
            o_.net->hold(kNetHoldFetch, true);
        }
        if (o_.raise)
            o_.raise(kScrobRingMs);
    }
    if ((bit == kTakePlay || bit == kTakeCharge) && !f.s.up && o_.scrob)
        o_.scrob->radio_took(f.s.wall);
    mask_ |= bit;
    Take& t = take(bit);
    t.down = f.s.up ? -1 : now;
    t.up_at = f.s.up ? now : -1;
    t.linked = f.s.up;
    t.brought = !f.s.up;
    t.stuck = -1;
    t.waited = false;
    if (bit == kTakeRide)
        tail_ = -1;
    log_info("funeos: fetch take %s\n", take_name(bit));
}

void Fetch::clear_take(uint8_t bit)
{
    if (!(mask_ & bit))
        return;
    mask_ &= (uint8_t)~bit;
    take(bit).stuck = -1;
    if (bit == kTakeRide)
        tail_ = -1;
    if (bit == kTakeWake)
        slice_.clear();
    if (!mask_ && o_.net)
        o_.net->hold(kNetHoldFetch, false);
    if (!mask_ && o_.raise)
        o_.raise(0);
    if (!mask_)
        ring_from_ = -1;
    log_info("funeos: fetch take %s ends\n", take_name(bit));
}

bool Fetch::no_link(uint8_t bit, int64_t now, const FetchFacts& f)
{
    Take& t = take(bit);
    if (f.s.up) {
        if (!t.linked)
            t.up_at = now;
        t.linked = true;
        t.down = -1;
        return false;
    }
    if (t.down < 0)
        t.down = now;
    return now - t.down >= kFetchJoinMs;
}

void Fetch::wait_rule(uint8_t bit, int64_t now, const FetchFacts& f)
{
    Take& t = take(bit);
    if (req_.id || req_.reading || !f.s.up || (f.s.idle && any(bit, f, now))) {
        t.stuck = -1;
        return;
    }
    if (t.stuck < 0) {
        t.stuck = now;
        return;
    }
    if (now - t.stuck < kFetchWaitMs)
        return;
    clear_take(bit);
    t.waited = true;
    t.wait_screen = f.screen;
    t.wait_gen = want_gen_;
    t.retake = pause_end(now);
    if (o_.scrob && f.s.timed) {
        int64_t c = now + (o_.scrob->radio_next_s() - f.s.wall) * 1000;
        t.retake = t.retake < 0 ? c : std::min(t.retake, c);
    }
    if (bit == kTakePlay)
        play_took_ = false;
}

bool Fetch::retake_ok(uint8_t bit, int64_t now, const FetchFacts& f)
{
    Take& t = take(bit);
    if (!t.waited)
        return true;
    if ((t.wait_screen && !f.screen) || (t.retake >= 0 && now >= t.retake) ||
        (bit == kTakeCharge && want_gen_ != t.wait_gen)) {
        t.waited = false;
        return true;
    }
    return false;
}

bool Fetch::paused(FetchSrc s, int64_t now) const
{
    const Gate& g = gates_[(size_t)s & 15];
    return g.until > now || g.denied > now;
}

int64_t Fetch::pause_end(int64_t now) const
{
    int64_t at = -1;
    for (const auto& s : srcs_) {
        const Gate& g = gates_[(size_t)s->src() & 15];
        int64_t end = std::max(g.until, g.denied);
        if (end > now && (at < 0 || end < at))
            at = end;
    }
    return at;
}

bool Fetch::lyrics_src() const
{
    return std::any_of(srcs_.begin(), srcs_.end(), [](const auto& s) { return s->kind() == FetchKind::Lyrics; });
}

bool Fetch::wanted(const Probe& p) const { return fetch_wanted(p.have, p.from); }

bool Fetch::able(const Want& w, uint8_t bit, const FetchFacts& f, int64_t now) const
{
    if (!w.probed || w.done || !card_ok_ || !lrc_ok_ || !f.lyrics || today_ < 0 || !wanted(w.p))
        return false;
    bool play = bit == kTakePlay;
    if (w.queue ? f.phone_lyrics : (play || filled_ || marks_full_))
        return false;
    if (play && w.p.have != LrcHave::None && !w.marked)
        return false;
    if (!w.queue && bit == kTakeRide && f.s.battery < kScrobBattery && !f.power)
        return false;
    if (w.p.mark && fetch_mark_live(w.p.m, today_, !w.queue, play))
        return false;
    for (size_t i = w.src; i < srcs_.size(); i++) {
        if (srcs_[i]->kind() != FetchKind::Lyrics)
            continue;
        if (!paused(srcs_[i]->src(), now))
            return true;
        if (!w.queue)
            return false;
    }
    return false;
}

bool Fetch::any(uint8_t bit, const FetchFacts& f, int64_t now) const
{
    for (const Want& w : win_)
        if (able(w, bit, f, now))
            return true;
    if (bit == kTakePlay)
        return false;
    for (const Want& w : lib_)
        if (able(w, bit, f, now))
            return true;
    return bit == kTakeCharge && (mask_ & kTakeCharge) && sweeping(f, now);
}

bool Fetch::sweeping(const FetchFacts& f, int64_t now) const
{
    if (!f.lyrics || !card_ok_ || today_ < 0 || !snap_ || lib_.size() >= kFetchProbe ||
        (!probe_job_ && (sweep_end_ || filled_ || marks_full_)))
        return false;
    for (const auto& s : srcs_)
        if (s->kind() == FetchKind::Lyrics)
            return !paused(s->src(), now);
    return false;
}

bool Fetch::admits(const Want& w, const FetchFacts& f, int64_t now) const
{
    for (uint8_t bit : {kTakeRide, kTakeWake, kTakePlay, kTakeCharge}) {
        if (!(mask_ & bit) || (bit == kTakePlay && !w.queue) || (bit == kTakeWake && form_))
            continue;
        if (bit == kTakeRide && tail_ >= 0 && w.id != hand_)
            continue;
        if (able(w, bit, f, now))
            return true;
    }
    return false;
}

Fetch::Want* Fetch::find(uint64_t id)
{
    if (!id)
        return nullptr;
    for (Want& w : win_)
        if (w.id == id)
            return &w;
    for (Want& w : lib_)
        if (w.id == id)
            return &w;
    return nullptr;
}

struct Fetch::Names : FetchNamer {
    void name(const Snapshot& s, uint32_t t, const LrcFlag& f) override;
    std::function<void(FetchItem&)> fill;
    std::vector<std::pair<std::shared_ptr<const FetchItem>, std::shared_ptr<const FetchItem>>> out;
};

void Fetch::Names::name(const Snapshot& s, uint32_t t, const LrcFlag& f)
{
    out.emplace_back();
    if (!fetch_wanted(f.have, f.from) || t >= s.tracks())
        return;
    const LibTrack& tr = s.track(t);
    auto cur = std::make_shared<FetchItem>();
    cur->id = f.id;
    cur->isrc = f.isrc;
    std::vector<std::string> mbids;
    link_item_artists(s, t, cur->artists, mbids);
    cur->title = play_text(s.str(tr.title));
    if (tr.album < s.albums())
        cur->album = s.str(s.album(tr.album).title);
    cur->dur_ms = tr.dur_ms;
    auto other = std::make_shared<FetchItem>(*cur);
    cur->artist = play_text(s.str(tr.artist));
    for (size_t i = 0; i < other->artists.size(); i++)
        other->artist += (i ? ", " : "") + other->artists[i];
    bool same = cur->artist == other->artist;
    if (fill) {
        fill(*cur);
        if (!same)
            fill(*other);
    }
    out.back().first = cur;
    out.back().second = same ? std::shared_ptr<const FetchItem>(cur) : std::shared_ptr<const FetchItem>(other);
}

FetchItem Fetch::item(const Want& w) const
{
    const std::shared_ptr<const FetchItem>& it = w.id == cur_id_ ? w.p.cur : w.p.other;
    if (it)
        return *it;
    FetchItem e;
    e.id = w.id;
    e.isrc = w.p.isrc;
    return e;
}

void Fetch::read_list()
{
    std::string path = o_.dev + "/fetchonly";
    only_on_ = access(path.c_str(), F_OK) == 0;
    std::string t = only_on_ ? read_small(path) : std::string();
    if (t == only_text_)
        return;
    only_text_ = t;
    only_.clear();
    only_takes_ = kTakesAll;
    size_t at = 0;
    bool first = true;
    while (at < t.size()) {
        size_t end = t.find('\n', at);
        std::string line = trim(t.substr(at, end == std::string::npos ? std::string::npos : end - at));
        at = end == std::string::npos ? t.size() : end + 1;
        if (line.empty())
            continue;
        if (first && line.rfind("takes ", 0) == 0) {
            only_takes_ = 0;
            size_t p = 6;
            while (p < line.size()) {
                size_t q = line.find(' ', p);
                only_takes_ |= take_of(line.substr(p, q == std::string::npos ? std::string::npos : q - p));
                p = q == std::string::npos ? line.size() : q + 1;
            }
        } else {
            only_.insert(line);
        }
        first = false;
    }
}

bool Fetch::only(uint32_t t) const
{
    if (!only_on_)
        return true;
    PathRec pr;
    return snap_ && snap_->path(t, pr) && only_.count(pr.path);
}

void Fetch::reset(const FetchFacts& f)
{
    if (f.s.key != card_) {
        if (!card_.empty()) {
            curs_[card_] = sweep_i_;
            curs_dirty_ = true;
        }
        card_ = f.s.key;
        auto it = curs_.find(card_);
        sweep_i_ = it != curs_.end() ? it->second : 0;
    }
    if (req_.id && o_.net) {
        o_.net->cancel(req_.id);
        req_ = Req();
    }
    snap_ = f.snap;
    probed_.assign(snap_ ? snap_->tracks() : 0, false);
    win_.clear();
    win_t_.clear();
    lib_.clear();
    slice_.clear();
    hist_t_.clear();
    hist_rev_ = 0;
    sweep_h_ = 0;
    sweep_end_ = false;
    probe_job_ = 0;
    hand_ = 0;
    want_gen_++;
}

void Fetch::window(const FetchFacts& f)
{
    if (!snap_)
        return;
    std::vector<uint32_t> ts;
    auto add = [&](uint32_t t) {
        if (t < snap_->tracks() && std::find(ts.begin(), ts.end(), t) == ts.end())
            ts.push_back(t);
    };
    add(f.track);
    for (uint32_t t : f.ahead)
        add(t);
    if (ts == win_t_)
        return;
    win_t_ = ts;
    read_list();
    std::vector<Want> next;
    for (uint32_t t : ts) {
        if (!only(t))
            continue;
        uint64_t id = snap_->track(t).id;
        auto w = std::find_if(win_.begin(), win_.end(), [id](const Want& x) { return x.id == id; });
        auto l = std::find_if(lib_.begin(), lib_.end(), [id](const Want& x) { return x.id == id; });
        if (w != win_.end()) {
            next.push_back(std::move(*w));
            w->id = 0;
        } else if (l != lib_.end()) {
            next.push_back(std::move(*l));
            lib_.erase(l);
        } else {
            Want n;
            n.id = id;
            n.track = t;
            next.push_back(std::move(n));
        }
        next.back().queue = true;
    }
    for (Want& w : win_)
        if (w.id && w.probed && !w.done && wanted(w.p)) {
            w.queue = false;
            lib_.push_front(std::move(w));
        }
    win_ = std::move(next);
    want_gen_++;
}

void Fetch::probe(int64_t now, const FetchFacts& f)
{
    if (probe_back_) {
        probe_back_ = false;
        probe_at_ = now + kFetchPollMs;
    }
    if (probe_job_ || now < probe_at_ || !snap_ || !o_.art || quiet_ || !f.s.radio_ok || !f.lyrics || !card_ok_ ||
        today_ < 0 || !lyrics_src())
        return;
    std::vector<uint32_t> ts;
    if (!f.phone_lyrics)
        for (const Want& w : win_)
            if (!w.probed && !w.asked && w.track < probed_.size())
                ts.push_back(w.track);
    bool win = !ts.empty();
    bool lib = !win && lib_.size() < kFetchProbe && !filled_ && !marks_full_ && !sweep_end_;
    if ((!win && !lib) || !o_.art->idle())
        return;
    if (win)
        for (Want& w : win_)
            if (!w.probed)
                w.asked = true;
    bool hist = lib && f.history && hist_rev_ != f.history_rev;
    probe_h_ = sweep_h_;
    probe_i_ = sweep_i_;
    lib_probe_ = lib && !hist;
    probe_hist_ = hist;
    if (lib_probe_) {
        read_list();
        auto add = [&](uint32_t t) {
            if (t < probed_.size() && !probed_[t] && !snap_->track(t).kind && only(t))
                ts.push_back(t);
        };
        while (ts.size() < kFetchProbe && sweep_h_ < hist_t_.size())
            add(hist_t_[sweep_h_++]);
        while (ts.size() < kFetchProbe && sweep_i_ < snap_->music_tracks())
            add(snap_->song_order(sweep_i_++));
        if (sweep_h_ >= hist_t_.size() && sweep_i_ >= snap_->music_tracks())
            sweep_end_ = true;
        curs_[card_] = sweep_end_ ? 0 : sweep_i_;
        curs_dirty_ = true;
    }
    if (ts.empty() && !hist)
        return;
    for (uint32_t t : ts)
        probed_[t] = true;
    LrcJob j;
    j.kind = LrcJob::Probe;
    j.id = ++job_;
    j.fetch = true;
    j.snap = snap_;
    j.tracks = ts;
    j.card = card_;
    j.wall = wall_;
    if (hist) {
        j.ids = *f.history;
        probe_rev_ = f.history_rev;
    } else {
        names_ = std::make_shared<Names>();
        names_->fill = o_.names;
        j.namer = names_;
    }
    probe_job_ = j.id;
    probe_t_ = std::move(ts);
    o_.art->lyrics(std::move(j));
}

void Fetch::probe_done(const LrcDone& d)
{
    if (!probe_job_ || d.id != probe_job_)
        return;
    probe_job_ = 0;
    std::shared_ptr<Names> names = std::move(names_);
    if (d.code == LrcCode::Busy || d.code == LrcCode::Stale) {
        for (uint32_t t : probe_t_)
            if (t < probed_.size())
                probed_[t] = false;
        for (Want& w : win_)
            if (!w.probed)
                w.asked = false;
        probe_back_ = true;
        if (lib_probe_) {
            sweep_h_ = probe_h_;
            sweep_i_ = probe_i_;
            sweep_end_ = false;
        }
        return;
    }
    if (probe_hist_) {
        hist_t_ = d.hist;
        hist_rev_ = probe_rev_;
        sweep_h_ = 0;
        return;
    }
    for (size_t i = 0; i < d.flags.size(); i++) {
        const LrcFlag& fl = d.flags[i];
        Probe p;
        p.have = fl.have;
        p.from = fl.from;
        p.isrc = fl.isrc;
        if (names && i < names->out.size()) {
            p.cur = names->out[i].first;
            p.other = names->out[i].second;
        }
        for (size_t k = 0; k < d.recs.size() && k < d.of.size(); k++) {
            if (d.of[k] != i)
                continue;
            if (d.recs[k].req) {
                p.reqs.push_back(d.recs[k]);
            } else {
                p.mark = true;
                p.m = d.recs[k];
            }
        }
        if (Want* w = find(fl.id)) {
            if (!w->probed) {
                w->p = std::move(p);
                w->probed = true;
                want_gen_++;
            }
            continue;
        }
        if (!wanted(p) || (p.mark && fetch_mark_live(p.m, today_, true, false)) || !snap_)
            continue;
        auto t = std::find_if(probe_t_.begin(), probe_t_.end(),
                              [&](uint32_t x) { return x < snap_->tracks() && snap_->track(x).id == fl.id; });
        if (t == probe_t_.end())
            continue;
        Want n;
        n.id = fl.id;
        n.track = *t;
        n.probed = true;
        n.p = std::move(p);
        lib_.push_back(std::move(n));
        want_gen_++;
    }
}

void Fetch::tick(int64_t now, const FetchFacts& f)
{
    kick_ = false;
    now_ = now;
    wall_ = f.s.timed ? f.s.wall : 0;
    int today = f.s.timed ? fetch_day(f.s.wall) : -1;
    if (today != today_)
        want_gen_++;
    today_ = today;
    for (;;) {
        NetDone d;
        {
            std::lock_guard<std::mutex> l(box_->mu);
            if (box_->done.empty())
                break;
            d = std::move(box_->done.front());
            box_->done.pop_front();
        }
        got(now, d);
    }
    if (f.s.key != card_ || f.snap != snap_)
        reset(f);
    card_ok_ = f.s.card && o_.art && !o_.art->fetch_stopped() && o_.art->fetch_room() == FetchRoom::Room;
    filled_ = !o_.art || o_.art->lrc_filled();
    marks_full_ = !o_.art || o_.art->marks_full();
    lrc_ok_ = o_.art && o_.art->lrc_ready();
    if (f.s.up && !up_) {
        up_at_ = now;
        for (Gate& g : gates_)
            g.fails = 0;
    }
    up_ = f.s.up;
    if (mask_ && f.s.up && !f.s.ring && ring_from_ < 0)
        ring_from_ = now;
    if (f.s.ring)
        ring_from_ = -1;
    window(f);
    probe(now, f);
    lib_.erase(std::remove_if(lib_.begin(), lib_.end(),
                              [this](const Want& w) { return w.done && w.id != req_.want; }),
               lib_.end());
    takes(now, f);
    step(now, f);
    save(now);
}

void Fetch::takes(int64_t now, const FetchFacts& f)
{
    if (req_.id && (quiet_ || !f.lyrics)) {
        o_.net->cancel(req_.id);
        req_ = Req();
    }
    bool hard = quiet_ || f.s.storage || f.s.netoff || !f.s.radio_ok;
    bool busy = req_.id || req_.reading;
    bool low = f.s.battery < kScrobBattery && !f.power;
    bool cadence = !o_.scrob || o_.scrob->radio_take_ok(f.s.wall);
    bool others = o_.net && ((o_.net->holds() & ~kNetHoldFetch) || o_.net->page());
    if (mask_ & kTakeRide) {
        Want* hand = find(hand_);
        if (hard || f.s.sleep)
            clear_take(kTakeRide);
        else if (others && (busy || any(kTakeRide, f, now)))
            tail_ = -1;
        else if (others)
            clear_take(kTakeRide);
        else if (tail_ < 0)
            tail_ = now + kFetchTailMs;
        else if (now >= tail_ || (!busy && !(hand && able(*hand, kTakeRide, f, now))))
            clear_take(kTakeRide);
    } else if (others && !hard && !f.s.sleep && (only_takes_ & kTakeRide) && any(kTakeRide, f, now)) {
        set_take(kTakeRide, now, f);
    }
    if (wake_ask_ >= 0) {
        if ((form_ || wake_wants_) && !f.s.bt_audio && (only_takes_ & kTakeWake)) {
            slice_.clear();
            for (const Want& w : win_)
                if (able(w, kTakeWake, f, now))
                    slice_.push_back(w.id);
            for (const Want& w : lib_)
                if (able(w, kTakeWake, f, now))
                    slice_.push_back(w.id);
            set_take(kTakeWake, now, f);
            wake_at_ = wake_ask_;
        }
        wake_ask_ = -1;
    }
    if (mask_ & kTakeWake) {
        bool gone = no_link(kTakeWake, now, f);
        bool left = form_ || std::any_of(slice_.begin(), slice_.end(), [&](uint64_t id) {
                        const Want* w = find(id);
                        return w && able(*w, kTakeWake, f, now);
                    });
        if ((quiet_ && !form_) || f.s.storage || f.s.netoff || !f.s.radio_ok || f.s.sleep || !left ||
            (f.s.bt_audio && take(kTakeWake).brought) || now - wake_at_ >= kFetchWakeMs ||
            (!f.s.idle_long && !busy) || gone)
            clear_take(kTakeWake);
        else if (!form_)
            wait_rule(kTakeWake, now, f);
    }
    uint64_t cur = snap_ && f.track < snap_->tracks() ? snap_->track(f.track).id : 0;
    if (cur != cur_id_) {
        cur_id_ = cur;
        play_took_ = false;
    }
    bool live = f.playing || (mask_ & kTakePlay);
    const Want* cw = live && !win_.empty() && cur && win_[0].id == cur ? &win_[0] : nullptr;
    if (mask_ & kTakePlay) {
        Take& t = take(kTakePlay);
        bool gone = no_link(kTakePlay, now, f), miss = !t.linked;
        if (f.s.bt_audio && t.brought) {
            clear_take(kTakePlay);
            play_took_ = false;
        } else if (hard || !cw || !able(*cw, kTakePlay, f, now) || (board::kLpaSleep && f.lpa_drop) ||
                   (t.up_at >= 0 && now - t.up_at >= kFetchAskMs)) {
            clear_take(kTakePlay);
        } else if (gone) {
            clear_take(kTakePlay);
            if (miss && o_.scrob)
                o_.scrob->radio_missed();
        } else {
            wait_rule(kTakePlay, now, f);
        }
    } else if (!play_took_ && cw && !hard && !f.s.bt_audio && f.s.timed && !low &&
               !(board::kLpaSleep && f.lpa_off) && (only_takes_ & kTakePlay) && able(*cw, kTakePlay, f, now) &&
               cadence && retake_ok(kTakePlay, now, f)) {
        set_take(kTakePlay, now, f);
        play_took_ = (mask_ & kTakePlay) != 0;
    }
    power_at_ = !f.power ? -1 : power_at_ < 0 ? now : power_at_;
    if (mask_ & kTakeCharge) {
        Take& t = take(kTakeCharge);
        bool gone = no_link(kTakeCharge, now, f), miss = !t.linked;
        if (!f.power) {
            clear_take(kTakeCharge);
            Want* w = find(req_.want);
            if (req_.id && (!w || !admits(*w, f, now))) {
                o_.net->cancel(req_.id);
                req_ = Req();
            }
            if (o_.scrob)
                o_.scrob->radio_missed();
        } else if (hard || !any(kTakeCharge, f, now) || (f.s.bt_audio && t.brought)) {
            clear_take(kTakeCharge);
        } else if (gone) {
            clear_take(kTakeCharge);
            if (miss && o_.scrob)
                o_.scrob->radio_missed();
        } else {
            wait_rule(kTakeCharge, now, f);
        }
    } else if (power_at_ >= 0 && now - power_at_ >= kFetchPowerMs && !hard && !f.s.bt_audio &&
               (only_takes_ & kTakeCharge) && any(kTakeCharge, f, now) && cadence && retake_ok(kTakeCharge, now, f)) {
        set_take(kTakeCharge, now, f);
    }
    wake_wants_ = kFetchWake && !quiet_ && card_ok_ && !f.power && !f.s.bt_audio && f.s.battery >= kScrobBattery &&
                  (only_takes_ & kTakeWake) && any(kTakeWake, f, now);
}

void Fetch::step(int64_t now, const FetchFacts& f)
{
    wait_at_ = -1;
    if (!mask_ || req_.id || req_.reading || quiet_ || !f.s.up || !o_.net || !o_.net->up() || o_.net->down() ||
        !o_.art || !o_.art->lrc_ready() || !f.s.idle)
        return;
    if (!f.s.ring && (ring_from_ < 0 || now - ring_from_ < kScrobRingWaitMs))
        return;
    if (!o_.net->clock().tls_known() && (up_at_ < 0 || now - up_at_ < o_.net->sntp_wait_ms()))
        return;
    Want* w = nullptr;
    for (Want& x : win_)
        if (!w && admits(x, f, now) && (x.has_a || prepare(x, now)))
            w = &x;
    for (Want& x : lib_)
        if (!w && admits(x, f, now) && (x.has_a || prepare(x, now)))
            w = &x;
    if (!w)
        return;
    auto h = host_at_.find(w->a_host);
    if (h != host_at_.end() && now < h->second) {
        wait_at_ = h->second;
        return;
    }
    long need = (long)((w->a.req.body_cap + (uint64_t)kFetchTlsBytes + w->a.parse) >> 10) + 1;
    if (o_.room && o_.room() < need)
        return;
    submit(*w, now);
}

bool Fetch::prepare(Want& w, int64_t now)
{
    for (size_t n = 0; n <= kFetchSkips + srcs_.size(); n++) {
        if (w.done)
            return false;
        if (w.asks >= kFetchTrackAsks) {
            end_want(w);
            return false;
        }
        while (w.src < srcs_.size() && srcs_[w.src]->kind() != FetchKind::Lyrics)
            w.src++;
        if (w.src >= srcs_.size()) {
            end_want(w);
            return false;
        }
        FetchSource& s = *srcs_[w.src];
        if (paused(s.src(), now)) {
            if (!w.queue)
                return false;
            w.failed = true;
            next_src(w);
            continue;
        }
        if (!w.chain)
            w.chain = s.chain(item(w));
        FetchAsk a;
        if (!w.chain || !w.chain->next(a)) {
            next_src(w);
            continue;
        }
        if (a.req.url.rfind("http://", 0) == 0)
            a.req.url = "https://" + a.req.url.substr(7);
        Url u;
        if (!url_parse(a.req.url, u) || !u.tls())
            continue;
        uint64_t key = req_key(a.req);
        if (std::any_of(w.p.reqs.begin(), w.p.reqs.end(), [key](const FetchRec& r) { return r.req == key; }))
            continue;
        w.a = std::move(a);
        w.a_key = key;
        w.a_host = u.host;
        w.a_left = s.tries();
        w.has_a = true;
        return true;
    }
    return false;
}

void Fetch::submit(Want& w, int64_t now)
{
    FetchSource& s = *srcs_[w.src];
    HttpRequest r = w.a.req;
    r.cls = NetClass::Art;
    r.prio = kPrioReport;
    r.max_idle_ms = kFetchConnIdleMs;
    auto sink = std::make_shared<Body>();
    std::shared_ptr<Inbox> box = box_;
    uint64_t id = o_.net->submit(std::move(r), sink, [box](const NetDone& d) {
        {
            std::lock_guard<std::mutex> l(box->mu);
            box->done.push_back(d);
        }
        uint64_t one = 1;
        if (box->fd >= 0) {
            ssize_t n = ::write(box->fd, &one, sizeof one);
            (void)n;
        }
    });
    req_ = Req();
    req_.id = id;
    req_.want = w.id;
    req_.sink = std::move(sink);
    int64_t& at = host_at_[w.a_host];
    at = std::max(at, now + s.gap_ms(w.a_host));
    if (w.a_left == s.tries())
        w.asks++;
    hand_ = w.id;
}

void Fetch::got(int64_t now, NetDone& d)
{
    if (!req_.id || d.id != req_.id)
        return;
    std::shared_ptr<Body> sink = std::move(req_.sink);
    uint64_t wid = req_.want;
    req_ = Req();
    Want* w = find(wid);
    if (!w || !w->has_a || d.result == NetResult::Cancelled || w->src >= srcs_.size())
        return;
    FetchSource& s = *srcs_[w->src];
    Gate& g = gates_[(size_t)s.src() & 15];
    int st = d.resp.status;
    if (d.over_cap) {
        w->has_a = false;
        return;
    }
    if (d.result != NetResult::Ok || st >= 500 || st < 100) {
        if (st == 503 && retry(*w, s, d, now))
            return;
        fail(*w, true, now);
        return;
    }
    if (st == 429) {
        if (!retry(*w, s, d, now))
            fail(*w, true, now);
        return;
    }
    if (st == 401 || st == 403) {
        g.denied = now + kFetchDenyMs;
        fail(*w, false, now);
        return;
    }
    g.fails = 0;
    read_job(*w, st, std::move(sink->text));
}

bool Fetch::retry(Want& w, const FetchSource& s, const NetDone& d, int64_t now)
{
    int64_t after = api_wait_s(d.resp, false);
    if (after > kFetchRetryMaxS || --w.a_left <= 0)
        return false;
    int64_t wait = after > 0 ? after * 1000 : kFetchBackoffMs << (s.tries() - w.a_left - 1);
    int j = s.jitter_pct();
    if (j > 0)
        wait += wait * (int64_t)(rnd64() % (uint64_t)(j + 1)) / 100;
    int64_t& at = host_at_[w.a_host];
    at = std::max(at, now + wait);
    return true;
}

void Fetch::fail(Want& w, bool count, int64_t now)
{
    if (w.src < srcs_.size()) {
        Gate& g = gates_[(size_t)srcs_[w.src]->src() & 15];
        if (count && ++g.fails >= kFetchTrip) {
            g.fails = 0;
            g.until = now + kFetchTripMs;
        }
    }
    w.failed = true;
    next_src(w);
}

void Fetch::next_src(Want& w)
{
    w.has_a = false;
    w.chain.reset();
    w.src++;
    while (w.src < srcs_.size() && srcs_[w.src]->kind() != FetchKind::Lyrics)
        w.src++;
    if (w.src >= srcs_.size())
        end_want(w);
}

void Fetch::read_job(Want& w, int status, std::string body)
{
    LrcJob j;
    j.kind = LrcJob::Read;
    j.id = ++job_;
    j.fetch = true;
    j.snap = snap_;
    j.tracks = {w.track};
    j.card = card_;
    j.wall = wall_;
    j.reader = w.chain;
    j.status = status;
    j.data = std::move(body);
    j.req = w.a_key;
    j.src = srcs_[w.src]->src();
    w.has_a = false;
    req_.reading = true;
    req_.job = j.id;
    req_.want = w.id;
    o_.art->lyrics(std::move(j));
}

void Fetch::lrc_done(const LrcDone& d)
{
    kick_ = true;
    if (d.kind == LrcJob::Probe) {
        probe_done(d);
        return;
    }
    if (!req_.reading || d.id != req_.job)
        return;
    uint64_t wid = req_.want;
    req_ = Req();
    Want* w = find(wid);
    if (!w)
        return;
    if (d.code == LrcCode::Busy || d.code == LrcCode::Stale) {
        w->done = true;
        return;
    }
    if (d.read == FetchVerdict::Failed) {
        fail(*w, true, now_);
        return;
    }
    if (d.kind != LrcJob::PutIfAbsent)
        return;
    bool copy = w->p.have == LrcHave::Plain;
    if (!d.flags.empty()) {
        w->p.have = d.flags[0].have;
        w->p.from = d.flags[0].from;
    }
    if (d.code == LrcCode::TooBig) {
        next_src(*w);
        return;
    }
    if (w->p.have == LrcHave::Plain && (d.code == LrcCode::Ok || (d.code == LrcCode::Synced && copy))) {
        if (!w->marked)
            mark(*w);
        w->marked = true;
        return;
    }
    w->done = true;
}

void Fetch::end_want(Want& w)
{
    if (!w.failed && !w.marked)
        mark(w);
    w.done = true;
    w.has_a = false;
    w.chain.reset();
}

void Fetch::mark(const Want& w)
{
    if (!o_.art || !snap_)
        return;
    LrcJob j;
    j.kind = LrcJob::Mark;
    j.id = ++job_;
    j.fetch = true;
    j.snap = snap_;
    j.tracks = {w.track};
    j.card = card_;
    j.wall = wall_;
    o_.art->lyrics(std::move(j));
}

int64_t Fetch::due(int64_t now) const
{
    int64_t w = -1;
    auto at_most = [&](int64_t t) {
        if (t > now && (w < 0 || t < w))
            w = t;
    };
    if (mask_)
        at_most(now + kFetchPollMs);
    at_most(wait_at_);
    at_most(probe_at_);
    for (const Take& t : takes_)
        if (t.waited)
            at_most(t.retake);
    if (tail_ >= 0)
        at_most(tail_);
    if (power_at_ >= 0 && !(mask_ & kTakeCharge))
        at_most(power_at_ + kFetchPowerMs);
    return w;
}

void Fetch::save(int64_t now, bool force)
{
    if (!curs_dirty_ || !o_.persist || (!force && now - saved_at_ < kFetchSaveMs))
        return;
    curs_dirty_ = false;
    saved_at_ = now;
    std::string t;
    for (const auto& c : curs_)
        t += c.first + " " + std::to_string(c.second) + "\n";
    std::string dir = o_.dir;
    o_.persist->call([dir, t]() {
        mkdirs(dir);
        write_atomic(dir + "/state", t.data(), t.size(), "", 0600);
    });
}

}
