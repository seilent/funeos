#pragma once
#include <algorithm>
#include <cstdint>
#include <ctime>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "../lib/art.h"
#include "../lib/tagjob.h"
#include "../svc/page.h"
#include "library.h"
#include "phonelist.h"
#include "phonesrc.h"
#include "phonetracks.h"
#include "session.h"
#include "svclink.h"
#include "webauth.h"

namespace fd {

struct PersistMade;
struct PlayReq;

constexpr const char* kLinkDevDevice = "dev";
constexpr int64_t kLinkCardMs = 60000;
constexpr uint32_t kLinkLyricsAhead = 16;
constexpr const char* kLinkReceiver = "bluetooth receiver";
constexpr const char* kLinkUsbDac = "usb dac";
constexpr const char* kLinkSwitchHeld = "held by the switch";
constexpr const char* kLinkPoweringOff = "powering off";
constexpr const char* kLinkStartingUpdate = "starting update";
constexpr const char* kLinkConnected = "connected";
constexpr const char* kLinkNothing = "nothing to play";
constexpr const char* kLinkLibChanged = "library changed";
constexpr const char* kLinkNewerPlay = "a newer play";
constexpr const char* kLinkQueueCleared = "queue cleared";
constexpr const char* kLinkQueueJump = "a queue jump";
constexpr const char* kLinkPhoneFormat = "phone format not supported";
constexpr const char* kLinkHeadset = "bluetooth headphones";
constexpr uint32_t kPlayAtCarry = UINT32_MAX;
constexpr uint16_t kLinkNoCardMinor = 15;
constexpr uint16_t kLinkBtOffMinor = 28;
constexpr uint16_t kLinkInstallMinor = 39;
static_assert(kLinkInstallMinor <= proto::minor);
constexpr uint16_t kLinkBackMinor = 42;
static_assert(kLinkBackMinor <= proto::minor);
constexpr uint16_t kLinkFeaturesMinor = 47;
static_assert(kLinkFeaturesMinor <= proto::minor);
constexpr uint16_t kLinkPlayOrderMinor = 51;
static_assert(kLinkPlayOrderMinor <= proto::minor);
constexpr uint16_t kLinkHoldMinor = 55;
static_assert(kLinkHoldMinor <= proto::minor);
constexpr const char* kLinkListsOff = "playlists off";
constexpr uint16_t kLinkErrMinor = 22;
constexpr uint16_t kLinkFailedMinor = 22;
constexpr uint16_t kLinkCopyMinor = 38;
constexpr int64_t kLinkSvcMarginMs = 2000;
constexpr uint32_t kLinkAppHoldRoom = (uint32_t)(kLinkReadBytes + 2 * proto::updChunk);
constexpr size_t kLinkAppResultsMax = 16;
constexpr int64_t kLinkWakeJumpMs = 10;
constexpr uint32_t kLinkIdleMs = 120000;
constexpr int64_t kLinkBundleMs = 1500;
constexpr int64_t kLinkSlowMs = 300000;
constexpr int64_t kLinkAskedMs = 2000;
constexpr int64_t kLinkAfterMs = 60000;
constexpr int64_t kLinkCutMs = 3000;
constexpr int64_t kLinkDarkHoldMs = 1500;
constexpr int64_t kLinkLowMs = 30000;
constexpr uint32_t kLinkLowWaitMs = 2000;
constexpr uint32_t kLinkAheadSongs = 8;
constexpr int64_t kLinkAheadMs = 900000;
constexpr size_t kLinkStateTail = proto::tlvHeaderBytes + 8;
constexpr size_t kLinkCmdsKept = 32;
constexpr size_t kLinkCmdPhones = 4;
constexpr int64_t kLinkLateMs = 2500, kLinkLevelMs = 1500;
constexpr size_t kLinkCmdBytes = 1024;
constexpr int64_t kLinkArtStallMs = 10000;
constexpr int64_t kLinkLatelyMs = 120000;
constexpr int64_t kLinkLatchMs = 75000;
constexpr int64_t kLinkLatchCapMs = 3600000;
constexpr int64_t kLinkWantMs = 1800000;
constexpr int64_t kLinkLatchGapMs = 300000;
constexpr uint8_t kLinkLatchPkg = 1;
constexpr uint8_t kLinkLatchUpd = 2;
constexpr uint8_t kLinkLatchApp = 4;
constexpr uint8_t kLinkLatchBook = 8;
constexpr uint16_t kLinkBookMinor = 61;
static_assert(kLinkBookMinor <= proto::minor);
constexpr size_t kLinkBookWaits = 16;
constexpr long kLinkWebArtGets = 4;
constexpr int64_t kWebSpotMs = 300000;
constexpr int64_t kWebEndMs = 1000;
constexpr int64_t kScrobPhoneGraceMs = 120000;
constexpr int64_t kLinkPageWaitMs = 5000;
constexpr size_t kQpPinMax = 4096;
constexpr size_t kLinkInfoLineMax = 4096;
constexpr int64_t kPlEditWaitMs = 1000;
constexpr size_t kLinkDevPeers = 4;
constexpr size_t kWebPending = 2;
constexpr size_t kWebOpensMax = 10;
constexpr size_t kWebCardWaits = 4;
constexpr uint32_t kLinkIndexSlice = 2048;
constexpr int64_t kLinkIndexGapMs = 16;
constexpr size_t kLinkNameBytes = 64;

enum class LinkClass : uint8_t { bt, dev, web };

inline LogBy link_by(LinkClass c)
{
    switch (c) {
    case LinkClass::bt:
        return LogBy::Phone;
    case LinkClass::dev:
        return LogBy::Dev;
    case LinkClass::web:
        return LogBy::Web;
    }
    return LogBy::Unknown;
}

enum class LinkSlot : uint8_t { None, Rest, Saver };

class App;
class LogStream;
class ArtService;
class Snapshot;
struct PlaylistSet;
struct PushDone;
struct LrcDone;
struct GetDone;
struct UpdDone;
struct BtEvent;
struct PlayEntry;
class WebCards;
struct WebCardJob;
struct WebOpenJob;
class WebStreams;
enum class DelWhy : uint8_t;
struct WebChange;
struct WebNow;
struct WebRemote;
struct WebTrashSum;
struct WebPart;
struct WebPutReq;
struct WebOpReq;
struct WebCancel;

struct LinkTime {
    int64_t mono = 0, boot = 0;
};

using LinkClock = std::function<LinkTime()>;

struct LinkSyncLine {
    std::string name, text;
};

struct LinkSyncKind {
    std::string key, title;
    bool on = true;
};

struct LinkSyncView {
    bool grouped = false, goes = false, held = false, removes = false;
    uint8_t mode = 0;
    uint32_t differ = 0, no_rev = 0;
    std::string now, from, no;
    std::vector<LinkSyncLine> lines;
    std::vector<LinkSyncKind> kinds;
};

struct LinkAddrRow {
    uint64_t id = 0;
    std::string name, address;
    bool read_only = false;
};

struct LinkAddrView {
    uint32_t rev = 0, rows = 0;
    bool shown = false;
    uint64_t playing = 0;
    std::string line;
};

struct LinkSig {
    uint64_t track = 0;
    std::string title, artist, album, phone_name, isrc, phone_address, service;
    uint32_t duration = 0, art_crc = 0, track_no = 0, tracks = 0;
    int source = 0, output = 0, repeat = 0, volume = 0, max_volume = 0;
    bool playing = false, held = false, shuffle = false;
    uint32_t queue_rev = 0, slot = 0, slots = 0, key = 0;
    int64_t position = 0, length = 0, sleep_at = -1;
    int battery = -1, lyrics = -1, favorite = -1, heart = -1, volume_pct = 0, step_pct = 0, max_pct = 0, eq_out = 0,
        card = -1;
    uint32_t lyrics_crc = 0, lyrics_crc_full = 0, play_log = 0, card_log = 0, scrob_rev = 0, art_rev = 0;
    uint8_t scrob_refused = 0;
    int lyrics_syl = -1, lyrics_from = -1;
    bool lyrics_want = false;
    int32_t lyrics_offset = 0;
    bool charging = false, receiver = false, art = false, card_queue = false;
    int64_t card_free = -1, card_total = -1;
    bool img_hold = false, upd_hold = false, buffering = false, scan_failed = false, folders = false;
    int svc_fav = -1;
    uint64_t phone_file = 0, service_key = 0;
    uint32_t ahead_ms = 0;
    bool book = false, stretch = false, sleep_end = false;
    uint32_t speed = 100;
    uint32_t pcm_rate = 0, apps = 0;
    int pcm_format = 0, scrob_mode = 0;
    bool pcm_dop = false, adb_off = false, gpu_off = false, unit_low = false;
    uint8_t scrob_parked = 0, sync_run = 0;
    int64_t about_free = -1, about_total = -1;
    uint32_t out = 0;

