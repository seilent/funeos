#pragma once
#include <cstdint>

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

}
