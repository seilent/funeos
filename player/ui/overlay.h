#pragma once
#include <algorithm>
#include <climits>
#include <string>
#include <vector>

#include "../core/event.h"
#include "../gfx/canvas.h"
#include "../gfx/font.h"
#include "../gfx/glyph.h"
#include "../gfx/wrap.h"
#include "../lib/section.h"
#include "list.h"
#include "scrollbar.h"

namespace fd {

class ItemsModel : public ListModel {
public:
    std::vector<std::string> items;
    int count() const override { return (int)items.size(); }
    void fill(int row, Row& out) const override
    {
        if (row >= 0 && row < count())
            out.primary = items[row];
    }
    uint64_t key(int row, int) const override { return (uint64_t)row + 1; }
    bool find(uint64_t key, int& row, int& col) const override
    {
        row = (int)key - 1;
        col = 0;
        return row >= 0 && row < count();
    }
};

struct SheetLook {
    fx rise = kOne, alpha = kOne, scrim = kOne;
};

SheetLook sheet_in(int64_t e);
SheetLook sheet_out(int64_t e, SheetLook from = {});
int sheet_in_ms();
int sheet_out_ms(SheetLook from = {});

class Menu {
public:
    enum Form { Sheet, Dialog };
    void open(Form f, const std::string& title, const std::vector<std::string>& items, int64_t now,
              bool read_only = false, int mixed_row = -1, bool mixed_title = false, int lead = 0);
    Form form() const { return form_; }
    bool read_only() const { return read_only_; }
    void value(int focus, int mark, bool wrap, int64_t now);
    void mark(int i) { mark_ = i; }
    int mark() const { return mark_; }
    void cells(std::vector<std::string> values, std::vector<bool> mixed, int edit);
    void mixed_rows(std::vector<bool> mixed)
    {
        mixed_ = std::move(mixed);
        laid_ = false;
    }
    bool mixed(int i) const { return i == mixed_row_ || (i >= 0 && (size_t)i < mixed_.size() && mixed_[(size_t)i]); }
    bool mixed_title() const { return mixed_title_; }
    void path_rows(std::vector<bool> paths)
    {
        paths_ = std::move(paths);
        laid_ = false;
    }
    void tail(int first)
    {
        tail_ = first;
        laid_ = false;
    }
    int tail() const { return std::min(tail_, model_.count()); }
    void split_rows(std::vector<bool> splits)
    {
        splits_ = std::move(splits);
        laid_ = false;
    }
    void gap_rows(std::vector<bool> gaps)
    {
        gaps_ = std::move(gaps);
        laid_ = false;
    }
    void notes(std::vector<std::string> lines, std::vector<bool> gaps, std::vector<bool> splits = {})
    {
        notes_ = std::move(lines);
        note_gaps_ = std::move(gaps);
        note_splits_ = std::move(splits);
        np_.s.set(0);
        laid_ = false;
    }
    const std::vector<std::string>& note_lines() const { return notes_; }
    const std::vector<bool>& note_gaps() const { return note_gaps_; }
    bool notes_by(int delta);
    bool notes_hit(fx y) const;
    void lead_parts(std::vector<std::string> subs, bool mixed_subs = false)
    {
        subs_ = std::move(subs);
        mixed_subs_ = mixed_subs;
        laid_ = false;
    }
    const std::vector<std::string>& subs() const { return subs_; }
    int edit() const { return edit_; }
    void edits(std::vector<bool> changed, std::vector<bool> off)
    {
        edits_ = std::move(changed);
        offs_ = std::move(off);
        own_values_ = true;
        laid_ = false;
    }
    bool edited(int i) const { return i == edit_ || (i >= 0 && (size_t)i < edits_.size() && edits_[(size_t)i]); }
    bool off(int i) const { return i >= 0 && (size_t)i < offs_.size() && offs_[(size_t)i]; }
    void swatches(std::vector<uint32_t> colors)
    {
        swatches_ = std::move(colors);
        laid_ = false;
    }
    const std::vector<uint32_t>& swatches() const { return swatches_; }
    bool step(int delta, int64_t now, bool hold = false);
    bool reveal_focus(bool select = false);
    bool readable(int i) const;
    bool bring(int i, int64_t now);
    ListView& list() { return list_; }
    int focus() const { return list_.focus_row(); }
    const std::string& title() const { return title_; }
    const std::vector<std::string>& items() const { return model_.items; }
    Rect render(Canvas& c, Fonts& f, int64_t now, bool thumb = true);
    Rect render_placed(Canvas& c, Fonts& f, int64_t now, bool thumb);
    void warm(Fonts& f, std::vector<WarmText>& out);
    bool same(const Menu& o) const
    {
        return form_ == o.form_ && read_only_ == o.read_only_ && mixed_title_ == o.mixed_title_ &&
               mixed_row_ == o.mixed_row_ && lead_ == o.lead_ && tail_ == o.tail_ && top_px_ == o.top_px_ &&
               bottom_px_ == o.bottom_px_ && room_ == o.room_ && letters_.y0 == o.letters_.y0 &&
               letters_.y1 == o.letters_.y1 && title_ == o.title_ && model_.items == o.model_.items;
    }
    void take(const Menu& o, int64_t now)
    {
        uint32_t serial = serial_;
        *this = o;
        serial_ = serial;
        list_.rebind(&model_);
        fade_ = ThumbFade{};
        track_thumb(now);
    }
    Thumb track_thumb(int64_t now);
    void set_frame(int top, int bottom, bool room = false, Rect letters = {})
    {
        top_px_ = top;
        bottom_px_ = bottom;
        room_ = room;
        letters_ = letters;
    }
    int bottom_px() const { return bottom_px_; }
    Rect bounds() const { return bounds_; }
    int panel_h() const { return panel_h_; }
    int first() const { return first_; }
    struct At {
        int first = 0, sub = 0;
        bool free = false;
    };
    At at() const;
    void back_to(At at)
    {
        want_ = at;
        want_on_ = true;
        if (!at.free)
            return;
        first_ = at.first;
        free_ = true;
    }
    bool at_top() const { return top_of(grip()); }
    bool at_top(fx y) const { return top_of(takes_notes(y) ? np_ : rp_); }
    void place(Fonts& f, int64_t now);
    bool scrolls() const { return scrolls_; }
    bool dragging() const { return touch_ == Touch::Drag; }
    bool edge_dragging() const { return dragging() && edge_.on(); }
    bool gliding() const { return rp_.s.moving() || np_.s.moving(); }
    bool flinging() const { return rp_.s.flinging() || np_.s.flinging(); }
    bool pulls() const { return dragging() || grip().s.late(); }
    bool moves() const { return busy(live_notes_); }
    bool on_notes() const { return live_notes_; }
    bool both() const { return rp_.on && np_.on; }
    bool turning() const { return grip_notes_ != live_notes_; }
    void turn()
    {
        live_notes_ = grip_notes_;
        grip().s.bound(INT64_MIN, INT64_MAX);
    }
    int heading() const { return heading_; }
    pos64 offset() const { return live().s.pos(); }
    int view_px() const { return live().view(); }
    int goal_px() const { return live().s.animating() ? px64(live().s.target()) : view_px(); }
    int total_px() const { return live().total(); }
    Rect window() const { return live().window(); }
    bool takes(fx y) const { return rp_.on || takes_notes(y); }
    void settle();
    bool grab(fx x, fx y, int64_t at, int64_t now);
    bool drag(fx x, fx y, fx x0, fx y0, int64_t at, int64_t now);
    bool release(fx y, int64_t at, int64_t now, bool stop);
    void drop_touch(int64_t now);
    void halt()
    {
        touch_ = Touch::Up;
        rp_.s.freeze();
        np_.s.freeze();
    }
    bool advance(int64_t now);
    void bound(int y0, int y1);
    void pin() { grip().s.bound(grip().s.pos(), grip().s.pos()); }
    void hold(int64_t now) { grip().s.hold(now); }
    void give_up() { grip().s.give_up(); }
    void focus_row(int i, int64_t now)
    {
        list_.set_focus(i, 0, now, false);
        placed_focus_ = i;
    }
    uint64_t head_key() const;
    bool fading(int64_t now) const { return list_.animating(now) || list_.animating(drawn_at_); }
    bool glow_moving(int64_t now) const { return glow_.moving(now); }
    bool laid() const { return laid_; }
    void press_apart(bool on) { apart_ = on; }
    Rect press_rect() const;
    void render_press(Canvas& c, Fonts& f, int64_t now);
    void render_list(Canvas& c, Fonts& f, int a);
    struct RowStamp {
        uint64_t key = 0;
        int y0 = 0, y1 = 0;
    };
    void row_stamps(std::vector<RowStamp>& out) const;
    struct InkSpan {
        Rect r;
        int a = 256;
    };
    int ink_spans(int y0, int y1, int64_t now, int baked, InkSpan* out, int cap) const;
    Rect swatch_ring() const;
    void set_title_clip(bool on)
    {
        title_clip_ = on;
        laid_ = false;
    }
    void set_whole_rows(bool on)
    {
        whole_rows_ = on;
        laid_ = false;
    }
    bool title_shown() const { return title_shown_; }
    Rect title_rect() const { return title_rect_; }
    int shown() const { return shown_; }
    int pinned() const { return pin_; }
    void press(int i)
    {
        press_ = line_row(i) || off(i) ? -1 : i;
        unglow_ = false;
        if (press_ < 0 || press_ != glow_.key())
            glow_.clear();
    }
    void drop_glow()
    {
        unglow_ = true;
        glow_.clear();
    }
    int glow_key() const { return glow_.key(); }
    int pressed() const { return press_; }
    int press_baked() const { return press_leaves() ? -1 : press_; }
    uint32_t serial() const { return serial_; }
    bool press_only(int64_t now) const { return !list_.animating(now) && !list_.animating(drawn_at_); }
    Rect row_rect(int i) const
    {
        for (const auto& r : rows_)
            if (r.first == i)
                return r.second;
        return {};
    }
    int hit(fx y) const;
    bool lead_hit(fx y) const;
    bool title_hit(fx x, fx y) const;
#if FD_DEVCTL
    int lead() const { return lead_; }
    Rect notes_rect() const { return np_.window(); }
    bool sliver(int i) const
    {
        Rect r = row_rect(i);
        if (form_ == Dialog)
            return laid_ && !line_row(i) && !readable(i);
        return rp_.on && laid_ && i >= pin_ && !r.empty() && 2 * (r.y1 - r.y0) < row_h(i);
    }
#endif
    bool animating(int64_t now) const
    {
        return list_.animating(now) || list_.animating(drawn_at_) || glow_.moving(now);
    }
    bool thumb_stale(int64_t now) const { return fade_.fading(now) || bar_.faded(fade_.at(now)) != thumb_; }
    bool relayout_owed() const { return relayout_; }
    Rect thumb_rect() const { return bar_.r.unite(thumb_.r); }
    ThumbFade& thumb_fade() { return fade_; }
    const ThumbFade& thumb_fade() const { return fade_; }

private:
    struct SubPart {
        std::string text;
        TextBlock b;
    };
    struct NoteRow {
        size_t k;
        int line, h;
    };
    struct Styles {
        TextStyle title, item, mixed, value, count;
    };
    Styles styles() const;
    const TextStyle& row_style(const Styles& y, int i) const
    {
        size_t u = (size_t)i;
        return value_ && i < lead_                                      ? y.value
               : i == mixed_row_ || (u < mixed_.size() && mixed_[u]) ? y.mixed
                                                                         : y.item;
    }
    enum class Touch : uint8_t { Up, Down, Drag, Off };
    struct Pane {
        Scroll s{ScrollKind::List};
        std::vector<int> y, lines;
        int top = 0, h = 0;
        bool on = false;
        int total() const { return y.empty() ? 0 : y.back(); }
        int view() const { return px64(s.pos()); }
        int view_in() const { return std::clamp(view(), 0, std::max(0, total() - h)); }
        Rect window() const { return {0, top, kPortraitW, top + h}; }
        const std::vector<int>& stops() const { return lines.empty() ? y : lines; }
    };
    struct RowInk {
        int text = 256, value = 256;
        bool glow = false, ring = false;
    };
    int row_at(fx y) const;
    int dialog_top() const;
    bool lay_owed(Fonts& f, int px) const { return !laid_ || lay_px_ != px || (!lay_ready_ && f.faces_ready()); }
    void layout(Fonts& f);
    Pane& grip() { return grip_notes_ ? np_ : rp_; }
    const Pane& grip() const { return grip_notes_ ? np_ : rp_; }
    Pane& live() { return live_notes_ ? np_ : rp_; }
    const Pane& live() const { return live_notes_ ? np_ : rp_; }
    bool takes_notes(fx y) const { return np_.on && (notes_hit(y) || (!rp_.on && row_at(y) >= 0)); }
    bool top_of(const Pane& p) const { return p.on ? p.s.aim() == 0 : first_ <= pin_; }
    bool busy(bool notes) const
    {
        const Pane& p = notes ? np_ : rp_;
        return p.s.moving() || p.s.late() || (grip_notes_ == notes && dragging());
    }
    bool held() const { return rp_.on ? busy(false) : np_.on && busy(true); }
    bool press_leaves() const { return apart_ && rp_.on && !live_notes_; }
    void place_view(bool fresh);
    void lay_rows();
    void lay_notes_bar();
    void lay_grip();
    void lay_stops(Fonts& f, const Styles& y);
    bool scrolled(const Pane& p, int was, int64_t now);
    void follow_focus(int64_t now);
    bool runs_on(int i);
    int shows_at(int i, int off) const;
    bool pane_to(Pane& p, int to);
    bool pane_by(Pane& p, int delta);
    bool body_by(int delta, bool line);
    int row_top(int i) const { return rp_.top + rp_.y[(size_t)(i - pin_)] - rp_.view(); }
    int row_h(int i) const { return rp_.y[(size_t)(i - pin_) + 1] - rp_.y[(size_t)(i - pin_)]; }
    int value_top(int i) const { return vt_[(size_t)i] - (h_[(size_t)i] - row_h(i)); }
    bool line_row(int i) const { return read_only_ || i < lead_ || i >= tail_; }
    bool swatch_row(int i) const { return i >= lead_ && (size_t)(i - lead_) < swatches_.size(); }
    bool sub_rows() const { return (form_ == Dialog && lead_ > 0) || !subs_.empty(); }
    TextStyle value_style(const Styles& y, int i) const;
    fx line_alpha(int i) const;
    RowInk list_ink(int i, int a) const;
    void draw_row(Canvas& c, Fonts& f, const Styles& y, int i, int rt, int rh, const RowInk& ink, int64_t now);
    void draw_notes(Canvas& c, Fonts& f, const TextStyle& s, int top, int a);
    Form form_ = Dialog;
    bool read_only_ = false, mixed_title_ = false, value_ = false, wrap_ = false, mixed_subs_ = false;
    int mixed_row_ = -1, lead_ = 0, tail_ = INT_MAX, mark_ = -1, edit_ = -1;
    bool cells_ = false;
    std::vector<std::string> values_;
    std::vector<bool> mixed_, paths_, splits_, gaps_, note_gaps_, note_splits_;
    std::vector<bool> edits_, offs_;
    bool own_values_ = false;
    std::vector<std::string> subs_, notes_;
    int fixed_h_ = 0, notes_gap_ = 0;
    bool laid_ = false, lay_ready_ = false, top_open_ = false;
    int lay_px_ = 0, title_h_ = 0, pad_ = 0;
    TextBlock title_b_;
    std::vector<TextBlock> row_b_, val_b_, note_b_;
    std::vector<std::vector<SubPart>> sub_b_;
    std::vector<int> h_, vx_, tr_, vt_;
    std::vector<bool> under_;
    std::vector<NoteRow> nr_;
    std::vector<uint32_t> swatches_;
    std::string title_;
    ItemsModel model_;
    ListView list_;
    int top_px_ = 0, bottom_px_ = kPortraitH;
    bool room_ = false;
    int panel_h_ = 0, first_ = 0, shown_ = 0, pin_ = 0, max_first_ = 0;
    fx items_top_ = 0;
    Rect title_rect_, bounds_, letters_;
    int64_t drawn_at_ = -1;
    Thumb bar_, thumb_;
    ThumbFade fade_;
    int drawn_first_ = 0;
    int title_base_ = 0, placed_focus_ = -1, heading_ = 1;
    At want_;
    bool want_on_ = false, scrolls_ = false, apart_ = false, caught_ = false;
    Touch touch_ = Touch::Up;
    DragStart start_;
    fx last_y_ = 0;
    Pane rp_, np_;
    bool live_notes_ = false, grip_notes_ = false;
    EdgeDrag edge_;
    ThumbMap edge_map() const;
    Velocity vel_;
    bool free_ = false, flow_ = false, relayout_ = false;
    bool title_shown_ = false, title_clip_ = false, whole_rows_ = false;
    int press_ = -1;
    bool unglow_ = false;
    PressGlow glow_;
    uint32_t serial_ = 0;
    std::vector<std::pair<int, Rect>> rows_;
    std::vector<fx> ends_;
};

struct JumpLay {
    int cols;
    fx pitch, gap, left, top, exit_x, exit_top;
    bool exit_centred, search_cell;
};

constexpr JumpLay jump_lay()
{
    const bool land = landscape();
    JumpLay l{};
    l.cols = (land ? tok::jumpColsLand : tok::jumpCols) >> kFxBits;
    l.pitch = land ? tok::jumpPitchLand : tok::jumpPitch;
    l.gap = land ? tok::jumpGapLand : tok::jumpGap;
    l.left = land ? tok::jumpLeftLand : tok::jumpLeft;
    l.top = land ? tok::jumpTopLand : tok::jumpTop;
    l.exit_x = land ? l.left : tok::jumpExitCx;
    l.exit_top = tok::jumpExitTop - tok::jumpTop;
    l.exit_centred = !land;
    l.search_cell = land;
    return l;
}

class JumpGrid {
public:
    static constexpr int kExit = -1;
    static constexpr int kSearch = kSectionCount;

