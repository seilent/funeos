#pragma once
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <sys/stat.h>
#include <sys/types.h>
#include <thread>
#include <utility>
#include <vector>

#include "../core/monocond.h"
#include "../lib/artstore.h"
#include "../lib/hold.h"
#include "../lib/remote.h"
#include "../lib/svcplay.h"
#include "broker.h"
#include "builtin.h"
#include "events.h"
#include "install.h"
#include "ipc.h"
#include "manifest.h"
#include "page.h"
#include "remote.h"
#include "sinks.h"
#include "spawn.h"
#include "store.h"
#include "sweep.h"
#include "tracks.h"
#include "uids.h"

namespace fd {

class SvcOps {
public:
    virtual ~SvcOps() {}
    virtual pid_t spawn(SvcSpawn& s) { return svc_spawn(s); }
    virtual bool reap(pid_t pid, int* status);
    virtual void kill(pid_t pid);
    virtual void term(pid_t pid);
    virtual void kill_uid(uid_t uid);
    virtual std::vector<pid_t> pids(uid_t uid);
    virtual std::vector<SvcIpcObj> ipc(uid_t uid);
    virtual void ipc_remove(const SvcIpcObj& o);
    virtual int free_bytes(const std::string& path, uint64_t& free);
    virtual bool read_only(const std::string& path);
    virtual bool rename_path(const std::string& from, const std::string& to);
    virtual uid_t owner(const struct stat& st, const char* name);
    virtual dev_t device(const struct stat& st, const char* name);
    virtual void stop(pid_t pid);
    virtual void cont(pid_t pid);
    virtual int64_t fd_size(int fd);

    std::string proc = "/proc", sysvipc = "/proc/sysvipc";
};

enum class SvcFileRead : uint8_t { Ok, Absent, Unreadable, Bad };

class SvcUids {
public:
    SvcFileRead load(const std::string& path, int base, int count, int base2 = 0, int count2 = 0);
    int get(const std::string& id) const;
    int take(const std::string& id);
    bool drop(const std::string& id);
    const std::vector<std::pair<int, std::string>>& all() const { return map_; }

private:
    bool save() const;
    bool owns(int uid) const;

