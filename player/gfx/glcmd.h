#pragma once
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>

#include "../board/board.h"
#include "glass.h"

namespace fd {

constexpr size_t kGlInFlight = 4;

enum class GlOp : uint32_t {
    Fill = 1,
    Quad = 2,
    Strip = 3,
    ScrimMix = 4,
    StripMix = 5,
    ScrimOver = 6,
    Mix = 7,
    Own = 9,
    Glass = 10
};

constexpr uint32_t kGlOwnDrop = 2;

enum class GlFilter : uint32_t { Nearest = 0, Linear = 1, Turn = 2 };

enum class GlBlend : uint32_t { Copy = 0, Over = 1 };

enum class GlFmt : uint32_t {
    Opaque = 0,
    Premul = 1,
    Cover = 2,
    CoverR = 3,
    CoverG = 4,
    CoverB = 5,
    Ground = 6,
    Reground = 7,
    Unground = 8
};

constexpr int gl_lane(GlFmt f)
{
    return f == GlFmt::Cover ? 3 : f >= GlFmt::CoverR && f <= GlFmt::CoverB ? (int)f - (int)GlFmt::CoverR : -1;
}

constexpr GlFmt gl_lane_fmt(int lane) { return lane == 3 ? GlFmt::Cover : (GlFmt)((int)GlFmt::CoverR + lane); }

constexpr int gl_lane_byte(int lane) { return lane == 3 ? 3 : 2 - lane; }

constexpr uint32_t kGlAlphaOne = 256;
constexpr uint32_t kGlGainMax = 4 * kGlAlphaOne;
constexpr uint32_t kGlMaxDraws = board::kFrameOps;
constexpr uint32_t kGlCells = 160;
constexpr uint32_t kGlCellsDrawn = 4 * kGlCells;
constexpr int kGlSrcs = 3;
constexpr uint32_t kGlLuma = 256;
constexpr uint32_t kGlCmdNoClear = 1;
constexpr uint32_t kGlCmdReadback = 2;
constexpr uint32_t kGlCmdSlotRead = 4;
constexpr uint32_t kGlCmdIssue = 8;
constexpr float kGlLinOff = -64.0f / 4096;
constexpr uint32_t kGlBare = 1, kGlVeil = 2, kGlLit = 3, kGlAdd = 4, kGlPlate = 5;

struct GlRect {
    int32_t x0 = 0, y0 = 0, x1 = 0, y1 = 0;
};

struct GlDraw {
    GlOp op = GlOp::Fill;
    uint32_t src[kGlSrcs] = {};
    uint32_t dirty = 0;
    GlRect sub[kGlSrcs];
    uint32_t color = 0;
    uint32_t alpha = kGlAlphaOne;
    GlFilter filter = GlFilter::Nearest;
    GlBlend blend = GlBlend::Over;
    GlFmt fmt = GlFmt::Premul;
    GlRect clip;
    float m[16] = {};
    uint32_t sa[kGlSrcs] = {};
    GlFmt sf[kGlSrcs] = {};
    uint32_t scrim = 0;
    uint32_t scrim_k = 0;
    uint32_t mode = 0;
    uint32_t gain = kGlAlphaOne;
    int32_t lift = 0;
    uint32_t rec = 0;
    uint32_t bare = 0;
};

struct GlGlass {
    float a = 0, b = 0, p = 0, y = 0, song = 1, back = 0, light = 1, edge = 0, lit = 0, level = 1, tab_x = 0,
          tab_y0 = 0, tab_y1 = 0, dx = 0, dy = 0;
};

inline void glass_put(GlDraw& d, const GlGlass& v)
{
    const float m[16] = {v.a,     v.b,    v.p,   v.dx,    v.y,     v.song,   v.back,   v.dy,
                         v.light, v.edge, v.lit, v.level, v.tab_x, v.tab_y0, v.tab_y1, 0};
    std::copy(m, m + 16, d.m);
}

inline GlGlass glass_of(const GlDraw& d)
{
    const float* m = d.m;
    return {m[0], m[1], m[2], m[4], m[5], m[6], m[8], m[9], m[10], m[11], m[12], m[13], m[14], m[3], m[7]};
}

struct GlCell {
    uint16_t x0 = 0, y0 = 0, x1 = 0, y1 = 0;
};

constexpr bool gl_toned(const GlDraw& d) { return d.gain != kGlAlphaOne || d.lift || d.scrim || d.scrim_k; }

constexpr bool gl_celled(GlOp op) { return op == GlOp::Quad || op == GlOp::ScrimMix; }

constexpr bool gl_grain(const GlDraw& d) { return d.op == GlOp::Quad && gl_lane(d.fmt) >= 0 && d.mode; }

constexpr uint32_t gl_cells(const GlDraw& d) { return gl_celled(d.op) && !gl_grain(d) ? d.mode & 0xFFFF : 0; }

constexpr uint32_t gl_cell_at(const GlDraw& d) { return gl_celled(d.op) && !gl_grain(d) ? d.mode >> 16 : 0; }

constexpr uint32_t gl_cell_mode(uint32_t at, uint32_t n) { return at << 16 | n; }

inline bool gl_upright(const float* m)
{
    return m[1] == 0 && m[4] == 0 && m[3] == 0 && m[7] == 0 && m[15] == 1 && m[0] != 0 && m[5] != 0;
}

struct GlFrameCmd {
    uint32_t target = 0;
    uint32_t ground = 0;
    uint32_t count = 0;
    uint32_t flags = 0;
    GlRect damage;
    GlDraw draws[kGlMaxDraws];
    GlCell cells[kGlCells];
};

inline uint32_t gl_cells_end(const GlFrameCmd& c)
{
    uint32_t end = 0;
    for (uint32_t i = 0; i < c.count && i < kGlMaxDraws; i++)
        if (uint32_t n = gl_cells(c.draws[i]); n && gl_cell_at(c.draws[i]) + n > end)
            end = gl_cell_at(c.draws[i]) + n;
    return end;
}

inline void gl_clear(GlFrameCmd& c)
{
    c.target = c.ground = c.count = c.flags = 0;
    c.damage = GlRect{};
}

inline void gl_copy(GlFrameCmd& to, const GlFrameCmd& c)
{
    to.target = c.target;
    to.ground = c.ground;
    to.count = c.count;
    to.flags = c.flags;
    to.damage = c.damage;
    std::copy(c.draws, c.draws + std::min<uint32_t>(c.count, kGlMaxDraws), to.draws);
    std::copy(c.cells, c.cells + std::min<uint32_t>(gl_cells_end(c), kGlCells), to.cells);
}

struct GlPostParts {
    GlRect in[4];
    int n = 0;
    bool covers = false, screen = false;
    GlRect out[4];
    int posted = 0;
    GlRect united;
    int target = -1;
    int64_t ground = 0;
    const char* label = "";
};

constexpr int gl_srcs(GlOp op)
{
    return op == GlOp::Fill ? 0
           : op == GlOp::Mix ? 3
           : op == GlOp::StripMix || op == GlOp::ScrimOver || op == GlOp::Glass ? 2
                                                                                : 1;
}

inline const GlRect& gl_tap(const GlDraw& d, int k)
{
    const GlRect& t = d.sub[1];
    return k == 0 && gl_srcs(d.op) == 1 && t.x0 < t.x1 && t.y0 < t.y1 ? t : d.sub[k];
}

inline void gl_rect(float* m, float x, float y, float w, float h, float tw, float th)
{
    for (int i = 0; i < 16; i++)
        m[i] = 0;
    m[0] = 2 * w / tw;
    m[5] = 2 * h / th;
    m[10] = 1;
    m[12] = 2 * x / tw - 1;
    m[13] = 2 * y / th - 1;
    m[15] = 1;
}

inline void gl_homography(float* m, const double* h, float tw, float th)
{
    for (int i = 0; i < 16; i++)
        m[i] = 0;
    for (int c = 0; c < 3; c++) {
        int col = c == 2 ? 3 : c;
        m[col * 4 + 0] = (float)(2 * h[c] / tw - h[6 + c]);
        m[col * 4 + 1] = (float)(2 * h[3 + c] / th - h[6 + c]);
        m[col * 4 + 3] = (float)h[6 + c];
    }
    m[10] = 1;
}

inline bool gl_corner(const float* m, float u, float v, float tw, float th, float* x, float* y)
{
    float cx = m[0] * u + m[4] * v + m[12], cy = m[1] * u + m[5] * v + m[13], w = m[3] * u + m[7] * v + m[15];
    if (!(std::fabs(w) > 1e-12f))
        return false;
    *x = (cx / w + 1) * tw / 2;
    *y = (cy / w + 1) * th / 2;
    return true;
}

}
