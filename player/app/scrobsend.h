#pragma once
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "../link/svclink.h"
#include "../net/scrob.h"

namespace fd {

class App;
class CardLog;
class LinkServer;
class Persist;
class SealKey;
class Sys;
struct PlayEntry;

constexpr int64_t kScrobConfirmDays = 30;
constexpr int64_t kScrobLeaseS = 24 * 3600;
constexpr int64_t kScrobWallDropS = 60;
constexpr int64_t kScrobExposedWaitS = 1800;
constexpr int64_t kScrobOrphanMs = 120000;
constexpr int64_t kScrobSettleMs = 60000;
constexpr int64_t kScrobWaitMs = 600000;
constexpr size_t kScrobWaitEntries = 10;
constexpr int64_t kScrobIdleMs = 5000;
constexpr int64_t kScrobBringupIdleMs = 60000;
constexpr int64_t kScrobBringupS = 3600;
constexpr int64_t kScrobBringupSlowS = 4 * 3600;
constexpr uint32_t kScrobBringupFails = 3;
constexpr int64_t kScrobJoinMs = 20000;
constexpr int64_t kScrobBringupMs = 30000;
constexpr int64_t kScrobRingWaitMs = 5000;
constexpr uint32_t kScrobRingMs = 3000;
constexpr int kScrobBattery = 20;
constexpr size_t kScrobLogs = 16;
constexpr uint32_t kScrobHolds = 3;
constexpr int64_t kScrobParkS = 24 * 3600;
constexpr int64_t kScrobBackoffS = 60;
constexpr int64_t kScrobBackoffMaxS = 3600;
constexpr int64_t kScrobDeadlineMs = 15000;
constexpr int64_t kScrobRequestMs = 60000;
constexpr int64_t kScrobSpacingMs[kScrobSvcs] = {1000, 2000};
constexpr int64_t kScrobConfirmWriteS = 86400;
constexpr int kScrobPostIdleMs = 5000;
constexpr const char* kScrobDir = "scrob";
constexpr int kScrobNetNice = 10;
constexpr int64_t kScrobPollMs = 1000;
constexpr int64_t kScrobStepMs = 250;

struct ScrobFacts {
    int64_t wall = 0;
    bool timed = false, card = false;
    std::string key, bind, phone;
    bool defer = false, reader = false, card_peer = false;
    bool up = false, radio_busy = false, netoff = false, radio_ok = false, storage = false;
    bool idle = false, idle_long = false, mtp = false, sleep = false, ring = true, bt_audio = false, fetch = false;
    bool clock_off = false, clock_owed = false, phone_known = true;
    uint8_t idle_terms = 0;
    int battery = -1;
};

struct ScrobOptions {
    std::string dir, version;
    std::string lastfm = kScrobLastFmUrl, lb = kScrobListenBrainzUrl;
    NetService* net = nullptr;
    Persist* persist = nullptr;
    CardLog* log = nullptr;
    bool hosted = false;
    std::function<void(uint32_t)> raise;
    std::function<void(bool)> hold;
    std::function<void(int64_t)> woke;
};

struct ScrobLogin {
    bool has = false;
    std::string user, secret, key, api_secret;
};

struct ScrobAuthSet {
    uint32_t rev = 0;
    uint8_t enabled = 0;
    int64_t confirmed_s = 0;
    std::string phone;
    ScrobLogin login[kScrobSvcs];
};

ScrobFacts scrob_facts(const App& app, const LinkServer& link, const NetService* net, const Sys* sys, int64_t now,
                       bool ring);
std::string scrob_auth_bytes(const ScrobAuthSet& a);
bool scrob_auth_parse(const std::string& b, ScrobAuthSet& a);
void scrob_auth_wipe(ScrobAuthSet& a);
bool scrob_auth_seal(const SealKey& key, const std::string& plain, std::string& sealed);
bool scrob_auth_open(const SealKey& key, const std::string& sealed, std::string& plain);

struct ScrobMarks {
    uint64_t log = 0;
    uint32_t sent[kScrobSvcs] = {0, 0};
    std::vector<uint32_t> unsure[kScrobSvcs];
    int64_t unsure_at[kScrobSvcs] = {0, 0};
    uint32_t served = 0;
    int64_t until_s = 0;
};

struct ScrobSvcState {
    int64_t retry_at = 0, backoff = 0;
    uint32_t holds = 0;
    uint64_t read_log = 0;
    uint32_t read_head = 0, read_count = 0;
    int64_t read_first = 0;
    bool refused = false;
    uint32_t refused_rev = 0, parked_rev = 0;
    int64_t parked_until = 0;
};

struct ScrobState {
    std::vector<ScrobMarks> logs;
    ScrobSvcState svc[kScrobSvcs];
    int64_t bringup_s = 0;
    uint32_t fails = 0;
};

std::vector<uint8_t> scrob_state_bytes(const ScrobState& s);
bool scrob_state_parse(const std::vector<uint8_t>& b, ScrobState& s);
void scrob_state_clamp(ScrobState& s, int64_t wall);

struct ScrobDevSvc {
    uint32_t rev = 0;
    bool refused = false;
    uint32_t refused_rev = 0, parked_rev = 0;
    int64_t parked_until = 0;
};

struct ScrobDevState {
    uint32_t next_rev = 1;
    ScrobDevSvc svc[kScrobSvcs];
};

std::vector<uint8_t> scrob_devstate_bytes(const ScrobDevState& s);
bool scrob_devstate_parse(const std::vector<uint8_t>& b, ScrobDevState& s);
void scrob_devstate_fit(ScrobDevState& s, const ScrobAuthSet& dev);
bool scrob_authdev_seal(const SealKey& key, const std::string& plain, std::string& sealed);
bool scrob_authdev_open(const SealKey& key, const std::string& sealed, std::string& plain);

class ScrobSend : public LinkScrob {
public:
    explicit ScrobSend(const ScrobOptions& o);
    ~ScrobSend() override;
    ScrobSend(const ScrobSend&) = delete;
    ScrobSend& operator=(const ScrobSend&) = delete;

