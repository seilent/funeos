#include "glpan.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace fd {

namespace {

void mul(const double* a, const double* b, double* out)
{
    double r[9];
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++)
            r[i * 3 + j] = a[i * 3] * b[j] + a[i * 3 + 1] * b[3 + j] + a[i * 3 + 2] * b[6 + j];
    std::copy(r, r + 9, out);
}

bool invert(const double* a, double* out)
{
    double c[9] = {a[4] * a[8] - a[5] * a[7], a[2] * a[7] - a[1] * a[8], a[1] * a[5] - a[2] * a[4],
                   a[5] * a[6] - a[3] * a[8], a[0] * a[8] - a[2] * a[6], a[2] * a[3] - a[0] * a[5],
                   a[3] * a[7] - a[4] * a[6], a[1] * a[6] - a[0] * a[7], a[0] * a[4] - a[1] * a[3]};
    double det = a[0] * c[0] + a[1] * c[3] + a[2] * c[6];
    if (std::fabs(det) < 1e-300)
        return false;
    for (int i = 0; i < 9; i++)
        out[i] = c[i] / det;
    return true;
}

int texel_cover(const MipViewT<X888>& lv, bool coverage, int i, int j)
{
    if (i < lv.r.x0 || i >= lv.r.x1 || j < lv.r.y0 || j >= lv.r.y1)
        return 0;
    if (!coverage)
        return 255;
    size_t a = (size_t)(j - lv.oy) * lv.stride + (size_t)(i - lv.ox);
    return lv.m ? lv.m[a] : lv.v[a] == lv.k ? 0 : 255;
}

}

void gl_pan_inverse(const Projection& pr, double* m)
{
    const double kPi = 3.14159265358979323846;
    double ang = pr.angle / 65536.0 * kPi / 180.0, c = std::cos(ang), s = std::sin(ang);
    double h = pr.hinge, d = pr.d ? pr.d : 1, sc = pr.scale / 65536.0, px = pr.x / 65536.0, py = pr.y / 65536.0;
    double a[9] = {1 - h * s / d, 0, h * c - h + h * h * s / d, 0, c, 0, -s / d, 0, c + h * s / d};
    double sm[9] = {1 / sc, 0, -px / sc, 0, 1 / sc, -py / sc, 0, 0, 1};
    mul(a, sm, m);
}

void gl_pan_forward(const Projection& pr, const GlPanTex& t, double* h)
{
    double m[9], f[9];
    gl_pan_inverse(pr, m);
    if (!invert(m, f)) {
        std::fill(h, h + 9, 0.0);
        return;
    }
    double u[9] = {t.sw, 0, t.x0, 0, t.sh, t.y0, 0, 0, 1};
    mul(f, u, h);
}

bool gl_pan_map(const double* m, double x, double y, double* u, double* v)
{
    double w = m[6] * x + m[7] * y + m[8];
    if (!(w > 0))
        return false;
    *u = (m[0] * x + m[1] * y + m[2]) / w;
    *v = (m[3] * x + m[4] * y + m[5]) / w;
    return true;
}

uint32_t gl_pan_texel(const MipViewT<X888>& lv, bool coverage, int i, int j)
{
    if (i < lv.r.x0 || i >= lv.r.x1 || j < lv.r.y0 || j >= lv.r.y1)
        return coverage ? 0u : 0xFF000000u | (lv.k & 0xFFFFFF);
    size_t a = (size_t)(j - lv.oy) * lv.stride + (size_t)(i - lv.ox);
    uint32_t v = lv.v[a] & 0xFFFFFF;
    if (!coverage)
        return 0xFF000000u | v;
    int m = lv.m ? lv.m[a] : v == (lv.k & 0xFFFFFF) ? 0 : 255;
    uint32_t p = (uint32_t)m << 24;
    for (int sh = 0; sh < 24; sh += 8) {
        int q = (int)(v >> sh & 255) - (int)std::lround((lv.k >> sh & 255) * (255 - m) / 255.0);
        p |= (uint32_t)std::clamp(q, 0, m) << sh;
    }
    return p;
}

GlPanTex gl_pan_geom(const MipViewT<X888>& lv)
{
    GlPanTex t;
    Rect r = lv.r;
    t.w = r.x1 - r.x0 + 2;
    t.h = r.y1 - r.y0 + 2;
    double step = (double)(1 << lv.shift);
    t.x0 = (r.x0 - 1) * step;
    t.y0 = (r.y0 - 1) * step;
    t.sw = t.w * step;
    t.sh = t.h * step;
    return t;
}

void gl_pan_texture(const MipViewT<X888>& lv, bool coverage, GlPanTex& out)
{
    Rect r = lv.r;
    out = gl_pan_geom(lv);
    out.px.resize((size_t)out.w * out.h);
    for (int j = 0; j < out.h; j++)
        for (int i = 0; i < out.w; i++)
            out.px[(size_t)j * out.w + i] = gl_pan_texel(lv, coverage, r.x0 - 1 + i, r.y0 - 1 + j);
}