    std::string path_;
    int base_ = 0, count_ = 0, base2_ = 0, count2_ = 0;
    std::vector<std::pair<int, std::string>> map_;
};

uint64_t svc_fd_bytes(const std::string& fd_dir, std::set<std::pair<uint64_t, uint64_t>>& seen);

struct SvcPaths {
    std::string dir, run;
    std::string tmp = "/tmp", shm = "/dev/shm";
};

constexpr size_t kSvcJobsMax = 64;
constexpr size_t kSvcRunsMax = 2;
constexpr size_t kSvcAppEventsMax = 64;
constexpr size_t kSvcLyricMisses = 1024, kSvcLyricAsks = 128;
constexpr int kSvcAskTries = 3;
constexpr int64_t kSvcTracksSaveMs = 2000;

struct SvcOptions {
    SvcPaths paths;
    SvcVerifier* verifier = nullptr;
    SvcOps* ops = nullptr;
    std::string image;
    uint32_t image_seq = 0;
    uint8_t board = 0;
    int uid_base = kSvcUidBase, uid_count = kSvcUidCount, uid_base2 = kSvcUidBase2, uid_count2 = kSvcUidCount2;
    int sample_ms = 5000, spin_ms = 60000, spin_pct = 90, stat_ms = 1000, idle_ms = 60000;
    int ask_ms = 10000, page_ms = (int)svcproto::pageTimeoutMs, link_ms = 20000, confirm_ms = 60000;
    int act_ms = (int)svcproto::requestTimeoutMs, keys_card_ms = 60000;
    SvcBrokerOps* broker_ops = nullptr;
    std::string canvas_host;
    bool enabled = false, apps = true;
    uint64_t features = svc_features();
    std::function<void(bool)> net_hold;
    std::function<void(const std::string& id, int64_t utc_s)> net_date;
    std::function<void(const std::string& id, const std::vector<TrackView>& views)> on_tracks;
    std::function<void(const std::string& id, uint64_t key)> on_lyrics;
    std::function<int64_t()> boot_ms;
    std::string boot_id = kSvcBootId;
    int64_t play_wait_ms = kSvcPlayWaitMs, play_sent_ms = kSvcPlaySentMs;
    std::string download_id = "tidal";
    int64_t download_ms = 90000;
    int cover_px = 0, large_px = 0, picture_px = 0;
    int art_first_ms = 45000, art_next_ms = (int)svcproto::requestTimeoutMs, art_busy_ms = 30000;
    int64_t art_miss_ms = 24ll * 3600 * 1000, lyric_miss_ms = 24ll * 3600 * 1000;
    size_t lyric_misses = kSvcLyricMisses, lyric_asks = kSvcLyricAsks;
    uint64_t art_cap = kSvcArtCap;
    std::function<void(const std::string& id, const std::string& ref)> on_art;
    std::function<void()> on_art_end;
    std::function<void(const std::string& id, const std::string& ref, const std::string& name,
                       std::vector<uint8_t>&& bytes)>
        on_artist;
    std::function<void(size_t bytes)> art_reserve;
    std::function<int64_t()> art_wall;
    SvcInstalls* installs = nullptr;
    std::function<uint64_t()> data_floor;
    std::string card_apps = "apps";
    int update_deadline_ms = 15 * 60 * 1000, progress_ms = 250;
    bool dev_auto = false;
};

enum class SvcOfferRel : uint8_t { New, Newer, NotNewer };

struct SvcOffer {
    std::string file, id, name, misfit;
    uint32_t version = 0, min_image = 0, max_image = 0, store_format = 0;
    uint64_t size = 0;
    int64_t mtime = 0;
    uint8_t kind = 0;
    SvcOfferRel rel = SvcOfferRel::New;
    uint8_t major = 0;
    bool floor = false;
    uint8_t sha[sig::kShaLen] = {};
};

struct SvcInstallResult {
    std::string id, file, word, fit_word;
    bool ok = false, update = false;
    uint64_t short_by = 0, prune_floor = 0;
};

struct SvcAsk {
    std::string id, name;
    uint32_t version = 0;
    uint64_t size = 0;
    uint8_t key[sig::kIdLen] = {};
    uint8_t sha[sig::kShaLen] = {};
    int64_t until = 0;
    uint32_t store_format = 0, stage = 0;
};

constexpr uint32_t kSvcStageQueueMax = 256 * 1024;
constexpr size_t kSvcStageResultsMax = 16;

struct SvcStageView {
    bool opening = false, open = false, ending = false, checking = false, asked = false;
    uint64_t have = 0;
    uint32_t queued = 0;
    SvcStageErr fault = SvcStageErr::Ok, err = SvcStageErr::Ok;
    SvcSig sig = SvcSig::Ok;
    uint32_t seq = 0, jobs = 0;
    std::string word;
};

enum class SvcStageEnd : uint8_t { Installed, Declined, Refused, UpdatePending };

struct SvcStageResult {
    std::string id, word;
    uint32_t version = 0, stage = 0;
    SvcStageEnd end = SvcStageEnd::Refused;
};

constexpr size_t kSvcArtWants = 32;
constexpr int64_t kSvcLargeMissMs = 600000;
constexpr size_t kSvcReportsQueued = 16;
constexpr size_t kSvcActsQueued = 16;
constexpr size_t kSvcRefreshQueued = 16;
constexpr uint32_t kSvcCardSession = 0;

struct SvcReport {
    std::string id, report;
    uint32_t stream = 0;
};
constexpr size_t kSvcArtMisses = 1024;
constexpr size_t kSvcArtParked = 1024;

enum SvcNeed : uint32_t {
    kNeedPage = 1,
    kNeedItem = 2,
    kNeedDownload = 4,
    kNeedSecrets = 8,
    kNeedLogin = 16,
    kNeedEvents = 32,
    kNeedBrowse = 64,
    kNeedFavorite = 128,
    kNeedCanvas = 256,
};

constexpr uint32_t kSvcNeedKeep = kNeedItem | kNeedDownload;
constexpr uint32_t kSvcNeedWork = kNeedEvents;

struct SvcCanvasFrame {
    const uint8_t* pixels = nullptr;
    uint32_t stride = 0, gen = 0;
    uint16_t width = 0, height = 0, x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    uint8_t index = 0, format = 0;
};

struct SvcCanvasInput {
    uint8_t kind = 0, pointer = 0, key = 0;
    uint16_t x = 0, y = 0;
    uint32_t ms = 0;
    int32_t steps = 0;
};

constexpr int64_t kSvcCanvasHoldMs = 1000;
constexpr int64_t kSvcCanvasStopMs = 1000;

enum class SvcAppEventKind : uint8_t { Admitted, RefusedMemory, RefusedBusy, Refused, Started, FirstFrame, Exit, Installed };

enum class SvcExitWhy : uint8_t { Crash, Exited, Limits, Fault, Lowmem, Timeout, Closed };

struct SvcAppEvent {
    std::string id;
    uint32_t gen = 0;
    SvcAppEventKind kind = SvcAppEventKind::Admitted;
    SvcExitWhy why = SvcExitWhy::Crash;
    std::string busy_id, reason;
    bool busy_ends = false;
};

const char* svc_exit_name(SvcExitWhy w);

enum class SvcPhase : uint8_t { Off, Hello, Ready, Quit, Kill };

enum class SvcLogoutEnd : uint8_t { Wait, Ok, Failed, Dropped, Cleared };

struct SvcInfo {
    SvcPhase phase = SvcPhase::Off;
    pid_t pid = 0;
    int uid = -1;
    bool stopped = false, refused = false, net_hold = false, touched = false, seen = false;
    bool clearing = false, builtin = false, card = false, unfinished = false;
    bool locked = false, removing = false;
    uint32_t downloads = 0, queued = 0;
    int starts = 0;
    int8_t signed_in = -1;
    bool logging_out = false, counted = false, forgetting = false, up = false, on = false, other_run = false;
    bool other_login = false;
    uint32_t logout_gen = 0;
    bool app = false, update_pending = false, installing = false, removing_app = false;
    uint32_t order = 0;
    uint64_t progress_done = 0, progress_total = 0;
    SvcLogoutEnd logout_end = SvcLogoutEnd::Wait;
    std::string why, notice_title, notice_text, name, account, logout_why;
};

enum class SvcKeysResult : uint8_t { Wait, Ok, Refused, BadValue, Busy, Off, Absent, NoStatus };

struct SvcKeysAsk {
    std::string id, name;
    std::vector<std::string> fields;
    uint32_t session = 0;
};

const char* svc_phase_name(SvcPhase p);

struct SvcRestartFacts {
    bool stopped = false, refused = false, list_refused = false, clearing = false, forgetting = false, held = false,
         running = false, removing = false;
};

bool svc_restartable(const SvcRestartFacts& f);

class SvcManager : public CardUser {
public:
    explicit SvcManager(const SvcOptions& o);
    ~SvcManager() override;
    SvcManager(const SvcManager&) = delete;
    SvcManager& operator=(const SvcManager&) = delete;

