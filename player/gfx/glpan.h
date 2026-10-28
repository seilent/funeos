#pragma once
#include <cstdint>
#include <vector>

#include "glcmd.h"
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
GlPanTex gl_pan_geom(const MipViewT<X888>& lv);
void gl_pan_texture(const MipViewT<X888>& lv, bool coverage, GlPanTex& out);
uint32_t gl_pan_texel(const MipViewT<X888>& lv, bool coverage, int i, int j);
int64_t gl_pan_write_rect(const MipViewT<X888>& lv, bool coverage, Rect texels, uint32_t* dst, int stride);
int64_t gl_pan_write_rect(const MipViewT<X888>& lv, bool coverage, Rect texels, uint32_t* const* dst, int n, int stride);

struct GlPanDraw {
    int slot = 0, alpha = 0;
    Projection pr;
    const GlPanTex* tex = nullptr;
};

GlFrameCmd gl_pan_cmd(uint32_t ground, const GlPanDraw& menu, const GlPanDraw& ring, const GlPanDraw& qp,
                      const GlPanDraw& bar);
int gl_pan_cover(const MipViewT<X888>& lv, bool coverage, const double* m, int x, int y);

}
