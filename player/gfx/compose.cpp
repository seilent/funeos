#include "compose.h"

#include <algorithm>
#include <type_traits>
#include <vector>

#include "../core/prof.h"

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

template <int Bits> int premul_lane(int d, int v, int al, int k, int a)
{
    constexpr int kMax = (1 << Bits) - 1;
    int top = (al * kMax + 127) / 255;
    int c = (d * (256 - k) + std::min(v, top) * a + 128) >> 8;
    return std::min(c, kMax);
}

template <class F> typename F::T premul(typename F::T d, typename F::T v, int al, int a)
{
    int k = (al + 1) * a >> 8;
    if constexpr (std::is_same_v<F, R565>) {
        int r = premul_lane<5>(d >> 11, v >> 11, al, k, a);
        int g = premul_lane<6>(d >> 5 & 63, v >> 5 & 63, al, k, a);
        int b = premul_lane<5>(d & 31, v & 31, al, k, a);
        return (uint16_t)(r << 11 | g << 5 | b);
    } else {
        uint32_t out = 0;
        for (int sh = 0; sh < 24; sh += 8) {
            int c = (int)(d >> sh & 0xFF) - ((int)(d >> sh & 0xFF) * k >> 8) + ((int)(v >> sh & 0xFF) * a >> 8);
            out |= (uint32_t)(c > 255 ? 255 : c) << sh;
        }
        return out;
    }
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
                       int cy, uint32_t bg, int a)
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
        uint32_t g = F::unpack(F::pack(bg));
        T key = F::pack(bg);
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
                if constexpr (std::is_same_v<F, R565>) {
                    if (m) {
                        if (m[sc])
                            row[x] = over_ground(row[x], v, m[sc], g, a);
                        continue;
                    }
                }
                if (v == key)
                    continue;
                row[x] = a >= 256 ? v : F::blend(row[x], v, a);
            }
        }
    }
}

template <class F, class L>
void premul_impl(const SurfaceT<F, L>* under, const SurfaceT<F, L>* over, int mix_a, const SurfaceT<F, L>& layer,
                 const uint8_t* alpha, const SurfaceT<F, L>& dst, fx scale, int cx, int cy, int a)
{
    using T = typename F::T;
    bool premul_on = a > 0 && scale > 0;
    int64_t inv = premul_on ? ((int64_t)kOne << kFxBits) / scale : kOne;
    Taps src_x(dst.w);
    for (int x = 0; x < dst.w; x++) {
        int sx = unscale(x, cx, inv);
        src_x[x] = sx >= 0 && sx < layer.w ? sx : -1;
    }
    for (int y = 0; y < dst.h; y++) {
        T* row = dst.row(y);
        if (under) {
            const T* u = under->row(y);
            const T* o = over->row(y);
            if (mix_a <= 0)
                copy_px(row, u, dst.w);
            else if (mix_a >= 256)
                copy_px(row, o, dst.w);
            else
                for (int x = 0; x < dst.w; x++)
                    row[x] = F::blend(u[x], o[x], mix_a);
        }
        if (!premul_on)
            continue;
        int sy = unscale(y, cy, inv);
        if (sy < 0 || sy >= layer.h)
            continue;
        const T* s = layer.row(sy);
        const uint8_t* al = alpha + layer.index(0, sy);
        for (int x = 0; x < dst.w; x++) {
            int sc = src_x[x];
            if (sc < 0 || !al[sc])
                continue;
            row[x] = premul<F>(row[x], s[sc], al[sc], a);
        }
    }
}

}

