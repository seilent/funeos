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
#include "steps.h"

namespace fd {

inline constexpr const char* kHybridTitle = "mix phone audio";

class BtPage {
public:
    enum class Act {
        None, Back, NowPlaying, Played, Radio, EqChanged, EqDelete, EqRename, Codec, Bluetooth, Hybrid, EqBand,
        EqBandAdded, EqImport, EqPick, EqExport, EqUpdate, EqReset
    };
    enum Pivot { Devices, Eq, Settings, Search };
    static constexpr bool kRestFrame = true;
    struct HRow {
        enum Kind { Device, Choice, Song, Add, Find, Wait, Radio };
        Kind kind = Device;
        std::string path, name, state;
        bool connected = false, found = false, audio = false, connecting = false, playing = false, out = false,
             both = false, ask = false, idle = false, source = false, sink = false;
        int rank = -1;
        bool operator==(const HRow& o) const
        {
            return kind == o.kind && path == o.path && name == o.name && state == o.state && connected == o.connected &&
                   found == o.found && audio == o.audio && connecting == o.connecting && playing == o.playing &&
                   out == o.out && both == o.both && ask == o.ask && idle == o.idle && source == o.source &&
                   sink == o.sink;
        }
        bool operator!=(const HRow& o) const { return !(*this == o); }
    };

