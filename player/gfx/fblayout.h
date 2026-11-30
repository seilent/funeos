#pragma once
#include <cerrno>
#include <cstddef>
#include <linux/fb.h>
#include <sys/ioctl.h>

namespace fd {

inline int fb_pages(const fb_var_screeninfo& var, const fb_fix_screeninfo& fix)
{
    int pages = var.yres ? (int)(var.yres_virtual / var.yres) : 0;
    if ((var.bits_per_pixel != 16 && var.bits_per_pixel != 32) || pages < 1 ||
        fix.line_length < (size_t)var.xres * (var.bits_per_pixel / 8) || fix.line_length % (var.bits_per_pixel / 8) ||
        fix.smem_len < (size_t)pages * var.yres * fix.line_length)
        return 0;
    return pages;
}

inline int fb_blank(int fd, int how) { return ioctl(fd, FBIOBLANK, how) ? errno : 0; }

}
