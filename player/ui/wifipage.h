#pragma once
#include <string>
#include <vector>

#include "../core/input.h"
#include "../gfx/canvas.h"
#include "../gfx/font.h"
#include "../gfx/glyph.h"
#include "../net/wifi.h"
#include "keyboard.h"
#include "list.h"
#include "rows.h"
#include "steps.h"

namespace fd {

int wifi_level(int dbm);

class WifiPage {
public:
    enum class Act { None, Back, Keyboard, Security, Sheet };
    enum Pivot { Networks, Saved };
    static constexpr bool kRestFrame = true;
    struct WRow {
        std::string ssid, state;
        WifiSec sec = WifiSec::Open;
        int level = -1, saved = -1, freq = 0, dbm = 0;
        bool connected = false, scan = false, other = false;
        bool operator==(const WRow& o) const
        {
            return ssid == o.ssid && state == o.state && sec == o.sec && level == o.level && saved == o.saved &&
                   freq == o.freq && dbm == o.dbm && connected == o.connected && scan == o.scan && other == o.other;
        }
        bool operator!=(const WRow& o) const { return !(*this == o); }
    };

    WifiPage(Fonts& f, GlyphCache& g) : fonts_(f), glyphs_(g) {}
    void start();
    void set_send(WifiSend* s) { send_ = s; }
    void set_model(const WifiModel& m, int64_t now);
    const std::string& waits() const;
    void set_wait(int s, int64_t now);
    const WifiModel& model() const { return m_; }
    void open(int64_t now, bool ask = true);
    void scan();
    void set_scratch(Surface s, Surface leave = {})
    {
        scratch_ = s;
        motion_.set_panes(s, leave);
    }
    void pivot_prepare(int64_t now);
    void keep_leave(int64_t now);
    void pivot_drop() { land(); }
    void unpress_focus(int64_t now) { list_.unpress_focus(now); }
    void drop_unpress() { list_.drop_unpress(); }
    uint64_t pane_stamp() const;
    uint64_t pane_version() const;
    bool pane_live(int64_t now) const
    {
        (void)now;
        return scanning_;
    }
    int pivot_rows(int64_t now, Rect* out, int cap) const;
    Thumb pivot_tick(int64_t now);
    PaneGround pivot_ground() const { return PaneGround::page(ui_scheme()); }
    void set_twin(bool on) { twin_ = on; }
    void set_rest(bool on)
    {
        rest_ = on;
        list_.set_rest(on);
    }
    void list_paint(Canvas& c, int64_t now) { draw_content(c, now, false); }
    Rect list_clip() const { return content_rect(); }
    PivotMotion& pivot_motion() { return motion_; }
    Rect pane_area() const { return content_rect(); }
    Act event(const Event& e, int64_t now);
    Act back_key() { return Act::Back; }
    void render(Canvas& c, int64_t now, bool bare, bool hide_focus);
    Rect update(Canvas& c, int64_t now);
    bool step(int64_t now) { return list_.step(now); }
    bool animating(int64_t now) const;
    bool rest_busy(int64_t now)
    {
        return motion_.active(now) || list_.moving() || list_.offset() != drawn_off_;
    }
    Rect body() const { return content_rect(); }
    void rows_rest(int64_t now)
    {
        rows_drawn_.clear();
        list_.touch_rows(rows_drawn_, now);
    }
    void press_rows(int64_t now, HeldRows& out) const
    {
        HeldRows drawn = rows_drawn_;
        list_.owe_rows(drawn, content_rect(), out, now);
    }
    bool content_due(int64_t now) const
    {
        (void)now;
        return dirty_ || retry_;
    }
    Thumb rest_thumb(int64_t now) { return thumb(now); }
    bool idle(int64_t now) const;
    bool in_motion(int64_t now) const;
    bool still(int64_t now) const;
    bool held(int64_t now, HeldRows* out) const;
    bool header_hit(fx x, fx y) const { return chrome_.header_hit(x, y); }
    const Chrome& chrome() const { return chrome_; }
    bool pressed_item() const;
    void cancel_touch();
    void hold_presses(int64_t now) { list_.hold_presses(now); }
    bool presses_rest(int64_t now) const { return list_.presses().rest(now); }
    int64_t press_due(int64_t now) const { return list_.press_due(now); }
    void reset_presses() { list_.reset_presses(); }
    void key_down(int64_t now)
    {
        if (motion_.active(now))
            land(motion_.kept());
        list_.key_down(now);
    }
    void key_up(int64_t now) { list_.key_up(now); }
    ListView& list() { return list_; }
    ThumbFade& thumb_fade() { return fade_; }
    const ThumbFade& thumb_fade() const { return fade_; }
    void invalidate() { dirty_ = true; }
    void land(bool kept = false);
    int pivot() const { return pivot_; }
    void switch_pivot(int p, int64_t now, int dir = 0);
    bool starting() const { return !m_.up && !m_.lost; }
    const std::vector<WRow>& rows() const { return rows_.v; }
    int focus_row() const { return list_.focus_row(); }
    std::vector<WRow> list_rows(int pivot) const;
    static uint64_t row_id(const WRow& w);
    bool focus_on(int pivot, uint64_t id, int64_t now);
    Act press(int pivot, uint64_t id, int64_t now)
    {
        return focus_on(pivot, id, now) ? row_action(list_.focus_row()) : Act::None;
    }
    std::string scan_state() const;
    const WRow* sheet_row() const;
    bool sheet_target(std::string& title, std::vector<std::string>& verbs) const;
    void sheet_pick();
    bool target_sheet(std::string& title, std::vector<std::string>& verbs) const;
    bool row_sheet(const WRow& w, std::string& title, std::vector<std::string>& verbs) const;
    void sheet_verb(const std::string& verb);
    const std::string& target_ssid() const { return target_.ssid; }
    bool forget_held() const { return m_.lost || m_.join == WifiJoin::Connecting; }
    bool forget_ready() const;
    void info(std::string& title, std::vector<std::string>& lines, int& mixed_row) const;
    KbRequest keyboard() const;
    bool pressed_keyboard(KbRequest& r) const;
    Act typed(KbTarget t, const std::string& text);
    void drop_typed();
    Act security(bool open);
    const std::string& typed_ssid() const { return ssid_; }
    bool take_hidden(std::string& word, std::string& ssid);
    DrawMark draw_mark() const { return {thumb_, fade_, drawn_at_, 0, drawn_off_, -1, dirty_, retry_}; }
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
        std::vector<WRow> v;
        int count() const override { return (int)v.size(); }
        void fill(int row, Row& out) const override;
        uint64_t key(int row, int) const override;
        bool find(uint64_t key, int& row, int& col) const override;
    };

