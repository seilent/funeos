#pragma once
#include <atomic>
#include <condition_variable>
#include <linux/fb.h>
#include <mutex>
#include <pthread.h>
#include <string>
#include <vector>

#include "canvas.h"

namespace fd {

enum class PresentMode { Direct, Copy, Warp };

constexpr unsigned long kFbSleep = 0x80044620;
constexpr const char* kFlipMarker = "/sys/module/soc_fb/parameters/funeos";
constexpr uint16_t kPoison = 0xF81F;

using FbIoctl = int (*)(int fd, unsigned long req, void* arg);

uint16_t rgb565(uint32_t rgb);

extern std::atomic<uint32_t> g_present_check_fails;

struct PanDone {
    uint32_t seq;
    int64_t write_ns, pan_ns, end_ns;
    bool ok = true;
};

template <class F, class L> class PresenterT;

template <> class PresenterT<X888, Rot> {
public:
    using S = SurfaceT<X888, Rot>;

    ~PresenterT();

    bool open(const std::string& spec, bool screen);
    bool open_fb(const std::string& spec, int fd, FbIoctl io, void* map);
    PresentMode mode() const { return mode_; }
    bool kick() const { return kick_; }
    std::string describe() const;

    S draw_target() const { return mode_ == PresentMode::Direct ? fb_ : back_; }
    S warp_target() const { return mode_ == PresentMode::Copy ? back_ : fb_; }
    S screen() const { return fb_; }

    bool pan_records() const { return false; }
    int64_t wait_ns() const { return 0; }
    uint32_t waits() const { return 0; }
    uint32_t pans() const { return pans_; }
    uint32_t posted_seq() const { return 0; }
    int event_fd() const { return -1; }
    bool ready() { return true; }
    bool claim() { return true; }
    bool take_done(PanDone&) { return false; }
    bool pacing() const { return false; }
    uint32_t frame_presents() const { return frame_presents_; }
    uint32_t diff_misses() const { return 0; }

    void begin_full() {}
    void begin_cover(Rect) {}
    void present(Rect portrait_dirty);
    void present_warp();
    void flip()
    {
        frame_presents_ = presents_;
        presents_ = 0;
    }
    bool page_free() { return true; }
    void sleep(bool on);
    void flush() {}
    void stop() {}

private:
    bool mode_from(const std::string& spec);
    bool attach(int fd, FbIoctl io, void* map);
    void copy_rows(Rect mem);
    void pan();

    PresentMode mode_ = PresentMode::Copy;
    bool kick_ = true;
    int fd_ = -1;
    FbIoctl io_ = nullptr;
    bool own_ = false;
    fb_var_screeninfo var_{};
    void* map_ = nullptr;
    size_t len_ = 0;
    uint32_t pans_ = 0;
    std::vector<uint32_t> back_buf_;
    std::vector<uint32_t> mem_fb_;
    uint32_t presents_ = 0;
    uint32_t frame_presents_ = 0;
    S back_;
    S fb_;
};

template <> class PresenterT<R565, Rows> {
public:
    using S = SurfaceT<R565, Rows>;

    ~PresenterT();

    void set_marker(const std::string& path) { marker_ = path; }
    bool open(const std::string& spec, bool screen);
    bool open_fb(const std::string& spec, int fd, FbIoctl io, void* map);
    bool open_fb(const std::string& spec, int fd, FbIoctl io, void* map, bool threaded);
    bool open_fb(const std::string& spec, int fd, FbIoctl io, void* map, bool threaded, bool flip);
    PresentMode mode() const { return mode_; }
    bool kick() const { return kick_; }
    std::string describe() const;
    bool flips() const { return two_; }

    S draw_target();
    S warp_target() { return draw_target(); }
    S screen() const;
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
    int event_fd() const { return efd_; }
    bool ready();
    bool claim();
    bool pacing();
    bool take_done(PanDone& d);

    void begin_full();
    void begin_cover(Rect r);
    void present(Rect portrait_dirty);
    void present_warp();
    void flip();
    bool page_free();
    void sleep(bool on);
    void flush();
    void stop();

private:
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
    void check_post(int page, Rect allowed);
    void end_frame();

    PresentMode mode_ = PresentMode::Copy;
    bool kick_ = true;
    Pages want_pages_ = Pages::Auto;
    std::string marker_ = kFlipMarker;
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
    Rect stale_[2]{};
    Rect saved_stale_{};
    bool open_frame_ = false;
    bool full_ = false;
    bool in_ram_ = false;
    Rect cover_{};
    Rect dirty_{};
    uint32_t presents_ = 0;
    uint32_t frame_presents_ = 0;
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
};

using Presenter = PresenterT<LiveF, LiveL>;

}
