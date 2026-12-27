#pragma once
#include <algorithm>
#include <climits>
#include <cstdint>
#include <memory>
#include <type_traits>
#include <vector>

#include "../board/board.h"
#include "../core/fx.h"
#include "../core/memledger.h"
#include "pagealloc.h"
#include "pixel.h"

namespace fd {

constexpr int kPortraitW = board::kScreenW;
constexpr int kPortraitH = board::kScreenH;
constexpr int kMaxDim = std::max(kPortraitW, kPortraitH);
constexpr int kMemW = kPortraitH;
constexpr int kMemH = kPortraitW;

struct Rect {
    int x0 = 0, y0 = 0, x1 = 0, y1 = 0;

    bool empty() const { return x0 >= x1 || y0 >= y1; }
    Rect unite(const Rect& o) const;
    Rect intersect(const Rect& o) const;
    Rect grow(int d) const { return {x0 - d, y0 - d, x1 + d, y1 + d}; }
};

inline bool same_rect(Rect a, Rect b) { return a.x0 == b.x0 && a.y0 == b.y0 && a.x1 == b.x1 && a.y1 == b.y1; }
int row_merge(const Rect* in, int n, Rect* out, int cap);

constexpr Rect kScreen{0, 0, kPortraitW, kPortraitH};

struct Zoom {
    fx s = kOne;
    int x64 = 0, y64 = 0;

    bool on() const { return s != kOne; }
    int x(int v64) const { return x64 + (int)(((int64_t)(v64 - x64) * s) >> kFxBits); }
    int y(int v64) const { return y64 + (int)(((int64_t)(v64 - y64) * s) >> kFxBits); }
    int px_x(int v) const { return (x(v * 64) + 32) >> 6; }
    int px_y(int v) const { return (y(v * 64) + 32) >> 6; }
    Rect rect(Rect r) const { return on() ? Rect{px_x(r.x0), px_y(r.y0), px_x(r.x1), px_y(r.y1)} : r; }
};

struct Rect64 {
    int x0 = 0, y0 = 0, x1 = 0, y1 = 0;

    static Rect64 of(Rect r, const Zoom& z) { return {z.x(r.x0 * 64), z.y(r.y0 * 64), z.x(r.x1 * 64), z.y(r.y1 * 64)}; }
    Rect outer() const { return {x0 >> 6, y0 >> 6, (x1 + 63) >> 6, (y1 + 63) >> 6}; }
};

template <class F> struct SurfaceT<F, Rot> {
    using T = typename F::T;
    T* px = nullptr;
    int stride = kPortraitH;
    int w = kPortraitW, h = kPortraitH;
    int x0 = 0, y0 = 0;

    Rect rect() const { return {x0, y0, x0 + w, y0 + h}; }
    T* mem_row(int r) const { return px + (size_t)r * stride; }
    Rect mem_rect(Rect p) const
    {
        p = p.intersect(rect());
        if (p.empty())
            return {};
        return {p.y0 - y0, w - (p.x1 - x0), p.y1 - y0, w - (p.x0 - x0)};
    }
    size_t index(int x, int y) const { return (size_t)(w - 1 - (x - x0)) * stride + (size_t)(y - y0); }
    size_t row_at(int y) const { return (size_t)(y - y0); }
    size_t col_at(int x) const { return (size_t)(w - 1 - (x - x0)) * stride; }
    T& at(int x, int y) const { return px[index(x, y)]; }
};

template <class F> struct SurfaceT<F, Rows> {
    using T = typename F::T;
    T* px = nullptr;
    int stride = kPortraitW;
    int w = kPortraitW, h = kPortraitH;
    int x0 = 0, y0 = 0;

    Rect rect() const { return {x0, y0, x0 + w, y0 + h}; }
    T* row(int y) const { return px + (size_t)(y - y0) * stride; }
    size_t index(int x, int y) const { return (size_t)(y - y0) * stride + (size_t)(x - x0); }
    size_t row_at(int y) const { return (size_t)(y - y0) * stride; }
    size_t col_at(int x) const { return (size_t)(x - x0); }
    T& at(int x, int y) const { return px[index(x, y)]; }
    SurfaceT view(Rect r) const { return {px + index(r.x0, r.y0), stride, r.x1 - r.x0, r.y1 - r.y0, 0, 0}; }
};

template <class F, class L> struct BufferT {
    using T = typename F::T;
    int w = kPortraitW, h = kPortraitH;
    std::vector<T> pix;

    BufferT() : pix((size_t)w * h) {}
    BufferT(int width, int height) : w(width), h(height), pix((size_t)width * height) {}
    size_t held_bytes() const { return mem::block(pix.capacity() * sizeof(T)); }
    SurfaceT<F, L> surface()
    {
        if constexpr (std::is_same_v<L, Rot>)
            return {pix.data(), h, w, h};
        else
            return {pix.data(), w, w, h};
    }
};

template <class F, class L> struct LayerT {
    BufferT<F, L> buf;
    std::vector<uint8_t> mask;

    LayerT() : mask(buf.pix.size()) {}
    LayerT(int width, int height) : buf(width, height), mask(buf.pix.size()) {}
    size_t held_bytes() const { return buf.held_bytes() + mem::block(mask.capacity()); }
    SurfaceT<F, L> surface() { return buf.surface(); }
};

template <class T> using ImageAlloc = std::conditional_t<board::kMem.ledger, PageAlloc<T>, std::allocator<T>>;

template <class F, class L> struct ImageT {
    using T = typename F::T;
    int w = 0, h = 0;
    uint32_t id = 0;
    std::vector<T, ImageAlloc<T>> mem;

    size_t index(int x, int y) const { return L::index(w, h, x, y); }
    T at(int x, int y) const { return mem[index(x, y)]; }
    static ImageT from_portrait(const uint32_t* rgb, int w, int h);
};

template <class F, class L> struct SpanTileT {
    using T = typename F::T;
    int w = 0, h = 0;
    std::vector<uint32_t> at;
    std::vector<uint16_t> x0, x1;
    std::vector<T, ImageAlloc<T>> mem;
    std::vector<uint8_t> cov;

    size_t bytes() const
    {
        return at.size() * sizeof(uint32_t) + (x0.size() + x1.size()) * sizeof(uint16_t) + mem.size() * sizeof(T) +
               cov.size();
    }
};

template <class T> struct ArtKeep {
    uint32_t key = 0, pend = 0;
    int w = 0, h = 0, ox = 0, oy = 0, dw = 0, dh = 0;
    int ow = 0, oh = 0, x0 = 0, y0 = 0, marked = 0, writes = 0;
    std::vector<T> rgb;
    std::vector<uint8_t> cov, marks;
    bool rows = false;
};

enum class InkRole : uint8_t { Plane, Sub, Tile, Row, Own, Stray };

#if defined(FD_RESCUE) || defined(FD_BOARD_PBREC)
constexpr bool kPageParts = false;
#else
constexpr bool kPageParts = true;
#endif

enum PagePart : uint8_t {
    kPgRest,
    kPgChrome,
    kPgTitle,
    kPgRing,
    kPgNumber,
    kPgTrail,
    kPgSub,
    kPgTile,
    kPgStatus,
    kPgScroll,
    kPgNav,
    kPgWhole,
    kPgParts
};

constexpr int kLineTop = INT_MIN;

constexpr int tile_line(Rect t) { return t.y0 * kPortraitW + t.x0; }

constexpr uint32_t kAnyPart = ~0u;

constexpr uint32_t part_bit(int part) { return part >= 0 && part < 32 ? 1u << part : 0u; }

struct InkRec {
    Rect box;
    InkRole role = InkRole::Stray;
    uint8_t part = 0;
    int line = 0;

