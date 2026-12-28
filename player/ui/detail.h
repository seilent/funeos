#pragma once
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "../core/input.h"
#include "../core/press.h"
#include "../gfx/canvas.h"
#include "../gfx/font.h"
#include "../gfx/glyph.h"
#include "../gfx/shape.h"
#include "../gfx/wrap.h"
#include "../lib/index.h"
#include "../lib/scan.h"
#include "../lib/shelf.h"
#include "list.h"
#include "marks.h"
#include "pageid.h"
#include "pagemove.h"
#include "player.h"
#include "playing.h"
#include "rows.h"
#include "size.h"
#include "tiles.h"

namespace fd {

constexpr const char* kNotOnCard = "not on the card";

struct ArtistLay {
    fx name_right, ring_top, label_x, label_y, rows_top, list_x, block_right;
};

constexpr ArtistLay artist_lay()
{
    const bool land = landscape();
    ArtistLay l{};
    l.name_right = land ? tok::hubEdge + tok::detailNameWLand : tok::canvasW;
    l.ring_top = land ? tok::detailRingTopLand : tok::detailRingTop;
    l.label_x = land ? tok::detailLabelXLand : tok::hubEdge;
    l.label_y = land ? tok::detailLabelBaselineLand : tok::detailLabelBaseline;
    l.rows_top = land ? tok::detailRowsTopLand : tok::detailRowsTop;
    l.list_x = land ? tok::detailListXLand : 0;
    l.block_right = land ? tok::detailListXLand : tok::canvasW;
    return l;
}

struct AlbumLay {
    fx art_top, text_x, artist_y, title_y, rows_x, rows_top, header_right;
    bool docks;
};

constexpr AlbumLay album_lay()
{
    const bool land = landscape();
    AlbumLay l{};
    l.art_top = land ? tok::albumArtTopLand : tok::albumArtTop;
    l.text_x = land ? tok::albumTextXLand : tok::edge;
    l.artist_y = land ? tok::albumArtistBaselineLand : tok::npTextTop;
    l.title_y = land ? tok::albumTitleBaselineLand : tok::npAlbumBaseline;
    l.rows_x = land ? tok::albumRowsXLand : 0;
    l.rows_top = land ? tok::albumRowsTopLand : tok::albumRowsTop;
    l.header_right = land ? tok::albumTextXLand - tok::statusGap : tok::canvasW;
    l.docks = !land;
    return l;
}

class TrackRows : public ListModel {
public:
    std::shared_ptr<const Snapshot> s;
    std::vector<uint32_t> tracks;
    enum class Mode : uint8_t { List, Album, Artist } mode = Mode::List;
    const Player* player = nullptr;
    int spot = -1;
    uint32_t spot_ms = 0;
    std::shared_ptr<const BookToc> toc;
    std::shared_ptr<const TocPages> pages;
    int count() const override { return toc ? (int)toc->rows.size() : (int)tracks.size(); }
    void fill(int row, Row& out) const override;
    uint64_t key(int row, int) const override { return toc ? (uint64_t)row : s->track(tracks[row]).id >> 1; }
    bool find(uint64_t key, int& row, int& col) const override;
};

class AlbumRows : public ListModel {
public:
    std::shared_ptr<const Snapshot> s;
    std::vector<uint32_t> albums;
    const Playing* lit = nullptr;
    int count() const override { return (int)albums.size(); }
    void fill(int row, Row& out) const override;
    uint64_t key(int row, int) const override;
    bool find(uint64_t key, int& row, int& col) const override;
};

extern const char* const kArtistRingGlyphs[3];
extern const fx kArtistRingX[3];
extern const char* const kAlbumRingGlyphs[3];
extern const fx kAlbumRingX[3];

void draw_detail_ring(Canvas& c, GlyphCache& g, const char* glyph, int cx, int cy, int size, bool focused, fx lit,
                      int alpha = 256);

struct TileText {
    TextStyle ts;
    std::string name;
    std::vector<std::pair<size_t, size_t>> rows;
    std::vector<std::string> lines;
    std::vector<int> ys;
    size_t n = 0;
    int x64 = 0;
    Rect clip;
    fx hi = 0, lo = 0;
    bool steps = true, glows = true, plain = true;

    void reset()
    {
        ts = {};
        n = 0;
        x64 = 0;
        clip = {};
        hi = lo = 0;
        steps = glows = plain = true;
    }
};

void tile_glow_text(const TileText& t, std::vector<GlowText>& out);

struct RingRow {
    const char* const* glyphs = nullptr;
    const fx* xs = nullptr;
    int count = 0;
    bool lefts = true, on = false;
    int ring = 0, touch = -1;
    static constexpr int kRings = 3;
    Press press[kRings];

