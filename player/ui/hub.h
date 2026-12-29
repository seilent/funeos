#pragma once
#include <memory>
#include <vector>

#include "../core/input.h"
#include "../gfx/canvas.h"
#include "../gfx/font.h"
#include "../gfx/glyph.h"
#include "../gfx/shape.h"
#include "../gfx/wrap.h"
#include "../lib/folders.h"
#include "../lib/index.h"
#include "../lib/playlists.h"
#include "../lib/search.h"
#include "../lib/section.h"
#include "../lib/shelf.h"
#include "list.h"
#include "marks.h"
#include "playing.h"
#include "rows.h"
#include "tiles.h"

namespace fd {

struct GridLay {
    fx x, tile, gap, cell_h, pitch;
    int cols;
};

constexpr GridLay grid_lay()
{
    const bool land = landscape();
    GridLay l{};
    l.x = land ? tok::gridXLand : tok::gridX;
    l.tile = land ? tok::gridTileLand : tok::gridTile;
    l.gap = land ? tok::gridGapLand : tok::gridGap;
    l.cell_h = land ? tok::tileCellHLand : tok::tileCellH;
    l.pitch = land ? tok::tileCellHLand + tok::gutter : tok::tileRowPitch;
    l.cols = (land ? tok::gridColsLand : tok::gridCols) >> kFxBits;
    return l;
}

class SectionModel : public ListModel {
public:
    virtual bool has(int section) const = 0;
    virtual int row_of(int section) const = 0;
    virtual int section_at(int row, int col) const = 0;
    virtual bool is_letter(int row, int col) const = 0;
    virtual bool collection() const { return false; }
    virtual bool song() const { return false; }
    virtual int col_of(int section) const
    {
        (void)section;
        return 0;
    }
    virtual bool item(int row, int col, Kind& k, uint32_t& index) const
    {
        (void)row;
        (void)col;
        (void)k;
        (void)index;
        return false;
    }
    virtual bool tracks(int row, int col, std::vector<uint32_t>& out, uint32_t& start) const
    {
        (void)row;
        (void)col;
        (void)out;
        (void)start;
        return false;
    }
};

std::string count_label(uint32_t n, const char* one, const char* many);
void warm_view(ListView& v, TileCache& tiles, int r0, int r1, std::vector<WarmText>& out);

constexpr int kPivots = 6;
constexpr int kAlbumPivot = 0;
constexpr int kArtistPivot = 1;
constexpr int kListPivot = 2;
constexpr int kSongPivot = 3;
constexpr int kGenrePivot = 4;
constexpr int kFolderPivot = 5;
constexpr int kSearchPivots = 3;
constexpr int kSearchArtistPivot = 0;
constexpr int kSearchAlbumPivot = 1;
constexpr int kSearchSongPivot = 2;
constexpr int kBookPivots = 1;

enum class HubSet : uint8_t { Music, Search, Books };

enum class ScanFault : uint8_t;
class Favorites;
class Player;

class Hub {
public:
    enum class Act { None, Back, Jump, Select, Query, Ring };
    static constexpr bool kRestFrame = true;

