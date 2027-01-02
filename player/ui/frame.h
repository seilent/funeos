#pragma once
#include <algorithm>
#include <bitset>
#include <cstdint>
#include <memory>
#include <string.h>
#include <vector>

#include "../core/fx.h"
#include "../gfx/canvas.h"
#include "../gfx/compose.h"
#include "../gfx/glass.h"
#include "../gfx/mip.h"
#include "../gfx/xform.h"

namespace fd {

constexpr Rect kNoClip{-(1 << 28), -(1 << 28), 1 << 28, 1 << 28};
constexpr int kFrameDepth = 4;
constexpr int64_t kFrameNs = 16666667;
constexpr size_t kScratchCap = 2 * (size_t)kPortraitW * kPortraitH * (sizeof(Pix) + 1);

enum class OpKind : uint8_t { Quad, Fill, Strip, Group, End, Paint };
enum class Sample : uint8_t { Nearest, Linear };
enum class Blend : uint8_t { Copy, Over, Ground };

enum class Seam : uint8_t { None, Left, Right };

struct GrainPic {
    uint32_t mode = 0;
    uint16_t w = 0, h = 0;

    bool operator==(const GrainPic& o) const { return mode == o.mode && w == o.w && h == o.h; }
};

struct Op {
    OpKind kind = OpKind::Fill;
    uint16_t id = 0;
    uint16_t layer = 0;
    uint32_t version = 0, stand = 0;
    Rect src;
    Rect bounds;
    Xform xf;
    int a = 256;
    Rect clip = kScreen;
    Sample sample = Sample::Nearest;
    Blend blend = Blend::Over;
    uint32_t rgb = 0;
    int gain = 256, lift = 0, post_a = 0, post_v = 0;
    uint16_t over_of = 0;
    bool frozen = false;
    bool part = false;
    bool rest = false;
    bool join = false;
    bool copy = false;
    bool area = false;
    bool covers = false;
    bool cut = false;
    bool known = false;
    Seam seam = Seam::None;
    bool solid = false, luma = false, under = false, stands = false, rims = false, smooth = false, soft = false;
    bool turn = false;
    bool veil = false, pane = false, bare = false, wipe = false;
    uint8_t inner = 0;
    uint8_t plate = 0, lit = 0;
    bool sung = false;
    uint32_t own = 0;
    int own_a = 256, way = 256;
    int level = 0;
    int ox = 0, oy = 0;
    GrainPic grain;

    bool same(const Op& o) const;
};

constexpr uint32_t kFrameFull = 1, kFramePan = 2, kFrameFront = 4, kFrameFive = 8, kFrameParts = 16,
                   kFrameRest = 32;
constexpr uint32_t kFrameEnd = 64, kFrameLines = 128;

struct DamageList {
    static constexpr int kMax = 16;
    Rect r[kMax];
    int n = 0;
    bool whole = false;

    void add(Rect b)
    {
        b = b.intersect(kScreen);
        if (whole || b.empty())
            return;
        for (int i = 0; i < n; i++)
            if (same_rect(b.intersect(r[i]), b))
                return;
        int k = 0;
        for (int i = 0; i < n; i++)
            if (!same_rect(r[i].intersect(b), r[i]))
                r[k++] = r[i];
        n = k;
        if (n == kMax)
            whole = true;
        else
            r[n++] = b;
    }
};

struct GlassLook {
    bool on = false, back = false;
    Rect tile, was, tab;
    uint32_t rail = 0;
    int lit = 0, edge = kPortraitW;
    uint16_t page = 0;
    uint32_t turn = 0;
    float a = 0, b = 0, p = 0, y = 0, song = 1, light = 1, level = 1;
    GlassDrift drift;

    bool same(const GlassLook& o) const
    {
        return on == o.on && (!on || (back == o.back && same_rect(tile, o.tile) && same_rect(was, o.was) &&
                                      same_rect(tab, o.tab) && lit == o.lit && edge == o.edge && page == o.page &&
                                      turn == o.turn && a == o.a && b == o.b && p == o.p && y == o.y &&
                                      song == o.song && light == o.light && level == o.level && rail == o.rail &&
                                      drift.x == o.drift.x && drift.y == o.drift.y));
    }
    bool ground(uint16_t layer) const { return layer == page || layer == page + 1; }
};

struct Frame {
    static constexpr int kOps = board::kFrameOps, kHoms = 8;
    uint32_t ground = 0;
    Op ops[kOps];
    Hom homs[kHoms];
    int n = 0, nh = 0;
    bool over_cap = false;
    bool over_depth = false;
    int open = 0;
    Rect damage;
    DamageList parts;
    const char* label = "";
    int phase = 0, over = 0;
    uint32_t flags = 0;
    uint32_t run = 0;
    GlassLook glass;

