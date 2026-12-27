#pragma once
#include <atomic>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <functional>
#include <linux/fb.h>
#include <mutex>
#include <pthread.h>
#include <string>
#include <unistd.h>
#include <vector>

#include "../core/monocond.h"
#include "canvas.h"
#include "mempresent.h"
#ifdef FD_DRM
#include <deque>
#include <drm/drm_mode.h>
#include <memory>
#include <type_traits>
#include <utility>

#include "drm.h"
#include "gpualloc.h"

struct drm_event_vblank;
#endif
#ifdef FD_GL
#include "glclient.h"
#include "gpudev.h"
#include "gpuslot.h"
#endif

namespace fd {

enum class Pace { None, Kick, Wait, Te };

constexpr uint16_t kPoison = 0xF81F;

using FbIoctl = int (*)(int fd, unsigned long req, void* arg);

inline long irq_count(const char* text, const char* name)
{
    const char* p = strstr(text, name);
    if (!p)
        return -1;
    while (p > text && p[-1] != '\n')
        p--;
    p = strchr(p, ':');
    return p ? strtol(p + 1, nullptr, 10) : -1;
}

inline long irq_read(int& fd, const char* name)
{
    if (fd < 0)
        fd = open("/proc/interrupts", O_RDONLY | O_CLOEXEC);
    char buf[4096];
    ssize_t r = fd < 0 ? -1 : pread(fd, buf, sizeof buf - 1, 0);
    if (r <= 0)
        return -1;
    buf[r] = 0;
    return irq_count(buf, name);
}

uint16_t rgb565(uint32_t rgb);

constexpr int kTurnBand = 8;
constexpr int64_t kTeFirstWake = 1900000;
void turn_rows(const SurfaceT<X888, Rot>& fb, const SurfaceT<X888, Rows>& back, Rect mem, uint32_t* band);

extern std::atomic<uint32_t> g_present_check_fails;

struct PaceSeam {
    int64_t (*now)(void* ctx) = nullptr;
    void (*sleep_until)(void* ctx, int64_t ns) = nullptr;
    void (*wrote)(void* ctx, int r0, int r1, int px) = nullptr;
    int64_t (*cpu)(void* ctx) = nullptr;
    void* ctx = nullptr;
};

enum class PresentOp : uint8_t { Full, Cover, Dirty, Warp, Turn, Flip };

struct PresentCall {
    PresentOp op;
    Rect r;
};

struct PaceFrame {
    int64_t spin_ns = -1, wake_ns = -1, gate_ns = 0, late_path_ns = 0;
    bool late = false, unlocked = false, missed = false, heavy = false;
    int risky = 0, gates = 0, dropped = 0;
    int late_path = 0, path_waited = 0, path_started = 0, path_quick = 0, path_none = 0, path_ontime = 0;
    int path_early = 0;
};

struct PanelTiles {
    static constexpr int kSide = 8, kCols = (kPortraitW + kSide - 1) / kSide, kRows = (kPortraitH + kSide - 1) / kSide;
    uint64_t row[kRows] = {};

    static uint64_t cols(int c0, int c1) { return c1 > c0 ? (~0ull >> (64 - (c1 - c0))) << c0 : 0; }
    void add(Rect r)
    {
        r = r.intersect(kScreen);
        if (r.empty())
            return;
        uint64_t m = cols(r.x0 / kSide, (r.x1 + kSide - 1) / kSide);
        for (int y = r.y0 / kSide; y < (r.y1 + kSide - 1) / kSide; y++)
            row[y] |= m;
    }
    void cut(Rect r)
    {
        r = r.intersect(kScreen);
        if (r.empty())
            return;
        uint64_t m = cols((r.x0 + kSide - 1) / kSide, r.x1 / kSide);
        for (int y = (r.y0 + kSide - 1) / kSide; y < r.y1 / kSide; y++)
            row[y] &= ~m;
    }
    void add(const PanelTiles& t)
    {
        for (int y = 0; y < kRows; y++)
            row[y] |= t.row[y];
    }
    void keep(const PanelTiles& t)
    {
        for (int y = 0; y < kRows; y++)
            row[y] &= t.row[y];
    }
    int count(uint64_t of = ~0ull) const
    {
        int n = 0;
        for (uint64_t r : row)
            n += __builtin_popcountll(r & of);
        return n;
    }
    Rect bounds() const
    {
        uint64_t any = 0;
        int y0 = kRows, y1 = 0;
        for (int y = 0; y < kRows; y++)
            if (row[y]) {
                any |= row[y];
                y0 = std::min(y0, y);
                y1 = y + 1;
            }
        if (!any)
            return {};
        return {__builtin_ctzll(any) * kSide, y0 * kSide, (64 - __builtin_clzll(any)) * kSide, y1 * kSide};
    }
};

class RotPresenter {
public:
    using S = SurfaceT<X888, Rows>;

