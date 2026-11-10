#pragma once
#include <memory>
#include <string>
#include <vector>

#include "../core/input.h"
#include "../core/press.h"
#include "../core/scroll.h"
#include "../gfx/canvas.h"
#include "../gfx/font.h"
#include "marks.h"
#include "tiles.h"

namespace fd {

struct QpView {
    pos64 pos = 0, limit = 0;
    int focus = 0;
};

struct QpNow {
    bool on = false;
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

constexpr int kPlayingSection = 3;

class Quickplay {
public:
    enum class Act { None, Play };

    Quickplay(Fonts& f, TileCache& t) : fonts_(f), tiles_(t) {}
    void build(std::shared_ptr<const Snapshot> s, const Marks* m, const std::vector<uint32_t>& newest,
               const SvcRecent& svc = {}, const QpNow& now = {});
    uint32_t built_rev() const { return rev_; }
    uint64_t built_svc() const { return svc_rev_; }
    uint64_t built_now() const { return now_key_; }
    bool playing_shown() const { return playing_; }
    bool shows_art(const std::string& id, const std::string& ref) const;
    void set_status(const std::string& s);
    const std::string& status() const { return status_; }
    const std::vector<std::string>& hint() const { return hint_; }
    void set_waiting(bool on) { waiting_ = on; }
    bool waiting() const { return waiting_; }

    void render(Canvas& c, int64_t now, bool active, bool hide_focus)
    {
        render_at(c, now, active, hide_focus, scroll_.pos(), true);
    }
    void render_at(Canvas& c, int64_t now, bool active, bool hide_focus, pos64 off, bool presses);
    Rect panel() const;
    bool step(int64_t now);
    bool animating(int64_t now) const;
    bool scrolling() const { return scroll_.moving() || drag_; }
    bool pressed() const { return down_; }
    bool pressed_tile() const { return down_ && !drag_ && down_tile_ >= 0; }
    bool tilting() const { return tilt_; }
    fx tilt_k(int64_t now) const;
    Rect tilt_damage(int64_t now) const;
    bool retrying() const { return retry_; }
    bool art_near() const { return art_near_; }
    void set_marks(bool near, bool retry)
    {
        art_near_ = near;
        retry_ = retry;
    }
    void cancel()
    {
        down_ = drag_ = tilt_touch_ = false;
        tilt_ = tilt_ && tilt_back_ >= 0;
        down_tile_ = -1;
        press_.drop();
        scroll_.end_drag();
    }
    int64_t press_due(int64_t now) const
    {
        int64_t end = tilt_back_ + (tok::qpTiltReturn >> kFxBits), a = press_.due(now), b = -1;
        if (tilt_ && tilt_back_ >= 0)
            b = tilt_back_ > now ? tilt_back_ : end > now ? end : -1;
        return a < 0 ? b : b < 0 || a < b ? a : b;
    }
    void hold_presses(int64_t now) { press_.hold(now); }
    void reset_presses() { press_.reset(); }
    void key_down(int64_t now) { press_.key_down(focus_, focused() != nullptr, now); }
    void key_up(int64_t now) { press_.key_up(now); }
    const PressSlots& presses() const { return press_; }
    void presses_drawn(int64_t now)
    {
        press_.draw(press_.on.item, now);
        press_.draw(press_.back.item, now);
    }
    Rect tile_rect(int i, pos64 off) const;
    void tile_center(int i, fx& x, fx& y) const
    {
        x = tile_x(i) + tile_side(i) / 2;
        y = (fx)((pos64)tile_top(i) - scroll_.pos()) + tile_side(i) / 2;
    }

    void move(int delta, int64_t now);
    bool pad(PadKey k, int64_t now);
    Act event(const Event& e, int64_t now);
    const QpTile* focused() const { return focus_ >= 0 && focus_ < (int)tiles_v_.size() ? &tiles_v_[focus_] : nullptr; }
    int focus() const { return focus_; }
    int tile_at(fx x, fx y) const { return hit(x, y); }
    int count() const { return (int)tiles_v_.size(); }
    int section_count(int s) const { return counts_[s]; }
    pos64 offset() const { return scroll_.pos(); }
    bool land() { return scroll_.land(); }
    void halt()
    {
        if (scroll_.pos() < 0 || scroll_.pos() > scroll_.limit())
            scroll_.land();
        scroll_.stop();
    }
    pos64 visible_pos() const;
    QpView view() const { return {scroll_.pos(), scroll_.limit(), focus_}; }
    QpView pan_view() const { return {visible_pos(), scroll_.limit(), focus_}; }
    bool tracks(const QpTile& t, std::vector<uint32_t>& out) const;
    void ensure_visible(int64_t now, int ms);
    const std::vector<Pin>& unresolved() const { return unresolved_; }

private:
    fx section_height(int s) const;
    fx section_gap(int s) const;
    fx section_top(int s) const;
    fx tile_top(int i) const;
    fx tile_x(int i) const;
    fx tile_side(int i) const;
    int first_section() const;
    int local(int i) const;
    int hit(fx x, fx y) const;
    pos64 content_limit() const;
    bool focus_span(pos64& top, pos64& bottom) const;
    bool draw_tilt(Canvas& c, const Image& img, int i, Rect r, bool tilted, fx q);
    void tilt_follow(fx x, fx y, int64_t now);
    bool others_moving(int64_t now) const;
    bool tile_moving(int64_t now) const;
    void draw_scaled(Canvas& c, const Image& img, Rect r, bool nearest);
    void layout();
    void clamp_focus_to_view();
    void wrap_hint();

    Fonts& fonts_;
    TileCache& tiles_;
    std::shared_ptr<const Snapshot> snap_;
    std::vector<QpTile> tiles_v_;
    int counts_[3] = {};
    std::vector<std::string> hint_;
    std::string status_;
    bool waiting_ = false;
    std::vector<Pin> unresolved_;
    uint32_t rev_ = 0;
    uint64_t svc_rev_ = 0;
    uint64_t now_key_ = 0;
    bool playing_ = false;
    bool refocus_ = false;
    int focus_ = 0;
    Scroll scroll_{ScrollKind::Quickplay};
    Velocity vel_;
    bool down_ = false, drag_ = false;
    fx down_x_ = 0, down_y_ = 0;
    int down_tile_ = -1;
    bool tilt_ = false, tilt_shown_ = false, tilt_near_ = false, art_near_ = false, retry_ = false;
    bool tilt_touch_ = false, tilt_art_ = false;
    int64_t tilt_back_ = -1;
    fx tilt_x_ = 0, tilt_dx_ = 0, tilt_dk_ = 0;
    pos64 tilt_y_ = 0, tilt_dy_ = 0;
    PressSlots press_;
};

}
