#pragma once
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <drm/drm_fourcc.h>

#include "../board/board.h"
#include "glcmd.h"
#include "grain.h"

namespace fd::glproto {

constexpr uint32_t kProtoCells = 20;
constexpr uint32_t kProto = 63;

constexpr uint32_t kCapFence = 1;
constexpr uint32_t kCapSurfaceless = 2;
constexpr uint32_t kCapUnpic = 4;
constexpr uint32_t kCapNeed = board::kGlNeed;
constexpr int kStrips = 6;
constexpr bool strips(uint64_t px) { return board::kGlOwnAhead > 0 && px >= 2000000; }

enum class Role : uint32_t { Target = 1, Layer = 2, Group = 3, Dump = 4 };

constexpr bool kReadback = board::kDisplay == board::Display::Fbdev;

struct BufInfo {
    Role role = Role{};
    uint32_t w = 0, h = 0;
};

enum Type : uint32_t {
    kHello = 1,
    kImport = 2,
    kImported = 3,
    kForget = 4,
    kForgotten = 5,
    kFrame = 6,
    kDone = 7,
    kQuit = 8,
    kSpans = 9,
    kMissed = 10,
    kMake = 11,
    kMade = 12,
};

enum class Late : uint32_t {
    GroundFill,
    GroundPage,
    GroundPart,
    GroundFillTwo,
    GroundPageTwo,
    GroundPartTwo,
    Count,
};

constexpr uint32_t kLates = (uint32_t)Late::Count;
constexpr const char* kLateNames[kLates] = {"ground fill",     "ground page",     "ground part",
                                            "ground fill two", "ground page two", "ground part two"};

constexpr uint32_t late_bit(Late k) { return 1u << (uint32_t)k; }

constexpr uint32_t kLateGroundOne =
    board::kStyleUi ? late_bit(Late::GroundFill) | late_bit(Late::GroundPage) | late_bit(Late::GroundPart) : 0;
constexpr uint32_t kLateGroundTwo = kLateGroundOne << 3, kLateGround = kLateGroundOne | kLateGroundTwo;

constexpr bool late_ground(uint32_t id) { return id < kLates && (kLateGround >> id & 1); }

enum Err : uint32_t {
    kErrNone = 0,
    kErrSetup = 1,
    kErrNode = 2,
    kErrLibs = 3,
    kErrEgl = 4,
    kErrGl = 5,
    kErrWarm = 6,
    kErrFence = 7,
    kErrCopy = 8,
    kErrBase = 9,
};

constexpr uint32_t kNoMemory = 0x505, kLost = 0x507;

constexpr bool err_again(uint32_t e) { return (e >= 0x500 && e <= 0x506) || e == kErrCopy || e == kErrBase; }

constexpr uint32_t kDoneFence = 1;

constexpr size_t kWhy = 60;

struct Hello {
    uint32_t type = kHello;
    uint32_t proto = kProto;
    uint32_t board = fd::board::kGlBoard;
    uint32_t caps = 0;
    uint32_t err = 0;
    uint32_t max_tex = 0;
    char why[kWhy] = {};
};

struct Import {
    uint32_t type = kImport;
    uint32_t id = 0;
    uint32_t w = 0, h = 0, pitch = 0, fourcc = 0;
    Role role = Role::Layer;
};

struct Ack {
    uint32_t type = 0;
    uint32_t id = 0;
    uint32_t ok = 0;
};

struct Make {
    uint32_t type = kMake;
    uint32_t id = 0;
};

struct Forget {
    uint32_t type = kForget;
    uint32_t id = 0;
};

struct Frame {
    uint32_t type = kFrame;
    uint32_t seq = 0;
    GlFrameCmd cmd;
};

struct Done {
    uint32_t type = kDone;
    uint32_t seq = 0;
    uint32_t flags = 0;
    uint32_t err = 0;
};

struct Quit {
    uint32_t type = kQuit;
};

struct SpanMsg {
    uint32_t type = kSpans;
    uint32_t seq = 0;
};

inline uint32_t egl_fourcc(Role role, uint32_t fourcc)
{
    return role != Role::Layer && fourcc == DRM_FORMAT_XRGB8888 ? DRM_FORMAT_ARGB8888 : fourcc;
}

constexpr int kPicW = 336, kPicH = 96;
constexpr uint8_t pic_steps(int w, int h) { return (uint8_t)((w + kPicW - 1) / kPicW | (h + kPicH - 1) / kPicH << 4); }
constexpr bool kPackWords = board::kGlUpSpans > 0 && !board::kGlReadOut;
constexpr int pic_pitch(int steps, int w)
{
    return kPackWords && (steps & 15) * kPicW < w ? (steps & 15) * kPicW : w;
}

struct Span {
    uint32_t id = 0;
    uint16_t y0 = 0, y1 = 0, x0 = 0, x1 = 0;
    uint8_t lanes = 0xF, steps = 0;
    uint16_t top = 0;
};

struct Missed {
    uint32_t type = kMissed;
    uint32_t err = 0;
    Span s;
};

template <int N> struct SpansT {
    uint32_t n = 0;
    Span s[N];
};

using Spans = SpansT<(board::kGlUpSpans > 0 ? board::kGlUpSpans : 1)>;

template <int N> constexpr size_t spans_max()
{
    if constexpr (N > 0)
        return sizeof(SpansT<N>);
    else
        return 0;
}

constexpr size_t kFrameHead = offsetof(Frame, cmd) + offsetof(GlFrameCmd, draws);
constexpr size_t kSpansMax = spans_max<board::kGlUpSpans>();
constexpr uint64_t kSpanCap = 2 * (uint64_t)board::kGpuUpTick;
constexpr size_t kMsgMax = sizeof(Frame) + kSpansMax;

inline size_t frame_bytes(uint32_t count, uint32_t cells = 0)
{
    return kFrameHead + count * sizeof(GlDraw) + cells * sizeof(GlCell);
}

inline const GlCell* frame_cells(const Frame& f)
{
    return (const GlCell*)((const unsigned char*)&f + frame_bytes(f.cmd.count));
}

inline bool rect_in(const GlRect& r, uint32_t w, uint32_t h, bool empty_ok)
{
    return r.x0 >= 0 && r.y0 >= 0 && r.x0 <= r.x1 && r.y0 <= r.y1 && (uint32_t)r.x1 <= w && (uint32_t)r.y1 <= h &&
           (empty_ok || (r.x0 < r.x1 && r.y0 < r.y1));
}

inline bool grain_ok(const GlDraw& d)
{
    const GlRect &s = d.sub[0], &g = d.sub[2];
    return grain_every(d.mode) >= kGrainEveryMin && !(d.mode & 0xFF00) && d.filter == GlFilter::Nearest &&
           d.blend == GlBlend::Over && gl_upright(d.m) && g.x0 >= 0 && g.y0 >= 0 && g.x1 <= kGrainMax &&
           g.y1 <= kGrainMax && g.x0 <= g.x1 - (s.x1 - s.x0) && g.y0 <= g.y1 - (s.y1 - s.y0);
}

inline bool cells_ok(const GlDraw& d, const GlCell* cells)
{
    if (!d.mode)
        return true;
    const GlRect &s = d.sub[0], &t = d.sub[1];
    uint32_t n = gl_cells(d);
    if (!n || d.fmt != GlFmt::Premul || d.blend != GlBlend::Over || (t.x0 < t.x1 && t.y0 < t.y1) || !gl_upright(d.m))
        return false;
    int32_t y = 0;
    for (const GlCell *k = cells + gl_cell_at(d), *end = k + n; k < end; k++) {
        if (k->x0 >= k->x1 || k->y0 >= k->y1 || k->x0 < s.x0 || k->y0 < s.y0 || k->x1 > s.x1 || k->y1 > s.y1 ||
            k->y0 < y)
            return false;
        y = k->y0;
        for (const GlCell* j = k + 1; j < end && j->y0 < k->y1; j++)
            if (j->x0 < k->x1 && k->x0 < j->x1)
                return false;
    }
    return true;
}

template <class InfoOf>
bool frame_ok(const Frame& f, size_t bytes, InfoOf info_of, const GlCell* cells = nullptr)
{
    const GlFrameCmd& c = f.cmd;
    if (c.count > kGlMaxDraws || bytes < frame_bytes(c.count))
        return false;
    uint32_t end = gl_cells_end(c);
    if (end > kGlCells || bytes != frame_bytes(c.count, end))
        return false;
    uint32_t drawn = 0;
    for (uint32_t i = 0; i < c.count; i++)
        drawn += gl_cells(c.draws[i]);
    if (drawn > kGlCellsDrawn)
        return false;
    if (!cells)
        cells = frame_cells(f);
    BufInfo t = info_of(c.target);
    if ((t.role != Role::Target && t.role != Role::Group) || !rect_in(c.damage, t.w, t.h, false) ||
        (c.flags & ~(kGlCmdNoClear | kGlCmdIssue | (kReadback ? kGlCmdReadback | kGlCmdSlotRead : 0u))) ||
        ((c.flags & kGlCmdReadback) && t.role != Role::Target) ||
        ((c.flags & kGlCmdSlotRead) &&
         (t.role != Role::Group || c.count || !(c.flags & kGlCmdNoClear) || (c.flags & kGlCmdReadback))))
        return false;
    for (uint32_t i = 0; i < c.count; i++) {
        const GlDraw& d = c.draws[i];
        const bool plate = d.bare == kGlPlate;
        if (plate && (d.op != GlOp::Fill || d.gain > kGlAlphaOne || d.lift || d.scrim > 0xFFFFFF ||
                      d.scrim_k > kGlAlphaOne || !board::kStyleUi))
            return false;
        if ((uint32_t)d.op < (uint32_t)GlOp::Fill ||
            ((uint32_t)d.op > (uint32_t)GlOp::ScrimOver && d.op != GlOp::Mix &&
             (d.op != GlOp::Own || board::kGlOwnAhead == 0) && (d.op != GlOp::Glass || !board::kStyleUi)) ||
            d.bare > kGlPlate || d.alpha > kGlAlphaOne || (uint32_t)d.filter > (uint32_t)GlFilter::Turn ||
            (d.blend != GlBlend::Copy && d.blend != GlBlend::Over) || (uint32_t)d.fmt > (uint32_t)GlFmt::Unground ||
            !rect_in(d.clip, t.w, t.h, true))
            return false;
        if (d.filter == GlFilter::Turn && ((d.op != GlOp::Quad && d.op != GlOp::StripMix) || gl_toned(d) || d.mode ||
                                           (uint32_t)d.fmt >= (uint32_t)GlFmt::Ground))
            return false;
        if (gl_lane(d.fmt) >= 0 && d.fmt != GlFmt::Cover && d.op != GlOp::Quad)
            return false;
        if ((d.gain != kGlAlphaOne || d.lift) && !plate &&
            (d.op != GlOp::Quad || d.fmt != GlFmt::Opaque || d.gain > kGlGainMax || d.lift < -255 || d.lift > 255))
            return false;
        if ((d.fmt == GlFmt::Ground || d.fmt == GlFmt::Reground) &&
            (d.op != GlOp::Quad || d.filter != GlFilter::Nearest || d.blend != GlBlend::Copy || d.alpha != kGlAlphaOne))
            return false;
        if (d.fmt == GlFmt::Unground && (d.op != GlOp::Quad || d.blend != GlBlend::Over))
            return false;
        if (d.op == GlOp::Own && (d.dirty || d.clip.x0 || d.clip.y0 || d.clip.x1 || d.clip.y1))
            return false;
        if (d.op == GlOp::Glass) {
            const float lit = glass_of(d).lit;
            if (t.role != Role::Target || !(lit > 0) || !(2 * lit >= (float)(d.sub[0].y1 - d.sub[0].y0)) ||
                !(lit < (float)(d.sub[0].y1 - d.sub[0].y0)) ||
                d.sub[1].y1 - d.sub[1].y0 != d.sub[0].y1 - d.sub[0].y0 || d.src[1] != d.src[0])
                return false;
        }
        if (d.op == GlOp::Mix) {
            if (d.fmt != GlFmt::Opaque || d.scrim_k > kGlAlphaOne || d.mode || d.rec)
                return false;
            for (int k = 0; k < kGlSrcs; k++)
                if (d.sa[k] > kGlAlphaOne || d.sf[k] != GlFmt::Opaque)
                    return false;
        } else {
            for (int k = 0; k < kGlSrcs; k++)
                if ((d.op == GlOp::ScrimOver && k == 1 ? d.sa[k] > kGlAlphaOne : d.sa[k] != 0) ||
                    d.sf[k] != GlFmt::Opaque)
                    return false;
            if (d.op == GlOp::ScrimOver &&
                (d.fmt != GlFmt::Opaque || d.filter != GlFilter::Nearest || d.blend != GlBlend::Over))
                return false;
            if ((d.scrim || d.scrim_k) && !plate &&
                (d.op != GlOp::Quad || d.fmt != GlFmt::Opaque || (d.scrim & ~(kGlLuma | 255)) ||
                 d.scrim_k > kGlAlphaOne))
                return false;
            if ((!gl_celled(d.op) && d.mode > (d.op == GlOp::Own ? kGlOwnDrop : 0)) ||
                (d.fmt == GlFmt::Reground || d.fmt == GlFmt::Unground ? d.rec >> 24 : d.rec))
                return false;
        }
        int n = gl_srcs(d.op);
        if (d.dirty >> n)
            return false;
        for (int k = 0; k < kGlSrcs; k++) {
            if (k >= n) {
                if (d.src[k])
                    return false;
                const GlRect& t = gl_tap(d, 0);
                if (n == 1 && &t != &d.sub[0] &&
                    (!rect_in(t, info_of(d.src[0]).w, info_of(d.src[0]).h, false) || t.x0 > d.sub[0].x0 ||
                     t.y0 > d.sub[0].y0 || t.x1 < d.sub[0].x1 || t.y1 < d.sub[0].y1))
                    return false;
                continue;
            }
            BufInfo s = info_of(d.src[k]);
            if ((s.role != Role::Layer && s.role != Role::Group) || d.src[k] == c.target ||
                !rect_in(d.sub[k], s.w, s.h, false))
                return false;
        }
        for (float v : d.m)
            if (!std::isfinite(v))
                return false;
        if (gl_grain(d) ? !grain_ok(d) : gl_celled(d.op) && !cells_ok(d, cells))
            return false;
    }
    return true;
}

constexpr size_t spans_bytes(uint32_t n) { return sizeof n + n * sizeof(Span); }

template <class InfoOf> bool spans_ok(const unsigned char* t, size_t bytes, InfoOf info_of)
{
    uint32_t n = 0;
    if (bytes < sizeof n)
        return false;
    memcpy(&n, t, sizeof n);
    if (n > (uint32_t)board::kGlUpSpans || bytes != spans_bytes(n))
        return false;
    for (uint32_t i = 0; i < n; i++) {
        Span s;
        memcpy(&s, t + sizeof n + i * sizeof s, sizeof s);
        BufInfo b = info_of(s.id);
        if (b.role != Role::Layer || s.y0 >= s.y1 || s.x0 >= s.x1 || s.y1 > b.h || s.x1 > b.w || !s.lanes ||
            (s.lanes & ~0xFu) || (!s.steps && s.top) ||
            (s.steps && (!(s.steps & 15) || !(s.steps >> 4) || s.y0 < s.top || s.x1 > (s.steps & 15) * kPicW ||
                         s.y1 - s.top > (s.steps >> 4) * kPicH)))
            return false;
    }
    return true;
}

template <class Out> bool rebinds(const GlFrameCmd& c, Out out)
{
    uint32_t first = 0;
    bool any = false;
    for (uint32_t i = 0; i < c.count && i < kGlMaxDraws; i++)
        for (int k = 0; c.draws[i].op != GlOp::Own && k < gl_srcs(c.draws[i].op); k++) {
            if (!first)
                first = c.draws[i].src[k];
            if (c.draws[i].dirty >> k & 1) {
                out(c.draws[i].src[k]);
                any = true;
            }
        }
    if (!any && first)
        out(first);
    return any;
}

static_assert(kProto == 63 && kGlMaxDraws == board::kFrameOps && kGlCells == 160 && sizeof(GlCell) == 8 &&
                  sizeof(GlDraw) == 220 && offsetof(Hello, proto) == 4 && sizeof(Hello) == 84 &&
                  sizeof(Import) == 28 && sizeof(Ack) == 12 && sizeof(Forget) == 8 && sizeof(Done) == 16 &&
                  sizeof(Make) == 8 && sizeof(Quit) == 4 && kFrameHead == 40 &&
                  sizeof(Frame) == kFrameHead + kGlMaxDraws * sizeof(GlDraw) + kGlCells * sizeof(GlCell) &&
                  offsetof(GlCell, y0) == 2 && offsetof(GlCell, x1) == 4 && offsetof(GlCell, y1) == 6 &&
                  sizeof(SpanMsg) == 8 &&
                  offsetof(SpanMsg, seq) == 4,
              "the wire layout: a layout change needs a kProto bump");
static_assert(sizeof(Span) == 16 && offsetof(Span, y0) == 4 && offsetof(Span, y1) == 6 && offsetof(Span, x0) == 8 &&
                  offsetof(Span, x1) == 10 && offsetof(Span, lanes) == 12 && offsetof(Span, steps) == 13 &&
                  offsetof(Span, top) == 14 && sizeof(Missed) == 24 && offsetof(Missed, s) == 8 &&
                  kMsgMax == sizeof(Frame) + (board::kGlUpSpans > 0 ? spans_bytes((uint32_t)board::kGlUpSpans) : 0) &&
                  sizeof(SpanMsg) + kSpansMax <= kMsgMax,
              "the a30 frame tail of upload spans: a layout change needs a kProto bump");

}