    bool start(int64_t now);
    void shutdown(int bound_ms);
    void set_epoll(int ep) { ep_ = ep; }
    bool owns(int fd) const;
    void poll(int64_t now);
    int64_t next_at(int64_t now) const;
    void on_child() { child_ = true; }

    void need(const std::string& id, uint32_t why, bool on, int64_t now);
    void canvas_open(const std::string& id, int64_t now);
    void canvas_close(const std::string& id, int64_t now);
    bool canvas_frame(const std::string& id, SvcCanvasFrame& out) const;
    void canvas_done(const std::string& id, uint8_t index, int64_t now);
    void canvas_input(const std::string& id, const SvcCanvasInput& in, int64_t now);
    void canvas_cancel(const std::string& id, int64_t now);
    void canvas_pause(const std::string& id, bool on, int64_t now);
    std::vector<SvcAppEvent> take_app_events();
    std::vector<SvcOffer> offers() const;
    uint32_t install_card(const std::string& file, int64_t now, std::string* why = nullptr);
    bool remove_app(const std::string& id, bool all, int64_t now);
    std::vector<SvcInstallResult> take_installs();
    bool installing() const { return !installing_.empty(); }
    bool app_icon(const std::string& id, std::string& png) const;
    SvcStageErr stage_begin(const SvcClaim& c);
    SvcStageErr stage_data(uint64_t off, const uint8_t* p, size_t n);
    SvcStageErr stage_end(int64_t now);
    void stage_close();
    SvcStageView stage_view() const;
    std::vector<SvcStageResult> take_stage_results();
    std::vector<SvcAsk> asks() const;
    bool confirm(const std::string& id, const uint8_t* sha, bool yes, int64_t now);
    void set_enabled(bool on, int64_t now);
    bool enabled() const { return enabled_; }
    void set_apps(bool on);
    bool apps() const { return apps_; }
    bool clear(const std::string& id);
    const std::vector<SvcListed>& builtin() const { return builtin_; }
    bool listed() const { return listed_; }
    void set_prefs(const std::string& id, const std::vector<std::pair<std::string, std::string>>& prefs);
    bool reset_prefs(const std::string& id);
    std::vector<std::pair<std::string, std::string>> prefs(const std::string& id) const;
    std::vector<std::string> prefs_ids() const;
    void reset(const std::string& id);
    bool restart(const std::string& id);
    SvcRestartFacts restart_facts(const std::string& id) const;
    bool forget(const std::string& id);
    bool forgotten(const std::string& id) const;
    SvcInfo info(const std::string& id) const;
    const SvcUids& uids() const { return uids_; }
    uint32_t rev() const { return rev_; }
    bool download_hold(int64_t now);
    size_t io_peak() const
    {
        std::lock_guard<std::mutex> l(jmu_);
        return io_peak_;
    }
    std::string io_peak_kinds() const
    {
        std::lock_guard<std::mutex> l(jmu_);
        return io_peak_kinds_;
    }

    std::shared_ptr<RemoteHub> streams(const std::string& id);
    void stream_want(std::string_view path);
    void stream_rest(bool on);
    bool memory_waits(const std::string& path) const;
    void track_info(const std::string& id, const std::vector<uint64_t>& keys);
    void lyrics_get(const std::string& id, uint64_t key);
    SvcArtState art_cover(const std::string& id, const std::string& ref, SvcArtPrio prio, uint64_t frame,
                          SvcArtFile& out, bool large = false);
    SvcArtState art_peek(const std::string& id, const std::string& ref, SvcArtFile& out, bool large = false) const;
    bool art_artist(const std::string& id, const std::string& ref, const std::string& name);
    void art_bad(const std::string& id, const std::string& ref);
    void art_good(const std::string& id, const std::string& ref);
    void art_unwant(const std::string& id, const std::string& ref);
    void art_shown(uint64_t frame);
    void art_imported(const std::string& id, const std::string& ref, PushCode code);
    size_t art_wants(const std::string& id) const;
    bool art_loaded(const std::string& id) const;
    uint64_t art_bytes(const std::string& id) const;
    bool ping_out(const std::string& id) const;
    uint32_t play_event(const std::string& id, const SvcEvent& e, bool quit = false);
    const SvcEvents& events() const { return events_; }
    size_t play_flight(const std::string& id) const;
    void track_want(const std::string& path);
    void keep_tracks(const std::set<std::string>& paths, const std::vector<uint64_t>& history);
    const TrackView* history_view(uint64_t id) const;
    uint32_t history_rev() const { return hist_rev_; }
    uint32_t track_reads() const { return track_reads_.load(); }
    uint32_t track_asks() const { return track_asks_.load(); }
    size_t track_ram() const { return track_ram_.load(); }
    uint64_t booked() const { return (uint64_t)booked_.load() << 16; }
    uint32_t track_unwritten() const { return track_unwritten_.load(); }
    uint32_t track_puts() const { return track_puts_.load(); }
    bool track_dirty() const { return track_dirty_.load(); }

