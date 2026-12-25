#include "ledpage.h"

#include <algorithm>

#include "../lib/util.h"
#include "accent.h"
#include "roles.h"
#include "size.h"

namespace fd {

namespace {

int to64(fx u) { return (to_px(u) + 512) >> 10; }

}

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
    list_.set_fonts(&fonts_, [this](Fonts& f, int row, const Row&, RowLines& l) {
        const LRow& r = rows_.v[(size_t)row];
        int h = settings_row_h(f, role::pageRowTitle, r.title, r.value, r.words, r.mixed);
        heights_[(size_t)row] = h;
        l.add[0] = (int16_t)(h - px(sz().settingsPitch));
    });
    list_.attach(&rows_, sz().settingsPitch, rows_top(), content_bottom());
}

Rect LedPage::content_rect() const { return {0, px(rows_top()), kPortraitW, px(content_bottom())}; }

void LedPage::set_lead(const std::string& lead)
{
    if (lead == lead_)
        return;
    lead_ = lead;
    text_rev_++;
    TextStyle ts = role::listCount.style();
    int box = fonts_.ascent(ts.px) + fonts_.descent(ts.px);
    lead_b_ = TextBlock{};
    if (!lead_.empty())
        wrap_block(fonts_, ts, lead_, to64(canvas_w() - tok::hubEdge) - to64(tok::hubEdge),
                   {1, (size_t)(tok::textLines >> kFxBits)}, lead_b_);
    int n = (int)lead_b_.lines.size();
    lead_extra_ = n > 2 ? fx_div(fx_int((n - 2) * box), ppu()) : 0;
    list_.set_top(rows_top());
    dirty_ = true;
}

bool LedPage::draw_lead(Canvas& c)
{
    if (lead_.empty())
        return true;
    TextStyle ts = role::listCount.style();
    Rect clip{0, px(tok::pivotTop), px(canvas_w() - tok::hubEdge), px(rows_top())};
    c.set_clip(clip);
    return draw_block(c, fonts_, ts, lead_, lead_b_, to64(tok::hubEdge), px(tok::page_countBaseline),
                      fonts_.ascent(ts.px) + fonts_.descent(ts.px), clip, false, kWhite,
                      alpha256(role::listCount.alpha));
}

void LedPage::open(int64_t now)
{
    list_.set_focus(0, 0, now, false);
    list_.scroll().set(0);
    list_.set_bottom(content_bottom());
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
    text_rev_++;
    heights_.assign(rows_.v.size(), -1);
    shape_ = rows_.v.size();
    for (const LRow& r : rows_.v)
        shape_ = stamp_mix({shape_, (uint64_t)r.key});
    stamps_.resize(rows_.v.size());
    for (size_t i = 0; i < rows_.v.size(); i++)
        stamps_[i] = row_stamp((int)i);
    if (!list_.keep_motion(&rows_, was, key))
        list_.reset_model(&rows_, now, key);
    dirty_ = true;
}

LedPage::Key LedPage::focus_key() const
{
    int i = list_.focus_row();
    return i >= 0 && i < rows_.count() ? rows_.v[(size_t)i].key : Key::None;
}

std::string LedPage::focus_title() const
{
    int i = list_.focus_row();
    return i >= 0 && i < rows_.count() ? rows_.v[(size_t)i].title : std::string();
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
    press_dirty_ = true;
}

void LedPage::key_up()
{
    key_glow_ = false;
    lit_.up();
    press_dirty_ = glow_.off() || press_dirty_;
}

void LedPage::cancel_touch()
{
    touch_list_ = touch_down_ = false;
    list_.cancel();
    lit_.up();
    press_dirty_ = glow_.off() || press_dirty_;
    press_dirty_ = back_glow_.off() || press_dirty_;
    key_glow_ = false;
}

