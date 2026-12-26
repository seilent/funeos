#pragma once
#include <map>
#include <string>
#include <vector>

#include "../board/board.h"
#include "../bt/bt.h"
#include "../core/input.h"
#include "../core/press.h"
#include "../core/tween.h"
#include "../gfx/canvas.h"
#include "../gfx/font.h"
#include "../gfx/glyph.h"
#include "btstate.h"
#include "eqpane.h"
#include "list.h"
#include "pairpage.h"
#include "rows.h"

namespace fd {

inline constexpr const char* kHybridTitle = "mix phone audio";

class BtPage {
public:
    enum class Act {
        None, Back, NowPlaying, NoPhone, Played, EqChanged, EqDelete, EqRename, Codec, Bluetooth, Hybrid, EqBand,
        EqBandAdded, EqImport, EqPick, EqExport, EqUpdate, EqReset
    };
    enum Pivot { Phone, Pairing, Headphones, Eq, Settings };
    static constexpr bool kRestFrame = true;
    fx phones_top() const;
    struct HRow {
        std::string path, name, state;
        bool connected = false, search = false, found = false, audio = false, connecting = false;
        bool operator==(const HRow& o) const
        {
            return path == o.path && name == o.name && state == o.state && connected == o.connected && search == o.search &&
                   found == o.found && audio == o.audio && connecting == o.connecting;
        }
        bool operator!=(const HRow& o) const { return !(*this == o); }
    };

