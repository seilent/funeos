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
#include "../lib/art.h"
#include "btstate.h"
#include "tiles.h"

namespace fd {

class LockPage {
public:
    LockPage(Fonts& f, TileCache& t, GlyphCache& g) : fonts_(f), tiles_(t), glyphs_(g) {}
    void show(int64_t now);
    void set_phone_art(const PhoneArt* a, const BtPhone* p)
    {
        art_ = a;
        phone_ = p;
    }
    void set_track(uint32_t track, const std::string& title, const std::string& artist, const std::string& album_title,
                   bool bluetooth);
    void set_ground(const std::shared_ptr<const Backdrop>& b);
    void set_clock(const std::string& c);
    void set_lyric(const std::string& line, Dir level, bool right, int64_t now);
    void set_lyric_on(bool on);
    void set_drift_on(bool on);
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
    const std::string& lyric() const { return lyric_.s; }
    bool grounded() const { return !src_.expired(); }
    int drift(int64_t now) const;
    int drift_cap() const;
    int drawn_drift() const { return drawn_drift_; }
    void render(Canvas& c, int64_t now, Rect r = kScreen);
    Rect damage(int64_t now) const;
    int64_t wake_at(int64_t now) const;
    Rect band(int d) const;
    static Rect clock_band();
    static Rect bar_rect();
    static void warm(const std::string& title, const std::string& artist, const std::string& album,
                     std::vector<WarmText>& out);
    static void warm_lyric(const std::string& line, Dir level, std::vector<WarmText>& out);

    void down(fx py, fx x, fx y, int64_t ms, int64_t now);
    void move(fx py, fx y, int64_t ms);
    void up(fx py, fx x, fx y, int64_t ms, int64_t now);
    void rest();
    bool dragging() const { return drag_; }
    bool committing() const { return commit_; }
    int offset(int64_t now) const;
    bool moving(int64_t now) const;
    int drawn_offset() const { return drawn_off_; }
    uint32_t text_gen() const { return text_gen_; }
    void set_drawn_offset(int off) { drawn_off_ = off; }

private:
    struct Line {
        std::string s;
        Dir level = Dir::Ltr;
        bool right = false, laid = false;
        GlyphRun run;
    };
    void lay(Line& l);
    fx lyric_alpha(int64_t now) const;
    void ground(Canvas& c, Rect r);

    Fonts& fonts_;
    TileCache& tiles_;
    GlyphCache& glyphs_;
    const PhoneArt* art_ = nullptr;
    const BtPhone* phone_ = nullptr;
    std::weak_ptr<const Backdrop> src_;
    bool src_set_ = false, src_held_ = false;
    int64_t shown_at_ = 0;
    uint32_t track_ = 0xFFFFFFFFu;
    bool bluetooth_ = false;
    std::string title_, artist_, album_title_, clock_, clock_drawn_;
    Line lyric_, lyric_old_;
    bool lyric_on_ = false, drift_on_ = true;
    int64_t lyric_at_ = -1000000;
    int drawn_drift_ = 0, drawn_lyric_ = -1;
    bool full_ = true, text_dirty_ = false, lyric_dirty_ = false, art_dirty_ = false, art_owed_ = false;
    bool retry_ = false;
    uint32_t text_gen_ = 0;
    int album_ink_ = -1;
    bool drag_ = false, commit_ = false;
    fx off_ = 0, base_ = 0, py0_ = 0, x0_ = 0, y0_ = 0;
    Tween ease_;
    Velocity vel_;
    int drawn_off_ = 0;
};

}
