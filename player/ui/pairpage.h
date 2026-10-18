#pragma once
#include <string>
#include <vector>

#include "../bt/bt.h"
#include "../core/input.h"
#include "../gfx/canvas.h"
#include "../gfx/font.h"
#include "../gfx/glyph.h"
#include "rows.h"

namespace fd {

constexpr fx kPairNameBase = tok::contentTop + tok::btNameDrop;
constexpr fx kPairRingY = tok::contentTop + tok::btRingDrop;
constexpr fx kPairHintBase =
    fx_int(fx_round(kPairRingY + fx_mul(tok::backRing / 2, tok::motion_pulse_s2) + tok::qpHintDrop));

fx pulse_scale(int64_t at, int64_t now);

class PairingDraw {
public:
    bool draw(Canvas& c, Fonts& fonts, GlyphCache& glyphs, const std::string& hint, int sweep, fx scale);
    static bool ring_hit(fx x, fx y);

private:
    std::vector<std::string> hint_lines_;
    std::string hint_for_;
    Coverage arc_;
    int arc_sweep_ = -1;
};

class PairPage {
public:
    enum class Act { None, Back };

    PairPage(Fonts& f, GlyphCache& g) : fonts_(f), glyphs_(g) {}
    void start();
    void set_send(BtSend* s) { send_ = s; }
    void set_model(const BtModel& m, bool present, bool lost, int64_t now);
    void open(int64_t now);
    void close();
    void bonded(int64_t now);
    void bound(int64_t now);
    void hello(int64_t now);
    Act event(const Event& e, int64_t now);
    Act back_key() { return header_action(); }
    void render(Canvas& c, int64_t now, fx fly, bool hide_focus);
    Rect update(Canvas& c, int64_t now);
    bool animating(int64_t now) const;
    bool idle(int64_t now) const { return !touch_down_ && !chrome_.moving(now); }
    int64_t wake_at(int64_t now) const;
    void land() { chrome_.land(); }
    void cancel_touch() { touch_down_ = false; }
    void invalidate() { dirty_ = true; }
    bool window_open() const { return m_.window == BtWindow::Companion || m_.pending == BtWindow::Companion; }
    bool starting() const { return !m_.up && !down_; }
    std::string count() const;
    std::string hint() const;

private:
    void post(BtCommand::Type t, int n);
    void ring_action();
    Act header_action();
    void refresh_count(int64_t now);
    void draw_count(Canvas& c, int64_t now);
    void draw_content(Canvas& c, int64_t now);
    Rect content_rect() const;

    Fonts& fonts_;
    GlyphCache& glyphs_;
    BtSend* send_ = nullptr;
    BtModel m_;
    bool present_ = false, down_ = false, lost_ = false, paired_ = false, connected_ = false;
    int64_t now_ = 0;
    Chrome chrome_;
    PairingDraw pairing_;
    int64_t ring_pulse_ = -1000000, count_at_ = -1;
    std::string shown_count_, next_count_;
    int drawn_secs_ = -1;
    bool dirty_ = true, retry_ = false, touch_down_ = false;
    fx touch_x_ = 0, touch_y_ = 0;
};

}
