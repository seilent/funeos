#include "font.h"

#include <algorithm>
#include <cfloat>
#include <climits>
#include <cmath>

#include "turn.h"

namespace fd {

namespace {

constexpr float kRoot1_2 = 0.70710678f;

struct EdgeQuad {
    float x[4], y[4], x0, y0, x1, y1, c0, c1, p0, p1;
};

double quad_area(const EdgeQuad& q, float x0, float y0)
{
    float px[12], py[12], tx[12], ty[12];
    int n = 4;
    std::copy(q.x, q.x + 4, px);
    std::copy(q.y, q.y + 4, py);
    for (int side = 0; side < 4 && n > 0; side++) {
        auto in = [&](int i) {
            return side == 0 ? px[i] - x0 : side == 1 ? x0 + 1 - px[i] : side == 2 ? py[i] - y0 : y0 + 1 - py[i];
        };
        int m = 0;
        for (int i = 0; i < n; i++) {
            int j = (i + 1) % n;
            float vi = in(i), vj = in(j);
            if (vi >= 0) {
                tx[m] = px[i];
                ty[m++] = py[i];
            }
            if ((vi >= 0) != (vj >= 0)) {
                float t = vi / (vi - vj);
                tx[m] = px[i] + t * (px[j] - px[i]);
                ty[m++] = py[i] + t * (py[j] - py[i]);
            }
        }
        std::copy(tx, tx + m, px);
        std::copy(ty, ty + m, py);
        n = m;
    }
    double a = 0;
    for (int i = 0; i < n; i++)
        a += (double)px[i] * py[(i + 1) % n] - (double)px[(i + 1) % n] * py[i];
    return std::fabs(a) / 2;
}

}

bool Fonts::caps_turned(const Face& f, const Edge& a, const Edge& b, float sc, int turn, float ox, float oy,
                        float fx, float fy)
{
    const uint8_t* cv = cover_curve();
    int t = (tok::capsInkGap >> kFxBits) - kCapsMargin, sy = turn > 0 ? 1 : -1, lo = turn > 0 ? -1 : 0;
    float k = kRoot1_2 * sc;
    EdgeQuad qa[kEdgeBands], qb[kEdgeBands];
    auto quads = [&](const Edge& e, float dx, float dy, EdgeQuad* q) {
        int n = 0;
        for (int i = 0; i < e.n; i++) {
            const int16_t* v = &f.edge[e.at + 2 * (size_t)i];
            if (v[0] > v[1])
                continue;
            float y0 = f.edge_lo + (e.first + i) * f.edge_h, l = v[0], r = v[1];
            float cx[4] = {l, r, r, l}, cy[4] = {y0, y0, y0 + f.edge_h, y0 + f.edge_h};
            EdgeQuad& o = q[n++];
            for (int c = 0; c < 4; c++) {
                o.x[c] = (cx[c] + sy * cy[c]) * k + dx;
                o.y[c] = sy * (cx[c] - sy * cy[c]) * k + dy;
            }
            o.x0 = *std::min_element(o.x, o.x + 4);
            o.x1 = *std::max_element(o.x, o.x + 4);
            o.y0 = *std::min_element(o.y, o.y + 4);
            o.y1 = *std::max_element(o.y, o.y + 4);
            o.c0 = o.p0 = FLT_MAX;
            o.c1 = o.p1 = -FLT_MAX;
            for (int c = 0; c < 4; c++) {
                o.c0 = std::min(o.c0, o.y[c] - sy * o.x[c]), o.c1 = std::max(o.c1, o.y[c] - sy * o.x[c]);
                o.p0 = std::min(o.p0, o.x[c] + sy * o.y[c]), o.p1 = std::max(o.p1, o.x[c] + sy * o.y[c]);
            }
        }
        return n;
    };
    int na = quads(a, fx, fy, qa), nb = quads(b, ox + fx, oy + fy, qb);
    if (!na || !nb)
        return true;
    float pa1 = -FLT_MAX, pb0 = FLT_MAX;
    for (int i = 0; i < na; i++)
        pa1 = std::max(pa1, qa[i].p1);
    for (int i = 0; i < nb; i++)
        pb0 = std::min(pb0, qb[i].p0);
    if (pb0 - pa1 >= 4)
        return true;
    auto pick = [&](const EdgeQuad* q, int n, int line, int* p, float& x0, float& x1, float& p0, float& p1) {
        int m = 0;
        x0 = p0 = FLT_MAX;
        x1 = p1 = -FLT_MAX;
        for (int i = 0; i < n; i++)
            if (q[i].c1 > line + lo && q[i].c0 < line + lo + 2) {
                p[m++] = i;
                x0 = std::min(x0, q[i].x0);
                x1 = std::max(x1, q[i].x1);
                p0 = std::min(p0, q[i].p0);
                p1 = std::max(p1, q[i].p1);
            }
        return m;
    };
    auto inside = [](const EdgeQuad& e, float x, float y) {
        int pos = 0, neg = 0;
        for (int c = 0; c < 4; c++) {
            int d = (c + 1) & 3;
            float v = (e.x[d] - e.x[c]) * (y - e.y[c]) - (e.y[d] - e.y[c]) * (x - e.x[c]);
            pos += v > 0;
            neg += v < 0;
        }
        return !pos || !neg;
    };
    auto solid = [&](const EdgeQuad* q, const int* p, int m, int x, int y) {
        for (int i = 0; i < m; i++) {
            const EdgeQuad& e = q[p[i]];
            if (e.x0 > x || e.x1 < x + 1 || e.y0 > y || e.y1 < y + 1)
                continue;
            bool in = true;
            for (int c = 0; c < 4 && in; c++)
                in = inside(e, (float)(x + (c & 1)), (float)(y + (c >> 1)));
            if (in)
                return true;
        }
        return false;
    };
    auto cov = [&](const EdgeQuad* q, const int* p, int m, int x, int y) {
        double c = 0;
        for (int i = 0; i < m; i++) {
            const EdgeQuad& e = q[p[i]];
            if (e.x1 > x && e.x0 < x + 1 && e.y1 > y && e.y0 < y + 1)
                c += quad_area(e, (float)x, (float)y);
        }
        return (int)cv[std::clamp((int)std::floor(std::min(c, 1.0) * 255 + 0.5), 0, 255)];
    };
    float ca = FLT_MAX, cb = FLT_MAX, ea = -FLT_MAX, eb = -FLT_MAX;
    for (int i = 0; i < na; i++)
        ca = std::min(ca, qa[i].c0), ea = std::max(ea, qa[i].c1);
    for (int i = 0; i < nb; i++)
        cb = std::min(cb, qb[i].c0), eb = std::max(eb, qb[i].c1);
    int pa[kEdgeBands], pb[kEdgeBands];
    for (int line = (int)std::floor(std::max(ca, cb) - lo - 2), last = (int)std::ceil(std::min(ea, eb) - lo);
         line <= last; line++) {
        float s0, s1, u0, u1, ap0, ap1, bp0, bp1;
        int ma = pick(qa, na, line, pa, s0, s1, ap0, ap1), mb = pick(qb, nb, line, pb, u0, u1, bp0, bp1);
        if (!ma || !mb || bp0 - ap1 >= 4)
            continue;
        int ka = INT_MIN, kb = INT_MAX;
        for (int x = (int)std::ceil(s1); x >= (int)std::floor(s0) - 1 && ka == INT_MIN; x--)
            if (solid(qa, pa, ma, x, line + sy * x))
                ka = x;
        for (int x = (int)std::floor(u0) - 1; x <= (int)std::ceil(u1) && kb == INT_MAX && ka != INT_MIN; x++)
            if (solid(qb, pb, mb, x, line + sy * x))
                kb = x;
        if (ka != INT_MIN && kb != INT_MAX && kb <= ka + 1)
            return false;
        int xa = INT_MIN, xb = INT_MAX;
        for (int x = (int)std::ceil(s1); x >= (int)std::floor(s0) - 1 && xa == INT_MIN; x--)
            if (cov(qa, pa, ma, x, line + sy * x) > t)
                xa = x;
        if (xa == INT_MIN)
            continue;
        for (int x = (int)std::floor(u0) - 1; x <= (int)std::ceil(u1) && xb == INT_MAX; x++)
            if (cov(qb, pb, mb, x, line + sy * x) > t)
                xb = x;
        if (xb == INT_MAX)
            continue;
        bool gap = false;
        for (int x = xa + 1; x < xb && !gap; x++)
            gap = union8((uint8_t)cov(qa, pa, ma, x, line + sy * x), (uint8_t)cov(qb, pb, mb, x, line + sy * x)) <= t;
        if (!gap)
            return false;
    }
    return true;
}

bool Fonts::caps_turn_holds(const Face& f, const Edge& a, const Edge& b, float sc, int mode, int step)
{
    int turn = mode == 2 ? 45 : -45;
    float d = (float)step * kRoot1_2;
    int lo = (int)std::floor(d), hi = (int)std::ceil(d);
    for (int q = 0; q < kPhaseSteps; q++) {
        float fx = (float)q / kPhaseSteps;
        float fy = turn > 0 ? fx : (float)((kPhaseSteps - q) % kPhaseSteps) / kPhaseSteps;
        for (int kx = lo; kx <= hi; kx++)
            for (int ky = lo; ky <= hi; ky++)
                if (!caps_turned(f, a, b, sc, turn, (float)kx, (float)(turn > 0 ? ky : -ky), fx, fy))
                    return false;
    }
    return true;
}

void Fonts::turn_lane(TextStyle& st, int angle)
{
    turned_ = &caps_turn_holds;
    st.phased = true;
    st.turn = (int8_t)angle;
}

}
