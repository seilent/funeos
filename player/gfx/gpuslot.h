#pragma once
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

#include "canvas.h"
#include "glcmd.h"
#include "glproto.h"

namespace fd {

struct GpuSlotSize {
    int w = 0, h = 0;
    bool opaque = false;
    int bufs = 2;
    bool group = false;
    int fold = 0;
    int top = 0;
    int book = 0;
};

constexpr int gpu_fold_rows(const GpuSlotSize& s) { return s.fold ? (s.h + s.fold - 1) / s.fold : 0; }

constexpr int gpu_alloc_h(const GpuSlotSize& s) { return s.fold ? gpu_fold_rows(s) + 2 : s.h; }

constexpr uint32_t kGpuBandSrc = 1u << 15, kGpuHeldSrc = 1u << 14;

constexpr int kGpuBands = 9;

struct GpuWrite {
    uint32_t* px[2] = {};
    Rect owed[2];
    Rect band[2][kGpuBands];
    int bands[2] = {};
    int n = 0, stride = 0, fold = 0;
};

struct GpuStats {
    bool up = false, gone = false;
    uint32_t frames = 0, wins = 0, flips = 0, drops = 0, skips = 0, late = 0, hung = 0, exits = 0, caps = 0, flats = 0;
    uint64_t upload = 0, win_bytes = 0;
    uint32_t mixed = 0, guard = 0;
    int fences = 0, ready = 0, import_errno = 0;
};

enum class GpuPost { Posted, Skip, Gone, Mixed, Unready };

enum class GpuWhy : uint8_t { None, Table, Down, Draws, FlatCap, SelfSample, AfterPresent, InScope };

struct SlotBuf {
    uint32_t id = 0;
    uint32_t* px = nullptr;
    int stride = 0, w = 0, h = 0, ox = 0, oy = 0;
    bool packed = false, stacked = false;
    uint64_t bytes = 0;
};

struct SlotDamage {
    const void* ctx = nullptr;
    bool (*span)(const void* ctx, uint32_t layer, uint32_t v0, uint32_t v1, Rect& out) = nullptr;
    int (*bands)(const void* ctx, uint32_t layer, uint32_t v0, uint32_t v1, Rect* out, int cap) = nullptr;
    bool (*base)(const void* ctx, uint32_t layer, Rect& out, uint32_t& version) = nullptr;
};

template <int N> struct SlotSpans {
    Rect sp[kGpuBands];
    uint8_t lanes[kGpuBands] = {};
    int nsp = 0;
};

template <> struct SlotSpans<0> {
};

template <int N> struct SlotTail {
    glproto::SpansT<N> tail_;
    std::vector<uint16_t> ahead_;
    std::vector<glproto::Span> wipe_;
    std::vector<uint32_t> given_;
    int64_t ahead_cap_ = 0;
    void wipe_clear()
    {
        wipe_.clear();
        given_.clear();
    }
};

template <> struct SlotTail<0> {
    static constexpr void wipe_clear() {}
};

enum class GpuDefer : uint8_t { None, Run, Named };

struct GpuRows {
    const Rect* r = nullptr;
    int n = 0;
};

constexpr uint8_t kSlotRest = 1, kSlotAhead = 2, kSlotOpen = 4, kSlotWatch = 8, kSlotPart = 16, kSlotFirst = 32,
                  kSlotLate = 64, kSlotRects = 128;
constexpr int kGpuCopyRows = 320, kGpuParts = 8;
constexpr int kOwedEvery = 4, kTightFrames = 3;

struct GpuOwnRect {
    uint32_t id = 0;
    Rect r;
};

struct GpuLight {
    uint32_t id = 0;
    int64_t px = 0;
};

struct GpuHand {
    int64_t ns = -1;
    uint32_t seq = 0;
};

class SlotTable : SlotTail<board::kGlUpSpans> {
public:
    void open(const std::vector<int>& slot_bufs, const std::vector<uint8_t>& kinds = {});
    void assign(int slot, const SlotBuf* b, int n);
    void release(int slot);
    bool grow(int slot, const SlotBuf& b);
    int shrink(int slot, uint32_t done);
    void clear()
    {
        slots_.clear();
        stale_.clear();
        owed_.clear();
        light_.clear();
        drops_.clear();
        rects_.clear();
        owed_go_ = false;
        owed_rest_ = owed_forced_ = owed_skips_ = 0;
        wipe_clear();
    }
    void own_owe(std::vector<uint32_t> ids, std::vector<GpuLight> light)
    {
        owed_ = std::move(ids);
        light_ = std::move(light);
        owed_go_ = false;
        owed_rest_ = owed_forced_ = owed_skips_ = 0;
    }
    void own_more(const std::vector<uint32_t>& ids);
    void own_drop(std::vector<uint32_t> ids);
    bool drops_owed() const { return !drops_.empty(); }
    void own_go() { owed_go_ = true; }
    bool own_ready(uint32_t id) const;
    void own_only(uint32_t id) { only_ = id; }
    int owed_left() const { return (int)owed_.size(); }
    int owed_rest() const { return owed_rest_; }
    int owed_forced() const { return owed_forced_; }
    struct CopyTally {
        uint32_t n = 0, passes = 0, last = 0;
        int64_t px = 0;
    };
    const CopyTally& copies() const { return tally_; }
    int slots() const { return (int)slots_.size(); }
    int bufs(int slot) const { return slot < 1 || slot > (int)slots_.size() ? 0 : slots_[slot - 1].n; }
    bool bound(int slot) const { return slot >= 1 && slot <= (int)slots_.size() && slots_[slot - 1].on; }
    int cur(int slot) const { return bound(slot) ? slots_[slot - 1].cur : -1; }
    bool dirty(int slot) const { return cur(slot) >= 0 && slots_[slot - 1].b[cur(slot)].dirty; }
    int copy_left(int slot) const
    {
        if (cur(slot) < 0)
            return 0;
        const Rec& b = slots_[slot - 1].b[cur(slot)];
        if (!b.dirty || !b.by_row)
            return 0;
        if (std::find(owed_.begin(), owed_.end(), b.id) != owed_.end())
            return tight_ < kTightFrames ? b.h : 0;
        return b.prefix && b.cols > 0 ? b.rows - b.ahead : b.stale1 - b.stale0 - (b.done1 - b.done0);
    }
    int stale_rows(int slot) const
    {
        if (!bound(slot))
            return 0;
        const Slot& sl = slots_[slot - 1];
        int j = read_at(sl);
        if (j < 0 || !sl.b[j].dirty)
            return 0;
        const Rec& b = sl.b[j];
        int end = stale_end(b);
        return std::max(0, end - b.stale0) - std::max(0, std::min(end, b.done1) - b.done0);
    }
    int stale_in(int slot, Rect r) const
    {
        if (!bound(slot))
            return 0;
        const Slot& sl = slots_[slot - 1];
        int j = read_at(sl);
        if (j < 0 || !sl.b[j].dirty)
            return 0;
        const Rec& b = sl.b[j];
        auto [y0, y1] = stale_at(b, r);
        auto in = [y0 = y0, y1 = y1](int a, int e) { return std::max(0, std::min(y1, e) - std::max(y0, a)); };
        return in(b.stale0, b.stale1) - in(b.done0, b.done1);
    }
    bool sampled(int slot, uint32_t done) const;
    bool id_busy(uint32_t id, uint32_t done) const;
    bool adopt(int slot, uint32_t layer, uint32_t version, uint32_t done);
    bool write(int slot, uint32_t layer, uint32_t version, bool both, GpuWrite& w, bool band, uint32_t done,
               const SlotDamage* d = nullptr, bool cells = false, bool range = false, bool copy = false,
               int64_t room = 0);
    int target(int slot, uint32_t layer, uint32_t version, bool band, uint32_t done) const;
    void skip(int slot) { skips_ += writable(slot); }
    void wrote(int slot, Rect dirty, bool whole, int64_t bytes, const Rect* paid, GpuDefer defer, int gx = 0,
               uint32_t gnd = 0, const Rect* owe = nullptr, const GpuRows& put = {});
    void ground_of(int slot, uint32_t src, int& gx, uint32_t& gnd) const;
    void owe(int slot, uint32_t layer, uint32_t version, Rect r);
    void land();
    bool writes(int slot, uint32_t& layer, uint32_t& version) const;
    bool named(int slot) const { return bound(slot) && slots_[slot - 1].named; }
    bool pend_done(int slot, uint32_t layer, uint32_t version) const;
    bool pend_whole(int slot, uint32_t layer, uint32_t version) const;
    bool pend_held(int slot, uint32_t layer, uint32_t version) const;
    void land_pend(int slot, uint32_t layer, uint32_t version);
    void land_named(int slot);
    const uint32_t* now(int slot, int* stride, bool other, Rect* owed, uint32_t* version,
                        uint32_t* layer = nullptr, bool* whole = nullptr) const;
    bool held(int slot, uint32_t layer, uint32_t version) const;
    bool pin(int slot, uint32_t layer, uint32_t version);
    void unpin(int slot);
    bool pinned(int slot) const { return bound(slot) && slots_[slot - 1].pin >= 0; }
    bool held_src(int slot, uint32_t layer, uint32_t version) const;
    bool owed_rect(int slot, uint32_t layer, uint32_t version, Rect& out) const;
    uint32_t buf_id(int slot, int j) const;
    uint32_t buf_last(int slot, int j) const;
    bool buf_sampled(int slot, int j, uint32_t done) const;
    void flattened(int slot, int j, const GlRect& d);
    void flat(int slot, int j, uint32_t seq);
    void flat(int slot, int j, uint32_t seq, uint32_t layer, uint32_t version);
    void drop(int slot, int j);
    void ring(int slot, int j, int w, int h, bool edge = false);
    void spoil(int slot);
    bool whole(int slot, uint32_t layer) const;
    int rows(int slot, uint32_t layer, uint32_t version, int* first = nullptr) const;
    void carry(int slot, uint32_t layer, uint32_t version, bool whole, int first, int rows);
    bool resolve(GlFrameCmd& c);
    void commit(uint32_t seq, GlFrameCmd& c);
    bool rest_copy(uint32_t seq, GlFrameCmd& c, int slot = 0, uint32_t layer = 0, uint32_t version = 0,
                   bool slim = false, const Rect* rows = nullptr);
    void copy_slim(int slot) { slim_ = slot; }
    bool rest_owed() const;
    void rest_bands(bool on) { bands_ = on; }
    bool copy_owed(int slot, uint32_t layer, uint32_t version) const { return copy_at(slot, layer, version) >= 0; }
    bool edge_owed(const GlFrameCmd& c, uint32_t since, int& slot, uint32_t& layer, uint32_t& version) const;
    void ahead_open(int slot, bool on);
    void part_copy(int slot, bool on)
    {
        if (slot >= 1 && slot <= (int)slots_.size())
            kind_set(slots_[slot - 1], kSlotPart, on);
    }
    void first_copy(int slot, bool on)
    {
        if (slot >= 1 && slot <= (int)slots_.size())
            kind_set(slots_[slot - 1], kSlotAhead | kSlotPart | kSlotFirst, on);
    }
    void late_copy(int slot, bool on)
    {
        if (slot >= 1 && slot <= (int)slots_.size())
            kind_set(slots_[slot - 1], kSlotAhead | kSlotLate, on);
    }
    bool first_copies(int slot) const
    {
        return slot >= 1 && slot <= (int)slots_.size() && (slots_[slot - 1].kind & kSlotFirst);
    }
    void ahead_once(int slot, bool pane, int rows, bool unseen = false)
    {
        once_ = slot;
        once_unseen_ = unseen;
        once_pane_ = pane;
        once_rows_ = rows;
        once_stale_ = false;
    }
    void ahead_none() { ahead_once(0, false, 0); }
    void ahead_stale(int slot, int least)
    {
        ahead_once(slot, true, 0);
        once_stale_ = true;
        once_least_ = least;
    }
    void own_due(const uint16_t* slots, int n)
    {
        dues_ = std::min(n, (int)std::size(due_));
        std::copy_n(slots, dues_, due_);
    }
    void own_near(const uint16_t* slots, int n)
    {
        nears_ = 0;
        for (int i = 0; i < n && nears_ < (int)std::size(near_); i++)
            if (bound(slots[i]))
                near_[nears_++] = slots[i];
    }
    void open_rows(int rows, bool screen, GpuHand hand = {}, int64_t spare = INT64_MAX)
    {
        open_rows_ = rows;
        screen_ = screen;
        hand_ = hand;
        spare_ = spare;
    }
    void quiet(bool on, bool late)
    {
        quiet_ = on;
        quiet_late_ = late;
    }
    uint32_t commits() const { return commits_; }
    void redirty(const uint32_t* ids, size_t n);
    void rects_back(const GpuOwnRect* r, size_t n);
    bool rect_copied(int slot, Rect r) const;
    void spans(int slot, Rect dirty, const Rect* paid, int fold);
    void respan(const glproto::Span* s, size_t n);
    void missed(const glproto::Missed& m, int n, bool kept);
    void wipe_drop(uint32_t id);
    void given_clear();
    struct ShortKey {
        int key;
        uint32_t version;
    };
    const std::vector<ShortKey>& shorts() const { return shorts_; }
    std::vector<ShortKey> take_short() { return std::exchange(shorts_, {}); }
    int pitch(int slot, int w);
    void picture(int slot, int w, int h);
    void wipe(int slot);
    void ahead(const uint16_t* keys, int n, int64_t cap);
    int64_t ahead_cap(int64_t cap);
    bool ahead_owed() const;
    int64_t ahead_bytes() const;
    int64_t span_left(int slot) const;
    bool span_only(uint32_t seq);
    const glproto::Spans& tail() const;
#ifndef FD_ALSA
    bool buf(uint32_t id, uint32_t& layer, uint32_t& version) const;
#endif
    uint32_t skips() const { return skips_; }
    uint64_t upload() const { return upload_; }
    uint32_t guard_misses() const { return guard_; }

private:
    struct Rec : SlotBuf, SlotSpans<board::kGlUpSpans> {
        uint32_t last = 0, wrote_at = 0, part_at = 0;
        bool dirty = false, whole = false;
        uint32_t layer = 0, version = 0;
        int rows = 0, first = 0, gx = 0;
        uint32_t gnd = 0;
        Rect owed, wait;
        uint32_t from = 0;
        bool traced = false;
        int ahead = 0, ink = 0, cols = 0, slot = 0, stale0 = 0, stale1 = 0, done0 = 0, done1 = 0;
        static constexpr int kStaleRects = 6;
        Rect rects[kStaleRects];
        int nrects = 0;
        int pw = 0, ph = 0;
        bool prefix = false, rung = false, by_row = true;
        uint8_t kind = 0;
        int wide() const { return pw ? pw : w; }
        glproto::Span span(Rect s, uint8_t l) const
        {
            return {id, (uint16_t)s.y0, (uint16_t)s.y1, (uint16_t)s.x0, (uint16_t)s.x1, l,
                    pw ? glproto::pic_steps(pw, ph) : (uint8_t)0, (uint16_t)(pw ? oy : 0)};
        }
    };
    struct Slot {
        Rec b[2];
        uint8_t kind = 0;
        int n = 2, n0 = 2, cur = -1, writing = -1, band = -1, pend = -1, pin = -1;
        bool both = false, on = false, named = false, wrange = false, wcopy = false;
        uint32_t wlayer = 0, wversion = 0;
        Rect wbase[2], wwait[2];
        bool wspan[2] = {}, wtraced[2] = {};
        uint32_t wfrom[2] = {};
    };

