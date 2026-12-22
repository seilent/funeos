#pragma once
#include <algorithm>
#include <vector>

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
    static constexpr int kLitMs = tok::motion_pressGlow >> kFxBits;
    struct Mark {
        Press* p;
        int shown;
        fx lit, ring;
        bool framed;
    };
    static inline std::vector<Mark>* marks = nullptr;
    static void undo(const std::vector<Mark>& ms)
    {
        for (auto i = ms.rbegin(); i != ms.rend(); ++i) {
            i->p->shown = i->shown;
            i->p->lit_shown = i->lit;
            i->p->ring_shown = i->ring;
            i->p->framed_shown = i->framed;
        }
    }

    Tween t, g;
    int64_t release_at = -1, cut_at = -1;
    int shown = 0;
    fx lit_shown = 0, ring_shown = 0;
    bool framed_shown = false, scaled = false, ring_cut = false;

    Press()
    {
        t.set(kOne);
        g.set(0);
    }

    void down(int64_t now)
    {
        fx v = scale(now), l = lit(now);
        release_at = cut_at = -1;
        ring_cut = false;
        t.run(now, v, tok::motion_pressScale, kMs, Curve::Linear);
        g.run(now, l, kOne, kLitMs, Curve::CubicOut);
    }

    void tap(int64_t now, bool acts = true)
    {
        if (t.to != kOne && release_at < 0) {
            release_at = now + kReturnMs;
            cut_at = acts ? now : release_at;
        }
    }

    void key_up(int64_t now)
    {
        if (!held())
            return;
        fx v = scale(now);
        release_at = -1;
        cut_at = now;
        if (v == kOne)
            t.set(kOne);
        else
            t.run(now, v, kOne, kMs, Curve::Linear);
    }

    void cancel(int64_t now, bool cut = false)
    {
        if (!held())
            return;
        fx v = scale(now), l = lit(now);
        release_at = cut_at = -1;
        if (v == kOne)
            t.set(kOne);
        else
            t.run(now, v, kOne, kMs, Curve::Linear);
        if (l == 0 || cut)
            g.set(0);
        else
            g.run(now, l, 0, kMs, Curve::Linear);
    }

    void slop_cancel(int64_t now, bool cut = false)
    {
        if (!held())
            return;
        cancel(now, cut);
        t.set(kOne);
    }

    void untap(int64_t now)
    {
        if (release_at < 0)
            return;
        release_at = cut_at = -1;
        cancel(now);
    }

    void reset()
    {
        t.set(kOne);
        g.set(0);
        release_at = cut_at = -1;
    }

    void drop()
    {
        if (held())
            reset();
    }

    void hold(int64_t now)
    {
        if (t.to != kOne && (release_at < 0 || now < release_at)) {
            t.set(tok::motion_pressScale);
            g.set(kOne);
        }
    }

    void cut_ring(int64_t now)
    {
        if (!framed(now))
            ring_cut = true;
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

    fx lit(int64_t now) const { return cut_at >= 0 && now >= cut_at ? 0 : g.at(now); }

    fx ring(int64_t now) const
    {
        if (framed(now))
            return cut_at >= 0 && now >= cut_at ? 0 : kOne;
        if (t.to != kOne || cut_at >= 0 || ring_cut || g.to != 0 || g.from <= 0)
            return 0;
        return (fx)((int64_t)g.at(now) * kOne / g.from);
    }

    fx draw(int64_t now)
    {
        if (marks)
            marks->push_back({this, shown, lit_shown, ring_shown, framed_shown});
        framed_shown = framed(now);
        lit_shown = lit(now);
        ring_shown = ring(now);
        shown = press_step(scale(now));
        return press_factor(shown);
    }

    fx look(int64_t now)
    {
        draw(now);
        return lit_shown;
    }

    bool held() const { return t.to != kOne && release_at < 0; }
    bool framed(int64_t now) const { return t.to != kOne && (release_at < 0 || now < release_at); }
    bool rest(int64_t now) const { return !moving(now) && scale(now) == kOne; }
    bool stale(int64_t now) const
    {
        return moving(now) || (scaled && press_step(scale(now)) != shown) || lit(now) != lit_shown ||
               framed(now) != framed_shown || ring(now) != ring_shown;
    }
    int64_t end() const { return release_at >= 0 ? release_at + kMs : std::max(t.end(), g.end()); }
    bool moving(int64_t now) const
    {
        if (!scaled)
            return !g.done(now);
        return !t.done(now) || !g.done(now) || (release_at >= 0 && now >= release_at && now < release_at + kMs);
    }
    int64_t due(int64_t now) const { return release_at > now ? release_at : -1; }
};

