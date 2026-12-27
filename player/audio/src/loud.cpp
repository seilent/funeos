#include "loud.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace fa {

namespace {

constexpr uint32_t kKRate = 48000;
constexpr BiquadCoef kKShelf = {1.53512485958697, -2.69169618940638, 1.19839281085285, -1.69065929318241,
                                0.73248077421585};
constexpr BiquadCoef kKPass = {1.0, -2.0, 1.0, -1.99004745483398, 0.99007225036621};
constexpr int kPeakShift = 13;

bool k_section(const BiquadCoef& k, uint32_t rate, BiquadQ& q)
{
    double c = double(rate) / kKRate;
    double p2 = k.b0 - k.b1 + k.b2, p1 = 2 * (k.b0 - k.b2), p0 = k.b0 + k.b1 + k.b2;
    double q2 = 1 - k.a1 + k.a2, q1 = 2 * (1 - k.a2), q0 = 1 + k.a1 + k.a2;
    double n2 = p2 * c * c, n1 = p1 * c, d2 = q2 * c * c, d1 = q1 * c;
    double a0 = d2 + d1 + q0;
    BiquadCoef z{(n2 + n1 + p0) / a0, 2 * (p0 - n2) / a0, (n2 - n1 + p0) / a0, 2 * (q0 - d2) / a0,
                 (d2 - d1 + q0) / a0};
    return quantize_biquad(z, q, 2 * std::atan(std::sqrt(q0 / q2) / c), kLoudDirectDb);
}

double bin_power(int b) { return std::pow(10.0, (-70 + (b + 0.5) / 10 + 0.691) / 10); }

}

bool LoudMeter::start(uint32_t rate, uint32_t channels, uint64_t want)
{
    on_ = false;
    if (rate != row_rate_) {
        row_rate_ = 0;
        row_ = EqRateRow{};
        row_.rate = rate;
        row_.preamp_q = kUnityGain;
        for (const BiquadCoef& k : {kKShelf, kKPass}) {
            BiquadQ q;
            if (!k_section(k, rate, q))
                return false;
            q.slot = uint8_t(row_.count);
            row_.bq[row_.count++] = q;
        }
        row_rate_ = rate;
    }
    eq_reset(st_);
    rate_ = rate;
    channels_ = channels;
    want_ = want;
    count_ = 0;
    sum_ = 0;
    subs_ = 0;
    peak_ = 0;
    edge_ = rate / 10;
    std::fill(std::begin(bins_), std::end(bins_), 0u);
    on_ = true;
    return true;
}

void LoudMeter::feed(const void* pcm, uint32_t bytes, uint32_t frames, int32_t* work)
{
    const uint8_t* src = static_cast<const uint8_t*>(pcm);
    while (frames) {
        uint32_t n = std::min(frames, kLoudChunk), k = n * channels_;
        if (bytes == 2) {
            const int16_t* s = reinterpret_cast<const int16_t*>(src);
            for (uint32_t i = 0; i < k; i++)
                work[i] = int32_t(s[i]) * (1 << 12);
        } else {
            const int32_t* s = reinterpret_cast<const int32_t*>(src);
            for (uint32_t i = 0; i < k; i++)
                work[i] = s[i] >> 4;
        }
        for (uint32_t i = 0; i < k; i++)
            peak_ = std::max(peak_, uint32_t(std::abs(work[i])));
        eq_run(row_, st_, nullptr, work, n, channels_);
        for (uint32_t i = 0; i < n;) {
            uint32_t m = uint32_t(std::min<uint64_t>(n - i, edge_ - count_));
            const int32_t* w = work + size_t(i) * channels_;
            uint64_t s = 0;
            for (uint32_t j = 0; j < m * channels_; j++)
                s += uint64_t(int64_t(w[j]) * w[j]) >> 24;
            sum_ += s;
            count_ += m;
            i += m;
            if (count_ == edge_)
                close_sub();
        }
        src += size_t(k) * bytes;
        frames -= n;
    }
}

void LoudMeter::close_sub()
{
    part_[subs_ % 4] = sum_;
    sum_ = 0;
    subs_++;
    edge_ = uint64_t(subs_ + 1) * rate_ / 10;
    if (subs_ < 4)
        return;
    uint64_t e = part_[0] + part_[1] + part_[2] + part_[3];
    uint64_t n = uint64_t(subs_) * rate_ / 10 - uint64_t(subs_ - 4) * rate_ / 10;
    if (!e)
        return;
    double l = -0.691 + 10 * std::log10(double(e) * (channels_ == 1 ? 2 : 1) / (double(n) * double(1u << 30)));
    if (l > -70)
        bins_[std::min(kLoudBins - 1, int((l + 70) * 10))]++;
}

void LoudMeter::result(int16_t& lufs, uint16_t& peak) const
{
    peak = uint16_t((peak_ + (1u << kPeakShift) - 1) >> kPeakShift);
    double e = 0, n = 0;
    for (int b = 0; b < kLoudBins; b++)
        if (bins_[b]) {
            e += bins_[b] * bin_power(b);
            n += bins_[b];
        }
    if (!n) {
        lufs = kLoudSilent;
        return;
    }
    double gate = -0.691 + 10 * std::log10(e / n) - 10;
    e = n = 0;
    for (int b = 0; b < kLoudBins; b++)
        if (bins_[b] && -70 + (b + 0.5) / 10 > gate) {
            e += bins_[b] * bin_power(b);
            n += bins_[b];
        }
    lufs = int16_t(std::lround((-0.691 + 10 * std::log10(e / n)) * 100));
}

}
