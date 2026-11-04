#include "detail.h"

#include <algorithm>

#include "../lib/section.h"
#include "../lib/util.h"
#include "accent.h"
#include "marks.h"
#include "nowplaying.h"
#include "size.h"

namespace fd {

namespace {

int to64(fx u) { return (to_px(u) + 512) >> 10; }
const char* kRingGlyphs[3] = {"play", "plus", "shuffle"};
const fx kRingX[3] = {tok::detailRingX0, tok::detailRingX1, tok::detailRingX2};

int px64(pos64 u) { return (int)((((u * ppu()) >> kFxBits) + kHalf) >> kFxBits); }

}

std::vector<std::pair<size_t, size_t>> wrap_ranges(std::string_view s, int width64, size_t max_rows,
                                                   const std::function<int(size_t, size_t)>& width,
                                                   const std::function<size_t(size_t, size_t)>& step)
{
    std::vector<std::pair<size_t, size_t>> out;
    size_t lb = 0, le = 0, i = 0;
    bool line = false;
    while (i < s.size() && out.size() < max_rows) {
        size_t sp = s.find(' ', i);
        size_t we = sp == std::string_view::npos ? s.size() : sp;
        size_t next = sp == std::string_view::npos ? s.size() : sp + 1;
        size_t cb = line ? lb : i;
        if (width(cb, we) <= width64) {
            lb = cb;
            le = we;
            line = le > lb;
            i = next;
            continue;
        }
        if (line) {
            out.push_back({lb, le});
            line = false;
            if (out.size() >= max_rows)
                break;
        }
        size_t p = i, pb = i, pe = i;
        bool part = false;
        while (p < we) {
            size_t q = step(p, we);
            if (part && width(pb, q) > width64) {
                out.push_back({pb, pe});
                part = false;
                if (out.size() >= max_rows)
                    break;
                continue;
            }
            if (!part)
                pb = p;
            part = true;
            pe = q;
            p = q;
        }
        lb = pb;
        le = pe;
        line = part;
        i = next;
    }
    if (line && out.size() < max_rows)
        out.push_back({lb, le});
    return out;
}

std::vector<std::string> wrap_lines(Fonts& f, const TextStyle& st, const std::string& s, int width64, size_t max_lines)
{
    std::vector<std::string> out;
    auto width = [&](size_t b, size_t e) { return f.width64(st, s.substr(b, e - b).c_str()); };
    auto step = [&](size_t p, size_t end) {
        const char* q = s.data() + p;
        utf8_next(q, s.data() + end);
        return (size_t)(q - s.data());
    };
    for (const std::pair<size_t, size_t>& r : wrap_ranges(s, width64, max_lines, width, step))
        out.push_back(s.substr(r.first, r.second - r.first));
    return out;
}

std::vector<GlyphRun> wrap_runs(Fonts& f, const TextStyle& st, const std::string& s, Dir d, int width64, size_t max_rows)
{
    std::vector<GlyphRun> out;
    if (bidi_plain(s, d)) {
        for (std::string& row : wrap_lines(f, st, s, width64, max_rows)) {
            GlyphRun r;
            r.st = st;
            r.is_plain = true;
            r.width64 = f.width64(st, row.c_str());
            r.plain = std::move(row);
            out.push_back(std::move(r));
        }
        return out;
    }
    for (std::string_view piece : bidi_pieces(s)) {
        if (out.size() >= max_rows)
            break;
        std::shared_ptr<const TextLayout> l = f.layout(st, piece, d);
        auto at = [&](size_t byte) {
            return (size_t)(std::lower_bound(l->g.begin(), l->g.end(), byte,
                                             [](const TextLayout::G& g, size_t b) { return g.byte < b; }) -
                            l->g.begin());
        };
        TextPrefix pre;
        f.prefix64(st, *l, pre);
        auto width = [&](size_t b, size_t e) {
            int w = 0;
            return pre.span64(*l, b, e, w) ? w : f.span64(st, *l, b, e);
        };
        auto step = [&](size_t p, size_t end) {
            size_t i = at(p + 1);
            return std::max(p + 1, std::min(end, i < l->g.size() ? (size_t)l->g[i].byte : end));
        };
        for (const std::pair<size_t, size_t>& r : wrap_ranges(piece, width64, max_rows - out.size(), width, step))
            out.push_back(f.run(st, *l, r.first, r.second));
    }
    return out;
}

void draw_back_ring(Canvas& c, GlyphCache& g, bool hide_focus, fx press)
{
    Scope scope(Fit::Std, "backring");
    Rect keep = c.clip();
    Rect back{0, 0, px(tok::backRingX + tok::backRing), px(tok::backRingY + tok::backRing)};
    c.set_clip(back.intersect(keep));
    int bcx = px(tok::backRingX + tok::backRing / 2), bcy = px(tok::backRingY + tok::backRing / 2);
    int ba = alpha256(hide_focus ? tok::alpha_mid : tok::alpha_full);
    draw_centered(c, g.ring(px(tok::backRing), px(hide_focus ? tok::ringStrokeIdle : tok::backRingStroke), press), bcx, bcy,
                  kWhite, ba);
    draw_centered(c, g.glyph("back", px(tok::backRing) / 2, press), bcx, bcy, kWhite, ba);
    c.set_clip(keep);
}

void back_ring_icons(std::vector<Icon>& out)
{
    Scope scope(Fit::Std, "backring");
    back_ring_press_icons(out);
    out.push_back({nullptr, px(tok::backRing), px(tok::ringStrokeIdle)});
}

void back_ring_press_icons(std::vector<Icon>& out)
{
    Scope scope(Fit::Std, "backring");
    out.push_back({nullptr, px(tok::backRing), px(tok::backRingStroke)});
    out.push_back({"back", px(tok::backRing) / 2});
}

bool back_ring_hit(fx x, fx y)
{
    return to_std(x) < tok::backRingX + tok::backRing && to_std(y) < tok::backRingY + tok::backRing;
}

void TrackRows::fill(int row, Row& out) const
{
    const LibTrack& t = s->track(tracks[row]);
    out.kind = Row::Item;
    out.number = std::to_string(row + 1);
    out.primary = s->str(t.title);
    if (mode == Mode::Album) {
        if (t.dur_ms > 0)
            out.trailing = format_time(t.dur_ms);
    } else if (mode == Mode::Artist) {
        std::string name = s->str(t.artist);
        out.secondary = t.album < s->albums() ? s->str(s->album(t.album).title) : "";
        if (fold_lower(trim(name)) != artist)
            out.secondary = out.secondary.empty() ? name : name + ", " + out.secondary;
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
    bool content = p.animating(now) || p.animating(drawn_at_) || retry_ || p.offset() != drawn_off_;
    if (dirty_) {
        render(c, now, 0, false);
        return kScreen;
    }
    Thumb t = thumb(now);
    Rect area{};
    if (content || t != thumb_) {
        retry_ = false;
        area = content ? content_rect() : thumb_column(t, thumb_).intersect(content_rect());
        Rect keep = c.clip();
        c.set_clip(area);
        c.fill(area, tok::color_bg);
        draw_content(c, now, false);
        draw_thumb(c, t);
        c.set_clip(keep);
        thumb_ = t;
        drawn_at_ = now;
        drawn_off_ = p.offset();
    }
    if (pressing(now))
        area = area.unite(draw_press(c, now));
    return area;
}

bool DetailPage::animating(int64_t now) const
{
    const ListView& p = pane();
    return dirty_ || retry_ || p.animating(now) || p.animating(drawn_at_) || p.dragging() || pressing(now);
}

bool DetailPage::idle(int64_t now) const
{
    const ListView& p = pane();
    return !p.moving() && !p.animating(now) && !p.pressed() && !touch_down_;
}

void DetailPage::draw_line(Canvas& c, pos64 top, const std::string& text)
{
    if (!draw_clipped(c, fonts_, role::quickplayHint.style(), text, to64(tok::hubEdge), px64(top + tok::qpHintDrop),
                      alpha256(role::quickplayHint.alpha), content_rect()))
        retry_ = true;
}

void DetailPage::draw_ring(Canvas& c, const char* glyph, int cx, int cy, int size, bool focused, int64_t e, fx press)
{
    fx a = focused ? tok::alpha_full : tok::alpha_mid;
    draw_centered(c, glyphs_.ring(size, px(focused ? tok::ringStrokeFocused : tok::ringStrokeIdle), press), cx, cy, kWhite,
                  alpha256(a));
    int dur = tok::motion_toggle >> kFxBits, fade = tok::motion_toggleSwap >> kFxBits;
    fx scale = kOne, ga = kOne;
    if (e >= 0 && e < dur) {
        scale = fx_lerp(tok::motion_toggleScale, kOne, curve(Curve::BezierPop, (fx)(e * kOne / dur)));
        ga = e < fade ? (fx)(e * kOne / fade) : kOne;
    }
    draw_centered(c, glyphs_.glyph(glyph, fx_round((size / 2) * scale), press), cx, cy, kWhite, alpha256(fx_mul(a, ga)));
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
    chrome_.measure(fonts_, "artist", {"albums", "songs"});
    panes_[0].attach(&albums_, kept_u(tok::detailRow), kept_u(tok::detailRowsTop), content_bottom());
    panes_[1].attach(&songs_, sz().rowHeight, kept_u(tok::detailRowsTop), content_bottom());
    panes_[0].press_rows = panes_[1].press_rows = true;
    albums_.lit = &lit_;
    songs_.mode = TrackRows::Mode::Artist;
}

void ArtistPage::load(uint32_t artist)
{
    artist_ = artist;
    albums_.s = songs_.s = snap_;
    albums_.albums.clear();
    songs_.tracks.clear();
    songs_.artist.clear();
    if (snap_ && artist < snap_->artists()) {
        const LibArtist& a = snap_->artist(artist);
        songs_.artist = fold_lower(trim(snap_->str(a.name)));
        for (uint32_t k = 0; k < a.count; k++) {
            uint32_t t = snap_->artist_track(a.first + k);
            songs_.tracks.push_back(t);
            uint32_t al = snap_->track(t).album;
            if (al < snap_->albums() && std::find(albums_.albums.begin(), albums_.albums.end(), al) == albums_.albums.end())
                albums_.albums.push_back(al);
        }
        key_ = artist_key(*snap_, artist);
    }
    rows_off_ = 0;
    rows_up_ = false;
}

void ArtistPage::open(std::shared_ptr<const Snapshot> s, uint32_t artist, int64_t now)
{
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
    on_rings_ = true;
    ring_ = 0;
    touch_ring_ = -1;
    for (Press& pr : press_)
        pr.reset();
    key_held_ = false;
    touch_down_ = touch_list_ = false;
    dirty_ = true;
}

void ArtistPage::set_library(std::shared_ptr<const Snapshot> s, int64_t now)
{
    uint64_t keys[2] = {panes_[0].focus_key(), panes_[1].focus_key()};
    snap_ = std::move(s);
    uint32_t found = kNone;
    for (uint32_t i = 0; snap_ && i < snap_->artists(); i++)
        if (artist_key(*snap_, i) == key_) {
            found = i;
            break;
        }
    load(found);
    lit_.update(songs_.player, snap_, nullptr);
    for (int i = 0; i < 2; i++)
        panes_[i].reset_model(i ? (const ListModel*)&songs_ : &albums_, now, keys[i]);
    if (pane().model()->count() == 0)
        on_rings_ = true;
    dirty_ = true;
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

void ArtistPage::switch_pivot(int p, int64_t now)
{
    p = std::clamp(p, 0, 1);
    if (p == pivot_)
        return;
    if (!scratch_.px) {
        set_pivot(p);
        fade_.show(now);
        return;
    }
    land();
    pane().reset_presses();
    Canvas sc(scratch_);
    Rect area = content_rect();
    sc.set_clip(area);
    sc.fill(area, tok::color_bg);
    fonts_.begin_frame(-1);
    draw_content(sc, now, false);
    fonts_.begin_frame(kGlyphCap);
    from_pivot_ = pivot_;
    from_thumb_ = thumb(now);
    int dir = p > pivot_ ? 1 : -1;
    tiles_.leave(&panes_[pivot_]);
    pivot_ = p;
    fade_.show(now);
    chrome_.switch_to(p, now);
    motion_.begin(now, dir);
    if (pane().model()->count() == 0)
        on_rings_ = true;
    dirty_ = true;
}

void ArtistPage::land()
{
    motion_.end();
    chrome_.land();
    dirty_ = true;
}

void ArtistPage::draw_motion(Canvas& c, int64_t now)
{
    Rect area = content_rect();
    if (motion_.needs_in(now)) {
        Canvas sc(scratch_);
        sc.set_clip(area);
        sc.fill(area, tok::color_bg);
        bool keep = retry_;
        retry_ = false;
        uint32_t owed = fonts_.owed_epoch();
        fonts_.begin_frame(-1);
        draw_content(sc, now, false);
        fonts_.begin_frame(kGlyphCap);
        if (!retry_ && fonts_.owed_epoch() == owed)
            motion_.set_in_ready();
        retry_ = keep || retry_;
    }
    Rect keep = c.clip();
    c.set_clip(area.intersect(keep));
    c.fill(area, tok::color_bg);
    const ListView& p = panes_[motion_.entering(now) ? pivot_ : from_pivot_];
    if (p.model() && p.model()->count())
        motion_.compose(scratch_, c, area, p.top(), p.pitch(), p.offset(), p.first_visible(), p.last_visible(), now);
    c.set_clip(keep);
}

void ArtistPage::set_pivot(int p)
{
    p = std::clamp(p, 0, 1);
    if (p == pivot_)
        return;
    motion_.end();
    tiles_.leave(&panes_[pivot_]);
    pivot_ = p;
    chrome_.set_active(p);
    if (pane().model()->count() == 0)
        on_rings_ = true;
    dirty_ = true;
}

Rect ArtistPage::content_rect() const { return {0, std_px(tok::detailRowsTop), kPortraitW, px(content_bottom())}; }

void ArtistPage::draw_album_row(Canvas& c, uint32_t album, int top, int row, int64_t now, bool focused, int rank,
                                fx press)
{
    Scope scope(Fit::Std, "artist.albums");
    int side = std_px(tok::tileL), x = px(tok::hubEdge);
    Rect art{x, top, x + side, top + side};
    draw_art_tile(c, tiles_.get_list(album, side, &panes_[0], now, rank), art, 0, tile_zoom(art, press));
    int ring = px(tok::detailRing);
    draw_ring(c, "play", x + side - px(tok::detailRingInset) - ring / 2, top + px(tok::detailRingInset) + ring / 2, ring,
              focused);
    const LibAlbum& a = snap_->album(album);
    TextStyle ts = role::detailTitle.style();
    int tx = px(tok::detailTextX), right = px(canvas_w() - tok::hubEdge);
    std::vector<std::string> lines = wrap_lines(fonts_, ts, snap_->str(a.title), (right - tx) * 64,
                                                (size_t)(tok::detailTitleLines >> kFxBits));
    fx al = on_rings_ ? tok::alpha_high : pane().row_alpha(row, now, tok::alpha_full, tok::alpha_high);
    bool lit = lit_.album(album);
    Rect clip{tx, top, right, top + px(tok::detailRow)};
    for (size_t i = 0; i < lines.size(); i++)
        if (!draw_clipped(c, fonts_, ts, lines[i], tx * 64, top + px(tok::detailTitleDrop + (fx)i * tok::detailTitlePitch),
                          lit ? 256 : alpha256(al), clip, {}, lit ? accent() : kWhite))
            retry_ = true;
    if (a.year) {
        int n = std::max<int>(1, (int)lines.size());
        int base = top + px(tok::detailTitleDrop + (n - 1) * tok::detailTitlePitch + tok::detailSubPitch);
        if (!draw_clipped(c, fonts_, role::detailSub.style(), std::to_string(a.year), tx * 64, base, alpha256(role::detailSub.alpha),
                          {tx, top, right, top + px(tok::detailRow)}))
            retry_ = true;
    }
}

void ArtistPage::draw_content(Canvas& c, int64_t now, bool hide_focus)
{
    ListView& p = pane();
    int n = p.model() ? p.model()->count() : 0;
    if (n == 0)
        return;
    bool bar = !on_rings_ && !hide_focus;
    if (bar && pivot_ == 0) {
        int y = px64((pos64)p.top() + p.bar_top(now) - p.offset());
        fx pitch = to_std(p.pitch());
        Scope scope(Fit::Std, "artist.albums");
        draw_focus_bar(c, y, pitch);
    } else if (bar) {
        draw_focus_bar(c, px64((pos64)p.top() + p.bar_top(now) - p.offset()), p.pitch());
    }
    if (pivot_ == 0 && p.offset() != rows_off_)
        rows_up_ = p.offset() < rows_off_;
    if (pivot_ == 0)
        rows_off_ = p.offset();
    bool down = pivot_ == 0 && !rows_up_ && p.moving();
    int first = p.first_visible(), last = p.last_visible();
    for (int r = first; r <= last; r++) {
        int top = px64((pos64)p.top() + (pos64)r * p.pitch() - p.offset());
        if (pivot_ == 0) {
            draw_album_row(c, albums_.albums[r], top, r, now, bar && r == p.focus_row(), down ? last - r : r - first,
                           p.press_draw(r, 0, now));
        } else {
            Row& row = p.slot(r);
            fx a = on_rings_ ? tok::type_listPrimary_alphaDim
                             : p.row_alpha(r, now, tok::type_listPrimary_alpha, tok::type_listPrimary_alphaDim);
            if (!draw_list_row(c, fonts_, &glyphs_, row, top, a, false, p.press_draw(r, 0, now)))
                retry_ = true;
        }
    }
    if (pivot_ == 0 && p.slow())
        for (int i = 1; i <= kAheadRows; i++) {
            int r = rows_up_ ? first - i : last + i;
            if (r >= 0 && r < n)
                tiles_.ask(albums_.albums[r], std_px(tok::tileL), last - first + i);
        }
    if (pivot_ == 0)
        tiles_.keep(&p, "artist albums", now, p.offset(), !p.moving());
}

void ArtistPage::render(Canvas& c, int64_t now, fx fly, bool hide_focus)
{
    retry_ = false;
    Rect band = fly ? Rect{0, 0, kPortraitW, px(tok::pivotBottom)} : kScreen;
    c.set_clip(band);
    c.fill(band, tok::color_bg);
    if (!chrome_.draw(c, fonts_, fly, now))
        retry_ = true;
    c.set_clip(kScreen);
    bool moving = !fly && (motion_.active(now) || chrome_.moving(now));
    if (!fly) {
        std::string name = snap_ && artist_ < snap_->artists() ? snap_->str(snap_->artist(artist_).name) : "";
        if (!draw_clipped(c, fonts_, role::detailName.style(), name, to64(tok::hubEdge), px(tok::detailNameBaseline),
                          alpha256(role::detailName.alpha), {px(tok::hubEdge), 0, kPortraitW, kPortraitH}))
            retry_ = true;
        {
            Scope scope(Fit::Std, "artist.block");
            draw_rings(c, now, hide_focus);
            for (int64_t at : swap_at_)
                if (now - at < (tok::motion_toggle >> kFxBits))
                    retry_ = true;
            if (!fonts_.draw(c, role::sectionLabel.style(), "in collection", to64(tok::hubEdge), px(tok::detailLabelBaseline),
                             kWhite, alpha256(role::sectionLabel.alpha)))
                retry_ = true;
        }
        Rect area = content_rect();
        c.set_clip(area);
        if (motion_.active(now))
            draw_motion(c, now);
        else
            draw_content(c, now, hide_focus);
        paint_thumb(c, now);
        c.set_clip(kScreen);
        drawn_off_ = pane().offset();
    }
    drawn_at_ = now;
    dirty_ = retry_ || moving;
}

void ArtistPage::draw_rings(Canvas& c, int64_t now, bool hide_focus)
{
    Scope scope(Fit::Std, "artist.block");
    int ring = px(tok::detailRing);
    for (int i = 0; i < 3; i++)
        draw_ring(c, kRingGlyphs[i], px(kRingX[i]) + ring / 2, px(tok::detailRingTop) + ring / 2, ring,
                  on_rings_ && ring_ == i && !hide_focus, now - swap_at_[i], press_[i].draw(now));
}

Rect ArtistPage::draw_press(Canvas& c, int64_t now)
{
    Scope scope(Fit::Std, "artist.block");
    int top = px(tok::detailRingTop);
    Rect area{0, top - 1, kPortraitW, top + px(tok::detailRing) + 1};
    Rect keep = c.clip();
    c.set_clip(area);
    c.fill(area, tok::color_bg);
    draw_rings(c, now, false);
    c.set_clip(keep);
    return area;
}

bool ArtistPage::pressing(int64_t now) const
{
    for (const Press& p : press_)
        if (p.stale(now))
            return true;
    return false;
}

int64_t ArtistPage::press_due(int64_t now) const
{
    int64_t w = DetailPage::press_due(now);
    for (const Press& p : press_) {
        int64_t d = p.due(now);
        if (d >= 0 && (w < 0 || d < w))
            w = d;
    }
    return w;
}

void ArtistPage::key_down(int64_t now)
{
    if (motion_.active(now))
        land();
    key_held_ = true;
    if (on_rings_)
        press_[ring_].down(now);
    else
        DetailPage::key_down(now);
}

void ArtistPage::key_up(int64_t now)
{
    key_held_ = false;
    for (Press& p : press_)
        p.cancel(now);
    DetailPage::key_up(now);
}

DetailPage::Act ArtistPage::activate()
{
    if (on_rings_) {
        swap_at_[ring_] = now_;
        dirty_ = true;
        return ring_ == 0 ? Act::Play : ring_ == 1 ? Act::Add : Act::Shuffle;
    }
    if (pane().model()->count() == 0)
        return Act::None;
    if (pivot_ == 0) {
        target_ = albums_.albums[pane().focus_row()];
        return Act::Open;
    }
    return Act::Play;
}

bool ArtistPage::row_target(Kind& k, uint32_t& index) const
{
    const ListView& p = panes_[pivot_];
    if (on_rings_ || p.model()->count() == 0)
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
    if (!on_rings_ && pivot_ == 1)
        start = (uint32_t)pane().focus_row();
    return !tracks.empty();
}

DetailPage::Act ArtistPage::event(const Event& e, int64_t now)
{
    now_ = now;
    if (motion_.lands(e, now))
        land();
    if (motion_.active(now)) {
        touch_list_ = touch_down_ = false;
        touch_ring_ = -1;
        for (Press& pr : press_)
            pr.reset();
        touch_x_ = touch_y_ = INT32_MIN / 2;
        return Act::None;
    }
    ListView& p = pane();
    int n = p.model()->count();
    switch (e.kind) {
    case Ev::KnobCw:
        if (on_rings_ && ring_ < 2) {
            ring_++;
        } else if (on_rings_ && n > 0) {
            on_rings_ = false;
            p.ensure_visible(now);
            if (key_held_) {
                press_[ring_].cancel(now);
                p.key_down(now);
            }
        } else if (!on_rings_) {
            p.move(1, now);
            return Act::None;
        } else {
            return Act::None;
        }
        dirty_ = true;
        return Act::None;
    case Ev::KnobCcw:
        if (!on_rings_ && p.focus_row() == 0) {
            on_rings_ = true;
            ring_ = 2;
            if (key_held_) {
                p.key_up(now);
                press_[ring_].down(now);
            }
        } else if (!on_rings_) {
            p.move(-1, now);
            return Act::None;
        } else if (ring_ > 0) {
            ring_--;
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
        touch_ring_ = -1;
        fx half = (tok::detailRing + tok::detailRingGap) / 2;
        fx cy = tok::detailRingTop + tok::detailRing / 2, sx = to_std(e.x), sy = to_std(e.y);
        for (int i = 0; i < 3; i++) {
            fx cx = kRingX[i] + tok::detailRing / 2;
            if (sx >= cx - half && sx < cx + half && sy >= cy - half && sy < cy + half)
                touch_ring_ = i;
        }
        if (touch_ring_ >= 0) {
            on_rings_ = true;
            ring_ = touch_ring_;
            press_[ring_].down(now);
            dirty_ = true;
        } else if (touch_list_) {
            int row;
            list_touch(e, now, row);
            if (p.pressed() && on_rings_) {
                on_rings_ = false;
                dirty_ = true;
            }
        }
        return Act::None;
    }
    case Ev::TouchMove:
        if (touch_list_) {
            int row;
            list_touch(e, now, row);
        }
        if (touch_ring_ >= 0 && !touch_tap(touch_x_, touch_y_, e.x, e.y))
            press_[touch_ring_].cancel(now);
        return Act::None;
    case Ev::TouchUp: {
        if (!touch_down_)
            return Act::None;
        touch_down_ = false;
        int ring = touch_ring_;
        touch_ring_ = -1;
        if (ring >= 0 && touch_tap(touch_x_, touch_y_, e.x, e.y))
            press_[ring].tap(now);
        else if (ring >= 0)
            press_[ring].cancel(now);
        if (touch_list_) {
            touch_list_ = false;
            int row;
            list_touch(e, now, row);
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
                switch_pivot(pv, now);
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
    rows_.s = snap_;
    rows_.mode = TrackRows::Mode::Album;
    rows_.tracks.clear();
    if (snap_ && album < snap_->albums()) {
        const LibAlbum& a = snap_->album(album);
        for (uint32_t k = 0; k < a.count; k++)
            rows_.tracks.push_back(snap_->album_track(a.first + k));
        key_ = album_key(*snap_, album);
    }
}

void AlbumPage::open(std::shared_ptr<const Snapshot> s, uint32_t album, const Player* p, int64_t now, uint32_t track)
{
    snap_ = std::move(s);
    rows_.player = p;
    load(album);
    touch_back_ = touch_down_ = touch_list_ = false;
    back_press_.reset();
    list_.reset_model(&rows_, now, 0);
    list_.set_focus(0, 0, now, false);
    list_.scroll().set(0);
    auto at = std::find(rows_.tracks.begin(), rows_.tracks.end(), track);
    if (at != rows_.tracks.end()) {
        list_.set_focus((int)(at - rows_.tracks.begin()), 0, now, false);
        list_.ensure_visible(now);
    }
    dirty_ = true;
}

void AlbumPage::set_library(std::shared_ptr<const Snapshot> s, int64_t now)
{
    uint64_t key = list_.focus_key();
    snap_ = std::move(s);
    uint32_t found = kNone;
    for (uint32_t i = 0; snap_ && i < snap_->albums(); i++)
        if (album_key(*snap_, i) == key_) {
            found = i;
            break;
        }
    load(found);
    list_.reset_model(&rows_, now, key);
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

pos64 AlbumPage::text_rise() const
{
    fx descent = fx_div(fx_int(fonts_.descent(role::npAlbum.std_style().px)), ppu());
    return std::max<pos64>(1, (pos64)kept_u(tok::albumArtTop - tok::npAlbumBaseline) - descent);
}

pos64 AlbumPage::text_x() const
{
    pos64 end = text_rise();
    return (pos64)kept_u(tok::edge) +
           (pos64)kept_u(tok::albumArtX + tok::tileS + tok::tileLGutter - tok::edge) * std::min(dock(), end) / end;
}

int AlbumPage::art_side_px() const { return px64(art_top() + art_side()) - px64(art_top()); }

Rect AlbumPage::content_rect() const
{
    int top = px64(rows_top()), art = std::min(px64(art_top()), art_top_drawn_);
    if (to64((fx)text_x()) != text_drawn_)
        top = std::min(art, std::max(std_px(tok::backRingY + tok::backRing), px(tok::statusTop + tok::statusHeight)));
    else if (art_side_px() != art_drawn_ || px64(art_top()) != art_top_drawn_)
        top = art;
    return {0, top, kPortraitW, px(content_bottom())};
}

void AlbumPage::draw_header(Canvas& c)
{
    int x64 = to64((fx)text_x()), x = px64(text_x());
    text_drawn_ = x64;
    Scope scope(Fit::Std, "album.block");
    if (!snap_ || album_ >= snap_->albums() || c.clip().y0 >= px(tok::npAlbumBaseline) + fonts_.descent(role::npAlbum.style().px))
        return;
    const LibAlbum& a = snap_->album(album_);
    Rect clip{x, 0, px(canvas_w() - tok::edge), kPortraitH};
    if (!draw_clipped(c, fonts_, role::npArtist.style(), snap_->str(a.artist), x64, px(tok::npTextTop),
                      alpha256(role::npArtist.alpha), clip) ||
        !draw_clipped(c, fonts_, role::npAlbum.style(), snap_->str(a.title), x64, px(tok::npAlbumBaseline),
                      alpha256(role::npAlbum.alpha), clip))
        retry_ = true;
}

void AlbumPage::draw_art(Canvas& c)
{
    int side = art_side_px(), ax = std_px(tok::albumArtX), ay = px64(art_top());
    art_drawn_ = side;
    art_top_drawn_ = ay;
    bool ok = snap_ && album_ < snap_->albums();
    int small = std_px(tok::tileS), large = std_px(tok::tileL);
    const Image* img = ok && side <= small ? tiles_.get(album_, small) : nullptr;
    if (img && img->w != small)
        img = nullptr;
    if (!img && ok) {
        img = tiles_.get(album_, large);
        if (img && img->w != large)
            img = nullptr;
    }
    Rect keep = c.clip();
    c.set_clip(Rect{ax, ay, ax + side, ay + side}.intersect(keep));
    if (!img)
        c.fill({ax, ay, ax + side, ay + side}, tok::color_tile);
    else if (img->w == side)
        c.blit(*img, ax, ay);
    else
        c.blit_bilinear(*img, Rect64{ax * 64, ay * 64, (ax + side) * 64, (ay + side) * 64}, 256);
    c.set_clip(keep);
}

void AlbumPage::draw_content(Canvas& c, int64_t now, bool hide_focus)
{
    draw_header(c);
    draw_art(c);
    int n = rows_.count();
    if (n == 0)
        return;
    Rect keep = c.clip();
    c.set_clip(Rect{0, px64(rows_top()), kPortraitW, px(content_bottom())}.intersect(keep));
    if (!hide_focus)
        draw_focus_bar(c, px64((pos64)list_.top() + list_.bar_top(now) - list_.offset()), list_.pitch());
    for (int r = list_.first_visible(); r <= list_.last_visible(); r++) {
        int top = px64((pos64)list_.top() + (pos64)r * list_.pitch() - list_.offset());
        fx a = list_.row_alpha(r, now, tok::type_listPrimary_alpha, tok::type_listPrimary_alphaDim);
        if (!draw_list_row(c, fonts_, &glyphs_, list_.slot(r), top, a, false, list_.press_draw(r, 0, now)))
            retry_ = true;
    }
    c.set_clip(keep);
}

void AlbumPage::render(Canvas& c, int64_t now, fx fly, bool hide_focus)
{
    (void)fly;
    retry_ = false;
    c.set_clip(kScreen);
    c.fill(kScreen, tok::color_bg);
    draw_back_ring(c, glyphs_, hide_focus, back_press_.draw(now));
    const Player* pl = rows_.player;
    ps_drawn_ = !pl || pl->empty() ? PlayState::None : pl->playing() ? PlayState::Playing : PlayState::Paused;
    battery_drawn_ = battery_ ? *battery_ : -1;
    bt_drawn_ = bt_glyph_ && *bt_glyph_;
    wifi_drawn_ = wifi_glyph_ ? *wifi_glyph_ : -1;
    clock_drawn_ = clock_ ? *clock_ : "";
    percent_drawn_ = percent_ && *percent_;
    volume_drawn_ = volume_ ? *volume_ : -1;
    if (!draw_status(c, fonts_, glyphs_, battery_drawn_, ps_drawn_, 256, bt_drawn_, clock_drawn_, percent_drawn_, wifi_drawn_,
                     volume_drawn_))
        retry_ = true;
    draw_content(c, now, hide_focus);
    paint_thumb(c, now);
    c.set_clip(kScreen);
    drawn_off_ = list_.offset();
    drawn_at_ = now;
    dirty_ = retry_;
}

int64_t AlbumPage::press_due(int64_t now) const
{
    int64_t a = back_press_.due(now), b = list_.press_due(now);
    return a < 0 ? b : b < 0 ? a : std::min(a, b);
}

Rect AlbumPage::draw_press(Canvas& c, int64_t now)
{
    Rect area{0, 0, std_px(tok::backRingX + tok::backRing), std_px(tok::backRingY + tok::backRing)};
    Rect keep = c.clip();
    c.set_clip(area);
    c.fill(area, tok::color_bg);
    draw_back_ring(c, glyphs_, false, back_press_.draw(now));
    if (!draw_status(c, fonts_, glyphs_, battery_drawn_, ps_drawn_, 256, bt_drawn_, clock_drawn_, percent_drawn_, wifi_drawn_,
                     volume_drawn_))
        retry_ = true;
    c.set_clip(keep);
    return area;
}

bool AlbumPage::selection(std::vector<uint32_t>& tracks, uint32_t& start) const
{
    tracks = rows_.tracks;
    start = (uint32_t)list_.focus_row();
    return !tracks.empty();
}

DetailPage::Act AlbumPage::event(const Event& e, int64_t now)
{
    switch (e.kind) {
    case Ev::KnobCw:
    case Ev::KnobCcw:
        list_.move(e.kind == Ev::KnobCw ? 1 : -1, now);
        return Act::None;
    case Ev::KnobSelect:
        return rows_.count() ? Act::Play : Act::None;
    case Ev::TouchDown: {
        touch_down_ = true;
        touch_x_ = e.x;
        touch_y_ = e.y;
        touch_back_ = back_ring_hit(e.x, e.y);
        if (touch_back_)
            back_press_.down(now);
        touch_list_ = !touch_back_ && (pos64)e.y >= rows_top();
        if (touch_list_) {
            int row;
            list_touch(e, now, row);
        }
        return Act::None;
    }
    case Ev::TouchMove:
        if (touch_list_) {
            int row;
            list_touch(e, now, row);
        }
        if (touch_back_ && !touch_tap(touch_x_, touch_y_, e.x, e.y))
            back_press_.cancel(now);
        return Act::None;
    case Ev::TouchUp: {
        if (!touch_down_)
            return Act::None;
        touch_down_ = false;
        bool back = touch_back_;
        touch_back_ = false;
        if (back && touch_tap(touch_x_, touch_y_, e.x, e.y))
            back_press_.tap(now);
        else if (back)
            back_press_.cancel(now);
        if (touch_list_) {
            touch_list_ = false;
            int row;
            list_touch(e, now, row);
            return row >= 0 ? Act::Play : Act::None;
        }
        if (back && touch_tap(touch_x_, touch_y_, e.x, e.y) && back_ring_hit(e.x, e.y))
            return Act::Back;
        return Act::None;
    }
    default:
        return Act::None;
    }
}

void QueueRows::fill(int row, Row& out) const
{
    out.kind = Row::Item;
    out.number = std::to_string(row + 1);
    TrackView v = player->info(player->track_at((uint32_t)row));
    if (v.valid) {
        out.primary = v.title;
        out.secondary = v.artist;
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

int QueuePage::swap_ms() { return tok::motion_valueChange >> kFxBits; }

void QueuePage::start()
{
    chrome_.measure(fonts_, "queue", {});
    list_.attach(&rows_, sz().rowHeight, tok::queueRowsTop, content_bottom());
    list_.press_rows = true;
}

std::string QueuePage::count_text() const
{
    uint32_t n = rows_.player ? rows_.player->slots() : 0;
    return std::to_string(n ? rows_.player->slot() + 1 : 0) + " of " + std::to_string(n);
}

void QueuePage::open(std::shared_ptr<const Snapshot> s, const Player* p, int64_t now)
{
    snap_ = s;
    rows_.s = std::move(s);
    rows_.player = p;
    list_.reset_model(&rows_, now, 0);
    if (p && p->slots()) {
        list_.set_focus((int)p->slot(), 0, now, false);
        pos64 want = (pos64)p->slot() * list_.pitch();
        list_.scroll().set(std::min<pos64>(want, list_.scroll().limit()));
    }
    rev_ = p ? p->queue_rev() : 0;
    slot_ = p ? p->slot() : 0;
    slots_ = p ? p->slots() : 0;
    remote_rev_ = p ? p->remote_rev() : 0;
    shown_count_ = count_text();
    count_at_ = -1;
    dirty_ = true;
}

void QueuePage::set_library(std::shared_ptr<const Snapshot> s, int64_t now)
{
    snap_ = s;
    rows_.s = std::move(s);
    list_.reset_model(&rows_, now);
    dirty_ = true;
}

void QueuePage::sync(int64_t now)
{
    const Player* p = rows_.player;
    if (!stale())
        return;
    rev_ = p->queue_rev();
    slot_ = p->slot();
    slots_ = p->slots();
    remote_rev_ = p->remote_rev();
    list_.reset_model(&rows_, now);
    std::string c = count_text();
    if (c != shown_count_ && c != next_count_) {
        next_count_ = c;
        count_at_ = now;
    }
    dirty_ = true;
}

Rect QueuePage::content_rect() const { return {0, px(tok::queueRowsTop), kPortraitW, px(content_bottom())}; }

void QueuePage::draw_content(Canvas& c, int64_t now, bool hide_focus)
{
    c.vgradient(content_rect(), tok::color_bg, accent(), alpha256(tok::pageSurface_alphaTop), 0, 0, kPortraitH);
    int n = rows_.count();
    if (!status_.empty()) {
        draw_card_status(c, (pos64)list_.top());
        return;
    }
    if (n == 0) {
        if (ready_)
            draw_line(c, (pos64)list_.top(), "nothing here");
        return;
    }
    if (!hide_focus)
        draw_focus_bar(c, px64((pos64)list_.top() + list_.bar_top(now) - list_.offset()), list_.pitch());
    for (int r = list_.first_visible(); r <= list_.last_visible(); r++) {
        int top = px64((pos64)list_.top() + (pos64)r * list_.pitch() - list_.offset());
        fx a = list_.row_alpha(r, now, tok::type_listPrimary_alpha, tok::type_listPrimary_alphaDim);
        if (!draw_list_row(c, fonts_, &glyphs_, list_.slot(r), top, a, false, list_.press_draw(r, 0, now)))
            retry_ = true;
    }
}

void QueuePage::draw_count(Canvas& c, int64_t now)
{
    fx a = kOne;
    if (count_at_ >= 0) {
        int64_t e = now - count_at_;
        int d = swap_ms();
        if (e >= d && !next_count_.empty()) {
            shown_count_ = next_count_;
            next_count_.clear();
        }
        if (e < d)
            a = fx_lerp(kOne, tok::motion_valueDip, (fx)(e * kOne / d));
        else if (e < 2 * d)
            a = fx_lerp(tok::motion_valueDip, kOne, (fx)((e - d) * kOne / d));
        else
            count_at_ = -1;
    }
    if (!status_.empty() || (ready_ && rows_.count() == 0))
        return;
    if (!fonts_.draw(c, role::listCount.style(), shown_count_.c_str(), to64(tok::hubEdge), px(tok::queueCountBaseline),
                     kWhite, alpha256(fx_mul(a, role::listCount.alpha))))
        retry_ = true;
}

void QueuePage::render(Canvas& c, int64_t now, fx fly, bool hide_focus)
{
    retry_ = false;
    Rect band = fly ? Rect{0, 0, kPortraitW, px(tok::pivotBottom)} : kScreen;
    c.set_clip(band);
    c.vgradient(band, tok::color_bg, accent(), alpha256(tok::pageSurface_alphaTop), 0, 0, kPortraitH);
    if (!chrome_.draw(c, fonts_, fly, now))
        retry_ = true;
    draw_count(c, now);
    if (!fly) {
        c.set_clip(content_rect());
        draw_content(c, now, hide_focus);
        paint_thumb(c, now);
        c.set_clip(kScreen);
        drawn_off_ = list_.offset();
    }
    c.set_clip(kScreen);
    drawn_at_ = now;
    dirty_ = retry_ || count_at_ >= 0;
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
        touch_down_ = false;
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

}