    void start(int64_t now);
    void tick(int64_t now, const ScrobFacts& f);
    int64_t due(int64_t now) const;
    int event_fd() const { return box_ ? box_->fd : -1; }
    void drain();
    void set_quiet(bool on) { quiet_ = on; }
    void set_probe(bool on) { probe_ = on; }
    void set_hour(int64_t s) { hour_s_ = s; }
    void set_fetch(bool on) { fetch_ = on; }
    void set_form(bool on) { form_ = on; }
    bool radio_take_ok(int64_t wall) const;
    void radio_took(int64_t wall);
    void radio_missed();
    int64_t radio_next_s(int64_t wall) const { return std::min(wall, st_.bringup_s) + gap(); }
    bool bringing() const { return bring_.on; }
    bool window_open() const { return win_.open; }
    const ScrobState& state() const { return st_; }
    const ScrobOwnRec* own() const { return own_; }
    bool has_set() const { return set_.rev != 0; }
    int64_t confirmed_s() const { return set_.confirmed_s; }
    uint8_t enabled() const { return set_.enabled; }
    uint64_t inflight() const { return req_.id; }
    bool loaded() const { return loaded_; }
    bool device_in_use() const { return phone_.empty(); }
    const ScrobAuthSet& device_set() const { return dev_; }
    const ScrobAuthSet& phone_set() const { return set_; }
    uint8_t device_refused() const;
    uint8_t device_parked() const;
    bool device_login(int s, ScrobLogin l);
    bool device_logout(int s);

    int auth(const std::string& device, uint32_t rev, bool confirm, uint8_t enabled,
             std::vector<LinkScrobLogin>& logins) override;
    int auth_result() override;
    uint32_t auth_rev() const override { return set_.rev; }
    uint8_t refused() const override;
    uint8_t parked() const;
    uint8_t sent_to(uint64_t log, uint32_t seq) const override;
    bool uncertain(uint64_t log, uint32_t seq) const override;
    void served(uint64_t log, uint32_t up_to) override;
    void phone_ack(const std::string& key, uint32_t up_to) override;

private:
    enum class Kind : uint8_t { None, Read, Post, Probe, Clock };
    struct Inbox {
        std::mutex mu;
        std::deque<std::pair<NetDone, std::shared_ptr<NetSink>>> done;
        int fd = -1;
        ~Inbox();
    };
    struct Job {
        std::mutex mu;
        bool done = false, ok = false;
        ScrobAuthSet set, dev;
        ScrobState state;
        ScrobDevState stdev;
        ScrobOwnRec own[kScrobSvcs];
        bool has_set = false, has_state = false, own_doubt = false, has_dev = false, has_stdev = false;
    };
    struct Entry {
        uint32_t seq = 0;
        ScrobMap map = ScrobMap::Pass;
        ScrobListen l;
        bool exposed = false, placed = false;
    };
    struct Win {
        bool open = false, bringup = false, pass = false, checked = false, checking = false, sending = false;
        bool own_ready = false, placed = false, dev = false;
        uint32_t gen = 0, own_fails = 0, stamps = 0, rev = 0;
        std::string key;
        uint64_t log = 0;
        std::vector<Entry> e;
        int svc = 0;
        ScrobCheck check;
        std::vector<size_t> check_idx;
        std::vector<ScrobVerdict> verdict;
        size_t cut = 0;
        std::deque<std::pair<size_t, size_t>> segs;
        std::map<uint32_t, uint8_t> sent_bits, matched_bits;
        int64_t retry_s = -1;
    };
    struct Req {
        uint64_t id = 0, log = 0;
        Kind kind = Kind::None;
        int svc = 0;
        uint32_t gen = 0, last = 0, rev = 0;
        int64_t deadline = -1, orphan = -1;
        bool cancelled = false, dev = false;
        std::vector<size_t> batch;
        std::vector<uint32_t> seqs;
        size_t seg_a = 0, seg_b = 0;
        std::shared_ptr<NetSink> sink;
    };
    struct Bring {
        bool on = false, linked = false;
        int64_t at = -1, ring_from = -1;
    };

