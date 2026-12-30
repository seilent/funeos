#include "setuppage.h"

#include <algorithm>

#include "../board/board.h"
#include "../core/curves.h"
#include "../core/gesture.h"
#include "../gfx/compose.h"
#include "accent.h"
#include "app.h"
#include "roles.h"
#include "rows.h"
#include "size.h"
#include "switchwords.h"

namespace fd {

namespace {

int to64(fx u) { return (to_px(u) + 512) >> 10; }
constexpr int ms(fx t) { return t >> kFxBits; }
fx progress(int64_t e, int dur) { return (fx)std::clamp<int64_t>(dur > 0 ? e * kOne / dur : kOne, 0, kOne); }

const char* const kRows[] = {"internal storage", "set up storage", "power off"};
constexpr int kRowCount = 3;
constexpr const char* kEraseData = "erase fune data and music?";

}

void SetupPage::choose(std::vector<std::string> values, std::vector<std::string> items, int pick)
{
    form_ = Form::Choose;
    values_ = std::move(values);
    items_ = std::move(items);
    pick_ = std::clamp(pick, 0, std::max(0, (int)values_.size() - 1));
    line_ = "internal storage for fune";
    focus_ = 0;
    down_ = false;
    next_ = Over::None;
    prev_focus_ = -1;
    mix_.set(kOne);
    over_ = Over::None;
    dirty_ = page_dirty_ = true;
    lay();
}

void SetupPage::working(const std::string& line)
{
    form_ = Form::Working;
    line_ = word_ = line;
    since_ = -1;
    secs_ = 0;
    over_ = next_ = Over::None;
    toast_.hide();
    dirty_ = page_dirty_ = true;
    lay();
}

void SetupPage::count(int64_t now)
{
    if (form_ != Form::Working)
        return;
    if (since_ < 0)
        since_ = now;
    int64_t s = std::max<int64_t>(0, now - since_) / 1000;
    if (s == secs_)
        return;
    secs_ = s;
    line_ = word_ + " " + std::to_string(s) + " s";
    dirty_ = page_dirty_ = true;
    lay();
}

void SetupPage::error(const std::string& why, int64_t now)
{
    form_ = Form::Blank;
    line_.clear();
    page_dirty_ = true;
    lay();
    if constexpr (board::kSetupForm == board::SetupForm::Format) {
        why_ = why;
        open(Over::Error, "storage check failed", {why, "format", "power off"}, 1, 1, now);
    } else {
        open(Over::Error, "storage check failed", {why, "power off", "reboot to fastboot"}, 0, 1, now);
    }
}

void SetupPage::choice(const std::string& why, int64_t now)
{
    why_ = why;
    form_ = Form::Blank;
    line_.clear();
    page_dirty_ = true;
    lay();
    std::vector<std::string> items = {"erase and format", "boot android", "reboot to fastboot", "power off"};
    if (!why_.empty())
        items.insert(items.begin(), why_);
    open(Over::Choice, why_.empty() ? kEraseData : "storage check failed", items, 3, why_.empty() ? 0 : 1, now);
}

void SetupPage::open_sheet(int64_t now)
{
    open(Over::Sheet, kRows[0], items_, pick_, 0, now);
    menu_.value(pick_, pick_, false, now);
}

void SetupPage::open_confirm(int64_t now)
{
    if constexpr (board::kSetupForm == board::SetupForm::Format)
        open(Over::Confirm, "erase internal storage?", {kYes, kNo}, 1, 0, now);
    else
        open(Over::Confirm, "erase android data?", {kYes, kNo}, 1, 0, now);
}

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
        open(Over::Android, kSwitchAndroid, {kYes, kNo}, 1, 0, now);
    else if (n == Over::Choice)
        choice(why_, now);
    else if (n == Over::Erase)
        open(Over::Erase, kEraseData, {kYes, kNo}, 1, 0, now);
    if constexpr (board::kSetupForm == board::SetupForm::Format) {
        if (n == Over::Confirm)
            open_confirm(now);
        else if (n == Over::Error)
            error(why_, now);
    }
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
    dirty_ = panel_dirty_ = true;
}

void SetupPage::close(int64_t now)
{
    if (over_ == Over::None || closing_)
        return;
    closing_ = true;
    over_at_ = now;
    dirty_ = true;
    if constexpr (board::kSetupForm == board::SetupForm::Format)
        if (over_ == Over::Confirm)
            next_ = Over::Error;
}

int SetupPage::duration() const
{
    if (over_ == Over::Sheet)
        return closing_ ? sheet_out_ms() : sheet_in_ms();
    return ms(closing_ ? tok::motion_dialogHide : tok::motion_dialog);
}

bool SetupPage::moving(int64_t now) const { return over_ != Over::None && now - over_at_ < duration(); }