    ~RotPresenter();

    bool open(const std::string& spec, bool screen);
    bool open_fb(const std::string& spec, int fd, FbIoctl io, void* map);
    PresentMode mode() const { return mode_; }
    bool kick() const { return kick_; }
    Pace pace() const { return pace_; }
    bool paced() const { return te_on(); }
    int64_t pace_period() const { return te_t_; }
    void set_pace_seam(const PaceSeam& s) { seam_ = s; }
    void set_touch_mark(const std::string&) {}
    void set_one_page(bool on) { one_ = on; }
    void begin_frame(int64_t now, int64_t target);
    int64_t next_tick(int64_t now, int64_t fallback) const;
    void coming(bool home) { home_next_ = home; }
    bool first_rested(int64_t now) const { return te_first_ && te_on() && rested(now); }
    int64_t rest_at() const;
    bool take_pace(PaceFrame& f);
    std::string describe() const;
    template <class Add> void mem_regions(const Add& add) const
    {
        add("present.back", back_buf_.data(), back_buf_.capacity() * sizeof(uint32_t));
        add("present.band", band_.data(), band_.capacity() * sizeof(uint32_t));
        add("present.fb", mem_fb_.data(), mem_fb_.capacity() * sizeof(uint32_t));
    }
    int64_t show_at(int64_t now_ms, bool = true) const { return now_ms + show_lead_ms_; }
    int period_ms() const { return 16; }
    int64_t period_us() const { return te_t_ / 1000; }
    void set_show_lead(int ms) { show_lead_ms_ = ms; }

    S draw_target() const
    {
        takes_++;
        return back_;
    }
    S warp_target() const
    {
        takes_++;
        return back_;
    }
    S turn_target() const
    {
        takes_++;
        return back_;
    }
    S screen() const { return back_; }
    S last() const { return {}; }
    uint32_t takes() const { return takes_; }

    bool pan_records() const { return false; }
    int64_t wait_ns() const { return wait_ns_; }
    uint32_t waits() const { return 0; }
    uint32_t pans() const { return pans_; }
    int64_t last_due() const
    {
        bool on = te_on() && te_l_ >= 0 && te_last_pan_ >= 0 && te_last_seq_ == pans_ && fresh(clock_now());
        return on ? due(te_last_pan_) : -1;
    }
    uint32_t posted_seq() const { return 0; }
    int event_fd() const { return -1; }
    bool ready() { return true; }
    bool claim() { return true; }
    int frame_wait(int64_t now_ms, int64_t drawn_ms) { return frame_wait_ms(period_us(), claim(), now_ms, drawn_ms); }
    bool take_done(PanDone&) { return false; }
    bool pacing() const { return false; }
    uint32_t frame_presents() const { return frame_presents_; }
    uint32_t fulls() const { return fulls_; }
    uint32_t diff_misses() const { return 0; }

    void begin_full() {}
    void begin_cover(Rect) {}
    bool keeps_last() const { return true; }
    void changed(const PanelTiles& t);
    void present(Rect portrait_dirty);
    void present_warp() { present(kScreen); }
    void present_turn() { present(kScreen); }
    void flip();
    bool page_free() { return true; }
    void sleep(bool on);
    void flush();
    void stop();

private:
    bool mode_from(const std::string& spec);
    bool attach(int fd, FbIoctl io, void* map);
    bool start();
    static void* entry(void* self);
    void run();
    void copy_tiles(PanelTiles& t, Rect mem, bool solid);
    void post();
    void pan();
    void page_post();
    bool te_on() const { return pace_ == Pace::Te && fd_ >= 0 && !two_; }
    int64_t clock_now() const;
    int64_t clock_cpu() const;
    void clock_sleep(int64_t ns);
    int64_t spin();
    void sample(int64_t l);
    int64_t l_after(int64_t t) const;
    int64_t rest_after(int64_t t) const;
    bool fresh(int64_t now) const;
    int64_t slack() const;
    int64_t cutoff(int64_t l) const;
    int64_t due(int64_t pan) const;
    bool amb(int64_t pan) const;
    int probe(int64_t l);
    void note_work();
    int64_t work_last() const;
    int64_t work_min() const;
    int64_t wake_min() const;
    int64_t copy_min() const;
    int64_t work_pred() const;
    bool rested(int64_t now) const;
    void sync();
    void late_sync(int64_t l, int64_t now);
    void rest_learn(int64_t l);
    bool acquire(bool cpu);
    void wrote(int r0, int r1, Rect mem);
    bool heavy() const;
    int64_t early(Rect mem, Rect asked) const;
    void burst(Rect mem);
    int64_t start_gate(Rect mem, int64_t l) const;
    int64_t wait_to(int64_t at);
    void write(Rect mem);
    int64_t gate(int row_end, int64_t l) const;
    void te_reset();

