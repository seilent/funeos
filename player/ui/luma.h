#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace fd {

inline double srgb_lin(double c)
{
    c /= 255;
    return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
}

inline double luma_of(uint32_t rgb)
{
    return 0.2126729 * srgb_lin(rgb >> 16 & 255) + 0.7151522 * srgb_lin(rgb >> 8 & 255) +
           0.0721750 * srgb_lin(rgb & 255);
}

struct MvLabC {
    double L = 0, a = 0, b = 0;
};

inline double mv_lab_f(double t) { return t > 216.0 / 24389 ? std::cbrt(t) : (24389.0 / 27 * t + 16) / 116; }

inline MvLabC mv_to_lab(double r, double g, double b)
{
    double x = 0.4124564 * r + 0.3575761 * g + 0.1804375 * b, y = 0.2126729 * r + 0.7151522 * g + 0.0721750 * b,
           z = 0.0193339 * r + 0.1191920 * g + 0.9503041 * b;
    double fx = mv_lab_f(x / 0.95047), fy = mv_lab_f(y), fz = mv_lab_f(z / 1.08883);
    return {116 * fy - 16, 500 * (fx - fy), 200 * (fy - fz)};
}

inline double contrast_of(double y1, double y2) { return (std::max(y1, y2) + 0.05) / (std::min(y1, y2) + 0.05); }

}
