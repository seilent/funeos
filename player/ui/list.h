#pragma once
#include <algorithm>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "../core/gesture.h"
#include "../core/press.h"
#include "../core/scroll.h"
#include "../core/tween.h"
#include "../gfx/font.h"
#include "../gfx/glyph.h"
#include "scrollbar.h"

namespace fd {

struct Coverage;
using HeldRows = std::vector<Rect>;
struct ArtCell {
    Rect r;
    int px = 0;
    uint32_t album = 0xFFFFFFFFu;
    std::string ref;
    bool bare = false;
};
using ArtCells = std::vector<ArtCell>;
void held_add(HeldRows& v, Rect r);
void held_owe(HeldRows all, const HeldRows& drawn, Rect body, HeldRows& out);

struct Cell {
    bool letter = false, accent = false;
    std::string title, sub;
    uint32_t album = 0xFFFFFFFFu;
};

constexpr int kRowLines = (int)(tok::nameLines >> kFxBits);

constexpr uint16_t kWholeLine = 0xFFFF;

struct RowLines {
    uint16_t cut[2][std::max(1, 2 * (kRowLines - 1))] = {};
    uint16_t end[2] = {kWholeLine, kWholeLine};
    uint8_t n[2] = {1, 1};
    int16_t add[2] = {};
};

struct Row {
    enum Kind { Item, Divider, Grid, Label };
    int index = -1;
    uint32_t gen = 0;
    Kind kind = Item;
    std::string primary, secondary, number, trailing;
    bool count_line = false, accent = false, bold = false, ring = false;
    bool ring_toggle = false, ring_on = false, ring_bare = false, hide = false;
    bool collection = false, lib_sub = false;
    bool song = false, inset = false;
    std::string album;
    RowLines lines;
    mutable int album_x64 = 0, album_px = 0;
    mutable fx pair_hi = -1, pair_lo = -1;
    mutable bool listed = false;
    const std::vector<uint32_t>* thumbs = nullptr;
    const char* glyph = "play";
    int level = -1;
    fx ring_scale = kOne, ring_lit = 0;
    int ncells = 0;
    Cell cells[std::max(tok::gridCols, tok::gridColsLand) >> kFxBits];
};

class ListModel {
public:
    virtual ~ListModel() = default;
    virtual int count() const = 0;
    virtual int cells(int row) const { (void)row; return 1; }
    virtual void fill(int row, Row& out) const = 0;
    virtual uint64_t key(int row, int col) const = 0;
    virtual bool find(uint64_t key, int& row, int& col) const = 0;
};

struct GlowText {
    TextStyle st;
    std::string s;
    int x64 = 0, base = 0;
    size_t b = 0, e = 0;
};

void glow_text_room(std::vector<GlowText>& out, size_t n);
void glow_line(GlowText& t, const std::string& s, size_t b, size_t e);
void glow_run(GlyphRun& r, Fonts& f, const GlowText& t);
void copy_glow_text(const std::vector<GlowText>& src, size_t n, std::vector<GlowText>& out);
int grown_line_px();
void reserve_press_glow();

struct GlowMask : Coverage {
    GlowMask() = default;
    GlowMask(const GlowMask& o) : Coverage() { *this = o; }
    GlowMask(GlowMask&& o) noexcept : Coverage(std::move(o)) { o.w = o.h = 0; }
    GlowMask& operator=(const GlowMask& o);
    GlowMask& operator=(GlowMask&& o) noexcept
    {
        std::swap(w, o.w);
        std::swap(h, o.h);
        rot.swap(o.rot);
        return *this;
    }
    ~GlowMask() { drop(); }
    void take(size_t n);
    void drop();
};

class PressGlow {
public:
    explicit PressGlow(fx dilate = tok::pressGlowDilate, fx blur = tok::pressGlow, fx a = tok::pressGlowAlpha)
        : dilate_(dilate), blur_(blur), alpha_(a)
    {
    }
    void down(int key, int64_t now)
    {
        clear();
        key_ = key;
        at_ = now;
    }
    void clear()
    {
        key_ = -1;
        sig_ = 0;
        mask_.drop();
        level_ = -1;
        fade_at_ = until_ = -1;
        ended_ = false;
    }
    void level(fx l) { level_ = l; }
    void fade(int64_t now)
    {
        if (key_ >= 0 && fade_at_ < 0 && until_ < 0)
            fade_at_ = now;
    }
    void idle_up(int64_t now)
    {
        if (key_ >= 0 && fade_at_ < 0 && until_ < 0)
            until_ = now + (tok::motion_touchReturnDelay >> kFxBits);
    }
    bool fading() const { return fade_at_ >= 0; }
    PressGlow* follow(int key, fx lit, bool held)
    {
        if (!held && lit == 0) {
            if (key_ == key)
                clear();
            return nullptr;
        }
        if (key_ != key)
            down(key, 0);
        level_ = lit;
        return this;
    }
    bool off()
    {
        bool was = key_ >= 0;
        clear();
        return was;
    }
    int key() const { return key_; }
    int64_t at() const { return at_; }
    bool moving(int64_t now) const
    {
        if (key_ < 0)
            return false;
        int back = tok::motion_press >> kFxBits;
        bool rising = now - at_ < (tok::motion_pressGlow >> kFxBits);
        if (fade_at_ >= 0)
            return now < fade_at_ + back || (!ended_ && now < fade_at_ + 2 * back);
        if (until_ >= 0)
            return rising || (now >= until_ && !ended_ && now < until_ + back);
        return rising;
    }
    bool live(int64_t now) const { return moving(now) || (key_ >= 0 && until_ > now); }
    int alpha_at(fx lv, int64_t now) const { return key_ < 0 || ended(now) ? -1 : alpha256(fx_mul(alpha_, lv)); }
    fx level_at(int64_t now) const;
    void mark_end(int64_t now)
    {
        if (key_ >= 0)
            ended_ = ended(now);
    }
    int64_t due(int64_t now) const { return key_ >= 0 && until_ > now ? until_ : -1; }
    int reach() const { return px(dilate_) + px(blur_); }
    bool draw(Canvas& c, Fonts& f, const std::vector<GlowText>& t, size_t n, Rect clip, const Zoom& z, int64_t now,
              int a = 256);
    bool raster(Canvas& c, Fonts& f, const std::vector<GlowText>& t, Rect clip);
    bool prepare(Fonts& f, const std::vector<GlowText>& t, size_t n, Rect clip, const Zoom& z = {});
    bool paint(Canvas& c, Fonts& f, const std::vector<GlowText>& t, size_t n, Rect clip, const Zoom& z, int a);
    Rect rect(Rect clip) const;
    uint64_t name(Fonts& f, const std::vector<GlowText>& t, size_t n, Rect clip, Rect& r) const;
    uint64_t sig() const { return sig_; }

private:
    bool build(Fonts& f, const std::vector<GlowText>& t, size_t n, Rect clip, const Zoom& z);
    bool ended(int64_t now) const
    {
        int back = tok::motion_press >> kFxBits;
        return (fade_at_ >= 0 && now >= fade_at_ + back) || (until_ >= 0 && now >= until_);
    }

