#pragma once
#include <cstdint>

namespace fa {

constexpr uint8_t kDopFlag = 4;
constexpr int kDsdShift = 3;
constexpr int kDsdClasses = 5;

struct PcmFormat {
    uint32_t rate = 0;
    uint8_t channels = 0;
    uint8_t bytes = 0;
    uint8_t bits = 0;
    uint8_t pad = 0;
};

inline int dsd_class(const PcmFormat& f)
{
    return (f.pad >> kDsdShift) & 7;
}

inline bool one_stream(const PcmFormat& a, const PcmFormat& b)
{
    return a.rate == b.rate && a.channels == b.channels && (a.pad & kDopFlag) == (b.pad & kDopFlag) &&
           dsd_class(a) == dsd_class(b);
}

inline bool joinable(const PcmFormat& a, const PcmFormat& b)
{
    return a.bytes == b.bytes && one_stream(a, b);
}

inline uint32_t frame_bytes(const PcmFormat& f)
{
    return uint32_t(f.channels) * f.bytes;
}

}
