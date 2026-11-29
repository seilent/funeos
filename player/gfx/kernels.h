#pragma once
#include <cstddef>
#include <cstdint>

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

inline void scrim_span(uint32_t* d, const uint32_t* s, uint32_t v, int a256, int n)
{
    int i = 0;
#if defined(__aarch64__)
    uint32x4_t q = vdupq_n_u32(v);
    for (; i + 4 <= n; i += 4)
        vst1q_u32(d + i, blend4(vld1q_u32(s + i), q, (uint32_t)a256));
#endif
    for (; i < n; i++)
        d[i] = blend_px(s[i], v, a256);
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
        static constexpr uint8_t kSpread[16] = {0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3};
        const uint8x16_t lo = vld1q_u8(kSpread), hi = vaddq_u8(lo, vdupq_n_u8(4)),
                         rgb = vreinterpretq_u8_u32(vdupq_n_u32(0xFFFFFF));
        const uint16x8_t up = vdupq_n_u16(255);
        for (; i + 8 <= n; i += 8) {
            uint8x16_t w = vcombine_u8(vqmovun_s16(vld1q_s16(k + i)), vdup_n_u8(0)), k0 = vqtbl1q_u8(w, lo),
                       k1 = vqtbl1q_u8(w, hi);
            uint8x16_t p0 = vld1q_u8(reinterpret_cast<const uint8_t*>(d + i)),
                       p1 = vld1q_u8(reinterpret_cast<const uint8_t*>(d + i + 4));
            uint8x16_t c0 = vaddhn_high_u16(vaddhn_u16(vmull_u8(vget_low_u8(p0), vget_low_u8(k0)), up),
                                            vmull_high_u8(p0, k0), up),
                       c1 = vaddhn_high_u16(vaddhn_u16(vmull_u8(vget_low_u8(p1), vget_low_u8(k1)), up),
                                            vmull_high_u8(p1, k1), up);
            vst1q_u8(reinterpret_cast<uint8_t*>(d + i), vandq_u8(vsubq_u8(p0, c0), rgb));
            vst1q_u8(reinterpret_cast<uint8_t*>(d + i + 4), vandq_u8(vsubq_u8(p1, c1), rgb));
        }
    } else {
        const uint32x4_t mrb = vdupq_n_u32(0xFF00FF), mg = vdupq_n_u32(0xFF00), vrb = vdupq_n_u32(v & 0xFF00FF),
                         vg = vdupq_n_u32(v & 0xFF00);
        for (; i + 4 <= n; i += 4) {
            uint32x4_t a = vreinterpretq_u32_s32(vmaxq_s32(vmovl_s16(vld1_s16(k + i)), vdupq_n_s32(0))),
                       p = vld1q_u32(d + i);
            uint32x4_t rb = vandq_u32(p, mrb), g = vandq_u32(p, mg);
            rb = vandq_u32(vaddq_u32(rb, vshrq_n_u32(vmulq_u32(vsubq_u32(vrb, rb), a), 8)), mrb);
            g = vandq_u32(vaddq_u32(g, vshrq_n_u32(vmulq_u32(vsubq_u32(vg, g), a), 8)), mg);
            vst1q_u32(d + i, vorrq_u32(rb, g));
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
