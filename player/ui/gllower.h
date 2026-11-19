#pragma once
#include <bitset>

#include "../gfx/glcmd.h"
#include "frame.h"

namespace fd {

constexpr int kGlInkRows = 16, kGlCutMix = 1, kGlCutBands = 2, kGlCutAll = 3;

struct GlSrc {
    uint32_t slot = 0;
    int tx = 0, ty = 0, w = 0, h = 0;
    double x0 = 0, y0 = 0, step = 1;
    GlFmt fmt = GlFmt::Premul;
    int rows = -1, fold = 0, flat = -1, bins = 0;
    const uint8_t* ink = nullptr;
    bool stale = false, hold = false, move = false;
};

struct GlGroup {
    GlSrc s;
    int key = 0, buf = -1;
    bool held = false, inline_draw = false;
    Rect damage;
    uint32_t clear = 0;
};

struct GlSources {
    virtual ~GlSources() = default;
    virtual bool source(const Op& o, GlSrc& s) const = 0;
    virtual bool group(const Frame&, int, int, const FrameSources&, Rect, GlGroup&) const { return false; }
    virtual int cut() const { return 0; }
};

struct GlFlat {
    int key = 0, buf = -1;
    bool used = false, stale = false;
    GlFrameCmd cmd;
};

enum class GlLowered { Ok, Cap, Missing, Flatten, Paint, Hold };

using GlStale = std::bitset<Frame::kOps>;

struct GlMiss {
    int op = -1;
    uint16_t id = 0, layer = 0;
    uint8_t why = 0;
    int paint = -1;
};

GlRect gl_sub(const Op& o, const GlSrc& s);
bool gl_padded(const Op& o, const GlSrc& s);
void gl_quad(const double* fwd, const GlSrc& s, const GlRect& sub, float* m, float tw = kPortraitW,
             float th = kPortraitH);
GlLowered gl_lower(const Frame& f, const FrameSources& fs, const GlSources& s, GlFrameCmd& out,
                   GlStale* stale = nullptr, GlMiss* miss = nullptr, GlFlat* flat = nullptr);
GlLowered gl_lower_into(const Frame& f, const FrameSources& fs, const GlSources& s, GlFrameCmd& out, int w, int h,
                        Rect damage, GlStale* stale = nullptr, GlMiss* miss = nullptr);
void gl_mark_stale(Frame& f, const GlStale& stale);

}
