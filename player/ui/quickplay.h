#pragma once
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "../core/input.h"
#include "../core/press.h"
#include "../core/scroll.h"
#include "../gfx/canvas.h"
#include "../gfx/font.h"
#include "marks.h"
#include "rows.h"
#include "tiles.h"

namespace fd {

struct QpView {
    pos64 pos = 0, limit = 0;
    int focus = 0;
};

struct QpNow {
    bool on = false, paused = false;
    uint64_t key = 0;
    uint32_t track = kNone;
    std::string title, service, art;
};

struct QpTile {
    Kind kind = Kind::Song;
    uint32_t index = kNone;
    uint32_t album = kNone;
    int section = 0;
    std::string title;
    uint64_t svc = 0;
    std::string service, art;
};

struct QpArt {
    int slot = 0, r0 = 0, r1 = 0;
    uint32_t state = 0;
    uint64_t tile = 0;
};

constexpr int kPlayingSection = 3;

struct QpKeys {
    uint32_t marks = 0, rev = 0, lib = 0;
    uint64_t svc = 0;
    bool history = true;

    bool operator==(const QpKeys& o) const
    {
        return marks == o.marks && rev == o.rev && lib == o.lib && svc == o.svc && history == o.history;
    }
    bool operator!=(const QpKeys& o) const { return !(*this == o); }
};

struct QpEntry {
    Kind kind = Kind::Song;
    uint32_t index = kNone;
    uint64_t svc = 0, svc_key = 0;
    bool keyed = false;
    std::string title, artist, service, art;
};

struct QpPlace {
    uint64_t key = 0;
    uint32_t index = kNone, book = kNone;
};

struct QpResolved {
    uint32_t gen = 0;
    bool various = false;
    std::vector<QpPlace> places[3];

    const QpPlace* find(Kind k, uint64_t key) const;
    uint32_t index(Kind k, uint64_t key) const;
    void found(const Snapshot* s, Kind k, uint64_t key, uint32_t index);
};

struct QpLists {
    std::shared_ptr<const Snapshot> snap;
    std::shared_ptr<const AlbumArtistList> artists;
    QpKeys keys;
    std::vector<QpEntry> pins, history, local, fresh;
    std::vector<Pin> unresolved;
};

int qp_resolve(const Snapshot* s, const Marks* m, QpResolved& out, const AlbumArtistList* list = nullptr);
void qp_fill(std::shared_ptr<const Snapshot> s, const Marks* m, const QpResolved& r,
             const std::vector<uint32_t>& newest, const SvcRecent& svc, QpLists& out, size_t rows = 0,
             bool history = true);

struct QpRec {
    Rect r;
    const Image* img = nullptr;
    CoverTile cover = CoverTile::Wait;
    uint32_t gen = 0;
    int border = 0;
    bool shown = false, ok = true;
};

class Quickplay {
public:
    enum class Act { None, Play };

    Quickplay(Fonts& f, TileCache& t) : fonts_(f), tiles_(t) {}
    void build(std::shared_ptr<const Snapshot> s, const Marks* m, const std::vector<uint32_t>& newest,
               const SvcRecent& svc = {}, const QpNow& now = {});
    void build(const QpLists& l, const QpNow& now = {});
    uint32_t built_rev() const { return built_.rev; }
    uint64_t built_svc() const { return built_.svc; }
    const QpKeys& built_keys() const { return built_; }
    uint64_t built_now() const { return now_key_; }
    bool playing_shown() const { return playing_; }
    bool paused_shown() const { return paused_; }
    bool shows_art(const std::string& id, const std::string& ref) const;
    bool shows_landed(const TileCache::LandedList& l) const;
    bool page_lands(int top, int rows, const TileCache::LandedList& l) const;
    bool page_shows_art(int top, int rows, const std::string& id, const std::string& ref) const;
    void set_status(const std::string& s);
    const std::string& status() const { return status_; }
    const std::vector<std::string>& hint() const { return hint_; }
    void set_waiting(bool on)
    {
        layout_gen_ += on != waiting_;
        waiting_ = on;
    }
    bool waiting() const { return waiting_; }
    uint32_t layout_gen() const { return layout_gen_; }
    const std::vector<QpRec>& recs() const { return recs_; }
    const std::vector<QpRec>& look_ahead(int64_t now, bool active, bool hide_focus);

