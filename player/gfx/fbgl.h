#pragma once
#include <atomic>
#include <cerrno>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <pthread.h>
#include <string>
#include <unistd.h>
#include <utility>
#include <vector>

#include "../board/board.h"
#include "present.h"

namespace fd {

class FbGlPresenter : public GpuDevice {
public:
    using S = SurfaceT<X888, Rows>;

    FbGlPresenter() = default;
    FbGlPresenter(const FbGlPresenter&) = delete;
    FbGlPresenter& operator=(const FbGlPresenter&) = delete;
    ~FbGlPresenter();

    bool open(const std::string& spec, bool screen);
    void record(std::vector<PresentCall>* v) { rec_ = v; }
    void set_touch_mark(const std::string&) {}
    void begin_frame(int64_t, int64_t)
    {
        scope_ = on_;
        gpu_frame_begin();
    }
    int64_t next_tick(int64_t, int64_t fallback) const { return fallback; }
    bool take_pace(PaceFrame&) { return false; }
    PresentMode mode() const { return mem_.mode(); }
    bool kick() const { return kick_; }
    std::string describe() const;
    template <class Add> void mem_regions(const Add& add) const
    {
        mem_.mem_regions(add);
        add("present.read", rb_px_.data(), rb_px_.capacity() * sizeof(uint32_t));
    }
    int64_t show_at(int64_t now_ms, bool learn = true) const;
    int period_ms() const { return mem_.period_ms(); }
    int64_t period_us() const { return board::kFbPeriodNs / 1000; }
    void set_show_lead(int ms) { mem_.set_show_lead(ms); }

    S draw_target() const { return mem_.draw_target(); }
    S warp_target() const { return mem_.warp_target(); }
    S turn_target() const { return warp_target(); }
    S screen() const { return mem_.screen(); }
    S last() const { return mem_.last(); }
    S shown(uint32_t* seq) const;

    bool pan_records() const { return on_; }
    int64_t convert_ns() const { return convert_ns_; }
    int64_t wait_ns() const { return wait_ns_; }
    uint32_t waits() const { return waits_; }
    uint32_t pans() const { return pans_; }
    uint32_t posted_seq() const { return screen_seq_; }
    uint32_t missed() const { return 0; }
    uint32_t busy() const { return 0; }
    uint32_t stale() const { return 0; }
    uint32_t failed() const { return failed_; }
    bool lost() const { return lost_; }
    int event_fd() const { return efd_; }
    bool ready();
    bool claim();
    int frame_wait(int64_t now_ms, int64_t drawn_ms);
    bool take_done(PanDone& d);
    bool pacing() const { return false; }
    uint32_t frame_presents() const { return mem_.frame_presents(); }
    uint32_t fulls() const { return mem_.fulls(); }
    uint32_t diff_misses() const { return 0; }

    void begin_full() { note(PresentOp::Full); }
    void begin_cover(Rect r) { note(PresentOp::Cover, r); }
    bool keeps_last() const { return false; }
    void present(Rect portrait_dirty);
    void present_warp();
    void present_turn();
    void flip();
    void sleep(bool on);
    void flush();
    void stop();

