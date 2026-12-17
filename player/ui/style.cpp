#include "style.h"

#include <algorithm>
#include <iterator>

#include "../core/gesture.h"
#include "../core/log.h"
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
constexpr Screen kHomeScreens[] = {Screen::Music, Screen::Playlists, Screen::Audiobooks};
constexpr PageId kSharedPages[] = {PageId::Bt, PageId::CompanionPair, PageId::Wifi, PageId::SvcLogin, PageId::UsbDac,
                                   PageId::Web, PageId::Settings, PageId::Service, PageId::SvcArtist, PageId::SvcAlbum};

uint32_t folder_of(const Folders& f, uint32_t item) { return item < f.count() ? item : 0; }

uint32_t list_album(const Snapshot& s, const Playlist& p)
{
    uint32_t t = p.tracks.empty() ? kNone : p.tracks[0];
    return t < s.tracks() && s.track(t).album < s.albums() ? s.track(t).album : kNone;
}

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
    case Screen::GenreAlbums:
        return l.genres && item < l.genres->rows.size() ? (int)l.genres->albums[item].size() : 0;
    case Screen::Playlist:
        return l.lists && item < l.lists->lists.size() ? (int)l.lists->lists[item].tracks.size() : 0;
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

bool same_card(const Card& a, const Card& b)
{
    return a.picture == b.picture && a.text == b.text && a.subtext == b.subtext;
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
    stack_.assign(1, Entry{});
    shown_ = Keys{};
    sides_[0] = sides_[1] = Side{};
    down_ = false;
    if (!on()) {
        scheme_ = c;
        roles_ = &roles(c);
        if (art_.pix.empty())
            return;
        art_ = Buffer(0, 0);
        mark_ = Buffer(0, 0);
        for (Cell& cl : cells_)
            cl = Cell{};
        if constexpr (board::kMem.ledger)
            mem::set(this, mem::Class::Style, 0, 0);
        return;
    }
    if (art_.pix.empty()) {
        art_ = Buffer(kArtW, kArtH);
        mark_ = Buffer(kMarkW, kMarkH);
        art_gen_++;
        write_marks();
        if constexpr (board::kMem.ledger) {
            size_t n = (art_.pix.size() + mark_.pix.size()) * sizeof(Pix);
            mem::set(this, mem::Class::Style, n, n);
        }
    }
    set_scheme(c);
}

void Style::set_scheme(ColorScheme c)
{
    scheme_ = c;
    roles_ = &roles(c);
    for (Cell& cl : cells_)
        cl.owed = true;
    art_owed_ = true;
    for (uint16_t id = kStyP0; id <= kStyText2; id++)
        if (pl_of(id) >= 0)
            bump(pl_[pl_of(id)], extent_rect(id));
}

