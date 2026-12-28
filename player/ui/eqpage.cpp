#include "eqpage.h"

#include <algorithm>

#include "../board/board.h"
#include "accent.h"
#include "size.h"

namespace fd {

void EqPage::start()
{
    std::vector<const char*> pv = {"jack"};
    if (!board::kHosted && board::kBtCleared)
        pv.push_back("bluetooth");
    chromes_[0].measure(fonts_, "eq", pv);
    chromes_[1].measure(fonts_, "correction eq", pv);
    for (Chrome& c : chromes_)
        c.set_header_look(tok::page_headerX, tok::page_settingsHeaderAlpha);
    for (EqPane& q : panes_)
        q.start();
}

Rect EqPage::content_rect() const { return {0, px(tok::page_contentTop), kPortraitW, px(content_bottom())}; }

void EqPage::open(EqStore* store, int pivot, int64_t now, int stage)
{
    stage_ = stage ? 1 : 0;
    for (int p = 0; p < kEqOutputs; p++)
        panes_[p].open(store, stage_ ? eq_correction_slot(p) : p, now);
    pivot_ = std::clamp(pivot, 0, pivots() - 1);
    motion_.end();
    chrome().set_active(pivot_);
    cancel_touch();
    dirty_ = true;
}

void EqPage::sync(int64_t now, bool frame)
{
    for (EqPane& q : panes_)
        q.sync(now, frame);
}

void EqPage::confirm()
{
    for (EqPane& q : panes_)
        q.confirm();
}

bool EqPage::cancel(int64_t now)
{
    bool any = false;
    for (EqPane& q : panes_)
        any = q.cancel(now) || any;
    return any;
}

void EqPage::land(bool kept)
{
    motion_.end();
    chrome().land();
    dirty_ = dirty_ || !kept;
}

void EqPage::switch_pivot(int p, int64_t now, int dir)
{
    int n = pivots();
    if (n <= 1)
        return;
    p = std::clamp(p, 0, n - 1);
    if (p == pivot_)
        return;
    bool ready = scratch_.px && motion_.prepared(pane_stamp());
    panes_[pivot_].close(now);
    panes_[p].reset(now);
    if (!scratch_.px) {
        pivot_ = p;
        chrome().set_active(p);
        fade_.show(now);
        dirty_ = true;
        return;
    }
    land();
    if (!ready)
        leave(now);
    else
        from_thumb_ = thumb(now);
    if (dir == 0)
        dir = loop_dir(pivot_, p, n);
    pivot_ = p;
    fade_.show(now);
    chrome().switch_to(p, now, dir);
    motion_.begin(now, dir);
    dirty_ = true;
}

void EqPage::leave(int64_t now)
{
    Canvas sc(motion_.out());
    Rect area = content_rect();
    sc.set_clip(area);
    page_ground(sc, area, ui_scheme());
    fonts_.begin_frame(-1);
    eq_pane().draw_content(sc, now, false);
    fonts_.begin_frame(kGlyphCap);
    keep_leave(now);
}

void EqPage::keep_leave(int64_t now)
{
    from_pivot_ = pivot_;
    from_thumb_ = thumb(now);
    motion_.prepare(pane_stamp());
}

void EqPage::pivot_prepare(int64_t now)
{
    if (scratch_.px && !motion_.active(now) && !motion_.prepared(pane_stamp()))
        leave(now);
}

uint64_t EqPage::pane_stamp() const
{
    const ListView& l = pane();
    return stamp_mix({l.gen(), (uint64_t)pivot_, (uint64_t)l.offset(), (uint64_t)scheme_gen()});
}

void EqPage::cancel_touch()
{
    for (EqPane& q : panes_)
        q.cancel_touch();
}

void EqPage::pivot_band(int64_t now)
{
    Rect area = content_rect();
    Rect band = motion_.in_band(area, now, pane_stamp());
    if (!band.empty()) {
        Canvas sc(motion_.in());
        sc.set_clip(band);
        page_ground(sc, band, ui_scheme());
        uint32_t owed = fonts_.owed_epoch();
        fonts_.begin_frame(-1);
        bool ok = eq_pane().draw_content(sc, now, false);
        fonts_.begin_frame(kGlyphCap);
        motion_.band_done(band, area, ok && fonts_.owed_epoch() == owed);
        retry_ = retry_ || !ok;
    }
}

void EqPage::draw_motion(Canvas& c, int64_t now)
{
    pivot_band(now);
    Rect area = content_rect();
    Rect keep = c.clip();
    c.set_clip(area.intersect(keep));
    page_ground(c, area, ui_scheme());
    Rect rs[PivotMotion::kRows];
    int n = pivot_rows(now, rs, PivotMotion::kRows);
    motion_.compose(c, area, rs, n, now, pivot_ground());
    c.set_clip(keep);
}

int EqPage::pivot_rows(int64_t now, Rect* out, int cap) const
{
    int n = 0;
    auto put = [&](Rect r) {
        if (n < cap)
            out[n++] = r;
    };
    const ListView& p = panes_[motion_.entering(now) ? pivot_ : from_pivot_].list();
    if (p.model() && p.model()->count())
        motion_.rows(content_rect(), p.top(), p, p.offset(), p.first_visible(), p.last_visible(), put);
    return n;
}

Thumb EqPage::pivot_tick(int64_t now)
{
    retry_ = false;
    pivot_band(now);
    thumb_ = thumb(now);
    drawn_off_ = pane().offset();
    drawn_at_ = now;
    bool content = eq_pane().content_dirty() || eq_pane().parts_owed();
    for (EqPane& q : panes_)
        q.drawn();
    dirty_ = (!motion_.take_serve() && (dirty_ || content)) || retry_;
    return thumb_;
}

uint64_t EqPage::pane_version() const
{
    return stamp_mix({pane_stamp(), (uint64_t)(int64_t)pane().focus_row(), (uint64_t)stage_});
}

Thumb EqPage::thumb(int64_t now)
{
    const ListView& l = pane();
    Thumb t = eq_pane().thumb(now);
    fade_.track(t, l.moving(), now);
    return motion_.thumb(from_thumb_, t.faded(fade_.at(now)), now);
}

void EqPage::render(Canvas& c, int64_t now, bool bare, bool hide_focus)
{
    bool was = retry_;
    retry_ = false;
    c.set_clip(kScreen);
    page_ground(c, kScreen, ui_scheme());
    if (!bare && !chrome().draw(c, fonts_, now))
        retry_ = true;
    c.set_clip(kScreen);
    bool moving = motion_.active(now) || chrome().repaints(now);
    c.set_clip(content_rect());
    if (motion_.active(now) && !rest_)
        draw_motion(c, now);
    else if (!eq_pane().draw_content(c, now, hide_focus))
        retry_ = true;
    if (twin_) {
        retry_ = was;
        c.set_clip(kScreen);
        return;
    }
    thumb_ = thumb(now);
    PageInk ink(c, InkRole::Plane, kPgScroll);
    draw_thumb(c, thumb_);
    c.set_clip(kScreen);
    drawn_off_ = pane().offset();
    drawn_at_ = now;
    for (EqPane& q : panes_)
        q.drawn();
    eq_pane().mark(now);
    dirty_ = retry_ || moving;
}

bool EqPage::animating(int64_t now) const
{
    return dirty_ || retry_ || motion_.active(now) || chrome().moving(now) || eq_pane().animating(now, drawn_at_);
}

bool EqPage::idle(int64_t now) const
{
    return eq_pane().settled() && !motion_.active(now) && !chrome().moving(now) && !animating(now);
}

bool EqPage::in_motion(int64_t now) const
{
    return motion_.active(now) || chrome().moving(now) || eq_pane().in_motion(now, drawn_at_);
}

bool EqPage::still(int64_t now) const
{
    return eq_pane().still(now) && !motion_.active(now) && !chrome().moving(now) && !animating(now);
}

bool EqPage::held(int64_t now, HeldRows* out) const
{
    if (!out)
        return still(now);
    return !motion_.active(now) && !chrome().moving(now) && !dirty_ && !retry_ && eq_pane().held(now, drawn_at_, *out);
}

Rect EqPage::update(Canvas& c, int64_t now)
{
    if (dirty_ || eq_pane().dirty()) {
        render(c, now, 0, false);
        return kScreen;
    }
    ListView& l = pane();
    bool content = l.settle_view() || animating(now) || animating(drawn_at_) || l.offset() != drawn_off_;
    Thumb t = thumb(now);
    if (!content && t == thumb_)
        return {};
    retry_ = false;
    Rect area = content ? content_rect() : thumb_column(t, thumb_).intersect(content_rect());
    Rect keep = c.clip();
    c.set_clip(area);
    page_ground(c, area, ui_scheme());
    if (!eq_pane().draw_content(c, now, false))
        retry_ = true;
    draw_thumb(c, t);
    if (content)
        eq_pane().mark(now);
    c.set_clip(keep);
    thumb_ = t;
    drawn_at_ = now;
    drawn_off_ = l.offset();
    return area;
}

EqPage::Act EqPage::event(const Event& e, int64_t now)
{
    EqPane& q = eq_pane();
    if (motion_.lands(e, now))
        land(motion_.kept());
    if (motion_.active(now)) {
        q.drop_touch();
        return Act::None;
    }
    EqPane::Act a = q.event(e, now);
    if (a != EqPane::Act::Tap)
        return a == EqPane::Act::Changed  ? Act::Changed
               : a == EqPane::Act::Delete ? Act::Delete
               : a == EqPane::Act::Rename ? Act::Rename
               : a == EqPane::Act::Band   ? Act::Band
               : a == EqPane::Act::BandAdded ? Act::BandAdded
               : a == EqPane::Act::Import ? Act::Import
               : a == EqPane::Act::Pick   ? Act::Pick
               : a == EqPane::Act::Export ? Act::Export
               : a == EqPane::Act::Update ? Act::Update
               : a == EqPane::Act::Reset  ? Act::Reset
                                          : Act::None;
    fx x = q.touch_x(), y = q.touch_y();
    int pv = chrome().pivot_hit(x, y);
    if (pv >= 0) {
        if (pv == pivot_)
            q.to_top(now);
        else
            switch_pivot(pv, now, 1);
        return Act::None;
    }
    return chrome().header_hit(x, y) ? Act::Back : Act::None;
}

}
