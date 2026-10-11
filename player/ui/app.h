#pragma once
#include <string>
#include <vector>

#include "../core/input.h"
#include "../core/tween.h"
#include "../gfx/canvas.h"
#include "../gfx/font.h"
#include "../gfx/present.h"
#include "../gfx/warp.h"

namespace fd {

enum class Phase { HomeEnter, Home, HomeExit, HubEnter, Hub, HubExit };

const char* phase_name(Phase p);

class App {
public:
    explicit App(Fonts& fonts);

    void start(int64_t now);
    void event(const Event& e, int64_t now);
    void frame(int64_t now, Presenter& p);
    bool animating() const;
    Phase phase() const { return phase_; }
    int focus() const { return focus_; }
    void select(int64_t now);
    void back(int64_t now);

private:
    struct Item {
        const char* name;
        const char* sub;
        Tween enter, exit, alpha;
        int sub_w64 = 0, name_w64 = 0;
    };
    struct Rec {
        Rect r;
        int x64 = 0, base = 0, a = -1, v = -1;
        bool operator==(const Rec& o) const { return x64 == o.x64 && base == o.base && a == o.a && v == o.v; }
    };

    void move_focus(int to, int64_t now);
    void begin_home_enter(int64_t now, int stagger);
    int exit_span() const;
    void draw_home(int64_t now, Presenter& p);
    void render_hub(Canvas& c, fx fly);
    void draw_warp(int64_t now, Presenter& p);
    int home_hit(fx x, fx y) const;
    Rect item_rect(const Item& it, int x64, int base) const;

    Fonts& fonts_;
    std::vector<Item> items_;
    Phase phase_ = Phase::HomeEnter;
    int focus_ = 0;
    Tween bar_y_;
    int64_t phase_start_ = 0;
    int64_t phase_end_ = 0;
    bool full_ = true;
    std::vector<Rec> drawn_;
    Rec bar_drawn_;
    Buffer hub_;
    std::vector<WarpRow> rows_;
    std::vector<int> pivot_x64_;
    int header_w64_ = 0;
    int touch_item_ = -1;
    fx touch_x_ = 0, touch_y_ = 0;
    bool touch_down_ = false;
    bool retry_ = false;
    int64_t drawn_at_ = -1;
};

}
