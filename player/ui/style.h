#pragma once
#include <algorithm>
#include <cstdint>
#include <functional>
#include <memory>
#include <array>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "../board/board.h"
#include "../core/event.h"
#include "../core/gesture.h"
#include "../core/scroll.h"
#include "../gfx/canvas.h"
#include "../gfx/font.h"
#include "../lib/index.h"
#include "../lib/section.h"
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

constexpr uint16_t kStyP0 = 349, kStyP1 = 350, kStyL0 = 351, kStyL1 = 352, kStyT = 353, kStyRingFrom = 354,
                   kStyArt = 355, kStyMark = 356, kStyText2 = 357, kStyRing = 358, kStyHair = 359, kStyHairFrom = 360;
constexpr uint16_t kStyIds = 12;

constexpr int px_of(fx t) { return t >> kFxBits; }
constexpr int ms_of(fx t) { return px_of(t); }
constexpr int fill_px(int64_t pos, int64_t len, int span) { return len > 0 ? (int)((span * pos + len / 2) / len) : 0; }
constexpr int kHomeSpan = px_of(tok::rail_contentX1) - px_of(tok::rail_homeTextX),
              kNpSpan = px_of(tok::rail_contentX1) - px_of(tok::rail_contentX0);

constexpr Rect square(int x, int y, int side) { return {x, y, x + side, y + side}; }

constexpr int kNpSide = px_of(tok::rail_npCover), kHeroSide = px_of(tok::rail_homeCover),
              kRecentSide = px_of(tok::rail_recentCover), kRowSide = px_of(tok::rail_artCover),
              kPickSide = px_of(tok::rail_pickTile);

constexpr Rect np_art() { return square(px_of(tok::rail_contentX0), px_of(tok::rail_npCoverY), kNpSide); }
constexpr Rect hero_art() { return square(px_of(tok::rail_contentX0), px_of(tok::rail_homeCoverY), kHeroSide); }
constexpr int kRecentAcross = 3;
constexpr Rect recent_rect(int end, int i)
{
    int c = i % kRecentAcross;
    return square(px_of(c == 0 ? tok::rail_recent0X : c == 1 ? tok::rail_recent1X : tok::rail_recent2X),
                  end + px_of(tok::rail_recentDrop) + i / kRecentAcross * px_of(tok::rail_recentPitch), kRecentSide);
}
constexpr int kNpCells = 3, kHeroCells = 3, kRecentCells = 9, kRecentPool = 15, kRecentStrip = 6, kRecentDraws = 13,
              kRowCells = 18, kRowCellsAcross = 9, kPickCells = 6;
constexpr int kCellNp = 0, kCellHero = kCellNp + kNpCells, kCellAlbum = kCellHero + kHeroCells,
              kCellRecent = kCellAlbum + 1, kCellRow = kCellRecent + kRecentPool, kCellPick = kCellRow + kRowCells,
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
    if (i < kCellRow) {
        int k = i - kCellRecent;
        return k < kRecentStrip ? square(kNpSide + k * kRecentSide, kNpSide, kRecentSide)
                                : square((k - kRecentStrip) * kRecentSide, kArtH - kRecentSide, kRecentSide);
    }
    if (i < kCellPick)
        return square(kNpSide + (i - kCellRow) % kRowCellsAcross * kRowSide,
                      kNpSide + kRecentSide + (i - kCellRow) / kRowCellsAcross * kRowSide, kRowSide);
    return square(kNpSide + (i - kCellPick) * kPickSide, kNpSide + kRecentSide + kRowCells / kRowCellsAcross * kRowSide,
                  kPickSide);
}

constexpr int kMarkSide = px_of(tok::rail_glyphH), kMarkPitch = 24;
constexpr int kMarkPrev = 0, kMarkNext = 1, kMarkPlay = 2, kMarkPause = 3, kMarks = 4;

constexpr Rect mark_rect(int i) { return square(i * kMarkPitch, 0, kMarkSide); }

constexpr int kDigitX = 96, kDigitW = 54, kDigitCells = 10;

constexpr Rect digit_rect(int d) { return {kDigitX + d * kDigitW, 0, kDigitX + (d + 1) * kDigitW, kMarkH}; }

constexpr int kLetterX = 640, kLetterSide = 32, kLetterRow = 19;