    PresentMode mode_ = PresentMode::Copy;
    bool kick_ = true;
    Pace pace_ = Pace::Kick;
    PaceSeam seam_;
    bool te_logged_ = false;
    bool synced_ = false;
    int64_t te_l_ = -1;
    int64_t te_t_ = 16672600;
    uint32_t te_l_pans_ = 0;
    static constexpr int64_t kRestSeed = 16651000;
    int64_t te_rt_ = kRestSeed;
    bool te_first_ = true, home_next_ = false;
    int64_t rest_v_[3] = {};
    int rest_n_ = 0;
    int64_t rest_l_ = -1;
    int64_t rest_t_ = 0;
    int64_t rest_x_ = 0;
    std::vector<int64_t> te_iv_;
    int te_strikes_ = 0;
    bool te_ok_ = false;
    bool te_grid_ = false;
    int64_t te_pan_ = -1;
    int64_t te_last_pan_ = -1;
    uint32_t te_last_seq_ = 0;
    int64_t te_pan_margin_ = 0;
    int64_t te_sync_l_ = -1;
    int64_t te_sample_at_ = -1;
    long te_irq_ = -1;
    int irq_fd_ = -1;
    mutable bool te_now_ = false;
    int64_t spin_at_ = -1;
    int acq_polls_ = 0;
    int64_t acq_first_ = 0;
    int64_t acq_gap_ = 0;
    int64_t acq_over_ = 0;
    int64_t acq_cpu_ = -1;
    int64_t frame_at_ = -1;
    int64_t frame_wake_ = -1;
    int64_t work_[8] = {};
    int64_t wake_[8] = {};
    int64_t copy_[8] = {};
    bool light_[8] = {};
    int work_n_ = 0;
    int work_slot_ = -1;
    int64_t copy_ns_ = 0;
    int64_t kpx_ns_ = 51200;
    int64_t early_ = 0, px_ = 0;
    bool solid_ = false;
    PaceFrame pf_;
    int fd_ = -1;
    FbIoctl io_ = nullptr;
    bool own_ = false;
    fb_var_screeninfo var_{};
    void* map_ = nullptr;
    size_t len_ = 0;
    bool one_ = false;
    bool two_ = false;
    int shown_ = 0;
    int flying_ = -1;
    uint32_t* page_[2] = {};
    PanelTiles owed_[2];
    std::mutex mu_;
    std::condition_variable cv_;
    pthread_t tid_{};
    bool thread_ = false;
    bool quit_ = false;
    uint32_t pans_ = 0;
    int64_t wait_ns_ = 0;
    std::vector<uint32_t> back_buf_;
    std::vector<uint32_t> band_;
    std::vector<uint32_t> mem_fb_;
    uint32_t presents_ = 0;
    uint32_t frame_presents_ = 0;
    uint32_t fulls_ = 0;
    mutable uint32_t takes_ = 0;
    int show_lead_ms_ = 0;
    bool scope_ = false;
    bool held_ = false;
    PanelTiles dirty_, changed_;
    Rect asked_{}, whole_{};
    bool parts_ = false;
    uint32_t shown_takes_ = 0, changed_take_ = 0;
    bool any_shown_ = false, changed_on_ = false;
    S back_;
    SurfaceT<X888, Rot> fb_;
};

template <> class PresenterT<R565, Rows> {
public:
    using S = SurfaceT<R565, Rows>;

    PresenterT();
    ~PresenterT();

    void record(std::vector<PresentCall>* v) { rec_ = v; }
    void set_marker(const std::string& path) { marker_ = path; }
    bool open(const std::string& spec, bool screen);
    bool open_fb(const std::string& spec, int fd, FbIoctl io, void* map);
    bool open_fb(const std::string& spec, int fd, FbIoctl io, void* map, bool threaded);
    bool open_fb(const std::string& spec, int fd, FbIoctl io, void* map, bool threaded, bool flip);
    PresentMode mode() const { return mode_; }
    bool kick() const { return kick_; }
    std::string describe() const;
    template <class Add> void mem_regions(const Add& add) const
    {
        add("present.back", back_.data(), back_.capacity() * sizeof(uint16_t));
        add("present.ram", ram_.data(), ram_.capacity() * sizeof(uint16_t));
        add("present.rambuf", rambuf_.data(), rambuf_.capacity() * sizeof(uint16_t));
    }
    bool flips() const { return two_; }
    void set_touch_mark(const std::string&) {}
    void begin_frame(int64_t, int64_t) {}
    int64_t next_tick(int64_t, int64_t fallback) const { return fallback; }
    bool take_pace(PaceFrame&) { return false; }
    int64_t show_at(int64_t now_ms, bool learn = true);
    int period_ms();
    int64_t period_us() const { return fd_ < 0 ? 16667 : (int64_t)period_us_.load(std::memory_order_relaxed); }
    void set_show_lead(int ms) { show_lead_ms_ = ms; }
    void set_clock(int64_t (*f)()) { clock_ = f; }

    S draw_target();
    S warp_target() { return draw_target(); }
    S turn_target() { return warp_target(); }
    S screen() const;
    S last() const;
    Rect flipped() const { return flipped_; }
    int shown_page() const { return shown_; }

    bool pan_records() const { return fd_ >= 0; }
    int64_t wait_ns() const { return wait_ns_; }
    uint32_t waits() const { return waits_; }
    uint32_t pans() const { return pans_; }
    uint32_t posted_seq() const { return seq_; }
    uint32_t failed_pans() const { return failed_pans_; }
    uint32_t poison_hits() const { return poison_hits_; }
    uint32_t diff_misses() const { return diff_misses_; }
    uint32_t frame_presents() const { return frame_presents_; }
    uint32_t fulls() const { return fulls_; }
    int event_fd() const { return efd_; }
    bool threaded() const { return thread_; }
    int set_thread_policy(int policy, int level);
    int thread_policy() const;
    bool thread_clock(clockid_t* c) const;
    bool ready();
    bool claim();
    int frame_wait(int64_t now_ms, int64_t drawn_ms) { return frame_wait_ms(period_us(), claim(), now_ms, drawn_ms); }
    bool pacing();
    bool take_done(PanDone& d);

    void begin_full();
    void begin_cover(Rect r);
    bool keeps_last() const { return true; }
    void present(Rect portrait_dirty);
    void present_warp();
    void present_turn();
    void flip();
    bool page_free();
    void sleep(bool on);
    void flush();
    void stop();

private:
    void note(PresentOp op, Rect r = {})
    {
        if (rec_)
            rec_->push_back({op, r});
    }

    std::vector<PresentCall>* rec_ = nullptr;
    enum class Phase { Idle, Writing, Panning };
    enum class Pages { Auto, One, Two };

    bool mode_from(const std::string& spec);
    bool attach(int fd, FbIoctl io, void* map, bool threaded);
    void start();
    static void* entry(void* self);
    void run();
    bool busy() const;
    void wait_free(std::unique_lock<std::mutex>& lk);
    void take_targets();
    void copy_rect(uint16_t* dst, const uint16_t* src, Rect r);
    void fill_rect(uint16_t* dst, Rect r, uint16_t v);
    void write_rows(Rect r, bool first);
    bool pan_to(int page, uint32_t seq, int64_t write_ns);
    void learn_pan(int64_t write_ns, int64_t t1, int64_t t2);
    void publish_period();
    int64_t clk() const;
    void check_post(int page, Rect allowed);
    void end_frame();

    PresentMode mode_ = PresentMode::Copy;
    bool kick_ = true;
    Pages want_pages_ = Pages::Auto;
    std::string marker_;
    int fd_ = -1;
    FbIoctl io_ = nullptr;
    bool own_ = false;
    fb_var_screeninfo var_{};
    void* map_ = nullptr;
    size_t len_ = 0;
    bool two_ = false;
    bool rampage_ = false;
    bool check_ = false;
    int line_ = kPortraitW;
    uint16_t* page_[2] = {};
    std::vector<uint16_t> ram_;
    std::vector<uint16_t> back_;
    std::vector<uint16_t> rambuf_;
    int64_t free_delay_ns_ = 0;
    bool first_ = true;
    int shown_ = 0;
    int hidden_ = 1;
    int last_ = -1;
    Rect stale_[2]{};
    Rect saved_stale_{};
    bool open_frame_ = false;
    bool full_ = false;
    bool in_ram_ = false;
    Rect cover_{};
    Rect dirty_{};
    Rect flipped_{};
    uint32_t presents_ = 0;
    uint32_t frame_presents_ = 0;
    uint32_t fulls_ = 0;
    int64_t wait_ns_ = 0;
    uint32_t waits_ = 0;
    uint32_t seq_ = 0;
    std::atomic<uint32_t> pans_{0};
    uint32_t failed_pans_ = 0;
    bool failed_ = false;
    uint32_t poison_hits_ = 0;
    uint32_t diff_misses_ = 0;
    int efd_ = -1;
    bool thread_ = false;
    bool threaded_ = false;
    pthread_t tid_{};
    fb_var_screeninfo pan_var_{};
    std::mutex mu_;
    std::condition_variable cv_;
    Phase phase_ = Phase::Idle;
    bool posted_ = false;
    bool waiting_ = false;
    bool quit_ = false;
    uint32_t slot_seq_ = 0;
    int slot_page_ = 0;
    Rect slot_rect_{};
    bool slot_first_ = false;
    std::vector<PanDone> done_;
    int show_lead_ms_ = 0;
    int64_t (*clock_)() = nullptr;
    int64_t vsync_ns_ = -1, vsync_period_ns_ = 16666667;
    int64_t write_t0_ns_ = 0, pan_t1_ns_ = 0, pan_est_ns_ = 16700000, write_est_ns_ = 300000;
    int64_t rest_est_ns_ = 4000000, show_call_ns_ = 0;
    std::atomic<uint32_t> period_us_{16667};
};

#ifdef FD_DRM
enum class FirstPath : uint8_t { None, Flip, Crtc };

struct ShowState {
    uint32_t shown = 0, crtcs = 0, events = 0, late = 0, err_after = 0;
    uint32_t conn = 0, crtc_id = 0;
    bool crtc = false;
    FirstPath first = FirstPath::None;
    std::string err;
};

#ifdef FD_GL
class DrmPresenter : public GpuDevice {
#else
class DrmPresenter {
#endif
public:
    using S = SurfaceT<X888, Rows>;