void Style::prepare(int64_t now)
{
    if (!on())
        return;
    if (move_.kind != Kind::None && move_.at >= 0 && now >= move_.end)
        land();
    Side& sd = sides_[front_];
    Pl& page = pl_[front_];
    Pl& rows = pl_[pl_of((uint16_t)(kStyL0 + front_))];
    Pl& hero = pl_[pl_of(kStyText2)];
    Pl& np = pl_[pl_of(kStyT)];
    if (!same_lib(found_, lib_)) {
        found_ = lib_;
        refind();
    }
    const Entry& e = stack_.back();
    bool hold = e.screen == Screen::Playlist && !lib_.lists && sd.screen == (int)e.screen && sd.item == e.item;
    Lib held;
    if (hold) {
        held = lib_;
        held.lists = sd.lib.lists;
    }
    const Lib& lib = hold ? held : lib_;
    bool listed = sd.screen != (int)e.screen || sd.item != e.item || !same_lib(sd.lib, lib);
    if (listed) {
        sd.screen = (int)e.screen;
        sd.item = e.item;
        sd.lib = lib;
        sd.artist_albums.clear();
        if (e.screen == Screen::ArtistAlbums && lib_.snap && artist_row(*lib_.snap, lib_.artists.get(), e.item))
            sd.artist_albums = artist_albums(*lib_.snap, lib_.artists.get(), e.item);
        sd.track_x = track_title_x(sd);
        bump(page, kScreen);
        bump(rows, kScreen);
    }
    uint32_t track = now_.valid ? now_.track : kNone, album = now_.valid ? now_.album : kNone;
    if (track != shown_.track) {
        shown_.track = track;
        bump(rows, kScreen);
    }
    if (listed || album != shown_.album) {
        shown_.album = album;
        int was = sd.rings;
        Rect box = sd.ring_box;
        ring_find(sd);
        if (sd.rings != was || (sd.rings && !same_rect(sd.ring_box, box)))
            seq_++;
    }
    if (!same_status(shown_.status, status_)) {
        shown_.status = status_;
        bump(page, {0, 0, px_of(tok::rail_x0), px_of(tok::rail_statusH)});
    }
    if (shown_.home.music != home_.music || (shown_.home.recent[0] != kNone) != (home_.recent[0] != kNone))
        bump(page, kScreen);
    shown_.home = home_;
    bool lines = !same_lines(shown_.now, now_);
    bool name = shown_.now.phone != now_.phone || shown_.now.phone_key != now_.phone_key ||
                shown_.now.phone_name != now_.phone_name;
    if (lines || name || shown_.now.queue[0] != now_.queue[0] || shown_.now.queue[1] != now_.queue[1]) {
        shown_.now = now_;
        if (lines)
            bump(hero, hero_slot(0));
        if (name)
            bump(rows, text_slot(0));
        bump(np, np_slot(0));
    }
    if (!same_card(shown_.card, card_)) {
        if (shown_.card.picture != card_.picture) {
            for (int i : {kCellNp, kCellHero})
                if (cells_[i].card)
                    cells_[i] = Cell{};
            tiles_.cover_unfail();
        }
        shown_.card = card_;
        if (!now_.valid) {
            bump(hero, hero_slot(0));
            bump(np, np_slot(0));
        }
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
    }
    int span = e.screen == Screen::Np ? px_of(tok::rail_contentX1) - px_of(tok::rail_contentX0)
                                      : px_of(tok::rail_contentX1) - px_of(tok::rail_homeTextX);
    int fill = now_.valid && now_.dur_ms > 0 ? (int)((span * at + now_.dur_ms / 2) / now_.dur_ms) : 0;
    if (fill != shown_.fill || now_.playing != shown_.playing)
        seq_++;
    shown_.fill = fill;
    shown_.playing = now_.playing;
    for (uint16_t id = kStyP0; id <= kStyText2; id++) {
        int i = pl_of(id);
        if (i < 0)
            continue;
        Pl& p = pl_[i];
        for (uint32_t v = p.ver; v > p.whole; v--)
            if (whole_(id, v)) {
                p.whole = v;
                break;
            }
    }
    bool card = !now_.valid && !card_.picture.empty();
    if (now_.phone) {
        want(kCellHero, kNone, false, now_.phone_key);
    } else if (card && e.screen == Screen::Home) {
        if (!cells_[kCellHero].card)
            tiles_.cover_unfail();
        want_card(kCellHero);
    } else {
        want(kCellHero, now_.valid ? now_.track : kNone, true);
    }
    if (e.screen == Screen::Np) {
        uint32_t ids[kNpCells] = {now_.track, now_.next, now_.prev};
        for (int i = 0; i < kNpCells; i++)
            if (i == 0 && now_.phone)
                want(kCellNp, kNone, false, now_.phone_key);
            else if (i == 0 && card)
                want_card(kCellNp);
            else
                want(kCellNp + i, now_.valid ? ids[i] : kNone, true);
    }
    for (int i = 0; i < kRecentCells; i++)
        want(kCellRecent + i, home_.recent[i], false);
    if (e.screen == Screen::Album)
        want(kCellAlbum, e.item, false);
    else if (e.screen == Screen::Playlist)
        want(kCellAlbum,
             lib.snap && lib.lists && e.item < lib.lists->lists.size()
                 ? list_album(*lib.snap, lib.lists->lists[e.item])
                 : kNone,
             false);
    if (listed && art_list(sd)) {
        Item it;
        for (int r = 0, n = rows_shown(sd); r < n; r++)
            if (list_item(sd, r, it))
                want(kCellRow + r % kRowCells, it.album, false);
    }
    write_cells();
    int ask = e.screen == Screen::Np ? kCellNp : kCellHero;
    if (cells_[ask].card) {
        Cell& c = cells_[ask];
        bool lost = c.lost;
        if (!c.full && tiles_.card_ask(card_.picture, ask == kCellNp ? kNpSide : kHeroSide)) {
            c.lost = tiles_.card_lost();
            c.failed = c.lost && !tiles_.cover_held();
        } else {
            tiles_.cover_drop();
        }
        if (c.lost != lost)
            seq_++;
        return;
    }
    for (; ask < kCellHero; ask++) {
        Cell& c = cells_[ask];
        if (c.id == kNone || c.full || c.failed || c.bare)
            continue;
        if (tiles_.cover_ask(c.id, kNpSide))
            break;
        c.bare = true;
    }
    if (ask < kCellHero) {
        bool lost = cells_[ask].lost;
        cells_[ask].lost = tiles_.cover_lost(cells_[ask].id);
        cells_[ask].failed = cells_[ask].lost && !tiles_.cover_held();
        if (cells_[ask].lost != lost)
            seq_++;
    } else {
        tiles_.cover_drop();
    }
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
    seq_++;
}