    bool writable(int slot) const
    {
        return bound(slot) && (slots_[slot - 1].pend < 0 || slots_[slot - 1].named);
    }
    int pick(const Slot& sl, uint32_t layer, uint32_t version, bool both, bool band, uint32_t done, bool cells) const;
    void span_add(Rec& b, Rect r, int fold);
    void span_join(Rec& b, Rect r, uint8_t lanes);
    void span_clear(Rec& b);
    void span_emit(const GlFrameCmd& c, uint32_t seq);
    void span_undrawn(Rec* const* drawn, int nd, int64_t left, int room, uint32_t seq, int first = 0,
                      int64_t more = 0);
    void span_ring(int slot, int j);
    int wipe_take(int room, int64_t& left);
    void wipe_fit(const Rec& b);
    std::vector<ShortKey> shorts_;
    void copy_say(const char* how, uint32_t seq, const Rec& b, int y0, int y1, bool drawn = false);
    static bool rest_ok(const Slot& sl, int j, bool packed = false);
    static bool rest_band(const Slot& sl);
    static int read_at(const Slot& sl) { return sl.band >= 0 ? sl.band : sl.pend >= 0 ? sl.pend : sl.cur; }
    template <class Slots> auto rest_pick(Slots& slots, int pass) const -> decltype(&slots.front().b[0]);
    int copy_at(int slot, uint32_t layer, uint32_t version) const;
    int owed_pick() const;
    int owed_near(uint32_t seq) const;
    Rec own_made(uint32_t id, uint32_t seq);
    static void kind_set(Slot& sl, uint8_t bits, bool on);
    static int stale_end(const Rec& b) { return b.whole ? b.stale1 : std::min(b.stale1, b.rows); }
    static int copy_end(const Rec& b)
    {
        bool inks = b.whole && !(b.kind & (kSlotOpen | kSlotFirst | kSlotLate)) && b.ahead < b.ink;
        return inks ? std::min(b.rows, b.ink) : b.rows;
    }
    static void stale_add(Rec& b, int y0, int y1, int x0 = 0, int x1 = INT32_MAX);
    static void stale_join(Rec& b, Rect& in);
    static GlRect stale_rect(const Rec& b, int y0, int y1);
    static void stale_none(Rec& b);
    static void stale_cut(Rec& b, int y0, int y1);
    static void stale_close(Rec& b);
    static void stale_fit(Rec& b);
    using Parts = std::array<std::pair<int, int>, 2>;
    static Parts stale_part(const Rec& b, int y0, int y1);
    static int part_rows(const Rec& b, int y0, int y1);
    static std::pair<int, int> stale_at(const Rec& b, Rect r);
    static std::pair<int, int> stale_pass(const Rec& b, Rect r);
    template <class Meets> static Parts part_used(const Rec& b, Parts parts, const Meets& meets);
    void stale_keep(const Rec& b);
    void stale_take(Rec& b) const;
    Rec* rect_buf(uint32_t id);
    void rect_add(const Rec& b, Rect r);
    void rect_drop(uint32_t id);
    void rect_say(uint32_t seq, const Rec& b, Rect r) const;
    void rect_send(uint32_t seq, GlFrameCmd& c, Rec& b, Rect r, bool after);
    bool rect_take(uint32_t seq, GlFrameCmd& c, int rows, bool late, bool after);
    void drop_send(uint32_t seq, GlFrameCmd& c);
    bool rect_commit(uint32_t seq, GlFrameCmd& c, uint32_t draws, int used, bool busy);

