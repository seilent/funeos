#include "backdrop.h"

#include <algorithm>

#include "../core/prof.h"
#include "pairs.h"
#if defined(__aarch64__)
#include "kernels.h"
#endif

namespace fd {

namespace {

template <class T> struct Mix {
    T fill = 0, dim = 0;
    int a[2] = {0, 0};
    int k = 0;
};

struct Lerp565 {
    uint32_t a, kb, kg;

    explicit Lerp565(int v)
        : a((uint32_t)v), kb((31u * (256u - a) + 128u) * 0x10001u), kg((63u * (256u - a) + 128u) * 0x10001u)
    {
    }
    uint32_t pair(uint32_t d, uint32_t s) const
    {
        uint32_t nd = ~d;
        uint32_t xb = nd & 0x001F001Fu, xg = nd >> 5 & 0x003F003Fu, xr = nd >> 11 & 0x001F001Fu;
        uint32_t b = (((s & 0x001F001Fu) + xb) * a + kb) >> 8 & 0x00FF00FFu;
        uint32_t g = (((s >> 5 & 0x003F003Fu) + xg) * a + kg) >> 8 & 0x00FF00FFu;
        uint32_t r = (((s >> 11 & 0x001F001Fu) + xr) * a + kb) >> 8 & 0x00FF00FFu;
        return b + (g << 5) + (r << 11) - nd;
    }
    void pair2(uint32_t d0, uint32_t s0, uint32_t d1, uint32_t s1, uint32_t& r0, uint32_t& r1) const
    {
        uint32_t n0 = ~d0, n1 = ~d1;
        uint32_t b0 = (((s0 & 0x001F001Fu) + (n0 & 0x001F001Fu)) * a + kb) >> 8 & 0x00FF00FFu;
        uint32_t b1 = (((s1 & 0x001F001Fu) + (n1 & 0x001F001Fu)) * a + kb) >> 8 & 0x00FF00FFu;
        uint32_t g0 = (((s0 >> 5 & 0x003F003Fu) + (n0 >> 5 & 0x003F003Fu)) * a + kg) >> 8 & 0x00FF00FFu;
        uint32_t g1 = (((s1 >> 5 & 0x003F003Fu) + (n1 >> 5 & 0x003F003Fu)) * a + kg) >> 8 & 0x00FF00FFu;
        uint32_t x0 = (((s0 >> 11 & 0x001F001Fu) + (n0 >> 11 & 0x001F001Fu)) * a + kb) >> 8 & 0x00FF00FFu;
        uint32_t x1 = (((s1 >> 11 & 0x001F001Fu) + (n1 >> 11 & 0x001F001Fu)) * a + kb) >> 8 & 0x00FF00FFu;
        r0 = b0 + (g0 << 5) + (x0 << 11) - n0;
        r1 = b1 + (g1 << 5) + (x1 << 11) - n1;
    }
    void pair2(uint32_t d0, uint32_t s0, uint32_t d1, uint32_t s1, const Blend565& dim, uint32_t& r0,
               uint32_t& r1) const
    {
        auto both = [](uint32_t d, uint32_t s, uint32_t e, uint32_t t, uint32_t mask, uint32_t a, uint32_t k,
                       uint32_t ia, uint32_t dk, uint32_t& x, uint32_t& y) {
            uint32_t nd = ~d & mask, ne = ~e & mask;
            uint32_t v = (((s & mask) + nd) * a + k) >> 8 & 0x00FF00FFu;
            uint32_t w = (((t & mask) + ne) * a + k) >> 8 & 0x00FF00FFu;
            x = ((v - nd) * ia + dk) >> 8 & mask;
            y = ((w - ne) * ia + dk) >> 8 & mask;
        };
        uint32_t b0, b1, g0, g1, x0, x1;
        both(d0, s0, d1, s1, 0x001F001Fu, a, kb, dim.ia, dim.kb, b0, b1);
        both(d0 >> 5, s0 >> 5, d1 >> 5, s1 >> 5, 0x003F003Fu, a, kg, dim.ia, dim.kg, g0, g1);
        both(d0 >> 11, s0 >> 11, d1 >> 11, s1 >> 11, 0x001F001Fu, a, kb, dim.ia, dim.kr, x0, x1);
        r0 = b0 | g0 << 5 | x0 << 11;
        r1 = b1 | g1 << 5 | x1 << 11;
    }
};

template <bool C, int N, bool K>
void mix_line(uint16_t* d, const uint16_t* c, const uint16_t* s0, const uint16_t* s1, const Mix<uint16_t>& in, int n)
{
    const Mix<uint16_t> m = in;
    if constexpr (N == 0 && !K) {
        if constexpr (C)
            copy_px(d, c, n);
        else
            fill_px(d, m.fill, n);
        return;
    }
    Blend565 under(m.fill, C || N == 0 ? 0 : 256 - m.a[0]);
    if constexpr (!C && N == 1 && !K) {
        under.span(d, s0, n);
        return;
    }
    Blend565 dim(m.dim, m.k);
    Lerp565 lr0(m.a[0]), lr1(m.a[1]);
    auto one = [&](int i) {
        uint16_t v = m.fill;
        if constexpr (C)
            v = c[i];
        if constexpr (C && N > 0)
            v = blend565(v, s0[i], m.a[0]);
        if constexpr (!C && N > 0)
            v = under.one(s0[i]);
        if constexpr (N > 1)
            v = blend565(v, s1[i], m.a[1]);
        if constexpr (K)
            v = dim.one(v);
        return v;
    };
    uintptr_t odd = 0;
    if constexpr (C)
        odd |= (uintptr_t)d ^ (uintptr_t)c;
    if constexpr (N > 0)
        odd |= (uintptr_t)d ^ (uintptr_t)s0;
    if constexpr (N > 1)
        odd |= (uintptr_t)d ^ (uintptr_t)s1;
    volatile uint16_t* h = d;
    int i = 0;
    if (odd & 2) {
        for (; i < n; i++)
            h[i] = one(i);
        return;
    }
    if (n > 0 && ((uintptr_t)d & 2)) {
        h[0] = one(0);
        i = 1;
    }
    uint32_t w0 = (uint32_t)m.fill | (uint32_t)m.fill << 16;
    auto word = [&](uint32_t cw, uint32_t w1, uint32_t w2) {
        uint32_t w = w0;
        if constexpr (C)
            w = cw;
        if constexpr (C && N > 0)
            w = lr0.pair(w, w1);
        if constexpr (!C && N > 0)
            w = under.pair(w1);
        if constexpr (N > 1)
            w = lr1.pair(w, w2);
        if constexpr (K)
            w = dim.pair(w);
        return w;
    };
    uint32_t lc = 0, l1 = 0, l2 = 0, lw = word(0, 0, 0);
    int pairs = (n - i) / 2;
    if constexpr (C && N == 1) {
        volatile PixPair* dq = (volatile PixPair*)(d + i);
        const PixPair* cq = (const PixPair*)(c + i);
        const PixPair* sq = (const PixPair*)(s0 + i);
        for (int k = 0; k + 1 < pairs; k += 2, dq += 2, cq += 2, sq += 2) {
            uint32_t ca = cq[0], sa = sq[0], cb = cq[1], sb = sq[1], ra, rb;
            bool na = ca != lc || sa != l1, nb = cb != ca || sb != sa;
            if (na && nb) {
                if constexpr (K)
                    lr0.pair2(ca, sa, cb, sb, dim, ra, rb);
                else
                    lr0.pair2(ca, sa, cb, sb, ra, rb);
            } else {
                ra = na ? word(ca, sa, 0) : lw;
                rb = nb ? word(cb, sb, 0) : ra;
            }
            dq[0] = ra;
            dq[1] = rb;
            lc = cb;
            l1 = sb;
            lw = rb;
        }
        if (pairs & 1) {
            uint32_t ca = cq[0], sa = sq[0];
            dq[0] = ca != lc || sa != l1 ? word(ca, sa, 0) : lw;
        }
        i += 2 * pairs;
        if (i < n)
            h[i] = one(i);
        return;
    }
    volatile PixPair* dp = (volatile PixPair*)(d + i);
    volatile PixPair* const de = dp + pairs;
    [[maybe_unused]] const PixPair *cp = nullptr, *p1 = nullptr, *p2 = nullptr;
    if constexpr (C)
        cp = (const PixPair*)(c + i);
    if constexpr (N > 0)
        p1 = (const PixPair*)(s0 + i);
    if constexpr (N > 1)
        p2 = (const PixPair*)(s1 + i);
    for (; dp != de; dp++) {
        uint32_t cw = 0, w1 = 0, w2 = 0;
        if constexpr (C)
            cw = *cp++;
        if constexpr (N > 0)
            w1 = *p1++;
        if constexpr (N > 1)
            w2 = *p2++;
        if (cw != lc || w1 != l1 || w2 != l2) {
            lc = cw;
            l1 = w1;
            l2 = w2;
            lw = word(cw, w1, w2);
        }
        *dp = lw;
    }
    i += 2 * pairs;
    if (i < n)
        h[i] = one(i);
}

template <bool C, int N, bool K>
void mix_line(uint32_t* d, const uint32_t* c, const uint32_t* s0, const uint32_t* s1, const Mix<uint32_t>& m, int n)
{
    if constexpr (N == 0 && !K) {
        if constexpr (C)
            copy_px(d, c, n);
        else
            fill_px(d, m.fill, n);
        return;
    }
    int i = 0;
#if defined(__aarch64__)
    uint32x4_t f4 = vdupq_n_u32(m.fill), k4 = vdupq_n_u32(m.dim);
    for (; i + 4 <= n; i += 4) {
        uint32x4_t v = f4;
        if constexpr (C)
            v = vld1q_u32(c + i);
        if constexpr (N > 0)
            v = kern::blend4(v, vld1q_u32(s0 + i), (uint32_t)m.a[0]);
        if constexpr (N > 1)
            v = kern::blend4(v, vld1q_u32(s1 + i), (uint32_t)m.a[1]);
        if constexpr (K)
            v = kern::blend4(v, k4, (uint32_t)m.k);
        vst1q_u32(d + i, v);
    }
#endif
    for (; i < n; i++) {
        uint32_t v = m.fill;
        if constexpr (C)
            v = c[i];
        if constexpr (N > 0)
            v = blend_px(v, s0[i], m.a[0]);
        if constexpr (N > 1)
            v = blend_px(v, s1[i], m.a[1]);
        if constexpr (K)
            v = blend_px(v, m.dim, m.k);
        d[i] = v;
    }
}

template <class F, class L> struct Steps {
    SurfaceT<F, L> base{}, s[2]{};
    int n = 0;
    Mix<typename F::T> mix;
};

template <class F, class L> Steps<F, L> steps_of(const BackdropProgramT<F, L>& p)
{
    Steps<F, L> st;
    st.base = p.copy;
    st.mix.fill = F::pack(p.fill);
    for (int j = 0; j < 2; j++) {
        if (!p.src[j].px || p.a[j] <= 0)
            continue;
        if (p.a[j] >= 256) {
            st.base = p.src[j];
            st.s[0] = st.s[1] = SurfaceT<F, L>{};
            st.n = 0;
            continue;
        }
        st.s[st.n] = p.src[j];
        st.mix.a[st.n++] = p.a[j];
    }
    if (p.k >= 256) {
        st.base = st.s[0] = st.s[1] = SurfaceT<F, L>{};
        st.n = 0;
        st.mix.fill = F::pack(p.dim);
    } else if (p.k > 0) {
        st.mix.dim = F::pack(p.dim);
        st.mix.k = p.k;
    }
    return st;
}

template <bool C, int N, bool K, class F, class L>
void mix_rect(const CanvasT<F, L>& dst, Rect q, const Steps<F, L>& st)
{
    using T = typename F::T;
    SurfaceT<F, L> d = dst.surface();
    uint8_t* mask = dst.mask();
    int n = q.x1 - q.x0;
    for (int y = q.y0; y < q.y1; y++) {
        auto at = [&](const SurfaceT<F, L>& s) -> const T* { return s.px ? s.row(y) + q.x0 : nullptr; };
        mix_line<C, N, K>(d.row(y) + q.x0, at(st.base), at(st.s[0]), at(st.s[1]), st.mix, n);
        if (mask)
            std::fill_n(mask + d.index(q.x0, y), n, (uint8_t)255);
    }
}

template <bool C, int N, class F, class L> void mix_dim(const CanvasT<F, L>& dst, Rect q, const Steps<F, L>& st)
{
    if (st.mix.k)
        mix_rect<C, N, true>(dst, q, st);
    else
        mix_rect<C, N, false>(dst, q, st);
}

template <bool C, class F, class L> void mix_ops(const CanvasT<F, L>& dst, Rect q, const Steps<F, L>& st)
{
    if (st.n == 2)
        mix_dim<C, 2>(dst, q, st);
    else if (st.n == 1)
        mix_dim<C, 1>(dst, q, st);
    else
        mix_dim<C, 0>(dst, q, st);
}

}

template <class F, class L>
void backdrop_mix(const CanvasT<F, L>& dst, const Rect* rects, int n, const BackdropProgramT<F, L>& p)
{
    Steps<F, L> st = steps_of(p);
    Rect have = dst.surface().rect();
    for (const SurfaceT<F, L>* s : {&st.base, &st.s[0], &st.s[1]})
        if (s->px)
            have = have.intersect(s->rect());
    for (int k = 0; k < n; k++) {
        Rect q = rects[k].intersect(dst.clip()).intersect(have);
        if (q.empty())
            continue;
        if (st.base.px)
            mix_ops<true>(dst, q, st);
        else
            mix_ops<false>(dst, q, st);
    }
}

template void backdrop_mix<X888, Rows>(const CanvasT<X888, Rows>&, const Rect*, int,
                                       const BackdropProgramT<X888, Rows>&);
template void backdrop_mix<R565, Rows>(const CanvasT<R565, Rows>&, const Rect*, int,
                                       const BackdropProgramT<R565, Rows>&);

void shade_backdrop(const ImageT<X888, Rows>& img, const SurfaceT<R565, Rows>& dst, uint8_t* mask, Rect clip,
                    const int* shade, uint32_t bg)
{
    prof::Scope ps(prof::Shade);
    Rect p = clip.intersect(dst.rect());
    if (p.empty())
        return;
    int n = p.x1 - p.x0;
    for (int y = p.y0; y < p.y1; y++) {
        const uint32_t* s = img.mem.data() + img.index(p.x0, y);
        uint16_t* d = dst.row(y) + p.x0;
        int a = shade[y];
        for (int i = 0; i < n; i++)
            d[i] = shade_px<R565>(s[i], bg, a, p.x0 + i, y);
        if (mask)
            std::fill_n(mask + dst.index(p.x0, y), n, (uint8_t)255);
    }
}

void shade_backdrop(const ImageT<X888, Rows>& img, const SurfaceT<R565, Rows>& dst, Rect clip, const int* shade,
                    uint32_t bg, int a)
{
    prof::Scope ps(prof::Shade);
    Rect p = clip.intersect(dst.rect());
    if (p.empty())
        return;
    int n = p.x1 - p.x0;
    for (int y = p.y0; y < p.y1; y++) {
        const uint32_t* s = img.mem.data() + img.index(p.x0, y);
        uint16_t* d = dst.row(y) + p.x0;
        int k = shade[y];
        for (int i = 0; i < n; i++)
            d[i] = blend565(d[i], shade_px<R565>(s[i], bg, k, p.x0 + i, y), a);
    }
}

}