    static constexpr bool kScanCopy = true;
    static constexpr int kScanTargets = 3;
    static constexpr int kParts = 4;
    std::unique_lock<std::mutex> scan_lock() const { return std::unique_lock<std::mutex>(mu_); }
    uint32_t scan_next_seq() { return ++seq_; }
    uint32_t scan_screen_seq() { return screen_seq_ = ++seq_; }
    uint32_t scan_seq() const { return seq_; }
    uint32_t scan_cpu_seq() const { return cpu_seq_; }
    int scan_front(uint32_t* seq) const
    {
        *seq = front_seq_;
        return front_;
    }
    bool scan_on() const { return on_; }
    bool scan_pending(int* buf) const
    {
        if (buf)
            *buf = 0;
        return false;
    }
    int64_t scan_period_ns() const { return board::kFbPeriodNs; }
    int64_t scan_vbl_ns() const { return vbl_ns_; }
    bool scan_dark() const { return dark_; }
    bool scan_held() const { return held_; }
    bool scan_scope() const { return scope_; }
    void scan_owe(Rect p)
    {
        p = p.intersect(kScreen);
        owed_[0] = owed_[0].unite(p);
        owed_[1] = owed_[1].unite(p);
    }
    void scan_owe_full()
    {
        owed_[0] = owed_[1] = kScreen;
        cpu_full_ = true;
    }
    void scan_expire() {}
    bool scan_waiter()
    {
        if (!waiting_ || !claimable())
            return false;
        waiting_ = false;
        return true;
    }
    void scan_notify() { cv_.notify_all(); }
    void scan_event()
    {
        uint64_t one = 1;
        ssize_t n = write(efd_, &one, sizeof one);
        (void)n;
    }
    void scan_wake()
    {
        uint64_t one = 1;
        ssize_t n = write(gfd_, &one, sizeof one);
        (void)n;
    }
    void scan_target(int, const GpuBuf&) {}
    void scan_untarget(int) {}
    int scan_flip(int, uint32_t, int64_t& at)
    {
        at = 0;
        return EINVAL;
    }
    void scan_flipped() {}
    void scan_ready(int t, uint32_t seq);
    bool win_moves()
    {
        return stuck_ && stuck_at_ != gpu_done_seq() && std::exchange(stuck_, false);
    }
    void win_failed(int t)
    {
        lay_t_[t] = false;
        conv_t_[t] = 0;
        scan_owe_full();
    }
    void win_part(const Rect* parts, const Rect* painted, int n);
    void win_part_end();
    int win_part_b() const { return part_b_; }
    void win_part_posted(int t, uint32_t seq, uint32_t id, glproto::Spans& to);
    void win_readback(bool on)
    {
        std::lock_guard<std::mutex> lk(mu_);
        rb_on_ = on && on_;
    }
    bool win_mark(uint32_t seq)
    {
        if (rb_on_)
            rb_seq_[seq & 1] = seq;
        return rb_on_;
    }
    void win_slot(uint32_t seq)
    {
        std::lock_guard<std::mutex> lk(mu_);
        rb_seq_[seq & 1] = seq;
    }

private:
    void note(PresentOp op, Rect r = {})
    {
        if (rec_)
            rec_->push_back({op, r});
    }

    bool claimable() const;
    bool win_start();
    static void* win_entry(void* self);
    void win_run();
    void win_lost(const char* why);
    template <class Ready> bool win_wait(std::unique_lock<std::mutex>& lk, const char* where, Ready ready);
    bool win_scope(std::unique_lock<std::mutex>& lk);
    void win_frame(Rect portrait);
    void win_post();
    void win_settle(std::unique_lock<std::mutex>& lk);
    void win_close();

    std::vector<PresentCall>* rec_ = nullptr;
    PresenterT<X888, Rows> mem_;
    bool kick_ = false;
    bool on_ = false;
    int efd_ = -1;
    int qfd_ = -1;
    int gfd_ = -1;
    bool dthread_ = false;
    pthread_t dtid_{};
    mutable std::mutex mu_;
    std::condition_variable cv_;
    bool waiting_ = false;
    uint32_t seq_ = 0, cpu_seq_ = 0, front_seq_ = 0, screen_seq_ = 0;
    int front_ = 0;
    bool scope_ = false, held_ = false, dark_ = false, cpu_full_ = false;
    int lay_b_ = 0, lay_last_ = 1;
    uint32_t lay_seq_[2] = {};
    bool lay_t_[kScanTargets] = {};
    int64_t conv_t_[kScanTargets] = {};
    uint32_t win_seq_[kScanTargets] = {};
    Rect owed_[2] = {kScreen, kScreen}, rows_, own_;
    int part_b_ = -1, part_n_ = 0;
    Rect part_rows_[kParts];
    int64_t part_ns_ = 0;
    bool rb_on_ = false;
    uint32_t rb_seq_[2] = {};
    mutable std::vector<uint32_t> rb_px_;
    int64_t vbl_ns_ = 0;
    int64_t conv_ns_ = 0;
    int64_t convert_ns_ = 0;
    int64_t wait_ns_ = 0;
    uint32_t waits_ = 0;
    bool stuck_ = false;
    uint32_t stuck_at_ = 0;
    int stuck_said_ = 0;
    std::vector<PanDone> done_;
    std::atomic<bool> lost_{false};
    std::atomic<uint32_t> pans_{0}, failed_{0};
};

}