    bool same(const LinkSig& o) const
    {
        return track == o.track && title == o.title && artist == o.artist && album == o.album && isrc == o.isrc &&
               duration == o.duration && phone_name == o.phone_name && art == o.art && art_crc == o.art_crc &&
               track_no == o.track_no && tracks == o.tracks && source == o.source && output == o.output &&
               repeat == o.repeat && volume == o.volume && max_volume == o.max_volume && playing == o.playing &&
               held == o.held && shuffle == o.shuffle && queue_rev == o.queue_rev && slot == o.slot && slots == o.slots &&
               sleep_at == o.sleep_at && battery == o.battery && charging == o.charging &&
               card_free == o.card_free && card_total == o.card_total && lyrics == o.lyrics && favorite == o.favorite &&
               volume_pct == o.volume_pct && step_pct == o.step_pct && max_pct == o.max_pct && lyrics_crc == o.lyrics_crc &&
               lyrics_crc_full == o.lyrics_crc_full && lyrics_syl == o.lyrics_syl && lyrics_offset == o.lyrics_offset &&
               lyrics_from == o.lyrics_from && lyrics_want == o.lyrics_want &&
               heart == o.heart && eq_out == o.eq_out &&
               card == o.card && play_log == o.play_log && card_log == o.card_log && receiver == o.receiver &&
               scrob_rev == o.scrob_rev && scrob_refused == o.scrob_refused && img_hold == o.img_hold &&
               upd_hold == o.upd_hold && buffering == o.buffering && phone_file == o.phone_file &&
               phone_address == o.phone_address && service == o.service && service_key == o.service_key && book == o.book && stretch == o.stretch &&
               sleep_end == o.sleep_end && speed == o.speed && scan_failed == o.scan_failed &&
               folders == o.folders && svc_fav == o.svc_fav && pcm_rate == o.pcm_rate && pcm_format == o.pcm_format &&
               pcm_dop == o.pcm_dop && adb_off == o.adb_off && gpu_off == o.gpu_off && unit_low == o.unit_low &&
               apps == o.apps && scrob_parked == o.scrob_parked && scrob_mode == o.scrob_mode &&
               about_free == o.about_free && about_total == o.about_total && card_queue == o.card_queue &&
               sync_run == o.sync_run && out == o.out;
    }

    bool urgent(const LinkSig& o) const
    {
        return playing != o.playing || (held != o.held && track == o.track) || source != o.source ||
               charging != o.charging || output != o.output || out != o.out || shuffle != o.shuffle ||
               repeat != o.repeat || volume != o.volume || max_volume != o.max_volume || volume_pct != o.volume_pct ||
               step_pct != o.step_pct || max_pct != o.max_pct || queue_rev != o.queue_rev || slots != o.slots ||
               sleep_at != o.sleep_at || sleep_end != o.sleep_end || speed != o.speed || card != o.card ||
               receiver != o.receiver || img_hold != o.img_hold || upd_hold != o.upd_hold || sync_run != o.sync_run ||
               buffering != o.buffering || phone_file != o.phone_file || phone_address != o.phone_address;
    }

    bool slow(const LinkSig& o, bool card) const
    {
        LinkSig s = *this;
        s.battery = o.battery;
        if (card) {
            s.card_free = o.card_free;
            s.card_total = o.card_total;
            s.about_free = o.about_free;
            s.about_total = o.about_total;
        }
        return s.same(o);
    }
};

struct LinkQpSig {
    uint32_t marks = 0, rev = 0, lib = 0;
    uint64_t svc = 0;
    bool wait = false, history = true;

    bool same(const LinkQpSig& o) const
    {
        return marks == o.marks && rev == o.rev && lib == o.lib && svc == o.svc && wait == o.wait &&
               history == o.history;
    }
};

struct LinkQpHead {
    uint32_t total = 0, counts[3] = {};
    bool waiting = false;
};

struct LinkResult {
    uint8_t code = 0;
    const char *text = nullptr, *detail = nullptr;

    explicit LinkResult(uint8_t c = 0, const char* t = nullptr, const char* d = nullptr)
        : code(c), text(t), detail(d)
    {
    }
};

struct LinkListEdit {
    uint8_t op = 0;
    std::string source;
    bool favorites = false;
    std::vector<uint32_t> tracks;
    uint32_t row = 0, track = 0, added = 0, to = 0;
    int step = 0;
    long dest = -1;
    std::string name, made;
};

struct LinkQueueItem {
    uint64_t id = 0;
    std::string title, album, service, phone_address;
    std::vector<std::string> artists, mbids;
    uint32_t dur_ms = 0;
    uint64_t service_key = 0, phone_file = 0;
    bool book = false;
    uint32_t row = 0;
    std::string origin;
};

struct LinkPivot {
    std::string name;
    std::vector<LinkWriter> rows;
};

struct LinkSchema {
    std::vector<LinkPivot> rows, legacy;
    std::string live;
    uint32_t defs = 0;
};

enum class LinkPages : uint8_t { None, Led, Hold };
constexpr int kLinkRowSets = 4;
constexpr int link_row_set(bool web, LinkPages p) { return web ? 1 : p == LinkPages::None ? 0 : (int)p + 1; }

struct LinkEqName {
    std::string key, name;
    bool preset = false;
};

struct LinkEq {
    std::string key, graphic_key;
    std::vector<LinkEqName> names, graphic_names;
    LinkWriter ints, gains;
    bool graphic = false, on = true, has_total = false, has_peak = false;
    uint32_t target = 0;
    int32_t total10 = 0, peak10 = 0;
    std::string headset, total_off, origin;
    std::vector<uint8_t> act;
};

struct WebPlay {
    uint32_t gen = 0, id = 0, play_gen = 0, dur_ms = 0, begin_ms = 0, end_ms = 0, carried = 0, carried_heard = 0,
             samples = 0;
    int volume = -1;
    int32_t gain_track = 0, gain_album = 0;
    std::optional<int32_t> ref_track, ref_album;
    uint8_t channels = 0;
    uint64_t track = 0, size = 0, served = 0, file_ms = 0, cover = 0;
    int64_t seen = 0, pos_ms = 0, seek_to = -1, seek_at = 0, spot_at = 0, spot_ms = -1;
    int seek_left = 0;
    std::string stream, rel, mime;
    PlayEntry text;
    PlaySong song;
    PlayTracker tracker{true};
    std::vector<PlayEntry> owed;
    bool playing = false, handoff = false, frozen = false, heard = false, shuffle = false, repeat = false,
         untagged = false, continues = false, book = false, whole = false;
};

class LinkServer : public LinkHandler {
public:
    LinkServer(App& app, const LinkHello& hello, LinkClock clock);
    ~LinkServer();
    LinkServer(const LinkServer&) = delete;
    LinkServer& operator=(const LinkServer&) = delete;

