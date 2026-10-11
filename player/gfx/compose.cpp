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
