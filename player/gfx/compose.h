#pragma once
#include <algorithm>
#include <cstring>
#include <vector>

#include "../core/fx.h"
#include "canvas.h"
#include "warp.h"

namespace fd {

inline int tone_level(int c, int gain, int lift) { return std::clamp(((c * gain + 128) >> 8) + lift, 0, 255); }
inline int tone_post(int c, int a, int to) { return a ? (c * (256 - a) + to * a + 128) >> 8 : c; }

template <class F> struct ToneT;
template <> struct ToneT<R565> {
    uint16_t rg[2048], b[32];
    void build(int gain, int lift, int pa = 0, int pv = 0)
    {
        uint16_t r[32], g[64];
        for (int v = 0; v < 32; v++) {
            int o = tone_post(tone_level(v << 3 | v >> 2, gain, lift), pa, pv);
            r[v] = kPack565.r[o];
            b[v] = kPack565.b[o];
        }
        for (int v = 0; v < 64; v++)
            g[v] = kPack565.g[tone_post(tone_level(v << 2 | v >> 4, gain, lift), pa, pv)];
        for (int i = 0; i < 2048; i++)
            rg[i] = (uint16_t)(r[i >> 6] | g[i & 63]);
    }
    uint16_t operator()(uint16_t p) const { return (uint16_t)(rg[p >> 5] | b[p & 31]); }
};
template <> struct ToneT<X888> {
    uint8_t c[256];
    int gain = 256, lift = 0;
    bool affine = true;
    void build(int g, int l, int pa = 0, int pv = 0)
    {
        gain = g;
        lift = l;
        affine = !pa;
        for (int v = 0; v < 256; v++)
            c[v] = (uint8_t)tone_post(tone_level(v, gain, lift), pa, pv);
    }
    uint32_t operator()(uint32_t p) const
    {
        return (p & 0xFF000000u) | (uint32_t)c[p >> 16 & 255] << 16 | (uint32_t)c[p >> 8 & 255] << 8 | c[p & 255];
    }
};
using Tone = ToneT<LiveF>;

template <class F, class L> struct FlatRowsT;
template <class F = LiveF, class L = LiveL> struct PageShift {
    const SurfaceT<F, L>* ground = nullptr;
    int y0 = 0, y1 = 0, dy = 0;
};
template <class F = LiveF, class L = LiveL>
void scrim(const SurfaceT<F, L>& page, const SurfaceT<F, L>& dst, uint32_t color, int a256, bool motion = false);
template <class F = LiveF, class L = LiveL>
void scrim(const SurfaceT<F, L>& page, const SurfaceT<F, L>& dst, Rect portrait, uint32_t color,
           int a256, bool motion = false, const FlatRowsT<F, L>* flat = nullptr, bool five = false);
template <class F = LiveF, class L = LiveL>
void blend_shifted(const SurfaceT<F, L>& layer, const SurfaceT<F, L>& dst, Rect portrait, int dy, int a256,
                   bool motion = false);
template <class F = LiveF, class L = LiveL>
void scrim_shifted(const SurfaceT<F, L>& page, const SurfaceT<F, L>& layer, const SurfaceT<F, L>& dst, uint32_t color,
                   int scrim_a256, Rect portrait, int dy, int a256, bool motion = false,
                   const PageShift<F, L>& shift = {});
template <class F = LiveF, class L = LiveL>
void coverage_scaled(const SurfaceT<F, L>& layer, const SurfaceT<F, L>& dst, Rect portrait, fx scale, int cx, int cy,
                     uint32_t color, int a256, bool motion = false);
template <class F = LiveF, class L = LiveL>
void coverage_scaled(const SurfaceT<F, L>& layer, const uint8_t* mask, const SurfaceT<F, L>& dst, Rect portrait,
                     fx scale, int cx, int cy, uint32_t color, int a256, bool motion = false);
struct HomographyFx {
    int64_t m[9];
};
constexpr int kHomShift = 5, kHomSpan = 1 << kHomShift;
constexpr int64_t kHomBend = kOne * 7 / 100;
bool homography_fx(const double* inv, HomographyFx& out);
constexpr double kSmoothShear = 0.15, kSmoothMin = 0.45, kSmoothMax = 1.000001;
constexpr int kAreaTaps = 4, kAreaRun = 32;
constexpr double kAreaFrom = 1 + 1.0 / 1024;
bool affine_smooth(const double* h, bool area = false);
int homography_span(const HomographyFx& h, int y, int x0, int n, int* u, int* v);
template <class F = LiveF, class L = LiveL>
void coverage_homography(const SurfaceT<F, L>& layer, const uint8_t* mask, const SurfaceT<F, L>& dst, Rect src,
                         const double* h, uint32_t color, int a256, bool nearest = false, bool motion = false);
template <class F = LiveF, class L = LiveL>
void coverage_homography(const SurfaceT<F, L>& layer, const uint8_t* mask, const SurfaceT<F, L>& dst, Rect src,
                         Rect clip, const double* h, uint32_t color, int a256, bool nearest, bool motion);
template <class F = LiveF, class L = LiveL>
void image_homography(const ImageT<F, L>& img, Rect at, const SurfaceT<F, L>& dst, Rect clip, const double* h,
                      bool nearest);
template <class F = LiveF, class L = LiveL>
void image_homography(const SurfaceT<F, L>& layer, Rect src, const SurfaceT<F, L>& dst, Rect clip, const double* h,
                      bool nearest);
void scale_taps(int* out, int n, fx t, fx scale);
Rect linear_span(Rect src, Rect clip, fx scale, fx tx, fx ty);
constexpr int kFlatRun = 8;
constexpr bool kSplitLanes = UINTPTR_MAX == UINT32_MAX || board::kFbRotated;
template <class F = LiveF, class L = LiveL> struct InkRowsT {
    using T = typename F::T;
    using W = std::conditional_t<std::is_same_v<T, uint16_t> || kSplitLanes, uint32_t, uint64_t>;
    using Self = InkRowsT;
    struct Run {
        uint16_t x0 = 0, x1 = 0;
        uint8_t m = 0;
        T v = 0;
        uint32_t at = 0;
        bool gray() const { return !m && v; }
    };
    const T* px = nullptr;
    const uint8_t* mask = nullptr;
    int w = 0, h = 0, stride = 0;
    T key = 0;
    uint32_t gen = 0;
    std::vector<int> first;
    std::vector<uint16_t> count;
    std::vector<Run> runs;
    std::vector<W> sp;

    bool same(const SurfaceT<F, L>& s, const uint8_t* m, uint32_t k) const
    {
        return px == s.px && mask == m && w == s.w && h == s.h && stride == s.stride && key == F::pack(k);
    }
    bool matches(const SurfaceT<F, L>& s, const uint8_t* m, uint32_t k, uint32_t g) const
    {
        return same(s, m, k) && gen == g;
    }
    bool row(int j, const Run*& r, int& n) const
    {
        if (j < 0 || j >= h || first[(size_t)j] < 0)
            return false;
        r = runs.data() + first[(size_t)j];
        n = count[(size_t)j];
        return true;
    }
    size_t bytes() const
    {
        return first.capacity() * sizeof(int) + count.capacity() * sizeof(uint16_t) + runs.capacity() * sizeof(Run) +
               sp.capacity() * sizeof(W);
    }
    void clear()
    {
        px = nullptr;
        std::vector<int>().swap(first);
        std::vector<uint16_t>().swap(count);
        std::vector<Run>().swap(runs);
        std::vector<W>().swap(sp);
    }
};
using InkRows = InkRowsT<>;
template <class F = LiveF, class L = LiveL>
void ink_rows_build(InkRowsT<F, L>& t, const SurfaceT<F, L>& layer, const uint8_t* mask, uint32_t key, uint32_t gen,
                    int y0, int y1);
template <class F = LiveF, class L = LiveL> struct FlatRowsT {
    using T = typename F::T;
    struct Run {
        uint16_t x0 = 0, x1 = 0;
        T v = 0;
    };
    const T* px = nullptr;
    int w = 0, h = 0, stride = 0;
    uint32_t gen = 0;
    std::vector<uint32_t> at;
    std::vector<Run> runs;

    bool matches(const SurfaceT<F, L>& s) const { return px == s.px && w == s.w && h == s.h && stride == s.stride; }
    size_t bytes() const { return at.capacity() * sizeof(uint32_t) + runs.capacity() * sizeof(Run); }
    void clear()
    {
        px = nullptr;
        std::vector<uint32_t>().swap(at);
        std::vector<Run>().swap(runs);
    }
};
template <class F = LiveF, class L = LiveL>
void flat_rows_build(FlatRowsT<F, L>& t, const SurfaceT<F, L>& s, uint32_t gen);
struct LinearScratch {
    struct Cols {
        fx scale = 0, t = 0;
        int c0 = 0, c1 = 0, s0 = 0, s1 = 0, xa = 0, xb = 0;

