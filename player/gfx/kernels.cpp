#include "kernels.h"

#include <algorithm>
#include <type_traits>
#include <vector>

#include "../core/curves.h"

#if defined(__aarch64__)
#include <arm_neon.h>
#endif

namespace fd::kern {

namespace {

inline uint32_t blend1(uint32_t d, uint32_t s, uint32_t a)
{
    uint32_t rb = d & 0xFF00FF, g = d & 0xFF00;
    rb = (rb + ((((s & 0xFF00FF) - rb) * a) >> 8)) & 0xFF00FF;
    g = (g + ((((s & 0xFF00) - g) * a) >> 8)) & 0xFF00;
    return rb | g;
}

struct Recip {
    uint32_t m[17];
};

constexpr Recip make_recip()
{
    Recip r{};
    for (int k = 1; k <= 16; k++)
        r.m[k] = (uint32_t)((65536 + k - 1) / k);
    return r;
}

constexpr Recip kRecip = make_recip();

inline uint32_t div_k(uint32_t v, int k) { return (v * kRecip.m[k]) >> 16; }

template <class L> uint32_t* col_of(const SurfaceT<X888, L>& p, int x, int& step)
{
    step = p.stride;
    return p.px + x;
}

template <class L> Rect mem_of(const SurfaceT<X888, L>& p, Rect r) { return r.intersect(p.rect()); }

struct Cols {
    int n = 0, total = 1;
    int64_t sub[4]{};
    int cov[17]{};
    fx c = 0, sn = 0;
    int64_t inv = 0;
};

struct Col {
    int live = 0;
    int sx[4];
    int64_t step[4];
};

Col setup_col(int x, Rect s, const Projection& pr, const Cols& k)
{
    Col o;
    for (int i = 0; i < k.n; i++) {
        int64_t xl = ((((int64_t)x << kFxBits) + k.sub[i] - pr.x) * k.inv) >> kFxBits;
        int64_t xp = xl - ((int64_t)pr.hinge << kFxBits);
        int64_t den = k.c - ((xp * k.sn) >> kFxBits) / pr.d;
        if (den <= 0)
            continue;
        int v = pr.hinge + (int)((xp * kOne / den) >> kFxBits);
        if (v < s.x0 || v >= s.x1)
            continue;
        o.sx[o.live] = v;
        o.step[o.live] = ((((int64_t)k.c << kFxBits) / den) * k.inv) >> kFxBits;
        o.live++;
    }
    return o;
}

inline void put(uint32_t& o, uint32_t rb, uint32_t g, int cnt, int a, const Cols& k)
{
    uint32_t v = div_k(rb >> 16, cnt) << 16 | div_k(g >> 8, cnt) << 8 | div_k(rb & 0xFFFF, cnt);
    int aa = a * k.cov[cnt] >> 8;
    o = aa >= 256 ? v : blend1(o, v, (uint32_t)aa);
}

void project_rows(const SurfaceT<X888, Rows>& src, Rect s, const SurfaceT<X888, Rows>& dst, Rect d,
                  const Projection& pr, const Cols& k, const std::vector<Col>& cols, uint32_t bg, int a)
{
    const int n = k.n, w = d.x1 - d.x0;
    const unsigned sh = (unsigned)(s.y1 - s.y0);
    int sstep;
    const uint32_t* base = col_of(src, 0, sstep);
    for (int y = d.y0; y < d.y1; y++) {
        int64_t Y[4];
        for (int j = 0; j < n; j++)
            Y[j] = ((int64_t)y << kFxBits) + k.sub[j] - pr.y;
        uint32_t* out = dst.px + (size_t)y * dst.stride;
        for (int x = 0; x < w; x++) {
            const Col& cl = cols[(size_t)x];
            uint32_t rb = 0, g = 0;
            int cnt = 0;
            for (int j = 0; j < n; j++)
                for (int i = 0; i < cl.live; i++) {
                    int sy = (int)((Y[j] * cl.step[i]) >> (2 * kFxBits));
                    if ((unsigned)sy - (unsigned)s.y0 >= sh)
                        continue;
                    uint32_t v = base[(size_t)sy * sstep + cl.sx[i]];
                    if (v == bg)
                        continue;
                    rb += v & 0xFF00FF;
                    g += v & 0xFF00;
                    cnt++;
                }
            if (cnt)
                put(out[d.x0 + x], rb, g, cnt, a, k);
        }
    }
}

template <class L, class F> void each_row(const SurfaceT<X888, L>& p, Rect portrait, F f)
{
    Rect m = mem_of(p, portrait);
    for (int r = m.y0; r < m.y1; r++)
        f(p.px + (size_t)r * p.stride + m.x0, m.x1 - m.x0);
}

}

void fill_span(uint32_t* d, uint32_t v, int n)
{
    int i = 0;
#if defined(__aarch64__)
    uint32x4_t q = vdupq_n_u32(v);
    for (; i + 16 <= n; i += 16) {
        vst1q_u32(d + i, q);
        vst1q_u32(d + i + 4, q);
        vst1q_u32(d + i + 8, q);
        vst1q_u32(d + i + 12, q);
    }
    for (; i + 4 <= n; i += 4)
        vst1q_u32(d + i, q);
#endif
    for (; i < n; i++)
        d[i] = v;
}

template <class L> void fill(const SurfaceT<X888, L>& p, Rect portrait, uint32_t v)
{
    each_row(p, portrait, [&](uint32_t* d, int n) { fill_span(d, v, n); });
}

template <class L>
void project(const SurfaceT<X888, L>& src, Rect s, const SurfaceT<X888, L>& dst, Rect d, const Projection& pr,
             uint32_t bg, int a)
{
    d = d.intersect(dst.rect());
    if (a <= 0 || d.empty() || pr.scale <= 0)
        return;
    Cols k;
    k.n = std::clamp((int)((kOne + pr.scale - 1) / pr.scale), 1, 4);
    k.total = k.n * k.n;
    for (int i = 0; i < k.n; i++)
        k.sub[i] = ((int64_t)(2 * i + 1) << kFxBits) / (2 * k.n);
    for (int i = 0; i <= 16; i++)
        k.cov[i] = i * 256 / k.total;
    k.c = cos_deg(pr.angle);
    k.sn = sin_deg(pr.angle);
    k.inv = ((int64_t)kOne << kFxBits) / pr.scale;
    std::vector<Col> cols((size_t)(d.x1 - d.x0));
    for (int x = d.x0; x < d.x1; x++)
        cols[(size_t)(x - d.x0)] = setup_col(x, s, pr, k);
    project_rows(src, s, dst, d, pr, k, cols, bg, a);
}

template void fill(const SurfaceT<X888, Rows>&, Rect, uint32_t);
template void project(const SurfaceT<X888, Rows>&, Rect, const SurfaceT<X888, Rows>&, Rect, const Projection&, uint32_t,
                      int);

}