    GlowMask mask_;
    int key_ = -1, x_ = 0, y_ = 0, ox_ = 0, oy_ = 0;
    int64_t at_ = 0, fade_at_ = -1, until_ = -1;
    bool ended_ = false;
    fx level_ = -1;
    uint64_t sig_ = 0;
    fx dilate_, blur_, alpha_;
};

struct AskRows {
    static constexpr int kMax = 16;
    int from = 0, step = 1, lead = 0, base = 0, edge = 0, n = 0;
    int row[kMax] = {}, rank[kMax] = {};
    int rank_of(int r) const
    {
        int k = (r - from) * step;
        return k >= 0 && k < lead ? k : base + (r < edge ? edge - r : r - edge);
    }
};

using RowMeasure = std::function<void(Fonts&, int, const Row&, RowLines&)>;

class ListView {
public:
    void attach(const ListModel* m, fx pitch, fx top, fx bottom, fx collapse = 0);
    void rebind(const ListModel* m) { m_ = m; }
    void set_bottom(fx bottom);
    void set_top(fx top);
    void set_fonts(Fonts* f, RowMeasure m = {});
    bool table_owed() const { return owed_ > 0 || (fonts_ && !ready_ && fonts_->faces_ready()); }
    bool table_step(int64_t now);
    uint32_t table_ver() const { return table_ver_; }
    uint32_t view_ver() const { return view_ver_; }
    bool settle_view(bool take = true);
    void set_view(pos64 off);
    void table_view(int anchor);
    void reset_model(const ListModel* m, int64_t now) { reset_model(m, now, focus_key()); }
    void reset_model(const ListModel* m, int64_t now, uint64_t key);
    bool keep_motion(const ListModel* m, int was, uint64_t key);
    uint64_t focus_key() const { return m_ && row_ < m_->count() ? m_->key(row_, col_) : 0; }
    const ListModel* model() const { return m_; }

