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
#include "lyrsched.h"
#include "nowplaying.h"

namespace fd {

class Saver {
public:
    enum Layer { Word, Title, Label, Fourth, kLayers };
    enum Scene { A, B, D, E, F, H, S1, K, P, R, J, L, M, N, Q, Lyr, kScenes };
    static constexpr int kTemplates = Q + 1;
    enum class Src : uint8_t { None, Title, Artist, Album, Time, First, Art, Lyric };
    enum class Stage { Scene, Whoosh, Gap, Cut, In, Hold, Out, Black };
    enum class Look : uint8_t { Plain, Ease, FadeIn, Slide };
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
        fx stop = 0, join = 0, period = 0, gap = 0, shift = 0, shift_t = 0, fade_t = 0, trail = 0;
        bool top = false, tail = false, even = false;
    };
    static const std::vector<Spec>& specs();
    static const char* name(int scene);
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
    int64_t shown_at() const { return shown_at_; }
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
    void set_play(int64_t pos, int64_t seen_at, bool running, int64_t now);
    void set_lyrics(const std::vector<LrcLine>& lines, uint32_t crc, Dir dir, bool hidden, bool on, int32_t offset,
                    int64_t now);
    bool lyric_scene() const { return lyr_on_; }
    int64_t clock(int64_t now) const;
    std::string lyric_line(int64_t now) const;
    Dir lyric_dir() const { return lyr_dir_; }
    const LyrSched& sched() const { return sched_; }
    bool lane_lyric(int i) const { return has(i) && lanes_[(size_t)i].lyric; }
    bool lane_giant(int i) const { return has(i) && lanes_[(size_t)i].giant; }
    int lane_section(int i) const { return has(i) ? lanes_[(size_t)i].section : -1; }
    bool clock_ready() const { return clock_set_; }
    void track_start(int64_t now);
    void skip(int64_t now, int64_t window);
    bool cut_pending() const { return cut_due_ >= 0; }
    int64_t key_until() const { return key_until_; }
    void np_ready(int64_t now);
    bool np_shown(int64_t now) const;
    NpParts np_parts(int64_t now) const;
    static NpParts np_ramps(int64_t light_at, int64_t out_at, int64_t now);
    static NpParts t16_parts(int64_t e);
    int64_t np_zoom() const;
    void set_ground(const std::shared_ptr<const Backdrop>& b);
    void set_ground_frame(const std::shared_ptr<const Image>& f);
    void pin_next(int scene) { pin_ = scene; }
    void set_walk(bool on)
    {
        walk_ = on;
        walk_at_ = 0;
    }
    void step(int64_t now);
    void ask(int64_t now);
    void render(Canvas& c, int64_t now, Rect r = kScreen);
    void drew(int64_t now);
    Rect damage(int64_t now) const;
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
    int count(int i) const { return has(i) ? lanes_[(size_t)i].count : 0; }
    Rect ink(int i) const
    {
        return has(i) ? Rect{lanes_[(size_t)i].t.ink0, lanes_[(size_t)i].t.top, lanes_[(size_t)i].t.ink1,
                             lanes_[(size_t)i].t.bottom}
                      : Rect{};
    }
    int64_t lane_out(int i) const { return has(i) ? lanes_[(size_t)i].out : -1; }
    int lane_alpha(int i, int64_t now) const { return has(i) ? alpha(lanes_[(size_t)i], now) : 0; }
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
    int grounds() const { return !!ground_ + !!frame_; }
    bool latched(const std::shared_ptr<const Backdrop>& b) const
    {
        return ground_ && b && !latched_.owner_before(b) && !b.owner_before(latched_);
    }
    bool latched_frame(const std::shared_ptr<const Image>& f) const
    {
        return frame_ && f && !frame_.owner_before(f) && !f.owner_before(frame_);
    }
    const Image* laid_frame() const { return frame_.get(); }
    const Image* laid_ground() const { return ground_ ? ground_.get() : frame_.get(); }
    bool holds() const { return ground_ || frame_ || !window_.empty() || tile_bytes(); }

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
        int64_t t0 = 0, u0 = 0, umin = 0, umax = 0, out = 0;
        int period = 0, count = 0;
        bool skip = false, first = false;
        std::unique_ptr<Image> tile;
        std::vector<uint8_t> cover;
        Pt drawn{kNoPen, kNoPen};
        int drawn_a = -1;
        std::unique_ptr<Spec> own;
        std::string text;
        bool lyric = false, dim = false, giant = false;
        int section = -1, cls = 0, rows = 0;
        uint32_t part = 0;
        int64_t lit = -1, rest_at = -1, latch_s = -1, latch_w = -1, stamp = 0;
        uint32_t line = 0;
    };
    void lay(Lane& l);
    int compose(const Spec& sp, const std::string& time, Text& t, const std::string& lyric = kNoText);
    void place(Lane& l);
    void begin(int scene, int64_t at, bool first);
    int draw(bool other);
    void take_strings();
    void cut(int64_t now);
    void drop_window();
    std::string time_text() const;
    bool entry(const Lane& l, fx& shift, int64_t& dur) const;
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
    Held* find(const Lane& l, const G& g);
    const GlyphRaster* hold(const Lane& l, const G& g, bool sync);
    const GlyphRaster* held(const Lane& l, const G& g);
    void want(Lane& l, int64_t now);
    void prune(int64_t now);
    bool make_tile(Lane& l);
    std::unique_ptr<Image> shaded(const std::shared_ptr<const Backdrop>& b, std::unique_ptr<Image> reuse);
    void lay();
    void draw_ground(Canvas& c, Rect r, int64_t now);
    bool draw_lane(Canvas& c, Lane& l, Pt pen, Rect r, int64_t now);
    bool changed(int64_t now) const;
    int64_t lt(const Lane& l, int64_t now) const;
    void latch(Lane& l, int64_t now);
    int64_t wall_of(const Lane& l, int64_t t, int64_t now) const;
    void lyr_step(int64_t now);
    int pick(int64_t at, bool other);
    int64_t lead_at(int64_t now) const;
    void lyr_lane(const LyrSched::Group& g, const LyrSched::Row& r, bool first, int64_t now);
    void lyr_giant(const LyrSched::Giant& gi, int64_t now);
    void lyr_start();
    int64_t raw_at(int64_t now) const;
    int64_t measure(std::string_view text, LyrSched::Cls c, bool cjk, LyrSched::Run& out);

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
    int scene_ = E, pin_ = -1, walk_at_ = 0;
    bool walk_ = false;
    int64_t scene_at_ = 0, gap_ = 0;
    bool after_change_ = false, latch_due_ = false;
    int64_t asked_at_ = -1;
    int64_t shown_at_ = -1;
    int64_t start_at_ = -1, ask_from_ = -1, ready_at_ = -1, light_at_ = -1, hold_at_ = -1, black_ = 0;
    int64_t cut_due_ = -1, key_until_ = -1;
    std::weak_ptr<const Backdrop> src_, latched_;
    std::weak_ptr<const Image> fsrc_;
    bool src_set_ = false, by_frame_ = false;
    std::unique_ptr<Image> ground_;
    std::shared_ptr<const Image> frame_;
    uint32_t builds_ = 0;
    Stage drawn_stage_ = Stage::Scene;
    int drawn_scene_ = -1;
    int64_t drawn_scene_at_ = -1;
    bool full_ = true;
    LyrSched sched_;
    std::vector<LrcLine> lyr_lines_;
    Dir lyr_dir_ = Dir::Auto;
    bool lyr_on_ = false, lyr_set_ = false, lyr_paused_ = false, lyr_resync_ = false, ilude_ = false;
    uint32_t lyr_crc_ = 0;
    int32_t lyr_offset_ = 0;
    int lyr_section_ = -1, lyr_giant_ = -1;
    int64_t end_at_ = -1, seek_to_ = -1, pause_at_ = -1;
    int64_t s0_ = 0, w0_ = 0, slew_end_ = -1, seen_at_ = -1, raw_pos_ = 0, raw_seen_ = -1, lyr_slice_ = 0;
    int rate_ = 1000;
    bool running_ = false, clock_set_ = false, stalled_ = false, skipped_ = false;
    int64_t ticked_at_ = -1;
    std::vector<int64_t> beats_;
};

}