        bool same(const Cols& o) const
        {
            return scale == o.scale && t == o.t && c0 == o.c0 && c1 == o.c1 && s0 == o.s0 && s1 == o.s1;
        }
    };
    Cols kept;
    std::vector<int> cols, rows;
    std::vector<uint64_t> h[2];
    std::vector<uint16_t> m;
    std::vector<uint32_t> s[2], v, q, taps;
    std::vector<uint64_t> v64, q64;
    std::vector<int> at, runs[2], join, quads, segs;
    bool inline_band = true;

    size_t bytes() const;
};
template <class F = LiveF, class L = LiveL>
void blend_scaled_linear(const SurfaceT<F, L>& layer, const uint8_t* mask, Rect src, const SurfaceT<F, L>& dst,
                         Rect clip, fx scale, fx tx, fx ty, uint32_t ground, bool keyed, int a256, LinearScratch& sc,
                         const typename InkRowsT<F, L>::Self* ink = nullptr, const typename F::T* under = nullptr,
                         const uint8_t* fill = nullptr);
template <class F = LiveF, class L = LiveL> struct RowSet {
    SurfaceT<F, L> s;
    const uint8_t* mask = nullptr;
    const InkRowsT<F, L>* ink = nullptr;
    uint32_t key = 0;
    int a = 256;
    const int* map_x = nullptr;
    const int* map_y = nullptr;
    const Rect* src = nullptr;
    int n = 0;
    uint32_t gen = 0;
};
template <class F = LiveF, class L = LiveL>
bool fuse_rows(const RowSet<F, L>& under, const RowSet<F, L>& over, const SurfaceT<F, L>& dst, Rect clip,
               const typename F::T* ground, LinearScratch& sc);
template <class F = LiveF, class L = LiveL> struct GroundRunT {
    SurfaceT<F, L> s[2]{};
    int a[2] = {0, 0};
    int n = 0;
    uint32_t key, ground;
    bool bound = false, keyed, five = false;
    const FlatRowsT<F, L>* flat = nullptr;

    GroundRunT(uint32_t k, uint32_t g, bool kd) : key(k), ground(g), keyed(kd) {}
};
struct InkGroups;
constexpr int kGroundLanes = 8;
constexpr int ground_lane_ints(int w) { return w + 1 + 5 * ((w + 3) / 4 + 2); }
template <class F = LiveF, class L = LiveL> struct GroundBandT {
    SurfaceT<F, L> s{};
    const uint8_t* mask = nullptr;
    Rect src, clip;
    const int* map_x = nullptr;
    const int* map_y = nullptr;
    InkGroups* groups = nullptr;
    int* scratch = nullptr;
    uint32_t key = 0, base = 0;
    int a = 0;
};
struct GroundRunCount {
    uint32_t mixed = 0, joined = 0, key = 0;
};
template <class F = LiveF, class L = LiveL>
GroundRunCount ground_run(const SurfaceT<F, L>& dst, Rect clip, const GroundRunT<F, L>& g,
                          const GroundBandT<F, L>* bands = nullptr, int nb = 0);
struct InkGroups {
    const void* px = nullptr;
    const uint8_t* mask = nullptr;
    int w = 0, h = 0, stride = 0, words = 0;
    uint32_t gen = 0, seen = 0;
    std::vector<uint32_t> bits;
    std::vector<uint8_t> built;

