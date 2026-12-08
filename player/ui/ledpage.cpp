#include "ledpage.h"

#include <algorithm>

#include "accent.h"
#include "roles.h"
#include "size.h"

namespace fd {

bool LedPage::Rows::find(uint64_t k, int& row, int& col) const
{
    for (int r = 0; r < count(); r++)
        if (key(r, 0) == k) {
            row = r;
            col = 0;
            return true;
        }
    return false;
}

void LedPage::start()
{
    chrome_.measure(fonts_, title_, {});
    chrome_.set_header_look(tok::page_headerX, tok::page_settingsHeaderAlpha);
    list_.attach(&rows_, sz().settingsPitch, tok::page_contentTop, content_bottom());
}

Rect LedPage::content_rect() const { return {0, px(tok::page_contentTop), kPortraitW, px(content_bottom())}; }

void LedPage::open(int64_t now)
{
    list_.set_focus(0, 0, now, false);
    list_.scroll().set(0);
    cancel_touch();
    dirty_ = true;
}

void LedPage::set_rows(const std::vector<LRow>& rows, int64_t now)
{
    if (rows == rows_.v)
        return;
    uint64_t key = list_.focus_key();
    int was = rows_.count();
    rows_.v = rows;
    if (!list_.keep_motion(&rows_, was, key))
        list_.reset_model(&rows_, now, key);
    dirty_ = true;
}

LedPage::Key LedPage::focus_key() const
{
    int i = list_.focus_row();
    return i >= 0 && i < rows_.count() ? rows_.v[(size_t)i].key : Key::None;
}

bool LedPage::focus_on(Key k, int64_t now)
{
    int row = -1, col = 0;
    if (!rows_.find((uint64_t)k, row, col))
        return false;
    list_.set_focus(row, col, now, false);
    list_.ensure_visible(now);
    dirty_ = true;
    return true;
}

void LedPage::key_down(int64_t now)
{
    int r = list_.focus_row();
    if (r < 0)
        return;
    lit_.down(r, now);
    glow_.down(r, now);
    key_glow_ = true;
    dirty_ = true;
}

void LedPage::key_up()
{
    key_glow_ = false;
    lit_.up();
    dirty_ = glow_.off() || dirty_;
}

void LedPage::cancel_touch()
{
    touch_list_ = touch_down_ = false;
    list_.cancel();
    lit_.up();
    dirty_ = glow_.off() || dirty_;
    dirty_ = back_glow_.off() || dirty_;
    key_glow_ = false;
}

bool LedPage::draw_content(Canvas& c, int64_t now)
{
    if (rows_.v.empty())
        return true;
    bool ok = true;
    for (int i = list_.first_visible(); i <= list_.last_visible(); i++) {
        int top = list_.row_px(i);
        const LRow& r = rows_.v[(size_t)i];
        bool lit = !rest_ && lit_.on(i, now);
        if (!rest_ && glow_.key() == i && !lit && !glow_.live(now))
            glow_.clear();
        if (!rest_ && back_glow_.key() == i && !back_glow_.live(now))
            back_glow_.clear();
        PressGlow* g = rest_ ? nullptr : glow_.key() == i ? &glow_ : back_glow_.key() == i ? &back_glow_ : nullptr;
        ok = draw_settings_row(c, fonts_, role::pageRowTitle, r.title, r.value, top, list_.row_alpha(i, now, kOne, 0),
                               r.words, lit, g, now, r.key == edit_, r.mixed) &&
             ok;
    }
    return ok;
}

Thumb LedPage::thumb(int64_t now)
{
    Thumb t = thumb_of(list_);
    fade_.track(t.on(), list_.moving(), now);
    return t.faded(fade_.at(now));
}

void LedPage::render(Canvas& c, int64_t now, bool bare, bool hide_focus)
{
    (void)hide_focus;
    bool was = retry_;
    retry_ = false;
    c.set_clip(kScreen);
    page_ground(c, kScreen, ui_scheme());
    if (!bare && !chrome_.draw(c, fonts_, now))
        retry_ = true;
    c.set_clip(content_rect());
    if (!draw_content(c, now))
        retry_ = true;
    if (twin_) {
        retry_ = was;
        c.set_clip(kScreen);
        return;
    }
    thumb_ = thumb(now);
    draw_thumb(c, thumb_);
    c.set_clip(kScreen);
    drawn_off_ = list_.offset();
    drawn_at_ = now;
    dirty_ = retry_ || chrome_.moving(now);
}

bool LedPage::animating(int64_t now) const
{
    return dirty_ || retry_ || list_.animating(now) || list_.animating(drawn_at_) || list_.dragging() ||
           glow_.moving(now) || back_glow_.moving(now);
}

bool LedPage::idle(int64_t now) const
{
    return !list_.moving() && !list_.pressed() && !touch_down_ && !chrome_.moving(now) && !animating(now);
}

bool LedPage::in_motion(int64_t now) const
{
    return list_.moving() || list_.animating(now) || list_.animating(drawn_at_) || list_.glow_moving(now) ||
           glow_.moving(now) || back_glow_.moving(now) || chrome_.moving(now);
}

bool LedPage::still(int64_t now) const
{
    return !list_.moving() && !list_.pressed() && (lit_.row < 0 || lit_.until <= now) && !chrome_.moving(now) &&
           !animating(now);
}

bool LedPage::held(int64_t now, HeldRows* out) const
{
    if (!out)
        return still(now);
    if (dirty_ || retry_ || chrome_.moving(now) || list_.moving() || list_.pressed() || list_.press_stale(now) ||
        list_.press_stale(drawn_at_))
        return false;
    list_.held_rows(*out, now);
    for (const PressGlow* g : {&glow_, &back_glow_}) {
        Rect r = g->live(now) ? list_.row_rect(g->key(), g->reach()) : Rect{};
        if (!r.empty())
            out->push_back(r);
    }
    Rect lit = lit_.row >= 0 && lit_.until > now ? list_.row_rect(lit_.row, 0) : Rect{};
    if (!lit.empty())
        out->push_back(lit);
    return true;
}

Rect LedPage::update(Canvas& c, int64_t now)
{
    if (dirty_) {
        render(c, now, 0, false);
        return kScreen;
    }
    bool content = animating(now) || animating(drawn_at_) || list_.offset() != drawn_off_;
    Thumb t = thumb(now);
    if (!content && t == thumb_)
        return {};
    retry_ = false;
    Rect area = content ? content_rect() : thumb_column(t, thumb_).intersect(content_rect());
    Rect keep = c.clip();
    c.set_clip(area);
    page_ground(c, area, ui_scheme());
    if (!draw_content(c, now))
        retry_ = true;
    draw_thumb(c, t);
    c.set_clip(keep);
    thumb_ = t;
    drawn_at_ = now;
    drawn_off_ = list_.offset();
    return area;
}

LedPage::Act LedPage::event(const Event& e, int64_t now)
{
    switch (e.kind) {
    case Ev::KnobCw:
    case Ev::KnobCcw:
        list_.move(e.kind == Ev::KnobCw ? 1 : -1, now);
        if (key_glow_ && glow_.key() >= 0 && glow_.key() != list_.focus_row()) {
            std::swap(glow_, back_glow_);
            back_glow_.fade(now);
            glow_.down(list_.focus_row(), now);
            lit_.down(list_.focus_row(), now);
            dirty_ = true;
        }
        return Act::None;
    case Ev::KnobSelect:
        return rows_.v.empty() ? Act::None : Act::Pick;
    case Ev::TouchDown:
        touch_down_ = true;
        touch_x_ = e.x;
        touch_y_ = e.y;
        touch_list_ = e.y >= tok::page_contentTop;
        lit_.up();
        dirty_ = glow_.off() || dirty_;
        if (touch_list_) {
            list_.press(e.x, e.y, e.ms, now);
            if (list_.pressed_row() >= 0) {
                lit_.down(list_.pressed_row(), list_.focus_end());
                glow_.down(list_.pressed_row(), now);
            }
        }
        return Act::None;
    case Ev::TouchMove:
        if (!touch_down_)
            return Act::None;
        if (!touch_tap(touch_x_, touch_y_, e.x, e.y)) {
            lit_.up();
            dirty_ = glow_.off() || dirty_;
        }
        if (touch_list_)
            list_.move_touch(e.x, e.y, e.ms, now);
        return Act::None;
    case Ev::TouchUp: {
        if (!touch_down_)
            return Act::None;
        touch_down_ = false;
        lit_.up();
        if (touch_tap(touch_x_, touch_y_, e.x, e.y))
            glow_.idle_up(now);
        else
            dirty_ = glow_.off() || dirty_;
        if (touch_list_) {
            touch_list_ = false;
            int row = -1, col = 0;
            if (!list_.release(e.x, e.y, e.ms, now, row, col) || row < 0)
                return Act::None;
            dirty_ = glow_.off() || dirty_;
            return Act::Pick;
        }
        return touch_tap(touch_x_, touch_y_, e.x, e.y) && chrome_.header_hit(touch_x_, touch_y_) ? Act::Back
                                                                                                 : Act::None;
    }
    default:
        return Act::None;
    }
}

}