    void set_epoll(int ep) { ep_ = ep; }
    void set_late(bool on);
    void flush(int64_t now);
    void set_art(ArtService* a) { art_ = a; }
    void set_pull(const std::string& flag) { pull_flag_ = flag; }
    void set_phone_flag(const std::string& flag) { phone_flag_ = flag; }
    void set_svc(LinkSvc* s);
    void set_scrob(LinkScrob* s);
    void set_scrob_sign(LinkScrobSign* s) { sign_ = s; }
    void set_tag_finder(LinkTagFind* f) { tag_finder_ = f; }
    void scrob_web(int64_t now);
    bool svc_phone() const;
    bool linked(uint32_t gen) const;
    void set_pull_sink(LinkPull::Sink s) { pull_.set_sink(std::move(s)); }
    const LinkPull& pull() const { return pull_; }
    uint32_t pull_session() const { return pull_gen_; }
    size_t pull_items() const { return pull_list_.size(); }
    void set_stream_owner(std::function<std::string()> f) { stream_owner_ = std::move(f); }
    void set_phone(PhoneHub* h);
    int phone_tag_fd() const { return tag_job_ ? tag_job_->fd() : -1; }
    void phone_tags(const std::string& path, bool current);
    void phone_queue(std::vector<std::string> paths);
    void set_nophonecard(const std::string& flag) { nophonecard_ = flag; }
    void set_phone_card(std::function<std::string()> f) { phone_card_ = std::move(f); }
    void set_phone_put(std::function<void(const std::string&, std::vector<uint8_t>)> f) { phone_put_ = std::move(f); }
    void set_lpa_fresh(std::function<bool()> f) { lpa_fresh_ = std::move(f); }
    void set_fetch_done(std::function<void(const LrcDone&)> f) { fetch_done_ = std::move(f); }
    void art_done(int64_t now);
    void open(int fd, const std::string& device, bool refused, int64_t now);
    void open_web(int fd, const std::string& ip, int64_t now);
    void set_web(WebAuth* w);
    void set_cards(WebCards* c);
    void set_area(WebCards* c) { area_ = c; }
    void set_book_area(std::function<uint64_t()> floor) { book_area_ = std::move(floor); }
    void set_book_rescan(std::function<void(const std::string&)> f) { book_rescan_ = std::move(f); }
    void set_web_rescan(std::function<void(const std::vector<std::string>&, bool, const std::vector<LogBy>&)> f)
    {
        web_rescan_ = std::move(f);
    }
    void mtp_moved(const std::vector<M3uMove>& moves);
    void area_moved(const std::vector<M3uMove>& moves, LogBy by, bool trash);
    void mtp_end();
    uint32_t moves_waiting() const;
    uint32_t area_waiting() const;
    void set_booked(std::function<uint64_t()> f) { booked_ = std::move(f); }
    bool writes_card() const { return up_ || !up_jobs_.empty() || run_.jobs; }
    void set_streams(WebStreams* s) { streams_ = s; }
    void set_logs(LogStream* s) { log_stream_ = s; }
    void web_page(bool open);
    void carry_back(uint32_t gen, uint32_t play, PlayCarry c);
    bool web_active() const { return run_.open || web_streaming() || logs_.gen || file_.gen || photo_.gen; }
    bool web_live(const WebPlay& w, int64_t now) const
    {
        return w.playing && now - w.seen < proto::webSampleMs * proto::deadIntervals;
    }
    bool web_streaming() const
    {
        int64_t now = clock_().boot;
        return std::any_of(plays_.begin(), plays_.end(), [&](const WebPlay& w) { return web_live(w, now); });
    }
    void web_served(const std::string& id, uint64_t bytes);
    void web_left(const std::string& id);
    void web_plays_dropped();
    void web_heard_all();
    bool web_browser(std::string& label) const;
    WebNow web_now();
    void web_remote(const WebRemote& r, int64_t now);
    bool web_data_low() const { return data_low_; }
    LinkResult web_empty(const std::vector<uint64_t>& ids, uint64_t key);
    LinkResult web_restore_all();
    WebTrashSum web_trash_sum(std::vector<uint64_t>* ids = nullptr) const;
    bool web_trashed() const { return trashed_; }
    std::vector<WebChange> web_changes() const;
    void web_arm() { web_arm_ = true; }
    void web_disarm() { web_arm_ = false; }
    bool web_armed() const { return web_arm_; }
    void web_usb(const std::string& host) { web_usb_host_ = host; }
    bool web_usb_made() const { return web_usb_made_; }
    const std::string& web_usb_label() const { return web_usb_label_; }
    void web_usb_seen()
    {
        web_usb_made_ = false;
        web_usb_label_.clear();
    }
    const WebAsk* web_ask() const { return web_ask_.gen ? &web_ask_ : nullptr; }
    void web_answer(bool ok, int64_t now);
    void web_forget(uint32_t id, int64_t now);
    void web_forget_all(int64_t now);
    void web_drop_account(int64_t now);
    bool web_admit(const std::string& ip, int64_t now);
    void web_end(int64_t now);
    size_t web_sessions() const;
    int64_t web_used() const;
    bool web_slowed(size_t& tries, int64_t& wait, std::vector<std::string>& ips);
    void end(const std::string& device, const std::string& why);
    void forget(const std::string& device);
    void replace(const std::string& device, int64_t now);
    void bye(uint8_t reason, int64_t now);
    void set_books(bool on);
    void set_playlists(bool on);
    bool owns(int fd) const;
    void ready(int fd);
    void poll(int64_t now);
    int64_t next_at() const;
    void wake() { next_at_ = 0; }
    bool connected() const;
    bool working(int64_t now);
    bool latched() const { return !latch_.empty(); }
    bool has_session() const;
    bool phone_lately(int64_t now) const;
    std::vector<int> session_fds() const;
    bool live_peer(const std::string& device) const;
    bool card_reader() const;
    bool card_linked() const;
    bool about_linked() const;
    bool window_linked(int bit) const;
    bool scrob_defer(int64_t now) const;
    size_t sessions() const { return peers_.size(); }
    size_t play_waits() const { return play_waits_.size(); }
    bool can_ask(uint8_t type) const { return ask_peer(type) != nullptr; }
    bool ask_open() const { return ask_gen_ != 0; }
    bool art_block(uint8_t cmd, const std::string& name, const std::string& mbid, uint32_t crc, int64_t now);
    bool art_pick(const std::string& name, const std::string& mbid, int64_t now);
    bool upd_want(const std::string& version, uint32_t seq, const std::string& hash, int64_t now);
    void upd_want_drop() { want_clear(); }
    bool upd_wants() const { return hello_.features >> proto::feature::updWant & 1; }
    void hello(LinkHello& reply, uint64_t app_features) override;
    void command(LinkCommand& c, int64_t now) override;
    void lyrics_offset_set(uint64_t id);
    void eq_exported(const PersistMade& m, int64_t now);

private:
    struct EqPush {
        std::string names;
        size_t at = 0;
        bool graphic = false, lost = false;
    };
    struct WebPeer {
        enum Step : uint8_t {
            idle,
            begin,
            end,
            sas,
            ask,
            paired,
            account,
            spake,
            proof,
            remember,
            auth,
            authed,
            sealing,
            done
        };
        std::string ip;
        WebNonce nonce{};
        Step step = idle;
        uint32_t token = 0;
        int64_t used = 0;
        bool known = false, reset = false, confirm = false, usb = false;
        WebKey commit{}, next{}, key{};
        WebToken evicted;
        std::string label;
        WebSeal* seal = nullptr;
        std::shared_ptr<WebOp> op;
        LinkCommand c;
        uint32_t scrob_seq = 0;
        bool scrob_on = false, sync_on = false;
        int64_t sync_at = 0;
        std::vector<uint8_t> sync_sent;
        bool addr_on = false, addr_shown = false;
        uint32_t addr_rev = 0;
        int64_t addr_at = 0;
        std::vector<uint8_t> addr_sent;

        ~WebPeer()
        {
            link_wipe(next.data(), next.size());
            link_wipe(key.data(), key.size());
        }
        bool waits() const
        {
            return step == begin || step == sas || step == account || step == spake || step == remember ||
                   step == auth || step == sealing;
        }
        bool pairing() const { return step == begin || step == end || step == sas || step == ask; }
        bool spared() const { return pairing() || step == paired; }
    };
    struct IndexReq {
        LinkCommand c;
        int64_t deadline = 0;
        uint32_t rev = 0, snap = 0;
        LinkIndex walk;
    };
    struct Ahead {
        uint32_t key = 0;
        int64_t ms = 0;
    };
    struct Low {
        bool on = false, renew = false;
        int64_t from = -1, floor = 0, worked = -1, quiet = 0;
        size_t at = 0;
        int64_t ms = 0;
        std::vector<Ahead> ahead;
    };
    struct Peer {
        std::unique_ptr<LinkSession> s;
        std::string device;
        LinkClass cls = LinkClass::bt;
        uint32_t gen = 0, push = 0;
        bool refused = false, hello = false, upd = false, upd_go = false, pkg = false, book = false, book_area = false, phone = false, pull = false,
             token_said_del = false, token_said_scrob = false, token_said_pl = false, token_said_sync = false;
        int64_t hello_at = -1, frame_at = -1;
        int fd = -1, events = -1;
        bool ready = false, copy_wait = false, copy_owed = false, bye_owed = false, sent_log_owner = false;
        PhoneStage stage;
        uint32_t schema = 0, settings = 0, live_rev = 0;
        std::vector<uint8_t> svc_state, svc_state_key;
        int64_t svc_state_at = -1;
        bool svc_stated = false, svc_state_now = false, card_read = false, card_log = false, state_owed = false;
        std::map<uint64_t, uint32_t> card_newest, card_done;
        std::set<uint64_t> card_lost;
        std::string eq[4], eq_names[4];
        EqPush eq_push[4];
        std::unique_ptr<PhonePort> port;
        LinkSig sent;
        uint32_t sent_rev = 0, sent_qp = 0;
        int64_t sent_at = -1, seen = -1, sent_scan = -1, sent_scan_at = -1, sent_off = 0, seen_off = 0;
        int64_t wait_at = -1, asked_at = -1;
        Low low;
        std::unique_ptr<WebPeer> web;
        std::unique_ptr<IndexReq> idx;
    };
    struct StateBody {
        uint32_t key = 0, rev = 0, qrev = 0;
        int64_t scan = -1, sample = 0, off = 0;
        LinkSig sig, s;
        LinkWriter w;
    };
    struct PollSig {
        bool sig = false, rev = false, qp = false, scan = false, scan_any = false;
        LinkSig s;
        uint32_t lib = 0, qrev = 0;
        int64_t found = -1, any = -1;
    };
    struct RowBuild {
        std::vector<LinkPivot> schema, legacy;
        std::string schema_sig, legacy_sig, live, text;
        uint64_t pick = 0;
        uint32_t schema_rev = 0, legacy_rev = 0, live_rev = 0, settings_rev = 0, gen = 0, prefs = 0, defs = 0;
        bool legacy_on = false, made = false, led = false;
    };