    bool same(const void* p, const uint8_t* m, int lw, int lh, int ls) const
    {
        return px == p && mask == m && w == lw && h == lh && stride == ls;
    }
    const uint32_t* ink(int j) const { return bits.data() + (size_t)j * 2 * (size_t)words; }
    const uint32_t* solid(int j) const { return ink(j) + words; }
    size_t bytes() const { return bits.capacity() * sizeof(uint32_t) + built.capacity(); }
};
void ink_groups_row(InkGroups& g, int j);
struct MapsTally {
    uint32_t rows = 0, inked = 0, solid = 0, mixed = 0, skipped = 0, repeat = 0, builds = 0;
};
struct MapsForms {
    InkGroups* groups = nullptr;
    MapsTally* tally = nullptr;
    uint32_t base = 0;
    bool repeat = false, faint = false, based = false;
};
template <class F = LiveF, class L = LiveL>
void blend_scaled_maps(const SurfaceT<F, L>& layer, const uint8_t* mask, Rect src, const SurfaceT<F, L>& dst, Rect clip,
                       const int* map_x, const int* map_y, uint32_t ground, int a256, bool motion = false,
                       const MapsForms* forms = nullptr);
template <class F = LiveF, class L = LiveL>
void coverage_rect(const SurfaceT<F, L>& layer, const uint8_t* mask, Rect src, const SurfaceT<F, L>& dst, Rect clip,
                   fx scale, fx tx, fx ty, uint32_t color, int a256, bool motion = false, bool dither = false);
template <class F = LiveF, class L = LiveL>
void copy_scaled_toward(const SurfaceT<F, L>& layer, Rect src, const SurfaceT<F, L>& dst, Rect clip, fx scale, fx tx,
                        fx ty, uint32_t toward, int a256, const ToneT<F>* tone = nullptr);
template <class F = LiveF, class L = LiveL>
void copy_affine_toward(const SurfaceT<F, L>& layer, Rect src, const SurfaceT<F, L>& dst, Rect clip, const double* h,
                        uint32_t toward, int a256, const ToneT<F>* tone = nullptr);
template <class F> inline constexpr bool kRowBlend = std::is_same_v<F, R565> || board::kMvMixRows > 0;
struct CoverRuns {
    std::vector<uint32_t> at;
    std::vector<uint16_t> x;
    int w = 0, stride = 0;

