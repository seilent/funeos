#include "albcol.h"

#include <algorithm>

#include "../core/gesture.h"
#include "../lib/section.h"
#include "accent.h"
#include "size.h"

namespace fd {

namespace {

fx kept_exact(fx v) { return ppu() == tok::u ? v : (fx)(((int64_t)std_to_px(v) * kOne + ppu() - 1) / ppu()); }

}

int AlbumColRows::cols() const
{
    const SectionModel* m = src();
    return m && m->count() > 0 ? std::max(1, m->cells(0)) : 1;
}

int AlbumColRows::count() const
{
    const SectionModel* m = src();
    int n = m ? m->count() : 0;
    return n ? (n - 1) * cols() + m->cells(n - 1) : 0;
}

void AlbumColRows::fill(int row, Row& out) const
{
    if (row < 0 || row >= count())
        return;
    Row grid;
    int n = cols();
    src()->fill(row / n, grid);
    const Cell& cell = grid.cells[row % n];
    out.kind = Row::Item;
    out.primary = cell.title;
    out.secondary = cell.sub;
    out.accent = cell.accent;
    out.ncells = 1;
    out.cells[0] = cell;
}

uint64_t AlbumColRows::key(int row, int) const
{
    int n = cols();
    return src()->key(row / n, row % n);
}

bool AlbumColRows::find(uint64_t k, int& row, int& col) const
{
    const SectionModel* m = src();
    int r = 0, c = 0;
    if (!m || !m->find(k, r, c))
        return false;
    row = r * cols() + c;
    col = 0;
    return true;
}

int AlbumColRows::section(int row) const
{
    int n = cols();
    return src()->section_at(row / n, row % n);
}

int AlbumColRows::row_of(int sec) const
{
    if (!has(sec))
        return -1;
    return src()->row_of(sec) * cols() + src()->col_of(sec);
}

uint32_t AlbumColRows::album(int row) const
{
    const SectionModel* m = src();
    if (!m || row < 0 || row >= count())
        return kNone;
    int n = cols();
    Kind k = Kind::Song;
    uint32_t a = kNone;
    return m->item(row / n, row % n, k, a) && k == Kind::Album ? a : kNone;
}

void AlbumColPage::start()
{
    list_.attach(&rows_, kept_exact(tok::albcolPitch), kept_exact(tok::albcolTop), content_bottom());
    list_.press_rows = true;
    list_.art_rows = true;
}

void AlbumColPage::open(std::shared_ptr<const Snapshot> s, const Hub* hub, int section, int64_t now)
{
    snap_ = std::move(s);
    rows_.hub = hub;
    books_ = hub && hub->set() == HubSet::Books;
    touch_down_ = touch_list_ = false;
    list_.reset_model(&rows_, now, 0);
    list_.set_focus(0, 0, now, false);
    list_.scroll().set(0);
    jump(section, now);
    dirty_ = true;
}

void AlbumColPage::place(int row, int64_t now)
{
    list_.set_focus(row, 0, now, false);
    list_.scroll().set(list_.row_top(row));
    dirty_ = true;
}

void AlbumColPage::jump(int section, int64_t now)
{
    int row = rows_.row_of(section);
    if (row >= 0)
        place(row, now);
}

void AlbumColPage::sections(bool avail[kSectionCount]) const
{
    for (int i = 0; i < kSectionCount; i++)
        avail[i] = rows_.has(i);
}

int AlbumColPage::focus_section() const
{
    if (rows_.count() == 0)
        return -1;
    return rows_.section(list_.focus_row());
}

int AlbumColPage::section_of(int row) const
{
    int sec = row >= 0 && row < rows_.count() ? rows_.section(row) : -1;
    return sec >= 0 && rows_.has(sec) ? sec : -1;
}

void AlbumColPage::move_key(const AlbumMoves& moves)
{
    for (const auto& m : moves)
        if (top_key_ == m.first >> 1)
            top_key_ = m.second >> 1;
}

void AlbumColPage::set_library(std::shared_ptr<const Snapshot> s, int64_t now)
{
    snap_ = std::move(s);
    list_.reset_model(&rows_, now, 0);
    int n = rows_.count();
    if (n == 0) {
        dirty_ = true;
        return;
    }
    int r = 0, c = 0;
    if (top_key_ && rows_.find(top_key_, r, c)) {
        place(r, now);
        return;
    }
    if (top_section_ >= 0)
        for (int d = 0; d < kSectionCount; d++)
            for (int sec : {top_section_ - d, top_section_ + d})
                if (rows_.has(sec)) {
                    jump(sec, now);
                    return;
                }
    place(0, now);
}

void AlbumColPage::release(int64_t now)
{
    snap_.reset();
    rows_.hub = nullptr;
    books_ = false;
    top_key_ = 0;
    top_section_ = -1;
    list_.reset_model(&rows_, now, 0);
}

bool AlbumColPage::selection(std::vector<uint32_t>& tracks, uint32_t& start) const
{
    tracks.clear();
    start = 0;
    uint32_t a = album_at(list_.focus_row());
    if (!snap_ || a >= snap_->albums())
        return false;
    const LibAlbum& al = snap_->album(a);
    for (uint32_t k = 0; k < al.count; k++)
        tracks.push_back(snap_->album_track(al.first + k));
    return !tracks.empty();
}

bool AlbumColPage::row_target(Kind& k, uint32_t& index) const
{
    uint32_t a = album_at(list_.focus_row());
    if (a == kNone)
        return false;
    k = Kind::Album;
    index = a;
    return true;
}

int AlbumColPage::row_top(int row) const
{
    return list_.row_px(row);
}

bool AlbumColPage::art_rect(uint32_t album, Rect& r) const
{
    int first = list_.first_visible(), last = list_.last_visible();
    for (int i = first; i <= last; i++)
        if (album_at(i) == album) {
            int top = row_top(i), side = std_px(tok::tileL);
            r = {0, top, side, top + side};
            return top >= std_px(tok::albcolTop) && r.y1 <= px(content_bottom());
        }
    return false;
}

Rect AlbumColPage::content_rect() const { return {0, std_px(tok::albcolTop), kPortraitW, px(content_bottom())}; }

void AlbumColPage::draw_letter(Canvas& c, const Cell& cell, int top, bool focused, fx frame)
{
    Scope scope(Fit::Std, "albcol");
    int side = px(tok::tileL), tile = px(tok::albcolLetter);
    Rect t{side - tile, top + side - tile, side, top + side};
    int bw = px(focused ? tok::letterTileBorderFocused : tok::letterTileBorder);
    int ba = alpha256(focused ? tok::alpha_full : tok::letterTileBorderAlpha);
    PageInk ink(c, InkRole::Tile, kPgTile, tile_line(t));
    draw_letter_tile(c, t, bw, ba, palette(ui_scheme()).bg, {});
    if (frame > 0)
        glows_.push_back({t, 0, bw, frame, c.clip()});
    TextStyle ls = role::letterGlyph.style();
    int w = fonts_.width64(ls, cell.title.c_str());
    int x64 = (t.x1 - px(tok::letterInsetX)) * 64 - w, base = t.y1 - px(tok::letterInsetBaseline);
    if (!draw_clipped(c, fonts_, ls, cell.title, x64, base, alpha256(role::letterGlyph.alpha), t, {}, kWhite))
        retry_ = true;
}

void AlbumColPage::draw_entry(Canvas& c, const Cell& cell, int top, int row, int64_t now, bool focused, int rank)
{
    Scope scope(Fit::Std, "albcol");
    int side = px(tok::tileL);
    Rect art{0, top, side, top + side};
    CoverTile cover = CoverTile::Wait;
    const Image* img = tiles_.get_list(cell.album, side, &list_, now, rank, &cover);
    if (cell.album != hidden_ && !twin_)
        art_cells_.push_back({art, side, cell.album, {}, !img});
    bool lit = row == list_.ring_row();
    fx frame = lit ? 0 : list_.press_frame(row, 0, now);
    if (cell.album != hidden_) {
        PageInk ink(c, InkRole::Tile, kPgTile, tile_line(art));
        if (!draw_art_tile(c, fonts_, img, cover == CoverTile::None, cell.title, art, 0, role::boxCaptionLib,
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
    int ring = px(tok::albcolRing);
    PageInk play(c, InkRole::Plane, kPgRing, top);
    if (cell.album != hidden_)
        draw_ring(c, "play", side - px(tok::albcolRingInset), top + px(tok::albcolRingDrop), ring, focused,
                  lit ? list_.press_look(row, 0, now) : 0);
    if (!snap_ || cell.album >= snap_->albums())
        return;
    int tx = side + px(tok::albcolTextGap), right = px(canvas_w() - tok::edge);
    Rect clip{tx, top, right, top + side};
    if (clip.intersect(c.clip()).empty())
        return;
    TextStyle ts = role::albcolTitle.style(), as = role::albcolArtist.style(), ks = role::sectionLabel.style();
    int w64 = (right - tx) * 64;
    auto box = [&](const TextStyle& s) { return fonts_.ascent(s.px) + fonts_.descent(s.px); };
    size_t nr = 0;
    auto put = [&](const TextStyle& s, std::string_view text, const std::pair<size_t, size_t>& r, int y) {
        grow_runs(lift_runs_, nr + 1);
        if (lift_ys_.size() <= nr)
            lift_ys_.resize(nr + 1);
        lift_ys_[nr] = y;
        line_run(lift_runs_[nr++], fonts_, s, text, r.first, r.second);
    };
    int base = top + px(tok::albcolTitleTop + fx_mul(tok::capHeight, tok::type_albcolTitle_size));
    for (const auto& r : kept_lines(fonts_, ts, cell.title, w64, (size_t)(tok::albcolTitleLines >> kFxBits)))
        put(ts, cell.title, r, base + px((fx)nr * tok::albcolTitlePitch));
    size_t nl = nr;
    int line = base + px((fx)(std::max<int>(1, (int)nl) - 1) * tok::albcolTitlePitch + tok::albcolArtistPitch);
    for (const auto& r : kept_lines(fonts_, as, cell.sub, w64, (size_t)kRowLines))
        put(as, cell.sub, r, line + (int)(nr - nl) * box(as));
    size_t na = nr;
    const LibAlbum& a = snap_->album(cell.album);
    int tail = tok::albcolTrackTail ? fonts_.descent(ks.px) : 0;
    int step = px(tok::albcolTrackPitch), apart = px(tok::albcolTrackPitch * 4 / 3), bottom = top + side - tail;
    int y = line + std::max(0, (int)(na - nl) - 1) * box(as) + px(tok::albcolTrackDrop);
    bool tall = false;
    for (uint32_t k = 0; k < a.count && y <= bottom; k++) {
        std::string_view name = snap_->str(snap_->track(snap_->album_track(a.first + k)).title);
        const auto& rows = kept_lines(fonts_, ks, name, w64, (size_t)kRowLines);
        bool more = rows.size() > 1;
        if (k)
            y += tall || more ? apart : step;
        int last = y + (more ? (int)rows.size() - 1 : 0) * step;
        if (last > bottom && k)
            break;
        for (size_t i = 0; i < rows.size() && y + (int)i * step <= bottom; i++)
            put(ks, name, rows[i], y + (int)i * step);
        y = last;
        tall = more;
    }
    if (!lift_lines(fonts_, lift_runs_.data(), nr, lift_ys_.data(), tx * 64, clip))
        retry_ = true;
    int ta = alpha256(role::albcolTitle.alpha), aa = alpha256(role::albcolArtist.alpha);
    int ka = alpha256(role::sectionLabel.alpha);
    for (size_t i = 0; i < nr; i++) {
        PageInk ink(c, i < nl ? InkRole::Plane : InkRole::Sub, i < nl ? kPgTitle : kPgSub, top);
        if (!draw_run(c, fonts_, lift_runs_[i], tx * 64, lift_ys_[i], i < nl ? ta : i < na ? aa : ka, clip,
                      cell.accent && i < nl ? accent(ui_scheme()) : kWhite))
            retry_ = true;
    }
}

void AlbumColPage::warm_rows(int r0, int r1, std::vector<WarmText>& out) const
{
    Scope scope(Fit::Std, "albcol");
    fx names = tok::tileL - tok::albcolTitleTop - tok::albcolArtistPitch - tok::albcolTrackDrop;
    uint32_t most = (uint32_t)(names / tok::albcolTrackPitch) + 1;
    for (int r = std::max(r0, 0); r < rows_.count() && r <= r1; r++) {
        Row row;
        rows_.fill(r, row);
        const Cell& cell = row.cells[0];
        if (cell.letter || !snap_ || cell.album >= snap_->albums())
            continue;
        warm_add(out, role::albcolTitle.style(), cell.title);
        warm_add(out, role::albcolArtist.style(), cell.sub);
        if (!cell.title.empty() && tiles_.album_cover(cell.album, px(tok::tileL)) != CoverTile::Ready)
            out.push_back({role::boxCaptionLib.style(), cell.title, 0, Dir::Auto, true});
        const LibAlbum& a = snap_->album(cell.album);
        for (uint32_t k = 0; k < std::min(a.count, most); k++)
            warm_add(out, role::sectionLabel.style(), snap_->str(snap_->track(snap_->album_track(a.first + k)).title));
    }
}

bool AlbumColPage::cell_glow(int row, int col, bool focused, fx level, GlowRec& g)
{
    if (col || row < list_.first_visible() || row > list_.last_visible() || row >= rows_.count())
        return false;
    const Cell& cell = list_.slot(row).cells[0];
    Scope scope(Fit::Std, "albcol");
    int side = px(tok::tileL), top = row_top(row);
    if (cell.letter) {
        int tile = px(tok::albcolLetter);
        g = {Rect{side - tile, top + side - tile, side, top + side}, 0,
             px(focused ? tok::letterTileBorderFocused : tok::letterTileBorder), level, content_rect()};
        return true;
    }
    if (cell.album == hidden_ || row == list_.ring_row())
        return false;
    g = tile_glow(tiles_.peek(cell.album, side), tiles_.album_cover(cell.album, side) == CoverTile::None,
                  Rect{0, top, side, top + side}, level);
    g.clip = content_rect();
    return true;
}

void AlbumColPage::glow_holes(std::vector<Rect>& out)
{
    out.clear();
    Scope scope(Fit::Std, "albcol");
    int side = px(tok::tileL);
    for (int r = list_.first_visible(); r <= list_.last_visible() && r < rows_.count(); r++) {
        const Cell& cell = list_.slot(r).cells[0];
        if (!cell.letter && cell.album != hidden_ && tiles_.peek(cell.album, side))
            out.push_back(Rect{0, row_top(r), side, row_top(r) + side});
    }
}

RingAt AlbumColPage::ring_at(int row, bool focused)
{
    Scope scope(Fit::Std, "albcol");
    RingAt at;
    int side = px(tok::tileL), top = row_top(row);
    at.d = px(tok::albcolRing);
    at.cx = side - px(tok::albcolRingInset);
    at.cy = top + px(tok::albcolRingDrop);
    at.stroke = px(focused ? tok::ringStrokeFocused : tok::ringStrokeIdle);
    at.clip = content_rect();
    return at;
}

Rect AlbumColPage::focus_box(int row)
{
    if (row < 0 || row >= rows_.count())
        return {};
    const Cell& cell = list_.slot(row).cells[0];
    Scope scope(Fit::Std, "albcol");
    int side = px(tok::tileL), top = row_top(row);
    if (cell.letter) {
        int tile = px(tok::albcolLetter);
        return Rect{side - tile, top + side - tile, side, top + side};
    }
    RingAt at = ring_at(row, true);
    int h = at.d / 2 + px(tok::ringStrokeFocused) + 1;
    return Rect{at.cx - h, at.cy - h, at.cx + h + 1, at.cy + h + 1}.intersect(content_rect());
}

void AlbumColPage::draw_content(Canvas& c, int64_t now, bool hide_focus, bool)
{
    if (!twin_)
        art_cells_.clear();
    ListView& p = list_;
    int n = rows_.count();
    if (n == 0)
        return;
    int first = p.first_visible(), last = p.last_visible();
    if (!p.painting()) {
        top_key_ = rows_.key(first, 0);
        top_section_ = rows_.section(first);
    }
    AskRows asks = p.asks(false, false, kAheadRows, tiles_.ask_rows(std_px(tok::tileL), 1));
    glows_.clear();
    glow_holes_.clear();
    for (int r = first; r <= last; r++) {
        const Row& row = p.slot(r);
        const Cell& cell = row.cells[0];
        bool focused = !hide_focus && r == p.focus_row();
        if (cell.letter)
            draw_letter(c, cell, row_top(r), focused, p.press_frame(r, 0, now));
        else
            draw_entry(c, cell, row_top(r), r, now, focused, asks.rank_of(r));
    }
    draw_press_glows(c, glows_, glow_holes_);
    tile_tail(asks, now);
}

void AlbumColPage::tile_tail(const AskRows& asks, int64_t now)
{
    for (int i = 0; i < asks.n; i++) {
        uint32_t a = album_at(asks.row[i]);
        if (a != kNone)
            tiles_.ask(a, std_px(tok::tileL), asks.rank[i]);
    }
    list_.log_fling("albcol");
    tiles_.keep(&list_, "albcol", now, list_.offset(), !list_.moving());
}

void AlbumColPage::list_live(int64_t now)
{
    art_cells_.clear();
    if (rows_.count() == 0)
        return;
    int first = list_.first_visible(), last = list_.last_visible();
    top_key_ = rows_.key(first, 0);
    top_section_ = rows_.section(first);
    AskRows asks = list_.asks(false, false, kAheadRows, tiles_.ask_rows(std_px(tok::tileL), 1));
    for (int r = first; r <= last; r++) {
        const Cell& cell = list_.slot(r).cells[0];
        if (cell.letter)
            continue;
        int top = row_top(r);
        Scope scope(Fit::Std, "albcol");
        int side = px(tok::tileL);
        tiles_.get_list(cell.album, side, &list_, now, asks.rank_of(r));
        if (cell.album != hidden_)
            art_cells_.push_back({Rect{0, top, side, top + side}, side, cell.album, {}});
    }
    tile_tail(asks, now);
}

void AlbumColPage::render(Canvas& c, int64_t now, bool bare, bool hide_focus, bool covered)
{
    retry_ = false;
    c.set_clip(kScreen);
    c.ground(kScreen, flat_ground(c, ui_scheme()));
    if (!bare && !draw_album_header(c, fonts_, word()))
        retry_ = true;
    c.set_clip(content_rect());
    draw_content(c, now, hide_focus, covered);
    c.set_clip(kScreen);
    paint_thumb(c, now);
    c.set_clip(kScreen);
    drawn_off_ = list_.offset();
    drawn_at_ = now;
    dirty_ = retry_;
}

DetailPage::Act AlbumColPage::activate(int row)
{
    if (row < 0 || row >= rows_.count())
        return Act::None;
    if (list_.slot(row).cells[0].letter)
        return Act::Jump;
    uint32_t a = album_at(row);
    if (a == kNone)
        return Act::None;
    target_ = a;
    return Act::Open;
}

void AlbumColPage::ring_spot(int& x, int& y, int& r) const
{
    int ring = std_px(tok::albcolRing);
    x = std_px(tok::tileL) - std_px(tok::albcolRingInset);
    y = std_px(tok::albcolRingDrop);
    r = ring / 2 + std_px((tok::rowPlayRing - tok::rowRing) / 2);
}

DetailPage::Act AlbumColPage::event(const Event& e, int64_t now)
{
    switch (e.kind) {
    case Ev::KnobCw:
    case Ev::KnobCcw:
        list_.move(e.kind == Ev::KnobCw ? 1 : -1, now);
        return Act::None;
    case Ev::KnobSelect:
        return activate(list_.focus_row());
    case Ev::TouchDown: {
        touch_down_ = true;
        touch_x_ = e.x;
        touch_y_ = e.y;
        touch_list_ = e.y >= list_.top();
        if (touch_list_) {
            int row;
            ring_spot(list_.ring_x, list_.ring_y, list_.ring_r);
            list_touch(e, now, row);
        }
        return Act::None;
    }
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
            if (row < 0)
                return Act::None;
            list_.set_focus(row, 0, now, false);
            if (row == list_.ring_row() && !list_.slot(row).cells[0].letter && album_at(row) != kNone) {
                target_ = album_at(row);
                return Act::PlayAlbum;
            }
            return activate(row);
        }
        if (touch_tap(touch_x_, touch_y_, e.x, e.y) && header_hit(touch_x_, touch_y_))
            return Act::Back;
        return Act::None;
    }
    default:
        return Act::None;
    }
}

}
