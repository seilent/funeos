#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "../core/scroll.h"
#include "../core/tween.h"
#include "../gfx/canvas.h"
#include "../gfx/font.h"
#include "../gfx/glyph.h"
#include "../gfx/shape.h"
#include "../gfx/wrap.h"
#include "../lib/art.h"
#include "btstate.h"
#include "rows.h"
#include "tiles.h"

namespace fd {

class LockPage {
public:
    enum Part { kInkClock, kInkArt, kInkText, kInks };
    LockPage(Fonts& f, TileCache& t, GlyphCache& g) : fonts_(f), tiles_(t), glyphs_(g) {}
    void show(int64_t now, bool whole = true);
    void set_phone_art(const PhoneArt* a, const BtPhone* p)
    {
        art_ = a;
        phone_ = p;
    }
    void set_track(uint32_t track, const std::string& title, const std::string& artist, const std::string& album_title,
                   bool bluetooth, bool tile = true);
    void set_ground(const std::shared_ptr<const Image>& g) { src_ = g; }
    void set_clock(const std::string& c);
    void set_power(PowerSign p) { power_ = p; }
    void set_lyric(const std::string& line, Dir level, bool right, int64_t now);
    void art_changed() { art_dirty_ = true; }
    void art_ready()
    {
        if (art_owed_)
            art_dirty_ = true;
    }
    void invalidate() { full_ = true; }
    uint32_t track() const { return track_; }
    bool bluetooth() const { return bluetooth_; }
    const std::string& title() const { return title_; }
    const std::string& artist() const { return artist_; }
    const std::string& album_title() const { return album_title_; }
    const std::string& clock() const { return clock_; }
    const std::string& lyric() const { return line_[cur_].s; }
    bool grounded() const { return !src_.expired(); }
    void render(Canvas& c, int64_t now);
    bool full() const { return full_; }
    bool dirty() const;
    bool owed() const { return retry_ || dirty(); }
    int take(Rect* out);
    int inks(Rect* out) const;
    void paint(Canvas& c, int ox, int oy, int a);
    static Rect clock_band();
    static Rect power_band();
    Rect lyric_rect() const;
    int lyric_slot(int64_t now) const;
    int lyric_a(int64_t now) const;
    bool lyric_fading(int64_t now) const;
    uint32_t lyric_ver(int slot) const { return line_ver_[slot]; }
    bool lyric_on(int slot) const { return !line_[slot].s.empty(); }
    bool lyric_paint(Canvas& c, int slot, int ox, int oy, int a);
    static void warm(const std::string& title, const std::string& artist, const std::string& album,
                     std::vector<WarmText>& out);
    static void warm_lyric(const std::string& line, Dir level, std::vector<WarmText>& out);

    void down(fx py, fx x, fx y, int64_t ms, int64_t now);
    void move(fx py, fx y, int64_t ms);
    void up(fx py, fx x, fx y, int64_t ms, int64_t now);
    void rest();
    bool dragging() const { return drag_; }
    bool committing() const { return commit_; }
    int sheet_alpha(int64_t now) const;
    int offset(int64_t now) const;
    bool moving(int64_t now) const;
    int drawn_offset() const { return drawn_off_; }
    int drawn_alpha() const { return drawn_a_; }
    uint32_t text_gen() const { return text_gen_; }
    void set_drawn_offset(int off, int a)
    {
        drawn_off_ = off;
        drawn_a_ = a;
    }

private:
    struct Line {
        std::string s;
        Dir level = Dir::Ltr;
        bool right = false, laid = false;
        GlyphRun run;
    };
    struct Look {
        Rect box[kInks];
        std::string clock;
        int clock_x64 = 0;
        PowerSign power = PowerSign::None;
        GlyphRun runs[3];
        int base[3] = {};
    };
    void lay(Line& l);
    void lay_clock(Look& l);
    void lay_art(Look& l) const;
    bool lay_names(Look& l);
    bool draw(Canvas& c, const Look& l, int ox, int oy, int a);
    void draw_art(Canvas& c, int ox, int oy, int a);
    fx lyric_alpha(int64_t now) const;

    Fonts& fonts_;
    TileCache& tiles_;
    GlyphCache& glyphs_;
    const PhoneArt* art_ = nullptr;
    const BtPhone* phone_ = nullptr;
    std::weak_ptr<const Image> src_;
    uint32_t track_ = 0xFFFFFFFFu;
    PowerSign power_ = PowerSign::None;
    bool bluetooth_ = false, tile_ = true;
    std::string title_, artist_, album_title_, clock_;
    Line line_[2];
    Look look_;
    uint32_t line_ver_[2] = {};
    int cur_ = 0;
    int64_t lyric_at_ = -1000000;
    bool full_ = true, text_dirty_ = false, art_dirty_ = false, art_owed_ = false;
    bool retry_ = false;
    uint32_t text_gen_ = 0;
    bool drag_ = false, commit_ = false;
    int64_t commit_at_ = 0;
    fx off_ = 0, base_ = 0, py0_ = 0, x0_ = 0, y0_ = 0;
    Tween ease_;
    Velocity vel_;
    int drawn_off_ = 0, drawn_a_ = 256;
};

}
