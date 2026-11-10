#pragma once
#include <algorithm>
#include <cstdint>
#include <cstring>

#include "../board/board.h"
#include "pagemove.h"

namespace fd {

enum class GpuPath : uint8_t { None, Gpu, Cpu };

struct GpuPaths {
    uint32_t cap = 0, paint = 0, slot = 0, lost = 0, path = 0, hold = 0, stale = 0, begin50 = 0;
    uint32_t npdelta = 0, npstale = 0, npwarm = 0;
};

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
    PivA,
    PivL,
    PivRow,
    Strip0,
    Strip1,
    Roles = Strip1
};

struct MoveSlot {
    int role, w, h, bufs;
};

constexpr int kScreenSlotW = board::kScreenW + 2, kScreenSlotH = board::kScreenH + 2;

constexpr MoveSlot kMoveSlots[] = {
    {MvB0, kScreenSlotW, kScreenSlotH, 2},
    {MvB1, kScreenSlotW, kScreenSlotH, 2},
    {Np, kScreenSlotW, kScreenSlotH, 1},
    {Under, kScreenSlotW, kScreenSlotH, 1},
    {NpRing, 208, 208, 2},
    {NpTicks, kScreenSlotW, 60, 2},
    {NpStatus, kScreenSlotW, 59, 2},
    {Tile, 350, 350, 2},
    {WordA, 1392, 452, 2},
    {WordB, 1392, 452, 2},
    {HeadA, kScreenSlotW, 292, 2},
    {PivA, 2 * (board::kScreenW - 1) + 2, 91, 2},
    {PivL, 2 * (board::kScreenW - 1) + 2, 91, 2},
    {PivRow, kScreenSlotW, 122, 2},
    {Strip0, 3, kScreenSlotH, 2},
    {Strip1, 3, kScreenSlotH, 2},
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