    void open(const bool avail[kSectionCount], int section, bool search = true);
    bool search() const { return search_; }
    bool search_row() const { return search_ && !jump_lay().search_cell; }
    bool search_lit(int64_t now) const;
    fx clip() const;
    int clip_px() const;
    fx band_end() const;
    Rect search_rect() const;
    void lift()
    {
        lifted_ = true;
        press_.reset();
    }
    bool lifted() const { return lifted_; }
    int focus() const { return focus_; }
    bool step(int delta, int64_t now);
    bool pad(PadKey k, int64_t now);
    static constexpr int kDecos = 3;
    static constexpr JumpLay kLay = jump_lay();
    static constexpr int kSlotCount = kSectionCount + (kLay.search_cell ? 2 : 1);
    static constexpr int kRowInk = 2 + 3 * kLay.cols;
    static constexpr int kInk = (kSlotCount + kLay.cols - 1) / kLay.cols * kRowInk;
    static constexpr int kRowsShown = (tok::canvasH + kLay.pitch - kLay.gap) / kLay.pitch + 1;
    static constexpr int kInkShown = kRowsShown * kRowInk + 3 * kLay.cols + 2;
    int ink(Fonts& f, Rect out[kInk]) const;
    void render_content(Canvas& c, Fonts& f, int64_t now, Rect band, int ox, int oy);
    int content_px() const;
    Rect deco_cell(int i) const;
    Thumb track_thumb(int64_t now, bool held = false);
    Rect thumb_rect() const { return bar_.r.unite(thumb_.r); }
    int decos(int out[kDecos]) const;
    Rect deco_rect(int i) const;
    void render_deco(Canvas& c, Fonts& f, int i, int64_t now, int ox, int oy, bool opaque = true);
    void render_search(Canvas& c, Fonts& f, int64_t now, int ox, int oy);
    int pos_px() const { return px((fx)scroll_.pos()); }
    int hit(fx x, fx y) const;
#if FD_DEVCTL
    void rect_of(int i, fx& x0, fx& y0, fx& x1, fx& y1) const
    {
        JumpLay l = jump_lay();
        if (i == kSearch && search_row()) {
            x0 = l.left - l.gap / 2;
            x1 = x0 + l.cols * l.pitch;
            y0 = clip();
            y1 = bottom_;
            return;
        }
        fx cx, cy;
        cell_center(i, cx, cy);
        x0 = cx - l.pitch / 2;
        x1 = x0 + l.pitch;
        y0 = cy - l.pitch / 2;
        y1 = std::min(y0 + l.pitch, clip());
    }
#endif
    bool has(int i) const { return i >= 0 && i < kSectionCount && avail_[i]; }
    void press(const Event& e, int64_t now);
    void press(fx x, fx y, int64_t at, int64_t now);
    bool move_touch(const Event& e, int64_t now);
    bool move_touch(fx x, fx y, int64_t at, int64_t now);
    int release(const Event& e, int64_t now);
    int release(fx x, fx y, int64_t at, int64_t now);
    bool advance(int64_t now);
    bool moving() const { return scroll_.moving(); }
    bool dragging() const { return drag_; }
    void stop_scroll();
    void cancel_touch();
    pos64 offset() const { return scroll_.pos(); }
    pos64 aim() const { return scroll_.aim(); }
    pos64 limit() const { return scroll_.limit(); }
    void set_bottom(fx b, fx at);
    void key_down(int64_t now) { press_.key_down(focus_, focus_ != kExit, now); }
    void set_glyphs(GlyphCache* g) { glyphs_ = g; }
    static void icons(std::vector<Icon>& out);
    static void warm(std::vector<WarmText>& out);
    void key_up(int64_t now) { press_.key_up(now); }
    bool animating(int64_t now) const { return press_.stale(now); }
    int64_t press_due(int64_t now) const { return press_.due(now); }
    void reset_presses() { press_.reset(); }
    const PressSlots& presses() const { return press_; }
    void cell_center(int i, fx& x, fx& y) const;
    bool thumb_stale(int64_t now) const { return fade_.fading(now) || bar_.faded(fade_.at(now)) != thumb_; }
    ThumbFade& thumb_fade() { return fade_; }
    const ThumbFade& thumb_fade() const { return fade_; }

private:
    fx cell_x(int slot) const;
    void draw_exit(Canvas& c, Fonts& f);
    static void exit_pen(Fonts& f, int top, int& x64, int& base);
    static void letter_pen(Fonts& f, Rect t, const char* l, int& x64, int& base);
    fx cell_y(int slot) const;
    Rect cell_rect(int i) const;
    void draw_cell(Canvas& c, Fonts& f, int i, int64_t now);
    void draw_letter(Canvas& c, Fonts& f, Rect t, int i, const char* l, fx a, fx lit, int64_t now);
    void draw_search(Canvas& c, int64_t now);
    bool step_focus(int delta, int64_t now);
    void set_focus(int i, int64_t now);
    pos64 offset_for(int i, pos64 off) const;
    bool in_band(int slot, pos64 off) const;
    void focus_after_scroll(int64_t now);
    pos64 limit_of() const;

    GlyphCache* glyphs_ = nullptr;
    fx bottom_ = tok::canvasH;
    bool avail_[kSectionCount] = {};
    bool search_ = true;
    int focus_ = -1;
    PressSlots press_;
    PressGlow glow_, back_glow_;
    Scroll scroll_{ScrollKind::Grid};
    Velocity vel_;
    bool down_ = false, drag_ = false, caught_ = false, lifted_ = false, deco_ = false;
    DragStart start_;
    int dx_ = 0, dy_ = 0;
    fx down_x_ = 0, down_y_ = 0;
    Thumb bar_, thumb_;
    ThumbFade fade_;
};

}
