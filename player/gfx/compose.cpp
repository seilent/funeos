#include "compose.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <new>
#include <type_traits>
#include <vector>

#if defined(__aarch64__)
#include <arm_neon.h>
#endif

#include "../core/prof.h"
#include "../ui/tokens.h"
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

struct Flat5Memo {
    uint32_t ok[8] = {}, xc[256];
    uint16_t v[256];
    uint8_t ib[256];
};

template <class F> struct MaskedPx;

template <> struct MaskedPx<R565> {
    uint32_t g;
    int a;
    bool q;
    Over5 o5;
    uint16_t b;
    uint32_t b8;
    const BaseTab* bt;
    Flat5Memo* fl = nullptr;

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
        if (!q)
            return over_ground(d, v, m, g, a);
        if (!fl || m >= 255 || d == o5.k)
            return o5(d, v, m);
        uint32_t bit = 1u << (m & 31);
        if (!(fl->ok[m >> 5] & bit) || fl->v[m] != v) {
            Flat5 f = flat5(v, m, o5.k, o5.a5);
            fl->ok[m >> 5] |= bit;
            fl->v[m] = v;
            fl->xc[m] = f.xc;
            fl->ib[m] = f.taken ? (uint8_t)f.ib : 255;
        }
        if (fl->ib[m] == 255)
            return over_ground5q(d, v, m, o5.k, o5.a5);
        Flat5 f;
        f.xc = fl->xc[m];
        f.ib = fl->ib[m];
        return over_flat5(d, f);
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
        const uint8_t* m = mask ? mask + layer.row_at(sy) : nullptr;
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

template <class F, class L>
void blend_scaled_impl(const SurfaceT<F, L>& layer, const uint8_t* mask, const SurfaceT<F, L>& dst, fx scale, int cx,
                       int cy, uint32_t bg, int a, bool motion)
{
    if (a <= 0 || scale <= 0)
        return;
    int64_t inv = ((int64_t)kOne << kFxBits) / scale;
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
        const uint8_t* m = mask ? mask + layer.row_at(sy) : nullptr;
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
    uint32_t r;
    if (mw == 0xFFFF) {
        r = lerp565_pair(dw, vw, (uint32_t)f.a5);
    } else {
        uint32_t lo = (mw & 0xFF) ? fade_px((uint16_t)dw, (uint16_t)vw, (int)(mw & 0xFF), f, px) : dw & 0xFFFF;
        uint32_t hi = (mw >> 8) ? fade_px((uint16_t)(dw >> 16), (uint16_t)(vw >> 16), (int)(mw >> 8), f, px) : dw >> 16;
        r = lo | hi << 16;
    }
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
            if constexpr (Mode == 1)
                *(PixPair*)(d + x) = lerp565_pair(dw, tex(x) | tex(x + 1) << 16, (uint32_t)a5);
            else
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

struct InkSegs {
    int* lo = nullptr;
    int* runs = nullptr;
    int* seg = nullptr;
    InkGroups* ig = nullptr;
    int xa = 0, xb = 0, e0 = 0, e1 = 0, lw = 0, ns = 0, seen = 0;
    long inked = 0;
    bool flat = false, scan = false, solid = false;
    uint32_t in = 0, sol = 0, skip = 0, builds = 0;

    void begin(const int* sx, int a, int b);
    void row(const uint8_t* m, int j);
    [[gnu::always_inline]] void put(int a, int b, int kind)
    {
        int x0 = lo[a - e0], x1 = lo[b - e0];
        if (x0 >= x1)
            return;
        seg[3 * ns] = x0;
        seg[3 * ns + 1] = x1;
        seg[3 * ns + 2] = kind;
        ns++;
        in += (uint32_t)(x1 - x0);
        sol += kind ? (uint32_t)(x1 - x0) : 0;
    }
};

[[gnu::section(".saverstart.segs_begin")]]
void InkSegs::begin(const int* sx, int a, int b)
{
    xa = a;
    xb = b;
    e0 = sx[xa];
    e1 = sx[xb - 1] + 1;
    flat = true;
    scan = e1 - e0 <= kMaxDim;
    for (int x = xa + 1; x < xb; x++) {
        flat = flat && sx[x] == sx[x - 1] + 1;
        scan = scan && sx[x] >= sx[x - 1];
    }
    if (scan)
        for (int e = e0, x = xa; e <= e1; e++) {
            while (x < xb && sx[x] < e)
                x++;
            lo[e - e0] = x;
        }
}

[[gnu::section(".saverstart.segs_row")]]
void InkSegs::row(const uint8_t* m, int j)
{
    int g0 = e0 >> 2, g1 = (e1 + 3) >> 2;
    ns = 0;
    in = sol = skip = 0;
    if (ig) {
        if (!ig->built[(size_t)j]) {
            ink_groups_row(*ig, j);
            builds++;
        }
        const uint32_t *ink = ig->ink(j), *full = ig->solid(j);
        int got = 0;
        for (int g = bit_next(ink, g0, g1, true); g < g1;) {
            int e = bit_next(ink, g, g1, false);
            got += e - g;
            for (int k = g; k < e;) {
                bool s = full[k >> 5] >> (k & 31) & 1;
                int n = bit_next(full, k, e, !s);
                put(std::max(4 * k, e0), std::min(4 * n, e1), solid && s ? 1 : 0);
                k = n;
            }
            g = bit_next(ink, e, g1, true);
        }
        skip = (uint32_t)(g1 - g0 - got);
    } else if (scan) {
        int nr = ink_groups<uint16_t>(nullptr, m, 0, e0, e1, lw, runs);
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
        skip = scan ? (uint32_t)(g1 - g0 - got) : 0;
    }
    if (!scan) {
        seg[0] = xa;
        seg[1] = xb;
        seg[2] = 0;
        ns = 1;
        in = (uint32_t)(xb - xa);
    }
}

template <class F, class Px>
void masked_rows(const SurfaceT<F, Rows>& layer, const uint8_t* mask, const SurfaceT<F, Rows>& dst, const int* sx,
                 const int* sy, int xa, int xb, int ya, int yb, Px px, const MapsForms* fm)
{
    using T = typename F::T;
    int ox = sx[xa] - xa, lo[kMaxDim + 1], runs[kMaxDim / 2 + 8], seg[3 * (kMaxDim / 4 + 8)];
    InkSegs ks;
    ks.lo = lo;
    ks.runs = runs;
    ks.seg = seg;
    ks.lw = layer.w;
    ks.solid = true;
    ks.begin(sx, xa, xb);
    ks.ig = fm && ks.scan ? fm->groups : nullptr;
    bool flat = ks.flat, rep = fm && fm->repeat;
    int ns = 0, last = INT32_MIN;
    MapsTally t;
    PairMemo c;
    auto solid = [&](auto* d, const auto* l, int x0, int x1) {
        if constexpr (std::is_same_v<F, R565>) {
            int a = px.a, a5 = px.o5.a5;
            if (a >= 256)
                flat ? solid565<0, true>(d, l, sx, ox, x0, x1, a, a5) : solid565<0, false>(d, l, sx, ox, x0, x1, a, a5);
            else if (px.q)
                flat ? solid565<1, true>(d, l, sx, ox, x0, x1, a, a5) : solid565<1, false>(d, l, sx, ox, x0, x1, a, a5);
            else
                flat ? solid565<2, true>(d, l, sx, ox, x0, x1, a, a5) : solid565<2, false>(d, l, sx, ox, x0, x1, a, a5);
        } else if (flat) {
            if (px.a >= 256)
                kern::copy_lines(d + x0, l + x0 + ox, x1 - x0);
            else
                kern::mix_span(d + x0, l + x0 + ox, px.a, x1 - x0);
        } else if (px.a >= 256) {
            for (int x = x0; x < x1; x++)
                d[x] = l[sx[x]];
        } else {
            for (int x = x0; x < x1; x++)
                d[x] = blend_px(d[x], l[sx[x]], px.a);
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
        const uint8_t* m = mask + layer.row_at(j);
        T* d = dst.row(y);
        if (j != last) {
            last = j;
            ks.row(m, j);
            ns = ks.ns;
        }
        bool twin = rep && ns && y + 1 < yb && sy[y + 1] == j && same(d, dst.row(y + 1));
        for (int k = 0; k < ns; k++) {
            if (seg[3 * k + 2]) {
                solid(d, l, seg[3 * k], seg[3 * k + 1]);
                continue;
            }
            span(d, l, m, seg[3 * k], seg[3 * k + 1]);
        }
        t.rows += ks.ig != nullptr;
        t.inked += ks.in;
        t.solid += ks.sol;
        t.mixed += ks.ig ? ks.in - ks.sol : 0;
        t.skipped += ks.skip;
        if (twin) {
            T* e = dst.row(y + 1);
            for (int k = 0; k < ns; k++)
                std::copy(d + seg[3 * k], d + seg[3 * k + 1], e + seg[3 * k]);
            t.repeat++;
            y++;
        }
    }
    t.builds = ks.builds;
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
              const MapsForms* fm = nullptr)
{
    using T = typename F::T;
    T key = F::pack(ground);
    uint32_t base = fm && fm->based ? fm->base : ground;
    BaseTab tab;
    if constexpr (std::is_same_v<F, R565>)
        if (mask && fm && fm->faint && motion && alpha5(a) == 0)
            return;
    if (mask) {
        MaskedPx<F> px(ground, a, motion, base, &tab);
        if constexpr (std::is_same_v<F, R565>) {
            Flat5Memo fl;
            px.fl = &fl;
            masked_rows(layer, mask, dst, sx, sy, xa, xb, ya, yb, px, fm);
        } else {
            masked_rows(layer, mask, dst, sx, sy, xa, xb, ya, yb, px, fm);
        }
        return;
    }
    auto run = [&](auto px) {
        for (int y = ya; y < yb; y++) {
            const T* l = layer.px + layer.row_at(sy[y]);
            T* d = dst.row(y);
            if constexpr (std::is_same_v<F, R565>)
                pair_span(d, xa, xb, [&](int x) { return px(d[x], l, sx[x]); });
            else
                for (int x = xa; x < xb; x++)
                    d[x] = px(d[x], l, sx[x]);
        }
    };
    if (!keyed) {
        run([&](T d, const T* l, int i) {
            T v = l[i];
            return a >= 256 ? v : F::blend(d, v, a);
        });
    } else {
        run([&](T d, const T* l, int i) {
            T v = l[i];
            return v == key ? d : a >= 256 ? v : F::blend(d, v, a);
        });
    }
}

template <class F, class L>
void rect_impl(const SurfaceT<F, L>& layer, const uint8_t* mask, Rect s, const SurfaceT<F, L>& dst, Rect c, fx scale,
               fx tx, fx ty, uint32_t ground, int a, bool motion, bool keyed, const MapsForms* fm)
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
    rect_run(layer, mask, dst, sx.p, sy.p, xa, xb, ya, yb, ground, std::min(a, 256), motion, keyed, fm);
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
    using Off = W;
    static constexpr int kGray = 0;
    static constexpr W kMask = 0x07E0F81Fu, kRound = 0x02008010u, kGuard = 0xF81F07E0u;
    static constexpr int kSh[3] = {11, 5, 0}, kTop[3] = {31, 63, 31}, kAt[3] = {11, 21, 0};
    static W spread(uint16_t p) { return spread565(p); }
    static uint16_t fold(W x) { return fold565(x); }
};

struct WideLanes {
    using W = uint64_t;
    using Off = W;
    static constexpr int kGray = 0;
    static constexpr W kMask = 0x00FF00FF00FFull, kRound = 0x001000100010ull, kGuard = ~0x00FF00FF00FFull;
    static constexpr int kSh[3] = {16, 8, 0}, kTop[3] = {255, 255, 255}, kAt[3] = {32, 16, 0};
    static W spread(uint32_t p) { return wide888(p); }
    static uint32_t fold(W x) { return narrow888(x); }
};

struct Pair888 {
    uint32_t rb, g;
};

struct SplitLanes {
    using W = uint32_t;
    using Off = Pair888;
    static constexpr int kGray = 1 << 30;
    static constexpr Pair888 kMask{0x00FF00FFu, 0x0000FF00u}, kRound{0x00100010u, 0x00001000u};
    static constexpr W kGuard = 0xFF000000u;
    static constexpr int kSh[3] = {16, 8, 0}, kTop[3] = {255, 255, 255}, kAt[3] = {16, 8, 0};
    static W spread(uint32_t p) { return p & 0x00FFFFFFu; }
    static uint32_t fold(W x) { return x; }
    static W shifted(W v, Off o)
    {
        uint32_t rb = (v & kMask.rb) + o.rb, g = (v & kMask.g) + o.g;
        return (rb & ~kMask.rb) | g >> 16 ? kGuard : rb | g;
    }
    static bool gray(const uint32_t* p, int n)
    {
        uint32_t odd = 0;
        for (int i = 0; i < n; i++)
            odd |= p[i] ^ p[i] >> 8;
        return !(odd & 0xFFFF);
    }
};

template <> struct Lanes<uint32_t> : std::conditional_t<kSplitLanes, SplitLanes, WideLanes> {};

template <class W> W lerp_w(W a, W b, int f, W mask, W half) { return ((a << 5) + (b - a) * (W)f + half) >> 5 & mask; }

inline uint32_t lerp_w(uint32_t a, uint32_t b, int f, Pair888 mask, Pair888 half)
{
    uint32_t rb = a & mask.rb, g = a & mask.g;
    rb = (rb + ((((b & mask.rb) - rb) * (uint32_t)f + half.rb) >> 5)) & mask.rb;
    g = (g + ((((b & mask.g) - g) * (uint32_t)f + half.g) >> 5)) & mask.g;
    return rb | g;
}

inline int lerp_gray(uint32_t a, uint32_t b, int f)
{
    int v = (int)(a & 0xFF);
    return v + ((((int)(b & 0xFF) - v) * f + 16) >> 5);
}

inline uint32_t gray888(int v) { return (uint32_t)v * 0x010101u; }

uint32_t rot16(uint32_t w) { return w >> 16 | w << 16; }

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

template <int Gray> void add_run(std::vector<int>& r, int a, int b)
{
    if ((a & ~Gray) >= b)
        return;
    if (!r.empty() && r.back() >= (a & ~Gray)) {
        r.back() = std::max(r.back(), b);
        if constexpr (Gray != 0)
            r[r.size() - 2] &= a | ~Gray;
        return;
    }
    r.push_back(a);
    r.push_back(b);
}

template <int Gray> void join_runs(const std::vector<int>& a, const std::vector<int>& b, std::vector<int>& out)
{
    out.clear();
    size_t i = 0, j = 0;
    while (i < a.size() || j < b.size()) {
        if (j >= b.size() || (i < a.size() && (a[i] & ~Gray) <= (b[j] & ~Gray))) {
            add_run<Gray>(out, a[i], a[i + 1]);
            i += 2;
        } else {
            add_run<Gray>(out, b[j], b[j + 1]);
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
    } else if constexpr (Lanes<typename F::T>::kGray != 0) {
        if (m >= 255)
            return Full ? c : blend_px(d, c, a);
        uint32_t w = kC8[m], krb = xk & 0xFF00FF, kg = xk & 0xFF00;
        uint32_t rb = (krb + ((((d & 0xFF00FF) - krb) * w + 0x800080u) >> 8)) & 0xFF00FF;
        uint32_t g = (kg + ((((d & 0xFF00) - kg) * w + 0x8000u) >> 8)) & 0xFF00;
        rb += (c & 0xFF00FF) - krb;
        g += (c & 0xFF00) - kg;
        if ((rb & 0xFF00FF00u) | g >> 16)
            return band_edge<F>(d, c, m, key, a, a5);
        return Full ? rb | g : blend_px(d, rb | g, a);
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
        int i0 = (u[k] & ~Ln::kGray) - s0, i1 = u[k + 1] - s0;
        if (!fy) {
            for (int i = i0; i < i1; i++) {
                V[i] = S0[i];
                Mv[i] = (uint16_t)((m0 ? m0[i] : Solid || S0[i] != kw ? 255 : 0) << 5);
            }
            continue;
        }
        int i = i0;
        if constexpr (Ln::kGray != 0)
            if (m0 && (u[k] & Ln::kGray)) {
                for (; i < i1; i++) {
                    V[i] = gray888(lerp_gray(S0[i], S1[i], fy));
                    Mv[i] = (uint16_t)((m0[i] << kLinFrac) + (m1[i] - m0[i]) * fy);
                }
                continue;
            }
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
        [[maybe_unused]] const bool gray = (u[k] & Ln::kGray) != 0;
        int x = lo[(u[k] & ~Ln::kGray) - s0], x1 = hi[u[k + 1] - s0];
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
            if constexpr (Ln::kGray != 0)
                if (gray && (Fr ? G : d[x]) == key) {
                    int v = lerp_gray(V[i0], V[i1], f), g = (int)(key & 0xFF);
                    d[x] = gray888(Full ? v : g + ((v - g) * a >> 8));
                    continue;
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
    sc.rows.resize((size_t)std::max(c.x1 - c.x0, c.y1 - c.y0) * 3);
    LinearScratch::Cols cols{scale, tx, c.x0, c.x1, s.x0, s.x1};
    bool kept = sc.kept.same(cols);
    if (kept)
        cols = sc.kept;
    else
        cols.xb = lin_taps(sc.rows.data(), c.x0, c.x1, s.x0, s.x1, tx, scale, cols.xa);
    int xa = cols.xa, ya = 0;
    if (xa >= cols.xb)
        return;
    int w = cols.xb - xa, s0 = s.x0, s1 = s.x1, span = s1 - s0;
    sc.taps.resize((size_t)w);
    uint32_t* tp = sc.taps.data();
    sc.at.resize((size_t)(2 * (span + 1)));
    int *lo = sc.at.data(), *hi = lo + span + 1;
    if (!kept) {
        const int* col = sc.rows.data() + 3 * (xa - c.x0);
        for (int x = 0; x < w; x++) {
            const int* e = col + 3 * x;
            tp[x] = (uint32_t)(e[0] - s0) | (uint32_t)(e[1] - e[0]) << 16 | (uint32_t)e[2] << 24;
        }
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
        sc.kept = cols;
    }
    int yb = lin_taps(sc.rows.data(), c.y0, c.y1, s.y0, s.y1, ty, scale, ya);
    if (ya >= yb)
        return;
    T key = F::pack(ground);
    W kw = Ln::spread(key);
    for (int b = 0; b < 2; b++) {
        LinBufs<W>::held(sc, b).assign((size_t)span, kw);
        sc.runs[b].clear();
    }
    LinBufs<W>::v(sc).resize((size_t)span);
    sc.m.resize((size_t)span);
    sc.segs.resize((size_t)(span / 2 + 8));
    W* hs[2] = {LinBufs<W>::held(sc, 0).data(), LinBufs<W>::held(sc, 1).data()};
    W* V = LinBufs<W>::v(sc).data();
    uint16_t* Mv = sc.m.data();
    W* Q = nullptr;
    if (under) {
        LinBufs<W>::q(sc).resize((size_t)span);
        Q = LinBufs<W>::q(sc).data();
    }
    bool solid = !keyed && !mask, table = !solid && ink && ink->same(layer, mask, ground), scan = !solid;
    int held[2] = {INT32_MIN, INT32_MIN}, seen = 0;
    long inked = 0;
    [[maybe_unused]] bool gray_key = false;
    if constexpr (Ln::kGray != 0)
        gray_key = Ln::gray(&key, 1);
    auto load = [&](int b, int j) {
        W* S = hs[b];
        std::vector<int>& R = sc.runs[b];
        for (size_t k = 0; k < R.size(); k += 2)
            for (int e = R[k] & ~Ln::kGray; e < R[k + 1]; e++)
                S[e - s0] = kw;
        R.clear();
        held[b] = j;
        const T* p = layer.row(j);
        const uint8_t* m = mask ? mask + layer.row_at(j) : nullptr;
        auto put = [&](int e0, int e1) {
            for (int e = e0; e < e1; e++)
                S[e - s0] = (solid || (m ? m[e] != 0 : p[e] != key)) ? Ln::spread(p[e]) : kw;
            add_run<Ln::kGray>(R, std::max(e0 - 1, s0), std::min(e1 + 1, s1));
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
                int from = std::max(e0 - 1, s0);
                if constexpr (Ln::kGray != 0)
                    if (gray_key && (tr[k].m ? Ln::gray(&tr[k].v, 1) : tr[k].gray()))
                        from |= Ln::kGray;
                add_run<Ln::kGray>(R, from, std::min(e1 + 1, s1));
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
    typename Ln::Off dt[256];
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
            join_runs<Ln::kGray>(sc.runs[b0], sc.runs[b1], sc.join);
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
        const uint8_t* m0 = mask ? mask + layer.row_at(j0) + s0 : nullptr;
        const uint8_t* m1 = mask ? mask + layer.row_at(j1) + s0 : nullptr;
        size_t nu = U->size();
        const int* u = U->data();
        if (solid)
            lin_a_row<F, true>(S0, S1, m0, m1, V, Mv, u, nu, s0, fy, kw);
        else
            lin_a_row<F, false>(S0, S1, m0, m1, V, Mv, u, nu, s0, fy, kw);
        if (gr) {
            if (!dbuilt || G != dg) {
                for (int mm = 0; mm < 256; mm++) {
                    typename Ln::Off x{};
                    for (int l = 0; l < 3; l++) {
                        int dl = (int)(G >> Ln::kSh[l] & Ln::kTop[l]) - (int)(key >> Ln::kSh[l] & Ln::kTop[l]);
                        int t = dl * (255 - mm), r = t >= 0 ? (t + 127) / 255 : -((127 - t) / 255);
                        if constexpr (Ln::kGray != 0)
                            (l == 1 ? x.g : x.rb) += (uint32_t)r << Ln::kAt[l];
                        else
                            x += (W)(int64_t)r << Ln::kAt[l];
                    }
                    dt[mm] = x;
                }
                dg = G;
                dbuilt = true;
            }
            for (size_t k = 0; k < nu; k += 2)
                for (int i = (u[k] & ~Ln::kGray) - s0; i < u[k + 1] - s0; i++)
                    if constexpr (Ln::kGray != 0)
                        Q[i] = Ln::shifted(V[i], dt[(Mv[i] + 16) >> 5]);
                    else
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
    sc.kept.scale = 0;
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
                int n = ink_groups<T>(nullptr, r.mask + r.s.row_at(j), T{}, a0, a1, r.s.w, g);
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
        const uint8_t* mu = ju >= 0 ? under.mask + under.s.row_at(ju) : nullptr;
        const uint8_t* mo = jo >= 0 ? over.mask + over.s.row_at(jo) : nullptr;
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
        if (tone.affine && tone.gain >= 0 && tone.gain <= 256) {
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

template <bool Motion, bool Dither, class Cov>
void cover565(uint16_t* d, Cov cov, int x0, int x1, int16_t* tab, bool hold, bool fresh, uint16_t v, int a,
              const uint8_t* th)
{
    auto weight = [a](int c) {
        if (!c)
            return -1;
        int aa = (c + 1) * a >> 8;
        return !Motion ? aa : Dither ? 32 * aa : (259 - aa) >> 3;
    };
    const uint32_t xs = spread565(v), xk = (xs << 5) + 0x02008010u;
    auto put = [v, xs, xk](uint16_t p, int k) {
        return Motion ? fold565((xk - (xs - spread565(p)) * (uint32_t)k) >> 5) : blend565(p, v, k);
    };
    if (!hold && th) {
        for (int x = x0; x < x1; x++)
            if (int k = weight(cov(x)); k >= 0)
                d[x] = put(d[x], (8447 - k - th[x & 3]) >> 8);
        return;
    }
    if (!hold) {
        for (int x = x0; x < x1; x++)
            if (int k = weight(cov(x)); k >= 0)
                d[x] = put(d[x], k);
        return;
    }
    bool dith = Motion && Dither && th, black = dith && !v;
    if (fresh)
        for (int x = x0; x < x1; x++)
            tab[x] = (int16_t)(dith ? 8447 - weight(cov(x)) : weight(cov(x)));
    auto unrolled = [&](auto one) {
        const int t0 = th[0], t1 = th[1], t2 = th[2], t3 = th[3];
        int x = x0;
        for (; x < x1 && (x & 3); x++)
            d[x] = one(d[x], tab[x], th[x & 3]);
        for (; x + 4 <= x1; x += 4) {
            int k0 = tab[x], k1 = tab[x + 1], k2 = tab[x + 2], k3 = tab[x + 3];
            uint16_t p0 = d[x], p1 = d[x + 1], p2 = d[x + 2], p3 = d[x + 3];
            d[x] = one(p0, k0, t0);
            d[x + 1] = one(p1, k1, t1);
            d[x + 2] = one(p2, k2, t2);
            d[x + 3] = one(p3, k3, t3);
        }
        for (; x < x1; x++)
            d[x] = one(d[x], tab[x], th[x & 3]);
    };
    if (black) {
        unrolled([](uint16_t p, int k, int t) {
            return fold565((spread565(p) * (uint32_t)((k - t) >> 8) + 0x02008010u) >> 5);
        });
        return;
    }
    if (dith) {
        unrolled([put](uint16_t p, int k, int t) { return put(p, (k - t) >> 8); });
        return;
    }
    if (th) {
        for (int x = x0; x < x1; x++)
            if (int k = tab[x]; k >= 0)
                d[x] = put(d[x], (k + th[x & 3]) >> 8);
        return;
    }
    for (int x = x0; x < x1; x++)
        if (int k = tab[x]; k >= 0)
            d[x] = put(d[x], k);
}

template <class F, bool Run = false>
void cover_span(typename F::T* d, const typename F::T* l, const uint8_t* m, const int* sx, int x0, int x1,
                int16_t* tab, bool hold, bool fresh, const CoverPx<F>& px, const uint8_t* th = nullptr)
{
    if constexpr (std::is_same_v<F, R565>) {
        auto cov = [l, m, sx](int x) { return CoverPx<F>::cover(l, m, sx[x]); };
        if (!px.motion)
            cover565<false, false>(d, cov, x0, x1, tab, hold, fresh, px.v, px.a, th);
        else if (px.dither)
            cover565<true, true>(d, cov, x0, x1, tab, hold, fresh, px.v, px.a, th);
        else
            cover565<true, false>(d, cov, x0, x1, tab, hold, fresh, px.v, px.a, th);
    } else {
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
        if (fresh && m)
            for (int x = x0; x < x1; x++)
                tab[x] = px.weight(m[sx[x]]);
        else if (fresh)
            for (int x = x0; x < x1; x++)
                tab[x] = px.weight(px.cover(l, nullptr, sx[x]));
        if constexpr (Run)
            kern::cover_run_span(d + x0, tab + x0, px.v, x1 - x0);
        else
            kern::cover_tab_span(d + x0, tab + x0, px.v, x1 - x0);
    }
}

template <class F, class L>
void cover_soft(typename F::T* d, const SurfaceT<F, L>& s, const uint8_t* mask, const int* f, int n, const int* fy,
                const CoverPx<F>& px, const uint8_t* th)
{
    size_t a0 = s.row_at(fy[0]), a1 = s.row_at(fy[1]);
    const typename F::T *l0 = mask ? nullptr : s.px + a0, *l1 = mask ? nullptr : s.px + a1;
    const uint8_t *m0 = mask ? mask + a0 : nullptr, *m1 = mask ? mask + a1 : nullptr;
    int wy = fy[2];
    auto cov = [&](int x) {
        int i0 = f[x], i1 = f[n + x], wx = f[2 * n + x];
        int h0 = CoverPx<F>::cover(l0, m0, i0) * (256 - wx) + CoverPx<F>::cover(l0, m0, i1) * wx,
            h1 = CoverPx<F>::cover(l1, m1, i0) * (256 - wx) + CoverPx<F>::cover(l1, m1, i1) * wx;
        return (h0 * (256 - wy) + h1 * wy + 32768) >> 16;
    };
    if constexpr (std::is_same_v<F, R565>) {
        if (!px.motion)
            cover565<false, false>(d, cov, 0, n, nullptr, false, false, px.v, px.a, th);
        else if (px.dither)
            cover565<true, true>(d, cov, 0, n, nullptr, false, false, px.v, px.a, th);
        else
            cover565<true, false>(d, cov, 0, n, nullptr, false, false, px.v, px.a, th);
    } else {
        int16_t k[64];
        for (int x = 0; x < n; x += 64) {
            int e = std::min(n, x + 64);
            for (int i = x; i < e; i++)
                k[i - x] = px.weight(cov(i));
            kern::cover_tab_span(d + x, k, px.v, e - x);
        }
    }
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
        for (int y = ya; y < yb; y++) {
            const T* l = layer.row(sy[y]);
            T* d = dst.row(y);
            if constexpr (std::is_same_v<F, R565>)
                pair_span(d, xa, xb, [&](int x) { return px(l[sx[x]]); });
            else
                for (int x = xa; x < xb; x++)
                    d[x] = px(l[sx[x]]);
        }
    };
    auto tn = [tone](T v) { return tone ? (*tone)(v) : v; };
    if (a >= 256 && tone) {
        run([&](T v) { return (*tone)(v); });
    } else if (a >= 256) {
        thread_local std::vector<int> runs;
        runs.clear();
        tap_runs(&sx[0], xa, xb, runs);
        for (int y = ya; y < yb; y++)
            copy_tap_runs(dst.row(y), layer.row(sy[y]), runs.data(), runs.size());
    } else if (a <= 0) {
        run([&](T) { return g; });
    } else if constexpr (std::is_same_v<F, R565>) {
        Toward565 vg = toward565(g, 32 - alpha5(a));
        run([&](T v) { return vg(tn(v)); });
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
    CoverPx<F> px{F::pack(color), a, motion, dither};
    thread_local std::vector<int16_t> tab;
    tab.resize((size_t)(xb - xa));
    uint8_t th[4];
    int e0 = sx[xa], e1 = sx[xb - 1] + 1, f0 = e0, f1 = e0, lo[kMaxDim + 1];
    bool scan = mask && e1 - e0 <= kMaxDim;
    if (scan)
        for (int e = e0, x = xa; e <= e1; e++) {
            while (x < xb && sx[x] < e)
                x++;
            lo[e - e0] = x - xa;
        }
    for (int y = ya; y < yb; y++) {
        size_t at = layer.row_at(sy[y]);
        bool fresh = y == ya || sy[y] != sy[y - 1];
        if (scan) {
            if (fresh)
                ink_span(mask + at, e0, e1, f0, f1);
            int x0 = lo[f0 - e0], x1 = lo[f1 - e0];
#if !defined(__aarch64__)
            if (std::is_same_v<F, X888> && fresh && (y + 1 >= yb || sy[y + 1] != sy[y])) {
                T* d = dst.row(y) + xa;
                const uint8_t* m = mask + at;
                const int* t = &sx[xa];
                for (int x = x0; x < x1; x++)
                    if (int k = m[t[x]])
                        d[x] = px.put(d[x], px.weight(k));
                continue;
            }
#endif
            if (x0 >= x1)
                continue;
            if (px.dithers())
                dither_row(th, xa, y);
            cover_span(dst.row(y) + xa, nullptr, mask + at, &sx[xa], x0, x1, tab.data(), true, fresh, px,
                       px.dithers() ? th : nullptr);
            continue;
        }
        if (px.dithers())
            dither_row(th, xa, y);
        cover_span(dst.row(y) + xa, mask ? nullptr : layer.px + at, mask ? mask + at : nullptr, &sx[xa], 0, xb - xa,
                   tab.data(), true, fresh, px, px.dithers() ? th : nullptr);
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
        lerp565_span(d, u, o, 0, l0, mk);
        lerp565_span(d, u, o, l1, dst.w, mk);
        if (!on)
            continue;
        const uint16_t* l = layer.row(sy);
        const uint8_t* m = alpha + layer.row_at(sy);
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
                uint32_t q = lerp565_pair(u[x] | (uint32_t)u[x + 1] << 16, o[x] | (uint32_t)o[x + 1] << 16,
                                          (uint32_t)mk);
                q0 = q & 0xFFFF;
                q1 = q >> 16;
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
            if constexpr (Mode == 2) {
                lerp565_span(d, u, o, 0, l0, k);
                lerp565_span(d, u, o, l1, dst.w, k);
            } else {
                for (int x = 0; x < l0; x++)
                    d[x] = pm_mix<Mode>(u[x], o[x], k);
                for (int x = l1; x < dst.w; x++)
                    d[x] = pm_mix<Mode>(u[x], o[x], k);
            }
        }
        if (!on)
            continue;
        const uint16_t* s = layer.row(sy);
        const uint8_t* al = alpha + layer.row_at(sy);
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
        const uint8_t* al = alpha + layer.row_at(y);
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
[[gnu::noinline]] void premul888_one(const SurfaceT<F, L>& layer, const uint8_t* alpha, const SurfaceT<F, L>& dst,
                                     int a)
{
    int w = std::min(dst.w, layer.w), h = std::min(dst.h, layer.h);
    for (int y = 0; y < h; y++) {
        uint32_t* d = dst.row(y);
        const uint32_t* s = layer.row(y);
        const uint8_t* al = alpha + layer.row_at(y);
        for (int x = 0; x < w;) {
            if (!((uintptr_t)(al + x) & 3) && x + 4 <= w && !*(const PixPair*)(al + x)) {
                x += 4;
                continue;
            }
            if (int m = al[x])
                d[x] = premul888(d[x], s[x], m, a);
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
    uint32_t ik[256];
    for (int al = 0; al < 256; al++)
        ik[al] = 256 - (uint32_t)((al + 1) * a >> 8);
    if constexpr (std::is_same_v<F, R565>)
        if (!under && premul_on && inv == kOne) {
            premul565_one(layer, alpha, dst, a, ik);
            return;
        }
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
    if constexpr (std::is_same_v<F, R565>) {
        if (motion && under && mix_a > 0 && mix_a < 256 && premul_on) {
            mix_premul_motion(*under, *over, mix_a, layer, alpha, dst, src_x.p, x0, x1, inv, cy, a, ik);
            return;
        }
        if (!under)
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
        if (!under && premul_on && inv == kOne) {
            premul888_one(layer, alpha, dst, a);
            return;
        }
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
                const uint8_t* al = alpha + layer.row_at(sy);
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
    const Toward565 vk = toward565(v, sk);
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
                d[x] = vk(s[x]);
            for (int x = u1; x < dst.w; x++)
                d[x] = vk(s[x]);
        }
        if (!on)
            continue;
        const uint16_t* l = layer.row(sy);
        const uint8_t* m = mask + layer.row_at(sy);
        for (int x = x0; x < x1; x++) {
            int sc = src_x[x], mm = m[sc];
            uint16_t p = Mode == 2 ? v : s[x];
            if (!mm) {
                if constexpr (Mode == 1)
                    d[x] = vk(p);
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
    const Toward565 vk = toward565(v, sk);
    for (int y = 0; y < dst.h; y++) {
        const uint16_t* s = page.row(y);
        uint16_t* d = dst.row(y);
        int sy = unscale(y, cy, inv);
        if (sy < 0 || sy >= layer.h) {
            for (int x = 0; x < dst.w; x++)
                d[x] = vk(s[x]);
            continue;
        }
        const uint16_t* l = layer.row(sy);
        const uint8_t* m = mask + layer.row_at(sy);
        for (int x = 0; x < x0; x++)
            d[x] = vk(s[x]);
        int e0 = x1, e1 = x1;
        if ((((uintptr_t)s ^ (uintptr_t)d) & 2) == 0) {
            e0 = std::min(x0 + (int)((uintptr_t)(d + x0) >> 1 & 1), x1);
            e1 = e0 + ((x1 - e0) & ~1);
        }
        for (int x = x0; x < e0; x++) {
            int sc = src_x[x], mm = m[sc];
            uint16_t p = s[x];
            d[x] = !mm         ? vk(p)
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
                o0 = !m0         ? vk(p0)
                     : m0 >= 255 ? fold565((spread565(p0) * ws + spread565(l[c0]) * wv + k5) >> 5 & 0x07E0F81F)
                                 : scrim_edge(p0, l[c0], m0, v, key, sa, la);
                o1 = !m1         ? vk(p1)
                     : m1 >= 255 ? fold565((spread565(p1) * ws + spread565(l[c1]) * wv + k5) >> 5 & 0x07E0F81F)
                                 : scrim_edge(p1, l[c1], m1, v, key, sa, la);
            }
            *(PixPair*)(d + x) = o0 | o1 << 16;
        }
        for (int x = e1; x < x1; x++) {
            int sc = src_x[x], mm = m[sc];
            uint16_t p = s[x];
            d[x] = !mm         ? vk(p)
                   : mm >= 255 ? fold565((spread565(p) * ws + spread565(l[sc]) * wv + k5) >> 5 & 0x07E0F81F)
                               : scrim_edge(p, l[sc], mm, v, key, sa, la);
        }
        for (int x = x1; x < dst.w; x++)
            d[x] = vk(s[x]);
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
            const uint8_t* m = mask + layer.row_at(sy);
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
    const Toward565 vk = toward565(v, Motion ? sa : 0);
    auto sp = [&](uint16_t p) { return Motion ? vk(p) : blend565(p, v, sa); };
    for (int y = 0; y < dst.h; y++) {
        const uint16_t* s = shift_row(page, sh, y, fill);
        uint16_t* d = dst.row(y);
        int x0 = y >= y0 && y < y1 ? q.x0 : dst.w, x1 = x0 < dst.w ? q.x1 : dst.w;
        for (int x = 0; x < x0; x++)
            d[x] = sp(s[x]);
        if (x0 < dst.w) {
            const uint16_t* l = layer.row(y - dy);
            int x = x0;
            if (Motion && !((((uintptr_t)s ^ (uintptr_t)d) | ((uintptr_t)l ^ (uintptr_t)d)) & 2)) {
                if (x < x1 && (uintptr_t)(d + x) & 2) {
                    d[x] = shifted_px<Motion>(sp(s[x]), l[x], la);
                    x++;
                }
                for (; x + 1 < x1; x += 2)
                    *(PixPair*)(d + x) =
                        lerp565_pair(vk.pair(*(const PixPair*)(s + x)), *(const PixPair*)(l + x), (uint32_t)la);
            }
            for (; x < x1; x++)
                d[x] = shifted_px<Motion>(sp(s[x]), l[x], la);
            for (; x < dst.w; x++)
                d[x] = sp(s[x]);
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
            if constexpr (Mode == 1) {
                *(PixPair*)(d + x) = lerp565_pair(s[x] | (uint32_t)s[x + 1] << 16,
                                                  l[src_x[x]] | (uint32_t)l[src_x[x + 1]] << 16, (uint32_t)k);
            } else {
                uint32_t lo = mixs_px<Mode>(s[x], l[src_x[x]], k);
                uint32_t hi = mixs_px<Mode>(s[x + 1], l[src_x[x + 1]], k);
                *(PixPair*)(d + x) = lo | hi << 16;
            }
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

template <class K> struct KeptPair {
    static constexpr uint32_t kLow = Lanes<uint16_t>::kMask, kHigh = 0x07C0F83Fu;
    uint32_t lw = 0, lr = 0;
    int plain = 0;

    [[gnu::noinline]] void span(uint16_t* d, const uint16_t* s, int n)
    {
        if (n <= 0)
            return;
        K k = static_cast<const K&>(*this);
        int i = 0;
        if (((uintptr_t)d ^ (uintptr_t)s) & 2) {
            for (; i < n; i++)
                d[i] = k.one(s[i]);
            return;
        }
        if ((uintptr_t)d & 2)
            d[i++] = k.one(s[0]);
        if (plain) {
            plain--;
            for (; i + 3 < n; i += 4) {
                __builtin_prefetch(s + i + 16);
                uint32_t a = k.pair(*(const PixPair*)(s + i)), b = k.pair(*(const PixPair*)(s + i + 2));
                *(PixPair*)(d + i) = a;
                *(PixPair*)(d + i + 2) = b;
            }
        }
        int fresh = 0;
        auto word = [&](int j, uint32_t w) {
            if (w != k.lw) {
                k.lw = w;
                k.lr = k.pair(w);
                fresh++;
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
        if (fresh * 4 > n)
            plain = 7;
    }
};

struct Scrim5 : KeptPair<Scrim5> {
    uint32_t ia, kc, kh;

    Scrim5(uint16_t v, int a5)
        : ia(32u - (uint32_t)a5), kc(spread565(v) * (uint32_t)a5 + Lanes<uint16_t>::kRound),
          kh((((uint32_t)v | (uint32_t)v << 16) >> 5 & kHigh) * (uint32_t)a5 + 0x04008010u)
    {
        lr = pair(0);
    }
    uint32_t pair(uint32_t w) const
    {
        return (((w & kLow) * ia + kc) >> 5 & kLow) | (((w >> 5 & kHigh) * ia + kh) & ~kLow);
    }
    uint16_t one(uint16_t p) const { return fold565((spread565(p) * ia + kc) >> 5); }
};

struct Dim5 : KeptPair<Dim5> {
    uint32_t m, kl, kh, ml, mh;
    int s = 8;

    explicit Dim5(int a)
    {
        int ia = 256 - a, k = 0;
        while (k = (ia + (1 << (8 - s) >> 1)) >> (8 - s), 31 * k + (1 << (s - 1)) >= 1024)
            s--;
        int over = (k << (8 - s)) - ia;
        auto round = [&](int top) { return (uint32_t)std::max(0, (1 << (s - 1)) - ((top * over * 7 >> 4) >> (8 - s))); };
        uint32_t rb = round(31), g = round(63), five = (1u << (10 - s)) - 1, six = (1u << (11 - s)) - 1;
        m = (uint32_t)k;
        kl = rb | rb << 11 | g << 21;
        kh = g | rb << 11 | rb << 22;
        ml = five | five << 11 | six << 21;
        mh = six << 5 | five << 16 | five << 27;
        lr = pair(0);
    }
    uint32_t pair(uint32_t w) const
    {
        return (((w & kLow) * m + kl) >> s & ml) | (((w >> 5 & kHigh) * m + kh) >> (s - 5) & mh);
    }
    uint16_t one(uint16_t p) const { return (uint16_t)pair(p); }
};

template <class K>
[[gnu::noinline]] void scrim_kept(const SurfaceT<R565, Rows>& page, const SurfaceT<R565, Rows>& dst, Rect q, K b)
{
    int n = q.x1 - q.x0;
    for (int y = q.y0; y < q.y1; y++)
        b.span(dst.row(y) + q.x0, page.row(y) + q.x0, n);
}

template <class L, class Span, class One>
void flat_row(uint32_t* d, const uint32_t* s, int x0, int x1, const FlatRowsT<X888, L>& t, int y, Span span, One one)
{
    int x = x0;
    for (uint32_t i = t.at[(size_t)y]; i < t.at[(size_t)y + 1]; i++) {
        const auto& r = t.runs[i];
        int r0 = std::max((int)r.x0, x0), r1 = std::min((int)r.x1, x1);
        if (r1 - r0 < kFlatRun)
            continue;
        if (x < r0)
            span(d + x, s + x, r0 - x);
        kern::fill_lines(d + r0, one(r.v), r1 - r0);
        x = r1;
    }
    if (x < x1)
        span(d + x, s + x, x1 - x);
}

}

template <class F, class L>
void scrim(const SurfaceT<F, L>& page, const SurfaceT<F, L>& dst, uint32_t color, int a, bool motion)
{
    scrim(page, dst, dst.rect(), color, a, motion);
}

template <class F, class L>
void scrim(const SurfaceT<F, L>& page, const SurfaceT<F, L>& dst, Rect p, uint32_t color, int a, bool motion,
           const FlatRowsT<F, L>* flat, bool five)
{
    prof::Scope ps(prof::Scrim);
    using T = typename F::T;
    Rect q = p.intersect(dst.rect());
    if (q.empty())
        return;
    T v = F::pack(color);
    int n = q.x1 - q.x0;
    if constexpr (std::is_same_v<F, R565>) {
        if (a > 0 && a < 256) {
            if (five && !v && a >= 128)
                scrim_kept(page, dst, q, Dim5(a));
            else if (motion || (five && v))
                scrim_kept(page, dst, q, Scrim5(v, alpha5(a)));
            else
                scrim_lanes(page, dst, q, v, a);
            return;
        }
    }
    if constexpr (std::is_same_v<F, X888>) {
        if (flat && a < 256 && flat->matches(page)) {
            auto blend = [&](T* d, const T* s, int k) { kern::scrim_span(d, s, v, a, k); };
            auto copy = [](T* d, const T* s, int k) { kern::copy_lines(d, s, k); };
            for (int y = q.y0; y < q.y1; y++) {
                const T* s = page.row(y);
                T* d = dst.row(y);
                if (a > 0)
                    flat_row(d, s, q.x0, q.x1, *flat, y, blend, kern::Weigh(v, a, 256 - a));
                else if (s != d)
                    flat_row(d, s, q.x0, q.x1, *flat, y, copy, [](T c) { return c; });
            }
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

template <class F, class L>
void blend_shifted(const SurfaceT<F, L>& layer, const SurfaceT<F, L>& dst, Rect p, int dy, int a, bool motion)
{
    prof::Scope ps(prof::BlendShifted);
    if (a <= 0)
        return;
    using T = typename F::T;
    Rect q = p.intersect(dst.rect());
    if (q.empty())
        return;
    int y0 = std::max(q.y0 + dy, 0), y1 = std::min(q.y1 + dy, dst.h), n = q.x1 - q.x0, k = alpha5(a);
    if constexpr (std::is_same_v<F, R565>)
        if (motion && a < 256 && !k)
            return;
    for (int y = y0; y < y1; y++) {
        const T* s = layer.row(y - dy) + q.x0;
        T* d = dst.row(y) + q.x0;
        if (a >= 256)
            copy_px(d, s, n);
        else if constexpr (std::is_same_v<F, R565>) {
            if (motion) {
                PairMemo c;
                int i = 0, miss = 0;
                if (n > 0 && ((uintptr_t)d & 2)) {
                    d[0] = lerp565(d[0], s[0], k);
                    i = 1;
                }
                for (; i + 1 < n; i += 2) {
                    uint32_t dw = *(const PixPair*)(d + i), sw = (uint32_t)s[i] | (uint32_t)s[i + 1] << 16;
                    bool on = miss < 4;
                    if (on && dw == c.d && sw == c.v) {
                        *(PixPair*)(d + i) = c.r;
                        miss = 0;
                        continue;
                    }
                    uint32_t r = lerp565((uint16_t)dw, (uint16_t)sw, k) |
                                 (uint32_t)lerp565((uint16_t)(dw >> 16), (uint16_t)(sw >> 16), k) << 16;
                    if (on) {
                        c = PairMemo{dw, sw, 0, r};
                        miss++;
                    }
                    *(PixPair*)(d + i) = r;
                }
                if (i < n)
                    d[i] = lerp565(d[i], s[i], k);
            } else
                for (int i = 0; i < n; i++)
                    d[i] = blend565(d[i], s[i], a);
        } else
            for (int i = 0; i < n; i++)
                d[i] = F::blend(d[i], s[i], a);
    }
}

template <class F, class L>
void scrim_shifted(const SurfaceT<F, L>& page, const SurfaceT<F, L>& layer, const SurfaceT<F, L>& dst, uint32_t color,
                   int scrim_a, Rect p, int dy, int a, bool motion, const PageShift<F, L>& shift)
{
    if constexpr (!std::is_same_v<F, R565>) {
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
            return mask[layer.row_at(y) + x];
    };
    auto tap = [&](int x, int y) -> uint32_t {
        if (x < p.x0 || x >= p.x1 || y < p.y0 || y >= p.y1)
            return 0;
        return at(x, y);
    };
    size_t rs = layer.index(0, layer.y0 + 1) - layer.index(0, layer.y0);
    auto quad = [&](int si, int sj, uint32_t* q) {
        if constexpr (Green) {
            const T* r0 = layer.row(sj) + si;
            const T* r1 = layer.row(sj + 1) + si;
            q[0] = green(r0[0]);
            q[1] = green(r0[1]);
            q[2] = green(r1[0]);
            q[3] = green(r1[1]);
        } else {
            const uint8_t* m0 = mask + layer.row_at(sj) + si;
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
    Toward565 kt[256];
    for (int m = 0; m < 256; m++) {
        int aa = (m + 1) * a >> 8;
        ka[m] = aa;
        if constexpr (std::is_same_v<F, R565>)
            if (motion)
                kt[m] = toward565(c, alpha5(aa));
    }
    auto put = [&](T& d, int cov) {
        if constexpr (std::is_same_v<F, R565>)
            d = motion ? kt[cov](d) : blend565(d, c, ka[cov]);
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

inline void walk_inside(int64_t w, int64_t dw, int s0, int s1, int64_t& lo, int64_t& hi)
{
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
}

template <bool ring = false, class F, class L, class Put>
void affine_walk(const SurfaceT<F, L>& layer, Rect src, int xa, int xb, int64_t u, int64_t v, int64_t du, int64_t dv,
                 Put put, uint32_t rows = 0)
{
    static_assert(!std::is_same_v<L, Rot>);
    auto held = [rows](uint32_t j) { return ring ? j & rows : j; };
    int64_t n = xb - xa, lo = 0, hi = n;
    walk_inside(u, du, src.x0, src.x1, lo, hi);
    walk_inside(v, dv, src.y0, src.y1, lo, hi);
    lo = std::clamp(lo, (int64_t)0, n);
    hi = std::clamp(hi, lo, n);
    int x = xa;
    auto edge = [&](int e) {
        for (; x < e; x++, u += du, v += dv) {
            int i = std::clamp((int)(u >> 16), src.x0, src.x1 - 1), j = std::clamp((int)(v >> 16), src.y0, src.y1 - 1);
            put(x, layer.row((int)held((uint32_t)j))[i]);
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
        const int j = std::clamp((int32_t)(iv + 64 * sv) >> 16, src.y0, src.y1 - 1);
        __builtin_prefetch(layer.row((int)held((uint32_t)j)) +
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
    auto at = [&](uint32_t k) { return p[(size_t)held((iv + k * sv) >> 16) * st + ((iu + k * su) >> 16)]; };
    if (sv == 0) {
        const typename F::T* q = p + (size_t)held(iv >> 16) * st;
        run([&](uint32_t k) { return q[(iu + k * su) >> 16]; });
    } else if ((int32_t)sv > -16384 && (int32_t)sv < 16384) {
        uint32_t r = iv >> 16;
        const typename F::T* q = p + (size_t)held(r) * st;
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
                q = p + (size_t)held(r) * st;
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
    if constexpr (std::is_same_v<F, R565>) {
        if (a >= 256 && tone) {
            affine_walk(layer, src, xa, xb, u, v, du, dv, [d, tone](int x, T p) { d[x] = (*tone)(p); });
            return;
        }
        affine_copy(layer, src, d, xa, xb, u, v, du, dv);
        if (a >= 256)
            return;
        Toward565 vg = toward565(g, 32 - alpha5(a));
        for (int i = 0; i < n; i++)
            s[i] = vg(tone ? (*tone)(s[i]) : s[i]);
    } else {
        affine_copy(layer, src, d, xa, xb, u, v, du, dv);
        if (tone)
            tone_span<F>(s, n, *tone);
        if (a < 256)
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
    return n + m.capacity() * sizeof(uint16_t);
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
        const uint8_t* m = mask ? mask + layer.row_at(j) : nullptr;
        auto mk = [&](int x) { return m ? (int)m[x] : p[x] != k ? 255 : 0; };
        auto ink = [&](int x0, int x1) {
            if (x0 >= x1)
                return;
            t.runs.push_back(Run{(uint16_t)x0, (uint16_t)x1, 0, T{}, (uint32_t)t.sp.size()});
            for (int x = x0; x < x1; x++)
                t.sp.push_back(Lanes<T>::spread(p[x]));
            if constexpr (Lanes<T>::kGray != 0)
                t.runs.back().v = Lanes<T>::gray(t.sp.data() + t.runs.back().at, x1 - x0);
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

template <class F, class L> void flat_rows_build(FlatRowsT<F, L>& t, const SurfaceT<F, L>& s, uint32_t gen)
{
    using T = typename F::T;
    using Run = typename FlatRowsT<F, L>::Run;
    t.px = nullptr;
    t.at.clear();
    t.runs.clear();
    if (!s.px || s.w <= 0 || s.h <= 0 || s.w > UINT16_MAX)
        return;
    t.px = s.px;
    t.w = s.w;
    t.h = s.h;
    t.stride = s.stride;
    t.gen = gen;
    t.at.reserve((size_t)s.h + 1);
    t.at.push_back(0);
    for (int y = 0; y < s.h; y++) {
        const T* p = s.row(y);
        for (int x = 0; x < s.w;) {
            int e = x + 1;
            while (e < s.w && p[e] == p[x])
                e++;
            if (e - x >= kFlatRun)
                t.runs.push_back(Run{(uint16_t)x, (uint16_t)e, p[x]});
            x = e;
        }
        t.at.push_back((uint32_t)t.runs.size());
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
    [[gnu::section(".saverstart.mix_two")]]
    uint32_t two(uint32_t p, uint32_t q) const
    {
        auto lane = [&](int sh, uint32_t f, uint32_t k) {
            return ((p >> sh & f) * w0 + (q >> sh & f) * w1 + k) >> 8 & f;
        };
        return lane(0, 0x001F001Fu, kb) | lane(5, 0x003F003Fu, kg) << 5 | lane(11, 0x001F001Fu, kr) << 11;
    }
    [[gnu::section(".saverstart.mix_three")]]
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
    template <bool Keyed> uint32_t pair(uint32_t g1, uint32_t g2)
    {
        uint32_t c = pre ? f1.pair(g1) : g1, w = m.two(c, g2);
        bool lo = Keyed && (g2 & 0xFFFFu) == key, hi = Keyed && (g2 >> 16) == key;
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
    template <bool Keyed>
    [[gnu::section(".saverstart.run_one")]]
    uint16_t one(uint16_t g1, uint16_t g2)
    {
        bool hole = Keyed && (uint32_t)g2 == key;
        uint32_t c = pre || (mixed && hole) ? f1.pair(g1) : g1;
        if (hole) {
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

    Join565(const Mix565& all, const Mix565& under, uint32_t key, int a, uint32_t base, BaseTab* own)
        : j(all), jf(under), mp(key, a, true, base, own)
    {
    }
    template <bool Keyed>
    [[gnu::always_inline]] uint16_t one(Run565& k, MaskedPx<R565>& px, uint16_t g1, uint16_t g2, int x)
    {
        int s = mx[x], mm = m[s];
        if (mm == 255) {
            if (Keyed && (uint32_t)g2 == k.key) {
                k.keys++;
                return (uint16_t)jf.two(g1, v[s]);
            }
            return (uint16_t)j.three(g1, g2, v[s]);
        }
        uint16_t c = k.one<Keyed>(g1, g2);
        return mm ? px(c, v[s], mm) : c;
    }
};

bool odd_pair(const uint16_t* d, const uint16_t* p, const uint16_t* q)
{
    return (((uintptr_t)d ^ (uintptr_t)p) | ((uintptr_t)d ^ (uintptr_t)q)) & 2;
}

template <bool Keyed>
[[gnu::section(".saverstart.run_seg")]]
void run_seg(uint16_t* d, const uint16_t* p, const uint16_t* q, int x, int x1, Run565& rk)
{
    if (!Keyed && rk.m.w1 >= 256) {
        copy_px(d + x, q + x, x1 - x);
        return;
    }
    Run565 k = rk;
    if (odd_pair(d + x, p + x, q + x)) {
        for (; x < x1; x++)
            d[x] = k.one<Keyed>(p[x], q[x]);
        rk.keys = k.keys;
        return;
    }
    if (x < x1 && ((uintptr_t)(d + x) & 2)) {
        d[x] = k.one<Keyed>(p[x], q[x]);
        x++;
    }
    for (; x + 1 < x1; x += 2)
        *(PixPair*)(d + x) = k.pair<Keyed>(*(const PixPair*)(p + x), *(const PixPair*)(q + x));
    if (x < x1)
        d[x] = k.one<Keyed>(p[x], q[x]);
    rk.keys = k.keys;
}

template <bool Keyed>
[[gnu::section(".saverstart.join_seg")]]
void join_seg(uint16_t* d, const uint16_t* p, const uint16_t* q, int x, int x1, Run565& rk, Join565& rb)
{
    Run565 k = rk;
    Join565 b = rb;
    bool odd = odd_pair(d + x, p + x, q + x);
    if (!odd && x < x1 && ((uintptr_t)(d + x) & 2)) {
        d[x] = b.one<Keyed>(k, rb.mp, p[x], q[x], x);
        x++;
    }
    for (; !odd && x + 1 < x1; x += 2) {
        int s0 = b.mx[x], s1 = b.mx[x + 1];
        if (!b.m[s0] && !b.m[s1]) {
            *(PixPair*)(d + x) = k.pair<Keyed>(*(const PixPair*)(p + x), *(const PixPair*)(q + x));
            continue;
        }
        if (b.m[s0] != 255 || b.m[s1] != 255) {
            d[x] = b.one<Keyed>(k, rb.mp, p[x], q[x], x);
            d[x + 1] = b.one<Keyed>(k, rb.mp, p[x + 1], q[x + 1], x + 1);
            continue;
        }
        uint32_t g1 = *(const PixPair*)(p + x), g2 = *(const PixPair*)(q + x);
        uint32_t v = (uint32_t)b.v[s0] | (uint32_t)b.v[s1] << 16, w = b.j.three(g1, g2, v);
        bool lo = Keyed && (g2 & 0xFFFFu) == k.key, hi = Keyed && (g2 >> 16) == k.key;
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
        d[x] = b.one<Keyed>(k, rb.mp, p[x], q[x], x);
    rk.keys = k.keys;
}

struct Split5 {
    int f;

    uint32_t lerp(uint32_t a, uint32_t b) const
    {
        return lerp_w(a, b, f, Lanes<uint16_t>::kMask, Lanes<uint16_t>::kRound);
    }
    uint32_t pair(uint32_t g1, uint32_t g2) const { return lerp565_pair(g1, g2, (uint32_t)f); }
    uint16_t one(uint16_t g1, uint16_t g2) const { return fold565(lerp(spread565(g1), spread565(g2))); }
};

struct SplitJoin {
    Split5 k, a;
    Mix565 g8;
    const int* mx = nullptr;
    const uint16_t* v = nullptr;
    const uint8_t* m = nullptr;

    [[gnu::always_inline]] uint32_t full(uint32_t g1, uint32_t g2, int s0, int s1) const
    {
        constexpr uint32_t km = Lanes<uint16_t>::kMask;
        uint32_t w = (uint32_t)v[s0] | (uint32_t)v[s1] << 16;
        uint32_t x = a.lerp(k.lerp(g1 & km, g2 & km), w & km);
        uint32_t y = a.lerp(k.lerp(rot16(g1) & km, rot16(g2) & km), rot16(w) & km);
        return x | rot16(y);
    }
    [[gnu::always_inline]] uint16_t one(uint16_t g1, uint16_t g2, int x, MaskedPx<R565>& px) const
    {
        int s = mx[x], mm = m[s];
        if (mm && mm < 255)
            return px((uint16_t)g8.two(g1, g2), v[s], mm);
        uint32_t g = k.lerp(spread565(g1), spread565(g2));
        return fold565(mm ? a.lerp(g, spread565(v[s])) : g);
    }
};

[[gnu::section(".saverstart.split_seg")]]
void split_seg(uint16_t* d, const uint16_t* p, const uint16_t* q, int x, int x1, Split5 k)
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
    for (; x + 3 < x1; x += 4) {
        __builtin_prefetch(p + x + 16);
        __builtin_prefetch(q + x + 16);
        uint32_t b0 = *(const PixPair*)(p + x), b1 = *(const PixPair*)(p + x + 2);
        uint32_t f0 = *(const PixPair*)(q + x), f1 = *(const PixPair*)(q + x + 2);
        *(PixPair*)(d + x) = k.pair(b0, f0);
        *(PixPair*)(d + x + 2) = k.pair(b1, f1);
    }
    for (; x + 1 < x1; x += 2)
        *(PixPair*)(d + x) = k.pair(*(const PixPair*)(p + x), *(const PixPair*)(q + x));
    if (x < x1)
        d[x] = k.one(p[x], q[x]);
}

[[gnu::section(".saverstart.split_lane")]]
void split_lane(uint16_t* d, const uint16_t* p, const uint16_t* q, const int* seg, int ns, SplitJoin j,
                MaskedPx<R565>& px)
{
    if (odd_pair(d, p, q)) {
        for (int x = seg[0], x1 = seg[3 * ns - 2]; x < x1; x++)
            d[x] = j.one(p[x], q[x], x, px);
        return;
    }
    for (int x = seg[0]; ns > 0; ns--, seg += 3) {
        int x1 = seg[0];
        if (x < x1 && ((uintptr_t)(d + x) & 2)) {
            d[x] = j.k.one(p[x], q[x]);
            x++;
        }
        for (; x + 1 < x1; x += 2)
            *(PixPair*)(d + x) = j.k.pair(*(const PixPair*)(p + x), *(const PixPair*)(q + x));
        if (x < x1)
            d[x] = j.k.one(p[x], q[x]);
        x = x1;
        x1 = seg[1];
        if (x < x1 && ((uintptr_t)(d + x) & 2)) {
            d[x] = j.one(p[x], q[x], x, px);
            x++;
        }
        if (seg[2]) {
            for (; x + 3 < x1; x += 4) {
                __builtin_prefetch(p + x + 16);
                __builtin_prefetch(q + x + 16);
                *(PixPair*)(d + x) =
                    j.full(*(const PixPair*)(p + x), *(const PixPair*)(q + x), j.mx[x], j.mx[x + 1]);
                *(PixPair*)(d + x + 2) =
                    j.full(*(const PixPair*)(p + x + 2), *(const PixPair*)(q + x + 2), j.mx[x + 2], j.mx[x + 3]);
            }
            for (; x + 1 < x1; x += 2)
                *(PixPair*)(d + x) =
                    j.full(*(const PixPair*)(p + x), *(const PixPair*)(q + x), j.mx[x], j.mx[x + 1]);
        } else {
            for (; x + 1 < x1; x += 2) {
                int s0 = j.mx[x], s1 = j.mx[x + 1];
                if (!j.m[s0] && !j.m[s1]) {
                    *(PixPair*)(d + x) = j.k.pair(*(const PixPair*)(p + x), *(const PixPair*)(q + x));
                    continue;
                }
                if (j.m[s0] != 255 || j.m[s1] != 255) {
                    d[x] = j.one(p[x], q[x], x, px);
                    d[x + 1] = j.one(p[x + 1], q[x + 1], x + 1, px);
                    continue;
                }
                *(PixPair*)(d + x) = j.full(*(const PixPair*)(p + x), *(const PixPair*)(q + x), s0, s1);
            }
        }
        if (x < x1) {
            d[x] = j.one(p[x], q[x], x, px);
            x++;
        }
    }
}

struct Lane565 {
    const GroundBandT<R565, Rows>* b = nullptr;
    BaseTab tab;
    Flat5Memo fl;
    Join565 jn{Mix565(0, 0, 0, 0, 0), Mix565(0, 0, 0, 0, 0), 0, 0, 0, nullptr};
    SplitJoin sj{Split5{0}, Split5{0}, Mix565(0, 0, 0, 0, 0)};
    InkSegs ks;
    PairMemo pm;
    int ya = 0, yb = 0, sy = -1;

    [[gnu::always_inline]] bool at(int y)
    {
        int j = b->map_y[y];
        sj.v = jn.v = b->s.row(j);
        sj.m = jn.m = b->mask + b->s.row_at(j);
        if (j != sy) {
            ks.row(sj.m, j);
            sy = j;
        }
        return ks.ns > 0;
    }
};

union LaneSlot {
    Lane565 l;

    LaneSlot() {}
};

[[gnu::section(".saverstart.lay565")]]
void lay565(uint16_t* d, Lane565& l)
{
    MaskedPx<R565>& px = l.jn.mp;
    int a = std::clamp(l.b->a, 0, 256), lw = l.b->s.w;
    for (int e = 0; e < l.ks.ns; e++) {
        const int* s = l.ks.seg + 3 * e;
        if (!s[2]) {
            if (px.q)
                span565<true>(d, l.jn.v, l.jn.m, l.jn.mx, 0, lw, s[0], s[1], px, l.pm);
            else
                span565<false>(d, l.jn.v, l.jn.m, l.jn.mx, 0, lw, s[0], s[1], px, l.pm);
        } else if (px.q) {
            solid565<1, false>(d, l.jn.v, l.jn.mx, 0, s[0], s[1], a, px.o5.a5);
        } else {
            solid565<0, false>(d, l.jn.v, l.jn.mx, 0, s[0], s[1], a, px.o5.a5);
        }
    }
}

[[gnu::section(".saverstart.run565")]]
GroundRunCount run565(const SurfaceT<R565, Rows>& dst, Rect c, const GroundRunT<R565, Rows>& g,
                      const GroundBandT<R565, Rows>* bands, int nb)
{
    GroundRunCount out;
    uint16_t key = pack565(g.key), ground = pack565(g.ground);
    int a1 = std::clamp(g.a[0], 0, 256), a2 = std::clamp(g.a[1], 0, 256), n = c.x1 - c.x0;
    bool mixed = g.bound && a1 < 256, five = g.five && !g.keyed && g.bound && a1 >= 256 && a2 > 0 && a2 < 256;
    Run565 k(g.keyed ? key : kNoKey565, ground, a1, a2, mixed);
    int w1 = mixed ? run_w1(a1, a2) : 256 - a2, nl = 0, ord[kGroundLanes] = {};
    LaneSlot ln[kGroundLanes];
    for (int i = 0; (g.bound || g.n == 1) && i < nb && nl < kGroundLanes; i++) {
        const GroundBandT<R565, Rows>& b = bands[i];
        int ba = std::clamp(b.a, 0, 256), wb = 8 * alpha5(ba), s = 256 - wb;
        Rect bc = b.clip.intersect(c), bs = b.src.intersect(b.s.rect());
        if (ba <= 0 || (five && !wb) || !b.mask || !b.map_x || !b.map_y || !b.scratch || bc.empty() || bs.empty())
            continue;
        int xa = 0, ya = 0;
        int xb = map_range(b.map_x, bc.x0, bc.x1, bs.x0, bs.x1, xa);
        int yb = map_range(b.map_y, bc.y0, bc.y1, bs.y0, bs.y1, ya);
        if (xa >= xb || ya >= yb)
            continue;
        int u2 = (a2 * s + 128) >> 8, u12 = ((w1 + a2) * s + 128) >> 8, v1 = (a1 * s + 128) >> 8, w = bs.x1 - bs.x0;
        Lane565& l = *new (&ln[nl].l) Lane565;
        l.b = &b;
        l.ya = ya;
        l.yb = yb;
        l.jn = Join565(Mix565(ground, s - u12, u12 - u2, u2, wb), Mix565(ground, s - v1, v1, wb, 0), b.key, ba,
                       b.base, &l.tab);
        l.jn.mp.fl = &l.fl;
        l.jn.mx = b.map_x;
        l.sj = SplitJoin{Split5{alpha5(a2)}, Split5{wb >> 3}, k.m, b.map_x};
        l.ks.lo = b.scratch;
        l.ks.runs = b.scratch + w + 1;
        l.ks.seg = l.ks.runs + 2 * ((w + 3) / 4 + 2);
        l.ks.lw = b.s.w;
        l.ks.solid = true;
        l.ks.begin(b.map_x, xa, xb);
        l.ks.ig = l.ks.scan ? b.groups : nullptr;
        int o = nl++;
        for (; o > 0 && ln[ord[o - 1]].l.ks.xa > xa; o--)
            ord[o] = ord[o - 1];
        ord[o] = nl - 1;
        out.joined += (uint32_t)(yb - ya);
    }
    if (g.n == 1) {
        Blend565 f1(ground, 256 - a1);
        for (int y = c.y0; y < c.y1; y++) {
            uint16_t* d = dst.row(y);
            if (a1 >= 256)
                copy_px(d + c.x0, g.s[0].row(y) + c.x0, n);
            else
                f1.span(d + c.x0, g.s[0].row(y) + c.x0, n);
            for (int i = 0; i < nl; i++) {
                Lane565& l = ln[ord[i]].l;
                if (y >= l.ya && y < l.yb && l.at(y))
                    lay565(d, l);
            }
        }
        return out;
    }
    if (five) {
        Split5 f5{alpha5(a2)};
        for (int y = c.y0; y < c.y1; y++) {
            uint16_t* d = dst.row(y);
            const uint16_t *p = g.s[0].row(y), *q = g.s[1].row(y);
            int x = c.x0;
            for (int i = 0; i < nl; i++) {
                Lane565& l = ln[ord[i]].l;
                if (y < l.ya || y >= l.yb || !l.at(y))
                    continue;
                split_seg(d, p, q, x, l.ks.seg[0], f5);
                split_lane(d, p, q, l.ks.seg, l.ks.ns, l.sj, l.jn.mp);
                x = l.ks.seg[3 * l.ks.ns - 2];
            }
            split_seg(d, p, q, x, c.x1, f5);
        }
        return out;
    }
    auto rows = [&](auto keyed) {
        constexpr bool kd = decltype(keyed)::value;
        for (int y = c.y0; y < c.y1; y++) {
            uint16_t* d = dst.row(y);
            const uint16_t *p = g.s[0].row(y), *q = g.s[1].row(y);
            int x = c.x0;
            for (int i = 0; i < nl; i++) {
                Lane565& l = ln[ord[i]].l;
                if (y < l.ya || y >= l.yb || !l.at(y))
                    continue;
                for (int e = 0; e < l.ks.ns; e++) {
                    const int* s = l.ks.seg + 3 * e;
                    run_seg<kd>(d, p, q, x, s[0], k);
                    join_seg<kd>(d, p, q, s[0], s[1], k, l.jn);
                    x = s[1];
                }
            }
            run_seg<kd>(d, p, q, x, c.x1, k);
        }
    };
    if (g.keyed)
        rows(std::true_type{});
    else
        rows(std::false_type{});
    out.mixed = mixed ? (uint32_t)(c.y1 - c.y0) : 0;
    out.key = k.keys;
    return out;
}

GroundRunCount run888(const SurfaceT<X888, Rows>& dst, Rect c, const GroundRunT<X888, Rows>& g)
{
    GroundRunCount out;
    int a1 = std::clamp(g.a[0], 0, 256), a2 = std::clamp(g.a[1], 0, 256), n = c.x1 - c.x0;
    kern::Weigh w(g.ground, 256 - a1, a1);
    const FlatRowsT<X888, Rows>* fr = g.n == 1 && g.flat && g.flat->matches(g.s[0]) ? g.flat : nullptr;
    auto weigh = [&](uint32_t* d, const uint32_t* s, int k) { kern::weigh_span(d, s, w, k); };
    auto copy = [](uint32_t* d, const uint32_t* s, int k) { kern::copy_lines(d, s, k); };
    for (int y = c.y0; y < c.y1; y++) {
        uint32_t* d = dst.row(y) + c.x0;
        const uint32_t* p = g.s[0].row(y) + c.x0;
        if (fr && a1 >= 256) {
            flat_row(dst.row(y), g.s[0].row(y), c.x0, c.x1, *fr, y, copy, [](uint32_t v) { return v; });
        } else if (fr) {
            flat_row(dst.row(y), g.s[0].row(y), c.x0, c.x1, *fr, y, weigh, w);
        } else if (g.n == 1 && a1 >= 256) {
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
                          [[maybe_unused]] const GroundBandT<F, L>* bands, [[maybe_unused]] int nb)
{
    static_assert(std::is_same_v<L, Rows>, "the ground run reads rows");
    prof::Scope ps(prof::Ground);
    Rect c = clip.intersect(dst.rect());
    for (int k = 0; k < g.n && k < 2; k++)
        c = c.intersect(g.s[k].rect());
    if (c.empty() || g.n < 1 || g.n > 2)
        return {};
    if constexpr (std::is_same_v<F, R565>)
        return run565(dst, c, g, bands, bands ? nb : 0);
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
    c.area.clear();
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
        Toward565 vt = toward565(v, 32 - alpha5(a));
        for (int x = 0; x < n; x++)
            d[x] = vt(d[x]);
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
    static constexpr int kShift = 11, kTop = 31, kArea = 32;
    static uint32_t word(uint16_t p) { return spread565(p); }
    static uint32_t lerp(uint32_t a, uint32_t b, int w)
    {
        return lerp_w(a, b, w, Lanes<uint16_t>::kMask, Lanes<uint16_t>::kRound);
    }
    static uint16_t out(uint32_t a, uint32_t b, int w) { return fold565(lerp(a, b, w)); }
    static uint16_t fold(uint32_t a) { return fold565(a); }
    struct Acc {
        uint32_t a = 0;
        void add(uint32_t p, int w) { a += p * (uint32_t)w; }
        uint32_t done() const { return (a + Lanes<uint16_t>::kRound) >> 5 & Lanes<uint16_t>::kMask; }
    };
};

template <> struct Filt<X888> {
    static constexpr int kShift = 8, kTop = 255, kArea = 256;
    static uint32_t word(uint32_t p) { return p; }
    static uint32_t lerp(uint32_t a, uint32_t b, int w) { return lerp888(a, b, w); }
    static uint32_t out(uint32_t a, uint32_t b, int w) { return lerp888(a, b, w); }
    static uint32_t fold(uint32_t a) { return a; }
    struct Acc {
        uint32_t rb = 0, g = 0;
        void add(uint32_t p, int w)
        {
            rb += (p & 0xFF00FF) * (uint32_t)w;
            g += (p & 0xFF00) * (uint32_t)w;
        }
        uint32_t done() const { return ((rb + 0x800080) >> 8 & 0xFF00FF) | ((g + 0x8000) >> 8 & 0xFF00); }
    };
};

constexpr double kAreaRoll = tok::mvRoll / 65536.0 * M_PI / 180;
constexpr double kAreaMax = (double)board::kMvGroundMax / kPortraitH + 1.0 / 1024;
constexpr double kAreaShear = kAreaRoll / (1 - kAreaRoll * kAreaRoll / 2) * board::kMvGroundMax / kPortraitH;
static_assert(kAreaMax + kAreaShear * kAreaShear / kSmoothMin <= kAreaTaps - 1, "an area tap spans at most 4 px");

inline bool smooth_inv(const double* inv, bool area)
{
    if (area)
        return inv[0] >= kSmoothMin && inv[0] <= kAreaMax && inv[4] >= kSmoothMin && inv[4] <= kAreaMax &&
               std::abs(inv[1]) <= kAreaShear && std::abs(inv[3]) <= kAreaShear;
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
           a.affine == b.affine && a.area == b.area && same_rect(a.src, b.src);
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
    p.area = o.mx || o.my;
    p.src = o.at;
    p.r = c.r;
    return p;
}

inline int* fine_taps(std::vector<int>& fine, size_t& at, int xa, int n, int ya, int m, Rect s, fx scale, fx tx,
                      fx ty, int shift)
{
    at = fine.size();
    fine.resize(at + 3 * (size_t)n + 3 * (size_t)m);
    int* f = fine.data() + at;
    auto tap = [&](int v, fx t, int s0, int s1, int* e, int step) {
        int64_t q = (int64_t)v * kOne + kHalf - t, u = floor_div(q * kOne, scale) - kHalf, i = floor_div(u, kOne);
        e[0] = (int)std::clamp<int64_t>(i, s0, s1 - 1);
        e[step] = (int)std::clamp<int64_t>(i + 1, s0, s1 - 1);
        e[2 * step] = (int)((u - i * kOne) >> shift);
    };
    for (int k = 0; k < n; k++)
        tap(xa + k, tx, s.x0, s.x1, f + k, n);
    for (int k = 0; k < m; k++)
        tap(ya + k, ty, s.y0, s.y1, f + 3 * n + 3 * k, 1);
    return f;
}

inline void area_w(int64_t lo, int64_t fp, int m, int S, int* w)
{
    int64_t first = floor_div(lo, kOne), prev = 0;
    for (int i = 0; i < m; i++) {
        int64_t e = i + 1 == m ? fp : std::clamp((first + i + 1) * kOne - lo, (int64_t)0, fp);
        int64_t r = (e * S + fp / 2) / fp;
        w[i] = (int)(r - prev);
        prev = r;
    }
}

inline int area_taps(double f) { return f > kAreaFrom && f <= kAreaTaps - 1 ? (int)std::ceil(f) + 1 : 0; }

inline int64_t area_fp(double f) { return std::max<int64_t>(kOne, std::llround(f * kOne)); }

inline size_t area_axis(std::vector<int>& t, int a, int n, fx t0, int s0, int s1, fx scale, int m, int S)
{
    size_t at = t.size();
    t.resize(at + (size_t)n * (1 + m), 0);
    int64_t fp = area_fp((double)kOne / scale);
    for (int k = 0; k < n; k++) {
        int64_t q = (int64_t)(a + k) * kOne + kHalf - t0, lo = floor_div(q * kOne, scale) - fp / 2,
                first = floor_div(lo, kOne);
        int w[kAreaTaps];
        area_w(lo, fp, m, S, w);
        int* e = t.data() + at + (size_t)k * (1 + m);
        e[0] = (int)std::clamp<int64_t>(first, s0, s1 - m);
        for (int i = 0; i < m; i++)
            e[1 + std::clamp<int64_t>(first + i, s0, s1 - 1) - e[0]] += w[i];
    }
    return at;
}

inline size_t area_phases(std::vector<int>& t, double f, int m, int S)
{
    size_t at = t.size();
    t.resize(at + 256 * (size_t)m);
    int64_t fp = area_fp(f);
    for (int p = 0; p < 256; p++)
        area_w((int64_t)p << 8, fp, m, S, t.data() + at + (size_t)p * m);
    return at;
}

template <class F, class L>
void smooth_level(CoverRowsT<F, L>& c, typename CoverRowsT<F, L>::Op& o, Rect s, fx scale, fx tx, fx ty, bool area)
{
    int n = o.xb - o.xa;
    o.smooth = true;
    o.at = s;
    o.ring = 2;
    int* f = fine_taps(c.fine, o.fine, o.xa, n, o.ya, o.yb - o.ya, s, scale, tx, ty, Filt<F>::kShift);
    if constexpr (std::is_same_v<F, X888>)
        for (int k = 0; k < n; k++)
            f[2 * n + k] = (int)((uint32_t)f[2 * n + k] * 0x01010101u);
#if defined(__aarch64__)
    if constexpr (std::is_same_v<F, X888>)
        if (scale > kOne) {
            o.lane = c.lanes.size();
            int q0 = tap_quads(f, n, o.s.w, c.lanes);
            o.lane2 = c.lanes.size();
            o.quads = std::min(q0, tap_quads(f + n, n, o.s.w, c.lanes));
        }
#endif
    double inv = scale > 0 ? (double)kOne / scale : 0;
    int m = area && inv <= kAreaMax ? area_taps(inv) : 0;
    if (m && s.x1 - s.x0 >= m && s.y1 - s.y0 >= m) {
        o.mx = o.my = o.ring = m;
        o.xw = area_axis(c.area, o.xa, n, tx, s.x0, s.x1, scale, m, Filt<F>::kArea);
        o.yw = area_axis(c.area, o.ya, o.yb - o.ya, ty, s.y0, s.y1, scale, m, Filt<F>::kArea);
    }
}

template <class F, class L>
void smooth_affine(CoverRowsT<F, L>& c, typename CoverRowsT<F, L>::Op& o, const double* inv, bool area)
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
    if (!area)
        return;
    double ux = std::abs(o.ka), uy = std::abs(inv[4]);
    o.mx = area_taps(ux);
    o.my = area_taps(uy);
    if (o.mx) {
        o.xw = area_phases(c.area, ux, o.mx, Filt<F>::kArea);
        o.hx = (int32_t)(kHalf - area_fp(ux) / 2);
    }
    if (o.my) {
        o.yw = area_phases(c.area, uy, o.my, Filt<F>::kArea);
        o.hy = (int32_t)(-(area_fp(uy) / 2));
        o.ring = std::max(o.ring, o.my + 1 + (int)std::ceil(std::abs(inv[3]) * (o.xb - o.xa)));
    }
}

template <class F, class L> void smooth_ring(CoverRowsT<F, L>& c, typename CoverRowsT<F, L>::Op& o)
{
    size_t n = (size_t)(o.xb - o.xa);
    o.line = c.lines.size();
    c.lines.resize(o.line + (size_t)o.ring * n);
    o.tag = c.tags.size();
    c.tags.resize(o.tag + 3 * (size_t)o.ring, -1);
}

template <class F, class L> void grid_lines(CoverRowsT<F, L>& c, typename CoverRowsT<F, L>::Op& o)
{
    o.smooth = o.grid = true;
    o.ax = o.xa & ~1;
    o.ring = (o.xb - o.ax + 1) / 2 + 1;
    o.line = c.lines.size();
    c.lines.resize(o.line + 3 * (size_t)o.ring);
    o.tag = c.tags.size();
    c.tags.resize(o.tag + 2, -1);
}

template <class F, class L> int line_reach(const CoverRowsT<F, L>& c, const typename CoverRowsT<F, L>::Op& o)
{
    if (!o.affine && o.my) {
        const int* f = c.area.data() + o.yw;
        return f[(size_t)(o.yb - o.ya - 1) * (1 + o.my)] + o.my - f[0];
    }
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
    return (int)(std::floor(hi) - std::floor(lo)) + 2 + 2 * o.my;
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
        bool pan = !p.area && pose_rows(k.last, p) && !pose_lines(k.last, p);
        bool reach = !p.affine || !p.area || (p.ya >= k.made.ya && p.yb <= k.made.yb);
        if (k.kind == kFormLines && reach && pose_lines(k.made, p)) {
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

bool affine_smooth(const double* h, bool area)
{
    double inv[9];
    return h[6] == 0 && h[7] == 0 && h[8] == 1 && mat3_invert(h, inv) && smooth_inv(inv, area);
}

template <class F>
inline constexpr bool kHalfLevel =
    std::is_same_v<F, X888> && kRowBlend<F> && board::kBackend == board::BackendKind::Cpu;

template <class F, class L>
void half_level(CoverRowsT<F, L>& c, typename CoverRowsT<F, L>::Op& o, Rect s, fx scale, fx tx, fx ty)
{
    o.smooth = o.half = true;
    o.at = s;
    o.ax = o.xa & ~1;
    const int m = o.ring = (o.xb - o.ax + 1) / 2 + 1, y0 = o.ya & ~1, rows = (o.yb - y0 + 1) / 2 + 1;
    fine_taps(c.fine, o.fine, o.ax, 2 * m, y0, 2 * rows, s, scale, tx, ty, Filt<F>::kShift);
    o.line = c.lines.size();
    c.lines.resize(o.line + 5 * (size_t)m);
    o.tag = c.tags.size();
    c.tags.resize(o.tag + 4, -1);
    auto box = [&](const auto& q) { return q.xa == o.xa && q.xb == o.xb && q.ya == o.ya && q.yb == o.yb; };
    o.first = (int)c.ops.size();
    o.share = o.copy ? 0 : 256 - o.a;
    if (!c.ops.empty() && c.ops.back().half && box(c.ops.back())) {
        auto& q = c.ops.back();
        q.merged = true;
        o.first = q.first;
        o.share = q.share * o.share >> 8;
    }
    if (o.first == 1 && c.ops[0].copy && c.ops[0].hold && !c.ops[0].blend && c.ops[0].a >= 256 && box(c.ops[0])) {
        c.ops[0].weigh = o.share;
        store_fit(c.blend.px, (size_t)c.ops[0].s.w);
    }
}

template <class F, class L>
void cover_rows_copy(CoverRowsT<F, L>& c, const SurfaceT<F, L>& layer, Rect src, Rect clip, fx scale, fx tx, fx ty,
                     uint32_t toward, int a, const ToneT<F>* tone, bool smooth, uint32_t gen, bool area)
{
    typename CoverRowsT<F, L>::Op o;
    if (!rows_op(c, o, layer, src, clip, scale, tx, ty))
        return;
    o.copy = true;
    o.v = F::pack(toward);
    o.a = std::clamp(a, 0, 256);
    o.tone = tone;
    c.blend.scale = 0;
    if (smooth) {
        if (c.ops.empty() && same_rect(src.intersect(layer.rect()), layer.rect())) {
            c.blend.scale = scale;
            c.blend.tx = tx;
            c.blend.ty = ty;
        }
        if (kHalfLevel<F> && !area && o.a >= 256 && scale >= 2 * kOne) {
            half_level(c, o, src.intersect(layer.rect()), scale, tx, ty);
            c.ops.push_back(o);
            return;
        }
        smooth_level(c, o, src.intersect(layer.rect()), scale, tx, ty, area);
        if (c.keep && c.ops.empty())
            smooth_kept(c, o, pose_of(c, o, gen, scale, tx, ty));
        if (!o.form)
            smooth_ring(c, o);
        c.ops.push_back(o);
        return;
    }
    if (c.ops.empty() && same_rect(src.intersect(layer.rect()), layer.rect())) {
        c.blend.scale = scale;
        c.blend.tx = tx;
        c.blend.ty = ty;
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
                    fx scale, fx tx, fx ty, uint32_t color, int a, bool motion, const CoverRuns* runs, bool dither,
                    bool smooth)
{
    typename CoverRowsT<F, L>::Op o;
    if (a <= 0 || !rows_op(c, o, layer, src, clip, scale, tx, ty))
        return;
    o.mask = mask;
    o.v = F::pack(color);
    o.a = std::min(a, 256);
    o.motion = motion;
    o.dither = dither;
    if (smooth) {
        o.smooth = o.soft = true;
        fine_taps(c.fine, o.fine, o.xa, o.xb - o.xa, o.ya, o.yb - o.ya, src.intersect(layer.rect()), scale, tx, ty, 8);
        c.ops.push_back(o);
        return;
    }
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

template <class L> bool level_pair(CoverRowsT<R565, L>& c, const typename CoverRowsT<R565, L>::Op& o)
{
    if (c.ops.size() != 1 || c.ops[0].blend)
        return false;
    auto& q = c.ops[0];
    const int* f = c.fine.data();
    const size_t n = 3 * (size_t)(o.xb - o.xa + o.yb - o.ya);
    if (!(q.copy || q.mix) || !q.smooth || q.affine || q.form || q.take || q.put || q.mx || o.mx || q.tone || o.tone ||
        q.a < 256 || o.a >= 256 || q.s.w != o.s.w || q.s.h != o.s.h || (q.s.w & 1) || q.xa != o.xa || q.xb != o.xb ||
        q.ya != o.ya || q.yb != o.yb || !same_rect(q.at, o.at) ||
        !std::equal(f + q.fine, f + q.fine + n, f + o.fine))
        return false;
    auto& b = c.blend;
    b.level = o.s;
    b.wb = 8 * (uint32_t)alpha5(o.a);
    b.wp = 4 * (256 - b.wb);
    for (uint32_t& k : b.k)
        k = 512 * 0x10001u;
    b.veil_a = 0;
    store_fit(b.px, (size_t)q.s.w);
    q.blend = true;
    return true;
}

template <class L>
void blend_shares(CoverRowsT<X888, L>& c, const SurfaceT<X888, L>& level, int a, uint32_t veil, int w)
{
    auto& b = c.blend;
    b.level = level;
    b.wb = (uint32_t)(a * (256 - w) + 128) >> 8;
    b.wp = (uint32_t)(256 - w) - b.wb;
    b.k[0] = (veil & 0xFF00FF) * (uint32_t)w + 0x800080;
    b.k[1] = (veil >> 8 & 0xFF) * (uint32_t)w + 0x80;
    b.veil = veil & 0xFFFFFF;
    b.veil_a = w;
    b.from = b.done = 0;
    b.tag[0] = b.tag[1] = -1;
    if (b.under.px || b.tone)
        store_fit(b.rows, 4 * (size_t)level.w);
}

template <class L>
bool upright_blend(CoverRowsT<X888, L>& c, const SurfaceT<X888, L>& level, Rect src, Rect clip, fx scale, fx tx, fx ty,
                   int a, const ToneT<X888>* tone)
{
    auto& b = c.blend;
    if (c.ops.size() != 1 || a >= 256 || b.scale <= 0 || !same_rect(src.intersect(level.rect()), level.rect()))
        return false;
    const auto q = c.ops[0];
    const bool two = q.smooth;
    const SurfaceT<X888, L> s = q.s;
    if (!q.copy || q.blend || q.tone != tone || (two && tone) || q.a < 256 || q.form || q.take || q.put ||
        s.w != (two ? 1 : 2) * level.w || s.h != (two ? 1 : 2) * level.h ||
        std::abs(scale - (two ? 1 : 2) * b.scale) > 3 || std::abs(tx - b.tx) > kOne / 64 ||
        std::abs(ty - b.ty) > kOne / 64 ||
        !same_rect(clip.intersect(Rect{q.xa, q.ya, q.xb, q.yb}), Rect{q.xa, q.ya, q.xb, q.yb}))
        return false;
    if (two) {
        SurfaceT<X888, L> wide = s;
        wide.w *= 2;
        wide.h *= 2;
        const fx x = b.tx, y = b.ty;
        const int half = b.scale / 2;
        c.ops.clear();
        cover_rows_copy(c, wide, wide.rect(), Rect{q.xa, q.ya, q.xb, q.yb}, half, x, y);
        if (c.ops.empty()) {
            c.ops.push_back(q);
            return false;
        }
    }
    b.under = two ? s : SurfaceT<X888, L>{};
    b.tone = tone;
    c.ops[0].tone = nullptr;
    blend_shares(c, level, a, 0, 0);
    store_fit(b.px, (size_t)c.ops[0].s.w + 4);
    c.ops[0].blend = true;
    return true;
}

template <class F, class L>
void cover_rows_mix(CoverRowsT<F, L>& c, const SurfaceT<F, L>& layer, Rect src, Rect clip, fx scale, fx tx, fx ty,
                    int a, bool smooth, const ToneT<F>* tone, bool area)
{
    typename CoverRowsT<F, L>::Op o;
    if (a <= 0 || !rows_op(c, o, layer, src, clip, scale, tx, ty))
        return;
    o.mix = true;
    o.tone = tone;
    o.a = std::min(a, 256);
    if (smooth) {
        if constexpr (std::is_same_v<F, X888> && kRowBlend<F>)
            if (!c.exact && upright_blend(c, layer, src, clip, scale, tx, ty, a, tone))
                return;
        if (kHalfLevel<F> && !area && scale >= 2 * kOne) {
            half_level(c, o, src.intersect(layer.rect()), scale, tx, ty);
            c.ops.push_back(o);
            return;
        }
        smooth_level(c, o, src.intersect(layer.rect()), scale, tx, ty, area);
        if constexpr (std::is_same_v<F, R565>)
            if (level_pair(c, o))
                return;
        smooth_ring(c, o);
        shot_tmp(c);
        c.ops.push_back(o);
        return;
    }
    o.flat = scale == kOne && !tone;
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
        if (o.flat) {
            kern::mix_span(d, sr + sx[0], o.a, n);
            return;
        }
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
    const bool near = du > 0 && du < 2 << 16;
    const uint32_t step[4] = {0, (uint32_t)du, 2 * (uint32_t)du, 3 * (uint32_t)du};
    const uint32x4_t by = vld1q_u32(step), low = vdupq_n_u32(255), first = vdupq_n_u32(0x03020100);
    for (; k + 4 <= k1; k += 4) {
        if (const int64_t t = u >> 16; near && t >= s0 && t + 8 <= s1) {
            const uint32x4_t f = vaddq_u32(vdupq_n_u32((uint32_t)u & 0xFFFF), by);
            const uint8x16_t at = vreinterpretq_u8_u32(vmlaq_n_u32(first, vshrq_n_u32(f, 16), 0x04040404));
            const uint8x16x2_t s = {{vreinterpretq_u8_u32(vld1q_u32(sr + t)),
                                     vreinterpretq_u8_u32(vld1q_u32(sr + t + 4))}};
            vst1q_u32(h + k, lerp4(vreinterpretq_u32_u8(vqtbl2q_u8(s, at)),
                                   vreinterpretq_u32_u8(vqtbl2q_u8(s, vaddq_u8(at, vdupq_n_u8(4)))),
                                   vmulq_n_u32(vandq_u32(vshrq_n_u32(f, 8), low), 0x01010101)));
            u += 4 * du;
            continue;
        }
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
        auto put = [&](int i) {
            uint32x4_t w = vmulq_n_u32(vandq_u32(vreinterpretq_u32_s32(vshrq_n_s32(vs, 8)), top), 0x01010101u);
            vst1q_u32(d + i, lerp4(vld1q_u32(a + i), vld1q_u32(b + i), w));
        };
        for (; x + 4 <= n; x += 4, vs = vaddq_s32(vs, st))
            put(x);
        if (x && x < n) {
            vs = vsubq_s32(vs, vdupq_n_s32((x + 4 - n) * dv));
            put(n - 4);
            x = n;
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
void area_line(const CoverRowsT<F, L>& c, const typename CoverRowsT<F, L>::Op& o, uint32_t* h,
               const typename F::T* sr, int k, int k1)
{
    const int* t = c.area.data() + o.xw + (size_t)k * (1 + o.mx);
    for (; k < k1; k++, t += 1 + o.mx) {
        typename Filt<F>::Acc s;
        for (int i = 0; i < o.mx; i++)
            s.add(Filt<F>::word(sr[t[0] + i]), t[1 + i]);
        h[k] = s.done();
    }
}

template <class F, int M, class Tap> uint32_t area_sum(Tap tap, const int* wt)
{
    static_assert(M == 3 || M == 4);
    typename Filt<F>::Acc s;
    s.add(tap(0), wt[0]);
    s.add(tap(1), wt[1]);
    s.add(tap(2), wt[2]);
    if constexpr (M == 4)
        s.add(tap(3), wt[3]);
    return s.done();
}

template <class F, int M>
void roll_area(uint32_t* h, const typename F::T* sr, int64_t u, int64_t du, int s0, int s1, int k, int k1,
               const int* tab)
{
    u += (int64_t)k * du;
    int32_t w = (int32_t)u, dw = (int32_t)du;
    for (; k < k1; k++, w += dw) {
        int i = w >> 16;
        const int* wt = tab + (size_t)((w >> 8) & 255) * M;
        if (i >= s0 && i + M <= s1)
            h[k] = area_sum<F, M>([p = sr + i](int t) { return Filt<F>::word(p[t]); }, wt);
        else
            h[k] = area_sum<F, M>([&](int t) { return Filt<F>::word(sr[std::clamp(i + t, s0, s1 - 1)]); }, wt);
    }
}

template <class F> void out_area(typename F::T* d, const uint32_t* const* ln, const int* w, int m, int n)
{
    for (int x = 0; x < n; x++) {
        typename Filt<F>::Acc s;
        for (int i = 0; i < m; i++)
            s.add(ln[i][x], w[i]);
        d[x] = Filt<F>::fold(s.done());
    }
}

template <class L>
void level_row(CoverRowsT<R565, L>& c, const typename CoverRowsT<R565, L>::Op& o, int j, uint16_t* d, int ua, int ub);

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
        if constexpr (std::is_same_v<F, R565>)
            if (o.blend) {
                const int* f = c.fine.data() + o.fine;
                level_row(c, o, j, c.blend.px.data(), f[a] & ~1, (f[n + (size_t)b - 1] + 2) & ~1);
                sr = c.blend.px.data();
            }
        if (!o.affine) {
            if (o.mx)
                area_line(c, o, h, sr, a, b);
            else
                level_line(c, o, h, sr, a, b);
            return;
        }
        int64_t& u = c.us[o.ut + (size_t)(j - o.at.y0)];
        if (u == INT64_MIN)
            u = std::llround((o.ka * (o.xa + 0.5) + o.kb * (j + 0.5) + o.kc - 0.5) * 65536);
        if (o.mx == 3)
            roll_area<F, 3>(h, sr, u + o.hx, o.dk, o.at.x0, o.at.x1, a, b, c.area.data() + o.xw);
        else if (o.mx)
            roll_area<F, 4>(h, sr, u + o.hx, o.dk, o.at.x0, o.at.x1, a, b, c.area.data() + o.xw);
        else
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

template <class O> std::pair<int, int> area_cols(const O& o, int j, int ya, int yb, int my, int32_t hy)
{
    double a = o.back[3], c = a * 0.5 + o.back[5] + hy / 65536.0, lo = o.xa, hi = o.xb;
    auto edge = [&](double r, bool under) {
        if (under == (a > 0))
            hi = std::min(hi, r / a + 2);
        else
            lo = std::max(lo, r / a - 2);
    };
    if (j < o.at.y1 - 1)
        edge(j + 1 - c - o.back[4] * (ya + 0.5), true);
    if (j > o.at.y0)
        edge(j - my + 1 - c - o.back[4] * (yb - 0.5), false);
    int x0 = (int)std::floor(lo) - o.xa, x1 = (int)std::ceil(hi) - o.xa;
    return x0 < x1 ? std::pair{x0, x1} : std::pair{0, o.xb - o.xa};
}

template <int M, class F, class L>
void area_short(CoverRowsT<F, L>& c, const typename CoverRowsT<F, L>::Op& o, typename F::T* d, int k0, int m, int64_t v)
{
    bool kept = o.form == kFormLines;
    const uint32_t* lb = kept ? c.kept.px.data() : c.lines.data() + o.line;
    const int *tag = kept ? c.kept.at.data() : c.tags.data() + o.tag, *tab = c.area.data() + o.yw;
    size_t n = (size_t)(o.xb - o.xa);
    int32_t dv = (int32_t)o.dv, vv = (int32_t)(v + o.hy);
    int ja = vv >> 16, jb = (vv + (m - 1) * dv) >> 16, lo = std::min(ja, jb), hi = std::max(ja, jb) + M;
    if (c.ln.size() < (size_t)(hi - lo))
        c.ln.resize((size_t)(hi - lo));
    int at = std::clamp(lo, o.at.y0, o.at.y1 - 1), slot = at % o.ring;
    for (int j = lo; j < hi; j++) {
        if (int q = std::clamp(j, o.at.y0, o.at.y1 - 1); q != at) {
            at = q;
            slot = ring_next(slot, o.ring);
        }
        if (const int* t = tag + 3 * (size_t)slot; t[0] != at || t[1] == t[2]) {
            auto [x0, x1] =
                area_cols(o, at, kept ? c.kept.made.ya : o.ya, kept ? c.kept.made.yb : o.yb, o.my, o.hy);
            smooth_line(c, o, at, slot, x0, x1);
        }
        c.ln[(size_t)(j - lo)] = lb + (size_t)slot * n;
    }
    const uint32_t* const* ln = c.ln.data();
    auto px = [&](int i) {
        const uint32_t* const* p = ln + ((vv >> 16) - lo);
        const int* wt = tab + (size_t)((vv >> 8) & 255) * M;
        vv += dv;
        return Filt<F>::fold(area_sum<F, M>([p, x = k0 + i](int t) { return p[t][x]; }, wt));
    };
    if constexpr (std::is_same_v<F, R565>)
        pair_span(d, 0, m, px);
    else
        for (int i = 0; i < m; i++)
            d[i] = px(i);
}

template <class F, class L>
void area_span(CoverRowsT<F, L>& c, const typename CoverRowsT<F, L>::Op& o, typename F::T* d, int k0, int m, int64_t v)
{
    int n = o.xb - o.xa, my = o.my;
    int32_t dv = (int32_t)o.dv;
    uint32_t ad = (uint32_t)(dv < 0 ? -dv : dv);
    if (ad > 65536 / kAreaRun && m > 0) {
        if (my == 3)
            area_short<3>(c, o, d, k0, m, v);
        else
            area_short<4>(c, o, d, k0, m, v);
        return;
    }
    auto line = [&](int j) { return std::clamp(j, o.at.y0, o.at.y1 - 1); };
    auto walk = [&](auto&& at) {
        int32_t vv = (int32_t)(v + o.hy);
        for (int x = k0, e; x < k0 + m; x = e) {
            int run = k0 + m - x;
            if (dv) {
                uint32_t f = (uint32_t)vv & 0xFFFF, r = dv > 0 ? 0xFFFF - f : f;
                uint32_t q = (uint32_t)((uint64_t)r * o.rd >> 32);
                if ((uint64_t)(q + 1) * ad <= r)
                    q++;
                run = (int)std::min<uint32_t>((uint32_t)run, q + 1);
            }
            e = x + run;
            at(x, e, vv >> 16, vv);
            vv += run * dv;
        }
    };
    struct Need {
        int j, a, b;
    };
    Need need[2 * kAreaTaps];
    int nn = 0;
    walk([&](int x, int e, int j, int32_t) {
        int lo = line(j), hi = line(j + my - 1);
        for (int i = 0; i < nn;)
            if (need[i].j < lo || need[i].j > hi) {
                smooth_line(c, o, need[i].j, need[i].j % o.ring, need[i].a, need[i].b);
                need[i] = need[--nn];
            } else {
                i++;
            }
        for (int jl = lo; jl <= hi; jl++) {
            int i = 0;
            while (i < nn && need[i].j != jl)
                i++;
            if (i < nn)
                need[i].b = e;
            else
                need[nn++] = {jl, x, e};
        }
    });
    for (int i = 0; i < nn; i++)
        smooth_line(c, o, need[i].j, need[i].j % o.ring, need[i].a, need[i].b);
    const uint32_t* lb = o.form == kFormLines ? c.kept.px.data() : c.lines.data() + o.line;
    const int* tab = c.area.data() + o.yw;
    walk([&](int x, int e, int j, int32_t vv) {
        const uint32_t* ln[kAreaTaps];
        for (int t = 0; t < my; t++)
            ln[t] = lb + (size_t)(line(j + t) % o.ring) * n;
        for (int k = x; k < e; k++, vv += dv) {
            const int* wt = tab + (size_t)((vv >> 8) & 255) * my;
            typename Filt<F>::Acc s;
            for (int t = 0; t < my; t++)
                s.add(ln[t][k], wt[t]);
            d[k - k0] = Filt<F>::fold(s.done());
        }
    });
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
        if (o.my) {
            const int* ay = c.area.data() + o.yw + (size_t)ky * (1 + o.my);
            const uint32_t* ln[kAreaTaps];
            for (int t = 0; t < o.my; t++)
                ln[t] = smooth_line(c, o, ay[0] + t, (ay[0] + t) % o.ring, 0, n);
            out_area<F>(d, ln, ay + 1, o.my, n);
        } else if (o.form == kFormRows) {
            rows_lerp(c, o, ky, fy, d);
        } else {
            int s0 = fy[0] % o.ring, s1 = fy[1] == fy[0] ? s0 : ring_next(s0, o.ring);
            const uint32_t* a = smooth_line(c, o, fy[0], s0, 0, n);
            const uint32_t* b = smooth_line(c, o, fy[1], s1, 0, n);
            out_row<F>(d, a, b, fy[2], n);
        }
    } else if (o.my) {
        area_span(c, o, d, k0, m, v);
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
        if constexpr (std::is_same_v<F, X888>) {
            const bool kept = o.form == kFormLines;
            const int* tag = kept ? c.kept.at.data() : c.tags.data() + o.tag;
            const int32_t va = (int32_t)(v - 32768), vb = va + (m - 1) * dv;
            const int hi = std::clamp((std::max(va, vb) >> 16) + 1, o.at.y0, o.at.y1 - 1);
            int j = std::clamp(std::min(va, vb) >> 16, o.at.y0, o.at.y1 - 1);
            for (int s = j % o.ring; j <= hi; j++, s = ring_next(s, o.ring))
                if (const int* t = tag + 3 * (size_t)s; t[0] != j || t[1] == t[2]) {
                    auto [x0, x1] = kept || ad <= 512 ? std::pair{0, n} : area_cols(o, j, o.ya, o.yb, 2, -32768);
                    smooth_line(c, o, j, s, x0, x1);
                }
        } else {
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
        }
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

template <class F> struct Grid;

template <> struct Grid<R565> {
    static constexpr uint32_t kHalf = 0x7FEFF9FF, kOut = 0x07E0F81F, kRound = 0x02008010;
    static uint32_t node(uint32_t a, uint32_t b, uint32_t c, uint32_t d, uint32_t u, uint32_t v)
    {
        uint32_t x = u >> 11 & 31, y = v >> 11 & 31, k = (x * y + 16) >> 5;
        uint32_t s = spread565((uint16_t)a) * (32 - x - y + k) + spread565((uint16_t)b) * (x - k) +
                     spread565((uint16_t)c) * (y - k) + spread565((uint16_t)d) * k;
        return s >> 1 & kHalf;
    }
    static uint32_t mid(uint32_t a, uint32_t b) { return (a + b) >> 1 & kHalf; }
    static uint32_t out(uint32_t a, uint32_t b) { return (a + b + kRound) >> 5 & kOut; }
    static uint32_t join(uint32_t rb, uint32_t g) { return (rb >> 5 & 0xF81F) | (g >> 5 & 0x07E00000); }
    static uint32_t turn(uint32_t w) { return w >> 16 | w << 16; }
};

template <> struct Grid<X888> {
    static uint32_t node(uint32_t a, uint32_t b, uint32_t c, uint32_t d, uint32_t u, uint32_t v)
    {
        int x = u >> 8 & 255, y = v >> 8 & 255;
        return lerp888(lerp888(a, b, x), lerp888(c, d, x), y);
    }
    static uint32_t mid(uint32_t a, uint32_t b) { return (a & b) + ((a ^ b) >> 1 & 0x7F7F7F); }
};

constexpr int kBlendRows = 128, kBlendRing = board::kMvMixRows;
static_assert((kBlendRing & (kBlendRing - 1)) == 0, "the rows of a mix are a ring");
constexpr uint32_t kBlendShare = 32;

template <class L>
void blend_row(CoverRowsT<R565, L>& c, const typename CoverRowsT<R565, L>::Op& o, int j, uint16_t* d, int ua, int ub)
{
    auto& b = c.blend;
    const int lw = b.level.w, m = j >> 1, near = std::clamp(m + (j & 1 ? 1 : -1), 0, b.level.h - 1), i0 = ua >> 1,
              i1 = (ub + 1) >> 1;
    auto level = [&](int k) {
        const int t = k & 1;
        uint32_t* q = b.rows.data() + (size_t)t * (size_t)(lw + 2);
        const uint16_t* s = b.level.row(k);
        auto fill = [&](int from, int to) {
            for (int i = std::max(from, 1), e = std::min(to, lw + 1); i < e; i++)
                q[i] = spread565(s[i - 1]);
            if (from < 1 && to > 0)
                q[0] = spread565(s[0]);
            if (from < lw + 2 && to > lw + 1)
                q[lw + 1] = spread565(s[lw - 1]);
        };
        if (b.tag[t] != k) {
            b.tag[t] = k;
            b.lo[t] = b.hi[t] = i0;
        }
        if (i0 < b.lo[t]) {
            fill(i0, b.lo[t]);
            b.lo[t] = i0;
        }
        if (i1 + 2 > b.hi[t]) {
            fill(b.hi[t], i1 + 2);
            b.hi[t] = i1 + 2;
        }
        return q;
    };
    const uint32_t *p = level(m), *n = m == near ? p : level(near);
    const uint32_t wp = b.wp, wb = b.wb, kb = b.k[2], kg = b.k[1], kr = b.k[0], round = 0x00401002u;
    const uint16_t* s = o.s.row(j);
    uint32_t v0 = 3 * p[i0] + n[i0], v1 = 3 * p[i0 + 1] + n[i0 + 1];
    for (int i = i0; i < i1; i++) {
        uint32_t v2 = 3 * p[i + 2] + n[i + 2], t = 3 * v1 + round, x = (t + v0) >> 2, z = (t + v2) >> 2;
        v0 = v1;
        v1 = v2;
        uint32_t f = *(const PixPair*)(s + 2 * i);
        uint32_t bl = (f & 0x001F001Fu) * wp + ((x & 0x7F) | (z & 0x7F) << 16) * wb + kb,
                 rd = (f >> 11 & 0x001F001Fu) * wp + ((x >> 11 & 0x7F) | (z >> 11 & 0x7F) << 16) * wb + kr,
                 gr = (f >> 5 & 0x003F003Fu) * wp + ((x >> 21 & 0xFF) | (z >> 21 & 0xFF) << 16) * wb + kg;
        *(PixPair*)(d + 2 * i) = (bl >> 10 & 0x001F001Fu) | (gr >> 10 & 0x003F003Fu) << 5 |
                                 (rd >> 10 & 0x001F001Fu) << 11;
    }
}

template <class L>
void level_row(CoverRowsT<R565, L>& c, const typename CoverRowsT<R565, L>::Op& o, int j, uint16_t* d, int ua, int ub)
{
    auto& b = c.blend;
    const uint32_t wp = b.wp, wb = 4 * b.wb, kb = b.k[2], kg = b.k[1], kr = b.k[0];
    const uint16_t *s = o.s.row(j), *q = b.level.row(j);
    for (int i = ua; i < ub; i += 2) {
        uint32_t f = *(const PixPair*)(s + i), g = *(const PixPair*)(q + i);
        uint32_t bl = (f & 0x001F001Fu) * wp + (g & 0x001F001Fu) * wb + kb,
                 rd = (f >> 11 & 0x001F001Fu) * wp + (g >> 11 & 0x001F001Fu) * wb + kr,
                 gr = (f >> 5 & 0x003F003Fu) * wp + (g >> 5 & 0x003F003Fu) * wb + kg;
        *(PixPair*)(d + i) = (bl >> 10 & 0x001F001Fu) | (gr >> 10 & 0x003F003Fu) << 5 |
                             (rd >> 10 & 0x001F001Fu) << 11;
    }
}

template <class L>
void mixed_row(CoverRowsT<R565, L>& c, const typename CoverRowsT<R565, L>::Op& o, int j, uint16_t* d, int ua, int ub)
{
    (o.grid ? level_row<L> : blend_row<L>)(c, o, j, d, ua, ub);
}

inline uint32_t veil_px(uint32_t p, uint32_t s, uint32_t wp, uint32_t ws, uint32_t krb, uint32_t kg)
{
    uint32_t rb = (p & 0xFF00FF) * wp + (s & 0xFF00FF) * ws + krb,
             g = (p >> 8 & 0xFF) * wp + (s >> 8 & 0xFF) * ws + kg;
    return (rb >> 8 & 0xFF00FF) | (g & 0xFF00);
}

template <class L> const uint32_t* half_row(CoverRowsT<X888, L>& c, int k, int lo, int hi)
{
    auto& b = c.blend;
    if (!b.under.px && !b.tone)
        return b.level.row(k);
    const int t = k & 1;
    uint32_t* q = b.rows.data() + (size_t)t * (size_t)b.level.w;
    const uint32_t *p = b.under.px ? b.under.row(k) : nullptr, *s = b.level.row(k), wp = b.wp, wb = b.wb, krb = b.k[0],
                   kg = b.k[1];
    auto fill = [&](int from, int to) {
        if (!p) {
            std::copy(s + from, s + to, q + from);
            tone_span<X888>(q + from, to - from, *b.tone);
            return;
        }
        if (!b.veil_a) {
            for (int i = from; i < to; i++)
                q[i] = blend_px(p[i], s[i], (int)wb);
            return;
        }
        for (int i = from; i < to; i++)
            q[i] = veil_px(p[i], s[i], wp, wb, krb, kg);
    };
    if (b.tag[t] != k) {
        b.tag[t] = k;
        b.lo[t] = b.hi[t] = lo;
    }
    if (lo < b.lo[t]) {
        fill(lo, b.lo[t]);
        b.lo[t] = lo;
    }
    if (hi > b.hi[t]) {
        fill(b.hi[t], hi);
        b.hi[t] = hi;
    }
    return q;
}

template <class L>
void mixed_row(CoverRowsT<X888, L>& c, const typename CoverRowsT<X888, L>::Op& o, int j, uint32_t* d, int ua, int ub)
{
    auto& b = c.blend;
    const int lw = b.level.w, m = j >> 1, near = std::clamp(m + (j & 1 ? 1 : -1), 0, b.level.h - 1), i0 = ua >> 1,
              i1 = std::min((ub + 1) >> 1, lw), lo = std::max(i0 - 1, 0), hi = std::min(i1 + 1, lw);
    const uint32_t *p = half_row(c, m, lo, hi), *n = m == near ? p : half_row(c, near, lo, hi);
    auto up = [](uint32_t x, uint32_t y) { return (x | y) - ((x ^ y) >> 1 & 0x7F7F7F); };
    auto down = [](uint32_t x, uint32_t y) { return (x & y) + ((x ^ y) >> 1 & 0x7F7F7F); };
    auto at = [&](int i) { return down(up(p[i], n[i]), p[i]); };
    auto each = [&](auto put) {
        uint32_t v = at(i0), m0 = up(at(lo), v);
        for (int i = i0; i < i1; i++) {
            uint32_t v1 = i + 1 < hi ? at(i + 1) : v, m1 = up(v, v1);
            put(2 * i, down(m0, v), down(m1, v));
            v = v1;
            m0 = m1;
        }
    };
    if (b.under.px) {
        each([d](int x, uint32_t l, uint32_t r) {
            d[x] = l;
            d[x + 1] = r;
        });
        return;
    }
    const uint32_t *s = o.s.row(j), wp = b.wp, wb = b.wb, krb = b.k[0], kg = b.k[1];
    if (b.tone) {
        uint32_t* q = b.rows.data() + 2 * (size_t)lw;
        std::copy(s + 2 * i0, s + 2 * i1, q + 2 * i0);
        tone_span<X888>(q + 2 * i0, 2 * (i1 - i0), *b.tone);
        s = q;
    }
    if (!b.veil_a) {
        each([=](int x, uint32_t l, uint32_t r) {
            d[x] = blend_px(s[x], l, (int)wb);
            d[x + 1] = blend_px(s[x + 1], r, (int)wb);
        });
        return;
    }
    each([=](int x, uint32_t l, uint32_t r) {
        d[x] = veil_px(s[x], l, wp, wb, krb, kg);
        d[x + 1] = veil_px(s[x + 1], r, wp, wb, krb, kg);
    });
}

template <class F, class L>
SurfaceT<F, L> blend_rows(CoverRowsT<F, L>& c, const typename CoverRowsT<F, L>::Op& o, int v0, int v1)
{
    auto& b = c.blend;
    const size_t st = (size_t)o.s.w;
    const int j0 = std::clamp(v0 - 1, 0, o.s.h - 1), j1 = std::clamp(v1 + 2, j0 + 1, o.s.h);
    if constexpr (std::is_same_v<F, X888>) {
        b.done = std::max(b.done, j0);
    } else if (b.done < j0) {
        b.from = b.done = j0;
    } else if (j1 > b.from + kBlendRows) {
        std::copy(b.px.begin() + (ptrdiff_t)((size_t)(j0 - b.from) * st),
                  b.px.begin() + (ptrdiff_t)((size_t)(b.done - b.from) * st), b.px.begin());
        b.from = j0;
    }
    const double *k = o.back, a = k[0] - k[1] * k[3] / k[4], q = k[1] / k[4], e = k[2] - q * k[5],
                 reach = o.grid ? 0.5 : 0, top = k[4] * (o.ya - (o.grid ? 1 : 0)) + k[5] - reach,
                 low = k[4] * (o.yb + (o.grid ? 2 : 0)) + k[5] + reach;
    for (; b.done < j1; b.done++) {
        double l = o.xa + (o.grid ? -0.5 : 0.5), r = o.xb - 0.5;
        if (std::abs(k[3]) > 1e-6) {
            const double f = (b.done - low) / k[3], g = (b.done + 1 - top) / k[3], from = l, to = r;
            l = std::clamp(std::min(f, g), from, to);
            r = std::clamp(std::max(f, g), from, to);
        }
        double x0 = a * l + e, x1 = a * r + e, y0 = q * b.done, y1 = q * (b.done + 1);
        int ua = std::clamp((int)std::floor(std::min(x0, x1) + std::min(y0, y1)) - 1, 0, o.s.w - 2) & ~1,
            ub = std::clamp((int)std::ceil(std::max(x0, x1) + std::max(y0, y1)) + 2, ua + 2, o.s.w);
        const int at = std::is_same_v<F, X888> ? b.done & (b.rows_held - 1) : b.done - b.from;
        mixed_row(c, o, b.done, b.px.data() + (size_t)at * st, ua, ub);
    }
    SurfaceT<F, L> s = o.s;
    s.stride = o.s.w;
    s.px = (typename F::T*)((uintptr_t)b.px.data() - (uintptr_t)b.from * st * sizeof(typename F::T));
    return s;
}

#if defined(__aarch64__)
inline void grid_quad(uint32_t* h, const uint32_t* p, size_t st, uint32_t iu, uint32_t iv, uint32_t su, uint32_t sv)
{
    uint32x2_t a[4], b[4];
    uint32_t u[4], v[4];
    for (int i = 0; i < 4; i++, iu += su, iv += sv) {
        const uint32_t* s = p + (size_t)(iv >> 16) * st + (iu >> 16);
        a[i] = vld1_u32(s);
        b[i] = vld1_u32(s + st);
        u[i] = iu;
        v[i] = iv;
    }
    auto part = [](const uint32_t* w) {
        return vmulq_n_u32(vandq_u32(vshrq_n_u32(vld1q_u32(w), 8), vdupq_n_u32(255)), 0x01010101);
    };
    const uint32x4_t a0 = vcombine_u32(a[0], a[1]), a1 = vcombine_u32(a[2], a[3]), b0 = vcombine_u32(b[0], b[1]),
                     b1 = vcombine_u32(b[2], b[3]), x = part(u);
    vst1q_u32(h, lerp4(lerp4(vuzp1q_u32(a0, a1), vuzp2q_u32(a0, a1), x),
                       lerp4(vuzp1q_u32(b0, b1), vuzp2q_u32(b0, b1), x), part(v)));
}

inline int mid_quads(uint32_t* d, const uint32_t* a, const uint32_t* b, int n)
{
    int x = 0;
    for (; x + 4 <= n; x += 4)
        vst1q_u32(d + x, vreinterpretq_u32_u8(vhaddq_u8(vreinterpretq_u8_u32(vld1q_u32(a + x)),
                                                        vreinterpretq_u8_u32(vld1q_u32(b + x)))));
    return x;
}

inline int pair_quads(uint32_t* d, const uint32_t* q, int n)
{
    int x = 0;
    for (; x + 8 <= n; x += 8, q += 4) {
        const uint32x4_t a = vld1q_u32(q), b = vld1q_u32(q + 1);
        vst2q_u32(d + x, (uint32x4x2_t{{a, vreinterpretq_u32_u8(vhaddq_u8(vreinterpretq_u8_u32(a),
                                                                         vreinterpretq_u8_u32(b)))}}));
    }
    return x;
}
#endif

template <class F, class L>
void grid_line(const typename CoverRowsT<F, L>::Op& o, uint32_t* h, int y, int m)
{
    const Rect& at = o.at;
    auto fixed = [&](const double* k) {
        return std::llround((k[0] * (o.ax + 0.5) + k[1] * (y + 0.5) + k[2] - 0.5) * 65536);
    };
    int64_t u = fixed(o.back), v = fixed(o.back + 3), du = 2 * o.du, dv = 2 * o.dv, lo = 0, hi = m;
    walk_inside(u, du, at.x0, at.x1 - 1, lo, hi);
    walk_inside(v, dv, at.y0, at.y1 - 1, lo, hi);
    lo = std::clamp(lo, (int64_t)0, (int64_t)m);
    hi = std::clamp(hi, lo, (int64_t)m);
    auto edge = [&](int64_t i) {
        int64_t a = std::clamp(u + i * du, (int64_t)at.x0 << 16, (int64_t)(at.x1 - 1) << 16),
                b = std::clamp(v + i * dv, (int64_t)at.y0 << 16, (int64_t)(at.y1 - 1) << 16);
        int s = (int)(a >> 16), t = (int)(b >> 16), s1 = std::min(s + 1, at.x1 - 1), t1 = std::min(t + 1, at.y1 - 1);
        h[i] = Grid<F>::node(o.s.at(s, t), o.s.at(s1, t), o.s.at(s, t1), o.s.at(s1, t1), (uint32_t)a, (uint32_t)b);
    };
    for (int64_t i = 0; i < lo; i++)
        edge(i);
    const typename F::T* p = o.s.px + o.s.index(0, 0);
    const size_t st = (size_t)o.s.stride;
    uint32_t iu = (uint32_t)(u + lo * du), iv = (uint32_t)(v + lo * dv);
    const uint32_t su = (uint32_t)du, sv = (uint32_t)dv;
    uint32_t *q = h + lo, *e = h + hi;
#if defined(__aarch64__)
    if constexpr (std::is_same_v<F, X888>)
        for (; q + 4 <= e; q += 4, iu += 4 * su, iv += 4 * sv)
            grid_quad(q, p, st, iu, iv, su, sv);
#endif
    for (; q < e; q++, iu += su, iv += sv) {
        const typename F::T *a = p + (size_t)(iv >> 16) * st + (iu >> 16), *b = a + st;
        *q = Grid<F>::node(a[0], a[1], b[0], b[1], iu, iv);
    }
    for (int64_t i = hi; i < m; i++)
        edge(i);
}

template <class F, class L>
const uint32_t* grid_row(CoverRowsT<F, L>& c, const typename CoverRowsT<F, L>::Op& o, int y)
{
    int y0 = o.ya & ~1, r = y - y0, m = o.ring;
    uint32_t* base = c.lines.data() + o.line;
    int* tag = c.tags.data() + o.tag;
    auto line = [&](int k) {
        uint32_t* h = base + (size_t)(k & 1) * m;
        if (tag[k & 1] != k) {
            grid_line<F, L>(o, h, y0 + 2 * k, m);
            tag[k & 1] = k;
        }
        return h;
    };
    const uint32_t* a = line(r >> 1);
    if (!(r & 1))
        return a;
    const uint32_t* b = line((r >> 1) + 1);
    uint32_t* q = base + 2 * (size_t)m;
    int i = 0;
#if defined(__aarch64__)
    if constexpr (std::is_same_v<F, X888>)
        i = mid_quads(q, a, b, m);
#endif
    for (; i < m; i++)
        q[i] = Grid<F>::mid(a[i], b[i]);
    return q;
}

template <class F, class L>
void grid_span(CoverRowsT<F, L>& c, const typename CoverRowsT<F, L>::Op& o, int y, typename F::T* d, int xa, int xb)
{
    if constexpr (std::is_same_v<F, R565>)
        if (o.blend) {
            typename CoverRowsT<F, L>::Op t = o;
            double x = o.back[3] * 2 * o.ring,
                   v = o.back[3] * (o.ax + 0.5) + o.back[4] * ((y & ~1) + 0.5) + o.back[5] - 0.5;
            t.s = blend_rows(c, o, (int)std::floor(v + std::min(x, 0.0)),
                             (int)std::floor(v + std::max(x, 0.0) + 3 * o.back[4]) + 1);
            t.blend = false;
            grid_span(c, t, y, d, xa, xb);
            return;
        }
    const uint32_t* h = grid_row(c, o, y);
    int k = xa - o.ax, n = xb - xa, x = 0;
    if constexpr (std::is_same_v<F, R565>) {
        auto at = [&](int i) { return Grid<F>::out(h[i >> 1], h[(i + 1) >> 1]); };
        if (k & 1 && n > 0)
            d[x++] = fold565(at(k));
        if (!((uintptr_t)(d + x) & 2)) {
            const uint32_t* q = h + ((k + x) >> 1);
            for (; x + 2 <= n; x += 2, q++) {
                uint32_t a = q[0] + q[0] + Grid<F>::kRound, b = q[0] + q[1] + Grid<F>::kRound;
                *(PixPair*)(d + x) = Grid<F>::join(a, b) | Grid<F>::turn(Grid<F>::join(b, a));
            }
        }
        for (; x < n; x++)
            d[x] = fold565(at(k + x));
    } else {
        if (k & 1 && n > 0)
            d[x++] = Grid<F>::mid(h[k >> 1], h[(k + 1) >> 1]);
        const uint32_t* q = h + ((k + x) >> 1);
#if defined(__aarch64__)
        const int quads = pair_quads(d + x, q, n - x);
        x += quads;
        q += quads / 2;
#endif
        for (; x + 2 <= n; x += 2, q++) {
            d[x] = q[0];
            d[x + 1] = Grid<F>::mid(q[0], q[1]);
        }
        if (x < n)
            d[x] = q[0];
    }
}

template <class L>
void grid_mix(CoverRowsT<R565, L>& c, const typename CoverRowsT<R565, L>::Op& o, int y, uint16_t* d, int xa, int xb)
{
    using G = Grid<R565>;
    const uint32_t *h = grid_row(c, o, y), a5 = (uint32_t)alpha5(o.a);
    int k = xa - o.ax, n = xb - xa, x = 0;
    auto over = [a5](uint32_t g, uint32_t s) { return (g + (((s - g) * a5 + 0x02008010u) >> 5)) & G::kOut; };
    auto one = [&](int i) {
        int j = k + i;
        d[i] = fold565(over(spread565(d[i]), G::out(h[j >> 1], h[(j + 1) >> 1])));
    };
    if (k & 1 && n > 0)
        one(x++);
    if (!((uintptr_t)(d + x) & 2)) {
        const uint32_t* q = h + ((k + x) >> 1);
        for (; x + 2 <= n; x += 2, q++) {
            uint32_t w = *(const PixPair*)(d + x), a = q[0] + q[0] + G::kRound, b = q[0] + q[1] + G::kRound;
            *(PixPair*)(d + x) = over(w & G::kOut, G::join(a, b)) |
                                 G::turn(over(G::turn(w) & G::kOut, G::join(b, a)));
        }
    }
    for (; x < n; x++)
        one(x);
}

inline uint32_t weigh_px(uint32_t p, uint32_t w)
{
    return ((p & 0xFF00FF) * w >> 8 & 0xFF00FF) | ((p & 0xFF00) * w >> 8 & 0xFF00);
}

inline uint32_t shares_px(uint32_t p, uint32_t q, uint32_t wp, uint32_t wq, uint32_t krb, uint32_t kg)
{
    return (((p & 0xFF00FF) * wp + (q & 0xFF00FF) * wq + krb) >> 8 & 0xFF00FF) |
           (((p & 0xFF00) * wp + (q & 0xFF00) * wq + kg) >> 8 & 0xFF00);
}

template <class L> const uint32_t* half_node(CoverRowsT<X888, L>& c, int at, int k)
{
    const auto& o = c.ops[(size_t)at];
    const int m = o.ring;
    uint32_t *base = c.lines.data() + o.line, *q = base + (size_t)(2 + (k & 1)) * m;
    int* tag = c.tags.data() + o.tag;
    if (tag[2 + (k & 1)] == k)
        return q;
    const int *i0 = c.fine.data() + o.fine, *i1 = i0 + 2 * m, *wt = i1 + 2 * m, *e = wt + 2 * m + 6 * (size_t)k;
    auto across = [&](int j) {
        uint32_t* h = base + (size_t)(j & 1) * m;
        if (tag[j & 1] != j) {
            const uint32_t* s = o.s.row(j);
            for (int i = 0; i < m; i++)
                h[i] = lerp888(s[i0[2 * i]], s[i1[2 * i]], wt[2 * i]);
            tag[j & 1] = j;
        }
        return h;
    };
    const uint32_t *a = across(e[0]), *b = across(e[1]), *under = at > o.first ? half_node(c, at - 1, k) : nullptr;
    const uint32_t w = (uint32_t)o.a;
    tag[2 + (k & 1)] = k;
    if (o.mix && !under && !o.tone) {
        const uint32_t wb = (uint32_t)e[2] * w >> 8, wa = w - wb;
        for (int i = 0; i < m; i++)
            q[i] = shares_px(a[i], b[i], wa, wb, 0xFF00FF, 0xFF00);
        return q;
    }
    for (int i = 0; i < m; i++)
        q[i] = lerp888(a[i], b[i], e[2]);
    if (o.tone)
        tone_span<X888>(q, m, *o.tone);
    const bool whole = under && c.ops[(size_t)at - 1].share == 0;
    if (under)
        for (int i = 0; i < m; i++)
            q[i] = whole ? lerp888(under[i], q[i], (int)w) : shares_px(under[i], q[i], 256 - w, w, 0, 0);
    else if (o.mix)
        for (int i = 0; i < m; i++)
            q[i] = shares_px(q[i], 0, w, 0, 0xFF00FF, 0xFF00);
    return q;
}

template <class L> const uint32_t* half_line(CoverRowsT<X888, L>& c, const typename CoverRowsT<X888, L>::Op& o, int y)
{
    const int r = y - (o.ya & ~1), m = o.ring, at = (int)(&o - c.ops.data());
    const uint32_t* a = half_node(c, at, r >> 1);
    if (!(r & 1))
        return a;
    const uint32_t* b = half_node(c, at, (r >> 1) + 1);
    uint32_t* q = c.lines.data() + o.line + 4 * (size_t)m;
    for (int i = 0; i < m; i++)
        q[i] = (a[i] | b[i]) - ((a[i] ^ b[i]) >> 1 & 0x7F7F7F);
    return q;
}

template <class L>
void half_draw(CoverRowsT<X888, L>& c, const typename CoverRowsT<X888, L>::Op& o, int y, uint32_t* d, int xa, int n)
{
    const int k = xa - o.ax;
    const uint32_t* q = half_line(c, o, y) + (k >> 1);
    auto each = [&](auto one, auto two) {
        int x = 0;
        if (k & 1 && n > 0) {
            one(x++, Grid<X888>::mid(q[0], q[1]));
            q++;
        }
        for (uint32_t s = q[0]; x + 2 <= n; x += 2) {
            const uint32_t e = *++q;
            two(x, s, Grid<X888>::mid(s, e));
            s = e;
        }
        if (x < n)
            one(x, q[0]);
    };
    const uint32_t w = (uint32_t)o.share;
    if (w == 0) {
        each([d](int x, uint32_t s) { d[x] = s; },
             [d](int x, uint32_t s, uint32_t e) {
                 d[x] = s;
                 d[x + 1] = e;
             });
    } else if (o.first == 1 && c.ops[0].weigh >= 0) {
        const uint32_t* u = c.held.data() + c.ops[0].keep;
        each([d, u](int x, uint32_t s) { d[x] = u[x] + s; },
             [d, u](int x, uint32_t s, uint32_t e) {
                 const uint32_t p = u[x], r = u[x + 1];
                 d[x] = p + s;
                 d[x + 1] = r + e;
             });
    } else {
        each([d, w](int x, uint32_t s) { d[x] = weigh_px(d[x], w) + s; },
             [d, w](int x, uint32_t s, uint32_t e) {
                 const uint32_t p = d[x], r = d[x + 1], g = ((p >> 8 & 0xFF) | (r << 8 & 0xFF0000)) * w;
                 d[x] = (((p & 0xFF00FF) * w >> 8 & 0xFF00FF) | (g & 0xFF00)) + s;
                 d[x + 1] = (((r & 0xFF00FF) * w >> 8 & 0xFF00FF) | (g >> 16 & 0xFF00)) + e;
             });
    }
}

template <class F, class L>
void smooth_draw(CoverRowsT<F, L>& c, const typename CoverRowsT<F, L>::Op& o, int y, typename F::T* row, int xa, int xb,
                 int64_t v)
{
    using T = typename F::T;
    int n = xb - xa;
    bool shot = o.mix || o.over;
    if constexpr (kHalfLevel<F>)
        if (o.half) {
            if (!o.merged)
                half_draw(c, o, y, row + xa, xa, n);
            return;
        }
    if constexpr (std::is_same_v<F, R565>)
        if (o.grid && shot && !o.tone && o.a < 256) {
            grid_mix(c, o, y, row + xa, xa, xb);
            return;
        }
    T* d = (shot && o.a < 256 ? c.tmp.data() : row) + xa;
    if (!shot && o.a <= 0) {
        std::fill(d, d + n, o.v);
        return;
    }
    if (o.grid)
        grid_span(c, o, y, d, xa, xb);
    else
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
        lerp565_span(row + xa, row + xa, d, 0, n, alpha5(o.a));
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
                       uint32_t toward, int a, const ToneT<F>* tone, bool smooth, uint32_t gen, bool area, bool grid)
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
    if (grid) {
        grid_lines(c, o);
    } else if (smooth) {
        smooth_affine(c, o, inv, area);
        if (c.keep && c.ops.empty())
            smooth_kept(c, o, pose_of(c, o, gen, 0, 0, 0));
        if (!o.form)
            smooth_ring(c, o);
    }
    c.ops.push_back(o);
}

template <class F, class L>
bool cover_rows_blend(CoverRowsT<F, L>& c, const SurfaceT<F, L>& level, const double* h, int a, uint32_t veil,
                      int veil_a)
{
    if constexpr (!kRowBlend<F>) {
        return false;
    } else if constexpr (std::is_same_v<F, X888>) {
        double inv[9];
        if (c.exact || c.ops.size() != 1 || a <= 0 || a >= 256 || !mat3_invert(h, inv))
            return false;
        auto o = c.ops[0];
        const bool two = o.grid;
        const int f = two ? 1 : 2;
        if (o.blend || !o.affine || o.over || o.smooth != o.grid || o.tone || o.a < 256 || o.s.w != f * level.w ||
            o.s.h != f * level.h || !same_rect(o.at, Rect{0, 0, o.s.w, o.s.h}))
            return false;
        for (int i = 0; i < 6; i++)
            if (std::abs(f * inv[i] - o.back[i]) > (i % 3 == 2 ? 1.0 / 64 : 1.0 / 65536))
                return false;
        const SurfaceT<F, L> under = two ? o.s : SurfaceT<F, L>{};
        if (two) {
            o.grid = o.smooth = false;
            o.s.w *= 2;
            o.s.h *= 2;
            o.at = Rect{0, 0, o.s.w, o.s.h};
            for (double& v : o.back)
                v *= 2;
            o.du = std::llround(o.back[0] * 65536);
            o.dv = std::llround(o.back[3] * 65536);
        }
        const double most = std::abs(o.back[3]) * (o.xb - o.xa) + 3 * o.back[4] + 6;
        if (o.back[4] <= 0 || most > kBlendRing)
            return false;
        c.blend.rows_held = most > kBlendRing / 2 ? kBlendRing : kBlendRing / 2;
        c.blend.under = under;
        c.blend.tone = nullptr;
        blend_shares(c, level, a, F::pack(veil), std::clamp(veil_a, 0, 256));
        store_fit(c.blend.px, (size_t)kBlendRing * (size_t)o.s.w);
        o.blend = true;
        c.ops[0] = o;
        return true;
    } else {
        double inv[9];
        if (c.ops.size() != 1 || a <= 0 || a >= 256 || !mat3_invert(h, inv))
            return false;
        auto& o = c.ops[0];
        const int f = o.grid ? 1 : 2;
        const uint32_t v = R565::pack(veil), w = (uint32_t)std::clamp(veil_a, 0, 256),
                       wb = (8 * (uint32_t)alpha5(a) * (256 - w) + 128) >> 8, k[3] = {v >> 11, v >> 5 & 63, v & 31};
        if (o.blend || (!o.grid && wb > kBlendShare) || !o.affine || o.over || o.smooth != o.grid || o.tone ||
            o.a < 256 || o.s.w != f * level.w || o.s.h != f * level.h || (o.s.w & 1) ||
            !same_rect(o.at, Rect{0, 0, o.s.w, o.s.h}) || o.back[4] <= 0 ||
            std::abs(o.back[3]) * (o.xb - o.xa) + 3 * o.back[4] + 6 > kBlendRows / 2)
            return false;
        for (int i = 0; i < 6; i++)
            if (std::abs(f * inv[i] - o.back[i]) > (i % 3 == 2 ? 1.0 / 64 : 1.0 / 65536))
                return false;
        auto& b = c.blend;
        b.level = level;
        b.wb = wb;
        b.wp = 4 * (256 - w - wb);
        for (int i = 0; i < 3; i++)
            b.k[i] = (k[i] * 4 * w + 512) * 0x10001u;
        b.veil = (uint16_t)v;
        b.veil_a = (int)w;
        b.from = b.done = 0;
        b.tag[0] = b.tag[1] = -1;
        store_fit(b.px, (size_t)kBlendRows * (size_t)o.s.w);
        store_fit(b.rows, 2 * (size_t)(level.w + 2));
        o.blend = true;
        return true;
    }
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
                     const ToneT<F>* tone, bool smooth, bool area, bool grid)
{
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
    if (grid) {
        grid_lines(c, o);
    } else if (smooth) {
        smooth_affine(c, o, inv, area);
        smooth_ring(c, o);
    }
    shot_tmp(c);
    c.ops.push_back(o);
}

template <class F, class L>
void mix_homography(CoverRowsT<F, L>& c, const SurfaceT<F, L>& layer, Rect src, const SurfaceT<F, L>& dst, Rect clip,
                    const double* h, int a, bool nearest, const ToneT<F>* tone, bool area, bool grid)
{
    prof::Scope ps(prof::BlendScaled);
    cover_rows_begin(c, dst, clip);
    if (nearest || grid ? h[6] == 0 && h[7] == 0 && h[8] == 1 : affine_smooth(h, area))
        cover_rows_over(c, layer, src, clip, h, a, tone, !nearest, area, grid);
    else
        cover_rows_hom(c, layer, src, clip, h, a, nearest, tone);
    cover_rows_run(c);
}

template <class F, class L>
void mix_scaled_rect(CoverRowsT<F, L>& c, const SurfaceT<F, L>& layer, Rect src, const SurfaceT<F, L>& dst, Rect clip,
                     fx scale, fx tx, fx ty, int a, bool smooth, const ToneT<F>* tone, bool area)
{
    prof::Scope ps(prof::BlendScaled);
    cover_rows_begin(c, dst, clip);
    cover_rows_mix(c, layer, src, clip, scale, tx, ty, a, smooth, tone, area);
    cover_rows_run(c);
}

template <class F, class L>
void coverage_smooth_rect(CoverRowsT<F, L>& c, const SurfaceT<F, L>& layer, const uint8_t* mask, Rect src,
                          const SurfaceT<F, L>& dst, Rect clip, fx scale, fx tx, fx ty, uint32_t color, int a,
                          bool motion, bool dither)
{
    prof::Scope ps(prof::Coverage);
    cover_rows_begin(c, dst, clip);
    cover_rows_add(c, layer, mask, src, clip, scale, tx, ty, color, a, motion, nullptr, dither, true);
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
        if (board::kWarpPrefetch && o.next_ok)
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
    if constexpr (kRowBlend<F>)
        if (g && g->blend && c.blend.veil_a) {
            if constexpr (std::is_same_v<F, R565>) {
                Blend565 k(c.blend.veil, c.blend.veil_a);
                k.span(row + r.x0, row + r.x0, ga - r.x0);
                k.span(row + gb, row + gb, r.x1 - gb);
            } else {
                for (int x = r.x0; x < ga; x++)
                    row[x] = F::blend(row[x], c.blend.veil, c.blend.veil_a);
                for (int x = gb; x < r.x1; x++)
                    row[x] = F::blend(row[x], c.blend.veil, c.blend.veil_a);
            }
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
            if (o.soft) {
                int n = o.xb - o.xa;
                CoverPx<F> px{o.v, o.a, o.motion, o.dither};
                uint8_t th[4];
                const uint8_t* t = nullptr;
                if (px.dithers()) {
                    dither_row(th, o.xa, y);
                    t = th;
                }
                const int* f = c.fine.data() + o.fine;
                cover_soft(row + o.xa, o.s, o.mask, f, n, f + 3 * n + 3 * (y - o.ya), px, t);
                continue;
            }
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
            else if constexpr (std::is_same_v<F, X888>)
                kern::mix_span(row + xa, t + xa, o.a, xb - xa);
            else
                lerp565_span(row, row, t, xa, xb, alpha5(o.a));
            continue;
        }
        if (o.affine) {
            if (&o == g && spanned) {
                if constexpr (kRowBlend<F>)
                    if (o.blend) {
                        o.next_y = -1;
                        int64_t end = gv + (gb - ga - 1) * o.dv;
                        const auto s =
                            blend_rows(c, o, (int)(std::min(gv, end) >> 16), (int)(std::max(gv, end) >> 16));
                        if constexpr (std::is_same_v<F, X888>)
                            affine_walk<true>(
                                s, o.at, ga, gb, gu, gv, o.du, o.dv, [row](int x, T p) { row[x] = p; },
                                (uint32_t)c.blend.rows_held - 1);
                        else
                            affine_copy(s, o.at, row, ga, gb, gu, gv, o.du, o.dv);
                        continue;
                    }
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
            size_t at = o.s.row_at(j);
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
        if constexpr (kHalfLevel<F>)
            if (o.weigh >= 0) {
                if (j == o.last)
                    continue;
                const T* s = o.s.row(j);
                rows_ahead(c, o, y, j, sx, 0, n);
                T* t = c.blend.px.data();
                const int lo = sx[0], hi = sx[n - 1] + 1;
                if (o.tone) {
                    std::copy(s + lo, s + hi, t + lo);
                    tone_span<F>(t + lo, hi - lo, *o.tone);
                    s = t;
                }
                for (int x = lo; x < hi; x++)
                    t[x] = weigh_px(s[x], (uint32_t)o.weigh);
                for (int x = 0; x < n; x++)
                    held[x] = t[sx[x]];
                o.last = j;
                continue;
            }
        if (o.hold && j == o.last) {
            std::memcpy(d, held, (size_t)n * sizeof(T));
            continue;
        }
        const T* sr = nullptr;
        [[maybe_unused]] const T* nr = nullptr;
        if constexpr (std::is_same_v<F, X888> && kRowBlend<F>)
            if (o.blend) {
                mixed_row(c, o, j, c.blend.px.data(), sx[0] & ~1, sx[n - 1] + 1);
                sr = nr = c.blend.px.data();
            }
        if (!sr) {
            sr = o.s.row(j);
            nr = rows_ahead(c, o, y, j, sx, 4 * o.quads, n);
        }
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
                       fx scale, fx tx, fx ty, uint32_t ground, int a, bool motion, bool keyed, const MapsForms* forms)
{
    prof::Scope ps(prof::BlendScaledRect);
    rect_impl(layer, mask, src, dst, clip, scale, tx, ty, ground, a, motion, keyed, forms);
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
    premul_impl<F, L>(nullptr, nullptr, 0, layer, alpha, dst, scale, cx, cy, a, false);
}

template <class F, class L>
void mix_scaled_premul(const SurfaceT<F, L>& under, const SurfaceT<F, L>& over, int mix_a, const SurfaceT<F, L>& layer,
                       const uint8_t* alpha, const SurfaceT<F, L>& dst, fx scale, int cx, int cy, int a, bool motion)
{
    prof::Scope ps(prof::MixScaledPremul);
    premul_impl<F, L>(&under, &over, mix_a, layer, alpha, dst, scale, cx, cy, a, motion);
}

template <class F, class L>
void precompose_premul(const SurfaceT<F, L>& under, const SurfaceT<F, L>& layer, const uint8_t* alpha,
                       const SurfaceT<F, L>& dst, Rect band)
{
    prof::Scope ps(prof::BlendScaledPremul);
    Rect b = band.intersect(dst.rect()).intersect(layer.rect());
    if (b.empty())
        return;
    using T = typename F::T;
    for (int y = b.y0; y < b.y1; y++) {
        const T* u = under.row(y);
        const T* l = layer.row(y);
        const uint8_t* al = alpha + layer.row_at(y);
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
    if constexpr (std::is_same_v<F, R565>) {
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
                lerp565_span(d, u, o, 0, dst.w, k);
            else
                for (int x = 0; x < dst.w; x++)
                    d[x] = blend565(u[x], o[x], a);
        } else
            for (int x = 0; x < dst.w; x++)
                d[x] = F::blend(u[x], o[x], a);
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

template <class F, class L>
void blend_band(const SurfaceT<F, L>& layer, const SurfaceT<F, L>& dst, Rect b, int dx, int a,
                const typename F::T* g, const PaneExtent* ext)
{
    prof::Scope ps(prof::BlendBand);
    b = b.intersect(dst.rect());
    if (b.empty() || a <= 0)
        return;
    using T = typename F::T;
    int x0 = std::max(b.x0, dx), x1 = std::min(b.x1, layer.w + dx);
    if (x1 <= x0)
        return;
    if (!g) {
        for (int y = b.y0; y < b.y1; y++) {
            const T* s = layer.row(y) + x0 - dx;
            T* d = dst.row(y) + x0 - dst.x0;
            if (a >= 256)
                kern::copy_lines(d, s, x1 - x0);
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
            T* d = dst.row(y) + lo - dst.x0;
            if (a >= 256)
                kern::copy_lines(d, s, hi - lo);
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

#define FD_COMPOSE(F, L)                                                                                              \
    template void scrim<F, L>(const SurfaceT<F, L>&, const SurfaceT<F, L>&, uint32_t, int, bool);                     \
    template void scrim<F, L>(const SurfaceT<F, L>&, const SurfaceT<F, L>&, Rect, uint32_t, int, bool,                \
                              const FlatRowsT<F, L>*, bool);                                                          \
    template void flat_rows_build<F, L>(FlatRowsT<F, L>&, const SurfaceT<F, L>&, uint32_t);                           \
    template void blend_shifted<F, L>(const SurfaceT<F, L>&, const SurfaceT<F, L>&, Rect, int, int, bool);            \
    template void scrim_shifted<F, L>(const SurfaceT<F, L>&, const SurfaceT<F, L>&, const SurfaceT<F, L>&, uint32_t,  \
                                      int, Rect, int, int, bool, const PageShift<F, L>&);                             \
    template void coverage_scaled<F, L>(const SurfaceT<F, L>&, const uint8_t*, const SurfaceT<F, L>&, Rect, fx, int,  \
                                        int, uint32_t, int, bool);                                                    \
    template void blend_scaled<F, L>(const SurfaceT<F, L>&, const uint8_t*, const SurfaceT<F, L>&, fx, int, int,      \
                                     uint32_t, int, bool);                                                            \
    template void blend_scaled_rect<F, L>(const SurfaceT<F, L>&, const uint8_t*, Rect, const SurfaceT<F, L>&, Rect,   \
                                          fx, fx, fx, uint32_t, int, bool, bool, const MapsForms*);                   \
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

FD_COMPOSE(X888, Rows)
FD_COMPOSE(R565, Rows)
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
                                        int, const ToneT<F>*, bool, uint32_t, bool);                                  \
    template void cover_rows_add<F, L>(CoverRowsT<F, L>&, const SurfaceT<F, L>&, const uint8_t*, Rect, Rect, fx, fx,  \
                                       fx, uint32_t, int, bool, const CoverRuns*, bool, bool);                        \
    template void cover_rows_mix<F, L>(CoverRowsT<F, L>&, const SurfaceT<F, L>&, Rect, Rect, fx, fx, fx, int, bool,  \
                                       const ToneT<F>*, bool);                                                        \
    template void cover_rows_fill<F, L>(CoverRowsT<F, L>&, Rect, uint32_t, int);                                     \
    template void cover_rows_affine<F, L>(CoverRowsT<F, L>&, const SurfaceT<F, L>&, Rect, Rect, const double*,        \
                                          uint32_t, int, const ToneT<F>*, bool, uint32_t, bool, bool);                \
    template bool cover_rows_blend<F, L>(CoverRowsT<F, L>&, const SurfaceT<F, L>&, const double*, int, uint32_t,      \
                                         int);                                                                        \
    template void cover_rows_hom<F, L>(CoverRowsT<F, L>&, const SurfaceT<F, L>&, Rect, Rect, const double*, int,      \
                                       bool, const ToneT<F>*);                                                        \
    template void cover_rows_over<F, L>(CoverRowsT<F, L>&, const SurfaceT<F, L>&, Rect, Rect, const double*, int,     \
                                        const ToneT<F>*, bool, bool, bool);                                           \
    template void mix_homography<F, L>(CoverRowsT<F, L>&, const SurfaceT<F, L>&, Rect, const SurfaceT<F, L>&, Rect,   \
                                       const double*, int, bool, const ToneT<F>*, bool, bool);                        \
    template void mix_scaled_rect<F, L>(CoverRowsT<F, L>&, const SurfaceT<F, L>&, Rect, const SurfaceT<F, L>&, Rect,  \
                                        fx, fx, fx, int, bool, const ToneT<F>*, bool);                                \
    template void coverage_smooth_rect<F, L>(CoverRowsT<F, L>&, const SurfaceT<F, L>&, const uint8_t*, Rect,         \
                                             const SurfaceT<F, L>&, Rect, fx, fx, fx, uint32_t, int, bool, bool);     \
    template F::T* cover_rows_draw<F, L>(CoverRowsT<F, L>&, int);                                                     \
    template void cover_rows_put<F, L>(CoverRowsT<F, L>&, int);                                                       \
    template void cover_rows_run<F, L>(CoverRowsT<F, L>&);

FD_COMPOSE_ROWS(X888, Rows)
FD_COMPOSE_ROWS(R565, Rows)
FD_COMPOSE_PASS(LiveF, Rows)

template GroundRunCount ground_run<X888, Rows>(const SurfaceT<X888, Rows>&, Rect, const GroundRunT<X888, Rows>&,
                                               const GroundBandT<X888, Rows>*, int);
template GroundRunCount ground_run<R565, Rows>(const SurfaceT<R565, Rows>&, Rect, const GroundRunT<R565, Rows>&,
                                               const GroundBandT<R565, Rows>*, int);

namespace {

#if defined(__mips__)
constexpr size_t kSameStep = 16;

inline bool same_step(const uint8_t* a, const uint8_t* b)
{
    struct [[gnu::packed, gnu::may_alias]] Word {
        uint32_t v;
    };
    const Word *x = (const Word*)a, *y = (const Word*)b;
    return ((x[0].v ^ y[0].v) | (x[1].v ^ y[1].v) | (x[2].v ^ y[2].v) | (x[3].v ^ y[3].v)) == 0;
}
#else
constexpr size_t kSameStep = 64;

inline bool same_step(const uint8_t* a, const uint8_t* b)
{
    using Pair = uint64_t __attribute__((vector_size(16)));
    Pair x[4], y[4];
    std::memcpy(x, a, sizeof x);
    std::memcpy(y, b, sizeof y);
    Pair d = (x[0] ^ y[0]) | (x[1] ^ y[1]) | (x[2] ^ y[2]) | (x[3] ^ y[3]);
    return (d[0] | d[1]) == 0;
}
#endif

}

bool diff_span(const void* pa, const void* pb, size_t n, size_t& lo, size_t& hi)
{
    const uint8_t *a = (const uint8_t*)pa, *b = (const uint8_t*)pb;
    size_t i = 0, e = n;
    while (n - i >= kSameStep && same_step(a + i, b + i))
        i += kSameStep;
    if (n - i < kSameStep && n >= kSameStep && same_step(a + n - kSameStep, b + n - kSameStep))
        return false;
    while (i < n && a[i] == b[i])
        i++;
    if (i == n)
        return false;
    while (e - i >= kSameStep && same_step(a + e - kSameStep, b + e - kSameStep))
        e -= kSameStep;
    while (a[e - 1] == b[e - 1])
        e--;
    lo = i;
    hi = e;
    return true;
}

void np_diff(const Surface& a, const uint8_t* am, const Surface& b, const uint8_t* bm, int boff, Rect rows,
             std::vector<Rect>& out)
{
    int w = kPortraitW;
    diff_rows(
        [&](int y, const Pix*& pa, const Pix*& pb, const uint8_t*& ma, const uint8_t*& mb) {
            pa = a.row(y);
            pb = b.row(y - boff);
            ma = am ? am + (size_t)y * w : nullptr;
            mb = bm ? bm + (size_t)(y - boff) * w : nullptr;
        },
        w, w / 2, rows, out);
}

std::vector<Rect> diff_bands(const std::vector<Rect>& rs)
{
    std::vector<Rect> bands;
    for (const Rect& r : rs) {
        if (!bands.empty() && r.y0 <= bands.back().y1)
            bands.back() = bands.back().unite(r);
        else
            bands.push_back(r);
    }
    if (bands.size() > 4) {
        Rect all;
        for (const Rect& b : bands)
            all = all.empty() ? b : all.unite(b);
        bands.assign(1, all);
    }
    return bands;
}

}
