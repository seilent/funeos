#pragma once
#include <algorithm>
#include <cstdint>
#include "../core/fx.h"
#include "tokens.h"

namespace fd {

class SeekRamp {
public:
    enum class Step : uint8_t { None, Moved, RunIn };

    void start(int dir, int64_t now, int64_t from_ms, int64_t dur_ms)
    {
        *this = SeekRamp();
        dir_ = dir;
        t0_ = next_ = now;
        target_ = dir > 0 ? std::min<int64_t>(from_ms, std::max<int64_t>(0, dur_ms - ms(tok::seekEndMarginMs))) : from_ms;
        dur_ = dur_ms;
    }
    void join(int dir, int64_t now)
    {
        dir_ = dir;
        if (dir < 0)
            edge_held_ = false;
        final_at_ = -1;
        next_ = std::max(next_, now);
        final_owed_ = false;
    }
    bool on() const { return dir_ != 0; }
    int dir() const { return dir_; }
    int64_t target() const { return target_; }
    int64_t dur() const { return dur_; }
    int steps() const { return steps_; }
    bool waiting() const { return wait_at_ >= 0; }
    bool released() const { return final_at_ >= 0 || final_owed_; }
    int64_t step_due() const
    {
        return dir_ && wait_at_ < 0 && final_at_ < 0 && !edge_held_ && !final_owed_ && !(dir_ < 0 && target_ == 0) ? next_
                                                                                                                 : -1;
    }
    bool edge_held() const { return edge_held_; }
    int64_t final_due() const { return dir_ ? final_at_ : -1; }
    int64_t wait_end() const { return dir_ && wait_at_ >= 0 ? wait_at_ + ms(tok::seekRunInMs) : -1; }
    int64_t size_at(int64_t at) const
    {
        int64_t stage = std::max<int64_t>(0, at - t0_ - stood_) / ms(tok::seekStageMs);
        return std::min<int64_t>(ms(tok::seekTickStepMs) * (1 + stage), ms(tok::seekStepMaxMs));
    }
    Step step(int64_t now)
    {
        Step r = Step::None;
        while (step_due() >= 0 && now >= next_) {
            int64_t size = size_at(next_), edge = dur_ - ms(tok::seekEndMarginMs);
            if (dir_ > 0 && target_ >= edge) {
                carry_ = target_ + size - edge + size;
                wait_at_ = next_;
                return Step::RunIn;
            }
            int64_t to = dir_ > 0 ? std::min(edge, target_ + size) : std::max<int64_t>(0, target_ - size);
            next_ += ms(tok::seekRampMs);
            steps_++;
            if (to != target_) {
                target_ = to;
                r = Step::Moved;
            }
        }
        return r;
    }
    void hold_edge()
    {
        wait_at_ = -1;
        edge_held_ = true;
    }
    bool land(int64_t now, int64_t dur_ms)
    {
        dur_ = dur_ms;
        target_ = std::clamp<int64_t>(carry_, 0, std::max<int64_t>(0, dur_ms - ms(tok::seekEndMarginMs)));
        stood_ += now - wait_at_;
        wait_at_ = -1;
        next_ = now + ms(tok::seekRampMs);
        return final_owed_;
    }
    void release(int64_t now)
    {
        if (wait_at_ >= 0) {
            final_owed_ = true;
        } else {
            final_at_ = now + ms(tok::motion_volumePressOff);
            final_size_ = size_at(now);
        }
    }
    int64_t final_step()
    {
        int64_t edge = std::max<int64_t>(0, dur_ - ms(tok::seekEndMarginMs));
        target_ = dir_ > 0 ? std::min(edge, target_ + final_size_) : std::max<int64_t>(0, target_ - final_size_);
        return target_;
    }
    void stop() { dir_ = 0; }

private:
    static constexpr int64_t ms(fx t) { return t >> kFxBits; }
    int dir_ = 0, steps_ = 0;
    int64_t t0_ = 0, stood_ = 0, next_ = 0, target_ = 0, dur_ = 0, carry_ = 0, wait_at_ = -1, final_at_ = -1, final_size_ = 0;
    bool edge_held_ = false, final_owed_ = false;
};

}