    int focus_row() const { return rest_ && rest_frow_ >= 0 ? rest_frow_ : row_; }
    int64_t focus_end() const { return alpha_in_.end(); }
    int focus_col() const { return rest_ && rest_frow_ >= 0 ? rest_fcol_ : col_; }
    void set_focus(int row, int col, int64_t now, bool animate);
    bool move(int delta, int64_t now);
    bool move_row(int delta, int64_t now);
    bool move_col(int delta, int64_t now);
    bool page_by(int dir, int64_t now);
    void ensure_visible(int64_t now);
    bool lift_focus(fx y, int64_t now);
    bool to_top(int64_t now);
    void scroll_to(int64_t now, pos64 to, int row, int ms, Curve c);

    static constexpr int kByPlace = -2;
    void press(fx x, fx y, int64_t at, int64_t now, int row = kByPlace, bool late = false);
    int hit(fx x, fx y, int& col, bool& ring);
    bool ring_in(int row, fx x, fx y, int rx, int ry, int rr) const;
    fx hit_h(int row, bool& box, bool& line);
    void unpress_focus(int64_t now);
    void set_unpress(int row, int col)
    {
        was_row_ = row;
        was_col_ = col;
    }
    void drop_unpress() { was_row_ = -1; }
    void move_touch(fx x, fx y, int64_t at, int64_t now);
    bool release(fx x, fx y, int64_t at, int64_t now, int& tap_row, int& tap_col);
    bool dragging() const { return drag_; }
    bool caught() const { return down_ && caught_; }
    bool edge_dragging() const { return edge_.on(); }
    bool edge_near() const { return down_ && edge_.near(); }
    bool pressed() const { return down_; }
    int pressed_row() const { return down_ && !drag_ ? down_row_ : -1; }
    bool ring_down() const { return ring_down_; }
    int ring_row() const { return ring_down_ ? down_row_ : -1; }
    int pressed_col() const { return down_col_; }
    void cancel()
    {
        down_ = drag_ = false;
        edge_.drop();
        down_row_ = -1;
        press_.drop();
        glow_.clear();
        back_glow_.clear();
        scroll_.end_drag();
    }

