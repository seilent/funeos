#include "present.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

namespace fd {

namespace {

int sys_ioctl(int fd, unsigned long req, void* arg) { return ioctl(fd, req, arg); }

static_assert(__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__, "two pixels per word assume little endian");

using Pair = uint32_t __attribute__((may_alias));

struct Lut {
    uint16_t r[256], g[256], b[256];
};

constexpr Lut make_lut()
{
    Lut t{};
    for (unsigned v = 0; v < 256; v++) {
        t.r[v] = (uint16_t)((v * 31 + 127) / 255 << 11);
        t.g[v] = (uint16_t)((v * 63 + 127) / 255 << 5);
        t.b[v] = (uint16_t)((v * 31 + 127) / 255);
    }
    return t;
}

constexpr Lut kLut = make_lut();

inline uint32_t lut565(uint32_t c) { return kLut.r[c >> 16 & 0xFF] | kLut.g[c >> 8 & 0xFF] | kLut.b[c & 0xFF]; }

int64_t mono_ns()
{
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}

}

uint16_t rgb565(uint32_t c)
{
    unsigned r = c >> 16 & 0xFF, g = c >> 8 & 0xFF, b = c & 0xFF;
    return (uint16_t)((r * 31 + 127) / 255 << 11 | (g * 63 + 127) / 255 << 5 | (b * 31 + 127) / 255);
}

Presenter::~Presenter()
{
    if (!own_)
        return;
    if (map_)
        munmap(map_, len_);
    if (fd_ >= 0)
        ::close(fd_);
}

bool Presenter::mode_from(const std::string& spec)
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
    if (mode_ != PresentMode::Direct) {
        back_buf_.assign((size_t)kMemW * kMemH, 0);
        back_ = {back_buf_.data(), kMemW};
    }
    return true;
}

bool Presenter::open(const std::string& spec, bool screen)
{
    if (!mode_from(spec))
        return false;
    if (screen) {
        int fd = ::open("/dev/fb0", O_RDWR | O_CLOEXEC);
        if (fd < 0) {
            perror("funeos: /dev/fb0");
            return false;
        }
        return attach(fd, sys_ioctl, nullptr);
    }
    kick_ = false;
    mem_fb_.assign((size_t)kMemW * kMemH, 0);
    fb_ = {mem_fb_.data(), kMemW};
    return true;
}

bool Presenter::open_fb(const std::string& spec, int fd, FbIoctl io, void* map)
{
    return mode_from(spec) && attach(fd, io, map);
}

