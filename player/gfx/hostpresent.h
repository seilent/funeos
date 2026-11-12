#pragma once
#include <functional>
#include <string>
#include <vector>

#include "../core/log.h"
#include "present.h"
#include "wayland.h"

namespace fd {

static_assert(board::kDisplay == board::Display::Wayland, "a hosted board presents through wayland");

constexpr const char* kAppId = "net.seilent.funeos";

class HostPresenter {
public:
    using S = DrmPresenter::S;
    static_assert(std::is_same_v<S, WaylandPresenter::S>, "both presenters draw the same surface");

    static bool use_wayland(bool screen);
    bool open(const std::string& spec, bool screen);
    bool wayland() const { return wl_on_; }
    WaylandPresenter& wl() { return wl_; }
    DrmPresenter& drm() { return drm_; }

    void record(std::vector<PresentCall>* v) { drm_.record(v); }
    void set_tefail(const std::string& path) { drm_.set_tefail(path); }
    void begin_frame(int64_t now, int64_t target)
    {
        if (wl_on_)
            wl_.begin_frame(now, target);
        else
            drm_.begin_frame(now, target);
    }
    int64_t next_tick(int64_t now, int64_t fallback) const
    {
        return wl_on_ ? wl_.next_tick(now, fallback) : drm_.next_tick(now, fallback);
    }
    bool take_pace(PaceFrame& f) { return !wl_on_ && drm_.take_pace(f); }
    PresentMode mode() const { return wl_on_ ? wl_.mode() : drm_.mode(); }
    bool kick() const { return !wl_on_ && drm_.kick(); }
    std::string describe() const;
    int64_t show_at(int64_t now_ms, bool learn = true) const
    {
        return wl_on_ ? wl_.show_at(now_ms) : drm_.show_at(now_ms, learn);
    }
    int period_ms() const { return wl_on_ ? wl_.period_ms() : drm_.period_ms(); }
    int64_t period_us() const { return wl_on_ ? (int64_t)wl_.period_ms() * 1000 : drm_.period_us(); }
    void set_show_lead(int ms)
    {
        wl_.set_show_lead(ms);
        drm_.set_show_lead(ms);
    }

    S draw_target() const { return wl_on_ ? wl_.draw_target() : drm_.draw_target(); }
    S warp_target() const { return wl_on_ ? wl_.warp_target() : drm_.warp_target(); }
    S turn_target() const { return wl_on_ ? wl_.warp_target() : drm_.turn_target(); }
    S screen() const { return wl_on_ ? wl_.screen() : drm_.screen(); }
    S last() const { return wl_on_ ? wl_.last() : drm_.last(); }
    S shown(uint32_t* seq) const;

    bool pan_records() const { return !wl_on_ && drm_.pan_records(); }
    int64_t convert_ns() const { return wl_on_ ? 0 : drm_.convert_ns(); }
    int64_t wait_ns() const { return wl_on_ ? 0 : drm_.wait_ns(); }
    uint32_t waits() const { return wl_on_ ? 0 : drm_.waits(); }
    uint32_t pans() const { return wl_on_ ? 0 : drm_.pans(); }
    uint32_t posted_seq() const { return wl_on_ ? wl_.commits() : drm_.posted_seq(); }
    uint32_t missed() const { return wl_on_ ? 0 : drm_.missed(); }
    uint32_t busy() const { return wl_on_ ? 0 : drm_.busy(); }
    uint32_t stale() const { return wl_on_ ? 0 : drm_.stale(); }
    uint32_t failed() const { return wl_on_ ? 0 : drm_.failed(); }
    uint32_t blind() const { return wl_on_ ? 0 : drm_.blind(); }
    bool deaf() const { return !wl_on_ && drm_.deaf(); }
    int event_fd() const { return wl_on_ ? wl_.event_fd() : drm_.event_fd(); }
    bool ready() { return wl_on_ ? wl_.ready() : drm_.ready(); }
    bool claim() { return wl_on_ ? wl_.claim() : drm_.claim(); }
    bool take_done(PanDone& d) { return wl_on_ ? wl_.take_done(d) : drm_.take_done(d); }
    bool pacing() const { return !wl_on_ && drm_.pacing(); }
    uint32_t frame_presents() const { return wl_on_ ? wl_.frame_presents() : drm_.frame_presents(); }
    uint32_t fulls() const { return wl_on_ ? wl_.fulls() : drm_.fulls(); }
    uint32_t diff_misses() const { return wl_on_ ? 0 : drm_.diff_misses(); }

    void begin_full()
    {
        if (wl_on_)
            wl_.begin_full();
        else
            drm_.begin_full();
    }
    void begin_cover(Rect r)
    {
        if (wl_on_)
            wl_.begin_cover(r);
        else
            drm_.begin_cover(r);
    }
    bool keeps_last() const { return false; }
    void present(Rect dirty)
    {
        if (wl_on_)
            wl_.present(dirty);
        else
            drm_.present(dirty);
    }
    void present_warp()
    {
        if (wl_on_)
            wl_.present_warp();
        else
            drm_.present_warp();
    }
    void present_turn()
    {
        if (wl_on_)
            wl_.present_warp();
        else
            drm_.present_turn();
    }
    bool fb_burst() const { return !wl_on_ && drm_.fb_burst(); }
    bool burst_rows(const std::function<void(int, int)>& f) { return !wl_on_ && drm_.burst_rows(f); }
    void set_layer_k_source(std::function<fx()> f) { layer_k_src_ = std::move(f); }
    void flip()
    {
        if (!wl_on_) {
            drm_.flip();
            return;
        }
        if (layer_k_src_)
            wl_.set_layer_k(layer_k_src_());
        wl_.flip();
        if (!wl_.posted() || !wl_.layer_live())
            return;
        fx k = wl_.layer_k();
        if (k != kOne || k != posted_k_)
            log_info("funeos: layer k %.3f copy %llu ns\n", k / (double)kOne, (unsigned long long)wl_.last_copy_ns());
        posted_k_ = k;
    }
    void sleep(bool on)
    {
        if (wl_on_)
            wl_.sleep(on);
        else
            drm_.sleep(on);
    }
    void flush()
    {
        if (wl_on_)
            wl_.flush();
        else
            drm_.flush();
    }
    void stop()
    {
        wl_.stop();
        drm_.stop();
    }

    int display_fd() const { return wl_on_ ? wl_.display_fd() : -1; }
    bool pump() { return !wl_on_ || wl_.pump(); }
    bool blocked() const { return wl_on_ && wl_.blocked(); }
    bool lost() const { return wl_on_ && wl_.lost(); }
    bool closed() const { return wl_on_ && wl_.closed(); }
    bool activated() const { return !wl_on_ || wl_.activated(); }
    bool background() const { return wl_on_ && wl_.background(); }
    bool take_touch(std::vector<WlTouch>& out);

private:
    DrmPresenter drm_;
    WaylandPresenter wl_;
    std::function<fx()> layer_k_src_;
    fx posted_k_ = kOne;
    bool wl_on_ = false;
};

}
