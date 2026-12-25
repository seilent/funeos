#pragma once
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <linux/fb.h>
#include <string>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <vector>

#include "../board/board.h"
#include "present.h"
#include "presentmode.h"

namespace fd {

class FbCopyPresenter {
public:
    using S = SurfaceT<X888, Rows>;

    FbCopyPresenter() = default;
    FbCopyPresenter(const FbCopyPresenter&) = delete;
    FbCopyPresenter& operator=(const FbCopyPresenter&) = delete;
    ~FbCopyPresenter() { stop(); }

    bool open(const std::string& spec, bool screen)
    {
        PresentMode mode;
        if (!present_mode(spec, mode, kick_))
            return false;
        mem_.open(mode);
        if (!screen)
            return true;
        fd_ = ::open(board::kFbNode, O_RDWR | O_CLOEXEC);
        if (fd_ < 0) {
            fprintf(stderr, "funeos: %s: %s\n", board::kFbNode, strerror(errno));
            return false;
        }
        fb_fix_screeninfo fix{};
        if (ioctl(fd_, FBIOGET_VSCREENINFO, &var_) || ioctl(fd_, FBIOGET_FSCREENINFO, &fix)) {
            fprintf(stderr, "funeos: %s info: %s\n", board::kFbNode, strerror(errno));
            stop();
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
            stop();
            return false;
        }
        stride_ = fix.line_length / 4;
        len_ = fix.smem_len;
        alpha_ = var_.transp.length ? (uint32_t)(((1ull << var_.transp.length) - 1) << var_.transp.offset) : 0;
        void* m = mmap(nullptr, len_, PROT_READ | PROT_WRITE, MAP_SHARED, fd_, 0);
        if (m == MAP_FAILED) {
            fprintf(stderr, "funeos: %s mmap: %s\n", board::kFbNode, strerror(errno));
            stop();
            return false;
        }
        map_ = (uint32_t*)m;
        return true;
    }
    void record(std::vector<PresentCall>*) {}
    void set_touch_mark(const std::string&) {}
    void begin_frame(int64_t, int64_t) {}
    int64_t next_tick(int64_t, int64_t fallback) const { return fallback; }
    bool take_pace(PaceFrame&) { return false; }
    PresentMode mode() const { return mem_.mode(); }
    bool kick() const { return kick_; }
    template <class Add> void mem_regions(const Add& add) const { mem_.mem_regions(add); }
    std::string describe() const
    {
        PresentMode m = mem_.mode();
        const char* s = m == PresentMode::Direct ? "direct" : m == PresentMode::Copy ? "copy" : "warp";
        return std::string(s) + (map_ ? " (fb0 copy)" : " (memory)");
    }
    int64_t show_at(int64_t now_ms, bool learn = true) const { return mem_.show_at(now_ms, learn); }
    int period_ms() const { return mem_.period_ms(); }
    int64_t period_us() const { return board::kFbPeriodNs / 1000; }
    void set_show_lead(int ms) { mem_.set_show_lead(ms); }

    S draw_target() const { return mem_.draw_target(); }
    S warp_target() const { return mem_.warp_target(); }
    S turn_target() const { return mem_.warp_target(); }
    S screen() const { return mem_.screen(); }
    S last() const { return mem_.last(); }

    bool pan_records() const { return false; }
    uint32_t pans() const { return copies_; }
    uint32_t failed() const { return failed_; }
    uint32_t frame_presents() const { return mem_.frame_presents(); }
    uint32_t fulls() const { return mem_.fulls(); }
    uint32_t diff_misses() const { return 0; }
    int event_fd() const { return -1; }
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
        uint32_t* base = map_ + (size_t)var_.yoffset * stride_;
        for (int y = 0; y < kPortraitH; y++) {
            uint32_t* d = base + (size_t)y * stride_;
            const uint32_t* r = s.row(y);
            for (int x = 0; x < kPortraitW; x++)
                d[x] = r[x] | alpha_;
        }
        if (ioctl(fd_, FBIOPAN_DISPLAY, &var_)) {
            if (!failed_)
                fprintf(stderr, "funeos: %s pan: %s\n", board::kFbNode, strerror(errno));
            failed_++;
        }
        copies_++;
    }
    void sleep(bool on) { asleep_ = on; }
    void flush() {}
    void stop()
    {
        if (map_)
            munmap(map_, len_);
        map_ = nullptr;
        if (fd_ >= 0)
            ::close(fd_);
        fd_ = -1;
    }

private:
    PresenterT<X888, Rows> mem_;
    bool kick_ = false;
    int fd_ = -1;
    fb_var_screeninfo var_{};
    uint32_t* map_ = nullptr;
    size_t len_ = 0;
    size_t stride_ = 0;
    uint32_t alpha_ = 0;
    uint32_t copies_ = 0;
    uint32_t failed_ = 0;
    bool asleep_ = false;
};

}
