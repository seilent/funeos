#include "overlay.h"

#include <algorithm>
#include <climits>
#include <utility>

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
constexpr int kSlotCount = JumpGrid::kSlotCount;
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

#ifdef FD_PATH_WRAP
constexpr bool kPathGt = true;
#else
constexpr bool kPathGt = false;
#endif

bool draw_line(Canvas& c, Fonts& f, const TextStyle& st, const std::string& s, const TextBlock& b, size_t k, int x64,
               int base, uint32_t rgb, int a256)
{
    if (k >= b.lines.size())
        return true;
    if (k < b.runs.size())
        return f.draw(c, b.runs[k], x64, base, rgb, a256);
    return f.draw(c, st, s.substr(b.lines[k].first, b.lines[k].second - b.lines[k].first).c_str(), x64, base, rgb,
                  a256);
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
    title_clip_ = whole_rows_ = false;
    value_ = wrap_ = cells_ = false;
    mark_ = edit_ = -1;
    values_.clear();
    mixed_.clear();
    edits_.clear();
    offs_.clear();
    own_values_ = false;
    paths_.clear();
    splits_.clear();
    gaps_.clear();
    note_gaps_.clear();
    note_splits_.clear();
    subs_.clear();
    mixed_subs_ = false;
    notes_.clear();
    fixed_h_ = 0;
    swatches_.clear();
    pin_ = max_first_ = 0;
    mixed_title_ = mixed_title;
    mixed_row_ = mixed_row;
    lead_ = read_only ? 0 : std::clamp(lead, 0, std::max(0, (int)items.size() - 1));
    tail_ = INT_MAX;
    title_ = title;
    model_.items = items;
    list_.attach(&model_, sz().settingsPitch, 0, sz().settingsPitch * (int)items.size());
    list_.set_focus(lead_, 0, now, false);
    first_ = 0;
    shown_ = (int)items.size();
    fade_ = ThumbFade{};
    bar_ = thumb_ = Thumb{};
    drawn_first_ = -1;
    free_ = flow_ = false;
    laid_ = false;
    top_open_ = true;
    rp_.s.set(0);
    np_.s.set(0);
    np_.h = notes_gap_ = 0;
    np_.on = live_notes_ = grip_notes_ = false;
    scrolls_ = scrolls_ && f == Sheet;
    want_on_ = false;
    placed_focus_ = -1;
    touch_ = dragging() ? Touch::Off : touch_;
    press_ = -1;
    unglow_ = false;
    glow_.clear();
}

void Menu::value(int focus, int mark, bool wrap, int64_t now)
{
    value_ = true;
    laid_ = false;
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
    laid_ = false;
}

Menu::Styles Menu::styles() const
{
    Styles y{role::dialogTitle.std_style(), sz().dialogItem.style(), sz().dialogItem.style(), sz().settingsValue.style(),
             sz().listCount.style()};
    y.mixed.tcase = Case::Mixed;
    if (mixed_title_)
        y.title.tcase = Case::Mixed;
    if (mixed_subs_)
        y.count.tcase = Case::Mixed;
    if (own_values_)
        y.value.tcase = Case::Mixed;
    return y;
}

void Menu::warm(Fonts& f, std::vector<WarmText>& out)
{
    const Styles y = styles();
    if (lay_owed(f, y.item.px))
        layout(f);
    auto add = [&](const TextStyle& s, const std::string& t, const TextBlock& b) {
        for (const auto& l : b.lines)
            warm_add(out, s, t.substr(l.first, l.second - l.first));
    };
    add(y.title, title_, title_b_);
    for (int i = 0; i < model_.count(); i++)
        add(row_style(y, i), model_.items[(size_t)i], row_b_[(size_t)i]);
}

