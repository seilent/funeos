#pragma once
#include <memory>
#include <string>

#include "../core/input.h"
#include "../core/tween.h"
#include "../gfx/canvas.h"
#include "../gfx/font.h"
#include "../gfx/glyph.h"
#include "../bt/bt.h"
#include "../lib/lrc.h"
#include "btstate.h"
#include "favorites.h"
#include "player.h"
#include "tiles.h"

namespace fd {

std::string format_time(int64_t ms);

class NowPlaying {
public:
    enum class Act { None, Back, Queue, Favorite };

    NowPlaying(Fonts& f, TileCache& t, GlyphCache& g) : fonts_(f), tiles_(t), glyphs_(g) {}
    void set_player(Player* p) { player_ = p; }
    void sync(int64_t now);
    void track_changed(int64_t now);
    void invalidate() { dirty_ = true; }
    bool dirty() const { return dirty_; }

    void render(Canvas& c, int64_t now, bool hide_focus, bool backdrop = true, uint32_t under = tok::color_bg);
    void set_backdrop(std::shared_ptr<const Image> img, int64_t now);
    void trim_backdrop(int64_t now)
    {
        if (backdrop_fading(now) || (!bd_old_ && !bd_new_))
            return;
        bd_old_.reset();
        bd_new_.reset();
        bd_fade_at_ = -1;
    }
    int test_backdrop_frames() const { return !!bd_old_ + !!bd_new_; }
    bool has_backdrop() const { return bd_ || bd_old_; }
    const Image* backdrop_image() const { return bd_.get(); }
    void draw_backdrop(Canvas& c, int64_t now, Rect r);
    bool backdrop_fading(int64_t now) const
    {
        return (bd_ || bd_old_) && bd_fade_at_ >= 0 && now - bd_fade_at_ < (tok::motion_backdropFade >> kFxBits);
    }
    Rect update(Canvas& c, int64_t now);
    bool animating(int64_t now) const;
    int64_t wake_at() const;
    Act event(const Event& e, int64_t now);
    int ring_focus() const { return title_focus_ ? -1 : ring_; }
    bool idle() const { return idle_; }
    void cancel_touch()
    {
        touch_down_ = swallow_ = false;
        seek_dirty_ = seek_dirty_ || seeking_;
        seeking_ = false;
    }
    bool seeking() const { return seeking_; }
    int64_t seek_target() const;
    void shuffle_key(int64_t now);
    void repeat_key(int64_t now);
    void touched(int64_t now);
    void set_battery(const int* battery) { battery_ = battery; }
    void set_bluetooth(const bool* glyph) { bt_glyph_ = glyph; }
    void set_wifi(const int* level) { wifi_glyph_ = level; }
    void set_clock(const std::string* clock, const bool* percent)
    {
        clock_ = clock;
        percent_ = percent;
    }
    void set_art(const PhoneArt* a) { art_ = a; }
    void set_favorites(const Favorites* f) { favs_ = f; }
    void set_lyrics(const Lyrics* l) { lyrics_ = l; }
    int lyric_shown() const { return slot_line_; }
    const std::string& slot_text() const { return slot_line_ == kNoLyrics ? shown_.next : slot_text_; }
    uint32_t shown_track() const { return variant_ ? kNone : shown_.track; }
    void favorite_changed(int64_t now)
    {
        swap_at_[2] = now;
        dirty_ = true;
    }
    void set_phone(const BtPhone* p, BtSend* send)
    {
        phone_ = p;
        send_ = send;
    }
    bool want_variant() const { return phone_ && phone_->active; }
    bool variant() const { return variant_; }
    void set_variant(bool v, int64_t now);
    void reset_focus(int64_t now);
    void clear_title_focus();
    bool title_focused() const { return title_focus_; }
    bool title_pressed() const;

    static constexpr int kNoLyrics = -2;

private:
    struct Shown {
        uint32_t track = 0xFFFFFFFFu;
        uint32_t album = 0xFFFFFFFFu;
        uint32_t dur = 0;
        std::string artist, album_title, title, next, from, img;
    };
    struct Look {
        fx shift = 0, alpha = kOne, art_alpha = kOne, art_scale = kOne;
    };
    struct Backdrop {
        int a = 0, old_a = 0;
        bool operator==(const Backdrop& o) const { return a == o.a && old_a == o.old_a; }
    };
    Shown current() const;
    Look look(int64_t now);
    void draw_times(Canvas& c, const Look& l, int64_t now);
    void draw_rings(Canvas& c, int64_t now, bool hide_focus);
    void toggle_ring(int i, int64_t now);
    fx idle_alpha(int64_t now) const { return idle_fade_.at(now); }
    bool swapping(int64_t now) const;
    bool heart_shown() const { return variant_ || shown_.track != kNone; }
    bool ticking() const;
    void draw_text(Canvas& c, const TextStyle& st, const std::string& s, int x64, int base, int a, Rect clip);
    int lyric_index() const;
    int lyric_line(int64_t now);
    void step_lyrics(int64_t now);
    fx slot_alpha(int64_t now) const;
    Backdrop backdrop(int64_t now) const;
    bool backdrop_stale(int64_t now) const;
    void paint_backdrop(Canvas& c, const Backdrop& b, Rect r);

    Fonts& fonts_;
    TileCache& tiles_;
    GlyphCache& glyphs_;
    Player* player_ = nullptr;
    Shown shown_, pending_;
    bool has_pending_ = false;
    int64_t anim_at_ = -1;
    Look from_;
    int ring_ = 0;
    bool title_focus_ = false;
    bool idle_ = false, swallow_ = false;
    int64_t input_at_ = 0;
    Tween idle_fade_;
    int64_t swap_at_[3] = {-1000000, -1000000, -1000000};
    std::string glyph_shown_[3];
    const int* battery_ = nullptr;
    int battery_drawn_ = -2;
    const bool* bt_glyph_ = nullptr;
    bool bt_drawn_ = false;
    const int* wifi_glyph_ = nullptr;
    int wifi_drawn_ = -1;
    const std::string* clock_ = nullptr;
    const bool* percent_ = nullptr;
    std::string clock_drawn_;
    bool percent_drawn_ = false;
    bool status_stale() const
    {
        return (battery_ && *battery_ != battery_drawn_) || (bt_glyph_ && *bt_glyph_ != bt_drawn_) || (wifi_glyph_ && *wifi_glyph_ != wifi_drawn_) ||
               (clock_ && *clock_ != clock_drawn_) || (percent_ && *percent_ != percent_drawn_);
    }
    const BtPhone* phone_ = nullptr;
    const PhoneArt* art_ = nullptr;
    const Favorites* favs_ = nullptr;
    const Lyrics* lyrics_ = nullptr;
    int slot_line_ = kNoLyrics;
    uint32_t slot_track_ = kNone;
    std::string slot_text_, slot_old_;
    int64_t slot_at_ = -1, line_due_ = -1;
    BtSend* send_ = nullptr;
    bool variant_ = false;
    bool dirty_ = true;
    int64_t next_tick_ = -1;
    bool touch_down_ = false;
    fx touch_x_ = 0, touch_y_ = 0;
    bool seeking_ = false, seek_dirty_ = false;
    std::shared_ptr<const Image> bd_;
    std::unique_ptr<Buffer> bd_old_, bd_new_;
    Backdrop bd_drawn_;
    int64_t bd_fade_at_ = -1;
    uint32_t seek_track_ = 0xFFFFFFFFu;
    fx seek_x_ = 0;
};

}
