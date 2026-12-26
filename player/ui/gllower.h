#pragma once
#include <bitset>

#include "../gfx/glcmd.h"
#include "frame.h"

namespace fd {

constexpr int kGlInkRows = 16, kGlCutMix = 1, kGlCutBands = 2, kGlCutAll = 3, kGlPieces = 4;
constexpr int kGlInkCols = 31, kGlInkW = (kPortraitW + 1 + kGlInkCols) / kGlInkCols;
constexpr uint32_t kGlInkOwed = 1u << kGlInkCols, kGlInkAll = kGlInkOwed - 1;

struct GlSrc {
    uint32_t slot = 0;
    int tx = 0, ty = 0, w = 0, h = 0;
    double x0 = 0, y0 = 0, step = 1;
    GlFmt fmt = GlFmt::Premul;
    int rows = -1, first = 0, fold = 0, flat = -1, bins = 0, gx = 0;
    uint32_t gnd = 0;
    const uint32_t* ink = nullptr;
    bool stale = false, hold = false, move = false, snap = false, inked = false, luma = false;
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
    virtual int pieces(const Op&, GlSrc*, int) const { return 0; }
    virtual bool group(const Frame&, int, int, const FrameSources&, Rect, GlGroup&) const { return false; }
    virtual int cut() const { return 0; }
};

#ifdef FD_GL
constexpr bool kGlPartLayer = board::kGlRoutes[(int)board::GlKey::Part] == board::GlRoute::Layer;
#else
constexpr bool kGlPartLayer = false;
#endif
constexpr int kGlParts = 4;

template <bool> struct GlParts {
};

template <> struct GlParts<true> {
    Rect parts[kGlParts], prev[kGlParts];
    int nparts = 0, nprev = 0, part_at = -1, prev_at = -1;
    uint16_t part_id = 0, prev_id = 0;
    bool part_emit = false;
    bool (*part_of)(const void*, const Op&, uint8_t) = nullptr;
    const void* part_ctx = nullptr;
};

struct GlFlat : GlParts<kGlPartLayer> {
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
    int paint = -1, cut = -1;
    uint32_t slot = 0;
};

GlRect gl_sub(const Op& o, const GlSrc& s);
bool gl_padded(const Op& o, const GlSrc& s);
bool gl_solid_covers(const GlFrameCmd& c, Rect area, float tw, float th);
void gl_quad(const double* fwd, const GlSrc& s, const GlRect& sub, float* m, float tw = kPortraitW,
             float th = kPortraitH);
GlLowered gl_lower(const Frame& f, const FrameSources& fs, const GlSources& s, GlFrameCmd& out,
                   GlStale* stale = nullptr, GlMiss* miss = nullptr, GlFlat* flat = nullptr, bool fit = false,
                   GlStale* over = nullptr);
GlLowered gl_lower_into(const Frame& f, const FrameSources& fs, const GlSources& s, GlFrameCmd& out, int w, int h,
                        Rect damage, GlStale* stale = nullptr, GlMiss* miss = nullptr);
void gl_mark_stale(Frame& f, const GlStale& stale);

}
