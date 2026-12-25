#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "../core/input.h"
#include "../core/tween.h"
#include "../gfx/canvas.h"
#include "../gfx/font.h"
#include "eqpane.h"
#include "rows.h"

namespace fd {

struct UsbDacState {
    bool configured = false, up = false, live = false, dop = false, failed = false, feeding = false;
    uint32_t rate = 0;
    bool operator==(const UsbDacState& o) const
    {
        return configured == o.configured && up == o.up && live == o.live && dop == o.dop && failed == o.failed &&
               feeding == o.feeding && rate == o.rate;
    }
    bool operator!=(const UsbDacState& o) const { return !(*this == o); }
};

constexpr int64_t kUsbDacSwitchMs = 3000;

class UsbDacPage {
public:
    enum class Act {
        None, Back, EqChanged, EqDelete, EqRename, EqBand, EqBandAdded, EqImport, EqPick, EqExport, Gain, Feedback, Output, EqUpdate, EqReset
    };
    enum Pivot { Host, Eq, Settings };
    static constexpr bool kRestFrame = true;
    struct SRow {
        Act act = Act::None;
        std::string title, value;
        std::vector<std::string> words;
        bool operator==(const SRow& o) const
        {
            return act == o.act && title == o.title && value == o.value && words == o.words;
        }
    };

    explicit UsbDacPage(Fonts& f) : fonts_(f), eq_(f) {}
    void start();
    void set_eq(EqStore* s) { eqs_ = s; }
    void set_eq_output(int out, int64_t now);
    void set_scratch(Surface s, Surface leave = {})
    {
        scratch_ = s;
        motion_.set_panes(s, leave);
    }
    void pivot_prepare(int64_t now);
    void keep_leave(int64_t now);
    void pivot_drop() { land(); }
    void unpress_focus(int64_t now);
    void drop_unpress()
    {
        was_focus_ = -1;
        eq_.list().drop_unpress();
    }
    uint64_t pane_stamp() const;
    uint64_t pane_version() const;
    bool pane_live(int64_t now) const
    {
        (void)now;
        return false;
    }
    int pivot_rows(int64_t now, Rect* out, int cap) const;
    Thumb pivot_tick(int64_t now);
    PaneGround pivot_ground() const { return PaneGround::page(ui_scheme()); }
    void set_twin(bool on) { twin_ = on; }
    void set_rest(bool on)
    {
        rest_ = on;
        eq_.set_rest(on);
    }
    void set_lift(bool on) { eq_.set_lift(on); }
    void list_paint(Canvas& c, int64_t now) { draw_content(c, now, false); }
    Rect list_clip() const { return content_rect(); }
    PivotMotion& pivot_motion() { return motion_; }
    Rect pane_area() const { return content_rect(); }
    void open(int64_t now);
    void set_state(const UsbDacState& s, int64_t rise, int64_t now);
    bool set_rows(const std::vector<SRow>& rows, int64_t now);
    void to_host();
    Act event(const Event& e, int64_t now);
    void render(Canvas& c, int64_t now, bool bare, bool hide_focus);
    Rect update(Canvas& c, int64_t now);
    bool step(int64_t now);
    bool animating(int64_t now) const;
    bool stale(int64_t now) const { return animating(now) || animating(drawn_at_); }
    bool rest_busy(int64_t now) const;
    bool press_stale(int64_t now) const
    {
        return press_dirty_ || glow_.moving(now) || back_glow_.moving(now) || lit_.on(lit_.row, now) != lit_drawn_;
    }
    bool focus_moving(int64_t now) const { return focus_fading(now); }
    int focus_col() const { return 0; }
    int prev_row() const { return prev_focus_; }
    int rest_row() const { return rest_row_; }
    void set_rest_row(int row) { rest_row_ = row; }
    PressGlow& glow_at(int k) { return k ? back_glow_ : glow_; }
    bool lit_on(int row, int64_t now) const { return lit_.on(row, now); }
    int lit_row(int64_t now) const { return lit_.on(lit_.row, now) ? lit_.row : -1; }
    fx row_alpha(int row, int64_t now, fx focused, fx other) const
    {
        return fx_lerp(other, focused, focus_mix(row, now));
    }
    Rect row_rect(int i, int pad) const;
    int row_px(int i) const;
    int row_count() const { return (int)rows_.size(); }
    uint32_t gen() const { return rev_; }
    Rect body() const { return content_rect(); }
    uint64_t row_stamp(int i) const;
    void row_parts(int i, int top, SettingsParts& p, const LineBox& box = {}) const;
    void rows_rest(int64_t now);
    void press_rows(int64_t now, HeldRows& out) const;
    void timed_rows(HeldRows& out, int64_t now) const;
    void mark(int64_t now);
    void set_rest_step(int row, bool up, bool lit, int hide)
    {
        step_row_ = row;
        step_up_ = up;
        step_lit_ = lit;
        hide_whole_ = hide;
    }
    bool content_due(int64_t now) const
    {
        return dirty_ || retry_ || unavailable(now) != shown_unavailable_ || (pivot_ == Eq && eq_.content_dirty());
    }
    Thumb rest_thumb(int64_t now) { return thumb(now); }
    bool idle(int64_t now) const;
    bool in_motion(int64_t now) const;
    bool still(int64_t now) const;
    bool held(int64_t now, HeldRows* out) const;
    int64_t wake_at(int64_t now) const;
    bool pressed_item() const { return pivot_ == Eq && eq_.pressed_item(); }
    bool header_hit(fx x, fx y) const { return chrome_.header_hit(x, y); }
    const Chrome& chrome() const { return chrome_; }
    bool header_pressed() const;
    void cancel_touch();
    void key_down(int64_t now);
    void key_up();
    int64_t press_due(int64_t now) const
    {
        int64_t a = glow_.due(now), b = eq_.press_due(now);
        return a < 0 ? b : b < 0 || a < b ? a : b;
    }
    void land(bool kept = false);
    void invalidate() { dirty_ = true; }
    int pivot() const { return pivot_; }
    int pivots() const { return chrome_.pivots(); }
    void switch_pivot(int p, int64_t now, int dir = 0);
    bool focus_on(Act a);
    Act focus_act() const;
    int focus_row() const { return focus_; }
    bool focus_fading(int64_t now) const { return !mix_.done(now); }
    const std::vector<SRow>& rows() const { return rows_; }
    const std::string& name() const { return name_; }
    const std::string& state() const { return state_; }
    EqPane& eq_pane() { return eq_; }
    const EqPane& eq_pane() const { return eq_; }
    bool row_box(int i, fx& x1, fx& y0, fx& y1) const;
    int row_hit(fx x, fx y) const;
#if FD_DEVCTL
    int row_pressed() const { return touch_down_ && pivot_ == Settings ? row_hit(touch_x_, touch_y_) : -1; }
#endif
    ThumbFade& thumb_fade() { return fade_; }
    const ThumbFade& thumb_fade() const { return fade_; }
    DrawMark draw_mark() const
    {
        bool dirty = dirty_ || (pivot_ == Eq && eq_.content_dirty());
        return {thumb_, fade_, drawn_at_, 0, drawn_off_, -1, dirty, retry_};
    }
    void set_draw_mark(const DrawMark& m)
    {
        thumb_ = m.thumb;
        fade_ = m.fade;
        drawn_at_ = m.at;
        drawn_off_ = m.off;
        dirty_ = m.dirty;
        retry_ = m.retry;
    }

private:
    void measure();
    void build(int64_t now);
    bool unavailable(int64_t now) const;
    bool shell_busy(int64_t now) const;
    bool shell_moving(int64_t now) const;
    bool press_busy(int64_t now) const;
    fx focus_mix(int row, int64_t now) const;
    void touch_rows(HeldRows& out, int64_t now) const;
    Act eq_event(const Event& e, int64_t now);
    void move_row(int to, int64_t now);
    void lay() const;
    void draw_content(Canvas& c, int64_t now, bool hide_focus);
    void draw_host(Canvas& c, int64_t now);
    void draw_settings(Canvas& c, int64_t now);
    void draw_motion(Canvas& c, int64_t now);
    void pivot_band(int64_t now);
    void leave(int64_t now);
    Thumb thumb(int64_t now);
    pos64 list_offset() const { return pivot_ == Eq ? eq_.list().offset() : 0; }
    Rect content_rect() const;

