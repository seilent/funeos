#include "compose.h"

#include <algorithm>

#include "../core/curves.h"

namespace fd {

void scrim(const Surface& page, const Surface& dst, uint32_t color, int a)
{
    for (int r = 0; r < kMemH; r++) {
        const uint32_t* s = page.mem_row(r);
        uint32_t* d = dst.mem_row(r);
        if (a <= 0) {
            if (s != d)
                copy_px(d, s, kMemW);
            continue;
        }
        if (a >= 256) {
            fill_px(d, color, kMemW);
            continue;
        }
        for (int j = 0; j < kMemW; j++)
            d[j] = blend_px(s[j], color, a);
    }
}

void blend_shifted(const Surface& layer, const Surface& dst, Rect p, int dy, int a)
{
    if (a <= 0)
        return;
    Rect m = mem_rect(p);
    int j0 = std::max(m.x0 + dy, 0), j1 = std::min(m.x1 + dy, kMemW);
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
}

void coverage_scaled(const Surface& layer, const Surface& dst, Rect p, fx scale, int cx, int cy, uint32_t color, int a)
{
    p = p.intersect(kScreen);
    if (p.empty() || a <= 0 || scale <= 0)
        return;
    auto fwd = [&](int v, int c) { return c + (int)(((int64_t)(v - c) * scale) >> kFxBits); };
    Rect d{fwd(p.x0, cx) - 1, fwd(p.y0, cy) - 1, fwd(p.x1, cx) + 2, fwd(p.y1, cy) + 2};
    d = d.intersect(kScreen);
    int64_t inv = ((int64_t)kOne << kFxBits) / scale;
    int src_col[kMemW];
    for (int y = d.y0; y < d.y1; y++) {
        int sy = cy + (int)(((int64_t)(y - cy) * inv + kHalf) >> kFxBits);
        src_col[y] = sy >= p.y0 && sy < p.y1 ? sy : -1;
    }
    for (int x = d.x0; x < d.x1; x++) {
        int sx = cx + (int)(((int64_t)(x - cx) * inv + kHalf) >> kFxBits);
        if (sx < p.x0 || sx >= p.x1)
            continue;
        const uint32_t* s = layer.mem_row(kMemH - 1 - sx);
        uint32_t* row = dst.mem_row(kMemH - 1 - x);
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
}

void blend_scaled(const Surface& layer, const Surface& dst, fx scale, int cx, int cy, uint32_t bg, int a)
{
    if (a <= 0 || scale <= 0)
        return;
    int64_t inv = ((int64_t)kOne << kFxBits) / scale;
    int src_col[kMemW];
    for (int y = 0; y < kMemW; y++) {
        int sy = cy + (int)(((int64_t)(y - cy) * inv + kHalf) >> kFxBits);
        src_col[y] = sy >= 0 && sy < kPortraitH ? sy : -1;
    }
    for (int x = 0; x < kPortraitW; x++) {
        int sx = cx + (int)(((int64_t)(x - cx) * inv + kHalf) >> kFxBits);
        if (sx < 0 || sx >= kPortraitW)
            continue;
        const uint32_t* s = layer.mem_row(kMemH - 1 - sx);
        uint32_t* row = dst.mem_row(kMemH - 1 - x);
        for (int y = 0; y < kMemW; y++) {
            int sc = src_col[y];
            if (sc < 0)
                continue;
            uint32_t v = s[sc];
            if (v == bg)
                continue;
            row[y] = a >= 256 ? v : blend_px(row[y], v, a);
        }
    }
}

void blend_scaled_premul(const Surface& layer, const uint8_t* alpha, const Surface& dst, fx scale, int cx, int cy, int a)
{
    if (a <= 0 || scale <= 0)
        return;
    int64_t inv = ((int64_t)kOne << kFxBits) / scale;
    int src_col[kMemW];
    for (int y = 0; y < kMemW; y++) {
        int sy = cy + (int)(((int64_t)(y - cy) * inv + kHalf) >> kFxBits);
        src_col[y] = sy >= 0 && sy < kPortraitH ? sy : -1;
    }
    for (int x = 0; x < kPortraitW; x++) {
        int sx = cx + (int)(((int64_t)(x - cx) * inv + kHalf) >> kFxBits);
        if (sx < 0 || sx >= kPortraitW)
            continue;
        int sr = kMemH - 1 - sx;
        const uint32_t* s = layer.mem_row(sr);
        const uint8_t* al = alpha + (size_t)sr * kMemW;
        uint32_t* row = dst.mem_row(kMemH - 1 - x);
        for (int y = 0; y < kMemW; y++) {
            int sc = src_col[y];
            if (sc < 0 || !al[sc])
                continue;
            int k = (al[sc] + 1) * a >> 8;
            uint32_t v = s[sc], d = row[y], out = 0;
            for (int sh = 0; sh < 24; sh += 8) {
                int c = (int)(d >> sh & 0xFF) - ((int)(d >> sh & 0xFF) * k >> 8) + ((int)(v >> sh & 0xFF) * a >> 8);
                out |= (uint32_t)(c > 255 ? 255 : c) << sh;
            }
            row[y] = out;
        }
    }
}

void mix(const Surface& under, const Surface& over, const Surface& dst, int a)
{
    for (int r = 0; r < kMemH; r++) {
        const uint32_t* u = under.mem_row(r);
        const uint32_t* o = over.mem_row(r);
        uint32_t* d = dst.mem_row(r);
        if (a <= 0)
            copy_px(d, u, kMemW);
        else if (a >= 256)
            copy_px(d, o, kMemW);
        else
            for (int j = 0; j < kMemW; j++)
                d[j] = blend_px(u[j], o[j], a);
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
            int64_t lx = ((int64_t)pr.hinge << kFxBits) + ((X0 * c) << kFxBits) / w;
            int64_t ly = ((int64_t)y << (2 * kFxBits)) / w;
            int dx = (int)((pr.x + (lx * pr.scale >> kFxBits)) >> kFxBits);
            int dy = (int)((pr.y + (ly * pr.scale >> kFxBits)) >> kFxBits);
            out = {std::min(out.x0, dx), std::min(out.y0, dy), std::max(out.x1, dx), std::max(out.y1, dy)};
        }
    return out.grow(2);
}

namespace {

template <class Out> void project_core(const Surface& src, Rect s, Rect d, const Projection& pr, uint32_t bg, Out out)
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
            int v = pr.hinge + (int)(((xp << kFxBits) / den) >> kFxBits);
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
                    uint32_t v = src.mem_row(kMemH - 1 - sx[i])[sy];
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

}

void project(const Surface& src, Rect s, const Surface& dst, Rect clip, const Projection& pr, uint32_t bg, int a)
{
    if (a <= 0)
        return;
    project_core(src, s, projected_bounds(s, pr).intersect(clip), pr, bg, [&](int x, int y, uint32_t v, int cov) {
        uint32_t& o = dst.mem_row(kMemH - 1 - x)[y];
        int aa = a * cov >> 8;
        o = aa >= 256 ? v : blend_px(o, v, aa);
    });
}

void blend_band(const Surface& layer, const Surface& dst, Rect b, int dx, int a)
{
    b = b.intersect(kScreen);
    if (b.empty() || a <= 0)
        return;
    for (int x = b.x0; x < b.x1; x++) {
        int sx = x - dx;
        if (sx < 0 || sx >= kPortraitW)
            continue;
        const uint32_t* s = layer.mem_row(kMemH - 1 - sx);
        uint32_t* d = dst.mem_row(kMemH - 1 - x);
        if (a >= 256) {
            copy_px(d + b.y0, s + b.y0, b.y1 - b.y0);
            continue;
        }
        for (int y = b.y0; y < b.y1; y++)
            d[y] = blend_px(d[y], s[y], a);
    }
}

void project_sprite(const Surface& src, Rect s, const Projection& pr, uint32_t bg, Sprite& out)
{
    out.r = projected_bounds(s, pr).intersect(kScreen);
    int h = out.r.y1 - out.r.y0;
    out.px.assign(out.r.empty() ? 0 : (size_t)(out.r.x1 - out.r.x0) * h, 0);
    project_core(src, s, out.r, pr, bg, [&](int x, int y, uint32_t v, int cov) {
        out.px[(size_t)(x - out.r.x0) * h + (y - out.r.y0)] = (uint32_t)std::min(cov, 255) << 24 | v;
    });
}

void draw_sprite(Canvas& c, const Sprite& s, int a)
{
    Rect d = s.r.intersect(c.clip());
    if (d.empty() || a <= 0)
        return;
    int h = s.r.y1 - s.r.y0;
    Surface dst = c.surface();
    for (int x = d.x0; x < d.x1; x++) {
        const uint32_t* col = s.px.data() + (size_t)(x - s.r.x0) * h + (d.y0 - s.r.y0);
        uint32_t* row = dst.mem_row(kMemH - 1 - x);
        for (int y = d.y0; y < d.y1; y++) {
            uint32_t v = col[y - d.y0];
            int cov = v >> 24;
            if (!cov)
                continue;
            int aa = a * (cov + 1) >> 8;
            row[y] = aa >= 256 ? (v & 0xFFFFFF) : blend_px(row[y], v & 0xFFFFFF, aa);
        }
    }
}

void swivel_cols(fx angle, int hinge, int d, SwivelCol* cols)
{
    fx c = cos_deg(angle), sn = sin_deg(angle);
    for (int y = 0; y < kMemW; y++) {
        SwivelCol& k = cols[y];
        int ys = y - hinge;
        int64_t den = c + (int64_t)ys * sn / d;
        if (den <= 0) {
            k.src = -1;
            continue;
        }
        int sy = hinge + (int)((((int64_t)ys << (2 * kFxBits)) / den + kHalf) >> kFxBits);
        if (sy < 0 || sy >= kMemW) {
            k.src = -1;
            continue;
        }
        k.src = sy;
        k.w = (fx)(((int64_t)c << kFxBits) / den);
    }
}

void swivel(const Surface& page, const Surface& layer, const Surface& dst, const SwivelCol* cols, uint32_t bg,
            int base_a, int a)
{
    int comb = 256 - ((256 - base_a) * (256 - a) >> 8);
    for (int r = 0; r < kMemH; r++) {
        int xs = kMemH - 1 - r;
        const uint32_t* s = page.mem_row(r);
        uint32_t* d = dst.mem_row(r);
        for (int j = 0; j < kMemW; j++) {
            const SwivelCol& k = cols[j];
            uint32_t v = bg;
            bool in = false;
            if (k.src >= 0 && a > 0) {
                int sx = (int)(((int64_t)xs * k.w + kHalf) >> kFxBits);
                if (sx < kPortraitW) {
                    v = layer.mem_row(kMemH - 1 - sx)[k.src];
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
}

}
