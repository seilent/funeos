#pragma once
#include <vector>

#include "../core/fx.h"
#include "canvas.h"

namespace fd {

struct WarpRow {
    int src = -1;
    fx step = kOne;
};

struct Projection {
    fx x = 0, y = 0;
    fx scale = kOne;
    fx angle = 0;
    int hinge = 0;
    int d = 1;
};

template <class F, class L> struct SpriteT {
    Rect r;
    std::vector<uint32_t> px;
};

using Sprite = SpriteT<LiveF, LiveL>;

template <class F> constexpr int kSpriteShift = std::is_same_v<F, X888> ? 24 : 16;

struct SwivelCol {
    int src = -1;
    fx w = kOne;
};

struct TurnCol {
    int16_t src = -1, y0 = 0, n = 0;
    uint32_t acc = 0, step = 0;
};

struct ColSpan {
    int16_t y0 = 0, y1 = 0;

    bool operator==(const ColSpan& o) const { return y0 == o.y0 && y1 == o.y1; }
};

constexpr int kInkSpans = 4, kLeaveRuns = 32;

struct WarpTally {
    uint32_t whole = 0, copy = 0, mask = 0, zero = 0, inside = 0, strip = 0, szero = 0, solid = 0, bounds = 0,
             zpairs = 0, owed = 0;
};

template <class T> struct PartRow {
    const T* p;
    const uint8_t* m;
};

struct PartRows {
    std::vector<PartRow<uint16_t>> r16;
    std::vector<PartRow<uint32_t>> r32;
};

struct PartRuns {
    const ColSpan* ink = nullptr;
    const ColSpan* keys = nullptr;
    const ColSpan* spans = nullptr;
    const uint8_t* nspan = nullptr;
    const ColSpan* solid = nullptr;
    const ColSpan* skip = nullptr;
    const ColSpan* runs = nullptr;
    const uint8_t* nrun = nullptr;
    const uint32_t* full = nullptr;
    TurnCol* rest = nullptr;
    TurnCol* sol = nullptr;
    TurnCol* walk = nullptr;
    TurnCol* cur = nullptr;
    uint8_t* idx = nullptr;
    TurnCol* base = nullptr;
    PartRows* tab = nullptr;
    WarpTally* tally = nullptr;
    const uint32_t* under = nullptr;
    bool zeros = false, prefetch = true, zero_pairs = true, skip_over = false;
};

inline int64_t turn_lift(fx c, fx sn, int cam_px, int hinge_px, int d_px, int cz)
{
    return c + (int64_t)(cam_px - hinge_px) * sn / d_px + (cz ? (int64_t)cz * (kOne - c) / d_px : 0);
}
void turnstile_span(fx angle_deg, int hinge_px, int d_px, WarpRow* rows, int cam_px, int tx, int z, int x0, int x1);
inline void turnstile_rows(fx angle_deg, int hinge_px, int d_px, WarpRow* rows, int cam_px, int tx = 0, int z = 0)
{
    turnstile_span(angle_deg, hinge_px, d_px, rows, cam_px, tx, z, 0, kPortraitW);
}
inline void turnstile_rows(fx angle_deg, int hinge_px, int d_px, WarpRow* rows)
{
    turnstile_rows(angle_deg, hinge_px, d_px, rows, hinge_px);
}
template <class F = LiveF, class L = LiveL>
void warp(const SurfaceT<F, L>& src, const SurfaceT<F, L>& dst, const WarpRow* rows, uint32_t bg, int a256,
          bool motion = false, int eye = 0, int tx = 0, int ty = 0, const ColSpan* skip = nullptr,
          bool prefetch = true, bool by_rows = false);
void turn_cols(const WarpRow* rows, int w, int h, int eye, int ty, TurnCol* cols, int x0, int x1);
inline void turn_cols(const WarpRow* rows, int w, int h, int eye, int ty, TurnCol* cols)
{
    turn_cols(rows, w, h, eye, ty, cols, 0, w);
}
bool part_run(const TurnCol& k, Rect part, int ox, Rect clip, TurnCol& run);
bool run_rows(TurnCol& run, int r0, int r1);
template <class F = LiveF, class L = LiveL>
void warp_part(const SurfaceT<F, L>& src, int ox, int oy, const uint8_t* mask, uint32_t key, Rect part,
               const SurfaceT<F, L>& dst, Rect clip, const TurnCol* cols, int a256, TurnCol* work,
               const PartRuns* runs = nullptr);
double turn_at(fx angle_deg, int hinge_px, int d_px, int cam_px, int tx, int z, double src_x);
struct TurnRim {
    Rect r;
    double x0 = 0, x1 = 0;
};
template <class F = LiveF, class L = LiveL>
void turn_rim(const SurfaceT<F, L>& src, int ox, int oy, const uint8_t* mask, Rect part, const SurfaceT<F, L>& dst,
              Rect clip, const TurnCol* cols, const TurnRim& rim, uint32_t ground, int a256);
struct TurnView {
    fx angle = 0;
    int hinge = 0, d = 1, cam = 0, tx = 0, z = 0;
};
struct TurnTap {
    static constexpr int kTaps = 14;
    int16_t x = 0, src = 0, n = 0, h = 256, y0 = 0, y1 = 0, c0 = 256, c1 = 256;
    int16_t quick = 0, q = 0, wide = 0, q0 = 0, q1 = 0;
    int32_t pos = 0, base = 0, pace = 0;
    uint32_t acc = 0, step = 0;
    uint16_t w[kTaps] = {};
};
template <class F = LiveF, class L = LiveL>
void turn_smooth(const SurfaceT<F, L>& src, int ox, int oy, const uint8_t* mask, uint32_t key, Rect part,
                 const SurfaceT<F, L>& dst, Rect clip, const TurnCol* cols, const TurnView& v, Rect rim,
                 const uint32_t* under, int a256, std::vector<TurnTap>& taps, bool prefetch);
Rect projected_bounds(Rect src, const Projection& pr);
template <class F = LiveF, class L = LiveL>
void project(const SurfaceT<F, L>& src, Rect src_rect, const SurfaceT<F, L>& dst, Rect clip, const Projection& pr,
             uint32_t bg, int a256);
template <class F = LiveF, class L = LiveL>
void project(const SurfaceT<F, L>& src, const uint8_t* mask, Rect src_rect, const SurfaceT<F, L>& dst, Rect clip,
             const Projection& pr, uint32_t bg, int a256);
template <class F = LiveF, class L = LiveL>
void project_sprite(const SurfaceT<F, L>& src, Rect src_rect, const Projection& pr, uint32_t bg, SpriteT<F, L>& out);
template <class F = LiveF, class L = LiveL>
void project_sprite(const SurfaceT<F, L>& src, const uint8_t* mask, Rect src_rect, const Projection& pr, uint32_t bg,
                    SpriteT<F, L>& out);
template <class F = LiveF, class L = LiveL>
void draw_sprite(CanvasT<F, L>& c, const SpriteT<F, L>& s, int a256, int dx = 0, int dy = 0);
void swivel_cols(fx angle_deg, int hinge_px, int d_px, SwivelCol* cols);
template <class F = LiveF, class L = LiveL>
void swivel(const SurfaceT<F, L>& page, const SurfaceT<F, L>& layer, const SurfaceT<F, L>& dst, const SwivelCol* cols,
            uint32_t bg, int base_a256, int a256, bool motion = false);
template <class F = LiveF, class L = LiveL>
void swivel(const SurfaceT<F, L>& page, const SurfaceT<F, L>& layer, const uint8_t* mask, const SurfaceT<F, L>& dst,
            const SwivelCol* cols, uint32_t bg, int base_a256, int a256, bool motion = false);
template <class F = LiveF, class L = LiveL>
void swivel_part(const SurfaceT<F, L>& src, int ox, int oy, const uint8_t* mask, uint32_t key, Rect part,
                 const SurfaceT<F, L>& dst, Rect clip, fx angle_deg, int hinge_px, int d_px, int cam_px, int tx,
                 int ty, int a256);

}
