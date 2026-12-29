#include "fxstage.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#ifdef __ARM_NEON
#include <arm_neon.h>
#endif

namespace fa {

namespace {

void to_float(const uint8_t* p, const PcmFormat& f, uint32_t n, float* out)
{
    uint32_t ch = f.channels, k = n * ch;
    float* w = ch == 1 ? out + n : out;
    if (f.bytes == 2) {
        for (uint32_t i = 0; i < k; i++) {
            int16_t v;
            memcpy(&v, p + size_t(i) * 2, 2);
            w[i] = float(v) * (1.0f / 32768.0f);
        }
    } else if (f.bytes == 3) {
        for (uint32_t i = 0; i < k; i++) {
            const uint8_t* b = p + size_t(i) * 3;
            int32_t v = int32_t(uint32_t(b[0]) << 8 | uint32_t(b[1]) << 16 | uint32_t(b[2]) << 24);
            w[i] = float(v) * (1.0f / 2147483648.0f);
        }
    } else {
        uint32_t i = 0;
#ifdef __ARM_NEON
        for (; i + 4 <= k; i += 4)
            vst1q_f32(w + i, vcvtq_n_f32_s32(vreinterpretq_s32_u8(vld1q_u8(p + size_t(i) * 4)), 31));
#endif
        for (; i < k; i++) {
            int32_t v;
            memcpy(&v, p + size_t(i) * 4, 4);
            w[i] = float(v) * (1.0f / 2147483648.0f);
        }
    }
    if (ch == 1)
        for (uint32_t i = 0; i < n; i++)
            out[i * 2] = out[i * 2 + 1] = w[i];
}

float weight(uint32_t at, uint32_t n)
{
    float t = float(at + 1) / float(n + 1);
    return t * t * (3.0f - 2.0f * t);
}

int32_t whole(float v)
{
    if (!(v > -1.0f))
        v = v <= -1.0f ? -1.0f : 0.0f;
    return v >= 1.0f ? INT32_MAX : int32_t(v * 2147483648.0f);
}

void put_whole(const float* in, uint32_t ch, uint32_t n, uint8_t* p)
{
    uint32_t i = 0;
#ifdef __ARM_NEON
    for (; i + 4 <= n; i += 4) {
        float32x4x2_t v = vld2q_f32(in + size_t(i) * 2);
        int32x4x2_t s{{vcvtq_n_s32_f32(v.val[0], 31), vcvtq_n_s32_f32(v.val[1], 31)}};
        if (ch == 2)
            vst2q_s32(reinterpret_cast<int32_t*>(p) + size_t(i) * 2, s);
        else
            vst1q_s32(reinterpret_cast<int32_t*>(p) + i, s.val[0]);
    }
#endif
    for (; i < n; i++)
        for (uint32_t c = 0; c < ch; c++) {
            int32_t s = whole(in[size_t(i) * 2 + c]);
            memcpy(p + (size_t(i) * ch + c) * 4, &s, 4);
        }
}

uint32_t asks(uint32_t filled)
{
    return std::max(1u, (filled + kFxPortFrames - 1) / kFxPortFrames) * kFxPortFrames;
}

void put_sample(uint8_t* p, uint32_t bytes, float v)
{
    int32_t s = whole(v);
    if (bytes == 4) {
        memcpy(p, &s, 4);
        return;
    }
    s = int32_t(std::min<int64_t>(int64_t(s) + (int64_t(1) << (31 - 8 * bytes)), INT32_MAX));
    memcpy(p, reinterpret_cast<uint8_t*>(&s) + 4 - bytes, bytes);
}

}

bool FxStage::fits(const PcmFormat& f)
{
    bool rate = fits_dsee(f.rate) || f.rate == 88200 || f.rate == 96000 || f.rate == 176400 || f.rate == 192000;
    return rate && (f.channels == 1 || f.channels == 2) && f.bytes >= 2 &&
           f.bytes <= 4 && !(f.pad & kDopFlag) && !dsd_class(f);
}

RecHeader* FxStage::own(uint32_t payload)
{
    uint32_t need = PcmRing::record_size(payload);
    if (need > own_cap_) {
        own_.reset(new uint8_t[need]);
        own_cap_ = need;
    }
    return reinterpret_cast<RecHeader*>(own_.get());
}

float* FxStage::past(uint32_t n)
{
    if (!past_)
        past_.reset(new float[size_t(kFxPortFrames) * 2]);
    uint32_t stay = std::min(past_n_, kFxPortFrames - n);
    memmove(past_.get(), past_.get() + size_t(past_n_ - stay) * 2, size_t(stay) * 8);
    past_n_ = stay + n;
    return past_.get() + size_t(stay) * 2;
}

void FxStage::keep_plain(const RecHeader* r)
{
    uint32_t n = std::min(r->frames, kFxPortFrames);
    to_float(rec_payload(r) + size_t(r->frames - n) * frame_bytes(r->fmt), r->fmt, n, past(n));
    primed_ = true;
}

void FxStage::prime(const RecHeader* before, const RecHeader* last)
{
    past_n_ = 0;
    if (before)
        keep_plain(before);
    keep_plain(last);
}

void FxStage::put(const FxFacts& want, bool flows)
{
    want_ = want;
    flows_ = flows;
    shown_ = 0;
    if (!flows) {
        past_n_ = tail_n_ = tail_got_ = 0;
        primed_ = leaves_ = false;
    }
    own_ready_ = true;
    own_seg_ = false;
    own_at_ = 0;
}

void FxStage::feed(uint32_t top)
{
    auto* r = reinterpret_cast<const RecHeader*>(own_.get());
    if (!own_seg_) {
        segs_.push_back(Seg{*r, r->frames, false});
        own_seg_ = true;
    }
    uint32_t n = std::min(r->frames - own_at_, top - fill_), k = std::min(n, kFxPortFrames);
    const uint8_t* p = rec_payload(r) + size_t(own_at_) * frame_bytes(r->fmt);
    to_float(p, r->fmt, n, port_.in() + size_t(fill_) * 2);
    own_at_ += n;
    fill_ += n;
    memcpy(past(k), port_.in() + size_t(fill_ - k) * 2, size_t(k) * 8);
    if (own_at_ == r->frames)
        own_ready_ = false;
}

FxStep FxStage::send(uint32_t frames)
{
    if (!port_.run(frames))
        return FxStep::Failed;
    sent_ = frames;
    wait_ms_ = port_.answer_ms();
    until_ = mono_ns() + wait_ms_ * 1000000;
    state_ = State::Running;
    return FxStep::Answer;
}

FxStep FxStage::set(const FxFacts& f, int nice)
{
    if ((!port_.running() && !port_.start(nice)) || !port_.set(f))
        return FxStep::Failed;
    asked_ = f;
    wait_ms_ = port_.answer_ms();
    until_ = mono_ns() + wait_ms_ * 1000000;
    state_ = State::Setting;
    return FxStep::Answer;
}

bool FxStage::emit(PcmRing& ring, const std::function<void(RecHeader*)>& commit)
{
    while (out_at_ < sent_) {
        uint32_t left = sent_ - out_at_;
        if (cut_) {
            uint32_t n = std::min(cut_, left);
            cut_ -= n;
            out_at_ += n;
            continue;
        }
        if (segs_.empty()) {
            if (leaves_)
                spare(port_.out() + size_t(out_at_) * 2, left);
            out_at_ = sent_;
            break;
        }
        Seg& s = segs_.front();
        uint32_t n = std::min(left, s.left);
        if (!s.dead && n) {
            PcmFormat f = s.h.fmt;
            f.bytes = 4;
            f.bits = 32;
            RecHeader* r = ring.reserve(n * frame_bytes(f));
            if (!r)
                return false;
            uint32_t size = r->size;
            *r = s.h;
            r->size = size;
            r->fmt = f;
            r->frames = n;
            r->start_frame = s.h.start_frame + (s.h.frames - s.left);
            blend(port_.out() + size_t(out_at_) * 2, f, n, rec_payload(r));
            commit(r);
        }
        s.left -= n;
        out_at_ += n;
        if (!s.left)
            segs_.pop_front();
    }
    return true;
}

void FxStage::spare(const float* out, uint32_t frames)
{
    uint32_t n = std::min(frames, kRamp - tail_got_);
    memcpy(tail_.get() + size_t(tail_got_) * 2, out, size_t(n) * 8);
    tail_got_ += n;
}

bool FxStage::short_tail() const
{
    return own_ready_ && leaves_ &&
           tail_got_ < std::min(kRamp, reinterpret_cast<const RecHeader*>(own_.get())->frames);
}

void FxStage::blend(const float* in, const PcmFormat& f, uint32_t frames, uint8_t* p)
{
    for (uint32_t i = 0; i < frames; i++) {
        bool old = tail_at_ < tail_n_;
        if (!old && f.bytes == 4) {
            put_whole(in + size_t(i) * 2, f.channels, frames - i, p + size_t(i) * f.channels * 4);
            return;
        }
        float w = old ? weight(tail_at_, tail_n_) : 1.0f;
        for (uint32_t c = 0; c < f.channels; c++) {
            float v = in[i * 2 + c];
            if (old)
                v = v * w + tail_[tail_at_ * 2 + c] * (1.0f - w);
            put_sample(p + (size_t(i) * f.channels + c) * f.bytes, f.bytes, v);
        }
        tail_at_ += old;
    }
}

uint32_t FxStage::room() const
{
    if (state_ == State::Out || !own_ready_)
        return kRecBytes;
    auto* o = reinterpret_cast<const RecHeader*>(own_.get());
    return o->frames * frame_bytes(o->fmt);
}

bool FxStage::copy(PcmRing& ring, const std::function<void(RecHeader*)>& commit)
{
    auto* o = reinterpret_cast<RecHeader*>(own_.get());
    uint32_t bytes = o->frames * frame_bytes(o->fmt);
    RecHeader* r = ring.reserve(bytes);
    if (!r)
        return false;
    uint32_t size = r->size;
    *r = *o;
    r->size = size;
    memcpy(rec_payload(r), rec_payload(o), bytes);
    if (leaves_) {
        tail_n_ = std::min(tail_got_, o->frames);
        tail_at_ = 0;
        to_float(rec_payload(o), o->fmt, tail_n_, port_.in());
        blend(port_.in(), r->fmt, tail_n_, rec_payload(r));
    }
    tail_n_ = tail_got_ = 0;
    leaves_ = false;
    commit(r);
    keep_plain(o);
    own_ready_ = false;
    return true;
}

FxStep FxStage::opened(uint32_t delay)
{
    fill_ = 0;
    cut_ = delay;
    if (!delay && !asked_.dc && !asked_.vinyl) {
        passed_ = asked_;
        cur_ = FxFacts{};
        past_n_ = 0;
        primed_ = false;
        return FxStep::Moved;
    }
    cur_ = asked_;
    bool warm = flows_ && own_ready_ && past_n_;
    if (warm && primed_) {
        auto* o = reinterpret_cast<const RecHeader*>(own_.get());
        tail_got_ = std::min(kRamp, o->frames);
        to_float(rec_payload(o), o->fmt, tail_got_, tail_.get());
    }
    tail_n_ = warm ? tail_got_ : 0;
    tail_at_ = tail_got_ = 0;
    primed_ = leaves_ = false;
    if (!warm)
        return FxStep::Moved;
    size_t empty = size_t(kFxPortFrames - past_n_) * 2;
    memset(port_.in(), 0, empty * 4);
    memcpy(port_.in() + empty, past_.get(), size_t(past_n_) * 8);
    cut_ += kFxPortFrames;
    return send(kFxPortFrames);
}

FxStep FxStage::step(PcmRing& ring, bool drain, bool deep, int nice, const std::function<void(RecHeader*)>& commit)
{
    port_.nice(nice);
    if (state_ == State::Setting || state_ == State::Running) {
        FxAnswer a = port_.take();
        if (a.got == FxGot::Failed)
            return FxStep::Failed;
        if (a.got == FxGot::Wait) {
            if (mono_ns() < until_)
                return FxStep::Answer;
            late_ = wait_ms_;
            return FxStep::Failed;
        }
        if (state_ == State::Setting) {
            state_ = State::Idle;
            if (dead_) {
                dead_ = false;
                return FxStep::Moved;
            }
            return opened(a.delay);
        }
        if (dead_) {
            dead_ = false;
            state_ = State::Idle;
            return FxStep::Moved;
        }
        out_at_ = 0;
        state_ = State::Out;
    }
    if (state_ == State::Out) {
        if (!emit(ring, commit))
            return FxStep::Room;
        state_ = State::Idle;
        return FxStep::Moved;
    }
    if (own_ready_) {
        FxFacts w = want_ == passed_ ? FxFacts{} : want_;
        if (w == cur_ && w.on()) {
            uint32_t top = deep ? kFxPortDeep : asks(fill_);
            feed(top);
            return fill_ == top ? (fill_ = 0, send(top)) : FxStep::Moved;
        }
        if (!own_seg_ && !holds() && !short_tail() && !leaving())
            return w.on() ? set(w, nice) : copy(ring, commit) ? (cur_ = FxFacts{}, FxStep::Moved) : FxStep::Room;
        drain = true;
    }
    if (drain && (holds() || short_tail() || leaving())) {
        uint32_t n = 0, top = asks(fill_);
        if (own_ready_ && flows_) {
            auto* o = reinterpret_cast<const RecHeader*>(own_.get());
            n = std::min(o->frames - shown_, top - fill_);
            to_float(rec_payload(o) + size_t(shown_) * frame_bytes(o->fmt), o->fmt, n, port_.in() + size_t(fill_) * 2);
            shown_ += n;
            if (!leaves_)
                tail_got_ = 0;
            leaves_ = true;
        }
        memset(port_.in() + size_t(fill_ + n) * 2, 0, size_t(top - fill_ - n) * 8);
        fill_ = 0;
        FxStep s = send(top);
        cur_ = FxFacts{};
        return s;
    }
    return FxStep::Idle;
}

void FxStage::flush()
{
    segs_.clear();
    own_ready_ = own_seg_ = flows_ = primed_ = leaves_ = false;
    fill_ = cut_ = past_n_ = tail_n_ = tail_got_ = 0;
    cur_ = FxFacts{};
    if (state_ == State::Out)
        state_ = State::Idle;
    dead_ = state_ != State::Idle;
    if (dead_)
        port_.cut();
}

void FxStage::drop(uint32_t lo, uint32_t hi)
{
    auto in = [&](uint32_t gen) { return gen - lo < hi - lo; };
    auto* o = reinterpret_cast<const RecHeader*>(own_.get());
    if (own_ready_ && in(o->gen)) {
        if (own_seg_)
            segs_.back().left -= o->frames - own_at_;
        own_ready_ = own_seg_ = false;
    }
    for (Seg& s : segs_)
        s.dead = s.dead || in(s.h.gen);
}

void FxStage::off()
{
    port_.stop();
    late_ = 0;
    segs_.clear();
    state_ = State::Idle;
    cur_ = passed_ = FxFacts{};
    own_ready_ = own_seg_ = dead_ = flows_ = primed_ = leaves_ = false;
    fill_ = sent_ = out_at_ = cut_ = past_n_ = tail_n_ = tail_got_ = 0;
}

}
