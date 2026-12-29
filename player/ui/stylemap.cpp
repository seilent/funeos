#include "style.h"

#include <algorithm>
#include <cstdlib>
#include <string>

#include "../core/curves.h"
#include "../core/gesture.h"
#include "../core/log.h"

namespace fd::style {

namespace {

constexpr uint16_t kOpSetRow = 1, kOpSetBlock = 26, kOpSetValue = 31, kOpSetTurn = 53, kOpSetTab = 95;
static_assert(kOpSetRow + kTextSlots <= kOpSetValue && kOpSetBlock + kTextSlots <= kOpSetTurn &&
                  kOpSetValue + kTextSlots <= 56,
              "the Settings rows' Quads, their values' Quads and their blocks' Fills each take ids of their own kind, "
              "under the moves'");
constexpr TextStyle kValueText{Weight::StyleRegular, px_of(tok::rail_textValue)};
constexpr TextStyle kSectionText{Weight::StyleBold, px_of(tok::rail_homeLabel)};
constexpr int kX0 = px_of(tok::rail_contentX0), kX1 = px_of(tok::rail_contentX1), kRail = px_of(tok::rail_x0),
              kTop = px_of(tok::rail_statusH), kPitch = px_of(tok::rail_textPitch),
              kInset = px_of(tok::rail_focusInset), kPad = px_of(tok::rail_toastInset),
              kView = kPortraitH - px_of(tok::rail_textTop), kTravel = kPitch / 2,
              kSlotBase = kTextSlotH * 3 / 4;
static_assert(kSlotBase == px_of(tok::rail_textBaseline) - kTextSlotDy, "every line sits on one baseline in its slot");
constexpr int kEdgeRoll = 10, kTurnLight = 80;

fx eased(Curve c, int64_t t, int ms)
{
    return std::clamp<fx>(curve(c, fx_div(fx_int((int)std::clamp<int64_t>(t, 0, ms)), fx_int(ms))), 0, kOne);
}

int part(int n, fx q) { return fx_round(fx_mul(fx_int(n), q)); }

int between(int a, int b, fx q) { return fx_round(fx_lerp(fx_int(a), fx_int(b), q)); }

int in_place(int x, fx s) { return x < kPullX0 ? between(x, kPullX0, s) : x; }

fx smooth(int at, int span)
{
    fx p = std::clamp<fx>(fx_div(fx_int(at), fx_int(span)), 0, kOne);
    return fx_mul(fx_mul(p, p), 3 * kOne - 2 * p);
}

std::string value_word(const SetRow& r) { return r.value_given ? r.value : cased(r.value); }

int key_place(int key)
{
    const board::KeySpan& s = board::kKeySpans[(size_t)span_of(key)];
    return s.top + s.bottom;
}

}

const std::vector<SetRow>* Style::sets_of(const Side& sd) const
{
    return sd.screen == (int)Screen::View && sd.view ? &sd.view->sets : rows_at(sd);
}

const SetRow* Style::set_row(const Side& sd, int row) const
{
    const std::vector<SetRow>* rows = sets_of(sd);
    if (sd.screen == (int)Screen::View) {
        int i = view_item(sd, row);
        row = i >= 0 && view_row(sd, i) == row ? i : -1;
    }
    return rows && row >= 0 && row < (int)rows->size() ? &(*rows)[(size_t)row] : nullptr;
}

bool Style::blocks(const Side& sd) const
{
    const std::vector<SetRow>* rows = sets_of(sd);
    return rows && std::any_of(rows->begin(), rows->end(), [](const SetRow& r) { return r.pos >= 0; });
}

void Style::set_base(SetRow& r) const
{
    r.base = std::max({r.base, kSetBlock, (fonts_.width64(kValueText, value_word(r).c_str()) + 63) / 64 + kPad});
}

bool Style::head_row(const Side& sd, int row) const
{
    const SetRow* r = set_row(sd, row);
    return (r && r->key == kRowHead) || find_head(sd, row);
}

int Style::map_y(int c) const
{
    int len = set_tops_.empty() ? 0 : set_tops_.back();
    return len > 0 ? kTop + (int)((int64_t)c * (kScreen.y1 - kTop) / len) : kTop;
}

Rect Style::map_spot(int key) const
{
    int row = row_of(key), n = (int)set_secs_.size(), i = 0;
    if (row < 0 || !n || !set_side(sides_[front_]))
        return {};
    while (i + 1 < n && (int)set_secs_[(size_t)i + 1] <= row)
        i++;
    return {px_of(tok::rail_x0), map_y(set_tops_[(size_t)set_secs_[(size_t)i]]), px_of(tok::rail_x1),
            i + 1 < n ? map_y(set_tops_[(size_t)set_secs_[(size_t)i + 1]]) : kScreen.y1};
}

int Style::set_place(int key) const
{
    int row = row_of(key);
    return row < 0 || !set_side(sides_[front_]) ? 0 : top_of(sides_[front_], row);
}

int Style::map_lit(const Side& sd, int64_t now, int& y1) const
{
    int len = std::max(set_tops_.empty() ? 0 : set_tops_.back(), 1), view = std::min(kView, len);
    int y0 = map_y(std::clamp(px64(sd.scroll), 0, len - view));
    y1 = y0 + (int)((int64_t)view * (kScreen.y1 - kTop) / len);
    if (set_fold_.at == -1 || set_fold_.page != PageId::Settings || map_was_[0] >= map_was_[1])
        return y0;
    fx q = set_fold_.at < 0 ? 0 : eased(Curve::Arrive, now - set_fold_.at, ms_of(tok::rail_panelMs));
    y1 = between(map_was_[1], y1, q);
    return between(map_was_[0], y0, q);
}

void Style::set_lay()
{
    map_was_[0] = map_was_[1] = 0;
    if (!set_tops_.empty() && set_side(sides_[front_])) {
        int foot = 0;
        map_was_[0] = map_lit(sides_[front_], frame_now_, foot);
        map_was_[1] = foot;
    }
    set_tops_.clear();
    set_secs_.clear();
    int y = 0;
    for (size_t i = 0; !set_.rows.empty() && i < set_.rows[0].size(); i++) {
        SetRow& r = set_.rows[0][i];
        bool head = r.key == kRowHead;
        if (head)
            set_secs_.push_back((int)i);
        set_tops_.push_back(y);
        y += head ? kSetHeadH : kPitch;
        if (r.pos >= 0)
            set_base(r);
    }
    set_tops_.push_back(y);
}

int Style::set_reach_at(const SetRow& r, int i) const
{
    if (i == r.zero)
        return kSetStub;
    int top = r.toggle ? r.base : std::max(kSetReach, r.base), span = r.n - 2 - r.zero;
    return span > 0 ? r.base + (top - r.base) * std::max(0, i - r.zero - 1) / span : top;
}

int Style::set_reach(const SetRow& r, fx pos) const
{
    int a = std::clamp(pos >> kFxBits, 0, std::max(r.n - 1, 0)), b = std::min(a + 1, std::max(r.n - 1, 0));
    return between(set_reach_at(r, a), set_reach_at(r, b), std::clamp<fx>(pos - fx_int(a), 0, kOne));
}

fx Style::set_pos(const SetRow& r, int64_t now) const
{
    uint64_t id = row_id(r);
    int ms = ms_of(tok::rail_answerMs);
    for (const LevelRun& l : levs_)
        if (l.id == id && runs(l.at, now, ms))
            return fx_lerp(l.from, fx_int(r.pos), eased(Curve::Level, now - l.at, ms));
    return fx_int(r.pos);
}

uint32_t Style::set_ground(const SetRow& r, int64_t now) const
{
    if (r.toggle)
        return key_mix(roles_.key, roles_.accent, turn_lit(row_id(r), now));
    if (bshow_.on && bshow_.key == r.key)
        return key_mix(roles_.key, roles_.accent, bar_g(now));
    return edit_key_ && edit_key_ == r.key ? key_mix(roles_.key, roles_.accent, edit_g(now)) : roles_.key;
}

fx Style::edit_g(int64_t now) const
{
    if (edit_at_ < 0)
        return 0;
    fx g = eased(Curve::Soft, now - edit_at_, ms_of(tok::rail_answerMs));
    return edit_on_ ? g : kOne - g;
}

void Style::edit_step(int64_t now)
{
    const Side& sd = sides_[front_];
    const View* v = sd.screen == (int)Screen::View ? sd.view.get() : nullptr;
    int key = 0;
    if (v && !v->fields && v->edit >= 0 && (size_t)v->edit < v->sets.size() && v->sets[(size_t)v->edit].pos >= 0)
        key = v->sets[(size_t)v->edit].key;
    if (key == (edit_on_ ? edit_key_ : 0))
        return;
    edit_on_ = key != 0;
    edit_key_ = key ? key : edit_key_;
    edit_at_ = now;
    seq_++;
}

void Style::set_bump(uint64_t id)
{
    for (int s = 0; s < 2; s++) {
        const Side& sd = sides_[s];
        const std::vector<SetRow>* rows = sets_of(sd);
        int k = rows && sd.keyed ? slot_by_id(sd, id) : -1;
        for (size_t i = 0; rows && !sd.keyed && k < 0 && i < rows->size(); i++)
            if (int row = row_id((*rows)[i]) == id ? view_row(sd, (int)i) : -1; row >= 0)
                k = row % kTextSlots;
        if (k >= 0)
            bump(pl_[pl_of((uint16_t)(kStyL0 + s))], text_slot(k));
    }
}

void Style::set_ink(int key)
{
    int was = std::exchange(bar_ink_, key);
    const std::vector<SetRow>* rows = sets_of(sides_[front_]);
    if (was == key || !rows)
        return;
    for (const SetRow& r : *rows)
        if (r.pos >= 0 && (r.key == was || r.key == key))
            set_bump(row_id(r));
}

Style::LevelRun& Style::level_slot(uint64_t id)
{
    LevelRun* l = &levs_[0];
    for (LevelRun& p : levs_) {
        if (p.id == id)
            return p;
        if (l->at < -1 || (p.at >= -1 && p.at < l->at))
            l = &p;
    }
    return *l;
}

void Style::set_note(const std::vector<SetRow>& was, const std::vector<SetRow>& is, int64_t now)
{
    if (!drawn_ || busy())
        return;
    for (const SetRow& r : is) {
        const SetRow* o = nullptr;
        for (const SetRow& p : was)
            if (p.key == r.key && p.svc == r.svc)
                o = &p;
        if (!o || o->pos < 0 || r.pos < 0 || o->n != r.n || o->pos == r.pos)
            continue;
        uint64_t id = row_id(r);
        fx from = set_pos(*o, now);
        int px = r.toggle ? turn_len(*o, now) : 0;
        bool tapped = r.toggle && press_.turns && press_.turn_id == id && press_.lift >= 0;
        fx lit = r.toggle ? turn_lit(id, now) : 0;
        level_slot(id) = {id, -2, from, px, false, tapped, lit};
        log_info("funeos: style level %d from %d to %d of %d\n", r.key, fx_round(fx_mul(fx_int(100), from)), r.pos,
                 r.n);
    }
}

void Style::press_turns(int row)
{
    const SetRow* q = set_row(sides_[front_], row);
    press_.turns = q && q->toggle && q->pos >= 0;
    press_.turn_id = press_.turns ? row_id(*q) : 0;
    if (!press_.turns)
        return;
    bool on = q->pos != q->zero;
    press_.turn_on = on ? value_word(*q) : cased("on");
    press_.turn_off = on ? cased("off") : value_word(*q);
}

void Style::turn_step(int64_t now)
{
    bool down = press_.turns && press_.side == front_ && now >= press_.at && press_.lift < 0 && press_.out < 0;
    uint64_t id = down ? press_.turn_id : 0;
    auto row = [&](uint64_t want) {
        const std::vector<SetRow>* rows = sets_of(sides_[front_]);
        for (size_t i = 0; rows && i < rows->size(); i++)
            if (row_id((*rows)[i]) == want)
                return &(*rows)[i];
        return static_cast<const SetRow*>(nullptr);
    };
    for (LevelRun& l : levs_) {
        if (!l.hold || l.id == id)
            continue;
        const SetRow* q = row(l.id);
        l = q ? LevelRun{l.id, now, l.from, turn_len(*q, now), false, false, turn_lit(l.id, now)} : LevelRun{};
        seq_++;
    }
    const SetRow* q = id ? row(id) : nullptr;
    if (!q)
        return;
    LevelRun& l = level_slot(id);
    if (l.id == id && l.hold)
        return;
    int px = turn_len(*q, now);
    fx lit = turn_lit(id, now);
    l = {id, now, fx_int(q->pos), px, true, false, lit};
    seq_++;
}

int Style::turn_len(const SetRow& r, int64_t now) const
{
    int to = set_reach(r, fx_int(r.pos));
    uint64_t id = row_id(r);
    for (const LevelRun& l : levs_)
        if (l.id == id) {
            if (l.hold)
                to += r.pos == r.zero ? kSetStub : -kSetStub;
            int ms = l.hold ? kTurnLight : ms_of(tok::rail_answerMs);
            return l.at < 0 ? l.px : between(l.px, to, eased(Curve::Soft, now - l.at, ms));
        }
    return to;
}

fx Style::turn_lit(uint64_t id, int64_t now) const
{
    for (const LevelRun& l : levs_) {
        if (l.id != id)
            continue;
        int64_t t = l.at < 0 ? 0 : now - l.at;
        fx up = l.hold || l.flash ? fx_lerp(l.lit, kOne, eased(Curve::Soft, t, kTurnLight)) : l.lit;
        return l.hold ? up : fx_mul(up, kOne - eased(Curve::Soft, t, ms_of(tok::rail_answerMs)));
    }
    return 0;
}

void Style::set_step(int64_t now)
{
    for (LevelRun& l : levs_)
        if (l.at == -2)
            l.at = now;
    turn_step(now);
    edit_step(now);
    set_ink(bshow_.on && blocks(sides_[front_]) && bar_g(now) >= kHalf ? bshow_.key
            : edit_g(now) >= kHalf                                     ? edit_key_
                                                                       : 0);
    if (mp_.due >= 0 && now >= mp_.due)
        map_hold(now);
    if (mp_.till >= 0 && now >= mp_.till)
        map_end(now);
    map_follow(now);
    value_follow(now);
    if (mp_.on)
        map_names();
    if (!mp_.on && mp_.out >= 0 && now - mp_.out >= ms_of(tok::rail_panelMs)) {
        MapScrub was = std::exchange(mp_, MapScrub{});
        mp_.arm = was.arm;
        mp_.due = was.due;
        seq_++;
    }
}

bool Style::set_moving(int64_t now) const
{
    int ms = ms_of(tok::rail_answerMs);
    for (const LevelRun& l : levs_)
        if (runs(l.at, now, ms))
            return true;
    bool map = (mp_.on && (mp_.till >= 0 || runs(mp_.in, now, ms_of(tok::rail_panelMs)))) ||
               runs(mp_.out, now, ms_of(tok::rail_panelMs));
    return map || value_moving(now) || runs(edit_at_, now, ms);
}

int64_t Style::set_wake() const
{
    int64_t w = mp_.due;
    for (int64_t v : {value_wake(), valuing() ? qu_.hold : -1})
        if (v >= 0)
            w = w < 0 ? v : std::min(w, v);
    if (int64_t due = bar_last_ + ms_of(tok::rail_menuHold); bar_open() && bar_last_ >= 0 && !down_)
        w = w < 0 ? due : std::min(w, due);
    return w;
}

bool Style::bar_due(int64_t now) const
{
    return bar_open() && bar_last_ >= 0 && !down_ && now >= bar_last_ + ms_of(tok::rail_menuHold);
}

void Style::aim(int key, const std::string& svc, int64_t now)
{
    Entry& e = stack_.back();
    if (!e.shared || e.page != PageId::Settings || set_.rows.empty())
        return;
    const std::vector<SetRow>& rows = set_.rows[0];
    int row = -1;
    for (size_t i = 0; row < 0 && i < rows.size(); i++)
        if (rows[i].key == key && (svc.empty() || rows[i].svc == svc))
            row = (int)i;
    if (row < 0)
        return;
    int head = row;
    while (head > 0 && rows[(size_t)head].key != kRowHead)
        head--;
    int top = std::max(set_tops_[(size_t)head], set_tops_[(size_t)row + 1] - kView);
    e.scroll = px_pos(top);
    log_info("funeos: style settings aim %d row %d at %lld\n", key, row, (long long)now);
    if (busy() || !set_side(sides_[front_]))
        return;
    scroll_.stop();
    scroll_.set(std::clamp<pos64>(e.scroll, 0, scroll_.limit()));
    seq_++;
}

int Style::set_len(const SetRow& r, int64_t now, fx k, int grow) const
{
    if (r.pos < 0)
        return 0;
    return (r.toggle ? turn_len(r, now) : part(set_reach(r, set_pos(r, now)), k)) * grow / 256;
}

void Style::set_blocks(Frame& f, uint16_t first, const Side& sd, const FoldDraw* d, int n, int edge, fx k,
                       const int* grow, fx stays, Rect view, int64_t now) const
{
    for (int i = 0; i < n; i++) {
        const SetRow* q = set_row(sd, d[i].to);
        if (!q || q->pos < 0)
            continue;
        int y0 = d[i].top + part(kInset, d[i].k), y1 = d[i].top + part(d[i].h - kInset, d[i].k);
        int len = set_len(*q, now, k, grow[i]), x = stays < 0 ? edge - len : in_place(kRail - len, stays);
        if (Op* o = len > 0 && x < edge && y0 < y1 ? f.add(OpKind::Fill, (uint16_t)(first + kOpSetBlock + i))
                                                   : nullptr) {
            o->src = {x, y0, edge, y1};
            o->rgb = set_ground(*q, now);
            o->clip = view;
        }
    }
}

void Style::set_quad(Frame& f, uint16_t id, uint16_t layer, Rect s, int dx, int dy, Rect clip, int a) const
{
    Op* o = clip.empty() || a <= 0 ? nullptr : f.add(OpKind::Quad, id);
    if (!o)
        return;
    const Pl& p = pl_[pl_of(layer)];
    o->layer = layer;
    o->version = p.ver;
    o->stand = p.stand();
    o->src = s;
    o->xf = Xform::at(fx_int(dx), fx_int(dy - s.y0));
    o->clip = clip;
    o->a = a;
}

int Style::set_list(const Side& sd, const Side& from, Rect band, int64_t now, FoldDraw* d) const
{
    if (folding(sd, now))
        return fold_draw(sd, now, d, kTextSlots);
    int n = 0;
    for (int r = first_row(sd), m = rows_shown(sd); r < m && n < kTextSlots; r++) {
        int top = top_of(sd, r), h = row_h(sd, r),
            slot = from.keyed ? slot_by_id(from, id_of(from, r)) : r % kTextSlots;
        if (slot >= 0 && top < band.y1 && top + h > band.y0)
            d[n++] = {slot, top, kOne, r, h, row_dy(sd, r)};
    }
    return n;
}

int Style::set_copy_x1(int row) const
{
    const Side& sd = sides_[press_.side];
    const SetRow* q = set_row(sd, row);
    return !q || q->pos < 0 || press_.lift < 0 ? kRail : kX1 - row_right(sd, row) - kSetStub;
}

void Style::set_ops(Frame& f, uint16_t first, int side, Rect band, Rect view, int64_t now) const
{
    const Side& sd = sides_[side];
    PullPose pose = pull_pose(side, now);
    bool still = side == front_ && !running(), cross = still && narrow_ >= 0 && part(256, menu_g(now)) > 0;
    const Side& from = pose.fit ? sides_[narrow_] : sd;
    uint16_t layer = (uint16_t)(kStyL0 + (pose.fit ? narrow_ : side));
    FoldDraw d[kTextSlots];
    int n = set_list(sd, from, band, now, d), grow[kTextSlots] = {};
    bool bare = still && pr_.bare && pose.d > 0;
    fx gone = bare ? value_away(now) : 0, g = fx_mul(gone, pose.s), wide = still ? map_wide(now) : 0;
    bool stays = bare && gone >= kOne;
    fx away = stays ? wide : std::max(wide, gone);
    int lane = kRail - pose.d, edge = lane - part(kSetWide, wide);
    std::fill(std::begin(grow), std::end(grow), part(256, kOne - away));
    Rect v = view.intersect(band);
    fx k = stays ? kOne : fx_div(fx_int(lane - kX0), fx_int(kRail - kX0));
    if (!cross)
        set_blocks(f, first, sd, d, n, edge, k, grow, stays ? pose.s : -1, v, now);
    press_ops(f, first, side, v, false, now);
    int lit = bare ? value_row(sd) : -1;
    bool cuts = page_plain(side, now) && !pose.fit;
    bool rides = pose.d > 0 && !pose.fit && !stays, kept = press_.turns && press_.whole && press_.side == side && still;
    for (int i = 0; i < n; i++) {
        int row = d[i].to, al = 256;
        const SetRow* q = set_row(sd, row);
        if (g > 0 && row != lit)
            al -= part(part(al, tok::rail_menuFade), g);
        uint16_t id = (uint16_t)(first + kOpSetRow + i);
        if (!q || d[i].k < kOne) {
            fold_quad(f, id, layer, d[i], 0, v, al);
            continue;
        }
        int w = q->key == kRowHead ? 0 : row_right(from, row), x = kX1 - w - kSetStub, y = d[i].top + d[i].dy;
        bool turns = kept && q->toggle && w > 0 && row_id(*q) == press_.turn_id;
        bool split = w > 0 && (away > 0 || rides || turns || stays);
        bool hid = seek_hides(y, y + kTextSlotH, now);
        Rect s = text_slot(d[i].slot), clip = Rect{kScreen.x0, d[i].top, kScreen.x1, d[i].top + d[i].h}.intersect(v);
        Rect name = clip, val = clip;
        if (split)
            name.x1 = std::min(name.x1, x - (rides ? pose.d : 0));
        if (cuts) {
            name.x0 = kX0 - kRowInk;
            name.x1 = std::min(name.x1, row_end(sd, row, split));
        }
        if (hid)
            name.x1 = std::min(name.x1, row_ink(sd, row, true) + kRail - kX1);
        set_quad(f, id, layer, s, 0, y, name, al);
        if (!split || hid)
            continue;
        int vd = stays ? in_place(x, pose.s) - x : part(w + 2 * kSetStub, away) - (rides ? pose.d : 0);
        val.x0 = std::max(val.x0, x + vd);
        val.x1 = std::min(val.x1, edge);
        if (!turns) {
            set_quad(f, (uint16_t)(first + kOpSetValue + i), layer, s, vd, y, val, al);
            continue;
        }
        int foot = (stays ? kRail : edge) - set_len(*q, now, k, grow[i]);
        int white = part(al, turn_lit(press_.turn_id, now));
        const int alpha[kTurnWords] = {al, al - white, white};
        if (!f.add(OpKind::Group, (uint16_t)(first + kOpSetTurn)))
            continue;
        for (int j = 0; j < kTurnWords; j++) {
            Rect cell = turn_cell(j), room = clip;
            room.x0 = std::max(room.x0, j ? foot : kRail - (cell.x1 - cell.x0));
            room.x1 = std::min(room.x1, j ? edge : foot);
            set_quad(f, (uint16_t)(first + j), kStyText2, cell, kX1 + kSetStub - cell.x1 + vd, y, room, alpha[j]);
        }
        f.add(OpKind::End, 0);
    }
    press_ops(f, first, side, v, true, now);
}

int Style::bar_at(const BarPull& b, int finger)
{
    fx q = eased(Curve::Soft, std::abs(finger - b.from - b.lead), kTravel);
    return finger + fx_round(fx_mul(fx_int(b.at - b.from - b.lead), kOne - q));
}

int Style::bar_now(BarRun& b, int64_t now)
{
    if (!runs(b.at, now, ms_of(tok::rail_panelMs))) {
        b.at = -1;
        return b.finger;
    }
    return b.finger + part(b.off, kOne - eased(Curve::Soft, now - b.at, ms_of(tok::rail_panelMs)));
}

fx Style::value_away(int64_t now) const
{
    if (!pr_.bare)
        return 0;
    return pr_.bare_at < 0 ? kOne : eased(Curve::Soft, now - pr_.bare_at, ms_of(tok::rail_panelMs));
}

void Style::value_gone(uint32_t seq)
{
    view_out_ = seq;
    if (viewing() && vent_.key == seq && vent_.move == Move::Rest)
        view_in_ = seq;
}

fx Style::value_hit(const Quest& q, int i, int64_t now) const
{
    return q.lit != i ? 0 : q.hit < 0 ? kOne : eased(Curve::Soft, now - q.hit, ms_of(tok::rail_answerMs));
}

uint32_t Style::value_ground(const Quest& q, int i, fx hit, int64_t now) const
{
    uint32_t held = mix(roles_.fill, (roles_.fill_a * 100 + 128) / 256, roles_.toast);
    return key_mix(key_mix(roles_.toast, held, value_level(q, i, now)), roles_.accent, hit);
}

fx Style::value_level(const Quest& q, int i, int64_t now) const
{
    if (!q.value || q.level || (q.turn < 0 && q.v.mark < q.v.lead) || (i != q.to && i != q.was))
        return 0;
    fx on = q.turn < 0 ? kOne : eased(Curve::Soft, now - q.turn, ms_of(tok::rail_answerMs));
    fx lv = i == q.to ? on : kOne - on;
    return q.lit < 0 ? lv : fx_mul(lv, kOne - value_hit(q, q.lit, now));
}

int Style::value_top(const Quest& q, int i) const
{
    Rect t = quest_tile(q, 0, kPullX0);
    return i < 0 || i >= (int)q.lv.at.size() ? t.y1 : t.y1 - part(t.y1 - t.y0, q.lv.at[(size_t)i]);
}

int Style::value_light(const Quest& q, int64_t now) const
{
    int to = value_top(q, q.to), ms = ms_of(tok::rail_answerMs);
    if (q.slides)
        return q.light;
    return runs(q.turn, now, ms) ? between(q.light0, to, eased(Curve::Level, now - q.turn, ms)) : to;
}

int Style::value_near(const Quest& q, int y) const
{
    int at = 0;
    for (int i = 1; i < (int)q.lv.at.size(); i++)
        if (std::abs(value_top(q, i) - y) < std::abs(value_top(q, at) - y))
            at = i;
    return at;
}

bool Style::value_moving(int64_t now) const
{
    int ms = ms_of(tok::rail_answerMs);
    return valuing() && (runs(qu_.turn, now, ms) || runs(qu_.hit, now, ms) || (qu_.slides && qu_.pull.at >= 0) ||
                         runs(pr_.bare_at, now, ms_of(tok::rail_panelMs)));
}

int64_t Style::value_wake() const
{
    if (!valuing() || !qu_.in || pr_.close >= 0 || qu_.slides || pr_.down || pr_.sc.moving())
        return -1;
    return qu_.pick >= 0 ? qu_.pick : qu_.last >= 0 ? qu_.last + ms_of(tok::rail_menuHold) : -1;
}

bool Style::value_due(int64_t now) const
{
    int64_t w = value_wake();
    return w >= 0 && now >= w;
}

void Style::value_run(int to, int64_t now)
{
    Quest& q = qu_;
    int n = (int)q.words.size();
    q.light0 = q.level ? value_light(q, now) : 0;
    q.was = std::exchange(q.to, std::clamp(to, 0, std::max(n - 1, 0)));
    if (q.was == q.to)
        q.was = -1;
    q.slides = q.armed = false;
    q.turn = q.last = now;
    q.pick = -1;
    seq_++;
    log_info("funeos: style value %d to %d of %d at %lld\n", q.v.key, q.to, n, (long long)now);
}

void Style::value_turn(int by, int64_t now)
{
    if (qu_.slides || qu_.lit >= 0 || qu_.pick >= 0)
        return;
    int to = qu_.to + by;
    if (value_marked() && to >= 0 && to < (int)qu_.words.size())
        value_run(to, now);
    else if (qu_.last >= 0)
        qu_.last = now;
}

bool Style::value_key(int key, int64_t now)
{
    if (!valuing() || pr_.close >= 0)
        return false;
    value_keys_ |= skip_bit(key);
    if (swap_)
        key = key == board::kKeyPrev ? board::kKeyNext : board::kKeyPrev;
    value_turn(key_place(key) < key_place(board::kKeyPlay) ? -1 : 1, now);
    return true;
}

bool Style::value_vol(int up, int64_t now)
{
    if (!valuing())
        return value_wanted() && !view_.acts;
    if (pr_.close >= 0 || qu_.acts)
        return false;
    value_turn(-up, now);
    return true;
}

int Style::value_live() const
{
    return valuing() && qu_.level && pr_.close < 0 ? qu_.v.lead + qu_.to : -1;
}

bool Style::value_typed(int x, int y) const
{
    Rect b = value_number();
    return x >= b.x0 && x < b.x1 && y >= b.y0 && y < b.y1;
}

void Style::value_play(int64_t now)
{
    if (!valuing() || pr_.close >= 0 || qu_.slides || qu_.pick >= 0)
        return;
    qu_.quiet = true;
    qu_.pick = now;
    seq_++;
}

bool Style::value_close(int64_t now)
{
    if (!valuing() || pr_.close >= 0)
        return !valuing() && value_wanted();
    value_lift(now);
    value_play(now);
    return true;
}

void Style::value_down(int y, int64_t now)
{
    value_lift(now);
    qu_.last = -1;
    qu_.armed = qu_.level;
    qu_.hold = pr_.down && qu_.level && qu_.press >= 0 && !value_typed(qu_.x, y) ? now + ms_of(tok::input_keyHoldMs)
                                                                                 : -1;
    qu_.light = qu_.level ? value_light(qu_, now) : 0;
    qu_.y = y;
}

void Style::value_move(int y, int64_t now)
{
    int top = value_top(qu_, 0), low = value_top(qu_, (int)qu_.lv.at.size() - 1);
    if (!qu_.slides) {
        qu_.pull = bar_run(qu_.light, y, now);
        qu_.slides = true;
        qu_.turn = qu_.hold = -1;
    }
    qu_.pull.finger = y;
    qu_.light = std::clamp(bar_now(qu_.pull, now), std::min(top, low), std::max(top, low));
    qu_.to = value_near(qu_, qu_.light);
    seq_++;
}

void Style::value_follow(int64_t now)
{
    if (!valuing())
        return;
    if (qu_.hold >= 0 && now >= qu_.hold) {
        qu_.hold = -1;
        if (qu_.armed && pr_.down && !qu_.slides) {
            dev_did(DevDid::Hold, DevZone::ChoiceRail, now);
            value_move(qu_.y, now);
        }
    } else if (qu_.slides && qu_.pull.at >= 0) {
        value_move(qu_.pull.finger, now);
    }
}

void Style::value_tap(int item, int y, int64_t now)
{
    if (qu_.level) {
        value_run(value_near(qu_, y), now);
        return;
    }
    if (item != qu_.to || !value_marked()) {
        qu_.was = value_marked() ? qu_.to : -1;
        qu_.to = item;
        qu_.turn = value_marked() ? now : -1;
    }
    Rect t = quest_tile(qu_, item - quest_first(qu_), kPullX0);
    ans_y_ = (t.y0 + t.y1) / 2;
    qu_.lit = item;
    qu_.hit = now;
    qu_.quiet = false;
    qu_.pick = now + ms_of(tok::rail_answerMs);
    seq_++;
}

void Style::value_lift(int64_t now)
{
    if (!valuing())
        return;
    if (qu_.slides)
        value_run(value_near(qu_, qu_.pull.finger), now);
    qu_.armed = false;
    qu_.hold = -1;
    if (qu_.in)
        qu_.last = now;
}

bool Style::map_side(const Side& sd) const
{
    return set_side(sd) && set_secs_.size() > 1 && limit_of(sd) > 0;
}

fx Style::map_wide(int64_t now) const
{
    if (mp_.on)
        return fx_lerp(mp_.s0, kOne, eased(Curve::Soft, now - mp_.in, ms_of(tok::rail_panelMs)));
    if (mp_.out < 0)
        return 0;
    return fx_mul(mp_.s0, kOne - eased(Curve::Soft, now - mp_.out, ms_of(tok::rail_panelMs)));
}

int Style::map_at(fx y) const
{
    int len = set_tops_.back(), py = (int)(fx_mul(y, tok::u) >> kFxBits);
    return std::clamp((int)((int64_t)(py - kTop) * len / (kScreen.y1 - kTop)), 0, len - 1);
}

pos64 Style::map_pos(fx y) const { return (y - px_pos(kTop)) * set_tops_.back() / (kScreen.y1 - kTop); }

void Style::map_open(fx y, int64_t now)
{
    mp_.s0 = map_wide(now);
    mp_.arm = false;
    mp_.on = true;
    mp_.in = now;
    mp_.out = mp_.till = -1;
    mp_.pick = -1;
    mp_.y = y;
    scroll_.stop();
    edge_.reset();
    pull_disarm();
    press_cancel(now);
    hold_clear();
    tap_ok_ = false;
    seq_++;
}

void Style::map_start(fx y, int64_t ms, int64_t now)
{
    map_open(y, now);
    pos64 s = scroll_.pos_in(), grip = map_pos(down_y_) - s, view = px_pos(kView);
    mp_.grip = grip >= 0 && grip <= view ? grip : view / 2;
    pos64 to = map_goal();
    mp_.grip = map_pos(y) - to;
    mp_.off = s - to;
    vel_.clear();
    vel_.add(ms, (fx)-to);
    map_names();
    dev_did(DevDid::Drag, DevZone::Map, now);
    log_info("funeos: style map drag at %lld from %d to %d\n", (long long)now, px64(s), px64(to));
}

void Style::map_hold(int64_t now)
{
    mp_.due = -1;
    if (!down_ || busy() || pr_.on || sw_.on || !map_side(sides_[front_]))
        return;
    dev_did(DevDid::Hold, DevZone::Map, now);
    drag_.reset();
    map_start(band_y_, now, now);
}

void Style::map_tap(fx y, int64_t now)
{
    int at = map_at(y), i = (int)set_secs_.size() - 1, ms = ms_of(tok::rail_panelMs);
    while (i > 0 && set_tops_[(size_t)set_secs_[(size_t)i]] > at)
        i--;
    int from = px64(scroll_.pos()), to = set_tops_[(size_t)set_secs_[(size_t)i]];
    if (at - to > kView)
        to = at - kView / 2;
    map_open(y, now);
    mp_.pick = i;
    mp_.till = now + ms;
    map_names();
    scroll_.animate(now, std::clamp<pos64>(px_pos(to), 0, scroll_.limit()), ms, Curve::Arrive);
    log_info("funeos: style map tap at %lld section %d from %d to %d\n", (long long)now, i, from, to);
}

void Style::map_move(const Event& e)
{
    if (set_tops_.empty() || mp_.till >= 0)
        return;
    mp_.y = e.y;
    vel_.add(e.ms, (fx)-map_goal());
    map_names();
    seq_++;
}

void Style::map_follow(int64_t now)
{
    if (!mp_.on || mp_.till >= 0 || busy() || set_tops_.empty())
        return;
    pos64 p = map_goal() + mp_.off * (kOne - eased(Curve::Soft, now - mp_.in, ms_of(tok::rail_panelMs))) / kOne;
    if (p != scroll_.pos())
        scroll_.set(p);
}

bool Style::map_lift(int64_t now)
{
    if (!mp_.on || mp_.till >= 0 || busy() || set_tops_.empty())
        return false;
    int64_t left = mp_.in + ms_of(tok::rail_panelMs) - now;
    map_follow(now);
    if (left <= 0 || !mp_.off)
        return false;
    scroll_.animate(now, map_goal(), (int)left, Curve::Arrive);
    return true;
}

void Style::map_end(int64_t now)
{
    mp_.arm = false;
    if (!mp_.on)
        return;
    mp_.s0 = map_wide(now);
    mp_.on = false;
    mp_.out = now;
    mp_.till = -1;
    seq_++;
}

fx Style::map_place(int& y) const
{
    int half = px_of(tok::rail_menuTile) / 2, py = (int)(fx_mul(mp_.y, tok::u) >> kFxBits), my = map_y(map_at(mp_.y));
    y = std::clamp(py, kTop + half, kScreen.y1 - half);
    if (mp_.pick >= 0)
        return fx_int(std::min(mp_.pick, (int)set_secs_.size() - 1));
    fx pos = 0;
    for (size_t i = 1; i < set_secs_.size(); i++)
        pos += smooth(my - map_y(set_tops_[(size_t)set_secs_[i]]) + kEdgeRoll, 2 * kEdgeRoll);
    return pos;
}

void Style::map_names()
{
    int y = 0, n = (int)set_secs_.size();
    if (!n || set_.rows.empty() || !set_side(sides_[front_]))
        return;
    fx pos = map_place(y);
    int i = std::min(pos >> kFxBits, n - 1), py = (int)(fx_mul(mp_.y, tok::u) >> kFxBits);
    int y0 = map_y(set_tops_[(size_t)set_secs_[(size_t)i]]);
    int y1 = i + 1 < n ? map_y(set_tops_[(size_t)set_secs_[(size_t)i + 1]]) : kScreen.y1;
    int j = (pos & (kOne - 1)) || 2 * py >= y0 + y1 ? i + 1 : i - 1;
    for (int k : {i, j < 0 || j >= n ? i : j}) {
        size_t slot = (size_t)(k % kTabSlots);
        if (mp_.sec[slot] == k)
            continue;
        const SetRow& r = set_.rows[0][(size_t)set_secs_[(size_t)k]];
        mp_.sec[slot] = k;
        tval_.text[slot] = cased(r.title);
        mp_.w[slot] = (fonts_.width64(kSectionText, tval_.text[slot].c_str()) + 63) / 64;
        bump_slot(tab_slot((int)slot));
    }
}

void Style::map_tab(Frame& f, uint16_t first, int64_t now) const
{
    fx g = map_wide(now);
    if (g <= 0 || running() || !set_side(sides_[front_]) || set_secs_.empty())
        return;
    int y = 0, half = px_of(tok::rail_menuTile) / 2, n = (int)set_secs_.size();
    fx pos = map_place(y);
    int i = std::min(pos >> kFxBits, n - 1), j = std::min(i + 1, n - 1);
    fx q = std::clamp<fx>(pos - fx_int(i), 0, kOne);
    auto wide = [&](int k) { return mp_.w[k % kTabSlots] + 2 * kPad; };
    int right = kRail - part(kSetWide, g), w = q > 0 ? between(wide(i), wide(j), q) : wide(i);
    Rect b{right - part(w, g), y - half, right, y + half};
    if (Op* o = f.add(OpKind::Group, (uint16_t)(first + kOpSetTab)))
        o->clip = b;
    if (Op* o = f.add(OpKind::Fill, first)) {
        o->src = b;
        o->rgb = roles_.key;
    }
    auto name = [&](uint16_t id, int k, int dy) {
        Rect s = tab_slot(k % kTabSlots);
        if (mp_.sec[k % kTabSlots] == k)
            set_quad(f, id, kStyText2, {s.x0, s.y0, s.x0 + mp_.w[k % kTabSlots], s.y1}, b.x0 + kPad - s.x0,
                     y - kDigitH / 2 + dy, b, 256);
    };
    name((uint16_t)(first + 1), i, -part(2 * half, q));
    if (q > 0 && j != i)
        name((uint16_t)(first + 2), j, part(2 * half, kOne - q));
    f.add(OpKind::End, 0);
}

fx Style::map_turn(bool last, int64_t now) const
{
    int ms = ms_of(tok::rail_answerMs), page = ms_of(tok::rail_pageMs);
    if (!sw_.on)
        return eased(Curve::Soft, now - move_.at - (last ? page - ms : 0), ms);
    fx share = fx_div(fx_int(ms), fx_int(page)), u = swipe_u();
    return std::clamp<fx>(fx_div(last ? u - (kOne - share) : u, share), 0, kOne);
}

fx Style::map_g(int64_t now, int& side) const
{
    side = front_;
    if (lk_.on)
        return set_side(sides_[front_]) ? lock_part(1 - (double)ms_of(tok::rail_answerMs) / ms_of(tok::rail_pageMs), 1)
                                        : 0;
    if (!running() || wipes())
        return set_side(sides_[front_]) ? kOne : 0;
    side = set_side(sides_[move_.to]) ? move_.to : move_.from;
    if (!set_side(sides_[side]))
        return 0;
    return side == move_.to ? map_turn(true, now) : kOne - map_turn(false, now);
}

int Style::map_own(int64_t now) const
{
    int side = 0;
    fx g = map_g(now, side);
    if (running() && !wipes()) {
        fx own = side == move_.to ? map_turn(false, now) : kOne - map_turn(true, now);
        return set_side(sides_[side]) ? part(256, own) : 0;
    }
    return std::min(256, part(640, g));
}

void Style::map_ops(Frame& f, uint16_t first, int dx, int a, int64_t now) const
{
    int side = 0;
    fx g = map_g(now, side);
    if (set_tops_.empty() || g <= 0 || a <= 0)
        return;
    int x1 = px_of(tok::rail_glyphX1) + dx, x0 = px_of(tok::rail_glyphX0) + dx - part(kSetWide, map_wide(now));
    int y1 = 0, y0 = map_lit(sides_[side], now, y1);
    Rect r{x0, y0, x1, y1};
    if (Op* o = r.empty() ? nullptr : f.add(OpKind::Fill, first)) {
        o->src = r;
        o->rgb = roles_.key;
        o->a = part(a, g);
    }
}

}
