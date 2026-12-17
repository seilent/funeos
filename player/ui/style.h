#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "../board/board.h"
#include "../core/event.h"
#include "../gfx/canvas.h"
#include "../gfx/font.h"
#include "../lib/index.h"
#include "frame.h"
#include "pageid.h"
#include "palette.h"
#include "schemes.h"
#include "stylesize.h"

namespace fd {

class TileCache;
class Folders;
struct PlaylistSet;
struct GenreList;
struct AlbumArtistList;

namespace style {

constexpr uint16_t kStyP0 = 349, kStyP1 = 350, kStyL0 = 351, kStyL1 = 352, kStyT = 353, kStyArt = 355, kStyMark = 356,
                   kStyText2 = 357, kStyRing = 358;
constexpr uint16_t kStyIds = 10;

constexpr int px_of(fx t) { return t >> kFxBits; }

constexpr Rect square(int x, int y, int side) { return {x, y, x + side, y + side}; }

constexpr int kNpSide = px_of(tok::rail_npCover), kHeroSide = px_of(tok::rail_homeCover),
              kRecentSide = px_of(tok::rail_recentCover), kRowSide = px_of(tok::rail_artCover),
              kPickSide = px_of(tok::rail_pickTile);
constexpr int kNpCells = 3, kHeroCells = 3, kRecentCells = 3, kRowCells = 18, kRowCellsAcross = 9, kPickCells = 6;
constexpr int kCellNp = 0, kCellHero = kCellNp + kNpCells, kCellAlbum = kCellHero + kHeroCells,
              kCellRecent = kCellAlbum + 1, kCellRow = kCellRecent + kRecentCells, kCellPick = kCellRow + kRowCells,
              kCells = kCellPick + kPickCells;

constexpr Rect cell_rect(int i)
{
    if (i < kCellHero)
        return square(i == 1 ? kNpSide : 0, i == 2 ? kNpSide : 0, kNpSide);
    if (i < kCellAlbum)
        return square(2 * kNpSide + (i == kCellHero + 1 ? kHeroSide : 0), i == kCellHero + 2 ? kHeroSide : 0,
                      kHeroSide);
    if (i == kCellAlbum)
        return square(2 * kNpSide + kHeroSide, kHeroSide, kHeroSide);
    if (i < kCellRow)
        return square(kNpSide + (i - kCellRecent) * kRecentSide, kNpSide, kRecentSide);
    if (i < kCellPick)
        return square(kNpSide + (i - kCellRow) % kRowCellsAcross * kRowSide,
                      kNpSide + kRecentSide + (i - kCellRow) / kRowCellsAcross * kRowSide, kRowSide);
    return square(kNpSide + (i - kCellPick) * kPickSide, kNpSide + kRecentSide + kRowCells / kRowCellsAcross * kRowSide,
                  kPickSide);
}

constexpr int kMarkSide = px_of(tok::rail_glyphH), kMarkPitch = 24;
constexpr int kMarkPrev = 0, kMarkNext = 1, kMarkPlay = 2, kMarkPause = 3, kMarks = 4;

constexpr Rect mark_rect(int i) { return square(i * kMarkPitch, 0, kMarkSide); }

constexpr int kHeroSlots = 3, kHeroSlotW = px_of(tok::rail_contentX1) - px_of(tok::rail_homeTextX), kHeroSlotH = 300;

constexpr Rect hero_slot(int i) { return {0, i * kHeroSlotH, kHeroSlotW, (i + 1) * kHeroSlotH}; }

constexpr int kArtSlots = 16, kArtSlotH = 80, kArtSlotDy = 36, kTextSlots = 26, kTextSlotH = 48, kTextSlotDy = 24;

constexpr Rect art_slot(int i) { return {0, i * kArtSlotH, kPortraitW, (i + 1) * kArtSlotH}; }
constexpr Rect text_slot(int i) { return {0, i * kTextSlotH, kPortraitW, (i + 1) * kTextSlotH}; }

constexpr int kNpSlots = 3, kNpSlotH = 416;
constexpr int kNpLinesTop = px_of(tok::rail_npTitleBaseline) - px_of(tok::rail_npTitleLine);

constexpr Rect np_slot(int i) { return {0, i * kNpSlotH, kPortraitW, (i + 1) * kNpSlotH}; }

constexpr bool all_inside(Rect (*at)(int), int n, int w, int h)
{
    for (int i = 0; i < n; i++) {
        Rect r = at(i);
        if (r.x0 < 0 || r.y0 < 0 || r.x1 > w || r.y1 > h)
            return false;
    }
    return true;
}

static_assert(all_inside(cell_rect, kCells, kArtW, kArtH), "every cover cell sits inside the StyArt extent");
static_assert(all_inside(mark_rect, kMarks, kMarkW, kMarkH), "every rail glyph cell sits inside the StyMark extent");
static_assert(all_inside(hero_slot, kHeroSlots, kText2W, kText2H), "every hero slot sits inside the StyText2 extent");
static_assert(px_of(tok::rail_glyphX1) - px_of(tok::rail_glyphX0) == kMarkSide, "a rail glyph cell is square");

enum class Screen : uint8_t {
    Home,
    Music,
    Albums,
    Artists,
    Songs,
    Genres,
    Folders,
    Playlists,
    Audiobooks,
    Album,
    Np,
    Shared,
    ArtistAlbums,
    GenreAlbums,
    Playlist
};

enum class Move : uint8_t { Rest, Entering, Leaving };

struct Entry {
    Screen screen = Screen::Home;
    uint32_t item = kNone;
    uint64_t key = 0;
    PageId page = PageId::Hub;
    bool shared = false;
    Move move = Move::Rest;
};

struct Lib {
    std::shared_ptr<const Snapshot> snap;
    std::shared_ptr<const AlbumArtistList> artists;
    std::shared_ptr<const Folders> folders;
    std::shared_ptr<const PlaylistSet> lists;
    std::shared_ptr<const GenreList> genres;
};

struct Now {
    bool valid = false;
    uint32_t track = kNone, album = kNone, prev = kNone, next = kNone;
    std::string title, artist, album_title, queue[2];
    int64_t pos_ms = 0, dur_ms = 0, at = 0;
    bool playing = false;
    bool phone = false;
    std::string phone_name;
    uint64_t phone_key = 0;
    const Image* phone_art = nullptr;
};

struct Status {
    std::string clock;
    int battery = -1;
    bool percent = false, charging = false;
};

struct Home {
    std::string music;
    uint32_t recent[kRecentCells] = {kNone, kNone, kNone};
};

struct Card {
    std::string picture, text, subtext;
};

enum class Act : uint8_t { None, Play };
enum class Hit : uint8_t { None, Item, Hero, Recent, Row, Header };

struct Target {
    Hit hit = Hit::None;
    int n = -1;
};

struct PlayAsk {
    Screen screen = Screen::Home;
    uint32_t item = kNone, row = 0;
};

class Style {
public:
    Style(Fonts& fonts, TileCache& tiles);
    ~Style();
    Style(const Style&) = delete;
    Style& operator=(const Style&) = delete;
    bool on() const { return style_ != UiStyle::Base; }
    void choose(UiStyle s, ColorScheme c);
    void set_scheme(ColorScheme c);
    ColorScheme scheme() const { return scheme_; }
    void set_lib(const Lib& l)
    {
        if (l.snap != lib_.snap)
            for (Cell& c : cells_)
                c.failed = c.bare = false;
        lib_ = l;
    }
    void set_status(const Status& s) { status_ = s; }
    void set_home(const Home& h) { home_ = h; }
    void set_now(const Now& n) { now_ = n; }
    void set_card(const Card& c) { card_ = c; }
    const Now& now() const { return now_; }
    void art_ready()
    {
        art_owed_ = true;
        for (Cell& c : cells_)
            c.bare = false;
    }
    void prepare(int64_t now);
    void ops(Frame& f, uint16_t first, int64_t now, bool live) const;
    const FrameSources& src() const { return src_; }
    void set_whole(std::function<bool(uint16_t, uint32_t)> w) { whole_ = std::move(w); }
    void go(Screen s, uint32_t item) { stack_.push_back({s, item, key_of(s, item)}); }
    uint32_t artist_at(uint32_t row) const;
    Act event(const Event& e);
    const PlayAsk& play_ask() const { return play_ask_; }
    const Lib& shown_lib() const { return sides_[front_].lib; }
    Target hit(int x, int y) const;
    Rect target_rect(Target t) const;
    std::vector<PageId> back() { return drop_from(stack_.size() > 1 ? stack_.size() - 1 : stack_.size()); }
    std::vector<PageId> home() { return drop_from(1); }
    std::vector<PageId> erase_from(PageId id) { return drop_from((size_t)depth_of(id)); }
    std::vector<PageId> remove(PageId id);
    void push_shared(PageId id);
    bool holds(PageId id) const { return depth_of(id) < depth(); }
    bool tops(PageId id) const { return stack_.back().shared && stack_.back().page == id; }
    int depth() const { return (int)stack_.size(); }
    int depth_of(PageId id) const;
    Screen page() const { return stack_.back().screen; }
    Move top_move() const { return stack_.back().move; }
    bool top_rest() const { return top_move() == Move::Rest; }
    bool list() const;
    bool due() const { return seq_ != posted_seq_; }
    void posted() { posted_seq_ = seq_; }
    bool page_moving(int64_t now) const { return move_.kind != Kind::None && (move_.at < 0 || now < move_.end); }
    bool settled(int64_t now) const { return !page_moving(now); }
    bool take_landed() { return std::exchange(landed_, false); }
    const char* motion_term(int64_t now, bool) const
    {
        return move_.kind != Kind::None && move_.at >= 0 && now < move_.end ? "style move" : nullptr;
    }
    int64_t wake_at(int64_t) const { return -1; }
    void screen_off() { land(); }
    void cancel_touch() { down_ = false; }

private:
    enum class Kind : uint8_t { None, Bands, Back, Grow };
    struct PageMove {
        Kind kind = Kind::None;
        int64_t asked = -1, at = -1, end = -1;
    };
    struct Pl {
        uint32_t ver = 1, whole = 0;
        DamageLog log;
        uint32_t stand() const { return whole != ver ? whole : 0; }
    };
    struct Cell {
        uint32_t id = kNone;
        uint64_t key = 0;
        bool track = false, owed = false, art = false, full = false, lost = false, failed = false, bare = false,
             card = false;
    };
    struct Keys {
        uint32_t track = kNone, album = kNone;
        bool playing = false;
        Status status;
        Home home;
        Now now;
        Card card;
        int64_t second = -1;
        int fill = 0;
    };
    struct Side {
        int screen = -1;
        uint32_t item = kNone;
        Lib lib;
        std::vector<uint32_t> artist_albums;
        int track_x = 0;
        Rect ring[4];
        Rect ring_box;
        int rings = 0;
    };
    struct Item {
        std::string title, sub, value, number, time;
        uint32_t album = kNone, track = kNone;
        bool tracked = false;
    };
    struct StyleSrc : FrameSources {
        Style* st;
        explicit StyleSrc(Style* s) : st(s) {}
        bool layer(uint16_t id, LayerRef& r) const override;
        bool rects(uint16_t id, const Rect*& out, int& n) const override;
        bool extent(uint16_t id, PaintedExt& e) const override;
        bool damage(uint16_t id, uint32_t v0, uint32_t v1, Rect& r) const override;
        int damage_bands(uint16_t id, uint32_t v0, uint32_t v1, Rect* out, int cap) const override;
        Painted content(uint16_t id, uint32_t v, Canvas& c, int ox, int oy, int a) const override;
    };

