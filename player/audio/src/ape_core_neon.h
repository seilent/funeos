#pragma once

#if defined(__ARM_NEON)

#include <arm_neon.h>
#include <cstdint>

namespace fa {

namespace {

using Step = int8_t;

enum class Way { Hold, Raise, Lower };

struct Sums16 {
    int32x4_t a, b, c, d;
};

[[gnu::always_inline]] inline int32x4_t add_low(int32x4_t s, int16x8_t w, int16x8_t y)
{
    return vmlal_s16(s, vget_low_s16(w), vget_low_s16(y));
}

[[gnu::always_inline]] inline int32x4_t add_high(int32x4_t s, int16x8_t w, int16x8_t y)
{
#if defined(__aarch64__)
    return vmlal_high_s16(s, w, y);
#else
    return vmlal_s16(s, vget_high_s16(w), vget_high_s16(y));
#endif
}

[[gnu::always_inline]] inline int32x4_t mul_high(int16x8_t w, int16x8_t y)
{
#if defined(__aarch64__)
    return vmull_high_s16(w, y);
#else
    return vmull_s16(vget_high_s16(w), vget_high_s16(y));
#endif
}

template <Way D>
[[gnu::always_inline]] inline int16x8_t moved(int16x8_t w, int8x8_t g)
{
    if constexpr (D == Way::Hold)
        return w;
    return D == Way::Raise ? vaddw_s8(w, g) : vsubw_s8(w, g);
}

struct Newest {
    int16x8_t older, newer;

    [[gnu::always_inline]] inline void load(const int16_t* w)
    {
        older = vld1q_s16(w);
        newer = vld1q_s16(w + 8);
    }

    [[gnu::always_inline]] inline void store(int16_t* w) const
    {
        vst1q_s16(w, older);
        vst1q_s16(w + 8, newer);
    }

    [[gnu::always_inline]] inline uint32_t sum(const int16_t* y) const
    {
        const int16x8_t p = vld1q_s16(y), q = vld1q_s16(y + 8);
        const int32x4_t low = add_low(vmull_s16(vget_low_s16(older), vget_low_s16(p)), newer, q);
        const int32x4_t high = add_high(mul_high(older, p), newer, q);
        const int32x4_t t = vaddq_s32(low, high);
        const int32x2_t u = vadd_s32(vget_low_s32(t), vget_high_s32(t));
        return uint32_t(vget_lane_s32(vpadd_s32(u, u), 0));
    }

    [[gnu::always_inline]] inline void move(const Step* g, int32_t i)
    {
        if (!i)
            return;
        const int8x16_t turn = vdupq_n_s8(int8_t(i >> 31));
        const int8x16_t s = vsubq_s8(veorq_s8(vld1q_s8(g), turn), turn);
        older = vaddw_s8(older, vget_low_s8(s));
        newer = vaddw_s8(newer, vget_high_s8(s));
    }
};

template <Way D, Way E>
[[gnu::always_inline]] inline void eight_twice(Sums16& s, int16_t* __restrict w, const int16_t* __restrict y,
                                               const Step* __restrict g, int16x8_t& y0, int8x8_t& g0)
{
    const int16x8_t w0 = vld1q_s16(w), y1 = vld1q_s16(y + 8);
    const int8x8_t g1 = vld1_s8(g + 8);
    s.a = add_low(s.a, w0, y0);
    s.b = add_high(s.b, w0, y0);
    const int16x8_t w1 = moved<D>(w0, g0), v = vextq_s16(y0, y1, 1);
    s.c = add_low(s.c, w1, v);
    s.d = add_high(s.d, w1, v);
    vst1q_s16(w, moved<E>(w1, vext_s8(g0, g1, 1)));
    y0 = y1;
    g0 = g1;
}

template <uint32_t N, Way D, Way E>
[[gnu::noinline]] uint64_t pass_twice(int16_t* __restrict w, const int16_t* __restrict y, const Step* __restrict g)
{
    static_assert(N % 16 == 0, "taps");
    const int32x4_t zero = vdupq_n_s32(0);
    Sums16 s{zero, zero, zero, zero};
    int16x8_t y0 = vld1q_s16(y);
    int8x8_t g0 = vld1_s8(g);
    for (const int16_t* end = w + N; w != end; w += 16, y += 16, g += 16) {
        eight_twice<D, E>(s, w, y, g, y0, g0);
        eight_twice<D, E>(s, w + 8, y + 8, g + 8, y0, g0);
    }
    const int32x4_t now = vaddq_s32(s.a, s.b), next = vaddq_s32(s.c, s.d);
    const int32x2_t t = vpadd_s32(vadd_s32(vget_low_s32(now), vget_high_s32(now)),
                                  vadd_s32(vget_low_s32(next), vget_high_s32(next)));
    return uint64_t(uint32_t(vget_lane_s32(t, 1))) << 32 | uint32_t(vget_lane_s32(t, 0));
}

template <uint32_t N>
[[gnu::always_inline]] inline uint64_t two_blocks(int16_t* w, const int16_t* y, const Step* g, int32_t i, int32_t next)
{
    if constexpr (N == 0)
        return 0;
    if (!i && !next)
        return pass_twice<N, Way::Hold, Way::Hold>(w, y, g);
    if (!i)
        return next > 0 ? pass_twice<N, Way::Hold, Way::Raise>(w, y, g) : pass_twice<N, Way::Hold, Way::Lower>(w, y, g);
    if (!next)
        return i > 0 ? pass_twice<N, Way::Raise, Way::Hold>(w, y, g) : pass_twice<N, Way::Lower, Way::Hold>(w, y, g);
    if (i > 0 && next > 0)
        return pass_twice<N, Way::Raise, Way::Raise>(w, y, g);
    if (i > 0)
        return pass_twice<N, Way::Raise, Way::Lower>(w, y, g);
    if (next > 0)
        return pass_twice<N, Way::Lower, Way::Raise>(w, y, g);
    return pass_twice<N, Way::Lower, Way::Lower>(w, y, g);
}

}

}

#endif