    ~DrmPresenter();

    bool open(const std::string& spec, bool screen, bool cpu = true);
    bool open_drm(const std::string& spec, int fd, DrmIoctl io, DrmMap map);
    void record(std::vector<PresentCall>* v) { rec_ = v; }
    void set_touch_mark(const std::string& path) { touch_mark_ = path; }
#ifdef FD_BOARD_DX160
    void dark_tick(int64_t now_ms, bool quiet, bool sink_open);
    int64_t dark_next() const { return dark_at_; }
#endif
    void begin_frame(int64_t, int64_t)
    {
        scope_ = on_;
#ifdef FD_GL
        gpu_frame_begin();
#endif
    }
    int64_t next_tick(int64_t, int64_t fallback) const { return fallback; }
    bool take_pace(PaceFrame&) { return false; }
    PresentMode mode() const { return mem_.mode(); }
    bool kick() const { return kick_; }
    std::string describe() const;
    template <class Add> void mem_regions(const Add& add) const { mem_.mem_regions(add); }
    int64_t show_at(int64_t now_ms, bool learn = true) const { return mem_.show_at(now_ms, learn); }
    int period_ms() const { return mem_.period_ms(); }
    int64_t period_us() const { return period_ns_ > 0 ? period_ns_ / 1000 : 16667; }
    void set_show_lead(int ms) { mem_.set_show_lead(ms); }