    Fonts& fonts_;
    Chrome chrome_;
    PivotMotion motion_;
    Surface scratch_;
    int pivot_ = Host;
    uint32_t rev_ = 0;
    UsbDacState s_;
    int64_t rise_ = -1;
    bool shown_unavailable_ = false;
    std::string name_, state_;
    std::vector<SRow> rows_;
    mutable std::vector<fx> tops_ = {0};
    mutable std::vector<int> heights_;
    mutable std::vector<SettingsLines> row_lines_;
    mutable uint64_t laid_key_ = 0;
    mutable bool laid_ = false;
    int focus_ = 0, prev_focus_ = -1;
    int was_focus_ = -1, was_prev_ = -1;
    Tween mix_;
    EqPane eq_;
    EqStore* eqs_ = nullptr;
    int eq_out_ = 0;
    bool dirty_ = true, retry_ = false, twin_ = false, rest_ = false, press_dirty_ = false;
    bool step_up_ = false, step_lit_ = false, lit_drawn_ = false;
    int rest_row_ = -1, step_row_ = -1, hide_whole_ = -1;
    HeldRows rows_drawn_;
    int64_t drawn_at_ = -1;
    pos64 drawn_off_ = 0;
    Thumb thumb_, from_thumb_;
    ThumbFade fade_;
    bool touch_down_ = false;
    fx touch_x_ = 0, touch_y_ = 0;
    LitRow lit_;
    PressGlow glow_, back_glow_;
    bool key_glow_ = false;
};

}
