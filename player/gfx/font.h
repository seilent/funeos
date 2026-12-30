#pragma once
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <list>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <sys/types.h>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include "../core/monocond.h"
#include "bidi.h"
#include "canvas.h"

struct stbtt_fontinfo;
struct hb_blob_t;
struct hb_face_t;
struct hb_font_t;
struct hb_buffer_t;

namespace fd {

constexpr int kGlyphCap = 24;
constexpr int kPressGlyphCap = 48;
constexpr int kQuietMs = 500;
constexpr int kGlyphTiltMax = 15;
constexpr size_t kRunReserve = 64;
constexpr size_t kLayoutEntries = 128, kLayoutBuckets = 256;
constexpr int kFaceTopMille = 1809, kFaceBottomMille = 1049;
constexpr int kEdgeBands = 64;
constexpr int kCapsMargin = 2;

constexpr int face_rows(int px) { return (kFaceTopMille * px + 999) / 1000 + (kFaceBottomMille * px + 999) / 1000 + 1; }

enum class Weight {
    Light,
    Regular,
    Bold,
    SemiLight,
    SemiBold,
    StyleRegular,
    StyleMedium,
    StyleSemiBold,
    StyleBold,
    StyleExtraBold
};
constexpr uint16_t weight_bit(Weight w) { return (uint16_t)(1u << (int)w); }
constexpr uint16_t kAllWeights = 0x3FF;
static_assert(kAllWeights == (1u << ((int)Weight::StyleExtraBold + 1)) - 1, "kAllWeights holds one bit per Weight");
enum class Case { Lower, Upper, Mixed };
enum class Need { Hold, Visible, Predicted, Warm };

struct TextStyle {
    Weight weight = Weight::Regular;
    int px = 12;
    int track64 = 0;
    Case tcase = Case::Mixed;
    bool saver = false;
    bool serif = false;
    bool tabular = false;
    int ink_cap = 0;
    int ink_x64 = 0;
    int ink_room = 0;
    int ink_low = 0;
    int lift = 0;
    int16_t lay_px = 0;
    int16_t lay_track64 = 0;
    bool phased = false;
    int8_t turn = 0;
#ifndef FD_ALSA
    const char* name = "";
#endif
};

inline constexpr std::pair<uint32_t, uint32_t> kCjkRanges[] = {{0x1100, 0x11FF}, {0x2E80, 0x9FFF}, {0xAC00, 0xD7AF},
                                                               {0xF900, 0xFAFF}, {0xFF00, 0xFFEF}, {0x20000, 0x3FFFF}};

inline bool cjk_cp(uint32_t c)
{
    for (const std::pair<uint32_t, uint32_t>& r : kCjkRanges)
        if (c >= r.first && c <= r.second)
            return true;
    return false;
}

constexpr int64_t kWarmPassNs = 4000000;

struct WarmText {
    TextStyle st;
    std::string s;
    int bucket = 0;
    Dir dir = Dir::Auto;
    bool run = false;
    uint8_t src = 0;
    bool spare = false;
};

constexpr uint32_t kArabicScript = 0x41726162;

struct RangedFace {
    std::string path;
    std::vector<std::pair<uint32_t, uint32_t>> ranges;
    uint32_t script = 0;
    bool joined = false;
    uint16_t weights = kAllWeights;
};

struct TextLayout;
struct GlyphRun;
struct TextPrefix;
struct VerticalLine;
struct VerticalUnit;

enum class VertTurn : uint8_t { None, Latin, All };

struct ColumnFit {
    int most = 0, long64 = 0, across64 = 0;
};

struct GlyphRaster {
    int w = 0, h = 0, xoff = 0, yoff = 0;
    std::vector<uint8_t> cov;
    bool spans = false;
};

class FitPool {
public:
    static constexpr uint32_t kNoOwner = UINT32_MAX;
    using Drop = bool (*)(void* ctx, uint32_t owner);
    struct Use {
        uint32_t used, high, low, cap, walk, drops, over, heads;
    };

    FitPool(size_t slots, size_t slot_bytes, size_t bytes);
    ~FitPool();
    FitPool(const FitPool&) = delete;
    FitPool& operator=(const FitPool&) = delete;
    static constexpr uint32_t need(size_t n)
    {
        uint32_t w = (uint32_t)((n + kHead + 7) & ~(size_t)7);
        return w < kMin ? kMin : w;
    }
    bool ok() const { return base_ != nullptr; }
    void set_drop(Drop d, void* ctx)
    {
        drop_ = d;
        ctx_ = ctx;
    }
    bool head_free() const { return free_slot_ != kNone || fresh_ < slots_; }
    void* head();
    void give_head(void* p);
    void* take(size_t n);
    void give(void* p);
    void own(void* p, uint32_t owner);
    size_t size_of(const void* p) const;
    const void* base() const { return base_; }
    size_t mapped() const { return map_; }
    Use use() const { return {used_, high_, low_, cap_, walk_, drops_, over_, heads_}; }

private:
    struct Head {
        uint32_t size, tag;
    };
    static constexpr uint32_t kNone = UINT32_MAX, kHead = 8, kMin = 16, kBig = 4096;
    Head get(uint32_t o) const;
    void put(uint32_t o, Head h);
    void link(uint32_t prev, uint32_t next);
    uint32_t off(const void* p) const { return (uint32_t)((const unsigned char*)p - arr_) - kHead; }
    void* fit(uint32_t w);
    void release(uint32_t o);
    uint32_t neighbor() const;

