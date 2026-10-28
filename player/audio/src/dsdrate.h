#pragma once
#include <cstdint>

#include "../../board/board.h"

namespace fa {

inline uint32_t dsd_rate_ratio(uint32_t dsd_rate)
{
    uint32_t k = dsd_rate % 2822400 == 0 ? dsd_rate / 2822400 : dsd_rate % 3072000 == 0 ? dsd_rate / 3072000 : 0;
    return k == 1 || k == 2 || k == 4 || k == 8 ? k : 0;
}

constexpr uint32_t dsd_out_rate(uint32_t top)
{
    return fd::board::kPcmRateMax && top > fd::board::kPcmRateMax && top > 44100 ? dsd_out_rate(top / 2) : top;
}

constexpr uint32_t kDsdOut441 = dsd_out_rate(352800), kDsdOut48 = dsd_out_rate(384000);
static_assert(!fd::board::kPcmRateMax || (kDsdOut441 <= fd::board::kPcmRateMax && kDsdOut48 <= fd::board::kPcmRateMax),
              "both DSD families convert at or under the PCM ceiling");

inline uint32_t dsd_pcm_rate(uint32_t dsd_rate)
{
    return !dsd_rate_ratio(dsd_rate) ? 0 : dsd_rate % 2822400 == 0 ? kDsdOut441 : kDsdOut48;
}

inline uint32_t dsd_decim(uint32_t dsd_rate)
{
    return dsd_rate % 2822400 == 0 ? 352800 / kDsdOut441 : 384000 / kDsdOut48;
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
