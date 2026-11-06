#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "../core/tween.h"
#include "../gfx/canvas.h"
#include "../gfx/font.h"
#include "../gfx/shape.h"
#include "../lib/art.h"

namespace fd {

class Saver {
public:
    enum Layer { Word, Title, Label, Fourth, kLayers };

    explicit Saver(Fonts& f) : fonts_(f) {}
    void show(int64_t now);
    void hide(int64_t now);
    void land();
    void release();
    bool shown() const { return shown_; }
    bool visible(int64_t now) const { return shown_ || !fade_.done(now); }
    bool moving(int64_t now) const { return !fade_.done(now); }
    fx progress(int64_t now) const { return fade_.at(now); }
    void set_track(const std::string& title, const std::string& artist, bool bluetooth, int64_t now);
    bool bluetooth() const { return bluetooth_; }
    const std::string& title() const { return text_[Title].s; }
    const std::string& artist() const { return text_[Word].s; }
    void set_ground(const std::shared_ptr<const Backdrop>& b, int64_t now);
    void set_clock(const std::string& c);
    void set_lyric(const std::string& line, Dir level, bool right, int64_t now);
    void set_lyric_on(bool on)
    {
        if (on == lyric_on_)
            return;
        lyric_on_ = on;
        full_ = true;
    }
    void set_drift_on(bool on)
    {
        if (on == drift_on_)
            return;
        drift_on_ = on;
        full_ = true;
    }
    const std::string& lyric() const { return lyric_.s; }
    const std::string& clock() const { return clock_; }
    void render(Canvas& c, int64_t now, Rect r = kScreen);
    Rect damage(int64_t now) const;
    static void warm_lyric(const std::string& line, Dir level, std::vector<WarmText>& out);
    bool stale(int64_t now, bool pan = true) const;
    int64_t wake_at(int64_t now) const;
    void invalidate() { full_ = true; }
    int pen(Layer l, int64_t now) const;
    int drawn_pen(Layer l) const { return text_[l].drawn; }
    Rect band(Layer l) const;
    size_t window_bytes() const;
    uint32_t sync_rasters() const { return sync_rasters_; }
    uint32_t ground_builds() const { return builds_; }
    bool ground_fading() const { return fade_at_ >= 0; }
    int grounds() const { return !!ground_ + !!old_; }
    bool holds() const { return ground_ || old_ || !window_.empty(); }

private:
    static constexpr int kNoPen = -(1 << 30);
    struct G {
        uint16_t face = 0;
        uint32_t gid = 0;
        int ox = 0, oy = 0;
        Rect box;
    };
    struct Text {
        std::string s;
        TextStyle st;
        std::vector<G> g;
        int ink0 = 0, ink1 = 0, top = 0, bottom = 0, drawn = kNoPen;
    };
    struct Held {
        uint16_t face = 0;
        uint32_t gid = 0;
        int px = 0;
        GlyphRaster r;
        bool ready = false;
        uint32_t mark = 0;
    };
    struct Line {
        std::string s;
        Dir level = Dir::Ltr;
        bool right = false, laid = false;
        GlyphRun run;
    };
    void lay(Layer l, const std::string& s);
    void lay(Line& l);
    int baseline(Layer l) const;
    int64_t travel(Layer l, int64_t e) const;
    int64_t step_at(Layer l, int64_t now) const;
    int alpha(Layer l, int64_t now) const;
    const GlyphRaster* hold(const Text& t, const G& g, bool sync);
    void want(Layer l, int pen);
    void prune();
    std::unique_ptr<Image> shaded(const std::shared_ptr<const Backdrop>& b, std::unique_ptr<Image> reuse);
    void draw_ground(Canvas& c, Rect r, int64_t now);
    bool draw_layer(Canvas& c, Layer l, int pen, Rect r, int64_t now);
    fx lyric_alpha(int64_t now) const;
    Rect lyric_band() const;
    Rect clock_band() const;

    Fonts& fonts_;
    bool shown_ = false, bluetooth_ = false;
    Tween fade_;
    int64_t pan_at_[kLayers] = {};
    Text text_[kLayers];
    std::vector<Held> window_;
    uint32_t mark_ = 0, sync_rasters_ = 0;
    std::weak_ptr<const Backdrop> src_;
    bool src_set_ = false;
    std::unique_ptr<Image> ground_, old_;
    int64_t fade_at_ = -1;
    uint32_t builds_ = 0;
    std::string clock_, clock_drawn_;
    Line lyric_, lyric_old_;
    bool lyric_on_ = false, drift_on_ = true;
    int64_t lyric_at_ = -1000000;
    int drawn_lyric_ = -1;
    bool full_ = true, lyric_dirty_ = false, retry_ = false;
};

}