    BtPage(Fonts& f, GlyphCache& g) : fonts_(f), glyphs_(g), eq_(f) { glow_text_room(phone_text_, 1); }
    void start();
    void set_send(BtSend* s) { send_ = s; }
    void set_eq(EqStore* s) { eqs_ = s; }
    void set_model(const BtModel& m, bool present, bool lost, int64_t now);
    void set_quiet(bool on) { quiet_ = on; }
    static void warm_phone(const BtPhone& p, std::vector<WarmText>& out);
    void open(int pivot, int64_t now);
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
        was_phone_ = -1;
        list_.drop_unpress();
        phones_list_.drop_unpress();
        eq_.list().drop_unpress();
    }
    uint64_t pane_stamp() const;
    uint64_t pane_version() const;
    bool pane_live(int64_t now) const;
    int pivot_rows(int64_t now, Rect* out, int cap) const;
    Thumb pivot_tick(int64_t now);
    PaneGround pivot_ground() const { return PaneGround::page(ui_scheme()); }
    void set_twin(bool on) { twin_ = on; }
    void set_rest(bool on)
    {
        rest_ = on;
        list_.set_rest(on);
        phones_list_.set_rest(on);
        eq_.set_rest(on);
    }
    void set_lift(bool on) { eq_.set_lift(on); }
    ListView* rest_list()
    {
        return pivot_ == Phone ? &phones_list_ : pivot_ == Headphones ? &list_ : pivot_ == Eq ? &eq_.list() : nullptr;
    }
    void list_paint(Canvas& c, int64_t now) { draw_content(c, now, false); }
    Rect list_clip() const
    {
        Rect r = content_rect();
        if (pivot_ == Phone)
            r.y0 = px(phones_top());
        return r;
    }
    PivotMotion& pivot_motion() { return motion_; }
    Rect pane_area() const { return content_rect(); }
    void set_visible(bool v) { visible_ = v; }
    void set_jack_first(bool on, bool usb, int64_t now);
    void set_no_output(bool on, int64_t now);
    Act event(const Event& e, int64_t now);
    bool play_key();
    Act back_key() { return header_action(); }
    void render(Canvas& c, int64_t now, bool bare, bool hide_focus);
    Rect update(Canvas& c, int64_t now);
    bool step(int64_t now);
    bool animating(int64_t now) const;
    bool stale(int64_t now) const { return animating(now) || animating(drawn_at_); }
    bool rest_busy(int64_t now);
    int press_ring(int64_t now, RingAt& at, fx& lit) const;
    fx ring_scale(int64_t now) const { return pulse_scale(ring_pulse_, now); }
    bool ring_pulses(int64_t now) const;
    int ring_sweep(int64_t now) const { return pairing_sweep(now); }
    PairingDraw& pairing_draw() { return pairing_; }
    void hide_ring(bool on) { ring_hidden_ = on; }
    bool ring_hidden() const { return ring_hidden_; }
    void ring_shown(int64_t now)
    {
        if (pivot_ == Pairing)
            press_.look(now);
    }
    bool ring_stale(int64_t now) const { return pivot_ == Pairing && press_.stale(now); }
    bool phone_stale(int64_t now) const { return pivot_ == Phone && phone_.active && phone_press_.stale(now); }
    bool phone_lit(int64_t now) const { return pivot_ == Phone && (!phone_press_.rest(now) || phone_glow_.live(now)); }
    PressGlow* phone_glow(int64_t now, size_t& n, Rect& clip, int& a);
    const std::vector<GlowText>& phone_text() const { return phone_text_; }
    PressGlow& phone_glow_at() { return phone_glow_; }
    void phone_shown(int64_t now)
    {
        if (pivot_ == Phone && phone_.active)
            phone_press_.look(now);
    }
    ListView* press_list() { return pivot_ == Phone ? &phones_list_ : pivot_ == Headphones ? &list_ : nullptr; }
    Rect body() const { return content_rect(); }
    void rows_rest(int64_t now);
    void press_rows(int64_t now, HeldRows& out);
    void timed_rows(HeldRows& out, int64_t now) const;
    bool press_stale(int64_t now) const { return press_dirty_ || glow_.moving(now) || back_glow_.moving(now); }
    bool focus_moving(int64_t now) const { return !settings_mix_.done(now); }
    int focus_col() const { return 0; }
    int prev_row() const { return settings_prev_; }
    int rest_row() const { return rest_row_; }
    void set_rest_row(int row) { rest_row_ = row; }
    PressGlow& glow_at(int k) { return k ? back_glow_ : glow_; }
    bool lit_on(int row, int64_t now) const
    {
        (void)row;
        (void)now;
        return false;
    }
    fx row_alpha(int row, int64_t now, fx focused, fx other) const
    {
        return fx_lerp(other, focused, settings_mix(row, now));
    }
    Rect row_rect(int i, int pad) const;
    int row_px(int i) const;
    int lit_row(int64_t) const { return -1; }
    int row_count() const { return settings_rows(); }
    uint32_t gen() const { return 0; }
    uint64_t row_stamp(int i) const;
    void row_parts(int i, int top, SettingsParts& p, const LineBox& box = {}) const;
    void set_rest_step(int row, bool up, bool lit, int hide)
    {
        (void)lit;
        step_row_ = row;
        step_up_ = up;
        hide_whole_ = hide;
    }
    bool content_due(int64_t now) const
    {
        return dirty_ || retry_ || (pivot_ == Eq && eq_.content_dirty()) ||
               (pivot_ != Eq && m_.window != BtWindow::None && bt_seconds(m_, now) != drawn_secs_);
    }
    Thumb rest_thumb(int64_t now) { return thumb(now); }
    bool idle(int64_t now) const;
    bool in_motion(int64_t now) const;
    bool still(int64_t now) const;
    bool held(int64_t now, HeldRows* out) const;
    int64_t wake_at(int64_t now) const;
    bool pressed_item() const;
    bool header_hit(fx x, fx y) const { return chrome_.header_hit(x, y); }
    const Chrome& chrome() const { return chrome_; }
    bool headset_target(std::string& path, std::string& name) const;
    bool phone_target(std::string& path, std::string& name) const;
    void cancel_touch();
    void hold_presses(int64_t now)
    {
        press_.hold(now);
        phone_press_.hold(now);
        list_.hold_presses(now);
        phones_list_.hold_presses(now);
    }
    bool presses_rest(int64_t now) const
    {
        return press_.rest(now) && phone_press_.rest(now) && list_.presses().rest(now) &&
               phones_list_.presses().rest(now);
    }
    int64_t press_due(int64_t now) const;
    const Press& press() const { return press_; }
    const Press& phone_press() const { return phone_press_; }
    Rect phone_rect() const;
    ListView& list() { return list_; }
    const PairingDraw& pairing() const { return pairing_; }
    ThumbFade& thumb_fade() { return fade_; }
    const ThumbFade& thumb_fade() const { return fade_; }
    void key_down(int64_t now);
    void key_up(int64_t now)
    {
        press_.key_up(now);
        phone_press_.key_up(now);
        list_.key_up(now);
        phones_list_.key_up(now);
        eq_.key_up();
        key_glow_ = false;
        dirty_ = glow_.off() || dirty_;
    }
    void reset_presses()
    {
        press_.reset();
        phone_press_.reset();
        list_.reset_presses();
        phones_list_.reset_presses();
    }
    void invalidate() { dirty_ = true; }
    void set_codec(const std::string& v)
    {
        if (v != codec_) {
            codec_ = v;
            rev_++;
            dirty_ = true;
        }
    }
    const std::string& codec() const { return codec_; }
    void set_audio(bool on)
    {
        if (on != audio_) {
            audio_ = on;
            rev_++;
            dirty_ = true;
        }
    }
    void set_hybrid(bool on)
    {
        if (on != hybrid_) {
            hybrid_ = on;
            rev_++;
            dirty_ = true;
        }
    }
    int settings_focus() const { return std::min(settings_focus_, settings_rows() - 1); }
    void land(bool kept = false);
    int pivot() const { return pivot_; }
    int pivots() const { return chrome_.pivots(); }
    bool header_closes() const;
    bool switching() const { return m_.switching; }
    BtWindow window() const { return m_.window; }
    bool phone_up() const { return phone_.active; }
    bool starting() const { return !m_.up && !m_.switching && !down_; }
    bool off() const { return board::kHosted && !down_ && m_.up && !m_.adapter.empty() && !m_.powered; }
    void switch_pivot(int p, int64_t now, int dir = 0);
    void land_pivot(int p, int64_t now);
    void focus_device(const std::string& path, int64_t now);
    void to_top(int64_t now);
    const std::vector<HRow>& headsets() const { return rows_.v; }
    const std::vector<HRow>& phones() const { return phones_.v; }
    std::vector<HRow> known() const;
    std::string headset_codec(const std::string& path) const { return codec_of(path, "A2DP-source"); }
    Act known_act(const std::string& path);
    Act tile_act(const std::string& path);
    ListView& phones_list() { return phones_list_; }
    int phone_focus() const { return phone_focus_; }
    bool block_focusable() const { return !name_.empty(); }
    const std::string& phone_name() const { return name_; }
    const std::string& phone_state() const { return state_; }
    enum class RailKey { Block = 1, Known, Track, Search, Device, OwnName, Codec, Audio, Hybrid, Hint };
    struct RailRow {
        std::string title, value, path;
        int key = 0;
        bool acts = false, named = false, line = false;
    };
    std::vector<RailRow> rail_rows(int pivot, bool track) const;
    std::string rail_name() const { return name_.empty() ? empty_words() : name_; }
    std::string rail_count(int64_t now) const;
    void show_pivot(int p, int64_t now);
    bool aim(int key, const std::string& path, int64_t now);
    Act pick(int key, const std::string& path, int64_t now);
    std::string hint() const;
    std::string pairing_state(int64_t now) const;
    bool bond_pending() const;
    int focus_row() const { return pivot_ == Settings ? settings_focus() : list_.focus_row(); }
    int focus_part() const;
    Rect focus_part_rect(int part, int pad) const;
    int seconds_left(int64_t now) const
    {
        return pivot_ != Eq && m_.window != BtWindow::None ? bt_seconds(m_, now) : -1;
    }
    Rect seconds_rect() const;
    EqPane& eq_pane() { return eq_; }
    const EqPane& eq_pane() const { return eq_; }
    bool settings_box(int i, fx& x1, fx& y0, fx& y1) const;
    int settings_hit(fx x, fx y) const;
    bool phone_box(fx& y0, fx& y1) const;
    bool phone_hit(fx y) const;
    void block_box(fx& x1, fx& y0, fx& y1) const;
    bool block_hit(fx x, fx y) const;
#if FD_DEVCTL
    int settings_count() const { return settings_rows(); }
    std::string settings_name(int i) const { return settings_title(i); }
    int settings_pressed() const { return touch_down_ && pivot_ == Settings ? settings_hit(touch_x_, touch_y_) : -1; }
    bool phone_pressed() const { return touch_down_ && pivot_ == Phone && !touch_phones_ && phone_hit(touch_y_); }
    bool block_pressed() const { return touch_down_ && touch_block_; }
#endif
    DrawMark draw_mark() const
    {
        bool dirty = dirty_ || (pivot_ == Eq && eq_.content_dirty());
        return {thumb_, fade_, drawn_at_, 0, drawn_off_, drawn_secs_, dirty, retry_};
    }
    void set_draw_mark(const DrawMark& m)
    {
        thumb_ = m.thumb;
        fade_ = m.fade;
        drawn_at_ = m.at;
        drawn_off_ = m.off;
        drawn_secs_ = m.found;
        dirty_ = m.dirty;
        retry_ = m.retry;
    }

private:
    struct Rows : ListModel {
        std::vector<HRow> v;
        int count() const override { return (int)v.size(); }
        void fill(int row, Row& out) const override;
        uint64_t key(int row, int) const override;
        bool find(uint64_t key, int& row, int& col) const override;
    };