    S draw_target() const { return mem_.draw_target(); }
    S warp_target() const { return mem_.warp_target(); }
    S turn_target() const { return warp_target(); }
    S screen() const;
    S last() const { return mem_.last(); }
    S shown(uint32_t* seq) const;

    bool pan_records() const { return on_; }
    int64_t convert_ns() const { return convert_ns_; }
    int64_t wait_ns() const { return wait_ns_; }
    uint32_t waits() const { return waits_; }
    uint32_t pans() const { return pans_; }
    uint32_t posted_seq() const { return screen_seq_; }
    uint32_t missed() const { return missed_; }
    uint32_t busy() const { return busy_; }
    uint32_t stale() const { return stale_; }
    uint32_t failed() const { return failed_; }
    bool lost() const { return lost_; }
    ShowState show_state() const;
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
    S rows_out();
    void rows_wrote(Rect r);

#ifdef FD_GL
    static constexpr bool kScanCopy = false;
    static constexpr int kScanTargets = 3;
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
            *buf = pend_buf_;
        return pending_;
    }
    int64_t scan_period_ns() const { return period_ns_; }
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
    void scan_expire() { drm_expire(); }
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
    void scan_target(int t, const GpuBuf& b) { tgt_[t] = b; }
    void scan_untarget(int t) { tgt_[t] = GpuBuf{}; }
    int scan_flip(int t, uint32_t seq, int64_t& at)
    {
        int64_t conv = conv_ns_;
        conv_ns_ = 0;
        int e = drm_page(2 + t, seq);
        if (e)
            conv_ns_ = conv;
        at = flip_ns_;
        return e;
    }
    void scan_flipped()
    {
        retry_ = false;
        scan_owe_full();
    }
    void scan_ready(int, uint32_t) {}
#endif

private:
    void note(PresentOp op, Rect r = {})
    {
        if (rec_)
            rec_->push_back({op, r});
    }

