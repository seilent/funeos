#pragma once
#include <memory>
#include <string>
#include <vector>

#include "../core/input.h"
#include "../core/scroll.h"
#include "../gfx/canvas.h"
#include "../gfx/font.h"
#include "marks.h"
#include "tiles.h"

namespace fd {

struct QpTile {
    Kind kind = Kind::Song;
    uint32_t index = kNone;
    uint32_t album = kNone;
    int section = 0;
    bool phone = false;
    std::string title;
};

class Quickplay {
public:
    enum class Act { None, Play };

    Quickplay(Fonts& f, TileCache& t) : fonts_(f), tiles_(t) {}
    void build(std::shared_ptr<const Snapshot> s, const Marks* m, const std::vector<uint32_t>& newest);
    uint32_t built_rev() const { return rev_; }
    void set_phone(const std::string& name) { phone_ = name; }
    const std::string& phone() const { return phone_; }

    void render(Canvas& c, int64_t now, bool active, bool hide_focus);
    Rect panel() const;
    bool step(int64_t now);
    bool animating(int64_t now) const;
    bool pressed() const { return down_; }
    bool pressed_tile() const { return down_ && !drag_ && down_tile_ >= 0; }
    void cancel()
    {
        down_ = drag_ = false;
        down_tile_ = -1;
    }

    void move(int delta, int64_t now);
    Act event(const Event& e, int64_t now);
    const QpTile* focused() const { return focus_ >= 0 && focus_ < (int)tiles_v_.size() ? &tiles_v_[focus_] : nullptr; }
    int focus() const { return focus_; }
    int count() const { return (int)tiles_v_.size(); }
    int section_count(int s) const { return counts_[s]; }
    pos64 offset() const { return scroll_.pos(); }
    bool tracks(const QpTile& t, std::vector<uint32_t>& out) const;
    void ensure_visible(int64_t now, int ms);
    const std::vector<Pin>& unresolved() const { return unresolved_; }

private:
    fx section_height(int s) const;
    fx section_top(int s) const;
    fx tile_top(int i) const;
    fx tile_x(int i) const;
    int local(int i) const;
    int hit(fx x, fx y) const;
    void layout();
    void clamp_focus_to_view();
    void wrap_hint();
    void draw_phone(Canvas& c, const QpTile& t, int x, int y, bool focused);

    Fonts& fonts_;
    TileCache& tiles_;
    std::shared_ptr<const Snapshot> snap_;
    std::vector<QpTile> tiles_v_;
    int counts_[3] = {};
    std::vector<std::string> hint_;
    std::string phone_;
    std::vector<Pin> unresolved_;
    uint32_t rev_ = 0;
    int focus_ = 0;
    Scroll scroll_;
    Velocity vel_;
    bool down_ = false, drag_ = false;
    fx down_x_ = 0, down_y_ = 0;
    int down_tile_ = -1;
};

}