    unsigned char *base_ = nullptr, *arr_ = nullptr;
    size_t map_ = 0;
    uint32_t slots_ = 0, slot_ = 0, fresh_ = 0, free_slot_ = kNone, heads_ = 0;
    uint32_t cap_ = 0, free_ = kNone, used_ = 0, high_ = 0, low_ = 0, walk_ = 0, drops_ = 0, over_ = 0;
    Drop drop_ = nullptr;
    void* ctx_ = nullptr;
};

inline void warm_add(std::vector<WarmText>& out, const TextStyle& st, const std::string& s, int bucket = 0)
{
    if (!s.empty())
        out.push_back({st, s, bucket});
}

inline void warm_add(std::vector<WarmText>& out, const TextStyle& st, const std::string& s, Dir d)
{
    if (bidi_plain(s, d))
        warm_add(out, st, s);
    else if (!s.empty())
        out.push_back({st, s, 0, d, true});
}

struct AlphaRows {
    uint8_t* rows = nullptr;
    int stride = 0;
    Rect clip;
};

struct LetterBox {
    uint32_t byte = 0;
    int x64 = 0, left64 = 0, right64 = 0;
};

class Fonts {
public:
    static constexpr uint64_t kCopyItem = 0xFFull << 56;
    static constexpr int kPrimFaces = 5;
    static constexpr int kStyleFaces = 5;

    Fonts();
    ~Fonts();
    Fonts(const Fonts&) = delete;
    Fonts& operator=(const Fonts&) = delete;

