#define STB_TRUETYPE_IMPLEMENTATION
#include "stb_truetype.h"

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

bool turn_glyph(const stbtt_fontinfo* info, float scale, int gid, int angle, int& w, int& h, int& xoff, int& yoff,
                std::vector<uint8_t>& rows, float sx, float sy, float lift)
{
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
    const float k = std::min(8.0f, 23000.0f / (float)m), r = angle == 90 ? 0.0f : 0.70710678f,
                s = angle == 90 ? 1.0f : angle > 0 ? r : -r;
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
        std::vector<uint8_t> strip((size_t)w * std::min(h, kStrip + 1));
        std::vector<std::pair<int, int>> runs((size_t)std::min(h, kStrip + 1));
        rows.clear();
        rows.shrink_to_fit();
        rows.reserve((size_t)h * 4);
        rows.assign((size_t)h * 4, 0);
        for (int y0 = 0, sh = 0; y0 < h; y0 += sh) {
            sh = std::min(kStrip, h - y0);
            if (y0 + sh < h && iy0 + y0 + sh == 0)
                sh++;
            std::fill(strip.begin(), strip.end(), 0);
            stbtt__bitmap bm{w, sh, w, strip.data()};
            stbtt_Rasterize(&bm, 0.35f, v, n, sc, sc, sx, sy, ix0, iy0 + y0, 1, info->userdata);
            for (size_t i = 0; i < (size_t)w * sh; i++)
                strip[i] = cv[strip[i]];
            size_t total = 0;
            for (int y = 0; y < sh; y++) {
                const uint8_t* row = strip.data() + (size_t)y * w;
                int a = 0, b = w;
                while (a < b && !row[a])
                    a++;
                while (b > a && !row[b - 1])
                    b--;
                runs[(size_t)y] = {a, b};
                total += (size_t)(b - a);
            }
            rows.reserve(rows.size() + total);
            for (int y = 0; y < sh; y++) {
                const uint8_t* row = strip.data() + (size_t)y * w;
                int a = runs[(size_t)y].first, b = runs[(size_t)y].second;
                size_t hd = (size_t)(y0 + y) * 4;
                rows[hd] = (uint8_t)a;
                rows[hd + 1] = (uint8_t)(a >> 8);
                rows[hd + 2] = (uint8_t)(b - a);
                rows[hd + 3] = (uint8_t)((b - a) >> 8);
                rows.insert(rows.end(), row + a, row + b);
            }
        }
    }
    stbtt_FreeShape(info, v);
    return ok;
}

int glyph_contours(const stbtt_fontinfo* info, int gid)
{
    int g = info->cff.size ? -1 : stbtt__GetGlyfOffset(info, gid);
    return g < 0 ? 0 : ttSHORT(info->data + g);
}

bool glyph_parts_box(const stbtt_fontinfo* info, int gid, int& x0, int& y0, int& x1, int& y1)
{
    int g = info->cff.size ? -1 : stbtt__GetGlyfOffset(info, gid);
    if (g < 0 || ttSHORT(info->data + g) >= 0)
        return false;
    stbtt_uint8* p = info->data + g + 10;
    for (int more = 1; more;) {
        int flags = ttUSHORT(p), part = ttUSHORT(p + 2), dx = 0, dy = 0, sx = 16384, sy = 16384;
        p += 4;
        if (!(flags & 2))
            return false;
        if (flags & 1) {
            dx = ttSHORT(p);
            dy = ttSHORT(p + 2);
            p += 4;
        } else {
            dx = ttCHAR(p);
            dy = ttCHAR(p + 1);
            p += 2;
        }
        if (flags & (1 << 3)) {
            sx = sy = ttSHORT(p);
            p += 2;
        } else if (flags & (1 << 6)) {
            sx = ttSHORT(p);
            sy = ttSHORT(p + 2);
            p += 4;
        } else if (flags & (1 << 7)) {
            if (ttSHORT(p + 2) || ttSHORT(p + 4))
                return false;
            sx = ttSHORT(p);
            sy = ttSHORT(p + 6);
            p += 8;
        }
        if (std::abs(sx) != 16384 || std::abs(sy) != 16384 || glyph_contours(info, part) < 0)
            return false;
        int a = 0, b = 0, c = 0, d = 0;
        if (stbtt_GetGlyphBox(info, part, &a, &b, &c, &d)) {
            x0 = std::min(x0, (sx > 0 ? a : -c) + dx);
            y0 = std::min(y0, (sy > 0 ? b : -d) + dy);
            x1 = std::max(x1, (sx > 0 ? c : -a) + dx);
            y1 = std::max(y1, (sy > 0 ? d : -b) + dy);
        }
        more = flags & (1 << 5);
    }
    return true;
}

int glyph_outline_box(const stbtt_fontinfo* info, int gid, int& x0, int& y0, int& x1, int& y1)
{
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

void glyph_bitmap(const stbtt_fontinfo* info, uint8_t* out, int w, int h, int stride, float sx, float sy, float dx,
                  float dy, int ix0, int iy0, int gid)
{
    stbtt_vertex* v = nullptr;
    int n = stbtt_GetGlyphShape(info, gid, &v);
    stbtt__bitmap bm{w, h, stride, out};
    if (w && h)
        stbtt_Rasterize(&bm, 0.35f, v, n, sx, sy, dx, dy, ix0, iy0, 1, info->userdata);
    stbtt_FreeShape(info, v);
}

}
