#pragma once
#include <string>

#include "../core/press.h"
#include "../gfx/canvas.h"
#include "../gfx/font.h"
#include "../gfx/glyph.h"
#include "../gfx/wrap.h"
#include "list.h"
#include "pulltile.h"
#include "rows.h"

namespace fd {

struct PanelLook {
    fx dy = 0, alpha = kOne;
};

PanelLook panel_open(int64_t e, PanelLook from);
PanelLook panel_close(int64_t e, PanelLook from);
PanelLook panel_hidden();
int panel_open_ms();
int panel_close_ms();

class PullDown {
public:
    enum Item {
        Bluetooth,
        Wifi,
        Airplane,
        Gain,
        Sleep,
        Eq,
        Crossfeed,
        Shuffle,
        Repeat,
        Favorite,
        LockVolume,
        Search,
        Settings,
        UsbDac,
        Dimmer,
        Brighter,
        Brightness,
        Prev,
        Play,
        Next,
        Track,
        kItems
    };
    static_assert(Dimmer == (int)PullFn::Count && UsbDac == (int)PullFn::UsbDac && Search == (int)PullFn::Search &&
                  Repeat == (int)PullFn::Repeat && Sleep == (int)PullFn::Sleep);
    enum LitFit { LitAll, LitOne, LitTwo };
    static constexpr int kRects = kItems + 2, kDirty = kItems + 1;

    struct Info {
        bool bt_on = true, wifi_on = true;
        int wifi = -1;
        std::string gain, sleep;
        int brightness = 0;
        bool dimmer = true, brighter = true;
        bool playing = false, np = false;
        bool has_bt = true, has_light = true;
        std::string artist, title;
        StatusLook status;
        PullTiles tiles;
        uint32_t offered = 0, lit = 0;
        bool repeat_one = false, disliked = false;
        bool same_form(const Info& o) const
        {
            return gain.empty() == o.gain.empty() && np == o.np && tiles == o.tiles && offered == o.offered;
        }
        bool operator==(const Info& o) const
        {
            return bt_on == o.bt_on && wifi_on == o.wifi_on && wifi == o.wifi && gain == o.gain && sleep == o.sleep &&
                   brightness == o.brightness && dimmer == o.dimmer && brighter == o.brighter && playing == o.playing &&
                   np == o.np && has_bt == o.has_bt && has_light == o.has_light && artist == o.artist &&
                   title == o.title && status == o.status && tiles == o.tiles && offered == o.offered &&
                   lit == o.lit && repeat_one == o.repeat_one && disliked == o.disliked;
        }
    };

    PullDown() { glow_text_room(track_glow_, 2); }
    void open(int64_t now);
    void close(int64_t now);
    void later(int64_t d)
    {
        in_at_ += d;
        if (fade_at_ >= 0)
            fade_at_ += d;
    }
    void dismiss()
    {
        shown_ = false;
        glow_.clear();
        back_glow_.clear();
    }
    void set(const Info& i) { info_ = i; }
    const Info& info() const { return info_; }
    bool visible(int64_t now) const { return shown_ && (fade_at_ < 0 || now < fade_at_ + panel_close_ms()); }
    bool closing() const { return fade_at_ >= 0; }
    bool moving(int64_t now) const;
    fx opacity(int64_t now) const { return look(now).alpha; }
    PanelLook look(int64_t now) const;
    int hit(fx x, fx y) const;
#if FD_DEVCTL
    Rect rect_of(int item) const { return has(item) ? cell(item) : Rect{}; }
#endif
    bool center(int item, fx& x, fx& y) const;
    void touch_down(int item, int64_t now) { press_.down(item, now); }
    void tap(int64_t now) { press_.tap(now); }
    void cancel(int64_t now) { press_.cancel(now); }
    void slop_cancel(int64_t now) { press_.slop_cancel(now, press_.on.item == Track); }
    void reset_presses() { press_.reset(); }
    bool pressing(int64_t now) const { return press_.stale(now); }
    int64_t press_due(int64_t now) const { return press_.due(now); }
    Rect damage(int64_t now) const;
    Rect dirty(int64_t now) const;
    int dirty(int64_t now, Rect* out) const;
    bool retitled(const Info& was) const { return was.artist != info_.artist || was.title != info_.title; }
    Rect lit_box(Fonts& f, int64_t now) const;
    bool lit_same(int64_t a, int64_t b) const;
    bool lit_lasts(int64_t now) const;
    static Rect lit_reach(LitFit fit);
    int item_rects(Fonts& f, GlyphCache& g, Rect* out) const;
    Rect status_box() const;
    Rect lit_dirty(int64_t now) const;
    void lit_mark(int64_t now);
    int64_t next_change(int64_t now) const;
    void render(Canvas& c, Fonts& f, GlyphCache& g, int64_t now, Rect d = kScreen, bool press = false);
    void mark_drawn();
    static void icons(std::vector<Icon>& out, const PullTiles& tiles);
    static void press_icons(std::vector<Icon>& out, const PullTiles& tiles);
    static void warm_labels(const PullTiles& tiles, std::vector<WarmText>& out);
    static void warm_track(const std::string& artist, const std::string& title, bool buckets, std::vector<WarmText>& out);
#ifndef FD_ALSA
    void set_box_inset(int px) { inset_ = px; }
#endif

private:
    bool offered(int item) const;
    bool has(int item) const;
    bool own_icon(int item) const;
    bool shows_value(int item) const;
    bool on(int item) const;
    Rect cell(int item) const;
    Rect box_of(int item) const;
    Rect value_box() const;
    bool clip(Canvas& c, Rect b, Rect d) const;
    bool value_changed(int item) const;
    int slot(int item) const;
    fx grid_top() const;
    fx ring_y() const;
    fx track_top() const;
    Rect exit_box(Fonts& f, int& x64, int& base) const;
    void track_texts(Fonts& f, GlowText (&t)[2], Rect& text) const;
    int track_inks(Fonts& f, Rect* out, Rect& text, bool& whole) const;
    Rect track_lit(Fonts& f) const;
    PressGlow* glow_of(int item, fx lit, int64_t now);
    void draw_tile(Canvas& c, Fonts& f, GlyphCache& g, int item, int64_t now, bool press);
    void draw_icon(Canvas& c, Fonts& f, GlyphCache& g, int item, Rect t, fx lit);
    void draw_player(Canvas& c, Fonts& f, GlyphCache& g, int64_t now, Rect d, bool press);

    Info info_, drawn_;
    bool shown_ = false;
    int64_t in_at_ = 0, fade_at_ = -1;
    PanelLook in_from_ = panel_hidden(), out_from_;
    bool drawn_ok_ = false;
    fx drawn_lit_[kItems] = {};
    int inset_ = 0;
    std::vector<GlowText> track_glow_;
    PressSlots press_;
    PressGlow glow_, back_glow_;
};

}
