#pragma once
#include <algorithm>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "../board/board.h"
#include "../lib/art.h"
#include "../lib/index.h"
#include "../net/fetchnames.h"
#include "../net/net.h"
#include "scrobsend.h"

namespace fd {

constexpr uint8_t kTakeRide = 1, kTakeWake = 2, kTakePlay = 4, kTakeSearch = 8, kTakeCharge = 16;
constexpr uint8_t kTakesAll = kTakeRide | kTakeWake | kTakePlay | kTakeSearch | kTakeCharge;
constexpr bool kFetchWake = board::kHasWifi;
constexpr int64_t kFetchTailMs = 20000;
constexpr int64_t kFetchJoinMs = 20000;
constexpr int64_t kFetchWaitMs = 20000;
constexpr int64_t kFetchWakeMs = 90000;
constexpr int64_t kFetchAskMs = 60000;
constexpr int64_t kFetchPowerMs = 30000;
constexpr uint32_t kFetchAhead = 5;
constexpr size_t kFetchProbe = 32, kFetchWalkLot = 512;
constexpr int64_t kFetchDarkMs = 60000;
constexpr bool kFetchWalkDark = !board::kLpaSleep && !board::kScreenOffIdle;
constexpr int64_t kFetchWalkGapMs = 2000, kFetchWalkCableMs = 250;
constexpr int kFetchTrackAsks = 15, kFetchArtistAsks = 25, kFetchAlbumAsks = 10;
constexpr size_t kFetchWalk = 512;
constexpr int kFetchTries = 4;
constexpr int kStatusNotFound = 404;
constexpr int64_t kFetchGapMs = 1000;
constexpr uint32_t kFetchSongs = 2, kFetchSongWalk = 64;
constexpr int64_t kFetchBackoffMs = 2000;
constexpr int kFetchJitterPct = 30;
constexpr int64_t kFetchRetryMaxS = 60;
constexpr int kFetchTrip = 3;
constexpr int64_t kFetchTripMs = 15 * 60000;
constexpr int64_t kFetchDenyMs = 24 * 3600000LL;
constexpr int kFetchConnIdleMs = 3000;
constexpr int kFetchTotalMs = 60000;
constexpr long kFetchTlsBytes = 29711;
constexpr int64_t kFetchPollMs = 1000;
constexpr int64_t kFetchSaveMs = 60000;
constexpr size_t kFetchSkips = 8;
constexpr const char* kFetchDir = "fetch";
constexpr size_t kFetchOnlyBytes = 1u << 16;
constexpr int kFetchBoundHops = 2;

struct FetchIds {
    std::string mbid, country, qid, discogs, group;
    std::vector<std::string> images;
};

struct FetchItem {
    FetchKind kind = FetchKind::Lyrics;
    uint64_t id = 0;
    std::string title, artist, album, isrc, mbid;
    std::vector<std::string> artists, songs;
    uint32_t dur_ms = 0, count = 0;
    bool split = false, again = false, check = false;
    std::string left, right, tails, device, core, clean_core;
    LyricClean clean;
    std::set<std::string> keys;
    std::shared_ptr<FetchIds> ids;
};

struct FetchAsk {
    HttpRequest req;
    size_t parse = 0;
    bool image = false;
    std::string credit;
    std::vector<std::string> deny;
};

struct JNum {
    bool on = false;
    int64_t l = 0;
    double d = 0;
};

JNum jnum(const std::string& t);
bool status_ok(int status);

class FetchChain : public FetchReader {
public:
    virtual bool next(FetchAsk& out) = 0;
};

class FetchSource {
public:
    virtual ~FetchSource() {}
    virtual FetchSrc src() const = 0;
    virtual FetchKind kind() const = 0;
    virtual int tries() const { return kFetchTries; }
    virtual int jitter_pct() const { return kFetchJitterPct; }
    virtual int64_t gap_ms(const std::string& host) const
    {
        (void)host;
        return kFetchGapMs;
    }
    virtual std::string gate(const std::string& host) const { return host; }
    virtual FetchSrc owner(const std::string& gate) const
    {
        (void)gate;
        return src();
    }
    virtual std::shared_ptr<FetchChain> chain(const FetchItem& item) = 0;
};

struct FetchFacts {
    ScrobFacts s;
    std::shared_ptr<const Snapshot> snap;
    uint32_t track = kNone;
    std::vector<uint32_t> ahead;
    const std::vector<uint64_t>* history = nullptr;
    uint32_t history_rev = 0;
    bool lyrics = false, screen = true, power = false, lpa_off = false, lpa_drop = false, phone_lyrics = false;
    bool playing = false, photos = false, artist_photo = false, phone_image = false;
    bool guess = false;
};

FetchFacts fetch_facts(const App& app, const LinkServer& link, const NetService* net, const Sys* sys, int64_t now,
                       bool ring, bool playing);

struct FetchOptions {
    NetService* net = nullptr;
    ArtService* art = nullptr;
    ScrobSend* scrob = nullptr;
    Persist* persist = nullptr;
    std::string dev, dir;
    std::function<void(uint32_t)> raise;
    std::function<long()> room;
    std::function<void(FetchItem&)> names;
};

class Fetch {
public:
    explicit Fetch(const FetchOptions& o);
    ~Fetch();
    Fetch(const Fetch&) = delete;
    Fetch& operator=(const Fetch&) = delete;