void Style::land()
{
    if (move_.kind == Kind::None)
        return;
    move_ = PageMove{};
    landed_ = true;
    seq_++;
}

int Style::depth_of(PageId id) const
{
    int i = 0;
    while (i < depth() && !(stack_[(size_t)i].shared && stack_[(size_t)i].page == id))
        i++;
    return i;
}

std::vector<PageId> Style::drop_from(size_t at)
{
    std::vector<PageId> out;
    for (size_t i = at; i < stack_.size(); i++)
        if (stack_[i].shared)
            out.push_back(stack_[i].page);
    stack_.erase(stack_.begin() + (long)at, stack_.end());
    return out;
}

std::vector<PageId> Style::remove(PageId id)
{
    size_t at = (size_t)depth_of(id);
    if (at == stack_.size())
        return {};
    stack_.erase(stack_.begin() + (long)at);
    return {id};
}

void Style::push_shared(PageId id)
{
    if (std::find(std::begin(kSharedPages), std::end(kSharedPages), id) == std::end(kSharedPages)) {
        log_info("funeos: style push %d is no shared page\n", (int)id);
        return;
    }
    if (!holds(id))
        stack_.push_back({Screen::Shared, kNone, 0, id, true});
}

uint32_t Style::artist_at(uint32_t row) const
{
    const Snapshot* s = lib_.snap.get();
    if (!s || (int)row >= entries(lib_, Screen::Artists, kNone))
        return kNone;
    return lib_.artists ? lib_.artists->rows[row] : s->artist_order(row);
}

uint64_t Style::key_of(Screen s, uint32_t item) const
{
    const Snapshot* sn = lib_.snap.get();
    if (!sn)
        return 0;
    switch (s) {
    case Screen::Album:
        return item < sn->albums() ? album_key(*sn, item) : 0;
    case Screen::ArtistAlbums:
        return artist_row(*sn, lib_.artists.get(), item) ? artist_key(*sn, item) : 0;
    case Screen::GenreAlbums:
        return lib_.genres && item < lib_.genres->rows.size() ? hash64(sn->str(lib_.genres->rows[item].name)) : 0;
    case Screen::Playlist:
        return lib_.lists && item < lib_.lists->lists.size() ? hash64(lib_.lists->lists[item].source) : 0;
    default:
        return 0;
    }
}

