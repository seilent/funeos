#include "warp.h"

#include <algorithm>

#include "../core/curves.h"

namespace fd {

void turnstile_rows(fx angle_deg, int hinge_px, int d_px, WarpRow* rows)
{
    fx c = cos_deg(angle_deg), sn = sin_deg(angle_deg);
    for (int x = 0; x < kPortraitW; x++) {
        WarpRow& r = rows[kMemH - 1 - x];
        int X = x - hinge_px;
        int64_t den = c - (int64_t)X * sn / d_px;
        if (den <= 0) {
            r.src = -1;
            continue;
        }
        int64_t a = (int64_t)X * ((int64_t)1 << (2 * kFxBits)) / den;
        int sx = hinge_px + (int)((a + kHalf) >> kFxBits);
        if (sx < 0 || sx >= kPortraitW) {
            r.src = -1;
            continue;
        }
        r.src = kMemH - 1 - sx;
        r.step = (fx)(((int64_t)c << kFxBits) / den);
    }
}

void warp(const Surface& src, const Surface& dst, const WarpRow* rows, uint32_t bg, int a)
{
    for (int row = 0; row < kMemH; row++) {
        uint32_t* d = dst.mem_row(row);
        const WarpRow& r = rows[row];
        if (r.src < 0 || a <= 0) {
            fill_px(d, bg, kMemW);
            continue;
        }
        const uint32_t* s = src.mem_row(r.src);
        int n = kMemW;
        if (r.step > kOne)
            n = (int)std::min<int64_t>(kMemW, (((int64_t)kMemW << kFxBits) + r.step - 1) / r.step);
        uint32_t acc = 0, step = (uint32_t)r.step;
        int i = 0;
        if (a >= 256) {
            if (step == (uint32_t)kOne) {
                copy_px(d, s, n);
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
        if (n < kMemW)
            fill_px(d + n, bg, kMemW - n);
    }
}

}
