#pragma once
#include <cstdint>
#include <memory>
#include <vector>

#include "../core/fx.h"
#include "../gfx/canvas.h"
#include "../gfx/mip.h"
#include "../gfx/xform.h"

namespace fd {

constexpr Rect kNoClip{-(1 << 28), -(1 << 28), 1 << 28, 1 << 28};
constexpr int kFrameDepth = 4;
constexpr size_t kScratchCap = 2 * (size_t)kPortraitW * kPortraitH * (sizeof(Pix) + 1);

enum class OpKind : uint8_t { Quad, Fill, Strip, Group, End, Paint };
enum class Sample : uint8_t { Nearest, Linear };
enum class Blend : uint8_t { Copy, Over };

struct Op {
    OpKind kind = OpKind::Fill;
    uint16_t id = 0;
    uint16_t layer = 0;
    uint32_t version = 0;
    Rect src;
    Rect bounds;
    Xform xf;
    int a = 256;
    Rect clip = kScreen;
    Sample sample = Sample::Nearest;
    Blend blend = Blend::Over;
    uint32_t rgb = 0;
    bool frozen = false;
    bool part = false;
    int level = 0;

    bool same(const Op& o) const;
};

constexpr uint32_t kFrameFull = 1, kFramePan = 2, kFrameFront = 4;

struct Frame {
    static constexpr int kOps = 96, kHoms = 8;
    uint32_t ground = 0;
    Op ops[kOps];
    Hom homs[kHoms];
    int n = 0, nh = 0;
    bool over_cap = false;
    bool over_depth = false;
    int open = 0;
    Rect damage;
    const char* label = "";
    int phase = 0, over = 0;
    uint32_t flags = 0;

    Frame() = default;
    Frame(const Frame& o) { *this = o; }
    Frame& operator=(const Frame& o)
    {
        if (this == &o)
            return *this;
        ground = o.ground;
        std::copy(o.ops, o.ops + kOps, ops);
        std::copy(o.homs, o.homs + kHoms, homs);
        n = o.n;
        nh = o.nh;
        over_cap = o.over_cap;
        over_depth = o.over_depth;
        open = o.open;
        damage = o.damage;
        label = o.label;
        phase = o.phase;
        over = o.over;
        flags = o.flags;
        for (Op& op : ops)
            for (int k = 0; op.xf.hom && k < kHoms; k++)
                if (op.xf.hom == o.homs + k)
                    op.xf.hom = homs + k;
        return *this;
    }
    void reset(uint32_t g, const char* l, int ph, int ov, uint32_t fl)
    {
        ground = g;
        n = 0;
        nh = 0;
        over_cap = false;
        over_depth = false;
        open = 0;
        damage = {};
        label = l;
        phase = ph;
        over = ov;
        flags = fl;
    }
    Op* add(OpKind k, uint16_t id)
    {
        if (n >= kOps) {
            over_cap = true;
            return nullptr;
        }
        if (k == OpKind::Group && open++ >= kFrameDepth)
            over_depth = true;
        if (k == OpKind::End && open > 0)
            open--;
        Op& o = ops[n++];
        o = Op{};
        o.kind = k;
        o.id = id;
        return &o;
    }
    const Hom* homography(const double* m)
    {
        if (nh >= kHoms) {
            over_cap = true;
            return nullptr;
        }
        homs[nh] = Hom::of(m);
        return &homs[nh++];
    }
};

enum class LayerFmt : uint8_t { Opaque, Masked, Mip, Cover };

struct LayerRef {
    Surface s;
    const uint8_t* mask = nullptr;
    uint32_t key = 0;
    LayerFmt fmt = LayerFmt::Opaque;
    int ox = 0, oy = 0;
    const MipLayer* mip = nullptr;
    uint32_t gen = 0;
};

struct RetainedOps {
    static constexpr int kMax = 8;
    Op ops[kMax];
    int n = 0;

    Op* add(OpKind k)
    {
        if (n >= kMax)
            return nullptr;
        Op& o = ops[n++];
        o = Op{};
        o.kind = k;
        return &o;
    }
};

struct FrameSources {
    virtual ~FrameSources() = default;
    virtual bool layer(uint16_t, LayerRef&) const { return false; }
    virtual bool strip(uint16_t, int, uint32_t&, int&) const { return false; }
    virtual bool rects(uint16_t, const Rect*&, int&) const { return false; }
    virtual bool damage(uint16_t, uint32_t, uint32_t, Rect&) const { return false; }
    virtual bool paint(const Op&, Canvas&) const { return false; }
    virtual bool retained(const Op&, RetainedOps&) const { return false; }
};

struct FrameWalks;

struct FrameScratch {
    struct Level {
        std::vector<Pix> px;
        std::vector<uint8_t> m;
    };
    struct ScrimKey {
        const void* page = nullptr;
        uint32_t version = 0, gen = 0, rgb = 0;
        int a = -1;

        bool operator==(const ScrimKey& o) const
        {
            return page == o.page && version == o.version && gen == o.gen && rgb == o.rgb && a == o.a;
        }
    };
    Level lv[kFrameDepth];
    std::vector<WarpRow> rows;
    fx rows_angle = 0;
    int rows_hinge = 0, rows_d = 0, rows_cam = 0;
    std::vector<TurnCol> turn, work;
    Xform turn_xf;
    int turn_w = 0, turn_h = 0;
    std::vector<int> map_x, map_y;
    fx map_scale = 0, map_x0 = 0, map_y0 = 0;
    std::vector<Pix> scrim;
    ScrimKey scrim_held, scrim_seen;
    bool scrim_used = false;
    uint32_t row_builds = 0, turn_builds = 0, map_builds = 0, scrim_builds = 0, scrim_hits = 0;
    std::unique_ptr<MipScratch> mip;
    std::unique_ptr<FrameWalks> walks;

    FrameScratch();
    ~FrameScratch();
    size_t bytes() const;
    void release();
    void drop_scrim();
};

Rect op_bounds(const Op& o);
int frame_group_end(const Frame& f, int i, int i1);
bool frame_over_scratch(const Frame& f);
Rect frame_damage(const Frame& prev, const Frame& next, const FrameSources& src);
Rect frame_damage(const Frame& prev, const Frame& next, const FrameSources& src, FrameScratch& sc);
bool frame_draw(const Frame& f, Canvas& c, const FrameSources& src, FrameScratch& sc);

}
