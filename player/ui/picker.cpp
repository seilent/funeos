#include "picker.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <iterator>

#include "../core/gesture.h"
#include "../sys/wall.h"
#include "accent.h"
#include "navbar.h"
#include "palette.h"
#include "roles.h"
#include "rows.h"
#include "size.h"

namespace fd {

namespace {

constexpr int ms_of(fx t) { return t >> kFxBits; }
const char* const kSlotGlyphs[] = {"check", "cross"};
static_assert(sizeof(kSlotGlyphs) / sizeof(*kSlotGlyphs) == ClockPicker::kSlots, "one glyph per band slot");

int to64(fx u) { return (to_px(u) + 512) >> 10; }

Rect64 box64(fx x0, fx y0, fx x1, fx y1) { return {to64(x0), to64(y0), to64(x1), to64(y1)}; }

std::string stamp(const char* form, const std::tm& t)
{
    char b[32];
    size_t n = strftime(b, sizeof b, form, &t);
    return std::string(b, n);
}

std::string digits(const char* form, int v)
{
    char b[16];
    snprintf(b, sizeof b, form, v);
    return b;
}

int floor_div(int64_t a, int64_t b) { return (int)(a >= 0 ? a / b : -((-a + b - 1) / b)); }

fx slot_x(int s) { return s == ClockPicker::Done ? tok::npRingX0 : canvas_w() - tok::npRingX0; }

fx slot_half() { return (canvas_w() / 2 - tok::npRingX0) / 2; }

}

fx ClockPicker::Glide::at(int64_t now) const
{
    if (done(now))
        return to;
    fx p = (fx)std::max<int64_t>(0, (now - t0) * kOne / ms);
    fx e = ease == Ease::Out     ? kOne - curve(Curve::ExpIn2, kOne - p)
           : ease == Ease::InOut ? curve(Curve::ExpInOut2, p)
           : ease == Ease::Flick ? exp_in(k, p)
                                 : p;
    return fx_lerp(from, to, e);
}

void ClockPicker::open(Kind k, const std::tm& at, bool h12, bool keys, int64_t now)
{
    const Type by_date[] = {Type::Year, Type::Month, Type::Day};
    const Type by_time[] = {h12 ? Type::Hour12 : Type::Hour, Type::Minute, Type::Half};
    kind_ = k;
    from_ = pick_ = at;
    pick_.tm_isdst = -1;
    shown_ = true;
    n_ = k == Kind::Date || h12 ? kCols : kCols - 1;
    for (int i = 0; i < kCols; i++) {
        cols_[i] = Col{};
        cols_[i].type = k == Kind::Date ? by_date[i] : by_time[i];
        cols_[i].fade.set(0);
    }
    open_ = touch_ = slot_ = -1;
    down_ = drag_ = locked_ = false;
    press_.reset();
    vel_.clear();
    drawn_ = now;
    if (keys) {
        cols_[0].expanded = true;
        cols_[0].fade.set(kOne);
        open_ = 0;
    }
}

void ClockPicker::drop()
{
    shown_ = false;
    open_ = touch_ = slot_ = -1;
    down_ = drag_ = locked_ = owed_ = false;
    press_.reset();
    for (SheetBuf& b : sheets_)
        b.px.reset();
    rise_ = -1;
}

bool ClockPicker::changed() const
{
    if (kind_ == Kind::Date)
        return pick_.tm_year != from_.tm_year || pick_.tm_mon != from_.tm_mon || pick_.tm_mday != from_.tm_mday;
    return pick_.tm_hour != from_.tm_hour || pick_.tm_min != from_.tm_min;
}

std::tm ClockPicker::apply(std::tm wall) const
{
    std::tm t = wall;
    if (kind_ == Kind::Date) {
        if (pick_.tm_year != from_.tm_year)
            t.tm_year = pick_.tm_year;
        if (pick_.tm_mon != from_.tm_mon)
            t.tm_mon = pick_.tm_mon;
        if (pick_.tm_mday != from_.tm_mday)
            t.tm_mday = pick_.tm_mday;
        t.tm_mday = std::min(t.tm_mday, days_in(t.tm_year + 1900, t.tm_mon));
    } else {
        if (pick_.tm_hour != from_.tm_hour)
            t.tm_hour = pick_.tm_hour;
        if (pick_.tm_min != from_.tm_min)
            t.tm_min = pick_.tm_min;
        t.tm_sec = 0;
    }
    t.tm_isdst = -1;
    return t;
}

int ClockPicker::lo(int i) const
{
    switch (cols_[i].type) {
    case Type::Year:
        return std::min(tok::settings_yearMin >> kFxBits, from_.tm_year + 1900);
    case Type::Day:
        return 1;
    case Type::Month:
    case Type::Hour:
    case Type::Hour12:
    case Type::Minute:
    case Type::Half:
        return 0;
    }
    return 0;
}

int ClockPicker::hi(int i) const
{
    switch (cols_[i].type) {
    case Type::Year:
        return std::max(tok::settings_yearMax >> kFxBits, from_.tm_year + 1900);
    case Type::Month:
        return 11;
    case Type::Day:
        return days_in(pick_.tm_year + 1900, pick_.tm_mon);
    case Type::Hour:
        return 23;
    case Type::Hour12:
        return 11;
    case Type::Minute:
        return 59;
    case Type::Half:
        return 1;
    }
    return 0;
}

bool ClockPicker::wraps(int i) const { return cols_[i].type != Type::Year && cols_[i].type != Type::Half; }

int ClockPicker::value(int i) const
{
    switch (cols_[i].type) {
    case Type::Year:
        return pick_.tm_year + 1900;
    case Type::Month:
        return pick_.tm_mon;
    case Type::Day:
        return pick_.tm_mday;
    case Type::Hour:
        return pick_.tm_hour;
    case Type::Hour12:
        return pick_.tm_hour % 12;
    case Type::Minute:
        return pick_.tm_min;
    case Type::Half:
        return pick_.tm_hour / 12;
    }
    return 0;
}

void ClockPicker::set_value(int i, int v)
{
    switch (cols_[i].type) {
    case Type::Year:
        pick_.tm_year = v - 1900;
        break;
    case Type::Month:
        pick_.tm_mon = v;
        break;
    case Type::Day:
        pick_.tm_mday = v;
        break;
    case Type::Hour:
        pick_.tm_hour = v;
        break;
    case Type::Hour12:
        pick_.tm_hour = pick_.tm_hour / 12 * 12 + v;
        break;
    case Type::Minute:
        pick_.tm_min = v;
        break;
    case Type::Half:
        pick_.tm_hour = pick_.tm_hour % 12 + 12 * v;
        break;
    }
    pick_.tm_mday = std::min(pick_.tm_mday, days_in(pick_.tm_year + 1900, pick_.tm_mon));
    if (kind_ == Kind::Time)
        pick_.tm_sec = 0;
}

int ClockPicker::moved(int i, int k) const
{
    int v = value(i), a = lo(i), n = hi(i) - a + 1;
    return wraps(i) ? a + ((v - a + k) % n + n) % n : v + k;
}

bool ClockPicker::has(int i, int k) const
{
    if (k == 0 || wraps(i))
        return true;
    int m = value(i) + k;
    return m >= lo(i) && m <= hi(i);
}

int ClockPicker::select(int i, int k)
{
    if (!wraps(i)) {
        int v = value(i);
        k = std::clamp(v + k, lo(i), hi(i)) - v;
    }
    if (k)
        set_value(i, moved(i, k));
    cols_[i].step += k;
    return k;
}

bool ClockPicker::span(int i, fx& a, fx& b) const
{
    if (wraps(i))
        return false;
    int v = value(i);
    a = -(hi(i) - v) * tok::pickerPitch;
    b = (v - lo(i)) * tok::pickerPitch;
    return true;
}

void ClockPicker::glide(int i, fx from, fx to, int ms, Ease e, int64_t now)
{
    Glide& g = cols_[i].g;
    g.from = from;
    g.to = to;
    g.k = 0;
    g.t0 = now;
    g.ms = from == to ? 0 : ms;
    g.ease = e;
}

void ClockPicker::snap(int i, int64_t now)
{
    fx o = cols_[i].g.at(now), p = tok::pickerPitch;
    int n = floor_div((int64_t)o + p / 2, p);
    o += select(i, -n) * p;
    glide(i, o, 0, ms_of(tok::motion_pickerSnap), Ease::InOut, now);
}

void ClockPicker::flick(int i, int64_t v, int64_t now)
{
    Col& c = cols_[i];
    double v0 = std::min<double>((double)std::llabs(v), tok::pickerFlickCap) / kOne;
    double park = (double)tok::pickerFlickPark / kOne, mu = std::log((double)tok::pickerFriction / kOne);
    double pitch = (double)tok::pickerPitch / kOne, from = (double)c.g.at(now) / kOne;
    double t = std::log(park / v0) / mu, r = (park - v0) / mu;
    double end = std::round((from + (v < 0 ? -r : r)) / pitch) * pitch;
    fx a = 0, b = 0;
    if (span(i, a, b)) {
        double kept = std::clamp(end, (double)a / kOne, (double)b / kOne);
        if (kept != end && end != from)
            t *= std::fabs((kept - from) / (end - from));
        end = kept;
    }
    glide(i, c.g.at(now), (fx)std::lround(end * kOne), (int)std::lround(t * 1000), Ease::Flick, now);
    c.g.k = (fx)std::lround(std::log(park / v0) * kOne);
    c.settle = true;
}

void ClockPicker::expand(int i, int64_t now)
{
    open_ = i;
    if (cols_[i].expanded)
        return;
    for (int j = 0; j < n_; j++)
        if (j != i)
            collapse(j, now);
    cols_[i].expanded = true;
    cols_[i].fade.retarget(now, kOne, ms_of(tok::motion_pickerExpand), Curve::Linear);
    rise_ = i;
}

void ClockPicker::collapse(int i, int64_t now)
{
    Col& c = cols_[i];
    if (!c.expanded)
        return;
    c.expanded = false;
    c.fade.retarget(now, 0, ms_of(tok::motion_pickerExpand), Curve::Linear);
    if (open_ == i)
        open_ = -1;
    if (drag_ && touch_ == i)
        drag_ = false;
    if (c.settle || c.g.at(now) != 0) {
        c.settle = false;
        snap(i, now);
    }
}

void ClockPicker::tap(int i, fx y, int64_t now)
{
    Col& c = cols_[i];
    if (!c.expanded) {
        expand(i, now);
        return;
    }
    bool still = c.g.done(now) && !c.settle;
    int k = item_at(i, y, now);
    if (still && k == 0) {
        collapse(i, now);
        return;
    }
    if (still && has(i, k)) {
        fx o = c.g.at(now) + select(i, k) * tok::pickerPitch;
        glide(i, o, 0, ms_of(tok::motion_pickerSnap), Ease::InOut, now);
        return;
    }
    c.settle = false;
    snap(i, now);
}

ClockPicker::Act ClockPicker::event(const Event& e, int64_t now)
{
    if (e.kind == Ev::TouchDown) {
        down_ = true;
        drag_ = locked_ = false;
        x0_ = e.x;
        y0_ = e.y;
        last_y_ = e.y;
        slot_ = slot_at(e.x, e.y);
        touch_ = slot_ < 0 ? col_at(e.x, e.y) : -1;
        if (slot_ >= 0)
            press_.down(slot_, now);
        vel_.clear();
        vel_.add(e.ms, e.y);
        return Act::None;
    }
    if (!down_ || (e.kind != Ev::TouchMove && e.kind != Ev::TouchUp))
        return Act::None;
    if (slot_ >= 0) {
        int s = slot_;
        bool near = touch_tap(x0_, y0_, e.x, e.y);
        if (!near) {
            press_.slop_cancel(now, true);
            slot_ = -1;
        }
        if (e.kind != Ev::TouchUp)
            return Act::None;
        down_ = false;
        slot_ = -1;
        if (!near)
            return Act::None;
        press_.tap(now);
        return s == Done ? Act::Done : Act::Cancel;
    }
    int i = touch_;
    if (i < 0) {
        down_ = e.kind != Ev::TouchUp;
        return Act::None;
    }
    Col& c = cols_[i];
    vel_.add(e.ms, e.y);
    if (e.kind == Ev::TouchMove) {
        if (drag_) {
            c.target += e.y - last_y_;
            last_y_ = e.y;
            fx a = 0, b = 0;
            if (span(i, a, b))
                c.target = std::clamp(c.target, a, b);
            glide(i, c.g.at(now), c.target, ms_of(tok::motion_pickerFollow), Ease::Out, now);
        } else if (std::abs(e.x - x0_) > tok::pickerLockOut) {
            locked_ = true;
        } else if (!locked_ && std::abs(e.y - y0_) > tok::pickerDragStart) {
            expand(i, now);
            drag_ = true;
            c.settle = false;
            c.target = c.g.at(now);
            glide(i, c.target, c.target, 0, Ease::Linear, now);
            last_y_ = e.y;
        }
        return Act::None;
    }
    down_ = false;
    touch_ = -1;
    if (drag_) {
        drag_ = false;
        int64_t v = vel_.stilled() ? 0 : vel_.per_s();
        if (std::llabs(v) > tok::pickerFlickPark)
            flick(i, v, now);
        else
            snap(i, now);
    } else if (!locked_) {
        tap(i, e.y, now);
    }
    return Act::None;
}

void ClockPicker::cut(int64_t now)
{
    if (drag_ && touch_ >= 0)
        snap(touch_, now);
    if (slot_ >= 0)
        press_.cancel(now, true);
    down_ = drag_ = locked_ = false;
    touch_ = slot_ = -1;
}

void ClockPicker::key_step(int d, int64_t now)
{
    if (open_ < 0)
        return;
    Col& c = cols_[open_];
    if (c.settle) {
        c.settle = false;
        snap(open_, now);
    }
    fx o = c.g.at(now);
    int m = select(open_, d);
    if (m)
        glide(open_, o + m * tok::pickerPitch, 0, ms_of(tok::motion_pickerKeySnap), Ease::InOut, now);
}

void ClockPicker::key_col(int d, int64_t now)
{
    int j = std::clamp(open_ + d, 0, n_ - 1);
    if (j != open_)
        expand(j, now);
}

void ClockPicker::tick(int64_t now)
{
    for (int i = 0; i < n_; i++)
        if (cols_[i].settle && cols_[i].g.done(now)) {
            cols_[i].settle = false;
            snap(i, now);
        }
}

bool ClockPicker::moving(int64_t now) const
{
    for (int i = 0; i < n_; i++)
        if (!cols_[i].g.done(now) || !cols_[i].fade.done(now) || cols_[i].settle)
            return true;
    return press_.stale(now);
}

bool ClockPicker::chosen(int i, int64_t now) const
{
    return !(drag_ && touch_ == i) && !cols_[i].settle && cols_[i].g.done(now);
}

fx ClockPicker::col_x(int i) const { return (canvas_w() - n_ * tok::pickerColumn) / 2 + i * tok::pickerColumn; }

fx ClockPicker::mid_y() const { return (top_ + NavBar::top()) / 2; }

Rect ClockPicker::col_clip(int i) const
{
    fx x = col_x(i);
    return Rect{px(x), px(top_), px(x + tok::pickerColumn), px(NavBar::top())};
}

int ClockPicker::col_at(fx x, fx y) const
{
    if (y < top_ || y >= NavBar::top() || x < col_x(0) || x >= col_x(n_))
        return -1;
    return (int)((x - col_x(0)) / tok::pickerColumn);
}

int ClockPicker::item_at(int col, fx y, int64_t now) const
{
    fx p = tok::pickerPitch;
    return floor_div((int64_t)y - mid_y() - cols_[col].g.at(now) + p / 2, p);
}

#if FD_DEVCTL
bool ClockPicker::held_item(int64_t now, int& col, int& k) const
{
    if (!down_ || touch_ < 0 || drag_ || locked_)
        return false;
    col = touch_;
    k = item_at(touch_, y0_, now);
    return !item_rect(col, k, now).empty();
}
#endif

int ClockPicker::slot_at(fx x, fx y) const
{
    if (y < NavBar::top() || y >= canvas_h())
        return -1;
    for (int s = 0; s < kSlots; s++)
        if (x >= slot_x(s) - slot_half() && x < slot_x(s) + slot_half())
            return s;
    return -1;
}

Rect ClockPicker::slot_rect(int s) const
{
    return Rect{px(slot_x(s) - slot_half()), px(NavBar::top()), px(slot_x(s) + slot_half()), px(canvas_h())};
}

void ClockPicker::slot_center(int s, fx& x, fx& y) const
{
    x = slot_x(s);
    y = NavBar::top() + tok::navH / 2;
}

Rect ClockPicker::item_rect(int col, int k, int64_t now) const
{
    if (col < 0 || col >= n_ || !has(col, k))
        return {};
    const Col& c = cols_[col];
    bool sel = k == 0 && (chosen(col, now) || !c.expanded);
    if (!sel && alpha256(fx_mul(c.fade.at(now), tok::type_dialogItem_alphaDim)) <= 0)
        return {};
    fx in = (tok::pickerColumn - tok::pickerTile) / 2, x0 = col_x(col) + in;
    fx y0 = mid_y() + k * tok::pickerPitch + c.g.at(now) - tok::pickerTile / 2;
    return box64(x0, y0, x0 + tok::pickerTile, y0 + tok::pickerTile).outer().intersect(col_clip(col));
}

bool ClockPicker::center(int col, int k, int64_t now, fx& x, fx& y) const
{
    if (item_rect(col, k, now).empty())
        return false;
    x = col_x(col) + tok::pickerColumn / 2;
    y = mid_y() + k * tok::pickerPitch + cols_[col].g.at(now);
    return true;
}

std::string ClockPicker::number(int col, int k) const
{
    if (col < 0 || col >= n_ || !has(col, k))
        return "";
    int v = moved(col, k);
    switch (cols_[col].type) {
    case Type::Year:
    case Type::Hour:
        return digits("%d", v);
    case Type::Month:
        return digits("%02d", v + 1);
    case Type::Day:
    case Type::Minute:
        return digits("%02d", v);
    case Type::Hour12:
        return digits("%d", v ? v : 12);
    case Type::Half: {
        std::tm t{};
        t.tm_hour = 12 * v;
        return stamp("%p", t);
    }
    }
    return "";
}

std::string ClockPicker::name(int col, int k) const
{
    std::tm t{};
    switch (cols_[col].type) {
    case Type::Month:
        t.tm_mon = moved(col, k);
        return stamp("%B", t);
    case Type::Day:
        t.tm_year = pick_.tm_year;
        t.tm_mon = pick_.tm_mon;
        t.tm_mday = moved(col, k);
        t.tm_hour = 12;
        t.tm_isdst = -1;
        return stamp("%A", wall_tm(wall_secs(t)));
    case Type::Year:
    case Type::Hour:
    case Type::Hour12:
    case Type::Minute:
    case Type::Half:
        return "";
    }
    return "";
}

ClockPicker::Style ClockPicker::look() { return {scheme_gen(), accent(ui_scheme()), accent_off()}; }

void ClockPicker::set_top(Fonts& f)
{
    TextStyle ts = role::pickerTitle.style();
    top_ = tok::statusTop + tok::statusHeight + tok::pickerTitleTop +
           fx_div(fx_int(f.ascent(ts.px) + f.descent(ts.px)), ppu()) + tok::pickerTitleGap;
}

void ClockPicker::render(Canvas& c, Fonts& f, GlyphCache& g, int64_t now)
{
    drawn_ = now;
    style_ = look();
    const Palette& p = palette(ui_scheme());
    c.set_clip(kScreen);
    c.fill(kScreen, p.elevated);
    TextStyle ts = role::pickerTitle.style();
    set_top(f);
    f.draw(c, ts, title(), to64(tok::pickerTitleX),
           px(tok::statusTop + tok::statusHeight + tok::pickerTitleTop) + f.ascent(ts.px), p.ink,
           alpha256(role::pickerTitle.alpha));
    for (int i = 0; i < n_; i++)
        draw_col(c, f, i, now);
    c.set_clip(kScreen);
    draw_band(c, g, now);
}

void ClockPicker::draw_col(Canvas& c, Fonts& f, int i, int64_t now)
{
    const Col& col = cols_[i];
    Rect clip = col_clip(i);
    fx fade = col.fade.at(now), off = col.g.at(now), in = (tok::pickerColumn - tok::pickerTile) / 2;
    int base = -floor_div((int64_t)off + tok::pickerPitch / 2, tok::pickerPitch);
    for (int k = base - kReach; k <= base + kReach; k++) {
        if (!has(i, k))
            continue;
        bool sel = k == 0 && (chosen(i, now) || !col.expanded);
        int a = sel ? 256 : alpha256(fx_mul(fade, tok::type_dialogItem_alphaDim));
        fx x0 = col_x(i) + in, y0 = mid_y() + k * tok::pickerPitch + off - tok::pickerTile / 2;
        fx x1 = x0 + tok::pickerTile, y1 = y0 + tok::pickerTile;
        Rect64 t = box64(x0, y0, x1, y1);
        Rect tile = t.outer().intersect(clip);
        if (a <= 0 || tile.empty())
            continue;
        c.set_clip(clip);
        draw_box(c, t, sel, a);
        c.set_clip(tile);
        draw_text(c, f, number(i, k), name(i, k), to64(x0 + tok::pickerTileInset),
                  fx_round(to_px(y1 - tok::pickerTileInset)), a);
    }
}

void ClockPicker::draw_box(Canvas& c, Rect64 t, bool sel, int a) const
{
    const Palette& p = palette(ui_scheme());
    if (sel && !accent_off()) {
        c.fill_aa(t, accent(ui_scheme()), a);
        return;
    }
    int b = to64(sel ? tok::letterTileBorderFocused : tok::pickerBorder);
    if (sel)
        c.fill_aa(t, p.bg, a);
    c.frame_aa(t, Rect64{t.x0 + b, t.y0 + b, t.x1 - b, t.y1 - b}, p.ink, a);
}

void ClockPicker::draw_text(Canvas& c, Fonts& f, const std::string& num, const std::string& word, int x64, int bottom,
                            int a) const
{
    const Palette& p = palette(ui_scheme());
    TextStyle ns = role::pickerNumber.style(), ms = role::pickerName.style();
    int an = f.ascent(ns.px), am = f.ascent(ms.px), ln = an + f.descent(ns.px), lm = am + f.descent(ms.px);
    int mn = px(tok::pickerNumberMargin), mm = px(tok::pickerNameMargin);
    if (kind_ == Kind::Date) {
        f.draw(c, ms, word.c_str(), x64, bottom - lm - mm + am, p.ink, a * alpha256(role::pickerName.alpha) / 256);
        bottom -= lm + 2 * mm;
    }
    f.draw(c, ns, num.c_str(), x64, bottom - ln - mn + an, p.ink, a * alpha256(role::pickerNumber.alpha) / 256);
}

void ClockPicker::draw_slot(Canvas& c, GlyphCache& g, int s, int cx, int cy, fx lit) const
{
    int gs = px(tok::navGlyph);
    draw_glyph_press(c, g, kSlotGlyphs[s], gs, cx, cy, lit);
    draw_centered(c, g.glyph(kSlotGlyphs[s], gs), cx, cy, palette(ui_scheme()).ink, alpha256(tok::alpha_mid));
}

void ClockPicker::draw_band(Canvas& c, GlyphCache& g, int64_t now)
{
    for (int s = 0; s < kSlots; s++)
        draw_slot(c, g, s, px(slot_x(s)), px(NavBar::top() + tok::navH / 2), press_.look(s, now));
}

namespace {

constexpr int kPad = 2, kPatch = 8;

constexpr int ring_fold(int i, int n) { return 2 * i < n ? 2 * i : 2 * (n - 1 - i) + 1; }

constexpr bool ring_near(int n)
{
    for (int i = 0; i < n; i++) {
        int d = ring_fold(i, n) - ring_fold((i + 1) % n, n);
        if (d > 2 || d < -2 || ring_fold(i, n) >= n)
            return false;
    }
    return true;
}

static_assert(ring_near(ClockPicker::kRing) && ring_near(ClockPicker::kRing - 1),
              "two items in a row sit at most two ring rows apart, the ring's ends included");
static_assert((tok::canvasH - tok::navH - tok::statusTop - tok::statusHeight - tok::pickerTitleTop -
               tok::pickerTitleGap + tok::pickerTile) /
                          tok::pickerPitch +
                      1 <=
                  ClockPicker::kShown,
              "the column window shows at most kShown tiles");

int item_top(int64_t off) { return -floor_div(off + tok::pickerPitch / 2, tok::pickerPitch); }

}

int ClockPicker::ring_row(int i, int k) const
{
    int n = (cols_[i].step + k) % lay_.rows;
    return ring_fold(n < 0 ? n + lay_.rows : n, lay_.rows);
}

Rect ClockPicker::cell_rect(int i, int row) const
{
    int x = i * (lay_.cw + kPad), y = row * (lay_.ch + kPad);
    return Rect{x, y, x + lay_.cw, y + lay_.ch};
}

void ClockPicker::sheet_lay(Fonts& f, GlyphCache& g)
{
    Lay l;
    TextStyle ts = role::pickerTitle.style(), ns = role::pickerNumber.style(), ms = role::pickerName.style();
    int tw = (f.width64(ts, title()) + 63) / 64 + 2 * kPad, th = f.ascent(ts.px) + f.descent(ts.px);
    l.side = px(tok::pickerTile);
    l.inset = px(tok::pickerTileInset);
    l.title = Rect{0, 0, tw, th};
    l.ground = Rect{tw + kPad, 0, tw + kPad + kPatch, kPatch};
    int y = th + kPad;
    for (int k = 0; k < 2; k++)
        l.box[k] = Rect{k * (l.side + kPad), y, k * (l.side + kPad) + l.side, y + l.side};
    int gs = px(tok::navGlyph), cs = gs, sx = 2 * (l.side + kPad);
    for (const char* n : kSlotGlyphs) {
        const Coverage& cv = g.glow(n, gs, px(tok::pressGlowDilate), px(tok::pressGlow));
        cs = std::max({cs, cv.w, cv.h});
    }
    cs += 2;
    for (int s = 0; s < kSlots; s++)
        l.slot[s] = Rect{sx, y + s * (cs + kPad), sx + cs, y + s * (cs + kPad) + cs};
    int low = std::max(l.box[0].y1, l.slot[kSlots - 1].y1) + kPad, it = 0, ib = 0;
    f.ink_rows(ns, "0123456789APM", it, ib);
    int rise = f.descent(ns.px) + px(tok::pickerNumberMargin) - it;
    if (kind_ == Kind::Date)
        rise += f.ascent(ms.px) + f.descent(ms.px) + 2 * px(tok::pickerNameMargin);
    l.cw = l.side - l.inset + kPad;
    l.ch = std::min(l.side, l.inset + rise + 1);
    l.seed = Rect{0, low, kCols * (l.cw + kPad) - kPad, low + l.ch};
    l.rows = std::min(kRing, (kPortraitH + kPad) / (l.ch + kPad));
    l.w = std::max({l.ground.x1, l.slot[0].x1, l.seed.x1});
    l.h = l.seed.y1;
    lay_ = l;
}

void ClockPicker::draw_cell(Canvas& c, Fonts& f, Rect r, const std::string& num, const std::string& word) const
{
    c.set_clip(r);
    c.ground(r, tok::key_layer);
    draw_text(c, f, num, word, (r.x0 + kPad) * 64, r.y1 - lay_.inset, 256);
}

void ClockPicker::sheet_page(Fonts& f, GlyphCache& g, bool fresh, int64_t now)
{
    const Palette& p = palette(ui_scheme());
    TextStyle ts = role::pickerTitle.style();
    Canvas c(*sheets_[Page].px);
    Rect all{0, 0, lay_.w, lay_.h};
    c.set_clip(all);
    c.ground(all, tok::key_layer);
    c.set_clip(lay_.title);
    f.draw(c, ts, title(), kPad * 64, f.ascent(ts.px), p.ink, alpha256(role::pickerTitle.alpha));
    c.set_clip(all);
    c.fill(lay_.ground, p.elevated);
    for (int k = 0; k < 2; k++) {
        Rect b = lay_.box[k];
        draw_box(c, Rect64{b.x0 * 64, b.y0 * 64, b.x1 * 64, b.y1 * 64}, k == 1, 256);
    }
    for (int s = 0; s < kSlots; s++) {
        Rect r = lay_.slot[s];
        lit_[s] = press_.look(s, now);
        draw_slot(c, g, s, r.x0 + (r.x1 - r.x0) / 2, r.y0 + (r.y1 - r.y0) / 2, lit_[s]);
    }
    for (int i = 0; i < n_; i++) {
        Rect r = cell_rect(i, 0);
        if (fresh) {
            seed_num_[i] = number(i, 0);
            seed_word_[i] = name(i, 0);
        }
        draw_cell(c, f, Rect{r.x0, lay_.seed.y0, r.x1, lay_.seed.y1}, seed_num_[i], seed_word_[i]);
    }
    sheet_step(Page, &all, 1);
}

void ClockPicker::sheet_step(int k, const Rect* parts, int n)
{
    SheetBuf& b = sheets_[k];
    b.log.add(b.ver, b.ver + 1, parts, n);
    b.ver++;
}

bool ClockPicker::tile_at(int i, int k, int64_t now, Rect& tile, Rect& seen) const
{
    fx in = (tok::pickerColumn - tok::pickerTile) / 2;
    int x = px(col_x(i) + in),
        y = fx_round(to_px(mid_y() + k * tok::pickerPitch + cols_[i].g.at(now) - tok::pickerTile / 2));
    tile = Rect{x, y, x + lay_.side, y + lay_.side};
    seen = tile.intersect(Rect{0, px(top_), kPortraitW, px(NavBar::top())});
    return has(i, k) && !seen.empty();
}

void ClockPicker::sheet_sync(Fonts& f, GlyphCache& g, int64_t now)
{
    Style s = look();
    bool fresh = !sheets_[Page].px || !sheets_[Text].px, all = fresh || !(s == style_);
    drawn_ = now;
    style_ = s;
    if (fresh) {
        set_top(f);
        sheet_lay(f, g);
        sheets_[Page].px = std::make_unique<Layer>(lay_.w, lay_.h);
        Rect e = cell_rect(kCols - 1, lay_.rows - 1);
        sheets_[Text].px = std::make_unique<Layer>(e.x1, e.y1);
        for (SheetBuf& b : sheets_)
            b.from = b.ver + 1;
        for (auto& col : cells_)
            for (Cell& x : col)
                x = Cell{};
    }
    if (all) {
        sheet_page(f, g, fresh, now);
    } else {
        Canvas c(*sheets_[Page].px);
        Rect parts[kSlots];
        int n = 0;
        for (int k = 0; k < kSlots; k++) {
            fx lit = press_.look(k, now);
            if (lit == lit_[k])
                continue;
            Rect r = lay_.slot[k];
            lit_[k] = lit;
            c.set_clip(r);
            c.ground(r, tok::key_layer);
            draw_slot(c, g, k, r.x0 + (r.x1 - r.x0) / 2, r.y0 + (r.y1 - r.y0) / 2, lit);
            parts[n++] = r;
        }
        if (n)
            sheet_step(Page, parts, n);
    }
    Canvas c(*sheets_[Text].px);
    Rect parts[kCols * kRing];
    int n = 0, ahead = 1;
    owed_ = false;
    for (int i = 0; i < n_; i++)
        for (int d = 0; d < lay_.rows; d++) {
            const Col& col = cols_[i];
            int k = item_top(col.g.at(now)) + (d <= lay_.rows / 2 ? d : d - lay_.rows);
            if (!has(i, k))
                continue;
            Cell& x = cell(i, k);
            std::string num = number(i, k), word = name(i, k);
            bool same = x.on && x.n == col.step + k && x.num == num;
            if (same && x.word == word && !all)
                continue;
            Rect tile, seen;
            bool drawn = tile_at(i, k, now, tile, seen) && (k == 0 || i == rise_ || col.fade.at(now) > 0);
            if (!all && !drawn && ahead-- <= 0) {
                owed_ = true;
                continue;
            }
            if (!same)
                x.since = sheets_[Text].ver + 1;
            x.on = true;
            x.n = col.step + k;
            x.num = num;
            x.word = word;
            Rect r = cell_rect(i, ring_row(i, k));
            draw_cell(c, f, r, num, word);
            parts[n++] = r;
        }
    if (n)
        sheet_step(Text, parts, n);
}

bool ClockPicker::cell_up(int i, int k, uint32_t text) const
{
    const Cell& x = cell(i, k);
    return text && x.on && x.n == cols_[i].step + k && x.num == number(i, k) && x.since <= text;
}

bool ClockPicker::seeded(int i, int k) const
{
    return k == 0 && seed_num_[i] == number(i, 0) && seed_word_[i] == name(i, 0);
}

int ClockPicker::sheet_quads(uint32_t text, bool opening, int64_t now, Quad* out) const
{
    int n = 0;
    auto add = [&](Sheet s, Rect src, int x, int y, int a, bool up) {
        if (n < kQuads && !src.empty())
            out[n++] = Quad{s, src, x, y, a, up};
    };
    add(Page, lay_.title, px(tok::pickerTitleX) - kPad, px(tok::statusTop + tok::statusHeight + tok::pickerTitleTop),
        256, true);
    for (int s = 0; s < kSlots; s++) {
        Rect r = lay_.slot[s];
        add(Page, r, px(slot_x(s)) - (r.x1 - r.x0) / 2, px(NavBar::top() + tok::navH / 2) - (r.y1 - r.y0) / 2, 256,
            true);
    }
    for (int i = 0; i < n_; i++) {
        const Col& col = cols_[i];
        int base = item_top(col.g.at(now)), dim = alpha256(fx_mul(col.fade.at(now), tok::type_dialogItem_alphaDim));
        for (int k = base - kReach; k <= base + kReach; k++) {
            Rect t, v;
            bool sel = k == 0 && (chosen(i, now) || !col.expanded || i == rise_);
            int a = sel ? 256 : dim;
            if (a <= 0 || !tile_at(i, k, now, t, v))
                continue;
            Rect b = lay_.box[sel];
            add(Page, Rect{b.x0, b.y0 + v.y0 - t.y0, b.x1, b.y0 + v.y1 - t.y0}, v.x0, v.y0, a, true);
            Rect w = Rect{t.x1 - lay_.cw, t.y1 - lay_.ch, t.x1, t.y1}.intersect(v);
            bool up = cell_up(i, k, text), seed = (opening || !up) && seeded(i, k);
            Rect r = cell_rect(i, seed ? 0 : ring_row(i, k));
            int top = (seed ? lay_.seed.y0 : r.y0) - (t.y1 - lay_.ch);
            add(seed ? Page : Text, Rect{r.x0, w.y0 + top, r.x1, w.y1 + top}, w.x0, w.y0, a, up || seed);
        }
    }
    return n;
}

bool ClockPicker::rise_ready(uint32_t text, int64_t now) const
{
    if (rise_ < 0)
        return true;
    int base = item_top(cols_[rise_].g.at(now));
    for (int k = base - kReach; k <= base + kReach; k++) {
        Rect t, v;
        if (tile_at(rise_, k, now, t, v) && !cell_up(rise_, k, text) && !seeded(rise_, k))
            return false;
    }
    return true;
}

void ClockPicker::rise(bool wait, int64_t now)
{
    if (rise_ < 0)
        return;
    Col& c = cols_[rise_];
    if (wait && c.expanded)
        c.fade.run(now, c.fade.from, kOne, ms_of(tok::motion_pickerExpand), Curve::Linear);
    else
        rise_ = -1;
}

void ClockPicker::icons(std::vector<Icon>& out)
{
    for (const char* n : kSlotGlyphs)
        out.push_back({n, std_px(tok::navGlyph)});
}

void ClockPicker::press_icons(std::vector<Icon>& out)
{
    for (const char* n : kSlotGlyphs) {
        Icon i{n, std_px(tok::navGlyph)};
        i.stroke = std_px(tok::pressGlowDilate);
        i.halo = std_px(tok::pressGlow);
        out.push_back(i);
    }
}

}
