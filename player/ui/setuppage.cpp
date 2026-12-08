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

constexpr uint16_t kOpPage = op_ids(OpFamily::Setup).first, kOpScrim = kOpPage + 1, kOpPanel = kOpPage + 2,
                   kOpToastScrim = kOpPage + 3, kOpToast = kOpPage + 4;

static_assert(kOpToast < op_ids(OpFamily::Setup).end(), "the setup ops sit in their block");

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
    mix_.set(kOne);
    over_ = Over::None;
    dirty_ = page_dirty_ = true;
}

void SetupPage::working(const std::string& line)
{
    form_ = Form::Working;
    line_ = line;
    over_ = next_ = Over::None;
    toast_.hide();
    dirty_ = page_dirty_ = true;
}

void SetupPage::error(const std::string& why, int64_t now)
{
    form_ = Form::Blank;
    line_.clear();
    page_dirty_ = true;
    if constexpr (board::kSetupForm == board::SetupForm::Format) {
        why_ = why;
        open(Over::Error, "storage check failed", {why, "format", "power off"}, 1, 1, now);
    } else {
        open(Over::Error, "storage check failed", {why, "power off", "reboot to fastboot"}, 0, 1, now);
    }
}

void SetupPage::choice(int64_t now)
{
    form_ = Form::Blank;
    line_.clear();
    page_dirty_ = true;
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
    if constexpr (board::kSetupForm == board::SetupForm::Format)
        open(Over::Confirm, "erases internal storage", {"erase and format", "cancel"}, 1, 0, now);
    else
        open(Over::Confirm, "erases android data", {"erase and set up", "cancel"}, 1, 0, now);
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
        open(Over::Android, kSwitchAndroid, {"boot android", "cancel"}, 1, 0, now);
    else if (n == Over::Choice)
        choice(now);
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
    if (o == Over::Choice)
        return item == 0 ? Act::Format : item == 2 ? Act::Fastboot : item == 3 ? Act::PowerOff : Act::None;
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
    if (x >= canvas_w() - tok::hubEdge || y < tok::contentTop)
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
                dirty_ = panel_dirty_ = true;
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
            panel_dirty_ = true;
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

void SetupPage::draw_page(Canvas& c, int64_t now)
{
    c.set_clip(kScreen);
    page_ground(c, kScreen, ui_scheme());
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
    fx m = mix_.at(now);
    for (int i = 0; i < kRowCount; i++) {
        fx f = i == focus_ ? m : i == prev_focus_ ? kOne - m : 0;
        int top = px(tok::contentTop + fx_mul(sz().settingsPitch, fx_int(i)));
        std::string v = i != 0 ? "" : pick_ < (int)values_.size() ? values_[(size_t)pick_] : "";
        std::vector<std::string> words = i != 0 ? std::vector<std::string>{} : values_;
        draw_settings_row(c, fonts_, sz().settingsItem, kRows[i], v, top, f, words);
    }
}

void SetupPage::toast_step(int64_t now)
{
    toast_on_ = toast_.visible(now) && toast_.look(now, toast_look_);
    if (!toast_on_)
        return;
    std::string text = toast_.line(0) + "\n" + toast_.line(1);
    if (text != toast_text_ || toast_look_.h != toast_h_) {
        toast_gen_++;
        toast_ver_++;
        toast_text_ = std::move(text);
        toast_h_ = toast_look_.h;
    }
}

void SetupPage::ops(int64_t now, Frame& f)
{
    uint32_t under = palette(ui_scheme()).bg;
    f.reset(under, "setup", 0, (int)over_, 0);
    auto quad = [&f](uint16_t id, uint16_t layer, Rect src, Xform xf, int a, uint32_t ver) {
        Op* o = f.add(OpKind::Quad, id);
        if (o) {
            o->layer = layer;
            o->src = src;
            o->xf = xf;
            o->a = a;
            o->version = ver;
        }
        return o;
    };
    auto fill = [&f](uint16_t id, Rect r, uint32_t rgb, int a) {
        Op* o = f.add(OpKind::Fill, id);
        if (o) {
            o->src = r;
            o->rgb = rgb;
            o->a = a;
        }
        return o;
    };
    quad(kOpPage, kSetupPage, kScreen, Xform{}, 256, page_ver_);
    int64_t e = now - over_at_;
    if (over_ == Over::Sheet) {
        SheetLook l = closing_ ? sheet_out(e) : sheet_in(e);
        int h = menu_.panel_h();
        int dy = fx_round(fx_mul(kOne - l.rise, fx_int(h)));
        fill(kOpScrim, kScreen, under, alpha256(fx_mul(l.scrim, tok::motion_sheetScrim)));
        Rect at{0, kPortraitH - h, kPortraitW, kPortraitH};
        quad(kOpPanel, kSetupPanel, at, Xform::at(0, fx_int(dy)), alpha256(l.alpha), panel_ver_);
    } else if (over_ != Over::None) {
        fx t = progress(e, duration());
        fx pop = curve(Curve::Pop, t);
        fx o = closing_ ? kOne - pop : pop;
        fx s = closing_ ? kOne : fx_lerp(tok::motion_dialogScale, kOne, curve(Curve::BezierPop, t));
        fx cx = fx_int(kPortraitW / 2) + kHalf, cy = fx_int(kPortraitH / 2) + kHalf;
        Xform xf = Xform::at(cx - fx_mul(s, cx), cy - fx_mul(s, cy));
        xf.scale = s;
        fill(kOpScrim, kScreen, palette(dark_scheme()).bg, alpha256(fx_mul(o, tok::motion_dialogScrim)));
        if (Op* q = quad(kOpPanel, kSetupCover, bounds_, xf, alpha256(o), panel_ver_))
            q->rgb = kWhite;
    }
    if (!toast_on_)
        return;
    const Toast::Look& l = toast_look_;
    if (Op* o = fill(kOpToastScrim, l.strip, tok::color_black, l.scrim))
        o->clip = kNoClip;
    if (Op* o = quad(kOpToast, kTailToast, {0, 0, kPortraitW, l.h}, Xform::at(0, fx_int(l.y)), alpha256(l.a),
                     toast_ver_)) {
        o->rgb = kWhite;
        o->clip = l.strip;
    }
}

void SetupPage::take(Buffer& dst, DamageLog& log, uint32_t& ver)
{
    Surface fresh = scratch_.surface(), to = dst.surface();
    std::vector<Rect> rs;
    np_diff(fresh, nullptr, to, nullptr, 0, kScreen, rs);
    std::vector<Rect> bands = diff_bands(rs);
    if (bands.empty())
        return;
    for (const Rect& r : bands)
        for (int y = r.y0; y < r.y1; y++)
            std::copy(fresh.row(y) + r.x0, fresh.row(y) + r.x1, to.row(y) + r.x0);
    log.add(ver, ver + 1, bands.data(), (int)bands.size());
    ver++;
}

Shown SetupPage::frame(int64_t now, Frame& f, Backend& b, Presenter& p, FrameHooks& h, uint64_t seq)
{
    fonts_.begin_frame(-1);
    if (over_ != Over::None && closing_ && !moving(now))
        over_ = Over::None;
    if (over_ == Over::None && next_ != Over::None)
        open_next(now);
    bool fade = !mix_.done(now);
    if (page_dirty_ || fade || faded_) {
        Canvas sc(scratch_.surface());
        draw_page(sc, now);
        take(page_, page_log_, page_ver_);
    }
    page_dirty_ = false;
    faded_ = fade;
    if (over_ != Over::None && (panel_dirty_ || menu_.animating(now))) {
        Canvas sc(scratch_.surface());
        sc.set_clip(kScreen);
        sc.fill(kScreen, tok::color_black);
        bounds_ = menu_.render(sc, fonts_, now);
        take(layer_, panel_log_, panel_ver_);
        panel_dirty_ = false;
    }
    toast_step(now);
    ops(now, f);
    dirty_ = false;
    ShowOpts o;
    o.commit = true;
    o.seq = seq;
    Shown s = b.show(f, src_, p, now, h, o);
    if (s == Shown::Cpu)
        p.present(f.damage.empty() ? kScreen : f.damage);
    return s;
}

bool SetupPage::Src::layer(uint16_t id, LayerRef& r) const
{
    if (id != kSetupPage && id != kSetupPanel && id != kSetupCover)
        return false;
    bool pg = id == kSetupPage;
    r.s = pg ? page->page_.surface() : page->layer_.surface();
    r.key = tok::key_layer;
    r.fmt = id == kSetupCover ? LayerFmt::Cover : LayerFmt::Opaque;
    r.keyed = false;
    r.gen = pg ? page->page_ver_ : page->panel_ver_;
    return true;
}

bool SetupPage::Src::damage(uint16_t id, uint32_t v0, uint32_t v1, Rect& r) const
{
    return id == kSetupPage ? page->page_log_.span(v0, v1, r)
                            : (id == kSetupPanel || id == kSetupCover) && page->panel_log_.span(v0, v1, r);
}

bool SetupPage::Src::extent(uint16_t id, PaintedExt& e) const
{
    if (id != kTailToast || !page->toast_on_)
        return false;
    e.r = {0, 0, kPortraitW, page->toast_look_.h};
    e.version = page->toast_ver_;
    e.gen = page->toast_gen_;
    return true;
}

Painted SetupPage::Src::content(uint16_t id, uint32_t v, Canvas& c, int ox, int oy, int a) const
{
    if (id != kTailToast || !page->toast_on_ || v != page->toast_ver_)
        return Painted::Gone;
    const Toast::Look& l = page->toast_look_;
    Rect clip{l.clip.x0 + ox, oy, l.clip.x1 + ox, l.h + oy};
    fx fa = a >= 256 ? kOne : (fx)((int64_t)a * kOne / 256);
    return page->toast_.lines_at(c, page->fonts_, oy, clip, fa) ? Painted::Done : Painted::Owed;
}

bool SetupPage::animating(int64_t now) const
{
    return dirty_ || faded_ || moving(now) || next_ != Over::None ||
           (over_ != Over::None && (closing_ || menu_.animating(now))) || toast_.moving(now) || !mix_.done(now);
}

int64_t SetupPage::wake_at(int64_t now) const { return toast_.wake_at(now); }

}
