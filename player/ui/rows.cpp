#include "rows.h"

#include <algorithm>
#include <climits>
#include <cstdlib>
#include <cstring>
#include <memory>

#include "../core/log.h"
#include "../core/prof.h"
#include "../gfx/compose.h"
#include "../gfx/wrap.h"
#include "accent.h"
#include "size.h"

namespace fd {

namespace {

int to64(fx u) { return (to_px(u) + 512) >> 10; }
int whole64(int v) { return (v + 32) & ~63; }
constexpr int kSeekInkDx = 2;
constexpr int kBoltInk = 18, kPlugInk = 20;
const std::string kSearchHint = "search";

const Role& search_box_role(const std::string& query) { return query.empty() ? sz().listPlaylist : sz().listPrimary; }

int search_box_base(Fonts& f, int top)
{
    return top + px(tok::searchBoxH) - px(tok::searchBoxBorder) - px(tok::searchBoxDescentGap) -
           f.descent(sz().listPrimary.style().px);
}

int search_box_right(fx l, fx r) { return px(r - (tok::hubEdge - l)); }

const Role& primary_role(const Row& r)
{
    return r.collection ? role::listCollection
           : r.song     ? role::listSong
           : r.bold     ? sz().listPlaylist
                        : sz().listPrimary;
}

const Role& secondary_role(const Row& r)
{
    return r.song ? role::listSongSub : r.count_line || r.bold ? sz().listCount : sz().listSecondary;
}

const Role& count_role() { return sz().listCount; }

const Role& divider_role() { return role::letterGlyph; }

std::vector<std::string> block_strings(const std::string& s, const TextBlock& b)
{
    if (b.lines.empty())
        return {s};
    std::vector<std::string> out;
    for (const std::pair<size_t, size_t>& r : b.lines)
        out.push_back(s.substr(r.first, r.second - r.first));
    return out;
}

std::vector<std::string> settings_row_lines(Fonts& f, const Role& role, const std::string& title,
                                            const std::string& value, const std::vector<std::string>& words, bool mixed)
{
    std::vector<std::string> cands = words;
    cands.push_back(value);
    return settings_title_lines(f, role, title, cands, true, mixed);
}

void ring(Canvas& c, Rect r, int w, int a)
{
    for (Rect q : {Rect{r.x0 - w, r.y0 - w, r.x1 + w, r.y0}, Rect{r.x0 - w, r.y1, r.x1 + w, r.y1 + w},
                   Rect{r.x0 - w, r.y0, r.x0, r.y1}, Rect{r.x1, r.y0, r.x1 + w, r.y1}})
        if (a >= 256)
            c.fill(q, kWhite);
        else
            c.blend(q, kWhite, a);
}

void inset_ring(Canvas& c, Rect t, fx center, fx width, int a)
{
    int in = px(center + width / 2);
    ring(c, t.grow(-in), std::max(1, in - px(center - width / 2)), a);
}

int number_column64(Fonts& f, size_t digits)
{
    static int digit64[2], cell64[2], gap64[2];
    int k = ppu() != tok::u;
    if (digit64[k] <= 0) {
        TextStyle ss = sz().listCount.style();
        int d = 0, s = 0, step = 0;
        for (char c = '0'; c <= '9'; c++) {
            const char t[2] = {c, 0}, ten[11] = {c, c, c, c, c, c, c, c, c, c, 0};
            step = std::max(step, (f.width64(ss, ten) - f.width64(ss, t) + 8) / 9);
            d = std::max(d, f.width64(ss, t));
            s = std::max(s, f.width64(role::listCount.style(), t));
            for (char e = '0'; e <= '9'; e++) {
                const char q[3] = {c, e, 0}, last[2] = {e, 0};
                step = std::max(step, f.width64(ss, q) - f.width64(ss, last));
            }
        }
        digit64[k] = d;
        cell64[k] = step;
        gap64[k] = to64(tok::songIndent) - 4 * s;
    }
    return std::max(to64(sz().songIndent), digit64[k] + std::max(0, (int)digits - 1) * cell64[k] + gap64[k]);
}

constexpr uint16_t kExtentUnknown = 0xFFFF;

struct PaneRows {
    uint32_t ser = 0;
    std::vector<PaneExtent> ext;
    std::vector<Pix> ground;
};

PaneRows g_pane_rows[2];

uint32_t g_pane_ser = 0, g_pane_run = 0, g_planes_written = 0;
bool g_pane_room = true;
int64_t g_pane_period = 16666667;

uint32_t next_pane_ser()
{
    if (++g_pane_ser == 0)
        ++g_pane_ser;
    return g_pane_ser;
}

void drop_pane_rows()
{
    for (PaneRows& r : g_pane_rows) {
        r.ser = 0;
        std::vector<PaneExtent>().swap(r.ext);
        std::vector<Pix>().swap(r.ground);
    }
}

}

int row_title_x64(Fonts& f, const Row& r, bool ring)
{
    if (r.collection && ring)
        return to64(tok::rowCollectionTextX);
    if (ring || r.inset)
        return to64(tok::hubEdge + sz().songIndent);
    if (!r.number.empty())
        return to64(tok::hubEdge) + number_column64(f, r.number.size());
    return to64(tok::hubEdge);
}

bool draw_clipped(Canvas& c, Fonts& f, const TextStyle& st, const std::string& s, int x64, int base, int a, Rect clip,
                  const Zoom& z, uint32_t color)
{
    Rect keep = c.clip();
    c.set_clip(z.rect(clip).intersect(keep));
    bool ok = c.clip().empty() || f.draw(c, st, s.c_str(), x64, base, color, a, z);
    c.set_clip(keep);
    return ok;
}

bool draw_run(Canvas& c, Fonts& f, const GlyphRun& r, int x64, int base, int a, Rect clip, uint32_t rgb)
{
    Rect keep = c.clip();
    c.set_clip(clip.intersect(keep));
    bool ok = c.clip().empty() || f.draw(c, r, x64, base, rgb, a);
    c.set_clip(keep);
    return ok;
}

int loop_dir(int from, int to, int n)
{
    int fwd = n > 0 ? ((to - from) % n + n) % n : 0;
    return fwd <= n - fwd ? 1 : -1;
}

void Chrome::measure(Fonts& f, const char* word, std::vector<const char*> pivots, bool deep)
{
    word_ = word;
    deep_ = deep && pivots.size() > 1;
    names_ = std::move(pivots);
    clear_parts();
    clear();
    ink_top_ = 0;
    for (Case c : {Case::Lower, Case::Upper, Case::Mixed}) {
        TextStyle s = role::pageHeader.std_style();
        s.tcase = c;
        s.weight = weight_;
        header_w64_[(int)c] = f.width64(s, word);
        header_px_[(int)c] = f.cap_px(s, word);
        header_lift_[(int)c] = f.cap_lift(s, word);
        header_std_px_ = s.px;
        int base = std_px(tok::page_headerBaseline) - header_lift_[(int)c];
        std::pair<int, int>& in = header_ink_[(int)c];
        if (!f.first_ink64(s, word, base, std_px(tok::pivotTop) - base, in.first, in.second))
            in = {};
    }
    for (int k = 0; k < 2; k++) {
        w64_[k].clear();
        std64_[k].clear();
        ink_[k].clear();
        std_ink_[k].clear();
    }
    for (const char* n : names_) {
        w64_[0].push_back(f.width64(role::pivotInactive.style(), n));
        w64_[1].push_back(f.width64(role::pivotActive.style(), n));
        std64_[0].push_back(f.width64(role::pivotInactive.std_style(), n));
        std64_[1].push_back(f.width64(role::pivotActive.std_style(), n));
        for (int k = 0; k < 2; k++) {
            const Role& r = k ? role::pivotActive : role::pivotInactive;
            int l, rt;
            f.ink64(r.style(), n, l, rt);
            ink_[k].push_back({l, rt});
            f.ink64(r.std_style(), n, l, rt);
            std_ink_[k].push_back({l, rt});
        }
    }
    for (int k = 0; k < 2; k++) {
        TextStyle s = (k ? role::pivotActive : role::pivotInactive).style();
        band_[k][0] = f.ascent(s.px) + 1;
        band_[k][1] = f.descent(s.px) + 1;
        int room = strip_h_max() - band_[k][0];
        for (const char* n : names_) {
            int top = 0, bottom = 0;
            f.ink_rows(s, n, top, bottom);
            ink_top_ = std::min(ink_top_, top);
            band_[k][1] = std::max(band_[k][1], std::min(line_edge(f, s, n).down, room));
        }
    }
    active_ = 0;
}

fx Chrome::gap(int k, int act) const
{
    return k == act - 1 ? tok::pivotLeadGap : k == act ? tok::pivotActiveGap : tok::pivotGap;
}

int Chrome::slot_label(int slot, int act) const
{
    if (deep(act))
        return slot ? 0 : act;
    int n = loop(act);
    return ((act + slot) % n + n) % n;
}

int Chrome::slot_gap64(int slot, int act) const
{
    if (loop(act) <= 1)
        return 0;
    auto label = [&](int s) { return (size_t)slot_label(s, act); };
    if (slot == -1)
        return w64_[0][label(-1)] + to64(tok::pivotLeadGap);
    int on = slot == 0 ? 1 : 0;
    return ink_[on][label(slot)].second + to64(on ? tok::pivotActiveGap : tok::pivotGap) -
           ink_[0][label(slot + 1)].first;
}

int Chrome::slot_pos64(int slot, int act) const
{
    int x = 0;
    for (int s = 0; s < slot; s++)
        x += slot_gap64(s, act);
    for (int s = slot; s < 0; s++)
        x -= slot_gap64(s, act);
    return x;
}

int Chrome::step(int d) const
{
    int n = loop(active_);
    if (n <= 1 || deep(active_))
        return active_;
    return ((active_ + d) % n + n) % n;
}

int Chrome::pivot_x64(int i) const
{
    int n = loop(active_);
    int slot = n > 1 && !deep(i) && !deep(active_) ? ((i - active_) % n + n) % n : 0;
    return to64(tok::hubEdge) + slot_pos64(slot, active_);
}

bool Chrome::moving(int64_t now) const { return now - at_ < (tok::motion_pivotStrip >> kFxBits); }

int Chrome::shift64(int64_t now) const
{
    int dur = tok::motion_pivotStrip >> kFxBits;
    int64_t e = now - at_;
    if (e >= dur || e < 0)
        return 0;
    fx p = kOne - curve(Curve::ExpOut6, (fx)(e * kOne / dur));
    return whole64((int)(((int64_t)(-slot_pos64(from_slot_, active_)) * p) >> kFxBits));
}

int Chrome::std_pos64(int i) const
{
    int x = 0;
    for (int k = 0; k < i; k++)
        x += k == active_ - 1
                 ? std64_[0][k] + std64(gap(k))
                 : std_ink_[k == active_][k].second + std64(gap(k)) - std_ink_[k + 1 == active_][k + 1].first;
    return x;
}

int Chrome::std_row64(int64_t now) const
{
    int dur = tok::motion_pivotStrip >> kFxBits, rest = std64(tok::hubEdge) - std_pos64(active_);
    int64_t e = now - at_;
    if (e >= dur || e < 0)
        return rest;
    fx p = kOne - curve(Curve::ExpOut6, (fx)(e * kOne / dur));
    return rest + whole64((int)(((int64_t)(std_pos64(active_) - std_pos64(from_active_)) * p) >> kFxBits));
}

int Chrome::header_x64(int std_row) const
{
    int edge = std64(tok::hubEdge);
    int x = Fonts::cap_x64(std64(header_x_), header_px_[(int)case_], header_std_px_);
    std::pair<int, int> in = header_ink_[(int)case_];
    if (in.second > in.first && x + in.second <= 0)
        x = -whole64((in.first + in.second) / 2);
    return x +
           (int)(((int64_t)(std_row - edge) * tok::motion_pivotHeaderParallax) >> kFxBits);
}

void Chrome::switch_to(int i, int64_t now, int dir)
{
    if (i == active_)
        return;
    from_active_ = active_;
    from_slot_ = from_slot_for(i, dir);
    active_ = i;
    at_ = now;
}

int Chrome::from_slot_for(int i, int dir) const
{
    if (deep(i))
        return -1;
    if (deep(active_))
        return loop(i) > 1 ? 1 : 0;
    int n = loop(active_);
    if (n <= 1 || dir == 0)
        return active_ - i;
    int k = (((dir > 0 ? i - active_ : active_ - i) % n) + n) % n;
    return dir > 0 ? -k : k;
}

bool Chrome::draw(Canvas& c, Fonts& f, int64_t now) const
{
    bool ok = true;
    Rect keep = c.clip();
    PageInk ink(c, InkRole::Plane, kPgChrome);
    if (!header_part_.hidden) {
        int hy = header_part_.dy;
        c.set_clip(Rect{0, hy, canvas_px(), hy + std_px(tok::pivotTop)}.intersect(keep));
        fx ha = lit(kHeader, now) ? tok::alpha_full : header_alpha_;
        int rest = header_x64(std64(tok::hubEdge) - std_pos64(active_));
        int hx = rest + whole64(header_x64(std_row64(now)) - rest);
        ok = f.draw(c, header_style(), word_.c_str(), hx + header_part_.dx64, header_base() + hy,
                    tok::color_pageHeader, alpha256(fx_mul(ha, header_part_.alpha))) &&
             ok;
        c.set_clip(keep);
    }
    PageInk labels(c, InkRole::Plane, kPgChrome, 1);
    int row = to64(tok::hubEdge) + shift64(now);
    for (int s = 1 - loop(active_), sx = row + slot_pos64(s, active_); s <= last_slot(active_);
         sx += slot_gap64(s, active_), s++) {
        int i = slot_label(s, active_);
        const ChromePart& part = pivot_parts_[(size_t)i];
        if (part.hidden)
            continue;
        int on = s == 0 ? 1 : 0;
        const Role& r = on ? role::pivotActive : role::pivotInactive;
        int x64 = sx + part.dx64;
        int x0 = (x64 + ink_[on][(size_t)i].first) >> 6;
        int x1 = (x64 + ink_[on][(size_t)i].second + 63) >> 6;
        if (x1 <= keep.x0 || x0 >= keep.x1)
            continue;
        fx la = fx_mul(label_alpha(i, now), part.alpha);
        uint32_t rgb = blend_px(tok::color_pivotInactive, kWhite, alpha256(label_on(i, now)));
        ok = f.draw(c, r.style(), names_[(size_t)i], x64, px(tok::page_pivotBaseline) + part.dy, rgb,
                    alpha256(la)) &&
             ok;
    }
    return ok;
}

fx Chrome::label_on(int i, int64_t now) const
{
    int label = tok::motion_pivotLabel >> kFxBits;
    int64_t e = now - at_;
    fx lp = e >= label || e < 0 ? kOne : (fx)(e * kOne / label);
    return i == active_ ? (i != from_active_ ? lp : kOne) : i == from_active_ ? kOne - lp : 0;
}

fx Chrome::label_alpha(int i, int64_t now) const
{
    return lit(i, now) ? tok::alpha_full
                       : fx_lerp(role::pivotInactive.alpha, role::pivotActive.alpha, label_on(i, now));
}

int Chrome::travel_at(int layout, int fslot) const
{
    if (loop(layout) <= 1 || fslot == 0)
        return 0;
    return (std::abs(slot_pos64(fslot, layout)) + 63) >> 6;
}

int Chrome::strip_travel_at(int layout, int fslot) const
{
    if (loop(layout) <= 1)
        return 0;
    int t1 = (std::abs(slot_pos64(-1, layout)) + 63) >> 6;
    int t2 = (std::abs(slot_pos64(1, layout)) + 63) >> 6;
    int t3 = travel_at(layout, fslot);
    return std::max({t1, t2, t3});
}

int Chrome::strip_h_max()
{
    int p = 0;
    for (const Role* r : {&role::pivotActive, &role::pivotInactive})
        p = std::max(p, std_text_px(r->size));
    return p + p / 4 + 2;
}

int Chrome::strip_labels(int layout, int travel, StripLabel* out, int cap) const
{
    static_assert(tok::motion_pivotLabel == 0 && tok::motion_pivotHeaderParallax == 0,
                  "a strip holds one style a label and the header holds its pen through a switch");
    int count = 0, x = 0, row = 0, base = px(tok::page_pivotBaseline);
    int edge = to64(tok::hubEdge);
    for (int s = 1 - loop(layout), x64 = edge + slot_pos64(s, layout); s <= last_slot(layout) && count < cap;
         x64 += slot_gap64(s, layout), s++) {
        int i = slot_label(s, layout);
        int k = s == 0 ? 1 : 0;
        Rect sc{((x64 + ink_[k][(size_t)i].first) >> 6) - 1, base - band_[k][0],
                ((x64 + ink_[k][(size_t)i].second + 63) >> 6) + 1, base + band_[k][1]};
        if (sc.x1 <= -travel || sc.x0 >= kPortraitW + travel)
            continue;
        int w = sc.x1 - sc.x0;
        if (x > 0 && x + w > kStripW) {
            row++;
            x = 0;
        }
        StripLabel& l = out[count++];
        l.i = i;
        l.row = row;
        l.x64 = x64;
        l.base = base;
        l.screen = sc;
        l.strip = Rect{x, 0, x + w, sc.y1 - sc.y0};
        x += w + 2;
    }
    return count;
}

int Chrome::strip_rows(int layout, int travel) const
{
    StripLabel ls[kMaxLabels];
    int n = strip_labels(layout, travel, ls, kMaxLabels);
    return n ? ls[n - 1].row + 1 : 0;
}

bool Chrome::paint_strip(Canvas& c, Fonts& f, int layout, int travel, int row, int ox, int oy, int a) const
{
    StripLabel ls[kMaxLabels];
    int n = strip_labels(layout, travel, ls, kMaxLabels);
    bool ok = true;
    Rect keep = c.clip();
    for (int k = 0; k < n; k++) {
        const StripLabel& l = ls[k];
        Rect r{l.strip.x0 + ox, l.strip.y0 + oy, l.strip.x1 + ox, l.strip.y1 + oy};
        if (l.row != row || r.intersect(keep).empty())
            continue;
        bool on = l.i == layout;
        const Role& rl = on ? role::pivotActive : role::pivotInactive;
        int dx = r.x0 - l.screen.x0, dy = r.y0 - l.screen.y0;
        c.set_clip(r.intersect(keep));
        ok = f.draw(c, rl.style(), names_[(size_t)l.i], l.x64 + dx * 64, l.base + dy,
                    blend_px(tok::color_pivotInactive, kWhite, on ? 256 : 0), a) &&
             ok;
    }
    c.set_clip(keep);
    return ok;
}

bool Chrome::paint_header(Canvas& c, Fonts& f, int ox, int oy, int a) const
{
    Rect keep = c.clip();
    Rect b = header_band();
    c.set_clip(Rect{b.x0 + ox, b.y0 + oy, b.x1 + ox, b.y1 + oy}.intersect(keep));
    bool ok = c.clip().empty() || f.draw(c, header_style(), word_.c_str(), header_x64() + ox * 64,
                                         header_base() + oy, tok::color_pageHeader, a);
    c.set_clip(keep);
    return ok;
}

uint64_t Chrome::strip_stamp(int layout, int travel) const
{
    uint64_t h = stamp_mix({(uint64_t)layout, (uint64_t)travel, (uint64_t)names_.size()});
    for (size_t i = 0; i < names_.size(); i++) {
        for (const char* p = names_[i]; *p; p++)
            h = stamp_mix({h, (uint64_t)(unsigned char)*p});
        h = stamp_mix({h, (uint64_t)(int64_t)w64_[0][i], (uint64_t)(int64_t)w64_[1][i],
                       (uint64_t)(int64_t)ink_[0][i].first, (uint64_t)(int64_t)ink_[1][i].second});
    }
    return h;
}

uint64_t Chrome::header_stamp() const
{
    uint64_t h = stamp_mix({(uint64_t)case_, (uint64_t)weight_, (uint64_t)(int64_t)header_x64(),
                            (uint64_t)(int64_t)header_w64(), (uint64_t)(int64_t)header_base()});
    for (char ch : word_)
        h = stamp_mix({h, (uint64_t)(unsigned char)ch});
    return h;
}

Rect Chrome::press_rect(int part) const
{
    if (part == kHeader)
        return header_part_.hidden ? Rect{}
                                   : Rect{0, header_part_.dy, kPortraitW, header_part_.dy + std_px(tok::pivotTop)};
    if (part < 0 || part >= pivots() || pivot_parts_[(size_t)part].hidden)
        return {};
    int base = px(tok::page_pivotBaseline) + pivot_parts_[(size_t)part].dy;
    int pp = std::max(role::pivotActive.style().px, role::pivotInactive.style().px);
    return Rect{0, base - 2 * pp, kPortraitW, base + pp};
}

Rect Chrome::letters() const
{
    int base = px(tok::page_pivotBaseline);
    return names_.empty() ? Rect{} : Rect{0, base + ink_top_, kPortraitW, base};
}

Rect Chrome::label_band() const
{
    int base = px(tok::page_pivotBaseline);
    Rect r;
    for (const ChromePart& p : pivot_parts_)
        if (!p.hidden)
            for (int k = 0; k < 2; k++)
                r = r.unite(Rect{0, base + p.dy - band_[k][0], kPortraitW, base + p.dy + band_[k][1]});
    return r;
}

TextStyle Chrome::header_style() const
{
    TextStyle s = role::pageHeader.std_style();
    s.tcase = case_;
    s.weight = weight_;
    return s;
}

void Chrome::clear_parts()
{
    header_part_ = {};
    pivot_parts_.assign(names_.size(), {});
}

int Chrome::pivot_hit(fx x, fx y) const
{
    if (y < tok::pivotTop || y >= tok::pivotBottom)
        return -1;
    int64_t x64 = (int64_t)to_px(x) >> 10;
    for (int i = 0; i < pivots(); i++) {
        int x0 = pivot_x64(i), x1 = x0 + w64_[i == active_][i];
        if (shown(i) && x64 >= x0 && x64 < x1)
            return i;
    }
    return -1;
}

int Chrome::header_base() const { return std_px(tok::page_headerBaseline) - header_lift_[(int)case_]; }

int Chrome::header_x64() const { return header_x64(std64(tok::hubEdge) - std_pos64(active_)); }

bool Chrome::header_hit(fx x, fx y) const
{
    int64_t x64 = (int64_t)to_px(x) >> 10;
    int hx = header_x64();
    return y < kept_u(tok::headerBand) && x64 >= hx && x64 < hx + header_w64();
}

uint64_t stamp_mix(std::initializer_list<uint64_t> parts)
{
    uint64_t h = 1469598103934665603ull;
    for (uint64_t p : parts)
        h = (h ^ p) * 1099511628211ull + (h >> 29);
    return h;
}

uint32_t PivotMotion::next_run()
{
    if (++g_pane_run == 0)
        ++g_pane_run;
    return g_pane_run;
}

void PivotMotion::set_views(Surface in, Surface out)
{
    in_ = in;
    out_ = out.px ? out : in;
    in_ser_ = next_pane_ser();
    out_ser_ = next_pane_ser();
}

void PivotMotion::set_period(int64_t ns) { g_pane_period = ns; }

void PivotMotion::planes_written() { g_planes_written++; }

void PivotMotion::prepare(uint64_t stamp)
{
    out_ready_ = true;
    out_stamp_ = stamp;
    out_planes_ = g_planes_written;
    wrote(false);
}

bool PivotMotion::prepared(uint64_t stamp) const
{
    return out_ready_ && out_stamp_ == stamp && out_planes_ == g_planes_written;
}

uint64_t stamp_text(uint64_t h, const std::string& s)
{
    for (char ch : s)
        h = stamp_mix({h, (uint64_t)(unsigned char)ch});
    return stamp_mix({h, (uint64_t)s.size()});
}

void PivotMotion::begin(int64_t now, int dir, fx from)
{
    if (from == 0)
        run_ = next_run();
    at_ = now;
    back_ = -1;
    dir_ = dir;
    from_ = from;
    off_ = 0;
    drag_ = in_ready_ = in_final_ = out_ready_ = served_ = kept_ = false;
    in_done_ = 0;
}

void PivotMotion::release(int64_t now)
{
    if (!drag_)
        return;
    drag_ = out_ready_ = false;
    from_ = off_;
    off_ = 0;
    back_ = now;
}

void PivotMotion::end()
{
    at_ = back_ = -1;
    off_ = from_ = 0;
    drag_ = in_ready_ = in_final_ = out_ready_ = served_ = kept_ = false;
    in_done_ = 0;
    drop_pane_rows();
}

void PivotMotion::wrote(bool in)
{
    if (in || !split())
        in_ser_ = next_pane_ser();
    if (!in || !split())
        out_ser_ = next_pane_ser();
}

void PivotMotion::set_extent_room(size_t bytes)
{
    g_pane_room = bytes >= 2 * (size_t)kPortraitH * (sizeof(PaneExtent) + sizeof(Pix));
    if (!g_pane_room)
        drop_pane_rows();
}

bool PivotMotion::active(int64_t now) const
{
    if (drag_)
        return true;
    if (back_ >= 0)
        return now - back_ < (tok::motion_pivotStrip >> kFxBits);
    int total = (tok::motion_pivotOut + std::max(tok::motion_pivotRows, tok::motion_pivotRowFade)) >> kFxBits;
    return at_ >= 0 && now - at_ < total;
}

bool PivotMotion::entering(int64_t now) const
{
    return at_ >= 0 && active(now) && now - at_ >= (tok::motion_pivotOut >> kFxBits);
}

Rect PivotMotion::in_band(Rect area, int64_t now, uint64_t stamp)
{
    if (!switching(now) || area.empty())
        return {};
    if (!in_final_ && (in_done_ > 0 || in_ready_) && stamp != in_stamp_)
        restage();
    if (in_ready_) {
        in_final_ = entering(now);
        return {};
    }
    if (in_done_ == 0)
        in_stamp_ = stamp;
    int y0 = area.y0 + in_done_;
    if (entering(now)) {
        in_final_ = true;
        return Rect{area.x0, y0, area.x1, area.y1};
    }
    if (!split())
        return {};
    int64_t frames = out_frames(now), rows = std::max(0, area.y1 - y0);
    int step = (int)((rows + frames - 1) / frames);
    return Rect{area.x0, y0, area.x1, std::min(area.y1, y0 + step)};
}

Rect PivotMotion::in_band(Rect area, int64_t now, uint64_t stamp, const ListView& v,
                          const std::function<uint64_t(int)>& art)
{
    const int first = v.first_drawn(), last = v.last_visible();
    auto end = [&](int r) { return v.row_px(r) + px64(v.row_h(r)); };
    in_rows_.resize((size_t)std::max(0, last - first + 1));
    if (!in_ready_) {
        const int y = area.y0 + in_done_;
        in_current_ = in_current_ || in_done_ == 0;
        for (int r = first; r <= last && in_done_ > 0 && v.row_px(r) < y; r++) {
            if (in_rows_[(size_t)(r - first)] == art(r))
                continue;
            if (end(r) > y)
                in_done_ = std::max(0, v.row_px(r) - area.y0);
            else
                in_current_ = false;
        }
    }
    Rect band = in_band(area, now, stamp);
    if (band.empty())
        return band;
    in_current_ = in_current_ || band.y0 == area.y0;
    for (int r = first; r <= last && v.row_px(r) < band.y1; r++)
        if (end(r) > band.y0)
            in_rows_[(size_t)(r - first)] = art(r);
    return band;
}

int64_t PivotMotion::out_frames(int64_t now) const
{
    int64_t out = tok::motion_pivotOut >> kFxBits;
    int64_t left_ns = (out - 1 - std::clamp<int64_t>(now - at_, 0, out)) * 1000000;
    return g_pane_period > 0 ? std::max<int64_t>(1, (left_ns + g_pane_period - 1) / g_pane_period) : 1;
}

void PivotMotion::band_done(Rect band, Rect area, bool ok)
{
    wrote(true);
    last_band_ = band;
    if (!ok || band.empty())
        return;
    in_done_ = band.y1 - area.y0;
    if (band.y1 >= area.y1)
        in_ready_ = true;
}

fx PivotMotion::alpha(int64_t now) const
{
    if (drag_ || at_ < 0)
        return kOne;
    int out = tok::motion_pivotOut >> kFxBits, fade = tok::motion_pivotRowFade >> kFxBits;
    int64_t e = now - at_;
    if (e < out)
        return kOne - (fx)(e * kOne / out);
    int64_t k = e - out;
    return k >= fade ? kOne : (fx)(k * kOne / fade);
}

int PivotMotion::dx(int64_t now) const
{
    if (drag_)
        return fx_round(to_px(off_));
    if (back_ >= 0) {
        int dur = tok::motion_pivotStrip >> kFxBits;
        int64_t e = std::clamp<int64_t>(now - back_, 0, dur);
        return fx_round(to_px(fx_mul(from_, kOne - curve(Curve::ExpOut6, (fx)(e * kOne / dur)))));
    }
    if (at_ < 0)
        return 0;
    int out = tok::motion_pivotOut >> kFxBits;
    int64_t e = std::max<int64_t>(0, now - at_);
    if (e < out)
        return fx_round(to_px(from_ - dir_ * (fx)((int64_t)tok::motion_pivotPaneSpeed * e / 1000)));
    int rows = tok::motion_pivotRows >> kFxBits;
    int64_t k = std::clamp<int64_t>(e - out, 0, rows);
    fx s = kOne - curve(Curve::EaseOut, (fx)(k * kOne / rows));
    return dir_ * fx_round(to_px(fx_mul(tok::motion_pivotRowInShift, s)));
}

Thumb PivotMotion::thumb(const Thumb& out, const Thumb& in, int64_t now) const
{
    if (!active(now))
        return in;
    return (entering(now) ? in : out).faded(alpha(now));
}

void PivotMotion::compose(Canvas& c, Rect area, pos64 top, const std::vector<fx>& tops, const std::vector<fx>& heights,
                          pos64 off, int first, int last, int64_t now, PaneGround ground) const
{
    Rect clip = area.intersect(c.clip());
    Pix g[kMaxDim];
    const Pix* gr = fill_ground(c, clip, ground, g);
    rows(clip, top, tops, heights, off, first, last, [&](Rect b) { blend_row(c, b, now, gr); });
}

void PivotMotion::compose(Canvas& c, Rect area, const Rect* rows, int n, int64_t now, PaneGround ground) const
{
    Rect clip = area.intersect(c.clip());
    Pix g[kMaxDim];
    const Pix* gr = fill_ground(c, clip, ground, g);
    for (int i = 0; i < n; i++)
        blend_row(c, rows[i].intersect(clip), now, gr);
}

const Pix* PivotMotion::fill_ground(const Canvas& c, Rect clip, PaneGround ground, Pix* g) const
{
    if (plain_ || ground.kind == PaneGround::Kind::None || clip.empty() || clip.y0 < 0 || clip.y1 > kMaxDim)
        return nullptr;
    for (int y = clip.y0; y < clip.y1; y++)
        g[y] = ground.kind == PaneGround::Kind::Flat ? LiveF::pack(c.keyed() ? c.key_ground() : ground.rgb)
                                                     : page_ground_row(c, ground.scheme, y);
    return g;
}

const PaneExtent* PivotMotion::extents(const Surface& s, bool in, Rect b, const Pix* g) const
{
    if (!g_pane_room || b.empty() || b.y0 < 0 || b.y1 > s.h)
        return nullptr;
    PaneRows& r = g_pane_rows[in ? 1 : 0];
    uint32_t ser = in ? in_ser_ : out_ser_;
    if (ser == 0 || r.ser != ser || r.ext.size() != (size_t)s.h) {
        r.ser = ser;
        r.ext.assign((size_t)s.h, PaneExtent{kExtentUnknown, 0});
        r.ground.assign((size_t)s.h, 0);
    }
    for (int y = b.y0; y < b.y1; y++) {
        PaneExtent& e = r.ext[(size_t)y];
        if (e.x0 == kExtentUnknown || r.ground[(size_t)y] != g[y]) {
            e = pane_extent(s, y, g[y]);
            r.ground[(size_t)y] = g[y];
            extent_scans_++;
        }
        ground_rows_ += e.x0 >= e.x1;
        band_rows_++;
    }
    return r.ext.data();
}

Rect PivotMotion::row_rect(Rect clip, int view, pos64 y, fx h)
{
    return Rect{0, view + px64(y), canvas_px(), view + px64(y + h)}.intersect(clip);
}

void PivotMotion::blend_row(Canvas& c, Rect b, int64_t now, const Pix* g) const
{
    bool in = entering(now);
    const Surface& s = in ? in_ : out_;
    int a = alpha256(alpha(now));
    blend_band(s, c.surface(), b, dx(now), a, g, g && a > 0 ? extents(s, in, b, g) : nullptr);
}

int collection_ring_base(int top, const TextStyle& name)
{
    int d = px(tok::rowPlayRing), cap = fx_round(fx_mul(tok::capHeight, fx_int(name.px)));
    return top + (d + cap + 1) / 2;
}

namespace {

bool row_part(const RowLines& l, int t, int k, size_t from, size_t size, size_t& b, size_t& e)
{
    size_t lb = k ? l.cut[t][2 * k - 1] : 0;
    size_t le = k + 1 < l.n[t] ? l.cut[t][2 * k] : l.end[t] == kWholeLine ? SIZE_MAX : l.end[t];
    b = std::clamp(lb, from, from + size) - from;
    e = std::max(std::clamp(le, from, from + size) - from, b);
    return e > b;
}

const std::string& row_part_text(const std::string& s, size_t b, size_t e)
{
    if (b == 0 && e == s.size())
        return s;
    thread_local std::string part;
    part.assign(s, b, e - b);
    return part;
}

bool draw_row_part(Canvas& c, Fonts& f, const TextStyle& st, const std::string& s, const RowLines& l, int t, int k,
                   size_t from, int x64, int base, int a, Rect clip, uint32_t rgb)
{
    size_t b = 0, e = s.size();
    if (!row_part(l, t, k, from, s.size(), b, e))
        return true;
    if ((l.n[t] < 2 && e == s.size()) || bidi_plain(s, Dir::Auto))
        return draw_clipped(c, f, st, row_part_text(s, b, e), x64, base, a, clip, {}, rgb);
    thread_local GlyphRun run;
    line_run(run, f, st, s, b, e);
    return draw_run(c, f, run, x64, base, a, clip, rgb);
}

void more_lines(Fonts& f, const Row& r, std::vector<GlowText>& t, size_t n)
{
    int gap = f.ascent(t[0].st.px) + f.descent(t[0].st.px);
    for (size_t k = 1; k < n; k++) {
        size_t b = 0, e = 0;
        row_part(r.lines, 0, (int)k, 0, r.primary.size(), b, e);
        t[k].st = t[0].st;
        glow_line(t[k], r.primary, b, e);
        t[k].x64 = t[0].x64;
        t[k].base = t[0].base + (int)k * gap;
    }
}

TextStyle title_style(const Cell& cell)
{
    TextStyle st = role::gridCaption.style();
    if (cell.accent)
        accent_bold(st);
    return st;
}

struct CaptionLay {
    std::vector<GlyphRun> runs;
    std::vector<int> ys;
    size_t titles = 0, n = 0;
    bool ok = true;
};

void caption_lay(Fonts& f, const Cell& cell, Rect t, CaptionLay& o)
{
    int w64 = (t.x1 - t.x0) * 64;
    o.n = 0;
    auto add = [&](const TextStyle& st, const std::string& s) {
        for (const std::pair<size_t, size_t>& r : kept_lines(f, st, s, w64, 1)) {
            grow_runs(o.runs, o.n + 1);
            line_run(o.runs[o.n++], f, st, s, r.first, r.second);
        }
    };
    add(title_style(cell), cell.title);
    o.titles = o.n;
    size_t first = o.n ? 0 : 1;
    add(role::gridCaption.style(), cell.sub);
    if (o.ys.size() < o.n)
        o.ys.resize(o.n);
    for (size_t i = 0; i < o.n; i++)
        o.ys[i] = t.y1 + px(tok::tileCaptionDrop + (fx)(first + i) * tok::tileCaptionPitch);
    o.ok = lift_lines(f, o.runs.data(), o.n, o.ys.data(), t.x0 * 64, t);
    int top = 0, low = 0, end = 0;
    if (!o.n || !f.ink_rows(o.runs[0], t.x0 * 64, t.x0, t.x1, top, low) ||
        !f.ink_rows(o.runs[o.n - 1], t.x0 * 64, t.x0, t.x1, low, end)) {
        o.ok = o.ok && !o.n;
        return;
    }
    int short_of = t.y1 - o.ys[0] - top, frame = px(tok::focus_border);
    int room = std::max(0, t.y1 + px(tok::tileCaptionBand) - o.ys[o.n - 1] - end);
    if (short_of <= 0)
        return;
    int down = std::min(short_of + frame, room);
    for (size_t i = 0; i < o.n; i++)
        o.ys[i] += i ? down : std::max(down, short_of);
}

struct LabelAt {
    TextStyle st;
    int x64 = 0, w64 = 0, base = 0, gap = 0;
    Rect clip;
};

LabelAt label_at(Fonts& f, const Row& r, int top)
{
    LabelAt l;
    l.st = role::sectionLabel.style();
    l.x64 = to64(tok::hubEdge);
    l.w64 = to64(canvas_w() - tok::hubEdge) - l.x64;
    l.base = top + px(sz().rowHeight) - px(sz().settingsLabelBaselineInset);
    l.gap = f.ascent(l.st.px) + f.descent(l.st.px);
    l.clip = {0, top, px(canvas_w() - tok::hubEdge), top + px(sz().rowHeight) + r.lines.add[0]};
    return l;
}

}

int caption_base(Fonts& f, const Cell& cell, Rect t)
{
    thread_local CaptionLay l;
    caption_lay(f, cell, t, l);
    return l.titles ? l.ys[0] : t.y1 + px(tok::tileCaptionDrop);
}

bool draw_caption(Canvas& c, Fonts& f, const Cell& cell, Rect t, bool focused)
{
    thread_local CaptionLay l;
    Rect cap{t.x0, t.y1, t.x1, t.y1 + px(tok::tileCaptionBand)};
    if (cap.intersect(c.clip()).empty())
        return true;
    caption_lay(f, cell, t, l);
    bool ok = l.ok;
    int ta = cell.accent ? 256 : alpha256(focused ? tok::alpha_full : tok::type_gridCaption_alphaName);
    int sa = alpha256(role::gridCaption.alpha);
    uint32_t color = cell.accent ? accent(ui_scheme()) : kWhite;
    PageInk ink(c, InkRole::Sub, kPgSub, t.y1);
    for (size_t i = 0; i < l.n; i++) {
        bool name = i < l.titles;
        ok = draw_run(c, f, l.runs[i], t.x0 * 64, l.ys[i], name ? ta : sa, cap, name ? color : kWhite) && ok;
    }
    return ok;
}

void list_row_lines(Fonts& f, const Row& r, RowLines& out, size_t most)
{
    out = {};
    size_t at = r.secondary.size() + 1;
    bool label = r.kind == Row::Label;
    if ((r.kind != Row::Item && !label) || r.primary.size() + at + r.album.size() >= 0xFFFF)
        return;
    thread_local TextBlock b;
    std::pair<size_t, size_t> ln[kRowLines];
    size_t k = 0;
    bool cut = false;
    auto take = [&](std::string_view s, const TextStyle& st, int w64, size_t from, size_t lines) {
        wrap_block(f, st, s, w64, {1, lines, Break::Greedy, 0, label}, b, 0);
        for (size_t i = 0; i < b.lines.size() && k < most; i++)
            ln[k++] = {from + b.lines[i].first, from + b.lines[i].second};
        cut = !b.lines.empty() && b.lines.back().second < s.find_last_not_of(' ') + 1;
    };
    auto keep = [&](int t, const TextStyle& st) {
        out.n[t] = (uint8_t)std::max<size_t>(1, k);
        for (size_t i = 1; i < k; i++) {
            out.cut[t][2 * i - 2] = (uint16_t)ln[i - 1].second;
            out.cut[t][2 * i - 1] = (uint16_t)ln[i].first;
        }
        out.add[t] = (int16_t)((out.n[t] - 1) * (f.ascent(st.px) + f.descent(st.px)));
        out.end[t] = cut ? (uint16_t)ln[k - 1].second : kWholeLine;
        k = 0;
        cut = false;
    };
    if (label) {
        LabelAt l = label_at(f, r, 0);
        take(r.primary, l.st, l.w64, 0, most);
        keep(0, l.st);
        return;
    }
    TextStyle ps = primary_role(r).style(), ss = (r.collection ? role::listCollectionCount : secondary_role(r)).style();
    if (r.accent)
        accent_bold(ps);
    int x64 = row_title_x64(f, r, r.ring), right64 = px(canvas_w() - tok::hubEdge) * 64, primary64 = right64;
    if (!r.trailing.empty())
        primary64 = (((right64 - f.width64(count_role().style(), r.trailing.c_str())) >> 6) - px(tok::gutter)) * 64;
    take(r.primary, ps, primary64 - x64, 0, most);
    keep(0, ps);
    if (!r.secondary.empty())
        take(r.secondary, ss, right64 - x64, 0, most);
    if (r.song && !r.album.empty()) {
        int il = 0, ir = 0, al = 0, ar = 0, room = 0;
        if (k) {
            f.ink64(ss, r.secondary.c_str() + ln[k - 1].first, il, ir);
            f.ink64(ss, r.album.c_str(), al, ar);
            room = right64 - x64 - (ir + to64(tok::gutter) - al);
        }
        if (k && room > 0 && k < most)
            wrap_block(f, ss, r.album, room, {1, 2}, b, 0);
        bool joins = k && room > 0 && k < most && !b.lines.empty() && b.width64[0] <= room;
        size_t rest = joins && b.lines.size() > 1 ? b.lines[1].first : r.album.size();
        if (joins && rest < r.album.size() && rest == b.lines[0].second)
            joins = false;
        if (k == most && !cut) {
            size_t end = r.album.find_last_not_of(' ') + 1, e = end;
            if (room > 0 && bidi_first_rtl(r.album)) {
                wrap_block(f, ss, r.album, room, {1, 1}, b, 0);
                e = b.lines.empty() ? end : b.lines[0].second;
            }
            cut = e < end;
            ln[k - 1].second = at + (cut ? e : r.album.size());
        } else if (joins) {
            ln[k - 1].second = at + (rest < r.album.size() ? b.lines[0].second : r.album.size());
            if (rest < r.album.size())
                take(std::string_view(r.album).substr(rest), ss, right64 - x64, at + rest, most - k);
        } else if (k < most) {
            take(r.album, ss, right64 - x64, at, most - k);
        }
    }
    keep(1, ss);
}

void track_row_line(Fonts& f, int, const Row& r, RowLines& out) { list_row_lines(f, r, out, 1); }

void fit_label_path(Fonts& f, Row& r)
{
    if (r.kind != Row::Label || kRowLines < 2)
        return;
    LabelAt l = label_at(f, r, 0);
    thread_local TextBlock b;
    auto fits = [&](std::string_view s) {
        wrap_block(f, l.st, s, l.w64, {1, SIZE_MAX, Break::Greedy, 0, true}, b, 0);
        return b.lines.size() <= (size_t)kRowLines;
    };
    const std::string& p = r.primary;
    if (fits(p))
        return;
    thread_local std::string out;
    for (size_t at = p.find(" / "); at != std::string::npos; at = p.find(" / ", at + 3)) {
        out.assign("...").append(p, at, std::string::npos);
        if (fits(out)) {
            r.primary.swap(out);
            return;
        }
    }
    size_t last = p.rfind(" / ");
    if (last != std::string::npos)
        r.primary.erase(0, last + 3);
}

bool draw_label_row(Canvas& c, Fonts& f, const Row& r, int top)
{
    LabelAt l = label_at(f, r, top);
    int a = alpha256(role::sectionLabel.alpha);
    bool ok = true;
    PageInk ink(c, InkRole::Sub, kPgSub, top);
    for (int k = 0; k < r.lines.n[0]; k++)
        ok = draw_row_part(c, f, l.st, r.primary, r.lines, 0, k, 0, l.x64, l.base + k * l.gap, a, l.clip, kWhite) && ok;
    return ok;
}

int list_row_base(Fonts& f, const Row& r, int top, const TextStyle& name)
{
    int h = px(sz().rowHeight);
    if (r.collection)
        return collection_ring_base(top, name);
    if (r.song) {
        int cap = fx_round(fx_mul(tok::capHeight, fx_int(name.px)));
        return top + (px(tok::dividerTileCollection) - cap - px(tok::songSubDrop)) / 2 + cap;
    }
    if (!r.secondary.empty())
        return top + px(sz().rowTextInset) + f.ascent(name.px);
    return top + (h - f.ascent(name.px) - f.descent(name.px)) / 2 + f.ascent(name.px);
}

int row_thumbs_top(const Row& r, int top)
{
    return collection_ring_base(top, primary_role(r).style()) + px(tok::rowThumbDrop) + r.lines.add[0];
}

int row_thumbs_x(Fonts& f, const Row& r)
{
    return (row_title_x64(f, r, true) + to64(tok::rowThumbIndent) + 32) >> 6;
}

Rect divider_tile(Fonts& f, const Row& r, int top, int* w64)
{
    int h = px(r.collection ? tok::rowCollection : r.song ? tok::rowSong : sz().rowHeight);
    int d = px(r.collection || r.song ? tok::dividerTileCollection : tok::dividerTile), x = px(tok::hubEdge);
    int w = f.width64(divider_role().style(), r.primary.c_str());
    int y = r.collection || r.song ? top : top + (h - d) / 2;
    if (w64)
        *w64 = w;
    return {x, y, x + std::max(d, (w + 63) / 64 + 2 * px(tok::letterInsetX)), y + d};
}

RingAt list_ring_at(const Row& r, int top, bool focused, int left)
{
    RingAt at;
    int h = px(r.collection ? tok::rowCollection : r.song ? tok::rowSong : sz().rowHeight);
    at.d = px(r.collection ? tok::rowPlayRing : sz().rowRing);
    at.cx = px(tok::hubEdge) + at.d / 2;
    at.cy = r.collection ? top + at.d / 2 : top + h / 2;
    at.stroke = px(focused ? tok::ringStrokeFocused : tok::ringStrokeIdle);
    at.clip = Rect{left, top, canvas_px(), top + h + r.lines.add[0] + r.lines.add[1]}.grow(ring_halo(at.d));
    return at;
}

Rect list_primary_run(Fonts& f, const Row& r, int top, bool ring, int left, GlowText& t)
{
    int h = px(r.collection ? tok::rowCollection : r.song ? tok::rowSong : sz().rowHeight);
    int right = px(canvas_w() - tok::hubEdge), primary_right = right;
    t.st = primary_role(r).style();
    t.base = list_row_base(f, r, top, t.st);
    t.x64 = row_title_x64(f, r, ring) + left * 64;
    if (!r.trailing.empty())
        primary_right = ((right * 64 - f.width64(count_role().style(), r.trailing.c_str())) >> 6) - px(tok::gutter);
    if (r.accent)
        accent_bold(t.st);
    size_t b = 0, e = 0;
    row_part(r.lines, 0, 0, 0, r.primary.size(), b, e);
    glow_line(t, r.primary, b, e);
    return Rect{t.x64 >> 6, top, primary_right, top + h + r.lines.add[0] + r.lines.add[1]};
}

Rect list_primary_lines(Fonts& f, const Row& r, int top, bool ring, int left, std::vector<GlowText>& t, size_t& n)
{
    n = r.lines.n[0];
    glow_text_room(t, n);
    Rect clip = list_primary_run(f, r, top, ring, left, t[0]);
    more_lines(f, r, t, n);
    return clip;
}

bool list_glow_text(Fonts& f, const Row& r, int top, bool ring, int left, GlowText& t, Rect& clip)
{
    if (r.kind != Row::Item || r.hide || (r.accent && !accent_off()))
        return false;
    clip = list_primary_run(f, r, top, ring, left, t);
    return true;
}

size_t list_glow_lines(Fonts& f, const Row& r, int top, bool ring, int left, std::vector<GlowText>& t, Rect& clip)
{
    size_t n = r.lines.n[0];
    glow_text_room(t, n);
    if (!list_glow_text(f, r, top, ring, left, t[0], clip))
        return 0;
    more_lines(f, r, t, n);
    return n;
}

Rect line_ink_box(Fonts& f, const TextStyle& st, const std::string& s, int x64, int base, bool* whole)
{
    int p = f.cap_px(st, s);
    Rect box{x64 >> 6, base - f.ascent(p), (x64 + f.width64(st, s.c_str()) + 63) >> 6, base + f.descent(p)};
    Rect ink;
    bool inked = f.line_box(st, s.c_str(), x64, base, ink);
    if (inked)
        box = box.unite(ink);
    if (whole)
        *whole = inked;
    return box;
}

Rect line_ink_box(Fonts& f, const GlowText& t, bool* whole)
{
    if (!t.e)
        return line_ink_box(f, t.st, t.s, t.x64, t.base, whole);
    thread_local GlyphRun run = reserved_run();
    glow_run(run, f, t);
    int p = f.cap_px(t.st, t.s);
    Rect box{t.x64 >> 6, t.base - f.ascent(p), (t.x64 + run.width64 + 63) >> 6, t.base + f.descent(p)};
    Rect ink;
    bool inked = f.line_box(run, t.x64, t.base, ink);
    if (inked)
        box = box.unite(ink);
    if (whole)
        *whole = inked;
    return box;
}

LineEdge line_edge(Fonts& f, const TextStyle& st, const char* s)
{
    LineEdge e{f.ascent(st.px), f.descent(st.px) + 1};
    Rect ink;
    e.whole = f.line_box(st, s, 0, 0, ink);
    if (e.whole) {
        e.up = std::max(e.up, -ink.y0);
        e.down = std::max(e.down, ink.y1);
    }
    return e;
}

const LineEdge& LineEdges::at(Fonts& f, const TextStyle& st, const char* s) const
{
    if (!e_.whole || px_ != st.px || weight_ != st.weight || landed_ != f.landed() || s_ != s) {
        s_ = s;
        px_ = st.px;
        weight_ = st.weight;
        landed_ = f.landed();
        e_ = line_edge(f, st, s);
    }
    return e_;
}

bool focus_binary(const Row& r) { return r.kind == Row::Divider; }

bool draw_list_row(Canvas& c, Fonts& f, GlyphCache* g, const Row& r, int top, fx alpha, bool focused,
                   PressGlow* glow, int64_t now, bool focus_shown, int left)
{
    bool ok = true;
    r.listed = left == 0;
    const RowLines& l = r.lines;
    int h = px(r.collection ? tok::rowCollection : r.song ? tok::rowSong : sz().rowHeight);
    int right = px(canvas_w() - tok::hubEdge), bottom = top + h + l.add[0] + l.add[1];
    Rect band{left, top, canvas_px(), bottom};
    if (r.kind == Row::Divider) {
        TextStyle st = divider_role().style();
        int w = 0;
        Rect t = divider_tile(f, r, top, &w);
        PageInk ink(c, InkRole::Tile, kPgTile, tile_line(t));
        draw_letter_tile(c, t, px(focused ? tok::letterTileBorderFocused : tok::letterTileBorder),
                         alpha256(focused ? tok::alpha_full : tok::letterTileBorderAlpha), palette(ui_scheme()).bg,
                         {});
        return draw_clipped(c, f, st, r.primary, (t.x1 - px(tok::letterInsetX)) * 64 - w,
                            t.y1 - px(tok::letterInsetBaseline), alpha256(divider_role().alpha), band, {}, kWhite);
    }
    TextStyle ps = primary_role(r).style();
    const Role& sr = r.collection ? role::listCollectionCount : secondary_role(r);
    TextStyle ss = sr.style();
    int base = list_row_base(f, r, top, ps);
    int x64 = row_title_x64(f, r, r.ring && g) + left * 64;
    if (r.ring && g) {
        PageInk ink(c, InkRole::Plane, kPgRing, top);
        RingAt at = list_ring_at(r, top, focused, left);
        int d = at.d, cx = at.cx, cy = at.cy, stroke = at.stroke;
        bool lit = r.ring_toggle ? r.ring_on : focused;
        int a = alpha256(lit ? tok::alpha_full : tok::alpha_mid);
        Rect keep = c.clip();
        c.set_clip((r.ring_lit > 0 ? at.clip : band).intersect(keep));
        draw_ring_press(c, *g, d, stroke, cx, cy, r.ring_lit);
        if (r.ring_scale != kOne) {
            Coverage rc, gc;
            int sd = fx_round(d * r.ring_scale);
            if (!r.ring_bare) {
                scale_coverage(g->ring(d, stroke), sd, rc);
                draw_centered(c, rc, cx, cy, kWhite, a);
            }
            if (!strcmp(r.glyph, "wifi")) {
                draw_wifi(c, *g, sd / 2, cx, cy, r.level, a);
            } else {
                scale_coverage(g->glyph(r.glyph, d / 2), sd / 2, gc);
                draw_centered(c, gc, cx, cy, kWhite, a);
            }
        } else {
            if (!r.ring_bare)
                draw_centered(c, g->ring(d, stroke), cx, cy, kWhite, a);
            if (!strcmp(r.glyph, "wifi"))
                draw_wifi(c, *g, d / 2, cx, cy, r.level, a);
            else
                draw_centered(c, g->glyph(r.glyph, d / 2), cx, cy, kWhite, a);
        }
        c.set_clip(keep);
    }
    if (!r.number.empty()) {
        PageInk ink(c, InkRole::Sub, kPgNumber, top);
        ok = draw_clipped(c, f, count_role().style(), r.number, to64(tok::hubEdge), base, alpha256(count_role().alpha),
                          band, {}, kWhite) && ok;
    }
    int primary_right = right;
    if (!r.trailing.empty()) {
        PageInk ink(c, InkRole::Sub, kPgTrail, top);
        TextStyle ts = count_role().style();
        int tx64 = right * 64 - f.width64(ts, r.trailing.c_str());
        ok = draw_clipped(c, f, ts, r.trailing, tx64, base, alpha256(count_role().alpha), band, {}, kWhite) && ok;
        primary_right = (tx64 >> 6) - px(tok::gutter);
    }
    PageInk title(c, InkRole::Plane, kPgTitle, top);
    Rect clip{x64 >> 6, top, primary_right, bottom}, sub{x64 >> 6, top, right, bottom};
    TextStyle ts = ps;
    if (r.accent)
        accent_bold(ts);
    thread_local std::vector<GlowText> gt;
    Rect gc;
    size_t gn = glow ? list_glow_lines(f, r, top, r.ring && g, left, gt, gc) : 0;
    if (gn)
        ok = glow->draw(c, f, gt, gn, gc, {}, now) && ok;
    int pgap = l.n[0] > 1 ? f.ascent(ps.px) + f.descent(ps.px) : 0;
    int sgap = l.n[1] > 1 ? f.ascent(ss.px) + f.descent(ss.px) : 0;
    for (int k = 0; k < l.n[0] && !r.hide; k++)
        ok = draw_row_part(c, f, ts, r.primary, l, 0, k, 0, x64, base + k * pgap,
                           r.accent && (!focus_shown || (r.ring && g)) ? 256 : alpha256(alpha), clip,
                           r.accent ? accent(ui_scheme()) : kWhite) &&
             ok;
    PageInk under(c, InkRole::Sub, kPgSub, top);
    if (r.song) {
        int sb = base + px(tok::songSubDrop) + l.add[0];
        size_t at = r.secondary.size() + 1, b = 0, e = 0, ab = 0, ae = 0;
        auto part = [&](const std::string& s, int k, size_t from, size_t& pb, size_t& pe) {
            pb = 0;
            pe = s.size();
            return !s.empty() && (l.n[1] < 2 || row_part(l, 1, k, from, s.size(), pb, pe));
        };
        if (!r.album.empty() && r.album_px != ss.px) {
            int il = 0, ir = 0, al = 0, ar = 0;
            r.album_x64 = 0;
            for (int k = 0; k < l.n[1]; k++)
                if (part(r.secondary, k, 0, b, e) && part(r.album, k, at, ab, ae)) {
                    f.ink64(ss, r.secondary.c_str() + b, il, ir);
                    f.ink64(ss, r.album.c_str(), al, ar);
                    r.album_x64 = ir + to64(tok::gutter) - al;
                }
            r.album_px = ss.px;
        }
        for (int k = 0; k < l.n[1]; k++) {
            int y = sb + k * sgap, ax = x64 + (part(r.secondary, k, 0, b, e) ? r.album_x64 : 0);
            if (!r.secondary.empty())
                ok = draw_row_part(c, f, ss, r.secondary, l, 1, k, 0, x64, y, alpha256(sr.alpha), sub, kWhite) && ok;
            if (!r.album.empty() && ax < right * 64)
                ok = draw_row_part(c, f, ss, r.album, l, 1, k, at, ax, y, alpha256(sr.alpha), sub, kWhite) && ok;
        }
        return ok;
    }
    if (!r.secondary.empty()) {
        int nb = top + (h - f.ascent(ps.px) - f.descent(ps.px)) / 2 + f.ascent(ps.px);
        int sb = (r.collection ? base + px(tok::rowCountDrop) + fx_round(fx_mul(tok::capHeight, fx_int(ss.px)))
                  : r.bold && r.primary.empty() ? nb - fx_round(fx_mul(tok::capHeight, fx_int(ps.px - ss.px)) / 2)
                                                : top + h - px(sz().rowTextInset) - f.descent(ss.px)) +
                 l.add[0];
        fx sa = r.lib_sub ? role::listLibSecondary.alpha : sr.alpha;
        for (int k = 0; k < l.n[1]; k++)
            ok = draw_row_part(c, f, ss, r.secondary, l, 1, k, 0, x64, sb + k * sgap, alpha256(sa), sub, kWhite) && ok;
    }
    return ok;
}

void search_box_frame(Canvas& c, Rect box, uint32_t rgb)
{
    int w = px(tok::searchBoxBorder), a = alpha256(tok::searchBoxBorderAlpha);
    Rect in = box.grow(-w);
    c.blend(in, rgb, alpha256(tok::searchBoxFillAlpha));
    for (Rect q : {Rect{box.x0, box.y0, box.x1, in.y0}, Rect{box.x0, in.y1, box.x1, box.y1},
                   Rect{box.x0, in.y0, in.x0, in.y1}, Rect{in.x1, in.y0, box.x1, in.y1}})
        c.blend(q, rgb, a);
}

bool draw_search_box(Canvas& c, Fonts& f, const std::string& query, int top, fx l, fx r, fx alpha, PressGlow* glow,
                     int64_t now, bool hide)
{
    PageInk ink(c, InkRole::Plane, kPgTitle, top);
    int w = px(tok::searchBoxBorder);
    Rect in{px(l) + w, top + w, px(r) - w, top + px(tok::searchBoxH) - w};
    search_box_frame(c, in.grow(w), kWhite);
    if (hide)
        return true;
    GlowText t;
    Rect clip;
    search_glow_text(f, query, top, l, r, t, clip);
    bool ok = !glow || glow->draw(c, f, {t}, 1, clip, {}, now);
    return draw_clipped(c, f, t.st, t.s, t.x64, t.base, alpha256(alpha), clip, {}, kWhite) && ok;
}

void search_glow_text(Fonts& f, const std::string& query, int top, fx l, fx r, GlowText& t, Rect& clip)
{
    int w = px(tok::searchBoxBorder);
    Rect in{px(l) + w, top + w, px(r) - w, top + px(tok::searchBoxH) - w};
    t.st = search_box_role(query).style();
    t.s = query.empty() ? kSearchHint : query;
    t.b = t.e = 0;
    t.x64 = to64(tok::hubEdge);
    t.base = search_box_base(f, top);
    clip = Rect{in.x0, in.y0, search_box_right(l, r), in.y1};
}

void warm_search_box(const std::string& query, std::vector<WarmText>& out)
{
    warm_add(out, search_box_role(query).style(), query.empty() ? kSearchHint : query);
}

bool list_row_word(Fonts& f, ListView& v, int row, std::string& text, TextStyle& st, fx& x, fx& base, fx& look,
                   int* cut)
{
    bool box = v.box_row && row == 0;
    if (!v.model() || row < 0 || row >= v.model()->count() || (!v.cell_x.empty() && !box))
        return false;
    pos64 y = (pos64)v.top() + v.row_top(row) - v.offset();
    if (y < (pos64)v.top() || y + v.row_h(row) > (pos64)v.bottom())
        return false;
    const Row& r = v.slot(row);
    if (r.kind != Row::Item || r.accent || r.primary.empty() || r.lines.n[0] > 1)
        return false;
    int top = v.row_px(row);
    if (box) {
        st = search_box_role(r.primary).style();
        text = r.primary;
        x = (fx)((int64_t)to64(tok::hubEdge) * 1024);
        base = fx_int(search_box_base(f, top));
        look = search_box_role(r.primary).alpha;
        if (cut)
            *cut = search_box_right(v.box_l, v.box_r);
        return true;
    }
    st = primary_role(r).style();
    int base_px = list_row_base(f, r, top, st);
    int x64 = row_title_x64(f, r, r.ring) + px(v.left) * 64, right = px(canvas_w() - tok::hubEdge);
    if (!r.trailing.empty())
        right = ((right * 64 - f.width64(count_role().style(), r.trailing.c_str())) >> 6) - px(tok::gutter);
    if (x64 + f.width64(st, r.primary.c_str()) > right * 64)
        return false;
    text = r.primary;
    x = (fx)((int64_t)x64 * 1024);
    base = fx_int(base_px);
    look = primary_role(r).alpha;
    return true;
}

void warm_list_row(const Row& r, std::vector<WarmText>& out)
{
    if (r.kind == Row::Divider) {
        warm_add(out, divider_role().style(), r.primary);
        return;
    }
    RowLines l = r.lines;
    l.end[0] = l.end[1] = kWholeLine;
    auto lines = [&](const TextStyle& st, const std::string& s, int t, size_t from) {
        for (int k = 0; k < l.n[t]; k++) {
            size_t b = 0, e = s.size();
            if (l.n[t] < 2 || row_part(l, t, k, from, s.size(), b, e))
                warm_add(out, st, row_part_text(s, b, e));
        }
    };
    if (r.kind == Row::Label) {
        lines(role::sectionLabel.style(), r.primary, 0, 0);
        return;
    }
    warm_add(out, count_role().style(), r.number);
    warm_add(out, count_role().style(), r.trailing);
    TextStyle ps = primary_role(r).style();
    lines(ps, r.primary, 0, 0);
    if (r.accent && accent_bold(ps))
        lines(ps, r.primary, 0, 0);
    lines((r.collection ? role::listCollectionCount : secondary_role(r)).style(), r.secondary, 1, 0);
    lines(secondary_role(r).style(), r.album, 1, r.secondary.size() + 1);
}

const char* const kWifiParts[] = {"wifiDot", "wifiArc1", "wifiArc2"};
const char* const kMicParts[] = {"micHead", "micBase"};

void draw_wifi(Canvas& c, GlyphCache& g, int size, int cx, int cy, int level, int a, uint32_t ink)
{
    for (int i = 0; i < 3; i++)
        draw_centered(c, g.glyph(kWifiParts[i], size), cx, cy, ink,
                      level < 0 || i < level ? a : a * alpha256(tok::alpha_low) >> 8);
}

void wifi_icons(std::vector<Icon>& out, int size)
{
    for (const char* n : kWifiParts)
        out.push_back({n, size});
}

void draw_mic(Canvas& c, GlyphCache& g, int size, int cx, int cy, int a, fx scale)
{
    for (const char* n : kMicParts)
        draw_centered(c, g.glyph(n, size, scale), cx, cy, kWhite, a);
}

void mic_icons(std::vector<Icon>& out, int size)
{
    for (const char* n : kMicParts)
        out.push_back({n, size});
}

static int settings_room64()
{
    return to64(canvas_w() - tok::hubEdge) - to64(tok::hubEdge) - (px(tok::gutter) << 6) + 64;
}

std::vector<std::string> settings_value_lines(Fonts& f, const Role& role, const std::string& title,
                                              const std::string& value, bool editable, bool mixed, size_t most)
{
    TextStyle ts = role.style(), vs = sz().settingsValue.style();
    if (editable)
        accent_bold(vs);
    if (mixed)
        vs.tcase = Case::Mixed;
    int room64 = settings_room64() - f.width64(ts, title.c_str());
    thread_local TextBlock b;
    wrap_block(f, vs, value, room64, {1, most, Break::Even, room64, false, false, true, true, true, false, true}, b);
    return block_strings(value, b);
}

std::vector<std::string> settings_value_shown(Fonts& f, const Role& role, const std::string& title,
                                              const std::string& value, bool editable, bool mixed, size_t most,
                                              bool split)
{
    TextStyle ts = role.style(), vs = sz().settingsValue.style();
    if (editable)
        accent_bold(vs);
    if (mixed)
        vs.tcase = Case::Mixed;
    int full64 = settings_room64();
    int room64 = full64 - f.width64(ts, title.c_str());
    thread_local TextBlock b;
    wrap_block(f, vs, value, room64, {1, most, Break::Even, room64, false, false, true, true, true, false, true}, b);
    bool one = b.lines.size() == 1 && !b.width64.empty();
    if (split && one && b.width64[0] > room64 && b.width64[0] <= full64) {
        thread_local TextBlock in;
        wrap_block(f, vs, value, room64, {1, most, Break::Even, room64, false, false, false, true}, in);
        bool fits = !in.lines.empty() && in.lines.size() <= most;
        for (int w : in.width64)
            fits = fits && w <= room64;
        for (const std::pair<size_t, size_t>& l : in.lines)
            fits = fits && (l.second >= value.size() || value[l.second] != ' ' || !unit_gap(value, l.second));
        if (fits)
            return block_strings(value, in);
    }
    if (one && b.width64[0] > full64)
        wrap_block(f, vs, value, full64, {1, most, Break::Even, full64, false, false, false, true}, b);
    return block_strings(value, b);
}

std::vector<std::string> settings_title_split(Fonts& f, const Role& role, const std::string& title, int comma64)
{
    thread_local TextBlock b;
    wrap_block(f, role.style(), title, INT_MAX, {2, 2, Break::Even, comma64, false, true, false, true, false}, b);
    return block_strings(title, b);
}

std::vector<std::string> settings_title_lines(Fonts& f, const Role& role, const std::string& title,
                                              const std::vector<std::string>& values, bool editable, bool mixed)
{
    TextStyle ts = role.style(), vs = sz().settingsValue.style();
    if (editable)
        accent_bold(vs);
    if (mixed)
        vs.tcase = Case::Mixed;
    int room64 = settings_room64();
    auto fits = [&](int t64, const std::string& v) { return t64 + f.width64(vs, v.c_str()) <= room64; };
    int whole = f.width64(ts, title.c_str());
    bool need = false, over = false;
    size_t most = (size_t)(tok::textLines >> kFxBits), n = 1;
    for (const std::string& v : values)
        if (!fits(whole, v) && settings_value_lines(f, role, title, v, editable, mixed).size() < 2) {
            need = true;
            over = over || !v.empty();
        }
    if (!need)
        return {title};
    std::vector<std::string> out = settings_title_split(f, role, title);
    if (!over)
        return out;
    if (out.size() > 1) {
        const std::string& wide = settings_wide_line(f, role, out);
        int left64 = room64 - f.width64(ts, wide.c_str());
        bool clear = true;
        for (const std::string& l : settings_value_shown(f, role, wide, values.back(), editable, mixed, most, true))
            clear = clear && f.width64(vs, l.c_str()) <= left64;
        if (clear)
            return out;
        out = {title};
    }
    for (const std::string& v : values)
        n = std::max(n, settings_value_shown(f, role, "", v, editable, mixed, most).size());
    out.resize(n + 1);
    return out;
}

bool settings_under(const std::vector<std::string>& lines) { return lines.size() > 1 && lines[1].empty(); }

int settings_title_form(const std::vector<std::string>& lines)
{
    return settings_under(lines) ? 1 - (int)lines.size() : (int)lines.size();
}

const std::string& settings_wide_line(Fonts& f, const Role& role, const std::vector<std::string>& lines)
{
    if (settings_under(lines))
        return lines[1];
    TextStyle ts = role.style();
    return lines.size() > 1 && f.width64(ts, lines[1].c_str()) > f.width64(ts, lines[0].c_str()) ? lines[1] : lines[0];
}

int settings_row_h(Fonts& f, const Role& role, const std::string& title, const std::string& value,
                   const std::vector<std::string>& words, bool mixed, size_t most, SettingsLines* laid)
{
    std::vector<std::string> lines = settings_row_lines(f, role, title, value, words, mixed);
    const std::string& wide = settings_wide_line(f, role, lines);
    bool under = settings_under(lines), split = lines.size() > 1 && !under;
    std::vector<std::string> shown = settings_value_shown(f, role, wide, value, true, mixed, most, split);
    size_t n = shown.size();
    for (const std::string& w : words)
        n = std::max(n, settings_value_shown(f, role, wide, w, true, mixed, most, split).size());
    if (laid) {
        laid->title = std::move(lines);
        laid->value = std::move(shown);
    }
    return settings_rows_h(f, under ? n + 1 : n);
}

int settings_rows_h(Fonts& f, size_t lines)
{
    int pitch = px(sz().settingsPitch), vpx = sz().settingsValue.style().px;
    int box = f.ascent(vpx) + f.descent(vpx);
    return std::max(pitch, (int)lines * box + std::max(0, pitch - 2 * box));
}

void settings_tops(const std::vector<int>& heights, std::vector<fx>& tops)
{
    int pitch = px(sz().settingsPitch);
    tops.assign(heights.size() + 1, 0);
    for (size_t i = 0; i < heights.size(); i++)
        tops[i + 1] = tops[i] + (heights[i] == pitch ? sz().settingsPitch : fx_div(fx_int(heights[i]), ppu()));
}

template <class L>
static int settings_value_run(Fonts& f, const Role& role, const std::string& title, const std::string& value, int top,
                              bool split, int h, bool edit, bool editable, int title_lines, bool mixed, size_t most,
                              const std::vector<std::string>* shown, bool cut, L&& line)
{
    if (h < 0)
        h = px(sz().settingsPitch);
    TextStyle ts = role.style(), vs = sz().settingsValue.style();
    if (edit)
        accent_bold(vs);
    if (mixed)
        vs.tcase = Case::Mixed;
    int right64 = to64(canvas_w() - tok::hubEdge);
    std::vector<std::string> own;
    if (!shown)
        own = split ? settings_value_shown(f, role, title, value, editable, mixed, most, title_lines > 1)
                    : std::vector<std::string>{value};
    const std::vector<std::string>& lines = shown ? *shown : own;
    int vasc = f.ascent(vs.px), vdesc = f.descent(vs.px);
    int pitch = lines.size() < 2 ? 0 : vasc + vdesc, span = lines.size() < 2 ? 0 : (int)(lines.size() - 1) * pitch;
    int asc = lines.size() < 2 ? f.ascent(ts.px) : vasc, desc = lines.size() < 2 ? f.descent(ts.px) : vdesc;
    int lead = lines.size() < 2 && title_lines > 1 ? px(sz().settingsTitlePitch) : 0;
    int base = top + (h - asc - span - lead - desc) / 2 + asc;
    if (title_lines < 0) {
        int down = 0;
        settings_title_at(f, role, (size_t)(1 - title_lines), top, 0, h, base, down);
        base += down;
    }
    int left64 = right64, edge64 = to64(tok::hubEdge);
    int from64 = cut ? ((edge64 + f.width64(ts, title.c_str()) + 63) & ~63) + (px(tok::gutter) << 6) : edge64;
    for (size_t l = 0; l < lines.size(); l++) {
        int vx64 = std::max(from64, right64 - f.width64(vs, lines[l].c_str()));
        left64 = std::min(left64, vx64);
        line(vs, lines[l], vx64, base + (int)l * pitch);
    }
    return title_lines < 0 ? right64 >> 6 : (left64 >> 6) - px(tok::gutter);
}

int settings_value_text(Fonts& f, const Role& role, const std::string& title, const std::string& value, int top,
                        std::vector<GlowText>& t, bool split, int h, bool edit, bool editable, int title_lines,
                        bool mixed, size_t most, const std::vector<std::string>* shown, bool cut)
{
    t.clear();
    return settings_value_run(f, role, title, value, top, split, h, edit, editable, title_lines, mixed, most, shown,
                              cut, [&](const TextStyle& vs, const std::string& s, int x64, int base) {
                                  t.push_back({vs, s, x64, base});
                              });
}

bool draw_settings_value(Canvas& c, Fonts& f, const Role& role, const std::string& title, const std::string& value,
                         int top, uint32_t rgb, int a256, int& clip_x, bool split, int h, bool edit, bool editable,
                         int title_lines, bool mixed, size_t most, const std::vector<std::string>* shown, bool cut)
{
    PageInk ink(c, InkRole::Sub, kPgTrail, top);
    bool ok = true;
    int edge64 = to64(tok::hubEdge), right = to64(canvas_w() - tok::hubEdge) >> 6;
    clip_x = settings_value_run(f, role, title, value, top, split, h, edit, editable, title_lines, mixed, most, shown,
                                cut, [&](const TextStyle& vs, const std::string& s, int x64, int base) {
                                    bool whole =
                                        x64 > edge64 && (!cut || x64 + f.width64(vs, s.c_str()) <= right << 6);
                                    ok = (whole ? f.draw(c, vs, s.c_str(), x64, base, rgb, a256)
                                                : draw_clipped(c, f, vs, s, x64, base, a256,
                                                               Rect{0, 0, right, kPortraitH}, {}, rgb)) &&
                                         ok;
                                });
    return ok;
}

Rect settings_title_at(Fonts& f, const Role& role, size_t lines, int top, int clip_x, int h, int& base, int& pitch)
{
    if (h < 0)
        h = px(sz().settingsPitch);
    TextStyle ts = role.style();
    int asc = f.ascent(ts.px), desc = f.descent(ts.px);
    int vpx = sz().settingsValue.style().px, more = lines > 2 ? (int)(lines - 2) * (f.ascent(vpx) + f.descent(vpx)) : 0;
    pitch = lines < 2 ? 0 : px(sz().settingsTitlePitch);
    base = top + (h - asc - pitch - more - desc) / 2 + asc;
    return Rect{0, top, clip_x, top + h};
}

void settings_glow_text(Fonts& f, const Role& role, const std::vector<std::string>& lines, int top, int clip_x, int h,
                        int x64, std::vector<GlowText>& t, Rect& clip)
{
    int base = 0, pitch = 0;
    clip = settings_title_at(f, role, lines.size(), top, clip_x, h, base, pitch);
    TextStyle ts = role.style();
    t.clear();
    for (size_t l = 0; l < lines.size() && !lines[l].empty(); l++)
        t.push_back({ts, lines[l], x64, base + (int)l * pitch});
}

bool draw_settings_title(Canvas& c, Fonts& f, const Role& role, const std::vector<std::string>& lines, int top, int a256,
                         int clip_x, int h, PressGlow* glow, int64_t now)
{
    int base = 0, pitch = 0;
    Rect clip = settings_title_at(f, role, lines.size(), top, clip_x, h, base, pitch);
    TextStyle ts = role.style();
    int room64 = clip.x1 * 64 - to64(tok::hubEdge);
    std::vector<std::string> cut;
    if (canvas_px() != kPortraitW)
        for (const std::string& s : lines)
            cut.push_back(f.width64(ts, s.c_str()) <= room64
                              ? s
                              : ellipsis_cut(f, ts, *f.layout(ts, s, Dir::Auto), s, 0, room64));
    const std::vector<std::string>& shown = cut.empty() ? lines : cut;
    PageInk ink(c, InkRole::Plane, kPgTitle, top);
    bool ok = true;
    if (glow) {
        std::vector<GlowText> gt;
        Rect gc;
        settings_glow_text(f, role, shown, top, clip_x, h, to64(tok::hubEdge), gt, gc);
        ok = glow->draw(c, f, gt, gt.size(), gc, {}, now);
    }
    for (size_t l = 0; l < shown.size() && !shown[l].empty(); l++)
        ok = draw_clipped(c, f, ts, shown[l], to64(tok::hubEdge), base + (int)l * pitch, a256, clip, {}, kWhite) && ok;
    return ok;
}

Rect settings_text_box(Fonts& f, const std::vector<GlowText>& t, Rect clip, const LineBox& box)
{
    Rect u;
    for (const GlowText& l : t)
        u = u.unite(box ? box(l) : line_ink_box(f, l));
    return u.intersect(clip);
}

Rect settings_value_box(Fonts& f, const std::vector<GlowText>& t, Rect band, const LineBox& box)
{
    int edge64 = to64(tok::hubEdge), right64 = to64(canvas_w() - tok::hubEdge);
    for (const GlowText& l : t)
        if (l.x64 <= edge64 || l.x64 + f.width64(l.st, l.s.c_str()) > right64)
            band.x1 = std::min(band.x1, right64 >> 6);
    return settings_text_box(f, t, band, box);
}

SettingsParts settings_row_parts(Fonts& f, const Role& role, const std::string& title, const std::string& value,
                                 int top, int bottom, const std::vector<std::string>& words, bool edit, bool mixed,
                                 const LineBox& box, int h, size_t most, const SettingsLines* laid)
{
    std::vector<std::string> own;
    if (!laid)
        own = settings_row_lines(f, role, title, value, words, mixed);
    const std::vector<std::string>& lines = laid ? laid->title : own;
    std::vector<GlowText> vt;
    SettingsParts p;
    int clip_x = settings_value_text(f, role, settings_wide_line(f, role, lines), value, top, vt, true, h, edit, true,
                                     settings_title_form(lines), mixed, most, laid ? &laid->value : nullptr);
    p.band = Rect{0, top, canvas_px(), bottom};
    p.value = settings_value_box(f, vt, p.band, box);
    settings_glow_text(f, role, lines, top, clip_x, h, to64(tok::hubEdge), p.glow, p.glow_clip);
    p.title = settings_text_box(f, p.glow, p.glow_clip, box);
    return p;
}

bool draw_settings_row(Canvas& c, Fonts& f, const Role& role, const std::string& title, const std::string& value, int top,
                       fx focus, const std::vector<std::string>& words, bool lit, PressGlow* glow, int64_t now,
                       bool edit, bool mixed, int h, size_t most, const SettingsLines* laid)
{
    fx ta = lit ? tok::alpha_full : fx_lerp(tok::type_settingsItem_alphaDim, tok::type_settingsItem_alpha, focus);
    fx va = fx_lerp(tok::settingsValueDim, tok::settingsValueFocused, focus);
    std::vector<std::string> own;
    if (!laid)
        own = settings_row_lines(f, role, title, value, words, mixed);
    const std::vector<std::string>& lines = laid ? laid->title : own;
    int clip_x = 0;
    bool ok = draw_settings_value(c, f, role, settings_wide_line(f, role, lines), value, top,
                                  edit ? accent(ui_scheme()) : kWhite, alpha256(edit ? kOne : va), clip_x, true, h, edit,
                                  true, settings_title_form(lines), mixed, most, laid ? &laid->value : nullptr);
    return draw_settings_title(c, f, role, lines, top, alpha256(ta), clip_x, h, glow, now) && ok;
}

int settings_drawn_h(Fonts& f, const Role& role, size_t title_lines, size_t value_lines)
{
    TextStyle ts = role.style(), vs = sz().settingsValue.style();
    int title = f.ascent(ts.px) + f.descent(ts.px), value = f.ascent(vs.px) + f.descent(vs.px);
    int drawn = title_lines > 1 ? title + px(sz().settingsTitlePitch) + (int)(title_lines - 2) * value : title;
    return value_lines > 1 ? std::max(drawn, (int)value_lines * value) : drawn;
}

int settings_sub_lay(Fonts& f, const Role& role, const char* sub, int drawn, int block, size_t most,
                     std::vector<std::string>& lines, int& pad, int& sub_y)
{
    TextStyle ts = role.style(), ss = sz().settingsSub.style();
    thread_local TextBlock sb;
    wrap_block(f, ss, sub, to64(canvas_w() - tok::hubEdge) - to64(tok::hubEdge), {1, most}, sb);
    lines.clear();
    for (const std::pair<size_t, size_t>& l : sb.lines)
        lines.emplace_back(sub + l.first, l.second - l.first);
    if (lines.empty())
        lines.push_back(sub);
    int gap = px(kOne), text = (f.ascent(ss.px) + f.descent(ss.px)) * (int)lines.size();
    int h = block + gap + text + 2 * fx_floor(ts.px * tok::settingsSubPad);
    pad = (h - drawn - gap - text) / 2;
    sub_y = pad + drawn + gap;
    return h;
}

Rect settings_sub_box(Fonts& f, const std::vector<std::string>& lines, int top, int sub_y, Rect clip,
                      const LineBox& box)
{
    TextStyle ss = sz().settingsSub.style();
    int line_h = f.ascent(ss.px) + f.descent(ss.px);
    std::vector<GlowText> st;
    for (size_t k = 0; k < lines.size(); k++)
        st.push_back({ss, lines[k].c_str(), to64(tok::hubEdge), top + sub_y + f.ascent(ss.px) + (int)k * line_h});
    return settings_text_box(f, st, clip, box);
}

bool draw_settings_sub(Canvas& c, Fonts& f, const std::vector<std::string>& lines, int top, int sub_y, Rect clip,
                       int a256)
{
    TextStyle ss = sz().settingsSub.style();
    int line_h = f.ascent(ss.px) + f.descent(ss.px);
    PageInk ink(c, InkRole::Sub, kPgSub, top);
    bool ok = true;
    for (size_t k = 0; k < lines.size(); k++)
        ok = draw_clipped(c, f, ss, lines[k], to64(tok::hubEdge), top + sub_y + f.ascent(ss.px) + (int)k * line_h, a256,
                          clip, {}, kWhite) &&
             ok;
    return ok;
}

Zoom tile_zoom(Rect t, fx press) { return {press, (t.x0 + t.x1) * 32, (t.y0 + t.y1) * 32}; }

void draw_art_tile(Canvas& c, const Image* img, Rect t, int b, const Zoom& z)
{
    if (!z.on()) {
        if (img)
            c.blit(*img, t.x0, t.y0);
        else
            c.fill(t, tok::color_tile);
        if (b)
            ring(c, t, b, 256);
        return;
    }
    Rect64 r = Rect64::of(t, z);
    if (b)
        c.fill_aa(Rect64::of(t.grow(b), z), kWhite, 256);
    if (img)
        c.blit_bilinear(*img, r, 256);
    else
        c.fill_aa(r, tok::color_tile, 256);
}

bool draw_art_tile(Canvas& c, Fonts& f, const Image* img, bool box, const std::string& name, Rect t, int b,
                   const Role& role, int lines)
{
    bool ok = true;
    if (img)
        c.blit(*img, t.x0, t.y0);
    else if (box)
        ok = draw_box_tile(c, f, role, name, t, lines);
    else
        c.fill(t, tok::color_tile);
    if (b)
        ring(c, t, b, 256);
    return ok;
}

GlyphRun reserved_run()
{
    GlyphRun r;
    r.g.reserve(kRunReserve);
    return r;
}

void grow_runs(std::vector<GlyphRun>& runs, size_t n)
{
    while (runs.size() < n)
        runs.push_back(reserved_run());
}

bool lift_lines(Fonts& f, const GlyphRun* runs, size_t n, int* base, int x64, Rect clip, bool rtl)
{
    for (size_t i = n; i > 1; i--) {
        const GlyphRun &up = runs[i - 2], &lo = runs[i - 1];
        int ut = 0, ub = 0, lt = 0, lb = 0, uh = 0, uhb = 0, lh = 0, lhb = 0;
        if (!f.ink_rows(up, rtl ? x64 - up.width64 : x64, clip.x0, clip.x1, ut, ub) ||
            !f.ink_rows(lo, rtl ? x64 - lo.width64 : x64, clip.x0, clip.x1, lt, lb) || !f.ho_band(up.st, uh, uhb) ||
            !f.ho_band(lo.st, lh, lhb))
            return false;
        int gap = base[i - 1] + lt - base[i - 2] - ub;
        int lift = lt < lh || ub > uhb ? std::max(0, fx_round(tok::markClearPx) - gap) : 0;
        for (size_t k = 0; k + 1 < i; k++)
            base[k] -= lift;
    }
    return true;
}

bool lift_lines(Fonts& f, const std::vector<GlyphRun>& runs, std::vector<int>& base, int x64, Rect clip, bool rtl)
{
    return lift_lines(f, runs.data(), runs.size(), base.data(), x64, clip, rtl);
}

int mark_drop(Fonts& f, const TextStyle& ts, const std::string& s, int x64, Rect clip, int base, int above, int* top)
{
    thread_local GlyphRun r = reserved_run();
    int t = 0, b = 0, band = 0;
    if (s.empty())
        return 0;
    if (above < 0)
        return -1;
    f.run_into(r, ts, s, Dir::Auto);
    if (!f.ink_rows(r, x64, clip.x0, clip.x1, t, b) || !f.ho_band(ts, band, b))
        return -1;
    if (t >= band)
        return 0;
    int drop = std::max(0, fx_round(tok::markClearPx) - (base + t - above));
    if (top)
        *top = base + drop + t;
    return drop;
}

bool draw_box_tile(Canvas& c, Fonts& f, const Role& role, const std::string& name, Rect t, int lines)
{
    inset_ring(c, t, tok::boxInset, tok::boxLine, alpha256(tok::boxLineAlpha));
    if (name.empty() || lines <= 0)
        return true;
    Rect in = t.grow(-px(tok::boxInset + tok::boxLine / 2));
    TextStyle ts = role.style();
    std::shared_ptr<const TextLayout> l = f.layout(ts, name, Dir::Auto);
    bool rtl = l->para.base & 1;
    int inset64 = to64(tok::boxInset + tok::boxCaptionX);
    int x64 = rtl ? t.x1 * 64 - inset64 : t.x0 * 64 + inset64;
    thread_local TextPrefix pre;
    thread_local std::vector<std::pair<size_t, size_t>> rows;
    thread_local std::vector<GlyphRun> runs;
    thread_local std::vector<int> base;
    if (!base.capacity()) {
        pre.g.reserve(kRunReserve);
        rows.reserve(kRunReserve);
        base.reserve(kRunReserve);
    }
    f.prefix64(ts, *l, pre);
    auto width = [&](size_t b, size_t e) {
        int w = 0;
        return pre.span64(*l, b, e, w) ? w : f.span64(ts, *l, b, e);
    };
    auto step = [&](size_t p, size_t end) { return cluster_next(*l, p, end); };
    int room64 = rtl ? x64 - in.x0 * 64 : in.x1 * 64 - x64;
    wrap_ranges(rows, l->text, room64, (size_t)lines, std::cref(width), std::cref(step));
    Rect keep = c.clip();
    c.set_clip(in.intersect(keep));
    bool ok = l->complete;
    fx pitch = (fx)((int64_t)tok::boxCaptionPitch * role.size / tok::type_boxCaptionLib_size);
    size_t n = rows.size();
    grow_runs(runs, n);
    if (base.size() < n)
        base.resize(n);
    for (size_t i = 0; i < n; i++) {
        size_t e = rows[i].second;
        if (i + 1 == n)
            e = fit_end(l->text, rows[i].first, e, room64, std::cref(width), std::cref(step), rtl);
        f.run_into(runs[i], ts, *l, rows[i].first, e);
        base[i] = t.y1 - px(tok::boxInset + tok::boxCaptionBase + (fx)(n - 1 - i) * pitch);
    }
    ok = lift_lines(f, runs.data(), n, base.data(), x64, in, rtl) && ok;
    for (size_t i = 0; i < n; i++)
        ok = f.draw(c, runs[i], rtl ? x64 - runs[i].width64 : x64, base[i], kWhite, alpha256(role.alpha)) && ok;
    c.set_clip(keep);
    return ok;
}

GlowRec tile_glow(const Image* img, bool box, Rect t, fx level)
{
    if (box && !(img && img->w == t.x1 - t.x0))
        return {t, px(tok::boxInset - tok::boxLine / 2), px(tok::boxInset + tok::boxLine / 2), level};
    return {t, 0, 0, level};
}

int tile_glow_reach() { return px(tok::tileGlowDilate) + px(tok::tileGlow); }

namespace {

struct GlowCoreJob {
    int w, h, src, hole, d, g, stage = 0, at;
    Coverage s, dil;
    std::vector<uint8_t> sa, sb, sl;
    DilateBands dilate;
    GlowBands glow;
    std::shared_ptr<Coverage> out;

