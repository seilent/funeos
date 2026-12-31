#include "resample.h"
#include "eq.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <cstring>
#if defined(__ARM_NEON)
#include <arm_neon.h>
#endif

namespace fa {

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kCut = 0.92;
constexpr uint32_t kWideMin = 44100, kWideMax = 64000;
struct RsWindow {
    uint32_t taps;
    double beta, cut;
};
constexpr RsWindow kLinkRows[] = {{104, 9, 0.95}, {kRsLinkTaps, 9, 0.96}};
constexpr RsWindow kFullRows[] = {{kRsLowTaps, 8, 0.96}, {72, 9.5, 1}};
constexpr int32_t kHalfRow[] = {330440768, -83705882, 28135041, -7640220, 1205749};
constexpr auto kBessel = [] {
    std::array<double, 20> q{};
    for (size_t k = 0; k < q.size(); k++)
        q[k] = 0.25 / double((k + 1) * (k + 1));
    return q;
}();
constexpr uint32_t kHalfMinOut = 352800;

uint32_t gcd(uint32_t a, uint32_t b)
{
    while (b) {
        uint32_t t = a % b;
        a = b;
        b = t;
    }
    return a;
}

double bessel0(double x2)
{
    double s = 1, t = 1;
    for (double q : kBessel) {
        t *= x2 * q;
        s += t;
    }
    return s;
}

int32_t clamp32(int64_t v)
{
    return int32_t(v < INT32_MIN ? INT32_MIN : v > INT32_MAX ? INT32_MAX : v);
}

int32_t dot(const int32_t* c, const int32_t* x, uint32_t n)
{
    int64_t a = int64_t(1) << 29;
    for (uint32_t k = 0; k < n; k += 4) {
        a += int64_t(c[k]) * x[2 * k];
        a += int64_t(c[k + 1]) * x[2 * k + 2];
        a += int64_t(c[k + 2]) * x[2 * k + 4];
        a += int64_t(c[k + 3]) * x[2 * k + 6];
    }
    return clamp32(a >> 30);
}

template <uint32_t S>
int32_t fold(const int32_t* c, const int32_t* x, uint32_t h)
{
    int64_t a = int64_t(1) << 29;
    uint32_t k = 0, j = 4 * h;
    for (; k + 4 * S <= h; k += 4 * S, j -= 8 * S) {
        a += int64_t(c[k]) * (x[2 * k] + x[j]);
        a += int64_t(c[k + S]) * (x[2 * k + 2 * S] + x[j - 2 * S]);
        a += int64_t(c[k + 2 * S]) * (x[2 * k + 4 * S] + x[j - 4 * S]);
        a += int64_t(c[k + 3 * S]) * (x[2 * k + 6 * S] + x[j - 6 * S]);
    }
    for (; k < h; k += S, j -= 2 * S)
        a += int64_t(c[k]) * (x[2 * k] + x[j]);
    a += int64_t(c[h]) * x[2 * h];
    return clamp32(a >> 30);
}

int32_t half_row(const int32_t* c, const int32_t* x)
{
    int64_t a = int64_t(1) << 29;
    a += int64_t(c[0]) * (x[0] + x[124]);
    a += int64_t(c[2]) * (x[4] + x[120]);
    a += int64_t(c[4]) * (x[8] + x[116]);
    a += int64_t(c[6]) * (x[12] + x[112]);
    a += int64_t(c[8]) * (x[16] + x[108]);
    a += int64_t(c[10]) * (x[20] + x[104]);
    a += int64_t(c[12]) * (x[24] + x[100]);
    a += int64_t(c[14]) * (x[28] + x[96]);
    a += int64_t(c[16]) * (x[32] + x[92]);
    a += int64_t(c[18]) * (x[36] + x[88]);
    a += int64_t(c[20]) * (x[40] + x[84]);
    a += int64_t(c[22]) * (x[44] + x[80]);
    a += int64_t(c[24]) * (x[48] + x[76]);
    a += int64_t(c[26]) * (x[52] + x[72]);
    a += int64_t(c[28]) * (x[56] + x[68]);
    a += int64_t(c[30]) * (x[60] + x[64]);
    a += int64_t(c[31]) * x[62];
    return clamp32(a >> 30);
}

#if defined(__ARM_NEON)

constexpr bool kPairRows = true;

void fold_pair(const int32_t* c, const int32_t* f, const int32_t* b, uint32_t n, int64_t& l, int64_t& r)
{
    int64x2_t s0 = vdupq_n_s64(0), s1 = s0;
    for (uint32_t k = 0; k < n; k += 4, f += 8, b -= 8) {
        const int32x4_t w = vld1q_s32(c + k), q0 = vld1q_s32(b - 2), q1 = vld1q_s32(b - 6);
        const int32x4_t x0 = vaddq_s32(vld1q_s32(f), vextq_s32(q0, q0, 2));
        const int32x4_t x1 = vaddq_s32(vld1q_s32(f + 4), vextq_s32(q1, q1, 2));
        s0 = vmlal_lane_s32(s0, vget_low_s32(x0), vget_low_s32(w), 0);
        s1 = vmlal_lane_s32(s1, vget_high_s32(x0), vget_low_s32(w), 1);
        s0 = vmlal_lane_s32(s0, vget_low_s32(x1), vget_high_s32(w), 0);
        s1 = vmlal_lane_s32(s1, vget_high_s32(x1), vget_high_s32(w), 1);
    }
    s0 = vaddq_s64(s0, s1);
    l += vgetq_lane_s64(s0, 0);
    r += vgetq_lane_s64(s0, 1);
}

void dot_pair(const int32_t* c, const int32_t* x, uint32_t n, int64_t& l, int64_t& r)
{
    int64x2_t s0 = vdupq_n_s64(0), s1 = s0;
    for (uint32_t k = 0; k < n; k += 4, x += 8) {
        const int32x4_t w = vld1q_s32(c + k), x0 = vld1q_s32(x), x1 = vld1q_s32(x + 4);
        s0 = vmlal_lane_s32(s0, vget_low_s32(x0), vget_low_s32(w), 0);
        s1 = vmlal_lane_s32(s1, vget_high_s32(x0), vget_low_s32(w), 1);
        s0 = vmlal_lane_s32(s0, vget_low_s32(x1), vget_high_s32(w), 0);
        s1 = vmlal_lane_s32(s1, vget_high_s32(x1), vget_high_s32(w), 1);
    }
    s0 = vaddq_s64(s0, s1);
    l += vgetq_lane_s64(s0, 0);
    r += vgetq_lane_s64(s0, 1);
}

#else

constexpr bool kPairRows = false;

void fold_pair(const int32_t* c, const int32_t* f, const int32_t* b, uint32_t n, int64_t& l, int64_t& r)
{
    for (uint32_t k = 0; k < n; k++, f += 2, b -= 2) {
        l += int64_t(c[k]) * (f[0] + b[0]);
        r += int64_t(c[k]) * (f[1] + b[1]);
    }
}

void dot_pair(const int32_t* c, const int32_t* x, uint32_t n, int64_t& l, int64_t& r)
{
    for (uint32_t k = 0; k < n; k++, x += 2) {
        l += int64_t(c[k]) * x[0];
        r += int64_t(c[k]) * x[1];
    }
}

#endif

void plan(uint32_t in_rate, uint32_t out_rate, uint32_t& l, uint32_t& m, uint32_t& taps)
{
    uint32_t g = gcd(in_rate, out_rate);
    l = out_rate / g;
    m = in_rate / g;
    if (l > kRsMaxPhases) {
        uint64_t best_err = UINT32_MAX, best_l = 1;
        for (uint32_t cl = 1; cl <= kRsMaxPhases; cl++) {
            uint32_t cm = uint32_t((uint64_t(cl) * in_rate + out_rate / 2) / out_rate);
            if (!cm)
                continue;
            uint64_t err = uint64_t(std::llabs(int64_t(cl) * in_rate - int64_t(cm) * out_rate));
            if (err * best_l < best_err * cl) {
                best_err = err;
                best_l = cl;
                l = cl;
                m = cm;
            }
        }
        uint32_t r = gcd(l, m);
        l /= r;
        m /= r;
    }
    taps = std::min(kRsShortMax, std::max(kRsTaps, (kRsTaps * in_rate / out_rate + 7) & ~7u));
}

}

