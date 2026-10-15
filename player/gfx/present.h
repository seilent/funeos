#pragma once
#include <linux/fb.h>
#include <string>
#include <vector>

#include "canvas.h"

namespace fd {

enum class PresentMode { Direct, Copy, Warp };

constexpr unsigned long kFbSleep = 0x80044620;

using FbIoctl = int (*)(int fd, unsigned long req, void* arg);

uint16_t rgb565(uint32_t rgb);

class Presenter {
public:
    ~Presenter();

    bool open(const std::string& spec, bool screen);
    bool open_fb(const std::string& spec, int fd, FbIoctl io, void* map);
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

    void present(Rect portrait_dirty);
    void present_warp();
    void sleep(bool on);

private:
    bool mode_from(const std::string& spec);
    bool attach(int fd, FbIoctl io, void* map);
    void copy_rows(Rect mem);
    void convert(Rect portrait);
    void pan();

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
    std::vector<uint32_t> back_buf_;
    std::vector<uint32_t> mem_fb_;
    Surface back_;
    Surface fb_;
};

}