    bool drm_attach(const std::string& spec, int fd, DrmIoctl io, DrmMap map, bool own);
    bool drm_setup();
    bool drm_shown(const drm_mode_modeinfo& mode);
    bool drm_set(uint32_t fb, const drm_mode_modeinfo& mode);
#ifdef FD_GL
    GpuBuf& drm_buf(int i) { return i < 2 ? buf_[i] : tgt_[i - 2]; }
#else
    GpuBuf& drm_buf(int i) { return buf_[i]; }
#endif
    int drm_page(int b, uint32_t seq);
    int drm_crtc(int b, uint32_t seq);
    int drm_switch(int s, int b, uint32_t seq, const char* why);
    void present_fail(const char* why);
    bool claimable() const;
    int drm_io(unsigned long req, void* arg);
    bool drm_start();
    static void* drm_entry(void* self);
    void drm_run();
    void drm_lost(const char* why);
    void drm_refused(int64_t now);
    bool drm_done(const drm_event_vblank& e);
    void drm_scope(std::unique_lock<std::mutex>& lk);
    void drm_frame(Rect portrait, bool rows);
    void drm_post(int b);
    void drm_flip(int b);
    bool drm_expire();
    void drm_settle(std::unique_lock<std::mutex>& lk);
    void drm_dpms(uint64_t v);
    void drm_close();
    void touch_fb(bool off);
#ifdef FD_BOARD_DX160
    static constexpr int kDarkTries = 4;
    int dark_left_ = kDarkTries;
    int64_t dark_at_ = -1, dark_wait_ = 0;
#endif

