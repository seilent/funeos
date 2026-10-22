#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <functional>
#include <linux/fb.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include <vector>

#include "../core/fx.h"
#include "../gfx/canvas.h"
#include "../gfx/compose.h"
#include "../gfx/present.h"
#include "../gfx/warp.h"

using namespace fd;

namespace {

constexpr int kPx = kPortraitW * kPortraitH;
constexpr int kRuns = 50;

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

inline uint32_t div255(uint32_t t) { return (t + 1 + (t >> 8)) >> 8; }

inline uint32_t arith565(uint32_t c)
{
    return div255((c >> 16 & 0xFF) * 31 + 127) << 11 | div255((c >> 8 & 0xFF) * 63 + 127) << 5 |
           div255((c & 0xFF) * 31 + 127);
}

int64_t now_ns()
{
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}

uint32_t seed = 0x12345678;
volatile uint32_t sink;

uint32_t rnd()
{
    seed ^= seed << 13;
    seed ^= seed >> 17;
    seed ^= seed << 5;
    return seed;
}

void noise(uint32_t* p, size_t n)
{
    for (size_t i = 0; i < n; i++)
        p[i] = rnd() & 0xFFFFFF;
}

void bench(const char* name, int px, const std::function<void()>& f)
{
    std::vector<int64_t> t;
    f();
    for (int i = 0; i < kRuns; i++) {
        int64_t a = now_ns();
        f();
        t.push_back(now_ns() - a);
    }
    std::sort(t.begin(), t.end());
    int64_t med = t[t.size() / 2];
    printf("%-26s p50 %7.2f ms  min %7.2f ms  max %7.2f ms  %6.1f ns/px\n", name, med / 1e6, t.front() / 1e6,
           t.back() / 1e6, px > 0 ? (double)med / px : 0.0);
    fflush(stdout);
}

template <uint32_t (*F)(uint32_t)>
void convert_blocked(const Surface& fb, uint16_t* dst, int line16)
{
    int stride = fb.stride;
    for (int bx = 0; bx < kPortraitW;) {
        int be = std::min(kPortraitW, (bx & ~15) + 16);
        for (int y = 0; y < kPortraitH; y++) {
            const uint32_t* s = &fb.at(be - 1, y);
            uint16_t* d = dst + (size_t)y * line16;
            int x = bx;
            if (x & 1) {
                d[x] = (uint16_t)F(s[(be - 1 - x) * stride]);
                x++;
            }
            for (; x + 1 < be; x += 2)
                *(Pair*)(d + x) = F(s[(be - 1 - x) * stride]) | F(s[(be - 2 - x) * stride]) << 16;
            if (x < be)
                d[x] = (uint16_t)F(*s);
        }
        bx = be;
    }
}

void convert_unroll(const Surface& fb, uint16_t* dst, int line16)
{
    int stride = fb.stride;
    for (int bx = 0; bx < kPortraitW; bx += 16) {
        for (int y = 0; y < kPortraitH; y++) {
            const uint32_t* s = &fb.at(bx + 15, y);
            uint16_t* d = dst + (size_t)y * line16 + bx;
            if (!(y & 7))
                for (int k = 0; k < 16; k++)
                    __builtin_prefetch(s + k * stride + 16);
            for (int x = 0; x < 16; x += 4) {
                uint32_t a = lut565(s[(15 - x) * stride]);
                uint32_t b = lut565(s[(14 - x) * stride]);
                uint32_t c = lut565(s[(13 - x) * stride]);
                uint32_t e = lut565(s[(12 - x) * stride]);
                *(Pair*)(d + x) = a | b << 16;
                *(Pair*)(d + x + 2) = c | e << 16;
            }
        }
    }
}

void convert_seq(const uint32_t* portrait, uint16_t* dst, int line16)
{
    for (int y = 0; y < kPortraitH; y++) {
        const uint32_t* s = portrait + (size_t)y * kPortraitW;
        uint16_t* d = dst + (size_t)y * line16;
        for (int x = 0; x < kPortraitW; x += 4) {
            uint32_t a = lut565(s[x]), b = lut565(s[x + 1]), c = lut565(s[x + 2]), e = lut565(s[x + 3]);
            *(Pair*)(d + x) = a | b << 16;
            *(Pair*)(d + x + 2) = c | e << 16;
        }
    }
}

bool equal_rotated(const Surface& fb, const uint16_t* dst, int line16)
{
    for (int y = 0; y < kPortraitH; y++)
        for (int x = 0; x < kPortraitW; x++)
            if (dst[(size_t)y * line16 + x] != rgb565(fb.at(x, y)))
                return false;
    return true;
}

inline uint32_t blend565(uint32_t d, uint32_t s, uint32_t a5)
{
    uint32_t xd = (d | d << 16) & 0x07E0F81F, xs = (s | s << 16) & 0x07E0F81F;
    uint32_t x = (xd + (((xs - xd) * a5) >> 5)) & 0x07E0F81F;
    return (x | x >> 16) & 0xFFFF;
}

void blend565_screen(const uint16_t* s, uint16_t* d, uint32_t a5)
{
    for (int i = 0; i < kPx; i += 2) {
        uint32_t a = blend565(d[i], s[i], a5), b = blend565(d[i + 1], s[i + 1], a5);
        *(Pair*)(d + i) = a | b << 16;
    }
}

void cpu_clock()
{
#ifdef __mips__
    std::vector<int64_t> t;
    constexpr int kIter = 200000;
    for (int r = 0; r < 9; r++) {
        int n = kIter, v = 0;
        int64_t a = now_ns();
        __asm__ volatile(".set noreorder\n"
                         "1:\n"
                         ".rept 100\n"
                         "addu %1, %1, %0\n"
                         ".endr\n"
                         "addiu %0, %0, -1\n"
                         "bnez %0, 1b\n"
                         "addu %1, %1, %0\n"
                         ".set reorder\n"
                         : "+r"(n), "+r"(v));
        t.push_back(now_ns() - a);
    }
    std::sort(t.begin(), t.end());
    double mhz = (double)kIter * 102 / (t[t.size() / 2] / 1e3);
    printf("cpu: dependent addu chain, 102 instructions per pass, %.0f MHz at 1 per cycle\n", mhz);
#endif
}

void chase()
{
    for (int kb : {4, 8, 16, 24, 32, 48, 64, 96, 128, 192, 256, 384, 512, 1024, 4096}) {
        size_t n = (size_t)kb * 1024 / 32;
        std::vector<uint32_t> buf(n * 8);
        std::vector<uint32_t> order(n);
        for (size_t i = 0; i < n; i++)
            order[i] = (uint32_t)i;
        for (size_t i = n - 1; i > 0; i--)
            std::swap(order[i], order[rnd() % (i + 1)]);
        for (size_t i = 0; i < n; i++)
            buf[(size_t)order[i] * 8] = order[(i + 1) % n] * 8;
        uint32_t p = 0;
        int steps = 2000000;
        for (size_t i = 0; i < n; i++)
            p = buf[p];
        int64_t a = now_ns();
        for (int i = 0; i < steps; i++)
            p = buf[p];
        int64_t d = now_ns() - a;
        printf("chase %5d KB, 32 B stride random: %6.2f ns per load\n", kb, (double)d / steps);
        sink = p;
    }
    fflush(stdout);
}

void fb_tests(const Surface& src)
{
    int fd = open("/dev/fb0", O_RDWR | O_CLOEXEC);
    if (fd < 0) {
        perror("gfxbench: /dev/fb0");
        return;
    }
    fb_var_screeninfo var{};
    fb_fix_screeninfo fix{};
    if (ioctl(fd, FBIOGET_VSCREENINFO, &var) || ioctl(fd, FBIOGET_FSCREENINFO, &fix)) {
        perror("gfxbench: fb info");
        close(fd);
        return;
    }
    size_t page = (size_t)var.yres * fix.line_length;
    printf("fb %ux%u virtual %ux%u bpp %u line %u smem %u yoffset %u\n", var.xres, var.yres, var.xres_virtual,
           var.yres_virtual, var.bits_per_pixel, fix.line_length, fix.smem_len, var.yoffset);
    if (var.bits_per_pixel != 16 || var.xres != (unsigned)kPortraitW || var.yres != (unsigned)kPortraitH ||
        fix.smem_len < page * 2) {
        printf("fb: not the 16 bpp two page layout, skipped\n");
        close(fd);
        return;
    }
    uint8_t* map = (uint8_t*)mmap(nullptr, fix.smem_len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (map == MAP_FAILED) {
        perror("gfxbench: fb mmap");
        close(fd);
        return;
    }
    int hidden = var.yoffset == 0 ? 1 : 0;
    uint16_t* back = (uint16_t*)(map + hidden * page);
    int line16 = (int)fix.line_length / 2;
    printf("fb: writes go to page %d, not shown\n", hidden);
    std::vector<uint16_t> ram(page / 2), ram2(page / 2);
    convert_blocked<lut565>(src, ram.data(), line16);
    int px = kPx;
    bench("fb memcpy ram to page", px, [&] { memcpy(back, ram.data(), page); });
    bench("fb convert into page", px, [&] { convert_blocked<lut565>(src, back, line16); });
    printf("fb convert into page equal %s\n", equal_rotated(src, back, line16) ? "yes" : "NO");
    bench("fb memcpy page to ram", px, [&] { memcpy(ram2.data(), back, page); });
    bench("fb blend565 in page", px, [&] { blend565_screen(ram.data(), back, 16); });
    std::vector<int64_t> t;
    fb_var_screeninfo pv = var;
    for (int i = 0; i < 121; i++) {
        int64_t a = now_ns();
        ioctl(fd, FBIOPAN_DISPLAY, &pv);
        if (i)
            t.push_back(now_ns() - a);
    }
    std::vector<int64_t> s = t;
    std::sort(s.begin(), s.end());
    int64_t span = 0;
    printf("pan same page x%zu: p50 %.2f ms min %.2f ms max %.2f ms\n", s.size(), s[s.size() / 2] / 1e6,
           s.front() / 1e6, s.back() / 1e6);
    {
        int64_t a = now_ns();
        for (int i = 0; i < 60; i++)
            ioctl(fd, FBIOPAN_DISPLAY, &pv);
        span = now_ns() - a;
    }
    printf("pan same page 60 back to back: %.2f ms each, %.2f Hz\n", span / 60e6, 60e9 / span);
    munmap(map, fix.smem_len);
    close(fd);
}

}

int main(int argc, char** argv)
{
    bool fb = !(argc > 1 && !strcmp(argv[1], "nofb"));
    printf("gfxbench %dx%d, %d px, median of %d runs\n", kPortraitW, kPortraitH, kPx, kRuns);
    cpu_clock();
    chase();
    Buffer a, b, c, d;
    noise(a.pix.data(), a.pix.size());
    noise(b.pix.data(), b.pix.size());
    noise(c.pix.data(), c.pix.size());
    Surface sa = a.surface(), sb = b.surface(), sc = c.surface(), sd = d.surface();
    std::vector<uint32_t> portrait((size_t)kPx);
    for (int y = 0; y < kPortraitH; y++)
        for (int x = 0; x < kPortraitW; x++)
            portrait[(size_t)y * kPortraitW + x] = sa.at(x, y);
    int line16 = kPortraitW;
    std::vector<uint16_t> s16((size_t)kPx), d16((size_t)kPx), e16((size_t)kPx);

    bench("convert current", kPx, [&] { convert_blocked<lut565>(sa, s16.data(), line16); });
    printf("convert current equal %s\n", equal_rotated(sa, s16.data(), line16) ? "yes" : "NO");
    bench("convert unroll4 prefetch", kPx, [&] { convert_unroll(sa, d16.data(), line16); });
    printf("convert unroll4 prefetch equal %s\n", equal_rotated(sa, d16.data(), line16) ? "yes" : "NO");
    bench("convert arith", kPx, [&] { convert_blocked<arith565>(sa, d16.data(), line16); });
    printf("convert arith equal %s\n", equal_rotated(sa, d16.data(), line16) ? "yes" : "NO");
    bench("convert sequential src", kPx, [&] { convert_seq(portrait.data(), d16.data(), line16); });
    printf("convert sequential src equal %s\n", equal_rotated(sa, d16.data(), line16) ? "yes" : "NO");

    size_t bytes = (size_t)kMemW * kMemH * 4;
    bench("copy_px 1.5 MB", kPx, [&] { copy_px(sd.px, sa.px, kPx); });
    bench("memcpy 1.5 MB", kPx, [&] { memcpy(sd.px, sa.px, bytes); });
    bench("fill_px 1.5 MB", kPx, [&] { fill_px(sd.px, 0x102030, kPx); });
    bench("memset 1.5 MB", kPx, [&] { memset(sd.px, 0x10, bytes); });
    bench("memcpy 565 768 KB", kPx, [&] { memcpy(e16.data(), s16.data(), (size_t)kPx * 2); });
    bench("blend565 a 16/32", kPx, [&] { blend565_screen(s16.data(), e16.data(), 16); });

    std::vector<WarpRow> rows(kMemH);
    int persp = px(tok::motion_perspective);
    for (int ang : {0, 30, 60})
        for (int al : {256, 128}) {
            turnstile_rows(fx_int(ang), 0, persp, rows.data());
            char n[64];
            snprintf(n, sizeof n, "warp %d deg a %d", ang, al);
            bench(n, kPx, [&] { warp(sa, sd, rows.data(), 0x000000, al); });
        }
    bench("scrim a 141", kPx, [&] { scrim(sa, sd, 0x000000, 141); });
    bench("mix a 128", kPx, [&] { mix(sa, sb, sd, 128); });
    std::vector<uint8_t> alpha((size_t)kMemW * kMemH, 255);
    bench("blend_scaled_premul 0.9", kPx, [&] {
        copy_px(sd.px, sb.px, kPx);
        blend_scaled_premul(sc, alpha.data(), sd, tok::motion_nowPlayingScale, kPortraitW / 2, kPortraitH / 2, 200);
    });
    bench("copy_px (premul base)", kPx, [&] { copy_px(sd.px, sb.px, kPx); });
    std::vector<SwivelCol> cols(kMemW);
    swivel_cols(fx_int(30), px(tok::motion_swivelHingeY), persp, cols.data());
    bench("swivel 30 deg", kPx, [&] { swivel(sa, sb, sd, cols.data(), 0x000000, 128, 200); });
    bench("coverage_scaled 0.95", kPx, [&] {
        coverage_scaled(sc, sd, kScreen, 62259, kPortraitW / 2, kPortraitH / 2, 0xFFFFFF, 200);
    });
    if (fb)
        fb_tests(sa);
    return 0;
}
