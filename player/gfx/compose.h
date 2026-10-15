#pragma once
#include "../core/fx.h"
#include <vector>

#include "canvas.h"

namespace fd {

struct Projection {
    fx x = 0, y = 0;
    fx scale = kOne;
    fx angle = 0;
    int hinge = 0;
    int d = 1;
};

struct Sprite {
    Rect r;
    std::vector<uint32_t> px;
};

struct SwivelCol {
    int src = -1;
    fx w = kOne;
};

void scrim(const Surface& page, const Surface& dst, uint32_t color, int a256);
void blend_shifted(const Surface& layer, const Surface& dst, Rect portrait, int dy, int a256);
void coverage_scaled(const Surface& layer, const Surface& dst, Rect portrait, fx scale, int cx, int cy, uint32_t color,
                     int a256);
void blend_scaled(const Surface& layer, const Surface& dst, fx scale, int cx, int cy, uint32_t bg, int a256);
void blend_scaled_premul(const Surface& layer, const uint8_t* alpha, const Surface& dst, fx scale, int cx, int cy,
                         int a256);
void mix(const Surface& under, const Surface& over, const Surface& dst, int a256);
Rect projected_bounds(Rect src, const Projection& pr);
void project(const Surface& src, Rect src_rect, const Surface& dst, Rect clip, const Projection& pr, uint32_t bg,
             int a256);
void blend_band(const Surface& layer, const Surface& dst, Rect band, int dx, int a256);
void project_sprite(const Surface& src, Rect src_rect, const Projection& pr, uint32_t bg, Sprite& out);
void draw_sprite(Canvas& c, const Sprite& s, int a256);
void swivel_cols(fx angle_deg, int hinge_px, int d_px, SwivelCol* cols);
void swivel(const Surface& page, const Surface& layer, const Surface& dst, const SwivelCol* cols, uint32_t bg,
            int base_a256, int a256);

}