SetupPage::Act SetupPage::accept(int item, int64_t now)
{
    Over o = over_;
    if (o == Over::Sheet) {
        if (item >= 0 && item < (int)values_.size()) {
            pick_ = item;
            page_dirty_ = true;
            lay();
        }
        close(now);
        return Act::None;
    }
    if (o == Over::Confirm) {
        close(now);
        if constexpr (board::kSetupForm == board::SetupForm::Format)
            return item != 0 ? Act::None : Act::Format;
        return item != 0 ? Act::None : Act::Start;
    }
    if (o == Over::Error) {
        if constexpr (board::kSetupForm == board::SetupForm::Format) {
            if (item == 0) {
                close(now);
                next_ = Over::Confirm;
                return Act::None;
            }
            return item == 1 ? Act::PowerOff : Act::None;
        }
        return item == 0 ? Act::PowerOff : item == 1 ? Act::Fastboot : Act::None;
    }
    if ((o == Over::Choice && item == 1) || (o == Over::Android && item == 1)) {
        close(now);
        next_ = o == Over::Choice ? Over::Android : Over::Choice;
        return Act::None;
    }
    if ((o == Over::Choice && item == 0 && !why_.empty()) || (o == Over::Erase && item == 1)) {
        close(now);
        next_ = o == Over::Choice ? Over::Erase : Over::Choice;
        return Act::None;
    }
    if (o == Over::Choice)
        return item == 0 ? Act::Format : item == 2 ? Act::Fastboot : item == 3 ? Act::PowerOff : Act::None;
    if (o == Over::Erase)
        return item == 0 ? Act::Format : Act::None;
    if (o == Over::Android)
        return item == 0 ? Act::Android : Act::None;
    return Act::None;
}

SetupPage::Act SetupPage::activate(int row, int64_t now)
{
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
    dirty_ = page_dirty_ = true;
}

int SetupPage::row_hit(fx x, fx y) const
{
    fx t = y - tok::contentTop - extra_;
    if (x >= canvas_w() - tok::hubEdge || t < 0)
        return -1;
    for (int i = 0; i < kRowCount && i + 1 < (int)tops_.size(); i++)
        if (t < tops_[(size_t)i + 1])
            return i;
    return -1;
}

int SetupPage::row_top(int i) const
{
    return px(tok::contentTop + extra_ + tops_[(size_t)std::clamp(i, 0, (int)tops_.size() - 1)]);
}

void SetupPage::lay()
{
    laid_ready_ = fonts_.faces_ready();
    TextStyle ts = role::listCount.style();
    int room64 = to64(canvas_w() - tok::hubEdge) - to64(tok::hubEdge);
    wrap_block(fonts_, ts, line_, room64, {1, (size_t)(tok::textLines >> kFxBits)}, line_b_);
    int n = (int)line_b_.lines.size(), box = fonts_.ascent(ts.px) + fonts_.descent(ts.px);
    extra_ = n > 2 ? fx_div(fx_int((n - 2) * box), ppu()) : 0;
    heights_.assign(kRowCount, 0);
    row_lines_.assign(kRowCount, SettingsLines{});
    for (int i = 0; i < kRowCount; i++) {
        std::vector<std::string> words = i != 0 ? std::vector<std::string>{} : values_;
        std::string v = i != 0 ? "" : pick_ < (int)values_.size() ? values_[(size_t)pick_] : "";
        heights_[(size_t)i] = settings_row_h(fonts_, sz().settingsItem, kRows[i], v, words, false,
                                             (size_t)(tok::textLines >> kFxBits), &row_lines_[(size_t)i]);
    }
    settings_tops(heights_, tops_);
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
                dirty_ = panel_dirty_ = true;
            return Act::None;
        }
        bool keep = over_ == Over::Error || over_ == Over::Choice || over_ == Over::Erase ||
                    over_ == Over::Android;
        if (e.kind == Ev::PowerTap && !keep) {
            close(now);
            return Act::None;
        }
        if (select) {
            if (menu_.reveal_focus()) {
                dirty_ = panel_dirty_ = true;
                return Act::None;
            }
            return accept(menu_.focus() - lead_, now);
        }
        if (!tap)
            return Act::None;
        int i = menu_.hit(down_y_);
        if (i >= 0) {
            if (menu_.bring(i, now))
                return Act::None;
            menu_.list().set_focus(i, 0, now, false);
            panel_dirty_ = true;
            return accept(i - lead_, now);
        }
        bool scrim = menu_.form() == Menu::Dialog ? !menu_.title_hit(down_x_, down_y_) && !menu_.lead_hit(down_y_)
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

