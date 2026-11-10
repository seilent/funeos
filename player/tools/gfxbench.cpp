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
#include "../gfx/turn.h"
#include "../gfx/warp.h"
#include "../gfx/xform.h"
#include "../ui/frame.h"
#include "../ui/hud.h"
#include "../ui/nowplaying.h"
#include "../ui/qppan.h"
#include "../ui/tilt.h"
#include "stb_truetype.h"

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

int64_t bench(const char* name, int px, const std::function<void()>& f, int runs = kRuns)
{
    std::vector<int64_t> t;
    f();
    for (int i = 0; i < runs; i++) {
        int64_t a = now_ns();
        f();
        t.push_back(now_ns() - a);
    }
    std::sort(t.begin(), t.end());
    int64_t med = t[t.size() / 2];
    printf("%-26s p50 %7.2f ms  min %7.2f ms  max %7.2f ms  %6.1f ns/px\n", name, med / 1e6, t.front() / 1e6,
           t.back() / 1e6, px > 0 ? (double)med / px : 0.0);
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
    uint32_t x = (xd + (((xs - xd) * a5) >> 5)) & 0x07E0F81F;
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

template <class F, class L> void thumb_load(const uint8_t* src, int px, ImageT<F, L>& out)
{
    out.w = out.h = px;
    out.mem.resize((size_t)px * px);
    if constexpr (std::is_same_v<F, X888> && std::is_same_v<L, Rot>) {
        memcpy(out.mem.data(), src, out.mem.size() * 4);
    } else {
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
            bench(nm, kPx, [&] { warp(a, o, rows.data(), bg, al); });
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
        std::vector<uint16_t> want = in.out.pix;
        bench("lut shade_backdrop", kPx, [&] { shade_lut(img, o, shade.data(), 0x000000); });
        printf("lut shade_backdrop equal %s\n", want == in.out.pix ? "yes" : "NO");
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
        ImageT<X888, Rot> t32;
        ImageT<R565, Rows> t16;
        bench("thumb load 312 X888 Rot copy", tp * tp, [&] { thumb_load(raw.data(), tp, t32); });
        bench("thumb load 312 R565 Rows", tp * tp, [&] { thumb_load(raw.data(), tp, t16); });
        ImageT<R565, Rows> tl;
        bench("thumb load 312 R565 lut", tp * tp, [&] { thumb_lut(raw.data(), tp, tl); });
        printf("thumb load 312 lut equal %s\n", tl.mem == t16.mem ? "yes" : "NO");
        bool eq = true;
        for (int y = 0; y < tp; y++)
            for (int x = 0; x < tp; x++)
                eq = eq && t16.at(x, y) == pack565(t32.at(x, y));
        printf("thumb load 312 R565 equal to pack of the X888 image %s\n", eq ? "yes" : "NO");
    }

    {
        Glyphs gl;
        std::vector<uint8_t> keep = in.mask;
        Buffer32 b32;
        Surface32 s32 = b32.surface();
        CanvasT<X888, Rot> c32(s32);
        CanvasT<R565, Rows> c16(o);
        CanvasT<R565, Rows> c16m(o, in.mask.data());
        bench("render rows X888 Rot", kPx, [&] { render_rows(c32, gl); });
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
    bench("fb 565 warp 30 deg a 256 into page", kPx, [&] { warp(a, pg, rows.data(), bg, 256); });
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

#ifndef FD_ROT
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
        stbtt_MakeGlyphBitmap(&font, tmp.data(), gw, gh, gw, sc, sc, q.g);
        for (int y = 0; y < gh; y++)
            for (int x = 0; x < gw; x++) {
                uint8_t& d = out.cov[(size_t)(q.y0 - by0 + y) * out.w + (q.x + q.x0 - bx0 + x)];
                d = std::max(d, tmp[(size_t)y * gw + x]);
            }
    }
    return true;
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
                  Rect{0, 0, kPortraitW, std_px(tok::pivotTop)}, {1.0, 1.34}, 2}};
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
            mip_build(word.surface(), word.mask.data(), wr, tok::color_bg, c1);
            mip_blocks(word.surface(), word.mask.data(), wr, tok::color_bg, wr, c0);
        });
        snprintf(name, sizeof name, "zk word header build tint %s", w.name);
        bench(name, wd.w * wd.h, [&] {
            mip_build(wd.cov.data(), (size_t)wd.w, wr, 0xFFFFFF, t1);
            mip_blocks(wd.cov.data(), (size_t)wd.w, wr, wr, b0);
        });
        MipLayer color{mip_view(word.surface(), word.mask.data(), wr, tok::color_bg, &c0), mip_view(c1)};
        MipLayer tint{mip_cover(wd.cov.data(), (size_t)wd.w, wr, 0xFFFFFF, &b0), mip_view(t1)};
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
                for (const MipLayer* l : {&tint, &color}) {
                    snprintf(name, sizeof name, "zk word header %s %s %.2f a%d", l == &tint ? "tint" : "color", w.name,
                             w.scale[k], a);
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
            }
            snprintf(name, sizeof name, "zk step %s %.2f", names[kind], s);
            bench(name, kPx, [&] {
                for (int y = 0; y < kPortraitH; y++)
                    dc.blend(Rect{0, y, kPortraitW, y + 1}, 0x101828 + (uint32_t)(y & 15), 256);
                blend_scaled_rect(ls, page.mask.data(), content, ds, kScreen, f, tx, ty, tok::color_bg, 256, true);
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
                bench(name, kPx, [&] { warp(ss, ds, rows.data(), tok::color_bg, a, true, leg.eye); });
                snprintf(name, sizeof name, "zk warp %s top %.1f a%d", leg.name, leg.ang[k], a);
                bench(name, kPx, [&] { warp(ss, ds, rows.data(), tok::color_bg, a, true); });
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
        mip_build(word.surface(), word.mask.data(), wr, tok::color_bg, c1);
        mip_blocks(word.surface(), word.mask.data(), wr, tok::color_bg, wr, c0);
    });
    bench("zk word build tint", ww * wh, [&] {
        mip_build(cov.data(), (size_t)ww, wr, 0xFFFFFF, t1);
        mip_blocks(cov.data(), (size_t)ww, wr, wr, b0);
    });
    MipLayer color{mip_view(word.surface(), word.mask.data(), wr, tok::color_bg, &c0), mip_view(c1)};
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

    bool layer(uint16_t id, LayerRef& r) const override
    {
        if (id >= refs.size())
            return false;
        r = refs[id];
        return true;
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
    r.key = tok::color_bg;
    r.fmt = fmt;
    return r;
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

struct ZmNp {
    Layer layer;
    Image art_img;
    Rect art;
    std::vector<Rect> rows, rings, parts;
    std::vector<std::vector<uint8_t>> ink;
    Coverage ring;

    ZmNp()
    {
        constexpr NpLay l = np_lay();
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
        for (fx cx : {l.ring_x[0], l.ring_x[1], l.ring_x[2]}) {
            int x = px(cx) - ring.w / 2, y = px(l.ring_y) - ring.h / 2;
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
                Rect clip = kScreen, const std::function<void()>& before = {})
{
    return bench(name, kPx, [&] {
        if (before)
            before();
        Canvas c(out.surface());
        c.set_clip(clip);
        frame_draw(f, c, src, sc);
    });
}

void zm_forms()
{
    char name[96];
    ZmNp np;
    ZmSrc src;
    Layer qp, home, list, arrive, page, menu, dialog, grid, tile;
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

    for (int e : {100, 200}) {
        int d = tok::motion_saverFade >> kFxBits, a = 256 - e * 256 / d;
        double s = 1.0 + (tok::motion_saverZoom - kOne) / 65536.0 * e / d;
        f.reset(tok::color_bg, "zm", 0, 0, kFrameFull);
        zm_np_ops(f, np, zm_zoom(s), a, 1, 0, 0);
        snprintf(name, sizeof name, "zm t16 masked-scaled %.3f a%d", s, a);
        zm_report(name + 3, zm_draw(name, f, out, src, sc), {14.80, 14.80, 14.80});
    }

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
                sc.fuse = true;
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
        int side = std_px(tok::qpTile), x0 = w / 8, y0 = h / 3;
        Rect r{x0, y0, x0 + side, y0 + side};
        Canvas tc(tile);
        tc.ground(kScreen, tok::color_bg);
        std::vector<uint32_t> rgb((size_t)side * side);
        noise(rgb.data(), rgb.size());
        tc.blit(Image::from_portrait(rgb.data(), side, side), x0, y0);
        src.refs.push_back(zm_ref(tile, LayerFmt::Opaque));
        uint16_t tl = (uint16_t)(src.refs.size() - 1);
        TiltPose pose = tilt_pose(0.95, 0.95, 17.19, to_px(tok::qpTiltDepth) / 65536.0);
        double t[9];
        tilt_matrix(pose, 1.0, x0 + side / 2.0, y0 + side / 2.0, to_px(tok::motion_perspective) / 65536.0, t);
        for (Sample smp : {Sample::Linear, Sample::Nearest}) {
            f.reset(tok::color_bg, "zm", 0, 0, kFrameFull);
            const Hom* th = f.homography(t);
            if (Op* o = f.add(OpKind::Quad, 1)) {
                o->layer = tl;
                o->src = r;
                o->xf = Xform::homography(th);
                o->sample = smp;
            }
            snprintf(name, sizeof name, "zm tile-tilt %s", smp == Sample::Linear ? "bilinear" : "nearest");
            zm_report(name + 3, zm_draw(name, f, out, src, sc, r), {5.0, 3.0, 0});
        }
    }
}
#endif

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

void saver_lane(const stbtt_fontinfo& f, const char* text, fx size, fx across, int angle, std::vector<SaverGlyph>& out)
{
    int px_ = text_px(size);
    float sc = stbtt_ScaleForMappingEmToPixels(&f, (float)px_), r = 0.70710678f;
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
        if (turn_glyph(&f, px_, g, angle, q.w, q.h, q.x, q.y, q.rows)) {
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
            float sc = stbtt_ScaleForMappingEmToPixels(&f, (float)p);
            for (int angle : {0, 45, -45}) {
                char name[96];
                snprintf(name, sizeof name, "saver raster %s %d px %s %+d", k.name, p, script ? "cjk" : "W", angle);
                std::vector<uint8_t> out;
                int w = 0, h = 0, x0 = 0, y0 = 0, x1 = 0, y1 = 0;
                if (!angle)
                    stbtt_GetGlyphBitmapBox(&f, g, sc, sc, &x0, &y0, &x1, &y1);
                bench(name, 0, [&] {
                    if (angle) {
                        turn_glyph(&f, p, g, angle, w, h, x0, y0, out);
                    } else {
                        out.assign((size_t)(x1 - x0) * (y1 - y0), 0);
                        stbtt_MakeGlyphBitmap(&f, out.data(), x1 - x0, y1 - y0, x1 - x0, sc, sc, g);
                    }
                }, 10);
                printf("%s bytes %zu\n", name, out.size());
            }
        }
    }
    const stbtt_fontinfo& big = has_cjk ? fc : fs;
    std::vector<SaverGlyph> d;
    saver_lane(fs, "0:15", tok::saverGiantDigits, tok::saverD1Across, 45, d);
    saver_lane(fs, "VENEEN", tok::saverGiant, tok::saverD4Across, 45, d);
    saver_lane(fs, "VENEEN FIELDWORK VENEEN", tok::saverRow, tok::saverD2Across, 45, d);
    saver_lane(fs, "WE RODE AT NIGHT", tok::saverSmall, tok::saverD3Across, 45, d);
    if (has_cjk) {
        std::vector<SaverGlyph> c;
        saver_lane(big, "\xE5\x8F\x99\xE6\x83\x85", tok::saverGiantDigits, tok::saverD1Across, 45, c);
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

int main(int argc, char** argv)
{
    bool fb = true, x32 = true, coh = true;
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
#ifndef FD_ROT
        if (!strcmp(argv[i], "zk")) {
            printf("gfxbench zk %dx%d, %d px, median of %d runs\n", kPortraitW, kPortraitH, kPx, kRuns);
            cpu_clock();
            zk_forms();
            return 0;
        }
        if (!strcmp(argv[i], "zm")) {
            printf("gfxbench zm %dx%d, %d px, median of %d runs\n", kPortraitW, kPortraitH, kPx, kRuns);
            cpu_clock();
            zm_forms();
            return 0;
        }
#endif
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
        bench("memcpy 565 768 KB", kPx, [&] { memcpy(e16.data(), s16.data(), (size_t)kPx * 2); });
        bench("blend565 a 16/32", kPx, [&] { blend565_screen(s16.data(), e16.data(), 16); });

        std::vector<WarpRow> rows(kPortraitW);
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
        std::vector<uint8_t> alpha((size_t)kPx, 255);
        bench("blend_scaled_premul 0.9", kPx, [&] {
            copy_px(sd.px, sb.px, kPx);
            blend_scaled_premul(sc, alpha.data(), sd, tok::motion_nowPlayingScale, kPortraitW / 2, kPortraitH / 2, 200);
        });
        bench("copy_px (premul base)", kPx, [&] { copy_px(sd.px, sb.px, kPx); });
        std::vector<SwivelCol> cols(kPortraitH);
        swivel_cols(fx_int(30), px(tok::motion_swivelHingeY), persp, cols.data());
        bench("swivel 30 deg", kPx, [&] { swivel(sa, sb, sd, cols.data(), 0x000000, 128, 200); });
        bench("coverage_scaled 0.95", kPx, [&] {
            coverage_scaled(sc, sd, kScreen, 62259, kPortraitW / 2, kPortraitH / 2, 0xFFFFFF, 200);
        });
        if (fb)
            fb_tests(sa);
    }
    r565_tests(fb, coh);
    return 0;
}
