#include "rscratch.h"

#define STBTT_malloc(x, u) ((void)(u), fd::raster_alloc(x))
#define STBTT_free(x, u) ((void)(u), fd::raster_free(x))
#define STB_TRUETYPE_IMPLEMENTATION
#include "stb_truetype.h"
#ifndef FD_STB_SPAN
#error "stb_truetype.h without player/gfx/patches/stb_truetype.patch"
#endif
#if STBTT_RASTERIZER_VERSION != 2
#error "stb_truetype.h with STBTT_RASTERIZER_VERSION other than 2"
#endif

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>

#include "turn.h"

namespace fd {

void cover_table(fx gamma, uint8_t* out)
{
    double e = (double)kOne / gamma;
    for (int i = 0; i < 256; i++)
        out[i] = (uint8_t)std::lround(255 * std::pow(i / 255.0, e));
}

const uint8_t* cover_curve()
{
    static const std::array<uint8_t, 256> t = [] {
        std::array<uint8_t, 256> a{};
        cover_table(tok::textCoverGamma, a.data());
        return a;
    }();
    return t.data();
}

static int glyph_walk(const stbtt_fontinfo* info, int gid, int depth, int& budget, int* box)
{
    int g = info->cff.size ? -1 : stbtt__GetGlyfOffset(info, gid);
    if (g < 0 || ttSHORT(info->data + g) >= 0)
        return 0;
    if (depth > 16)
        return -1;
    stbtt_uint8* l = info->data + info->loca;
    int whole = 1, end = info->indexToLocFormat ? info->glyf + (int)ttULONG(l + gid * 4 + 4)
                                                : info->glyf + ttUSHORT(l + gid * 2 + 2) * 2;
    for (int at = g + 10, more = 1; more;) {
        if (--budget < 0 || at + 4 > end)
            return -1;
        stbtt_uint8* p = info->data + at;
        int flags = ttUSHORT(p), part = ttUSHORT(p + 2), args = flags & 1 ? 4 : 2,
            len = 4 + args + (flags & (1 << 3) ? 2 : flags & (1 << 6) ? 4 : flags & (1 << 7) ? 8 : 0);
        if (!(flags & 2) || at + len > end || glyph_walk(info, part, depth + 1, budget, nullptr) < 0)
            return -1;
        stbtt_uint8* q = p + 4 + args;
        int dx = flags & 1 ? ttSHORT(p + 4) : ttCHAR(p + 4), dy = flags & 1 ? ttSHORT(p + 6) : ttCHAR(p + 5),
            sx = flags & (1 << 3) || flags & (1 << 6) || flags & (1 << 7) ? ttSHORT(q) : 16384,
            sy = flags & (1 << 3) ? sx : flags & (1 << 6) ? ttSHORT(q + 2) : flags & (1 << 7) ? ttSHORT(q + 6) : 16384;
        bool two = !(flags & (1 << 3)) && !(flags & (1 << 6)) && flags & (1 << 7);
        if ((two && (ttSHORT(q + 2) || ttSHORT(q + 4))) || std::abs(sx) != 16384 || std::abs(sy) != 16384 ||
            glyph_contours(info, part) < 0)
            whole = 0;
        int a = 0, b = 0, c = 0, d = 0;
        if (box && whole && stbtt_GetGlyphBox(info, part, &a, &b, &c, &d)) {
            box[0] = std::min(box[0], (sx > 0 ? a : -c) + dx);
            box[1] = std::min(box[1], (sy > 0 ? b : -d) + dy);
            box[2] = std::max(box[2], (sx > 0 ? c : -a) + dx);
            box[3] = std::max(box[3], (sy > 0 ? d : -b) + dy);
        }
        at += len;
        more = flags & (1 << 5);
    }
    return whole;
}

bool glyph_matched(const stbtt_fontinfo* info, int gid)
{
    int budget = 256;
    return glyph_walk(info, gid, 0, budget, nullptr) < 0;
}

bool turn_glyph(const stbtt_fontinfo* info, float scale, int gid, int angle, int& w, int& h, int& xoff, int& yoff,
                std::vector<uint8_t>& rows, float sx, float sy, float lift)
{
    if (glyph_matched(info, gid))
        return false;
    RasterScope whole;
    stbtt_vertex* v = nullptr;
    int n = stbtt_GetGlyphShape(info, gid, &v);
    if (n <= 0)
        return false;
    int m = 1, up = (int)ceilf(lift);
    auto most = [&](int x, int y) { m = std::max({m, std::abs(x), std::abs(y + up)}); };
    for (int i = 0; i < n; i++) {
        most(v[i].x, v[i].y);
        if (v[i].type == STBTT_vcurve || v[i].type == STBTT_vcubic)
            most(v[i].cx, v[i].cy);
        if (v[i].type == STBTT_vcubic)
            most(v[i].cx1, v[i].cy1);
    }
    double rad = angle * M_PI / 180;
    bool quarter = angle == 90 || angle == -90, half = angle == 45 || angle == -45;
    const float k = std::min(8.0f, 23000.0f / (float)m),
                r = quarter ? 0.0f : half ? 0.70710678f : (float)std::cos(rad),
                s = quarter ? (angle > 0 ? 1.0f : -1.0f) : half ? (angle > 0 ? r : -r) : (float)std::sin(rad);
    const uint8_t* cv = cover_curve();
    float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
    auto turn = [&](short& x, short& y) {
        float a = (float)x * k, b = ((float)y + lift) * k;
        x = (short)lroundf(a * r + b * s);
        y = (short)lroundf(b * r - a * s);
        x0 = std::min(x0, (float)x);
        x1 = std::max(x1, (float)x);
        y0 = std::min(y0, (float)y);
        y1 = std::max(y1, (float)y);
    };
    for (int i = 0; i < n; i++) {
        turn(v[i].x, v[i].y);
        if (v[i].type == STBTT_vcurve || v[i].type == STBTT_vcubic)
            turn(v[i].cx, v[i].cy);
        if (v[i].type == STBTT_vcubic)
            turn(v[i].cx1, v[i].cy1);
    }
    float sc = scale / k;
    int ix0 = (int)floorf(x0 * sc + sx), ix1 = (int)ceilf(x1 * sc + sx), iy0 = (int)floorf(-y1 * sc + sy),
        iy1 = (int)ceilf(-y0 * sc + sy);
    bool ok = ix1 > ix0 && iy1 > iy0;
    if (ok) {
        w = ix1 - ix0;
        h = iy1 - iy0;
        xoff = ix0;
        yoff = iy0;
        constexpr int kStrip = 64;
        size_t lines = (size_t)std::min(h, kStrip + 1);
        auto* strip = (uint8_t*)raster_alloc((size_t)w * lines);
        auto* runs = (int*)raster_alloc(sizeof(int) * 2 * lines);
        ok = strip && runs;
        rows.clear();
        rows.shrink_to_fit();
        rows.reserve((size_t)h * 4);
        rows.assign((size_t)h * 4, 0);
        for (int y0 = 0, sh = 0; ok && y0 < h; y0 += sh) {
            sh = std::min(kStrip, h - y0);
            if (y0 + sh < h && iy0 + y0 + sh == 0)
                sh++;
            std::fill(strip, strip + (size_t)w * lines, 0);
            stbtt__bitmap bm{w, sh, w, strip};
            {
                RasterScope one;
                stbtt_Rasterize(&bm, 0.35f, v, n, sc, sc, sx, sy, ix0, iy0 + y0, 1, info->userdata);
            }
            for (size_t i = 0; i < (size_t)w * sh; i++)
                strip[i] = cv[strip[i]];
            size_t total = 0;
            for (int y = 0; y < sh; y++) {
                const uint8_t* row = strip + (size_t)y * w;
                int a = 0, b = w;
                while (a < b && !row[a])
                    a++;
                while (b > a && !row[b - 1])
                    b--;
                runs[2 * y] = a;
                runs[2 * y + 1] = b;
                total += (size_t)(b - a);
            }
            rows.reserve(rows.size() + total);
            for (int y = 0; y < sh; y++) {
                const uint8_t* row = strip + (size_t)y * w;
                int a = runs[2 * y], b = runs[2 * y + 1];
                size_t hd = (size_t)(y0 + y) * 4;
                rows[hd] = (uint8_t)a;
                rows[hd + 1] = (uint8_t)(a >> 8);
                rows[hd + 2] = (uint8_t)(b - a);
                rows[hd + 3] = (uint8_t)((b - a) >> 8);
                rows.insert(rows.end(), row + a, row + b);
            }
        }
        raster_free(runs);
        raster_free(strip);
    }
    stbtt_FreeShape(info, v);
    return ok && !raster_failed();
}

int glyph_contours(const stbtt_fontinfo* info, int gid)
{
    int g = info->cff.size ? -1 : stbtt__GetGlyfOffset(info, gid);
    return g < 0 ? 0 : ttSHORT(info->data + g);
}

bool glyph_parts_box(const stbtt_fontinfo* info, int gid, int& x0, int& y0, int& x1, int& y1)
{
    int budget = 256, b[4] = {x0, y0, x1, y1};
    if (glyph_walk(info, gid, 0, budget, b) != 1)
        return false;
    x0 = b[0];
    y0 = b[1];
    x1 = b[2];
    y1 = b[3];
    return true;
}

int glyph_outline_box(const stbtt_fontinfo* info, int gid, int& x0, int& y0, int& x1, int& y1)
{
    if (glyph_matched(info, gid))
        return 0;
    RasterScope whole;
    stbtt_vertex* v = nullptr;
    int n = stbtt_GetGlyphShape(info, gid, &v);
    auto take = [&](int x, int y) {
        x0 = std::min(x0, x);
        y0 = std::min(y0, y);
        x1 = std::max(x1, x);
        y1 = std::max(y1, y);
    };
    for (int i = 0; i < n; i++) {
        take(v[i].x, v[i].y);
        if (v[i].type == STBTT_vcurve || v[i].type == STBTT_vcubic)
            take(v[i].cx, v[i].cy);
        if (v[i].type == STBTT_vcubic)
            take(v[i].cx1, v[i].cy1);
    }
    stbtt_FreeShape(info, v);
    return n;
}

void glyph_rows(const stbtt_fontinfo* info, uint8_t* block, int w, int h, int rows, float sx, float sy, float dx,
                float dy, int ix0, int iy0, int gid, RowSink sink, void* user)
{
    RasterScope whole;
    stbtt_vertex* v = nullptr;
    int n = stbtt_GetGlyphShape(info, gid, &v);
    stbtt__bitmap bm{w, rows, w, block};
    if (w && h && rows)
        stbtt_RasterizeRows(&bm, h, sink, user, 0.35f, v, n, sx, sy, dx, dy, ix0, iy0, 1, info->userdata);
    stbtt_FreeShape(info, v);
}

}
