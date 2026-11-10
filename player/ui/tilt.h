#pragma once
#include <algorithm>
#include <cmath>

#include "../gfx/xform.h"

namespace fd {

struct TiltPose {
    double rx = 0, ry = 0, depth = 0;
};

inline TiltPose plate_pose(double dx, double dy, double reach, double max_deg)
{
    constexpr double kPi = 3.14159265358979323846;
    double r = max_deg * kPi / 180;
    TiltPose p;
    p.ry = -r * std::clamp(dx / reach, -1.0, 1.0);
    p.rx = r * std::clamp(dy / reach, -1.0, 1.0);
    return p;
}

inline void tilt_matrix(const TiltPose& p, double q, double cx, double cy, double d, double* h)
{
    double ax = p.rx * q, ay = p.ry * q, dz = p.depth * q;
    double ca = std::cos(ax), sa = std::sin(ax), cb = std::cos(ay), sb = std::sin(ay);
    const double to[9] = {1, 0, -cx, 0, 1, -cy, 0, 0, 1}, back[9] = {1, 0, cx, 0, 1, cy, 0, 0, 1};
    const double turn[9] = {d * cb, d * sa * sb, 0, 0, d * ca, 0, -sb, sa * cb, d + dz};
    double m[9];
    mat3_mul(turn, to, m);
    mat3_mul(back, m, h);
}

}