constexpr Rect letter_rect(int i)
{
    return square(kLetterX + (i % kLetterRow) * kLetterSide, (i / kLetterRow) * kLetterSide, kLetterSide);
}

constexpr int kHeroSlots = 3, kHeroSlotW = px_of(tok::rail_contentX1) - px_of(tok::rail_homeTextX), kHeroSlotH = 300;

constexpr Rect hero_slot(int i) { return {0, i * kHeroSlotH, kHeroSlotW, (i + 1) * kHeroSlotH}; }

constexpr int kFormSlotH = 96,
              kToastSlotW = px_of(tok::rail_toastW) - px_of(tok::rail_toastInset) - px_of(tok::rail_toastEllipsis);

constexpr Rect form_slot(int i)
{
    int y = kHeroSlots * kHeroSlotH + i * kFormSlotH;
    return {0, y, i == 1 ? kText2W : kToastSlotW, y + kFormSlotH};
}

constexpr int kFormSlots = 3;

constexpr int kArtSlots = 15, kArtSlotH = 80, kArtSlotDy = 36, kTextSlots = 25, kTextSlotH = 48, kTextSlotDy = 24;
constexpr int kArtAbove = 3, kTextAbove = 6;

constexpr Rect art_slot(int i) { return {0, i * kArtSlotH, kPortraitW, (i + 1) * kArtSlotH}; }
constexpr Rect text_slot(int i) { return {0, i * kTextSlotH, kPortraitW, (i + 1) * kTextSlotH}; }

constexpr int rows_fit(fx top, fx pitch) { return (kPortraitH - px_of(top) + px_of(pitch) - 1) / px_of(pitch); }
constexpr int kArtRowsFit = rows_fit(tok::rail_artTop, tok::rail_artPitch);
constexpr int kTextRowsFit = rows_fit(tok::rail_textTop, tok::rail_textPitch);

constexpr int kNpSlots = 3, kNpSlotH = 416;
constexpr int kNpLinesTop = px_of(tok::rail_npTitleBaseline) - px_of(tok::rail_npTitleLine);
constexpr int kNpBoxes = 6;
constexpr int kIdleBands = 4;

constexpr Rect np_slot(int i) { return {0, i * kNpSlotH, kPortraitW, (i + 1) * kNpSlotH}; }

constexpr int kBands = kPortraitH / px_of(tok::rail_bandH);
constexpr int bands_ms()
{
    return (kBands - 1) * ms_of(tok::rail_bandGap) + ms_of(tok::rail_bandLead) + ms_of(tok::rail_bandMs);
}

constexpr bool all_inside(Rect (*at)(int), int n, int w, int h)
{
    for (int i = 0; i < n; i++) {
        Rect r = at(i);
        if (r.x0 < 0 || r.y0 < 0 || r.x1 > w || r.y1 > h)
            return false;
    }
    return true;
}

constexpr bool all_apart(Rect (*at)(int), int n)
{
    for (int i = 0; i < n; i++)
        for (int j = i + 1; j < n; j++) {
            Rect a = at(i), b = at(j);
            if (a.x0 < b.x1 && b.x0 < a.x1 && a.y0 < b.y1 && b.y0 < a.y1)
                return false;
        }
    return true;
}

static_assert(all_inside(cell_rect, kCells, kArtW, kArtH), "every cover cell sits inside the StyArt extent");
static_assert(all_apart(cell_rect, kCells), "no two cover cells overlap");
static_assert(all_inside(mark_rect, kMarks, kMarkW, kMarkH), "every rail glyph cell sits inside the StyMark extent");
static_assert(all_inside(digit_rect, kDigitCells, kMarkW, kMarkH),
              "every volume digit cell sits inside the StyMark extent");
static_assert(kDigitX >= kMarks * kMarkPitch, "the volume digits sit after the rail glyph cells");
static_assert(all_inside(letter_rect, kSectionCount, kMarkW, kMarkH) &&
                  letter_rect(0).x0 >= digit_rect(kDigitCells - 1).x1,
              "every scrub letter cell sits inside the StyMark extent, after the volume digits");
static_assert(all_inside(hero_slot, kHeroSlots, kText2W, kText2H), "every hero slot sits inside the StyText2 extent");
static_assert(all_inside(form_slot, kFormSlots, kText2W, kText2H),
              "the toast, notice and hold slots sit inside the StyText2 extent");
