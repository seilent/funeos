#pragma once

#ifndef __ARM_NEON
#error "ape_neon.h needs NEON"
#endif

#include <arm_neon.h>
#include <stdint.h>

#ifdef __aarch64__

static inline __attribute__((always_inline)) void ape_neon_mla16(int32x4_t s[4], int16x8_t c0, int16x8_t c1,
    const int16_t *__restrict x)
{
    int16x8_t x0 = vld1q_s16(x);
    int16x8_t x1 = vld1q_s16(x + 8);
    s[0] = vmlal_s16(s[0], vget_low_s16(c0), vget_low_s16(x0));
    s[1] = vmlal_high_s16(s[1], c0, x0);
    s[2] = vmlal_s16(s[2], vget_low_s16(c1), vget_low_s16(x1));
    s[3] = vmlal_high_s16(s[3], c1, x1);
}

static inline __attribute__((always_inline)) void ape_neon_step(int32x4_t s[4], int16_t *__restrict c,
    const int16_t *__restrict x, const int16_t *__restrict a, int sub)
{
    int16x8_t c0 = vld1q_s16(c);
    int16x8_t c1 = vld1q_s16(c + 8);
    int16x8_t a0 = vld1q_s16(a);
    int16x8_t a1 = vld1q_s16(a + 8);
    ape_neon_mla16(s, c0, c1, x);
    vst1q_s16(c, sub ? vsubq_s16(c0, a0) : vaddq_s16(c0, a0));
    vst1q_s16(c + 8, sub ? vsubq_s16(c1, a1) : vaddq_s16(c1, a1));
}

static inline __attribute__((always_inline)) int32_t ape_neon_sum(const int32x4_t s[4])
{
    return vaddvq_s32(vaddq_s32(vaddq_s32(s[0], s[1]), vaddq_s32(s[2], s[3])));
}

static inline __attribute__((always_inline)) int32_t ape_neon_fused(int16_t *__restrict c,
    const int16_t *__restrict x, const int16_t *__restrict a, int n, int sub)
{
    int32x4_t s[4] = {vdupq_n_s32(0), vdupq_n_s32(0), vdupq_n_s32(0), vdupq_n_s32(0)};
    for (; n >= 32; n -= 32) {
        ape_neon_step(s, c, x, a, sub);
        ape_neon_step(s, c + 16, x + 16, a + 16, sub);
        c += 32;
        x += 32;
        a += 32;
    }
    if (n) {
        ape_neon_step(s, c, x, a, sub);
    }
    return ape_neon_sum(s);
}

static inline int32_t ape_neon_dot(const int16_t *__restrict c, const int16_t *__restrict x, int n)
{
    int32x4_t s[4] = {vdupq_n_s32(0), vdupq_n_s32(0), vdupq_n_s32(0), vdupq_n_s32(0)};
    for (; n; n -= 16) {
        ape_neon_mla16(s, vld1q_s16(c), vld1q_s16(c + 8), x);
        c += 16;
        x += 16;
    }
    return ape_neon_sum(s);
}

static inline int32_t ape_neon_dot_add(int16_t *__restrict c, const int16_t *__restrict x,
    const int16_t *__restrict a, int n)
{
    return ape_neon_fused(c, x, a, n, 0);
}

static inline int32_t ape_neon_dot_sub(int16_t *__restrict c, const int16_t *__restrict x,
    const int16_t *__restrict a, int n)
{
    return ape_neon_fused(c, x, a, n, 1);
}

#else

#define APE_NEON_ZERO \
    "vmov.i32 q12, #0\n\t" \
    "vmov.i32 q13, #0\n\t" \
    "vmov.i32 q14, #0\n\t" \
    "vmov.i32 q15, #0\n\t"

#define APE_NEON_SUM \
    "vadd.i32 q12, q12, q13\n\t" \
    "vadd.i32 q14, q14, q15\n\t" \
    "vadd.i32 q12, q12, q14\n\t" \
    "vpadd.i32 d24, d24, d25\n\t" \
    "vpadd.i32 d24, d24, d24\n\t" \
    "vmov.32 %[r], d24[0]\n\t"

#define APE_NEON_FUSED(op) \
    __asm__ volatile( \
        APE_NEON_ZERO \
        "1:\n\t" \
        "vld1.16 {d0-d3}, [%[c]]\n\t" \
        "vld1.16 {d4-d7}, [%[x]]!\n\t" \
        "vld1.16 {d16-d19}, [%[a]]!\n\t" \
        "vmlal.s16 q12, d0, d4\n\t" \
        "vmlal.s16 q13, d1, d5\n\t" \
        op " q10, q0, q8\n\t" \
        "vmlal.s16 q14, d2, d6\n\t" \
        op " q11, q1, q9\n\t" \
        "vmlal.s16 q15, d3, d7\n\t" \
        "subs %[n], %[n], #16\n\t" \
        "vst1.16 {d20-d23}, [%[c]]!\n\t" \
        "bne 1b\n\t" \
        APE_NEON_SUM \
        : [r] "=r"(r), [c] "+r"(c), [x] "+r"(x), [a] "+r"(a), [n] "+r"(n) \
        : \
        : "q0", "q1", "q2", "q3", "q8", "q9", "q10", "q11", "q12", "q13", "q14", "q15", "cc", "memory")

static inline int32_t ape_neon_dot(const int16_t *c, const int16_t *x, int n)
{
    int32_t r;
    __asm__ volatile(
        APE_NEON_ZERO
        "1:\n\t"
        "vld1.16 {d0-d3}, [%[c]]!\n\t"
        "vld1.16 {d4-d7}, [%[x]]!\n\t"
        "subs %[n], %[n], #16\n\t"
        "vmlal.s16 q12, d0, d4\n\t"
        "vmlal.s16 q13, d1, d5\n\t"
        "vmlal.s16 q14, d2, d6\n\t"
        "vmlal.s16 q15, d3, d7\n\t"
        "bne 1b\n\t"
        APE_NEON_SUM
        : [r] "=r"(r), [c] "+r"(c), [x] "+r"(x), [n] "+r"(n)
        :
        : "q0", "q1", "q2", "q3", "q12", "q13", "q14", "q15", "cc", "memory");
    return r;
}

static inline int32_t ape_neon_dot_add(int16_t *c, const int16_t *x, const int16_t *a, int n)
{
    int32_t r;
    APE_NEON_FUSED("vadd.i16");
    return r;
}

static inline int32_t ape_neon_dot_sub(int16_t *c, const int16_t *x, const int16_t *a, int n)
{
    int32_t r;
    APE_NEON_FUSED("vsub.i16");
    return r;
}

#undef APE_NEON_FUSED
#undef APE_NEON_SUM
#undef APE_NEON_ZERO

#endif

#ifdef ORDER
#define FUSED_VECTOR_MATH
#define scalarproduct(c, x) ape_neon_dot(c, x, ORDER)
#define vector_sp_add(c, x, a) ape_neon_dot_add(c, x, a, ORDER)
#define vector_sp_sub(c, x, a) ape_neon_dot_sub(c, x, a, ORDER)
#endif
