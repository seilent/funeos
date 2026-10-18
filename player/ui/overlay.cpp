#include "overlay.h"

#include <algorithm>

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

Rect Menu::render(Canvas& c, Fonts& f, int64_t now)
{
    TextStyle ts = role::dialogTitle.style(), is = sz().dialogItem.style(), ms = is;
    ms.tcase = Case::Mixed;
    if (mixed_title_)
        ts.tcase = Case::Mixed;
    int pitch = px(sz().settingsPitch), edge = px(tok::edge);
    int n = model_.count();
    int title_h = title_.empty() ? 0 : f.ascent(ts.px) + f.descent(ts.px);
    int top, title_base;
    Rect bounds;
    int vis = n;
    if (form_ == Sheet && n > 0) {
        vis = std::clamp((kPortraitH - 2 * edge - title_h) / pitch, 1, n);
        int fr = std::clamp(list_.focus_row(), 0, n - 1);
        first_ = read_only_ ? std::clamp(first_, 0, n - vis)
                            : std::clamp(first_, std::max(0, fr - vis + 1), std::min(fr, n - vis));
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
    for (int i = first_; i < first_ + vis; i++) {
        int rt = top + (i - first_) * pitch;
        int base = rt + (pitch - f.ascent(is.px) - f.descent(is.px)) / 2 + f.ascent(is.px);
        bool line = read_only_ || i < lead_;
        fx a = line ? tok::type_dialogItem_alphaDim
                    : list_.row_alpha(i, now, tok::type_dialogItem_alpha, tok::type_dialogItem_alphaDim);
        if (line)
            c.set_clip({0, rt, kPortraitW - edge, rt + pitch});
        f.draw(c, i == mixed_row_ ? ms : is, model_.items[i].c_str(), to64(tok::edge), base, kWhite, alpha256(a));
        c.set_clip(kScreen);
    }
    if (n > 0 && !read_only_) {
        int by = top + px64(list_.bar_top(now)) - first_ * pitch;
        int bx = px(tok::edge - tok::focus_barOffset);
        c.set_clip({0, top, kPortraitW, top + vis * pitch});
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
    first = std::clamp(first, 0, n - shown_);
    if (first == first_)
        return false;
    first_ = first;
    int fr = std::clamp(list_.focus_row(), first_, first_ + shown_ - 1);
    if (fr != list_.focus_row())
        list_.set_focus(fr, 0, now, false);
    return true;
}

bool Menu::step(int delta, int64_t now)
{
    if (read_only_)
        return scroll_to(first_ + delta, now);
    return list_.focus_row() + delta >= lead_ && list_.move(delta, now);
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
    int i = (int)((y - items_top_) / sz().settingsPitch);
    return i < shown_ && first_ + i >= lead_ ? first_ + i : -1;
}

void JumpGrid::open(const bool avail[kSectionCount], int section)
{
    std::copy(avail, avail + kSectionCount, avail_);
    focus_ = has(section) ? section : -1;
    if (focus_ < 0)
        for (int i = 0; i < kSectionCount; i++)
            if (avail_[i]) {
                focus_ = i;
                break;
            }
}

bool JumpGrid::step(int delta)
{
    for (int i = focus_ + delta; i >= 0 && i < kSectionCount; i += delta)
        if (avail_[i]) {
            focus_ = i;
            return true;
        }
    if (delta < 0 && focus_ != -1) {
        focus_ = -1;
        return true;
    }
    return false;
}

fx JumpGrid::cell_x(int slot) const { return tok::edge + (slot % kSlots) * (tok::jumpTile + tok::jumpGap); }

fx JumpGrid::cell_y(int slot) const { return tok::jumpTop + (slot / kSlots) * (tok::jumpTile + tok::jumpGap); }

Rect JumpGrid::render(Canvas& c, Fonts& f)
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
    TextStyle ls = role::letterGlyph.style();
    for (int i = 0; i < kSectionCount; i++) {
        int slot = i + kExitCells;
        int x = px(cell_x(slot)), y = px(cell_y(slot));
        Rect t{x, y, x + tile, y + tile};
        bool focused = focus_ == i;
        border(c, t, px(focused ? tok::letterTileBorderFocused : tok::letterTileBorder), kWhite,
               alpha256(focused ? tok::alpha_full : tok::alpha_low));
        const char* l = section_letter(i);
        int w = f.width64(ls, l);
        Rect keep = c.clip();
        c.set_clip(t);
        f.draw(c, ls, l, (x + tile - px(tok::letterInsetX)) * 64 - w, y + tile - px(tok::letterInsetBaseline), kWhite,
               alpha256(avail_[i] ? role::letterGlyph.alpha : tok::alpha_low));
        c.set_clip(keep);
    }
    return kScreen;
}

int JumpGrid::hit(fx x, fx y) const
{
    for (int slot = 0; slot < kSectionCount + kExitCells; slot++) {
        if (slot > 0 && slot < kExitCells)
            continue;
        fx x0 = cell_x(slot), y0 = cell_y(slot);
        if (x >= x0 && x < x0 + tok::jumpTile && y >= y0 && y < y0 + tok::jumpTile) {
            if (slot == 0)
                return -1;
            int i = slot - kExitCells;
            return avail_[i] ? i : -2;
        }
    }
    return -2;
}

}