    int cx(int i, int size) const { return lefts ? px(xs[i]) + size / 2 : px(xs[i]); }
    void box_x(int i, fx& x0, fx& x1) const;
    void box_y(fx& y0, fx& y1) const;
    int hit(fx sx) const;
    int hit(fx x, fx y) const;
    void draw(Canvas& c, GlyphCache& g, int cy, int size, int focused, int64_t now, bool lit, int a256 = 256);
    void draw_press(Canvas& c, GlyphCache& g, int cy, int size, int64_t now, int a256);
    bool pressing(int64_t now) const;
    int lit_row(int cy, int size, int focus, int64_t now, RingAt* at, fx* lit, int cap) const;
    RingAt ring_at(int i, int cy, int size, int focus) const;
    void shown(int64_t now);
    int64_t due(int64_t now, int64_t w) const;
    bool rest(int64_t now) const;
    void hold(int64_t now);
    void drop();
    void reset();
    void untap(int64_t now);
    void key_up(int64_t now);
    void turn(int to, bool key, int64_t now);
};

struct HeaderBox {
    int x0 = 0, x1 = 0;
    fx y1 = 0;

    bool hit(fx x, fx y) const
    {
        int64_t x64 = (int64_t)to_px(x) >> 10;
        return y < y1 && x64 >= x0 && x64 < x1;
    }
#if FD_DEVCTL
    Rect rect() const { return {(x0 + 63) >> 6, 0, (x1 + 63) >> 6, -fx_floor(-to_px(y1))}; }
#endif
};

class DetailPage {
public:
    enum class Act { None, Back, Open, Play, Add, Shuffle, Jump, PlayAlbum };

