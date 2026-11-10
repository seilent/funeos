#pragma once
#include <algorithm>
#include <cstdint>
#include <cstring>

namespace fd {

enum class GpuPath : uint8_t { None, Gpu, Cpu };

struct GpuPaths {
    uint32_t cap = 0, paint = 0, slot = 0, lost = 0, path = 0, hold = 0, stale = 0, begin50 = 0;
};

constexpr int64_t kGpuUpTick = 462080;
constexpr int64_t kGpuBeginMs = 50;
constexpr int kGpuHolds = 3;

namespace gl {

enum Role : int { QpL0 = 1, QpL1, MenuL0, MenuL1, PanRing, Mark, HomeRing, Peek, Item0, Toast = Item0 + 16, Glow0, Glow1, Roles = Glow1 };

constexpr int kItems = 8;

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