    std::vector<PresentCall>* rec_ = nullptr;
    PresenterT<X888, Rows> mem_;
    bool kick_ = false;
    bool on_ = false, cpu_ = true;
    bool own_drm_ = false;
    bool master_ = false;
    int dfd_ = -1;
    int efd_ = -1;
    int qfd_ = -1;
    DrmIoctl dio_ = nullptr;
    uint32_t crtc_ = 0, conn_ = 0, dpms_prop_ = 0;
    int64_t period_ns_ = 0;
    DrmDumb dumb_;
    GpuBuf buf_[2];
#ifdef FD_GL
    GpuBuf tgt_[kScanTargets];
#endif
    int64_t vbl_ns_ = 0;
    int retry_buf_ = 1;
    int gfd_ = -1;
    bool cpu_full_ = false;
    uint32_t cpu_seq_ = 0;
    int cpu_last_ = 0;
    Rect owed_[2], rows_;
    int front_ = 0;
    bool pending_ = false;
    int pend_buf_ = 0;
    uint32_t pend_seq_ = 0, front_seq_ = 0;
    uint32_t seq_ = 0, screen_seq_ = 0;
    int64_t flip_ns_ = 0;
    int64_t conv_ns_ = 0;
    int64_t convert_ns_ = 0;
    int64_t wait_ns_ = 0;
    uint32_t waits_ = 0;
    bool retry_ = false;
    bool dark_ = false;
    bool touch_off_ = false;
    std::string touch_mark_;
    bool scope_ = false, held_ = false;
    int scope_buf_ = 0;
    int last_err_ = 0;
    int64_t refused_ns_ = -1;
    ShowState show_;
    bool stuck_ = false;
    int stuck_buf_ = 0;
    drm_mode_modeinfo mode_{};
    bool kept_ = false;
    bool dthread_ = false;
    pthread_t dtid_{};
    mutable std::mutex mu_;
    MonoCond cv_;
    bool waiting_ = false;
    std::vector<PanDone> done_;
    std::atomic<bool> lost_{false};
    std::atomic<uint32_t> pans_{0}, missed_{0}, busy_{0}, stale_{0}, failed_{0};
};
#endif

#ifdef FD_GL
template <class P>
constexpr bool kGpuSet =
    std::is_same_v<decltype(std::declval<P&>().gpu_open(std::declval<const GlConfig&>(),
                                                        std::declval<const std::vector<GpuSlotSize>&>(), true, true)),
                   void> &&
    std::is_same_v<decltype(std::declval<const P&>().gpu_pool(nullptr)), std::vector<SlotBuf>> &&
    std::is_same_v<decltype(std::declval<P&>().gpu_attach(nullptr)), void> &&
    std::is_same_v<decltype(std::declval<P&>().gpu_detach()), void> &&
    std::is_same_v<decltype(std::declval<P&>().gpu_depth(0)), void> &&
    std::is_same_v<decltype(std::declval<P&>().gpu_unqueue()), void> &&
    std::is_same_v<decltype(std::declval<const P&>().gpu_due(int64_t{})), int64_t> &&
    std::is_same_v<decltype(std::declval<const P&>().gpu_last_ns(int64_t{}, std::declval<int64_t&>(),
                                                                std::declval<uint32_t&>())),
                   int64_t> &&
    std::is_same_v<decltype(std::declval<const P&>().gpu_up()), bool> &&
    std::is_same_v<decltype(std::declval<const P&>().gpu_off()), bool> &&
    std::is_same_v<decltype(std::declval<const P&>().gpu_after()), bool> &&
    std::is_same_v<decltype(std::declval<P&>().gpu_files()), void> &&
    std::is_same_v<decltype(std::declval<P&>().gpu_present(std::declval<const GlFrameCmd&>(),
                                                           std::declval<GlPostParts&>(),
                                                           std::declval<uint32_t&>())),
                   GpuPost> &&
    std::is_same_v<decltype(std::declval<P&>().gpu_flatten(std::declval<const GlFrameCmd&>(), 0, 0,
                                                           std::declval<uint32_t&>())),
                   GpuPost> &&
    std::is_same_v<decltype(std::declval<P&>().gpu_rest_copy(uint32_t{})), bool> &&
    std::is_same_v<decltype(std::declval<const P&>().gpu_posted_seq()), uint32_t> &&
    std::is_same_v<decltype(std::declval<const P&>().gpu_flats_idle()), bool> &&
    std::is_same_v<decltype(std::declval<const P&>().gpu_land(uint32_t{})), GpuLand> &&
    std::is_same_v<decltype(std::declval<const P&>().gpu_lost_gen()), uint32_t> &&
    std::is_same_v<decltype(std::declval<const P&>().gpu_stats()), GpuStats> &&
    std::is_same_v<decltype(std::declval<const P&>().gpu_fails()), int> &&
    std::is_same_v<decltype(std::declval<const P&>().gpu_done_seq()), uint32_t>;

template <class P>
constexpr bool kScanSet =
    std::is_same_v<decltype(std::declval<const P&>().scan_lock()), std::unique_lock<std::mutex>> &&
    std::is_same_v<decltype(std::declval<P&>().scan_next_seq()), uint32_t> &&
    std::is_same_v<decltype(std::declval<P&>().scan_screen_seq()), uint32_t> &&
    std::is_same_v<decltype(std::declval<const P&>().scan_seq()), uint32_t> &&
    std::is_same_v<decltype(std::declval<const P&>().scan_cpu_seq()), uint32_t> &&
    std::is_same_v<decltype(std::declval<const P&>().scan_front(nullptr)), int> &&
    std::is_same_v<decltype(std::declval<const P&>().scan_on()), bool> &&
    std::is_same_v<decltype(std::declval<const P&>().scan_pending(nullptr)), bool> &&
    std::is_same_v<decltype(std::declval<const P&>().scan_period_ns()), int64_t> &&
    std::is_same_v<decltype(std::declval<const P&>().scan_vbl_ns()), int64_t> &&
    std::is_same_v<decltype(std::declval<const P&>().scan_dark()), bool> &&
    std::is_same_v<decltype(std::declval<const P&>().scan_held()), bool> &&
    std::is_same_v<decltype(std::declval<const P&>().scan_scope()), bool> &&
    std::is_same_v<decltype(std::declval<P&>().scan_owe(Rect{})), void> &&
    std::is_same_v<decltype(std::declval<P&>().scan_owe_full()), void> &&
    std::is_same_v<decltype(std::declval<P&>().scan_expire()), void> &&
    std::is_same_v<decltype(std::declval<P&>().scan_waiter()), bool> &&
    std::is_same_v<decltype(std::declval<P&>().scan_notify()), void> &&
    std::is_same_v<decltype(std::declval<P&>().scan_event()), void> &&
    std::is_same_v<decltype(std::declval<P&>().scan_wake()), void> &&
    std::is_same_v<decltype(std::declval<P&>().scan_target(0, std::declval<const GpuBuf&>())), void> &&
    std::is_same_v<decltype(std::declval<P&>().scan_untarget(0)), void> &&
    std::is_same_v<decltype(std::declval<P&>().scan_flip(0, uint32_t{}, std::declval<int64_t&>())), int> &&
    std::is_same_v<decltype(std::declval<P&>().scan_flipped()), void> &&
    std::is_same_v<decltype(std::declval<P&>().scan_ready(0, uint32_t{})), void> &&
    std::is_same_v<decltype(P::kScanCopy), const bool> && std::is_same_v<decltype(P::kScanTargets), const int>;
#endif

#ifdef FD_DRM
class HostPresenter;
using Presenter = std::conditional_t<board::kDisplay == board::Display::Drm, DrmPresenter, HostPresenter>;
#elif (defined(FD_BOARD_A30) || defined(FD_BOARD_A40) || defined(FD_BOARD_A50)) && defined(FD_GL)
class FbGlPresenter;
using Presenter = FbGlPresenter;
#elif !defined(FD_BOARD_HEADER)
#ifdef FD_FB_ROTATED
static_assert(board::kDisplay == board::Display::Fbdev && board::kFbRotated,
              "FD_FB_ROTATED is the rotated fbdev board's");
#else
static_assert(!(board::kDisplay == board::Display::Fbdev && board::kFbRotated),
              "a rotated fbdev board sets FD_FB_ROTATED");
#endif
class FbCopyPresenter;
using Presenter = std::conditional_t<
    board::kDisplay == board::Display::Fbdev && board::kFbRotated, RotPresenter,
    std::conditional_t<std::is_same_v<LiveF, X888>, FbCopyPresenter, PresenterT<LiveF, LiveL>>>;
#endif

}