uint32_t Style::item_of(Screen s, uint64_t key) const
{
    const Snapshot* sn = lib_.snap.get();
    switch (s) {
    case Screen::Album:
        for (uint32_t i = 0; i < sn->albums(); i++)
            if (album_key(*sn, i) == key)
                return i;
        return kNone;
    case Screen::ArtistAlbums:
        return artist_of_key(*sn, lib_.artists.get(), key);
    case Screen::GenreAlbums:
        for (size_t i = 0; i < lib_.genres->rows.size(); i++)
            if (hash64(sn->str(lib_.genres->rows[i].name)) == key)
                return (uint32_t)i;
        return kNone;
    case Screen::Playlist:
        for (size_t i = 0; i < lib_.lists->lists.size(); i++)
            if (hash64(lib_.lists->lists[i].source) == key)
                return (uint32_t)i;
        return kNone;
    default:
        return kNone;
    }
}

void Style::refind()
{
    for (size_t i = 1; i < stack_.size();) {
        Entry& e = stack_[i];
        bool source = lib_.snap && (e.screen != Screen::GenreAlbums || lib_.genres) &&
                      (e.screen != Screen::Playlist || lib_.lists) &&
                      (e.screen != Screen::ArtistAlbums || lib_.artists ||
                       e.key != artist_key(*lib_.snap, kVariousRow));
        if (!e.key || !source) {
            i++;
            continue;
        }
        uint32_t at = item_of(e.screen, e.key);
        if (at == kNone) {
            stack_.erase(stack_.begin() + (long)i);
            continue;
        }
        e.item = at;
        i++;
    }
}

bool Style::list() const
{
    Screen s = stack_.back().screen;
    return s == Screen::Music || s == Screen::Albums || s == Screen::Artists || s == Screen::Songs ||
           s == Screen::Genres || s == Screen::Folders || s == Screen::Playlists || s == Screen::Audiobooks ||
           s == Screen::ArtistAlbums || s == Screen::GenreAlbums;
}

bool Style::art_list(const Side& sd) const
{
    Screen s = (Screen)sd.screen;
    return sd.screen >= 0 && (s == Screen::Albums || s == Screen::Artists || s == Screen::Songs ||
                              s == Screen::Playlists || s == Screen::Audiobooks || s == Screen::ArtistAlbums ||
                              s == Screen::GenreAlbums);
}

bool Style::text_list(const Side& sd) const
{
    Screen s = (Screen)sd.screen;
    return sd.screen >= 0 && (s == Screen::Music || s == Screen::Genres || s == Screen::Folders ||
                              s == Screen::Album || s == Screen::Playlist);
}

int Style::row_top(const Side& sd, int row) const
{
    if (art_list(sd))
        return px_of(tok::rail_artTop) + row * px_of(tok::rail_artPitch);
    if ((Screen)sd.screen == Screen::Album || (Screen)sd.screen == Screen::Playlist)
        return px_of(tok::rail_trackTop) + row * px_of(tok::rail_trackPitch);
    return px_of(tok::rail_textTop) + row * px_of(tok::rail_textPitch);
}

int Style::rows_shown(const Side& sd) const
{
    int n = 0, size = list_size(sd);
    while (n < size && row_top(sd, n) < kScreen.y1)
        n++;
    return n;
}

int Style::list_size(const Side& sd) const
{
    if ((Screen)sd.screen == Screen::ArtistAlbums)
        return (int)sd.artist_albums.size();
    return art_list(sd) || text_list(sd) ? entries(sd.lib, (Screen)sd.screen, sd.item) : 0;
}

std::string Style::album_info(const LibAlbum& al)
{
    std::string info = count_label(al.count, "song", "songs");
    return al.year ? std::to_string(al.year) + ", " + info : info;
}

