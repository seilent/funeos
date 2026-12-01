#include "warp.h"

#include <algorithm>

#include "../core/curves.h"
#include "../core/prof.h"
#include "pairs.h"

#if defined(__aarch64__)
#include <arm_neon.h>
#endif

namespace fd {

namespace {

struct ColDiv {
    int64_t d, m, q = 0, r = 0, dq = 0, dr = 0;
    int u;

    ColDiv(int64_t m_, int64_t d_, int u0) : d(d_), m(m_), u(u0)
    {
        split(m * u0, q, r);
        split(m, dq, dr);
    }
    void split(int64_t n, int64_t& qo, int64_t& ro) const
    {
        qo = n / d;
        ro = n % d;
        if (ro < 0) {
            ro += d;
            qo--;
        }
    }
    int64_t take()
    {
        int64_t v = q + (r && (m > 0 ? u < 0 : u > 0));
        u++;
        q += dq;
        r += dr;
        if (r >= d) {
            r -= d;
            q++;
        }
        return v;
    }
};

}

void turnstile_span(fx angle_deg, int hinge_px, int d_px, WarpRow* rows, int cam_px, int tx, int z, int x0, int x1)
{
    fx c = cos_deg(angle_deg), sn = sin_deg(angle_deg);
    int cz = -z;
    int64_t zx = (int64_t)cz * (kOne - c);
    int64_t lift = turn_lift(c, sn, cam_px, hinge_px, d_px, cz);
    ColDiv dn(sn, d_px, x0 - tx - cam_px), dz(zx, d_px, x0 - tx - cam_px);
    for (int x = x0; x < x1; x++) {
        WarpRow& r = rows[kPortraitW - 1 - x];
        int X = x - tx - hinge_px;
        int64_t den = c - dn.take(), zt = zx ? dz.take() : 0;
        if (lift <= 0 || den <= 0) {
            r.src = -1;
            continue;
        }
        int64_t num = (int64_t)X * kOne - zt + (int64_t)cz * sn;
        int64_t a = num * kOne / den;
        int sx = hinge_px + (int)((a + kHalf) >> kFxBits);
        if (sx < 0 || sx >= kPortraitW) {
            r.src = -1;
            continue;
        }
        r.src = kPortraitW - 1 - sx;
        r.step = (fx)((lift << kFxBits) / den);
    }
}

namespace {

constexpr int channel(uint32_t rgb, int shift) { return rgb >> shift & 0xFF; }

uint32_t lerp8(uint32_t d, uint32_t s, int a)
{
    uint32_t out = 0;
    for (int sh : {16, 8, 0})
        out |= (uint32_t)((channel(s, sh) * a + channel(d, sh) * (256 - a) + 128) >> 8) << sh;
    return out;
}

int64_t floor_div(int64_t a, int64_t b) { return a >= 0 ? a / b : -((-a + b - 1) / b); }

struct EyeRun {
    int y0 = 0, n = 0;
    uint32_t acc = 0;
};

EyeRun eye_run(int h, fx step, int eye)
{
    EyeRun r;
    int64_t e = ((int64_t)eye << kFxBits) + std::max<fx>(step, 0) / 2;
    if (step <= 0) {
        if (step == 0 && eye >= 0 && eye < h) {
            r.n = h;
            r.acc = (uint32_t)e;
        }
        return r;
    }
    int64_t up = std::min<int64_t>(eye, floor_div(e, step)), a0 = e - up * step, y0 = eye - up;
    int64_t end = (int64_t)h << kFxBits;
    if (a0 >= end || y0 >= h)
        return r;
    r.y0 = (int)y0;
    r.n = (int)std::min<int64_t>(h - y0, (end - 1 - a0) / step + 1);
    r.acc = (uint32_t)a0;
    return r;
}

EyeRun shift_run(EyeRun e, int h, fx step, int ty)
{
    if (e.n <= 0 || ty == 0)
        return e;
    int y0 = e.y0 + ty;
    if (y0 < 0) {
        e.acc += (uint32_t)((int64_t)-y0 * std::max<fx>(step, 0));
        e.n += y0;
        y0 = 0;
    }
    e.y0 = std::min(y0, h);
    e.n = std::clamp(e.n, 0, h - e.y0);
    return e;
}

int row_span(int w, int lw, fx step)
{
    if (step < 0)
        return 0;
    if (step == 0)
        return w;
    int64_t lim = ((int64_t)lw << kFxBits) - kHalf;
    return (int)std::clamp<int64_t>((lim + step - 1) / step, 0, w);
}

int run_from(uint32_t to, uint32_t acc, uint32_t step, int n)
{
    if (to <= acc)
        return 0;
    return (int)std::min<uint32_t>((to - acc + step - 1) / step, (uint32_t)n);
}

constexpr int kStripRows = 32, kPrefCols = 16, kLine = 32, kWalkCols = 16;

}

template <class F, class L>
void warp(const SurfaceT<F, L>& src, const SurfaceT<F, L>& dst, const WarpRow* rows, uint32_t bg, int a, bool motion,
          int eye, int tx, int ty, const ColSpan* skip, bool prefetch, bool by_rows)
{
    prof::Scope ps(prof::WarpWhole);
    using T = typename F::T;
    if constexpr (std::is_same_v<L, Rot>) {
        for (int row = 0; row < dst.w; row++) {
            uint32_t* d = dst.mem_row(row);
            int ri = row + tx;
            if (ri < 0 || ri >= dst.w || rows[ri].src < 0 || a <= 0) {
                fill_px(d, bg, dst.h);
                continue;
            }
            const WarpRow& r = rows[ri];
            const uint32_t* s = src.mem_row(r.src);
            EyeRun e = shift_run(eye_run(dst.h, r.step, eye), dst.h, r.step, ty);
            if (e.y0)
                fill_px(d, bg, e.y0);
            d += e.y0;
            int n = e.n, tail = dst.h - e.y0;
            uint32_t acc = e.acc, step = (uint32_t)r.step;
            int i = 0;
            if (a >= 256) {
                if (step == (uint32_t)kOne) {
                    copy_px(d, s + (acc >> kFxBits), n);
                    i = n;
                } else {
                    for (; i + 4 <= n; i += 4) {
                        d[i] = s[acc >> kFxBits];
                        acc += step;
                        d[i + 1] = s[acc >> kFxBits];
                        acc += step;
                        d[i + 2] = s[acc >> kFxBits];
                        acc += step;
                        d[i + 3] = s[acc >> kFxBits];
                        acc += step;
                    }
                    for (; i < n; i++, acc += step)
                        d[i] = s[acc >> kFxBits];
                }
            } else {
                for (; i < n; i++, acc += step)
                    d[i] = blend_px(bg, s[acc >> kFxBits], a);
            }
            if (n < tail)
                fill_px(d + n, bg, tail - n);
        }
    } else {
        struct Col {
            const T* p;
            uint32_t acc, step;
            int y0, n;
        };
        int w = dst.w, h = dst.h;
        T g = F::pack(bg);
        std::vector<Col> cols(w);
        for (int x = 0; x < w; x++) {
            int ri = w - 1 - x + tx;
            Col& k = cols[x];
            if (ri < 0 || ri >= w) {
                k = Col{nullptr, 0, 0, 0, 0};
                continue;
            }
            const WarpRow& r = rows[ri];
            EyeRun e = r.src < 0 || a <= 0 ? EyeRun{} : shift_run(eye_run(h, r.step, eye), h, r.step, ty);
            k.acc = e.acc;
            k.step = (uint32_t)r.step;
            k.y0 = e.y0;
            k.n = e.n;
            k.p = k.n ? src.px + (w - 1 - r.src) : nullptr;
        }
        size_t stride = src.stride, ds = dst.stride;
        auto one = [&](int x, int y0, int y1, auto px) {
            if (y0 >= y1)
                return;
            const Col& k = cols[x];
            T* d = dst.px + (size_t)y0 * ds + x;
            int ra = std::clamp(k.y0, y0, y1), rb = std::clamp(k.y0 + k.n, ra, y1);
            for (int y = y0; y < ra; y++, d += ds)
                *d = g;
            uint32_t acc = k.acc + (uint32_t)(ra - k.y0) * k.step;
            for (int y = ra; y < rb; y++, d += ds, acc += k.step)
                *d = px(k.p[(acc >> kFxBits) * stride]);
            for (int y = rb; y < y1; y++, d += ds)
                *d = g;
        };
        auto col = [&](int x, int y0, int y1, auto px) {
            if (!skip) {
                one(x, y0, y1, px);
                return;
            }
            int c0 = std::clamp((int)skip[x].y0, y0, y1), c1 = std::clamp((int)skip[x].y1, c0, y1);
            one(x, y0, c0, px);
            one(x, c1, y1, px);
        };
        auto two = [&](int x, int y0, int y1, auto px) {
            const Col& k0 = cols[x];
            const Col& k1 = cols[x + 1];
            int r0 = std::clamp(k0.y0, y0, y1), e0 = std::clamp(k0.y0 + k0.n, r0, y1);
            int r1 = std::clamp(k1.y0, y0, y1), e1 = std::clamp(k1.y0 + k1.n, r1, y1);
            int lo = std::max(r0, r1), hi = std::min(e0, e1);
            if (lo >= hi) {
                one(x, y0, y1, px);
                one(x + 1, y0, y1, px);
                return;
            }
            int g0 = std::min(r0, r1), g1 = std::max(e0, e1);
            uint32_t gg = (uint32_t)g | (uint32_t)g << 16;
            T* d = dst.px + (size_t)y0 * ds + x;
            for (int y = y0; y < g0; y++, d += ds)
                *(PixPair*)d = gg;
            one(x, g0, lo, px);
            one(x + 1, g0, lo, px);
            d = dst.px + (size_t)lo * ds + x;
            uint32_t s0 = k0.acc + (uint32_t)(lo - k0.y0) * k0.step, s1 = k1.acc + (uint32_t)(lo - k1.y0) * k1.step;
            for (int y = lo; y < hi; y++, d += ds, s0 += k0.step, s1 += k1.step)
                *(PixPair*)d =
                    (uint32_t)px(k0.p[(s0 >> kFxBits) * stride]) | (uint32_t)px(k1.p[(s1 >> kFxBits) * stride]) << 16;
            one(x, hi, g1, px);
            one(x + 1, hi, g1, px);
            if (g1 >= y1)
                return;
            d = dst.px + (size_t)g1 * ds + x;
            for (int y = g1; y < y1; y++, d += ds)
                *(PixPair*)d = gg;
        };
        auto cut = [&](int x, int y0, int y1) {
            return skip && std::max<int>(skip[x].y0, y0) < std::min<int>(skip[x].y1, y1);
        };
        auto ahead = [&](int x, int sy, int ey) {
            int g0 = x + kPrefCols, g1 = std::min(g0 + kPrefCols, w), line = kLine / (int)sizeof(T);
            for (int y = sy; g0 < g1 && y < ey; y++)
                for (int c = g0; c < g1; c += line)
                    __builtin_prefetch(dst.px + (size_t)y * ds + c, 1);
            for (int c = g0; c < g1; c += line) {
                const Col& k = cols[c];
                int ya = std::max(k.y0, sy), yb = std::min(k.y0 + k.n, ey);
                uint32_t acc = k.acc + (uint32_t)(ya - k.y0) * k.step;
                for (int y = ya; y < yb; y++, acc += k.step)
                    __builtin_prefetch(k.p + (acc >> kFxBits) * stride);
            }
        };
        auto go = [&](auto px) {
            for (int sy = 0; sy < h; sy += kStripRows) {
                int ey = std::min(sy + kStripRows, h), x = 0;
                if constexpr (std::is_same_v<F, R565>) {
                    if (ds % 2 == 0) {
                        if ((uintptr_t)dst.px & 2) {
                            col(0, sy, ey, px);
                            x = 1;
                        }
                        for (int next = x; x + 1 < w; x += 2) {
                            if (prefetch && x >= next) {
                                ahead(x, sy, ey);
                                next = x + kPrefCols;
                            }
                            if (cut(x, sy, ey) || cut(x + 1, sy, ey)) {
                                col(x, sy, ey, px);
                                col(x + 1, sy, ey, px);
                            } else {
                                two(x, sy, ey, px);
                            }
                        }
                    }
                }
                for (; x < w; x++) {
                    if (prefetch && !(x % kPrefCols))
                        ahead(x, sy, ey);
                    col(x, sy, ey, px);
                }
            }
        };
        auto walk = [&](auto px, auto kept) {
            std::vector<size_t> ro((size_t)h);
            for (int y = 0; y < h; y++)
                ro[(size_t)y] = (size_t)y * stride * sizeof(T);
            auto at = [&](const T* p, uint32_t acc) {
                return *(const T*)((const char*)p + ro[acc >> kFxBits]);
            };
            struct Band {
                int in0, in1, any0, any1, cut0, cut1;
            };
            int nb = (w + kWalkCols - 1) / kWalkCols;
            std::vector<Band> bands((size_t)nb);
            for (int b = 0; b < nb; b++) {
                Band& q = bands[(size_t)b];
                q = Band{0, h, h, 0, h, 0};
                for (int x = b * kWalkCols; x < std::min(w, (b + 1) * kWalkCols); x++) {
                    const Col& k = cols[x];
                    q.in0 = std::max(q.in0, k.y0);
                    q.in1 = std::min(q.in1, k.y0 + k.n);
                    if (k.n) {
                        q.any0 = std::min(q.any0, k.y0);
                        q.any1 = std::max(q.any1, k.y0 + k.n);
                    }
                    if (skip && skip[x].y0 < skip[x].y1) {
                        q.cut0 = std::min<int>(q.cut0, skip[x].y0);
                        q.cut1 = std::max<int>(q.cut1, skip[x].y1);
                    }
                }
            }
            auto line = [&](int x0, int x1, int y) {
                T* d = dst.px + (size_t)y * ds;
                for (int x = x0; x < x1; x++) {
                    Col& k = cols[x];
                    bool keep = kept(x, y);
                    if ((uint32_t)(y - k.y0) >= (uint32_t)k.n) {
                        if (!keep)
                            d[x] = g;
                        continue;
                    }
                    uint32_t acc = k.acc;
                    k.acc = acc + k.step;
                    if (!keep)
                        d[x] = px(at(k.p, acc));
                }
            };
            for (int y = 0; y < h; y += 2) {
                if (y + 1 == h) {
                    line(0, w, y);
                    break;
                }
                T* d0 = dst.px + (size_t)y * ds;
                T* d1 = d0 + ds;
                for (int b = 0; b < nb; b++) {
                    const Band& q = bands[(size_t)b];
                    int x0 = b * kWalkCols, x1 = std::min(w, x0 + kWalkCols);
                    bool clear = y + 2 <= q.cut0 || y >= q.cut1;
                    if (clear && y >= q.in0 && y + 2 <= q.in1) {
                        for (int x = x0; x < x1; x++) {
                            Col& k = cols[x];
                            uint32_t acc = k.acc, step = k.step;
                            d0[x] = px(at(k.p, acc));
                            d1[x] = px(at(k.p, acc + step));
                            k.acc = acc + 2 * step;
                        }
                    } else if (clear && (y + 2 <= q.any0 || y >= q.any1)) {
                        for (int x = x0; x < x1; x++)
                            d0[x] = d1[x] = g;
                    } else {
                        line(x0, x1, y);
                        line(x0, x1, y + 1);
                    }
                }
            }
        };
        auto run = [&](auto px) {
            if (!by_rows)
                go(px);
            else if (skip)
                walk(px, [&](int x, int y) { return y >= skip[x].y0 && y < skip[x].y1; });
            else
                walk(px, [](int, int) { return false; });
        };
        if (a >= 256)
            run([](T v) { return v; });
        else if constexpr (std::is_same_v<F, R565>) {
            int k5 = alpha5(a);
            if (motion)
                run([&](T v) { return lerp565(g, v, k5); });
            else
                run([&](T v) { return blend565(g, v, a); });
        } else
            run([&](T v) { return F::blend(g, v, a); });
    }
}

void turn_cols(const WarpRow* rows, int w, int h, int eye, int ty, TurnCol* cols, int x0, int x1)
{
    for (int x = x0; x < x1; x++) {
        TurnCol& k = cols[x];
        k = TurnCol{};
        int ri = w - 1 - x;
        if (rows[ri].src < 0)
            continue;
        const WarpRow& r = rows[ri];
        EyeRun e = shift_run(eye_run(h, r.step, eye), h, r.step, ty);
        if (e.n <= 0)
            continue;
        k.src = (int16_t)(w - 1 - r.src);
        k.y0 = (int16_t)e.y0;
        k.n = (int16_t)e.n;
        k.acc = e.acc;
        k.step = (uint32_t)r.step;
    }
}

bool part_run(const TurnCol& k, Rect part, int ox, Rect clip, TurnCol& run)
{
    run.n = 0;
    if (k.n <= 0 || k.src < part.x0 || k.src >= part.x1)
        return false;
    uint32_t p0 = (uint32_t)part.y0 << kFxBits, p1 = (uint32_t)part.y1 << kFxBits;
    int lo = 0, hi = k.n;
    if (k.step) {
        lo = run_from(p0, k.acc, k.step, k.n);
        hi = run_from(p1, k.acc, k.step, k.n);
    } else if (k.acc < p0 || k.acc >= p1) {
        return false;
    }
    int ya = k.y0 + lo, yb = std::min(k.y0 + hi, clip.y1);
    if (ya < clip.y0) {
        lo += clip.y0 - ya;
        ya = clip.y0;
    }
    if (ya >= yb)
        return false;
    run.src = (int16_t)(k.src - ox);
    run.y0 = (int16_t)ya;
    run.n = (int16_t)(yb - ya);
    run.acc = k.acc + (uint32_t)lo * k.step - p0;
    run.step = k.step;
    return true;
}

bool run_rows(TurnCol& run, int r0, int r1)
{
    uint32_t a = (uint32_t)std::max(r0, 0) << kFxBits, b = (uint32_t)std::max(r1, 0) << kFxBits;
    int lo = 0, hi = run.n;
    if (run.step) {
        lo = run_from(a, run.acc, run.step, run.n);
        hi = run_from(b, run.acc, run.step, run.n);
    } else if (run.acc < a || run.acc >= b) {
        hi = 0;
    }
    if (lo >= hi) {
        run.n = 0;
        return false;
    }
    run.y0 = (int16_t)(run.y0 + lo);
    run.n = (int16_t)(hi - lo);
    run.acc += (uint32_t)lo * run.step;
    return true;
}

namespace {

bool strip_run(const TurnCol& k, int sy, int ey, int& ya, int& yb)
{
    ya = std::max<int>(k.y0, sy);
    yb = std::min<int>(k.y0 + k.n, ey);
    return ya < yb;
}

uint32_t run_acc(const TurnCol& k, int y) { return k.acc + (uint32_t)(y - k.y0) * k.step; }

template <class T, class Px>
uint32_t part_down(T* d, size_t ds, int n, uint32_t acc, uint32_t step, const PartRow<T>* rows, int c, Px px)
{
    for (; n > 0; n--, d += ds, acc += step)
        px(*d, rows[acc >> kFxBits], c);
    return acc;
}

template <class T, class Px>
void part_one(T* col, size_t ds, const TurnCol& k, int sy, int ey, const PartRow<T>* rows, Px px)
{
    int ya, yb;
    if (strip_run(k, sy, ey, ya, yb))
        part_down(col + (size_t)ya * ds, ds, yb - ya, run_acc(k, ya), k.step, rows, k.src, px);
}

template <class T, class W, class Z, class Px>
void part_two(T* col, size_t ds, const TurnCol* k, int sy, int ey, const PartRow<T>* rows, W, Z, uint32_t& skipped,
              Px px)
{
    int a0, b0, a1, b1;
    bool l = strip_run(k[0], sy, ey, a0, b0), r = strip_run(k[1], sy, ey, a1, b1);
    int lo = std::max(a0, a1), hi = std::min(b0, b1);
    if (!l || !r || lo >= hi) {
        if (l)
            part_down(col + (size_t)a0 * ds, ds, b0 - a0, run_acc(k[0], a0), k[0].step, rows, k[0].src, px);
        if (r)
            part_down(col + 1 + (size_t)a1 * ds, ds, b1 - a1, run_acc(k[1], a1), k[1].step, rows, k[1].src, px);
        return;
    }
    uint32_t s0 = k[0].step, s1 = k[1].step;
    int c0 = k[0].src, c1 = k[1].src;
    uint32_t e0 = part_down(col + (size_t)a0 * ds, ds, lo - a0, run_acc(k[0], a0), s0, rows, c0, px);
    uint32_t e1 = part_down(col + 1 + (size_t)a1 * ds, ds, lo - a1, run_acc(k[1], a1), s1, rows, c1, px);
    T* d = col + (size_t)lo * ds;
    auto pair = [&](T* p) {
        const PartRow<T>& u = rows[e0 >> kFxBits];
        const PartRow<T>& v = rows[e1 >> kFxBits];
        e0 += s0;
        e1 += s1;
        if constexpr (W::value) {
            if constexpr (Z::value)
                if (!u.m[c0] && !v.m[c1]) {
                    skipped++;
                    return;
                }
            uint32_t w = *(const PixPair*)p;
            T lw = (T)w, hw = (T)(w >> 16);
            px(lw, u, c0);
            px(hw, v, c1);
            *(PixPair*)p = (uint32_t)lw | (uint32_t)hw << 16;
        } else {
            px(p[0], u, c0);
            px(p[1], v, c1);
        }
    };
    int n = hi - lo;
    for (; n >= 2; n -= 2, d += 2 * ds) {
        pair(d);
        pair(d + ds);
    }
    if (n) {
        pair(d);
        d += ds;
    }
    part_down(d, ds, b0 - hi, e0, s0, rows, c0, px);
    part_down(d + 1, ds, b1 - hi, e1, s1, rows, c1, px);
}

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

inline uint32x4_t gather4(const uint32_t* s, uint32x4_t at)
{
    uint32x4_t v = vdupq_n_u32(0);
    v = vld1q_lane_u32(s + vgetq_lane_u32(at, 0), v, 0);
    v = vld1q_lane_u32(s + vgetq_lane_u32(at, 1), v, 1);
    v = vld1q_lane_u32(s + vgetq_lane_u32(at, 2), v, 2);
    return vld1q_lane_u32(s + vgetq_lane_u32(at, 3), v, 3);
}

void part_four(uint32_t* col, size_t ds, const uint32_t* s, uint32_t stride, uint32_t base, const TurnCol* k, int sy,
               int ey, int a)
{
    uint32_t lo[4], len[4], b[4], st[4], at[4];
    int u0 = ey, u1 = sy, c0 = sy, c1 = ey;
    for (int l = 0; l < 4; l++) {
        int ya, yb;
        if (!strip_run(k[l], sy, ey, ya, yb)) {
            lo[l] = len[l] = b[l] = st[l] = at[l] = 0;
            c1 = sy;
            continue;
        }
        lo[l] = (uint32_t)ya;
        len[l] = (uint32_t)(yb - ya);
        st[l] = k[l].step;
        b[l] = k[l].acc - (uint32_t)k[l].y0 * k[l].step;
        at[l] = base + (uint32_t)k[l].src;
        u0 = std::min(u0, ya);
        u1 = std::max(u1, yb);
        c0 = std::max(c0, ya);
        c1 = std::min(c1, yb);
    }
    if (u0 >= u1)
        return;
    if (c0 >= c1)
        c0 = c1 = u1;
    uint32x4_t vlo = vld1q_u32(lo), vlen = vld1q_u32(len), vst = vld1q_u32(st), vat = vld1q_u32(at);
    uint32x4_t acc = vmlaq_n_u32(vld1q_u32(b), vst, (uint32_t)u0);
    uint32_t* d = col + (size_t)u0 * ds;
    auto rows = [&](int from, int to, auto full, auto mix) {
        for (int y = from; y < to; y++, d += ds, acc = vaddq_u32(acc, vst)) {
            uint32x4_t off = vmlaq_n_u32(vat, vshrq_n_u32(acc, kFxBits), stride);
            if constexpr (decltype(full)::value) {
                uint32x4_t v = gather4(s, off);
                if constexpr (decltype(mix)::value)
                    v = blend4(vld1q_u32(d), v, (uint32_t)a);
                vst1q_u32(d, v);
            } else {
                uint32x4_t in = vcltq_u32(vsubq_u32(vdupq_n_u32((uint32_t)y), vlo), vlen);
                uint32x4_t v = gather4(s, vandq_u32(off, in)), o = vld1q_u32(d);
                if constexpr (decltype(mix)::value)
                    v = blend4(o, v, (uint32_t)a);
                vst1q_u32(d, vbslq_u32(in, v, o));
            }
        }
    };
    auto all = [&](auto mix) {
        rows(u0, c0, std::false_type{}, mix);
        rows(c0, c1, std::true_type{}, mix);
        rows(c1, u1, std::false_type{}, mix);
    };
    if (a >= 256)
        all(std::false_type{});
    else
        all(std::true_type{});
}
#endif

}

template <class F, class L>
void warp_part(const SurfaceT<F, L>& src, int ox, int oy, const uint8_t* mask, uint32_t key, Rect part,
               const SurfaceT<F, L>& dst, Rect clip, const TurnCol* cols, int a, TurnCol* work, const PartRuns* runs)
{
    static_assert(!std::is_same_v<L, Rot>);
    prof::Scope ps(mask ? prof::WarpMask : prof::WarpCopy);
    using T = typename F::T;
    part = part.intersect(Rect{ox, oy, ox + src.w, oy + src.h});
    clip = clip.intersect(dst.rect());
    if (part.empty() || clip.empty() || a <= 0)
        return;
    a = std::min(a, 256);
    size_t stride = src.stride, ds = dst.stride, r0 = (size_t)(part.y0 - oy);
    const ColSpan* ink = runs && mask ? runs->ink : nullptr;
    const ColSpan* spans = runs && mask && runs->nspan ? runs->spans : nullptr;
    const ColSpan* skip = runs && runs->rest ? runs->skip : nullptr;
    const ColSpan* solid = runs && mask && !skip && runs->sol ? runs->solid : nullptr;
    TurnCol* rest = skip ? runs->rest : nullptr;
    TurnCol* sol = solid ? runs->sol : nullptr;
    const uint8_t* nrun = runs && mask && !skip && runs->runs && runs->walk ? runs->nrun : nullptr;
    TurnCol* walk = nrun ? runs->walk : nullptr;
    TurnCol* cur = nrun ? runs->cur : nullptr;
    uint8_t* idx = nrun ? runs->idx : nullptr;
    WarpTally* tally = runs ? runs->tally : nullptr;
    bool zeros = tally && mask && runs->zeros, pre = !runs || runs->prefetch;
    auto zero_px = [&](const TurnCol& o) {
        uint32_t n = 0, acc = o.acc;
        for (int i = 0; i < o.n; i++, acc += o.step)
            n += !mask[(r0 + (acc >> kFxBits)) * stride + (size_t)o.src];
        return n;
    };
    auto grow = [](Rect& b, int x, const TurnCol& o) {
        b = {std::min(b.x0, x), std::min(b.y0, (int)o.y0), std::max(b.x1, x + 1), std::max(b.y1, o.y0 + o.n)};
    };
    using Row = PartRow<T>;
    struct Lane {
        const TurnCol* k;
        Rect b;
    };
    std::vector<Row> own;
    std::vector<Row>* rp = &own;
    if (runs && runs->tab) {
        if constexpr (std::is_same_v<T, uint16_t>)
            rp = &runs->tab->r16;
        else
            rp = &runs->tab->r32;
    }
    std::vector<Row>& rows = *rp;
    const Row* rt = nullptr;
    auto ahead = [&](const TurnCol* wk, Rect b, int x, int sy, int ey) {
        int g0 = x + kPrefCols, g1 = std::min(g0 + kPrefCols, b.x1), line = kLine / (int)sizeof(T);
        for (int y = sy; g0 < g1 && y < ey; y++)
            for (int c = g0; c < g1; c += line)
                __builtin_prefetch(dst.px + (size_t)y * ds + c, 1);
        for (int c = g0; c < g1; c += line) {
            const TurnCol& k = wk[c];
            int ya, yb;
            if (!strip_run(k, sy, ey, ya, yb))
                continue;
            uint32_t acc = run_acc(k, ya);
            for (int y = ya; y < yb; y++, acc += k.step) {
                const Row& r = rt[acc >> kFxBits];
                __builtin_prefetch(r.p + k.src);
                if (r.m && c == g0)
                    __builtin_prefetch(r.m + k.src);
            }
        }
    };
    uint32_t zskip = 0;
    auto strips = [&](const TurnCol* wk, Rect b, auto px, auto lead, auto word, auto zero) {
        for (int sy = b.y0; sy < b.y1; sy += kStripRows) {
            int ey = std::min(sy + kStripRows, b.y1), x = lead(wk, b, sy, ey);
            if constexpr (decltype(word)::value)
                if (x < b.x1 && (uintptr_t)(dst.px + x) & 2) {
                    part_one(dst.px + x, ds, wk[x], sy, ey, rt, px);
                    x++;
                }
            for (int next = x; x + 1 < b.x1; x += 2) {
                if (pre && x >= next) {
                    ahead(wk, b, x, sy, ey);
                    next = x + kPrefCols;
                }
                part_two(dst.px + x, ds, wk + x, sy, ey, rt, word, zero, zskip, px);
            }
            if (x < b.x1)
                part_one(dst.px + x, ds, wk[x], sy, ey, rt, px);
        }
    };
    auto each = [&](const Lane* ls, int n, auto px, auto lead, auto word, auto zero) {
        for (int i = 0; i < n; i++)
            if (!ls[i].b.empty())
                strips(ls[i].k, ls[i].b, px, lead, word, zero);
    };
    auto from = [](const TurnCol*, Rect b, int, int) { return b.x0; };
    auto go = [&](const Lane* ls, int n, auto px, auto zero) {
        if constexpr (std::is_same_v<F, R565>)
            if (ds % 2 == 0) {
                each(ls, n, px, from, std::true_type{}, zero);
                return;
            }
        each(ls, n, px, from, std::false_type{}, zero);
    };
    auto copy = [](T& d, const Row& r, int c) { d = r.p[c]; };
    T kp = F::pack(key), up = F::pack(runs ? runs->under : 0);
    int mix = runs ? std::clamp(runs->mix, 0, 256) : 256;
    auto with_opaque = [&](auto use) {
        if (mix < 256) {
            if (a >= 256) {
                use([up, mix](T& d, const Row& r, int c) { d = F::blend(up, r.p[c], mix); });
            } else if constexpr (std::is_same_v<F, R565>) {
                int k5 = alpha5(a);
                use([up, mix, k5](T& d, const Row& r, int c) { d = lerp565(d, F::blend(up, r.p[c], mix), k5); });
            } else {
                use([up, mix, a](T& d, const Row& r, int c) { d = F::blend(d, F::blend(up, r.p[c], mix), a); });
            }
        } else if (a >= 256) {
            use(copy);
        } else if constexpr (std::is_same_v<F, R565>) {
            int k5 = alpha5(a);
            use([k5](T& d, const Row& r, int c) { d = lerp565(d, r.p[c], k5); });
        } else {
            use([a](T& d, const Row& r, int c) { d = F::blend(d, r.p[c], a); });
        }
    };
    auto with_masked = [&](auto use) {
        if constexpr (std::is_same_v<F, R565>) {
            int k5 = alpha5(a);
            use([kp, k5, a](T& d, const Row& r, int c) {
                int m = r.m[c];
                if (m)
                    d = m >= 255 && a >= 256 ? r.p[c] : over_ground5q(d, r.p[c], m, kp, k5);
            });
        } else {
            use([kp, a](T& d, const Row& r, int c) {
                int m = r.m[c];
                if (m)
                    d = m >= 255 && a >= 256 ? r.p[c] : over_ground256q(d, r.p[c], m, kp, a);
            });
        }
    };
    auto opaque = [&](const Lane* ls, int n) {
#if defined(__aarch64__)
        if constexpr (std::is_same_v<F, X888>) {
            auto lead = [&](const TurnCol* wk, Rect b, int sy, int ey) {
                int x = b.x0;
                for (; x + 4 <= b.x1; x += 4) {
                    if (pre && !((x - b.x0) % kPrefCols))
                        ahead(wk, b, x, sy, ey);
                    part_four(dst.px + x, ds, src.px, (uint32_t)stride, (uint32_t)(r0 * stride), wk + x, sy, ey, a);
                }
                return x;
            };
            if (mix < 256)
                with_opaque([&](auto px) { go(ls, n, px, std::false_type{}); });
            else if (a >= 256)
                each(ls, n, copy, lead, std::false_type{}, std::false_type{});
            else
                each(ls, n, [a](T& d, const Row& r, int c) { d = F::blend(d, r.p[c], a); }, lead, std::false_type{},
                     std::false_type{});
            return;
        }
#endif
        with_opaque([&](auto px) { go(ls, n, px, std::false_type{}); });
    };
    auto masked = [&](const Lane* ls, int n) {
        with_masked([&](auto px) {
            if (!runs || runs->zero_pairs)
                go(ls, n, px, std::true_type{});
            else
                go(ls, n, px, std::false_type{});
        });
    };
    auto table = [&] {
        if (rt)
            return;
        rows.resize((size_t)(part.y1 - part.y0));
        for (size_t i = 0; i < rows.size(); i++) {
            size_t at = (r0 + i) * stride;
            rows[i] = {src.px + at, mask ? mask + at : nullptr};
        }
        rt = rows.data();
    };
    uint32_t drawn = 0, zero = 0, inside = 0, solids = 0, bounds = 0;
    int ir = part.y0 - oy, cuts = solid ? 2 : 1, passes = cuts;
    Rect kb{clip.x1, clip.y1, clip.x0, clip.y0};
    TurnCol* base = runs ? runs->base : nullptr;
    int qx0 = clip.x1, qx1 = clip.x0;
    auto seek = [&](int x) {
        const TurnCol& o = walk[x];
        const ColSpan* rl = runs->runs + (size_t)o.src * kLeaveRuns;
        int last = (int)((o.acc + (uint32_t)(o.n - 1) * o.step) >> kFxBits);
        for (uint8_t& i = idx[x]; i < nrun[o.src]; i++) {
            if (rl[i].y0 - ir > last) {
                i = nrun[o.src];
                return;
            }
            cur[x] = o;
            bounds++;
            if (run_rows(cur[x], rl[i].y0 - ir, rl[i].y1 - ir))
                return;
        }
    };
    for (int p = 0; p < passes; p++) {
        int span = p / cuts;
        bool low = p % cuts;
        Rect wb{clip.x1, clip.y1, clip.x0, clip.y0}, rb = wb, sb = wb;
        bool again = base && p;
        for (int x = again ? qx0 : clip.x0; x < (again ? qx1 : clip.x1); x++) {
            TurnCol& o = work[x];
            if (rest)
                rest[x].n = 0;
            if (sol)
                sol[x].n = 0;
            if (walk && !p) {
                walk[x].n = 0;
                idx[x] = 0xFF;
            }
            if (again) {
                o = base[x];
                if (o.n <= 0)
                    continue;
            } else {
                bool in = part_run(cols[x], part, ox, clip, o);
                if (base) {
                    base[x] = o;
                    qx0 = in ? std::min(qx0, x) : qx0;
                    qx1 = in ? x + 1 : qx1;
                }
                if (!in)
                    continue;
            }
            if (zeros && !p)
                zero += zero_px(o);
            if (walk && nrun[o.src] <= kLeaveRuns) {
                if (!p && nrun[o.src]) {
                    walk[x] = o;
                    idx[x] = 0;
                    seek(x);
                    if (idx[x] < nrun[o.src])
                        grow(kb, x, o);
                }
                o.n = 0;
                continue;
            }
            if (spans) {
                int c = std::min<int>(runs->nspan[o.src], kInkSpans);
                passes = std::max(passes, c * cuts);
                if (span >= c) {
                    o.n = 0;
                    continue;
                }
                const ColSpan& k = spans[(size_t)o.src * kInkSpans + (size_t)span];
                if (!run_rows(o, k.y0 - ir, k.y1 - ir))
                    continue;
            } else if (ink && !run_rows(o, ink[o.src].y0 - ir, ink[o.src].y1 - ir)) {
                continue;
            }
            int ya = o.y0, yb = o.y0 + o.n;
            if (solid) {
                const ColSpan& k = solid[o.src];
                TurnCol s = o;
                bool in = k.y0 < k.y1 && run_rows(s, k.y0 - ir, k.y1 - ir);
                if (low) {
                    int e = in ? s.y0 + s.n : yb;
                    o.y0 = (int16_t)e;
                    o.n = (int16_t)(yb - e);
                    o.acc += (uint32_t)(e - ya) * o.step;
                } else if (in) {
                    sol[x] = s;
                    grow(sb, x, s);
                    solids += (uint32_t)s.n;
                    o.n = (int16_t)(s.y0 - ya);
                }
            }
            int c0 = skip ? std::max(ya, (int)skip[x].y0) : yb, c1 = skip ? std::min(yb, (int)skip[x].y1) : yb;
            if (c0 < c1) {
                if (c1 < yb) {
                    TurnCol& b = rest[x];
                    b = o;
                    b.y0 = (int16_t)c1;
                    b.n = (int16_t)(yb - c1);
                    b.acc = o.acc + (uint32_t)(c1 - ya) * o.step;
                    grow(rb, x, b);
                    drawn += (uint32_t)b.n;
                    if (zeros)
                        inside += zero_px(b);
                }
                o.n = (int16_t)(c0 - ya);
            }
            if (o.n <= 0)
                continue;
            grow(wb, x, o);
            drawn += (uint32_t)o.n;
            if (zeros)
                inside += zero_px(o);
        }
        if (wb.empty() && rb.empty() && sb.empty())
            continue;
        table();
        const Lane runs_of[2] = {{work, wb}, {rest, rb}}, solid_of[1] = {{sol, sb}};
        if (!mask) {
            opaque(runs_of, 2);
        } else {
            masked(runs_of, 2);
            opaque(solid_of, 1);
        }
    }
    auto by_runs = [&](auto opx, auto mpx) {
        for (int sy = kb.y0; sy < kb.y1; sy += kStripRows) {
            int ey = std::min(sy + kStripRows, kb.y1);
            for (int x = kb.x0; x < kb.x1; x++) {
                if (pre && !((x - kb.x0) % kPrefCols))
                    ahead(walk, kb, x, sy, ey);
                uint8_t& i = idx[x];
                if (i > kLeaveRuns)
                    continue;
                int c = walk[x].src, n = nrun[c];
                uint32_t fb = runs->full[c];
                while (i < n) {
                    const TurnCol& r = cur[x];
                    if (r.y0 >= ey)
                        break;
                    int ya = std::max<int>(r.y0, sy), yb = std::min(r.y0 + r.n, ey);
                    T* d = dst.px + (size_t)ya * ds + x;
                    if (fb >> i & 1) {
                        part_down(d, ds, yb - ya, run_acc(r, ya), r.step, rt, c, opx);
                        solids += (uint32_t)(yb - ya);
                    } else {
                        part_down(d, ds, yb - ya, run_acc(r, ya), r.step, rt, c, mpx);
                        drawn += (uint32_t)(yb - ya);
                    }
                    if (r.y0 + r.n > ey)
                        break;
                    i++;
                    seek(x);
                }
            }
        }
    };
    if (walk && !kb.empty()) {
        table();
        with_opaque([&](auto opx) { with_masked([&](auto mpx) { by_runs(opx, mpx); }); });
    }
    if (tally) {
        (mask ? tally->mask : tally->copy) += drawn;
        tally->zero += zero;
        tally->inside += inside;
        tally->solid += solids;
        tally->bounds += bounds;
        tally->zpairs += zskip;
    }
}

Rect projected_bounds(Rect s, const Projection& pr)
{
    fx c = cos_deg(pr.angle), sn = sin_deg(pr.angle);
    Rect out{kPortraitW, kPortraitH, 0, 0};
    for (int x : {s.x0, s.x1})
        for (int y : {s.y0, s.y1}) {
            int64_t X0 = x - pr.hinge;
            int64_t w = kOne + X0 * sn / pr.d;
            if (w <= 0)
                return kScreen;
            int64_t lx = ((int64_t)pr.hinge << kFxBits) + X0 * c * kOne / w;
            int64_t ly = (int64_t)y * kOne * kOne / w;
            int dx = (int)((pr.x + (lx * pr.scale >> kFxBits)) >> kFxBits);
            int dy = (int)((pr.y + (ly * pr.scale >> kFxBits)) >> kFxBits);
            out = {std::min(out.x0, dx), std::min(out.y0, dy), std::max(out.x1, dx), std::max(out.y1, dy)};
        }
    return out.grow(2);
}

namespace {

template <class F, class L, class Out>
void project_core(const SurfaceT<F, L>& src, Rect s, Rect d, const Projection& pr, uint32_t bg, Out out)
{
    if (d.empty() || pr.scale <= 0)
        return;
    int n = std::clamp((int)((kOne + pr.scale - 1) / pr.scale), 1, 4);
    int total = n * n;
    fx c = cos_deg(pr.angle), sn = sin_deg(pr.angle);
    int64_t inv = ((int64_t)kOne << kFxBits) / pr.scale;
    int64_t sub[4];
    for (int i = 0; i < n; i++)
        sub[i] = ((int64_t)(2 * i + 1) << kFxBits) / (2 * n);
    for (int x = d.x0; x < d.x1; x++) {
        int sx[4];
        int64_t step[4];
        int live = 0;
        for (int i = 0; i < n; i++) {
            sx[i] = -1;
            int64_t xl = ((((int64_t)x << kFxBits) + sub[i] - pr.x) * inv) >> kFxBits;
            int64_t xp = xl - ((int64_t)pr.hinge << kFxBits);
            int64_t den = c - ((xp * sn) >> kFxBits) / pr.d;
            if (den <= 0)
                continue;
            int v = pr.hinge + (int)((xp * kOne / den) >> kFxBits);
            if (v < s.x0 || v >= s.x1)
                continue;
            sx[i] = v;
            step[i] = ((((int64_t)c << kFxBits) / den) * inv) >> kFxBits;
            live++;
        }
        if (!live)
            continue;
        for (int y = d.y0; y < d.y1; y++) {
            uint32_t r = 0, g = 0, b = 0;
            int k = 0;
            for (int j = 0; j < n; j++) {
                int64_t Y = ((int64_t)y << kFxBits) + sub[j] - pr.y;
                for (int i = 0; i < n; i++) {
                    if (sx[i] < 0)
                        continue;
                    int sy = (int)((Y * step[i]) >> (2 * kFxBits));
                    if (sy < s.y0 || sy >= s.y1)
                        continue;
                    uint32_t v = src.mem_row(src.w - 1 - sx[i])[sy];
                    if (v == bg)
                        continue;
                    r += v >> 16 & 0xFF;
                    g += v >> 8 & 0xFF;
                    b += v & 0xFF;
                    k++;
                }
            }
            if (k)
                out(x, y, (r / k) << 16 | (g / k) << 8 | b / k, k * 256 / total);
        }
    }
}

template <class F, class Out>
void project_rows(const SurfaceT<F, Rows>& src, const uint8_t* mask, Rect s, Rect d, const Projection& pr, uint32_t bg,
                  Out out)
{
    using T = typename F::T;
    if (d.empty() || pr.scale <= 0)
        return;
    int n = std::clamp((int)((kOne + pr.scale - 1) / pr.scale), 1, 4);
    int total = n * n;
    fx c = cos_deg(pr.angle), sn = sin_deg(pr.angle);
    int64_t inv = ((int64_t)kOne << kFxBits) / pr.scale;
    int64_t sub[4];
    for (int i = 0; i < n; i++)
        sub[i] = ((int64_t)(2 * i + 1) << kFxBits) / (2 * n);
    struct Col {
        int sx[4];
        int64_t step[4];
        bool live;
    };
    std::vector<Col> cols(d.x1 - d.x0);
    for (int x = d.x0; x < d.x1; x++) {
        Col& k = cols[x - d.x0];
        k.live = false;
        for (int i = 0; i < n; i++) {
            k.sx[i] = -1;
            int64_t xl = ((((int64_t)x << kFxBits) + sub[i] - pr.x) * inv) >> kFxBits;
            int64_t xp = xl - ((int64_t)pr.hinge << kFxBits);
            int64_t den = c - ((xp * sn) >> kFxBits) / pr.d;
            if (den <= 0)
                continue;
            int v = pr.hinge + (int)((xp * kOne / den) >> kFxBits);
            if (v < s.x0 || v >= s.x1)
                continue;
            k.sx[i] = v;
            k.step[i] = ((((int64_t)c << kFxBits) / den) * inv) >> kFxBits;
            k.live = true;
        }
    }
    T key = F::pack(bg);
    uint32_t ground = F::unpack(key);
    int kr = channel(ground, 16), kg = channel(ground, 8), kb = channel(ground, 0);
    for (int y = d.y0; y < d.y1; y++) {
        int64_t Y[4];
        for (int j = 0; j < n; j++)
            Y[j] = ((int64_t)y << kFxBits) + sub[j] - pr.y;
        for (int x = d.x0; x < d.x1; x++) {
            const Col& k = cols[x - d.x0];
            if (!k.live)
                continue;
            uint32_t r = 0, g = 0, b = 0, w = 0;
            for (int j = 0; j < n; j++)
                for (int i = 0; i < n; i++) {
                    if (k.sx[i] < 0)
                        continue;
                    int sy = (int)((Y[j] * k.step[i]) >> (2 * kFxBits));
                    if (sy < s.y0 || sy >= s.y1)
                        continue;
                    size_t at = src.index(k.sx[i], sy);
                    T p = src.px[at];
                    uint32_t v = F::unpack(p);
                    if (!mask) {
                        if (p == key)
                            continue;
                        r += channel(v, 16);
                        g += channel(v, 8);
                        b += channel(v, 0);
                        w++;
                        continue;
                    }
                    int m = mask[at];
                    if (!m)
                        continue;
                    r += std::max(0, channel(v, 16) * 255 - kr * (255 - m));
                    g += std::max(0, channel(v, 8) * 255 - kg * (255 - m));
                    b += std::max(0, channel(v, 0) * 255 - kb * (255 - m));
                    w += m;
                }
            if (!w)
                continue;
            if (!mask) {
                out(x, y, (r / w) << 16 | (g / w) << 8 | b / w, (int)(w * 256 / total));
                continue;
            }
            uint32_t half = w / 2;
            r = std::min<uint32_t>(255, (r + half) / w);
            g = std::min<uint32_t>(255, (g + half) / w);
            b = std::min<uint32_t>(255, (b + half) / w);
            out(x, y, r << 16 | g << 8 | b, (int)(w * 256 / (255 * total)));
        }
    }
}

template <class F> uint32_t compose_rgb(typename F::T o, uint32_t v, int aa)
{
    if constexpr (std::is_same_v<F, X888>)
        return aa >= 256 ? v : blend_px(o, v, aa);
    else
        return F::pack(aa >= 256 ? v : lerp8(F::unpack(o), v, aa));
}

template <class F, class L>
void project_into(const SurfaceT<F, L>& src, const uint8_t* mask, Rect s, const SurfaceT<F, L>& dst, Rect clip,
                  const Projection& pr, uint32_t bg, int a)
{
    if (a <= 0)
        return;
    Rect d = projected_bounds(s, pr).intersect(clip);
    if constexpr (std::is_same_v<L, Rot>) {
        project_core(src, s, d, pr, bg, [&](int x, int y, uint32_t v, int cov) {
            uint32_t& o = dst.mem_row(dst.w - 1 - x)[y];
            int aa = a * cov >> 8;
            o = aa >= 256 ? v : blend_px(o, v, aa);
        });
    } else {
        project_rows(src, mask, s, d, pr, bg, [&](int x, int y, uint32_t v, int cov) {
            typename F::T& o = dst.at(x, y);
            o = (typename F::T)compose_rgb<F>(o, v, a * cov >> 8);
        });
    }
}

template <class F, class L>
void sprite_into(const SurfaceT<F, L>& src, const uint8_t* mask, Rect s, const Projection& pr, uint32_t bg,
                 SpriteT<F, L>& out)
{
    out.r = projected_bounds(s, pr).intersect(kScreen);
    int h = out.r.y1 - out.r.y0, w = out.r.x1 - out.r.x0;
    out.px.assign(out.r.empty() ? 0 : (size_t)w * h, 0);
    if constexpr (std::is_same_v<L, Rot>) {
        project_core(src, s, out.r, pr, bg, [&](int x, int y, uint32_t v, int cov) {
            out.px[(size_t)(x - out.r.x0) * h + (y - out.r.y0)] = (uint32_t)std::min(cov, 255) << 24 | v;
        });
    } else {
        project_rows(src, mask, s, out.r, pr, bg, [&](int x, int y, uint32_t v, int cov) {
            out.px[(size_t)(y - out.r.y0) * w + (x - out.r.x0)] =
                (uint32_t)std::min(cov, 255) << kSpriteShift<F> | F::pack(v);
        });
    }
}

void swivel_motion565(const SurfaceT<R565, Rows>& page, const SurfaceT<R565, Rows>& layer, const uint8_t* mask,
                      const SurfaceT<R565, Rows>& dst, const SwivelCol* cols, uint16_t g, int kc, int kb, int kv,
                      int a)
{
    for (int y = 0; y < dst.h; y++) {
        const uint16_t* s = page.row(y);
        uint16_t* d = dst.row(y);
        const SwivelCol& k = cols[y];
        int n = k.src >= 0 && a > 0 ? row_span(dst.w, layer.w, k.w) : 0;
        const uint16_t* l = n ? layer.row(k.src) : nullptr;
        const uint8_t* m = n && mask ? mask + layer.index(0, k.src) : nullptr;
        int32_t acc = kHalf, step = k.w;
        int x = 0;
        bool pairs = (((uintptr_t)s ^ (uintptr_t)d) & 2) == 0;
        if (pairs && n > 0 && (uintptr_t)d & 2) {
            int sx = acc >> kFxBits;
            acc += step;
            uint16_t v = l[sx];
            bool ground = m ? !m[sx] : v == g;
            d[0] = ground ? lerp565(s[0], g, kc) : lerp565(lerp565(s[0], g, kb), v, kv);
            x = 1;
        }
        if (pairs)
            for (; x + 1 < n; x += 2) {
                int sx0 = acc >> kFxBits, sx1 = (acc + step) >> kFxBits;
                acc += 2 * step;
                uint16_t v0 = l[sx0], v1 = l[sx1];
                bool g0 = m ? !m[sx0] : v0 == g, g1 = m ? !m[sx1] : v1 == g;
                uint32_t pp = *(const PixPair*)(s + x);
                uint16_t p0 = (uint16_t)pp, p1 = (uint16_t)(pp >> 16);
                uint32_t q0 = g0 ? lerp565(p0, g, kc) : lerp565(lerp565(p0, g, kb), v0, kv);
                uint32_t q1 = g1 ? lerp565(p1, g, kc) : lerp565(lerp565(p1, g, kb), v1, kv);
                *(PixPair*)(d + x) = q0 | q1 << 16;
            }
        for (; x < n; x++) {
            int sx = acc >> kFxBits;
            acc += step;
            uint16_t v = l[sx];
            bool ground = m ? !m[sx] : v == g;
            d[x] = ground ? lerp565(s[x], g, kc) : lerp565(lerp565(s[x], g, kb), v, kv);
        }
        if (pairs && x < dst.w && (uintptr_t)(d + x) & 2) {
            d[x] = lerp565(s[x], g, kb);
            x++;
        }
        if (pairs)
            for (; x + 1 < dst.w; x += 2) {
                uint32_t pp = *(const PixPair*)(s + x);
                *(PixPair*)(d + x) =
                    (uint32_t)lerp565((uint16_t)pp, g, kb) | (uint32_t)lerp565((uint16_t)(pp >> 16), g, kb) << 16;
            }
        for (; x < dst.w; x++)
            d[x] = lerp565(s[x], g, kb);
    }
}

template <class F, class L>
void swivel_into(const SurfaceT<F, L>& page, const SurfaceT<F, L>& layer, const uint8_t* mask, const SurfaceT<F, L>& dst,
                 const SwivelCol* cols, uint32_t bg, int base_a, int a, bool motion)
{
    using T = typename F::T;
    int comb = 256 - ((256 - base_a) * (256 - a) >> 8);
    if constexpr (std::is_same_v<L, Rot>) {
        for (int r = 0; r < dst.w; r++) {
            int xs = dst.w - 1 - r;
            const uint32_t* s = page.mem_row(r);
            uint32_t* d = dst.mem_row(r);
            for (int j = 0; j < dst.h; j++) {
                const SwivelCol& k = cols[j];
                uint32_t v = bg;
                bool in = false;
                if (k.src >= 0 && a > 0) {
                    int sx = (int)(((int64_t)xs * k.w + kHalf) >> kFxBits);
                    if (sx < layer.w) {
                        v = layer.mem_row(layer.w - 1 - sx)[k.src];
                        in = true;
                    }
                }
                int ba = in && v == bg ? comb : base_a;
                uint32_t base = ba >= 256 ? bg : ba <= 0 ? s[j] : blend_px(s[j], bg, ba);
                if (in && v != bg)
                    base = a >= 256 ? v : blend_px(base, v, a);
                d[j] = base;
            }
        }
    } else {
        T g = F::pack(bg);
        auto dim = [&](T p, int ba) -> T { return ba >= 256 ? g : ba <= 0 ? p : F::blend(p, g, ba); };
        int A = std::min(a, 256), B = std::clamp(base_a, 0, 256);
        uint32_t wp = (uint32_t)(256 - B) * (256 - A), wg = (uint32_t)B * (256 - A), wv = (uint32_t)A * 256;
        uint32_t gr = (uint32_t)(g >> 11) * wg + 32768, gm = (uint32_t)(g >> 5 & 63) * wg + 32768,
                 gb = (uint32_t)(g & 31) * wg + 32768;
        auto cover = [&](T p, T v) -> T {
            if constexpr (std::is_same_v<F, X888>) {
                T base = dim(p, base_a);
                return a >= 256 ? v : blend_px(base, v, a);
            } else {
                uint32_t r = ((uint32_t)(p >> 11) * wp + (uint32_t)(v >> 11) * wv + gr) >> 16;
                uint32_t m = ((uint32_t)(p >> 5 & 63) * wp + (uint32_t)(v >> 5 & 63) * wv + gm) >> 16;
                uint32_t b = ((uint32_t)(p & 31) * wp + (uint32_t)(v & 31) * wv + gb) >> 16;
                return (T)(r << 11 | m << 5 | b);
            }
        };
        auto run = [&](auto dim_comb, auto dim_base, auto over) {
            for (int y = 0; y < dst.h; y++) {
                const T* s = page.row(y);
                T* d = dst.row(y);
                const SwivelCol& k = cols[y];
                int n = k.src >= 0 && a > 0 ? row_span(dst.w, layer.w, k.w) : 0;
                const T* l = n ? layer.row(k.src) : nullptr;
                const uint8_t* m = n && mask ? mask + layer.index(0, k.src) : nullptr;
                int32_t acc = kHalf, step = k.w;
                auto tap = [&](int x) -> T {
                    int sx = acc >> kFxBits;
                    acc += step;
                    T v = l[sx];
                    bool ground = m ? !m[sx] : v == g;
                    return ground ? dim_comb(s[x]) : over(s[x], v);
                };
                if constexpr (std::is_same_v<T, uint16_t>) {
                    pair_span(d, 0, n, tap);
                    pair_span(d, n, dst.w, [&](int x) { return dim_base(s[x]); });
                } else {
                    for (int x = 0; x < n; x++)
                        d[x] = tap(x);
                    for (int x = n; x < dst.w; x++)
                        d[x] = dim_base(s[x]);
                }
            }
        };
        if constexpr (std::is_same_v<F, R565>) {
            if (motion) {
                swivel_motion565(page, layer, mask, dst, cols, g, alpha5(comb), alpha5(base_a), alpha5(a), a);
                return;
            }
        }
        run([&](T p) { return dim(p, comb); }, [&](T p) { return dim(p, base_a); },
            [&](T p, T v) { return cover(p, v); });
    }
}

}

template <class F, class L>
void project(const SurfaceT<F, L>& src, Rect s, const SurfaceT<F, L>& dst, Rect clip, const Projection& pr, uint32_t bg,
             int a)
{
    prof::Scope ps(prof::Project);
    project_into(src, nullptr, s, dst, clip, pr, bg, a);
}

template <class F, class L>
void project(const SurfaceT<F, L>& src, const uint8_t* mask, Rect s, const SurfaceT<F, L>& dst, Rect clip,
             const Projection& pr, uint32_t bg, int a)
{
    prof::Scope ps(prof::Project);
    project_into(src, mask, s, dst, clip, pr, bg, a);
}

template <class F, class L>
void project_sprite(const SurfaceT<F, L>& src, Rect s, const Projection& pr, uint32_t bg, SpriteT<F, L>& out)
{
    prof::Scope ps(prof::ProjectSprite);
    sprite_into(src, nullptr, s, pr, bg, out);
}

template <class F, class L>
void project_sprite(const SurfaceT<F, L>& src, const uint8_t* mask, Rect s, const Projection& pr, uint32_t bg,
                    SpriteT<F, L>& out)
{
    prof::Scope ps(prof::ProjectSprite);
    sprite_into(src, mask, s, pr, bg, out);
}

template <class F, class L> void draw_sprite(CanvasT<F, L>& c, const SpriteT<F, L>& s, int a)
{
    prof::Scope ps(prof::DrawSprite);
    Rect d = s.r.intersect(c.clip());
    if (d.empty() || a <= 0)
        return;
    SurfaceT<F, L> dst = c.surface();
    if constexpr (std::is_same_v<L, Rot>) {
        int h = s.r.y1 - s.r.y0;
        for (int x = d.x0; x < d.x1; x++) {
            const uint32_t* col = s.px.data() + (size_t)(x - s.r.x0) * h + (d.y0 - s.r.y0);
            uint32_t* row = dst.mem_row(dst.w - 1 - x);
            for (int y = d.y0; y < d.y1; y++) {
                uint32_t v = col[y - d.y0];
                int cov = v >> 24;
                if (!cov)
                    continue;
                int aa = a * (cov + 1) >> 8;
                row[y] = aa >= 256 ? (v & 0xFFFFFF) : blend_px(row[y], v & 0xFFFFFF, aa);
            }
        }
    } else {
        using T = typename F::T;
        constexpr int sh = kSpriteShift<F>;
        int w = s.r.x1 - s.r.x0;
        uint8_t* mk = c.mask();
        for (int y = d.y0; y < d.y1; y++) {
            const uint32_t* src = s.px.data() + (size_t)(y - s.r.y0) * w + (d.x0 - s.r.x0);
            T* row = dst.row(y);
            for (int x = d.x0; x < d.x1; x++) {
                uint32_t v = src[x - d.x0];
                int cov = v >> sh;
                if (!cov)
                    continue;
                int aa = a * (cov + 1) >> 8;
                T p = (T)(v & ((1u << sh) - 1));
                row[x] = aa >= 256 ? p : F::blend(row[x], p, aa);
                if (mk) {
                    size_t i = dst.index(x, y);
                    mk[i] = cover8(mk[i], aa);
                }
            }
        }
    }
}

void swivel_cols(fx angle, int hinge, int d, SwivelCol* cols)
{
    fx c = cos_deg(angle), sn = sin_deg(angle);
    for (int y = 0; y < kPortraitH; y++) {
        SwivelCol& k = cols[y];
        int ys = y - hinge;
        int64_t den = c + (int64_t)ys * sn / d;
        if (den <= 0) {
            k.src = -1;
            continue;
        }
        int sy = hinge + (int)(((int64_t)ys * kOne * kOne / den + kHalf) >> kFxBits);
        if (sy < 0 || sy >= kPortraitH) {
            k.src = -1;
            continue;
        }
        k.src = sy;
        k.w = (fx)(((int64_t)c << kFxBits) / den);
    }
}

template <class F, class L>
void swivel(const SurfaceT<F, L>& page, const SurfaceT<F, L>& layer, const SurfaceT<F, L>& dst, const SwivelCol* cols,
            uint32_t bg, int base_a, int a, bool motion)
{
    prof::Scope ps(prof::Swivel);
    swivel_into(page, layer, nullptr, dst, cols, bg, base_a, a, motion);
}

template <class F, class L>
void swivel(const SurfaceT<F, L>& page, const SurfaceT<F, L>& layer, const uint8_t* mask, const SurfaceT<F, L>& dst,
            const SwivelCol* cols, uint32_t bg, int base_a, int a, bool motion)
{
    prof::Scope ps(prof::Swivel);
    swivel_into(page, layer, mask, dst, cols, bg, base_a, a, motion);
}

using S = SurfaceT<X888, Rot>;
using SR = SurfaceT<X888, Rows>;
using S16 = SurfaceT<R565, Rows>;

template void warp<X888, Rot>(const S&, const S&, const WarpRow*, uint32_t, int, bool, int, int, int, const ColSpan*,
                              bool, bool);
template void project<X888, Rot>(const S&, Rect, const S&, Rect, const Projection&, uint32_t, int);
template void project_sprite<X888, Rot>(const S&, Rect, const Projection&, uint32_t, SpriteT<X888, Rot>&);
template void draw_sprite<X888, Rot>(CanvasT<X888, Rot>&, const SpriteT<X888, Rot>&, int);
template void swivel<X888, Rot>(const S&, const S&, const S&, const SwivelCol*, uint32_t, int, int, bool);

template void warp<X888, Rows>(const SR&, const SR&, const WarpRow*, uint32_t, int, bool, int, int, int,
                               const ColSpan*, bool, bool);
template void project<X888, Rows>(const SR&, Rect, const SR&, Rect, const Projection&, uint32_t, int);
template void project_sprite<X888, Rows>(const SR&, Rect, const Projection&, uint32_t, SpriteT<X888, Rows>&);
template void draw_sprite<X888, Rows>(CanvasT<X888, Rows>&, const SpriteT<X888, Rows>&, int);
template void swivel<X888, Rows>(const SR&, const SR&, const SR&, const SwivelCol*, uint32_t, int, int, bool);
template void project<X888, Rows>(const SR&, const uint8_t*, Rect, const SR&, Rect, const Projection&, uint32_t, int);
template void project_sprite<X888, Rows>(const SR&, const uint8_t*, Rect, const Projection&, uint32_t,
                                         SpriteT<X888, Rows>&);
template void swivel<X888, Rows>(const SR&, const SR&, const uint8_t*, const SR&, const SwivelCol*, uint32_t, int, int,
                                 bool);

template void warp<R565, Rows>(const S16&, const S16&, const WarpRow*, uint32_t, int, bool, int, int, int,
                               const ColSpan*, bool, bool);
template void warp_part<R565, Rows>(const S16&, int, int, const uint8_t*, uint32_t, Rect, const S16&, Rect,
                                    const TurnCol*, int, TurnCol*, const PartRuns*);
template void warp_part<X888, Rows>(const SR&, int, int, const uint8_t*, uint32_t, Rect, const SR&, Rect,
                                    const TurnCol*, int, TurnCol*, const PartRuns*);
template void project<R565, Rows>(const S16&, const uint8_t*, Rect, const S16&, Rect, const Projection&, uint32_t, int);
template void project_sprite<R565, Rows>(const S16&, const uint8_t*, Rect, const Projection&, uint32_t,
                                         SpriteT<R565, Rows>&);
template void draw_sprite<R565, Rows>(CanvasT<R565, Rows>&, const SpriteT<R565, Rows>&, int);
template void swivel<R565, Rows>(const S16&, const S16&, const uint8_t*, const S16&, const SwivelCol*, uint32_t, int,
                                 int, bool);

}
