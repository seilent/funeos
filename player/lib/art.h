#pragma once
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <initializer_list>
#include <iterator>
#include <memory>
#include <mutex>
#include <string>
#include <sys/stat.h>
#include <sys/types.h>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "../board/board.h"
#include "../core/fx.h"
#include "../core/monocond.h"
#include "../gfx/canvas.h"
#include "../sig/sig.h"
#include "arena.h"
#include "artid.h"
#include "artstore.h"
#include "bootlogo.h"
#include "cards.h"
#include "memres.h"
#include "hold.h"
#include "logseam.h"
#include "lrc.h"
#include "lrcstore.h"
#include "remote.h"
#include "tags.h"
#include "thumbs.h"

namespace fd {

class ChgLog;
struct ArtIn;
struct LogEntry;
struct TakeMine;
struct TakeOwed;
class Persist;
class Snapshot;
struct PathRec;
struct ShelfList;

constexpr int kArtMaxWidth = 8192;
constexpr uint64_t kCardPutMargin = 1 << 20;
constexpr int kThumbMax = *std::max_element(std::begin(kThumbSizes), std::end(kThumbSizes));
constexpr size_t thumb_pixels(int px)
{
    return board::kMem.ledger ? std::max((size_t)px * px, kOwnMapBytes / sizeof(Pix)) : (size_t)px * px;
}
constexpr size_t thumb_work(int top)
{
    int most = 0;
    for (int s : kThumbSizes)
        if (s < top)
            most = std::max(most, s);
    return (size_t)top * top * 12 + (size_t)top * 2 + (size_t)most * most * 16 + (size_t)most * 4;
}
constexpr size_t kArtArena = board::kMem.art_source + thumb_work(kThumbMax);
constexpr size_t kBtArtArena = board::kMem.bt_art_source + thumb_work(kThumbMax);
constexpr int kSaverLaneMax = std_px(tok::saverTileK3);
constexpr int kSaverSlot = (kSaverLaneMax * 5 + 3) / 4;

enum class ArtStatus { Ok, Capped, Failed, Io, Stopped, Memory, Held };
enum class CoverCode { Ok, NotPicture, TooLarge, TooSmall, Capped, ColorSpace, Memory, Stopped, Bad };
enum class GetCode { Ok, NotFound, Busy };

constexpr int kArtGetQuality = 85;

using Backdrop = ImageT<X888, LiveL>;

struct BdImage {
    uint64_t key = 0;
    uint32_t gen = 0;
    std::shared_ptr<const Backdrop> x888;
    std::shared_ptr<const Image> plain, folded;
};

struct ArtJpeg {
    std::vector<uint8_t> bytes;
    int side = 0;
    uint32_t crc = 0;
    size_t arena_peak = 0;
};

struct Thumbs {
    uint32_t want = ~0u;
    int px[kThumbCount] = {};
    std::vector<uint32_t> mem[kThumbCount];
    long anon_kb = 0;
    size_t arena_peak = 0, need = 0;
    int64_t read_ns = 0, scale_ns = 0;
    int err = 0;
    bool slow = false, halted = false;
    const std::atomic<bool>*stop = nullptr, *turn = nullptr, *halt = nullptr;
    bool read_anon = true;
    std::function<void()> on_size, on_read, on_row;
};

struct BandKeep;

struct PixSink {
    void (*put)(void* ctx, int y, const unsigned char* rgb) = nullptr;
    void* ctx = nullptr;
    bool (*start)(void* ctx, int w, int h) = nullptr;
    void (*source)(void* ctx, int w, int h) = nullptr;
    void (*again)(void* ctx) = nullptr;
    bool* slow = nullptr;
    size_t each = sizeof(Pix);
    BandKeep* keep = nullptr;
    bool parts = true;
};

ArtStatus decode_art(int fd, uint64_t off, uint64_t len, ArtKind kind, Arena& arena, Thumbs& out, std::string* why,
                     uint64_t file_size = 0);
ArtStatus decode_art_mem(const uint8_t* p, size_t n, Arena& arena, Thumbs& out, std::string* why);
ArtStatus decode_rows(int fd, uint64_t off, uint64_t len, ArtKind kind, int w, int h, Arena& arena,
                      const PixSink& sink, const std::atomic<bool>* stop, std::string* why, int adam7 = 0);
ArtStatus decode_rows_mem(const uint8_t* p, size_t n, int w, int h, Arena& arena, const PixSink& sink,
                          const std::atomic<bool>* stop, std::string* why, int adam7 = 0);
template <class L>
ArtStatus decode_backdrop(const uint8_t* p, size_t n, int w, int h, Arena& arena, ImageT<X888, L>& out,
                          std::string* why);
GetCode encode_art(int fd, uint64_t off, uint64_t len, ArtKind kind, int px, Arena& arena, ArtJpeg& out,
                   const std::atomic<bool>* stop, std::string* why, bool* over = nullptr);
GetCode encode_art_mem(const uint8_t* p, size_t n, int px, Arena& arena, ArtJpeg& out, const std::atomic<bool>* stop,
                       std::string* why);
CoverCode encode_cover(int fd, int w, int h, int quality, Arena& arena, std::vector<uint8_t>& out,
                       const std::atomic<bool>* stop, std::string* why);

std::string thumb_path(const std::string& root, int px, uint64_t id);
std::vector<uint8_t> thumb_encode(const ArtSource& s, int px, const std::vector<uint32_t>& mem);
template <class F, class L> void thumb_image(const void* rot, int px, ImageT<F, L>& out);
template <class F, class L>
bool thumb_decode(const std::vector<uint8_t>& b, const ArtSource& s, int px, ImageT<F, L>& out);
bool thumb_read(const std::string& root, int px, const ArtSource& s, Image& out, bool* old = nullptr);
uint64_t art_id(const std::string& path, uint32_t off);
uint64_t store_art_id(const std::string& path, int64_t mtime, int64_t size);

enum class ArtPath : uint8_t { Decoded, Card, Page };

struct ArtResult {
    uint64_t id = 0, key = 0;
    int px = 0;
    uint32_t gen = 0;
    bool ok = false, ahead = false, stopped = false, bad = false, preload = false, kept = false;
    ArtStatus status = ArtStatus::Ok;
    ArtPath path = ArtPath::Decoded;
    Image img;
};

struct AheadJob {
    ArtSource src;
    int px = 0;
    ArtSource alt;
    bool dark = false;
};

struct FileRead {
    std::string path;
    int status = 0;
    std::vector<uint8_t> bytes;
    std::vector<LrcLine> lines;
    std::vector<std::string> plain;
    LrcSource source = LrcSource::None;
    std::string isrc;
    FetchSrc from = FetchSrc::None;
    bool want = false;
    uint64_t track = 0;
    bool span = false, sink = false;
    uint8_t left = 0;
    LrcCredit credit;
};

struct PushJob {
    enum Kind : uint8_t { Begin, Data, End, List, Del, Tag, Import, Block, SvcClear, Ban, UnitImport };
    Kind kind = Begin;
    uint32_t id = 0, push = 0, offset = 0, crc = 0;
    ImgHead head;
    std::vector<uint8_t> bytes;
    std::string name, ref, card;
    int64_t at = 0;
    bool hide = false;
    std::vector<std::string> deny;
    bool over = false, area = false;
    LogBy by = LogBy::Phone;
    uint64_t install = 0;
};

constexpr int kUnitFloorW = 360, kUnitFloorH = 480;

bool unit_fits(int w, int h, int bw, int bh);

struct ImportDone {
    std::string id, ref;
    PushCode code = PushCode::Ok;
    bool unit = false;
};

struct BanDone {
    std::string name;
    PushCode code = PushCode::Ok;
    int err = 0;
};

struct PushDone {
    PushJob::Kind kind = PushJob::Begin;
    uint32_t id = 0, push = 0, offset = 0, crc = 0;
    PushCode code = PushCode::Ok;
    std::vector<ArtistEntry> entries;
    uint64_t bytes = 0, cap = 0, src_bytes = 0;
    int64_t free = -1;
};

enum class FetchVerdict : uint8_t { More, Text, Empty, Instrumental, Rejected, Failed };

class FetchReader {
public:
    virtual ~FetchReader() {}
    virtual FetchVerdict read(int status, const std::string& body, std::string& text, bool& ro) = 0;
};

struct LrcFlag;

class FetchNamer {
public:
    virtual ~FetchNamer() {}
    virtual void name(const Snapshot& s, uint32_t t, const LrcFlag& f) = 0;
};

struct LrcJob {
    enum Kind : uint8_t { Put, Del, Probe, Get, PutIfAbsent, Skip, Read, Mark, CoverPut, Take };
    Kind kind = Put;
    uint32_t id = 0, album = ~0u;
    std::shared_ptr<const Snapshot> snap;
    std::vector<uint32_t> tracks;
    std::vector<int32_t> offsets;
    std::string text, data, card, rel;
    uint32_t raw = 0, crc = 0;
    bool doc = false, check = false, fetch = false, ro = false, again = false, searched = false,
         sure = false, guess = false;
    FetchSrc src = FetchSrc::None;
    FetchKind item = FetchKind::Lyrics;
    uint64_t req = 0, key = 0;
    int64_t at = 0, wall = 0;
    std::vector<FetchRec> asks, gives;
    std::shared_ptr<FetchReader> reader;
    std::shared_ptr<FetchNamer> namer;
    std::string seen;
    size_t looks = 0;
    bool walk_whole = false, walk_end = false, walk_lit = false, forget = false;
    int status = 0;
    std::vector<uint64_t> ids;
    LogBy by = LogBy::Phone;
    uint64_t install = 0;
    std::string source, credit;
    std::shared_ptr<ArtIn> in;
};

struct LrcFlag {
    uint64_t id = 0;
    LrcHave have = LrcHave::None;
    int level = -1;
    std::string isrc;
    FetchSrc from = FetchSrc::None;
    bool want = false, again = false;
    uint32_t crc = 0, crc_full = 0;
};

struct LrcDone {
    LrcJob::Kind kind = LrcJob::Put;
    uint32_t id = 0;
    LrcCode code = LrcCode::Ok;
    std::vector<LrcFlag> flags;
    std::vector<uint64_t> asked;
    std::vector<int32_t> offsets;
    std::vector<LrcLine> lines;
    std::vector<std::string> plain;
    LrcCredit credit;
    bool same = false, fetch = false;
    LogBy by = LogBy::Unit;
    std::vector<FetchRec> recs;
    std::vector<uint32_t> of;
    uint32_t taken = 0;
    std::vector<uint32_t> hist;
    std::vector<int8_t> holds;
    size_t went = 0;
    FetchVerdict read = FetchVerdict::More;
    std::vector<std::pair<uint64_t, bool>> gone;
};

enum class FetchRoom : uint8_t { Unknown, Full, Room };

struct CoverNote {
    uint64_t key = 0;
    uint32_t size = 0, mtime = 0;
    bool area = false;
};

struct CardPut {
    std::string path;
    std::vector<uint8_t> bytes;
    std::function<bool(const std::string&, const std::vector<uint8_t>&)> put;
};

enum class GetOwner : uint8_t { Link, Bt };

struct GetJob {
    GetOwner owner = GetOwner::Link;
    uint32_t id = 0;
    std::shared_ptr<const Snapshot> snap;
    uint32_t track = ~0u;
    int px = 0;
    int64_t at = 0;
    std::string file;
    int64_t size = 0, mtime = 0;
    uint64_t photo = 0;
};

constexpr int64_t kGetFileMax = 1 << 20;
constexpr int64_t kBtArtWaitMs = 10000;

struct GetDone {
    GetOwner owner = GetOwner::Link;
    uint32_t id = 0;
    GetCode code = GetCode::Ok;
    uint64_t track = 0, cid = 0;
    int px = 0;
    bool soon = false;
    ArtJpeg jpg;
    ArtistEntry photo;
    std::string file;
    int w = 0, h = 0;
};

enum class UpdCode : uint8_t { Ok, BadValue, Other, NoSpace, ReadOnly, WriteError, Busy, Md5, Offset, Signature, Older, Exists };

#ifdef FD_IMAGE_NOTICE
struct FwNotice {
    sig::FwStatement st;
    std::string statement, notes;
    std::vector<std::string> player;
};
#endif

enum class UpdFrom : uint8_t { Phone, Net };

constexpr bool upd_in(UpdFrom from)
{
    return board::staged_image(board::kUpdateKind) ||
           (board::net_inside(board::kUpdateKind) && from == UpdFrom::Net);
}

struct UpdJob {
    enum Kind : uint8_t {
        Begin, Data, End, Hold, Drop, Leave,
#ifdef FD_IMAGE_NOTICE
        Notice,
#endif
    };
    Kind kind = Begin;
    UpdFrom from = UpdFrom::Phone;
    uint32_t id = 0, size = 0, offset = 0, min_seq = 0, refused_seq = 0;
    std::string md5, sha, sig, build, refused, name;
    std::vector<uint8_t> bytes;
    bool pkg = false, book = false, area = false, minor = false, go = false, copy_ok = false;
    uint64_t reserve = 0;
    std::shared_ptr<void> held;
#ifdef FD_IMAGE_NOTICE
    FwNotice notice;
#endif
};

struct UpdDone {
    UpdJob::Kind kind = UpdJob::Begin;
    UpdFrom from = UpdFrom::Phone;
    uint32_t id = 0, offset = 0, seq = 0;
    UpdCode code = UpdCode::Ok;
    bool pkg = false, book = false, area = false, go = false, copy = false, taken = false;
    uint64_t need = 0;
    std::string word, pin_version, name, sha, version, statement;
#ifdef FD_IMAGE_NOTICE
    FwNotice notice;
#endif
};

constexpr int64_t kUpdStaleS = 7 * 86400, kBookStaleS = 86400;
constexpr const char* kBookDir = "Books";
constexpr uint32_t kUpdCkStep = 1u << 20, kUpdCopyChunk = 256u << 10;
constexpr int64_t kUpdCopyStallNs = 10000000000, kUpdOwnNs = 75000000000;

struct BootJob {
    enum Kind : uint8_t { List, Convert, Keep, Drop, Clear, State };
    Kind kind = List;
    std::string path;
    int w = 0, h = 0;
    bool card() const { return kind == List || kind == Convert; }
};

struct BootDone {
    BootJob::Kind kind = BootJob::List;
    bool busy = false, room = false, ok = false;
    CoverCode code = CoverCode::Ok;
    std::string why, path;
    std::vector<std::string> names;
    Image img;
    BootLogoState st;
};

constexpr size_t kBootListMax = 200;

struct SideSlots {
    int x[4] = {}, y[4] = {}, d = 0, stroke = 0;
    bool side = false;
    Rect text;