    Frame() = default;
    Frame(const Frame& o) { *this = o; }
    Frame& operator=(const Frame& o)
    {
        if (this == &o)
            return *this;
        ground = o.ground;
        std::copy(o.ops, o.ops + o.n, ops);
        std::copy(o.homs, o.homs + o.nh, homs);
        n = o.n;
        nh = o.nh;
        over_cap = o.over_cap;
        over_depth = o.over_depth;
        open = o.open;
        damage = o.damage;
        parts = o.parts;
        label = o.label;
        phase = o.phase;
        over = o.over;
        flags = o.flags;
        run = o.run;
        glass = o.glass;
        for (Op* op = ops; op < ops + n; op++)
            for (int k = 0; op->xf.hom && k < nh; k++)
                if (op->xf.hom == o.homs + k)
                    op->xf.hom = homs + k;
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
        parts = {};
        label = l;
        phase = ph;
        over = ov;
        flags = fl;
        run = 0;
        glass = {};
    }
    bool glassed(int i) const { return glass.on && i == n - 1; }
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
    Op* add_rows(uint16_t id, int y)
    {
        Op* o = add(OpKind::Quad, id);
        if (o)
            o->xf = Xform::rows(y);
        return o;
    }
    static void drop(Op& o, int dy)
    {
        const int64_t d = (int64_t)o.xf.scale * dy;
        o.xf.y += (fx)(d & (kOne - 1));
        o.xf.rows_y_ += (int)(d >> kFxBits);
    }
    static void fold(Op& o, int dy)
    {
        drop(o, dy);
        o.xf.y += fx_int(o.xf.rows_y_);
        o.xf.rows_y_ = 0;
    }
    void lift(int from) { std::rotate(ops, ops + from, ops + n); }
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

enum class LayerFmt : uint8_t { Opaque, Masked, Mip, Cover, Edges, Solid };

inline constexpr bool opaque_fmt(LayerFmt f) { return f == LayerFmt::Opaque || f == LayerFmt::Solid; }

enum class LayerBind : uint8_t { None, Still, Live };

struct LayerRef {
    Surface s;
    const uint8_t* mask = nullptr;
    uint32_t key = 0;
    LayerFmt fmt = LayerFmt::Opaque;
    int ox = 0, oy = 0;
    const MipLayer* mip = nullptr;
    uint32_t gen = 0;
    bool keyed = true;
    const PaneExtent* ext = nullptr;
    const CoverRuns* runs = nullptr;
    const InkRecs* tiles = nullptr;
    bool dither = false, second = false, blurred = false, crisp = false, flat = false, five = false, painted = false,
         secret = false;
    LayerBind bind = LayerBind::None;
    bool over = false;
    uint8_t level = 0;
    bool pieces = false, copy = false, stale_ok = false, stale_start = false, strip = false, move = false,
         part_copy = false, landed = false;
    int band0 = 0, bands = 0;
    uint32_t band_ver[3] = {};
};

struct InkCols {
    struct Band {
        int y0 = 0, y1 = 0, x0 = 0, x1 = 0;
        bool owed = true;
        std::vector<ColSpan> ink, solid, spans, runs;
        std::vector<uint8_t> nspan, nrun;
        std::vector<uint32_t> full;
    };
    const Pix* px = nullptr;
    const uint8_t* mask = nullptr;
    int w = 0, h = 0, stride = 0;
    uint32_t key = 0, gen = 0, seen = 0;
    bool spans = false, runs = false;
    int solid_rows = 0;
    std::vector<Band> bands;