    Hub(Fonts& f, TileCache& t, GlyphCache& g, HubSet set = HubSet::Music, bool box = true);
    ~Hub();
    void start();
    void set_library(std::shared_ptr<const Snapshot> s, int64_t now, std::shared_ptr<const Folders> f = nullptr);
    void set_search(std::shared_ptr<const Snapshot> s, std::shared_ptr<const SearchHits> h, const std::string& query,
                    int64_t now);
    const std::string& query() const { return query_; }
    std::shared_ptr<const SearchHits> hits() const { return hits_; }
    bool on_query() const;
    int hit_pivot() const;
    int pivots() const
    {
        return set_ == HubSet::Search ? kSearchPivots : set_ == HubSet::Books ? kBookPivots : kPivots;
    }
    int album_pivot() const { return set_ == HubSet::Search ? kSearchAlbumPivot : kAlbumPivot; }
    HubSet set() const { return set_; }
    std::shared_ptr<const Folders> folders() const { return folders_; }
    uint32_t folder() const { return folder_; }
    bool on_folder() const;
    bool enter(int64_t now);
    bool up(int64_t now);
    void folder_root(int64_t now);
    int row_of_folder(uint32_t d) const;
    void set_bottom(fx b)
    {
        for (ListView& p : panes_)
            p.set_bottom(b);
        dirty_ = true;
    }
    std::shared_ptr<const Snapshot> library() const { return snap_; }
    void set_shelf(std::shared_ptr<const ShelfList> s, int64_t now);
    const std::shared_ptr<const ShelfList>& shelf() const { return shelf_; }
    void set_playlists(std::shared_ptr<const PlaylistSet> p, int64_t now);
    void follow_list(const std::string& from, const std::string& to);
    void made_list(const std::string& source);
    void set_favorites(const Favorites* f, int64_t now);
    bool lists_stale(const Player* pl) const;
    void sync_lists(const Player* pl);
    void set_player(const Player* p)
    {
        playing_ = p;
        lit_.update(p, snap_, folders_, list_.get());
    }
    void set_genres(GenreCache* c) { genres_ = c; }
    void set_keys(std::shared_ptr<const KeyTable> k) { keys_ = std::move(k); }
    void set_artists(std::shared_ptr<const AlbumArtistList> l, int64_t now, bool rebuild = true);
    void playing_changed();
    bool on_now_playing() const
    {
        return set_ == HubSet::Music && pivot_ == kListPivot && panes_[pivot_].focus_row() == 0;
    }
    bool new_list_row(int row) const;
    bool on_new_list() const { return new_list_row(panes_[pivot_].focus_row()); }
    const Playlist* focused_list() const;
    const UnreadList* focused_unread() const;

