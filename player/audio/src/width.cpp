#include "width.h"

namespace fa {

WidthCoef width_coef(int percent)
{
    if (percent < 0 || percent > kWidthMax)
        percent = kWidthOff;
    int64_t den = percent > kWidthOff ? 2 * int64_t(percent) : 2 * int64_t(kWidthOff);
    return WidthCoef{int32_t((kWidthOff + percent) * int64_t(kWidthUnity) / den),
                     int32_t((kWidthOff - percent) * int64_t(kWidthUnity) / den)};
}

WidthCoef width_between(WidthCoef from, WidthCoef to, int32_t mix_q)
{
    int64_t a = from.a + ((int64_t(to.a) - from.a) * mix_q >> kWidthFrac);
    int64_t b = from.b + ((int64_t(to.b) - from.b) * mix_q >> kWidthFrac);
    int64_t over = (a < 0 ? -a : a) + (b < 0 ? -b : b) - kWidthUnity;
    if (over > 0)
        a += a < 0 ? over : -over;
    return WidthCoef{int32_t(a), int32_t(b)};
}

int32_t width_step(uint32_t rate)
{
    uint32_t n = rate * uint32_t(kWidthRampMs) / 1000;
    return n ? int32_t((uint32_t(kWidthUnity) + n - 1) / n) : kWidthUnity;
}

int32_t width_run(WidthCoef from, WidthCoef to, int32_t* p, uint32_t frames, int32_t mix_q, int32_t mix_step_q)
{
    constexpr int F = kWidthFrac;
    constexpr int64_t half = int64_t(1) << (F - 1);
    const int64_t ta = to.a, tb = to.b, fa_ = from.a, fb = from.b;
    if (mix_q == kWidthUnity && mix_step_q >= 0) {
        for (uint32_t i = 0; i < frames; i++, p += 2) {
            int64_t l = p[0], r = p[1];
            p[0] = int32_t((ta * l + tb * r + half) >> F);
            p[1] = int32_t((tb * l + ta * r + half) >> F);
        }
        return mix_q;
    }
    int64_t mix = mix_q;
    for (uint32_t i = 0; i < frames; i++, p += 2) {
        int64_t l = p[0], r = p[1];
        int32_t x0 = int32_t((fa_ * l + fb * r + half) >> F), x1 = int32_t((fb * l + fa_ * r + half) >> F);
        int32_t y0 = int32_t((ta * l + tb * r + half) >> F), y1 = int32_t((tb * l + ta * r + half) >> F);
        p[0] = int32_t(x0 + ((int64_t(y0) - x0) * mix >> F));
        p[1] = int32_t(x1 + ((int64_t(y1) - x1) * mix >> F));
        mix += mix_step_q;
        mix = mix < 0 ? 0 : mix > kWidthUnity ? kWidthUnity : mix;
    }
    return int32_t(mix);
}

}
