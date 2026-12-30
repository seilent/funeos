#include "pulldown.h"

#include <algorithm>
#include <cstring>

#include "../core/curves.h"
#include "../board/board.h"
#include "../gfx/compose.h"
#include "accent.h"
#include "rows.h"
#include "size.h"

namespace fd {

namespace {

constexpr int ms(fx t) { return t >> kFxBits; }
int to64(fx u) { return (to_px(u) + 512) >> 10; }
constexpr int kCols = kPullPlaces;

fx progress(int64_t e, int dur) { return (fx)std::clamp<int64_t>(dur > 0 ? e * kOne / dur : kOne, 0, kOne); }

int mul_a(int a, fx b) { return a * alpha256(b) >> 8; }

const Role& track_title() { return role::toastTitle; }

const Role& track_artist() { return role::toastArtist; }

fx col_x(int col) { return tok::edge + col * (tok::kb_keyW + tok::qpGutter); }

Rect box(fx x0, fx y0, fx x1, fx y1) { return {px(x0), px(y0), px(x1), px(y1)}; }

void centered(Canvas& c, Fonts& f, const char* t, Rect r, int a, PressGlow* glow)
{
    TextStyle s = role::listPrimary.style();
    s.tcase = Case::Upper;
    int base = r.y0 + (r.y1 - r.y0 - f.ascent(s.px) - f.descent(s.px)) / 2 + f.ascent(s.px);
    int x64 = (r.x0 + r.x1) * 32 - f.width64(s, t) / 2;
    if (glow)
        glow->draw(c, f, {{s, t, x64, base}}, 1, r, {}, 0);
    f.draw(c, s, t, x64, base, kWhite, a);
}

int corner_room64(Rect r) { return (r.x1 - r.x0 - 2 * px(tok::letterInsetX)) * 64; }

const char* corner_break(Fonts& f, const char* t, Rect r)
{
    return f.width64(role::sectionLabel.style(), t) > corner_room64(r) ? std::strchr(t, ' ') : nullptr;
}

const char* corner_word(Fonts& f, const PullTile& k, Rect r)
{
    int l = 0, e = 0;
    f.ink64(role::sectionLabel.style(), k.label, l, e);
    return k.brief && e - l > (r.x1 - r.x0 - 2) * 64 ? k.brief : k.label;
}

void corner(Canvas& c, Fonts& f, const char* t, Rect r, int a)
{
    TextStyle s = role::sectionLabel.style();
    Rect keep = c.clip();
    c.set_clip(r.intersect(keep));
    int w = f.width64(s, t), x64 = (r.x1 - px(tok::letterInsetX)) * 64 - w;
    if (w > corner_room64(r)) {
        int l = 0, e = 0;
        f.ink64(s, t, l, e);
        x64 = (r.x0 + r.x1) * 32 - (l + e) / 2;
    }
    f.draw(c, s, t, x64, r.y1 - px(tok::letterInsetBaseline), kWhite,
           mul_a(a, role::sectionLabel.alpha));
    c.set_clip(keep);
}

bool bare_icon(const PullTiles& t, PullFn f)
{
    return (f == PullFn::Bluetooth || f == PullFn::Wifi) && t.icon_of(f) == pull_tile(f).icon;
}

int grid_cols()
{
    return std::max(kCols, (int)((canvas_w() - 2 * tok::edge + tok::qpGutter) / (tok::kb_keyW + tok::qpGutter)));
}

int grid_rows(int cells) { return (cells + grid_cols() - 1) / grid_cols(); }

fx rows_h(int rows) { return rows * tok::kb_keyW + (rows - 1) * tok::qpGutter; }

const char* tab_word(int item)
{
    return item == PullDown::TabFunction ? "function" : item == PullDown::TabIcon ? "icon" : "open";
}

TextStyle tab_style()
{
    TextStyle s = role::listPrimary.style();
    s.tcase = Case::Upper;
    return s;
}

void frame_of(Canvas& c, Rect r, int b, uint32_t rgb)
{
    c.fill({r.x0, r.y0, r.x1, r.y0 + b}, rgb);
    c.fill({r.x0, r.y1 - b, r.x1, r.y1}, rgb);
    c.fill({r.x0, r.y0 + b, r.x0 + b, r.y1 - b}, rgb);
    c.fill({r.x1 - b, r.y0 + b, r.x1, r.y1 - b}, rgb);
}

template <class Put> void tile_glyphs(const PullTiles& t, Put put)
{
    for (PullFn f : t.fn) {
        int i = f == PullFn::None || bare_icon(t, f) ? -1 : t.icon_of(f);
        if (i < 0)
            continue;
        for (const char* n : kPullIcons[(size_t)i].part)
            if (n)
                put(n);
        if (f == PullFn::Repeat && i == pull_tile(f).icon)
            put("one");
        if (f == PullFn::Favorite && i == pull_tile(f).icon)
            put("heartBroken");
    }
}

}

PanelLook panel_hidden() { return {tok::motion_panelRise, 0}; }

int panel_open_ms()
{
    return std::max(ms(tok::motion_panelInDelay + tok::motion_panelIn),
                    ms(tok::motion_panelFadeDelay + tok::motion_panelFade));
}

int panel_close_ms() { return ms(tok::motion_panelOutFade - tok::motion_panelOutFadeLead); }

PanelLook panel_open(int64_t e, PanelLook from)
{
    fx rise = curve(Curve::Linear, progress(e - ms(tok::motion_panelInDelay), ms(tok::motion_panelIn)));
    fx fade = curve(Curve::EaseOut, progress(e - ms(tok::motion_panelFadeDelay), ms(tok::motion_panelFade)));
    return {fx_lerp(from.dy, 0, rise), fx_lerp(from.alpha, kOne, fade)};
}

PanelLook panel_close(int64_t e, PanelLook from)
{
    int64_t run = std::max<int64_t>(0, e + ms(tok::motion_panelOutLead));
    fx fade = progress(e + ms(tok::motion_panelOutFadeLead), ms(tok::motion_panelOutFade));
    return {from.dy + (fx)((int64_t)tok::motion_panelOutSpeed * run / 1000), fx_mul(from.alpha, kOne - fade)};
}

void PullDown::open(int64_t now)
{
    in_from_ = visible(now) ? look(now) : panel_hidden();
    in_at_ = now;
    fade_at_ = -1;
    shown_ = true;
    drawn_ok_ = false;
    edit_drop();
    press_.reset();
}

void PullDown::close(int64_t now)
{
    if (!shown_ || fade_at_ >= 0)
        return;
    out_from_ = look(now);
    fade_at_ = now;
}

PanelLook PullDown::look(int64_t now) const
{
    if (!shown_)
        return panel_hidden();
    PanelLook l = fade_at_ >= 0 ? panel_close(now - fade_at_, out_from_) : panel_open(now - in_at_, in_from_);
    const int out = ms(tok::motion_panelOutFade), in = ms(tok::motion_panelFade);
    const fx half = fx_div(fx_int(out), fx_int(out + in)), end = turn_to_ ? kOne : 0;
    fx t = kOne;
    switch (turn_) {
    case Turn::None:
        l.solid = edit_.on ? kOne : 0;
        return l;
    case Turn::Out:
        t = progress(now - turn_at_, out);
        l.low = fx_mul(low_from_, kOne - t);
        l.row = turn_row_ ? fx_lerp(row_from_, kOne, t) : fx_mul(row_from_, kOne - t);
        l.solid = fx_lerp(solid_from_, end, fx_mul(t, half));
        return l;
    case Turn::Wait:
        l.low = 0;
        l.row = turn_row_ ? kOne : 0;
        l.solid = fx_lerp(solid_from_, end, half);
        return l;
    case Turn::In:
        t = turn_fresh_ ? 0 : progress(now - turn_at_, in);
        l.low = fx_lerp(low_from_, kOne, curve(Curve::EaseOut, t));
        l.row = fx_lerp(row_from_, kOne, curve(Curve::EaseOut, t));
        l.solid = fx_lerp(solid_from_, end, turn_half_ ? half + fx_mul(t, kOne - half) : t);
        return l;
    }
    return l;
}

bool PullDown::turning(int64_t now) const
{
    return shown_ && turn_ != Turn::None &&
           (turn_ != Turn::In || turn_fresh_ || now < turn_at_ + ms(tok::motion_panelFade));
}

void PullDown::set(const Info& i)
{
    if (edit_.on && info_.edit.on && i.edit.on && i.offered != info_.offered) {
        const PullFn f = placed(info_, edit_.place);
        int at = -1;
        for (int k = 0; f != PullFn::None && k < kPullPlaces; k++)
            if (placed(i, k) == f)
                at = k;
        edit_.place = at < 0 ? edit_.place : (int8_t)at;
        edit_.icons = edit_.icons && at >= 0;
        if (turn_row_)
            turn_place_ = edit_.place;
    }
    info_ = i;
    if (edit_.on && i.edit.on)
        info_.edit = edit_;
}

void PullDown::edit_turn(bool on, int place, int64_t now)
{
    if (editing() == on)
        return;
    PanelLook l = look(now);
    turn_to_ = on;
    turn_icons_ = turn_row_ = turn_half_ = turn_fresh_ = false;
    turn_place_ = on ? (int8_t)place : edit_.on ? edit_.place : turn_place_;
    turn_at_ = now;
    low_from_ = l.low;
    row_from_ = l.row;
    solid_from_ = l.solid;
    turn_ = edit_.on == on ? Turn::In : Turn::Out;
}

void PullDown::edit_tab(bool icons, int64_t now)
{
    if (edit_.icons == icons || (turning(now) && !(turn_row_ && turn_ == Turn::In)))
        return;
    PanelLook l = look(now);
    turn_to_ = turn_row_ = true;
    turn_half_ = turn_fresh_ = false;
    turn_icons_ = icons;
    turn_place_ = edit_.place;
    press_.back = {};
    turn_at_ = now;
    low_from_ = l.low;
    row_from_ = l.row;
    solid_from_ = l.solid;
    turn_ = Turn::Out;
}

Rect PullDown::turn_stand() const
{
    Scope scope(Fit::Kept, "pull");
    const Rect r = edit_cell(Place + (turn_ == Turn::None ? edit_.place : turn_place_));
    return {r.x0, r.y0, r.x1, edit_split()};
}

bool PullDown::edit_due(int64_t now) const
{
    return turn_ == Turn::Out && !closing() && now >= turn_at_ + ms(tok::motion_panelOutFade);
}

void PullDown::edit_swap()
{
    edit_ = {turn_to_, turn_icons_ && placed(info_, turn_place_) != PullFn::None, turn_place_};
    turn_ = Turn::Wait;
    press_.reset();
}

void PullDown::edit_shown()
{
    if (turn_ != Turn::Wait)
        return;
    turn_ = Turn::In;
    turn_half_ = turn_fresh_ = true;
    low_from_ = 0;
    row_from_ = turn_row_ ? kOne : 0;
}

void PullDown::edit_start(int64_t now)
{
    if (turn_fresh_)
        turn_at_ = now;
    turn_fresh_ = false;
    if (turn_ == Turn::In && !turning(now))
        turn_ = Turn::None;
}

bool PullDown::moving(int64_t now) const
{
    if (!shown_)
        return false;
    return now < in_at_ + panel_open_ms() || (fade_at_ >= 0 && now < fade_at_ + panel_close_ms()) || turning(now) ||
           press_.stale(now);
}

Rect PullDown::damage(int64_t now) const
{
    if (shown_ && (now < in_at_ + panel_open_ms() || fade_at_ >= 0 || turning(now)))
        return kScreen;
    return dirty(now).unite(lit_dirty(now));
}

Rect PullDown::dirty(int64_t now) const
{
    Rect parts[kDirty], d;
    for (int i = 0, n = dirty(now, parts); i < n; i++)
        d = d.unite(parts[i]);
    return d;
}

int PullDown::dirty(int64_t, Rect* out) const
{
    Scope scope(Fit::Kept, "pull");
    if (!shown_)
        return 0;
    if (!drawn_ok_ || !drawn_.same_form(info_)) {
        out[0] = kScreen;
        return 1;
    }
    if (info_.edit.on)
        return edit_dirty(out);
    int n = 0;
    if (!(drawn_.status == info_.status))
        out[n++] = status_box();
    for (int i = 0; i < kPanelItems; i++)
        if ((i == Track || has(i)) && value_changed(i))
            out[n++] = box_of(i).intersect(kScreen);
    return n;
}

Rect PullDown::lit_box(Fonts& f, int64_t now) const
{
    Scope scope(Fit::Kept, "pull");
    Rect r;
    for (int i : {press_.on.item, press_.back.item})
        if (shown_ && has(i) && press_.lit(i, now) > 0)
            r = r.unite(i == Track ? track_lit(f) : box_of(i));
    return r.intersect(kScreen);
}

bool PullDown::lit_same(int64_t a, int64_t b) const
{
    for (int i : {press_.on.item, press_.back.item})
        if (i >= 0 && (press_.lit(i, a) != press_.lit(i, b) || press_.ring(i, a) != press_.ring(i, b) ||
                       press_step(press_.scale(i, a)) != press_step(press_.scale(i, b)) ||
                       press_.framed(i, a) != press_.framed(i, b)))
            return false;
    return true;
}

bool PullDown::lit_lasts(int64_t now) const
{
    for (int i : {press_.on.item, press_.back.item})
        if (i >= 0 && press_.lit(i, now) == 0 && !press_.framed(i, now))
            return false;
    return true;
}

int PullDown::track_inks(Fonts& f, Rect* out, Rect& text, bool& whole) const
{
    GlowText t[2];
    track_texts(f, t, text);
    int n = 0;
    whole = true;
    for (int i : {1, 0}) {
        if (t[i].s.empty())
            continue;
        bool inked = false;
        out[n++] = line_ink_box(f, t[i], &inked);
        whole = whole && inked;
    }
    return n;
}

Rect PullDown::track_lit(Fonts& f) const
{
    Rect lines[2], text, u;
    bool whole = false;
    int n = track_inks(f, lines, text, whole);
    for (int i = 0; i < n; i++)
        u = u.unite(lines[i]);
    return u.empty() ? u : u.grow(px(tok::pressGlowDilate) + px(tok::pressGlow) + 2).intersect(box_of(Track));
}

Rect PullDown::lit_reach(LitFit fit)
{
    Scope scope(Fit::Kept, "pull");
    PullDown p;
    int w = 0, h = 0;
    auto put = [&](Rect b) {
        b = b.intersect(kScreen);
        w = std::max(w, b.x1 - b.x0);
        h = std::max(h, b.y1 - b.y0);
    };
    fx top = p.grid_top(), row2 = top + tok::kb_keyW + tok::qpGutter;
    if (fit == LitAll || fit == LitOne) {
        for (int c = 0; c < kCols; c++)
            for (fx y : {top, row2})
                put(box(col_x(c), y, col_x(c) + tok::kb_keyW, y + tok::kb_keyW));
        for (int i : {Prev, Play, Next})
            put(p.box_of(i));
    }
    if (fit == LitAll || fit == LitTwo) {
        put(p.box_of(Brightness));
        for (int c = 0; c + 1 < kCols; c++)
            for (fx y : {top, row2})
                put(box(col_x(c), y, col_x(c + 1) + tok::kb_keyW, y + tok::kb_keyW));
    }
    if (fit == LitAll)
        put(p.box_of(Track));
    return {0, 0, w, h};
}

Rect PullDown::status_box() const
{
    return {std_px(kNpStatus.left) + px(kNpStatus.gap), 0, kPortraitW, px(2 * kNpStatus.top + kNpStatus.height)};
}

int PullDown::item_rects(Fonts& f, GlyphCache& g, Rect* out) const
{
    Scope scope(Fit::Kept, "pull");
    int n = 0, ex = 0, eb = 0;
    auto put = [&](Rect r) {
        r = r.intersect(kScreen);
        if (!r.empty())
            out[n++] = r;
    };
    put(exit_box(f, ex, eb));
    for (int i = Bluetooth; i <= Brightness; i++)
        if (has(i))
            put(box_of(i));
    int cx = kPortraitW / 2, ry = px(ring_y()), gpx = px(tok::overlayGlyph);
    for (int i : {Prev, Next}) {
        const Coverage& cv = g.glyph(i == Prev ? "previous" : "next", gpx);
        int x0 = cx + (i - Play) * px(tok::overlayGlyphOffset) - cv.w / 2, y0 = ry - cv.h / 2;
        put(cv.w > 0 ? Rect{x0, y0, x0 + cv.w, y0 + cv.h}.grow(1) : box_of(i));
    }
    put(cell(Play).grow(1));
    Rect lines[2], text;
    bool whole = false;
    int nl = track_inks(f, lines, text, whole);
    if (whole && bidi_plain(info_.title, Dir::Auto) && bidi_plain(info_.artist, Dir::Auto)) {
        for (int i = 0; i < nl; i++)
            put(lines[i].intersect(text));
        return n;
    }
    GlowText t[2];
    track_texts(f, t, text);
    Rect u;
    int above = 0, below = 0;
    for (int i : {1, 0}) {
        if (t[i].s.empty())
            continue;
        int up = f.ascent(t[i].st.px), down = f.descent(t[i].st.px);
        above = u.empty() ? up + down : above;
        below = up + down;
        u = u.unite(Rect{text.x0, t[i].base - up, text.x1, t[i].base + down});
    }
    if (!u.empty())
        put(Rect{u.x0, u.y0 - above, u.x1, u.y1 + below}.intersect(text));
    return n;
}

Rect PullDown::lit_dirty(int64_t now) const
{
    Scope scope(Fit::Kept, "pull");
    Rect d;
    for (int i = 0; shown_ && i < kItems; i++)
        if (has(i) && (press_.lit(i, now) != drawn_lit_[i] || press_.stale(i, now)))
            d = d.unite(box_of(i));
    return d;
}

void PullDown::lit_mark(int64_t now)
{
    for (int i = 0; i < kItems; i++)
        drawn_lit_[i] = press_.lit(i, now);
    for (int i : {press_.on.item, press_.back.item})
        if (i >= 0)
            glow_of(i, press_.look(i, now), now);
}

int64_t PullDown::next_change(int64_t now) const
{
    int64_t w = -1;
    for (const PressSlots::Slot* s : {&press_.on, &press_.back}) {
        int64_t t = s->item < 0 ? -1 : s->p.moving(now) ? now + 1 : s->p.due(now);
        if (t > now && (w < 0 || t < w))
            w = t;
    }
    return w;
}

bool PullDown::value_changed(int item) const
{
    switch (item) {
    case Bluetooth:
        return drawn_.bt_on != info_.bt_on;
    case Wifi:
        return drawn_.wifi != info_.wifi || drawn_.wifi_on != info_.wifi_on;
    case Gain:
        return drawn_.gain != info_.gain;
    case Sleep:
        return shows_value(Sleep) ? drawn_.sleep != info_.sleep : (drawn_.lit ^ info_.lit) >> Sleep & 1;
    case Dimmer:
        return drawn_.dimmer != info_.dimmer;
    case Brighter:
        return drawn_.brighter != info_.brighter;
    case Brightness:
        return drawn_.brightness != info_.brightness;
    case Play:
        return drawn_.playing != info_.playing;
    case Track:
        return retitled(drawn_);
    case Repeat:
        return ((drawn_.lit ^ info_.lit) >> Repeat & 1) || drawn_.repeat_one != info_.repeat_one;
    case Favorite:
        return ((drawn_.lit ^ info_.lit) >> Favorite & 1) || drawn_.disliked != info_.disliked;
    default:
        return item < Dimmer && ((drawn_.lit ^ info_.lit) >> item & 1);
    }
}

bool PullDown::offered(int item) const
{
    switch (item) {
    case Bluetooth:
        return info_.has_bt;
    case Wifi:
        return board::kHasWifi;
    case Gain:
        return !info_.gain.empty();
    case Sleep:
        return true;
    default:
        return item >= 0 && item < Dimmer && (info_.offered >> item & 1);
    }
}

bool PullDown::has(int item) const
{
    if (info_.edit.on || item >= Place)
        return face(item, info_).there;
    if (item < Dimmer)
        return offered(item) && info_.tiles.place((PullFn)item) >= 0;
    switch (item) {
    case Dimmer:
    case Brighter:
    case Brightness:
        return info_.has_light;
    case Track:
        return info_.np;
    default:
        return item < kItems;
    }
}

int PullDown::slot(int item) const
{
    int at = info_.tiles.place((PullFn)item), s = 0;
    for (int i = 0; i < at; i++)
        s += info_.tiles.fixed() || offered((int)info_.tiles.fn[(size_t)i]);
    return s;
}

bool PullDown::own_icon(int item) const
{
    return info_.tiles.icon_of((PullFn)item) == pull_tile((PullFn)item).icon;
}

bool PullDown::shows_value(int item) const { return info_.tiles.icon_of((PullFn)item) < 0; }

bool PullDown::on(int item) const
{
    switch (item) {
    case Bluetooth:
        return info_.bt_on;
    case Wifi:
        return info_.wifi_on;
    case Favorite:
        return (info_.lit >> Favorite & 1) && (own_icon(Favorite) || !info_.disliked);
    default:
        return info_.lit >> item & 1;
    }
}

fx PullDown::grid_top() const { return tok::qpFirstBaseline + tok::qpContentDrop; }

fx PullDown::ring_y() const { return canvas_h() - tok::overlayBottomMargin - tok::overlayRing / 2; }

fx PullDown::track_top() const { return grid_top() + 2 * tok::kb_keyW + tok::qpGutter; }

Rect PullDown::exit_box(Fonts& f, int& x64, int& base) const
{
    TextStyle ls = role::overlayLabel.style();
    x64 = to64(tok::edge);
    base = px(tok::edge) + f.ascent(ls.px);
    Rect label{x64 >> 6, base - f.ascent(ls.px), (x64 + f.width64(ls, "exit") + 63) >> 6, base + f.descent(ls.px)};
    return label.grow(2);
}

void PullDown::track_texts(Fonts& f, GlowText (&t)[2], Rect& text) const
{
    const TextStyle st[2] = {track_title().style(), track_artist().style()};
    const std::string* s[2] = {&info_.title, &info_.artist};
    int room64 = to64(canvas_w() - tok::edge) - to64(tok::edge);
    int base = px(ring_y() - tok::overlayRing / 2 - tok::gutter) - f.descent(st[0].px);
    for (int i = 0; i < 2; i++) {
        t[i].st = st[i];
        t[i].s = one_line(f, st[i], *s[i], room64);
        t[i].x64 = to64(tok::edge);
        t[i].base = base - i * px(tok::overlayTextPitch);
    }
    text = Rect{px(tok::edge), px(track_top()), px(canvas_w() - tok::edge), kPortraitH};
}

Rect PullDown::cell(int item) const
{
    if (item >= Place)
        return edit_cell(item);
    fx top = grid_top(), w = tok::kb_keyW;
    fx row2 = top + w + tok::qpGutter;
    if (item < Dimmer) {
        fx x = col_x(slot(item));
        return box(x, top, x + w, top + w);
    }
    switch (item) {
    case Dimmer:
        return box(col_x(0), row2, col_x(0) + w, row2 + w);
    case Brighter:
        return box(col_x(kCols - 1), row2, col_x(kCols - 1) + w, row2 + w);
    case Brightness:
        return value_box();
    case Track: {
        fx y1 = ring_y() - tok::overlayRing / 2 - tok::gutter;
        return box(tok::edge, y1 - tok::overlayTextPitch - role::toastTitle.size, canvas_w() - tok::edge, y1);
    }
    default: {
        fx cx = canvas_w() / 2 + (item - Play) * tok::overlayGlyphOffset, r = tok::overlayRing / 2;
        return box(cx - r, ring_y() - r, cx + r, ring_y() + r);
    }
    }
}

Rect PullDown::box_of(int item) const
{
    if (item >= Place)
        return edit_cell(item);
    switch (item) {
    case Prev:
    case Next:
        return cell(item).grow(1);
    case Play:
        return cell(item).grow(ring_halo(px(tok::overlayRing)) + 1);
    case Track: {
        Rect b = box(tok::edge, track_top(), canvas_w() - tok::edge, ring_y() - tok::overlayRing / 2);
        return b.grow(px(tok::pressGlowDilate) + px(tok::pressGlow) + 1);
    }
    default:
        return cell(item);
    }
}

bool PullDown::clip(Canvas& c, Rect b, Rect d) const
{
    c.set_clip((inset_ < 0 ? kScreen : b.grow(-inset_)).intersect(d));
    return !c.clip().empty();
}

Rect PullDown::value_box() const
{
    fx row2 = grid_top() + tok::kb_keyW + tok::qpGutter;
    return box(col_x(1), row2, col_x(kCols - 1) - tok::qpGutter, row2 + tok::kb_keyW);
}

int PullDown::hit(fx x, fx y) const
{
    int px_x = fx_round(to_px(x)), px_y = fx_round(to_px(y));
    Scope scope(Fit::Kept, "pull");
    for (int i = 0; i < kItems; i++) {
        if (!has(i))
            continue;
        Rect r = cell(i);
        if (px_x >= r.x0 && px_x < r.x1 && px_y >= r.y0 && px_y < r.y1)
            return i;
    }
    return -1;
}

bool PullDown::center(int item, fx& x, fx& y) const
{
    if (!has(item))
        return false;
    Rect r;
    {
        Scope scope(Fit::Kept, "pull");
        r = cell(item);
    }
    x = fx_div(fx_int(r.x0 + r.x1) / 2, ppu());
    y = fx_div(fx_int(r.y0 + r.y1) / 2, ppu());
    return true;
}

PressGlow* PullDown::glow_of(int item, fx lit, int64_t now)
{
    if (item == press_.on.item)
        return glow_.follow(item, lit, press_.framed(item, now));
    return item == press_.back.item ? back_glow_.follow(item, lit, press_.framed(item, now)) : nullptr;
}

void PullDown::draw_tile(Canvas& c, Fonts& f, GlyphCache& g, int item, int64_t now, bool press)
{
    Rect t = cell(item);
    fx lit = press ? press_.look(item, now) : 0;
    c.fill_aa(Rect64::of(t, Zoom{}), tok::color_tile, 256);
    int gpx = px(tok::overlayGlyph), cx = (t.x0 + t.x1) / 2, cy = (t.y0 + t.y1) / 2;
    PressGlow* glow = press ? glow_of(item, lit, now) : nullptr;
    if (item < Dimmer && !shows_value(item) && !bare_icon(info_.tiles, (PullFn)item)) {
        draw_icon(c, f, g, item, t, lit);
        return;
    }
    switch (item) {
    case Bluetooth:
        draw_glyph_press(c, g, "bluetooth", gpx, cx, cy, lit, 256);
        draw_centered(c, g.glyph("bluetooth", gpx), cx, cy, kWhite,
                      alpha256(info_.bt_on ? tok::alpha_full : tok::alpha_low));
        break;
    case Wifi:
        for (const char* n : {"wifiDot", "wifiArc1", "wifiArc2"})
            draw_glyph_press(c, g, n, gpx, cx, cy, lit, 256);
        draw_wifi(c, g, gpx, cx, cy, info_.wifi_on ? info_.wifi : -1,
                  alpha256(info_.wifi_on ? tok::alpha_full : tok::alpha_low));
        break;
    case Gain:
        centered(c, f, info_.gain.c_str(), t, alpha256(role::listPrimary.alpha), glow);
        corner(c, f, "gain", t, 256);
        break;
    case Sleep:
        centered(c, f, info_.sleep.c_str(), t, alpha256(role::listPrimary.alpha), glow);
        corner(c, f, "bedtime", t, 256);
        break;
    case Dimmer:
    case Brighter: {
        bool on = item == Dimmer ? info_.dimmer : info_.brighter;
        const char* n = item == Dimmer ? "minus" : "plus";
        draw_glyph_press(c, g, n, gpx, cx, cy, lit, 256);
        draw_centered(c, g.glyph(n, gpx), cx, cy, kWhite, alpha256(on ? tok::alpha_full : tok::alpha_low));
        break;
    }
    default:
        break;
    }
}

void PullDown::draw_parts(Canvas& c, GlyphCache& g, std::array<const char*, 3> part, int cx, int cy, fx lit, int a)
{
    int gpx = px(tok::overlayGlyph);
    for (const char* n : part)
        if (n)
            draw_glyph_press(c, g, n, gpx, cx, cy, lit, 256);
    for (const char* n : part)
        if (n)
            draw_centered(c, g.glyph(n, gpx), cx, cy, kWhite, a);
}

void PullDown::draw_icon(Canvas& c, Fonts& f, GlyphCache& g, int item, Rect t, fx lit)
{
    const char* word = corner_word(f, pull_tile((PullFn)item), t);
    const char* gap = corner_break(f, word, t);
    int pitch = gap ? role::sectionLabel.style().px : 0, gpx = px(tok::overlayGlyph);
    int cx = (t.x0 + t.x1) / 2, cy = (t.y0 + t.y1) / 2 - pitch;
    int a = alpha256(on(item) ? tok::alpha_full : tok::alpha_low);
    std::array<const char*, 3> part = kPullIcons[(size_t)info_.tiles.icon_of((PullFn)item)].part;
    if (item == Favorite && own_icon(item) && info_.disliked)
        part[0] = "heartBroken";
    draw_parts(c, g, part, cx, cy, lit, a);
    if (item == Repeat && own_icon(item) && info_.repeat_one)
        draw_centered(c, g.glyph("one", gpx), cx - gpx * 11 / 160, cy, kWhite, a);
    if (gap)
        corner(c, f, std::string(word, gap).c_str(), {t.x0, t.y0, t.x1, t.y1 - pitch}, 256);
    corner(c, f, gap ? gap + 1 : word, t, 256);
}

bool PullDown::valued(const Info& i, PullFn f)
{
    return f == PullFn::Sleep || (f == PullFn::Gain && !i.gain.empty());
}

bool PullDown::fn_on(const Info& i, int fn, bool own)
{
    switch (fn) {
    case Bluetooth:
        return i.bt_on;
    case Wifi:
        return i.wifi_on;
    case Favorite:
        return (i.lit >> Favorite & 1) && (own || !i.disliked);
    default:
        return i.lit >> fn & 1;
    }
}

PullFn PullDown::fn_at(const Info& i, int cell)
{
    for (int f = 0; f < (int)PullFn::Count; f++)
        if ((i.offered >> f & 1) && cell-- == 0)
            return (PullFn)f;
    return PullFn::None;
}

int PullDown::cells(const Info& i)
{
    if (i.edit.icons)
        return (int)std::size(kPullIcons) + valued(i, placed(i, i.edit.place));
    int n = 1;
    for (int f = 0; f < (int)PullFn::Count; f++)
        n += i.offered >> f & 1;
    return n;
}

PullFn PullDown::cell_fn(int cell) const { return fn_at(info_, cell); }

int PullDown::cell_icon(int cell) const
{
    return cell < (int)std::size(kPullIcons) ? cell : -1;
}

PullDown::Face PullDown::face(int item, const Info& i)
{
    Face k;
    if (!i.edit.on || item < Place)
        return k;
    const PullFn now = placed(i, i.edit.place);
    if (item < Cell) {
        k.there = item != Open || now == PullFn::Bluetooth || now == PullFn::Wifi;
        k.framed = item == TabFunction ? !i.edit.icons : item == TabIcon ? i.edit.icons : item - Place == i.edit.place;
        k.low = item == TabIcon ? now == PullFn::None : item < TabFunction && !k.framed;
        if (item >= TabFunction)
            return k;
    } else if (item - Cell >= cells(i)) {
        return k;
    }
    k.there = true;
    if (item >= Cell && i.edit.icons) {
        int at = item - Cell < (int)std::size(kPullIcons) ? item - Cell : -1;
        k.fn = -2;
        k.icon = (int8_t)at;
        k.framed = at == i.tiles.icon_of(now);
        k.on = true;
        if (at < 0)
            k.value = now == PullFn::Gain ? i.gain : i.sleep;
        return k;
    }
    PullFn f = item < TabFunction ? placed(i, item - Place) : fn_at(i, item - Cell);
    if (item >= Cell)
        k.framed = f == now;
    k.fn = (int8_t)f;
    k.empty = f == PullFn::None && item < TabFunction;
    if (f == PullFn::None)
        return k;
    k.icon = (int8_t)(item < TabFunction ? i.tiles.icon_of(f) : pull_tile(f).icon);
    bool own = k.icon == pull_tile(f).icon;
    k.on = fn_on(i, (int)f, own);
    if (k.icon < 0)
        k.value = f == PullFn::Gain ? i.gain : i.sleep;
    if (f == PullFn::Wifi && own)
        k.level = i.wifi_on ? i.wifi : -1;
    k.form = own && ((f == PullFn::Repeat && i.repeat_one) || (f == PullFn::Favorite && i.disliked));
    return k;
}

int PullDown::edit_dirty(Rect* out) const
{
    int n = 0;
    for (int i = Place; i < kItems; i++) {
        if (face(i, drawn_) == face(i, info_))
            continue;
        Rect r = edit_cell(i);
        if (n == kEditRects)
            out[n - 1] = out[n - 1].unite(r);
        else
            out[n++] = r;
    }
    return n;
}

int PullDown::edit_split()
{
    Scope scope(Fit::Kept, "pull");
    return px(tok::qpFirstBaseline + tok::qpContentDrop + tok::kb_keyW) + 1;
}

int PullDown::edit_top() const
{
    Scope scope(Fit::Kept, "pull");
    return px(grid_top());
}

int PullDown::place_at(fx x, fx y) const
{
    int px_x = fx_round(to_px(x)), px_y = fx_round(to_px(y));
    Scope scope(Fit::Kept, "pull");
    for (int i = 0; i < kPullPlaces; i++) {
        Rect r = edit_cell(Place + i);
        if (px_x >= r.x0 && px_x < r.x1 && px_y >= r.y0 && px_y < r.y1)
            return i;
    }
    return -1;
}

fx PullDown::tabs_top() const
{
    fx y = grid_top() + tok::kb_keyW;
    fx room = canvas_h() - tok::edge / 2 - y - 2 * tok::gutter - role::listPrimary.size;
    return y + (rows_h(grid_rows(kPullCells)) <= room ? tok::gutter : tok::gutter / 2);
}

Rect PullDown::edit_cell(int item) const
{
    const fx w = tok::kb_keyW, pitch = w + tok::qpGutter, top = grid_top(), tabs = tabs_top();
    const fx grid = 2 * tabs - top - w + role::listPrimary.size;
    if (item < TabFunction)
        return box(col_x(item - Place), top, col_x(item - Place) + w, top + w);
    if (item == TabFunction)
        return box(tok::edge, top + w, tok::edge + pitch * 3 / 2, grid);
    if (item == TabIcon)
        return box(tok::edge + pitch * 3 / 2, top + w, tok::edge + pitch * 5 / 2, grid);
    if (item == Open)
        return box(canvas_w() - tok::edge - w, top + w, canvas_w() - tok::edge, grid);
    int rows = grid_rows(cells(info_)), at = item - Cell;
    fx h = std::min<fx>(w, (canvas_h() - tok::edge / 2 - grid - (rows - 1) * tok::qpGutter) / rows);
    fx x = col_x(at % grid_cols()), y = grid + at / grid_cols() * (h + tok::qpGutter);
    return box(x, y, x + w, y + h);
}

void PullDown::draw_face(Canvas& c, Fonts& f, GlyphCache& g, Rect t, const Face& k, fx lit, PressGlow* glow)
{
    const int al = k.low ? alpha256(tok::alpha_low) : 256, cx = (t.x0 + t.x1) / 2, gpx = px(tok::overlayGlyph);
    if (k.empty) {
        if (!k.framed)
            frame_of(c, t, 1, tok::color_tile);
        draw_parts(c, g, {"plus"}, cx, (t.y0 + t.y1) / 2, lit, alpha256(k.framed ? tok::alpha_full : tok::alpha_low));
    } else {
        c.fill_aa(Rect64::of(t, Zoom{}), tok::color_tile, 256);
        const PullTile* tile = k.fn >= 0 ? &pull_tile((PullFn)k.fn) : nullptr;
        const bool own = tile && k.icon == tile->icon;
        const bool bare = own && (k.fn == Bluetooth || k.fn == Wifi);
        const char* word = !tile ? (k.fn == (int)PullFn::None ? "none" : "") : bare ? "" : corner_word(f, *tile, t);
        const char* gap = *word ? corner_break(f, word, t) : nullptr;
        const int pitch = gap ? role::sectionLabel.style().px : 0;
        const int cy = (k.fn == -2 ? (t.y0 + t.y1) / 2 : t.y1 - px(tok::kb_keyW) / 2) - pitch;
        const int a = mul_a(alpha256(k.on ? tok::alpha_full : tok::alpha_low), k.low ? tok::alpha_low : kOne);
        if (!k.value.empty()) {
            centered(c, f, k.value.c_str(), {t.x0, cy - (t.y1 - t.y0) / 2, t.x1, cy + (t.y1 - t.y0) / 2}, al, glow);
        } else if (k.fn == Wifi && own) {
            for (const char* n : {"wifiDot", "wifiArc1", "wifiArc2"})
                draw_glyph_press(c, g, n, gpx, cx, cy, lit, 256);
            draw_wifi(c, g, gpx, cx, cy, k.level, a);
        } else if (k.icon >= 0) {
            std::array<const char*, 3> part = kPullIcons[(size_t)k.icon].part;
            if (k.fn == Favorite && k.form)
                part[0] = "heartBroken";
            draw_parts(c, g, part, cx, cy, lit, a);
            if (k.fn == Repeat && k.form)
                draw_centered(c, g.glyph("one", gpx), cx - gpx * 11 / 160, cy, kWhite, a);
        }
        if (gap)
            corner(c, f, std::string(word, gap).c_str(), {t.x0, t.y0, t.x1, t.y1 - pitch}, al);
        if (*word)
            corner(c, f, gap ? gap + 1 : word, t, al);
    }
    if (k.framed)
        frame_of(c, t, px(tok::focus_border), accent_off() ? kWhite : accent(Scheme::Dark));
}

void PullDown::draw_edit(Canvas& c, Fonts& f, GlyphCache& g, int64_t now, Rect d, bool press)
{
    for (int i = Place; i < kItems; i++) {
        Face k = face(i, info_);
        Rect t = edit_cell(i);
        if (!k.there || !clip(c, t, d))
            continue;
        fx lit = press ? press_.look(i, now) : 0;
        PressGlow* glow = press ? glow_of(i, lit, now) : nullptr;
        if (i < TabFunction || i >= Cell) {
            draw_face(c, f, g, t, k, lit, glow);
            continue;
        }
        TextStyle s = tab_style();
        int x64 = to64(tok::edge), base = px(tabs_top()) + f.ascent(s.px);
        if (i == TabIcon)
            x64 += f.width64(s, tab_word(TabFunction)) + to64(tok::gutter) * 2;
        else if (i == Open)
            x64 = to64(canvas_w() - tok::edge) - f.width64(s, tab_word(Open));
        if (glow && !k.low)
            glow->draw(c, f, {{s, tab_word(i), x64, base}}, 1, t, {}, 0);
        f.draw(c, s, tab_word(i), x64, base, kWhite,
               alpha256(i == Open || k.framed ? tok::alpha_full : tok::alpha_low));
    }
}

void PullDown::draw_player(Canvas& c, Fonts& f, GlyphCache& g, int64_t now, Rect d, bool press)
{
    int cx = kPortraitW / 2, ry = px(ring_y()), gpx = px(tok::overlayGlyph);
    for (int i : {Prev, Next}) {
        if (!clip(c, box_of(i), d))
            continue;
        const char* n = i == Prev ? "previous" : "next";
        int gx = cx + (i - Play) * px(tok::overlayGlyphOffset);
        draw_glyph_press(c, g, n, gpx, gx, ry, press ? press_.look(i, now) : 0, 256);
        draw_centered(c, g.glyph(n, gpx), gx, ry, kWhite, 256);
    }
    if (clip(c, box_of(Play), d)) {
        int ring = px(tok::overlayRing), stroke = px(tok::ringStrokeFocused);
        draw_ring_press(c, g, ring, stroke, cx, ry, press ? press_.look(Play, now) : 0, 256);
        draw_centered(c, g.ring(ring, stroke), cx, ry, kWhite, 256);
        draw_centered(c, g.glyph(info_.playing ? "pause" : "play", ring / 2), cx, ry, kWhite, 256);
    }
    if (!clip(c, box_of(Track), d))
        return;
    GlowText t[2];
    Rect text;
    track_texts(f, t, text);
    fx tl = press ? press_.look(Track, now) : 0;
    PressGlow* tg = press ? glow_of(Track, tl, now) : nullptr;
    if (tg) {
        size_t n = 0;
        for (const GlowText& l : t)
            if (!l.s.empty())
                track_glow_[n++] = l;
        tg->draw(c, f, track_glow_, n, text, {}, 0);
    }
    draw_clipped(c, f, t[0].st, t[0].s, t[0].x64, t[0].base, alpha256(track_title().alpha), text, {}, kWhite);
    draw_clipped(c, f, t[1].st, t[1].s, t[1].x64, t[1].base, alpha256(track_artist().alpha), text, {}, kWhite);
}

void PullDown::warm_track(const std::string& artist, const std::string& title, bool buckets, std::vector<WarmText>& out)
{
    Scope scope(Fit::Kept, "pull");
    const std::pair<TextStyle, const std::string*> lines[] = {{track_title().style(), &title},
                                                              {track_artist().style(), &artist}};
    for (const auto& l : lines) {
        int n = buckets ? Fonts::press_buckets(l.first.px) : 0;
        for (int b = 0; b <= n; b++)
            warm_add(out, l.first, *l.second, b);
    }
}

void PullDown::warm_labels(const PullTiles& tiles, std::vector<WarmText>& out)
{
    Scope scope(Fit::Kept, "pull");
    for (PullFn f : tiles.fn)
        if (f != PullFn::None && !bare_icon(tiles, f))
            warm_add(out, role::sectionLabel.style(), pull_tile(f).label);
}

void PullDown::warm_edit(std::vector<WarmText>& out)
{
    Scope scope(Fit::Kept, "pull");
    for (const PullTile& k : kPullTiles)
        warm_add(out, role::sectionLabel.style(), k.label);
    warm_add(out, role::sectionLabel.style(), "none");
    for (int i : {TabFunction, TabIcon, Open})
        warm_add(out, tab_style(), tab_word(i));
}

void PullDown::icons(std::vector<Icon>& out, const PullTiles& tiles)
{
    Scope scope(Fit::Kept, "pull");
    int gpx = px(tok::overlayGlyph), ring = px(tok::overlayRing);
    status_icons(out, kNpStatus);
    for (const char* n : {"bluetooth", "minus", "plus", "previous", "next"})
        out.push_back({n, gpx});
    wifi_icons(out, gpx);
    out.push_back({nullptr, ring, px(tok::ringStrokeFocused)});
    for (const char* n : {"play", "pause"})
        out.push_back({n, ring / 2});
    tile_glyphs(tiles, [&](const char* n) { out.push_back({n, gpx}); });
    for (const PullIcon& k : kPullIcons)
        for (const char* n : k.part)
            if (n)
                out.push_back({n, gpx});
}

void PullDown::press_icons(std::vector<Icon>& out, const PullTiles& tiles)
{
    Scope scope(Fit::Kept, "pull");
    int gpx = px(tok::overlayGlyph), ring = px(tok::overlayRing), stroke = px(tok::ringStrokeFocused);
    int in = ring - 2 * stroke;
    for (const char* n : {"bluetooth", "minus", "plus", "previous", "next", "wifiDot", "wifiArc1", "wifiArc2"})
        out.push_back({n, gpx, px(tok::pressGlowDilate), kOne, px(tok::pressGlow)});
    out.push_back({nullptr, ring, stroke, kOne, ring_halo(ring)});
    if (in > 0)
        out.push_back({nullptr, in, in / 2});
    tile_glyphs(tiles, [&](const char* n) {
        out.push_back({n, gpx, px(tok::pressGlowDilate), kOne, px(tok::pressGlow)});
    });
    for (const PullIcon& k : kPullIcons)
        for (const char* n : k.part)
            if (n)
                out.push_back({n, gpx, px(tok::pressGlowDilate), kOne, px(tok::pressGlow)});
}

void PullDown::mark_drawn()
{
    drawn_ok_ = true;
    drawn_ = info_;
}

void PullDown::render(Canvas& c, Fonts& f, GlyphCache& g, int64_t now, Rect d, bool press)
{
    Scope scope(Fit::Kept, "pull");
    d = d.intersect(kScreen);
    c.set_clip(d);
    c.ground(d, tok::key_layer);
    if (!press)
        mark_drawn();
    TextStyle ls = role::overlayLabel.style();
    int ex = 0, eb = 0;
    if (clip(c, exit_box(f, ex, eb), d))
        f.draw(c, ls, "exit", ex, eb, kWhite, alpha256(info_.edit.on ? tok::alpha_full : tok::overlayDim));
    if (info_.edit.on) {
        draw_edit(c, f, g, now, d, press);
        return;
    }
    const StatusLook& s = info_.status;
    if (clip(c, status_box(), d))
        draw_status(c, f, g, s.battery, s.play, 256, s.bt, s.clock, s.percent, s.wifi,
                    s.volume, kNpStatus, s.link, kWhite);
    for (int i = Bluetooth; i <= Brighter; i++)
        if (has(i) && clip(c, box_of(i), d))
            draw_tile(c, f, g, i, now, press);
    Rect v = value_box();
    if (has(Brightness) && clip(c, v, d)) {
        c.fill_aa(Rect64::of(v, Zoom{}), tok::color_tile, 256);
        fx lit = press ? press_.look(Brightness, now) : 0;
        PressGlow* glow = press ? glow_of(Brightness, lit, now) : nullptr;
        std::string pct = std::to_string(info_.brightness) + "%";
        centered(c, f, pct.c_str(), v, alpha256(role::listPrimary.alpha), glow);
        corner(c, f, "brightness", v, 256);
    }
    draw_player(c, f, g, now, d, press);
}

}
