#include "overlay.h"

#include <algorithm>
#include <climits>
#include <optional>

#include "../core/curves.h"
#include "../core/gesture.h"
#include "../gfx/wrap.h"
#include "../lib/util.h"
#include "accent.h"
#include "rows.h"
#include "scrollbar.h"
#include "size.h"

namespace fd {

namespace {

int to64(fx u) { return (to_px(u) + 512) >> 10; }
constexpr JumpLay kJump = jump_lay();
constexpr int kSlots = kJump.cols;
constexpr int kExitCells = tok::jumpExitCells >> kFxBits;
constexpr int kSlotCount = kSectionCount + kExitCells;
constexpr int kRows = (kSlotCount + kSlots - 1) / kSlots;
constexpr fx kPitch = kJump.pitch;
constexpr fx kTile = kJump.pitch - kJump.gap;
constexpr fx kLeft = kJump.left;
constexpr int kLatinSections = 27;
constexpr int kSearchSlot = kLatinSections + 1;
constexpr int ms_of(fx t) { return t >> kFxBits; }

int slot_of(int i)
{
    if (i == JumpGrid::kExit)
        return 0;
    if (i == JumpGrid::kSearch)
        return kSearchSlot;
    return i < kLatinSections ? i + 1 : i + kExitCells;
}

int item_of(int slot)
{
    if (slot == 0)
        return JumpGrid::kExit;
    if (slot == kSearchSlot)
        return JumpGrid::kSearch;
    return slot < kSearchSlot ? slot - 1 : slot - kExitCells;
}

pos64 row_top(int slot) { return (pos64)kJump.top + (pos64)(slot / kSlots) * kPitch; }

const Role& letter_role() { return role::jumpCell; }

void border(Canvas& c, Rect t, int bw, uint32_t rgb, int a)
{
    c.blend({t.x0, t.y0, t.x1, t.y0 + bw}, rgb, a);
    c.blend({t.x0, t.y1 - bw, t.x1, t.y1}, rgb, a);
    c.blend({t.x0, t.y0 + bw, t.x0 + bw, t.y1 - bw}, rgb, a);
    c.blend({t.x1 - bw, t.y0 + bw, t.x1, t.y1 - bw}, rgb, a);
}

size_t fit_bytes(Fonts& f, const TextStyle& s, const std::string& t, int width64)
{
    const char* p = t.c_str();
    const char* end = p + t.size();
    size_t fit = 0;
    while (p < end) {
        const char* q = p;
        utf8_next(q, end);
        if (f.width64(s, t.substr(0, (size_t)(q - t.c_str())).c_str()) > width64)
            break;
        fit = (size_t)(q - t.c_str());
        p = q;
    }
    return fit;
}

std::string fit_tail(Fonts& f, const TextStyle& s, const std::string& t, size_t tail, int width64)
{
    std::string head = t.substr(0, t.size() - tail), end = t.substr(t.size() - tail);
    while (f.width64(s, (head + end).c_str()) > width64) {
        size_t sp = head.rfind(' ');
        if (sp == std::string::npos || sp == 0)
            break;
        head.resize(sp);
        while (!head.empty() && head.back() == ' ')
            head.pop_back();
    }
    return head + end;
}

size_t wrap_at(Fonts& f, const TextStyle& s, const std::string& t, int width64)
{
    std::vector<std::string> first = wrap_lines(f, s, t, width64, 1);
    size_t k = first.empty() ? 0 : first[0].size();
    if (k > 0 && k < t.size() && t.compare(0, k, first[0]) == 0) {
        size_t r = t.find_first_not_of(' ', k);
        if (r == std::string::npos || f.width64(s, t.c_str() + r) <= width64)
            return k;
    }
    return fit_bytes(f, s, t, width64);
}

fx progress(int64_t e, int dur) { return (fx)std::clamp<int64_t>(dur > 0 ? e * kOne / dur : kOne, 0, kOne); }

int share_ms(fx t, fx share) { return (int)((int64_t)ms_of(t) * share / kOne); }

}

SheetLook sheet_in(int64_t e)
{
    return {curve(Curve::EaseOut, progress(e, ms_of(tok::motion_sheet))),
            curve(Curve::EaseOut, progress(e, ms_of(tok::motion_sheetFade))),
            curve(Curve::EaseOut, progress(e, ms_of(tok::motion_sheetScrimIn)))};
}

SheetLook sheet_out(int64_t e, SheetLook from)
{
    fx rise = progress(e, share_ms(tok::motion_sheetClose, from.rise));
    fx fade = curve(Curve::SmoothStep, progress(e, share_ms(tok::motion_sheetCloseFade, from.alpha)));
    fx scrim = curve(Curve::EaseOut, progress(e, share_ms(tok::motion_sheetScrimOut, from.scrim)));
    return {fx_mul(from.rise, kOne - rise), fx_mul(from.alpha, kOne - fade), fx_mul(from.scrim, kOne - scrim)};
}

int sheet_in_ms()
{
    return std::max({ms_of(tok::motion_sheet), ms_of(tok::motion_sheetFade), ms_of(tok::motion_sheetScrimIn)});
}

int sheet_out_ms(SheetLook from)
{
    return std::max({share_ms(tok::motion_sheetClose, from.rise), share_ms(tok::motion_sheetCloseFade, from.alpha),
                     share_ms(tok::motion_sheetScrimOut, from.scrim)});
}

void Menu::open(Form f, const std::string& title, const std::vector<std::string>& items, int64_t now, bool read_only,
                int mixed_row, bool mixed_title, int lead)
{
    serial_++;
    form_ = f;
    read_only_ = read_only;
    title_clip_ = false;
    value_ = wrap_ = cells_ = false;
    mark_ = edit_ = -1;
    values_.clear();
    mixed_.clear();
    wraps_.clear();
    subs_.clear();
    tails_.clear();
    fit_.clear();
    fit_keys_.clear();
    swatches_.clear();
    pin_ = max_first_ = 0;
    mixed_title_ = mixed_title;
    mixed_row_ = mixed_row;
    lead_ = read_only ? 0 : std::clamp(lead, 0, std::max(0, (int)items.size() - 1));
    title_ = title;
    model_.items = items;
    list_.attach(&model_, sz().settingsPitch, 0, sz().settingsPitch * (int)items.size());
    list_.set_focus(lead_, 0, now, false);
    first_ = 0;
    shown_ = (int)items.size();
    fade_ = ThumbFade{};
    bar_ = thumb_ = Thumb{};
    drawn_first_ = -1;
    held_ = false;
    free_ = flow_ = false;
    press_ = -1;
    unglow_ = false;
    glow_.clear();
}

void Menu::value(int focus, int mark, bool wrap, int64_t now)
{
    value_ = true;
    mark_ = mark;
    wrap_ = wrap;
    free_ = false;
    list_.set_focus(std::clamp(focus, lead_, std::max(lead_, model_.count() - 1)), 0, now, false);
}

void Menu::cells(std::vector<std::string> values, std::vector<bool> mixed, int edit)
{
    cells_ = true;
    values_ = std::move(values);
    mixed_ = std::move(mixed);
    edit_ = edit;
}

Rect Menu::render(Canvas& c, Fonts& f, int64_t now, bool thumb)
{
    std::optional<Scope> std_scope;
    if (kept_)
        std_scope.emplace(Fit::Kept, "menu");
    TextStyle ts = role::dialogTitle.std_style(), is = sz().dialogItem.style(), ms = is, vs = sz().settingsValue.style(),
              cs = sz().listCount.style();
    Rect keep = c.clip();
    ms.tcase = Case::Mixed;
    if (mixed_title_)
        ts.tcase = Case::Mixed;
    int pitch = px(sz().settingsPitch), edge = px(tok::edge);
    int n = model_.count();
    auto value_style = [&](int i) {
        TextStyle s = vs;
        if (i == edit_)
            accent_bold(s);
        return s;
    };
    int title_h = title_.empty() ? 0 : f.ascent(ts.px) + f.descent(ts.px);
    int top, title_base;
    Rect bounds;
    int vis = n;
    bool parts = !wraps_.empty() || !subs_.empty();
    pin_ = (form_ == Sheet && (value_ || cells_)) || parts ? lead_ : 0;
    std::vector<size_t> cut((size_t)n, 0);
    std::vector<int> h((size_t)n, pitch), vx((size_t)n, INT_MIN);
    if (fit_.size() != (size_t)n) {
        fit_.assign((size_t)n, std::string());
        fit_keys_.assign((size_t)n, FitKey{});
    }
    for (int i = 0; i < n; i++) {
        bool line = read_only_ || i < lead_, note = value_ && i < lead_;
        bool mixed = i == mixed_row_ || ((size_t)i < mixed_.size() && mixed_[(size_t)i]);
        int clip_x = kPortraitW - edge;
        if ((size_t)i < values_.size() && !values_[(size_t)i].empty()) {
            vx[(size_t)i] = to64(canvas_w() - tok::edge) - f.width64(value_style(i), values_[(size_t)i].c_str());
            clip_x = (vx[(size_t)i] >> 6) - px(tok::gutter);
        }
        int si = i - lead_;
        if (parts && i < lead_) {
            const TextStyle& s = mixed ? ms : is;
            if ((size_t)i < wraps_.size() && !wraps_[(size_t)i].empty())
                h[(size_t)i] += f.ascent(s.px) + f.descent(s.px);
            if ((size_t)i < subs_.size() && !subs_[(size_t)i].empty())
                h[(size_t)i] += f.ascent(cs.px) + f.descent(cs.px);
            continue;
        }
        if (form_ != Sheet || !line || note || !mixed || (!read_only_ && i >= pin_) ||
            (si >= 0 && (size_t)si < swatches_.size()))
            continue;
        const std::string& t = model_.items[(size_t)i];
        int w64 = clip_x * 64 - to64(tok::edge);
        if (f.width64(ms, t.c_str()) <= w64)
            continue;
        size_t k = wrap_at(f, ms, t, w64);
        if (k == 0)
            continue;
        cut[(size_t)i] = k;
        h[(size_t)i] = pitch + f.ascent(ms.px) + f.descent(ms.px);
    }
    int pin_h = 0;
    for (int i = 0; i < pin_ && i < n; i++)
        pin_h += h[(size_t)i];
    max_first_ = 0;
    flow_ = false;
    if (n > 0) {
        auto head = [&] { return form_ == Sheet ? top_px_ + 2 * edge + title_h : px(tok::contentTop); };
        int room_h = bottom_px_ - head();
        bool flow = read_only_;
        if (!read_only_) {
            vis = std::clamp(pin_ + (room_h - pin_h) / pitch, std::min(n, pin_ + 1), n);
            if (capped_) {
                int fit = vis, least = std::min(n, pin_ + 1);
                auto over = [&] { return 2 * edge + title_h + pin_h + (vis - pin_) * pitch > max_panel_; };
                vis = std::clamp(pin_ + (max_panel_ - 2 * edge - title_h - pin_h) / pitch, least, fit);
                if (title_h > 0 && over()) {
                    title_h = 0;
                    vis = std::clamp(pin_ + (max_panel_ - 2 * edge - pin_h) / pitch, least, fit);
                }
                if (pin_ > 0 && over()) {
                    int rows = std::max(1, std::min(n - pin_, fit - pin_));
                    pin_ = 0;
                    pin_h = 0;
                    vis = std::clamp((max_panel_ - 2 * edge) / pitch, 1, rows);
                }
            }
            if (pin_ > 0 && head() + pin_h + (vis - pin_) * pitch > bottom_px_) {
                pin_ = 0;
                pin_h = 0;
                flow = flow_ = true;
            }
        }
        if (flow) {
            int used = 0, last = n;
            while (last > 0 && used + h[(size_t)last - 1] <= room_h)
                used += h[(size_t)--last];
            max_first_ = std::min(last, n - 1);
            if (!read_only_ && !free_) {
                int fr = std::clamp(list_.focus_row(), lead_, n - 1), from = fr + 1;
                used = 0;
                while (from > 0 && used + h[(size_t)from - 1] <= room_h)
                    used += h[(size_t)--from];
                first_ = std::clamp(first_, std::min(from, fr), fr);
            }
            first_ = std::clamp(first_, 0, max_first_);
            used = 0;
            vis = 0;
            while (first_ + vis < n && (vis == 0 || used + h[(size_t)(first_ + vis)] <= room_h))
                used += h[(size_t)(first_ + vis++)];
        } else {
            int room = vis - pin_, fr = std::clamp(list_.focus_row(), pin_, n - 1);
            max_first_ = n - room;
            first_ = free_ ? std::clamp(first_, pin_, std::max(pin_, n - room))
                           : std::clamp(first_, std::max(pin_, fr - room + 1), std::min(fr, n - room));
        }
    } else {
        first_ = pin_;
    }
    shown_ = vis;
    int rows_h = 0;
    for (int row = 0; row < vis; row++)
        rows_h += h[(size_t)(row < pin_ ? row : first_ + row - pin_)];
    if (form_ == Sheet) {
        panel_h_ = edge + title_h + rows_h + edge;
        int y0 = bottom_px_ - panel_h_;
        c.set_clip(keep);
        c.fill({0, y0, kPortraitW, bottom_px_}, tok::color_bgElevated);
        title_base = y0 + edge + f.ascent(ts.px);
        top = y0 + edge + title_h;
        bounds = {0, y0, kPortraitW, bottom_px_};
    } else {
        c.set_clip(keep);
        c.ground(kScreen, tok::color_black);
        title_base = px(tok::pivotBaseline);
        top = px(tok::contentTop);
        bounds = {0, title_base - f.ascent(ts.px), kPortraitW, top + rows_h};
    }
    items_top_ = fx_div(fx_int(top), ppu());
    title_rect_ = {};
    title_shown_ = !title_.empty() && title_h > 0;
    if (title_shown_) {
        if (title_clip_)
            c.set_clip(Rect{keep.x0, keep.y0, kPortraitW - edge, keep.y1}.intersect(keep));
        f.draw(c, ts, title_.c_str(), to64(tok::edge), title_base, kWhite, alpha256(role::dialogTitle.alpha));
        int x0 = px(tok::edge), x1 = x0 + (f.width64(ts, title_.c_str()) >> 6);
        if (title_clip_) {
            c.set_clip(keep);
            x1 = std::min(x1, kPortraitW - edge);
        }
        title_rect_ = {x0, title_base - f.ascent(ts.px), x1, title_base + f.descent(ts.px)};
    }
    int rt = top;
    rows_.clear();
    ends_.clear();
    for (int row = 0; row < vis; row++) {
        int i = row < pin_ ? row : first_ + row - pin_, rh = h[(size_t)i];
        rows_.push_back({i, Rect{0, rt, kPortraitW, rt + rh}});
        ends_.push_back((row + 1) * sz().settingsPitch + fx_div(fx_int(rt + rh - top - (row + 1) * pitch), ppu()));
        bool line = read_only_ || i < lead_, note = value_ && i < lead_;
        bool mixed = i == mixed_row_ || ((size_t)i < mixed_.size() && mixed_[(size_t)i]);
        const TextStyle& s = note ? vs : mixed ? ms : is;
        int base = rt + (pitch - f.ascent(s.px) - f.descent(s.px)) / 2 + f.ascent(s.px);
        fx a = note   ? sz().settingsValue.alpha
               : line ? tok::type_dialogItem_alphaDim
                      : list_.row_alpha(i, now, tok::type_dialogItem_alpha, tok::type_dialogItem_alphaDim);
        int clip_x = kPortraitW - edge;
        if (vx[(size_t)i] != INT_MIN) {
            const std::string& v = values_[(size_t)i];
            int vb = rt + (pitch - f.ascent(vs.px) - f.descent(vs.px)) / 2 + f.ascent(vs.px);
            fx va = i == edit_ ? kOne
                    : line     ? tok::settingsValueDim
                               : list_.row_alpha(i, now, tok::settingsValueFocused, tok::settingsValueDim);
            f.draw(c, value_style(i), v.c_str(), vx[(size_t)i], vb, i == edit_ ? accent(ui_scheme()) : kWhite,
                   alpha256(va));
            clip_x = (vx[(size_t)i] >> 6) - px(tok::gutter);
        }
        if (line || cells_)
            c.set_clip(Rect{0, rt, clip_x, rt + rh}.intersect(keep));
        size_t tail = (size_t)i < tails_.size() ? tails_[(size_t)i] : 0;
        if (tail && !line) {
            const std::string& item = model_.items[(size_t)i];
            int w64 = clip_x * 64 - to64(tok::edge);
            FitKey& k = fit_keys_[(size_t)i];
            if (!k.set || k.tail != tail || k.width64 != w64 || k.px != s.px || k.track64 != s.track64 ||
                k.weight != s.weight || k.tcase != s.tcase || k.item != item) {
                fit_runs_++;
                fit_[(size_t)i] = tail < item.size() && f.width64(s, item.c_str()) > w64 ? fit_tail(f, s, item, tail, w64)
                                                                                         : std::string();
                k = FitKey{item, tail, w64, s.px, s.track64, s.weight, s.tcase, true};
            }
        } else if (!fit_[(size_t)i].empty()) {
            fit_[(size_t)i].clear();
        }
        int si = i - lead_;
        uint32_t ink = i == mark_ ? accent(ui_scheme()) : kWhite;
        if (i == press_)
            a = kOne;
        bool swatch = si >= 0 && (size_t)si < swatches_.size();
        if (i == press_ && !swatch && !unglow_ && (i != mark_ || accent_off())) {
            if (glow_.key() != i)
                glow_.down(i, now);
            std::vector<GlowText> gt;
            const std::string& t = fit_[(size_t)i].empty() ? model_.items[(size_t)i] : fit_[(size_t)i];
            if (cut[(size_t)i]) {
                size_t r = t.find_first_not_of(' ', cut[(size_t)i]);
                gt.push_back({s, t.substr(0, cut[(size_t)i]), to64(tok::edge), base});
                gt.push_back({s, r == std::string::npos ? "" : t.substr(r), to64(tok::edge),
                              base + f.ascent(s.px) + f.descent(s.px)});
            } else {
                gt.push_back({s, t, to64(tok::edge), base});
            }
            glow_.draw(c, f, gt, Rect{0, rt, clip_x, rt + rh}, {}, now);
        }
        if (swatch) {
            int side = s.px, sx = px(tok::edge), sy = rt + (pitch - side) / 2, b = px(tok::focus_border);
            Rect sq{sx, sy, sx + side, sy + side};
            c.set_clip(keep);
            c.fill(sq, swatches_[(size_t)si]);
            if (!read_only_ && i == list_.focus_row())
                border(c, sq.grow(2 * b), b, kWhite, alpha256(tok::alpha_full));
        } else if (cut[(size_t)i]) {
            const std::string& t = model_.items[(size_t)i];
            f.draw(c, s, t.substr(0, cut[(size_t)i]).c_str(), to64(tok::edge), base, ink, alpha256(a));
            size_t r = t.find_first_not_of(' ', cut[(size_t)i]);
            f.draw(c, s, r == std::string::npos ? "" : t.c_str() + r, to64(tok::edge),
                   base + f.ascent(s.px) + f.descent(s.px), ink, alpha256(a));
        } else {
            f.draw(c, s, (fit_[(size_t)i].empty() ? model_.items[(size_t)i] : fit_[(size_t)i]).c_str(), to64(tok::edge), base,
                   ink, alpha256(a));
        }
        if (parts && i < lead_) {
            int next = base;
            if ((size_t)i < wraps_.size() && !wraps_[(size_t)i].empty()) {
                next += f.ascent(s.px) + f.descent(s.px);
                f.draw(c, s, wraps_[(size_t)i].c_str(), to64(tok::edge), next, ink, alpha256(a));
            }
            if ((size_t)i < subs_.size() && !subs_[(size_t)i].empty())
                f.draw(c, cs, subs_[(size_t)i].c_str(), to64(tok::edge), next + f.descent(s.px) + f.ascent(cs.px),
                       kWhite, alpha256(sz().listCount.alpha));
        }
        c.set_clip(keep);
        rt += rh;
    }
    bar_ = {};
    if (form_ == Sheet && max_first_ > pin_) {
        int64_t total = 0, above = 0, most = 0;
        for (int i = pin_; i < n; i++) {
            total += h[(size_t)i];
            above += i < first_ ? h[(size_t)i] : 0;
            most += i < max_first_ ? h[(size_t)i] : 0;
        }
        bar_ = thumb_of(top + pin_h, bottom_px_, total - most, total, above);
    }
    fade_.track(bar_.on(), (drawn_first_ >= 0 && first_ != drawn_first_) || held_, now);
    if (!held_)
        fade_.release(now);
    drawn_first_ = first_;
    thumb_ = bar_.faded(fade_.at(now));
    if (thumb)
        draw_thumb(c, thumb_);
    drawn_at_ = now;
    bounds_ = bounds;
    return bounds;
}

bool Menu::scroll_to(int first, int64_t now)
{
    int n = model_.count();
    if (shown_ >= n)
        return false;
    first = std::clamp(first, pin_, std::max(pin_, max_first_));
    if (first == first_)
        return false;
    first_ = first;
    if (!swatches_.empty() || flow_ || first_ + shown_ - pin_ <= lead_) {
        free_ = true;
        return true;
    }
    int fr = std::clamp(list_.focus_row(), first_, first_ + shown_ - pin_ - 1);
    if (fr != list_.focus_row())
        list_.set_focus(fr, 0, now, false);
    return true;
}

bool Menu::reveal_focus()
{
    if (!free_ || !swatches_.empty() || !row_rect(list_.focus_row()).empty())
        return false;
    free_ = false;
    return true;
}

bool Menu::step(int delta, int64_t now, bool hold)
{
    if (read_only_)
        return scroll_to(first_ + delta, now);
    if (reveal_focus())
        return true;
    int n = model_.count(), to = list_.focus_row() + delta;
    if (to >= lead_ && to < n) {
        bool moved = list_.move(delta, now);
        if (moved)
            free_ = false;
        return moved;
    }
    if (!wrap_ || hold || n - lead_ < 2)
        return false;
    list_.set_focus(delta > 0 ? lead_ : n - 1, 0, now, true);
    free_ = false;
    return true;
}

Thumb Menu::track_thumb(int64_t now)
{
    fade_.track(bar_.on(), held_, now);
    if (!held_)
        fade_.release(now);
    thumb_ = bar_.faded(fade_.at(now));
    return thumb_;
}

bool Menu::title_hit(fx x, fx y) const
{
    int px_x = fx_round(to_px(x)), px_y = fx_round(to_px(y));
    return px_x >= title_rect_.x0 && px_x < title_rect_.x1 && px_y >= title_rect_.y0 && px_y < title_rect_.y1;
}

int Menu::dialog_end(Fonts& f, int rows, const std::vector<std::string>& wraps, const std::vector<std::string>& subs)
{
    int is = sz().dialogItem.style().px, cs = sz().listCount.style().px;
    int end = px(tok::contentTop) + rows * px(sz().settingsPitch);
    for (const std::string& w : wraps)
        end += w.empty() ? 0 : f.ascent(is) + f.descent(is);
    for (const std::string& t : subs)
        end += t.empty() ? 0 : f.ascent(cs) + f.descent(cs);
    return end;
}

fx Menu::row_pitch() const { return kept_ ? kept_u(sz().settingsPitch) : sz().settingsPitch; }

int Menu::row_at(fx y) const
{
    if (kept_)
        y = fx_div(fx_mul(y, ppu()), tok::u);
    if (y < items_top_)
        return -1;
    fx rel = y - items_top_;
    for (size_t k = 0; k < ends_.size(); k++)
        if (rel < ends_[k])
            return rows_[k].first;
    return -1;
}

int Menu::hit(fx y) const
{
    int r = read_only_ ? -1 : row_at(y);
    return r >= lead_ ? r : -1;
}

bool Menu::lead_hit(fx y) const
{
    int r = row_at(y);
    return r >= 0 && r < lead_;
}

void JumpGrid::open(const bool avail[kSectionCount], int section)
{
    Scope scope(Fit::Kept, "jump");
    std::copy(avail, avail + kSectionCount, avail_);
    press_.reset();
    down_ = drag_ = caught_ = lifted_ = false;
    focus_ = has(section) ? section : -1;
    if (focus_ < 0)
        for (int i = 0; i < kSectionCount; i++)
            if (avail_[i]) {
                focus_ = i;
                break;
            }
    scroll_.set_limit(limit_of());
    scroll_.set(offset_for(focus_, 0));
    fade_ = ThumbFade{};
}

pos64 JumpGrid::limit_of() const
{
    return std::max<pos64>(0, (pos64)kJump.top + (pos64)(kRows - 1) * kPitch + kTile + tok::edge - bottom_);
}

void JumpGrid::set_bottom(fx b, fx at)
{
    Scope scope(Fit::Kept, "jump.bottom");
    bottom_ = u_from(b, at);
    scroll_.set_limit(limit_of());
    scroll_.set(offset_for(focus_, scroll_.pos()));
}

bool JumpGrid::step(int delta, int64_t now)
{
    Scope scope(Fit::Kept, "jump");
    bool moved = step_focus(delta, now);
    pos64 off = scroll_.target(), to = offset_for(focus_, off);
    if (drag_ || to == off)
        return moved;
    scroll_.animate(now, to, ms_of(tok::motion_scroll), Curve::EaseIn);
    return true;
}

bool JumpGrid::pad(PadKey k, int64_t now)
{
    int d = k == PadKey::Up ? -kSlots : k == PadKey::Down ? kSlots : k == PadKey::Left ? -1 : k == PadKey::Right ? 1 : 0;
    if (!d)
        return false;
    step(d, now);
    return true;
}

bool JumpGrid::step_focus(int delta, int64_t now)
{
    for (int s = slot_of(focus_) + delta; s >= 0 && s < kSlotCount; s += delta) {
        int i = item_of(s);
        if (i == kExit || i == kSearch || avail_[i]) {
            set_focus(i, now);
            return true;
        }
    }
    return false;
}

void JumpGrid::set_focus(int i, int64_t now)
{
    focus_ = i;
    press_.focus(i, i != kExit, now);
}

pos64 JumpGrid::offset_for(int i, pos64 off) const
{
    pos64 top = row_top(slot_of(i)), bottom = top + kTile;
    if (top - off < tok::edge)
        off = slot_of(i) < kSlots ? 0 : top - tok::edge;
    else if (bottom - off > bottom_ - tok::edge)
        off = bottom - (bottom_ - tok::edge);
    return std::clamp<pos64>(off, 0, limit_of());
}

bool JumpGrid::in_band(int slot, pos64 off) const
{
    pos64 top = row_top(slot) - off;
    return top >= tok::edge && top + kTile <= bottom_ - tok::edge;
}

void JumpGrid::focus_after_scroll(int64_t now)
{
    pos64 off = scroll_.pos();
    int fs = slot_of(focus_);
    if (in_band(fs, off))
        return;
    int d = row_top(fs) - off < tok::edge ? 1 : -1;
    for (int s = d > 0 ? 0 : kSlotCount - 1; s >= 0 && s < kSlotCount; s += d) {
        if (!in_band(s, off))
            continue;
        int i = item_of(s);
        if (i == kExit || i == kSearch || avail_[i]) {
            if (i != focus_)
                set_focus(i, now);
            return;
        }
    }
}

void JumpGrid::cell_center(int i, fx& x, fx& y) const
{
    Scope scope(Fit::Kept, "jump");
    int slot = slot_of(i);
    x = cell_x(slot) + kTile / 2;
    y = cell_y(slot) + kTile / 2;
}

void JumpGrid::press(const Event& in, int64_t now)
{
    Scope scope(Fit::Kept, "jump");
    Event e = scoped(in);
    press(e.x, e.y, now);
}

void JumpGrid::press(fx x, fx y, int64_t now)
{
    Scope scope(Fit::Kept, "jump");
    caught_ = scroll_.moving();
    scroll_.stop();
    down_ = true;
    drag_ = false;
    down_x_ = x;
    down_y_ = y;
    vel_.clear();
    vel_.add(now, y);
    if (caught_)
        return;
    int h = hit(x, y);
    if (h < 0)
        return;
    focus_ = h;
    press_.down(h, now);
}

bool JumpGrid::move_touch(const Event& in, int64_t now)
{
    Scope scope(Fit::Kept, "jump");
    Event e = scoped(in);
    return move_touch(e.x, e.y, now);
}

bool JumpGrid::move_touch(fx x, fx y, int64_t now)
{
    Scope scope(Fit::Kept, "jump");
    if (!down_)
        return false;
    vel_.add(now, y);
    if (drag_) {
        pos64 was = scroll_.pos();
        int f = focus_;
        scroll_.drag(y);
        focus_after_scroll(now);
        return scroll_.pos() != was || focus_ != f;
    }
    int64_t dx = (int64_t)x - down_x_, dy = (int64_t)y - down_y_;
    int64_t slop = std_u(tok::touchSlop);
    if (dx * dx + dy * dy <= slop * slop)
        return false;
    press_.cancel(now);
    if (axis_of(dx, dy) == Axis::Horizontal) {
        down_ = false;
        return false;
    }
    drag_ = true;
    scroll_.begin(y);
    return false;
}

int JumpGrid::release(const Event& in, int64_t now)
{
    Scope scope(Fit::Kept, "jump");
    Event e = scoped(in);
    return release(e.x, e.y, now);
}

int JumpGrid::release(fx x, fx y, int64_t now)
{
    Scope scope(Fit::Kept, "jump");
    if (!down_)
        return -2;
    down_ = false;
    vel_.add(now, y);
    if (drag_) {
        drag_ = false;
        scroll_.release(now, vel_.per_s());
        return -2;
    }
    int64_t dx = (int64_t)x - down_x_, dy = (int64_t)y - down_y_;
    int64_t slop = std_u(tok::touchSlop);
    if (caught_ || dx * dx + dy * dy > slop * slop) {
        press_.cancel(now);
        return -2;
    }
    press_.tap(now);
    return hit(down_x_, down_y_);
}

bool JumpGrid::advance(int64_t now)
{
    Scope scope(Fit::Kept, "jump");
    if (!scroll_.moving())
        return false;
    bool fl = scroll_.flinging();
    pos64 was = scroll_.pos();
    int f = focus_;
    scroll_.step(now);
    if (fl)
        focus_after_scroll(now);
    return scroll_.pos() != was || focus_ != f;
}

void JumpGrid::stop_scroll()
{
    Scope scope(Fit::Kept, "jump");
    scroll_.stop();
    down_ = drag_ = false;
}

void JumpGrid::cancel_touch()
{
    Scope scope(Fit::Kept, "jump");
    stop_scroll();
    caught_ = false;
    press_.drop();
}

fx JumpGrid::cell_x(int slot) const { return kLeft + (slot % kSlots) * kPitch; }

fx JumpGrid::cell_y(int slot) const { return (fx)(row_top(slot) - scroll_.pos()); }

Rect JumpGrid::render(Canvas& c, Fonts& f, int64_t now, bool boxed)
{
    Scope scope(Fit::Kept, "jump");
    boxed_ = boxed;
    c.ground(kScreen, tok::color_bg);
    if (cell_rect(kExit).y1 > 0)
        draw_exit(c, f);
    if (cell_rect(kSearch).y1 > 0)
        draw_search(c, now);
    for (int i = 0; i < kSectionCount; i++) {
        Rect t = cell_rect(i);
        if (t.y1 > 0 && t.y0 < kPortraitH)
            draw_cell(c, f, i, now);
    }
    boxed_ = false;
    track_thumb(now);
    return kScreen;
}

Thumb JumpGrid::track_thumb(int64_t now)
{
    Scope scope(Fit::Kept, "jump");
    pos64 base = scroll_.base();
    bar_ = thumb_of(px(tok::edge), px(bottom_ - tok::edge), bottom_, base + bottom_, std::min(scroll_.pos(), base));
    fade_.track(bar_.on(), scroll_.moving() || drag_, now);
    thumb_ = bar_.faded(fade_.at(now));
    return thumb_;
}

void JumpGrid::draw_exit(Canvas& c, Fonts& f)
{
    Rect e = cell_rect(kExit);
    TextStyle es = role::jumpExit.style();
    int ex64 = to64(tok::jumpExitCx) - f.width64(es, "exit") / 2 - dx_ * 64;
    int ebase = e.y0 - dy_ + px(tok::jumpExitTop - tok::jumpTop) + fx_round(fx_mul(fx_int(es.px), tok::capHeight));
    bool focused = (deco_ || boxed_) && focus_ == kExit && !lifted_;
    f.draw(c, es, "exit", ex64, ebase, kWhite, alpha256(focused ? tok::alpha_full : role::jumpExit.alpha));
}

int JumpGrid::decos(int out[kDecos]) const
{
    int n = 0;
    auto add = [&](int i, bool exit) {
        if (i < (exit ? kExit : 0) || i > kSearch || (i >= 0 && i < kSectionCount && !avail_[i]))
            return;
        for (int k = 0; k < n; k++)
            if (out[k] == i)
                return;
        out[n++] = i;
    };
    if (!lifted_)
        add(focus_, true);
    add(press_.on.item, false);
    add(press_.back.item, false);
    return n;
}

Rect JumpGrid::deco_rect(int i) const
{
    Scope scope(Fit::Kept, "jump");
    Rect r = cell_rect(i);
    return r.grow(1).intersect(Rect{0, 0, kPortraitW, px(bottom_)});
}

void JumpGrid::render_deco(Canvas& c, Fonts& f, int i, int64_t now, int ox, int oy, bool opaque)
{
    Scope scope(Fit::Kept, "jump");
    if (opaque)
        c.fill(c.clip(), tok::color_bg);
    else
        c.ground(c.clip(), tok::color_bg);
    deco_ = true;
    dx_ = ox;
    dy_ = oy;
    if (i == kExit)
        draw_exit(c, f);
    else if (i == kSearch)
        draw_search(c, now);
    else
        draw_cell(c, f, i, now);
    deco_ = false;
    dx_ = dy_ = 0;
}

Rect JumpGrid::cell_rect(int i) const
{
    int slot = slot_of(i);
    int tile = std_px(kTile), x = px(cell_x(slot)), y = px((fx)row_top(slot)) - pos_px();
    return {x, y, x + tile, y + tile};
}

void JumpGrid::draw_search(Canvas& c, int64_t now)
{
    Rect t = cell_rect(kSearch);
    t = {t.x0 - dx_, t.y0 - dy_, t.x1 - dx_, t.y1 - dy_};
    bool focused = (deco_ || boxed_) && focus_ == kSearch && !lifted_;
    int bw = px(focused ? tok::letterTileBorderFocused : tok::letterTileBorder);
    int ba = alpha256(focused ? tok::alpha_full : tok::alpha_low);
    fx lit = deco_ ? press_.look(kSearch, now) : 0;
    border(c, t, bw, kWhite, ba);
    int g = px(tok::jumpSearchGlyph);
    int cx = (t.x0 + t.x1) / 2, cy = (t.y0 + t.y1) / 2;
    int a = alpha256(role::letterGlyph.alpha);
    if (!glyphs_)
        return;
    for (const char* n : {"searchRing", "searchHandle"})
        draw_glyph_press(c, *glyphs_, n, g, cx, cy, lit);
    draw_centered(c, glyphs_->glyph("searchRing", g), cx, cy, kWhite, a);
    draw_centered(c, glyphs_->glyph("searchHandle", g), cx, cy, kWhite, a);
}

void JumpGrid::icons(std::vector<Icon>& out)
{
    Scope scope(Fit::Kept, "jump");
    int g = px(tok::jumpSearchGlyph);
    out.push_back({"searchRing", g});
    out.push_back({"searchHandle", g});
    out.push_back({"searchRing", g, px(tok::pressGlowDilate), kOne, px(tok::pressGlow)});
    out.push_back({"searchHandle", g, px(tok::pressGlowDilate), kOne, px(tok::pressGlow)});
}

void JumpGrid::warm(std::vector<WarmText>& out)
{
    Scope scope(Fit::Kept, "jump");
    for (int i = 0; i < kSectionCount; i++)
        warm_add(out, letter_role().style(), section_letter(i));
}

void JumpGrid::draw_cell(Canvas& c, Fonts& f, int i, int64_t now)
{
    Rect t = cell_rect(i);
    t = {t.x0 - dx_, t.y0 - dy_, t.x1 - dx_, t.y1 - dy_};
    bool focused = (deco_ || boxed_) && focus_ == i && !lifted_;
    int bw = px(focused ? tok::letterTileBorderFocused : tok::letterTileBorder);
    int ba = alpha256(focused ? tok::alpha_full : tok::alpha_low);
    fx lit = deco_ ? press_.look(i, now) : 0;
    if (avail_[i])
        border(c, t, bw, kWhite, ba);
    TextStyle ls = letter_role().style();
    const char* l = section_letter(i);
    int x64 = (t.x1 - px(tok::jumpLetterInsetX)) * 64 - f.width64(ls, l);
    int base = t.y1 - px(tok::jumpLetterInsetBaseline);
    Rect keep = c.clip();
    c.set_clip(t.intersect(keep));
    PressGlow* g = !deco_                  ? nullptr
                   : i == press_.on.item   ? glow_.follow(i, lit, press_.framed(i, now))
                   : i == press_.back.item ? back_glow_.follow(i, lit, press_.framed(i, now))
                                           : nullptr;
    if (g)
        g->draw(c, f, {{ls, l, x64, base}}, t, {}, 0);
    f.draw(c, ls, l, x64, base, kWhite, alpha256(avail_[i] ? letter_role().alpha : tok::jump_emptyAlpha));
    c.set_clip(keep);
}

int JumpGrid::hit(fx x, fx y) const
{
    Scope scope(Fit::Kept, "jump");
    pos64 cx = (pos64)x - (kLeft - kJump.gap / 2);
    pos64 cy = (pos64)y + scroll_.pos() - (kJump.top - kJump.gap / 2);
    if (cx < 0 || cy < 0)
        return -2;
    int col = (int)(cx / kPitch), row = (int)(cy / kPitch), slot = row * kSlots + col;
    if (col >= kSlots || slot >= kSlotCount)
        return -2;
    int i = item_of(slot);
    return i == kExit || i == kSearch || avail_[i] ? i : -2;
}

}
