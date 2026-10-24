#include <algorithm>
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
#include <vector>

#include "../core/fx.h"
#include "../core/prof.h"
#include "../gfx/backdrop.h"
#include "../gfx/canvas.h"
#include "../gfx/compose.h"
#include "../gfx/present.h"
#include "../gfx/warp.h"
#include "../ui/qppan.h"

using namespace fd;

namespace {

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

void bench(const char* name, int px, const std::function<void()>& f, int runs = kRuns)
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
    bench("565 scrim a dialog black", kPx, [&] { scrim(a, o, 0x000000, dialog); });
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
        scrim(a, o, 0x000000, dialog);
        coverage_scaled(kl, cov, o, dlg, dscale, cx, cy, 0xFFFFFF, 200);
    });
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
        img.mem = in.a8.pix;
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
    ref.check("scrim a dialog black", [&](const S16& d) { scrim(a, d, 0x000000, dialog); },
              [&](const S8& d) { scrim(a8, d, 0x000000, dialog); });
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
    Rect panel{0, 0, px(tok::qpW), kPortraitH};
    char nm[96];
    for (int k = 0; k <= 26; k++) {
        fx t = (fx)((int64_t)kOne * k / 26);
        Projection q = qp_projection(t), m = menu_projection(t);
        int qa = alpha256(tok::qpPeekAlpha + fx_mul(kOne - tok::qpPeekAlpha, t));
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
    for (fx sc : {(fx)58982, (fx)62259}) {
        int pc = (int)(((int64_t)sc * 100 + kHalf) >> kFxBits);
        snprintf(nm, sizeof nm, "blend_scaled_premul 0.%02d a 200", pc);
        bench(nm, kPx, [&] { blend_scaled_premul(pl, alpha, o, sc, cx, cy, 200); });
        ref.check(nm, [&](const S16& d) { blend_scaled_premul(pl, alpha, d, sc, cx, cy, 200); },
                  [&](const S8& d) { blend_scaled_premul(p8, alpha, d, sc, cx, cy, 200); });
        snprintf(nm, sizeof nm, "mix_scaled_premul 0.%02d mix 128 a 200", pc);
        bench(nm, kPx, [&] { mix_scaled_premul(a, b, 128, pl, alpha, o, sc, cx, cy, 200); });
        ref.check(nm, [&](const S16& d) { mix_scaled_premul(a, b, 128, pl, alpha, d, sc, cx, cy, 200); },
                  [&](const S8& d) { mix_scaled_premul(a8, b8, 128, p8, alpha, d, sc, cx, cy, 200); });
    }
}

int main(int argc, char** argv)
{
    bool fb = true, x32 = true, coh = true;
    for (int i = 1; i < argc; i++) {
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