    DetailPage(Fonts& f, TileCache& t, GlyphCache& g) : fonts_(f), tiles_(t), glyphs_(g)
    {
        lift_ys_.reserve(kRunReserve);
        kept_tile_.lines.reserve((size_t)(tok::detailTitleLines >> kFxBits));
        kept_tile_.ys.reserve((size_t)(tok::detailTitleLines >> kFxBits));
    }
    virtual ~DetailPage() = default;
    virtual void render(Canvas& c, int64_t now, bool bare, bool hide_focus, bool covered = false) = 0;
    virtual void set_library(std::shared_ptr<const Snapshot> s, int64_t now) = 0;
    virtual void release(int64_t now) { (void)now; }
    virtual Act event(const Event& e, int64_t now) = 0;
    virtual bool selection(std::vector<uint32_t>& tracks, uint32_t& start) const = 0;
    virtual ListView& pane() = 0;
    virtual const ListView& pane() const = 0;
    Rect update(Canvas& c, int64_t now);
    virtual bool step(int64_t now) { return pane().step(now); }
    bool animating(int64_t now) const;
    virtual bool idle(int64_t now) const;
    virtual bool still(int64_t now) const;
    virtual bool in_motion(int64_t now) const;
    virtual bool held(int64_t now, HeldRows* out) const;
    virtual bool rows_local() const { return false; }
    const HeldRows* rows_owed() const { return rows_drew_ ? &rows_owed_ : nullptr; }
    void rows_rest(int64_t now)
    {
        rows_drawn_.clear();
        pane().touch_rows(rows_drawn_, now);
    }
    Rect body() const { return content_rect(); }
    void press_rows(int64_t now, HeldRows& out) const
    {
        HeldRows drawn = rows_drawn_;
        pane().owe_rows(drawn, content_rect(), out, now);
    }
    void invalidate() { dirty_ = true; }
    void to_top(int64_t now)
    {
        if (pane().to_top(now))
            dirty_ = true;
    }
    virtual void set_bottom(fx b)
    {
        pane().set_bottom(b);
        dirty_ = true;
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
    virtual void playing_changed()
    {
        pane().invalidate();
        dirty_ = true;
    }
    uint32_t target() const { return target_; }
    virtual void leave_bands(std::vector<Rect>& r, std::vector<Part>& p) const
    {
        (void)r;
        (void)p;
    }
    virtual Rect act_press(Canvas& c, int64_t now)
    {
        (void)c;
        (void)now;
        return {};
    }
    virtual bool pressed_item() const { return touch_list_ && pane().pressed_row() >= 0; }
#if FD_DEVCTL
    bool touch_held() const { return touch_down_; }
    fx touch_down_y() const { return touch_y_; }
#endif
    virtual void cancel_touch()
    {
        touch_list_ = touch_down_ = false;
        pane().cancel();
    }
    virtual bool pressing(int64_t now) const
    {
        (void)now;
        return false;
    }
    virtual bool page_moving(int64_t now) const
    {
        (void)now;
        return false;
    }
    virtual bool pane_moving(int64_t now) const
    {
        (void)now;
        return false;
    }
    virtual uint64_t row_art(int row)
    {
        (void)row;
        return 0;
    }
    virtual bool tile_rows() const { return false; }
    virtual bool row_steps() const { return true; }
    virtual bool tile_text(int row, int top, int64_t now, TileText& t)
    {
        (void)row;
        (void)top;
        (void)now;
        (void)t;
        return false;
    }
    virtual bool cell_glow(int row, int col, bool focused, fx level, GlowRec& g)
    {
        (void)row;
        (void)col;
        (void)focused;
        (void)level;
        (void)g;
        return false;
    }
    virtual void glow_holes(std::vector<Rect>& out) { out.clear(); }
    virtual bool search_row(int row) const
    {
        (void)row;
        return false;
    }
    virtual int ring_press(int64_t now, int focus, RingAt* at, fx* lit, int cap)
    {
        (void)now;
        (void)focus;
        (void)at;
        (void)lit;
        (void)cap;
        return 0;
    }
    virtual bool row_ring(int row, bool focused, RingAt& at)
    {
        (void)row;
        (void)focused;
        (void)at;
        return false;
    }
    virtual bool focus_ring(int row, RingAt& at)
    {
        (void)row;
        (void)at;
        return false;
    }
    virtual bool ring_presses_rest(int64_t now) const
    {
        (void)now;
        return true;
    }
    virtual int ring_focus() const { return -1; }
    virtual Rect ring_area() const { return {}; }
    virtual void rings_shown(int64_t now) { (void)now; }
    virtual void hold_presses(int64_t now) { pane().hold_presses(now); }
    virtual bool presses_rest(int64_t now) const { return pane().presses().rest(now); }
    virtual int64_t press_due(int64_t now) const { return pane().press_due(now); }
    virtual void key_down(int64_t now) { pane().key_down(now); }
    virtual void key_up(int64_t now) { pane().key_up(now); }
    virtual void reset_presses() { pane().reset_presses(); }
    ThumbFade& thumb_fade() { return fade_; }
    const ThumbFade& thumb_fade() const { return fade_; }
    bool rest_busy(int64_t now)
    {
        return pane().moving() || pane_moving(now);
    }
    bool content_due(int64_t now) const
    {
        (void)now;
        return dirty_ || retry_ || ring_flip_ || !rows_due_.empty();
    }
    bool take_ring_flip()
    {
        bool f = ring_flip_;
        ring_flip_ = false;
        return f;
    }
    Thumb rest_thumb(int64_t now) { return thumb(now); }
    ArtCells& art_cells() { return art_cells_; }
    DrawMark draw_mark() const { return {thumb_, fade_, drawn_at_, 0, drawn_off_, -1, dirty_, retry_}; }
    void set_draw_mark(const DrawMark& m)
    {
        thumb_ = m.thumb;
        fade_ = m.fade;
        drawn_at_ = m.at;
        drawn_off_ = m.off;
        dirty_ = m.dirty;
        retry_ = m.retry;
    }
    void set_twin(bool on) { twin_ = on; }
    void set_rest(bool on)
    {
        rest_ = on;
        pane().set_rest(on);
    }
    void list_paint(Canvas& c, int64_t now) { draw_content(c, now, false, false); }
    Rect list_clip() const { return content_rect(); }
    virtual void list_live(int64_t now) { (void)now; }

protected:
    virtual void draw_content(Canvas& c, int64_t now, bool hide_focus, bool covered) = 0;
    virtual Rect content_rect() const = 0;
    virtual Thumb thumb(int64_t now)
    {
        Thumb t = status_.empty() ? thumb_of(pane()) : Thumb{};
        fade_.track(t, pane().moving(), now);
        return t.faded(fade_.at(now));
    }
    Thumb thumb_step(int64_t now)
    {
        if (!twin_)
            thumb_ = thumb(now);
        return thumb_;
    }
    void paint_thumb(Canvas& c, int64_t now)
    {
        if (twin_)
            return;
        PageInk ink(c, InkRole::Plane, kPgScroll);
        draw_thumb(c, thumb_step(now));
    }
    virtual Rect draw_press(Canvas& c, int64_t now)
    {
        (void)c;
        (void)now;
        return {};
    }
    void draw_ring(Canvas& c, const char* glyph, int cx, int cy, int size, bool focused, fx lit = 0);
    Act list_touch(const Event& e, int64_t now, int& row);
    void draw_card_status(Canvas& c, const ListView& l);
    void draw_line(Canvas& c, pos64 top, const std::string& text, int view = 0);
    void wrap_tile(TileText& t, std::string_view name, int w64);
    bool lift_tile(TileText& t, int top);
    bool draw_tile_line(Canvas& c, const TileText& t, size_t i, int a, uint32_t rgb);
    const std::vector<GlowText>& glow_text(const TileText& t);

    void text_changed()
    {
        text_rev_++;
        dirty_ = true;
    }

    Fonts& fonts_;
    TileCache& tiles_;
    GlyphCache& glyphs_;
    std::shared_ptr<const Snapshot> snap_;
    std::string status_, card_step_, step_s_;
    TextBlock step_b_;
    int step_px_ = 0;
    bool step_ready_ = false;
    bool ready_ = false, dirty_ = true, retry_ = false, twin_ = false, rest_ = false, ring_flip_ = false;
    uint32_t text_rev_ = 0;
    int64_t drawn_at_ = -1;
    pos64 drawn_off_ = 0;
    Thumb thumb_, from_thumb_;
    ThumbFade fade_;
    HeldRows rows_drawn_, rows_owed_, rows_due_;
    ArtCells art_cells_;
    bool rows_drew_ = false;
    bool touch_list_ = false, touch_down_ = false;
    fx touch_x_ = 0, touch_y_ = 0;
    uint32_t target_ = kNone;
    std::vector<GlyphRun> lift_runs_;
    std::vector<int> lift_ys_;
    std::vector<std::string> lift_words_;
    std::vector<GlowText> lift_glow_;
    TileText kept_tile_;
};

class ArtistPage : public DetailPage {
public:
    static constexpr bool kRestFrame = true;
    ArtistPage(Fonts& f, TileCache& t, GlyphCache& g) : DetailPage(f, t, g) {}
    bool header_hit(fx x, fx y) const { return chrome_.header_hit(x, y); }
    const Chrome& chrome() const { return chrome_; }
    Rect name_band() const;
    void name_prev(Rect r) { name_prev_ = r; }
    void start();
    void open(std::shared_ptr<const Snapshot> s, uint32_t artist, int64_t now, bool homed = false);
    void head(bool homed);
    bool homed() const { return homed_; }
    void set_library(std::shared_ptr<const Snapshot> s, int64_t now) override;
    void set_artists(std::shared_ptr<const AlbumArtistList> l, int64_t now, bool reload = true);
    void release(int64_t now) override;
    void render(Canvas& c, int64_t now, bool bare, bool hide_focus, bool covered = false) override;
    Act event(const Event& e, int64_t now) override;
    bool pad(PadKey k, int64_t now);
    bool selection(std::vector<uint32_t>& tracks, uint32_t& start) const override;
    void set_bottom(fx b) override
    {
        for (ListView& p : panes_)
            p.set_bottom(b);
        dirty_ = true;
    }
    ListView& pane() override { return panes_[pivot_]; }
    const ListView& pane() const override { return panes_[pivot_]; }
    bool page_moving(int64_t now) const override { return motion_.active(now) || chrome_.moving(now); }
    bool pane_moving(int64_t now) const override { return motion_.active(now); }
    uint64_t row_art(int row) override;
    bool tile_rows() const override { return pivot_ == 0; }
    bool row_steps() const override { return !rings_.on; }
    bool tile_text(int row, int top, int64_t now, TileText& t) override;
    bool cell_glow(int row, int col, bool focused, fx level, GlowRec& g) override;
    void glow_holes(std::vector<Rect>& out) override;
    int ring_press(int64_t now, int focus, RingAt* at, fx* lit, int cap) override;
    bool row_ring(int row, bool focused, RingAt& at) override;
    bool focus_ring(int row, RingAt& at) override { return pivot_ == 0 && row_ring(row, true, at); }
    bool ring_presses_rest(int64_t now) const override { return rings_.rest(now); }
    int ring_focus() const override { return rings_.on ? rings_.ring : -1; }
    void rings_shown(int64_t now) override { rings_.shown(now); }
    int pivot() const { return pivot_; }
    bool rows_local() const override { return pivot_ == 1; }
    void set_pivot(int p);
    void restore(int pivot, pos64 off, int focus, int64_t now);
    void switch_pivot(int p, int64_t now, int dir = 0);
    void land(bool kept = false);
    void leave_tiles()
    {
        for (ListView& p : panes_)
            tiles_.leave(&p);
    }
    void set_scratch(Surface s, Surface leave = {})
    {
        scratch_ = s;
        motion_.set_panes(s, leave);
    }
    void pivot_prepare(int64_t now);
    void keep_leave(int64_t now);
    void pivot_drop() { land(); }
    void unpress_focus(int64_t now)
    {
        if (was_ring_ >= 0) {
            rings_.on = was_on_;
            rings_.ring = was_ring_;
            was_ring_ = -1;
            dirty_ = true;
        }
        pane().unpress_focus(now);
    }
    void drop_unpress()
    {
        was_ring_ = -1;
        for (ListView& p : panes_)
            p.drop_unpress();
    }
    uint64_t pane_art();
    uint64_t pane_base() const;
    uint64_t pane_stamp();
    uint64_t pane_version();
    bool pane_live(int64_t now) const
    {
        (void)now;
        return false;
    }
    int pivot_rows(int64_t now, Rect* out, int cap) const;
    Thumb pivot_tick(int64_t now);
    PaneGround pivot_ground() const { return PaneGround::flat(palette(ui_scheme()).bg); }
    PivotMotion& pivot_motion() { return motion_; }
    Rect pane_area() const { return content_rect(); }
    bool idle(int64_t now) const override { return DetailPage::idle(now) && !motion_.active(now) && !chrome_.moving(now); }
    bool still(int64_t now) const override
    {
        return DetailPage::still(now) && !motion_.active(now) && !chrome_.moving(now);
    }
    bool on_rings() const { return rings_.on; }
    int ring() const { return rings_.ring; }
    bool rings_rest(int64_t now) const { return rings_.rest(now); }
    uint32_t artist() const { return artist_; }
    uint64_t key() const { return key_; }
    bool all_tracks(std::vector<uint32_t>& out) const;
    void set_player(const Player* p)
    {
        songs_.player = p;
        lit_.update(p, snap_, nullptr);
    }
    void playing_changed() override
    {
        lit_.update(songs_.player, snap_, nullptr);
        panes_[0].invalidate();
        panes_[1].invalidate();
        dirty_ = true;
    }
    bool pressed_item() const override { return rings_.touch >= 0 || DetailPage::pressed_item(); }
    void untap(int64_t now)
    {
        rings_.untap(now);
        pane().untap(now);
    }
    void cancel_touch() override
    {
        rings_.drop();
        DetailPage::cancel_touch();
        for (ListView& p : panes_)
            for (int k = 0; k < 2; k++)
                p.glow_at(k).clear();
    }
    bool pressing(int64_t now) const override;
    void hold_presses(int64_t now) override
    {
        rings_.hold(now);
        DetailPage::hold_presses(now);
    }
    bool presses_rest(int64_t now) const override
    {
        return rings_.rest(now) && panes_[0].presses().rest(now) && panes_[1].presses().rest(now);
    }
    void reset_presses() override
    {
        rings_.reset();
        panes_[0].reset_presses();
        panes_[1].reset_presses();
        key_held_ = false;
    }
    int64_t press_due(int64_t now) const override;
    void key_down(int64_t now) override;
    void key_up(int64_t now) override;
    const Press& press(int i) const { return rings_.press[i]; }
    bool row_target(Kind& k, uint32_t& index) const;
    void hide_tile(uint32_t album, bool ring = false)
    {
        hidden_ = album;
        hidden_ring_ = ring;
    }
    int album_row(uint32_t album) const;
    uint32_t album_at(int row) const
    {
        return pivot_ == 0 && row >= 0 && row < (int)albums_.albums.size() ? albums_.albums[(size_t)row] : kNone;
    }
    bool album_art_rect(int row, Rect& r) const;
    bool draw_name(Canvas& c, int dy, int dx = 0);
    int name_dy(int* top = nullptr) const;
    void ring_spot(int& x, int& y, int& r) const;
#if FD_DEVCTL
    bool ring_pane(const ListView& v) const { return &v == &panes_[0]; }
    int ring_at(fx x, fx y) const { return y >= kept_u(tok::detailRowsTop) ? -1 : rings_.hit(x, y); }
    int ring_pressed() const { return touch_down_ && !touch_list_ ? rings_.touch : -1; }
    const RingRow& ring_row() const { return rings_; }
#endif
    int block_bands(Rect* out, int cap) const;
    Rect name_prev_{};
    Rect ring_band() const;
    Rect ring_area() const override;
    bool block_draw(Canvas& c, bool focused);
    uint64_t block_version() const;
    uint64_t focus_version() const { return stamp_mix({block_version(), (uint64_t)rings_.ring}); }
    bool block_focus_moves() const
    {
        const ListModel* m = panes_[1 - pivot_].model();
        return !m || m->count() == 0;
    }
    void leave_bands(std::vector<Rect>& r, std::vector<Part>& p) const override;
    Rect act_press(Canvas& c, int64_t now) override;
    void list_live(int64_t now) override;

protected:
    void draw_content(Canvas& c, int64_t now, bool hide_focus, bool covered) override;
    Rect content_rect() const override;
    Rect draw_press(Canvas& c, int64_t now) override;
    Thumb thumb(int64_t now) override { return motion_.thumb(from_thumb_, DetailPage::thumb(now), now); }

private:
    void load(uint32_t artist);
    void tile_tail(const AskRows& asks, int64_t now);
    void draw_rings(Canvas& c, int64_t now, bool hide_focus);
    void block_rings(Canvas& c, int dy, bool focused);
    bool album_text(uint32_t album, int top, TileText& t);
    void draw_album_row(Canvas& c, uint32_t album, int top, int row, int64_t now, bool focused, int rank, fx frame,
                        uint32_t hidden, fx ring_lit);
    std::vector<GlowRec> glows_;
    std::vector<Rect> glow_holes_;
    Act activate();
    void draw_motion(Canvas& c, int64_t now);
    void pivot_band(int64_t now);
    void leave(int64_t now);
    std::string name_line() const;