    void set_link(bool up, uint32_t gen);
    void set_radio(bool on) { radio_ = on; }
    void set_clock(int64_t unix_ms, uint8_t source, int64_t anchor_s);
    void set_bulk(bool paused);
    bool bulk() const { return bulk_; }
    bool starved(bool bulk) const;
    void set_debug(bool on);
    void card_ready(bool mounted, bool unfinished);

    const SvcManifest* manifest(const std::string& id) const;
    uint32_t page_get(const std::string& id, const std::string& node, uint32_t offset, uint16_t count, int64_t now,
                      bool local = false);
    uint32_t search(const std::string& id, const std::string& query, uint32_t offset, uint16_t count, int64_t now);
    std::vector<SvcPageReply> take_pages();
    void pages_gone(const std::string& id, int64_t now);
    uint32_t favorite_get(const std::string& id, const std::vector<uint64_t>& keys, int64_t now);
    uint32_t favorite_set(const std::string& id, uint64_t key, bool on, int64_t now);
    std::vector<SvcFavReply> take_favs();
    std::vector<SvcReport> take_reports();
    uint32_t action(const std::string& id, const std::string& node, uint64_t key, uint8_t verb, int64_t now);
    std::vector<SvcActReply> take_acts();
    std::vector<SvcRefresh> take_refresh();
    std::vector<SvcNote> take_notes();
    bool link_up() const { return link_up_; }
    const std::string& dl_key(const std::string& id) const;
    void login_start(const std::string& id, int64_t now, bool phone = false);
    bool login_redirect(const std::string& id, uint32_t seq, const std::string& url, int64_t now);
    void login_cancel(const std::string& id, int64_t now);
    SvcLogout logout(const std::string& id, int64_t now);
    SvcLogin login(const std::string& id) const;
    void phone_login(const std::string& id, bool start, bool pkce, int64_t now);
    bool redirected(const std::string& id) const;
    bool helper_lacks(const std::string& id, int bit) const;
    SvcKeysResult keys_set(const std::string& id, uint32_t session, std::vector<std::pair<std::string, std::string>>&& kv,
                           int64_t now, int64_t until = 0);
    SvcKeysResult keys_result(const std::string& id);
    void keys_drop(const std::string& id, int64_t now);
    SvcKeysAsk keys_asking() const;
    bool keys_shown(const std::string& id);
    bool keys_confirm(const std::string& id, bool yes, int64_t now);