Resampler::Resampler(uint32_t coef_cap, bool half, bool sig, bool later, RsForm form)
    : cap_(coef_cap), half_rows_(half), sig_(sig), form_(form)
{
    if (!later)
        alloc();
}

void Resampler::alloc()
{
    if (!coef_)
        coef_ = static_cast<int32_t*>(calloc(cap_, sizeof(int32_t)));
    if (!buf_)
        buf_ = static_cast<int32_t*>(calloc(1, buf_bytes()));
}

Resampler::~Resampler()
{
    free(coef_);
    free(buf_);
}

void Resampler::design(uint32_t phases, uint32_t taps, uint32_t rows, double fc, double beta)
{
    const double beta2 = beta * beta, whole = bessel0(beta2);
    const double a1 = 0.48829, a2 = 0.14128, a3 = 0.01168, a0 = 1.0 - a1 - a2 - a3;
    double half = double(taps / 2 - 1);
    double s_p = sin(kPi * fc * half), c_p = cos(kPi * fc * half);
    double ws_p = sin(2 * kPi * half / taps), wc_p = cos(2 * kPi * half / taps);
    double ds_s = sin(kPi * fc / phases), dc_s = cos(kPi * fc / phases);
    double dw_s = sin(2 * kPi / (double(taps) * phases)), dw_c = cos(2 * kPi / (double(taps) * phases));
    double ks_s = sin(-kPi * fc), kc_s = cos(-kPi * fc);
    double kw_s = sin(-2 * kPi / taps), kw_c = cos(-2 * kPi / taps);
    double row[kRsMaxTaps];
    for (uint32_t p = 0; p < rows; p++) {
        double s = s_p, c = c_p, ws = ws_p, wc = wc_p;
        double sum = 0;
        for (uint32_t k = 0; k < taps; k++) {
            double u = double(p) / phases + half - double(k);
            double sinc = std::fabs(u) < 1e-9 ? 1.0 : s / (kPi * fc * u);
            double w = a0 + a1 * wc + a2 * (2 * wc * wc - 1) + a3 * (4 * wc * wc * wc - 3 * wc);
            if (beta > 0)
                w = bessel0(beta2 * std::max(0.0, 1 - 4 * u * u / (double(taps) * taps))) / whole;
            if (std::fabs(u) >= taps / 2.0)
                w = 0;
            row[k] = fc * sinc * w;
            sum += row[k];
            double ns = s * kc_s + c * ks_s, nc = c * kc_s - s * ks_s;
            s = ns;
            c = nc;
            double nws = ws * kw_c + wc * kw_s, nwc = wc * kw_c - ws * kw_s;
            ws = nws;
            wc = nwc;
        }
        int32_t* out = coef_ + size_t(p) * taps;
        int64_t total = 0;
        uint32_t peak = 0;
        for (uint32_t k = 0; k < taps; k++) {
            out[k] = int32_t(std::lround(row[k] / sum * double(1 << 30)));
            total += out[k];
            if (std::abs(out[k]) > std::abs(out[peak]))
                peak = k;
        }
        out[peak] += int32_t((int64_t(1) << 30) - total);
        double ns = s_p * dc_s + c_p * ds_s, nc = c_p * dc_s - s_p * ds_s;
        s_p = ns;
        c_p = nc;
        double nws = ws_p * dw_c + wc_p * dw_s, nwc = wc_p * dw_c - ws_p * dw_s;
        ws_p = nws;
        wc_p = nwc;
    }
}