struct LitRow {
    int row = -1;
    int64_t end = 0, until = -1;

    void down(int r, int64_t fade_end)
    {
        row = r;
        end = fade_end;
        until = -1;
    }
    void up()
    {
        if (row >= 0 && until < 0)
            until = end;
    }
    void reset() { row = -1; }
    bool on(int r, int64_t now) const { return r >= 0 && r == row && (until < 0 || now < until); }
    bool up_on(int r, int64_t now) const { return r >= 0 && r == row && now < end; }
};

struct PressSlots {
    struct Slot {
        Press p;
        int item = -1;
    };
    Slot on, back;
    bool key = false;

    static bool rest(const Slot& s, int64_t now) { return s.item < 0 || (!s.p.moving(now) && s.p.scale(now) == kOne); }
    bool rest(int64_t now) const { return rest(on, now) && rest(back, now); }

    void down(int item, int64_t now)
    {
        if (item != on.item) {
            Slot again;
            if (item == back.item) {
                again = back;
                back = Slot{};
            }
            let_go(now);
            on = again;
            on.item = item;
        }
        on.p.down(now);
    }

    void let_go(int64_t now)
    {
        if (rest(on, now)) {
            on = Slot{};
            return;
        }
        on.p.cancel(now);
        back = on;
        on = Slot{};
    }

    void focus(int item, bool pressable, int64_t now)
    {
        if (key && on.item != item) {
            if (pressable)
                down(item, now);
            else
                let_go(now);
            return;
        }
        if (on.item < 0 || on.item == item || !on.p.held())
            return;
        if (pressable)
            down(item, now);
        else
            let_go(now);
    }

    void key_down(int item, bool pressable, int64_t now)
    {
        key = true;
        if (pressable)
            down(item, now);
    }
    void key_up(int64_t now)
    {
        key = false;
        on.p.key_up(now);
    }
    void tap(int64_t now, bool acts = true) { on.p.tap(now, acts); }
    void untap(int64_t now) { on.p.untap(now); }
    void cancel(int64_t now, bool cut = false)
    {
        key = false;
        on.p.cancel(now, cut);
    }
    void slop_cancel(int64_t now, bool cut = false)
    {
        key = false;
        on.p.slop_cancel(now, cut);
    }
    void drop()
    {
        on.p.drop();
        back.p.drop();
    }
    void reset()
    {
        on = back = Slot{};
        key = false;
    }
    void hold(int64_t now)
    {
        on.p.hold(now);
        back.p.hold(now);
    }
    void cut_ring(int64_t now)
    {
        on.p.cut_ring(now);
        back.p.cut_ring(now);
    }

    fx draw(int item, int64_t now)
    {
        if (item < 0)
            return kOne;
        if (item == on.item)
            return on.p.draw(now);
        if (item == back.item)
            return back.p.draw(now);
        return kOne;
    }

    fx look(int item, int64_t now)
    {
        if (item >= 0 && item == on.item)
            return on.p.look(now);
        if (item >= 0 && item == back.item)
            return back.p.look(now);
        return 0;
    }

    fx lit(int item, int64_t now) const
    {
        if (item >= 0 && item == on.item)
            return on.p.lit(now);
        if (item >= 0 && item == back.item)
            return back.p.lit(now);
        return 0;
    }

    fx lit_shown(int item) const
    {
        if (item >= 0 && item == on.item)
            return on.p.lit_shown;
        if (item >= 0 && item == back.item)
            return back.p.lit_shown;
        return 0;
    }

    fx ring(int item, int64_t now) const
    {
        if (item >= 0 && item == on.item)
            return on.p.ring(now);
        if (item >= 0 && item == back.item)
            return back.p.ring(now);
        return 0;
    }

    fx scale(int item, int64_t now) const
    {
        if (item >= 0 && item == on.item)
            return on.p.scale(now);
        if (item >= 0 && item == back.item)
            return back.p.scale(now);
        return kOne;
    }

    bool framed(int item, int64_t now) const
    {
        return item >= 0 && ((item == on.item && on.p.framed(now)) || (item == back.item && back.p.framed(now)));
    }

    bool stale(int item, int64_t now) const
    {
        return (item >= 0 && item == on.item && on.p.stale(now)) || (item >= 0 && item == back.item && back.p.stale(now));
    }

    bool stale(int64_t now) const { return stale(on.item, now) || stale(back.item, now); }

    int64_t due(int64_t now) const
    {
        int64_t a = on.item >= 0 ? on.p.due(now) : -1, b = back.item >= 0 ? back.p.due(now) : -1;
        return a < 0 ? b : b < 0 ? a : a < b ? a : b;
    }

    bool held() const { return on.item >= 0 && on.p.held(); }
};

}