    bool open(const std::string& dir, const std::vector<std::string>& fallback);
    bool open(const std::string& dir, const std::vector<std::string>& fallback, const std::vector<RangedFace>& ranged);
    static void turn_lane(TextStyle& st, int angle);
    bool open_serif(const std::string& dir);
    bool open_style(const std::string& dir);
    static bool style_present(const std::string& dir);
    void use_copy(const std::string& image, const std::string& dir, mode_t mode = 0644);
    uint64_t drop_copy();
    static uint64_t drop_old_copy(const std::string& image, const std::string& dir);
    void set_copy_card(const std::string& dir);
    void set_copy_hold(bool hold);
    void set_copy_gap(int ms)
    {
        std::lock_guard<std::mutex> lk(mu_);
        copy_gap_ = ms;
    }
    void set_copy_write(std::function<ssize_t(int, const void*, size_t, off_t)> w) { copy_write_ = std::move(w); }
    void set_copy_sync(std::function<int(int)> s) { copy_sync_ = std::move(s); }
    void set_copy_need(std::function<uint64_t(const std::string& card)> f);
    void set_rootfs(std::function<bool(const std::string&)> f) { rootfs_ = std::move(f); }
    bool copying() const;
    uint32_t lock_tries() const { return lock_tries_.load(); }
    bool start_worker();
    bool cpu_clock(clockid_t& id);
    bool worker() const { return th_.joinable(); }
    int event_fd() const { return efd_; }
    bool pump();
    void input();
    void set_busy(bool busy);
    void set_idle_ahead(bool pending);
    void set_ui(bool busy, bool ahead);
    bool warm_queued() const;
    bool fetching() const;
    void next_frame()
    {
        frame_++;
        boxes_.clear();
    }
    uint32_t frame() const { return frame_; }
    void shown(bool full);
    uint32_t owed_epoch() const { return owed_epoch_; }
    uint32_t landed() const { return landed_; }
    void set_need(Need n) { need_ = n; }
    void set_arm(bool on) { arm_ = on; }
    void set_spare(bool on) { spare_ = on; }
    void set_keep(bool on) { keep_ = on; }
    void set_low(bool on) { low_ = on; }
    void set_fresh(uint32_t from) { fresh_ = from; }
    uint32_t fresh() const { return fresh_; }
    bool warm(const TextStyle& st, const char* utf8, Need n, int bucket = 0);
    bool cached(const TextStyle& st, const char* utf8, int bucket = 0);
    void unhold(Need to = Need::Predicted);
    void preload();
    bool text_ahead(std::string_view s, bool here = false);
    bool edge_idle();
    bool serif_ready();
    bool serif_lost() const;
    bool serif_on();
    bool faces_ready() const;
    void drop_warm();
    void drop_px(int px);
    void begin_frame(int raster_cap)
    {
        ui_id_ = std::this_thread::get_id();
        budget_ = raster_cap;
        press_budget_ = raster_cap < 0 ? -1 : kPressGlyphCap;
    }
    int budget() const { return budget_; }
    int press_budget() const { return press_budget_; }
    void set_budget(int raster_cap, int press_cap)
    {
        budget_ = raster_cap;
        press_budget_ = press_cap;
    }
    uint32_t deferrals() const { return deferrals_; }
    void set_band(bool on) { band_ = on && th_.joinable(); }
#ifndef FD_ALSA
    int queued_need(Need n)
    {
        std::lock_guard<std::mutex> lk(mu_);
        int c = busy_on_ && busy_.need == n;
        for (const Job& j : jobs_)
            c += j.need == n;
        return c;
    }
    int busy_need()
    {
        std::lock_guard<std::mutex> lk(mu_);
        return busy_on_ ? (int)busy_.need : -1;
    }
#endif
    const std::vector<int>& band_faces() const { return band_faces_; }
    void clear_band_faces() { band_faces_.clear(); }
    bool face_settled(int fi) const;
    bool owes() const;
    TextStyle capped(const TextStyle& st, std::string_view s);
    int cap_px(const TextStyle& st, std::string_view s) { return st.ink_cap ? capped(st, s).px : st.px; }
    int cap_lift(const TextStyle& st, std::string_view s) { return st.ink_cap ? capped(st, s).lift : st.lift; }
    static int cap_x64(int x64, int p, int px) { return p < px ? (int)((int64_t)x64 * p / px) : x64; }
    int width64(const TextStyle& st, const char* utf8);
    void ink64(const TextStyle& st, const char* utf8, int& left64, int& right64);
    void letters(const TextStyle& st, const char* utf8, std::vector<LetterBox>& out);
    bool raster_box(const TextStyle& st, const char* utf8, int x64, int baseline, int from, Rect& box);
    bool line_box(const TextStyle& st, const char* utf8, int x64, int baseline, Rect& box);
    bool line_box(const GlyphRun& r, int x64, int baseline, Rect& box);
    void ink_rows(const TextStyle& st, const char* utf8, int& top, int& bottom);
    bool first_ink64(const TextStyle& st, const char* utf8, int up, int down, int& left64, int& right64);
    bool ink_rows(const GlyphRun& r, int& top, int& bottom);
    bool ink_rows(const GlyphRun& r, int x64, int x0, int x1, int& top, int& bottom);
    bool ink_gap(const GlyphRun& up, int up64, int up_base, const GlyphRun& lo, int lo64, int lo_base, int x0, int x1,
                 int& gap);
    bool ho_band(const TextStyle& st, int& top, int& bottom);
    bool draw(Canvas& c, const TextStyle& st, const char* utf8, int x64, int baseline, uint32_t rgb, int a256);
    bool draw(Canvas& c, const TextStyle& st, const char* utf8, int x64, int baseline, uint32_t rgb, int a256,
              const Zoom& z);
    bool cover(AlphaRows& o, const TextStyle& st, const char* utf8, int x64, int baseline);
    static int press_buckets(int px);
    static int press_bucket(int px, fx s);
    static std::vector<std::pair<size_t, size_t>> lock_ranges(const uint8_t* data, size_t len, bool shaped = false);
    size_t scaled_bytes() const { return scaled_.bytes; }
    size_t plain_bytes() const { return plain_.bytes; }
    size_t plain_count() const { return plain_.map.size(); }
    uint32_t plain_rev() const { return plain_.rev; }
    size_t scaled_count() const { return scaled_.map.size(); }
    size_t plain_nodes() const { return plain_.lru.size() + plain_.spare.size(); }
    uint32_t rasters() const { return rasters_; }
    uint32_t worker_rasters() const { return worker_rasters_.load(); }
    uint32_t boosts() const { return boosts_.load(); }
    uint32_t waits() const { return waits_.load(); }
    uint32_t walked() const { return walked_; }
    uint32_t rests() const;
    uint32_t fallback_misses() const { return misses_; }
    uint32_t fallback_rasters() const { return fallback_rasters_; }
    size_t queued();
    bool ahead_room();
    void ahead_end();
    void set_gate(std::function<void(uint64_t key)> g) { gate_ = std::move(g); }
    int ascent(int px) const;
    int descent(int px) const;
    bool vmetrics(int& ascent, int& descent, int& upem) const;
    int ink_ascent(int px) const;
    int ink_descent(int px) const;