    void open_peer(int fd, const std::string& device, const std::string& ip, bool refused, int64_t now);
    void tick(Peer& p, int64_t now);
    void hello_peer(Peer& p, const LinkCommand& c, int64_t now);
    void web_open(Peer& p);
    void web_hello(Peer& p, LinkHello& reply);
    bool web_command(Peer& p, LinkCommand& c, int64_t now);
    bool web_pairing(const Peer& p) const;
    bool web_usb_open(const Peer& p) const;
    void web_paired(Peer& p, int64_t now);
    void web_signin();
    void web_pair_begin(Peer& p, LinkCommand& c, int64_t now);
    void web_pair_end(Peer& p, LinkCommand& c, int64_t now);
    void web_account(Peer& p, LinkCommand& c, int64_t now);
    void web_login_info(Peer& p, LinkCommand& c, int64_t now);
    void web_login_begin(Peer& p, LinkCommand& c, int64_t now);
    void web_login_end(Peer& p, LinkCommand& c, int64_t now);
    void web_auth(Peer& p, LinkCommand& c, int64_t now);
    void web_defer(Peer& p, LinkCommand& c, WebPeer::Step step, std::shared_ptr<WebOp> op);
    void web_done(Peer& p, int64_t now);
    void web_key(Peer& p, const WebKey& ikm, bool hold);
    bool web_bound(Peer& p, uint32_t token, int64_t now);
    bool web_room(const Peer& p, uint32_t token, int64_t now) const;
    bool web_seat(Peer& p, int64_t now);
    void web_evicted(WebPeer& w, int64_t now);
    void web_full(Peer& p, const LinkCommand& c, int64_t now);
    void web_use(Peer& p, const LinkCommand& c, int64_t now);
    void web_bye(const std::function<bool(const Peer&)>& which, uint8_t reason, int64_t now);
    void web_poll(int64_t now);
    bool web_swap(int64_t now);
    void web_wake(int64_t now);
    bool card_command(Peer& p, LinkCommand& c, int64_t now);
    WebCards* store(bool area) const { return area ? area_ : cards_; }
    bool store_of(const LinkCommand& c, bool& area) const;
    uint8_t card_gate(const char*& text, bool area = false) const;
    size_t card_queued(uint32_t gen) const;
    bool dry_held() const;
    bool card_moving() const;
    LinkResult card_write(Peer& p, int64_t now, bool work, bool area);
    LinkResult card_quiet(bool moved, bool area = false) const;
    LinkResult card_change(Peer& p, int64_t now, bool work, bool moved, bool area);
    void quiet_poll(int64_t now);
    bool up_wait(Peer& p, const LinkCommand& c, int64_t now);
    void card_poll(int64_t now);
    void drain_tick(int64_t now);
    void card_prep(int64_t now);
    void store_prep(bool area, int64_t now);
    void store_sum(bool area);
    bool card_on() const;
    WebTrashSum store_trash(bool area, bool ids) const;
    void trash_steps(bool area);
    void trash_notes(int64_t now);
    void area_lists(int64_t now);
    void area_end();
    void mtp_follow(int64_t now);
    bool moves_due() const;
    void moves_owed();
    void run_end();
    void run_changed(const std::vector<std::string>& changed, LogBy by);
    std::shared_ptr<WebCardJob> restore_step(bool area);
    std::shared_ptr<WebCardJob> empty_step(bool area);
    std::string web_label(const Peer& p) const;
    void web_closed(const Peer& p, int64_t now);
    bool upload_command(Peer& p, LinkCommand& c, int64_t now);
    void put_cmd(Peer& p, LinkCommand& c, int64_t now);
    void data_cmd(Peer& p, const LinkCommand& c, int64_t now);
    void mark_cmd(Peer& p, LinkCommand& c, int64_t now);
    void end_cmd(Peer& p, LinkCommand& c, const std::string& sha);
    void up_ops(Peer& p, LinkCommand& c, bool cancel, bool area, int64_t now);
    void up_data(uint64_t offset, std::string data);
    void up_poll(int64_t now);
    void up_watch(int64_t now);
    void up_end(uint8_t code, const char* text, const char* why, int64_t now);
    void up_free(const char* why, int64_t now);
    void up_keep(uint32_t gen, uint32_t id, const std::string& name, uint64_t key);
    bool up_held(const Peer& p) const;
    void phone_list(Peer& p, LinkCommand& c, int64_t now);
    LinkResult phone_rows(const Peer& p, const LinkCommand& c, bool replace, std::vector<uint32_t>& rows);
    LinkResult phone_play(const Peer& p, LinkCommand& c, int64_t now);
    LinkResult phone_add(Peer& p, const LinkCommand& c, int64_t now);
    bool phone_bit(const Peer& p) const { return p.phone && p.s->app_bit(proto::feature::phoneFiles); }
    bool log_owner(const Peer& p) const;
    void pull_poll(int64_t now);
    void pull_check(int64_t now);
    void pull_stop(int64_t now);
    void phone_poll(int64_t now);
    void phone_art(int64_t now);
    void phone_art_done(const LinkAnswer& a, int64_t now);
    bool ask_on(Peer& p, uint8_t type, const LinkWriter& w, const std::string& name, int64_t now);
    bool phone_take(Peer& p, int64_t now);
    void watch(Peer& p, bool out = true);
    void unwatch(int fd);
    void state(Peer& p, int64_t now);
    bool state_push(Peer& p, int64_t now);
    bool stale(Peer& p, int64_t now);
    bool drifted(Peer& p, int64_t position, int64_t now, int64_t loop = 0);
    bool quiet(const Peer& p) const;
    int64_t since(const Peer& p, int64_t now) const;
    bool cut(const Peer& p, const LinkSig& sig, int64_t now) const;
    bool low_bit(const Peer& p) const { return p.s->app_bit2(proto::val::FEATURE2::lowPower); }
    bool low_fit(const Peer& p, const LinkSig& sig) const;
    void low_step(Peer& p, const LinkSig& sig, int64_t now);
    int64_t low_at(Peer& p, const LinkSig& sig, bool moved, bool changed, int64_t now);
    std::vector<Ahead> low_ahead(const Peer& p, LinkWriter* w = nullptr) const;
    int64_t low_plays(const LinkSig& sig) const;
    int64_t hold_until(int64_t now);
    bool card_cause();
    bool songs_cause();
    bool list_area(uint64_t op, const std::string& source, bool favorites) const;
    bool play_cause();
    uint8_t card_err(const Peer& p) const;
    void card_state(Peer& p, int64_t now);
    uint8_t card_abort(const Peer& p) const;
    void fail_card(Peer& p, const LinkCommand& c, int64_t now);
    LinkSig sig(int64_t now);
    LinkSig poll_sig(int64_t now);
    uint32_t poll_rev();
    uint32_t poll_qp();
    int64_t poll_scan(bool any);
    void image(Peer& p, LinkCommand& c, int64_t now);
    void image_done(PushDone& d, int64_t now);
    void lyrics(Peer& p, LinkCommand& c, int64_t now);
    uint8_t phone_lrc(const Peer& p, const LinkCommand& c, bool put, std::string& rel);
    void lyrics_done(LrcDone& d, int64_t now);
    void lyrics_gone(const LrcDone& d, int64_t now);
    void fetch_skip(Peer& p, LinkCommand& c, int64_t now);
    void skip_done(LrcDone& d, int64_t now);
    void probe_lyrics(int64_t now);
    void lyr_svc(Peer& p, const LinkCommand& c, int64_t now);
    void lyr_get(Peer& p, LinkCommand& c, int64_t now);
    void lyr_get_done(LrcDone& d, int64_t now);
    void lyr_reply(Peer& p, const LinkCommand& c, const std::vector<LrcLine>& lines,
                   const std::vector<std::string>& plain, const LrcCredit& credit, uint32_t crc, uint32_t crc_full,
                   int32_t shift, bool timed, uint32_t offset, bool has_have, uint32_t have, bool has_full,
                   uint32_t have_full, int64_t now);
    void lyr_offset(Peer& p, LinkCommand& c, int64_t now);
    bool offset_fresh(const LrcDone& d, uint64_t id) const;
    void fill_offsets(LrcJob& j) const;
    bool pushing(bool pkg, const std::string& except = std::string()) const;
    void upd_abort(Peer& p, bool pkg, uint32_t offset, uint8_t code, int64_t now);
    void upd_data(Peer& p, LinkCommand& c, bool pkg, int64_t now);
    void upd_abort_all(const UpdDone& d, int64_t now);
    void update(Peer& p, LinkCommand& c, int64_t now);
    void update_done(UpdDone& d, int64_t now);
#ifdef FD_IMAGE_NOTICE
    void image_notice(Peer& p, LinkCommand& c, int64_t now);
    void notice_done(UpdDone& d, int64_t now);
#endif
    void pkg_cmd(Peer& p, LinkCommand& c, int64_t now);
    void pkg_done(UpdDone& d, int64_t now);
    bool book_pushing(const std::string& except) const;
    void book_abort(Peer& p, uint32_t offset, uint8_t code, int64_t now);
    void book_data(Peer& p, LinkCommand& c, int64_t now);
    void book_cmd(Peer& p, LinkCommand& c, int64_t now);
    void book_done(UpdDone& d, int64_t now);
    void book_poll(int64_t now);
    void want_answer(const LinkAnswer& a);
    void want_fail(const Peer& p, const LinkCommand& c);
    void want_end(const LinkAnswer& a);
    void want_refused(uint32_t gen, uint8_t code, bool other = false);
    void want_clear();
    void svc_keys(Peer& p, LinkCommand& c, int64_t now);
    void scrob_auth(Peer& p, LinkCommand& c, int64_t now);
    void scrob_poll(int64_t now);
    void scrob_get(Peer& p, LinkCommand& c, int64_t now);
    void scrob_lastfm(Peer& p, LinkCommand& c, int64_t now);
    void scrob_lb(Peer& p, LinkCommand& c, int64_t now);
    void scrob_out(Peer& p, LinkCommand& c, int64_t now);
    void scrob_reply(Peer& p, const LinkCommand& c, int64_t now);
    void scrob_tick(int64_t now, bool flush);
    LinkWriter scrob_body(const LinkScrobState& st, int64_t now) const;
    LinkWriter sync_body() const;
    LinkWriter sync_run_rec() const;
    void sync_info(Peer& p, LinkCommand& c, int64_t now);
    void sync_cfg(Peer& p, LinkCommand& c, int64_t now);
    void sync_run(Peer& p, LinkCommand& c, int64_t now);
    void sync_tick(int64_t now);
    LinkWriter addr_head(const LinkAddrView& v) const;
    void addr_op(Peer& p, LinkCommand& c, int64_t now);
    LinkResult addr_page(Peer& p, const LinkCommand& c, uint32_t& next, uint32_t& rev, int64_t now);
    void addr_tick(int64_t now);
    bool sync_bit(const Peer& p) const;
    bool scrob_bit(const Peer& p) const
    {
        return comp(p) && scrob_ && feature(proto::feature::scrobWifi) && p.s->app_bit(proto::feature::scrobWifi);
    }
    void svc_ask(Peer& p, LinkCommand& c, int64_t now);
    void svc_poll(int64_t now);
    void svc_waits(int64_t now);
    void svc_defers(int64_t now);
    void svc_state(int64_t now);
    bool svc_account(const Peer& p) const;
    void svc_relay(int64_t now);
    void svc_answer(const LinkAnswer& a);
    bool svc_open(const Peer& p) const;
    bool app_open(const Peer& p) const;
    void app_cmd(Peer& p, LinkCommand& c, int64_t now);
    void app_poll(int64_t now);
    bool app_held(const Peer& p) const;
    Peer* svc_peer();
    bool pkce_due() const;
    void art_get(Peer& p, LinkCommand& c, int64_t now);
    void svc_art_get(Peer& p, LinkCommand& c, int64_t now);
    void svc_art_poll(int64_t now);
    bool svc_art_job(uint32_t gen, const LinkCommand& c, const std::string& id, uint64_t key, const SvcArtFile& f,
                     uint32_t offset, bool has_have, uint32_t have, int64_t now);
    LinkResult svc_favorite(Peer& p, const LinkCommand& c, int64_t now);
    void art_get_done(GetDone& d, int64_t now);
    void art_get_started(uint32_t id, int64_t now);
    void art_reply(Peer& p, const LinkCommand& c, uint32_t offset, bool has_have, uint32_t have, int64_t now);
    void art_reply(Peer& p, const LinkCommand& c, const std::vector<uint8_t>& bytes, uint32_t crc, int w, int h,
                   uint64_t cid, uint32_t offset, bool has_have, uint32_t have, int64_t now);
    Peer* peer(uint32_t gen);
    bool in_flight(const Peer& p, uint8_t type) const;
    Peer* ask_peer(uint8_t type) const;
    const Peer* phone_peer() const;
    void phone_edge(int64_t now);
    void latch(Peer& p, uint8_t kind, int64_t now);
    void unlatch(const std::string& device, uint8_t kinds);
    void rx_ask(Peer& p, LinkCommand& c, int64_t now);
    void rx_poll(int64_t now);
    void rx_reply(Peer& p, const LinkCommand& c, const LinkResult& r, int64_t now);
    bool ask(uint8_t type, const LinkWriter& w, const std::string& name, int64_t now,
             int64_t timeout_ms = proto::requestTimeoutMs);
    void answers(int64_t now);
    uint32_t lib_rev();
    uint32_t lib_rev(bool web) { return lib_rev() + (web ? web_rev_ : 0); }
    uint32_t snap_rev();
    uint8_t rev_code(const LinkBody& b, bool list, bool need, bool web = false);
    bool feature(int bit) const { return (hello_.features >> bit) & 1; }
    bool slots(const Peer& p) const;
    bool live_rows(const Peer& p) const
    {
        return feature(proto::feature::liveRows) && p.s->app_bit(proto::feature::liveRows);
    }
    bool track_artist(const Peer& p) const
    {
        return feature(proto::feature::trackArtist) && p.s->app_bit(proto::feature::trackArtist);
    }
    bool lib_next(const Peer& p) const
    {
        return feature(proto::feature::libNext) && p.s->app_bit(proto::feature::libNext);
    }
    bool lib_delete_bit(const Peer& p) const
    {
        return feature(proto::feature::libDelete) && p.s->app_bit(proto::feature::libDelete);
    }
    bool qp_bit(const Peer& p) const
    {
        return feature(proto::feature::quickplay) && p.s->app_bit(proto::feature::quickplay);
    }
    bool pl_bit(const Peer& p) const
    {
        return feature(proto::feature::playlistEdit) && p.s->app_bit(proto::feature::playlistEdit);
    }
    bool info_bit(const Peer& p) const
    {
        return feature(proto::feature::trackInfo) && p.s->app_bit(proto::feature::trackInfo);
    }
    bool songs_bit(const Peer& p) const
    {
        return feature(proto::feature::artistSongs) && p.s->app_bit(proto::feature::artistSongs);
    }
    bool sect_bit(const Peer& p) const
    {
        return feature(proto::feature::libSections) && p.s->app_bit(proto::feature::libSections);
    }
    bool art_bit(const Peer& p) const
    {
        return comp(p) && feature(proto::feature::artId) && p.s->app_bit(proto::feature::artId);
    }
    bool kinds_bit(const Peer& p) const
    {
        return feature(proto::feature::outputKinds) && p.s->app_bit(proto::feature::outputKinds);
    }
    bool books_bit(const Peer& p) const
    {
        return feature(proto::feature::books) && p.s->app_bit(proto::feature::books);
    }
    bool heart_bit(const Peer& p) const
    {
        return feature(proto::feature::heartState) && p.s->app_bit(proto::feature::heartState);
    }
    bool pages_bit(const Peer& p) const
    {
        return feature(proto::feature::libPages) && p.s->app_bit(proto::feature::libPages);
    }
    bool now_bit(const Peer& p) const
    {
        return comp(p) && feature(proto::feature::nowState) && p.s->app_bit(proto::feature::nowState);
    }
    bool about_bit(const Peer& p) const
    {
        return comp(p) && feature(proto::feature::about) && p.s->app_bit(proto::feature::about);
    }
    bool syl_bit(const Peer& p) const
    {
        return feature(proto::feature::lyricsSyl) && p.s->app_bit(proto::feature::lyricsSyl);
    }
    bool made_bit(const Peer& p) const
    {
        return comp(p) && feature(proto::feature::srcMade) && p.s->app_bit(proto::feature::srcMade);
    }
    bool exact_bit(const Peer& p) const
    {
        return p.s->offered(proto::feature::lyricsExact) && p.s->app_bit(proto::feature::lyricsExact);
    }
    bool fetch_bit(const Peer& p) const
    {
        return feature(proto::feature::fetchShare) && p.s->app_bit(proto::feature::fetchShare);
    }
    uint32_t qp_rev();
    uint8_t qp_get(Peer& p, const LinkCommand& c, int64_t now);
    LinkResult qp_pin(Peer& p, const LinkCommand& c, int64_t now);
    bool old_peer(bool web) const;
    bool web_peer() const;
    static bool comp(const Peer& p) { return p.cls != LinkClass::web; }
    RowBuild& rows(const Peer& p) { return rows_[link_row_set(p.cls == LinkClass::web, row_pages(p))]; }
    LinkPages row_pages(const Peer& p) const
    {
        bool rich = p.cls != LinkClass::web && live_rows(p) && feature(proto::feature::rowPages) &&
                    p.s->app_bit(proto::feature::rowPages);
        return !rich ? LinkPages::None : p.s->app_minor() < kLinkHoldMinor ? LinkPages::Led : LinkPages::Hold;
    }
    bool pages_peer(LinkPages v) const;
    int eq_out(const Peer& p, const LinkBody& b) const;
    int eq_slots(const Peer& p) const;
    void refresh(int64_t now, bool settings_due, bool schema_due, bool web = false, LinkPages page = LinkPages::None);
    void settings(Peer& p, int64_t now);
    bool settings_push(Peer& p, int64_t now);
    void settings_first();
    void settings_command(Peer& p, LinkCommand& c, int64_t now);
    void push_schema(Peer& p, const std::vector<LinkPivot>& pivots, uint32_t rev, int64_t now);
    void push_eq(Peer& p, int out, int64_t now);
    bool library(Peer& p, LinkCommand& c, int64_t now);
    bool play_log(Peer& p, LinkCommand& c, int64_t now);
    void card_log(Peer& p, LinkCommand& c, int64_t now);
    uint8_t lib_get(Peer& p, const LinkCommand& c, int64_t now);
    LinkResult lib_index(Peer& p, LinkCommand& c, int64_t now);
    void idx_poll(int64_t now);
    void ren_poll(int64_t now);
    LinkResult lib_delete(Peer& p, LinkCommand& c);
    LinkResult del_target(const LinkCommand& c, LinkLib& lib, bool& album, uint32_t& index);
    static LinkResult del_why(DelWhy w);
    bool web_trash(Peer& p, LinkCommand& c, int64_t now);
    std::shared_ptr<const std::vector<int64_t>> web_added(const Snapshot& s) const;
    std::shared_ptr<const std::vector<uint32_t>> web_newest(const Snapshot& s) const;
    void web_play(Peer& p, LinkCommand& c, int64_t now);
    struct WebFile;
    void card_get(Peer& p, LinkCommand& c, int64_t now);
    void photo_get(Peer& p, LinkCommand& c, int64_t now);
    void tag_get(Peer& p, LinkCommand& c, int64_t now);
    void tag_set(Peer& p, LinkCommand& c, int64_t now);
    void tag_find(Peer& p, LinkCommand& c, int64_t now);
    void tag_list(Peer& p, LinkCommand& c, int64_t now);
    struct WebTagFind;
    bool tag_find_free(Peer& p, const LinkCommand& c, int64_t now);
    bool tag_find_take(uint32_t gen, WebTagFind& f);
    void tag_found(const WebTagFind& f, TagFound s, const LinkWriter& w);
    LinkWriter tag_list_body(uint32_t offset) const;
    void tag_poll(int64_t now);
    void tag_closed(uint32_t gen);
    bool tag_track(Peer& p, const LinkCommand& c, bool& area, std::string& rel, int64_t now);
    void photo_found(GetDone& d, int64_t now);
    bool file_take(WebFile& f, const Peer& p, LinkCommand& c);
    void file_tick(WebFile& f, int64_t now);
    void file_end(WebFile& f, const char* why, bool tell = true);
    void web_played(Peer& p, const LinkCommand& c);
    void web_heard(WebPlay& w);
    void web_owed(WebPlay& w);
    void web_spot(WebPlay& w, int64_t ms, bool end);
    void web_play_end(Peer& p, const LinkCommand& c);
    void web_waits(int64_t now);
    bool logs_offered() const;
    bool logs_may(const Peer& p) const;
    std::string logs_label(const Peer& p) const;
    void logs_get(Peer& p, LinkCommand& c, int64_t now);
    bool logs_serve(Peer& p, const LinkCommand& c, int64_t now);
    void logs_tick(int64_t now);
    void logs_end(const char* why, int64_t now);
    void logs_wake(int64_t now);
    void end_plays(const std::function<bool(const WebPlay&)>& which, const char* why, bool tell = true);
    void del_poll(int64_t now);
    LinkResult pl_edit(Peer& p, LinkCommand& c, int64_t now);
    void pl_poll(int64_t now);
    LinkResult track_info(Peer& p, const LinkCommand& c, int64_t now);
    bool bind_ready();
    void bind_issue(LinkHello& reply, uint64_t app_features);
    void card_hello(LinkHello& reply, uint64_t app_features);
    LinkResult bind_check(Peer& p, const char* name, bool& said);
    void bind_ask(Peer& p, LinkCommand& c, int64_t now);
    LinkResult play(const Peer& p, LinkCommand& c, int64_t now);
    LinkResult play_hold(const Peer& p, LinkCommand& c, uint32_t build, uint32_t token, LinkResult r,
                         uint32_t from = 0);
    LinkResult play_at(const Peer& p, const LinkCommand& c, int64_t now);
    void play_poll(int64_t now);
    uint8_t play_tags(const LinkCommand& c, PlayReq& r, const LinkLib& lib);
    uint8_t play_from(const LinkCommand& c, PlayReq& r, const LinkLib& lib);
    uint32_t carry_from(const Peer& p, const LinkCommand& c, uint64_t track, PlayCarry& out);
    static bool web_carry(WebPlay& w, PlayCarry& out);
    uint8_t source(const LinkCommand& c, std::vector<uint32_t>& tracks, std::string& origin, bool songs,
                   bool edit = false, bool play = false, bool keyed = false, bool web = false,
                   std::vector<uint8_t>* kept = nullptr);
    std::vector<uint32_t> seen_;
    LinkResult queue_add(Peer& p, const LinkCommand& c, int64_t now);
    uint8_t queue_page(Peer& p, const LinkCommand& c, int64_t now);
    std::function<void(const LinkQueueItem&, LinkWriter&)> queue_rec(const Peer& p, uint32_t snap) const;
    bool pages(Peer& p, uint8_t type, const LinkWriter& head, const uint8_t tags[4], uint32_t& at, uint32_t end,
               uint32_t total, const std::function<void(uint32_t, LinkWriter&)>& rec, int64_t now,
               uint8_t first_tag = 0, const std::vector<LinkWriter>* first = nullptr);

