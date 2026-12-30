#include "xfeed.h"

#include <cmath>

namespace fa {

namespace {

constexpr int32_t kOutMax = (1 << 28) - 1;
constexpr uint32_t kRemMask = 0x7fffffffu;
constexpr int64_t kHalfQ32 = int64_t{1} << 31;
constexpr int64_t kHalfMix = int64_t{1} << (kXfeedFrac - 1);
constexpr uint32_t kRateMin = 8000;
constexpr uint32_t kRateMax = 768000;
constexpr double kPi = 3.14159265358979323846;
constexpr double kQ31 = 2147483648.0;
constexpr double kQ32 = 4294967296.0;

struct Strength {
    double down_db;
    double direct;
    double late;
    double corner_hz;
};

constexpr Strength kStrengths[kXfeedPresets] = {
    {1.5, 0.025, 0.224, 685.0},
    {1.5, 0.095, 0.210, 825.0},
    {1.5, 0.100, 0.262, 1895.0},
};

int32_t to_fixed(double v, double scale)
{
    return static_cast<int32_t>(std::floor(v * scale + 0.5));
}

inline int32_t hold_out(int32_t v)
{
    if (v > kOutMax) {
        return kOutMax;
    }
    if (v < -kOutMax) {
        return -kOutMax;
    }
    return v;
}

inline int32_t hold_share(int32_t v)
{
    if (v < 0) {
        return 0;
    }
    return v > kXfeedUnity ? kXfeedUnity : v;
}

inline int32_t next_share(int32_t share, int32_t step)
{
    if (step >= 0) {
        return share > kXfeedUnity - step ? kXfeedUnity : share + step;
    }
    const int32_t next = share + step;
    return next < 0 ? 0 : next;
}

inline int32_t blend(int32_t dry, int32_t wet, int32_t share)
{
    return dry + static_cast<int32_t>((int64_t{wet - dry} * share + kHalfMix) >> kXfeedFrac);
}

__attribute__((always_inline)) inline void wet_frame(const XfeedCoef& c, XfeedState& s, int32_t& left, int32_t& right)
{
    const int32_t diff = left - right;
    const int32_t sum = left + right;
    const int64_t first = int64_t{c.in_q31} * (diff - s.low) - int64_t{c.back_q31} * s.band + s.band_rem;
    const int32_t w1 = static_cast<int32_t>(first >> 31);
    s.band_rem = static_cast<uint32_t>(first) & kRemMask;
    const int64_t second = int64_t{c.loop_q31} * (s.band + w1) + s.low_rem;
    const int32_t w2 = static_cast<int32_t>(second >> 31);
    s.low_rem = static_cast<uint32_t>(second) & kRemMask;
    const int32_t low = s.low + w2;
    s.band += 2 * w1;
    s.low = low + w2;
    const int64_t mid = int64_t{c.mid_q32} * sum + kHalfQ32;
    const int64_t side = int64_t{c.side_q32} * diff - int64_t{c.low_q32} * low;
    left = hold_out(static_cast<int32_t>((mid + side) >> 32));
    right = hold_out(static_cast<int32_t>((mid - side) >> 32));
}

}

bool xfeed_design(int strength, uint32_t rate, XfeedCoef& out)
{
    if (strength < 1 || strength > kXfeedPresets || rate < kRateMin || rate > kRateMax) {
        return false;
    }
    const Strength& s = kStrengths[strength - 1];
    const double k = kPi * s.corner_hz / rate;
    const double damp = k * (k + std::sqrt(2.0));
    const double c = 1.0 / (1.0 + damp);
    const double gain = std::pow(10.0, -s.down_db / 20.0);
    out.rate = rate;
    out.in_q31 = to_fixed(k * c, kQ31);
    out.back_q31 = to_fixed(damp * c, kQ31);
    out.loop_q31 = to_fixed(k, kQ31);
    out.mid_q32 = to_fixed(gain * 0.5, kQ32);
    out.side_q32 = to_fixed(gain * (0.5 - s.direct), kQ32);
    out.low_q32 = to_fixed(gain * s.late, kQ32);
    return true;
}

void xfeed_reset(XfeedState& st)
{
    st = XfeedState{};
}

int32_t xfeed_step(uint32_t rate)
{
    const uint64_t span = uint64_t{rate} * kXfeedRampMs;
    const uint64_t full = uint64_t{kXfeedUnity} * 1000;
    if (span <= 1000) {
        return kXfeedUnity;
    }
    return static_cast<int32_t>((full + span - 1) / span);
}

int32_t xfeed_run(const XfeedCoef& c, XfeedState& st, int32_t* buf, uint32_t frames, int32_t mix_q,
                  int32_t mix_step_q)
{
    const XfeedCoef k = c;
    XfeedState s = st;
    int32_t share = hold_share(mix_q);
    int32_t* p = buf;
    uint32_t n = frames;
    while (n != 0 && (share != kXfeedUnity || mix_step_q < 0)) {
        const int32_t dry_left = p[0];
        const int32_t dry_right = p[1];
        int32_t left = dry_left;
        int32_t right = dry_right;
        wet_frame(k, s, left, right);
        p[0] = blend(dry_left, left, share);
        p[1] = blend(dry_right, right, share);
        share = next_share(share, mix_step_q);
        p += 2;
        --n;
    }
    while (n != 0) {
        wet_frame(k, s, p[0], p[1]);
        p += 2;
        --n;
    }
    st = s;
    return share;
}

}
