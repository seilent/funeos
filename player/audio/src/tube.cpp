#include "tube.h"
#include <cstring>
#include "eq.h"
#include "tube_tables.h"

namespace fa {

TubeKernel tube_kernel(uint32_t)
{
    return TubeKernel::TwoStages;
}

int tube_rung(int drive, int k)
{
    if (drive < 1 || drive > kTubeDrives)
        return -1;
    int l = drive + 1 + k;
    return l < 0 ? 0 : l >= kTubeLevels ? kTubeLevels - 1 : l;
}

bool tube_coef(int level, uint32_t rate, TubeCoef& out)
{
    return tube_coef_as(level, rate, tube_kernel(rate), out);
}

bool tube_coef_as(int level, uint32_t rate, TubeKernel kernel, TubeCoef& out)
{
    if (level < 0 || level >= kTubeLevels || kernel > TubeKernel::OneStage)
        return false;
    int stages = kernel == TubeKernel::OneStage ? 1 : 2;
    for (int r = 0; r < kEqRates; r++) {
        if (kTubeRates[r] != rate)
            continue;
        out.rate = rate;
        out.kc = kTubeKc[r];
        out.kd = kTubeKd[r];
        out.shift = uint8_t(3 + stages - level);
        out.kernel = kernel;
        return true;
    }
    return false;
}

void tube_reset(TubeState& st)
{
    memset(&st, 0, sizeof st);
}

int32_t tube_step(uint32_t rate)
{
    uint32_t n = rate * uint32_t(kTubeRampMs) / 1000;
    return n ? int32_t((uint32_t(kTubeUnity) + n - 1) / n) : kTubeUnity;
}

uint64_t tube_table_hash()
{
    uint64_t h = 0xcbf29ce484222325ull;
    auto add = [&h](const int32_t* t, int n) {
        const uint8_t* b = reinterpret_cast<const uint8_t*>(t);
        for (int i = 0; i < 4 * n; i++) {
            h ^= b[i];
            h *= 0x100000001b3ull;
        }
    };
    add(kTubeT1, 2 * kTubeN1);
    add(kTubeT2, 2 * kTubeN2);
    return h;
}

namespace {

constexpr int32_t kW1Lo = -(kTubeI0 << 18), kW1Hi = (kTubeN1 - 1 - kTubeI0) << 18;
constexpr int32_t kW2Lo = -(kTubeJ0 << 20), kW2Hi = (kTubeN2 - 1 - kTubeJ0) << 20;
static_assert(2 * (int64_t(kSigMax) << (kTubeLevels - 3)) <= INT32_MAX, "the right shift range check fits int32");

inline int32_t hi(int32_t a, int32_t b)
{
    return int32_t((int64_t(a) * b) >> 32);
}

template <int Stages, bool Ramp, bool Right>
int32_t run(const TubeCoef& c, TubeState& st, int32_t* buf, uint32_t frames, int32_t mix_q, int32_t mix_step_q)
{
    const int sh = c.shift, kc = c.kc, kd = c.kd, lsh = Right ? 0 : sh - 3, rs = Right ? 3 - sh : 0, osh = 32 - sh;
    const int32_t rnd = (1 << sh) >> 1, cm = (1 << kc) - 1, dm = (1 << kd) - 1;
    const int32_t om = Right ? kSigMax << rs : kSigMax >> (lsh > 0 ? lsh : 0), rr = Right ? 1 << (rs - 1) : 0;
    const int64_t ornd = int64_t(1) << (osh - 1);
    const int32_t* t1 = kTubeT1 + 2 * kTubeI0;
    const int32_t* t2 = kTubeT2 + 2 * kTubeJ0;
    int64_t mix = mix_q;
    for (int ch = 0; ch < 2; ch++) {
        TubeChannel s = st.ch[ch];
        int32_t *p = buf + ch, *end = p + 2 * size_t(frames);
        mix = mix_q;
        for (; p != end; p += 2) {
            int32_t x = *p;
            int32_t w = ((x + rnd) >> sh) - s.vk1;
            w = w < kW1Lo ? kW1Lo : w > kW1Hi ? kW1Hi : w;
            const int32_t* t = t1 + 2 * (w >> 18);
            int32_t d = t[0] + hi(t[1], int32_t((uint32_t(w) << 14) >> 1));
            int32_t u = hi(d, kTubeC1) - s.vk1 + s.ek1;
            s.vk1 += u >> kc;
            s.ek1 = u & cm;
            int32_t q = s.y1 + s.ed1;
            int32_t y = d - s.x1 + s.y1 - (q >> kd);
            s.ed1 = q & dm;
            s.x1 = d;
            s.y1 = y;
            int32_t o;
            if (Stages == 1) {
                o = clamp_sig((int64_t(y) * kTubeK1 + ornd) >> osh);
            } else {
                w = y + s.vk2;
                w = w < kW2Lo ? kW2Lo : w > kW2Hi ? kW2Hi : w;
                t = t2 + 2 * (w >> 20);
                int32_t v = t[0] + hi(t[1], int32_t((uint32_t(w) << 12) >> 1));
                u = hi(v, kTubeC2) - s.vk2 + s.ek2;
                s.vk2 += u >> kc;
                s.ek2 = u & cm;
                q = s.y2 + s.ed2;
                int32_t y2 = int32_t(uint32_t(v) - uint32_t(s.x2) + uint32_t(s.y2) - uint32_t(q >> kd));
                s.ed2 = q & dm;
                s.x2 = v;
                s.y2 = y2;
                if (uint32_t(y2) + uint32_t(om) > 2u * uint32_t(om))
                    o = y2 < 0 ? -kSigMax : kSigMax;
                else
                    o = Right ? (y2 + rr) >> rs : int32_t(uint32_t(y2) << lsh);
            }
            if (!Ramp) {
                *p = o;
                continue;
            }
            *p = int32_t(x + ((int64_t(o - x) * int32_t(mix)) >> kTubeFrac));
            mix += mix_step_q;
            mix = mix < 0 ? 0 : mix > kTubeUnity ? kTubeUnity : mix;
        }
        st.ch[ch] = s;
    }
    return int32_t(mix);
}

}

int32_t tube_run(const TubeCoef& c, TubeState& st, int32_t* p, uint32_t frames, int32_t mix_q, int32_t mix_step_q)
{
    bool plain = mix_q == kTubeUnity && mix_step_q >= 0, one = c.kernel == TubeKernel::OneStage, right = c.shift < 3;
    if (one)
        return plain ? run<1, false, false>(c, st, p, frames, mix_q, mix_step_q)
                     : run<1, true, false>(c, st, p, frames, mix_q, mix_step_q);
    if (right)
        return plain ? run<2, false, true>(c, st, p, frames, mix_q, mix_step_q)
                     : run<2, true, true>(c, st, p, frames, mix_q, mix_step_q);
    return plain ? run<2, false, false>(c, st, p, frames, mix_q, mix_step_q)
                 : run<2, true, false>(c, st, p, frames, mix_q, mix_step_q);
}

}