bool LedPage::draw_content(Canvas& c, int64_t now)
{
    if (rows_.v.empty())
        return true;
    bool ok = true;
    list_.settle_view();
    for (int i = list_.first_visible(); i <= list_.last_visible(); i++) {
        list_.slot(i);
        int top = list_.row_px(i);
        if (rest_ && i == hide_whole_)
            continue;
        const LRow& r = rows_.v[(size_t)i];
        bool lit = rest_ ? i == step_row_ && step_lit_ : lift_ ? lit_.up_on(i, now) : lit_.on(i, now);
        bool bare = rest_ || lift_;
        if (!bare && glow_.key() == i && !lit && !glow_.live(now))
            glow_.clear();
        if (!bare && back_glow_.key() == i && !back_glow_.live(now))
            back_glow_.clear();
        PressGlow* g = bare ? nullptr : glow_.key() == i ? &glow_ : back_glow_.key() == i ? &back_glow_ : nullptr;
        ok = draw_settings_row(c, fonts_, role::pageRowTitle, r.title, r.value, top, list_.row_alpha(i, now, kOne, 0),
                               r.words, lit, g, now, false, r.mixed, heights_[(size_t)i],
                               (size_t)(tok::textLines >> kFxBits)) &&
             ok;
        if (r.swatch)
            c.blend(settings_swatch_box(top, list_.row_px(i + 1) - top), accent(ui_scheme()),
                    alpha256(fx_div(fx_lerp(tok::settingsValueDim, tok::settingsValueFocused,
                                            list_.row_alpha(i, now, kOne, 0)),
                                    tok::settingsValueFocused)));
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
    if (!draw_lead(c))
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
    mark(now);
    press_dirty_ = false;
    dirty_ = retry_ || chrome_.moving(now);
}

bool LedPage::animating(int64_t now) const
{
    return dirty_ || press_dirty_ || retry_ || list_.animating(now) || list_.animating(drawn_at_) ||
           list_.dragging() || glow_.moving(now) || back_glow_.moving(now);
}

bool LedPage::rest_busy(int64_t now) const
{
    bool press = press_stale(now) || list_.focus_moving(now) || list_.focus_moving(drawn_at_) || glow_.live(now) ||
                 back_glow_.live(now) || lit_.on(lit_.row, now);
    return list_.moving() || chrome_.moving(now) || (press && !press_served(now));
}

bool LedPage::press_served(int64_t now) const
{
    if (edit_ != Key::None)
        return false;
    int n = rows_.count();
    for (int r : {list_.focus_row(), list_.focus_moving(now) ? list_.prev_row() : -1, glow_.key(), back_glow_.key(),
                  lit_.on(lit_.row, now) ? lit_.row : -1})
        if (r >= n)
            return false;
    return true;
}

uint64_t LedPage::row_stamp(int i) const
{
    const LRow& r = rows_.v[(size_t)i];
    uint64_t h = stamp_mix({hash64(r.title), hash64(r.value), (uint64_t)r.key, (uint64_t)r.mixed, (uint64_t)r.swatch});
    for (const std::string& w : r.words)
        h = stamp_mix({h, hash64(w)});
    return h;
}

uint64_t LedPage::lift_stamp(int i) const
{
    return stamps_[(size_t)i];
}

bool LedPage::lifts(int i) const
{
    if (i < 0 || i >= rows_.count())
        return false;
    const LRow& r = rows_.v[(size_t)i];
    return r.sheet && !SettingsPage::led_state_key(r.key);
}

void LedPage::row_parts(int i, int top, SettingsParts& p, const LineBox& box) const
{
    const LRow& r = rows_.v[(size_t)i];
    p = settings_row_parts(fonts_, role::pageRowTitle, r.title, r.value, top, list_.row_px(i + 1), r.words, false,
                           r.mixed, box, heights_[(size_t)i], (size_t)(tok::textLines >> kFxBits));
    if (r.swatch)
        p.swatch = settings_swatch_box(top, list_.row_px(i + 1) - list_.row_px(i)).intersect(p.band);
}

void LedPage::touch_rows(HeldRows& out, int64_t now) const
{
    int pad = std::max(glow_.reach(), back_glow_.reach());
    for (int r : {list_.focus_row(), list_.focus_moving(now) ? list_.prev_row() : -1, list_.pressed_row(),
                  glow_.key(), back_glow_.key(), lit_.on(lit_.row, now) ? lit_.row : -1})
        held_add(out, list_.row_rect(r, pad));
}

void LedPage::mark(int64_t now)
{
    lit_drawn_ = lit_.on(lit_.row, now);
    rows_drawn_.clear();
    touch_rows(rows_drawn_, now);
}

void LedPage::rows_rest(int64_t now)
{
    press_dirty_ = false;
    if (glow_.key() >= 0 && !lit_.on(glow_.key(), now) && !glow_.live(now))
        glow_.clear();
    if (back_glow_.key() >= 0 && !back_glow_.live(now))
        back_glow_.clear();
    glow_.mark_end(now);
    back_glow_.mark_end(now);
    mark(now);
}

void LedPage::press_rows(int64_t now, HeldRows& out) const
{
    HeldRows drawn;
    touch_rows(drawn, now);
    held_owe(rows_drawn_, drawn, content_rect(), out);
}

void LedPage::timed_rows(HeldRows& out, int64_t now) const
{
    list_.timed_rows(out, now);
    for (const PressGlow* g : {&glow_, &back_glow_})
        if (g->live(now))
            held_add(out, list_.row_rect(g->key(), g->reach()));
    if (lit_.on(lit_.row, now))
        held_add(out, list_.row_rect(lit_.row, 0));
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
    if (dirty_ || press_dirty_ || retry_ || chrome_.moving(now) || list_.moving() || list_.pressed() ||
        list_.press_stale(now) || list_.press_stale(drawn_at_))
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
    if (dirty_ || press_dirty_) {
        render(c, now, 0, false);
        return kScreen;
    }
    bool content = list_.settle_view() || animating(now) || animating(drawn_at_) || list_.offset() != drawn_off_;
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
    if (content)
        mark(now);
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
            press_dirty_ = true;
        }
        return Act::None;
    case Ev::KnobSelect:
        return rows_.v.empty() ? Act::None : Act::Pick;
    case Ev::TouchDown:
        touch_down_ = true;
        touch_x_ = e.x;
        touch_y_ = e.y;
        touch_list_ = e.y >= rows_top();
        lit_.up();
        press_dirty_ = glow_.off() || press_dirty_;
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
            press_dirty_ = glow_.off() || press_dirty_;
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
            press_dirty_ = glow_.off() || press_dirty_;
        if (touch_list_) {
            touch_list_ = false;
            int row = -1, col = 0;
            if (!list_.release(e.x, e.y, e.ms, now, row, col) || row < 0)
                return Act::None;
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