    LineEdges name_edge_;
    Chrome chrome_;
    bool homed_ = false;
    PivotMotion motion_;
    Surface scratch_;
    int from_pivot_ = 0;
    uint32_t artist_ = kNone, hidden_ = kNone;
    bool hidden_ring_ = false;
    uint64_t key_ = 0;
    std::shared_ptr<const AlbumArtistList> list_;
    Playing lit_{false};
    AlbumRows albums_;
    TrackRows songs_;
    ListView panes_[2];
    int pivot_ = 0;
    RingRow rings_{kArtistRingGlyphs, kArtistRingX, 3, true, true};
    bool was_on_ = true;
    int was_ring_ = -1;
    bool key_held_ = false;
    pos64 rows_off_ = 0;
    bool rows_up_ = false;
};

enum class AlbumRaster : uint8_t {
    StrokeIdle,
    StrokeFocused,
    GlyphPlay,
    GlyphPlus,
    GlyphShuffle,
    PressComposite,
    Lines,
    Count
};

struct AlbumQuads {
    int pane_y = 0, rings = 3;
    Rect rows_clip, press_clip;
    int ring_a = 0, ring_cy = 0, ring_cx[3] = {}, focused = -1, glyph_a[3] = {};
    int press_ring = -1, press_a = 0;
    bool press_focused = false, rows_focus = true;
    Rect art;
    int art_tile = 0, lines_x = 0, lines_y = 0;
    Rect lines_clip;
};

class AlbumBody : public DetailPage {
public:
    static constexpr fx kShrink = tok::tileL - tok::tileS;
    static constexpr fx kDockX = tok::albumArtX + tok::tileS + tok::tileLGutter;
    static constexpr fx kDock = tok::albumArtTop - tok::npTextTop + fx_mul(tok::capHeight, tok::type_npArtist_size);
    AlbumBody(Fonts& f, TileCache& t, GlyphCache& g) : DetailPage(f, t, g) {}
    virtual PageId body_page() const = 0;
    virtual uint64_t body_id() const = 0;
    virtual const char* word() const { return "albums"; }
    virtual bool has_rings() const = 0;
    virtual int playing_row() const = 0;
    virtual int spot_row() const { return -1; }
    virtual uint32_t spot_rev() const { return 0; }
    virtual const Image* art_held(int side, uint32_t& gen, bool touch) = 0;
    void render(Canvas& c, int64_t now, bool bare, bool hide_focus, bool covered = false) override;
    Act event(const Event& e, int64_t now) override;
    HeaderBox header_box() const;
    bool header_hit(fx x, fx y) const;
    bool head_hit(fx x, fx y) const;
    bool art_hit(fx x, fx y) const;
    Rect art_rect() const;
    Rect lines_rect() const;
#if FD_DEVCTL
    bool header_pressed() const { return touch_down_ && !touch_list_ && header_hit(touch_x_, touch_y_); }
    bool art_touched() const { return art_touch_; }
    bool head_touched() const { return head_touch_; }
    const RingRow& ring_row() const { return rings_; }
#endif
    void hide_art(bool on) { no_art_ = on; }
    pos64 dock() const { return std::clamp<pos64>(pane().lift() - kept_u(kShrink), 0, kept_u(kDock)); }
    pos64 art_side() const { return (pos64)kept_u(tok::tileL) - std::min<pos64>(pane().lift(), kept_u(kShrink)); }
    pos64 art_top() const { return (pos64)kept_u(album_lay().art_top) - dock(); }
    pos64 text_rise() const;
    pos64 text_x() const;
    pos64 rows_top() const { return art_top() + art_side() + kept_u(tok::albumRowsGap); }
    int ring_top_px() const { return px64((pos64)kept_u(tok::albumRowsTop) - pane().top()) + pane().view_px(); }
    pos64 ring_bottom() const { return (pos64)pane().top() - pane().offset(); }
    pos64 ring_fade_start() const
    {
        return std::max<pos64>(0, (pos64)kept_u(tok::albumRowsTop + tok::detailBlockRing) - content_bottom());
    }
    int ring_alpha() const;
    bool ring_box_y(pos64& y0, pos64& y1) const;
    int ring_hit(fx x, fx y) const;
    bool ring_px(int i, int& x, int& y) const;
    Rect ring_area() const override;
    void raster_size(AlbumRaster r, int& w, int& h);
    bool paint_raster(AlbumRaster r, Canvas& c, Rect at, int ring = -1, bool focused = false);
    AlbumQuads quads(int64_t now, bool hide_focus = false, bool covered = false);
    struct Look {
        int rest = -1, step = -1;
        fx mix = 0;
        bool rings = false;
    };
    bool paint_rows(Canvas& c, int y0, int y1, int at, int64_t now, const Look& look, bool focus_shown = true);
    Rect rows_clip() const { return {0, px64(rows_top()), kPortraitW, px(content_bottom())}; }
    Thumb album_thumb(int64_t now) { return thumb_step(now); }
    int rows_reach() const;
    const Image* art_tile(bool& shown, bool large_first = false);
    uint64_t rows_base_version() const;
    uint64_t rows_version() const;
    bool moving(int64_t now) const;
    uint64_t raster_version() const;
    uint64_t press_version(int ring, bool focused) const;
    bool on_rings() const { return rings_.on; }
    int ring() const { return rings_.ring; }
    bool rings_rest(int64_t now) const { return rings_.rest(now); }
    const Press& ring_press(int i) const { return rings_.press[i]; }
    bool step(int64_t now) override;
    bool pressed_item() const override { return rings_.touch >= 0 || head_touch_ || DetailPage::pressed_item(); }
    bool head_pressed() const { return head_touch_ || head_sheet_; }
    void untap(int64_t now)
    {
        rings_.untap(now);
        pane().untap(now);
    }
    void cancel_touch() override
    {
        rings_.drop();
        head_sheet_ = head_sheet_ || head_touch_;
        head_touch_ = head_drag_ = false;
        DetailPage::cancel_touch();
    }
    bool pressing(int64_t now) const override { return ring_alpha() == 256 && rings_.pressing(now); }
    int ring_press(int64_t now, int focus, RingAt* at, fx* lit, int cap) override;
    bool ring_presses_rest(int64_t now) const override { return rings_.rest(now); }
    bool row_steps() const override { return !rings_.on; }
    int ring_focus() const override { return rings_.on ? rings_.ring : -1; }
    void rings_shown(int64_t now) override
    {
        if (ring_alpha() == 256)
            rings_.shown(now);
    }
    void hold_presses(int64_t now) override
    {
        rings_.hold(now);
        DetailPage::hold_presses(now);
    }
    bool presses_rest(int64_t now) const override { return rings_.rest(now) && pane().presses().rest(now); }
    void reset_presses() override
    {
        rings_.reset();
        DetailPage::reset_presses();
    }
    int64_t press_due(int64_t now) const override { return rings_.due(now, DetailPage::press_due(now)); }
    void key_down(int64_t now) override;
    void key_up(int64_t now) override;
    void leave_bands(std::vector<Rect>& r, std::vector<Part>& p) const override;
    DrawMark draw_mark() const
    {
        DrawMark m = DetailPage::draw_mark();
        m.art = art_drawn_;
        m.art_top = art_top_drawn_;
        m.text = text_drawn_;
        return m;
    }
    void set_draw_mark(const DrawMark& m)
    {
        DetailPage::set_draw_mark(m);
        art_drawn_ = m.art;
        art_top_drawn_ = m.art_top;
        text_drawn_ = m.text;
    }

protected:
    virtual std::string head_line(bool title) const = 0;
    virtual const Image* art_pick(int side, bool large_first) = 0;
    virtual bool art_cell(ArtCell& cell) const = 0;
    virtual bool art_small() const { return true; }
    virtual void draw_state(Canvas& c) { (void)c; }
    std::string docked_line(bool title, const std::string& text) const;
    virtual Act ring_act();
    virtual Act row_act(int row, int64_t now)
    {
        (void)row;
        (void)now;
        return Act::Play;
    }
    void attach_rows(const ListModel& m, bool force);
    void draw_content(Canvas& c, int64_t now, bool hide_focus, bool covered) override;
    Rect content_rect() const override;
    Rect draw_press(Canvas& c, int64_t now) override;