template <class F, class L>
void scrim(const SurfaceT<F, L>& page, const SurfaceT<F, L>& dst, uint32_t color, int a, bool motion)
{
    prof::Scope ps(prof::Scrim);
    if constexpr (std::is_same_v<L, Rot>) {
        for (int r = 0; r < dst.w; r++) {
            const uint32_t* s = page.mem_row(r);
            uint32_t* d = dst.mem_row(r);
            if (a <= 0) {
                if (s != d)
                    copy_px(d, s, dst.h);
                continue;
            }
            if (a >= 256) {
                fill_px(d, color, dst.h);
                continue;
            }
            for (int j = 0; j < dst.h; j++)
                d[j] = blend_px(s[j], color, a);
        }
    } else {
        using T = typename F::T;
        T v = F::pack(color);
        int k = alpha5(a);
        for (int y = 0; y < dst.h; y++) {
            const T* s = page.row(y);
            T* d = dst.row(y);
            if (a <= 0) {
                if (s != d)
                    copy_px(d, s, dst.w);
            } else if (a >= 256) {
                fill_px(d, v, dst.w);
            } else if constexpr (std::is_same_v<F, R565>) {
                if (motion)
                    for (int x = 0; x < dst.w; x++)
                        d[x] = lerp565(s[x], v, k);
                else
                    for (int x = 0; x < dst.w; x++)
                        d[x] = blend565(s[x], v, a);
            } else {
                for (int x = 0; x < dst.w; x++)
                    d[x] = F::blend(s[x], v, a);
            }
        }
    }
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

template <class F, class L>
void scrim_shifted(const SurfaceT<F, L>& page, const SurfaceT<F, L>& layer, const SurfaceT<F, L>& dst, uint32_t color,
                   int scrim_a, Rect p, int dy, int a, bool motion)
{
    prof::Scope ps(prof::ScrimShifted);
    if constexpr (!std::is_same_v<F, R565>) {
        scrim(page, dst, color, scrim_a);
        blend_shifted(layer, dst, p, dy, a);
    } else {
        uint16_t v = pack565(color);
        int sa = std::clamp(scrim_a, 0, 256), la = std::clamp(a, 0, 256);
        if (motion) {
            sa = alpha5(sa);
            la = alpha5(la);
        }
        Rect q = p.intersect(dst.rect());
        int y0 = q.empty() || a <= 0 ? 0 : std::max(q.y0 + dy, 0);
        int y1 = q.empty() || a <= 0 ? 0 : std::min(q.y1 + dy, dst.h);
        auto run = [&](auto px) {
            for (int y = 0; y < dst.h; y++) {
                const uint16_t* s = page.row(y);
                uint16_t* d = dst.row(y);
                int x0 = y >= y0 && y < y1 ? q.x0 : dst.w, x1 = x0 < dst.w ? q.x1 : dst.w;
                for (int x = 0; x < x0; x++)
                    d[x] = px(s[x], v, sa);
                if (x0 < dst.w) {
                    const uint16_t* l = layer.row(y - dy);
                    for (int x = x0; x < x1; x++)
                        d[x] = px(px(s[x], v, sa), l[x], la);
                    for (int x = x1; x < dst.w; x++)
                        d[x] = px(s[x], v, sa);
                }
            }
        };
        if (motion)
            run([](uint16_t d, uint16_t s, int k) { return lerp565(d, s, k); });
        else
            run([](uint16_t d, uint16_t s, int k) { return blend565(d, s, k); });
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
    coverage_impl(layer, std::is_same_v<F, R565> ? mask : nullptr, dst, p, scale, cx, cy, color, a, motion);
}

template <class F, class L>
void blend_scaled(const SurfaceT<F, L>& layer, const SurfaceT<F, L>& dst, fx scale, int cx, int cy, uint32_t bg,
                  int a)
{
    prof::Scope ps(prof::BlendScaled);
    blend_scaled_impl(layer, nullptr, dst, scale, cx, cy, bg, a);
}

template <class F, class L>
void blend_scaled(const SurfaceT<F, L>& layer, const uint8_t* mask, const SurfaceT<F, L>& dst, fx scale, int cx,
                  int cy, uint32_t ground, int a)
{
    prof::Scope ps(prof::BlendScaled);
    blend_scaled_impl(layer, std::is_same_v<F, R565> ? mask : nullptr, dst, scale, cx, cy, ground, a);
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
                row[y] = premul<X888>(row[y], s[sc], al[sc], a);
            }
        }
    } else {
        premul_impl<F, L>(nullptr, nullptr, 0, layer, alpha, dst, scale, cx, cy, a);
    }
}

