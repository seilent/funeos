#pragma once
#include <cstdint>
#include <vector>

#include "glcmd.h"
#include "mip.h"
#include "warp.h"

namespace fd {

inline int gl_blend_dst(int d, int m) { return m == 0 ? d : d == 255 ? 255 - m : d * (255 - m) >> 8; }

struct GlPanTex {
    int w = 0, h = 0;
    double x0 = 0, y0 = 0, sw = 0, sh = 0;
    std::vector<uint32_t> px;
};

void gl_pan_inverse(const Projection& pr, double* m);
void gl_pan_forward(const Projection& pr, const GlPanTex& t, double* h);
bool gl_pan_map(const double* m, double x, double y, double* u, double* v);
GlPanTex gl_pan_geom(const MipViewT<X888>& lv);
void gl_pan_texture(const MipViewT<X888>& lv, bool coverage, GlPanTex& out, uint32_t ground);
void gl_pan_cover_texture(const MipViewT<X888>& lv, GlPanTex& out);
uint32_t gl_pan_texel(const MipViewT<X888>& lv, bool coverage, int i, int j, uint32_t ground);
int64_t gl_pan_write_rect(const MipViewT<X888>& lv, bool coverage, Rect texels, uint32_t* dst, int stride,
                          uint32_t ground);
int64_t gl_pan_write_rect(const MipViewT<X888>& lv, bool coverage, Rect texels, uint32_t* const* dst, int n, int stride,
                          int fold, uint32_t ground);
int64_t gl_pan_write_at(const MipViewT<X888>& lv, int top, int slot_rows, int src_rows, bool coverage, Rect texels,
                        uint32_t* const* dst, int n, int stride, int fold, uint32_t ground, int gx = 0,
                        uint32_t over_ground = 0);
int64_t gl_pan_cover_rect(const MipViewT<X888>& lv, Rect texels, uint32_t* const* dst, int n, int stride, int fold = 0);
int64_t gl_pan_cover_at(const MipViewT<X888>& lv, int top, int slot_rows, int src_rows, Rect texels,
                        uint32_t* const* dst, int n, int stride, int fold = 0, int gx = 0, uint32_t over_ground = 0);
int64_t gl_pan_clear_rect(const MipViewT<X888>& lv, Rect texels, uint32_t* const* dst, int n, int stride, int fold = 0);
int gl_fold_touched(int a, int b, int fold);
int gl_fold_fit(int a, int most, int fold, int64_t cap);
void gl_fold_row(const uint32_t* row, int w, int t, int x, uint32_t* const* dst, int n, int stride, int fold);

inline uint8_t gl_fold_at(const uint32_t* px, int stride, int fold, int x, int y)
{
    int lane = y / fold;
    return (uint8_t)(px[(size_t)(y - lane * fold + 1) * stride + x] >> 8 * gl_lane_byte(lane));
}

int gl_pan_cover(const MipViewT<X888>& lv, bool coverage, const double* m, int x, int y);

}
