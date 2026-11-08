#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <random>
#include <string>
#include <vector>

#include "../core/tween.h"
#include "../gfx/canvas.h"
#include "../gfx/font.h"
#include "../gfx/shape.h"
#include "../lib/art.h"
#include "nowplaying.h"

namespace fd {

class Saver {
public:
    enum Layer { Word, Title, Label, Fourth, kLayers };
    enum Scene { A, B, D, E, F, H, S1, kScenes };
    enum class Src : uint8_t { None, Title, Artist, Album, Time, First, Art };
    enum class Stage { Off, Scene, Whoosh, Gap, Cut, In, Hold, Out, Black };
    enum class Look : uint8_t { Plain, Ease, FadeIn };
    struct Pt {
        int x = 0, y = 0;
        bool operator==(const Pt& o) const { return x == o.x && y == o.y; }
        bool operator!=(const Pt& o) const { return !(*this == o); }
    };
    struct Spec {
        int scene, angle;
        Src src, src2;
        Weight w, w2;
        fx size, speed, in, across;
        bool repeat;
        Look look;
        fx on = 0, off = 0, tall = 0;
    };
    static const std::vector<Spec>& specs();
    static constexpr int kNoPen = -(1 << 30);
    static const Spec kNoSpec;
    static const std::string kNoText;
    static constexpr int64_t kAskHoldMs = 3000;
    static constexpr int64_t kAskTickMs = 1000;
    static constexpr int64_t secs_ms(fx s) { return ((int64_t)s * 1000 + kHalf) >> kFxBits; }

