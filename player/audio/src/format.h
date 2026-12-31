#pragma once
#include <cstdint>
#include <limits>

namespace fa {

constexpr uint8_t kDopFlag = 4;
constexpr int kDsdShift = 3;
constexpr int kDsdClasses = 5;
constexpr uint8_t kMp3Bytes = 4;
constexpr uint8_t kLossyBytes = 2;

enum class DsdPcm : uint8_t { Full, Mix, Pipe };

struct PcmFormat {
    uint32_t rate = 0;
    uint8_t channels = 0;
    uint8_t bytes = 0;
    uint8_t bits = 0;
    uint8_t pad = 0;
};

__attribute__((always_inline))
inline int dsd_class(const PcmFormat& f)
{
    return (f.pad >> kDsdShift) & 7;
}

__attribute__((always_inline))
inline bool one_stream(const PcmFormat& a, const PcmFormat& b)
{
    return a.rate == b.rate && a.channels == b.channels && (a.pad & kDopFlag) == (b.pad & kDopFlag) &&
           dsd_class(a) == dsd_class(b);
}

__attribute__((always_inline))
inline bool joinable(const PcmFormat& a, const PcmFormat& b)
{
    return a.bytes == b.bytes && one_stream(a, b);
}

inline uint32_t frame_bytes(const PcmFormat& f)
{
    return uint32_t(f.channels) * f.bytes;
}

inline uint8_t pcm_bytes(int bits)
{
    return bits <= 16 ? 2 : 4;
}

inline int32_t float_s32(bool minus, bool nan, int over, uint32_t top)
{
    if (nan)
        return 0;
    if (over >= 0)
        return minus ? std::numeric_limits<int32_t>::min() : std::numeric_limits<int32_t>::max();
    int32_t v = over > -32 ? int32_t(top >> (-1 - over)) : 0;
    return minus ? -v : v;
}

inline int32_t f32_s32(uint32_t b)
{
    int e = int(b >> 23 & 255);
    uint32_t m = b & 0x7fffff;
    return float_s32(b >> 31, e == 255 && m, e - 127, (m | 0x800000) << 7);
}

inline int32_t f64_s32(uint64_t b)
{
    int e = int(b >> 52 & 2047);
    uint64_t m = b & 0xfffffffffffff;
    return float_s32(b >> 63, e == 2047 && m, e - 1023, uint32_t((m | 0x10000000000000) >> 22));
}

inline uint8_t ape_bytes(int bits)
{
    return bits == 16 ? 2 : 4;
}

inline bool fade_fits(uint64_t len, uint64_t fade)
{
    return len >= 2 * fade;
}

}
