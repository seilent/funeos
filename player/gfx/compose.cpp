#include "compose.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <type_traits>
#include <vector>

#if defined(__aarch64__)
#include <arm_neon.h>
#endif

#include "../core/prof.h"
#include "kernels.h"
#include "pairs.h"
#include "xform.h"

namespace fd {

namespace {

struct Taps {
    int stack[kMaxDim];
    std::vector<int> heap;
    int* p = stack;

    explicit Taps(int n)
    {
        if (n > kMaxDim) {
            heap.resize((size_t)n);
            p = heap.data();
        }
    }
    int& operator[](int i) { return p[i]; }
};

int unscale(int v, int c, int64_t inv) { return c + (int)(((int64_t)(v - c) * inv + kHalf) >> kFxBits); }

int signed_div255(int v) { return v >= 0 ? div255(v) : -div255(-v); }

uint32_t premul888(uint32_t d, uint32_t v, int al, int a)
{
    int k = (al + 1) * a >> 8;
    uint32_t out = 0;
    for (int sh = 0; sh < 24; sh += 8) {
        int c = (int)(d >> sh & 0xFF) - ((int)(d >> sh & 0xFF) * k >> 8) + ((int)(v >> sh & 0xFF) * a >> 8);
        out |= (uint32_t)(c > 255 ? 255 : c) << sh;
    }
    return out;
}

uint16_t over_ground(uint16_t d, uint16_t v, int m, uint32_t g, int a)
{
    if (m >= 255)
        return a >= 256 ? v : blend565(d, v, a);
    uint32_t d8 = unpack565(d), v8 = unpack565(v), out = 0;
    for (int sh = 0; sh < 24; sh += 8) {
        int dc = (int)(d8 >> sh & 0xFF);
        int q = std::clamp((int)(v8 >> sh & 0xFF) + signed_div255((dc - (int)(g >> sh & 0xFF)) * (255 - m)), 0, 255);
        if (a < 256)
            q = (q * a + dc * (256 - a) + 128) >> 8;
        out |= (uint32_t)q << sh;
    }
    return pack565(out);
}

struct BaseTab {
    uint32_t b = 0, k = 0;
    bool ok = false;
    int16_t t[3][256];
};

const BaseTab* base_tab(BaseTab& own, uint32_t b, uint32_t k)
{
    thread_local BaseTab tab;
    if (!tab.ok || tab.b != b || tab.k != k) {
        for (int c = 0; c < 3; c++)
            for (int m = 0; m < 256; m++)
                tab.t[c][m] = (int16_t)signed_div255(((int)(b >> 8 * c & 0xFF) - (int)(k >> 8 * c & 0xFF)) * (255 - m));
        tab.b = b;
        tab.k = k;
        tab.ok = true;
    }
    own = tab;
    return &own;
}

template <class F> struct MaskedPx;

template <> struct MaskedPx<R565> {
    uint32_t g;
    int a;
    bool q;
    Over5 o5;
    uint16_t b;
    uint32_t b8;
    const BaseTab* bt;

    MaskedPx(uint32_t ground, int a256, bool motion) : MaskedPx(ground, a256, motion, ground, nullptr) {}
    MaskedPx(uint32_t ground, int a256, bool motion, uint32_t base, BaseTab* own)
        : g(unpack565(pack565(ground))), a(a256), q(motion && a256 < 256), o5(pack565(ground), alpha5(a256)),
          b(pack565(base)), b8(unpack565(b)), bt(q || b == o5.k ? nullptr : base_tab(*own, b8, g))
    {
    }
    [[gnu::always_inline]] uint16_t operator()(uint16_t d, uint16_t v, int m)
    {
        if (m < 255 && d != o5.k)
            return bt && d == b ? on_base(v, m) : edge(d, v, m);
        if (a >= 256)
            return v;
        return q ? lerp565(d, v, o5.a5) : edge(d, v, m);
    }
    [[gnu::noinline]] uint16_t edge(uint16_t d, uint16_t v, int m)
    {
        return q ? o5(d, v, m) : over_ground(d, v, m, g, a);
    }
    [[gnu::always_inline]] uint16_t on_base(uint16_t v, int m) const
    {
        uint32_t v8 = unpack565(v), out = 0;
        for (int c = 0; c < 3; c++) {
            int sh = 8 * c, c8 = std::clamp((int)(v8 >> sh & 0xFF) + bt->t[c][m], 0, 255);
            if (a < 256)
                c8 = (c8 * a + (int)(b8 >> sh & 0xFF) * (256 - a) + 128) >> 8;
            out |= (uint32_t)c8 << sh;
        }
        return pack565(out);
    }
};

template <> struct MaskedPx<X888> {
    uint32_t key;
    int a;
    bool q;
    uint32_t b;
    const BaseTab* bt;

    MaskedPx(uint32_t ground, int a256, bool motion) : MaskedPx(ground, a256, motion, ground, nullptr) {}
    MaskedPx(uint32_t ground, int a256, bool motion, uint32_t base, BaseTab* own)
        : key(ground), a(a256), q(motion && a256 < 256), b(base),
          bt(q || base == ground ? nullptr : base_tab(*own, base, ground))
    {
    }
    uint32_t operator()(uint32_t d, uint32_t v, int m) const
    {
        if (m < 255 && bt && d == b)
            return on_base(v, m);
        return m >= 255 && a >= 256 ? v : q ? over_ground256q(d, v, m, key, a) : over_ground256(d, v, m, key, a);
    }
    uint32_t on_base(uint32_t v, int m) const
    {
        uint32_t out = 0;
        for (int c = 0; c < 3; c++) {
            int sh = 8 * c;
            out |= (uint32_t)std::clamp((int)(v >> sh & 0xFF) + bt->t[c][m], 0, 255) << sh;
        }
        return blend_px(b, out, a);
    }
};

template <class F, class L>
void coverage_impl(const SurfaceT<F, L>& layer, const uint8_t* mask, const SurfaceT<F, L>& dst, Rect p, fx scale,
                   int cx, int cy, uint32_t color, int a, bool motion)
{
    p = p.intersect(layer.rect());
    if (p.empty() || a <= 0 || scale <= 0)
        return;
    auto fwd = [&](int v, int c) { return c + (int)(((int64_t)(v - c) * scale) >> kFxBits); };
    Rect d{fwd(p.x0, cx) - 1, fwd(p.y0, cy) - 1, fwd(p.x1, cx) + 2, fwd(p.y1, cy) + 2};
    d = d.intersect(dst.rect());
    int64_t inv = ((int64_t)kOne << kFxBits) / scale;
    if constexpr (std::is_same_v<L, Rot>) {
        Taps src_col(dst.h);
        for (int y = d.y0; y < d.y1; y++) {
            int sy = cy + (int)(((int64_t)(y - cy) * inv + kHalf) >> kFxBits);
            src_col[y] = sy >= p.y0 && sy < p.y1 ? sy : -1;
        }
        for (int x = d.x0; x < d.x1; x++) {
            int sx = cx + (int)(((int64_t)(x - cx) * inv + kHalf) >> kFxBits);
            if (sx < p.x0 || sx >= p.x1)
                continue;
            const uint32_t* s = layer.mem_row(layer.w - 1 - sx);
            uint32_t* row = dst.mem_row(dst.w - 1 - x);
            for (int y = d.y0; y < d.y1; y++) {
                int sc = src_col[y];
                if (sc < 0)
                    continue;
                int cov = s[sc] >> 8 & 0xFF;
                if (!cov)
                    continue;
                int aa = (cov + 1) * a >> 8;
                row[y] = blend_px(row[y], color, aa);
            }
        }
    } else {
        using T = typename F::T;
        T v = F::pack(color);
        Taps src_x(dst.w);
        for (int x = d.x0; x < d.x1; x++) {
            int sx = unscale(x, cx, inv);
            src_x[x] = sx >= p.x0 && sx < p.x1 ? sx : -1;
        }
        for (int y = d.y0; y < d.y1; y++) {
            int sy = unscale(y, cy, inv);
            if (sy < p.y0 || sy >= p.y1)
                continue;
            const T* s = layer.row(sy);
            const uint8_t* m = mask ? mask + layer.index(0, sy) : nullptr;
            T* row = dst.row(y);
            for (int x = d.x0; x < d.x1; x++) {
                int sc = src_x[x];
                if (sc < 0)
                    continue;
                int cov = m ? m[sc] : (int)(F::unpack(s[sc]) >> 8 & 0xFF);
                if (!cov)
                    continue;
                int aa = (cov + 1) * a >> 8;
                if constexpr (std::is_same_v<F, R565>)
                    row[x] = motion ? lerp565(row[x], v, alpha5(aa)) : blend565(row[x], v, aa);
                else
                    row[x] = F::blend(row[x], v, aa);
            }
        }
    }
}

template <class F, class L>
void blend_scaled_impl(const SurfaceT<F, L>& layer, const uint8_t* mask, const SurfaceT<F, L>& dst, fx scale, int cx,
                       int cy, uint32_t bg, int a, bool motion)
{
    if (a <= 0 || scale <= 0)
        return;
    int64_t inv = ((int64_t)kOne << kFxBits) / scale;
    if constexpr (std::is_same_v<L, Rot>) {
        Taps src_col(dst.h);
        for (int y = 0; y < dst.h; y++) {
            int sy = cy + (int)(((int64_t)(y - cy) * inv + kHalf) >> kFxBits);
            src_col[y] = sy >= 0 && sy < layer.h ? sy : -1;
        }
        for (int x = 0; x < dst.w; x++) {
            int sx = cx + (int)(((int64_t)(x - cx) * inv + kHalf) >> kFxBits);
            if (sx < 0 || sx >= layer.w)
                continue;
            const uint32_t* s = layer.mem_row(layer.w - 1 - sx);
            uint32_t* row = dst.mem_row(dst.w - 1 - x);
            for (int y = 0; y < dst.h; y++) {
                int sc = src_col[y];
                if (sc < 0)
                    continue;
                uint32_t v = s[sc];
                if (v == bg)
                    continue;
                row[y] = a >= 256 ? v : blend_px(row[y], v, a);
            }
        }
    } else {
        using T = typename F::T;
        T key = F::pack(bg);
        MaskedPx<F> mp(bg, a, motion);
        Taps src_x(dst.w);
        for (int x = 0; x < dst.w; x++) {
            int sx = unscale(x, cx, inv);
            src_x[x] = sx >= 0 && sx < layer.w ? sx : -1;
        }
        for (int y = 0; y < dst.h; y++) {
            int sy = unscale(y, cy, inv);
            if (sy < 0 || sy >= layer.h)
                continue;
            const T* s = layer.row(sy);
            const uint8_t* m = mask ? mask + layer.index(0, sy) : nullptr;
            T* row = dst.row(y);
            for (int x = 0; x < dst.w; x++) {
                int sc = src_x[x];
                if (sc < 0)
                    continue;
                T v = s[sc];
                if (m) {
                    if (m[sc]) {
                        if constexpr (std::is_same_v<F, R565>)
                            row[x] = mp(row[x], v, m[sc]);
                        else
                            row[x] = mp.q ? over_ground256q(row[x], v, m[sc], key, a)
                                          : over_ground256(row[x], v, m[sc], key, a);
                    }
                    continue;
                }
                if (v == key)
                    continue;
                row[x] = a >= 256 ? v : F::blend(row[x], v, a);
            }
        }
    }
}

int64_t floor_div(int64_t a, int64_t b) { return a >= 0 ? a / b : -((-a + b - 1) / b); }

struct NearTap {
    int i;
    int64_t r, s;

    NearTap(int v, fx t, fx scale) : s(scale)
    {
        int64_t n = ((int64_t)v << kFxBits) + kHalf - t;
        i = (int)floor_div(n, s);
        r = n - (int64_t)i * s;
    }
    void next()
    {
        for (r += kOne; r >= s; r -= s)
            i++;
    }
};

int rect_taps(Taps& taps, int c0, int c1, int s0, int s1, fx t, fx scale, int& lo)
{
    lo = c1;
    int hi = c1;
    NearTap n(c0, t, scale);
    for (int v = c0; v < c1 && n.i < s1; v++, n.next())
        if (n.i >= s0) {
            if (lo == c1)
                lo = v;
            taps[v] = n.i;
            hi = v + 1;
        }
    return hi;
}

int map_range(const int* map, int c0, int c1, int s0, int s1, int& lo)
{
    lo = c1;
    int hi = c1;
    for (int v = c0; v < c1 && map[v] < s1; v++)
        if (map[v] >= s0) {
            if (lo == c1)
                lo = v;
            hi = v + 1;
        }
    return hi;
}

bool group_mask(const uint8_t* m, int x, int lw, bool aligned)
{
    if (aligned && x >= 0 && x + 4 <= lw)
        return *(const PixPair*)(m + x) != 0;
    for (int i = std::max(x, 0), e = std::min(x + 4, lw); i < e; i++)
        if (m[i])
            return true;
    return false;
}

void ink_span(const uint8_t* m, int a, int b, int& f0, int& f1)
{
    while (a < b && !m[a] && ((uintptr_t)(m + a) & 3))
        a++;
    if (a < b && !m[a])
        while (a + 4 <= b && !*(const PixPair*)(m + a))
            a += 4;
    while (a < b && !m[a])
        a++;
    while (b > a && !m[b - 1] && ((uintptr_t)(m + b) & 3))
        b--;
    if (b > a && !m[b - 1])
        while (b - 4 >= a && !*(const PixPair*)(m + b - 4))
            b -= 4;
    while (b > a && !m[b - 1])
        b--;
    f0 = a;
    f1 = b;
}

template <class T> bool group_px(const T* p, T key, int x, int lw)
{
    for (int i = std::max(x, 0), e = std::min(x + 4, lw); i < e; i++)
        if (p[i] != key)
            return true;
    return false;
}

template <class T> int ink_groups(const T* p, const uint8_t* m, T key, int x0, int x1, int lw, int* out)
{
    int n = 0;
    bool aligned = m && ((uintptr_t)m & 3) == 0;
    for (int g = x0 >> 2, g1 = (x1 + 3) >> 2; g < g1; g++) {
        if (!(m ? group_mask(m, 4 * g, lw, aligned) : group_px(p, key, 4 * g, lw)))
            continue;
        int a = std::max(4 * g, x0), b = std::min(4 * g + 4, x1);
        if (n && out[2 * n - 1] >= a) {
            out[2 * n - 1] = b;
        } else {
            out[2 * n] = a;
            out[2 * n + 1] = b;
            n++;
        }
    }
    return n;
}

struct PairMemo {
    uint32_t d = 0, v = 0, m = 0, r = 0;
};

struct Fade565 {
    uint16_t k = 0;
    int a5 = 0, miss = 0;
};

template <class Px>
[[gnu::always_inline]] inline void pair565(uint16_t* d, int x, uint32_t vw, uint32_t mw, bool whole, Px& px,
                                           PairMemo& c)
{
    if (whole && mw == 0xFFFF) {
        *(PixPair*)(d + x) = vw;
        return;
    }
    uint32_t dw = *(const PixPair*)(d + x);
    if (dw != c.d || vw != c.v || mw != c.m) {
        uint32_t lo = (mw & 0xFF) ? px((uint16_t)dw, (uint16_t)vw, (int)(mw & 0xFF)) : dw & 0xFFFF;
        uint32_t hi = (mw >> 8) ? px((uint16_t)(dw >> 16), (uint16_t)(vw >> 16), (int)(mw >> 8)) : dw >> 16;
        c = PairMemo{dw, vw, mw, lo | hi << 16};
    }
    *(PixPair*)(d + x) = c.r;
}

template <class Px>
[[gnu::always_inline]] inline uint32_t fade_px(uint16_t d, uint16_t v, int m, const Fade565& f, Px& px)
{
    return m == 255 || d == f.k ? lerp565(d, v, f.a5) : px.edge(d, v, m);
}

template <class Px>
[[gnu::always_inline]] inline void fade565(uint16_t* d, int x, uint32_t vw, uint32_t mw, Px& px, PairMemo& c,
                                           Fade565& f)
{
    uint32_t dw = *(const PixPair*)(d + x);
    bool on = f.miss < 4;
    if (on && dw == c.d && vw == c.v && mw == c.m) {
        *(PixPair*)(d + x) = c.r;
        f.miss = 0;
        return;
    }
    uint32_t lo = (mw & 0xFF) ? fade_px((uint16_t)dw, (uint16_t)vw, (int)(mw & 0xFF), f, px) : dw & 0xFFFF;
    uint32_t hi = (mw >> 8) ? fade_px((uint16_t)(dw >> 16), (uint16_t)(vw >> 16), (int)(mw >> 8), f, px) : dw >> 16;
    uint32_t r = lo | hi << 16;
    if (on) {
        c = PairMemo{dw, vw, mw, r};
        f.miss++;
    }
    *(PixPair*)(d + x) = r;
}

template <bool Fade, class Px>
[[gnu::always_inline]] inline void put565(uint16_t* d, int x, uint32_t vw, uint32_t mw, bool whole, Px& px,
                                          PairMemo& c, Fade565& f)
{
    if constexpr (Fade)
        fade565(d, x, vw, mw, px, c, f);
    else
        pair565(d, x, vw, mw, whole, px, c);
}

template <class Px>
[[gnu::always_inline]] inline void one565(uint16_t* d, const uint16_t* l, const uint8_t* m, const int* sx, int ox,
                                          int i, Px& px)
{
    int s = sx ? sx[i] : i + ox;
    if (m[s])
        d[i] = px(d[i], l[s], m[s]);
}

template <bool Fade, class Px>
[[gnu::always_inline]] inline void two565(uint16_t* d, const uint16_t* l, const uint8_t* m, const int* sx, int ox,
                                          int i, bool whole, Px& px, PairMemo& c, Fade565& f)
{
    int s0 = sx ? sx[i] : i + ox, s1 = sx ? sx[i + 1] : i + 1 + ox;
    uint32_t mw = (uint32_t)m[s0] | (uint32_t)m[s1] << 8;
    if (mw)
        put565<Fade>(d, i, (uint32_t)l[s0] | (uint32_t)l[s1] << 16, mw, whole, px, c, f);
}

template <bool Fade, class Px>
void span565(uint16_t* d, const uint16_t* l, const uint8_t* m, const int* sx, int ox, int lw, int x, int x1, Px& px,
             PairMemo& c)
{
    bool whole = px.a >= 256;
    Fade565 f{px.o5.k, px.o5.a5, 0};
    if (x < x1 && ((uintptr_t)(d + x) & 2))
        one565(d, l, m, sx, ox, x++, px);
    if (sx) {
        for (; x + 1 < x1; x += 2)
            two565<Fade>(d, l, m, sx, ox, x, whole, px, c, f);
    } else if (x + 1 < x1 && !((uintptr_t)(l + x + ox) & 2)) {
        for (; x + 1 < x1; x += 2) {
            uint32_t mw = (uint32_t)m[x + ox] | (uint32_t)m[x + ox + 1] << 8;
            if (mw)
                put565<Fade>(d, x, *(const PixPair*)(l + x + ox), mw, whole, px, c, f);
        }
    } else if (x + 1 < x1) {
        if (x + ox < 1) {
            two565<Fade>(d, l, m, sx, ox, x, whole, px, c, f);
            x += 2;
        }
        if (x + 1 < x1) {
            uint32_t w0 = *(const PixPair*)(l + x + ox - 1);
            for (; x + 1 < x1 && x + ox + 2 < lw; x += 2) {
                uint32_t w1 = *(const PixPair*)(l + x + ox + 1);
                uint32_t mw = (uint32_t)m[x + ox] | (uint32_t)m[x + ox + 1] << 8;
                if (mw)
                    put565<Fade>(d, x, w0 >> 16 | w1 << 16, mw, whole, px, c, f);
                w0 = w1;
            }
        }
        for (; x + 1 < x1; x += 2)
            two565<Fade>(d, l, m, sx, ox, x, whole, px, c, f);
    }
    if (x < x1)
        one565(d, l, m, sx, ox, x, px);
}

template <int Mode, bool Flat>
void solid565(uint16_t* d, const uint16_t* l, const int* sx, int ox, int x, int x1, int a, int a5)
{
    auto tex = [&](int i) -> uint32_t {
        if constexpr (Flat)
            return l[i + ox];
        else
            return l[sx[i]];
    };
    auto one = [&](uint16_t p, uint32_t v) -> uint32_t {
        if constexpr (Mode == 1)
            return lerp565(p, (uint16_t)v, a5);
        else
            return blend565(p, (uint16_t)v, a);
    };
    if constexpr (Mode == 0 && Flat) {
        if (x < x1)
            std::memcpy(d + x, l + x + ox, (size_t)(x1 - x) * sizeof(uint16_t));
    } else if constexpr (Mode == 0) {
        if (x < x1 && ((uintptr_t)(d + x) & 2)) {
            d[x] = (uint16_t)tex(x);
            x++;
        }
        for (; x + 1 < x1; x += 2)
            *(PixPair*)(d + x) = tex(x) | tex(x + 1) << 16;
        if (x < x1)
            d[x] = (uint16_t)tex(x);
    } else {
        if (x < x1 && ((uintptr_t)(d + x) & 2)) {
            d[x] = (uint16_t)one(d[x], tex(x));
            x++;
        }
        for (; x + 1 < x1; x += 2) {
            uint32_t dw = *(const PixPair*)(d + x);
            *(PixPair*)(d + x) = one((uint16_t)dw, tex(x)) | one((uint16_t)(dw >> 16), tex(x + 1)) << 16;
        }
        if (x < x1)
            d[x] = (uint16_t)one(d[x], tex(x));
    }
}

int bit_next(const uint32_t* w, int g, int g1, bool set)
{
    while (g < g1) {
        uint32_t v = (set ? w[g >> 5] : ~w[g >> 5]) >> (g & 31);
        if (v)
            return std::min(g1, g + __builtin_ctz(v));
        g = (g | 31) + 1;
    }
    return g1;
}

template <class F, class L>
void scrim_rect(const SurfaceT<F, L>& page, const SurfaceT<F, L>& dst, Rect p, uint32_t color, int a, bool motion);

template <class F, class Px>
void masked_rows(const SurfaceT<F, Rows>& layer, const uint8_t* mask, const SurfaceT<F, Rows>& dst, const int* sx,
                 const int* sy, int xa, int xb, int ya, int yb, Px px, const MapsForms* fm)
{
    using T = typename F::T;
    int e0 = sx[xa], e1 = sx[xb - 1] + 1;
    bool flat = true, scan = e1 - e0 <= kMaxDim;
    for (int x = xa + 1; x < xb; x++) {
        flat = flat && sx[x] == sx[x - 1] + 1;
        scan = scan && sx[x] >= sx[x - 1];
    }
    int ox = sx[xa] - xa, lo[kMaxDim + 1], runs[kMaxDim / 2 + 8], seg[3 * (kMaxDim / 4 + 8)];
    if (scan)
        for (int e = e0, x = xa; e <= e1; e++) {
            while (x < xb && sx[x] < e)
                x++;
            lo[e - e0] = x;
        }
    InkGroups* ig = fm && scan ? fm->groups : nullptr;
    bool rep = fm && fm->repeat;
    int nr = 0, ns = 0, last = INT32_MIN, seen = 0, g0 = e0 >> 2, g1 = (e1 + 3) >> 2;
    long inked = 0;
    uint32_t r_in = 0, r_solid = 0, r_skip = 0;
    MapsTally t;
    PairMemo c;
    ScrimUnder* su = fm ? fm->scrim : nullptr;
    SurfaceT<F, Rows> page = dst;
    if (su) {
        page.px = static_cast<T*>(const_cast<void*>(su->page));
        page.stride = su->stride;
    }
    auto under = [&](int y) {
        if (!su || !su->rows[y])
            return;
        su->rows[y] = 0;
        su->fused++;
        scrim_rect(page, dst, Rect{su->r.x0, y, su->r.x1, y + 1}, su->rgb, su->a, false);
    };
    auto put = [&](int a, int b, int kind) {
        int x0 = lo[a - e0], x1 = lo[b - e0];
        if (x0 >= x1)
            return;
        seg[3 * ns] = x0;
        seg[3 * ns + 1] = x1;
        seg[3 * ns + 2] = kind;
        ns++;
        r_in += (uint32_t)(x1 - x0);
        r_solid += kind ? (uint32_t)(x1 - x0) : 0;
    };
    auto solid = [&](auto* d, const auto* l, int x0, int x1) {
        if constexpr (std::is_same_v<F, R565>) {
            int a = px.a, a5 = px.o5.a5;
            if (a >= 256)
                flat ? solid565<0, true>(d, l, sx, ox, x0, x1, a, a5) : solid565<0, false>(d, l, sx, ox, x0, x1, a, a5);
            else if (px.q)
                flat ? solid565<1, true>(d, l, sx, ox, x0, x1, a, a5) : solid565<1, false>(d, l, sx, ox, x0, x1, a, a5);
            else
                flat ? solid565<2, true>(d, l, sx, ox, x0, x1, a, a5) : solid565<2, false>(d, l, sx, ox, x0, x1, a, a5);
        }
    };
    auto same = [&](const T* p, const T* q) {
        for (int k = 0; k < ns; k++)
            if (!std::equal(p + seg[3 * k], p + seg[3 * k + 1], q + seg[3 * k]))
                return false;
        return true;
    };
    auto span = [&](T* d, const T* l, const uint8_t* m, int x0, int x1) {
        if constexpr (std::is_same_v<F, R565>) {
            if (px.q)
                span565<true>(d, l, m, flat ? nullptr : sx, ox, layer.w, x0, x1, px, c);
            else
                span565<false>(d, l, m, flat ? nullptr : sx, ox, layer.w, x0, x1, px, c);
        } else if (flat) {
            bool full = px.a >= 256;
            for (int x = x0; x < x1; x++) {
                int s = x + ox, mm = m[s];
                if (mm == 255)
                    d[x] = full ? l[s] : blend_px(d[x], l[s], px.a);
                else if (mm)
                    d[x] = px(d[x], l[s], mm);
            }
        } else {
            for (int x = x0; x < x1; x++) {
                int s = sx[x], mm = m[s];
                if (mm)
                    d[x] = px(d[x], l[s], mm);
            }
        }
    };
    for (int y = ya; y < yb; y++) {
        int j = sy[y];
        const T* l = layer.row(j);
        const uint8_t* m = mask + layer.index(0, j);
        T* d = dst.row(y);
        under(y);
        if (j != last) {
            last = j;
            ns = 0;
            r_in = r_solid = r_skip = 0;
            if (ig) {
                if (!ig->built[(size_t)j]) {
                    ink_groups_row(*ig, j);
                    t.builds++;
                }
                const uint32_t *ink = ig->ink(j), *sol = ig->solid(j);
                int got = 0;
                for (int g = bit_next(ink, g0, g1, true); g < g1;) {
                    int e = bit_next(ink, g, g1, false);
                    got += e - g;
                    for (int k = g; k < e;) {
                        bool s = sol[k >> 5] >> (k & 31) & 1;
                        int n = bit_next(sol, k, e, !s);
                        put(std::max(4 * k, e0), std::min(4 * n, e1), std::is_same_v<F, R565> && s ? 1 : 0);
                        k = n;
                    }
                    g = bit_next(ink, e, g1, true);
                }
                r_skip = (uint32_t)(g1 - g0 - got);
            } else if (scan) {
                nr = ink_groups<T>(nullptr, m, T{}, e0, e1, layer.w, runs);
                if (seen < 8) {
                    for (int k = 0; k < nr; k++)
                        inked += runs[2 * k + 1] - runs[2 * k];
                    if (++seen == 8 && inked * 4 > 3L * 8 * (e1 - e0))
                        scan = false;
                }
                int got = 0;
                for (int k = 0; scan && k < nr; k++) {
                    put(runs[2 * k], runs[2 * k + 1], 0);
                    got += ((runs[2 * k + 1] - 1) >> 2) - (runs[2 * k] >> 2) + 1;
                }
                r_skip = scan ? (uint32_t)(g1 - g0 - got) : 0;
            }
            if (!scan) {
                seg[0] = xa;
                seg[1] = xb;
                seg[2] = 0;
                ns = 1;
                r_in = (uint32_t)(xb - xa);
            }
        }
        bool next = rep && ns && y + 1 < yb && sy[y + 1] == j;
        if (next)
            under(y + 1);
        bool twin = next && same(d, dst.row(y + 1));
        for (int k = 0; k < ns; k++) {
            if constexpr (std::is_same_v<F, R565>) {
                if (seg[3 * k + 2]) {
                    solid(d, l, seg[3 * k], seg[3 * k + 1]);
                    continue;
                }
            }
            span(d, l, m, seg[3 * k], seg[3 * k + 1]);
        }
        t.rows += ig != nullptr;
        t.inked += r_in;
        t.solid += r_solid;
        t.mixed += ig ? r_in - r_solid : 0;
        t.skipped += r_skip;
        if (twin) {
            T* e = dst.row(y + 1);
            for (int k = 0; k < ns; k++)
                std::copy(d + seg[3 * k], d + seg[3 * k + 1], e + seg[3 * k]);
            t.repeat++;
            y++;
        }
    }
    if (fm && fm->tally) {
        MapsTally& o = *fm->tally;
        o.rows += t.rows;
        o.inked += t.inked;
        o.solid += t.solid;
        o.mixed += t.mixed;
        o.skipped += t.skipped;
        o.repeat += t.repeat;
        o.builds += t.builds;
    }
}

template <class F, class L>
void rect_run(const SurfaceT<F, L>& layer, const uint8_t* mask, const SurfaceT<F, L>& dst, const int* sx, const int* sy,
              int xa, int xb, int ya, int yb, uint32_t ground, int a, bool motion, bool keyed = true,
              const MapsForms* fm = nullptr, uint32_t under = 0, int mix = 256)
{
    using T = typename F::T;
    T key = F::pack(ground);
    uint32_t base = fm && fm->based ? fm->base : ground;
    BaseTab tab;
    if constexpr (std::is_same_v<F, R565>)
        if (mask && fm && fm->faint && motion && alpha5(a) == 0)
            return;
    if constexpr (std::is_same_v<L, Rows>) {
        if (mask) {
            masked_rows(layer, mask, dst, sx, sy, xa, xb, ya, yb, MaskedPx<F>(ground, a, motion, base, &tab), fm);
            return;
        }
    }
    auto run = [&](auto px) {
        if constexpr (std::is_same_v<L, Rot>) {
            for (int x = xa; x < xb; x++) {
                size_t col = (size_t)(layer.w - 1 - sx[x]) * layer.stride;
                const T* l = layer.px + col;
                const uint8_t* m = mask ? mask + col : nullptr;
                T* row = dst.mem_row(dst.w - 1 - x);
                for (int y = ya; y < yb; y++)
                    row[y] = px(row[y], l, m, sy[y]);
            }
        } else {
            for (int y = ya; y < yb; y++) {
                size_t at = layer.index(0, sy[y]);
                const T* l = layer.px + at;
                const uint8_t* m = mask ? mask + at : nullptr;
                T* d = dst.row(y);
                if constexpr (std::is_same_v<F, R565>)
                    pair_span(d, xa, xb, [&](int x) { return px(d[x], l, m, sx[x]); });
                else
                    for (int x = xa; x < xb; x++)
                        d[x] = px(d[x], l, m, sx[x]);
            }
        }
    };
    if (!mask && mix < 256) {
        T u = F::pack(under);
        if (keyed)
            run([&](T d, const T* l, const uint8_t*, int i) {
                T v = F::blend(u, l[i], mix);
                return v == key ? d : a >= 256 ? v : F::blend(d, v, a);
            });
        else
            run([&](T d, const T* l, const uint8_t*, int i) {
                T v = F::blend(u, l[i], mix);
                return a >= 256 ? v : F::blend(d, v, a);
            });
    } else if (!mask && !keyed) {
        run([&](T d, const T* l, const uint8_t*, int i) {
            T v = l[i];
            return a >= 256 ? v : F::blend(d, v, a);
        });
    } else if (!mask) {
        run([&](T d, const T* l, const uint8_t*, int i) {
            T v = l[i];
            return v == key ? d : a >= 256 ? v : F::blend(d, v, a);
        });
    } else {
        MaskedPx<F> mp(ground, a, motion, base, &tab);
        run([&](T d, const T* l, const uint8_t* m, int i) {
            int mm = m[i];
            return mm ? mp(d, l[i], mm) : d;
        });
    }
}

template <class F, class L>
void rect_impl(const SurfaceT<F, L>& layer, const uint8_t* mask, Rect s, const SurfaceT<F, L>& dst, Rect c, fx scale,
               fx tx, fx ty, uint32_t ground, int a, bool motion, bool keyed, const MapsForms* fm, uint32_t under,
               int mix)
{
    s = s.intersect(layer.rect());
    c = c.intersect(dst.rect());
    if (s.empty() || c.empty() || a <= 0 || scale <= 0)
        return;
    Taps sx(dst.w), sy(dst.h);
    int xa = 0, ya = 0;
    int xb = rect_taps(sx, c.x0, c.x1, s.x0, s.x1, tx, scale, xa);
    int yb = rect_taps(sy, c.y0, c.y1, s.y0, s.y1, ty, scale, ya);
    if (xa >= xb || ya >= yb)
        return;
    rect_run(layer, mask, dst, sx.p, sy.p, xa, xb, ya, yb, ground, std::min(a, 256), motion, keyed, fm, under,
             std::clamp(mix, 0, 256));
}

template <class F, class L>
void maps_impl(const SurfaceT<F, L>& layer, const uint8_t* mask, Rect s, const SurfaceT<F, L>& dst, Rect c,
               const int* mx, const int* my, uint32_t ground, int a, bool motion, const MapsForms* fm)
{
    s = s.intersect(layer.rect());
    c = c.intersect(dst.rect());
    if (s.empty() || c.empty() || a <= 0)
        return;
    int xa = 0, ya = 0;
    int xb = map_range(mx, c.x0, c.x1, s.x0, s.x1, xa);
    int yb = map_range(my, c.y0, c.y1, s.y0, s.y1, ya);
    if (xa >= xb || ya >= yb)
        return;
    rect_run(layer, mask, dst, mx, my, xa, xb, ya, yb, ground, std::min(a, 256), motion, true, fm);
}

constexpr int kLinFrac = 5, kLinOne = 1 << kLinFrac;

struct LinStep {
    int64_t q = 0, r = 0, dq = 0, dr = 0, s = 1;

