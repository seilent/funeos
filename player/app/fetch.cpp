#include "fetch.h"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <strings.h>
#include <sys/eventfd.h>
#include <unistd.h>

#include "../core/log.h"
#include "../core/rand.h"
#include "../lib/index.h"
#include "../lib/library.h"
#include "../lib/persist.h"
#include "../lib/playlog.h"
#include "../lib/section.h"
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

bool digits(const std::string& s, size_t most)
{
    return !s.empty() && s.size() <= most &&
           std::all_of(s.begin(), s.end(), [](char c) { return c >= '0' && c <= '9'; });
}

bool max_line(const std::string& s)
{
    return s.size() >= 4 && strncasecmp(s.c_str(), "max", 3) == 0 && (s[3] == ' ' || s[3] == '\t') &&
           s.find('/') == std::string::npos;
}

int64_t max_value(const std::string& s)
{
    size_t i = 3;
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t'))
        i++;
    std::string n = s.substr(i);
    return s.compare(0, 3, "max") == 0 && i > 3 && digits(n, 9) ? (int64_t)strtoll(n.c_str(), nullptr, 10) : -1;
}

const char* kind_name(FetchKind k)
{
    return k == FetchKind::Artist ? "artist" : k == FetchKind::Cover ? "cover" : "lyrics";
}

std::string idle_names(uint8_t m)
{
    static const std::pair<uint8_t, const char*> names[] = {
        {kIdleInput, "input"}, {kIdleFinger, "finger"}, {kIdleSettle, "settle"}, {kIdleOver, "over"},
        {kIdleHome, "home"},   {kIdlePage, "page"},     {kIdleNp, "np"},         {kIdleSaver, "saver"}};
    std::string s;
    for (const auto& n : names) {
        if (!(m & n.first))
            continue;
        if (!s.empty())
            s += ',';
        s += n.second;
    }
    return s.empty() ? "none" : s;
}

bool fetch_serves(const FetchSource& s, FetchKind k, bool again)
{
    return s.kind() == k && (!again || s.src() == FetchSrc::Lrclib);
}

uint64_t want_id(FetchKind k, uint64_t key) { return key * 4 + (uint64_t)k; }

int art_at(FetchKind k) { return k == FetchKind::Cover ? 1 : 0; }

constexpr const char* kArtCurs[] = {"/artist", "/cover"};

int want_cap(FetchKind k)
{
    return k == FetchKind::Artist ? kFetchArtistAsks : k == FetchKind::Cover ? kFetchAlbumAsks : kFetchTrackAsks;
}

}

JNum jnum(const std::string& t)
{
    JNum n;
    n.on = true;
    if (t.find_first_of(".eE") == std::string::npos) {
        errno = 0;
        long long x = strtoll(t.c_str(), nullptr, 10);
        if (errno != ERANGE) {
            n.l = x;
            n.d = (double)x;
            return n;
        }
    }
    n.d = strtod(t.c_str(), nullptr);
    if (std::isnan(n.d))
        n.l = 0;
    else if (n.d >= 9223372036854775807.0)
        n.l = INT64_MAX;
    else if (n.d <= -9223372036854775808.0)
        n.l = INT64_MIN;
    else
        n.l = (int64_t)n.d;
    return n;
}

bool status_ok(int status) { return status >= 200 && status <= 299; }

FetchFacts fetch_facts(const App& app, const LinkServer& link, const NetService* net, const Sys* sys, int64_t now,
                       bool ring, bool playing)
{
    FetchFacts f;
    f.s = scrob_facts(app, link, net, sys, now, ring);
    f.s.card = app.link_fetch_key(f.s.key);
    int64_t wall = net ? net->clock().local_s(f.s.timed, f.guess) : -1;
    if (wall >= 0) {
        f.s.wall = wall;
        f.s.timed = true;
    }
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
            f.lpa_off = now - app.screen_off_at() >= kFetchDarkMs;
            SleepBlock b = app.sleep_ready(now, false);
            f.lpa_drop = f.lpa_off && (b == SleepBlock::Wifi || b == SleepBlock::Scan);
        }
    }
    f.phone_lyrics = link.window_linked(proto::feature::lyrics);
    f.photos = app.prefs().fetch_art;
    f.artist_photo = app.prefs().artist_photo;
    f.phone_image = link.window_linked(proto::feature::image) && f.s.key != kFetchArea;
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
    if ((mask_ || linger_) && o_.net)
        o_.net->hold(kNetHoldFetch, false);
    if ((mask_ || linger_) && o_.raise)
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
        linger_brought_ = false;
        reasked_ = false;
    }
    if ((bit == kTakePlay || bit == kTakeCharge) && !f.s.up && o_.scrob)
        o_.scrob->radio_took(f.s.wall);
    mask_ |= bit;
    linger_ = false;
    Take& t = take(bit);
    t.down = f.s.up ? -1 : now;
    t.up_at = f.s.up ? now : -1;
    t.linked = f.s.up;
    t.brought = !f.s.up;
    linger_brought_ = linger_brought_ || t.brought;
    t.stuck = -1;
    t.waited = false;
    if (bit == kTakeRide)
        tail_ = -1;
    log_info("funeos: fetch take %s\n", take_name(bit));
}

void Fetch::clear_take(uint8_t bit, const char* why, bool cut)
{
    if (!(mask_ & bit))
        return;
    mask_ &= (uint8_t)~bit;
    take(bit).stuck = -1;
    if (bit == kTakeRide)
        tail_ = -1;
    if (bit == kTakeWake)
        slice_.clear();
    if (!mask_ && req_.id && cut && o_.net) {
        o_.net->cancel(req_.id);
        req_ = Req();
    }
    if (!mask_ && req_.id)
        linger_ = true;
    else if (!mask_)
        unhold();
    log_info("funeos: fetch end %s %s\n", take_name(bit), why);
    log_info("funeos: fetch take %s ends\n", take_name(bit));
}

