#pragma once
#include <algorithm>
#include <cstdint>
#include <cstring>

#include "../board/board.h"
#include "../core/fx.h"
#include "pagemove.h"

namespace fd {

enum class GpuPath : uint8_t { None, Gpu, Cpu };

enum GpuFail : uint8_t {
    kFailPrep,
    kFailTwins,
    kFailKey,
    kFailPart,
    kFailRects,
    kFailFold,
    kFailRefused,
    kFailHold,
    kFailStale,
    kFailCap,
    kFailPool,
    kFailTable,
    kFailDraws,
    kFailFlatCap,
    kFailSelf,
    kFailFlat,
    kFailScope,
    kFailDrop,
    kFailNpRest,
    kGpuFails
};

inline constexpr const char* kGpuFailName[kGpuFails] = {"prep", "twins", "key", "part", "rects", "fold", "refused",
                                                        "hold", "stale", "cap", "pool", "table", "draws", "flatcap",
                                                        "self", "flat", "scope", "drop", "nprest"};

struct GpuPaths {
    uint32_t cap = 0, paint = 0, slot = 0, lost = 0, path = 0, hold = 0, stale = 0;
    uint32_t npdelta = 0, npstale = 0, npwarm = 0, npstale_lyr = 0, npstale_var = 0;
    uint32_t direct = 0, pool = 0, page = 0, warmmiss = 0, superseded = 0, parts = 0, part_px = 0;
    uint32_t painted_px = 0, stand = 0;
    uint32_t cpu = 0, noform = 0, moved = 0, down = 0, failed[kGpuFails] = {};
};

struct GpuUps {
    uint32_t seq = 0;
    int64_t warm = 0, room = 0, room_used = 0, lower = -1, post = 0, post_ns = 0, begin = -1, over = -1, last = -1;
};

#ifdef FD_GL
constexpr int64_t kGpuUpRate = board::kGpuUpRate;
constexpr int64_t kGpuSendRate = board::kGpuSendRate;
constexpr int64_t kGpuFrameUs = board::kGpuFrameUs;
constexpr int64_t kGpuDelta0KiB = board::kGpuDelta0KiB;
constexpr int64_t kGpuW1Us = kGpuFrameUs - kGpuDelta0KiB * 1000 * 1024 / kGpuUpRate;
constexpr int64_t kGpuFirstTick = kGpuUpRate * (kGpuFrameUs - kGpuW1Us) / 1000;
constexpr int64_t kGpuRestTick = kGpuUpRate * board::kGpuRestMs;
constexpr int64_t kGpuUpTick = board::kGpuUpTick;
constexpr int64_t kGpuUpOver = kGpuUpTick + kGpuUpTick * 3 / 100;
constexpr int64_t kGpuBeginMs = board::kGpuBeginMs;
constexpr int kGpuEdgeHolds = board::kGpuEdgeHolds;
constexpr int64_t kGpuPaintRate = board::kGpuPaintRate;
constexpr int64_t kGpuPaintTick = board::kGpuPaintTick;
constexpr int64_t kGpuPostSlackNs = 1000000;
constexpr int64_t kGpuAheadMs = 16;
constexpr int64_t kMoveTickBytes = kGpuUpRate * 13 / 2;
#else
constexpr int64_t kGpuUpTick = 462080;
constexpr int64_t kGpuBeginMs = 50;
#endif
constexpr int64_t kStandMs = kGpuBeginMs;
constexpr int64_t kFrameBytes = kGpuUpTick;

namespace gl {

enum Key : int {
    Toast = 1
};

enum MoveKey : int {
    MvB0 = gl::Toast + 1,
    MvB1,
    Np,
    NpRing,
    NpTicks,
    NpStatus,
    NpStrip,
    Tile,
    PivRow,
    RowTail,
    ToastGlow,
    HudStatic,
    HudLines,
    AdjStatic,
    AdjLines,
    PivHead,
    PivStripA,
    PivStripB,
    PivStripC,
    PivStripD,
    PivHeadArrive,
    NpRest,
    NpText0,
    NpText1,
    NpGlow,
    NpTime,
    NpBar,
    NpBd0,
    NpBd1,
    NpBd2,
    NpBd3,
    NpBd4,
    NpBd5,
    NpArt0,
    NpArt1,
    NpArt2,
    NpMix,
    NpBdRest,
    PivStripE,
    PivStripF,
    OvPanel,
    OvPage,
    NpRest1,
    MvSubs,
    NavGlyphs,
    Word0,
    Word19 = Word0 + 19,
    Keys = Word19
};

constexpr int kScreenSlotW = board::kScreenW + 2, kScreenSlotH = board::kScreenH + 2;
constexpr fx kTailLift = fx_int(std_px(tok::motion_rowsYa) + 1);
constexpr fx kTailGrow = fx_div(kOne - tok::motion_rowsDy, tok::motion_rowsDy);
constexpr fx tail_reach(fx pitch, fx drop, fx span)
{
    return fx_div(fx_mul(span, kOne - pitch) + fx_mul(kTailLift, kTailGrow) - std_to_px(drop), pitch);
}

constexpr fx tail_most()
{
    fx m = fx_mul(kTailLift, kTailGrow);
    for (int i = 0; i < (int)(sizeof kT4RowPitch / sizeof kT4RowPitch[0]); i++)
        for (fx span : {fx(0), fx_int(board::kScreenH)})
            m = std::max(m, tail_reach(kT4RowPitch[i].v, kT4RowDy[i].v, span));
    for (const fd::Key& k : kT4hPitch)
        m = std::max(m, tail_reach(k.v, 0, fx_int(std_px(tok::motion_t4hRowsYa))));
    fx s = kT4PartsS[sizeof kT4PartsS / sizeof kT4PartsS[0] - 1].v;
    return std::max(m, fx_div(fx_mul(fx_mul(fx_int(board::kScreenH), kOne - kT4GridY), kOne - s), s));
}

constexpr fx kTailReach = tail_most();
constexpr int kTailRows = fx_floor(kTailReach + kOne - 1) + 2;

struct Depth {
    const char* label;
    int depth;
};

constexpr Depth kDepths[] = {{"pan", 1},      {"home", 1},      {"move", 1},     {"vol", 2},   {"overlay", 2},
                             {"np", 2},       {"list", 2},      {"pull", 2},     {"jump", 2},  {"kbd", 2},
                             {"turn", 2},     {"adjust", 2},    {"saver", 2},    {"t16", 2},   {"wake", 2},
                             {"saver-np", 2}, {"saverfade", 2}, {"vol-t16", 2},  {"vol-wake", 2},
                             {"vol-page", 2}, {"vol-saver", 2}, {"saver-black", 2}, {"style", 2}, {"over-mv", 2},
                             {"mv", 2},       {"vol-mv", 2}};

constexpr bool depth2_any()
{
    for (const Depth& d : kDepths)
        if (d.depth > 1)
            return true;
    return false;
}

inline int depth_of(const char* label)
{
    for (const Depth& d : kDepths)
        if (std::strcmp(d.label, label) == 0)
            return d.depth;
    return 1;
}

}

}
