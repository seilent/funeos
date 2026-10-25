#pragma once
#include <cmath>
#include <cstdint>

namespace fd {

enum class GlOp : uint32_t { Fill = 1, Quad = 2 };

enum class GlFilter : uint32_t { Nearest = 0, Linear = 1 };

constexpr uint32_t kGlAlphaOne = 256;
constexpr uint32_t kGlMaxDraws = 16;

struct GlDraw {
    GlOp op = GlOp::Fill;
    uint32_t src = 0;
    uint32_t color = 0;
    uint32_t alpha = kGlAlphaOne;
    GlFilter filter = GlFilter::Nearest;
    uint32_t pad = 0;
    float m[16] = {};
};

struct GlFrameCmd {
    uint32_t target = 0;
    uint32_t ground = 0;
    uint32_t count = 0;
    uint32_t pad = 0;
    GlDraw draws[kGlMaxDraws];
};

inline void gl_rect(float* m, float x, float y, float w, float h, float tw, float th)
{
    for (int i = 0; i < 16; i++)
        m[i] = 0;
    m[0] = 2 * w / tw;
    m[5] = 2 * h / th;
    m[10] = 1;
    m[12] = 2 * x / tw - 1;
    m[13] = 2 * y / th - 1;
    m[15] = 1;
}

inline void gl_homography(float* m, const double* h, float tw, float th)
{
    for (int i = 0; i < 16; i++)
        m[i] = 0;
    for (int c = 0; c < 3; c++) {
        int col = c == 2 ? 3 : c;
        m[col * 4 + 0] = (float)(2 * h[c] / tw - h[6 + c]);
        m[col * 4 + 1] = (float)(2 * h[3 + c] / th - h[6 + c]);
        m[col * 4 + 3] = (float)h[6 + c];
    }
    m[10] = 1;
}

inline bool gl_corner(const float* m, float u, float v, float tw, float th, float* x, float* y)
{
    float cx = m[0] * u + m[4] * v + m[12], cy = m[1] * u + m[5] * v + m[13], w = m[3] * u + m[7] * v + m[15];
    if (!(std::fabs(w) > 1e-12f))
        return false;
    *x = (cx / w + 1) * tw / 2;
    *y = (cy / w + 1) * th / 2;
    return true;
}

}
