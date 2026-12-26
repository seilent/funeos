#pragma once
#include <cstdint>

#include "pixel.h"

namespace fd {

template <class Fn> inline void pair_span(uint16_t* d, int from, int to, Fn f)
{
    int x = from;
    if (x < to && (uintptr_t)(d + x) & 2) {
        d[x] = f(x);
        x++;
    }
    for (; x + 1 < to; x += 2) {
        uint32_t lo = f(x);
        uint32_t hi = f(x + 1);
        *(PixPair*)(d + x) = lo | hi << 16;
    }
    if (x < to)
        d[x] = f(x);
}

inline uint32_t lerp565_pair(uint32_t dw, uint32_t sw, uint32_t a5)
{
    constexpr uint32_t m = 0x07E0F81Fu;
    uint32_t dx = dw & m, dy = (dw >> 16 | dw << 16) & m, sx = sw & m, sy = (sw >> 16 | sw << 16) & m;
    uint32_t x = (dx + (((sx - dx) * a5 + 0x02008010u) >> 5)) & m;
    uint32_t y = (dy + (((sy - dy) * a5 + 0x02008010u) >> 5)) & m;
    return x | (y >> 16 | y << 16);
}

inline void lerp565_span(uint16_t* d, const uint16_t* u, const uint16_t* o, int x, int x1, int a5)
{
    if (!((((uintptr_t)u ^ (uintptr_t)d) | ((uintptr_t)o ^ (uintptr_t)d)) & 2)) {
        if (x < x1 && (uintptr_t)(d + x) & 2) {
            d[x] = lerp565(u[x], o[x], a5);
            x++;
        }
        for (; x + 1 < x1; x += 2)
            *(PixPair*)(d + x) = lerp565_pair(*(const PixPair*)(u + x), *(const PixPair*)(o + x), (uint32_t)a5);
    }
    for (; x < x1; x++)
        d[x] = lerp565(u[x], o[x], a5);
}

struct Blend565 {
    uint32_t ia, kr, kg, kb, lw = 0, lr = 0;

    Blend565(uint16_t v, int a)
        : ia(256u - (uint32_t)a), kr(((uint32_t)(v >> 11) * (uint32_t)a + 128) * 0x10001u),
          kg(((uint32_t)(v >> 5 & 63) * (uint32_t)a + 128) * 0x10001u),
          kb(((uint32_t)(v & 31) * (uint32_t)a + 128) * 0x10001u)
    {
        lr = pair(0);
    }
    uint32_t pair(uint32_t w) const
    {
        uint32_t b = ((w & 0x001F001Fu) * ia + kb) >> 8 & 0x001F001Fu;
        uint32_t g = ((w >> 5 & 0x003F003Fu) * ia + kg) >> 8 & 0x003F003Fu;
        uint32_t r = ((w >> 11 & 0x001F001Fu) * ia + kr) >> 8 & 0x001F001Fu;
        return b | g << 5 | r << 11;
    }
    uint16_t one(uint16_t p) const { return (uint16_t)pair(p); }
    [[gnu::noinline]] void span(uint16_t* d, const uint16_t* s, int n)
    {
        if (n <= 0)
            return;
        Blend565 k = *this;
        int i = 0;
        if (((uintptr_t)d ^ (uintptr_t)s) & 2) {
            for (; i < n; i++)
                d[i] = k.one(s[i]);
            return;
        }
        if ((uintptr_t)d & 2)
            d[i++] = k.one(s[0]);
        auto word = [&](int j, uint32_t w) {
            if (w != k.lw) {
                k.lw = w;
                k.lr = k.pair(w);
            }
            *(PixPair*)(d + j) = k.lr;
        };
        for (; i + 3 < n; i += 4) {
            __builtin_prefetch(s + i + 16);
            uint32_t w0 = *(const PixPair*)(s + i), w1 = *(const PixPair*)(s + i + 2);
            word(i, w0);
            word(i + 2, w1);
        }
        for (; i + 1 < n; i += 2)
            word(i, *(const PixPair*)(s + i));
        if (i < n)
            d[i] = k.one(s[i]);
        lw = k.lw;
        lr = k.lr;
    }
};

struct Blend888 {
    uint32_t v, zero, lw = 0, lr;
    int a;

    Blend888(uint32_t c, int alpha) : v(c), zero(blend_px(0, c, alpha)), lr(zero), a(alpha) {}
    uint32_t one(uint32_t p)
    {
        if (p != lw) {
            lw = p;
            lr = blend_px(p, v, a);
        }
        return lr;
    }
    [[gnu::noinline]] void span(uint32_t* d, const uint32_t* s, int n)
    {
        Blend888 k = *this;
        bool skip = d == s && !k.zero;
        int i = 0;
        for (; i + 8 <= n; i += 8) {
            __builtin_prefetch(s + i + 24);
            const uint32_t* p = s + i;
            if (skip && !(p[0] | p[1] | p[2] | p[3] | p[4] | p[5] | p[6] | p[7]))
                continue;
            for (int j = i; j < i + 8; j++)
                d[j] = k.one(s[j]);
        }
        for (; i < n; i++)
            d[i] = k.one(s[i]);
        lw = k.lw;
        lr = k.lr;
    }
};

}
