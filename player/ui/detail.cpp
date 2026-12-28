#include "detail.h"

#include <algorithm>

#include "../core/prof.h"
#include "../lib/section.h"
#include "../lib/util.h"
#include "accent.h"
#include "marks.h"
#include "nowplaying.h"
#include "size.h"

namespace fd {

namespace {

int to64(fx u) { return (to_px(u) + 512) >> 10; }
constexpr ArtistLay kArtist = artist_lay();
constexpr AlbumLay kAlbum = album_lay();

}

const char* const kArtistRingGlyphs[3] = {"play", "plus", "shuffle"};
const fx kArtistRingX[3] = {tok::detailRingX0, tok::detailRingX1, tok::detailRingX2};
const char* const kAlbumRingGlyphs[3] = {"play", "plus", "shuffle"};
const fx kAlbumRingX[3] = {tok::albumRingCx0, tok::albumRingCx1, tok::albumRingCx2};

void draw_detail_ring(Canvas& c, GlyphCache& g, const char* glyph, int cx, int cy, int size, bool focused, fx lit,
                      int alpha)
{
    int a = alpha256(focused ? tok::alpha_full : tok::alpha_mid) * alpha >> 8;
    int stroke = px(focused ? tok::ringStrokeFocused : tok::ringStrokeIdle);
    draw_ring_press(c, g, size, stroke, cx, cy, lit, alpha);
    draw_centered(c, g.ring(size, stroke), cx, cy, kWhite, a);
    draw_centered(c, g.glyph(glyph, size / 2), cx, cy, kWhite, a);
}

void tile_glow_text(const TileText& t, std::vector<GlowText>& out)
{
    glow_text_room(out, t.n);
    for (size_t i = 0; i < t.n; i++) {
        GlowText& g = out[i];
        g.st = t.ts;
        glow_line(g, t.name, t.rows[i].first, t.rows[i].second);
        g.x64 = t.x64;
        g.base = t.ys[i];
    }
}

void RingRow::box_x(int i, fx& x0, fx& x1) const
{
    fx half = (tok::detailBlockRing + tok::detailRingGap) / 2;
    fx c = lefts ? xs[i] + tok::detailBlockRing / 2 : xs[i];
    x0 = c - half;
    x1 = c + half;
}

void RingRow::box_y(fx& y0, fx& y1) const
{
    fx half = (tok::detailBlockRing + tok::detailRingGap) / 2;
    fx cy = tok::detailRingTop + tok::detailBlockRing / 2;
    y0 = cy - half;
    y1 = cy + half;
}

int RingRow::hit(fx sx) const
{
    int h = -1;
    for (int i = 0; i < count; i++) {
        fx x0, x1;
        box_x(i, x0, x1);
        if (sx >= x0 && sx < x1)
            h = i;
    }
    return h;
}

int RingRow::hit(fx x, fx y) const
{
    fx y0, y1, sy = to_std(y);
    box_y(y0, y1);
    return sy >= y0 && sy < y1 ? hit(to_std(x)) : -1;
}

void RingRow::draw(Canvas& c, GlyphCache& g, int cy, int size, int focused, int64_t now, bool lit, int a256)
{
    for (int i = 0; i < count; i++)
        draw_detail_ring(c, g, glyphs[i], cx(i, size), cy, size, focused == i, lit ? press[i].look(now) : 0, a256);
}

void RingRow::draw_press(Canvas& c, GlyphCache& g, int cy, int size, int64_t now, int a256)
{
    for (int i = 0; i < count; i++) {
        bool focused = on && ring == i;
        draw_ring_press(c, g, size, px(focused ? tok::ringStrokeFocused : tok::ringStrokeIdle), cx(i, size), cy,
                        press[i].look(now), a256);
    }
}

bool RingRow::pressing(int64_t now) const
{
    for (int i = 0; i < count; i++)
        if (press[i].stale(now))
            return true;
    return false;
}

int64_t RingRow::due(int64_t now, int64_t w) const
{
    for (int i = 0; i < count; i++) {
        int64_t d = press[i].due(now);
        if (d >= 0 && (w < 0 || d < w))
            w = d;
    }
    return w;
}

int RingRow::lit_row(int cy, int size, int focus, int64_t now, RingAt* at, fx* lit, int cap) const
{
    bool any = false;
    for (int i = 0; i < count; i++)
        any = any || press[i].lit(now) > 0;
    if (!any)
        return 0;
    int n = std::min(count, cap);
    for (int i = 0; i < n; i++) {
        at[i] = ring_at(i, cy, size, focus);
        lit[i] = press[i].lit(now);
    }
    return n;
}

RingAt RingRow::ring_at(int i, int cy, int size, int focus) const
{
    RingAt at;
    at.d = size;
    at.stroke = px(focus == i ? tok::ringStrokeFocused : tok::ringStrokeIdle);
    at.cx = cx(i, size);
    at.cy = cy;
    at.clip = kScreen;
    return at;
}

void RingRow::shown(int64_t now)
{
    for (int i = 0; i < count; i++)
        press[i].look(now);
}

bool RingRow::rest(int64_t now) const
{
    for (int i = 0; i < count; i++)
        if (!press[i].rest(now))
            return false;
    return true;
}

void RingRow::hold(int64_t now)
{
    for (int i = 0; i < count; i++)
        press[i].hold(now);
}

void RingRow::drop()
{
    touch = -1;
    for (int i = 0; i < count; i++)
        press[i].drop();
}

void RingRow::reset()
{
    for (int i = 0; i < count; i++)
        press[i].reset();
}

void RingRow::untap(int64_t now)
{
    for (int i = 0; i < count; i++)
        press[i].untap(now);
}

void RingRow::key_up(int64_t now)
{
    for (int i = 0; i < count; i++)
        press[i].key_up(now);
}

void RingRow::turn(int to, bool key, int64_t now)
{
    if (to == ring)
        return;
    if (key)
        press[ring].cancel(now);
    ring = to;
    if (key)
        press[ring].down(now);
}

Rect back_ring_clip(const BackRing& r)
{
    Scope scope(Fit::Std, "backring");
    int h = ring_halo(px(r.size));
    return Rect{0, 0, px(r.x + r.size) + h, px(r.y + r.size) + h};
}

void draw_back_ring(Canvas& c, GlyphCache& g, bool hide_focus, fx lit, const BackRing& r, int a256)
{
    Scope scope(Fit::Std, "backring");
    Rect keep = c.clip();
    int d = px(r.size), stroke = px(hide_focus ? tok::ringStrokeIdle : r.stroke);
    c.set_clip(back_ring_clip(r).intersect(keep));
    int bcx = px(r.x + r.size / 2), bcy = px(r.y + r.size / 2);
    int ba = alpha256(hide_focus ? tok::alpha_mid : tok::alpha_full) * a256 >> 8;
    draw_ring_press(c, g, d, stroke, bcx, bcy, lit, a256);
    draw_centered(c, g.ring(d, stroke), bcx, bcy, kWhite, ba);
    draw_centered(c, g.glyph("back", px(r.glyph)), bcx, bcy, kWhite, ba);
    c.set_clip(keep);
}

void back_ring_icons(std::vector<Icon>& out, const BackRing& r)
{
    Scope scope(Fit::Std, "backring");
    out.push_back({nullptr, px(r.size), px(r.stroke)});
    out.push_back({"back", px(r.glyph)});
    out.push_back({nullptr, px(r.size), px(tok::ringStrokeIdle)});
}

void back_ring_press_icons(std::vector<Icon>& out, const BackRing& r)
{
    Scope scope(Fit::Std, "backring");
    int d = px(r.size), in = d - 2 * px(r.stroke);
    out.push_back({nullptr, d, px(r.stroke), kOne, ring_halo(d)});
    if (in > 0)
        out.push_back({nullptr, in, in / 2});
}

bool back_ring_hit(fx x, fx y, const BackRing& r) { return to_std(x) < r.x + r.size && to_std(y) < r.y + r.size; }

bool lib_book(const Snapshot* s, uint32_t album)
{
    return books_on() && s && album < s->albums() && s->book_album(album);
}

int album_header_x64() { return fx_round(std_to_px(tok::page_albumHeaderX)) * 64; }

TextStyle album_header_style()
{
    TextStyle st = role::albumHeader.std_style(), p = role::pivotActive.std_style();
    st.lay_px = (int16_t)p.px;
    st.lay_track64 = (int16_t)p.track64;
    return st;
}

bool draw_album_header(Canvas& c, Fonts& f, const char* word, fx right)
{
    int band = std_px(tok::pivotTop);
    if (c.clip().y0 >= band)
        return true;
    PageInk ink(c, InkRole::Plane, kPgChrome);
    return draw_clipped(c, f, album_header_style(), word, album_header_x64(),
                        std_px(tok::page_headerBaseline), alpha256(role::albumHeader.alpha),
                        {0, 0, std::min(kPortraitW, std_px(right)), band}, {}, tok::color_pageHeader);
}

HeaderBox album_header_box(Fonts& f, const char* word, fx right)
{
    int hx = album_header_x64();
    return {hx, std::min(hx + f.width64(album_header_style(), word), std64(right)), kept_u(tok::headerBand)};
}

void TrackRows::fill(int row, Row& out) const
{
    if (row < 0 || row >= count())
        return;
    if (toc) {
        out.kind = Row::Item;
        out.lib_sub = true;
        out.number = std::to_string(row + 1);
        out.primary = toc->label((size_t)row);
        if (pages && pages->key == toc->key)
            out.trailing = pages->text((size_t)row);
        return;
    }
    const LibTrack& t = s->track(tracks[row]);
    out.kind = Row::Item;
    out.song = mode == Mode::Artist;
    out.lib_sub = !out.song;
    if (!out.song) {
        bool tagged = mode == Mode::Album && t.track_no && !lib_book(s.get(), t.album);
        out.number = std::to_string(tagged ? t.track_no : row + 1);
    }
    out.primary = s->str(t.title);
    if (mode == Mode::Album) {
        if (t.dur_ms > 0 && row == spot)
            out.trailing = "-" + format_time(t.dur_ms - std::min(spot_ms, t.dur_ms));
        else if (t.dur_ms > 0)
            out.trailing = format_time(t.dur_ms);
    } else if (mode == Mode::Artist) {
        out.secondary = s->str(t.artist);
        if (t.album < s->albums())
            out.album = s->str(s->album(t.album).title);
    } else {
        out.secondary = s->str(t.artist);
    }
    out.accent = player && player->track() == tracks[row];
}

bool TrackRows::find(uint64_t k, int& row, int& col) const
{
    for (int r = 0; r < count(); r++)
        if (key(r, 0) == k) {
            row = r;
            col = 0;
            return true;
        }
    return false;
}

void AlbumRows::fill(int row, Row& out) const
{
    if (row < 0 || row >= count())
        return;
    const LibAlbum& a = s->album(albums[row]);
    out.kind = Row::Item;
    out.primary = s->str(a.title);
    out.secondary = a.year ? std::to_string(a.year) : "";
    out.accent = lit && lit->album(albums[row]);
}

uint64_t AlbumRows::key(int row, int) const { return album_key(*s, albums[row]) >> 1; }

bool AlbumRows::find(uint64_t k, int& row, int& col) const
{
    for (int r = 0; r < count(); r++)
        if (key(r, 0) == k) {
            row = r;
            col = 0;
            return true;
        }
    return false;
}

Rect DetailPage::update(Canvas& c, int64_t now)
{
    ListView& p = pane();
    bool grew = p.settle_view();
    bool content = grew || p.animating(now) || p.animating(drawn_at_) || retry_ || p.offset() != drawn_off_ ||
                   !rows_due_.empty();
    rows_drew_ = false;
    if (take_ring_flip())
        dirty_ = true;
    if (dirty_) {
        rows_due_.clear();
        render(c, now, 0, false);
        rows_rest(now);
        return kScreen;
    }
    Thumb t = thumb(now);
    Rect drawn{};
    if (content || t != thumb_) {
        Rect body = content_rect();
        rows_owed_.clear();
        rows_drew_ = content && !grew && rows_local() && !retry_ && !p.moving() && !p.ring_down() &&
                     p.offset() == drawn_off_;
        rows_drawn_.insert(rows_drawn_.end(), rows_due_.begin(), rows_due_.end());
        rows_due_.clear();
        p.owe_rows(rows_drawn_, body, rows_owed_, now);
        if (!rows_drew_)
            rows_owed_.assign(1, content ? body : thumb_column(t, thumb_).intersect(body));
        else if (t != thumb_)
            held_add(rows_owed_, thumb_column(t, thumb_).intersect(body));
        retry_ = false;
        Rect keep = c.clip();
        for (const Rect& area : rows_owed_) {
            c.set_clip(area);
            c.fill(area, palette(ui_scheme()).bg);
            draw_content(c, now, false, false);
            draw_thumb(c, t);
            drawn = drawn.unite(area);
        }
        c.set_clip(keep);
        thumb_ = t;
        drawn_at_ = now;
        drawn_off_ = p.offset();
    }
    if (pressing(now)) {
        Rect r = draw_press(c, now);
        drawn = drawn.unite(r);
        if (rows_drew_)
            held_add(rows_owed_, r);
    }
    return drawn;
}

bool DetailPage::animating(int64_t now) const
{
    const ListView& p = pane();
    return dirty_ || retry_ || ring_flip_ || page_moving(now) || p.animating(now) || p.animating(drawn_at_) ||
           p.dragging() || pressing(now) || !rows_due_.empty();
}

bool DetailPage::idle(int64_t now) const
{
    const ListView& p = pane();
    return !p.moving() && !p.animating(now) && !p.pressed() && !touch_down_;
}

bool DetailPage::in_motion(int64_t now) const
{
    const ListView& p = pane();
    return p.moving() || p.animating(now) || p.animating(drawn_at_) || p.glow_moving(now) || pressing(now) ||
           page_moving(now);
}

bool DetailPage::still(int64_t now) const
{
    const ListView& p = pane();
    return !p.moving() && !p.animating(now) && !p.glow_live(now);
}

bool DetailPage::held(int64_t now, HeldRows* out) const
{
    const ListView& p = pane();
    if (!out)
        return still(now);
    if (p.moving() || p.press_stale(now))
        return false;
    p.held_rows(*out, now);
    return true;
}

void DetailPage::draw_line(Canvas& c, pos64 top, const std::string& text, int view)
{
    int base = px64(top + tok::qpHintDrop) + view;
    PageInk ink(c, InkRole::Sub, kPgStatus, base);
    if (!draw_clipped(c, fonts_, role::quickplayHint.style(), text, to64(tok::hubEdge), base,
                      alpha256(role::quickplayHint.alpha), content_rect(), {}, kWhite))
        retry_ = true;
}

void DetailPage::draw_card_status(Canvas& c, const ListView& l)
{
    draw_line(c, l.top(), status_, l.paint_dy());
    if (card_step_.empty())
        return;
    TextStyle st = role::quickplayHint.style();
    bool ready = fonts_.faces_ready();
    if (card_step_ != step_s_ || ready != step_ready_ || st.px != step_px_) {
        wrap_block(fonts_, st, card_step_, to64(canvas_w() - tok::hubEdge) - to64(tok::hubEdge),
                   {1, (size_t)(tok::hubStepLines >> kFxBits)}, step_b_);
        step_s_ = card_step_;
        step_ready_ = ready;
        step_px_ = st.px;
    }
    PageInk ink(c, InkRole::Sub, kPgStatus);
    if (!draw_block(c, fonts_, st, card_step_, step_b_, to64(tok::hubEdge),
                    px64((pos64)l.top() + tok::qpHintDrop) + px(tok::qpHintPitch) + l.paint_dy(),
                    px(tok::qpHintPitch), content_rect(), false,
                    kWhite, alpha256(role::quickplayHint.alpha)))
        retry_ = true;
}

void DetailPage::wrap_tile(TileText& t, std::string_view name, int w64)
{
    size_t most = (size_t)(tok::detailTitleLines >> kFxBits);
    t.name.assign(name);
    t.rows = kept_lines(fonts_, t.ts, t.name, w64, most);
    t.n = wrap_text(t.lines, fonts_, t.ts, t.name, w64, most);
    t.plain = t.n < 2 || bidi_plain(t.name, Dir::Auto);
}

bool DetailPage::lift_tile(TileText& t, int top)
{
    if (t.ys.size() < t.n)
        t.ys.resize(t.n);
    grow_runs(lift_runs_, t.n);
    for (size_t i = 0; i < t.n; i++) {
        t.ys[i] = top + px(tok::detailTitleDrop + (fx)i * tok::detailTitlePitch);
        if (t.plain)
            fonts_.run_into(lift_runs_[i], t.ts, t.lines[i], Dir::Auto);
        else
            line_run(lift_runs_[i], fonts_, t.ts, t.name, t.rows[i].first, t.rows[i].second);
    }
    return lift_lines(fonts_, lift_runs_.data(), t.n, t.ys.data(), t.x64, t.clip);
}

bool DetailPage::draw_tile_line(Canvas& c, const TileText& t, size_t i, int a, uint32_t rgb)
{
    return t.plain ? draw_clipped(c, fonts_, t.ts, t.lines[i], t.x64, t.ys[i], a, t.clip, {}, rgb)
                   : draw_run(c, fonts_, lift_runs_[i], t.x64, t.ys[i], a, t.clip, rgb);
}

const std::vector<GlowText>& DetailPage::glow_text(const TileText& t)
{
    tile_glow_text(t, lift_glow_);
    return lift_glow_;
}

void DetailPage::draw_ring(Canvas& c, const char* glyph, int cx, int cy, int size, bool focused, fx lit)
{
    draw_detail_ring(c, glyphs_, glyph, cx, cy, size, focused, lit);
}

DetailPage::Act DetailPage::list_touch(const Event& e, int64_t now, int& row)
{
    ListView& p = pane();
    row = -1;
    if (e.kind == Ev::TouchDown) {
        p.press(e.x, e.y, e.ms, now);
        return Act::None;
    }
    if (e.kind == Ev::TouchMove) {
        p.move_touch(e.x, e.y, e.ms, now);
        return Act::None;
    }
    int r = -1, col = 0;
    if (p.release(e.x, e.y, e.ms, now, r, col))
        row = r;
    return Act::None;
}

void ArtistPage::start()
{
    chrome_.measure(fonts_, "artists", {"albums", "songs"});
    panes_[1].set_fonts(&fonts_);
    panes_[0].attach(&albums_, kept_u(tok::detailRow), kept_u(tok::detailRowsTop), content_bottom());
    panes_[1].attach(&songs_, tok::rowSong, kept_u(tok::detailRowsTop), content_bottom());
    panes_[0].press_rows = panes_[1].press_rows = true;
    panes_[0].art_rows = true;
    albums_.lit = &lit_;
    songs_.mode = TrackRows::Mode::Artist;
}

void ArtistPage::load(uint32_t artist)
{
    artist_ = artist;
    albums_.s = songs_.s = snap_;
    albums_.albums.clear();
    songs_.tracks.clear();
    const AlbumArtistList* l = list_ && list_->of(snap_) ? list_.get() : nullptr;
    if (snap_ && artist_row(*snap_, l, artist)) {
        albums_.albums = artist_albums(*snap_, l, artist);
        songs_.tracks = artist_songs(*snap_, l, artist);
        key_ = artist_key(*snap_, artist);
    }
    rows_off_ = 0;
    rows_up_ = false;
}

void ArtistPage::head(bool homed)
{
    if (homed_ == homed)
        return;
    homed_ = homed;
    const Role& r = homed ? role::pageHeader : role::pivotActive;
    chrome_.set_row_case(r.tcase);
    chrome_.set_row_weight(r.weight);
    chrome_.measure(fonts_, homed ? "music" : "artists", {"albums", "songs"});
}

void ArtistPage::open(std::shared_ptr<const Snapshot> s, uint32_t artist, int64_t now, bool homed)
{
    head(homed);
    snap_ = std::move(s);
    load(artist);
    lit_.update(songs_.player, snap_, nullptr);
    for (int i = 0; i < 2; i++) {
        panes_[i].reset_model(i ? (const ListModel*)&songs_ : &albums_, now, 0);
        panes_[i].set_focus(0, 0, now, false);
        panes_[i].scroll().set(0);
    }
    pivot_ = 0;
    motion_.end();
    chrome_.set_active(0);
    rings_.on = true;
    rings_.ring = 0;
    rings_.touch = -1;
    rings_.reset();
    key_held_ = false;
    touch_down_ = touch_list_ = false;
    dirty_ = true;
}

void ArtistPage::set_library(std::shared_ptr<const Snapshot> s, int64_t now)
{
    uint64_t keys[2] = {panes_[0].focus_key(), panes_[1].focus_key()};
    snap_ = std::move(s);
    uint32_t found = snap_ ? artist_of_key(*snap_, list_ && list_->of(snap_) ? list_.get() : nullptr, key_) : kNone;
    load(found);
    lit_.update(songs_.player, snap_, nullptr);
    for (int i = 0; i < 2; i++)
        panes_[i].reset_model(i ? (const ListModel*)&songs_ : &albums_, now, keys[i]);
    if (pane().model()->count() == 0)
        rings_.on = true;
    dirty_ = true;
}

void ArtistPage::set_artists(std::shared_ptr<const AlbumArtistList> l, int64_t now, bool reload)
{
    if (l == list_)
        return;
    list_ = std::move(l);
    if (reload && snap_)
        set_library(snap_, now);
}

void ArtistPage::release(int64_t now)
{
    snap_.reset();
    load(kNone);
    albums_.s.reset();
    songs_.s.reset();
    lit_.update(songs_.player, snap_, nullptr);
    key_ = 0;
    for (int i = 0; i < 2; i++)
        panes_[i].reset_model(i ? (const ListModel*)&songs_ : &albums_, now, 0);
}

void ArtistPage::switch_pivot(int p, int64_t now, int dir)
{
    p = std::clamp(p, 0, 1);
    if (p == pivot_)
        return;
    if (!scratch_.px) {
        set_pivot(p);
        fade_.show(now);
        return;
    }
    bool ready = motion_.prepared(pane_stamp());
    land();
    reset_presses();
    if (!ready)
        leave(now);
    else
        from_thumb_ = thumb(now);
    if (dir == 0)
        dir = loop_dir(pivot_, p, 2);
    tiles_.leave(&panes_[pivot_]);
    panes_[pivot_].scroll().land();
    pivot_ = p;
    fade_.show(now);
    chrome_.switch_to(p, now, dir);
    motion_.begin(now, dir);
    if (pane().model()->count() == 0)
        rings_.on = true;
    dirty_ = true;
}

void ArtistPage::leave(int64_t now)
{
    Canvas sc(motion_.out());
    Rect area = content_rect();
    sc.set_clip(area);
    sc.fill(area, palette(ui_scheme()).bg);
    fonts_.begin_frame(-1);
    draw_content(sc, now, false, false);
    fonts_.begin_frame(kGlyphCap);
    keep_leave(now);
}

void ArtistPage::keep_leave(int64_t now)
{
    from_pivot_ = pivot_;
    from_thumb_ = thumb(now);
    motion_.prepare(pane_stamp());
}

void ArtistPage::pivot_prepare(int64_t now)
{
    if (scratch_.px && !motion_.active(now))
        rings_.reset();
    if (scratch_.px && !motion_.active(now) && !motion_.prepared(pane_stamp())) {
        pane().cut_rings(now);
        leave(now);
    }
}

uint64_t ArtistPage::pane_art()
{
    ListView& p = pane();
    uint64_t h = 0;
    if (pivot_ != 0 || !p.model())
        return h;
    p.settle_view(false);
    for (int r = p.first_visible(), last = p.last_visible(); r <= last; r++)
        h = stamp_mix({h, row_art(r)});
    return h;
}

uint64_t ArtistPage::pane_base() const
{
    const ListView& p = panes_[pivot_];
    return stamp_mix({p.gen(), (uint64_t)pivot_, (uint64_t)p.offset(), (uint64_t)scheme_gen()});
}

uint64_t ArtistPage::pane_stamp()
{
    uint64_t art = pane_art();
    return stamp_mix({pane_base(), art});
}

void ArtistPage::land(bool kept)
{
    motion_.end();
    chrome_.land();
    dirty_ = dirty_ || !kept;
}

void ArtistPage::pivot_band(int64_t now)
{
    Rect area = content_rect();
    ListView& p = pane();
    const bool covers = pivot_ == 0 && p.model();
    if (covers)
        p.settle_view(false);
    Rect band = motion_.in_band(area, now, pane_base(), p, [&](int row) { return covers ? row_art(row) : 0; });
    if (!band.empty()) {
        Canvas sc(motion_.in());
        sc.set_clip(band);
        sc.fill(band, palette(ui_scheme()).bg);
        bool keep = retry_;
        retry_ = false;
        uint32_t owed = fonts_.owed_epoch();
        fonts_.begin_frame(-1);
        draw_content(sc, now, false, false);
        fonts_.begin_frame(kGlyphCap);
        motion_.band_done(band, area, !retry_ && fonts_.owed_epoch() == owed);
        retry_ = keep || retry_;
    }
}

void ArtistPage::draw_motion(Canvas& c, int64_t now)
{
    pivot_band(now);
    Rect area = content_rect();
    Rect keep = c.clip();
    c.set_clip(area.intersect(keep));
    c.fill(area, palette(ui_scheme()).bg);
    Rect rs[PivotMotion::kRows];
    int n = pivot_rows(now, rs, PivotMotion::kRows);
    motion_.compose(c, area, rs, n, now, pivot_ground());
    c.set_clip(keep);
}

int ArtistPage::pivot_rows(int64_t now, Rect* out, int cap) const
{
    int n = 0;
    auto put = [&](Rect r) {
        if (n < cap)
            out[n++] = r;
    };
    const ListView& p = panes_[motion_.entering(now) ? pivot_ : from_pivot_];
    if (p.model() && p.model()->count())
        motion_.rows(content_rect(), p.top(), p, p.offset(), p.first_visible(), p.last_visible(), put);
    return n;
}

Thumb ArtistPage::pivot_tick(int64_t now)
{
    retry_ = false;
    pivot_band(now);
    thumb_ = thumb(now);
    drawn_off_ = pane().offset();
    drawn_at_ = now;
    dirty_ = (!motion_.take_serve() && dirty_) || retry_;
    return thumb_;
}

uint64_t ArtistPage::pane_version()
{
    uint64_t h =
        stamp_mix({pane_stamp(), (uint64_t)(int64_t)pane().focus_row(), (uint64_t)rings_.on, (uint64_t)ready_});
    return stamp_text(h, status_);
}

void ArtistPage::set_pivot(int p)
{
    p = std::clamp(p, 0, 1);
    if (p == pivot_)
        return;
    motion_.end();
    tiles_.leave(&panes_[pivot_]);
    panes_[pivot_].scroll().land();
    pivot_ = p;
    chrome_.set_active(p);
    if (pane().model()->count() == 0)
        rings_.on = true;
    dirty_ = true;
}

void ArtistPage::restore(int pivot, pos64 off, int focus, int64_t now)
{
    set_pivot(pivot);
    ListView& p = pane();
    if (focus >= 0 && focus < p.model()->count()) {
        rings_.on = false;
        p.set_focus(focus, 0, now, false);
    }
    p.scroll().set(off);
    dirty_ = true;
}

Rect ArtistPage::content_rect() const
{
    return {std_px(kArtist.list_x), std_px(kArtist.rows_top), kPortraitW, px(content_bottom())};
}

void ArtistPage::draw_album_row(Canvas& c, uint32_t album, int top, int row, int64_t now, bool focused, int rank,
                                fx frame, uint32_t hidden, fx ring_lit)
{
    Scope scope(Fit::Std, "artist.albums");
    int side = std_px(tok::tileL), x = px(tok::hubEdge + kArtist.list_x);
    Rect art{x, top, x + side, top + side};
    const LibAlbum& a = snap_->album(album);
    CoverTile cover = CoverTile::Wait;
    const Image* img = tiles_.get_list(album, side, &panes_[0], now, rank, &cover, art);
    if (album != hidden && !twin_)
        art_cells_.push_back({art, side, album, {}, !img});
    if (album != hidden) {
        if (!draw_art_tile(c, fonts_, img, cover == CoverTile::None, snap_->str(a.title), art, 0, role::boxCaptionLib,
                           tok::boxLines >> kFxBits))
            retry_ = true;
        if (img)
            glow_holes_.push_back(art);
        if (frame > 0) {
            GlowRec g = tile_glow(img, cover == CoverTile::None, art, frame);
            g.clip = c.clip();
            glows_.push_back(g);
        }
    }
    int ring = px(tok::detailRing);
    if (album != hidden || hidden_ring_)
        draw_ring(c, "play", x + side - px(tok::detailRingInset) - ring / 2, top + px(tok::detailRingInset) + ring / 2,
                  ring, focused, ring_lit);
    TileText& tt = kept_tile_;
    if (!album_text(album, top, tt))
        retry_ = true;
    int tx = tt.x64 / 64, right = tt.clip.x1;
    fx al = rings_.on ? tok::alpha_high : pane().row_alpha(row, now, tok::alpha_full, tok::alpha_high);
    bool lit = lit_.album(album);
    Rect clip = tt.clip;
    fx pitch = tok::detailTitlePitch;
    fx sub = tok::detailSubPitch;
    PressGlow* glow = lit && !accent_off() ? nullptr : pane().glow(row, now);
    if (glow && !glow->draw(c, fonts_, glow_text(tt), tt.n, clip, {}, now))
        retry_ = true;
    for (size_t i = 0; i < tt.n; i++)
        if (!draw_tile_line(c, tt, i, lit ? 256 : alpha256(al), lit ? accent(ui_scheme()) : kWhite))
            retry_ = true;
    if (a.year) {
        int n = std::max<int>(1, (int)tt.n);
        int base = top + px(tok::detailTitleDrop + (n - 1) * pitch + sub);
        if (!draw_clipped(c, fonts_, role::detailSub.style(), std::to_string(a.year), tx * 64, base,
                          alpha256(role::detailSub.alpha), {tx, top, right, top + px(tok::detailRow)}, {}, kWhite))
            retry_ = true;
    }
}

bool ArtistPage::album_text(uint32_t album, int top, TileText& t)
{
    t.reset();
    t.ts = role::detailTitle.style();
    int tx = px(tok::detailTextX + kArtist.list_x), right = px(canvas_w() - tok::hubEdge);
    wrap_tile(t, snap_->str(snap_->album(album).title), (right - tx) * 64);
    t.x64 = tx * 64;
    t.clip = Rect{tx, top, right, top + px(tok::detailRow)};
    t.hi = tok::alpha_full;
    t.lo = tok::alpha_high;
    bool lit = lit_.album(album);
    t.steps = !rings_.on && !lit;
    t.glows = !lit || accent_off();
    return lift_tile(t, top);
}

bool ArtistPage::tile_text(int row, int top, int64_t now, TileText& t)
{
    (void)now;
    uint32_t album = album_at(row);
    if (album == kNone)
        return false;
    Scope scope(Fit::Std, "artist.albums");
    return album_text(album, top, t);
}

bool ArtistPage::cell_glow(int row, int col, bool focused, fx level, GlowRec& g)
{
    (void)focused;
    uint32_t album = album_at(row);
    if (col || album == kNone || album == hidden_ || row == panes_[0].ring_row() || row < panes_[0].first_visible() ||
        row > panes_[0].last_visible())
        return false;
    Scope scope(Fit::Std, "artist.albums");
    int side = std_px(tok::tileL), x = px(tok::hubEdge + kArtist.list_x), top = panes_[0].row_px(row);
    g = tile_glow(tiles_.peek(album, side), tiles_.album_cover(album, side) == CoverTile::None,
                  Rect{x, top, x + side, top + side}, level);
    g.clip = content_rect();
    return true;
}

void ArtistPage::glow_holes(std::vector<Rect>& out)
{
    out.clear();
    if (pivot_ != 0)
        return;
    Scope scope(Fit::Std, "artist.albums");
    int side = std_px(tok::tileL), x = px(tok::hubEdge + kArtist.list_x);
    for (int r = panes_[0].first_visible(); r <= panes_[0].last_visible(); r++) {
        uint32_t album = album_at(r);
        if (album != kNone && album != hidden_ && tiles_.peek(album, side))
            out.push_back(Rect{x, panes_[0].row_px(r), x + side, panes_[0].row_px(r) + side});
    }
}

int ArtistPage::ring_press(int64_t now, int focus, RingAt* at, fx* lit, int cap)
{
    Scope scope(Fit::Std, "artist.block");
    int ring = px(tok::detailBlockRing);
    return rings_.lit_row(px(tok::detailRingTop) + ring / 2, ring, focus, now, at, lit, cap);
}

bool ArtistPage::row_ring(int row, bool focused, RingAt& at)
{
    if (pivot_ != 0)
        return DetailPage::row_ring(row, focused, at);
    uint32_t album = album_at(row);
    if (album == kNone || (album == hidden_ && !hidden_ring_))
        return false;
    Scope scope(Fit::Std, "artist.albums");
    int side = std_px(tok::tileL), x = px(tok::hubEdge + kArtist.list_x), top = panes_[0].row_px(row);
    at.d = px(tok::detailRing);
    at.stroke = px(focused && !rings_.on ? tok::ringStrokeFocused : tok::ringStrokeIdle);
    at.cx = x + side - px(tok::detailRingInset) - at.d / 2;
    at.cy = top + px(tok::detailRingInset) + at.d / 2;
    at.clip = content_rect();
    return true;
}

void ArtistPage::draw_content(Canvas& c, int64_t now, bool hide_focus, bool covered)
{
    if (!twin_)
        art_cells_.clear();
    ListView& p = pane();
    int n = p.model() ? p.model()->count() : 0;
    if (n == 0)
        return;
    bool focus_shown = !rings_.on && !hide_focus;
    bool track = pivot_ == 0 && !tiles_.muted() && !twin_;
    if (track && p.offset() != rows_off_)
        rows_up_ = p.offset() < rows_off_;
    if (track)
        rows_off_ = p.offset();
    bool down = pivot_ == 0 && !rows_up_ && p.moving();
    p.settle_view();
    int first = p.first_visible(), last = p.last_visible();
    AskRows asks = pivot_ == 0 ? p.asks(down, rows_up_, kAheadRows, tiles_.ask_rows(std_px(tok::tileL), 1)) : AskRows{};
    glows_.clear();
    glow_holes_.clear();
    for (int r = first; r <= last; r++) {
        int top = p.row_px(r);
        if (pivot_ == 0) {
            bool ring = r == p.ring_row();
            draw_album_row(c, albums_.albums[r], top, r, now, focus_shown && r == p.focus_row(), asks.rank_of(r),
                           ring ? 0 : p.press_frame(r, 0, now), hidden_, ring ? p.press_look(r, 0, now) : 0);
        } else {
            Row& row = p.slot(r);
            fx a = rings_.on ? p.row_flat(r, tok::type_listPrimary_alphaDim)
                             : p.row_alpha(r, now, tok::type_listPrimary_alpha, tok::type_listPrimary_alphaDim);
            if (!draw_list_row(c, fonts_, &glyphs_, row, top, a, false, p.glow(r, now), now,
                               focus_shown && !covered))
                retry_ = true;
        }
    }
    draw_press_glows(c, glows_, glow_holes_);
    if (pivot_ == 0)
        tile_tail(asks, now);
}

void ArtistPage::tile_tail(const AskRows& asks, int64_t now)
{
    ListView& p = pane();
    for (int i = 0; i < asks.n; i++)
        tiles_.ask(albums_.albums[asks.row[i]], std_px(tok::tileL), asks.rank[i]);
    p.log_fling("artist albums");
    tiles_.keep(&p, "artist albums", now, p.offset(), !p.moving());
}

void ArtistPage::list_live(int64_t now)
{
    art_cells_.clear();
    ListView& p = pane();
    int n = p.model() ? p.model()->count() : 0;
    if (n == 0 || pivot_ != 0)
        return;
    if (p.offset() != rows_off_)
        rows_up_ = p.offset() < rows_off_;
    rows_off_ = p.offset();
    bool down = !rows_up_ && p.moving();
    int first = p.first_visible(), last = p.last_visible();
    AskRows asks = p.asks(down, rows_up_, kAheadRows, tiles_.ask_rows(std_px(tok::tileL), 1));
    for (int r = first; r <= last; r++) {
        uint32_t album = albums_.albums[r];
        int top = p.row_px(r);
        Scope scope(Fit::Std, "artist.albums");
        int side = std_px(tok::tileL), x = px(tok::hubEdge + kArtist.list_x);
        tiles_.get_list(album, side, &panes_[0], now, asks.rank_of(r));
        if (album != hidden_)
            art_cells_.push_back({Rect{x, top, x + side, top + side}, side, album, {}});
    }
    tile_tail(asks, now);
}

void ArtistPage::render(Canvas& c, int64_t now, bool bare, bool hide_focus, bool covered)
{
    bool was = retry_;
    retry_ = false;
    c.set_clip(kScreen);
    c.ground(kScreen, flat_ground(c, ui_scheme()));
    if (!bare && !chrome_.draw(c, fonts_, now))
        retry_ = true;
    c.set_clip(kScreen);
    bool moving = motion_.active(now) || chrome_.repaints(now);
    if (!draw_name(c, 0))
        retry_ = true;
    {
        Scope scope(Fit::Std, "artist.block");
        draw_rings(c, now, hide_focus);
        if (!fonts_.draw(c, role::detailLabel.style(), "in collection", to64(tok::hubEdge),
                         px(tok::detailLabelBaseline), kWhite, alpha256(role::detailLabel.alpha)))
            retry_ = true;
    }
    Rect area = content_rect();
    c.set_clip(area);
    if (motion_.active(now) && !rest_)
        draw_motion(c, now);
    else
        draw_content(c, now, hide_focus, covered);
    if (twin_) {
        retry_ = was;
        c.set_clip(kScreen);
        return;
    }
    paint_thumb(c, now);
    c.set_clip(kScreen);
    drawn_off_ = pane().offset();
    drawn_at_ = now;
    dirty_ = retry_ || moving;
}

std::string ArtistPage::name_line() const
{
    return one_line(fonts_, role::detailName.style(), snap_ ? artist_name(*snap_, artist_) : "",
                    kPortraitW * 64 - to64(tok::hubEdge));
}

Rect ArtistPage::name_band() const
{
    const LineEdge& e = name_edge_.at(fonts_, role::detailName.style(), name_line().c_str());
    int nb = px(tok::detailNameBaseline) + std::max(0, name_dy());
    return Rect{0, nb - e.up - 1, kPortraitW, nb + e.down}.intersect(kScreen);
}

bool ArtistPage::draw_name(Canvas& c, int dy, int dx)
{
    int d = name_dy();
    bool ok = draw_clipped(c, fonts_, role::detailName.style(), name_line(), to64(tok::hubEdge) + dx * 64,
                           px(tok::detailNameBaseline) + std::max(0, d) + dy, alpha256(role::detailName.alpha),
                           {px(tok::hubEdge) + dx, 0, kPortraitW + dx, kPortraitH}, {}, kWhite);
    return ok && d >= 0;
}

int ArtistPage::name_dy(int* top) const { return name_drop(fonts_, chrome_, name_line(), top); }

void ArtistPage::draw_rings(Canvas& c, int64_t now, bool hide_focus)
{
    Scope scope(Fit::Std, "artist.block");
    int ring = px(tok::detailBlockRing);
    rings_.draw(c, glyphs_, px(tok::detailRingTop) + ring / 2, ring, rings_.on && !hide_focus ? rings_.ring : -1, now,
                !rest_);
}

void ArtistPage::block_rings(Canvas& c, int dy, bool focused)
{
    Scope scope(Fit::Std, "artist.block");
    int ring = px(tok::detailBlockRing);
    rings_.draw(c, glyphs_, px(tok::detailRingTop) + ring / 2 + dy, ring, focused ? rings_.ring : -1, 0, false);
}

Rect ArtistPage::ring_band() const
{
    Scope scope(Fit::Std, "artist.block");
    int top = px(tok::detailRingTop);
    return Rect{0, top, kPortraitW, top + px(tok::detailBlockRing) + 2};
}

int ArtistPage::block_bands(Rect* out, int cap) const
{
    int n = 0;
    auto put = [&](Rect r) {
        r = r.intersect(kScreen);
        if (n < cap && !r.empty())
            out[n++] = r;
    };
    put(name_band().unite(name_prev_));
    put(ring_band());
    Scope scope(Fit::Std, "artist.block");
    int lp = role::detailLabel.style().px, lb = px(tok::detailLabelBaseline);
    put(Rect{0, lb - fonts_.ascent(lp) - 1, kPortraitW, lb + fonts_.descent(lp) + 1});
    return n;
}

bool ArtistPage::block_draw(Canvas& c, bool focused)
{
    Rect keep = c.clip();
    if (focused) {
        Rect rb = ring_band(), r{0, 0, kPortraitW, rb.y1 - rb.y0};
        c.set_clip(r.intersect(keep));
        c.fill(r, palette(ui_scheme()).bg);
        bool ok = draw_name(c, -rb.y0);
        block_rings(c, -rb.y0, true);
        c.set_clip(keep);
        return ok;
    }
    Rect bs[3];
    int n = block_bands(bs, 3);
    bool ok = true;
    for (int i = 0; i < n; i++) {
        c.set_clip(bs[i].intersect(keep));
        c.fill(bs[i], palette(ui_scheme()).bg);
        ok = draw_name(c, 0) && ok;
        block_rings(c, 0, false);
        Scope scope(Fit::Std, "artist.block");
        ok = fonts_.draw(c, role::detailLabel.style(), "in collection", to64(tok::hubEdge),
                         px(tok::detailLabelBaseline), kWhite, alpha256(role::detailLabel.alpha)) &&
             ok;
    }
    c.set_clip(keep);
    return ok;
}

uint64_t ArtistPage::block_version() const
{
    std::string name = snap_ ? artist_name(*snap_, artist_) : "";
    return stamp_text(stamp_mix({(uint64_t)ui_scheme()}), name);
}

Rect ArtistPage::ring_area() const
{
    Scope scope(Fit::Std, "artist.block");
    int top = px(tok::detailRingTop), h = ring_halo(px(tok::detailBlockRing)) + 1;
    return Rect{0, top - h, kPortraitW, top + px(tok::detailBlockRing) + h};
}

Rect ArtistPage::draw_press(Canvas& c, int64_t now)
{
    Rect area = ring_area();
    Rect keep = c.clip();
    c.set_clip(area);
    c.fill(area, palette(ui_scheme()).bg);
    draw_rings(c, now, false);
    c.set_clip(keep);
    return area;
}

void ArtistPage::leave_bands(std::vector<Rect>& r, std::vector<Part>& p) const
{
    int top = -1;
    name_dy(&top);
    detail_leave_bands(std_px(tok::detailRowsTop), top, pane(), rings_.on ? rings_.ring : -1, !rings_.on, r, p);
}

Rect ArtistPage::act_press(Canvas& c, int64_t now)
{
    int64_t at = act_press_at(rings_.on ? rings_.press[rings_.ring] : pane().presses().on.p, now);
    std::vector<Rect> r;
    std::vector<Part> p;
    leave_bands(r, p);
    Rect band = press_band_of(r, p);
    if (at < 0 || band.empty())
        return {};
    Rect keep = c.clip();
    c.set_clip(band);
    c.fill(band, palette(ui_scheme()).bg);
    if (rings_.on) {
        draw_rings(c, at, false);
    } else {
        c.set_clip(band.intersect(content_rect()));
        draw_content(c, at, false, false);
    }
    c.set_clip(keep);
    return band;
}

int64_t act_press_at(const Press& p, int64_t now)
{
    return p.cut_at >= 0 && now >= p.cut_at && now - p.cut_at < Press::kMs ? p.cut_at - 1 : -1;
}

Rect press_band_of(const std::vector<Rect>& r, const std::vector<Part>& p)
{
    Rect band;
    for (size_t i = 0; i < r.size() && i < p.size(); i++)
        if (p[i] == Part::NpLPress)
            band = r[i];
    return band;
}

bool ArtistPage::pressing(int64_t now) const { return rings_.pressing(now); }

uint64_t ArtistPage::row_art(int row)
{
    if (pivot_ != 0 || row < 0 || row >= (int)albums_.albums.size())
        return 0;
    uint32_t album = albums_.albums[(size_t)row], gen = 0;
    CoverTile cover = tiles_.album_cover(album, std_px(tok::tileL), &gen);
    return stamp_mix({(uint64_t)album, (uint64_t)cover, gen});
}

int64_t ArtistPage::press_due(int64_t now) const { return rings_.due(now, DetailPage::press_due(now)); }

void ArtistPage::key_down(int64_t now)
{
    if (motion_.active(now))
        land(motion_.kept());
    key_held_ = true;
    if (rings_.on)
        rings_.press[rings_.ring].down(now);
    else
        DetailPage::key_down(now);
}

void ArtistPage::key_up(int64_t now)
{
    key_held_ = false;
    rings_.key_up(now);
    DetailPage::key_up(now);
}

DetailPage::Act ArtistPage::activate()
{
    if (rings_.on) {
        dirty_ = true;
        return rings_.ring == 0 ? Act::Play : rings_.ring == 1 ? Act::Add : Act::Shuffle;
    }
    if (pane().model()->count() == 0)
        return Act::None;
    if (pivot_ == 0) {
        target_ = albums_.albums[pane().focus_row()];
        return Act::Open;
    }
    return Act::Play;
}

int ArtistPage::album_row(uint32_t album) const
{
    auto at = std::find(albums_.albums.begin(), albums_.albums.end(), album);
    return at == albums_.albums.end() ? -1 : (int)(at - albums_.albums.begin());
}

bool ArtistPage::album_art_rect(int row, Rect& r) const
{
    const ListView& p = panes_[0];
    if (pivot_ != 0 || row < 0 || row >= (int)albums_.albums.size())
        return false;
    int top = p.row_px(row);
    int side = std_px(tok::tileL), x = std_px(tok::hubEdge + kArtist.list_x);
    r = {x, top, x + side, top + side};
    return top >= std_px(kArtist.rows_top) && r.y1 <= px(content_bottom());
}

bool ArtistPage::row_target(Kind& k, uint32_t& index) const
{
    const ListView& p = panes_[pivot_];
    if (rings_.on || p.model()->count() == 0)
        return false;
    k = pivot_ == 0 ? Kind::Album : Kind::Song;
    index = pivot_ == 0 ? albums_.albums[p.focus_row()] : songs_.tracks[p.focus_row()];
    return true;
}

bool ArtistPage::all_tracks(std::vector<uint32_t>& out) const
{
    out = songs_.tracks;
    return !out.empty();
}

bool ArtistPage::selection(std::vector<uint32_t>& tracks, uint32_t& start) const
{
    tracks = songs_.tracks;
    start = 0;
    if (!rings_.on && pivot_ == 1)
        start = (uint32_t)pane().focus_row();
    return !tracks.empty();
}

bool ArtistPage::pad(PadKey k, int64_t now)
{
    if (k != PadKey::Up && k != PadKey::Down && k != PadKey::Left && k != PadKey::Right)
        return false;
    if (motion_.active(now))
        return true;
    ListView& p = pane();
    if (rings_.on && (k == PadKey::Left || k == PadKey::Right)) {
        rings_.turn(std::clamp(rings_.ring + (k == PadKey::Right ? 1 : -1), 0, rings_.count - 1), key_held_, now);
        dirty_ = true;
    } else if (rings_.on && k == PadKey::Down && p.model()->count() > 0) {
        rings_.on = false;
        p.ensure_visible(now);
        dirty_ = true;
    } else if (!rings_.on && k == PadKey::Up && p.focus_row() == 0) {
        rings_.on = true;
        dirty_ = true;
    } else if (!rings_.on && (k == PadKey::Up || k == PadKey::Down)) {
        p.move_row(k == PadKey::Down ? 1 : -1, now);
    }
    return true;
}

void ArtistPage::ring_spot(int& x, int& y, int& r) const
{
    int ring = std_px(tok::detailRing);
    x = std_px(tok::hubEdge) + std_px(tok::tileL) - std_px(tok::detailRingInset) - ring / 2;
    y = std_px(tok::detailRingInset) + ring / 2;
    r = ring / 2 + std_px((tok::rowPlayRing - tok::rowRing) / 2);
}

DetailPage::Act ArtistPage::event(const Event& e, int64_t now)
{
    if (motion_.lands(e, now))
        land(motion_.kept());
    if (motion_.active(now)) {
        touch_list_ = touch_down_ = false;
        rings_.touch = -1;
        rings_.reset();
        touch_x_ = touch_y_ = INT32_MIN / 2;
        return Act::None;
    }
    ListView& p = pane();
    int n = p.model()->count();
    if (e.kind == Ev::KnobCw || e.kind == Ev::KnobCcw)
        was_ring_ = -1;
    switch (e.kind) {
    case Ev::KnobCw:
        if (rings_.on && rings_.ring < 2) {
            rings_.turn(rings_.ring + 1, key_held_, now);
        } else if (rings_.on && n > 0) {
            rings_.on = false;
            p.ensure_visible(now);
            if (key_held_) {
                rings_.press[rings_.ring].cancel(now);
                p.key_down(now);
            }
        } else if (!rings_.on) {
            p.move(1, now);
            return Act::None;
        } else {
            return Act::None;
        }
        dirty_ = true;
        return Act::None;
    case Ev::KnobCcw:
        if (!rings_.on && p.focus_row() == 0) {
            rings_.on = true;
            rings_.ring = 2;
            if (key_held_) {
                p.key_up(now);
                rings_.press[rings_.ring].down(now);
            }
        } else if (!rings_.on) {
            p.move(-1, now);
            return Act::None;
        } else if (rings_.ring > 0) {
            rings_.turn(rings_.ring - 1, key_held_, now);
        } else {
            return Act::None;
        }
        dirty_ = true;
        return Act::None;
    case Ev::KnobSelect:
        return activate();
    case Ev::TouchDown: {
        touch_down_ = true;
        touch_x_ = e.x;
        touch_y_ = e.y;
        touch_list_ = e.y >= kept_u(tok::detailRowsTop);
        was_on_ = rings_.on;
        was_ring_ = rings_.ring;
        rings_.touch = rings_.hit(e.x, e.y);
        if (rings_.touch >= 0) {
            rings_.on = true;
            rings_.ring = rings_.touch;
            rings_.press[rings_.ring].down(now);
            dirty_ = true;
        } else if (touch_list_) {
            int row;
            ring_spot(panes_[0].ring_x, panes_[0].ring_y, panes_[0].ring_r);
            list_touch(e, now, row);
            if (p.pressed() && rings_.on) {
                rings_.on = false;
                ring_flip_ = true;
            }
        }
        return Act::None;
    }
    case Ev::TouchMove:
        if (touch_list_) {
            int row;
            list_touch(e, now, row);
        }
        if (rings_.touch >= 0 && !touch_tap(touch_x_, touch_y_, e.x, e.y))
            rings_.press[rings_.touch].slop_cancel(now);
        return Act::None;
    case Ev::TouchUp: {
        if (!touch_down_)
            return Act::None;
        touch_down_ = false;
        int ring = rings_.touch;
        rings_.touch = -1;
        if (ring >= 0 && touch_tap(touch_x_, touch_y_, e.x, e.y))
            rings_.press[ring].tap(now);
        else if (ring >= 0)
            rings_.press[ring].slop_cancel(now);
        if (touch_list_) {
            touch_list_ = false;
            int row;
            list_touch(e, now, row);
            if (row >= 0 && pivot_ == 0 && row == p.ring_row()) {
                target_ = albums_.albums[row];
                return Act::PlayAlbum;
            }
            return row >= 0 ? activate() : Act::None;
        }
        if (!touch_tap(touch_x_, touch_y_, e.x, e.y))
            return Act::None;
        if (ring >= 0)
            return activate();
        int pv = chrome_.pivot_hit(touch_x_, touch_y_);
        if (pv >= 0) {
            if (pv == pivot_)
                to_top(now);
            else
                switch_pivot(pv, now, 1);
            return Act::None;
        }
        return chrome_.header_hit(touch_x_, touch_y_) ? Act::Back : Act::None;
    }
    default:
        return Act::None;
    }
}

void AlbumPage::load(uint32_t album)
{
    album_ = album;
    book_ = lib_book(snap_.get(), album);
    rows_.s = snap_;
    rows_.mode = TrackRows::Mode::Album;
    rows_.tracks.clear();
    const ShelfBook* b = shelf_book();
    if (!b || !rows_.toc || rows_.toc->key != b->key)
        rows_.toc = b ? std::make_shared<BookToc>() : nullptr;
    if (b) {
        key_ = b->key;
    } else if (snap_ && album < snap_->albums()) {
        const LibAlbum& a = snap_->album(album);
        for (uint32_t k = 0; k < a.count; k++)
            rows_.tracks.push_back(snap_->album_track(a.first + k));
        key_ = album_key(*snap_, album);
    }
    rings_.count = b ? 1 : book_ ? 2 : 3;
    rings_.ring = std::min(rings_.ring, rings_.count - 1);
    find_spot();
}

bool AlbumPage::find_spot()
{
    int spot = -1;
    uint32_t ms = 0, chapter = 0;
    const Player* p = rows_.player;
    live_ = live_spot(spot, ms);
    if (!live_ && book_ && p && p->library() == snap_ && p->book_spot(album_, chapter, ms) &&
        chapter < rows_.tracks.size())
        spot = (int)chapter;
    if (spot == rows_.spot && (spot < 0 || spot_left(spot, ms) == spot_left(spot, rows_.spot_ms)))
        return false;
    rows_.spot = spot;
    rows_.spot_ms = spot < 0 ? 0 : ms;
    spot_rev_++;
    return true;
}

bool AlbumPage::live_spot(int& row, uint32_t& ms) const
{
    const Player* p = rows_.player;
    if (!book_ || !p || p->library() != snap_ || !p->playing() || !p->book_queue())
        return false;
    auto at = std::find(rows_.tracks.begin(), rows_.tracks.end(), p->track());
    if (at == rows_.tracks.end())
        return false;
    row = (int)(at - rows_.tracks.begin());
    ms = (uint32_t)std::max<int64_t>(0, p->position_ms());
    return true;
}

uint32_t AlbumPage::spot_left(int row, uint32_t ms) const
{
    uint32_t dur = rows_.s->track(rows_.tracks[(size_t)row]).dur_ms;
    return (dur - std::min(ms, dur)) / 1000;
}

void AlbumPage::spot_changed()
{
    if (!find_spot())
        return;
    list_.invalidate();
    dirty_ = true;
}

bool AlbumPage::spot_stale() const
{
    int spot = -1;
    uint32_t ms = 0;
    if (!live_spot(spot, ms))
        return live_;
    return spot != rows_.spot || spot_left(spot, ms) != spot_left(spot, rows_.spot_ms);
}

Rect AlbumPage::spot_tick()
{
    int was = rows_.spot;
    Rect owed;
    if (!find_spot())
        return owed;
    if (was != rows_.spot) {
        list_.invalidate();
        dirty_ = true;
    }
    for (int r : {was, rows_.spot})
        if (r >= 0) {
            list_.refill(r);
            Rect row = list_.row_rect(r, 0);
            held_add(rows_due_, row);
            owed = owed.unite(row);
        }
    return owed;
}

void AlbumBody::attach_rows(const ListModel& m, bool force)
{
    ListView& l = pane();
    fx band = has_rings() ? tok::detailBlockRing + tok::albumRowsGap : 0;
    fx top = kept_u(tok::albumRowsTop + band), collapse = kept_u(kShrink + kDock + band);
    if (force || top != l.top() || collapse != l.collapse())
        l.attach(&m, sz().rowHeight, top, content_bottom(), collapse);
    l.first_docks = band > 0;
}

std::string AlbumPage::head_line(bool title) const
{
    if (!has_album())
        return {};
    const ShelfBook* b = shelf_book();
    std::string text = b ? (title ? b->title : b->creator.empty() ? "unknown author" : b->creator)
                         : snap_->str(title ? snap_->album(album_).title : snap_->album(album_).artist);
    return docked_line(title, text);
}

std::string AlbumBody::docked_line(bool title, const std::string& text) const
{
    Scope scope(Fit::Std, "album.block");
    int room64 = px(canvas_w() - tok::edge) * 64 - to64(kAlbum.docks ? kDockX : kAlbum.text_x);
    return one_line(fonts_, (title ? role::npAlbum : role::npArtist).style(), text, room64);
}

void AlbumPage::open(std::shared_ptr<const Snapshot> s, uint32_t album, const Player* p, int64_t now, uint32_t track)
{
    snap_ = std::move(s);
    rows_.player = p;
    load(album);
    attach_rows(rows_, false);
    touch_down_ = touch_list_ = key_held_ = false;
    rings_.drop();
    rings_.reset();
    rings_.ring = 0;
    list_.reset_model(&rows_, now, 0);
    list_.set_focus(0, 0, now, false);
    list_.scroll().set(0);
    auto at = std::find(rows_.tracks.begin(), rows_.tracks.end(), track);
    rings_.on = has_rings() && at == rows_.tracks.end();
    if (at != rows_.tracks.end()) {
        list_.set_focus((int)(at - rows_.tracks.begin()), 0, now, false);
        list_.ensure_visible(now);
    }
    dirty_ = true;
}

void AlbumPage::restore(pos64 off, int focus, int64_t now)
{
    if (focus >= 0 && focus < rows_.count()) {
        rings_.on = false;
        list_.set_focus(focus, 0, now, false);
    }
    list_.scroll().set(off);
    dirty_ = true;
}

void AlbumPage::set_library(std::shared_ptr<const Snapshot> s, int64_t now)
{
    uint64_t key = list_.focus_key();
    snap_ = std::move(s);
    uint32_t found = epub() && shelf_ ? shelf_->find(key_) : kNone;
    for (uint32_t i = 0; !epub() && snap_ && i < snap_->albums(); i++)
        if (album_key(*snap_, i) == key_) {
            found = i;
            break;
        }
    load(found);
    attach_rows(rows_, false);
    list_.reset_model(&rows_, now, key);
    if (!has_rings())
        rings_.on = false;
    dirty_ = true;
}

void AlbumPage::set_shelf(std::shared_ptr<const ShelfList> s, int64_t now)
{
    uint64_t key = list_.focus_key();
    shelf_ = std::move(s);
    if (!epub())
        return;
    load(shelf_ ? shelf_->find(key_) : kNone);
    attach_rows(rows_, false);
    list_.reset_model(&rows_, now, key);
    dirty_ = true;
}

void AlbumPage::set_toc(std::shared_ptr<const BookToc> t, int64_t now)
{
    if (!epub() || !t || t->key != key_ || (rows_.toc && *rows_.toc == *t))
        return;
    rows_.toc = std::move(t);
    list_.reset_model(&rows_, now, 0);
    dirty_ = true;
}

void AlbumPage::release(int64_t now)
{
    snap_.reset();
    load(kNone);
    rows_.s.reset();
    key_ = 0;
    list_.reset_model(&rows_, now, 0);
}

void AlbumPage::set_pages(std::shared_ptr<const TocPages> p, int64_t now)
{
    if (!epub() || !p || p->key != key_)
        return;
    rows_.pages = std::move(p);
    list_.reset_model(&rows_, now);
    dirty_ = true;
}

pos64 AlbumBody::text_rise() const
{
    fx descent = fx_div(fx_int(fonts_.descent(role::npAlbum.std_style().px)), ppu());
    return std::max<pos64>(1, (pos64)kept_u(tok::albumArtTop - tok::npAlbumBaseline) - descent);
}

pos64 AlbumBody::text_x() const
{
    if (!kAlbum.docks)
        return kept_u(kAlbum.text_x);
    pos64 end = text_rise();
    return (pos64)kept_u(tok::edge) +
           (pos64)kept_u(kDockX - tok::edge) * std::min(dock(), end) / end;
}

int AlbumBody::art_side_px() const { return px64(art_top() + art_side()) - px64(art_top()); }

Rect AlbumBody::content_rect() const
{
    int top = px64(rows_top()), art = std::min(px64(art_top()), art_top_drawn_);
    if (to64((fx)text_x()) != text_drawn_)
        top = std::min(art, std_px(tok::pivotTop));
    else if (art_side_px() != art_drawn_ || px64(art_top()) != art_top_drawn_)
        top = art;
    return {px(kAlbum.rows_x), top, kPortraitW, px(content_bottom())};
}

void AlbumBody::draw_header(Canvas& c)
{
    int x64 = to64((fx)text_x()), x = px64(text_x());
    text_drawn_ = x64;
    Scope scope(Fit::Std, "album.block");
    int px_album = role::npAlbum.style().px;
    if (c.clip().y0 >= px(kAlbum.title_y) + fonts_.descent(px_album) + px_album / 12)
        return;
    std::string artist = head_line(false), album = head_line(true);
    Rect clip{x, 0, px(canvas_w() - tok::edge), kPortraitH};
    PageInk ink(c, InkRole::Plane, kPgTitle);
    if (!draw_clipped(c, fonts_, role::npArtist.style(), artist, x64, px(tok::npTextTop),
                      alpha256(role::npArtist.alpha), clip, {}, kWhite) ||
        !draw_clipped(c, fonts_, role::npAlbum.style(), album, x64, px(tok::npAlbumBaseline),
                      alpha256(role::npAlbum.alpha), clip, {}, kWhite))
        retry_ = true;
}

Rect AlbumBody::art_rect() const
{
    int side = art_side_px(), ax = std_px(tok::albumArtX), ay = px64(art_top());
    return Rect{ax, ay, ax + side, ay + side};
}

const Image* AlbumPage::art_image() const
{
    return has_album() ? tiles_.peek(album_, std_px(tok::tileL)) : nullptr;
}

const Image* AlbumPage::art_held(int side, uint32_t& gen, bool touch)
{
    const Image* t = touch ? tiles_.get(album_, side) : tiles_.peek(album_, side);
    gen = t ? tiles_.entry_gen(album_, side) : 0;
    return t;
}

const Image* AlbumPage::art_pick(int side, bool large_first)
{
    bool ok = has_album();
    int grid = std_px(kGridTile), large = std_px(tok::tileL);
    const Image* img = ok && !large_first && side <= grid ? tiles_.get(album_, grid) : nullptr;
    if (!img && ok)
        img = tiles_.get(album_, large);
    if (!img && ok)
        img = tiles_.peek(album_, grid);
    return img;
}

bool AlbumPage::art_cell(ArtCell& cell) const
{
    cell.album = album_;
    return has_album();
}

const Image* AlbumBody::art_tile(bool& shown, bool large_first)
{
    shown = !no_art_;
    return shown ? art_pick(art_side_px(), large_first) : nullptr;
}

void AlbumBody::draw_art(Canvas& c)
{
    prof::Scope ps(prof::AlbArt);
    int side = art_side_px(), ax = std_px(tok::albumArtX), ay = px64(art_top());
    art_drawn_ = side;
    art_top_drawn_ = ay;
    bool shown = false;
    const Image* img = art_tile(shown);
    if (!shown)
        return;
    int grid = std_px(kGridTile), large = std_px(tok::tileL), want = art_small() && side <= grid ? grid : large;
    if (ArtCell cell; !twin_ && art_cell(cell)) {
        cell.r = Rect{ax, ay, ax + side, ay + side};
        for (int s : {grid, large}) {
            if (s != large && !art_small())
                continue;
            cell.px = s;
            cell.bare = !img || (s == want && img->w != want);
            art_cells_.push_back(cell);
        }
    }
    Rect keep = c.clip();
    c.set_clip(Rect{ax, ay, ax + side, ay + side}.intersect(keep));
    PageInk ink(c, InkRole::Tile, kPgTile, tile_line({ax, ay, ax + side, ay + side}));
    if (!img)
        c.fill({ax, ay, ax + side, ay + side}, tok::color_tile);
    else if (img->w == side)
        c.blit(*img, ax, ay);
    else
        c.blit_bilinear(*img, Rect64{ax * 64, ay * 64, (ax + side) * 64, (ay + side) * 64}, 256);
    c.set_clip(keep);
}

HeaderBox AlbumBody::header_box() const { return album_header_box(fonts_, word(), kAlbum.header_right); }

bool AlbumBody::header_hit(fx x, fx y) const { return header_box().hit(x, y); }

bool AlbumBody::art_hit(fx x, fx y) const
{
    int hx = px(x), hy = px(y);
    Rect art = art_rect();
    return hx >= art.x0 && hx < art.x1 && hy >= art.y0 && hy < art.y1;
}

Rect AlbumBody::lines_rect() const
{
    int lx = px64(text_x()), top = lines_top();
    Scope scope(Fit::Std, "album.block");
    return {lx, top, px(canvas_w() - tok::edge), lines_bottom()};
}

bool AlbumBody::head_hit(fx x, fx y) const
{
    if (header_hit(x, y))
        return false;
    int hx = px(x), hy = px(y);
    bool art = art_hit(x, y);
    Rect l = lines_rect();
    return art || (hx >= l.x0 && hx < l.x1 && hy >= l.y0 && hy < l.y1);
}

void AlbumBody::leave_bands(std::vector<Rect>& r, std::vector<Part>& p) const
{
    album_leave_bands(fonts_, head_line(false).c_str(), head_line(true).c_str(), art_rect(), px64(rows_top()), pane(),
                      r, p);
}

namespace {

void leave_band(Rect b, Part q, std::vector<Rect>& r, std::vector<Part>& p)
{
    b = b.intersect(kScreen);
    if (b.empty())
        return;
    r.push_back(b);
    p.push_back(q);
}

int pivot_ink_bottom(Fonts& f, const Chrome& ch)
{
    if (ch.pivots() == 0)
        return std_px(tok::pivotTop);
    thread_local GlyphRun run = reserved_run();
    int low = 0;
    for (int i = 0; i < ch.pivots(); i++)
        for (const Role* r : {&role::pivotActive, &role::pivotInactive}) {
            int t = 0, b = 0;
            f.run_into(run, r->style(), ch.name(i), Dir::Auto);
            if (!f.ink_rows(run, t, b))
                return -1;
            low = std::max(low, b);
        }
    return px(tok::page_pivotBaseline) + low;
}

}

int name_drop(Fonts& f, const Chrome& ch, const std::string& name, int* top)
{
    return mark_drop(f, role::detailName.style(), name, to64(tok::hubEdge),
                     {px(tok::hubEdge), 0, kPortraitW, kPortraitH}, px(tok::detailNameBaseline),
                     pivot_ink_bottom(f, ch), top);
}

void album_leave_bands(Fonts& f, const char* artist, const char* album, Rect art, int rows, const ListView& list,
                       std::vector<Rect>& r, std::vector<Part>& p)
{
    int hy = std::min(std_px(tok::pivotTop), kPortraitH), bottom = std::min(px(content_bottom()), kPortraitH), mid = 0;
    {
        Scope scope(Fit::Std, "album.block");
        int at = 0, ab = 0, lt = 0, lb = 0;
        f.ink_rows(role::npArtist.style(), artist, at, ab);
        f.ink_rows(role::npAlbum.style(), album, lt, lb);
        int low = px(tok::npTextTop) + ab, high = px(tok::npAlbumBaseline) + lt;
        mid = std::clamp((low + high + 1) / 2, hy, kPortraitH);
    }
    leave_band({art.y0 < mid ? art.x1 : 0, hy, kPortraitW, mid}, Part::NpLArtist, r, p);
    int ring = std::clamp(list.row_px(0), rows, bottom);
    leave_band({0, rows, kPortraitW, ring}, Part::NpLArtist, r, p);
    int split = std::clamp(list.row_px(list.first_visible() + 1), ring, bottom);
    leave_band({0, ring, kPortraitW, split}, Part::NpLRow1, r, p);
    leave_band({0, split, kPortraitW, kPortraitH}, Part::NpLRows, r, p);
}

void detail_leave_bands(int rows, int name_top, const ListView& list, int press_ring, bool press_row,
                        std::vector<Rect>& r, std::vector<Part>& p)
{
    int bottom = std::min(px(content_bottom()), kPortraitH), head = px(tok::pivotTop);
    fx cap_top = tok::detailNameBaseline - fx_mul(tok::capHeight, tok::type_detailName_size);
    int name = name_top >= 0 ? name_top : px(cap_top), ring = 0, top = 0, halo = 0, cx[3] = {};
    {
        Scope scope(Fit::Std, "artist.block");
        ring = px(tok::detailBlockRing);
        halo = ring_halo(ring) + 1;
        top = px(tok::detailRingTop);
        for (int i = 0; i < 3; i++)
            cx[i] = px(kArtistRingX[i]) + ring / 2;
    }
    int r0 = std::max(name, top - halo), r1 = std::min(rows, top + ring + halo);
    leave_band({0, 0, kPortraitW, head}, Part::NpLHead, r, p);
    leave_band({0, head, kPortraitW, name}, Part::NpLPivot, r, p);
    leave_band({0, name, kPortraitW, r0}, Part::NpLName, r, p);
    const int xs[4] = {0, (cx[0] + cx[1]) / 2, (cx[1] + cx[2]) / 2, kPortraitW};
    const Part rp[3] = {Part::NpLRing0, Part::NpLRing1, Part::NpLRing2};
    for (int i = 0; i < 3; i++)
        leave_band({xs[i], r0, xs[i + 1], r1}, i == press_ring ? Part::NpLPress : rp[i], r, p);
    int f = list.focus_row();
    Rect on;
    if (press_row && f >= 0)
        on = {0, std::max(rows, list.row_px(f)), kPortraitW, std::min(bottom, list.row_px(f + 1))};
    leave_band({0, r1, kPortraitW, on.empty() ? kPortraitH : on.y0}, Part::NpLLabel, r, p);
    if (!on.empty()) {
        leave_band({0, on.y1, kPortraitW, kPortraitH}, Part::NpLLabel, r, p);
        leave_band(on, Part::NpLPress, r, p);
    }
}

int AlbumBody::ring_alpha() const
{
    if (!has_rings())
        return 0;
    pos64 fade = kept_u(tok::albumRingFade), l = std::clamp<pos64>(pane().lift() - ring_fade_start(), 0, fade);
    return (int)(256 * (fade - l) / fade);
}

int AlbumBody::ring_press(int64_t now, int focus, RingAt* at, fx* lit, int cap)
{
    if (ring_alpha() != 256)
        return 0;
    int bottom = px(content_bottom()), top = ring_top_px();
    Rect art{0, px64(rows_top() - kept_u(tok::albumRowsGap)), kPortraitW, bottom};
    Scope scope(Fit::Std, "album.block");
    int ring = px(tok::detailBlockRing);
    int n = rings_.lit_row(top + ring / 2, ring, focus, now, at, lit, cap);
    for (int i = 0; i < n; i++)
        at[i].clip = art;
    return n;
}

bool AlbumBody::ring_box_y(pos64& y0, pos64& y1) const
{
    y0 = rows_top();
    y1 = std::min<pos64>(ring_bottom(), content_bottom());
    return ring_alpha() > 0;
}

int AlbumBody::ring_hit(fx x, fx y) const
{
    pos64 y0, y1;
    if (!ring_box_y(y0, y1) || (pos64)y < y0 || (pos64)y >= y1)
        return -1;
    return rings_.hit(to_std(x));
}

bool AlbumBody::ring_px(int i, int& x, int& y) const
{
    if (i < 0 || i >= rings_.count || !has_rings() || ring_alpha() < 256)
        return false;
    int top = ring_top_px();
    Scope scope(Fit::Std, "album.block");
    int ring = px(tok::detailBlockRing);
    y = top + ring / 2;
    x = rings_.cx(i, ring);
    return true;
}

Rect AlbumBody::ring_area() const
{
    int bottom = std::min(pane().view_px(), px(content_bottom()));
    return Rect{0, px64(rows_top() - kept_u(tok::albumRowsGap)), kPortraitW, bottom}.intersect(kScreen);
}

void AlbumBody::draw_rings(Canvas& c, int64_t now, bool hide_focus)
{
    int a = ring_alpha();
    if (a <= 0)
        return;
    Rect keep = c.clip();
    int bottom = px(content_bottom()), top = ring_top_px();
    Rect rows{0, px64(rows_top()), kPortraitW, bottom};
    Rect art{0, px64(rows_top() - kept_u(tok::albumRowsGap)), kPortraitW, bottom};
    Scope scope(Fit::Std, "album.block");
    int ring = px(tok::detailBlockRing), cy = top + ring / 2;
    PageInk ink(c, InkRole::Plane, kPgRing, top);
    c.set_clip(art.intersect(keep));
    if (a == 256 && !rest_)
        rings_.draw_press(c, glyphs_, cy, ring, now, a);
    c.set_clip(rows.intersect(keep));
    rings_.draw(c, glyphs_, cy, ring, rings_.on && !hide_focus ? rings_.ring : -1, now, false, a);
    c.set_clip(keep);
}

Rect AlbumBody::draw_press(Canvas& c, int64_t now)
{
    Rect area = ring_area();
    if (area.empty())
        return {};
    Rect keep = c.clip();
    c.set_clip(area);
    c.fill(area, palette(ui_scheme()).bg);
    draw_rings(c, now, false);
    c.set_clip(keep);
    return area;
}

int AlbumBody::lines_top() const
{
    Scope scope(Fit::Std, "album.block");
    return px(tok::npTextTop) - fonts_.ascent(role::npArtist.style().px);
}

int AlbumBody::lines_bottom() const
{
    Scope scope(Fit::Std, "album.block");
    return px(tok::npAlbumBaseline) + fonts_.descent(role::npAlbum.style().px);
}

int AlbumBody::raster_top() const
{
    Scope scope(Fit::Std, "album.block");
    return lines_top() - role::npArtist.style().px / 6;
}

int AlbumBody::raster_bottom() const
{
    Scope scope(Fit::Std, "album.block");
    return lines_bottom() + role::npAlbum.style().px / 12;
}

void AlbumBody::raster_size(AlbumRaster r, int& w, int& h)
{
    Scope scope(Fit::Std, "album.block");
    int d = px(tok::detailBlockRing), si = px(tok::ringStrokeIdle), sf = px(tok::ringStrokeFocused);
    const Coverage* cv = nullptr;
    switch (r) {
    case AlbumRaster::StrokeIdle:
        cv = &glyphs_.ring(d, si);
        break;
    case AlbumRaster::StrokeFocused:
        cv = &glyphs_.ring(d, sf);
        break;
    case AlbumRaster::GlyphPlay:
    case AlbumRaster::GlyphPlus:
    case AlbumRaster::GlyphShuffle:
        cv = &glyphs_.glyph(kAlbumRingGlyphs[(int)r - (int)AlbumRaster::GlyphPlay], d / 2);
        break;
    case AlbumRaster::PressComposite:
        cv = &glyphs_.halo(d, sf, ring_halo(d));
        break;
    default:
        w = px(canvas_w() - tok::edge) - px(tok::edge);
        h = raster_bottom() - raster_top();
        return;
    }
    w = cv->w;
    h = cv->h;
}

bool AlbumBody::paint_raster(AlbumRaster r, Canvas& c, Rect at, int ring, bool focused)
{
    Rect keep = c.clip();
    c.set_clip(at.intersect(keep));
    int top = raster_top();
    std::string artist, album;
    if (r == AlbumRaster::Lines) {
        artist = head_line(false);
        album = head_line(true);
    }
    Scope scope(Fit::Std, "album.block");
    int d = px(tok::detailBlockRing), cx = at.x0 + (at.x1 - at.x0) / 2, cy = at.y0 + (at.y1 - at.y0) / 2;
    bool ok = true;
    switch (r) {
    case AlbumRaster::StrokeIdle:
    case AlbumRaster::StrokeFocused: {
        bool f = r == AlbumRaster::StrokeFocused;
        draw_centered(c, glyphs_.ring(d, px(f ? tok::ringStrokeFocused : tok::ringStrokeIdle)), cx, cy, kWhite,
                      alpha256(f ? tok::alpha_full : tok::alpha_mid));
        break;
    }
    case AlbumRaster::GlyphPlay:
    case AlbumRaster::GlyphPlus:
    case AlbumRaster::GlyphShuffle:
        draw_centered(c, glyphs_.glyph(kAlbumRingGlyphs[(int)r - (int)AlbumRaster::GlyphPlay], d / 2), cx, cy, kWhite,
                      256);
        break;
    case AlbumRaster::PressComposite:
        if (ring >= 0 && ring < 3)
            draw_detail_ring(c, glyphs_, kAlbumRingGlyphs[ring], cx, cy, d, focused, kOne);
        break;
    default:
        ok = draw_clipped(c, fonts_, role::npArtist.style(), artist, at.x0 * 64, at.y0 + px(tok::npTextTop) - top,
                          alpha256(role::npArtist.alpha), at, {}, kWhite) &&
             draw_clipped(c, fonts_, role::npAlbum.style(), album, at.x0 * 64, at.y0 + px(tok::npAlbumBaseline) - top,
                          alpha256(role::npAlbum.alpha), at, {}, kWhite);
        break;
    }
    c.set_clip(keep);
    return ok;
}

AlbumQuads AlbumBody::quads(int64_t now, bool hide_focus, bool covered)
{
    AlbumQuads q;
    int bottom = px(content_bottom()), top = ring_top_px(), tx = px64(text_x());
    q.pane_y = pane().view_px();
    q.rows_clip = rows_clip();
    q.press_clip = {0, px64(rows_top() - kept_u(tok::albumRowsGap)), kPortraitW, bottom};
    q.ring_a = ring_alpha();
    q.focused = rings_.on && !hide_focus ? rings_.ring : -1;
    q.rows_focus = !hide_focus && !covered;
    q.rings = rings_.count;
    q.art = art_rect();
    bool shown = false;
    const Image* img = art_tile(shown);
    q.art_tile = img ? img->w : 0;
    q.lines_x = to64((fx)text_x()) >> 6;
    q.lines_y = raster_top();
    Scope scope(Fit::Std, "album.block");
    int d = px(tok::detailBlockRing);
    q.ring_cy = top + d / 2;
    q.lines_clip = {tx, 0, px(canvas_w() - tok::edge), raster_bottom()};
    for (int i = 0; i < rings_.count; i++) {
        q.ring_cx[i] = rings_.cx(i, d);
        q.glyph_a[i] = alpha256(q.focused == i ? tok::alpha_full : tok::alpha_mid) * q.ring_a >> 8;
        fx l = q.ring_a == 256 ? rings_.press[i].look(now) : 0;
        if (l > 0 && alpha256(l) > q.press_a) {
            q.press_ring = i;
            q.press_a = alpha256(l);
            q.press_focused = rings_.on && rings_.ring == i;
        }
    }
    return q;
}

bool AlbumBody::paint_row(Canvas& c, int r, int top, int64_t now, bool focus_shown)
{
    ListView& l = pane();
    bool rings = rings_.on;
    Row& row = l.slot(r);
    fx a = rings ? tok::type_listPrimary_alphaDim
                 : l.row_alpha(r, now, tok::type_listPrimary_alpha, tok::type_listPrimary_alphaDim);
    if (rings_.on)
        a = l.row_flat(r, a);
    bool framed = row.kind == Row::Divider && focus_shown && !rings && r == l.focus_row();
    return draw_list_row(c, fonts_, &glyphs_, row, top, a, framed, l.glow(r, now), now, focus_shown && !rings);
}

bool AlbumBody::paint_rows(Canvas& c, int y0, int y1, int at, int64_t now, const Look& look, bool focus_shown)
{
    ListView& l = pane();
    int n = row_count();
    if (n == 0)
        return true;
    int rest = l.rest_row();
    bool on = std::exchange(rings_.on, look.rings);
    l.set_rest(true);
    l.set_rest_row(look.rest);
    l.set_rest_mix(look.step, look.mix);
    Rect keep = c.clip();
    c.set_clip(Rect{0, at, kPortraitW, at + y1 - y0}.intersect(keep));
    bool ok = true;
    for (int r = 0; r < n; r++) {
        int top = px64(l.row_top(r));
        if (top >= y1)
            break;
        if (px64(l.row_top(r + 1)) <= y0)
            continue;
        ok = paint_row(c, r, at + top - y0, now, focus_shown) && ok;
    }
    c.set_clip(keep);
    l.set_rest(false);
    l.set_rest_row(rest);
    l.set_rest_step(-1, false);
    rings_.on = on;
    return ok;
}

int AlbumPage::playing_row() const
{
    int n = rows_.count();
    for (int r = 0; rows_.player && !rows_.toc && r < n; r++)
        if (rows_.player->track() == rows_.tracks[(size_t)r])
            return r;
    return -1;
}

int AlbumBody::rows_reach() const { return px64(pane().row_top(row_count())); }

uint64_t AlbumBody::rows_base_version() const
{
    const ListView& l = pane();
    return stamp_mix({(uint64_t)l.gen(), (uint64_t)l.table_ver(), (uint64_t)ui_scheme(), (uint64_t)accent_hue(),
                      (uint64_t)accent_off(), (uint64_t)(int64_t)l.hide_title});
}

uint64_t AlbumBody::rows_version() const
{
    return stamp_mix({rows_base_version(), (uint64_t)(int64_t)pane().focus_row(), (uint64_t)rings_.on});
}

bool AlbumBody::moving(int64_t now) const
{
    const ListView& l = pane();
    bool scroll = l.moving();
    bool focus = l.focus_moving(now);
    bool press = pressing(now) || l.press_stale(now);
    bool glow = l.glow_live(now);
    return scroll || focus || press || glow;
}

uint64_t AlbumBody::raster_version() const
{
    return stamp_mix({(uint64_t)ui_scheme(), (uint64_t)fonts_.owed_epoch(),
                      hash64_join(head_line(false), '\n', head_line(true))});
}

uint64_t AlbumBody::press_version(int ring, bool focused) const
{
    return stamp_mix({(uint64_t)(int64_t)ring, (uint64_t)focused, (uint64_t)ui_scheme(),
                      (uint64_t)fonts_.owed_epoch()});
}

void AlbumBody::fade_focus()
{
    pos64 gone = ring_fade_start() + (pos64)kept_u(tok::albumRingFade);
    if (rings_.on && ring_alpha() <= 0 && pane().scroll().target() >= gone) {
        rings_.on = false;
        dirty_ = true;
    }
}

bool AlbumBody::step(int64_t now)
{
    head_sheet_ = false;
    bool moved = pane().step(now);
    fade_focus();
    return moved;
}

void AlbumBody::key_down(int64_t now)
{
    key_held_ = true;
    head_sheet_ = false;
    if (rings_.on)
        rings_.press[rings_.ring].down(now);
    else
        DetailPage::key_down(now);
}

void AlbumBody::key_up(int64_t now)
{
    key_held_ = false;
    rings_.key_up(now);
    DetailPage::key_up(now);
}

DetailPage::Act AlbumBody::ring_act()
{
    dirty_ = true;
    return rings_.ring == 0 ? Act::Play : rings_.ring == 1 ? Act::Add : Act::Shuffle;
}

void AlbumBody::draw_content(Canvas& c, int64_t now, bool hide_focus, bool covered)
{
    ListView& l = pane();
    if (!twin_)
        art_cells_.clear();
    {
        prof::Scope ps(prof::AlbHeader);
        if (!bare_ && !draw_album_header(c, fonts_, word()))
            retry_ = true;
    }
    draw_header(c);
    draw_art(c);
    draw_state(c);
    if (!has_rings() && !row_count())
        return;
    prof::Scope ps(prof::AlbRows);
    Rect keep = c.clip();
    c.set_clip(Rect{px(kAlbum.rows_x), px64(rows_top()), kPortraitW, px(content_bottom())}.intersect(keep));
    l.settle_view();
    for (int r = l.first_visible(); r <= l.last_visible(); r++) {
        int top = l.row_px(r);
        if (!paint_row(c, r, top, now, !hide_focus && !covered))
            retry_ = true;
    }
    c.set_clip(keep);
    draw_rings(c, now, hide_focus);
}

void AlbumBody::render(Canvas& c, int64_t now, bool bare, bool hide_focus, bool covered)
{
    retry_ = false;
    c.set_clip(kScreen);
    {
        prof::Scope ps(prof::AlbGround);
        c.ground(kScreen, flat_ground(c, ui_scheme()));
    }
    bare_ = bare;
    draw_content(c, now, hide_focus, covered);
    bare_ = false;
    paint_thumb(c, now);
    c.set_clip(kScreen);
    drawn_off_ = pane().offset();
    drawn_at_ = now;
    dirty_ = retry_;
}

bool AlbumPage::selection(std::vector<uint32_t>& tracks, uint32_t& start) const
{
    tracks = rows_.tracks;
    start = rings_.on ? 0 : (uint32_t)list_.focus_row();
    return !tracks.empty();
}

DetailPage::Act AlbumBody::event(const Event& e, int64_t now)
{
    ListView& l = pane();
    switch (e.kind) {
    case Ev::KnobCw:
        if (rings_.on && rings_.ring < rings_.count - 1) {
            rings_.turn(rings_.ring + 1, key_held_, now);
            l.to_top(now);
        } else if (rings_.on) {
            if (!row_count())
                return Act::None;
            rings_.on = false;
            l.set_focus(0, 0, now, false);
            l.ensure_visible(now);
            if (key_held_) {
                rings_.press[rings_.ring].cancel(now);
                l.key_down(now);
            }
        } else {
            l.move(1, now);
            return Act::None;
        }
        dirty_ = true;
        return Act::None;
    case Ev::KnobCcw:
        if (!rings_.on && has_rings() && l.focus_row() == 0) {
            rings_.on = true;
            rings_.ring = rings_.count - 1;
            l.to_top(now);
            if (key_held_) {
                l.key_up(now);
                rings_.press[rings_.ring].down(now);
            }
        } else if (!rings_.on) {
            l.move(-1, now);
            return Act::None;
        } else if (rings_.ring > 0) {
            rings_.turn(rings_.ring - 1, key_held_, now);
            l.to_top(now);
        } else {
            return Act::None;
        }
        dirty_ = true;
        return Act::None;
    case Ev::KnobSelect:
        if (rings_.on)
            return ring_act();
        return row_count() ? row_act(l.focus_row(), now) : Act::None;
    case Ev::TouchDown: {
        touch_down_ = true;
        touch_x_ = e.x;
        touch_y_ = e.y;
        touch_ms_ = e.ms;
        bool head = (pos64)e.y < rows_top();
        bool catches = head && l.scroll().flinging() && !header_hit(e.x, e.y);
        touch_list_ = !head || catches;
        head_drag_ = !touch_list_;
        if (touch_list_)
            l.press(e.x, e.y, e.ms, now, catches ? -1 : ListView::kByPlace);
        rings_.touch = touch_list_ && l.caught() ? -1 : ring_hit(e.x, e.y);
        head_touch_ = !touch_list_ && rings_.touch < 0 && head_hit(e.x, e.y);
        art_touch_ = head_touch_ && art_hit(e.x, e.y);
        head_sheet_ = false;
        if (rings_.touch >= 0) {
            rings_.on = true;
            rings_.ring = rings_.touch;
            rings_.press[rings_.ring].down(now);
            dirty_ = true;
        }
        if (touch_list_ && l.pressed_row() >= 0 && rings_.on) {
            rings_.on = false;
            ring_flip_ = true;
        }
        return Act::None;
    }
    case Ev::TouchMove:
        if (head_drag_ && !touch_tap(touch_x_, touch_y_, e.x, e.y)) {
            head_drag_ = false;
            if (axis_of((int64_t)e.x - touch_x_, (int64_t)e.y - touch_y_) == Axis::Vertical) {
                head_touch_ = art_touch_ = false;
                touch_list_ = true;
                l.press(touch_x_, touch_y_, touch_ms_, now, -1, true);
            }
        }
        if (rings_.touch >= 0 && !touch_tap(touch_x_, touch_y_, e.x, e.y)) {
            rings_.press[rings_.touch].slop_cancel(now);
            rings_.touch = -1;
        }
        if (touch_list_) {
            int row;
            list_touch(e, now, row);
            if (l.dragging() && rings_.on && has_rings()) {
                rings_.on = false;
                ring_flip_ = true;
            }
        }
        fade_focus();
        return Act::None;
    case Ev::TouchUp: {
        if (!touch_down_)
            return Act::None;
        bool art = art_touch_;
        touch_down_ = head_touch_ = art_touch_ = false;
        int ring = rings_.touch;
        bool tap = touch_tap(touch_x_, touch_y_, e.x, e.y);
        rings_.touch = -1;
        if (ring >= 0 && tap)
            rings_.press[ring].tap(now);
        else if (ring >= 0)
            rings_.press[ring].slop_cancel(now);
        if (touch_list_) {
            touch_list_ = false;
            int row;
            list_touch(e, now, row);
            fade_focus();
            if (row >= 0)
                return row_act(row, now);
            return ring >= 0 && tap ? ring_act() : Act::None;
        }
        if (touch_tap(touch_x_, touch_y_, e.x, e.y) && header_hit(touch_x_, touch_y_))
            return Act::Back;
        pos64 docked = std::min<pos64>(l.collapse(), l.scroll().limit());
        if (tap && art && l.scroll().target() < docked) {
            l.scroll_to(now, docked, 0, tok::motion_scroll >> kFxBits, Curve::EaseIn);
            dirty_ = true;
        }
        return Act::None;
    }
    default:
        return Act::None;
    }
}

void QueueRows::fill(int row, Row& out) const
{
    if (row < 0 || row >= count())
        return;
    out.kind = Row::Item;
    out.number = std::to_string(row + 1);
    TrackView v = player->info(player->track_at((uint32_t)row));
    if (v.valid) {
        out.primary = v.title;
        out.secondary = v.artist;
    } else if (std::string m = player->missing_name((uint32_t)row); !m.empty()) {
        out.primary = m;
        out.secondary = kNotOnCard;
    }
    out.accent = (uint32_t)row == player->slot();
}

bool QueueRows::find(uint64_t k, int& row, int& col) const
{
    int s = player ? player->slot_of_key((uint32_t)k) : -1;
    if (s < 0)
        return false;
    row = s;
    col = 0;
    return true;
}

void QueuePage::start()
{
    chrome_.measure(fonts_, "queue", {});
    list_.set_fonts(&fonts_);
    list_.attach(&rows_, sz().rowHeight, tok::queueRowsTop, content_bottom());
    list_.press_rows = true;
}

std::string QueuePage::count_text() const
{
    const Player* p = rows_.player;
    uint32_t n = p ? p->slots() : 0;
    std::string count = std::to_string(n ? p->slot() + 1 : 0) + " of " + std::to_string(n);
    if (!n || !rows_.s || !p->book_queue())
        return count;
    int64_t left = left_ms_ - std::clamp<int64_t>(p->position_ms(), 0, left_ms_);
    int64_t m = (left + 59999) / 60000;
    std::string words = m < 60 || m % 60 ? std::to_string(m % 60) + " min left" : "left";
    return count + ", " + (m >= 60 ? std::to_string(m / 60) + " h " : "") + words;
}

void QueuePage::sum_left()
{
    const Player* p = rows_.player;
    left_ms_ = 0;
    if (!p || !rows_.s || !p->book_queue())
        return;
    const Snapshot& s = *rows_.s;
    uint32_t album = kNone;
    for (uint32_t i = p->slot(); i < p->slots(); i++) {
        uint32_t t = p->track_at(i);
        if (t >= s.tracks() || !s.track(t).kind || (album != kNone && s.track(t).album != album))
            break;
        album = s.track(t).album;
        left_ms_ += s.track(t).dur_ms;
    }
}

void QueuePage::open(std::shared_ptr<const Snapshot> s, const Player* p, int64_t now)
{
    snap_ = s;
    rows_.s = std::move(s);
    rows_.player = p;
    list_.reset_model(&rows_, now, 0);
    if (p && p->slots()) {
        list_.set_focus((int)p->slot(), 0, now, false);
        pos64 want = list_.row_top((int)p->slot());
        list_.scroll().set(std::min<pos64>(want, list_.scroll().limit()));
    }
    rev_ = p ? p->queue_rev() : 0;
    slot_ = p ? p->slot() : 0;
    slots_ = p ? p->slots() : 0;
    remote_rev_ = p ? p->remote_rev() : 0;
    rows_rev_ = p ? p->rows_rev() : 0;
    sum_left();
    shown_count_ = count_text();
    dirty_ = true;
}

void QueuePage::set_library(std::shared_ptr<const Snapshot> s, int64_t now)
{
    snap_ = s;
    rows_.s = std::move(s);
    list_.reset_model(&rows_, now);
    sum_left();
    dirty_ = true;
}

void QueuePage::sync(int64_t now)
{
    const Player* p = rows_.player;
    if (!stale())
        return;
    bool rows = p->queue_rev() != rev_ || p->slot() != slot_ || p->slots() != slots_ ||
                p->remote_rev() != remote_rev_ || p->rows_rev() != rows_rev_;
    rev_ = p->queue_rev();
    slot_ = p->slot();
    slots_ = p->slots();
    remote_rev_ = p->remote_rev();
    rows_rev_ = p->rows_rev();
    if (rows) {
        list_.reset_model(&rows_, now);
        sum_left();
    }
    std::string count = count_text();
    if (count != shown_count_)
        text_changed();
    shown_count_ = std::move(count);
    dirty_ = true;
}

Rect QueuePage::content_rect() const { return {0, px(tok::queueRowsTop), kPortraitW, px(content_bottom())}; }

void QueuePage::draw_content(Canvas& c, int64_t now, bool hide_focus, bool covered)
{
    page_ground(c, content_rect(), dark_scheme());
    int n = rows_.count();
    if (!status_.empty()) {
        draw_card_status(c, list_);
        return;
    }
    if (n == 0) {
        if (ready_)
            draw_line(c, list_.top(), "nothing here", list_.paint_dy());
        return;
    }
    list_.settle_view();
    for (int r = list_.first_visible(); r <= list_.last_visible(); r++) {
        int top = list_.row_px(r);
        Row& row = list_.slot(r);
        fx a = list_.row_alpha(r, now, tok::type_listPrimary_alpha, tok::type_listPrimary_alphaDim);
        if (!draw_list_row(c, fonts_, &glyphs_, row, top, a, false, list_.glow(r, now), now,
                           !hide_focus && !covered))
            retry_ = true;
    }
}

void QueuePage::draw_count(Canvas& c)
{
    if (!status_.empty() || (ready_ && rows_.count() == 0))
        return;
    PageInk ink(c, InkRole::Sub, kPgNumber);
    if (!fonts_.draw(c, role::listCount.style(), shown_count_.c_str(), to64(tok::hubEdge), px(tok::page_countBaseline),
                     kWhite, alpha256(role::listCount.alpha)))
        retry_ = true;
}

void QueuePage::render(Canvas& c, int64_t now, bool bare, bool hide_focus, bool covered)
{
    retry_ = false;
    c.set_clip(kScreen);
    page_ground(c, kScreen, dark_scheme());
    if (!bare && !chrome_.draw(c, fonts_, now))
        retry_ = true;
    draw_count(c);
    c.set_clip(content_rect());
    draw_content(c, now, hide_focus, covered);
    paint_thumb(c, now);
    c.set_clip(kScreen);
    drawn_off_ = list_.offset();
    c.set_clip(kScreen);
    drawn_at_ = now;
    dirty_ = retry_;
}

bool QueuePage::selection(std::vector<uint32_t>& tracks, uint32_t& start) const
{
    tracks.clear();
    start = (uint32_t)list_.focus_row();
    return rows_.count() > 0;
}

DetailPage::Act QueuePage::event(const Event& e, int64_t now)
{
    switch (e.kind) {
    case Ev::KnobCw:
    case Ev::KnobCcw:
        list_.move(e.kind == Ev::KnobCw ? 1 : -1, now);
        return Act::None;
    case Ev::KnobSelect:
        return rows_.count() ? Act::Play : Act::None;
    case Ev::TouchDown:
        touch_down_ = true;
        touch_x_ = e.x;
        touch_y_ = e.y;
        touch_list_ = e.y >= tok::queueRowsTop;
        head_touch_ = !touch_list_ && head_hit(e.x, e.y);
        if (touch_list_) {
            int row;
            list_touch(e, now, row);
        }
        return Act::None;
    case Ev::TouchMove:
        if (touch_list_) {
            int row;
            list_touch(e, now, row);
        }
        return Act::None;
    case Ev::TouchUp: {
        if (!touch_down_)
            return Act::None;
        touch_down_ = head_touch_ = false;
        if (touch_list_) {
            touch_list_ = false;
            int row;
            list_touch(e, now, row);
            return row >= 0 ? Act::Play : Act::None;
        }
        if (touch_tap(touch_x_, touch_y_, e.x, e.y) && chrome_.header_hit(touch_x_, touch_y_))
            return Act::Back;
        return Act::None;
    }
    default:
        return Act::None;
    }
}

bool QueuePage::head_hit(fx x, fx y) const
{
    if (!status_.empty() || rows_.count() == 0)
        return false;
    int64_t x64 = (int64_t)to_px(x) >> 10, left = to64(tok::hubEdge);
    return chrome_.header_hit(x, y) || (y >= kept_u(tok::headerBand) && x64 >= left &&
                                        x64 < left + fonts_.width64(role::listCount.style(), shown_count_.c_str()));
}

}
