#include "stretch.h"
#include <algorithm>
#include <cstdlib>
#include <cstring>

namespace fa {

namespace {

constexpr uint32_t kFine = 3;
constexpr uint32_t kRun = 16;

inline int32_t hi16(int16_t v)
{
    return v;
}

inline int32_t hi16(int32_t v)
{
    return v >> 16;
}

inline int16_t mix(int16_t a, int16_t b, int32_t w)
{
    return int16_t((int32_t(a) * (32768 - w) + int32_t(b) * w + 16384) >> 15);
}

inline int32_t mix(int32_t a, int32_t b, int32_t w)
{
    return int32_t((int64_t(a) * (32768 - w) + int64_t(b) * w + 16384) >> 15);
}

template <typename T>
int32_t box(const T* p, uint32_t n)
{
    int32_t s = 0;
    for (uint32_t i = 0; i < n; i++)
        s += hi16(p[i]);
    return s;
}

uint32_t amdf(const int32_t* y, uint32_t n, uint32_t lag, uint32_t bound)
{
    const int32_t* z = y + lag;
    uint32_t d = 0;
    for (uint32_t i = 0; i < n; i += kRun) {
        uint32_t e = std::min(n, i + kRun);
        for (uint32_t k = i; k < e; k++)
            d += uint32_t(std::abs(y[k] - z[k]));
        if (d >= bound)
            return d;
    }
    return d;
}

template <typename T>
uint32_t amdf_full(const T* x, uint32_t ch, uint32_t n, uint32_t lag, uint32_t bound)
{
    const T* z = x + size_t(lag) * ch;
    uint32_t d = 0;
    for (uint32_t i = 0; i < n; i += kRun) {
        uint32_t e = std::min(n, i + kRun);
        if (ch == 1) {
            for (uint32_t k = i; k < e; k++)
                d += uint32_t(std::abs(hi16(x[k]) - hi16(z[k])));
        } else {
            for (uint32_t k = 2 * i; k < 2 * e; k += 2)
                d += uint32_t(std::abs(hi16(x[k]) + hi16(x[k + 1]) - hi16(z[k]) - hi16(z[k + 1])));
        }
        if (d >= bound)
            return d;
    }
    return d;
}

struct Layout {
    uint32_t d1, d2, lo2, hi2, need, cap;
    size_t at1, n1, bytes;
};

Layout layout(uint32_t rate, uint32_t fb)
{
    Layout l;
    l.d1 = std::max<uint32_t>(1, (rate + 6000) / 12000);
    l.d2 = 3 * l.d1;
    l.hi2 = (rate + kStretchPitchLo * l.d2 - 1) / (kStretchPitchLo * l.d2);
    l.lo2 = std::max<uint32_t>(2, rate / (kStretchPitchHi * l.d2));
    l.need = (2 * l.hi2 + 4) * l.d2;
    l.cap = l.need + 2 * kStretchBlock;
    l.at1 = (size_t(l.cap) * fb + 3) & ~size_t(3);
    l.n1 = l.d1 > 1 ? l.cap / l.d1 + 1 : 0;
    l.bytes = l.at1 + (l.n1 + l.cap / l.d2 + 1) * sizeof(int32_t);
    return l;
}

}

Stretch::Stretch()
{
    bytes_ = layout(kStretchRateMax, 2 * 4).bytes;
    in_ = new uint8_t[bytes_];
}

Stretch::~Stretch()
{
    delete[] in_;
}

bool Stretch::fits(const PcmFormat& f, uint32_t speed)
{
    return speed >= kStretchMin && speed <= kStretchMax && speed != kStretchUnity && f.rate >= kStretchRateMin &&
           f.rate <= kStretchRateMax && (f.channels == 1 || f.channels == 2) && (f.bytes == 2 || f.bytes == 4) &&
           !(f.pad & kDopFlag) && !dsd_class(f);
}

bool Stretch::open(const PcmFormat& f, uint32_t speed)
{
    speed_ = kStretchUnity;
    reset();
    if (!fits(f, speed))
        return false;
    uint32_t fb = frame_bytes(f);
    Layout l = layout(f.rate, fb);
    y1_ = reinterpret_cast<int32_t*>(in_ + l.at1);
    y2_ = y1_ + l.n1;
    used_ = l.bytes;
    fmt_ = f;
    fb_ = fb;
    cap_ = l.cap;
    need_ = l.need;
    d1_ = l.d1;
    d2_ = l.d2;
    lo2_ = l.lo2;
    hi2_ = l.hi2;
    speed_ = speed;
    return true;
}

void Stretch::reset()
{
    rd_ = wr_ = n1_ = n2_ = rest_ = 0;
    tail_ = false;
    err_ = 0;
    phase_ = Phase::Pick;
    left_ = from_ = to_ = next_ = fade_ = at_ = step_ = 0;
    wrote_ = src_ = 0;
}

uint32_t Stretch::held() const
{
    uint64_t at = src_ / kStretchUnity;
    return at < wrote_ ? uint32_t(wrote_ - at) : 0;
}

void Stretch::compact()
{
    bool fade = phase_ == Phase::Lead || phase_ == Phase::Fade;
    uint32_t base = fade ? std::min(rd_, std::min(from_, to_)) : rd_;
    uint32_t s = base / d2_ * d2_;
    if (!s)
        return;
    uint32_t s1 = s / d1_, s2 = s / d2_;
    memmove(in_, in_ + size_t(s) * fb_, size_t(wr_ - s) * fb_);
    if (d1_ > 1) {
        memmove(y1_, y1_ + s1, size_t(n1_ - s1) * sizeof(int32_t));
        n1_ -= s1;
    }
    memmove(y2_, y2_ + s2, size_t(n2_ - s2) * sizeof(int32_t));
    rd_ -= s;
    wr_ -= s;
    n2_ -= s2;
    if (fade) {
        from_ -= s;
        to_ -= s;
        next_ -= s;
    }
}

uint8_t* Stretch::input(uint32_t& room)
{
    room = 0;
    if (speed_ == kStretchUnity)
        return nullptr;
    if (cap_ - wr_ < kStretchBlock)
        compact();
    room = cap_ - wr_;
    return in_ + size_t(wr_) * fb_;
}

template <typename T>
void Stretch::decimate()
{
    const T* in = reinterpret_cast<const T*>(in_);
    const uint32_t ch = fmt_.channels;
    if (d1_ == 1) {
        for (; 3 * (n2_ + 1) <= wr_; n2_++)
            y2_[n2_] = box(in + size_t(3 * n2_) * ch, 3 * ch);
        return;
    }
    for (; (n1_ + 1) * d1_ <= wr_; n1_++)
        y1_[n1_] = box(in + size_t(n1_) * d1_ * ch, d1_ * ch);
    for (; 3 * (n2_ + 1) <= n1_; n2_++)
        y2_[n2_] = y1_[3 * n2_] + y1_[3 * n2_ + 1] + y1_[3 * n2_ + 2];
}

void Stretch::more()
{
    if (fmt_.bytes == 2)
        decimate<int16_t>();
    else
        decimate<int32_t>();
}

template <typename T>
uint32_t Stretch::search(uint32_t at) const
{
    const int32_t* y2 = y2_ + at / d2_;
    uint32_t l2 = lo2_, best = UINT32_MAX;
    for (uint32_t l = lo2_; l <= hi2_; l++) {
        uint32_t d = amdf(y2, hi2_, l, best);
        if (d < best) {
            best = d;
            l2 = l;
        }
    }
    const T* x = reinterpret_cast<const T*>(in_) + size_t(at) * fmt_.channels;
    uint32_t c1 = 3 * l2, l1 = c1;
    best = UINT32_MAX;
    for (uint32_t l = c1 - kFine; l <= c1 + kFine; l++) {
        uint32_t d = d1_ == 1 ? amdf_full(x, fmt_.channels, c1, l, best) : amdf(y1_ + at / d1_, c1, l, best);
        if (d < best) {
            best = d;
            l1 = l;
        }
    }
    uint32_t c0 = l1 * d1_, l0 = c0;
    best = UINT32_MAX;
    for (uint32_t l = c0 - d1_; l <= c0 + d1_; l++) {
        uint32_t d = amdf_full(x, fmt_.channels, c0, l, best);
        if (d < best) {
            best = d;
            l0 = l;
        }
    }
    return l0;
}

template <typename T>
uint32_t Stretch::produce(uint8_t* out, uint32_t cap)
{
    const uint32_t ch = fmt_.channels;
    const int32_t up = int32_t(speed_) - int32_t(kStretchUnity);
    const int32_t fade_err = speed_ > kStretchUnity ? int32_t(speed_) - 2 * int32_t(kStretchUnity) : int32_t(speed_);
    const T* in = reinterpret_cast<const T*>(in_);
    T* o = reinterpret_cast<T*>(out);
    uint32_t made = 0;
    while (made < cap) {
        if (phase_ == Phase::Copy || phase_ == Phase::Lead) {
            uint32_t n = std::min(std::min(left_, cap - made), wr_ - rd_);
            if (!n)
                break;
            memcpy(o + size_t(made) * ch, in + size_t(rd_) * ch, size_t(n) * fb_);
            rd_ += n;
            left_ -= n;
            made += n;
            err_ += int32_t(n) * up;
            if (!left_)
                phase_ = phase_ == Phase::Lead ? Phase::Fade : Phase::Pick;
            continue;
        }
        if (phase_ == Phase::Fade) {
            uint32_t n = std::min(fade_ - at_, cap - made);
            const T* a = in + size_t(from_ + at_) * ch;
            const T* b = in + size_t(to_ + at_) * ch;
            T* p = o + size_t(made) * ch;
            for (uint32_t t = 0; t < n; t++) {
                int32_t w = int32_t(((at_ + t) * step_) >> 16);
                for (uint32_t c = 0; c < ch; c++, a++, b++, p++)
                    *p = mix(*a, *b, w);
            }
            at_ += n;
            made += n;
            err_ += int32_t(n) * fade_err;
            if (at_ == fade_) {
                rd_ = next_;
                phase_ = Phase::Pick;
            }
            continue;
        }
        if (tail_) {
            if (!rest_)
                break;
            left_ = rest_;
            rest_ = 0;
            phase_ = Phase::Copy;
            continue;
        }
        if (up > 0 ? err_ < 0 : err_ > 0) {
            uint32_t d = uint32_t(up > 0 ? up : -up), e = uint32_t(err_ < 0 ? -err_ : err_);
            left_ = (e + d - 1) / d;
            phase_ = Phase::Copy;
            continue;
        }
        if (wr_ - rd_ < need_)
            break;
        uint32_t p = search<T>(rd_);
        fade_ = p;
        at_ = 0;
        step_ = (32768u << 16) / p;
        if (up > 0) {
            from_ = rd_;
            to_ = rd_ + p;
            next_ = rd_ + 2 * p;
            phase_ = Phase::Fade;
        } else {
            from_ = rd_ + p;
            to_ = rd_;
            next_ = rd_ + p;
            left_ = p;
            phase_ = Phase::Lead;
        }
    }
    src_ += uint64_t(made) * speed_;
    return made;
}

uint32_t Stretch::make(uint8_t* out, uint32_t cap)
{
    return fmt_.bytes == 2 ? produce<int16_t>(out, cap) : produce<int32_t>(out, cap);
}

uint32_t Stretch::run(uint32_t frames, uint8_t* out, uint32_t cap)
{
    if (speed_ == kStretchUnity)
        return 0;
    wr_ += frames;
    wrote_ += frames;
    more();
    return make(out, cap);
}

void Stretch::finish()
{
    tail_ = true;
    uint32_t r = wr_ - rd_;
    uint64_t end = wrote_ * kStretchUnity;
    uint32_t d = src_ < end ? uint32_t((end - src_ + speed_ - 1) / speed_) : 0;
    at_ = 0;
    if (d <= r) {
        uint32_t l = r - d;
        fade_ = std::min(l, d);
        from_ = rd_;
        to_ = rd_ + l;
        next_ = rd_ + l + fade_;
        rest_ = d - fade_;
        phase_ = fade_ ? Phase::Fade : Phase::Pick;
    } else {
        uint32_t m = std::min(d - r, r / 2);
        left_ = fade_ = m;
        from_ = rd_ + m;
        to_ = rd_;
        next_ = rd_ + m;
        rest_ = r - m;
        phase_ = m ? Phase::Lead : Phase::Pick;
    }
    if (fade_)
        step_ = (32768u << 16) / fade_;
}

uint32_t Stretch::drain(uint8_t* out, uint32_t cap)
{
    if (speed_ == kStretchUnity)
        return 0;
    uint32_t made = 0;
    if (!tail_) {
        made = make(out, cap);
        if (made == cap)
            return made;
        finish();
    }
    return made + make(out + size_t(made) * fb_, cap - made);
}

}