    void card_hold() override;
    bool card_held() override;
    pid_t card_holder() override;
    void card_resume() override;
    void card_dir(const std::string& path) override;
    const std::string& card_path() const { return card_dir_; }
    void card_writable(bool on) override;
    void card_masked(bool on) override;
    void card_key(uint64_t key) override;
    void card_unkeyed() override { card_known_ = false; }

private:
    struct PageAsk {
        uint32_t ask = 0;
        bool search = false, local = false;
        std::string text;
        uint32_t offset = 0;
        uint16_t count = 0;
        int64_t at = 0;
    };
    struct ActAsk {
        uint32_t ask = 0;
        std::string node;
        uint64_t key = 0;
        uint8_t verb = 0;
        int64_t at = 0, sent = 0;
    };
    struct FavAsk {
        uint32_t ask = 0;
        bool set = false, on = false;
        std::vector<uint64_t> keys;
        int64_t at = 0, sent = 0;
        int resends = 0;
        uint32_t soft_run = 0;
    };
    enum class FavGet : uint8_t { None, Wait, Flight, Soft };
    enum LoginSend : uint8_t { kLoginStart = 1, kLoginCancel, kLoginOut, kLoginRedirect };
    struct Pipes {
        std::shared_ptr<SvcShared> shared;
        std::unique_ptr<SvcChannel> ctl, data;
        std::mutex art_mu;
        std::deque<SvcMessage> art_in;
        std::atomic<bool> broken{false};
        std::atomic<bool> data_hup{false};
        std::atomic<int> data_stop{0};
        std::atomic<int> stream_faults{0};
        std::shared_ptr<RemoteHub> hub;
    };
    struct ArtWant {
        std::string ref, name;
        SvcArtPrio prio = SvcArtPrio::Tile;
        uint64_t frame = 0, order = 0;
        bool picture = false, large = false;
        int misses = 0, restarts = 0;
        int64_t after = 0;
        std::string key() const { return large ? ref + '@' : ref; }
        bool same(const ArtWant& o) const { return ref == o.ref && picture == o.picture && large == o.large; }
    };
    struct ArtFile {
        uint64_t size = 0, use = 0;
        int64_t mtime = 0;
    };
    struct Slot {
        uint32_t needs = 0;
        int64_t need_end = -1, retry_at = 0;
        bool stopped = false, refused = false, forgetting = false, forgotten = false, list_refused = false;
        bool clearing = false, wiped = false, waiting = false;
        int clear_uid = -1;
        int starts = 0;
        uint32_t canvas_opens = 0;
        bool canvas_ui = false;
        std::string why;
        std::vector<std::pair<std::string, std::string>> prefs;
        bool prefs_new = false, prefs_file = false, prefs_bad = false, prefs_due = false, keep_plays = false;
        SvcManifest seen;
        bool seen_on = false;
        int8_t signed_in = -1;
        std::string account;
        std::set<uint64_t> want_tracks;
        std::deque<uint64_t> want_lyrics;
        std::vector<std::pair<uint64_t, int64_t>> lyric_miss;
        std::deque<PageAsk> page_out;
        std::deque<ActAsk> act_out;
        std::deque<FavAsk> fav_out;
        FavAsk fav_get;
        FavGet get = FavGet::None;
        SvcLogin login;
        std::deque<uint8_t> login_out;
        uint64_t logout_key = 0;
        bool logging_out = false, logout_sent = false, logout_early = false, dl_known = false, dl_stale = false;
        uint32_t logout_gen = 0;
        SvcLogoutEnd logout_end = SvcLogoutEnd::Wait;
        std::string logout_why;
        int login_cancels = 0;
        int64_t login_at = 0;
        bool login_phone = false, feats_known = false;
        uint32_t login_seq = 0, redirected = 0;
        uint64_t feats = 0;
        std::string login_url;
        std::set<std::string> keys_held;
        bool keys_known = false;
        struct Txt {
            bool due = false, busy = false, set = false;
            uint32_t holds = 0;
            int n = 0;
            uint64_t key = 0, hash = 0, size = 0, last = 0;
            int64_t mtime = 0;
            std::vector<std::string> names, held;
        } txt;
        int64_t play_force = 0;
        bool clock_told = false;
        std::string dl_key;
        uint32_t dl_queued = 0, dl_downloads = 0;
        bool dl_locked = false, dl_removing = false, dl_pending = false, dl_rdonly = false;
        bool fault_bad = false, forget_ok = false, forget_live = false;
        std::set<uint64_t> fault_keys;
        std::vector<ArtWant> art_wants;
        std::map<std::string, ArtFile> art_files;
        std::map<std::string, int64_t> art_miss;
        std::deque<std::pair<std::string, int64_t>> art_miss_order;
        std::map<std::string, int> art_fails;
        std::map<std::string, uint64_t> art_failed;
        std::deque<uint64_t> art_parked;
        std::string art_dir;
        ArtWant art_wait;
        uint64_t art_bytes = 0, art_use = 0, art_order = 0, art_card = 0;
        uint32_t art_load = 0;
        bool art_loaded = false, art_waiting = false;
        int64_t art_wait_by = 0;
        struct Keys {
            bool on = false, checked = false, asked = false, confirmed = false, sent = false, card = false;
            uint32_t session = 0;
            int acks = 0;
            int64_t by = 0, ask_by = 0, until = 0;
            std::vector<std::pair<std::string, std::string>> kv;
            std::vector<std::string> fields;
            SvcKeysResult result = SvcKeysResult::Wait;
        } keys;
    };
    struct Run;
    struct Job {
        enum Kind {
            Begin, File, Store, Stat, CardClose, End, Forget, Sweep, Sample, Verify, Clean, List, Lyrics, TracksLoad,
            TracksGet, TracksPut, TracksKeep, Events, Prefs, Art, ArtLoad, ArtDrop, ArtRoom, Pending, ForgetStep, KeysTxt,
            KeysDel, HashClose, Scan, Install, Remove, Check, StoreCopy, StoreDrop, StoreRestore, StageBegin, StageData,
            StageEnd, StageDrop, Fault, Count
        } kind = File;
        uint32_t gen = 0, holds = 0;
        int uid = -1, step = 0;
        uint8_t type = 0;
        uint16_t seq = 0;
        LinkBody body;
        std::string id, store_dir, card_dir;
        uint64_t floor = 0, store_cap = 0;
        uint64_t key = 0, hash = 0, size = 0;
        int64_t mtime = 0;
        uint32_t format = 0;
        std::string text;
        std::vector<uint8_t> blob;
        std::vector<TrackView> views;
        std::vector<std::string> paths;
        std::vector<uint64_t> ids, want;
        std::vector<std::pair<uint64_t, uint64_t>> seed;
        std::vector<std::pair<std::string, uint8_t>> floor_keys;
        std::vector<std::pair<std::string, uint64_t>> art_old;
        std::string ref;
        SvcClaim claim;
        bool hold = false, update = false, all = false;
    };
    struct Done {
        Job::Kind kind = Job::File;
        uint32_t gen = 0, holds = 0;
        uint8_t type = 0;
        uint16_t seq = 0;
        SvcFileReply reply;
        uint64_t written = 0, free = 0, kb = 0, ticks = 0;
        bool card = false, ok = false, prefs_gone = false, more = false, stopped = false, rdonly = false;
        int uid = -1, live = 0, fd = -1, step = 0, payload = -1;
        pid_t first = 0;
        std::string id, why, text;
        SvcManifest manifest;
        uint64_t key = 0;
        std::vector<TrackView> views;
        std::vector<std::string> paths;
        std::vector<SvcListed> listed;
        std::string ref, name;
        int64_t mtime = 0;
        std::vector<SvcArtListed> art;
        uint64_t hash = 0, size = 0;
        int line = 0, err = 0;
        std::vector<std::pair<std::string, std::string>> kv;
        std::vector<SvcOffer> offers;
        std::map<std::pair<std::string, uint8_t>, uint32_t> floors;
        SvcSig sig = SvcSig::Io;
        SvcStageErr stage = SvcStageErr::Ok;
        uint32_t store_format = 0;
        SvcManifestError fit = SvcManifestError::None;
        uint64_t need = 0, room_floor = 0;
        uint32_t version = 0, epoch = 0;
        bool hold = false, update = false, fault_gone = false;
        uint8_t sha[sig::kShaLen] = {};
        uint8_t key_id[sig::kIdLen] = {};
    };
    struct Pend {
        std::string file;
        SvcClaim claim;
        bool staged = false, due = false, asked = false, quit = false, hold = false, posted = false, copied = false;
        uint32_t quit_gen = 0, stage = 0;
        int64_t due_at = -1;
    };

