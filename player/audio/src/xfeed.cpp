#include "xfeed.h"
#include <cmath>
#include <cstring>
#include "eq.h"

namespace fa {

const XfeedPreset kXfeedPreset[kXfeedPresets] = {{700, 4.5}, {700, 6.0}, {650, 9.5}};

XfeedParams xfeed_params(const XfeedPreset& p)
{
    XfeedParams r;
    double gb_lo = p.level * -5.0 / 6.0 - 3.0, gb_hi = p.level / 6.0 - 3.0;
    r.g_lo = pow(10, gb_lo / 20.0);
    r.g_hi = 1.0 - pow(10, gb_hi / 20.0);
    r.fc_lo = p.fc;
    r.fc_hi = p.fc * pow(2.0, (gb_lo - 20.0 * log10(r.g_hi)) / 12.0);
    r.gain = 1.0 / (1.0 - r.g_hi + r.g_lo);
    return r;
}

bool xfeed_design(const XfeedPreset& p, uint32_t rate, XfeedCoef& out)
{
    if (!rate)
        return false;
    const double pi = 3.14159265358979323846, one = double(kXfeedUnity);
    XfeedParams k = xfeed_params(p);
    double xl = exp(-2 * pi * k.fc_lo / rate), xh = exp(-2 * pi * k.fc_hi / rate);
    out.rate = rate;
    out.lo_b1 = int32_t(lrint(xl * one));
    out.hi_b1 = int32_t(lrint(xh * one));
    out.hi_a0 = int32_t(lrint(k.gain * (1 - k.g_hi * (1 - xh)) * one));
    double dl = one - out.lo_b1, dh = one - out.hi_b1;
    out.lo_a0 = int32_t(lrint(k.gain * k.g_lo * dl));
    out.hi_a1 = int32_t(lrint((1.0 - out.lo_a0 / dl) * dh)) - out.hi_a0;
    return true;
}

void xfeed_reset(XfeedState& st)
{
    memset(&st, 0, sizeof st);
}

int32_t xfeed_step(uint32_t rate)
{
    uint32_t n = rate * uint32_t(kXfeedRampMs) / 1000;
    return n ? int32_t((uint32_t(kXfeedUnity) + n - 1) / n) : kXfeedUnity;
}

namespace {

template <bool Ramp>
int32_t run(const XfeedCoef& c, XfeedState& st, int32_t* p, uint32_t frames, int32_t mix_q, int32_t mix_step_q)
{
    constexpr int F = kXfeedFrac;
    constexpr uint32_t mask = (uint32_t(1) << F) - 1;
    const int64_t la = c.lo_a0, lb = c.lo_b1, ha = c.hi_a0, h1 = c.hi_a1, hb = c.hi_b1;
    int32_t lo0 = st.lo[0], lo1 = st.lo[1], hi0 = st.hi[0], hi1 = st.hi[1], in0 = st.in[0], in1 = st.in[1];
    uint32_t le0 = st.lo_err[0], le1 = st.lo_err[1], he0 = st.hi_err[0], he1 = st.hi_err[1];
    int64_t mix = mix_q;
    for (uint32_t i = 0; i < frames; i++, p += 2) {
        int32_t x0 = p[0], x1 = p[1];
        int64_t t = la * x0 + lb * lo0 + le0;
        le0 = uint32_t(t) & mask;
        lo0 = clamp_sig(t >> F);
        t = la * x1 + lb * lo1 + le1;
        le1 = uint32_t(t) & mask;
        lo1 = clamp_sig(t >> F);
        t = ha * x0 + h1 * in0 + hb * hi0 + he0;
        he0 = uint32_t(t) & mask;
        hi0 = clamp_sig(t >> F);
        t = ha * x1 + h1 * in1 + hb * hi1 + he1;
        he1 = uint32_t(t) & mask;
        hi1 = clamp_sig(t >> F);
        in0 = x0;
        in1 = x1;
        int32_t w0 = clamp_sig(int64_t(hi0) + lo1), w1 = clamp_sig(int64_t(hi1) + lo0);
        if (!Ramp) {
            p[0] = w0;
            p[1] = w1;
            continue;
        }
        p[0] = int32_t(x0 + ((int64_t(w0) - x0) * mix >> F));
        p[1] = int32_t(x1 + ((int64_t(w1) - x1) * mix >> F));
        mix += mix_step_q;
        mix = mix < 0 ? 0 : mix > kXfeedUnity ? kXfeedUnity : mix;
    }
    st.lo[0] = lo0;
    st.lo[1] = lo1;
    st.hi[0] = hi0;
    st.hi[1] = hi1;
    st.in[0] = in0;
    st.in[1] = in1;
    st.lo_err[0] = le0;
    st.lo_err[1] = le1;
    st.hi_err[0] = he0;
    st.hi_err[1] = he1;
    return int32_t(mix);
}

}

int32_t xfeed_run(const XfeedCoef& c, XfeedState& st, int32_t* p, uint32_t frames, int32_t mix_q, int32_t mix_step_q)
{
    if (mix_q == kXfeedUnity && mix_step_q >= 0)
        return run<false>(c, st, p, frames, mix_q, mix_step_q);
    return run<true>(c, st, p, frames, mix_q, mix_step_q);
}

}