bool Style::list_item(const Side& sd, int row, Item& out) const
{
    out = Item{};
    const Lib& l = sd.lib;
    const Snapshot* s = l.snap.get();
    if (!s || row < 0 || row >= list_size(sd))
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
    switch ((Screen)sd.screen) {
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
        uint32_t d = folder_of(f, sd.item);
        const FolderDir& x = f.dir(d);
        if (i < x.children)
            out.title = f.name(x.child + i);
        else
            track_row(f.own_track(d, i - x.children), i - x.children + 1);
        break;
    }
    case Screen::Playlists: {
        const Playlist& p = l.lists->lists[i];
        out.title = p.name;
        out.sub = count_label((uint32_t)p.tracks.size(), "song", "songs");
        out.album = list_album(*s, p);
        break;
    }
    case Screen::ArtistAlbums:
    case Screen::GenreAlbums: {
        bool artist = (Screen)sd.screen == Screen::ArtistAlbums;
        uint32_t a = artist ? sd.artist_albums[i] : l.genres->albums[sd.item][i];
        const LibAlbum& al = s->album(a);
        out.title = s->str(al.title);
        out.sub = artist ? album_info(al) : s->str(al.artist);
        out.album = a;
        break;
    }
    case Screen::Playlist: {
        uint32_t t = l.lists->lists[sd.item].tracks[i];
        if (t >= s->tracks())
            return false;
        track_row(t, i + 1);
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
        const LibAlbum& al = s->album(sd.item);
        uint32_t t = s->album_track(al.first + i);
        uint16_t no = s->track(t).track_no;
        track_row(t, no && !s->book_album(sd.item) ? no : i + 1);
        break;
    }
    default:
        return false;
    }
    return true;
}

bool Style::header(const Side& sd, std::string& word, std::string& count) const
{
    const Lib& l = sd.lib;
    count.clear();
    switch ((Screen)sd.screen) {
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
        uint32_t d = l.folders && l.folders->count() ? folder_of(*l.folders, sd.item) : 0;
        word = d ? l.folders->name(d) : kWordFolders;
        break;
    }
    case Screen::Playlists:
        word = kWordPlaylists;
        break;
    case Screen::Audiobooks:
        word = kWordBooks;
        break;
    case Screen::ArtistAlbums:
        if (!l.snap || !artist_row(*l.snap, l.artists.get(), sd.item))
            return false;
        word = artist_name(*l.snap, sd.item);
        break;
    case Screen::GenreAlbums:
        if (!l.snap || !l.genres || sd.item >= l.genres->rows.size())
            return false;
        word = l.snap->str(l.genres->rows[sd.item].name);
        break;
    default:
        return false;
    }
    count = std::to_string(list_size(sd));
    return true;
}

void Style::ring_find(Side& sd)
{
    sd.rings = 0;
    Screen s = (Screen)sd.screen;
    if (shown_.album == kNone || (s != Screen::Albums && s != Screen::Audiobooks && s != Screen::ArtistAlbums &&
                                  s != Screen::GenreAlbums))
        return;
    Item it;
    for (int r = 0, n = rows_shown(sd); r < n; r++) {
        if (!list_item(sd, r, it) || it.album != shown_.album)
            continue;
        int x = px_of(tok::rail_contentX0), y = row_top(sd, r) + px_of(tok::rail_artCoverTop);
        int side = px_of(tok::rail_artCover);
        Rect c{x, y, x + side, y + side};
        sd.ring_box = c.grow(px_of(tok::rail_artRing));
        sd.ring[0] = {sd.ring_box.x0, sd.ring_box.y0, sd.ring_box.x1, c.y0};
        sd.ring[1] = {sd.ring_box.x0, c.y1, sd.ring_box.x1, sd.ring_box.y1};
        sd.ring[2] = {sd.ring_box.x0, c.y0, c.x0, c.y1};
        sd.ring[3] = {c.x1, c.y0, sd.ring_box.x1, c.y1};
        sd.rings = (int)std::size(sd.ring);
        return;
    }
}

