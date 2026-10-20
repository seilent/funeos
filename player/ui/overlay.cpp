#include "overlay.h"

#include <algorithm>

#include "accent.h"
#include "rows.h"
#include "size.h"

namespace fd {

namespace {

constexpr int to64(fx u) { return (to_px(u) + 512) >> 10; }
constexpr int kSlots = tok::jumpCols >> kFxBits;
constexpr int kExitCells = tok::jumpExitCells >> kFxBits;

int px64(pos64 u) { return (int)((((u * tok::u) >> kFxBits) + kHalf) >> kFxBits); }

void border(Canvas& c, Rect t, int bw, uint32_t rgb, int a)
{
    c.blend({t.x0, t.y0, t.x1, t.y0 + bw}, rgb, a);
    c.blend({t.x0, t.y1 - bw, t.x1, t.y1}, rgb, a);
    c.blend({t.x0, t.y0 + bw, t.x0 + bw, t.y1 - bw}, rgb, a);
    c.blend({t.x1 - bw, t.y0 + bw, t.x1, t.y1 - bw}, rgb, a);
}

}

void Menu::open(Form f, const std::string& title, const std::vector<std::string>& items, int64_t now, bool read_only,
                int mixed_row, bool mixed_title, int lead)
{
    form_ = f;
    read_only_ = read_only;
    value_ = wrap_ = cells_ = false;
    mark_ = edit_ = -1;
    values_.clear();
    mixed_.clear();
    swatches_.clear();
    pin_ = 0;
    mixed_title_ = mixed_title;
    mixed_row_ = mixed_row;
    lead_ = read_only ? 0 : std::clamp(lead, 0, std::max(0, (int)items.size() - 1));
    title_ = title;
    model_.items = items;
    list_.attach(&model_, sz().settingsPitch, 0, sz().settingsPitch * (int)items.size());
    list_.set_focus(lead_, 0, now, false);
    first_ = 0;
    shown_ = (int)items.size();
}

void Menu::value(int focus, int mark, bool wrap, int64_t now)
{
    value_ = true;
    mark_ = mark;
    wrap_ = wrap;
    list_.set_focus(std::clamp(focus, lead_, std::max(lead_, model_.count() - 1)), 0, now, false);
}

void Menu::cells(std::vector<std::string> values, std::vector<bool> mixed, int edit)
{
    cells_ = true;
    values_ = std::move(values);
    mixed_ = std::move(mixed);
    edit_ = edit;
}

Rect Menu::render(Canvas& c, Fonts& f, int64_t now)
{
    TextStyle ts = role::dialogTitle.style(), is = sz().dialogItem.style(), ms = is, vs = sz().settingsValue.style();
    ms.tcase = Case::Mixed;
    if (mixed_title_)
        ts.tcase = Case::Mixed;
    int pitch = px(sz().settingsPitch), edge = px(tok::edge);
    int n = model_.count();
    int title_h = title_.empty() ? 0 : f.ascent(ts.px) + f.descent(ts.px);
    int top, title_base;
    Rect bounds;
    int vis = n;
    pin_ = form_ == Sheet && (value_ || cells_) ? lead_ : 0;
    if (form_ == Sheet && n > 0) {
        vis = std::clamp((kPortraitH - 2 * edge - title_h) / pitch, std::min(n, pin_ + 1), n);
        int room = vis - pin_, fr = std::clamp(list_.focus_row(), pin_, n - 1);
        first_ = read_only_ ? std::clamp(first_, 0, n - vis)
                            : std::clamp(first_, std::max(pin_, fr - room + 1), std::min(fr, n - room));
    } else {
        first_ = 0;
    }
    shown_ = vis;
    if (form_ == Sheet) {
        panel_h_ = edge + title_h + vis * pitch + edge;
        int y0 = kPortraitH - panel_h_;
        c.set_clip(kScreen);
        c.fill({0, y0, kPortraitW, kPortraitH}, tok::color_bgElevated);
        title_base = y0 + edge + f.ascent(ts.px);
        top = y0 + edge + title_h;
        bounds = {0, y0, kPortraitW, kPortraitH};
    } else {
        c.set_clip(kScreen);
        c.fill(kScreen, tok::color_black);
        title_base = px(tok::pivotBaseline);
        top = px(tok::contentTop);
        bounds = {0, title_base - f.ascent(ts.px), kPortraitW, top + n * pitch};
    }
    items_top_ = fx_div(fx_int(top), tok::u);
    title_rect_ = {};
    if (!title_.empty()) {
        f.draw(c, ts, title_.c_str(), to64(tok::edge), title_base, kWhite, alpha256(role::dialogTitle.alpha));
        int x0 = px(tok::edge);
        title_rect_ = {x0, title_base - f.ascent(ts.px), x0 + (f.width64(ts, title_.c_str()) >> 6),
                       title_base + f.descent(ts.px)};
    }
    for (int row = 0; row < vis; row++) {
        int i = row < pin_ ? row : first_ + row - pin_, rt = top + row * pitch;
        bool line = read_only_ || i < lead_, note = value_ && i < lead_;
        bool mixed = i == mixed_row_ || ((size_t)i < mixed_.size() && mixed_[(size_t)i]);
        const TextStyle& s = note ? vs : mixed ? ms : is;
        int base = rt + (pitch - f.ascent(s.px) - f.descent(s.px)) / 2 + f.ascent(s.px);
        fx a = note   ? sz().settingsValue.alpha
               : line ? tok::type_dialogItem_alphaDim
                      : list_.row_alpha(i, now, tok::type_dialogItem_alpha, tok::type_dialogItem_alphaDim);
        int clip_x = kPortraitW - edge;
        if ((size_t)i < values_.size() && !values_[(size_t)i].empty()) {
            const std::string& v = values_[(size_t)i];
            int vx64 = to64(tok::canvasW - tok::edge) - f.width64(vs, v.c_str());
            int vb = rt + (pitch - f.ascent(vs.px) - f.descent(vs.px)) / 2 + f.ascent(vs.px);
            fx va = i == edit_ ? kOne
                    : line     ? tok::settingsValueDim
                               : list_.row_alpha(i, now, tok::settingsValueFocused, tok::settingsValueDim);
            f.draw(c, vs, v.c_str(), vx64, vb, i == edit_ ? accent() : kWhite, alpha256(va));
            clip_x = (vx64 >> 6) - px(tok::gutter);
        }
        if (line || cells_)
            c.set_clip({0, rt, clip_x, rt + pitch});
        int si = i - lead_;
        if (si >= 0 && (size_t)si < swatches_.size()) {
            int side = s.px, sx = px(tok::edge), sy = rt + (pitch - side) / 2;
            c.set_clip(kScreen);
            c.fill({sx, sy, sx + side, sy + side}, swatches_[(size_t)si]);
        } else {
            f.draw(c, s, model_.items[i].c_str(), to64(tok::edge), base, i == mark_ ? accent() : kWhite, alpha256(a));
        }
        c.set_clip(kScreen);
    }
    if (n > 0 && !read_only_) {
        int by = top + px64(list_.bar_top(now)) - (first_ - pin_) * pitch;
        int bx = px(tok::edge - tok::focus_barOffset);
        c.set_clip({0, top + pin_ * pitch, kPortraitW, top + vis * pitch});
        c.fill({bx, by, bx + px(tok::focus_barWidth), by + pitch}, kWhite);
        c.set_clip(kScreen);
    }
    return bounds;
}

bool Menu::scroll_to(int first, int64_t now)
{
    int n = model_.count();
    if (form_ != Sheet || shown_ >= n)
        return false;
    first = std::clamp(first, pin_, n - shown_ + pin_);
    if (first == first_)
        return false;
    first_ = first;
    int fr = std::clamp(list_.focus_row(), first_, first_ + shown_ - pin_ - 1);
    if (fr != list_.focus_row())
        list_.set_focus(fr, 0, now, false);
    return true;
}

bool Menu::step(int delta, int64_t now, bool hold)
{
    if (read_only_)
        return scroll_to(first_ + delta, now);
    int n = model_.count(), to = list_.focus_row() + delta;
    if (to >= lead_ && to < n)
        return list_.move(delta, now);
    if (!wrap_ || hold || n - lead_ < 2)
        return false;
    list_.set_focus(delta > 0 ? lead_ : n - 1, 0, now, true);
    return true;
}

bool Menu::title_hit(fx x, fx y) const
{
    int px_x = fx_round(to_px(x)), px_y = fx_round(to_px(y));
    return px_x >= title_rect_.x0 && px_x < title_rect_.x1 && px_y >= title_rect_.y0 && px_y < title_rect_.y1;
}

int Menu::hit(fx y) const
{
    if (read_only_ || y < items_top_)
        return -1;
    int i = (int)((y - items_top_) / sz().settingsPitch), r = i < pin_ ? i : first_ + i - pin_;
    return i < shown_ && r >= lead_ ? r : -1;
}

void JumpGrid::open(const bool avail[kSectionCount], int section)
{
    std::copy(avail, avail + kSectionCount, avail_);
    press_.reset();
    focus_ = has(section) ? section : -1;
    if (focus_ < 0)
        for (int i = 0; i < kSectionCount; i++)
            if (avail_[i]) {
                focus_ = i;
                break;
            }
}

bool JumpGrid::step(int delta, int64_t now)
{
    if (focus_ == kExit && delta > 0) {
        focus_ = kSearch;
        press_.focus(kSearch, true, now);
        return true;
    }
    if (focus_ == kSearch && delta < 0) {
        focus_ = kExit;
        press_.focus(-1, false, now);
        return true;
    }
    for (int i = (focus_ == kSearch ? kExit : focus_) + delta; i >= 0 && i < kSectionCount; i += delta)
        if (avail_[i]) {
            focus_ = i;
            press_.focus(i, true, now);
            return true;
        }
    if (delta < 0 && focus_ >= 0) {
        focus_ = kSearch;
        press_.focus(kSearch, true, now);
        return true;
    }
    return false;
}

void JumpGrid::cell_center(int i, fx& x, fx& y) const
{
    int slot = i == kSearch ? 1 : i + kExitCells;
    x = cell_x(slot) + tok::jumpTile / 2;
    y = cell_y(slot) + tok::jumpTile / 2;
}

void JumpGrid::touch_down(fx x, fx y, int64_t now)
{
    int h = hit(x, y);
    if (h < 0)
        return;
    focus_ = h;
    press_.down(h, now);
}

fx JumpGrid::cell_x(int slot) const { return tok::edge + (slot % kSlots) * (tok::jumpTile + tok::jumpGap); }

fx JumpGrid::cell_y(int slot) const { return tok::jumpTop + (slot / kSlots) * (tok::jumpTile + tok::jumpGap); }

Rect JumpGrid::render(Canvas& c, Fonts& f, int64_t now)
{
    c.set_clip(kScreen);
    c.fill(kScreen, tok::color_bg);
    int tile = px(tok::jumpTile);
    TextStyle es = role::overlayLabel.style();
    int ey = px(tok::jumpTop);
    int ebase = ey + (tile - f.ascent(es.px) - f.descent(es.px)) / 2 + f.ascent(es.px);
    f.draw(c, es, "exit", to64(tok::edge), ebase, kWhite, alpha256(focus_ == -1 ? tok::alpha_full : role::overlayLabel.alpha));
    if (focus_ == -1) {
        int bx = px(tok::edge - tok::focus_barOffset);
        c.fill({bx, ey, bx + px(tok::focus_barWidth), ey + tile}, kWhite);
    }
    draw_search(c, now);
    for (int i = 0; i < kSectionCount; i++)
        draw_cell(c, f, i, now);
    return kScreen;
}

Rect JumpGrid::cell_rect(int i) const
{
    int slot = i == kSearch ? 1 : i + kExitCells;
    int tile = px(tok::jumpTile), x = px(cell_x(slot)), y = px(cell_y(slot));
    return {x, y, x + tile, y + tile};
}

void JumpGrid::draw_search(Canvas& c, int64_t now)
{
    Rect t = cell_rect(kSearch);
    bool focused = focus_ == kSearch;
    int bw = px(focused ? tok::letterTileBorderFocused : tok::letterTileBorder);
    int ba = alpha256(focused ? tok::alpha_full : tok::alpha_low);
    Zoom z = tile_zoom(t, press_.draw(kSearch, now));
    if (z.on())
        c.frame_aa(Rect64::of(t, z), Rect64::of(t.grow(-bw), z), kWhite, ba);
    else
        border(c, t, bw, kWhite, ba);
    int g = px(tok::jumpSearchGlyph);
    int cx = t.x1 - px(tok::letterInsetX) - g * 27 / 64, cy = t.y1 - px(tok::letterInsetBaseline) - g * 27 / 64;
    if (z.on()) {
        cx = z.px_x(cx);
        cy = z.px_y(cy);
    }
    int a = alpha256(role::letterGlyph.alpha);
    if (!glyphs_)
        return;
    draw_centered(c, glyphs_->glyph("searchRing", g, z.s), cx, cy, kWhite, a);
    draw_centered(c, glyphs_->glyph("searchHandle", g, z.s), cx, cy, kWhite, a);
}

void JumpGrid::draw_cell(Canvas& c, Fonts& f, int i, int64_t now)
{
    Rect t = cell_rect(i);
    bool focused = focus_ == i;
    int bw = px(focused ? tok::letterTileBorderFocused : tok::letterTileBorder);
    int ba = alpha256(focused ? tok::alpha_full : tok::alpha_low);
    Zoom z = tile_zoom(t, press_.draw(i, now));
    if (z.on())
        c.frame_aa(Rect64::of(t, z), Rect64::of(t.grow(-bw), z), kWhite, ba);
    else
        border(c, t, bw, kWhite, ba);
    TextStyle ls = role::letterGlyph.style();
    const char* l = section_letter(i);
    int w = f.width64(ls, l);
    Rect keep = c.clip();
    c.set_clip(z.rect(t).intersect(keep));
    f.draw(c, ls, l, (t.x1 - px(tok::letterInsetX)) * 64 - w, t.y1 - px(tok::letterInsetBaseline), kWhite,
           alpha256(avail_[i] ? role::letterGlyph.alpha : tok::alpha_low), z);
    c.set_clip(keep);
}

Rect JumpGrid::render_press(Canvas& c, Fonts& f, int64_t now)
{
    Rect dmg;
    for (int i : {press_.on.item, press_.back.item}) {
        if (i < 0)
            continue;
        Rect r = cell_rect(i).grow(1);
        c.set_clip(r);
        c.fill(r, tok::color_bg);
        if (i == kSearch)
            draw_search(c, now);
        else
            draw_cell(c, f, i, now);
        dmg = dmg.unite(r);
    }
    c.set_clip(kScreen);
    return dmg;
}

int JumpGrid::hit(fx x, fx y) const
{
    for (int slot = 0; slot < kSectionCount + kExitCells; slot++) {
        if (slot > 1 && slot < kExitCells)
            continue;
        fx x0 = cell_x(slot), y0 = cell_y(slot);
        if (x >= x0 && x < x0 + tok::jumpTile && y >= y0 && y < y0 + tok::jumpTile) {
            if (slot == 0)
                return kExit;
            if (slot == 1)
                return kSearch;
            int i = slot - kExitCells;
            return avail_[i] ? i : -2;
        }
    }
    return -2;
}

}