void Fetch::unhold()
{
    if (o_.net)
        o_.net->hold(kNetHoldFetch, false);
    if (o_.raise)
        o_.raise(0);
    ring_from_ = -1;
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
    auto say = [&](const char* what) {
        if (log_info_on())
            log_info("funeos: fetch wait %s %s idle %d any %d terms %s\n", take_name(bit), what, f.s.idle,
                     any(bit, f, now), idle_names(f.s.idle_terms).c_str());
    };
    if (req_.id || req_.reading || !f.s.up || (f.s.idle && !mem_short_ && any(bit, f, now))) {
        if (t.stuck >= 0)
            say("reset");
        t.stuck = -1;
        return;
    }
    if (t.stuck < 0) {
        t.stuck = now;
        t.terms = f.s.idle_terms;
        say("start");
        return;
    }
    if (f.s.idle_terms != t.terms) {
        t.terms = f.s.idle_terms;
        say("terms");
    }
    if (now - t.stuck < kFetchWaitMs)
        return;
    say("clear");
    clear_take(bit, "wait", false);
    t.waited = true;
    t.wait_screen = f.screen;
    t.wait_gen = want_gen_;
    t.retake = pause_end(now);
    if (o_.scrob && f.s.timed) {
        int64_t c = now + (o_.scrob->radio_next_s(f.s.wall) - f.s.wall) * 1000;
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

Fetch::Gate& Fetch::gate_of(const Want& w)
{
    return w.a_own != FetchSrc::None ? gates_[(size_t)w.a_own & 15] : host_gates_[w.a_host];
}

bool Fetch::held(const Want& w, int64_t now) const
{
    if (w.a_own != FetchSrc::None)
        return paused(w.a_own, now);
    auto it = host_gates_.find(w.a_host);
    return it != host_gates_.end() && (it->second.until > now || it->second.denied > now);
}

int64_t Fetch::pause_end(int64_t now) const
{
    int64_t at = -1;
    auto add = [&](const Gate& g) {
        int64_t end = std::max(g.until, g.denied);
        if (end > now && (at < 0 || end < at))
            at = end;
    };
    for (const auto& s : srcs_)
        add(gates_[(size_t)s->src() & 15]);
    for (const auto& h : host_gates_)
        add(h.second);
    return at;
}

bool Fetch::kind_set(FetchKind k, const FetchFacts& f) const
{
    return k == FetchKind::Lyrics ? f.lyrics : f.photos && (k == FetchKind::Cover || f.artist_photo);
}

bool Fetch::kind_on(FetchKind k, const FetchFacts& f) const
{
    return kind_set(k, f) && std::any_of(srcs_.begin(), srcs_.end(), [k](const auto& s) { return s->kind() == k; });
}

bool Fetch::lib_on(FetchKind k, const FetchFacts& f) const
{
    if (!kind_on(k, f) || marks_full_)
        return false;
    if (k == FetchKind::Lyrics)
        return !filled_;
    return !f.phone_image && (k == FetchKind::Artist || !cover_filled_);
}

bool Fetch::wanted(const Want& w) const
{
    return w.kind != FetchKind::Lyrics || lrc_wanted(w.p.have, w.p.from, w.p.again);
}

void Fetch::look_step(int64_t now, const FetchFacts& f)
{
    look_ = kNone;
    if (!f.s.up && !(mask_ & kTakePlay))
        return;
    for (const Want& w : win_)
        if (w.kind == FetchKind::Lyrics && w.queue && w.track == f.track && !w.failed &&
            (unprobed(w, f) || able(w, kTakePlay, f, now) || (w.id && !w.done && w.id == req_.want)))
            look_ = f.track;
}

bool Fetch::unprobed(const Want& w, const FetchFacts& f) const
{
    return !w.done && !w.probed && kind_on(w.kind, f) &&
           !(w.kind == FetchKind::Lyrics ? f.phone_lyrics : f.phone_image && (w.kind == FetchKind::Artist || !w.queue));
}

bool Fetch::able(const Want& w, uint8_t bit, const FetchFacts& f, int64_t now) const
{
    if (!w.probed || w.done || !card_ok_ || !lrc_ok_ || !kind_set(w.kind, f) || today_ < 0 || !wanted(w) ||
        (bounded() && !(w.id && w.id == req_.want)))
        return false;
    if (w.roomless && w.room_gen == room_gen_)
        return false;
    if (w.has_a && held(w, now))
        return false;
    bool play = bit == kTakePlay, lyr = w.kind == FetchKind::Lyrics;
    if (w.queue ? (lyr ? f.phone_lyrics : w.kind == FetchKind::Artist && f.phone_image) : (play || !lib_on(w.kind, f)))
        return false;
    if (play && lyr && w.p.have != LrcHave::None && !w.marked)
        return false;
    if (!w.queue && bit == kTakeRide && f.s.battery < kScrobBattery && !f.power)
        return false;
    if (w.p.mark && fetch_mark_live(w.p.m, today_, guess_, !w.queue, play))
        return false;
    for (size_t i = w.src; i < srcs_.size(); i++) {
        if (!fetch_serves(*srcs_[i], w.kind, w.p.again))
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
    if (!card_ok_ || today_ < 0 || !snap_ || bounded())
        return false;
    for (FetchKind k : {FetchKind::Lyrics, FetchKind::Artist, FetchKind::Cover}) {
        bool lyr = k == FetchKind::Lyrics;
        if (!kind_on(k, f) || lib_count(k) >= kFetchProbe ||
            (!probe_job_ && (!lib_on(k, f) || (lyr ? sweep_end_ : art_end_[art_at(k)]))))
            continue;
        auto s = std::find_if(srcs_.begin(), srcs_.end(), [k](const auto& x) { return x->kind() == k; });
        if (s != srcs_.end() && !paused((*s)->src(), now))
            return true;
    }
    return false;
}

size_t Fetch::lib_count(FetchKind k) const
{
    return (size_t)std::count_if(lib_.begin(), lib_.end(), [k](const Want& w) { return w.kind == k; });
}

uint8_t Fetch::admits(const Want& w, const FetchFacts& f, int64_t now) const
{
    for (uint8_t bit : {kTakeRide, kTakeWake, kTakePlay, kTakeCharge}) {
        if (!(mask_ & bit) || (bit == kTakePlay && !w.queue) || (bit == kTakeWake && form_))
            continue;
        if (bit == kTakeRide && tail_ >= 0 && w.id != hand_)
            continue;
        if (able(w, bit, f, now))
            return bit;
    }
    return 0;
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
    if (!lrc_wanted(f.have, f.from, f.again) || t >= s.tracks())
        return;
    const LibTrack& tr = s.track(t);
    auto cur = std::make_shared<FetchItem>();
    cur->id = f.id;
    cur->isrc = f.isrc;
    cur->again = f.again;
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

std::vector<std::string> Fetch::songs_of(uint32_t track, const std::string& artist) const
{
    std::vector<std::string> out;
    if (!snap_ || track >= snap_->tracks())
        return out;
    const Snapshot& s = *snap_;
    std::string name = lyric_artist_key(artist);
    std::vector<std::string> keys{name, std::string()};
    auto add = [&](uint32_t t) {
        std::string title = lyric_clean(play_text(s.str(s.track(t).title)), artist).title;
        std::string key = lyric_artist_key(title);
        if (std::find(keys.begin(), keys.end(), key) != keys.end())
            return;
        keys.push_back(key);
        out.push_back(title);
    };
    add(track);
    for (uint32_t k = s.track(track).artist_first; k < s.track_artists_end(track); k++) {
        uint32_t a = s.track_artist(k);
        if (artist != s.str(s.artist(a).name))
            continue;
        uint32_t n = s.artist_music(a);
        for (bool other : {true, false}) {
            uint32_t looks = 0;
            for (uint32_t i = 0; i < n && looks < kFetchSongWalk && out.size() < kFetchSongs; i++) {
                uint32_t t = s.artist_track(s.artist(a).first + i);
                if (other && s.track(t).album == s.track(track).album)
                    continue;
                add(t);
                looks++;
            }
        }
        break;
    }
    return out;
}

FetchItem Fetch::item(const Want& w) const
{
    if (w.kind != FetchKind::Lyrics) {
        FetchItem e;
        e.kind = w.kind;
        e.id = w.id;
        e.ids = w.ids;
        if (w.kind == FetchKind::Artist) {
            e.artist = w.name;
            e.mbid = w.mbid;
            e.songs = songs_of(w.track, w.name);
            e.check = w.check;
        } else if (snap_ && w.album < snap_->albums()) {
            const LibAlbum& a = snap_->album(w.album);
            e.album = play_text(snap_->str(a.title));
            e.artist = play_text(snap_->str(a.artist));
            e.count = a.count;
        }
        return e;
    }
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
#if FD_DEVCTL
    std::string path = o_.dev + "/fetchonly";
    only_on_ = access(path.c_str(), F_OK) == 0;
    std::vector<uint8_t> b;
    bool whole = only_on_ && read_file(path, b, kFetchOnlyBytes);
    std::string t(b.begin(), b.end());
    if (t != only_text_)
        read_text(t);
    errno = 0;
    std::string sent = o_.dev + "/fetchonly.sent";
    only_held_ = (!whole || only_max_ < 0) &&
                 (access(sent.c_str(), F_OK) == 0 || (errno != ENOENT && errno != ENOTDIR));
#else
    only_on_ = false;
    only_held_ = false;
#endif
    say_bound();
}

void Fetch::read_text(const std::string& t)
{
    only_text_ = t;
    only_.clear();
    only_takes_ = kTakesAll;
    only_max_ = -1;
    only_typo_ = false;
    size_t at = 0;
    bool head = true;
    while (at < t.size()) {
        size_t end = t.find('\n', at);
        std::string line = trim(t.substr(at, end == std::string::npos ? std::string::npos : end - at));
        at = end == std::string::npos ? t.size() : end + 1;
        if (line.empty())
            continue;
        if (head && line.rfind("takes ", 0) == 0) {
            only_takes_ = 0;
            size_t p = 6;
            while (p < line.size()) {
                size_t q = line.find(' ', p);
                only_takes_ |= take_of(line.substr(p, q == std::string::npos ? std::string::npos : q - p));
                p = q == std::string::npos ? line.size() : q + 1;
            }
        } else if (max_line(line)) {
            int64_t n = max_value(line);
            if (only_max_ >= 0 || only_typo_ || n < 0)
                only_typo_ = true;
            else
                only_max_ = n;
        } else {
            only_.insert(line);
            head = false;
        }
    }
    if (only_typo_)
        only_max_ = -1;
    if (only_max_ >= 0)
        sent_load();
}

void Fetch::sent_load()
{
    only_sent_ = 0;
    only_bad_ = false;
#if FD_DEVCTL
    std::string id = std::to_string(crc32(only_text_.data(), only_text_.size()));
    std::vector<uint8_t> b;
    errno = 0;
    if (!read_file(o_.dev + "/fetchonly.sent", b, kFetchOnlyBytes)) {
        only_bad_ = errno != ENOENT || !sent_save();
        return;
    }
    std::string t(b.begin(), b.end());
    size_t sp = t.find(' ');
    std::string had = t.substr(0, sp), n = sp == std::string::npos ? std::string() : trim(t.substr(sp + 1));
    if (!digits(had, 10) || !digits(n, 9) || had != id) {
        only_bad_ = true;
        return;
    }
    only_sent_ = strtoull(n.c_str(), nullptr, 10);
#endif
}

bool Fetch::sent_save()
{
#if FD_DEVCTL
    std::string t = std::to_string(crc32(only_text_.data(), only_text_.size()));
    t += " " + std::to_string(only_sent_) + "\n";
    return write_atomic(o_.dev + "/fetchonly.sent", t.data(), t.size(), "", 0600);
#else
    return true;
#endif
}

uint8_t Fetch::bound_state() const
{
    if (only_held_ || (only_on_ && only_typo_))
        return 3;
    if (!only_on_ || only_max_ < 0)
        return 0;
    return only_bad_ ? 2 : only_sent_ >= (uint64_t)only_max_ ? 1 : 0;
}

void Fetch::say_bound()
{
    bool held = only_held_ || (only_on_ && only_max_ >= 0 && only_bad_);
    if (held && !held_said_)
        fprintf(stderr, "funeos: fetch held by dev/fetchonly.sent\n");
    held_said_ = held;
    uint8_t s = bound_state();
    if (s == bound_said_)
        return;
    bound_said_ = s;
    if (s == 1)
        log_info("funeos: fetch max %lld reached\n", (long long)only_max_);
    else if (s == 2)
        log_info("funeos: fetch max %lld count unreadable\n", (long long)only_max_);
    else if (s == 3)
        log_info("funeos: fetch max bound unreadable\n");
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
    if (probe_job_ && lib_probe_)
        walk_back(0);
    if (f.s.key == card_) {
        sweep_i_ = snap_ ? 0 : sweep_i_;
    } else {
        if (!card_.empty()) {
            curs_[card_] = sweep_end_ ? 0 : sweep_i_;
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
    sweep_end_ = walk_whole_ = false;
    walk_looked_ = walk_known_ = 0;
    walk_at_ = -1;
    album_seen_.assign(snap_ ? snap_->albums() : 0, false);
    artist_seen_.assign(snap_ ? snap_->artists() : 0, false);
    probe_a_.clear();
    for (int a = 0; a < 2; a++) {
        art_h_[a] = 0;
        art_i_[a] = 0;
        art_end_[a] = false;
    }
    art_kinds_ = 0;
    probe_job_ = 0;
    hand_ = 0;
    want_gen_++;
    resets_++;
}

std::vector<Fetch::Want> Fetch::art_wants(uint32_t t, uint8_t kinds, bool lib)
{
    std::vector<Want> out;
    const Snapshot& s = *snap_;
    const LibTrack& tr = s.track(t);
    auto unseen = [lib](std::vector<bool>& seen, uint32_t i) {
        if (!lib)
            return true;
        if (i >= seen.size() || seen[i])
            return false;
        seen[i] = true;
        return true;
    };
    auto keep = [&](FetchKind k, uint64_t key) {
        uint64_t id = want_id(k, key);
        if (lib && find(id))
            return false;
        out.emplace_back();
        Want& w = out.back();
        w.kind = k;
        w.key = key;
        w.id = id;
        w.track = t;
        w.ids = std::make_shared<FetchIds>();
        return true;
    };
    if ((kinds & 2) && tr.album < s.albums() && unseen(album_seen_, tr.album)) {
        const LibAlbum& a = s.album(tr.album);
        if (!a.art_kind && strcmp(s.str(a.title), kUnknownAlbum) != 0 &&
            strcmp(s.str(a.artist), kUnknownArtist) != 0 && keep(FetchKind::Cover, album_key(s, tr.album)))
            out.back().album = tr.album;
    }
    if (!(kinds & 1))
        return out;
    uint32_t end = s.track_artists_end(t);
    std::vector<std::string> mbids;
    bool ids = false;
    for (uint32_t k = tr.artist_first; k < end; k++) {
        uint32_t a = s.track_artist(k);
        if (!unseen(artist_seen_, a))
            continue;
        std::string name = s.str(s.artist(a).name);
        if (name.size() > kArtMetaBytes || trim(name).empty() || name == kUnknownArtist ||
            !keep(FetchKind::Artist, artist_key(name)))
            continue;
        if (!ids)
            mbids = link_mbids(s.str(tr.mbid), end - tr.artist_first);
        ids = true;
        size_t i = k - tr.artist_first;
        out.back().mbid = i < mbids.size() ? mbids[i] : std::string();
        out.back().name = std::move(name);
    }
    return out;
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
    auto put = [&](Want n) {
        uint64_t id = n.id;
        uint32_t t = n.track;
        if (std::any_of(next.begin(), next.end(), [id](const Want& x) { return x.id == id; }))
            return;
        auto w = std::find_if(win_.begin(), win_.end(), [id](const Want& x) { return x.id == id; });
        auto l = std::find_if(lib_.begin(), lib_.end(), [id](const Want& x) { return x.id == id; });
        if (w != win_.end()) {
            next.push_back(std::move(*w));
            w->id = 0;
        } else if (l != lib_.end()) {
            next.push_back(std::move(*l));
            lib_.erase(l);
        } else {
            next.push_back(std::move(n));
        }
        next.back().queue = true;
        next.back().track = t;
    };
    for (uint32_t t : ts) {
        if (!only(t))
            continue;
        Want n;
        n.id = snap_->track(t).id;
        n.track = t;
        put(std::move(n));
        for (Want& a : art_wants(t, 3, false))
            put(std::move(a));
    }
    for (Want& w : win_) {
        bool lyr = w.kind == FetchKind::Lyrics;
        bool missed = w.p.mark && fetch_mark_live(w.p.m, today_, guess_, true, false);
        if (w.id && !w.done && (w.probed ? wanted(w) && !missed : !lyr)) {
            w.queue = false;
            if (!w.probed)
                w.asked = false;
            lib_.push_front(std::move(w));
        }
    }
    win_ = std::move(next);
    want_gen_++;
}

static std::string seen_name(const std::string& card)
{
    char b[24];
    snprintf(b, sizeof b, "%08x.seen", crc32(card.data(), card.size()));
    return b;
}

void Fetch::ask(Want& w, const FetchFacts& f, std::vector<FetchRec>& asks)
{
    if (w.kind == FetchKind::Lyrics || !unprobed(w, f) || w.asked || now_ < w.ask_at || asks.size() >= kFetchProbe)
        return;
    w.asked = true;
    FetchRec r;
    r.kind = (uint8_t)w.kind;
    r.key = w.key;
    asks.push_back(r);
    probe_a_.push_back(w.id);
}

void Fetch::art_sweep(const FetchFacts& f, uint8_t open, std::vector<FetchRec>& asks)
{
    for (FetchKind k : {FetchKind::Artist, FetchKind::Cover}) {
        int a = art_at(k);
        uint8_t bit = (uint8_t)(1 << a);
        if (!(open & bit))
            continue;
        size_t n = 0, held = lib_count(k);
        size_t& h = art_h_[a];
        uint32_t& i = art_i_[a];
        auto add = [&](uint32_t t) {
            n++;
            if (t >= snap_->tracks() || snap_->track(t).kind || !only(t))
                return;
            for (Want& w : art_wants(t, bit, true)) {
                lib_.push_back(std::move(w));
                ask(lib_.back(), f, asks);
                held++;
            }
        };
        while (n < kFetchWalk && asks.size() < kFetchProbe && held < kFetchProbe && h < hist_t_.size())
            add(hist_t_[h++]);
        while (n < kFetchWalk && asks.size() < kFetchProbe && held < kFetchProbe && i < snap_->music_tracks())
            add(snap_->song_order(i++));
        if (h >= hist_t_.size() && i >= snap_->music_tracks())
            art_end_[a] = true;
        curs_[card_ + kArtCurs[a]] = art_end_[a] ? 0 : i;
        curs_dirty_ = true;
    }
}

void Fetch::probe(int64_t now, const FetchFacts& f)
{
    if (probe_back_) {
        probe_back_ = false;
        probe_at_ = now + kFetchPollMs;
    }
    bool lyr = kind_on(FetchKind::Lyrics, f), art = kind_on(FetchKind::Artist, f) || kind_on(FetchKind::Cover, f);
    if (probe_job_ || now < probe_at_ || !snap_ || !o_.art || quiet_ || !f.s.radio_ok || (!lyr && !art) ||
        !card_ok_ || today_ < 0 || !o_.art->idle())
        return;
    uint8_t kinds = 0, open = 0;
    for (FetchKind k : {FetchKind::Artist, FetchKind::Cover}) {
        int a = art_at(k);
        uint8_t bit = (uint8_t)(1 << a);
        if (!lib_on(k, f))
            continue;
        kinds |= bit;
        if (!(art_kinds_ & bit)) {
            auto it = curs_.find(card_ + kArtCurs[a]);
            art_h_[a] = 0;
            art_i_[a] = it != curs_.end() ? it->second : 0;
            art_end_[a] = false;
        }
        if (!art_end_[a] && lib_count(k) < kFetchProbe)
            open |= bit;
    }
    art_kinds_ = kinds;
    std::vector<uint32_t> ts;
    std::vector<FetchRec> asks;
    probe_a_.clear();
    for (Want& w : win_)
        if (w.kind == FetchKind::Lyrics && unprobed(w, f) && !w.asked && w.track < probed_.size()) {
            w.asked = true;
            ts.push_back(w.track);
        }
    for (Want& w : win_)
        ask(w, f, asks);
    for (Want& w : lib_)
        ask(w, f, asks);
    bool lt = ts.empty() && lib_on(FetchKind::Lyrics, f) && !sweep_end_ && lrc_ok_ && walk_ok(f) &&
              lib_count(FetchKind::Lyrics) < kFetchProbe;
    walk_wait_ = lt && now < walk_at_;
    lt = lt && !walk_wait_;
    bool la = ts.empty() && asks.empty() && f.s.idle && open;
    if (ts.empty() && asks.empty() && !lt && !la)
        return;
    bool hist = (lt || la) && f.history && hist_rev_ != f.history_rev;
    lib_probe_ = lt && !hist;
    probe_hist_ = hist;
    if ((lt || la) && !hist)
        read_list();
    if (lib_probe_) {
        probe_pos_.clear();
        auto open = [&](uint32_t t) {
            return t < probed_.size() && !probed_[t] && !snap_->track(t).kind && only(t);
        };
        auto add = [&](uint32_t t, size_t at) {
            if (ts.size() >= kFetchWalkLot && open(t))
                return false;
            if (open(t)) {
                ts.push_back(t);
                probe_pos_.push_back((uint32_t)at);
            }
            return true;
        };
        walk_hist_ = sweep_h_ < hist_t_.size();
        walk_whole_ = walk_whole_ || !sweep_i_;
        while (walk_hist_ && sweep_h_ < hist_t_.size() && add(hist_t_[sweep_h_], sweep_h_))
            sweep_h_++;
        walk_hist_ = !ts.empty();
        while (!walk_hist_ && sweep_i_ < snap_->tracks() && add(sweep_i_, sweep_i_))
            sweep_i_++;
        if (sweep_h_ >= hist_t_.size() && sweep_i_ >= snap_->tracks())
            sweep_end_ = true;
    }
    if (la && !hist)
        art_sweep(f, open, asks);
    if (ts.empty() && asks.empty() && !hist && !(lib_probe_ && sweep_end_))
        return;
    for (uint32_t t : ts)
        probed_[t] = true;
    LrcJob j;
    j.kind = LrcJob::Probe;
    j.id = ++job_;
    j.fetch = true;
    j.snap = snap_;
    j.tracks = ts;
    j.asks = std::move(asks);
    j.card = card_;
    j.wall = wall_;
    j.guess = guess_;
    if (lib_probe_) {
        j.seen = o_.dir + "/" + seen_name(card_);
        j.looks = kFetchProbe;
        j.walk_whole = walk_whole_;
        j.walk_end = sweep_end_;
        j.walk_lit = !f.power && !kFetchWalkDark;
        j.forget = forget_sent_ = forget_;
        forget_ = false;
    }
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

void Fetch::walk_back(size_t went)
{
    if (went >= probe_t_.size() || went >= probe_pos_.size())
        return;
    for (size_t i = went; i < probe_t_.size(); i++)
        if (probe_t_[i] < probed_.size())
            probed_[probe_t_[i]] = false;
    if (walk_hist_)
        sweep_h_ = probe_pos_[went];
    else
        sweep_i_ = probe_pos_[went];
    sweep_end_ = false;
}

void Fetch::probe_done(const LrcDone& d)
{
    if (!probe_job_ || d.id != probe_job_)
        return;
    probe_job_ = 0;
    std::shared_ptr<Names> names = std::move(names_);
    std::vector<uint64_t> asked = std::move(probe_a_);
    probe_a_.clear();
    if (d.code == LrcCode::Busy || d.code == LrcCode::Stale) {
        for (uint32_t t : probe_t_)
            if (t < probed_.size())
                probed_[t] = false;
        for (Want& w : win_)
            if (!w.probed)
                w.asked = false;
        for (Want& w : lib_)
            if (!w.probed)
                w.asked = false;
        probe_back_ = true;
        if (lib_probe_) {
            walk_back(0);
            forget_ = forget_ || forget_sent_;
        }
        return;
    }
    if (lib_probe_) {
        walk_at_ = d.flags.empty() ? -1 : now_ + (power_ ? kFetchWalkCableMs : kFetchWalkGapMs);
        walk_back(d.went);
        curs_[card_] = sweep_end_ ? 0 : sweep_i_;
        curs_dirty_ = true;
        walk_looked_ += d.flags.size();
        walk_known_ += std::min(d.went, probe_t_.size()) - std::min(d.flags.size(), d.went);
        if (sweep_end_)
            log_info("funeos: lyric walk done, %zu songs looked at, %zu known\n", walk_looked_, walk_known_);
    }
    if (probe_hist_) {
        hist_t_ = d.hist;
        hist_rev_ = probe_rev_;
        sweep_h_ = 0;
        for (int a = 0; a < 2; a++) {
            art_h_[a] = 0;
            art_end_[a] = false;
        }
    }
    for (size_t i = 0; i < asked.size(); i++) {
        Want* w = find(asked[i]);
        if (!w || w->probed)
            continue;
        int8_t h = i < d.holds.size() ? d.holds[i] : (int8_t)-1;
        if (h < 0) {
            w->asked = false;
            w->ask_at = now_ + w->ask_gap;
            w->ask_gap = std::min(w->ask_gap * 2, kFetchAskMs);
            continue;
        }
        w->ask_gap = kFetchPollMs;
        if (h > 0) {
            w->check = h == 2 && w->queue;
            w->done = !w->check;
            if (w->check) {
                w->p = Probe();
                w->probed = true;
                want_gen_++;
            }
            continue;
        }
        Probe p;
        uint32_t at = (uint32_t)(d.flags.size() + i);
        for (size_t k = 0; k < d.recs.size() && k < d.of.size(); k++) {
            if (d.of[k] != at)
                continue;
            if (d.recs[k].req) {
                p.reqs.push_back(d.recs[k]);
            } else {
                p.mark = true;
                p.m = d.recs[k];
            }
        }
        if (!w->queue && p.mark && fetch_mark_live(p.m, today_, guess_, true, false)) {
            w->done = true;
            continue;
        }
        w->p = std::move(p);
        w->probed = true;
        want_gen_++;
    }
    for (size_t i = 0; i < d.flags.size(); i++) {
        const LrcFlag& fl = d.flags[i];
        Probe p;
        p.have = fl.have;
        p.from = fl.from;
        p.again = fl.again;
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
        if (!lrc_wanted(p.have, p.from, p.again) ||
            (p.mark && fetch_mark_live(p.m, today_, guess_, true, false)) || !snap_)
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
    if (today != today_ || f.guess != guess_)
        want_gen_++;
    today_ = today;
    guess_ = f.guess;
    power_ = f.power;
    if (o_.art)
        o_.art->set_lit(f.screen);
    if (f.s.key != card_ || f.snap != snap_)
        reset(f);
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
    if (linger_ && !req_.id) {
        linger_ = false;
        unhold();
    }
    bool was_ok = card_ok_, was_filled = filled_, was_cover = cover_filled_;
    bool area = card_ == kFetchArea;
    card_ok_ = f.s.card && o_.art && (!area || o_.art->holding()) && !o_.art->fetch_stopped(area) &&
               o_.art->fetch_room(area) == FetchRoom::Room;
    filled_ = !o_.art || o_.art->lrc_filled(area);
    cover_filled_ = !o_.art || o_.art->cover_filled(area);
    marks_full_ = !o_.art || o_.art->marks_full(area);
    lrc_ok_ = o_.art && o_.art->lrc_ready(area);
    if (card_ok_ != was_ok || filled_ != was_filled || cover_filled_ != was_cover)
        room_gen_++;
    if (f.s.up && !up_) {
        up_at_ = now;
        for (Gate& g : gates_)
            g.fails = 0;
        for (auto& h : host_gates_)
            h.second.fails = 0;
    }
    up_ = f.s.up;
    if (mask_ && f.s.up && !f.s.ring && ring_from_ < 0)
        ring_from_ = now;
    if (f.s.ring)
        ring_from_ = -1;
    if (bounded())
        read_list();
    window(f);
    probe(now, f);
    lib_.erase(std::remove_if(lib_.begin(), lib_.end(),
                              [this](const Want& w) { return w.done && w.id != req_.want; }),
               lib_.end());
    takes(now, f);
    step(now, f);
    look_step(now, f);
    save(now);
}

void Fetch::takes(int64_t now, const FetchFacts& f)
{
    const Want* rw = req_.id ? find(req_.want) : nullptr;
    if (req_.id && (quiet_ || (rw && !kind_set(rw->kind, f)))) {
        o_.net->cancel(req_.id);
        req_ = Req();
    }
    if (linger_ && req_.id && (f.s.sleep || (f.s.bt_audio && linger_brought_) || (board::kLpaSleep && f.lpa_drop))) {
        o_.net->cancel(req_.id);
        req_ = Req();
        linger_ = false;
        unhold();
    }
    bool kept = bounded() && req_.id;
    bool hard = quiet_ || f.s.storage || f.s.netoff || !f.s.radio_ok;
    bool busy = req_.id || req_.reading;
    bool low = f.s.battery < kScrobBattery && !f.power;
    bool cadence = !o_.scrob || o_.scrob->radio_take_ok(f.s.wall);
    bool others = o_.net && ((o_.net->holds() & ~kNetHoldFetch) || o_.net->page());
    if (mask_ & kTakeRide) {
        Want* hand = find(hand_);
        if (hard || f.s.sleep)
            clear_take(kTakeRide, hard ? "hard" : "sleep", true);
        else if (others && (busy || any(kTakeRide, f, now)))
            tail_ = -1;
        else if (others)
            clear_take(kTakeRide, "empty", false);
        else if (tail_ < 0)
            tail_ = now + kFetchTailMs;
        else if (now >= tail_ || (!busy && !(hand && able(*hand, kTakeRide, f, now))))
            clear_take(kTakeRide, now >= tail_ ? "tail" : "hand", false);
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
        bool cut = (quiet_ && !form_) || f.s.storage || f.s.netoff || !f.s.radio_ok || f.s.sleep ||
                   (f.s.bt_audio && take(kTakeWake).brought);
        bool left = form_ || kept || std::any_of(slice_.begin(), slice_.end(), [&](uint64_t id) {
                        const Want* w = find(id);
                        return w && able(*w, kTakeWake, f, now);
                    });
        const char* why = (quiet_ && !form_) || f.s.storage || f.s.netoff || !f.s.radio_ok ? "hard"
                          : f.s.sleep                                                      ? "sleep"
                          : !left                                                          ? "empty"
                          : f.s.bt_audio && take(kTakeWake).brought                        ? "bt_audio"
                          : now - wake_at_ >= kFetchWakeMs                                 ? "time"
                          : !f.s.idle_long && !busy                                        ? "idle_long"
                          : gone                                                           ? "no_link"
                                                                                           : nullptr;
        if (why)
            clear_take(kTakeWake, why, cut);
        else if (!form_)
            wait_rule(kTakeWake, now, f);
    }
    uint64_t cur = snap_ && f.track < snap_->tracks() ? snap_->track(f.track).id : 0;
    if (cur != cur_id_) {
        cur_id_ = cur;
        play_took_ = false;
        play_check_ = true;
    }
    bool live = f.playing || (mask_ & kTakePlay);
    bool cw = live && cur && std::any_of(win_.begin(), win_.end(), [&](const Want& w) {
                  return w.track == f.track && able(w, kTakePlay, f, now);
              });
    if (mask_ & kTakePlay) {
        Take& t = take(kTakePlay);
        bool gone = no_link(kTakePlay, now, f), miss = !t.linked;
        bool pend = false, more = cw;
        for (const Want& w : win_) {
            bool wait = card_ok_ && today_ >= 0 && unprobed(w, f);
            pend = pend || (wait && w.track == f.track);
            more = more || wait || able(w, kTakePlay, f, now);
        }
        if (play_check_ && !pend) {
            play_check_ = false;
            more = more && cw;
        }
        bool empty = !more && !kept;
        if (f.s.bt_audio && t.brought) {
            clear_take(kTakePlay, "bt_audio", true);
            play_took_ = false;
        } else if (hard || empty || (board::kLpaSleep && f.lpa_drop) ||
                   (t.up_at >= 0 && now - t.up_at >= kFetchAskMs)) {
            clear_take(kTakePlay,
                       hard                             ? "hard"
                       : empty                          ? "empty"
                       : board::kLpaSleep && f.lpa_drop ? "lpa_drop"
                                                        : "time",
                       hard || (board::kLpaSleep && f.lpa_drop));
        } else if (gone) {
            clear_take(kTakePlay, "no_link", false);
            if (miss && o_.scrob)
                o_.scrob->radio_missed();
        } else {
            wait_rule(kTakePlay, now, f);
        }
    } else if (!play_took_ && cw && !hard && !f.s.bt_audio && f.s.timed && !low &&
               !(board::kLpaSleep && f.lpa_off) && (only_takes_ & kTakePlay) && cadence &&
               retake_ok(kTakePlay, now, f)) {
        set_take(kTakePlay, now, f);
        play_took_ = (mask_ & kTakePlay) != 0;
        play_check_ = false;
    }
    power_at_ = !f.power ? -1 : power_at_ < 0 ? now : power_at_;
    if (mask_ & kTakeCharge) {
        Take& t = take(kTakeCharge);
        bool gone = no_link(kTakeCharge, now, f), miss = !t.linked;
        bool empty = f.power && !hard && !any(kTakeCharge, f, now) && !kept;
        if (!f.power) {
            clear_take(kTakeCharge, "power", true);
            Want* w = find(req_.want);
            if (req_.id && (!w || !admits(*w, f, now))) {
                o_.net->cancel(req_.id);
                req_ = Req();
            }
            if (o_.scrob)
                o_.scrob->radio_missed();
        } else if (hard || empty || (f.s.bt_audio && t.brought)) {
            clear_take(kTakeCharge, hard ? "hard" : empty ? "empty" : "bt_audio", hard || (f.s.bt_audio && t.brought));
        } else if (gone) {
            clear_take(kTakeCharge, "no_link", false);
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
    mem_short_ = false;
    if (!mask_ || req_.id || req_.reading || quiet_ || !f.s.up || !o_.net || !o_.net->up() || o_.net->down() ||
        !o_.art || !o_.art->lrc_ready(card_ == kFetchArea) || !f.s.idle)
        return;
    if (!f.s.ring && (ring_from_ < 0 || now - ring_from_ < kScrobRingWaitMs))
        return;
    if (o_.net->time_waits(up_at_ < 0 ? 0 : now - up_at_))
        return;
    read_list();
    bool push = o_.art->pushing();
    auto ready = [&](Want& x) {
        if (!admits(x, f, now))
            return false;
        if (!only(x.track)) {
            x.done = true;
            return false;
        }
        return (x.has_a || prepare(x, now)) && !(push && x.a.image && x.kind == FetchKind::Artist);
    };
    Want* w = nullptr;
    for (Want& x : win_)
        if (!w && ready(x))
            w = &x;
    for (Want& x : lib_)
        if (!w && ready(x))
            w = &x;
    if (!w)
        return;
    auto h = host_at_.find(w->a_host);
    if (h != host_at_.end() && now < h->second) {
        wait_at_ = h->second;
        return;
    }
    long need = (long)((w->a.req.body_cap + (uint64_t)kFetchTlsBytes + w->a.parse) >> 10) + 1;
    if (o_.room && o_.room() < need) {
        mem_short_ = true;
        return;
    }
    if (bounded())
        return;
    uint8_t take = admits(*w, f, now);
    if (only_on_ && only_max_ >= 0) {
        only_sent_++;
        if (!sent_save())
            only_bad_ = true;
        say_bound();
        if (only_bad_)
            return;
    }
    submit(*w, now, take);
}

bool Fetch::prepare(Want& w, int64_t now)
{
    for (size_t n = 0; n <= kFetchSkips + srcs_.size(); n++) {
        if (w.done)
            return false;
        if (w.asks >= want_cap(w.kind)) {
            end_want(w);
            return false;
        }
        while (w.src < srcs_.size() && (!fetch_serves(*srcs_[w.src], w.kind, w.p.again) ||
                                        (w.check && srcs_[w.src]->src() != FetchSrc::Deezer)))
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
        if (!url_parse(a.req.url, u) || !u.tls() || (!a.req.hosts.empty() && !url_in(u, a.req.hosts)))
            continue;
        uint64_t key = req_key(a.req);
        auto had = std::find_if(w.p.reqs.begin(), w.p.reqs.end(), [key](const FetchRec& r) { return r.req == key; });
        if (had != w.p.reqs.end()) {
            if (had->flags & kReqInstrumental)
                next_src(w);
            continue;
        }
        w.a = std::move(a);
        w.a_key = key;
        w.a_host = s.gate(u.host);
        w.a_own = s.owner(w.a_host);
        w.a_left = s.tries();
        w.asks++;
        w.has_a = true;
        return !held(w, now);
    }
    return false;
}

void Fetch::submit(Want& w, int64_t now, uint8_t take)
{
    FetchSource& s = *srcs_[w.src];
    HttpRequest r = w.a.req;
    r.cls = NetClass::Art;
    r.prio = kPrioReport;
    r.max_idle_ms = kFetchConnIdleMs;
    r.total_ms = kFetchTotalMs;
    r.log_hops = true;
    r.no_resend = only_on_ && only_max_ >= 0;
    if (r.no_resend)
        r.redirects = std::min(r.redirects, kFetchBoundHops);
    auto sink = std::make_shared<Body>();
    sink->raw = w.a.image && w.kind == FetchKind::Artist;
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
    if (log_info_on()) {
        Url u;
        url_parse(w.a.req.url, u);
        sent_at_[id] = now;
        log_info("funeos: fetch req %llu %s %s %s %s\n", (unsigned long long)id, take_name(take), kind_name(w.kind),
                 fetch_src_name(s.src()), u.host.c_str());
    }
    int64_t& at = host_at_[w.a_host];
    at = std::max(at, now + s.gap_ms(w.a_host));
    hand_ = w.id;
}

void Fetch::got(int64_t now, NetDone& d)
{
    auto sent = sent_at_.find(d.id);
    if (sent != sent_at_.end()) {
        log_info("funeos: fetch ans %llu %d %llu %lld\n", (unsigned long long)d.id, d.resp.status,
                 (unsigned long long)d.bytes, (long long)(now - sent->second));
        sent_at_.erase(sent);
    }
    if (!req_.id || d.id != req_.id)
        return;
    std::shared_ptr<Body> sink = std::move(req_.sink);
    uint64_t wid = req_.want;
    req_ = Req();
    Want* w = find(wid);
    if (!w || !w->has_a || d.result == NetResult::Cancelled || d.result == NetResult::NoNetwork ||
        w->src >= srcs_.size())
        return;
    if (d.dated && !reasked_ && (!o_.net->clock().wants_sntp() || o_.net->time_waits(now - up_at_))) {
        reasked_ = true;
        return;
    }
    FetchSource& s = *srcs_[w->src];
    Gate& g = gate_of(*w);
    int st = d.resp.status;
    if (d.over_cap) {
        w->failed = w->failed || w->check;
        w->has_a = false;
        return;
    }
    if (d.result != NetResult::Ok || st >= 500 || st < 100) {
        bool late = d.result == NetResult::Timeout;
        bool again = late ? !w->late : st == 503 || d.resend_refused || d.peer_closed;
        w->late = w->late || late;
        if (again && retry(*w, s, d, now))
            return;
        fail(*w, !d.resend_refused, now);
        return;
    }
    if (st == 429) {
        if (!retry(*w, s, d, now))
            fail(*w, true, now);
        return;
    }
    if ((st == 401 || st == 403) && !w->a.image) {
        g.denied = now + kFetchDenyMs;
        fail(*w, false, now);
        return;
    }
    g.fails = 0;
    w->failed = w->failed || (w->check && !status_ok(st) && st != kStatusNotFound);
    if (!w->a.image)
        read_job(*w, st, std::move(sink->text));
    else if (status_ok(st))
        put_image(*w, *sink);
    else
        w->has_a = false;
}

bool Fetch::retry(Want& w, const FetchSource& s, const NetDone& d, int64_t now)
{
    int64_t after = api_wait_s(d.resp, false);
    if (after > kFetchRetryMaxS || --w.a_left <= 0)
        return false;
    int64_t wait = after > 0 ? after * 1000 : kFetchBackoffMs << (s.tries() - w.a_left - 1);
    int j = s.jitter_pct();
    uint64_t v;
    if (j > 0 && rand64(v))
        wait += wait * (int64_t)(v % (uint64_t)(j + 1)) / 100;
    int64_t& at = host_at_[w.a_host];
    at = std::max(at, now + wait);
    return true;
}

void Fetch::fail(Want& w, bool count, int64_t now)
{
    if (w.src < srcs_.size()) {
        Gate& g = gate_of(w);
        if (count && ++g.fails >= kFetchTrip) {
            g.fails = 0;
            g.until = now + kFetchTripMs;
        }
    }
    w.failed = true;
    if (w.a.image)
        w.has_a = false;
    else
        next_src(w);
}

void Fetch::next_src(Want& w)
{
    w.has_a = false;
    w.chain.reset();
    w.src++;
    while (w.src < srcs_.size() && !fetch_serves(*srcs_[w.src], w.kind, w.p.again))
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
    if (w.kind == FetchKind::Lyrics)
        j.tracks = {w.track};
    j.item = w.kind;
    j.key = w.key;
    j.card = card_;
    j.wall = wall_;
    j.guess = guess_;
    j.reader = w.chain;
    j.status = status;
    j.data = std::move(body);
    j.req = w.a_key;
    j.src = srcs_[w.src]->src();
    j.searched = !w.failed && !w.toobig;
    w.has_a = false;
    req_.reading = true;
    req_.job = j.id;
    req_.want = w.id;
    req_.gen = resets_;
    o_.art->lyrics(std::move(j));
}

void Fetch::put_image(Want& w, Body& body)
{
    FetchSrc src = srcs_[w.src]->src();
    w.has_a = false;
    req_.reading = true;
    req_.want = w.id;
    req_.gen = resets_;
    if (w.kind == FetchKind::Cover) {
        LrcJob j;
        j.kind = LrcJob::CoverPut;
        j.id = ++job_;
        j.fetch = true;
        j.snap = snap_;
        j.album = w.album;
        j.item = w.kind;
        j.key = w.key;
        j.card = card_;
        j.wall = wall_;
        j.guess = guess_;
        j.data = std::move(body.text);
        j.req = w.a_key;
        j.src = src;
        req_.job = j.id;
        o_.art->lyrics(std::move(j));
        return;
    }
    req_.import = true;
    o_.art->import_unit(std::string("unit:") + fetch_src_name(src), std::to_string(w.id), w.name, w.mbid, w.a.credit,
                        card_, std::move(body.bytes), w.a.deny, w.check);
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
    bool stale = req_.gen != resets_;
    req_ = Req();
    Want* w = stale ? nullptr : find(wid);
    if (!w)
        return;
    if (d.code == LrcCode::Busy || d.code == LrcCode::Stale) {
        w->done = true;
        return;
    }
    if (d.kind == LrcJob::CoverPut) {
        if (d.code == LrcCode::NoSpace) {
            w->roomless = true;
            w->room_gen = room_gen_;
            w->chain.reset();
        } else if (d.code != LrcCode::BadValue && d.code != LrcCode::TooBig) {
            w->done = true;
        }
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
        w->toobig = true;
        if (w->p.again)
            w->failed = true;
        next_src(*w);
        return;
    }
    if (w->p.have == LrcHave::Plain && (d.code == LrcCode::Ok || (d.code == LrcCode::Synced && copy))) {
        if (!w->marked)
            mark(*w);
        w->marked = true;
        return;
    }
    if (d.code == LrcCode::NoSpace) {
        w->roomless = true;
        w->room_gen = room_gen_;
        w->chain.reset();
        return;
    }
    if (w->p.again && (d.code == LrcCode::Synced || d.code == LrcCode::Syllable || d.code == LrcCode::BadValue))
        return;
    w->done = true;
}

void Fetch::import_done(const ImportDone& d)
{
    kick_ = true;
    if (!req_.import || d.ref != std::to_string(req_.want))
        return;
    uint64_t wid = req_.want;
    bool stale = req_.gen != resets_;
    req_ = Req();
    Want* w = stale ? nullptr : find(wid);
    if (w && d.code == PushCode::Busy) {
        w->roomless = true;
        w->room_gen = room_gen_;
        w->chain.reset();
    } else if (w && d.code != PushCode::BadValue && d.code != PushCode::TooBig) {
        w->done = true;
        if (d.code == PushCode::Ok || (d.code == PushCode::Refused && w->check)) {
            w->check = true;
            mark(*w);
        }
    }
}

void Fetch::end_want(Want& w)
{
    if (!w.failed && !w.marked && !w.roomless)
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
    if (w.kind == FetchKind::Lyrics)
        j.tracks = {w.track};
    j.item = w.kind;
    j.key = w.key;
    j.card = card_;
    j.wall = wall_;
    j.guess = guess_;
    j.again = w.p.again;
    j.sure = w.check;
    o_.art->lyrics(std::move(j));
}

int64_t Fetch::due(int64_t now) const
{
    int64_t w = -1;
    auto at_most = [&](int64_t t) {
        if (t > now && (w < 0 || t < w))
            w = t;
    };
    if (mask_ || linger_)
        at_most(now + kFetchPollMs);
    at_most(wait_at_);
    at_most(probe_at_);
    if (walk_wait_)
        at_most(walk_at_);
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
