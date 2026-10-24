#pragma once
#include <cstdint>

#include "../../board/board.h"

namespace fa {

inline uint32_t dsd_rate_ratio(uint32_t dsd_rate)
{
    uint32_t k = dsd_rate % 2822400 == 0 ? dsd_rate / 2822400 : dsd_rate % 3072000 == 0 ? dsd_rate / 3072000 : 0;
    return k == 1 || k == 2 || k == 4 || k == 8 ? k : 0;
}

inline uint32_t dsd_pcm_rate(uint32_t dsd_rate)
{
    return !dsd_rate_ratio(dsd_rate) ? 0 : dsd_rate % 2822400 == 0 ? 352800 : 384000;
}

constexpr uint8_t kDsdIdle = 0x69;

inline uint32_t dop_rate(uint32_t dsd_rate)
{
    uint32_t k = dsd_rate_ratio(dsd_rate);
    return dsd_rate % 2822400 == 0 && k && k <= 4 && dsd_rate / 16 <= fd::board::kDopMaxRate ? dsd_rate / 16 : 0;
}

inline uint8_t dop_marker(uint64_t frame)
{
    return frame & 1 ? 0xfa : 0x05;
}

}