    bool covers(uint32_t cp) const;
    std::shared_ptr<const TextLayout> layout(const TextStyle& st, std::string_view s, Dir d, int keep = 1);
    GlyphRun run(const TextStyle& st, const TextLayout& l, size_t b, size_t e);
    GlyphRun run(const TextStyle& st, std::string_view s, Dir d);
    void run_into(GlyphRun& out, const TextStyle& st, const TextLayout& l, size_t b, size_t e);
    void run_into(GlyphRun& out, const TextStyle& st, std::string_view s, Dir d);
    VerticalLine vertical(const TextStyle& st, std::string_view s, int max64, int pitch64,
                          const ColumnFit* fit = nullptr);
    void run_into(GlyphRun& out, const TextStyle& st, std::string_view s, size_t b, size_t e, Dir d);
    void vertical_units(const TextStyle& st, std::string_view s, VertTurn turn, VerticalLine& v,
                        std::vector<VerticalUnit>& units);
    int span64(const TextStyle& st, const TextLayout& l, size_t b, size_t e);
    bool prefix64(const TextStyle& st, const TextLayout& l, TextPrefix& p);
    bool draw(Canvas& c, const GlyphRun& r, int x64, int baseline, uint32_t rgb, int a256);
    bool draw(Canvas& c, const GlyphRun& r, int x64, int baseline, uint32_t rgb, int a256, const Zoom& z);
    bool cover(AlphaRows& o, const GlyphRun& r, int x64, int baseline);
    bool warm(const TextStyle& st, std::string_view s, Dir d, Need n, int bucket = 0);
    bool cached(const TextStyle& st, std::string_view s, Dir d, int bucket = 0);
    static constexpr int kPhaseSteps = 4;
    static constexpr uint32_t kAheadBudgetUs = 6000;
    static constexpr int kAheadUpright = 0, kAheadTurned = 1, kAheadTile = 2, kAheadKinds = 3;
    enum class Fetch : uint8_t { Taken, Asked, Held };
    GlyphRaster direct(int face, int px, int gid, int angle = 0, int phase = 0);
    void put_glyph(Canvas& c, int face, int px, int gid, int angle, int x, int y, uint32_t rgb);
    void prime_glyph(int face, int px, int gid, int angle);
    GlyphRaster ink(int face, int px, int gid);
    bool glyph_box(int face, int px, int gid, Rect& box);
    bool glyph_vbox(int face, int px, int gid, int& y0, int& y1);
    bool glyph_hbox(int face, int px, int gid, int& x0, int& x1);
    bool ink_box(int face, int px, int gid, int angle, int phases, float& x0, float& y0, float& x1, float& y1);
    void ask_direct(int face, int px, int gid, int angle = 0, Need n = Need::Predicted, int phase = 0);
    Fetch ahead_fetch(int face, int px, int gid, int angle, int phase, GlyphRaster& out, bool paid = false);
    bool take_direct(int face, int px, int gid, GlyphRaster& out, int angle = 0, int phase = 0);
    bool take_plain(int face, int px, int gid, GlyphRaster& out);
    bool plain_queued(int face, int px, int gid) const;
    bool direct_landed(int face, int px, int gid, int angle, int phase, size_t& bytes) const;
    bool direct_waiting(const std::vector<uint64_t>& keys) const;
    static uint64_t direct_id(int face, int px, int gid, int angle, int phase);
    void drop_direct(int face, int px, int gid, int angle = 0, int phase = 0);
    void post(std::function<void()> task);
    void boost();
    bool ahead_take(int kind, uint32_t px = 0, uint32_t src = 0, uint32_t n = 1);
    void post_ahead(std::function<bool()> task, uint32_t px, uint32_t src = 0);
    uint32_t tasks_run() const { return tasks_run_.load(); }
    uint32_t direct_rasters() const { return direct_rasters_; }
    static bool direct_key(uint64_t key);
    uint32_t ahead_rasters() const { return ahead_rasters_.load(); }
    uint32_t ahead_us() const { return ahead_us_.load(); }
    int nice() const { return nice_.load(std::memory_order_relaxed); }
    int tid() const { return tid_.load(); }
    uint32_t busy_us() const { return busy_us_.load(std::memory_order_relaxed); }
    enum Src : uint8_t { SrcOther, SrcToast, SrcPull, SrcNp, SrcHub, SrcVol, SrcLock, SrcHold, SrcDraw, kSrcs };
    struct Jobs {
        uint32_t n[4] = {}, us[4] = {}, sn[kSrcs] = {}, sus[kSrcs] = {};
        int px = 0;
        uint64_t wait_key = 0;
        uint32_t waits = 0, wait_us = 0, deferred = 0;
    };
    Jobs take_jobs();
    struct Rasters {
        uint32_t n = 0, us = 0, evicted = 0, never = 0, unknown = 0, dropped = 0, top_us = 0;
        int top_px = 0, top_face = -1, top_gid = -1;
        size_t bytes = 0;
    };
    Rasters take_rasters();
    void set_src(int s) { src_ = s; }
    void set_trace(bool on);
    void settle_mark() { churn_ = 0; }
    size_t churn() const { return churn_; }
    uint32_t ahead_held() const { return ahead_held_; }
    uint32_t round_used() const { return round_used_; }
    uint32_t round_held() const { return ahead_held_ - round_held0_; }
    uint32_t ahead_cost(int kind, uint32_t px = 0, uint32_t src = 0) const;
    void shot_ahead_cost(int kind, uint32_t us) { cost_us_[kind] = us ? us : 1; }
    void set_job_us(std::function<uint32_t(int kind)> f) { job_us_ = std::move(f); }
    void set_ahead_budget(uint32_t us) { ahead_budget_ = us; }
    uint32_t ahead_budget() const { return ahead_budget_; }
    void ahead_round();
    size_t direct_held() const;
    size_t layout_entries() const { return lru_n_; }
    size_t layout_bytes() const { return lru_bytes_; }
    uint32_t layouts() const { return layouts_; }
    uint32_t hb_objects() const { return hb_made_; }
    size_t face_count() const { return kPrimFaces + fall_.size(); }
    int face_state(int i) const;
    uint32_t face_gen() const { return face_gen_.load(std::memory_order_acquire); }
    std::string face_file(int i) const;
    bool face_metrics(int i, int& upem, int& top, int& bottom, int& ascent, int& descent, int& gap) const;
    void mem_regions(const std::function<void(const std::string&, const void*, size_t)>& add);
#ifndef FD_ALSA
    struct DrawRec {
        int x64, base, w64, px;
        Rect clip;
        const char* name = "";
        int a = 0;
        Canvas::RecState rec;
    };
    void record_draws(std::vector<DrawRec>* out) { draws_ = out; }
    struct PutRec {
        int x, y, w, h;
        const uint8_t* cov;
    };
    void record_puts(std::vector<PutRec>* out) { puts_ = out; }
#endif
    void set_text_runs(bool on) { runs_ = on; }
    void set_glyph_sets(bool on) { sets_ = on; }
    uint32_t straight_glyphs() const { return straight_; }
    uint32_t set_glyphs() const { return set_glyphs_; }

private:
#ifndef FD_ALSA
    std::vector<DrawRec>* draws_ = nullptr;
    std::vector<PutRec>* puts_ = nullptr;
#endif
    struct CBox {
        std::atomic<uint32_t> lo{0}, hi{0}, ready{0};
    };
    struct Edge {
        uint16_t gid = 0;
        uint8_t first = 0, n = 0;
        uint32_t at = 0;
    };
    struct Caps {
        int lay = 0, track = 0, mode = 0, face = -1, gid = 0, adv = 0, at = 0, pen = 0, end = 0;
        int zat = 0, zend = 0, org = 0;
        const Zoom* z = nullptr;
        float zf = 1;
    };
    struct CapsKey {
        uint64_t a = 0, b = 0;
        bool operator==(const CapsKey& o) const { return a == o.a && b == o.b; }
    };
    struct CapsSlot {
        CapsKey key;
        int16_t v = 0;
        bool on = false;
    };
    struct Face {
        std::string path;
        std::vector<uint8_t> data;
        void* map = nullptr;
        size_t len = 0;
        stbtt_fontinfo* info = nullptr;
        int upem_raw = 0, upem_han = 0, rise = 0, top = 0, bottom = 0, owner = -1;
        int32_t han_em = 0, han_rise = 0;
        std::string image;
        bool copy = false;
        std::vector<std::pair<size_t, size_t>> draw;
        std::vector<std::pair<uint32_t, uint32_t>> ranges;
        uint32_t script = 0;
        int line[3] = {};
        bool ranged = false, joined = false, limited = false, saver = false, serif = false, style = false;
        uint16_t weights = kAllWeights;
        std::vector<int16_t> box, edge;
        std::vector<uint8_t> comp;
        std::atomic<CBox*> cbox{nullptr};
        std::vector<Edge> edges;
        float edge_lo = 0, edge_h = 0;
        int mark[4] = {};
        hb_blob_t* blob = nullptr;
        hb_face_t* hface = nullptr;
        hb_font_t* hfont = nullptr;
        std::atomic<int> state{0};
        std::atomic<bool> asked{false};
    };
    struct Layout {
        std::shared_ptr<const TextLayout> l;
        uint64_t h = 0;
        size_t bytes = 0;
        Weight weight = Weight::Regular;
        Case tcase = Case::Mixed;
        Dir dir = Dir::Auto;
        bool saver = false;
        bool serif = false;
        bool tabular = false;
        int16_t prev = -1, next = -1, chain = -1;
    };
    struct Copy {
        std::string image, dir, file, stamp, tmp, source, card;
        uint64_t size = 0, off = 0, hash = 0;
        int src = -1;
        mode_t mode = 0644;
        int64_t next = 0, began = 0, mtime = 0;
        bool want = false, hold = false, known = false, stop = false, mapped = false, checked = false, pass = true;
    };
    struct Glyph {
        int w = 0, h = 0, xoff = 0, yoff = 0;
        uint32_t seen = 0;
        bool spare = false;
        std::vector<uint8_t> rot;
        std::list<uint64_t>::iterator lru;
    };
    struct Cache {
        std::unordered_map<uint64_t, Glyph> map;
        std::list<uint64_t> lru, spare;
        size_t bytes = 0, cap = 0, dry_cost = 0, spare_bytes = 0;
        uint32_t rev = 0, dry_rev = 0, dry_mark = 0;
    };
    struct Job {
        uint64_t key = 0;
        Need need = Need::Warm;
        uint32_t seq = 0, asked = 0, fresh = 0;
        int x = -1, y = -1;
        bool owed = false, kept = false, dropped = false, arm = false, spare = false, low = false;
    };
    struct Done {
        Job job;
        Glyph g;
    };
    struct Put {
        uint64_t key;
        int x, y;
    };

