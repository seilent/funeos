#include "present.h"

#include <cerrno>
#include <cstdio>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

namespace fd {

Presenter::~Presenter()
{
    if (map_)
        munmap(map_, len_);
    if (fd_ >= 0)
        ::close(fd_);
}

bool Presenter::open(const std::string& spec, bool screen)
{
    std::string m = spec;
    kick_ = false;
    size_t plus = m.find('+');
    if (plus != std::string::npos) {
        if (m.substr(plus + 1) != "kick") {
            fprintf(stderr, "funeos: FD_PRESENT %s: want MODE or MODE+kick\n", spec.c_str());
            return false;
        }
        kick_ = true;
        m = m.substr(0, plus);
    }
    if (m == "direct")
        mode_ = PresentMode::Direct;
    else if (m == "copy")
        mode_ = PresentMode::Copy;
    else if (m == "warp")
        mode_ = PresentMode::Warp;
    else {
        fprintf(stderr, "funeos: FD_PRESENT %s: mode is direct, copy or warp\n", spec.c_str());
        return false;
    }
    size_t frame = (size_t)kMemW * kMemH;
    if (mode_ != PresentMode::Direct) {
        back_buf_.assign(frame, 0);
        back_ = {back_buf_.data(), kMemW};
    }
    if (!screen) {
        kick_ = false;
        mem_fb_.assign(frame, 0);
        fb_ = {mem_fb_.data(), kMemW};
        return true;
    }
    if (board::kFbBpp != 32 || !board::kFbRotated) {
        fprintf(stderr, "funeos: no fb present for the %s %d bpp layout\n", board::kName, board::kFbBpp);
        return false;
    }
    fd_ = ::open("/dev/fb0", O_RDWR | O_CLOEXEC);
    if (fd_ < 0) {
        perror("funeos: /dev/fb0");
        return false;
    }
    fb_fix_screeninfo fix{};
    if (ioctl(fd_, FBIOGET_VSCREENINFO, &var_) || ioctl(fd_, FBIOGET_FSCREENINFO, &fix)) {
        perror("funeos: fb info");
        return false;
    }
    if (var_.bits_per_pixel != (unsigned)board::kFbBpp || var_.xres * var_.yres != (unsigned)frame ||
        fix.smem_len < frame * 4 || var_.red.offset != (unsigned)board::kFbRed ||
        var_.green.offset != (unsigned)board::kFbGreen || var_.blue.offset != (unsigned)board::kFbBlue) {
        fprintf(stderr, "funeos: fb %ux%u bpp %u r%u g%u b%u smem %u is not the %s layout\n", var_.xres, var_.yres,
                var_.bits_per_pixel, var_.red.offset, var_.green.offset, var_.blue.offset, fix.smem_len, board::kName);
        return false;
    }
    len_ = fix.smem_len;
    map_ = mmap(nullptr, len_, PROT_READ | PROT_WRITE, MAP_SHARED, fd_, 0);
    if (map_ == MAP_FAILED) {
        map_ = nullptr;
        perror("funeos: fb mmap");
        return false;
    }
    var_.yoffset = 0;
    fb_ = {(uint32_t*)map_, kMemW};
    return true;
}

std::string Presenter::describe() const
{
    const char* m = mode_ == PresentMode::Direct ? "direct" : mode_ == PresentMode::Copy ? "copy" : "warp";
    return std::string(m) + (kick_ ? "+kick" : "") + (fd_ < 0 ? " (memory)" : "");
}

void Presenter::copy_rows(Rect m)
{
    if (m.empty())
        return;
    for (int r = m.y0; r < m.y1; r++)
        copy_px(fb_.mem_row(r) + m.x0, back_.mem_row(r) + m.x0, m.x1 - m.x0);
}

void Presenter::pan()
{
    if (kick_ && fd_ >= 0)
        ioctl(fd_, FBIOPAN_DISPLAY, &var_);
}

void Presenter::present(Rect dirty)
{
    if (mode_ != PresentMode::Direct)
        copy_rows(mem_rect(dirty));
    pan();
}

void Presenter::sleep(bool on)
{
    int v = on ? 1 : 0;
    if (fd_ >= 0 && ioctl(fd_, kFbSleep, &v))
        perror("funeos: fb sleep");
    if (!on)
        pan();
}

void Presenter::present_warp()
{
    if (mode_ == PresentMode::Copy)
        copy_rows({0, 0, kMemW, kMemH});
    pan();
}

}
