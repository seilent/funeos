#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <functional>
#include <linux/fb.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <time.h>
#include <unistd.h>
#include <random>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include "../core/fx.h"
#include "../core/prof.h"
#include "../gfx/backdrop.h"
#include "../gfx/canvas.h"
#include "../gfx/compose.h"
#include "../gfx/glyph.h"
#include "../gfx/mip.h"
#include "../gfx/pairs.h"
#include "../gfx/present.h"
#include "../gfx/rscratch.h"
#include "../gfx/turn.h"
#include "../gfx/warp.h"
#include "../gfx/xform.h"
#include "../lib/art.h"
#include "../ui/frame.h"
#include "../ui/hud.h"
#include "../ui/nowplaying.h"
#include "../ui/qppan.h"
#include "../ui/tilt.h"
#include "stb_truetype.h"
#include "zmscene.h"

using namespace fd;

namespace {

template <class V> void copy_pix(V& dst, const std::vector<uint32_t>& src)
{
    if constexpr (std::is_same_v<V, std::vector<uint32_t>>)
        dst = src;
    else
        dst.assign(src.begin(), src.end());
}

constexpr int kPx = kPortraitW * kPortraitH;
constexpr int kRuns = 50;

using Pair = uint32_t __attribute__((may_alias));
using Surface32 = SurfaceT<X888, Rot>;
using Buffer32 = BufferT<X888, Rot>;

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

int64_t bench(const char* name, int px, const std::function<void()>& f, int runs = kRuns,
              const std::function<void()>& before = {}, bool order = false)
{
    std::vector<int64_t> t;
    f();
    for (int i = 0; i < runs; i++) {
        if (before)
            before();
        int64_t a = now_ns();
        f();
        t.push_back(now_ns() - a);
    }
    std::vector<int64_t> run = order ? t : std::vector<int64_t>{};
    std::sort(t.begin(), t.end());
    int64_t med = t[t.size() / 2];
    printf("%-26s p50 %7.2f ms  min %7.2f ms  max %7.2f ms  %6.1f ns/px\n", name, med / 1e6, t.front() / 1e6,
           t.back() / 1e6, px > 0 ? (double)med / px : 0.0);
    if (order) {
        printf("%s runs in order:", name);
        for (int64_t v : run)
            printf(" %.2f", v / 1e6);
        printf("\n");
    }
    fflush(stdout);
    return med;
}

template <uint32_t (*F)(uint32_t)>
void convert_blocked(const Surface32& fb, uint16_t* dst, int line16)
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

void convert_unroll(const Surface32& fb, uint16_t* dst, int line16)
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

bool equal_rotated(const Surface32& fb, const uint16_t* dst, int line16)
{
    for (int y = 0; y < kPortraitH; y++)
        for (int x = 0; x < kPortraitW; x++)
            if (dst[(size_t)y * line16 + x] != rgb565(fb.at(x, y)))
                return false;
    return true;
}

inline uint32_t lerp5(uint32_t d, uint32_t s, uint32_t a5)
{
    uint32_t xd = (d | d << 16) & 0x07E0F81F, xs = (s | s << 16) & 0x07E0F81F;
    uint32_t x = (xd + (((xs - xd) * a5 + 0x02008010u) >> 5)) & 0x07E0F81F;
    return (x | x >> 16) & 0xFFFF;
}

void blend565_screen(const uint16_t* s, uint16_t* d, uint32_t a5)
{
    for (int i = 0; i < kPx; i += 2) {
        uint32_t a = lerp5(d[i], s[i], a5), b = lerp5(d[i + 1], s[i + 1], a5);
        *(Pair*)(d + i) = a | b << 16;
    }
}

using S16 = SurfaceT<R565, Rows>;
using B16 = BufferT<R565, Rows>;
using S8 = SurfaceT<X888, Rows>;
using B8 = BufferT<X888, Rows>;

struct Cur {
    static int alpha(int a) { return a; }
    static uint16_t px(uint16_t d, uint16_t s, int a) { return blend565(d, s, a); }
};

struct Lerp8 {
    static int alpha(int a) { return a; }
    static uint16_t px(uint16_t d, uint16_t s, int a)
    {
        uint32_t rd = (d & 0x1Fu) | (uint32_t)(d & 0xF800) << 5, rs = (s & 0x1Fu) | (uint32_t)(s & 0xF800) << 5;
        uint32_t gd = d & 0x07E0u, gs = s & 0x07E0u;
        uint32_t rb = (rd + (((rs - rd) * (uint32_t)a) >> 8)) & 0x001F001F;
        uint32_t g = (gd + (((gs - gd) * (uint32_t)a) >> 8)) & 0x07E0;
        return (uint16_t)((rb & 0x1F) | (rb >> 5 & 0xF800) | g);
    }
};

struct Lerp5 {
    static int alpha(int a) { return std::clamp((a + 4) >> 3, 0, 32); }
    static uint16_t px(uint16_t d, uint16_t s, int a5) { return (uint16_t)lerp5(d, s, (uint32_t)a5); }
};

struct Lerp8c {
    static int alpha(int a) { return a; }
    static uint16_t px(uint16_t d, uint16_t s, int a)
    {
        int dr = d >> 11, dg = d >> 5 & 63, db = d & 31;
        int r = dr + (((s >> 11) - dr) * a >> 8), g = dg + (((s >> 5 & 63) - dg) * a >> 8),
            b = db + (((s & 31) - db) * a >> 8);
        return (uint16_t)(r << 11 | g << 5 | b);
    }
};

void noise16(uint16_t* p, size_t n)
{
    for (size_t i = 0; i < n; i++)
        p[i] = (uint16_t)rnd();
}

void to8(const B16& s, B8& d)
{
    for (size_t i = 0; i < s.pix.size(); i++)
        d.pix[i] = unpack565(s.pix[i]);
}

struct Err {
    int r = 0, g = 0, b = 0;
    size_t over = 0;
};

Err diff565(const uint16_t* got, const uint16_t* ref, size_t n)
{
    Err e;
    for (size_t i = 0; i < n; i++) {
        int dr = std::abs((got[i] >> 11) - (ref[i] >> 11)), dg = std::abs((got[i] >> 5 & 63) - (ref[i] >> 5 & 63)),
            db = std::abs((got[i] & 31) - (ref[i] & 31));
        e.r = std::max(e.r, dr);
        e.g = std::max(e.g, dg);
        e.b = std::max(e.b, db);
        if (dr > 1 || dg > 1 || db > 1)
            e.over++;
    }
    return e;
}

struct Ref {
    B16 init, out;
    B8 init8, out8;
    std::vector<uint16_t> packed;

    Ref() : packed(init.pix.size())
    {
        noise16(init.pix.data(), init.pix.size());
        to8(init, init8);
    }
    void check(const char* name, const std::function<void(const S16&)>& k16, const std::function<void(const S8&)>& k8)
    {
        out.pix = init.pix;
        out8.pix = init8.pix;
        k16(out.surface());
        k8(out8.surface());
        for (size_t i = 0; i < packed.size(); i++)
            packed[i] = pack565(out8.pix[i]);
        Err e = diff565(out.pix.data(), packed.data(), packed.size());
        printf("err %-34s max r %d g %d b %d LSB, %zu px over 1 LSB\n", name, e.r, e.g, e.b, e.over);
        fflush(stdout);
    }
};

template <class Op> void v_scrim(const S16& page, const S16& dst, uint32_t color, int a)
{
    uint16_t v = pack565(color);
    int k = Op::alpha(a);
    for (int y = 0; y < dst.h; y++) {
        const uint16_t* s = page.row(y);
        uint16_t* d = dst.row(y);
        for (int x = 0; x + 1 < dst.w; x += 2)
            *(Pair*)(d + x) = Op::px(s[x], v, k) | (uint32_t)Op::px(s[x + 1], v, k) << 16;
    }
}

void k_scrim(const S16& page, const S16& dst, uint32_t color, int a)
{
    uint16_t v = pack565(color);
    uint32_t ia = 256 - a, cr = (v >> 11) * a + 128, cg = (v >> 5 & 63) * a + 128, cb = (v & 31) * a + 128;
    auto one = [&](uint32_t p) {
        return ((p >> 11) * ia + cr) >> 8 << 11 | ((p >> 5 & 63) * ia + cg) >> 8 << 5 | ((p & 31) * ia + cb) >> 8;
    };
    for (int y = 0; y < dst.h; y++) {
        const uint16_t* s = page.row(y);
        uint16_t* d = dst.row(y);
        for (int x = 0; x + 1 < dst.w; x += 2)
            *(Pair*)(d + x) = one(s[x]) | one(s[x + 1]) << 16;
    }
}

template <class Op> void v_mix(const S16& under, const S16& over, const S16& dst, int a)
{
    int k = Op::alpha(a);
    for (int y = 0; y < dst.h; y++) {
        const uint16_t* u = under.row(y);
        const uint16_t* o = over.row(y);
        uint16_t* d = dst.row(y);
        for (int x = 0; x + 1 < dst.w; x += 2)
            *(Pair*)(d + x) = Op::px(u[x], o[x], k) | (uint32_t)Op::px(u[x + 1], o[x + 1], k) << 16;
    }
}

template <class Op>
void v_scrim_shifted(const S16& page, const S16& layer, const S16& dst, uint32_t color, int scrim_a, int top, int dy,
                     int a)
{
    uint16_t v = pack565(color);
    int sk = Op::alpha(scrim_a), k = Op::alpha(a);
    int y0 = std::max(top + dy, 0);
    for (int y = 0; y < dst.h; y++) {
        const uint16_t* s = page.row(y);
        uint16_t* d = dst.row(y);
        if (y < y0) {
            for (int x = 0; x + 1 < dst.w; x += 2)
                *(Pair*)(d + x) = Op::px(s[x], v, sk) | (uint32_t)Op::px(s[x + 1], v, sk) << 16;
            continue;
        }
        const uint16_t* l = layer.row(y - dy);
        for (int x = 0; x + 1 < dst.w; x += 2)
            *(Pair*)(d + x) = Op::px(Op::px(s[x], v, sk), l[x], k) |
                              (uint32_t)Op::px(Op::px(s[x + 1], v, sk), l[x + 1], k) << 16;
    }
}

template <class Op>
void v_coverage(const uint8_t* mask, const S16& dst, Rect p, fx scale, int cx, int cy, uint32_t color, int a)
{
    uint16_t v = pack565(color);
    int64_t inv = ((int64_t)kOne << kFxBits) / scale;
    auto fwd = [&](int q, int c) { return c + (int)(((int64_t)(q - c) * scale) >> kFxBits); };
    auto back = [&](int q, int c) { return c + (int)(((int64_t)(q - c) * inv + kHalf) >> kFxBits); };
    Rect d{fwd(p.x0, cx) - 1, fwd(p.y0, cy) - 1, fwd(p.x1, cx) + 2, fwd(p.y1, cy) + 2};
    d = d.intersect(dst.rect());
    std::vector<int> sxs((size_t)dst.w);
    for (int x = d.x0; x < d.x1; x++) {
        int sx = back(x, cx);
        sxs[(size_t)x] = sx >= p.x0 && sx < p.x1 ? sx : -1;
    }
    for (int y = d.y0; y < d.y1; y++) {
        int sy = back(y, cy);
        if (sy < p.y0 || sy >= p.y1)
            continue;
        const uint8_t* m = mask + (size_t)sy * dst.w;
        uint16_t* row = dst.row(y);
        for (int x = d.x0; x < d.x1; x++) {
            int sc = sxs[(size_t)x];
            if (sc < 0 || !m[sc])
                continue;
            row[x] = Op::px(row[x], v, Op::alpha((m[sc] + 1) * a >> 8));
        }
    }
}

template <class Op>
void v_swivel(const S16& page, const S16& layer, const uint8_t* mask, const S16& dst, const SwivelCol* cols,
              uint32_t bg, int base_a, int a)
{
    uint16_t g = pack565(bg);
    int comb = 256 - ((256 - base_a) * (256 - a) >> 8);
    int kb = Op::alpha(base_a), kc = Op::alpha(comb), k = Op::alpha(a);
    for (int y = 0; y < dst.h; y++) {
        const uint16_t* s = page.row(y);
        uint16_t* d = dst.row(y);
        const SwivelCol& c = cols[y];
        int x = 0;
        if (c.src >= 0 && a > 0) {
            const uint16_t* l = layer.row(c.src);
            const uint8_t* m = mask + (size_t)c.src * layer.w;
            int64_t acc = kHalf;
            for (; x < dst.w; x++, acc += c.w) {
                int sx = (int)(acc >> kFxBits);
                if (sx >= layer.w)
                    break;
                d[x] = m[sx] ? Op::px(Op::px(s[x], g, kb), l[sx], k) : Op::px(s[x], g, kc);
            }
        }
        for (; x < dst.w; x++)
            d[x] = Op::px(s[x], g, kb);
    }
}

template <class Op> void v_warp(const S16& src, const S16& dst, const WarpRow* rows, uint32_t bg, int a)
{
    struct Col {
        const uint16_t* p;
        uint32_t acc, step;
        int n;
    };
    int w = dst.w, h = dst.h, k = Op::alpha(a);
    uint16_t g = pack565(bg);
    std::vector<Col> cols((size_t)w);
    for (int x = 0; x < w; x++) {
        const WarpRow& r = rows[w - 1 - x];
        Col& c = cols[(size_t)x];
        c.acc = 0;
        c.step = (uint32_t)r.step;
        c.n = r.src < 0 || a <= 0 ? 0
              : r.step <= kOne    ? h
                                  : (int)std::min<int64_t>(h, (((int64_t)h << kFxBits) + r.step - 1) / r.step);
        c.p = c.n ? src.px + (w - 1 - r.src) : nullptr;
    }
    size_t stride = src.stride;
    for (int y = 0; y < h; y++) {
        uint16_t* d = dst.row(y);
        for (int x = 0; x < w; x++) {
            Col& c = cols[(size_t)x];
            if (y >= c.n) {
                d[x] = g;
                continue;
            }
            uint16_t v = c.p[(c.acc >> kFxBits) * stride];
            c.acc += c.step;
            d[x] = Op::px(g, v, k);
        }
    }
}

template <class Op, int B>
void v_warp_blocked(const S16& src, const S16& dst, const WarpRow* rows, uint32_t bg, int a)
{
    int w = dst.w, h = dst.h, k = Op::alpha(a);
    uint16_t g = pack565(bg);
    size_t stride = src.stride;
    for (int x0 = 0; x0 < w; x0 += B) {
        int x1 = std::min(w, x0 + B);
        const uint16_t* p[B];
        uint32_t acc[B], step[B];
        int n[B];
        for (int x = x0; x < x1; x++) {
            const WarpRow& r = rows[w - 1 - x];
            int i = x - x0;
            acc[i] = 0;
            step[i] = (uint32_t)r.step;
            n[i] = r.src < 0 || a <= 0 ? 0
                   : r.step <= kOne    ? h
                                       : (int)std::min<int64_t>(h, (((int64_t)h << kFxBits) + r.step - 1) / r.step);
            p[i] = n[i] ? src.px + (w - 1 - r.src) : nullptr;
        }
        for (int y = 0; y < h; y++) {
            uint16_t* d = dst.row(y) + x0;
            for (int i = 0; i < x1 - x0; i++) {
                if (y >= n[i]) {
                    d[i] = g;
                    continue;
                }
                uint16_t v = p[i][(acc[i] >> kFxBits) * stride];
                acc[i] += step[i];
                d[i] = a >= 256 ? v : Op::px(g, v, k);
            }
        }
    }
}

template <class F>
void walk_check(const char* name, const SurfaceT<F, Rows>& src, const WarpRow* rows, int a, bool motion, int eye,
                int tx, int ty, const ColSpan* skip, int h = kPortraitH)
{
    using T = typename F::T;
    std::vector<T> by_cols((size_t)kPx), by_rows((size_t)kPx);
    for (size_t i = 0; i < by_cols.size(); i++)
        by_cols[i] = by_rows[i] = (T)(i * 2654435761u);
    SurfaceT<F, Rows> dc{by_cols.data(), kPortraitW, kPortraitW, h}, dr{by_rows.data(), kPortraitW, kPortraitW, h};
    warp(src, dc, rows, 0x203040, a, motion, eye, tx, ty, skip, false, false);
    warp(src, dr, rows, 0x203040, a, motion, eye, tx, ty, skip, false, true);
    printf("walk %-34s row walk equal to the column walk %s\n", name, by_cols == by_rows ? "yes" : "NO");
}

const char* walk_name(bool rows) { return rows ? "row walk" : "column walk"; }

template <class F, class L> void thumb_load(const uint8_t* src, int px, ImageT<F, L>& out)
{
    out.w = out.h = px;
    out.mem.resize((size_t)px * px);
    for (int k = 0; k < px; k++) {
        const uint8_t* line = src + (size_t)k * px * 4;
        int x = px - 1 - k;
        for (int y = 0; y < px; y++) {
            uint32_t c;
            memcpy(&c, line + (size_t)y * 4, 4);
            out.mem[out.index(x, y)] = F::pack(c);
        }
    }
}

void thumb_lut(const uint8_t* src, int px, ImageT<R565, Rows>& out)
{
    out.w = out.h = px;
    out.mem.resize((size_t)px * px);
    for (int k = 0; k < px; k++) {
        const uint8_t* line = src + (size_t)k * px * 4;
        int x = px - 1 - k;
        for (int y = 0; y < px; y++) {
            uint32_t c;
            memcpy(&c, line + (size_t)y * 4, 4);
            out.mem[out.index(x, y)] = (uint16_t)lut565(c);
        }
    }
}

void shade_lut(const ImageT<X888, Rows>& img, const S16& dst, const int* shade, uint32_t bg)
{
    for (int y = 0; y < dst.h; y++) {
        const uint32_t* s = img.mem.data() + img.index(0, y);
        uint16_t* d = dst.row(y);
        int a = shade[y];
        for (int x = 0; x < dst.w; x++)
            d[x] = (uint16_t)lut565(blend_px(s[x], bg, a));
    }
}

struct Glyphs {
    std::vector<uint8_t> big, small;

    Glyphs() : big(22 * 30), small(14 * 20)
    {
        for (auto* v : {&big, &small})
            for (auto& c : *v) {
                uint32_t r = rnd() % 4;
                c = r == 0 ? 0 : r == 1 ? 255 : (uint8_t)rnd();
            }
    }
};

template <class F, class L> void render_rows(CanvasT<F, L>& c, const Glyphs& gl)
{
    c.ground(kScreen, 0x000000);
    for (int i = 0; i < 10; i++) {
        int y = 60 + i * 72;
        if (i == 3)
            c.blend({0, y, kPortraitW, y + 72}, 0x1BA1E2, 40);
        for (int k = 0; k < 18; k++)
            c.coverage(gl.big.data(), 22, 30, 24 + k * 23, y + 8, 0xFFFFFF, 256);
        for (int k = 0; k < 28; k++)
            c.coverage(gl.small.data(), 14, 20, 24 + k * 15, y + 44, 0x999999, 256);
        c.fill({24, y + 70, kPortraitW - 24, y + 71}, 0x333333);
    }
}

struct In16 {
    B16 a, b, c, out;
    std::vector<uint8_t> mask, cov, alpha;
    B8 a8, b8, k8, p8, cv8;
    B16 kl, pl;

    In16() : mask((size_t)kPx), cov((size_t)kPx), alpha((size_t)kPx)
    {
        noise16(a.pix.data(), a.pix.size());
        noise16(b.pix.data(), b.pix.size());
        noise16(c.pix.data(), c.pix.size());
        to8(a, a8);
        to8(b, b8);
        uint16_t key = pack565(0x000000);
        kl.pix = c.pix;
        for (size_t i = 0; i < mask.size(); i++) {
            mask[i] = (rnd() & 3) ? 255 : 0;
            if (!mask[i])
                kl.pix[i] = key;
            else if (kl.pix[i] == key)
                kl.pix[i] = 0x0841;
            cov[i] = (uint8_t)(1 + rnd() % 255);
            cv8.pix[i] = (uint32_t)cov[i] << 8;
            alpha[i] = (rnd() & 7) ? (uint8_t)(rnd() % 256) : 255;
            uint32_t al = alpha[i], v = 0;
            for (int sh : {16, 8, 0})
                v |= (rnd() % (al + 1)) << sh;
            pl.pix[i] = pack565(v);
        }
        to8(kl, k8);
        to8(pl, p8);
    }
};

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

struct Fb {
    int fd = -1;
    fb_var_screeninfo var{};
    fb_fix_screeninfo fix{};
    uint8_t* map = nullptr;
    size_t page = 0;
    int hidden = 1;

    bool open16()
    {
        fd = open("/dev/fb0", O_RDWR | O_CLOEXEC);
        if (fd < 0) {
            perror("gfxbench: /dev/fb0");
            return false;
        }
        if (ioctl(fd, FBIOGET_VSCREENINFO, &var) || ioctl(fd, FBIOGET_FSCREENINFO, &fix)) {
            perror("gfxbench: fb info");
            return false;
        }
        page = (size_t)var.yres * fix.line_length;
        printf("fb %ux%u virtual %ux%u bpp %u line %u smem 0x%lx len %u yoffset %u\n", var.xres, var.yres,
               var.xres_virtual, var.yres_virtual, var.bits_per_pixel, fix.line_length, fix.smem_start, fix.smem_len,
               var.yoffset);
        if (var.bits_per_pixel != 16 || var.xres != (unsigned)kPortraitW || var.yres != (unsigned)kPortraitH ||
            fix.line_length != (unsigned)kPortraitW * 2 || fix.smem_len < page * 2) {
            printf("fb: not the 16 bpp two page layout, skipped\n");
            return false;
        }
        map = (uint8_t*)mmap(nullptr, fix.smem_len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        if (map == MAP_FAILED) {
            map = nullptr;
            perror("gfxbench: fb mmap");
            return false;
        }
        hidden = var.yoffset == 0 ? 1 : 0;
        printf("fb: writes go to page %d, not shown\n", hidden);
        return true;
    }
    uint16_t* pix(int p) const { return (uint16_t*)(map + (size_t)p * page); }
    S16 surface(int p) const { return {pix(p), kPortraitW, kPortraitW, kPortraitH}; }
    ~Fb()
    {
        if (map)
            munmap(map, fix.smem_len);
        if (fd >= 0)
            close(fd);
    }
};

void old_scrim(const S8& page, const S8& dst, uint32_t v, int a)
{
    for (int y = 0; y < dst.h; y++) {
        const uint32_t* s = page.row(y);
        uint32_t* d = dst.row(y);
        for (int x = 0; x < dst.w; x++)
            d[x] = blend_px(s[x], v, a);
    }
}

void old_ground(const S8& dst, const S8& p, const S8* q, uint32_t ground, uint32_t key, int a1, int a2)
{
    for (int y = 0; y < dst.h; y++) {
        uint32_t* d = dst.row(y);
        const uint32_t* s = p.row(y);
        for (int x = 0; x < dst.w; x++) {
            uint32_t u = a1 >= 256 ? s[x] : blend_px(ground, s[x], a1);
            if (!q) {
                d[x] = u;
                continue;
            }
            uint32_t v = q->row(y)[x];
            d[x] = v == key ? u : a2 >= 256 ? v : blend_px(u, v, a2);
        }
    }
}

void weigh_tests(const S8& page, const S8& over)
{
    const uint32_t key = 0x00102030, ground = 0x203040;
    B8 holes, one, two;
    S8 hs = holes.surface(), o1 = one.surface(), o2 = two.surface();
    for (int y = 0; y < kPortraitH; y++)
        for (int x = 0; x < kPortraitW; x++)
            hs.at(x, y) = (x + 3 * y) % 7 ? over.at(x, y) : key;
    auto run = [&](const S8& d, int n, int a1, int a2) {
        GroundRunT<X888, Rows> g(key, ground, true);
        g.n = n;
        g.s[0] = page;
        g.s[1] = hs;
        g.a[0] = a1;
        g.a[1] = a2;
        ground_run(d, kScreen, g);
    };
    bench("8888 rows ground a 141", kPx, [&] { run(o1, 1, 141, 0); });
    bench("8888 rows ground a 141 old", kPx, [&] { old_ground(o2, page, nullptr, ground, key, 141, 0); });
    printf("8888 rows ground a 141 equal to the old %s\n", one.pix == two.pix ? "yes" : "NO");
    bench("8888 rows ground two a 141 a 200", kPx, [&] { run(o1, 2, 141, 200); });
    bench("8888 rows ground two a 141 a 200 old", kPx, [&] { old_ground(o2, page, &hs, ground, key, 141, 200); });
    printf("8888 rows ground two a 141 a 200 equal to the old %s\n", one.pix == two.pix ? "yes" : "NO");
    int cases = 0, bad = 0;
    for (uint32_t v : {0x000000u, 0xFFFFFFu, 0x1A2B3Cu, 0xF00FA5u})
        for (int al : {1, 2, 64, 127, 128, 141, 200, 254, 255}) {
            scrim(page, o1, v, al);
            old_scrim(page, o2, v, al);
            bad += one.pix != two.pix;
            cases++;
        }
    for (int a1 : {0, 1, 128, 141, 255, 256})
        for (int a2 : {0, 1, 200, 256}) {
            run(o1, 1, a1, a2);
            old_ground(o2, page, nullptr, ground, key, a1, a2);
            bad += one.pix != two.pix;
            run(o1, 2, a1, a2);
            old_ground(o2, page, &hs, ground, key, a1, a2);
            bad += one.pix != two.pix;
            cases += 2;
        }
    printf("8888 rows weights: %d scrim and ground cases, %d differ, equal to the old %s\n", cases, bad,
           bad ? "NO" : "yes");
}

#ifndef FD_PIX16
void plain_weigh(uint32_t* d, const uint32_t* s, const kern::Weigh& w, int n)
{
    int i = 0;
    for (; i + 2 <= n; i += 2) {
        uint32_t a = w(s[i]), b = w(s[i + 1]);
        d[i] = a;
        d[i + 1] = b;
    }
    if (i < n)
        d[i] = w(s[i]);
}

void line_weigh_tests(const S8& page)
{
    const uint32_t ground = 0x203040, v = 0x1A2B3C;
    B8 seed, one, two;
    S8 ss = seed.surface(), o1 = one.surface(), o2 = two.surface();
    for (int y = 0; y < kPortraitH; y++)
        for (int x = 0; x < kPortraitW; x++)
            ss.at(x, y) = page.at(x, y);
    auto run = [&](const S8& d, const S8& p, Rect clip, int a) {
        GroundRunT<X888, Rows> g(0x00102030, ground, true);
        g.n = 1;
        g.s[0] = p;
        g.a[0] = a;
        ground_run(d, clip, g);
    };
    auto rows = [&](const S8& d, uint32_t c, int wc, int wp) {
        const kern::Weigh w(c, wc, wp);
        for (int y = 0; y < kPortraitH; y++)
            plain_weigh(d.row(y), page.row(y), w, kPortraitW);
    };
    bench("8888 rows weigh scrim a 141", kPx, [&] { scrim(page, o1, v, 141); });
    bench("8888 rows weigh scrim a 141 no pref", kPx, [&] { rows(o2, v, 141, 256 - 141); });
    printf("8888 rows weigh scrim a 141 equal to no pref %s\n", one.pix == two.pix ? "yes" : "NO");
    bench("8888 rows weigh ground a 141", kPx, [&] { run(o1, page, kScreen, 141); });
    bench("8888 rows weigh ground a 141 no pref", kPx, [&] { rows(o2, ground, 256 - 141, 141); });
    printf("8888 rows weigh ground a 141 equal to no pref %s\n", one.pix == two.pix ? "yes" : "NO");
    int cases = 0, bad = 0;
    for (int x0 : {0, 1, 3, 7, 8, 9})
        for (int w : {1, 7, 8, 9, 15, 16, 17, 31, 33, kPortraitW})
            for (bool place : {false, true})
                for (bool ground_op : {false, true}) {
                    Rect r{x0, 5, std::min(x0 + w, kPortraitW), 23};
                    one.pix = seed.pix;
                    two.pix = seed.pix;
                    const S8& from = place ? o1 : page;
                    if (ground_op)
                        run(o1, from, r, 141);
                    else
                        scrim(from, o1, r, v, 141);
                    for (int y = r.y0; y < r.y1; y++)
                        for (int x = r.x0; x < r.x1; x++) {
                            uint32_t p = place ? o2.at(x, y) : page.at(x, y);
                            o2.at(x, y) = ground_op ? blend_px(ground, p, 141) : blend_px(p, v, 141);
                        }
                    bad += one.pix != two.pix;
                    cases++;
                }
    printf("8888 rows weigh lines: %d cases, %d differ, equal to the old %s\n", cases, bad, bad ? "NO" : "yes");
}
#endif

#ifndef FD_PIX16
void line_copy_tests(const S8& page)
{
    B8 one, two;
    S8 o1 = one.surface(), o2 = two.surface();
    auto rows = [&](const S8& d, bool lines) {
        for (int y = 0; y < kPortraitH; y++)
            lines ? kern::copy_lines(d.row(y), page.row(y), kPortraitW) : copy_px(d.row(y), page.row(y), kPortraitW);
    };
    bench("8888 rows copy_lines", kPx, [&] { rows(o1, true); });
    bench("8888 rows copy_lines old", kPx, [&] { rows(o2, false); });
    printf("8888 rows copy_lines equal to the old %s\n", one.pix == two.pix ? "yes" : "NO");
    int cases = 0, bad = 0;
    for (int x0 : {0, 1, 3, 7, 8, 9})
        for (int w : {1, 7, 8, 9, 15, 16, 17, 31, 33, kPortraitW - 9})
            for (int shift : {0, 1, -1, 64}) {
                for (int y = 0; y < kPortraitH; y++)
                    for (int x = 0; x < kPortraitW; x++)
                        o1.at(x, y) = page.at(x, y) ^ (uint32_t)(cases * 0x10305);
                two.pix = one.pix;
                for (int y = 5; y < 23; y++) {
                    int from = std::clamp(x0 + shift, 0, kPortraitW - w);
                    if (shift == 64) {
                        kern::copy_lines(o1.row(y) + x0, page.row(y) + x0, w);
                        copy_px(o2.row(y) + x0, page.row(y) + x0, w);
                    } else {
                        kern::copy_lines(o1.row(y) + x0, o1.row(y) + from, w);
                        copy_px(o2.row(y) + x0, o2.row(y) + from, w);
                    }
                }
                bad += one.pix != two.pix;
                cases++;
            }
    printf("8888 rows copy_lines: %d cases, %d differ, equal to the old %s\n", cases, bad, bad ? "NO" : "yes");
}
#endif

#ifndef FD_PIX16
void line_fill_tests(const S8& page)
{
    const uint32_t v = 0x1A2B3C;
    B8 one, two;
    S8 o1 = one.surface(), o2 = two.surface();
    auto rows = [&](const S8& d, bool lines) {
        for (int y = 0; y < kPortraitH; y++)
            lines ? kern::fill_lines(d.row(y), v, kPortraitW) : fill_px(d.row(y), v, kPortraitW);
    };
    bench("8888 rows fill_lines", kPx, [&] { rows(o1, true); });
    bench("8888 rows fill_lines old", kPx, [&] { rows(o2, false); });
    printf("8888 rows fill_lines equal to the old %s\n", one.pix == two.pix ? "yes" : "NO");
    int cases = 0, bad = 0;
    for (int x0 : {0, 1, 3, 7, 8, 9})
        for (int w : {0, 1, 7, 8, 9, 15, 16, 17, 31, 33, kPortraitW - 9}) {
            for (int y = 0; y < kPortraitH; y++)
                for (int x = 0; x < kPortraitW; x++)
                    o1.at(x, y) = page.at(x, y) ^ (uint32_t)(cases * 0x10305);
            two.pix = one.pix;
            for (int y = 5; y < 23; y++) {
                kern::fill_lines(o1.row(y) + x0, v, w);
                fill_px(o2.row(y) + x0, v, w);
            }
            bad += one.pix != two.pix;
            cases++;
        }
    printf("8888 rows fill_lines: %d cases, %d differ, equal to the old %s\n", cases, bad, bad ? "NO" : "yes");
}
#endif

void old_masked(const S8& layer, const uint8_t* mask, const S8& dst, Rect clip, int dx, int dy, uint32_t key, int a,
                bool motion)
{
    if (a <= 0)
        return;
    a = std::min(a, 256);
    bool q = motion && a < 256;
    std::vector<int> sx((size_t)kPortraitW);
    for (int x = 0; x < kPortraitW; x++)
        sx[(size_t)x] = x - dx;
    clip = clip.intersect(dst.rect());
    for (int y = clip.y0; y < clip.y1; y++) {
        int j = y - dy;
        if (j < 0 || j >= layer.h)
            continue;
        const uint32_t* l = layer.row(j);
        const uint8_t* m = mask + layer.index(0, j);
        uint32_t* d = dst.row(y);
        for (int x = clip.x0; x < clip.x1; x++) {
            int sc = sx[(size_t)x], mm = sc >= 0 && sc < layer.w ? m[sc] : 0;
            if (!mm)
                continue;
            uint32_t v = l[sc];
            d[x] = mm >= 255 && a >= 256 ? v
                   : q                   ? over_ground256q(d[x], v, mm, key, a)
                                         : over_ground256(d[x], v, mm, key, a);
        }
    }
}

void masked_tests(const S8& page, const S8& layer)
{
    const uint32_t key = 0x203040;
    std::vector<uint8_t> mask((size_t)kPx);
    B8 seed, one, two;
    S8 ss = seed.surface(), o1 = one.surface(), o2 = two.surface();
    for (int y = 0; y < kPortraitH; y++)
        for (int x = 0; x < kPortraitW; x++) {
            bool gap = ((x >> 4) + (y >> 3)) % 5 == 0, edge = x % 23 == 0 || y % 17 == 0;
            mask[layer.index(x, y)] = gap ? 0 : edge ? (uint8_t)((x * 7 + y * 13) % 254 + 1) : 255;
            ss.at(x, y) = (x + y) % 11 ? page.at(x, y) : key;
        }
    auto draw = [&](const S8& d, Rect clip, int dx, int dy, int a, bool motion) {
        blend_scaled_rect(layer, mask.data(), layer.rect(), d, clip, kOne, fx_int(dx), fx_int(dy), key, a, motion);
    };
    for (int a : {200, 256}) {
        char n[64];
        one.pix = seed.pix;
        two.pix = seed.pix;
        snprintf(n, sizeof n, "8888 rows masked rect a %d", a);
        bench(n, kPx, [&] { draw(o1, kScreen, 0, 0, a, true); }, kRuns, [&] { one.pix = seed.pix; });
        snprintf(n, sizeof n, "8888 rows masked rect a %d old", a);
        bench(n, kPx, [&] { old_masked(layer, mask.data(), o2, kScreen, 0, 0, key, a, true); }, kRuns,
              [&] { two.pix = seed.pix; });
        printf("8888 rows masked rect a %d equal to the old %s\n", a, one.pix == two.pix ? "yes" : "NO");
    }
    int cases = 0, bad = 0;
    const Rect inner{3, 7, kPortraitW - 9, kPortraitH - 2};
    for (int a : {1, 128, 200, 255, 256, 300})
        for (bool motion : {false, true})
            for (const auto& t : {std::make_pair(0, 0), std::make_pair(5, -3), std::make_pair(-7, 11)})
                for (const Rect& clip : {kScreen, inner}) {
                    one.pix = seed.pix;
                    two.pix = seed.pix;
                    draw(o1, clip, t.first, t.second, a, motion);
                    old_masked(layer, mask.data(), o2, clip, t.first, t.second, key, a, motion);
                    bad += one.pix != two.pix;
                    cases++;
                }
    printf("8888 rows masked rect: %d cases, %d differ, equal to the old %s\n", cases, bad, bad ? "NO" : "yes");
}

#ifndef FD_PIX16
namespace pre {

struct Taps {
    int stack[kMaxDim];
    std::vector<int> heap;
    int* p = stack;

    explicit Taps(int n)
    {
        if (n > kMaxDim) {
            heap.resize((size_t)n);
            p = heap.data();
        }
    }
    int& operator[](int i) { return p[i]; }
};

int64_t floor_div(int64_t a, int64_t b) { return a >= 0 ? a / b : -((-a + b - 1) / b); }

struct NearTap {
    int i;
    int64_t r, s;

    NearTap(int v, fx t, fx scale) : s(scale)
    {
        int64_t n = ((int64_t)v << kFxBits) + kHalf - t;
        i = (int)floor_div(n, s);
        r = n - (int64_t)i * s;
    }
    void next()
    {
        for (r += kOne; r >= s; r -= s)
            i++;
    }
};

int rect_taps(Taps& taps, int c0, int c1, int s0, int s1, fx t, fx scale, int& lo)
{
    lo = c1;
    int hi = c1;
    NearTap n(c0, t, scale);
    for (int v = c0; v < c1 && n.i < s1; v++, n.next())
        if (n.i >= s0) {
            if (lo == c1)
                lo = v;
            taps[v] = n.i;
            hi = v + 1;
        }
    return hi;
}

constexpr uint8_t kDither4[4][4] = {{8, 136, 40, 168}, {200, 72, 232, 104}, {56, 184, 24, 152}, {248, 120, 216, 88}};

void dither_row(uint8_t* th, int x0, int y)
{
    for (int i = 0; i < 4; i++)
        th[i] = kDither4[y & 3][(x0 + i) & 3];
}

template <class F> struct CoverPx {
    using T = typename F::T;
    T v;
    int a;
    bool motion, dither;

    static int cover(const T* l, const uint8_t* m, int i) { return m ? (int)m[i] : (int)(F::unpack(l[i]) >> 8 & 0xFF); }
    bool dithers() const { return std::is_same_v<F, R565> && motion && dither; }
    int16_t weight(int cov) const
    {
        if (!cov)
            return -1;
        int aa = (cov + 1) * a >> 8;
        if constexpr (std::is_same_v<F, R565>)
            return (int16_t)(!motion ? aa : dither ? 32 * aa : alpha5(aa));
        else
            return (int16_t)aa;
    }
    T put(T d, int k) const
    {
        if constexpr (std::is_same_v<F, R565>)
            return motion ? lerp565(d, v, k) : blend565(d, v, k);
        else
            return F::blend(d, v, k);
    }
};

template <class F, bool Run = false>
void cover_span(typename F::T* d, const typename F::T* l, const uint8_t* m, const int* sx, int x0, int x1,
                int16_t* tab, bool hold, bool fresh, const CoverPx<F>& px, const uint8_t* th = nullptr)
{
    if constexpr (std::is_same_v<F, X888>) {
        if (!hold) {
            int16_t k[64];
            for (int x = x0; x < x1; x += 64) {
                int e = std::min(x1, x + 64);
                for (int i = x; i < e; i++)
                    k[i - x] = px.weight(px.cover(l, m, sx[i]));
                if constexpr (Run)
                    kern::cover_run_span(d + x, k, px.v, e - x);
                else
                    kern::cover_tab_span(d + x, k, px.v, e - x);
            }
            return;
        }
    }
    if (!hold && th) {
        for (int x = x0; x < x1; x++)
            if (int k = px.weight(px.cover(l, m, sx[x])); k >= 0)
                d[x] = px.put(d[x], (k + th[x & 3]) >> 8);
        return;
    }
    if (!hold) {
        for (int x = x0; x < x1; x++)
            if (int k = px.weight(px.cover(l, m, sx[x])); k >= 0)
                d[x] = px.put(d[x], k);
        return;
    }
    if (fresh)
        for (int x = x0; x < x1; x++)
            tab[x] = px.weight(px.cover(l, m, sx[x]));
    if (th) {
        for (int x = x0; x < x1; x++)
            if (int k = tab[x]; k >= 0)
                d[x] = px.put(d[x], (k + th[x & 3]) >> 8);
        return;
    }
    if constexpr (std::is_same_v<F, X888>) {
        if constexpr (Run)
            kern::cover_run_span(d + x0, tab + x0, px.v, x1 - x0);
        else
            kern::cover_tab_span(d + x0, tab + x0, px.v, x1 - x0);
        return;
    }
    for (int x = x0; x < x1; x++)
        if (int k = tab[x]; k >= 0)
            d[x] = px.put(d[x], k);
}

template <class F, class L>
void cover_impl(const SurfaceT<F, L>& layer, const uint8_t* mask, Rect s, const SurfaceT<F, L>& dst, Rect c, fx scale,
                fx tx, fx ty, uint32_t color, int a, bool motion, bool dither)
{
    s = s.intersect(layer.rect());
    c = c.intersect(dst.rect());
    if (s.empty() || c.empty() || a <= 0 || scale <= 0)
        return;
    a = std::min(a, 256);
    Taps sx(dst.w), sy(dst.h);
    int xa = 0, ya = 0;
    int xb = rect_taps(sx, c.x0, c.x1, s.x0, s.x1, tx, scale, xa);
    int yb = rect_taps(sy, c.y0, c.y1, s.y0, s.y1, ty, scale, ya);
    if (xa >= xb || ya >= yb)
        return;
    CoverPx<F> px{F::pack(color), a, motion, dither};
    thread_local std::vector<int16_t> tab;
    tab.resize((size_t)(xb - xa));
    uint8_t th[4];
    for (int y = ya; y < yb; y++) {
        size_t at = layer.index(0, sy[y]);
        if (px.dithers())
            dither_row(th, xa, y);
        cover_span(dst.row(y) + xa, mask ? nullptr : layer.px + at, mask ? mask + at : nullptr, &sx[xa], 0, xb - xa,
                   tab.data(), true, y == ya || sy[y] != sy[y - 1], px, px.dithers() ? th : nullptr);
    }
}

}
#endif

void old_cover(const S8& layer, const uint8_t* mask, Rect src, const S8& dst, Rect clip, fx scale, fx tx, fx ty,
               uint32_t color, int a)
{
    src = src.intersect(layer.rect());
    clip = clip.intersect(dst.rect());
    if (src.empty() || clip.empty() || a <= 0 || scale <= 0)
        return;
    a = std::min(a, 256);
    auto taps = [&](int c0, int c1, int s0, int s1, fx t, std::vector<int>& v, int& lo, int& hi) {
        v.assign((size_t)c1, -1);
        lo = hi = c1;
        for (int i = c0; i < c1; i++) {
            int64_t n = ((int64_t)i << kFxBits) + kHalf - t, q = n / scale;
            q -= n % scale != 0 && n < 0;
            if (q < s0 || q >= s1)
                continue;
            v[(size_t)i] = (int)q;
            lo = std::min(lo, i);
            hi = i + 1;
        }
    };
    std::vector<int> sx, sy;
    int xa, xb, ya, yb;
    taps(clip.x0, clip.x1, src.x0, src.x1, tx, sx, xa, xb);
    taps(clip.y0, clip.y1, src.y0, src.y1, ty, sy, ya, yb);
    std::vector<int16_t> tab((size_t)dst.w);
    for (int y = ya; y < yb; y++) {
        const uint8_t* m = mask + layer.index(0, sy[(size_t)y]);
        uint32_t* d = dst.row(y);
        if (y == ya || sy[(size_t)y] != sy[(size_t)y - 1])
            for (int x = xa; x < xb; x++) {
                int c = m[sx[(size_t)x]];
                tab[(size_t)x] = (int16_t)(c ? (c + 1) * a >> 8 : -1);
            }
        for (int x = xa; x < xb; x++)
            if (int k = tab[(size_t)x]; k >= 0)
                d[x] = blend_px(d[x], color, k);
    }
}

void cover_tests(const S8& page)
{
    const Rect dlg{24, 90, kPortraitW - 24, std::min(390, kPortraitH)};
    std::vector<uint8_t> text((size_t)kPx), full((size_t)kPx), dots((size_t)kPx);
    B8 seed, one, two;
    S8 ss = seed.surface(), o1 = one.surface(), o2 = two.surface();
#ifndef FD_PIX16
    B8 three;
    S8 o3 = three.surface();
#endif
    for (int y = 0; y < kPortraitH; y++)
        for (int x = 0; x < kPortraitW; x++) {
            ss.at(x, y) = page.at(x, y);
            bool in = x >= dlg.x0 && x < dlg.x1 && y >= dlg.y0 && y < dlg.y1, line = (y - dlg.y0) % 24 < 14,
                 ink = ((x / 3) * 7 + y) % 5 < 2;
            int v = (x * 13 + y * 7) % 256;
            text[page.index(x, y)] = in && line && ink ? (uint8_t)(v < 160 ? 255 : v) : 0;
            full[page.index(x, y)] = (uint8_t)(v % 9 ? std::max(v, 1) : 255);
            dots[page.index(x, y)] = x == (y * 7) % kPortraitW || x == kPortraitW - 1 - y % 5 ? 255 : 0;
        }
    const fx cx = fx_int(kPortraitW / 2) + kHalf, cy = fx_int(kPortraitH / 2) + kHalf;
    auto timed = [&](const char* what, const uint8_t* mask, Rect src) {
        char n[80];
        fx tx = cx - fx_mul(62259, cx), ty = cy - fx_mul(62259, cy);
        one.pix = seed.pix;
        two.pix = seed.pix;
        snprintf(n, sizeof n, "8888 rows cover rect %s 0.95", what);
        bench(n, kPx, [&] { coverage_rect(page, mask, src, o1, kScreen, 62259, tx, ty, 0xFFFFFF, 200); }, kRuns,
              [&] { one.pix = seed.pix; });
        snprintf(n, sizeof n, "8888 rows cover rect %s 0.95 old", what);
        bench(n, kPx, [&] { old_cover(page, mask, src, o2, kScreen, 62259, tx, ty, 0xFFFFFF, 200); }, kRuns,
              [&] { two.pix = seed.pix; });
        printf("8888 rows cover rect %s 0.95 equal to the old %s\n", what, one.pix == two.pix ? "yes" : "NO");
#ifndef FD_PIX16
        three.pix = seed.pix;
        snprintf(n, sizeof n, "8888 rows cover rect %s 0.95 pre", what);
        bench(
            n, kPx, [&] { pre::cover_impl(page, mask, src, o3, kScreen, 62259, tx, ty, 0xFFFFFF, 200, false, false); },
            kRuns, [&] { three.pix = seed.pix; });
        printf("8888 rows cover rect %s 0.95 equal to the pre %s\n", what, one.pix == three.pix ? "yes" : "NO");
#endif
    };
    timed("dialog", text.data(), dlg);
    timed("full", full.data(), page.rect());
    int cases = 0, bad = 0;
    const Rect inner{3, 7, kPortraitW - 9, kPortraitH - 2}, odd{31, 97, 230, 301};
    for (const uint8_t* mask : {text.data(), full.data(), dots.data()})
        for (fx s : {tok::motion_dialogScale, (fx)62259, kOne, kOne * 11 / 10})
            for (int a : {1, 200, 256, 300})
                for (const Rect& src : {dlg, odd, page.rect()})
                    for (const Rect& clip : {kScreen, inner}) {
                        fx tx = cx - fx_mul(s, cx), ty = cy - fx_mul(s, cy);
                        one.pix = seed.pix;
                        two.pix = seed.pix;
                        coverage_rect(page, mask, src, o1, clip, s, tx, ty, 0xFFFFFF, a);
                        old_cover(page, mask, src, o2, clip, s, tx, ty, 0xFFFFFF, a);
                        bad += one.pix != two.pix;
                        cases++;
                    }
    printf("8888 rows cover rect: %d cases, %d differ, equal to the old %s\n", cases, bad, bad ? "NO" : "yes");
}

#if defined(__mips__) && !defined(FD_PIX16)
template <bool Pref, class Put> void line_stores(uint32_t* d, int n, Put put)
{
    int i = 0, h = std::min(n, (int)((32 - ((uintptr_t)d & 31)) & 31) / 4);
    for (; i < h; i++)
        d[i] = put(i);
    for (; i + 8 <= n; i += 8) {
        if constexpr (Pref)
            __asm__ volatile("pref 30, 0(%0)" : : "r"(d + i) : "memory");
        for (int k = 0; k < 8; k++)
            d[i + k] = put(i + k);
    }
    for (; i < n; i++)
        d[i] = put(i);
}

void line_tests(uint32_t* d, const uint32_t* s)
{
    const uint32_t mark = 0xDEADBEEF;
    const kern::Weigh w(0x000000, 141, 256 - 141);
    std::vector<uint32_t> keep(d, d + kPx), want((size_t)kPx);
    auto form = [&](const char* what, auto put) {
        char n[64];
        snprintf(n, sizeof n, "%s lines", what);
        bench(n, kPx, [&] { line_stores<false>(d, kPx, put); });
        std::copy(d, d + kPx, want.begin());
        std::fill(d, d + kPx, mark);
        snprintf(n, sizeof n, "%s lines pref 30", what);
        bench(n, kPx, [&] { line_stores<true>(d, kPx, put); });
        bool same = std::equal(want.begin(), want.end(), d);
        for (int k = 1; same && k <= 8; k++) {
            int m = kPx - 2 * k;
            std::fill(d, d + kPx, mark);
            line_stores<true>(d + k, m, [&](int i) { return put(i + k); });
            for (int i = 0; same && i < k; i++)
                same = d[i] == mark && d[kPx - 1 - i] == mark;
            same = same && std::equal(want.begin() + k, want.begin() + k + m, d + k);
        }
        printf("%s lines pref 30 equal to the plain lines %s\n", what, same ? "yes" : "NO");
    };
    form("fill", [](int) { return 0x102030u; });
    form("copy", [s](int i) { return s[i]; });
    form("scrim a 141", [s, &w](int i) { return w(s[i]); });
    std::copy(keep.begin(), keep.end(), d);
}
#endif

void tile_turn(const Surface32& fb, const S8& back, Rect m)
{
    for (int r0 = m.y0; r0 < m.y1; r0 += 8) {
        int r1 = std::min(m.y1, r0 + 8);
        for (int c0 = m.x0; c0 < m.x1; c0 += 16) {
            int n = std::min(16, m.x1 - c0);
            for (int r = r0; r < r1; r++)
                copy_turn(fb.mem_row(r) + c0, back.row(c0) + (kMemH - 1 - r), back.stride, n);
        }
    }
}

void strip_turn(const Surface32& fb, const S8& back, Rect m, uint32_t* strip)
{
    for (int r0 = m.y0; r0 < m.y1; r0 += 8) {
        int k = std::min(8, m.y1 - r0), x0 = kMemH - r0 - k;
        for (int y = m.x0; y < m.x1; y++)
            copy_px(strip + (size_t)(y - m.x0) * 8, back.row(y) + x0, k);
        for (int j = 0; j < k; j++)
            copy_turn(fb.mem_row(r0 + j) + m.x0, strip + (k - 1 - j), 8, m.x1 - m.x0);
    }
}

void turn_tests()
{
    if (!board::kFbRotated)
        return;
    B8 back;
    noise(back.pix.data(), back.pix.size());
    S8 bs = back.surface();
    Buffer32 tile, band, strip;
    Surface32 ts = tile.surface(), ns = band.surface(), ss = strip.surface();
    std::vector<uint32_t> scratch((size_t)kTurnBand * kMemH), lane((size_t)8 * kMemW);
    auto seed = [&] {
        for (Buffer32* b : {&tile, &band, &strip})
            for (size_t i = 0; i < b->pix.size(); i++)
                b->pix[i] = (uint32_t)(i * 2654435761u);
    };
    printf("turn: the presenter's turn of memory rects from a Rows frame into a RAM panel frame, tile is the 8x16 tile "
           "loop, band is the presenter's %d portrait row band through a %zu B scratch, strip is tornprobe's r3 with "
           "its fill timed\n",
           kTurnBand, scratch.size() * sizeof(uint32_t));
    const struct {
        const char* name;
        Rect m;
    } timed[] = {{"turn full frame", Rect{0, 0, kMemW, kMemH}}, {"turn damage 376x177", Rect{37, 121, 413, 298}}};
    for (const auto& t : timed) {
        char n[64];
        seed();
        snprintf(n, sizeof n, "%s tile", t.name);
        bench(n, kPx, [&] { tile_turn(ts, bs, t.m); });
        snprintf(n, sizeof n, "%s band", t.name);
        bench(n, kPx, [&] { turn_rows(ns, bs, t.m, scratch.data()); });
        printf("%s equal to the tile turn %s\n", n, band.pix == tile.pix ? "yes" : "NO");
        snprintf(n, sizeof n, "%s strip", t.name);
        bench(n, kPx, [&] { strip_turn(ss, bs, t.m, lane.data()); });
        printf("%s equal to the tile turn %s\n", n, strip.pix == tile.pix ? "yes" : "NO");
    }
    const struct {
        const char* name;
        Rect m;
    } odd[] = {{"one memory row", Rect{0, 100, kMemW, 101}},
               {"one memory column", Rect{200, 0, 201, kMemH}},
               {"one px", Rect{5, 7, 6, 8}},
               {"last px", Rect{kMemW - 1, kMemH - 1, kMemW, kMemH}},
               {"odd edges", Rect{3, 5, kMemW - 3, kMemH - 5}},
               {"inside a band and a tile", Rect{0, 0, 13, 19}},
               {"ends inside a band", Rect{17, 9, kMemW - 1, kMemH - 1}},
               {"corner 10x10", Rect{kMemW - 10, kMemH - 10, kMemW, kMemH}},
               {"band edge rows", Rect{8, 16, 24, 40}},
               {"two memory rows", Rect{41, 358, 299, 360}}};
    for (const auto& t : odd) {
        seed();
        tile_turn(ts, bs, t.m);
        turn_rows(ns, bs, t.m, scratch.data());
        printf("turn %-26s band equal to the tile turn %s\n", t.name, band.pix == tile.pix ? "yes" : "NO");
    }
}

void fb_tests(const Surface32& src)
{
    Fb f;
    if (!f.open16())
        return;
    uint16_t* back = f.pix(f.hidden);
    int line16 = kPortraitW;
    std::vector<uint16_t> ram(f.page / 2), ram2(f.page / 2);
    convert_blocked<lut565>(src, ram.data(), line16);
    int px = kPx;
    bench("fb memcpy ram to page", px, [&] { memcpy(back, ram.data(), f.page); });
    bench("fb convert into page", px, [&] { convert_blocked<lut565>(src, back, line16); });
    printf("fb convert into page equal %s\n", equal_rotated(src, back, line16) ? "yes" : "NO");
    bench("fb memcpy page to ram", px, [&] { memcpy(ram2.data(), back, f.page); });
    bench("fb blend565 in page", px, [&] { blend565_screen(ram.data(), back, 16); });
    std::vector<int64_t> t;
    fb_var_screeninfo pv = f.var;
    for (int i = 0; i < 121; i++) {
        int64_t a = now_ns();
        ioctl(f.fd, FBIOPAN_DISPLAY, &pv);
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
            ioctl(f.fd, FBIOPAN_DISPLAY, &pv);
        span = now_ns() - a;
    }
    printf("pan same page 60 back to back: %.2f ms each, %.2f Hz\n", span / 60e6, 60e9 / span);
}

struct Coh {
    int pans = 0, failed = 0, bad = 0, late = 0, pre = 0;
    size_t words = 0;
};

void coherence(Fb& f)
{
    int dm = open("/dev/mem", O_RDONLY | O_SYNC | O_CLOEXEC);
    if (dm < 0) {
        perror("gfxbench: /dev/mem");
        return;
    }
    unsigned long pg = (unsigned long)sysconf(_SC_PAGESIZE);
    unsigned long base = f.fix.smem_start & ~(pg - 1);
    size_t off = f.fix.smem_start - base, len = off + 2 * f.page;
    uint8_t* um = (uint8_t*)mmap(nullptr, len, PROT_READ, MAP_SHARED, dm, (off_t)base);
    if (um == MAP_FAILED) {
        perror("gfxbench: /dev/mem mmap");
        close(dm);
        return;
    }
    constexpr int kBand = 32;
    size_t n = (size_t)kBand * kPortraitW;
    std::vector<uint16_t> pat(n);
    fb_var_screeninfo v = f.var;
    int shown = v.yoffset ? 1 : 0, iter = 0;
    auto count = [&](const uint16_t* u) {
        size_t b = 0;
        for (size_t i = 0; i < n; i++)
            b += u[i] != pat[i];
        return b;
    };
    auto step = [&](int to, Coh& st, const char* phase) {
        int y = (iter++ * 37) % (kPortraitH - kBand);
        for (auto& p : pat)
            p = (uint16_t)rnd();
        uint16_t* dst = f.pix(to) + (size_t)y * kPortraitW;
        for (size_t i = 0; i < n; i++)
            dst[i] = pat[i];
        const uint16_t* u = (const uint16_t*)(um + off + (size_t)to * f.page) + (size_t)y * kPortraitW;
        st.pre += count(u) != 0;
        v.yoffset = (unsigned)to * v.yres;
        int64_t t0 = now_ns();
        if (ioctl(f.fd, FBIOPAN_DISPLAY, &v)) {
            st.failed++;
            return;
        }
        int64_t t1 = now_ns();
        st.pans++;
        shown = to;
        size_t b = count(u);
        if (!b)
            return;
        st.bad++;
        st.words += b;
        usleep(1000);
        size_t b1 = count(u);
        if (!b1)
            st.late++;
        printf("coh %s pan %d to page %d y %d: %zu of %zu words differ at return (pan %.2f ms), %zu after 1 ms\n",
               phase, st.pans, to, y, b, n, (t1 - t0) / 1e6, b1);
    };
    auto report = [&](const char* phase, const Coh& st) {
        printf("coh %-6s pans %d failed %d, bands differing at return %d (%zu words), clean 1 ms later %d, "
               "differing before the pan %d\n",
               phase, st.pans, st.failed, st.bad, st.words, st.late, st.pre);
        fflush(stdout);
    };
    printf("coh: %d row band written through the fb mapping, read back through /dev/mem O_SYNC at 0x%lx\n", kBand,
           f.fix.smem_start);
    Coh quiet, busy, rep;
    for (int i = 0; i < 20; i++) {
        step(1 - shown, quiet, "quiet");
        usleep(250000);
    }
    report("quiet", quiet);
    for (int i = 0; i < 300; i++)
        step(1 - shown, busy, "busy");
    report("busy", busy);
    step(0, rep, "repeat");
    step(0, rep, "repeat");
    for (int i = 0; i < 20; i++) {
        step(1 - shown, rep, "repeat");
        usleep(100000);
    }
    report("repeat", rep);
    munmap(um, len);
    close(dm);
}

struct PlatePart {
    std::vector<uint8_t> cov;
    int w = 0, h = 0, x = 0, y = 0, a = 0, box = 0;
};

struct PlateSet {
    double deg = 0;
    int eye = 0;
    double h[9];
    std::vector<PlatePart> parts;
    std::vector<uint8_t> mask;
    static constexpr int kPlate = 8, kFlat = 3;
    Rect boxes[kPlate + kFlat];
    int alpha[kPlate + kFlat] = {};
    int area = 0;

    PlateSet() : mask((size_t)kPx)
    {
        int cx = kPortraitW / 2, cy = kPortraitH / 2;
        eye = px(fx_mul(tok::motion_volumeTiltEye, tok::canvasW));
        TiltPose pose = plate_pose(tok::vol_skipX, tok::vol_ringY - tok::canvasH / 2, tok::vol_tiltReach,
                                   tok::vol_tilt / 65536.0);
        deg = std::fabs(pose.ry) * 180 / 3.14159265358979323846;
        tilt_matrix(pose, 1, cx, cy, eye, h);
        auto text = [](int w, int ht) {
            PlatePart q;
            q.w = std::max(1, w);
            q.h = std::max(1, ht);
            q.cov.resize((size_t)q.w * q.h);
            int period = std::max(4, q.h / 3);
            for (int y = 0; y < q.h; y++)
                for (int x = 0; x < q.w; x++) {
                    int ph = x % period;
                    q.cov[(size_t)y * q.w + x] = ph < period * 2 / 5 ? 255 : ph == period * 2 / 5 ? 128 : 0;
                }
            return q;
        };
        auto glyph = [](const Coverage& g) {
            PlatePart q;
            q.w = g.w;
            q.h = g.h;
            q.cov = g.rot;
            return q;
        };
        int lit = 256, dim = alpha256(tok::overlayDim);
        int ry = px(tok::vol_ringY), gx = px(tok::overlayGlyphOffset), nu = px(tok::vol_number);
        int lb = px(tok::vol_label);
        Coverage cv;
        auto add = [&](PlatePart q, int x, int y, int a, int box) {
            q.x = x;
            q.y = y;
            q.a = a;
            q.box = box;
            parts.push_back(std::move(q));
        };
        add(text(nu * 110 / 100, nu * 7 / 10), px(tok::vol_numberX), px(tok::vol_numberY) - nu * 7 / 20, lit, 1);
        glyph_coverage("plus", px(tok::vol_plus), cv);
        add(glyph(cv), cx - cv.w / 2, px(tok::vol_plusY) - cv.h / 2, lit, 2);
        for (int side : {-1, 1}) {
            glyph_coverage(side < 0 ? "skipPrevious" : "skipNext", px(tok::vol_skip), cv);
            add(glyph(cv), cx + side * gx - cv.w / 2, ry - cv.h / 2, dim, 3);
        }
        ring_coverage(px(tok::vol_ring), px(tok::vol_ringStroke), cv);
        add(glyph(cv), cx - cv.w / 2, ry - cv.h / 2, dim, 3);
        glyph_coverage("pause", px(tok::vol_pause), cv);
        add(glyph(cv), cx - cv.w / 2, ry - cv.h / 2, dim, 3);
        glyph_coverage("minus", px(tok::vol_minus), cv);
        add(glyph(cv), cx - cv.w / 2, px(tok::vol_minusY) - cv.h / 2, lit, 4);
        add(text(lb * 65 * 6 / 100, lb * 7 / 10), cx - lb * 195 / 100, px(tok::vol_labelY), dim, 5);
        int e = px(tok::vol_exit), pitch = px(tok::vol_textPitch);
        int line = alpha256(fx_mul(tok::overlayDim, kOne * 6 / 10));
        add(text(e * 62 * 4 / 100, e * 7 / 10), px(tok::vol_exitX) - e * 124 / 100, px(tok::vol_exitY) - e * 7 / 20,
            lit, kPlate);
        int vc = px(tok::vol_labelY) + lb * 7 / 20;
        int ac = std::max(px(tok::vol_textY), vc + px(tok::vol_textGap)), ab = ac + lb * 7 / 20, tb = ab + pitch;
        int ex = px(tok::vol_textX), ew = px(tok::canvasW - tok::edge) - ex;
        add(text(ew, pitch * 6 / 10), ex, ab - pitch * 6 / 10, line, kPlate + 1);
        add(text(ew, pitch * 8 / 10), ex, tb - pitch * 8 / 10, line, kPlate + 2);
        B16 plate16;
        CanvasT<R565, Rows> lc(plate16.surface(), mask.data());
        lc.ground(kScreen, 0x000000);
        for (const PlatePart& q : parts) {
            lc.coverage(q.cov.data(), q.w, q.h, q.x, q.y, 0xFFFFFF, 256);
            boxes[q.box] = boxes[q.box].unite(Rect{q.x, q.y, q.x + q.w, q.y + q.h}.intersect(kScreen));
        }
        for (const PlatePart& q : parts)
            alpha[q.box] = q.a;
        for (const Rect& r : boxes)
            area += (r.x1 - r.x0) * (r.y1 - r.y0);
    }
};

void r565_tests(bool fb, bool coh)
{
    printf("r565: <R565, Rows> kernels, %d px; err against pack(<X888, Rows>(unpack(inputs)))\n", kPx);
    In16 in;
    Ref ref;
    S16 a = in.a.surface(), b = in.b.surface(), kl = in.kl.surface(), pl = in.pl.surface(), o = in.out.surface();
    S8 a8 = in.a8.surface(), b8 = in.b8.surface(), k8 = in.k8.surface(), p8 = in.p8.surface(), cv8 = in.cv8.surface();
    const uint8_t* mask = in.mask.data();
    const uint8_t* cov = in.cov.data();
    const uint8_t* alpha = in.alpha.data();
    int sheet = alpha256(tok::motion_sheetScrim), dialog = alpha256(tok::motion_dialogScrim);
    int ph = kPortraitH / 2, top = kPortraitH - ph, dy = ph / 4;
    Rect panel{0, top, kPortraitW, kPortraitH};
    Rect dlg{24, kPortraitH / 2 - 150, kPortraitW - 24, kPortraitH / 2 + 150};
    fx np = tok::motion_nowPlayingScale, dscale = 62259;
    int cx = kPortraitW / 2, cy = kPortraitH / 2, persp = px(tok::motion_perspective);
    uint32_t bg = tok::color_bg;
    printf("r565: sheet scrim a %d, dialog scrim a %d, panel rows %d to %d dy %d, dialog rect %dx%d\n", sheet, dialog,
           top, kPortraitH, dy, dlg.x1 - dlg.x0, dlg.y1 - dlg.y0);

    bench("565 fill_px 768 KB", kPx, [&] { fill_px(o.px, (uint16_t)0x1234, kPx); });
    bench("565 copy_px 768 KB", kPx, [&] { copy_px(o.px, a.px, kPx); });
    bench("565 scrim a sheet", kPx, [&] { scrim(a, o, bg, sheet); });
    bench("565 scrim a dialog", kPx, [&] { scrim(a, o, bg, dialog); });
    bench("565 mix a 128", kPx, [&] { mix(a, b, o, 128); });
    bench("565 blend_shifted panel a 200", kPx, [&] { blend_shifted(b, o, panel, dy, 200); });
    bench("565 t12 scrim + blend_shifted", kPx, [&] {
        scrim(a, o, bg, sheet);
        blend_shifted(b, o, panel, dy, 200);
    });
    bench("565 t12 fused scrim_shifted", kPx, [&] { scrim_shifted(a, b, o, bg, sheet, panel, dy, 200); });
    bench("565 coverage_scaled mask full", kPx,
          [&] { coverage_scaled(kl, cov, o, kScreen, dscale, cx, cy, 0xFFFFFF, 200); });
    bench("565 coverage_scaled mask dialog", kPx,
          [&] { coverage_scaled(kl, cov, o, dlg, dscale, cx, cy, 0xFFFFFF, 200); });
    bench("565 t13 scrim + coverage dialog", kPx, [&] {
        scrim(a, o, bg, dialog);
        coverage_scaled(kl, cov, o, dlg, dscale, cx, cy, 0xFFFFFF, 200);
    });
    {
        PlateSet ps;
        const double* h = ps.h;
        const std::vector<PlatePart>& parts = ps.parts;
        const Rect* boxes = ps.boxes;
        const int* alpha = ps.alpha;
        std::vector<uint8_t>& pmask = ps.mask;
        B16 plate16;
        B8 plate8, out8;
        S16 l16 = plate16.surface();
        S8 l8 = plate8.surface(), o8 = out8.surface();
        printf("r565: plate at %.2f deg about y, eye %d px, the plate group's boxes from the vol tokens (EXIT and the "
               "lines draw flat), %d px (%d %% of the screen)\n",
               ps.deg, ps.eye, ps.area, ps.area * 100 / kPx);
        auto plate = [&](bool near) {
            for (int i = 0; i < 8; i++)
                coverage_homography(l16, pmask.data(), o, boxes[i], h, 0xFFFFFF, alpha[i], near, true);
        };
        auto plate8x = [&](bool near) {
            for (int i = 0; i < 8; i++)
                coverage_homography(l8, pmask.data(), o8, boxes[i], h, 0xFFFFFF, alpha[i], near);
        };
        auto direct = [&] {
            CanvasT<R565, Rows> c(o);
            for (const PlatePart& q : parts)
                c.coverage(q.cov.data(), q.w, q.h, q.x, q.y, 0xFFFFFF, q.a);
        };
        auto direct8 = [&] {
            CanvasT<X888, Rows> c(o8);
            for (const PlatePart& q : parts)
                c.coverage(q.cov.data(), q.w, q.h, q.x, q.y, 0xFFFFFF, q.a);
        };
        bench("565 plate scrim", kPx, [&] { scrim(a, o, 0x000000, 205); });
        bench("565 plate boxes bilinear", kPx, [&] { plate(false); });
        bench("565 plate boxes nearest", kPx, [&] { plate(true); });
        bench("565 plate frame scrim + boxes bilinear", kPx, [&] {
            scrim(a, o, 0x000000, 205);
            plate(false);
        });
        bench("565 flat direct draws of the same elements", kPx, direct);
        bench("565 flat frame scrim + direct draws", kPx, [&] {
            scrim(a, o, 0x000000, 205);
            direct();
        });
        bench("8888 rows plate boxes bilinear", kPx, [&] { plate8x(false); });
        bench("8888 rows plate boxes nearest", kPx, [&] { plate8x(true); });
        bench("8888 rows flat direct draws of the same elements", kPx, direct8);
    }
    bench("565 blend_scaled mask 0.9", kPx, [&] { blend_scaled(kl, mask, o, np, cx, cy, 0x000000, 200); });
    bench("565 blend_scaled_premul 0.9", kPx, [&] { blend_scaled_premul(pl, alpha, o, np, cx, cy, 200); });
    bench("565 np mix + premul", kPx, [&] {
        mix(a, b, o, 128);
        blend_scaled_premul(pl, alpha, o, np, cx, cy, 200);
    });
    bench("565 np fused mix_scaled_premul", kPx, [&] { mix_scaled_premul(a, b, 128, pl, alpha, o, np, cx, cy, 200); });
    std::vector<WarpRow> rows(kPortraitW);
    for (int ang : {0, 30, 60, 85})
        for (int al : {256, 128}) {
            turnstile_rows(fx_int(ang), 0, persp, rows.data());
            char nm[64];
            snprintf(nm, sizeof nm, "565 warp %d deg a %d", ang, al);
            bench(nm, kPx, [&] {
                warp(a, o, rows.data(), bg, al, false, 0, 0, 0, nullptr, board::kWarpPrefetch, board::kWarpRowWalk);
            });
            std::vector<uint16_t> want = in.out.pix;
            snprintf(nm, sizeof nm, "565 warp %d deg a %d %s", ang, al, walk_name(!board::kWarpRowWalk));
            bench(nm, kPx, [&] {
                warp(a, o, rows.data(), bg, al, false, 0, 0, 0, nullptr, board::kWarpPrefetch, !board::kWarpRowWalk);
            });
            printf("%s equal to the %s %s\n", nm, walk_name(board::kWarpRowWalk), want == in.out.pix ? "yes" : "NO");
        }
    {
        std::vector<ColSpan> cut((size_t)kPortraitW);
        for (int x = 0; x < kPortraitW; x++)
            cut[(size_t)x] = ColSpan{(int16_t)(x * 7 % kPortraitH), (int16_t)(x * 7 % kPortraitH + x % 90)};
        std::vector<ColSpan> flip = cut;
        for (ColSpan& c : flip)
            std::swap(c.y0, c.y1);
        int eye = kPortraitH * 46 / 100;
        for (int ang : {0, 30, 60})
            for (int al : {256, 128}) {
                turnstile_rows(fx_int(ang), kPortraitW / 3, persp, rows.data());
                char nm[64];
                snprintf(nm, sizeof nm, "565 %d deg a %d", ang, al);
                walk_check<R565>(nm, a, rows.data(), al, false, 0, 0, 0, nullptr);
                snprintf(nm, sizeof nm, "565 %d deg a %d motion eye tx ty skip", ang, al);
                walk_check<R565>(nm, a, rows.data(), al, true, eye, 5, -7, cut.data());
                snprintf(nm, sizeof nm, "565 %d deg a %d skip inverted", ang, al);
                walk_check<R565>(nm, a, rows.data(), al, true, eye, 5, -7, flip.data());
                snprintf(nm, sizeof nm, "8888 %d deg a %d", ang, al);
                walk_check<X888>(nm, a8, rows.data(), al, false, 0, 0, 0, nullptr);
                snprintf(nm, sizeof nm, "8888 %d deg a %d motion eye tx ty skip", ang, al);
                walk_check<X888>(nm, a8, rows.data(), al, true, eye, 5, -7, cut.data());
                snprintf(nm, sizeof nm, "8888 %d deg a %d skip inverted", ang, al);
                walk_check<X888>(nm, a8, rows.data(), al, true, eye, 5, -7, flip.data());
            }
        turnstile_rows(fx_int(30), kPortraitW / 3, persp, rows.data());
        walk_check<R565>("565 30 deg a 0 skip", a, rows.data(), 0, true, eye, 5, -7, cut.data());
        walk_check<X888>("8888 30 deg a 0 skip", a8, rows.data(), 0, true, eye, 5, -7, cut.data());
        std::vector<WarpRow> split = rows;
        for (int i = 0; i < kPortraitW; i++) {
            if (i % 7 == 3)
                split[(size_t)i].src = -1;
            else if (i % 5 == 1)
                split[(size_t)i].step = 0;
            else if (i % 11 == 4)
                split[(size_t)i].step = kOne * 3 / 2;
        }
        for (int al : {256, 128}) {
            char nm[64];
            snprintf(nm, sizeof nm, "565 split a %d odd eye ty", al);
            walk_check<R565>(nm, a, split.data(), al, true, 101, 0, 1, nullptr);
            snprintf(nm, sizeof nm, "565 split a %d odd eye ty skip", al);
            walk_check<R565>(nm, a, split.data(), al, true, 101, 3, 1, cut.data());
            snprintf(nm, sizeof nm, "565 30 deg a %d odd height skip", al);
            walk_check<R565>(nm, a, rows.data(), al, true, eye, 5, -7, cut.data(), kPortraitH - 1);
            snprintf(nm, sizeof nm, "8888 split a %d odd eye ty", al);
            walk_check<X888>(nm, a8, split.data(), al, true, 101, 0, 1, nullptr);
            snprintf(nm, sizeof nm, "8888 split a %d odd eye ty skip", al);
            walk_check<X888>(nm, a8, split.data(), al, true, 101, 3, 1, cut.data());
            snprintf(nm, sizeof nm, "8888 30 deg a %d odd height skip", al);
            walk_check<X888>(nm, a8, rows.data(), al, true, eye, 5, -7, cut.data(), kPortraitH - 1);
        }
    }
    std::vector<SwivelCol> cols(kPortraitH);
    swivel_cols(fx_int(30), px(tok::motion_swivelHingeY), persp, cols.data());
    bench("565 swivel mask 30 deg", kPx, [&] { swivel(a, kl, mask, o, cols.data(), 0x000000, 128, 200); });
    Rect band{0, 300, kPortraitW, 400};
    bench("565 blend_band 100 rows a 256", kPx, [&] { blend_band(b, o, band, 0, 256); });
    Projection pr;
    pr.angle = fx_int(20);
    pr.d = persp;
    bench("565 project mask 20 deg", kPx, [&] { project(kl, mask, kScreen, o, kScreen, pr, 0x000000, 256); });
    SpriteT<R565, Rows> spr;
    bench("565 project_sprite mask 20 deg", kPx, [&] { project_sprite(kl, mask, kScreen, pr, 0x000000, spr); });
    {
        CanvasT<R565, Rows> c(o);
        bench("565 draw_sprite a 200", kPx, [&] { draw_sprite(c, spr, 200); });
    }
    {
        ImageT<X888, Rows> img;
        img.w = kPortraitW;
        img.h = kPortraitH;
        copy_pix(img.mem, in.a8.pix);
        std::vector<int> shade((size_t)kPortraitH);
        for (int y = 0; y < kPortraitH; y++)
            shade[(size_t)y] = 60 + y * 180 / kPortraitH;
        bench("565 shade_backdrop", kPx, [&] { shade_backdrop(img, o, nullptr, kScreen, shade.data(), 0x000000); });
        bench("lut shade_backdrop", kPx, [&] { shade_lut(img, o, shade.data(), 0x000000); });
    }

    bench("cur scrim a sheet", kPx, [&] { v_scrim<Cur>(a, o, bg, sheet); });
    bench("lerp8 scrim a sheet", kPx, [&] { v_scrim<Lerp8>(a, o, bg, sheet); });
    bench("lerp5 scrim a sheet", kPx, [&] { v_scrim<Lerp5>(a, o, bg, sheet); });
    bench("lerp8c scrim a sheet", kPx, [&] { v_scrim<Lerp8c>(a, o, bg, sheet); });
    bench("k8 scrim a sheet", kPx, [&] { k_scrim(a, o, bg, sheet); });
    {
        std::vector<uint16_t> want((size_t)kPx);
        scrim(a, S16{want.data()}, bg, sheet);
        printf("k8 scrim equal to scrim %s\n", want == in.out.pix ? "yes" : "NO");
    }
    bench("cur mix a 128", kPx, [&] { v_mix<Cur>(a, b, o, 128); });
    bench("lerp8c mix a 128", kPx, [&] { v_mix<Lerp8c>(a, b, o, 128); });
    bench("lerp8c t12 fused", kPx, [&] { v_scrim_shifted<Lerp8c>(a, b, o, bg, sheet, top, dy, 200); });
    bench("lerp8c coverage dialog", kPx, [&] { v_coverage<Lerp8c>(cov, o, dlg, dscale, cx, cy, 0xFFFFFF, 200); });
    bench("lerp8c swivel 30 deg", kPx, [&] { v_swivel<Lerp8c>(a, kl, mask, o, cols.data(), 0x000000, 128, 200); });
    bench("lerp8 mix a 128", kPx, [&] { v_mix<Lerp8>(a, b, o, 128); });
    bench("lerp5 mix a 128", kPx, [&] { v_mix<Lerp5>(a, b, o, 128); });
    bench("cur t12 fused", kPx, [&] { v_scrim_shifted<Cur>(a, b, o, bg, sheet, top, dy, 200); });
    bench("lerp8 t12 fused", kPx, [&] { v_scrim_shifted<Lerp8>(a, b, o, bg, sheet, top, dy, 200); });
    bench("lerp5 t12 fused", kPx, [&] { v_scrim_shifted<Lerp5>(a, b, o, bg, sheet, top, dy, 200); });
    bench("cur coverage dialog", kPx, [&] { v_coverage<Cur>(cov, o, dlg, dscale, cx, cy, 0xFFFFFF, 200); });
    bench("lerp8 coverage dialog", kPx, [&] { v_coverage<Lerp8>(cov, o, dlg, dscale, cx, cy, 0xFFFFFF, 200); });
    bench("lerp5 coverage dialog", kPx, [&] { v_coverage<Lerp5>(cov, o, dlg, dscale, cx, cy, 0xFFFFFF, 200); });
    bench("cur coverage full", kPx, [&] { v_coverage<Cur>(cov, o, kScreen, dscale, cx, cy, 0xFFFFFF, 200); });
    bench("lerp8 coverage full", kPx, [&] { v_coverage<Lerp8>(cov, o, kScreen, dscale, cx, cy, 0xFFFFFF, 200); });
    bench("lerp5 coverage full", kPx, [&] { v_coverage<Lerp5>(cov, o, kScreen, dscale, cx, cy, 0xFFFFFF, 200); });
    bench("cur swivel 30 deg", kPx, [&] { v_swivel<Cur>(a, kl, mask, o, cols.data(), 0x000000, 128, 200); });
    bench("lerp8 swivel 30 deg", kPx, [&] { v_swivel<Lerp8>(a, kl, mask, o, cols.data(), 0x000000, 128, 200); });
    bench("lerp5 swivel 30 deg", kPx, [&] { v_swivel<Lerp5>(a, kl, mask, o, cols.data(), 0x000000, 128, 200); });
    turnstile_rows(fx_int(30), 0, persp, rows.data());
    bench("cur warp 30 deg a 128", kPx, [&] { v_warp<Cur>(a, o, rows.data(), bg, 128); });
    bench("lerp8 warp 30 deg a 128", kPx, [&] { v_warp<Lerp8>(a, o, rows.data(), bg, 128); });
    bench("lerp5 warp 30 deg a 128", kPx, [&] { v_warp<Lerp5>(a, o, rows.data(), bg, 128); });
    for (int ang : {0, 30, 60})
        for (int al : {256, 128}) {
            turnstile_rows(fx_int(ang), 0, persp, rows.data());
            char nm[64];
            snprintf(nm, sizeof nm, "blocked16 warp %d deg a %d", ang, al);
            bench(nm, kPx, [&] { v_warp_blocked<Cur, 16>(a, o, rows.data(), bg, al); });
            std::vector<uint16_t> want((size_t)kPx);
            warp(a, S16{want.data()}, rows.data(), bg, al);
            printf("%s equal to warp %s\n", nm, want == in.out.pix ? "yes" : "NO");
        }
    turnstile_rows(fx_int(30), 0, persp, rows.data());
    bench("blocked32 warp 30 deg a 256", kPx, [&] { v_warp_blocked<Cur, 32>(a, o, rows.data(), bg, 256); });
    bench("blocked8 warp 30 deg a 256", kPx, [&] { v_warp_blocked<Cur, 8>(a, o, rows.data(), bg, 256); });
    bench("blocked16 lerp5 warp 30 deg a 128", kPx, [&] { v_warp_blocked<Lerp5, 16>(a, o, rows.data(), bg, 128); });

    {
        int tp = 312;
        std::vector<uint8_t> raw((size_t)tp * tp * 4);
        noise((uint32_t*)raw.data(), (size_t)tp * tp);
        ImageT<R565, Rows> t16;
        bench("thumb load 312 R565 Rows", tp * tp, [&] { thumb_load(raw.data(), tp, t16); });
        ImageT<R565, Rows> tl;
        bench("thumb load 312 R565 lut", tp * tp, [&] { thumb_lut(raw.data(), tp, tl); });
        printf("thumb load 312 lut equal %s\n", tl.mem == t16.mem ? "yes" : "NO");
    }

    {
        Glyphs gl;
        std::vector<uint8_t> keep = in.mask;
        CanvasT<R565, Rows> c16(o);
        CanvasT<R565, Rows> c16m(o, in.mask.data());
        bench("render rows R565 Rows", kPx, [&] { render_rows(c16, gl); });
        bench("render rows R565 Rows mask", kPx, [&] { render_rows(c16m, gl); });
        bench("mask memset 384000", kPx, [&] { memset(in.mask.data(), 0, in.mask.size()); });
        in.mask = keep;
    }

    ref.check("scrim a sheet", [&](const S16& d) { scrim(a, d, bg, sheet); },
              [&](const S8& d) { scrim(a8, d, bg, sheet); });
    ref.check("scrim a dialog", [&](const S16& d) { scrim(a, d, bg, dialog); },
              [&](const S8& d) { scrim(a8, d, bg, dialog); });
    ref.check("mix a 128", [&](const S16& d) { mix(a, b, d, 128); }, [&](const S8& d) { mix(a8, b8, d, 128); });
    ref.check("blend_shifted panel a 200", [&](const S16& d) { blend_shifted(b, d, panel, dy, 200); },
              [&](const S8& d) { blend_shifted(b8, d, panel, dy, 200); });
    ref.check("t12 fused scrim_shifted", [&](const S16& d) { scrim_shifted(a, b, d, bg, sheet, panel, dy, 200); },
              [&](const S8& d) { scrim_shifted(a8, b8, d, bg, sheet, panel, dy, 200); });
    ref.check("coverage_scaled mask full",
              [&](const S16& d) { coverage_scaled(kl, cov, d, kScreen, dscale, cx, cy, 0xFFFFFF, 200); },
              [&](const S8& d) { coverage_scaled(cv8, d, kScreen, dscale, cx, cy, 0xFFFFFF, 200); });
    ref.check("blend_scaled mask 0.9", [&](const S16& d) { blend_scaled(kl, mask, d, np, cx, cy, 0x000000, 200); },
              [&](const S8& d) { blend_scaled(k8, d, np, cx, cy, 0x000000, 200); });
    ref.check("blend_scaled_premul 0.9", [&](const S16& d) { blend_scaled_premul(pl, alpha, d, np, cx, cy, 200); },
              [&](const S8& d) { blend_scaled_premul(p8, alpha, d, np, cx, cy, 200); });
    ref.check("np fused mix_scaled_premul",
              [&](const S16& d) { mix_scaled_premul(a, b, 128, pl, alpha, d, np, cx, cy, 200); },
              [&](const S8& d) { mix_scaled_premul(a8, b8, 128, p8, alpha, d, np, cx, cy, 200); });
    for (int ang : {30, 85})
        for (int al : {256, 128}) {
            turnstile_rows(fx_int(ang), 0, persp, rows.data());
            char nm[64];
            snprintf(nm, sizeof nm, "warp %d deg a %d", ang, al);
            ref.check(nm, [&](const S16& d) { warp(a, d, rows.data(), bg, al); },
                      [&](const S8& d) { warp(a8, d, rows.data(), bg, al); });
        }
    ref.check("swivel mask 30 deg", [&](const S16& d) { swivel(a, kl, mask, d, cols.data(), 0x000000, 128, 200); },
              [&](const S8& d) { swivel(a8, k8, d, cols.data(), 0x000000, 128, 200); });
    ref.check("blend_band 100 rows a 200", [&](const S16& d) { blend_band(b, d, band, 0, 200); },
              [&](const S8& d) { blend_band(b8, d, band, 0, 200); });
    ref.check("project mask 20 deg", [&](const S16& d) { project(kl, mask, kScreen, d, kScreen, pr, 0x000000, 256); },
              [&](const S8& d) { project(k8, kScreen, d, kScreen, pr, 0x000000, 256); });
    auto vcheck = [&](const char* tag, auto op) {
        using Op = decltype(op);
        char nm[64];
        snprintf(nm, sizeof nm, "%s scrim a sheet", tag);
        ref.check(nm, [&](const S16& d) { v_scrim<Op>(a, d, bg, sheet); },
                  [&](const S8& d) { scrim(a8, d, bg, sheet); });
        snprintf(nm, sizeof nm, "%s mix a 128", tag);
        ref.check(nm, [&](const S16& d) { v_mix<Op>(a, b, d, 128); }, [&](const S8& d) { mix(a8, b8, d, 128); });
        snprintf(nm, sizeof nm, "%s t12 fused", tag);
        ref.check(nm, [&](const S16& d) { v_scrim_shifted<Op>(a, b, d, bg, sheet, top, dy, 200); },
                  [&](const S8& d) { scrim_shifted(a8, b8, d, bg, sheet, panel, dy, 200); });
        snprintf(nm, sizeof nm, "%s coverage full", tag);
        ref.check(nm, [&](const S16& d) { v_coverage<Op>(cov, d, kScreen, dscale, cx, cy, 0xFFFFFF, 200); },
                  [&](const S8& d) { coverage_scaled(cv8, d, kScreen, dscale, cx, cy, 0xFFFFFF, 200); });
        snprintf(nm, sizeof nm, "%s swivel 30 deg", tag);
        ref.check(nm, [&](const S16& d) { v_swivel<Op>(a, kl, mask, d, cols.data(), 0x000000, 128, 200); },
                  [&](const S8& d) { swivel(a8, k8, d, cols.data(), 0x000000, 128, 200); });
        turnstile_rows(fx_int(30), 0, persp, rows.data());
        snprintf(nm, sizeof nm, "%s warp 30 deg a 128", tag);
        ref.check(nm, [&](const S16& d) { v_warp<Op>(a, d, rows.data(), bg, 128); },
                  [&](const S8& d) { warp(a8, d, rows.data(), bg, 128); });
    };
    vcheck("cur", Cur{});
    vcheck("lerp8", Lerp8{});
    vcheck("lerp5", Lerp5{});
    vcheck("lerp8c", Lerp8c{});
    {
        size_t bad = 0;
        for (int d = 0; d < 65536; d += 97)
            for (int s = 0; s < 65536; s += 89)
                for (int al = 0; al <= 256; al += 16) {
                    uint16_t got = Lerp8::px((uint16_t)d, (uint16_t)s, al);
                    uint16_t want = pack565(blend_px(unpack565((uint16_t)d), unpack565((uint16_t)s), al));
                    bad += diff565(&got, &want, 1).over;
                }
        printf("lerp8 sweep: %zu pairs over 1 LSB against blend_px\n", bad);
    }

    if (!fb)
        return;
    Fb f;
    if (!f.open16())
        return;
    S16 pg = f.surface(f.hidden), sh = f.surface(1 - f.hidden);
    bench("fb page copy forward 768 KB", kPx, [&] { copy_px(pg.px, sh.px, kPx); });
    bench("fb page copy forward 200 rows", kPx, [&] { copy_px(pg.px, sh.px, 200 * kPortraitW); });
    bench("fb page copy forward 32 rows", kPx, [&] { copy_px(pg.px, sh.px, 32 * kPortraitW); });
    bench("fb ram to page copy_px 768 KB", kPx, [&] { copy_px(pg.px, a.px, kPx); });
    bench("fb page to ram copy_px 768 KB", kPx, [&] { copy_px(o.px, pg.px, kPx); });
    bench("fb fill_px page", kPx, [&] { fill_px(pg.px, (uint16_t)0x1234, kPx); });
    bench("fb 565 scrim ram to page", kPx, [&] { scrim(a, pg, bg, sheet); });
    bench("fb 565 scrim page in place", kPx, [&] { scrim(pg, pg, bg, sheet); });
    bench("fb 565 mix into page", kPx, [&] { mix(a, b, pg, 128); });
    bench("fb 565 t12 fused into page", kPx, [&] { scrim_shifted(a, b, pg, bg, sheet, panel, dy, 200); });
    bench("fb 565 np fused into page", kPx, [&] { mix_scaled_premul(a, b, 128, pl, alpha, pg, np, cx, cy, 200); });
    turnstile_rows(fx_int(30), 0, persp, rows.data());
    bench("fb 565 warp 30 deg a 256 into page", kPx, [&] {
        warp(a, pg, rows.data(), bg, 256, false, 0, 0, 0, nullptr, board::kWarpPrefetch, board::kWarpRowWalk);
    });
    bench("fb 565 swivel into page", kPx, [&] { swivel(a, kl, mask, pg, cols.data(), 0x000000, 128, 200); });
    bench("fb lerp5 t12 fused into page", kPx, [&] { v_scrim_shifted<Lerp5>(a, b, pg, bg, sheet, top, dy, 200); });
    {
        Glyphs gl;
        CanvasT<R565, Rows> c(pg);
        bench("fb render rows R565 into page", kPx, [&] { render_rows(c, gl); });
    }
    if (coh)
        coherence(f);
}

}

template <class F> void per_call(const char* name, F f)
{
    constexpr int n = 20000;
    std::vector<int64_t> t;
    for (int k = 0; k < 9; k++) {
        int64_t a = now_ns();
        for (int i = 0; i < n; i++)
            f();
        t.push_back(now_ns() - a);
    }
    std::sort(t.begin(), t.end());
    printf("clock %-36s %8.1f ns per call (median of 9 x %d)\n", name, (double)t[4] / n, n);
    fflush(stdout);
}

void clock_costs()
{
    timespec ts;
    rusage u;
    per_call("clock_gettime MONOTONIC", [&] {
        clock_gettime(CLOCK_MONOTONIC, &ts);
        sink = (uint32_t)ts.tv_nsec;
    });
    per_call("clock_gettime THREAD_CPUTIME_ID", [&] {
        clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
        sink = (uint32_t)ts.tv_nsec;
    });
    per_call("getrusage RUSAGE_THREAD", [&] {
        getrusage(RUSAGE_THREAD, &u);
        sink = (uint32_t)u.ru_nivcsw;
    });
    per_call("prof section, profiling off", [&] {
        prof::Scope ps(prof::Glyph);
        sink = ps.in;
    });
    prof::set_main();
    prof::set(true);
    prof::frame_begin_at(prof::mono_ns());
    per_call("prof section, profiling on", [&] {
        prof::Scope ps(prof::Glyph);
        sink = ps.in;
    });
    prof::Frame f;
    prof::frame_end_at(prof::mono_ns(), f);
    printf("clock thread cpu resolution %lld ns (smallest nonzero CLOCK_THREAD_CPUTIME_ID step, -1 none in 30 ms)\n",
           (long long)prof::g.res_ns);
    prof::set(false);
}

int pinned_lane(int d, int v, int al, int k, int a, int mx)
{
    int top = (al * mx + 127) / 255;
    int c = (d * (256 - k) + std::min(v, top) * a + 128) >> 8;
    return std::min(c, mx);
}

void pinned_premul(const S16* under, const S16* over, int mix_a, const S16& layer, const uint8_t* alpha, const S16& dst,
                   fx scale, int cx, int cy, int a)
{
    int64_t inv = ((int64_t)kOne << kFxBits) / scale;
    auto unscale = [&](int v, int c) { return c + (int)(((int64_t)(v - c) * inv + kHalf) >> kFxBits); };
    std::vector<int> src_x((size_t)dst.w);
    for (int x = 0; x < dst.w; x++) {
        int sx = unscale(x, cx);
        src_x[(size_t)x] = sx >= 0 && sx < layer.w ? sx : -1;
    }
    for (int y = 0; y < dst.h; y++) {
        uint16_t* row = dst.row(y);
        if (under) {
            const uint16_t* u = under->row(y);
            const uint16_t* o = over->row(y);
            for (int x = 0; x < dst.w; x++)
                row[x] = blend565(u[x], o[x], mix_a);
        }
        int sy = unscale(y, cy);
        if (sy < 0 || sy >= layer.h)
            continue;
        const uint16_t* s = layer.row(sy);
        const uint8_t* al = alpha + layer.index(0, sy);
        for (int x = 0; x < dst.w; x++) {
            int sc = src_x[(size_t)x];
            if (sc < 0 || !al[sc])
                continue;
            uint16_t d = row[x], v = s[sc];
            int m = al[sc], k = (m + 1) * a >> 8;
            row[x] = (uint16_t)(pinned_lane(d >> 11, v >> 11, m, k, a, 31) << 11 |
                                pinned_lane(d >> 5 & 63, v >> 5 & 63, m, k, a, 63) << 5 |
                                pinned_lane(d & 31, v & 31, m, k, a, 31));
        }
    }
}

void perf_tests()
{
    printf("perf: pan projections at t = k/26 (qp_projection, menu_projection), swivel open angles, np scales; err "
           "against pack(<X888, Rows>(unpack(inputs)))\n");
    In16 in;
    Ref ref;
    S16 a = in.a.surface(), b = in.b.surface(), kl = in.kl.surface(), pl = in.pl.surface(), o = in.out.surface();
    S8 a8 = in.a8.surface(), b8 = in.b8.surface(), k8 = in.k8.surface(), p8 = in.p8.surface();
    const uint8_t* mask = in.mask.data();
    const uint8_t* alpha = in.alpha.data();
    Rect panel{0, 0, px(home_lay().qp_w), kPortraitH};
    char nm[96];
    for (int k = 0; k <= 26; k++) {
        fx t = (fx)((int64_t)kOne * k / 26);
        Projection q = qp_projection(t), m = menu_projection(t);
        int qa = alpha256(home_lay().peek_alpha + fx_mul(kOne - home_lay().peek_alpha, t));
        int ma = alpha256(kOne + fx_mul(t, tok::motion_quickplayAlpha - kOne));
        snprintf(nm, sizeof nm, "pan qp project t %d/26 a %d", k, qa);
        bench(nm, kPx, [&] { project(kl, mask, panel, o, kScreen, q, 0x000000, qa); }, 5);
        ref.check(nm, [&](const S16& d) { project(kl, mask, panel, d, kScreen, q, 0x000000, qa); },
                  [&](const S8& d) { project(k8, panel, d, kScreen, q, 0x000000, qa); });
        snprintf(nm, sizeof nm, "pan menu project t %d/26 a %d", k, ma);
        bench(nm, kPx, [&] { project(kl, mask, kScreen, o, kScreen, m, 0x000000, ma); }, 5);
        ref.check(nm, [&](const S16& d) { project(kl, mask, kScreen, d, kScreen, m, 0x000000, ma); },
                  [&](const S8& d) { project(k8, kScreen, d, kScreen, m, 0x000000, ma); });
    }
    struct End {
        const char* name;
        Rect r;
        Projection pr;
    };
    for (const End& e : {End{"peek sprite qp t 0", panel, qp_projection(0)},
                         End{"menu sprite menu t 1", kScreen, menu_projection(kOne)}}) {
        SpriteT<R565, Rows> spr;
        SpriteT<X888, Rows> spr8;
        snprintf(nm, sizeof nm, "project_sprite %s", e.name);
        bench(nm, kPx, [&] { project_sprite(kl, mask, e.r, e.pr, 0x000000, spr); }, 5);
        snprintf(nm, sizeof nm, "draw_sprite %s a 256", e.name);
        CanvasT<R565, Rows> c(o);
        bench(nm, kPx, [&] { draw_sprite(c, spr, 256); });
        snprintf(nm, sizeof nm, "sprite %s", e.name);
        ref.check(nm,
                  [&](const S16& d) {
                      CanvasT<R565, Rows> dc(d);
                      draw_sprite(dc, spr, 256);
                  },
                  [&](const S8& d) {
                      project_sprite(k8, e.r, e.pr, 0x000000, spr8);
                      CanvasT<X888, Rows> dc(d);
                      draw_sprite(dc, spr8, 256);
                  });
    }
    std::vector<SwivelCol> cols(kPortraitH);
    int persp = px(tok::motion_perspective);
    for (int k = 0; k <= 8; k++) {
        fx v = (fx)((int64_t)kOne * k / 8);
        fx angle = -fx_mul(tok::motion_swivelAngle, kOne - v);
        fx body = kOne - fx_mul(kOne - tok::motion_swivelDim, v);
        int ba = alpha256(kOne - fx_mul(body, kOne - v)), va = alpha256(v);
        bool motion = k < 8;
        swivel_cols(angle, px(tok::motion_swivelHingeY), persp, cols.data());
        snprintf(nm, sizeof nm, "swivel open v %d/8 base %d a %d%s", k, ba, va, motion ? " motion" : "");
        bench(nm, kPx, [&] { swivel(a, kl, mask, o, cols.data(), 0x000000, ba, va, motion); }, 5);
        ref.check(nm, [&](const S16& d) { swivel(a, kl, mask, d, cols.data(), 0x000000, ba, va, motion); },
                  [&](const S8& d) { swivel(a8, k8, d, cols.data(), 0x000000, ba, va); });
    }
    int cx = kPortraitW / 2, cy = kPortraitH / 2;
    std::vector<uint16_t> want((size_t)kPx);
    S16 w{want.data()};
    auto same = [&](const char* name) {
        printf("%s equal to the pinned kernel %s\n", name, want == in.out.pix ? "yes" : "NO");
    };
    for (fx sc : {(fx)58982, (fx)62259}) {
        int pc = (int)(((int64_t)sc * 100 + kHalf) >> kFxBits);
        snprintf(nm, sizeof nm, "pinned premul 0.%02d a 200", pc);
        bench(nm, kPx, [&] { pinned_premul(nullptr, nullptr, 0, pl, alpha, w, sc, cx, cy, 200); });
        snprintf(nm, sizeof nm, "blend_scaled_premul 0.%02d a 200", pc);
        bench(nm, kPx, [&] { blend_scaled_premul(pl, alpha, o, sc, cx, cy, 200); });
        ref.check(nm, [&](const S16& d) { blend_scaled_premul(pl, alpha, d, sc, cx, cy, 200); },
                  [&](const S8& d) { blend_scaled_premul(p8, alpha, d, sc, cx, cy, 200); });
        copy_px(in.out.pix.data(), in.c.pix.data(), kPx);
        copy_px(want.data(), in.c.pix.data(), kPx);
        blend_scaled_premul(pl, alpha, o, sc, cx, cy, 200);
        pinned_premul(nullptr, nullptr, 0, pl, alpha, w, sc, cx, cy, 200);
        same(nm);
        for (int ma : {128, 64}) {
            snprintf(nm, sizeof nm, "pinned mix premul 0.%02d mix %d a 200", pc, ma);
            bench(nm, kPx, [&] { pinned_premul(&a, &b, ma, pl, alpha, w, sc, cx, cy, 200); });
            snprintf(nm, sizeof nm, "mix_scaled_premul 0.%02d mix %d a 200", pc, ma);
            bench(nm, kPx, [&] { mix_scaled_premul(a, b, ma, pl, alpha, o, sc, cx, cy, 200); });
            ref.check(nm, [&](const S16& d) { mix_scaled_premul(a, b, ma, pl, alpha, d, sc, cx, cy, 200); },
                      [&](const S8& d) { mix_scaled_premul(a8, b8, ma, p8, alpha, d, sc, cx, cy, 200); });
            mix_scaled_premul(a, b, ma, pl, alpha, o, sc, cx, cy, 200);
            pinned_premul(&a, &b, ma, pl, alpha, w, sc, cx, cy, 200);
            same(nm);
            snprintf(nm, sizeof nm, "mix_scaled_premul 0.%02d mix %d a 200 motion", pc, ma);
            bench(nm, kPx, [&] { mix_scaled_premul(a, b, ma, pl, alpha, o, sc, cx, cy, 200, true); });
            ref.check(nm, [&](const S16& d) { mix_scaled_premul(a, b, ma, pl, alpha, d, sc, cx, cy, 200, true); },
                      [&](const S8& d) { mix_scaled_premul(a8, b8, ma, p8, alpha, d, sc, cx, cy, 200); });
            int la = 256 - ma;
            snprintf(nm, sizeof nm, "np scrim + blend_scaled 0.%02d s %d a %d", pc, ma, la);
            bench(nm, kPx, [&] {
                scrim(a, o, 0x000000, ma);
                blend_scaled(kl, mask, o, sc, cx, cy, 0x000000, la);
            });
            snprintf(nm, sizeof nm, "np scrim_scaled 0.%02d s %d a %d", pc, ma, la);
            bench(nm, kPx, [&] { scrim_scaled(a, kl, mask, o, 0x000000, ma, sc, cx, cy, 0x000000, la); });
            ref.check(nm, [&](const S16& d) { scrim_scaled(a, kl, mask, d, 0x000000, ma, sc, cx, cy, 0x000000, la); },
                      [&](const S8& d) { scrim_scaled(a8, k8, d, 0x000000, ma, sc, cx, cy, 0x000000, la); });
            snprintf(nm, sizeof nm, "np scrim_scaled 0.%02d s %d a %d motion", pc, ma, la);
            bench(nm, kPx, [&] { scrim_scaled(a, kl, mask, o, 0x000000, ma, sc, cx, cy, 0x000000, la, true); });
            ref.check(nm,
                      [&](const S16& d) { scrim_scaled(a, kl, mask, d, 0x000000, ma, sc, cx, cy, 0x000000, la, true); },
                      [&](const S8& d) { scrim_scaled(a8, k8, d, 0x000000, ma, sc, cx, cy, 0x000000, la); });
        }
    }
}

struct NpW {
    uint32_t ws, wv, crb, cg;
};

struct NpCur {
    static NpW weights(uint16_t v, int sa, int la)
    {
        uint32_t ws = (uint32_t)(((256 - sa) * (256 - la) + 32) >> 6), wv = (uint32_t)la * 4, wc = 1024 - ws - wv;
        uint32_t sv = (uint32_t)(v & 0xF800) << 5 | (v & 31);
        return {ws, wv, sv * wc + 0x02000200, (uint32_t)(v >> 5 & 63) * wc + 512};
    }
    static uint16_t px(uint16_t p, uint16_t l, const NpW& w)
    {
        uint32_t sp = (uint32_t)(p & 0xF800) << 5 | (p & 31), sl = (uint32_t)(l & 0xF800) << 5 | (l & 31);
        uint32_t rb = (sp * w.ws + sl * w.wv + w.crb) >> 10 & 0x001F001F;
        uint32_t gg = ((uint32_t)(p >> 5 & 63) * w.ws + (uint32_t)(l >> 5 & 63) * w.wv + w.cg) >> 10;
        return (uint16_t)((rb >> 5 & 0xF800) | gg << 5 | (rb & 31));
    }
};

template <int Bits> NpW np_small(int sa, int la)
{
    constexpr int kSum = 1 << Bits, kShift = 16 - Bits;
    int ws = ((256 - sa) * (256 - la) + (1 << (kShift - 1))) >> kShift, wv = (la * kSum + 128) >> 8;
    int wc = kSum - ws - wv;
    if (wc < 0) {
        ws += wc;
        wc = 0;
    }
    return {(uint32_t)ws, (uint32_t)wv, (uint32_t)wc, 0};
}

struct NpW6 {
    static NpW weights(uint16_t v, int sa, int la)
    {
        NpW w = np_small<6>(sa, la);
        uint32_t wc = w.crb;
        w.crb = (v & 0xF81Fu) * wc + 0x0010020;
        w.cg = (v & 0x07E0u) * wc + 0x400;
        return w;
    }
    static uint16_t px(uint16_t p, uint16_t l, const NpW& w)
    {
        uint32_t rb = ((p & 0xF81Fu) * w.ws + (l & 0xF81Fu) * w.wv + w.crb) >> 6 & 0xF81F;
        uint32_t gg = ((p & 0x07E0u) * w.ws + (l & 0x07E0u) * w.wv + w.cg) >> 6 & 0x07E0;
        return (uint16_t)(rb | gg);
    }
};

struct NpP5 {
    static NpW weights(uint16_t v, int sa, int la)
    {
        NpW w = np_small<5>(sa, la);
        w.crb = spread565(v) * w.crb + 0x02008010;
        return w;
    }
    static uint16_t px(uint16_t p, uint16_t l, const NpW& w)
    {
        return fold565((spread565(p) * w.ws + spread565(l) * w.wv + w.crb) >> 5 & 0x07E0F81F);
    }
};

struct NpFloor {
    static NpW weights(uint16_t, int, int) { return {}; }
    static uint16_t px(uint16_t, uint16_t l, const NpW&) { return l; }
};

template <class Form>
void v_np(const S16& page, const S16& layer, const uint8_t* mask, const S16& dst, uint32_t color, int sa, fx scale,
          int cx, int cy, int la)
{
    uint16_t v = pack565(color);
    int sk = alpha5(sa);
    NpW w = Form::weights(v, sa, la);
    int64_t inv = ((int64_t)kOne << kFxBits) / scale;
    auto unscale = [&](int t, int c) { return c + (int)(((int64_t)(t - c) * inv + kHalf) >> kFxBits); };
    std::vector<int> src_x((size_t)dst.w);
    int x0 = dst.w, x1 = dst.w;
    for (int x = 0; x < dst.w; x++) {
        int sx = unscale(x, cx);
        src_x[(size_t)x] = sx >= 0 && sx < layer.w ? sx : -1;
        if (src_x[(size_t)x] >= 0) {
            x0 = std::min(x0, x);
            x1 = x + 1;
        }
    }
    for (int y = 0; y < dst.h; y++) {
        const uint16_t* s = page.row(y);
        uint16_t* d = dst.row(y);
        int sy = unscale(y, cy);
        if (sy < 0 || sy >= layer.h) {
            for (int x = 0; x < dst.w; x++)
                d[x] = lerp565(s[x], v, sk);
            continue;
        }
        const uint16_t* l = layer.row(sy);
        const uint8_t* m = mask + layer.index(0, sy);
        for (int x = 0; x < x0; x++)
            d[x] = lerp565(s[x], v, sk);
        for (int x = x0; x < x1; x++) {
            int sc = src_x[(size_t)x];
            d[x] = m[sc] ? Form::px(s[x], l[sc], w) : lerp565(s[x], v, sk);
        }
        for (int x = x1; x < dst.w; x++)
            d[x] = lerp565(s[x], v, sk);
    }
}

template <class Form, bool Half = false>
void v_np2(const S16& page, const S16& layer, const uint8_t* mask, const S16& dst, uint32_t color, int sa, fx scale,
           int cx, int cy, int la)
{
    uint16_t v = pack565(color);
    int sk = alpha5(sa);
    NpW w = Form::weights(v, sa, la);
    int64_t inv = ((int64_t)kOne << kFxBits) / scale;
    auto unscale = [&](int t, int c) { return c + (int)(((int64_t)(t - c) * inv + kHalf) >> kFxBits); };
    std::vector<int> src_x((size_t)dst.w + 1);
    int x0 = dst.w, x1 = dst.w;
    for (int x = 0; x < dst.w; x++) {
        int sx = unscale(x, cx);
        src_x[(size_t)x] = sx >= 0 && sx < layer.w ? sx : -1;
        if (src_x[(size_t)x] >= 0) {
            x0 = std::min(x0, x);
            x1 = x + 1;
        }
    }
    int e0 = (x0 + 1) & ~1, e1 = std::max(e0, x1 & ~1);
    auto one = [&](uint16_t p, const uint16_t* l, const uint8_t* m, int x) {
        int sc = src_x[(size_t)x];
        return m[sc] ? Form::px(p, l[sc], w) : lerp565(p, v, sk);
    };
    for (int y = 0; y < dst.h; y++) {
        const uint16_t* s = page.row(y);
        uint16_t* d = dst.row(y);
        int sy = unscale(y, cy);
        if (sy < 0 || sy >= layer.h) {
            for (int x = 0; x < dst.w; x++)
                d[x] = lerp565(s[x], v, sk);
            continue;
        }
        const uint16_t* l = layer.row(sy);
        const uint8_t* m = mask + layer.index(0, sy);
        for (int x = 0; x < x0; x++)
            d[x] = lerp565(s[x], v, sk);
        for (int x = x0; x < e0; x++)
            d[x] = one(s[x], l, m, x);
        for (int x = e0; x < e1; x += 2) {
            uint32_t pp = *(const PixPair*)(s + x);
            int c0 = src_x[(size_t)x], c1 = Half ? c0 : src_x[(size_t)x + 1];
            int m0 = m[c0], m1 = Half ? m0 : m[c1];
            uint16_t l0 = l[c0], l1 = Half ? l0 : l[c1], p0 = (uint16_t)pp, p1 = (uint16_t)(pp >> 16);
            uint32_t o0, o1;
            if ((m0 & m1) == 255) {
                o0 = Form::px(p0, l0, w);
                o1 = Form::px(p1, l1, w);
            } else {
                o0 = m0 ? Form::px(p0, l0, w) : lerp565(p0, v, sk);
                o1 = m1 ? Form::px(p1, l1, w) : lerp565(p1, v, sk);
            }
            *(PixPair*)(d + x) = o0 | o1 << 16;
        }
        for (int x = e1; x < x1; x++)
            d[x] = one(s[x], l, m, x);
        for (int x = x1; x < dst.w; x++)
            d[x] = lerp565(s[x], v, sk);
    }
}

void v_npspan(const S16& page, const S16& layer, const uint8_t* mask, const S16& dst, uint32_t color, int sa,
              fx scale, int cx, int cy, int la)
{
    uint16_t v = pack565(color);
    int sk = alpha5(sa);
    NpW w = NpP5::weights(v, sa, la);
    int64_t inv = ((int64_t)kOne << kFxBits) / scale;
    auto unscale = [&](int t, int c) { return c + (int)(((int64_t)(t - c) * inv + kHalf) >> kFxBits); };
    std::vector<int> src_x((size_t)dst.w), first((size_t)layer.w + 1, dst.w);
    int x0 = dst.w, x1 = dst.w;
    for (int x = 0; x < dst.w; x++) {
        int sx = unscale(x, cx);
        src_x[(size_t)x] = sx >= 0 && sx < layer.w ? sx : -1;
        if (src_x[(size_t)x] >= 0) {
            x0 = std::min(x0, x);
            x1 = x + 1;
        }
    }
    for (int x = x1 - 1; x >= x0; x--)
        first[(size_t)src_x[(size_t)x]] = x;
    for (int c = layer.w - 1; c >= 0; c--)
        first[(size_t)c] = std::min(first[(size_t)c], first[(size_t)c + 1]);
    auto lerp_span = [&](const uint16_t* s, uint16_t* d, int a, int b) {
        pair_span(d, a, b, [&](int x) { return lerp565(s[x], v, sk); });
    };
    int c0 = x0 < x1 ? src_x[(size_t)x0] : 0, c1 = x0 < x1 ? src_x[(size_t)x1 - 1] + 1 : 0;
    for (int y = 0; y < dst.h; y++) {
        const uint16_t* s = page.row(y);
        uint16_t* d = dst.row(y);
        int sy = unscale(y, cy);
        if (sy < 0 || sy >= layer.h || x0 >= x1) {
            lerp_span(s, d, 0, dst.w);
            continue;
        }
        const uint16_t* l = layer.row(sy);
        const uint8_t* m = mask + layer.index(0, sy);
        lerp_span(s, d, 0, x0);
        int c = c0;
        while (c < c1) {
            int k = m[c] == 0 ? 0 : m[c] == 255 ? 1 : 2, e = c + 1;
            if (k == 0)
                while (e < c1 && !m[e])
                    e++;
            else if (k == 1)
                while (e < c1 && m[e] == 255)
                    e++;
            int a = std::max(first[(size_t)c], x0), b = std::min(first[(size_t)e], x1);
            if (k == 0)
                lerp_span(s, d, a, b);
            else if (k == 1)
                pair_span(d, a, b, [&](int x) { return NpP5::px(s[x], l[src_x[(size_t)x]], w); });
            else
                for (int x = a; x < b; x++)
                    d[x] = NpP5::px(s[x], l[src_x[(size_t)x]], w);
            c = e;
        }
        lerp_span(s, d, x1, dst.w);
    }
}

void np_forms()
{
    printf("np: scrim_scaled motion covered pixel forms (cur 10 bit weights in two words, w6 6 bit in two words, p5 5 "
           "bit packed 0x07E0F81F, floor = layer copy); err against pack(<X888, Rows>)\n");
    In16 in;
    Ref ref;
    S16 a = in.a.surface(), kl = in.kl.surface(), o = in.out.surface();
    S8 a8 = in.a8.surface(), k8 = in.k8.surface();
    std::vector<uint8_t> full(in.mask.size(), 255);
    B16 kf;
    kf.pix = in.c.pix;
    for (uint16_t& p : kf.pix)
        if (p == 0)
            p = 0x0841;
    B8 kf8;
    to8(kf, kf8);
    S16 klf = kf.surface();
    S8 k8f = kf8.surface();
    int cx = fx_round(kPortraitW * tok::motion_nowPlayingOriginX);
    int cy = fx_round(kPortraitH * tok::motion_nowPlayingOriginY);
    std::vector<uint16_t> want((size_t)kPx);
    S16 w{want.data()};
    char nm[96];
    for (fx sc : {(fx)58982, (fx)62259})
        for (int ma : {128, 64, 101})
            for (bool dense : {false, true}) {
                int pc = (int)(((int64_t)sc * 100 + kHalf) >> kFxBits), la = ma == 101 ? 151 : 256 - ma;
                const S16& lay = dense ? klf : kl;
                const S8& lay8 = dense ? k8f : k8;
                const uint8_t* mk = dense ? full.data() : in.mask.data();
                const char* tag = dense ? "full" : "3/4";
                auto row = [&](const char* form, auto fn) {
                    snprintf(nm, sizeof nm, "np %s 0.%02d s %d a %d mask %s", form, pc, ma, la, tag);
                    bench(nm, kPx, [&] { fn(o); });
                    ref.check(nm, fn, [&](const S8& d) {
                        scrim_scaled(a8, lay8, d, 0x000000, ma, sc, cx, cy, 0x000000, la);
                    });
                };
                row("lib motion",
                    [&](const S16& d) { scrim_scaled(a, lay, mk, d, 0x000000, ma, sc, cx, cy, 0x000000, la, true); });
                row("cur", [&](const S16& d) { v_np<NpCur>(a, lay, mk, d, 0x000000, ma, sc, cx, cy, la); });
                row("w6", [&](const S16& d) { v_np<NpW6>(a, lay, mk, d, 0x000000, ma, sc, cx, cy, la); });
                row("p5", [&](const S16& d) { v_np<NpP5>(a, lay, mk, d, 0x000000, ma, sc, cx, cy, la); });
                row("p5x2", [&](const S16& d) { v_np2<NpP5>(a, lay, mk, d, 0x000000, ma, sc, cx, cy, la); });
                row("p5x2 half layer", [&](const S16& d) {
                    v_np2<NpP5, true>(a, lay, mk, d, 0x000000, ma, sc, cx, cy, la);
                });
                row("curx2", [&](const S16& d) { v_np2<NpCur>(a, lay, mk, d, 0x000000, ma, sc, cx, cy, la); });
                snprintf(nm, sizeof nm, "np floor 0.%02d mask %s", pc, tag);
                bench(nm, kPx, [&] { v_np<NpFloor>(a, lay, mk, o, 0x000000, ma, sc, cx, cy, la); });
                snprintf(nm, sizeof nm, "np floor x2 0.%02d mask %s", pc, tag);
                bench(nm, kPx, [&] { v_np2<NpFloor>(a, lay, mk, o, 0x000000, ma, sc, cx, cy, la); });
                scrim_scaled(a, lay, mk, w, 0x000000, ma, sc, cx, cy, 0x000000, la, true);
                v_np<NpCur>(a, lay, mk, o, 0x000000, ma, sc, cx, cy, la);
                printf("np cur 0.%02d s %d mask %s equal to the library %s\n", pc, ma, tag,
                       want == in.out.pix ? "yes" : "NO");
            }
}

void base_scrim5(const S16& page, const S16& dst, uint32_t color, int a)
{
    uint16_t v = pack565(color);
    int k = alpha5(a);
    for (int y = 0; y < dst.h; y++) {
        const uint16_t* s = page.row(y);
        uint16_t* d = dst.row(y);
        for (int x = 0; x < dst.w; x++)
            d[x] = lerp565(s[x], v, k);
    }
}

void base_swivel5(const S16& page, const S16& layer, const uint8_t* mask, const S16& dst, const SwivelCol* cols,
                  uint32_t bg, int base_a, int a)
{
    uint16_t g = pack565(bg);
    int comb = 256 - ((256 - base_a) * (256 - a) >> 8);
    int kc = alpha5(comb), kb = alpha5(base_a), kv = alpha5(a);
    for (int y = 0; y < dst.h; y++) {
        const uint16_t* s = page.row(y);
        uint16_t* d = dst.row(y);
        const SwivelCol& k = cols[y];
        int n = 0;
        if (k.src >= 0 && a > 0) {
            if (k.w == 0)
                n = dst.w;
            else if (k.w > 0) {
                int64_t lim = ((int64_t)layer.w << kFxBits) - kHalf;
                n = (int)std::clamp<int64_t>((lim + k.w - 1) / k.w, 0, dst.w);
            }
        }
        const uint16_t* l = n ? layer.row(k.src) : nullptr;
        const uint8_t* m = n ? mask + layer.index(0, k.src) : nullptr;
        int64_t acc = kHalf;
        for (int x = 0; x < n; x++, acc += k.w) {
            int sx = (int)(acc >> kFxBits);
            uint16_t v = l[sx];
            d[x] = !m[sx] ? lerp565(s[x], g, kc) : lerp565(lerp565(s[x], g, kb), v, kv);
        }
        for (int x = n; x < dst.w; x++)
            d[x] = lerp565(s[x], g, kb);
    }
}

void base_mix_premul5(const S16& under, const S16& over, int mix_a, const S16& layer, const uint8_t* alpha,
                      const S16& dst, fx scale, int cx, int cy, int a)
{
    int64_t inv = ((int64_t)kOne << kFxBits) / scale;
    auto unscale = [&](int t, int c) { return c + (int)(((int64_t)(t - c) * inv + kHalf) >> kFxBits); };
    std::vector<int> src_x((size_t)dst.w);
    int x0 = dst.w, x1 = dst.w;
    for (int x = 0; x < dst.w; x++) {
        int sx = unscale(x, cx);
        src_x[(size_t)x] = sx >= 0 && sx < layer.w ? sx : -1;
        if (src_x[(size_t)x] >= 0) {
            x0 = std::min(x0, x);
            x1 = x + 1;
        }
    }
    uint32_t ik[256];
    for (int al = 0; al < 256; al++)
        ik[al] = 256 - (uint32_t)((al + 1) * a >> 8);
    int mk = alpha5(mix_a);
    auto pre = [&](uint16_t d, uint16_t v, int al) {
        auto top = [&](int mx) { return (al * mx + 127) / 255; };
        uint32_t ika = ik[al], ua = (uint32_t)a;
        uint32_t vr = std::min<uint32_t>(v >> 11, top(31)), vg = std::min<uint32_t>(v >> 5 & 63, top(63)),
                 vb = std::min<uint32_t>(v & 31, top(31));
        uint32_t sd = (uint32_t)(d & 0xF800) << 5 | (d & 31);
        uint32_t rb = (sd * ika + (vr << 16 | vb) * ua + 0x00800080) >> 8 & 0x003F003F;
        uint32_t gg = std::min<uint32_t>(((uint32_t)(d >> 5 & 63) * ika + vg * ua + 128) >> 8, 63);
        uint32_t ov = rb & 0x00200020;
        rb = (rb | (ov - (ov >> 5))) & 0x001F001F;
        return (uint16_t)((rb >> 5 & 0xF800) | gg << 5 | (rb & 31));
    };
    for (int y = 0; y < dst.h; y++) {
        uint16_t* row = dst.row(y);
        const uint16_t* u = under.row(y);
        const uint16_t* o = over.row(y);
        int sy = unscale(y, cy);
        bool on = sy >= 0 && sy < layer.h;
        int l0 = on ? x0 : dst.w, l1 = on ? x1 : dst.w;
        for (int x = 0; x < l0; x++)
            row[x] = lerp565(u[x], o[x], mk);
        for (int x = l1; x < dst.w; x++)
            row[x] = lerp565(u[x], o[x], mk);
        if (!on)
            continue;
        const uint16_t* s = layer.row(sy);
        const uint8_t* al = alpha + layer.index(0, sy);
        for (int x = x0; x < x1; x++) {
            uint16_t p = lerp565(u[x], o[x], mk);
            int sc = src_x[(size_t)x], m = al[sc];
            row[x] = m ? pre(p, s[sc], m) : p;
        }
    }
}

struct PinTops {
    uint8_t c5[256], c6[256];
};

constexpr PinTops pin_make_tops()
{
    PinTops t{};
    for (int al = 0; al < 256; al++) {
        t.c5[al] = (uint8_t)((al * 31 + 127) / 255);
        t.c6[al] = (uint8_t)((al * 63 + 127) / 255);
    }
    return t;
}

constexpr PinTops kPinTops = pin_make_tops();

uint32_t pin_spread16(uint16_t p) { return (uint32_t)(p & 0xF800) << 5 | (p & 31); }

uint16_t pin_mix565(uint16_t u, uint16_t o, int a)
{
    uint32_t ia = 256 - (uint32_t)a;
    uint32_t rb = (pin_spread16(o) * (uint32_t)a + pin_spread16(u) * ia + 0x00800080) >> 8;
    uint32_t g = ((uint32_t)(o >> 5 & 63) * (uint32_t)a + (uint32_t)(u >> 5 & 63) * ia + 128) >> 8;
    return (uint16_t)((rb >> 5 & 0xF800) | g << 5 | (rb & 31));
}

uint16_t pin_premul565(uint16_t d, uint16_t v, int al, uint32_t ik, uint32_t a)
{
    uint32_t t5 = kPinTops.c5[al], t6 = kPinTops.c6[al];
    uint32_t vr = std::min<uint32_t>(v >> 11, t5), vg = std::min<uint32_t>(v >> 5 & 63, t6),
             vb = std::min<uint32_t>(v & 31, t5);
    uint32_t rb = (pin_spread16(d) * ik + (vr << 16 | vb) * a + 0x00800080) >> 8 & 0x003F003F;
    uint32_t g = std::min<uint32_t>(((uint32_t)(d >> 5 & 63) * ik + vg * a + 128) >> 8, 63);
    uint32_t ov = rb & 0x00200020;
    rb = (rb | (ov - (ov >> 5))) & 0x001F001F;
    return (uint16_t)((rb >> 5 & 0xF800) | g << 5 | (rb & 31));
}

[[gnu::noinline]] uint16_t pin_mpm_edge(uint16_t u, uint16_t o, uint16_t v, int m, int mix_a, uint32_t ik, int a)
{
    return pin_premul565(pin_mix565(u, o, mix_a), v, m, ik, (uint32_t)a);
}

void pin_mpm_lambda(const S16& under, const S16& over, int mix_a, const S16& layer, const uint8_t* alpha,
                    const S16& dst, fx scale, int cx, int cy, int a)
{
    int64_t inv = ((int64_t)kOne << kFxBits) / scale;
    auto unscale = [&](int t, int c) { return c + (int)(((int64_t)(t - c) * inv + kHalf) >> kFxBits); };
    std::vector<int> sxv((size_t)dst.w);
    int x0 = dst.w, x1 = dst.w;
    for (int x = 0; x < dst.w; x++) {
        int sx = unscale(x, cx);
        sxv[(size_t)x] = sx >= 0 && sx < layer.w ? sx : -1;
        if (sxv[(size_t)x] >= 0) {
            x0 = std::min(x0, x);
            x1 = x + 1;
        }
    }
    const int* src_x = sxv.data();
    uint32_t ik[256];
    for (int al = 0; al < 256; al++)
        ik[al] = 256 - (uint32_t)((al + 1) * a >> 8);
    int mk = alpha5(mix_a), v5 = a >= 256 ? 32 : alpha5(a), o5 = (mix_a * (256 - a) + 1024) >> 11,
        u5 = 32 - v5 - o5;
    if (u5 < 0) {
        o5 += u5;
        u5 = 0;
    }
    uint32_t wu = (uint32_t)u5, wo = (uint32_t)o5, wv = (uint32_t)v5;
    auto sp = [mk](uint16_t u, uint16_t o) { return lerp565(u, o, mk); };
    auto full = [wu, wo, wv](uint16_t u, uint16_t o, uint16_t v) {
        return fold565((spread565(u) * wu + spread565(o) * wo + spread565(v) * wv + 0x02008010) >> 5 & 0x07E0F81F);
    };
    for (int y = 0; y < dst.h; y++) {
        const uint16_t* u = under.row(y);
        const uint16_t* o = over.row(y);
        uint16_t* d = dst.row(y);
        int sy = unscale(y, cy);
        if (sy < 0 || sy >= layer.h) {
            pair_span(d, 0, dst.w, [&](int x) { return sp(u[x], o[x]); });
            continue;
        }
        const uint16_t* l = layer.row(sy);
        const uint8_t* m = alpha + layer.index(0, sy);
        auto one = [&](int x) -> uint16_t {
            int sc = src_x[x], mm = m[sc];
            return mm >= 255 ? full(u[x], o[x], l[sc])
                   : mm      ? pin_mpm_edge(u[x], o[x], l[sc], mm, mix_a, ik[mm], a)
                             : sp(u[x], o[x]);
        };
        pair_span(d, 0, x0, [&](int x) { return sp(u[x], o[x]); });
        int e0 = std::min(x0 + (int)((uintptr_t)(d + x0) >> 1 & 1), x1), e1 = e0 + ((x1 - e0) & ~1);
        for (int x = x0; x < e0; x++)
            d[x] = one(x);
        for (int x = e0; x < e1; x += 2) {
            int c0 = src_x[x], c1 = src_x[x + 1], m0 = m[c0], m1 = m[c1];
            uint32_t q0, q1;
            if ((m0 & m1) == 255) {
                q0 = full(u[x], o[x], l[c0]);
                q1 = full(u[x + 1], o[x + 1], l[c1]);
            } else if ((m0 | m1) == 0) {
                q0 = sp(u[x], o[x]);
                q1 = sp(u[x + 1], o[x + 1]);
            } else {
                q0 = one(x);
                q1 = one(x + 1);
            }
            *(PixPair*)(d + x) = q0 | q1 << 16;
        }
        for (int x = e1; x < x1; x++)
            d[x] = one(x);
        pair_span(d, x1, dst.w, [&](int x) { return sp(u[x], o[x]); });
    }
}

int pin_row_span(int w, int lw, fx step)
{
    if (step < 0)
        return 0;
    if (step == 0)
        return w;
    int64_t lim = ((int64_t)lw << kFxBits) - kHalf;
    return (int)std::clamp<int64_t>((lim + step - 1) / step, 0, w);
}

void pin_swivel_lambda(const S16& page, const S16& layer, const uint8_t* mask, const S16& dst, const SwivelCol* cols,
                       uint32_t bg, int base_a, int a)
{
    uint16_t g = pack565(bg);
    int comb = 256 - ((256 - base_a) * (256 - a) >> 8);
    auto run = [&](auto dim_comb, auto dim_base, auto over) {
        for (int y = 0; y < dst.h; y++) {
            const uint16_t* s = page.row(y);
            uint16_t* d = dst.row(y);
            const SwivelCol& k = cols[y];
            int n = k.src >= 0 && a > 0 ? pin_row_span(dst.w, layer.w, k.w) : 0;
            const uint16_t* l = n ? layer.row(k.src) : nullptr;
            const uint8_t* m = n && mask ? mask + layer.index(0, k.src) : nullptr;
            int32_t acc = kHalf, step = k.w;
            auto tap = [&](int x) -> uint16_t {
                int sx = acc >> kFxBits;
                acc += step;
                uint16_t v = l[sx];
                bool ground = m ? !m[sx] : v == g;
                return ground ? dim_comb(s[x]) : over(s[x], v);
            };
            pair_span(d, 0, n, tap);
            pair_span(d, n, dst.w, [&](int x) { return dim_base(s[x]); });
        }
    };
    int kc = alpha5(comb), kb = alpha5(base_a), kv = alpha5(a);
    run([&](uint16_t p) { return lerp565(p, g, kc); }, [&](uint16_t p) { return lerp565(p, g, kb); },
        [&](uint16_t p, uint16_t v) { return lerp565(lerp565(p, g, kb), v, kv); });
}

void pin_scrim_shifted_lambda(const S16& page, const S16& layer, const S16& dst, uint32_t color, int scrim_a, Rect p,
                              int dy, int a)
{
    uint16_t v = pack565(color);
    int sa = alpha5(std::clamp(scrim_a, 0, 256)), la = alpha5(std::clamp(a, 0, 256));
    Rect q = p.intersect(dst.rect());
    int y0 = q.empty() || a <= 0 ? 0 : std::max(q.y0 + dy, 0);
    int y1 = q.empty() || a <= 0 ? 0 : std::min(q.y1 + dy, dst.h);
    auto run = [&](auto px) {
        for (int y = 0; y < dst.h; y++) {
            const uint16_t* s = page.row(y);
            uint16_t* d = dst.row(y);
            int x0 = y >= y0 && y < y1 ? q.x0 : dst.w, x1 = x0 < dst.w ? q.x1 : dst.w;
            for (int x = 0; x < x0; x++)
                d[x] = px(s[x], v, sa);
            if (x0 < dst.w) {
                const uint16_t* l = layer.row(y - dy);
                for (int x = x0; x < x1; x++)
                    d[x] = px(px(s[x], v, sa), l[x], la);
                for (int x = x1; x < dst.w; x++)
                    d[x] = px(s[x], v, sa);
            }
        }
    };
    run([](uint16_t d, uint16_t s, int k) { return lerp565(d, s, k); });
}

void pin_warp_lambda(const S16& src, const S16& dst, const WarpRow* rows, uint32_t bg, int a)
{
    struct Col {
        const uint16_t* p;
        uint32_t acc, step;
        int n;
    };
    int w = dst.w, h = dst.h;
    uint16_t g = pack565(bg);
    std::vector<Col> cols(w);
    for (int x = 0; x < w; x++) {
        const WarpRow& r = rows[w - 1 - x];
        Col& k = cols[x];
        k.acc = 0;
        k.step = (uint32_t)r.step;
        int64_t hh = h;
        k.n = r.src < 0 || a <= 0
                  ? 0
                  : (r.step <= kOne ? h : (int)std::min<int64_t>(hh, ((hh << kFxBits) + r.step - 1) / r.step));
        k.p = k.n ? src.px + (w - 1 - r.src) : nullptr;
    }
    size_t stride = src.stride;
    auto run = [&](auto px) {
        for (int y = 0; y < h; y++) {
            uint16_t* d = dst.row(y);
            for (int x = 0; x < w; x++) {
                Col& k = cols[x];
                if (y >= k.n) {
                    d[x] = g;
                    continue;
                }
                uint16_t v = k.p[(k.acc >> kFxBits) * stride];
                k.acc += k.step;
                d[x] = px(v);
            }
        }
    };
    if (a >= 256)
        run([](uint16_t v) { return v; });
    else {
        int k5 = alpha5(a);
        run([&](uint16_t v) { return lerp565(g, v, k5); });
    }
}

struct PinCols {
    std::vector<int> src;
    int x0, x1;
    int64_t inv;
};

PinCols pin_cols(int w, int lw, fx scale, int cx, bool on)
{
    PinCols c{std::vector<int>((size_t)w), w, w, on ? ((int64_t)kOne << kFxBits) / scale : kOne};
    if (!on)
        return c;
    for (int x = 0; x < w; x++) {
        int sx = cx + (int)(((int64_t)(x - cx) * c.inv + kHalf) >> kFxBits);
        c.src[(size_t)x] = sx >= 0 && sx < lw ? sx : -1;
        if (c.src[(size_t)x] >= 0) {
            c.x0 = std::min(c.x0, x);
            c.x1 = x + 1;
        }
    }
    return c;
}

void pin_mix_scaled_lambda(const S16& page, const S16& q, const S16& dst, int a, fx scale, int cx, int cy, bool motion)
{
    a = std::clamp(a, 0, 256);
    bool on = a > 0 && scale > 0;
    PinCols c = pin_cols(dst.w, q.w, scale, cx, on);
    const int* src_x = c.src.data();
    int x0 = c.x0, x1 = c.x1;
    auto run = [&](auto px) {
        for (int y = 0; y < dst.h; y++) {
            const uint16_t* s = page.row(y);
            uint16_t* d = dst.row(y);
            int sy = on ? cy + (int)(((int64_t)(y - cy) * c.inv + kHalf) >> kFxBits) : -1;
            if (sy < 0 || sy >= q.h) {
                if (s != d)
                    copy_px(d, s, dst.w);
                continue;
            }
            const uint16_t* l = q.row(sy);
            if (s != d) {
                copy_px(d, s, x0);
                copy_px(d + x1, s + x1, dst.w - x1);
            }
            pair_span(d, x0, x1, [&](int x) { return px(s[x], l[src_x[x]]); });
        }
    };
    if (a >= 256)
        run([](uint16_t, uint16_t v) { return v; });
    else if (motion)
        run([k = alpha5(a)](uint16_t p, uint16_t v) { return lerp565(p, v, k); });
    else
        run([a](uint16_t p, uint16_t v) { return pin_mix565(p, v, a); });
}

void pin_premul_lambda(const S16* under, const S16* over, int mix_a, const S16& layer, const uint8_t* alpha,
                       const S16& dst, fx scale, int cx, int cy, int a, bool motion)
{
    a = std::clamp(a, 0, 256);
    bool premul_on = a > 0 && scale > 0;
    PinCols c = pin_cols(dst.w, layer.w, scale, cx, premul_on);
    const int* src_x = c.src.data();
    int x0 = c.x0, x1 = c.x1;
    uint32_t ik[256];
    for (int al = 0; al < 256; al++)
        ik[al] = 256 - (uint32_t)((al + 1) * a >> 8);
    auto run = [&](auto mx) {
        for (int y = 0; y < dst.h; y++) {
            uint16_t* row = dst.row(y);
            const uint16_t* u = under ? under->row(y) : nullptr;
            const uint16_t* o = under ? over->row(y) : nullptr;
            int sy = premul_on ? cy + (int)(((int64_t)(y - cy) * c.inv + kHalf) >> kFxBits) : -1;
            bool on = sy >= 0 && sy < layer.h;
            int l0 = on ? x0 : dst.w, l1 = on ? x1 : dst.w;
            if (u) {
                for (int x = 0; x < l0; x++)
                    row[x] = mx(u[x], o[x]);
                for (int x = l1; x < dst.w; x++)
                    row[x] = mx(u[x], o[x]);
            }
            if (!on)
                continue;
            const uint16_t* s = layer.row(sy);
            const uint8_t* al = alpha + layer.index(0, sy);
            for (int x = x0; x < x1; x++) {
                uint16_t p = u ? mx(u[x], o[x]) : row[x];
                int sc = src_x[x], m = al[sc];
                if (m >= 255)
                    row[x] = pin_mix565(p, s[sc], a);
                else
                    row[x] = m ? pin_premul565(p, s[sc], m, ik[m], (uint32_t)a) : p;
            }
        }
    };
    if (mix_a <= 0)
        run([](uint16_t u, uint16_t) { return u; });
    else if (mix_a >= 256)
        run([](uint16_t, uint16_t o) { return o; });
    else if (motion)
        run([mk = alpha5(mix_a)](uint16_t u, uint16_t o) { return lerp565(u, o, mk); });
    else
        run([mix_a](uint16_t u, uint16_t o) { return pin_mix565(u, o, mix_a); });
}

void x2_forms()
{
    printf("x2: base (pinned one pixel loops) against the library (scrim and swivel two pixel stores, NP backdrop "
           "alpha 255 fast path); eq = equal to base; err against pack(<X888, Rows>)\n");
    In16 in;
    Ref ref;
    S16 a = in.a.surface(), b = in.b.surface(), kl = in.kl.surface(), pl = in.pl.surface(), o = in.out.surface();
    S8 a8 = in.a8.surface(), b8 = in.b8.surface(), k8 = in.k8.surface(), p8 = in.p8.surface();
    const uint8_t* mask = in.mask.data();
    const uint8_t* alpha = in.alpha.data();
    uint32_t bg = tok::color_bg;
    int sheet = alpha256(tok::motion_sheetScrim);
    int persp = px(tok::motion_perspective);
    std::vector<uint16_t> want((size_t)kPx);
    S16 w{want.data()};
    auto pair = [&](const char* name, const std::function<void(const S16&)>& base,
                    const std::function<void(const S16&)>& lib, const std::function<void(const S8&)>& ref8) {
        char nm[96];
        snprintf(nm, sizeof nm, "%s base", name);
        bench(nm, kPx, [&] { base(o); });
        snprintf(nm, sizeof nm, "%s lib", name);
        bench(nm, kPx, [&] { lib(o); });
        ref.check(nm, lib, ref8);
        copy_px(want.data(), in.c.pix.data(), kPx);
        copy_px(in.out.pix.data(), in.c.pix.data(), kPx);
        base(w);
        lib(o);
        printf("%s lib eq %s\n", name, want == in.out.pix ? "yes" : "NO");
    };
    pair("scrim sheet motion", [&](const S16& d) { base_scrim5(a, d, bg, sheet); },
         [&](const S16& d) { scrim(a, d, bg, sheet, true); }, [&](const S8& d) { scrim(a8, d, bg, sheet); });
    {
        int ph = kPortraitH / 2, top = kPortraitH - ph, dy = ph / 4;
        Rect panel{0, top, kPortraitW, kPortraitH};
        pair("t12 scrim_shifted motion",
             [&](const S16& d) { pin_scrim_shifted_lambda(a, b, d, bg, sheet, panel, dy, 200); },
             [&](const S16& d) { scrim_shifted(a, b, d, bg, sheet, panel, dy, 200, true); },
             [&](const S8& d) { scrim_shifted(a8, b8, d, bg, sheet, panel, dy, 200); });
        std::vector<WarpRow> rows(kPortraitW);
        for (int ang : {30, 60})
            for (int al : {256, 128}) {
                turnstile_rows(fx_int(ang), 0, px(tok::motion_perspective), rows.data());
                char wn[64];
                snprintf(wn, sizeof wn, "warp %d deg a %d motion", ang, al);
                pair(wn, [&](const S16& d) { pin_warp_lambda(a, d, rows.data(), bg, al); },
                     [&](const S16& d) { warp(a, d, rows.data(), bg, al, true); },
                     [&](const S8& d) { warp(a8, d, rows.data(), bg, al); });
            }
    }
    std::vector<SwivelCol> cols(kPortraitH);
    for (int ang : {30, 10}) {
        swivel_cols(-fx_int(ang), px(tok::motion_swivelHingeY), persp, cols.data());
        char nm[64];
        snprintf(nm, sizeof nm, "swivel %d deg lambda pairs (c971d85)", ang);
        bench(nm, kPx, [&] { pin_swivel_lambda(a, kl, mask, o, cols.data(), 0x000000, 128, 200); });
        snprintf(nm, sizeof nm, "swivel %d deg base 128 a 200 motion", ang);
        pair(nm, [&](const S16& d) { base_swivel5(a, kl, mask, d, cols.data(), 0x000000, 128, 200); },
             [&](const S16& d) { swivel(a, kl, mask, d, cols.data(), 0x000000, 128, 200, true); },
             [&](const S8& d) { swivel(a8, k8, d, cols.data(), 0x000000, 128, 200); });
    }
    int cx = fx_round(kPortraitW * tok::motion_nowPlayingOriginX);
    int cy = fx_round(kPortraitH * tok::motion_nowPlayingOriginY);
    std::vector<uint8_t> alr((size_t)kPx);
    B16 plrb;
    for (size_t i = 0; i < alr.size(); i++) {
        int al = in.mask[i] ? 255 : 0;
        if (rnd() % 20 == 0)
            al = 1 + (int)(rnd() % 254);
        alr[i] = (uint8_t)al;
        uint32_t v = 0;
        for (int sh : {16, 8, 0})
            v |= (rnd() % (uint32_t)(al + 1)) << sh;
        plrb.pix[i] = pack565(v);
    }
    B8 p8rb;
    to8(plrb, p8rb);
    S16 plr = plrb.surface();
    S8 p8r = p8rb.surface();
    for (fx sc : {(fx)58982, (fx)62259}) {
        int pc = (int)(((int64_t)sc * 100 + kHalf) >> kFxBits);
        for (int real : {0, 1})
            for (int ma : {128, 101}) {
                const S16& lay = real ? plr : pl;
                const S8& lay8 = real ? p8r : p8;
                const uint8_t* al = real ? alr.data() : alpha;
                int la = ma == 101 ? 151 : 200;
                char nm[80];
                snprintf(nm, sizeof nm, "np backdrop 0.%02d mix %d a %d alpha %s motion", pc, ma, la,
                         real ? "0/255 edges 1/20" : "random");
                {
                    char ln[96];
                    snprintf(ln, sizeof ln, "%s lambda (8a2ffbc)", nm);
                    bench(ln, kPx, [&] { pin_mpm_lambda(a, b, ma, lay, al, o, sc, cx, cy, la); });
                }
                pair(nm, [&](const S16& d) { base_mix_premul5(a, b, ma, lay, al, d, sc, cx, cy, la); },
                     [&](const S16& d) { mix_scaled_premul(a, b, ma, lay, al, d, sc, cx, cy, la, true); },
                     [&](const S8& d) { mix_scaled_premul(a8, b8, ma, lay8, al, d, sc, cx, cy, la); });
            }
    }
    B16 qb;
    B8 qb8;
    bench("np precompose once (copy + premul a 256, real like alpha)", kPx, [&] {
        copy_px(qb.pix.data(), in.a.pix.data(), kPx);
        blend_scaled_premul(plr, alr.data(), qb.surface(), kOne, 0, 0, 256);
    });
    std::vector<uint16_t> qwant = qb.pix;
    bench("np precompose_premul (real like alpha)", kPx,
          [&] { precompose_premul(a, plr, alr.data(), qb.surface(), kScreen); });
    printf("np precompose_premul equal to copy + premul %s\n", qwant == qb.pix ? "yes" : "NO");
    bench("np precompose_premul 80 row band", kPx,
          [&] { precompose_premul(a, plr, alr.data(), qb.surface(), Rect{0, 0, kPortraitW, 80}); });
    to8(qb, qb8);
    S16 q = qb.surface();
    S8 q8 = qb8.surface();
    for (fx sc : {(fx)58982, (fx)62259})
        for (int wa : {200, 101}) {
            int pc = (int)(((int64_t)sc * 100 + kHalf) >> kFxBits);
            char nm[80];
            snprintf(nm, sizeof nm, "np precomposed frame 0.%02d w %d motion", pc, wa);
            pair(nm, [&](const S16& d) { pin_mix_scaled_lambda(b, q, d, wa, sc, cx, cy, true); },
                 [&](const S16& d) { mix_scaled(b, q, d, wa, sc, cx, cy, true); },
                 [&](const S8& d) { mix_scaled(b8, q8, d, wa, sc, cx, cy); });
            snprintf(nm, sizeof nm, "np precomposed frame 0.%02d w %d settled", pc, wa);
            pair(nm, [&](const S16& d) { pin_mix_scaled_lambda(b, q, d, wa, sc, cx, cy, false); },
                 [&](const S16& d) { mix_scaled(b, q, d, wa, sc, cx, cy); },
                 [&](const S8& d) { mix_scaled(b8, q8, d, wa, sc, cx, cy); });
        }
    {
        fx sc = 58982;
        pair("premul_impl blend_scaled_premul 0.90 a 200",
             [&](const S16& d) { pin_premul_lambda(nullptr, nullptr, 0, plr, alr.data(), d, sc, cx, cy, 200, false); },
             [&](const S16& d) { blend_scaled_premul(plr, alr.data(), d, sc, cx, cy, 200); },
             [&](const S8& d) { blend_scaled_premul(p8r, alr.data(), d, sc, cx, cy, 200); });
        pair("premul_impl blend_scaled_premul 1.00 a 256",
             [&](const S16& d) { pin_premul_lambda(nullptr, nullptr, 0, plr, alr.data(), d, kOne, 0, 0, 256, false); },
             [&](const S16& d) { blend_scaled_premul(plr, alr.data(), d, kOne, 0, 0, 256); },
             [&](const S8& d) { blend_scaled_premul(p8r, alr.data(), d, kOne, 0, 0, 256); });
        for (int ma : {0, 128, 256}) {
            char nm[80];
            snprintf(nm, sizeof nm, "premul_impl mix_scaled_premul 0.90 mix %d a 200 settled", ma);
            pair(nm, [&](const S16& d) { pin_premul_lambda(&a, &b, ma, plr, alr.data(), d, sc, cx, cy, 200, false); },
                 [&](const S16& d) { mix_scaled_premul(a, b, ma, plr, alr.data(), d, sc, cx, cy, 200); },
                 [&](const S8& d) { mix_scaled_premul(a8, b8, ma, p8r, alr.data(), d, sc, cx, cy, 200); });
        }
    }
}

void np_fb()
{
    printf("npfb: scrim_scaled motion into RAM and into the hidden fb page (funeOS stopped), lib (two pixel stores) "
           "against the one pixel p5 loop\n");
    In16 in;
    S16 a = in.a.surface(), kl = in.kl.surface(), o = in.out.surface();
    std::vector<uint8_t> full(in.mask.size(), 255);
    B16 kf;
    kf.pix = in.c.pix;
    for (uint16_t& p : kf.pix)
        if (p == 0)
            p = 0x0841;
    S16 klf = kf.surface();
    int cx = fx_round(kPortraitW * tok::motion_nowPlayingOriginX);
    int cy = fx_round(kPortraitH * tok::motion_nowPlayingOriginY);
    Fb f;
#ifdef __mips__
    bool fb = f.open16();
#else
    bool fb = false;
#endif
    S16 pg = fb ? f.surface(f.hidden) : o;
    char nm[96];
    for (fx sc : {(fx)58982, (fx)62259})
        for (bool dense : {false, true}) {
            const S16& lay = dense ? klf : kl;
            const uint8_t* mk = dense ? full.data() : in.mask.data();
            int pc = (int)(((int64_t)sc * 100 + kHalf) >> kFxBits);
            const char* tag = dense ? "full" : "3/4";
            for (int into = 0; into < (fb ? 2 : 1); into++) {
                const S16& d = into ? pg : o;
                const char* where = into ? "page" : "ram";
                snprintf(nm, sizeof nm, "npfb lib 0.%02d mask %s into %s", pc, tag, where);
                bench(nm, kPx, [&] { scrim_scaled(a, lay, mk, d, 0x000000, 101, sc, cx, cy, 0x000000, 151, true); });
                snprintf(nm, sizeof nm, "npfb p5 one pixel 0.%02d mask %s into %s", pc, tag, where);
                bench(nm, kPx, [&] { v_np<NpP5>(a, lay, mk, d, 0x000000, 101, sc, cx, cy, 151); });
                snprintf(nm, sizeof nm, "npfb p5x2 bench 0.%02d mask %s into %s", pc, tag, where);
                bench(nm, kPx, [&] { v_np2<NpP5>(a, lay, mk, d, 0x000000, 101, sc, cx, cy, 151); });
            }
        }
    bench("npfb copy_px ram to ram", kPx, [&] { copy_px(o.px, a.px, kPx); });
    if (fb) {
        bench("npfb copy_px ram to page", kPx, [&] { copy_px(pg.px, a.px, kPx); });
        bench("npfb fill_px page", kPx, [&] { fill_px(pg.px, (uint16_t)0x1234, kPx); });
        bench("npfb 16 bit store loop into page", kPx, [&] {
            volatile uint16_t* d = pg.px;
            for (int i = 0; i < kPx; i++)
                d[i] = (uint16_t)i;
        });
        bench("npfb 32 bit store loop into page", kPx, [&] {
            volatile uint32_t* d = (volatile uint32_t*)pg.px;
            for (int i = 0; i < kPx / 2; i++)
                d[i] = (uint32_t)i;
        });
    }
}

template <class T> T* page_alloc(size_t n)
{
    void* p = mmap(nullptr, (n * sizeof(T) + 4095) & ~(size_t)4095, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS,
                   -1, 0);
    return p == MAP_FAILED ? nullptr : (T*)p;
}

void np_align()
{
    printf("npalign: scrim_scaled motion with page, layer, mask and dst each in its own page aligned mapping (as the "
           "app's layer buffers) against the same data in heap buffers\\n");
    In16 in;
    std::vector<uint8_t> full(in.mask.size(), 255);
    B16 kf;
    kf.pix = in.c.pix;
    for (uint16_t& p : kf.pix)
        if (p == 0)
            p = 0x0841;
    uint16_t* pa = page_alloc<uint16_t>((size_t)kPx);
    uint16_t* la = page_alloc<uint16_t>((size_t)kPx);
    uint16_t* da = page_alloc<uint16_t>((size_t)kPx);
    uint8_t* ma = page_alloc<uint8_t>((size_t)kPx);
    if (!pa || !la || !da || !ma) {
        printf("npalign: mmap failed\\n");
        return;
    }
    printf("npalign: page %p layer %p dst %p mask %p\\n", (void*)pa, (void*)la, (void*)da, (void*)ma);
    int cx = fx_round(kPortraitW * tok::motion_nowPlayingOriginX);
    int cy = fx_round(kPortraitH * tok::motion_nowPlayingOriginY);
    S16 ah{pa}, lh{la}, dh{da};
    char nm[96];
    for (bool dense : {false, true}) {
        B16& lsrc = dense ? kf : in.kl;
        const uint8_t* msrc = dense ? full.data() : in.mask.data();
        memcpy(pa, in.a.pix.data(), (size_t)kPx * 2);
        memcpy(la, lsrc.pix.data(), (size_t)kPx * 2);
        memcpy(ma, msrc, (size_t)kPx);
        S16 lay = lsrc.surface();
        const char* tag = dense ? "full" : "3/4";
        for (fx sc : {(fx)58982, (fx)62259}) {
            int pc = (int)(((int64_t)sc * 100 + kHalf) >> kFxBits);
            snprintf(nm, sizeof nm, "npalign lib 0.%02d mask %s heap", pc, tag);
            bench(nm, kPx, [&] {
                scrim_scaled(in.a.surface(), lay, msrc, in.out.surface(), 0x000000, 101, sc, cx, cy, 0x000000, 151,
                             true);
            });
            snprintf(nm, sizeof nm, "npalign lib 0.%02d mask %s aligned", pc, tag);
            bench(nm, kPx, [&] { scrim_scaled(ah, lh, ma, dh, 0x000000, 101, sc, cx, cy, 0x000000, 151, true); });
            snprintf(nm, sizeof nm, "npalign p5 one pixel 0.%02d mask %s aligned", pc, tag);
            bench(nm, kPx, [&] { v_np<NpP5>(ah, lh, ma, dh, 0x000000, 101, sc, cx, cy, 151); });
        }
    }
}

bool load_raw(const std::string& path, void* out, size_t n)
{
    FILE* f = fopen(path.c_str(), "rb");
    if (!f)
        return false;
    size_t got = fread(out, 1, n, f);
    fclose(f);
    return got == n;
}

int info_int(const std::string& path, const char* key, int def)
{
    FILE* f = fopen(path.c_str(), "r");
    if (!f)
        return def;
    char line[128];
    int v = def;
    size_t k = strlen(key);
    while (fgets(line, sizeof line, f))
        if (!strncmp(line, key, k) && line[k] == '=')
            v = atoi(line + k + 1);
    fclose(f);
    return v;
}

void np_real(const char* dir)
{
    std::string d = dir;
    B16 page, layer, bd, o, want;
    std::vector<uint8_t> mask((size_t)kPx), alpha((size_t)kPx);
    size_t bytes = (size_t)kPx * 2;
    if (!load_raw(d + "/page.raw", page.pix.data(), bytes) || !load_raw(d + "/layer.raw", layer.pix.data(), bytes)) {
        printf("npreal: %s: no page.raw or layer.raw\n", dir);
        return;
    }
    bool has_mask = load_raw(d + "/layer.mask", mask.data(), mask.size());
    bool has_alpha = load_raw(d + "/alpha.raw", alpha.data(), alpha.size());
    bool has_bd = load_raw(d + "/backdrop.raw", bd.pix.data(), bytes);
    int cx = info_int(d + "/info.txt", "cx", kPortraitW * 2 / 5), cy = info_int(d + "/info.txt", "cy", kPortraitH / 2);
    std::vector<uint8_t> hard = mask;
    for (uint8_t& v : hard)
        v = v ? 255 : 0;
    size_t n0 = 0, n255 = 0, part = 0;
    for (uint8_t v : has_bd && has_alpha ? alpha : mask)
        (v == 0 ? n0 : v == 255 ? n255 : part)++;
    printf("npreal %s: mask %d alpha %d backdrop %d cx %d cy %d, %s 0 %zu 255 %zu partial %zu\n", dir, has_mask,
           has_alpha, has_bd, cx, cy, has_bd ? "alpha" : "mask", n0, n255, part);
    S16 ps = page.surface(), ls = layer.surface(), bs = bd.surface(), os = o.surface(), ws = want.surface();
    Fb f;
#ifdef __mips__
    bool fb = f.open16();
#else
    bool fb = false;
#endif
    S16 pg = fb ? f.surface(f.hidden) : os;
    struct Pt {
        fx scale;
        int sa, la;
    };
    const Pt pts[] = {{58982, 40, 8},    {59600, 128, 40},  {60900, 230, 110}, {62900, 250, 190},
                      {64900, 255, 245}, {64900, 256, 223}, {60900, 0, 120}};
    char nm[128];
    for (const Pt& p : pts)
        for (int into = 0; into < (fb ? 2 : 1); into++) {
            const S16& dst = into ? pg : os;
            const char* where = into ? "page" : "ram";
            int pc = (int)(((int64_t)p.scale * 1000 + kHalf) >> kFxBits);
            if (!has_bd && has_mask) {
                snprintf(nm, sizeof nm, "npreal lib scale %d s %d a %d into %s", pc, p.sa, p.la, where);
                bench(nm, kPx, [&] {
                    scrim_scaled(ps, ls, mask.data(), dst, tok::color_bg, p.sa, p.scale, cx, cy, tok::color_bg, p.la,
                                 true);
                });
                snprintf(nm, sizeof nm, "npreal lib edges as 255 scale %d s %d a %d into %s", pc, p.sa, p.la, where);
                bench(nm, kPx, [&] {
                    scrim_scaled(ps, ls, hard.data(), dst, tok::color_bg, p.sa, p.scale, cx, cy, tok::color_bg, p.la,
                                 true);
                });
                snprintf(nm, sizeof nm, "npreal p5 spans scale %d s %d a %d into %s", pc, p.sa, p.la, where);
                bench(nm, kPx,
                      [&] { v_npspan(ps, ls, mask.data(), dst, tok::color_bg, p.sa, p.scale, cx, cy, p.la); });
                snprintf(nm, sizeof nm, "npreal p5x2 scale %d s %d a %d into %s", pc, p.sa, p.la, where);
                bench(nm, kPx,
                      [&] { v_np2<NpP5>(ps, ls, mask.data(), dst, tok::color_bg, p.sa, p.scale, cx, cy, p.la); });
                snprintf(nm, sizeof nm, "npreal p5 one pixel scale %d s %d a %d into %s", pc, p.sa, p.la, where);
                bench(nm, kPx,
                      [&] { v_np<NpP5>(ps, ls, mask.data(), dst, tok::color_bg, p.sa, p.scale, cx, cy, p.la); });
            }
            if (!has_bd && has_mask && !into) {
                v_npspan(ps, ls, mask.data(), ws, tok::color_bg, p.sa, p.scale, cx, cy, p.la);
                v_np<NpP5>(ps, ls, mask.data(), os, tok::color_bg, p.sa, p.scale, cx, cy, p.la);
                printf("npreal p5 spans equal to p5 one pixel %s\n", want.pix == o.pix ? "yes" : "NO");
                scrim_scaled(ps, ls, mask.data(), os, tok::color_bg, p.sa, p.scale, cx, cy, tok::color_bg, p.la, true);
                printf("npreal lib equal to p5 spans %s\n", want.pix == o.pix ? "yes (no edge pixels differ)"
                                                                                  : "no (edge pixels take scrim_edge)");
            }
            if (has_bd && has_alpha) {
                snprintf(nm, sizeof nm, "npreal backdrop lib scale %d s %d a %d into %s", pc, p.sa, p.la, where);
                bench(nm, kPx, [&] {
                    mix_scaled_premul(bs, ps, 256 - p.sa, ls, alpha.data(), dst, p.scale, cx, cy, p.la, true);
                });
                snprintf(nm, sizeof nm, "npreal backdrop base scale %d s %d a %d into %s", pc, p.sa, p.la, where);
                bench(nm, kPx,
                      [&] { base_mix_premul5(bs, ps, 256 - p.sa, ls, alpha.data(), dst, p.scale, cx, cy, p.la); });
                precompose_premul(bs, ls, alpha.data(), ws, kScreen);
                snprintf(nm, sizeof nm, "npreal precomposed frame scale %d s %d into %s", pc, p.sa, where);
                bench(nm, kPx, [&] { mix_scaled(ps, ws, dst, p.sa, p.scale, cx, cy, true); });
            }
        }
    if (has_bd && has_alpha)
        bench("npreal precompose_premul", kPx, [&] { precompose_premul(bs, ls, alpha.data(), ws, kScreen); });
}

struct Lane2 {
    uint32_t ia, kr, kg, kb;

    Lane2(uint16_t v, int a)
        : ia(256u - (uint32_t)a), kr(((uint32_t)(v >> 11) * (uint32_t)a + 128) * 0x10001u),
          kg(((uint32_t)(v >> 5 & 63) * (uint32_t)a + 128) * 0x10001u),
          kb(((uint32_t)(v & 31) * (uint32_t)a + 128) * 0x10001u)
    {
    }
    uint32_t operator()(uint32_t w) const
    {
        uint32_t b = ((w & 0x001F001Fu) * ia + kb) >> 8 & 0x001F001Fu;
        uint32_t g = ((w >> 5 & 0x003F003Fu) * ia + kg) >> 8 & 0x003F003Fu;
        uint32_t r = ((w >> 11 & 0x001F001Fu) * ia + kr) >> 8 & 0x001F001Fu;
        return b | g << 5 | r << 11;
    }
};

struct Lerp5w {
    uint16_t v;
    int k;

    uint32_t operator()(uint32_t w) const
    {
        return lerp565((uint16_t)w, v, k) | (uint32_t)lerp565((uint16_t)(w >> 16), v, k) << 16;
    }
};

template <bool Memo, class Op> struct Span {
    Op op;
    uint32_t lw = 0, lr;

    explicit Span(Op o) : op(o), lr(o(0)) {}
    void run(uint16_t* d, const uint16_t* s, int n)
    {
        if (n <= 0)
            return;
        int i = 0;
        if (((uintptr_t)d ^ (uintptr_t)s) & 2) {
            for (; i < n; i++)
                d[i] = (uint16_t)op(s[i]);
            return;
        }
        if ((uintptr_t)d & 2) {
            d[0] = (uint16_t)op(s[0]);
            i = 1;
        }
        for (; i + 1 < n; i += 2) {
            uint32_t w = *(const Pair*)(s + i);
            if constexpr (Memo) {
                if (w != lw) {
                    lw = w;
                    lr = op(w);
                }
                *(Pair*)(d + i) = lr;
            } else {
                *(Pair*)(d + i) = op(w);
            }
        }
        if (i < n)
            d[i] = (uint16_t)op(s[i]);
    }
};

void pd_cur(const S16& page, const S16& dst, uint16_t v, int a)
{
    for (int y = 0; y < dst.h; y++) {
        const uint16_t* s = page.row(y);
        pair_span(dst.row(y), 0, dst.w, [&](int x) { return blend565(s[x], v, a); });
    }
}

template <class Sp> void pd_scrim(const S16& page, const S16& dst, Sp sp)
{
    for (int y = 0; y < dst.h; y++)
        sp.run(dst.row(y), page.row(y), dst.w);
}

int pd_span64(int p, int a, int b) { return std::max(0, std::min(p + 64, b) - std::max(p, a)); }

void pd_fill_cur(const S16& s, Rect64 r, uint16_t v, int a)
{
    Rect o = r.outer().intersect(s.rect());
    for (int y = o.y0; y < o.y1; y++) {
        int cy = pd_span64(y * 64, r.y0, r.y1);
        uint16_t* d = s.row(y);
        for (int x = o.x0; x < o.x1; x++) {
            int c = pd_span64(x * 64, r.x0, r.x1) * cy;
            if (c <= 0)
                continue;
            int aa = a * c >> 12;
            d[x] = aa >= 256 ? v : blend565(d[x], v, aa);
        }
    }
}

template <bool Memo> void pd_fill_fast(const S16& s, Rect64 r, uint16_t v, int a)
{
    Rect o = r.outer().intersect(s.rect());
    int x0 = std::clamp((r.x0 + 63) >> 6, o.x0, o.x1), x1 = std::clamp(r.x1 >> 6, x0, o.x1);
    Span<Memo, Lane2> sp(Lane2(v, std::min(a, 255)));
    for (int y = o.y0; y < o.y1; y++) {
        int cy = pd_span64(y * 64, r.y0, r.y1);
        uint16_t* d = s.row(y);
        auto edge = [&](int x) {
            int c = pd_span64(x * 64, r.x0, r.x1) * cy;
            if (c <= 0)
                return;
            int aa = a * c >> 12;
            d[x] = aa >= 256 ? v : blend565(d[x], v, aa);
        };
        int f0 = cy == 64 ? x0 : o.x1, f1 = cy == 64 ? x1 : o.x1;
        for (int x = o.x0; x < f0; x++)
            edge(x);
        if (a >= 256)
            fill_px(d + f0, v, f1 - f0);
        else
            sp.run(d + f0, d + f0, f1 - f0);
        for (int x = f1; x < o.x1; x++)
            edge(x);
    }
}

std::vector<Rect> pd_tiles()
{
    auto col = [](int c) { return tok::edge + c * (tok::kb_keyW + tok::qpGutter); };
    auto box = [](fx x0, fx y0, fx x1, fx y1) { return Rect{px(x0), px(y0), px(x1), px(y1)}; };
    fx top = tok::qpFirstBaseline + tok::qpContentDrop, w = tok::kb_keyW, row2 = top + w + tok::qpGutter;
    std::vector<Rect> t;
    for (int c = 0; c < 4; c++)
        t.push_back(box(col(c), top, col(c) + w, top + w));
    t.push_back(box(col(0), row2, col(0) + w, row2 + w));
    t.push_back(box(col(3), row2, col(3) + w, row2 + w));
    t.push_back(box(col(1), row2, col(3) - tok::qpGutter, row2 + w));
    return t;
}

Rect64 pd_r64(Rect r) { return {r.x0 * 64, r.y0 * 64, r.x1 * 64, r.y1 * 64}; }

void pd_input(const char* tag, const B16& in, const S16* pg)
{
    uint16_t v = pack565(tok::color_black), tile = pack565(tok::color_tile);
    int a = alpha256(tok::scrim_overlay_alpha), k = alpha5(a);
    S16 ps{const_cast<uint16_t*>(in.pix.data())};
    B16 ref, o, base, mot;
    S16 rs = ref.surface(), os = o.surface(), bs = base.surface(), ms = mot.surface();
    pd_cur(ps, rs, v, a);
    scrim(ps, ms, tok::color_black, a, true);
    size_t rep = 0;
    for (int i = 2; i < kPx; i += 2)
        rep += *(const Pair*)&in.pix[(size_t)i] == *(const Pair*)&in.pix[(size_t)i - 2];
    printf("pd %s: scrim a %d color %04x, word repeats %zu of %d\n", tag, a, v, rep, kPx / 2 - 1);
    char nm[96];
    struct Form {
        const char* name;
        bool motion;
        std::function<void(const S16&)> f;
    };
    const Form forms[] = {
        {"cur", false, [&](const S16& d) { pd_cur(ps, d, v, a); }},
        {"lib", false, [&](const S16& d) { scrim(ps, d, tok::color_black, a); }},
        {"lane2", false, [&](const S16& d) { pd_scrim(ps, d, Span<false, Lane2>(Lane2(v, a))); }},
        {"lane2m", false, [&](const S16& d) { pd_scrim(ps, d, Span<true, Lane2>(Lane2(v, a))); }},
        {"lerp5", true, [&](const S16& d) { scrim(ps, d, tok::color_black, a, true); }},
        {"lerp5m", true, [&](const S16& d) { pd_scrim(ps, d, Span<true, Lerp5w>(Lerp5w{v, k})); }},
    };
    for (const Form& f : forms)
        for (int into = 0; into < (pg ? 2 : 1); into++) {
            const S16& d = into ? *pg : os;
            snprintf(nm, sizeof nm, "pd %s scrim %s into %s", tag, f.name, into ? "page" : "ram");
            bench(nm, kPx, [&] { f.f(d); });
            bool eq = !memcmp(d.px, f.motion ? mot.pix.data() : ref.pix.data(), (size_t)kPx * 2);
            printf("%s equal %s\n", nm, eq ? "yes" : "NO");
        }
    std::vector<Rect> tiles = pd_tiles();
    int area = 0;
    for (Rect r : tiles)
        area += (r.x1 - r.x0) * (r.y1 - r.y0);
    base.pix = ref.pix;
    auto restore = [&](const S16& d) {
        for (Rect r : tiles)
            for (int y = r.y0; y < r.y1; y++)
                copy_px(d.row(y) + r.x0, bs.row(y) + r.x0, r.x1 - r.x0);
    };
    struct Fill {
        const char* name;
        std::function<void(const S16&, Rect64, int)> f;
    };
    const Fill fills[] = {
        {"cur", [&](const S16& d, Rect64 r, int al) { pd_fill_cur(d, r, tile, al); }},
        {"lib", [&](const S16& d, Rect64 r, int al) { CanvasT<R565, Rows>(d).fill_aa(r, tok::color_tile, al); }},
        {"fast2", [&](const S16& d, Rect64 r, int al) { pd_fill_fast<false>(d, r, tile, al); }},
        {"fast2m", [&](const S16& d, Rect64 r, int al) { pd_fill_fast<true>(d, r, tile, al); }},
    };
    for (int into = 0; into < (pg ? 2 : 1); into++) {
        const S16& d = into ? *pg : os;
        const char* where = into ? "page" : "ram";
        copy_px(d.px, bs.px, kPx);
        snprintf(nm, sizeof nm, "pd %s tiles restore into %s", tag, where);
        int64_t r0 = bench(nm, area, [&] { restore(d); });
        for (int al : {a, 256}) {
            B16 want = base;
            for (Rect r : tiles)
                pd_fill_cur(want.surface(), pd_r64(r), tile, al);
            for (const Fill& f : fills) {
                snprintf(nm, sizeof nm, "pd %s tiles %s a %d into %s", tag, f.name, al, where);
                int64_t t = bench(nm, area, [&] {
                    restore(d);
                    for (Rect r : tiles)
                        f.f(d, pd_r64(r), al);
                });
                bool eq = !memcmp(d.px, want.pix.data(), (size_t)kPx * 2);
                printf("%s equal %s, net %.2f ms\n", nm, eq ? "yes" : "NO", (t - r0) / 1e6);
            }
        }
    }
    size_t bad = 0, cases = 0;
    std::mt19937 rng(7);
    auto pick = [&](int lo, int hi) { return std::uniform_int_distribution<int>(lo, hi)(rng); };
    for (int t = 0; t < 400; t++) {
        Rect64 r;
        if (t < (int)tiles.size() * 4) {
            Rect q = tiles[(size_t)t % tiles.size()];
            r = {q.x0 * 64 + pick(0, 200), q.y0 * 64 + pick(0, 200), q.x1 * 64 - pick(0, 200),
                 q.y1 * 64 - pick(0, 200)};
        } else {
            int x0 = pick(-300, kPortraitW * 64), y0 = pick(-300, kPortraitH * 64);
            r = {x0, y0, x0 + pick(1, 9000), y0 + pick(1, 9000)};
        }
        const int als[] = {1, 128, 205, 255, 256, 300, pick(1, 255)};
        int al = als[t % 7];
        B16 want = base;
        pd_fill_cur(want.surface(), r, tile, al);
        for (const Fill& f : fills) {
            B16 got = base;
            f.f(got.surface(), r, al);
            cases++;
            bad += got.pix != want.pix;
        }
    }
    printf("pd %s fill rects: %zu of %zu cases differ from cur\n", tag, bad, cases);
}

void pd_forms(const std::vector<std::string>& pages)
{
    printf("pd: pull down scrim and tile forms, %d px, tiles %zu\n", kPx, pd_tiles().size());
    for (Rect r : pd_tiles())
        printf("pd: tile %d,%d to %d,%d\n", r.x0, r.y0, r.x1, r.y1);
    Fb f;
#ifdef __mips__
    bool fb = f.open16();
#else
    bool fb = false;
#endif
    S16 pg = fb ? f.surface(f.hidden) : S16{};
    if (fb) {
        S16 sh = f.surface(1 - f.hidden);
        bench("pd fb page to page copy_rect 768 KB", kPx, [&] {
            for (int y = 0; y < kPortraitH; y++)
                copy_px(pg.row(y), sh.row(y), kPortraitW);
        });
    }
    B16 noise;
    noise16(noise.pix.data(), noise.pix.size());
    pd_input("noise", noise, fb ? &pg : nullptr);
    for (const std::string& p : pages) {
        B16 in;
        if (!load_raw(p, in.pix.data(), (size_t)kPx * 2)) {
            printf("pd: %s: not a %d byte raw 565 frame\n", p.c_str(), kPx * 2);
            continue;
        }
        std::string tag = p.substr(p.find_last_of('/') + 1);
        if (tag.size() > 4 && tag.compare(tag.size() - 4, 4, ".raw") == 0)
            tag.resize(tag.size() - 4);
        pd_input(tag.c_str(), in, fb ? &pg : nullptr);
    }
}

constexpr int kStripCols = 8;
bool strips_on = false;

void strip_note()
{
    if (!strips_on)
        return;
    if (!board::kFbRotated) {
        printf("strips: %s has no rotated panel memory, no strips rows\n", board::kName);
        return;
    }
    printf("strips: a row ending in strips draws the frame in %d passes of %d portrait columns, memory row 0 first, "
           "each clipped to its columns in the back buffer, copied into a %zu B scratch and turned into its memory "
           "rows of a RAM frame of %d memory rows, all in the time; the counters and flags printed after a row include "
           "its strip passes\n",
           (kMemH + kStripCols - 1) / kStripCols, kStripCols, (size_t)kStripCols * kPortraitH * sizeof(uint32_t),
           kMemH);
}

void strip_pass(const char* name, Buffer& out, const std::function<void()>& before,
                const std::function<void(Rect)>& draw)
{
    if (!strips_on || !board::kFbRotated)
        return;
    Buffer32 mem;
    std::vector<uint32_t> strip((size_t)kStripCols * kPortraitH);
    std::vector<Pix> held = out.pix;
    Surface os = out.surface();
    Surface32 ms = mem.surface();
    char n[128];
    snprintf(n, sizeof n, "%s strips", name);
    bench(n, kPx, [&] {
        if (before)
            before();
        for (int m0 = 0; m0 < kMemH; m0 += kStripCols) {
            int k = std::min(kStripCols, kMemH - m0), x0 = kMemH - m0 - k;
            draw(Rect{x0, 0, x0 + k, kPortraitH});
            for (int y = 0; y < kPortraitH; y++)
                std::copy_n(os.row(y) + x0, k, strip.data() + (size_t)y * kStripCols);
            for (int j = 0; j < k; j++)
                copy_turn(ms.mem_row(m0 + j), strip.data() + (k - 1 - j), kStripCols, kPortraitH);
        }
    });
    if (before)
        return;
    bool turned = true;
    for (int y = 0; y < kPortraitH && turned; y++)
        for (int x = 0; x < kPortraitW && turned; x++)
            turned = ms.at(x, y) == os.at(x, y);
    printf("%s: equal to the one pass %s, memory rows equal to the back buffer %s\n", n,
           out.pix == held ? "yes" : "NO", turned ? "yes" : "NO");
}

std::vector<uint8_t> zk_glyphs(int w, int h)
{
    std::vector<uint8_t> cov((size_t)w * h);
    int gw = std::max(4, h * 6 / 10), sw = std::max(1, h / 8);
    for (int j = 0; j < h; j++)
        for (int i = 0; i < w; i++) {
            int u = i % gw;
            bool body = j >= h / 6 && j <= h * 5 / 6 && u <= gw * 3 / 4;
            bool stem = u < sw || (u >= gw / 2 && u < gw / 2 + sw);
            bool bar = j >= h / 2 - sw / 2 && j < h / 2 - sw / 2 + sw;
            bool edge = u == sw || u == gw / 2 + sw;
            cov[(size_t)j * w + i] = (uint8_t)(!body ? 0 : stem || bar ? 255 : edge ? 110 : 0);
        }
    return cov;
}

void zk_text(Canvas& c, int x, int y, int w, int h, uint32_t rgb)
{
    std::vector<uint8_t> cov = zk_glyphs(w, h);
    c.coverage(cov.data(), w, h, x, y, rgb, 256);
}

void zk_page(Layer& l, int kind)
{
    int w = kPortraitW, h = kPortraitH, pitch = h / 9, text = std::max(6, pitch * 2 / 5);
    Canvas c(l);
    c.ground(kScreen, tok::color_bg);
    if (kind == 0) {
        int tile = w * 10 / 34, gap = (w - 3 * tile) / 4;
        std::vector<uint32_t> art((size_t)tile * tile);
        for (int y = gap; y < h; y += tile + 3 * gap)
            for (int col = 0; col < 3; col++) {
                noise(art.data(), art.size());
                int x = gap + col * (tile + gap);
                c.blit(Image::from_portrait(art.data(), tile, tile), x, y);
                zk_text(c, x, y + tile + gap / 2, tile, text, 0xFFFFFF);
            }
        return;
    }
    for (int y = 0; y < h; y += pitch) {
        if (kind == 2) {
            c.blend(Rect{0, y, w, y + pitch - 2}, 0xFFFFFF, 24);
            c.fill_aa({0, (y + pitch - 2) * 64 + 21, w * 64, (y + pitch - 1) * 64 + 13}, 0x808080, 256);
        }
        zk_text(c, w / 12, y + pitch / 8, w * 2 / 3, text, 0xFFFFFF);
        zk_text(c, w / 12, y + pitch / 2, w / 2, text * 3 / 4, 0x9A9A9A);
    }
}

struct ZkWord {
    std::vector<uint8_t> cov;
    int w = 0, h = 0, x0 = 0, y0 = 0;
};

bool zk_raster(const std::string& file, const char* text, int size, ZkWord& out)
{
    FILE* f = fopen(file.c_str(), "rb");
    if (!f)
        return false;
    std::vector<uint8_t> ttf;
    uint8_t buf[65536];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0)
        ttf.insert(ttf.end(), buf, buf + n);
    fclose(f);
    stbtt_fontinfo font;
    int off = ttf.empty() ? -1 : stbtt_GetFontOffsetForIndex(ttf.data(), 0);
    if (off < 0 || !stbtt_InitFont(&font, ttf.data(), off))
        return false;
    float sc = stbtt_ScaleForMappingEmToPixels(&font, (float)size), pen = 0;
    struct Glyph {
        int g, x, x0, y0, x1, y1;
    };
    std::vector<Glyph> gs;
    int prev = 0, bx0 = INT32_MAX, by0 = INT32_MAX, bx1 = INT32_MIN, by1 = INT32_MIN;
    for (const char* c = text; *c; c++) {
        int g = stbtt_FindGlyphIndex(&font, (unsigned char)*c), adv, lsb;
        if (prev)
            pen += stbtt_GetGlyphKernAdvance(&font, prev, g) * sc;
        Glyph q{g, (int)lroundf(pen), 0, 0, 0, 0};
        stbtt_GetGlyphBitmapBox(&font, g, sc, sc, &q.x0, &q.y0, &q.x1, &q.y1);
        if (q.x1 > q.x0 && q.y1 > q.y0) {
            bx0 = std::min(bx0, q.x + q.x0);
            by0 = std::min(by0, q.y0);
            bx1 = std::max(bx1, q.x + q.x1);
            by1 = std::max(by1, q.y1);
            gs.push_back(q);
        }
        stbtt_GetGlyphHMetrics(&font, g, &adv, &lsb);
        pen += adv * sc;
        prev = g;
    }
    if (gs.empty())
        return false;
    out.x0 = bx0;
    out.y0 = by0;
    out.w = bx1 - bx0;
    out.h = by1 - by0;
    out.cov.assign((size_t)out.w * out.h, 0);
    std::vector<uint8_t> tmp;
    for (const Glyph& q : gs) {
        int gw = q.x1 - q.x0, gh = q.y1 - q.y0;
        tmp.assign((size_t)gw * gh, 0);
        RasterScope scope;
        stbtt_MakeGlyphBitmap(&font, tmp.data(), gw, gh, gw, sc, sc, q.g);
        for (int y = 0; y < gh; y++)
            for (int x = 0; x < gw; x++) {
                uint8_t& d = out.cov[(size_t)(q.y0 - by0 + y) * out.w + (q.x + q.x0 - bx0 + x)];
                d = std::max(d, tmp[(size_t)y * gw + x]);
            }
    }
    return true;
}

void zk_same(const char* name, const MipLayer& a, const MipLayer& b, Rect wr, Surface ds, MipScratch& sc)
{
    std::vector<Pix> ground((size_t)ds.w * ds.h), first(ground.size());
    uint32_t r = 7;
    for (size_t i = 0; i < ground.size(); i++) {
        r = r * 1103515245 + 12345;
        ground[i] = i % 5 ? LiveF::pack(tok::color_bg) : LiveF::pack(r >> 8 & 0xFFFFFF);
    }
    auto lay = [&](const std::vector<Pix>& v) {
        for (int y = 0; y < ds.h; y++)
            std::copy_n(v.begin() + (std::ptrdiff_t)y * ds.w, ds.w, ds.row(y));
    };
    int n = 0, bad = 0;
    for (int step = 0; step < 240; step++) {
        Projection pr;
        pr.scale = (fx)(kOne * (0.2 + 0.0056 * step)) + step % 7;
        pr.x = fx_int(step * 13 % 97 - 40) + (fx)(step * 977 % kOne);
        pr.y = fx_int(step * 29 % 211 - 60) + (fx)(step * 3541 % kOne);
        MipLayer la = a, lb = b;
        if (step % 3 == 1)
            for (MipLayer* l : {&la, &lb}) {
                l->l0.r = l->l0.r.intersect(Rect{wr.x1 / 9 & ~1, wr.y0, wr.x1 * 5 / 7 & ~1, wr.y1});
                l->l1.r = l->l1.r.intersect(Rect{(wr.x1 / 9 & ~1) / 2, l->l1.r.y0, (wr.x1 * 5 / 7 & ~1) / 2, l->l1.r.y1});
            }
        Rect clip = step % 4 == 2 ? Rect{kPortraitW / 5, kPortraitH / 9, kPortraitW * 3 / 4, kPortraitH / 2} : kScreen;
        int lv = mip_pick(wr, pr, kMipSwitch), al = mip_alpha<LiveF>(step % 5 ? 20 + step % 230 : 256);
        lay(ground);
        mip_menu(la, ds, pr, al, MipForm::Nearest, lv, sc, kScreen, clip);
        for (int y = 0; y < ds.h; y++)
            std::copy_n(ds.row(y), ds.w, first.begin() + (std::ptrdiff_t)y * ds.w);
        lay(ground);
        mip_menu(lb, ds, pr, al, MipForm::Nearest, lv, sc, kScreen, clip);
        bool same = true;
        for (int y = 0; same && y < ds.h; y++)
            same = std::equal(ds.row(y), ds.row(y) + ds.w, first.begin() + (std::ptrdiff_t)y * ds.w);
        n++;
        bad += !same;
    }
    printf("zk word header same %s: %d of %d draws differ\n", name, bad, n);
}

void zk_header(Surface ds, Canvas& dc, MipScratch& sc)
{
    const char* env = getenv("FUNEOS_FONTS");
    std::string dir = env ? env : "/usr/share/funeos/fonts";
    const struct {
        const char *name, *file, *text;
        fx size, pen;
        Rect clip;
        double scale[2];
        int n;
    } words[] = {{"music", "selawkl.ttf", "music", fx_int(150), tok::page_headerX, kScreen, {1.0, 1.34}, 2},
                 {"albums", "selawkb.ttf", "ALBUMS", tok::type_albumHeader_size, tok::page_albumHeaderX,
                  Rect{0, 0, kPortraitW, std_px(tok::pivotTop)}, {1.0, 1.34}, 2},
                 {"settings", "selawkl.ttf", "settings", fx_int(150), tok::page_headerX, kScreen, {0.96, 1.0}, 2}};
    fx cx = to_px((fx)(92.4 * kOne)), cy = to_px((fx)(191.6 * kOne));
    for (const auto& w : words) {
        ZkWord wd;
        if (!zk_raster(dir + "/" + w.file, w.text, text_px(w.size), wd)) {
            printf("zk word header %s: no font %s/%s, skipped\n", w.name, dir.c_str(), w.file);
            continue;
        }
        Rect wr{0, 0, wd.w, wd.h};
        LayerT<LiveF, LiveL> word(wd.w, wd.h);
        Canvas wc(word);
        wc.ground(wr, tok::color_bg);
        wc.coverage(wd.cov.data(), wd.w, wd.h, 0, 0, 0xFFFFFF, 256);
        MipLevel c1, t1;
        MipBlocks c0, b0;
        char name[96];
        snprintf(name, sizeof name, "zk word header build color %s", w.name);
        bench(name, wd.w * wd.h, [&] {
            mip_build(word.surface(), word.mask.data(), wr, tok::key_layer, c1);
            mip_blocks(word.surface(), word.mask.data(), wr, tok::key_layer, wr, c0);
        });
        snprintf(name, sizeof name, "zk word header build tint %s", w.name);
        bench(name, wd.w * wd.h, [&] {
            mip_build(wd.cov.data(), (size_t)wd.w, wr, 0xFFFFFF, t1);
            mip_blocks(wd.cov.data(), (size_t)wd.w, wr, wr, b0);
        });
        int off = 0, all = 0;
        for (Rect q : {wr, Rect{1, 1, wd.w - 1, wd.h - 1}, Rect{3, 2, wd.w - 4, wd.h - 3}, Rect{0, 1, wd.w - 2, wd.h},
                       Rect{wd.w / 3, 5, wd.w / 3 + 1, wd.h - 5}, Rect{wd.w / 3 | 1, 4, (wd.w / 3 | 1) + 2, 5},
                       Rect{7, 7, 24, 40}}) {
            MipLevel h1;
            mip_build(wd.cov.data(), (size_t)wd.w, q, 0xFFFFFF, h1);
            auto at = [&](int x, int y) {
                return x >= q.x0 && x < q.x1 && y >= q.y0 && y < q.y1 ? (int)wd.cov[(size_t)y * wd.w + x] : 0;
            };
            for (int j = 0; j < h1.h; j++)
                for (int i = 0; i < h1.w; i++) {
                    int x = 2 * (h1.ox + i), y = 2 * (h1.oy + j);
                    off += h1.m[(size_t)j * h1.w + i] !=
                           mean8(at(x, y), at(x + 1, y), at(x, y + 1), at(x + 1, y + 1));
                    all++;
                }
        }
        printf("zk word header half %s: %d of %d texels differ\n", w.name, off, all);
        MipLayer color{mip_view(word.surface(), word.mask.data(), wr, tok::key_layer, &c0), mip_view(c1)};
        MipLayer tint{mip_cover(wd.cov.data(), (size_t)wd.w, wr, 0xFFFFFF, &b0), mip_view(t1)};
        MipRuns r0, r1;
        snprintf(name, sizeof name, "zk word header build runs %s", w.name);
        bench(name, wd.w * wd.h, [&] {
            r0 = mip_runs(wd.cov.data(), (size_t)wd.w, wd.w, wd.h);
            r1 = mip_runs(t1.m.data(), (size_t)t1.w, t1.w, t1.h);
        });
        printf("zk word header runs %s: %zu bytes, full %zu\n", w.name, r0.held_bytes() + r1.held_bytes(),
               wd.cov.size() + t1.held_bytes());
        MipLayer runs = tint;
        runs.l0.runs = &r0;
        runs.l1.runs = &r1;
        zk_same(w.name, tint, runs, wr, ds, sc);
        fx rx = fx_int(px(w.pen) + wd.x0), ry = fx_int(px(tok::page_headerBaseline) + wd.y0);
        for (int k = 0; k < w.n; k++) {
            Projection pr;
            pr.scale = (fx)(w.scale[k] * kOne + 0.5);
            pr.x = cx + fx_mul(rx - cx, pr.scale);
            pr.y = cy + fx_mul(ry - cy, pr.scale);
            int lv = mip_pick(wr, pr, kMipSwitch);
            Rect box = projected_bounds(wr, pr).intersect(kScreen).intersect(w.clip);
            printf("zk word header %s %.2f: raster %dx%d, drawn box %d,%d to %d,%d, l%d\n", w.name, w.scale[k], wd.w,
                   wd.h, box.x0, box.y0, box.x1, box.y1, lv);
            snprintf(name, sizeof name, "zk word header ground %s %.2f", w.name, w.scale[k]);
            int64_t g0 = bench(name, kPx, [&] { dc.ground(box, tok::color_bg); });
            for (int a : {256, (int)(0.27 * 256 + 0.5)})
                for (const MipLayer* l : {&tint, &runs, &color}) {
                    snprintf(name, sizeof name, "zk word header %s %s %.2f a%d",
                             l == &tint ? "tint" : l == &runs ? "runs" : "color", w.name, w.scale[k], a);
                    int64_t t = bench(name, kPx, [&] {
                        dc.ground(box, tok::color_bg);
                        mip_menu(*l, ds, pr, mip_alpha<LiveF>(a), MipForm::Nearest, lv, sc, kScreen, w.clip);
                    });
                    printf("%s net %.2f ms\n", name, (t - g0) / 1e6);
                }
        }
    }
}

void zk_forms()
{
    const char* names[] = {"albums", "songs", "rows"};
    Layer page;
    Buffer d;
    Surface ds = d.surface();
    Canvas dc(ds);
    Rect content{0, kPortraitH * 3 / 10, kPortraitW, kPortraitH};
    int ox = kPortraitW / 2, oy = kPortraitH * 39 / 80;
    for (int kind = 0; kind < 3; kind++) {
        zk_page(page, kind);
        Surface ls = page.surface();
        for (double s : {0.71, 0.9, 0.99, 1.0}) {
            fx f = (fx)(s * kOne + 0.5), tx = fx_int(ox) - fx_mul(f, fx_int(ox));
            fx ty = fx_int(oy) - fx_mul(f, fx_int(oy));
            char name[64];
            for (int a : {256, 128}) {
                snprintf(name, sizeof name, "zk rect %s %.2f a%d", names[kind], s, a);
                bench(name, kPx, [&] {
                    blend_scaled_rect(ls, page.mask.data(), content, ds, kScreen, f, tx, ty, tok::color_bg, a, true);
                });
                strip_pass(name, d, {}, [&](Rect r) {
                    blend_scaled_rect(ls, page.mask.data(), content, ds, r, f, tx, ty, tok::color_bg, a, true);
                });
            }
            snprintf(name, sizeof name, "zk step %s %.2f", names[kind], s);
            bench(name, kPx, [&] {
                for (int y = 0; y < kPortraitH; y++)
                    dc.blend(Rect{0, y, kPortraitW, y + 1}, 0x101828 + (uint32_t)(y & 15), 256);
                blend_scaled_rect(ls, page.mask.data(), content, ds, kScreen, f, tx, ty, tok::color_bg, 256, true);
            });
            strip_pass(name, d, {}, [&](Rect r) {
                Canvas c(ds);
                c.set_clip(r);
                for (int y = 0; y < kPortraitH; y++)
                    c.blend(Rect{0, y, kPortraitW, y + 1}, 0x101828 + (uint32_t)(y & 15), 256);
                blend_scaled_rect(ls, page.mask.data(), content, ds, r, f, tx, ty, tok::color_bg, 256, true);
            });
        }
    }
    zk_page(page, 1);
    Surface ss = page.surface();
    std::vector<WarpRow> rows((size_t)kPortraitW);
    int dp = kPortraitW * 23 / 10;
    const struct {
        const char* name;
        int hinge, eye;
        double ang[3];
        int n;
    } legs[] = {{"out", -kPortraitW * 63 / 100, kPortraitH * 492 / 1000, {3.5, 18.6, 29.5}, 3},
                {"in", kPortraitW * 103 / 1000, kPortraitH * 464 / 1000, {-22.0, 0, 0}, 1}};
    for (const auto& leg : legs)
        for (int k = 0; k < leg.n; k++)
            for (int a : {256, 128}) {
                char name[64];
                turnstile_rows((fx)(leg.ang[k] * kOne), leg.hinge, dp, rows.data());
                snprintf(name, sizeof name, "zk warp %s %.1f a%d", leg.name, leg.ang[k], a);
                bench(name, kPx, [&] {
                    warp(ss, ds, rows.data(), tok::color_bg, a, true, leg.eye, 0, 0, nullptr, board::kWarpPrefetch,
                         board::kWarpRowWalk);
                });
                snprintf(name, sizeof name, "zk warp %s top %.1f a%d", leg.name, leg.ang[k], a);
                bench(name, kPx, [&] {
                    warp(ss, ds, rows.data(), tok::color_bg, a, true, 0, 0, 0, nullptr, board::kWarpPrefetch,
                         board::kWarpRowWalk);
                });
            }
    int ww = kPortraitW * 4, wh = kPortraitH / 2;
    Rect wr{0, 0, ww, wh};
    LayerT<LiveF, LiveL> word(ww, wh);
    Canvas wc(word);
    wc.ground(wr, tok::color_bg);
    zk_text(wc, 0, 0, ww, wh, 0xFFFFFF);
    std::vector<uint8_t> cov = zk_glyphs(ww, wh);
    MipLevel c1, t1;
    MipBlocks c0, b0;
    bench("zk word build color", ww * wh, [&] {
        mip_build(word.surface(), word.mask.data(), wr, tok::key_layer, c1);
        mip_blocks(word.surface(), word.mask.data(), wr, tok::key_layer, wr, c0);
    });
    bench("zk word build tint", ww * wh, [&] {
        mip_build(cov.data(), (size_t)ww, wr, 0xFFFFFF, t1);
        mip_blocks(cov.data(), (size_t)ww, wr, wr, b0);
    });
    MipLayer color{mip_view(word.surface(), word.mask.data(), wr, tok::key_layer, &c0), mip_view(c1)};
    MipLayer tint{mip_cover(cov.data(), (size_t)ww, wr, 0xFFFFFF, &b0), mip_view(t1)};
    MipScratch sc;
    for (double s : {1.0, 0.96, 0.6, 0.3}) {
        Projection pr;
        pr.scale = (fx)(s * kOne);
        pr.x = -(fx)(kPortraitW * kOne / 10);
        pr.y = (fx)(kPortraitH * kOne / 20);
        int lv = mip_pick(wr, pr, kMipSwitch);
        char name[64];
        snprintf(name, sizeof name, "zk word color %.2f l%d", s, lv);
        bench(name, kPx, [&] { mip_menu(color, ds, pr, mip_alpha<LiveF>(256), MipForm::Nearest, lv, sc); });
        snprintf(name, sizeof name, "zk word tint %.2f l%d", s, lv);
        bench(name, kPx, [&] { mip_menu(tint, ds, pr, mip_alpha<LiveF>(256), MipForm::Nearest, lv, sc); });
    }
    zk_header(ds, dc, sc);
    bench("zk ground", kPx, [&] { dc.ground(kScreen, tok::color_bg); });
    bench("zk strips a256", kPx, [&] {
        for (int y = 0; y < kPortraitH; y++)
            dc.blend(Rect{0, y, kPortraitW, y + 1}, 0x101828 + (uint32_t)(y & 15), 256);
    });
}

constexpr uint16_t kZmHead = 40, kZmStrip = 1;

struct ZmSrc : FrameSources {
    std::vector<LayerRef> refs;
    std::vector<std::vector<Rect>> lists;
    std::vector<uint32_t> grad;
    std::vector<uint8_t> head_cov;
    Rect head, head_ink;
    DamageLog log;
    uint16_t logged = UINT16_MAX;

    bool layer(uint16_t id, LayerRef& r) const override
    {
        if (id >= refs.size())
            return false;
        r = refs[id];
        return true;
    }
    bool damage(uint16_t id, uint32_t v0, uint32_t v1, Rect& r) const override
    {
        return id == logged && log.span(v0, v1, r);
    }
    bool rects(uint16_t id, const Rect*& out, int& n) const override
    {
        if (id == 0 || id > lists.size())
            return false;
        out = lists[id - 1].data();
        n = (int)lists[id - 1].size();
        return true;
    }
    bool strip(uint16_t id, int row, uint32_t& rgb, int& a) const override
    {
        if (id != kZmStrip || row < 0 || row >= (int)grad.size())
            return false;
        rgb = grad[(size_t)row];
        a = 256;
        return true;
    }
    bool paint(const Op& o, Canvas& c) const override
    {
        if (o.id != kZmHead)
            return false;
        c.coverage(head_cov.data(), head_ink.x1 - head_ink.x0, head_ink.y1 - head_ink.y0, head_ink.x0, head_ink.y0,
                   0xFFFFFF, 256);
        return true;
    }
};

struct ZmTarget {
    double r1, v1, a105;
};

void zm_report(const char* name, int64_t ns, ZmTarget t)
{
    std::string b = board::kName;
    double want = b == "r1" ? t.r1 : b == "v1" ? t.v1 : b == "a105" || b == "pb" ? t.a105 : 0, ms = ns / 1e6;
    if (want > 0)
        printf("zm %-34s %s %7.2f ms, target %5.2f ms, %s\n", name, board::kName, ms, want,
               ms <= want ? "pass" : "over");
    else
        printf("zm %-34s %s %7.2f ms, no target on this board\n", name, board::kName, ms);
    fflush(stdout);
}

LayerRef zm_ref(Layer& l, LayerFmt fmt)
{
    LayerRef r;
    r.s = l.surface();
    r.mask = fmt == LayerFmt::Opaque ? nullptr : l.mask.data();
    r.key = tok::key_layer;
    r.fmt = fmt;
    return r;
}

void sheet_frames()
{
    const int w = kPortraitW, h = kPortraitH, top = h / 2;
    const uint32_t under = tok::color_bg;
    ZmSrc src;
    Layer page, panel;
    zk_page(page, 1);
    {
        Canvas c(panel);
        c.fill_aa({0, top * 64 + 21, w * 64, h * 64}, tok::color_bgElevated, 256);
        for (int y = top + 8; y + 20 < h; y += 40)
            zk_text(c, w / 12, y, w * 2 / 3, 12, 0xFFFFFF);
        for (int y = top + 50; y < top + 60; y++)
            for (int x = w / 3; x < w / 3 + 7; x++)
                panel.mask[panel.surface().index(x, y)] = 0;
    }
    LayerRef pr = zm_ref(page, LayerFmt::Opaque);
    pr.keyed = false;
    src.refs = {pr, zm_ref(panel, LayerFmt::Masked)};
    auto fr = std::make_unique<Frame>();
    Frame& f = *fr;
    auto build = [&](int sa, int dy, int a) {
        f.reset(under, "sheet", -1, 1, 0);
        Op* o = f.add(OpKind::Quad, 1);
        o->layer = 0;
        o->src = kScreen;
        o = f.add(OpKind::Fill, 2);
        o->src = kScreen;
        o->rgb = under;
        o->a = sa;
        o = f.add(OpKind::Quad, 3);
        o->layer = 1;
        o->src = Rect{0, top, w, h};
        o->xf = Xform::at(0, fx_int(dy));
        o->a = a;
    };
    auto old = [&](const Surface& d, Rect clip, int sa, int dy, int a) {
        scrim(page.surface(), d, clip, under, sa, false);
        blend_scaled_rect(panel.surface(), panel.mask.data(), Rect{0, top, w, h}, d, clip, kOne, 0, fx_int(dy),
                          tok::key_layer, a, true, true, nullptr);
    };
    Buffer one, two;
    FrameScratch sc;
    auto draw = [&](Buffer& b, Rect clip) {
        Canvas c(b.surface());
        c.set_clip(clip);
        frame_draw(f, c, src, sc);
    };
    for (int a : {256, 200}) {
        char n[64];
        int k = 0, j = 0;
        snprintf(n, sizeof n, "t12 frame panel a %d", a);
        bench(n, kPx, [&] {
            build(140 + (k++ & 7), 12, a);
            draw(one, kScreen);
        });
        snprintf(n, sizeof n, "t12 frame panel a %d old", a);
        bench(n, kPx, [&] { old(two.surface(), kScreen, 140 + (j++ & 7), 12, a); });
        printf("t12 frame panel a %d equal to the old %s\n", a, one.pix == two.pix ? "yes" : "NO");
    }
    int cases = 0, bad = 0;
    const Rect part{20, 30, w - 10, h - 40};
    for (int sa : {1, 141, 255})
        for (int dy : {0, 37, h - top + 20})
            for (int a : {200, 255, 256})
                for (const Rect& clip : {kScreen, part}) {
                    std::fill(one.pix.begin(), one.pix.end(), (Pix)(cases * 0x10305));
                    two.pix = one.pix;
                    build(sa, dy, a);
                    draw(one, clip);
                    old(two.surface(), clip, sa, dy, a);
                    bad += one.pix != two.pix;
                    cases++;
                }
    printf("t12 frame: %d cases, %d differ, equal to the old %s\n", cases, bad, bad ? "NO" : "yes");
}

Xform zm_turn(double deg, fx hinge, fx eye)
{
    Xform xf;
    xf.angle = (fx)(deg * kOne);
    xf.hinge = px(hinge);
    xf.d = px(tok::motion_perspective);
    xf.eye = fx_round(fx_mul(eye, fx_int(kPortraitH)));
    return xf;
}

Xform zm_zoom(double s)
{
    fx f = (fx)(s * kOne + 0.5);
    Xform xf = Xform::at(fx_int(kPortraitW / 2) - fx_mul(f, fx_int(kPortraitW / 2)),
                         fx_int(kPortraitH / 2) - fx_mul(f, fx_int(kPortraitH / 2)));
    xf.scale = f;
    return xf;
}

Xform zm_zoom_at(fx scale, fx cx, fx cy)
{
    Xform xf = Xform::at(cx - fx_mul(scale, cx), cy - fx_mul(scale, cy));
    xf.scale = scale;
    return xf;
}

struct ZmNp {
    Layer layer;
    Image art_img;
    Rect art;
    std::vector<Rect> rows, rings, parts;
    std::vector<std::vector<uint8_t>> ink;
    Coverage ring;

    ZmNp()
    {
        constexpr NpLay l = np_form(false);
        art = Rect{px(l.art_x), px(l.art_top), px(l.art_x + l.art), px(l.art_top + l.art)}.intersect(kScreen);
        std::vector<uint32_t> rgb((size_t)(art.x1 - art.x0) * (art.y1 - art.y0));
        noise(rgb.data(), rgb.size());
        art_img = Image::from_portrait(rgb.data(), art.x1 - art.x0, art.y1 - art.y0);
        auto row = [&](fx base, fx size) {
            rows.push_back(Rect{px(l.text_x), px(base - size), px(l.text_right), px(base + size / 4)});
        };
        row(l.artist_y, tok::type_npArtist_size);
        row(l.album_y, tok::type_npAlbum_size);
        row(l.progress_y + l.time_y, tok::type_npCount_size);
        row(l.title_y, tok::type_npTitle_size);
        std::sort(rows.begin(), rows.end(), [](Rect a, Rect b) { return a.y0 < b.y0; });
        Rect prev = art;
        for (Rect& r : rows) {
            if (r.x0 < prev.x1 && prev.x0 < r.x1 && r.y0 < prev.y1 && prev.y0 < r.y1)
                r.y0 = std::max(r.y0, prev.y1);
            r = r.intersect(kScreen);
            if (!r.empty())
                prev = r;
        }
        rows.erase(std::remove_if(rows.begin(), rows.end(), [](Rect r) { return r.empty(); }), rows.end());
        for (const Rect& r : rows)
            ink.push_back(zk_glyphs(r.x1 - r.x0, r.y1 - r.y0));
        ring_coverage(px(tok::npRing), px(tok::npRingStroke), ring);
        for (int i = 0; i < 3; i++) {
            int x = px(l.ring_x[i]) - ring.w / 2, y = px(l.slot_y[i]) - ring.h / 2;
            rings.push_back(Rect{x, y, x + ring.w, y + ring.h}.intersect(kScreen));
        }
        parts.push_back(art);
        parts.insert(parts.end(), rows.begin(), rows.end());
        parts.insert(parts.end(), rings.begin(), rings.end());
        Canvas c(layer);
        paint(c);
    }
    void paint(Canvas& c) const
    {
        c.ground(c.clip(), tok::color_bg);
        if (!art.intersect(c.clip()).empty())
            c.blit(art_img, art.x0, art.y0);
        for (size_t i = 0; i < rows.size(); i++)
            if (!rows[i].intersect(c.clip()).empty())
                c.coverage(ink[i].data(), rows[i].x1 - rows[i].x0, rows[i].y1 - rows[i].y0, rows[i].x0, rows[i].y0,
                           0xFFFFFF, 256);
        for (const Rect& r : rings)
            if (!r.intersect(c.clip()).empty())
                c.coverage(ring.rot.data(), ring.w, ring.h, r.x0, r.y0, 0xFFFFFF, 256);
    }
};

struct ZmBand {
    Rect r;
    char kind;
    bool art;
};

struct ZmBands {
    Layer layer;
    std::vector<ZmBand> parts;
    std::string font;
    int words = 0;

    explicit ZmBands(const ZmNp& np)
    {
        constexpr NpLay l = np_form(false);
        const char* env = getenv("FUNEOS_FONTS");
        font = std::string(env ? env : "/usr/share/funeos/fonts") + "/selawk.ttf";
        Canvas c(layer);
        c.ground(c.clip(), tok::color_bg);
        c.blit(np.art_img, np.art.x0, np.art.y0);
        int bx = px(tok::npArtX), by = px(tok::npArtTop) + std_px(tok::npArt) + px(tok::npBarGap);
        Rect bar{bx, by, bx + std_px(tok::npArt), by + px(tok::npBarHeight)};
        int cut = bar.x0 + (bar.x1 - bar.x0) * 2 / 5;
        c.fill(Rect{bar.x0, bar.y0, cut, bar.y1}, 0xFFFFFF);
        c.fill(Rect{cut, bar.y0, bar.x1, bar.y1}, 0x606060);
        for (const Rect& r : np.rings)
            c.coverage(np.ring.rot.data(), np.ring.w, np.ring.h, r.x0, r.y0, 0xFFFFFF, 256);
        int tb = px(l.progress_y + l.time_y);
        Rect artist = word(c, "Generated Artist", tok::type_npArtist_size, px(l.text_x), px(l.artist_y), false);
        Rect album = word(c, "A Generated Album Title", tok::type_npAlbum_size, px(l.text_x), px(l.album_y), false);
        word(c, "1:23", tok::type_npCount_size, px(l.text_x), tb, false);
        word(c, "-2:47", tok::type_npCount_size, px(l.text_right), tb, true);
        if (words != 4)
            return;
        fx title_top = l.title_y - fx_mul(tok::capHeight, tok::type_npViewTitle_size);
        int e[] = {std::max(artist.y0, 0),
                   (artist.y1 + album.y0 + 1) / 2,
                   np.art.y0,
                   bar.y0,
                   bar.y1,
                   px((l.progress_y + l.time_y + title_top) / 2),
                   px(l.ring_y - tok::npRing / 2 - tok::npRingStroke),
                   kPortraitH};
        for (size_t i = 1; i < std::size(e); i++)
            e[i] = std::min(std::max(e[i], e[i - 1]), kPortraitH);
        int tx = px(tok::npArtX) + std_px(tok::npArt) / 2, rx = px((l.ring_x[0] + l.ring_x[1]) / 2);
        parts = {{Rect{0, e[0], kPortraitW, e[1]}, 't', false}, {Rect{0, e[1], kPortraitW, e[2]}, 't', false},
                 {Rect{0, e[2], kPortraitW, e[3]}, 'a', true},  {Rect{0, e[3], kPortraitW, e[4]}, 'a', true},
                 {Rect{0, e[4], tx, e[5]}, 't', false},         {Rect{tx, e[4], kPortraitW, e[5]}, 't', false},
                 {Rect{0, e[6], rx, e[7]}, 'r', false},         {Rect{rx, e[6], kPortraitW, e[7]}, 'r', false}};
        parts.erase(std::remove_if(parts.begin(), parts.end(), [](const ZmBand& b) { return b.r.empty(); }),
                    parts.end());
    }
    Rect word(Canvas& c, const char* text, fx size, int x, int base, bool right)
    {
        ZkWord w;
        if (!zk_raster(font, text, text_px(size), w))
            return Rect{};
        int x0 = right ? x - w.w : x + w.x0;
        c.coverage(w.cov.data(), w.w, w.h, x0, base + w.y0, 0xFFFFFF, 256);
        words++;
        return Rect{x0, base + w.y0, x0 + w.w, base + w.y0 + w.h};
    }
};

struct ZmFlat5 {
    long edge = 0, calls = 0, table = 0;
};

ZmFlat5 zm_flat5(const Frame& f, int i0, const FrameSources& src, Buffer& under)
{
    using T = LiveF::T;
    ZmFlat5 n;
    std::vector<int> mx(kPortraitW), my(kPortraitH);
    Surface us = under.surface();
    for (int i = i0; i < f.n; i++) {
        const Op& o = f.ops[i];
        LayerRef l;
        if (o.kind != OpKind::Quad || !o.part || !src.layer(o.layer, l) || !l.mask || alpha5(o.a) == 0)
            continue;
        scale_taps(mx.data(), kPortraitW, o.xf.x, o.xf.scale);
        scale_taps(my.data(), kPortraitH, o.xf.y, o.xf.scale);
        T key = LiveF::pack(l.key), cv = 0, tv[256];
        uint32_t ok[8] = {};
        int cm = -1;
        for (int y = 0; y < kPortraitH; y++) {
            int j = my[y];
            if (j < o.src.y0 || j >= o.src.y1)
                continue;
            const T* lr = l.s.row(j);
            const uint8_t* m = l.mask + l.s.index(0, j);
            const T* d = us.row(y);
            for (int x = 0; x < kPortraitW; x++) {
                int s = mx[x];
                if (s < o.src.x0 || s >= o.src.x1 || m[s] == 0 || m[s] == 255 || d[x] == key)
                    continue;
                T v = lr[s];
                int k = m[s];
                n.edge++;
                if (v != cv || k != cm) {
                    n.calls++;
                    cv = v;
                    cm = k;
                }
                if (!(ok[k >> 5] >> (k & 31) & 1) || tv[k] != v) {
                    n.table++;
                    ok[k >> 5] |= 1u << (k & 31);
                    tv[k] = v;
                }
            }
        }
    }
    return n;
}

uint64_t zm_fnv(const Buffer& b)
{
    uint64_t h = 1469598103934665603ull;
    for (Pix p : b.pix) {
        h ^= (uint64_t)p;
        h *= 1099511628211ull;
    }
    return h;
}

void zm_five(const char* name, Frame& f, Buffer& out, const FrameSources& src, FrameScratch& sc)
{
    constexpr bool p16 = std::is_same_v<LiveF, R565>;
    const int sh[3] = {p16 ? 11 : 16, p16 ? 5 : 8, 0}, top[3] = {p16 ? 31 : 255, p16 ? 63 : 255, p16 ? 31 : 255};
    uint32_t flags = f.flags;
    auto draw = [&] {
        Canvas c(out.surface());
        c.set_clip(kScreen);
        frame_draw(f, c, src, sc);
    };
    draw();
    std::vector<Pix> five = out.pix;
    f.flags &= ~kFrameFive;
    draw();
    f.flags = flags;
    int most[3] = {0, 0, 0};
    long over1 = 0, over2 = 0;
    for (size_t i = 0; i < five.size(); i++) {
        int e = 0;
        for (int l = 0; l < 3; l++) {
            int d = std::abs((int)(five[i] >> sh[l] & top[l]) - (int)(out.pix[i] >> sh[l] & top[l]));
            most[l] = std::max(most[l], d);
            e = std::max(e, d);
        }
        over1 += e > 1;
        over2 += e > 2;
    }
    printf("%s five: flag %s, max r %d g %d b %d, px over 1 %ld, over 2 %ld\n", name,
           (flags & kFrameFive) ? "set" : "clear", most[0], most[1], most[2], over1, over2);
    fflush(stdout);
}

void zm_np_ops(Frame& f, const ZmNp& np, const Xform& xf, int a, uint16_t id0, uint16_t masked, uint16_t opaque,
               Blend blend = Blend::Over)
{
    for (size_t i = 0; i < np.parts.size(); i++)
        if (Op* o = f.add(OpKind::Quad, (uint16_t)(id0 + i))) {
            o->layer = i == 0 ? opaque : masked;
            o->src = np.parts[i];
            o->xf = xf;
            o->a = a;
            o->blend = blend;
            o->part = true;
        }
}

int64_t zm_draw(const char* name, Frame& f, Buffer& out, const FrameSources& src, FrameScratch& sc,
                Rect clip = kScreen, const std::function<void()>& before = {}, bool order = false)
{
    int64_t t = bench(
        name, kPx,
        [&] {
            if (before)
                before();
            Canvas c(out.surface());
            c.set_clip(clip);
            frame_draw(f, c, src, sc);
        },
        kRuns, {}, order);
    strip_pass(name, out, before, [&](Rect r) {
        Canvas c(out.surface());
        c.set_clip(clip.intersect(r));
        frame_draw(f, c, src, sc);
    });
    return t;
}

void zm_forms(const std::vector<std::string>& raws, bool t16)
{
    char name[96];
    ZmNp np;
    ZmSrc src;
    Layer qp, home, list, arrive, page, menu, dialog, grid, bd;
    ZmBands bands(np);
    zk_page(qp, 1);
    zk_page(home, 2);
    zk_page(list, 1);
    zk_page(arrive, 2);
    zk_page(page, 1);
    zk_page(menu, 2);
    src.refs = {zm_ref(np.layer, LayerFmt::Masked), zm_ref(np.layer, LayerFmt::Opaque),
                zm_ref(qp, LayerFmt::Opaque),       zm_ref(home, LayerFmt::Opaque),
                zm_ref(list, LayerFmt::Masked),     zm_ref(arrive, LayerFmt::Masked),
                zm_ref(page, LayerFmt::Opaque),     zm_ref(menu, LayerFmt::Masked)};
    Buffer out;
    FrameScratch sc;
    auto fr = std::make_unique<Frame>();
    Frame& f = *fr;
    const int w = kPortraitW, h = kPortraitH;
    printf("zm: board %s, %d now playing parts (art, %zu rows, %zu rings), %d px\n", board::kName, (int)np.parts.size(),
           np.rows.size(), np.rings.size(), kPx);
    auto t16_rows = [&] {
        for (int e : {100, 200}) {
            int d = tok::motion_saverFade >> kFxBits, a = 256 - e * 256 / d;
            double s = 1.0 + (tok::motion_saverZoom - kOne) / 65536.0 * e / d;
            f.reset(tok::color_bg, "zm", 0, 0, kFrameFull);
            zm_np_ops(f, np, zm_zoom(s), a, 1, 0, 0);
            snprintf(name, sizeof name, "zm t16 masked-scaled %.3f a%d", s, a);
            zm_report(name + 3, zm_draw(name, f, out, src, sc), {14.80, 14.80, 14.80});
        }

        {
            int plain[kPortraitH];
            zm_np_shade(plain, 0);
            ImageT<X888, LiveL> photo;
            zm_np_photo(photo, 1);
            std::vector<std::pair<std::string, Image>> grounds(1);
            zm_np_frame(photo, grounds[0].second, plain);
            for (const std::string& path : raws) {
                ImageT<X888, LiveL> x;
                x.w = kPortraitW;
                x.h = kPortraitH;
                x.mem.assign((size_t)kPx, 0);
                if (!load_raw(path, x.mem.data(), x.mem.size() * sizeof(uint32_t))) {
                    printf("zm: %s: want %zu bytes of BGRA\n", path.c_str(), x.mem.size() * sizeof(uint32_t));
                    continue;
                }
                for (uint32_t& v : x.mem)
                    v &= 0xFFFFFF;
                grounds.push_back({" raw" + std::to_string(grounds.size()), Image{}});
                zm_np_frame(x, grounds.back().second, plain);
                printf("zm t16 blur%s: %s\n", grounds.back().first.c_str(), path.c_str());
            }
            LayerRef br = zm_ref(bd, LayerFmt::Opaque);
            br.keyed = false;
            uint16_t bl = (uint16_t)src.refs.size();
            src.refs.push_back(br);
            int d = tok::motion_saverFade >> kFxBits, dr = tok::motion_saverFadeRings >> kFxBits,
                lead = tok::motion_npT16PageLead >> kFxBits;
            uint16_t nb = (uint16_t)src.refs.size();
            src.refs.push_back(zm_ref(bands.layer, LayerFmt::Masked));
            src.refs[nb].gen = 1;
            uint16_t np5 = (uint16_t)src.refs.size();
            src.refs.push_back(zm_ref(np.layer, LayerFmt::Masked));
            src.refs[np5].gen = 1;
            if (bands.words == 4)
                printf("zm t16 bands: %zu parts on the now playing cuts, 4 words from %s\n", bands.parts.size(),
                       bands.font.c_str());
            else
                printf("zm t16 bands: %d of 4 words from %s, bands rows skipped\n", bands.words, bands.font.c_str());
            fx ax = fx_int(np.art.x0 + np.art.x1) / 2, ay = fx_int(np.art.y0 + np.art.y1) / 2;
            Buffer under;
            for (size_t g = 0; g < grounds.size(); g++) {
                Canvas bc(bd);
                bc.blit(grounds[g].second, 0, 0);
                src.refs[bl].gen = (uint32_t)g + 1;
                const char* tag = grounds[g].first.c_str();
                std::vector<uint16_t> p565((size_t)kPx), row((size_t)kPortraitW + 2);
                for (size_t k = 0; k < p565.size(); k++)
                    if constexpr (std::is_same_v<LiveF, R565>)
                        p565[k] = bd.buf.pix[k];
                    else
                        p565[k] = pack565(bd.buf.pix[k]);
                const int cuts[][4] = {{0, 0, w, 0},     {1, 1, w - 1, 0}, {0, 1, w - 1, 0},
                                       {0, 0, w - 3, 0}, {0, 0, w, 1},     {1, 1, w - 2, 1}};
                bool equal = true;
                for (int e : {33, 100, 167, 233, 267}) {
                    Blend565 k(pack565(tok::color_bg), e * 256 / d);
                    const Blend565 r = k;
                    for (int y = 0; y < kPortraitH; y++)
                        for (const auto& c : cuts) {
                            const uint16_t* s = p565.data() + (size_t)y * w + c[1];
                            uint16_t* o = row.data() + c[0];
                            if (c[3]) {
                                std::copy(s, s + c[2], o);
                                k.span(o, o, c[2]);
                            } else {
                                k.span(o, s, c[2]);
                            }
                            for (int x = 0; x < c[2]; x++)
                                equal = equal && o[x] == r.one(s[x]);
                        }
                }
                printf("zm t16 blur%s blend565 span equals the per pixel form %s\n", tag, equal ? "yes" : "NO");
                for (int e : {33, 100, 167, 233, 267, 283, 295}) {
                    int a = 256 - e * 256 / d, ga = 256 - a, step = 0;
                    uint32_t five = board::kGround5 && e < d ? kFrameFive : 0;
                    double s = (kOne + fx_mul(tok::motion_saverZoom - kOne, (fx)((int64_t)e * kOne / d))) / 65536.0;
                    auto build = [&](bool ground, bool parts) {
                        f.reset(tok::color_bg, "zm", 0, 0, kFrameFull | five);
                        if (ground) {
                            if (Op* o = f.add(OpKind::Quad, 50)) {
                                o->layer = bl;
                                o->src = o->bounds = kScreen;
                            }
                            if (Op* o = f.add(OpKind::Fill, 51)) {
                                o->src = o->bounds = kScreen;
                                o->rgb = tok::color_bg;
                                o->a = ga;
                            }
                        }
                        if (parts)
                            zm_np_ops(f, np, zm_zoom(s), a, 1, np5, np5);
                    };
                    auto moving = [&] { f.ops[1].a = ga + (step++ & 1); };
                    build(true, true);
                    snprintf(name, sizeof name, "zm t16 blur %.3f a%d%s", s, a, tag);
                    zm_report(name + 3, zm_draw(name, f, out, src, sc, kScreen, moving, true), {14.80, 14.80, 14.80});
                    f.ops[1].a = ga;
                    zm_five(name, f, out, src, sc);
                    build(true, false);
                    snprintf(name, sizeof name, "zm t16 blur %.3f a%d%s pair", s, a, tag);
                    zm_report(name + 3, zm_draw(name, f, out, src, sc, kScreen, moving), {0, 0, 0});
                    build(false, true);
                    snprintf(name, sizeof name, "zm t16 blur %.3f a%d%s parts", s, a, tag);
                    zm_report(name + 3, zm_draw(name, f, out, src, sc), {0, 0, 0});
                }
                for (int e : {33, 100, 167, 233, 267, 283, 295}) {
                    if (bands.words != 4)
                        break;
                    int a = 256 - e * 256 / d, ga = 256 - a, ra = 256 - std::clamp(e * 256 / dr, 0, 256), step = 0;
                    uint32_t five = board::kGround5 && e < d ? kFrameFive : 0;
                    fx k = (fx)((int64_t)e * kOne / d), kp = (fx)(std::clamp(e + lead, 0, d) * (int64_t)kOne / d);
                    Xform art = zm_zoom_at(kOne + fx_mul(tok::motion_saverZoom - kOne, k), fx_int(kPortraitW / 2), ay);
                    Xform page = zm_zoom_at(kOne + fx_mul(tok::motion_npT16PageZoom - kOne, kp), ax,
                                            ay + to_px(tok::npT16PageDrop));
                    auto build = [&](char kind) {
                        f.reset(tok::color_bg, "zm", 0, 0, kFrameFull | five);
                        if (Op* o = f.add(OpKind::Quad, 50)) {
                            o->layer = bl;
                            o->src = o->bounds = kScreen;
                        }
                        if (Op* o = f.add(OpKind::Fill, 51)) {
                            o->src = o->bounds = kScreen;
                            o->rgb = tok::color_bg;
                            o->a = ga;
                        }
                        for (size_t i = 0; i < bands.parts.size(); i++) {
                            const ZmBand& b = bands.parts[i];
                            int pa = b.kind == 'r' ? ra : a;
                            if ((kind && b.kind != kind) || pa <= 0)
                                continue;
                            if (Op* o = f.add(OpKind::Quad, (uint16_t)(60 + i))) {
                                o->layer = nb;
                                o->src = b.r;
                                o->xf = b.art ? art : page;
                                o->a = pa;
                                o->part = true;
                                o->join = b.art && b.r.y0 == np.art.y0;
                            }
                        }
                    };
                    auto moving = [&] { f.ops[1].a = ga + (step++ & 1); };
                    build('p');
                    {
                        Canvas uc(under.surface());
                        uc.set_clip(kScreen);
                        frame_draw(f, uc, src, sc);
                    }
                    for (char kind : {'\0', 'a', 't', 'r'}) {
                        if (kind == 'r' && ra <= 0)
                            continue;
                        build(kind);
                        snprintf(name, sizeof name, "zm t16 bands e%d a%d%s%s", e, a, tag,
                                 kind == 'a' ? " art" : kind == 't' ? " text" : kind == 'r' ? " rings" : "");
                        double want = kind ? 0 : 14.80;
                        zm_report(name + 3, zm_draw(name, f, out, src, sc, kScreen, moving, !kind),
                                  {want, want, want});
                        f.ops[1].a = ga;
                        sc.maps = MapsTally{};
                        uint32_t mb = sc.map_builds;
                        Canvas c(out.surface());
                        c.set_clip(kScreen);
                        frame_draw(f, c, src, sc);
                        const MapsTally& t = sc.maps;
                        printf("%s tally: inked %u solid %u mixed %u skipped %u repeat %u group builds %u, "
                               "map builds %u, frame fnv %016llx\n",
                               name, t.inked, t.solid, t.mixed, t.skipped, t.repeat, t.builds, sc.map_builds - mb,
                               (unsigned long long)zm_fnv(out));
                        if constexpr (std::is_same_v<LiveF, R565>) {
                            ZmFlat5 n = zm_flat5(f, 2, src, under);
                            printf("%s flat5: edge px %ld, calls %ld, calls with a table by m %ld\n", name, n.edge,
                                   n.calls, n.table);
                        }
                    }
                }
            }
        }
    };
    if (t16) {
        t16_rows();
        return;
    }

    int64_t ground = bench("zm ground", kPx, [&] {
        Canvas c(out.surface());
        c.ground(kScreen, tok::color_bg);
    });
    int64_t np_frame = 0;
    for (double deg : {20.0, 39.4, 60.0}) {
        f.reset(tok::color_bg, "zm", 0, 0, kFrameFull);
        zm_np_ops(f, np, zm_turn(deg, tok::motion_t7Hinge, tok::motion_t7Eye), 256, 1, 0, 1);
        snprintf(name, sizeof name, "zm subrect-ry frame %.1f deg", deg);
        int64_t t = zm_draw(name, f, out, src, sc);
        if (deg == 39.4)
            np_frame = t;
        snprintf(name, sizeof name, "subrect-ry %.1f deg parts", deg);
        zm_report(name, t - ground, {9.0, 4.0, 9.0});
    }
    printf("zm subrect-ry: %u row table builds, %u column table builds over the runs\n", sc.row_builds, sc.turn_builds);

    Rect pane{0, 0, std_px(home_lay().qp_w), h}, sliver{std_px(home_lay().qp_w), 0, w, h};
    f.reset(tok::color_bg, "zm", 0, 0, kFrameFull);
    Xform px20 = zm_turn(20, tok::qpEdge, tok::motion_t7Eye);
    for (int k = 0; k < 2; k++)
        if (Op* o = f.add(OpKind::Quad, (uint16_t)(60 + k))) {
            o->layer = (uint16_t)(2 + k);
            o->src = k ? sliver : pane;
            o->xf = px20;
            o->part = true;
        }
    zm_np_ops(f, np, zm_turn(39.4, tok::motion_t7Hinge, tok::motion_t7Eye), 256, 1, 0, 1);
    int64_t both = zm_draw("zm ry-pane frame with subrect-ry", f, out, src, sc);
    zm_report("ry-pane pane and home sliver", both - np_frame, {5.0, 2.0, 5.0});

    for (double s : {1.0, 1.11, 1.22})
        for (int a : {256, 128}) {
            f.reset(0x000000, "zm", 0, 0, kFrameFull);
            zm_np_ops(f, np, zm_zoom(s), a, 1, 1, 1, Blend::Copy);
            snprintf(name, sizeof name, "zm scaled-black %.2f a%d", s, a);
            zm_report(name + 3, zm_draw(name, f, out, src, sc), {8.0, 3.0, 8.0});
        }

    t16_rows();

    for (const auto& c : {std::make_pair("list", &list), std::make_pair("arrive", &arrive),
                          std::make_pair("menu", &menu), std::make_pair("home", &home)}) {
        long zero = 0, full = 0, part = 0;
        for (uint8_t m : c.second->mask) {
            zero += m == 0;
            full += m == 255;
            part += m != 0 && m != 255;
        }
        double n = (double)std::max<size_t>(1, c.second->mask.size());
        printf("zm census %s: mask 0 %.1f %%, 255 %.1f %%, partial %.1f %%\n", c.first, 100.0 * zero / n,
               100.0 * full / n, 100.0 * part / n);
    }
    int pitch = h / 9;
    src.grad.resize((size_t)h);
    int gtop = alpha256(tok::pageSurface_alphaTop);
    for (int y = 0; y < h; y++)
        src.grad[(size_t)y] = blend_px(tok::color_bg, tok::accent_default, gtop - gtop * y / std::max(1, h));
    src.head = Rect{0, 0, w, std::min(h, std_px(tok::pivotTop))};
    src.head_ink = Rect{w / 12, src.head.y1 / 4, w / 12 + w * 2 / 3, src.head.y1 / 4 + std::max(6, src.head.y1 / 2)};
    src.head_cov = zk_glyphs(src.head_ink.x1 - src.head_ink.x0, src.head_ink.y1 - src.head_ink.y0);
    src.refs[4].gen = src.refs[5].gen = 1;
    int64_t build = bench("zm rowmap-linear leave build", kPx, [&] { table_land(sc, src.refs[4], 0, 0, h); });
    table_land(sc, src.refs[5], 0, 0, h);
    printf("zm rowmap tables: list layer build %.2f ms, %zu bytes held over both layers\n", build / 1e6,
           table_bytes(sc));
    enum class Zoom { App, List, Arrive, Odd, Gradient };
    auto zoom_ops = [&](double s, int a, Zoom k) {
        f.reset(tok::color_bg, "zm", 0, 0, kFrameFull);
        if (k == Zoom::Gradient)
            if (Op* o = f.add(OpKind::Strip, 15)) {
                o->layer = kZmStrip;
                o->src = kScreen;
            }
        for (int i = 0; i < 9 && k != Zoom::Arrive; i++)
            if (Op* o = f.add(OpKind::Quad, (uint16_t)(16 + i))) {
                o->layer = 4;
                o->src = Rect{0, i * pitch, w, std::min(h, (i + 1) * pitch)};
                o->xf = zm_zoom(s);
                o->a = a;
                o->part = true;
            }
        if (k != Zoom::Arrive)
            if (Op* o = f.add(OpKind::Paint, kZmHead))
                o->src = o->bounds = src.head;
        for (int i = 0; i < 9 && k != Zoom::List; i++)
            if (Op* o = f.add(OpKind::Quad, (uint16_t)(28 + i))) {
                o->layer = 5;
                o->src = Rect{0, i * pitch, w, std::min(h, (i + 1) * pitch)};
                o->xf = Xform::at(fx_int(w / 12 + (k == Zoom::Odd ? 1 : 0)), 0);
                o->a = 256 - a / 2;
            }
    };
    for (double s : {1.0, 1.05, 1.1})
        for (int a : {256, 160}) {
            const struct {
                Zoom k;
                const char* tail;
                bool fuse, target;
            } lines[] = {{Zoom::App, "", true, true},
                         {Zoom::App, " separate", false, true},
                         {Zoom::List, " list only", true, false},
                         {Zoom::Arrive, " arriving only", true, false},
                         {Zoom::Odd, " odd", true, true},
                         {Zoom::Gradient, " over gradient", true, true}};
            for (const auto& l : lines) {
                zoom_ops(s, a, l.k);
                sc.fuse = l.fuse;
                uint32_t fused = sc.fused_rows;
                snprintf(name, sizeof name, "zm rowmap-zoom %.2f a%d%s", s, a, l.tail);
                int64_t t = zm_draw(name, f, out, src, sc);
                sc.fuse = board::kFuseRows;
                if (l.target)
                    zm_report(name + 3, t, {7.0, 3.0, 9.0});
                else
                    zm_report(name + 3, t, {0, 0, 0});
                printf("zm rowmap-zoom %.2f a%d%s: %u fused rows over the runs\n", s, a, l.tail,
                       sc.fused_rows - fused);
            }
        }
    printf("zm rowmap-zoom: %u map builds over the runs\n", sc.map_builds);
    auto linear_ops = [&](double s, int a, bool gradient) {
        f.reset(tok::color_bg, "zm", 0, 0, kFrameFull);
        if (gradient)
            if (Op* o = f.add(OpKind::Strip, 15)) {
                o->layer = kZmStrip;
                o->src = kScreen;
            }
        for (int i = 0; i < 9; i++)
            if (Op* o = f.add(OpKind::Quad, (uint16_t)(16 + i))) {
                o->layer = 4;
                o->src = Rect{0, i * pitch, w, std::min(h, (i + 1) * pitch)};
                o->xf = zm_zoom(s);
                o->a = a;
                o->part = true;
                o->sample = Sample::Linear;
            }
    };
    for (double s : {0.79, 0.9, 0.99})
        for (int a : {256, 160}) {
            linear_ops(s, a, false);
            uint32_t served = sc.table_rows;
            snprintf(name, sizeof name, "zm rowmap-linear %.2f a%d", s, a);
            zm_report(name + 3, zm_draw(name, f, out, src, sc), {7.0, 3.0, 9.0});
            printf("zm rowmap-linear %.2f a%d: %u rows served from the table over the runs\n", s, a,
                   sc.table_rows - served);
            sc.use_tables = false;
            snprintf(name, sizeof name, "zm rowmap-linear %.2f a%d no tables", s, a);
            zm_report(name + 3, zm_draw(name, f, out, src, sc), {0, 0, 0});
            sc.use_tables = true;
            linear_ops(s, a, true);
            snprintf(name, sizeof name, "zm rowmap-linear %.2f a%d over gradient", s, a);
            zm_report(name + 3, zm_draw(name, f, out, src, sc), {7.0, 3.0, 9.0});
        }
    for (double s : {0.88, 0.96})
        for (int a : {256, 160}) {
            linear_ops(s, a, false);
            snprintf(name, sizeof name, "zm rowmap-linear %.2f a%d leave", s, a);
            zm_report(name + 3, zm_draw(name, f, out, src, sc), {7.0, 3.0, 9.0});
        }
    {
        Layer albums;
        zk_page(albums, 0);
        src.refs.push_back(zm_ref(albums, LayerFmt::Masked));
        uint16_t id = (uint16_t)(src.refs.size() - 1);
        for (double s : {0.85, 0.95, 0.99})
            for (int a : {256, 128}) {
                f.reset(tok::color_bg, "zm", 0, 0, kFrameFull);
                if (Op* o = f.add(OpKind::Quad, 50)) {
                    o->layer = id;
                    o->src = kScreen;
                    o->xf = zm_zoom(s);
                    o->a = a;
                    o->part = true;
                }
                snprintf(name, sizeof name, "zm grid-zoom %.2f a%d", s, a);
                zm_report(name + 3, zm_draw(name, f, out, src, sc) - ground, {8.0, 3.0, 0});
            }
        src.refs.pop_back();
    }

    int slices = std::max(1, tok::motion_npSlices >> kFxBits);
    Layer band_np, band_page;
    std::vector<uint8_t> line = zk_glyphs(w * 2 / 3, std::max(6, pitch * 2 / 5));
    int line_h = std::max(6, pitch * 2 / 5);
    f.reset(tok::color_bg, "zm", 0, 0, kFrameFull);
    if (Op* o = f.add(OpKind::Quad, 4)) {
        o->layer = 6;
        o->src = kScreen;
    }
    int64_t leave = zm_draw("zm band-render leave compose", f, out, src, sc);
    for (int i = 0; i < slices; i++) {
        Rect band{0, h * i / slices, w, h * (i + 1) / slices};
        snprintf(name, sizeof name, "zm band-render np band %d of %d", i + 1, slices);
        int64_t nb = bench(name, kPx, [&] {
            Canvas c(band_np);
            c.set_clip(band);
            np.paint(c);
        });
        snprintf(name, sizeof name, "zm band-render page band %d of %d", i + 1, slices);
        int64_t pb = bench(name, kPx, [&] {
            Canvas c(band_page);
            c.set_clip(band);
            c.ground(band, tok::color_bg);
            for (int y = 0; y < h; y += pitch)
                if (y < band.y1 && y + pitch > band.y0)
                    c.coverage(line.data(), w * 2 / 3, line_h, w / 12, y + pitch / 8, 0xFFFFFF, 256);
        });
        snprintf(name, sizeof name, "band-render np band %d with the leave", i + 1);
        zm_report(name, nb + leave, {14.80, 0, 14.80});
        snprintf(name, sizeof name, "band-render np band %d", i + 1);
        zm_report(name, nb, {0, 8.0, 0});
        snprintf(name, sizeof name, "band-render page band %d with the leave", i + 1);
        zm_report(name, pb + leave, {14.80, 0, 14.80});
        snprintf(name, sizeof name, "band-render page band %d", i + 1);
        zm_report(name, pb, {0, 8.0, 0});
    }
    printf("zm band-render: synthetic bands (ground, art rows, token text rows), not np_band or move_slice\n");

    {
        PlateSet ps;
        Layer pl;
        std::copy(ps.mask.begin(), ps.mask.end(), pl.mask.begin());
        Buffer under, cache;
        for (auto& p : under.pix)
            p = LiveF::pack(rnd() & 0xFFFFFF);
        int sa = 205;
        Surface us = under.surface(), os = out.surface(), cs = cache.surface();
        scrim(us, cs, 0x000000, sa);
        Hom ph = Hom::of(ps.h);
        Rect ink;
        for (const Rect& b : ps.boxes)
            ink = ink.unite(xform_bounds(Xform::homography(&ph), b).intersect(kScreen));
        auto boxes = [&] {
            for (int i = 0; i < PlateSet::kPlate; i++)
                coverage_homography(pl.surface(), pl.mask.data(), os, ps.boxes[i], ps.h, 0xFFFFFF, ps.alpha[i], false,
                                    true);
            for (int i = PlateSet::kPlate; i < PlateSet::kPlate + PlateSet::kFlat; i++)
                coverage_rect(pl.surface(), pl.mask.data(), ps.boxes[i], os, os.rect(), kOne, 0, 0, 0xFFFFFF,
                              ps.alpha[i]);
        };
        int64_t f0 = bench("zm plate-forms scrim + boxes bilinear", kPx, [&] {
            scrim(us, os, 0x000000, sa);
            boxes();
        });
        int64_t f1 = bench("zm plate-forms cached scrim + boxes", kPx, [&] {
            for (int y = ink.y0; y < ink.y1; y++)
                copy_px(os.px + os.index(ink.x0, y), cs.px + cs.index(ink.x0, y), ink.x1 - ink.x0);
            boxes();
        });
        zm_report("plate-forms form 3 frame", f0, {14.80, 15.68, 14.80});
        zm_report("plate-forms forms 1 and 3 frame", f1, {14.80, 15.68, 14.80});
        double inv[9];
        HomographyFx hf;
        long segs = 0, splits = 0, lit = 0, area = 0;
        std::vector<int> us16((size_t)w + kHomSpan), vs16((size_t)w + kHomSpan);
        if (mat3_invert(ps.h, inv) && homography_fx(inv, hf))
            for (const Rect& b : ps.boxes) {
                Rect pb = xform_bounds(Xform::homography(&ph), b).intersect(kScreen);
                if (pb.empty())
                    continue;
                int ax = pb.x0 & ~(kHomSpan - 1), n = pb.x1 - ax;
                for (int y = pb.y0; y < pb.y1; y++) {
                    splits += homography_span(hf, y, ax, n, us16.data(), vs16.data());
                    segs += (n + kHomSpan - 1) / kHomSpan;
                }
                for (int y = b.y0; y < b.y1; y++)
                    for (int x = b.x0; x < b.x1; x++) {
                        area++;
                        lit += ps.mask[(size_t)y * w + x] != 0;
                    }
            }
        printf("zm plate-forms: %s at %.2f deg, %ld of %ld spans split (%.1f %%), ink %ld of %ld box px (%.1f %%), "
               "forms 2 and 4 land with the plate's own branch\n",
               board::kName, ps.deg, splits, segs, segs ? 100.0 * splits / segs : 0.0, lit, area,
               area ? 100.0 * lit / area : 0.0);
    }

    {
        Canvas dc(dialog);
        dc.ground(kScreen, tok::color_bg);
        Rect panel{w / 10, h / 3, w * 9 / 10, h * 2 / 3};
        dc.fill(panel, 0x1F1F1F);
        zk_text(dc, panel.x0 + w / 20, panel.y0 + h / 30, (panel.x1 - panel.x0) * 3 / 4, std::max(6, h / 30), 0xFFFFFF);
        Canvas gc(grid);
        gc.ground(kScreen, tok::color_bg);
        int cell = w / 4;
        std::vector<Rect> borders;
        for (int r = 0; r < h / cell; r++)
            for (int k = 0; k < 4; k++) {
                Rect cr{k * cell + 2, r * cell + 2, (k + 1) * cell - 2, (r + 1) * cell - 2};
                zk_text(gc, cr.x0 + cell / 4, cr.y0 + cell / 4, cell / 2, cell / 2, 0xFFFFFF);
                borders.push_back(Rect{cr.x0, cr.y0, cr.x1, cr.y0 + 2});
            }
        src.refs.push_back(zm_ref(dialog, LayerFmt::Masked));
        src.refs.push_back(zm_ref(grid, LayerFmt::Masked));
        src.lists = {borders};
        uint16_t dlg = (uint16_t)(src.refs.size() - 2), grd = (uint16_t)(src.refs.size() - 1);
        int sheet = alpha256(tok::motion_sheetScrim), dim = alpha256(tok::motion_dialogScrim);
        auto under_ops = [&](int a) {
            f.reset(tok::color_bg, "zm", 0, 0, kFrameFull);
            if (Op* o = f.add(OpKind::Quad, 80)) {
                o->layer = 6;
                o->src = kScreen;
            }
            if (Op* o = f.add(OpKind::Fill, 81)) {
                o->src = kScreen;
                o->a = a;
            }
        };
        struct Form {
            const char* name;
            int scrim;
            std::function<void()> ops;
        };
        int top = h / 2;
        auto t12_rows = [&](int x) {
            for (int i = 0; i < 6; i++)
                if (Op* o = f.add(OpKind::Quad, (uint16_t)(83 + i))) {
                    o->layer = 7;
                    o->src = Rect{0, i * pitch, w, (i + 1) * pitch};
                    o->xf = Xform::at(fx_int(x), fx_int(top + i * pitch / 2 - i * pitch));
                    o->a = 192;
                }
        };
        auto t12_panel = [&] {
            if (Op* o = f.add(OpKind::Fill, 82)) {
                o->src = Rect{0, top + (h - top) / 4, w, h};
                o->rgb = 0x1F1F1F;
            }
        };
        const Form forms[] = {
            {"overlay-ops t12 grow", sheet / 2,
             [&] {
                 t12_panel();
                 t12_rows(0);
             }},
            {"overlay-ops t12 grow odd", sheet / 2,
             [&] {
                 t12_panel();
                 t12_rows(1);
             }},
            {"overlay-ops t13 slide", dim / 2,
             [&] {
                 if (Op* o = f.add(OpKind::Quad, 90)) {
                     o->layer = dlg;
                     o->src = kScreen;
                     o->xf = Xform::at(0, fx_int(h / 12));
                     o->a = 200;
                 }
             }},
            {"overlay-ops jump open", sheet * 3 / 4,
             [&] {
                 if (Op* o = f.add(OpKind::Quad, 91)) {
                     o->layer = grd;
                     o->src = kScreen;
                     o->xf = Xform::at(0, fx_int(h / 10));
                     o->a = 220;
                 }
                 if (Op* o = f.add(OpKind::Fill, 92)) {
                     o->layer = 1;
                     o->src = kScreen;
                     o->rgb = 0x808080;
                     o->a = 200;
                 }
             }},
            {"overlay-ops jump close", sheet / 4, [&] {
                 if (Op* o = f.add(OpKind::Quad, 91)) {
                     o->layer = grd;
                     o->src = kScreen;
                     o->xf = Xform::at(0, -fx_int(h / 14));
                     o->a = 96;
                 }
             }}};
        for (size_t k = 0; k < std::size(forms); k++) {
            const Form& fm = forms[k];
            int step = 0;
            under_ops(fm.scrim);
            fm.ops();
            snprintf(name, sizeof name, "zm %s motion", fm.name);
            int64_t moving = zm_draw(name, f, out, src, sc, kScreen, [&] { f.ops[1].a = fm.scrim + (step++ & 1); });
            f.ops[1].a = fm.scrim;
            snprintf(name, sizeof name, "zm %s rest", fm.name);
            int64_t rest = zm_draw(name, f, out, src, sc);
            bool fused = sc.scrim_seen.page == page.surface().px;
            snprintf(name, sizeof name, "%s frame", fm.name);
            zm_report(name, moving, {14.80, 15.68, 14.80});
            snprintf(name, sizeof name, "%s at rest", fm.name);
            zm_report(name, rest, {14.80, 15.68, 14.80});
            printf("zm %s: page and scrim fused %s, cache builds %u hits %u\n", fm.name, fused ? "yes" : "no",
                   sc.scrim_builds, sc.scrim_hits);
            if (k == 0)
                zm_report("overlay-ops t12 scrim panel and rows", moving, {10.0, 0, 10.0});
        }
        f.reset(tok::color_bg, "zm", 0, 0, kFrameFull);
        t12_rows(0);
        zm_report("overlay-ops t12 rows only", zm_draw("zm overlay-ops t12 rows only", f, out, src, sc), {0, 0, 0});
    }

    {
        PlateSet ps;
        Layer vpage, plate;
        for (auto& p : vpage.buf.pix)
            p = LiveF::pack(rnd() & 0xFFFFFF);
        std::copy(ps.mask.begin(), ps.mask.end(), plate.mask.begin());
        LayerRef pr, cr;
        pr.s = vpage.surface();
        pr.key = tok::color_black;
        pr.fmt = LayerFmt::Opaque;
        cr.s = plate.surface();
        cr.mask = plate.mask.data();
        cr.fmt = LayerFmt::Cover;
        src.refs.push_back(pr);
        src.refs.push_back(cr);
        const uint16_t vp = (uint16_t)(src.refs.size() - 2), pp = (uint16_t)(src.refs.size() - 1);
        src.logged = vp;
        src.log.clear();
        double h2[9];
        std::copy(ps.h, ps.h + 9, h2);
        h2[2] += 3;
        const int sa = alpha256(tok::scrim_overlay_alpha);
        const Rect times{0, px(tok::npProgressY), px(fx_int(60)),
                         std::min(h, px(tok::npProgressY + tok::npTimeBaseline) + 3)};
        uint32_t pv = 1;
        auto page_step = [&](Rect r) {
            Canvas c(vpage.surface());
            c.fill(r, rnd() & 0xFFFFFF);
            src.log.add(pv, pv + 1, r);
            pv++;
        };
        struct VolState {
            int tilt = 0, cross = 0;
        };
        auto vol_ops = [&](Frame& fr, uint32_t flags, const VolState& st) {
            fr.reset(tok::color_black, "vol", 0, 0, flags);
            if (Op* o = fr.add(OpKind::Quad, 1)) {
                o->layer = vp;
                o->src = kScreen;
                o->version = pv;
            }
            if (Op* o = fr.add(OpKind::Fill, 2)) {
                o->src = kScreen;
                o->rgb = tok::color_black;
                o->a = sa;
            }
            const Hom* hm = st.tilt ? fr.homography(st.tilt > 0 ? ps.h : h2) : nullptr;
            for (int i = 0; i < PlateSet::kPlate + PlateSet::kFlat; i++)
                if (!ps.boxes[i].empty())
                    if (Op* o = fr.add(OpKind::Quad, (uint16_t)(3 + i))) {
                        o->layer = pp;
                        o->src = ps.boxes[i];
                        o->rgb = 0xFFFFFF;
                        o->a = ps.alpha[i];
                        o->version = 1;
                        if (hm && i < PlateSet::kPlate) {
                            o->xf = Xform::homography(hm);
                            o->sample = Sample::Linear;
                        } else if (i > PlateSet::kPlate && st.cross) {
                            o->xf = Xform::at(fx_int(st.cross), 0);
                            o->a = ps.alpha[i] * (8 - st.cross) / 8;
                        }
                    }
        };
        auto frames = std::make_unique<Frame[]>(2);
        auto vol_form = [&](const char* form, const char* const* phases,
                            const std::function<int(int, VolState&)>& step) {
            for (bool full : {true, false}) {
                FrameScratch vs;
                std::vector<int64_t> t[2];
                uint32_t direct = 0, built = 0, copied = 0, runs = 0;
                for (int run = 0; run < kRuns + 4; run++) {
                    VolState st;
                    int phase = step(run, st);
                    Frame& fr = frames[run & 1];
                    vol_ops(fr, full ? kFrameFull : 0, st);
                    Rect clip = full || run == 0 ? kScreen : frame_damage(frames[(run + 1) & 1], fr, src);
                    uint32_t d0 = vs.scrim_rows_direct, b0 = vs.scrim_rows_built, c0 = vs.scrim_rows_copied;
                    Canvas c(out.surface());
                    c.set_clip(clip);
                    int64_t a = now_ns();
                    frame_draw(fr, c, src, vs);
                    int64_t d = now_ns() - a;
                    if (run < 4)
                        continue;
                    t[phase].push_back(d);
                    direct += vs.scrim_rows_direct - d0;
                    built += vs.scrim_rows_built - b0;
                    copied += vs.scrim_rows_copied - c0;
                    runs++;
                }
                for (int ph = 0; ph < 2; ph++) {
                    if (t[ph].empty())
                        continue;
                    std::sort(t[ph].begin(), t[ph].end());
                    int64_t med = t[ph][t[ph].size() / 2];
                    snprintf(name, sizeof name, "vol %s %s%s%s", form, full ? "full" : "damage", phases ? " " : "",
                             phases ? phases[ph] : "");
                    printf("zm %-30s p50 %7.2f ms  min %7.2f ms  max %7.2f ms over %zu runs\n", name, med / 1e6,
                           t[ph].front() / 1e6, t[ph].back() / 1e6, t[ph].size());
                    zm_report(name, med, {0, 0, 0});
                }
                printf("zm vol %s %s: scrim rows per run direct %.1f built %.1f copied %.1f\n", form,
                       full ? "full" : "damage", runs ? (double)direct / runs : 0.0, runs ? (double)built / runs : 0.0,
                       runs ? (double)copied / runs : 0.0);
                fflush(stdout);
            }
        };
        vol_form("tick", nullptr, [&](int, VolState&) {
            page_step(times);
            return 0;
        });
        vol_form("cross", nullptr, [&](int run, VolState& st) {
            st.cross = run & 1 ? 4 : 2;
            return 0;
        });
        vol_form("behind", nullptr, [&](int, VolState&) {
            page_step(kScreen);
            return 0;
        });
        const char* const after[] = {"copy", "after"};
        vol_form("after", after, [&](int run, VolState& st) {
            st.cross = run & 1 ? 4 : 2;
            if (run & 1)
                return 1;
            page_step(kScreen);
            return 0;
        });
        vol_form("tilt", nullptr, [&](int run, VolState& st) {
            st.tilt = run & 1 ? 1 : -1;
            return 0;
        });
        printf("zm vol forms: the HUD's page, scrim and plate parts from the vol tokens as PlateSet builds them, full "
               "is kFrameFull over the whole clip, damage the diff's clip; no presenter, no App work\n");
    }
}

constexpr ZmTarget kZmFrame{14.80, 15.68, 14.80};

void zm_print_ops(const char* name, const Frame& f)
{
    std::string s;
    char b[64];
    for (int i = 0; i < f.n; i++) {
        const Op& o = f.ops[i];
        snprintf(b, sizeof b, " %c%d a%d s%.3f", "QFSGEP"[(int)o.kind], o.layer, o.a, o.xf.scale / 65536.0);
        s += b;
    }
    printf("%s ops:%s\n", name, s.c_str());
}

void zm_print_share(const char* name, const Layer& l)
{
    ZmShare s = zm_share(l.mask.data(), l.mask.size());
    printf("zm census %s: mask 0 %d %%, partial %d %%, 255 %d %%\n", name, s.zero, s.part, s.full);
}

void zm_dilate_ref(const Coverage& src, int r, Coverage& out)
{
    out = src;
    if (src.w <= 0 || src.h <= 0 || r <= 0)
        return;
    int w = src.w, h = src.h;
    std::vector<uint8_t> a((size_t)w * h), b((size_t)w * h);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++)
            a[(size_t)y * w + x] = src.rot[src.index(x, y)];
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            uint8_t m = 0;
            for (int i = std::max(0, x - r); i <= std::min(w - 1, x + r); i++)
                m = std::max(m, a[(size_t)y * w + i]);
            b[(size_t)y * w + x] = m;
        }
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            uint8_t m = 0;
            for (int i = std::max(0, y - r); i <= std::min(h - 1, y + r); i++)
                m = std::max(m, b[(size_t)i * w + x]);
            out.rot[out.index(x, y)] = m;
        }
}

void zm_glow_ref(const Coverage& src, int grow, Coverage& out, int reach)
{
    int w = src.w + 2 * grow, h = src.h + 2 * grow;
    out.w = w;
    out.h = h;
    out.rot.assign((size_t)std::max(0, w) * std::max(0, h), 0);
    if (src.w <= 0 || grow <= 0)
        return;
    std::vector<uint8_t> a((size_t)w * h, 0), b((size_t)w * h, 0);
    for (int y = 0; y < src.h; y++)
        for (int x = 0; x < src.w; x++)
            a[(size_t)(y + grow) * w + x + grow] = src.rot[src.index(x, y)];
    auto pass = [&](const std::vector<uint8_t>& in, std::vector<uint8_t>& to, int r, int len, int lines, size_t step,
                    size_t line) {
        int n = 2 * r + 1;
        for (int l = 0; l < lines; l++) {
            const uint8_t* sp = in.data() + (size_t)l * line;
            uint8_t* dp = to.data() + (size_t)l * line;
            int sum = 0;
            for (int i = 0; i < std::min(r, len); i++)
                sum += sp[(size_t)i * step];
            for (int i = 0; i < len; i++) {
                if (i + r < len)
                    sum += sp[(size_t)(i + r) * step];
                if (i - r - 1 >= 0)
                    sum -= sp[(size_t)(i - r - 1) * step];
                dp[(size_t)i * step] = (uint8_t)((sum + n / 2) / n);
            }
        }
    };
    for (int k = 0; k < 3; k++) {
        int r = reach > 0 ? (reach + 2 - k) / 3 : std::max(1, grow / 3);
        if (r <= 0)
            continue;
        pass(a, b, r, w, h, 1, (size_t)w);
        pass(b, a, r, h, w, (size_t)w, 1);
    }
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++)
            out.rot[out.index(x, y)] = a[(size_t)y * w + x];
}

void zm_glow_lines()
{
    ZmGlow g = zm_glow_box();
    Coverage src, dil, out, rdil, rout;
    src.w = g.w;
    src.h = g.h;
    src.rot.assign((size_t)g.w * g.h, 0);
    int iw = std::max(1, g.text_w - 2), ih = std::max(1, g.text_h - 2);
    std::vector<uint8_t> ink = zk_glyphs(iw, ih);
    for (int y = 0; y < ih; y++)
        for (int x = 0; x < iw; x++)
            src.rot[src.index(x + g.dilate + 1, y + g.dilate + 1)] = ink[(size_t)y * iw + x];
    int pass = (g.w + 2 * g.grow) * (g.h + 2 * g.grow);
    printf("zm glow build: board %s, home item box %dx%d, dilate %d, grow %d, %d px a pass\n", board::kName, g.w, g.h,
           g.dilate, g.grow, pass);
    int64_t t = bench("zm glow build", pass, [&] {
        dilate_coverage(src, g.dilate, dil);
        glow_coverage(dil, g.grow, out, 0, g.grow);
    });
    zm_report("glow build", t, kZmFrame);
    int64_t r = bench("zm glow build ref", pass, [&] {
        zm_dilate_ref(src, g.dilate, rdil);
        zm_glow_ref(rdil, g.grow, rout, g.grow);
    });
    zm_report("glow build ref", r, kZmFrame);
    printf("zm glow build: the kernel mask and the ref mask %s (%dx%d)\n", out.rot == rout.rot ? "equal" : "DIFFER",
           out.w, out.h);
    int pd = px(tok::pressGlowDilate), pg = px(tok::pressGlow), th = kPortraitW * 18 / 100;
    const struct {
        const char* name;
        int w, h, d, grow, reach;
    } boxes[] = {{"long title", kPortraitW * 11 / 20, th, pd, pg, pg},
                 {"narrow", 3, th, pd, pg, pg},
                 {"low", th, 2, pd, pg, pg},
                 {"grow 1", 9, 7, 1, 1, 1},
                 {"no reach", g.text_w, g.text_h, g.dilate, g.grow, 0},
                 {"wide blur", g.text_w, g.text_h, 2, 60, 60}};
    for (const auto& b : boxes) {
        src.w = b.w + 2 * b.d;
        src.h = b.h + 2 * b.d;
        src.rot.assign((size_t)src.w * src.h, 0);
        ink = zk_glyphs(b.w, b.h);
        for (int y = 0; y < b.h; y++)
            for (int x = 0; x < b.w; x++)
                src.rot[src.index(x + b.d, y + b.d)] = ink[(size_t)y * b.w + x];
        auto build = [&] {
            dilate_coverage(src, b.d, dil);
            glow_coverage(dil, b.grow, out, 0, b.reach);
        };
        build();
        zm_dilate_ref(src, b.d, rdil);
        zm_glow_ref(rdil, b.grow, rout, b.reach);
        printf("zm glow build %s: the kernel mask and the ref mask %s (%dx%d)\n", b.name,
               out.rot == rout.rot ? "equal" : "DIFFER", out.w, out.h);
        if (&b == boxes)
            zm_report("glow build long title", bench("zm glow build long title", out.w * out.h, build), kZmFrame);
    }
}

void zm_frame_glow_lines()
{
    char name[96];
    int d = px(tok::tileGlowDilate), g = px(tok::tileGlow), r = d + g, src = px(tok::boxInset - tok::boxLine / 2),
        hole = px(tok::boxInset + tok::boxLine / 2), n = 2 * std::max(src + r, hole) + 3;
    auto core = [&](Coverage& out) {
        Coverage s, dil;
        s.w = s.h = n + 2 * d;
        s.rot.assign((size_t)s.w * s.h, 0);
        for (int y = d + src; y < d + n - src; y++)
            for (int x = d + src; x < d + n - src; x++)
                s.rot[s.index(x, y)] = 255;
        dilate_coverage(s, d, dil);
        glow_coverage(dil, g, out, 0, g);
        for (int y = r + hole; y < r + n - hole; y++)
            for (int x = r + hole; x < r + n - hole; x++)
                out.rot[out.index(x, y)] = 0;
    };
    for (int side : {std_px(2 * tok::qpTile + tok::qpGutter), std_px(tok::qpTile)}) {
        Coverage c, out;
        int span = side + 2 * r;
        printf("zm frame glow: board %s, tile %d px, core %d px, reach %d px, %d px a pass\n", board::kName, side, n, r,
               span * span);
        snprintf(name, sizeof name, "zm frame glow %dx%d", side, side);
        int64_t t = bench(name, span * span, [&] {
            core(c);
            expand_coverage(c, span, span, out);
        });
        snprintf(name, sizeof name, "frame glow %dx%d", side, side);
        zm_report(name, t, kZmFrame);
    }
}

void zm_t16_first(Frame& f, Buffer& out, const FrameSources& src, Rect ring)
{
    constexpr int ns = 5;
    constexpr prof::Sec secs[ns] = {prof::Coverage, prof::FrameBlend, prof::BlendScaledMaps, prof::Ground, prof::Rest};
    constexpr const char* fmts[] = {"opaque", "masked", "mip", "cover", "edges", "solid"};
    constexpr const char* kinds[] = {"quad", "fill", "strip", "group", "end", "paint"};
    FrameScratch sc;
    zm_t16_ops(f, 33, true, true, ring);
    auto draw = [&] {
        Canvas c(out.surface());
        c.set_clip(kScreen);
        frame_draw(f, c, src, sc);
    };
    auto split = [&](const prof::Frame& p, int64_t* v) {
        int64_t in = 0;
        for (int i = 0; i < ns; i++) {
            v[i] = p.work.ns[secs[i]];
            in += v[i];
        }
        v[ns] = p.work_ns - in;
    };
    auto med = [](std::vector<int64_t> x) {
        std::sort(x.begin(), x.end());
        return x[x.size() / 2];
    };
    bool faults = prof::g_faults;
    prof::set_main();
    prof::set(true);
    prof::g_faults = true;
    prof::Frame p;
    int64_t v[ns + 1];
    prof::frame_begin_at(prof::mono_ns());
    int64_t t0 = now_ns();
    draw();
    int64_t first = now_ns() - t0;
    prof::frame_end_at(prof::mono_ns(), p);
    prof::g_faults = faults;
    uint32_t runs = sc.run_rows;
    split(p, v);
    std::string s;
    char b[160];
    long maj = p.majflt, mn = p.minflt;
    for (int i = 0; i < ns; i++) {
        const prof::Faults& x = p.work.flt[secs[i]];
        snprintf(b, sizeof b, ", %s %.2f ms maj %u min %u", prof::kSecName[secs[i]], v[i] / 1e6, x.maj, x.min);
        s += b;
        maj -= x.maj;
        mn -= x.min;
    }
    snprintf(b, sizeof b, ", other %.2f ms maj %ld min %ld", v[ns] / 1e6, maj, mn);
    s += b;
    printf("zm t16 33 first: %.2f ms%s; the draw maj %ld min %ld vcsw %ld ivcsw %ld\n", first / 1e6, s.c_str(),
           p.majflt, p.minflt, p.nvcsw, p.nivcsw);
    std::vector<int64_t> tot, sec[ns + 1];
    for (int r = 0; r < kRuns; r++) {
        prof::frame_begin_at(prof::mono_ns());
        int64_t a = now_ns();
        draw();
        tot.push_back(now_ns() - a);
        prof::frame_end_at(prof::mono_ns(), p);
        split(p, v);
        for (int i = 0; i <= ns; i++)
            sec[i].push_back(v[i]);
    }
    prof::set(false);
    s.clear();
    for (int i = 0; i <= ns; i++) {
        snprintf(b, sizeof b, ", %s %.2f ms", i < ns ? prof::kSecName[secs[i]] : "other", med(sec[i]) / 1e6);
        s += b;
    }
    printf("zm t16 33 steady: p50 of %d runs %.2f ms%s\n", kRuns, med(tot) / 1e6, s.c_str());
    for (int i = 0; i < f.n; i++) {
        const Op& o = f.ops[i];
        LayerRef l;
        bool has = o.kind == OpKind::Quad && src.layer(o.layer, l);
        const char* path = o.kind == OpKind::Fill     ? "fill"
                           : !has                     ? "painted"
                           : l.fmt == LayerFmt::Cover ? "Coverage"
                           : o.part && l.mask         ? "maps"
                           : i < 2 && runs            ? "ground run"
                                                      : "FrameBlend";
        printf("zm t16 33 op %d: %s layer %d fmt %s scale %.3f px %ld a %d, %s\n", i, kinds[(int)o.kind], o.layer,
               has ? fmts[(int)l.fmt] : "none", o.xf.scale / 65536.0,
               (long)(o.src.x1 - o.src.x0) * (o.src.y1 - o.src.y0), o.a, path);
    }
    fflush(stdout);
}

void zm_wake_lines()
{
    char name[96];
    ZmSceneSrc src;
    Layer np;
    std::vector<Rect> rings;
    zm_np_layer(np, &rings);
    src.put(kZsNp, np, LayerFmt::Masked);
    src.slots[kZsNp].gen = 1;
    ImageT<X888, LiveL> xa, xb;
    zm_np_photo(xa, 3);
    zm_np_photo(xb, 4);
    int shade[kPortraitH];
    zm_np_shade(shade, 0);
    Image ga, gb;
    zm_np_frame(xa, ga, shade);
    zm_np_frame(xb, gb, shade);
    src.put(kZsGround, ga);
    src.put(kZsFrame, gb);
    src.slots[kZsGround].keyed = src.slots[kZsFrame].keyed = false;
    Coverage back;
    ring_coverage(px(tok::npBackRing), std::max(1, px(tok::npBackRingStroke)), back);
    Rect ring = rings.empty() ? Rect{} : rings[0];
    Layer ringl(std::max(1, ring.x1 - ring.x0), std::max(1, ring.y1 - ring.y0));
    {
        Canvas rc(ringl);
        rc.ground(rc.bound(), tok::color_bg);
        rc.coverage(back.rot.data(), back.w, back.h, px(tok::npBackRingX) - ring.x0, px(tok::npBackRingY) - ring.y0,
                    0xFFFFFF, 256);
    }
    src.put(kZsRing, ringl, LayerFmt::Cover, ring.x0, ring.y0);
    zm_print_share("wake np", np);
    printf("zm census wake grounds: key share %d %% and %d %%\n", zm_key_share(src.slots[kZsGround].s, tok::color_bg),
           zm_key_share(src.slots[kZsFrame].s, tok::color_bg));
    Buffer out;
    FrameScratch sc;
    auto fr = std::make_unique<Frame>();
    Frame& f = *fr;
    zm_t16_first(f, out, src, ring);
    const struct {
        ZmWakeForm form;
        const char* tail;
    } forms[] = {{ZmWakeForm::Device, ""},
                 {ZmWakeForm::GroundOnly, " ground only"},
                 {ZmWakeForm::BothPartial, " both partial"},
                 {ZmWakeForm::BandsOnly, " bands only"},
                 {ZmWakeForm::BlurOff, " blur off"}};
    for (int ms : {80, 160, 240, 330})
        for (const auto& fm : forms) {
            zm_wake_ops(f, ms, fm.form);
            snprintf(name, sizeof name, "zm wake %d%s", ms, fm.tail);
            zm_report(name + 3, zm_draw(name, f, out, src, sc), kZmFrame);
            if (fm.form == ZmWakeForm::Device)
                zm_print_ops(name, f);
        }
    for (int ms : {60, 150, 240, 295})
        for (int k = 0; k < 5; k++) {
            zm_t16_ops(f, ms, k != 2, k != 1, ring, k != 3, k == 4);
            snprintf(name, sizeof name, "zm t16 %d%s", ms,
                     k == 1   ? " ground only"
                     : k == 2 ? " parts only"
                     : k == 3 ? " blur off"
                     : k == 4 ? " art"
                              : "");
            zm_report(name + 3, zm_draw(name, f, out, src, sc, kScreen, {}, k < 2),
                      k == 4 ? ZmTarget{0, 0, 0} : kZmFrame);
            if (k == 0)
                zm_print_ops(name, f);
        }
    for (int ms : {60, 150, 240, 295, 300}) {
        zm_t16_ops(f, ms, true, true, ring);
        snprintf(name, sizeof name, "zm t16 %d", ms);
        zm_five(name, f, out, src, sc);
    }
    for (int ms : {80, 160, 240, 330}) {
        zm_wake_ops(f, ms, ZmWakeForm::Device);
        snprintf(name, sizeof name, "zm wake %d", ms);
        zm_five(name, f, out, src, sc);
    }
}

uint32_t zm_scan_walk(const Frame& f, const FrameSources& src, FrameScratch& sc, Buffer& out)
{
    uint32_t sum = 0;
    Surface d = out.surface();
    std::vector<int> mx((size_t)d.w), my((size_t)d.h), lo;
    for (int i = 0; i < f.n; i++) {
        const Op& q = f.ops[i];
        LayerRef l;
        if (q.kind != OpKind::Quad || !q.part || !src.layer(q.layer, l) || l.fmt != LayerFmt::Masked)
            continue;
        InkGroups* g = groups_of(sc, l);
        Rect s = q.src.intersect(Rect{l.ox, l.oy, l.ox + l.s.w, l.oy + l.s.h});
        Rect p{s.x0 - l.ox, s.y0 - l.oy, s.x1 - l.ox, s.y1 - l.oy};
        if (!g || p.empty())
            continue;
        scale_taps(mx.data(), d.w, q.xf.x + q.xf.scale * l.ox, q.xf.scale);
        scale_taps(my.data(), d.h, q.xf.y + q.xf.scale * l.oy, q.xf.scale);
        lo.assign((size_t)(p.x1 - p.x0 + 1), d.w);
        for (int e = p.x0, x = 0; e <= p.x1; e++) {
            while (x < d.w && mx[(size_t)x] < e)
                x++;
            lo[(size_t)(e - p.x0)] = x;
        }
        for (int y = 0; y < d.h; y++) {
            int j = my[(size_t)y];
            if (j < p.y0 || j >= p.y1)
                continue;
            if (!g->built[(size_t)j])
                ink_groups_row(*g, j);
            const uint32_t* ink = g->ink(j);
            const Pix* t = l.s.px + l.s.index(0, j);
            const Pix* r = d.px + d.index(0, y);
            for (int k = p.x0 >> 2; k < (p.x1 + 3) >> 2; k++) {
                if (!(ink[k >> 5] >> (k & 31) & 1))
                    continue;
                int x0 = lo[(size_t)(std::max(4 * k, p.x0) - p.x0)];
                int x1 = lo[(size_t)(std::min(4 * k + 4, p.x1) - p.x0)];
                for (int x = x0; x < x1; x++)
                    sum += (uint32_t)(r[x] ^ t[mx[(size_t)x]]);
            }
        }
    }
    return sum;
}

void zm_saver_lines()
{
    char name[96];
    ZmSceneSrc src;
    Layer np;
    std::vector<Rect> rings;
    zm_np_layer(np, &rings);
    src.put(kZsNp, np, LayerFmt::Masked);
    src.slots[kZsNp].gen = 1;
    Coverage back;
    ring_coverage(px(tok::npBackRing), std::max(1, px(tok::npBackRingStroke)), back);
    Rect ring = rings.empty() ? Rect{} : rings[0];
    Layer ringl(std::max(1, ring.x1 - ring.x0), std::max(1, ring.y1 - ring.y0));
    {
        Canvas rc(ringl);
        rc.ground(rc.bound(), tok::color_bg);
        rc.coverage(back.rot.data(), back.w, back.h, px(tok::npBackRingX) - ring.x0, px(tok::npBackRingY) - ring.y0,
                    0xFFFFFF, 256);
    }
    src.put(kZsRing, ringl, LayerFmt::Cover, ring.x0, ring.y0);
    Buffer out;
    FrameScratch sc;
    auto fr = std::make_unique<Frame>();
    Frame& f = *fr;
    struct Form {
        const char* tail;
        bool groups, repeat, faint;
    };
    const Form forms[] = {{"", true, true, true},
                          {" ref", false, false, false},
                          {" M1 only", true, false, false},
                          {" M2 only", false, true, false}};
    auto lines = [&](const std::string& head) {
        std::vector<Pix> want;
        for (const Form& fm : forms) {
            sc.groups = fm.groups;
            sc.repeat = fm.repeat;
            sc.faint = fm.faint;
            snprintf(name, sizeof name, "%s%s", head.c_str(), fm.tail);
            zm_report(name + 3, zm_draw(name, f, out, src, sc), fm.tail[0] ? ZmTarget{0, 0, 0} : ZmTarget{6.0, 0, 0});
            if (!fm.tail[0]) {
                want = out.pix;
                MapsTally m0 = sc.maps;
                {
                    Canvas c(out.surface());
                    frame_draw(f, c, src, sc);
                }
                const MapsTally& m = sc.maps;
                printf("%s maps: px %u solid %u mixed %u skipped %u repeat %u builds %u\n", name, m.inked - m0.inked,
                       m.solid - m0.solid, m.mixed - m0.mixed, m.skipped - m0.skipped, m.repeat - m0.repeat,
                       m.builds - m0.builds);
            } else {
                printf("%s: the frame and the default frame %s\n", name, out.pix == want ? "equal" : "DIFFER");
            }
        }
        sc.groups = sc.repeat = sc.faint = true;
        snprintf(name, sizeof name, "%s scan only", head.c_str());
        uint32_t sum = 0;
        zm_report(name + 3, bench(name, kPx, [&] { sum += zm_scan_walk(f, src, sc, out); }), {0, 0, 0});
        printf("%s: walk sum %u\n", name, sum);
    };
    for (int ms : {33, 100, 200}) {
        zm_t16_ops(f, ms, false, true, ring);
        snprintf(name, sizeof name, "zm saver t16 %d", ms);
        lines(std::string(name));
    }
    for (int ms : {80, 160, 240, 330}) {
        zm_wake_ops(f, ms, ZmWakeForm::BandsOnly);
        snprintf(name, sizeof name, "zm saver wake %d", ms);
        lines(std::string(name));
    }
}

void zm_pan_box(const MipLayer& qp, const MipLayer& menu, const Surface& dst, const Projection& pq, int qa, MipForm qf,
                int ql, const Projection& pm, int ma, MipForm mf, int ml, uint32_t ground, MipScratch& sc,
                const MipLayer& ring, int ra, bool ring_over, const MipLayer& cut, const Rect* fills, int nfill,
                bool busy = true)
{
    Rect qb = pq.scale >= kMipMinScale ? projected_bounds(qp.l0.src, pq).intersect(dst.rect()) : Rect{};
    Rect mb = pm.scale >= kMipMinScale && ma > 0 ? projected_bounds(menu.l0.src, pm) : Rect{};
    Rect rb = pm.scale >= kMipMinScale && ra > 0 && ring.l0.v ? projected_bounds(ring.l0.src, pm).intersect(dst.rect())
                                                              : Rect{};
    Rect over = mb.unite(rb).intersect(qb);
    if (over.empty())
        mip_qp(qp, dst, pq, qa, qf, ql, tok::color_bg, sc);
    else
        for (Rect r : {Rect{qb.x0, qb.y0, over.x0, qb.y1}, Rect{over.x1, qb.y0, qb.x1, qb.y1},
                       Rect{over.x0, qb.y0, over.x1, over.y0}, Rect{over.x0, over.y1, over.x1, qb.y1}})
            if (!r.empty())
                mip_qp(qp, dst, pq, qa, qf, ql, tok::color_bg, sc, r);
    Pix k = LiveF::pack(std::is_same_v<LiveF, X888> ? ground & 0xFFFFFF : ground);
    auto fill = [&](Rect r) {
        for (int y = r.y0; y < r.y1; y++)
            fill_px(&dst.at(r.x0, y), k, r.x1 - r.x0);
    };
    mip_ground(dst, qb, ground);
    fill(over);
    mip_menu(menu, dst, pm, ma, mf, ml, sc, Rect{});
    if (!ring_over && !rb.empty()) {
        mip_menu(ring, dst, pm, ra, mf, 0, sc, rb);
        Rect rq = rb.intersect(qb);
        if (cut.l0.m && !rq.empty())
            mip_menu(cut, dst, pq, mip_alpha<LiveF>(256), qf, 0, sc, rq, rq);
        for (int i = 0; i < nfill; i++)
            fill(fills[i].intersect(rb));
    }
    if (!busy)
        return;
    if (!over.empty())
        mip_menu(qp, dst, pq, qa, qf, ql, sc, over, over);
    if (ring_over && !rb.empty())
        mip_menu(ring, dst, pm, ra, mf, 0, sc, rb);
}

void zm_pan_lines()
{
    if constexpr (!board::kMipPan)
        return;
    char name[96];
    Layer menu, qp;
    Rect panel{0, 0, std::min(kPortraitW, px(tok::qpW)), kPortraitH}, ink;
    {
        Canvas c(menu);
        c.ground(kScreen, tok::color_bg);
        int p = text_px(tok::type_homeItem_size), x = px(tok::homeTextX);
        const int chars[] = {5, 6, 8, 5, 7, 8};
        for (int i = 0; i < 6; i++) {
            int base = px(tok::homeFirstBaseline + i * tok::homePitch);
            int w = std::max(1, std::min(kPortraitW - x, p * chars[i] * 11 / 20));
            zm_text(c, x, base, w, p, 0xFFFFFF, 256);
            Rect r{x, base - p * 3 / 4, x + w, base + p / 4};
            ink = ink.empty() ? r : ink.unite(r);
        }
    }
    {
        Canvas c(qp);
        c.ground(kScreen, tok::color_bg);
        int tile = std::max(4, px(tok::qpTile)), gap = px(tok::qpGutter), x0 = px(tok::qpEdge);
        std::vector<uint32_t> art((size_t)tile * tile);
        for (int y = px(tok::qpFirstBaseline); y < kPortraitH; y += tile + gap)
            for (int k = 0; k < 2; k++) {
                int x = x0 + k * (tile + gap);
                if (x + tile > panel.x1)
                    continue;
                noise(art.data(), art.size());
                c.blit(Image::from_portrait(art.data(), tile, tile), x, y);
            }
    }
    int rr = px(tok::homeRingSize) / 2 + 1, rcx = px(tok::homeRingX), rcy = px(tok::homeRingY);
    Layer ring(2 * rr, 2 * rr);
    {
        Canvas rc(ring);
        rc.ground(rc.surface().rect(), tok::color_bg);
        Rect64 outer{64, 64, (2 * rr - 1) * 64, (2 * rr - 1) * 64};
        Rect64 inner{4 * 64, 4 * 64, (2 * rr - 4) * 64, (2 * rr - 4) * 64};
        rc.frame_aa(outer, inner, 0xFFFFFF, alpha256(tok::alpha_mid));
    }
    zm_print_share("pan menu", menu);
    zm_print_share("pan qp", qp);
    Surface qs = qp.surface(), ms = menu.surface();
    MipLevel q1, m1;
    MipBlocks q0, m0;
    mip_build(qs, qp.mask.data(), panel, tok::key_layer, q1);
    mip_blocks(qs, qp.mask.data(), panel, tok::key_layer, panel, q0);
    mip_build(ms, menu.mask.data(), kScreen, tok::key_layer, m1);
    mip_blocks(ms, menu.mask.data(), kScreen, tok::key_layer, kScreen, m0);
    {
        int flat = 0, quads = 0;
        for (int j = q1.r.y0; j + 1 < q1.r.y1; j++)
            for (int i = q1.r.x0; i + 1 < q1.r.x1; i++, quads++) {
                const auto* p = q1.v.data() + (size_t)(j - q1.oy) * q1.w + (i - q1.ox);
                flat += p[0] == p[1] && p[0] == p[q1.w] && p[0] == p[q1.w + 1];
            }
        printf("zm census pan qp level 1: flat quads %.1f %%\n", quads ? 100.0 * flat / quads : 0.0);
    }
    MipLayer lq{mip_view(qs, qp.mask.data(), panel, tok::key_layer, &q0), mip_view(q1)};
    MipLayer lm{mip_view(ms, menu.mask.data(), kScreen, tok::key_layer, &m0), mip_view(m1)};
    MipLayer lr{mip_view(ring.surface(), ring.mask.data(), rcx - rr, rcy - rr, tok::key_layer), MipView{}};
    MipLayer mink = lm;
    mink.l0.src = mink.l0.src.intersect(ink);
    Buffer out;
    MipScratch sc;
    Surface ds = out.surface();
    for (double tv : {0.25, 0.5, 0.75}) {
        fx t = (fx)(tv * kOne);
        Projection pq = qp_projection(t), pm = menu_projection(t);
        int ql = mip_pick(panel, pq, kMipSwitch), ml = mip_pick(kScreen, pm, kMipSwitch);
        Rect qb = pq.scale > 0 ? projected_bounds(panel, pq).intersect(kScreen) : Rect{};
        auto form = [&](Rect s, const Projection& pr, Rect busy) {
            return board::kPanNearMove && !pan_tap_small(projected_bounds(s, pr), busy) ? MipForm::Nearest
                                                                                         : MipForm::Bilinear;
        };
        MipForm fq = form(panel, pq, Rect{}), fm = form(kScreen, pm, qb);
        int qa = mip_alpha<LiveF>(zm_pan_qa(t)), ma = mip_alpha<LiveF>(zm_pan_ma(t)), ra = mip_alpha<LiveF>(256);
        Rect mb = pm.scale >= kMipMinScale && ma > 0 ? projected_bounds(mink.l0.src, pm) : Rect{};
        Rect rb = pm.scale >= kMipMinScale ? projected_bounds(lr.l0.src, pm).intersect(kScreen) : Rect{};
        Rect over = mb.unite(rb).intersect(qb);
        const char* tails[] = {"", " menu only", " qp only", " ground only", " over only"};
        for (int k = 0; k < 5; k++) {
            snprintf(name, sizeof name, "zm qp-pan %.2f%s", tv, tails[k]);
            int64_t ns = bench(name, kPx, [&] {
                if (k == 0)
                    mip_pan(lq, mink, ds, pq, qa, fq, ql, pm, ma, fm, ml, tok::color_bg, sc, lr, ra);
                else if (k == 1)
                    mip_menu(mink, ds, pm, ma, fm, ml, sc, Rect{});
                else if (k == 2)
                    mip_qp(lq, ds, pq, qa, fq, ql, tok::color_bg, sc);
                else if (k == 3)
                    mip_ground(ds, qb, tok::color_bg);
                else if (!over.empty())
                    mip_menu(lq, ds, pq, qa, fq, ql, sc, over, over);
            });
            zm_report(name + 3, ns, kZmFrame);
        }
        printf("zm qp-pan %.2f: qp level %d %s a %d, menu level %d %s a %d, overlap %dx%d\n", tv, ql,
               fq == MipForm::Nearest ? "nearest" : "bilinear", qa, ml, fm == MipForm::Nearest ? "nearest" : "bilinear",
               ma, over.empty() ? 0 : over.x1 - over.x0, over.empty() ? 0 : over.y1 - over.y0);
    }
    Layer home;
    Rect hink;
    {
        Canvas c(home);
        c.ground(kScreen, tok::color_bg);
        const int item[] = {5, 9, 9, 7, 4, 8}, sub[] = {37, 13, 17, 10, 7, 27};
        int ip = text_px(tok::type_homeItem_size), sp = text_px(tok::type_homeSubtitle_size), x = px(tok::homeTextX);
        int drop = px(tok::homeSubtitleDrop + fx_mul(tok::capHeight, tok::type_homeSubtitle_size));
        auto word = [&](int wx, int base, int chars, int p, int a) {
            int w = std::max(1, std::min(kPortraitW - wx, p * chars * 11 / 20)), h = std::max(4, p);
            zm_text(c, wx, base, w, p, 0xFFFFFF, a);
            hink = hink.unite(Rect{wx, base - h * 3 / 4, wx + w, base - h * 3 / 4 + h});
        };
        for (int i = 0; i < 6; i++) {
            int base = px(tok::homeFirstBaseline + i * tok::homePitch);
            word(x, base, item[i], ip, 256);
            word(x + px(tok::homeSubtitleX), base + drop, sub[i], sp, alpha256(tok::type_homeSubtitle_alpha));
        }
        fx last = tok::homeFirstBaseline + 5 * tok::homePitch;
        word(x, px(std::max(tok::homeWatermarkBaseline, last + tok::homeWatermarkGap)), 4,
             text_px(tok::type_watermark_size), alpha256(tok::type_watermark_alpha));
        hink = hink.grow(2).intersect(kScreen);
    }
    zm_print_share("pan home menu", home);
    Surface hs = home.surface();
    MipLevel h1;
    MipBlocks h0;
    mip_build(hs, home.mask.data(), kScreen, tok::key_layer, h1);
    mip_blocks(hs, home.mask.data(), kScreen, tok::key_layer, kScreen, h0);
    MipLayer hl{mip_view(hs, home.mask.data(), kScreen, tok::key_layer, &h0), mip_view(h1)};
    hl.l0.src = hl.l0.src.intersect(hink);
    MipLayer cut, none;
    cut.l0 = mip_cover(lq.l0.m, lq.l0.stride, lq.l0.src, tok::color_bg, lq.l0.blocks);
    cut.l0.r = lq.l0.r;
    cut.l0.ox = lq.l0.ox;
    cut.l0.oy = lq.l0.oy;
    std::vector<Rect> tiles, fills, pieces;
    {
        int tile = std::max(4, px(tok::qpTile)), gap = px(tok::qpGutter), x0 = px(tok::qpEdge);
        for (int y = px(tok::qpFirstBaseline); y < kPortraitH; y += tile + gap)
            for (int k = 0; k < 2; k++) {
                int x = x0 + k * (tile + gap);
                if (x + tile <= panel.x1)
                    tiles.push_back({x, y, x + tile, y + tile});
            }
    }
    auto area = [](Rect r) { return r.empty() ? 0 : (r.x1 - r.x0) * (r.y1 - r.y0); };
    auto hash = [&] {
        uint32_t h = 2166136261u;
        for (Pix v : out.pix)
            h = (h ^ v) * 16777619u;
        return h;
    };
    for (double tv : {0.02, 0.04, 0.05, 0.10, 0.15, 0.25, 0.50, 0.75, 0.85, 0.90, 0.95, 0.97, 0.98, 0.99})
        for (bool ro : {true, false}) {
            fx t = (fx)(tv * kOne);
            Projection pq = qp_projection(t), pm = menu_projection(t);
            int ql = mip_pick(panel, pq, kMipSwitch), ml = mip_pick(kScreen, pm, kMipSwitch);
            Rect qb = pq.scale > 0 ? projected_bounds(panel, pq).intersect(kScreen) : Rect{};
            auto form = [&](Rect s, const Projection& pr, Rect busy) {
                return board::kPanNearMove && !pan_tap_small(projected_bounds(s, pr), busy) ? MipForm::Nearest
                                                                                             : MipForm::Bilinear;
            };
            MipForm fq = form(panel, pq, Rect{}), fm = form(kScreen, pm, qb);
            int qa = mip_alpha<LiveF>(zm_pan_qa(t)), ma = mip_alpha<LiveF>(zm_pan_ma(t)), ra = mip_alpha<LiveF>(256);
            Rect mb = pm.scale >= kMipMinScale && ma > 0 ? projected_bounds(hl.l0.src, pm) : Rect{};
            Rect rb = pm.scale >= kMipMinScale ? projected_bounds(lr.l0.src, pm).intersect(kScreen) : Rect{};
            Rect box = mb.unite(rb).intersect(qb), pa = mb.intersect(qb), pb = ro ? Rect{} : rb.intersect(qb);
            pieces.clear();
            if (!pa.intersect(pb).empty())
                pieces.push_back(pa.unite(pb));
            else
                for (Rect r : {pa, pb})
                    if (!r.empty())
                        pieces.push_back(r);
            fills.clear();
            if (!ro)
                for (Rect r : tiles)
                    if (Rect d = projected_bounds(r, pq).grow(-2).intersect(rb); !d.empty())
                        fills.push_back(d);
            const MipLayer& cl = ro ? none : cut;
            const Rect* fp = fills.empty() ? nullptr : fills.data();
            int nf = (int)fills.size(), np = 0;
            for (Rect p : pieces)
                np += area(p);
            auto whole = [&] {
                mip_pan(lq, hl, ds, pq, qa, fq, ql, pm, ma, fm, ml, tok::color_bg, sc, lr, ra, ro, cl, fp, nf);
            };
            auto old = [&](bool busy) {
                zm_pan_box(lq, hl, ds, pq, qa, fq, ql, pm, ma, fm, ml, tok::color_bg, sc, lr, ra, ro, cl, fp, nf, busy);
            };
            const char* order = ro ? "over" : "under";
            const char* tails[] = {"whole", "box", "over only", "box over only", "menu only", "qp only", "ground only"};
            for (int k = 0; k < 7; k++) {
                snprintf(name, sizeof name, "zm qp-pan home %.2f %s %s", tv, order, tails[k]);
                std::function<void()> before;
                if (k == 2 || k == 3)
                    before = [&] { old(false); };
                int64_t ns = bench(
                    name, kPx,
                    [&] {
                        if (k == 0)
                            whole();
                        else if (k == 1)
                            old(true);
                        else if (k == 2)
                            for (Rect p : pieces)
                                mip_menu(lq, ds, pq, qa, fq, ql, sc, p, p);
                        else if (k == 3 && !box.empty())
                            mip_menu(lq, ds, pq, qa, fq, ql, sc, box, box);
                        else if (k == 4)
                            mip_menu(hl, ds, pm, ma, fm, ml, sc, Rect{});
                        else if (k == 5)
                            mip_qp(lq, ds, pq, qa, fq, ql, tok::color_bg, sc);
                        else if (k == 6)
                            mip_ground(ds, qb, tok::color_bg);
                    },
                    kRuns, before);
                zm_report(name + 3, ns, kZmFrame);
            }
            std::fill(out.pix.begin(), out.pix.end(), 0);
            whole();
            uint32_t hw = hash();
            std::fill(out.pix.begin(), out.pix.end(), 0);
            old(true);
            uint32_t hb = hash();
            printf("zm qp-pan home %.2f %s: qp level %d %s a %d, menu level %d %s a %d, qb %d px, box %d px, "
                   "pieces %zu %d px, fills %d, hash whole %08x box %08x %s\n",
                   tv, order, ql, fq == MipForm::Nearest ? "nearest" : "bilinear", qa, ml,
                   fm == MipForm::Nearest ? "nearest" : "bilinear", ma, area(qb), area(box), pieces.size(), np, nf, hw,
                   hb, hw == hb ? "equal" : "differ");
        }
}

void zm_band_lines()
{
    char name[96];
    std::vector<uint32_t> grad, flat;
    zm_grad(grad, true);
    zm_grad(flat, false);
    const struct {
        const char* name;
        int pitch, title, sub, top;
    } pages[] = {
        {"hub", std::max(4, px(tok::rowHeight)), text_px(tok::type_listPrimary_size),
         text_px(tok::type_listSecondary_size), px(tok::page_pivotBaseline + tok::page_listClipDrop)},
        {"settings", std::max(4, px(tok::settingsPitch)), text_px(tok::page_rowTitle),
         text_px(tok::type_listSecondary_size), px(tok::page_contentTop)}};
    Buffer pin, pout, gnd, out;
    printf("zm pane band: board %s, hub list area %d to %d, settings %d to %d, out %d ms, in from it over %d ms\n",
           board::kName, pages[0].top, kPortraitH, pages[1].top, kPortraitH, zm_ms(tok::motion_pivotOut),
           zm_ms(tok::motion_pivotRows));
    for (const auto& pg : pages)
        for (bool plain : {false, true}) {
            int top = pg.top;
            Rect area{0, top, kPortraitW, kPortraitH};
            const std::vector<uint32_t>& g = plain ? flat : grad;
            for (Buffer* b : {&pin, &pout, &gnd}) {
                Canvas c(b->surface());
                zm_page_ground(c, g);
            }
            {
                Canvas ci(pin.surface()), co(pout.surface());
                zm_list_rows(ci, top, pg.pitch, pg.title, pg.sub, 0);
                zm_list_rows(co, top + pg.pitch / 3, pg.pitch, pg.title, pg.sub, 0);
            }
            snprintf(name, sizeof name, "zm pane band %s ground%s", pg.name, plain ? " flat" : "");
            size_t bytes = out.pix.size() * sizeof(Pix);
            int64_t g0 = bench(name, kPx, [&] { memcpy(out.pix.data(), gnd.pix.data(), bytes); });
            for (int ms : {33, 100, 166, 233, 300})
                for (bool odd : {false, true}) {
                    if (plain && odd)
                        continue;
                    bool in = ms >= zm_ms(tok::motion_pivotOut);
                    int a = alpha256(zm_pivot_alpha(ms)), dx = zm_pivot_dx(ms, 1);
                    if (odd)
                        dx |= 1;
                    Surface ls = (in ? pin : pout).surface(), ds = out.surface();
                    snprintf(name, sizeof name, "zm pane band %s %s %d%s", pg.name, in ? "in" : "out", ms,
                             plain ? " flat" : odd ? " odd" : "");
                    int64_t t = bench(name, kPx, [&] {
                        memcpy(out.pix.data(), gnd.pix.data(), bytes);
                        for (int y = top; y < kPortraitH; y += pg.pitch) {
                            Rect b{0, y, kPortraitW, std::min(kPortraitH, y + pg.pitch)};
                            blend_band(ls, ds, b.intersect(area), dx, a);
                        }
                    });
                    printf("%s: a %d dx %d\n", name, a, dx);
                    zm_report(name + 3, t - g0, kZmFrame);
                }
        }
}

void zm_overlay_lines()
{
    char name[96];
    ZmSceneSrc src;
    auto set = std::make_unique<ZmOverSet>();
    zm_over_set(*set);
    src.put(kZsPage, set->page, LayerFmt::Opaque);
    printf("zm census overlay page: key share %d %%\n", zm_key_share(set->page.surface(), tok::color_bg));
    zm_print_share("pulldown panel", set->panel);
    zm_print_share("jump grid", set->grid);
    Buffer out;
    FrameScratch sc;
    auto fr = std::make_unique<Frame>();
    Frame& f = *fr;
    src.put(kZsPanel, set->panel, LayerFmt::Masked);
    for (int ms : {60, 120, 200})
        for (bool only : {false, true}) {
            zm_pull_ops(f, ms, only);
            snprintf(name, sizeof name, "zm pulldown %d%s", ms, only ? " panel only" : "");
            zm_report(name + 3, zm_draw(name, f, out, src, sc), kZmFrame);
            if (!only)
                zm_print_ops(name, f);
        }
    src.put(kZsPanel, set->grid, LayerFmt::Masked);
    src.put(kZsDeco, set->deco, LayerFmt::Masked, set->deco_at.x0, set->deco_at.y0);
    const int lead = 16;
    for (int ms : {40, 100, 160})
        for (int k = 0; k < 3; k++) {
            zm_jump_ops(f, zm_jump_open(ms, lead), k != 2, k != 1, set->deco_at);
            snprintf(name, sizeof name, "zm overlay-ops jump open device %d%s", ms,
                     k == 1 ? " page only" : k == 2 ? " grid only" : "");
            zm_report(name + 3, zm_draw(name, f, out, src, sc), kZmFrame);
            if (k == 0)
                zm_print_ops(name, f);
        }
    ZmJump rest = zm_jump_open(1000, lead);
    for (int ms : {40, 100, 160}) {
        zm_jump_ops(f, zm_jump_close(ms, lead, rest), true, true);
        snprintf(name, sizeof name, "zm overlay-ops jump close device %d", ms);
        zm_report(name + 3, zm_draw(name, f, out, src, sc), kZmFrame);
        zm_print_ops(name, f);
    }
}

void zm_word_set(ZmWordSet& w, uint16_t slot, const char* text, const char* file, int size_px)
{
    const char* env = getenv("FUNEOS_FONTS");
    std::string dir = env ? env : "/usr/share/funeos/fonts";
    w.slot = slot;
    bool font = true;
    for (int k = 0; k < 2; k++) {
        int p = k ? std::max(1, size_px / 4) : size_px;
        ZkWord wd;
        if (zk_raster(dir + "/" + file, text, p, wd)) {
            zm_raster_cov(w.r[k], p, wd.cov.data(), wd.w, wd.h, wd.x0, wd.y0);
        } else {
            font = false;
            zm_raster_box(w.r[k], p, (int)strlen(text));
        }
    }
    printf("zm word %s %d px: raster %dx%d and %dx%d%s\n", text, size_px, w.r[0].w, w.r[0].h, w.r[1].w, w.r[1].h,
           font ? "" : ", no font, coverage boxes");
}

void zm_move_lines()
{
    char name[96];
    ZmSceneSrc src;
    src.set_ink(std::max(4, px(tok::rowHeight)), text_px(tok::type_listPrimary_size));
    auto set = std::make_unique<ZmMoveSet>();
    zm_move_set(*set);
    ZmT2& t2 = set->t2;
    ZmPivot &push = set->push, &pop = set->pop;
    zm_print_share("t3 hub", set->hub);
    zm_print_share("t3 detail", set->detail);
    zm_print_share("t2 settings", set->settings);
    ZmWordSet sword, szoom, aword, mleave, mzoom;
    zm_word_set(sword, kZsWord, "settings", "selawkl.ttf", zm_header_px());
    zm_word_set(szoom, kZsZoom, "settings", "selawksl.ttf", text_px(tok::type_homeItem_size));
    zm_word_set(aword, kZsWord, "artists", "selawkl.ttf", zm_header_px());
    zm_word_set(mleave, kZsLeaveWord, "music", "selawkl.ttf", zm_header_px());
    zm_word_set(mzoom, kZsZoom, "music", "selawkl.ttf", zm_header_px());
    t2.word = &sword;
    t2.zoom = &szoom;
    if (sword.r[0].w > 2 && szoom.r[0].w > 2)
        t2.s0 = fx_div(fx_int(szoom.r[0].w - 2), fx_int(sword.r[0].w - 2));
    push.word = pop.word = &aword;
    push.leave_word = &mleave;
    pop.zoom = &mzoom;
    Buffer out;
    FrameScratch sc;
    auto fr = std::make_unique<Frame>(), wf = std::make_unique<Frame>();
    Frame& f = *fr;
    Frame& w = *wf;
    zm_grad(src.grad, true);
    zm_move_slots(src, *set, 0);
    zm_word_slots(src, sword);
    zm_word_slots(src, szoom);
    printf("zm t2 settings: %d bands from %d, tail %d rows at %d, word scale from %.3f\n", t2.bands, t2.band_y[0],
           t2.tail_h, t2.tail_y, t2.s0 / 65536.0);
    for (int ms : {33, 100, 167, 233, 300, 367, 433}) {
        for (bool bands : {false, true}) {
            zm_t2_ops(f, t2, ms, bands);
            snprintf(name, sizeof name, "zm t2 settings %d%s", ms, bands ? " bands only" : "");
            zm_report(name + 3, zm_draw(name, f, out, src, sc), kZmFrame);
            if (!bands)
                zm_print_ops(name, f);
        }
        zm_t2_ops(f, t2, ms, false);
        w.reset(tok::color_bg, "zm t2 word", 0, 0, kFrameFull);
        for (int i = 0; i < f.n; i++)
            if (f.ops[i].kind == OpKind::Quad && f.ops[i].layer >= kZsWord && f.ops[i].layer < kZsSlots)
                if (Op* o = w.add(OpKind::Quad, f.ops[i].id))
                    *o = f.ops[i];
        snprintf(name, sizeof name, "zm t2 settings %d word only", ms);
        zm_report(name + 3, zm_draw(name, w, out, src, sc), kZmFrame);
    }
    if (!sc.lin)
        sc.lin = std::make_unique<LinearScratch>();
    const Pix key = LiveF::pack(tok::color_bg);
    for (int ms : {33, 167, 300}) {
        zm_t2_ops(f, t2, ms, false);
        auto keep = [&](int lo, int hi) {
            w.reset(tok::color_bg, "zm t2 home", 0, 0, kFrameFull);
            for (int i = 0; i < f.n; i++)
                if (f.ops[i].id >= lo && f.ops[i].id < hi)
                    if (Op* o = w.add(f.ops[i].kind, f.ops[i].id))
                        *o = f.ops[i];
            Canvas c(out.surface());
            frame_draw(w, c, src, sc);
        };
        keep(0, 10);
        std::vector<Pix> under = out.pix;
        keep(10, 31);
        long paged = 0;
        for (size_t i = 0; i < out.pix.size(); i++)
            paged += out.pix[i] != key && under[i] != key;
        keep(0, 32);
        snprintf(name, sizeof name, "zm t2 settings %d bands over home", ms);
        zm_report(name + 3, zm_draw(name, w, out, src, sc), kZmFrame);
        std::vector<Pix> fast = out.pix;
        sc.lin->inline_band = false;
        snprintf(name, sizeof name, "zm t2 settings %d bands over home ref", ms);
        zm_report(name + 3, zm_draw(name, w, out, src, sc), kZmFrame);
        sc.lin->inline_band = true;
        printf("zm t2 settings %d bands over home: %ld covered band px over a page, the frame and the ref frame %s\n",
               ms, paged, out.pix == fast ? "equal" : "DIFFER");
    }
    zm_word_slots(src, aword);
    zm_word_slots(src, mleave);
    zm_word_slots(src, mzoom);
    for (bool accent : {true, false}) {
        zm_grad(src.grad, accent);
        zm_move_slots(src, *set, 1);
        for (int ms : {50, 150, 300, 420})
            for (bool leave : {false, true}) {
                if (!accent && leave)
                    continue;
                zm_t3_push_ops(f, push, ms, leave);
                snprintf(name, sizeof name, "zm t3 pivot %d%s", ms,
                         !accent ? " accent off" : leave ? " leave only" : "");
                zm_report(name + 3, zm_draw(name, f, out, src, sc), kZmFrame);
                if (accent && !leave)
                    zm_print_ops(name, f);
            }
        zm_move_slots(src, *set, 2);
        for (int ms : {100, 250, 400})
            for (bool leave : {false, true}) {
                if (!accent && leave)
                    continue;
                zm_t4_pop_ops(f, pop, ms, leave);
                snprintf(name, sizeof name, "zm t3 pop %d%s", ms, !accent ? " accent off" : leave ? " leave only" : "");
                zm_report(name + 3, zm_draw(name, f, out, src, sc), kZmFrame);
                if (accent && !leave)
                    zm_print_ops(name, f);
            }
    }
}

Xform zm_np_cam(double deg, int hinge, int slide, int d)
{
    Xform xf;
    xf.angle = (fx)(deg * kOne);
    xf.hinge = hinge;
    xf.x = fx_int(slide);
    xf.d = std::max(1, d);
    xf.eye = fx_round(fx_mul(tok::motion_t7EyeY, fx_int(kPortraitH)));
    xf.cam = true;
    xf.cx = fx_round(fx_mul(tok::motion_t7EyeX, fx_int(kPortraitW))) - slide;
    return xf;
}

template <class F>
void zm_rows_warp(const SurfaceT<F, Rows>& src, const SurfaceT<F, Rows>& dst, const WarpRow* rows, uint32_t bg, int a,
                  int eye, int ty, std::vector<TurnCol>& tc)
{
    using T = typename F::T;
    int w = dst.w, h = dst.h;
    tc.resize((size_t)w);
    std::vector<WarpRow> on(rows, rows + w);
    for (WarpRow& r : on)
        r.src = a > 0 ? r.src : -1;
    turn_cols(on.data(), w, h, eye, ty, tc.data());
    T g = F::pack(bg);
    for (int y = 0; y < h; y++) {
        T* d = dst.row(y);
        for (int x = 0; x < w; x++) {
            TurnCol& k = tc[(size_t)x];
            if ((uint32_t)(y - k.y0) >= (uint32_t)k.n) {
                d[x] = g;
                continue;
            }
            T v = src.px[(size_t)(k.acc >> kFxBits) * src.stride + k.src];
            k.acc += k.step;
            if (a >= 256)
                d[x] = v;
            else if constexpr (std::is_same_v<F, R565>)
                d[x] = lerp565(g, v, alpha5(a));
            else
                d[x] = F::blend(g, v, a);
        }
    }
}

void zm_np_warp_lines()
{
    char name[96];
    ZmSceneSrc src;
    Layer page, np, under;
    int pitch = std::max(4, px(tok::rowHeight)), top = px(tok::page_contentTop);
    zm_list_layer(page, top, pitch, text_px(tok::type_listPrimary_size), text_px(tok::type_listSecondary_size), 0);
    zm_list_layer(under, top + pitch / 3, pitch, text_px(tok::type_listPrimary_size),
                  text_px(tok::type_listSecondary_size), std::max(4, pitch * 3 / 4));
    zm_np_layer(np, nullptr);
    Layer qp, qt;
    zk_page(qp, 0);
    {
        Canvas c(qt);
        c.ground(kScreen, tok::color_bg);
        int side = std_px(tok::npArt), ax = (kPortraitW - side) / 2, ay = px(tok::homeRingY) + px(tok::homeRingSize);
        std::vector<uint32_t> art((size_t)side * side);
        noise(art.data(), art.size());
        c.blit(Image::from_portrait(art.data(), side, side), ax, ay);
        Coverage ring;
        ring_coverage(px(tok::homeRingSize), std::max(1, px(tok::homeRingStroke)), ring);
        c.coverage(ring.rot.data(), ring.w, ring.h, px(tok::homeRingX) - ring.w / 2, px(tok::homeRingY) - ring.h / 2,
                   0xFFFFFF, 256);
        int tx = px(tok::hubEdge), tw = kPortraitW - 2 * tx, pitch = std::max(4, px(tok::rowHeight));
        zm_text(c, tx, px(tok::page_headerBaseline), tw, text_px(tok::type_pageHeader_size), 0xFFFFFF, 256);
        zm_text(c, ax, ay + side + pitch, side, text_px(tok::type_listPrimary_size), 0xFFFFFF, 256);
        zm_text(c, ax, ay + side + 2 * pitch, side * 2 / 3, text_px(tok::type_listSecondary_size), 0x9A9A9A, 256);
        for (int y = ay + side + 3 * pitch; y + pitch <= kPortraitH; y += pitch)
            zm_text(c, tx, y, tw * 2 / 3, text_px(tok::type_listPrimary_size), 0xFFFFFF, 256);
    }
    src.put(kZsLeave, page, LayerFmt::Opaque);
    src.put(kZsPage, page, LayerFmt::Masked);
    src.put(kZsArrive, np, LayerFmt::Masked);
    src.slots[kZsArrive].gen = 1;
    src.put(kZsTile, qp, LayerFmt::Masked);
    src.slots[kZsTile].gen = 2;
    src.put(kZsQpText, qt, LayerFmt::Masked);
    src.slots[kZsQpText].gen = 3;
    src.put(kZsTail, np, LayerFmt::Masked);
    src.put(kZsNp, np, LayerFmt::Opaque);
    src.put(kZsPanel, under, LayerFmt::Opaque);
    int ay = px(tok::npArtTop), side = std_px(tok::npArt), tick = px(tok::npProgressY + tok::npTimeBaseline);
    const int cuts[] = {0,
                        px(tok::npArtistY) - text_px(tok::type_npArtist_size),
                        (px(tok::npArtistY) + px(tok::npAlbumY)) / 2,
                        ay,
                        ay + side + px(tok::npBarGap),
                        tick + text_px(tok::type_npCount_size) / 2,
                        px(tok::npTitleY) + text_px(tok::type_npTitle_size) / 4,
                        px(tok::npTitleY + tok::npNextDrop) + text_px(tok::type_npArtist_size) / 4,
                        px(tok::npRingY),
                        kPortraitH};
    constexpr int kCuts = (int)(sizeof cuts / sizeof cuts[0]);
    std::vector<Rect> bands;
    std::vector<uint16_t> layers;
    for (int i = 0; i + 1 < kCuts; i++) {
        int y0 = std::clamp(cuts[i], 0, kPortraitH), y1 = std::clamp(cuts[i + 1], y0, kPortraitH);
        if (y1 <= y0)
            continue;
        bands.push_back(Rect{0, y0, kPortraitW, y1});
        layers.push_back(i == 0 || i == 4 ? kZsTail : kZsArrive);
    }
    std::vector<Rect> arrive;
    for (size_t i = 0; i < bands.size(); i++)
        if (layers[i] == kZsArrive)
            arrive.push_back(bands[i]);
    FrameScratch sc, ref;
    ref.extents = false;
    LayerRef ar;
    src.layer(kZsArrive, ar);
    auto build_all = [&] {
        ink_cols_land(sc, ar, 0, arrive.data(), (int)arrive.size(), 0, kPortraitH);
        for (const Rect& b : arrive) {
            sc.frames++;
            ink_cols_of(sc, ar, std::max(b.y0, 0), std::min(b.y1, kPortraitH));
        }
    };
    int64_t build = bench("zm np open table build", kPx, build_all);
    for (const Rect& b : arrive) {
        int y0 = std::max(b.y0, 0), y1 = std::min(b.y1, kPortraitH);
        snprintf(name, sizeof name, "zm np open table band %d %d", y0, y1);
        int64_t t = bench(name, kPx, [&] {
            ink_cols_land(sc, ar, 0, arrive.data(), (int)arrive.size(), 0, kPortraitH);
            sc.frames++;
            ink_cols_of(sc, ar, y0, y1);
        });
        printf("zm np open table band rows %d to %d (%d rows): %.2f ms\n", y0, y1, y1 - y0, t / 1e6);
    }
    build_all();
    printf("zm np open: board %s, synthetic poses (leave 10 + ms / 10 deg, parts 60 - ms / 8 deg about the T7 hinge "
           "with the T7 camera), %zu bands, %zu on the masked layer, table build %.2f ms, %zu bytes\n",
           board::kName, bands.size(), arrive.size(), build / 1e6, sc.ink_cols ? sc.ink_cols->bytes() : (size_t)0);
    LayerRef lq;
    src.layer(kZsTile, lq);
    sc.runs = true;
    int64_t runs_build = bench("zm np open front table build runs", kPx, [&] {
        sc.leave_cols.reset();
        ink_cols_leave(sc, lq, 0, kPortraitH);
    });
    size_t runs_bytes = sc.leave_cols ? sc.leave_cols->bytes() : 0;
    sc.runs = false;
    int64_t front_build = bench("zm np open front table build", kPx, [&] {
        sc.leave_cols.reset();
        ink_cols_leave(sc, lq, 0, kPortraitH);
    });
    uint32_t census[kInkSpans + 1];
    ink_census(lq, kScreen, census);
    printf("zm np open front: the leave a Quickplay shaped front (tiles with captions) with a gen, table build %.2f ms, "
           "%zu bytes, columns with 1, 2, 3, 4 and more ink spans %u %u %u %u %u\n",
           front_build / 1e6, sc.leave_cols ? sc.leave_cols->bytes() : (size_t)0, census[0], census[1], census[2],
           census[3], census[4]);
    printf("zm np open front runs: the same table with its run lists, build %.2f ms, %zu bytes; the rows below run "
           "with the runs off except the runs rows\n",
           runs_build / 1e6, runs_bytes);
    Buffer out;
    std::vector<uint8_t> evict((size_t)1 << 20);
    uint8_t salt = 0;
    auto cold = [&] { memset(evict.data(), ++salt, evict.size()); };
    int band = 65536 / (2 * (int)sizeof(Pix) * kPortraitW + kPortraitW), mid = ay + side / 2 - band / 2;
    const Rect resident{0, std::max(0, mid), kPortraitW, std::min(kPortraitH, std::max(0, mid) + band)};
    auto fr = std::make_unique<Frame>();
    Frame& f = *fr;
    int hinge = px(tok::motion_t7Hinge), pd = px(tok::motion_t7Persp), paned = px(tok::motion_t7PaneD);
    auto quad = [&](uint16_t id, uint16_t layer, Rect r, const Xform& xf, int a, bool part) {
        if (Op* o = f.add(OpKind::Quad, id)) {
            o->layer = layer;
            o->src = r;
            o->xf = xf;
            o->a = a;
            o->part = part;
        }
    };
    auto t7 = [&](int ms, bool front, int kind, bool full, uint16_t fl = kZsTile) {
        f.reset(tok::color_bg, "zm np open", 0, 0, kFrameFull);
        Xform leave = zm_np_cam(10 + ms / 10.0, hinge, 0, paned), parts = zm_np_cam(60 - ms / 8.0, hinge, 0, pd);
        int a = full || ms >= 200 ? 256 : 128;
        if (!front && kind != 1)
            quad(1, kZsLeave, kScreen, leave, 256, true);
        for (size_t i = 0; kind != 2 && i < bands.size(); i++)
            if (kind != 1 || layers[i] == kZsArrive)
                quad((uint16_t)(2 + i), layers[i], bands[i], parts, a, true);
        if (front && kind != 1)
            quad(20, fl, kScreen, leave, 256, true);
    };
    auto draw = [&](FrameScratch& s, Rect clip) {
        Canvas c(out.surface());
        c.set_clip(clip);
        frame_draw(f, c, src, s);
    };
    auto line = [&](FrameScratch& s, Rect clip, const std::function<void()>& before) {
        int64_t ns = bench(name, kPx, [&] { draw(s, clip); }, kRuns, before);
        zm_report(name + 3, ns, kZmFrame);
        WarpTally t0 = s.warps;
        draw(s, clip);
        uint32_t whole = s.warps.whole - t0.whole, copy = s.warps.copy - t0.copy, mask = s.warps.mask - t0.mask,
                 solid = s.warps.solid - t0.solid, strip = s.warps.strip - t0.strip,
                 all = whole + copy + mask + solid + strip;
        printf("%s: whole %u copy %u mask %u solid %u strip %u px visited, %.1f ns a px\n", name, whole, copy, mask,
               solid, strip, all ? (double)ns / all : 0.0);
    };
    LayerRef lt;
    src.layer(kZsQpText, lt);
    auto runs_line = [&] {
        sc.runs = true;
        line(sc, kScreen, {});
        sc.runs = false;
        draw(sc, kScreen);
        std::vector<Pix> off = out.pix;
        sc.runs = true;
        WarpTally t0 = sc.warps;
        draw(sc, kScreen);
        printf("%s: %u run bounds, equal to the runs off %s\n", name, sc.warps.bounds - t0.bounds,
               out.pix == off ? "yes" : "NO");
    };
    for (bool front : {false, true})
        for (int ms : {100, 200, 300, 400}) {
            const char* form = front ? "front" : "page";
            auto named = [&](const char* what) {
                snprintf(name, sizeof name, "zm np open %d %s%s%s", ms, form, *what ? " " : "", what);
            };
            t7(ms, front, 0, false);
            named("");
            line(sc, kScreen, {});
            strip_pass(name, out, {}, [&](Rect r) { draw(sc, r); });
            named("ref");
            line(ref, kScreen, {});
            named("cold");
            line(sc, kScreen, cold);
            named("resident");
            line(sc, resident, {});
            sc.zeros = true;
            named("tally");
            line(sc, kScreen, {});
            sc.zeros = false;
            sc.split = false;
            named("no solid");
            line(sc, kScreen, {});
            sc.split = true;
            sc.prefetch = false;
            named("no prefetch");
            line(sc, kScreen, {});
            if constexpr (!board::kWarpPrefetch) {
                sc.prefetch = true;
                named("prefetch");
                line(sc, kScreen, {});
            }
            sc.prefetch = board::kWarpPrefetch;
            sc.zero_pairs = false;
            named("no zero skip");
            line(sc, kScreen, {});
            sc.zero_pairs = true;
            if (front) {
                sc.leave_cols.reset();
                named("no spans");
                line(sc, kScreen, {});
                sc.spans = false;
                ink_cols_leave(sc, lq, 0, kPortraitH);
                named("one span");
                line(sc, kScreen, {});
                sc.spans = true;
                ink_cols_leave(sc, lq, 0, kPortraitH);
            }
            t7(ms, front, 0, true);
            named("a256");
            line(sc, kScreen, {});
            t7(ms, front, 1, false);
            named("mask only");
            line(sc, kScreen, {});
            t7(ms, front, 2, false);
            named("copy only");
            line(sc, kScreen, {});
            if (front) {
                sc.runs = true;
                ink_cols_leave(sc, lq, 0, kPortraitH);
                named("runs");
                runs_line();
                ink_cols_leave(sc, lt, 0, kPortraitH);
                t7(ms, front, 2, false, kZsQpText);
                sc.runs = false;
                named("copy only text");
                line(sc, kScreen, {});
                named("runs text");
                runs_line();
                sc.runs = false;
                ink_cols_leave(sc, lq, 0, kPortraitH);
                for (int la : {256, 128}) {
                    t7(ms, front, 2, false);
                    f.ops[f.n - 1].a = la;
                    snprintf(name, sizeof name, "zm np open %d front leave a%d", ms, la);
                    line(sc, kScreen, {});
                    draw(sc, kScreen);
                    std::vector<Pix> masked = out.pix;
                    f.ops[f.n - 1].copy = true;
                    snprintf(name, sizeof name, "zm np open %d front leave copy a%d", ms, la);
                    line(sc, kScreen, {});
                    draw(sc, kScreen);
                    printf("%s: equal to the masked leave %s\n", name, out.pix == masked ? "yes" : "NO");
                }
            }
        }
    {
        constexpr int kTakeLeaveFrames = 14;
        int64_t saved = 0;
        int poses = 0;
        ink_cols_leave(sc, lq, 0, kPortraitH);
        for (int ms : {100, 200, 300, 400}) {
            t7(ms, true, 2, false);
            f.ops[f.n - 1].a = 128;
            snprintf(name, sizeof name, "zm np take %d masked leave", ms);
            int64_t mn = bench(name, kPx, [&] { draw(sc, kScreen); });
            f.ops[f.n - 1].copy = true;
            snprintf(name, sizeof name, "zm np take %d copy leave", ms);
            int64_t cn = bench(name, kPx, [&] { draw(sc, kScreen); });
            saved += mn - cn;
            poses++;
        }
        std::vector<Pix> keyed(lq.s.px, lq.s.px + (size_t)lq.s.stride * lq.s.h);
        Pix k = LiveF::pack(lq.key);
        int64_t clear = bench("zm np open front mask0 key clear", kPx, [&] {
            for (int y = 0; y < lq.s.h; y++) {
                const uint8_t* m = lq.mask + (size_t)y * lq.s.stride;
                Pix* row = keyed.data() + (size_t)y * lq.s.stride;
                for (int x = 0; x < lq.s.w; x++)
                    if (!m[x])
                        row[x] = k;
            }
        });
        bool all_keyed = true;
        int64_t scan = bench("zm np open front keyed scan", kPx, [&] {
            uint32_t bad = 0;
            for (int y = 0; y < lq.s.h; y++) {
                const uint8_t* m = lq.mask + (size_t)y * lq.s.stride;
                const Pix* row = lq.s.px + (size_t)y * lq.s.stride;
                for (int x = 0; x < lq.s.w; x++)
                    bad += !m[x] && row[x] != k;
            }
            all_keyed = !bad;
        });
        double frame = poses ? saved / 1e6 / poses : 0.0;
        printf("zm np take: the copy lane saves %.2f ms a frame at a128 over %d poses, %.2f ms over a take's %d leave "
               "frames; the front layer's mask 0 key clear costs %.2f ms and the rest scan's keyed read %.2f ms for "
               "the whole %dx%d layer (keyed %s)\n",
               frame, poses, frame * kTakeLeaveFrames, kTakeLeaveFrames, clear / 1e6, scan / 1e6, lq.s.w, lq.s.h,
               all_keyed ? "yes" : "no");
    }
    sc.runs = true;
    {
        int tx = px(tok::npArtX) + std_px(tok::npArt) / 2, rx = px(tok::npRingCx1);
        int ty = std::clamp(cuts[5], 0, kPortraitH), ry = std::clamp(cuts[8], 0, kPortraitH);
        std::vector<std::pair<Rect, uint16_t>> parts;
        for (size_t i = 0; i < bands.size(); i++) {
            Rect b = bands[i];
            int cx = b.y0 == ty ? tx : b.y0 == ry ? rx : 0;
            if (cx > 0 && cx < kPortraitW) {
                parts.push_back({Rect{0, b.y0, cx, b.y1}, layers[i]});
                parts.push_back({Rect{cx, b.y0, kPortraitW, b.y1}, layers[i]});
            } else {
                parts.push_back({b, layers[i]});
            }
        }
        f.reset(tok::color_bg, "zm np open", 0, 0, kFrameFull);
        Xform at = zm_np_cam(60 - 500 / 8.0, hinge, 0, pd);
        for (size_t i = 0; i < parts.size(); i++)
            quad((uint16_t)(2 + i), parts[i].second, parts[i].first, at, 256, true);
        printf("zm np open 500 parts: the arrive parts in %zu rects at the 500 ms pose (60 - ms / 8 deg)\n",
               parts.size());
        snprintf(name, sizeof name, "zm np open 500 parts");
        line(sc, kScreen, {});
        std::vector<Pix> on = out.pix;
        sc.hoist = false;
        snprintf(name, sizeof name, "zm np open 500 parts no hoist");
        line(sc, kScreen, {});
        printf("%s: equal to the hoisted runs %s\n", name, out.pix == on ? "yes" : "NO");
        sc.hoist = true;
    }
    printf("zm np close: board %s, synthetic poses (plane -ms / 10 deg about the T8 out hinge, under page 30 - ms / "
           "10 deg), the under page in %zu bands\n",
           board::kName, bands.size());
    int out_hinge = px(tok::motion_t8OutHinge), in_d = px(tok::motion_t8InD);
    auto turn = [](double deg, int hinge, int d, fx eye) {
        Xform xf;
        xf.angle = (fx)(deg * kOne);
        xf.hinge = hinge;
        xf.d = std::max(1, d);
        xf.eye = fx_round(fx_mul(eye, fx_int(kPortraitH)));
        return xf;
    };
    std::vector<TurnCol> tc;
    std::vector<WarpRow> rows(kPortraitW);
    for (int ms : {100, 200, 300}) {
        Xform plane = turn(-ms / 10.0, out_hinge, px(tok::motion_perspective), tok::motion_t8OutEye);
        Xform in = turn(30 - ms / 10.0, 0, in_d, tok::motion_t8InEye);
        int a = ms >= 200 ? 256 : 128;
        auto t8 = [&](bool whole_only) {
            f.reset(tok::color_bg, "zm np close", 0, 0, kFrameFull);
            quad(1, kZsNp, kScreen, plane, 256, false);
            for (size_t i = 0; !whole_only && i < bands.size(); i++)
                quad((uint16_t)(2 + i), kZsPanel, bands[i], in, a, true);
        };
        t8(false);
        snprintf(name, sizeof name, "zm np close %d", ms);
        line(sc, kScreen, {});
        strip_pass(name, out, {}, [&](Rect r) { draw(sc, r); });
        snprintf(name, sizeof name, "zm np close %d no skip", ms);
        line(ref, kScreen, {});
        snprintf(name, sizeof name, "zm np close %d cold", ms);
        line(sc, kScreen, cold);
        sc.prefetch = false;
        snprintf(name, sizeof name, "zm np close %d no prefetch", ms);
        line(sc, kScreen, {});
        if constexpr (!board::kWarpPrefetch) {
            sc.prefetch = true;
            snprintf(name, sizeof name, "zm np close %d prefetch", ms);
            line(sc, kScreen, {});
        }
        sc.prefetch = board::kWarpPrefetch;
        t8(true);
        snprintf(name, sizeof name, "zm np close %d whole only", ms);
        line(sc, kScreen, {});
        turnstile_rows(plane.angle, plane.hinge, plane.d, rows.data(), plane.camera(), 0);
        snprintf(name, sizeof name, "zm np close %d whole only ref", ms);
        Surface ns = np.surface(), os = out.surface();
        int64_t t = bench(name, kPx, [&] {
            zm_rows_warp<LiveF>(ns, os, rows.data(), tok::color_bg, 256, plane.eye, 0, tc);
        });
        zm_report(name + 3, t, kZmFrame);
        snprintf(name, sizeof name, "zm np close %d whole only kernel", ms);
        t = bench(name, kPx, [&] {
            warp(ns, os, rows.data(), tok::color_bg, 256, true, plane.eye, 0, 0, nullptr, board::kWarpPrefetch,
                 board::kWarpRowWalk);
        });
        zm_report(name + 3, t, kZmFrame);
        snprintf(name, sizeof name, "zm np close %d whole only kernel %s", ms,
                 board::kWarpPrefetch ? "no prefetch" : "prefetch");
        t = bench(name, kPx, [&] {
            warp(ns, os, rows.data(), tok::color_bg, 256, true, plane.eye, 0, 0, nullptr, !board::kWarpPrefetch,
                 board::kWarpRowWalk);
        });
        zm_report(name + 3, t, kZmFrame);
    }
}

void zm_t8_home_lines()
{
    if constexpr (!board::kMipPan)
        return;
    Rect panel{0, 0, std::min(kPortraitW, px(tok::qpW)), kPortraitH};
    Rect peek = projected_bounds(panel, qp_projection(0)).intersect(kScreen);
    int pw = std::max(1, peek.x1 - peek.x0), ph = std::max(1, peek.y1 - peek.y0);
    std::vector<uint32_t> art((size_t)pw * ph);
    noise(art.data(), art.size());
    Image peek_img = Image::from_portrait(art.data(), pw, ph);
    Coverage ring;
    ring_coverage(px(tok::homeRingSize), std::max(1, px(tok::homeRingStroke)), ring);
    int rcx = px(tok::homeRingX), rcy = px(tok::homeRingY);
    int rr = px(tok::homeRingSize) / 2 + 1 + px(tok::homeRingHalo) + px(tok::homeRingHaloSpread);
    Rect ring_box = Rect{rcx - rr, rcy - rr, rcx + rr, rcy + rr}.intersect(kScreen);
    struct Text {
        Rect r;
        int a;
        std::vector<uint8_t> cov;
    };
    std::vector<Text> items;
    auto text = [](int x, int base, int w, int size, int a) {
        int h = std::max(4, size);
        w = std::max(1, std::min(kPortraitW - x, w));
        return Text{Rect{x, base - h * 3 / 4, x + w, base + h / 4}, a, zm_ink(w, h)};
    };
    int ip = text_px(tok::type_homeItem_size), sp = text_px(tok::type_homeSubtitle_size), x = px(tok::homeTextX);
    int sx = px(tok::homeTextX + tok::homeSubtitleX), drop = px(tok::homeSubtitleDrop) + sp, last = 0;
    const int names[] = {5, 9, 9, 7, 4, 8}, subs[] = {38, 13, 14, 10, 12, 29};
    for (int i = 0; i < 6; i++) {
        last = px(tok::homeFirstBaseline + i * tok::homePitch);
        items.push_back(text(x, last, ip * names[i] * 11 / 20, ip, 256));
        items.push_back(text(sx, last + drop, sp * subs[i] * 11 / 20, sp, alpha256(tok::type_homeSubtitle_alpha)));
    }
    int wp = text_px(tok::type_watermark_size);
    Text mark = text(x, std::max(px(tok::homeWatermarkBaseline), last + px(tok::homeWatermarkGap)), wp * 6 * 11 / 20,
                     wp, alpha256(tok::type_watermark_alpha));
    auto draw = [](Canvas& c, const Text& t) {
        if (!t.r.intersect(c.clip()).empty())
            c.coverage(t.cov.data(), t.r.x1 - t.r.x0, t.r.y1 - t.r.y0, t.r.x0, t.r.y0, 0xFFFFFF, t.a);
    };
    auto paint = [&](Canvas& c, bool peeked) {
        c.ground(c.clip(), tok::color_bg);
        if (peeked && !peek.intersect(c.clip()).empty())
            c.blit(peek_img, peek.x0, peek.y0, alpha256(tok::qpPeekAlpha));
        draw(c, mark);
        if (peeked && !ring_box.intersect(c.clip()).empty())
            c.coverage(ring.rot.data(), ring.w, ring.h, rcx - ring.w / 2, rcy - ring.h / 2, 0xFFFFFF, 256);
        for (const Text& t : items)
            draw(c, t);
    };
    Layer menu;
    {
        Canvas c(menu);
        paint(c, false);
    }
    const Rect rs[] = {peek, ring_box};
    long redrawn = 0;
    for (const Rect& r : rs)
        redrawn += (long)(r.x1 - r.x0) * (r.y1 - r.y0);
    Buffer whole, held;
    Surface ms = menu.surface(), hs = held.surface();
    int64_t tw = bench("zm t8 home snapshot whole", kPx, [&] {
        Canvas c(whole.surface());
        paint(c, true);
    });
    int64_t th = bench("zm t8 home snapshot", kPx, [&] {
        for (int y = 0; y < kPortraitH; y++)
            copy_px(hs.row(y), ms.row(y), kPortraitW);
        Canvas c(hs);
        for (const Rect& r : rs) {
            c.set_clip(r);
            paint(c, true);
        }
    });
    printf("zm t8 home snapshot: board %s, synthetic held menu layer (6 items, subtitles, watermark), the peek and "
           "the ring redrawn, %ld of %d px, held equals whole %s\n",
           board::kName, redrawn, kPx, held.pix == whole.pix ? "yes" : "NO");
    zm_report("t8 home snapshot whole", tw, kZmFrame);
    zm_report("t8 home snapshot", th, kZmFrame);
}

void zm_qp_playing_lines()
{
    int side = std_px(2 * tok::qpTile + tok::qpGutter), th = kThumbSizes[0];
    for (int s : kThumbSizes)
        if (std::abs(s - side) < std::abs(th - side))
            th = s;
    std::vector<uint32_t> art((size_t)th * th);
    noise(art.data(), art.size());
    Image img = Image::from_portrait(art.data(), th, th);
    int x = std::max(0, (kPortraitW - side) / 2), y = std::max(0, (kPortraitH - side) / 2);
    Rect r{x, y, x + side, y + side};
    ArtKeep<Canvas::T> keep;
    Buffer ref, held;
    auto draw = [&](Buffer& b, ArtKeep<Canvas::T>* k, uint32_t key) {
        Canvas c(b.surface());
        c.fill(r, tok::color_tile);
        c.blit_bilinear(img, Rect64{r.x0 * 64, r.y0 * 64, r.x1 * 64, r.y1 * 64}, 256, k, key);
    };
    int64_t t0 = bench("zm qp playing rest ref", side * side, [&] { draw(ref, nullptr, 0); });
    int64_t t1 = bench("zm qp playing rest", side * side, [&] { draw(held, &keep, 1); });
    printf("zm qp playing: board %s, the %d px thumb onto the %d px Playing art, %zu bytes held, held equals ref %s\n",
           board::kName, th, side, keep.rgb.capacity() * sizeof(Canvas::T) + keep.cov.capacity(),
           held.pix == ref.pix ? "yes" : "NO");
    zm_report("qp playing rest ref", t0, kZmFrame);
    zm_report("qp playing rest", t1, kZmFrame);
}

void zm_scenes()
{
    char name[96];
    ZmNp np;
    Buffer out, fb;
    ImageT<X888, LiveL> xa, xb;
    zm_np_photo(xa, 1);
    zm_np_photo(xb, 2);
    int plain[kPortraitH], fold[kPortraitH];
    zm_np_shade(plain, 0);
    zm_np_shade(fold, zm_np_rest());
    Image pa, pb, fa;
    zm_np_frame(xa, pa, plain);
    zm_np_frame(xb, pb, plain);
    zm_np_frame(xa, fa, fold);
    Image mix = pa;
    const uint32_t bg = tok::color_bg;
    printf("zm scenes: board %s, %zu now playing scenes, %d px\n", board::kName, zm_np_scenes().size(), kPx);
    auto content = [&](Canvas& c, bool art) {
        if (art)
            c.blit(np.art_img, np.art.x0, np.art.y0);
        for (size_t i = 0; i < np.rows.size(); i++)
            c.coverage(np.ink[i].data(), np.rows[i].x1 - np.rows[i].x0, np.rows[i].y1 - np.rows[i].y0, np.rows[i].x0,
                       np.rows[i].y0, 0xFFFFFF, 256);
        for (const Rect& r : np.rings)
            c.coverage(np.ring.rot.data(), np.ring.w, np.ring.h, r.x0, r.y0, 0xFFFFFF, 256);
    };
    auto draw = [&](const ZmNpScene& z, bool ref) {
        Canvas c(out.surface());
        Rect rs[4];
        int n = zm_np_rects(z.art, rs);
        if (z.mix) {
            Canvas mc(Surface{mix.mem.data()});
            ZmNpScene f = z;
            f.mix = false;
            if (ref) {
                mc.blit(pa, 0, 0);
                mc.blit(pb, 0, 0, z.a);
            } else {
                backdrop_mix(mc, {kScreen}, zm_np_program(f, pa, pb, fa));
            }
        }
        BackdropProgram prog = zm_np_program(z, z.mix ? mix : pa, z.old ? pb : pa, fa);
        for (int i = 0; i < n && !ref; i++)
            backdrop_mix(c, {rs[i]}, prog);
        for (int i = 0; i < n && ref; i++) {
            c.set_clip(rs[i]);
            Rect clip = c.clip();
            if (clip.empty())
                continue;
            if (z.mix) {
                c.fill(clip, bg);
                c.blit(mix, 0, 0);
            } else if (z.old) {
                c.blit(pa, 0, 0);
                c.blit(pb, 0, 0, z.a);
                if (z.dim > 0)
                    c.blend(clip, bg, z.dim);
            } else {
                shade_backdrop(xa, c.surface(), c.mask(), clip, z.folded ? fold : plain, bg);
            }
        }
        c.set_clip(kScreen);
        content(c, z.art);
        memcpy(fb.pix.data(), out.pix.data(), out.pix.size() * sizeof(Pix));
    };
    for (const ZmNpScene& z : zm_np_scenes()) {
        snprintf(name, sizeof name, "zm %s", z.name);
        zm_report(z.name, bench(name, kPx, [&] { draw(z, false); }), {14.80, 15.68, 14.80});
        snprintf(name, sizeof name, "zm %s ref", z.name);
        int64_t ref = bench(name, kPx, [&] { draw(z, true); });
        snprintf(name, sizeof name, "%s ref", z.name);
        zm_report(name, ref, {14.80, 15.68, 14.80});
    }
    zm_glow_lines();
    zm_frame_glow_lines();
    zm_wake_lines();
    zm_saver_lines();
    zm_pan_lines();
    zm_band_lines();
    zm_overlay_lines();
    zm_move_lines();
    zm_np_warp_lines();
    zm_t8_home_lines();
    zm_qp_playing_lines();
}

void zm_moves()
{
    char name[96];
    struct MoveSrc : ZmSrc {
        bool key = false;
        bool strip(uint16_t id, int row, uint32_t& rgb, int& a) const override
        {
            if (!ZmSrc::strip(id, row, rgb, a))
                return false;
            if (key)
                rgb = tok::color_bg;
            return true;
        }
    } src;
    Layer list, grid;
    zk_page(list, 1);
    zk_page(grid, 0);
    src.refs = {zm_ref(list, LayerFmt::Masked), zm_ref(grid, LayerFmt::Masked)};
    const int w = kPortraitW, h = kPortraitH;
    int gtop = alpha256(tok::pageSurface_alphaTop);
    src.grad.resize((size_t)h);
    for (int y = 0; y < h; y++)
        src.grad[(size_t)y] = blend_px(tok::color_bg, tok::accent_default, gtop - gtop * y / std::max(1, h));
    Buffer out;
    FrameScratch sc;
    auto fr = std::make_unique<Frame>();
    Frame& f = *fr;
    int64_t ground = bench("zm moves ground", kPx, [&] {
        Canvas c(out.surface());
        c.ground(kScreen, tok::color_bg);
    });
    double gms = ground / 1e6 + 0.5;
    auto strip = [&](uint16_t id, int a) {
        if (Op* o = f.add(OpKind::Strip, id)) {
            o->layer = kZmStrip;
            o->src = kScreen;
            o->a = a;
        }
    };
    const int pairs[][2] = {{256, 0}, {192, 0}, {128, 128}, {64, 192}};
    for (bool key : {false, true})
        for (const auto& pa : pairs) {
            src.key = key;
            f.reset(tok::color_bg, "zm", 0, 0, kFrameFull);
            strip(1, pa[0]);
            strip(2, pa[1]);
            uint32_t rows = sc.fold_rows, frames = sc.frames;
            snprintf(name, sizeof name, "zm pop ground a%d a%d%s", pa[0], pa[1], key ? " key" : "");
            int64_t t = zm_draw(name, f, out, src, sc);
            printf("%s: %u fold rows a frame\n", name, (sc.fold_rows - rows) / std::max(1u, sc.frames - frames));
            zm_report(name + 3, t, {gms, gms, gms});
        }
    src.key = false;
    for (int kind : {1, 0}) {
        const Layer& l = kind ? list : grid;
        long inked = std::count_if(l.mask.begin(), l.mask.end(), [](uint8_t m) { return m != 0; });
        printf("zm page fade %s: %ld of %d px inked\n", kind ? "list" : "grid", inked, kPx);
        for (bool over : {false, true})
            for (int a : {64, 128, 200}) {
                f.reset(tok::color_bg, "zm", 0, 0, kFrameFull);
                if (over)
                    strip(1, 256);
                if (Op* o = f.add(OpKind::Quad, 3)) {
                    o->layer = kind ? 0 : 1;
                    o->src = kScreen;
                    o->a = a;
                }
                snprintf(name, sizeof name, "zm page fade %s a%d%s", kind ? "list" : "grid", a,
                         over ? " over gradient" : "");
                int64_t t = zm_draw(name, f, out, src, sc);
                zm_report(name + 3, t - ground, kind ? ZmTarget{4.00, 0.90, 0} : ZmTarget{8.00, 1.80, 0});
            }
    }
    int hh = std::min(h, std_px(tok::type_pageHeader_size)), ih = std::min(h / 7, std_px(tok::type_homeItem_size));
    int iw = w * 2 / 3, step = ih + ih / 3;
    std::vector<uint8_t> head = zk_glyphs(w, hh), item = zk_glyphs(iw, ih);
    printf("zm text cover: header %dx%d, %ld covered px; items 6 of %dx%d, %ld covered px each\n", w, hh,
           (long)std::count_if(head.begin(), head.end(), [](uint8_t c) { return c != 0; }), iw, ih,
           (long)std::count_if(item.begin(), item.end(), [](uint8_t c) { return c != 0; }));
    for (int a : {69, 160, 256}) {
        snprintf(name, sizeof name, "zm text cover header a%d", a);
        int64_t t = bench(name, kPx, [&] {
            Canvas c(out.surface());
            c.coverage(head.data(), w, hh, 0, 0, 0xFFFFFF, a);
        });
        zm_report(name + 3, t, {1.90, 0.50, 0});
        snprintf(name, sizeof name, "zm text cover items a%d", a);
        t = bench(name, kPx, [&] {
            Canvas c(out.surface());
            for (int i = 0; i < 6; i++)
                c.coverage(item.data(), iw, ih, w / 12, i * step, 0xFFFFFF, a);
        });
        zm_report(name + 3, t, {2.50, 0.60, 0});
    }
}

struct BdOldMix {
    uint16_t fill = 0, dim = 0;
    int a = 0, a1 = 0, k = 0;
};

uint32_t bd_old_pair(uint32_t d, uint32_t s, uint32_t a)
{
    uint32_t ia = 256 - a;
    uint32_t b = ((s & 0x001F001Fu) * a + (d & 0x001F001Fu) * ia + 0x00800080u) >> 8 & 0x001F001Fu;
    uint32_t g = ((s >> 5 & 0x003F003Fu) * a + (d >> 5 & 0x003F003Fu) * ia + 0x00800080u) >> 8 & 0x003F003Fu;
    uint32_t r = ((s >> 11 & 0x001F001Fu) * a + (d >> 11 & 0x001F001Fu) * ia + 0x00800080u) >> 8 & 0x001F001Fu;
    return b | g << 5 | r << 11;
}

[[gnu::noinline]] void bd_old_line(uint16_t* d, const uint16_t* c, const uint16_t* s, const BdOldMix& m, int n)
{
    uint32_t w0 = (uint32_t)m.fill | (uint32_t)m.fill << 16;
    Blend565 dim(m.dim, m.k);
    for (int i = 0; i + 1 < n; i += 2) {
        uint32_t w = c ? *(const PixPair*)(c + i) : w0;
        w = bd_old_pair(w, *(const PixPair*)(s + i), (uint32_t)m.a);
        if (m.k)
            w = dim.pair(w);
        *(volatile PixPair*)(d + i) = w;
    }
}

[[gnu::noinline]] void bd_hand_line(uint16_t* d, const uint16_t* s0, const uint16_t* s1, const BdOldMix& m, int n)
{
    uint32_t w0 = (uint32_t)m.fill | (uint32_t)m.fill << 16;
    Blend565 dim(m.dim, m.k);
    for (int i = 0; i + 1 < n; i += 2) {
        uint32_t w = bd_old_pair(w0, *(const PixPair*)(s0 + i), (uint32_t)m.a);
        w = bd_old_pair(w, *(const PixPair*)(s1 + i), (uint32_t)m.a1);
        if (m.k)
            w = dim.pair(w);
        *(volatile PixPair*)(d + i) = w;
    }
}

[[gnu::noinline]] void bd_lerp_line(uint16_t* d, const uint16_t* c, const uint16_t* s, const BdOldMix& in, int n)
{
    const uint32_t a = (uint32_t)in.a, kb = (31u * (256u - a) + 128u) * 0x10001u;
    const uint32_t kg = (63u * (256u - a) + 128u) * 0x10001u;
    Blend565 dim(in.dim, in.k);
    for (int i = 0; i + 1 < n; i += 2) {
        uint32_t w = *(const PixPair*)(c + i), v = *(const PixPair*)(s + i);
        uint32_t xb = (w & 0x001F001Fu) ^ 0x001F001Fu, xg = (w >> 5 & 0x003F003Fu) ^ 0x003F003Fu;
        uint32_t xr = (w >> 11 & 0x001F001Fu) ^ 0x001F001Fu;
        uint32_t b = (((v & 0x001F001Fu) + xb) * a + kb) >> 8 & 0x00FF00FFu;
        uint32_t g = (((v >> 5 & 0x003F003Fu) + xg) * a + kg) >> 8 & 0x00FF00FFu;
        uint32_t r = (((v >> 11 & 0x001F001Fu) + xr) * a + kb) >> 8 & 0x00FF00FFu;
        uint32_t o = (b - xb) | (g - xg) << 5 | (r - xr) << 11;
        *(volatile PixPair*)(d + i) = in.k ? dim.pair(o) : o;
    }
}

[[gnu::noinline]] void bd_memo_line(uint16_t* d, const uint16_t* c, const uint16_t* s, const BdOldMix& in, int n)
{
    const uint32_t a = (uint32_t)in.a;
    Blend565 dim(in.dim, in.k);
    auto word = [&](uint32_t cw, uint32_t sw) {
        uint32_t w = bd_old_pair(cw, sw, a);
        return in.k ? dim.pair(w) : w;
    };
    uint32_t lc = 0, ls = 0, lw = word(0, 0);
    for (int i = 0; i + 1 < n; i += 2) {
        uint32_t cw = *(const PixPair*)(c + i), sw = *(const PixPair*)(s + i);
        if (cw != lc || sw != ls) {
            lc = cw;
            ls = sw;
            lw = word(cw, sw);
        }
        *(volatile PixPair*)(d + i) = lw;
    }
}

[[gnu::noinline]] void bd_pref_line(uint16_t* d, const uint16_t* c, const uint16_t* s, const BdOldMix& in, int n)
{
    const uint32_t a = (uint32_t)in.a, kb = (31u * (256u - a) + 128u) * 0x10001u;
    const uint32_t kg = (63u * (256u - a) + 128u) * 0x10001u;
    Blend565 dim(in.dim, in.k);
    auto word = [&](uint32_t w, uint32_t v) {
        uint32_t xb = (w & 0x001F001Fu) ^ 0x001F001Fu, xg = (w >> 5 & 0x003F003Fu) ^ 0x003F003Fu;
        uint32_t xr = (w >> 11 & 0x001F001Fu) ^ 0x001F001Fu;
        uint32_t b = (((v & 0x001F001Fu) + xb) * a + kb) >> 8 & 0x00FF00FFu;
        uint32_t g = (((v >> 5 & 0x003F003Fu) + xg) * a + kg) >> 8 & 0x00FF00FFu;
        uint32_t r = (((v >> 11 & 0x001F001Fu) + xr) * a + kb) >> 8 & 0x00FF00FFu;
        uint32_t o = (b - xb) | (g - xg) << 5 | (r - xr) << 11;
        return in.k ? dim.pair(o) : o;
    };
    uint32_t lc = 0, ls = 0, lw = word(0, 0);
    for (int i = 0; i + 1 < n; i += 2) {
        if ((i & 15) == 0) {
            __builtin_prefetch(c + i + 64);
            __builtin_prefetch(s + i + 64);
        }
        uint32_t cw = *(const PixPair*)(c + i), sw = *(const PixPair*)(s + i);
        if (cw != lc || sw != ls) {
            lc = cw;
            ls = sw;
            lw = word(cw, sw);
        }
        *(volatile PixPair*)(d + i) = lw;
    }
}

double bd_repeats(const Image& f, const Image* g = nullptr)
{
    if (!std::is_same_v<LiveF, R565>)
        return 0;
    size_t same = 0, words = 0;
    for (int y = 0; y < f.h; y++) {
        const uint16_t* r = (const uint16_t*)f.mem.data() + (size_t)y * f.w;
        const uint16_t* q = g ? (const uint16_t*)g->mem.data() + (size_t)y * f.w : r;
        uint32_t last = 0, qlast = 0;
        for (int x = 0; x + 1 < f.w; x += 2) {
            uint32_t w = r[x] | (uint32_t)r[x + 1] << 16, v = q[x] | (uint32_t)q[x + 1] << 16;
            same += w == last && v == qlast;
            words++;
            last = w;
            qlast = v;
        }
    }
    return words ? 100.0 * (double)same / (double)words : 0;
}

void bd_forms(const std::vector<std::string>& raws)
{
    ImageT<X888, LiveL> xa, xb;
    zm_np_photo(xa, 1);
    zm_np_photo(xb, 2);
    int plain[kPortraitH];
    zm_np_shade(plain, 0);
    Image pa, pb;
    zm_np_frame(xa, pa, plain);
    zm_np_frame(xb, pb, plain);
    std::vector<std::pair<std::string, Image>> covers;
    std::vector<Image> folds;
    int fold_tab[kPortraitH];
    zm_np_shade(fold_tab, zm_np_rest());
    for (const std::string& path : raws) {
        ImageT<X888, LiveL> x;
        x.w = kPortraitW;
        x.h = kPortraitH;
        x.mem.assign((size_t)kPx, 0);
        if (!load_raw(path, x.mem.data(), x.mem.size() * sizeof(uint32_t))) {
            printf("bd: %s: want %zu bytes of BGRA\n", path.c_str(), x.mem.size() * sizeof(uint32_t));
            continue;
        }
        for (uint32_t& v : x.mem)
            v &= 0xFFFFFF;
        Image f, ff;
        zm_np_frame(x, f, plain);
        zm_np_frame(x, ff, fold_tab);
        covers.push_back({path, std::move(f)});
        folds.push_back(std::move(ff));
    }
    Buffer out, old;
    const uint32_t bg = tok::color_bg;
    char name[96];
    printf("bd: board %s, the photo fade from bg and the cross fade of two shaded frames, full screen, %d px\n",
           board::kName, kPx);
    auto mix = [&](Buffer& b, const Image* copy, const Image& src, int a, int k, Rect r = kScreen) {
        BackdropProgram p;
        p.fill = p.dim = bg;
        if (copy)
            p.copy = frame_view(copy);
        p.src[0] = frame_view(&src);
        p.a[0] = a;
        p.k = k;
        Canvas c(b.surface());
        backdrop_mix(c, {r}, p);
    };
    bench("bd copy rest", kPx, [&] {
        BackdropProgram p;
        p.copy = frame_view(&pa);
        Canvas c(out.surface());
        backdrop_mix(c, {kScreen}, p);
    });
    bench("bd shade_backdrop", kPx, [&] {
        Canvas c(out.surface());
        shade_backdrop(xa, c.surface(), nullptr, kScreen, plain, bg);
    });
    printf("bd: the synthetic frame repeats %.1f %% of its pair words\n", bd_repeats(pa));
    for (int a : {64, 128, 192}) {
        snprintf(name, sizeof name, "bd fade a%d", a);
        bench(name, kPx, [&] { mix(out, nullptr, pa, a, 0); });
        strip_pass(name, out, {}, [&](Rect r) { mix(out, nullptr, pa, a, 0, r); });
        printf("bd fade a%d over a frame repeating %.1f %% of its pair words\n", a, bd_repeats(pa));
        snprintf(name, sizeof name, "bd cross a%d", a);
        bench(name, kPx, [&] { mix(out, &pb, pa, a, 0); });
        strip_pass(name, out, {}, [&](Rect r) { mix(out, &pb, pa, a, 0, r); });
    }
    snprintf(name, sizeof name, "bd cross a128 k%d", zm_np_rest());
    bench(name, kPx, [&] { mix(out, &pb, pa, 128, zm_np_rest()); });
    strip_pass(name, out, {}, [&](Rect r) { mix(out, &pb, pa, 128, zm_np_rest(), r); });
    {
        Image f;
        f.w = kPortraitW;
        f.h = kPortraitH;
        f.mem.resize((size_t)kPx);
        bench("bd mix build a128", kPx, [&] {
            BackdropProgram p;
            p.fill = p.dim = bg;
            p.copy = frame_view(&pb);
            p.src[0] = frame_view(&pa);
            p.a[0] = 128;
            Canvas c(Surface{f.mem.data()});
            backdrop_mix(c, {kScreen}, p);
        });
    }
    bench("bd hand a192 next a128", kPx, [&] {
        BackdropProgram p;
        p.fill = p.dim = bg;
        p.src[0] = frame_view(&pa);
        p.a[0] = 192;
        p.src[1] = frame_view(&pb);
        p.a[1] = 128;
        Canvas c(out.surface());
        backdrop_mix(c, {kScreen}, p);
    });
    for (const auto& cv : covers)
        for (int a : {64, 128, 192}) {
            snprintf(name, sizeof name, "bd fade a%d cover", a);
            bench(name, kPx, [&] { mix(out, nullptr, cv.second, a, 0); });
            printf("bd fade a%d cover %s repeats %.1f %% of its pair words\n", a, cv.first.c_str(),
                   bd_repeats(cv.second));
        }
    if (!std::is_same_v<LiveF, R565>)
        return;
    auto run_old = [&](const Image* copy, const Image& src, int a, int form, int k = 0, int a1 = 0) {
        BdOldMix m;
        m.fill = m.dim = (uint16_t)LiveF::pack(bg);
        m.a = a;
        m.a1 = a1;
        m.k = k;
        for (int y = 0; y < kPortraitH; y++) {
            uint16_t* d = (uint16_t*)old.pix.data() + (size_t)y * kPortraitW;
            const uint16_t* c = copy ? (const uint16_t*)copy->mem.data() + (size_t)y * kPortraitW : nullptr;
            const uint16_t* s = (const uint16_t*)src.mem.data() + (size_t)y * kPortraitW;
            if (form == 4)
                bd_pref_line(d, c, s, m, kPortraitW);
            else if (form == 3)
                bd_hand_line(d, c, s, m, kPortraitW);
            else if (form == 1)
                bd_lerp_line(d, c, s, m, kPortraitW);
            else if (form == 2)
                bd_memo_line(d, c, s, m, kPortraitW);
            else
                bd_old_line(d, c, s, m, kPortraitW);
        }
    };
    auto apart = [](const Buffer& x, const Buffer& y) {
        int most = 0;
        size_t off = 0;
        for (size_t i = 0; i < x.pix.size(); i++) {
            uint32_t u = (uint32_t)x.pix[i], v = (uint32_t)y.pix[i];
            int dr = std::abs((int)(u >> 11 & 31) - (int)(v >> 11 & 31));
            int dg = std::abs((int)(u >> 5 & 63) - (int)(v >> 5 & 63)), db = std::abs((int)(u & 31) - (int)(v & 31));
            int d = std::max({dr, dg, db});
            most = std::max(most, d);
            off += d != 0;
        }
        char b[64];
        snprintf(b, sizeof b, "max diff %d LSB, %.1f %% of px", most, 100.0 * (double)off / (double)x.pix.size());
        return std::string(b);
    };
    for (int a : {64, 128, 192})
        for (bool cross : {false, true}) {
            snprintf(name, sizeof name, "bd %s a%d pair_mix", cross ? "cross" : "fade", a);
            bench(name, kPx, [&] { run_old(cross ? &pb : nullptr, pa, a, 0); });
            mix(out, cross ? &pb : nullptr, pa, a, 0);
            if (!cross) {
                printf("bd fade a%d equals the pair_mix form %s\n", a, out.pix == old.pix ? "yes" : "NO");
                continue;
            }
            printf("bd cross a%d against the pair_mix form: %s\n", a, apart(out, old).c_str());
            snprintf(name, sizeof name, "bd cross a%d lerp", a);
            bench(name, kPx, [&] { run_old(&pb, pa, a, 1); });
        }
    for (size_t j = 0; j + 1 < covers.size(); j++) {
        const Image &was = covers[j].second, &cur = covers[j + 1].second;
        printf("bd cross covers %s over %s: both repeat %.1f %% of their pair words\n", covers[j + 1].first.c_str(),
               covers[j].first.c_str(), bd_repeats(cur, &was));
        for (int a : {64, 128, 192}) {
            snprintf(name, sizeof name, "bd cross a%d cover", a);
            bench(name, kPx, [&] { mix(out, &was, cur, a, 0); });
            snprintf(name, sizeof name, "bd cross a%d cover pair_mix", a);
            bench(name, kPx, [&] { run_old(&was, cur, a, 0); });
            printf("bd cross a%d cover against the pair_mix form: %s\n", a, apart(out, old).c_str());
            snprintf(name, sizeof name, "bd cross a%d cover lerp", a);
            bench(name, kPx, [&] { run_old(&was, cur, a, 1); });
            snprintf(name, sizeof name, "bd cross a%d cover pair_mix memo", a);
            bench(name, kPx, [&] { run_old(&was, cur, a, 2); });
        }
        {
            Image f;
            f.w = kPortraitW;
            f.h = kPortraitH;
            f.mem.resize((size_t)kPx);
            bench("bd mix build a128 cover", kPx, [&] {
                BackdropProgram p;
                p.fill = p.dim = bg;
                p.copy = frame_view(&was);
                p.src[0] = frame_view(&cur);
                p.a[0] = 128;
                Canvas c(Surface{f.mem.data()});
                backdrop_mix(c, {kScreen}, p);
            });
        }
        const int rest = zm_np_rest();
        snprintf(name, sizeof name, "bd cross a128 k%d cover", rest);
        bench(name, kPx, [&] { mix(out, &was, cur, 128, rest); });
        const struct {
            const char* what;
            int form;
        } forms[] = {{"pair_mix", 0}, {"lerp", 1}, {"pair_mix memo", 2}};
        for (const auto& f : forms) {
            snprintf(name, sizeof name, "bd cross a128 k%d cover %s", rest, f.what);
            bench(name, kPx, [&] { run_old(&was, cur, 128, f.form, rest); });
            printf("bd cross a128 k%d cover equals the %s form %s\n", rest, f.what, out.pix == old.pix ? "yes" : "NO");
        }
        snprintf(name, sizeof name, "bd cross a128 k%d cover prefetch", rest);
        bench(name, kPx, [&] { run_old(&was, cur, 128, 4, rest); });
        printf("bd cross a128 k%d cover equals the prefetch form %s\n", rest, out.pix == old.pix ? "yes" : "NO");
        Buffer fold_out;
        snprintf(name, sizeof name, "bd cross a128 k%d cover folded", rest);
        bench(name, kPx, [&] { mix(fold_out, &folds[j], folds[j + 1], 128, 0); });
        printf("bd cross a128 k%d cover folded against the dimmed cross: %s\n", rest, apart(out, fold_out).c_str());
        bench("bd hand a192 next a128 cover", kPx, [&] {
            BackdropProgram p;
            p.fill = p.dim = bg;
            p.src[0] = frame_view(&was);
            p.a[0] = 192;
            p.src[1] = frame_view(&cur);
            p.a[1] = 128;
            Canvas c(out.surface());
            backdrop_mix(c, {kScreen}, p);
        });
        bench("bd hand a192 next a128 cover pair_mix", kPx, [&] { run_old(&was, cur, 192, 3, 0, 128); });
        printf("bd hand a192 next a128 cover equals the pair_mix form %s\n", out.pix == old.pix ? "yes" : "NO");
    }
    ZmNp np;
    Surface lay = np.layer.surface();
    const uint8_t* al = np.layer.mask.data();
    size_t clear = (size_t)std::count(np.layer.mask.begin(), np.layer.mask.end(), (uint8_t)0);
    size_t solid = (size_t)std::count(np.layer.mask.begin(), np.layer.mask.end(), (uint8_t)255);
    printf("pm: the now playing content layer, %.1f %% clear, %.1f %% solid, the rest edges\n",
           100.0 * (double)clear / (double)kPx, 100.0 * (double)solid / (double)kPx);
    int pcx = fx_round(kPortraitW * tok::motion_nowPlayingOriginX);
    int pcy = fx_round(kPortraitH * tok::motion_nowPlayingOriginY);
    for (int a : {64, 128, 192, 256}) {
        Buffer one, gen;
        snprintf(name, sizeof name, "pm content one a%d", a);
        bench(name, kPx, [&] { blend_scaled_premul(lay, al, one.surface(), kOne, pcx, pcy, a); });
        snprintf(name, sizeof name, "pm content scaled a%d", a);
        bench(name, kPx, [&] { blend_scaled_premul(lay, al, gen.surface(), kOne - 1, pcx, pcy, a); });
        one.pix.assign(pa.mem.begin(), pa.mem.end());
        gen.pix.assign(pa.mem.begin(), pa.mem.end());
        blend_scaled_premul(lay, al, one.surface(), kOne, pcx, pcy, a);
        blend_scaled_premul(lay, al, gen.surface(), kOne - 1, pcx, pcy, a);
        printf("pm content a%d at scale one equals the scaled loop %s\n", a, one.pix == gen.pix ? "yes" : "NO");
    }
}

bool saver_font(const std::string& file, std::vector<uint8_t>& ttf, stbtt_fontinfo& font)
{
    FILE* f = fopen(file.c_str(), "rb");
    if (!f)
        return false;
    uint8_t buf[65536];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0)
        ttf.insert(ttf.end(), buf, buf + n);
    fclose(f);
    int off = ttf.empty() ? -1 : stbtt_GetFontOffsetForIndex(ttf.data(), 0);
    return off >= 0 && stbtt_InitFont(&font, ttf.data(), off);
}

struct SaverGlyph {
    int w = 0, h = 0, x = 0, y = 0;
    std::vector<uint8_t> rows, box;
};

struct SaverScale {
    float sc = 0, lift = 0, rise = 0;
};

SaverScale saver_scale(const stbtt_fontinfo& f, int px, bool han)
{
    int raw = (f.data[f.head + 18] << 8) | f.data[f.head + 19];
    bool on = han && fx_int(px) >= tok::fontHanMinPx;
    int u = on ? han_upem(raw, tok::fontHanEm) : raw, rise = on ? han_rise(raw, tok::fontHanRise) : 0;
    return {(float)px / u, (float)rise * u / raw, (float)rise * px / raw};
}

void saver_lane(const stbtt_fontinfo& f, const char* text, fx size, fx across, int angle, std::vector<SaverGlyph>& out,
                bool han = false)
{
    int px_ = text_px(size);
    SaverScale hs = saver_scale(f, px_, han);
    float sc = hs.sc, r = 0.70710678f;
    float cx = kPortraitW / 2.0f, cy = kPortraitH / 2.0f, c = (float)to_px(across) / 65536.0f;
    float nx = angle > 0 ? -r : r, ny = r, dx = r, dy = angle > 0 ? r : -r;
    float pen = -(float)std::max(kPortraitW, kPortraitH) / 2;
    for (const unsigned char* t = (const unsigned char*)text; *t;) {
        int cp = *t++, more = cp >= 0xF0 ? 3 : cp >= 0xE0 ? 2 : cp >= 0xC0 ? 1 : 0;
        cp &= more == 3 ? 0x07 : more == 2 ? 0x0F : more == 1 ? 0x1F : 0x7F;
        for (; more > 0 && *t; more--)
            cp = cp << 6 | (*t++ & 0x3F);
        int g = stbtt_FindGlyphIndex(&f, cp), adv, lsb;
        SaverGlyph q;
        RasterScope scope;
        if (turn_glyph(&f, sc, g, angle, q.w, q.h, q.x, q.y, q.rows, 0, 0, hs.lift)) {
            float ox = cx + c * nx + pen * dx, oy = cy + c * ny + pen * dy;
            q.x += (int)lroundf(ox);
            q.y += (int)lroundf(oy);
            q.box.assign((size_t)q.w * q.h, 0);
            size_t run = (size_t)q.h * 4;
            for (int y = 0; y < q.h; y++) {
                const uint8_t* hd = q.rows.data() + (size_t)y * 4;
                int a = hd[0] | hd[1] << 8, k = hd[2] | hd[3] << 8;
                for (int i = 0; i < k; i++)
                    q.box[LiveL::index(q.w, q.h, a + i, y)] = q.rows[run + i];
                run += k;
            }
            out.push_back(std::move(q));
        }
        stbtt_GetGlyphHMetrics(&f, g, &adv, &lsb);
        pen += adv * sc;
    }
}

void saver_forms()
{
    const char* env = getenv("FUNEOS_FONTS");
    const char* fenv = getenv("FUNEOS_FALLBACK");
    std::string dir = env ? env : "/usr/share/funeos/fonts", fall = fenv ? fenv : "/usr/resource/fonts";
    std::vector<uint8_t> semi, cjk;
    stbtt_fontinfo fs, fc;
    if (!saver_font(dir + "/selawksl.ttf", semi, fs)) {
        printf("saver: no font %s/selawksl.ttf, skipped\n", dir.c_str());
        return;
    }
    bool has_cjk = saver_font(fall + "/default.otf", cjk, fc);
    const struct {
        const char* name;
        fx size;
    } classes[] = {{"giant", tok::saverGiant},       {"giant digits", tok::saverGiantDigits},
                   {"giant cjk", tok::saverGiantCjk}, {"large", tok::saverLarge},
                   {"large black", tok::saverLargeBlack}, {"large cjk", tok::saverLargeCjk},
                   {"digits", tok::saverDigits},     {"row", tok::saverRow},
                   {"small", tok::saverSmall}};
    for (const auto& k : classes) {
        int p = text_px(k.size);
        for (int script = 0; script < (has_cjk ? 2 : 1); script++) {
            const stbtt_fontinfo& f = script ? fc : fs;
            int g = stbtt_FindGlyphIndex(&f, script ? 0x611B : 'W');
            SaverScale hs = saver_scale(f, p, script);
            float sc = hs.sc, ry = -hs.rise, wy = floorf(ry);
            ry -= wy;
            for (int angle : {0, 45, -45}) {
                char name[96];
                snprintf(name, sizeof name, "saver raster %s %d px %s %+d", k.name, p, script ? "cjk" : "W", angle);
                std::vector<uint8_t> out;
                int w = 0, h = 0, x0 = 0, y0 = 0, x1 = 0, y1 = 0;
                if (!angle)
                    stbtt_GetGlyphBitmapBoxSubpixel(&f, g, sc, sc, 0, ry, &x0, &y0, &x1, &y1);
                bench(name, 0, [&] {
                    RasterScope scope;
                    if (angle) {
                        turn_glyph(&f, sc, g, angle, w, h, x0, y0, out, 0, 0, hs.lift);
                    } else {
                        out.assign((size_t)(x1 - x0) * (y1 - y0), 0);
                        stbtt_MakeGlyphBitmapSubpixel(&f, out.data(), x1 - x0, y1 - y0, x1 - x0, sc, sc, 0, ry, g);
                    }
                }, 10);
                printf("%s bytes %zu\n", name, out.size());
            }
        }
    }
    const stbtt_fontinfo& big = has_cjk ? fc : fs;
    std::vector<SaverGlyph> d;
    saver_lane(fs, "0:15", tok::saverGiantDigits, tok::saverD1Across, 45, d);
    saver_lane(fs, "VENEEN", tok::saverD4Size, tok::saverD4Across, 45, d);
    saver_lane(fs, "VENEEN FIELDWORK VENEEN", tok::saverRow, tok::saverD2Across, 45, d);
    saver_lane(fs, "WE RODE AT NIGHT", tok::saverSmall, tok::saverD3Across, 45, d);
    if (has_cjk) {
        std::vector<SaverGlyph> c;
        saver_lane(big, "\xE5\x8F\x99\xE6\x83\x85", tok::saverGiantDigits, tok::saverD1Across, 45, c, true);
        d.insert(d.end(), std::make_move_iterator(c.begin()), std::make_move_iterator(c.end()));
    }
    std::vector<uint32_t> noise_art((size_t)std_px(np_lay().art) * std_px(np_lay().art));
    for (size_t i = 0; i < noise_art.size(); i++)
        noise_art[i] = (uint32_t)(i * 2654435761u) & 0xFFFFFF;
    Image art = Image::from_portrait(noise_art.data(), std_px(np_lay().art), std_px(np_lay().art)), tile;
    std::vector<uint8_t> tile_cov;
    bench("saver tile build d5 +45", 0, [&] { tile_into(art, text_px(tok::saverTileD5), text_px(tok::saverTileD5), 45, tile, tile_cov); }, 10);
    bench("saver tile build h1 0", 0, [&] {
        Image up;
        std::vector<uint8_t> none;
        tile_into(art, text_px(tok::saverTileH1), text_px(tok::saverTileH1), 0, up, none);
    }, 10);
    std::vector<uint32_t> slot_px((size_t)kSaverSlot * kSaverSlot);
    for (size_t i = 0; i < slot_px.size(); i++)
        slot_px[i] = (uint32_t)(i * 2654435761u) & 0xFFFFFF;
    Image slot = Image::from_portrait(slot_px.data(), kSaverSlot, kSaverSlot);
    struct CutRow {
        const char* label;
        fx size;
        int angle;
    };
    const char* const cut_forms[] = {"tile", "area", "box then area", "box then tile", "box then turn"};
    for (const CutRow& r : {CutRow{"s6", tok::saverTileS6, 0}, CutRow{"m", tok::saverTileM, 0},
                            CutRow{"h1", tok::saverTileH1, 0}, CutRow{"k3", tok::saverTileK3, 0},
                            CutRow{"a5", tok::saverTileA5, 45}}) {
        int w = std_px(r.size), s = kSaverSlot, form = cut_form(s, w, w, r.angle, true);
        char name[96];
        snprintf(name, sizeof name, "saver cut %s %d px from the %d px slot, %s%s", r.label, w, s, cut_forms[form],
                 r.angle ? ", packed" : "");
        bench(name, w * w, [&] {
            Image b;
            const Image& from = cut_box(slot, form, w, w, b);
            for (int k = 0; k < board::kSaverPhases; k++) {
                fx sx = (fx)(k * kOne / board::kSaverPhases), sy = r.angle ? sx : 0;
                Image t;
                std::vector<uint8_t> cov;
                cut_phase(from, form, w, w, r.angle, sx, sy, t, cov);
                if (r.angle) {
                    SpanTile sp;
                    pack_spans(t, cov, sp);
                }
            }
        }, 10);
    }
    std::vector<uint32_t> ground_px((size_t)kPx);
    for (size_t i = 0; i < ground_px.size(); i++)
        ground_px[i] = (uint32_t)(i * 40503u) & 0x3F3F3F;
    Image ground = Image::from_portrait(ground_px.data(), kPortraitW, kPortraitH);
    Buffer out;
    Canvas c(out.surface());
    for (auto [label, size] : {std::pair<const char*, fx>{"h1", tok::saverTileH1}, {"k3", tok::saverTileK3}}) {
        int s = std_px(size);
        Image up, turn;
        std::vector<uint8_t> edge, plane;
        tile_into(art, s, s, 0, up, edge, kOne / board::kSaverPhases, 0, true);
        tile_into(art, s, s, 45, turn, plane, kOne / board::kSaverPhases, kOne / board::kSaverPhases);
        char name[96];
        snprintf(name, sizeof name, "saver tile copy %s %d px edges", label, s);
        bench(name, up.w * up.h, [&] { c.blit_edges(up, edge.data(), false, kPortraitW / 2 - up.w / 2, 0, 256); });
        snprintf(name, sizeof name, "saver tile copy %s %d px 45 deg plane", label, s);
        bench(name, turn.w * turn.h,
              [&] { c.blit_cov(turn, plane.data(), kPortraitW / 2 - turn.w / 2, 0, 256); });
        SpanTile spans;
        pack_spans(turn, plane, spans);
        snprintf(name, sizeof name, "saver tile copy %s %d px 45 deg spans %zu of %zu B", label, s, spans.bytes(),
                 turn.mem.size() * sizeof(Pix) + plane.size());
        bench(name, turn.w * turn.h, [&] { c.blit_spans(spans, kPortraitW / 2 - turn.w / 2, 0, 256); });
    }
    size_t span_bytes = 0, box_bytes = 0;
    for (const SaverGlyph& g : d) {
        span_bytes += g.rows.size();
        box_bytes += g.box.size();
    }
    printf("saver d composite: %zu glyphs, %zu kB as spans, %zu kB as boxes, tile %zu kB\n", d.size(), span_bytes >> 10,
           box_bytes >> 10, (tile.mem.size() * sizeof(Pix) + tile_cov.size()) >> 10);
    for (bool spans : {true, false}) {
        bench(spans ? "saver d composite spans" : "saver d composite boxes", kPx, [&] {
            c.blit(ground, 0, 0);
            for (const SaverGlyph& g : d)
                if (spans)
                    c.spans(g.rows.data(), g.h, g.x, g.y, 0xFFFFFF, 256);
                else
                    c.coverage(g.box.data(), g.w, g.h, g.x, g.y, 0xFFFFFF, 256);
            c.blit_cov(tile, tile_cov.data(), kPortraitW / 2 - tile.w / 2, kPortraitH / 3, 256);
        });
    }
    const struct {
        const char* text;
        fx size, base;
    } e[] = {{"VENEEN", tok::saverGiant, tok::saverE1Across},
             {"WE RODE AT NIGHT", tok::saverRowE, tok::saverE2Across},
             {"VENEEN", tok::saverSmallE, tok::saverE3Across},
             {"WE RODE AT NIGHT 1:15", tok::type_saverFourth_size, tok::saverFourthBaseline}};
    struct Up {
        int x, y, w, h;
        std::vector<uint8_t> cov;
    };
    std::vector<Up> ups;
    Rect bands;
    for (const auto& l : e) {
        int p = text_px(l.size), base = px(l.base);
        float sc = stbtt_ScaleForMappingEmToPixels(&fs, (float)p), pen = kPortraitW / 4.0f;
        for (const char* t = l.text; *t; t++) {
            int g = stbtt_FindGlyphIndex(&fs, (unsigned char)*t), adv, lsb, x0, y0, x1, y1;
            stbtt_GetGlyphBitmapBox(&fs, g, sc, sc, &x0, &y0, &x1, &y1);
            if (x1 > x0 && y1 > y0) {
                Up u{(int)pen + x0, base + y0, x1 - x0, y1 - y0, {}};
                std::vector<uint8_t> tmp((size_t)u.w * u.h);
                RasterScope scope;
                stbtt_MakeGlyphBitmap(&fs, tmp.data(), u.w, u.h, u.w, sc, sc, g);
                u.cov.resize(tmp.size());
                for (int y = 0; y < u.h; y++)
                    for (int x = 0; x < u.w; x++)
                        u.cov[LiveL::index(u.w, u.h, x, y)] = tmp[(size_t)y * u.w + x];
                bands = bands.unite(Rect{0, u.y, kPortraitW, u.y + u.h}.intersect(kScreen));
                ups.push_back(std::move(u));
            }
            stbtt_GetGlyphHMetrics(&fs, g, &adv, &lsb);
            pen += adv * sc;
        }
    }
    printf("saver e bands: rows %d to %d of %d\n", bands.y0, bands.y1, kPortraitH);
    for (bool full : {false, true}) {
        Rect r = full ? kScreen : bands;
        bench(full ? "saver e full frame" : "saver e bands", (r.x1 - r.x0) * (r.y1 - r.y0), [&] {
            c.set_clip(r);
            c.blit(ground, 0, 0);
            for (const Up& u : ups)
                c.coverage(u.cov.data(), u.w, u.h, u.x, u.y, 0xFFFFFF, 256);
            c.set_clip(kScreen);
        });
    }
}

struct AlbTap {
    int i0, i1, w, cov;
};

void alb_old_taps(int n, int r0, int r1, int src, std::vector<AlbTap>& out)
{
    out.resize((size_t)n);
    int64_t d = r1 - r0;
    for (int k = 0; k < n; k++) {
        int p = k * 64;
        int64_t v = std::clamp<int64_t>(((int64_t)(p + 32 - r0) * src * 256) / d - 128, 0, (int64_t)(src - 1) * 256);
        AlbTap& t = out[(size_t)k];
        t.i0 = (int)(v >> 8);
        t.w = (int)(v & 255);
        t.i1 = std::min(t.i0 + 1, src - 1);
        t.cov = pd_span64(p, r0, r1);
    }
}

template <class F>
void alb_old_bilinear(const ImageT<F, Rows>& img, Rect64 r, Rect out, Rect part, std::vector<typename F::T>& rgb,
                      std::vector<uint8_t>& cov)
{
    static std::vector<AlbTap> cols, rows;
    int ow = out.x1 - out.x0, oh = out.y1 - out.y0, pw = part.x1 - part.x0;
    rgb.assign((size_t)pw * (part.y1 - part.y0), 0);
    cov.assign((size_t)pw * (part.y1 - part.y0), 0);
    alb_old_taps(ow, r.x0, r.x1, img.w, cols);
    alb_old_taps(oh, r.y0, r.y1, img.h, rows);
    auto at = [&](int sx, int sy) { return F::unpack(img.at(sx, sy)); };
    for (int j = part.y0; j < part.y1; j++) {
        const AlbTap& ty = rows[(size_t)j];
        if (!ty.cov)
            continue;
        for (int i = part.x0; i < part.x1; i++) {
            const AlbTap& tx = cols[(size_t)i];
            if (!tx.cov)
                continue;
            uint32_t p00 = at(tx.i0, ty.i0), p10 = at(tx.i1, ty.i0), p01 = at(tx.i0, ty.i1), p11 = at(tx.i1, ty.i1);
            uint32_t o = 0;
            for (int sh = 0; sh < 24; sh += 8) {
                int c00 = p00 >> sh & 255, c10 = p10 >> sh & 255, c01 = p01 >> sh & 255, c11 = p11 >> sh & 255;
                int top = c00 * (256 - tx.w) + c10 * tx.w, bot = c01 * (256 - tx.w) + c11 * tx.w;
                o |= (uint32_t)((top * (256 - ty.w) + bot * ty.w + 32768) >> 16) << sh;
            }
            size_t k = (size_t)(j - part.y0) * pw + (i - part.x0);
            rgb[k] = F::pack(o);
            cov[k] = (uint8_t)std::min(255, tx.cov * ty.cov * 255 / 4096);
        }
    }
}

template <class F>
void alb_old_blit(CanvasT<F, Rows>& c, const ImageT<F, Rows>& img, Rect64 r, int a, ArtKeep<typename F::T>* keep,
                  uint32_t key)
{
    using T = typename F::T;
    SurfaceT<F, Rows> s = c.surface();
    uint8_t* m = c.mask();
    Rect clip = c.clip();
    if (a <= 0 || img.w <= 0 || img.h <= 0 || r.x1 <= r.x0 || r.y1 <= r.y0)
        return;
    Rect out = r.outer();
    Rect part = out.intersect(clip);
    if (part.empty())
        return;
    int ox = out.x0, oy = out.y0;
    Rect64 local{r.x0 - ox * 64, r.y0 - oy * 64, r.x1 - ox * 64, r.y1 - oy * 64};
    Rect lo{0, 0, out.x1 - ox, out.y1 - oy};
    static ArtKeep<T> tmp;
    ArtKeep<T>* k = &tmp;
    Rect shown = out.intersect(s.rect());
    bool whole = part.x0 == shown.x0 && part.y0 == shown.y0 && part.x1 == shown.x1 && part.y1 == shown.y1;
    bool same = keep && keep->w == img.w && keep->h == img.h && keep->ox == local.x0 && keep->oy == local.y0 &&
                keep->dw == local.x1 - local.x0 && keep->dh == local.y1 - local.y0;
    auto place = [&] {
        keep->w = img.w;
        keep->h = img.h;
        keep->ox = local.x0;
        keep->oy = local.y0;
        keep->dw = local.x1 - local.x0;
        keep->dh = local.y1 - local.y0;
        keep->ow = lo.x1;
        keep->oh = lo.y1;
    };
    if (keep && key && keep->key == key && same) {
        k = keep;
    } else if (keep && key && whole) {
        place();
        keep->key = keep->pend = key;
        keep->writes = 0;
        alb_old_bilinear(img, local, lo, lo, keep->rgb, keep->cov);
        keep->marks.assign((size_t)lo.y1, 1);
        keep->marked = lo.y1;
        k = keep;
    } else {
        k->x0 = part.x0 - ox;
        k->y0 = part.y0 - oy;
        k->ow = part.x1 - part.x0;
        k->oh = part.y1 - part.y0;
        alb_old_bilinear(img, local, lo, Rect{k->x0, k->y0, k->x0 + k->ow, k->y0 + k->oh}, k->rgb, k->cov);
        if (keep && key && part.x0 == out.x0 && part.x1 == out.x1) {
            size_t n = (size_t)lo.x1 * lo.y1;
            if (keep->pend != key || !same || keep->rgb.size() != n || keep->cov.size() != n ||
                keep->marks.size() != (size_t)lo.y1) {
                place();
                keep->key = 0;
                keep->pend = key;
                keep->rgb.assign(n, 0);
                keep->cov.assign(n, 0);
                keep->marks.assign((size_t)lo.y1, 0);
                keep->marked = keep->writes = 0;
            }
            for (int j = 0; j < k->oh; j++) {
                size_t from = (size_t)j * k->ow, to = (size_t)(k->y0 + j) * lo.x1;
                std::copy(k->rgb.begin() + from, k->rgb.begin() + from + k->ow, keep->rgb.begin() + to);
                std::copy(k->cov.begin() + from, k->cov.begin() + from + k->ow, keep->cov.begin() + to);
                uint8_t& mk = keep->marks[(size_t)(k->y0 + j)];
                keep->marked += !mk;
                mk = 1;
            }
            keep->writes++;
            if (keep->marked == lo.y1)
                keep->key = key;
        }
    }
    int kx = ox + k->x0, ky = oy + k->y0;
    Rect d = Rect{kx, ky, kx + k->ow, ky + k->oh}.intersect(clip);
    for (int y = d.y0; y < d.y1; y++)
        for (int x = d.x0; x < d.x1; x++) {
            size_t i = (size_t)(y - ky) * k->ow + (x - kx);
            int cv = k->cov[i];
            if (!cv)
                continue;
            size_t si = s.index(x, y);
            T& o = s.px[si];
            int aa = (cv + 1) * a >> 8;
            o = aa >= 256 ? k->rgb[i] : F::blend(o, k->rgb[i], aa);
            if (m)
                m[si] = cover8(m[si], aa);
        }
}

template <class F> void alb_lines(bool timed)
{
    using T = typename F::T;
    const char* tag = std::is_same_v<F, R565> ? "565" : "8888 rows";
    char name[96];
    int large = std_px(tok::tileL), grid = std_px(kGridTile);
    std::vector<uint32_t> art((size_t)large * large);
    noise(art.data(), art.size());
    ImageT<F, Rows> big = ImageT<F, Rows>::from_portrait(art.data(), large, large);
    noise(art.data(), (size_t)grid * grid);
    ImageT<F, Rows> small = ImageT<F, Rows>::from_portrait(art.data(), grid, grid);
    std::vector<std::pair<const ImageT<F, Rows>*, int>> sides;
    for (int n : {232, 216, 200, 184, 160, 140})
        sides.push_back({&big, (large * n + 116) / 232});
    for (int n : {130, 118, 106})
        sides.push_back({&small, (grid * n + 65) / 130});
    LayerT<F, Rows> one, two;
    std::vector<T> ground(one.buf.pix.size());
    std::vector<uint8_t> marks(one.mask.size());
    for (size_t i = 0; i < ground.size(); i++) {
        ground[i] = F::pack(rnd() & 0xFFFFFF);
        marks[i] = (uint8_t)(i * 37 >> 3);
    }
    auto reset = [&] {
        one.buf.pix = ground;
        two.buf.pix = ground;
        one.mask = marks;
        two.mask = marks;
    };
    auto equal = [&] { return one.buf.pix == two.buf.pix && one.mask == two.mask; };
    int x = std_px(tok::albumArtX), y = kPortraitH / 4;
    printf("alb %s: board %s, the album art from the %d px tile at sides %d to %d and the %d px tile at %d to %d, "
           "keyless and keyed against the old two stage bilinear\n",
           tag, board::kName, large, sides[0].second, sides[5].second, grid, sides[6].second, sides[8].second);
    for (const auto& sd : sides) {
        const ImageT<F, Rows>* img = sd.first;
        int side = sd.second;
        Rect64 r{x * 64, y * 64, (x + side) * 64, (y + side) * 64};
        reset();
        if (timed) {
            snprintf(name, sizeof name, "alb %s %d from %d old", tag, side, img->w);
            bench(name, side * side, [&] {
                CanvasT<F, Rows> c(two);
                alb_old_blit(c, *img, r, 256, nullptr, 0);
            });
            snprintf(name, sizeof name, "alb %s %d from %d", tag, side, img->w);
            bench(name, side * side, [&] {
                CanvasT<F, Rows> c(one);
                c.blit_bilinear(*img, r, 256);
            });
        }
        reset();
        {
            CanvasT<F, Rows> c1(one), c2(two);
            c1.blit_bilinear(*img, r, 256);
            alb_old_blit(c2, *img, r, 256, nullptr, 0);
        }
        printf("alb %s %d from %d equal to the old %s\n", tag, side, img->w, equal() ? "yes" : "NO");
    }
    if (timed) {
        const ImageT<F, Rows>* img = sides[0].first;
        int side = sides[0].second;
        Rect64 r{x * 64, y * 64, (x + side) * 64, (y + side) * 64};
        ArtKeep<T> k1, k2;
        uint32_t key1 = 0, key2 = 0;
        snprintf(name, sizeof name, "alb %s %d keyed fill old", tag, side);
        bench(name, side * side, [&] {
            CanvasT<F, Rows> c(two);
            alb_old_blit(c, *img, r, 256, &k2, ++key2);
        });
        snprintf(name, sizeof name, "alb %s %d keyed fill", tag, side);
        bench(name, side * side, [&] {
            CanvasT<F, Rows> c(one);
            c.blit_bilinear(*img, r, 256, &k1, ++key1);
        });
    }
    int cases = 0, bad = 0;
    fx zoom = kOne * 95 / 100;
    std::vector<std::pair<const ImageT<F, Rows>*, int>> sweep = sides;
    sweep.push_back({&small, large});
    sweep.push_back({&small, (large + grid) / 2});
    sweep.push_back({&big, grid});
    sweep.push_back({&big, sides[8].second});
    for (const auto& sd : sweep)
        for (int place = 0; place < 4; place++) {
            const ImageT<F, Rows>* img = sd.first;
            int side = sd.second;
            int px0 = place == 3 ? -side / 3 : x, py0 = place == 3 ? kPortraitH - side * 2 / 3 : y;
            Rect t{px0, py0, px0 + side, py0 + side};
            Rect64 r{t.x0 * 64, t.y0 * 64, t.x1 * 64, t.y1 * 64};
            if (place == 1)
                r = Rect64{t.x0 * 64 + 23, t.y0 * 64 + 41, t.x1 * 64 + 37, t.y1 * 64 - 19};
            else if (place == 2)
                r = Rect64::of(t, Zoom{zoom, (t.x0 + t.x1) * 32, (t.y0 + t.y1) * 32});
            Rect o = r.outer();
            int sh = o.y1 - o.y0, sw = o.x1 - o.x0;
            const Rect clips[] = {kScreen,
                                  {o.x0, o.y0 + sh / 3, o.x1, o.y0 + sh / 3 + 9},
                                  {o.x0, o.y0, o.x1, o.y0 + 1},
                                  {o.x0, o.y1 - 7, o.x1, o.y1},
                                  {o.x0 + sw / 4, o.y0, o.x0 + sw / 4 + 11, o.y1},
                                  {o.x0 + 1, o.y0 + 1, o.x1 - 1, o.y1 - 1}};
            for (int a : {256, 128})
                for (const Rect& clip : clips) {
                    reset();
                    CanvasT<F, Rows> c1(one), c2(two);
                    c1.set_clip(clip);
                    c2.set_clip(clip);
                    c1.blit_bilinear(*img, r, a);
                    alb_old_blit(c2, *img, r, a, nullptr, 0);
                    bad += !equal();
                    cases++;
                }
            for (int a : {256, 128}) {
                ArtKeep<T> k1, k2;
                reset();
                const Rect steps[] = {clips[1], clips[3], clips[4], kScreen, kScreen, clips[2], clips[5], kScreen};
                for (int i = 0; i < 8; i++) {
                    uint32_t key = i < 6 ? 1 : 2;
                    CanvasT<F, Rows> c1(one), c2(two);
                    c1.set_clip(steps[i]);
                    c2.set_clip(steps[i]);
                    c1.blit_bilinear(*img, r, a, &k1, key);
                    alb_old_blit(c2, *img, r, a, &k2, key);
                    bad += !equal() || k1.rgb != k2.rgb || k1.cov != k2.cov || k1.key != k2.key;
                    cases++;
                }
            }
        }
    printf("alb %s sweep: %d cases (sides, the %d px tile up to %d and %d, the %d px tile down to %d and %d, "
           "fractional and zoomed rects, off screen, a 256 and 128, clipped strips, keyless and keyed), %d differ, "
           "equal to the old %s\n",
           tag, cases, grid, large, (large + grid) / 2, large, grid, sides[8].second, bad, bad ? "NO" : "yes");
}

void sv_px(Pix& d, Pix v, int c, int a)
{
    int aa = (c + 1) * a >> 8;
    if (c)
        d = aa >= 256 ? v : LiveF::blend(d, v, aa);
}

Rect sv_clip(int k)
{
    const Rect r[] = {kScreen, {1, 0, kPortraitW - 1, kPortraitH}, {3, 5, kPortraitW - 2, kPortraitH - 7},
                      {kPortraitW / 3 | 1, 9, kPortraitW / 3 + 40, kPortraitH / 2}};
    return r[k];
}

void sv_letters(const char* name, const std::vector<ZkWord>& w, const Buffer& ground)
{
    Buffer one = ground, two = ground;
    Canvas c(one.surface());
    Surface o = two.surface();
    int n = 0, bad = 0, area = 0, cells[3] = {};
    auto places = [&](auto&& put) {
        int x = 3, y = 0;
        for (size_t i = 0; y < kPortraitH; i++) {
            const ZkWord& g = w[i % w.size()];
            put(g, x, y);
            x += g.w + 1;
            if (x >= kPortraitW) {
                x = -(int)(i % 7);
                y += w[0].h;
            }
        }
    };
    auto old = [&](Rect clip, int a) {
        Pix v = LiveF::pack(0xFFFFFF);
        int k = even_alpha<LiveF>(v, a);
        places([&](const ZkWord& g, int x, int y) {
            Rect r = Rect{x, y, x + g.w, y + g.h}.intersect(clip);
            for (int py = r.y0; py < r.y1; py++) {
                const uint8_t* s = g.cov.data() + (size_t)(py - y) * g.w - x;
                Pix* d = o.row(py);
                for (int px = r.x0; px < r.x1; px++)
                    sv_px(d[px], v, s[px], k);
            }
        });
    };
    auto now = [&](Rect clip, int a) {
        c.set_clip(clip);
        places([&](const ZkWord& g, int x, int y) { c.coverage(g.cov.data(), g.w, g.h, x, y, 0xFFFFFF, a); });
    };
    places([&](const ZkWord& g, int x, int y) {
        area += std::max(0, Rect{x, y, x + g.w, y + g.h}.intersect(kScreen).x1 - std::max(x, 0)) *
                std::max(0, std::min(y + g.h, kPortraitH) - y);
    });
    for (const ZkWord& g : w)
        for (uint8_t v : g.cov)
            cells[v == 0 ? 0 : v == 255 ? 1 : 2]++;
    for (int k = 0; k < 4; k++)
        for (int a : {256, 255, 200, 97, 1}) {
            one.pix = two.pix = ground.pix;
            now(sv_clip(k), a);
            old(sv_clip(k), a);
            bad += one.pix != two.pix;
            n++;
        }
    std::vector<std::vector<uint8_t>> rows;
    for (const ZkWord& g : w) {
        std::vector<uint8_t> head, run;
        for (int y = 0; y < g.h; y++) {
            const uint8_t* s = g.cov.data() + (size_t)y * g.w;
            int x0 = 0, x1 = g.w;
            while (x0 < x1 && !s[x0])
                x0++;
            while (x1 > x0 && !s[x1 - 1])
                x1--;
            int k = x1 - x0;
            head.insert(head.end(), {(uint8_t)x0, (uint8_t)(x0 >> 8), (uint8_t)k, (uint8_t)(k >> 8)});
            run.insert(run.end(), s + x0, s + x1);
        }
        head.insert(head.end(), run.begin(), run.end());
        rows.push_back(std::move(head));
    }
    for (int k = 0; k < 4; k++)
        for (int a : {256, 255, 97}) {
            one.pix = two.pix = ground.pix;
            c.set_clip(sv_clip(k));
            places([&](const ZkWord& g, int x, int y) {
                c.spans(rows[(size_t)(&g - w.data())].data(), g.h, x, y, 0xFFFFFF, a);
            });
            old(sv_clip(k), a);
            bad += one.pix != two.pix;
            n++;
        }
    double all = std::max(1, cells[0] + cells[1] + cells[2]);
    printf("sv %s: letters empty %.0f %% full %.0f %% edge %.0f %%, %d draws, %d differ, equal to the old %s\n", name,
           100 * cells[0] / all, 100 * cells[1] / all, 100 * cells[2] / all, n, bad, bad ? "NO" : "yes");
    for (int a : {256, 200}) {
        char row[96];
        snprintf(row, sizeof row, "sv %s a %d", name, a);
        bench(row, area, [&] { now(kScreen, a); });
        snprintf(row, sizeof row, "sv %s a %d old", name, a);
        bench(row, area, [&] { old(kScreen, a); });
    }
}

void sv_cover(const Image& art, int side, int angle, fx sx, fx sy, const Buffer& ground)
{
    Image tile;
    std::vector<uint8_t> cov;
    tile_into(art, side, side, angle, tile, cov, sx, sy, true);
    SpanTile spans;
    if (angle)
        pack_spans(tile, cov, spans);
    Buffer one = ground, two = ground;
    Canvas c(one.surface());
    Surface o = two.surface();
    int n = 0, bad = 0;
    auto now = [&](int x, int y, int a) {
        if (angle)
            c.blit_spans(spans, x, y, a);
        else
            c.blit_edges(tile, cov.data(), sy != 0, x, y, a);
    };
    auto old = [&](Rect clip, int x, int y, int a) {
        Rect r = Rect{x, y, x + tile.w, y + tile.h}.intersect(clip);
        for (int py = r.y0; py < r.y1; py++)
            for (int px = r.x0; px < r.x1; px++) {
                int lx = px - x, ly = py - y, k = 255;
                if (angle)
                    k = cov[tile.index(lx, ly)];
                else if (sy && (!ly || ly == tile.h - 1))
                    k = cov[(size_t)(ly ? tile.w : 0) + (size_t)lx];
                else if (!sy && (!lx || lx == tile.w - 1))
                    k = cov[(size_t)(lx ? tile.h : 0) + (size_t)ly];
                sv_px(o.at(px, py), tile.mem[tile.index(lx, ly)], k, a);
            }
    };
    for (int k = 0; k < 4; k++)
        for (int a : {256, 255, 200, 1})
            for (int x : {-tile.w / 3, -tile.w + 1, 0, 5, kPortraitW - tile.w / 2, kPortraitW - 1}) {
                one.pix = two.pix = ground.pix;
                c.set_clip(sv_clip(k));
                now(x, x / 2 + 7, a);
                old(sv_clip(k), x, x / 2 + 7, a);
                bad += one.pix != two.pix;
                n++;
            }
    char row[96];
    const char* form = angle ? "turned" : sy ? "rows" : "columns";
    printf("sv cover %d %s: %d draws, %d differ, equal to the old %s\n", side, form, n, bad, bad ? "NO" : "yes");
    c.set_clip(kScreen);
    snprintf(row, sizeof row, "sv cover %d %s", side, form);
    bench(row, side * side, [&] { now(5, 9, 256); });
    snprintf(row, sizeof row, "sv cover %d %s old", side, form);
    bench(row, side * side, [&] { old(kScreen, 5, 9, 256); });
}

void sv_forms()
{
    const char* env = getenv("FUNEOS_FONTS");
    std::string dir = env ? env : "/usr/share/funeos/fonts";
    std::vector<uint32_t> px((size_t)kPortraitW * kPortraitW);
    for (int y = 0; y < kPortraitW; y++)
        for (int x = 0; x < kPortraitW; x++)
            px[(size_t)y * kPortraitW + x] = (uint32_t)(x * 255 / kPortraitW) << 16 |
                                             (uint32_t)(y * 255 / kPortraitW) << 8 | ((x * 7 ^ y * 13) & 255);
    Image art = Image::from_portrait(px.data(), kPortraitW, kPortraitW);
    Buffer ground;
    Surface g = ground.surface();
    for (int y = 0; y < kPortraitH; y++)
        for (int x = 0; x < kPortraitW; x++)
            g.at(x, y) = LiveF::pack((uint32_t)(x * 90 / kPortraitW) << 16 | (uint32_t)(y * 70 / kPortraitH) << 8 |
                                     ((x ^ y) & 63));
    Image full;
    full.w = kPortraitW;
    full.h = kPortraitH;
    full.mem.assign(ground.pix.begin(), ground.pix.end());
    Buffer one, two;
    Canvas c(one.surface());
    Surface o = two.surface();
    bench("sv ground", kPx, [&] { c.blit(full, 0, 0); });
    bench("sv ground old", kPx, [&] {
        for (int y = 0; y < kPortraitH; y++)
            copy_px(o.row(y), full.mem.data() + (size_t)y * kPortraitW, kPortraitW);
    });
    printf("sv ground equal to the old %s\n", one.pix == two.pix ? "yes" : "NO");
    for (int u : {33, 58, 170}) {
        std::vector<ZkWord> w;
        for (const char* t : {"M", "u", "s", "i", "c", "A", "e", "8"}) {
            ZkWord d;
            if (zk_raster(dir + "/selawkl.ttf", t, text_px(fx_int(u)), d))
                w.push_back(std::move(d));
        }
        char name[32];
        snprintf(name, sizeof name, "letters %d", u);
        if (w.empty())
            printf("sv %s: no font in %s, skipped\n", name, dir.c_str());
        else
            sv_letters(name, w, ground);
    }
    for (int u : {56, 120}) {
        int side = fd::px(fx_int(u));
        sv_cover(art, side, 0, 0, kOne / 4, ground);
        sv_cover(art, side, 0, kOne / 4, 0, ground);
        sv_cover(art, side, 45, 0, 0, ground);
    }
}

int main(int argc, char** argv)
{
    bool fb = true, x32 = true, coh = true;
    for (int i = 1; i < argc; i++)
        if (!strcmp(argv[i], "strips"))
            strips_on = true;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "npreal") && i + 1 < argc) {
            printf("gfxbench npreal %dx%d, %d px\n", kPortraitW, kPortraitH, kPx);
            cpu_clock();
            for (int k = i + 1; k < argc; k++)
                np_real(argv[k]);
            return 0;
        }
        if (!strcmp(argv[i], "pd")) {
            printf("gfxbench pd %dx%d, %d px, median of %d runs\n", kPortraitW, kPortraitH, kPx, kRuns);
            cpu_clock();
            std::vector<std::string> pages;
            for (int k = i + 1; k < argc; k++)
                if (!strncmp(argv[k], "page=", 5))
                    pages.push_back(argv[k] + 5);
            pd_forms(pages);
            return 0;
        }
        if (!strcmp(argv[i], "npalign")) {
            printf("gfxbench npalign %dx%d, %d px\n", kPortraitW, kPortraitH, kPx);
            cpu_clock();
            np_align();
            return 0;
        }
        if (!strcmp(argv[i], "npfb")) {
            printf("gfxbench npfb %dx%d, %d px\n", kPortraitW, kPortraitH, kPx);
            cpu_clock();
            np_fb();
            return 0;
        }
        if (!strcmp(argv[i], "x2")) {
            printf("gfxbench x2 %dx%d, %d px\n", kPortraitW, kPortraitH, kPx);
            cpu_clock();
            x2_forms();
            return 0;
        }
        if (!strcmp(argv[i], "np")) {
            printf("gfxbench np %dx%d, %d px\n", kPortraitW, kPortraitH, kPx);
            cpu_clock();
            np_forms();
            return 0;
        }
        if (!strcmp(argv[i], "zk")) {
            printf("gfxbench zk %dx%d, %d px, median of %d runs\n", kPortraitW, kPortraitH, kPx, kRuns);
            cpu_clock();
            strip_note();
            zk_forms();
            return 0;
        }
        if (!strcmp(argv[i], "sv")) {
            printf("gfxbench sv %dx%d, %d px, median of %d runs\n", kPortraitW, kPortraitH, kPx, kRuns);
            cpu_clock();
            sv_forms();
            return 0;
        }
        if (!strcmp(argv[i], "zkword")) {
            printf("gfxbench zkword %dx%d, %d px, median of %d runs\n", kPortraitW, kPortraitH, kPx, kRuns);
            cpu_clock();
            Buffer d;
            Canvas dc(d.surface());
            MipScratch sc;
            zk_header(d.surface(), dc, sc);
            return 0;
        }
        if (!strcmp(argv[i], "bd")) {
            printf("gfxbench bd %dx%d, %d px, median of %d runs\n", kPortraitW, kPortraitH, kPx, kRuns);
            cpu_clock();
            strip_note();
            std::vector<std::string> raws;
            for (int k = i + 1; k < argc; k++)
                if (!strncmp(argv[k], "raw=", 4))
                    raws.push_back(argv[k] + 4);
            bd_forms(raws);
            return 0;
        }
        if (!strcmp(argv[i], "zm")) {
            printf("gfxbench zm %dx%d, %d px, median of %d runs\n", kPortraitW, kPortraitH, kPx, kRuns);
            cpu_clock();
            strip_note();
            std::vector<std::string> raws;
            bool t16 = false;
            for (int k = i + 1; k < argc; k++) {
                if (!strncmp(argv[k], "raw=", 4))
                    raws.push_back(argv[k] + 4);
                t16 = t16 || !strcmp(argv[k], "t16");
            }
            zm_forms(raws, t16);
            if (t16)
                return 0;
            zm_scenes();
            zm_moves();
            return 0;
        }
        if (!strcmp(argv[i], "alb")) {
            printf("gfxbench alb %dx%d, %d px, median of %d runs\n", kPortraitW, kPortraitH, kPx, kRuns);
            cpu_clock();
            alb_lines<LiveF>(true);
            alb_lines<std::conditional_t<std::is_same_v<LiveF, R565>, X888, R565>>(false);
            return 0;
        }
        if (!strcmp(argv[i], "saver")) {
            printf("gfxbench saver %dx%d, %d px\n", kPortraitW, kPortraitH, kPx);
            cpu_clock();
            saver_forms();
            return 0;
        }
        if (!strcmp(argv[i], "perf")) {
            printf("gfxbench perf %dx%d, %d px\n", kPortraitW, kPortraitH, kPx);
            clock_costs();
            perf_tests();
            return 0;
        }
        if (!strcmp(argv[i], "nofb"))
            fb = false;
        else if (!strcmp(argv[i], "no32"))
            x32 = false;
        else if (!strcmp(argv[i], "nocoh"))
            coh = false;
    }
    printf("gfxbench %dx%d, %d px, median of %d runs\n", kPortraitW, kPortraitH, kPx, kRuns);
    cpu_clock();
    if (x32) {
        chase();
        Buffer32 a, b, c, d;
        noise(a.pix.data(), a.pix.size());
        noise(b.pix.data(), b.pix.size());
        noise(c.pix.data(), c.pix.size());
        Surface32 sa = a.surface(), sb = b.surface(), sc = c.surface(), sd = d.surface();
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

        size_t bytes = (size_t)kPx * 4;
        bench("copy_px 1.5 MB", kPx, [&] { copy_px(sd.px, sa.px, kPx); });
        bench("memcpy 1.5 MB", kPx, [&] { memcpy(sd.px, sa.px, bytes); });
        bench("fill_px 1.5 MB", kPx, [&] { fill_px(sd.px, 0x102030, kPx); });
        bench("memset 1.5 MB", kPx, [&] { memset(sd.px, 0x10, bytes); });
#if defined(__mips__) && !defined(FD_PIX16)
        line_tests(sd.px, sa.px);
#endif
        bench("memcpy 565 768 KB", kPx, [&] { memcpy(e16.data(), s16.data(), (size_t)kPx * 2); });
        bench("blend565 a 16/32", kPx, [&] { blend565_screen(s16.data(), e16.data(), 16); });

        B8 a8, b8, c8, d8;
        S8 wa = a8.surface(), wb = b8.surface(), wc = c8.surface(), wd = d8.surface();
        for (int y = 0; y < kPortraitH; y++)
            for (int x = 0; x < kPortraitW; x++) {
                wa.at(x, y) = sa.at(x, y);
                wb.at(x, y) = sb.at(x, y);
                wc.at(x, y) = sc.at(x, y);
            }
        std::vector<WarpRow> rows(kPortraitW);
        int persp = px(tok::motion_perspective);
        for (int ang : {0, 30, 60})
            for (int al : {256, 128}) {
                turnstile_rows(fx_int(ang), 0, persp, rows.data());
                char n[64];
                snprintf(n, sizeof n, "8888 rows warp %d deg a %d", ang, al);
                bench(n, kPx, [&] {
                    warp(wa, wd, rows.data(), 0x000000, al, false, 0, 0, 0, nullptr, true, board::kWarpRowWalk);
                });
                std::vector<uint32_t> want = d8.pix;
                snprintf(n, sizeof n, "8888 rows warp %d deg a %d %s", ang, al, walk_name(!board::kWarpRowWalk));
                bench(n, kPx, [&] {
                    warp(wa, wd, rows.data(), 0x000000, al, false, 0, 0, 0, nullptr, true, !board::kWarpRowWalk);
                });
                printf("%s equal to the %s %s\n", n, walk_name(board::kWarpRowWalk), want == d8.pix ? "yes" : "NO");
            }
        bench("8888 rows scrim a 141", kPx, [&] { scrim(wa, wd, 0x000000, 141); });
        {
            std::vector<uint32_t> want = d8.pix;
            bench("8888 rows scrim a 141 old", kPx, [&] { old_scrim(wa, wd, 0x000000, 141); });
            printf("8888 rows scrim a 141 equal to the old %s\n", want == d8.pix ? "yes" : "NO");
            weigh_tests(wa, wb);
#ifndef FD_PIX16
            line_weigh_tests(wa);
            line_copy_tests(wa);
            line_fill_tests(wa);
#endif
            masked_tests(wa, wb);
            cover_tests(wa);
            sheet_frames();
        }
        bench("8888 rows mix a 128", kPx, [&] { mix(wa, wb, wd, 128); });
        std::vector<uint8_t> alpha((size_t)kPx, 255);
        bench("8888 rows blend_scaled_premul 0.9", kPx, [&] {
            copy_px(wd.px, wb.px, kPx);
            blend_scaled_premul(wc, alpha.data(), wd, tok::motion_nowPlayingScale, kPortraitW / 2, kPortraitH / 2, 200);
        });
        bench("copy_px (premul base)", kPx, [&] { copy_px(sd.px, sb.px, kPx); });
        std::vector<SwivelCol> cols(kPortraitH);
        swivel_cols(fx_int(30), px(tok::motion_swivelHingeY), persp, cols.data());
        bench("8888 rows swivel 30 deg", kPx, [&] { swivel(wa, wb, wd, cols.data(), 0x000000, 128, 200); });
        bench("8888 rows coverage_scaled 0.95", kPx, [&] {
            coverage_scaled(wc, wd, kScreen, 62259, kPortraitW / 2, kPortraitH / 2, 0xFFFFFF, 200);
        });
        turn_tests();
        if (fb)
            fb_tests(sa);
    }
    r565_tests(fb, coh);
    return 0;
}
