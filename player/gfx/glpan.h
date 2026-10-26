#pragma once
#include <cstdint>
#include <vector>

#include "mip.h"
#include "warp.h"

namespace fd {

struct GlPanTex {
    int w = 0, h = 0;
    double x0 = 0, y0 = 0, sw = 0, sh = 0;
    std::vector<uint32_t> px;
};

void gl_pan_inverse(const Projection& pr, double* m);
void gl_pan_forward(const Projection& pr, const GlPanTex& t, double* h);
bool gl_pan_map(const double* m, double x, double y, double* u, double* v);
void gl_pan_texture(const MipViewT<X888>& lv, bool coverage, GlPanTex& out);
int gl_pan_cover(const MipViewT<X888>& lv, bool coverage, const double* m, int x, int y);

}