    explicit Saver(Fonts& f) : fonts_(f) {}
    void show(int64_t now);
    void hide(int64_t now);
    void land();
    void release();
    bool shown() const { return shown_; }
    bool visible(int64_t now) const { return shown_ || !fade_.done(now); }
    bool moving(int64_t now) const { return !fade_.done(now); }
    fx progress(int64_t now) const { return fade_.at(now); }
    void set_track(const std::string& title, const std::string& artist, const std::string& album, bool bluetooth);
    bool bluetooth() const { return bluetooth_; }
    const std::string& title() const { return title_; }
    const std::string& artist() const { return artist_; }
    const std::string& album() const { return album_; }
    void set_position(std::function<int64_t()> f) { pos_ = std::move(f); }
    void set_art(std::function<const Image*()> f) { art_ = std::move(f); }
    void set_seed(uint32_t s) { seed_ = s; }
    void track_start(int64_t now);
    void np_ready(int64_t now);
    bool np_shown(int64_t now) const;
    NpParts np_parts(int64_t now) const;
    static NpParts np_ramps(int64_t light_at, int64_t out_at, int64_t now);
    int64_t np_zoom() const;
    void set_ground(const std::shared_ptr<const Backdrop>& b);
    void set_clock(const std::string& c);
    void set_lyric(const std::string& line, Dir level, bool right, int64_t now);
    void set_lyric_on(bool on)
    {
        if (on == lyric_on_)
            return;
        lyric_on_ = on;
        full_ = true;
    }
    void set_drift_on(bool on, int64_t now);
    bool drift_on() const { return drift_on_; }
    const std::string& lyric() const { return lyric_.s; }
    const std::string& clock() const { return clock_; }
    void step(int64_t now);
    void ask(int64_t now);
    void render(Canvas& c, int64_t now, Rect r = kScreen);
    void drew(int64_t now);
    Rect damage(int64_t now) const;
    static void warm_lyric(const std::string& line, Dir level, std::vector<WarmText>& out);
    bool stale(int64_t now, bool pan = true) const;
    int64_t wake_at(int64_t now) const;
    int64_t event_at(int64_t now) const;
    void invalidate() { full_ = true; }
    Stage stage(int64_t now) const;
    int scene() const { return scene_; }
    int64_t scene_at() const { return scene_at_; }
    int64_t scene_end() const;
    int64_t next_at() const;
    int64_t start_at() const { return start_at_; }
    int64_t light_at() const { return light_at_; }
    int64_t out_at() const;
    void shot_scene(int scene, int64_t first_ink);
    int lanes() const { return (int)lanes_.size(); }
    bool has(int i) const { return i >= 0 && i < (int)lanes_.size(); }
    int64_t ask_from() const { return ask_from_; }
    const Spec& lane_spec(int i) const { return has(i) ? *lanes_[(size_t)i].spec : kNoSpec; }
    bool lane_live(int i, int64_t now) const { return has(i) && lane_in(lanes_[(size_t)i], now); }
    const std::string& lane_text(int i) const { return has(i) ? lanes_[(size_t)i].t.s : kNoText; }
    int period(int i) const { return has(i) ? lanes_[(size_t)i].period : 0; }
    Pt pen(int i, int64_t now) const;
    Pt drawn_pen(int i) const { return has(i) ? lanes_[(size_t)i].drawn : Pt{kNoPen, kNoPen}; }
    int pen(Layer l, int64_t now) const { return pen((int)l, now).x; }
    int drawn_pen(Layer l) const { return drawn_pen((int)l).x; }
    Rect band(int i) const;
    Rect band(Layer l) const { return band((int)l); }
    size_t window_bytes() const;
    size_t tile_bytes() const;
    uint32_t sync_rasters() const { return sync_rasters_; }
    uint32_t ground_builds() const { return builds_; }
    uint32_t time_lays() const { return time_lays_; }
    int grounds() const { return !!ground_; }
    bool latched(const std::shared_ptr<const Backdrop>& b) const
    {
        return ground_ && b && !latched_.owner_before(b) && !b.owner_before(latched_);
    }
    bool holds() const { return ground_ || !window_.empty() || tile_bytes(); }

private:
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
        int ink0 = 0, ink1 = 0, top = 0, bottom = 0;
    };
    struct Held {
        uint16_t face = 0;
        uint32_t gid = 0;
        int px = 0, angle = 0;
        GlyphRaster r;
        bool ready = false;
        uint32_t mark = 0;
    };
    struct Lane {
        const Spec* spec = nullptr;
        Text t;
        std::string time;
        std::vector<G> ahead;
        Pt rest, dir;
        int64_t t0 = 0, u0 = 0, umin = 0, umax = 0;
        int period = 0;
        bool still = false, skip = false;
        std::unique_ptr<Image> tile;
        std::vector<uint8_t> cover;
        Pt drawn{kNoPen, kNoPen};
        int drawn_a = -1;
    };
    struct Line {
        std::string s;
        Dir level = Dir::Ltr;
        bool right = false, laid = false;
        GlyphRun run;
    };
    void lay(Lane& l);
    int compose(const Spec& sp, const std::string& time, Text& t);
    void place(Lane& l);
    void lay(Line& l);
    void begin(int scene, int64_t at);
    void off_lanes();
    void take_strings();
    void cut(int64_t now);
    void drop_window();
    std::string time_text() const;
    int64_t travel(const Lane& l, int64_t e) const;
    int steps(const Lane& l, int64_t e) const;
    int64_t along(const Lane& l, int64_t at) const;
    int64_t step_at(const Lane& l, int64_t now) const;
    int64_t lane_on(const Lane& l) const;
    bool lane_in(const Lane& l, int64_t now) const;
    Pt pen_of(const Lane& l, int64_t now) const;
    int alpha(const Lane& l, int64_t now) const;
    Pt origin(const Lane& l, Pt pen, const G& g, int copy) const;
    Rect glyph_rect(const Lane& l, Pt pen, const G& g, int copy) const;
    void copies(const Lane& l, int64_t at, int& c0, int& c1) const;
    bool moved(const Lane& l, int64_t now) const;
    const GlyphRaster* hold(const Lane& l, const G& g, bool sync);
    void want(Lane& l, int64_t now);
    void prune();
    bool make_tile(Lane& l);
    std::unique_ptr<Image> shaded(const std::shared_ptr<const Backdrop>& b, std::unique_ptr<Image> reuse);
    void draw_ground(Canvas& c, Rect r, int64_t now);
    bool draw_lane(Canvas& c, Lane& l, Pt pen, Rect r, int64_t now);
    fx lyric_alpha(int64_t now) const;
    Rect lyric_band() const;
    Rect clock_band() const;
    bool changed(int64_t now) const;

    Fonts& fonts_;
    bool shown_ = false, bluetooth_ = false;
    Tween fade_;
    std::string title_, artist_, album_, want_title_, want_artist_, want_album_;
    bool want_bluetooth_ = false;
    std::vector<Lane> lanes_;
    std::vector<Held> window_;
    uint32_t mark_ = 0, sync_rasters_ = 0, time_lays_ = 0;
    std::function<int64_t()> pos_;
    std::function<const Image*()> art_;
    uint32_t seed_ = 1;
    std::mt19937 rng_;
    int scene_ = E;
    int64_t scene_at_ = 0, gap_ = 0;
    bool after_change_ = false, latch_due_ = false;
    int64_t asked_at_ = -1;
    int64_t start_at_ = -1, ask_from_ = -1, ready_at_ = -1, light_at_ = -1, hold_at_ = -1, black_ = 0;
    std::weak_ptr<const Backdrop> src_, latched_;
    bool src_set_ = false;
    std::unique_ptr<Image> ground_;
    uint32_t builds_ = 0;
    std::string clock_, clock_drawn_;
    Line lyric_, lyric_old_;
    bool lyric_on_ = false, drift_on_ = true;
    int64_t lyric_at_ = -1000000;
    int drawn_lyric_ = -1;
    Stage drawn_stage_ = Stage::Off;
    int drawn_scene_ = -1;
    int64_t drawn_scene_at_ = -1;
    bool full_ = true, lyric_dirty_ = false, retry_ = false;
};

}