    void add(std::unique_ptr<FetchSource> s);
    void set_dev(bool quiet, bool form);
    void tick(int64_t now, const FetchFacts& f);
    int64_t due(int64_t now) const;
    int event_fd() const { return box_ ? box_->fd : -1; }
    int64_t host_free(const std::string& gate) const
    {
        auto h = host_at_.find(gate);
        return h == host_at_.end() ? 0 : h->second;
    }
    void host_used(const std::string& gate, int64_t until)
    {
        int64_t& at = host_at_[gate];
        at = std::max(at, until);
    }
    void drain();
    void woke(int64_t now);
    bool wake_wants() const { return wake_wants_; }
    bool kicked() const { return kick_; }
    void lrc_done(const LrcDone& d);
    void import_done(const ImportDone& d);
    void save_now(int64_t now) { save(now, true); }
    void forget_seen() { forget_ = true; }
    bool looks(uint32_t track) const { return track != kNone && track == look_; }

private:
    struct Inbox {
        std::mutex mu;
        std::deque<NetDone> done;
        int fd = -1;
        ~Inbox();
    };
    struct Body : NetSink {
        void put(const uint8_t* p, size_t n) override
        {
            if (raw)
                bytes.insert(bytes.end(), p, p + n);
            else
                text.append((const char*)p, n);
        }
        bool raw = false;
        std::string text;
        std::vector<uint8_t> bytes;
    };
    struct Probe {
        LrcHave have = LrcHave::None;
        FetchSrc from = FetchSrc::None;
        bool mark = false, again = false;
        FetchRec m;
        std::vector<FetchRec> reqs;
        std::string isrc;
        std::shared_ptr<const FetchItem> cur, other;
    };
    struct Want {
        uint64_t id = 0, a_key = 0, key = 0;
        uint32_t track = kNone, album = kNone;
        FetchKind kind = FetchKind::Lyrics;
        bool queue = false, probed = false, done = false, failed = false, has_a = false, marked = false, toobig = false;
        bool late = false, check = false;
        Probe p;
        size_t src = 0;
        std::shared_ptr<FetchChain> chain;
        FetchAsk a;
        FetchSrc a_own = FetchSrc::None;
        std::string a_host, name, mbid;
        std::shared_ptr<FetchIds> ids;
        int asks = 0, a_left = 0;
        bool asked = false;
        int64_t ask_at = -1, ask_gap = kFetchPollMs;
        bool roomless = false;
        uint32_t room_gen = 0;
    };
    struct Take {
        int64_t down = -1, up_at = -1, stuck = -1, retake = -1;
        bool linked = false, waited = false, wait_screen = false, brought = false;
        uint32_t wait_gen = 0;
        uint8_t terms = 0;
    };
    struct Gate {
        int fails = 0;
        int64_t until = -1, denied = -1;
    };
    struct Names;
    struct Req {
        uint64_t id = 0, want = 0;
        uint32_t job = 0, gen = 0;
        std::shared_ptr<Body> sink;
        bool reading = false, import = false;
    };

