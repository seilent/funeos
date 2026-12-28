#pragma once
#include <algorithm>
#include <cstdint>

#include "canvas.h"

namespace fd {

struct PanelTiles {
    static constexpr int kSide = 8, kCols = (kPortraitW + kSide - 1) / kSide, kRows = (kPortraitH + kSide - 1) / kSide;
    uint64_t row[kRows] = {};

    static uint64_t cols(int c0, int c1) { return c1 > c0 ? (~0ull >> (64 - (c1 - c0))) << c0 : 0; }
    void add(Rect r)
    {
        r = r.intersect(kScreen);
        if (r.empty())
            return;
        uint64_t m = cols(r.x0 / kSide, (r.x1 + kSide - 1) / kSide);
        for (int y = r.y0 / kSide; y < (r.y1 + kSide - 1) / kSide; y++)
            row[y] |= m;
    }
    void cut(Rect r)
    {
        r = r.intersect(kScreen);
        if (r.empty())
            return;
        uint64_t m = cols((r.x0 + kSide - 1) / kSide, r.x1 / kSide);
        for (int y = (r.y0 + kSide - 1) / kSide; y < r.y1 / kSide; y++)
            row[y] &= ~m;
    }
    void add(const PanelTiles& t)
    {
        for (int y = 0; y < kRows; y++)
            row[y] |= t.row[y];
    }
    void keep(const PanelTiles& t)
    {
        for (int y = 0; y < kRows; y++)
            row[y] &= t.row[y];
    }
    int count(uint64_t of = ~0ull) const
    {
        int n = 0;
        for (uint64_t r : row)
            n += __builtin_popcountll(r & of);
        return n;
    }
    Rect bounds() const
    {
        uint64_t any = 0;
        int y0 = kRows, y1 = 0;
        for (int y = 0; y < kRows; y++)
            if (row[y]) {
                any |= row[y];
                y0 = std::min(y0, y);
                y1 = y + 1;
            }
        if (!any)
            return {};
        return {__builtin_ctzll(any) * kSide, y0 * kSide, (64 - __builtin_clzll(any)) * kSide, y1 * kSide};
    }
};

}
