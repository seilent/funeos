#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <type_traits>

#include "../board/board.h"

#if defined(__aarch64__)
#include <arm_neon.h>
#endif

namespace fd {

static_assert(__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__, "two pixels per word assume little endian");

using PixPair = uint32_t __attribute__((may_alias));

inline uint32_t blend_px(uint32_t d, uint32_t s, int a)
{
    uint32_t rb = d & 0xFF00FF, g = d & 0xFF00;
    rb = (rb + ((((s & 0xFF00FF) - rb) * a) >> 8)) & 0xFF00FF;
    g = (g + ((((s & 0xFF00) - g) * a) >> 8)) & 0xFF00;
    return rb | g;
}

struct Pack565 {
    uint16_t r[256], g[256], b[256];
};

constexpr Pack565 make_pack565()
{
    Pack565 t{};
    for (unsigned v = 0; v < 256; v++) {
        t.r[v] = (uint16_t)((v * 31 + 127) / 255 << 11);
        t.g[v] = (uint16_t)((v * 63 + 127) / 255 << 5);
        t.b[v] = (uint16_t)((v * 31 + 127) / 255);
    }
    return t;
}

inline constexpr Pack565 kPack565 = make_pack565();

constexpr uint16_t pack565(uint32_t c)
{
    return (uint16_t)(kPack565.r[c >> 16 & 0xFF] | kPack565.g[c >> 8 & 0xFF] | kPack565.b[c & 0xFF]);
}

constexpr uint8_t kDither4[4][4] = {{8, 136, 40, 168}, {200, 72, 232, 104}, {56, 184, 24, 152}, {248, 120, 216, 88}};

constexpr uint16_t pack565_at(uint32_t c, uint32_t th)
{
    uint32_t r = ((c >> 16 & 0xFF) * 31 + th) * 32897u >> 23, g = ((c >> 8 & 0xFF) * 63 + th) * 32897u >> 23,
             b = ((c & 0xFF) * 31 + th) * 32897u >> 23;
    return (uint16_t)(r << 11 | g << 5 | b);
}

constexpr uint32_t unpack565(uint16_t p)
{
    uint32_t r = p >> 11, g = p >> 5 & 63, b = p & 31;
    return (r << 3 | r >> 2) << 16 | (g << 2 | g >> 4) << 8 | (b << 3 | b >> 2);
}

inline uint16_t blend565(uint16_t d, uint16_t s, int a)
{
    uint32_t ia = 256 - a;
    uint32_t r = ((uint32_t)(s >> 11) * a + (uint32_t)(d >> 11) * ia + 128) >> 8;
    uint32_t g = ((uint32_t)(s >> 5 & 63) * a + (uint32_t)(d >> 5 & 63) * ia + 128) >> 8;
    uint32_t b = ((uint32_t)(s & 31) * a + (uint32_t)(d & 31) * ia + 128) >> 8;
    return (uint16_t)(r << 11 | g << 5 | b);
}

constexpr uint32_t lanes565(uint16_t p) { return (uint32_t)(p & 0xF800) << 5 | (p & 31); }

inline uint16_t blend565_lanes(uint16_t d, uint32_t vrb, uint32_t vg, uint32_t a)
{
    uint32_t rb = (vrb - lanes565(d)) * a + 16512u * 0x10001u, g = (vg - (d >> 5 & 63)) * a + 16512u;
    return (uint16_t)(d + ((rb >> 24) << 11) + ((g >> 8) << 5) + (rb >> 8 & 255) - 133184u);
}

constexpr int alpha5(int a256) { return a256 >= 256 ? 32 : a256 <= 0 ? 0 : (a256 + 4) >> 3; }

inline uint16_t lerp565(uint16_t d, uint16_t s, int a5)
{
    uint32_t xd = (d | (uint32_t)d << 16) & 0x07E0F81F, xs = (s | (uint32_t)s << 16) & 0x07E0F81F;
    uint32_t x = (xd + (((xs - xd) * (uint32_t)a5 + 0x02008010u) >> 5)) & 0x07E0F81F;
    return (uint16_t)(x | x >> 16);
}

constexpr int div255(int v) { return (v + 128 + ((v + 128) >> 8)) >> 8; }

constexpr int div8160(int t) { return (int)(((uint32_t)(t + 522240) >> 5) * 32897u >> 23) - 64; }

constexpr uint32_t spread565(uint16_t p) { return (p | (uint32_t)p << 16) & 0x07E0F81F; }

constexpr uint16_t fold565(uint32_t x)
{
    x &= 0x07E0F81F;
    return (uint16_t)(x | x >> 16);
}

struct Toward565 {
    uint32_t ia, kc;
    constexpr uint16_t operator()(uint16_t d) const { return fold565((spread565(d) * ia + kc) >> 5); }
    constexpr uint32_t pair(uint32_t w) const
    {
        uint32_t r = w >> 16 | w << 16, x = ((w & 0x07E0F81Fu) * ia + kc) >> 5 & 0x07E0F81Fu;
        uint32_t y = ((r & 0x07E0F81Fu) * ia + kc) >> 5 & 0x07E0F81Fu;
        return x | (y >> 16 | y << 16);
    }
};

constexpr Toward565 toward565(uint16_t v, int a5)
{
    return {32u - (uint32_t)a5, spread565(v) * (uint32_t)a5 + 0x02008010u};
}

constexpr uint16_t mean565(uint16_t a, uint16_t b, uint16_t c, uint16_t d)
{
    return fold565((spread565(a) + spread565(b) + spread565(c) + spread565(d) + 0x00401002) >> 2);
}

constexpr uint32_t mean888(uint32_t a, uint32_t b, uint32_t c, uint32_t d)
{
    uint32_t rb = ((a & 0xFF00FF) + (b & 0xFF00FF) + (c & 0xFF00FF) + (d & 0xFF00FF) + 0x20002) >> 2 & 0xFF00FF;
    uint32_t g = ((a & 0xFF00) + (b & 0xFF00) + (c & 0xFF00) + (d & 0xFF00) + 0x200) >> 2 & 0xFF00;
    return rb | g;
}

constexpr uint8_t mean8(int a, int b, int c, int d) { return (uint8_t)((a + b + c + d + 2) >> 2); }

inline uint16_t over_ground5(uint16_t d, uint16_t v, int m, uint16_t k, int a5)
{
    if (m >= 255 || d == k)
        return lerp565(d, v, a5);
    int im = 255 - m;
    auto lane = [&](int sh, int top) {
        int dc = d >> sh & top;
        int q = std::clamp((int)(v >> sh & top) * 255 + (dc - (int)(k >> sh & top)) * im, 0, top * 255);
        return (uint16_t)((dc + div8160((q - dc * 255) * a5 + 4080)) << sh);
    };
    return (uint16_t)(lane(11, 31) | lane(5, 63) | lane(0, 31));
}

inline uint32_t over_ground256(uint32_t d, uint32_t v, int m, uint32_t k, int a256)
{
    if (m >= 255 || d == k)
        return blend_px(d, v, a256);
    int im = 255 - m;
    uint32_t q = 0;
    for (int sh = 0; sh < 24; sh += 8) {
        int t = ((int)(d >> sh & 255) - (int)(k >> sh & 255)) * im;
        q |= (uint32_t)std::clamp((int)(v >> sh & 255) + (t >= 0 ? div255(t) : -div255(-t)), 0, 255) << sh;
    }
    return blend_px(d, q, a256);
}

struct OverCoef {
    uint16_t v[256];
    constexpr uint16_t operator[](int m) const { return v[m]; }
};

constexpr OverCoef make_over_coef(int one)
{
    OverCoef t{};
    for (int m = 0; m < 256; m++)
        t.v[m] = (uint16_t)((2 * one * (255 - m) + 255) / 510);
    return t;
}

inline constexpr OverCoef kC5 = make_over_coef(32), kC8 = make_over_coef(256);

inline uint16_t over_ground5q(uint16_t d, uint16_t v, int m, uint16_t k, int a5)
{
    if (m >= 255 || d == k)
        return lerp565(d, v, a5);
    uint32_t xd = spread565(d), xk = spread565(k);
    uint32_t xw = ((xk << 5) + (xd - xk) * kC5[m] + 0x02008010u) >> 5 & 0x07E0F81Fu;
    uint32_t xq = xw + spread565(v) - xk;
    if (xq & 0xF81F07E0u)
        return over_ground5(d, v, m, k, a5);
    return fold565(((xd << 5) + (xq - xd) * (uint32_t)a5 + 0x02008010u) >> 5);
}

constexpr uint64_t wide888(uint32_t p)
{
    return (uint64_t)(p & 0xFF) | (uint64_t)(p & 0xFF00) << 8 | (uint64_t)(p & 0xFF0000) << 16;
}

constexpr uint32_t narrow888(uint64_t x)
{
    return (uint32_t)(x & 0xFF) | (uint32_t)(x >> 8 & 0xFF00) | (uint32_t)(x >> 16 & 0xFF0000);
}

inline uint32_t over_ground256q(uint32_t d, uint32_t v, int m, uint32_t k, int a)
{
    if (m >= 255 || d == k)
        return blend_px(d, v, a);
    uint64_t xd = wide888(d), xk = wide888(k);
    uint64_t xw = ((xk << 8) + (xd - xk) * kC8[m] + 0x008000800080ull) >> 8 & 0x00FF00FF00FFull;
    uint64_t xq = xw + wide888(v) - xk;
    if (xq & 0xFFFFFF00FF00FF00ull)
        return over_ground256(d, v, m, k, a);
    return blend_px(d, narrow888(xq), a);
}

struct Flat5 {
    uint32_t xc = 0, ib = 32;
    bool taken = false;
};

inline Flat5 flat5(uint16_t v, int m, uint16_t k, int a5)
{
    Flat5 f;
    int b5 = (2 * a5 * m + 255) / 510;
    uint32_t xc = 0x02008010u;
    const int sh[3] = {11, 5, 0}, top[3] = {31, 63, 31}, at[3] = {11, 21, 0};
    for (int l = 0; l < 3; l++) {
        int t = (v >> sh[l] & top[l]) * 255 - (k >> sh[l] & top[l]) * (255 - m);
        int c = t < 0 ? -1 : (2 * a5 * t + 255) / 510;
        if (c < 0 || c > top[l] * b5 + 15)
            return f;
        xc += (uint32_t)c << at[l];
    }
    f.xc = xc;
    f.ib = (uint32_t)(32 - b5);
    f.taken = true;
    return f;
}

inline uint16_t over_flat5(uint16_t d, const Flat5& f) { return fold565((spread565(d) * f.ib + f.xc) >> 5); }

struct Over5 {
    uint16_t k = 0;
    int a5 = 0;
    uint16_t cv = 0;
    int cm = -1;
    Flat5 cf;