    Take& take(uint8_t bit);
    void set_take(uint8_t bit, int64_t now, const FetchFacts& f);
    void clear_take(uint8_t bit, const char* why, bool cut);
    void unhold();
    bool no_link(uint8_t bit, int64_t now, const FetchFacts& f);
    void wait_rule(uint8_t bit, int64_t now, const FetchFacts& f);
    bool retake_ok(uint8_t bit, int64_t now, const FetchFacts& f);
    bool paused(FetchSrc s, int64_t now) const;
    Gate& gate_of(const Want& w);
    bool held(const Want& w, int64_t now) const;
    int64_t pause_end(int64_t now) const;
    bool kind_set(FetchKind k, const FetchFacts& f) const;
    bool kind_on(FetchKind k, const FetchFacts& f) const;
    bool lib_on(FetchKind k, const FetchFacts& f) const;
    bool wanted(const Want& w) const;
    void look_step(int64_t now, const FetchFacts& f);
    bool unprobed(const Want& w, const FetchFacts& f) const;
    bool able(const Want& w, uint8_t bit, const FetchFacts& f, int64_t now) const;
    bool any(uint8_t bit, const FetchFacts& f, int64_t now) const;
    bool sweeping(const FetchFacts& f, int64_t now) const;
    size_t lib_count(FetchKind k) const;
    uint8_t admits(const Want& w, const FetchFacts& f, int64_t now) const;
    Want* find(uint64_t id);
    FetchItem item(const Want& w) const;
    std::vector<std::string> songs_of(uint32_t track, const std::string& artist) const;
    void read_list();
    void read_text(const std::string& t);
    void sent_load();
    bool sent_save();
    uint8_t bound_state() const;
    bool bounded() const { return bound_state() != 0; }
    void say_bound();
    bool only(uint32_t t) const;
    void reset(const FetchFacts& f);
    std::vector<Want> art_wants(uint32_t t, uint8_t kinds, bool lib);
    void window(const FetchFacts& f);
    void ask(Want& w, const FetchFacts& f, std::vector<FetchRec>& asks);
    bool walk_ok(const FetchFacts& f) const
    {
        return f.power || f.screen || (f.playing && kFetchWalkDark);
    }
    void art_sweep(const FetchFacts& f, uint8_t open, std::vector<FetchRec>& asks);
    void probe(int64_t now, const FetchFacts& f);
    void probe_done(const LrcDone& d);
    void walk_back(size_t went);
    void takes(int64_t now, const FetchFacts& f);
    void step(int64_t now, const FetchFacts& f);
    bool prepare(Want& w, int64_t now);
    void submit(Want& w, int64_t now, uint8_t take);
    void got(int64_t now, NetDone& d);
    bool retry(Want& w, const FetchSource& s, const NetDone& d, int64_t now);
    void fail(Want& w, bool count, int64_t now);
    void next_src(Want& w);
    void read_job(Want& w, int status, std::string body);
    void put_image(Want& w, Body& body);
    void end_want(Want& w);
    void mark(const Want& w);
    void save(int64_t now, bool force = false);

    FetchOptions o_;
    std::shared_ptr<Inbox> box_;
    std::vector<std::unique_ptr<FetchSource>> srcs_;
    Gate gates_[16];
    std::unordered_map<std::string, Gate> host_gates_;
    std::unordered_map<std::string, int64_t> host_at_;
    std::unordered_map<uint64_t, int64_t> sent_at_;
    Take takes_[5];
    uint8_t mask_ = 0, only_takes_ = kTakesAll;
    bool quiet_ = false, form_ = false, wake_wants_ = false, kick_ = false, card_ok_ = false, filled_ = false;
    bool marks_full_ = false, play_took_ = false, only_on_ = false, up_ = false, sweep_end_ = false;
    bool cover_filled_ = false, art_end_[2] = {};
    uint32_t room_gen_ = 0;
    bool linger_ = false, linger_brought_ = false, mem_short_ = false, play_check_ = false, reasked_ = false;
    bool lib_probe_ = false, curs_dirty_ = false, probe_back_ = false, probe_hist_ = false, lrc_ok_ = false;
    std::string card_, only_text_;
    int64_t only_max_ = -1;
    uint64_t only_sent_ = 0;
    bool only_bad_ = false, only_held_ = false, only_typo_ = false, held_said_ = false;
    uint8_t bound_said_ = 0;
    std::unordered_set<std::string> only_;
    std::shared_ptr<const Snapshot> snap_;
    std::vector<bool> probed_, album_seen_, artist_seen_;
    std::vector<Want> win_;
    std::deque<Want> lib_;
    std::vector<uint32_t> probe_t_, probe_pos_, hist_t_, win_t_;
    std::vector<uint64_t> slice_, probe_a_;
    uint32_t probe_job_ = 0, job_ = 0, want_gen_ = 0, hist_rev_ = 0, sweep_i_ = 0, probe_rev_ = 0;
    uint64_t cur_id_ = 0, hand_ = 0;
    uint32_t look_ = kNone;
    int64_t probe_at_ = -1, walk_at_ = -1;
    bool walk_whole_ = false, walk_wait_ = false, walk_hist_ = false, forget_ = false, forget_sent_ = false, power_ = false;
    size_t sweep_h_ = 0, art_h_[2] = {}, walk_looked_ = 0, walk_known_ = 0;
    uint32_t art_i_[2] = {}, resets_ = 0;
    uint8_t art_kinds_ = 0;
    int today_ = -1;
    bool guess_ = false;
    int64_t wall_ = 0, up_at_ = -1, ring_from_ = -1, tail_ = -1, wake_at_ = -1, wake_ask_ = -1, power_at_ = -1;
    int64_t saved_at_ = 0, wait_at_ = -1, now_ = 0;
    std::map<std::string, uint32_t> curs_;
    Req req_;
    std::shared_ptr<Names> names_;
};

}