    LinStep(int v, fx t, fx scale) : s(scale)
    {
        int64_t n = (((int64_t)v << kFxBits) + kHalf - t) * kLinOne, step = (int64_t)kOne * kLinOne;
        q = floor_div(n, s);
        r = n - q * s;
        dq = step / s;
        dr = step - dq * s;
    }
    void next()
    {
        q += dq;
        r += dr;
        if (r >= s) {
            r -= s;
            q++;
        }
    }
};

int lin_taps(int* tap, int c0, int c1, int s0, int s1, fx t, fx scale, int& lo)
{
    lo = c1;
    int hi = c1;
    int64_t q0 = (int64_t)s0 << kLinFrac, q1 = (int64_t)s1 << kLinFrac;
    LinStep k(c0, t, scale);
    for (int v = c0; v < c1 && k.q < q1; v++, k.next()) {
        if (k.q < q0)
            continue;
        if (lo == c1)
            lo = v;
        hi = v + 1;
        if (!tap)
            continue;
        int64_t p = k.q - kLinOne / 2;
        int i = (int)(p >> kLinFrac);
        int* e = tap + 3 * (v - c0);
        e[0] = std::max(i, s0);
        e[1] = std::min(i + 1, s1 - 1);
        e[2] = (int)(p & (kLinOne - 1));
    }
    return hi;
}

template <class T> struct Lanes;

template <> struct Lanes<uint16_t> {
    using W = uint32_t;
    static constexpr W kMask = 0x07E0F81Fu, kRound = 0x02008010u, kGuard = 0xF81F07E0u;
    static constexpr int kSh[3] = {11, 5, 0}, kTop[3] = {31, 63, 31}, kAt[3] = {11, 21, 0};
    static W spread(uint16_t p) { return spread565(p); }
    static uint16_t fold(W x) { return fold565(x); }
};

template <> struct Lanes<uint32_t> {
    using W = uint64_t;
    static constexpr W kMask = 0x00FF00FF00FFull, kRound = 0x001000100010ull, kGuard = ~0x00FF00FF00FFull;
    static constexpr int kSh[3] = {16, 8, 0}, kTop[3] = {255, 255, 255}, kAt[3] = {32, 16, 0};
    static W spread(uint32_t p) { return wide888(p); }
    static uint32_t fold(W x) { return narrow888(x); }
};

template <class W> W lerp_w(W a, W b, int f, W mask, W half) { return ((a << 5) + (b - a) * (W)f + half) >> 5 & mask; }

template <class W> struct LinBufs;

template <> struct LinBufs<uint32_t> {
    static std::vector<uint32_t>& held(LinearScratch& sc, int b) { return sc.s[b]; }
    static std::vector<uint32_t>& v(LinearScratch& sc) { return sc.v; }
    static std::vector<uint32_t>& q(LinearScratch& sc) { return sc.q; }
};

template <> struct LinBufs<uint64_t> {
    static std::vector<uint64_t>& held(LinearScratch& sc, int b) { return sc.h[b]; }
    static std::vector<uint64_t>& v(LinearScratch& sc) { return sc.v64; }
    static std::vector<uint64_t>& q(LinearScratch& sc) { return sc.q64; }
};

void add_run(std::vector<int>& r, int a, int b)
{
    if (a >= b)
        return;
    if (!r.empty() && r.back() >= a) {
        r.back() = std::max(r.back(), b);
        return;
    }
    r.push_back(a);
    r.push_back(b);
}

void join_runs(const std::vector<int>& a, const std::vector<int>& b, std::vector<int>& out)
{
    out.clear();
    size_t i = 0, j = 0;
    while (i < a.size() || j < b.size()) {
        if (j >= b.size() || (i < a.size() && a[i] <= b[j])) {
            add_run(out, a[i], a[i + 1]);
            i += 2;
        } else {
            add_run(out, b[j], b[j + 1]);
            j += 2;
        }
    }
}

template <class F> typename F::T key_over(typename F::T k, typename F::T c, int a, int a5)
{
    if constexpr (std::is_same_v<F, R565>)
        return a >= 256 ? c : lerp565(k, c, a5);
    else
        return a >= 256 ? c : blend_px(k, c, a);
}

template <class F> typename F::T band_over(typename F::T d, typename F::T c, int m, typename F::T key, int a, int a5)
{
    if constexpr (std::is_same_v<F, R565>)
        return m >= 255 ? lerp565(d, c, a5) : over_ground5q(d, c, m, key, a5);
    else
        return m >= 255 && a >= 256 ? c : over_ground256q(d, c, m, key, a);
}

template <class F>
[[gnu::noinline]] typename F::T band_edge(typename F::T d, typename F::T c, int m, typename F::T key, int a, int a5)
{
    if constexpr (std::is_same_v<F, R565>)
        return over_ground5(d, c, m, key, a5);
    else
        return over_ground256(d, c, m, key, a);
}

template <class F, bool Full>
[[gnu::always_inline]] inline typename F::T band_inline(typename F::T d, typename F::T c, int m, typename F::T key,
                                                        typename Lanes<typename F::T>::W xk, int a, int a5)
{
    if constexpr (std::is_same_v<F, R565>) {
        if (m >= 255)
            return Full ? c : lerp565(d, c, a5);
        uint32_t xd = spread565(d);
        uint32_t xw = ((xk << 5) + (xd - xk) * kC5[m] + 0x02008010u) >> 5 & 0x07E0F81Fu;
        uint32_t xq = xw + spread565(c) - xk;
        if (xq & 0xF81F07E0u)
            return band_edge<F>(d, c, m, key, a, a5);
        return fold565(((xd << 5) + (xq - xd) * (uint32_t)a5 + 0x02008010u) >> 5);
    } else {
        if (m >= 255)
            return Full ? c : blend_px(d, c, a);
        uint64_t xd = wide888(d);
        uint64_t xw = ((xk << 8) + (xd - xk) * kC8[m] + 0x008000800080ull) >> 8 & 0x00FF00FF00FFull;
        uint64_t xq = xw + wide888(c) - xk;
        if (xq & 0xFFFFFF00FF00FF00ull)
            return band_edge<F>(d, c, m, key, a, a5);
        return blend_px(d, narrow888(xq), a);
    }
}

template <class F> typename F::T ground_over(typename F::T g, typename Lanes<typename F::T>::W q, int a, int a5)
{
    using Ln = Lanes<typename F::T>;
    if (a >= 256)
        return Ln::fold(q);
    if constexpr (std::is_same_v<F, R565>) {
        uint32_t xg = spread565(g);
        return fold565(((xg << 5) + (q - xg) * (uint32_t)a5 + Ln::kRound) >> 5);
    } else {
        return blend_px(g, Ln::fold(q), a);
    }
}

#if defined(__aarch64__)
int lin_pass_a(const uint64_t* S0, const uint64_t* S1, const uint8_t* m0, const uint8_t* m1, uint64_t* V, uint16_t* Mv,
               int i, int i1, int fy)
{
    int16x8_t f = vdupq_n_s16((int16_t)fy), r = vdupq_n_s16(16);
    uint16x8_t w0 = vdupq_n_u16((uint16_t)(kLinOne - fy)), w1 = vdupq_n_u16((uint16_t)fy);
    for (; i + 8 <= i1; i += 8) {
        for (int k = 0; k < 8; k += 2) {
            int16x8_t a = vreinterpretq_s16_u16(vld1q_u16((const uint16_t*)(S0 + i + k)));
            int16x8_t b = vreinterpretq_s16_u16(vld1q_u16((const uint16_t*)(S1 + i + k)));
            int16x8_t v = vaddq_s16(vaddq_s16(vshlq_n_s16(a, 5), vmulq_s16(vsubq_s16(b, a), f)), r);
            vst1q_u16((uint16_t*)(V + i + k), vreinterpretq_u16_s16(vshrq_n_s16(v, 5)));
        }
        uint16x8_t k0 = vmovl_u8(vld1_u8(m0 + i)), k1 = vmovl_u8(vld1_u8(m1 + i));
        vst1q_u16(Mv + i, vmlaq_u16(vmulq_u16(k0, w0), k1, w1));
    }
    return i;
}
#endif

template <class F, bool Solid>
[[gnu::noinline]] void lin_a_row(const typename Lanes<typename F::T>::W* S0, const typename Lanes<typename F::T>::W* S1,
                                 const uint8_t* m0, const uint8_t* m1, typename Lanes<typename F::T>::W* V,
                                 uint16_t* Mv, const int* u, size_t nu, int s0, int fy,
                                 typename Lanes<typename F::T>::W kw)
{
    using Ln = Lanes<typename F::T>;
    using W = typename Ln::W;
    for (size_t k = 0; k < nu; k += 2) {
        int i0 = u[k] - s0, i1 = u[k + 1] - s0;
        if (!fy) {
            for (int i = i0; i < i1; i++) {
                V[i] = S0[i];
                Mv[i] = (uint16_t)((m0 ? m0[i] : Solid || S0[i] != kw ? 255 : 0) << 5);
            }
            continue;
        }
        int i = i0;
#if defined(__aarch64__)
        if constexpr (std::is_same_v<F, X888>)
            if (m0)
                i = lin_pass_a(S0, S1, m0, m1, V, Mv, i0, i1, fy);
#endif
        if (m0) {
            for (; i < i1; i++) {
                V[i] = lerp_w(S0[i], S1[i], fy, Ln::kMask, Ln::kRound);
                Mv[i] = (uint16_t)((m0[i] << kLinFrac) + (m1[i] - m0[i]) * fy);
            }
            continue;
        }
        for (; i < i1; i++) {
            W a0 = S0[i], a1 = S1[i];
            V[i] = lerp_w(a0, a1, fy, Ln::kMask, Ln::kRound);
            int k0 = Solid || a0 != kw ? 255 : 0, k1 = Solid || a1 != kw ? 255 : 0;
            Mv[i] = (uint16_t)((k0 << kLinFrac) + (k1 - k0) * fy);
        }
    }
}

template <class F> struct LinRow {
    const uint32_t* tp;
    const uint16_t* Mv;
    const typename Lanes<typename F::T>::W *V, *Q;
    const int *lo, *hi;
    int s0, w, a, a5;
    typename F::T key;
    typename Lanes<typename F::T>::W xk;
};

template <class F, bool Gr, bool Fr, bool Full, bool Inline>
void lin_b_row(const LinRow<F>& r, typename F::T* d, const int* u, size_t nu, typename F::T G)
{
    using T = typename F::T;
    using Ln = Lanes<T>;
    using W = typename Ln::W;
    const uint32_t* tp = r.tp;
    const uint16_t* Mv = r.Mv;
    const W *V = r.V, *Q = r.Q;
    const int *lo = r.lo, *hi = r.hi;
    const int s0 = r.s0, w = r.w, a = Full ? 256 : r.a, a5 = r.a5;
    const T key = r.key;
    const W xk = r.xk;
    int from = 0;
    for (size_t k = 0; k < nu; k += 2) {
        int x = lo[u[k] - s0], x1 = hi[u[k + 1] - s0];
        if (Fr && x > from)
            fill_px(d + from, G, x - from);
        from = std::max(from, std::max(x, x1));
        for (; x < x1; x++) {
            uint32_t t = tp[x];
            int i0 = (int)(t & 0xFFFF), i1 = i0 + (int)(t >> 16 & 1), f = (int)(t >> 24);
            int cov = ((Mv[i0] << kLinFrac) + (Mv[i1] - Mv[i0]) * f + 512) >> 10;
            if (!cov) {
                if (Fr)
                    d[x] = G;
                continue;
            }
            if (Gr) {
                W q0 = Q[i0], q1 = Q[i1];
                if (!((q0 | q1) & Ln::kGuard)) {
                    d[x] = ground_over<F>(G, lerp_w(q0, q1, f, Ln::kMask, Ln::kRound), a, a5);
                    continue;
                }
            }
            T cv = Ln::fold(lerp_w(V[i0], V[i1], f, Ln::kMask, Ln::kRound)), dv = Fr ? G : d[x];
            if constexpr (Inline)
                d[x] = dv == key ? key_over<F>(key, cv, a, a5) : band_inline<F, Full>(dv, cv, cov, key, xk, a, a5);
            else
                d[x] = dv == key ? key_over<F>(key, cv, a, a5) : band_over<F>(dv, cv, cov, key, a, a5);
        }
    }
    if (Fr && from < w)
        fill_px(d + from, G, w - from);
}

template <class F, class L>
void linear_impl(const SurfaceT<F, L>& layer, const uint8_t* mask, Rect s, const SurfaceT<F, L>& dst, Rect c, fx scale,
                 fx tx, fx ty, uint32_t ground, int a, LinearScratch& sc, const InkRowsT<F, L>* ink,
                 const typename F::T* under, const uint8_t* fill, bool keyed)
{
    using T = typename F::T;
    using Ln = Lanes<T>;
    using W = typename Ln::W;
    using Run = typename InkRowsT<F, L>::Run;
    s = s.intersect(layer.rect());
    c = c.intersect(dst.rect());
    if (s.empty() || c.empty() || a <= 0 || scale <= 0)
        return;
    a = std::min(a, 256);
    sc.cols.resize((size_t)(c.x1 - c.x0) * 3);
    sc.rows.resize((size_t)(c.y1 - c.y0) * 3);
    int xa = 0, ya = 0;
    int xb = lin_taps(sc.cols.data(), c.x0, c.x1, s.x0, s.x1, tx, scale, xa);
    int yb = lin_taps(sc.rows.data(), c.y0, c.y1, s.y0, s.y1, ty, scale, ya);
    if (xa >= xb || ya >= yb)
        return;
    int w = xb - xa, s0 = s.x0, s1 = s.x1, span = s1 - s0;
    const int* col = sc.cols.data() + 3 * (xa - c.x0);
    sc.taps.resize((size_t)w);
    uint32_t* tp = sc.taps.data();
    for (int x = 0; x < w; x++) {
        const int* e = col + 3 * x;
        tp[x] = (uint32_t)(e[0] - s0) | (uint32_t)(e[1] - e[0]) << 16 | (uint32_t)e[2] << 24;
    }
    sc.at.resize((size_t)(2 * (span + 1)));
    int *lo = sc.at.data(), *hi = lo + span + 1;
    for (int i = 0, x = 0; i <= span; i++) {
        while (x < w && (int)(tp[x] & 0xFFFF) < i)
            x++;
        lo[i] = x;
    }
    for (int i = 0, x = 0; i <= span; i++) {
        while (x < w && (int)(tp[x] & 0xFFFF) + (int)(tp[x] >> 16 & 1) < i)
            x++;
        hi[i] = x;
    }
    T key = F::pack(ground);
    W kw = Ln::spread(key);
    for (int b = 0; b < 2; b++) {
        LinBufs<W>::held(sc, b).assign((size_t)span, kw);
        sc.runs[b].clear();
    }
    LinBufs<W>::v(sc).resize((size_t)span);
    sc.m[0].resize((size_t)span);
    sc.segs.resize((size_t)(span / 2 + 8));
    W* hs[2] = {LinBufs<W>::held(sc, 0).data(), LinBufs<W>::held(sc, 1).data()};
    W* V = LinBufs<W>::v(sc).data();
    uint16_t* Mv = sc.m[0].data();
    W* Q = nullptr;
    if (under) {
        LinBufs<W>::q(sc).resize((size_t)span);
        Q = LinBufs<W>::q(sc).data();
    }
    bool solid = !keyed && !mask, table = !solid && ink && ink->same(layer, mask, ground), scan = !solid;
    int held[2] = {INT32_MIN, INT32_MIN}, seen = 0;
    long inked = 0;
    auto load = [&](int b, int j) {
        W* S = hs[b];
        std::vector<int>& R = sc.runs[b];
        for (size_t k = 0; k < R.size(); k += 2)
            for (int e = R[k]; e < R[k + 1]; e++)
                S[e - s0] = kw;
        R.clear();
        held[b] = j;
        const T* p = layer.row(j);
        const uint8_t* m = mask ? mask + layer.index(0, j) : nullptr;
        auto put = [&](int e0, int e1) {
            for (int e = e0; e < e1; e++)
                S[e - s0] = (solid || (m ? m[e] != 0 : p[e] != key)) ? Ln::spread(p[e]) : kw;
            add_run(R, std::max(e0 - 1, s0), std::min(e1 + 1, s1));
        };
        const Run* tr = nullptr;
        int tn = 0;
        if (table && ink->row(j, tr, tn)) {
            for (int k = 0; k < tn; k++) {
                int e0 = std::max((int)tr[k].x0, s0), e1 = std::min((int)tr[k].x1, s1);
                if (e0 >= e1)
                    continue;
                if (tr[k].m) {
                    W f = Ln::spread(tr[k].v);
                    for (int e = e0; e < e1; e++)
                        S[e - s0] = f;
                } else {
                    const W* sp = ink->sp.data() + tr[k].at + (e0 - tr[k].x0);
                    std::copy(sp, sp + (e1 - e0), S + (e0 - s0));
                }
                add_run(R, std::max(e0 - 1, s0), std::min(e1 + 1, s1));
            }
            return;
        }
        if (!scan) {
            put(s0, s1);
            return;
        }
        int* g = sc.segs.data();
        int n = ink_groups<T>(p, m, key, s0, s1, layer.w, g);
        for (int k = 0; k < n; k++)
            put(g[2 * k], g[2 * k + 1]);
        if (seen < 8) {
            for (int k = 0; k < n; k++)
                inked += g[2 * k + 1] - g[2 * k];
            if (++seen == 8 && inked * 4 > 3L * 8 * span)
                scan = false;
        }
    };
    int a5 = alpha5(a);
    T dg = key;
    bool dbuilt = false;
    W dt[256];
    const LinRow<F> lr{tp, Mv, V, Q, lo, hi, s0, w, a, a5, key, kw};
    using RowB = void (*)(const LinRow<F>&, T*, const int*, size_t, T);
    static constexpr RowB pass_b[16] = {
        lin_b_row<F, false, false, false, true>,  lin_b_row<F, true, false, false, true>,
        lin_b_row<F, false, true, false, true>,   lin_b_row<F, true, true, false, true>,
        lin_b_row<F, false, false, true, true>,   lin_b_row<F, true, false, true, true>,
        lin_b_row<F, false, true, true, true>,    lin_b_row<F, true, true, true, true>,
        lin_b_row<F, false, false, false, false>, lin_b_row<F, true, false, false, false>,
        lin_b_row<F, false, true, false, false>,  lin_b_row<F, true, true, false, false>,
        lin_b_row<F, false, false, true, false>,  lin_b_row<F, true, false, true, false>,
        lin_b_row<F, false, true, true, false>,   lin_b_row<F, true, true, true, false>};
    const int pick = sc.inline_band ? 0 : 8;
    for (int y = ya; y < yb; y++) {
        const int* e = sc.rows.data() + 3 * (y - c.y0);
        int j0 = e[0], j1 = e[1], fy = j0 == j1 ? 0 : e[2];
        int b0 = held[0] == j0 ? 0 : held[1] == j0 ? 1 : -1;
        if (b0 < 0) {
            b0 = held[0] == j1 ? 1 : 0;
            load(b0, j0);
        }
        int b1 = b0;
        if (fy) {
            b1 = held[0] == j1 ? 0 : held[1] == j1 ? 1 : -1;
            if (b1 < 0) {
                b1 = 1 - b0;
                load(b1, j1);
            }
        }
        const std::vector<int>* U = &sc.runs[b0];
        if (fy) {
            join_runs(sc.runs[b0], sc.runs[b1], sc.join);
            U = &sc.join;
        }
        T G = under ? under[y] : key;
        bool gr = G != key, fr = fill && under && fill[y];
        if (U->empty()) {
            if (fr)
                fill_px(dst.row(y) + xa, G, w);
            continue;
        }
        const W *S0 = hs[b0], *S1 = hs[b1];
        const uint8_t* m0 = mask ? mask + layer.index(0, j0) + s0 : nullptr;
        const uint8_t* m1 = mask ? mask + layer.index(0, j1) + s0 : nullptr;
        size_t nu = U->size();
        const int* u = U->data();
        if (solid)
            lin_a_row<F, true>(S0, S1, m0, m1, V, Mv, u, nu, s0, fy, kw);
        else
            lin_a_row<F, false>(S0, S1, m0, m1, V, Mv, u, nu, s0, fy, kw);
        if (gr) {
            if (!dbuilt || G != dg) {
                for (int mm = 0; mm < 256; mm++) {
                    W x = 0;
                    for (int l = 0; l < 3; l++) {
                        int dl = (int)(G >> Ln::kSh[l] & Ln::kTop[l]) - (int)(key >> Ln::kSh[l] & Ln::kTop[l]);
                        int t = dl * (255 - mm), r = t >= 0 ? (t + 127) / 255 : -((127 - t) / 255);
                        x += (W)(int64_t)r << Ln::kAt[l];
                    }
                    dt[mm] = x;
                }
                dg = G;
                dbuilt = true;
            }
            for (size_t k = 0; k < nu; k += 2)
                for (int i = u[k] - s0; i < u[k + 1] - s0; i++)
                    Q[i] = V[i] + dt[(Mv[i] + 16) >> 5];
        }
        pass_b[pick | (gr ? 1 : 0) | (fr ? 2 : 0) | (a >= 256 ? 4 : 0)](lr, dst.row(y) + xa, u, nu, G);
    }
}

template <class F, class L>
bool fuse_impl(const RowSet<F, L>& under, const RowSet<F, L>& over, const SurfaceT<F, L>& dst, Rect clip,
               const typename F::T* ground, LinearScratch& sc)
{
    using T = typename F::T;
    using Run = typename InkRowsT<F, L>::Run;
    clip = clip.intersect(dst.rect());
    if (clip.empty() || !ground)
        return false;
    const RowSet<F, L>* set[2] = {&under, &over};
    bool live[2] = {false, false}, tab[2] = {false, false};
    int emin[2] = {0, 0}, emax[2] = {0, 0}, qbase[2] = {0, 0}, nq[2] = {0, 0}, ibase[2] = {0, 0}, wide = 8;
    sc.quads.clear();
    sc.at.clear();
    for (int k = 0; k < 2; k++) {
        const RowSet<F, L>& r = *set[k];
        if (r.n <= 0 || r.a <= 0)
            continue;
        if (!r.map_x || !r.map_y || !r.src || !r.mask)
            return false;
        for (int i = 0; i < r.n; i++)
            for (int q = i + 1; q < r.n; q++)
                if (!r.src[i].intersect(r.src[q]).empty())
                    return false;
        for (int x = clip.x0 + 1; x < clip.x1; x++)
            if (r.map_x[x] < r.map_x[x - 1])
                return false;
        live[k] = true;
        tab[k] = r.ink && r.ink->matches(r.s, r.mask, r.key, r.gen);
        emin[k] = r.map_x[clip.x0];
        emax[k] = r.map_x[clip.x1 - 1] + 1;
        wide = std::max(wide, r.s.w / 2 + 8);
        qbase[k] = (int)sc.quads.size() / 6;
        for (int i = 0; i < r.n; i++) {
            Rect s = r.src[i].intersect(r.s.rect());
            if (s.empty())
                continue;
            int x0 = 0, x1 = map_range(r.map_x, clip.x0, clip.x1, s.x0, s.x1, x0);
            if (x0 >= x1)
                continue;
            const int rec[6] = {x0, x1, s.x0, s.x1, s.y0, s.y1};
            size_t at = (size_t)qbase[k] * 6;
            while (at < sc.quads.size() && sc.quads[at] <= x0)
                at += 6;
            sc.quads.insert(sc.quads.begin() + (std::ptrdiff_t)at, rec, rec + 6);
            nq[k]++;
        }
        ibase[k] = (int)sc.at.size();
        for (int e = emin[k], x = clip.x0; e <= emax[k]; e++) {
            while (x < clip.x1 && r.map_x[x] < e)
                x++;
            sc.at.push_back(x);
        }
    }
    sc.cols.resize((size_t)wide);
    auto collect = [&](int k, int y, std::vector<int>& out, bool typed) {
        out.clear();
        if (!live[k])
            return -1;
        const RowSet<F, L>& r = *set[k];
        int j = r.map_y[y], got = -1;
        const int* inv = sc.at.data() + ibase[k];
        for (int q = 0; q < nq[k]; q++) {
            const int* qd = sc.quads.data() + 6 * (qbase[k] + q);
            if (j < qd[4] || j >= qd[5])
                continue;
            got = j;
            int a0 = std::max(qd[2], emin[k]), a1 = std::min(qd[3], emax[k]);
            auto emit = [&](int e0, int e1, int m, T v) {
                e0 = std::max(e0, a0);
                e1 = std::min(e1, a1);
                if (e0 >= e1)
                    return;
                int x0 = std::max(inv[e0 - emin[k]], qd[0]), x1 = std::min(inv[e1 - emin[k]], qd[1]);
                if (x0 >= x1)
                    return;
                out.push_back(x0);
                out.push_back(x1);
                if (typed) {
                    out.push_back(m);
                    out.push_back((int)(uint32_t)v);
                }
            };
            const Run* tr = nullptr;
            int tn = 0;
            if (tab[k] && r.ink->row(j, tr, tn)) {
                for (int i = 0; i < tn; i++)
                    emit(tr[i].x0, tr[i].x1, tr[i].m, tr[i].v);
            } else if (a0 < a1) {
                int* g = sc.cols.data();
                int n = ink_groups<T>(nullptr, r.mask + r.s.index(0, j), T{}, a0, a1, r.s.w, g);
                for (int i = 0; i < n; i++)
                    emit(g[2 * i], g[2 * i + 1], 0, T{});
            }
        }
        return got;
    };
    MaskedPx<F> pu(under.key, std::min(under.a, 256), true), po(over.key, std::min(over.a, 256), true);
    T fg = 0, fv = 0, fr = 0;
    int fm = -1;
    for (int y = clip.y0; y < clip.y1; y++) {
        T g = ground[y];
        T* d = dst.row(y);
        int ju = collect(0, y, sc.join, false), jo = collect(1, y, sc.segs, true);
        const int *U = sc.join.data(), *O = sc.segs.data();
        int nu = (int)sc.join.size() / 2, no = (int)sc.segs.size() / 4, iu = 0, io = 0;
        const T* lu = ju >= 0 ? under.s.row(ju) : nullptr;
        const T* lo = jo >= 0 ? over.s.row(jo) : nullptr;
        const uint8_t* mu = ju >= 0 ? under.mask + under.s.index(0, ju) : nullptr;
        const uint8_t* mo = jo >= 0 ? over.mask + over.s.index(0, jo) : nullptr;
        for (int x = clip.x0; x < clip.x1;) {
            while (iu < nu && U[2 * iu + 1] <= x)
                iu++;
            while (io < no && O[4 * io + 1] <= x)
                io++;
            bool inu = iu < nu && U[2 * iu] <= x, ino = io < no && O[4 * io] <= x;
            int nb = clip.x1;
            if (iu < nu)
                nb = std::min(nb, inu ? U[2 * iu + 1] : U[2 * iu]);
            if (io < no)
                nb = std::min(nb, ino ? O[4 * io + 1] : O[4 * io]);
            int om = ino ? O[4 * io + 2] : 0;
            T ov = ino ? (T)(uint32_t)O[4 * io + 3] : T{};
            if (!inu && !ino) {
                fill_px(d + x, g, nb - x);
            } else if (!inu && om) {
                if (g != fg || ov != fv || om != fm) {
                    fg = g;
                    fv = ov;
                    fm = om;
                    fr = po(g, ov, om);
                }
                fill_px(d + x, fr, nb - x);
            } else {
                for (int i = x; i < nb; i++) {
                    T v = g;
                    if (inu) {
                        int e = under.map_x[i], mm = mu[e];
                        if (mm)
                            v = pu(v, lu[e], mm);
                    }
                    if (ino && om) {
                        v = po(v, ov, om);
                    } else if (ino) {
                        int e = over.map_x[i], mm = mo[e];
                        if (mm)
                            v = po(v, lo[e], mm);
                    }
                    d[i] = v;
                }
            }
            x = nb;
        }
    }
    return true;
}

void tap_runs(const int* at, int i0, int i1, std::vector<int>& out)
{
    for (int i = i0; i < i1;) {
        int e = i + 1;
        while (e < i1 && at[e] == at[e - 1] + 1)
            e++;
        out.insert(out.end(), {i, at[i], e - i});
        i = e;
    }
}

template <class T> void copy_tap_runs(T* d, const T* l, const int* r, size_t n)
{
    for (size_t k = 0; k < n; k += 3)
        copy_px(d + r[k], l + r[k + 1], r[k + 2]);
}

template <class T, class Tn> void tone_tap_runs(T* d, const T* l, const int* r, size_t n, const Tn& tone)
{
    for (size_t k = 0; k < n; k += 3) {
        T* o = d + r[k];
        const T* s = l + r[k + 1];
        for (int i = 0, e = r[k + 2]; i < e; i++)
            o[i] = tone(s[i]);
    }
}

template <class F> void tone_span(typename F::T* d, int n, const ToneT<F>& tone)
{
    int i = 0;
#if defined(__aarch64__)
    if constexpr (std::is_same_v<F, X888>) {
        if (tone.gain >= 0 && tone.gain <= 256) {
            const uint8x16_t keep = vreinterpretq_u8_u32(vdupq_n_u32(0xFF000000u)),
                             up = vdupq_n_u8((uint8_t)std::clamp(tone.lift, 0, 255)),
                             down = vdupq_n_u8((uint8_t)std::clamp(-tone.lift, 0, 255));
            const uint8x16_t g = vdupq_n_u8((uint8_t)std::min(tone.gain, 255));
            if (tone.gain < 256)
                for (; i + 4 <= n; i += 4) {
                    uint8x16_t v = vld1q_u8(reinterpret_cast<const uint8_t*>(d + i));
                    uint8x16_t x = vrshrn_high_n_u16(vrshrn_n_u16(vmull_u8(vget_low_u8(v), vget_low_u8(g)), 8),
                                                     vmull_high_u8(v, g), 8);
                    vst1q_u8(reinterpret_cast<uint8_t*>(d + i), vbslq_u8(keep, v, vqsubq_u8(vqaddq_u8(x, up), down)));
                }
            else
                for (; i + 4 <= n; i += 4) {
                    uint8x16_t v = vld1q_u8(reinterpret_cast<const uint8_t*>(d + i));
                    vst1q_u8(reinterpret_cast<uint8_t*>(d + i), vbslq_u8(keep, v, vqsubq_u8(vqaddq_u8(v, up), down)));
                }
            for (; i < n; i++)
                d[i] = tone(d[i]);
            return;
        }
        const uint8_t* c = tone.c;
        const uint8x16x4_t t0 = {{vld1q_u8(c), vld1q_u8(c + 16), vld1q_u8(c + 32), vld1q_u8(c + 48)}},
                           t1 = {{vld1q_u8(c + 64), vld1q_u8(c + 80), vld1q_u8(c + 96), vld1q_u8(c + 112)}},
                           t2 = {{vld1q_u8(c + 128), vld1q_u8(c + 144), vld1q_u8(c + 160), vld1q_u8(c + 176)}},
                           t3 = {{vld1q_u8(c + 192), vld1q_u8(c + 208), vld1q_u8(c + 224), vld1q_u8(c + 240)}};
        const uint8x16_t step = vdupq_n_u8(64), keep = vreinterpretq_u8_u32(vdupq_n_u32(0xFF000000u));
        for (; i + 4 <= n; i += 4) {
            uint8x16_t v = vld1q_u8(reinterpret_cast<const uint8_t*>(d + i)), w = vsubq_u8(v, step);
            uint8x16_t r = vorrq_u8(vqtbl4q_u8(t0, v), vqtbl4q_u8(t1, w));
            w = vsubq_u8(w, step);
            r = vorrq_u8(r, vqtbl4q_u8(t2, w));
            w = vsubq_u8(w, step);
            r = vorrq_u8(r, vqtbl4q_u8(t3, w));
            vst1q_u8(reinterpret_cast<uint8_t*>(d + i), vbslq_u8(keep, v, r));
        }
    }
#endif
    for (; i < n; i++)
        d[i] = tone(d[i]);
}

constexpr uint8_t kDither4[4][4] = {{8, 136, 40, 168}, {200, 72, 232, 104}, {56, 184, 24, 152}, {248, 120, 216, 88}};

void dither_row(uint8_t* th, int x0, int y)
{
    for (int i = 0; i < 4; i++)
        th[i] = kDither4[y & 3][(x0 + i) & 3];
}

template <class F> struct CoverPx {
    using T = typename F::T;
    T v;
    int a;
    bool motion, dither;

    static int cover(const T* l, const uint8_t* m, int i) { return m ? (int)m[i] : (int)(F::unpack(l[i]) >> 8 & 0xFF); }
    bool dithers() const { return std::is_same_v<F, R565> && motion && dither; }
    int16_t weight(int cov) const
    {
        if (!cov)
            return -1;
        int aa = (cov + 1) * a >> 8;
        if constexpr (std::is_same_v<F, R565>)
            return (int16_t)(!motion ? aa : dither ? 32 * aa : alpha5(aa));
        else
            return (int16_t)aa;
    }
    T put(T d, int k) const
    {
        if constexpr (std::is_same_v<F, R565>)
            return motion ? lerp565(d, v, k) : blend565(d, v, k);
        else
            return F::blend(d, v, k);
    }
};

template <class F, bool Run = false>
void cover_span(typename F::T* d, const typename F::T* l, const uint8_t* m, const int* sx, int x0, int x1,
                int16_t* tab, bool hold, bool fresh, const CoverPx<F>& px, const uint8_t* th = nullptr)
{
    if constexpr (std::is_same_v<F, X888>) {
        if (!hold) {
            int16_t k[64];
            for (int x = x0; x < x1; x += 64) {
                int e = std::min(x1, x + 64);
                for (int i = x; i < e; i++)
                    k[i - x] = px.weight(px.cover(l, m, sx[i]));
                if constexpr (Run)
                    kern::cover_run_span(d + x, k, px.v, e - x);
                else
                    kern::cover_tab_span(d + x, k, px.v, e - x);
            }
            return;
        }
    }
    if (!hold && th) {
        for (int x = x0; x < x1; x++)
            if (int k = px.weight(px.cover(l, m, sx[x])); k >= 0)
                d[x] = px.put(d[x], (k + th[x & 3]) >> 8);
        return;
    }
    if (!hold) {
        for (int x = x0; x < x1; x++)
            if (int k = px.weight(px.cover(l, m, sx[x])); k >= 0)
                d[x] = px.put(d[x], k);
        return;
    }
    if (fresh && m)
        for (int x = x0; x < x1; x++)
            tab[x] = px.weight(m[sx[x]]);
    else if (fresh)
        for (int x = x0; x < x1; x++)
            tab[x] = px.weight(px.cover(l, nullptr, sx[x]));
    if (th) {
        for (int x = x0; x < x1; x++)
            if (int k = tab[x]; k >= 0)
                d[x] = px.put(d[x], (k + th[x & 3]) >> 8);
        return;
    }
    if constexpr (std::is_same_v<F, X888>) {
        if constexpr (Run)
            kern::cover_run_span(d + x0, tab + x0, px.v, x1 - x0);
        else
            kern::cover_tab_span(d + x0, tab + x0, px.v, x1 - x0);
        return;
    }
    for (int x = x0; x < x1; x++)
        if (int k = tab[x]; k >= 0)
            d[x] = px.put(d[x], k);
}

template <class F, class L>
void toward_impl(const SurfaceT<F, L>& layer, Rect s, const SurfaceT<F, L>& dst, Rect c, fx scale, fx tx, fx ty,
                 uint32_t toward, int a, const ToneT<F>* tone)
{
    using T = typename F::T;
    s = s.intersect(layer.rect());
    c = c.intersect(dst.rect());
    if (s.empty() || c.empty() || scale <= 0)
        return;
    a = std::clamp(a, 0, 256);
    Taps sx(dst.w), sy(dst.h);
    int xa = 0, ya = 0;
    int xb = rect_taps(sx, c.x0, c.x1, s.x0, s.x1, tx, scale, xa);
    int yb = rect_taps(sy, c.y0, c.y1, s.y0, s.y1, ty, scale, ya);
    if (xa >= xb || ya >= yb)
        return;
    T g = F::pack(toward);
    auto run = [&](auto px) {
        if constexpr (std::is_same_v<L, Rot>) {
            for (int x = xa; x < xb; x++) {
                const T* l = layer.px + (size_t)(layer.w - 1 - sx[x]) * layer.stride;
                T* row = dst.mem_row(dst.w - 1 - x);
                for (int y = ya; y < yb; y++)
                    row[y] = px(l[sy[y]]);
            }
        } else {
            for (int y = ya; y < yb; y++) {
                const T* l = layer.row(sy[y]);
                T* d = dst.row(y);
                if constexpr (std::is_same_v<F, R565>)
                    pair_span(d, xa, xb, [&](int x) { return px(l[sx[x]]); });
                else
                    for (int x = xa; x < xb; x++)
                        d[x] = px(l[sx[x]]);
            }
        }
    };
    auto tn = [tone](T v) { return tone ? (*tone)(v) : v; };
    if (a >= 256 && tone) {
        run([&](T v) { return (*tone)(v); });
    } else if (a >= 256) {
        thread_local std::vector<int> runs;
        runs.clear();
        if constexpr (std::is_same_v<L, Rot>) {
            tap_runs(&sy[0], ya, yb, runs);
            for (int x = xa; x < xb; x++)
                copy_tap_runs(dst.mem_row(dst.w - 1 - x), layer.px + (size_t)(layer.w - 1 - sx[x]) * layer.stride,
                              runs.data(), runs.size());
        } else {
            tap_runs(&sx[0], xa, xb, runs);
            for (int y = ya; y < yb; y++)
                copy_tap_runs(dst.row(y), layer.row(sy[y]), runs.data(), runs.size());
        }
    } else if (a <= 0) {
        run([&](T) { return g; });
    } else if constexpr (std::is_same_v<F, R565>) {
        int k5 = alpha5(a);
        run([&](T v) { return lerp565(g, tn(v), k5); });
    } else {
        run([&](T v) { return F::blend(g, tn(v), a); });
    }
}

template <class F, class L>
void cover_impl(const SurfaceT<F, L>& layer, const uint8_t* mask, Rect s, const SurfaceT<F, L>& dst, Rect c, fx scale,
                fx tx, fx ty, uint32_t color, int a, bool motion, bool dither)
{
    using T = typename F::T;
    s = s.intersect(layer.rect());
    c = c.intersect(dst.rect());
    if (s.empty() || c.empty() || a <= 0 || scale <= 0)
        return;
    a = std::min(a, 256);
    Taps sx(dst.w), sy(dst.h);
    int xa = 0, ya = 0;
    int xb = rect_taps(sx, c.x0, c.x1, s.x0, s.x1, tx, scale, xa);
    int yb = rect_taps(sy, c.y0, c.y1, s.y0, s.y1, ty, scale, ya);
    if (xa >= xb || ya >= yb)
        return;
    CoverPx<F> px{F::pack(color), a, motion, dither && std::is_same_v<L, Rows>};
    thread_local std::vector<int16_t> tab;
    if constexpr (std::is_same_v<L, Rot>) {
        tab.resize((size_t)(yb - ya));
        int last = -1;
        for (int x = xa; x < xb; x++) {
            size_t col = (size_t)(layer.w - 1 - sx[x]) * layer.stride;
            if (sx[x] != last) {
                last = sx[x];
                const T* l = mask ? nullptr : layer.px + col;
                const uint8_t* m = mask ? mask + col : nullptr;
                for (int y = ya; y < yb; y++)
                    tab[(size_t)(y - ya)] = px.weight(px.cover(l, m, sy[y]));
            }
            T* row = dst.mem_row(dst.w - 1 - x);
            for (int y = ya; y < yb; y++)
                if (int k = tab[(size_t)(y - ya)]; k >= 0)
                    row[y] = px.put(row[y], k);
        }
    } else {
        tab.resize((size_t)(xb - xa));
        uint8_t th[4];
        int e0 = sx[xa], e1 = sx[xb - 1] + 1, f0 = e0, f1 = e0, lo[kMaxDim + 1];
        bool scan = std::is_same_v<F, X888> && mask && e1 - e0 <= kMaxDim;
        if (scan)
            for (int e = e0, x = xa; e <= e1; e++) {
                while (x < xb && sx[x] < e)
                    x++;
                lo[e - e0] = x - xa;
            }
        for (int y = ya; y < yb; y++) {
            size_t at = layer.index(0, sy[y]);
            bool fresh = y == ya || sy[y] != sy[y - 1];
            if (scan) {
                if (fresh)
                    ink_span(mask + at, e0, e1, f0, f1);
                int x0 = lo[f0 - e0], x1 = lo[f1 - e0];
#if !defined(__aarch64__)
                if (fresh && (y + 1 >= yb || sy[y + 1] != sy[y])) {
                    T* d = dst.row(y) + xa;
                    const uint8_t* m = mask + at;
                    const int* t = &sx[xa];
                    for (int x = x0; x < x1; x++)
                        if (int k = m[t[x]])
                            d[x] = px.put(d[x], px.weight(k));
                    continue;
                }
#endif
                if (x0 < x1)
                    cover_span(dst.row(y) + xa, nullptr, mask + at, &sx[xa], x0, x1, tab.data(), true, fresh, px);
                continue;
            }
            if (px.dithers())
                dither_row(th, xa, y);
            cover_span(dst.row(y) + xa, mask ? nullptr : layer.px + at, mask ? mask + at : nullptr, &sx[xa], 0,
                       xb - xa, tab.data(), true, fresh, px, px.dithers() ? th : nullptr);
        }
    }
}

struct PremulTops {
    uint8_t c5[256], c6[256];
};

constexpr PremulTops make_tops()
{
    PremulTops t{};
    for (int al = 0; al < 256; al++) {
        t.c5[al] = (uint8_t)((al * 31 + 127) / 255);
        t.c6[al] = (uint8_t)((al * 63 + 127) / 255);
    }
    return t;
}

inline constexpr PremulTops kTops = make_tops();

uint32_t spread16(uint16_t p) { return (uint32_t)(p & 0xF800) << 5 | (p & 31); }

uint16_t mix565(uint16_t u, uint16_t o, int a)
{
    uint32_t ia = 256 - (uint32_t)a;
    uint32_t rb = (spread16(o) * (uint32_t)a + spread16(u) * ia + 0x00800080) >> 8;
    uint32_t g = ((uint32_t)(o >> 5 & 63) * (uint32_t)a + (uint32_t)(u >> 5 & 63) * ia + 128) >> 8;
    return (uint16_t)((rb >> 5 & 0xF800) | g << 5 | (rb & 31));
}

uint16_t premul565(uint16_t d, uint16_t v, int al, uint32_t ik, uint32_t a)
{
    uint32_t t5 = kTops.c5[al], t6 = kTops.c6[al];
    uint32_t vr = std::min<uint32_t>(v >> 11, t5), vg = std::min<uint32_t>(v >> 5 & 63, t6),
             vb = std::min<uint32_t>(v & 31, t5);
    uint32_t rb = (spread16(d) * ik + (vr << 16 | vb) * a + 0x00800080) >> 8 & 0x003F003F;
    uint32_t g = std::min<uint32_t>(((uint32_t)(d >> 5 & 63) * ik + vg * a + 128) >> 8, 63);
    uint32_t ov = rb & 0x00200020;
    rb = (rb | (ov - (ov >> 5))) & 0x001F001F;
    return (uint16_t)((rb >> 5 & 0xF800) | g << 5 | (rb & 31));
}

[[gnu::noinline]] uint16_t mix_premul_edge(uint16_t u, uint16_t o, uint16_t v, int m, int mix_a, uint32_t ik, int a)
{
    return premul565(mix565(u, o, mix_a), v, m, ik, (uint32_t)a);
}

uint16_t mpm_full(uint16_t u, uint16_t o, uint16_t v, uint32_t wu, uint32_t wo, uint32_t wv)
{
    return fold565((spread565(u) * wu + spread565(o) * wo + spread565(v) * wv + 0x02008010) >> 5 & 0x07E0F81F);
}

void mix_premul_motion(const SurfaceT<R565, Rows>& under, const SurfaceT<R565, Rows>& over, int mix_a,
                       const SurfaceT<R565, Rows>& layer, const uint8_t* alpha, const SurfaceT<R565, Rows>& dst,
                       const int* src_x, int x0, int x1, int64_t inv, int cy, int a, const uint32_t* ik)
{
    int mk = alpha5(mix_a), v5 = a >= 256 ? 32 : alpha5(a), o5 = (mix_a * (256 - a) + 1024) >> 11,
        u5 = 32 - v5 - o5;
    if (u5 < 0) {
        o5 += u5;
        u5 = 0;
    }
    uint32_t wu = (uint32_t)u5, wo = (uint32_t)o5, wv = (uint32_t)v5;
    for (int y = 0; y < dst.h; y++) {
        const uint16_t* u = under.row(y);
        const uint16_t* o = over.row(y);
        uint16_t* d = dst.row(y);
        int sy = unscale(y, cy, inv);
        bool on = sy >= 0 && sy < layer.h;
        int l0 = on ? x0 : dst.w, l1 = on ? x1 : dst.w;
        for (int x = 0; x < l0; x++)
            d[x] = lerp565(u[x], o[x], mk);
        for (int x = l1; x < dst.w; x++)
            d[x] = lerp565(u[x], o[x], mk);
        if (!on)
            continue;
        const uint16_t* l = layer.row(sy);
        const uint8_t* m = alpha + layer.index(0, sy);
        int e0 = std::min(x0 + (int)((uintptr_t)(d + x0) >> 1 & 1), x1), e1 = e0 + ((x1 - e0) & ~1);
        auto single = [&](int x) {
            int sc = src_x[x], mm = m[sc];
            d[x] = !mm         ? lerp565(u[x], o[x], mk)
                   : mm >= 255 ? mpm_full(u[x], o[x], l[sc], wu, wo, wv)
                               : mix_premul_edge(u[x], o[x], l[sc], mm, mix_a, ik[mm], a);
        };
        for (int x = x0; x < e0; x++)
            single(x);
        for (int x = e0; x < e1; x += 2) {
            int c0 = src_x[x], c1 = src_x[x + 1], m0 = m[c0], m1 = m[c1];
            uint32_t q0, q1;
            if ((m0 & m1) == 255) {
                q0 = mpm_full(u[x], o[x], l[c0], wu, wo, wv);
                q1 = mpm_full(u[x + 1], o[x + 1], l[c1], wu, wo, wv);
            } else if ((m0 | m1) == 0) {
                q0 = lerp565(u[x], o[x], mk);
                q1 = lerp565(u[x + 1], o[x + 1], mk);
            } else {
                q0 = !m0         ? lerp565(u[x], o[x], mk)
                     : m0 >= 255 ? mpm_full(u[x], o[x], l[c0], wu, wo, wv)
                                 : mix_premul_edge(u[x], o[x], l[c0], m0, mix_a, ik[m0], a);
                q1 = !m1         ? lerp565(u[x + 1], o[x + 1], mk)
                     : m1 >= 255 ? mpm_full(u[x + 1], o[x + 1], l[c1], wu, wo, wv)
                                 : mix_premul_edge(u[x + 1], o[x + 1], l[c1], m1, mix_a, ik[m1], a);
            }
            *(PixPair*)(d + x) = q0 | q1 << 16;
        }
        for (int x = e1; x < x1; x++)
            single(x);
    }
}

template <int Mode> uint16_t pm_mix(uint16_t u, uint16_t o, int k)
{
    if constexpr (Mode == 0)
        return u;
    else if constexpr (Mode == 1)
        return o;
    else if constexpr (Mode == 2)
        return lerp565(u, o, k);
    else
        return mix565(u, o, k);
}

template <int Mode>
void premul565(const SurfaceT<R565, Rows>* under, const SurfaceT<R565, Rows>* over, int k,
               const SurfaceT<R565, Rows>& layer, const uint8_t* alpha, const SurfaceT<R565, Rows>& dst,
               const int* src_x, int x0, int x1, int64_t inv, int cy, bool premul_on, int a, const uint32_t* ik)
{
    for (int y = 0; y < dst.h; y++) {
        uint16_t* d = dst.row(y);
        int sy = premul_on ? unscale(y, cy, inv) : -1;
        bool on = sy >= 0 && sy < layer.h;
        const uint16_t* u = nullptr;
        const uint16_t* o = nullptr;
        if constexpr (Mode != 4) {
            u = under->row(y);
            o = over->row(y);
            int l0 = on ? x0 : dst.w, l1 = on ? x1 : dst.w;
            for (int x = 0; x < l0; x++)
                d[x] = pm_mix<Mode>(u[x], o[x], k);
            for (int x = l1; x < dst.w; x++)
                d[x] = pm_mix<Mode>(u[x], o[x], k);
        }
        if (!on)
            continue;
        const uint16_t* s = layer.row(sy);
        const uint8_t* al = alpha + layer.index(0, sy);
        for (int x = x0; x < x1; x++) {
            uint16_t p;
            if constexpr (Mode == 4)
                p = d[x];
            else
                p = pm_mix<Mode>(u[x], o[x], k);
            int sc = src_x[x], m = al[sc];
            if (m >= 255)
                d[x] = mix565(p, s[sc], a);
            else
                d[x] = m ? premul565(p, s[sc], m, ik[m], (uint32_t)a) : p;
        }
    }
}

[[gnu::noinline]] void premul565_one(const SurfaceT<R565, Rows>& layer, const uint8_t* alpha,
                                     const SurfaceT<R565, Rows>& dst, int a, const uint32_t* ik)
{
    const uint32_t ua = (uint32_t)a, kb = (31u * (256u - ua) + 128u) * 0x10001u;
    const uint32_t kg = (63u * (256u - ua) + 128u) * 0x10001u;
    auto pair = [&](uint32_t d, uint32_t v) {
        uint32_t xb = (d & 0x001F001Fu) ^ 0x001F001Fu, xg = (d >> 5 & 0x003F003Fu) ^ 0x003F003Fu;
        uint32_t xr = (d >> 11 & 0x001F001Fu) ^ 0x001F001Fu;
        uint32_t b = (((v & 0x001F001Fu) + xb) * ua + kb) >> 8 & 0x00FF00FFu;
        uint32_t g = (((v >> 5 & 0x003F003Fu) + xg) * ua + kg) >> 8 & 0x00FF00FFu;
        uint32_t r = (((v >> 11 & 0x001F001Fu) + xr) * ua + kb) >> 8 & 0x00FF00FFu;
        return (b - xb) | (g - xg) << 5 | (r - xr) << 11;
    };
    int w = std::min(dst.w, layer.w), h = std::min(dst.h, layer.h);
    for (int y = 0; y < h; y++) {
        uint16_t* d = dst.row(y);
        const uint16_t* s = layer.row(y);
        const uint8_t* al = alpha + layer.index(0, y);
        int x = 0;
        while (x < w) {
            if (!((uintptr_t)(al + x) & 3) && x + 4 <= w && !*(const PixPair*)(al + x)) {
                x += 4;
                continue;
            }
            int m = al[x];
            if (m >= 255 && x + 1 < w && al[x + 1] >= 255 && !(((uintptr_t)(d + x) | (uintptr_t)(s + x)) & 3)) {
                *(PixPair*)(d + x) = pair(*(const PixPair*)(d + x), *(const PixPair*)(s + x));
                x += 2;
                continue;
            }
            if (m >= 255)
                d[x] = mix565(d[x], s[x], a);
            else if (m)
                d[x] = premul565(d[x], s[x], m, ik[m], ua);
            x++;
        }
    }
}

template <class F, class L>
void premul_impl(const SurfaceT<F, L>* under, const SurfaceT<F, L>* over, int mix_a, const SurfaceT<F, L>& layer,
                 const uint8_t* alpha, const SurfaceT<F, L>& dst, fx scale, int cx, int cy, int a, bool motion)
{
    using T = typename F::T;
    a = std::clamp(a, 0, 256);
    bool premul_on = a > 0 && scale > 0;
    int64_t inv = premul_on ? ((int64_t)kOne << kFxBits) / scale : kOne;
    Taps src_x(dst.w);
    int x0 = dst.w, x1 = dst.w;
    for (int x = 0; x < dst.w; x++) {
        int sx = unscale(x, cx, inv);
        src_x[x] = sx >= 0 && sx < layer.w ? sx : -1;
        if (src_x[x] >= 0) {
            x0 = std::min(x0, x);
            x1 = x + 1;
        }
    }
    uint32_t ik[256];
    for (int al = 0; al < 256; al++)
        ik[al] = 256 - (uint32_t)((al + 1) * a >> 8);
    if constexpr (std::is_same_v<F, R565>) {
        if (motion && under && mix_a > 0 && mix_a < 256 && premul_on) {
            mix_premul_motion(*under, *over, mix_a, layer, alpha, dst, src_x.p, x0, x1, inv, cy, a, ik);
            return;
        }
        if (!under && premul_on && inv == kOne)
            premul565_one(layer, alpha, dst, a, ik);
        else if (!under)
            premul565<4>(under, over, 0, layer, alpha, dst, src_x.p, x0, x1, inv, cy, premul_on, a, ik);
        else if (mix_a <= 0)
            premul565<0>(under, over, 0, layer, alpha, dst, src_x.p, x0, x1, inv, cy, premul_on, a, ik);
        else if (mix_a >= 256)
            premul565<1>(under, over, 0, layer, alpha, dst, src_x.p, x0, x1, inv, cy, premul_on, a, ik);
        else if (motion)
            premul565<2>(under, over, alpha5(mix_a), layer, alpha, dst, src_x.p, x0, x1, inv, cy, premul_on, a, ik);
        else
            premul565<3>(under, over, mix_a, layer, alpha, dst, src_x.p, x0, x1, inv, cy, premul_on, a, ik);
    } else {
        auto run = [&](auto mx) {
            for (int y = 0; y < dst.h; y++) {
                T* row = dst.row(y);
                const T* u = under ? under->row(y) : nullptr;
                const T* o = under ? over->row(y) : nullptr;
                int sy = premul_on ? unscale(y, cy, inv) : -1;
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
                const T* s = layer.row(sy);
                const uint8_t* al = alpha + layer.index(0, sy);
                for (int x = x0; x < x1; x++) {
                    T p = u ? mx(u[x], o[x]) : row[x];
                    int sc = src_x[x], m = al[sc];
                    row[x] = m ? premul888(p, s[sc], m, a) : p;
                }
            }
        };
        if (mix_a <= 0)
            run([](T u, T) { return u; });
        else if (mix_a >= 256)
            run([](T, T o) { return o; });
        else
            run([mix_a](T u, T o) { return F::blend(u, o, mix_a); });
    }
}

[[gnu::noinline]] uint16_t scrim_edge(uint16_t p, uint16_t l, int m, uint16_t v, uint16_t key, int sa, int la)
{
    auto lane = [&](int sh, int top) {
        int c = (p >> sh & top) * (256 - sa) + (v >> sh & top) * sa;
        int q = std::clamp((l >> sh & top) * 256 + signed_div255((c - (key >> sh & top) * 256) * (255 - m)), 0,
                           top * 256);
        return (uint16_t)(((c * (256 - la) + q * la + 32768) >> 16) << sh);
    };
    return (uint16_t)(lane(11, 31) | lane(5, 63) | lane(0, 31));
}

uint16_t x10_full(uint16_t p, uint16_t l, uint32_t ws, uint32_t wv, uint32_t crb, uint32_t cg)
{
    uint32_t rb = (spread16(p) * ws + spread16(l) * wv + crb) >> 10 & 0x001F001F;
    uint32_t gg = ((uint32_t)(p >> 5 & 63) * ws + (uint32_t)(l >> 5 & 63) * wv + cg) >> 10;
    return (uint16_t)((rb >> 5 & 0xF800) | gg << 5 | (rb & 31));
}

[[gnu::noinline]] uint16_t x10_edge(uint16_t p, uint16_t l, int m, uint16_t v, int sa, uint32_t g, int a)
{
    return over_ground(blend565(p, v, sa), l, m, g, a);
}

template <int Mode>
void scrim_scaled_x10(const SurfaceT<R565, Rows>& page, const SurfaceT<R565, Rows>& layer, const uint8_t* mask,
                      const SurfaceT<R565, Rows>& dst, const int* src_x, int x0, int x1, int64_t inv, int cy,
                      uint16_t v, uint32_t g, int sa, int la, int a, int sk)
{
    uint32_t ws = (uint32_t)(((256 - sa) * (256 - la) + 32) >> 6), wv = (uint32_t)la * 4, wc = 1024 - ws - wv;
    uint32_t crb = spread16(v) * wc + 0x02000200, cg = (uint32_t)(v >> 5 & 63) * wc + 512;
    for (int y = 0; y < dst.h; y++) {
        const uint16_t* s = page.row(y);
        uint16_t* d = dst.row(y);
        int sy = unscale(y, cy, inv);
        bool on = sy >= 0 && sy < layer.h;
        int u0 = on ? x0 : dst.w, u1 = on ? x1 : dst.w;
        if constexpr (Mode == 2) {
            fill_px(d, v, u0);
            fill_px(d + u1, v, dst.w - u1);
        } else if constexpr (Mode == 0) {
            if (s != d) {
                copy_px(d, s, u0);
                copy_px(d + u1, s + u1, dst.w - u1);
            }
        } else {
            for (int x = 0; x < u0; x++)
                d[x] = lerp565(s[x], v, sk);
            for (int x = u1; x < dst.w; x++)
                d[x] = lerp565(s[x], v, sk);
        }
        if (!on)
            continue;
        const uint16_t* l = layer.row(sy);
        const uint8_t* m = mask + layer.index(0, sy);
        for (int x = x0; x < x1; x++) {
            int sc = src_x[x], mm = m[sc];
            uint16_t p = Mode == 2 ? v : s[x];
            if (!mm) {
                if constexpr (Mode == 1)
                    d[x] = lerp565(p, v, sk);
                else
                    d[x] = p;
            } else {
                d[x] = mm >= 255 ? x10_full(p, l[sc], ws, wv, crb, cg) : x10_edge(p, l[sc], mm, v, sa, g, a);
            }
        }
    }
}

void scrim_scaled_p5(const SurfaceT<R565, Rows>& page, const SurfaceT<R565, Rows>& layer, const uint8_t* mask,
                     const SurfaceT<R565, Rows>& dst, const int* src_x, int x0, int x1, int64_t inv, int cy, uint16_t v,
                     uint16_t key, int sa, int la, int sk, uint32_t ws, uint32_t wv, uint32_t k5)
{
    for (int y = 0; y < dst.h; y++) {
        const uint16_t* s = page.row(y);
        uint16_t* d = dst.row(y);
        int sy = unscale(y, cy, inv);
        if (sy < 0 || sy >= layer.h) {
            for (int x = 0; x < dst.w; x++)
                d[x] = lerp565(s[x], v, sk);
            continue;
        }
        const uint16_t* l = layer.row(sy);
        const uint8_t* m = mask + layer.index(0, sy);
        for (int x = 0; x < x0; x++)
            d[x] = lerp565(s[x], v, sk);
        int e0 = x1, e1 = x1;
        if ((((uintptr_t)s ^ (uintptr_t)d) & 2) == 0) {
            e0 = std::min(x0 + (int)((uintptr_t)(d + x0) >> 1 & 1), x1);
            e1 = e0 + ((x1 - e0) & ~1);
        }
        for (int x = x0; x < e0; x++) {
            int sc = src_x[x], mm = m[sc];
            uint16_t p = s[x];
            d[x] = !mm         ? lerp565(p, v, sk)
                   : mm >= 255 ? fold565((spread565(p) * ws + spread565(l[sc]) * wv + k5) >> 5 & 0x07E0F81F)
                               : scrim_edge(p, l[sc], mm, v, key, sa, la);
        }
        for (int x = e0; x < e1; x += 2) {
            uint32_t pp = *(const PixPair*)(s + x);
            int c0 = src_x[x], c1 = src_x[x + 1], m0 = m[c0], m1 = m[c1];
            uint16_t p0 = (uint16_t)pp, p1 = (uint16_t)(pp >> 16);
            uint32_t o0, o1;
            if ((m0 & m1) == 255) {
                o0 = fold565((spread565(p0) * ws + spread565(l[c0]) * wv + k5) >> 5 & 0x07E0F81F);
                o1 = fold565((spread565(p1) * ws + spread565(l[c1]) * wv + k5) >> 5 & 0x07E0F81F);
            } else {
                o0 = !m0         ? lerp565(p0, v, sk)
                     : m0 >= 255 ? fold565((spread565(p0) * ws + spread565(l[c0]) * wv + k5) >> 5 & 0x07E0F81F)
                                 : scrim_edge(p0, l[c0], m0, v, key, sa, la);
                o1 = !m1         ? lerp565(p1, v, sk)
                     : m1 >= 255 ? fold565((spread565(p1) * ws + spread565(l[c1]) * wv + k5) >> 5 & 0x07E0F81F)
                                 : scrim_edge(p1, l[c1], m1, v, key, sa, la);
            }
            *(PixPair*)(d + x) = o0 | o1 << 16;
        }
        for (int x = e1; x < x1; x++) {
            int sc = src_x[x], mm = m[sc];
            uint16_t p = s[x];
            d[x] = !mm         ? lerp565(p, v, sk)
                   : mm >= 255 ? fold565((spread565(p) * ws + spread565(l[sc]) * wv + k5) >> 5 & 0x07E0F81F)
                               : scrim_edge(p, l[sc], mm, v, key, sa, la);
        }
        for (int x = x1; x < dst.w; x++)
            d[x] = lerp565(s[x], v, sk);
    }
}

template <class F, class L>
void scrim_scaled_impl(const SurfaceT<F, L>& page, const SurfaceT<F, L>& layer, const uint8_t* mask,
                       const SurfaceT<F, L>& dst, uint32_t color, int scrim_a, fx scale, int cx, int cy,
                       uint32_t ground, int a, bool motion)
{
    uint16_t v = pack565(color), key = pack565(ground);
    uint32_t g = unpack565(key);
    int sa = std::clamp(scrim_a, 0, 256);
    bool on = a > 0 && scale > 0;
    int64_t inv = on ? ((int64_t)kOne << kFxBits) / scale : kOne;
    Taps src_x(dst.w);
    int x0 = dst.w, x1 = dst.w;
    if (on) {
        for (int x = 0; x < dst.w; x++) {
            int sx = unscale(x, cx, inv);
            src_x[x] = sx >= 0 && sx < layer.w ? sx : -1;
            if (src_x[x] >= 0) {
                x0 = std::min(x0, x);
                x1 = x + 1;
            }
        }
    }
    auto run = [&](auto sp, auto edge, auto full) {
        auto plain = [&](const uint16_t* s, uint16_t* d, int from, int to) {
            int x = from;
            if ((((uintptr_t)s ^ (uintptr_t)d) & 2) != 0) {
                for (; x < to; x++)
                    d[x] = sp(s[x]);
                return;
            }
            if ((uintptr_t)(d + x) & 2 && x < to) {
                d[x] = sp(s[x]);
                x++;
            }
            for (; x + 1 < to; x += 2) {
                uint32_t pp = *(const PixPair*)(s + x);
                *(PixPair*)(d + x) = (uint32_t)sp((uint16_t)pp) | (uint32_t)sp((uint16_t)(pp >> 16)) << 16;
            }
            if (x < to)
                d[x] = sp(s[x]);
        };
        for (int y = 0; y < dst.h; y++) {
            const uint16_t* s = page.row(y);
            uint16_t* d = dst.row(y);
            int sy = on ? unscale(y, cy, inv) : -1;
            if (sy < 0 || sy >= layer.h) {
                plain(s, d, 0, dst.w);
                continue;
            }
            const uint16_t* l = layer.row(sy);
            const uint8_t* m = mask + layer.index(0, sy);
            auto one = [&](uint16_t p, int x) {
                int sc = src_x[x], mm = m[sc];
                return !mm ? sp(p) : mm >= 255 ? full(p, l[sc]) : edge(p, l[sc], mm);
            };
            plain(s, d, 0, x0);
            for (int x = x0; x < x1; x++)
                d[x] = one(s[x], x);
            plain(s, d, x1, dst.w);
        }
    };
    if (!motion) {
        auto edge = [&](uint16_t p, uint16_t l, int m) { return over_ground(blend565(p, v, sa), l, m, g, a); };
        run([&](uint16_t p) { return blend565(p, v, sa); }, edge,
            [&](uint16_t p, uint16_t l) { return edge(p, l, 255); });
        return;
    }
    int sk = alpha5(sa), la = std::clamp(a, 0, 256);
    if (la >= 256 || sa == 0 || sa == 256) {
        if (sa >= 256)
            scrim_scaled_x10<2>(page, layer, mask, dst, src_x.p, x0, x1, inv, cy, v, g, sa, la, a, sk);
        else if (sa <= 0)
            scrim_scaled_x10<0>(page, layer, mask, dst, src_x.p, x0, x1, inv, cy, v, g, sa, la, a, sk);
        else
            scrim_scaled_x10<1>(page, layer, mask, dst, src_x.p, x0, x1, inv, cy, v, g, sa, la, a, sk);
        return;
    }
    int s5 = ((256 - sa) * (256 - la) + 1024) >> 11, v5 = (la * 32 + 128) >> 8, c5 = 32 - s5 - v5;
    if (c5 < 0) {
        s5 += c5;
        c5 = 0;
    }
    scrim_scaled_p5(page, layer, mask, dst, src_x.p, x0, x1, inv, cy, v, key, sa, la, sk, (uint32_t)s5, (uint32_t)v5,
                    spread565(v) * (uint32_t)c5 + 0x02008010);
}

template <bool Motion> uint16_t shifted_px(uint16_t d, uint16_t s, int k)
{
    if constexpr (Motion)
        return lerp565(d, s, k);
    else
        return blend565(d, s, k);
}

template <class F, class L>
const typename F::T* shift_row(const SurfaceT<F, L>& page, const PageShift<F, L>& sh, int y,
                               std::vector<typename F::T>& fill)
{
    int y1 = std::min(sh.y1, page.h);
    if (!sh.ground || sh.dy <= 0 || y < sh.y0 || y >= y1)
        return page.row(y);
    if (y + sh.dy < y1)
        return page.row(y + sh.dy);
    fill.assign((size_t)page.w, sh.ground->at(0, y));
    return fill.data();
}

template <bool Motion>
void scrim_shifted565(const SurfaceT<R565, Rows>& page, const SurfaceT<R565, Rows>& layer,
                      const SurfaceT<R565, Rows>& dst, uint16_t v, int sa, int la, Rect q, int y0, int y1, int dy,
                      const PageShift<R565, Rows>& sh)
{
    std::vector<uint16_t> fill;
    for (int y = 0; y < dst.h; y++) {
        const uint16_t* s = shift_row(page, sh, y, fill);
        uint16_t* d = dst.row(y);
        int x0 = y >= y0 && y < y1 ? q.x0 : dst.w, x1 = x0 < dst.w ? q.x1 : dst.w;
        for (int x = 0; x < x0; x++)
            d[x] = shifted_px<Motion>(s[x], v, sa);
        if (x0 < dst.w) {
            const uint16_t* l = layer.row(y - dy);
            for (int x = x0; x < x1; x++)
                d[x] = shifted_px<Motion>(shifted_px<Motion>(s[x], v, sa), l[x], la);
            for (int x = x1; x < dst.w; x++)
                d[x] = shifted_px<Motion>(s[x], v, sa);
        }
    }
}

template <int Mode> uint16_t mixs_px(uint16_t p, uint16_t v, int k)
{
    if constexpr (Mode == 0)
        return v;
    else if constexpr (Mode == 1)
        return lerp565(p, v, k);
    else
        return mix565(p, v, k);
}

template <int Mode>
void mix_scaled565(const SurfaceT<R565, Rows>& page, const SurfaceT<R565, Rows>& q, const SurfaceT<R565, Rows>& dst,
                   int k, bool on, const int* src_x, int x0, int x1, int64_t inv, int cy)
{
    for (int y = 0; y < dst.h; y++) {
        const uint16_t* s = page.row(y);
        uint16_t* d = dst.row(y);
        int sy = on ? unscale(y, cy, inv) : -1;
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
        int x = x0;
        if (x < x1 && (uintptr_t)(d + x) & 2) {
            d[x] = mixs_px<Mode>(s[x], l[src_x[x]], k);
            x++;
        }
        for (; x + 1 < x1; x += 2) {
            uint32_t lo = mixs_px<Mode>(s[x], l[src_x[x]], k);
            uint32_t hi = mixs_px<Mode>(s[x + 1], l[src_x[x + 1]], k);
            *(PixPair*)(d + x) = lo | hi << 16;
        }
        if (x < x1)
            d[x] = mixs_px<Mode>(s[x], l[src_x[x]], k);
    }
}

[[gnu::noinline]] void scrim_lanes(const SurfaceT<R565, Rows>& page, const SurfaceT<R565, Rows>& dst, Rect q, uint16_t v,
                                   int a)
{
    Blend565 b(v, a);
    int n = q.x1 - q.x0;
    for (int y = q.y0; y < q.y1; y++)
        b.span(dst.row(y) + q.x0, page.row(y) + q.x0, n);
}

[[gnu::noinline]] void scrim_motion(const SurfaceT<R565, Rows>& page, const SurfaceT<R565, Rows>& dst, Rect q,
                                    uint16_t v, int k)
{
    int n = q.x1 - q.x0;
    for (int y = q.y0; y < q.y1; y++) {
        const uint16_t* s = page.row(y) + q.x0;
        pair_span(dst.row(y) + q.x0, 0, n, [&](int x) { return lerp565(s[x], v, k); });
    }
}

template <class F, class L>
void scrim_rect(const SurfaceT<F, L>& page, const SurfaceT<F, L>& dst, Rect p, uint32_t color, int a, bool motion)
{
    if constexpr (std::is_same_v<L, Rot>) {
        Rect m = dst.mem_rect(p);
        int n = m.x1 - m.x0;
        for (int r = m.y0; r < m.y1; r++) {
            const uint32_t* s = page.mem_row(r) + m.x0;
            uint32_t* d = dst.mem_row(r) + m.x0;
            if (a <= 0) {
                if (s != d)
                    copy_px(d, s, n);
                continue;
            }
            if (a >= 256) {
                fill_px(d, color, n);
                continue;
            }
            for (int j = 0; j < n; j++)
                d[j] = blend_px(s[j], color, a);
        }
    } else {
        using T = typename F::T;
        Rect q = p.intersect(dst.rect());
        if (q.empty())
            return;
        T v = F::pack(color);
        int n = q.x1 - q.x0;
        if constexpr (std::is_same_v<F, R565> && std::is_same_v<L, Rows>) {
            if (a > 0 && a < 256) {
                if (motion)
                    scrim_motion(page, dst, q, v, alpha5(a));
                else
                    scrim_lanes(page, dst, q, v, a);
                return;
            }
        }
        for (int y = q.y0; y < q.y1; y++) {
            const T* s = page.row(y);
            T* d = dst.row(y);
            if (a <= 0) {
                if (s != d)
                    kern::copy_lines(d + q.x0, s + q.x0, n);
            } else if (a >= 256) {
                kern::fill_lines(d + q.x0, v, n);
            } else if constexpr (std::is_same_v<F, X888>) {
                kern::scrim_span(d + q.x0, s + q.x0, v, a, n);
            } else {
                for (int x = q.x0; x < q.x1; x++)
                    d[x] = F::blend(s[x], v, a);
            }
        }
    }
}

}

template <class F, class L>
void scrim(const SurfaceT<F, L>& page, const SurfaceT<F, L>& dst, uint32_t color, int a, bool motion)
{
    scrim(page, dst, dst.rect(), color, a, motion);
}

template <class F, class L>
void scrim(const SurfaceT<F, L>& page, const SurfaceT<F, L>& dst, Rect p, uint32_t color, int a, bool motion)
{
    prof::Scope ps(prof::Scrim);
    scrim_rect(page, dst, p, color, a, motion);
}

template <class F, class L>
void blend_shifted(const SurfaceT<F, L>& layer, const SurfaceT<F, L>& dst, Rect p, int dy, int a, bool motion)
{
    prof::Scope ps(prof::BlendShifted);
    if (a <= 0)
        return;
    if constexpr (std::is_same_v<L, Rot>) {
        Rect m = dst.mem_rect(p);
        int j0 = std::max(m.x0 + dy, 0), j1 = std::min(m.x1 + dy, dst.h);
        for (int r = m.y0; r < m.y1; r++) {
            const uint32_t* s = layer.mem_row(r);
            uint32_t* d = dst.mem_row(r);
            if (a >= 256) {
                if (j1 > j0)
                    copy_px(d + j0, s + j0 - dy, j1 - j0);
                continue;
            }
            for (int j = j0; j < j1; j++)
                d[j] = blend_px(d[j], s[j - dy], a);
        }
    } else {
        using T = typename F::T;
        Rect q = p.intersect(dst.rect());
        if (q.empty())
            return;
        int y0 = std::max(q.y0 + dy, 0), y1 = std::min(q.y1 + dy, dst.h), n = q.x1 - q.x0, k = alpha5(a);
        for (int y = y0; y < y1; y++) {
            const T* s = layer.row(y - dy) + q.x0;
            T* d = dst.row(y) + q.x0;
            if (a >= 256)
                copy_px(d, s, n);
            else if constexpr (std::is_same_v<F, R565>) {
                if (motion)
                    for (int i = 0; i < n; i++)
                        d[i] = lerp565(d[i], s[i], k);
                else
                    for (int i = 0; i < n; i++)
                        d[i] = blend565(d[i], s[i], a);
            } else
                for (int i = 0; i < n; i++)
                    d[i] = F::blend(d[i], s[i], a);
        }
    }
}

namespace {

void scrim_row(const uint32_t* s, uint32_t* d, int j0, int j1, uint32_t color, int a)
{
    if (j1 <= j0)
        return;
    if (a <= 0) {
        if (s != d)
            copy_px(d + j0, s + j0, j1 - j0);
    } else if (a >= 256) {
        fill_px(d + j0, color, j1 - j0);
    } else {
        for (int j = j0; j < j1; j++)
            d[j] = blend_px(s[j], color, a);
    }
}

inline uint32_t scrim_px(uint32_t s, uint32_t color, int a) { return a <= 0 ? s : a >= 256 ? color : blend_px(s, color, a); }

}

template <class F, class L>
void scrim_shifted_rows(const SurfaceT<F, L>& page, const SurfaceT<F, L>& layer, const SurfaceT<F, L>& dst,
                        uint32_t color, int scrim_a, Rect p, int dy, int a, int r0, int r1,
                        const PageShift<F, L>& shift)
{
    if constexpr (std::is_same_v<L, Rot>) {
        prof::Scope ps(prof::ScrimShifted);
        Rect m = dst.mem_rect(p);
        int j0 = std::max(m.x0 + dy, 0), j1 = std::min(m.x1 + dy, dst.h);
        r0 = std::max(r0, 0);
        r1 = std::min(r1, dst.w);
        std::vector<uint32_t> tmp(shift.ground && shift.dy > 0 ? (size_t)dst.h : 0);
        for (int r = r0; r < r1; r++) {
            const uint32_t* s = page.mem_row(r);
            if (!tmp.empty()) {
                std::copy(s, s + dst.h, tmp.begin());
                int y1 = std::min(shift.y1, dst.h);
                for (int j = std::max(shift.y0, 0); j < y1; j++)
                    tmp[(size_t)j] = j + shift.dy < y1 ? s[j + shift.dy] : shift.ground->at(0, j);
                s = tmp.data();
            }
            uint32_t* d = dst.mem_row(r);
            if (a <= 0 || r < m.y0 || r >= m.y1 || j1 <= j0) {
                scrim_row(s, d, 0, dst.h, color, scrim_a);
                continue;
            }
            const uint32_t* l = layer.mem_row(r);
            scrim_row(s, d, 0, j0, color, scrim_a);
            if (a >= 256)
                copy_px(d + j0, l + j0 - dy, j1 - j0);
            else
                for (int j = j0; j < j1; j++)
                    d[j] = blend_px(scrim_px(s[j], color, scrim_a), l[j - dy], a);
            scrim_row(s, d, j1, dst.h, color, scrim_a);
        }
    } else {
        scrim_shifted(page, layer, dst, color, scrim_a, p, dy, a, false, shift);
    }
}

template <class F, class L>
void scrim_coverage_rows(const SurfaceT<F, L>& page, const SurfaceT<F, L>& layer, const SurfaceT<F, L>& dst,
                         uint32_t scrim_color, int scrim_a, Rect p, fx scale, int cx, int cy, uint32_t color, int a,
                         int r0, int r1)
{
    if constexpr (std::is_same_v<L, Rot>) {
        prof::Scope pc(prof::Coverage);
        r0 = std::max(r0, 0);
        r1 = std::min(r1, dst.w);
        p = p.intersect(layer.rect());
        bool on = !p.empty() && a > 0 && scale > 0;
        auto fwd = [&](int v, int c) { return c + (int)(((int64_t)(v - c) * scale) >> kFxBits); };
        Rect d{};
        int64_t inv = 0;
        Taps src_col(dst.h);
        if (on) {
            d = Rect{fwd(p.x0, cx) - 1, fwd(p.y0, cy) - 1, fwd(p.x1, cx) + 2, fwd(p.y1, cy) + 2}.intersect(dst.rect());
            inv = ((int64_t)kOne << kFxBits) / scale;
            for (int y = d.y0; y < d.y1; y++) {
                int sy = cy + (int)(((int64_t)(y - cy) * inv + kHalf) >> kFxBits);
                src_col[y] = sy >= p.y0 && sy < p.y1 ? sy : -1;
            }
        }
        for (int r = r0; r < r1; r++) {
            const uint32_t* s = page.mem_row(r);
            uint32_t* row = dst.mem_row(r);
            int x = dst.w - 1 - r;
            const uint32_t* l = nullptr;
            if (on && x >= d.x0 && x < d.x1) {
                int sx = cx + (int)(((int64_t)(x - cx) * inv + kHalf) >> kFxBits);
                if (sx >= p.x0 && sx < p.x1)
                    l = layer.mem_row(layer.w - 1 - sx);
            }
            if (!l || d.y1 <= d.y0) {
                scrim_row(s, row, 0, dst.h, scrim_color, scrim_a);
                continue;
            }
            scrim_row(s, row, 0, d.y0, scrim_color, scrim_a);
            for (int y = d.y0; y < d.y1; y++) {
                uint32_t v = scrim_px(s[y], scrim_color, scrim_a);
                int sc = src_col[y];
                int cov = sc >= 0 ? l[sc] >> 8 & 0xFF : 0;
                row[y] = cov ? blend_px(v, color, (cov + 1) * a >> 8) : v;
            }
            scrim_row(s, row, d.y1, dst.h, scrim_color, scrim_a);
        }
    } else {
        scrim(page, dst, scrim_color, scrim_a);
        coverage_scaled(layer, nullptr, dst, p, scale, cx, cy, color, a);
    }
}

template <class F, class L>
void scrim_shifted(const SurfaceT<F, L>& page, const SurfaceT<F, L>& layer, const SurfaceT<F, L>& dst, uint32_t color,
                   int scrim_a, Rect p, int dy, int a, bool motion, const PageShift<F, L>& shift)
{
    if constexpr (std::is_same_v<L, Rot>) {
        scrim_shifted_rows(page, layer, dst, color, scrim_a, p, dy, a, 0, dst.w, shift);
    } else if constexpr (!std::is_same_v<F, R565>) {
        prof::Scope ps(prof::ScrimShifted);
        if (shift.ground && shift.dy > 0) {
            using T = typename F::T;
            T v = F::pack(color);
            std::vector<T> fill;
            for (int y = 0; y < dst.h; y++) {
                const T* s = shift_row(page, shift, y, fill);
                T* d = dst.row(y);
                for (int x = 0; x < dst.w; x++)
                    d[x] = scrim_a <= 0 ? s[x] : scrim_a >= 256 ? v : F::blend(s[x], v, scrim_a);
            }
        } else {
            scrim(page, dst, color, scrim_a);
        }
        blend_shifted(layer, dst, p, dy, a);
    } else {
        prof::Scope ps(prof::ScrimShifted);
        uint16_t v = pack565(color);
        int sa = std::clamp(scrim_a, 0, 256), la = std::clamp(a, 0, 256);
        if (motion) {
            sa = alpha5(sa);
            la = alpha5(la);
        }
        Rect q = p.intersect(dst.rect());
        int y0 = q.empty() || a <= 0 ? 0 : std::max(q.y0 + dy, 0);
        int y1 = q.empty() || a <= 0 ? 0 : std::min(q.y1 + dy, dst.h);
        if (motion)
            scrim_shifted565<true>(page, layer, dst, v, sa, la, q, y0, y1, dy, shift);
        else
            scrim_shifted565<false>(page, layer, dst, v, sa, la, q, y0, y1, dy, shift);
    }
}

template <class F, class L>
void coverage_scaled(const SurfaceT<F, L>& layer, const SurfaceT<F, L>& dst, Rect p, fx scale, int cx, int cy,
                     uint32_t color, int a, bool motion)
{
    prof::Scope ps(prof::Coverage);
    coverage_impl(layer, nullptr, dst, p, scale, cx, cy, color, a, motion);
}

template <class F, class L>
void coverage_scaled(const SurfaceT<F, L>& layer, const uint8_t* mask, const SurfaceT<F, L>& dst, Rect p, fx scale,
                     int cx, int cy, uint32_t color, int a, bool motion)
{
    prof::Scope ps(prof::Coverage);
    coverage_impl(layer, mask, dst, p, scale, cx, cy, color, a, motion);
}

bool homography_fx(const double* inv, HomographyFx& out)
{
    double s = 0;
    for (int x : {0, kPortraitW})
        for (int y : {0, kPortraitH})
            s = std::max(s, std::fabs(inv[6] * x + inv[7] * y + inv[8]));
    if (!(s > 0))
        return false;
    for (int i = 0; i < 9; i++) {
        double v = inv[i] / s * (double)(1 << 30);
        if (!(std::fabs(v) < 1e17))
            return false;
        out.m[i] = std::llround(v);
    }
    return true;
}

namespace {

void homography_at(int64_t U, int64_t V, int64_t W, int& u, int& v)
{
    constexpr int64_t kFar = (int64_t)1 << 30;
    if (W <= 0) {
        u = v = (int)-kFar;
        return;
    }
    u = (int)std::clamp(U * 65536 / W, -kFar, kFar);
    v = (int)std::clamp(V * 65536 / W, -kFar, kFar);
}

Rect homography_bounds(const double* h, Rect r)
{
    double x0 = 1e18, y0 = 1e18, x1 = -1e18, y1 = -1e18;
    for (int px : {r.x0, r.x1})
        for (int py : {r.y0, r.y1}) {
            double w = h[6] * px + h[7] * py + h[8];
            if (!(w > 0))
                return kScreen;
            double u = (h[0] * px + h[1] * py + h[2]) / w, v = (h[3] * px + h[4] * py + h[5]) / w;
            x0 = std::min(x0, u);
            y0 = std::min(y0, v);
            x1 = std::max(x1, u);
            y1 = std::max(y1, v);
        }
    auto clamp = [](double v) { return std::clamp(v, -1e6, 1e6); };
    return Rect{(int)std::floor(clamp(x0)), (int)std::floor(clamp(y0)), (int)std::ceil(clamp(x1)),
                (int)std::ceil(clamp(y1))}
        .grow(1);
}

}

namespace {

constexpr int64_t kSpanFit = (int64_t)1 << 26;

void span_lerp(int* out, int a, int b, int k, int shift)
{
    int64_t d = (int64_t)b - a;
    if (d > -kSpanFit && d < kSpanFit) {
        int step = (int)d, acc = 0;
        for (int j = 0; j < k; j++, acc += step)
            out[j] = a + (acc >> shift);
        return;
    }
    for (int j = 0; j < k; j++)
        out[j] = a + (int)((d * j) >> shift);
}

bool span_bends(int64_t dw, int64_t w0, int64_t w1, int ua, int va, int ub, int vb)
{
    int64_t w = std::min(w0, w1), s = dw < 0 ? -dw : dw;
    int64_t du = (int64_t)ub - ua, dv = (int64_t)vb - va;
    int64_t d = std::max(du < 0 ? -du : du, dv < 0 ? -dv : dv);
    if (s == 0 || w <= 0 || d >= ((int64_t)1 << 24) || s >= ((int64_t)1 << 34))
        return true;
    return 16 * s * d > kHomBend * w;
}

template <class Piece> int hom_pieces(const HomographyFx& h, int y, int x0, int n, Piece&& piece)
{
    const int64_t* m = h.m;
    int64_t yy = 2 * (int64_t)y + 1, xx = 2 * (int64_t)x0 + 1;
    int64_t U = m[0] * xx + m[1] * yy + 2 * m[2], V = m[3] * xx + m[4] * yy + 2 * m[5],
            W = m[6] * xx + m[7] * yy + 2 * m[8];
    int ua, va, splits = 0;
    homography_at(U, V, W, ua, va);
    constexpr int kHalfSpan = kHomSpan / 2;
    for (int i = 0; i < n; i += kHomSpan) {
        int64_t U2 = U + m[0] * 2 * kHomSpan, V2 = V + m[3] * 2 * kHomSpan, W2 = W + m[6] * 2 * kHomSpan;
        int ub, vb;
        homography_at(U2, V2, W2, ub, vb);
        int k = std::min(kHomSpan, n - i);
        if (span_bends(m[6], W, W2, ua, va, ub, vb)) {
            int um, vm, k0 = std::min(kHalfSpan, k);
            homography_at(U + m[0] * kHomSpan, V + m[3] * kHomSpan, W + m[6] * kHomSpan, um, vm);
            piece(i, k0, ua, va, um, vm, kHomShift - 1);
            piece(i + k0, k - k0, um, vm, ub, vb, kHomShift - 1);
            splits++;
        } else {
            piece(i, k, ua, va, ub, vb, kHomShift);
        }
        U = U2;
        V = V2;
        W = W2;
        ua = ub;
        va = vb;
    }
    return splits;
}

}

int homography_span(const HomographyFx& h, int y, int x0, int n, int* u, int* v)
{
    return hom_pieces(h, y, x0, n, [&](int i, int k, int ua, int va, int ub, int vb, int shift) {
        span_lerp(u + i, ua, ub, k, shift);
        span_lerp(v + i, va, vb, k, shift);
    });
}

namespace {

template <bool Green, class F, class L>
void homography_impl(const SurfaceT<F, L>& layer, const uint8_t* mask, const SurfaceT<F, L>& dst, Rect p,
                     const HomographyFx& hf, Rect b, uint32_t color, int a, bool nearest, bool motion)
{
    using T = typename F::T;
    auto green = [](T v) -> uint32_t { return F::unpack(v) >> 8 & 0xFF; };
    auto at = [&](int x, int y) -> uint32_t {
        if constexpr (Green)
            return green(layer.row(y)[x]);
        else
            return mask[layer.index(x, y)];
    };
    auto tap = [&](int x, int y) -> uint32_t {
        if (x < p.x0 || x >= p.x1 || y < p.y0 || y >= p.y1)
            return 0;
        return at(x, y);
    };
    size_t rs = layer.index(0, 1) - layer.index(0, 0);
    auto quad = [&](int si, int sj, uint32_t* q) {
        if constexpr (Green) {
            const T* r0 = layer.row(sj) + si;
            const T* r1 = layer.row(sj + 1) + si;
            q[0] = green(r0[0]);
            q[1] = green(r0[1]);
            q[2] = green(r1[0]);
            q[3] = green(r1[1]);
        } else {
            const uint8_t* m0 = mask + layer.index(si, sj);
            q[0] = m0[0];
            q[1] = m0[1];
            q[2] = m0[rs];
            q[3] = m0[rs + 1];
        }
    };
    auto mix = [](const uint32_t* q, int uu, int vv) -> int {
        uint32_t fu = ((uint32_t)(uu & 0xFFFF) + 8) >> 4, fv = ((uint32_t)(vv & 0xFFFF) + 8) >> 4;
        uint32_t top = (q[0] << 12) + (q[1] - q[0]) * fu, bot = (q[2] << 12) + (q[3] - q[2]) * fu;
        return (int)(((top << 12) + (bot - top) * fv + (1u << 23)) >> 24);
    };
    T c = F::pack(color);
    int ka[256];
    for (int m = 0; m < 256; m++) {
        int aa = (m + 1) * a >> 8;
        ka[m] = std::is_same_v<F, R565> && motion ? alpha5(aa) : aa;
    }
    auto put = [&](T& d, int cov) {
        if constexpr (std::is_same_v<F, R565>)
            d = motion ? lerp565(d, c, ka[cov]) : blend565(d, c, ka[cov]);
        else
            d = F::blend(d, c, ka[cov]);
    };
    auto near_in = [&](T& d, int u, int v) {
        if (int cov = (int)at(u >> 16, v >> 16))
            put(d, cov);
    };
    auto near_edge = [&](T& d, int u, int v) {
        if (int cov = (int)tap(u >> 16, v >> 16))
            put(d, cov);
    };
    auto near_fits = [&](int u0, int u1, int v0, int v1) {
        return u0 >> 16 >= p.x0 && u1 >> 16 < p.x1 && v0 >> 16 >= p.y0 && v1 >> 16 < p.y1;
    };
    auto lin_in = [&](T& d, int u, int v) {
        int uu = u - 32768, vv = v - 32768;
        uint32_t q[4];
        quad(uu >> 16, vv >> 16, q);
        if (!(q[0] | q[1] | q[2] | q[3]))
            return;
        if (int cov = mix(q, uu, vv))
            put(d, cov);
    };
    auto lin_edge = [&](T& d, int u, int v) {
        int uu = u - 32768, vv = v - 32768, si = uu >> 16, sj = vv >> 16;
        if (si < p.x0 - 1 || si >= p.x1 || sj < p.y0 - 1 || sj >= p.y1)
            return;
        uint32_t q[4];
        if (si >= p.x0 && si + 1 < p.x1 && sj >= p.y0 && sj + 1 < p.y1) {
            quad(si, sj, q);
        } else {
            q[0] = tap(si, sj);
            q[1] = tap(si + 1, sj);
            q[2] = tap(si, sj + 1);
            q[3] = tap(si + 1, sj + 1);
        }
        if (!(q[0] | q[1] | q[2] | q[3]))
            return;
        if (int cov = mix(q, uu, vv))
            put(d, cov);
    };
    auto lin_fits = [&](int u0, int u1, int v0, int v1) {
        return (u0 - 32768) >> 16 >= p.x0 && ((u1 - 32768) >> 16) + 1 < p.x1 && (v0 - 32768) >> 16 >= p.y0 &&
               ((v1 - 32768) >> 16) + 1 < p.y1;
    };
    int ax = b.x0 & ~(kHomSpan - 1), n = b.x1 - ax, lo = b.x0 - ax;
    auto hom_row = [&](int y, auto&& in, auto&& edge, auto&& fits) {
        T* row = dst.row(y) + ax;
        hom_pieces(hf, y, ax, n, [&](int i, int k, int ua, int va, int ub, int vb, int s) {
            int j = std::max(0, lo - i);
            if (j >= k)
                return;
            T* d = row + i;
            int64_t du = (int64_t)ub - ua, dv = (int64_t)vb - va;
            if (du <= -kSpanFit || du >= kSpanFit || dv <= -kSpanFit || dv >= kSpanFit) {
                for (; j < k; j++)
                    edge(d[j], ua + (int)((du * j) >> s), va + (int)((dv * j) >> s));
                return;
            }
            int su = (int)du, sv = (int)dv, au = su * j, av = sv * j;
            if (fits(std::min(ua, ub), std::max(ua, ub), std::min(va, vb), std::max(va, vb))) {
                for (; j < k; j++, au += su, av += sv)
                    in(d[j], ua + (au >> s), va + (av >> s));
            } else {
                for (; j < k; j++, au += su, av += sv)
                    edge(d[j], ua + (au >> s), va + (av >> s));
            }
        });
    };
    for (int y = b.y0; y < b.y1; y++) {
        if (nearest)
            hom_row(y, near_in, near_edge, near_fits);
        else
            hom_row(y, lin_in, lin_edge, lin_fits);
    }
}

}

template <class F, class L>
void coverage_homography(const SurfaceT<F, L>& layer, const uint8_t* mask, const SurfaceT<F, L>& dst, Rect p,
                         const double* h, uint32_t color, int a, bool nearest, bool motion)
{
    coverage_homography(layer, mask, dst, p, dst.rect(), h, color, a, nearest, motion);
}

template <class F, class L>
void coverage_homography(const SurfaceT<F, L>& layer, const uint8_t* mask, const SurfaceT<F, L>& dst, Rect p,
                         Rect clip, const double* h, uint32_t color, int a, bool nearest, bool motion)
{
    static_assert(!std::is_same_v<L, Rot>);
    prof::Scope ps(prof::Coverage);
    p = p.intersect(layer.rect());
    if (p.empty() || a <= 0)
        return;
    double inv[9];
    HomographyFx hf;
    if (!mat3_invert(h, inv) || !homography_fx(inv, hf))
        return;
    Rect b = homography_bounds(h, nearest ? p : p.grow(1)).intersect(clip).intersect(dst.rect());
    if (b.empty())
        return;
    if (mask)
        homography_impl<false>(layer, mask, dst, p, hf, b, color, a, nearest, motion);
    else
        homography_impl<true>(layer, mask, dst, p, hf, b, color, a, nearest, motion);
}

namespace {

template <class F> typename F::T mix_px(typename F::T d, typename F::T s, int a)
{
    if constexpr (std::is_same_v<F, R565>)
        return lerp565(d, s, alpha5(a));
    else
        return F::blend(d, s, a);
}

template <class F, class Tap, class Post>
void hom_span_row(const HomographyFx& hf, Rect at, int y, int ax, int x0, int n, typename F::T* row, bool nearest,
                  int a, int* us, int* vs, Tap tap, Post post)
{
    homography_span(hf, y, ax, n, us, vs);
    auto put = [&](int i, typename F::T v) { row[i] = a >= 256 ? post(v) : mix_px<F>(row[i], post(v), a); };
    for (int i = x0 - ax; i < n; i++) {
        int pu = us[i] >> 16, pv = vs[i] >> 16;
        if (pu < at.x0 || pu >= at.x1 || pv < at.y0 || pv >= at.y1)
            continue;
        if (nearest || at.x1 - at.x0 < 2 || at.y1 - at.y0 < 2) {
            put(i, F::pack(tap(pu, pv)));
            continue;
        }
        int uu = us[i] - 32768, vv = vs[i] - 32768;
        int si = std::clamp(uu >> 16, at.x0, at.x1 - 2), sj = std::clamp(vv >> 16, at.y0, at.y1 - 2);
        uint32_t fu = uu >> 16 < at.x0 ? 0 : uu >> 16 >= at.x1 - 1 ? 4096 : ((uint32_t)(uu & 0xFFFF) + 8) >> 4;
        uint32_t fv = vv >> 16 < at.y0 ? 0 : vv >> 16 >= at.y1 - 1 ? 4096 : ((uint32_t)(vv & 0xFFFF) + 8) >> 4;
        uint32_t c00 = tap(si, sj), c10 = tap(si + 1, sj), c01 = tap(si, sj + 1), c11 = tap(si + 1, sj + 1);
        auto mix = [&](int sh) -> uint32_t {
            uint32_t p00 = c00 >> sh & 0xFF, p10 = c10 >> sh & 0xFF, p01 = c01 >> sh & 0xFF, p11 = c11 >> sh & 0xFF;
            return ((p00 * (4096 - fu) + p10 * fu) * (4096 - fv) + (p01 * (4096 - fu) + p11 * fu) * fv + (1u << 23)) >>
                   24;
        };
        put(i, F::pack(mix(16) << 16 | mix(8) << 8 | mix(0)));
    }
}

template <class F, class L, class Tap>
void image_hom_run(Rect at, const SurfaceT<F, L>& dst, Rect clip, const double* h, bool nearest, Tap tap)
{
    double inv[9];
    HomographyFx hf;
    if (!mat3_invert(h, inv) || !homography_fx(inv, hf))
        return;
    Rect b = homography_bounds(h, at).intersect(clip).intersect(dst.rect());
    if (b.empty())
        return;
    int ax = b.x0 & ~(kHomSpan - 1), n = b.x1 - ax;
    Taps us(n), vs(n);
    for (int y = b.y0; y < b.y1; y++)
        hom_span_row<F>(hf, at, y, ax, b.x0, n, dst.row(y) + ax, nearest, 256, &us[0], &vs[0], tap,
                        [](typename F::T v) { return v; });
}

}

inline bool affine_span(Rect src, int y, const double* inv, int& xa, int& xb, int64_t& u, int64_t& v)
{
    const int x0 = xa, x1 = xb;
    auto span = [&](double k, double c, int s0, int s1) {
        auto at = [&](double q) { return (int)std::clamp(q, (double)x0, (double)x1); };
        if (std::abs(k) < 1e-9) {
            if (c < s0 || c >= s1)
                xb = xa;
        } else if (k > 0) {
            xa = std::max(xa, at(std::ceil((s0 - c) / k)));
            xb = std::min(xb, at(std::ceil((s1 - c) / k)));
        } else {
            xa = std::max(xa, at(std::floor((s1 - c) / k) + 1));
            xb = std::min(xb, at(std::floor((s0 - c) / k) + 1));
        }
    };
    double cu = inv[0] * 0.5 + inv[1] * (y + 0.5) + inv[2], cv = inv[3] * 0.5 + inv[4] * (y + 0.5) + inv[5];
    span(inv[0], cu, src.x0, src.x1);
    span(inv[3], cv, src.y0, src.y1);
    if (xa >= xb)
        return false;
    u = std::llround((inv[0] * xa + cu) * 65536);
    v = std::llround((inv[3] * xa + cv) * 65536);
    return true;
}

template <class F, class L>
void affine_ahead(const SurfaceT<F, L>& layer, Rect src, int xa, int xb, int64_t u, int64_t v, int64_t du, int64_t dv)
{
    for (int x = xa; x < xb; x += 16, u += 16 * du, v += 16 * dv)
        __builtin_prefetch(layer.row(std::clamp((int)(v >> 16), src.y0, src.y1 - 1)) +
                           std::clamp((int)(u >> 16), src.x0, src.x1 - 1));
}

template <class F, class L, class Put>
void affine_walk(const SurfaceT<F, L>& layer, Rect src, int xa, int xb, int64_t u, int64_t v, int64_t du, int64_t dv,
                 Put put)
{
    static_assert(!std::is_same_v<L, Rot>);
    int64_t n = xb - xa, lo = 0, hi = n;
    auto inside = [&](int64_t w, int64_t dw, int s0, int s1) {
        int64_t l = (int64_t)s0 << 16, h = (int64_t)s1 << 16;
        if (dw > 0) {
            lo = std::max(lo, -floor_div(w - l, dw));
            hi = std::min(hi, -floor_div(w - h, dw));
        } else if (dw < 0) {
            lo = std::max(lo, floor_div(w - h, -dw) + 1);
            hi = std::min(hi, floor_div(w - l, -dw) + 1);
        } else if (w < l || w >= h) {
            hi = 0;
        }
    };
    inside(u, du, src.x0, src.x1);
    inside(v, dv, src.y0, src.y1);
    lo = std::clamp(lo, (int64_t)0, n);
    hi = std::clamp(hi, lo, n);
    int x = xa;
    auto edge = [&](int e) {
        for (; x < e; x++, u += du, v += dv) {
            int i = std::clamp((int)(u >> 16), src.x0, src.x1 - 1), j = std::clamp((int)(v >> 16), src.y0, src.y1 - 1);
            put(x, layer.row(j)[i]);
        }
    };
    edge(xa + (int)lo);
    if (lo == hi) {
        edge(xb);
        return;
    }
    const typename F::T* p = layer.px;
    const size_t st = (size_t)layer.stride;
    uint32_t iu = (uint32_t)u, iv = (uint32_t)v;
    const uint32_t su = (uint32_t)du, sv = (uint32_t)dv;
    int e = xa + (int)hi;
    auto ahead = [&] {
        __builtin_prefetch(layer.row(std::clamp((int32_t)(iv + 64 * sv) >> 16, src.y0, src.y1 - 1)) +
                           std::clamp((int32_t)(iu + 64 * su) >> 16, src.x0, src.x1 - 1));
    };
    auto run = [&](auto at) {
        for (; x + 4 <= e; x += 4, iu += 4 * su, iv += 4 * sv) {
            typename F::T q0 = at(0), q1 = at(1), q2 = at(2), q3 = at(3);
            put(x, q0);
            put(x + 1, q1);
            put(x + 2, q2);
            put(x + 3, q3);
        }
        for (; x < e; x++, iu += su, iv += sv)
            put(x, at(0));
    };
    auto at = [&](uint32_t k) { return p[(size_t)((iv + k * sv) >> 16) * st + ((iu + k * su) >> 16)]; };
    if (sv == 0) {
        const typename F::T* q = p + (size_t)(iv >> 16) * st;
        run([&](uint32_t k) { return q[(iu + k * su) >> 16]; });
    } else if ((int32_t)sv > -16384 && (int32_t)sv < 16384) {
        uint32_t r = iv >> 16;
        const typename F::T* q = p + (size_t)r * st;
        for (; x + 4 <= e; x += 4, iu += 4 * su, iv += 4 * sv) {
            typename F::T q0, q1, q2, q3;
            if (iv >> 16 == r && (iv + 3 * sv) >> 16 == r) {
                q0 = q[iu >> 16];
                q1 = q[(iu + su) >> 16];
                q2 = q[(iu + 2 * su) >> 16];
                q3 = q[(iu + 3 * su) >> 16];
            } else {
                ahead();
                q0 = at(0);
                q1 = at(1);
                q2 = at(2);
                q3 = at(3);
                r = (iv + 3 * sv) >> 16;
                q = p + (size_t)r * st;
            }
            put(x, q0);
            put(x + 1, q1);
            put(x + 2, q2);
            put(x + 3, q3);
        }
        for (; x < e; x++, iu += su, iv += sv)
            put(x, at(0));
    } else {
        run([&](uint32_t k) {
            if (!k)
                ahead();
            return at(k);
        });
    }
    u += (hi - lo) * du;
    v += (hi - lo) * dv;
    edge(xb);
}

template <class F, class L>
void affine_copy(const SurfaceT<F, L>& layer, Rect src, typename F::T* out, int xa, int xb, int64_t u, int64_t v,
                 int64_t du, int64_t dv)
{
    affine_walk(layer, src, xa, xb, u, v, du, dv, [out](int x, typename F::T p) { out[x] = p; });
}

template <class F, class L>
void affine_put(const SurfaceT<F, L>& layer, Rect src, typename F::T* d, int xa, int xb, int64_t u, int64_t v,
                int64_t du, int64_t dv, typename F::T g, int a, const ToneT<F>* tone)
{
    using T = typename F::T;
    T* s = d + xa;
    int n = xb - xa;
    if (a <= 0) {
        std::fill(s, s + n, g);
        return;
    }
    affine_copy(layer, src, d, xa, xb, u, v, du, dv);
    auto each = [&](auto px) {
        for (int i = 0; i < n; i++)
            s[i] = px(s[i]);
    };
    if (a >= 256) {
        if (!tone)
            return;
        if constexpr (std::is_same_v<F, X888>)
            tone_span<F>(s, n, *tone);
        else
            each([&](T p) { return (*tone)(p); });
    } else if constexpr (std::is_same_v<F, R565>) {
        int k5 = alpha5(a);
        if (tone)
            each([&](T p) { return lerp565(g, (*tone)(p), k5); });
        else
            each([&](T p) { return lerp565(g, p, k5); });
    } else {
        if (tone)
            tone_span<F>(s, n, *tone);
        kern::toward_span(s, g, a, n);
    }
}

template <class F, class L>
void affine_row(const SurfaceT<F, L>& layer, Rect src, typename F::T* d, int y, int x0, int x1, const double* inv,
                int64_t du, int64_t dv, typename F::T g, int a, const ToneT<F>* tone)
{
    int xa = x0, xb = x1;
    int64_t u = 0, v = 0;
    if (affine_span(src, y, inv, xa, xb, u, v))
        affine_put(layer, src, d, xa, xb, u, v, du, dv, g, a, tone);
}

template <class F, class L>
void image_homography(const ImageT<F, L>& img, Rect at, const SurfaceT<F, L>& dst, Rect clip, const double* h,
                      bool nearest)
{
    static_assert(!std::is_same_v<L, Rot>);
    if (at.empty() || img.w != at.x1 - at.x0 || img.h != at.y1 - at.y0)
        return;
    image_hom_run(at, dst, clip, h, nearest,
                  [&](int x, int y) -> uint32_t { return F::unpack(img.at(x - at.x0, y - at.y0)); });
}

template <class F, class L>
void image_homography(const SurfaceT<F, L>& layer, Rect src, const SurfaceT<F, L>& dst, Rect clip, const double* h,
                      bool nearest)
{
    static_assert(!std::is_same_v<L, Rot>);
    src = src.intersect(layer.rect());
    if (src.empty())
        return;
    image_hom_run(src, dst, clip, h, nearest, [&](int x, int y) -> uint32_t { return F::unpack(layer.at(x, y)); });
}

template <class F, class L>
void copy_affine_toward(const SurfaceT<F, L>& layer, Rect src, const SurfaceT<F, L>& dst, Rect clip, const double* h,
                        uint32_t toward, int a, const ToneT<F>* tone)
{
    static_assert(!std::is_same_v<L, Rot>);
    prof::Scope ps(prof::BlendScaled);
    double inv[9];
    src = src.intersect(layer.rect());
    if (src.empty() || !mat3_invert(h, inv))
        return;
    Rect b = homography_bounds(h, src).intersect(clip).intersect(dst.rect());
    if (b.empty())
        return;
    a = std::clamp(a, 0, 256);
    const int64_t du = std::llround(inv[0] * 65536), dv = std::llround(inv[3] * 65536);
    for (int y = b.y0; y < b.y1; y++)
        affine_row(layer, src, dst.row(y), y, b.x0, b.x1, inv, du, dv, F::pack(toward), a, tone);
}

void scale_taps(int* out, int n, fx t, fx scale)
{
    if (n <= 0 || scale <= 0)
        return;
    NearTap k(0, t, scale);
    for (int v = 0; v < n; v++, k.next())
        out[v] = k.i;
}

Rect linear_span(Rect src, Rect clip, fx scale, fx tx, fx ty)
{
    if (src.empty() || clip.empty() || scale <= 0)
        return {};
    int xa = 0, ya = 0;
    int xb = lin_taps(nullptr, clip.x0, clip.x1, src.x0, src.x1, tx, scale, xa);
    int yb = lin_taps(nullptr, clip.y0, clip.y1, src.y0, src.y1, ty, scale, ya);
    if (xa >= xb || ya >= yb)
        return {};
    return {xa, ya, xb, yb};
}

void ink_groups_row(InkGroups& g, int j)
{
    const uint8_t* m = g.mask + (size_t)j * g.stride;
    uint32_t* ink = g.bits.data() + (size_t)j * 2 * (size_t)g.words;
    uint32_t* solid = ink + g.words;
    std::fill_n(ink, 2 * g.words, 0u);
    bool aligned = ((uintptr_t)m & 3) == 0;
    for (int k = 0, n = (g.w + 3) >> 2; k < n; k++) {
        int x = 4 * k;
        bool any = false, full = true;
        if (aligned && x + 4 <= g.w) {
            uint32_t v = *(const PixPair*)(m + x);
            any = v != 0;
            full = v == 0xFFFFFFFFu;
        } else {
            for (int i = x, e = std::min(x + 4, g.w); i < e; i++) {
                any = any || m[i];
                full = full && m[i] == 255;
            }
        }
        ink[k >> 5] |= (uint32_t)any << (k & 31);
        solid[k >> 5] |= (uint32_t)full << (k & 31);
    }
    g.built[(size_t)j] = 1;
}

template <class F, class L>
void blend_scaled_maps(const SurfaceT<F, L>& layer, const uint8_t* mask, Rect src, const SurfaceT<F, L>& dst, Rect clip,
                       const int* map_x, const int* map_y, uint32_t ground, int a, bool motion, const MapsForms* forms)
{
    prof::Scope ps(prof::BlendScaledMaps);
    maps_impl(layer, mask, src, dst, clip, map_x, map_y, ground, a, motion, forms);
}

template <class F, class L>
void blend_scaled_linear(const SurfaceT<F, L>& layer, const uint8_t* mask, Rect src, const SurfaceT<F, L>& dst,
                         Rect clip, fx scale, fx tx, fx ty, uint32_t ground, bool keyed, int a, LinearScratch& sc,
                         const typename InkRowsT<F, L>::Self* ink, const typename F::T* under, const uint8_t* fill)
{
    static_assert(std::is_same_v<L, Rows>, "the linear kernel reads rows");
    prof::Scope ps(prof::BlendScaledLinear);
    linear_impl(layer, mask, src, dst, clip, scale, tx, ty, ground, a, sc, ink, under, fill, keyed);
}

size_t LinearScratch::bytes() const
{
    size_t n = (cols.capacity() + rows.capacity() + at.capacity() + join.capacity() + quads.capacity() +
                segs.capacity() + runs[0].capacity() + runs[1].capacity()) *
                   sizeof(int) +
               (taps.capacity() + s[0].capacity() + s[1].capacity() + v.capacity() + q.capacity()) * sizeof(uint32_t) +
               (h[0].capacity() + h[1].capacity() + v64.capacity() + q64.capacity()) * sizeof(uint64_t);
    return n + (m[0].capacity() + m[1].capacity()) * sizeof(uint16_t);
}

template <class F, class L>
void ink_rows_build(InkRowsT<F, L>& t, const SurfaceT<F, L>& layer, const uint8_t* mask, uint32_t key, uint32_t gen,
                    int y0, int y1)
{
    static_assert(std::is_same_v<L, Rows>, "ink rows read rows");
    using T = typename F::T;
    using Run = typename InkRowsT<F, L>::Run;
    if (!t.matches(layer, mask, key, gen) || t.first.size() != (size_t)layer.h) {
        t.px = layer.px;
        t.mask = mask;
        t.w = layer.w;
        t.h = layer.h;
        t.stride = layer.stride;
        t.key = F::pack(key);
        t.gen = gen;
        t.first.assign((size_t)layer.h, -1);
        t.count.assign((size_t)layer.h, 0);
        t.runs.clear();
        t.sp.clear();
    }
    T k = t.key;
    for (int j = std::max(y0, 0); j < std::min(y1, layer.h); j++) {
        if (t.first[(size_t)j] >= 0)
            continue;
        const T* p = layer.row(j);
        const uint8_t* m = mask ? mask + layer.index(0, j) : nullptr;
        auto mk = [&](int x) { return m ? (int)m[x] : p[x] != k ? 255 : 0; };
        auto ink = [&](int x0, int x1) {
            if (x0 >= x1)
                return;
            t.runs.push_back(Run{(uint16_t)x0, (uint16_t)x1, 0, T{}, (uint32_t)t.sp.size()});
            for (int x = x0; x < x1; x++)
                t.sp.push_back(Lanes<T>::spread(p[x]));
        };
        size_t first = t.runs.size();
        for (int x = 0; x < layer.w;) {
            while (x < layer.w && !mk(x))
                x++;
            int b = x;
            while (b < layer.w && mk(b))
                b++;
            int from = x;
            for (int i = x; i < b;) {
                int e = i + 1;
                while (e < b && p[e] == p[i] && mk(e) == mk(i))
                    e++;
                if (e - i >= kFlatRun) {
                    ink(from, i);
                    t.runs.push_back(Run{(uint16_t)i, (uint16_t)e, (uint8_t)mk(i), p[i], 0});
                    from = e;
                }
                i = e;
            }
            ink(from, b);
            x = b;
        }
        t.first[(size_t)j] = (int)first;
        t.count[(size_t)j] = (uint16_t)(t.runs.size() - first);
    }
}

template <class F, class L>
bool fuse_rows(const RowSet<F, L>& under, const RowSet<F, L>& over, const SurfaceT<F, L>& dst, Rect clip,
               const typename F::T* ground, LinearScratch& sc)
{
    static_assert(std::is_same_v<L, Rows>, "the row compositor reads rows");
    prof::Scope ps(prof::BlendScaled);
    return fuse_impl(under, over, dst, clip, ground, sc);
}

namespace {

struct Mix565 {
    uint32_t w0, w1, w2, kb, kg, kr;