    std::vector<Slot> slots_;
    std::vector<uint32_t> last_, owed_, drops_;
    std::vector<GpuLight> light_;
    std::vector<std::pair<int, int>> stale_;
    std::vector<GpuOwnRect> rects_;
    int rect_waits_ = 0;
    bool owed_go_ = false, once_pane_ = false, once_stale_ = false, word_step_ = false, bands_ = false, screen_ = false;
    bool once_unseen_ = false;
    int slim_ = 0;
    bool quiet_ = false, quiet_late_ = false;
    GpuHand hand_;
    uint32_t hand_from_ = 0;
    int64_t spare_ = INT64_MAX;
    int tight_ = 0;
    int owed_rest_ = 0, owed_forced_ = 0, owed_skips_ = 0;
    Rec* used_[kGlMaxDraws][kGlSrcs] = {};
    uint32_t skips_ = 0, guard_ = 0, commits_ = 0;
    uint64_t upload_ = 0;
    uint32_t only_ = 0;
    int copy_lines_ = 0, open_rows_ = board::kGlOwnAhead, once_ = 0, once_rows_ = 0, once_least_ = 0;
    uint16_t due_[4] = {}, near_[8] = {};
    int dues_ = 0, nears_ = 0, whole_lines_ = 0;
    CopyTally tally_;
};

enum class GpuLand { Wait, Shown, Gone };

}
