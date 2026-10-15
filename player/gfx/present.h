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

using FbIoctl = int (*)(int fd, unsigned long req, void* arg);

uint16_t rgb565(uint32_t rgb);

struct PanDone {
    uint32_t seq;
    int64_t write_ns, pan_ns, end_ns;
};

class Presenter {
public:
    ~Presenter();

    bool open(const std::string& spec, bool screen);
    bool open_fb(const std::string& spec, int fd, FbIoctl io, void* map);
    bool open_fb(const std::string& spec, int fd, FbIoctl io, void* map, bool threaded);
    PresentMode mode() const { return mode_; }
    bool kick() const { return kick_; }
    std::string describe() const;

    Surface draw_target() const { return mode_ == PresentMode::Direct ? fb_ : back_; }
    Surface warp_target() const { return mode_ == PresentMode::Copy ? back_ : fb_; }
    Surface screen() const { return fb_; }

    bool converts() const { return fb16_ != nullptr; }
    int64_t convert_ns() const { return convert_ns_; }
    int64_t pan_ns() const { return pan_ns_; }
    void time_pan(bool on) { time_pan_ = on; }
    int64_t wait_ns() const { return wait_ns_; }
    uint32_t waits() const { return waits_; }
    uint32_t pans() const { return pans_; }
    uint32_t posted_seq() const { return seq_; }
    uint32_t races() const { return races_; }
    int event_fd() const { return efd_; }
    bool ready();
    bool claim();
    bool take_done(PanDone& d);

    void present(Rect portrait_dirty);
    void present_warp();
    void sleep(bool on);
    void flush();
    void stop();

private:
    enum class Phase { Idle, Writing, Panning };

    bool mode_from(const std::string& spec);
    bool attach(int fd, FbIoctl io, void* map, bool threaded);
    void start();
    static void* entry(void* self);
    void run();
    void copy_rows(Rect mem);
    Rect convert(Rect portrait, uint16_t* dst);
    void frame(Rect portrait);
    void pan(uint32_t seq);

    PresentMode mode_ = PresentMode::Copy;
    bool kick_ = true;
    int fd_ = -1;
    FbIoctl io_ = nullptr;
    bool own_ = false;
    fb_var_screeninfo var_{};
    void* map_ = nullptr;
    size_t len_ = 0;
    uint16_t* fb16_ = nullptr;
    int line16_ = 0;
    bool first_ = true;
    int64_t convert_ns_ = 0;
    int64_t pan_ns_ = 0;
    bool time_pan_ = false;
    int64_t wait_ns_ = 0;
    uint32_t waits_ = 0;
    uint32_t seq_ = 0;
    std::atomic<uint32_t> pans_{0};
    int efd_ = -1;
    bool thread_ = false;
    bool threaded_ = false;
    pthread_t tid_{};
    fb_var_screeninfo pan_var_{};
    std::vector<uint16_t> stage_;
    std::mutex mu_;
    std::condition_variable cv_;
    Phase phase_ = Phase::Idle;
    bool posted_ = false;
    bool waiting_ = false;
    bool quit_ = false;
    uint32_t slot_seq_ = 0;
    Rect slot_rect_{};
    bool slot_first_ = false;
    uint32_t writes_ = 0;
    uint32_t writes_seen_ = 0;
    uint32_t races_ = 0;
    std::vector<PanDone> done_;
    std::vector<uint32_t> back_buf_;
    std::vector<uint32_t> mem_fb_;
    Surface back_;
    Surface fb_;
};

}