void Menu::layout(Fonts& f)
{
    const Styles y = styles();
    const TextStyle &ts = y.title, &is = y.item, &ms = y.mixed, &vs = y.value, &cs = y.count;
    laid_ = true;
    lay_px_ = is.px;
    lay_ready_ = f.faces_ready();
    size_t text = (size_t)(tok::textLines >> kFxBits), name = (size_t)(tok::nameLines >> kFxBits);
    int pitch = px(sz().settingsPitch), n = model_.count(), gap = fx_floor(is.px * tok::settingsSubPad);
    int edge64 = to64(tok::edge), end64 = to64(canvas_w() - tok::edge), gut64 = px(tok::gutter) << 6;
    int room64 = end64 - edge64;
    auto box = [&](const TextStyle& s) { return f.ascent(s.px) + f.descent(s.px); };
    auto widest = [](const TextBlock& b) {
        int w = 0;
        for (int v : b.width64)
            w = std::max(w, v);
        return w;
    };
    auto widest_word = [&](const TextStyle& st, const std::string& x) {
        int w = 0;
        for (size_t b = 0; b < x.size();) {
            size_t e = std::min(x.find(' ', b), x.size());
            if (e > b)
                w = std::max(w, f.width64(st, x.substr(b, e - b).c_str()));
            b = e + 1;
        }
        return w;
    };
    wrap_block(f, ts, title_, room64, {1, title_clip_ ? 1 : text}, title_b_, 0);
    title_h_ = (int)title_b_.lines.size() * box(ts);
    pad_ = std::max(0, (pitch - box(is)) / 2);
    row_b_.assign((size_t)n, TextBlock{});
    val_b_.assign((size_t)n, TextBlock{});
    sub_b_.assign((size_t)n, std::vector<SubPart>{});
    h_.assign((size_t)n, pitch);
    vx_.assign((size_t)n, INT_MIN);
    tr_.assign((size_t)n, 0);
    vt_.assign((size_t)n, 0);
    under_.assign((size_t)n, false);
    for (int i = 0; i < n; i++) {
        size_t u = (size_t)i;
        bool line = line_row(i);
        bool split = u < splits_.size() && splits_[u], path = u < paths_.size() && paths_[u];
        int si = i - lead_;
        const TextStyle& s = row_style(y, i);
        const std::string& t = model_.items[u];
        size_t most = line ? text : whole_rows_ ? SIZE_MAX : name;
        int slot64 = end64, vh = 0;
        if (si >= 0 && (size_t)si < swatches_.size()) {
            wrap_block(f, s, t, INT_MAX, {1, 1}, row_b_[u], 0);
        } else if (u < values_.size() && !values_[u].empty()) {
            const std::string& v = values_[u];
            TextStyle es = vs;
            if (edited(i))
                accent_bold(es);
            wrap_block(f, s, t, INT_MAX, {1, 1}, row_b_[u], 0);
            int t64 = edge64 + widest(row_b_[u]), beside = end64 - t64 - gut64, full = room64 - gut64;
            auto even = [&](int w64, size_t most_v, bool whole) {
                if (w64 <= 0)
                    return false;
                wrap_block(f, es, v, w64,
                           {1, most_v, Break::Even, split ? w64 : 0, false, true, whole, false, true, false, line},
                           val_b_[u], 0);
                return widest(val_b_[u]) <= w64;
            };
            wrap_block(f, es, v, INT_MAX, {1, 1}, val_b_[u], 0);
            bool title_split = false, tight = false;
            if (t64 > end64 - widest(val_b_[u]) - gut64 && !even(beside, 2, true)) {
                if (!line) {
                    wrap_block(f, s, t, INT_MAX, {2, 2, Break::Even, 0, false, true}, row_b_[u], 0);
                    int w64 = end64 - edge64 - widest(row_b_[u]) - gut64;
                    title_split = row_b_[u].lines.size() > 1 && even(w64, text, true);
                    if (!title_split && row_b_[u].lines.size() > 1) {
                        wrap_block(f, es, v, INT_MAX, {2, 2, Break::Even, split ? std::max(1, w64) : 0, false, true},
                                   val_b_[u], 0);
                        tight = val_b_[u].lines.size() > 1 && widest(val_b_[u]) > w64;
                        title_split = val_b_[u].lines.size() > 1 && !tight;
                    }
                }
                if (!title_split) {
                    wrap_block(f, es, v, INT_MAX, {1, 1}, val_b_[u], 0);
                    if (widest(val_b_[u]) > full)
                        even(full, text, false);
                }
            }
            vx_[u] = end64 - widest(val_b_[u]);
            slot64 = vx_[u] - gut64;
            int vbox = box(vs);
            bool narrow = slot64 - edge64 < widest_word(s, t);
            if (!narrow && tight) {
                wrap_block(f, s, t, slot64 - edge64, {1, SIZE_MAX, Break::Greedy, 0, path, kPathGt}, row_b_[u], 0);
                narrow = row_b_[u].lines.size() > most;
            }
            if (narrow) {
                under_[u] = true;
                wrap_block(f, s, t, room64, {1, text, Break::Greedy, 0, path, kPathGt}, row_b_[u], 0);
                wrap_block(f, es, v, INT_MAX, {1, 1}, val_b_[u], 0);
                if (widest(val_b_[u]) > room64)
                    even(room64, text, false);
                vx_[u] = end64 - widest(val_b_[u]);
                slot64 = end64;
                vh = pitch + (std::max(1, (int)row_b_[u].lines.size()) - 1) * box(s) +
                     (int)val_b_[u].lines.size() * vbox;
            } else {
                if (!title_split && (row_b_[u].lines.size() > 1 || edge64 + widest(row_b_[u]) > slot64))
                    wrap_block(f, s, t, slot64 - edge64, {1, most, Break::Greedy, 0, path, kPathGt}, row_b_[u], 0);
                int vl = (int)val_b_[u].lines.size();
                vh = std::max(pitch, vl * vbox + std::max(0, pitch - 2 * vbox));
            }
        } else if (form_ == Dialog ? i < lead_ : i == mixed_row_ && i >= lead_) {
            wrap_block(f, s, t, room64, {1, SIZE_MAX, Break::Greedy, 0, path, kPathGt}, row_b_[u], 0);
        } else if (line && split) {
            wrap_block(f, s, t, room64, {1, text, Break::Even, room64, false, true}, row_b_[u], 0);
        } else {
            wrap_block(f, s, t, room64, {1, most, Break::Greedy, 0, path, kPathGt}, row_b_[u], 0);
        }
        int tl = std::max(1, (int)row_b_[u].lines.size());
        h_[u] = std::max(pitch + (tl - 1) * box(s), vh);
        tr_[u] = px(tok::edge) + (widest(row_b_[u]) >> 6) + 1;
        vt_[u] = (pitch - box(s)) / 2 + tl * box(s) + (u < gaps_.size() && gaps_[u] ? gap : 0);
        if (u < subs_.size() && !subs_[u].empty() && (i < lead_ || form_ == Sheet)) {
            const std::string& sub = subs_[u];
            int sub64 = i < lead_ ? room64 : slot64 - edge64;
            for (size_t at = 0; at <= sub.size();) {
                size_t e = std::min(sub.find('\n', at), sub.size());
                sub_b_[u].push_back({sub.substr(at, e - at), {}});
                SubPart& p = sub_b_[u].back();
                wrap_block(f, cs, p.text, sub64, {1, text, Break::Even, sub64, false, true}, p.b, 0);
                h_[u] += (int)p.b.lines.size() * box(cs);
                if (i >= lead_)
                    tr_[u] = std::max(tr_[u], px(tok::edge) + (widest(p.b) >> 6) + 1);
                at = e + 1;
            }
        }
        if (u < gaps_.size() && gaps_[u])
            h_[u] += gap;
    }
    note_b_.assign(notes_.size(), TextBlock{});
    nr_.clear();
    int nbox = box(ms), npad = (pitch - nbox) / 2;
    np_.y.assign(1, 0);
    np_.lines.clear();
    for (size_t k = 0; k < notes_.size(); k++) {
        int g = k < note_gaps_.size() && note_gaps_[k] ? gap : 0;
        bool comma = k < note_splits_.size() && note_splits_[k];
        wrap_block(f, ms, notes_[k], room64,
                   {1, text, comma ? Break::Even : Break::Greedy, comma ? room64 : 0, false, comma || kPathGt},
                   note_b_[k], 0);
        int nl = std::max(1, (int)note_b_[k].lines.size());
        for (int l = 0; l < nl; l++) {
            nr_.push_back({k, l, nl == 1 ? pitch : l == 0 ? npad + nbox : l + 1 == nl ? pitch - npad : nbox});
            int top = np_.total(), lead = top > 0 && l == 0 ? g : 0;
            np_.lines.push_back(top > 0 && l == 0 ? top + lead + npad : top);
            np_.y.push_back(top + lead + nr_.back().h);
        }
    }
    np_.lines.push_back(np_.total());
}

TextStyle Menu::value_style(const Styles& y, int i) const
{
    TextStyle s = y.value;
    if (edited(i))
        accent_bold(s);
    return s;
}

fx Menu::line_alpha(int i) const
{
    return value_ && i < lead_ ? sz().settingsValue.alpha : tok::type_dialogItem_alphaDim;
}