    void build(int64_t now);
    void post(BtCommand::Type t, const std::string& path = "", const std::string& value = "");
    std::string empty_words() const { return down_ ? "bluetooth unavailable" : "no devices"; }
    const char* app_words() const
    {
        return m_.companion ? "pair the phone app in settings > system"
                            : "for the phone app, turn on settings > system > phone app";
    }
    Act block_action();
    void ring_action();
    void headset_action(int row);
    void phone_action(int row);
    std::string codec_of(const std::string& path, const char* transport) const;
    Act header_action();
    Act eq_event(const Event& e, int64_t now);
    int eq_output() const { return m_.role == BtRole::Receiver ? 0 : 1; }
    pos64 list_offset() const
    {
        return pivot_ == Eq ? eq_.list().offset() : pivot_ == Phone ? phones_list_.offset() : list_.offset();
    }
    bool retry();
    void move_phone(int to, int64_t now);
    void apply_focus(int64_t now);
    void move_setting(int to, int64_t now);
    void draw_content(Canvas& c, int64_t now, bool hide_focus);
    void draw_phone(Canvas& c, int64_t now, bool hide_focus);
    void draw_pairing(Canvas& c, int64_t now);
    int pairing_sweep(int64_t now) const;
    void draw_headphones(Canvas& c, int64_t now, bool hide_focus);
    void draw_settings(Canvas& c, int64_t now);
    bool hybrid_row() const { return board::kHybrid && m_.role == BtRole::Receiver; }
    int settings_rows() const { return m_.role == BtRole::Headphones || hybrid_row() ? 2 : 1; }
    std::string settings_title(int i) const
    {
        return i == settings_rows() - 1 ? "codec" : hybrid_row() ? kHybridTitle : "bluetooth";
    }
    std::string settings_value(int i) const
    {
        return i == settings_rows() - 1 ? codec_ : (hybrid_row() ? hybrid_ : audio_) ? "on" : "off";
    }
    const char* row_sub(int i) const;
    void lay() const;
    const Row& phone_laid() const;
    fx settings_mix(int row, int64_t now) const;
    void settings_touch(HeldRows& out, int64_t now) const;
    void phone_touch(HeldRows& out, int64_t now) const;
    void mark(int64_t now);
    Act settings_act(int row) const;
    void draw_motion(Canvas& c, int64_t now);
    void pivot_band(int64_t now);
    void leave(int64_t now);
    Thumb thumb(int64_t now);
    bool text(Canvas& c, const TextStyle& st, const std::string& s, int x64, int base, int a, Rect clip);
    Rect content_rect() const;

