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
    paths_.clear();
    splits_.clear();
    gaps_.clear();
    note_gaps_.clear();
    note_splits_.clear();
    subs_.clear();
    mixed_subs_ = false;
    notes_.clear();
    notes_first_ = notes_max_ = notes_h_ = fixed_h_ = 0;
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
    held_ = false;
    free_ = flow_ = false;
    laid_ = false;
    top_open_ = true;
    skip_ = 0;
    skip_row_ = -1;
    scroll_.set(0);
    want_on_ = false;
    placed_focus_ = -1;
    touch_ = dragging() ? Touch::Off : touch_;
    tail_hidden_ = false;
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
            if (i == edit_)
                accent_bold(es);
            wrap_block(f, s, t, INT_MAX, {1, 1}, row_b_[u], 0);
            int t64 = edge64 + widest(row_b_[u]), beside = end64 - t64 - gut64, full = room64 - gut64;
            auto even = [&](int w64, size_t most_v, bool whole) {
                if (w64 <= 0)
                    return false;
                wrap_block(f, es, v, w64, {1, most_v, Break::Even, split ? w64 : 0, false, true, whole}, val_b_[u], 0);
                return widest(val_b_[u]) <= w64;
            };
            wrap_block(f, es, v, INT_MAX, {1, 1}, val_b_[u], 0);
            bool title_split = false;
            if (t64 > end64 - widest(val_b_[u]) - gut64 && !even(beside, 2, true)) {
                if (!line) {
                    wrap_block(f, s, t, INT_MAX, {2, 2, Break::Even, 0, false, true}, row_b_[u], 0);
                    int w64 = end64 - edge64 - widest(row_b_[u]) - gut64;
                    title_split = row_b_[u].lines.size() > 1 && even(w64, text, true);
                    if (!title_split && row_b_[u].lines.size() > 1) {
                        wrap_block(f, es, v, INT_MAX, {2, 2, Break::Even, split ? std::max(1, w64) : 0, false, true},
                                   val_b_[u], 0);
                        title_split = val_b_[u].lines.size() > 1;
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
            if (slot64 - edge64 < widest_word(s, t)) {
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
    for (size_t k = 0; k < notes_.size(); k++) {
        int g = k < note_gaps_.size() && note_gaps_[k] ? gap : 0;
        bool comma = k < note_splits_.size() && note_splits_[k];
        wrap_block(f, ms, notes_[k], room64,
                   {1, text, comma ? Break::Even : Break::Greedy, comma ? room64 : 0, false, comma || kPathGt},
                   note_b_[k], 0);
        int nl = std::max(1, (int)note_b_[k].lines.size());
        for (int l = 0; l < nl; l++)
            nr_.push_back({k, l, nl == 1 ? pitch : l == 0 ? npad + nbox : l + 1 == nl ? pitch - npad : nbox,
                           l == 0 ? g : 0});
    }
}

TextStyle Menu::value_style(const Styles& y, int i) const
{
    TextStyle s = y.value;
    if (i == edit_)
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
    bool relaid = lay_owed(f, is.px);
    int skip_from = skip_;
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
    auto nrh = [&](size_t u, bool at_top) { return nr_[u].h + (!at_top ? nr_[u].g : nr_[u].line > 0 ? npad : 0); };
    int pin_h = 0;
    for (int i = 0; i < pin_ && i < n; i++)
        pin_h += h[(size_t)i];
    auto unpin = [&](int rh) { return pin_ > 0 && (rh - pin_h) / pitch < std::min(2, n - pin_); };
    notes_h_ = 0;
    notes_top_ = dialog_top() + drop;
    if (form_ == Dialog && !nr_.empty()) {
        int room = bottom_px_ - notes_top_, used = 0, last = (int)nr_.size();
        for (int i = 0; i < n; i++)
            room -= h[(size_t)i];
        size_t fit = 0;
        for (; fit < nr_.size() && notes_h_ + nrh(fit, fit == 0) <= room; fit++)
            notes_h_ += nrh(fit, fit == 0);
        bool least = fit == 0;
        if (least)
            notes_h_ = nrh(fit++, true);
        if (fit < nr_.size() && nr_[fit].line > 0) {
            int pad = pitch - npad - nbox;
            if (least && (read_only_ || unpin(bottom_px_ - notes_top_ - notes_h_)))
                notes_h_ += pad;
            else if (room > notes_h_)
                notes_h_ += std::min(pad, room - notes_h_);
        }
        while (last > 0 && used + nrh((size_t)last - 1, true) <= notes_h_) {
            last--;
            used += nrh((size_t)last, false);
        }
        notes_max_ = notes_h_ > 0 ? std::min(last, (int)nr_.size() - 1) : 0;
        notes_first_ = std::clamp(notes_first_, 0, notes_max_);
    }
    max_first_ = 0;
    tail_hidden_ = false;
    int skip_px = 0, skip_max = 0, flow_view = 0;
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
        auto head = [&] { return form_ == Sheet ? top_px_ + 2 * edge + title_h : notes_top_ + notes_h_; };
        int room_h = bottom_px_ - head();
        int lim = form_ == Sheet && varied && fixed_h_ > 0 ? std::min(fixed_h_, room_h) : room_h;
        bool flow = read_only_, tall = false;
        if (!read_only_) {
            vis = std::clamp(pin_ + (room_h - pin_h) / pitch, std::min(n, pin_ + 1), n);
            if (unpin(room_h)) {
                pin_ = 0;
                pin_h = 0;
                flow = flow_ = true;
            }
            for (int i = pin_; i < n; i++)
                tall = tall || h[(size_t)i] > pitch;
        }
        if (top_open_ && form_ == Dialog && flow_) {
            free_ = true;
            first_ = 0;
        }
        if (!flow)
            skip_ = 0;
        if (flow) {
            int used = 0, last = n;
            flow_view = lim;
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
                    skip_ = skip_row_ == q && skip_ <= qmax ? std::max(skip_, need) : need;
                    first_ = skip_row_ = q;
                } else {
                    first_ = std::clamp(first_, std::min(from, fr), fr);
                }
            }
            first_ = std::clamp(first_, 0, max_first_);
            if (first_ != skip_row_ || first_ >= lead_)
                skip_ = 0;
            skip_row_ = first_;
            if (first_ < lead_) {
                size_t q = (size_t)first_;
                int fbox = line_box(first_);
                skip_max = std::max(0, (h[q] - pitch) / std::max(1, fbox));
                if (skip_ > skip_max)
                    skip_ = (hh(first_, true) - lim + fbox - 1) / std::max(1, fbox);
                skip_ = std::clamp(skip_, 0, skip_max);
                skip_px = skip_ * fbox;
            }
            used = 0;
            vis = 0;
            while (first_ + vis < n && (vis == 0 || used + h[(size_t)(first_ + vis)] <= lim)) {
                used += hh(first_ + vis, vis == 0) - (vis == 0 ? skip_px : 0);
                vis++;
            }
            tail_hidden_ = first_ < lead_ && skip_ < skip_max && hh(first_, true) - skip_px > lim;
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
    top_open_ = false;
    shown_ = vis;
    int rows_h = 0;
    for (int row = 0; row < vis; row++)
        rows_h += hh(row < pin_ ? row : first_ + row - pin_, pin_ == 0 && row == 0) - (row == 0 ? skip_px : 0);
    relayout_ = false;
    bool more = form_ == Sheet && max_first_ > pin_;
    if (more && varied) {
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
        int y0 = bottom_px_ - panel_h_;
        title_base_ = y0 + edge + f.ascent(ts.px);
        top = y0 + edge + title_h;
        bounds_ = {0, y0, kPortraitW, bottom_px_};
    } else {
        title_base_ = px(tok::pivotBaseline);
        top = notes_top_ + notes_h_;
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
    bool ran = scrolls_;
    win_y_ = top + pin_h;
    win_h_ = rows_h - pin_h;
    total_ = 0;
    y_.clear();
    if (more) {
        y_.push_back(0);
        for (int i = pin_; i < n; i++) {
            total_ += hh(i, i == 0);
            y_.push_back(total_);
        }
    }
    scrolls_ = more && total_ > win_h_;
    int off_was = drawn_first_;
    bar_ = {};
    rows_.clear();
    ends_.clear();
    if (scrolls_) {
        relayout_ = tail_hidden_ = false;
        skip_ = skip_px = 0;
        place_view(relaid || !ran);
        lay_rows();
    } else {
        scroll_.set_limit(0);
        scroll_.set(0);
        for (int row = 0, rt = top; row < vis; row++) {
            int i = row < pin_ ? row : first_ + row - pin_;
            int rh = hh(i, pin_ == 0 && row == 0) - (row == 0 ? skip_px : 0);
            rows_.push_back({i, Rect{0, rt, kPortraitW, rt + rh}});
            ends_.push_back((row + 1) * sz().settingsPitch +
                            fx_div(fx_int(rt + rh - top - (row + 1) * pitch), ppu()));
            rt += rh;
        }
        if (max_first_ > pin_) {
            int64_t total = 0, above = skip_px, most = 0;
            for (int i = pin_; i < n; i++) {
                total += h[(size_t)i];
                above += i < first_ ? h[(size_t)i] : 0;
                most += i < max_first_ ? h[(size_t)i] : 0;
            }
            bar_ = thumb_of(top + pin_h, bottom_px_, flow_view > 0 ? flow_view : total - most, total, above);
        }
    }
    want_on_ = false;
    skip_px_ = skip_px;
    int at_now = scrolls_ ? std::max(view_px(), 0) : first_;
    bool moved = off_was >= 0 && ran == scrolls_ &&
                 (at_now != off_was || (!scrolls_ && (relaid ? skip_from : skip_) != drawn_skip_));
    fade_.track(bar_, moved || held(), now);
    if (!held())
        fade_.release(now);
    drawn_first_ = at_now;
    drawn_skip_ = skip_;
    thumb_ = bar_.faded(fade_.at(now));
    drawn_at_ = now;
}

void Menu::place_view(bool fresh)
{
    pos64 lim = px_pos(total_ - win_h_);
    if (scroll_.limit() != lim)
        scroll_.set_limit(lim);
    int rows = (int)y_.size() - 1, fr = std::clamp(list_.focus_row() - pin_, 0, rows - 1);
    if (want_on_)
        scroll_.set(px_pos(y_[(size_t)std::clamp(want_.first - pin_, 0, rows - 1)] + want_.sub));
    if (!free_ && !read_only_ && !moves() && (fresh || want_on_ || list_.focus_row() != placed_focus_)) {
        int off = px64(scroll_.pos_in()), y0 = y_[(size_t)fr], y1 = y_[(size_t)fr + 1], to = off;
        if (y0 < off) {
            to = y0;
        } else if (y1 > off + win_h_) {
            int from = fr;
            while (from > 0 && y1 - y_[(size_t)from - 1] <= win_h_)
                from--;
            to = y_[(size_t)from];
        }
        if (to != off)
            scroll_.set(px_pos(to));
    }
    placed_focus_ = list_.focus_row();
}

void Menu::lay_rows()
{
    int top = title_h_ + bounds_.y0 + px(tok::edge), n = model_.count(), off = view_px(), rt = top;
    Rect win = window();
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
    bar_ = thumb_held(thumb_of(win_y_, bottom_px_, win_h_, total_, off), scroll_);
}

void Menu::draw_row(Canvas& c, Fonts& f, const Styles& y, int i, int rt, int rh, int skip_px, const RowInk& ink,
                    int64_t now)
{
    const TextStyle &vs = y.value, &cs = y.count, &s = row_style(y, i);
    Rect keep = c.clip();
    int pitch = px(sz().settingsPitch), edge = px(tok::edge), edge64 = to64(tok::edge);
    size_t u = (size_t)i;
    int gap = fx_floor(y.item.px * tok::settingsSubPad), sbox = f.ascent(s.px) + f.descent(s.px);
    int g = rh == h_[u] && u < gaps_.size() && gaps_[u] ? gap : 0;
    int base = rt - skip_px + g + (pitch - sbox) / 2 + f.ascent(s.px);
    int ct = skip_px > 0 ? rt + g + (pitch - sbox) / 2 : rt;
    auto hid = [&](int b0, int lbox, int desc, size_t n) {
        size_t k = 0;
        while (k < n && b0 + (int)k * lbox + desc <= ct)
            k++;
        return k;
    };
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
                   Rect{edge, ct, kPortraitW, rt + rh}.intersect(keep), true,
                   i == edit_ ? accent(ui_scheme()) : kWhite, ink.value,
                   hid(vy, box, f.descent(vs.px), vb.lines.size()));
        if (!under_[u])
            clip_x = (vx_[u] >> 6) - px(tok::gutter);
    }
    Rect clip = Rect{0, ct, clip_x, rt + rh}.intersect(keep);
    bool swatch = swatch_row(i);
    const TextBlock& tb = row_b_[u];
    const std::string& t = model_.items[u];
    if (ink.glow && !swatch && !unglow_ && (i != mark_ || accent_off())) {
        if (glow_.key() != i)
            glow_.down(i, now);
        std::vector<GlowText> gt;
        for (size_t k = hid(base, sbox, f.descent(s.px), tb.lines.size()); k < tb.lines.size(); k++) {
            gt.push_back({s, {}, edge64, base + (int)k * sbox});
            glow_line(gt.back(), t, tb.lines[k].first, tb.lines[k].second);
        }
        glow_.draw(c, f, gt, gt.size(), Rect{0, ct, clip_x, rt + rh}, {}, now);
    }
    if (swatch) {
        int side = s.px, sx = edge, sy = rt + (pitch - side) / 2, b = px(tok::focus_border);
        Rect sq{sx, sy, sx + side, sy + side};
        c.fill(sq, swatches_[(size_t)(i - lead_)]);
        if (ink.ring)
            border(c, sq.grow(2 * b), b, kWhite, alpha256(tok::alpha_full));
    } else {
        draw_block(c, f, s, t, tb, edge64, base, sbox, clip, false, i == mark_ ? accent(ui_scheme()) : kWhite,
                   ink.text, hid(base, sbox, f.descent(s.px), tb.lines.size()));
    }
    if (!sub_b_[u].empty()) {
        int sb = base + (std::max(1, (int)tb.lines.size()) - 1) * sbox + f.descent(s.px) + f.ascent(cs.px);
        if (under_[u])
            sb += (int)val_b_[u].lines.size() * (f.ascent(vs.px) + f.descent(vs.px));
        int cbox = f.ascent(cs.px) + f.descent(cs.px);
        int a = alpha256(sz().listCount.alpha) * (i < lead_ ? 256 : ink.text) >> 8;
        for (const SubPart& p : sub_b_[u]) {
            draw_block(c, f, cs, p.text, p.b, edge64, sb, cbox, clip, false, kWhite, a,
                       hid(sb, cbox, f.descent(cs.px), p.b.lines.size()));
            sb += (int)p.b.lines.size() * cbox;
        }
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
    int pitch = px(sz().settingsPitch), edge = px(tok::edge), edge64 = to64(tok::edge);
    if (form_ == Sheet)
        c.fill(bounds_, tok::color_bgElevated);
    else
        c.ground(kScreen, tok::color_black);
    if (title_shown_) {
        Rect clip = Rect{keep.x0, keep.y0, kPortraitW - edge, keep.y1}.intersect(keep);
        draw_block(c, f, ts, title_, title_b_, edge64, title_base_, f.ascent(ts.px) + f.descent(ts.px), clip, false,
                   kWhite, alpha256(role::dialogTitle.alpha));
    }
    if (notes_h_ > 0) {
        int nt = notes_top_, ny = nt, npad = (pitch - f.ascent(ms.px) - f.descent(ms.px)) / 2;
        fx na = tok::type_dialogItem_alphaDim;
        Rect clip = Rect{0, nt, kPortraitW - edge, nt + notes_h_}.intersect(keep);
        c.set_clip(clip);
        for (size_t u = (size_t)notes_first_; u < nr_.size(); u++) {
            const NoteRow& r = nr_[u];
            bool head = u == (size_t)notes_first_;
            int uh = r.h + (!head ? r.g : r.line > 0 ? npad : 0);
            if (!head && ny + uh > nt + notes_h_)
                break;
            int at = ny + uh - r.h;
            draw_line(c, f, ms, notes_[r.k], note_b_[r.k], (size_t)r.line, edge64,
                      at + (r.line > 0 ? 0 : npad) + f.ascent(ms.px), kWhite, alpha256(na));
            ny += uh;
        }
        c.set_clip(keep);
    }
    for (size_t k = 0; k < rows_.size(); k++) {
        int i = rows_[k].first;
        Rect r = rows_[k].second;
        bool line = line_row(i), part = scrolls_ && i >= pin_;
        if (r.intersect(keep).empty())
            continue;
        RowInk ink;
        ink.glow = i == press_ && !(apart_ && scrolls_);
        ink.text = ink.glow ? 256
                            : alpha256(line ? line_alpha(i)
                                            : list_.row_alpha(i, now, tok::type_dialogItem_alpha,
                                                              tok::type_dialogItem_alphaDim));
        ink.value = alpha256(i == edit_ ? kOne
                             : line     ? tok::settingsValueDim
                                        : list_.row_alpha(i, now, tok::settingsValueFocused, tok::settingsValueDim));
        ink.ring = !read_only_ && i == list_.focus_row();
        if (part)
            c.set_clip(window().intersect(keep));
        draw_row(c, f, sty, i, part ? row_top(i) : r.y0, part ? row_h(i) : r.y1 - r.y0, k == 0 ? skip_px_ : 0, ink,
                 now);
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
    k.text = (line ? alpha256(line_alpha(i)) : 256) * a >> 8;
    k.value = (line && i != edit_ ? alpha256(tok::settingsValueDim) : 256) * a >> 8;
    return k;
}

void Menu::render_list(Canvas& c, Fonts& f, int a)
{
    const Styles sty = styles();
    Rect keep = c.clip();
    for (int i = pin_; scrolls_ && i < model_.count(); i++) {
        int y = y_[(size_t)(i - pin_)];
        Rect r = Rect{0, y, kPortraitW, y + row_h(i)}.intersect(keep);
        if (r.empty())
            continue;
        c.set_clip(r);
        draw_row(c, f, sty, i, y, row_h(i), 0, list_ink(i, a), 0);
        c.set_clip(keep);
    }
}

Rect Menu::press_rect() const
{
    int i = press_;
    if (!scrolls_ || i < pin_ || i >= model_.count() || swatch_row(i))
        return {};
    size_t u = (size_t)i;
    int reach = glow_.reach(), x1 = std::min(tr_[u] + reach, kPortraitW - px(tok::edge));
    if (vx_[u] != INT_MIN && !under_[u])
        x1 = std::min(x1, (vx_[u] >> 6) - px(tok::gutter));
    int y = row_top(i), h = under_[u] ? value_top(i) : row_h(i);
    return Rect{std::max(0, px(tok::edge) - reach), y, x1, y + h}.intersect(window());
}

void Menu::render_press(Canvas& c, Fonts& f, int64_t now)
{
    if (press_rect().empty())
        return;
    RowInk ink;
    ink.glow = true;
    c.fill(c.clip(), tok::color_bgElevated);
    draw_row(c, f, styles(), press_, row_top(press_), row_h(press_), 0, ink, now);
}

uint64_t Menu::head_key() const
{
    uint64_t h = hash64(title_);
    for (size_t i = 0; i < (size_t)pin_; i++)
        h = hash64(i < values_.size() ? values_[i] : "", hash64(model_.items[i], h));
    for (int v : {pin_, win_y_, win_h_, bottom_px_, panel_h()})
        h = (h ^ (uint64_t)v) * 1099511628211ull;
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
    for (int i = pin_; scrolls_ && i < model_.count(); i++) {
        size_t u = (size_t)i;
        RowInk ink = list_ink(i, 256);
        uint64_t h = mix(1469598103934665603ull, hash64(model_.items[u]));
        h = block(style(h, row_style(sty, i)), row_b_[u]);
        h = mix(mix(h, (uint64_t)ink.text), (uint64_t)lay_ready_);
        h = mix(h, i == mark_ ? accent(ui_scheme()) : kWhite);
        if (vx_[u] != INT_MIN) {
            h = block(style(mix(h, hash64(values_[u])), value_style(sty, i)), val_b_[u]);
            h = mix(mix(mix(h, (uint64_t)(int64_t)vx_[u]), (uint64_t)ink.value), under_[u]);
            h = mix(h, i == edit_ ? accent(ui_scheme()) : kWhite);
        }
        for (const SubPart& p : sub_b_[u])
            h = block(mix(h, hash64(p.text)), p.b);
        if (swatch_row(i))
            h = mix(h, swatches_[(size_t)(i - lead_)]);
        out.push_back({h, y_[(size_t)(i - pin_)], y_[(size_t)(i - pin_) + 1]});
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
    for (int i = pin_; scrolls_ && i < model_.count(); i++) {
        size_t u = (size_t)i;
        int a = y_[(size_t)(i - pin_)], b = y_[(size_t)(i - pin_) + 1];
        if (b <= y0 || a >= y1)
            continue;
        bool still = line_row(i) || swatch_row(i);
        int t = still ? 256 : share(i, tok::type_dialogItem_alpha, tok::type_dialogItem_alphaDim);
        if (vx_[u] == INT_MIN) {
            add(a, b, t, -1, tr_[u], kPortraitW);
            continue;
        }
        int v = still || i == edit_ ? 256 : share(i, tok::settingsValueFocused, tok::settingsValueDim);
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
    if (!scrolls_ || read_only_ || i < pin_ || !swatch_row(i))
        return {};
    int pitch = px(sz().settingsPitch), side = row_style(styles(), i).px, x = px(tok::edge);
    int y = row_top(i) + (pitch - side) / 2;
    return Rect{x, y, x + side, y + side}.grow(2 * px(tok::focus_border));
}

Menu::At Menu::at() const
{
    if (!scrolls_)
        return {first_, 0, free_};
    int k = std::clamp(first_ - pin_, 0, (int)y_.size() - 2);
    return {first_, std::max(view_px(), 0) - y_[(size_t)k], free_};
}

ThumbMap Menu::edge_map() const
{
    return scrolls_ ? thumb_map(px_pos(win_y_), px_pos(bottom_px_), px_pos(win_h_), px_pos(total_)) : ThumbMap{};
}

bool Menu::grab(fx x, fx y, int64_t at, int64_t now)
{
    int was = view_px();
    caught_ = scroll_.grab(at);
    if (laid_ && view_px() != was)
        lay_rows();
    edge_.press(x, y, edge_map(), scroll_.pos(), fade_.at(now) > 0);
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
    vel_.add(at, y);
    int way = y < last_y_ ? 1 : y > last_y_ ? -1 : heading_;
    heading_ = edge_.on() ? heading_ : way;
    last_y_ = y;
    if (touch_ == Touch::Down) {
        int64_t dx = (int64_t)x - x0, dy = (int64_t)y - y0, slop = std_u(tok::touchSlop);
        if (dx * dx + dy * dy <= slop * slop)
            return false;
        touch_ = axis_of(dx, dy) == Axis::Horizontal ? Touch::Off : Touch::Drag;
        if (touch_ != Touch::Drag)
            return false;
        edge_.press(x0, y0, edge_map(), scroll_.pos(), false);
        if (edge_.begin(scroll_, edge_map(), x, y, at)) {
            heading_ = y > y0 ? 1 : -1;
            lay_rows();
        } else {
            scroll_.begin(y, at);
        }
        return true;
    }
    if (edge_.on() && !edge_.follow(scroll_, edge_map(), x)) {
        touch_ = Touch::Off;
        edge_.drop();
        scroll_.end_drag();
        return true;
    }
    int was = view_px();
    pos64 from = scroll_.pos();
    scroll_.drag(y, at);
    if (edge_.on()) {
        pos64 to = scroll_.map_aim(), by = to == scroll_.pos() ? to - from : to - scroll_.pos();
        heading_ = by > 0 ? 1 : by < 0 ? -1 : heading_;
    }
    return scrolled(was, now) || held_back();
}

bool Menu::release(fx y, int64_t at, int64_t now, bool stop)
{
    Touch was = std::exchange(touch_, Touch::Up);
    bool caught = std::exchange(caught_, false);
    bool edge = was == Touch::Drag && edge_.on(), lost = edge_.lost(scroll_);
    edge_.drop();
    if (was == Touch::Drag) {
        int px = view_px();
        vel_.add(at, y);
        if (stop || lost)
            scroll_.end_drag();
        else
            scroll_.release(now, vel_);
        if (laid_ && (edge || view_px() != px))
            lay_rows();
    }
    return caught || was == Touch::Drag || was == Touch::Off;
}

void Menu::drop_touch(int64_t now)
{
    bool edge = edge_dragging();
    if (std::exchange(touch_, Touch::Up) == Touch::Drag)
        scroll_.release(now, 0);
    scroll_.give_up();
    caught_ = false;
    edge_.drop();
    if (laid_ && edge)
        lay_rows();
}

bool Menu::advance(int64_t now)
{
    if (laid_ && edge_dragging() && !scroll_.moving()) {
        int was = view_px();
        scroll_.again();
        return scrolled(was, now);
    }
    if (laid_ && scroll_.late()) {
        int was = view_px();
        heading_ = scroll_.late_by() < 0 ? -1 : 1;
        scroll_.catch_up();
        return scrolled(was, now) || !scroll_.late();
    }
    if (!laid_ || !scroll_.moving())
        return false;
    if (int64_t v = scroll_.velocity())
        heading_ = v > 0 ? 1 : -1;
    int was = view_px();
    scroll_.step(now);
    return scrolled(was, now) || held_back() || !scroll_.moving();
}

void Menu::bound(int y0, int y1)
{
    pos64 lo = y0 <= 0 ? INT64_MIN : px_pos(y0), hi = y1 >= total_ ? INT64_MAX : px_pos(y1 - win_h_);
    scroll_.bound(std::min(lo, scroll_.pos()), std::max(hi, scroll_.pos()));
}

bool Menu::scrolled(int was, int64_t now)
{
    if (view_px() == was)
        return false;
    lay_rows();
    follow_focus(now);
    return true;
}

void Menu::follow_focus(int64_t now)
{
    int off = std::clamp(px64(scroll_.aim()), 0, total_ - win_h_), lo = -1, hi = -1;
    for (int i = pin_; i < model_.count(); i++) {
        size_t k = (size_t)(i - pin_);
        if (y_[k] < off || y_[k + 1] > off + win_h_)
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

bool Menu::row_by(int delta)
{
    if (!laid_)
        return false;
    int off = std::clamp(view_px(), 0, total_ - win_h_), to = off;
    int pitch = px(sz().settingsPitch), part = std::max(win_h_ - pitch, pitch);
    for (int d = delta; d > 0; d--) {
        auto it = std::upper_bound(y_.begin(), y_.end(), to);
        int next = it == y_.end() ? total_ : *it;
        to = next - to > win_h_ ? to + part : next;
    }
    for (int d = delta; d < 0; d++) {
        auto it = std::lower_bound(y_.begin(), y_.end(), to);
        int prev = it == y_.begin() ? 0 : *(it - 1);
        to = to - prev > win_h_ ? to - part : prev;
    }
    to = std::clamp(to, 0, total_ - win_h_);
    if (to == off)
        return false;
    scroll_.set(px_pos(to));
    heading_ = to > off ? 1 : -1;
    free_ = true;
    lay_rows();
    return true;
}

bool Menu::scroll_to(int first, int64_t now)
{
    int n = model_.count();
    if (scrolls_)
        return row_by(first - first_);
    if (shown_ >= n)
        return false;
    first = std::clamp(first, pin_, std::max(pin_, max_first_));
    if (first == first_)
        return false;
    if (first < first_ && first < lead_) {
        skip_ = INT_MAX;
        skip_row_ = first;
    }
    first_ = first;
    if (!swatches_.empty() || flow_ || first_ + shown_ - pin_ <= lead_ || first_ >= tail()) {
        free_ = true;
        return true;
    }
    int fr = std::clamp(list_.focus_row(), first_, std::min(first_ + shown_ - pin_, tail()) - 1);
    if (fr != list_.focus_row())
        list_.set_focus(fr, 0, now, false);
    return true;
}

bool Menu::readable(int i) const
{
    if (!laid_ || row_rect(i).empty())
        return false;
    return !scrolls_ || i < pin_ ||
           (row_top(i) + pad_ >= win_y_ && row_top(i) + row_h(i) - pad_ <= win_y_ + win_h_);
}

bool Menu::reveal_focus()
{
    if (!free_ || !swatches_.empty() || readable(list_.focus_row()))
        return false;
    if (dragging())
        return true;
    scroll_.stop();
    free_ = false;
    placed_focus_ = -1;
    return true;
}

bool Menu::runs_on(int i)
{
    if (!scroll_.returning())
        return false;
    int off = px64(scroll_.target());
    if (y_[(size_t)(i - pin_)] >= off && y_[(size_t)(i - pin_) + 1] <= off + win_h_)
        return true;
    scroll_.stop();
    return false;
}

bool Menu::step(int delta, int64_t now, bool hold)
{
    if (dragging())
        return false;
    if (scroll_.late() || (gliding() && !scroll_.returning()))
        scroll_.stop();
    if (read_only_)
        return scroll_to(first_ + delta, now);
    if (!hold && delta > 0 && tail_hidden_) {
        skip_++;
        return true;
    }
    if (!hold && delta < 0 && skip_ > 0 && (free_ || list_.focus_row() <= lead_)) {
        skip_--;
        free_ = true;
        return true;
    }
    int n = tail(), to = list_.focus_row() + delta;
    if (n < model_.count() && list_.focus_row() == n - 1) {
        if (delta > 0)
            return scroll_to(first_ + delta, now);
        bool cut = scrolls_ ? row_top(n - 1) < win_y_ : row_rect(n - 1).empty();
        if (free_ && cut && scroll_to(first_ + delta, now))
            return true;
    }
    bool above = lead_ > 0 && delta < 0 && !hold && to < lead_ && list_.focus_row() >= first_;
    if (above && scroll_to(first_ + delta, now))
        return true;
    if (reveal_focus())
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

int Menu::rows_in(int from, fx dy, bool notes) const
{
    int n = notes ? (int)nr_.size() : (int)h_.size(), k = 0;
    auto unit = [&](int r) {
        size_t q = (size_t)r;
        return fx_div(fx_int(notes ? nr_[q].h + nr_[q].g : h_[q]), ppu());
    };
    fx left = dy < 0 ? -dy : dy;
    if (dy >= 0)
        for (int i = std::max(from, 0); i < n && left >= unit(i); i++, k++)
            left -= unit(i);
    else
        for (int i = std::min(from, n) - 1; i >= 0 && left >= unit(i); i--, k--)
            left -= unit(i);
    return k;
}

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
    int py = fx_round(to_px(y)), nt = notes_top_;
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
        scroll_.drag(y, at);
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
    scroll_.begin(y, at);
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