    bool matches(const LayerRef& l, uint32_t g) const
    {
        return px == l.s.px && mask == l.mask && w == l.s.w && h == l.s.h && stride == l.s.stride &&
               key == (uint32_t)LiveF::pack(l.key) && gen == g;
    }
    const Band* band(int y0, int y1, int x0, int x1) const
    {
        for (const Band& b : bands)
            if (b.y0 == y0 && b.y1 == y1 && b.x0 <= x0 && b.x1 >= x1)
                return &b;
        return nullptr;
    }
    size_t bytes() const
    {
        size_t n = bands.capacity() * sizeof(Band);
        for (const Band& b : bands)
            n += (b.ink.capacity() + b.solid.capacity() + b.spans.capacity() + b.runs.capacity()) * sizeof(ColSpan) +
                 b.nspan.capacity() + b.nrun.capacity() + b.full.capacity() * sizeof(uint32_t);
        return n;
    }
};

using StripCols = std::vector<std::unique_ptr<InkCols>>;

struct StripInk {
    LayerRef l;
    int x0 = 0, x1 = 0;
    std::vector<Rect> bands;
};

struct RetainedOps {
    static constexpr int kMax = 24;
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

enum class PaintedBind : uint8_t { None, Whole, Band, Twin, Strip };
enum class PaintedFmt : uint8_t { Premul, Cover };

struct PaintedExt {
    Rect r;
    uint32_t version = 0, gen = 0, rows_gen = 0;
    bool copy = false, overlap = false, keyed = false, opaque = false, hold = false, resident = false, edges = false;
    bool nowindow = false, pieces = false, stamp_move = false, secret = false, wiped = false, five = false;
    bool fade_copy = false, tight = false, pair = false, part_copy = false, once = false, ground_moves = false;
    uint32_t epoch = 0;
    int ground_x1 = 0;
    uint32_t ground = 0;
    PaintedBind bind = PaintedBind::None;
    PaintedFmt fmt = PaintedFmt::Premul;
    bool bands = false, cols = false;
};

template <class V> void zero_vec(V& v)
{
    if (!v.capacity())
        return;
    v.resize(v.capacity());
    explicit_bzero(v.data(), v.size() * sizeof(*v.data()));
}

enum class Painted : uint8_t { Done, Owed, Gone };

struct DamageLog {
    static constexpr int kDepth = 8, kParts = 5;
    struct Step {
        uint32_t from = 0, to = 0;
        Rect r;
        Rect part[kParts];
        int parts = 0;
    };
    struct Base {
        uint32_t v = 0;
        Rect r;
        bool open = false, done = false;
    };
    Step steps[kDepth];
    Base base;
    int n = 0, at = 0;
    void add(uint32_t from, uint32_t to, Rect r);
    void add(uint32_t from, uint32_t to, const Rect* parts, int n);
    bool span(uint32_t v0, uint32_t v1, Rect& out) const;
    int bands(uint32_t v0, uint32_t v1, Rect* out, int cap, bool cols = false) const;
    void clear()
    {
        n = 0;
        base = {};
    }
};

struct FrameSources {
    virtual ~FrameSources() = default;
    virtual bool layer(uint16_t, LayerRef&) const { return false; }
    virtual bool strip(uint16_t, int, uint32_t&, int&) const { return false; }
    virtual bool rects(uint16_t, const Rect*&, int&) const { return false; }
    virtual bool damage(uint16_t, uint32_t, uint32_t, Rect&) const { return false; }
    virtual int damage_bands(uint16_t, uint32_t, uint32_t, Rect*, int) const { return -1; }
    virtual bool damage_base(uint16_t, Rect&, uint32_t&) const { return false; }
    virtual bool paint(const Op&, Canvas&) const { return false; }
    virtual bool retained(const Op&, RetainedOps&) const { return false; }
    virtual bool extent(uint16_t, PaintedExt&) const { return false; }
    virtual bool extent_at(uint16_t id, uint32_t version, PaintedExt& e) const;
    virtual Painted content(uint16_t, uint32_t, Canvas&, int, int, int) const { return Painted::Gone; }
    virtual bool covers(uint16_t) const { return false; }
    virtual Painted cover(uint16_t, uint32_t, uint8_t*, int, Rect, int, int) const { return Painted::Gone; }
    virtual void kept(uint16_t, uint32_t) const {}
};

struct FramePlane {
    void* px = nullptr;
    size_t bytes = 0;
    uint32_t gen = 0;
    uint8_t* mask = nullptr;
    size_t mask_bytes = 0;
};

struct GroupTuple {
    const void* px = nullptr;
    int w = 0, h = 0, stride = 0;
    const uint8_t* mask = nullptr;
    uint32_t key = 0;
    LayerFmt fmt = LayerFmt::Opaque;
    int ox = 0, oy = 0;
    const MipLayer* mip = nullptr;
    uint32_t gen = 0;
    bool ok = false;

