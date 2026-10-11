#pragma once
#include <linux/fb.h>
#include <string>
#include <vector>

#include "canvas.h"

namespace fd {

enum class PresentMode { Direct, Copy, Warp };

constexpr unsigned long kFbSleep = 0x80044620;

class Presenter {
public:
    ~Presenter();

    bool open(const std::string& spec, bool screen);
    PresentMode mode() const { return mode_; }
    bool kick() const { return kick_; }
    std::string describe() const;

    Surface draw_target() const { return mode_ == PresentMode::Direct ? fb_ : back_; }
    Surface warp_target() const { return mode_ == PresentMode::Copy ? back_ : fb_; }
    Surface screen() const { return fb_; }

    void present(Rect portrait_dirty);
    void present_warp();
    void sleep(bool on);

private:
    void copy_rows(Rect mem);
    void pan();

    PresentMode mode_ = PresentMode::Copy;
    bool kick_ = true;
    int fd_ = -1;
    fb_var_screeninfo var_{};
    void* map_ = nullptr;
    size_t len_ = 0;
    std::vector<uint32_t> back_buf_;
    std::vector<uint32_t> mem_fb_;
    Surface back_;
    Surface fb_;
};

}
