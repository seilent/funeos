#pragma once
#include <map>
#include <string>
#include <vector>

#include "../bt/bt.h"
#include "../core/input.h"
#include "../core/tween.h"
#include "../gfx/canvas.h"
#include "../gfx/font.h"
#include "../gfx/glyph.h"
#include "btstate.h"
#include "list.h"
#include "rows.h"

namespace fd {

class BtPage {
public:
    enum class Act { None, Back, NowPlaying, NoPhone };
    enum Pivot { Phone, Pairing, Headphones };
    struct HRow {
        std::string path, name, state;
        bool connected = false, search = false, found = false;
        bool operator==(const HRow& o) const
        {
            return path == o.path && name == o.name && state == o.state && connected == o.connected && search == o.search &&
                   found == o.found;
        }
        bool operator!=(const HRow& o) const { return !(*this == o); }
    };

    BtPage(Fonts& f, GlyphCache& g) : fonts_(f), glyphs_(g) {}
    void start();
    void set_send(BtSend* s) { send_ = s; }
    void set_model(const BtModel& m, bool present, bool lost, int64_t now);
    void open(int pivot, int64_t now);
    void set_scratch(Surface s) { scratch_ = s; }
    void set_visible(bool v) { visible_ = v; }
    Act event(const Event& e, int64_t now);
    bool play_key();
    bool prev_key();
    Act back_key() { return header_action(); }
    void render(Canvas& c, int64_t now, fx fly, bool hide_focus);
    Rect update(Canvas& c, int64_t now);
    bool step(int64_t now) { return list_.step(now); }
    bool animating(int64_t now) const;
    bool idle(int64_t now) const;
    int64_t wake_at(int64_t now) const;
    bool pressed_item() const { return touch_list_ && list_.pressed_row() > 0; }
    bool header_pressed() const { return touch_down_ && !touch_list_ && chrome_.header_hit(touch_x_, touch_y_); }
    bool headset_target(std::string& path, std::string& name) const;
    void cancel_touch();
    void invalidate() { dirty_ = true; }
    void land();
    int pivot() const { return pivot_; }
    bool switching() const { return m_.switching; }
    bool starting() const { return m_.role == BtRole::Receiver && !m_.up && !m_.switching && !down_; }
    void switch_pivot(int p, int64_t now);
    const std::vector<HRow>& headsets() const { return rows_.v; }
    int phone_focus() const { return phone_focus_; }
    bool block_focusable() const { return !name_.empty(); }
    const std::string& phone_name() const { return name_; }
    const std::string& phone_state() const { return state_; }
    std::string hint() const;
    int focus_row() const { return list_.focus_row(); }

private:
    struct Rows : ListModel {
        std::vector<HRow> v;
        int count() const override { return (int)v.size(); }
        void fill(int row, Row& out) const override;
        uint64_t key(int row, int) const override;
        bool find(uint64_t key, int& row, int& col) const override;
    };
    struct Swap {
        std::string shown, next;
        int64_t at = -1;
    };

    void build(int64_t now);
    void swap(Swap& s, const std::string& v, int64_t now);
    fx swap_alpha(const Swap& s, int64_t now) const;
    const std::string& swap_text(const Swap& s) const { return s.at >= 0 ? s.shown : s.next; }
    void settle_swaps(int64_t now);
    void post(BtCommand::Type t, const std::string& path = "", const std::string& value = "");
    Act block_action();
    void ring_action();
    void headset_action(int row);
    Act header_action();
    bool retry();
    void move_phone(int to, int64_t now);
    void bar_target(int64_t now, bool animate);
    void draw_content(Canvas& c, int64_t now, bool hide_focus);
    void draw_phone(Canvas& c, int64_t now, bool hide_focus);
    void draw_pairing(Canvas& c, int64_t now);
    void draw_headphones(Canvas& c, int64_t now, bool hide_focus);
    void draw_motion(Canvas& c, int64_t now);
    bool text(Canvas& c, const TextStyle& st, const std::string& s, int x64, int base, int a, Rect clip);
    Rect content_rect() const;
    fx pulse_of(int64_t at, int64_t now) const;

    Fonts& fonts_;
    GlyphCache& glyphs_;
    BtSend* send_ = nullptr;
    BtModel m_;
    bool present_ = false, down_ = false;
    Chrome chrome_;
    PivotMotion motion_;
    Surface scratch_;
    int pivot_ = Phone, from_pivot_ = Phone;
    std::string name_, state_, path_;
    BtPhone phone_;
    Swap state_swap_;
    std::map<std::string, Swap> head_swaps_;
    std::map<std::string, int64_t> head_pulse_;
    int64_t ring_pulse_ = -1000000;
    int phone_focus_ = 0;
    Tween bar_y_, bar_h_;
    Rows rows_;
    ListView list_;
    std::vector<std::string> hint_lines_;
    std::string hint_for_;
    int drawn_secs_ = -1;
    BtWindow shown_window_ = BtWindow::None;
    bool shown_switching_ = false, shown_down_ = false, rows_changed_ = true, visible_ = false;
    std::string shown_name_;
    Coverage arc_;
    int arc_sweep_ = -1;
    bool dirty_ = true, retry_ = false;
    int64_t drawn_at_ = -1;
    pos64 drawn_off_ = 0;
    bool touch_down_ = false, touch_list_ = false;
    fx touch_x_ = 0, touch_y_ = 0;
};

}