    bool operator==(const GroupTuple& o) const
    {
        return px == o.px && w == o.w && h == o.h && stride == o.stride && mask == o.mask && key == o.key &&
               fmt == o.fmt && ox == o.ox && oy == o.oy && mip == o.mip && gen == o.gen && ok == o.ok;
    }
};

struct GroupCopy {
    Frame f;
    Rect area;
    GroupTuple tuples[Frame::kOps];
    bool valid = false;
};

struct FrameWalks;
struct HeldGroup;
struct HeldPlate;
struct LinearScratch;
template <class F, class L> struct InkRowsT;
using FrameInk = InkRowsT<LiveF, LiveL>;
template <class F, class L> struct FlatRowsT;
using FlatRows = FlatRowsT<LiveF, LiveL>;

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
    struct CopyKey {
        uint16_t layer = 0, op = 0;
        uint32_t version = 0, gen = 0, epoch = 0;
        int a = 0, ox = 0, oy = 0;
        Rect r;
        const MipLayer* mip = nullptr;
        uint32_t lkey = 0;
        Xform xf;
        int level = 0;
        Sample sample = Sample::Nearest;
        Blend blend = Blend::Over;
        uint32_t ground = 0;

        bool operator==(const CopyKey& o) const
        {
            return layer == o.layer && op == o.op && version == o.version && gen == o.gen && epoch == o.epoch &&
                   a == o.a && ox == o.ox && oy == o.oy && r.x0 == o.r.x0 && r.y0 == o.r.y0 && r.x1 == o.r.x1 &&
                   r.y1 == o.r.y1 && mip == o.mip && lkey == o.lkey && xf == o.xf && level == o.level &&
                   sample == o.sample && blend == o.blend && ground == o.ground;
        }
    };
    struct CopySlot {
        CopyKey key;
        std::vector<Pix> px, under;
        std::vector<uint8_t> m;
        Rect whole;
        uint32_t used = 0, builds = 0, refills = 0, redraws = 0, hits = 0;
        int rows = 0;
        bool ok = false, owing = false, secret = false;
    };
    struct Table {
        std::unique_ptr<FrameInk> t;
        std::unique_ptr<InkGroups> g;
        const void* px = nullptr;
        uint32_t seen = 0;
    };
    struct KeptRows {
        std::vector<WarpRow> rows;
        fx angle = 0;
        int hinge = 0, d = 0, cam = 0, tx = 0, z = 0, x0 = 0, x1 = 0;
    };
    struct KeptTurn {
        std::vector<TurnCol> cols;
        Xform xf;
        int w = 0, h = 0, x0 = 0, x1 = 0;
    };
    struct Window {
        uint16_t layer = 0;
        int place = -1;
        bool warm = false, shown = false, opaque = false, bands = false, cols = false;
        uint32_t version = 0, gen = 0, epoch = 0, used = 0, drawn = 0;
        Rect r;
        int y0 = 0, n = 0, p0 = 0, p1 = 0, c0 = 0, c1 = 0, o0 = 0, o1 = 0, tries = 0, gain = 0, f0 = 0, f1 = 0;
        size_t at = 0;
        std::vector<Pix> px;
        std::vector<uint8_t> m;
        Rect band[DamageLog::kParts];
        int bn = 0;
    };
    struct Inked {
        std::vector<int16_t> x0, x1, w0, w1;
        const void* px = nullptr;
        int w = 0, h = 0, stride = 0;
        Pix ground = 0;
        uint32_t takes = 0;
        bool ok = false;
    };
    static constexpr size_t kTables = 4, kStale = 64, kKeptRows = 4, kKeptTurns = 16, kCopySlots = 8, kFadeSlots = 3;
    static constexpr size_t kFadeSaid = 16;
    static constexpr int kPlanes = 3, kOwnPlace = kPlanes;
    Level lv[kFrameDepth];
    KeptRows rows[kKeptRows];
    KeptTurn turns[kKeptTurns];
    std::vector<TurnCol> work;
    std::vector<int> map_x, map_y, map2_x, map2_y, lane_at;
    fx map_scale = 0, map_x0 = 0, map_y0 = 0, map2_scale = 0, map2_x0 = 0, map2_y0 = 0;
    static constexpr uint8_t kRowBuilt = 1, kRowSeen = 2;
    std::vector<Pix> scrim;
    ScrimKey scrim_held, scrim_seen;
    const void* scrim_store = nullptr;
    std::vector<uint8_t> scrim_rows;
    uint32_t scrim_ver = 0, scrim_gen = 0, scrim_seen_ver = 0, scrim_seen_gen = 0;
    bool scrim_used = false, pan_said = false, depth_said = false, strip_said = false, laid_said = false;
    const char* cap_labels[16] = {};
    uint32_t row_builds = 0, turn_builds = 0, map_builds = 0, scrim_builds = 0, scrim_hits = 0, flat_builds = 0;
    uint32_t copy_direct = 0, inplace = 0;
    uint32_t mip_inplace = 0, mip_builds = 0, mip_redraws = 0, mip_hits = 0;
    uint32_t scrim_rows_direct = 0, scrim_rows_built = 0, scrim_rows_copied = 0, scrim_runs = 0, scrim_spans = 0,
             scrim_gaps = 0;
    std::vector<Table> tables;
    std::unique_ptr<FrameInk> fresh;
    std::unique_ptr<FlatRows> flat;
    Inked inked;
    bool ink_on = false, ink_held_now = false;
    uint32_t ink_was = 0, ink_now = 0;
    uint64_t ground_inked = 0, ground_of = 0;
    size_t table_cap = SIZE_MAX;
    bool occlude = true, fuse = board::kFuseRows, own = true, fold = true, use_tables = true, check = false;
    bool cover_cut = true;
    bool copies = true, mip_keep = false;
    bool quads = true, bound = true, groups = true, repeat = true, faint = true;
    uint32_t frames = 0, fused_rows = 0, under_rows = 0, owned_rows = 0, table_rows = 0, checked_rows = 0, stale_rows = 0;
    uint64_t mix_px = 0;
    uint32_t mix_runs = 0, fold_rows = 0, run_rows = 0, mixed_rows = 0, joined_rows = 0, key_px = 0, pane_g = 0;
    uint32_t mv_runs = 0, mv_folds = 0;
    bool mv_used = false, mv_keep = true;
    Surface rows_out{};
    Rect rows_done;
    Tone tone[2];
    int tone_key[2][4] = {{-1, 0, 0, 0}, {-1, 0, 0, 0}}, tone_next = 0;
    std::vector<std::pair<const void*, int>> stale;
    std::vector<uint8_t> row_cover, row_fuse, row_under, row_fill, row_k;
    std::vector<Pix> row_g;
    const void* row_k_px = nullptr;
    std::vector<int16_t> col_q, col_y0, col_y1;
    std::vector<int> over_x, over_y;
    std::unique_ptr<MipScratch> mip;
    struct PanSeam {
        std::vector<MipView::T> px;
        std::vector<uint8_t> m;
    };
    MipLayer pan_qp, pan_cut;
    PanSeam pan_seam[2];
    std::unique_ptr<LinearScratch> lin;
    std::unique_ptr<CoverRows> mv_rows, mv_off;
    std::unique_ptr<FrameWalks> walks;
    std::unique_ptr<InkCols> ink_cols, leave_cols;
    StripCols* strip_cols = nullptr;
    uint32_t ink_builds = 0, ink_frame = UINT32_MAX;
    bool extents = true, spans = true, runs = true;
    std::vector<TurnCol> rest, solid, leave_walk, leave_cur, part_base;
    std::vector<uint8_t> leave_idx;
    std::vector<TurnTap> taps;
    struct Whole {
        const Pix* px = nullptr;
        const uint8_t* mask = nullptr;
        uint32_t gen = 0;
        Rect box{};
    };
    static constexpr size_t kWholes = 32;
    Whole wholes[kWholes];
    size_t whole_at = 0;
    PartRows part_rows;
    bool hoist = true, zero_pairs = true, leave_copy = false, leave_land = true;
    std::vector<ColSpan> skip;
    WarpTally warps;
    MapsTally maps;
    bool tally = false, zeros = false, split = true, prefetch = board::kWarpPrefetch, row_walk = board::kWarpRowWalk;
    Level twin, quad;
    bool twin_ref = false;
    CopySlot copy_slots[kCopySlots];
    CopySlot fade_slots[kFadeSlots];
    size_t fade_room = 0;
    uint64_t fade_said[kFadeSaid] = {};
    size_t fade_said_at = 0;
    std::bitset<Frame::kOps> owed;
    std::unique_ptr<HeldGroup> held;
    std::unique_ptr<HeldPlate> plate;
    bool plates = true, plated = false;
    int plate_at = 0, veil_at = -1;
    uint32_t plate_pages = 0, plate_veils = 0;
    std::vector<uint8_t> veil;
    FramePlane lent[kPlanes], comp_last;
    bool lent_ok[kPlanes] = {}, lent_written[kPlanes] = {}, lent_used[kPlanes] = {}, lent_refused[kPlanes] = {};
    std::vector<Window> windows;
    std::vector<Pix> spare_px;
    std::vector<uint8_t> spare_m;
    uint16_t spare_from = 0;
    int spare_n = 0;
    bool windows_on = true;
    uint32_t win_frame = 0, win_held = 0, win_moved = 0, win_gained = 0, win_repainted = 0, win_dropped = 0;
    uint32_t held_serial = 0, held_builds = 0, held_updates = 0, held_unlent = 0, held_refused = 0, held_unheld = 0,
             held_ground_rows = 0, held_stale = 0, held_check = 0;
    uint32_t held_rebuilds[4] = {};
    uint64_t held_px = 0;
    Rect held_stale_rect;
    std::unique_ptr<FrameScratch> glass_sc[3];
    std::unique_ptr<Buffer> glass_px[3];