    Mix565(uint16_t k, int k0, int a0, int a1, int a2)
        : w0((uint32_t)a0), w1((uint32_t)a1), w2((uint32_t)a2),
          kb(((uint32_t)(k & 31) * (uint32_t)k0 + 128) * 0x10001u),
          kg(((uint32_t)(k >> 5 & 63) * (uint32_t)k0 + 128) * 0x10001u),
          kr(((uint32_t)(k >> 11) * (uint32_t)k0 + 128) * 0x10001u)
    {
    }
    uint32_t two(uint32_t p, uint32_t q) const
    {
        auto lane = [&](int sh, uint32_t f, uint32_t k) {
            return ((p >> sh & f) * w0 + (q >> sh & f) * w1 + k) >> 8 & f;
        };
        return lane(0, 0x001F001Fu, kb) | lane(5, 0x003F003Fu, kg) << 5 | lane(11, 0x001F001Fu, kr) << 11;
    }
    uint32_t three(uint32_t p, uint32_t q, uint32_t v) const
    {
        auto lane = [&](int sh, uint32_t f, uint32_t k) {
            return ((p >> sh & f) * w0 + (q >> sh & f) * w1 + (v >> sh & f) * w2 + k) >> 8 & f;
        };
        return lane(0, 0x001F001Fu, kb) | lane(5, 0x003F003Fu, kg) << 5 | lane(11, 0x001F001Fu, kr) << 11;
    }
};

int run_w1(int a1, int a2) { return (a1 * (256 - a2) + 128) >> 8; }

constexpr uint32_t kNoKey565 = 0x10000u;

struct Run565 {
    uint32_t key;
    bool pre, mixed;
    Blend565 f1;
    Mix565 m;
    uint32_t keys = 0;

