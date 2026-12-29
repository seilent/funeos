#include "scrollbar.h"

#include <algorithm>
#include <cstdlib>

#include "list.h"
#include "roles.h"
#include "size.h"

namespace fd {

namespace {

constexpr int kHold = tok::scrollbar_hold >> kFxBits;
constexpr int kFade = tok::scrollbar_fade >> kFxBits;
constexpr int kLetterHold = tok::jumpLetter_hold >> kFxBits, kLetterFade = tok::jumpLetter_fade >> kFxBits;

}

void ThumbFade::show(int64_t now)
{
    in_.set(kOne);
    seen_ = now;
    held_ = false;
}

void ThumbFade::track(bool on, bool moving, int64_t now)
{
    if (on && !on_) {
        show(now);
    } else if (moving) {
        if (now >= hold_end())
            in_.run(now, at(now), kOne, kFade, Curve::Pop);
        seen_ = now;
    }
    on_ = on;
    held_ = on && moving;
    drawn_ = now;
}

void ThumbFade::track(const Thumb& t, bool moving, int64_t now)
{
    if (t.on() && t.a > tok::scrollbar_alpha)
        show(now);
    track(t.on(), moving, now);
}

void ThumbFade::release(int64_t now)
{
    if (held_) {
        held_ = false;
        seen_ = now;
    }
}

void ThumbFade::restore(const ThumbFade& kept)
{
    in_ = kept.in_;
    seen_ = kept.seen_;
    held_ = kept.held_;
}

int64_t ThumbFade::hold_end() const { return seen_ + kHold; }

fx ThumbFade::at(int64_t now) const
{
    if (!on_)
        return 0;
    int64_t end = hold_end();
    if (held_ || now < end)
        return in_.at(now);
    int64_t e = now - end;
    if (e >= kFade)
        return 0;
    return fx_lerp(in_.at(end), 0, curve(Curve::Pop, (fx)(e * kOne / kFade)));
}

bool ThumbFade::fading(int64_t now) const
{
    if (!on_)
        return false;
    int64_t end = hold_end();
    return held_ || now < end ? in_.dur > 0 && drawn_ < in_.end() : drawn_ < end + kFade;
}

int64_t ThumbFade::wake_at(int64_t now) const { return on_ && !held_ && now < hold_end() ? hold_end() : -1; }

int64_t ThumbFade::due_at(int64_t now) const
{
    if (on_ && !held_ && in_.dur > 0 && now < in_.end())
        return now;
    return on_ && !held_ && now < hold_end() + kFade ? std::max(now, hold_end()) : -1;
}

fx JumpLetter::at(int64_t now) const
{
    if (!text_)
        return 0;
    int64_t e = up_ < 0 ? -1 : now - up_ - kLetterHold;
    return e < 0 ? kOne : e >= kLetterFade ? 0 : kOne - curve(Curve::Decel, (fx)(e * kOne / kLetterFade));
}

bool JumpLetter::fading(int64_t now) const { return text_ && up_ >= 0 && now >= up_ + kLetterHold; }

int64_t JumpLetter::wake_at(int64_t now) const
{
    return text_ && up_ >= 0 && now < up_ + kLetterHold ? up_ + kLetterHold : -1;
}

Thumb thumb_of(int top, int bottom, int64_t view, int64_t content, int64_t scrolled)
{
    int t = bottom - top, m = px(tok::scrollbar_min);
    if (view <= 0 || content <= view || t - m <= px(kOne))
        return {};
    int len = m + (int)(((int64_t)(t - m) * view + content / 2) / content);
    int64_t room = content - view;
    int y = top + (int)(((int64_t)(t - len) * std::clamp<int64_t>(scrolled, 0, room) + room / 2) / room);
    return {{px(canvas_w() - tok::scrollbar_width), y, px(canvas_w()), y + len}, tok::scrollbar_alpha};
}

Thumb thumb_of(const Scroll& s, fx top, fx bottom)
{
    pos64 view = (pos64)bottom - top;
    return thumb_held(thumb_of(px(top), px(bottom), view, s.base() + view, std::min(s.pos(), s.base())), s);
}

Thumb thumb_of(const ListView& l)
{
    const Scroll& s = l.scroll();
    if (!l.model() || s.base() <= l.collapse())
        return {};
    pos64 off = std::min(s.pos(), s.base()), lift = std::clamp<pos64>(off, 0, l.collapse());
    pos64 top = (pos64)l.top() - lift;
    return thumb_held(
        thumb_of(px64(top), px64(l.bottom()), (pos64)l.bottom() - top, l.row_top(l.model()->count()), off - lift), s);
}

Thumb thumb_held(Thumb t, const Scroll& s)
{
    if (s.map_held())
        t.a = tok::scrollbar_alphaDrag;
    return t;
}

ThumbMap thumb_map(pos64 top, pos64 bottom, pos64 view, pos64 content)
{
    pos64 t = bottom - top, m = tok::scrollbar_min;
    if (view <= 0 || content <= view || t <= m)
        return {};
    pos64 len = m + (t - m) * view / content;
    return {top, len, content - view, t - len, 0};
}

ThumbMap thumb_map(const Scroll& s, fx top, fx bottom)
{
    pos64 view = (pos64)bottom - top;
    return thumb_map(top, bottom, view, s.base() + view);
}

ThumbMap thumb_map(const ListView& l)
{
    const Scroll& s = l.scroll();
    if (!l.model() || s.base() <= l.collapse() || s.pos() < l.collapse())
        return {};
    pos64 top = (pos64)l.top() - l.collapse();
    ThumbMap m = thumb_map(top, l.bottom(), (pos64)l.bottom() - top, l.row_top(l.model()->count()));
    m.base = l.collapse();
    return m;
}

void EdgeDrag::press(fx x, fx y, const ThumbMap& m, pos64 scrolled, bool shown)
{
    x_ = x;
    y_ = y;
    on_ = false;
    armed_ = m.on() && edge_band(x) == Gesture::Edge::Right && y >= m.top && y < m.top + m.len + m.track;
    pos64 off = std::clamp<pos64>(scrolled, 0, m.room) >> kFxBits;
    pos64 mid = m.top + m.len / 2 + (armed_ ? m.track * off / (m.room >> kFxBits) : 0);
    pos64 reach = std::max<pos64>(m.len, std_u(tok::scrollbar_touch)) / 2;
    thumb_ = armed_ && shown && y >= mid - reach && y <= mid + reach;
}

bool EdgeDrag::begin(Scroll& s, const ThumbMap& m, fx x, fx y, int64_t at)
{
    int64_t dx = (int64_t)x - x_, dy = (int64_t)y - y_;
    on_ = armed_ && m.on() && steep(dx, dy);
    armed_ = thumb_ = false;
    if (!on_)
        return false;
    map_ = m;
    s.begin_map(y, at, m.room, m.track, m.base);
    return true;
}

bool EdgeDrag::follow(Scroll& s, const ThumbMap& m, fx x)
{
    if (!m.on())
        return false;
    if (!m.same(map_) || !s.mapped()) {
        map_ = m;
        s.remap(m.room, m.track);
    }
    s.aside(std::abs((int64_t)x - x_) >= std_u(tok::scrollbar_aside));
    return true;
}

uint32_t thumb_rgb() { return kWhite; }

void draw_thumb(Canvas& c, const Thumb& t)
{
    if (t.on())
        c.blend(t.r, thumb_rgb(), alpha256(t.a));
}

Rect thumb_column(const Thumb& a, const Thumb& b) { return a.r.unite(b.r); }

}