    bool same(const SideSlots& o) const
    {
        return std::equal(x, x + 4, o.x) && std::equal(y, y + 4, o.y) && d == o.d && stroke == o.stroke &&
               side == o.side && same_rect(text, o.text);
    }
};

struct SideShade {
    SideShade(const SideSlots& s, int w, int h, uint32_t gen);

    uint32_t gen = 0;
    int x0 = 0;
    std::vector<Rect> box;
    std::vector<uint16_t> kx, ky, ty;
    Rect text;
};

class SideMeter;

struct BackdropDone {
    uint64_t key = 0;
    uint32_t crc = 0, side = 0;
    bool ok = false, ahead = false;
    Backdrop img;
    std::shared_ptr<Image> plain, folded;
};

struct CoverAsk {
    uint64_t id = 0;
    int w = 0, h = 0, px = 0;
    Image tile;
    ArtSource src, alt;
    long need = 0;
    bool fold = false;
};

struct CoverDone {
    uint64_t id = 0;
    uint32_t side = 0;
    bool ok = false, held = false, none = false;
    Backdrop img;
    std::shared_ptr<Image> plain, folded;
};

struct FoldAsk {
    uint64_t id = 0, key = 0;
    uint32_t crc = 0;
    std::shared_ptr<const Backdrop> src;
    Image tile;
    long need = 0;
};

struct FoldDone {
    uint64_t id = 0;
    uint32_t side = 0;
    bool ok = false, held = false;
    std::shared_ptr<Image> frame;
};

struct GroundAsk {
    uint64_t id = 0;
    std::shared_ptr<const Backdrop> src;
    const int* shade = nullptr;
    uint32_t bg = 0;
    long need = 0;
    uint64_t key = 0;
    uint32_t crc = 0;
};

struct GroundDone {
    uint64_t id = 0;
    uint32_t side = 0;
    bool ok = false, held = false;
    std::shared_ptr<const Image> frame;
};

struct LayAsk {
    uint64_t key = 0;
    uint32_t crc = 0;
    std::shared_ptr<Image> dst;
    const int* shade = nullptr;
    uint32_t bg = 0;
    long need = 0;
    int tw = 0, th = 0;
};

struct LayDone {
    uint64_t key = 0;
    uint32_t crc = 0, side = 0;
    bool ok = false, held = false, none = false, cancelled = false;
    long need = 0;
    std::shared_ptr<Image> dst;
};

constexpr int kMvGrid = tok::mvGrid >> kFxBits;

enum class DecodeFor : uint8_t { Saver, Mv, Cover, Book, Stand, StandSmall };
constexpr int kDecodeKinds = (int)DecodeFor::StandSmall + 1;

struct DecodeAsk {
    DecodeFor kind = DecodeFor::Saver;
    uint64_t id = 0;
    ArtSource src, alt;
    std::vector<uint8_t> bytes;
    std::shared_ptr<const Snapshot> snap;
    uint32_t track = ~0u;
    int w = 0, h = 0, vw = 0, vh = 0;
    long need = 0;
    int64_t at = 0;
    bool urgent = false, unindexed = false, failed = false;
};

struct MvMap {
    std::vector<uint32_t> edge, aim;
    void clear()
    {
        edge.clear();
        aim.clear();
    }
};

struct DecodeDone {
    DecodeFor kind = DecodeFor::Saver;
    uint64_t id = 0;
    bool ok = false, held = false, room = false, none = false, io = false, gone = false;
    ArtStatus status = ArtStatus::Ok;
    int64_t mtime = 0, size = 0;
    std::string why;
    std::shared_ptr<const Image> img;
    MvMap map;
    size_t arena_peak = 0;
    long need = 0;
};

struct ArtFlush {
    int64_t dev_ms = 0, sync_ms = 0;
    bool ran = false;
    std::string why;
};

struct ArtFlushLeft {
    std::atomic<bool> failed{false}, said{false};
};

using ArtFlushFn = std::function<bool(ArtFlush& out)>;
using StoreEachFn = std::function<void(const std::string& path, uint64_t size)>;
using StoreListFn = std::function<bool(const std::string& store, const StoreEachFn& each,
                                       const std::function<bool()>& stop, TreePass& out)>;

long cover_need_kb(int w, int h);
long ground_need_kb(int w, int h, bool frame);
long mv_need_kb(int w, int h);
long backdrop_need_kb(int w, int h);
long fold_need_kb(int w, int h);
long lay_need_kb();
long lay_cover_kb();
int cover_radius();

class ArtService {
public:
    ~ArtService();
    bool start(const std::string& cache_root, const std::string& data_dir, Persist* persist);
    bool start_sync(const std::string& cache_root, const std::string& data_dir);
    void stop();
    bool cpu_clock(clockid_t& id);
    void request(const ArtSource& s, int px, const ArtSource* alt = nullptr, bool first = false);
    void request(const std::pair<const ArtSource*, int>* asks, size_t n);
    void reserve_jobs(size_t n);
    bool cancel(uint64_t id, int px);
    void promote(uint64_t id, int px);
    void drop(uint64_t id, int px);
    void ahead(const std::vector<AheadJob>& set);
    void ahead_suspend(bool on);
    void dark_end();
    void hold_decodes(bool on);
    void memory_freed();
    void hold_sync(bool on);
    bool decodes_held() const { return decode_hold_.load(); }
    bool visible_idle() const { return visible_idle_.load(); }
    bool ahead_running() const { return ahead_run_.load(); }
    bool ahead_stopping() const { return ahead_run_.load() && !run_promoted_.load(); }
    bool idle()
    {
        if (waiting_)
            return true;
        idle_ask_ = true;
        return waiting_.load();
    }
    void clear_requests();
    bool preload(const ArtSource& s, int px, uint64_t key, uint32_t gen, uint32_t pos);
    uint32_t set_preload(bool on, int gap_ms, bool fill);
    size_t preloads()
    {
        std::lock_guard<std::mutex> l(mu_);
        return preloads_.size() + (fly_pre_ ? 1 : 0);
    }
    bool preload_missed()
    {
        std::lock_guard<std::mutex> l(mu_);
        return !pre_missed_.empty();
    }
    void hold(bool on, HoldKind kind = HoldKind::Release, bool left = true, bool same = false);
    void reindex();
    void unsettle();
    bool held() const { return holding_.load() && ack_.load() == gen_.load(); }
    pid_t tid() const { return tid_.load(); }
    void set_options(const ArtOptions& o) { opts_ = o; }
    void set_append(AppendKind a) { append_ = a; }
    void set_build(uint64_t b) { build_ = b; }
    void set_writable(bool on);
    void set_screen(bool on);
    void set_lit(bool on) { lit_ = on; }
    void set_ui_fifo(const std::atomic<bool>* f) { ui_fifo_.store(f, std::memory_order_release); }
    void enter_nice(bool on);
    int event_fd() const { return efd_; }
    bool take(ArtResult& r);
    bool same_as(const ArtSource& track, const ArtSource& album);
    void fetch(const std::string& path);
    void fetch_lyrics(const std::string& path, std::shared_ptr<const Snapshot> snap = nullptr, uint32_t track = ~0u);
    void fetch_lyrics(const TrackView& v);
    void lyrics(LrcJob j);
    bool take_lyrics(LrcDone& out);
    uint32_t lyric_jobs() const { return lyric_jobs_.load(); }
    bool lyrics_idle() const { return lyric_done_.load() == lyric_jobs_.load(); }
    LyricsFound lyrics_for(const Snapshot& s, uint32_t t, const std::string& beside, bool walk = false);
    LyricsFound lyrics_for(const TrackView& v, bool* sink = nullptr);
    void set_plays(std::vector<uint64_t> history, uint64_t playing, std::shared_ptr<const Snapshot> snap,
                   uint64_t lyric = 0);
    FetchRoom fetch_room(bool area = false);
    bool fetch_stopped(bool area = false);
    uint64_t lrc_cap(bool area = false);
    bool lrc_filled(bool area = false) const { return fetch_st_[area].lrc.load(); }
    bool marks_full(bool area = false) const { return fetch_st_[area].marks.load(); }
    bool lrc_ready(bool area = false) const { return fetch_st_[area].ready.load(); }
    uint64_t cover_cap(bool area = false);
    bool cover_filled(bool area = false) const { return fetch_st_[area].cover.load(); }
    bool take_covers(std::vector<CoverNote>& out, bool& reset);
    bool holding()
    {
        std::lock_guard<std::mutex> l(mu_);
        return held_;
    }
    void update(UpdJob j);
    void set_update_reserve(uint64_t bytes)
    {
        std::lock_guard<std::mutex> l(mu_);
        upd_reserve_ = bytes;
    }
    void set_update_free(int64_t bytes)
    {
        std::lock_guard<std::mutex> l(mu_);
        upd_free_ = bytes;
    }
    bool take_update(UpdDone& out, UpdFrom from);
    uint32_t update_read() const { return upd_read_.load(); }
    uint32_t set_update_hold(bool on);
    bool pkg_flight(std::string& version, uint32_t& seq);
    bool update_hold_acked(uint32_t mark) const { return upd_ack_.load() >= mark || !th_.joinable(); }
    bool update_held() const { return upd_hold_.load(); }
    bool copying() const;
    void set_minor(bool on) { minor_ = on; }
    void set_update_floor(uint32_t seq) { upd_floor_ = seq; }
    uint32_t update_floor() const { return upd_floor_.load(); }
    uint32_t update_verifies() const { return upd_verifies_.load(); }
    void art_get(GetJob j);
    bool art_drop(uint32_t id, GetOwner owner = GetOwner::Link);
    bool take_get(GetOwner owner, GetDone& out);
    bool take_started(uint32_t& id);
    void card_put(CardPut j);
    uint32_t card_puts() const { return card_puts_.load(); }
    void boot_logo(BootJob j);
    bool take_boot(BootDone& out);
    void boot_stop() { boot_stop_ = true; }
    uint32_t encoded() const { return encoded_.load(); }
    bool running() const { return th_.joinable(); }
    bool take_file(FileRead& out);
    void set_artists(int w, int h, uint32_t chunk, uint32_t max_bytes);
    void push(PushJob j);
    void prune(ArtistKeys k);
    void area_lib(std::shared_ptr<const Snapshot> s);
    void set_shelf(std::shared_ptr<const ShelfList> s);
    bool keep(ArtSource s, const uint32_t* px);
    bool keeps(bool area);
    bool book_room(uint64_t id, long need) { return cover_room("book picture", id, need, nullptr, true); }
    bool take_push(PushDone& out);
    void import(const std::string& id, const std::string& ref, const std::string& name, std::vector<uint8_t>&& bytes);
    bool take_import(ImportDone& out);
    void import_unit(const std::string& source, const std::string& ref, const std::string& name,
                     const std::string& mbid, const std::string& credit, const std::string& card,
                     std::vector<uint8_t>&& bytes, std::vector<std::string> deny = {}, bool over = false);
    bool pushing() const { return pushing_.load(); }
    bool block_svc(const std::string& name);
    bool block_phone(const std::string& name, uint32_t crc);
    bool take_ban(BanDone& out);
    void clear_svc(const std::string& id);
    bool blocked(uint64_t key)
    {
        std::lock_guard<std::mutex> l(mu_);
        return !blocks_read_ || std::binary_search(blocked_.begin(), blocked_.end(), key);
    }
    uint32_t blocks_gen()
    {
        std::lock_guard<std::mutex> l(mu_);
        return blocks_gen_;
    }
    void recheck_blocks();
    uint32_t imports() const { return imports_.load(); }
    void set_bt_playing(bool on) { bt_play_ = on; }
    void set_art_free(int64_t bytes)
    {
        std::lock_guard<std::mutex> l(mu_);
        art_free_ = bytes;
    }
    void set_zone(bool known, int32_t zone_s)
    {
        std::lock_guard<std::mutex> l(mu_);
        zone_known_ = known;
        zone_ = zone_s;
    }
    uint32_t renders_done() const { return renders_done_.load(); }
    size_t push_backlog() const { return backlog_.load(); }
    uint32_t link_jobs_done() const { return link_done_.load(); }
    uint32_t art_rev() const { return art_rev_.load(); }
    void backdrop(uint64_t key, uint32_t crc, uint64_t keep = 0, bool ahead = false, long fold_kb = -1);
    bool take_backdrop(BackdropDone& out);
    void photo_make(uint64_t key);
    void cover(CoverAsk a);
    bool take_cover(CoverDone& out);
    uint32_t covers_built() const { return covers_built_.load(); }
    void decode(DecodeAsk a);
    void rush(DecodeFor kind, uint64_t id);
    bool take_decode(DecodeDone& out);
    void set_shade(const int* plain, const int* folded, uint32_t bg)
    {
        std::lock_guard<std::mutex> l(mu_);
        shade_ = plain;
        fold_shade_ = folded;
        shade_bg_ = bg;
    }
    void set_side(std::shared_ptr<const SideShade> s)
    {
        std::lock_guard<std::mutex> l(mu_);
        side_ = std::move(s);
    }
    void fold(FoldAsk a);
    bool take_fold(FoldDone& out);
    uint32_t folds_built() const { return folds_built_.load(); }
    void ground(GroundAsk a);
    bool take_ground(GroundDone& out);
    uint32_t grounds_built() const { return grounds_built_.load(); }
    void lay(LayAsk a);
    bool take_lay(LayDone& out);
    bool lay_busy(const Image* dst);
    size_t lay_peak() const { return lay_peak_.load(); }
    size_t lay_render_peak() const { return lay_render_peak_.load(); }
    size_t lay_render_bytes() const { return lay_render_bytes_.load(); }
    size_t fly_bytes() const { return fly_bytes_.load(); }
    void done_parts(std::vector<std::pair<const void*, size_t>>& out);
    uint32_t lays_done() const { return lays_.load(); }
    long lay_render_kb() const;
    void set_cover_mem(std::function<bool(long&, long&)> f, long gate_kb = board::kMem.gate_total_kb)
    {
        std::lock_guard<std::mutex> l(mu_);
        cover_mem_ = std::move(f);
        cover_gate_kb_ = gate_kb;
    }
    bool take_keys(std::vector<std::pair<uint64_t, uint32_t>> (&out)[2]);
    bool take_photos(std::vector<ArtPhoto> (&out)[2]);
    void set_away(bool on);
    bool take_sides(std::unordered_map<uint64_t, int>& out);
    ArtistEntry backdrop_entry()
    {
        std::lock_guard<std::mutex> l(mu_);
        return bd_entry_;
    }
    uint32_t decoded() const { return decoded_.load(); }
#ifndef FD_ALSA
    size_t queued_jobs()
    {
        std::lock_guard<std::mutex> l(mu_);
        return jobs_.size() + (first_on_ ? 1 : 0);
    }
    void shot_post(ArtResult r) { post(std::move(r)); }
#endif
    uint32_t backdrops_decoded() const { return bd_decoded_.load(); }
    size_t done_bytes(const void* skip = nullptr);
    std::string sizes();
    void set_card(const std::string& root);
    void set_card(const std::string& root, const std::string& dir);
    std::string card_dir();
    const std::string& area_dir() const { return area_dir_; }
    void card_stat();
    void set_card_id(const std::string& id, const std::string& sum = "");
    void set_log(ChgLog* l) { log_ = l; }
    void lrc_moved(uint64_t card, const std::vector<std::pair<std::string, std::string>>& moves);
    void tag_moved(uint64_t card, std::shared_ptr<const Snapshot> snap, TagMoves moves);
    void wake_finds();
    void set_tree_pass(TreePassFn fn, const std::string& writer_mark, const std::string& dev_dir)
    {
        pass_ = std::move(fn);
        writer_ = writer_mark;
        dev_ = dev_dir;
    }
    void set_store_list(StoreListFn fn) { list_ = std::move(fn); }
    void set_card_flush(ArtFlushFn fn) { flush_ = std::move(fn); }
    bool card(uint32_t& free_mib, uint32_t& total_mib);
    long peak_anon_kb() const { return peak_anon_.load(); }
    void mem_regions(std::vector<MemRegion>& out);

private:
    struct LrcMove {
        uint64_t card = 0;
        std::string from, to;
    };
    static constexpr uint32_t kNoPos = ~0u;
    struct Job {
        ArtSource src;
        int px;
        ArtSource alt;
        bool pane = false;
        uint64_t key = 0;
        uint32_t gen = 0, pos = kNoPos;
        bool pre = false, list = false, waited = false, dark = false;
    };
    struct Parked {
        Job job;
        bool fill = false, first = false;
        size_t need = 0;
    };
    struct Read {
        std::string path;
        bool lrc;
        std::shared_ptr<const Snapshot> snap;
        uint32_t track = ~0u;
        std::shared_ptr<const TrackView> view;
        int64_t at = 0;
    };
    struct Bad {
        uint64_t id;
        int64_t mtime, size;
    };
    struct Timing {
        uint32_t n = 0;
        int64_t from = 0, sum[8] = {}, max[8] = {};
    };
    struct ThumbWrite {
        ArtSource src;
        Job job;
        Thumbs th;
        uint32_t gen = 0;
        std::string root;
    };
    struct StoreCut {
        FetchKind kind = FetchKind::Lyrics;
        size_t at = 0;
        int64_t t = 0, h = 0;
        uint32_t playing = ~0u;
        bool ok = false;
        std::vector<std::pair<uint32_t, uint32_t>> hist;
    };
    struct Stores {
        StoreIndex lrc, cover;
        StoreCut lrc_cut, cover_cut{FetchKind::Cover};
        bool due = true;
    };
    struct FetchState {
        std::atomic<bool> ro{false}, lrc{false}, marks{false}, ready{false}, cover{false};
    };
    void run();
    bool queue(const ArtSource& s, int px, const ArtSource* alt, bool first, bool pane);
    void sync_park(const Job& j);
    void work(const Job& j, bool fill = false, bool first = false, bool ahead = false);
    bool serve_write(const ArtSource& src, const Job& j, bool fill, bool first, bool ahead);
    void run_write(ThumbWrite& w);
    int write_thumbs(const ArtSource& src, const Thumbs& th, bool skip, const std::atomic<bool>* stop = nullptr);
    static constexpr size_t kRewriteQueue = 4;
    bool rewrites(const ArtSource& src);
    void rewrite_thumb(const ArtSource& src, const Image& img);
    void put_thumb(const std::string& root, int px, uint64_t id, std::vector<uint8_t> enc, bool area,
                   bool kept = false);
    bool promote_locked(uint64_t id, int px);
    void visible_locked();
    bool visible_queued_locked() const;
    void settled_wake(bool edge = false);
    bool queued_locked(uint64_t id, int px) const;
    bool in_ahead_set(const Job& j) const;
    bool stopped(const Job& j);
    bool photo_turn(const Job& j);
    bool turned() const { return photo_first_ && first_.src.id == turned_; }
    void stop_ahead_locked();
    void drop_ahead_locked();
    bool stale(int fd, const ArtSource& s) const;
    bool derive_row(const ArtSource& s, const Job& j, bool show, bool ahead, ArtPath path);
    bool try_hit(const ArtSource& s, const Job& j, int64_t t0, bool show = true, bool ahead = false,
                 ArtPath path = ArtPath::Card);
    ArtStatus bad_status(const ArtSource& s) const;
    void mark_bad(const ArtSource& s);
    std::vector<uint8_t> bad_bytes() const;
    void write_list(const char* name, std::vector<uint8_t> b);
    enum class CapFor { List, Mv, Get };
    uint64_t cap_key(CapFor use, int starts) const;
    bool capped(const ArtSource& s, CapFor use) const;
    void mark_capped(const ArtSource& s, CapFor use = CapFor::List, bool slow = false);
    void mark_same(const ArtSource& track, const ArtSource& album);
    void flush_same();
    bool arena_ready();
    bool fills_due() const { return writable_ && !fills_.empty() && (!board::kArtAskedFirst || screen_); }
    void recover();
    bool settle();
    void post(ArtResult r);
    void wake();
    void push_job(PushJob& j);
    LogItem photo_item(const ArtistEntry& e, bool src);
    const ArtistEntry* art_entry(uint64_t key) const;
    void log_photo(uint64_t key, const LogProv& prov);
    void log_away(const std::vector<uint64_t>& keys);
    void log_bans(const std::string& name, const std::vector<ArtBan>& added, const std::vector<ArtBan>& dropped);
    void photo_finds();
    void lrc_finds();
    bool lrc_finds(bool area);
    bool cover_finds(bool area);
    uint64_t store_log_key(const StoreIndex& ix, FetchKind kind, uint64_t key, uint64_t card, bool area) const;
    void log_cover(uint64_t card, const std::string& name, uint64_t size, int64_t mtime, uint32_t crc, const char* source);
    bool songs_in(bool area) const;
    bool finds_late() const;
    uint64_t log_card(bool area) const;
    void lrc_put(const std::string& rel, const std::string& text, const LogProv& prov);
    PushCode import_job(PushJob& j);
    void prune_job(ArtistKeys k);
    void push_busy(const PushJob& j);
    void publish_blocks();
    void publish_read();
    void art_moved();
    void decode_backdrop_job(uint64_t key, uint32_t crc, bool ahead = false);
    void art_nice(int n);
    void enter_wait(std::unique_lock<std::mutex>& l);
    bool ui_fifo() const
    {
        const std::atomic<bool>* f = ui_fifo_.load(std::memory_order_acquire);
        return f && f->load(std::memory_order_relaxed);
    }
    enum class Draw { Ok, None, Cut };
    enum class CutWhy { None, Hold, Want, Arena, Key };
    struct RenderCtx {
        ArtService* svc;
        uint64_t key, want;
        uint32_t crc;
        uint16_t fx, fy;
        bool first, ahead;
        int n;
        CutWhy why;
    };
    static bool render_cut(void* p);
    Draw draw_backdrop(uint64_t key, bool first, Backdrop* img, Image* rows = nullptr);
    bool source_failed(const char* kind, uint64_t key, const ArtistEntry& dr, const std::string& path, const char* what,
                       const std::string& why, bool data);
    ArtStatus decode_bd(const std::vector<uint8_t>& b, Backdrop* img, Image* rows, std::string* why);
    void bd_start(Backdrop* img, Image* rows);
    void bd_row(Backdrop* img, Image* rows, int y, const uint32_t* px);
    void bd_late_write();
    void photo_side(const ArtSource& s);
    ArtStatus photo_jpeg(const ArtSource& s, int side, std::vector<uint8_t>& jpg, std::string* why, size_t& need,
                         std::atomic<bool>* stop = nullptr);
    ArtStatus decode_photo(const ArtSource& s, Thumbs& out, std::string* why);
    bool cover_room(const char* what, uint64_t id, long need, long* seen = nullptr, bool dev = false);
    size_t gate_left(bool first, long* over = nullptr);
    void park(Job j, bool fill, bool first, size_t need);
    bool parked_may(const Parked& p) const;
    bool parked_any() const;
    bool parked_due() const;
    Parked parked_take();
    void work_mark(const Job& j);
    std::shared_ptr<const SideShade> side_now();
    bool tile_cover(const Image& t, int w, int h, Backdrop* x888, Image* plain, Image* folded, size_t& peak,
                    uint32_t& side);
    void cover_job(CoverAsk& a);
    void decode_job(DecodeAsk& a);
    void saver_rows(DecodeAsk& a, DecodeDone& d);
    int stored_rows(const ArtSource& src, const ArtSource& alt, int w, bool other, const std::atomic<bool>* stop,
                    Image& from);
    void stand_rows(DecodeAsk& a, DecodeDone& d);
    struct MvLift {
        ArtService* svc = nullptr;
        size_t k = 0;
        bool urgent = false, raised = false, calm = false;
    };
    static void mv_lift(void* p);
    static void mv_calm(void* p);
    void mv_rows(DecodeAsk& a, DecodeDone& d);
    void book_rows(DecodeAsk& a, DecodeDone& d);
    int decode_pick(bool urgent, bool area = false) const;
    DecodeAsk decode_take(int k);
    struct AreaThumb {
        uint64_t id;
        int64_t used;
        uint32_t size;
        int px;
    };
    struct AreaSweep {
        bool on = false, named = false, ranked = false;
        uint32_t track = 0;
        int bucket = 0;
        std::vector<int> px;
        std::vector<uint64_t> live, books;
        std::vector<AreaThumb> files, drop;
        std::shared_ptr<const Snapshot> lib;
        int64_t from = 0;
    };
    bool in_area(const ArtSource& s) const;
    bool area_src(const ArtSource& s) const;
    const std::string& thumb_root(const ArtSource& s) const;
    bool area_room(uint64_t* cap = nullptr);
    bool rewrite_room();
    bool area_sweep_due() const;
    void area_sweep_step();
    enum class AreaTask {
        None,
        Read,
        Lyrics,
        Decode,
        First,
        Job,
        Parked,
        Cover,
        Ground,
        Fold,
        Backdrop,
        Get,
        Push,
        Tags,
        Stat,
        Index,
        Ahead,
        Sweep,
        Flush,
        Wide
    };
    AreaTask area_pick() const;
    bool area_step(std::unique_lock<std::mutex>& l);
    void area_index();
    bool photos_due() const;
    void area_photos();
    void area_load();
    void area_keys(std::vector<std::pair<uint64_t, uint32_t>>& keys, std::vector<ArtPhoto>& photos);
    bool area_leave(uint64_t key, bool block);
    void area_drop();
    void photo_prune();
    void area_mark();
    void area_flush();
    void area_close();
    FetchTabs& tabs() { return tabs_[apart_]; }
    ArtistStore& art() { return apart_ ? *area_art_ : store_; }
    const ArtistStore& art() const { return apart_ ? *area_art_ : store_; }
    ArtistStore& art_of(uint64_t key)
    {
        return !apart_ && area_art_ && !store_.drawn(key).key ? *area_art_ : art();
    }
    void stores_start(int i);
    bool lrc_list();
    bool shown_asked_locked() const;
    void read_job(Read& rd);
    bool decode_any() const
    {
        return std::any_of(std::begin(decodes_), std::end(decodes_), [](const DecodeSlot& d) { return d.pending; });
    }
    void fold_job(FoldAsk& a);
    bool tile_ground(GroundAsk& a, std::shared_ptr<const Image>& out, size_t& peak);
    void ground_job(GroundAsk& a);
    enum class RowCode { Ok, None, Failed, Held, Cut };
    RowCode photo_rows(const char* kind, uint64_t key, uint32_t crc,
                       const std::function<bool(int, const uint32_t*)>& row, bool render, size_t& heap);
    static bool lay_render_cut(void* p);
    void lay_job(LayAsk& a);
    void lay_post(LayDone d);
    std::vector<ArtSource> track_sources(const Snapshot* s, uint32_t track, uint64_t* id);
    PushCode walk_gate();
    void queue_render(uint64_t key);
    PushCode full_gate();
    int64_t art_free();
    int64_t made_now();
    void stat_card();
    void stat_area();
    void lrc_job(LrcJob& j);
    void lrc_cut_log(uint64_t id);
    LrcCode unit_put(const LrcJob& j, const Snapshot& s, uint32_t t, const PathRec& pr);
    void phone_put(uint64_t key, uint64_t was, uint64_t now, uint32_t t, const Snapshot* s, bool area);
    void phone_del(uint64_t key, uint64_t was, bool area);
    void skip_job(const LrcJob& j, LrcDone& d);
    bool fetch_job(LrcJob& j, LrcDone& d);
    void fetch_recs(uint8_t kind, uint64_t key, uint32_t at, LrcDone& d);
    void ask_state(const FetchRec& a, uint32_t at, LrcDone& d);
    bool unsearched(uint64_t key);
    bool walk_stop(const LrcJob& j, size_t looks);
    bool seen_skip(uint32_t h, uint64_t key, const std::string& beside, bool guess);
    bool unit_unsure(uint64_t key);
    bool store_room(StoreIndex& ix, StoreCut& c, uint64_t cap, uint64_t keep, uint64_t add, const Snapshot* s);
    int sets() const { return *board::kUserArea ? 2 : 1; }
    Stores& stores(bool area) { return st_[area && *board::kUserArea]; }
    const std::string& set_dir(int i) const { return i ? area_dir_ : card_dir_; }
    const std::string& store_dir(bool area) const { return set_dir(area && *board::kUserArea); }
    bool set_ready(int i) const { return st_[i].lrc.ready() && st_[i].cover.ready(); }
    bool all_ready() const { return set_ready(0) && (sets() < 2 || set_ready(1)); }
    bool stores_ready(bool area) const { return set_ready(area && *board::kUserArea) && !naming_; }
    bool covers_ready() const
    {
        return (apart_ || st_[0].cover.ready()) && (sets() < 2 || st_[1].cover.ready());
    }
    bool ix_due() const { return st_[0].due || (sets() > 1 && st_[1].due); }
    bool ix_walking() const;
    void rename_all();
    static bool album_in_area(const Snapshot& s, uint32_t album);
    LrcCode cover_put(LrcJob& j);
    LrcCode cover_write(const std::string& path, const std::string& bytes, uint32_t crc, uint32_t& mtime);
    void cover_forget(const std::string& path, uint32_t mtime, uint32_t size, bool area);
    void take_in(ArtIn& in);
    void take_lyric(ArtIn& in);
    void take_cover(ArtIn& in);
    void take_photo(ArtIn& in);
    void take_block(ArtIn& in);
    void drop_lyric(ArtIn& in);
    void drop_photo(ArtIn& in);
    void take_gone(ArtIn& in, uint64_t scope, bool own);
    bool take_room(ArtIn& in, bool area);
    uint64_t take_scope(ArtIn& in, bool area) const;
    bool take_judged(ArtIn& in, uint64_t scope, TakeMine& m);
    LogPut take_put(uint64_t scope, LogEntry e, bool own);
    void take_mine(ArtIn& in, uint64_t scope, const LogEntry& mine);
    uint32_t take_track(const std::string& rel) const;
    PushCode photo_write(const ImgHead& h, const uint8_t* p, int64_t made);
    void take_owe(uint64_t scope, LogEntry e, bool own, LogPut r);
    void take_again();
    const std::vector<std::pair<uint64_t, uint32_t>>& take_at(bool artists);
    static bool take_cut(void* p);
    void cover_note(uint64_t key, uint32_t size, uint32_t mtime, bool area);
    void post_covers();
    bool evict_one(StoreIndex& ix, StoreCut& c, uint64_t keep, const Snapshot* s);
    bool evict_key(StoreIndex& ix, FetchKind kind, uint64_t key, bool evicted = true);
    uint64_t track_store_key(const Snapshot& s, uint32_t t, bool* area = nullptr);
    bool card_is(const std::string& key);
    void take_plays();
    void ix_step();
    void tag_step(LrcDone& d);
    void tag_take();
    void tag_one(size_t i, LrcDone& d);
    void tag_now(uint64_t key, LrcDone& d);
    bool tag_due(uint64_t key) const;
    bool tag_live();
    void tag_drop();
    void tag_idle(const Snapshot* s = nullptr, uint32_t t = ~0u);
    bool tag_late(const LrcJob& j, uint64_t key);
    void tag_art();
    bool tags_due() const;
    void tag_stores();
    void tag_unmark(FetchKind kind, uint64_t key);
    bool ix_work() const
    {
        return ix_due() || ix_walking() || naming_ || !lrc_moves_.empty() || tag_new_ ||
               tag_at_ < tag_work_.size() ||
               (!tag_arts_.empty() && (!artists_ || (!unsettled_ && store_.settled() && !store_.walk_failed())));
    }
    void fetch_close(bool flush);
    void note_fill();
    void get_job(GetJob& j);
    void get_photo(const GetJob& j);
    struct WidePart;
    struct WideGet {
        ArtSource src;
        int stops = 0, ran = -1;
        std::shared_ptr<WidePart> part;
    };
    struct WideName {
        std::string who;
        int px = 0;
        ArtSource src;
        int64_t at = 0;
    };
    static std::string wide_who(const GetJob& j);
    void wide_ask(const ArtSource& s, const GetJob& j);
    void wide_queue_locked(const WideName& n);
    void wide_job(WideGet& w);
    WideGet wide_take(bool area);
    void wide_drop_locked();
    bool wide_read(const ArtSource& s, std::vector<uint8_t>& jpg) const;
    void wide_write(const ArtSource& s, const std::vector<uint8_t>& jpg);
    void upd_job(UpdJob& j);
    void fly_set();
    void upd_busy(const UpdJob& j);
    bool upd_taken(UpdFrom from) const;
    UpdCode upd_begin(const UpdJob& j, UpdDone& d);
    UpdCode upd_sums(const std::string& path, std::string& md5, uint8_t* sha,
                     bool in = board::staged_image(board::kUpdateKind), std::atomic<uint32_t>* count = nullptr);
    UpdCode upd_store(const std::string& sig, const std::string& md5, std::string& dst);
    UpdCode root_keep(const std::string& from, const std::string& md5, std::string& to, uint8_t* sha);
    bool upd_other() const;
    std::string upd_dst(const std::string& version, const std::string& sig) const;
    void sent_clean();
    void upd_recover();
    std::string upd_dir(UpdFrom from) const { return (upd_in(from) ? data_ : card_dir_) + "/update"; }
    std::string upd_dir() const { return upd_dir(upd_.from); }
    std::string upd_name(const std::string& path) const
    {
        return upd_in(upd_.from) ? path : path.substr(card_root_.size() + 1);
    }
    void upd_sweep();
    void inside_sweep();
    void ck_sweep(const std::string& ck, int64_t age);
    bool thumb_sweep_step();
    UpdCode pkg_begin(const UpdJob& j, UpdDone& d);
    UpdCode pkg_sums(const std::string& path, uint8_t* sha, uint8_t* elf, bool& tail);
    UpdCode pkg_store(UpdDone& d, uint32_t min_seq);
    UpdCode pkg_mark(UpdDone& d, const std::string& name, uint32_t min_seq);
    void go_drop(const std::string& name);
    std::string pkg_dir() const { return card_dir_ + "/player"; }
    UpdCode book_begin(const UpdJob& j, UpdDone& d);
    UpdCode book_end(const UpdJob& j, UpdDone& d);
    UpdCode book_store(UpdDone& d);
    std::string book_dir() const { return (book_area_ ? area_dir_ : card_dir_) + "/books"; }
    std::string book_root() const { return book_area_ ? std::string(board::kUserArea) : card_root_; }
    std::string book_path(const std::string& name) const { return book_root() + "/" + book_folder_ + "/" + name; }
    std::string book_rel(const std::string& name) const;
    std::string book_folder() const;
    void book_drop();
    void parts_sweep(const std::string& dir, int64_t age);
    void get_busy(const GetJob& j, bool soon = false);
    void boot_job(BootJob& j);
    void lrc_busy(const LrcJob& j);
    void publish_keys();
    void publish_entry(uint64_t key);
    void time_job(Timing& t, int64_t start, std::initializer_list<int64_t> parts);
    void log_timing(int64_t now, bool all);
    void walk_line(bool done, size_t walked, size_t dirs, bool sum = false, bool failed = false);
    bool pass_a();
    void batch_turn(bool idle = false);
    void batch_flush();