Act Style::event(const Event& e)
{
    if (e.kind == Ev::TouchDown) {
        down_ = true;
        down_x_ = e.x;
        down_y_ = e.y;
        return Act::None;
    }
    if (e.kind != Ev::TouchUp)
        return Act::None;
    bool tap = down_ && touch_tap(down_x_, down_y_, e.x, e.y);
    down_ = false;
    if (!tap)
        return Act::None;
    Event p = std_event(e);
    Target t = hit(p.px_x >> kFxBits, p.px_y >> kFxBits);
    const Side& sd = sides_[front_];
    Screen s = (Screen)sd.screen;
    switch (t.hit) {
    case Hit::Hero:
        go(Screen::Np, kNone);
        return Act::None;
    case Hit::Item:
        if (t.n < (int)std::size(kHomeScreens))
            go(kHomeScreens[t.n], kNone);
        return Act::None;
    case Hit::Recent:
        go(Screen::Album, shown_.home.recent[t.n]);
        return Act::None;
    case Hit::Header:
        back();
        return Act::None;
    case Hit::Row:
        break;
    default:
        return Act::None;
    }
    Item it;
    if (!list_item(sd, t.n, it))
        return Act::None;
    switch (s) {
    case Screen::Music:
        go(kMusicScreens[t.n], kNone);
        return Act::None;
    case Screen::Albums:
    case Screen::Audiobooks:
    case Screen::ArtistAlbums:
    case Screen::GenreAlbums:
        if (it.album != kNone)
            go(Screen::Album, it.album);
        return Act::None;
    case Screen::Artists:
        go(Screen::ArtistAlbums, artist_at((uint32_t)t.n));
        return Act::None;
    case Screen::Genres:
        go(Screen::GenreAlbums, (uint32_t)t.n);
        return Act::None;
    case Screen::Playlists:
        go(Screen::Playlist, (uint32_t)t.n);
        return Act::None;
    case Screen::Folders:
        if (!it.tracked) {
            const Folders& f = *sd.lib.folders;
            go(Screen::Folders, f.dir(folder_of(f, sd.item)).child + (uint32_t)t.n);
            return Act::None;
        }
        break;
    case Screen::Album:
    case Screen::Playlist:
    case Screen::Songs:
        break;
    default:
        return Act::None;
    }
    play_ask_ = {s, sd.item, (uint32_t)t.n};
    return Act::Play;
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
    seq_++;
}

void Style::want(int cell, uint32_t id, bool track, uint64_t key)
{
    Cell& cl = cells_[cell];
    if (cl.id == id && cl.track == track && cl.key == key && !cl.card)
        return;
    cl = Cell{id, key, track, true, false};
    art_owed_ = true;
}

void Style::want_card(int cell)
{
    Cell& cl = cells_[cell];
    if (cl.card)
        return;
    cl = Cell{};
    cl.owed = cl.card = true;
    art_owed_ = true;
}

void Style::write_cells()
{
    if (!art_owed_)
        return;
    art_owed_ = false;
    Canvas c(art_.surface());
    Rect parts[DamageLog::kParts];
    int n = 0;
    auto step = [&] {
        art_log_.add(art_gen_, art_gen_ + 1, parts, n);
        art_gen_++;
        seq_++;
        n = 0;
    };
    for (int i = 0; i < kCells; i++) {
        Cell& cl = cells_[i];
        std::shared_ptr<const Image> full = cl.full         ? nullptr
                                            : cl.card       ? tiles_.card_slot()
                                            : i < kCellHero ? tiles_.cover_slot(cl.id)
                                                            : nullptr;
        if ((cl.art && !full) || (!cl.owed && cl.id == kNone && !full))
            continue;
        int thumb = i < kCellHero                    ? std_px(kNpArt)
                    : i >= kCellRow && i < kCellPick ? std_px(kGridTile)
                                                     : std_px(tok::tileL);
        const Image* img = full             ? full.get()
                           : cl.key         ? now_.phone_art
                           : cl.id == kNone ? nullptr
                           : cl.track       ? tiles_.track(cl.id, thumb)
                                            : tiles_.get(cl.id, thumb);
        if (!img && !cl.owed)
            continue;
        Rect r = cell_rect(i);
        c.set_clip(r);
        c.fill(r, roles_->card);
        if (img)
            c.blit_bilinear(*img, Rect64{r.x0 * 64, r.y0 * 64, r.x1 * 64, r.y1 * 64}, 256);
        cl.owed = false;
        cl.art = img != nullptr;
        cl.full = cl.full || full != nullptr;
        parts[n++] = r;
        if (n == DamageLog::kParts)
            step();
    }
    if (n)
        step();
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
    const Side& sd = st->sides_[st->front_];
    if (id != kStyRing || !st->on() || !sd.rings)
        return false;
    out = sd.ring;
    n = sd.rings;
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
        st->paint_rows(o, st->sides_[side_of(id)]);
    else
        st->paint_page(o, st->sides_[side_of(id)]);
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
