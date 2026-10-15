#pragma once
#include <cstdint>

namespace fa {

constexpr uint8_t kDopFlag = 4;

struct PcmFormat {
    uint32_t rate = 0;
    uint8_t channels = 0;
    uint8_t bytes = 0;
    uint8_t bits = 0;
    uint8_t pad = 0;
};

inline bool joinable(const PcmFormat& a, const PcmFormat& b)
{
    return a.rate == b.rate && a.channels == b.channels && a.bytes == b.bytes && (a.pad & kDopFlag) == (b.pad & kDopFlag);
}

inline uint32_t frame_bytes(const PcmFormat& f)
{
    return uint32_t(f.channels) * f.bytes;
}

}