bool Presenter::attach(int fd, FbIoctl io, void* map)
{
    fd_ = fd;
    io_ = io;
    own_ = map == nullptr;
    size_t frame = (size_t)kMemW * kMemH;
    fb_fix_screeninfo fix{};
    if (io_(fd_, FBIOGET_VSCREENINFO, &var_) || io_(fd_, FBIOGET_FSCREENINFO, &fix)) {
        perror("funeos: fb info");
        return false;
    }
    if constexpr (board::kFbBpp == 16 && !board::kFbRotated) {
        size_t page = (size_t)var_.yres * fix.line_length;
        if (var_.bits_per_pixel != 16 || var_.xres != (unsigned)kPortraitW || var_.yres != (unsigned)kPortraitH ||
            var_.yres_virtual < var_.yres * 2 || fix.line_length != var_.xres * 2 || fix.smem_len < page * 2 ||
            var_.red.offset != (unsigned)board::kFbRed || var_.red.length != 5 ||
            var_.green.offset != (unsigned)board::kFbGreen || var_.green.length != 6 ||
            var_.blue.offset != (unsigned)board::kFbBlue || var_.blue.length != 5) {
            fprintf(stderr,
                    "funeos: fb %ux%u virtual %ux%u bpp %u line %u r%u/%u g%u/%u b%u/%u smem %u is not the %s "
                    "layout\n",
                    var_.xres, var_.yres, var_.xres_virtual, var_.yres_virtual, var_.bits_per_pixel, fix.line_length,
                    var_.red.offset, var_.red.length, var_.green.offset, var_.green.length, var_.blue.offset,
                    var_.blue.length, fix.smem_len, board::kName);
            return false;
        }
    } else if (var_.bits_per_pixel != (unsigned)board::kFbBpp || var_.xres * var_.yres != (unsigned)frame ||
               fix.smem_len < frame * 4 || var_.red.offset != (unsigned)board::kFbRed ||
               var_.green.offset != (unsigned)board::kFbGreen || var_.blue.offset != (unsigned)board::kFbBlue) {
        fprintf(stderr, "funeos: fb %ux%u bpp %u r%u g%u b%u smem %u is not the %s layout\n", var_.xres, var_.yres,
                var_.bits_per_pixel, var_.red.offset, var_.green.offset, var_.blue.offset, fix.smem_len, board::kName);
        return false;
    }
    len_ = fix.smem_len;
    map_ = map;
    if (own_) {
        map_ = mmap(nullptr, len_, PROT_READ | PROT_WRITE, MAP_SHARED, fd_, 0);
        if (map_ == MAP_FAILED) {
            map_ = nullptr;
            perror("funeos: fb mmap");
            return false;
        }
    }
    var_.yoffset = 0;
    if constexpr (board::kFbBpp == 16 && !board::kFbRotated) {
        mem_fb_.assign(frame, 0);
        fb_ = {mem_fb_.data(), kMemW};
        fb16_ = (uint16_t*)map_;
        line16_ = (int)fix.line_length / 2;
        first_ = true;
    } else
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

void Presenter::convert(Rect p)
{
    if (!fb16_)
        return;
    int64_t t0 = mono_ns();
    if (first_)
        p = kScreen;
    p = p.intersect(kScreen);
    int stride = fb_.stride;
    for (int bx = p.x0; bx < p.x1;) {
        int be = std::min(p.x1, (bx & ~15) + 16);
        for (int y = p.y0; y < p.y1; y++) {
            const uint32_t* s = &fb_.at(be - 1, y);
            uint16_t* d = fb16_ + (size_t)y * line16_;
            int x = bx;
            if (x & 1) {
                d[x] = (uint16_t)lut565(s[(be - 1 - x) * stride]);
                x++;
            }
            for (; x + 1 < be; x += 2)
                *(Pair*)(d + x) = lut565(s[(be - 1 - x) * stride]) | lut565(s[(be - 2 - x) * stride]) << 16;
            if (x < be)
                d[x] = (uint16_t)lut565(*s);
        }
        bx = be;
    }
    if (first_) {
        size_t page = (size_t)kPortraitH * line16_;
        memcpy(fb16_ + page, fb16_, page * sizeof(uint16_t));
        first_ = false;
    }
    convert_ns_ += mono_ns() - t0;
}

void Presenter::pan()
{
    if (fb16_ && time_pan_) {
        int64_t t0 = mono_ns();
        io_(fd_, FBIOPAN_DISPLAY, &var_);
        pan_ns_ += mono_ns() - t0;
    } else if (fb16_)
        io_(fd_, FBIOPAN_DISPLAY, &var_);
    else if (kick_ && fd_ >= 0)
        io_(fd_, FBIOPAN_DISPLAY, &var_);
}

void Presenter::present(Rect dirty)
{
    if (mode_ != PresentMode::Direct)
        copy_rows(mem_rect(dirty));
    convert(dirty);
    pan();
}

void Presenter::sleep(bool on)
{
    if (fb16_) {
        if (io_(fd_, FBIOBLANK, (void*)(intptr_t)(on ? FB_BLANK_POWERDOWN : FB_BLANK_UNBLANK)))
            perror("funeos: fb blank");
        if (!on && !first_)
            pan();
        return;
    }
    int v = on ? 1 : 0;
    if (fd_ >= 0 && io_(fd_, kFbSleep, &v))
        perror("funeos: fb sleep");
    if (!on)
        pan();
}

void Presenter::present_warp()
{
    if (mode_ == PresentMode::Copy)
        copy_rows({0, 0, kMemW, kMemH});
    convert(kScreen);
    pan();
}

}