    bool press_rows = false, first_docks = false, art_rows = false, thumb_shown = false;
    fx box_l = 0, box_r = 0, box_h = 0;
    bool box_row = false;
    int ring_x = 0, ring_y = 0, ring_r = 0;
    bool ring_rows = false;
    fx press_draw(int row, int col, int64_t now)
    {
        fx l = rest_ ? 0 : press_.look(item(row, col), now);
        bool ring = ring_down_ && row == down_row_;
        slot(row).ring_lit = ring ? l : 0;
        return kOne;
    }
    fx press_scale(int row, int col, int64_t now) const { return press_.scale(item(row, col), now); }
    fx press_frame(int row, int col, int64_t now)
    {
        fx l = rest_ ? 0 : press_.look(item(row, col), now);
        return press_.ring(item(row, col), now) > 0 ? l : 0;
    }
    fx press_look(int row, int col, int64_t now) { return rest_ ? 0 : press_.look(item(row, col), now); }
    void press_record(int row, int col, int64_t now)
    {
        if (!rest_)
            press_.look(item(row, col), now);
    }
    bool press_stale(int64_t now) const;
    int64_t press_due(int64_t now) const { return press_.due(now); }
    void hold_presses(int64_t now)
    {
        press_.hold(now);
        press_.cut_ring(now);
    }
    void cut_rings(int64_t now) { press_.cut_ring(now); }
    void untap(int64_t now) { press_.untap(now); }
    void reset_presses()
    {
        press_.reset();
        glow_.clear();
        back_glow_.clear();
    }
    PressGlow* glow(int row, int64_t now);
    PressGlow& glow_at(int k) { return k ? back_glow_ : glow_; }
    fx row_lit(int row, int64_t now) const { return press_.lit(item(row, 0), now); }
    void set_glow_off(bool on) { glow_off_ = on; }
    void set_rest(bool on) { rest_ = on; }
    int rest_row() const { return rest_row_; }
    void set_rest_row(int row) { rest_row_ = row; }
    void set_rest_step(int row, bool up) { set_rest_mix(row, up ? kOne : 0); }
    void set_rest_mix(int row, fx t)
    {
        step_row_ = row;
        step_t_ = t;
    }
    void set_rest_focus(int row, int col)
    {
        rest_frow_ = row;
        rest_fcol_ = col;
    }
    int prev_row() const { return prev_row_; }
    void key_down(int64_t now);
    void key_up(int64_t now) { press_.key_up(now); }
    const PressSlots& presses() const { return press_; }

    bool step(int64_t now);
    bool moving() const { return scroll_.moving() || drag_; }
    bool sliding() const { return slid_ && scroll_.animating() && !drag_; }
    bool glow_live(int64_t now) const { return glow_.live(now) || back_glow_.live(now); }
    bool glow_moving(int64_t now) const { return glow_.moving(now) || back_glow_.moving(now); }
    bool animating(int64_t now) const;
    bool focus_moving(int64_t now) const;
    Rect row_rect(int row, int pad) const;
    void held_rows(HeldRows& out, int64_t now) const;
    void touch_rows(HeldRows& out, int64_t now) const;
    void timed_rows(HeldRows& out, int64_t now) const;
    void accent_rows(HeldRows& out) const;
    void owe_rows(HeldRows& drawn, Rect body, HeldRows& out, int64_t now) const;
    pos64 offset() const { return scroll_.pos(); }
    int view_px() const { return paint_ ? paint_view_ : px64((pos64)top_ - scroll_.pos()); }
    void set_paint(int view, pos64 lo, pos64 hi)
    {
        paint_ = true;
        paint_view_ = view;
        paint_lo_ = lo;
        paint_hi_ = hi;
    }
    void end_paint() { paint_ = false; }
    bool painting() const { return paint_; }
    int paint_dy() const { return paint_ ? paint_view_ - px64((pos64)top_ - scroll_.pos()) : 0; }
    pos64 row_top(int row) const { return add_.empty() || row <= 0 ? (pos64)row * pitch_ : grown_top(row); }
    pos64 row_h(int row) const { return pitch_ + (row >= 0 && (size_t)row < add_.size() ? add_[(size_t)row] : 0); }
    int row_px(int row) const { return px64(row_top(row)) + view_px(); }
    uint32_t gen() const { return gen_; }
    pos64 lift() const { return lift_at(scroll_.pos()); }
    Scroll& scroll() { return scroll_; }
    const Scroll& scroll() const { return scroll_; }

    fx pitch() const { return pitch_; }
    fx top() const { return top_; }
    fx bottom() const { return bottom_; }
    fx collapse() const { return collapse_; }
    fx above() const { return above_; }
    void set_above(fx a) { above_ = a; }
    int first_visible() const;
    int share_row() const;
    int first_drawn() const;
    int last_visible() const;
    int first_at(pos64 off) const;
    int last_at(pos64 off) const;
    bool slow() const;
    AskRows asks(bool bottom_first, bool above, int ahead, int budget) const;
    void log_fling(const char* name);
    fx row_alpha(int row, int64_t now, fx focused, fx other) const;
    void set_rest_fade(int64_t at) { rest_fade_ = at; }
    fx row_flat(int row, fx a) const;

