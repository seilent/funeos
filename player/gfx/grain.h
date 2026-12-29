#pragma once
#include <cstdint>
#include <random>

namespace fd {

constexpr uint32_t kGrainEveryMin = 16;
constexpr int kGrainMax = 2048, kGrainScale = 2;

constexpr uint32_t grain_mode(uint32_t every, uint32_t lo) { return every << 16 | lo; }

constexpr uint32_t grain_every(uint32_t mode) { return mode >> 16; }

template <class Put> void grain_each(int w, int h, uint32_t mode, Put put)
{
    std::mt19937 rng(0x6d76u);
    uint32_t every = grain_every(mode), lo = mode & 0xFF;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++)
            if (rng() % every == 0)
                put(x, y, (uint8_t)(lo + rng() % (256 - lo)));
}

}