    static constexpr int kPlText2 = kStyT - kStyP0 + 1, kPls = kPlText2 + 1;
    static int pl_of(uint16_t id);
    static int side_of(uint16_t id) { return id == kStyP1 || id == kStyL1 ? 1 : 0; }
    bool painted(uint16_t id) const { return on() && pl_of(id) >= 0; }
    bool art_list(const Side& sd) const;
    bool text_list(const Side& sd) const;
    int row_top(const Side& sd, int row) const;
    int rows_shown(const Side& sd) const;
    int list_size(const Side& sd) const;
    bool list_item(const Side& sd, int row, Item& out) const;
    static std::string album_info(const LibAlbum& al);
    int track_title_x(const Side& sd) const;
    bool header(const Side& sd, std::string& word, std::string& count) const;
    void ring_find(Side& sd);
    int info_base(const Side& sd) const;
    void bump(Pl& p, Rect r);
    void land();
    void write_marks();
    std::vector<PageId> drop_from(size_t at);
    uint64_t key_of(Screen s, uint32_t item) const;
    uint32_t item_of(Screen s, uint64_t key) const;
    void refind();
    void want(int cell, uint32_t id, bool track, uint64_t key = 0);
    void want_card(int cell);
    void write_cells();
    void fit(const TextStyle& st, const std::string& s, int w64, size_t lines, std::vector<std::string>& out) const;
    int draw_line(Canvas& c, const TextStyle& st, const std::string& s, int x, int base, uint32_t rgb,
                  bool right) const;
    int digit_w64(const TextStyle& st) const;
    int draw_tabular(Canvas& c, const TextStyle& st, const std::string& s, int x, int base, uint32_t rgb,
                     bool right) const;
    void home_ops(Frame& f, uint16_t first) const;
    void square_ops(Frame& f, uint16_t cell, uint16_t name, Rect r) const;
    void np_ops(Frame& f, uint16_t first) const;
    void list_ops(Frame& f, uint16_t first) const;
    void rail_ops(Frame& f, uint16_t first) const;
    void paint_page(Canvas& c, const Side& sd) const;
    void paint_status(Canvas& c) const;
    void paint_home(Canvas& c) const;
    void paint_hero(Canvas& c) const;
    void hero_text(Canvas& c, int x, int oy, const std::string& title, const std::string& artist,
                   const std::string& third) const;
    void paint_header(Canvas& c, const Side& sd) const;
    void paint_album(Canvas& c, const Side& sd) const;
    void paint_rows(Canvas& c, const Side& sd) const;
    void paint_name(Canvas& c, const Side& sd) const;
    void paint_np(Canvas& c) const;