    void render(Canvas& c, int64_t now, bool active, bool hide_focus)
    {
        render_at(c, now, active, hide_focus, scroll_.pos(), true, kPortraitH);
    }
    void render_at(Canvas& c, int64_t now, bool active, bool hide_focus, pos64 off, bool presses, int rows);
    uint64_t stamp(int64_t now, pos64 off, bool presses, int rows);
    bool render_page(Canvas& c, int top, std::vector<QpArt>* arts = nullptr, bool noted = false, Rect own = {});
    void looks_note(int top, int rows);
    uint64_t page_stamp(int top, int rows) const;
    void page_arts(int top, int rows, std::vector<QpArt>& out) const;
    bool page_owes(int top, int rows);
    void page_ask(int top, int rows);
    bool read_ahead(int top, int rows);
    int content_rows() const;
    Rect panel() const;
    int border_reach() const;
    bool step(int64_t now);
    bool animating(int64_t now) const;
    bool others_moving() const;
    bool scrolling() const { return scroll_.moving() || drag_; }
    bool dragging() const { return drag_; }
    bool tile_moving(int64_t now) const;
    bool pressed() const { return down_; }
    bool pressed_tile() const { return down_ && !drag_ && down_tile_ >= 0; }
    bool slop_quiet() const { return slop_quiet_; }
#if FD_DEVCTL
    int down_tile() const { return pressed_tile() ? down_tile_ : -1; }
#endif
    Rect press_damage() const;
    int frame_reach() const;
    bool retrying() const { return retry_; }
    void set_retry(bool retry) { retry_ = retry; }
    void set_art_room(std::function<bool(size_t)> f) { art_room_ = std::move(f); }
    void art_room(long kb)
    {
        if (kb < 0) {
            free_art("room");
            page_keep_ = ArtKeep<Canvas::T>();
            art_ok_ = false;
        } else if (art_asked_) {
            art_ok_ = art_keep_.key || (art_keep_.pend == art_asked_ && !art_keep_.marks.empty()) ||
                      (size_t)kb * 1024 >= art_need_;
        }
    }
    void set_art_fill(bool on) { art_fill_ = on; }
    size_t art_kept() const { return art_keep_.rgb.capacity() * sizeof(Canvas::T) + art_keep_.cov.capacity(); }
    size_t drop_stale_art();
    const ArtKeep<Canvas::T>& art_keep() const { return art_keep_; }
    const ArtKeep<Canvas::T>& page_keep() const { return page_keep_; }
    void shot_art_keep(bool on) { art_on_ = on; }
    void cancel()
    {
        down_ = drag_ = false;
        down_tile_ = -1;
        press_.drop();
        scroll_.end_drag();
    }
    void drop_press() { press_.drop(); }
    int64_t press_due(int64_t now) const { return press_.due(now); }
    void hold_presses(int64_t now)
    {
        press_.hold(now);
        press_.cut_ring(now);
    }
    void reset_presses() { press_.reset(); }
    void set_hidden(bool on) { hidden_ = on; }
    void untap(int64_t now) { press_.untap(now); }
    void key_down(int64_t now)
    {
        key_focus_ = true;
        press_.key_down(focus_, focused() != nullptr, now);
    }
    void unmark_done() { unmark_ = -1; }
    void drop_key_focus()
    {
        if (key_focus_)
            unmark_ = focus_;
        key_focus_ = false;
    }
    bool key_focus() const { return key_focus_; }
    void key_up(int64_t now) { press_.key_up(now); }
    const PressSlots& presses() const { return press_; }
    GlowRec glow_rec(int item, int64_t now, std::vector<Rect>& holes) const;
    GlowRec glow_at_rest(int item, std::vector<Rect>& holes) const;
    void glow_shapes(std::vector<GlowRec>& out) const;
    void presses_drawn(int64_t now)
    {
        press_.draw(press_.on.item, now);
        press_.draw(press_.back.item, now);
        unmark_ = -1;
    }
    void presses_shown(int64_t now)
    {
        for (int i : {press_.on.item, press_.back.item})
            if (i >= 0 && i < (int)recs_.size() && recs_[(size_t)i].shown)
                press_.draw(i, now);
    }
    Rect tile_rect(int i, pos64 off) const;
    void cut_rows(std::vector<Rect>& out) const;
    void tile_center(int i, fx& x, fx& y) const
    {
        x = tile_x(i) + tile_side(i) / 2;
        y = (fx)((pos64)tile_top(i) - scroll_.pos()) + tile_side(i) / 2;
    }

