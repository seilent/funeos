#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <sys/resource.h>

namespace fd::prof {

enum Sec : uint8_t {
    Rest,
    Events,
    Page,
    Layer0,
    Layer1,
    Ground,
    Fill,
    Project,
    ProjectSprite,
    DrawSprite,
    Swivel,
    Scrim,
    ScrimShifted,
    ScrimScaled,
    Mix,
    BlendScaled,
    BlendScaledPremul,
    MixScaledPremul,
    MipQp,
    MipMenu,
    MipSprite,
    MipBuild,
    Coverage,
    BlendBand,
    BlendShifted,
    Shade,
    Backdrop,
    Glyph,
    Copy,
    Wait,
    PanLayers,
    TouchDown,
    TouchMove,
    TouchUp,
    EventKey,
    PanPress,
    MoveWords,
    MoveSlice,
    MoveCompose,
    MovePresent,
    MoveTouch,
    MoveRetarget,
    Swipe,
    MoveTable,
    BlendScaledMaps,
    BlendScaledLinear,
    BlendScaledRect,
    FrameStrip,
    FrameMip,
    FrameQuad,
    Leave,
    GlyphUnion,
    GlyphBlend,
    MoveMask,
    MoveRoom,
    MoveKeys,
    WarpWhole,
    WarpCopy,
    WarpMask,
    Paint,
    PageBack,
    PopPage,
    MoveStart,
    MovePeek,
    QpText,
    QpLook,
    QpTiles,
    PlayBase,
    PlayArt,
    PlayPress,
    MipGround,
    MipOver,
    MipRing,
    NpRings,
    NpStatus,
    NpTimes,
    NpArt,
    NpText,
    AlbGround,
    AlbArt,
    AlbHeader,
    AlbRows,
    FrameFill,
    FrameCopy,
    FrameBlend,
    FramePainted,
    FrameMix,
    FrameRun,
    FrameRows,
    FrameGroup,
    FrameScrim,
    FramePaint,
    FramePlan,
    FrameDiff,
    NpStep,
    NpOps,
    TwinThumbs,
    NpSource,
    GroundCopy,
    LayBand,
    NpSlice,
    PlaySkip,
    VolText,
    NpSync,
    ArtAsk,
    VolStep,
    RowBuild,
    TurnBuild,
    TurnReach,
    FlatBuild,
    GroundInk,
    SaverGround,
    SaverSnap,
    SaverText,
    SaverFeed,
    SaverLay,
    SaverScene,
    SaverAsk,
    SaverMv,
    SaverSlot,
    SaverT16,
    SaverBegin,
    SaverArrange,
    SaverLaneLay,
    SaverCompose,
    SaverCollide,
    PressGlow,
    PageList,
    PageClear,
    PageCols,
    PageCut,
    FramePlate,
    FrameTone,
    kSecs
};

enum Src : uint8_t { Input, Timer, Art, Library, Link, Bt, kSrcs };

inline constexpr const char* kSecName[kSecs] = {"rest", "events", "page", "layer0", "layer1", "ground", "fill",
                                                "project", "project_sprite", "draw_sprite", "swivel", "scrim",
                                                "scrim_shifted", "scrim_scaled", "mix", "blend_scaled",
                                                "blend_scaled_premul", "mix_scaled_premul", "mip_qp", "mip_menu",
                                                "mip_sprite", "mip_build", "coverage_scaled", "blend_band",
                                                "blend_shifted", "shade_backdrop", "backdrop", "glyph", "copy", "wait",
                                                "pan_layers", "touch_down", "touch_move", "touch_up", "event_key",
                                                "pan_press", "move_words", "move_slice", "move_compose",
                                                "move_present", "move_touch", "move_retarget",
                                                "swipe", "move_table", "blend_scaled_maps", "blend_scaled_linear",
                                                "blend_scaled_rect", "frame_strip", "frame_mip", "frame_quad", "leave",
                                                "glyph_union", "glyph_blend", "move_mask", "move_room", "move_keys",
                                                "warp_whole", "warp_copy", "warp_mask", "paint", "page_back",
                                                "pop_page", "move_start", "move_peek", "qp_text", "qp_look",
                                                "qp_tiles", "play_base", "play_art", "play_press",
                                                "mip_ground", "mip_over", "mip_ring", "np_rings", "np_status",
                                                "np_times", "np_art", "np_text", "alb_ground", "alb_art",
                                                "alb_header", "alb_rows", "frame_fill", "frame_copy",
                                                "frame_blend", "frame_painted", "frame_mix", "frame_run",
                                                "frame_rows", "frame_group", "frame_scrim", "frame_paint",
                                                "frame_plan", "frame_diff", "np_step", "np_ops", "twin_thumbs",
                                                "np_source", "ground_copy", "lay_band",
                                                "np_slice", "play_skip", "vol_text", "np_sync", "art_ask", "vol_step",
                                                "row_build", "turn_build", "turn_reach", "flat_build", "ground_ink",
                                                "saver_ground", "saver_snap", "saver_text", "saver_feed", "saver_lay",
                                                "saver_scene", "saver_ask", "saver_mv", "saver_slot", "saver_t16",
                                                "saver_begin", "saver_arrange", "saver_lane_lay", "saver_compose",
                                                "saver_collide", "press_glow", "page_list", "page_clear", "page_cols",
                                                "page_cut", "frame_plate", "frame_tone"};
inline constexpr const char* kSrcName[kSrcs] = {"input", "timer", "art", "library", "link", "bt"};

struct Faults {
    uint32_t maj, min;
};

struct Acc {
    int64_t ns[kSecs];
    uint32_t n[kSecs];
    int64_t src[kSrcs];
    Faults flt[kSecs], src_flt[kSrcs];
};

struct Use {
    int64_t cpu = 0, stime = 0;
    long minflt = 0, majflt = 0, nvcsw = 0, nivcsw = 0;
    bool ok = true;
};

constexpr int kThreads = 9;

template <class T, size_t N> constexpr std::array<T, N> filled(T v)
{
    std::array<T, N> a{};
    for (T& x : a)
        x = v;
    return a;
}

struct Frame {
    Acc work{}, ev{};
    int64_t work_ns = 0, ev_ns = 0, cpu_ns = -1, ev_cpu_ns = -1;
    long nivcsw = -1, nvcsw = -1, minflt = -1, majflt = -1;
    long ev_nivcsw = -1, ev_nvcsw = -1, ev_minflt = -1, ev_majflt = -1;
    long fontbusy = -1, pgmajfault = -1, pswpin = -1, mhz = -1;
    long fontboost = -1, fontnice = -1, nr_vmscan_write = -1, nr_free_pages = -1;
    int64_t vmread_ns = -1, stime_ns = -1, ev_stime_ns = -1;
    int pan_t = -1, cpu = -1;
    int64_t dec_ns = -1, out_ns = -1, mix_ns = -1, font_ns = -1, art_ns = -1, queue_ns = -1, persist_ns = -1;
    int64_t kswapd_ns = -1, library_ns = -1, thr_span_ns = -1;
    int dec_nice = INT32_MIN;
    std::array<long, kThreads> thr_ut = filled<long, kThreads>(-1), thr_st = filled<long, kThreads>(-1);
    long clk_tck = -1;
    int64_t thr_read_ns = -1;
    int ui_rt = -1;
    int64_t ui_rt_sum = -1;
};

constexpr int kSlices = 32;
constexpr int kDepth = 16;

struct State {
    int depth = 0, skip = 0, src_depth = 0, pan_t = -1;
    Sec stack[kDepth];
    Src src_stack[kDepth];
    int64_t at = 0, src_at = 0;
    Acc* acc = nullptr;
    Acc work;
    struct Slice {
        int64_t start, end;
        Acc a;
        Use use;
    };
    Slice* slices = nullptr;
    int nslices = 0;
    bool ev_open = false;
    int64_t pan_end = -1, res_ns = 0;
    long majflt = -1, minflt = 0;
    Use u0, ev0;
};

inline bool g_on = false, g_faults = false;
inline State g;
inline thread_local bool tl_main = false;

inline int64_t clock_ns(clockid_t id)
{
    timespec t;
    clock_gettime(id, &t);
    return (int64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}

inline int64_t mono_ns() { return clock_ns(CLOCK_MONOTONIC); }

inline Use use_now()
{
    Use u;
    u.cpu = clock_ns(CLOCK_THREAD_CPUTIME_ID);
    rusage r;
    u.ok = getrusage(RUSAGE_THREAD, &r) == 0;
    if (u.ok) {
        u.minflt = r.ru_minflt;
        u.majflt = r.ru_majflt;
        u.nvcsw = r.ru_nvcsw;
        u.nivcsw = r.ru_nivcsw;
        u.stime = (int64_t)r.ru_stime.tv_sec * 1000000000 + (int64_t)r.ru_stime.tv_usec * 1000;
    }
    return u;
}

inline void use_add(Use& to, const Use& from, const Use& upto)
{
    to.cpu += upto.cpu - from.cpu;
    to.minflt += upto.minflt - from.minflt;
    to.majflt += upto.majflt - from.majflt;
    to.nvcsw += upto.nvcsw - from.nvcsw;
    to.nivcsw += upto.nivcsw - from.nivcsw;
    to.stime += upto.stime - from.stime;
    to.ok = to.ok && from.ok && upto.ok;
}

constexpr int64_t kCoarseNs = 1000000;

inline int64_t cpu_resolution()
{
    int64_t best = -1;
    for (int k = 0; k < 3; k++) {
        int64_t t0 = mono_ns(), a = clock_ns(CLOCK_THREAD_CPUTIME_ID), b = a;
        while (b == a && mono_ns() - t0 < 30000000)
            b = clock_ns(CLOCK_THREAD_CPUTIME_ID);
        if (b > a && (best < 0 || b - a < best))
            best = b - a;
    }
    return best;
}

inline void flt_add(Faults& to, const Faults& d)
{
    to.maj += d.maj;
    to.min += d.min;
}

inline void flt_base(const Use& u)
{
    g.majflt = u.ok ? u.majflt : -1;
    g.minflt = u.minflt;
}

inline void flt_mark()
{
    if (!g_faults || !g.depth)
        return;
    rusage r;
    bool ok = getrusage(RUSAGE_THREAD, &r) == 0;
    if (ok && g.majflt >= 0) {
        Faults d{(uint32_t)(r.ru_majflt - g.majflt), (uint32_t)(r.ru_minflt - g.minflt)};
        flt_add(g.acc->flt[g.stack[g.depth - 1]], d);
        if (g.src_depth && g.ev_open)
            flt_add(g.slices[g.nslices - 1].a.src_flt[g.src_stack[g.src_depth - 1]], d);
    }
    g.majflt = ok ? r.ru_majflt : -1;
    g.minflt = ok ? r.ru_minflt : 0;
}

inline void set_main() { tl_main = true; }

inline void set_pan_t(int t)
{
    if (g_on && tl_main)
        g.pan_t = t;
}

inline void set(bool on)
{
    if (on && !g.slices)
        g.slices = new State::Slice[kSlices];
    if (on && !g_on && !g.ev_open && !g.acc) {
        g.depth = g.skip = g.src_depth = 0;
        g.nslices = 0;
        g.pan_end = -1;
        if (!g.res_ns)
            g.res_ns = cpu_resolution();
    }
    g_on = on;
}

inline bool coarse() { return g.res_ns < 0 || g.res_ns >= kCoarseNs; }

inline bool enter_at(Sec s, int64_t t)
{
    if (!tl_main || !g.acc)
        return false;
    if (g.depth == kDepth) {
        g.skip++;
        return true;
    }
    flt_mark();
    if (g.depth)
        g.acc->ns[g.stack[g.depth - 1]] += t - g.at;
    g.stack[g.depth++] = s;
    g.acc->n[s]++;
    g.at = t;
    return true;
}

inline void leave_at(int64_t t)
{
    if (g.skip) {
        g.skip--;
        return;
    }
    if (!g.depth || !g.acc)
        return;
    flt_mark();
    g.acc->ns[g.stack[--g.depth]] += t - g.at;
    g.at = t;
}

inline bool enter(Sec s) { return tl_main && g.acc && enter_at(s, mono_ns()); }
inline void leave() { leave_at(mono_ns()); }

struct Scope {
    bool in;
    explicit Scope(Sec s) : in(g_on && enter(s)) {}
    ~Scope()
    {
        if (in)
            leave();
    }
    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;
};

inline bool src_enter_at(Src s, int64_t t)
{
    if (!tl_main || !g.ev_open || g.src_depth == kDepth)
        return false;
    flt_mark();
    Acc& a = g.slices[g.nslices - 1].a;
    if (g.src_depth)
        a.src[g.src_stack[g.src_depth - 1]] += t - g.src_at;
    g.src_stack[g.src_depth++] = s;
    g.src_at = t;
    return true;
}

inline void src_leave_at(int64_t t)
{
    if (!g.src_depth || !g.ev_open)
        return;
    flt_mark();
    g.slices[g.nslices - 1].a.src[g.src_stack[--g.src_depth]] += t - g.src_at;
    g.src_at = t;
}

inline bool src_begin(Src s) { return g_on && s < kSrcs && tl_main && g.ev_open && src_enter_at(s, mono_ns()); }

inline void src_end(bool in)
{
    if (in)
        src_leave_at(mono_ns());
}

struct Source {
    bool in;
    explicit Source(Src s) : in(src_begin(s)) {}
    ~Source() { src_end(in); }
    Source(const Source&) = delete;
    Source& operator=(const Source&) = delete;
};

inline void ev_open_at(int64_t t)
{
    if (!g_on || !tl_main || g.ev_open || g.acc)
        return;
    if (g.nslices == kSlices) {
        g.nslices--;
    } else {
        memset(&g.slices[g.nslices].a, 0, sizeof(Acc));
        g.slices[g.nslices].use = Use{};
        g.slices[g.nslices].start = t;
    }
    g.nslices++;
    g.acc = &g.slices[g.nslices - 1].a;
    g.ev_open = true;
    g.depth = g.skip = g.src_depth = 0;
    g.ev0 = use_now();
    flt_base(g.ev0);
    enter_at(Events, t);
}

inline void ev_close_at(int64_t t)
{
    if (!g.ev_open)
        return;
    while (g.src_depth)
        src_leave_at(t);
    while (g.depth)
        leave_at(t);
    g.slices[g.nslices - 1].end = t;
    use_add(g.slices[g.nslices - 1].use, g.ev0, use_now());
    g.acc = nullptr;
    g.ev_open = false;
    g.skip = 0;
}

inline void ev_open()
{
    if (g_on)
        ev_open_at(mono_ns());
}

inline void ev_close()
{
    if (g.ev_open)
        ev_close_at(mono_ns());
}

inline void idle()
{
    if (!g.ev_open)
        g.nslices = 0;
}

inline void pan_returned(int64_t t)
{
    if (t > g.pan_end)
        g.pan_end = t;
}

inline bool frame_begin_at(int64_t t)
{
    if (!g_on || !tl_main)
        return false;
    ev_close_at(t);
    memset(&g.work, 0, sizeof g.work);
    g.acc = &g.work;
    g.depth = g.skip = 0;
    g.pan_t = -1;
    enter_at(Rest, t);
    g.u0 = use_now();
    flt_base(g.u0);
    return true;
}

inline void frame_end_at(int64_t t, Frame& out)
{
    out = Frame{};
    if (g.acc != &g.work)
        return;
    while (g.depth)
        leave_at(t);
    g.acc = nullptr;
    g.skip = 0;
    out.pan_t = g.pan_t;
    Use w;
    use_add(w, g.u0, use_now());
    out.cpu_ns = w.cpu;
    if (w.ok) {
        out.nivcsw = w.nivcsw;
        out.nvcsw = w.nvcsw;
        out.minflt = w.minflt;
        out.majflt = w.majflt;
        out.stime_ns = w.stime;
    }
    out.work = g.work;
    for (int s = 0; s < kSecs; s++)
        out.work_ns += g.work.ns[s];
    Use e;
    bool any = false;
    for (int i = 0; i < g.nslices; i++) {
        const State::Slice& sl = g.slices[i];
        if (sl.end <= g.pan_end)
            continue;
        out.ev_ns += sl.end - sl.start;
        for (int s = 0; s < kSecs; s++) {
            out.ev.ns[s] += sl.a.ns[s];
            out.ev.n[s] += sl.a.n[s];
            flt_add(out.ev.flt[s], sl.a.flt[s]);
        }
        for (int s = 0; s < kSrcs; s++) {
            out.ev.src[s] += sl.a.src[s];
            flt_add(out.ev.src_flt[s], sl.a.src_flt[s]);
        }
        use_add(e, Use{}, sl.use);
        any = true;
    }
    if (any) {
        out.ev_cpu_ns = e.cpu;
        if (e.ok) {
            out.ev_nivcsw = e.nivcsw;
            out.ev_nvcsw = e.nvcsw;
            out.ev_minflt = e.minflt;
            out.ev_majflt = e.majflt;
            out.ev_stime_ns = e.stime;
        }
    }
    g.nslices = 0;
}

}