    const ScrobAuthSet& use() const { return phone_.empty() ? dev_ : set_; }
    uint32_t use_rev(int s) const { return phone_.empty() ? stdev_.svc[s].rev : set_.rev; }
    uint32_t set_rev() const { return phone_.empty() ? dev_.rev : set_.rev; }
    bool usable(int64_t wall) const;
    int64_t utc(int64_t wall) const;
    void clamp(int64_t wall);
    bool refused_now(bool dev, int s) const;
    bool parked_now(bool dev, int s, int64_t wall) const;
    void refuse(int s, bool dev, uint32_t rev);
    void park(int s, bool dev, uint32_t rev, int64_t until);
    void write_dev(bool auth);
    ScrobMarks& marks(uint64_t log);
    const ScrobMarks* find_marks(uint64_t log) const;
    void load_done(int64_t now, const ScrobFacts& f);
    void wipe(const char* why);
    void save_state();
    void save_own(bool wait);
    bool own_landed() const;
    void own_doubt();
    void write_set(const ScrobAuthSet& set);
    void poll_jobs();
    void walk(int64_t now, const ScrobFacts& f);
    bool open_window(int64_t now, const ScrobFacts& f);
    void close_window(int64_t now, bool acked);
    void step(int64_t now, const ScrobFacts& f);
    void begin_check(int64_t now, const ScrobFacts& f);
    void after_check(int64_t now, const ScrobFacts& f, ScrobRead how, bool skip = false);
    void next_segment(int64_t now, const ScrobFacts& f);
    void ack_window(int64_t now, const ScrobFacts& f);
    bool need_send(const Entry& e, int s, int64_t wall) const;
    bool may_request(int64_t now, const ScrobFacts& f) const;
    bool path1_due(int64_t now, const ScrobFacts& f) const;
    int64_t gap() const;
    bool bringup_due(int64_t now, const ScrobFacts& f) const;
    void bringup_start(int64_t now, const ScrobFacts& f);
    void bringup_end(int64_t now, bool linked);
    uint64_t submit(int64_t now, HttpRequest r, std::shared_ptr<NetSink> sink, Kind kind, int svc);
    HttpRequest base(int64_t now, bool post) const;
    void got(int64_t now, const ScrobFacts& f, NetDone& d, std::shared_ptr<NetSink> sink);
    void got_post(int64_t now, const ScrobFacts& f, const NetDone& d, const std::shared_ptr<NetSink>& sink);
    void got_read(int64_t now, const ScrobFacts& f, const NetDone& d, const std::shared_ptr<NetSink>& sink);
    void backoff(int s, int64_t wall, int64_t wait_s);
    void mark_unsure(int64_t wall);
    void read_ask(int64_t now, const ScrobFacts& f);

    ScrobOptions o_;
    std::shared_ptr<Inbox> box_;
    std::shared_ptr<Job> load_, auth_job_;
    uint64_t load_seq_ = 0, auth_seq_ = 0, state_seq_ = 0, own_seq_ = 0;
    bool loaded_ = false, quiet_ = false, probe_ = false, held_ = false, own_dirty_ = false, check_off_[kScrobSvcs] = {};
    bool fetch_ = false, form_ = false;
    int auth_code_ = -2;
    ScrobAuthSet set_, pending_, dev_;
    int64_t disk_confirmed_ = 0;
    ScrobState st_;
    ScrobDevState stdev_;
    std::shared_ptr<std::atomic<uint32_t>> dev_failed_ = std::make_shared<std::atomic<uint32_t>>(0);
    uint32_t dev_failed_seen_ = 0;
    ScrobOwnRec own_[kScrobSvcs];
    Win win_;
    Req req_;
    Bring bring_;
    int64_t hour_s_ = 0, next_at_[kScrobSvcs] = {0, 0}, walk_at_ = 0, up_since_ = -1, head_at_ = -1,
            edge_at_ = -1, wall_ = 0, again_at_ = 0;
    uint32_t head_seq_ = 0, newest_ = 0, win_gen_ = 0;
    bool first_rise_ = true, dirty_ = true, reader_ = false, was_up_ = false, mtp_ = false, probe_sent_ = false;
    bool timed_ = false, stamp_owed_ = false, clamp_owed_ = false, clock_read_ = false;
    uint32_t stamp_wait_ = 0;
    std::shared_ptr<std::atomic<uint32_t>> own_failed_ = std::make_shared<std::atomic<uint32_t>>(0);
    uint32_t own_failed_seen_ = 0;
    size_t sendable_ = 0;
    std::string key_, phone_, walked_key_;
    std::vector<Entry> win_cand_;
    std::map<std::pair<uint64_t, uint32_t>, int> uncovered_[kScrobSvcs];
    std::vector<ScrobOwn> phone_own_;
};

}