    void move(int delta, int64_t now);
    bool pad(PadKey k, int64_t now);
    Act event(const Event& e, int64_t now);
    const QpTile* focused() const { return focus_ >= 0 && focus_ < (int)tiles_v_.size() ? &tiles_v_[focus_] : nullptr; }
    const QpTile* tile(int i) const { return i >= 0 && i < (int)tiles_v_.size() ? &tiles_v_[i] : nullptr; }
    int focus() const { return focus_; }
    int tile_at(fx x, fx y) const { return hit(x, y); }
    int count() const { return (int)tiles_v_.size(); }
    int section_count(int s) const { return counts_[s]; }
    pos64 offset() const { return scroll_.pos(); }
    Scroll& scroll() { return scroll_; }
    const Scroll& scroll() const { return scroll_; }
    bool land() { return scroll_.land(); }
    void halt()
    {
        if (scroll_.pos() < 0 || scroll_.pos() > scroll_.limit())
            scroll_.land();
        scroll_.stop();
    }
    pos64 visible_pos() const;
    QpView view() const { return {scroll_.pos(), scroll_.limit(), key_focus_ ? focus_ : -1}; }
    QpView pan_view() const { return {visible_pos(), scroll_.limit(), key_focus_ ? focus_ : -1}; }
    bool tracks(const QpTile& t, std::vector<uint32_t>& out) const;
    void ensure_visible(int64_t now, int ms);
    void hold_scroll() { scroll_.stop(); }
    const std::vector<Pin>& unresolved() const { return unresolved_; }

private:
    bool tile_lands(int i, const TileCache::LandedList& l) const;
    pos64 section_height(int s) const;
    fx section_gap(int s) const;
    pos64 section_top(int s) const;
    pos64 tile_top(int i) const;
    fx tile_x(int i) const;
    int tile_left(int i) const;
    enum class Look : uint8_t { New, Art, Plain };
    std::vector<Look> looks_;
    fx tile_side(int i) const;
    int tile_px(int i) const;
    int first_section() const;
    int local(int i) const;
    int hit(fx x, fx y) const;
    pos64 content_limit() const;
    bool focus_span(pos64& top, pos64& bottom) const;
    void draw_scaled(Canvas& c, const Image& img, Rect r, uint32_t gen, fx level);
    void page_art(Canvas& c, const Image& img, Rect r, uint32_t gen);
    void draw_heads(Canvas& c, int view);
    uint64_t stamp_at(int64_t now, int view, bool presses, int rows, pos64 off);
    bool art_tile(int i) const;
    GlowRec glow_of(int i, fx level) const;
    std::vector<GlowRec> glows_;
    std::vector<Rect> glow_holes_;
    void free_art(const char* why);
    CoverTile art_of(const QpTile& t, int side, const Image*& img, uint64_t& key) const;
    QpArt art_rec(int i, int y, int side, int r0, int r1, const Image* img, CoverTile cover, uint32_t gen) const;
    bool holds(int64_t now, bool active, bool hide_focus, pos64 off, int rows) const;
    void look_up(bool active, bool hide_focus, pos64 off, int rows);
    void layout();
    void clamp_focus_to_view();
    void wrap_hint();

    Fonts& fonts_;
    TileCache& tiles_;
    std::shared_ptr<const Snapshot> snap_;
    std::shared_ptr<const AlbumArtistList> artists_;
    std::vector<QpTile> tiles_v_;
    int counts_[3] = {};
    std::vector<std::string> hint_;
    std::string status_;
    bool waiting_ = false;
    std::vector<Pin> unresolved_;
    QpKeys built_;
    uint64_t now_key_ = 0;
    bool playing_ = false, paused_ = false;
    bool refocus_ = false, hidden_ = false, key_focus_ = false;
    int focus_ = 0, unmark_ = -1;
    Scroll scroll_{ScrollKind::Quickplay};
    Velocity vel_;
    bool down_ = false, drag_ = false, slop_quiet_ = false;
    fx down_x_ = 0, down_y_ = 0;
    int down_tile_ = -1;
    bool retry_ = false;
    PressSlots press_;
    std::vector<QpRec> recs_;
    uint32_t layout_gen_ = 0;
    ArtKeep<Canvas::T> art_keep_, page_keep_;
    std::function<bool(size_t)> art_room_;
    uint32_t art_asked_ = 0, art_pressed_ = 0;
    size_t art_need_ = 0;
    bool art_ok_ = false, art_on_ = true, art_fill_ = true;
    struct Held {
        int64_t now = 0;
        pos64 off = 0;
        uint64_t rev = 0, gen = 0;
        bool active = false, hide = false, on = false;
        int rows = 0;
    } held_;
};

}