    bool load(Face& f, bool mapped);
    bool load_face(Face& f, bool worker);
    void wait_face(Face& f);
    int settle(Face& f);
    void lock_face(Face& f);
    int64_t copy_at(int64_t now);
    void copy_item();
    void copy_end();
    bool open_faces(const std::string& dir, const std::vector<std::string>& fallback);
    void add_saver_views();
    bool resolve(Weight w, uint32_t cp, int& face, int& gid, bool ranged, bool saver, bool serif);
    bool resolve_ready(Weight w, uint32_t cp, int& face, int& gid, bool ranged, bool saver, bool serif);
    bool voiced(int fi, int prev_face, uint32_t prev_cp, uint32_t& cp, const char*& s, int& gid);
    void band_face(int fi, int state);
    static bool in_ranges(const Face& f, uint32_t cp);
    static bool han_on(const Face& f, int px);
    static int upem_at(const Face& f, int px);
    static int rise_at(const Face& f, int px);
    static float em_scale(const Face& f, int px);
    void edge_keep(Face& f, bool prim);
    [[gnu::cold]] void edge_fill(Face& f, Edge& e);
    const Edge* edge_of(Face& f, int gid);
    [[gnu::cold]] int rows_ink64(int fi, int px, int gid, int up64, int down64, int& left64, int& right64);
    [[gnu::cold]] static int edge_row(const Face& f, const Edge& e, float sc, int j, float fy, float* l, float* r,
                                      float* w);
    [[gnu::cold]] static bool caps_apart(const Face& f, const Edge& a, const Edge& b, float sc, int step, float fx = 0,
                                         float fy = 0);
    static bool caps_turned(const Face& f, const Edge& a, const Edge& b, float sc, int turn, float ox, float oy,
                            float fx, float fy);
    [[gnu::cold]] static bool caps_holds(const Face& f, const Edge& a, const Edge& b, float sc, int mode, int step);
    static bool caps_turn_holds(const Face& f, const Edge& a, const Edge& b, float sc, int mode, int step);
    [[gnu::cold]] static float caps_gap(const Face& f, const Edge& a, const Edge& b, float sc, float step);
    static bool caps_key(int fi, int lay, int track, int kern64, int mode, int bucket, int from, int ga, int gb,
                         CapsKey& k);
    Caps caps_of(const TextStyle& st, const Zoom* z = nullptr, int bucket = 0) const;
    int caps_kern(const Caps& c, int fi, int gid);
    static int caps_x64(const TextStyle& st, const Caps& c, int past);
    int caps_step(const Caps& c, int fi, int gid, int kern64, bool track, bool& open);
    [[gnu::cold]] int caps_zoom(const TextStyle& st, const Caps& c, int fi, int gid, int zs);
    CapsSlot* caps_set(const CapsKey& key);
    const int16_t* caps_find(const CapsKey& key);
    [[gnu::cold]] void caps_keep(const CapsKey& key, int16_t v, int64_t t0, bool turned);
    int caps_at(const TextStyle& st, Caps& c, int fi, int gid, int adv, int kern, bool track = true);
    int caps_end(const TextStyle& st, const Caps& c) const;
    int caps_over(const TextStyle& st, const Caps& c, int step64) const;
    static bool mark_of(const Face& f, int gid);
    static float mark_dx(const Face& f, float sc, int gid);
    int mark_at(const TextStyle& st, Caps& c, int fi, int gid, int adv, int pen);
    int owner_of(int fi) const;
    static bool headline(const Face& f) { return f.joined && f.script != kArabicScript; }
    int line_adv(Face& f, int px, int gid, int adv);
    hb_font_t* hb(Face& f);
    std::shared_ptr<const TextLayout> lay(const TextStyle& st, std::string_view s, Dir d, bool ready);
    std::shared_ptr<const TextLayout> lay_build(const TextStyle& st, std::string_view s, Dir d, bool ready);
    std::shared_ptr<const TextLayout> find_layout(const TextStyle& st, std::string_view s, Dir d, bool ready, int keep);
    static bool pool_drop(void* f, uint32_t owner);
    void lru_link(int16_t i, bool front);
    void lru_unlink(int16_t i);
    void lru_drop(int16_t i);
    struct Sink {
        Canvas* c;
        AlphaRows* o;
        Rect clip;
    };
    bool lay(const Sink& k, const TextStyle& st, const char* s, int x64, int baseline, uint32_t rgb, int a);
    bool lay_run(const Sink& k, const GlyphRun& r, int x64, int baseline, uint32_t rgb, int a, const Zoom* z);
    bool sink_puts(const Sink& k, uint32_t rgb, int a);
    bool blend_puts(Canvas& c, uint32_t rgb, int a);
    bool cover_puts(AlphaRows& o);
    void drop_hb();
    int place(const TextStyle& st, const TextLayout& l, const std::vector<int>& order,
              std::vector<std::pair<int, int>>& at, std::vector<std::pair<int, int>>* starts = nullptr);
    void visual_order(const TextLayout& l, size_t b, size_t e);
    Face& face(int i);
    bool bounds(Face& f, int gid, int& x0, int& y0, int& x1, int& y1);
    void composite_box(Face& f, int gid, int& x0, int& y0, int& x1, int& y1);
    bool bitmap_box(Face& f, int gid, float sx, float sy, float dx, float dy, int& ix0, int& iy0, int& ix1, int& iy1);
    bool table_box(Face& f, int gid, int* b);
    Glyph* glyph(int face, int px, int gid, int x, int y, bool& pending, bool& miss, bool asks = true);
    Glyph* find(Cache& c, uint64_t key);
    Glyph* page_glyph(int face, int px, int gid, int angle);
    Glyph make(int face, int px, int gid, float factor, float sx = 0, float sy = 0);
    Glyph turned(int face, int px, int gid, int angle, float sx = 0, float sy = 0);
    Glyph* insert(Cache& c, uint64_t key, Glyph&& g, bool any, bool spare = false);
    void evict(Cache& c, uint64_t key);
    void raise(Cache& c, Glyph& g, bool spare);
    bool ready(Cache& c, uint64_t key);
    Glyph* raster(Cache& c, uint64_t key, int face, int px, int gid, float factor);
    Glyph* claim(Cache& c, uint64_t key, int face, int px, int gid, float factor, bool* busy = nullptr,
                 bool mark = true);
    Glyph* scaled(int face, int px, int gid, int bucket, int x, int y, bool& pending, bool& miss, bool& subst,
                  uint64_t& got);
    void ask(uint64_t key, Need n, bool owed, bool kept, int x, int y);
    void note(const Rect& clip, int x0, int x1, int baseline, int px);
    bool outside(const Rect& clip, int baseline, const TextStyle& st, const char* s) const;
    void signal();
    void cost_note(int kind, uint32_t us, uint32_t px, uint32_t src = 0);
    bool take_in(uint64_t key, int angle, GlyphRaster& out);
    bool push_job(uint64_t key, Need n, bool owed, bool kept, int x, int y);
    void run();
    int pick(int64_t now, int64_t& until) const;
    static float factor(int px, int bucket);