    FrameScratch();
    ~FrameScratch();
    size_t bytes() const;
    size_t kept_bytes() const;
    void release(bool keep_plate = false);
    std::vector<size_t> shed();
    void take_back(const std::vector<size_t>& caps);
    template <class F> void each_vec(F&& f);
    void drop_scrim();
    void drop_flat();
    void drop_mv();
    CopySlot& copy_slot(uint16_t layer, uint16_t op, bool fade = false);
    void fade_reserve(size_t n);
    bool fade_fits(uint16_t layer, Rect r);
    static void copy_wipe(CopySlot& s);
    template <class F> void copy_drop(uint16_t layer, F&& said)
    {
        for (CopySlot& s : copy_slots)
            if (s.key.layer == layer) {
                said(s);
                if (s.secret)
                    copy_wipe(s);
                s = CopySlot{};
            }
    }
    bool lend(FramePlane level, FramePlane composite, FramePlane menu = {});
    Rect held_owed() const;
    void take_written(bool& level, bool& composite, bool& menu);
    Window* window(uint16_t layer);
    const Window* window(uint16_t layer) const;
    void window_drop(uint16_t layer);
    void windows_yield(int place);
    bool spares(uint16_t layer) const { return layer >= spare_from && layer < spare_from + spare_n; }
    void spare_windows(uint16_t from, int n);
    bool spare_owes(size_t px, bool none) const
    {
        return spare_n > 0 && (spare_px.capacity() ? spare_px.capacity() >= px && spare_px.size() < px : none);
    }
    void spare_open(size_t px);
    void spare_grow(size_t px, size_t part);
    size_t window_bytes() const;
};

const FrameInk* table_of(FrameScratch& sc, const LayerRef& l);
int table_land(FrameScratch& sc, const LayerRef& l, uint32_t was, int y0, int y1);
size_t table_bytes(const FrameScratch& sc);
void table_drop(FrameScratch& sc);
const InkCols* ink_cols_of(FrameScratch& sc, const LayerRef& l, int y0 = 0, int y1 = 0);
bool tile_whole(FrameScratch& sc, const LayerRef& l, Rect s);
InkGroups* groups_of(FrameScratch& sc, const LayerRef& l);
void groups_land(FrameScratch& sc, const LayerRef& l, uint32_t was, int y0, int y1);
int ink_cols_land(FrameScratch& sc, const LayerRef& l, uint32_t was, const Rect* bands, int n, int y0, int y1);
int ink_cols_land(FrameScratch& sc, std::unique_ptr<InkCols>& slot, const LayerRef& l, uint32_t was, const Rect* bands,
                  int n, int y0, int y1);
int ink_cols_fill(FrameScratch& sc, std::unique_ptr<InkCols>& slot, const LayerRef& l);
void strip_cols_land(FrameScratch& sc, const StripInk* strips, int n);
int ink_cols_leave(FrameScratch& sc, const LayerRef& l, int y0, int y1);
bool ink_cols_leave_land(FrameScratch& sc, const LayerRef& l, uint32_t was, Rect r, const uint8_t* before = nullptr,
                         int* cols = nullptr);
void ink_census(const LayerRef& l, Rect r, uint32_t* n);
bool ink_full(const LayerRef& l, Rect r);
void ink_scan(const LayerRef& l, Rect r, InkCols::Band& b);
void ink_keep(InkCols::Band& b);

Rect op_bounds(const Op& o);
bool op_laid(const Frame& f, int i);
int frame_group_end(const Frame& f, int i, int i1);
bool frame_over_scratch(const Frame& f);
Rect frame_damage(const Frame& prev, const Frame& next, const FrameSources& src, DamageList* out = nullptr);
Rect frame_damage(const Frame& prev, const Frame& next, const FrameSources& src, FrameScratch& sc,
                  DamageList* out = nullptr);
int frame_still(const Frame& prev, const Frame& next, const FrameSources& src, const FrameScratch& sc, Rect* out,
                int cap);
bool frame_draw(const Frame& f, Canvas& c, const FrameSources& src, FrameScratch& sc);
bool frame_level_bake(const Op* q, int n, Canvas& c, const FrameSources& src, FrameScratch& sc);
bool frame_draw_ops(const Frame& f, int i0, int i1, Canvas& c, const FrameSources& src, FrameScratch& sc);
int frame_warm_rows(const Frame& f, const FrameSources& src, FrameScratch& sc);
int frame_warm_paths(const Frame& f, Canvas& c, const FrameSources& src, FrameScratch& sc, bool store);
bool frame_copy_lacks(const Op& q, uint32_t ground, const FrameSources& src, const FrameScratch& sc);
void frame_copy_step(const Op& q, uint32_t ground, const FrameSources& src, FrameScratch& sc, int rows);
bool frame_plate(const Op& o);
uint32_t frame_plate_version(const FrameScratch& sc, uint32_t version);
void frame_plate_drop(FrameScratch& sc);
bool frame_group_keyed(const Op& o);
Rect frame_group_area(const Frame& f, int i, int end);
void frame_group_copy(const Frame& f, int i, int end, const FrameSources& src, GroupCopy& out);
uint64_t frame_group_hash(const Frame& f, int i, int end, const FrameSources& src);
uint64_t frame_group_hash(const GroupCopy& held);
bool frame_group_same(const GroupCopy& held, const Frame& next, int ni, int nend, const FrameSources& src);
Rect frame_group_damage(const GroupCopy& held, const Frame& next, int ni, int nend, const FrameSources& src);
#ifndef FD_ALSA
extern bool frame_group_hash_force;
#endif
void frame_mark_owed(Frame& f, const std::bitset<Frame::kOps>& owed);
bool window_kind(const PaintedExt& e);
inline bool window_own(const PaintedExt& e) { return e.resident || e.pieces; }
bool window_extent(FrameScratch& sc, FrameScratch::Window& w, const PaintedExt& e);
FrameScratch::Window* window_place(FrameScratch& sc, uint16_t layer, const PaintedExt& e, int y0, int n, bool own,
                                   bool frame);
Painted window_paint(FrameScratch& sc, FrameScratch::Window& w, const FrameSources& src, uint32_t version,
                     uint32_t epoch, int rows);
Painted window_need(FrameScratch& sc, FrameScratch::Window& w, const FrameSources& src, const PaintedExt& e, int y0,
                    int y1);
bool window_retry(FrameScratch::Window& w);
bool window_owes(const FrameScratch::Window& w);
bool window_seed(FrameScratch& sc, const Frame& f, const FrameSources& src, uint16_t layer, uint32_t version,
                 const Surface& from);

}
