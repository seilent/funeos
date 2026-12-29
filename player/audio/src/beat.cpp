#include "beat.h"
#include <algorithm>
#include <cmath>
#include "engine.h"
#include "stretch.h"

namespace fa {

namespace {

constexpr int kLagLo = 30, kLagHi = 100, kMultiples = 4, kRiseSide = 50, kFolds = 32, kNear = 6;
constexpr float kTapHz = 150, kQuiet = 1e-12f, kClear = 3, kHeld = 1.8f, kShare = 0.6f, kSameTempo = 0.015f, kSamePair = 0.012f;
constexpr double kNearMs = 60, kDriftMs = 25, kAheadMs = 20000, kKeepMs = 12000;
constexpr int kNeedHalf = 4, kNeedOther = 3, kLeastBeats = 8;

uint8_t level(float e)
{
    return e <= 1e-12f ? 0 : uint8_t(std::clamp(8 * (std::log2(e) + 31), 0.f, 255.f));
}

float at_lag(const std::vector<float>& v, float lag)
{
    size_t i = size_t(lag);
    float f = lag - float(i);
    return i + 1 < v.size() ? v[i] * (1 - f) + v[i + 1] * f : 0;
}

float fold(const std::vector<float>& rise, float period, float& phase)
{
    float h[kFolds] = {}, s[kFolds], all = 0;
    for (size_t i = 0; i < rise.size(); i++) {
        if (rise[i] <= 0)
            continue;
        float t = float(i) / period, f = (t - std::floor(t)) * kFolds, w = f - std::floor(f);
        int b = int(f) % kFolds;
        h[b] += rise[i] * (1 - w);
        h[(b + 1) % kFolds] += rise[i] * w;
        all += rise[i];
    }
    if (all <= 0)
        return 0;
    int at = 0;
    for (int b = 0; b < kFolds; b++) {
        s[b] = (h[(b + kFolds - 1) % kFolds] + 2 * h[b] + h[(b + 1) % kFolds]) / 4;
        at = s[b] > s[at] ? b : at;
    }
    float l = s[(at + kFolds - 1) % kFolds], r = s[(at + 1) % kFolds], d = l - 2 * s[at] + r;
    phase = (float(at) + (d < 0 ? 0.5f * (l - r) / d : 0)) / kFolds * period;
    phase += phase < 0 ? period : 0;
    return s[at] * kFolds / all;
}

float share(const std::vector<float>& rise, double from, const BeatGrid& g, double& off)
{
    double near[2 * kNear + 1] = {}, all = 0, best = -1;
    for (size_t i = 0; i < rise.size(); i++) {
        if (rise[i] <= 0)
            continue;
        all += rise[i];
        int k = int(std::lround(g.off(from + double(i) * kBeatHopMs) / kBeatHopMs));
        if (std::abs(k) <= kNear)
            near[k + kNear] += rise[i];
    }
    if (all <= 0)
        return 0;
    for (int k = 1; k < 2 * kNear; k++)
        if (double w = near[k - 1] + near[k] + near[k + 1]; w > best) {
            best = w;
            off = w > 0 ? (k - kNear + (near[k + 1] - near[k - 1]) / w) * kBeatHopMs : 0;
        }
    return float(best / all);
}

}

double BeatGrid::off(double ms) const
{
    double d = std::fmod(ms - at, period);
    d += d < 0 ? period : 0;
    return d > period / 2 ? d - period : d;
}

bool BeatTap::open(const RecHeader& r)
{
    const PcmFormat& f = r.fmt;
    if (r.kind != REC_DATA || !r.frames || !f.rate || !f.channels || !r.speed || (f.pad & kDopFlag) ||
        (f.bytes != 2 && f.bytes != 4) || r.gain_q == kXfadeGain) {
        on_ = false;
        return false;
    }
    uint64_t gap = r.start_frame > next_ ? r.start_frame - next_ : next_ - r.start_frame;
    if (!on_ || r.track != track_ || f.rate != rate_ || r.speed != speed_ || gap > f.rate / 50) {
        on_ = true;
        track_ = r.track;
        rate_ = f.rate;
        speed_ = r.speed;
        for (stride_ = 1; rate_ / stride_ > 25000; stride_ *= 2)
            continue;
        k_ = 1 - std::exp(-2 * float(M_PI) * kTapHz * float(stride_) / float(rate_));
        a_ = b_ = low_ = high_ = 0;
        skip_ = hop_ = n_ = 0;
        ms_ = uint32_t(r.start_frame * 1000 / rate_);
        left_ = std::max(1u, uint32_t(uint64_t(rate_) * kBeatHopMs * kStretchUnity / 1000 / speed_));
    }
    next_ = r.start_frame + uint64_t(r.frames) * speed_ / kStretchUnity;
    return true;
}

bool BeatTap::run(const RecHeader& r, const uint8_t* pcm, uint32_t& at)
{
    const uint32_t ch = r.fmt.channels, two = ch > 1, end = at + std::min(r.frames - at, left_);
    const float scale = (r.fmt.bytes == 2 ? 1 / 65536.f : 1 / 4294967296.f) * (two ? 1 : 2);
    float a = a_, b = b_, low = low_, high = high_;
    auto sum = [&](auto* s) {
        uint32_t i = at + skip_;
        for (; i < end; i += stride_) {
            float x = (float(s[size_t(i) * ch]) + (two ? float(s[size_t(i) * ch + 1]) : 0)) * scale;
            a += k_ * (x - a);
            b += k_ * (a - b);
            low += b * b;
            high += (x - a) * (x - a);
            n_++;
        }
        skip_ = i - end;
    };
    if (r.fmt.bytes == 2)
        sum(reinterpret_cast<const int16_t*>(pcm));
    else
        sum(reinterpret_cast<const int32_t*>(pcm));
    a_ = a;
    b_ = b;
    low_ = low;
    high_ = high;
    left_ -= end - at;
    at = end;
    return !left_;
}

BeatHop BeatTap::hop()
{
    const float n = float(std::max(1u, n_));
    BeatHop h{track_, ms_ + hop_ * kBeatHopMs, level(low_ / n), level(high_ / n)};
    low_ = high_ = 0;
    a_ = std::abs(a_) < kQuiet ? 0 : a_;
    b_ = std::abs(b_) < kQuiet ? 0 : b_;
    n_ = 0;
    hop_++;
    const uint64_t each = uint64_t(rate_) * kBeatHopMs * kStretchUnity / speed_;
    left_ = std::max(1u, uint32_t(each * (hop_ + 1) / 1000 - each * hop_ / 1000));
    return h;
}

std::vector<float> beat_rises(const uint8_t* low, const uint8_t* high, int n)
{
    std::vector<float> up(size_t(n), 0), out(size_t(n), 0);
    auto rise = [](const uint8_t* e) {
        return e[0] > 60 ? float(std::clamp(e[0] - std::max({e[-1] - 2, int(e[-2]), int(e[-3])}), 0, 40)) : 0.f;
    };
    for (int i = 3; i < n; i++)
        up[size_t(i)] = 1.5f * rise(low + i) + rise(high + i);
    double sum = 0;
    for (int i = 0; i < std::min(n, kRiseSide); i++)
        sum += up[size_t(i)];
    for (int i = 0; i < n; i++) {
        sum += i + kRiseSide < n ? up[size_t(i + kRiseSide)] : 0;
        sum -= i > kRiseSide ? up[size_t(i - kRiseSide - 1)] : 0;
        out[size_t(i)] = std::max(0.f, up[size_t(i)] - float(sum / (2 * kRiseSide + 1)));
    }
    return out;
}

BeatFit beat_fit(const std::vector<float>& rise)
{
    const int n = int(rise.size());
    BeatFit out;
    std::vector<float> w(rise), same(size_t(kLagHi) * kMultiples + 4, 0);
    double power = 0;
    for (float x : rise)
        power += x * x;
    if (power <= 0 || n < int(same.size()))
        return out;
    for (size_t i = 1; i + 1 < rise.size(); i++)
        w[i] = (rise[i - 1] + 2 * rise[i] + rise[i + 1]) / 4;
    for (int lag = kLagLo; lag < int(same.size()); lag++) {
        float s = 0;
        for (int i = lag; i < n; i++)
            s += w[size_t(i)] * w[size_t(i - lag)];
        same[size_t(lag)] = float(s / float(n - lag) * n / power);
    }
    auto score = [&](float lag) {
        float s = 0, o = std::log2(lag / 50);
        for (int k = 1; k <= kMultiples; k++)
            s += at_lag(same, lag * float(k));
        return s * std::exp(-0.5f * o * o / 0.49f);
    };
    float lag = 0, most = 0, l = score(kLagLo), m = score(kLagLo + 0.25f);
    for (float p = kLagLo + 0.25f; p < kLagHi; p += 0.25f) {
        float r = score(p + 0.25f);
        if (m >= l && m > r && m > most) {
            most = m;
            lag = p;
        }
        l = m;
        m = r;
    }
    if (lag <= 0)
        return out;
    for (float p = lag * (1 - kSameTempo); p <= lag * (1 + kSameTempo); p += lag * lag / float(n) / 6) {
        float at = 0, q = fold(rise, p, at);
        if (q > out.clear)
            out = {p * kBeatHopMs, at * kBeatHopMs, q};
    }
    return out;
}

bool BeatTracker::window(uint32_t from_ms, const uint8_t* low, const uint8_t* high, int n)
{
    const std::vector<float> rise = beat_rises(low, high, n);
    const BeatFit f = beat_fit(rise);
    const double from = from_ms, mid = from + n * kBeatHopMs / 2.0;
    clear_ = f.clear;
    auto settle = [&](double at, double off) {
        double beats = std::round((at - first_) / grid_.period);
        if (beats < kLeastBeats || mid - set_ < kKeepMs)
            return false;
        double p = grid_.period + (at - first_ - beats * grid_.period) / beats;
        if (std::abs(off + (p - grid_.period) * kAheadMs / grid_.period) < kDriftMs)
            return false;
        grid_ = {at, p};
        set_ = mid;
        return true;
    };
    if (grid_.on()) {
        double off = 0, own = 0, none = 0;
        float held = share(rise, from, grid_, off);
        if (f.period > 0)
            own = share(rise, from, {from + f.phase, f.period}, none);
        if (held * grid_.period / (3 * kBeatHopMs) >= kHeld && held >= kShare * own) {
            half_ = other_ = 0;
            had_ = {};
            return settle(mid - grid_.off(mid) + off, off);
        }
    }
    if (f.clear < kClear) {
        had_ = {};
        return false;
    }
    const double at = from + f.phase + std::round((mid - from - f.phase) / f.period) * f.period;
    if (grid_.on() && std::abs(f.period / grid_.period - 1) < kSameTempo) {
        double off = grid_.off(at);
        if (std::abs(off) < kNearMs) {
            half_ = other_ = 0;
            had_ = f;
            had_at_ = at;
            return settle(at, off);
        }
        half_ = std::abs(std::abs(off) - grid_.period / 2) < kNearMs ? half_ + 1 : 0;
        if (half_ > 0 && half_ < kNeedHalf) {
            had_ = f;
            had_at_ = at;
            return false;
        }
    } else {
        half_ = 0;
    }
    bool pair = had_.clear > 0 && std::abs(f.period / had_.period - 1) < kSameTempo;
    if (pair) {
        double beats = std::round((at - had_at_) / f.period), p = beats > 0 ? (at - had_at_) / beats : 0;
        pair = p > 0 && at - had_at_ < kKeepMs && std::abs(p / f.period - 1) < kSamePair;
        if (pair && (!grid_.on() || ++other_ >= kNeedOther)) {
            grid_ = {at, p};
            first_ = had_at_;
            set_ = mid;
            half_ = other_ = 0;
            had_ = f;
            had_at_ = at;
            return true;
        }
    }
    other_ = pair ? other_ : 0;
    had_ = f;
    had_at_ = at;
    return false;
}

void BeatSong::start(uint32_t track)
{
    *this = {};
    track_ = track;
}

void BeatSong::hop(const BeatHop& h)
{
    if (h.ms != next_) {
        low_.clear();
        high_.clear();
        fresh_ = kBeatFresh;
    }
    next_ = h.ms + kBeatHopMs;
    low_.push_back(h.low);
    high_.push_back(h.high);
    fresh_++;
    if (low_.size() >= size_t(kBeatWindow + kBeatFresh)) {
        low_.erase(low_.begin(), low_.begin() + kBeatFresh);
        high_.erase(high_.begin(), high_.begin() + kBeatFresh);
    }
}

BeatSong::Window BeatSong::take()
{
    Window w;
    w.track = track_;
    w.from = next_ - kBeatWindow * kBeatHopMs;
    w.low.assign(low_.end() - kBeatWindow, low_.end());
    w.high.assign(high_.end() - kBeatWindow, high_.end());
    w.state = state_;
    fresh_ = 0;
    return w;
}

void BeatSong::put(const Window& w)
{
    if (w.track == track_)
        state_ = w.state;
}

}