int64_t gl_pan_write_rect(const MipViewT<X888>& lv, bool coverage, Rect texels, uint32_t* const* dst, int n, int stride)
{
    Rect r = lv.r;
    texels = texels.intersect({r.x0 - 1, r.y0 - 1, r.x1 + 1, r.y1 + 1});
    if (texels.empty())
        return 0;
    uint32_t k = lv.k & 0xFFFFFF, edge = coverage ? 0u : 0xFF000000u | k;
    uint32_t sub[256];
    if (coverage)
        for (int m = 0; m < 256; m++) {
            sub[m] = 0;
            for (int sh = 0; sh < 24; sh += 8)
                sub[m] |= ((k >> sh & 255) * (uint32_t)(255 - m) + 127) / 255 << sh;
        }
    Rect in = texels.intersect(r);
    int w = texels.x1 - texels.x0;
    static thread_local std::vector<uint32_t> row;
    row.resize((size_t)w);
    for (int j = texels.y0; j < texels.y1; j++) {
        bool inside = !in.empty() && j >= in.y0 && j < in.y1;
        std::fill(row.begin(), row.end(), edge);
        if (inside) {
            size_t a = (size_t)(j - lv.oy) * lv.stride + (size_t)(in.x0 - lv.ox);
            const uint32_t* v = lv.v + a;
            uint32_t* o = row.data() + (in.x0 - texels.x0);
            int cn = in.x1 - in.x0;
            if (!coverage) {
                for (int i = 0; i < cn; i++)
                    o[i] = 0xFF000000u | (v[i] & 0xFFFFFF);
            } else {
                const uint8_t* mk = lv.m ? lv.m + a : nullptr;
                for (int i = 0; i < cn; i++) {
                    uint32_t c = v[i] & 0xFFFFFF;
                    uint32_t m = mk ? mk[i] : c == k ? 0 : 255;
                    if (m == 255) {
                        o[i] = 0xFF000000u | c;
                    } else if (m == 0) {
                        o[i] = 0;
                    } else {
                        uint32_t p = m << 24, d = sub[m];
                        for (int sh = 0; sh < 24; sh += 8) {
                            int q = (int)(c >> sh & 255) - (int)(d >> sh & 255);
                            p |= (uint32_t)std::clamp(q, 0, (int)m) << sh;
                        }
                        o[i] = p;
                    }
                }
            }
        }
        size_t off = (size_t)(j - r.y0 + 1) * stride + (size_t)(texels.x0 - r.x0 + 1);
        for (int b = 0; b < n; b++)
            std::memcpy(dst[b] + off, row.data(), (size_t)w * sizeof(uint32_t));
    }
    return (int64_t)w * (texels.y1 - texels.y0) * n * (int64_t)sizeof(uint32_t);
}

int64_t gl_pan_write_rect(const MipViewT<X888>& lv, bool coverage, Rect texels, uint32_t* dst, int stride)
{
    return gl_pan_write_rect(lv, coverage, texels, &dst, 1, stride);
}

GlFrameCmd gl_pan_cmd(uint32_t ground, const GlPanDraw& menu, const GlPanDraw& ring, const GlPanDraw& qp,
                      const GlPanDraw& bar)
{
    GlFrameCmd c;
    c.ground = ground & 0xFFFFFF;
    for (const GlPanDraw* d : {&menu, &ring, &qp, &bar}) {
        if (d->alpha <= 0 || !d->tex || d->slot <= 0)
            continue;
        GlDraw& g = c.draws[c.count++];
        g.op = GlOp::Quad;
        g.src = (uint32_t)d->slot;
        g.alpha = (uint32_t)std::min(d->alpha, (int)kGlAlphaOne);
        g.filter = GlFilter::Linear;
        double h[9];
        gl_pan_forward(d->pr, *d->tex, h);
        gl_homography(g.m, h, kPortraitW, kPortraitH);
    }
    return c;
}

int gl_pan_cover(const MipViewT<X888>& lv, bool coverage, const double* m, int x, int y)
{
    double u, v;
    if (!gl_pan_map(m, x + 0.5, y + 0.5, &u, &v))
        return 0;
    double step = (double)(1 << lv.shift);
    int i = (int)std::floor(u / step - 0.5), j = (int)std::floor(v / step - 0.5);
    int c[4] = {texel_cover(lv, coverage, i, j), texel_cover(lv, coverage, i + 1, j),
                texel_cover(lv, coverage, i, j + 1), texel_cover(lv, coverage, i + 1, j + 1)};
    bool zero = true, full = true;
    for (int k : c) {
        zero = zero && k == 0;
        full = full && k == 255;
    }
    return zero ? 0 : full ? 2 : 1;
}

}
