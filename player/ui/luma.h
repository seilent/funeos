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

inline double contrast_of(double y1, double y2) { return (std::max(y1, y2) + 0.05) / (std::min(y1, y2) + 0.05); }

}