    std::string root_, data_, card_root_, card_dir_, card_id_;
    uint32_t card_free_ = 0, card_total_ = 0;
    uint64_t card_id_gen_ = 0;
    bool card_known_ = false, stat_due_ = true;
    Persist* persist_ = nullptr;
    Arena arena_;
    Segment arena_span_{nullptr, 0};
    std::thread th_;
    std::mutex mu_;
    MonoCond cv_;
    std::vector<Job> jobs_;
    std::deque<Job> kept_, fills_, preloads_, pre_missed_;
    std::vector<Parked> parked_;
    int64_t parked_at_ = 0;
    size_t park_max_ = 16, pledge_ = 0;
    std::vector<uint64_t> park_told_;
    uint64_t work_id_ = 0;
    int work_px_ = -1;
    bool work_first_ = false, work_drop_ = false;
    bool room_first_ = false, parked_turn_ = false;
    std::atomic<bool> work_stop_{false};
    std::deque<ThumbWrite> thumb_writes_;
    Job first_{};
    bool first_on_ = false;
    std::deque<Job> ahead_;
    std::vector<std::pair<uint64_t, int>> ahead_set_;
    std::atomic<bool> ahead_stop_{false}, ahead_run_{false}, visible_idle_{true}, waiting_{false},
        idle_ask_{false};
    uint64_t run_id_ = 0;
    int run_px_ = 0;
    int64_t stop_at_ = 0;
    std::atomic<bool> run_promoted_{false};
    bool run_first_ = false, run_posted_ = false, run_dark_ = false, ahead_off_ = false;
    uint64_t fly_id_ = 0;
    int fly_px_ = -1;
    bool fly_pre_ = false, fly_list_ = false, preload_ok_ = false, pre_fill_ = false, fill_owed_ = false;
    std::atomic<bool> fly_stop_{false}, photo_due_{false};
    bool photo_first_ = false;
    uint64_t turned_ = 0;
    int64_t pre_gap_ns_ = 0, pre_next_ = 0;
    uint32_t pre_back_ = kNoPos, fill_pos_ = kNoPos;
    std::deque<uint64_t> renders_;
    std::atomic<uint32_t> renders_done_{0};
    std::atomic<bool> bt_play_{false};
    std::atomic<bool> decode_hold_{false};
    std::deque<Job> sync_held_;
    uint64_t sync_bd_ = 0;
    uint32_t sync_bd_crc_ = 0;
    bool sync_hold_ = false;
    int64_t art_free_ = -1;
    bool zone_known_ = false;
    int32_t zone_ = 0;
    bool sweep_due_ = false, bd_yield_ = false;
    CutWhy cut_why_ = CutWhy::None;
    bool rendered_ = false;
    ArtistEntry bd_mem_e_;
    std::vector<uint8_t> bd_mem_, bd_late_;
    ArtistEntry bd_late_e_;
    bool bd_late_card_ = false;
    std::deque<ArtResult> done_;
    std::deque<Read> reads_;
    std::deque<FileRead> read_done_;
    std::vector<Bad> bad_;
    struct Capped {
        uint64_t id;
        int64_t mtime, size;
        uint64_t key;
    };
    std::vector<Capped> capped_;
    std::vector<Bad> slow_[3];
    struct WideKept {
        Bad of;
        std::vector<uint8_t> jpg;
    };
    std::deque<WideGet> wide_;
    std::deque<WideName> wide_names_;
    uint64_t wide_fly_ = 0;
    struct WideOver {
        Bad of;
        int px = 0, fails = 0;
        int64_t at = 0, wait = 0;
    };
    void wide_over(const ArtSource& s, int px);
    std::deque<WideOver> wide_over_;
    std::deque<WideKept> wide_kept_;
    std::atomic<bool> wide_stop_{false};
    bool wide_dropped_ = false;
    WideGet wide_left_;
    struct Same {
        Bad track, album;
    };
    std::unordered_map<uint64_t, Same> same_;
    bool same_dirty_ = false;
    ArtistStore store_;
    std::unique_ptr<ArtistStore> area_art_;
    std::shared_ptr<const Snapshot> photo_lib_;
    uint64_t art_said_ = 0;
    bool art_due_ = true, art_read_ = false, away_ = false;
    struct AreaGone {
        uint64_t key = 0;
        std::string name;
        bool leave = false, block = false;
        ArtBan ban;
    };
    std::vector<AreaGone> area_gone_;
    ChgLog* log_ = nullptr;
    std::vector<std::shared_ptr<const TakeOwed>> take_owed_;
    std::vector<std::pair<uint64_t, uint32_t>> take_at_[2];
    std::weak_ptr<const Snapshot> take_snap_[2];
    LogProv push_prov_;
    std::string push_name_;
    uint32_t finds_at_ = 0, lfinds_at_[2] = {};
    bool finds_due_ = false, store_old_ = false;
    std::atomic<bool> finds_owed_{false};
    std::atomic<uint32_t> woke_open_{0};
    std::vector<LrcMove> lrc_moves_;
    TagMoves tag_in_, tag_work_;
    std::shared_ptr<const Snapshot> tag_snap_in_, tag_snap_;
    uint64_t tag_card_in_ = 0, tag_card_ = 0;
    bool tag_new_ = false;
    uint32_t tag_gen_ = 0;
    size_t tag_at_ = 0;
    std::vector<uint64_t> tag_keys_, tag_cur_;
    std::vector<std::pair<uint64_t, uint32_t>> tag_left_;
    std::vector<TagArtist> tag_arts_;
    std::vector<std::pair<FetchKind, uint64_t>> tag_marks_;
    bool tag_arts_held_ = false;
    std::deque<PushJob> pushes_;
    ArtistKeys prune_;
    std::deque<PushDone> push_done_;
    std::deque<ImportDone> import_done_;
    std::deque<BanDone> ban_done_;
    std::vector<uint64_t> blocked_;
    bool blocks_read_ = true, recheck_due_ = false;
    uint32_t blocks_gen_ = 0;
    std::atomic<uint32_t> imports_{0};
    std::atomic<bool> pushing_{false};
    std::deque<BackdropDone> bd_done_;
    CoverAsk cover_ask_;
    uint64_t cover_want_ = 0;
    bool cover_pending_ = false;
    std::deque<CoverDone> cover_done_;
    FoldAsk fold_ask_;
    uint64_t fold_want_ = 0;
    bool fold_pending_ = false;
    std::deque<FoldDone> fold_done_;
    std::atomic<uint32_t> folds_built_{0};
    const int* shade_ = nullptr;
    const int* fold_shade_ = nullptr;
    const int* row_shade_ = nullptr;
    const int* row_fold_ = nullptr;
    Image* row_folded_ = nullptr;
    std::shared_ptr<const SideShade> side_;
    SideMeter* row_meter_ = nullptr;
    std::pair<uint64_t, long> bd_fold_{0, -1};
    uint32_t shade_bg_ = 0, row_bg_ = 0;
    std::function<bool(long&, long&)> cover_mem_;
    long cover_gate_kb_ = board::kMem.gate_total_kb;
    std::atomic<uint32_t> covers_built_{0};
    struct DecodeSlot {
        DecodeAsk ask;
        bool pending = false;
        uint64_t want = 0, fly = 0;
        std::deque<DecodeDone> done;
    };
    DecodeSlot decodes_[kDecodeKinds];
    std::atomic<bool> decode_stop_[kDecodeKinds] = {}, decode_rushed_[kDecodeKinds] = {};
    GroundAsk ground_ask_;
    uint64_t ground_want_ = 0;
    bool ground_pending_ = false;
    std::deque<GroundDone> ground_done_;
    std::atomic<uint32_t> grounds_built_{0};
    LayAsk lay_ask_, sync_lay_;
    bool lay_pending_ = false;
    const Image* lay_fly_ = nullptr;
    std::atomic<bool> lay_cut_{false};
    std::deque<LayDone> lay_done_;
    std::atomic<size_t> lay_peak_{0}, lay_render_peak_{0}, lay_render_bytes_{0}, fly_bytes_{0};
    int lay_polls_ = 0;
    long lay_short_ = 0;
    std::atomic<uint32_t> lays_{0};
    std::deque<LrcJob> lrcs_;
    std::deque<LrcDone> lrc_done_;
    FetchTabs tabs_[2];
    LrcSeen seen_;
    std::atomic<bool> lit_{true};
    int64_t tabs_at_ = -1, area_tabs_at_ = -1;
    Stores st_[2];
    const std::string area_dir_ = *board::kUserArea ? std::string(board::kUserArea) + "/" + kCardDir : std::string();
    const std::string area_thumbs_ = area_dir_ + "/thumbs";
    std::shared_ptr<const Snapshot> area_lib_in_;
    std::shared_ptr<const ShelfList> shelf_;
    bool kept_size(const ArtSource& s, const Job& j, bool show, bool ahead);
    struct KeptWrites {
        struct Row {
            uint64_t id = 0, n = 0;
            std::vector<uint8_t> data;
        };
        std::mutex mu;
        std::vector<Row> rows;
        uint64_t next = 0;
    };
    std::shared_ptr<KeptWrites> kept_writes_ = std::make_shared<KeptWrites>();
    AreaSweep area_sweep_;
    uint64_t area_bytes_ = 0;
    bool area_over_ = *board::kUserArea != 0;
    uint32_t area_free_ = 0, area_total_ = 0;
    bool area_known_ = false;
    int today_ = -1;
    std::string fetch_card_;
    FetchState fetch_st_[2];
    bool naming_ = false, named_ok_ = false, plays_new_ = false;
    uint32_t name_at_ = 0;
    std::vector<CoverNote> cover_news_;
    bool cover_reset_ = false;
    std::vector<uint64_t> plays_in_, plays_;
    uint64_t playing_in_ = 0, playing_ = 0, playing_lrc_in_ = 0, playing_lrc_ = 0;
    std::shared_ptr<const Snapshot> plays_snap_in_, plays_snap_;
    std::unordered_set<uint64_t> lrc_cut_ids_;
    std::atomic<uint32_t> lyric_jobs_{0}, lyric_done_{0};
    std::deque<UpdJob> upds_;
    std::deque<UpdDone> upd_done_[2];
    std::atomic<uint32_t> upd_read_{0};
    struct Upd {
        bool active = false, ck = false;
        UpdFrom from = UpdFrom::Phone;
        int64_t used = 0;
        uint32_t size = 0, len = 0, mount = 0;
        std::string md5, sha, sig, stored, bad;
        sig::FwStatement st;
        sig::PlStatement pl;
        std::unique_ptr<sig::Sha256> h;
        struct Kept {
            bool on = false, ck = false;
            uint32_t size = 0, len = 0, mount = 0;
            std::string md5, sha, sig;
            std::unique_ptr<sig::Sha256> h;
        } kept;
    } upd_, pkg_, book_;
    bool book_area_ = false;
    uint64_t book_reserve_ = 0;
    std::string book_folder_ = kBookDir;
    struct BookKept {
        std::string name, sha;
        struct stat st = {};
        uint32_t mount = 0;
    } book_kept_;
    Upd& upd_of(const UpdJob& j) { return j.book ? book_ : j.pkg ? pkg_ : upd_; }
    struct UpdCopy {
        bool on = false;
        Upd* to = nullptr;
        int in = -1, out = -1;
        uint32_t at = 0, len = 0, mount = 0;
        int64_t from = 0;
        std::string want, sum;
        std::vector<uint8_t> buf;
        std::unique_ptr<sig::Sha256> h;
    } copy_;
    mutable std::mutex copy_mu_;
    int64_t copy_at_ = -1;
    void copy_stamp(int64_t at);
    bool own_dir(const Upd& u) const
    {
        return board::net_inside(board::kUpdateKind) && &u == &upd_ && u.from == UpdFrom::Net;
    }
    mode_t upd_mode(const Upd& u) const { return own_dir(u) ? (mode_t)board::kDataMode : 0644; }
    void upd_drop(const Upd& u);
    void upd_spoil(Upd& u);
    void part_keep(Upd& u);
    void part_back(Upd& u, uint32_t mount);
    std::string upd_base(const Upd& u) const;
    std::string upd_ck_path(const Upd& u) const
    {
        if (own_dir(u))
            return upd_dir(UpdFrom::Net) + "/upd.ck";
        return data_ + (&u == &pkg_ ? "/pkg.ck" : &u == &book_ ? "/book.ck" : "/upd.ck");
    }
    bool upd_ck(Upd& u, int fd);
    uint64_t card_room(uint64_t& reserve);
    uint64_t upd_room(const Upd& u, uint64_t& reserve);
    bool stage_ok();
    int stage_open(const Upd& u, const std::string& path, int flags);
    static bool stage_job(const UpdJob& j)
    {
        return upd_in(j.from) && !j.pkg && !j.book && j.kind != UpdJob::Drop;
    }
    static size_t link_bytes(const UpdJob& j)
    {
        return j.kind == UpdJob::Data && j.from == UpdFrom::Phone ? j.bytes.size() : 0;
    }
    static bool held_job(const UpdJob& j) { return stage_job(j) || (j.book && j.area); }
    static constexpr bool kHeldJobs =
        upd_in(UpdFrom::Net) || (board::kReader && *board::kUserArea != 0);
    bool stage_copy() const
    {
        return copy_.on && ((upd_in(upd_.from) && copy_.to == &upd_) ||
                            (copy_.to == &book_ && book_area_));
    }
    bool stage_due() const;
    bool stage_step(std::unique_lock<std::mutex>& l);
    bool copy_start(Upd& u, const std::string& want, const std::string& hash, uint32_t size, uint32_t mount);
    void copy_step();
    void copy_end(bool held, int err);
    std::string upd_verified_, pkg_verified_;
    std::atomic<bool> upd_hold_{false}, minor_{false};
    std::atomic<uint32_t> upd_mark_{0}, upd_ack_{0};
    void upd_acked(uint32_t mark);
    std::atomic<uint32_t> upd_floor_{sig::running_seq() ? sig::running_seq() + 1 : 0}, upd_verifies_{0};
    bool upd_sweep_ = true, sent_due_ = false, thumb_sweep_ = true;
    int thumb_bucket_ = -1;
    std::vector<std::string> thumb_stale_;
    uint64_t upd_reserve_ = kUpdReserve;
    int64_t upd_free_ = -1;
    std::string fly_version_;
    uint32_t fly_seq_ = 0;
    bool pkg_fly_ = false;
    std::deque<GetJob> gets_, bt_gets_;
    std::deque<CardPut> puts_;
    std::atomic<uint32_t> card_puts_{0};
    void put_job(CardPut& j);
    std::deque<GetDone> get_done_;
    std::deque<uint32_t> gets_started_;
    std::deque<BootJob> boots_;
    std::deque<BootDone> boot_done_;
    std::atomic<bool> boot_stop_{false};
    bool boot_file() const { return !boots_.empty() && !boots_.front().card(); }
    std::atomic<bool> holding_{false};
    std::atomic<AppendKind> append_{board::kSdManaged ? AppendKind::Restart : AppendKind::Proven};
    std::atomic<uint32_t> encoded_{0};
    std::vector<std::pair<uint64_t, uint32_t>> keys_[2];
    std::vector<ArtPhoto> photos_[2];
    bool photos_new_[2] = {};
    std::unordered_map<uint64_t, int> sides_, sides_new_;
    ArtistEntry bd_entry_;
    uint64_t bd_want_ = 0, bd_key_ = 0, bd_keep_ = 0, soft_id_ = 0, made_for_ = 0;
    int bd_w_ = 0, bd_h_ = 0;
    uint32_t chunk_ = 0, max_bytes_ = 0, bd_want_crc_ = 0;
    uint32_t active_push_ = 0, failed_push_ = 0;
    PushCode failed_code_ = PushCode::Ok;
    std::atomic<size_t> backlog_{0};
    std::atomic<uint32_t> link_done_{0}, art_rev_{0};
    bool artists_ = false, reindex_ = false, keys_new_ = false, bd_pending_ = false, bd_want_ahead_ = false,
         prune_due_ = false;
    bool gone_ = false, clear_ = false, rerun_ = false, incomplete_logged_ = false;
    bool walk_rush_ = false, writable_ = true, screen_ = true;
    bool unsettled_ = false;
    int64_t work_ns_ = 0, walk_t0_ = 0, raw_ms_ = 0, sync_ms_ = 0;
    TreePassFn pass_;
    StoreListFn list_;
    int lrc_cuts_ = 0;
    std::string writer_, dev_, sum_path_, pass_why_;
    bool pass_due_ = false;
    ArtFlushFn flush_;
    ArtChanges batch_;
    int64_t batch_at_ = 0;
    std::shared_ptr<ArtFlushLeft> batch_left_ = std::make_shared<ArtFlushLeft>();
    std::atomic<uint32_t> gen_{0}, ack_{0}, mount_{0};
    std::atomic<pid_t> tid_{0};
    std::mutex nice_mu_;
    int nice_want_ = 10;
    bool enter_on_ = false, enter_ask_ = false;
    bool bd_raised_ = false;
    std::atomic<const std::atomic<bool>*> ui_fifo_{nullptr};
    ArtOptions opts_;
    uint64_t build_ = 0;
    std::atomic<bool> quit_{false};
    bool sync_ = false, held_ = false, busy_ = false, enter_hold_ = false, apart_ = false;
    int efd_ = -1;
    std::atomic<uint32_t> decoded_{0}, bd_decoded_{0};
    std::atomic<long> peak_anon_{0};
    Timing hits_, misses_, fails_;
};

}