    RingRow rings_{kAlbumRingGlyphs, kAlbumRingX, 3, false};
    bool key_held_ = false;

private:
    int row_count() const
    {
        const ListModel* m = pane().model();
        return m ? m->count() : 0;
    }
    void draw_rings(Canvas& c, int64_t now, bool hide_focus);
    int lines_top() const;
    int lines_bottom() const;
    int raster_top() const;
    int raster_bottom() const;
    bool paint_row(Canvas& c, int r, int top, int64_t now, bool focus_shown);
    void fade_focus();
    void draw_art(Canvas& c);
    void draw_header(Canvas& c);
    int art_side_px() const;

    int art_drawn_ = -1, art_top_drawn_ = -1, text_drawn_ = -1;
    bool bare_ = false, no_art_ = false, head_touch_ = false, head_sheet_ = false;
    bool art_touch_ = false, head_drag_ = false;
    int64_t touch_ms_ = 0;
};

class AlbumPage : public AlbumBody {
public:
    static constexpr bool kRestFrame = true;
    AlbumPage(Fonts& f, TileCache& t, GlyphCache& g) : AlbumBody(f, t, g) {}
    bool rows_local() const override { return true; }
    void start()
    {
        list_.set_fonts(&fonts_, track_row_line);
        attach_rows(rows_, true);
        list_.press_rows = true;
    }
    void open(std::shared_ptr<const Snapshot> s, uint32_t album, const Player* p, int64_t now, uint32_t track = kNone);
    void restore(pos64 off, int focus, int64_t now);
    void set_library(std::shared_ptr<const Snapshot> s, int64_t now) override;
    void release(int64_t now) override;
    bool selection(std::vector<uint32_t>& tracks, uint32_t& start) const override;
    ListView& pane() override { return list_; }
    const ListView& pane() const override { return list_; }
    PageId body_page() const override { return PageId::Album; }
    uint64_t body_id() const override { return album_; }
    uint32_t album() const { return album_; }
    uint64_t key() const { return key_; }
    bool book() const { return book_; }
    bool epub() const { return shelf_album(album_); }
    const char* word() const override { return book_ || epub() ? "books" : "albums"; }
    void set_shelf(std::shared_ptr<const ShelfList> s, int64_t now);
    void set_toc(std::shared_ptr<const BookToc> t, int64_t now);
    void set_pages(std::shared_ptr<const TocPages> p, int64_t now);
    bool toc_row(int row) const { return rows_.toc && row >= 0 && (size_t)row < rows_.toc->rows.size(); }
    void spot_changed();
    bool spot_stale() const;
    Rect spot_tick();
    int spot_row() const override { return rows_.spot; }
    int spot_secs() const { return rows_.spot >= 0 ? (int)spot_left(rows_.spot, rows_.spot_ms) : -1; }
    Rect spot_rect() const { return list_.row_rect(rows_.spot, 0); }
    uint32_t spot_rev() const override { return spot_rev_; }
    void move_key(const AlbumMoves& moves)
    {
        for (const auto& m : moves)
            if (key_ == m.first)
                key_ = m.second;
    }
    const Image* art_image() const;
    const Image* art_held(int side, uint32_t& gen, bool touch) override;
    bool has_rings() const override { return epub() || !rows_.tracks.empty(); }
    int playing_row() const override;

protected:
    std::string head_line(bool title) const override;
    const Image* art_pick(int side, bool large_first) override;
    bool art_cell(ArtCell& cell) const override;

private:
    void load(uint32_t album);
    bool find_spot();
    bool live_spot(int& row, uint32_t& ms) const;
    uint32_t spot_left(int row, uint32_t ms) const;
    const ShelfBook* shelf_book() const { return shelf_ ? shelf_->of(album_) : nullptr; }
    bool has_album() const { return shelf_book() || (snap_ && album_ < snap_->albums()); }