    Run565(uint32_t k, uint16_t g, int a1, int a2, bool mix)
        : key(k), pre(a1 < 256 && !mix), mixed(mix), f1(g, 256 - a1),
          m(mix ? Mix565(g, 256 - run_w1(a1, a2) - a2, run_w1(a1, a2), a2, 0) : Mix565(g, 0, 256 - a2, a2, 0))
    {
    }
    uint32_t pair(uint32_t g1, uint32_t g2)
    {
        uint32_t c = pre ? f1.pair(g1) : g1, w = m.two(c, g2);
        bool lo = (g2 & 0xFFFFu) == key, hi = (g2 >> 16) == key;
        if (lo || hi) {
            uint32_t u = mixed ? f1.pair(g1) : c;
            if (lo)
                w = (w & 0xFFFF0000u) | (u & 0xFFFFu);
            if (hi)
                w = (w & 0xFFFFu) | (u & 0xFFFF0000u);
            keys += (uint32_t)lo + (uint32_t)hi;
        }
        return w;
    }
    uint16_t one(uint16_t g1, uint16_t g2)
    {
        uint32_t c = pre || (mixed && (uint32_t)g2 == key) ? f1.pair(g1) : g1;
        if ((uint32_t)g2 == key) {
            keys++;
            return (uint16_t)c;
        }
        return (uint16_t)m.two(c, g2);
    }
};

struct Join565 {
    Mix565 j, jf;
    MaskedPx<R565> mp;
    const int* mx = nullptr;
    const uint16_t* v = nullptr;
    const uint8_t* m = nullptr;

