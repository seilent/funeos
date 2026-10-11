#pragma once
#include <memory>
#include <string>
#include <vector>

#include "../core/input.h"
#include "../core/tween.h"
#include "../gfx/canvas.h"
#include "../gfx/compose.h"
#include "../gfx/font.h"
#include "../gfx/present.h"
#include "../gfx/warp.h"
#include "../gfx/glyph.h"
#include "hub.h"
#include "hud.h"
#include "nowplaying.h"
#include "overlay.h"
#include "player.h"
#include "tiles.h"

namespace fd {

enum class Phase { HomeEnter, Home, HomeExit, HubEnter, Hub, HubExit, NpEnter, Np, NpExit };
enum class Over { None, Sheet, Dialog, Jump, Volume };

const char* phase_name(Phase p);

class App {
public:
    App(Fonts& fonts, TileCache& tiles);

    void start(int64_t now);
    void event(const Event& e, int64_t now);
    void frame(int64_t now, Presenter& p);
    bool animating() const;
    Phase phase() const { return phase_; }
    Over overlay() const { return over_; }
    bool overlay_moving() const { return over_ != Over::None && over_moving_; }
    int focus() const { return focus_; }
    void select(int64_t now);
    void back(int64_t now);
    void set_library(std::shared_ptr<const Snapshot> s);
    bool library_pending() const { return pending_ != nullptr; }
    void art_ready()
    {
        hub_.invalidate();
        np_.invalidate();
    }
    Hub& hub() { return hub_; }

    void open_power(int64_t now);
    void open_sheet(int64_t now);
    void open_jump(int64_t now);
    void close_overlay(int64_t now);

    void set_player(Player* p);
    void tick(int64_t now);
    int64_t wake_at() const;
    bool screen_on() const { return !off_; }
    void open_now_playing(int64_t now);
    void close_now_playing(int64_t now);
    void open_volume(int64_t now);
    void screen_off(int64_t now);
    void wake(int64_t now);
    bool toast_visible() const { return toast_.visible(now_); }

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
    void home_recs(int64_t now, std::vector<Rec>& recs, Rec& bar);
    void render_home(Canvas& c, const std::vector<Rec>& recs, const Rec& bar, bool show_bar);
    Rect draw_home(int64_t now, Presenter& p);
    void draw_warp(int64_t now, Presenter& p);
    Rect draw_hub(int64_t now, Presenter& p);
    void draw_np_move(int64_t now, Presenter& p);
    void transport(const Event& e, int64_t now);
    void hub_play(int64_t now);
    void poll_player(int64_t now);
    void track_text(std::string& artist, std::string& title) const;
    void full_redraw();
    void snapshot_page(int64_t now, bool hide_focus);
    void begin_overlay(Over k, int64_t now);
    void draw_overlay(int64_t now, Presenter& p);
    void compose_overlay(int64_t now, int64_t elapsed, const Surface& dst, bool& done);
    void overlay_event(const Event& e, int64_t now);
    void accept_menu(int64_t now);
    int home_hit(fx x, fx y) const;
    Rect item_rect(const Item& it, int x64, int base) const;
    bool page_settled() const { return phase_ == Phase::Home || phase_ == Phase::Hub || phase_ == Phase::Np; }

    Fonts& fonts_;
    TileCache& tiles_;
    Hub hub_;
    std::vector<Item> items_;
    Phase phase_ = Phase::HomeEnter;
    int focus_ = 0;
    Tween bar_y_;
    int64_t phase_start_ = 0;
    int64_t phase_end_ = 0;
    int64_t now_ = 0;
    bool full_ = true;
    bool hub_full_ = true;
    std::vector<Rec> drawn_;
    Rec bar_drawn_;
    Buffer layer_[2];
    std::vector<WarpRow> rows_;
    std::vector<SwivelCol> cols_;
    int touch_item_ = -1;
    fx touch_x_ = 0, touch_y_ = 0;
    bool touch_down_ = false;
    bool retry_ = false;
    int64_t drawn_at_ = -1;

    Over over_ = Over::None;
    bool over_closing_ = false, over_moving_ = false, over_dirty_ = false;
    int64_t over_start_ = 0;
    Menu menu_;
    JumpGrid jump_;
    Rect layer_bounds_;
    std::shared_ptr<const Snapshot> pending_;

    Player* player_ = nullptr;
    GlyphCache glyphs_;
    NowPlaying np_;
    VolumeHud vol_;
    Toast toast_;
    Phase np_from_ = Phase::Home;
    bool np_full_ = true;
    bool off_ = false, black_pending_ = false;
    bool toast_drawn_ = false;
};

}