    void render(Canvas& c, int64_t now, bool bare, bool hide_focus, bool covered = false);
    void set_scratch(Surface s, Surface leave = {})
    {
        scratch_ = s;
        motion_.set_panes(s, leave);
    }
    bool scratch_on(const Surface& s) const { return scratch_.px == s.px; }
    static fx clip_top();
    static Rect content_area();
    bool row_thumb(int row, Rect& r, uint32_t& album);
    uint64_t thumb_stamp();
    uint64_t row_thumb_stamp(int row);
    uint64_t row_art_stamp(int row);
#ifndef FD_ALSA
    std::vector<uint32_t> shot_art_albums();
#endif
    bool letter_tile(int row, Rect& r);
    void switch_pivot(int p, int64_t now, int dir = 0);
    void pivot_prepare(int64_t now);
    void keep_leave(int64_t now);
    void pivot_drop() { land(); }
    void unpress_focus(int64_t now) { panes_[pivot_].unpress_focus(now); }
    void drop_unpress()
    {
        for (ListView& p : panes_)
            p.drop_unpress();
    }
    bool pane_covers() const;
    uint64_t pane_art();
    uint64_t pane_base() const;
    uint64_t pane_stamp();
    uint64_t pane_version();
    bool pane_live(int64_t now) const
    {
        (void)now;
        return scan_shown();
    }
    int pivot_rows(int64_t now, Rect* out, int cap) const;
    Thumb pivot_tick(int64_t now);
    PaneGround pivot_ground() const { return PaneGround::page(ui_scheme()); }
    void set_twin(bool on) { twin_ = on; }
    void set_rest(bool on)
    {
        rest_ = on;
        for (ListView& p : panes_)
            p.set_rest(on);
    }
    PivotMotion& pivot_motion() { return motion_; }
    Rect pane_area() const { return content_area(); }
    void to_top(int64_t now);
    void land(bool kept = false);
    bool switching(int64_t now) const { return motion_.active(now); }
    void set_scan(bool scanning, int found);
    void set_fault(ScanFault f)
    {
        if (f != fault_)
            text_changed();
        fault_ = f;
    }
    void set_status(const std::string& s, const std::string& step)
    {
        if (s != status_ || step != card_step_)
            text_changed();
        status_ = s;
        card_step_ = step;
    }
    const std::string& status() const { return status_; }
    bool ready() const { return ready_; }
    void set_ready(bool r)
    {
        if (r != ready_)
            text_changed();
        ready_ = r;
    }
    uint32_t text_rev() const { return text_rev_; }
    int found_shown() const { return scan_shown() ? found_drawn_ : -1; }
    void hold_found(bool on) { found_held_ = on; }
    const std::string& line(int pivot) const;
    std::string next_step() const;
    static std::string empty_line(HubSet set, int pivot);
    bool scanning() const { return scanning_; }
    int found() const { return found_; }
    bool hub_status_shown() const;
    bool scan_shown() const;
    bool scan_stale(int64_t now) const;
    int64_t scan_wake() const;
    Rect update(Canvas& c, int64_t now);
    const HeldRows* rows_owed() const { return rows_drew_ ? &rows_owed_ : nullptr; }
    void rows_rest(int64_t now)
    {
        rows_drawn_.clear();
        panes_[pivot_].touch_rows(rows_drawn_, now);
    }
    void invalidate() { dirty_ = true; }
    bool step(int64_t now);
    bool animating(int64_t now) const;
    bool rest_busy(int64_t now);
    bool content_due(int64_t now) const { return dirty_ || retry_ || scan_stale(now); }
    bool search_row(int r) const { return query_row(r); }
    void press_rows(int64_t now, HeldRows& out) const;
    Rect thumbs_rect(int row, bool cut = true);
    void draw_thumbs(Canvas& c, int row, int ox, int oy, bool cut = true);
    bool cell_glow(int row, int col, bool focused, fx level, GlowRec& g);
    void glow_holes(std::vector<Rect>& out);
    Rect focus_box(int row, int col);
    uint32_t animating_why(int64_t now) const;
    ArtCells& art_cells() { return art_cells_; }
    int64_t drawn_at() const { return drawn_at_; }
    bool idle(int64_t now) const;
    bool in_motion(int64_t now) const;
    bool still(int64_t now) const;
    bool rows_only(int64_t now, bool slid) const;
    uint32_t top_album() const
    {
        const SectionModel* m = models_[kAlbumPivot].get();
        if (set_ != HubSet::Music || !m)
            return kNone;
        Kind k;
        uint32_t idx = kNone;
        for (int r = panes_[kAlbumPivot].first_visible(); r < m->count(); r++)
            for (int c = 0; c < m->cells(r); c++)
                if (m->item(r, c, k, idx) && k == Kind::Album)
                    return idx;
        return kNone;
    }