    Face prim_[kPrimFaces];
    int prim_at_[kPrimFaces + kStyleFaces] = {0, 1, 2, 3, 4, (int)Weight::Regular, (int)Weight::Regular,
                                              (int)Weight::Bold, (int)Weight::Bold, (int)Weight::Bold};
    std::deque<Face> fall_;
    size_t saver_at_ = 0, ranged_at_ = 0, ranged_n_ = 0;
    int serif_at_ = -1, style_at_ = -1;
    Cache plain_, scaled_;
    int budget_ = -1, press_budget_ = -1;
    uint32_t deferrals_ = 0;
    bool band_ = false;
    std::vector<int> band_faces_;
    Need need_ = Need::Visible;
    bool arm_ = false, spare_ = false, keep_ = false, low_ = false;
    uint32_t frame_ = 1, fresh_ = 0, mark_ = 1, owed_epoch_ = 0, landed_ = 0, rasters_ = 0;
    bool owed_in_ = false, face_in_ = false;
    std::vector<Rect> boxes_;
    std::vector<uint64_t> drop_;
    static constexpr size_t kGoneRing = 512;
    std::thread::id ui_id_;
    Rasters ui_rasters_;
    size_t churn_ = 0;
    std::vector<uint64_t> gone_;
    size_t gone_n_ = 0;
    void gone(uint64_t key);
    uint32_t walked_ = 0, misses_ = 0, fallback_rasters_ = 0;

