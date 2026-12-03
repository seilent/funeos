#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <linux/fb.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <vector>

#include "../gfx/fblayout.h"
#include "stb_truetype.h"

namespace {

fb_var_screeninfo var;
fb_fix_screeninfo fix;
uint8_t* mem = nullptr;

unsigned channel(int v, const fb_bitfield& f)
{
    unsigned u = (unsigned)v;
    return (f.length > 8 ? u << (f.length - 8) : u >> (8 - f.length)) << f.offset;
}

void put(int page, int x, int y, int v)
{
    if (x < 0 || y < 0 || x >= (int)var.xres || y >= (int)var.yres)
        return;
    uint8_t* p = mem + (size_t)(page * var.yres + y) * fix.line_length + (size_t)x * (var.bits_per_pixel / 8);
    unsigned c = channel(v, var.red) | channel(v, var.green) | channel(v, var.blue);
#if defined(FD_BOARD_A30) || defined(FD_BOARD_A40) || defined(FD_BOARD_A50)
    if (var.transp.length)
        c |= channel(255, var.transp);
#endif
    if (var.bits_per_pixel == 16)
        *(uint16_t*)p = (uint16_t)c;
    else
        *(uint32_t*)p = c;
}

}

int main(int argc, char** argv)
{
    if (argc < 3) {
        fprintf(stderr, "usage: funeos-fbmsg FONT LINE...\n");
        return 2;
    }
    FILE* f = fopen(argv[1], "rb");
    if (!f) {
        fprintf(stderr, "fbmsg: %s: %s\n", argv[1], strerror(errno));
        return 1;
    }
    std::vector<uint8_t> ttf;
    uint8_t buf[65536];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0)
        ttf.insert(ttf.end(), buf, buf + n);
    fclose(f);
    stbtt_fontinfo font;
    int off = ttf.empty() ? -1 : stbtt_GetFontOffsetForIndex(ttf.data(), 0);
    if (off < 0 || !stbtt_InitFont(&font, ttf.data(), off)) {
        fprintf(stderr, "fbmsg: %s: not a font\n", argv[1]);
        return 1;
    }
    int fb = open("/dev/fb0", O_RDWR);
    if (fb < 0 || ioctl(fb, FBIOGET_VSCREENINFO, &var) || ioctl(fb, FBIOGET_FSCREENINFO, &fix)) {
        fprintf(stderr, "fbmsg: /dev/fb0: %s\n", strerror(errno));
        return 1;
    }
    int pages = fd::fb_pages(var, fix);
    if (!pages) {
        fprintf(stderr, "fbmsg: fb layout refused\n");
        return 1;
    }
    void* m = mmap(nullptr, fix.smem_len, PROT_READ | PROT_WRITE, MAP_SHARED, fb, 0);
    if (m == MAP_FAILED) {
        fprintf(stderr, "fbmsg: mmap: %s\n", strerror(errno));
        return 1;
    }
    mem = (uint8_t*)m;
    fd::fb_blank(fb, FB_BLANK_UNBLANK);
    int lines = argc - 2, margin = (int)var.xres / 16, px = (int)var.yres / 18, step = px * 3 / 2;
    int top = ((int)var.yres - lines * step) / 2;
    float room = (float)var.xres - 2 * margin, full = stbtt_ScaleForPixelHeight(&font, (float)px), body = full;
    std::vector<int> width(lines, 0);
    for (int l = 0; l < lines; l++) {
        int adv, lsb;
        for (const char* c = argv[l + 2]; *c; c++) {
            stbtt_GetCodepointHMetrics(&font, (unsigned char)*c, &adv, &lsb);
            width[l] += adv;
        }
        if (l > 0 && width[l] * body > room)
            body = room / (float)width[l];
    }
    for (int page = 0; page < pages && page < 2; page++) {
        memset(mem + (size_t)page * var.yres * fix.line_length, 0, (size_t)var.yres * fix.line_length);
#if defined(FD_BOARD_A30) || defined(FD_BOARD_A40) || defined(FD_BOARD_A50)
        if (var.transp.length)
            for (int y = 0; y < (int)var.yres; y++)
                for (int x = 0; x < (int)var.xres; x++)
                    put(page, x, y, 0);
#endif
        for (int l = 0; l < lines; l++) {
            const char* s = argv[l + 2];
            int w = width[l], adv, lsb;
            float scale = l == 0 ? full : body;
            if (w * scale > room)
                scale = room / (float)w;
            int asc, desc, gap;
            stbtt_GetFontVMetrics(&font, &asc, &desc, &gap);
            float x = ((float)var.xres - w * scale) / 2;
            int base = top + l * step + (int)(asc * scale);
            for (const char* c = s; *c; c++) {
                int cp = (unsigned char)*c, gw, gh, ox, oy;
                unsigned char* g = stbtt_GetCodepointBitmap(&font, scale, scale, cp, &gw, &gh, &ox, &oy);
                for (int y = 0; g && y < gh; y++)
                    for (int i = 0; i < gw; i++)
                        if (g[y * gw + i])
                            put(page, (int)x + ox + i, base + oy + y, g[y * gw + i]);
                stbtt_FreeBitmap(g, nullptr);
                stbtt_GetCodepointHMetrics(&font, cp, &adv, &lsb);
                x += adv * scale;
            }
        }
    }
    var.yoffset = 0;
    int r = ioctl(fb, FBIOPAN_DISPLAY, &var);
    munmap(m, fix.smem_len);
    close(fb);
    return r ? 1 : 0;
}
