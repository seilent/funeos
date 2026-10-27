#pragma once
#include <cstdint>
#include <vector>

#include "warp.h"

namespace fd {

enum class MipForm { Nearest, Bilinear };

constexpr fx kMipSwitch = 2 * kOne;
constexpr fx kMipSwitchSqrt2 = 92682;
constexpr int kMipBlockBits = 4;

enum : uint8_t { kMipEmpty, kMipPartial, kMipFull };

struct MipBlocks {
    int w = 0, h = 0;
    std::vector<uint8_t> f;
};

struct MipLevel {
    int ox = 0, oy = 0, w = 0, h = 0;
    Rect src, r;
    uint16_t k = 0;
    bool built = false;
    std::vector<uint16_t> v;
    std::vector<uint8_t> m;
    MipBlocks blocks;
};

struct MipView {
    const uint16_t* v = nullptr;
    const uint8_t* m = nullptr;
    size_t stride = 0;
    int shift = 0, ox = 0, oy = 0;
    Rect r, src;
    uint16_t k = 0;
    const MipBlocks* blocks = nullptr;
};

struct MipLayer {
    MipView l0, l1;
};

struct MipCol {
    int32_t a = 0, inc = 0;
    int t = 0, c = 0, fx = 0, bx0 = 0, bx1 = 0;
    bool live = false, in = false;
};

struct MipRun {
    int x = 0, n = 0, s = 0;
};

struct MipScratch {
    std::vector<MipCol> cols;
    std::vector<MipRun> runs;
    std::vector<int> idx;

    MipScratch();
};

struct MipDraw {
    Rect r;
    int level = -1;
};

void mip_alloc(MipLevel& out, Rect r0, bool coverage);
void mip_drop(MipLevel& out);
template <class F = LiveF, class L = LiveL>
void mip_build(const SurfaceT<F, L>& src, const uint8_t* mask, Rect r, uint32_t ground, MipLevel& out);
template <class F = LiveF, class L = LiveL>
void mip_update(const SurfaceT<F, L>& src, const uint8_t* mask, Rect dirty, MipLevel& out);
template <class F = LiveF, class L = LiveL>
void mip_blocks(const SurfaceT<F, L>& src, const uint8_t* mask, Rect r, uint32_t ground, Rect dirty, MipBlocks& out);
template <class F = LiveF, class L = LiveL>
MipView mip_view(const SurfaceT<F, L>& src, const uint8_t* mask, Rect r, uint32_t ground,
                 const MipBlocks* blocks = nullptr);
template <class F = LiveF, class L = LiveL>
MipView mip_view(const SurfaceT<F, L>& src, const uint8_t* mask, int x, int y, uint32_t ground);
MipView mip_view(const MipLevel& l);
fx mip_step(Rect src, const Projection& pr);
int mip_pick(Rect src, const Projection& pr, fx sw);
template <class F = LiveF, class L = LiveL>
MipDraw mip_qp(const MipLayer& l, const SurfaceT<F, L>& dst, const Projection& pr, int a5, MipForm form, int level,
               MipScratch& sc, Rect clip = kScreen);
template <class F = LiveF, class L = LiveL> void mip_ground(const SurfaceT<F, L>& dst, Rect keep, uint32_t ground);
template <class F = LiveF, class L = LiveL>
int mip_menu(const MipLayer& l, const SurfaceT<F, L>& dst, const Projection& pr, int a5, MipForm form, int level,
             MipScratch& sc, Rect busy = kScreen, Rect clip = kScreen);
template <class F = LiveF, class L = LiveL>
void mip_pan(const MipLayer& qp, const MipLayer& menu, const SurfaceT<F, L>& dst, const Projection& pq, int qa5,
             MipForm qf, int ql, const Projection& pm, int ma5, MipForm mf, int ml, uint32_t ground, MipScratch& sc,
             const MipLayer& ring = {}, int ra5 = 0);
template <class F = LiveF, class L = LiveL>
int mip_sprite(const MipLayer& l, const Projection& pr, MipForm form, int level, MipScratch& sc, SpriteT<F, L>& out);

}
