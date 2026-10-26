#include "fblogo.h"

#include <algorithm>
#include <cerrno>
#include <csetjmp>
#include <cstdio>
#include <cstring>
#include <linux/fb.h>
#include <sys/mman.h>

#include "jpeglib.h"
#include "jerror.h"
#include "../lib/arena.h"
#include "fblayout.h"

namespace fd {

namespace {

constexpr size_t kArena = (size_t)8 << 20;

struct Err {
    jpeg_error_mgr pub;
    jmp_buf jump;
};

void j_fail(j_common_ptr c) { longjmp(((Err*)c->err)->jump, 1); }

void on_emit(j_common_ptr, int) {}

void on_output(j_common_ptr) {}

void src_init(j_decompress_ptr) {}

boolean src_fill(j_decompress_ptr c)
{
    static const JOCTET eoi[2] = {0xFF, JPEG_EOI};
    WARNMS(c, JWRN_JPEG_EOF);
    c->src->next_input_byte = eoi;
    c->src->bytes_in_buffer = 2;
    return TRUE;
}

void src_skip(j_decompress_ptr c, long n)
{
    if (n <= 0)
        return;
    if ((size_t)n > c->src->bytes_in_buffer) {
        src_fill(c);
        return;
    }
    c->src->next_input_byte += n;
    c->src->bytes_in_buffer -= (size_t)n;
}

void src_term(j_decompress_ptr) {}

unsigned channel(unsigned v, const fb_bitfield& f)
{
    return (f.length > 8 ? v << (f.length - 8) : v >> (8 - f.length)) << f.offset;
}

bool decode(const std::vector<uint8_t>& jpeg, const fb_var_screeninfo& var, size_t line, std::vector<uint8_t>& page)
{
    Arena arena;
    if (!arena.init(kArena))
        return false;
    arena.bind();
    jpeg_decompress_struct c;
    jpeg_source_mgr src;
    Err err;
    memset(&c, 0, sizeof c);
    memset(&src, 0, sizeof src);
    c.err = jpeg_std_error(&err.pub);
    err.pub.error_exit = j_fail;
    err.pub.emit_message = on_emit;
    err.pub.output_message = on_output;
    volatile bool created = false;
    if (setjmp(err.jump)) {
        if (created)
            jpeg_destroy_decompress(&c);
        Arena::unbind();
        return false;
    }
    jpeg_create_decompress(&c);
    created = true;
    src.init_source = src_init;
    src.fill_input_buffer = src_fill;
    src.skip_input_data = src_skip;
    src.resync_to_restart = jpeg_resync_to_restart;
    src.term_source = src_term;
    src.next_input_byte = jpeg.data();
    src.bytes_in_buffer = jpeg.size();
    c.src = &src;
    jpeg_read_header(&c, TRUE);
    if (c.image_width > kFbLogoMaxSide || c.image_height > kFbLogoMaxSide) {
        jpeg_destroy_decompress(&c);
        Arena::unbind();
        return false;
    }
    c.out_color_space = JCS_EXT_RGBX;
    c.dct_method = JDCT_ISLOW;
    jpeg_start_decompress(&c);
    int iw = (int)c.output_width, ih = (int)c.output_height, sw = (int)var.xres, sh = (int)var.yres;
    int w = std::min(iw, sw), h = std::min(ih, sh), sx = (iw - w) / 2, sy = (ih - h) / 2;
    int dx = (sw - w) / 2, dy = (sh - h) / 2, bytes = (int)var.bits_per_pixel / 8;
    uint8_t* row = (uint8_t*)arena.alloc((size_t)iw * 4);
    if (!row)
        ERREXIT(&c, JERR_OUT_OF_MEMORY);
    page.assign((size_t)sh * line, 0);
    while ((int)c.output_scanline < sy + h) {
        int y = (int)c.output_scanline;
        JSAMPROW rows[1] = {row};
        jpeg_read_scanlines(&c, rows, 1);
        if (y < sy)
            continue;
        uint8_t* out = page.data() + (size_t)(dy + y - sy) * line + (size_t)dx * bytes;
        for (int x = 0; x < w; x++) {
            const uint8_t* p = row + (size_t)(sx + x) * 4;
            unsigned v = channel(p[0], var.red) | channel(p[1], var.green) | channel(p[2], var.blue);
            if (bytes == 2)
                ((uint16_t*)out)[x] = (uint16_t)v;
            else
                ((uint32_t*)out)[x] = v;
        }
    }
    jpeg_abort_decompress(&c);
    jpeg_destroy_decompress(&c);
    created = false;
    Arena::unbind();
    return true;
}

}

FbLogo fblogo_show(const std::vector<uint8_t>& jpeg, const FbLogoFb& fb)
{
    fb_var_screeninfo var;
    fb_fix_screeninfo fix;
    if (fb.io(fb.fd, FBIOGET_VSCREENINFO, &var) || fb.io(fb.fd, FBIOGET_FSCREENINFO, &fix) || !fb_pages(var, fix))
        return FbLogo::Failed;
    std::vector<uint8_t> page;
    if (!decode(jpeg, var, fix.line_length, page))
        return FbLogo::Failed;
    uint8_t* mem = fb.mem;
    if (!mem) {
        void* m = mmap(nullptr, fix.smem_len, PROT_READ | PROT_WRITE, MAP_SHARED, fb.fd, 0);
        if (m == MAP_FAILED)
            return FbLogo::Failed;
        mem = (uint8_t*)m;
    }
    FbLogo r = FbLogo::Skipped;
    size_t chunk = (size_t)kFbLogoChunkRows * fix.line_length, at = 0;
    while (at < page.size() && !fb.busy()) {
        size_t n = std::min(chunk, page.size() - at);
        memcpy(mem + at, page.data() + at, n);
        at += n;
    }
    if (at == page.size() && !fb.busy()) {
        fb.io(fb.fd, FBIOBLANK, (void*)(intptr_t)FB_BLANK_UNBLANK);
        var.yoffset = 0;
        r = fb.io(fb.fd, FBIOPAN_DISPLAY, &var) ? FbLogo::Failed : FbLogo::Drawn;
    }
    if (!fb.mem)
        munmap(mem, fix.smem_len);
    return r;
}

int fblogo_run(const char* path, const FbLogoFb& fb, int kmsg)
{
    FILE* f = fopen(path, "rb");
    if (!f) {
        fprintf(stderr, "fblogo: %s: %s\n", path, strerror(errno));
        return 1;
    }
    std::vector<uint8_t> jpeg;
    uint8_t buf[65536];
    size_t n;
    while (jpeg.size() <= kFbLogoMaxFile && (n = fread(buf, 1, sizeof buf, f)) > 0)
        jpeg.insert(jpeg.end(), buf, buf + n);
    fclose(f);
    FbLogo r = jpeg.size() > kFbLogoMaxFile ? FbLogo::Failed : fblogo_show(jpeg, fb);
    if (r == FbLogo::Failed) {
        fprintf(stderr, "fblogo: %s not drawn\n", path);
        return 1;
    }
    if (r == FbLogo::Skipped && kmsg >= 0)
        dprintf(kmsg, "funeos-fblogo: %s skipped, funeOS is up\n", path);
    return 0;
}

}
