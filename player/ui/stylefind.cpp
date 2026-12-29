#include "style.h"

#include <algorithm>
#include <climits>

#include "../core/curves.h"
#include "../core/log.h"
#include "../lib/library.h"

namespace fd::style {

namespace {

constexpr int kFindSpan = px_of(tok::rail_x0), kFindOut = 120, kFindWait = 80, kFindIn = 160;

}

const std::vector<uint32_t>* Style::find_hits(const Side& sd, int group)
{
    const Found* f = sd.find.get();
    if (!f || !f->hits || f->snap != sd.lib.snap)
        return nullptr;
    return group == 0 ? &f->hits->artists : group == 1 ? &f->hits->albums : &f->hits->songs;
}

Style::FindRow Style::find_at(const Side& sd, int row)
{
    for (int g = 0; g < kFindGroups; g++) {
        int n = find_count(sd, g);
        if (!n)
            continue;
        if (row <= n)
            return {g, (uint32_t)std::max(row - 1, 0), row <= 0};
        row -= n + 1;
    }
    return {};
}

int Style::find_top(const Side& sd, int row)
{
    int y = 0;
    for (int g = 0; g < kFindGroups && row > 0; g++) {
        int n = find_count(sd, g);
        if (!n)
            continue;
        y += kSetHeadH + std::min(row - 1, n) * px_of(tok::rail_artPitch);
        row -= n + 1;
    }
    return y;
}

int Style::find_rows(const Side& sd, int foot)
{
    int pitch = px_of(tok::rail_artPitch), rows = 0;
    for (int g = 0; g < kFindGroups && foot > 0; g++) {
        int n = find_count(sd, g);
        if (!n)
            continue;
        foot -= kSetHeadH;
        rows += 1 + std::clamp(foot > 0 ? (foot - 1) / pitch + 1 : 0, 0, n);
        foot -= n * pitch;
    }
    return rows;
}

std::vector<uint32_t> Style::find_tracks(uint32_t row, uint32_t& start) const
{
    const Side& sd = sides_[front_];
    FindRow at = find_at(sd, (int)row);
    const std::vector<uint32_t>* v = find_hits(sd, at.group);
    if (!search_side(sd) || !v || at.head || at.group != kFindGroups - 1)
        return {};
    start = at.i;
    return *v;
}

uint64_t Style::find_key(const Side& sd, int row)
{
    FindRow at = find_at(sd, row);
    if (at.group < 0)
        return 0;
    return (uint64_t)(at.group + 1) << 33 | (at.head ? 1ull << 32 : (*find_hits(sd, at.group))[at.i]);
}

int Style::find_slot(const Side& sd, int row)
{
    uint64_t id = find_key(sd, row);
    const uint64_t* at = std::find(std::begin(sd.find_id), std::end(sd.find_id), id);
    return id && at != std::end(sd.find_id) ? (int)(at - sd.find_id) : -1;
}

int Style::find_fill(Side& sd, int lo, int hi, int to, Rect* in, int& n)
{
    uint64_t want[kArtSlots] = {};
    hi = std::min(hi, lo + kArtSlots);
    for (int k = lo; k < hi; k++)
        want[k - lo] = find_key(sd, k);
    bool front = &sd == &sides_[front_] && fm_.at != -1;
    auto busy_slot = [&](int k) {
        return front && std::any_of(fm_.gone, fm_.gone + fm_.gone_n, [k](const FindRun& g) { return g.slot == k; });
    };
    auto slot_of = [&](uint64_t id) {
        const uint64_t* p = std::find(std::begin(sd.find_id), std::end(sd.find_id), id);
        return p == std::end(sd.find_id) ? -1 : (int)(p - sd.find_id);
    };
    for (uint64_t& id : sd.find_id)
        if (std::find(want, want + (hi - lo), id) == want + (hi - lo))
            id = 0;
    to = std::min(to, hi);
    for (int k = lo; k < to; k++) {
        if (slot_of(want[k - lo]) >= 0)
            continue;
        int from = k > lo ? slot_of(want[k - 1 - lo]) + 1 : 0, i = 0;
        for (int j = k + 1; k == lo && j < hi; j++)
            if (int s = slot_of(want[j - lo]); s >= 0) {
                from = s - (j - k) + kArtSlots;
                break;
            }
        auto slot = [&] { return (from + i) % kArtSlots; };
        while (i < kArtSlots && (sd.find_id[slot()] || busy_slot(slot())))
            i++;
        if (i == kArtSlots)
            return k;
        int at = slot();
        sd.find_id[at] = want[k - lo];
        in[n++] = art_slot(at);
    }
    return to;
}

void Style::find_fresh(int side)
{
    Side& sd = sides_[side];
    Rect in[kArtSlots];
    int n = 0, lo = 0, hi = 0;
    if (side == front_)
        fm_ = FindMove{};
    std::fill(std::begin(sd.find_id), std::end(sd.find_id), 0);
    rows_ahead(sd, first_row(sd), lo, hi);
    find_fill(sd, lo, hi, hi, in, n);
}

void Style::find_home()
{
    for (Entry& e : stack_)
        if (e.screen == Screen::Search)
            e.scroll = 0;
}

bool Style::find_take(int side)
{
    Side& sd = sides_[side];
    if (!search_side(sd) || sd.find == find_ || running())
        return false;
    const Found none;
    std::shared_ptr<const Found> held = sd.find;
    const Found &was = held ? *held : none, &is = find_ ? *find_ : none;
    int y = px_of(tok::rail_textTop), foot = row_top(sd, 0);
    if (was.text != is.text)
        find_rest_ = frame_now_ + kFindRest;
    if (was.text != is.text || was.keys != is.keys)
        bump(pl_[side], {kScreen.x0, y, px_of(tok::rail_x0), foot});
    if (was.hits == is.hits && was.snap == is.snap && was.of == is.of) {
        sd.find = find_;
        return false;
    }
    if (side == front_ && hold_at_ >= 0)
        hold_clear();
    if (fold_side(side)) {
        if (press_.side == side)
            press_drop();
        fold_drop();
    }
    if (side == front_ && !sw_.on)
        cancel_touch();
    if (side == front_ && was.of != is.of && side_warm(frame_now_))
        narrow_drop();
    bool moves = was.of != is.of && drawn_ && primed_ && side == front_ && !busy() && narrow_ < 0 && !dark_;
    FindRun old[2 * kArtSlots];
    int olds = moves ? find_shown(sd, old) : 0;
    bool line = !none_word(sd).empty();
    sd.find = find_;
    sd.find_artists.clear();
    if (was.of != is.of)
        find_home();
    bool empty = !list_size(sd);
    pos64 to = 0;
    for (const Entry& e : stack_)
        to = e.screen == Screen::Search && !empty ? e.scroll : to;
    sd.scroll = std::clamp<pos64>(was.of == is.of && !sd.waits && !empty ? sd.scroll : to, 0, limit_of(sd));
    sd.waits = empty;
    sd.lines = Boxes{};
    sd.ink_row[0] = sd.ink_row[1] = -1;
    sd.right_ver = 0;
    if (line || !none_word(sd).empty())
        bump(pl_[side], {kScreen.x0, foot, px_of(tok::rail_x0), foot + px_of(tok::rail_artPitch)});
    sd.win = first_row(sd);
    sd.end = rows_shown(sd);
    if (moves) {
        find_plan(sd, old, olds);
    } else {
        bump_rows_ink(side);
        find_fresh(side);
    }
    return true;
}

int Style::find_shown(const Side& sd, FindRun* out) const
{
    int n = 0, foot = find_foot(sd), s = px64(sd.scroll), by = fm_.scroll - s;
    const bool waits = fm_.at == -2;
    auto put = [&](const FindRun& r) {
        if (n < 2 * kArtSlots && r.slot >= 0 && r.w0 < kOne && r.y0 < foot && r.y0 + r.h > list_top(sd))
            out[n++] = r;
    };
    for (int k = first_row(sd), end = rows_shown(sd); k < end; k++) {
        FindRun r;
        r.id = find_key(sd, k);
        r.slot = find_slot(sd, k);
        r.pic = cover_row(sd, k);
        r.cell = r.pic ? sd.cell[k % kArtSlots] : -1;
        r.h = row_h(sd, k);
        r.y0 = top_of(sd, k) + find_dy(k);
        r.w0 = find_way(k);
        bool apart = find_apart(k);
        r.cy = apart ? top_of(sd, k) : r.y0;
        r.cw = apart ? find_come(fm_.count[k]) : r.w0;
        list_item(sd, k, r.it);
        const FindRun* g = std::find_if(fm_.gone, fm_.gone + fm_.gone_n, [&](const FindRun& o) {
            return o.id == r.id && (o.part == FindPart::Count || o.part == FindPart::Fade);
        });
        if (waits && r.it.head && r.slot >= 0 && g != fm_.gone + fm_.gone_n) {
            r = *g;
            r.y0 += by;
            r.cy += by;
        }
        put(r);
    }
    for (int i = 0; i < fm_.gone_n; i++) {
        FindRun r = fm_.gone[i];
        r.y0 = find_gone_y(r, s);
        r.w0 = find_goes(r);
        r.cy = waits ? r.cy + by : r.y0;
        r.cw = waits ? r.cw : r.part == FindPart::Word ? kOne : r.w0;
        if (r.part == FindPart::Whole || r.part == FindPart::Word)
            put(r);
    }
    return n;
}

void Style::find_plan(Side& sd, const FindRun* old, int olds)
{
    FindMove m;
    int s = px64(sd.scroll), lo = 0, hi = 0;
    m.at = -2;
    m.asked = frame_now_;
    m.scroll = s;
    m.n = std::min(list_size(sd), kArtSlots);
    const int to = find_keys() ? find_rows(sd, find_foot(sd) + s - row_top(sd, 0)) : INT_MAX;
    bool used[2 * kArtSlots] = {};
    uint64_t kept[kArtSlots];
    std::copy(std::begin(sd.find_id), std::end(sd.find_id), kept);
    std::fill(std::begin(sd.find_id), std::end(sd.find_id), 0);
    auto leave = [&](const FindRun& r, FindPart part, int y1, fx w1, bool swap) {
        if (m.gone_n == kArtSlots)
            return;
        FindRun& g = m.gone[m.gone_n++] = r;
        g.y1 = y1;
        g.w1 = w1;
        g.part = part;
        g.swap = swap;
    };
    auto off = [&](const FindRun& r, int y1, fx w1) {
        bool whole = !r.it.head || (w1 > 0 && r.cw == r.w0 && r.cy == r.y0);
        leave(r, whole ? FindPart::Whole : FindPart::Word, y1, w1, false);
        if (!whole && r.cw < kOne)
            leave(r, FindPart::Count, r.cy, kOne, false);
    };
    for (int k = 0; k < m.n; k++) {
        uint64_t id = find_key(sd, k);
        int top = top_of(sd, k), i = 0;
        while (i < olds && (used[i] || old[i].id != id))
            i++;
        m.way[k] = kOne;
        if (i == olds)
            continue;
        const FindRun& o = old[i];
        Item it;
        bool count = o.it.head && list_item(sd, k, it) && it.value != o.it.value;
        used[i] = true;
        m.dy[k] = o.y0 - top;
        m.way[k] = o.w0;
        m.cross[k] = count;
        if (!count)
            sd.find_id[o.slot] = id;
        if (k >= sd.end || (count && k >= to)) {
            off(o, top, 0);
            continue;
        }
        m.apart[k] = o.it.head && (o.y0 != top || o.cw != o.w0 || (count && o.w0 > 0));
        bool goes = m.apart[k] && (count || o.cy != top);
        m.count[k] = goes ? kOne : o.cw;
        if (goes && (count || o.cw < kOne))
            leave(o, FindPart::Count, o.cy, kOne, count);
        else if (count)
            leave(o, FindPart::Fade, top, 0, false);
    }
    for (int i = 0; i < olds; i++)
        if (!used[i])
            off(old[i], old[i].y0, kOne);
    m.wait = std::any_of(m.gone, m.gone + m.gone_n,
                         [](const FindRun& g) { return g.w1 > 0 && g.part != FindPart::Count; })
                 ? kFindWait
                 : 0;
    for (int i = 0; i < kArtSlots; i++) {
        uint64_t id = kept[i];
        bool held = !id || (id >> 32 & 1) || sd.find_id[i] ||
                    std::any_of(m.gone, m.gone + m.gone_n, [i](const FindRun& g) { return g.slot == i; });
        if (!held && std::find(std::begin(sd.find_id), std::end(sd.find_id), id) == std::end(sd.find_id))
            sd.find_id[i] = id;
    }
    fm_ = m;
    Pl& p = pl_[pl_of((uint16_t)(kStyL0 + front_))];
    Rect in[kArtSlots];
    int n = 0;
    rows_span(sd, sd.win, lo, hi);
    sd.got_win = sd.win;
    sd.got_lo = lo;
    sd.got_hi = find_fill(sd, lo, hi, to, in, n);
    rows_bump(p, in, n, true);
    fm_.ver = p.ver;
    seq_++;
    log_info("funeos: style find move %d rows %d gone, %d painted to %d at %lld\n", m.n, m.gone_n, n, sd.got_hi,
             (long long)frame_now_);
}

void Style::find_step(int64_t now)
{
    if (fm_.at == -1)
        return;
    const Pl& p = pl_[pl_of((uint16_t)(kStyL0 + front_))];
    seq_++;
    if (busy() || !search_side(sides_[front_])) {
        fm_ = FindMove{};
        return;
    }
    if (fm_.at == -2 && p.whole >= fm_.ver && find_near(p, now)) {
        fm_.at = now;
        log_info("funeos: style find move runs at %lld after %lld ms\n", (long long)now, (long long)(now - fm_.asked));
    }
    if (fm_.at >= 0 && now - fm_.at >= std::max(ms_of(tok::rail_answerMs), fm_.wait + kFindIn))
        fm_ = FindMove{};
}

bool Style::find_near(const Pl& p, int64_t now)
{
    if (waited(fm_.asked) || !near_ || !find_keys())
        return true;
    bool art = now - fm_.asked < kFindArt;
    if (!near_((uint16_t)(kStyL0 + front_), p.ver, !keys_.fades) || (art && !art_copied(fm_.asked))) {
        fm_.held = now;
        return false;
    }
    return fm_.held < 0 || now - fm_.held >= kCopyRest;
}

bool Style::find_narrow(const Side& sd) const
{
    return search_side(sd) && &sd == &sides_[front_] && find_keys() && !busy() && kb_pull_ <= 0 && kb_.on && kb_.in &&
           frame_now_ < find_rest_;
}

int Style::find_end(const Side& sd) const
{
    return find_narrow(sd) ? find_rows(sd, find_foot(sd) + px64(sd.scroll) - row_top(sd, 0)) : INT_MAX;
}

bool Style::find_bare(const Side& sd) const
{
    if (!search_side(sd) || find_old(sd))
        return false;
    for (int k = first_row(sd), n = std::min(rows_shown(sd), find_end(sd)); k < n; k++)
        if (cover_row(sd, k) && sd.cell[k % kArtSlots] < 0)
            return true;
    return false;
}

const Style::FindArtist& Style::find_artist(const Side& sd, uint32_t id) const
{
    std::vector<FindArtist>& v = sd.find_artists;
    auto at = std::find_if(v.begin(), v.end(), [id](const FindArtist& a) { return a.id == id; });
    if (at != v.end())
        return *at;
    if (v.size() >= 4 * kArtSlots)
        v.clear();
    std::vector<uint32_t> albums = artist_albums(*sd.lib.snap, sd.lib.artists.get(), id);
    v.push_back({id, albums.empty() ? kNone : albums[0], (uint32_t)albums.size()});
    return v.back();
}

fx Style::find_part(int64_t now, int from, int ms) const
{
    if (fm_.at < 0)
        return fm_.at == -1 ? kOne : 0;
    int64_t t = std::clamp<int64_t>(now - fm_.at - from, 0, ms);
    return curve(Curve::Soft, fx_div(fx_int((int)t), fx_int(ms)));
}

fx Style::find_q(int64_t now) const { return find_part(now, 0, ms_of(tok::rail_answerMs)); }

int Style::find_dy(int row) const
{
    if (fm_.at == -1 || row < 0 || row >= fm_.n)
        return 0;
    return fx_round(fx_mul(fx_int(fm_.dy[row]), kOne - find_q(frame_now_)));
}

fx Style::find_way(int row) const
{
    if (fm_.at == -1 || row < 0 || row >= fm_.n)
        return 0;
    return find_come(fm_.way[row]);
}

fx Style::find_come(fx way) const
{
    return fx_mul(way, kOne - (way == kOne ? find_part(frame_now_, fm_.wait, kFindIn) : find_q(frame_now_)));
}

fx Style::find_goes(const FindRun& r) const
{
    return fx_lerp(r.w0, r.w1, find_part(frame_now_, 0, kFindOut));
}

int Style::find_dx(fx way) { return fx_round(fx_mul(fx_int(kFindSpan), way)); }

int Style::find_gone_y(const FindRun& r, int scroll) const
{
    return fx_round(fx_lerp(fx_int(r.y0), fx_int(r.y1), find_q(frame_now_))) + fm_.scroll - scroll;
}

int Style::find_split(const Side& sd) const { return (px_of(tok::rail_contentX0) + edge_of(sd)) / 2; }

void Style::find_gone(Frame& f, uint16_t first, const Side& sd, Rect view) const
{
    if (fm_.at == -1 || !fm_.gone_n)
        return;
    Op* g = f.add(OpKind::Group, first);
    if (!g)
        return;
    g->clip = view;
    uint16_t layer = (uint16_t)(kStyL0 + front_), id = 0;
    const Pl& l = pl_[pl_of(layer)];
    fx q = find_q(frame_now_);
    int split = find_split(sd), by = fm_.scroll - px64(sd.scroll);
    auto quad = [&](const FindRun& r, int dx, int y, int x0, int x1, int a) {
        Rect s = art_slot(r.slot), clip = Rect{x0 + dx, y, x1, y + r.h}.intersect(view);
        if (clip.empty() || a <= 0 || row_old(l, s, true))
            return false;
        if (Op* o = f.add(OpKind::Quad, id++)) {
            o->layer = layer;
            o->version = l.ver;
            o->stand = l.stand();
            o->src = s;
            o->xf = Xform::at(fx_int(dx - s.x0), fx_int(y + (r.pic ? art_dy(sd) : kSetHeadDy) - s.y0));
            o->clip = clip;
            o->a = a;
        }
        return true;
    };
    for (int i = 0; i < fm_.gone_n; i++) {
        const FindRun& r = fm_.gone[i];
        int y = find_gone_y(r, px64(sd.scroll)), dx = find_dx(find_goes(r)), a = 256, x0 = kScreen.x0, x1 = view.x1;
        if (r.part == FindPart::Count) {
            if (r.swap && fm_.at < 0)
                quad(r, find_dx(r.w0), r.y0 + by, x0, split + find_dx(r.w0), a);
            quad(r, find_dx(fx_lerp(r.cw, r.w1, find_part(frame_now_, 0, kFindOut))), r.cy + by, split, x1, a);
            continue;
        }
        if (r.part == FindPart::Word)
            x1 = std::min(x1, split + dx);
        if (r.part == FindPart::Fade && fm_.at >= 0) {
            x0 = split;
            a = 256 - fx_round(fx_mul(fx_int(256), q));
        }
        if (!quad(r, dx, y, x0, x1, a) || !r.pic)
            continue;
        Rect c = square(px_of(tok::rail_contentX0) + dx, y + px_of(tok::rail_artCoverTop), kRowSide);
        cell_ops(f, id++, r.cell, c, view, a);
    }
    f.add(OpKind::End, 0);
}

void Style::find_paint(Canvas& c, const Side& sd) const
{
    for (int i = 0; fm_.at != -1 && &sd == &sides_[front_] && i < fm_.gone_n; i++) {
        const FindRun& r = fm_.gone[i];
        Rect s = art_slot(r.slot);
        if (!sd.find_id[r.slot] && (r.part != FindPart::Count || r.swap) && !c.clip().intersect(s).empty())
            row_lines(c, sd, r.it, s.y0 - (r.pic ? kArtSlotDy : kTextSlotDy), 0, false);
    }
}

}