    Join565(const Mix565& all, const Mix565& under, uint32_t key, int a) : j(all), jf(under), mp(key, a, true) {}
    uint16_t one(Run565& k, uint16_t g1, uint16_t g2, int x)
    {
        int s = mx[x], mm = m[s];
        if (mm == 255) {
            if ((uint32_t)g2 == k.key) {
                k.keys++;
                return (uint16_t)jf.two(g1, v[s]);
            }
            return (uint16_t)j.three(g1, g2, v[s]);
        }
        uint16_t c = k.one(g1, g2);
        return mm ? mp(c, v[s], mm) : c;
    }
};

bool odd_pair(const uint16_t* d, const uint16_t* p, const uint16_t* q)
{
    return (((uintptr_t)d ^ (uintptr_t)p) | ((uintptr_t)d ^ (uintptr_t)q)) & 2;
}

void run_seg(uint16_t* d, const uint16_t* p, const uint16_t* q, int x, int x1, Run565& k)
{
    if (odd_pair(d + x, p + x, q + x)) {
        for (; x < x1; x++)
            d[x] = k.one(p[x], q[x]);
        return;
    }
    if (x < x1 && ((uintptr_t)(d + x) & 2)) {
        d[x] = k.one(p[x], q[x]);
        x++;
    }
    for (; x + 1 < x1; x += 2)
        *(PixPair*)(d + x) = k.pair(*(const PixPair*)(p + x), *(const PixPair*)(q + x));
    if (x < x1)
        d[x] = k.one(p[x], q[x]);
}

void join_seg(uint16_t* d, const uint16_t* p, const uint16_t* q, int x, int x1, Run565& k, Join565& b)
{
    bool odd = odd_pair(d + x, p + x, q + x);
    if (!odd && x < x1 && ((uintptr_t)(d + x) & 2)) {
        d[x] = b.one(k, p[x], q[x], x);
        x++;
    }
    for (; !odd && x + 1 < x1; x += 2) {
        int s0 = b.mx[x], s1 = b.mx[x + 1];
        if (!b.m[s0] && !b.m[s1]) {
            *(PixPair*)(d + x) = k.pair(*(const PixPair*)(p + x), *(const PixPair*)(q + x));
            continue;
        }
        if (b.m[s0] != 255 || b.m[s1] != 255) {
            d[x] = b.one(k, p[x], q[x], x);
            d[x + 1] = b.one(k, p[x + 1], q[x + 1], x + 1);
            continue;
        }
        uint32_t g1 = *(const PixPair*)(p + x), g2 = *(const PixPair*)(q + x);
        uint32_t v = (uint32_t)b.v[s0] | (uint32_t)b.v[s1] << 16, w = b.j.three(g1, g2, v);
        bool lo = (g2 & 0xFFFFu) == k.key, hi = (g2 >> 16) == k.key;
        if (lo || hi) {
            uint32_t u = b.jf.two(g1, v);
            if (lo)
                w = (w & 0xFFFF0000u) | (u & 0xFFFFu);
            if (hi)
                w = (w & 0xFFFFu) | (u & 0xFFFF0000u);
            k.keys += (uint32_t)lo + (uint32_t)hi;
        }
        *(PixPair*)(d + x) = w;
    }
    for (; x < x1; x++)
        d[x] = b.one(k, p[x], q[x], x);
}

GroundRunCount run565(const SurfaceT<R565, Rows>& dst, Rect c, const GroundRunT<R565, Rows>& g,
                      const GroundBandT<R565, Rows>* band)
{
    GroundRunCount out;
    uint16_t key = pack565(g.key), ground = pack565(g.ground);
    int a1 = std::clamp(g.a[0], 0, 256), a2 = std::clamp(g.a[1], 0, 256), n = c.x1 - c.x0;
    if (g.n == 1) {
        Blend565 f1(ground, 256 - a1);
        for (int y = c.y0; y < c.y1; y++) {
            if (a1 >= 256)
                copy_px(dst.row(y) + c.x0, g.s[0].row(y) + c.x0, n);
            else
                f1.span(dst.row(y) + c.x0, g.s[0].row(y) + c.x0, n);
        }
        return out;
    }
    bool mixed = g.bound && a1 < 256;
    Run565 k(g.keyed ? key : kNoKey565, ground, a1, a2, mixed);
    int ba = band ? std::clamp(band->a, 0, 256) : 0, wb = 8 * alpha5(ba), s = 256 - wb;
    int w1 = mixed ? run_w1(a1, a2) : 256 - a2;
    int u2 = (a2 * s + 128) >> 8, u12 = ((w1 + a2) * s + 128) >> 8, v1 = (a1 * s + 128) >> 8;
    Join565 b(Mix565(ground, s - u12, u12 - u2, u2, wb), Mix565(ground, s - v1, v1, wb, 0), band ? band->key : 0,
              ba);
    int xa = c.x1, xb = c.x1, ya = c.y1, yb = c.y1;
    if (band && g.bound && ba > 0 && band->mask && band->map_x && band->map_y) {
        Rect bc = band->clip.intersect(c), bs = band->src.intersect(band->s.rect());
        if (!bc.empty() && !bs.empty()) {
            xb = map_range(band->map_x, bc.x0, bc.x1, bs.x0, bs.x1, xa);
            yb = map_range(band->map_y, bc.y0, bc.y1, bs.y0, bs.y1, ya);
        }
        b.mx = band->map_x;
    }
    bool join = xa < xb && ya < yb;
    for (int y = c.y0; y < c.y1; y++) {
        uint16_t* d = dst.row(y);
        const uint16_t *p = g.s[0].row(y), *q = g.s[1].row(y);
        if (!join || y < ya || y >= yb) {
            run_seg(d, p, q, c.x0, c.x1, k);
            continue;
        }
        int sy = band->map_y[y];
        b.v = band->s.row(sy);
        b.m = band->mask + band->s.index(0, sy);
        run_seg(d, p, q, c.x0, xa, k);
        join_seg(d, p, q, xa, xb, k, b);
        run_seg(d, p, q, xb, c.x1, k);
        out.joined++;
    }
    out.mixed = mixed ? (uint32_t)(c.y1 - c.y0) : 0;
    out.key = k.keys;
    return out;
}

GroundRunCount run888(const SurfaceT<X888, Rows>& dst, Rect c, const GroundRunT<X888, Rows>& g)
{
    GroundRunCount out;
    int a1 = std::clamp(g.a[0], 0, 256), a2 = std::clamp(g.a[1], 0, 256), n = c.x1 - c.x0;
    kern::Weigh w(g.ground, 256 - a1, a1);
    for (int y = c.y0; y < c.y1; y++) {
        uint32_t* d = dst.row(y) + c.x0;
        const uint32_t* p = g.s[0].row(y) + c.x0;
        if (g.n == 1 && a1 >= 256) {
            kern::copy_lines(d, p, n);
        } else if (g.n == 1) {
            kern::weigh_span(d, p, w, n);
        } else {
            const uint32_t* q = g.s[1].row(y) + c.x0;
            for (int i = 0; i < n; i++) {
                uint32_t u = a1 >= 256 ? p[i] : w(p[i]);
                bool hole = g.keyed && q[i] == g.key;
                out.key += hole;
                d[i] = hole ? u : a2 >= 256 ? q[i] : blend_px(u, q[i], a2);
            }
        }
    }
    return out;
}

}

template <class F, class L>
GroundRunCount ground_run(const SurfaceT<F, L>& dst, Rect clip, const GroundRunT<F, L>& g,
                          [[maybe_unused]] const GroundBandT<F, L>* band)
{
    static_assert(std::is_same_v<L, Rows>, "the ground run reads rows");
    prof::Scope ps(prof::Ground);
    Rect c = clip.intersect(dst.rect());
    for (int k = 0; k < g.n && k < 2; k++)
        c = c.intersect(g.s[k].rect());
    if (c.empty() || g.n < 1 || g.n > 2)
        return {};
    if constexpr (std::is_same_v<F, R565>)
        return run565(dst, c, g, band);
    else
        return run888(dst, c, g);
}

template <class F, class L>
void coverage_rect(const SurfaceT<F, L>& layer, const uint8_t* mask, Rect src, const SurfaceT<F, L>& dst, Rect clip,
                   fx scale, fx tx, fx ty, uint32_t color, int a, bool motion, bool dither)
{
    prof::Scope ps(prof::Coverage);
    cover_impl(layer, mask, src, dst, clip, scale, tx, ty, color, a, motion, dither);
}

template <class F, class L>
void copy_scaled_toward(const SurfaceT<F, L>& layer, Rect src, const SurfaceT<F, L>& dst, Rect clip, fx scale, fx tx,
                        fx ty, uint32_t toward, int a, const ToneT<F>* tone)
{
    prof::Scope ps(prof::BlendScaled);
    toward_impl(layer, src, dst, clip, scale, tx, ty, toward, a, tone);
}

void cover_runs_build(CoverRuns& r, const uint8_t* mask, int w, int h, int stride)
{
    constexpr int kGap = 8;
    r.at.clear();
    r.x.clear();
    if (!mask || w <= 0 || h <= 0 || w > UINT16_MAX)
        return;
    r.w = w;
    r.stride = stride;
    r.at.reserve((size_t)h + 1);
    r.at.push_back(0);
    for (int y = 0; y < h; y++) {
        const uint8_t* m = mask + (size_t)y * stride;
        size_t row = r.x.size();
        for (int x = 0; x < w;) {
            if (!m[x]) {
                x++;
                continue;
            }
            int e = x + 1;
            while (e < w && m[e])
                e++;
            if (r.x.size() > row && x - r.x.back() < kGap) {
                r.x.back() = (uint16_t)e;
            } else {
                r.x.push_back((uint16_t)x);
                r.x.push_back((uint16_t)e);
            }
            x = e;
        }
        r.at.push_back((uint32_t)r.x.size());
    }
}

template <class F, class L> void cover_rows_begin(CoverRowsT<F, L>& c, const SurfaceT<F, L>& dst, Rect clip)
{
    c.dst = dst;
    c.r = clip.intersect(dst.rect());
    c.ops.clear();
    c.taps.clear();
    c.tabs.clear();
    c.lanes.clear();
    c.spans.clear();
    c.held.clear();
    c.fine.clear();
    c.lines.clear();
    c.us.clear();
    c.tags.clear();
    if (c.row.size() < (size_t)dst.w)
        c.row.resize((size_t)dst.w);
    if constexpr (std::is_same_v<F, X888>)
        if (c.tmp.size() < (size_t)dst.w)
            c.tmp.resize((size_t)dst.w);
}

namespace {

template <class F, class L>
bool rows_op(CoverRowsT<F, L>& c, typename CoverRowsT<F, L>::Op& o, const SurfaceT<F, L>& layer, Rect s, Rect clip,
             fx scale, fx tx, fx ty)
{
    s = s.intersect(layer.rect());
    clip = clip.intersect(c.r);
    if (s.empty() || clip.empty() || scale <= 0)
        return false;
    Taps sx(c.dst.w), sy(c.dst.h);
    int xb = rect_taps(sx, clip.x0, clip.x1, s.x0, s.x1, tx, scale, o.xa);
    int yb = rect_taps(sy, clip.y0, clip.y1, s.y0, s.y1, ty, scale, o.ya);
    if (o.xa >= xb || o.ya >= yb)
        return false;
    o.s = layer;
    o.xb = xb;
    o.yb = yb;
    o.sx = c.taps.size();
    c.taps.insert(c.taps.end(), &sx[o.xa], &sx[o.xa] + (xb - o.xa));
    o.sy = c.taps.size();
    c.taps.insert(c.taps.end(), &sy[o.ya], &sy[o.ya] + (yb - o.ya));
    return true;
}

#if defined(__aarch64__)
int tap_quads(const int* sx, int n, int w, std::vector<uint8_t>& out)
{
    int q = 0;
    for (; 4 * q + 4 <= n && sx[4 * q] + 4 <= w; q++)
        for (int k = 0; k < 16; k++)
            out.push_back((uint8_t)(4 * (sx[4 * q + k / 4] - sx[4 * q]) + k % 4));
    return q;
}

int gather_quads(uint32_t* d, const uint32_t* s, const uint32_t* nr, const int* sx, const uint8_t* k, int q)
{
    auto quad = [&](int i) {
        uint8x16_t p = vreinterpretq_u8_u32(vld1q_u32(s + sx[i]));
        vst1q_u32(d + i, vreinterpretq_u32_u8(vqtbl1q_u8(p, vld1q_u8(k + 4 * i))));
    };
    int i = 0;
    for (; i + 16 <= 4 * q; i += 16) {
        if (nr)
            __builtin_prefetch(nr + sx[i]);
        quad(i);
        quad(i + 4);
        quad(i + 8);
        quad(i + 12);
    }
    if (nr && i < 4 * q)
        __builtin_prefetch(nr + sx[i]);
    for (; i < 4 * q; i += 4)
        quad(i);
    return i;
}
#endif

}

template <class F> void fade_span(typename F::T* d, typename F::T v, int a, int n)
{
    if constexpr (std::is_same_v<F, R565>) {
        int k5 = alpha5(a);
        for (int x = 0; x < n; x++)
            d[x] = lerp565(v, d[x], k5);
    } else {
        kern::toward_span(d, v, a, n);
    }
}

template <class V> void store_fit(V& v, size_t n)
{
    if (n > v.capacity())
        V().swap(v);
    v.resize(n);
}

inline int ring_next(int s, int ring) { return s + 1 == ring ? 0 : s + 1; }

inline uint32_t lerp888(uint32_t p, uint32_t q, int w)
{
    uint32_t v = (uint32_t)(256 - w), u = (uint32_t)w;
    uint32_t rb = ((p & 0xFF00FF) * v + (q & 0xFF00FF) * u + 0x800080) >> 8 & 0xFF00FF;
    uint32_t g = ((p & 0xFF00) * v + (q & 0xFF00) * u + 0x8000) >> 8 & 0xFF00;
    return rb | g;
}

#if defined(__aarch64__)
inline uint32x4_t lerp4(uint32x4_t p, uint32x4_t q, uint32x4_t w)
{
    uint8x16_t a = vreinterpretq_u8_u32(p), b = vreinterpretq_u8_u32(q), k = vreinterpretq_u8_u32(w);
    uint16x8_t lo = vmlal_u8(vmlsl_u8(vshll_n_u8(vget_low_u8(a), 8), vget_low_u8(a), vget_low_u8(k)), vget_low_u8(b),
                             vget_low_u8(k));
    uint16x8_t hi = vmlal_high_u8(vmlsl_high_u8(vshll_high_n_u8(a, 8), a, k), b, k);
    return vandq_u32(vreinterpretq_u32_u8(vrshrn_high_n_u16(vrshrn_n_u16(lo, 8), hi, 8)), vdupq_n_u32(0xFFFFFF));
}

inline uint32x4_t pick4(const uint32_t* s, const uint8_t* k)
{
    return vreinterpretq_u32_u8(vqtbl1q_u8(vreinterpretq_u8_u32(vld1q_u32(s)), vld1q_u8(k)));
}
#endif

constexpr int kFormLines = 1, kFormRows = 2, kRowsMargin = 8;

template <class F> struct Filt;

template <> struct Filt<R565> {
    static constexpr int kShift = 11, kTop = 31;
    static uint32_t word(uint16_t p) { return spread565(p); }
    static uint32_t lerp(uint32_t a, uint32_t b, int w)
    {
        return lerp_w(a, b, w, Lanes<uint16_t>::kMask, Lanes<uint16_t>::kRound);
    }
    static uint16_t out(uint32_t a, uint32_t b, int w) { return fold565(lerp(a, b, w)); }
};

template <> struct Filt<X888> {
    static constexpr int kShift = 8, kTop = 255;
    static uint32_t word(uint32_t p) { return p; }
    static uint32_t lerp(uint32_t a, uint32_t b, int w) { return lerp888(a, b, w); }
    static uint32_t out(uint32_t a, uint32_t b, int w) { return lerp888(a, b, w); }
};

inline bool smooth_inv(const double* inv)
{
    return inv[0] >= kSmoothMin && inv[0] <= kSmoothMax && inv[4] >= kSmoothMin && inv[4] <= kSmoothMax &&
           std::abs(inv[1]) <= kSmoothShear && std::abs(inv[3]) <= kSmoothShear;
}

template <class F> struct TapPair {
    int c0 = -1, c1 = -1;
    uint32_t p = 0, q = 0;

    uint32_t lerp(const typename F::T* sr, int a, int b, int w)
    {
        if (a != c0 || b != c1) {
            p = a == c1 ? q : Filt<F>::word(sr[a]);
            q = b == a ? p : Filt<F>::word(sr[b]);
            c0 = a;
            c1 = b;
        }
        return Filt<F>::lerp(p, q, w);
    }
};

template <class P> bool pose_layer(const P& a, const P& b)
{
    return a.px && a.gen && a.px == b.px && a.w == b.w && a.h == b.h && a.stride == b.stride && a.gen == b.gen &&
           a.affine == b.affine && same_rect(a.src, b.src);
}

template <class P> bool pose_lines(const P& a, const P& b)
{
    if (!pose_layer(a, b) || a.xa != b.xa || a.xb != b.xb)
        return false;
    return a.affine ? std::equal(a.back, a.back + 6, b.back) : a.scale == b.scale && a.tx == b.tx;
}

template <class P> bool pose_rows(const P& a, const P& b)
{
    return pose_layer(a, b) && !a.affine && a.ya == b.ya && a.yb == b.yb && a.scale == b.scale && a.ty == b.ty;
}

template <class P> bool pose_same(const P& a, const P& b)
{
    return pose_lines(a, b) && a.ya == b.ya && a.yb == b.yb && same_rect(a.r, b.r) && (a.affine || a.ty == b.ty);
}

template <class F, class L>
typename CoverRowsT<F, L>::Pose pose_of(const CoverRowsT<F, L>& c, const typename CoverRowsT<F, L>::Op& o, uint32_t gen,
                                        fx scale, fx tx, fx ty)
{
    typename CoverRowsT<F, L>::Pose p;
    p.px = o.s.px;
    p.w = o.s.w;
    p.h = o.s.h;
    p.stride = o.s.stride;
    p.xa = o.xa;
    p.xb = o.xb;
    p.ya = o.ya;
    p.yb = o.yb;
    p.gen = gen;
    p.scale = scale;
    p.tx = tx;
    p.ty = ty;
    std::copy(o.back, o.back + 6, p.back);
    p.affine = o.affine;
    p.src = o.at;
    p.r = c.r;
    return p;
}

template <class F, class L>
void smooth_level(CoverRowsT<F, L>& c, typename CoverRowsT<F, L>::Op& o, Rect s, fx scale, fx tx, fx ty)
{
    int n = o.xb - o.xa, m = o.yb - o.ya;
    o.smooth = true;
    o.at = s;
    o.ring = 2;
    o.fine = c.fine.size();
    c.fine.resize(o.fine + 3 * (size_t)n + 3 * (size_t)m);
    int* f = c.fine.data() + o.fine;
    auto tap = [&](int v, fx t, int s0, int s1, int* e, int step) {
        int64_t q = (int64_t)v * kOne + kHalf - t, u = floor_div(q * kOne, scale) - kHalf, i = floor_div(u, kOne);
        e[0] = (int)std::clamp<int64_t>(i, s0, s1 - 1);
        e[step] = (int)std::clamp<int64_t>(i + 1, s0, s1 - 1);
        e[2 * step] = (int)((u - i * kOne) >> Filt<F>::kShift);
    };
    for (int k = 0; k < n; k++) {
        tap(o.xa + k, tx, s.x0, s.x1, f + k, n);
        if constexpr (std::is_same_v<F, X888>)
            f[2 * n + k] = (int)((uint32_t)f[2 * n + k] * 0x01010101u);
    }
    for (int k = 0; k < m; k++)
        tap(o.ya + k, ty, s.y0, s.y1, f + 3 * n + 3 * k, 1);
#if defined(__aarch64__)
    if constexpr (std::is_same_v<F, X888>)
        if (scale > kOne) {
            o.lane = c.lanes.size();
            int q0 = tap_quads(f, n, o.s.w, c.lanes);
            o.lane2 = c.lanes.size();
            o.quads = std::min(q0, tap_quads(f + n, n, o.s.w, c.lanes));
        }
#endif
}

template <class F, class L>
void smooth_affine(CoverRowsT<F, L>& c, typename CoverRowsT<F, L>::Op& o, const double* inv)
{
    uint64_t ad = (uint64_t)(o.dv < 0 ? -o.dv : o.dv);
    o.smooth = true;
    o.ka = inv[0] - inv[1] * inv[3] / inv[4];
    o.kb = inv[1] / inv[4];
    o.kc = inv[2] - inv[1] * inv[5] / inv[4];
    o.dk = std::llround(o.ka * 65536);
    o.rd = ad ? (uint32_t)std::min<uint64_t>(UINT32_MAX, ((uint64_t)1 << 32) / ad) : 0;
    o.ring = 3 + (int)std::ceil(std::abs(inv[3]) * (o.xb - o.xa));
    o.ut = c.us.size();
    c.us.resize(o.ut + (size_t)(o.at.y1 - o.at.y0), INT64_MIN);
}

template <class F, class L> void smooth_ring(CoverRowsT<F, L>& c, typename CoverRowsT<F, L>::Op& o)
{
    size_t n = (size_t)(o.xb - o.xa);
    o.line = c.lines.size();
    c.lines.resize(o.line + (size_t)o.ring * n);
    o.tag = c.tags.size();
    c.tags.resize(o.tag + 3 * (size_t)o.ring, -1);
}

template <class F, class L> int line_reach(const CoverRowsT<F, L>& c, const typename CoverRowsT<F, L>::Op& o)
{
    if (!o.affine) {
        const int* f = c.fine.data() + o.fine + 3 * (size_t)(o.xb - o.xa);
        return f[3 * (o.yb - o.ya - 1) + 1] - f[0] + 1;
    }
    double lo = 1e18, hi = -1e18;
    for (double x : {o.xa + 0.5, o.xb - 0.5})
        for (double y : {o.ya + 0.5, o.yb - 0.5}) {
            double v = o.back[3] * x + o.back[4] * y + o.back[5] - 0.5;
            lo = std::min(lo, v);
            hi = std::max(hi, v);
        }
    return (int)(std::floor(hi) - std::floor(lo)) + 2;
}

template <class F, class L>
void smooth_kept(CoverRowsT<F, L>& c, typename CoverRowsT<F, L>::Op& o, const typename CoverRowsT<F, L>::Pose& p)
{
    auto& k = c.kept;
    size_t n = (size_t)(o.xb - o.xa), rows = (size_t)(o.yb - o.ya);
    bool whole = pose_same(k.last, p), held = pose_same(k.held, p);
    if (!c.out_only) {
        const int* f = c.fine.data() + o.fine;
        int need = p.affine ? 0 : f[2 * n - 1] + 1 - f[0];
        bool pan = pose_rows(k.last, p) && !pose_lines(k.last, p);
        if (k.kind == kFormLines && pose_lines(k.made, p)) {
            o.form = kFormLines;
        } else if (k.kind == kFormRows && pose_rows(k.made, p) && need <= k.wr) {
            o.form = kFormRows;
        } else if (pan) {
            o.form = k.kind = kFormRows;
            k.made = p;
            k.wr = need + 2 * kRowsMargin;
            store_fit(k.px, rows * (size_t)k.wr + 4);
            k.at.assign(3 * rows, 0);
        } else {
            o.form = k.kind = kFormLines;
            k.made = p;
            k.ring = std::max(2, std::min(line_reach(c, o) + 2, o.at.y1 - o.at.y0));
            store_fit(k.px, (size_t)k.ring * n);
            k.at.assign(3 * (size_t)k.ring, -1);
        }
    }
    k.last = p;
    if (o.form == kFormLines)
        o.ring = k.ring;
    o.take = held;
    o.put = held || whole;
    if (o.put && !held) {
        k.held = p;
        store_fit(k.out, n * rows);
        k.done.assign(rows, 0);
    }
}

template <class F, class L> void shot_tmp(CoverRowsT<F, L>& c)
{
    if (c.tmp.size() < (size_t)c.dst.w)
        c.tmp.resize((size_t)c.dst.w);
}

bool affine_smooth(const double* h)
{
    double inv[9];
    return h[6] == 0 && h[7] == 0 && h[8] == 1 && mat3_invert(h, inv) && smooth_inv(inv);
}

template <class F, class L>
void cover_rows_copy(CoverRowsT<F, L>& c, const SurfaceT<F, L>& layer, Rect src, Rect clip, fx scale, fx tx, fx ty,
                     uint32_t toward, int a, const ToneT<F>* tone, bool smooth, uint32_t gen)
{
    typename CoverRowsT<F, L>::Op o;
    if (!rows_op(c, o, layer, src, clip, scale, tx, ty))
        return;
    o.copy = true;
    o.v = F::pack(toward);
    o.a = std::clamp(a, 0, 256);
    o.tone = tone;
    if (smooth) {
        smooth_level(c, o, src.intersect(layer.rect()), scale, tx, ty);
        if (c.keep && c.ops.empty())
            smooth_kept(c, o, pose_of(c, o, gen, scale, tx, ty));
        if (!o.form)
            smooth_ring(c, o);
        c.ops.push_back(o);
        return;
    }
    o.hold = scale > kOne;
    o.span = c.spans.size();
    tap_runs(c.taps.data() + o.sx, 0, o.xb - o.xa, c.spans);
    o.nspan = c.spans.size() - o.span;
    o.gather = o.nspan / 3 * 8 > (size_t)(o.xb - o.xa);
#if defined(__aarch64__)
    if constexpr (std::is_same_v<F, X888>)
        if (o.hold && o.gather) {
            o.lane = c.lanes.size();
            o.quads = tap_quads(c.taps.data() + o.sx, o.xb - o.xa, layer.w, c.lanes);
        }
#endif
    o.keep = c.held.size();
    if (o.hold)
        c.held.resize(o.keep + (size_t)(o.xb - o.xa));
    c.ops.push_back(o);
}

template <class F, class L>
void cover_rows_add(CoverRowsT<F, L>& c, const SurfaceT<F, L>& layer, const uint8_t* mask, Rect src, Rect clip,
                    fx scale, fx tx, fx ty, uint32_t color, int a, bool motion, const CoverRuns* runs, bool dither)
{
    typename CoverRowsT<F, L>::Op o;
    if (a <= 0 || !rows_op(c, o, layer, src, clip, scale, tx, ty))
        return;
    o.mask = mask;
    o.v = F::pack(color);
    o.a = std::min(a, 256);
    o.motion = motion;
    o.dither = dither;
    o.hold = scale > kOne;
    if (o.hold) {
        o.tab = c.tabs.size();
        c.tabs.resize(o.tab + (size_t)(o.xb - o.xa));
    }
    if (mask && runs && runs->at.size() == (size_t)layer.h + 1 && runs->w == layer.w && runs->stride == layer.stride) {
        o.runs = runs;
        o.inv = c.taps.size();
        int n = o.xb - o.xa, lo = c.taps[o.sx], hi = c.taps[o.sx + (size_t)n - 1] + 1;
        for (int u = lo, x = 0; u <= hi; u++) {
            while (x < n && c.taps[o.sx + (size_t)x] < u)
                x++;
            c.taps.push_back(x);
        }
    }
    c.ops.push_back(o);
}

template <class F, class L>
void cover_rows_mix(CoverRowsT<F, L>& c, const SurfaceT<F, L>& layer, Rect src, Rect clip, fx scale, fx tx, fx ty,
                    int a, bool smooth, const ToneT<F>* tone)
{
    typename CoverRowsT<F, L>::Op o;
    if (a <= 0 || !rows_op(c, o, layer, src, clip, scale, tx, ty))
        return;
    o.mix = true;
    o.tone = tone;
    o.a = std::min(a, 256);
    if (smooth) {
        smooth_level(c, o, src.intersect(layer.rect()), scale, tx, ty);
        smooth_ring(c, o);
        shot_tmp(c);
        c.ops.push_back(o);
        return;
    }
    if constexpr (std::is_same_v<F, X888>)
        if (scale > kOne) {
            o.hold = true;
            o.keep = c.held.size();
            c.held.resize(o.keep + (size_t)(o.xb - o.xa));
#if defined(__aarch64__)
            o.lane = c.lanes.size();
            o.quads = tap_quads(c.taps.data() + o.sx, o.xb - o.xa, layer.w, c.lanes);
#endif
        }
    c.ops.push_back(o);
}

namespace {

template <class F, class L>
const typename F::T* rows_ahead(const CoverRowsT<F, L>& c, const typename CoverRowsT<F, L>::Op& o, int y, int j,
                                const int* sx, int x0, int n)
{
    using T = typename F::T;
    for (int yn = y + 1; yn < o.yb; yn++)
        if (int jn = c.taps[o.sy + (size_t)(yn - o.ya)]; jn != j) {
            const T *nr = o.s.row(jn), *q = nr + sx[std::min(x0, n - 1)], *e = nr + sx[n - 1];
            for (; q < e; q += 64 / sizeof(T))
                __builtin_prefetch(q);
            __builtin_prefetch(e);
            return nr;
        }
    return nullptr;
}

template <class F, class L> void mix_row(CoverRowsT<F, L>& c, typename CoverRowsT<F, L>::Op& o, int y, int j)
{
    using T = typename F::T;
    T* d = c.row.data() + o.xa;
    int n = o.xb - o.xa;
    const int* sx = c.taps.data() + o.sx;
    const T* sr = o.s.row(j);
    if constexpr (std::is_same_v<F, X888>) {
        T* t = o.hold ? c.held.data() + o.keep : c.tmp.data();
        if (!o.hold || j != o.last) {
            [[maybe_unused]] const T* nr = rows_ahead(c, o, y, j, sx, 4 * o.quads, n);
            int x = 0;
#if defined(__aarch64__)
            x = gather_quads(t, sr, nr, sx, c.lanes.data() + o.lane, o.quads);
#endif
            for (; x < n; x++)
                t[x] = sr[sx[x]];
            if (o.tone)
                tone_span<F>(t, n, *o.tone);
            o.last = j;
        }
        kern::mix_span(d, t, o.a, n);
        return;
    }
    for (int x = 0; x < n; x++)
        d[x] = mix_px<F>(d[x], o.tone ? (*o.tone)(sr[sx[x]]) : sr[sx[x]], o.a);
}

}

#if defined(__aarch64__)
inline int quads_lerp(uint32_t* d, const uint32_t* s, int base, const int* i0, const int* i1, const int* wt,
                      const uint8_t* lk, const uint8_t* rk, int q)
{
    int x = 0;
    for (; x < 4 * q; x += 4)
        vst1q_u32(d + x, lerp4(pick4(s + (i0[x] - base), lk + 4 * x), pick4(s + (i1[x] - base), rk + 4 * x),
                               vld1q_u32(reinterpret_cast<const uint32_t*>(wt + x))));
    return x;
}

inline int roll_quads(uint32_t* h, const uint32_t* sr, int64_t u, int64_t du, int s0, int s1, int k, int k1)
{
    for (; k + 4 <= k1; k += 4) {
        uint32_t p[4], q[4], w[4];
        for (int i = 0; i < 4; i++, u += du) {
            int t = (int)(u >> 16);
            p[i] = sr[std::clamp(t, s0, s1 - 1)];
            q[i] = sr[std::clamp(t + 1, s0, s1 - 1)];
            w[i] = ((uint32_t)(u >> 8) & 255u) * 0x01010101u;
        }
        vst1q_u32(h + k, lerp4(vld1q_u32(p), vld1q_u32(q), vld1q_u32(w)));
    }
    return k;
}
#endif

template <class F>
void tap_line(uint32_t* h, const typename F::T* sr, const int* i0, const int* i1, const int* wt, int k, int k1)
{
    TapPair<F> t;
    for (; k < k1; k++)
        h[k] = t.lerp(sr, i0[k], i1[k], wt[k] & Filt<F>::kTop);
}

template <class F>
void roll_line(uint32_t* h, const typename F::T* sr, int64_t u, int64_t du, int s0, int s1, int k, int k1)
{
    u += (int64_t)k * du;
#if defined(__aarch64__)
    if constexpr (std::is_same_v<F, X888>) {
        int e = roll_quads(h, sr, u, du, s0, s1, k, k1);
        u += (int64_t)(e - k) * du;
        k = e;
    }
#endif
    TapPair<F> t;
    int32_t w = (int32_t)u, dw = (int32_t)du;
    auto edge = [&](int i) {
        return t.lerp(sr, std::clamp(i, s0, s1 - 1), std::clamp(i + 1, s0, s1 - 1),
                      (w >> Filt<F>::kShift) & Filt<F>::kTop);
    };
    for (; k < k1 && ((w >> 16) < s0 || (w >> 16) > s1 - 2); k++, w += dw)
        h[k] = edge(w >> 16);
    int c = INT32_MIN;
    uint32_t p = 0, q = 0;
    for (; k < k1; k++, w += dw) {
        int i = w >> 16;
        if (i < s0 || i > s1 - 2)
            break;
        if (i != c) {
            p = i == c + 1 ? q : Filt<F>::word(sr[i]);
            q = Filt<F>::word(sr[i + 1]);
            c = i;
        }
        h[k] = Filt<F>::lerp(p, q, (w >> Filt<F>::kShift) & Filt<F>::kTop);
    }
    for (; k < k1; k++, w += dw)
        h[k] = edge(w >> 16);
}

template <class F> void out_row(typename F::T* d, const uint32_t* a, const uint32_t* b, int w, int n)
{
    if constexpr (std::is_same_v<F, R565>) {
        pair_span(d, 0, n, [&](int x) { return Filt<F>::out(a[x], b[x], w); });
    } else {
        int x = 0;
#if defined(__aarch64__)
        uint32x4_t k = vdupq_n_u32((uint32_t)w * 0x01010101u);
        for (; x + 4 <= n; x += 4)
            vst1q_u32(d + x, lerp4(vld1q_u32(a + x), vld1q_u32(b + x), k));
#endif
        for (; x < n; x++)
            d[x] = lerp888(a[x], b[x], w);
    }
}

template <class F> void out_run(typename F::T* d, const uint32_t* a, const uint32_t* b, int32_t v, int32_t dv, int n)
{
    int x = 0;
#if defined(__aarch64__)
    if constexpr (std::is_same_v<F, X888>) {
        const int32_t at[4] = {v, v + dv, v + 2 * dv, v + 3 * dv};
        int32x4_t vs = vld1q_s32(at), st = vdupq_n_s32(4 * dv);
        const uint32x4_t top = vdupq_n_u32(255);
        for (; x + 4 <= n; x += 4, vs = vaddq_s32(vs, st)) {
            uint32x4_t w = vmulq_n_u32(vandq_u32(vreinterpretq_u32_s32(vshrq_n_s32(vs, 8)), top), 0x01010101u);
            vst1q_u32(d + x, lerp4(vld1q_u32(a + x), vld1q_u32(b + x), w));
        }
        v += x * dv;
    }
#endif
    if constexpr (std::is_same_v<F, R565>) {
        pair_span(d, x, n, [&](int i) {
            int32_t w = v;
            v += dv;
            return Filt<F>::out(a[i], b[i], (w >> Filt<F>::kShift) & Filt<F>::kTop);
        });
    } else {
        for (; x < n; x++, v += dv)
            d[x] = Filt<F>::out(a[x], b[x], (v >> Filt<F>::kShift) & Filt<F>::kTop);
    }
}

template <class F> void rows_fill(uint32_t* k, const typename F::T* s0, const typename F::T* s1, int w, int n)
{
    int x = 0;
#if defined(__aarch64__)
    if constexpr (std::is_same_v<F, X888>) {
        uint32x4_t q = vdupq_n_u32((uint32_t)w * 0x01010101u);
        for (; x + 4 <= n; x += 4)
            vst1q_u32(k + x, lerp4(vld1q_u32(s0 + x), vld1q_u32(s1 + x), q));
    }
#endif
    for (; x < n; x++)
        k[x] = Filt<F>::lerp(Filt<F>::word(s0[x]), Filt<F>::word(s1[x]), w);
}

template <class F, class L>
void level_line(const CoverRowsT<F, L>& c, const typename CoverRowsT<F, L>::Op& o, uint32_t* h,
                const typename F::T* sr, int k, int k1)
{
    int n = o.xb - o.xa;
    const int *i0 = c.fine.data() + o.fine, *i1 = i0 + n, *wt = i1 + n;
#if defined(__aarch64__)
    if constexpr (std::is_same_v<F, X888>)
        if (k == 0 && 4 * o.quads <= k1)
            k = quads_lerp(h, sr, 0, i0, i1, wt, c.lanes.data() + o.lane, c.lanes.data() + o.lane2, o.quads);
#endif
    tap_line<F>(h, sr, i0, i1, wt, k, k1);
}

template <class F, class L>
const uint32_t* smooth_line(CoverRowsT<F, L>& c, const typename CoverRowsT<F, L>::Op& o, int j, int slot, int k0,
                            int k1)
{
    size_t n = (size_t)(o.xb - o.xa);
    bool kept = o.form == kFormLines;
    uint32_t* h = (kept ? c.kept.px.data() : c.lines.data() + o.line) + (size_t)slot * n;
    int* t = (kept ? c.kept.at.data() : c.tags.data() + o.tag) + 3 * (size_t)slot + 1;
    if (t[-1] != j) {
        t[-1] = j;
        t[0] = t[1] = 0;
    }
    auto fill = [&](int a, int b) {
        const typename F::T* sr = o.s.row(j);
        if (!o.affine) {
            level_line(c, o, h, sr, a, b);
            return;
        }
        int64_t& u = c.us[o.ut + (size_t)(j - o.at.y0)];
        if (u == INT64_MIN)
            u = std::llround((o.ka * (o.xa + 0.5) + o.kb * (j + 0.5) + o.kc - 0.5) * 65536);
        roll_line<F>(h, sr, u, o.dk, o.at.x0, o.at.x1, a, b);
    };
    if (t[0] == t[1]) {
        fill(k0, k1);
        t[0] = k0;
        t[1] = k1;
        return h;
    }
    if (k0 < t[0]) {
        fill(k0, t[0]);
        t[0] = k0;
    }
    if (k1 > t[1]) {
        fill(t[1], k1);
        t[1] = k1;
    }
    return h;
}

template <class F, class L>
void rows_lerp(CoverRowsT<F, L>& c, const typename CoverRowsT<F, L>::Op& o, int ky, const int* fy, typename F::T* d)
{
    using T = typename F::T;
    auto& k = c.kept;
    int n = o.xb - o.xa, wr = k.wr;
    const int *i0 = c.fine.data() + o.fine, *i1 = i0 + n, *wt = i1 + n;
    int a = i0[0], b = i1[n - 1] + 1;
    int* t = k.at.data() + 3 * (size_t)ky;
    uint32_t* r = k.px.data() + (size_t)ky * (size_t)wr;
    if (t[1] == t[2] || a < t[0] || b > t[0] + wr) {
        t[0] = a - (wr - (b - a)) / 2;
        t[1] = t[2] = a;
    }
    const T *s0 = o.s.row(fy[0]), *s1 = o.s.row(fy[1]);
    auto fill = [&](int x0, int x1) { rows_fill<F>(r + (x0 - t[0]), s0 + x0, s1 + x0, fy[2], x1 - x0); };
    if (t[1] == t[2]) {
        fill(a, b);
        t[1] = a;
        t[2] = b;
    } else {
        if (a < t[1]) {
            fill(a, t[1]);
            t[1] = a;
        }
        if (b > t[2]) {
            fill(t[2], b);
            t[2] = b;
        }
    }
    int base = t[0];
    auto px = [&](int x) { return Filt<F>::out(r[i0[x] - base], r[i1[x] - base], wt[x] & Filt<F>::kTop); };
    if constexpr (std::is_same_v<F, R565>) {
        pair_span(d, 0, n, px);
    } else {
        int x = 0;
#if defined(__aarch64__)
        x = quads_lerp(d, r, base, i0, i1, wt, c.lanes.data() + o.lane, c.lanes.data() + o.lane2, o.quads);
#endif
        for (; x < n; x++)
            d[x] = px(x);
    }
}

template <class F, class L>
void smooth_span(CoverRowsT<F, L>& c, const typename CoverRowsT<F, L>::Op& o, int y, typename F::T* d, int xa, int xb,
                 int64_t v)
{
    using T = typename F::T;
    auto& k = c.kept;
    int n = o.xb - o.xa, k0 = xa - o.xa, m = xb - xa, ky = y - o.ya;
    T* out = o.take || o.put ? k.out.data() + (size_t)ky * (size_t)n + k0 : nullptr;
    if (o.take && k.done[(size_t)ky]) {
        std::memcpy(d, out, (size_t)m * sizeof(T));
        return;
    }
    if (!o.affine) {
        const int* fy = c.fine.data() + o.fine + 3 * (size_t)n + 3 * (size_t)ky;
        if (o.form == kFormRows) {
            rows_lerp(c, o, ky, fy, d);
        } else {
            int s0 = fy[0] % o.ring, s1 = fy[1] == fy[0] ? s0 : ring_next(s0, o.ring);
            const uint32_t* a = smooth_line(c, o, fy[0], s0, 0, n);
            const uint32_t* b = smooth_line(c, o, fy[1], s1, 0, n);
            out_row<F>(d, a, b, fy[2], n);
        }
    } else {
        int32_t dv = (int32_t)o.dv;
        uint32_t ad = (uint32_t)(dv < 0 ? -dv : dv);
        auto walk = [&](auto&& at) {
            int32_t vv = (int32_t)(v - 32768);
            int j0 = std::clamp(vv >> 16, o.at.y0, o.at.y1 - 1), s0 = j0 % o.ring;
            for (int x = k0, e; x < k0 + m; x = e) {
                int run = k0 + m - x, j = vv >> 16;
                if (dv) {
                    uint32_t f = (uint32_t)vv & 0xFFFF, r = dv > 0 ? 0xFFFF - f : f;
                    uint32_t q = (uint32_t)((uint64_t)r * o.rd >> 32);
                    if ((uint64_t)(q + 1) * ad <= r)
                        q++;
                    run = (int)std::min<uint32_t>((uint32_t)run, q + 1);
                }
                e = x + run;
                int j1 = std::clamp(j + 1, o.at.y0, o.at.y1 - 1), s1 = j1 == j0 ? s0 : ring_next(s0, o.ring);
                at(x, e, j0, s0, j1, s1, vv);
                vv += run * dv;
                int jn = std::clamp(vv >> 16, o.at.y0, o.at.y1 - 1);
                s0 = jn == j0 ? s0 : jn == j0 + 1 ? s1 : jn == j0 - 1 ? (s0 ? s0 : o.ring) - 1 : jn % o.ring;
                j0 = jn;
            }
        };
        struct Need {
            int j, s, a, b;
        };
        Need need[4];
        int nn = 0;
        walk([&](int x, int e, int j0, int s0, int j1, int s1, int32_t) {
            for (int i = 0; i < nn;)
                if (need[i].j != j0 && need[i].j != j1) {
                    smooth_line(c, o, need[i].j, need[i].s, need[i].a, need[i].b);
                    need[i] = need[--nn];
                } else {
                    i++;
                }
            auto note = [&](int jl, int sl) {
                for (int i = 0; i < nn; i++)
                    if (need[i].j == jl) {
                        need[i].b = e;
                        return;
                    }
                need[nn++] = {jl, sl, x, e};
            };
            note(j0, s0);
            note(j1, s1);
        });
        for (int i = 0; i < nn; i++)
            smooth_line(c, o, need[i].j, need[i].s, need[i].a, need[i].b);
        const uint32_t* lb = o.form == kFormLines ? c.kept.px.data() : c.lines.data() + o.line;
        walk([&](int x, int e, int, int s0, int, int s1, int32_t vv) {
            out_run<F>(d + (x - k0), lb + (size_t)s0 * n + x, lb + (size_t)s1 * n + x, vv, dv, e - x);
        });
    }
    if (o.put) {
        std::memcpy(out, d, (size_t)m * sizeof(T));
        k.done[(size_t)ky] = 1;
    }
}

template <class F, class L>
void smooth_draw(CoverRowsT<F, L>& c, const typename CoverRowsT<F, L>::Op& o, int y, typename F::T* row, int xa, int xb,
                 int64_t v)
{
    using T = typename F::T;
    int n = xb - xa;
    bool shot = o.mix || o.over;
    T* d = (shot && o.a < 256 ? c.tmp.data() : row) + xa;
    if (!shot && o.a <= 0) {
        std::fill(d, d + n, o.v);
        return;
    }
    smooth_span(c, o, y, d, xa, xb, v);
    if (o.tone)
        tone_span<F>(d, n, *o.tone);
    if (o.a >= 256)
        return;
    if (!shot)
        fade_span<F>(d, o.v, o.a, n);
    else if constexpr (std::is_same_v<F, X888>)
        kern::mix_span(row + xa, d, o.a, n);
    else
        for (int x = 0; x < n; x++)
            row[xa + x] = mix_px<F>(row[xa + x], d[x], o.a);
}

template <class F, class L> void cover_rows_fill(CoverRowsT<F, L>& c, Rect r, uint32_t rgb, int a)
{
    r = r.intersect(c.r);
    if (a <= 0 || r.empty())
        return;
    typename CoverRowsT<F, L>::Op o;
    o.fill = true;
    o.xa = r.x0;
    o.xb = r.x1;
    o.ya = r.y0;
    o.yb = r.y1;
    o.v = F::pack(rgb);
    o.a = std::min(a, 256);
    c.ops.push_back(o);
}

template <class F, class L>
void cover_rows_affine(CoverRowsT<F, L>& c, const SurfaceT<F, L>& layer, Rect src, Rect clip, const double* h,
                       uint32_t toward, int a, const ToneT<F>* tone, bool smooth, uint32_t gen)
{
    typename CoverRowsT<F, L>::Op o;
    double inv[9];
    src = src.intersect(layer.rect());
    if (src.empty() || !mat3_invert(h, inv))
        return;
    Rect b = homography_bounds(h, src).intersect(clip).intersect(c.r);
    if (b.empty())
        return;
    o.s = layer;
    o.at = src;
    o.affine = true;
    o.tone = tone;
    o.xa = b.x0;
    o.xb = b.x1;
    o.ya = b.y0;
    o.yb = b.y1;
    o.v = F::pack(toward);
    o.a = std::clamp(a, 0, 256);
    std::copy(inv, inv + 6, o.back);
    o.du = std::llround(inv[0] * 65536);
    o.dv = std::llround(inv[3] * 65536);
    if (smooth) {
        smooth_affine(c, o, inv);
        if (c.keep && c.ops.empty())
            smooth_kept(c, o, pose_of(c, o, gen, 0, 0, 0));
        if (!o.form)
            smooth_ring(c, o);
    }
    c.ops.push_back(o);
}

template <class F, class L>
void cover_rows_hom(CoverRowsT<F, L>& c, const SurfaceT<F, L>& layer, Rect src, Rect clip, const double* h, int a,
                    bool nearest, const ToneT<F>* tone)
{
    typename CoverRowsT<F, L>::Op o;
    double inv[9];
    src = src.intersect(layer.rect());
    if (a <= 0 || src.empty() || !mat3_invert(h, inv) || !homography_fx(inv, o.hf))
        return;
    Rect b = homography_bounds(h, src).intersect(clip).intersect(c.r);
    if (b.empty())
        return;
    o.s = layer;
    o.at = src;
    o.hom = true;
    o.near = nearest;
    o.tone = tone;
    o.a = std::min(a, 256);
    o.xa = b.x0;
    o.xb = b.x1;
    o.ya = b.y0;
    o.yb = b.y1;
    o.ax = b.x0 & ~(kHomSpan - 1);
    size_t n = (size_t)(b.x1 - o.ax);
    if (c.hu.size() < n) {
        c.hu.resize(n);
        c.hv.resize(n);
    }
    c.ops.push_back(o);
}

template <class F, class L>
void cover_rows_over(CoverRowsT<F, L>& c, const SurfaceT<F, L>& layer, Rect src, Rect clip, const double* h, int a,
                     const ToneT<F>* tone, bool smooth)
{
    if constexpr (!std::is_same_v<F, X888>)
        if (!smooth) {
            cover_rows_hom(c, layer, src, clip, h, a, true, tone);
            return;
        }
    typename CoverRowsT<F, L>::Op o;
    double inv[9];
    src = src.intersect(layer.rect());
    if (a <= 0 || src.empty() || !mat3_invert(h, inv))
        return;
    Rect b = homography_bounds(h, src).intersect(clip).intersect(c.r);
    if (b.empty())
        return;
    o.s = layer;
    o.at = src;
    o.affine = true;
    o.over = true;
    o.tone = tone;
    o.xa = b.x0;
    o.xb = b.x1;
    o.ya = b.y0;
    o.yb = b.y1;
    o.a = std::min(a, 256);
    std::copy(inv, inv + 6, o.back);
    o.du = std::llround(inv[0] * 65536);
    o.dv = std::llround(inv[3] * 65536);
    if (smooth) {
        smooth_affine(c, o, inv);
        smooth_ring(c, o);
    }
    shot_tmp(c);
    c.ops.push_back(o);
}

template <class F, class L>
void mix_homography(CoverRowsT<F, L>& c, const SurfaceT<F, L>& layer, Rect src, const SurfaceT<F, L>& dst, Rect clip,
                    const double* h, int a, bool nearest, const ToneT<F>* tone)
{
    prof::Scope ps(prof::BlendScaled);
    cover_rows_begin(c, dst, clip);
    if (nearest ? h[6] == 0 && h[7] == 0 && h[8] == 1 : affine_smooth(h))
        cover_rows_over(c, layer, src, clip, h, a, tone, !nearest);
    else
        cover_rows_hom(c, layer, src, clip, h, a, nearest, tone);
    cover_rows_run(c);
}

template <class F, class L>
void mix_scaled_rect(CoverRowsT<F, L>& c, const SurfaceT<F, L>& layer, Rect src, const SurfaceT<F, L>& dst, Rect clip,
                     fx scale, fx tx, fx ty, int a, bool smooth, const ToneT<F>* tone)
{
    prof::Scope ps(prof::BlendScaled);
    cover_rows_begin(c, dst, clip);
    cover_rows_mix(c, layer, src, clip, scale, tx, ty, a, smooth, tone);
    cover_rows_run(c);
}

template <class F, class L> void cover_rows_run(CoverRowsT<F, L>& c)
{
    if (c.ops.empty())
        return;
    int y0 = c.ops[0].ya, y1 = c.ops[0].yb;
    for (const auto& o : c.ops) {
        y0 = std::min(y0, o.ya);
        y1 = std::max(y1, o.yb);
    }
    for (int y = y0; y < y1; y++) {
        cover_rows_draw(c, y);
        cover_rows_put(c, y);
    }
}

template <class F, class L> typename F::T* cover_rows_draw(CoverRowsT<F, L>& c, int y)
{
    using T = typename F::T;
    using Op = typename CoverRowsT<F, L>::Op;
    T* row = c.row.data();
    Rect r = c.r;
    auto span = [](Op& o, int y, int& xa, int& xb, int64_t& u, int64_t& v) {
        if (o.next_y != y)
            return affine_span(o.at, y, o.back, xa, xb, u, v);
        xa = o.next_a;
        xb = o.next_b;
        u = o.next_u;
        v = o.next_v;
        return o.next_ok;
    };
    auto ahead = [](Op& o, int y) {
        o.next_y = y + 1;
        o.next_a = o.xa;
        o.next_b = o.xb;
        o.next_ok = y + 1 < o.yb && affine_span(o.at, y + 1, o.back, o.next_a, o.next_b, o.next_u, o.next_v);
        if (o.next_ok)
            affine_ahead(o.s, o.at, o.next_a, o.next_b, o.next_u, o.next_v, o.du, o.dv);
    };
    auto* g = c.ops.empty() ? nullptr : &c.ops[0];
    int ga = r.x0, gb = r.x0;
    int64_t gu = 0, gv = 0;
    bool spanned = g && g->affine && !g->over && y >= g->ya && y < g->yb;
    if (spanned) {
        ga = std::max(g->xa, r.x0);
        gb = std::min(g->xb, r.x1);
        if (!span(*g, y, ga, gb, gu, gv))
            ga = gb = r.x0;
    }
    if (ga < gb) {
        std::copy(c.dst.row(y) + r.x0, c.dst.row(y) + ga, row + r.x0);
        std::copy(c.dst.row(y) + gb, c.dst.row(y) + r.x1, row + gb);
    } else if (!g || !(g->copy || (g->mix && g->a >= 256)) || y < g->ya || y >= g->yb || g->xa > r.x0 ||
               g->xb < r.x1) {
        std::copy(c.dst.row(y) + r.x0, c.dst.row(y) + r.x1, row + r.x0);
    }
    for (auto& o : c.ops) {
        if (y < o.ya || y >= o.yb)
            continue;
        if (o.fill) {
            T* d = row + o.xa;
            int n = o.xb - o.xa;
            if (o.a >= 256) {
                std::fill(d, d + n, o.v);
            } else if constexpr (std::is_same_v<F, R565>) {
                Blend565 k(o.v, o.a);
                k.span(d, d, n);
            } else {
                for (int x = 0; x < n; x++)
                    d[x] = F::blend(d[x], o.v, o.a);
            }
            continue;
        }
        if (o.smooth) {
            int xa = o.xa, xb = o.xb;
            int64_t u = 0, v = 0;
            if (o.affine && &o == g && spanned) {
                xa = ga;
                xb = gb;
                v = gv;
            } else if (o.affine && !affine_span(o.at, y, o.back, xa, xb, u, v)) {
                continue;
            }
            if (xa < xb)
                smooth_draw(c, o, y, row, xa, xb, v);
            continue;
        }
        if constexpr (std::is_same_v<F, X888>) {
            if (o.affine && o.over) {
                T* t = c.tmp.data();
                int xa = o.xa, xb = o.xb;
                int64_t u = 0, v = 0;
                bool in = span(o, y, xa, xb, u, v);
                ahead(o, y);
                if (!in)
                    continue;
                affine_copy(o.s, o.at, t, xa, xb, u, v, o.du, o.dv);
                if (o.tone)
                    tone_span<F>(t + xa, xb - xa, *o.tone);
                if (o.a >= 256)
                    copy_px(row + xa, t + xa, xb - xa);
                else
                    kern::mix_span(row + xa, t + xa, o.a, xb - xa);
                continue;
            }
        }
        if (o.affine) {
            if (&o == g && spanned) {
                ahead(o, y);
                affine_put(o.s, o.at, row, ga, gb, gu, gv, o.du, o.dv, o.v, o.a, o.tone);
                continue;
            }
            int xa = o.xa, xb = o.xb;
            int64_t u = 0, v = 0;
            bool in = span(o, y, xa, xb, u, v);
            ahead(o, y);
            if (in)
                affine_put(o.s, o.at, row, xa, xb, u, v, o.du, o.dv, o.v, o.a, o.tone);
            continue;
        }
        if (o.hom && o.tone) {
            const ToneT<F>& tn = *o.tone;
            hom_span_row<F>(o.hf, o.at, y, o.ax, o.xa, o.xb - o.ax, row + o.ax, o.near, o.a, c.hu.data(), c.hv.data(),
                            [&](int x, int v) -> uint32_t { return F::unpack(o.s.at(x, v)); },
                            [&](T v) { return tn(v); });
            continue;
        }
        if (o.hom) {
            hom_span_row<F>(o.hf, o.at, y, o.ax, o.xa, o.xb - o.ax, row + o.ax, o.near, o.a, c.hu.data(), c.hv.data(),
                            [&](int x, int v) -> uint32_t { return F::unpack(o.s.at(x, v)); }, [](T v) { return v; });
            continue;
        }
        const int* sx = c.taps.data() + o.sx;
        int j = c.taps[o.sy + (size_t)(y - o.ya)], n = o.xb - o.xa;
        T* d = row + o.xa;
        if (o.mix) {
            mix_row(c, o, y, j);
            continue;
        }
        if (!o.copy) {
            CoverPx<F> px{o.v, o.a, o.motion, o.dither};
            size_t at = o.s.index(0, j);
            const T* l = o.mask ? nullptr : o.s.px + at;
            const uint8_t* m = o.mask ? o.mask + at : nullptr;
            int16_t* tab = c.tabs.data() + o.tab;
            bool fresh = j != o.last;
            o.last = j;
            uint8_t th[4];
            const uint8_t* t = nullptr;
            if (px.dithers()) {
                dither_row(th, o.xa, y);
                t = th;
            }
            if (!o.runs) {
                cover_span(d, l, m, sx, 0, n, tab, o.hold, fresh, px, t);
                continue;
            }
            const int* inv = c.taps.data() + o.inv;
            const uint16_t* u = o.runs->x.data();
            int lo = sx[0], hi = sx[n - 1] + 1;
            for (uint32_t k = o.runs->at[(size_t)j]; k < o.runs->at[(size_t)j + 1] && u[k] < hi; k += 2) {
                int u0 = std::max<int>(u[k], lo), u1 = std::min<int>(u[k + 1], hi);
                if (u0 < u1)
                    cover_span<F, std::is_same_v<F, X888>>(d, l, m, sx, inv[u0 - lo], inv[u1 - lo], tab, o.hold,
                                                           fresh, px, t);
            }
            continue;
        }
        T* held = c.held.data() + o.keep;
        if (o.hold && j == o.last) {
            std::memcpy(d, held, (size_t)n * sizeof(T));
            continue;
        }
        const T* sr = o.s.row(j);
        [[maybe_unused]] const T* nr = rows_ahead(c, o, y, j, sx, 4 * o.quads, n);
        auto gather = [&] {
            int x = 0;
#if defined(__aarch64__)
            if constexpr (std::is_same_v<F, X888>)
                x = gather_quads(d, sr, nr, sx, c.lanes.data() + o.lane, o.quads);
#endif
            for (; x + 4 <= n; x += 4) {
                T p0 = sr[sx[x]], p1 = sr[sx[x + 1]], p2 = sr[sx[x + 2]], p3 = sr[sx[x + 3]];
                d[x] = p0;
                d[x + 1] = p1;
                d[x + 2] = p2;
                d[x + 3] = p3;
            }
            for (; x < n; x++)
                d[x] = sr[sx[x]];
        };
        if constexpr (std::is_same_v<F, X888>) {
            if (o.gather)
                gather();
            else
                copy_tap_runs(d, sr, c.spans.data() + o.span, o.nspan);
            if (o.tone)
                tone_span<F>(d, n, *o.tone);
        } else if (o.tone) {
            tone_tap_runs(d, sr, c.spans.data() + o.span, o.nspan, *o.tone);
        } else if (o.gather) {
            gather();
        } else {
            copy_tap_runs(d, sr, c.spans.data() + o.span, o.nspan);
        }
        if (o.a < 256)
            fade_span<F>(d, o.v, o.a, n);
        o.last = -1;
        if (o.hold && y + 1 < o.yb && c.taps[o.sy + (size_t)(y + 1 - o.ya)] == j) {
            std::memcpy(held, d, (size_t)n * sizeof(T));
            o.last = j;
        }
    }
    return row;
}

template <class F, class L> void cover_rows_put(CoverRowsT<F, L>& c, int y)
{
    stream_px(c.dst.row(y) + c.r.x0, c.row.data() + c.r.x0, c.r.x1 - c.r.x0);
}

template <class F, class L>
void blend_scaled(const SurfaceT<F, L>& layer, const SurfaceT<F, L>& dst, fx scale, int cx, int cy, uint32_t bg,
                  int a, bool motion)
{
    prof::Scope ps(prof::BlendScaled);
    blend_scaled_impl(layer, nullptr, dst, scale, cx, cy, bg, a, motion);
}

template <class F, class L>
void blend_scaled(const SurfaceT<F, L>& layer, const uint8_t* mask, const SurfaceT<F, L>& dst, fx scale, int cx,
                  int cy, uint32_t ground, int a, bool motion)
{
    prof::Scope ps(prof::BlendScaled);
    blend_scaled_impl(layer, mask, dst, scale, cx, cy, ground, a, motion);
}

template <class F, class L>
void blend_scaled_rect(const SurfaceT<F, L>& layer, const uint8_t* mask, Rect src, const SurfaceT<F, L>& dst, Rect clip,
                       fx scale, fx tx, fx ty, uint32_t ground, int a, bool motion, bool keyed, const MapsForms* forms,
                       uint32_t under, int mix)
{
    prof::Scope ps(prof::BlendScaledRect);
    rect_impl(layer, mask, src, dst, clip, scale, tx, ty, ground, a, motion, keyed, forms, under, mix);
}

template <class F, class L>
void scrim_scaled(const SurfaceT<F, L>& page, const SurfaceT<F, L>& layer, const SurfaceT<F, L>& dst, uint32_t color,
                  int scrim_a, fx scale, int cx, int cy, uint32_t bg, int a, bool motion)
{
    scrim(page, dst, color, scrim_a, motion);
    blend_scaled(layer, dst, scale, cx, cy, bg, a, motion);
}

template <class F, class L>
void scrim_scaled(const SurfaceT<F, L>& page, const SurfaceT<F, L>& layer, const uint8_t* mask,
                  const SurfaceT<F, L>& dst, uint32_t color, int scrim_a, fx scale, int cx, int cy, uint32_t ground,
                  int a, bool motion)
{
    if constexpr (!std::is_same_v<F, R565>) {
        scrim(page, dst, color, scrim_a, motion);
        blend_scaled(layer, mask, dst, scale, cx, cy, ground, a, motion);
    } else {
        prof::Scope ps(prof::ScrimScaled);
        scrim_scaled_impl(page, layer, mask, dst, color, scrim_a, scale, cx, cy, ground, a, motion);
    }
}

template <class F, class L>
void blend_scaled_premul(const SurfaceT<F, L>& layer, const uint8_t* alpha, const SurfaceT<F, L>& dst, fx scale, int cx,
                         int cy, int a)
{
    prof::Scope ps(prof::BlendScaledPremul);
    if (a <= 0 || scale <= 0)
        return;
    if constexpr (std::is_same_v<L, Rot>) {
        int64_t inv = ((int64_t)kOne << kFxBits) / scale;
        Taps src_col(dst.h);
        for (int y = 0; y < dst.h; y++) {
            int sy = cy + (int)(((int64_t)(y - cy) * inv + kHalf) >> kFxBits);
            src_col[y] = sy >= 0 && sy < layer.h ? sy : -1;
        }
        for (int x = 0; x < dst.w; x++) {
            int sx = cx + (int)(((int64_t)(x - cx) * inv + kHalf) >> kFxBits);
            if (sx < 0 || sx >= layer.w)
                continue;
            int sr = layer.w - 1 - sx;
            const uint32_t* s = layer.mem_row(sr);
            const uint8_t* al = alpha + (size_t)sr * layer.stride;
            uint32_t* row = dst.mem_row(dst.w - 1 - x);
            for (int y = 0; y < dst.h; y++) {
                int sc = src_col[y];
                if (sc < 0 || !al[sc])
                    continue;
                row[y] = premul888(row[y], s[sc], al[sc], a);
            }
        }
    } else {
        premul_impl<F, L>(nullptr, nullptr, 0, layer, alpha, dst, scale, cx, cy, a, false);
    }
}

template <class F, class L>
void mix_scaled_premul(const SurfaceT<F, L>& under, const SurfaceT<F, L>& over, int mix_a, const SurfaceT<F, L>& layer,
                       const uint8_t* alpha, const SurfaceT<F, L>& dst, fx scale, int cx, int cy, int a, bool motion)
{
    prof::Scope ps(prof::MixScaledPremul);
    if constexpr (std::is_same_v<L, Rot>) {
        mix(under, over, dst, mix_a);
        blend_scaled_premul(layer, alpha, dst, scale, cx, cy, a);
    } else {
        premul_impl<F, L>(&under, &over, mix_a, layer, alpha, dst, scale, cx, cy, a, motion);
    }
}

template <class F, class L>
void precompose_premul(const SurfaceT<F, L>& under, const SurfaceT<F, L>& layer, const uint8_t* alpha,
                       const SurfaceT<F, L>& dst, Rect band)
{
    prof::Scope ps(prof::BlendScaledPremul);
    Rect b = band.intersect(dst.rect()).intersect(layer.rect());
    if (b.empty())
        return;
    if constexpr (std::is_same_v<L, Rot>) {
        for (int y = b.y0; y < b.y1; y++)
            for (int x = b.x0; x < b.x1; x++) {
                size_t i = layer.index(x, y);
                int m = alpha[i];
                uint32_t u = under.at(x, y);
                dst.at(x, y) = m >= 255 ? layer.at(x, y) : m ? premul888(u, layer.at(x, y), m, 256) : u;
            }
    } else {
        using T = typename F::T;
        for (int y = b.y0; y < b.y1; y++) {
            const T* u = under.row(y);
            const T* l = layer.row(y);
            const uint8_t* al = alpha + layer.index(0, y);
            T* d = dst.row(y);
            auto px = [&](int x) -> T {
                int m = al[x];
                if constexpr (std::is_same_v<F, R565>)
                    return m >= 255 ? l[x] : m ? premul565(u[x], l[x], m, 256 - (uint32_t)(m + 1), 256) : u[x];
                else
                    return m >= 255 ? l[x] : m ? premul888(u[x], l[x], m, 256) : u[x];
            };
            if constexpr (std::is_same_v<F, R565>)
                pair_span(d, b.x0, b.x1, px);
            else
                for (int x = b.x0; x < b.x1; x++)
                    d[x] = px(x);
        }
    }
}

template <class F, class L>
void mix_scaled(const SurfaceT<F, L>& page, const SurfaceT<F, L>& q, const SurfaceT<F, L>& dst, int a, fx scale,
                int cx, int cy, bool motion)
{
    prof::Scope ps(prof::Mix);
    using T = typename F::T;
    a = std::clamp(a, 0, 256);
    bool on = a > 0 && scale > 0;
    int64_t inv = on ? ((int64_t)kOne << kFxBits) / scale : kOne;
    Taps src_x(dst.w);
    int x0 = dst.w, x1 = dst.w;
    if (on)
        for (int x = 0; x < dst.w; x++) {
            int sx = unscale(x, cx, inv);
            src_x[x] = sx >= 0 && sx < q.w ? sx : -1;
            if (src_x[x] >= 0) {
                x0 = std::min(x0, x);
                x1 = x + 1;
            }
        }
    if constexpr (std::is_same_v<L, Rot>) {
        for (int y = 0; y < dst.h; y++) {
            int sy = on ? unscale(y, cy, inv) : -1;
            bool in = sy >= 0 && sy < q.h;
            for (int x = 0; x < dst.w; x++) {
                T p = page.at(x, y);
                if (in && x >= x0 && x < x1) {
                    T v = q.at(src_x[x], sy);
                    p = a >= 256 ? v : F::blend(p, v, a);
                }
                dst.at(x, y) = p;
            }
        }
    } else if constexpr (std::is_same_v<F, R565>) {
        if (a >= 256)
            mix_scaled565<0>(page, q, dst, 0, on, src_x.p, x0, x1, inv, cy);
        else if (motion)
            mix_scaled565<1>(page, q, dst, alpha5(a), on, src_x.p, x0, x1, inv, cy);
        else
            mix_scaled565<2>(page, q, dst, a, on, src_x.p, x0, x1, inv, cy);
    } else {
        auto run = [&](auto px) {
            for (int y = 0; y < dst.h; y++) {
                const T* s = page.row(y);
                T* d = dst.row(y);
                int sy = on ? unscale(y, cy, inv) : -1;
                if (sy < 0 || sy >= q.h) {
                    if (s != d)
                        copy_px(d, s, dst.w);
                    continue;
                }
                const T* l = q.row(sy);
                if (s != d) {
                    copy_px(d, s, x0);
                    copy_px(d + x1, s + x1, dst.w - x1);
                }
                for (int x = x0; x < x1; x++)
                    d[x] = px(s[x], l[src_x[x]]);
            }
        };
        if (a >= 256)
            run([](T, T v) { return v; });
        else
            run([a](T p, T v) { return F::blend(p, v, a); });
    }
}

template <class F, class L>
void mix(const SurfaceT<F, L>& under, const SurfaceT<F, L>& over, const SurfaceT<F, L>& dst, int a, bool motion)
{
    prof::Scope ps(prof::Mix);
    if constexpr (std::is_same_v<L, Rot>) {
        for (int r = 0; r < dst.w; r++) {
            const uint32_t* u = under.mem_row(r);
            const uint32_t* o = over.mem_row(r);
            uint32_t* d = dst.mem_row(r);
            if (a <= 0)
                copy_px(d, u, dst.h);
            else if (a >= 256)
                copy_px(d, o, dst.h);
            else
                for (int j = 0; j < dst.h; j++)
                    d[j] = blend_px(u[j], o[j], a);
        }
    } else {
        using T = typename F::T;
        int k = alpha5(a);
        for (int y = 0; y < dst.h; y++) {
            const T* u = under.row(y);
            const T* o = over.row(y);
            T* d = dst.row(y);
            if (a <= 0)
                copy_px(d, u, dst.w);
            else if (a >= 256)
                copy_px(d, o, dst.w);
            else if constexpr (std::is_same_v<F, R565>) {
                if (motion)
                    for (int x = 0; x < dst.w; x++)
                        d[x] = lerp565(u[x], o[x], k);
                else
                    for (int x = 0; x < dst.w; x++)
                        d[x] = blend565(u[x], o[x], a);
            } else
                for (int x = 0; x < dst.w; x++)
                    d[x] = F::blend(u[x], o[x], a);
        }
    }
}

namespace {

void band565(Blend565& k, uint16_t* d, const uint16_t* s, int n, int sx, int lw)
{
    if (!(((uintptr_t)d ^ (uintptr_t)s) & 2)) {
        k.span(d, s, n);
        return;
    }
    Blend565 c = k;
    int i = 0;
    if ((uintptr_t)d & 2)
        d[i++] = c.one(s[0]);
    if (i + 1 < n && sx + i < 1) {
        *(PixPair*)(d + i) = (uint32_t)c.one(s[i]) | (uint32_t)c.one(s[i + 1]) << 16;
        i += 2;
    }
    if (i + 1 < n && sx + i + 2 < lw) {
        uint32_t w0 = *(const PixPair*)(s + i - 1);
        for (; i + 1 < n && sx + i + 2 < lw; i += 2) {
            uint32_t w1 = *(const PixPair*)(s + i + 1);
            uint32_t w = w0 >> 16 | w1 << 16;
            if (w != c.lw) {
                c.lw = w;
                c.lr = c.pair(w);
            }
            *(PixPair*)(d + i) = c.lr;
            w0 = w1;
        }
    }
    for (; i < n; i++)
        d[i] = c.one(s[i]);
    k.lw = c.lw;
    k.lr = c.lr;
}

}

template <class F, class L>
PaneExtent pane_extent(const SurfaceT<F, L>& layer, int y, typename F::T g)
{
    using T = typename F::T;
    if constexpr (std::is_same_v<L, Rot>) {
        (void)y;
        (void)g;
        return {0, (uint16_t)layer.w};
    } else {
        const T* p = layer.row(y);
        int x0 = 0, x1 = layer.w;
        if constexpr (std::is_same_v<T, uint16_t>) {
            uint32_t gw = (uint32_t)g * 0x10001u;
            if (x0 < x1 && ((uintptr_t)p & 2) && p[0] == g)
                x0 = 1;
            if (!((uintptr_t)(p + x0) & 2))
                while (x0 + 1 < x1 && *(const PixPair*)(p + x0) == gw)
                    x0 += 2;
        }
        while (x0 < x1 && p[x0] == g)
            x0++;
        if constexpr (std::is_same_v<T, uint16_t>) {
            uint32_t gw = (uint32_t)g * 0x10001u;
            if (x1 > x0 && ((uintptr_t)(p + x1) & 2) && p[x1 - 1] == g)
                x1--;
            if (!((uintptr_t)(p + x1) & 2))
                while (x1 - 2 >= x0 && *(const PixPair*)(p + x1 - 2) == gw)
                    x1 -= 2;
        }
        while (x1 > x0 && p[x1 - 1] == g)
            x1--;
        return {(uint16_t)x0, (uint16_t)x1};
    }
}

template <class F, class L>
void blend_band(const SurfaceT<F, L>& layer, const SurfaceT<F, L>& dst, Rect b, int dx, int a,
                const typename F::T* g, const PaneExtent* ext)
{
    prof::Scope ps(prof::BlendBand);
    b = b.intersect(dst.rect());
    if (b.empty() || a <= 0)
        return;
    if constexpr (std::is_same_v<L, Rot>) {
        (void)g;
        (void)ext;
        for (int x = b.x0; x < b.x1; x++) {
            int sx = x - dx;
            if (sx < 0 || sx >= layer.w)
                continue;
            const uint32_t* s = layer.mem_row(layer.w - 1 - sx);
            uint32_t* d = dst.mem_row(dst.w - 1 - x);
            if (a >= 256) {
                copy_px(d + b.y0, s + b.y0, b.y1 - b.y0);
                continue;
            }
            for (int y = b.y0; y < b.y1; y++)
                d[y] = blend_px(d[y], s[y], a);
        }
    } else {
        using T = typename F::T;
        int x0 = std::max(b.x0, dx), x1 = std::min(b.x1, layer.w + dx);
        if (x1 <= x0)
            return;
        if (!g) {
            for (int y = b.y0; y < b.y1; y++) {
                const T* s = layer.row(y) + x0 - dx;
                T* d = dst.row(y) + x0;
                if (a >= 256)
                    copy_px(d, s, x1 - x0);
                else
                    for (int i = 0; i < x1 - x0; i++)
                        d[i] = F::blend(d[i], s[i], a);
            }
            return;
        }
        auto rows = [&](auto blend) {
            for (int y = b.y0; y < b.y1; y++) {
                int lo = x0, hi = x1;
                if (ext) {
                    lo = std::max(lo, ext[y].x0 + dx);
                    hi = std::min(hi, ext[y].x1 + dx);
                    if (hi <= lo)
                        continue;
                }
                const T* s = layer.row(y) + lo - dx;
                T* d = dst.row(y) + lo;
                if (a >= 256)
                    copy_px(d, s, hi - lo);
                else
                    blend(y, d, s, lo - dx, hi - lo);
            }
        };
        if constexpr (std::is_same_v<F, R565>) {
            uint16_t gk = g[b.y0];
            Blend565 k(gk, 256 - a);
            rows([&](int y, uint16_t* d, const uint16_t* s, int sx, int n) {
                if (g[y] != gk) {
                    gk = g[y];
                    k = Blend565(gk, 256 - a);
                }
                band565(k, d, s, n, sx, layer.w);
            });
        } else {
            rows([&](int y, T* d, const T* s, int, int n) {
                T gy = g[y], ls = s[0], lr = F::blend(gy, ls, a);
                for (int i = 0; i < n; i++) {
                    if (s[i] != ls) {
                        ls = s[i];
                        lr = F::blend(gy, ls, a);
                    }
                    d[i] = lr;
                }
            });
        }
    }
}

#define FD_COMPOSE(F, L)                                                                                              \
    template void scrim<F, L>(const SurfaceT<F, L>&, const SurfaceT<F, L>&, uint32_t, int, bool);                     \
    template void scrim<F, L>(const SurfaceT<F, L>&, const SurfaceT<F, L>&, Rect, uint32_t, int, bool);               \
    template void blend_shifted<F, L>(const SurfaceT<F, L>&, const SurfaceT<F, L>&, Rect, int, int, bool);            \
    template void scrim_shifted<F, L>(const SurfaceT<F, L>&, const SurfaceT<F, L>&, const SurfaceT<F, L>&, uint32_t,  \
                                      int, Rect, int, int, bool, const PageShift<F, L>&);                             \
    template void coverage_scaled<F, L>(const SurfaceT<F, L>&, const uint8_t*, const SurfaceT<F, L>&, Rect, fx, int,  \
                                        int, uint32_t, int, bool);                                                    \
    template void blend_scaled<F, L>(const SurfaceT<F, L>&, const uint8_t*, const SurfaceT<F, L>&, fx, int, int,      \
                                     uint32_t, int, bool);                                                            \
    template void blend_scaled_rect<F, L>(const SurfaceT<F, L>&, const uint8_t*, Rect, const SurfaceT<F, L>&, Rect,   \
                                          fx, fx, fx, uint32_t, int, bool, bool, const MapsForms*, uint32_t, int);    \
    template void scrim_scaled<F, L>(const SurfaceT<F, L>&, const SurfaceT<F, L>&, const uint8_t*,                    \
                                     const SurfaceT<F, L>&, uint32_t, int, fx, int, int, uint32_t, int, bool);        \
    template void blend_scaled_premul<F, L>(const SurfaceT<F, L>&, const uint8_t*, const SurfaceT<F, L>&, fx, int,    \
                                            int, int);                                                                \
    template void mix_scaled_premul<F, L>(const SurfaceT<F, L>&, const SurfaceT<F, L>&, int, const SurfaceT<F, L>&,   \
                                          const uint8_t*, const SurfaceT<F, L>&, fx, int, int, int, bool);            \
    template void mix<F, L>(const SurfaceT<F, L>&, const SurfaceT<F, L>&, const SurfaceT<F, L>&, int, bool);          \
    template void precompose_premul<F, L>(const SurfaceT<F, L>&, const SurfaceT<F, L>&, const uint8_t*,               \
                                          const SurfaceT<F, L>&, Rect);                                               \
    template void mix_scaled<F, L>(const SurfaceT<F, L>&, const SurfaceT<F, L>&, const SurfaceT<F, L>&, int, fx, int, \
                                   int, bool);                                                                        \
    template void blend_band<F, L>(const SurfaceT<F, L>&, const SurfaceT<F, L>&, Rect, int, int, const F::T*,         \
                                   const PaneExtent*);                                                                \
    template PaneExtent pane_extent<F, L>(const SurfaceT<F, L>&, int, F::T);                                          \
    template void scrim_shifted_rows<F, L>(const SurfaceT<F, L>&, const SurfaceT<F, L>&, const SurfaceT<F, L>&,       \
                                           uint32_t, int, Rect, int, int, int, int, const PageShift<F, L>&);          \
    template void scrim_coverage_rows<F, L>(const SurfaceT<F, L>&, const SurfaceT<F, L>&, const SurfaceT<F, L>&,      \
                                            uint32_t, int, Rect, fx, int, int, uint32_t, int, int, int);              \
    template void blend_scaled_maps<F, L>(const SurfaceT<F, L>&, const uint8_t*, Rect, const SurfaceT<F, L>&, Rect,   \
                                          const int*, const int*, uint32_t, int, bool, const MapsForms*);             \
    template void copy_scaled_toward<F, L>(const SurfaceT<F, L>&, Rect, const SurfaceT<F, L>&, Rect, fx, fx, fx,      \
                                           uint32_t, int, const ToneT<F>*);                                           \
    template void coverage_rect<F, L>(const SurfaceT<F, L>&, const uint8_t*, Rect, const SurfaceT<F, L>&, Rect, fx,   \
                                      fx, fx, uint32_t, int, bool, bool);

#define FD_COMPOSE_KEYED(F, L)                                                                                        \
    template void coverage_scaled<F, L>(const SurfaceT<F, L>&, const SurfaceT<F, L>&, Rect, fx, int, int, uint32_t,   \
                                        int, bool);                                                                   \
    template void blend_scaled<F, L>(const SurfaceT<F, L>&, const SurfaceT<F, L>&, fx, int, int, uint32_t, int,       \
                                     bool);                                                                           \
    template void scrim_scaled<F, L>(const SurfaceT<F, L>&, const SurfaceT<F, L>&, const SurfaceT<F, L>&, uint32_t,   \
                                     int, fx, int, int, uint32_t, int, bool);

FD_COMPOSE(X888, Rot)
FD_COMPOSE(X888, Rows)
FD_COMPOSE(R565, Rows)
FD_COMPOSE_KEYED(X888, Rot)
FD_COMPOSE_KEYED(X888, Rows)
FD_COMPOSE_KEYED(R565, Rows)

#define FD_COMPOSE_ROWS(F, L)                                                                                         \
    template void coverage_homography<F, L>(const SurfaceT<F, L>&, const uint8_t*, const SurfaceT<F, L>&, Rect,       \
                                            const double*, uint32_t, int, bool, bool);                              \
    template void coverage_homography<F, L>(const SurfaceT<F, L>&, const uint8_t*, const SurfaceT<F, L>&, Rect, Rect, \
                                            const double*, uint32_t, int, bool, bool);                              \
    template void image_homography<F, L>(const ImageT<F, L>&, Rect, const SurfaceT<F, L>&, Rect, const double*, bool); \
    template void image_homography<F, L>(const SurfaceT<F, L>&, Rect, const SurfaceT<F, L>&, Rect, const double*,     \
                                         bool);                                                                       \
    template void blend_scaled_linear<F, L>(const SurfaceT<F, L>&, const uint8_t*, Rect, const SurfaceT<F, L>&, Rect, \
                                            fx, fx, fx, uint32_t, bool, int, LinearScratch&, const InkRowsT<F, L>*,   \
                                            const F::T*, const uint8_t*);                                             \
    template void ink_rows_build<F, L>(InkRowsT<F, L>&, const SurfaceT<F, L>&, const uint8_t*, uint32_t, uint32_t,    \
                                       int, int);                                                                     \
    template bool fuse_rows<F, L>(const RowSet<F, L>&, const RowSet<F, L>&, const SurfaceT<F, L>&, Rect,              \
                                  const F::T*, LinearScratch&);

#define FD_COMPOSE_PASS(F, L)                                                                                         \
    template void copy_affine_toward<F, L>(const SurfaceT<F, L>&, Rect, const SurfaceT<F, L>&, Rect, const double*,   \
                                           uint32_t, int, const ToneT<F>*);                                           \
    template void cover_rows_begin<F, L>(CoverRowsT<F, L>&, const SurfaceT<F, L>&, Rect);                             \
    template void cover_rows_copy<F, L>(CoverRowsT<F, L>&, const SurfaceT<F, L>&, Rect, Rect, fx, fx, fx, uint32_t,  \
                                        int, const ToneT<F>*, bool, uint32_t);                                        \
    template void cover_rows_add<F, L>(CoverRowsT<F, L>&, const SurfaceT<F, L>&, const uint8_t*, Rect, Rect, fx, fx,  \
                                       fx, uint32_t, int, bool, const CoverRuns*, bool);                              \
    template void cover_rows_mix<F, L>(CoverRowsT<F, L>&, const SurfaceT<F, L>&, Rect, Rect, fx, fx, fx, int, bool,  \
                                       const ToneT<F>*);                                                              \
    template void cover_rows_fill<F, L>(CoverRowsT<F, L>&, Rect, uint32_t, int);                                     \
    template void cover_rows_affine<F, L>(CoverRowsT<F, L>&, const SurfaceT<F, L>&, Rect, Rect, const double*,        \
                                          uint32_t, int, const ToneT<F>*, bool, uint32_t);                            \
    template void cover_rows_hom<F, L>(CoverRowsT<F, L>&, const SurfaceT<F, L>&, Rect, Rect, const double*, int,      \
                                       bool, const ToneT<F>*);                                                        \
    template void cover_rows_over<F, L>(CoverRowsT<F, L>&, const SurfaceT<F, L>&, Rect, Rect, const double*, int,     \
                                        const ToneT<F>*, bool);                                                       \
    template void mix_homography<F, L>(CoverRowsT<F, L>&, const SurfaceT<F, L>&, Rect, const SurfaceT<F, L>&, Rect,   \
                                       const double*, int, bool, const ToneT<F>*);                                    \
    template void mix_scaled_rect<F, L>(CoverRowsT<F, L>&, const SurfaceT<F, L>&, Rect, const SurfaceT<F, L>&, Rect,  \
                                        fx, fx, fx, int, bool, const ToneT<F>*);                                      \
    template F::T* cover_rows_draw<F, L>(CoverRowsT<F, L>&, int);                                                     \
    template void cover_rows_put<F, L>(CoverRowsT<F, L>&, int);                                                       \
    template void cover_rows_run<F, L>(CoverRowsT<F, L>&);

FD_COMPOSE_ROWS(X888, Rows)
FD_COMPOSE_ROWS(R565, Rows)
FD_COMPOSE_PASS(LiveF, Rows)

template GroundRunCount ground_run<X888, Rows>(const SurfaceT<X888, Rows>&, Rect, const GroundRunT<X888, Rows>&,
                                               const GroundBandT<X888, Rows>*);
template GroundRunCount ground_run<R565, Rows>(const SurfaceT<R565, Rows>&, Rect, const GroundRunT<R565, Rows>&,
                                               const GroundBandT<R565, Rows>*);

}