    uint32_t album_ = kNone;
    bool book_ = false, live_ = false;
    uint32_t spot_rev_ = 0;
    uint64_t key_ = 0;
    std::shared_ptr<const ShelfList> shelf_;
    TrackRows rows_;
    ListView list_;
};

class QueueRows : public ListModel {
public:
    std::shared_ptr<const Snapshot> s;
    const Player* player = nullptr;
    int count() const override { return player ? (int)player->slots() : 0; }
    void fill(int row, Row& out) const override;
    uint64_t key(int row, int) const override { return player->key_at((uint32_t)row); }
    bool find(uint64_t key, int& row, int& col) const override;
};

class QueuePage : public DetailPage {
public:
    static constexpr bool kRestFrame = true;
    const Chrome& chrome() const { return chrome_; }
    QueuePage(Fonts& f, TileCache& t, GlyphCache& g) : DetailPage(f, t, g) {}
    bool header_hit(fx x, fx y) const { return chrome_.header_hit(x, y); }
    void start();
    void open(std::shared_ptr<const Snapshot> s, const Player* p, int64_t now);
    void set_library(std::shared_ptr<const Snapshot> s, int64_t now) override;
    void sync(int64_t now);
    bool stale() const
    {
        const Player* p = rows_.player;
        return p && (p->queue_rev() != rev_ || p->slot() != slot_ || p->slots() != slots_ ||
                     p->remote_rev() != remote_rev_ || p->rows_rev() != rows_rev_ ||
                     (p->book_queue() && count_text() != shown_count_));
    }
    void render(Canvas& c, int64_t now, bool bare, bool hide_focus, bool covered = false) override;
    Act event(const Event& e, int64_t now) override;
    bool selection(std::vector<uint32_t>& tracks, uint32_t& start) const override;
    ListView& pane() override { return list_; }
    const ListView& pane() const override { return list_; }
    bool page_moving(int64_t now) const override { return chrome_.moving(now); }
    bool rest_busy(int64_t now)
    {
        (void)now;
        return list_.scroll().moving() || list_.dragging();
    }
    bool status_shown() const { return !status_.empty(); }
    const std::string& shown_count() const { return shown_count_; }
    bool head_pressed() const { return head_touch_; }
    bool pressed_item() const override { return head_touch_ || DetailPage::pressed_item(); }
    void cancel_touch() override
    {
        head_touch_ = false;
        DetailPage::cancel_touch();
    }

protected:
    void draw_content(Canvas& c, int64_t now, bool hide_focus, bool covered) override;
    Rect content_rect() const override;

private:
    std::string count_text() const;
    void sum_left();
    void draw_count(Canvas& c);
    bool head_hit(fx x, fx y) const;