void SetupPage::draw_page(Canvas& c, int64_t now)
{
    c.set_clip(kScreen);
    page_ground(c, kScreen, ui_scheme());
    Rect band{0, 0, kPortraitW, px(tok::headerBand)};
    c.set_clip(band);
    fonts_.draw(c, role::hubHeader.style(), "setup", to64(tok::hubEdge), px(tok::headerXHeightBottom), kWhite,
                alpha256(role::hubHeader.alpha));
    c.set_clip(kScreen);
    if (!line_.empty()) {
        TextStyle ts = role::listCount.style();
        Rect clip{0, 0, px(canvas_w() - tok::hubEdge), kPortraitH};
        draw_block(c, fonts_, ts, line_, line_b_, to64(tok::hubEdge), px(tok::queueCountBaseline),
                   fonts_.ascent(ts.px) + fonts_.descent(ts.px), clip, false, kWhite,
                   alpha256(role::listCount.alpha));
    }
    if (!rows())
        return;
    fx m = mix_.at(now);
    for (int i = 0; i < kRowCount && i < (int)heights_.size(); i++) {
        fx f = i == focus_ ? m : i == prev_focus_ ? kOne - m : 0;
        std::string v = i != 0 ? "" : pick_ < (int)values_.size() ? values_[(size_t)pick_] : "";
        std::vector<std::string> words = i != 0 ? std::vector<std::string>{} : values_;
        draw_settings_row(c, fonts_, sz().settingsItem, kRows[i], v, row_top(i), f, words, false, nullptr, 0, false,
                          false, heights_[(size_t)i], (size_t)(tok::textLines >> kFxBits), &row_lines_[(size_t)i]);
    }
}

void SetupPage::ops(int64_t now, Frame& f)
{
    MenuLook look;
    look.frame = "setup";
    look.ground = palette(ui_scheme()).bg;
    look.over = (int)over_;
    int64_t e = now - over_at_;
    if (over_ == Over::Sheet) {
        SheetLook l = closing_ ? sheet_out(e) : sheet_in(e);
        int h = menu_.panel_h();
        int dy = fx_round(fx_mul(kOne - l.rise, fx_int(h)));
        look.kind = MenuLook::Kind::Sheet;
        look.scrim_rgb = look.ground;
        look.scrim_a = alpha256(fx_mul(l.scrim, tok::motion_sheetScrim));
        look.panel_src = Rect{0, kPortraitH - h, kPortraitW, kPortraitH};
        look.panel_xf = Xform::at(0, fx_int(dy));
        look.panel_a = alpha256(l.alpha);
    } else if (over_ != Over::None) {
        fx t = progress(e, duration());
        fx pop = curve(Curve::Pop, t);
        fx o = closing_ ? kOne - pop : pop;
        fx s = closing_ ? kOne : fx_lerp(tok::motion_dialogScale, kOne, curve(Curve::BezierPop, t));
        fx cx = fx_int(kPortraitW / 2) + kHalf, cy = fx_int(kPortraitH / 2) + kHalf;
        Xform xf = Xform::at(cx - fx_mul(s, cx), cy - fx_mul(s, cy));
        xf.scale = s;
        look.kind = MenuLook::Kind::Dialog;
        look.scrim_rgb = palette(dark_scheme()).bg;
        look.scrim_a = alpha256(fx_mul(o, tok::motion_dialogScrim));
        look.panel_src = mf_.bounds;
        look.panel_xf = xf;
        look.panel_a = alpha256(o);
    }
    mf_.ops(f, look);
}

Shown SetupPage::frame(int64_t now, Frame& f, Backend& b, Presenter& p, FrameHooks& h, uint64_t seq)
{
    fonts_.begin_frame(-1);
    if (fonts_.faces_ready() != laid_ready_) {
        lay();
        dirty_ = page_dirty_ = true;
    }
    if (over_ != Over::None && closing_ && !moving(now))
        over_ = Over::None;
    if (over_ == Over::None && next_ != Over::None)
        open_next(now);
    bool fade = !mix_.done(now);
    if (page_dirty_ || fade || faded_) {
        Canvas sc(mf_.scratch.surface());
        draw_page(sc, now);
        mf_.take_page();
    }
    page_dirty_ = false;
    faded_ = fade;
    bool slid = over_ != Over::None && menu_.advance(now);
    if (over_ != Over::None &&
        (panel_dirty_ || slid || menu_.animating(now) || menu_.thumb_fade().fading(now))) {
        Canvas sc(mf_.scratch.surface());
        sc.set_clip(kScreen);
        sc.fill(kScreen, tok::color_black);
        mf_.bounds = menu_.render(sc, fonts_, now).unite(menu_.thumb_rect());
        mf_.take_panel();
        panel_dirty_ = false;
    }
    mf_.toast_step(now);
    ops(now, f);
    dirty_ = false;
    ShowOpts o;
    o.commit = true;
    o.seq = seq;
    Shown s = b.show(f, mf_.sources(), p, now, h, o);
    if (s == Shown::Cpu)
        p.present(f.damage.empty() ? kScreen : f.damage);
    return s;
}

bool SetupPage::animating(int64_t now) const
{
    return dirty_ || faded_ || moving(now) || next_ != Over::None ||
           (over_ != Over::None &&
            (closing_ || menu_.gliding() || menu_.animating(now) || menu_.thumb_fade().fading(now))) ||
           toast_.moving(now) || !mix_.done(now);
}

int64_t SetupPage::wake_at(int64_t now) const
{
    int64_t t = toast_.wake_at(now), m = over_ != Over::None ? menu_.thumb_fade().wake_at(now) : -1;
    return t < 0 ? m : m < 0 ? t : std::min(t, m);
}

}