    GlowCoreJob(int w_, int h_, int src_, int hole_)
        : w(w_), h(h_), src(src_), hole(hole_), d(px(tok::tileGlowDilate)), g(px(tok::tileGlow)), at(d + src_),
          dilate(sa, sb, sl), glow(sa, sb, sl), out(std::make_shared<Coverage>())
    {
        s.w = w + 2 * d;
        s.h = h + 2 * d;
        s.rot.assign((size_t)s.w * s.h, 0);
    }

    bool step()
    {
        int r = d + g;
        switch (stage) {
        case 0:
            if (at < d + h - src) {
                for (int x = d + src; x < d + w - src; x++)
                    s.rot[s.index(x, at)] = 255;
                at++;
            }
            if (at >= d + h - src) {
                dilate.begin(s, d, dil);
                stage = 1;
            }
            return false;
        case 1:
            if (dilate.step()) {
                glow.begin(dil, g, *out, 0, g);
                stage = 2;
            }
            return false;
        case 2:
            if (glow.step()) {
                stage = 3;
                at = r + hole;
            }
            return false;
        case 3:
            if (at < r + h - hole) {
                for (int x = r + hole; x < r + w - hole; x++)
                    out->rot[out->index(x, at)] = 0;
                at++;
            }
            if (at >= r + h - hole) {
                std::vector<uint8_t>().swap(s.rot);
                std::vector<uint8_t>().swap(dil.rot);
                std::vector<uint8_t>().swap(sa);
                std::vector<uint8_t>().swap(sb);
                std::vector<uint8_t>().swap(sl);
                stage = 4;
            }
            return stage == 4;
        }
        return true;
    }
};

struct GlowCoreEntry {
    uint64_t k;
    int reach;
    std::shared_ptr<Coverage> cov;
};

struct GlowShapeEntry {
    uint64_t k;
    std::shared_ptr<Coverage> cov;
};

struct GlowShapeJob {
    uint64_t key = 0;
    int w = 0, h = 0, src = 0, hole = 0, cw = 0, ch = 0, reach = 0, y = 0, bands = 0;
    bool active = false, expand = false;
    int64_t ns = 0;
    std::unique_ptr<GlowCoreJob> core;
    std::shared_ptr<Coverage> base, shape;
};

constexpr size_t kGlowCores = 4;
constexpr size_t kGlowShapes = 8;

std::vector<GlowCoreEntry> glow_cores;
std::vector<GlowShapeEntry> glow_shapes;
GlowShapeJob glow_pending;
uint32_t tile_glow_built = 0;

uint64_t glow_key(int w, int h, int src, int hole)
{
    return (uint64_t)(uint16_t)w << 48 | (uint64_t)(uint16_t)h << 32 | (uint64_t)(uint16_t)src << 16 |
           (uint16_t)hole;
}

void glow_job_start(GlowShapeJob& j, uint64_t key, int w, int h, int src, int hole)
{
    j = GlowShapeJob{};
    int r = tile_glow_reach(), n = 2 * std::max(src + r, hole) + 3;
    j.key = key;
    j.w = w;
    j.h = h;
    j.src = src;
    j.hole = hole;
    j.reach = r;
    j.expand = w >= n && h >= n;
    j.cw = j.expand ? n : w;
    j.ch = j.expand ? n : h;
    j.active = true;
    tile_glow_built++;
    uint64_t ck = glow_key(j.cw, j.ch, src, hole);
    for (const GlowCoreEntry& e : glow_cores)
        if (e.k == ck && e.reach == r)
            j.base = e.cov;
    if (!j.base)
        j.core = std::make_unique<GlowCoreJob>(j.cw, j.ch, src, hole);
}

bool glow_job_step(GlowShapeJob& j)
{
    if (j.core) {
        if (!j.core->step())
            return false;
        uint64_t ck = glow_key(j.cw, j.ch, j.src, j.hole);
        j.base = j.core->out;
        j.core.reset();
        const GlowCoreEntry* have = nullptr;
        for (const GlowCoreEntry& e : glow_cores)
            if (e.k == ck && e.reach == j.reach)
                have = &e;
        if (have)
            j.base = have->cov;
        else {
            if (glow_cores.size() >= kGlowCores)
                glow_cores.erase(glow_cores.begin());
            glow_cores.push_back({ck, j.reach, j.base});
        }
    }
    if (j.expand) {
        int ew = j.w + 2 * j.reach, eh = j.h + 2 * j.reach;
        if (!j.shape)
            j.shape = std::make_shared<Coverage>();
        int y1 = std::min(eh, j.y + 1);
        expand_coverage_rows(*j.base, ew, eh, *j.shape, j.y, y1);
        j.y = y1;
        if (y1 < eh)
            return false;
    } else
        j.shape = j.base;
    if (glow_shapes.size() >= kGlowShapes)
        glow_shapes.erase(glow_shapes.begin());
    glow_shapes.push_back({j.key, j.shape});
    j.base.reset();
    j.shape.reset();
    j.active = false;
    return true;
}

bool glow_job_run(GlowShapeJob& j, int64_t until)
{
    int64_t t0 = prof::mono_ns();
    bool done = false;
    for (int n = 1; !(done = glow_job_step(j)) && (!until || n++ % 8 || prof::mono_ns() < until);) {
    }
    j.ns += prof::mono_ns() - t0;
    j.bands++;
    if (done)
        log_info("funeos: tile glow %dx%d %d %d %.2f ms %s %d bands\n", j.w, j.h, j.src, j.hole, j.ns / 1e6,
                 j.expand ? "core" : "whole", j.bands);
    return done;
}

const Coverage* glow_shape_find(uint64_t k)
{
    for (const GlowShapeEntry& e : glow_shapes)
        if (e.k == k)
            return e.cov.get();
    return nullptr;
}

}

uint32_t tile_glow_builds() { return tile_glow_built; }

static const Coverage& tile_glow_cov(int w, int h, int src, int hole)
{
    uint64_t k = glow_key(w, h, src, hole);
    if (const Coverage* c = glow_shape_find(k))
        return *c;
    GlowShapeJob local;
    GlowShapeJob& j = glow_pending.active && glow_pending.key == k ? glow_pending : local;
    if (!j.active)
        glow_job_start(j, k, w, h, src, hole);
    glow_job_run(j, 0);
    return *glow_shapes.back().cov;
}

bool tile_glow_have(const GlowRec& g)
{
    int w = g.r.x1 - g.r.x0, h = g.r.y1 - g.r.y0;
    return w <= 0 || h <= 0 || glow_shape_find(glow_key(w, h, g.src, g.hole));
}

void tile_glow_drop_pending() { glow_pending = GlowShapeJob{}; }

GlowWarm tile_glow_warm(const GlowRec& g, int64_t until)
{
    int w = g.r.x1 - g.r.x0, h = g.r.y1 - g.r.y0;
    if (w <= 0 || h <= 0)
        return GlowWarm::Have;
    uint64_t k = glow_key(w, h, g.src, g.hole);
    if (glow_shape_find(k))
        return GlowWarm::Have;
    if (glow_pending.active && glow_pending.key != k)
        glow_pending = GlowShapeJob{};
    if (!glow_pending.active)
        glow_job_start(glow_pending, k, w, h, g.src, g.hole);
    return glow_job_run(glow_pending, until) ? GlowWarm::Built : GlowWarm::More;
}

void draw_press_glow(Canvas& c, const GlowRec& g, const std::vector<Rect>& holes)
{
    paint_press_glow(c, g, holes, alpha256(fx_mul(tok::tileGlowAlpha, g.level)));
}

template <class Part>
static void press_glow_parts(const GlowRec& g, const std::vector<Rect>& holes, Rect keep, Part&& part)
{
    int r = tile_glow_reach();
    Rect box = g.r.grow(r).intersect(g.clip.empty() ? keep : g.clip.intersect(keep));
    if (box.empty())
        return;
    static std::vector<Rect> in;
    static std::vector<int> ys;
    static std::vector<std::pair<int, int>> xs;
    in.clear();
    ys.assign({box.y0, box.y1});
    for (const Rect& o : holes) {
        Rect q = o.intersect(box);
        if (q.empty())
            continue;
        in.push_back(q);
        ys.push_back(q.y0);
        ys.push_back(q.y1);
    }
    std::sort(ys.begin(), ys.end());
    ys.erase(std::unique(ys.begin(), ys.end()), ys.end());
    for (size_t i = 0; i + 1 < ys.size(); i++) {
        int y0 = ys[i], y1 = ys[i + 1];
        xs.clear();
        for (const Rect& q : in)
            if (q.y0 <= y0 && q.y1 >= y1)
                xs.emplace_back(q.x0, q.x1);
        std::sort(xs.begin(), xs.end());
        int x = box.x0;
        for (const auto& v : xs) {
            if (x < v.first)
                part(x, y0, v.first, y1);
            x = std::max(x, v.second);
        }
        if (x < box.x1)
            part(x, y0, box.x1, y1);
    }
}

void paint_press_glow(Canvas& c, const GlowRec& g, const std::vector<Rect>& holes, int a)
{
    int w = g.r.x1 - g.r.x0, h = g.r.y1 - g.r.y0, r = tile_glow_reach();
    if (w <= 0 || h <= 0 || a <= 0)
        return;
    const Coverage& out = tile_glow_cov(w, h, g.src, g.hole);
    Rect keep = c.clip();
    press_glow_parts(g, holes, keep, [&](int x0, int y0, int x1, int y1) {
        c.set_clip({x0, y0, x1, y1});
        c.coverage(out.rot.data(), out.w, out.h, g.r.x0 - r, g.r.y0 - r, kWhite, a);
    });
    c.set_clip(keep);
}

void paint_press_glow_cover(uint8_t* dst, int stride, Rect clip, const GlowRec& g, const std::vector<Rect>& holes)
{
    int w = g.r.x1 - g.r.x0, h = g.r.y1 - g.r.y0, r = tile_glow_reach();
    if (w <= 0 || h <= 0)
        return;
    const Coverage& out = tile_glow_cov(w, h, g.src, g.hole);
    int ox = g.r.x0 - r, oy = g.r.y0 - r;
    press_glow_parts(g, holes, clip, [&](int x0, int y0, int x1, int y1) {
        Rect pr = Rect{x0, y0, x1, y1}.intersect(Rect{ox, oy, ox + out.w, oy + out.h});
        for (int y = pr.y0; y < pr.y1; y++) {
            const uint8_t* s = out.rot.data() + (size_t)(y - oy) * out.w + (pr.x0 - ox);
            uint8_t* d = dst + (size_t)y * stride + pr.x0;
            for (int i = 0; i < pr.x1 - pr.x0; i++)
                if (s[i])
                    d[i] = s[i];
        }
    });
}

void draw_press_glows(Canvas& c, const std::vector<GlowRec>& recs, const std::vector<Rect>& holes)
{
    for (const GlowRec& g : recs) {
        PageInk ink(c, InkRole::Tile, kPgTile, tile_line(g.r));
        draw_press_glow(c, g, holes);
    }
}

void draw_ring_press(Canvas& c, GlyphCache& g, int d, int stroke, int cx, int cy, fx lit, int a256)
{
    draw_ring_press(c, g, d, stroke, cx, cy, lit, a256, ring_halo(d), 0, kOne);
}

void draw_ring_press(Canvas& c, GlyphCache& g, int d, int stroke, int cx, int cy, fx lit, int a256, int halo,
                     int spread, fx halo_a)
{
    if (lit <= 0 || d <= 0)
        return;
    draw_ring_halo(c, g, d, stroke, cx, cy, alpha256(fx_mul(lit, halo_a)) * a256 >> 8, halo, spread);
    draw_ring_disc(c, g, d, stroke, cx, cy, alpha256(fx_mul(lit, tok::vol_discAlpha)) * a256 >> 8);
}

void draw_ring_halo(Canvas& c, GlyphCache& g, int d, int stroke, int cx, int cy, int a, int halo, int spread)
{
    draw_centered(c, g.halo(d, stroke, halo, spread), cx, cy, kWhite, a);
}

void draw_ring_disc(Canvas& c, GlyphCache& g, int d, int stroke, int cx, int cy, int a)
{
    int in = d - 2 * stroke;
    if (in > 0)
        draw_centered(c, g.ring(in, in / 2), cx, cy, kWhite, a);
}

void draw_ring_part_arc(Canvas& c, const Coverage& part, const Coverage& arc, int cx, int cy, uint32_t ink, int a)
{
    if (part.w <= 0 || a <= 0)
        return;
    thread_local std::vector<uint8_t> white, tint;
    size_t n = (size_t)part.w * (size_t)part.h;
    white.resize(n);
    tint.resize(n);
    int x0 = cx - part.w / 2, y0 = cy - part.h / 2, ax = x0 - (cx - arc.w / 2), ay = y0 - (cy - arc.h / 2);
    for (int y = 0; y < part.h; y++) {
        int ty = y + ay;
        for (int x = 0; x < part.w; x++) {
            int p = part.rot[part.index(x, y)], tx = x + ax;
            int h = p ? (p + 1) * a >> 8 : 0;
            int k = tx >= 0 && tx < arc.w && ty >= 0 && ty < arc.h ? arc.rot[arc.index(tx, ty)] : 0;
            int s = k ? k + 1 : 0, hs = h * s;
            int w = !s ? h : hs < 65536 ? (h * (256 - s) * 256 + (65536 - hs) / 2) / (65536 - hs) : 0;
            int t = (hs + 128) >> 8;
            size_t i = (size_t)y * (size_t)part.w + (size_t)x;
            white[i] = (uint8_t)std::max(w - 1, 0);
            tint[i] = (uint8_t)std::max(t - 1, 0);
        }
    }
    c.coverage(white.data(), part.w, part.h, x0, y0, kWhite, 256);
    c.coverage(tint.data(), part.w, part.h, x0, y0, ink, 256);
}

void draw_glyph_press(Canvas& c, GlyphCache& g, const char* name, int size, int cx, int cy, fx lit, int a256)
{
    if (lit <= 0 || size <= 0)
        return;
    draw_centered(c, g.glow(name, size, px(tok::pressGlowDilate), px(tok::pressGlow)), cx, cy, kWhite,
                  alpha256(fx_mul(lit, tok::pressGlowAlpha)) * a256 >> 8);
}

void draw_letter_tile(Canvas& c, Rect t, int bw, int ba, uint32_t ground, const Zoom& z)
{
    if (!z.on()) {
        c.fill(t, ground);
        c.blend({t.x0, t.y0, t.x1, t.y0 + bw}, kWhite, ba);
        c.blend({t.x0, t.y1 - bw, t.x1, t.y1}, kWhite, ba);
        c.blend({t.x0, t.y0 + bw, t.x0 + bw, t.y1 - bw}, kWhite, ba);
        c.blend({t.x1 - bw, t.y0 + bw, t.x1, t.y1 - bw}, kWhite, ba);
        return;
    }
    Rect64 r = Rect64::of(t, z);
    c.fill_aa(r, ground, 256);
    c.frame_aa(r, Rect64::of(t.grow(-bw), z), kWhite, ba);
}

int draw_power(Canvas& c, GlyphCache& g, PowerSign sign, int size, int right, int cy, int a, uint32_t ink)
{
    if (sign == PowerSign::None)
        return 0;
    bool bolt = sign == PowerSign::Charging;
    int w = (size * (bolt ? kBoltInk : kPlugInk) + fx_round(tok::glyphBox) - 1) / fx_round(tok::glyphBox);
    draw_centered(c, g.glyph(bolt ? "bolt" : "plug", size), right - w / 2, cy, ink, a);
    return w;
}

bool draw_status(Canvas& c, Fonts& f, GlyphCache& g, const BatteryLook& power, PlayState st, int a, bool bluetooth,
                 const std::string& clock, bool percent, int wifi, int volume, const StatusBox& box, bool phone,
                 uint32_t ink, int* x0)
{
    int size = px(box.height), top = px(box.top), gap = px(box.gap);
    int right = px(canvas_w() - box.right);
    Role tr = role::time;
    tr.size = box.text;
    TextStyle ts = tr.style();
    int base = top + (size - f.ascent(ts.px) - f.descent(ts.px)) / 2 + f.ascent(ts.px);
    int ta = alpha256(role::time.alpha) * a >> 8;
    bool ok = true;
    int battery = power.level;
    if (battery >= 0) {
        bool low = battery < (tok::batteryLowPercent >> kFxBits);
        uint32_t rgb = low ? accent(Scheme::Dark) : ink;
        if (percent || (low && accent_off())) {
            std::string n = std::to_string(std::min(battery, 100)) + "%";
            int w64 = f.width64(ts, n.c_str());
            ok = f.draw(c, ts, n.c_str(), right * 64 - w64, base, rgb, ta) && ok;
            right -= (w64 + 63) / 64 + gap;
        } else if (box.battery_w > 0) {
            int bw = px(box.battery_w), bh = px(box.battery_h);
            int sk = std::max(1, px(box.battery_h * 2 / 9)), nub = std::max(1, px(box.battery_nub));
            int nh = std::max(1, px(box.battery_nub_h));
            int n0 = right - bw, x0 = n0 + nub, x1 = right, y0 = top + size / 2 - bh / 2, y1 = y0 + bh;
            c.blend({x0, y0, x1, y0 + sk}, rgb, a);
            c.blend({x0, y1 - sk, x1, y1}, rgb, a);
            c.blend({x0, y0 + sk, x0 + sk, y1 - sk}, rgb, a);
            c.blend({x1 - sk, y0 + sk, x1, y1 - sk}, rgb, a);
            int ny = y0 + (bh - nh) / 2;
            c.blend({n0, ny, x0, ny + nh}, rgb, a);
            for (int k = 1; k <= nub / 2; k++) {
                c.blend({n0 + k, ny - k, x0, ny - k + 1}, rgb, a);
                c.blend({n0 + k, ny + nh + k - 1, x0, ny + nh + k}, rgb, a);
            }
            int iw = x1 - x0 - 2 * sk, ih = bh - 2 * sk;
            int ix = std::max(1, (iw + 9) / 18), iy = std::max(1, (ih + 5) / 10);
            int rx = x1 - sk - ix, ly = y0 + sk + iy, fw = iw - 2 * ix;
            c.blend({rx - fw * std::min(battery, 100) / 100, ly, rx, y1 - sk - iy}, rgb, a);
            right = n0 - gap;
        } else {
            int x0 = right - size;
            draw_centered(c, g.glyph("battery", size), x0 + size / 2, top + size / 2, rgb, a);
            int box = fx_round(tok::glyphBox);
            int bx = fx_round(tok::statusBatteryX), by = fx_round(tok::statusBatteryY);
            int bw = fx_round(tok::statusBatteryW), bh = fx_round(tok::statusBatteryH);
            int lx = x0 + bx * size / box, lw = bw * size * std::min(battery, 100) / (box * 100);
            c.blend({lx, top + by * size / box, lx + lw, top + (by + bh) * size / box}, rgb, a);
            right = x0 - gap;
        }
    }
    if (power.power != PowerSign::None) {
        if (battery >= 0)
            right += gap / 2;
        right -= draw_power(c, g, power.power, size, right, top + size / 2, a, ink) + gap;
    }
    if (bluetooth) {
        draw_centered(c, g.glyph("bluetooth", size), right - size / 2, top + size / 2, ink, a);
        right -= size + gap;
    }
    if (phone) {
        draw_centered(c, g.glyph("phone", size), right - size / 2, top + size / 2, ink, a);
        right -= size + gap;
    }
    if (st != PlayState::None) {
        bool seek = st == PlayState::SeekForward || st == PlayState::SeekBack;
        const char* name = st == PlayState::Playing  ? "play"
                           : st == PlayState::Paused ? "pause"
                           : st == PlayState::SeekForward ? "seekForward"
                                                          : "seekBack";
        int dx = seek ? (size * kSeekInkDx + fx_round(tok::glyphBox) / 2) / fx_round(tok::glyphBox) : 0;
        draw_centered(c, g.glyph(name, size), right - size / 2 + dx, top + size / 2, ink, a);
        right -= size + gap;
    }
    if (wifi >= 0) {
        draw_wifi(c, g, size, right - size / 2, top + size / 2, wifi, a, ink);
        right -= size + gap;
    }
    if (!clock.empty()) {
        int w64 = f.width64(ts, clock.c_str());
        ok = f.draw(c, ts, clock.c_str(), right * 64 - w64, base, ink, ta) && ok;
        right -= (w64 + 63) / 64 + gap;
    }
    int left = std_px(box.left) + gap;
    std::string n = volume >= 0 ? std::to_string(volume) : "";
    int w64 = n.empty() ? 0 : f.width64(ts, n.c_str());
    if (!n.empty() && right - (w64 + 63) / 64 - gap - size >= left) {
        ok = f.draw(c, ts, n.c_str(), right * 64 - w64, base, ink, ta) && ok;
        right -= (w64 + 63) / 64 + gap;
        draw_centered(c, g.glyph("speaker", size), right - size / 2, top + size / 2, ink, a);
        draw_centered(c, g.glyph("speakerWaves", size), right - size / 2, top + size / 2, ink, a);
        right -= size + gap;
    }
    if (x0)
        *x0 = right + gap;
    return ok;
}

void status_icons(std::vector<Icon>& out, const StatusBox& box)
{
    int size = px(box.height);
    for (const char* n :
         {"battery", "bluetooth", "phone", "play", "pause", "seekForward", "seekBack", "speaker", "speakerWaves",
          "bolt", "plug"})
        out.push_back({n, size});
    wifi_icons(out, size);
}

}