    Row& slot(int row);
    void invalidate();
    void refill(int row);
    size_t slot_count() const { return slots_.size(); }
    int fills() const { return fills_; }

    int col_at(fx x) const;
    int row_at(fx y) const;
    int bands(int* y, int max) const;
    std::vector<int> cell_x;
    fx cell_h = 0;
    fx cell_w = 0;
    fx left = 0;
    int hide_title = -1;

private:
    pos64 lift_at(pos64 off) const { return std::clamp<pos64>(off, 0, collapse_); }
    Rect row_band(int row, int pad, bool drawn) const;
    void held_band(HeldRows& out, int64_t now, bool drawn) const;
    void clamp_focus();
    void refit();
    void sync_limit();
    void focus_after_scroll(int64_t now);
    void scroll_into(int row, int64_t now);
    static int item(int row, int col) { return row * 4 + col; }
    bool pressable(int row, int col);
    void arm_glow(int row, int64_t now);
    pos64 grown_top(int row) const;
    int row_of(pos64 c) const;
    int row_from(pos64 c) const;
    int hold_row() const;
    void table_start();
    void table_rows(int from, int to, int anchor);
    void table_fit();
    bool table_epoch(int64_t now);
    bool table_slice(int64_t now);
    bool table_row(int row, int anchor, pos64& shift, pos64& aim, pos64& reach);
    RowLines table_lines(int row, const Row& r);
    bool table_put(int row, const RowLines& l, uint32_t key, int anchor, pos64& shift, pos64& aim, pos64& reach);
    bool table_land(int anchor, pos64& shift, pos64& aim, pos64& reach);
    void table_settle(pos64 shift, pos64 aim, pos64 reach);

    const ListModel* m_ = nullptr;
    fx pitch_ = 0, top_ = 0, bottom_ = 0, collapse_ = 0, above_ = 0;
    Scroll scroll_{ScrollKind::List};
    int aim_row_ = 0, reach_row_ = 0;
    int row_ = 0, col_ = 0;
    int prev_row_ = -1;
    int64_t focus_at_ = -1000000;
    Tween alpha_in_, alpha_out_;
    bool down_ = false, drag_ = false, slid_ = false, caught_ = false;
    fx down_x_ = 0, down_y_ = 0;
    DragStart start_;
    int down_row_ = -1, down_col_ = 0;
    int was_row_ = -1, was_col_ = 0;
    bool ring_down_ = false;
    EdgeDrag edge_;
    int fling_rest_ = -1, landed_ = -1;
    bool grabbed_ = false;
    Velocity vel_;
    std::vector<Row> slots_;
    Row outside_;
    uint32_t gen_ = 1;
    int fills_ = 0;
    PressSlots press_;
    PressGlow glow_, back_glow_;
    bool glow_off_ = false, rest_ = false, paint_ = false;
    fx step_t_ = 0;
    int64_t rest_fade_ = -1;
    int rest_row_ = -1, step_row_ = -1, rest_frow_ = -1, rest_fcol_ = 0, paint_view_ = 0;
    pos64 paint_lo_ = 0, paint_hi_ = 0;
    Fonts* fonts_ = nullptr;
    RowMeasure measure_;
    std::vector<uint32_t> keys_;
    std::vector<RowLines> lines_;
    std::vector<fx> add_;
    std::vector<pos64> pre_;
    struct RowLate {
        int row;
        uint32_t key;
        RowLines l;
    };
    static constexpr int kLateRows = 32;
    std::vector<RowLate> late_;
    int late_at_ = kLateRows;
    Row scratch_;
    int lo_ = -1, hi_ = 0, owed_ = 0;
    uint32_t table_ver_ = 0, view_ver_ = 0, view_drawn_ = 0;
    bool ready_ = true, bold_ = false;
    int64_t table_ns_ = 0, table_at_ = -1000000;
};

}