    Act event(const Event& e, int64_t now);
    bool pad(PadKey k, int64_t now);
    bool header_hit(fx x, fx y) const { return chrome_.header_hit(x, y); }
    const Chrome& chrome() const { return chrome_; }
    bool pressed_item() const;
    void cancel_touch()
    {
        touch_content_ = false;
        touch_x_ = touch_y_ = INT32_MIN / 2;
        panes_[pivot_].cancel();
        for (ListView& p : panes_)
            for (int k = 0; k < 2; k++)
                p.glow_at(k).clear();
    }
    void hold_presses(int64_t now) { panes_[pivot_].hold_presses(now); }
    bool presses_rest(int64_t now) const
    {
        for (const ListView& p : panes_)
            if (!p.presses().rest(now))
                return false;
        return true;
    }
    DrawMark draw_mark() const
    {
        return {thumb_, fade_, drawn_at_, scan_at_, drawn_off_, found_drawn_, dirty_, retry_};
    }
    void set_draw_mark(const DrawMark& m)
    {
        thumb_ = m.thumb;
        fade_ = m.fade;
        drawn_at_ = m.at;
        scan_at_ = m.scan;
        drawn_off_ = m.off;
        found_drawn_ = m.found;
        dirty_ = m.dirty;
        retry_ = m.retry;
    }
    int64_t press_due(int64_t now) const { return panes_[pivot_].press_due(now); }
    void reset_presses()
    {
        for (ListView& p : panes_)
            p.reset_presses();
    }
    void key_down(int64_t now)
    {
        if (motion_.active(now))
            land(motion_.kept());
        if (!scan_shown())
            panes_[pivot_].key_down(now);
    }
    void key_up(int64_t now) { panes_[pivot_].key_up(now); }
    void leave_tiles()
    {
        for (ListView& p : panes_)
            tiles_.leave(&p);
    }
    int pivot() const { return pivot_; }
    bool whole_songs() const { return set_ == HubSet::Music && pivot_ == kSongPivot; }
    void set_lists(bool on);
    bool lists_on() const { return lists_on_; }
    int shown_of(int p) const { return lists_gone() && p > kListPivot ? p - 1 : p; }
    int pivot_at(int shown) const { return lists_gone() && shown >= kListPivot ? shown + 1 : shown; }
    void set_pivot(int p);
    void open_first(int64_t now, int p = -1);
    int search_pivot() const
    {
        if (set_ != HubSet::Music)
            return -1;
        return pivot_ == kArtistPivot  ? kSearchArtistPivot
               : pivot_ == kAlbumPivot ? kSearchAlbumPivot
                                       : kSearchSongPivot;
    }
    ListView& pane() { return panes_[pivot_]; }
    const SectionModel* model() const { return models_[pivot_].get(); }
    const Playing& lit() const { return lit_; }
    ThumbFade& thumb_fade() { return fade_; }
    const ThumbFade& thumb_fade() const { return fade_; }
    Thumb rest_thumb(int64_t now) { return thumb(now); }

    void warm(std::vector<WarmText>& out);
    void warm_playing(std::vector<WarmText>& out) const;
    std::vector<int> warm_order() const;
    void warm_pivot(int p, std::vector<WarmText>& out);
    static void warm_track(Fonts& f, const std::string& title, const std::string& artist, const std::string& album,
                           std::vector<WarmText>& out);

    void sections(bool avail[kSectionCount]) const;
    int focus_section() const;
    int section_of(int row) const;
    void jump(int section, int64_t now);
    void warm_jump(int section, std::vector<WarmText>& out);
    bool letter_pressed() const;
    bool query_pressed() const;
    bool selection(std::vector<uint32_t>& tracks, uint32_t& start) const;
    bool target(Kind& k, uint32_t& index) const;
    bool opens(Kind& k, uint32_t& index) const;
    bool grid_tile(Rect& r, uint32_t& album, fx& press, int64_t now);
    void hide_tile(uint32_t album) { hidden_ = album; }
    void prewarm(int64_t now);
    void list_paint(Canvas& c, int64_t now) { draw_content(c, now, false, false); }
    Rect list_clip() const
    {
        Rect a = content_area();
        a.y0 -= px(tok::focus_border);
        return a;
    }
    void list_live(int64_t now);
    bool cell_rects(int row, int col, Rect& tile, Rect& title);

private:
    void warm_rows(int p, int r0, int r1, std::vector<WarmText>& out);
    int jump_span(int section, pos64& start, pos64& to);
    void draw_content(Canvas& c, int64_t now, bool hide_focus, bool covered);
    void tile_tail(const AskRows& asks, bool grid, bool rows, int64_t now);
    void grid_bottom(int last, int n);
    void draw_motion(Canvas& c, int64_t now);
    void pivot_band(int64_t now);
    void leave(int64_t now);
    Thumb thumb(int64_t now);
    void draw_row_thumbs(Canvas& c, const Row& r, int top, int64_t now, int& rank, fx press);
    void draw_grid_row(Canvas& c, const Row& r, int top, int row, bool hide_focus, int64_t now, int rank,
                       uint32_t hidden);
    std::vector<GlowRec> glows_;
    std::vector<Rect> glow_holes_;
    ArtCells art_cells_;
    bool grid_pivot(int p) const { return p == album_pivot(); }
    const char* pane_name(int p) const;
    bool boxed() const { return set_ == HubSet::Search && box_; }
    bool query_row(int r) const { return boxed() && r == 0; }
    int hit_rows(int p) const;
    bool grid_row(int r, bool grid) const { return grid && !query_row(r); }
    static bool thumbs_row(const Row& r, bool grid) { return !grid && r.kind == Row::Item && r.thumbs; }
    static bool grid_art(const Cell& c, bool ranked) { return ranked && !c.letter && c.album != kNone; }
    template <class F> void each_row_thumb(const Row& r, F&& f);
    template <class F> void each_art(F&& f, const AskRows& asks = {});
    void draw_text(Canvas& c, const TextStyle& st, const std::string& s, int x64, int base, int a, Rect clip,
                   const Zoom& z, uint32_t color);
    void draw_hint(Canvas& c, const std::string& s, int base, Rect clip, size_t k = 0);