bool Resampler::fits(uint32_t in_rate, uint32_t out_rate, uint32_t coef_cap)
{
    if (!in_rate || !out_rate)
        return false;
    if (in_rate == out_rate)
        return true;
    uint32_t l = 0, m = 0, taps = 0;
    plan(in_rate, out_rate, l, m, taps);
    return l <= kRsMaxPhases && size_t(l) * taps <= coef_cap;
}

bool Resampler::setup(uint32_t in_rate, uint32_t out_rate)
{
    if (active_ && !servo_ && !twice_ && in_rate == in_rate_ && out_rate == out_rate_) {
        reset();
        return true;
    }
    servo_ = twice_ = exact_ = false;
    drift_ = 0;
    in_rate_ = in_rate;
    out_rate_ = out_rate;
    halves_ = 0;
    if (!in_rate || !out_rate || in_rate == out_rate) {
        active_ = false;
        reset();
        return in_rate && out_rate;
    }
    uint32_t l = 0, m = 0, taps = 0;
    if (form_ == RsForm::Link && out_rate <= kWideMax)
        for (; halves_ < kRsHalves && in_rate % 2 == 0 && in_rate / 2 > out_rate / 5 * 9; halves_++)
            in_rate /= 2;
    plan(in_rate, out_rate, l, m, taps);
    if (l > kRsMaxPhases || size_t(l) * taps > cap_) {
        halves_ = 0;
        active_ = false;
        return false;
    }
    const uint32_t low = std::min(in_rate, out_rate);
    double cut = kCut, beta = 0;
    if (form_ != RsForm::Short && low <= kWideMax) {
        const RsWindow& w = (form_ == RsForm::Link ? kLinkRows : kFullRows)[low >= kWideMin];
        uint32_t n = (uint32_t(uint64_t(w.taps) * in_rate / low) + 7) & ~7u;
        n = std::min(std::min(n, kRsMaxTaps), (cap_ / l) & ~7u);
        if (n > taps) {
            taps = n;
            cut = w.cut;
            beta = w.beta;
        }
    }
    phases_ = l;
    taps_ = taps;
    ahead_ = taps / 2;
    den_ = l;
    step_q_ = m / l;
    step_r_ = m % l;
    bool hb = half_rows_ && in_rate == 2 * out_rate && out_rate >= kHalfMinOut;
    design(l, taps_, l, (hb ? 1.0 : cut) * double(low) / double(in_rate), hb ? 0 : beta);
    fold_ = l == 1 && !coef_[taps_ - 1];
    for (uint32_t k = 0; fold_ && k < taps_ / 2 - 1; k++)
        fold_ = coef_[k] == coef_[taps_ - 2 - k];
    half_ = fold_ && hb;
    for (uint32_t k = 1; half_ && k < taps_ / 2 - 1; k += 2)
        half_ = !coef_[k];
    active_ = true;
    reset();
    return true;
}

