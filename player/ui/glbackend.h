#pragma once
#include <cstdint>
#include <initializer_list>
#include <string>
#include <vector>

#include "../gfx/glpan.h"
#include "../gfx/mip.h"
#include "../gfx/pixel.h"
#include "../gfx/present.h"
#include "../gfx/warp.h"
#include "backend.h"
#include "frame.h"
#include "gllower.h"
#include "glroles.h"

namespace fd {

struct GpuLayer {
    Layer px{0, 0};
    const Sprite* sprite = nullptr;
    MipView v;
    GlPanTex t;
    Rect at;
    uint32_t ver = 0, gen = 0, stamp = 0;
    int rows = 0, ox = 0, oy = 0, key = 0, gw = 0, gh = 0, flat = -1;
    double gx = 0, gy = 0;
    bool painted = false, owed = false, over = false, said = false;
    std::string text;
    fx zoom = 0;
    int avail = 1 << 30;
    bool opaque = false, band = false;
};

inline uint32_t gpu_key(uint16_t id, const GpuLayer& l) { return id | l.gen << 16; }

struct GlTwins {
    virtual ~GlTwins() = default;
    virtual bool source(const Op& o, GlSrc& s) const = 0;
    virtual GpuLayer* twin(uint16_t layer) = 0;
    virtual int role(uint16_t layer) const = 0;
    virtual uint16_t tag(uint16_t layer, int role) const = 0;
    virtual bool bad() const = 0;
};

struct GlUps {
    int64_t ahead = 0, tick_ahead = 0, tick_prep = 0, hook = 0, budget = 0, paint = 0, twins = 0, miss_budget = 0;
    uint32_t warmmiss = 0, skips = 0, bindhold = 0;
    int miss_key = 0, miss_rows = -1, miss_h = 0, glow_bound = -1;
};

struct GlPanUps {
    int64_t ahead = 0, visible = 0, ring = 0, press = 0, press_owed = 0, focus = 0, focus_owed = 0, bands = 0;
};

struct GlHeld {
    uint8_t why = 0, t = 0;
    GlMiss miss;
    int stale_op = -1;
    uint16_t stale_layer = 0;
    GlUps up;
};

class GlBackend {
public:
    Frame& next() { return cpu_.next(); }
    const Frame& next() const { return cpu_.next(); }
    const Frame& base() const { return cpu_.base(); }
    void attach(Presenter* p, GlTwins* t, const std::vector<GpuSlotSize>* sizes);
    Shown show(Frame& f, const FrameSources& src, Presenter& p, int64_t now, FrameHooks& h, const ShowOpts& o);
    Rect cpu(const Frame& f, const FrameSources& src, Presenter& p, int64_t now, FrameHooks& h)
    {
        return cpu_.cpu(f, src, p, now, h);
    }
    void direct(Rect r) { cpu_.direct(r); }
    void full_redraw() { cpu_.full_redraw(); }
    bool after() const { return p_ && p_->gpu_after(); }
    void lost();
    FrameScratch& scratch() { return cpu_.scratch(); }
    const FrameScratch& scratch() const { return cpu_.scratch(); }
    bool ok() const { return cpu_.ok(); }
    int parts(const Rect*& r) const { return cpu_.parts(r); }
    void uploads(const Frame& f, const FrameSources& src, Presenter& p, int64_t budget, FrameHooks& h);
    GlLowered lower(const Frame& f, const FrameSources& src, GlFrameCmd& c);
    bool upload(Presenter& p, int role, uint16_t id, GpuLayer& l, int64_t& budget, bool both = false);
    void fit(GpuLayer& l, int role);
    enum class Spend { Other, Ahead, Prep };
    void set_tick_budget(int64_t bytes) { tick_ = bytes; }
    void spend(int64_t bytes, Spend kind = Spend::Other)
    {
        ahead_used_ += bytes;
        spent_[(int)kind] += bytes;
    }
    int64_t pan_put_owed() const { return put_owed_; }
    int64_t pan_owed(int s) const
    {
        return open_ ? 4 * table_.owed_px(s + 1, (uint32_t)s + 1, pan_ver_[s], pan_rows_[s]) : 0;
    }
    GpuPaths& paths() { return paths_; }
    GpuPaths paths() const { return paths_; }
    GlHeld held() const { return held_; }
    void set_framed(bool on) { framed_ = on; }
    void rest(bool on) { rest_ = on; }
    void tick(bool animating);
    bool land_skip(Presenter& p, bool& ended);
    void cmd_t(fx t) { cmd_t_ = t; }
#ifndef FD_ALSA
    void force(int frames, int kind)
    {
        force_ = frames;
        force_kind_ = kind;
    }
    void set_cut(int cuts) { cut_ = cuts; }
#endif
    bool due() const { return due_; }
    GpuPath path() const { return run_.path; }
    bool lands() const { return run_.path == GpuPath::Gpu; }
    uint64_t run_seq() const { return run_.seq; }
    int64_t tick_budget() const { return tick_; }
    int64_t ahead_used() const { return ahead_used_; }
    bool framed() const { return framed_; }
    bool frames(uint64_t seq) const { return run_.path == GpuPath::Gpu && run_.seq + 1 >= seq; }
    int depth() const { return run_.path == GpuPath::Gpu ? gl::depth_of(run_.label) : 1; }
    const GlFrameCmd* cmd(int64_t& at, fx& t) const
    {
        at = cmd_at_;
        t = cmd_t_;
        return cmd_at_ < 0 ? nullptr : &cmd_;
    }

private:
    enum class Try : uint8_t { Ok, Stale, Hold, Cap, Paint, Slot, Gone, Moved };
    struct Run {
        const char* label = "";
        int phase = -1;
        uint64_t seq = 0;
        int64_t at = 0;
        GpuPath path = GpuPath::None;
        int holds = 0;
        bool lost = false, moved = false;
        uint32_t run = 0, post = 0;
        bool post_stale = false, land = false;
        int posts = 0;
    };
    struct Src : GlSources {
        const GlTwins* twins = nullptr;
        bool source(const Op& o, GlSrc& s) const override { return twins->source(o, s); }
    };
    Try attempt(Frame& f, const FrameSources& src, Presenter& p, FrameHooks& h, const ShowOpts& o, GlStale& stale);
    Shown run(Frame& f, const FrameSources& src, Presenter& p, int64_t now, FrameHooks& h, const ShowOpts& o);
    bool probe_none(const Frame& f, Presenter& p, uint32_t epoch);
    void count(Try r);
    void say_cpu(const Frame& f, Try t, const GlStale* stale = nullptr);
    GpuSlotSize size(int role) const;

    CpuBackend cpu_;
    Presenter* p_ = nullptr;
    GlTwins* twins_ = nullptr;
    const std::vector<GpuSlotSize>* sizes_ = nullptr;
    Src src_;
    Run run_;
    GpuPaths paths_;
    GlFrameCmd cmd_;
    int64_t cmd_at_ = -1;
    fx cmd_t_ = 0;
    int64_t tick_ = kGpuUpTick, ahead_used_ = 0, spent_[3] = {};
    GlUps ups_;
    bool due_ = false, framed_ = false, rest_ = false;
    uint32_t probe_ = 0;
    bool probe_none_ = false;
    GlMiss miss_;
    uint8_t why_ = 0;
    GlHeld held_;
#ifndef FD_ALSA
    int force_ = 0, force_kind_ = 0;
#endif
};

}