    struct CmdSeen {
        uint64_t id = 0;
        uint32_t gen = 0;
        uint16_t seq = 0;
        uint8_t type = 0;
        bool done = false, error = false;
        std::vector<uint8_t> body;
        std::vector<std::pair<uint32_t, LinkCommand>> again;
    };
    struct CmdPhone {
        std::string device;
        std::deque<CmdSeen> seen;
    };
    struct Level {
        std::string device;
        uint32_t level = 0, out = 0, rev = 0;
        int64_t at = INT64_MIN / 2, heard = INT64_MIN / 2, late = INT64_MIN / 2;
    };
    Level& level(const Peer& p, int64_t now);
    uint32_t level_now(const Peer& p) const;
    void level_hello(const Peer& p, int64_t now);
    LinkResult take_volume(Peer& p, const LinkCommand& c, int64_t now);
    bool cmd_again(Peer& p, LinkCommand& c, int64_t now);
    bool cmd_full(Peer& p, const LinkCommand& c, int64_t now);
    CmdSeen* cmd_open(uint32_t gen, const LinkCommand& c);
    void cmd_done(uint32_t gen, const LinkCommand& c, bool error, const std::vector<uint8_t>& body);
    void cmd_drop(uint32_t gen, const LinkCommand& c);
    struct DelWait {
        uint32_t gen = 0;
        uint64_t token = 0;
        LinkCommand c;
    };
    struct EqExportWait {
        uint32_t gen = 0;
        uint64_t seq = 0;
        LinkCommand c;
    };
    struct PlayWait {
        uint32_t gen = 0, build = 0, token = 0, from = 0;
        LinkCommand c;
    };
    struct PlEditReq {
        uint32_t gen = 0, row = 0, lib = 0, snap = 0;
        uint8_t op = 0;
        int step = 0;
        long dest = -1;
        bool favorites = false, keyed = false;
        uint64_t track = 0;
        int64_t at = 0;
        std::string source, name;
        LinkBody songs;
        LinkCommand c;
    };
    struct RenWait {
        uint32_t gen = 0;
        std::string to;
        LinkCommand c;
    };
    LinkResult pl_run(Peer& p, PlEditReq& q, LinkWriter& w, int64_t now);
    struct SkipAsk {
        uint8_t kind = 0;
        uint64_t track = 0;
        std::string text;
    };
    struct Pending {
        uint32_t id = 0, gen = 0, offset = 0, count = 0, have = 0, have_full = 0, rev = 0;
        bool has_have = false, has_full = false, svc = false;
        std::string service, device, phone;
        uint64_t key = 0;
        int64_t size = 0, mtime = 0;
        LinkCommand c;
        std::vector<SkipAsk> asks;
        std::shared_ptr<const Snapshot> snap;
    };
    struct ArtCache {
        bool ok = false, svc = false;
        uint64_t track = 0, key = 0, cid = 0;
        uint32_t rev = 0;
        int px = 0;
        std::string service;
        int64_t size = 0, mtime = 0;
        ArtJpeg jpg;
    };
    struct SvcArtWait {
        uint32_t gen = 0, offset = 0, have = 0;
        bool has_have = false;
        std::string id, ref;
        uint64_t key = 0;
        int64_t drop_at = 0;
        LinkCommand c;
    };
    std::vector<SvcArtWait> svc_arts_;
    struct SvcWait {
        uint32_t gen = 0;
        LinkCommand c;
        std::string id;
        int64_t drop_at = 0;
    };
    struct SvcDefer {
        uint32_t gen = 0, out_gen = 0;
        LinkCommand c;
        std::string id;
        int64_t drop_at = 0;
        bool out = false;
    };
    struct RxDefer {
        uint32_t gen = 0;
        int64_t drop_at = 0;
        LinkCommand c;
    };
    struct SvcRelay {
        uint32_t seq = 0;
        bool open = false, phone = false, asked = false;
    };
    struct SvcAsked {
        uint32_t seq = 0;
        std::string device;
        uint64_t url = 0;
        int64_t expires_at = 0;
        bool held = false, ended = false;
    };
    bool svc_end(Peer& p, const std::string& id, const SvcRelay& r, uint8_t result, const std::string& reason,
                 int64_t now);
    struct LyrCache {
        bool ok = false;
        uint64_t track = 0;
        uint32_t rev = 0, crc = 0, crc_full = 0;
        int32_t shift = 0;
        bool timed = false;
        std::vector<LrcLine> lines;
        std::vector<std::string> plain;
        LrcCredit credit;
    };

