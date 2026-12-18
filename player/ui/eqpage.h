#pragma once
#include <string>
#include <vector>

#include "../core/input.h"
#include "../gfx/canvas.h"
#include "../gfx/font.h"
#include "eqpane.h"
#include "eqstore.h"
#include "list.h"
#include "rows.h"

namespace fd {

class EqPage {
public:
    enum class Act { None, Back, Changed, Delete, Rename, Band, BandAdded, Import, Pick, Export, Update, Reset };
    using ERow = EqPane::ERow;
    static constexpr bool kRestFrame = true;

    explicit EqPage(Fonts& f) : fonts_(f), panes_{EqPane(f), EqPane(f)} {}
    void start();
    void open(EqStore* store, int pivot, int64_t now, int stage = 0);
    int stage() const { return stage_; }
    void sync(int64_t now);
    void set_scratch(Surface s, Surface leave = {})
    {
        scratch_ = s;
        motion_.set_panes(s, leave);
    }
    void pivot_prepare(int64_t now);
    void keep_leave(int64_t now);
    void pivot_drop() { land(); }
    void unpress_focus(int64_t now) { pane().unpress_focus(now); }
    void drop_unpress()
    {
        for (EqPane& q : panes_)
            q.list().drop_unpress();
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
        for (EqPane& q : panes_)
            q.set_rest(on);
    }
    void set_lift(bool on)
    {
        for (EqPane& q : panes_)
            q.set_lift(on);
    }
    void list_paint(Canvas& c, int64_t now) { eq_pane().draw_content(c, now, false); }
    Rect list_clip() const { return content_rect(); }
    PivotMotion& pivot_motion() { return motion_; }
    Rect pane_area() const { return content_rect(); }
    void set_row_case(Case tc)
    {
        for (Chrome& c : chromes_)
            c.set_row_case(tc);
    }
    void set_row_weight(Weight w)
    {
        for (Chrome& c : chromes_)
            c.set_row_weight(w);
    }
    void confirm();
    bool cancel(int64_t now);
    Act event(const Event& e, int64_t now);
    void render(Canvas& c, int64_t now, bool bare, bool hide_focus);
    Rect update(Canvas& c, int64_t now);
    bool step(int64_t now) { return pane().step(now); }
    bool animating(int64_t now) const;
    bool rest_busy(int64_t now) const
    {
        return motion_.active(now) || chrome().moving(now) || eq_pane().rest_busy(now, drawn_at_);
    }
    bool content_due(int64_t now) const
    {
        (void)now;
        return dirty_ || retry_ || eq_pane().content_dirty();
    }
    bool list_lit(int64_t now) const { return eq_pane().press_live(now); }
    Thumb rest_thumb(int64_t now) { return thumb(now); }
    bool idle(int64_t now) const;
    bool in_motion(int64_t now) const;
    bool still(int64_t now) const;
    bool held(int64_t now, HeldRows* out) const;
    bool header_hit(fx x, fx y) const { return chrome().header_hit(x, y); }
    const Chrome& chrome() const { return chromes_[stage_]; }
    bool pressed_item() const { return eq_pane().pressed_item(); }
    void cancel_touch();
    void invalidate() { dirty_ = true; }
    void land();
    bool editing() const { return eq_pane().editing(); }
    bool stale() const { return panes_[0].stale() || panes_[1].stale(); }
    int pivot() const { return pivot_; }
    int pivots() const { return chrome().pivots(); }
    void switch_pivot(int p, int64_t now, int dir = 0);
    EqPane& eq_pane() { return panes_[pivot_]; }
    const EqPane& eq_pane() const { return panes_[pivot_]; }
    ListView& pane() { return eq_pane().list(); }
    void set_bottom(fx b)
    {
        for (EqPane& p : panes_)
            p.list().set_bottom(b);
        dirty_ = true;
    }
    const ListView& pane() const { return eq_pane().list(); }
    const std::vector<ERow>& rows() const { return eq_pane().rows(); }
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
    void draw_motion(Canvas& c, int64_t now);
    void pivot_band(int64_t now);
    void leave(int64_t now);
    Rect content_rect() const;
    Thumb thumb(int64_t now);

    Fonts& fonts_;
    Chrome chromes_[2];
    int stage_ = 0;
    Chrome& chrome() { return chromes_[stage_]; }
    PivotMotion motion_;
    Surface scratch_;
    EqPane panes_[kEqOutputs];
    int pivot_ = 0, from_pivot_ = 0;
    bool dirty_ = true, retry_ = false, twin_ = false, rest_ = false;
    int64_t drawn_at_ = -1;
    pos64 drawn_off_ = 0;
    Thumb thumb_, from_thumb_;
    ThumbFade fade_;
};

}