    std::mutex face_mu_;
    std::condition_variable face_cv_;
    std::thread th_;
    mutable std::mutex mu_;
    MonoCond cv_;
    std::condition_variable done_cv_;
    std::vector<Job> jobs_;
    std::vector<int> loads_;
    struct Ahead {
        uint32_t seq = 0, px = 0, src = 0;
        std::function<bool()> task;
    };
    std::deque<std::function<void()>> tasks_;
    std::deque<Ahead> ahead_tasks_;
    std::atomic<uint32_t> tasks_run_{0}, face_gen_{0};
    mutable std::atomic<uint32_t> ink_kept_[512] = {};
    void ink_px(int px, int& up, int& down) const;
    std::vector<Done> done_, direct_done_, got_;
    Job busy_;
    bool busy_on_ = false, busy_nice_ = false, loading_ = false, quit_ = false, ui_busy_ = false, idle_ahead_ = false,
         task_on_ = false;
    uint32_t seq_ = 0, rests_ = 0;
    int64_t last_input_ = 0;
    std::atomic<int> tid_{0};
    std::atomic<int> nice_{0};
    void renice(int nice);
    std::atomic<uint32_t> worker_rasters_{0}, boosts_{0}, waits_{0}, ahead_rasters_{0}, ahead_us_{0}, busy_us_{0};
    std::atomic<uint32_t> jobs_n_[4] = {}, jobs_us_[4] = {}, jobs_top_us_{0}, jobs_top_px_{0};
    std::atomic<uint32_t> src_n_[kSrcs] = {}, src_us_[kSrcs] = {};
    std::atomic<bool> trace_{false};
    std::mutex src_mu_;
    std::unordered_map<uint64_t, uint8_t> src_of_;
    int src_ = 0;
    uint64_t wait_key_ = 0;
    uint32_t wait_n_ = 0, wait_us_ = 0, jobs_d0_ = 0;
    void note_src(uint64_t key, int s);
    void count_job(int px, int64_t t0);
    int job_need_ = 0;
    uint64_t job_key_ = 0;
    std::atomic<uint32_t> cost_us_[kAheadTile]{kAheadBudgetUs, kAheadBudgetUs}, tile_rate_{0}, src_rate_{0};
    uint32_t cost_n_[kAheadKinds] = {};
    std::function<uint32_t(int kind)> job_us_;
    uint32_t ahead_held_ = 0, round_mark_ = 0, round_used_ = 0, round_held0_ = 0, ahead_budget_ = 0;
    uint32_t direct_rasters_ = 0;
    std::function<void(uint64_t key)> gate_;
    int efd_ = -1;