    BtPage(Fonts& f, GlyphCache& g) : fonts_(f), glyphs_(g), eq_(f) {}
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
        list_.drop_unpress();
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
        eq_.set_rest(on);
    }
    void set_lift(bool on) { eq_.set_lift(on); }
    ListView* rest_list()
    {
        return pivot_ == Settings ? nullptr : pivot_ == Eq ? &eq_.list() : &list_;
    }
    void list_paint(Canvas& c, int64_t now) { draw_content(c, now, false); }
    Rect list_clip() const
    {
        Rect r = content_rect();
        if (pivot_ == Search)
            r.y0 = px(list_.top());
        return r;
    }
    PivotMotion& pivot_motion() { return motion_; }
    Rect pane_area() const { return content_rect(); }
    void set_visible(bool v) { visible_ = v; }
    void tick(int64_t now);
    void set_jack_first(bool on, bool usb, int64_t now);
    void set_no_output(bool on, int64_t now);
    Act event(const Event& e, int64_t now);
    bool play_key();
    Act back_key(int64_t now) { return header_action(now); }
    void render(Canvas& c, int64_t now, bool bare, bool hide_focus);
    Rect update(Canvas& c, int64_t now);
    bool step(int64_t now);
    bool animating(int64_t now) const;
    bool stale(int64_t now) const { return animating(now) || animating(drawn_at_); }
    bool rest_busy(int64_t now);
    ListView* press_list() { return pivot_ == Devices || pivot_ == Search ? &list_ : nullptr; }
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
        return dirty_ || retry_ || rides(now) || (pivot_ == Eq && eq_.content_dirty());
    }
    Thumb rest_thumb(int64_t now) { return thumb(now); }
    bool idle(int64_t now) const;
    bool in_motion(int64_t now) const;
    bool still(int64_t now) const;
    bool held(int64_t now, HeldRows* out) const;
    int64_t wake_at() const;
    const std::string& waits() const;
    void set_wait(int s, int64_t now);
    bool pressed_item() const;
    bool header_hit(fx x, fx y) const { return chrome_.header_hit(x, y); }
    const Chrome& chrome() const { return chrome_; }
    bool device_ways(const std::string& path, bool& both, bool& out) const;
    bool device_target(std::string& path, std::string& name, bool& both, bool& out) const;
    void cancel_touch();
    void hold_presses(int64_t now)
    {
        list_.hold_presses(now);
    }
    bool presses_rest(int64_t now) const { return list_.presses().rest(now); }
    int64_t press_due(int64_t now) const;
    ListView& list() { return list_; }
    ThumbFade& thumb_fade() { return fade_; }
    const ThumbFade& thumb_fade() const { return fade_; }
    void key_down(int64_t now);
    void key_up(int64_t now)
    {
        list_.key_up(now);
        eq_.key_up();
        key_glow_ = false;
        dirty_ = glow_.off() || dirty_;
    }
    void reset_presses()
    {
        list_.reset_presses();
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
    void set_audio(bool on, int64_t now);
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
    static constexpr int pivots() { return board::kHosted ? Devices + 1 : Settings + 1; }
    int tab_of(int label) const { return label == chrome_.pivots() - 1 ? (int)Search : label; }
    bool header_closes() const { return pivot_ == Search || !choice_.empty(); }
    bool searching() const { return pivot_ == Search; }
    bool phone_up() const { return phone_.active; }
    bool switching() const { return m_.switching; }
    BtWindow window() const { return m_.window; }
    bool starting() const { return !m_.up && !m_.switching && !down_ && m_.radio; }
    bool off() const { return board::kHosted && !down_ && m_.up && !m_.adapter.empty() && !m_.powered; }
    void switch_pivot(int p, int64_t now, int dir = 0);
    void land_pivot(int p, int64_t now);
    void focus_device(const std::string& path, int64_t now);
    void leave_search(const std::string& path, int64_t now);
    void refused(int64_t now);
    void ask_gone(const std::string& path, int64_t now);
    bool question(const BtEvent& e, const std::string& name, int64_t now);
    void answer(bool yes, int64_t now);
    bool asks() const { return ask_.token != 0; }
    void turn(const std::string& path, bool out, int64_t now);
    void choose(const std::string& path, bool out, int64_t now);
    void open_choice(const std::string& path, int64_t now);
    const std::string& choice() const { return choice_; }
    int opens_at(fx x, fx y);
    void to_top(int64_t now);
    const std::vector<HRow>& home() const { return home_; }
    HRow::Kind kind(int row) const { return rows_.v[(size_t)row].kind; }
    std::vector<HRow> known() const;
    std::string headset_codec(const std::string& path) const { return codec_of(path, "A2DP-source"); }
    Act known_act(const std::string& path);
    enum class RailKey { Device = 1, Find, Wait, Codec, Audio, Hybrid, To, From, Answer, Ask };
    struct RailRow {
        std::string title, value, path;
        int key = 0;
        bool acts = false, named = false, line = false;
        std::string pair;
    };
    std::vector<RailRow> rail_rows(int pivot) const;
    bool named() const { return named_; }
    bool visible() const { return m_.window == BtWindow::Both; }
    std::string own_name() const { return bt_own_name(m_); }
    void show_pivot(int p, int64_t now);
    bool aim(const std::string& path, int64_t now);
    Act pick(int key, const std::string& path, bool second, int64_t now);
    Act tile_act(const std::string& path, int64_t now);
    Act song_act(bool ring);
    void open_search(int64_t now, bool moves = true);
    bool bond_pending() const;
    int focus_row() const { return pivot_ == Settings ? settings_focus() : list_.focus_row(); }
    int focus_part() const;
    Rect focus_part_rect(int part, int pad) const;
    EqPane& eq_pane() { return eq_; }
    const EqPane& eq_pane() const { return eq_; }
    bool settings_box(int i, fx& x1, fx& y0, fx& y1) const;
    int settings_hit(fx x, fx y) const;
#if FD_DEVCTL
    int settings_count() const { return settings_rows(); }
    std::string settings_name(int i) const { return settings_title(i); }
    int settings_pressed() const { return touch_down_ && pivot_ == Settings ? settings_hit(touch_x_, touch_y_) : -1; }
#endif
    DrawMark draw_mark() const
    {
        bool dirty = dirty_ || (pivot_ == Eq && eq_.content_dirty());
        return {thumb_, fade_, drawn_at_, 0, drawn_off_, 0, dirty, retry_};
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
    struct Rows : ListModel {
        std::vector<HRow> v;
        int count() const override { return (int)v.size(); }
        void fill(int row, Row& out) const override;
        uint64_t key(int row, int) const override;
        bool find(uint64_t key, int& row, int& col) const override;
    };

    static bool newer(const HRow& a, const HRow& b)
    {
        return a.connected != b.connected ? a.connected : (unsigned)a.rank < (unsigned)b.rank;
    }
    void build(int64_t now);
    void put(std::vector<HRow> v, int64_t now);
    std::vector<HRow> device_rows() const;
    std::vector<HRow> home_rows();
    std::vector<HRow> search_rows() const;
    const char* radio_word(bool none) const;
    const char* held_word() const;
    std::string next_ask(const std::string& but) const;
    std::string link_state(const BtDevice& d, bool playing, const char* codec) const;
    void add_choice(std::vector<HRow>& v) const;
    bool turning(const BtDevice& d) const;
    void ride_start(int64_t now);
    int ride_px(int64_t now) const;
    bool ride_band(int64_t now) const;
    bool press_list_rest(int64_t now) const;
    bool rides(int64_t now) const { return now - ride_at_ < (tok::motion_pivotRows >> kFxBits) && ride_at_ >= 0; }
    const std::string& main_phone() const { return phone_.connected ? phone_.path : m_.last_phone; }
    int label_of(int p) const { return p == Search ? chrome_.pivots() - 1 : p; }
    void enter(int was, int64_t now);
    void ring_spot();
    std::string source_state(const BtDevice& d) const;
    std::string sink_state(const BtDevice& d, bool audio) const;
    std::string wait_word_ = wait_word(0);
    void post(BtCommand::Type t, const std::string& path = "", const std::string& value = "", int n = 0);
    Act row_action(const HRow& h, bool ring, int64_t now);
    Act row_action(int row, bool ring, int64_t now);
    void device_action(const HRow& h, int64_t now);
    void link(const std::string& path, bool out);
    void find_action(const HRow& h, int64_t now);
    void ask_search(bool again, int64_t now);
    void close_search(int64_t now);
    bool search_up() const { return m_.window == BtWindow::Both || m_.pending == BtWindow::Both; }
    std::string codec_of(const std::string& path, const char* transport) const;
    Act header_action(int64_t now);
    Act eq_event(const Event& e, int64_t now);
    int eq_output() const { return m_.role == BtRole::Receiver ? 0 : 1; }
    pos64 list_offset() const
    {
        return pivot_ == Eq ? eq_.list().offset() : list_.offset();
    }
    bool retry();
    void apply_focus(int64_t now);
    void move_setting(int to, int64_t now);
    void draw_content(Canvas& c, int64_t now, bool hide_focus);
    bool draw_name(Canvas& c);
    void draw_list(Canvas& c, int64_t now, bool hide_focus);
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
    fx settings_mix(int row, int64_t now) const;
    void settings_touch(HeldRows& out, int64_t now) const;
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
    int pivot_ = Devices, from_pivot_ = Devices;
    uint32_t rev_ = 0;
    std::string codec_, focus_path_, tap_, aim_;
    struct Question {
        uint32_t token = 0;
        bool again = false;
        std::string path, name;
        int64_t end = -1;
    } ask_;
    std::string choice_, turn_;
    bool turn_out_ = false, ask_due_ = false;
    int64_t turn_end_ = -1;
    std::vector<std::pair<uint64_t, pos64>> places_;
    int ride_from_ = 0, ride_row_ = 0, ride_dy_ = 0;
    int64_t ride_at_ = -1;
    std::vector<std::string> order_, found_order_;
    std::vector<HRow> home_;
    BtPhone phone_;
    bool named_ = false, fresh_ = false, held_rows_ = false;
    int64_t fresh_end_ = -1, tap_end_ = -1;
    int settings_focus_ = 0, settings_prev_ = -1;
    bool audio_ = true, hybrid_ = false;
    mutable std::vector<fx> tops_ = {0};
    mutable std::vector<int> heights_, pads_, bands_, sub_ys_;
    mutable std::vector<SettingsLines> row_lines_;
    mutable std::vector<std::vector<std::string>> sub_lines_;
    mutable uint64_t laid_key_ = 0;
    mutable bool laid_ = false;
    Tween settings_mix_;
    Rows rows_;
    ListView list_;
    PressGlow glow_, back_glow_;
    bool key_glow_ = false;
    EqPane eq_;
    EqStore* eqs_ = nullptr;
    bool shown_visible_ = false, visible_ = false;
    std::string shown_alias_;
    bool dirty_ = true, retry_ = false, jack_first_ = false, usb_first_ = false, no_output_ = false, twin_ = false,
         quiet_ = false, rest_ = false;
    int64_t drawn_at_ = -1;
    pos64 drawn_off_ = 0;
    HeldRows rows_drawn_;
    int rest_row_ = -1, step_row_ = -1, hide_whole_ = -1;
    bool step_up_ = false, press_dirty_ = false;
    Thumb thumb_, from_thumb_;
    ThumbFade fade_;
    bool touch_down_ = false, touch_list_ = false;
    fx touch_x_ = 0, touch_y_ = 0;
};

}
