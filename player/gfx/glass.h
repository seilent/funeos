#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>

#include "../board/board.h"

namespace fd {

constexpr int glass_px(int v) { return board::kStyleUi ? v * board::kScreenW / 720 : v; }

constexpr float kGlassRail = 0.4f, kGlassLag = 0.42f, kGlassRun = 0.55f, kGlassWide = glass_px(27 * 52),
                kGlassPage = glass_px(680);
constexpr float kGlassFlat = 0.36f;
constexpr int kGlassTall = 96, kGlassGrain = 64;

struct GlassDrift {
    float x = 0, y = 0;
};

inline float glass_mirror(float v) { return v - 2 * std::max(v - 1, 0.0f) + 2 * std::max(v - 2, 0.0f); }

struct GlassPlate {
    float gain = 1, add[3] = {};
};

inline GlassPlate glass_plate(bool rail, float lit, uint32_t rgb, bool sung)
{
    GlassPlate p;
    float tint[3];
    for (int i = 0; i < 3; i++)
        tint[i] = (float)(rgb >> (16 - 8 * i) & 255) / 255;
    if (sung) {
        const float own = 0.45f + 0.3f * lit;
        p.gain = 1 - own;
        for (int i = 0; i < 3; i++)
            p.add[i] = tint[i] * own;
        return p;
    }
    const float gain = rail ? 0.3f : 0.98f, add = rail ? 0.32f : 0.0f;
    p.gain = gain + (0.25f - gain) * lit;
    for (int i = 0; i < 3; i++)
        p.add[i] = add + (0.75f * tint[i] - add) * lit;
    return p;
}

constexpr int glass_grain(int x, int y)
{
    int at = 0;
    for (int half = 0; half < 6; half++) {
        const int bx = x >> half & 1, by = y >> half & 1, px = (x & 63) >> (half + 1), py = (y & 63) >> (half + 1);
        uint32_t turn = (uint32_t)(px * 347 + py * 619 + half * 173 + 91);
        turn = (turn ^ turn >> 4) * turn;
        turn = (turn ^ turn >> 7) * 2741 >> 11 & (half ? 3u : 1u);
        at = at << 2 | (((bx ^ by) << 1 | by) ^ (int)turn);
    }
    return at >> 4;
}

inline float glass_ease(float x)
{
    x = std::clamp(x, 0.0f, 1.0f);
    return x * x * (3 - 2 * x);
}

inline float glass_open(bool rail, float level, float side, float v)
{
    return rail ? glass_ease((level * (1 + kGlassRail) - std::fabs(v - 0.55f)) / kGlassRail)
                : glass_ease((level * (1 + kGlassRun) - 1 + side) / kGlassRun);
}

struct GlassWay {
    float a = 1, to = 1;
};

inline GlassWay glass_way(float from, float to, float open)
{
    const float a = from * (1 - open) + to * open;
    return {a, a > 0 ? to * open / a : open};
}

inline uint32_t glass_between(uint32_t from, uint32_t to, float t)
{
    uint32_t rgb = 0;
    for (int sh = 16; sh >= 0; sh -= 8) {
        const float a = (float)(from >> sh & 255), b = (float)(to >> sh & 255);
        rgb |= (uint32_t)std::lround(std::clamp(a + (b - a) * t, 0.0f, 255.0f)) << sh;
    }
    return rgb;
}

inline uint32_t glass_rgb(const GlassPlate& p, float ground)
{
    uint32_t rgb = 0;
    for (float add : p.add)
        rgb = rgb << 8 | (uint32_t)std::lround(std::clamp(ground * p.gain + add, 0.0f, 1.0f) * 255);
    return rgb;
}

}
