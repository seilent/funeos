#include "rows.h"

#include <algorithm>

#include "roles.h"

namespace fd {

namespace {

constexpr int to64(fx u) { return (to_px(u) + 512) >> 10; }

}

bool draw_clipped(Canvas& c, Fonts& f, const TextStyle& st, const std::string& s, int x64, int base, int a, Rect clip)
{
    Rect keep = c.clip();
    c.set_clip(clip.intersect(keep));
    bool ok = c.clip().empty() || f.draw(c, st, s.c_str(), x64, base, kWhite, a);
    c.set_clip(keep);
    return ok;
}

void Chrome::measure(Fonts& f, const char* word, std::vector<const char*> pivots)
{
    word_ = word;
    names_ = std::move(pivots);
    header_w64_ = f.width64(role::hubHeader.style(), word);
    for (int k = 0; k < 2; k++)
        w64_[k].clear();
    for (const char* n : names_) {
        w64_[0].push_back(f.width64(role::pivotInactive.style(), n));
        w64_[1].push_back(f.width64(role::pivotActive.style(), n));
    }
    active_ = 0;
}

int Chrome::pivot_x64(int i) const
{
    auto at = [this](int n) {
        int x = 0;
        for (int k = 0; k < n; k++)
            x += w64_[k == active_][k] + to64(k == active_ - 1 ? tok::pivotLeadGap : tok::pivotGap);
        return x;
    };
    return to64(tok::hubEdge) + at(i) - at(active_);
}

bool Chrome::draw(Canvas& c, Fonts& f, fx fly) const
{
    bool ok = true;
    Rect keep = c.clip();
    int fy = fx_round(to_px(fx_mul(fly, tok::motion_headerOutDistance)));
    int a = alpha256(kOne - fly);
    c.set_clip(Rect{0, fy, kPortraitW, fy + px(tok::headerBand)}.intersect(keep));
    ok = f.draw(c, role::hubHeader.style(), word_, to64(tok::hubEdge), px(tok::headerXHeightBottom) + fy, kWhite,
                alpha256(role::hubHeader.alpha) * a >> 8) && ok;
    c.set_clip(keep);
    for (int i = 0; i < pivots(); i++) {
        const Role& r = i == active_ ? role::pivotActive : role::pivotInactive;
        ok = f.draw(c, r.style(), names_[i], pivot_x64(i), px(tok::pivotBaseline) + fy, kWhite, alpha256(r.alpha) * a >> 8) &&
             ok;
    }
    return ok;
}

int Chrome::pivot_hit(fx x, fx y) const
{
    if (y < tok::pivotTop || y >= tok::pivotBottom)
        return -1;
    int64_t x64 = (int64_t)to_px(x) >> 10;
    for (int i = 0; i < pivots(); i++) {
        int x0 = pivot_x64(i), x1 = x0 + w64_[i == active_][i];
        if (x64 >= x0 && x64 < x1)
            return i;
    }
    return -1;
}

bool Chrome::header_hit(fx x, fx y) const
{
    return y < tok::headerBand && x >= tok::hubEdge && to_px(x - tok::hubEdge) < (int64_t)header_w64_ << 10;
}

bool draw_list_row(Canvas& c, Fonts& f, GlyphCache* g, const Row& r, int top, fx alpha)
{
    bool ok = true;
    int h = px(tok::rowHeight);
    int right = px(tok::canvasW - tok::hubEdge);
    Rect band{0, top, kPortraitW, top + h};
    if (r.kind == Row::Divider) {
        TextStyle st = role::letterGlyph.style();
        return draw_clipped(c, f, st, r.primary, to64(tok::hubEdge), top + h - px(tok::letterInsetBaseline),
                            alpha256(role::letterGlyph.alpha), band);
    }
    TextStyle ps = role::listPrimary.style();
    const Role& sr = r.count_line ? role::listCount : role::listSecondary;
    TextStyle ss = sr.style();
    int base;
    if (!r.secondary.empty())
        base = top + px(tok::rowTextInset) + f.ascent(ps.px);
    else
        base = top + (h - f.ascent(ps.px) - f.descent(ps.px)) / 2 + f.ascent(ps.px);
    fx x = tok::hubEdge;
    if (!r.number.empty()) {
        ok = draw_clipped(c, f, role::listCount.style(), r.number, to64(tok::hubEdge), base, alpha256(role::listCount.alpha),
                          band) && ok;
        x += tok::songIndent;
    }
    int primary_right = right;
    if (!r.trailing.empty()) {
        TextStyle ts = role::listCount.style();
        int tx64 = right * 64 - f.width64(ts, r.trailing.c_str());
        ok = draw_clipped(c, f, ts, r.trailing, tx64, base, alpha256(role::listCount.alpha), band) && ok;
        primary_right = (tx64 >> 6) - px(tok::gutter);
    }
    if (r.dot && g) {
        int d = px(tok::playingDot);
        int x0 = px(tok::hubEdge - tok::playingDotOffset);
        Rect keep = c.clip();
        c.set_clip(band.intersect(keep));
        draw_centered(c, g->ring(d, d / 2 + 1), x0 + d / 2, base - d + d / 2, tok::accent_default, 256);
        c.set_clip(keep);
    }
    Rect clip{px(x), top, primary_right, top + h};
    Rect keep = c.clip();
    c.set_clip(clip.intersect(keep));
    if (!c.clip().empty())
        ok = f.draw(c, ps, r.primary.c_str(), to64(x), base, r.accent ? tok::accent_default : kWhite,
                    r.accent ? 256 : alpha256(alpha)) && ok;
    c.set_clip(keep);
    if (!r.secondary.empty()) {
        int sb = top + h - px(tok::rowTextInset) - f.descent(ss.px);
        ok = draw_clipped(c, f, ss, r.secondary, to64(x), sb, alpha256(sr.alpha), Rect{px(x), top, right, top + h}) && ok;
    }
    return ok;
}

void draw_focus_bar(Canvas& c, int y, fx pitch)
{
    int x = px(tok::hubEdge - tok::focus_barOffset);
    c.fill({x, y, x + px(tok::focus_barWidth), y + px(pitch)}, kWhite);
}

Rect status_rect()
{
    return {0, px(tok::statusTop), kPortraitW, px(tok::statusTop + tok::statusHeight)};
}

void draw_status(Canvas& c, GlyphCache& g, int battery, PlayState st, int a)
{
    int size = px(tok::statusHeight), top = px(tok::statusTop), gap = px(tok::statusGap);
    int right = px(tok::canvasW - tok::edge);
    if (battery >= 0) {
        int x0 = right - size;
        bool low = battery < (tok::batteryLowPercent >> kFxBits);
        uint32_t rgb = low ? tok::accent_default : kWhite;
        draw_centered(c, g.glyph("battery", size), x0 + size / 2, top + size / 2, rgb, a);
        int box = fx_round(tok::glyphBox);
        int bx = fx_round(tok::statusBatteryX), by = fx_round(tok::statusBatteryY);
        int bw = fx_round(tok::statusBatteryW), bh = fx_round(tok::statusBatteryH);
        int lx = x0 + bx * size / box, lw = bw * size * std::min(battery, 100) / (box * 100);
        c.blend({lx, top + by * size / box, lx + lw, top + (by + bh) * size / box}, rgb, a);
        right = x0 - gap;
    }
    if (st != PlayState::None)
        draw_centered(c, g.glyph(st == PlayState::Playing ? "play" : "pause", size), right - size / 2, top + size / 2,
                      kWhite, a);
}

bool touch_tap(fx x0, fx y0, fx x1, fx y1)
{
    int64_t dx = (int64_t)x1 - x0, dy = (int64_t)y1 - y0;
    int64_t slop = tok::touchSlop;
    return dx * dx + dy * dy <= slop * slop;
}

}
