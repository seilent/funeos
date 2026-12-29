#pragma once
#include <cstdint>

#include "../core/scroll.h"
#include "../core/tween.h"
#include "../gfx/canvas.h"
#include "tokens.h"

namespace fd {

class ListView;

struct Thumb {
    Rect r;
    fx a = 0;

    bool on() const { return !r.empty() && alpha256(a) > 0; }
    Thumb faded(fx f) const { return {r, fx_mul(a, f)}; }
    bool operator==(const Thumb& o) const
    {
        return r.x0 == o.r.x0 && r.y0 == o.r.y0 && r.x1 == o.r.x1 && r.y1 == o.r.y1 && a == o.a;
    }
    bool operator!=(const Thumb& o) const { return !(*this == o); }
};

class ThumbFade {
public:
    void show(int64_t now);
    void track(bool on, bool moving, int64_t now);
    void track(const Thumb& t, bool moving, int64_t now);
    fx at(int64_t now) const;
    void release(int64_t now);
    void restore(const ThumbFade& kept);
    bool fading(int64_t now) const;
    int64_t wake_at(int64_t now) const;
    int64_t due_at(int64_t now) const;

private:
    int64_t hold_end() const;

    Tween in_;
    int64_t seen_ = INT64_MIN / 4, drawn_ = 0;
    bool on_ = false, held_ = false;
};

class JumpLetter {
public:
    const char* text() const { return text_; }
    bool held() const { return text_ && up_ < 0; }
    void hold(const char* text)
    {
        text_ = text;
        up_ = -1;
    }
    void lift(int64_t now) { up_ = up_ < 0 ? now : up_; }
    void drop() { text_ = nullptr; }
    fx at(int64_t now) const;
    bool fading(int64_t now) const;
    int64_t wake_at(int64_t now) const;

private:
    const char* text_ = nullptr;
    int64_t up_ = -1;
};

struct DrawMark {
    Thumb thumb;
    ThumbFade fade;
    int64_t at = -1, scan = 0;
    pos64 off = 0;
    int found = -1;
    bool dirty = true, retry = false;
    int art = -1, art_top = -1, text = -1, left = -1, shown = 0;
};

Thumb thumb_of(int top, int bottom, int64_t view, int64_t content, int64_t scrolled);
Thumb thumb_of(const Scroll& s, fx top, fx bottom);
Thumb thumb_of(const ListView& l);
Thumb thumb_held(Thumb t, const Scroll& s);
struct ThumbMap {
    pos64 top = 0, len = 0, room = 0, track = 0, base = 0;

    bool on() const { return track > 0 && room >= track * (tok::scrollbar_gain >> kFxBits); }
    bool same(const ThumbMap& o) const { return room == o.room && track == o.track; }
};

ThumbMap thumb_map(pos64 top, pos64 bottom, pos64 view, pos64 content);
ThumbMap thumb_map(const Scroll& s, fx top, fx bottom);
ThumbMap thumb_map(const ListView& l);

class EdgeDrag {
public:
    void press(fx x, fx y, const ThumbMap& m, pos64 scrolled, bool shown);
    bool begin(Scroll& s, const ThumbMap& m, fx x, fx y, int64_t at);
    bool follow(Scroll& s, const ThumbMap& m, fx x);
    bool on() const { return on_; }
    bool lost(const Scroll& s) const { return on_ && !s.mapped(); }
    bool near() const { return armed_ || on_; }
    bool on_thumb() const { return thumb_; }
    void drop() { armed_ = thumb_ = on_ = false; }

private:
    bool armed_ = false, thumb_ = false, on_ = false;
    fx x_ = 0, y_ = 0;
    ThumbMap map_;
};

uint32_t thumb_rgb();
void draw_thumb(Canvas& c, const Thumb& t);
Rect thumb_column(const Thumb& a, const Thumb& b);

}