    Fonts& fonts_;
    TileCache& tiles_;
    GlyphCache& glyphs_;
    HubSet set_;
    bool box_;
    std::shared_ptr<const SearchHits> hits_;
    std::string query_;
    uint64_t keep_[kPivots] = {};
    bool kept_ = false;
    std::shared_ptr<const Snapshot> snap_;
    std::shared_ptr<const ShelfList> shelf_;
    std::shared_ptr<const PlaylistSet> lists_;
    std::shared_ptr<const Folders> folders_;
    uint32_t folder_ = 0, hidden_ = kNone;
    const Player* player_ = nullptr;
    const Player* playing_ = nullptr;
    Playing lit_;
    const Favorites* favs_ = nullptr;
    GenreCache* genres_ = nullptr;
    std::shared_ptr<const KeyTable> keys_;
    bool rows_ahead() const;
    std::shared_ptr<const AlbumArtistList> artists_, list_;
    uint32_t slots_ = 0, fav_rev_ = 0;
    std::string origin_;
    std::unique_ptr<SectionModel> models_[kPivots];
    ListView panes_[kPivots];
    int pivot_ = 0;
    bool lists_on_ = true;
    bool lists_gone() const { return set_ == HubSet::Music && !lists_on_; }
    struct FolderLevel {
        pos64 place;
        uint64_t key;
    };
    std::vector<FolderLevel> levels_;
    void show_folder(uint32_t d, uint32_t focus, int64_t now, const FolderLevel* at = nullptr);
    std::unique_ptr<SectionModel> artist_model(std::shared_ptr<const SearchHits> h) const;
    std::unique_ptr<SectionModel> wrap_query(std::unique_ptr<SectionModel> m) const;
    void measure(const char* word);
    bool skip_label(int64_t now);
    bool on_label(int row) const;
    void build(int64_t now, const uint64_t* keys = nullptr);
    void text_changed()
    {
        text_rev_++;
        dirty_ = true;
    }

    Chrome chrome_;
    PivotMotion motion_;
    bool scanning_ = false, ready_ = false, found_held_ = false;
    ScanFault fault_{};
    uint32_t text_rev_ = 0;
    int found_ = 0, found_drawn_ = -1;
    std::string status_;
    int64_t scan_at_ = -1000000;
    Surface scratch_;
    int from_pivot_ = 0;
    Thumb thumb_, from_thumb_;
    HeldRows rows_drawn_, rows_owed_;
    bool rows_drew_ = false;
    ThumbFade fade_;
    bool dirty_ = true, retry_ = false;
    int64_t drawn_at_ = -1;
    pos64 drawn_off_ = 0, grid_off_ = 0;
    bool grid_up_ = false, bottom_said_ = false, twin_ = false, rest_ = false;
    bool touch_content_ = false;
    fx touch_x_ = INT32_MIN / 2, touch_y_ = INT32_MIN / 2;
    LineEdges title_edge_[2];
    mutable std::string line_;
    std::string card_step_;
    std::string hint_s_[2];
    TextBlock hint_b_[2];
    int hint_px_[2] = {};
    bool hint_ready_[2] = {};
};

}
