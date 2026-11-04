#include "eqpage.h"

#include <algorithm>

#include "accent.h"
#include "size.h"

namespace fd {

void EqPage::start()
{
    chromes_[0].measure(fonts_, "eq", {"headphones", "bluetooth"});
    chromes_[1].measure(fonts_, "correction eq", {"headphones", "bluetooth"});
    for (EqPane& q : panes_)
        q.start();
}

Rect EqPage::content_rect() const { return {0, px(tok::page_contentTop), kPortraitW, px(content_bottom())}; }

void EqPage::open(EqStore* store, int pivot, int64_t now, int stage)
{
    stage_ = stage ? 1 : 0;
    for (int p = 0; p < kEqOutputs; p++)
        panes_[p].open(store, stage_ ? eq_correction_slot(p) : p, now);
    pivot_ = std::clamp(pivot, 0, kEqOutputs - 1);
    motion_.end();
    chrome().set_active(pivot_);
    cancel_touch();
    dirty_ = true;
}

void EqPage::sync(int64_t now)
{
    for (EqPane& q : panes_)
        q.sync(now);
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

void EqPage::land()
{
    motion_.end();
    chrome().land();
    dirty_ = true;
}

void EqPage::switch_pivot(int p, int64_t now)
{
    p = std::clamp(p, 0, kEqOutputs - 1);
    if (p == pivot_)
        return;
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
    Canvas sc(scratch_);
    Rect area = content_rect();
    sc.set_clip(area);
    sc.vgradient(area, tok::color_bg, accent(), alpha256(tok::pageSurface_alphaTop), 0, 0, kPortraitH);
    fonts_.begin_frame(-1);
    eq_pane().draw_content(sc, now, false);
    fonts_.begin_frame(kGlyphCap);
    from_pivot_ = pivot_;
    from_thumb_ = thumb(now);
    int dir = p > pivot_ ? 1 : -1;
    pivot_ = p;
    fade_.show(now);
    chrome().switch_to(p, now);
    motion_.begin(now, dir);
    dirty_ = true;
}

void EqPage::cancel_touch()
{
    for (EqPane& q : panes_)
        q.cancel_touch();
}

void EqPage::draw_motion(Canvas& c, int64_t now)
{
    Rect area = content_rect();
    if (motion_.needs_in(now)) {
        Canvas sc(scratch_);
        sc.set_clip(area);
        sc.vgradient(area, tok::color_bg, accent(), alpha256(tok::pageSurface_alphaTop), 0, 0, kPortraitH);
        uint32_t owed = fonts_.owed_epoch();
        fonts_.begin_frame(-1);
        bool ok = eq_pane().draw_content(sc, now, false);
        fonts_.begin_frame(kGlyphCap);
        if (ok && fonts_.owed_epoch() == owed)
            motion_.set_in_ready();
        retry_ = retry_ || !ok;
    }
    Rect keep = c.clip();
    c.set_clip(area.intersect(keep));
    c.vgradient(area, tok::color_bg, accent(), alpha256(tok::pageSurface_alphaTop), 0, 0, kPortraitH);
    const ListView& p = panes_[motion_.entering(now) ? pivot_ : from_pivot_].list();
    if (p.model() && p.model()->count())
        motion_.compose(scratch_, c, area, p.top(), p.pitch(), p.offset(), p.first_visible(), p.last_visible(), now);
    c.set_clip(keep);
}

Thumb EqPage::thumb(int64_t now)
{
    const ListView& l = pane();
    Thumb t = thumb_of(l);
    fade_.track(t.on(), l.moving(), now);
    return motion_.thumb(from_thumb_, t.faded(fade_.at(now)), now);
}

void EqPage::render(Canvas& c, int64_t now, fx fly, bool hide_focus)
{
    retry_ = false;
    Rect band = fly ? Rect{0, 0, kPortraitW, px(tok::pivotBottom)} : kScreen;
    c.set_clip(band);
    c.vgradient(band, tok::color_bg, accent(), alpha256(tok::pageSurface_alphaTop), 0, 0, kPortraitH);
    if (!chrome().draw(c, fonts_, fly, now))
        retry_ = true;
    c.set_clip(kScreen);
    bool moving = !fly && (motion_.active(now) || chrome().moving(now));
    if (!fly) {
        c.set_clip(content_rect());
        if (motion_.active(now))
            draw_motion(c, now);
        else if (!eq_pane().draw_content(c, now, hide_focus))
            retry_ = true;
        thumb_ = thumb(now);
        draw_thumb(c, thumb_);
        c.set_clip(kScreen);
        drawn_off_ = pane().offset();
    }
    drawn_at_ = now;
    for (EqPane& q : panes_)
        q.drawn();
    dirty_ = retry_ || moving;
}

bool EqPage::animating(int64_t now) const { return dirty_ || retry_ || eq_pane().animating(now, drawn_at_); }

bool EqPage::idle(int64_t now) const
{
    return eq_pane().settled() && !motion_.active(now) && !chrome().moving(now) && !animating(now);
}

Rect EqPage::update(Canvas& c, int64_t now)
{
    if (dirty_ || eq_pane().dirty()) {
        render(c, now, 0, false);
        return kScreen;
    }
    ListView& l = pane();
    bool content = animating(now) || animating(drawn_at_) || l.offset() != drawn_off_;
    Thumb t = thumb(now);
    if (!content && t == thumb_)
        return {};
    retry_ = false;
    Rect area = content ? content_rect() : thumb_column(t, thumb_).intersect(content_rect());
    Rect keep = c.clip();
    c.set_clip(area);
    c.vgradient(area, tok::color_bg, accent(), alpha256(tok::pageSurface_alphaTop), 0, 0, kPortraitH);
    if (!eq_pane().draw_content(c, now, false))
        retry_ = true;
    draw_thumb(c, t);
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
        land();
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
                                          : Act::None;
    fx x = q.touch_x(), y = q.touch_y();
    int pv = chrome().pivot_hit(x, y);
    if (pv >= 0) {
        if (pv == pivot_)
            q.to_top(now);
        else
            switch_pivot(pv, now);
        return Act::None;
    }
    return chrome().header_hit(x, y) ? Act::Back : Act::None;
}

}
