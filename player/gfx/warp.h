#pragma once
#include "../core/fx.h"
#include "canvas.h"

namespace fd {

struct WarpRow {
    int src = -1;
    fx step = kOne;
};

void turnstile_rows(fx angle_deg, int hinge_px, int d_px, WarpRow* rows);
void warp(const Surface& src, const Surface& dst, const WarpRow* rows, uint32_t bg, int a256);

}
