#include "recoverypage.h"

#include <algorithm>
#include <cstdio>

#include "../core/curves.h"
#include "../core/gesture.h"
#include "../gfx/compose.h"
#include "../lib/util.h"
#include "accent.h"
#include "roles.h"
#include "rows.h"
#include "size.h"

namespace fd {

namespace {

int to64(fx u) { return (to_px(u) + 512) >> 10; }
constexpr int ms(fx t) { return t >> kFxBits; }
fx progress(int64_t e, int dur) { return (fx)std::clamp<int64_t>(dur > 0 ? e * kOne / dur : kOne, 0, kOne); }

const char* const kRowTitles[RecoveryPage::kRows] = {"boot funeos", "boot android", "reboot to fastboot", "power off"};

}

void RecoveryPage::menu(const std::string& line, int confirm_row)
{
    form_ = Form::Menu;
    line_ = line;
    title_ = "recovery";
    info_.clear();
    confirm_row_ = confirm_row;
    focus_ = 0;
    prev_focus_ = -1;
    bar_y_.set(0);
    mix_.set(kOne);
    over_ = false;
    dirty_ = true;
}

void RecoveryPage::working(const std::string& line)
{
    form_ = Form::Working;
    line_ = line;
    title_ = "recovery";
    info_.clear();
    over_ = false;
    toast_.hide();
    dirty_ = true;
}

void RecoveryPage::status_page(const std::string& title, const std::string& line,
                               const std::vector<std::pair<std::string, std::string>>& rows)
{
    working(line);
    title_ = title;
    info_ = rows;
}

void RecoveryPage::open_confirm(int64_t now)
{
    over_ = true;
    closing_ = false;
    over_at_ = now;
    bool funeos = confirm_row_ == 0;
    items_ = {funeos ? "boot funeos" : "boot android", "cancel"};
    menu_.open(Menu::Dialog, funeos ? "funeos becomes default" : "android becomes default", items_, now, false, -1,
               false, 0);
    menu_.list().set_focus(1, 0, now, false);
    down_ = false;
    dirty_ = true;
}

void RecoveryPage::toast(const std::string& line, const std::string& sub, int64_t now)
{
    close(now);
    toast_.show(now, line, sub);
    dirty_ = true;
}

void RecoveryPage::close(int64_t now)
{
    if (!over_ || closing_)
        return;
    closing_ = true;
    over_at_ = now;
    dirty_ = true;
}

int RecoveryPage::duration() const { return ms(closing_ ? tok::motion_dialogHide : tok::motion_dialog); }

bool RecoveryPage::moving(int64_t now) const { return over_ && now - over_at_ < duration(); }

RecoveryPage::Act RecoveryPage::activate(int row, int64_t now)
{
    if ((row == 0 || row == 1) && row == confirm_row_)
        open_confirm(now);
    else if (row == 0)
        return Act::Funeos;
    else if (row == 1)
        return Act::Android;
    else if (row == 2)
        return Act::Fastboot;
    else if (row == 3)
        return Act::PowerOff;
    return Act::None;
}

void RecoveryPage::move_row(int to, int64_t now)
{
    if (to < 0 || to >= kRows || to == focus_)
        return;
    prev_focus_ = focus_;
    focus_ = to;
    mix_.run(now, 0, kOne, ms(tok::motion_focusAlpha), Curve::Linear);
    bar_y_.retarget(now, fx_mul(sz().settingsPitch, fx_int(focus_)), ms(tok::motion_focusCursor), Curve::Sine);
    dirty_ = true;
}

int RecoveryPage::row_hit(fx x, fx y) const
{
    if (x < tok::hubEdge - tok::focus_barOffset || x >= canvas_w() - tok::hubEdge || y < tok::contentTop)
        return -1;
    int r = (int)((y - tok::contentTop) / sz().settingsPitch);
    return r < kRows ? r : -1;
}

RecoveryPage::Act RecoveryPage::event(const Event& e, int64_t now)
{
    if (form_ == Form::Working || moving(now)) {
        down_ = false;
        return Act::None;
    }
    if (over_ && closing_)
        over_ = false;
    bool up = e.kind == Ev::Prev || e.kind == Ev::VolUp || e.kind == Ev::KnobCcw;
    bool down = e.kind == Ev::Next || e.kind == Ev::VolDown || e.kind == Ev::KnobCw;
    bool select = e.kind == Ev::PowerTap || e.kind == Ev::KnobSelect;
    if (e.kind == Ev::TouchDown) {
        down_ = true;
        down_x_ = e.x;
        down_y_ = e.y;
        if (!over_ && row_hit(e.x, e.y) >= 0)
            move_row(row_hit(e.x, e.y), now);
        return Act::None;
    }
    bool tap = e.kind == Ev::TouchUp && down_ && touch_tap(down_x_, down_y_, e.x, e.y);
    if (e.kind == Ev::TouchUp)
        down_ = false;
    if (over_) {
        if (up || down) {
            if (menu_.step(up ? -1 : 1, now))
                dirty_ = true;
            return Act::None;
        }
        int item = -1;
        if (select) {
            item = menu_.focus();
        } else if (tap) {
            item = menu_.hit(down_y_);
            if (item < 0 && !menu_.title_hit(down_x_, down_y_))
                close(now);
        }
        if (item == 0)
            return confirm_row_ == 0 ? Act::Funeos : Act::Android;
        if (item == 1)
            close(now);
        return Act::None;
    }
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

void RecoveryPage::draw_page(Canvas& c, int64_t now, bool hide_focus)
{
    c.set_clip(kScreen);
    c.vgradient(kScreen, tok::color_bg, accent(), alpha256(tok::pageSurface_alphaTop), 0, 0, kPortraitH);
    Rect band{0, 0, kPortraitW, px(tok::headerBand)};
    c.set_clip(band);
    fonts_.draw(c, role::hubHeader.style(), title_.c_str(), to64(tok::hubEdge), px(tok::headerXHeightBottom), kWhite,
                alpha256(role::hubHeader.alpha));
    c.set_clip(kScreen);
    if (!line_.empty())
        fonts_.draw(c, role::listCount.style(), line_.c_str(), to64(tok::hubEdge), px(tok::queueCountBaseline), kWhite,
                    alpha256(role::listCount.alpha));
    if (form_ != Form::Menu) {
        for (size_t i = 0; i < info_.size(); i++)
            draw_settings_row(c, fonts_, sz().settingsItem, info_[i].first, info_[i].second,
                              px(tok::contentTop + fx_mul(sz().settingsPitch, fx_int((int)i))), 0, {});
        return;
    }
    if (!hide_focus)
        draw_focus_bar(c, px(tok::contentTop + bar_y_.at(now)), sz().settingsPitch);
    fx m = mix_.at(now);
    for (int i = 0; i < kRows; i++) {
        fx f = i == focus_ ? m : i == prev_focus_ ? kOne - m : 0;
        int top = px(tok::contentTop + fx_mul(sz().settingsPitch, fx_int(i)));
        draw_settings_row(c, fonts_, sz().settingsItem, kRowTitles[i], "", top, f, {});
    }
}

void RecoveryPage::frame(int64_t now, Presenter& p)
{
    fonts_.begin_frame(-1);
    if (over_ && closing_ && !moving(now))
        over_ = false;
    Surface dst = p.draw_target();
    Canvas c(dst);
    if (!over_) {
        draw_page(c, now, false);
    } else {
        Canvas pc(page_.surface());
        draw_page(pc, now, true);
        Canvas lc(layer_.surface());
        lc.set_clip(kScreen);
        lc.fill(kScreen, tok::color_black);
        bounds_ = menu_.render(lc, fonts_, now);
        fx t = progress(now - over_at_, duration());
        fx pop = curve(Curve::Pop, t);
        fx o = closing_ ? kOne - pop : pop;
        fx s = closing_ ? kOne : fx_lerp(tok::motion_dialogScale, kOne, curve(Curve::BezierPop, t));
        scrim(page_.surface(), dst, tok::color_bg, alpha256(fx_mul(o, tok::motion_dialogScrim)));
        coverage_scaled(layer_.surface(), dst, bounds_, s, kPortraitW / 2, kPortraitH / 2, kWhite, alpha256(o));
    }
    c.set_clip(kScreen);
    toast_.draw(c, fonts_, now);
    p.present(kScreen);
    dirty_ = false;
}

bool RecoveryPage::animating(int64_t now) const
{
    return dirty_ || moving(now) || (over_ && (closing_ || menu_.animating(now))) || toast_.moving(now) ||
           !bar_y_.done(now) || !mix_.done(now);
}

int64_t RecoveryPage::wake_at(int64_t now) const { return toast_.wake_at(now); }

void RecoveryRun::act(RecoveryPage::Act a, int64_t now)
{
    if (done_ || a == RecoveryPage::Act::None)
        return;
    if (a == RecoveryPage::Act::PowerOff) {
        done_ = "funeos.poweroff";
        return;
    }
    BootTarget t = a == RecoveryPage::Act::Funeos    ? BootTarget::Funeos
                   : a == RecoveryPage::Act::Android ? BootTarget::Android
                                                     : BootTarget::Fastboot;
    std::string why = write_(t);
    if (why.empty()) {
        page_.working("restarting");
        done_ = "funeos.reboot";
    } else {
        page_.toast(std::string(boot_target_name(t)) + " failed", why, now);
    }
}

bool RecoveryRun::finish(int64_t now)
{
    if (!done_ || page_.animating(now))
        return false;
    if (!write_atomic(run_ + "/" + done_, "", 0))
        fprintf(stderr, "funeos: recovery %s/%s not written\n", run_.c_str(), done_);
    return true;
}

}