    bool head_touch_ = false;
    Chrome chrome_;
    QueueRows rows_;
    ListView list_;
    uint32_t rev_ = 0, slot_ = 0, slots_ = 0, remote_rev_ = 0, rows_rev_ = 0;
    int64_t left_ms_ = 0;
    std::string shown_count_;
};

struct BackRing {
    fx size, x, y, stroke, glyph;
};
inline constexpr BackRing kBackRing{tok::backRing, tok::backRingX, tok::backRingY, tok::backRingStroke, tok::backRing / 2};
inline constexpr BackRing kNpBackRing{tok::npBackRing, tok::npBackRingX, tok::npBackRingY, tok::npBackRingStroke,
                                      tok::npBackGlyph};
void draw_back_ring(Canvas& c, GlyphCache& g, bool hide_focus, fx lit = 0, const BackRing& r = kBackRing,
                    int a256 = 256);
Rect back_ring_clip(const BackRing& r);
void back_ring_icons(std::vector<Icon>& out, const BackRing& r = kBackRing);
void back_ring_press_icons(std::vector<Icon>& out, const BackRing& r = kBackRing);
bool back_ring_hit(fx x, fx y, const BackRing& r = kBackRing);
bool lib_book(const Snapshot* s, uint32_t album);
int album_header_x64();
TextStyle album_header_style();
bool draw_album_header(Canvas& c, Fonts& f, const char* word = "albums", fx right = tok::canvasW);
HeaderBox album_header_box(Fonts& f, const char* word = "albums", fx right = tok::canvasW);
void album_leave_bands(Fonts& f, const char* artist, const char* album, Rect art, int rows, const ListView& list,
                       std::vector<Rect>& r, std::vector<Part>& p);
int name_drop(Fonts& f, const Chrome& ch, const std::string& name, int* top = nullptr);
void detail_leave_bands(int rows, int name_top, const ListView& list, int press_ring, bool press_row,
                        std::vector<Rect>& r, std::vector<Part>& p);
int64_t act_press_at(const Press& p, int64_t now);
Rect press_band_of(const std::vector<Rect>& r, const std::vector<Part>& p);

}