template <class F, class L>
void mix_scaled_premul(const SurfaceT<F, L>& under, const SurfaceT<F, L>& over, int mix_a, const SurfaceT<F, L>& layer,
                       const uint8_t* alpha, const SurfaceT<F, L>& dst, fx scale, int cx, int cy, int a)
{
    prof::Scope ps(prof::MixScaledPremul);
    if constexpr (std::is_same_v<L, Rot>) {
        mix(under, over, dst, mix_a);
        blend_scaled_premul(layer, alpha, dst, scale, cx, cy, a);
    } else {
        premul_impl<F, L>(&under, &over, mix_a, layer, alpha, dst, scale, cx, cy, a);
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

template <class F, class L>
void blend_band(const SurfaceT<F, L>& layer, const SurfaceT<F, L>& dst, Rect b, int dx, int a)
{
    prof::Scope ps(prof::BlendBand);
    b = b.intersect(dst.rect());
    if (b.empty() || a <= 0)
        return;
    if constexpr (std::is_same_v<L, Rot>) {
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
        for (int y = b.y0; y < b.y1; y++) {
            const T* s = layer.row(y) + x0 - dx;
            T* d = dst.row(y) + x0;
            if (a >= 256)
                copy_px(d, s, x1 - x0);
            else
                for (int i = 0; i < x1 - x0; i++)
                    d[i] = F::blend(d[i], s[i], a);
        }
    }
}

#define FD_COMPOSE(F, L)                                                                                              \
    template void scrim<F, L>(const SurfaceT<F, L>&, const SurfaceT<F, L>&, uint32_t, int, bool);                     \
    template void blend_shifted<F, L>(const SurfaceT<F, L>&, const SurfaceT<F, L>&, Rect, int, int, bool);            \
    template void scrim_shifted<F, L>(const SurfaceT<F, L>&, const SurfaceT<F, L>&, const SurfaceT<F, L>&, uint32_t,  \
                                      int, Rect, int, int, bool);                                                     \
    template void coverage_scaled<F, L>(const SurfaceT<F, L>&, const uint8_t*, const SurfaceT<F, L>&, Rect, fx, int,  \
                                        int, uint32_t, int, bool);                                                    \
    template void blend_scaled<F, L>(const SurfaceT<F, L>&, const uint8_t*, const SurfaceT<F, L>&, fx, int, int,      \
                                     uint32_t, int);                                                                  \
    template void blend_scaled_premul<F, L>(const SurfaceT<F, L>&, const uint8_t*, const SurfaceT<F, L>&, fx, int,    \
                                            int, int);                                                                \
    template void mix_scaled_premul<F, L>(const SurfaceT<F, L>&, const SurfaceT<F, L>&, int, const SurfaceT<F, L>&,   \
                                          const uint8_t*, const SurfaceT<F, L>&, fx, int, int, int);                  \
    template void mix<F, L>(const SurfaceT<F, L>&, const SurfaceT<F, L>&, const SurfaceT<F, L>&, int, bool);          \
    template void blend_band<F, L>(const SurfaceT<F, L>&, const SurfaceT<F, L>&, Rect, int, int);

#define FD_COMPOSE_KEYED(F, L)                                                                                        \
    template void coverage_scaled<F, L>(const SurfaceT<F, L>&, const SurfaceT<F, L>&, Rect, fx, int, int, uint32_t,   \
                                        int, bool);                                                                   \
    template void blend_scaled<F, L>(const SurfaceT<F, L>&, const SurfaceT<F, L>&, fx, int, int, uint32_t, int);

FD_COMPOSE(X888, Rot)
FD_COMPOSE(X888, Rows)
FD_COMPOSE(R565, Rows)
FD_COMPOSE_KEYED(X888, Rot)
FD_COMPOSE_KEYED(X888, Rows)

}