    std::mutex copy_mu_;
    Copy copy_;
    int copy_gap_ = 250;
    std::function<ssize_t(int, const void*, size_t, off_t)> copy_write_;
    std::function<int(int)> copy_sync_;
    std::function<uint64_t(const std::string&)> copy_need_;
    std::function<bool(const std::string&)> rootfs_;
    std::atomic<uint32_t> lock_tries_{0};

    hb_buffer_t* hb_buf_ = nullptr;
    uint32_t hb_made_ = 0, layouts_ = 0, lay_tails_ = 0, pool_high_ = 0, pool_low_ = UINT32_MAX;
    FitPool pool_;
    std::shared_ptr<const TextLayout> none_;
    Layout lay_[kLayoutEntries];
    int16_t lay_head_[kLayoutBuckets];
    int16_t lru_first_ = -1, lru_last_ = -1, lay_free_ = -1;
    size_t lru_n_ = 0;
    struct InkRow {
        uint64_t key = ~0ull;
        int16_t x0 = 0, x1 = 0, y0 = 0, y1 = 0;
    };
    static constexpr size_t kInkRows = 1024, kHoRows = 32;
    InkRow ink_rows_[kInkRows];
    InkRow ho_rows_[kHoRows];
    bool ink_row(int face, int px, int gid, InkRow& out);
    struct CapFit {
        uint64_t key = 0;
        int px = 0, lift = 0;
    };
    static constexpr size_t kCapFits = 64;
    CapFit cap_fits_[kCapFits];
    struct LaidGlyph {
        int x64;
        uint16_t face, gid;
    };
    struct Laid {
        uint64_t key = 0;
        int end64 = 0, org = -1;
        bool whole = false;
        std::vector<LaidGlyph> g;
    };
    static constexpr size_t kLaidLines = 256, kLaidGlyphs = 256;
    Laid laid_[kLaidLines];
    std::vector<LaidGlyph> laying_;
    uint64_t laid_key(const TextStyle& st, const char* s) const;
    void wipe_laid();
    bool ink_reach64(const TextStyle& st, std::string_view s, int px, int& top64, int& low64);
    size_t lru_bytes_ = 0, lru_high_ = 0;
    std::vector<Put> run_puts_;
    std::vector<const Glyph*> run_glyphs_;
    std::vector<int> run_sets_;
    bool runs_ = false, sets_ = true;
    uint32_t straight_ = 0, set_glyphs_ = 0;
    std::vector<uint8_t> mask_;
    std::vector<int> order_;
    std::vector<std::pair<int, int>> at_, starts_;
    std::vector<uint32_t> unit_;
    std::vector<BidiRun> bidi_out_;
    std::vector<int8_t> bidi_lv_;
    std::vector<int> bidi_map_;
    std::unique_ptr<GlyphRun> text_run_;
    std::unique_ptr<CapsSlot[]> caps_steps_;
    uint32_t caps_n_ = 0, caps_us_ = 0, caps_turn_us_ = 0, edge_n_ = 0, edge_us_ = 0;
    int edge_idle_ = 0;
    uint32_t edge_idle_n_ = 0, edge_idle_us_ = 0;
    static bool (*turned_)(const Face&, const Edge&, const Edge&, float, int, int);
};

}
