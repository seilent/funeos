#pragma once
#include "tween.h"

namespace fd {

constexpr int kPressSteps = 16;

constexpr int press_step(fx s)
{
    fx span = kOne - tok::motion_pressScale;
    int k = (int)(((int64_t)(kOne - s) * kPressSteps + span / 2) / span);
    return k < 0 ? 0 : k > kPressSteps ? kPressSteps : k;
}

constexpr fx press_factor(int k) { return kOne - (fx)((int64_t)(kOne - tok::motion_pressScale) * k / kPressSteps); }

struct Press {
    static constexpr int kMs = tok::motion_press >> kFxBits;
    static constexpr int kReturnMs = tok::motion_touchReturnDelay >> kFxBits;

    Tween t;
    int64_t release_at = -1;
    int shown = 0;

    Press() { t.set(kOne); }

    void down(int64_t now)
    {
        fx v = scale(now);
        release_at = -1;
        t.run(now, v, tok::motion_pressScale, kMs, Curve::Linear);
    }

    void tap(int64_t now)
    {
        if (t.to != kOne && release_at < 0)
            release_at = now + kReturnMs;
    }

    void cancel(int64_t now)
    {
        if (!held())
            return;
        fx v = scale(now);
        release_at = -1;
        if (v == kOne)
            t.set(kOne);
        else
            t.run(now, v, kOne, kMs, Curve::Linear);
    }

    void reset()
    {
        t.set(kOne);
        release_at = -1;
    }

    void drop()
    {
        if (held())
            reset();
    }

    void hold(int64_t now)
    {
        if (t.to != kOne && (release_at < 0 || now < release_at))
            t.set(tok::motion_pressScale);
    }

    fx scale(int64_t now) const
    {
        if (release_at < 0 || now < release_at)
            return t.at(now);
        int64_t e = now - release_at;
        if (e >= kMs)
            return kOne;
        return fx_lerp(t.at(release_at), kOne, (fx)(e * kOne / kMs));
    }

    fx draw(int64_t now)
    {
        shown = press_step(scale(now));
        return press_factor(shown);
    }

    bool held() const { return t.to != kOne && release_at < 0; }
    bool stale(int64_t now) const { return moving(now) || press_step(scale(now)) != shown; }
    int64_t end() const { return release_at >= 0 ? release_at + kMs : t.end(); }
    bool moving(int64_t now) const
    {
        return !t.done(now) || (release_at >= 0 && now >= release_at && now < release_at + kMs);
    }
    int64_t due(int64_t now) const { return release_at > now ? release_at : -1; }
};

}
