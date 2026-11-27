#pragma once
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <fcntl.h>
#include <linux/fb.h>
#include <string>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <vector>

#include "../board/board.h"
#include "present.h"

namespace fd {

class FbCopyPresenter {
public:
    using S = SurfaceT<X888, Rows>;

    FbCopyPresenter() = default;
    FbCopyPresenter(const FbCopyPresenter&) = delete;
    FbCopyPresenter& operator=(const FbCopyPresenter&) = delete;
    ~FbCopyPresenter()
    {
        if (own_map_ && map_)
            munmap(map_, len_);
        if (own_fd_ && fd_ >= 0)
            close(fd_);
    }

    void record(std::vector<PresentCall>*) {}
    void set_marker(const std::string&) {}
    bool open(const std::string& spec, bool screen)
    {
        if (!mode_from(spec))
            return false;
        if (!screen)
            return true;
        int fd = ::open("/dev/graphics/fb0", O_RDWR | O_CLOEXEC);
        if (fd < 0) {
            perror("funeos: /dev/graphics/fb0");
            return false;
        }
        own_fd_ = true;
        return attach(fd, sys_ioctl, nullptr);
    }
    bool open_fb(const std::string& spec, int fd, FbIoctl io, void* map)
    {
        return mode_from(spec) && attach(fd, io, map);
    }
    bool open_fb(const std::string& spec, int fd, FbIoctl io, void* map, bool) { return open_fb(spec, fd, io, map); }
    bool open_fb(const std::string& spec, int fd, FbIoctl io, void* map, bool, bool)
    {
        return open_fb(spec, fd, io, map);
    }
    PresentMode mode() const { return mem_.mode(); }
    bool kick() const { return fd_ >= 0; }
    Pace pace() const { return Pace::None; }
    bool paced() const { return false; }
    bool pace_tripped() const { return false; }
    int64_t pace_period() const { return 16666667; }
    void set_pace_seam(const PaceSeam&) {}
    std::string describe() const
    {
        PresentMode m = mem_.mode();
        const char* s = m == PresentMode::Direct ? "direct" : m == PresentMode::Copy ? "copy" : "warp";
        return std::string(s) + (fd_ < 0 ? " (memory)" : " (fb0 copy)");
    }
    bool flips() const { return false; }
    void set_tefail(const std::string&) {}
    void set_touch_mark(const std::string&) {}
    void begin_frame(int64_t, int64_t) {}
    int64_t next_tick(int64_t, int64_t fallback) const { return fallback; }
    bool take_pace(PaceFrame&) { return false; }
    int64_t show_at(int64_t now_ms, bool = true) const { return mem_.show_at(now_ms); }
    int period_ms() const { return mem_.period_ms(); }
    int64_t period_us() const { return 16667; }
    void set_show_lead(int ms) { mem_.set_show_lead(ms); }
    void set_clock(int64_t (*)()) {}

    S draw_target() const { return mem_.draw_target(); }
    S warp_target() const { return mem_.warp_target(); }
    S turn_target() const { return mem_.warp_target(); }
    S screen() const { return mem_.screen(); }
    S last() const { return {}; }
    Rect flipped() const { return {}; }
    int shown_page() const { return 0; }

    bool pan_records() const { return false; }
    int64_t wait_ns() const { return 0; }
    uint32_t waits() const { return 0; }
    uint32_t pans() const { return copies_; }
    uint32_t posted_seq() const { return 0; }
    uint32_t failed_pans() const { return failed_pans_; }
    uint32_t poison_hits() const { return 0; }
    uint32_t diff_misses() const { return 0; }
    uint32_t frame_presents() const { return mem_.frame_presents(); }
    uint32_t fulls() const { return mem_.fulls(); }
    int event_fd() const { return -1; }
    bool threaded() const { return false; }
    int set_thread_policy(int, int) { return -1; }
    int thread_policy() const { return -1; }
    bool thread_clock(clockid_t*) const { return false; }
    bool ready() { return true; }
    bool claim() { return true; }
    bool pacing() const { return false; }
    bool take_done(PanDone&) { return false; }