    void build(int64_t now);
    void post(const WifiCommand& c);
    Act row_action(int row);
    bool row_kb(int row, KbTarget& kb) const;
    KbRequest keyboard_for(KbTarget kb, const std::string& ssid) const;
    void draw_content(Canvas& c, int64_t now, bool hide_focus);
    void draw_motion(Canvas& c, int64_t now);
    void pivot_band(int64_t now);
    void leave(int64_t now);
    Thumb thumb(int64_t now);
    Rect content_rect() const;
    std::string state_of(const WifiNet& n) const;
    std::string wait_word_ = wait_word(0);
    void hidden_tick();
    void hidden_post(const WifiCommand& c);

    Fonts& fonts_;
    GlyphCache& glyphs_;
    WifiSend* send_ = nullptr;
    WifiModel m_;
    Chrome chrome_;
    PivotMotion motion_;
    Surface scratch_;
    int pivot_ = Networks;
    uint32_t rev_ = 0;
    Rows rows_;
    ListView list_;
    WRow target_;
    KbTarget kb_ = KbTarget::WifiPassword;
    std::string ssid_, typed_, typed_for_, hid_ssid_, hid_word_;
    WifiSec hid_sec_ = WifiSec::Open;
    uint32_t hid_seq_ = 0;
    int hid_ = 0;
    bool hid_here_ = false;
    bool hidden_ = false, scanned_ = false, scanning_ = false;
    bool dirty_ = true, retry_ = false, twin_ = false, rest_ = false;
    int64_t drawn_at_ = -1;
    pos64 drawn_off_ = 0;
    HeldRows rows_drawn_;
    Thumb thumb_, from_thumb_;
    ThumbFade fade_;
    bool touch_down_ = false, touch_list_ = false;
    fx touch_x_ = 0, touch_y_ = 0;
};

}
