#pragma once
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <vector>

#include "canvas.h"

namespace fd {

enum class PresentMode { Direct, Copy, Warp };

struct PanDone {
    uint32_t seq;
    int64_t write_ns, pan_ns, end_ns;
    bool ok = true;
#if defined(FD_DRM) || defined(FD_GL)
    int64_t gpu_ns = -1, ready_ns = -1, post_ns = -1, done_ns = -1, sent_ns = -1;
    bool win = false;
#endif
};

#if defined(FD_DRM) || defined(FD_GL)
inline int64_t gpu_part(const PanDone& d)
{
    return d.gpu_ns - std::clamp<int64_t>(d.done_ns, 0, std::max<int64_t>(0, d.gpu_ns));
}
#endif

inline int frame_wait_ms(int64_t period_us, bool claimed, int64_t now_ms, int64_t drawn_ms)
{
    if (!claimed)
        return (int)((period_us + 999) / 1000);
    return (int)std::clamp<int64_t>(drawn_ms + period_us / 1000 - now_ms, 0, period_us / 1000);
}

template <class F, class L> class PresenterT;

template <> class PresenterT<X888, Rows> {
public:
    using S = SurfaceT<X888, Rows>;

    void open(PresentMode mode, bool cpu = true)
    {
        mode_ = mode;
        cpu_ = cpu;
        if (!cpu)
            return;
        if (mode_ != PresentMode::Direct) {
            back_buf_.assign((size_t)kPortraitW * kPortraitH, 0);
            back_ = {back_buf_.data(), kPortraitW};
        }
        mem_fb_.assign((size_t)kPortraitW * kPortraitH, 0);
        fb_ = {mem_fb_.data(), kPortraitW};
    }
    PresentMode mode() const { return mode_; }
    bool cpu() const { return cpu_; }
    int64_t show_at(int64_t now_ms, bool = true) const { return now_ms + show_lead_ms_; }
    int period_ms() const { return 16; }
    void set_show_lead(int ms) { show_lead_ms_ = ms; }

    S draw_target() const
    {
        need();
        return mode_ == PresentMode::Direct ? fb_ : back_;
    }
    S warp_target() const
    {
        need();
        return mode_ == PresentMode::Copy ? back_ : fb_;
    }
    S screen() const { return mode_ == PresentMode::Warp && !warped_ ? back_ : fb_; }
    S last() const { return {}; }
    uint32_t frame_presents() const { return frame_presents_; }
    uint32_t fulls() const { return fulls_; }
    template <class Add> void mem_regions(const Add& add) const
    {
        add("present.back", back_buf_.data(), back_buf_.capacity() * sizeof(uint32_t));
        add("present.fb", mem_fb_.data(), mem_fb_.capacity() * sizeof(uint32_t));
    }

    void present(Rect dirty)
    {
        need();
        presents_++;
        if (covers(dirty))
            fulls_++;
        sync(dirty);
    }
    void sync(Rect dirty)
    {
        bool full = covers(dirty);
        if (mode_ == PresentMode::Copy || (mode_ == PresentMode::Warp && warped_ && !full))
            copy_rows(dirty);
        if (full)
            warped_ = false;
    }
    void present_warp()
    {
        need();
        presents_++;
        fulls_++;
        if (mode_ == PresentMode::Copy)
            copy_rows(kScreen);
        warped_ = true;
    }
    void flip()
    {
        frame_presents_ = presents_;
        presents_ = 0;
    }

private:
    void need() const
    {
        if (cpu_)
            return;
        fprintf(stderr, "funeos: a frame drawn by the cpu, and the player has the gpu alone\n");
        abort();
    }
    static bool covers(Rect r) { return r.x0 <= 0 && r.y0 <= 0 && r.x1 >= kPortraitW && r.y1 >= kPortraitH; }
    void copy_rows(Rect p)
    {
        p = p.intersect(kScreen);
        if (p.empty())
            return;
        for (int y = p.y0; y < p.y1; y++)
            copy_px(fb_.row(y) + p.x0, back_.row(y) + p.x0, p.x1 - p.x0);
    }

    PresentMode mode_ = PresentMode::Copy;
    std::vector<uint32_t> back_buf_;
    std::vector<uint32_t> mem_fb_;
    uint32_t presents_ = 0;
    uint32_t frame_presents_ = 0;
    uint32_t fulls_ = 0;
    int show_lead_ms_ = 0;
    bool warped_ = false, cpu_ = true;
    S back_;
    S fb_;
};

}