    void begin_full() {}
    void begin_cover(Rect) {}
    bool keeps_last() const { return false; }
    void present(Rect portrait_dirty) { mem_.present(portrait_dirty); }
    void present_warp() { mem_.present_warp(); }
    void present_turn() { mem_.present_warp(); }
    void flip()
    {
        mem_.flip();
        if (!map_ || asleep_)
            return;
        S s = mem_.screen();
        uint32_t* base = (uint32_t*)map_ + (size_t)var_.yoffset * stride_ + var_.xoffset;
        for (int y = 0; y < kPortraitH; y++) {
            uint32_t* d = base + (size_t)y * stride_;
            const uint32_t* r = s.row(y);
            for (int x = 0; x < kPortraitW; x++)
                d[x] = r[x] | alpha_;
        }
        if (io_(fd_, FBIOPAN_DISPLAY, &var_)) {
            if (!failed_pans_)
                perror("funeos: fb0 pan");
            failed_pans_++;
        }
        copies_++;
    }
    bool page_free() { return true; }
    void sleep(bool on) { asleep_ = on; }
    void flush() {}
    void stop() {}

private:
    static int sys_ioctl(int fd, unsigned long req, void* arg) { return ioctl(fd, req, arg); }

    bool mode_from(const std::string& spec)
    {
        std::string m = spec;
        size_t plus = m.find('+');
        if (plus != std::string::npos) {
            if (m.substr(plus + 1) != "kick") {
                fprintf(stderr, "funeos: FD_PRESENT %s: want MODE or MODE+kick\n", spec.c_str());
                return false;
            }
            m = m.substr(0, plus);
        }
        PresentMode mode;
        if (m == "direct")
            mode = PresentMode::Direct;
        else if (m == "copy")
            mode = PresentMode::Copy;
        else if (m == "warp")
            mode = PresentMode::Warp;
        else {
            fprintf(stderr, "funeos: FD_PRESENT %s: mode is direct, copy or warp\n", spec.c_str());
            return false;
        }
        mem_.open(mode);
        return true;
    }

    bool attach(int fd, FbIoctl io, void* map)
    {
        fd_ = fd;
        io_ = io;
        fb_fix_screeninfo fix{};
        if (io_(fd_, FBIOGET_VSCREENINFO, &var_) || io_(fd_, FBIOGET_FSCREENINFO, &fix)) {
            perror("funeos: fb info");
            detach();
            return false;
        }
        size_t need = ((size_t)var_.yoffset + kPortraitH) * fix.line_length;
        if (var_.bits_per_pixel != (unsigned)board::kFbBpp || var_.xres != (unsigned)kPortraitW || var_.xoffset ||
            var_.yres != (unsigned)kPortraitH || var_.red.offset != (unsigned)board::kFbRed ||
            var_.green.offset != (unsigned)board::kFbGreen || var_.blue.offset != (unsigned)board::kFbBlue ||
            fix.line_length < (unsigned)kPortraitW * 4 || fix.line_length % 4 || fix.smem_len < need) {
            fprintf(stderr,
                    "funeos: fb %ux%u bpp %u r%u g%u b%u line %u xoffset %u yoffset %u smem %u is not the %s layout\n",
                    var_.xres, var_.yres, var_.bits_per_pixel, var_.red.offset, var_.green.offset, var_.blue.offset,
                    fix.line_length, var_.xoffset, var_.yoffset, fix.smem_len, board::kName);
            detach();
            return false;
        }
        stride_ = fix.line_length / 4;
        len_ = fix.smem_len;
        alpha_ = var_.transp.length ? (uint32_t)(((1ull << var_.transp.length) - 1) << var_.transp.offset) : 0;
        map_ = map;
        own_map_ = map == nullptr;
        if (own_map_) {
            map_ = mmap(nullptr, len_, PROT_READ | PROT_WRITE, MAP_SHARED, fd_, 0);
            if (map_ == MAP_FAILED) {
                map_ = nullptr;
                perror("funeos: fb mmap");
                detach();
                return false;
            }
        }
        return true;
    }

    void detach()
    {
        if (own_fd_)
            close(fd_);
        fd_ = -1;
        own_fd_ = false;
    }

    PresenterT<X888, Rows> mem_;
    int fd_ = -1;
    bool own_fd_ = false;
    bool own_map_ = false;
    FbIoctl io_ = nullptr;
    fb_var_screeninfo var_{};
    void* map_ = nullptr;
    size_t len_ = 0;
    size_t stride_ = 0;
    uint32_t alpha_ = 0;
    uint32_t copies_ = 0;
    uint32_t failed_pans_ = 0;
    bool asleep_ = false;
};

}