    bool same(const InkRec& o) const { return role == o.role && part == o.part && line == o.line; }
};

struct InkRecs {
    std::vector<InkRec> v;
    uint32_t gen = 0;

    void clear(Rect r);
    void add(Rect box, const InkRec& k);
};

struct InkTint {
    Rect r;
    uint32_t rgb = 0;
    bool fill = false;
};

struct InkArt {
    const void* img = nullptr;
    uint32_t id = 0;
    Rect r;
};

struct InkTints {
    uint32_t ink = 0xFFFFFF, ground = 0;
    std::vector<InkTint> v;
    std::vector<InkArt> arts;

    bool solid(Rect r, uint32_t rgb);
    void tint(Rect r, uint32_t rgb);
};

template <class F, class L> class CanvasT {
public:
    using T = typename F::T;
    using S = SurfaceT<F, L>;

    CanvasT() = default;
    explicit CanvasT(S s, uint8_t* mask = nullptr) : s_(s), mask_(mask), bound_(s.rect()), clip_(s.rect()) {}
    explicit CanvasT(LayerT<F, L>& l) : CanvasT(l.surface(), l.mask.data()) {}

    S surface() const { return s_; }
    uint8_t* mask() const { return mask_; }
    void set_clip(Rect r) { clip_ = r.intersect(bound_); }
    Rect clip() const { return clip_; }
    void set_bound(Rect r)
    {
        bound_ = r.intersect(s_.rect());
        clip_ = clip_.intersect(bound_);
    }
    Rect bound() const { return bound_; }
    void set_keyed(bool on, uint32_t ground = tok::key_layer)
    {
        keyed_ = on;
        key_ground_ = ground;
    }
    bool keyed() const { return keyed_; }
    uint32_t key_ground() const { return key_ground_; }
    void set_bare(bool on) { bare_ = on; }
    bool bare() const { return bare_; }
    void set_recs(InkRecs* r) { recs_ = r; }
    InkRecs* recs() const { return recs_; }
    void set_rec(InkRole role, int part, int line = 0)
    {
        rec_ = {{}, role, (uint8_t)part, line};
        rec_on_ = true;
    }
    void end_rec() { rec_on_ = false; }
    struct RecState {
        InkRec rec;
        bool on = false;
    };
    RecState rec_state() const { return {rec_, rec_on_}; }
    void set_rec_state(const RecState& s)
    {
        rec_ = s.rec;
        rec_on_ = s.on;
    }
    void set_only(InkRole role, uint32_t parts)
    {
        only_ = (int)role;
        only_parts_ = parts;
    }
    void set_only(InkRole role, int part) = delete;
    void end_only() { only_ = -1; }
    bool recording() const { return recs_ || only_ >= 0; }
    void set_ink(InkTints* t) { tints_ = t; }
    InkTints* ink() const { return tints_; }

    void fill(Rect r, uint32_t rgb);
    void ground(Rect r, uint32_t rgb);
    void blend(Rect r, uint32_t rgb, int a256);
    void vgradient(Rect r, uint32_t base, uint32_t over, int a_top, int a_bottom, int y_top, int y_bottom);
    void blit(const ImageT<F, L>& img, int x, int y, int a256 = 256);
    void blit_cov(const ImageT<F, L>& img, const uint8_t* cov, int x, int y, int a256);
    void blit_edges(const ImageT<F, L>& img, const uint8_t* edge, bool rows, int x, int y, int a256);
    void blit_spans(const SpanTileT<F, L>& t, int x, int y, int a256);
    void coverage(const uint8_t* cov, int w, int h, int x, int y, uint32_t rgb, int a256,
                  const uint32_t* aa_of = nullptr);
    void spans(const uint8_t* rows, int h, int x, int y, uint32_t rgb, int a256);
    void coverage_turn(const uint8_t* cov, int w, int h, int x, int y, uint32_t rgb, int a256);
    void fill_aa(Rect64 r, uint32_t rgb, int a256);
    void frame_aa(Rect64 outer, Rect64 inner, uint32_t rgb, int a256);
    void blit_bilinear(const ImageT<F, L>& img, Rect64 r, int a256, ArtKeep<T>* keep = nullptr, uint32_t key = 0);

private:
    void paint(Rect r, uint32_t rgb, uint8_t m);
    bool inks(Rect r) { return !recording() || take(r); }
    bool take(Rect r);
    void cover(size_t i, int a256)
    {
        if (mask_)
            mask_[i] = cover8(mask_[i], a256);
    }
    template <class Fn> void glyph_mask(int a256, Fn&& fn)
    {
        if (a256 >= 256)
            fn([this](size_t i, int aa) {
                if (mask_)
                    mask_[i] = union8(mask_[i], (uint8_t)(std::min(aa, 256) - 1));
            });
        else
            fn([this](size_t i, int aa) { cover(i, aa); });
    }

    S s_;
    uint8_t* mask_ = nullptr;
    Rect bound_ = kScreen;
    Rect clip_ = kScreen;
    bool keyed_ = false, bare_ = false;
    uint32_t key_ground_ = tok::key_layer;
    InkRecs* recs_ = nullptr;
    InkRec rec_;
    bool rec_on_ = false;
    int only_ = -1;
    uint32_t only_parts_ = 0;
    InkTints* tints_ = nullptr;
};

template <class F, class L>
void tile_into(const ImageT<F, L>& src, int w, int h, int angle, ImageT<F, L>& out, std::vector<uint8_t>& cov,
               fx sx = 0, fx sy = 0, bool edges = false);
template <class F, class L>
void area_into(const ImageT<F, L>& src, int w, int h, ImageT<F, L>& out, std::vector<uint8_t>& cov, fx sx = 0,
               fx sy = 0, bool edges = false);
constexpr int kCutTile = 0, kCutArea = 1, kCutBoxArea = 2, kCutBoxUp = 3, kCutBoxTurn = 4;
int cut_form(int side, int w, int h, int angle, bool slot);
uint32_t cut_src(int side, int w, int h, int angle, bool slot, int phases);
template <class F, class L>
const ImageT<F, L>& cut_box(const ImageT<F, L>& src, int form, int w, int h, ImageT<F, L>& box);
template <class F, class L>
void cut_phase(const ImageT<F, L>& from, int form, int w, int h, int angle, fx sx, fx sy, ImageT<F, L>& tile,
               std::vector<uint8_t>& cover);
template <class F, class L>
void pack_spans(const ImageT<F, L>& img, const std::vector<uint8_t>& cov, SpanTileT<F, L>& out);

struct Ink {
    Canvas* c;
    Canvas::RecState was;

    Ink(Canvas& k, InkRole r, int part, int line = 0) : c(k.recording() ? &k : nullptr)
    {
        if (!c)
            return;
        was = c->rec_state();
        c->set_rec(r, part, line);
    }
    ~Ink()
    {
        if (c)
            c->set_rec_state(was);
    }
    Ink(const Ink&) = delete;
    Ink& operator=(const Ink&) = delete;
};

struct NoInk {
    NoInk(Canvas&, InkRole, int, int = 0) {}
    ~NoInk() {}
};

using PageInk = std::conditional_t<kPageParts, Ink, NoInk>;

Rect mem_rect(Rect portrait);

}