bool Resampler::setup_twice(uint32_t in_rate, const FilterRow& row)
{
    active_ = false;
    if (!in_rate || !row.taps || 2 * row.taps > cap_)
        return false;
    servo_ = half_ = exact_ = false;
    drift_ = 0;
    in_rate_ = in_rate;
    out_rate_ = 2 * in_rate;
    phases_ = den_ = 2;
    taps_ = row.taps;
    ahead_ = row.ahead;
    step_q_ = 0;
    step_r_ = 1;
    memcpy(coef_, row.coef, size_t(2) * taps_ * sizeof(int32_t));
    fold_ = ahead_ != 0;
    twice_ = active_ = true;
    reset();
    return true;
}

bool Resampler::steps(uint32_t& out, uint32_t& in) const
{
    if (!active_ || servo_)
        return false;
    out = den_;
    in = step_q_ * den_ + step_r_;
    return true;
}

bool Resampler::setup_servo(uint32_t rate, bool exact)
{
    if ((kRsServoPhases + 1) * kRsServoTaps > cap_)
        return false;
    bool same = active_ && servo_ && rate == in_rate_;
    in_rate_ = out_rate_ = rate;
    servo_ = true;
    exact_ = exact;
    fold_ = half_ = twice_ = false;
    phases_ = kRsServoPhases;
    taps_ = kRsServoTaps;
    ahead_ = taps_ / 2;
    den_ = kRsServoScale;
    if (!same)
        design(kRsServoPhases, taps_, kRsServoPhases + 1, kCut);
    active_ = true;
    set_drift(0);
    reset();
    return true;
}

void Resampler::set_drift(int32_t ppb)
{
    drift_ = ppb;
    int64_t step = int64_t(den_) + (int64_t(den_) * ppb + (ppb >= 0 ? 500000000 : -500000000)) / 1000000000;
    step_q_ = uint32_t(step / den_);
    step_r_ = uint32_t(step % den_);
}

void Resampler::reset()
{
    frac_ = 0;
    uint32_t pre = taps_ ? back() : 0;
    memset(buf_, 0, size_t(pre) * 2 * sizeof(int32_t));
    pos_ = have_ = pre;
    for (uint32_t s = 0; s < halves_; s++) {
        half_have_[s] = 0;
        memset(half_room(s), 0, size_t(kRsHalfTaps / 2) * 2 * sizeof(int32_t));
        half_have_[s] = kRsHalfTaps / 2;
    }
}

void Resampler::compact()
{
    uint32_t s = std::min(pos_ - back(), have_);
    if (!s)
        return;
    memmove(buf_, buf_ + size_t(s) * 2, size_t(have_ - s) * 2 * sizeof(int32_t));
    have_ -= s;
    pos_ -= s;
}