#ifdef FD_BOARD_PB
#include "hostpresent.h"
#endif
#if (defined(FD_BOARD_A30) || defined(FD_BOARD_A40) || defined(FD_BOARD_A50)) && defined(FD_GL)
#include "fbgl.h"
#elif !defined(FD_DRM) && !defined(FD_GL) && !defined(FD_BOARD_HEADER) && !defined(FD_PIX16) && !defined(FD_FB_ROTATED)
#include "fbcopy.h"
#endif
#ifdef FD_GL
namespace fd {

inline bool GpuDevice::gpu_poll(std::vector<pollfd>& f, int64_t& d)
{
    GlClient* g = glp_.load(std::memory_order_acquire);
    if (!g)
        return false;
    g->poll_fds(f);
    d = g->next_deadline();
    return true;
}

inline int64_t GpuDevice::gpu_deadline(int64_t d) const
{
    for (int i = 0; i < ntgt(); i++)
        if (gst_[i] == GState::Ready)
            d = std::min(d, now_ns() + static_cast<const Presenter&>(*this).scan_period_ns());
    return d;
}

inline int GpuDevice::gpu_queued() const
{
    int n = 0;
    for (int i = 0; i < ntgt(); i++)
        n += gst_[i] == GState::Gpu || gst_[i] == GState::Ready || gst_[i] == GState::Flipping;
    return n;
}

inline bool GpuDevice::gpu_busy() const
{
    for (int i = 0; i < ntgt(); i++)
        if (gst_[i] == GState::Gpu || gst_[i] == GState::Ready)
            return true;
    return false;
}

inline bool GpuDevice::gpu_deep() const { return depth_ >= 2 && ntgt() >= 3; }

inline bool GpuDevice::gpu_claimable(bool pending, int pend_buf) const
{
    bool free = false;
    for (int i = 0; i < ntgt(); i++)
        free = free || gst_[i] == GState::Free;
    return free && gpu_queued() + (pending && pend_buf < 2) < 2;
}

inline void GpuDevice::gpu_unshow()
{
    for (int i = 0; i < ntgt(); i++)
        if (gst_[i] == GState::Shown)
            gst_[i] = GState::Free;
}

inline void GpuDevice::gpu_show(int t) { gst_[t] = GState::Shown; }

inline void GpuDevice::gpu_times(PanDone& d, bool target) const
{
    d.gpu_ns = target ? flip_gpu_ns_ : -1;
    d.ready_ns = target ? flip_ready_ns_ : -1;
    d.post_ns = target ? flip_post_ns_ : -1;
    d.done_ns = target ? flip_done_ns_ : -1;
    d.sent_ns = target ? flip_sent_ns_ : -1;
}

inline void GpuDevice::gpu_frame_begin() { gscope_ = false; }

inline bool GpuDevice::gpu_cpu_frame(Rect p)
{
    if (gscope_) {
        static_cast<Presenter&>(*this).scan_owe(p);
        gpu_mixed("a present after a gpu frame");
        return true;
    }
    gafter_ = false;
    return false;
}

inline void GpuDevice::gpu_stale()
{
    for (int i = 0; i < ntgt(); i++)
        tfull_[i] = tstale_[i] = true;
}

inline void GpuDevice::gpu_sleep()
{
    for (int i = 0; i < ntgt(); i++)
        if (gst_[i] == GState::Ready) {
            gst_[i] = GState::Free;
            gstats_.drops++;
        }
}

static_assert(kGpuSet<Presenter>, "the presenter keeps the gpu device set");
static_assert(kScanSet<Presenter>, "the presenter keeps the scanout set");
static_assert(Presenter::kScanCopy == (board::kDisplay == board::Display::Fbdev),
              "a window scanout copies its Targets, a flip scanout shows them");

}
#endif
