#pragma once
#include "../core/fx.h"
#include "canvas.h"

namespace fd {

struct SwivelCol {
    int src = -1;
    fx w = kOne;
};

void scrim(const Surface& page, const Surface& dst, uint32_t color, int a256);
void blend_shifted(const Surface& layer, const Surface& dst, Rect portrait, int dy, int a256);
void coverage_scaled(const Surface& layer, const Surface& dst, Rect portrait, fx scale, int cx, int cy, uint32_t color,
                     int a256);
void blend_scaled(const Surface& layer, const Surface& dst, fx scale, int cx, int cy, uint32_t bg, int a256);
void swivel_cols(fx angle_deg, int hinge_px, int d_px, SwivelCol* cols);
void swivel(const Surface& page, const Surface& layer, const Surface& dst, const SwivelCol* cols, uint32_t bg,
            int base_a256, int a256);

}