void Menu::place(Fonts& f, int64_t now)
{
    const Styles sty = styles();
    const TextStyle &ts = sty.title, &is = sty.item, &ms = sty.mixed;
    bool relaid = lay_owed(f, is.px), opened = std::exchange(top_open_, false);
    if (relaid)
        layout(f);
    int pitch = px(sz().settingsPitch), edge = px(tok::edge);
    int n = model_.count();
    int tbox = f.ascent(ts.px) + f.descent(ts.px), title_h = title_h_;
    int drop = form_ == Dialog && title_h > 0 ? title_h - tbox : 0;
    int top;
    int vis = n;
    pin_ = (form_ == Sheet && (value_ || cells_)) || sub_rows() ? lead_ : 0;
    const std::vector<int>& h = h_;
    int gap = fx_floor(is.px * tok::settingsSubPad);
    int nbox = f.ascent(ms.px) + f.descent(ms.px), npad = (pitch - nbox) / 2;
    int pin_h = 0;
    for (int i = 0; i < pin_ && i < n; i++)
        pin_h += h[(size_t)i];
    auto unpin = [&](int rh) { return pin_ > 0 && (rh - pin_h) / pitch < std::min(2, n - pin_); };
    int foot = pitch - npad - nbox, lines_h = 0;
    bool split = false;
    np_.h = 0;
    np_.top = dialog_top() + drop;
    if (form_ == Dialog && !nr_.empty()) {
        int room = bottom_px_ - np_.top;
        for (int i = 0; i < n; i++)
            room -= h[(size_t)i];
        size_t fit = 0;
        while (fit < nr_.size() && np_.y[fit + 1] <= room)
            fit++;
        bool least = fit == 0;
        fit += least;
        np_.h = np_.y[fit];
        lines_h = np_.h - (fit == nr_.size() || nr_[fit].line == 0 ? foot : 0);
        split = fit < nr_.size() && nr_[fit].line > 0;
        if (split) {
            if (least && (read_only_ || unpin(bottom_px_ - np_.top - np_.h)))
                np_.h += foot;
            else if (room > np_.h)
                np_.h += std::min(foot, room - np_.h);
        }
    }
    np_.on = np_.h > 0 && np_.total() > np_.h;
    max_first_ = 0;
    int skip_px = 0, view_h = 0;
    flow_ = false;
    bool varied = false;
    for (int i = 0; i < n; i++)
        varied = varied || h[(size_t)i] != pitch;
    auto hh = [&](int i, bool at_top) {
        return h[(size_t)i] - (at_top && (size_t)i < gaps_.size() && gaps_[(size_t)i] ? gap : 0);
    };
    auto line_box = [&](int i) {
        size_t q = (size_t)i;
        const TextStyle& s = i == mixed_row_ || (q < mixed_.size() && mixed_[q]) ? ms : is;
        return f.ascent(s.px) + f.descent(s.px);
    };
    if (n > 0) {
        auto head = [&] { return form_ == Sheet ? top_px_ + 2 * edge + title_h : np_.top + np_.h; };
        int room_h = bottom_px_ - head();
        int lim = form_ == Sheet && varied && fixed_h_ > 0 ? std::min(fixed_h_, room_h) : room_h;
        bool tall = false;
        view_h = lim;
        if (!read_only_) {
            vis = std::clamp(pin_ + (room_h - pin_h) / pitch, std::min(n, pin_ + 1), n);
            if (unpin(room_h)) {
                pin_ = 0;
                pin_h = 0;
                flow_ = true;
            }
            for (int i = pin_; i < n; i++)
                tall = tall || h[(size_t)i] > pitch;
        }
        if (opened && form_ == Dialog && flow_) {
            free_ = true;
            first_ = 0;
        }
        if (read_only_ || flow_) {
            int used = 0, last = n;
            while (last > 0 && used + hh(last - 1, true) <= lim)
                used += h[(size_t)--last];
            max_first_ = std::min(last, n - 1);
            if (!read_only_ && !free_) {
                int fr = std::clamp(list_.focus_row(), lead_, n - 1), from = fr + 1;
                used = 0;
                while (from > 0 && used + hh(from - 1, true) <= lim)
                    used += h[(size_t)--from];
                int q = from - 1, qbox = q >= 0 ? std::max(1, line_box(q)) : 1;
                int qmax = q >= 0 && q < lead_ ? std::max(0, (h[(size_t)q] - pitch) / qbox) : -1;
                int need = qmax >= 0 ? (hh(q, true) + used - lim + qbox - 1) / qbox : -1;
                if (first_ <= q && need >= 0 && need <= qmax) {
                    skip_px = need * qbox;
                    first_ = q;
                } else {
                    first_ = std::clamp(first_, std::min(from, fr), fr);
                }
            }
            first_ = std::clamp(first_, 0, max_first_);
            used = 0;
            vis = 0;
            while (first_ + vis < n && (vis == 0 || used + h[(size_t)(first_ + vis)] <= lim)) {
                used += hh(first_ + vis, vis == 0) - (vis == 0 ? skip_px : 0);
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
        rows_h += hh(row < pin_ ? row : first_ + row - pin_, pin_ == 0 && row == 0) - (row == 0 ? skip_px : 0);
    relayout_ = false;
    bool more = (form_ == Sheet || !read_only_) && max_first_ > pin_;
    if (more && form_ == Dialog) {
        rows_h = view_h;
    } else if (more && varied) {
        relayout_ = fixed_h_ == 0;
        if (relayout_) {
            fixed_h_ = rows_h;
            int next = first_ + vis - pin_;
            if (next == mixed_row_ && next >= lead_) {
                int box = line_box(next), pad = (pitch - box) / 2;
                int lines = (bottom_px_ - top_px_ - 2 * edge - title_h - rows_h - pad) / box;
                fixed_h_ += lines > 0 ? pad + lines * box : 0;
            }
        }
        rows_h = fixed_h_;
    }
    if (form_ == Sheet) {
        panel_h_ = edge + title_h + rows_h + edge;
        int y0 = bottom_px_ - panel_h_, clear = letters_.y0 - px(fx_int(1));
        title_base_ = y0 + edge + f.ascent(ts.px);
        top = y0 + edge + title_h;
        if (y0 > clear && y0 < letters_.y1 && clear >= top_px_) {
            y0 = clear;
            panel_h_ = bottom_px_ - y0;
        }
        bounds_ = {0, y0, kPortraitW, bottom_px_};
    } else {
        title_base_ = px(tok::pivotBaseline);
        top = np_.top + np_.h;
        bounds_ = {0, title_base_ - f.ascent(ts.px), kPortraitW, top + rows_h};
    }
    items_top_ = fx_div(fx_int(top), ppu());
    title_rect_ = {};
    title_shown_ = !title_b_.lines.empty();
    if (title_shown_) {
        int wide = 0;
        for (int w : title_b_.width64)
            wide = std::max(wide, w);
        title_rect_ = {edge, title_base_ - f.ascent(ts.px), std::min(edge + (wide >> 6), kPortraitW - edge),
                       title_base_ + title_h - tbox + f.descent(ts.px)};
    }
    bool ran = rp_.on;
    rp_.top = top + pin_h;
    rp_.h = rows_h - pin_h;
    rp_.y.clear();
    if (more) {
        rp_.y.push_back(0);
        for (int i = pin_; i < n; i++)
            rp_.y.push_back(rp_.total() + hh(i, i == 0));
    }
    lay_stops(f, sty);
    rp_.on = more && rp_.total() > rp_.h;
    scrolls_ = rp_.on || np_.on;
    notes_gap_ = both() || (np_.on && split) ? np_.h - lines_h : 0;
    np_.h -= notes_gap_;
    if (opened || !live().on)
        live_notes_ = np_.on;
    if (opened || !grip().on)
        grip_notes_ = live_notes_;
    int off_was = drawn_first_;
    bar_ = {};
    rows_.clear();
    ends_.clear();
    if (pos64 lim = np_.on ? px_pos(np_.total() - np_.h) : 0; np_.s.limit() != lim)
        np_.s.set_limit(lim);
    if (rp_.on) {
        relayout_ = false;
        place_view(relaid || !ran);
        lay_rows();
    } else {
        rp_.s.set_limit(0);
        rp_.s.set(0);
        for (int row = 0, rt = top; row < vis; row++) {
            int i = row < pin_ ? row : first_ + row - pin_;
            int rh = hh(i, pin_ == 0 && row == 0);
            rows_.push_back({i, Rect{0, rt, kPortraitW, rt + rh}});
            ends_.push_back((row + 1) * sz().settingsPitch +
                            fx_div(fx_int(rt + rh - top - (row + 1) * pitch), ppu()));
            rt += rh;
        }
        if (max_first_ > pin_) {
            int64_t total = 0, above = 0;
            for (int i = pin_; i < n; i++) {
                total += h[(size_t)i];
                above += i < first_ ? h[(size_t)i] : 0;
            }
            bar_ = thumb_of(top + pin_h, bottom_px_, view_h, total, above);
        }
    }
    bool notes_bar = np_.on && !rp_.on;
    if (notes_bar)
        lay_notes_bar();
    want_on_ = false;
    int at_now = rp_.on ? std::max(rp_.view(), 0) : notes_bar ? std::max(np_.view(), 0) : first_;
    fade_.track(bar_, (off_was >= 0 && ran == rp_.on && at_now != off_was) || held(), now);
    if (!held())
        fade_.release(now);
    drawn_first_ = at_now;
    thumb_ = bar_.faded(fade_.at(now));
    drawn_at_ = now;
}

void Menu::lay_stops(Fonts& f, const Styles& y)
{
    rp_.lines.clear();
    if (form_ != Dialog || rp_.y.empty())
        return;
    int pitch = px(sz().settingsPitch), gap = fx_floor(y.item.px * tok::settingsSubPad);
    for (int i = pin_; i < model_.count(); i++) {
        size_t u = (size_t)i;
        const TextStyle& s = row_style(y, i);
        int at = rp_.y[(size_t)(i - pin_)], sbox = f.ascent(s.px) + f.descent(s.px),
            cbox = f.ascent(y.count.px) + f.descent(y.count.px);
        rp_.lines.push_back(at);
        if (i >= lead_)
            continue;
        at += (i > 0 && u < gaps_.size() && gaps_[u] ? gap : 0) + (pitch - sbox) / 2;
        for (size_t k = 1; k < row_b_[u].lines.size(); k++)
            rp_.lines.push_back(at += sbox);
        at += sbox;
        for (const SubPart& p : sub_b_[u])
            for (size_t k = 0; k < p.b.lines.size(); k++, at += cbox)
                rp_.lines.push_back(at);
    }
    rp_.lines.push_back(rp_.total());
}

int Menu::shows_at(int i, int off) const
{
    const std::vector<int>& at = rp_.stops();
    int y0 = rp_.y[(size_t)(i - pin_)], y1 = rp_.y[(size_t)(i - pin_) + 1];
    if (y0 < off)
        return y0;
    if (y1 <= off + rp_.h)
        return off;
    return std::min(*std::lower_bound(at.begin(), at.end(), y1 - rp_.h), y0);
}

void Menu::place_view(bool fresh)
{
    pos64 lim = px_pos(rp_.total() - rp_.h);
    if (rp_.s.limit() != lim)
        rp_.s.set_limit(lim);
    int rows = (int)rp_.y.size() - 1, fr = std::clamp(list_.focus_row(), pin_, pin_ + rows - 1);
    if (want_on_)
        rp_.s.set(px_pos(rp_.y[(size_t)std::clamp(want_.first - pin_, 0, rows - 1)] + want_.sub));
    if (!free_ && !read_only_ && !busy(false) && (fresh || want_on_ || list_.focus_row() != placed_focus_)) {
        int off = px64(rp_.s.pos_in()), to = shows_at(fr, off);
        if (to != off)
            rp_.s.set(px_pos(to));
    }
    placed_focus_ = list_.focus_row();
}

void Menu::lay_rows()
{
    int n = model_.count(), top = rp_.top;
    for (int i = 0; i < pin_; i++)
        top -= h_[(size_t)i];
    int rt = top;
    Rect win = rp_.window();
    rows_.clear();
    ends_.clear();
    auto put = [&](int i, Rect r) {
        rows_.push_back({i, r});
        ends_.push_back(fx_div(fx_int(r.y1 - top), ppu()));
    };
    for (int i = 0; i < pin_; i++) {
        put(i, Rect{0, rt, kPortraitW, rt + h_[(size_t)i]});
        rt += h_[(size_t)i];
    }
    first_ = -1;
    for (int i = pin_; i < n; i++) {
        int y = row_top(i);
        Rect r = Rect{0, y, kPortraitW, y + row_h(i)}.intersect(win);
        if (r.empty())
            continue;
        first_ = first_ < 0 ? i : first_;
        put(i, r);
    }
    first_ = std::max(first_, pin_);
    shown_ = (int)rows_.size();
    bar_ = thumb_held(thumb_of(rp_.top, bottom_px_, rp_.h, rp_.total(), rp_.view()), rp_.s);
}

void Menu::lay_notes_bar()
{
    if (np_.on && !rp_.on)
        bar_ = thumb_held(thumb_of(np_.top, np_.top + np_.h, np_.h, np_.total(), np_.view()), np_.s);
}

void Menu::lay_grip()
{
    if (grip_notes_)
        lay_notes_bar();
    else
        lay_rows();
}

void Menu::draw_row(Canvas& c, Fonts& f, const Styles& y, int i, int rt, int rh, const RowInk& ink, int64_t now)
{
    const TextStyle &vs = y.value, &cs = y.count, &s = row_style(y, i);
    Rect keep = c.clip();
    int pitch = px(sz().settingsPitch), edge = px(tok::edge), edge64 = to64(tok::edge);
    size_t u = (size_t)i;
    int gap = fx_floor(y.item.px * tok::settingsSubPad), sbox = f.ascent(s.px) + f.descent(s.px);
    int g = rh == h_[u] && u < gaps_.size() && gaps_[u] ? gap : 0;
    int base = rt + g + (pitch - sbox) / 2 + f.ascent(s.px);
    int clip_x = kPortraitW - edge;
    if (vx_[u] != INT_MIN) {
        const TextBlock& vb = val_b_[u];
        int box = f.ascent(vs.px) + f.descent(vs.px);
        int vy = vb.lines.size() == 1 && (row_b_[u].lines.size() > 1 || !sub_b_[u].empty())
                     ? base
                     : rt + ((h_[u] > pitch ? rh : pitch) - (int)vb.lines.size() * box) / 2 + f.ascent(vs.px);
        if (under_[u])
            vy = base + (std::max(1, (int)row_b_[u].lines.size()) - 1) * sbox + f.descent(s.px) + f.ascent(vs.px);
        draw_block(c, f, value_style(y, i), values_[u], vb, to64(canvas_w() - tok::edge), vy, box,
                   Rect{edge, rt, kPortraitW, rt + rh}.intersect(keep), true,
                   edited(i) ? accent(ui_scheme()) : kWhite, ink.value);
        if (!under_[u])
            clip_x = (vx_[u] >> 6) - px(tok::gutter);
    }
    Rect clip = Rect{0, rt, clip_x, rt + rh}.intersect(keep);
    bool swatch = swatch_row(i);
    const TextBlock& tb = row_b_[u];
    const std::string& t = model_.items[u];
    if (ink.glow && !swatch && !unglow_ && (i != mark_ || accent_off())) {
        if (glow_.key() != i)
            glow_.down(i, now);
        std::vector<GlowText> gt;
        for (size_t k = 0; k < tb.lines.size(); k++) {
            gt.push_back({s, {}, edge64, base + (int)k * sbox});
            glow_line(gt.back(), t, tb.lines[k].first, tb.lines[k].second);
        }
        glow_.draw(c, f, gt, gt.size(), Rect{0, rt, clip_x, rt + rh}, {}, now);
    }
    if (swatch) {
        int side = s.px, sx = edge, sy = rt + (pitch - side) / 2, b = px(tok::focus_border);
        Rect sq{sx, sy, sx + side, sy + side};
        c.fill(sq, swatches_[(size_t)(i - lead_)]);
        if (ink.ring)
            border(c, sq.grow(2 * b), b, kWhite, alpha256(tok::alpha_full));
        else if (i == mark_)
            border(c, sq.grow(2 * b), b, kWhite, alpha256(tok::alpha_low));
    } else {
        draw_block(c, f, s, t, tb, edge64, base, sbox, clip, false, i == mark_ ? accent(ui_scheme()) : kWhite,
                   ink.text);
    }
    if (!sub_b_[u].empty()) {
        int sb = base + (std::max(1, (int)tb.lines.size()) - 1) * sbox + f.descent(s.px) + f.ascent(cs.px);
        if (under_[u])
            sb += (int)val_b_[u].lines.size() * (f.ascent(vs.px) + f.descent(vs.px));
        int cbox = f.ascent(cs.px) + f.descent(cs.px);
        int a = alpha256(sz().listCount.alpha) * (i < lead_ ? 256 : ink.text) >> 8;
        for (const SubPart& p : sub_b_[u]) {
            draw_block(c, f, cs, p.text, p.b, edge64, sb, cbox, clip, false, kWhite, a);
            sb += (int)p.b.lines.size() * cbox;
        }
    }
    c.set_clip(keep);
}

void Menu::draw_notes(Canvas& c, Fonts& f, const TextStyle& s, int top, int a)
{
    int nbox = f.ascent(s.px) + f.descent(s.px), npad = (px(sz().settingsPitch) - nbox) / 2;
    Rect keep = c.clip(), in = Rect{0, top, kPortraitW - px(tok::edge), top + np_.total()}.intersect(keep);
    c.set_clip(in);
    for (size_t u = 0; u < nr_.size(); u++) {
        if (top + np_.y[u + 1] + nbox <= in.y0 || top + np_.y[u] - nbox >= in.y1)
            continue;
        const NoteRow& r = nr_[u];
        draw_line(c, f, s, notes_[r.k], note_b_[r.k], (size_t)r.line, to64(tok::edge),
                  top + np_.y[u + 1] - r.h + (r.line > 0 ? 0 : npad) + f.ascent(s.px), kWhite, a);
    }
    c.set_clip(keep);
}

Rect Menu::render(Canvas& c, Fonts& f, int64_t now, bool thumb)
{
    place(f, now);
    return render_placed(c, f, now, thumb);
}

Rect Menu::render_placed(Canvas& c, Fonts& f, int64_t now, bool thumb)
{
    const Styles sty = styles();
    const TextStyle &ts = sty.title, &ms = sty.mixed;
    Rect keep = c.clip();
    int edge = px(tok::edge), edge64 = to64(tok::edge);
    if (form_ == Sheet)
        c.fill(bounds_, tok::color_bgElevated);
    else
        c.ground(kScreen, tok::color_black);
    if (title_shown_) {
        Rect clip = Rect{keep.x0, keep.y0, kPortraitW - edge, keep.y1}.intersect(keep);
        draw_block(c, f, ts, title_, title_b_, edge64, title_base_, f.ascent(ts.px) + f.descent(ts.px), clip, false,
                   kWhite, alpha256(role::dialogTitle.alpha));
    }
    if (np_.h > 0) {
        c.set_clip(np_.window().intersect(keep));
        draw_notes(c, f, ms, np_.top - np_.view(), alpha256(tok::type_dialogItem_alphaDim));
        c.set_clip(keep);
    }
    for (size_t k = 0; k < rows_.size(); k++) {
        int i = rows_[k].first;
        Rect r = rows_[k].second;
        bool line = line_row(i), part = rp_.on && i >= pin_;
        if (r.intersect(keep).empty())
            continue;
        RowInk ink;
        ink.glow = i == press_baked();
        ink.text = ink.glow ? 256
                            : alpha256(line     ? line_alpha(i)
                                       : off(i) ? tok::alpha_low
                                            : list_.row_alpha(i, now, tok::type_dialogItem_alpha,
                                                              tok::type_dialogItem_alphaDim));
        ink.value = alpha256(edited(i) ? kOne
                             : line     ? tok::settingsValueDim
                                        : list_.row_alpha(i, now, tok::settingsValueFocused, tok::settingsValueDim));
        ink.ring = !read_only_ && i == list_.focus_row();
        if (part)
            c.set_clip(rp_.window().intersect(keep));
        draw_row(c, f, sty, i, part ? row_top(i) : r.y0, part ? row_h(i) : r.y1 - r.y0, ink, now);
        c.set_clip(keep);
    }
    if (thumb)
        draw_thumb(c, thumb_);
    return bounds_;
}

Menu::RowInk Menu::list_ink(int i, int a) const
{
    bool line = line_row(i);
    RowInk k;
    k.text = (line ? alpha256(line_alpha(i)) : off(i) ? alpha256(tok::alpha_low) : 256) * a >> 8;
    k.value = (line && !edited(i) ? alpha256(tok::settingsValueDim) : 256) * a >> 8;
    return k;
}

void Menu::render_list(Canvas& c, Fonts& f, int a)
{
    const Styles sty = styles();
    Rect keep = c.clip();
    if (live_notes_) {
        draw_notes(c, f, sty.mixed, 0, alpha256(tok::type_dialogItem_alphaDim) * a >> 8);
        return;
    }
    for (int i = pin_; rp_.on && i < model_.count(); i++) {
        int y = rp_.y[(size_t)(i - pin_)];
        Rect r = Rect{0, y, kPortraitW, y + row_h(i)}.intersect(keep);
        if (r.empty())
            continue;
        c.set_clip(r);
        draw_row(c, f, sty, i, y, row_h(i), list_ink(i, a), 0);
        c.set_clip(keep);
    }
}

Rect Menu::press_rect() const
{
    int i = press_;
    if (!rp_.on || live_notes_ || i < pin_ || i >= model_.count() || swatch_row(i))
        return {};
    size_t u = (size_t)i;
    int reach = glow_.reach(), x1 = std::min(tr_[u] + reach, kPortraitW - px(tok::edge));
    if (vx_[u] != INT_MIN && !under_[u])
        x1 = std::min(x1, (vx_[u] >> 6) - px(tok::gutter));
    int y = row_top(i), h = under_[u] ? value_top(i) : row_h(i);
    return Rect{std::max(0, px(tok::edge) - reach), y, x1, y + h}.intersect(rp_.window());
}

void Menu::render_press(Canvas& c, Fonts& f, int64_t now)
{
    if (press_rect().empty())
        return;
    RowInk ink;
    ink.glow = true;
    if (form_ == Sheet)
        c.fill(c.clip(), tok::color_bgElevated);
    else
        c.ground(c.clip(), tok::color_black);
    draw_row(c, f, styles(), press_, row_top(press_), row_h(press_), ink, now);
}

uint64_t Menu::head_key() const
{
    uint64_t h = hash64(title_);
    for (size_t i = 0; i < (size_t)pin_; i++)
        h = hash64(i < values_.size() ? values_[i] : "", hash64(model_.items[i], h));
    auto mix = [&h](int v) { h = (h ^ (uint64_t)v) * 1099511628211ull; };
    for (int v : {pin_, rp_.top, rp_.h, bottom_px_, panel_h()})
        mix(v);
    if (form_ == Sheet)
        return h;
    const Pane& still = live_notes_ ? rp_ : np_;
    for (const std::string& t : live_notes_ ? model_.items : notes_)
        h = hash64(t, h);
    for (int v : {(int)live_notes_, np_.top, np_.h, still.total(), still.view()})
        mix(v);
    return h;
}

void Menu::row_stamps(std::vector<RowStamp>& out) const
{
    const Styles sty = styles();
    out.clear();
    auto mix = [](uint64_t h, uint64_t v) { return (h ^ v) * 1099511628211ull; };
    auto block = [&](uint64_t h, const TextBlock& b) {
        for (const auto& l : b.lines)
            h = mix(mix(h, l.first), l.second);
        return h;
    };
    auto style = [&](uint64_t h, const TextStyle& s) {
        return mix(mix(mix(mix(h, (uint64_t)s.px), (uint64_t)s.weight), (uint64_t)s.track64), (uint64_t)s.tcase);
    };
    for (size_t u = 0; live_notes_ && u < nr_.size(); u++) {
        const NoteRow& r = nr_[u];
        uint64_t h = style(mix(1469598103934665603ull, hash64(notes_[r.k])), sty.mixed);
        out.push_back({mix(mix(h, (uint64_t)r.line), (uint64_t)lay_ready_), np_.y[u], np_.y[u + 1]});
    }
    for (int i = pin_; rp_.on && !live_notes_ && i < model_.count(); i++) {
        size_t u = (size_t)i;
        RowInk ink = list_ink(i, 256);
        uint64_t h = mix(1469598103934665603ull, hash64(model_.items[u]));
        h = block(style(h, row_style(sty, i)), row_b_[u]);
        h = mix(mix(h, (uint64_t)ink.text), (uint64_t)lay_ready_);
        h = mix(h, i == mark_ ? accent(ui_scheme()) : kWhite);
        if (vx_[u] != INT_MIN) {
            h = block(style(mix(h, hash64(values_[u])), value_style(sty, i)), val_b_[u]);
            h = mix(mix(mix(h, (uint64_t)(int64_t)vx_[u]), (uint64_t)ink.value), under_[u]);
            h = mix(h, edited(i) ? accent(ui_scheme()) : kWhite);
        }
        for (const SubPart& p : sub_b_[u])
            h = block(mix(h, hash64(p.text)), p.b);
        if (swatch_row(i))
            h = mix(mix(h, swatches_[(size_t)(i - lead_)]), i == mark_);
        out.push_back({h, rp_.y[(size_t)(i - pin_)], rp_.y[(size_t)(i - pin_) + 1]});
    }
}

int Menu::ink_spans(int y0, int y1, int64_t now, int baked, InkSpan* out, int cap) const
{
    struct Group {
        int y0 = 0, y1 = 0, t = -1, v = -1, lo = 0, hi = kPortraitW;
    } g;
    int n = 0;
    auto put = [&](Rect r, int a) {
        if (a <= 0 || cap <= 0)
            return;
        if (n < cap)
            out[n++] = {r, a};
        else
            out[n - 1].r = out[n - 1].r.unite(r);
    };
    auto flush = [&] {
        if (g.y1 <= g.y0)
            return;
        bool split = g.v >= 0 && g.v != g.t;
        put(Rect{0, g.y0, split ? g.hi : kPortraitW, g.y1}, g.t);
        if (split)
            put(Rect{g.hi, g.y0, kPortraitW, g.y1}, g.v);
        g = Group{};
    };
    auto add = [&](int a, int b, int t, int v, int lo, int hi) {
        a = std::max(a, y0);
        b = std::min(b, y1);
        if (a >= b)
            return;
        bool join = g.y1 > g.y0 && g.y1 == a && g.t == t && (v < 0 || g.v < 0 || g.v == v) &&
                    std::max(lo, g.lo) <= std::min(hi, g.hi);
        if (!join) {
            flush();
            g = Group{a, b, t, v, lo, hi};
            return;
        }
        g.y1 = b;
        g.v = g.v < 0 ? v : g.v;
        g.lo = std::max(g.lo, lo);
        g.hi = std::min(g.hi, hi);
    };
    auto share = [&](int i, fx full, fx dim) {
        fx a = list_.row_alpha(i, now, full, dim), was = i == baked ? full : dim;
        return alpha256(baked < 0 ? a : a >= was ? kOne : fx_div(a, was));
    };
    if (live_notes_) {
        put(Rect{0, y0, kPortraitW, y1}, 256);
        return n;
    }
    for (int i = pin_; rp_.on && i < model_.count(); i++) {
        size_t u = (size_t)i;
        int a = rp_.y[(size_t)(i - pin_)], b = rp_.y[(size_t)(i - pin_) + 1];
        if (b <= y0 || a >= y1)
            continue;
        bool still = line_row(i) || swatch_row(i) || off(i);
        int t = still ? 256 : share(i, tok::type_dialogItem_alpha, tok::type_dialogItem_alphaDim);
        if (vx_[u] == INT_MIN) {
            add(a, b, t, -1, tr_[u], kPortraitW);
            continue;
        }
        int v = still || edited(i) ? 256 : share(i, tok::settingsValueFocused, tok::settingsValueDim);
        if (under_[u]) {
            add(a, a + value_top(i), t, -1, tr_[u], kPortraitW);
            add(a + value_top(i), b, v, -1, 0, kPortraitW);
            continue;
        }
        int hi = (vx_[u] >> 6) - px(tok::gutter) / 2;
        add(a, b, t, v, std::min(tr_[u], hi), hi);
    }
    flush();
    return n;
}

Rect Menu::swatch_ring() const
{
    int i = list_.focus_row();
    if (!rp_.on || read_only_ || i < pin_ || !swatch_row(i))
        return {};
    int pitch = px(sz().settingsPitch), side = row_style(styles(), i).px, x = px(tok::edge);
    int y = row_top(i) + (pitch - side) / 2;
    return Rect{x, y, x + side, y + side}.grow(2 * px(tok::focus_border));
}

Menu::At Menu::at() const
{
    if (!rp_.on)
        return {first_, 0, free_};
    int k = std::clamp(first_ - pin_, 0, (int)rp_.y.size() - 2);
    return {first_, std::max(rp_.view(), 0) - rp_.y[(size_t)k], free_};
}

ThumbMap Menu::edge_map() const
{
    if (grip_notes_)
        return np_.on && !rp_.on
                   ? thumb_map(px_pos(np_.top), px_pos(np_.top + np_.h), px_pos(np_.h), px_pos(np_.total()))
                   : ThumbMap{};
    return rp_.on ? thumb_map(px_pos(rp_.top), px_pos(bottom_px_), px_pos(rp_.h), px_pos(rp_.total())) : ThumbMap{};
}

bool Menu::grab(fx x, fx y, int64_t at, int64_t now)
{
    grip_notes_ = takes_notes(y);
    Pane &p = grip(), &other = grip_notes_ ? rp_ : np_;
    int was = rp_.view();
    if (!other.s.returning())
        other.s.stop();
    caught_ = p.s.grab(at) && (!grip_notes_ || notes_hit(y));
    if (laid_ && rp_.on && rp_.view() != was)
        lay_rows();
    edge_.press(x, y, edge_map(), p.s.pos(), fade_.at(now) > 0);
    start_.press(x, y, at, caught_ && !edge_.near());
    caught_ = caught_ || edge_.on_thumb();
    touch_ = Touch::Down;
    last_y_ = y;
    vel_.clear();
    vel_.add(at, y);
    return caught_;
}

bool Menu::drag(fx x, fx y, fx x0, fx y0, int64_t at, int64_t now)
{
    if (!laid_ || touch_ == Touch::Up || touch_ == Touch::Off)
        return false;
    Pane& p = grip();
    vel_.add(at, y);
    int way = y < last_y_ ? 1 : y > last_y_ ? -1 : heading_;
    heading_ = edge_.on() ? heading_ : way;
    last_y_ = y;
    DragStart::Step step = start_.move(x, y, at, touch_ == Touch::Drag);
    if (step == DragStart::Step::Wait)
        return false;
    if (step == DragStart::Step::Aside) {
        bool was = std::exchange(touch_, Touch::Off) == Touch::Drag;
        if (was)
            p.s.end_drag();
        return was;
    }
    if (step == DragStart::Step::Start) {
        touch_ = Touch::Drag;
        edge_.press(x0, y0, edge_map(), p.s.pos(), false);
        if (edge_.begin(p.s, edge_map(), x, y, at)) {
            heading_ = y > y0 ? 1 : -1;
            lay_grip();
        } else {
            p.s.begin(y, at);
        }
        return true;
    }
    if (step == DragStart::Step::Catch) {
        touch_ = Touch::Drag;
        p.s.begin(start_.y(), start_.ms());
    }
    if (edge_.on() && !edge_.follow(p.s, edge_map(), x)) {
        touch_ = Touch::Off;
        edge_.drop();
        p.s.end_drag();
        return true;
    }
    int was = p.view();
    pos64 from = p.s.pos();
    p.s.drag(y, at);
    if (edge_.on()) {
        pos64 to = p.s.map_aim(), by = to == p.s.pos() ? to - from : to - p.s.pos();
        heading_ = by > 0 ? 1 : by < 0 ? -1 : heading_;
    }
    return scrolled(p, was, now) || p.s.held_back();
}

bool Menu::release(fx y, int64_t at, int64_t now, bool stop)
{
    Pane& p = grip();
    Touch was = std::exchange(touch_, Touch::Up);
    bool caught = std::exchange(caught_, false);
    bool edge = was == Touch::Drag && edge_.on(), lost = edge_.lost(p.s);
    edge_.drop();
    if (was == Touch::Drag) {
        int px = p.view();
        vel_.add(at, y);
        if (stop || lost || start_.stops())
            p.s.end_drag();
        else
            p.s.release(now, vel_);
        if (laid_ && (edge || p.view() != px))
            lay_grip();
    }
    return caught || was == Touch::Drag || was == Touch::Off;
}

void Menu::drop_touch(int64_t now)
{
    bool edge = edge_dragging();
    if (std::exchange(touch_, Touch::Up) == Touch::Drag)
        grip().s.release(now, 0);
    grip().s.give_up();
    caught_ = false;
    edge_.drop();
    if (laid_ && edge)
        lay_grip();
}

bool Menu::advance(int64_t now)
{
    Pane& p = live();
    int was = p.view();
    if (laid_ && !turning() && edge_dragging() && !p.s.moving()) {
        p.s.again();
        return scrolled(p, was, now);
    }
    if (laid_ && p.s.late()) {
        heading_ = p.s.late_by() < 0 ? -1 : 1;
        p.s.catch_up();
        return scrolled(p, was, now) || !p.s.late();
    }
    if (!laid_ || !p.s.moving())
        return false;
    if (int64_t v = p.s.velocity())
        heading_ = v > 0 ? 1 : -1;
    p.s.step(now);
    return scrolled(p, was, now) || p.s.held_back() || !p.s.moving();
}

void Menu::bound(int y0, int y1)
{
    Pane& p = live();
    pos64 lo = y0 <= 0 ? INT64_MIN : px_pos(y0), hi = y1 >= p.total() ? INT64_MAX : px_pos(y1 - p.h);
    p.s.bound(std::min(lo, p.s.pos()), std::max(hi, p.s.pos()));
}

bool Menu::scrolled(const Pane& p, int was, int64_t now)
{
    if (p.view() == was)
        return false;
    if (&p == &np_) {
        lay_notes_bar();
        return true;
    }
    lay_rows();
    follow_focus(now);
    return true;
}

void Menu::follow_focus(int64_t now)
{
    int off = std::clamp(px64(rp_.s.animating() ? rp_.s.target() : rp_.s.aim()), 0, rp_.total() - rp_.h);
    int lo = -1, hi = -1;
    for (int i = pin_; i < model_.count(); i++) {
        size_t k = (size_t)(i - pin_);
        if (rp_.y[k] < off || rp_.y[k + 1] > off + rp_.h)
            continue;
        lo = lo < 0 ? i : lo;
        hi = i;
    }
    if (read_only_ || flow_ || !swatches_.empty() || lo < 0 || hi < lead_ || lo >= tail()) {
        free_ = true;
        return;
    }
    int fr = std::clamp(list_.focus_row(), std::max(lo, lead_), std::min(hi, tail() - 1));
    if (fr != list_.focus_row())
        list_.set_focus(fr, 0, now, false);
    placed_focus_ = fr;
}

void Menu::settle()
{
    for (Pane* p : {&rp_, &np_}) {
        if (!p->s.late() && (!p->s.moving() || p->s.returning()))
            continue;
        int was = p->view();
        p->s.stop();
        if (p == &rp_ && laid_ && rp_.on && p->view() != was)
            lay_rows();
    }
}

bool Menu::pane_to(Pane& p, int to)
{
    int off = p.view_in();
    to = std::clamp(to, 0, p.total() - p.h);
    if (to == off)
        return false;
    p.s.set(px_pos(to));
    heading_ = to > off ? 1 : -1;
    if (&p == &np_) {
        lay_notes_bar();
        return true;
    }
    free_ = true;
    lay_rows();
    return true;
}

bool Menu::pane_by(Pane& p, int delta)
{
    if (!laid_ || !p.on)
        return false;
    const std::vector<int>& at = p.stops();
    int to = p.view_in(), pitch = px(sz().settingsPitch), part = std::max(p.h - pitch, pitch);
    bool parts = p.lines.empty();
    for (int d = delta; d > 0; d--) {
        auto it = std::upper_bound(at.begin(), at.end(), to);
        int next = it == at.end() ? p.total() : *it;
        to = parts && next - to > p.h ? to + part : next;
    }
    for (int d = delta; d < 0; d++) {
        auto it = std::lower_bound(at.begin(), at.end(), to);
        int prev = it == at.begin() ? 0 : *(it - 1);
        to = parts && to - prev > p.h ? to - part : prev;
    }
    return pane_to(p, to);
}

bool Menu::body_by(int delta, bool line)
{
    if (!laid_ || !rp_.on)
        return false;
    int off = rp_.view_in();
    size_t k = (size_t)(std::upper_bound(rp_.y.begin(), rp_.y.end() - 1, off) - rp_.y.begin()) - 1;
    if (line)
        return pin_ + (int)k < lead_ && (delta > 0 ? rp_.y[k + 1] - off > rp_.h : off > rp_.y[k]) &&
               pane_by(rp_, delta);
    k -= off == rp_.y[k] && k > 0;
    const std::vector<int>& at = rp_.stops();
    return pane_to(rp_, std::min(off, *std::lower_bound(at.begin(), at.end(),
                                                        std::max(rp_.y[k], rp_.y[k + 1] - rp_.h))));
}

bool Menu::readable(int i) const
{
    if (!laid_ || row_rect(i).empty())
        return false;
    return !rp_.on || i < pin_ ||
           (row_top(i) + pad_ >= rp_.top && row_top(i) + row_h(i) - pad_ <= rp_.top + rp_.h);
}

bool Menu::bring(int i, int64_t now)
{
    if (form_ != Dialog || !laid_ || !rp_.on || i < pin_ || readable(i))
        return false;
    int off = rp_.view_in(), to = shows_at(i, off);
    focus_row(i, now);
    free_ = true;
    rp_.s.animate(now, px_pos(to), ms_of(tok::motion_scroll), Curve::EaseIn);
    heading_ = to > off ? 1 : -1;
    return true;
}

bool Menu::reveal_focus(bool select)
{
    bool owed = form_ == Dialog && laid_ && !free_ && placed_focus_ != list_.focus_row();
    if ((!free_ && !owed) || (!swatches_.empty() && !select) || readable(list_.focus_row()))
        return false;
    if (owed || dragging())
        return true;
    rp_.s.stop();
    free_ = false;
    placed_focus_ = -1;
    return true;
}

bool Menu::runs_on(int i)
{
    if (!rp_.s.returning())
        return false;
    int off = px64(rp_.s.target());
    if (rp_.y[(size_t)(i - pin_)] >= off && rp_.y[(size_t)(i - pin_) + 1] <= off + rp_.h)
        return true;
    rp_.s.stop();
    return false;
}

bool Menu::notes_by(int delta)
{
    if (!np_.on || dragging() ||
        (delta > 0 && (list_.focus_row() != model_.count() - 1 || !readable(list_.focus_row()))))
        return false;
    settle();
    int was = np_.view();
    np_.s.stop();
    return pane_by(np_, delta) || np_.view() != was;
}

bool Menu::step(int delta, int64_t now, bool hold)
{
    if (dragging())
        return false;
    settle();
    if (read_only_ && !rp_.on) {
        int first = std::clamp(first_ + delta, 0, max_first_);
        return std::exchange(first_, first) != first;
    }
    if (read_only_)
        return pane_by(rp_, delta);
    bool body = form_ == Dialog && !hold;
    if (body && (delta > 0 || free_ || list_.focus_row() <= lead_) && body_by(delta, true))
        return true;
    int n = tail(), to = list_.focus_row() + delta;
    if (n < model_.count() && list_.focus_row() == n - 1) {
        if (delta > 0)
            return pane_by(rp_, delta);
        bool cut = rp_.on && row_top(n - 1) + pad_ < rp_.top;
        if (free_ && cut && pane_by(rp_, delta))
            return true;
    }
    bool above = lead_ > 0 && delta < 0 && !hold && to < lead_ && list_.focus_row() >= first_;
    if (above && (body ? body_by(delta, false) : pane_by(rp_, delta)))
        return true;
    if (above && body && np_.on && np_.view_in() > 0)
        return false;
    if (free_ && reveal_focus())
        return true;
    if (to >= lead_ && to < n) {
        bool moved = true;
        if (runs_on(to))
            list_.set_focus(to, 0, now, false);
        else
            moved = list_.move(delta, now);
        if (moved)
            free_ = false;
        return moved;
    }
    if (!wrap_ || hold || n - lead_ < 2)
        return false;
    to = delta > 0 ? lead_ : n - 1;
    bool runs = runs_on(to);
    list_.set_focus(to, 0, now, !runs);
    free_ = false;
    return true;
}

Thumb Menu::track_thumb(int64_t now)
{
    fade_.track(bar_.on(), held(), now);
    if (!held())
        fade_.release(now);
    thumb_ = bar_.faded(fade_.at(now));
    return thumb_;
}

bool Menu::title_hit(fx x, fx y) const
{
    int px_x = fx_round(to_px(x)), px_y = fx_round(to_px(y));
    return px_x >= title_rect_.x0 && px_x < title_rect_.x1 && px_y >= title_rect_.y0 && px_y < title_rect_.y1;
}

bool Menu::notes_hit(fx y) const
{
    int py = fx_round(to_px(y));
    return np_.h > 0 && py >= np_.top && py < np_.top + np_.h + notes_gap_;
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
    return line_row(r) ? -1 : r;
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
    pos64 off = scroll_.aim();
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
    start_.press(x, y, at, caught_);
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
    DragStart::Step step = start_.move(x, y, at, drag_);
    if (step == DragStart::Step::Wait)
        return false;
    if (step != DragStart::Step::Follow) {
        press_.slop_cancel(now, true);
        if (step == DragStart::Step::Aside) {
            if (drag_)
                scroll_.end_drag();
            down_ = drag_ = false;
            return false;
        }
        drag_ = true;
        scroll_.begin(start_.y(), start_.ms());
        if (step == DragStart::Step::Start)
            return false;
    }
    pos64 was = scroll_.pos();
    int f = focus_;
    scroll_.drag(y, at);
    focus_after_scroll(now);
    return scroll_.pos() != was || focus_ != f;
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
        if (start_.stops())
            scroll_.end_drag();
        else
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
    bool fl = scroll_.flinging() || scroll_.following();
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
    glow_.clear();
    back_glow_.clear();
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
    TextStyle es = role::jumpExit.style();
    int ex64, ebase;
    exit_pen(f, cell_rect(kExit).y0, ex64, ebase);
    ex64 -= dx_ * 64;
    ebase -= dy_;
    bool focused = deco_ && focus_ == kExit && !lifted_;
    f.draw(c, es, "exit", ex64, ebase, kWhite, alpha256(focused ? tok::alpha_full : role::jumpExit.alpha));
}

void JumpGrid::exit_pen(Fonts& f, int top, int& x64, int& base)
{
    TextStyle es = role::jumpExit.style();
    x64 = to64(tok::jumpExitCx) - f.width64(es, "exit") / 2;
    base = top + px(tok::jumpExitTop - tok::jumpTop) + fx_round(fx_mul(fx_int(es.px), tok::capHeight));
}

void JumpGrid::letter_pen(Fonts& f, Rect t, const char* l, int& x64, int& base)
{
    x64 = (t.x1 - px(tok::jumpLetterInsetX)) * 64 - f.width64(letter_role().style(), l);
    base = t.y1 - px(tok::jumpLetterInsetBaseline);
}

int JumpGrid::ink(Fonts& f, Rect out[kInk]) const
{
    Scope scope(Fit::Kept, "jump");
    int n = 0, tile = std_px(kTile), bw = px(tok::letterTileBorder);
    for (int row = 0; row * kSlots < kSlotCount; row++) {
        int s0 = row * kSlots, s1 = std::min(s0 + kSlots, kSlotCount), y0 = px((fx)row_top(s0)), y1 = y0 + tile;
        int x0 = px(cell_x(s0)), x1 = px(cell_x(s1 - 1)) + tile;
        out[n++] = {x0, y0, x1, y0 + bw};
        out[n++] = {x0, y1 - bw, x1, y1};
        for (int s = s0; s < s1; s++) {
            int i = item_of(s), x = px(cell_x(s)), x64, base;
            Rect t{x, y0, x + tile, y1}, in = t.grow(-bw), b = in;
            bool exit = i == kExit;
            const char* l = exit ? "exit" : i == kSearch ? "" : section_letter(i);
            if (exit)
                exit_pen(f, y0, x64, base);
            else
                letter_pen(f, t, l, x64, base);
            if (!*l || !f.line_box((exit ? role::jumpExit : letter_role()).style(), l, x64, base, b))
                b = in;
            out[n++] = {t.x0, in.y0, in.x0, in.y1};
            out[n++] = {in.x1, in.y0, t.x1, in.y1};
            out[n++] = b.intersect(in);
        }
    }
    return n;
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
    int x64, base;
    letter_pen(f, t, l, x64, base);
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
