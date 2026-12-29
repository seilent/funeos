#include "style.h"

#include <algorithm>

#include "../core/curves.h"
#include "../core/gesture.h"
#include "../core/log.h"
#include "../lib/library.h"

namespace fd::style {

namespace {

fx eased(Curve c, int64_t t, int ms)
{
    return std::clamp<fx>(curve(c, fx_div(fx_int((int)std::clamp<int64_t>(t, 0, ms)), fx_int(ms))), 0, kOne);
}

}

void Style::set_ctl(const CtlFeed& c)
{
    if (c == ctl_feed_)
        return;
    ctl_feed_ = c;
    seq_++;
}

uint32_t Style::ctl_mask(const Side& sd) const
{
    constexpr uint32_t all = (1u << kCtls) - 1;
    if (queue_side(sd)) {
        const QueueSet* q = sd.lib.queue.get();
        uint32_t own = q && !q->mark.book ? 1u << kQueueShuffle | (queue_saves_ ? 1u << kQueueSave : 0u) : 0u;
        return q ? own | 1u << kQueueClear : 0u;
    }
    const Snapshot* s = sd.lib.snap.get();
    if (!s || sd.item == kNone)
        return s && sd.screen == (int)Screen::Songs && s->music_tracks() ? 1u << kCtlShuffle : 0;
    switch ((Screen)sd.screen) {
    case Screen::Album:
        if (shelf_album(sd.item))
            return sd.lib.epub(sd.item) ? 1u << kCtlPlay : 0;
        if (sd.item >= s->albums() || !s->album(sd.item).count)
            return 0;
        return s->book_album(sd.item) ? all & ~(1u << kCtlShuffle) : all;
    case Screen::Playlist:
        return sd.lib.lists && sd.item < sd.lib.lists->lists.size() && !sd.lib.lists->lists[sd.item].tracks.empty()
                   ? all
                   : 0;
    case Screen::ArtistAlbums:
        return sd.artist_rows.empty() ? 0 : all;
    case Screen::GenreAlbums:
        return sd.lib.genres && sd.item < sd.lib.genres->rows.size() && sd.lib.genres->rows[sd.item].count ? all : 0;
    case Screen::Folders:
        return sd.item && sd.lib.folders && sd.item < sd.lib.folders->count() && sd.lib.folders->dir(sd.item).total
                   ? all
                   : 0;
    default:
        return 0;
    }
}

int Style::ctl_lit(const Side& sd) const
{
    const Snapshot* s = sd.lib.snap.get();
    if (queue_side(sd))
        return (queue_.n > 0 ? ctl_feed_.shuffle : queue_shuffles_) ? kQueueShuffle : -1;
    if (sd.screen == (int)Screen::Songs)
        return ctl_feed_.library && ctl_feed_.shuffle ? kCtlShuffle : -1;
    Thing t = sd.screen == (int)Screen::Album          ? s && !shelf_album(sd.item) && s->book_album(sd.item) ? Thing::Book : Thing::Album
              : sd.screen == (int)Screen::Playlist     ? Thing::List
              : sd.screen == (int)Screen::ArtistAlbums ? Thing::Artist
              : sd.screen == (int)Screen::GenreAlbums  ? Thing::Genre
                                                       : Thing::Folder;
    if (ctl_feed_.from.thing != t || !(set_ref(t, sd.item) == ctl_feed_.from))
        return -1;
    return ctl_feed_.shuffle && t != Thing::Book ? kCtlShuffle : kCtlPlay;
}

int Style::queue_place(const Side& sd, int i) const { return __builtin_popcount(ctl_mask(sd) & ((1u << i) - 1)); }

int Style::ctl_x(int side, int i, int64_t now) const
{
    if (queue_side(sides_[side]))
        return ctl_at(side, queue_place(sides_[side], i), now);
    return ctl_at(side, sides_[side].screen == (int)Screen::Songs ? 0 : i, now);
}

int Style::ctl_at(int side, int i, int64_t now) const
{
    int x0 = px_of(tok::rail_contentX0), x1 = edge_of(sides_[side]);
    if (int d = pull_pose(side, now).d; d > 0)
        x1 = std::min(x1, px_of(tok::rail_contentX1) - d);
    else if (side == sq_src_ && menu_g(now) > 0)
        x1 = std::min(x1, sq_x(px_of(tok::rail_contentX1), squeeze_k(now)));
    return x0 + (x1 - kCtlSide - x0) * i / (kCtls - 1);
}

fx Style::ctl_hot(int side, int i, int64_t now) const
{
    int ms = ms_of(tok::rail_answerMs);
    if (ctl_.n != i || ctl_.side != side || ctl_.screen != sides_[side].screen || now < ctl_.at)
        return 0;
    if (ctl_.out >= 0 && now >= ctl_.out)
        return fx_mul(ctl_.from, kOne - eased(Curve::Soft, now - ctl_.out, ms));
    return eased(Curve::Soft, now - ctl_.at, ms);
}

bool Style::ctl_moving(int64_t now) const
{
    return ctl_.n >= 0 && now >= ctl_.at &&
           (ctl_.out >= 0 || (ctl_.keep && !ctl_.open) || runs(ctl_.at, now, ms_of(tok::rail_answerMs)));
}

void Style::ctl_start(int i, int64_t at)
{
    ctl_ = CtlRun{};
    ctl_.n = i;
    ctl_.side = front_;
    ctl_.screen = sides_[front_].screen;
    ctl_.at = at;
    seq_++;
}

void Style::ctl_cancel(int64_t now)
{
    if (ctl_.n < 0 || ctl_.out >= 0 || ctl_.keep)
        return;
    fx hot = ctl_hot(ctl_.side, ctl_.n, now);
    if (hot <= 0) {
        ctl_ = CtlRun{};
        return;
    }
    ctl_.from = hot;
    ctl_.out = now;
    seq_++;
}

void Style::ctl_step(int64_t now)
{
    int ms = ms_of(tok::rail_answerMs);
    if (ctl_.n < 0)
        return;
    if (ctl_.keep) {
        bool open = view_.open && !view_.closing && view_.rail && view_.acts;
        ctl_.open = ctl_.open || open;
        if (open || (!ctl_.open && now - ctl_.at < kMoveWaitMs))
            return;
        ctl_.keep = false;
        ctl_.out = now;
        seq_++;
    }
    if (ctl_.out >= 0 && now >= ctl_.out + ms) {
        ctl_ = CtlRun{};
        seq_++;
    }
}

void Style::hold_arm(Target t, int64_t now)
{
    hold_clear();
    hold_at_ = now + ms_of(tok::input_keyHoldMs);
    hold_t_ = t;
}

void Style::fold_open(const Verbs& v, int64_t now)
{
    if (v.n <= 0 || v.n > kVerbRows || v.side != front_ || busy() || fold_.on || !down_)
        return;
    fold_start(v, now);
}

void Style::fold_start(const Verbs& v, int64_t now)
{
    const Side& sd = sides_[v.side];
    bool cover = home_cover(v.held.hit), home = cover && v.held.hit != Hit::Heard, np = v.held.hit == Hit::Next;
    int head = px_of(tok::rail_statusH);
    int top = home ? std::clamp(home_edge(sd), head, px_of(tok::rail_homeItemsTop)) : np ? head : list_top(sd);
    int h = kCtlH;
    int below = kScreen.y1 - v.drawn.y1, above = v.drawn.y0 - top;
    fold_ = RowFold{};
    fold_.v = v;
    fold_.on = true;
    fold_.at = now;
    fold_.h = h;
    fold_.below = h <= below || (h > above && below >= above);
    fold_.cut = h <= below || h <= above ? 0 : h - std::max(below, above);
    fold_.edge = fold_.below ? v.drawn.y1 : v.drawn.y0;
    if (cover) {
        Rect a = cover_art(sd, v.held.hit, v.held.n);
        fold_.b0 = a.y0;
        fold_.b1 = a.y1;
    }
    verb_ = VerbRun{};
    verb_act_ = -1;
    fold_down_ = FoldDown::Hold;
    fold_from_ = now;
    edge_.reset();
    drag_.reset();
    scrub_arm_ = band_low_ = tap_ok_ = false;
    seq_++;
    log_info("funeos: style move rowfold open %d icons %s edge %d cut %d at %lld\n", v.n,
             fold_.below ? "below" : "above", fold_.edge, fold_.cut, (long long)now);
}

void Style::fold_close(int64_t now)
{
    lyric_shut(now);
    if (!fold_.on || fold_.out >= 0 || fold_.stay)
        return;
    fold_.g0 = fold_g(now);
    fold_.out = now;
    if (press_.row >= 0 && press_.side == fold_.v.side && press_.out < 0) {
        press_.lo = press_left(now);
        press_.out = now;
    }
    verb_out(now);
    seq_++;
    log_info("funeos: style move rowfold close at %lld from %d\n", (long long)now,
             fx_round(fx_mul(fx_int(256), fold_.g0)));
}

void Style::fold_heart(bool on)
{
    if (std::exchange(fold_.v.heart, on) != on)
        seq_++;
}

void Style::fold_key(int64_t now)
{
    if (fold_.more)
        return;
    if (fold_.on && fold_.out < 0)
        log_info("funeos: style move rowfold key at %lld\n", (long long)now);
    fold_close(now);
}

void Style::fold_drop()
{
    if (fold_.on || verb_.n >= 0)
        seq_++;
    fold_ = RowFold{};
    verb_ = VerbRun{};
    fold_down_ = FoldDown::None;
    verb_act_ = -1;
}

void Style::fold_end(int64_t now)
{
    log_info("funeos: style move rowfold landed at %lld\n", (long long)now);
    fold_drop();
}

void Style::fold_step(int64_t now)
{
    if (!fold_.on)
        return;
    if (int64_t due = fold_due(); due >= 0 && now >= due) {
        log_info("funeos: style move rowfold timer at %lld\n", (long long)due);
        fold_close(due);
    }
    verb_step(now);
    if (fold_.more && !pr_.on && !fold_.leads && !verb_.keep)
        fold_freed();
    if (fold_.out >= 0 && now >= fold_.out + ms_of(tok::rail_panelMs))
        fold_end(now);
}

int64_t Style::fold_due() const
{
    if (!fold_.on)
        return sheet_.due;
    if (fold_.out >= 0 || fold_.stay || fold_.more || fold_down_ != FoldDown::None)
        return -1;
    return std::max(fold_.at + ms_of(tok::rail_panelMs), fold_.lift) + ms_of(tok::rail_menuHold);
}

bool Style::fold_moving(int64_t now) const
{
    if (!fold_.on)
        return false;
    bool fold = (!fold_.stay && runs(fold_.at, now, ms_of(tok::rail_panelMs))) || fold_.out >= 0;
    return fold || verb_.old >= 0 ||
           (verb_.n >= 0 && (runs(verb_.at, now, ms_of(tok::rail_answerMs)) || verb_.out >= 0 ||
                             (verb_.keep && !verb_.open)));
}

fx Style::fold_g(int64_t now) const
{
    if (!fold_.on)
        return 0;
    if (fold_.stay)
        return fold_.g0;
    int ms = ms_of(tok::rail_panelMs);
    if (fold_.out >= 0)
        return fx_mul(fold_.g0, kOne - eased(Curve::Arrive, now - fold_.out, ms));
    return eased(Curve::Arrive, now - fold_.at, ms);
}

int Style::fold_grown(int64_t now) const { return fx_round(fx_mul(fx_int(fold_.h), fold_g(now))); }

int Style::fold_cut(int64_t now) const { return fx_round(fx_mul(fx_int(fold_.cut), fold_g(now))); }

int Style::fold_edge(int64_t now) const
{
    int s = fold_cut(now);
    return fold_.edge + (fold_.below ? -s : s) + fold_lift(now);
}

int Style::fold_lift(int64_t now) const
{
    int side = fold_.v.side;
    PullPose p = pull_pose(side, now);
    if (!p.d)
        return 0;
    const Side& sd = sides_[side];
    if (sd.screen == (int)Screen::Np) {
        int y = next_row(fold_.v.held.n).y0 + fold_dy(side, fold_.v.held.n, now);
        return next_y(y, p) - y;
    }
    if (sd.screen != (int)Screen::Home)
        return -face_pull(sd);
    int y = fold_.below ? fold_.b1 : fold_.b0;
    return home_place(sd, y, home_pose(p)) - y + px64(sd.scroll);
}

int Style::fold_dy(int side, int row, int64_t now) const
{
    if (list_runs())
        return list_dy(side, row, now);
    int d = face_pull(sides_[side]);
    if (!fold_side(side))
        return (side == front_ && search_side(sides_[side]) ? find_dy(row) : 0) - d;
    if (const Side& sd = sides_[side]; fold_home())
        return heard_side(sd) ? -fold_hs(sd, {kScreen.x0, row_top(sd, row), kScreen.x1, row_top(sd, row + 1)}) : 0;
    int k = fold_.v.held.n, s = fold_cut(now), h = fold_grown(now);
    if (fold_.below)
        return (row > k ? h - s : -s) - d;
    return (row < k ? s - h : s) - d;
}

int Style::fold_hs(const Side& sd, Rect r) const
{
    if (!fold_home() || &sd != &sides_[fold_.v.side])
        return 0;
    int h = fold_grown(frame_now_), s = fold_cut(frame_now_);
    if (fold_.below)
        return r.y0 >= fold_.b1 ? s - h : s;
    return r.y1 <= fold_.b0 ? h - s : -s;
}

int Style::hero_dy(const Side&) const { return 0; }

int Style::fold_top(int64_t now) const { return fold_edge(now) - (fold_.below ? 0 : kCtlH); }

Rect Style::fold_map(Rect r, int64_t now) const
{
    int e = fold_edge(now);
    fx g = fold_g(now);
    auto at = [&](int y) { return e + fx_round(fx_mul(fx_int(y - e), g)); };
    return {r.x0, at(r.y0), r.x1, at(r.y1)};
}

Rect Style::fold_row(int i, int64_t now) const
{
    int side = fold_.v.side, y = fold_top(now), slot = verb_slot(i), x = ctl_at(side, slot, now) + kCtlSide / 2;
    int half = (ctl_at(side, kCtlMore, now) - ctl_at(side, 0, now)) / (kCtls - 1) / 2;
    return fold_map({slot ? x - half : kScreen.x0, y, slot == kCtlMore ? px_of(tok::rail_x0) : x + half, y + kCtlH},
                    now);
}

int Style::fold_at(int x, int y, int64_t now) const
{
    for (int i = 0; fold_.on && !fold_.stay && !fold_.more && !fold_closing() && i < fold_.v.n; i++) {
        Rect r = fold_row(i, now);
        if (x >= r.x0 && x < r.x1 && y >= r.y0 && y < r.y1)
            return i;
    }
    return -1;
}

Rect Style::fold_art() const
{
    if (!fold_.on)
        return {};
    const Side& sd = sides_[fold_.v.side];
    if (fold_home() && fold_.v.held.hit == Hit::Heard)
        return heard_whole(sd, fold_.v.held.n);
    if (fold_home()) {
        Rect a = home_drawn(sd, cover_art(fold_.v.held.hit == Hit::Pin, fold_.v.held.n));
        return a.x1 - a.x0 == kRecentSide && a.y1 - a.y0 == kRecentSide ? a : Rect{};
    }
    if (!art_list(sd))
        return {};
    Rect a = row_art(sd, fold_.v.held.n);
    int dy = fold_dy(fold_.v.side, fold_.v.held.n, frame_now_);
    return {a.x0, a.y0 + dy, a.x1, a.y1 + dy};
}

Act Style::fold_event(const Event& e, int64_t now)
{
    if (e.kind == Ev::TouchDown) {
        if (fold_.more)
            return Act::None;
        fold_down_ = FoldDown::Touch;
        fold_from_ = now;
        Event p = std_event(e);
        int i = fold_at(p.px_x >> kFxBits, p.px_y >> kFxBits, now);
        if (i >= 0)
            verb_press(i, now);
        seq_++;
        return Act::None;
    }
    if (e.kind == Ev::TouchMove) {
        if (fold_down_ == FoldDown::Touch && down_ && !touch_tap(down_x_, down_y_, e.x, e.y))
            fold_close(now);
        return Act::None;
    }
    if (e.kind != Ev::TouchUp)
        return Act::None;
    FoldDown was = std::exchange(fold_down_, FoldDown::None);
    bool tap = down_ && touch_tap(down_x_, down_y_, e.x, e.y);
    down_ = false;
    if (!fold_.on)
        return Act::None;
    if (fold_.out < 0)
        fold_.lift = now;
    if (was != FoldDown::Touch || fold_.stay || fold_closing())
        return Act::None;
    Event p = std_event(e);
    int i = fold_at(p.px_x >> kFxBits, p.px_y >> kFxBits, now);
    if (tap)
        dev_tap(now);
    if (tap && i >= 0 && i == verb_.n && verb_.out < 0 && verb_.down >= fold_from_) {
        verb_take(i, now);
        return Act::Verb;
    }
    fold_close(now);
    return Act::None;
}

int Style::verb_cell(int i) const
{
    switch (fold_.v.verb[i]) {
    case Verb::Play:
        return kCtlPlay;
    case Verb::Shuffle:
        return kCtlShuffle;
    case Verb::Next:
        return kCtlNext;
    case Verb::Add:
        return kCtlAdd;
    case Verb::More:
        return kCtlMore;
    case Verb::Up:
        return kCtlUp;
    case Verb::Down:
        return kCtlDown;
    case Verb::Heart:
        return fold_.v.heart ? kCtlHearted : kCtlHeart;
    case Verb::Remove:
        return kCtlRemove;
    default:
        return -1;
    }
}

int Style::verb_slot(int i) const { return fold_.v.verb[0] == Verb::Play ? verb_cell(i) : i; }

int Style::verb_lit() const
{
    Thing t = fold_.v.thing;
    if (!fold_.on || t == Thing::Song || t == Thing::Chapter || ctl_feed_.from.thing != t ||
        !(set_ref(t, fold_.v.id) == ctl_feed_.from))
        return -1;
    return ctl_feed_.shuffle && t != Thing::Book ? kCtlShuffle : kCtlPlay;
}

bool Style::verb_box(int64_t now, Rect& b) const
{
    b = fold_.on && verb_act_ >= 0 && verb_act_ < fold_.v.n ? fold_row(verb_act_, now) : Rect{};
    return !b.empty();
}

fx Style::verb_hot(int i, int64_t now) const
{
    int ms = ms_of(tok::rail_answerMs);
    if (i == verb_.old && i != verb_.n)
        return fx_mul(verb_.old_from, kOne - eased(Curve::Soft, now - verb_.old_at, ms));
    if (i != verb_.n || now < verb_.at)
        return 0;
    if (verb_.out >= 0 && now >= verb_.out)
        return fx_mul(verb_.from, kOne - eased(Curve::Soft, now - verb_.out, ms));
    return eased(Curve::Soft, now - verb_.at, ms);
}

void Style::verb_press(int i, int64_t now)
{
    seq_++;
    if (i == verb_.n && verb_.out < 0) {
        verb_.down = now;
        return;
    }
    VerbRun was = verb_;
    fx hot = was.n >= 0 && was.n != i ? verb_hot(was.n, now) : 0;
    verb_ = VerbRun{};
    verb_.n = i;
    verb_.at = verb_.down = now;
    if (hot > 0) {
        verb_.old = was.n;
        verb_.old_from = hot;
        verb_.old_at = now;
    }
}

void Style::verb_out(int64_t now)
{
    if (verb_.n < 0 || verb_.out >= 0)
        return;
    verb_.from = verb_hot(verb_.n, now);
    verb_.out = now;
    verb_.keep = false;
    seq_++;
}

void Style::verb_step(int64_t now)
{
    int ms = ms_of(tok::rail_answerMs);
    if (verb_.n >= 0 && verb_.keep) {
        bool open = view_.open && !view_.closing && view_.rail && view_.acts;
        verb_.open = verb_.open || open;
        if (!open && (verb_.open || now - verb_.down >= kMoveWaitMs))
            verb_out(now);
    }
    if (verb_.old >= 0 && now >= verb_.old_at + ms) {
        verb_.old = -1;
        seq_++;
    }
    if (verb_.n >= 0 && verb_.out >= 0 && now >= verb_.out + ms) {
        verb_ = VerbRun{};
        seq_++;
    }
}

bool Style::fold_turn(int by, int64_t now)
{
    if (!fold_keyed())
        return false;
    int last = fold_.v.n - 1, i = fold_hand() ? std::clamp(verb_.n + by, 0, last) : by > 0 ? 0 : last;
    if (!fold_hand() || i != verb_.n)
        verb_press(i, now);
    fold_.lift = now;
    log_info("funeos: style move rowfold hand %d at %lld\n", i, (long long)now);
    return true;
}

bool Style::fold_pick(int64_t now)
{
    if (!fold_hand())
        return false;
    fold_.lift = now;
    verb_take(verb_.n, now);
    return true;
}

void Style::verb_take(int i, int64_t now)
{
    verb_act_ = i;
    verb_.down = now;
    if (fold_.v.verb[i] == Verb::More)
        fold_.more = verb_.keep = true;
    else
        verb_out(now);
    log_info("funeos: style move rowfold act %d at %lld\n", i, (long long)now);
}

void Style::fold_leads() { fold_.leads = fold_.more; }

void Style::fold_back() { fold_.back = fold_.more; }

void Style::fold_freed()
{
    if (!fold_.more)
        return;
    press_thin(false);
    fold_.more = fold_.back = fold_.leads = false;
    fold_.lift = frame_now_;
}

void Style::fold_ops(Frame& f, uint16_t first, int side, Rect view, int64_t now) const
{
    if (!fold_side(side) || fold_g(now) <= 0 || view.empty())
        return;
    Op* grp = f.add(OpKind::Group, (uint16_t)(first + kOpVerbs));
    if (!grp)
        return;
    int top = fold_top(now), y = top + (kCtlH - kCtlSide) / 2, lit = verb_lit();
    Rect at = fold_map({kScreen.x0, top, px_of(tok::rail_x0), top + kCtlH}, now), row = view.intersect(at);
    int up = fold_.more ? fold_lift(now) : 0;
    Rect rest = view.intersect({at.x0, at.y0 - up, at.x1, at.y1 - up});
    grp->clip = row.unite(rest);
    for (int i = 0; !row.empty() && i < fold_.v.n; i++) {
        int gone = 0, cell = verb_cell(i), d = cell == kCtlMore && fold_.more ? dots_d(side, now, gone) : 0;
        if (cell < 0)
            continue;
        Rect sign = square(ctl_at(side, verb_slot(i), now), d > 0 ? y - up : y, kCtlSide), in = d > 0 ? rest : row;
        fx hot = verb_hot(i, now);
        if (hot > 0)
            verb_drawn_ = sign.grow(kCtlSide / 2).intersect(in);
        ctl_sign(f, (uint16_t)(first + kVerbRows + (i == verb_.old)), (uint16_t)(first + i), sign,
                 cell == kCtlPlay && lit == cell && ctl_feed_.playing ? kCtlPause : cell,
                 lit == cell || cell == kCtlHearted ? roles_.key : roles_.light, hot, in, d, gone);
    }
    f.add(OpKind::End, 0);
}

void Style::verb_album(uint32_t album, int64_t now)
{
    if (!fold_.on || fold_.stay || busy())
        return;
    press_free(now);
    fx g = fold_g(now);
    Rect cover = fold_art(), b;
    if (!cover.empty())
        push_move(Screen::Album, album, now, cover, false);
    else if (verb_box(now, b))
        push_move(Screen::Album, album, now, b, false, Hit::None, true);
    else
        open(Screen::Album, album, now);
    if (!busy())
        return;
    fold_.g0 = g;
    fold_.stay = true;
    log_info("funeos: style move rowfold album %u %s at %lld\n", (unsigned)album,
             cover.empty() ? "carry" : "grow", (long long)now);
}

void Style::verb_artist(uint32_t artist, int64_t now)
{
    if (!fold_.on || fold_.stay || busy())
        return;
    press_free(now);
    fx g = fold_g(now);
    open(Screen::ArtistAlbums, artist, now);
    if (!busy())
        return;
    fold_.g0 = g;
    fold_.stay = true;
    log_info("funeos: style move rowfold artist %u at %lld\n", (unsigned)artist, (long long)now);
}

}