    Fonts& fonts_;
    GlyphCache& glyphs_;
    BtSend* send_ = nullptr;
    BtModel m_;
    bool present_ = false, down_ = false;
    Chrome chrome_;
    PivotMotion motion_;
    Surface scratch_;
    int pivot_ = Phone, from_pivot_ = Phone;
    uint32_t rev_ = 0;
    std::string name_, state_, path_, codec_, focus_path_;
    BtPhone phone_;
    int64_t ring_pulse_ = -1000000;
    bool ring_hidden_ = false;
    int phone_focus_ = 0, settings_focus_ = 0, settings_prev_ = -1;
    int was_phone_ = -1;
    bool audio_ = true, hybrid_ = false;
    mutable std::vector<fx> tops_ = {0};
    mutable std::vector<int> heights_, pads_, bands_, sub_ys_;
    mutable std::vector<SettingsLines> row_lines_;
    mutable std::vector<std::vector<std::string>> sub_lines_;
    mutable uint64_t laid_key_ = 0, phone_key_ = 0;
    mutable bool laid_ = false;
    mutable Row phone_row_;
    Tween settings_mix_;
    Rows rows_, phones_;
    ListView list_, phones_list_;
    PairingDraw pairing_;
    Press press_, phone_press_;
    PressGlow glow_, back_glow_, phone_glow_;
    std::vector<GlowText> phone_text_;
    bool key_glow_ = false;
    EqPane eq_;
    EqStore* eqs_ = nullptr;
    int drawn_secs_ = -1;
    BtWindow shown_window_ = BtWindow::None;
    bool shown_switching_ = false, shown_down_ = false, rows_changed_ = true, visible_ = false;
    std::string shown_name_, shown_alias_;
    bool dirty_ = true, retry_ = false, jack_first_ = false, usb_first_ = false, no_output_ = false, twin_ = false,
         quiet_ = false, rest_ = false;
    int64_t drawn_at_ = -1;
    pos64 drawn_off_ = 0;
    HeldRows rows_drawn_;
    int rest_row_ = -1, step_row_ = -1, hide_whole_ = -1;
    bool step_up_ = false, press_dirty_ = false;
    Thumb thumb_, from_thumb_;
    ThumbFade fade_;
    bool touch_down_ = false, touch_list_ = false, touch_phones_ = false, touch_block_ = false;
    fx touch_x_ = 0, touch_y_ = 0;
};

}
