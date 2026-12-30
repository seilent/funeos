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
    fx dy = 0, alpha = kOne, low = kOne, solid = 0, row = kOne;
    bool operator==(const PanelLook& o) const
    {
        return dy == o.dy && alpha == o.alpha && low == o.low && solid == o.solid && row == o.row;
    }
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
        Place,
        TabFunction = Place + kPullPlaces,
        TabIcon,
        Open,
        Cell,
        kItems = Cell + kPullCells
    };
    static constexpr int kPanelItems = Place, kEditRects = 5;
    static_assert(Dimmer == (int)PullFn::Count && UsbDac == (int)PullFn::UsbDac && Search == (int)PullFn::Search &&
                  Repeat == (int)PullFn::Repeat && Sleep == (int)PullFn::Sleep);
    enum LitFit { LitAll, LitOne, LitTwo };
    static constexpr int kRects = kPanelItems + 2, kDirty = kPanelItems + 1;

    struct Edit {
        bool on = false, icons = false;
        int8_t place = 0;
        bool operator==(const Edit& o) const { return on == o.on && icons == o.icons && place == o.place; }
    };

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
        Edit edit;
        bool same_form(const Info& o) const
        {
            if (edit.on || o.edit.on)
                return edit.on == o.edit.on && edit.icons == o.edit.icons && offered == o.offered;
            return gain.empty() == o.gain.empty() && np == o.np && tiles == o.tiles && offered == o.offered;
        }
        bool operator==(const Info& o) const
        {
            return bt_on == o.bt_on && wifi_on == o.wifi_on && wifi == o.wifi && gain == o.gain && sleep == o.sleep &&
                   brightness == o.brightness && dimmer == o.dimmer && brighter == o.brighter && playing == o.playing &&
                   np == o.np && has_bt == o.has_bt && has_light == o.has_light && artist == o.artist &&
                   title == o.title && status == o.status && tiles == o.tiles && offered == o.offered &&
                   lit == o.lit && repeat_one == o.repeat_one && disliked == o.disliked && edit == o.edit;
        }
    };

    PullDown() { glow_text_room(track_glow_, 2); }
    void open(int64_t now);
    void close(int64_t now);
    void later(int64_t d)
    {
        in_at_ += d;
        turn_at_ += d;
        if (fade_at_ >= 0)
            fade_at_ += d;
    }
    void dismiss()
    {
        shown_ = false;
        edit_drop();
        glow_.clear();
        back_glow_.clear();
    }
    void set(const Info& i);
    const Info& info() const { return info_; }
    bool visible(int64_t now) const { return shown_ && (fade_at_ < 0 || now < fade_at_ + panel_close_ms()); }
    bool closing() const { return fade_at_ >= 0; }
    bool moving(int64_t now) const;
    fx opacity(int64_t now) const { return look(now).alpha; }
    PanelLook look(int64_t now) const;
    int hit(fx x, fx y) const;
#if FD_DEVCTL
    Rect rect_of(int item) const { return has(item) ? cell(item) : Rect{}; }
    bool lists(int item) const { return has(item); }
#endif
    bool center(int item, fx& x, fx& y) const;
    void touch_down(int item, int64_t now)
    {
        if (edit_.on)
            press_.back = {};
        press_.down(item, now);
    }
    const Edit& edit() const { return edit_; }
    bool editing() const { return turn_ == Turn::None ? edit_.on : turn_to_; }
    bool turning(int64_t now) const;
    void edit_turn(bool on, int place, int64_t now);
    bool edit_due(int64_t now) const;
    bool edit_ready() const { return edit_.on && (turn_ == Turn::None || (turn_ == Turn::In && turn_to_)); }
    void edit_swap();
    void edit_shown();
    void edit_start(int64_t now);
    void edit_drop()
    {
        edit_ = {};
        turn_ = Turn::None;
    }
    void edit_place(int at)
    {
        edit_.place = (int8_t)at;
        edit_.icons = edit_.icons && placed(info_, at) != PullFn::None;
    }
    void edit_tab(bool icons, int64_t now);
    Rect turn_stand() const;
    bool turn_row() const { return turn_ != Turn::None && turn_row_; }
    PullFn cell_fn(int cell) const;
    static PullFn placed(const Info& i, int at)
    {
        PullFn f = i.tiles.fn[(size_t)at];
        return f != PullFn::None && (i.offered >> (int)f & 1) ? f : PullFn::None;
    }
    int cell_icon(int cell) const;
    static int edit_split();
    int edit_top() const;
    int place_at(fx x, fx y) const;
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
    static void warm_edit(std::vector<WarmText>& out);
    static void press_icons(std::vector<Icon>& out, const PullTiles& tiles);
    static void warm_labels(const PullTiles& tiles, std::vector<WarmText>& out);
    static void warm_track(const std::string& artist, const std::string& title, bool buckets, std::vector<WarmText>& out);
#ifndef FD_ALSA
    void set_box_inset(int px) { inset_ = px; }
#endif

private:
    enum class Turn : uint8_t { None, Out, Wait, In };
    struct Face {
        bool there = false, framed = false, low = false, on = false, form = false, empty = false;
        int8_t fn = -1, icon = -1;
        int level = -1;
        std::string value;
        bool operator==(const Face& o) const
        {
            return there == o.there && framed == o.framed && low == o.low && on == o.on && form == o.form &&
                   empty == o.empty && fn == o.fn && icon == o.icon && level == o.level && value == o.value;
        }
    };
    static Face face(int item, const Info& i);
    static int cells(const Info& i);
    static PullFn fn_at(const Info& i, int cell);
    static bool valued(const Info& i, PullFn f);
    static bool fn_on(const Info& i, int fn, bool own);
    Rect edit_cell(int item) const;
    fx tabs_top() const;
    void draw_edit(Canvas& c, Fonts& f, GlyphCache& g, int64_t now, Rect d, bool press);
    void draw_face(Canvas& c, Fonts& f, GlyphCache& g, Rect t, const Face& k, fx lit, PressGlow* glow);
    int edit_dirty(Rect* out) const;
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
    static void draw_parts(Canvas& c, GlyphCache& g, std::array<const char*, 3> part, int cx, int cy, fx lit, int a);
    void draw_player(Canvas& c, Fonts& f, GlyphCache& g, int64_t now, Rect d, bool press);

    Info info_, drawn_;
    bool shown_ = false;
    int64_t in_at_ = 0, fade_at_ = -1;
    PanelLook in_from_ = panel_hidden(), out_from_;
    Edit edit_;
    Turn turn_ = Turn::None;
    bool turn_to_ = false, turn_icons_ = false, turn_row_ = false, turn_half_ = false, turn_fresh_ = false;
    int8_t turn_place_ = 0;
    int64_t turn_at_ = 0;
    fx low_from_ = kOne, solid_from_ = 0, row_from_ = kOne;
    bool drawn_ok_ = false;
    fx drawn_lit_[kItems] = {};
    int inset_ = 0;
    std::vector<GlowText> track_glow_;
    PressSlots press_;
    PressGlow glow_, back_glow_;
};

}
