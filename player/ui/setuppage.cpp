#include "setuppage.h"

#include <algorithm>

#include "../core/curves.h"
#include "../core/gesture.h"
#include "../gfx/compose.h"
#include "accent.h"
#include "roles.h"
#include "rows.h"
#include "size.h"

namespace fd {

namespace {

int to64(fx u) { return (to_px(u) + 512) >> 10; }
constexpr int ms(fx t) { return t >> kFxBits; }
fx progress(int64_t e, int dur) { return (fx)std::clamp<int64_t>(dur > 0 ? e * kOne / dur : kOne, 0, kOne); }

const char* const kRows[] = {"internal storage", "set up storage", "power off"};
const char* const kHoldRows[] = {"computer backup", "skip backup", "power off"};
constexpr int kRowCount = 3;

}

void SetupPage::choose(std::vector<std::string> values, std::vector<std::string> items, int pick)
{
    form_ = Form::Choose;
    values_ = std::move(values);
    items_ = std::move(items);
    pick_ = std::clamp(pick, 0, std::max(0, (int)values_.size() - 1));
    line_ = "internal storage for funeos";
    focus_ = 0;
    down_ = false;
    next_ = Over::None;
    prev_focus_ = -1;
    bar_y_.set(0);
    mix_.set(kOne);
    over_ = Over::None;
    dirty_ = true;
}

void SetupPage::hold(const std::string& value)
{
    if (form_ != Form::Hold) {
        form_ = Form::Hold;
        line_ = "waiting for the computer";
        focus_ = 0;
        prev_focus_ = -1;
        bar_y_.set(0);
        down_ = false;
        mix_.set(kOne);
        over_ = next_ = Over::None;
        dirty_ = true;
    }
    if (held_ != value) {
        held_ = value;
        dirty_ = true;
    }
}

void SetupPage::working(const std::string& line)
{
    form_ = Form::Working;
    line_ = line;
    over_ = next_ = Over::None;
    toast_.hide();
    dirty_ = true;
}

void SetupPage::error(const std::string& why, int64_t now)
{
    form_ = Form::Blank;
    line_.clear();
    open(Over::Error, "storage check failed", {why, "power off", "reboot to fastboot"}, 0, 1, now);
}

void SetupPage::choice(int64_t now)
{
    form_ = Form::Blank;
    line_.clear();
    open(Over::Choice, "erases funeos data", {"erase and format", "boot android", "reboot to fastboot", "power off"},
         3, 0, now);
}

void SetupPage::open_sheet(int64_t now)
{
    open(Over::Sheet, kRows[0], items_, pick_, 0, now);
    menu_.value(pick_, pick_, false, now);
}

void SetupPage::open_confirm(int64_t now)
{
    open(Over::Confirm, "erases android data", {"erase and set up", "cancel"}, 1, 0, now);
}

void SetupPage::open_skip(int64_t now) { open(Over::Skip, "no computer backup", {"skip backup", "cancel"}, 1, 0, now); }

void SetupPage::toast(const std::string& line, const std::string& sub, int64_t now)
{
    toast_.show(now, line, sub);
    dirty_ = true;
}

void SetupPage::failed(const std::string& line, const std::string& sub, int64_t now)
{
    if (over_ == Over::Android && !closing_) {
        close(now);
        next_ = Over::Choice;
    }
    toast(line, sub, now);
}

void SetupPage::open_next(int64_t now)
{
    Over n = next_;
    next_ = Over::None;
    if (n == Over::Android)
        open(Over::Android, "android becomes default", {"boot android", "cancel"}, 1, 0, now);
    else if (n == Over::Choice)
        choice(now);
}

void SetupPage::open(Over o, const std::string& title, std::vector<std::string> items, int focus, int lead, int64_t now)
{
    over_ = o;
    next_ = Over::None;
    closing_ = false;
    over_at_ = now;
    lead_ = lead;
    title_ = title;
    menu_items_ = std::move(items);
    menu_.open(o == Over::Sheet ? Menu::Sheet : Menu::Dialog, title, menu_items_, now, false, lead ? 0 : -1, false, lead);
    menu_.list().set_focus(lead + focus, 0, now, false);
    down_ = false;
    dirty_ = true;
}

void SetupPage::close(int64_t now)
{
    if (over_ == Over::None || closing_)
        return;
    closing_ = true;
    over_at_ = now;
    dirty_ = true;
}

int SetupPage::duration() const
{
    if (over_ == Over::Sheet)
        return ms(tok::motion_sheet);
    return ms(closing_ ? tok::motion_dialogHide : tok::motion_dialog);
}

bool SetupPage::moving(int64_t now) const { return over_ != Over::None && now - over_at_ < duration(); }

SetupPage::Act SetupPage::accept(int item, int64_t now)
{
    Over o = over_;
    if (o == Over::Sheet) {
        if (item >= 0 && item < (int)values_.size())
            pick_ = item;
        close(now);
        return Act::None;
    }
    if (o == Over::Confirm || o == Over::Skip) {
        close(now);
        return item != 0 ? Act::None : o == Over::Confirm ? Act::Start : Act::Skip;
    }
    if (o == Over::Error)
        return item == 0 ? Act::PowerOff : item == 1 ? Act::Fastboot : Act::None;
    if ((o == Over::Choice && item == 1) || (o == Over::Android && item == 1)) {
        close(now);
        next_ = o == Over::Choice ? Over::Android : Over::Choice;
        return Act::None;
    }
    if (o == Over::Choice)
        return item == 0 ? Act::Format : item == 2 ? Act::Fastboot : item == 3 ? Act::PowerOff : Act::None;
    if (o == Over::Android)
        return item == 0 ? Act::Android : Act::None;
    return Act::None;
}

SetupPage::Act SetupPage::activate(int row, int64_t now)
{
    if (form_ == Form::Hold) {
        if (row == 1)
            open_skip(now);
        return row == 2 ? Act::PowerOff : Act::None;
    }
    if (row == 0 && !values_.empty())
        open_sheet(now);
    else if (row == 1)
        open_confirm(now);
    else if (row == 2)
        return Act::PowerOff;
    return Act::None;
}

void SetupPage::move_row(int to, int64_t now)
{
    if (to < 0 || to >= kRowCount || to == focus_)
        return;
    prev_focus_ = focus_;
    focus_ = to;
    mix_.run(now, 0, kOne, ms(tok::motion_focusAlpha), Curve::Linear);
    bar_y_.retarget(now, fx_mul(sz().settingsPitch, fx_int(focus_)), ms(tok::motion_focusCursor), Curve::Sine);
    dirty_ = true;
}

int SetupPage::row_hit(fx x, fx y) const
{
    if (x < tok::hubEdge - tok::focus_barOffset || x >= canvas_w() - tok::hubEdge || y < tok::contentTop)
        return -1;
    int r = (int)((y - tok::contentTop) / sz().settingsPitch);
    return r < kRowCount ? r : -1;
}

SetupPage::Act SetupPage::event(const Event& e, int64_t now)
{
    if (form_ == Form::Working || moving(now)) {
        down_ = false;
        return Act::None;
    }
    if (over_ != Over::None && closing_)
        over_ = Over::None;
    if (over_ == Over::None && next_ != Over::None) {
        open_next(now);
        down_ = false;
        return Act::None;
    }
    bool up = e.kind == Ev::Prev || e.kind == Ev::VolUp || e.kind == Ev::KnobCcw;
    bool down = e.kind == Ev::Next || e.kind == Ev::VolDown || e.kind == Ev::KnobCw;
    bool select = e.kind == Ev::Play || e.kind == Ev::KnobSelect;
    if (e.kind == Ev::TouchDown) {
        down_ = true;
        down_x_ = e.x;
        down_y_ = e.y;
        if (over_ == Over::None && rows() && row_hit(e.x, e.y) >= 0)
            move_row(row_hit(e.x, e.y), now);
        return Act::None;
    }
    bool tap = e.kind == Ev::TouchUp && down_ && touch_tap(down_x_, down_y_, e.x, e.y);
    if (e.kind == Ev::TouchUp)
        down_ = false;
    if (over_ != Over::None) {
        if (up || down) {
            if (menu_.step(up ? -1 : 1, now))
                dirty_ = true;
            return Act::None;
        }
        bool keep = over_ == Over::Error || over_ == Over::Choice || over_ == Over::Android;
        if (e.kind == Ev::PowerTap && !keep) {
            close(now);
            return Act::None;
        }
        if (select)
            return accept(menu_.focus() - lead_, now);
        if (!tap)
            return Act::None;
        int i = menu_.hit(down_y_);
        if (i >= 0) {
            menu_.list().set_focus(i, 0, now, false);
            return accept(i - lead_, now);
        }
        bool scrim = menu_.form() == Menu::Dialog ? !menu_.title_hit(down_x_, down_y_)
                                                  : down_y_ < fx_div(fx_int(kPortraitH - menu_.panel_h()), ppu());
        if (scrim && !keep)
            close(now);
        return Act::None;
    }
    if (!rows())
        return Act::None;
    if (up || down) {
        move_row(focus_ + (up ? -1 : 1), now);
        return Act::None;
    }
    if (select)
        return activate(focus_, now);
    if (tap) {
        int r = row_hit(down_x_, down_y_);
        if (r >= 0)
            return activate(r, now);
    }
    return Act::None;
}

void SetupPage::draw_page(Canvas& c, int64_t now, bool hide_focus)
{
    c.set_clip(kScreen);
    c.vgradient(kScreen, tok::color_bg, accent(), alpha256(tok::pageSurface_alphaTop), 0, 0, kPortraitH);
    Rect band{0, 0, kPortraitW, px(tok::headerBand)};
    c.set_clip(band);
    fonts_.draw(c, role::hubHeader.style(), "setup", to64(tok::hubEdge), px(tok::headerXHeightBottom), kWhite,
                alpha256(role::hubHeader.alpha));
    c.set_clip(kScreen);
    if (!line_.empty())
        fonts_.draw(c, role::listCount.style(), line_.c_str(), to64(tok::hubEdge), px(tok::queueCountBaseline), kWhite,
                    alpha256(role::listCount.alpha));
    if (!rows())
        return;
    if (!hide_focus)
        draw_focus_bar(c, px(tok::contentTop + bar_y_.at(now)), sz().settingsPitch);
    fx m = mix_.at(now);
    for (int i = 0; i < kRowCount; i++) {
        fx f = i == focus_ ? m : i == prev_focus_ ? kOne - m : 0;
        int top = px(tok::contentTop + fx_mul(sz().settingsPitch, fx_int(i)));
        bool held = form_ == Form::Hold;
        std::string v = i != 0 ? "" : held ? held_ : pick_ < (int)values_.size() ? values_[(size_t)pick_] : "";
        std::vector<std::string> words = i != 0 ? std::vector<std::string>{}
                                         : held  ? std::vector<std::string>{"waiting", "100%"}
                                                 : values_;
        draw_settings_row(c, fonts_, sz().settingsItem, held ? kHoldRows[i] : kRows[i], v, top, f, words);
    }
}

void SetupPage::compose(int64_t now, const Surface& dst)
{
    int64_t e = now - over_at_;
    int dur = duration();
    fx t = progress(e, dur);
    if (over_ == Over::Sheet) {
        fx k = curve(Curve::Decel, t);
        fx p = closing_ ? kOne - k : k;
        scrim(page_.surface(), dst, tok::color_bg, alpha256(fx_mul(p, tok::motion_sheetScrim)));
        int h = menu_.panel_h();
        int dy = fx_round(fx_mul(kOne - p, fx_int(h)));
        blend_shifted(layer_.surface(), dst, {0, kPortraitH - h, kPortraitW, kPortraitH}, dy, alpha256(p));
        return;
    }
    fx pop = curve(Curve::Pop, t);
    fx o = closing_ ? kOne - pop : pop;
    fx s = closing_ ? kOne : fx_lerp(tok::motion_dialogScale, kOne, curve(Curve::BezierPop, t));
    scrim(page_.surface(), dst, tok::color_bg, alpha256(fx_mul(o, tok::motion_dialogScrim)));
    coverage_scaled(layer_.surface(), dst, bounds_, s, kPortraitW / 2, kPortraitH / 2, kWhite, alpha256(o));
}

void SetupPage::frame(int64_t now, Presenter& p)
{
    fonts_.begin_frame(-1);
    if (over_ != Over::None && closing_ && !moving(now))
        over_ = Over::None;
    if (over_ == Over::None && next_ != Over::None)
        open_next(now);
    Surface dst = p.draw_target();
    Canvas c(dst);
    if (over_ == Over::None) {
        draw_page(c, now, false);
    } else {
        Canvas pc(page_.surface());
        draw_page(pc, now, true);
        Canvas lc(layer_.surface());
        lc.set_clip(kScreen);
        lc.fill(kScreen, tok::color_black);
        bounds_ = menu_.render(lc, fonts_, now);
        compose(now, dst);
    }
    c.set_clip(kScreen);
    toast_.draw(c, fonts_, now);
    p.present(kScreen);
    dirty_ = false;
}

bool SetupPage::animating(int64_t now) const
{
    return dirty_ || moving(now) || next_ != Over::None ||
           (over_ != Over::None && (closing_ || menu_.animating(now))) || toast_.moving(now) || !bar_y_.done(now) ||
           !mix_.done(now);
}

int64_t SetupPage::wake_at(int64_t now) const { return toast_.wake_at(now); }

}