    Fonts& fonts_;
    TileCache& tiles_;
    UiStyle style_ = UiStyle::Base;
    ColorScheme scheme_ = board::kStyleScheme;
    const Roles* roles_;
    Lib lib_;
    Status status_;
    Home home_;
    Now now_;
    Card card_;
    Lib found_;
    std::vector<Entry> stack_{Entry{}};
    fx down_x_ = 0, down_y_ = 0;
    bool down_ = false;
    PlayAsk play_ask_;
    Pl pl_[kPls];
    Side sides_[2];
    int front_ = 0;
    PageMove move_;
    bool landed_ = false;
    std::function<bool(uint16_t, uint32_t)> whole_;
    Keys shown_;
    Buffer art_{0, 0};
    uint32_t art_gen_ = 0;
    DamageLog art_log_;
    Cell cells_[kCells];
    bool art_owed_ = false;
    Buffer mark_{0, 0};
    uint32_t mark_gen_ = 0;
    uint32_t seq_ = 0, posted_seq_ = 0;
    StyleSrc src_{this};
};

struct NoStyle {
    NoStyle(Fonts&, TileCache&) {}
    bool on() const;
    void choose(UiStyle s, ColorScheme c);
    void set_scheme(ColorScheme c);
    ColorScheme scheme() const;
    void set_lib(const Lib& l);
    void set_status(const Status& s);
    void set_home(const Home& h);
    void set_now(const Now& n);
    void set_card(const Card& c);
    const Now& now() const;
    void art_ready();
    void prepare(int64_t now);
    void ops(Frame& f, uint16_t first, int64_t now, bool live) const;
    const FrameSources& src() const;
    void set_whole(std::function<bool(uint16_t, uint32_t)> w);
    void go(Screen s, uint32_t item);
    uint32_t artist_at(uint32_t row) const;
    Act event(const Event& e);
    const PlayAsk& play_ask() const;
    const Lib& shown_lib() const;
    Target hit(int x, int y) const;
    Rect target_rect(Target t) const;
    std::vector<PageId> back();
    std::vector<PageId> home();
    std::vector<PageId> erase_from(PageId id);
    std::vector<PageId> remove(PageId id);
    void push_shared(PageId id);
    bool holds(PageId id) const;
    bool tops(PageId id) const;
    int depth() const;
    int depth_of(PageId id) const;
    Screen page() const;
    Move top_move() const;
    bool top_rest() const;
    bool list() const;
    bool due() const;
    void posted();
    bool page_moving(int64_t now) const;
    bool settled(int64_t now) const;
    bool take_landed();
    const char* motion_term(int64_t now, bool shown) const;
    int64_t wake_at(int64_t now) const;
    void screen_off();
    void cancel_touch();
};

}

}
