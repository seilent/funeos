#pragma once
#include <string>
#include <vector>

#include "../bt/bt.h"
#include "../core/input.h"
#include "../core/press.h"
#include "../gfx/canvas.h"
#include "../gfx/font.h"
#include "../gfx/glyph.h"
#include "rows.h"

namespace fd {

constexpr fx kPairNameBase = tok::page_contentTop + tok::btNameDrop;
constexpr fx kPairRingY = tok::page_contentTop + tok::btRingDrop;
constexpr fx kPairHintBase =
    fx_int(fx_round(kPairRingY + fx_mul(tok::backRing / 2, tok::motion_pulse_s2) + tok::qpHintDrop));

fx pulse_scale(int64_t at, int64_t now);
std::vector<std::string> pair_hint_lines(Fonts& fonts, const TextStyle& st, const std::string& h,
                                         bool* whole = nullptr);
std::string bt_own_name(const BtModel& m);

class PairingDraw {
public:
    bool draw(Canvas& c, Fonts& fonts, GlyphCache& glyphs, const std::string& name, const std::string& state,
              const std::string& hint, int sweep, fx scale, fx lit = 0);
    bool ring_hit(fx x, fx y) const;
    Rect ring_rect() const;
    RingAt press_ring() const;
    void ring_picture(Canvas& c, GlyphCache& glyphs, int sweep, int cx, int cy);
    int ring_dy() const { return -lift_; }

private:
    const Coverage& arc_of(int sweep);
    int lift_ = 0;
    std::vector<std::string> hint_lines_;
    std::string hint_for_;
    Coverage arc_;
    bool arc_have_ = false;
    int arc_sweep_ = -1;
};

class PairPage {
public:
    const Chrome& chrome() const { return chrome_; }
    enum class Act { None, Back, Open };
    static constexpr bool kRestFrame = true;

    PairPage(Fonts& f, GlyphCache& g) : fonts_(f), glyphs_(g) {}
    void start();
    void set_send(BtSend* s) { send_ = s; }
    void set_model(const BtModel& m, bool present, bool lost, int64_t now);
    void open(int64_t now, bool ask = true);
    void ask_pair() { post(BtCommand::CompanionPair, 1); }
    void close();
    void bound(int64_t now, const std::string& path);
    void unbind(int64_t now);
    void hello(int64_t now);
    const std::string& bound_phone() const { return bound_; }
    int64_t swap_at() const { return count_at_; }
    const PairingDraw& pairing() const { return pairing_; }
    Act event(const Event& e, int64_t now);
    Act back_key() { return header_action(); }
    void render(Canvas& c, int64_t now, bool bare, bool hide_focus);
    Rect update(Canvas& c, int64_t now);
    bool animating(int64_t now) const;
    bool in_motion(int64_t now) const;
    bool idle(int64_t now) const { return !touch_down_ && !chrome_.moving(now); }
    bool rest_busy(int64_t now) const
    {
        (void)now;
        return false;
    }
    fx ring_scale(int64_t now) const { return pulse_scale(ring_pulse_, now); }
    bool ring_pulses(int64_t now) const;
    int ring_sweep(int64_t now) const { return sweep(now); }
    PairingDraw& pairing_draw() { return pairing_; }
    void hide_ring(bool on) { ring_hidden_ = on; }
    bool ring_hidden() const { return ring_hidden_; }
    int press_ring(int64_t now, RingAt& at, fx& lit) const;
    void ring_shown(int64_t now) { press_.look(now); }
    bool content_due(int64_t now) const;
    Thumb rest_thumb(int64_t now)
    {
        (void)now;
        return {};
    }
    void set_twin(bool on) { twin_ = on; }
    void set_rest(bool on) { rest_ = on; }
    void hold_presses(int64_t now) { press_.hold(now); }
    bool presses_rest(int64_t now) const { return press_.rest(now); }
    void reset_presses() { press_.reset(); }
    DrawMark draw_mark() const { return {Thumb{}, ThumbFade{}, now_, 0, 0, drawn_secs_, dirty_, retry_}; }
    void set_draw_mark(const DrawMark& m)
    {
        now_ = m.at;
        drawn_secs_ = m.found;
        dirty_ = m.dirty;
        retry_ = m.retry;
    }
    int64_t press_due(int64_t now) const { return press_.due(now); }
    const Press& press() const { return press_; }
    void key_down(int64_t now)
    {
        if (blocked())
            return;
        press_.down(now);
        dirty_ = true;
    }
    void key_up(int64_t now) { press_.cancel(now); }
    int64_t wake_at(int64_t now) const;
    uint32_t text_rev() const;
    int seconds_left(int64_t now) const;
    Rect seconds_rect() const { return count_rect().unite(pairing_.ring_rect()); }
    bool header_hit(fx x, fx y) const { return chrome_.header_hit(x, y); }
    void land() { chrome_.land(); }
    void cancel_touch()
    {
        touch_down_ = false;
        press_.drop();
    }
    void invalidate() { dirty_ = true; }
    bool window_open() const { return m_.window == BtWindow::Companion || m_.pending == BtWindow::Companion; }
    bool starting() const { return !m_.up && !down_; }
    bool blocked() const { return m_.switching || starting(); }
    std::string count() const;
    std::string hint(bool ring = true) const;
    std::string name() const { return bt_own_name(m_); }
    void tick(int64_t now)
    {
        now_ = now;
        refresh_count(now);
    }
    Act pick() { return blocked() ? Act::None : ring_action(); }

private:
    void post(BtCommand::Type t, int n);
    Act ring_action();
    Act header_action();
    void refresh_count(int64_t now);
    void draw_count(Canvas& c);
    void draw_content(Canvas& c, int64_t now);
    int sweep(int64_t now) const;
    Rect content_rect() const;
    Rect count_rect() const;

    Fonts& fonts_;
    GlyphCache& glyphs_;
    BtSend* send_ = nullptr;
    BtModel m_;
    bool present_ = false, down_ = false, lost_ = false, paired_ = false, connected_ = false;
    int64_t now_ = 0;
    Chrome chrome_;
    PairingDraw pairing_;
    Press press_;
    int64_t ring_pulse_ = -1000000, count_at_ = -1;
    std::string shown_count_, bound_;
    int drawn_secs_ = -1;
    bool dirty_ = true, retry_ = false, touch_down_ = false, twin_ = false, rest_ = false, ring_hidden_ = false;
    fx touch_x_ = 0, touch_y_ = 0;
};

}
