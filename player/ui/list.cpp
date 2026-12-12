#include "list.h"

#include <algorithm>

#include "../core/curves.h"
#include "../core/gesture.h"
#include "../core/log.h"
#include "../lib/util.h"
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

}

void glow_text_room(std::vector<GlowText>& out, size_t n)
{
    while (out.size() < n) {
        out.emplace_back();
        out.back().s.reserve(kRunReserve);
    }
}

void copy_glow_text(const std::vector<GlowText>& src, size_t n, std::vector<GlowText>& out)
{
    glow_text_room(out, n);
    for (size_t i = 0; i < n; i++)
        out[i] = src[i];
}

void reserve_press_glow()
{
    int r = px(tok::pressGlowDilate) + px(tok::pressGlow);
    auto area = [r](int w, int h) { return (size_t)(w + 2 * r) * (size_t)(h + 2 * r); };
    size_t n = std::max(area(kPortraitW, px(tok::rowCollection)),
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
    reserve_cover_scratch(n, (size_t)(kPortraitW + 2 * r));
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
    sync_limit();
    clamp_focus();
    alpha_in_.set(kOne);
    alpha_out_.set(0);
    press_.reset();
    invalidate();
}

void ListView::set_bottom(fx bottom)
{
    if (bottom == bottom_)
        return;
    bottom_ = bottom;
    if (!pitch_)
        return;
    size_t n = (size_t)((bottom - top_ + collapse_ + pitch_ - 1) / pitch_) + 2;
    if (n > slots_.size())
        slots_.resize(n);
    int count = m_ ? m_->count() : 0;
    pos64 view = bottom_ - top_;
    scroll_.fit((pos64)count * pitch_ - view, row_ < count ? (pos64)(row_ + 1) * pitch_ - view : 0, INT64_MAX);
    invalidate();
}

void ListView::sync_limit()
{
    int n = m_ ? m_->count() : 0;
    scroll_.set_limit((pos64)n * pitch_ - (bottom_ - top_));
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
}

void ListView::refill(int row)
{
    for (Row& r : slots_)
        if (r.index == row)
            r.index = -1;
}

bool ListView::keep_motion(const ListModel* m, int was, uint64_t key)
{
    int r = 0, c = 0;
    if (!scroll_.moving() || !key || m->count() < was || !m->find(key, r, c) || r != row_ || c != col_)
        return false;
    m_ = m;
    sync_limit();
    invalidate();
    return true;
}

void ListView::reset_model(const ListModel* m, int64_t, uint64_t key)
{
    pos64 screen = (pos64)row_ * pitch_ - scroll_.pos_in();
    int was = row_, r = 0, c = 0;
    m_ = m;
    bool found = key && m_->find(key, r, c);
    bool carried = found && scroll_.shift((pos64)(r - was) * pitch_);
    sync_limit();
    if (found) {
        row_ = r;
        col_ = c;
        if (!carried)
            scroll_.set((pos64)row_ * pitch_ - screen);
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
}

int ListView::first_visible() const
{
    return paint_ ? (int)std::max<pos64>(0, (paint_lo_ - lift()) / pitch_) : first_at(scroll_.pos());
}

int ListView::first_at(pos64 off) const { return (int)std::max<pos64>(0, (off - lift_at(off)) / pitch_); }

int ListView::first_drawn() const
{
    return (int)std::max<pos64>(0, ((paint_ ? paint_lo_ : scroll_.pos()) - lift() - above_) / pitch_);
}

int ListView::last_visible() const { return last_at(paint_ ? paint_hi_ - (bottom_ - top_) : scroll_.pos()); }

int ListView::last_at(pos64 off) const
{
    int n = m_ ? m_->count() : 0;
    pos64 end = off + (bottom_ - top_);
    return std::min(n - 1, (int)((end - 1) / pitch_));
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
    if (rest_)
        return row == step_row_ ? fx_lerp(other, focused, step_t_) : row == rest_row_ ? focused : other;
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
            s.pair_hi = s.pair_lo = -1;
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
    return move_row(dir * (int)std::max<pos64>(1, (bottom_ - top_) / pitch_), now);
}

bool ListView::to_top(int64_t now)
{
    if (!m_ || m_->count() == 0 || (row_ == 0 && col_ == 0 && scroll_.pos() == 0 && !scroll_.moving()))
        return false;
    set_focus(0, 0, now, false);
    scroll_.animate(now, 0, ms_of(tok::motion_scroll), Curve::EaseIn);
    return true;
}

void ListView::ensure_visible(int64_t now) { scroll_into((pos64)row_ * pitch_, pitch_, now); }

bool ListView::lift_focus(fx y, int64_t now)
{
    pos64 top = (pos64)row_ * pitch_, off = scroll_.target();
    pos64 by = (pos64)top_ + top + pitch_ - off - y;
    if (by - (top - off) > tok::gutter)
        return false;
    by = std::min(by, top - off);
    if (!m_ || row_ >= m_->count() || by <= 0)
        return false;
    pos64 to = (off + by + pitch_ - 1) / pitch_ * pitch_;
    scroll_.lift(now, to - off, ms_of(tok::motion_scroll), Curve::EaseIn);
    return true;
}

void ListView::focus_after_scroll(int64_t now)
{
    int n = m_ ? m_->count() : 0;
    if (n == 0)
        return;
    pos64 off = scroll_.pos_in();
    pos64 view = bottom_ - top_;
    pos64 top = (pos64)row_ * pitch_;
    pos64 band = off - lift_at(off);
    if (top >= band && top + pitch_ <= off + view)
        return;
    int first = (int)((band + pitch_ - 1) / pitch_);
    int last = (int)((off + view) / pitch_) - 1;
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
    return box ? box_h : line ? sz().rowHeight : cell_h;
}

int ListView::hit(fx x, fx y, int& col, bool& ring)
{
    int n = m_ ? m_->count() : 0;
    if ((pos64)y < (pos64)top_ - lift() || y >= bottom_ || n == 0)
        return -1;
    pos64 c = (pos64)(y - top_) + scroll_.pos_in();
    int r = (int)(c / pitch_);
    if (r >= n)
        return -1;
    bool box, line;
    fx h = hit_h(r, box, line);
    col = box || line ? 0 : col_at(x);
    if (col < 0 || col >= m_->cells(r) || (h && c - (pos64)r * pitch_ >= h) || (box && (x < box_l || x >= box_r)))
        return -1;
    const Row& at = slot(r);
    ring = at.collection && at.ring && std::abs((int64_t)x - tok::rowPlayRingX) * 2 <= tok::rowPlayRing;
    if (ring_r > 0) {
        int64_t dx = px(x) - ring_x, dy = px(y) - row_px(r) - ring_y;
        ring = ring || dx * dx + dy * dy <= (int64_t)ring_r * ring_r;
    }
    return r;
}

void ListView::press(fx x, fx y, int64_t at, int64_t now)
{
    bool flung = scroll_.flinging();
    bool caught = scroll_.grab(at);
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
    if (caught)
        return;
    int col = 0;
    bool ring = false;
    int r = hit(x, y, col, ring);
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
    if (drag_) {
        scroll_.drag(y);
        focus_after_scroll(now);
        return;
    }
    int64_t dx = (int64_t)x - down_x_, dy = (int64_t)y - down_y_;
    int64_t slop = std_u(tok::touchSlop);
    if (dx * dx + dy * dy <= slop * slop)
        return;
    press_.slop_cancel(now);
    if (glow_.key() == down_row_)
        glow_.clear();
    if (axis_of(dx, dy) == Axis::Horizontal) {
        down_ = false;
        return;
    }
    drag_ = true;
    was_row_ = -1;
    scroll_.begin(y);
}

bool ListView::release(fx x, fx y, int64_t at, int64_t now, int& tap_row, int& tap_col)
{
    if (!down_)
        return false;
    down_ = false;
    vel_.add(at, y);
    if (drag_) {
        drag_ = false;
        scroll_.release(now, vel_);
        landed_ = -1;
        if (scroll_.flinging())
            fling_rest_ = first_at(scroll_.rest());
        return false;
    }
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
    scroll_into((pos64)tap_row * pitch_, pitch_, now);
    return true;
}

void ListView::scroll_into(pos64 top, pos64 extent, int64_t now)
{
    pos64 view = bottom_ - top_;
    pos64 off = scroll_.target();
    pos64 want = off;
    if (top < off - lift_at(off) || (top == 0 && off > 0 && !first_docks))
        want = top || first_docks ? top + collapse_ : 0;
    else if (top + extent > off + view)
        want = top + extent - view;
    if (want != off)
        scroll_.animate(now, want, ms_of(tok::motion_scroll), Curve::EaseIn);
}

bool ListView::step(int64_t now)
{
    bool fl = scroll_.flinging();
    bool moved = scroll_.step(now);
    if (fl)
        focus_after_scroll(now);
    if (fl && !scroll_.flinging()) {
        landed_ = first_at(scroll_.target());
        grabbed_ = false;
    }
    return moved;
}

bool ListView::animating(int64_t now) const { return scroll_.moving() || focus_moving(now) || press_stale(now); }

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

bool ListView::press_shown(int64_t now) const
{
    const PressSlots::Slot& s = press_.on;
    int r = s.item < 0 ? -1 : s.item / 4;
    bool bare = r >= 0 && !s.drawn && r != ring_row() && !s.p.held() && s.p.release_at < 0 && s.p.t.done(now) &&
                s.p.scale(now) == kOne;
    return !(PressSlots::rest(s, now) || bare) || !PressSlots::rest(press_.back, now);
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

bool ListView::presses_on_items(int64_t now, bool all_items) const
{
    int n = m_ ? m_->count() : 0;
    const PressSlots& ps = presses();
    if ((ps.on.item >= 0 && ps.on.item % 4) || (ps.back.item >= 0 && ps.back.item % 4))
        return false;
    auto item = [&](int row) {
        for (const Row& s : slots_)
            if (s.index == row && s.gen == gen_)
                return s.kind == Row::Item;
        return false;
    };
    for (int r : {focus_row(), focus_moving(now) ? prev_row() : -1, rest_row(), glow_.key(), back_glow_.key(),
                  ps.on.item < 0 ? -1 : ps.on.item / 4, ps.back.item < 0 ? -1 : ps.back.item / 4})
        if (r >= 0 && (r >= n || !(all_items || item(r))))
            return false;
    return true;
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
    pick->ncells = 0;
    pick->count_line = pick->accent = pick->bold = pick->ring = false;
    pick->collection = pick->lib_sub = pick->song = false;
    pick->ring_lit = 0;
    pick->thumbs = nullptr;
    pick->primary.clear();
    pick->secondary.clear();
    pick->number.clear();
    pick->trailing.clear();
    pick->album.clear();
    pick->album_px = 0;
    pick->pair_hi = pick->pair_lo = -1;
    pick->listed = false;
    m_->fill(row, *pick);
    pick->hide = row == hide_title;
    fills_++;
    return *pick;
}

int ListView::row_at(fx y) const
{
    int n = m_ ? m_->count() : 0;
    if (y < top_ || y >= bottom_ || n == 0)
        return -1;
    int r = (int)(((pos64)(y - top_) + scroll_.pos()) / pitch_);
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

bool PressGlow::build(Fonts& f, const std::vector<GlowText>& t, size_t n, Rect clip, const Zoom& z)
{
    int d = px(dilate_), g = px(blur_);
    Rect box{};
    for (size_t i = 0; i < n; i++) {
        const GlowText& l = t[i];
        int w64 = f.width64(l.st, l.s.c_str());
        Rect r{l.x64 >> 6, l.base - f.ascent(l.st.px), ((l.x64 + w64 + 63) >> 6) + 1, l.base + f.descent(l.st.px)};
        box = box.empty() ? r : Rect{std::min(box.x0, r.x0), std::min(box.y0, r.y0), std::max(box.x1, r.x1),
                                     std::max(box.y1, r.y1)};
    }
    Rect zc = z.rect(clip);
    box = z.rect(box).grow(1).intersect(zc);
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
    for (size_t i = 0; i < n; i++) {
        const GlowText& l = t[i];
        ok = f.draw(bc, l.st, l.s.c_str(), l.x64 - box.x0 * 64, l.base - box.y0, kWhite, 256, bz) && ok;
    }
    Coverage &src = glow_src, &dil = glow_dil;
    src.w = b.w;
    src.h = b.h;
    src.rot.resize((size_t)src.w * src.h);
    Surface sf = b.surface();
    for (int y = 0; y < src.h; y++)
        for (int x = 0; x < src.w; x++) {
            uint32_t v = LiveF::unpack(sf.at(x, y));
            src.rot[src.index(x, y)] = (uint8_t)std::max({v >> 16 & 255, v >> 8 & 255, v & 255});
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

bool PressGlow::prepare(Fonts& f, const std::vector<GlowText>& t, size_t n, Rect clip, const Zoom& z)
{
    uint64_t h = 1469598103934665603ull;
    auto mix = [&](uint64_t v) { h = (h ^ v) * 1099511628211ull; };
    for (size_t i = 0; i < n; i++) {
        const GlowText& l = t[i];
        for (uint64_t v : {hash64(l.s), (uint64_t)(l.x64 - clip.x0 * 64), (uint64_t)(l.base - clip.y0),
                           (uint64_t)l.st.px, (uint64_t)l.st.weight, (uint64_t)l.st.track64, (uint64_t)l.st.tcase})
            mix(v);
    }
    int zx = z.on() ? z.x64 - clip.x0 * 64 : 0, zy = z.on() ? z.y64 - clip.y0 * 64 : 0;
    for (int v : {clip.x1 - clip.x0, clip.y1 - clip.y0, z.s, zx, zy})
        mix((uint64_t)(uint32_t)v);
    h |= 1;
    if (h == sig_)
        return true;
    uint32_t owed = f.owed_epoch();
    bool ok = build(f, t, n, clip, z);
    sig_ = ok && f.owed_epoch() == owed ? h : 0;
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
