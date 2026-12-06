#include "overlay.h"

#include <algorithm>
#include <climits>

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
constexpr int kExitCells = kJump.search_cell ? 2 : 1;
constexpr int kSlotCount = kSectionCount + kExitCells;
constexpr int kRows = (kSlotCount + kSlots - 1) / kSlots;
constexpr fx kPitch = kJump.pitch;
constexpr fx kTile = kJump.pitch - kJump.gap;
constexpr fx kLeft = kJump.left;
constexpr fx kRoomRise = fx_int(7);
constexpr int kLatinSections = 27;
constexpr int kSearchSlot = kLatinSections + 1;
constexpr int ms_of(fx t) { return t >> kFxBits; }

int slot_of(int i)
{
    if (i == JumpGrid::kExit)
        return 0;
    if (i == JumpGrid::kSearch)
        return kJump.search_cell ? kSearchSlot : -1;
    return i < kLatinSections ? i + 1 : i + kExitCells;
}

int item_of(int slot)
{
    if (slot == 0)
        return JumpGrid::kExit;
    if (kJump.search_cell && slot == kSearchSlot)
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

size_t wrap_at(Fonts& f, const TextStyle& s, const std::string& t, int width64)
{
    std::vector<std::string> first = wrap_lines(f, s, t, width64, 1);
    size_t k = first.empty() ? 0 : first[0].size();
    if (k > 0 && k < t.size() && t.compare(0, k, first[0]) == 0) {
        size_t r = t.find_first_not_of(' ', k);
#ifdef FD_PATH_WRAP
        if (r != std::string::npos && t[r] == '>') {
            size_t w = t.rfind(' ', t.find_last_not_of(' ', k - 1));
            size_t e = w == std::string::npos ? w : t.find_last_not_of(' ', w);
            if (e != std::string::npos && f.width64(s, t.c_str() + w + 1) <= width64)
                return e + 1;
        }
#endif
        if (r == std::string::npos || f.width64(s, t.c_str() + r) <= width64)
            return k;
    }
    return fit_bytes(f, s, t, width64);
}

size_t wrap_at_slash(Fonts& f, const TextStyle& s, const std::string& t, int width64)
{
    size_t k = 0;
    for (size_t p = t.find('/', 1); p != std::string::npos; p = t.find('/', p + 1)) {
        if (f.width64(s, t.substr(0, p + 1).c_str()) > width64)
            break;
        k = p + 1;
    }
    return k > 0 && f.width64(s, t.c_str() + k) <= width64 ? k : 0;
}

size_t wrap_at_comma(Fonts& f, const TextStyle& s, const std::string& t, int width64)
{
    size_t k = 0;
    for (size_t p = t.find(", "); p != std::string::npos; p = t.find(", ", p + 1)) {
        if (f.width64(s, t.substr(0, p + 1).c_str()) > width64)
            break;
        k = p + 1;
    }
    return k > 0 && f.width64(s, t.c_str() + k + 1) <= width64 ? k : wrap_at(f, s, t, width64);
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
    paths_.clear();
    splits_.clear();
    gaps_.clear();
    note_gaps_.clear();
    note_splits_.clear();
    wraps_.clear();
    subs_.clear();
    mixed_subs_ = false;
    notes_.clear();
    notes_first_ = notes_max_ = notes_h_ = fixed_h_ = 0;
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
    TextStyle ts = role::dialogTitle.std_style(), is = sz().dialogItem.style(), ms = is, vs = sz().settingsValue.style(),
              cs = sz().listCount.style();
    Rect keep = c.clip();
    ms.tcase = Case::Mixed;
    if (mixed_title_)
        ts.tcase = Case::Mixed;
    if (mixed_subs_)
        cs.tcase = Case::Mixed;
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
    std::vector<size_t> cut((size_t)n, 0), vcut((size_t)n, 0), vcut2((size_t)n, 0);
    std::vector<int> h((size_t)n, pitch), vx((size_t)n, INT_MIN);
    for (int i = 0; i < n; i++) {
        bool line = read_only_ || i < lead_, note = value_ && i < lead_;
        bool mixed = i == mixed_row_ || ((size_t)i < mixed_.size() && mixed_[(size_t)i]);
        int clip_x = kPortraitW - edge;
        if ((size_t)i < values_.size() && !values_[(size_t)i].empty()) {
            vx[(size_t)i] = to64(canvas_w() - tok::edge) - f.width64(value_style(i), values_[(size_t)i].c_str());
            clip_x = (vx[(size_t)i] >> 6) - px(tok::gutter);
            int t64 = to64(tok::edge) + f.width64(mixed ? ms : is, model_.items[(size_t)i].c_str());
            if ((size_t)i < splits_.size() && splits_[(size_t)i] && t64 > clip_x * 64) {
                const std::string& v = values_[(size_t)i];
                const TextStyle& s = mixed ? ms : is;
                int end64 = to64(canvas_w() - tok::edge);
                auto split_beside = [&](int w64) {
                    return settings_title_split(f, sz().settingsValue, v,
                                                end64 - (((w64 + 63) >> 6) + px(tok::gutter)) * 64);
                };
                auto x_of = [&](const std::vector<std::string>& two) {
                    return end64 - f.width64(value_style(i), settings_wide_line(f, sz().settingsValue, two).c_str());
                };
                std::vector<std::string> two = split_beside(t64);
                int x64 = x_of(two);
                bool fits = t64 <= ((x64 >> 6) - px(tok::gutter)) * 64;
                std::vector<std::string> tl;
                if (!fits && !line)
                    tl = settings_title_split(f, sz().dialogItem, model_.items[(size_t)i]);
                if (tl.size() > 1) {
                    int w64 = to64(tok::edge) + std::max(f.width64(s, tl[0].c_str()), f.width64(s, tl[1].c_str()));
                    two = split_beside(w64);
                    x64 = x_of(two);
                    cut[(size_t)i] = tl[0].size();
                    h[(size_t)i] = pitch + f.ascent(s.px) + f.descent(s.px);
                    int best = INT_MAX;
                    bool three = (two.size() < 2 || two[0].back() != ',') &&
                                 3 * (f.ascent(vs.px) + f.descent(vs.px)) <= h[(size_t)i];
                    for (size_t a = three ? v.find(", ") : std::string::npos; a != std::string::npos;
                         a = v.find(", ", a + 1))
                        for (size_t b = v.find(", ", a + 2); b != std::string::npos; b = v.find(", ", b + 1)) {
                            int wide = std::max({f.width64(value_style(i), v.substr(0, a + 1).c_str()),
                                                 f.width64(value_style(i), v.substr(a + 2, b - a - 1).c_str()),
                                                 f.width64(value_style(i), v.c_str() + b + 2)});
                            if (wide < best && w64 <= (((end64 - wide) >> 6) - px(tok::gutter)) * 64) {
                                best = wide;
                                vcut[(size_t)i] = a + 1;
                                vcut2[(size_t)i] = b + 1;
                            }
                        }
                    if (vcut2[(size_t)i]) {
                        vx[(size_t)i] = end64 - best;
                        clip_x = (vx[(size_t)i] >> 6) - px(tok::gutter);
                    }
                }
                if (two.size() > 1 && (fits || tl.size() > 1) && !vcut2[(size_t)i]) {
                    vcut[(size_t)i] = two[0].size();
                    vx[(size_t)i] = x64;
                    clip_x = (x64 >> 6) - px(tok::gutter);
                }
            }
        }
        int si = i - lead_;
        if (parts && i < lead_) {
            const TextStyle& s = mixed ? ms : is;
            if ((size_t)i < wraps_.size() && !wraps_[(size_t)i].empty())
                h[(size_t)i] += f.ascent(s.px) + f.descent(s.px);
            if ((size_t)i < subs_.size() && !subs_[(size_t)i].empty())
                h[(size_t)i] += (f.ascent(cs.px) + f.descent(cs.px)) *
                                (1 + (int)std::count(subs_[(size_t)i].begin(), subs_[(size_t)i].end(), '\n'));
            continue;
        }
        bool split = !mixed && (size_t)i < splits_.size() && splits_[(size_t)i];
        if (form_ != Sheet || !line || note || !(mixed || split) || (!read_only_ && i >= pin_) ||
            (si >= 0 && (size_t)si < swatches_.size()))
            continue;
        const std::string& t = model_.items[(size_t)i];
        int w64 = clip_x * 64 - to64(tok::edge);
        if (split) {
            std::vector<std::string> two = settings_title_split(f, sz().dialogItem, t, w64);
            if (f.width64(is, t.c_str()) > w64 && two.size() > 1 &&
                f.width64(is, settings_wide_line(f, sz().dialogItem, two).c_str()) <= w64) {
                cut[(size_t)i] = two[0].size();
                h[(size_t)i] = pitch + f.ascent(is.px) + f.descent(is.px);
            }
            continue;
        }
        if (f.width64(ms, t.c_str()) <= w64)
            continue;
        bool comma = (size_t)i < splits_.size() && splits_[(size_t)i];
        size_t k = (size_t)i < paths_.size() && paths_[(size_t)i] ? wrap_at_slash(f, ms, t, w64) : 0;
        if (k == 0)
            k = comma ? wrap_at_comma(f, ms, t, w64) : wrap_at(f, ms, t, w64);
        if (k == 0)
            continue;
        cut[(size_t)i] = k;
        h[(size_t)i] = pitch + f.ascent(ms.px) + f.descent(ms.px);
    }
    int gap = fx_floor(is.px * tok::settingsSubPad);
    for (int i = 0; i < n; i++)
        if ((size_t)i < gaps_.size() && gaps_[(size_t)i])
            h[(size_t)i] += gap;
    struct NoteRow {
        size_t k;
        bool second;
        int h, g;
    };
    std::vector<NoteRow> nr;
    std::vector<size_t> ncut(notes_.size(), 0);
    int n64 = to64(canvas_w() - tok::edge) - to64(tok::edge), nbox = f.ascent(ms.px) + f.descent(ms.px);
    int npad = (pitch - nbox) / 2;
    for (size_t k = 0; k < notes_.size(); k++) {
        int g = k < note_gaps_.size() && note_gaps_[k] ? gap : 0;
        bool comma = k < note_splits_.size() && note_splits_[k];
        if (f.width64(ms, notes_[k].c_str()) > n64 &&
            (ncut[k] = comma ? wrap_at_comma(f, ms, notes_[k], n64) : wrap_at(f, ms, notes_[k], n64)) > 0) {
            nr.push_back({k, false, npad + nbox, g});
            nr.push_back({k, true, pitch - npad, 0});
        } else {
            nr.push_back({k, false, pitch, g});
        }
    }
    auto nrh = [&](size_t u, bool at_top) { return nr[u].h + (!at_top ? nr[u].g : nr[u].second ? npad : 0); };
    notes_h_ = 0;
    if (form_ == Dialog && !nr.empty()) {
        int room = bottom_px_ - dialog_top(), used = 0, last = (int)nr.size();
        for (int i = 0; i < n; i++)
            room -= h[(size_t)i];
        size_t fit = 0;
        for (; fit < nr.size() && notes_h_ + nrh(fit, fit == 0) <= room; fit++)
            notes_h_ += nrh(fit, fit == 0);
        if (fit > 0 && fit < nr.size() && nr[fit].second)
            notes_h_ += std::min(nr[fit].h - nbox, room - notes_h_);
        while (last > 0 && used + nrh((size_t)last - 1, true) <= notes_h_) {
            last--;
            used += nrh((size_t)last, false);
        }
        notes_max_ = notes_h_ > 0 ? std::min(last, (int)nr.size() - 1) : 0;
        notes_first_ = std::clamp(notes_first_, 0, notes_max_);
    }
    int pin_h = 0;
    for (int i = 0; i < pin_ && i < n; i++)
        pin_h += h[(size_t)i];
    max_first_ = 0;
    flow_ = false;
    bool varied = false;
    for (int i = 0; i < n; i++)
        varied = varied || h[(size_t)i] != pitch;
    auto hh = [&](int i, bool at_top) {
        return h[(size_t)i] - (at_top && (size_t)i < gaps_.size() && gaps_[(size_t)i] ? gap : 0);
    };
    if (n > 0) {
        auto head = [&] { return form_ == Sheet ? top_px_ + 2 * edge + title_h : dialog_top() + notes_h_; };
        int room_h = bottom_px_ - head();
        int lim = form_ == Sheet && varied && fixed_h_ > 0 ? std::min(fixed_h_, room_h) : room_h;
        bool flow = read_only_, tall = false;
        if (!read_only_) {
            vis = std::clamp(pin_ + (room_h - pin_h) / pitch, std::min(n, pin_ + 1), n);
            if (pin_ > 0 && (room_h - pin_h) / pitch < std::min(2, n - pin_)) {
                pin_ = 0;
                pin_h = 0;
                flow = flow_ = true;
            }
            for (int i = pin_; i < n; i++)
                tall = tall || h[(size_t)i] > pitch;
        }
        if (flow) {
            int used = 0, last = n;
            while (last > 0 && used + hh(last - 1, true) <= lim)
                used += h[(size_t)--last];
            max_first_ = std::min(last, n - 1);
            if (!read_only_ && !free_) {
                int fr = std::clamp(list_.focus_row(), lead_, n - 1), from = fr + 1;
                used = 0;
                while (from > 0 && used + hh(from - 1, true) <= lim)
                    used += h[(size_t)--from];
                first_ = std::clamp(first_, std::min(from, fr), fr);
            }
            first_ = std::clamp(first_, 0, max_first_);
            used = 0;
            vis = 0;
            while (first_ + vis < n && (vis == 0 || used + h[(size_t)(first_ + vis)] <= lim)) {
                used += hh(first_ + vis, vis == 0);
                vis++;
            }
        } else if (tall) {
            int room = lim - pin_h, used = 0, last = n, k = 0;
            while (last > pin_ && used + hh(last - 1, pin_ == 0) <= room)
                used += h[(size_t)--last];
            max_first_ = std::min(std::max(last, pin_), n - 1);
            if (!free_) {
                int fr = std::clamp(list_.focus_row(), pin_, n - 1), from = fr + 1;
                used = 0;
                while (from > pin_ && used + hh(from - 1, pin_ == 0) <= room)
                    used += h[(size_t)--from];
                first_ = std::clamp(first_, std::min(from, fr), fr);
            }
            first_ = std::clamp(first_, pin_, max_first_);
            used = 0;
            while (first_ + k < n && (k == 0 || used + h[(size_t)(first_ + k)] <= room)) {
                used += hh(first_ + k, pin_ == 0 && k == 0);
                k++;
            }
            vis = pin_ + k;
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
        rows_h += hh(row < pin_ ? row : first_ + row - pin_, pin_ == 0 && row == 0);
    relayout_ = false;
    if (form_ == Sheet && varied && max_first_ > (flow_ || read_only_ ? 0 : pin_)) {
        relayout_ = fixed_h_ == 0;
        if (relayout_)
            fixed_h_ = rows_h;
        rows_h = std::max(rows_h, fixed_h_);
    }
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
        top = dialog_top() + notes_h_;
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
    if (notes_h_ > 0) {
        int nt = dialog_top(), ny = nt;
        fx na = tok::type_dialogItem_alphaDim;
        uint32_t nink = kWhite;
        c.set_clip(Rect{0, nt, kPortraitW - edge, nt + notes_h_}.intersect(keep));
        for (size_t u = (size_t)notes_first_; u < nr.size(); u++) {
            int uh = nrh(u, u == (size_t)notes_first_);
            if (u != (size_t)notes_first_ && ny + uh > nt + notes_h_)
                break;
            const NoteRow& r = nr[u];
            const std::string& t = notes_[r.k];
            int at = ny + uh - r.h;
            if (r.second) {
                size_t q = t.find_first_not_of(' ', ncut[r.k]);
                f.draw(c, ms, q == std::string::npos ? "" : t.c_str() + q, to64(tok::edge), at + f.ascent(ms.px),
                       nink, alpha256(na));
            } else {
                f.draw(c, ms, (ncut[r.k] ? t.substr(0, ncut[r.k]) : t).c_str(), to64(tok::edge),
                       at + npad + f.ascent(ms.px), nink, alpha256(na));
            }
            ny += uh;
        }
        c.set_clip(keep);
    }
    int rt = top;
    rows_.clear();
    ends_.clear();
    for (int row = 0; row < vis; row++) {
        int i = row < pin_ ? row : first_ + row - pin_, rh = hh(i, pin_ == 0 && row == 0);
        rows_.push_back({i, Rect{0, rt, kPortraitW, rt + rh}});
        ends_.push_back((row + 1) * sz().settingsPitch + fx_div(fx_int(rt + rh - top - (row + 1) * pitch), ppu()));
        bool line = read_only_ || i < lead_, note = value_ && i < lead_;
        bool mixed = i == mixed_row_ || ((size_t)i < mixed_.size() && mixed_[(size_t)i]);
        const TextStyle& s = note ? vs : mixed ? ms : is;
        int g = rh == h[(size_t)i] && (size_t)i < gaps_.size() && gaps_[(size_t)i] ? gap : 0;
        int base = rt + g + (pitch - f.ascent(s.px) - f.descent(s.px)) / 2 + f.ascent(s.px);
        fx a = note   ? sz().settingsValue.alpha
               : line ? tok::type_dialogItem_alphaDim
                      : list_.row_alpha(i, now, tok::type_dialogItem_alpha, tok::type_dialogItem_alphaDim);
        int clip_x = kPortraitW - edge;
        if (vx[(size_t)i] != INT_MIN) {
            const std::string& v = values_[(size_t)i];
            size_t k = vcut[(size_t)i], k2 = vcut2[(size_t)i];
            std::vector<std::string> ls = k2  ? std::vector<std::string>{v.substr(0, k), v.substr(k + 1, k2 - k - 1),
                                                                        v.substr(k2 + 1)}
                                          : k ? std::vector<std::string>{v.substr(0, k), v.substr(k + 1)}
                                              : std::vector<std::string>{v};
            int box = f.ascent(vs.px) + f.descent(vs.px);
            int vb = rt + ((k && cut[(size_t)i] ? rh : pitch) - (int)ls.size() * box) / 2 + f.ascent(vs.px);
            fx va = i == edit_ ? kOne
                    : line     ? tok::settingsValueDim
                               : list_.row_alpha(i, now, tok::settingsValueFocused, tok::settingsValueDim);
            for (size_t l = 0; l < ls.size(); l++)
                f.draw(c, value_style(i), ls[l].c_str(),
                       to64(canvas_w() - tok::edge) - f.width64(value_style(i), ls[l].c_str()), vb + (int)l * box,
                       i == edit_ ? accent(ui_scheme()) : kWhite, alpha256(va));
            clip_x = (vx[(size_t)i] >> 6) - px(tok::gutter);
        }
        if (line || cells_)
            c.set_clip(Rect{0, rt, clip_x, rt + rh}.intersect(keep));
        int si = i - lead_;
        uint32_t ink = i == mark_ ? accent(ui_scheme()) : kWhite;
        if (i == press_)
            a = kOne;
        bool swatch = si >= 0 && (size_t)si < swatches_.size();
        if (i == press_ && !swatch && !unglow_ && (i != mark_ || accent_off())) {
            if (glow_.key() != i)
                glow_.down(i, now);
            std::vector<GlowText> gt;
            const std::string& t = model_.items[(size_t)i];
            if (cut[(size_t)i]) {
                size_t r = t.find_first_not_of(' ', cut[(size_t)i]);
                gt.push_back({s, t.substr(0, cut[(size_t)i]), to64(tok::edge), base});
                gt.push_back({s, r == std::string::npos ? "" : t.substr(r), to64(tok::edge),
                              base + f.ascent(s.px) + f.descent(s.px)});
            } else {
                gt.push_back({s, t, to64(tok::edge), base});
            }
            glow_.draw(c, f, gt, gt.size(), Rect{0, rt, clip_x, rt + rh}, {}, now);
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
            f.draw(c, s, model_.items[i].c_str(), to64(tok::edge), base, ink, alpha256(a));
        }
        if (parts && i < lead_) {
            int next = base;
            if ((size_t)i < wraps_.size() && !wraps_[(size_t)i].empty()) {
                next += f.ascent(s.px) + f.descent(s.px);
                f.draw(c, s, wraps_[(size_t)i].c_str(), to64(tok::edge), next, ink, alpha256(a));
            }
            const std::string& sub = (size_t)i < subs_.size() ? subs_[(size_t)i] : std::string();
            int sb = next + f.descent(s.px) + f.ascent(cs.px);
            for (size_t at = 0; at < sub.size(); sb += f.ascent(cs.px) + f.descent(cs.px)) {
                size_t e = std::min(sub.find('\n', at), sub.size());
                f.draw(c, cs, sub.substr(at, e - at).c_str(), to64(tok::edge), sb,
                       kWhite, alpha256(sz().listCount.alpha));
                at = e + 1;
            }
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
    int n = model_.count(), to = list_.focus_row() + delta;
    bool above = lead_ > 0 && delta < 0 && !hold && to < lead_ && list_.focus_row() >= first_;
    if (above && scroll_to(first_ + delta, now))
        return true;
    if (!above && reveal_focus())
        return true;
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
        end += t.empty() ? 0 : (f.ascent(cs) + f.descent(cs)) * (1 + (int)std::count(t.begin(), t.end(), '\n'));
    return end;
}

fx Menu::row_pitch() const { return sz().settingsPitch; }

bool Menu::notes_to(int first)
{
    first = std::clamp(first, 0, notes_max_);
    if (first == notes_first_)
        return false;
    notes_first_ = first;
    return true;
}

bool Menu::notes_hit(fx y) const
{
    int py = fx_round(to_px(y)), nt = dialog_top();
    return form_ == Dialog && notes_h_ > 0 && py >= nt && py < nt + notes_h_;
}

int Menu::dialog_top() const { return px(tok::contentTop) - (room_ ? px(kRoomRise) : 0); }

int Menu::row_at(fx y) const
{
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

void JumpGrid::open(const bool avail[kSectionCount], int section, bool search)
{
    Scope scope(Fit::Kept, "jump");
    std::copy(avail, avail + kSectionCount, avail_);
    search_ = search;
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
    return std::max<pos64>(0, (pos64)kJump.top + (pos64)(kRows - 1) * kPitch + kTile - band_end());
}

fx JumpGrid::clip() const { return search_row() ? bottom_ - tok::edge - tok::jumpSearchH - kJump.gap : bottom_; }

int JumpGrid::clip_px() const
{
    Scope scope(Fit::Kept, "jump");
    return search_row() ? px(clip()) + 1 : px(bottom_);
}

fx JumpGrid::band_end() const { return search_row() ? clip() : bottom_ - tok::edge; }

bool JumpGrid::search_lit(int64_t now) const
{
    return search_row() && ((focus_ == kSearch && !lifted_) || press_.lit(kSearch, now) > 0 ||
                            press_.framed(kSearch, now) || press_.stale(kSearch, now));
}

Rect JumpGrid::search_rect() const
{
    Scope scope(Fit::Kept, "jump");
    fx y1 = bottom_ - tok::edge;
    return {px(kLeft), px(y1 - tok::jumpSearchH), px(cell_x(kSlots - 1)) + std_px(kTile), px(y1)};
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
    bool row = search_row(), on_row = row && focus_ == kSearch;
    int from = !on_row ? slot_of(focus_) : delta > 0 ? kSearchSlot - delta : kSearchSlot;
    for (int s = from + delta; s >= 0 && s < kSlotCount; s += delta) {
        if (row && !on_row && (s < kSearchSlot) != (s - delta < kSearchSlot)) {
            set_focus(kSearch, now);
            return true;
        }
        int i = item_of(s);
        if (i == kExit || (i == kSearch ? search_ : avail_[i])) {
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
    if (i == kSearch && search_row())
        return off;
    pos64 top = row_top(slot_of(i)), bottom = top + kTile;
    if (top - off < tok::edge)
        off = slot_of(i) < kSlots ? 0 : top - tok::edge;
    else if (bottom - off > band_end())
        off = bottom - band_end();
    return std::clamp<pos64>(off, 0, limit_of());
}

bool JumpGrid::in_band(int slot, pos64 off) const
{
    pos64 top = row_top(slot) - off;
    return top >= tok::edge && top + kTile <= band_end();
}

void JumpGrid::focus_after_scroll(int64_t now)
{
    if (focus_ == kSearch && search_row())
        return;
    pos64 off = scroll_.pos();
    int fs = slot_of(focus_);
    if (in_band(fs, off))
        return;
    int d = row_top(fs) - off < tok::edge ? 1 : -1;
    for (int s = d > 0 ? 0 : kSlotCount - 1; s >= 0 && s < kSlotCount; s += d) {
        if (!in_band(s, off))
            continue;
        int i = item_of(s);
        if (i == kExit || (i == kSearch ? search_ : avail_[i])) {
            if (i != focus_)
                set_focus(i, now);
            return;
        }
    }
}

void JumpGrid::cell_center(int i, fx& x, fx& y) const
{
    Scope scope(Fit::Kept, "jump");
    if (i == kSearch && search_row()) {
        x = kLeft + ((kSlots - 1) * kPitch + kTile) / 2;
        y = bottom_ - tok::edge - tok::jumpSearchH / 2;
        return;
    }
    int slot = slot_of(i);
    x = cell_x(slot) + kTile / 2;
    y = cell_y(slot) + kTile / 2;
}

void JumpGrid::press(const Event& in, int64_t now)
{
    Scope scope(Fit::Kept, "jump");
    Event e = scoped(in);
    press(e.x, e.y, e.ms, now);
}

void JumpGrid::press(fx x, fx y, int64_t at, int64_t now)
{
    Scope scope(Fit::Kept, "jump");
    caught_ = scroll_.moving();
    scroll_.stop();
    down_ = true;
    drag_ = false;
    down_x_ = x;
    down_y_ = y;
    vel_.clear();
    vel_.add(at, y);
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
    return move_touch(e.x, e.y, e.ms, now);
}

bool JumpGrid::move_touch(fx x, fx y, int64_t at, int64_t now)
{
    Scope scope(Fit::Kept, "jump");
    if (!down_)
        return false;
    vel_.add(at, y);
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
    press_.slop_cancel(now, true);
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
    return release(e.x, e.y, e.ms, now);
}

int JumpGrid::release(fx x, fx y, int64_t at, int64_t now)
{
    Scope scope(Fit::Kept, "jump");
    if (!down_)
        return -2;
    down_ = false;
    vel_.add(at, y);
    if (drag_) {
        drag_ = false;
        scroll_.release(now, vel_);
        return -2;
    }
    int64_t dx = (int64_t)x - down_x_, dy = (int64_t)y - down_y_;
    int64_t slop = std_u(tok::touchSlop);
    if (caught_ || dx * dx + dy * dy > slop * slop) {
        press_.slop_cancel(now, true);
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

void JumpGrid::render_content(Canvas& c, Fonts& f, int64_t now, Rect band, int ox, int oy)
{
    Scope scope(Fit::Kept, "jump");
    if (c.mask())
        c.ground(Rect{band.x0 + ox, band.y0 + oy, band.x1 + ox, band.y1 + oy}, tok::key_layer);
    int at = pos_px();
    dx_ = -ox;
    dy_ = -oy - at;
    draw_exit(c, f);
    if (search_ && kJump.search_cell)
        draw_search(c, now);
    for (int i = 0; i < kSectionCount; i++) {
        Rect t = cell_rect(i);
        if (t.y1 + at > band.y0 && t.y0 + at < band.y1)
            draw_cell(c, f, i, now);
    }
    dx_ = dy_ = 0;
}

int JumpGrid::content_px() const
{
    Scope scope(Fit::Kept, "jump");
    return px((fx)limit()) + clip_px();
}

Rect JumpGrid::deco_cell(int i) const
{
    Scope scope(Fit::Kept, "jump");
    return cell_rect(i).grow(1);
}

Thumb JumpGrid::track_thumb(int64_t now, bool held)
{
    Scope scope(Fit::Kept, "jump");
    pos64 base = scroll_.base();
    bar_ = thumb_of(px(tok::edge), px(band_end()), clip(), base + clip(), std::min(scroll_.pos(), base));
    fade_.track(bar_.on(), scroll_.moving() || drag_ || held, now);
    thumb_ = bar_.faded(fade_.at(now));
    return thumb_;
}

void JumpGrid::draw_exit(Canvas& c, Fonts& f)
{
    Rect e = cell_rect(kExit);
    TextStyle es = role::jumpExit.style();
    int ex64 = to64(tok::jumpExitCx) - f.width64(es, "exit") / 2 - dx_ * 64;
    int ebase = e.y0 - dy_ + px(tok::jumpExitTop - tok::jumpTop) + fx_round(fx_mul(fx_int(es.px), tok::capHeight));
    bool focused = deco_ && focus_ == kExit && !lifted_;
    f.draw(c, es, "exit", ex64, ebase, kWhite, alpha256(focused ? tok::alpha_full : role::jumpExit.alpha));
}

int JumpGrid::decos(int out[kDecos]) const
{
    int n = 0;
    auto add = [&](int i, bool exit) {
        if (i < (exit ? kExit : 0) || i > kSearch || (i == kSearch && (!search_ || !kJump.search_cell)) ||
            (i >= 0 && i < kSectionCount && !avail_[i]))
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
    return r.grow(1).intersect(Rect{0, 0, kPortraitW, clip_px()});
}

void JumpGrid::render_deco(Canvas& c, Fonts& f, int i, int64_t now, int ox, int oy, bool opaque)
{
    Scope scope(Fit::Kept, "jump");
    if (opaque)
        c.fill(c.clip(), palette(ui_scheme()).bg);
    else
        c.ground(c.clip(), tok::key_layer);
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

void JumpGrid::render_search(Canvas& c, Fonts& f, int64_t now, int ox, int oy)
{
    Scope scope(Fit::Kept, "jump");
    c.ground(c.clip(), tok::key_layer);
    Rect t = search_rect();
    deco_ = true;
    draw_letter(c, f, {t.x0 - ox, t.y0 - oy, t.x1 - ox, t.y1 - oy}, kSearch, "search",
                focus_ == kSearch && !lifted_ ? tok::alpha_full : role::jumpExit.alpha, press_.look(kSearch, now), now);
    deco_ = false;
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
    bool focused = deco_ && focus_ == kSearch && !lifted_;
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
    if (!kJump.search_cell)
        return;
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
    if (!kJump.search_cell)
        warm_add(out, letter_role().style(), "search");
}

void JumpGrid::draw_cell(Canvas& c, Fonts& f, int i, int64_t now)
{
    Rect t = cell_rect(i);
    t = {t.x0 - dx_, t.y0 - dy_, t.x1 - dx_, t.y1 - dy_};
    bool focused = deco_ && focus_ == i && !lifted_;
    int bw = px(focused ? tok::letterTileBorderFocused : tok::letterTileBorder);
    int ba = alpha256(focused ? tok::alpha_full : tok::alpha_low);
    fx lit = deco_ ? press_.look(i, now) : 0;
    if (avail_[i])
        border(c, t, bw, kWhite, ba);
    draw_letter(c, f, t, i, section_letter(i), avail_[i] ? letter_role().alpha : tok::jump_emptyAlpha, lit, now);
}

void JumpGrid::draw_letter(Canvas& c, Fonts& f, Rect t, int i, const char* l, fx a, fx lit, int64_t now)
{
    TextStyle ls = letter_role().style();
    int x64 = (t.x1 - px(tok::jumpLetterInsetX)) * 64 - f.width64(ls, l);
    int base = t.y1 - px(tok::jumpLetterInsetBaseline);
    Rect keep = c.clip();
    c.set_clip(t.intersect(keep));
    PressGlow* g = !deco_                  ? nullptr
                   : i == press_.on.item   ? glow_.follow(i, lit, press_.framed(i, now))
                   : i == press_.back.item ? back_glow_.follow(i, lit, press_.framed(i, now))
                                           : nullptr;
    if (g)
        g->draw(c, f, {{ls, l, x64, base}}, 1, t, {}, 0);
    f.draw(c, ls, l, x64, base, kWhite, alpha256(a));
    c.set_clip(keep);
}

int JumpGrid::hit(fx x, fx y) const
{
    Scope scope(Fit::Kept, "jump");
    pos64 cx = (pos64)x - (kLeft - kJump.gap / 2);
    if (search_row() && y >= clip())
        return y < bottom_ && cx >= 0 && cx < (pos64)kSlots * kPitch ? kSearch : -2;
    pos64 cy = (pos64)y + scroll_.pos() - (kJump.top - kJump.gap / 2);
    if (cx < 0 || cy < 0)
        return -2;
    int col = (int)(cx / kPitch), row = (int)(cy / kPitch), slot = row * kSlots + col;
    if (col >= kSlots || slot >= kSlotCount)
        return -2;
    int i = item_of(slot);
    return i == kExit || (i == kSearch ? search_ : avail_[i]) ? i : -2;
}

}
