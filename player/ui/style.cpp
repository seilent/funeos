#include "style.h"

#include <algorithm>
#include <iterator>

#include "../core/memledger.h"
#include "../gfx/glyph.h"
#include "../gfx/wrap.h"
#include "../lib/library.h"
#include "../lib/thumbs.h"
#include "app.h"
#include "tiles.h"

namespace fd::style {

namespace {

constexpr int kGlyphBox = 32, kGlyphInk = 22;
constexpr fx kGlyphScale = (fx)((int64_t)kOne * kGlyphBox / kGlyphInk);
constexpr const char* kPlayInkCentred = "M 7 5 L 25 16 L 7 27 Z";
constexpr const char* kEllipsis = "\xE2\x80\xA6";
constexpr const char* kBreaks = " -";
constexpr const char* kWideSpace = "\xE3\x80\x80";
struct ScriptRange {
    uint32_t lo, hi;
    uint8_t script;
};
constexpr uint8_t kOther = (uint8_t)Script::Other, kLatin = (uint8_t)Script::Latin, kDigits = UINT8_MAX;
constexpr ScriptRange kFitScripts[] = {{'0', '9', kDigits}, {0xFF10, 0xFF19, kDigits}, {0xFF21, 0xFF3A, kLatin},
                                       {0xFF41, 0xFF5A, kLatin}};
constexpr uint32_t kFollows[] = {0x30FB, 0x30FC, 0xFF70};
constexpr uint32_t kNoLineStart[] = {0xBB, 0x203A, 0xFF9E, 0xFF9F};
constexpr uint32_t kNoLineEnd[] = {0xAB, 0x201A, 0x201E, 0x2039};

template <size_t N>
bool in_set(const uint32_t (&set)[N], uint32_t c)
{
    return std::find(std::begin(set), std::end(set), c) != std::end(set);
}
constexpr int kTimesTop = px_of(tok::rail_homeProgressY) + px_of(tok::rail_homeProgressH) - px_of(tok::rail_homeCoverY);
constexpr int kNpTimesTop = px_of(tok::rail_npProgressY) + px_of(tok::rail_npProgressH) - kNpLinesTop;
constexpr const char* kWordMusic = "Music";
constexpr const char* kWordAlbums = "Albums";
constexpr const char* kWordArtists = "Artists";
constexpr const char* kWordSongs = "Songs";
constexpr const char* kWordGenres = "Genres";
constexpr const char* kWordFolders = "Folders";
constexpr const char* kWordPlaylists = "Playlists";
constexpr const char* kWordBooks = "Audiobooks";
constexpr const char* kMusicRows[] = {kWordAlbums, kWordArtists, kWordSongs, kWordGenres, kWordFolders};
constexpr Screen kMusicScreens[] = {Screen::Albums, Screen::Artists, Screen::Songs, Screen::Genres, Screen::Folders};
static_assert(std::size(kMusicRows) == std::size(kMusicScreens), "a Music row for each list it opens");

uint32_t folder_of(const Folders& f, uint32_t item) { return item < f.count() ? item : 0; }

int entries(const Lib& l, Screen screen, uint32_t item)
{
    const Snapshot* s = l.snap.get();
    if (!s)
        return 0;
    switch (screen) {
    case Screen::Music:
        return (int)std::size(kMusicRows);
    case Screen::Albums:
        return (int)s->music_albums();
    case Screen::Artists:
        return l.artists ? (int)l.artists->rows.size() : (int)s->music_artists();
    case Screen::Songs:
        return (int)s->music_tracks();
    case Screen::Genres:
        return l.genres ? (int)l.genres->rows.size() : 0;
    case Screen::Folders: {
        if (!l.folders || !l.folders->count())
            return 0;
        const FolderDir& d = l.folders->dir(folder_of(*l.folders, item));
        return (int)(d.children + d.own);
    }
    case Screen::Playlists:
        return l.lists ? (int)l.lists->lists.size() : 0;
    case Screen::Audiobooks:
        return (int)(s->albums() - s->music_albums());
    case Screen::Album:
        return item < s->albums() ? (int)s->album(item).count : 0;
    default:
        return 0;
    }
}

bool same_status(const Status& a, const Status& b)
{
    return a.clock == b.clock && a.battery == b.battery && a.percent == b.percent && a.charging == b.charging;
}

bool same_lib(const Lib& a, const Lib& b)
{
    return a.snap == b.snap && a.artists == b.artists && a.folders == b.folders && a.lists == b.lists &&
           a.genres == b.genres;
}

bool same_lines(const Now& a, const Now& b)
{
    return a.valid == b.valid && a.title == b.title && a.artist == b.artist && a.album_title == b.album_title &&
           a.dur_ms == b.dur_ms;
}

Rect extent_rect(uint16_t id)
{
    return id == kStyText2 ? Rect{0, 0, kText2W, kText2H}
           : id == kStyT   ? Rect{0, 0, kPortraitW, kNpSlots * kNpSlotH}
                           : kScreen;
}

}

Style::Style(Fonts& fonts, TileCache& tiles) : fonts_(fonts), tiles_(tiles), roles_(&roles(scheme_)) {}

Style::~Style()
{
    if constexpr (board::kMem.ledger)
        mem::drop(this);
}

void Style::choose(UiStyle s, ColorScheme c)
{
    style_ = s;
    scheme_ = c;
    roles_ = &roles(c);
    if (!on())
        return;
    if (art_.pix.empty()) {
        art_ = Buffer(kArtW, kArtH);
        mark_ = Buffer(kMarkW, kMarkH);
        art_gen_ = 1;
        for (Cell& cl : cells_)
            cl.owed = true;
        art_owed_ = true;
        write_marks();
        if constexpr (board::kMem.ledger) {
            size_t n = (art_.pix.size() + mark_.pix.size()) * sizeof(Pix);
            mem::set(this, mem::Class::Style, n, n);
        }
    }
    stack_.assign(1, Entry{});
    for (uint16_t id = kStyP0; id <= kStyText2; id++)
        if (pl_of(id) >= 0)
            bump(pl_[pl_of(id)], extent_rect(id));
    shown_ = Keys{};
    due_ = true;
}

void Style::prepare(int64_t now)
{
    if (!on())
        return;
    bool moved = false;
    Pl& page = pl_[p_front_];
    Pl& rows = pl_[pl_of((uint16_t)(kStyL0 + l_front_))];
    Pl& hero = pl_[pl_of(kStyText2)];
    Pl& np = pl_[pl_of(kStyT)];
    const Entry& e = stack_.back();
    bool listed = shown_.screen != (int)e.screen || shown_.item != e.item || !same_lib(shown_.lib, lib_);
    if (listed) {
        shown_.screen = (int)e.screen;
        shown_.item = e.item;
        shown_.lib = lib_;
        track_x_ = track_title_x();
        bump(page, kScreen);
        bump(rows, kScreen);
        moved = true;
    }
    uint32_t track = now_.valid ? now_.track : kNone, album = now_.valid ? now_.album : kNone;
    if (track != shown_.track) {
        shown_.track = track;
        bump(rows, kScreen);
        moved = true;
    }
    if (listed || album != shown_.album) {
        shown_.album = album;
        ring_find();
        moved = true;
    }
    if (!same_status(shown_.status, status_)) {
        shown_.status = status_;
        bump(page, {0, 0, px_of(tok::rail_x0), px_of(tok::rail_statusH)});
        moved = true;
    }
    if (shown_.home.music != home_.music || (shown_.home.recent[0] != kNone) != (home_.recent[0] != kNone))
        bump(page, kScreen);
    if (!std::equal(home_.recent, home_.recent + kRecentCells, shown_.home.recent) ||
        shown_.home.music != home_.music) {
        shown_.home = home_;
        moved = true;
    }
    bool lines = !same_lines(shown_.now, now_);
    if (lines || shown_.now.queue[0] != now_.queue[0] || shown_.now.queue[1] != now_.queue[1]) {
        shown_.now = now_;
        if (lines)
            bump(hero, hero_slot(0));
        bump(np, np_slot(0));
        moved = true;
    }
    int64_t at = std::max<int64_t>(0, now_.pos_ms + (now_.playing ? now - now_.at : 0));
    if (now_.dur_ms > 0)
        at = std::min(at, now_.dur_ms);
    int64_t second = now_.valid ? at / 1000 : -1;
    if (second != shown_.second) {
        Rect s = hero_slot(0), t = np_slot(0);
        shown_.second = second;
        bump(hero, {s.x0, s.y0 + kTimesTop, s.x1, s.y1});
        bump(np, {t.x0, t.y0 + kNpTimesTop, t.x1, t.y1});
        moved = true;
    }
    int span = e.screen == Screen::Np ? px_of(tok::rail_contentX1) - px_of(tok::rail_contentX0)
                                      : px_of(tok::rail_contentX1) - px_of(tok::rail_homeTextX);
    int fill = now_.valid && now_.dur_ms > 0 ? (int)((span * at + now_.dur_ms / 2) / now_.dur_ms) : 0;
    if (fill != shown_.fill) {
        shown_.fill = fill;
        moved = true;
    }
    if (shown_.playing != now_.playing) {
        shown_.playing = now_.playing;
        moved = true;
    }
    want(kCellHero, now_.valid ? now_.track : kNone, true);
    if (e.screen == Screen::Np)
        want(kCellNp, now_.valid ? now_.track : kNone, true);
    for (int i = 0; i < kRecentCells; i++)
        want(kCellRecent + i, home_.recent[i], false);
    if (e.screen == Screen::Album)
        want(kCellAlbum, e.item, false);
    if (listed && art_list()) {
        Item it;
        for (int r = 0, n = rows_shown(); r < n; r++)
            if (list_item(r, it))
                want(kCellRow + r % kRowCells, it.album, false);
    }
    moved = write_cells() || moved;
    due_ = due_ || moved;
}

int Style::pl_of(uint16_t id)
{
    if (id >= kStyP0 && id <= kStyT)
        return id - kStyP0;
    return id == kStyText2 ? kPlText2 : -1;
}

void Style::bump(Pl& p, Rect r)
{
    p.log.add(p.ver, p.ver + 1, r);
    p.ver++;
}

bool Style::art_list() const
{
    Screen s = (Screen)shown_.screen;
    return shown_.screen >= 0 && (s == Screen::Albums || s == Screen::Artists || s == Screen::Songs ||
                                  s == Screen::Playlists || s == Screen::Audiobooks);
}

bool Style::text_list() const
{
    Screen s = (Screen)shown_.screen;
    return shown_.screen >= 0 &&
           (s == Screen::Music || s == Screen::Genres || s == Screen::Folders || s == Screen::Album);
}

int Style::row_top(int row) const
{
    if (art_list())
        return px_of(tok::rail_artTop) + row * px_of(tok::rail_artPitch);
    if ((Screen)shown_.screen == Screen::Album)
        return px_of(tok::rail_trackTop) + row * px_of(tok::rail_trackPitch);
    return px_of(tok::rail_textTop) + row * px_of(tok::rail_textPitch);
}

int Style::rows_shown() const
{
    int n = 0, size = list_size();
    while (n < size && row_top(n) < kScreen.y1)
        n++;
    return n;
}

int Style::list_size() const
{
    return art_list() || text_list() ? entries(shown_.lib, (Screen)shown_.screen, shown_.item) : 0;
}

bool Style::list_item(int row, Item& out) const
{
    out = Item{};
    const Lib& l = shown_.lib;
    const Snapshot* s = l.snap.get();
    if (!s || row < 0 || row >= list_size())
        return false;
    uint32_t i = (uint32_t)row;
    auto track_row = [&](uint32_t t, uint32_t no) {
        const LibTrack& tr = s->track(t);
        out.tracked = true;
        out.number = std::to_string(no);
        out.title = s->str(tr.title);
        out.time = format_time(tr.dur_ms);
        out.track = t;
    };
    switch ((Screen)shown_.screen) {
    case Screen::Music:
        out.title = kMusicRows[i];
        if (kMusicScreens[i] != Screen::Folders)
            out.value = std::to_string(entries(l, kMusicScreens[i], kNone));
        break;
    case Screen::Albums: {
        uint32_t a = s->album_order(i);
        out.title = s->str(s->album(a).title);
        out.sub = s->str(s->album(a).artist);
        out.album = a;
        break;
    }
    case Screen::Artists: {
        uint32_t v = l.artists ? l.artists->rows[i] : s->artist_order(i);
        std::vector<uint32_t> albums = artist_albums(*s, l.artists.get(), v);
        out.title = artist_name(*s, v);
        out.sub = count_label((uint32_t)albums.size(), "album", "albums");
        out.album = albums.empty() ? kNone : albums[0];
        break;
    }
    case Screen::Songs: {
        uint32_t t = s->song_order(i);
        const LibTrack& tr = s->track(t);
        out.title = s->str(tr.title);
        out.sub = s->str(tr.artist);
        out.album = tr.album < s->albums() ? tr.album : kNone;
        out.track = t;
        break;
    }
    case Screen::Genres:
        out.title = s->str(l.genres->rows[i].name);
        out.value = std::to_string(l.genres->albums[i].size());
        break;
    case Screen::Folders: {
        const Folders& f = *l.folders;
        uint32_t d = folder_of(f, shown_.item);
        const FolderDir& x = f.dir(d);
        if (i < x.children)
            out.title = f.name(x.child + i);
        else
            track_row(f.own_track(d, i - x.children), i - x.children + 1);
        break;
    }
    case Screen::Playlists: {
        const Playlist& p = l.lists->lists[i];
        uint32_t t = p.tracks.empty() ? kNone : p.tracks[0];
        out.title = p.name;
        out.sub = count_label((uint32_t)p.tracks.size(), "song", "songs");
        out.album = t < s->tracks() && s->track(t).album < s->albums() ? s->track(t).album : kNone;
        break;
    }
    case Screen::Audiobooks: {
        uint32_t a = s->album_order(s->music_albums() + i);
        const LibAlbum& al = s->album(a);
        out.title = s->str(al.title);
        out.sub = al.count ? s->str(s->track(s->album_track(al.first)).artist) : "";
        out.album = a;
        break;
    }
    case Screen::Album: {
        const LibAlbum& al = s->album(shown_.item);
        uint32_t t = s->album_track(al.first + i);
        uint16_t no = s->track(t).track_no;
        track_row(t, no && !s->book_album(shown_.item) ? no : i + 1);
        break;
    }
    default:
        return false;
    }
    return true;
}

bool Style::header(std::string& word, std::string& count) const
{
    const Lib& l = shown_.lib;
    count.clear();
    switch ((Screen)shown_.screen) {
    case Screen::Music:
        word = kWordMusic;
        return true;
    case Screen::Albums:
        word = kWordAlbums;
        break;
    case Screen::Artists:
        word = kWordArtists;
        break;
    case Screen::Songs:
        word = kWordSongs;
        break;
    case Screen::Genres:
        word = kWordGenres;
        break;
    case Screen::Folders: {
        uint32_t d = l.folders && l.folders->count() ? folder_of(*l.folders, shown_.item) : 0;
        word = d ? l.folders->name(d) : kWordFolders;
        break;
    }
    case Screen::Playlists:
        word = kWordPlaylists;
        break;
    case Screen::Audiobooks:
        word = kWordBooks;
        break;
    default:
        return false;
    }
    count = std::to_string(list_size());
    return true;
}

void Style::ring_find()
{
    rings_ = 0;
    Screen s = (Screen)shown_.screen;
    if (shown_.album == kNone || (s != Screen::Albums && s != Screen::Audiobooks))
        return;
    Item it;
    for (int r = 0, n = rows_shown(); r < n; r++) {
        if (!list_item(r, it) || it.album != shown_.album)
            continue;
        int x = px_of(tok::rail_contentX0), y = row_top(r) + px_of(tok::rail_artCoverTop);
        int side = px_of(tok::rail_artCover);
        Rect c{x, y, x + side, y + side};
        ring_box_ = c.grow(px_of(tok::rail_artRing));
        ring_[0] = {ring_box_.x0, ring_box_.y0, ring_box_.x1, c.y0};
        ring_[1] = {ring_box_.x0, c.y1, ring_box_.x1, ring_box_.y1};
        ring_[2] = {ring_box_.x0, c.y0, c.x0, c.y1};
        ring_[3] = {c.x1, c.y0, ring_box_.x1, c.y1};
        rings_ = (int)std::size(ring_);
        return;
    }
}

void Style::write_marks()
{
    Surface s = mark_.surface();
    for (int i = 0; i < kMarks; i++) {
        Coverage cv;
        if (i == kMarkPlay)
            path_coverage(kPlayInkCentred, true, kMarkSide, cv, kGlyphScale);
        else
            glyph_coverage(i == kMarkPrev ? "previous" : i == kMarkNext ? "next" : "pause", kMarkSide, cv, kGlyphScale);
        Rect r = mark_rect(i);
        for (int y = 0; y < cv.h; y++)
            for (int x = 0; x < cv.w; x++)
                s.at(r.x0 + x, r.y0 + y) = LiveF::pack((uint32_t)cv.rot[cv.index(x, y)] << 8);
    }
    mark_gen_++;
}

void Style::want(int cell, uint32_t id, bool track)
{
    Cell& cl = cells_[cell];
    if (cl.id == id && cl.track == track)
        return;
    cl = Cell{id, track, true, false};
    art_owed_ = true;
}

bool Style::write_cells()
{
    if (!art_owed_)
        return false;
    art_owed_ = false;
    Canvas c(art_.surface());
    Rect parts[DamageLog::kParts];
    int n = 0;
    bool wrote = false;
    auto step = [&] {
        art_log_.add(art_gen_, art_gen_ + 1, parts, n);
        art_gen_++;
        n = 0;
        wrote = true;
    };
    for (int i = 0; i < kCells; i++) {
        Cell& cl = cells_[i];
        if (cl.art || (!cl.owed && cl.id == kNone))
            continue;
        int thumb = i < kCellHero                    ? std_px(kNpArt)
                    : i >= kCellRow && i < kCellPick ? std_px(kGridTile)
                                                     : std_px(tok::tileL);
        const Image* img = cl.id == kNone ? nullptr : cl.track ? tiles_.track(cl.id, thumb) : tiles_.get(cl.id, thumb);
        if (!img && !cl.owed)
            continue;
        Rect r = cell_rect(i);
        c.set_clip(r);
        c.fill(r, roles_->card);
        if (img)
            c.blit_bilinear(*img, Rect64{r.x0 * 64, r.y0 * 64, r.x1 * 64, r.y1 * 64}, 256);
        cl.owed = false;
        cl.art = img != nullptr;
        parts[n++] = r;
        if (n == DamageLog::kParts)
            step();
    }
    if (n)
        step();
    return wrote;
}

bool Style::StyleSrc::layer(uint16_t id, LayerRef& r) const
{
    if (!st->on() || (id != kStyArt && id != kStyMark))
        return false;
    bool art = id == kStyArt;
    r.s = art ? st->art_.surface() : st->mark_.surface();
    r.mask = nullptr;
    r.fmt = art ? LayerFmt::Opaque : LayerFmt::Cover;
    r.bind = art ? LayerBind::Live : LayerBind::Still;
    r.gen = art ? st->art_gen_ : st->mark_gen_;
    r.keyed = false;
    return true;
}

bool Style::StyleSrc::extent(uint16_t id, PaintedExt& e) const
{
    if (!st->painted(id))
        return false;
    e.r = extent_rect(id);
    e.version = st->pl_[pl_of(id)].ver;
    e.bind = PaintedBind::Twin;
    e.opaque = id == kStyP0 || id == kStyP1;
    return true;
}

bool Style::StyleSrc::rects(uint16_t id, const Rect*& out, int& n) const
{
    if (id != kStyRing || !st->on() || !st->rings_)
        return false;
    out = st->ring_;
    n = st->rings_;
    return true;
}

bool Style::StyleSrc::damage(uint16_t id, uint32_t v0, uint32_t v1, Rect& r) const
{
    if (id == kStyArt)
        return st->on() && st->art_log_.span(v0, v1, r);
    return st->painted(id) && st->pl_[pl_of(id)].log.span(v0, v1, r);
}

int Style::StyleSrc::damage_bands(uint16_t id, uint32_t v0, uint32_t v1, Rect* out, int cap) const
{
    if (id == kStyArt)
        return st->on() ? st->art_log_.bands(v0, v1, out, cap) : -1;
    return st->painted(id) ? st->pl_[pl_of(id)].log.bands(v0, v1, out, cap) : -1;
}

Painted Style::StyleSrc::content(uint16_t id, uint32_t v, Canvas& c, int ox, int oy, int a) const
{
    if (!st->painted(id) || v != st->pl_[pl_of(id)].ver || a < 256)
        return Painted::Gone;
    Fonts& f = st->fonts_;
    uint32_t epoch = f.owed_epoch(), misses = f.fallback_misses(), deferred = f.deferrals();
    Canvas o = origin_canvas(c, ox, oy);
    if (id == kStyText2)
        st->paint_hero(o);
    else if (id == kStyT)
        st->paint_np(o);
    else if (id == kStyL0 || id == kStyL1)
        st->paint_rows(o);
    else
        st->paint_page(o);
    bool owed = f.owed_epoch() != epoch || f.fallback_misses() != misses || f.deferrals() != deferred;
    return owed ? Painted::Owed : Painted::Done;
}

void Style::fit(const TextStyle& st, const std::string& s, int w64, size_t lines, std::vector<std::string>& out) const
{
    out.clear();
    if (s.empty() || !lines)
        return;
    std::shared_ptr<const TextLayout> l = fonts_.layout(st, s, Dir::Auto);
    std::string probe;
    auto width = [&](size_t b, size_t e) {
        probe.assign(s, b, e - b);
        return fonts_.width64(st, probe.c_str());
    };
    auto step = [&](size_t p, size_t end) { return cluster_next(*l, p, end); };
    std::vector<std::pair<size_t, size_t>> rows;
    wrap_ranges(rows, s, w64, lines + 1, width, step);
    size_t split = 0;
    bool unbroken = s.find_first_of(kBreaks) == std::string::npos && s.find(kWideSpace) == std::string::npos;
    int total = lines >= 2 && rows.size() >= 2 && unbroken ? width(0, s.size()) : 0;
    if (total && total <= 2 * w64) {
        auto script = [](uint32_t c, uint8_t was) {
            if (in_set(kFollows, c))
                return was;
            for (const ScriptRange& r : kFitScripts)
                if (c >= r.lo && c <= r.hi)
                    return r.script;
            return (uint8_t)script_of(c);
        };
        const char* end = s.data() + s.size();
        const char* q = s.data();
        uint32_t prev = utf8_next(q, end);
        uint8_t was = script(prev, kOther);
        size_t half = 0;
        int split_d = 0, half_d = 0;
        for (size_t p = step(0, s.size()); p < s.size(); p = step(p, s.size())) {
            q = s.data() + p;
            uint32_t c = utf8_next(q, end);
            uint8_t k = script(c, was);
            int left = width(0, p), d = std::max(2 * left - total, total - 2 * left);
            if (left <= w64 && width(p, s.size()) <= w64 && !sticks(c) && !in_set(kNoLineStart, c) && !opens(prev) &&
                !in_set(kNoLineEnd, prev)) {
                if (!half || d < half_d) {
                    half = p;
                    half_d = d;
                }
                if (k != was && (!split || d < split_d)) {
                    split = p;
                    split_d = d;
                }
            }
            was = k;
            prev = c;
        }
        split = split ? split : half;
    }
    if (split) {
        rows.assign({{0, split}, {split, s.size()}});
    } else if (rows.size() == 2 && lines >= 2) {
        int lo = w64 / 2, hi = w64;
        std::vector<std::pair<size_t, size_t>> probe_rows;
        while (lo < hi) {
            int mid = (lo + hi) / 2;
            wrap_ranges(probe_rows, s, mid, 3, width, step);
            if (probe_rows.size() <= 2)
                hi = mid;
            else
                lo = mid + 1;
        }
        wrap_ranges(rows, s, hi, 3, width, step);
    }
    if (rows.size() <= lines) {
        for (const std::pair<size_t, size_t>& r : rows)
            out.push_back(s.substr(r.first, r.second - r.first));
        return;
    }
    for (size_t i = 0; i + 1 < lines; i++)
        out.push_back(s.substr(rows[i].first, rows[i].second - rows[i].first));
    size_t b = rows[lines - 1].first, cut = b;
    int room = w64 - fonts_.width64(st, kEllipsis);
    for (size_t p = b; p < s.size();) {
        size_t q = step(p, s.size());
        if (width(b, q) > room)
            break;
        cut = q;
        p = q;
    }
    while (cut > b && s[cut - 1] == ' ')
        cut--;
    out.push_back(s.substr(b, cut - b) + kEllipsis);
}

int Style::draw_line(Canvas& c, const TextStyle& st, const std::string& s, int x, int base, uint32_t rgb,
                     bool right) const
{
    if (s.empty())
        return 0;
    int w64 = fonts_.width64(st, s.c_str());
    fonts_.draw(c, st, s.c_str(), right ? x * 64 - w64 : x * 64, base, rgb, 256);
    return w64;
}

int Style::digit_w64(const TextStyle& st) const
{
    TextStyle t = st;
    t.tabular = true;
    int digit = 0;
    for (char d = '0'; d <= '9'; d++) {
        const char one[2] = {d, 0};
        digit = std::max(digit, fonts_.run(t, one, Dir::Auto).width64);
    }
    return digit;
}

int Style::draw_tabular(Canvas& c, const TextStyle& st, const std::string& s, int x, int base, uint32_t rgb,
                        bool right) const
{
    TextStyle t = st;
    t.tabular = true;
    GlyphRun g = fonts_.run(t, s, Dir::Auto);
    fonts_.draw(c, g, right ? x * 64 - g.width64 : x * 64, base, rgb, 256);
    return g.width64;
}

}