    Over5(uint16_t key, int alpha) : k(key), a5(alpha) {}
    uint16_t operator()(uint16_t d, uint16_t v, int m)
    {
        if (m >= 255 || d == k)
            return lerp565(d, v, a5);
        if (v != cv || m != cm) {
            cv = v;
            cm = m;
            cf = flat5(v, m, k, a5);
        }
        return cf.taken ? over_flat5(d, cf) : over_ground5q(d, v, m, k, a5);
    }
};

constexpr uint8_t cover8(uint8_t m, int a256)
{
    int a = a256 >= 256 ? 255 : (a256 * 255 + 128) >> 8;
    return (uint8_t)(m + div255((255 - m) * a));
}

constexpr uint8_t union8(uint8_t m, uint8_t v) { return !v ? m : m ? cover8(m, v + 1) : v; }

struct X888 {
    using T = uint32_t;
    static constexpr T pack(uint32_t rgb) { return rgb; }
    static constexpr uint32_t unpack(T p) { return p; }
    static T blend(T d, T s, int a) { return blend_px(d, s, a); }
};

struct R565 {
    using T = uint16_t;
    static constexpr T pack(uint32_t rgb) { return pack565(rgb); }
    static constexpr uint32_t unpack(T p) { return unpack565(p); }
    static T blend(T d, T s, int a) { return blend565(d, s, a); }
};

template <class F> constexpr typename F::T pack_row(uint32_t rgb, int y)
{
    constexpr uint8_t kRow[4] = {32, 160, 96, 224};
    if constexpr (std::is_same_v<F, R565>)
        return pack565_at(rgb, kRow[y & 3]);
    else
        return F::pack(rgb);
}

template <class F> inline typename F::T shade_px(uint32_t v, uint32_t bg, int a, int x, int y)
{
    if constexpr (std::is_same_v<F, R565>)
        return a >= 256 ? pack565(bg) : pack565_at(blend_px(v, bg, a), kDither4[y & 3][x & 3]);
    else
        return F::pack(blend_px(v, bg, a));
}

constexpr bool even_over(int a, int r, int g)
{
    int x = (31 * a + r * (256 - a) + 128) >> 8, y = (63 * a + g * (256 - a) + 128) >> 8;
    int d = (x << 3 | x >> 2) - (y << 2 | y >> 4);
    return d >= -3 && d <= 3;
}

struct EvenAlpha {
    int16_t v[257];
};

constexpr EvenAlpha make_even_alpha()
{
    constexpr int kGrayR = pack565(0x111111) >> 11, kGrayG = pack565(0x111111) >> 5 & 63;
    EvenAlpha t{};
    for (int a = 0; a <= 256; a++)
        for (int d = 0, hit = 0; !hit; d++)
            for (int k = a - d; k <= a + d && !hit; k += d ? 2 * d : 1)
                if (k >= 0 && k <= 256 && even_over(k, 0, 0) && even_over(k, kGrayR, kGrayG)) {
                    t.v[a] = (int16_t)k;
                    hit = 1;
                }
    return t;
}

inline constexpr EvenAlpha kEvenAlpha = make_even_alpha();

template <class F> constexpr int even_alpha(typename F::T v, int a)
{
    if constexpr (std::is_same_v<F, R565>) {
        if (a > 0 && a < 256 && v == 0xFFFF)
            return kEvenAlpha.v[a];
        if (a > 0 && a < 256 && v == 0)
            return 256 - kEvenAlpha.v[256 - a];
    }
    return a;
}

struct Rot {
    static constexpr size_t index(int w, int h, int x, int y) { return (size_t)(w - 1 - x) * h + y; }
};

struct Rows {
    static constexpr size_t index(int w, int h, int x, int y)
    {
        (void)h;
        return (size_t)y * w + x;
    }
};

template <class F, class L> struct SurfaceT;
template <class F, class L> struct ImageT;
template <class F, class L> struct SpanTileT;
template <class F, class L> struct BufferT;
template <class F, class L> struct LayerT;
template <class F, class L> class CanvasT;

constexpr bool kPix16 = board::kFbBpp == 16 && !board::kFbRotated;
#ifdef FD_PIX16
static_assert(kPix16, "FD_PIX16 is for the 16 bpp row boards");
#else
static_assert(!kPix16, "a 16 bpp row board defines FD_PIX16");
#endif
static_assert(board::kFbBpp == 16 || board::kFbBpp == 32, "the panel is 16 or 32 bpp");
static_assert(!(board::kFbBpp == 16 && board::kFbRotated), "a 16 bpp board renders in rows");

using LiveF = std::conditional_t<board::kFbBpp == 16, R565, X888>;
using LiveL = Rows;
using Surface = SurfaceT<LiveF, LiveL>;
using Image = ImageT<LiveF, LiveL>;
using SpanTile = SpanTileT<LiveF, LiveL>;
using Buffer = BufferT<LiveF, LiveL>;
using Layer = LayerT<LiveF, LiveL>;
using Canvas = CanvasT<LiveF, LiveL>;
using Pix = LiveF::T;

#ifndef __mips__
#define FD_MIP_X888 1
#endif

inline void copy_px(uint32_t* dst, const uint32_t* s, int n)
{
    volatile uint32_t* d = dst;
    int i = 0;
    for (; i + 4 <= n; i += 4) {
        uint32_t a = s[i], b = s[i + 1], c = s[i + 2], e = s[i + 3];
        d[i] = a;
        d[i + 1] = b;
        d[i + 2] = c;
        d[i + 3] = e;
    }
    for (; i < n; i++)
        d[i] = s[i];
}

inline void copy_turn(uint32_t* dst, const uint32_t* s, int stride, int n)
{
    volatile uint32_t* d = dst;
    int i = 0;
    for (; i + 4 <= n; i += 4, s += 4 * stride) {
        uint32_t a = s[0], b = s[stride], c = s[2 * stride], e = s[3 * stride];
        d[i] = a;
        d[i + 1] = b;
        d[i + 2] = c;
        d[i + 3] = e;
    }
    for (; i < n; i++, s += stride)
        d[i] = *s;
}

inline void fill_px(uint32_t* dst, uint32_t v, int n)
{
    volatile uint32_t* d = dst;
    int i = 0;
    for (; i + 4 <= n; i += 4) {
        d[i] = v;
        d[i + 1] = v;
        d[i + 2] = v;
        d[i + 3] = v;
    }
    for (; i < n; i++)
        d[i] = v;
}

inline void copy_px(uint16_t* dst, const uint16_t* s, int n)
{
    if (n <= 0)
        return;
    if (((uintptr_t)dst ^ (uintptr_t)s) & 2) {
        volatile uint16_t* d = dst;
        int i = (uintptr_t)s & 2 ? 1 : 0;
        if (i)
            d[0] = s[0];
        if (n - i >= 4) {
            const PixPair* p = (const PixPair*)(s + i);
            volatile PixPair* q = (PixPair*)(dst + i + 1);
            uint32_t cur = p[0];
            d[i] = (uint16_t)cur;
            int k = 0, m = (n - i - 2) >> 1;
            for (; k + 4 <= m; k += 4) {
                uint32_t a = p[k + 1], b = p[k + 2], c = p[k + 3], e = p[k + 4];
                q[k] = cur >> 16 | a << 16;
                q[k + 1] = a >> 16 | b << 16;
                q[k + 2] = b >> 16 | c << 16;
                q[k + 3] = c >> 16 | e << 16;
                cur = e;
            }
            for (; k < m; k++) {
                uint32_t a = p[k + 1];
                q[k] = cur >> 16 | a << 16;
                cur = a;
            }
            i += 1 + 2 * m;
        }
        for (; i < n; i++)
            d[i] = s[i];
        return;
    }
    if ((uintptr_t)dst & 2) {
        *(volatile uint16_t*)dst = *s;
        dst++;
        s++;
        n--;
    }
    volatile PixPair* d = (PixPair*)dst;
    const PixPair* p = (const PixPair*)s;
    int k = n >> 1, i = 0;
    for (; i + 4 <= k; i += 4) {
        uint32_t a = p[i], b = p[i + 1], c = p[i + 2], e = p[i + 3];
        d[i] = a;
        d[i + 1] = b;
        d[i + 2] = c;
        d[i + 3] = e;
    }
    for (; i < k; i++)
        d[i] = p[i];
    if (n & 1)
        *(volatile uint16_t*)(dst + n - 1) = s[n - 1];
}

inline void stream_px(uint32_t* d, const uint32_t* s, int n)
{
#if defined(__aarch64__)
    int i = 0;
    for (; i + 16 <= n; i += 16) {
        uint32x4_t a = vld1q_u32(s + i), b = vld1q_u32(s + i + 4), c = vld1q_u32(s + i + 8), e = vld1q_u32(s + i + 12);
        vst1q_u32(d + i, a);
        vst1q_u32(d + i + 4, b);
        vst1q_u32(d + i + 8, c);
        vst1q_u32(d + i + 12, e);
    }
    copy_px(d + i, s + i, n - i);
#else
    copy_px(d, s, n);
#endif
}

inline void stream_px(uint16_t* d, const uint16_t* s, int n) { copy_px(d, s, n); }

inline void fill_px(uint16_t* dst, uint16_t v, int n)
{
    if (n <= 0)
        return;
    if ((uintptr_t)dst & 2) {
        *(volatile uint16_t*)dst = v;
        dst++;
        n--;
    }
    volatile PixPair* d = (PixPair*)dst;
    uint32_t w = (uint32_t)v | (uint32_t)v << 16;
    int k = n >> 1, i = 0;
    for (; i + 4 <= k; i += 4) {
        d[i] = w;
        d[i + 1] = w;
        d[i + 2] = w;
        d[i + 3] = w;
    }
    for (; i < k; i++)
        d[i] = w;
    if (n & 1)
        *(volatile uint16_t*)(dst + n - 1) = v;
}

}
