#include "recoverypage.h"

#include <algorithm>

#include "../core/curves.h"
#include "../core/gesture.h"
#include "../gfx/wrap.h"
#include "accent.h"
#include "palette.h"
#include "rescuerows.h"
#include "roles.h"
#include "rows.h"
#include "size.h"
#include "switchwords.h"

namespace fd {

namespace {

int to64(fx u) { return (to_px(u) + 512) >> 10; }
constexpr int ms(fx t) { return t >> kFxBits; }
fx progress(int64_t e, int dur) { return (fx)std::clamp<int64_t>(dur > 0 ? e * kOne / dur : kOne, 0, kOne); }

}

void RecoveryPage::menu(const std::string& line, const std::string& confirm, bool player, bool own,
                        const std::string& focus, int part)
{
    std::vector<Row> all = recovery_rows(confirm, player, own);
    RescueList l = rescue_top(*this, all, part, line);
    auto has = [&focus](const Row& r) { return focus == r.id; };
    int k = std::max(0, part);
    for (int i = 0; part < 0 && i < l.pages; i++) {
        RescueList x = rescue_top(*this, all, i, line);
        if (std::any_of(x.rows.begin(), x.rows.end(), has)) {
            l = std::move(x);
            k = i;
            break;
        }
    }
    const std::vector<Row>& rows = l.rows;
    int at = 0;
    for (int i = 0; i < (int)rows.size(); i++)
        at = has(rows[(size_t)i]) ? i : at;
    menu(line, rows, at);
    part_ = k % l.pages;
}

void RecoveryPage::menu(const std::string& title, const std::string& line, const std::vector<Row>& rows, int focus)
{
    menu(line, rows, focus);
    title_ = title;
}

void RecoveryPage::open_values(const std::string& title, const std::vector<std::string>& items, int mark, bool wrap,
                               int64_t now)
{
    over_ = true;
    closing_ = false;
    over_at_ = now;
    over_kind_ = Over::Values;
    ask_next_ = false;
    picked_ = -1;
    items_ = items;
    menu_.open(Menu::Sheet, title, items_, now);
    menu_.set_frame(0, kPortraitH);
    menu_.value(mark, mark, wrap, now);
    down_ = false;
    dirty_ = true;
}

void RecoveryPage::open_list(const std::string& title, const std::vector<std::string>& items, int focus, int64_t now)
{
    if (over_ && closing_) {
        list_next_ = true;
        next_title_ = title;
        next_items_ = items;
        next_focus_ = focus;
        return;
    }
    list_next_ = false;
    over_ = true;
    closing_ = false;
    over_at_ = now;
    over_kind_ = Over::List;
    ask_next_ = false;
    picked_ = -1;
    items_ = items;
    menu_.open(Menu::Dialog, title, items_, now, false, -1, false, 0);
    menu_.list().set_focus(focus, 0, now, false);
    down_ = false;
    dirty_ = true;
}

void RecoveryPage::menu(const std::string& line, const std::vector<Row>& rows, int focus)
{
    form_ = Form::Menu;
    line_ = line;
    split_ = false;
    title_ = "recovery";
    info_.clear();
    rows_ = rows;
    focus_ = std::clamp(focus, 0, std::max(0, (int)rows_.size() - 1));
    prev_focus_ = -1;
    mix_.set(kOne);
    over_ = false;
    ask_next_ = list_next_ = false;
    dirty_ = true;
    lay();
}

void RecoveryPage::set_row(int row, const std::string& value, std::vector<std::string> asks)
{
    if (row < 0 || row >= (int)rows_.size() || (rows_[(size_t)row].value == value && rows_[(size_t)row].asks == asks))
        return;
    rows_[(size_t)row].value = value;
    rows_[(size_t)row].asks = std::move(asks);
    dirty_ = true;
    lay();
}

void RecoveryPage::working(const std::string& line)
{
    form_ = Form::Working;
    line_ = line;
    split_ = false;
    title_ = "recovery";
    info_.clear();
    over_ = list_next_ = false;
    toast_.hide();
    dirty_ = true;
    lay();
}

void RecoveryPage::status_page(const std::string& title, const std::string& line,
                               const std::vector<std::pair<std::string, std::string>>& rows)
{
    working(line);
    title_ = title;
    info_ = rows;
    lay();
}

void RecoveryPage::split_line(bool on)
{
    if (on == split_)
        return;
    split_ = on;
    dirty_ = true;
    lay();
}

int RecoveryPage::row_h(const Row& r) const
{
    return settings_row_h(fonts_, sz().settingsItem, r.title, r.value, r.words);
}

int RecoveryPage::lay_line(const std::string& line, bool split, TextBlock* b) const
{
    TextStyle ts = role::listCount.style();
    int room64 = to64(canvas_w() - tok::hubEdge) - to64(tok::hubEdge), n = 0;
    size_t most = (size_t)(tok::textLines >> kFxBits), nl = line.find_first_of("\n\v");
    bool hint = nl != std::string::npos && line[nl] == '\v';
    std::string_view s = line;
    for (int k = 0; k < 2; k++) {
        b[k].lines.clear();
        b[k].width64.clear();
        b[k].runs.clear();
        b[k].complete = true;
        if (line.empty() || (k && nl == std::string::npos) || (k && hint && b[0].lines.size() > 1))
            continue;
        std::string_view part = nl == std::string::npos ? s : k ? s.substr(nl + 1) : s.substr(0, nl);
        WrapSpec w{1, hint ? (k ? (size_t)1 : (size_t)2) : most};
        if (split && nl == std::string::npos)
            w = WrapSpec{1, most, Break::Even, room64, false, true, false, true, false};
        wrap_block(fonts_, ts, part, room64, w, b[k]);
        n += (int)b[k].lines.size();
    }
    return n;
}

int RecoveryPage::line_room(const std::string& line, bool split) const
{
    TextBlock b[2];
    int n = lay_line(line, split, b);
    TextStyle ts = role::listCount.style();
    int box = fonts_.ascent(ts.px) + fonts_.descent(ts.px);
    return px(canvas_h() - tok::contentTop) - std::max(0, n - 2) * box;
}

void RecoveryPage::lay()
{
    laid_ready_ = fonts_.faces_ready();
    int n = lay_line(line_, split_, line_b_);
    TextStyle ts = role::listCount.style();
    int box = fonts_.ascent(ts.px) + fonts_.descent(ts.px);
    extra_ = n > 2 ? fx_div(fx_int((n - 2) * box), ppu()) : 0;
    bool menu = form_ == Form::Menu;
    size_t count = menu ? rows_.size() : info_.size();
    heights_.assign(count, 0);
    row_lines_.assign(count, SettingsLines{});
    size_t most = (size_t)(tok::textLines >> kFxBits);
    for (size_t i = 0; i < count; i++)
        heights_[i] = menu ? settings_row_h(fonts_, sz().settingsItem, rows_[i].title, rows_[i].value, rows_[i].words,
                                            false, most, &row_lines_[i])
                           : settings_row_h(fonts_, sz().settingsItem, info_[i].first, info_[i].second, {}, false,
                                            most, &row_lines_[i]);
    settings_tops(heights_, tops_);
}

int RecoveryPage::row_top(size_t i) const
{
    return px(tok::contentTop + extra_ + tops_[std::min(i, tops_.size() - 1)]);
}

void RecoveryPage::ask(int row, int64_t now)
{
    if (row >= 0 && row < (int)rows_.size() && !rows_[(size_t)row].asks.empty())
        open_ask(row, 0, now);
}

void RecoveryPage::open_ask(int row, int at, int64_t now)
{
    over_kind_ = Over::Ask;
    over_ = true;
    closing_ = false;
    over_at_ = now;
    ask_row_ = row;
    ask_at_ = at;
    ask_next_ = false;
    items_.clear();
    if (at == 0 && !rows_[row].body.empty())
        items_.push_back(rows_[row].body);
    ask_lead_ = (int)items_.size();
    items_.push_back(kYes);
    items_.push_back(kNo);
    menu_.open(Menu::Dialog, rows_[row].asks[at], items_, now, false, ask_lead_ ? 0 : -1, false, ask_lead_);
    if (ask_lead_) {
        menu_.lead_parts({rows_[row].sub});
        menu_.cells({}, std::vector<bool>((size_t)ask_lead_, true), -1);
    }
    menu_.list().set_focus(ask_lead_ + 1, 0, now, false);
    down_ = false;
    dirty_ = true;
}

RecoveryPage::Act RecoveryPage::confirm_yes(int64_t now)
{
    if (ask_at_ + 1 < (int)rows_[ask_row_].asks.size()) {
        close(now);
        ask_next_ = true;
        return Act::None;
    }
    return rows_[ask_row_].act;
}

void RecoveryPage::settle(int64_t now)
{
    if (!over_ || !closing_ || moving(now))
        return;
    over_ = false;
    if (ask_next_)
        open_ask(ask_row_, ask_at_ + 1, now);
    else if (list_next_)
        open_list(next_title_, next_items_, next_focus_, now);
}

void RecoveryPage::toast(const std::string& line, const std::string& sub, int64_t now)
{
    close(now);
    toast_.show(now, line, sub);
    dirty_ = true;
}

void RecoveryPage::close(int64_t now)
{
    ask_next_ = false;
    list_next_ = false;
    if (!over_ || closing_)
        return;
    closing_ = true;
    over_at_ = now;
    dirty_ = true;
}

int RecoveryPage::duration() const
{
    if (over_kind_ == Over::Values)
        return closing_ ? sheet_out_ms() : sheet_in_ms();
    return ms(closing_ ? tok::motion_dialogHide : tok::motion_dialog);
}

bool RecoveryPage::moving(int64_t now) const { return over_ && now - over_at_ < duration(); }

RecoveryPage::Act RecoveryPage::activate(int row, int64_t now)
{
    if (row < 0 || row >= (int)rows_.size())
        return Act::None;
    if (!rows_[row].asks.empty()) {
        open_ask(row, 0, now);
        return Act::None;
    }
    return rows_[row].act;
}

void RecoveryPage::move_row(int to, int64_t now)
{
    if (to < 0 || to >= (int)rows_.size() || to == focus_)
        return;
    prev_focus_ = focus_;
    focus_ = to;
    mix_.run(now, 0, kOne, ms(tok::motion_focusAlpha), Curve::Linear);
    dirty_ = true;
}

int RecoveryPage::row_hit(fx x, fx y) const
{
    fx t = y - tok::contentTop - extra_;
    if (x >= canvas_w() - tok::hubEdge || t < 0)
        return -1;
    for (size_t i = 0; i < rows_.size() && i + 1 < tops_.size(); i++)
        if (t < tops_[i + 1])
            return (int)i;
    return -1;
}

RecoveryPage::Act RecoveryPage::event(const Event& e, int64_t now)
{
    if (form_ == Form::Working || moving(now)) {
        down_ = false;
        return Act::None;
    }
    if (over_ && closing_) {
        settle(now);
        if (over_)
            return Act::None;
    }
    bool up = e.kind == Ev::Prev || e.kind == Ev::VolUp || e.kind == Ev::KnobCcw;
    bool down = e.kind == Ev::Next || e.kind == Ev::VolDown || e.kind == Ev::KnobCw;
    bool select = e.kind == Ev::PowerTap || e.kind == Ev::KnobSelect;
    bool back = e.kind == Ev::PlayDouble || e.kind == Ev::PowerDouble || e.kind == Ev::KnobDouble;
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
    if ((!over_ || over_kind_ == Over::Values) && tap && down_y_ < tok::headerBand)
        back = true;
    if (over_ && back) {
        close(now);
        return Act::None;
    }
    if (!over_ && back)
        return Act::Back;
    if (over_ && over_kind_ != Over::Ask) {
        if (up || down) {
            if (menu_.step(up ? -1 : 1, now))
                dirty_ = true;
            return Act::None;
        }
        if (select && menu_.reveal_focus()) {
            dirty_ = true;
            return Act::None;
        }
        int item = select ? menu_.focus() : tap ? menu_.hit(down_y_) : -1;
        if (tap && item < 0 && !menu_.title_hit(down_x_, down_y_))
            close(now);
        if (item < 0 || (tap && menu_.bring(item, now)))
            return Act::None;
        picked_ = item;
        close(now);
        return Act::Pick;
    }
    if (over_) {
        if (up || down) {
            if (menu_.step(up ? -1 : 1, now))
                dirty_ = true;
            return Act::None;
        }
        int item = -1;
        if (select) {
            if (menu_.reveal_focus()) {
                dirty_ = true;
                return Act::None;
            }
            item = menu_.focus();
        } else if (tap) {
            item = menu_.hit(down_y_);
            if (item >= 0 && menu_.bring(item, now))
                return Act::None;
            if (item < 0 && !menu_.title_hit(down_x_, down_y_) && !menu_.lead_hit(down_y_))
                close(now);
        }
        if (item >= 0 && item == ask_lead_)
            return confirm_yes(now);
        if (item >= 0 && item == ask_lead_ + 1)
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

bool RecoveryPage::hits(fx x, fx y) const
{
    if (form_ != Form::Menu)
        return false;
    return over_ ? menu_.hit(y) >= 0 : row_hit(x, y) >= 0;
}

RecoveryPage::Act RecoveryPage::tap_row(int row, int64_t now)
{
    fx mid = row >= 0 && row + 1 < (int)tops_.size()
                 ? (tops_[(size_t)row] + tops_[(size_t)row + 1]) / 2
                 : fx_mul(sz().settingsPitch, fx_int(row)) + sz().settingsPitch / 2;
    fx x = canvas_w() / 2, y = tok::contentTop + extra_ + mid;
    event({Ev::TouchDown, now, x, y}, now);
    return event({Ev::TouchUp, now, x, y}, now);
}

RecoveryPage::Act RecoveryPage::answer(bool yes, int64_t now)
{
    if (form_ == Form::Working || moving(now) || !confirm_open())
        return Act::None;
    if (yes)
        return confirm_yes(now);
    close(now);
    return Act::None;
}

void RecoveryPage::draw_page(Canvas& c, int64_t now, bool hide_focus)
{
    c.set_clip(kScreen);
    page_ground(c, kScreen, Scheme::Dark);
    Rect band{0, 0, kPortraitW, px(tok::headerBand)};
    c.set_clip(band);
    fonts_.draw(c, role::hubHeader.style(), title_.c_str(), to64(tok::hubEdge), px(tok::headerXHeightBottom), kWhite,
                alpha256(role::hubHeader.alpha));
    c.set_clip(kScreen);
    if (!line_.empty()) {
        TextStyle ts = role::listCount.style();
        size_t nl = line_.find_first_of("\n\v");
        int pitch = fonts_.ascent(ts.px) + fonts_.descent(ts.px), base = px(tok::queueCountBaseline), at = 0;
        std::string_view s = line_;
        Rect clip{0, 0, px(canvas_w() - tok::hubEdge), kPortraitH};
        for (int k = 0; k < 2; k++) {
            std::string_view part = nl == std::string::npos ? s : k ? s.substr(nl + 1) : s.substr(0, nl);
            draw_block(c, fonts_, ts, part, line_b_[k], to64(tok::hubEdge), base + at * pitch, pitch, clip, false,
                       kWhite, alpha256(role::listCount.alpha));
            at += (int)line_b_[k].lines.size();
        }
    }
    if (form_ != Form::Menu) {
        for (size_t i = 0; i < info_.size() && i < heights_.size(); i++)
            draw_settings_row(c, fonts_, sz().settingsItem, info_[i].first, info_[i].second, row_top(i), 0, {}, false,
                              nullptr, 0, false, false, heights_[i], (size_t)(tok::textLines >> kFxBits),
                              &row_lines_[i]);
        return;
    }
    fx m = mix_.at(now);
    for (int i = 0; i < (int)rows_.size() && i < (int)heights_.size(); i++) {
        fx f = hide_focus ? kOne : i == focus_ ? m : i == prev_focus_ ? kOne - m : 0;
        draw_settings_row(c, fonts_, sz().settingsItem, rows_[i].title, rows_[i].value, row_top((size_t)i), f,
                          rows_[i].words, false, nullptr, 0, false, false, heights_[(size_t)i],
                          (size_t)(tok::textLines >> kFxBits), &row_lines_[(size_t)i]);
    }
}

void RecoveryPage::ops(int64_t now, Frame& f)
{
    MenuLook look;
    look.frame = "recovery";
    look.ground = palette(Scheme::Dark).bg;
    look.scrim_rgb = tok::color_bg;
    int64_t e = now - over_at_;
    if (over_ && over_kind_ == Over::Values) {
        SheetLook l = closing_ ? sheet_out(e) : sheet_in(e);
        int h = menu_.panel_h();
        int dy = fx_round(fx_mul(kOne - l.rise, fx_int(h)));
        look.kind = MenuLook::Kind::Sheet;
        look.over = (int)look.kind;
        look.scrim_a = alpha256(fx_mul(l.scrim, tok::motion_sheetScrim));
        look.panel_src = Rect{0, kPortraitH - h, kPortraitW, kPortraitH};
        look.panel_xf = Xform::at(0, fx_int(dy));
        look.panel_a = alpha256(l.alpha);
    } else if (over_) {
        fx t = progress(e, duration());
        fx pop = curve(Curve::Pop, t);
        fx o = closing_ ? kOne - pop : pop;
        fx s = closing_ ? kOne : fx_lerp(tok::motion_dialogScale, kOne, curve(Curve::BezierPop, t));
        fx cx = fx_int(kPortraitW / 2) + kHalf, cy = fx_int(kPortraitH / 2) + kHalf;
        Xform xf = Xform::at(cx - fx_mul(s, cx), cy - fx_mul(s, cy));
        xf.scale = s;
        look.rest = true;
        look.kind = MenuLook::Kind::Dialog;
        look.over = (int)look.kind;
        look.scrim_a = alpha256(fx_mul(o, tok::motion_dialogScrim));
        look.panel_src = mf_.bounds;
        look.panel_xf = xf;
        look.panel_a = alpha256(o);
    }
    mf_.ops(f, look);
}

void RecoveryPage::frame(int64_t now, Presenter& p)
{
    fonts_.begin_frame(-1);
    if (fonts_.faces_ready() != laid_ready_) {
        lay();
        dirty_ = true;
    }
    settle(now);
    bool fade = !mix_.done(now);
    if (dirty_ || fade || faded_ || over_ != hidden_) {
        Canvas sc(mf_.scratch.surface());
        draw_page(sc, now, over_);
        mf_.take_page();
    }
    faded_ = fade;
    hidden_ = over_;
    bool slid = over_ && menu_.advance(now);
    if (over_ && (dirty_ || slid || menu_.animating(now) || menu_.thumb_fade().fading(now))) {
        Canvas sc(mf_.scratch.surface());
        sc.set_clip(kScreen);
        sc.fill(kScreen, tok::color_black);
        mf_.bounds = menu_.render(sc, fonts_, now).unite(menu_.thumb_rect());
        mf_.take_panel();
    }
    mf_.toast_step(now);
    Frame& f = b_.next();
    ops(now, f);
    dirty_ = false;
    ShowOpts o;
    o.commit = true;
    b_.show(f, mf_.sources(), p, now, hooks_, o);
}

bool RecoveryPage::animating(int64_t now) const
{
    return dirty_ || faded_ || b_.due() || moving(now) ||
           (over_ && (closing_ || menu_.gliding() || menu_.animating(now) || menu_.thumb_fade().fading(now))) ||
           toast_.moving(now) || !mix_.done(now) || over_ != hidden_;
}

int64_t RecoveryPage::wake_at(int64_t now) const
{
    int64_t t = toast_.wake_at(now), m = over_ ? menu_.thumb_fade().wake_at(now) : -1;
    return t < 0 ? m : m < 0 ? t : std::min(t, m);
}

}
