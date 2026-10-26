#include "glpan.h"

#include <algorithm>
#include <cmath>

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

void gl_pan_texture(const MipViewT<X888>& lv, bool coverage, GlPanTex& out)
{
    Rect r = lv.r;
    out.w = r.x1 - r.x0 + 2;
    out.h = r.y1 - r.y0 + 2;
    double step = (double)(1 << lv.shift);
    out.x0 = (r.x0 - 1) * step;
    out.y0 = (r.y0 - 1) * step;
    out.sw = out.w * step;
    out.sh = out.h * step;
    out.px.assign((size_t)out.w * out.h, coverage ? 0u : 0xFF000000u | (lv.k & 0xFFFFFF));
    for (int j = r.y0; j < r.y1; j++)
        for (int i = r.x0; i < r.x1; i++) {
            size_t a = (size_t)(j - lv.oy) * lv.stride + (size_t)(i - lv.ox);
            uint32_t v = lv.v[a] & 0xFFFFFF, p;
            if (!coverage) {
                p = 0xFF000000u | v;
            } else {
                int m = lv.m ? lv.m[a] : v == (lv.k & 0xFFFFFF) ? 0 : 255;
                p = (uint32_t)m << 24;
                for (int sh = 0; sh < 24; sh += 8) {
                    int q = (int)(v >> sh & 255) - (int)std::lround((lv.k >> sh & 255) * (255 - m) / 255.0);
                    p |= (uint32_t)std::clamp(q, 0, m) << sh;
                }
            }
            out.px[(size_t)(j - r.y0 + 1) * out.w + (i - r.x0 + 1)] = p;
        }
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