    Slot& slot(const std::string& id);
    void scan_apps(int64_t now);
    void apps_done(Done& d, int64_t now);
    void apps_poll(int64_t now);
    void gone_mark(const std::string& id, const Slot& s);
    void hub_failed(const std::string& id, bool on);
    void apps_hash(Job& j, Done& d);
    void apps_io(Job& j, Done& d);
    void apps_exit(const std::string& id, bool counted, bool stopped, int64_t now);
    void apps_wiped(const std::string& id);
    void post_install(const std::string& id, Pend& p, int64_t now);
    bool update_holds(const std::string& id) const;
    void stage_drop(bool all);
    void stage_lost();
    void stage_unlink();
    void stage_result(const std::string& id, uint32_t version, SvcStageEnd end, const std::string& word,
                      uint32_t stage);
    void pend_erase(const std::string& id);
    Run* run_of(const std::string& id) const;
    Run* run_gen(uint32_t gen) const;
    Run* victim(int cls) const;
    const Run* blocker() const;
    bool quitting() const;
    long mem_avail(const std::string& id, Slot& s);
    bool admit(long avail, const std::string& id, const SvcManifest& m, const Run* gone = nullptr,
               bool back = false) const;
    bool canvas_buffers(Run& r, int64_t now);
    void canvas_fault(Run& r, const char* what, int64_t now);
    void canvas_frame_in(Run& r, const LinkBody& b, bool dropped, int64_t now);
    void canvas_reason(Run& r, int bit, bool on, int64_t now);
    void start_next(int64_t now);
    void evict(Run& r, int64_t now);
    void refuse_user(const std::string& id, Slot& s, SvcAppEventKind k, int64_t now);
    static void memory_asked(Slot& s);
    void drop_user(const std::string& id, Slot& s, const char* why, int64_t now);
    void app_event(const Run& r, SvcAppEventKind k);
    void app_refused(const std::string& id, const std::string& why);
    void push_event(SvcAppEvent&& e);
    void mem_poll(int64_t now);
    void net_drop(Run& r);
    void begin(const std::string& id, Slot& s, int64_t now);
    bool ready(const std::string& id, Slot& s, const SvcManifest& m, int64_t now);
    void verified(Done& d, int64_t now);
    void launch(const std::string& id, Slot& s, Done& d, int64_t now);
    void stop(Run& r, const char* why, uint8_t reason, bool counted, int64_t now);
    void kill_run(Run& r, const char* why, bool counted, int64_t now);
    void finish(Run& r, int64_t now);
    void sweep(int uid);
    void io_sweep(int uid, Done& d);
    void io_sample(int uid, Done& d, const std::vector<std::pair<uint64_t, uint64_t>>& seed);
    void judge(Run& r, const Done& d, int64_t now);
    void read_run(Run& r, int64_t now);
    void handle(Run& r, SvcMessage& m, int64_t now);
    void send(Run& r, uint8_t type, uint8_t flags, uint16_t seq, const LinkWriter& w, int fd = -1);
    void reply_error(Run& r, uint8_t type, uint16_t seq, uint8_t code);
    void push_env(Run& r, bool all);
    void push_envs();
    void push_wants(Run& r);
    void push_plays(Run& r);
    std::shared_ptr<RemoteHub> make_hub(const std::string& id);
    std::shared_ptr<RemoteHub> drop_hub(const std::string& id);
    void drop_early(bool failed);
    void attach_streams(Run& r);
    void detach_streams(Run& r);
    void wake_main();
    void read_log(Run& r, bool flush);
    void log_line(Run& r, const std::string& line, bool force = false);
    void sample(Run& r, int64_t now);
    bool post(Job j);
    void deliver(Done&& d);
    void run_fault(Run& r, SvcFault f, int64_t now);
    void flush_events(bool quit = false);
    void post_keep();
    void post_prefs(const std::string& id, const std::vector<std::pair<std::string, std::string>>& prefs, bool reset);
    void post_fault(const std::string& id, const Slot& s);
    bool events_want(const std::string& id, int64_t now);
    void prune_events();
    int64_t boot_now() const;
    void take_done(int64_t now);
    void io_loop();
    void hash_loop();
    void stage_loop();
    void offer_rels();
    void post_list();
    void stage_io(Job& j, Done& d);
    void writer_loop();
    void wake_writer();
    bool card_ok() const;
    void card_io();
    void retire(int64_t now);
    void clear_step(int64_t now);
    void end_clear(const std::string& id, Slot& s);
    uint32_t page_ask(const std::string& id, bool search, const std::string& text, uint32_t offset, uint16_t count,
                      int64_t now, bool local = false);
    void page_answer(const std::string& id, const PageAsk& a, SvcPageErr e);
    void page_done(const std::string& id, int64_t now);
    void page_poll(int64_t now);
    void act_answer(const std::string& id, const ActAsk& a, SvcActErr e);
    void act_poll(int64_t now);
    void act_reply(Run& r, const SvcMessage& m, int64_t now);
    void push_acts(Run& r);
    bool dl_on(const std::string& id) const;
    bool dl_want(const std::string& id, const Slot& s) const;
    void dl_stat(const std::string& id, Slot& s);
    void dl_forget(Slot& s);
    void logout_drop(const std::string& id, Slot& s, bool swap);
    void logout_done(Slot& s, SvcLogoutEnd e, const std::string& why = std::string());
    bool logout_gated(const std::string& id) const;
    void forget_end(const std::string& id, bool ok, int64_t now);
    bool page_reply(Run& r, const SvcMessage& m, int64_t now);
    SvcFavErr fav_refusal(const std::string& id, const Slot& s) const;
    void fav_answer(const std::string& id, const FavAsk& a, SvcFavErr e);
    void fav_done(const std::string& id, int64_t now);
    void fav_soft(const std::string& id, Slot& s, SvcFavErr e, uint32_t run);
    void fav_drop(const std::string& id, Slot& s, SvcFavErr e);
    void fav_poll(int64_t now);
    void fav_reply(Run& r, const SvcMessage& m, int64_t now);
    void push_favs(Run& r);
    void login_poll(int64_t now);
    void keys_poll(int64_t now);
    void keys_txt_poll();
    void keys_txt_end(const std::string& id, Slot& s, SvcKeysResult r);
    void keys_txt_del(const std::string& id, Slot& s);
    void keys_note(const std::string& id, SvcKeysImport k, int n);
    void login_wipe(Slot& s);
    void keys_end(const std::string& id, Slot& s, SvcKeysResult r, int64_t now);
    void push_pages(Run& r);
    bool art_on(const std::string& id) const;
    bool art_missed(Slot& s, const std::string& ref, int64_t now);
    void art_miss(Slot& s, const std::string& ref, int64_t now) { art_miss(s, ref, now, o_.art_miss_ms); }
    void art_miss(Slot& s, const std::string& ref, int64_t now, int64_t for_ms);
    void art_park(Slot& s, const std::string& ref);
    bool art_parked(const Slot& s, const std::string& ref) const;
    bool lyric_missed(Slot& s, uint64_t key, int64_t now);
    void lyric_miss(Slot& s, uint64_t key, int64_t now);
    int art_px(const ArtWant& w) const { return w.picture ? o_.picture_px : w.large ? o_.large_px : o_.cover_px; }
    bool art_want(Slot& s, ArtWant w);
    bool art_out(Slot& s, const std::string& id, const ArtWant& w);
    void art_ask(Run& r, int64_t now);
    void art_asks(int64_t now);
    void art_send(Run& r, uint32_t offset, int64_t now);
    void art_data(Run& r, SvcMessage& m, int64_t now);
    void art_error(Run& r, uint8_t code, int64_t now);
    void art_end(Run& r, bool keep, bool count, int64_t now);
    void art_complete(Run& r, int64_t now);
    void art_poll(int64_t now);
    void art_trim(const std::string& id, Slot& s, const std::string& keep);
    void art_drop(Slot& s);

