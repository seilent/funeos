#pragma once
#include <bitset>

#include "../gfx/glcmd.h"
#include "frame.h"

namespace fd {

struct GlSrc {
    uint32_t slot = 0;
    int tx = 0, ty = 0, w = 0, h = 0;
    double x0 = 0, y0 = 0, step = 1;
    GlFmt fmt = GlFmt::Premul;
    bool stale = false, hold = false;
};

struct GlSources {
    virtual ~GlSources() = default;
    virtual bool source(const Op& o, GlSrc& s) const = 0;
};

enum class GlLowered { Ok, Cap, Missing, Flatten, Paint, Hold };

using GlStale = std::bitset<Frame::kOps>;

GlRect gl_sub(const Op& o, const GlSrc& s);
void gl_quad(const double* fwd, const GlSrc& s, const GlRect& sub, float* m);
GlLowered gl_lower(const Frame& f, const FrameSources& fs, const GlSources& s, GlFrameCmd& out,
                   GlStale* stale = nullptr);
void gl_mark_stale(Frame& f, const GlStale& stale);

}
