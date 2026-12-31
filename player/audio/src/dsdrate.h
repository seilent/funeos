#pragma once
#include <algorithm>
#include <cstdint>

#include "../../board/board.h"
#include "dsd512fir.h"
#include "format.h"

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

constexpr uint32_t dsd_mix_rate(uint32_t top)
{
    return top > fd::board::kMixRateMax && top > 44100 ? dsd_mix_rate(top / 2) : top;
}

constexpr uint32_t kDsdOut441 = dsd_out_rate(352800), kDsdOut48 = dsd_out_rate(384000);
static_assert(!fd::board::kPcmRateMax || (kDsdOut441 <= fd::board::kPcmRateMax && kDsdOut48 <= fd::board::kPcmRateMax),
              "both DSD families convert at or under the PCM ceiling");
constexpr uint32_t kDsdMix441 = dsd_mix_rate(352800), kDsdMix48 = dsd_mix_rate(384000);
constexpr uint32_t kDsdMaxStep = 16;
constexpr bool kDsdPipeHalf = kDsdOut441 > 176400;

constexpr uint32_t kFirTaps = sizeof kDsd512Fir / sizeof kDsd512Fir[0];
constexpr uint32_t kFirHalfTaps = sizeof kDsd512FirHalf / sizeof kDsd512FirHalf[0];
static_assert(kFirTaps % 32 == 0 && kFirHalfTaps % 32 == 0, "each half of the taps fills whole table pairs");

constexpr const double* fir512(uint32_t k, uint32_t d)
{
    return k < 8 || d >= 4 ? nullptr : d >= 2 ? kDsd512FirHalf : kDsd512Fir;
}

constexpr uint32_t table_bytes(uint32_t k, uint32_t d)
{
    if (fir512(k, d))
        return (d >= 2 ? kFirHalfTaps : kFirTaps) / 8;
    if (d >= 4)
        return 56 * k;
    if (d >= 2)
        return k >= 4 ? 80 : k >= 2 ? 40 : 24;
    return k >= 4 ? 48 : k >= 2 ? 32 : 24;
}

inline uint32_t dsd_decim(uint32_t dsd_rate, DsdPcm pcm)
{
    bool f441 = dsd_rate % 2822400 == 0;
    uint32_t d = f441 ? 352800 / kDsdOut441 : 384000 / kDsdOut48;
    uint32_t k = dsd_rate_ratio(dsd_rate);
    if (pcm == DsdPcm::Pipe)
        return k <= 4 ? std::max<uint32_t>(d, 2) : d;
    if (pcm == DsdPcm::Full)
        return d;
    uint32_t m = f441 ? 352800 / kDsdMix441 : 384000 / kDsdMix48;
    while (m > d && k * m > kDsdMaxStep)
        m /= 2;
    return m;
}

inline uint32_t dsd_pcm_rate(uint32_t dsd_rate, DsdPcm pcm)
{
    if (!dsd_rate_ratio(dsd_rate))
        return 0;
    return (dsd_rate % 2822400 == 0 ? 352800 : 384000) / dsd_decim(dsd_rate, pcm);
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
