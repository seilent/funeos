#pragma once
#include <cstdint>
#include <string>

#include "../core/tween.h"
#include "../gfx/canvas.h"
#include "../gfx/font.h"
#include "../gfx/glyph.h"
#include "../gfx/shape.h"
#include "btstate.h"
#include "tiles.h"

namespace fd {

class Saver {
public:
    Saver(Fonts& f, TileCache& t, GlyphCache& g) : fonts_(f), tiles_(t), glyphs_(g) {}
    void show(int64_t now);
    void hide(int64_t now);
    void land();
    bool shown() const { return shown_; }
    bool visible(int64_t now) const { return shown_ || !fade_.done(now); }
    bool moving(int64_t now) const { return !fade_.done(now); }
    fx progress(int64_t now) const { return fade_.at(now); }
    void set_track(uint32_t track, const std::string& title, const std::string& artist, const std::string& album_title,
                   bool bluetooth = false);
    bool bluetooth() const { return bluetooth_; }
    void set_phone_art(const PhoneArt* a, const BtPhone* p)
    {
        art_ = a;
        phone_ = p;
    }
    const std::string& title() const { return title_; }
    const std::string& artist() const { return artist_; }
    const std::string& album_title() const { return album_title_; }
    void set_clock(const std::string& c);
    void set_lyric(const std::string& line, Dir level, bool right, int64_t now);
    void set_lyric_on(bool on)
    {
        if (on == lyric_on_)
            return;
        lyric_on_ = on;
        text_dirty_ = true;
    }
    void set_drift_on(bool on)
    {
        if (on == drift_on_)
            return;
        drift_on_ = on;
        text_dirty_ = true;
    }
    const std::string& lyric() const { return lyric_.s; }
    const std::string& clock() const { return clock_; }
    void render(Canvas& c, int64_t now);
    static void warm(const std::string& title, const std::string& artist, const std::string& album,
                     std::vector<WarmText>& out);
    static void warm_lyric(const std::string& line, Dir level, std::vector<WarmText>& out);
    bool stale(int64_t now) const;
    int64_t wake_at(int64_t now) const;
    void invalidate() { drawn_drift_ = 1 << 30; }
    int drawn_drift() const { return drawn_drift_; }

private:
    fx drift(int64_t now) const;
    int64_t dim_start() const;
    fx dim(int64_t now) const;
    fx lyric_alpha(int64_t now) const;
    struct Line {
        std::string s;
        Dir level = Dir::Ltr;
        bool right = false, laid = false;
        GlyphRun run;
    };
    void lay(Line& l);

    Fonts& fonts_;
    TileCache& tiles_;
    GlyphCache& glyphs_;
    bool shown_ = false, bluetooth_ = false;
    const PhoneArt* art_ = nullptr;
    const BtPhone* phone_ = nullptr;
    Tween fade_;
    int64_t shown_at_ = 0;
    uint32_t track_ = 0xFFFFFFFFu;
    std::string title_, artist_, album_title_, clock_;
    Line lyric_, lyric_old_;
    bool lyric_on_ = false, drift_on_ = true;
    int64_t lyric_at_ = -1000000;
    int drawn_drift_ = 1 << 30, drawn_dim_ = -1, drawn_lyric_ = -1;
    bool text_dirty_ = true, retry_ = false;
};

}