    SvcOptions o_;
    SvcOps default_ops_;
    SvcOps* ops_;
    SvcUids uids_;
    std::map<std::string, Slot> slots_;
    std::vector<std::unique_ptr<Run>> runs_;
    std::vector<std::shared_ptr<Pipes>> retired_;
    uint32_t gen_ = 0, verify_gen_ = 0;
    std::string verify_id_, slot_for_;
    int64_t now_ = 0;
    int ep_ = -1;
    bool started_ = false, child_ = false, down_ = false;
    bool enabled_ = false, listed_ = false, cleaned_ = false, card_shown_ = false, txt_edge_ = false;
    bool apps_ = true;
    uint64_t txt_key_ = 0;
    std::vector<SvcListed> builtin_;
    uint32_t rev_ = 1, page_seq_ = 0, fav_seq_ = 0;
    std::vector<SvcPageReply> pages_;
    std::vector<SvcFavReply> favs_;
    std::vector<SvcActReply> acts_;
    std::vector<SvcRefresh> refresh_;
    std::vector<SvcNote> notes_;
    std::vector<SvcAppEvent> app_events_;
    std::vector<SvcOffer> offers_;
    std::map<std::string, Pend> pends_;
    std::set<std::string> removing_, gone_, copies_, windows_, installed_ids_, restoring_, listing_;
    std::map<std::pair<std::string, uint8_t>, uint32_t> floors_;
    std::map<std::string, uint32_t> orders_;
    std::vector<SvcOffer> hash_offers_, hash_refused_;
    std::vector<SvcInstallResult> installs_out_;
    std::vector<SvcAsk> asks_;
    SvcStager stager_;
    SvcStageView stage_;
    uint32_t stage_jobs_ = 0;
    bool stage_lost_ = false;
    uint32_t stage_seq_ = 0;
    uint64_t stage_next_ = 0;
    SvcClaim stage_claim_;
    std::vector<SvcStageResult> stage_out_;
    std::string installing_;
    std::atomic<uint32_t> progress_done_{0}, progress_total_{0};
    int64_t progress_at_ = -1;
    uint64_t progress_shown_ = 0, apps_key_ = 0;
    bool apps_edge_ = false;
    uint32_t act_seq_ = 0, verifier_gen_ = 0;
    int net_holds_ = 0, low_reads_ = 0, hard_reads_ = 0;
    int64_t mem_at_ = 0;

