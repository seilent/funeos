#pragma once
#include <string>
#include <vector>

#include "../core/input.h"
#include "../gfx/canvas.h"
#include "../gfx/font.h"
#include "list.h"
#include "rows.h"
#include "settings.h"

namespace fd {

class LedPage {
public:
    enum class Act { None, Back, Pick };
    using Key = SettingsPage::Key;
    static constexpr bool kRestFrame = true;
    struct LRow {
        Key key = Key::None;
        std::string title, value;
        std::vector<std::string> words;
        bool mixed = false;
        bool swatch = false, sheet = true;
        bool named = false;
        bool operator==(const LRow& o) const
        {
            return key == o.key && title == o.title && value == o.value && words == o.words && mixed == o.mixed &&
                   swatch == o.swatch && sheet == o.sheet && named == o.named;
        }
    };

    explicit LedPage(Fonts& f, const char* title = "led") : fonts_(f), title_(title) {}
    void start();
    void open(int64_t now);
    void set_rows(const std::vector<LRow>& rows, int64_t now);
    void set_lead(const std::string& lead);
    const std::string& lead() const { return lead_; }
    uint32_t text_rev() const { return text_rev_; }
    Act event(const Event& e, int64_t now);
    void render(Canvas& c, int64_t now, bool bare, bool hide_focus);
    Rect update(Canvas& c, int64_t now);
    bool step(int64_t now) { return list_.step(now); }
    bool animating(int64_t now) const;
    bool rest_busy(int64_t now) const;
    bool press_stale(int64_t now) const
    {
        return press_dirty_ || glow_.moving(now) || back_glow_.moving(now) || lit_.on(lit_.row, now) != lit_drawn_;
    }
    int focus_row() const { return list_.focus_row(); }
    bool focus_moving(int64_t now) const { return list_.focus_moving(now); }
    int prev_row() const { return list_.prev_row(); }
    PressGlow& glow_at(int k) { return k ? back_glow_ : glow_; }
    bool lit_on(int row, int64_t now) const { return lit_.on(row, now); }
    int lit_row(int64_t now) const { return lit_.on(lit_.row, now) ? lit_.row : -1; }
    fx row_alpha(int row, int64_t now, fx focused, fx other) const { return list_.row_alpha(row, now, focused, other); }
    Rect row_rect(int i, int pad) const { return list_.row_rect(i, pad); }
    int row_px(int i) const { return list_.row_px(i); }
    int row_count() const { return rows_.count(); }
    uint32_t gen() const { return list_.gen(); }
    Rect body() const { return content_rect(); }
    uint64_t row_stamp(int i) const;
    uint64_t shape() const { return stamp_mix({shape_, (uint64_t)(uint32_t)list_.pitch()}); }
    uint64_t lift_stamp(int i) const;
    bool lifts(int i) const;
    void row_parts(int i, int top, SettingsParts& p, const LineBox& box = {}) const;
    void rows_rest(int64_t now);
    void press_rows(int64_t now, HeldRows& out) const;
    void timed_rows(HeldRows& out, int64_t now) const;
    void mark(int64_t now);
    void set_rest_step(int row, bool, bool lit, int hide)
    {
        step_row_ = row;
        step_lit_ = lit;
        hide_whole_ = hide;
    }
    bool content_due(int64_t now) const
    {
        (void)now;
        return dirty_ || retry_;
    }
    Thumb rest_thumb(int64_t now) { return thumb(now); }
    void set_twin(bool on) { twin_ = on; }
    void set_rest(bool on)
    {
        rest_ = on;
        list_.set_rest(on);
    }
    void set_lift(bool on) { lift_ = on; }
    void list_paint(Canvas& c, int64_t now) { draw_content(c, now); }
    Rect list_clip() const { return content_rect(); }
    bool idle(int64_t now) const;
    bool in_motion(int64_t now) const;
    bool still(int64_t now) const;
    bool held(int64_t now, HeldRows* out) const;
    const Chrome& chrome() const { return chrome_; }
    bool pressed_item() const { return touch_list_ && list_.pressed_row() >= 0; }
    void cancel_touch();
    void key_down(int64_t now);
    void key_up();
    int64_t press_due(int64_t now) const { return glow_.due(now); }
    void invalidate() { dirty_ = true; }
    Key focus_key() const;
    std::string focus_title() const;
    bool focus_on(Key k, int64_t now);
    void set_edit(Key k) { edit_ = k; }
    Key edit() const { return edit_; }
    const std::vector<LRow>& rows() const { return rows_.v; }
    ListView& list() { return list_; }
    const ListView& list() const { return list_; }
    ThumbFade& thumb_fade() { return fade_; }
    const ThumbFade& thumb_fade() const { return fade_; }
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
        std::vector<LRow> v;
        int count() const override { return (int)v.size(); }
        void fill(int, Row&) const override {}
        uint64_t key(int row, int) const override { return (uint64_t)v[(size_t)row].key; }
        bool find(uint64_t key, int& row, int& col) const override;
    };

    bool draw_content(Canvas& c, int64_t now);
    bool draw_lead(Canvas& c);
    fx rows_top() const { return tok::page_contentTop + lead_extra_; }
    void touch_rows(HeldRows& out, int64_t now) const;
    Rect content_rect() const;
    Thumb thumb(int64_t now);

    Fonts& fonts_;
    const char* title_;
    Chrome chrome_;
    Rows rows_;
    ListView list_;
    std::string lead_;
    TextBlock lead_b_;
    fx lead_extra_ = 0;
    uint32_t text_rev_ = 0;
    uint64_t shape_ = 0;
    std::vector<uint64_t> stamps_;
    std::vector<int> heights_;
    bool dirty_ = true, retry_ = false, twin_ = false, rest_ = false, lift_ = false, press_dirty_ = false,
         step_lit_ = false;
    bool lit_drawn_ = false;
    int step_row_ = -1, hide_whole_ = -1;
    HeldRows rows_drawn_;
    int64_t drawn_at_ = -1;
    pos64 drawn_off_ = 0;
    Thumb thumb_;
    ThumbFade fade_;
    Key edit_ = Key::None;
    bool touch_list_ = false, touch_down_ = false;
    fx touch_x_ = 0, touch_y_ = 0;
    LitRow lit_;
    PressGlow glow_, back_glow_;
    bool key_glow_ = false;
};

}