static_assert(all_apart(form_slot, kFormSlots) && form_slot(0).y0 >= hero_slot(kHeroSlots - 1).y1,
              "the toast, notice and hold slots sit below the hero slots and apart");
static_assert(all_inside(np_slot, kNpSlots, kPortraitW, kNpSlots * kNpSlotH),
              "every Now Playing slot sits inside the StyT extent");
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

inline constexpr Screen kHomeScreens[] = {Screen::Music, Screen::Playlists, Screen::Audiobooks};

enum class Move : uint8_t { Rest, Entering, Leaving };

struct Entry {
    Screen screen = Screen::Home;
    uint32_t item = kNone;
    uint64_t key = 0;
    PageId page = PageId::Hub;
    bool shared = false;
    Move move = Move::Rest;
    pos64 scroll = 0;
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

using Songs = std::array<uint32_t, kRecentCells>;

constexpr Songs no_songs()
{
    Songs s{};
    for (uint32_t& id : s)
        id = kNone;
    return s;
}

struct Home {
    std::string music;
    Songs songs = no_songs();
    bool lists = true, books = true;
};
constexpr int kListsRow = 1, kBooksRow = 2;

struct Card {
    std::string picture, text, subtext;
};

enum class Act : uint8_t { None, Play, Left, Settings, Home };
enum class Band : uint8_t { None, Pending, Swipe, Page };
enum class Hit : uint8_t { None, Item, Hero, Recent, Row, Header };

struct Target {
    Hit hit = Hit::None;
    int n = -1;
    uint32_t song = kNone;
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
        if (l.snap != lib_.snap) {
            lib_gen_++;
            recent_end();
            for (Cell& c : cells_)
                c.failed = c.bare = false;
            for (int c = kCellRecent; c < kCellRow; c++)
                cells_[c] = Cell{};
        }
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
    void set_shown(bool shown, int64_t) { drawn_ = shown; }
    void prepare(int64_t now);
    void ops(Frame& f, uint16_t first, int64_t now, bool live) const;
    const FrameSources& src() const { return src_; }
    void set_whole(std::function<bool(uint16_t, uint32_t)> w) { whole_ = std::move(w); }
    void set_held(std::function<uint32_t(uint16_t, uint32_t)> h) { held_ = std::move(h); }
    void set_page_paint(std::function<void(Canvas&, PageId)> p) { page_paint_ = std::move(p); }
    void bump_page();
    int rest_ids(uint16_t* out) const;
    int move_ids(uint16_t* out) const;
    void go(Screen s, uint32_t item) { stack_.push_back({s, item, key_of(s, item)}); }
    void open(Screen s, uint32_t item, int64_t now);
    void open_play(uint32_t id, int64_t now);
    void press(int key, int64_t now);
    void volume(int dir, int pct, int64_t now);
    bool toast(const std::string& title, const std::string& artist, int key, int64_t now);
    void notice(const std::string& line, int64_t now);
    void hold(const std::string& title, const std::string& artist, int64_t now);
    void form_out(int64_t now);
    bool form_up(int64_t now) const;
    bool form_showing(int64_t now) const;
    int64_t form_hold_end(int64_t now) const;
    int64_t form_wake(int64_t now) const;
    bool form_at(const Event& e, int64_t now) const;
    void set_swap(bool on)
    {
        seq_ += swap_ != on;
        swap_ = on;
    }
    void play_failed(uint32_t id)
    {
        prov_cut_ = prov_cut_ || (prov_on_ && id == prov_id_);
        prov_on_ = prov_on_ && id != prov_id_;
    }
    std::vector<PageId> leave(int64_t now);
    uint32_t artist_at(uint32_t row) const;
    Act event(const Event& e, int64_t now);
    std::vector<PageId> take_left() { return std::exchange(left_, {}); }
    const PlayAsk& play_ask() const { return play_ask_; }
    const Lib& shown_lib() const { return sides_[front_].lib; }
    Target hit(int x, int y) const;
    Rect target_rect(Target t) const;
    std::vector<PageId> home();
    std::vector<PageId> up_home(int64_t now);
    std::vector<PageId> erase_from(PageId id);
    std::vector<PageId> remove(PageId id);
    void push_shared(PageId id, int64_t now = -1);
    bool holds(PageId id) const { return depth_of(id) < depth(); }
    bool holds(Screen s) const;
    bool tops(PageId id) const { return stack_.back().shared && stack_.back().page == id; }
    PageId page_top() const { return stack_.back().page; }
    bool page_rest() const { return stack_.back().shared && top_rest(); }
    void set_bands(bool on) { bands_ = on; }
    bool edge_down(const Event& e) const;
    Band band() const;
    int depth() const { return (int)stack_.size(); }
    int depth_of(PageId id) const;
    Screen page() const { return stack_.back().screen; }
    Move top_move() const { return stack_.back().move; }
    bool top_rest() const { return top_move() == Move::Rest; }
    bool list() const;
    bool due() const { return seq_ != posted_seq_; }
    void posted() { posted_seq_ = seq_; }
    bool page_moving(int64_t now) const { return busy() && (move_.at < 0 || now < move_.end); }
    bool settled(int64_t now) const { return !page_moving(now); }
    bool take_landed() { return std::exchange(landed_, false); }
    const char* motion_term(int64_t now, bool shown) const;
#if FD_DEVCTL || !defined(FD_ALSA)
    std::string state_line(int64_t now) const;
#endif
    int64_t wake_at(int64_t now) const;
    void hold_still(bool on) { held_still_ = on; }
    bool idle_shown(bool shown) const { return shown && rest_at_ >= 0 && !busy() && idles(); }
    void screen_off(int64_t now)
    {
        land(now);
        turn_at_ = veil_at_ = mark_at_ = line_at_ = line_fade_ = tab_in_ = tab_move_ = roll_at_ = level_at_ = -1;
        key_at_.fill(-1);
        rest_at_ = press_out_ = scrub_out_ = -1;
        scrub_arm_ = scrub_on_ = false;
        scrub_snap_.reset();
        track_land(now);
        recent_end();
        settle_scroll();
        form_drop();
    }
    void cancel_touch()
    {
        down_ = band_low_ = scrub_arm_ = false;
        scrub_snap_.reset();
        if (std::exchange(scrub_on_, false))
            scrub_out_ = frame_now_;
        form_down_ = Form::None;
        edge_.reset();
        settle_scroll();
    }

private:
    enum class Kind : uint8_t { None, Bands, Back, Grow, Shrink, Rise, Fall };
    struct PageMove {
        Kind kind = Kind::None;
        int64_t asked = -1, at = -1, end = -1;
        int from = 0, to = 0;
        Rect src, dst;
        Hit hit = Hit::None;
        uint32_t cell = 0;
        uint16_t layer = 0;
        Rect box, count, empty;
        bool ring = false;
        bool cut = false;
        uint32_t said = 0;
    };
    struct Pl {
        uint32_t ver = 1, whole = 0, keyed = 0;
        DamageLog log;
        Rect owed;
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
        int64_t pos = 0, len = 0;
    };
    struct Boxes {
        Rect r[kNpBoxes];
        int ink[kNpBoxes] = {};
        int n = 0, row = -1;
        bool ok = false;
    };
    struct Slot {
        Now now;
        Card card;
        int64_t second = -1;
        int64_t pos = 0, len = 0;
        mutable Boxes boxes[2];
    };
    struct TrackMove {
        int64_t asked = -1, at = -1, end = -1;
        int from = 0, to = -1, np_from = kCellNp, hero_from = kCellHero;
        bool prev = false, said = false;
        int next = -1;
    };
    struct HomeHold {
        int slot = -1, cell = -1, veil = 0;
    };
    struct RecentMove {
        int64_t asked = -1, at = -1, end = -1, frozen = -1, in = -1;
        Songs from = no_songs(), to = no_songs();
        uint32_t song[kRecentPool] = {};
        int place0[kRecentPool] = {}, place1[kRecentPool] = {};
        int n = 0, shrink = -1, rate = 1;
        bool on = false, linked = false, fade = false, swapped = false, said = false, label = false;
    };
    struct RecentPart {
        uint32_t song = kNone;
        Rect at, src;
        fx scale = kOne;
        int a = 256;
    };
    struct HeroSrc {
        int slot, cell;
        const Now* now;
        int64_t pos, len;
        bool held;
    };
    enum class Form : uint8_t { None, Card, Notice, Hold };
    static constexpr bool from_rail(Form k) { return k == Form::Card || k == Form::Hold; }
    static constexpr int form_slot_of(Form k) { return k == Form::Notice ? 1 : k == Form::Hold ? 2 : 0; }
    struct FormRun {
        Form kind = Form::None;
        board::Span span{};
        int64_t asked = -1, in_at = -1, out_at = -1, hold_from = -1;
        int a0 = 0, b0 = 0;
        bool drawn = true, swap = false, said = false;
    };
    struct Side {
        int screen = -1;
        uint32_t item = kNone;
        uint64_t key = 0;
        PageId page = PageId::Hub;
        Lib lib;
        std::vector<uint32_t> artist_albums;
        int track_x = 0;
        Rect ring[4];
        Rect ring_box;
        int rings = 0, ring_row = -1;
        Rect hair[std::max(kArtRowsFit, kTextRowsFit) + 1];
        int hairs = 0;
        int cell[kArtSlots] = {};
        uint32_t shared = 0;
        pos64 scroll = 0;
        int win = -1, end = -1;
        bool waits = false;
        mutable Boxes lines;
        mutable int info = -1, ink_row[2] = {-1, -1}, ink_x[2] = {};
    };
    struct Item {
        std::string title, sub, value, number, time;
        uint32_t album = kNone, track = kNone;
        bool tracked = false;
    };
    struct RowFit {
        TextStyle title, sub;
        std::string line, sub_line;
        int x = 0;
    };
    struct HomeLine {
        const char* text = "";
        TextStyle st;
        int x = 0, base = 0;
        bool right = false, dim = false;
    };
    struct Pose {
        double deg = 0, scale = 1;
        int a = 256;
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
    bool scrolls(const Side& sd) const { return sd.screen == (int)Screen::Home || art_list(sd) || text_list(sd); }
    int row_top(const Side& sd, int row) const;
    int rows_shown(const Side& sd) const;
    int first_row(const Side& sd) const;
    pos64 limit_of(const Side& sd) const;
    void scroll_to_front(bool keep);
    void settle_scroll();
    void cover(int side);
    int list_top(const Side& sd) const { return row_top(sd, 0); }
    int top_of(const Side& sd, int row) const { return row_top(sd, row) - px64(sd.scroll); }
    Rect row_art(const Side& sd, int row) const
    {
        return square(px_of(tok::rail_contentX0), top_of(sd, row) + px_of(tok::rail_artCoverTop), kRowSide);
    }
    Target hit(const Side& sd, int x, int y) const;
    Rect target_rect(const Side& sd, Target t) const;
    int list_size(const Side& sd) const;
    bool list_item(const Side& sd, int row, Item& out) const;
    static std::string album_info(const LibAlbum& al);
    int track_title_x(const Side& sd) const;
    bool header(const Side& sd, std::string& word, std::string& count) const;
    void ring_find(Side& sd);
    int info_base(const Side& sd) const;
    bool album_text(const Side& sd, std::string& title, std::string& artist, std::string& third) const;
    Rect line_box(int x0, int x1, int base, int px, int line) const;
    void hero_title(const std::string& title, std::vector<std::string>& lines) const;
    std::string hero_sub(const std::string& s) const;
    int np_line(const TextStyle& st, const std::string& s, std::string& out) const;
    int hero_boxes(const std::string& title, const std::string& artist, const std::string& third, bool each,
                   Rect* out, int* ink = nullptr) const;
    int np_boxes(const Slot& sl, Rect* out, int& row, int* ink = nullptr) const;
    int track_boxes(const Slot& sl, bool on_np, Rect* out, int& row, int* ink = nullptr) const;
    int page_boxes(const Side& sd, Rect* out, int* ink = nullptr) const;
    int home_rows() const;
    int home_end() const;
    Rect recent_art(int i) const { return recent_rect(home_end(), i); }
    int home_fold(const Side& sd, int& h) const;
    Rect home_drawn(const Side& sd, Rect r) const;
    void home_page(Frame& f, uint16_t first, int side, Rect band) const;
    void recent_cells();
    int cell_of(uint32_t song) const;
    static bool shape(const Songs& o, const Songs& n, int& d, int& k, bool& tail);
    void recent_ask(int64_t now);
    void recent_step(int64_t now);
    void recent_end();
    bool recent_label() const { return shown_.home.songs[0] != kNone || (rm_.on && rm_.to[0] != kNone); }
    bool recent_ready(const Songs& s, int& cell) const;
    bool recent_moving(int64_t now) const;
    int recent_parts(int64_t now, RecentPart* out) const;
    Rect part_rect(const Side& sd, const RecentPart& p) const;
    int home_at(int row) const;
    int home_lines(HomeLine* out) const;
    int home_boxes(Rect* out, int* ink) const;
    Rect row_band(const Side& sd, int k) const;
    RowFit row_fit(const Side& sd, const Item& it, int right64) const;
    int row_ink(const Side& sd, int row) const;
    int line_left(const board::KeySpan& s, bool both) const;
    void line_hold(int64_t now);
    int held_left() const;
    bool play_now(const Side& sd, int row, Now& out) const;
    Rect playing_cover(int side, bool& ring) const;
    void shrink();
    void rise(int side, int row);
    void fall();
    bool label_at(int side, int row, Rect& box, Rect& at) const;
    std::string header_fit(const std::string& word, int count64) const;
    std::string header_line(const Side& sd) const;
    Rect header_box(const Side& sd) const;
    Rect count_box(const Side& sd) const;
    Rect empty_box(const Side& sd) const;
    void label_ops(Frame& f, uint16_t first, int64_t t) const;
    void title_ops(Frame& f, uint16_t first, int64_t t, int64_t now, bool live) const;
    void push_move(Screen s, uint32_t item, int64_t now, Rect from, bool ring, Hit hit = Hit::None);
    void bump(Pl& p, Rect r);
    void bump_form(Form k);
    void form_show(Form k, board::Span span, int64_t now);
    void form_step(int64_t now);
    void form_drop();
    void form_clear(Form k);
    const FormRun& form_last() const { return form_next_.kind != Form::None ? form_next_ : form_; }
    int64_t form_land(const FormRun& r) const;
    int64_t form_out_at(const FormRun& r) const;
    int64_t form_end(const FormRun& r) const;
    void form_pose(const FormRun& r, int64_t now, int& a, int& b) const;
    Rect form_rect(int64_t now) const;
    bool busy() const { return move_.kind != Kind::None || move_.cut; }
    bool running() const { return move_.kind != Kind::None && move_.at >= 0; }
    bool label_move() const { return move_.kind == Kind::Rise || move_.kind == Kind::Fall; }
    bool flying(int64_t now) const
    {
        return running() && label_move() &&
               (move_.kind == Kind::Rise ? now - move_.at : move_.end - now) < ms_of(tok::rail_growMs);
    }
    int grow_from() const { return move_.kind == Kind::Shrink || move_.kind == Kind::Fall ? move_.to : move_.from; }
    int grow_to() const { return 1 - grow_from(); }
    static bool runs(int64_t at, int64_t now, int ms) { return at >= 0 && now - at < ms; }
    int veil(int64_t now) const;
    bool answering(int64_t now) const;
    bool idles() const;
    void idle_start(int64_t now);
    void idle_step(int64_t now);
    bool bar_rests(int64_t now) const;
    void tab_pose(int64_t now, int& dx, int& fade) const;
    void tab_rect(int64_t now, int& top, int& bottom) const;
    int focus_a(int64_t now) const;
    Rect focus_rect(const Side& sd, int row, int dy) const;
    int64_t bar_time(int side, int64_t now) const;
    void bar_ops(Frame& f, uint16_t id, Rect track, Rect clip, int64_t t) const;
    Pose in_pose(int64_t now) const;
    int newest() const { return tm_.next >= 0 ? tm_.next : tm_.to >= 0 ? tm_.to : line_slot_; }
    void track_ask(int to, int64_t now);
    void track_land(int64_t now);
    void cell_roles(int base, int* map, const uint32_t* ids, bool phone, uint64_t key, bool card, int from);
    const Entry& dest() const;
    bool key(int side, const Entry& e);
    void cells_for(int side);
    bool side_whole(int side, uint16_t& id, uint32_t& v) const;
    bool grow_ready(const Now& nw, int& cell) const;
    bool cover_ready(int c0, int c1, uint32_t id, bool track, int& cell) const;
    bool flight_veiled() const;
    int length(Kind k) const;
    void ask(Kind k, int64_t now);
    void settle();
    void cut();
    void thaw();
    void land(int64_t now);
    void write_marks();
    void write_digits();
    void write_letters();
    bool scrub_list(const Side& sd) const;
    void scrub_start(const Side& sd, int64_t now);
    void scrub_move(fx y, int64_t now);
    void scrub_end(int64_t now);
    void scrub_ops(Frame& f, uint16_t first, int64_t now) const;
    std::vector<PageId> drop_from(size_t at);
    uint64_t key_of(Screen s, uint32_t item) const;
    uint32_t item_of(Screen s, uint64_t key) const;
    void refind(int64_t now);
    void want(int cell, uint32_t id, bool track, uint64_t key = 0);
    void want_card(int cell);
    void write_cells();
    void fit(const TextStyle& st, const std::string& s, int w64, size_t lines, std::vector<std::string>& out) const;
    int draw_line(Canvas& c, const TextStyle& st, const std::string& s, int x, int base, uint32_t rgb,
                  bool right) const;
    int digit_w64(const TextStyle& st) const;
    int draw_tabular(Canvas& c, const TextStyle& st, const std::string& s, int x, int base, uint32_t rgb,
                     bool right) const;
    void side_ops(Frame& f, uint16_t first, int side, Rect band, int64_t t, bool ring, int64_t now, bool live) const;
    void band_ops(Frame& f, uint16_t first, int64_t now, bool live) const;
    void grow_ops(Frame& f, uint16_t first, int64_t t, int64_t now, bool live) const;
    void fade_ops(Frame& f, uint16_t id, int64_t t) const;
    void rise_ops(Frame& f, uint16_t first, int64_t t) const;
    HeroSrc hero_src() const;
    void home_ops(Frame& f, uint16_t first, int side, int64_t now, bool live) const;
    void square_ops(Frame& f, uint16_t cell, uint16_t name, Rect r, int side, Rect view = kScreen) const;
    void np_ops(Frame& f, uint16_t first, int side, int64_t now, bool live) const;
    void np_cover(Frame& f, uint16_t first, int side, int64_t now) const;
    void album_cover(Frame& f, uint16_t first) const;
    void list_ops(Frame& f, uint16_t first, int side, Rect band, int64_t t, bool ring, int64_t now) const;
    void rail_ops(Frame& f, uint16_t first, int64_t now, bool live) const;
    void form_ops(Frame& f, uint16_t first, int64_t now) const;
    void track_ops(Frame& f, uint16_t first, int64_t now) const;
    void paint_page(Canvas& c, const Side& sd) const;
    void paint_status(Canvas& c) const;
    void paint_home(Canvas& c) const;
    void paint_hero(Canvas& c) const;
    void paint_form(Canvas& c) const;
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
    fx down_x_ = 0, down_y_ = 0, band_y_ = 0;
    bool down_ = false, bands_ = true, band_low_ = false;
    Gesture edge_, drag_;
    Scroll scroll_{ScrollKind::List};
    Velocity vel_;
    int press_row_ = -1;
    int64_t press_out_ = -1;
    bool tap_ok_ = true;
    std::vector<PageId> left_;
    PlayAsk play_ask_;
    Pl pl_[kPls];
    Side sides_[2];
    int front_ = 0;
    uint32_t shared_gen_ = 0, lib_gen_ = 0, songs_gen_ = 0;
    PageMove move_;
    bool landed_ = false, drawn_ = false;
    Now prov_;
    uint32_t prov_from_ = kNone, prov_id_ = 0;
    bool prov_on_ = false, primed_ = false, prov_cut_ = false;
    int64_t turn_at_ = -1, veil_at_ = -1, mark_at_ = -1;
    Pose turn_from_;
    int veil_from_ = 0, veil_to_ = 0, mark_rings_ = 0;
    Rect mark_ring_[4];
    int digit_w64_[kDigitCells] = {};
    std::array<int64_t, board::kKeySpans.size()> key_at_{};
    int line_span_ = -1, tab_span_ = -1, tab_from_ = -1, vol_ = -1, vol_from_ = -1, level_to_ = 0;
    fx level_from_ = 0;
    int64_t line_at_ = -1, tab_in_ = -1, tab_last_ = -1, tab_move_ = -1, roll_at_ = -1, level_at_ = -1, line_fade_ = -1;
    int tab_dx0_ = 0, tab_fade0_ = 0, tab_top0_ = 0, tab_bottom0_ = 0;
    bool swap_ = false, digits_ = false, digits_failed_ = false, digits_said_ = false, held_still_ = false,
         answered_ = false, line_own_ = false, letters_ = false, letters_failed_ = false, letters_said_ = false;
    uint32_t digits_rev_ = 0, letters_rev_ = 0;
    bool scrub_arm_ = false, scrub_on_ = false;
    int scrub_n_ = 0, scrub_at_ = -1, scrub_top_ = 0, scrub_side_ = -1, scrub_screen_ = -1;
    int64_t scrub_in_ = -1, scrub_out_ = -1;
    std::shared_ptr<const Snapshot> scrub_snap_;
    std::array<uint8_t, kSectionCount> scrub_sec_{};
    std::array<int, kSectionCount> scrub_row_{};
    int64_t rest_at_ = -1, bar_t_ = -1;
    struct IdleBand {
        int64_t at = -1;
        int rise = 0, h = 0;
    };
    std::array<IdleBand, kIdleBands> idle_{};
    int64_t idle_next_ = -1;
    uint32_t idle_rest_ = 0;
    std::mt19937 idle_rng_;
    Slot slots_[kNpSlots];
    int line_slot_ = 0, line_left_ = 0;
    TrackMove tm_;
    HomeHold home_hold_;
    FormRun form_, form_next_;
    std::string toast_title_, toast_artist_, notice_line_, hold_title_, hold_artist_;
    Form form_down_ = Form::None;
    int form_ph_ = 0;
    int np_cell_[kNpCells] = {kCellNp, kCellNp + 1, kCellNp + 2};
    int hero_cell_[kHeroCells] = {kCellHero, kCellHero + 1, kCellHero + 2};
    RecentMove rm_;
    int64_t frame_now_ = 0;
    std::function<bool(uint16_t, uint32_t)> whole_;
    std::function<uint32_t(uint16_t, uint32_t)> held_;
    std::function<void(Canvas&, PageId)> page_paint_;
    Keys shown_;
    Buffer art_{0, 0};
    uint32_t art_gen_ = 0;
    DamageLog art_log_;
    Cell cells_[kCells];
    bool art_owed_ = false;
    uint32_t pl_owed_ = 0;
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
    void set_shown(bool shown, int64_t now);
    void prepare(int64_t now);
    void ops(Frame& f, uint16_t first, int64_t now, bool live) const;
    const FrameSources& src() const;
    void set_whole(std::function<bool(uint16_t, uint32_t)> w);
    void set_held(std::function<uint32_t(uint16_t, uint32_t)> h);
    void set_page_paint(std::function<void(Canvas&, PageId)> p);
    void bump_page();
    int rest_ids(uint16_t* out) const;
    int move_ids(uint16_t* out) const;
    void go(Screen s, uint32_t item);
    void open(Screen s, uint32_t item, int64_t now);
    void open_play(uint32_t id, int64_t now);
    void play_failed(uint32_t id);
    void press(int key, int64_t now);
    void volume(int dir, int pct, int64_t now);
    bool toast(const std::string& title, const std::string& artist, int key, int64_t now);
    void notice(const std::string& line, int64_t now);
    void hold(const std::string& title, const std::string& artist, int64_t now);
    void form_out(int64_t now);
    bool form_up(int64_t now) const;
    bool form_showing(int64_t now) const;
    int64_t form_hold_end(int64_t now) const;
    int64_t form_wake(int64_t now) const;
    bool form_at(const Event& e, int64_t now) const;
    void set_swap(bool on);
    std::vector<PageId> leave(int64_t now);
    uint32_t artist_at(uint32_t row) const;
    Act event(const Event& e, int64_t now);
    std::vector<PageId> take_left();
    const PlayAsk& play_ask() const;
    const Lib& shown_lib() const;
    Target hit(int x, int y) const;
    Rect target_rect(Target t) const;
    std::vector<PageId> home();
    std::vector<PageId> up_home(int64_t now);
    std::vector<PageId> erase_from(PageId id);
    std::vector<PageId> remove(PageId id);
    void push_shared(PageId id, int64_t now = -1);
    bool holds(PageId id) const;
    bool holds(Screen s) const;
    bool tops(PageId id) const;
    PageId page_top() const;
    bool page_rest() const;
    void set_bands(bool on);
    bool edge_down(const Event& e) const;
    Band band() const;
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
#if FD_DEVCTL || !defined(FD_ALSA)
    std::string state_line(int64_t now) const;
#endif
    int64_t wake_at(int64_t now) const;
    void hold_still(bool on);
    bool idle_shown(bool shown) const;
    void screen_off(int64_t now);
    void cancel_touch();
};

}

}