    App& app_;
    LinkHello hello_;
    bool lists_on_ = true;
    LinkClock clock_;
    ArtService* art_ = nullptr;
    std::vector<Pending> pending_;
    uint32_t req_ = 0, push_ = 0, ask_gen_ = 0;
    uint16_t ask_seq_ = 0;
    uint8_t ask_type_ = 0;
    struct Want {
        uint32_t gen = 0, seq = 0;
        int64_t at = 0;
        std::string version, hash;
    };
    Want want_;
    std::vector<std::unique_ptr<Peer>> peers_;
    Peer* ticking_ = nullptr;
    int ep_ = -1;
    uint32_t gen_ = 0, lib_rev_ = 0, snap_rev_ = 0, stat_rev_ = 0, fav_rev_ = 0, dislike_rev_ = 0,
             qp_rev_ = 0;
    std::string phone_dev_, phone_owed_;
    int64_t phone_owed_until_ = -1;
    uint32_t phone_gen_ = 0;
    bool phone_quiet_ = false;
    struct Latch {
        int64_t until = 0, since = 0;
        uint8_t kinds = 0;
        bool capped = false;
    };
    std::map<std::string, Latch> latch_;
    std::map<std::string, int64_t> latch_gap_;
    std::vector<CmdPhone> cmds_;
    std::vector<Level> levels_;
    uint32_t level_rev_ = 0;
    LinkQpSig qp_sig_;
    std::weak_ptr<const Snapshot> lib_;
    std::weak_ptr<const PlaylistSet> lists_;
    std::weak_ptr<const AlbumArtistList> artists_;
    bool by_album_ = false;
    std::vector<int> gone_;
    std::vector<StateBody> bodies_;
    PollSig once_;
    bool polling_ = false, late_ = false;
    int64_t next_at_ = -1, card_at_ = -1, woke_at_ = -1, phone_left_at_ = -1;
    RowBuild rows_[kLinkRowSets];
    std::string eq_sig_[4];
    size_t eq_names_[4] = {0, 0, 0, 0};
    LinkEq eq_[4];
    uint32_t eq_seen_ = 0, eq_levels_ = 0;
    bool eq_fresh_ = false, draft_wait_ = false, ran_ = false;
    int64_t schema_at_ = -1, schema_min_ = -1;
    std::map<uint64_t, LrcFlag> lyr_;
    std::set<uint64_t> lyr_asked_;
    uint32_t lyr_rev_ = 0;
    bool lyr_held_ = false;
    uint32_t lyr_get_ = 0;
    ArtCache art_cache_;
    LyrCache lyr_cache_;
    std::function<std::string()> stream_owner_;
    std::function<bool()> lpa_fresh_;
    std::function<void(const LrcDone&)> fetch_done_;
    uint32_t art_done_ = 0;
    int64_t art_from_ = -1;
    std::string pull_flag_, pull_spec_, pull_key_;
    LinkPull pull_;
    PhoneHub* phone_ = nullptr;
    std::unique_ptr<PhoneTagJob> tag_job_;
    uint32_t phone_qrev_ = 0;
    std::vector<std::string> phone_kept_, phone_paths_;
    std::vector<uint64_t> phone_revs_;
    std::string nophonecard_, pa_addr_, pa_key_, phone_flag_;
    std::vector<uint8_t> pa_buf_;
    uint32_t pa_gen_ = 0, pa_total_ = 0, pa_crc_ = 0, pa_flips_ = 0;
    bool pa_open_ = false, pa_wait_ = false;
    uint32_t img_seen_ = 0;
    struct PageWait {
        uint32_t gen = 0;
        LinkCommand c;
        int64_t until = 0;
    };
    std::vector<PageWait> page_waits_;
    bool page_now_ = false;
    std::set<std::string> pa_done_;
    std::function<std::string()> phone_card_;
    std::function<void(const std::string&, std::vector<uint8_t>)> phone_put_;
    std::vector<PhoneItem> pull_list_;
    uint32_t pull_gen_ = 0, pull_list_gen_ = 0, pull_list_id_ = 0;
    int64_t pull_at_ = -1;
    LinkSvc* svc_ = nullptr;
    std::vector<SvcWait> svc_waits_;
    uint32_t app_gen_ = 0;
    bool app_ending_ = false, app_beginning_ = false;
    LinkCommand app_end_, app_begin_;
    int64_t app_end_by_ = 0, app_begin_by_ = 0;
    std::string app_device_;
    struct AppOut {
        std::string device;
        LinkAppState state;
        uint32_t gen = 0;
    };
    std::vector<AppOut> app_out_;
    std::vector<std::pair<uint32_t, std::string>> app_owner_;
    std::vector<SvcDefer> svc_defers_;
    RxDefer rx_defer_;
    std::map<std::string, SvcRelay> relay_;
    std::map<std::string, SvcAsked> asked_;
    uint32_t relay_rev_ = 0, relay_gen_ = 0, state_rev_ = 0;
    int64_t state_due_ = -1;
    bool relay_due_ = false;
    std::string pkce_id_;
    uint32_t pkce_seq_ = 0;
    std::vector<uint32_t> svc_touched_;
    DelWait del_;
    bool del_wait_ = false;
    std::vector<EqExportWait> eq_exports_;
    std::vector<PlayWait> play_waits_;
    PlEditReq pl_;
    bool pl_wait_ = false;
    RenWait ren_;
    bool ren_wait_ = false;
    uint32_t idx_present_ = 0;
    int64_t idx_next_ = -1;
    std::string bind_bytes_;
    LinkScrob* scrob_ = nullptr;
    uint32_t scrob_gen_ = 0;
    LinkCommand scrob_c_;
    int64_t scrob_drop_at_ = 0;
    struct ScrobAsk {
        uint32_t gen = 0;
        LinkCommand c;
        int64_t drop_at = 0;
    };
    struct AddrAsk {
        uint32_t gen = 0, token = 0;
        LinkCommand c;
        int64_t drop_at = 0;
    };
    AddrAsk addr_ask_;
    LinkScrobSign* sign_ = nullptr;
    ScrobAsk lfm_ask_, lb_ask_;
    WebAuth* web_ = nullptr;
    WebAsk web_ask_;
    std::shared_ptr<WebOp> web_login_;
    bool web_arm_ = false, web_usb_made_ = false;
    std::string web_usb_host_, web_usb_label_;
    int64_t web_signed_ = 0;
    std::set<std::string> web_waived_;
    uint32_t web_n_ = 0;
    std::map<std::string, std::deque<int64_t>> web_opens_;
    std::deque<int64_t> web_all_;
    bool web_all_said_ = false;
    struct CardWait {
        uint32_t gen = 0, run = 0, seen = 0;
        uint8_t op = 0;
        bool unlisted = false, area = false;
        LogBy by = LogBy::Unknown;
        LinkCommand c;
        std::shared_ptr<WebCardJob> job;
        std::shared_ptr<WebOpReq> dry;
        std::vector<uint32_t> tracks;
        std::string source, made;
    };
    void card_done(CardWait& w, int64_t now);
    bool card_dry(CardWait& w, int64_t now);
    struct RunSess {
        uint32_t gen = 0;
        std::string label, ip, uploading;
        uint32_t moved = 0, made = 0, trashed = 0, uploaded = 0;
        std::vector<std::string> dirs;
    };
    struct Upload {
        uint32_t id = 0, gen = 0, appends = 0;
        std::string path, name, ended, sha;
        uint64_t size = 0, next = 0, due = 0, key = 0, wrote = 0;
        int64_t last = 0;
        int usb = -1;
        bool open = false, sealing = false, marking = false, held = false, usb_mtp = false, area = false;
        std::shared_ptr<WebPart> part;
        std::optional<LinkCommand> end;
    };
    enum class UpStep : uint8_t { Check, Open, Data, Mark, End, Close, Cancel, Release };
    struct UpJob {
        UpStep step = UpStep::Check;
        bool area = false;
        uint32_t gen = 0, id = 0;
        LinkCommand c;
        std::shared_ptr<WebCardJob> job;
        std::shared_ptr<WebPart> part;
        std::shared_ptr<WebPutReq> q;
        std::vector<std::string> paths, dirs, named;
        std::vector<uint8_t> whys;
        std::shared_ptr<std::vector<WebCancel>> parts;
        uint8_t code = 0;
        std::string text, ended;
    };
    struct UpGone {
        uint32_t id = 0;
        std::string name;
        uint64_t key = 0;
    };
    struct WebRun {
        bool open = false, all = false, paused = false, work[2] = {};
        int64_t last = -1;
        uint32_t jobs = 0, id = 0, audible = 0, play = 0;
        std::vector<RunSess> sess;
        std::vector<std::string> paths;
        std::vector<LogBy> by;
    };
    struct TrashRun {
        std::vector<uint32_t> ids;
        uint64_t key = 0;
        uint32_t done = 0, failed = 0;
        uint8_t why = 0, code = 0;
        std::string text;
    };
    static const TrashRun& trash_worst(const TrashRun& a, const TrashRun& b);
    struct StoreJobs {
        bool prep_due = false, drain_due = false;
        std::shared_ptr<WebCardJob> prep, drain, sum, empty, restore;
        TrashRun empty_run, restore_run;
        std::optional<uint64_t> sum_for;
    };
    WebCards* cards_ = nullptr;
    WebCards* area_ = nullptr;
    StoreJobs store_[2];
    std::vector<CardWait> card_waits_;
    WebRun run_;
    uint32_t run_seq_ = 0, op_writes_ = 0;
    std::set<uint32_t> told_;
    bool page_ = false, data_low_ = false;
    std::shared_ptr<WebCardJob> map_, follow_, area_follow_;
    std::deque<std::shared_ptr<WebCardJob>> area_own_;
    std::vector<M3uMove> moves_, area_moves_;
    LogBy area_by_ = LogBy::Unknown;
    uint64_t moves_key_ = 0, follow_key_ = 0, card_key_ = 0;
    int64_t moves_at_ = 0, area_at_ = 0;
    uint32_t map_gen_ = 0, added_gen_ = 0, web_rev_ = 0;
    struct WebWait {
        uint32_t gen = 0, holds = 0, handoff_ms = 0;
        bool paused = false, handoff = false, at = false;
        LinkCommand c;
        std::shared_ptr<WebOpenJob> job;
        WebPlay play;
    };
    struct WebSwept {
        uint32_t gen = 0;
        std::shared_ptr<WebOpenJob> job;
        std::string rel;
    };
    struct WebFile {
        uint32_t gen = 0, holds = 0, ask = 0, have = 0;
        std::shared_ptr<WebOpenJob> job;
        std::string rel, stream;
        GetDone photo;
        uint64_t size = 0;
        int64_t moved = 0;
        bool sent = false, left = false;
        LinkCommand c;
    };
    std::vector<WebPlay> plays_;
    std::vector<WebWait> web_waits_;
    WebFile file_, photo_;
    struct WebTagGet {
        uint32_t gen = 0;
        LinkCommand c;
        std::unique_ptr<TagLook> look;
    };
    std::vector<WebTagGet> tag_gets_;
    std::vector<TagAsk> tag_songs_;
    uint32_t tag_songs_gen_ = 0;
    struct WebTagFind {
        uint32_t gen = 0, offset = 0;
        uint64_t id = 0;
        std::string key;
        LinkCommand c;
    };
    struct WebTagList {
        uint32_t gen = 0;
        std::string key;
        std::vector<TagSong> songs;
    };
    LinkTagFind* tag_finder_ = nullptr;
    std::vector<WebTagFind> tag_finds_;
    WebTagList tag_list_;
    int64_t tag_told_at_ = 0;
    bool tag_told_on_ = false;
    bool tag_area_ = false;
    std::vector<WebSwept> web_swept_;
    uint32_t play_ids_ = 0, heard_play_ = 0, now_play_ = 0, now_snap_ = 0, now_index_ = 0xFFFFFFFFu;
    std::shared_ptr<WebNow> now_last_;
    int64_t now_last_at_ = 0;
    WebStreams* streams_ = nullptr;
    struct LogsPull {
        uint32_t gen = 0, id = 0, at = 0;
        bool waits = false, web = false;
        LinkCommand c;
        int64_t drop_at = 0;
    };
    LogStream* log_stream_ = nullptr;
    LogsPull logs_;
    uint32_t logs_ids_ = 0, logs_over_gen_ = 0, logs_over_id_ = 0;
    int64_t logs_next_ = 0;
    bool trashed_ = false, copy_wait_ = false, emptying_ = false, restoring_ = false;
    std::function<void(const std::vector<std::string>&, bool, const std::vector<LogBy>&)> web_rescan_;
    std::function<void(const std::string&)> book_rescan_;
    std::function<uint64_t()> book_area_;
    struct BookWait {
        std::string device, path;
        uint32_t size = 0, tried = 0;
    };
    std::deque<BookWait> book_waits_;
    std::function<uint64_t()> booked_;
    std::unique_ptr<Upload> up_;
    std::vector<UpJob> up_jobs_, put_checks_;
    std::map<uint32_t, std::vector<UpGone>> up_gone_;
    std::set<uint32_t> up_waits_, quiet_waits_;
    uint32_t up_seq_ = 0;
};

bool companion_route(const BtEvent& e, LinkServer& companion, App& app, int64_t now);
std::string phone_art_path(const std::string& card_dir, const std::string& address, const std::string& key);
uint64_t link_features(bool art, bool writer);
uint64_t link_web_features();
void link_play_entry_rec(const PlayEntry& e, LinkWriter& w, const std::string& peer = std::string());
LinkTime link_time();
int link_listen(const std::string& path);
uint64_t link_boot_id(const std::string& counter, const std::string& kernel = "/proc/sys/kernel/random/boot_id");

}
