#include "list.h"

#include <algorithm>
#include <cstring>

#include "../core/curves.h"
#include "../core/gesture.h"
#include "../core/log.h"
#include "../core/prof.h"
#include "../lib/util.h"
#include "accent.h"
#include "hud.h"
#include "roles.h"
#include "rows.h"
#include "size.h"

namespace fd {

namespace {

constexpr int ms_of(fx t) { return t >> kFxBits; }

constexpr int kGlowMasks = 4;

Buffer glow_buf(0, 0);
Coverage glow_src, glow_dil;
std::vector<uint8_t> glow_masks[kGlowMasks];

void reset_row(Row& r)
{
    r.ncells = 0;
    r.count_line = r.accent = r.bold = r.ring = false;
    r.collection = r.lib_sub = r.song = r.inset = false;
    r.ring_lit = 0;
    r.thumbs = nullptr;
    r.primary.clear();
    r.secondary.clear();
    r.number.clear();
    r.trailing.clear();
    r.album.clear();
    r.album_px = 0;
    r.pair_hi = r.pair_lo = -1;
    r.listed = false;
    r.lines = {};
}

uint32_t row_key(const Row& r)
{
    uint64_t h = (uint64_t)r.kind | (uint64_t)r.accent << 4 | (uint64_t)r.bold << 5 | (uint64_t)r.song << 6 |
                 (uint64_t)r.collection << 7 | (uint64_t)r.lib_sub << 8 | (uint64_t)r.count_line << 9 |
                 (uint64_t)r.ring << 10 | (uint64_t)(r.accent && accent_off()) << 11 | (uint64_t)r.inset << 12;
    for (const std::string* s : {&r.primary, &r.secondary, &r.album, &r.number, &r.trailing})
        h = hash64(*s, h);
    return (uint32_t)(h ^ h >> 32) | 1u;
}

}

void glow_text_room(std::vector<GlowText>& out, size_t n)
{
    while (out.size() < n) {
        out.emplace_back();
        out.back().s.reserve(kRunReserve);
    }
}

void glow_line(GlowText& t, const std::string& s, size_t b, size_t e)
{
    bool own = (b == 0 && e == s.size()) || bidi_plain(s, Dir::Auto);
    if (own)
        t.s.assign(s, b, e - b);
    else
        t.s.assign(s);
    t.b = own ? 0 : b;
    t.e = own ? 0 : e;
}

void glow_run(GlyphRun& r, Fonts& f, const GlowText& t) { line_run(r, f, t.st, t.s, t.b, t.e); }

void copy_glow_text(const std::vector<GlowText>& src, size_t n, std::vector<GlowText>& out)
{
    glow_text_room(out, n);
    for (size_t i = 0; i < n; i++)
        out[i] = src[i];
}

int grown_line_px()
{
    constexpr fx kTall = std::max({tok::type_listCollection_size, tok::type_listSong_size,
                                   tok::type_listPlaylist_size, tok::type_listPrimary_size});
    return face_box(px(kTall));
}

void reserve_press_glow()
{
    int r = px(tok::pressGlowDilate) + px(tok::pressGlow);
    auto area = [r](int w, int h) { return (size_t)(w + 2 * r) * (size_t)(h + 2 * r); };
    size_t n = std::max(area(kPortraitW, px(tok::rowCollection) + (kRowLines - 1) * grown_line_px()),
                        area(kPortraitW - px(tok::detailTextX), px(tok::detailRow)));
    auto fill = [n](std::vector<uint8_t>& v) {
        v.assign(n, 0);
        v.clear();
    };
    glow_buf.pix.assign(n, Buffer::T{});
    glow_buf.pix.clear();
    fill(glow_src.rot);
    fill(glow_dil.rot);
    for (std::vector<uint8_t>& m : glow_masks)
        fill(m);
    reserve_cover_scratch(n, (size_t)std::max(2 * (kPortraitW + 4 * r + 1), 3 * (kPortraitW + 2 * r)));
}

GlowMask& GlowMask::operator=(const GlowMask& o)
{
    if (this != &o) {
        take(o.rot.size());
        w = o.w;
        h = o.h;
        rot = o.rot;
    }
    return *this;
}

void GlowMask::take(size_t n)
{
    if (rot.capacity() >= n)
        return;
    std::vector<uint8_t>* best = nullptr;
    for (std::vector<uint8_t>& m : glow_masks)
        if (m.capacity() >= n && (!best || m.capacity() < best->capacity()))
            best = &m;
    if (!best)
        return;
    rot.clear();
    best->swap(rot);
}

void GlowMask::drop()
{
    w = h = 0;
    rot.clear();
    for (std::vector<uint8_t>& m : glow_masks)
        if (m.capacity() < rot.capacity())
            m.swap(rot);
    std::vector<uint8_t>().swap(rot);
}

void ListView::attach(const ListModel* m, fx pitch, fx top, fx bottom, fx collapse)
{
    m_ = m;
    pitch_ = pitch;
    top_ = top;
    bottom_ = bottom;
    collapse_ = collapse;
    int n = (int)((bottom - top + collapse + pitch - 1) / pitch) + 2;
    slots_.assign((size_t)n, Row{});
    row_ = col_ = 0;
    prev_row_ = was_row_ = -1;
    scroll_.set(0);
    table_start();
    sync_limit();
    clamp_focus();
    alpha_in_.set(kOne);
    alpha_out_.set(0);
    press_.reset();
    invalidate();
    table_view(0);
}

void ListView::set_fonts(Fonts* f, RowMeasure m)
{
    fonts_ = f;
    measure_ = std::move(m);
    table_start();
    if (!m_)
        return;
    table_view(hold_row());
    sync_limit();
}

void ListView::set_bottom(fx bottom)
{
    if (bottom == bottom_)
        return;
    bottom_ = bottom;
    refit();
}

void ListView::set_top(fx top)
{
    if (top == top_)
        return;
    top_ = top;
    refit();
}

void ListView::refit()
{
    if (!pitch_)
        return;
    size_t n = (size_t)((bottom_ - top_ + collapse_ + pitch_ - 1) / pitch_) + 2;
    if (n > slots_.size())
        slots_.resize(n);
    int count = m_ ? m_->count() : 0;
    pos64 view = bottom_ - top_;
    scroll_.fit(row_top(count) - view, row_ < count ? row_top(row_ + 1) - view : 0, INT64_MAX);
    invalidate();
}

void ListView::sync_limit()
{
    int n = m_ ? m_->count() : 0;
    scroll_.set_limit(row_top(n) - (bottom_ - top_));
}

void ListView::clamp_focus()
{
    int n = m_ ? m_->count() : 0;
    if (n == 0) {
        row_ = col_ = 0;
        return;
    }
    row_ = std::clamp(row_, 0, n - 1);
    col_ = std::clamp(col_, 0, std::max(0, m_->cells(row_) - 1));
}

void ListView::invalidate()
{
    gen_++;
    for (Row& r : slots_)
        r.index = -1;
    table_fit();
}

void ListView::refill(int row)
{
    for (Row& r : slots_)
        if (r.index == row)
            r.index = -1;
    auto same = [&](const RowLate& w) { return w.row == row; };
    late_.erase(std::remove_if(late_.begin(), late_.end(), same), late_.end());
    if (row >= 0 && (size_t)row < keys_.size() && keys_[(size_t)row]) {
        keys_[(size_t)row] = 0;
        if (!owed_)
            table_ns_ = 0;
        owed_++;
    }
}

bool ListView::keep_motion(const ListModel* m, int was, uint64_t key)
{
    int r = 0, c = 0;
    if (!scroll_.moving() || !key || m->count() < was || !m->find(key, r, c) || r != row_ || c != col_)
        return false;
    pos64 at = row_top(row_);
    m_ = m;
    table_start();
    scroll_.shift(row_top(row_) - at);
    sync_limit();
    invalidate();
    table_view(hold_row());
    return true;
}

void ListView::reset_model(const ListModel* m, int64_t, uint64_t key)
{
    pos64 at = row_top(row_), screen = at - scroll_.pos_in();
    int r = 0, c = 0;
    m_ = m;
    bool found = key && m_->find(key, r, c);
    table_start();
    bool carried = found && scroll_.shift(row_top(r) - at);
    if (carried) {
        aim_row_ += r - row_;
        reach_row_ += r - row_;
    }
    sync_limit();
    if (found) {
        row_ = r;
        col_ = c;
        if (!carried)
            scroll_.set(row_top(row_) - screen);
    } else {
        clamp_focus();
        scroll_.set(scroll_.pos());
    }
    prev_row_ = -1;
    down_row_ = was_row_ = -1;
    press_.reset();
    glow_.clear();
    back_glow_.clear();
    invalidate();
    table_view(hold_row());
}

pos64 ListView::grown_top(int row) const
{
    int n = std::min(row, (int)add_.size()), b = n >> 6;
    pos64 y = (pos64)row * pitch_ + pre_[(size_t)b];
    for (int r = b << 6; r < n; r++)
        y += add_[(size_t)r];
    return y;
}

int ListView::row_of(pos64 c) const
{
    if (pitch_ <= 0)
        return -1;
    if (add_.empty() || c < 0)
        return (int)(c / pitch_);
    int lo = 0, hi = (int)pre_.size() - 1;
    while (lo < hi) {
        int mid = (lo + hi + 1) / 2;
        if ((pos64)(mid << 6) * pitch_ + pre_[(size_t)mid] <= c)
            lo = mid;
        else
            hi = mid - 1;
    }
    int r = lo << 6, n = (int)add_.size();
    pos64 y = (pos64)r * pitch_ + pre_[(size_t)lo];
    for (; r < n && y + pitch_ + add_[(size_t)r] <= c; r++)
        y += pitch_ + add_[(size_t)r];
    return r < n ? r : n + (int)((c - y) / pitch_);
}

int ListView::row_from(pos64 c) const
{
    if (pitch_ <= 0)
        return 0;
    if (add_.empty())
        return (int)((c + pitch_ - 1) / pitch_);
    int r = row_of(c);
    return row_top(r) < c ? r + 1 : r;
}

int ListView::first_visible() const
{
    return paint_ ? std::max(0, row_of(paint_lo_ - lift())) : first_at(scroll_.pos());
}

int ListView::first_at(pos64 off) const { return std::max(0, row_of(off - lift_at(off))); }

int ListView::first_drawn() const
{
    return std::max(0, row_of((paint_ ? paint_lo_ : scroll_.pos()) - lift() - above_));
}

int ListView::last_visible() const { return last_at(paint_ ? paint_hi_ - (bottom_ - top_) : scroll_.pos()); }

int ListView::last_at(pos64 off) const
{
    int n = m_ ? m_->count() : 0;
    pos64 end = off + (bottom_ - top_);
    return std::min(n - 1, row_of(end - 1));
}

int ListView::share_row() const
{
    pos64 room = std::max<pos64>(scroll_.base(), kOne), at = std::clamp<pos64>(scroll_.pos(), 0, room);
    pos64 off = at + (pos64)(bottom_ - top_) * (at >> kFxBits) / (room >> kFxBits);
    return std::min(first_at(off), (m_ ? m_->count() : 0) - 1);
}

int ListView::hold_row() const
{
    if (!pitch_)
        return row_;
    return row_ >= first_visible() && row_ <= last_visible() ? row_ : first_visible();
}

namespace {

fx grown(const RowLines& l)
{
    int grow = l.add[0] + l.add[1];
    return grow ? fx_div(fx_int(grow), ppu()) : 0;
}

}

void ListView::table_start()
{
    keys_.clear();
    lines_.clear();
    add_.clear();
    pre_.clear();
    late_.clear();
    late_at_ = kLateRows;
    owed_ = 0;
    table_ns_ = 0;
    table_ver_++;
    if (!fonts_ || !m_)
        return;
    keys_.assign((size_t)m_->count(), 0u);
    owed_ = (int)keys_.size();
    ready_ = fonts_->faces_ready();
    bold_ = accent_off();
}

void ListView::table_fit()
{
    size_t n = fonts_ && m_ ? (size_t)m_->count() : 0, was = keys_.size();
    if (!fonts_ || !m_ || n == was)
        return;
    for (size_t r = n; r < was; r++)
        owed_ -= !keys_[r];
    if (!owed_ && n > was)
        table_ns_ = 0;
    owed_ += n > was ? (int)(n - was) : 0;
    keys_.resize(n, 0u);
    table_ver_++;
    lo_ = std::min(lo_, (int)n - 1);
    hi_ = std::min(hi_, (int)n);
    if (lines_.empty())
        return;
    lines_.resize(n);
    add_.resize(n, 0);
    pre_.assign(n / 64 + 1, 0);
    pos64 s = 0;
    for (size_t r = 0; r < n; r++) {
        if (!(r & 63))
            pre_[r >> 6] = s;
        s += add_[r];
    }
    if (!(n & 63))
        pre_[n >> 6] = s;
}

void ListView::table_view(int anchor)
{
    table_fit();
    late_.clear();
    late_at_ = kLateRows;
    if (!owed_ || !pitch_)
        return;
    int n = (int)keys_.size();
    lo_ = std::min(row_, n) - 1;
    hi_ = std::min(row_, n);
    table_rows(first_drawn(), last_visible(), anchor);
}

void ListView::table_rows(int from, int to, int anchor)
{
    table_fit();
    if (!owed_)
        return;
    pos64 shift = 0, aim = 0, reach = 0;
    bool moved = false;
    for (int r = std::max(0, from), last = std::min(to, (int)keys_.size() - 1); r <= last; r++)
        if (!keys_[(size_t)r])
            moved = table_row(r, anchor, shift, aim, reach) || moved;
    if (moved)
        table_settle(shift, aim, reach);
}

bool ListView::table_epoch(int64_t now)
{
    if (!fonts_ || ready_ || !fonts_->faces_ready())
        return false;
    ready_ = true;
    std::fill(keys_.begin(), keys_.end(), 0u);
    if (!owed_)
        table_ns_ = 0;
    owed_ = (int)keys_.size();
    table_view(hold_row());
    view_ver_++;
    table_at_ = now;
    return true;
}

bool ListView::table_step(int64_t now)
{
    bool epoch = table_epoch(now);
    return table_slice(now) || epoch;
}

bool ListView::table_slice(int64_t now)
{
    table_fit();
    if (!owed_ || drag_ || !pitch_)
        return false;
    int n = (int)keys_.size(), anchor = first_visible();
    int64_t v = scroll_.velocity(), t0 = prof::mono_ns(), t1 = t0;
    pos64 shift = 0, aim = 0, reach = 0;
    uint32_t was = view_ver_;
    bool moved = false, again = false;
    while (owed_ > 0 && t1 - t0 < kWarmPassNs) {
        bool all = lo_ < 0 && hi_ >= std::min(anchor, n),
             near = lo_ >= 0 && lo_ < anchor && anchor - lo_ > late_at_;
        if (!late_.empty() && (all || near)) {
            late_at_ = near ? 2 * (anchor - lo_) : late_at_;
            moved = table_land(anchor, shift, aim, reach) || moved;
            t1 = prof::mono_ns();
            continue;
        }
        if (lo_ < 0 && hi_ >= n) {
            if (again)
                break;
            again = true;
            lo_ = std::min(row_, n) - 1;
            hi_ = std::min(row_, n);
        }
        bool up = lo_ >= 0 && (hi_ >= n || (v ? v < 0 : row_ - lo_ < hi_ - row_));
        int r = up ? lo_-- : hi_++;
        if (keys_[(size_t)r])
            continue;
        reset_row(scratch_);
        m_->fill(r, scratch_);
        RowLines l = table_lines(r, scratch_);
        uint32_t key = row_key(scratch_);
        if (r < anchor && grown(l) != (add_.empty() ? 0 : add_[(size_t)r]))
            late_.push_back({r, key, l});
        else
            moved = table_put(r, l, key, anchor, shift, aim, reach) || moved;
        t1 = prof::mono_ns();
    }
    table_ns_ += t1 - t0;
    if (moved)
        table_settle(shift, aim, reach);
    if (!owed_ && log_info_on())
        log_info("funeos: list table %zu rows, %.1f ms\n", keys_.size(), (double)table_ns_ / 1e6);
    if (view_ver_ == was)
        return false;
    table_at_ = now;
    return true;
}

bool ListView::table_row(int row, int anchor, pos64& shift, pos64& aim, pos64& reach)
{
    reset_row(scratch_);
    m_->fill(row, scratch_);
    return table_put(row, table_lines(row, scratch_), row_key(scratch_), anchor, shift, aim, reach);
}

RowLines ListView::table_lines(int row, const Row& r)
{
    RowLines l;
    if (!(box_row && row == 0)) {
        if (measure_)
            measure_(*fonts_, row, r, l);
        else
            list_row_lines(*fonts_, r, l);
    }
    return l;
}

bool ListView::table_land(int anchor, pos64& shift, pos64& aim, pos64& reach)
{
    bool moved = false;
    for (const RowLate& w : late_)
        if ((size_t)w.row < keys_.size() && !keys_[(size_t)w.row])
            moved = table_put(w.row, w.l, w.key, anchor, shift, aim, reach) || moved;
    std::vector<RowLate>().swap(late_);
    return moved;
}

bool ListView::table_put(int row, const RowLines& l, uint32_t key, int anchor, pos64& shift, pos64& aim, pos64& reach)
{
    if (!keys_[(size_t)row])
        owed_--;
    keys_[(size_t)row] = key;
    bool laid = l.n[0] > 1 || l.n[1] > 1 || l.add[0] || l.add[1] || l.end[0] != kWholeLine || l.end[1] != kWholeLine;
    if (lines_.empty() && !laid)
        return false;
    if (lines_.empty()) {
        lines_.assign(keys_.size(), RowLines{});
        add_.assign(keys_.size(), 0);
        pre_.assign(keys_.size() / 64 + 1, 0);
    }
    for (Row& s : slots_)
        if (s.index == row && s.gen == gen_) {
            s.lines = l;
            s.album_px = 0;
        }
    if (!memcmp(&lines_[(size_t)row], &l, sizeof l))
        return false;
    lines_[(size_t)row] = l;
    table_ver_++;
    fx u = grown(l);
    pos64 d = (pos64)u - add_[(size_t)row];
    if (!d)
        return false;
    if ((scroll_.animating() || scroll_.owes()) && (row < aim_row_ || scroll_.to_end()))
        aim += d;
    if (scroll_.animating() && row < reach_row_)
        reach += d;
    add_[(size_t)row] = u;
    for (size_t b = (size_t)row / 64 + 1; b < pre_.size(); b++)
        pre_[b] += d;
    if (row < anchor)
        shift += d;
    if (row < anchor || row <= last_at(scroll_.pos() + shift))
        view_ver_++;
    return true;
}

void ListView::table_settle(pos64 shift, pos64 aim, pos64 reach)
{
    scroll_.carry(shift, aim, reach);
    sync_limit();
}

bool ListView::settle_view(bool take)
{
    if (fonts_ && !paint_ && bold_ != accent_off()) {
        bold_ = accent_off();
        invalidate();
    }
    if (!m_ || keys_.empty())
        return false;
    uint32_t ver;
    do {
        ver = table_ver_;
        for (int r = first_drawn(), last = last_visible(); r <= last; r++)
            slot(r);
    } while (ver != table_ver_);
    bool moved = view_ver_ != view_drawn_;
    if (!paint_ && take)
        view_drawn_ = view_ver_;
    return moved;
}

void ListView::set_view(pos64 off)
{
    pos64 place = row_top(row_) - off;
    scroll_.set(off);
    table_view(hold_row());
    for (pos64 was = -1; scroll_.pos() != row_top(row_) - place && scroll_.pos() != was;) {
        was = scroll_.pos();
        scroll_.set(row_top(row_) - place);
        table_view(hold_row());
    }
}

bool ListView::slow() const
{
    int64_t v = scroll_.velocity();
    return (v < 0 ? -v : v) < (int64_t)(bottom_ - top_);
}

AskRows ListView::asks(bool bottom_first, bool above, int ahead, int budget) const
{
    AskRows a;
    int n = m_ ? m_->count() : 0, first = first_visible(), last = last_visible();
    if (last < first)
        return a;
    int room = budget - (last - first + 1);
    auto add = [&](int r, int k) {
        if (r < 0 || r >= n || room <= 0 || a.n == AskRows::kMax)
            return false;
        a.row[a.n] = r;
        a.rank[a.n++] = k;
        room--;
        return true;
    };
    bool fling = scroll_.flinging(), down = fling ? scroll_.velocity() > 0 : bottom_first;
    int lo = 1, hi = 0;
    a.edge = down ? last : first;
    if (fling) {
        pos64 at = down ? std::max(scroll_.rest(), scroll_.pos()) : std::min(scroll_.rest(), scroll_.pos());
        int rf = first_at(at), rl = last_at(at);
        a.from = down ? rf : rl;
        a.step = down ? 1 : -1;
        a.lead = std::max(0, std::min(last, rl) - std::max(first, rf) + 1);
        a.edge = down ? std::min(last, rf - 1) : std::max(first, rl + 1);
        lo = down ? rf : rf - 1;
        hi = down ? rl + 1 : rl;
        for (int i = a.lead; i <= rl - rf + 1; i++)
            add(a.from + a.step * i, a.lead + a.n);
    }
    a.base = a.lead + a.n;
    int k = a.base + (last - first + 1) - a.lead;
    if (slow())
        for (int i = 1; i <= ahead; i++) {
            int r = (fling ? !down : above) ? first - i : last + i;
            if ((r < lo || r > hi) && add(r, k))
                k++;
        }
    return a;
}

void ListView::log_fling(const char* name)
{
    if (landed_ >= 0 && log_info_on())
        log_info("funeos: %s fling rest row %d landed %d%s\n", name, fling_rest_, landed_, grabbed_ ? " grabbed" : "");
    landed_ = -1;
}

fx ListView::row_alpha(int row, int64_t now, fx focused, fx other) const
{
    for (const Row& s : slots_)
        if (s.index == row && s.gen == gen_) {
            s.pair_hi = focused;
            s.pair_lo = other;
            break;
        }
    if (rest_ && rest_fade_ < 0)
        return row == step_row_ ? fx_lerp(other, focused, step_t_) : row == rest_row_ ? focused : other;
    now = rest_ ? rest_fade_ : now;
    if (row == row_)
        return fx_lerp(other, focused, alpha_in_.at(now));
    if (row == prev_row_)
        return fx_lerp(other, focused, alpha_out_.at(now));
    return other;
}

fx ListView::row_flat(int row, fx a) const
{
    for (const Row& s : slots_)
        if (s.index == row && s.gen == gen_) {
            s.pair_hi = s.pair_lo = a;
            break;
        }
    return a;
}

void ListView::set_focus(int row, int col, int64_t now, bool animate)
{
    was_row_ = -1;
    int n = m_ ? m_->count() : 0;
    if (n == 0)
        return;
    row = std::clamp(row, 0, n - 1);
    col = std::clamp(col, 0, std::max(0, m_->cells(row) - 1));
    if (row == row_ && col == col_)
        return;
    int a = ms_of(tok::motion_focusAlpha);
    if (row != row_) {
        fx was = alpha_in_.at(now);
        prev_row_ = row_;
        alpha_out_.run(now, was, 0, animate ? a : 0, Curve::Linear);
        alpha_in_.run(now, 0, kOne, animate ? a : 0, Curve::Linear);
    } else {
        focus_at_ = now;
    }
    row_ = row;
    col_ = col;
    if (press_rows && (press_.held() || press_.key)) {
        press_.focus(item(row, col), pressable(row, col), now);
        if (press_.key && pressable(row, col) && slot(row).kind == Row::Item)
            arm_glow(row, now);
    }
}

bool ListView::move(int delta, int64_t now)
{
    int n = m_ ? m_->count() : 0;
    if (n == 0)
        return false;
    int r = row_, c = col_;
    if (delta > 0) {
        if (c + 1 < m_->cells(r))
            c++;
        else if (r + 1 < n) {
            r++;
            c = 0;
        } else
            return false;
    } else {
        if (c > 0)
            c--;
        else if (r > 0) {
            r--;
            c = std::max(0, m_->cells(r) - 1);
        } else if (scroll_.target() > 0) {
            ensure_visible(now);
            return true;
        } else
            return false;
    }
    set_focus(r, c, now, true);
    ensure_visible(now);
    return true;
}

bool ListView::move_row(int delta, int64_t now)
{
    int n = m_ ? m_->count() : 0;
    int r = std::clamp(row_ + delta, 0, std::max(0, n - 1));
    if (n == 0 || r == row_)
        return false;
    set_focus(r, std::min(col_, std::max(0, m_->cells(r) - 1)), now, true);
    ensure_visible(now);
    return true;
}

bool ListView::move_col(int delta, int64_t now)
{
    int n = m_ ? m_->count() : 0;
    if (n == 0)
        return false;
    int c = std::clamp(col_ + delta, 0, std::max(0, m_->cells(row_) - 1));
    if (c == col_)
        return false;
    set_focus(row_, c, now, true);
    ensure_visible(now);
    return true;
}

bool ListView::page_by(int dir, int64_t now)
{
    int n = m_ ? m_->count() : 0, k = 0;
    pos64 view = bottom_ - top_, h = 0;
    if (n && dir > 0)
        table_rows(row_, last_at(row_top(row_)), first_at(scroll_.pos()));
    else if (n)
        table_rows(row_of(row_top(row_ + 1) - view), row_, first_at(scroll_.pos()));
    for (int r = row_; r >= 0 && r < n && h + row_h(r) <= view; r += dir, k++)
        h += row_h(r);
    return move_row(dir * std::max(1, k), now);
}

bool ListView::to_top(int64_t now)
{
    if (!m_ || m_->count() == 0 || (row_ == 0 && col_ == 0 && scroll_.pos() == 0 && !scroll_.moving()))
        return false;
    set_focus(0, 0, now, false);
    if (scroll_.pos() > tok::motion_jumpScrollCut)
        scroll_.set(tok::motion_jumpScrollCut);
    scroll_to(now, 0, 0, ms_of(tok::motion_scroll), Curve::EaseIn);
    return true;
}

void ListView::scroll_to(int64_t now, pos64 to, int row, int ms, Curve c)
{
    if (to > scroll_.pos()) {
        pos64 at = row_top(row);
        table_rows(first_at(to), std::min(row - 1, last_at(to)), first_at(scroll_.pos()));
        to += row_top(row) - at;
    }
    aim_row_ = row;
    slid_ = false;
    scroll_.animate(now, to, ms, c);
}

void ListView::ensure_visible(int64_t now)
{
    if (m_ && row_ >= 0 && row_ < m_->count())
        slot(row_);
    scroll_into(row_, now);
}

bool ListView::lift_focus(fx y, int64_t now)
{
    pos64 top = row_top(row_), off = scroll_.target();
    pos64 by = (pos64)top_ + top + row_h(row_) - off - y;
    if (by - (top - off) > tok::gutter)
        return false;
    by = std::min(by, top - off);
    if (!m_ || row_ >= m_->count() || by <= 0)
        return false;
    aim_row_ = reach_row_ = row_from(off + by);
    scroll_.lift(now, row_top(aim_row_) - off, ms_of(tok::motion_scroll), Curve::EaseIn);
    return true;
}

void ListView::focus_after_scroll(int64_t now)
{
    int n = m_ ? m_->count() : 0;
    if (n == 0)
        return;
    pos64 off = scroll_.aim();
    pos64 view = bottom_ - top_;
    pos64 top = row_top(row_);
    pos64 band = off - lift_at(off);
    if (top >= band && top + row_h(row_) <= off + view)
        return;
    int first = row_from(band);
    int last = row_of(off + view) - 1;
    if (last < first)
        last = first;
    int r = std::clamp(top < band ? first : last, 0, n - 1);
    set_focus(r, std::min(col_, std::max(0, m_->cells(r) - 1)), now, false);
}

int ListView::col_at(fx x) const
{
    if (cell_x.empty())
        return 0;
    for (size_t i = 0; i < cell_x.size(); i++)
        if (x >= cell_x[i] && x < cell_x[i] + kept_u(cell_w))
            return (int)i;
    return -1;
}

fx ListView::hit_h(int row, bool& box, bool& line)
{
    box = box_row && row == 0;
    line = !box && !cell_x.empty() && m_->cells(row) == 1 && slot(row).kind != Row::Grid;
    return box ? box_h : line ? sz().rowHeight + (fx)(row_h(row) - pitch_) : cell_h;
}

int ListView::hit(fx x, fx y, int& col, bool& ring)
{
    int n = m_ ? m_->count() : 0;
    if ((pos64)y < (pos64)top_ - lift() || y >= bottom_ || n == 0)
        return -1;
    pos64 c = (pos64)(y - top_) + scroll_.pos();
    int r = row_of(c);
    if (c < 0 || r < 0 || r >= n)
        return -1;
    bool box, line;
    fx h = hit_h(r, box, line);
    col = box || line ? 0 : col_at(x);
    if (col < 0 || col >= m_->cells(r) || (h && c - row_top(r) >= h) || (box && (x < box_l || x >= box_r)))
        return -1;
    const Row& at = slot(r);
    ring = at.collection && at.ring && std::abs((int64_t)x - tok::rowPlayRingX) * 2 <= tok::rowPlayRing;
    if (ring_r > 0 && (at.ring || !ring_rows))
        ring = ring || ring_in(r, x, y, ring_x, ring_y, ring_r);
    return r;
}

bool ListView::ring_in(int row, fx x, fx y, int rx, int ry, int rr) const
{
    int64_t dx = px(x) - rx, dy = px(y) - row_px(row) - ry;
    return dx * dx + dy * dy <= (int64_t)rr * rr;
}

void ListView::press(fx x, fx y, int64_t at, int64_t now, int row, bool late)
{
    bool flung = scroll_.flinging();
    bool caught = caught_ = scroll_.grab(at);
    if (flung) {
        landed_ = first_visible();
        grabbed_ = true;
    }
    down_ = true;
    drag_ = false;
    down_x_ = x;
    down_y_ = y;
    vel_.clear();
    vel_.add(at, y);
    down_row_ = was_row_ = -1;
    edge_.press(x, y, thumb_map(*this), scroll_.pos() - collapse_, thumb_shown);
    start_.press(x, y, at, caught && !late && !edge_.near());
    if (caught || edge_.on_thumb())
        return;
    int col = 0;
    bool ring = false;
    int r = row == kByPlace ? hit(x, y, col, ring) : row;
    if (r < 0)
        return;
    down_row_ = r;
    down_col_ = col;
    ring_down_ = ring;
    int wr = row_, wc = col_;
    set_focus(r, col, now, true);
    was_row_ = wr;
    was_col_ = wc;
    if (press_rows && pressable(r, col)) {
        press_.down(item(r, col), now);
        if (slot(r).kind == Row::Item && !ring_down_)
            arm_glow(r, now);
    }
}

void ListView::unpress_focus(int64_t now)
{
    if (was_row_ < 0)
        return;
    set_focus(was_row_, was_col_, now, false);
    alpha_in_.set(kOne);
    alpha_out_.set(0);
    focus_at_ = std::min<int64_t>(focus_at_, now - 1);
}

void ListView::move_touch(fx x, fx y, int64_t at, int64_t now)
{
    if (!down_)
        return;
    vel_.add(at, y);
    if (edge_.on() && !edge_.follow(scroll_, thumb_map(*this), x)) {
        down_ = drag_ = false;
        edge_.drop();
        scroll_.end_drag();
        return;
    }
    DragStart::Step step = start_.move(x, y, at, drag_);
    if (step == DragStart::Step::Wait)
        return;
    if (step != DragStart::Step::Follow) {
        press_.slop_cancel(now);
        if (glow_.key() == down_row_)
            glow_.clear();
        if (step == DragStart::Step::Aside) {
            down_ = drag_ = false;
            scroll_.end_drag();
            return;
        }
        drag_ = true;
        was_row_ = -1;
        if (step == DragStart::Step::Start) {
            if (!edge_.begin(scroll_, thumb_map(*this), x, y, at))
                scroll_.begin(y, at);
            return;
        }
        scroll_.begin(start_.y(), start_.ms());
    }
    scroll_.drag(y, at);
    focus_after_scroll(now);
}

bool ListView::release(fx x, fx y, int64_t at, int64_t now, int& tap_row, int& tap_col)
{
    if (!down_)
        return false;
    down_ = false;
    bool lost = edge_.lost(scroll_);
    edge_.drop();
    vel_.add(at, y);
    if (drag_) {
        drag_ = false;
        if (lost || start_.stops())
            scroll_.end_drag();
        else
            scroll_.release(now, vel_);
        landed_ = -1;
        if (scroll_.flinging())
            fling_rest_ = first_at(scroll_.rest());
        return false;
    }
    scroll_.end_drag();
    int64_t dx = (int64_t)x - down_x_, dy = (int64_t)y - down_y_;
    int64_t slop = std_u(tok::touchSlop);
    if (dx * dx + dy * dy > slop * slop || down_row_ < 0) {
        press_.slop_cancel(now);
        if (glow_.key() == down_row_)
            glow_.clear();
        return false;
    }
    press_.tap(now);
    was_row_ = -1;
    tap_row = down_row_;
    tap_col = down_col_;
    slid_ = false;
    bool was = scroll_.animating();
    scroll_into(tap_row, now);
    slid_ = !was && scroll_.animating();
    return true;
}

void ListView::scroll_into(int row, int64_t now)
{
    pos64 view = bottom_ - top_;
    pos64 off = scroll_.target();
    pos64 top = row_top(row), want = off;
    int at = row;
    if (top < off - lift_at(off) || (top == 0 && off > 0 && !first_docks)) {
        want = top || first_docks ? top + collapse_ : 0;
    } else if (top + row_h(row) > off + view) {
        want = top + row_h(row) - view;
        at = row + 1;
    }
    if (want != off)
        scroll_to(now, want, at, ms_of(tok::motion_scroll), Curve::EaseIn);
}

bool ListView::step(int64_t now)
{
    bool fl = scroll_.flinging(), line = scroll_.following();
    bool moved = scroll_.step(now);
    slid_ = slid_ && scroll_.animating();
    if (fl || line)
        focus_after_scroll(now);
    if (fl && !scroll_.flinging()) {
        landed_ = first_at(scroll_.target());
        grabbed_ = false;
    }
    return table_epoch(now) || moved;
}

bool ListView::animating(int64_t now) const
{
    return scroll_.moving() || focus_moving(now) || press_stale(now) || now <= table_at_;
}

bool ListView::focus_moving(int64_t now) const
{
    return now <= focus_at_ || !alpha_in_.done(now) || !alpha_out_.done(now);
}

Rect ListView::row_rect(int row, int pad) const { return row_band(row, pad, false); }

Rect ListView::row_band(int row, int pad, bool drawn) const
{
    int n = m_ ? m_->count() : 0;
    if (row < 0 || row >= n || row < (drawn ? first_drawn() : first_visible()) || row > last_visible())
        return {};
    int y0 = row_px(row), y1 = row_px(row + 1);
    return Rect{0, y0 - pad, kPortraitW, y1 + pad}.intersect(kScreen);
}

void ListView::held_rows(HeldRows& out, int64_t now) const { held_band(out, now, false); }

void ListView::held_band(HeldRows& out, int64_t now, bool drawn) const
{
    auto add = [&](Rect r) {
        if (!r.empty())
            out.push_back(r);
    };
    if (focus_moving(now))
        for (int r : {row_, prev_row_, down_row_})
            add(row_band(r, 0, drawn));
    for (const PressGlow* g : {&glow_, &back_glow_})
        if (g->live(now))
            add(row_band(g->key(), g->reach(), drawn));
}

void held_add(HeldRows& v, Rect r)
{
    if (r.empty())
        return;
    for (const Rect& o : v)
        if (o.x0 <= r.x0 && o.y0 <= r.y0 && o.x1 >= r.x1 && o.y1 >= r.y1)
            return;
    v.push_back(r);
}

void ListView::touch_rows(HeldRows& out, int64_t now) const
{
    int pad = std::max(glow_.reach(), back_glow_.reach());
    int on = press_.on.item < 0 ? -1 : press_.on.item / 4, back = press_.back.item < 0 ? -1 : press_.back.item / 4;
    int prev = focus_moving(now) ? prev_row_ : -1, down = down_ ? down_row_ : -1;
    for (int r : {row_, prev, down, glow_.key(), back_glow_.key()})
        held_add(out, row_rect(r, pad));
    int tile = art_rows || !cell_x.empty() ? std::max(pad, tile_glow_reach()) : pad;
    for (int r : {on, back})
        held_add(out, row_rect(r, tile));
}

void ListView::timed_rows(HeldRows& out, int64_t now) const
{
    held_band(out, now, true);
    int pad = std::max(glow_.reach(), back_glow_.reach());
    int tile = art_rows || !cell_x.empty() ? std::max(pad, tile_glow_reach()) : pad;
    for (const PressSlots::Slot* s : {&press_.on, &press_.back})
        if (s->item >= 0 && s->p.moving(now))
            held_add(out, row_band(s->item / 4, tile, true));
}

void ListView::accent_rows(HeldRows& out) const
{
    if (!m_ || m_->count() == 0 || pitch_ <= 0)
        return;
    int lo = first_drawn(), hi = last_visible();
    for (const Row& s : slots_)
        if (s.gen == gen_ && s.index >= lo && s.index <= hi && s.accent)
            held_add(out, row_band(s.index, 0, true));
}

void ListView::owe_rows(HeldRows& drawn, Rect body, HeldRows& out, int64_t now) const
{
    HeldRows all = std::move(drawn);
    drawn.clear();
    touch_rows(drawn, now);
    held_owe(std::move(all), drawn, body, out);
}

void held_owe(HeldRows all, const HeldRows& drawn, Rect body, HeldRows& out)
{
    all.insert(all.end(), drawn.begin(), drawn.end());
    std::sort(all.begin(), all.end(), [](const Rect& a, const Rect& b) { return a.y0 < b.y0; });
    for (const Rect& r : all) {
        Rect c = r.intersect(body);
        if (c.empty())
            continue;
        if (!out.empty() && c.y0 <= out.back().y1)
            out.back() = out.back().unite(c);
        else
            out.push_back(c);
    }
}

bool ListView::pressable(int row, int col)
{
    if (!m_ || row < 0 || row >= m_->count() || col < 0 || col >= m_->cells(row))
        return false;
    Row::Kind k = slot(row).kind;
    return k == Row::Item || k == Row::Grid;
}

bool ListView::press_stale(int64_t now) const
{
    int lo = first_drawn(), hi = last_visible();
    for (const PressSlots::Slot* s : {&press_.on, &press_.back})
        if (s->item >= 0 && s->item / 4 >= lo && s->item / 4 <= hi && press_.stale(s->item, now))
            return true;
    return false;
}

void ListView::key_down(int64_t now)
{
    if (!press_rows)
        return;
    ring_down_ = false;
    press_.key_down(item(row_, col_), pressable(row_, col_), now);
    if (pressable(row_, col_) && slot(row_).kind == Row::Item)
        arm_glow(row_, now);
}

void ListView::arm_glow(int row, int64_t now)
{
    if (back_glow_.key() == row)
        back_glow_.clear();
    if (glow_.key() >= 0 && glow_.key() != row)
        std::swap(glow_, back_glow_);
    glow_.down(row, now);
}

Row& ListView::slot(int row)
{
    if (row < 0 || row >= m_->count()) {
        outside_ = Row{};
        return outside_;
    }
    for (Row& r : slots_)
        if (r.index == row && r.gen == gen_) {
            r.hide = row == hide_title;
            return r;
        }
    int lo = first_drawn(), hi = last_visible();
    Row* pick = nullptr;
    int far = -1;
    for (Row& r : slots_) {
        if (r.gen != gen_ || r.index < 0) {
            pick = &r;
            break;
        }
        int d = r.index < lo ? lo - r.index : r.index > hi ? r.index - hi : -1;
        if (d > far) {
            far = d;
            pick = &r;
        }
    }
    if (!pick)
        pick = &slots_[0];
    pick->index = row;
    pick->gen = gen_;
    reset_row(*pick);
    m_->fill(row, *pick);
    pick->hide = row == hide_title;
    fills_++;
    if ((size_t)row < keys_.size()) {
        uint32_t key = row_key(*pick);
        pos64 shift = 0, aim = 0, reach = 0;
        if (keys_[(size_t)row] != key &&
            table_put(row, table_lines(row, *pick), key, first_at(scroll_.pos()), shift, aim, reach))
            table_settle(shift, aim, reach);
        if (!lines_.empty())
            pick->lines = lines_[(size_t)row];
    }
    return *pick;
}

int ListView::row_at(fx y) const
{
    int n = m_ ? m_->count() : 0;
    if (y < top_ || y >= bottom_ || n == 0)
        return -1;
    int r = row_of((pos64)(y - top_) + scroll_.pos());
    return r < n ? r : -1;
}

int ListView::bands(int* y, int max) const
{
    int n = 0, first = first_visible(), last = last_visible();
    y[n++] = px(top_);
    for (int r = first + 1; r <= last && n < max; r++) {
        int t = row_px(r);
        if (t > y[n - 1])
            y[n++] = t;
    }
    y[n] = std::max(px(bottom_), y[n - 1] + 1);
    y[0] = px(top_ - above_);
    return n;
}

PressGlow* ListView::glow(int row, int64_t now)
{
    if (row >= 0)
        press_draw(row, 0, now);
    if (glow_off_ || rest_)
        return nullptr;
    for (PressGlow* g : {&glow_, &back_glow_}) {
        int k = g->key();
        if (k >= 0 && !press_.framed(item(k, 0), now) && press_.lit(item(k, 0), now) == 0)
            g->clear();
    }
    for (PressGlow* g : {&glow_, &back_glow_})
        if (row >= 0 && row == g->key()) {
            g->level(press_.lit(item(row, 0), now));
            return g;
        }
    return nullptr;
}

static Rect glow_text_box(Fonts& f, const std::vector<GlowText>& t, size_t n, Rect clip, const Zoom& z)
{
    Rect box{};
    thread_local GlyphRun run = reserved_run();
    for (size_t i = 0; i < n; i++) {
        const GlowText& l = t[i];
        if (l.e)
            glow_run(run, f, l);
        int w64 = l.e ? run.width64 : f.width64(l.st, l.s.c_str());
        Rect r{l.x64 >> 6, l.base - f.ascent(l.st.px), ((l.x64 + w64 + 63) >> 6) + 1, l.base + f.descent(l.st.px)};
        box = box.empty() ? r : Rect{std::min(box.x0, r.x0), std::min(box.y0, r.y0), std::max(box.x1, r.x1),
                                     std::max(box.y1, r.y1)};
    }
    return z.rect(box).grow(1).intersect(z.rect(clip));
}

static uint64_t glow_text_sig(const std::vector<GlowText>& t, size_t n, Rect clip, const Zoom& z)
{
    uint64_t h = 1469598103934665603ull;
    auto mix = [&](uint64_t v) { h = (h ^ v) * 1099511628211ull; };
    for (size_t i = 0; i < n; i++) {
        const GlowText& l = t[i];
        for (uint64_t v : {hash64(l.s), (uint64_t)(l.x64 - clip.x0 * 64), (uint64_t)(l.base - clip.y0),
                           (uint64_t)l.st.px, (uint64_t)l.st.weight, (uint64_t)l.st.track64, (uint64_t)l.st.tcase,
                           (uint64_t)l.st.lay_px, (uint64_t)l.st.lay_track64, (uint64_t)l.b, (uint64_t)l.e})
            mix(v);
    }
    int zx = z.on() ? z.x64 - clip.x0 * 64 : 0, zy = z.on() ? z.y64 - clip.y0 * 64 : 0;
    for (int v : {clip.x1 - clip.x0, clip.y1 - clip.y0, z.s, zx, zy})
        mix((uint64_t)(uint32_t)v);
    return h | 1;
}

bool PressGlow::build(Fonts& f, const std::vector<GlowText>& t, size_t n, Rect clip, const Zoom& z)
{
    prof::Scope scope(prof::PressGlow);
    int d = px(dilate_), g = px(blur_);
    Rect zc = z.rect(clip), box = glow_text_box(f, t, n, clip, z);
    mask_.w = mask_.h = 0;
    mask_.rot.clear();
    if (box.empty())
        return true;
    box = box.grow(d);
    Buffer& b = glow_buf;
    b.w = box.x1 - box.x0;
    b.h = box.y1 - box.y0;
    b.pix.assign((size_t)b.w * b.h, Buffer::T{});
    Canvas bc(b.surface());
    bc.set_clip(Rect{zc.x0 - box.x0, zc.y0 - box.y0, zc.x1 - box.x0, zc.y1 - box.y0}.intersect(bc.clip()));
    Zoom bz{z.s, z.x64 - box.x0 * 64, z.y64 - box.y0 * 64};
    bool ok = true;
    thread_local GlyphRun run = reserved_run();
    for (size_t i = 0; i < n; i++) {
        const GlowText& l = t[i];
        int x64 = l.x64 - box.x0 * 64, y = l.base - box.y0;
        if (l.e)
            glow_run(run, f, l);
        ok = (l.e ? f.draw(bc, run, x64, y, kWhite, 256, bz)
                  : f.draw(bc, l.st, l.s.c_str(), x64, y, kWhite, 256, bz)) &&
             ok;
    }
    Coverage &src = glow_src, &dil = glow_dil;
    src.w = b.w;
    src.h = b.h;
    src.rot.resize((size_t)src.w * src.h);
    Surface sf = b.surface();
    for (int y = 0; y < src.h; y++) {
        const Buffer::T* s = &sf.at(0, y);
        uint8_t* o = src.rot.data() + src.index(0, y);
        for (int x = 0, w = src.w; x < w; x++) {
            uint32_t v = LiveF::unpack(s[x]);
            o[x] = (uint8_t)std::max({v >> 16 & 255, v >> 8 & 255, v & 255});
        }
    }
    dilate_coverage(src, d, dil);
    mask_.take((size_t)(dil.w + 2 * g) * (size_t)(dil.h + 2 * g));
    glow_coverage(dil, g, mask_, 0, g);
    ox_ = box.x0 - g - clip.x0;
    oy_ = box.y0 - g - clip.y0;
    return ok;
}

bool PressGlow::draw(Canvas& c, Fonts& f, const std::vector<GlowText>& t, size_t n, Rect clip, const Zoom& z,
                     int64_t now, int a)
{
    if (key_ < 0)
        return true;
    ended_ = ended(now);
    if (!n || ended_)
        return true;
    return paint(c, f, t, n, clip, z, alpha256(fx_mul(alpha_, level_at(now))) * a >> 8);
}

fx PressGlow::level_at(int64_t now) const
{
    int back = tok::motion_press >> kFxBits, ms = tok::motion_pressGlow >> kFxBits;
    auto rise = [&](int64_t when) {
        return curve(Curve::CubicOut, (fx)std::clamp<int64_t>((when - at_) * kOne / std::max(1, ms), 0, kOne));
    };
    if (level_ >= 0)
        return level_;
    if (fade_at_ >= 0)
        return fx_lerp(rise(fade_at_), 0, (fx)std::clamp<int64_t>((now - fade_at_) * kOne / back, 0, kOne));
    return rise(now);
}

bool PressGlow::raster(Canvas& c, Fonts& f, const std::vector<GlowText>& t, Rect clip)
{
    return key_ < 0 || t.empty() || paint(c, f, t, t.size(), clip, {}, 256);
}

Rect PressGlow::rect(Rect clip) const
{
    int pad = reach(), x = clip.x0 + ox_, y = clip.y0 + oy_;
    if (mask_.w <= 0)
        return {};
    return Rect{x, y, x + mask_.w, y + mask_.h}.intersect(Rect{clip.x0 - pad, clip.y0, clip.x1, clip.y1});
}

uint64_t PressGlow::name(Fonts& f, const std::vector<GlowText>& t, size_t n, Rect clip, Rect& r) const
{
    uint64_t h = glow_text_sig(t, n, clip, {});
    if (h == sig_) {
        r = rect(clip);
        return h;
    }
    int pad = reach();
    Rect box = glow_text_box(f, t, n, clip, {});
    r = box.empty() ? Rect{} : box.grow(pad).intersect(Rect{clip.x0 - pad, clip.y0, clip.x1, clip.y1});
    return h;
}

bool PressGlow::prepare(Fonts& f, const std::vector<GlowText>& t, size_t n, Rect clip, const Zoom& z)
{
    uint64_t h = glow_text_sig(t, n, clip, z);
    if (h == sig_)
        return true;
    uint32_t owed = f.owed_epoch(), misses = f.fallback_misses();
    bool ok = build(f, t, n, clip, z);
    sig_ = ok && f.owed_epoch() == owed && f.fallback_misses() == misses ? h : 0;
    return ok;
}

bool PressGlow::paint(Canvas& c, Fonts& f, const std::vector<GlowText>& t, size_t n, Rect clip, const Zoom& z,
                      int a)
{
    bool ok = prepare(f, t, n, clip, z);
    x_ = clip.x0 + ox_;
    y_ = clip.y0 + oy_;
    if (mask_.w <= 0)
        return ok;
    int pad = reach();
    Rect zc = z.rect(clip), keep = c.clip();
    c.set_clip(Rect{zc.x0 - pad, zc.y0, zc.x1, zc.y1}.intersect(keep));
    c.coverage(mask_.rot.data(), mask_.w, mask_.h, x_, y_, kWhite, a);
    c.set_clip(keep);
    return ok;
}

}
