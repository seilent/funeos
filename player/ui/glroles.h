#pragma once
#include <algorithm>
#include <cstdint>
#include <cstring>

#include "../board/board.h"
#include "../core/fx.h"
#include "pagemove.h"

namespace fd {

enum class GpuPath : uint8_t { None, Gpu, Cpu };

struct GpuPaths {
    uint32_t cap = 0, paint = 0, slot = 0, lost = 0, path = 0, hold = 0, stale = 0, begin50 = 0;
    uint32_t npdelta = 0, npstale = 0, npwarm = 0;
};

constexpr int64_t kGpuUpRate = 433 * 1024;
constexpr int64_t kGpuFrameUs = 15150;
constexpr int64_t kGpuDelta0KiB = 433;
constexpr int64_t kGpuW1Us = kGpuFrameUs - kGpuDelta0KiB * 1000 * 1024 / kGpuUpRate;
constexpr int64_t kGpuFirstTick = kGpuUpRate * (kGpuFrameUs - kGpuW1Us) / 1000;
constexpr int64_t kGpuRestTick = kGpuUpRate * 15;
constexpr int64_t kGpuUpTick = 462080;
constexpr int64_t kGpuBeginMs = 50;
constexpr int kGpuHolds = 3;

namespace gl {

enum Role : int { QpL0 = 1, QpL1, MenuL0, MenuL1, PanRing, Mark, HomeRing, Peek, Item0, Toast = Item0 + 16, Glow0, Glow1 };

constexpr int kItems = 8;

enum MoveRole : int {
    MvB0 = Glow1 + 1,
    MvB1,
    Np,
    Under,
    NpRing,
    NpTicks,
    NpStatus,
    Tile,
    WordA,
    WordB,
    HeadA,
    HeadL,
    PivA,
    PivL,
    PivRow,
    Strip0,
    Strip1,
    RowTail,
    Roles = RowTail
};

struct MoveSlot {
    int role, w, h, bufs;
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
    return m;
}

constexpr fx kTailReach = tail_most();
constexpr int kTailRows = fx_floor(kTailReach + kOne - 1) + 2;

constexpr MoveSlot kMoveSlots[] = {
    {MvB0, kScreenSlotW, kScreenSlotH, 2},
    {MvB1, kScreenSlotW, kScreenSlotH, 2},
    {Np, kScreenSlotW, kScreenSlotH, 1},
    {Under, kScreenSlotW, kScreenSlotH, 1},
    {NpRing, 208, 208, 2},
    {NpTicks, kScreenSlotW, 60, 2},
    {NpStatus, kScreenSlotW, 59, 2},
    {Tile, 350, 350, 2},
    {WordA, 1680, 452, 2},
    {WordB, 1680, 452, 2},
    {HeadA, kScreenSlotW, std_px(tok::pivotTop) + 2, 2},
    {HeadL, kScreenSlotW, std_px(tok::pivotTop) + 2, 2},
    {PivA, 2 * (board::kScreenW - 1) + 2, 91, 2},
    {PivL, 2 * (board::kScreenW - 1) + 2, 91, 2},
    {PivRow, 1104, 124, 2},
    {Strip0, 3, kScreenSlotH, 2},
    {Strip1, 3, kScreenSlotH, 2},
    {RowTail, kScreenSlotW, kTailRows + 2, 2},
};

constexpr bool move_slots_in_order()
{
    int n = 0;
    for (const MoveSlot& s : kMoveSlots)
        if (s.role != MvB0 + n++ || s.bufs < 1 || s.bufs > 2)
            return false;
    return n == (int)Roles - (int)Glow1;
}

static_assert(move_slots_in_order(), "kMoveSlots lists every G2 role once, in role order, with one or two buffers");

constexpr int move_bufs()
{
    int n = 0;
    for (const MoveSlot& s : kMoveSlots)
        n += s.bufs;
    return n;
}

struct Depth {
    const char* label;
    int depth;
};

constexpr Depth kDepths[] = {{"pan", 1}, {"home", 1}, {"move", 1}};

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