    size_t bytes() const { return at.capacity() * sizeof(uint32_t) + x.capacity() * sizeof(uint16_t); }
};
void cover_runs_build(CoverRuns& r, const uint8_t* mask, int w, int h, int stride);
template <class F = LiveF, class L = LiveL> struct CoverRowsT {
    using T = typename F::T;
    struct Op {
        const ToneT<F>* tone = nullptr;
        SurfaceT<F, L> s{};
        const uint8_t* mask = nullptr;
        const CoverRuns* runs = nullptr;
        int xa = 0, xb = 0, ya = 0, yb = 0, last = -1, a = 0, ax = 0, quads = 0, ring = 0, form = 0, mx = 0, my = 0;
        int32_t hx = 0, hy = 0;
        size_t sx = 0, sy = 0, tab = 0, inv = 0, span = 0, nspan = 0, keep = 0, fine = 0, line = 0, lane = 0, lane2 = 0,
               tag = 0, ut = 0, xw = 0, yw = 0;
        T v = 0;
        bool copy = false, motion = false, hold = false, dither = false, mix = false, smooth = false, fill = false,
             hom = false, affine = false, near = false, over = false, gather = false, take = false, put = false,
             soft = false, grid = false, blend = false, flat = false, half = false, merged = false;
        int first = 0, share = 0, weigh = -1;
        Rect at;
        HomographyFx hf{};
        double back[6] = {};
        double ka = 0, kb = 0, kc = 0;
        int64_t du = 0, dv = 0, dk = 0;
        uint32_t rd = 0;
        int next_y = -1, next_a = 0, next_b = 0;
        int64_t next_u = 0, next_v = 0;
        bool next_ok = false;
    };
    struct Pose {
        const T* px = nullptr;
        int w = 0, h = 0, stride = 0, xa = 0, xb = 0, ya = 0, yb = 0;
        uint32_t gen = 0;
        fx scale = 0, tx = 0, ty = 0;
        double back[6] = {};
        bool affine = false, area = false;
        Rect src, r;
    };
    struct Kept {
        Pose last, made, held;
        int kind = 0, wr = 0, ring = 0;
        std::vector<uint32_t> px;
        std::vector<int> at;
        std::vector<T> out;
        std::vector<uint8_t> done;
    };
    struct Blend {
        SurfaceT<F, L> level{}, under{};
        const ToneT<F>* tone = nullptr;
        fx scale = 0, tx = 0, ty = 0;
        uint32_t wp = 0, wb = 0, k[3] = {};
        T veil = 0;
        int veil_a = 0, from = 0, done = 0, rows_held = 0, tag[2] = {-1, -1}, lo[2] = {}, hi[2] = {};
        std::vector<T> px;
        std::vector<uint32_t> rows;
    };
    SurfaceT<F, L> dst{};
    Rect r;
    Blend blend;
    std::vector<Op> ops;
    std::vector<int> taps, spans, tags;
    std::vector<int16_t> tabs;
    std::vector<uint8_t> lanes;
    std::vector<T> row, held, tmp;
    std::vector<int> fine, hu, hv, area;
    std::vector<uint32_t> lines;
    std::vector<const uint32_t*> ln;
    std::vector<int64_t> us;
    Kept kept;
    bool keep = false, out_only = false, exact = false;

    size_t bytes() const
    {
        return ops.capacity() * sizeof(Op) +
               (taps.capacity() + spans.capacity() + tags.capacity() + fine.capacity() + hu.capacity() +
                hv.capacity() + area.capacity() + kept.at.capacity()) *
                   sizeof(int) +
               tabs.capacity() * sizeof(int16_t) + lanes.capacity() + kept.done.capacity() +
               (row.capacity() + held.capacity() + tmp.capacity() + kept.out.capacity()) * sizeof(T) +
               (lines.capacity() + kept.px.capacity()) * sizeof(uint32_t) + ln.capacity() * sizeof(const uint32_t*) +
               us.capacity() * sizeof(int64_t) + blend.px.capacity() * sizeof(T) +
               blend.rows.capacity() * sizeof(uint32_t);
    }
    void drop()
    {
        std::vector<T>().swap(blend.px);
        std::vector<uint32_t>().swap(blend.rows);
        std::vector<int>().swap(tags);
        std::vector<int>().swap(fine);
        std::vector<int>().swap(area);
        std::vector<uint32_t>().swap(lines);
        std::vector<const uint32_t*>().swap(ln);
        std::vector<int64_t>().swap(us);
        kept = Kept{};
    }
};
using CoverRows = CoverRowsT<>;
template <class F = LiveF, class L = LiveL>
void cover_rows_begin(CoverRowsT<F, L>& c, const SurfaceT<F, L>& dst, Rect clip);
template <class F = LiveF, class L = LiveL>
void cover_rows_copy(CoverRowsT<F, L>& c, const SurfaceT<F, L>& layer, Rect src, Rect clip, fx scale, fx tx, fx ty,
                     uint32_t toward = 0, int a256 = 256, const ToneT<F>* tone = nullptr,
                     bool smooth = false, uint32_t gen = 0, bool area = false);
template <class F = LiveF, class L = LiveL>
void cover_rows_add(CoverRowsT<F, L>& c, const SurfaceT<F, L>& layer, const uint8_t* mask, Rect src, Rect clip,
                    fx scale, fx tx, fx ty, uint32_t color, int a256, bool motion, const CoverRuns* runs = nullptr,
                    bool dither = false, bool smooth = false);
template <class F = LiveF, class L = LiveL>
void cover_rows_mix(CoverRowsT<F, L>& c, const SurfaceT<F, L>& layer, Rect src, Rect clip, fx scale, fx tx, fx ty,
                    int a256, bool smooth, const ToneT<F>* tone = nullptr, bool area = false);
template <class F = LiveF, class L = LiveL>
void cover_rows_fill(CoverRowsT<F, L>& c, Rect r, uint32_t rgb, int a256);
template <class F = LiveF, class L = LiveL>
void cover_rows_affine(CoverRowsT<F, L>& c, const SurfaceT<F, L>& layer, Rect src, Rect clip, const double* h,
                       uint32_t toward, int a256, const ToneT<F>* tone = nullptr, bool smooth = false,
                       uint32_t gen = 0, bool area = false, bool grid = false);
template <class F = LiveF, class L = LiveL>
bool cover_rows_blend(CoverRowsT<F, L>& c, const SurfaceT<F, L>& level, const double* h, int a256, uint32_t veil = 0,
                      int veil_a256 = 0);
template <class F = LiveF, class L = LiveL>
void cover_rows_hom(CoverRowsT<F, L>& c, const SurfaceT<F, L>& layer, Rect src, Rect clip, const double* h, int a256,
                    bool nearest, const ToneT<F>* tone = nullptr);
template <class F = LiveF, class L = LiveL>
void cover_rows_over(CoverRowsT<F, L>& c, const SurfaceT<F, L>& layer, Rect src, Rect clip, const double* h, int a256,
                     const ToneT<F>* tone = nullptr, bool smooth = false, bool area = false, bool grid = false);
template <class F = LiveF, class L = LiveL>
void mix_homography(CoverRowsT<F, L>& c, const SurfaceT<F, L>& layer, Rect src, const SurfaceT<F, L>& dst, Rect clip,
                    const double* h, int a256, bool nearest, const ToneT<F>* tone = nullptr, bool area = false,
                    bool grid = false);
template <class F = LiveF, class L = LiveL>
void mix_scaled_rect(CoverRowsT<F, L>& c, const SurfaceT<F, L>& layer, Rect src, const SurfaceT<F, L>& dst, Rect clip,
                     fx scale, fx tx, fx ty, int a256, bool smooth, const ToneT<F>* tone = nullptr,
                     bool area = false);
template <class F = LiveF, class L = LiveL>
void coverage_smooth_rect(CoverRowsT<F, L>& c, const SurfaceT<F, L>& layer, const uint8_t* mask, Rect src,
                          const SurfaceT<F, L>& dst, Rect clip, fx scale, fx tx, fx ty, uint32_t color, int a256,
                          bool motion, bool dither);
template <class F = LiveF, class L = LiveL> typename F::T* cover_rows_draw(CoverRowsT<F, L>& c, int y);
template <class F = LiveF, class L = LiveL> void cover_rows_put(CoverRowsT<F, L>& c, int y);
template <class F = LiveF, class L = LiveL> void cover_rows_run(CoverRowsT<F, L>& c);
template <class F = LiveF, class L = LiveL>
void blend_scaled(const SurfaceT<F, L>& layer, const SurfaceT<F, L>& dst, fx scale, int cx, int cy, uint32_t bg,
                  int a256, bool motion = false);
template <class F = LiveF, class L = LiveL>
void blend_scaled(const SurfaceT<F, L>& layer, const uint8_t* mask, const SurfaceT<F, L>& dst, fx scale, int cx,
                  int cy, uint32_t ground, int a256, bool motion = false);
template <class F = LiveF, class L = LiveL>
void blend_scaled_rect(const SurfaceT<F, L>& layer, const uint8_t* mask, Rect src, const SurfaceT<F, L>& dst, Rect clip,
                       fx scale, fx tx, fx ty, uint32_t ground, int a256, bool motion = false, bool keyed = true,
                       const MapsForms* forms = nullptr);
template <class F = LiveF, class L = LiveL>
void scrim_scaled(const SurfaceT<F, L>& page, const SurfaceT<F, L>& layer, const SurfaceT<F, L>& dst, uint32_t color,
                  int scrim_a256, fx scale, int cx, int cy, uint32_t bg, int a256, bool motion = false);
template <class F = LiveF, class L = LiveL>
void scrim_scaled(const SurfaceT<F, L>& page, const SurfaceT<F, L>& layer, const uint8_t* mask,
                  const SurfaceT<F, L>& dst, uint32_t color, int scrim_a256, fx scale, int cx, int cy, uint32_t ground,
                  int a256, bool motion = false);
template <class F = LiveF, class L = LiveL>
void blend_scaled_premul(const SurfaceT<F, L>& layer, const uint8_t* alpha, const SurfaceT<F, L>& dst, fx scale, int cx,
                         int cy, int a256);
template <class F = LiveF, class L = LiveL>
void mix_scaled_premul(const SurfaceT<F, L>& under, const SurfaceT<F, L>& over, int mix_a256,
                       const SurfaceT<F, L>& layer, const uint8_t* alpha, const SurfaceT<F, L>& dst, fx scale, int cx,
                       int cy, int a256, bool motion = false);
template <class F = LiveF, class L = LiveL>
void precompose_premul(const SurfaceT<F, L>& under, const SurfaceT<F, L>& layer, const uint8_t* alpha,
                       const SurfaceT<F, L>& dst, Rect band = kScreen);
template <class F = LiveF, class L = LiveL>
void mix_scaled(const SurfaceT<F, L>& page, const SurfaceT<F, L>& q, const SurfaceT<F, L>& dst, int a256, fx scale,
                int cx, int cy, bool motion = false);
template <class F = LiveF, class L = LiveL>
void mix(const SurfaceT<F, L>& under, const SurfaceT<F, L>& over, const SurfaceT<F, L>& dst, int a256,
         bool motion = false);
struct PaneExtent {
    uint16_t x0 = 0, x1 = 0;
};
template <class F = LiveF, class L = LiveL>
void blend_band(const SurfaceT<F, L>& layer, const SurfaceT<F, L>& dst, Rect band, int dx, int a256,
                const typename F::T* ground = nullptr, const PaneExtent* ext = nullptr);
template <class F = LiveF, class L = LiveL>
PaneExtent pane_extent(const SurfaceT<F, L>& layer, int y, typename F::T ground);

bool diff_span(const void* pa, const void* pb, size_t n, size_t& lo, size_t& hi);

template <class Row> void diff_rows(Row row, int w, int half, Rect rows, std::vector<Rect>& out)
{
    for (int g = rows.y0; g < rows.y1; g += 16) {
        Rect span[2] = {};
        for (int y = g; y < std::min(g + 16, rows.y1); y++) {
            const Pix *pa = nullptr, *pb = nullptr;
            const uint8_t *ma = nullptr, *mb = nullptr;
            row(y, pa, pb, ma, mb);
            for (int k = 0; k < 2; k++) {
                int x0 = k ? half : 0, n = k ? w - half : half;
                size_t lo = 0, hi = 0;
                Rect d;
                if (diff_span(pa + x0, pb + x0, (size_t)n * sizeof *pa, lo, hi))
                    d = Rect{x0 + (int)(lo / sizeof *pa), y, x0 + (int)((hi - 1) / sizeof *pa) + 1, y + 1};
                if (ma && diff_span(ma + x0, mb + x0, (size_t)n, lo, hi))
                    d = d.unite(Rect{x0 + (int)lo, y, x0 + (int)hi, y + 1});
                span[k] = span[k].unite(d);
            }
        }
        for (const Rect& r : span)
            if (!r.empty())
                out.push_back(r);
    }
}

void np_diff(const Surface& a, const uint8_t* am, const Surface& b, const uint8_t* bm, int boff, Rect rows,
             std::vector<Rect>& out);
std::vector<Rect> diff_bands(const std::vector<Rect>& rs);

}