uint32_t Resampler::halve(uint32_t s, uint32_t n)
{
    const uint32_t have = half_have_[s] + n;
    half_have_[s] = 0;
    int32_t* b = half_room(s);
    int32_t* out = s + 1 < halves_ ? half_room(s + 1) : buf_ + size_t(have_) * 2;
    uint32_t at = 0, made = 0;
    for (; at + kRsHalfTaps <= have; at += 2, made++)
        for (uint32_t c = 0; c < 2; c++) {
            const int32_t* x = b + size_t(at) * 2 + c;
            int64_t a = (int64_t(x[18]) + 1) * (1 << 29);
            a += int64_t(kHalfRow[0]) * (x[16] + x[20]);
            a += int64_t(kHalfRow[1]) * (x[12] + x[24]);
            a += int64_t(kHalfRow[2]) * (x[8] + x[28]);
            a += int64_t(kHalfRow[3]) * (x[4] + x[32]);
            a += int64_t(kHalfRow[4]) * (x[0] + x[36]);
            *out++ = clamp32(a >> 30);
        }
    half_have_[s] = have - at;
    memmove(b, b + size_t(at) * 2, size_t(have - at) * 2 * sizeof(int32_t));
    return made;
}

void Resampler::put(const int32_t* in, uint32_t frames)
{
    memcpy(halves_ ? half_room(0) : buf_ + size_t(have_) * 2, in, size_t(frames) * 2 * sizeof(int32_t));
    for (uint32_t s = 0; s < halves_; s++)
        frames = halve(s, frames);
    have_ += frames;
}

uint32_t Resampler::flush(int32_t* out, uint32_t cap)
{
    if (!active_)
        return 0;
    uint32_t pad = ahead_;
    if (have_ + pad + kRsHalfTaps > kRsBufFrames)
        compact();
    for (uint32_t s = 0; s < halves_; s++) {
        uint32_t n = kRsHalfTaps / 2;
        memset(half_room(s), 0, size_t(n) * 2 * sizeof(int32_t));
        for (uint32_t k = s; k < halves_; k++)
            n = halve(k, n);
        have_ += n;
    }
    uint32_t end = have_;
    memset(buf_ + size_t(have_) * 2, 0, size_t(pad) * 2 * sizeof(int32_t));
    have_ += pad;
    uint32_t made = produce(out, cap, end);
    reset();
    return made;
}

void Resampler::cut(uint32_t frames)
{
    have_ -= std::min(frames, have_);
}

int32_t* Resampler::window(uint32_t& room)
{
    room = kRsBufFrames - have_;
    return buf_ + size_t(have_) * 2;
}

uint32_t Resampler::commit(uint32_t frames, int32_t* out, uint32_t cap)
{
    have_ += frames;
    uint32_t made = produce(out, cap, UINT32_MAX);
    compact();
    return made;
}

uint32_t Resampler::preview(uint32_t frames, int32_t* out, uint32_t cap)
{
    if (!active_)
        return 0;
    uint32_t have = have_, pos = pos_, frac = frac_;
    have_ += frames;
    uint32_t made = produce(out, cap, UINT32_MAX);
    have_ = have;
    pos_ = pos;
    frac_ = frac;
    return made;
}

uint32_t Resampler::held_peak() const
{
    if (!active_)
        return 0;
    uint32_t top = 0;
    for (uint32_t i = (pos_ - back()) * 2; i < have_ * 2; i++)
        top = std::max(top, uint32_t(buf_[i] < 0 ? -int64_t(buf_[i]) : int64_t(buf_[i])));
    return top;
}

uint32_t Resampler::produce_half(int32_t* out, uint32_t cap, uint32_t end)
{
    const int32_t* c = coef_;
    const int32_t* b = buf_;
    const uint32_t have = have_, step = step_q_;
    const bool sig = sig_;
    uint32_t pos = pos_, made = 0;
    while (pos + 32 < have && pos < end && made < cap) {
        const int32_t* x = b + size_t(pos - 31) * 2;
        int32_t l = half_row(c, x);
        int32_t r = half_row(c, x + 1);
        out[2 * made] = sig ? clamp_sig(l) : l;
        out[2 * made + 1] = sig ? clamp_sig(r) : r;
        made++;
        pos += step;
    }
    pos_ = pos;
    return made;
}

