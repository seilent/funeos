#include "style.h"

#include <algorithm>
#include <cstdio>
#include <iterator>

#include "../core/curves.h"
#include "../core/gesture.h"
#include "../core/log.h"
#include "../lib/library.h"

namespace fd::style {

namespace {

constexpr const char* kVerbWord[] = {"Play",        "Play next",    "Add to queue", "Shuffle", "Start over",
                                     "Go to album", "Go to artist", "Pin",          "Unpin",   "Remove",
                                     "Move up",     "Move down"};
static_assert(std::size(kVerbWord) == (size_t)kVerbWords, "every action has its word, in the Verb order");
constexpr TextStyle kVerbText{Weight::StyleSemiBold, px_of(tok::rail_textTitle)};

fx eased(Curve c, int64_t t, int ms)
{
    return std::clamp<fx>(curve(c, fx_div(fx_int((int)std::clamp<int64_t>(t, 0, ms)), fx_int(ms))), 0, kOne);
}

}

void Style::write_verbs()
{
    uint32_t epoch = fonts_.owed_epoch(), deferred = fonts_.deferrals();
    bool ok = true, fits = true;
    int x = 0, line = 0;
    Surface m = mark_.surface();
    for (int i = 0; i < kVerbWords; i++) {
        int w = ((fonts_.width64(kVerbText, kVerbWord[i]) + 63) / 64 + 15) / 16 * 16;
        if (x + w > (line + 1 < kVerbLines ? kMarkW : kCtlX)) {
            x = 0;
            line++;
        }
        verb_cell_[i] = {};
        if (line >= kVerbLines || w > kMarkW) {
            fits = false;
            continue;
        }
        Rect r{x, kVerbY + line * kTextSlotH, x + w, kVerbY + (line + 1) * kTextSlotH};
        x += w;
        Buffer scratch(w, kTextSlotH);
        Canvas c(scratch.surface());
        c.fill({0, 0, w, kTextSlotH}, 0);
        ok = fonts_.draw(c, kVerbText, kVerbWord[i], 0, kVerbBase, 0xffffff, 256) && ok;
        Surface s = scratch.surface();
        for (int y = 0; y < kTextSlotH; y++)
            for (int px = 0; px < w; px++)
                m.at(r.x0 + px, r.y0 + y) = LiveF::pack((LiveF::unpack(s.at(px, y)) >> 8 & 255) << 8);
        verb_cell_[i] = r;
    }
    verbs_ = ok && fits && fonts_.owed_epoch() == epoch;
    if (!verbs_) {
        verbs_failed_ = !fits || (!fonts_.owes() && fonts_.deferrals() == deferred);
        verbs_rev_ = fonts_.plain_rev();
        if (verbs_failed_ && !std::exchange(verbs_said_, true))
            fprintf(stderr, "funeos: style action words not drawn, %s\n", fits ? "no glyph owed" : "past their rows");
        return;
    }
    mark_gen_++;
    seq_++;
    log_info("funeos: style marks action words written, %d of %d rows, the last to x %d of %d\n", line + 1,
             kVerbLines, x, kCtlX);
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
    const Snapshot* s = sd.lib.snap.get();
    if (!s || sd.item == kNone)
        return s && sd.screen == (int)Screen::Songs && s->music_tracks() ? 1u << kCtlShuffle : 0;
    switch ((Screen)sd.screen) {
    case Screen::Album:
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
    if (sd.screen == (int)Screen::Songs)
        return ctl_feed_.library && ctl_feed_.shuffle ? kCtlShuffle : -1;
    Thing t = sd.screen == (int)Screen::Album          ? s && s->book_album(sd.item) ? Thing::Book : Thing::Album
              : sd.screen == (int)Screen::Playlist     ? Thing::List
              : sd.screen == (int)Screen::ArtistAlbums ? Thing::Artist
              : sd.screen == (int)Screen::GenreAlbums  ? Thing::Genre
                                                       : Thing::Folder;
    if (ctl_feed_.from.thing != t || !(set_ref(t, sd.item) == ctl_feed_.from))
        return -1;
    return ctl_feed_.shuffle && t != Thing::Book ? kCtlShuffle : kCtlPlay;
}

int Style::ctl_x(int side, int i, int64_t now) const
{
    int x0 = px_of(tok::rail_contentX0), x1 = edge_of(sides_[side]);
    if (int d = pull_pose(side, now).d; d > 0)
        x1 = std::min(x1, px_of(tok::rail_contentX1) - d);
    else if (side == sq_src_ && menu_g(now) > 0)
        x1 = std::min(x1, sq_x(px_of(tok::rail_contentX1), squeeze_k(now)));
    if (sides_[side].screen == (int)Screen::Songs)
        i = 0;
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

bool Style::verbs_whole(const Verbs& v) const
{
    if (!verbs_)
        return false;
    for (int i = 0; i < v.n; i++)
        if (verb_cell_[(int)v.verb[i]].empty())
            return false;
    return true;
}

void Style::fold_open(const Verbs& v, int64_t now)
{
    if (v.n <= 0 || v.n > kVerbRows || v.side != front_ || busy() || fold_.on || !down_)
        return;
    if (verbs_whole(v)) {
        fold_start(v, now);
        return;
    }
    ask_ = v;
    ask_at_ = now;
    log_info("funeos: style move rowfold waits for its words at %lld\n", (long long)now);
}

void Style::fold_start(const Verbs& v, int64_t now)
{
    const Side& sd = sides_[v.side];
    bool cover = home_cover(v.held.hit), home = cover && v.held.hit != Hit::Heard, np = v.held.hit == Hit::Next;
    int head = px_of(tok::rail_statusH);
    int top = home ? std::clamp(home_edge(sd), head, px_of(tok::rail_homeItemsTop)) : np ? head : list_top(sd);
    int h = v.n * px_of(tok::rail_textPitch);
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
    verb_ = Press{};
    verb_act_ = -1;
    fold_down_ = FoldDown::Hold;
    fold_from_ = now;
    edge_.reset();
    drag_.reset();
    scrub_arm_ = band_low_ = tap_ok_ = false;
    seq_++;
    log_info("funeos: style move rowfold open %d rows %s edge %d cut %d at %lld\n", v.n,
             fold_.below ? "below" : "above", fold_.edge, fold_.cut, (long long)now);
}

void Style::fold_set(const Verbs& v, int64_t now)
{
    if (!fold_.on || v.side != fold_.v.side || v.n != fold_.v.n)
        return;
    std::copy(v.verb, v.verb + kVerbRows, fold_.v.verb);
    if (fold_down_ == FoldDown::None && fold_.out < 0)
        fold_.lift = now;
    seq_++;
}

void Style::fold_close(int64_t now)
{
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

void Style::fold_key(int64_t now)
{
    if (fold_.on && fold_.out < 0)
        log_info("funeos: style move rowfold key at %lld\n", (long long)now);
    fold_close(now);
}

void Style::fold_drop()
{
    if (fold_.on || verb_.row >= 0)
        seq_++;
    fold_ = RowFold{};
    verb_ = Press{};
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
    if (fold_.out >= 0 && now >= fold_.out + ms_of(tok::rail_panelMs))
        fold_end(now);
}

int64_t Style::fold_due() const
{
    if (!fold_.on)
        return sheet_.due;
    if (fold_.out >= 0 || fold_.stay || fold_down_ != FoldDown::None)
        return -1;
    return std::max(fold_.at + ms_of(tok::rail_panelMs), fold_.lift) + ms_of(tok::rail_menuHold);
}

bool Style::fold_moving(int64_t now) const
{
    if (ask_at_ >= 0)
        return true;
    if (!fold_.on)
        return false;
    bool fold = (!fold_.stay && runs(fold_.at, now, ms_of(tok::rail_panelMs))) || fold_.out >= 0;
    return fold || (verb_.row >= 0 && (runs(verb_.at, now, ms_of(tok::rail_answerMs)) ||
                                       runs(verb_.move, now, ms_of(tok::rail_answerMs)) || verb_.out >= 0 ||
                                       verb_.lift >= 0));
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
    return fold_.edge + (fold_.below ? -s : s);
}

int Style::fold_dy(int side, int row, int64_t now) const
{
    if (int d = face_pull(sides_[side]); d > 0)
        return -d;
    if (!fold_side(side))
        return 0;
    if (const Side& sd = sides_[side]; fold_home())
        return heard_side(sd) ? -fold_hs(sd, {kScreen.x0, row_top(sd, row), kScreen.x1, row_top(sd, row + 1)}) : 0;
    int k = fold_.v.held.n, s = fold_cut(now), h = fold_grown(now);
    if (fold_.below)
        return row > k ? h - s : -s;
    return row < k ? s - h : s;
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

int Style::fold_top(int i, int64_t now) const
{
    int p = px_of(tok::rail_textPitch), e = fold_edge(now);
    return fold_.below ? e + i * p : e - (fold_.v.n - i) * p;
}

Rect Style::fold_map(Rect r, int64_t now) const
{
    int e = fold_edge(now);
    fx g = fold_g(now);
    auto at = [&](int y) { return e + fx_round(fx_mul(fx_int(y - e), g)); };
    return {r.x0, at(r.y0), r.x1, at(r.y1)};
}

Rect Style::fold_row(int i, int64_t now) const
{
    int y = fold_top(i, now);
    return fold_map({kScreen.x0, y, px_of(tok::rail_x0), y + px_of(tok::rail_textPitch)}, now);
}

int Style::fold_at(int x, int y, int64_t now) const
{
    for (int i = 0; fold_.on && !fold_.stay && !fold_closing() && i < fold_.v.n; i++) {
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
    if (tap && i >= 0 && i == verb_.row && verb_.out < 0 && verb_.at >= fold_from_) {
        verb_.lift = now;
        verb_act_ = i;
        log_info("funeos: style move rowfold act %d at %lld\n", i, (long long)now);
        return Act::Verb;
    }
    fold_close(now);
    return Act::None;
}

int Style::verb_left(int64_t now) const
{
    auto ease = [](int from, int to, int64_t t, int ms) {
        return fx_round(fx_lerp(fx_int(from), fx_int(to), eased(Curve::Soft, t, ms)));
    };
    if (verb_.out >= 0 && now >= verb_.out)
        return ease(verb_.lo, px_of(tok::rail_x0), now - verb_.out, ms_of(tok::rail_answerMs));
    return ease(verb_.l0, px_of(tok::rail_focusX), now - verb_.at, ms_of(tok::rail_answerMs));
}

bool Style::verb_band(int64_t now, Rect& band) const
{
    if (!fold_.on || verb_.row < 0 || verb_.row >= fold_.v.n)
        return false;
    int inset = px_of(tok::rail_focusInset), e = fold_edge(now), tmove = ms_of(tok::rail_answerMs);
    int y0 = fold_top(verb_.row, now) + inset, y1 = y0 + px_of(tok::rail_textPitch) - 2 * inset;
    if (runs(verb_.move, now, tmove)) {
        fx q = eased(Curve::Sweep, now - verb_.move, tmove);
        y0 = fx_round(fx_lerp(fx_int(e + verb_.top0), fx_int(y0), q));
        y1 = fx_round(fx_lerp(fx_int(e + verb_.bottom0), fx_int(y1), q));
    }
    band = {verb_left(now), y0, px_of(tok::rail_x0), y1};
    return band.x0 < band.x1 && band.y0 < band.y1;
}

void Style::verb_press(int row, int64_t now)
{
    Rect b;
    if (verb_.row >= 0 && verb_.out >= 0 && verb_band(now, b)) {
        int e = fold_edge(now);
        verb_.old = verb_.row;
        verb_.move = now;
        verb_.top0 = b.y0 - e;
        verb_.bottom0 = b.y1 - e;
        verb_.l0 = b.x0;
    } else {
        verb_ = Press{};
        verb_.l0 = px_of(tok::rail_x0);
    }
    verb_.row = row;
    verb_.side = fold_.v.side;
    verb_.at = now;
    verb_.lift = verb_.out = -1;
    seq_++;
}

void Style::verb_out(int64_t now)
{
    if (verb_.row < 0 || verb_.out >= 0)
        return;
    verb_.lo = verb_left(now);
    verb_.out = now;
    seq_++;
}

void Style::verb_step(int64_t now)
{
    if (verb_.row < 0)
        return;
    if (verb_.lift >= 0 && verb_.out < 0) {
        verb_.lo = verb_left(verb_.lift);
        verb_.out = verb_.lift;
        seq_++;
    }
    if (verb_.out >= 0 && now - verb_.out >= ms_of(tok::rail_answerMs)) {
        verb_ = Press{};
        seq_++;
    }
}

void Style::verb_copy(Frame& f, uint16_t id, int top, Rect clip, int a) const
{
    int row = verb_.row;
    if (row < 0 || row >= fold_.v.n || clip.empty() || a <= 0)
        return;
    Rect c = verb_cell_[(int)fold_.v.verb[row]];
    Op* o = c.empty() ? nullptr : f.add(OpKind::Quad, id);
    if (!o)
        return;
    o->layer = kStyMark;
    o->version = mark_gen_;
    o->src = c;
    o->xf = Xform::at(fx_int(px_of(tok::rail_contentX0) - c.x0), fx_int(top + kTextSlotDy - c.y0));
    o->rgb = roles_.on_key;
    o->clip = clip;
    o->a = a;
}

void Style::fold_ops(Frame& f, uint16_t first, int side, Rect view, int64_t now) const
{
    fx g = fold_g(now);
    if (!fold_side(side) || g <= 0 || view.empty())
        return;
    Op* grp = f.add(OpKind::Group, (uint16_t)(first + kOpVerbs));
    if (!grp)
        return;
    int foot = fold_top(fold_.v.n - 1, now) + px_of(tok::rail_textPitch);
    grp->clip = view.intersect(fold_map({kScreen.x0, fold_top(0, now), px_of(tok::rail_x0), foot}, now));
    int x0 = px_of(tok::rail_contentX0);
    for (int i = 0; i < fold_.v.n; i++) {
        Rect c = verb_cell_[(int)fold_.v.verb[i]];
        Op* o = c.empty() ? nullptr : f.add(OpKind::Quad, (uint16_t)(first + i));
        if (!o)
            continue;
        o->layer = kStyMark;
        o->version = mark_gen_;
        o->src = c;
        o->xf = Xform::at(fx_int(x0 - c.x0), fx_int(fold_top(i, now) + kTextSlotDy - c.y0));
        o->rgb = roles_.light;
    }
    Rect b;
    if (verb_band(now, b)) {
        if (Op* o = f.add(OpKind::Fill, (uint16_t)(first + kVerbRows))) {
            o->src = b;
            o->rgb = roles_.key;
            verb_drawn_ = b.intersect(grp->clip);
        }
        verb_copy(f, (uint16_t)(first + kVerbRows + 1), fold_top(verb_.row, now), {b.x0, kScreen.y0, b.x1, kScreen.y1},
                  256);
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
    else if (verb_band(now, b))
        push_move(Screen::Album, album, now, fold_map(b, now), false, Hit::None, true);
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
