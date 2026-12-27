#include "glpan.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "xform.h"

#if defined(__ARM_NEON)
#include <arm_neon.h>
#endif

namespace fd {

namespace {

int texel_cover(const MipViewT<X888>& lv, bool coverage, int i, int j)
{
    if (i < lv.r.x0 || i >= lv.r.x1 || j < lv.r.y0 || j >= lv.r.y1)
        return 0;
    if (!coverage)
        return 255;
    size_t a = (size_t)(j - lv.oy) * lv.stride + (size_t)(i - lv.ox);
    return lv.m ? lv.m[a] : lv.v[a] == lv.k ? 0 : 255;
}

#if defined(__ARM_NEON)
inline uint8x16_t under16(uint8x16_t rest, uint8_t d)
{
    if (d == 255)
        return rest;
    const uint8x8_t k = vdup_n_u8(d);
    return vcombine_u8(vshrn_n_u16(vmull_u8(vget_low_u8(rest), k), 8),
                       vshrn_n_u16(vmull_u8(vget_high_u8(rest), k), 8));
}

inline void opaque16(uint32_t* o, const uint32_t* v)
{
    const uint32x4_t full = vdupq_n_u32(0xFF000000u);
    for (int i = 0; i < 16; i += 4)
        vst1q_u32(o + i, vorrq_u32(vld1q_u32(v + i), full));
}

int opaque_row(uint32_t* o, const uint32_t* v, int n)
{
    int i = 0;
    for (; i + 16 <= n; i += 16)
        opaque16(o + i, v + i);
    return i;
}

int keyed_row(uint32_t* o, const uint32_t* v, uint32_t k, int n)
{
    int i = 0;
    const uint32x4_t key = vdupq_n_u32(k), rgb = vdupq_n_u32(0xFFFFFF), full = vdupq_n_u32(0xFF000000u);
    for (; i + 4 <= n; i += 4) {
        uint32x4_t c = vandq_u32(vld1q_u32(v + i), rgb);
        vst1q_u32(o + i, vbicq_u32(vorrq_u32(c, full), vceqq_u32(c, key)));
    }
    return i;
}

int cover_row(uint32_t* o, const uint32_t* v, const uint8_t* mk, uint32_t t, int n)
{
    int i = 0;
    const uint8x16_t zero = vdupq_n_u8(0);
    uint8x16x4_t c;
    for (int ch = 0; ch < 3; ch++)
        c.val[ch] = vdupq_n_u8((uint8_t)(t >> 8 * ch));
    for (; i + 16 <= n; i += 16) {
        uint32_t w[4];
        std::memcpy(w, mk + i, sizeof w);
        if (!(w[0] | w[1] | w[2] | w[3])) {
            for (int j = 0; j < 16; j += 4)
                vst1q_u32(o + i + j, vreinterpretq_u32_u8(zero));
            continue;
        }
        if (v && (w[0] & w[1] & w[2] & w[3]) == ~0u) {
            opaque16(o + i, v + i);
            continue;
        }
        const uint8x16_t m = vld1q_u8(mk + i), rest = vmvnq_u8(m), some = vtstq_u8(m, m);
        if (v)
            c = vld4q_u8((const uint8_t*)(v + i));
        uint8x16x4_t p;
        for (int ch = 0; ch < 3; ch++)
            p.val[ch] = vandq_u8(vqsubq_u8(c.val[ch], under16(rest, (uint8_t)(t >> 8 * ch))), some);
        p.val[3] = m;
        vst4q_u8((uint8_t*)(o + i), p);
    }
    return i;
}

int ground_row(uint32_t* o, uint32_t g, int n)
{
    int i = 0;
    const uint32x4_t clear = vdupq_n_u32(g);
    for (; i + 16 <= n; i += 16) {
        const uint32x4_t v0 = vld1q_u32(o + i), v1 = vld1q_u32(o + i + 4), v2 = vld1q_u32(o + i + 8),
                         v3 = vld1q_u32(o + i + 12);
        const uint32x4_t every = vandq_u32(vandq_u32(v0, v1), vandq_u32(v2, v3)),
                         any = vorrq_u32(vorrq_u32(v0, v1), vorrq_u32(v2, v3));
        const uint32x2_t e = vand_u32(vget_low_u32(every), vget_high_u32(every)),
                         a = vorr_u32(vget_low_u32(any), vget_high_u32(any));
        if ((vget_lane_u32(e, 0) & vget_lane_u32(e, 1)) >= 0xFF000000u)
            continue;
        if (!(vget_lane_u32(a, 0) | vget_lane_u32(a, 1))) {
            for (int j = 0; j < 16; j += 4)
                vst1q_u32(o + i + j, clear);
            continue;
        }
        uint8x16x4_t p = vld4q_u8((const uint8_t*)(o + i));
        const uint8x16_t rest = vmvnq_u8(p.val[3]), none = vceqq_u8(p.val[3], vdupq_n_u8(0));
        for (int ch = 0; ch < 3; ch++) {
            const uint8_t d = (uint8_t)(g >> 8 * ch);
            p.val[ch] = vqaddq_u8(p.val[ch], vbslq_u8(none, vdupq_n_u8(d), under16(rest, d)));
        }
        vst4q_u8((uint8_t*)(o + i), p);
    }
    return i;
}
#else
int opaque_row(uint32_t*, const uint32_t*, int) { return 0; }
int keyed_row(uint32_t*, const uint32_t*, uint32_t, int) { return 0; }
int cover_row(uint32_t*, const uint32_t*, const uint8_t*, uint32_t, int) { return 0; }
int ground_row(uint32_t*, uint32_t, int) { return 0; }
#endif

}

void gl_pan_inverse(const Projection& pr, double* m) { Xform::of(pr).inverse(m); }

void gl_pan_forward(const Projection& pr, const GlPanTex& t, double* h)
{
    double m[9], f[9];
    gl_pan_inverse(pr, m);
    if (!mat3_invert(m, f)) {
        std::fill(h, h + 9, 0.0);
        return;
    }
    double u[9] = {t.sw, 0, t.x0, 0, t.sh, t.y0, 0, 0, 1};
    mat3_mul(f, u, h);
}

bool gl_pan_map(const double* m, double x, double y, double* u, double* v)
{
    double w = m[6] * x + m[7] * y + m[8];
    if (!(w > 0))
        return false;
    *u = (m[0] * x + m[1] * y + m[2]) / w;
    *v = (m[3] * x + m[4] * y + m[5]) / w;
    return true;
}

uint32_t gl_pan_texel(const MipViewT<X888>& lv, bool coverage, int i, int j, uint32_t ground)
{
    if (i < lv.r.x0 || i >= lv.r.x1 || j < lv.r.y0 || j >= lv.r.y1)
        return coverage ? 0u : 0xFF000000u | (ground & 0xFFFFFF);
    size_t a = (size_t)(j - lv.oy) * lv.stride + (size_t)(i - lv.ox);
    uint32_t v = lv.v[a] & 0xFFFFFF;
    if (!coverage)
        return 0xFF000000u | v;
    int m = lv.m ? lv.m[a] : v == (lv.k & 0xFFFFFF) ? 0 : 255;
    if (m == 0)
        return 0u;
    uint32_t p = (uint32_t)m << 24;
    for (int sh = 0; sh < 24; sh += 8) {
        int q = (int)(v >> sh & 255) - gl_blend_dst((int)(lv.k >> sh & 255), m);
        p |= (uint32_t)std::clamp(q, 0, 255) << sh;
    }
    return p;
}

GlPanTex gl_pan_geom(const MipViewT<X888>& lv)
{
    GlPanTex t;
    Rect r = lv.r;
    t.w = r.x1 - r.x0 + 2;
    t.h = r.y1 - r.y0 + 2;
    double step = (double)(1 << lv.shift);
    t.x0 = (r.x0 - 1) * step;
    t.y0 = (r.y0 - 1) * step;
    t.sw = t.w * step;
    t.sh = t.h * step;
    return t;
}

void gl_pan_cover_texture(const MipViewT<X888>& lv, GlPanTex& out) { gl_pan_texture(lv, true, out, 0); }

void gl_pan_texture(const MipViewT<X888>& lv, bool coverage, GlPanTex& out, uint32_t ground)
{
    Rect r = lv.r;
    out = gl_pan_geom(lv);
    out.px.resize((size_t)out.w * out.h);
    for (int j = 0; j < out.h; j++)
        for (int i = 0; i < out.w; i++)
            out.px[(size_t)j * out.w + i] = gl_pan_texel(lv, coverage, r.x0 - 1 + i, r.y0 - 1 + j, ground);
}

int gl_fold_touched(int a, int b, int fold)
{
    int n = 0, end = 0;
    for (int lane = 3; lane >= 0; lane--) {
        int s = std::max({0, a + 1 - lane * fold, end}), e = std::min(fold + 2, b + 1 - lane * fold);
        if (e > s) {
            n += e - s;
            end = e;
        }
    }
    return n;
}

int gl_fold_fit(int a, int most, int fold, int64_t cap)
{
    int lo = 0, hi = most;
    while (lo < hi) {
        int mid = lo + (hi - lo + 1) / 2;
        if (gl_fold_touched(a, a + mid, fold) <= cap)
            lo = mid;
        else
            hi = mid - 1;
    }
    return lo;
}

void gl_fold_row(const uint32_t* row, int w, int t, int x, uint32_t* const* dst, int n, int stride, int fold)
{
    for (int lane = 0; lane < 4; lane++) {
        int y = t - lane * fold + 1;
        if (y < 0 || y > fold + 1)
            continue;
        for (int b = 0; b < n; b++) {
            uint8_t* o = (uint8_t*)(dst[b] + (size_t)y * stride + x) + gl_lane_byte(lane);
            for (int i = 0; i < w; i++)
                o[4 * i] = (uint8_t)(row[i] >> 24);
        }
    }
}

int64_t gl_ink_write(const uint8_t* cov, int w, int h, uint32_t* dst, int stride, int fold)
{
    static thread_local std::vector<uint8_t> none;
    none.assign((size_t)w, 0);
    for (int y = 0; y < fold + 2; y++) {
        const uint8_t* s[4];
        for (int lane = 0; lane < 4; lane++) {
            int j = lane * fold + y - 2;
            s[gl_lane_byte(lane)] = j >= 0 && j < h ? cov + (size_t)j * w : none.data();
        }
        uint32_t* o = dst + (size_t)y * stride;
        o[0] = o[w + 1] = 0;
        o++;
        int i = 0;
#if defined(__ARM_NEON)
        for (; i + 16 <= w; i += 16) {
            uint8x16x4_t v{{vld1q_u8(s[0] + i), vld1q_u8(s[1] + i), vld1q_u8(s[2] + i), vld1q_u8(s[3] + i)}};
            vst4q_u8((uint8_t*)(o + i), v);
        }
#endif
        for (; i < w; i++)
            o[i] = (uint32_t)s[0][i] | (uint32_t)s[1][i] << 8 | (uint32_t)s[2][i] << 16 | (uint32_t)s[3][i] << 24;
    }
    return (int64_t)(w + 2) * (fold + 2) * (int64_t)sizeof(uint32_t);
}

int64_t gl_pan_write_rect(const MipViewT<X888>& lv, bool coverage, Rect texels, uint32_t* const* dst, int n, int stride,
                          int fold, uint32_t ground)
{
    return gl_pan_write_at(lv, lv.r.y0, lv.r.y1 - lv.r.y0 + 2, lv.r.y1 - lv.oy, coverage, texels, dst, n, stride, fold,
                           ground);
}

int64_t gl_pan_write_at(const MipViewT<X888>& lv, int top, int slot_rows, int src_rows, bool coverage, Rect texels,
                        uint32_t* const* dst, int n, int stride, int fold, uint32_t ground, int gx,
                        uint32_t over_ground)
{
    Rect r = lv.r;
    texels = texels.intersect({r.x0 - 1, std::max(r.y0, top) - 1, r.x1 + 1, std::min(r.y1 + 1, top - 1 + slot_rows)});
    if (texels.empty())
        return 0;
    uint32_t k = lv.k & 0xFFFFFF, edge = coverage ? 0u : 0xFF000000u | (ground & 0xFFFFFF),
             t = lv.v ? k : lv.tint & 0xFFFFFF;
    uint32_t sub[256];
    if (coverage)
        for (int m = 0; m < 256; m++) {
            sub[m] = 0;
            for (int sh = 0; sh < 24; sh += 8)
                sub[m] |= (uint32_t)gl_blend_dst((int)(t >> sh & 255), m) << sh;
        }
    uint32_t over[256];
    gx = fold ? 0 : std::min(gx, r.x1 - r.x0);
    bool wide = gx > 0 && gx >= r.x1 - r.x0;
    int cx0 = wide ? 0 : std::max(texels.x0, r.x0) - texels.x0,
        cx1 = wide ? texels.x1 - texels.x0 : std::min(texels.x1, r.x0 + gx) - texels.x0;
    bool compose = gx > 0 && cx1 > cx0;
    uint32_t clear = over_ground & 0xFFFFFF;
    if (compose)
        for (int m = 0; m < 256; m++) {
            over[m] = 0;
            for (int sh = 0; sh < 24; sh += 8)
                over[m] |= (uint32_t)gl_blend_dst((int)(over_ground >> sh & 255), m) << sh;
        }
    Rect in = texels.intersect(r).intersect({r.x0, lv.oy, r.x1, lv.oy + src_rows});
    int w = texels.x1 - texels.x0;
    static thread_local std::vector<uint32_t> row;
    row.resize((size_t)w);
    for (int j = texels.y0; j < texels.y1; j++) {
        bool inside = !in.empty() && j >= in.y0 && j < in.y1;
        std::fill(row.begin(), row.end(), edge);
        if (inside) {
            size_t a = (size_t)(j - lv.oy) * lv.stride + (size_t)(in.x0 - lv.ox);
            const uint32_t* v = lv.v ? lv.v + a : nullptr;
            uint32_t* o = row.data() + (in.x0 - texels.x0);
            int cn = in.x1 - in.x0;
            if (!coverage) {
                for (int i = v ? opaque_row(o, v, cn) : 0; i < cn; i++)
                    o[i] = 0xFF000000u | (v ? v[i] & 0xFFFFFF : t);
            } else {
                const uint8_t* mk = lv.m ? lv.m + a : nullptr;
                for (int i = mk ? cover_row(o, v, mk, t, cn) : v ? keyed_row(o, v, k, cn) : 0; i < cn; i++) {
                    uint32_t c = v ? v[i] & 0xFFFFFF : t;
                    uint32_t m = mk ? mk[i] : c == k ? 0 : 255;
                    if (m == 255) {
                        o[i] = 0xFF000000u | c;
                    } else if (m == 0) {
                        o[i] = 0;
                    } else {
                        uint32_t p = m << 24, d = sub[m];
                        for (int sh = 0; sh < 24; sh += 8) {
                            int q = (int)(c >> sh & 255) - (int)(d >> sh & 255);
                            p |= (uint32_t)std::clamp(q, 0, 255) << sh;
                        }
                        o[i] = p;
                    }
                }
            }
        }
        if (compose && (wide || (j >= r.y0 && j < r.y1)))
            for (uint32_t *o = row.data() + cx0 + ground_row(row.data() + cx0, clear, cx1 - cx0),
                          *e = row.data() + cx1;
                 o < e; o++) {
                uint32_t a = *o >> 24;
                if (a == 255)
                    continue;
                if (a == 0) {
                    *o = clear;
                    continue;
                }
                uint32_t d = over[a], p = a << 24;
                for (int sh = 0; sh < 24; sh += 8)
                    p |= (uint32_t)std::min((int)(*o >> sh & 255) + (int)(d >> sh & 255), 255) << sh;
                *o = p;
            }
        if (fold) {
            gl_fold_row(row.data(), w, j - top + 1, texels.x0 - r.x0 + 1, dst, n, stride, fold);
            continue;
        }
        size_t off = (size_t)(j - top + 1) * stride + (size_t)(texels.x0 - r.x0 + 1);
        for (int b = 0; b < n; b++)
            std::memcpy(dst[b] + off, row.data(), (size_t)w * sizeof(uint32_t));
    }
    int rows = fold ? gl_fold_touched(texels.y0 - top + 1, texels.y1 - top + 1, fold) : texels.y1 - texels.y0;
    return (int64_t)w * rows * n * (int64_t)sizeof(uint32_t);
}

int64_t gl_pan_write_rect(const MipViewT<X888>& lv, bool coverage, Rect texels, uint32_t* dst, int stride,
                          uint32_t ground)
{
    return gl_pan_write_rect(lv, coverage, texels, &dst, 1, stride, 0, ground);
}

int64_t gl_pan_cover_rect(const MipViewT<X888>& lv, Rect texels, uint32_t* const* dst, int n, int stride, int fold)
{
    return gl_pan_write_rect(lv, true, texels, dst, n, stride, fold, 0);
}

int64_t gl_pan_cover_at(const MipViewT<X888>& lv, int top, int slot_rows, int src_rows, Rect texels,
                        uint32_t* const* dst, int n, int stride, int fold, int gx, uint32_t over_ground)
{
    return gl_pan_write_at(lv, top, slot_rows, src_rows, true, texels, dst, n, stride, fold, 0, gx, over_ground);
}

int gl_pan_cover(const MipViewT<X888>& lv, bool coverage, const double* m, int x, int y)
{
    double u, v;
    if (!gl_pan_map(m, x + 0.5, y + 0.5, &u, &v))
        return 0;
    double step = (double)(1 << lv.shift);
    int i = (int)std::floor(u / step - 0.5), j = (int)std::floor(v / step - 0.5);
    int c[4] = {texel_cover(lv, coverage, i, j), texel_cover(lv, coverage, i + 1, j),
                texel_cover(lv, coverage, i, j + 1), texel_cover(lv, coverage, i + 1, j + 1)};
    bool zero = true, full = true;
    for (int k : c) {
        zero = zero && k == 0;
        full = full && k == 255;
    }
    return zero ? 0 : full ? 2 : 1;
}

}
