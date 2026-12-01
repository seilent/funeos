#pragma once
#include <cstddef>
#include <cstdint>
#include <string_view>

#include "../core/fx.h"
#include "canvas.h"
#include "warp.h"

#if defined(__aarch64__)
#include <arm_neon.h>
#endif

namespace fd::kern {

#if defined(__aarch64__)
inline uint32x4_t blend4(uint32x4_t d, uint32x4_t s, uint32_t a)
{
    const uint32x4_t mrb = vdupq_n_u32(0xFF00FF), mg = vdupq_n_u32(0xFF00);
    uint32x4_t rb = vandq_u32(d, mrb), g = vandq_u32(d, mg);
    uint32x4_t drb = vmulq_n_u32(vsubq_u32(vandq_u32(s, mrb), rb), a);
    uint32x4_t dg = vmulq_n_u32(vsubq_u32(vandq_u32(s, mg), g), a);
    rb = vandq_u32(vaddq_u32(rb, vshrq_n_u32(drb, 8)), mrb);
    g = vandq_u32(vaddq_u32(g, vshrq_n_u32(dg, 8)), mg);
    return vorrq_u32(rb, g);
}
#endif

struct Weigh {
    uint32_t k, rb, g;

    Weigh(uint32_t c, int wc, int wp)
        : k((uint32_t)wp), rb((c & 0xFF00FF) * (uint32_t)wc), g((c & 0xFF00) * (uint32_t)wc)
    {
    }
    uint32_t operator()(uint32_t p) const
    {
        return (((p & 0xFF00FF) * k + rb) >> 8 & 0xFF00FF) | (((p & 0xFF00) * k + g) >> 8 & 0xFF00);
    }
};

#if defined(__mips__) && !defined(FD_ROT) && !defined(FD_PIX16)
constexpr int kLineBytes = 32;
static_assert(std::string_view(board::kName) == "ap80", "kLineBytes is the ap80's D cache line");

inline bool apart(const uint32_t* d, const uint32_t* s, int n)
{
    return (uintptr_t)(d + n) <= (uintptr_t)s || (uintptr_t)(s + n) <= (uintptr_t)d;
}

constexpr int kLineWords = kLineBytes / 4;

inline int line_head(const uint32_t* d, int n)
{
    return std::min(n, (int)((0u - (uintptr_t)d) & (kLineBytes - 1)) / 4);
}

inline void line_store(uint32_t* d) { __asm__ volatile("pref 30, 0(%0)" : : "r"(d) : "memory"); }

inline void weigh_pairs(uint32_t* d, const uint32_t* s, const Weigh& w, int n)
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

template <class Put> inline void store_lines(uint32_t* d, int n, Put put)
{
    int i = line_head(d, n);
    for (int k = 0; k < i; k++)
        put(k);
    for (; i + kLineWords <= n; i += kLineWords) {
        line_store(d + i);
        for (int k = 0; k < kLineWords; k++)
            put(i + k);
    }
    for (; i < n; i++)
        put(i);
}
#endif

template <class T> inline void copy_lines(T* d, const T* s, int n)
{
#if defined(__mips__) && !defined(FD_ROT) && !defined(FD_PIX16)
    if constexpr (std::is_same_v<T, uint32_t>) {
        if (apart(d, s, n)) {
            volatile uint32_t* v = d;
            store_lines(d, n, [&](int k) { v[k] = s[k]; });
            return;
        }
    }
#endif
    copy_px(d, s, n);
}

template <class T> inline void fill_lines(T* d, T c, int n)
{
#if defined(__mips__) && !defined(FD_ROT) && !defined(FD_PIX16)
    if constexpr (std::is_same_v<T, uint32_t>) {
        volatile uint32_t* v = d;
        store_lines(d, n, [&](int k) { v[k] = c; });
        return;
    }
#endif
    fill_px(d, c, n);
}

inline void weigh_span(uint32_t* d, const uint32_t* s, const Weigh& w, int n)
{
    int i = 0;
#if defined(__mips__) && !defined(FD_ROT) && !defined(FD_PIX16)
    if (apart(d, s, n)) {
        const Weigh v = w;
        i = line_head(d, n);
        weigh_pairs(d, s, v, i);
        for (; i + kLineWords <= n; i += kLineWords) {
            line_store(d + i);
            weigh_pairs(d + i, s + i, v, kLineWords);
        }
        weigh_pairs(d + i, s + i, v, n - i);
        return;
    }
#endif
    for (; i + 2 <= n; i += 2) {
        uint32_t a = w(s[i]), b = w(s[i + 1]);
        d[i] = a;
        d[i + 1] = b;
    }
    if (i < n)
        d[i] = w(s[i]);
}

inline void scrim_span(uint32_t* d, const uint32_t* s, uint32_t v, int a256, int n)
{
    int i = 0;
#if defined(__aarch64__)
    uint32x4_t q = vdupq_n_u32(v);
    for (; i + 4 <= n; i += 4)
        vst1q_u32(d + i, blend4(vld1q_u32(s + i), q, (uint32_t)a256));
#endif
    weigh_span(d + i, s + i, Weigh(v, a256, 256 - a256), n - i);
}

inline void mix_span(uint32_t* d, const uint32_t* s, int a256, int n)
{
    int i = 0;
#if defined(__aarch64__)
    for (; i + 4 <= n; i += 4)
        vst1q_u32(d + i, blend4(vld1q_u32(d + i), vld1q_u32(s + i), (uint32_t)a256));
#endif
    for (; i < n; i++)
        d[i] = blend_px(d[i], s[i], a256);
}

inline void toward_span(uint32_t* d, uint32_t v, int a256, int n)
{
    int i = 0;
#if defined(__aarch64__)
    uint32x4_t q = vdupq_n_u32(v);
    for (; i + 4 <= n; i += 4)
        vst1q_u32(d + i, blend4(q, vld1q_u32(d + i), (uint32_t)a256));
#endif
    for (; i < n; i++)
        d[i] = blend_px(v, d[i], a256);
}

inline void cover_tab_span(uint32_t* d, const int16_t* k, uint32_t v, int n)
{
    int i = 0;
#if defined(__aarch64__)
    const uint32x4_t mrb = vdupq_n_u32(0xFF00FF), mg = vdupq_n_u32(0xFF00), vrb = vdupq_n_u32(v & 0xFF00FF),
                     vg = vdupq_n_u32(v & 0xFF00);
    for (; i + 4 <= n; i += 4) {
        int32x4_t w = vmovl_s16(vld1_s16(k + i));
        uint32x4_t on = vcgezq_s32(w), a = vreinterpretq_u32_s32(vmaxq_s32(w, vdupq_n_s32(0)));
        uint32x4_t p = vld1q_u32(d + i), rb = vandq_u32(p, mrb), g = vandq_u32(p, mg);
        rb = vandq_u32(vaddq_u32(rb, vshrq_n_u32(vmulq_u32(vsubq_u32(vrb, rb), a), 8)), mrb);
        g = vandq_u32(vaddq_u32(g, vshrq_n_u32(vmulq_u32(vsubq_u32(vg, g), a), 8)), mg);
        vst1q_u32(d + i, vbslq_u32(on, vorrq_u32(rb, g), p));
    }
#endif
    for (; i < n; i++)
        if (k[i] >= 0)
            d[i] = blend_px(d[i], v, k[i]);
}

inline void cover_run_span(uint32_t* d, const int16_t* k, uint32_t v, int n)
{
    int i = 0;
#if defined(__aarch64__)
    if (!(v & 0xFFFFFF)) {
        static constexpr uint8_t kSpread[16] = {0, 0, 0, 8, 1, 1, 1, 9, 2, 2, 2, 10, 3, 3, 3, 11};
        const uint8x16_t lo = vld1q_u8(kSpread), hi = vaddq_u8(lo, vdupq_n_u8(4));
        const uint16x8_t up = vdupq_n_u16(255);
        for (; i + 8 <= n; i += 8) {
            int16x8_t kv = vld1q_s16(k + i);
            uint8x16_t w = vmovn_high_u16(vqmovun_s16(kv), vcgezq_s16(kv)), k0 = vqtbl1q_u8(w, lo),
                       k1 = vqtbl1q_u8(w, hi);
            uint8x16_t p0 = vld1q_u8(reinterpret_cast<const uint8_t*>(d + i)),
                       p1 = vld1q_u8(reinterpret_cast<const uint8_t*>(d + i + 4));
            uint8x16_t c0 = vaddhn_high_u16(vaddhn_u16(vmull_u8(vget_low_u8(p0), vget_low_u8(k0)), up),
                                            vmull_high_u8(p0, k0), up),
                       c1 = vaddhn_high_u16(vaddhn_u16(vmull_u8(vget_low_u8(p1), vget_low_u8(k1)), up),
                                            vmull_high_u8(p1, k1), up);
            vst1q_u8(reinterpret_cast<uint8_t*>(d + i), vsubq_u8(p0, c0));
            vst1q_u8(reinterpret_cast<uint8_t*>(d + i + 4), vsubq_u8(p1, c1));
        }
    } else {
        const uint32x4_t mrb = vdupq_n_u32(0xFF00FF), mg = vdupq_n_u32(0xFF00), vrb = vdupq_n_u32(v & 0xFF00FF),
                         vg = vdupq_n_u32(v & 0xFF00);
        for (; i + 4 <= n; i += 4) {
            int32x4_t w = vmovl_s16(vld1_s16(k + i));
            uint32x4_t on = vcgezq_s32(w), a = vreinterpretq_u32_s32(w), p = vld1q_u32(d + i);
            uint32x4_t rb = vandq_u32(p, mrb), g = vandq_u32(p, mg);
            rb = vandq_u32(vaddq_u32(rb, vshrq_n_u32(vmulq_u32(vsubq_u32(vrb, rb), a), 8)), mrb);
            g = vandq_u32(vaddq_u32(g, vshrq_n_u32(vmulq_u32(vsubq_u32(vg, g), a), 8)), mg);
            vst1q_u32(d + i, vbslq_u32(on, vorrq_u32(rb, g), p));
        }
    }
#endif
    for (; i < n; i++)
        if (k[i] >= 0)
            d[i] = blend_px(d[i], v, k[i]);
}

void fill_span(uint32_t* d, uint32_t v, int n);
void blend_span(uint32_t* d, uint32_t v, int a256, int n);

template <class L> void fill(const SurfaceT<X888, L>& p, Rect portrait, uint32_t v);
template <class L> void blend(const SurfaceT<X888, L>& p, Rect portrait, uint32_t v, int a256);
template <class L>
void project(const SurfaceT<X888, L>& src, Rect src_rect, const SurfaceT<X888, L>& dst, Rect out, const Projection& pr,
             uint32_t bg, int a256);

}