uint32_t Resampler::produce_twice(int32_t* out, uint32_t cap, uint32_t end)
{
    const uint32_t t = taps_, mid = t / 2 - 1;
    uint32_t made = 0;
    while (pos_ + ahead_ < have_ && pos_ < end && made < cap) {
        const int32_t* x = buf_ + size_t(pos_ - back()) * 2;
        int32_t l = x[0], r = x[1];
        if (t > 1) {
            const int32_t* c = coef_ + size_t(frac_) * t;
            int64_t al = int64_t(1) << 29, ar = al;
            if (fold_) {
                fold_pair(c, x, x + size_t(t - 2 + frac_) * 2, t / 2, al, ar);
                if (!frac_) {
                    al -= int64_t(c[mid]) * x[2 * mid];
                    ar -= int64_t(c[mid]) * x[2 * mid + 1];
                }
            } else {
                dot_pair(c, x, t, al, ar);
            }
            l = clamp32(al >> 30);
            r = clamp32(ar >> 30);
        }
        out[2 * made] = sig_ ? clamp_sig(l) : l;
        out[2 * made + 1] = sig_ ? clamp_sig(r) : r;
        made++;
        pos_ += frac_;
        frac_ ^= 1;
    }
    return made;
}

uint32_t Resampler::produce_exact(int32_t* out, uint32_t cap, uint32_t end)
{
    uint32_t top = std::min(end, have_ > ahead_ ? have_ - ahead_ : 0);
    uint32_t made = pos_ < top ? std::min(cap, top - pos_) : 0;
    memcpy(out, buf_ + size_t(pos_) * 2, size_t(made) * 2 * sizeof(int32_t));
    pos_ += made;
    return made;
}

uint32_t Resampler::produce(int32_t* out, uint32_t cap, uint32_t end)
{
    if (exact_ && !frac_ && step_q_ == 1 && !step_r_)
        return produce_exact(out, cap, end);
    if (twice_)
        return produce_twice(out, cap, end);
    if (half_ && taps_ == 64)
        return produce_half(out, cap, end);
    uint32_t made = 0;
    const uint32_t t = taps_, back = t / 2 - 1;
    while (pos_ + t / 2 < have_ && pos_ < end && made < cap) {
        const int32_t* x = buf_ + size_t(pos_ - back) * 2;
        const int32_t* c = mix_;
        if (!servo_) {
            c = coef_ + size_t(frac_) * t;
        } else {
            uint32_t idx = frac_ >> kRsServoShift, mu = frac_ & ((1u << kRsServoShift) - 1);
            const int32_t* c0 = coef_ + size_t(idx) * t;
            const int32_t* c1 = c0 + t;
            for (uint32_t k = 0; k < t; k++)
                mix_[k] = c0[k] + int32_t((int64_t(c1[k] - c0[k]) * mu) >> kRsServoShift);
        }
        int32_t l, r;
        if (kPairRows && form_ != RsForm::Short) {
            int64_t al = int64_t(1) << 29, ar = al;
            dot_pair(c, x, t, al, ar);
            l = clamp32(al >> 30);
            r = clamp32(ar >> 30);
        } else {
            l = fold_ ? (half_ ? fold<2>(c, x, back) : fold<1>(c, x, back)) : dot(c, x, t);
            r = fold_ ? (half_ ? fold<2>(c, x + 1, back) : fold<1>(c, x + 1, back)) : dot(c, x + 1, t);
        }
        out[2 * made] = sig_ ? clamp_sig(l) : l;
        out[2 * made + 1] = sig_ ? clamp_sig(r) : r;
        made++;
        frac_ += step_r_;
        pos_ += step_q_;
        if (frac_ >= den_) {
            frac_ -= den_;
            pos_++;
        }
    }
    return made;
}

uint32_t Resampler::run(const int32_t* in, uint32_t frames, int32_t* out, uint32_t cap, uint32_t* used)
{
    if (!active_) {
        uint32_t n = std::min(frames, cap);
        memcpy(out, in, size_t(n) * 2 * sizeof(int32_t));
        if (used)
            *used = n;
        return n;
    }
    uint32_t made = 0, took = 0;
    while (took < frames && made < cap) {
        uint32_t n = std::min(frames - took, kRsBufFrames - have_);
        if (halves_)
            n = std::min(n, kRsHalfChunk);
        put(in + size_t(took) * 2, n);
        took += n;
        made += produce(out + size_t(made) * 2, cap - made, UINT32_MAX);
        compact();
        if (!n)
            break;
    }
    made += produce(out + size_t(made) * 2, cap - made, UINT32_MAX);
    compact();
    if (used)
        *used = took;
    return made;
}

}
