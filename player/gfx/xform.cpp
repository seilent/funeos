#include "xform.h"

#include <algorithm>
#include <cmath>

#include "../core/curves.h"

namespace fd {

void mat3_mul(const double* a, const double* b, double* out)
{
    double r[9];
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++)
            r[i * 3 + j] = a[i * 3] * b[j] + a[i * 3 + 1] * b[3 + j] + a[i * 3 + 2] * b[6 + j];
    std::copy(r, r + 9, out);
}

bool mat3_invert(const double* a, double* out)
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

static double xform_y(const Xform& f)
{
    int64_t up = (int64_t)f.scale * f.eye;
    return (int32_t)(uint32_t)(f.y + up) / 65536.0 - up / 65536.0;
}

bool Xform::front() const
{
    if (swivel)
        return cos_deg(angle) > 0;
    return turn_lift(cos_deg(angle), sin_deg(angle), camera(), hinge, d ? d : 1, -z) > 0;
}

void Xform::inverse(double* m, bool kernel) const
{
    if (hom) {
        double f[9];
        forward(f);
        if (!mat3_invert(f, m))
            std::fill(m, m + 9, 0.0);
        return;
    }
    if (!swivel && (camera() != hinge || z) && !front()) {
        std::fill(m, m + 9, 0.0);
        return;
    }
    const double kPi = 3.14159265358979323846;
    double ang = angle / 65536.0 * kPi / 180.0, c = std::cos(ang), s = std::sin(ang);
    if (kernel) {
        c = cos_deg(angle) / 65536.0;
        s = sin_deg(angle) / 65536.0;
    }
    double h = hinge, cam_x = camera(), dd = d ? d : 1, sc = scale / 65536.0, px = x / 65536.0,
           py = xform_y(*this) + rows_y_, es = eye * s / dd, cz = -z;
    double sm[9] = {1 / sc, 0, -px / sc, 0, 1 / sc, -py / sc, 0, 0, 1};
    double ay[9] = {1 - h * s / dd - cz * (1 - c) / dd, 0,
                    h * c - h + h * cam_x * s / dd + cam_x * cz * (1 - c) / dd + cz * s, -es,
                    c + (cam_x - h) * s / dd + cz * (1 - c) / dd, es * h - eye * cz * (1 - c) / dd, -s / dd, 0,
                    c + cam_x * s / dd};
    double ax[9] = {c, -cam_x * s / dd, cam_x * h * s / dd, 0, 1 - h * s / dd, h * c - h + h * h * s / dd, 0, -s / dd,
                    c + h * s / dd};
    mat3_mul(swivel ? ax : ay, sm, m);
}

void Xform::forward(double* m, bool kernel) const
{
    if (hom) {
        double t[9] = {1, 0, x / 65536.0, 0, 1, y / 65536.0 + rows_y_, 0, 0, 1}, g[9];
        std::copy(hom->h, hom->h + 9, g);
        mat3_mul(t, g, m);
        return;
    }
    double i[9];
    inverse(i, kernel);
    if (!mat3_invert(i, m))
        std::fill(m, m + 9, 0.0);
}

Rect xform_bounds(const Xform& f, Rect r)
{
    if (r.empty())
        return {};
    if (f.plain()) {
        auto lo = [](int v, double t) { return (int)std::floor(v + t); };
        auto hi = [](int v, double t) { return (int)std::ceil(v + t); };
        int ry = f.rows_y();
        double x = f.x / 65536.0, y = xform_y(f);
        return {lo(r.x0, x), lo(r.y0, y) + ry, hi(r.x1, x), hi(r.y1, y) + ry};
    }
    double m[9];
    f.forward(m);
    double x0 = 1e18, y0 = 1e18, x1 = -1e18, y1 = -1e18;
    for (int px : {r.x0, r.x1})
        for (int py : {r.y0, r.y1}) {
            double w = m[6] * px + m[7] * py + m[8];
            if (!(w > 0))
                return kScreen;
            double u = (m[0] * px + m[1] * py + m[2]) / w, v = (m[3] * px + m[4] * py + m[5]) / w;
            x0 = std::min(x0, u);
            y0 = std::min(y0, v);
            x1 = std::max(x1, u);
            y1 = std::max(y1, v);
        }
    auto clamp = [](double v) { return std::clamp(v, -1e6, 1e6); };
    return Rect{(int)std::floor(clamp(x0)), (int)std::floor(clamp(y0)), (int)std::ceil(clamp(x1)),
                (int)std::ceil(clamp(y1))}
        .grow(1);
}

}