    bool holding_ = false, card_mounted_ = false, card_writable_ = false, card_masked_ = false, card_known_ = false;
    bool card_unfinished_ = false;
    std::string card_dir_;
    uint64_t card_key_ = 0;
    uint64_t close_posted_ = 0, close_done_ = 0, hclose_posted_ = 0, hclose_done_ = 0;
    int sweeps_out_ = 0;
    std::multiset<int> sweep_uids_;
    std::map<int, pid_t> live_uids_;
    int64_t held_check_at_ = 0;
    size_t io_peak_ = 0;
    std::string io_peak_kinds_;

    bool link_up_ = false, radio_ = true, bulk_ = false, bulk_set_ = false, debug_ = false;
    uint32_t link_gen_ = 0;
    int64_t clock_ms_ = 0, anchor_s_ = 0, clock_boot_ = 0;
    uint8_t clock_src_ = 0;
    bool clock_set_ = false;

    std::mutex wmu_;
    std::vector<std::shared_ptr<Pipes>> live_;
    std::thread writer_;
    std::atomic<int> wake_{-1};
    std::atomic<bool> quit_{false};

    mutable std::mutex jmu_;
    MonoCond jcv_;
    std::deque<Job> jobs_, hjobs_, sjobs_;
    std::deque<Done> done_;
    std::condition_variable hcv_, scv_;
    std::thread io_, hash_, stage_thread_;
    std::atomic<int> io_fd_{-1};
    std::atomic<bool> io_card_{false};
    std::atomic<uint32_t> holds_{0};
    mutable std::mutex key_mu_;
    uint64_t io_key_ = 0;
    uint64_t io_key() const
    {
        std::lock_guard<std::mutex> l(key_mu_);
        return io_key_;
    }
    std::atomic<uint32_t> live_gen_[kSvcRunsMax] = {};
    std::atomic<pid_t> live_pid_[kSvcRunsMax] = {};

    std::map<std::string, std::shared_ptr<RemoteHub>> hubs_;
    std::set<std::string> early_;
    bool settled_ = false, resting_ = false;
    SvcEvents events_;
    uint64_t boot_hash_ = 0;
    std::mutex report_mu_;
    std::vector<SvcReport> reports_;
    std::set<std::string> want_paths_;
    std::string tracks_path_;
    uint64_t tracks_key_ = 0;
    std::vector<std::string> keep_paths_;
    std::vector<uint64_t> hist_ids_;
    std::map<uint64_t, TrackView> hist_;
    uint32_t hist_rev_ = 1;
    std::atomic<uint32_t> track_reads_{0};
    std::atomic<uint32_t> track_asks_{0};
    std::atomic<size_t> track_ram_{0};
    std::atomic<uint32_t> booked_{0};
    std::atomic<uint32_t> track_unwritten_{0};
    std::atomic<uint32_t> track_puts_{0};
    std::atomic<bool> track_dirty_{false};
    int64_t events_retry_at_ = 0;
    uint32_t art_loads_ = 0;
    uint64_t art_free_ = 0, art_frame_ = 0;
    int art_free_err_ = -1;
    int64_t art_room_at_ = 0;
};

}
