#include "frame.h"

#include <algorithm>
#include <array>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <type_traits>

#include "../core/curves.h"
#include "../core/prof.h"
#include "../gfx/backdrop.h"
#include "../gfx/compose.h"
#include "../gfx/glass.h"
#include "../gfx/kernels.h"
#include "../gfx/pairs.h"
#include "tokens.h"

namespace fd {

namespace {

#ifdef FD_RESCUE
[[gnu::always_inline]] inline bool cut_path(const Op& o)
{
    static bool said = false;
    if (!said) {
        said = true;
        fprintf(stderr, "funeos-rescue: frame op %u kind %d reaches a path the rescue build leaves out\n",
                (unsigned)o.id, (int)o.kind);
    }
    return false;
}
#endif

Rect shift(Rect r, fx dx, fx dy)
{
    int x = fx_round(dx), y = fx_round(dy);
    return {r.x0 + x, r.y0 + y, r.x1 + x, r.y1 + y};
}

struct Key {
    uint32_t p[kFrameDepth + 1];
    int n = 0;

    bool operator==(const Key& o) const { return n == o.n && std::equal(p, p + n, o.p); }
};

struct Entry {
    int op = 0;
    int groups[kFrameDepth];
    int depth = 0;
    Key key;
    Rect b;
};

struct Walk {
    Entry leaves[Frame::kOps];
    Entry groups[Frame::kOps];
    int nl = 0, ng = 0;
};

uint32_t tag(const Op& o) { return (uint32_t)o.kind << 16 | o.id; }

bool ringed(const Op& o) { return o.sample == Sample::Linear || o.turn; }

Rect sampled(const Op& o, Rect r) { return xform_bounds(o.xf, ringed(o) ? r.grow(1) : r); }

bool sampled_since(const Op& o, uint32_t from, const FrameSources& src, Rect& out)
{
    Rect all, seen, parts[DamageLog::kParts];
    if (!src.damage(o.layer, from, o.version, all))
        return false;
    int n = src.damage_bands(o.layer, from, o.version, parts, DamageLog::kParts);
    if (n < 0)
        seen = all.intersect(o.src);
    for (int i = 0; i < n; i++)
        seen = seen.unite(parts[i].intersect(o.src.grow(ringed(o))));
    out = seen.empty() ? Rect{} : sampled(o, seen);
    return true;
}

#ifdef FD_RESCUE
constexpr bool turned(const Op&) { return false; }
#else
bool turned(const Op& o) { return o.kind == OpKind::Strip && o.xf.angle != 0; }
#endif

Rect geom(const Op& o)
{
    return (o.kind == OpKind::Quad || turned(o) ? sampled(o, o.src) : o.src).intersect(o.clip);
}

Rect chain(const Frame& f, Rect b, const int* g, int depth)
{
    for (int k = depth - 1; k >= 0 && !b.empty(); k--) {
        const Op& go = f.ops[g[k]];
        b = sampled(go, b).intersect(go.clip);
    }
    return b;
}

const Entry* find(const Entry* v, int n, const Key& k)
{
    for (int i = 0; i < n; i++)
        if (v[i].key == k)
            return &v[i];
    return nullptr;
}

bool walk(const Frame& f, int i0, int i1, Walk& w)
{
    int g[kFrameDepth];
    int open[kFrameDepth];
    int depth = 0;
    w.nl = w.ng = 0;
    for (int i = i0; i < i1; i++) {
        const Op& o = f.ops[i];
        if (o.kind == OpKind::End) {
            if (depth == 0)
                return false;
            depth--;
            continue;
        }
        Entry e;
        e.op = i;
        e.depth = depth;
        std::copy(g, g + depth, e.groups);
        for (int k = 0; k < depth; k++)
            e.key.p[k] = tag(f.ops[g[k]]);
        e.key.p[depth] = tag(o);
        e.key.n = depth + 1;
        if (find(w.leaves, w.nl, e.key) || find(w.groups, w.ng, e.key))
            return false;
        if (o.kind == OpKind::Group) {
            if (!o.bounds.empty())
                e.b = o.bounds;
            else
                e.b = chain(f, o.src.empty() ? Rect{} : sampled(o, o.src).intersect(o.clip), g, depth);
            if (depth >= kFrameDepth)
                return false;
            open[depth] = w.ng;
            g[depth++] = i;
            w.groups[w.ng++] = e;
            continue;
        }
        e.b = o.bounds.empty() ? chain(f, geom(o), g, depth) : o.bounds;
        for (int k = 0; k < depth; k++) {
            Entry& ge = w.groups[open[k]];
            const Op& go = f.ops[ge.op];
            if (go.src.empty() && go.bounds.empty())
                ge.b = ge.b.unite(e.b);
        }
        w.leaves[w.nl++] = e;
    }
    return depth == 0;
}

bool chain_same(const Frame& a, const Entry& ea, const Frame& b, const Entry& eb)
{
    if (ea.depth != eb.depth)
        return false;
    for (int k = 0; k < ea.depth; k++)
        if (!a.ops[ea.groups[k]].same(b.ops[eb.groups[k]]))
            return false;
    return true;
}

struct Tgt {
    Surface s;
    uint8_t* m = nullptr;
    Rect clip;
};

Pix key_blend(Pix d, Pix v, int m, Pix k, int a)
{
    if constexpr (std::is_same_v<LiveF, R565>)
        return over_ground5(d, v, m, k, alpha5(a));
    else
        return over_ground256(d, v, m, k, a);
}

Pix tint_blend(Pix d, Pix c, int a)
{
    if constexpr (std::is_same_v<LiveF, R565>)
        return lerp565(d, c, alpha5(a));
    else
        return LiveF::blend(d, c, a);
}

constexpr double kEdge = 1e-9;
constexpr bool kLaid = board::kBackend == board::BackendKind::Gl;

bool toned(const Op& o) { return o.gain != 256 || o.lift != 0 || o.post_a != 0; }

const Tone* tone_of(const Op& o, FrameScratch& sc)
{
    if (!toned(o))
        return nullptr;
    for (int k = 0; k < 2; k++)
        if (sc.tone_key[k][0] == o.gain && sc.tone_key[k][1] == o.lift && sc.tone_key[k][2] == o.post_a &&
            sc.tone_key[k][3] == o.post_v)
            return &sc.tone[k];
    int k = sc.tone_next;
    sc.tone_next ^= 1;
    sc.tone[k].build(o.gain, o.lift, o.post_a, o.post_v);
    sc.tone_key[k][0] = o.gain;
    sc.tone_key[k][1] = o.lift;
    sc.tone_key[k][2] = o.post_a;
    sc.tone_key[k][3] = o.post_v;
    return &sc.tone[k];
}

bool px_translate(const Xform& xf);

void quad_px(const Op& o, const LayerRef& l, Tgt& t, Rect clip, const Tone* tone = nullptr)
{
    Rect have{l.ox, l.oy, l.ox + l.s.w, l.oy + l.s.h};
    Rect src = o.src.intersect(have);
    if (src.empty() || o.a <= 0)
        return;
    Rect b = sampled(o, src).intersect(clip).intersect(t.clip).intersect(t.s.rect());
    if (b.empty())
        return;
    prof::Scope ps(prof::FrameQuad);
    Pix key = LiveF::pack(l.key), tint = LiveF::pack(o.rgb);
    uint32_t kc = LiveF::unpack(key);
    bool masked = l.fmt == LayerFmt::Masked && l.mask, tinted = l.fmt == LayerFmt::Cover, bare = tinted && l.mask,
         edges = l.fmt == LayerFmt::Edges && l.mask;
    auto cover = [&](int i, int j) {
        if (tinted)
            return l.mask ? (int)l.mask[l.s.index(i - l.ox, j - l.oy)]
                          : (int)(LiveF::unpack(l.s.at(i - l.ox, j - l.oy)) >> 8 & 255);
        if (edges) {
            int x = i - l.ox, y = j - l.oy;
            return x == 0 ? (int)l.mask[y] : x == l.s.w - 1 ? (int)l.mask[(size_t)l.s.h + (size_t)y] : 255;
        }
        return masked ? (int)l.mask[l.s.index(i - l.ox, j - l.oy)] : 255;
    };
    auto read = [&](int i, int j) {
        return l.s.at(i - l.ox, j - l.oy);
    };
    auto texel = [&](int i, int j, uint32_t& c) -> int {
        if (i < src.x0 || i >= src.x1 || j < src.y0 || j >= src.y1) {
            c = kc;
            return 0;
        }
        c = bare ? 0 : LiveF::unpack(read(i, j));
        return cover(i, j);
    };
    auto put = [&] [[gnu::always_inline]] (int x, int y, Pix px, int cov) {
        if (cov <= 0)
            return;
        if (tone && (l.fmt == LayerFmt::Opaque || l.fmt == LayerFmt::Solid))
            px = (*tone)(px);
        Pix& d = t.s.at(x, y);
        if (tinted)
            d = tint_blend(d, tint, (cov + 1) * o.a >> 8);
        else
            d = key_blend(d, px, cov, key, o.a);
        if (t.m) {
            size_t mi = t.s.index(x, y);
            t.m[mi] = cover8(t.m[mi], (o.a * cov + 127) / 255);
        }
    };
    auto nearest = [&] [[gnu::always_inline]] (int x, int y, int i, int j) {
        if (i < src.x0 || i >= src.x1 || j < src.y0 || j >= src.y1)
            return;
        Pix px = bare ? Pix{} : read(i, j);
        put(x, y, px, cover(i, j));
    };
    if (o.sample == Sample::Nearest && px_translate(o.xf) && o.xf.camera() == o.xf.hinge && o.xf.z == 0) {
        int tx = o.xf.x >> kFxBits, ty = o.xf.y >> kFxBits;
        for (int y = b.y0; y < b.y1; y++)
            for (int x = b.x0; x < b.x1; x++)
                nearest(x, y, x - tx, y - ty);
        return;
    }
    double m[9];
    o.xf.inverse(m);
    for (int y = b.y0; y < b.y1; y++)
        for (int x = b.x0; x < b.x1; x++) {
            double X = x + 0.5, Y = y + 0.5, w = m[6] * X + m[7] * Y + m[8];
            if (!(w > 0))
                continue;
            double u = (m[0] * X + m[1] * Y + m[2]) / w, v = (m[3] * X + m[4] * Y + m[5]) / w;
            if (!(u > src.x0 - 2 && u < src.x1 + 2 && v > src.y0 - 2 && v < src.y1 + 2))
                continue;
            if (o.sample == Sample::Nearest) {
                nearest(x, y, (int)std::floor(u + kEdge), (int)std::floor(v + kEdge));
                continue;
            }
            u -= 0.5;
            v -= 0.5;
            int i = (int)std::floor(u), j = (int)std::floor(v);
            double fu = u - i, fv = v - j, acc[3] = {0, 0, 0}, ac = 0;
            const double wt[4] = {(1 - fu) * (1 - fv), fu * (1 - fv), (1 - fu) * fv, fu * fv};
            for (int k = 0; k < 4; k++) {
                uint32_t c = 0;
                int cv = texel(i + (k & 1), j + (k >> 1), c);
                ac += wt[k] * cv;
                for (int ch = 0; ch < 3; ch++)
                    acc[ch] += wt[k] * (c >> (8 * ch) & 255);
            }
            int cov = (int)std::lround(ac);
            uint32_t rgb = 0;
            for (int ch = 0; ch < 3; ch++)
                rgb |= (uint32_t)std::clamp((int)std::lround(acc[ch]), 0, 255) << (8 * ch);
            put(x, y, LiveF::pack(rgb), cov);
        }
}

}

struct FrameWalks {
    Walk prev, next;
};

struct HeldGroup {
    GroupCopy copy;
    FramePlane level;
    uint32_t serial = 0;
    Rect owed;
    bool ok = true;
    FrameScratch::ScrimKey comp_key, comp_seen;
    const void* comp_store = nullptr;
    FramePlane comp;
    uint32_t comp_serial = 0;
    Rect comp_owed;
    bool comp_valid = false;
    uint32_t frames = 0;
};

struct HeldPlate {
    Frame f;
    GroupTuple tuples[Frame::kOps];
    std::vector<Pix> px[2];
    FrameScratch sc;
    uint32_t next = 0, shown = 0;
    int front = -1;
    bool half = false, ok = true, back_ok = true;
};

FrameScratch::FrameScratch() = default;
FrameScratch::~FrameScratch()
{
    for (CopySlot& s : copy_slots)
        if (s.secret)
            copy_wipe(s);
    for (CopySlot& s : fade_slots)
        if (s.secret)
            copy_wipe(s);
}

int frame_group_end(const Frame& f, int i, int i1)
{
    int depth = 1, e = i + 1;
    for (; e < i1 && depth > 0; e++)
        depth += f.ops[e].kind == OpKind::Group ? 1 : f.ops[e].kind == OpKind::End ? -1 : 0;
    return depth > 0 ? i1 : e - 1;
}

namespace {

bool in_place(const Op& o, int level) { return (o.xf.plain() && o.a >= 256 && !o.frozen) || level >= kFrameDepth; }

Rect range_bounds(const Frame& f, int i0, int i1, int level)
{
    Rect b;
    for (int i = i0; i < i1; i++) {
        const Op& o = f.ops[i];
        if (o.kind == OpKind::End)
            continue;
        if (o.kind == OpKind::Group) {
            int end = frame_group_end(f, i, i1);
            Rect inner = in_place(o, level) ? range_bounds(f, i + 1, end, level)
                         : o.src.empty()    ? range_bounds(f, i + 1, end, level + 1)
                                            : o.src;
            b = b.unite(sampled(o, inner).intersect(o.clip));
            i = end;
            continue;
        }
        b = b.unite(geom(o));
    }
    return b;
}

Rect preimage(const Op& q, Rect r)
{
    const Rect cap{-2 * kMaxDim, -2 * kMaxDim, 3 * kMaxDim, 3 * kMaxDim};
    if (r.empty())
        return {};
    double m[9];
    q.xf.inverse(m);
    double x0 = 1e18, y0 = 1e18, x1 = -1e18, y1 = -1e18;
    for (int px : {r.x0, r.x1})
        for (int py : {r.y0, r.y1}) {
            double w = m[6] * px + m[7] * py + m[8];
            if (!(w > 0))
                return cap;
            double u = (m[0] * px + m[1] * py + m[2]) / w, v = (m[3] * px + m[4] * py + m[5]) / w;
            x0 = std::min(x0, u);
            y0 = std::min(y0, v);
            x1 = std::max(x1, u);
            y1 = std::max(y1, v);
        }
    auto clamp = [](double v) { return std::clamp(v, -1e6, 1e6); };
    Rect b{(int)std::floor(clamp(x0)), (int)std::floor(clamp(y0)), (int)std::ceil(clamp(x1)),
           (int)std::ceil(clamp(y1))};
    return b.grow(2).intersect(cap);
}

const WarpRow* rows_of(FrameScratch& sc, const Xform& xf, int x0, int x1)
{
    int tx = xf.x >> kFxBits;
    auto k = std::find_if(std::begin(sc.rows), std::end(sc.rows), [&](const FrameScratch::KeptRows& e) {
        return e.rows.size() == (size_t)kPortraitW && e.angle == xf.angle && e.hinge == xf.hinge && e.d == xf.d &&
               e.cam == xf.camera() && e.tx == tx && e.z == xf.z;
    });
    if (k == std::end(sc.rows)) {
        k--;
        k->rows.assign(kPortraitW, WarpRow{});
        k->angle = xf.angle;
        k->hinge = xf.hinge;
        k->d = xf.d;
        k->cam = xf.camera();
        k->tx = tx;
        k->z = xf.z;
        k->x0 = k->x1 = 0;
    }
    if (x0 < x1 && (x0 < k->x0 || x1 > k->x1)) {
        prof::Scope ps(prof::RowBuild);
        if (k->x0 >= k->x1)
            k->x0 = k->x1 = x0;
        int a = std::min(k->x0, x0), b = std::max(k->x1, x1);
        if (a < k->x0)
            turnstile_span(xf.angle, xf.hinge, xf.d, k->rows.data(), xf.camera(), tx, xf.z, a, k->x0);
        if (k->x1 < b)
            turnstile_span(xf.angle, xf.hinge, xf.d, k->rows.data(), xf.camera(), tx, xf.z, k->x1, b);
        k->x0 = a;
        k->x1 = b;
        sc.row_builds++;
    }
    std::rotate(std::begin(sc.rows), k, k + 1);
    return sc.rows[0].rows.data();
}

bool turn_held(const FrameScratch::KeptTurn& k, const Xform& xf, int w, int h)
{
    return k.cols.size() == (size_t)w && k.w == w && k.h == h && k.xf == xf;
}

void turn_build(FrameScratch& sc, FrameScratch::KeptTurn& k, int x0, int x1)
{
    prof::Scope ps(prof::TurnBuild);
    if (k.x0 >= k.x1)
        k.x0 = k.x1 = x0;
    int a = std::min(k.x0, x0), b = std::max(k.x1, x1), ty = k.xf.y >> kFxBits;
    if (a < k.x0)
        turn_cols(rows_of(sc, k.xf, a, k.x0), k.w, k.h, k.xf.eye, ty, k.cols.data(), a, k.x0);
    if (k.x1 < b)
        turn_cols(rows_of(sc, k.xf, k.x1, b), k.w, k.h, k.xf.eye, ty, k.cols.data(), k.x1, b);
    k.x0 = a;
    k.x1 = b;
    sc.turn_builds++;
}

void turn_reach(const Xform& xf, Rect part, Rect clip, int& x0, int& x1)
{
    if (part.empty())
        return;
    prof::Scope ps(prof::TurnReach);
    Rect b = xform_bounds(xf, part.grow(1)).grow(2);
    int a = std::max(b.x0, clip.x0), e = std::min(b.x1, clip.x1);
    if (a < e) {
        x0 = std::min(x0, a);
        x1 = std::max(x1, e);
    }
}

const TurnCol* turn_of(FrameScratch& sc, const Xform& xf, int w, int h, int x0, int x1)
{
    x0 = std::max(x0, 0);
    x1 = std::min(x1, w);
    auto k = std::find_if(std::begin(sc.turns), std::end(sc.turns),
                          [&](const FrameScratch::KeptTurn& e) { return turn_held(e, xf, w, h); });
    if (k == std::end(sc.turns)) {
        k--;
        k->cols.assign((size_t)w, TurnCol{});
        k->xf = xf;
        k->w = w;
        k->h = h;
        k->x0 = k->x1 = 0;
    }
    if (x0 < x1 && (x0 < k->x0 || x1 > k->x1))
        turn_build(sc, *k, x0, x1);
    std::rotate(std::begin(sc.turns), k, k + 1);
    if (sc.work.size() < (size_t)w)
        sc.work.resize((size_t)w);
    return sc.turns[0].cols.data();
}

bool maps_held(const FrameScratch& sc, fx scale, fx tx, fx ty, int w, int h, bool second)
{
    const std::vector<int>&mx = second ? sc.map2_x : sc.map_x, &my = second ? sc.map2_y : sc.map_y;
    return mx.size() == (size_t)w && my.size() == (size_t)h && (second ? sc.map2_scale : sc.map_scale) == scale &&
           (second ? sc.map2_x0 : sc.map_x0) == tx && (second ? sc.map2_y0 : sc.map_y0) == ty;
}

void maps_of(FrameScratch& sc, fx scale, fx tx, fx ty, int w, int h, bool second = false)
{
    if (maps_held(sc, scale, tx, ty, w, h, second))
        return;
    std::vector<int>&mx = second ? sc.map2_x : sc.map_x, &my = second ? sc.map2_y : sc.map_y;
    mx.resize((size_t)w);
    my.resize((size_t)h);
    scale_taps(mx.data(), w, tx, scale);
    scale_taps(my.data(), h, ty, scale);
    (second ? sc.map2_scale : sc.map_scale) = scale;
    (second ? sc.map2_x0 : sc.map_x0) = tx;
    (second ? sc.map2_y0 : sc.map_y0) = ty;
    sc.map_builds++;
}

bool hom_quad(const Op& q, const LayerRef& l, Tgt& t, Rect c)
{
    bool tinted = l.fmt == LayerFmt::Cover, opaque = opaque_fmt(l.fmt);
    if (!tinted && !(opaque && q.a >= 256))
        return false;
    double fw[9], h[9];
    q.xf.forward(fw);
    const double at[9] = {1, 0, (double)l.ox, 0, 1, (double)l.oy, 0, 0, 1};
    mat3_mul(fw, at, h);
    Rect s = q.src.intersect(Rect{l.ox, l.oy, l.ox + l.s.w, l.oy + l.s.h});
    Rect p{s.x0 - l.ox, s.y0 - l.oy, s.x1 - l.ox, s.y1 - l.oy};
    bool near = q.sample == Sample::Nearest;
    if (s.empty() || c.empty())
        return true;
    if (tinted)
        coverage_homography(l.s, l.mask, t.s, p, c, h, q.rgb, q.a, near, true);
    else
        image_homography(l.s, p, t.s, c, h, near);
    return true;
}

bool affine_h(const Op& q, const LayerRef& l, double* h)
{
    double fw[9];
    q.xf.forward(fw);
    const double at[9] = {1, 0, (double)l.ox, 0, 1, (double)l.oy, 0, 0, 1};
    mat3_mul(fw, at, h);
    return h[6] == 0 && h[7] == 0 && h[8] == 1;
}

bool affine_ground(const Op& q, const LayerRef& l)
{
    return q.kind == OpKind::Quad && q.xf.hom && q.blend == Blend::Copy && opaque_fmt(l.fmt);
}

bool ground_h(const Op& q, const LayerRef& l, double* h)
{
    return affine_h(q, l, h) && (q.sample == Sample::Nearest || l.blurred || affine_smooth(h, q.area));
}

CoverRows& off_rows(FrameScratch& sc, bool keep)
{
    if (!sc.mv_off) {
        sc.mv_off = std::make_unique<CoverRows>();
        sc.mv_off->out_only = true;
    }
    sc.mv_used = true;
    sc.mv_off->keep = keep;
    return *sc.mv_off;
}

bool mix_hom(const Op& q, const LayerRef& l)
{
    return q.kind == OpKind::Quad && q.xf.hom && l.fmt == LayerFmt::Opaque && l.second && !l.mask &&
           !q.part && q.blend != Blend::Copy;
}

bool affine_quad(const Op& q, const LayerRef& l, Tgt& t, Rect c, FrameScratch& sc)
{
    double h[9];
    if (!affine_ground(q, l) || !ground_h(q, l, h))
        return false;
    Rect s = q.src.intersect(Rect{l.ox, l.oy, l.ox + l.s.w, l.oy + l.s.h});
    if (s.empty() || c.empty())
        return true;
    Rect p{s.x0 - l.ox, s.y0 - l.oy, s.x1 - l.ox, s.y1 - l.oy};
    if (q.sample == Sample::Nearest) {
        copy_affine_toward(l.s, p, t.s, c, h, q.rgb, q.a, tone_of(q, sc));
        return true;
    }
    prof::Scope ps(prof::BlendScaled);
    CoverRows& rows = off_rows(sc, sc.mv_keep && q.part);
    cover_rows_begin(rows, t.s, c);
    cover_rows_affine(rows, l.s, p, c, h, q.rgb, q.a, tone_of(q, sc), true, l.gen, q.area, l.blurred);
    cover_rows_run(rows);
    return true;
}

bool hom_mix(const Op& q, const LayerRef& l, Tgt& t, Rect c, FrameScratch& sc)
{
    double h[9];
    if (!mix_hom(q, l) || !affine_h(q, l, h))
        return false;
    Rect s = q.src.intersect(Rect{l.ox, l.oy, l.ox + l.s.w, l.oy + l.s.h});
    if (!s.empty() && !c.empty())
        mix_homography(off_rows(sc, false), l.s, Rect{s.x0 - l.ox, s.y0 - l.oy, s.x1 - l.ox, s.y1 - l.oy}, t.s, c, h,
                       q.a, q.sample == Sample::Nearest, tone_of(q, sc), q.area,
                       l.blurred && q.sample == Sample::Linear);
    return true;
}

struct Band {
    const Pix* under = nullptr;
    const uint8_t* fill = nullptr;
};

MapsForms maps_forms(FrameScratch& sc, const LayerRef& l, uint32_t ground)
{
    MapsForms fm;
    fm.groups = groups_of(sc, l);
    fm.tally = &sc.maps;
    fm.base = ground;
    fm.repeat = sc.repeat;
    fm.faint = sc.faint;
    fm.based = true;
    return fm;
}

bool ground_keyed(const LayerRef& l, uint32_t ground) { return LiveF::pack(l.key) == LiveF::pack(ground); }

bool ground_trims(const LayerRef& l, uint32_t ground) { return !l.mask && !l.secret && ground_keyed(l, ground); }

constexpr Rect kNoRim{-1, -1, -1, -1};

bool covered(FrameScratch& sc, const LayerRef& l, Rect s)
{
    if (!l.mask || s.empty())
        return !s.empty();
    for (const FrameScratch::Whole& w : sc.wholes)
        if (l.gen && w.px == l.s.px && w.mask == l.mask && w.gen == l.gen && same_rect(w.box, s))
            return true;
    for (int y = s.y0; y < s.y1; y++) {
        const uint8_t* m = l.mask + l.s.index(s.x0 - l.ox, y - l.oy);
        if (*m != 255 || memcmp(m, m + 1, (size_t)(s.x1 - s.x0 - 1)) != 0)
            return false;
    }
    sc.wholes[sc.whole_at++ % FrameScratch::kWholes] = {l.s.px, l.mask, l.gen, s};
    return true;
}

const InkRec* smooth_tile(FrameScratch& sc, const Op& q, const LayerRef& l, Rect s)
{
    if (!q.smooth || !l.tiles || l.fmt != LayerFmt::Masked)
        return nullptr;
    for (const InkRec& r : l.tiles->v)
        if (r.role == InkRole::Tile && same_rect(r.box.intersect(s), s))
            return covered(sc, l, s) ? &r : nullptr;
    return nullptr;
}

const ColSpan* tile_spans(const LayerRef& l, Rect s, Rect c, const TurnCol* cols, int w, FrameScratch& sc)
{
    bool any = false;
    for (const InkRec& r : l.tiles->v) {
        Rect in = r.box.intersect(s);
        if (r.role != InkRole::Tile || !covered(sc, l, in))
            continue;
        for (int x = c.x0; x < c.x1; x++) {
            TurnCol k;
            if (!cols[x].step || !part_run(cols[x], in, l.ox, c, k))
                continue;
            if (!any)
                sc.skip.assign((size_t)w, ColSpan{});
            any = true;
            ColSpan& o = sc.skip[(size_t)x];
            if (k.n > o.y1 - o.y0)
                o = {k.y0, (int16_t)(k.y0 + k.n)};
        }
    }
    return any ? sc.skip.data() : nullptr;
}

bool part_quad(const Op& q, const LayerRef& l, Tgt& t, Rect c, FrameScratch& sc, const Band* band,
               const ColSpan* skip, uint32_t ground, bool bare)
{
    const Xform& xf = q.xf;
    if (xf.swivel)
        return false;
    bool copy = q.copy && l.fmt == LayerFmt::Masked, masked = l.fmt == LayerFmt::Masked && l.mask && !copy,
         solid = l.fmt == LayerFmt::Solid, known = copy && q.known;
    if (!masked && !copy && !opaque_fmt(l.fmt))
        return false;
    if (toned(q) &&
        (masked || copy || solid || xf.angle != 0 || (q.sample != Sample::Nearest && q.blend != Blend::Copy)))
        return false;
    Rect s = q.src.intersect(Rect{l.ox, l.oy, l.ox + l.s.w, l.oy + l.s.h});
    if (q.sample != Sample::Nearest) {
        if (xf.angle != 0 || xf.scale <= 0 || solid)
            return false;
        if (q.blend == Blend::Copy) {
            if (masked || copy || band || skip)
                return false;
            prof::Scope ps(prof::BlendScaled);
            CoverRows& rows = off_rows(sc, sc.mv_keep);
            cover_rows_begin(rows, t.s, c);
            cover_rows_copy(rows, l.s, Rect{s.x0 - l.ox, s.y0 - l.oy, s.x1 - l.ox, s.y1 - l.oy}, c, xf.scale,
                            xf.x + xf.scale * l.ox, xf.y + xf.scale * l.oy, q.rgb, q.a, tone_of(q, sc), true,
                            l.gen, q.area);
            cover_rows_run(rows);
            return true;
        }
        if (!sc.lin)
            sc.lin = std::make_unique<LinearScratch>();
        Rect in{s.x0 - l.ox, s.y0 - l.oy, s.x1 - l.ox, s.y1 - l.oy};
        const uint8_t* mask = masked ? l.mask : nullptr;
        const FrameInk* ink = mask || l.keyed ? table_of(sc, l) : nullptr;
        if (ink && !ink->matches(l.s, mask, l.key, l.gen))
            ink = nullptr;
        for (int j = std::max(in.y0, 0); ink && j < std::min(in.y1, ink->h); j++)
            sc.table_rows += ink->first[(size_t)j] >= 0;
        blend_scaled_linear(l.s, mask, in, t.s, c, xf.scale, xf.x + xf.scale * l.ox, xf.y + xf.scale * l.oy, l.key,
                            l.keyed, q.a, *sc.lin, ink, band ? band->under : nullptr, band ? band->fill : nullptr);
        return true;
    }
    if (xf.angle != 0) {
        bool px_whole = (xf.x & (kOne - 1)) == 0 && (xf.y & (kOne - 1)) == 0;
        if (xf.d <= 0 || !xf.front() || xf.scale != kOne || !px_whole || t.s.w != kPortraitW || t.s.h != kPortraitH ||
            solid)
            return false;
        int x0 = t.s.w, x1 = 0;
        turn_reach(xf, s, c, x0, x1);
        const TurnCol* cols = turn_of(sc, xf, t.s.w, t.s.h, x0, x1);
        const InkRec* tile = skip ? nullptr : smooth_tile(sc, q, l, s);
        const TurnView view{xf.angle, xf.hinge, xf.d, xf.camera(), xf.x >> kFxBits, xf.z};
        if (tile || (q.soft && masked && !skip)) {
            turn_smooth(l.s, l.ox, l.oy, tile ? nullptr : l.mask, l.key, s, t.s, c, cols, view,
                        tile ? tile->box : kNoRim, tile && (bare || known) ? &ground : nullptr, q.a, sc.taps,
                        sc.prefetch);
            return true;
        }
        const bool inner = q.smooth && q.rims && l.tiles && (masked || l.fmt == LayerFmt::Opaque) && q.a >= 256;
        const ColSpan* cut = skip || !inner ? skip : tile_spans(l, s, c, cols, t.s.w, sc);
        WarpTally n;
        PartRuns runs;
        runs.tally = &n;
        runs.zeros = sc.zeros;
        runs.prefetch = sc.prefetch;
        runs.zero_pairs = sc.zero_pairs;
        runs.under = bare || known ? &ground : nullptr;
        bool trims = known ? ground_keyed(l, ground) : bare && ground_trims(l, ground);
        const InkCols* ink = masked && !l.landed ? ink_cols_of(sc, l, s.y0 - l.oy, s.y1 - l.oy)
                             : masked || trims   ? ink_cols_of(sc, l)
                                                 : nullptr;
        const InkCols::Band* b = ink ? ink->band(s.y0 - l.oy, s.y1 - l.oy, s.x0 - l.ox, s.x1 - l.ox) : nullptr;
        bool owed = b && b->owed;
        if (owed)
            b = nullptr;
        (masked ? runs.ink : runs.keys) = b ? b->ink.data() : nullptr;
        if (b && !b->nspan.empty()) {
            runs.spans = b->spans.data();
            runs.nspan = b->nspan.data();
        }
        if (cut) {
            if (sc.rest.size() < (size_t)t.s.w)
                sc.rest.resize((size_t)t.s.w);
            runs.skip = cut;
            runs.skip_over = cut != skip;
            runs.rest = sc.rest.data();
        } else if (b && sc.split && !b->solid.empty()) {
            if (sc.solid.size() < (size_t)t.s.w)
                sc.solid.resize((size_t)t.s.w);
            runs.solid = b->solid.data();
            runs.sol = sc.solid.data();
        }
        if (b && !skip && sc.runs && !b->nrun.empty() && sc.leave_idx.size() >= (size_t)t.s.w) {
            runs.runs = b->runs.data();
            runs.nrun = b->nrun.data();
            runs.full = b->full.data();
            runs.walk = sc.leave_walk.data();
            runs.cur = sc.leave_cur.data();
            runs.idx = sc.leave_idx.data();
        }
        if (sc.hoist) {
            if (sc.part_base.size() < (size_t)t.s.w)
                sc.part_base.resize((size_t)t.s.w);
            runs.base = sc.part_base.data();
            runs.tab = &sc.part_rows;
        }
        warp_part(l.s, l.ox, l.oy, masked ? l.mask : nullptr, l.key, s, t.s, c, cols, q.a, sc.work.data(), &runs);
        for (size_t i = 0; inner && i < l.tiles->v.size(); i++) {
            const InkRec& r = l.tiles->v[i];
            Rect in = r.box.intersect(s);
            if (r.role == InkRole::Tile && covered(sc, l, in))
                turn_smooth(l.s, l.ox, l.oy, nullptr, l.key, in, t.s, c, cols, view, kNoRim, nullptr, 256, sc.taps,
                            sc.prefetch);
        }
        for (size_t i = 0; q.rims && l.tiles && i < l.tiles->v.size(); i++) {
            const InkRec& r = l.tiles->v[i];
            if (r.role != InkRole::Tile || r.box.intersect(s).empty())
                continue;
            auto at = [&](int x) {
                return turn_at(xf.angle, xf.hinge, xf.d, xf.camera(), xf.x >> kFxBits, xf.z, x - 0.5) + 0.5;
            };
            TurnRim rim{r.box, at(r.box.x0), at(r.box.x1)};
            turn_rim(l.s, l.ox, l.oy, masked ? l.mask : nullptr, s, t.s, c, cols, rim, ground, q.a);
        }
        WarpTally& w = sc.warps;
        if (masked && (!l.gen || l.strip)) {
            w.strip += n.mask;
            w.szero += n.inside;
            w.solid += n.solid;
        } else {
            w.copy += n.copy;
            w.mask += n.mask;
            w.zero += n.zero;
            w.inside += n.inside;
            w.solid += n.solid;
            w.bounds += n.bounds;
            w.zpairs += n.zpairs;
            if (owed)
                w.owed += n.mask + n.copy;
        }
        return true;
    }
    if (xf.scale <= 0)
        return false;
    Rect p{s.x0 - l.ox, s.y0 - l.oy, s.x1 - l.ox, s.y1 - l.oy};
    fx tx = xf.x + xf.scale * l.ox, ty = xf.y + xf.scale * l.oy;
    if (!masked && q.blend == Blend::Copy) {
        copy_scaled_toward(l.s, p, t.s, c, xf.scale, tx, ty, q.rgb, q.a, tone_of(q, sc));
        return true;
    }
    if (toned(q))
        return false;
    if (!masked)
        return false;
    maps_of(sc, xf.scale, tx, ty, t.s.w, t.s.h);
    MapsForms fm = maps_forms(sc, l, ground);
    blend_scaled_maps(l.s, l.mask, p, t.s, c, sc.map_x.data(), sc.map_y.data(), l.key, q.a, true, &fm);
    return true;
}

bool pane_still(const Op& o, const LayerRef& l)
{
    const Xform& xf = o.xf;
    return o.kind == OpKind::Quad && !l.keyed && l.fmt == LayerFmt::Opaque && !o.part && !xf.hom && !xf.swivel &&
           xf.angle == 0 && xf.scale == kOne && (xf.x & (kOne - 1)) == 0 && o.sample == Sample::Nearest;
}

bool pane_op(const Op& o, const LayerRef& l) { return pane_still(o, l) && o.xf.y + fx_int(l.oy) == 0; }

bool pane_rows(const Op& q, const LayerRef& l, Tgt& t, Rect c, Rect s, FrameScratch& sc)
{
    bool shifted = !pane_op(q, l);
    if (shifted && (l.oy == 0 || !pane_still(q, l) || q.a < 256 || (q.xf.y & (kOne - 1)) != 0))
        return false;
    int x = q.xf.x >> kFxBits, dy = q.xf.y >> kFxBits;
    Surface ls = l.s;
    ls.y0 += dy + l.oy;
    Rect b = Rect{s.x0 + x, s.y0 + dy, s.x1 + x, s.y1 + dy}.intersect(c);
    bool rows = !l.painted && sc.row_k_px == t.s.px && sc.row_k.size() == (size_t)t.s.h &&
                sc.row_g.size() == (size_t)t.s.h;
    for (int y = b.y0; y < b.y1;) {
        bool g = rows && sc.row_k[(size_t)y] == 1;
        int e = y + 1;
        while (e < b.y1 && (rows && sc.row_k[(size_t)e] == 1) == g)
            e++;
        sc.pane_g += g ? (uint32_t)(e - y) : 0;
        blend_band(ls, t.s, Rect{b.x0, y, b.x1, e}, x + l.ox, q.a, g ? sc.row_g.data() : nullptr,
                   g && !shifted ? l.ext : nullptr);
        y = e;
    }
    return true;
}

MipLayer mip_up(const MipLayer& l, const Op& q, int level, Projection& pr)
{
    pr = q.xf.projection();
    if (!level)
        return l;
    int eye = q.xf.eye & ~1;
    MipLayer up = l;
    pr.y = (fx)((uint32_t)pr.y + (uint32_t)((int64_t)pr.scale * eye));
    up.l0.r = Rect{up.l0.r.x0, up.l0.r.y0 - eye, up.l0.r.x1, up.l0.r.y1 - eye};
    up.l0.src = Rect{up.l0.src.x0, up.l0.src.y0 - eye, up.l0.src.x1, up.l0.src.y1 - eye};
    return mip_lift(up, eye >> 1);
}

#ifndef FD_RESCUE
bool up_quad(const Op& q, const LayerRef& l)
{
    const Xform& xf = q.xf;
    return l.fmt == LayerFmt::Mip && l.mip && (xf.eye || l.mip->l1b.v || l.mip->l1b.m) && xf.angle == 0 && !xf.hom &&
           !xf.swivel && xf.d > 0 && !xf.z;
}

void up_draw(const Op& q, const MipLayer& l, Tgt& t, Rect c, FrameScratch& sc)
{
    prof::Scope ps(prof::FrameMip);
    if (!sc.mip)
        sc.mip = std::make_unique<MipScratch>();
    Projection pr;
    MipLayer up = mip_up(l, q, q.level, pr);
    int a = mip_alpha<LiveF>(std::min(q.a, 256));
    MipForm form = q.sample == Sample::Nearest ? MipForm::Nearest : MipForm::Bilinear;
    MipPartsT<MipT<LiveF>> p = mip_parts(up, pr, form, q.level, t.s.rect());
    for (int i = 0; i < p.n; i++)
        mip_menu(p.l[i], t.s, pr, a, form, q.level, *sc.mip, kScreen, p.n > 1 ? c.intersect(p.r[i]) : c, t.m);
}
#endif

bool mix_quad(const Op& q, const LayerRef& l)
{
    return q.kind == OpKind::Quad && l.fmt == LayerFmt::Opaque && l.second && !l.mask && !q.xf.hom &&
           q.xf.angle == 0 && !q.xf.swivel && q.xf.scale > 0 && !q.part && q.blend != Blend::Copy;
}

bool page_mix(const Op& q, const LayerRef& l)
{
    return std::is_same_v<LiveF, X888> && pane_op(q, l) && q.a < 256 && q.blend == Blend::Over && !l.mask && !toned(q);
}

bool level_twin(const Op& a, const Op& b, const FrameSources& src)
{
    LayerRef l;
    return kRowBlend<LiveF> && a.a >= 256 && b.kind == OpKind::Quad && b.a > 0 && b.a < 256 &&
           b.sample == Sample::Linear && b.xf.scale == a.xf.scale && b.xf.x == a.xf.x && b.xf.y == a.xf.y &&
           same_rect(a.src, b.src) && same_rect(a.clip, b.clip) && !toned(a) && !toned(b) && src.layer(b.layer, l) &&
           l.blurred && (!l.crisp || std::is_same_v<LiveF, R565>) && mix_quad(b, l);
}

template <class S, class Fn> void rect_rows(const S& s, Rect r, Fn fn);

bool swivel_quad(const Op& q, const LayerRef& l, Tgt& t, Rect c)
{
    const Xform& xf = q.xf;
    bool px_whole = (xf.x & (kOne - 1)) == 0 && (xf.y & (kOne - 1)) == 0,
         masked = l.fmt == LayerFmt::Masked && l.mask;
    if (q.sample != Sample::Nearest || toned(q) || xf.d <= 0 || !xf.front() || xf.scale != kOne || !px_whole ||
        (!masked && l.fmt != LayerFmt::Opaque))
        return false;
    swivel_part(l.s, l.ox, l.oy, masked ? l.mask : nullptr, l.key, q.src, t.s, c, xf.angle, xf.hinge, xf.d,
                xf.camera(), xf.x >> kFxBits, (xf.y >> kFxBits) + xf.rows_y(), q.a);
    return true;
}

bool flat_xf(const Xform& xf) { return xf.angle == 0 && !xf.swivel && !xf.hom; }

struct MipDrawn {
    MipLayer ink;
    Projection pr, sp;
    Rect r;
    int a = 0;
    MipForm form = MipForm::Bilinear;
    bool keeps = false;
};

bool mip_drawn(const Op& q, const LayerRef& l, Rect target, MipDrawn& m)
{
    m.ink = *l.mip;
    m.ink.l0.src = m.ink.l0.src.intersect(q.src);
    if (m.ink.l0.src.empty())
        return false;
    m.pr = m.sp = q.xf.projection();
    m.a = mip_alpha<LiveF>(std::min(q.a, 256));
    m.form = q.sample == Sample::Nearest ? MipForm::Nearest : MipForm::Bilinear;
    m.r = projected_bounds(m.ink.l0.src, m.pr).intersect(target);
    m.sp.x -= fx_int(m.r.x0);
    bool near = m.form == MipForm::Nearest;
    m.keeps = l.copy && l.gen && m.a > 0 && m.pr.scale >= kMipMinScale && !m.r.empty() &&
              mip_keep_mask<LiveF>(m.sp, near) == mip_keep_mask<LiveF>(m.pr, near);
    return true;
}

FrameScratch::CopyKey mip_key(const Op& q, const LayerRef& l, Pix g)
{
    return {q.layer, q.id, q.version, l.gen, 0, q.a, 0, 0, q.src, l.mip, l.key, q.xf, q.level, q.sample, q.blend,
            (uint32_t)g};
}

void mip_slot_open(FrameScratch::CopySlot& s, const FrameScratch::CopyKey& k, Rect r, uint32_t frame)
{
    s.used = frame;
    s.key = k;
    s.whole = r;
    s.rows = 0;
    s.ok = false;
}

void mip_slot_rows(FrameScratch::CopySlot& s, const MipDrawn& m, int level, Pix g, MipScratch& ms, int rows)
{
    int rw = m.r.x1 - m.r.x0, rh = m.r.y1 - m.r.y0;
    if (s.ok || !s.rows || !same_rect(s.whole, m.r)) {
        s.whole = m.r;
        s.rows = 0;
        s.m.clear();
        s.under.clear();
        s.px.assign((size_t)rw * (size_t)rh, g);
    }
    int y0 = m.r.y0 + s.rows, y1 = std::min(m.r.y1, y0 + rows);
    Surface ss{s.px.data(), rw, rw, rh, 0, m.r.y0};
    mip_menu(m.ink, ss, m.sp, m.a, m.form, level, ms, shift(kScreen, fx_int(-m.r.x0), 0), Rect{0, y0, rw, y1});
    s.rows = y1 - m.r.y0;
    s.ok = y1 == m.r.y1;
}

bool run_quad(const Frame& f, bool first, const Op& q, const LayerRef& l, Tgt& t, Rect clip, FrameScratch& sc,
              const Band* band = nullptr, const ColSpan* skip = nullptr, bool bare = false)
{
    if (t.m && (l.fmt != LayerFmt::Mip || q.xf.hom || q.part))
        return false;
    const Xform& xf = q.xf;
    Rect c = clip.intersect(t.clip).intersect(t.s.rect());
    if (xf.hom
#ifdef FD_RESCUE
        && cut_path(q)
#endif
    )
        return affine_quad(q, l, t, c, sc) || hom_mix(q, l, t, c, sc) || (!toned(q) && hom_quad(q, l, t, c));
    if (xf.swivel
#ifdef FD_RESCUE
        && cut_path(q)
#endif
        && swivel_quad(q, l, t, c))
        return true;
    if (q.part && (l.keyed || l.fmt == LayerFmt::Opaque)
#ifdef FD_RESCUE
        && cut_path(q)
#endif
        && part_quad(q, l, t, c, sc, band, skip, f.ground, bare))
        return true;
    if (toned(q) && !mix_quad(q, l))
        return false;
    if (l.fmt == LayerFmt::Cover && xf.angle == 0 && !xf.swivel && xf.scale > 0) {
        Rect s = q.src.intersect(Rect{l.ox, l.oy, l.ox + l.s.w, l.oy + l.s.h});
        Rect p{s.x0 - l.ox, s.y0 - l.oy, s.x1 - l.ox, s.y1 - l.oy};
        fx tx = xf.x + xf.scale * l.ox, ty = xf.y + xf.scale * l.oy;
        if (q.sample == Sample::Nearest
#ifdef FD_RESCUE
            || !cut_path(q)
#endif
        )
            coverage_rect(l.s, l.mask, p, t.s, c, xf.scale, tx, ty, q.rgb, q.a, !q.rest, l.dither);
        else
            coverage_smooth_rect(off_rows(sc, false), l.s, l.mask, p, t.s, c.intersect(geom(q)), xf.scale, tx, ty,
                                 q.rgb, q.a, !q.rest, l.dither);
        return true;
    }
    if (mix_quad(q, l)
#ifdef FD_RESCUE
        && cut_path(q)
#endif
    ) {
        Rect s = q.src.intersect(Rect{l.ox, l.oy, l.ox + l.s.w, l.oy + l.s.h});
        mix_scaled_rect(off_rows(sc, false), l.s, Rect{s.x0 - l.ox, s.y0 - l.oy, s.x1 - l.ox, s.y1 - l.oy}, t.s, c,
                        xf.scale, xf.x + xf.scale * l.ox, xf.y + xf.scale * l.oy, q.a, q.sample == Sample::Linear,
                        tone_of(q, sc), q.area);
        return true;
    }
#ifndef FD_RESCUE
    if (up_quad(q, l)) {
        up_draw(q, *l.mip, t, c, sc);
        return true;
    }
#endif
    if (l.fmt == LayerFmt::Mip
#ifdef FD_RESCUE
        && cut_path(q)
#endif
    ) {
        if (!l.mip || xf.swivel || xf.eye || xf.d <= 0 || (xf.angle != 0 && xf.camera() != xf.hinge) || xf.z)
            return false;
        MipDrawn m;
        if (!mip_drawn(q, l, t.s.rect(), m))
            return true;
        if (!sc.mip)
            sc.mip = std::make_unique<MipScratch>();
        prof::Scope ps(prof::FrameMip);
        Rect r = m.r, d = r.intersect(c);
        if (sc.mip_keep && sc.copies && m.keeps && !t.m && !d.empty()) {
            Pix g = LiveF::pack(f.ground);
            FrameScratch::CopyKey k = mip_key(q, l, g);
            FrameScratch::CopySlot* cs = nullptr;
            for (FrameScratch::CopySlot& s : sc.copy_slots)
                if (s.key.layer == q.layer && s.key.op == q.id)
                    cs = &s;
            if (!cs || !(cs->key == k)) {
                mip_slot_open(sc.copy_slot(q.layer, q.id), k, r, sc.frames);
            } else {
                bool ground = true;
                rect_rows(t.s, d, [&](Pix* p, int w) {
                    ground = ground && std::all_of(p, p + w, [g](Pix v) { return v == g; });
                });
                if (ground) {
                    bool hit = cs->ok && same_rect(cs->whole.intersect(d), d);
                    if (hit) {
                        cs->hits++;
                        sc.mip_hits++;
                    } else {
                        (cs->ok ? sc.mip_redraws : sc.mip_builds)++;
                        (cs->ok ? cs->redraws : cs->builds)++;
                        sc.mip_inplace++;
                        mip_slot_rows(*cs, m, q.level, g, *sc.mip, r.y1 - r.y0);
                    }
                    cs->used = sc.frames;
                    Rect kr = cs->whole;
                    size_t kw = (size_t)(kr.x1 - kr.x0), at = (size_t)(d.y0 - kr.y0) * kw + (size_t)(d.x0 - kr.x0);
                    rect_rows(t.s, d, [&](Pix* p, int w) {
                        std::copy_n(cs->px.begin() + (std::ptrdiff_t)at, w, p);
                        at += kw;
                    });
                    return true;
                }
            }
        }
        sc.mip_inplace++;
        if (m.ink.l0.v)
            mip_menu(m.ink, t.s, m.pr, m.a, m.form, q.level, *sc.mip, kScreen, c, t.m);
        else
            mip_tint(m.ink, t.s, m.pr, std::min(q.a, 256), m.form, q.level, *sc.mip, c, t.m);
        return true;
    }
    if (l.fmt == LayerFmt::Masked && l.mask && xf.angle == 0 && xf.scale > 0 && q.sample == Sample::Nearest
#ifdef FD_RESCUE
        && cut_path(q)
#endif
    ) {
        Rect s = q.src.intersect(Rect{l.ox, l.oy, l.ox + l.s.w, l.oy + l.s.h});
        MapsForms fm = maps_forms(sc, l, f.ground);
        blend_scaled_rect(l.s, l.mask, Rect{s.x0 - l.ox, s.y0 - l.oy, s.x1 - l.ox, s.y1 - l.oy}, t.s, c, xf.scale,
                          xf.x + xf.scale * l.ox, xf.y + xf.scale * l.oy, l.key, q.a, true, true, &fm);
        return true;
    }
    if (l.fmt == LayerFmt::Masked && l.mask && flat_xf(xf) && xf.scale > 0
#ifdef FD_RESCUE
        && cut_path(q)
#endif
    ) {
        if (!sc.lin)
            sc.lin = std::make_unique<LinearScratch>();
        Rect s = q.src.intersect(Rect{l.ox, l.oy, l.ox + l.s.w, l.oy + l.s.h});
        const FrameInk* ink = table_of(sc, l);
        blend_scaled_linear(l.s, l.mask, Rect{s.x0 - l.ox, s.y0 - l.oy, s.x1 - l.ox, s.y1 - l.oy}, t.s, c, xf.scale,
                            xf.x + xf.scale * l.ox, xf.y + xf.scale * l.oy, l.key, l.keyed, q.a, *sc.lin, ink);
        return true;
    }
    bool px_whole = (xf.x & (kOne - 1)) == 0 && (xf.y & (kOne - 1)) == 0;
    if (opaque_fmt(l.fmt) && xf.angle == 0 && !xf.swivel && xf.scale == kOne && px_whole &&
        q.sample == Sample::Nearest) {
        Rect s = q.src.intersect(Rect{l.ox, l.oy, l.ox + l.s.w, l.oy + l.s.h});
        if (l.five && !l.keyed && l.fmt == LayerFmt::Opaque && q.a < 256 &&
            xf.x + fx_int(l.ox) == 0 && !t.s.x0 && !t.s.y0) {
            int dy = (xf.y >> kFxBits) + l.oy;
            Rect p{s.x0 - l.ox, s.y0 - l.oy, s.x1 - l.ox, s.y1 - l.oy};
            blend_shifted(l.s, t.s, p.intersect(shift(c, 0, fx_int(-dy))), dy, q.a, true);
            return true;
        }
        if (!l.keyed && l.fmt == LayerFmt::Opaque && pane_rows(q, l, t, c, s, sc))
            return true;
        blend_scaled_rect(l.s, nullptr, Rect{s.x0 - l.ox, s.y0 - l.oy, s.x1 - l.ox, s.y1 - l.oy}, t.s, c, kOne,
                          xf.x + fx_int(l.ox), xf.y + fx_int(l.oy), l.key, q.a, true,
                          l.fmt == LayerFmt::Opaque && l.keyed);
        return true;
    }
    Rect full = t.s.rect(), have{0, 0, l.s.w, l.s.h};
    bool whole = l.ox == 0 && l.oy == 0 && l.s.w == t.s.w && l.s.h == t.s.h && t.s.w == kPortraitW &&
                 same_rect(q.src.intersect(have), have) && same_rect(c, full);
    bool turn = first && whole && l.fmt == LayerFmt::Opaque && q.sample == Sample::Nearest &&
                xf.angle != 0 && !xf.swivel && xf.d > 0 && xf.front() && xf.scale == kOne && px_whole;
    if (turn && (!l.keyed || LiveF::pack(l.key) == LiveF::pack(f.ground))
#ifdef FD_RESCUE
        && cut_path(q)
#endif
    ) {
        warp(l.s, t.s, rows_of(sc, xf, 0, kPortraitW), f.ground, q.a, true, xf.eye, 0, xf.y >> kFxBits, skip,
             sc.prefetch, sc.row_walk);
        uint32_t cut = 0;
        for (int x = 0; skip && x < t.s.w; x++)
            cut += (uint32_t)std::max(0, std::min<int>(skip[x].y1, t.s.h) - std::max<int>(skip[x].y0, 0));
        sc.warps.whole += (uint32_t)(t.s.w * t.s.h) - cut;
        return true;
    }
    return false;
}

bool cover_op(const Op& o, const LayerRef& l, const Tgt& t)
{
    const Xform& xf = o.xf;
    bool px_whole = (xf.x & (kOne - 1)) == 0 && (xf.y & (kOne - 1)) == 0;
    return o.kind == OpKind::Quad && o.part && o.a >= 256 && o.sample == Sample::Nearest && !toned(o) && !xf.hom &&
           !xf.swivel && xf.angle != 0 && xf.d > 0 && xf.front() && xf.scale == kOne && px_whole &&
           t.s.w == kPortraitW && t.s.h == kPortraitH &&
           (l.fmt == LayerFmt::Opaque || (l.fmt == LayerFmt::Masked && l.mask));
}

const ColSpan* cover_of(const Frame& f, int i, const Op& q, const LayerRef& l, const Tgt& t, const FrameSources& src,
                        FrameScratch& sc)
{
    const Xform& xf = q.xf;
    if (!sc.extents || t.m || toned(q) || l.fmt != LayerFmt::Opaque || xf.hom || xf.swivel || xf.angle == 0 ||
        q.sample != Sample::Nearest)
        return nullptr;
    Rect tc = t.clip.intersect(t.s.rect()), qs = q.src.intersect(Rect{l.ox, l.oy, l.ox + l.s.w, l.oy + l.s.h});
    bool any = false;
    for (int j = i + 1; j < f.n; j++) {
        const Op& o = f.ops[j];
        if (o.kind == OpKind::Group) {
            j = frame_group_end(f, j, f.n);
            continue;
        }
        LayerRef lj;
        if (o.over_of || o.kind != OpKind::Quad || !src.layer(o.layer, lj) || !cover_op(o, lj, t))
            continue;
        Rect s = o.src.intersect(Rect{lj.ox, lj.oy, lj.ox + lj.s.w, lj.oy + lj.s.h});
        Rect c = o.clip.intersect(kScreen).intersect(tc);
        const InkCols::Band* b = nullptr;
        if (lj.fmt == LayerFmt::Masked) {
            const InkCols* ink = ink_cols_of(sc, lj);
            b = ink ? ink->band(s.y0 - lj.oy, s.y1 - lj.oy, s.x0 - lj.ox, s.x1 - lj.ox) : nullptr;
            if (!b || b->owed || b->solid.empty())
                continue;
        }
        if (s.empty() || c.empty() || (o.xf == xf && s.intersect(qs).empty()))
            continue;
        if (!any)
            sc.skip.assign((size_t)t.s.w, ColSpan{});
        any = true;
        int x0 = t.s.w, x1 = 0;
        turn_reach(o.xf, s, c, x0, x1);
        const TurnCol* cols = turn_of(sc, o.xf, t.s.w, t.s.h, x0, x1);
        int ir = s.y0 - lj.oy;
        for (int x = c.x0; x < c.x1; x++) {
            TurnCol r;
            if (!part_run(cols[x], s, lj.ox, c, r))
                continue;
            if (b && !run_rows(r, b->solid[(size_t)r.src].y0 - ir, b->solid[(size_t)r.src].y1 - ir))
                continue;
            if (o.smooth) {
                auto out = [&](int at) { return at < 0 || at >= t.s.w || cols[at].src < s.x0 || cols[at].src >= s.x1; };
                if (out(x - 1) || out(x + 1) || r.n < 3)
                    continue;
                r.y0++;
                r.n -= 2;
            }
            ColSpan& k = sc.skip[(size_t)x];
            int y0 = r.y0, y1 = r.y0 + r.n;
            if (k.y0 < k.y1 && y0 <= k.y1 && y1 >= k.y0) {
                y0 = std::min<int>(y0, k.y0);
                y1 = std::max<int>(y1, k.y1);
            } else if (k.y0 < k.y1 && y1 - y0 <= k.y1 - k.y0) {
                continue;
            }
            k = {(int16_t)y0, (int16_t)y1};
        }
    }
    return any ? sc.skip.data() : nullptr;
}

bool bare_under(const Frame& f, int first, int i, const LayerRef& l)
{
    const Op& q = f.ops[i];
    if (!q.part || l.fmt != LayerFmt::Opaque)
        return false;
    Rect have{l.ox, l.oy, l.ox + l.s.w, l.oy + l.s.h}, s = q.src.intersect(have);
    for (int j = first; j < i; j++) {
        const Op& o = f.ops[j];
        if (o.kind != OpKind::Quad || !o.part || o.layer != q.layer || o.sample != q.sample || o.xf != q.xf ||
            !o.src.intersect(have).intersect(s).empty())
            return false;
    }
    return true;
}

Surface surface_of(Pix* px, int w, int h)
{
    Surface s;
    s.px = px;
    s.w = w;
    s.h = h;
    s.stride = w;
    return s;
}

enum class PageCase : uint8_t { No, Unheld, Unlent, Lent };

size_t plane_need() { return (size_t)kPortraitW * kPortraitH * sizeof(Pix); }

PageCase held_case(const Frame& f, int i, int end, const Tgt& t, const FrameSources& src, const FrameScratch& sc)
{
    const Op& g = f.ops[i];
    if (g.kind != OpKind::Group || !frame_group_keyed(g) || end >= f.n || !g.xf.plain() || !g.xf.still() ||
        g.xf.swivel || g.a < 256 || g.rgb != f.ground || t.m || t.s.w != kPortraitW || t.s.h != kPortraitH ||
        !same_rect(frame_group_area(f, i, end), kScreen))
        return PageCase::No;
    RetainedOps ro;
    for (int k = i + 1; k < end; k++) {
        ro.n = 0;
        if (f.ops[k].kind == OpKind::Paint || src.retained(f.ops[k], ro))
            return PageCase::Unheld;
    }
    return sc.lent_ok[0] && sc.lent[0].bytes >= plane_need() ? PageCase::Lent : PageCase::Unlent;
}

constexpr int kMixRects = 16, kMixCovers = 4;

struct PanPair {
    int menu = -1, qp = -1, ring = -1, end = -1, cut = -1, mark = -1, nfill = 0, bad = -1;
    LayerRef ml, ql, rl, cl, kl;
    const Rect* fills = nullptr;
    const char* why = nullptr;
};

struct Plan {
    bool on = false, ground = true, cover = false, cols = false, fuse = false, under = false, own = false,
         strips = false, fold = false, bound = false, page = false, painted = false, bare = false;
    int lead = 0, l0 = -1, l1 = -1, b0 = -1, b1 = -1, k0 = -1, k1 = -1, ox0 = 0, ox1 = 0, m0 = -1, m1 = -1;
    int q0 = -1, q1 = -1, nw = 0, w[kGroundLanes] = {}, wy0[kGroundLanes] = {}, wy1[kGroundLanes] = {};
    LayerRef ll, bl, ql[2], wl[kGroundLanes];
    const FrameInk *lt = nullptr, *bt = nullptr;
    BackdropProgram mix;
    Rect mix_r[kMixRects];
    int mix_n = -1;
    int v0 = -1, v1 = -1, vf = -1, vb = -1, vs = -1;
    PanPair pan;
};

bool scrim_fits(const Frame& f, const Op& q, const LayerRef& l, const Op& n, const Tgt& t, Rect oc, Rect nc, fx dx,
                fx dy, Rect& r)
{
    Rect have{0, 0, l.s.w, l.s.h};
    if (t.m || toned(q) || n.kind != OpKind::Fill || n.layer || n.over_of || !opaque_fmt(l.fmt) || !q.xf.plain() ||
        q.xf.swivel || !q.xf.still() || q.a < 256 || q.sample != Sample::Nearest || l.ox || l.oy ||
        l.s.w != t.s.w || l.s.h != t.s.h || l.secret ||
        (l.fmt == LayerFmt::Opaque && l.keyed && LiveF::pack(l.key) != LiveF::pack(f.ground)) ||
        !same_rect(q.src.intersect(have), have) || !same_rect(oc, nc))
        return false;
    r = oc.intersect(t.clip).intersect(t.s.rect());
    return same_rect(shift(n.src, dx, dy).intersect(r), r);
}

bool flat_same(const FlatRows& a, const FlatRows& b, int y)
{
    uint32_t i = a.at[(size_t)y], j = b.at[(size_t)y], n = a.at[(size_t)y + 1] - i;
    if (b.at[(size_t)y + 1] - j != n)
        return false;
    for (uint32_t k = 0; k < n; k++) {
        const FlatRows::Run &p = a.runs[i + k], &q = b.runs[j + k];
        if (p.x0 != q.x0 || p.x1 != q.x1 || p.v != q.v)
            return false;
    }
    return true;
}

const FlatRows* flat_of(FrameScratch& sc, const LayerRef& l)
{
    if (!board::kFlatRuns || !std::is_same_v<LiveF, X888> || !l.flat || !l.gen || !l.s.px ||
        l.fmt != LayerFmt::Opaque || l.mask || l.ox || l.oy || l.secret)
        return nullptr;
    if (!sc.flat)
        sc.flat = std::make_unique<FlatRows>();
    FlatRows& t = *sc.flat;
    if (!t.matches(l.s) || t.gen != l.gen) {
        prof::Scope ps(prof::FlatBuild);
        flat_rows_build(t, l.s, l.gen);
        sc.flat_builds++;
    } else if (sc.check) {
        FlatRows fresh;
        flat_rows_build(fresh, l.s, l.gen);
        uint32_t bad = 0;
        for (int y = 0; y < l.s.h; y++)
            bad += !flat_same(t, fresh, y);
        if (bad) {
            fprintf(stderr, "funeos: flat rows stale %u\n", bad);
            t.clear();
            return nullptr;
        }
    }
    return t.matches(l.s) ? &t : nullptr;
}

bool page_scrim(const Frame& f, const Op& q, const LayerRef& l, const Op& n, Tgt& t, Rect oc, Rect nc, fx dx, fx dy,
                const FrameSources& src, FrameScratch& sc, const Plan* pl, uint32_t epoch = 0, bool unlent = false)
{
    Rect r;
    if (!scrim_fits(f, q, l, n, t, oc, nc, dx, dy, r))
        return false;
    prof::Scope ps(prof::FrameScrim);
    sc.scrim_used = true;
    if (r.empty())
        return true;
    const uint8_t* skip = pl && pl->cover ? sc.row_cover.data() : nullptr;
    constexpr uint8_t kBuilt = FrameScratch::kRowBuilt, kSeen = FrameScratch::kRowSeen;
    FrameScratch::ScrimKey k{l.s.px, 0, epoch, n.rgb, n.a};
    size_t area = (size_t)t.s.w * t.s.h;
    bool lent = !unlent && sc.lent_ok[1] && sc.lent[1].bytes >= area * sizeof(Pix);
    if (lent) {
        sc.windows_yield(1);
        sc.lent_used[1] = true;
    }
    const void* store = lent ? sc.lent[1].px : nullptr;
    if (!lent && sc.scrim.size() == area)
        store = sc.scrim.data();
    if (sc.scrim_rows.size() != (size_t)t.s.h) {
        sc.scrim_rows.assign((size_t)t.s.h, 0);
        sc.scrim_held = sc.scrim_seen = FrameScratch::ScrimKey{};
    }
    uint8_t* st = sc.scrim_rows.data();
    auto stale = [&](uint8_t bit, int y0, int y1) {
        for (int y = std::max(y0, 0); y < std::min(y1, t.s.h); y++)
            st[y] &= (uint8_t)~bit;
    };
    uint32_t asked = 0;
    int how = 0;
    Rect d;
    auto move = [&](uint8_t bit, uint32_t& ver, uint32_t& gen) {
        if (q.version != ver) {
            if (!how || asked != ver) {
                bool known = src.damage(q.layer, ver, q.version, d);
                how = known ? 1 : 2;
                asked = ver;
                (known ? sc.scrim_spans : sc.scrim_gaps)++;
            }
            if (how == 1)
                stale(bit, d.y0, d.y1);
            else
                stale(bit, 0, t.s.h);
        } else if (l.gen != gen) {
            stale(bit, 0, t.s.h);
        }
        ver = q.version;
        gen = l.gen;
    };
    if (sc.scrim_held == k && sc.scrim_store != store) {
        stale(kBuilt, 0, t.s.h);
        sc.scrim_store = store;
        sc.scrim_ver = q.version;
        sc.scrim_gen = l.gen;
    } else if (sc.scrim_held == k) {
        move(kBuilt, sc.scrim_ver, sc.scrim_gen);
    }
    if (sc.scrim_seen == k) {
        move(kSeen, sc.scrim_seen_ver, sc.scrim_seen_gen);
    } else {
        stale(kSeen, 0, t.s.h);
        sc.scrim_seen = k;
        sc.scrim_seen_ver = q.version;
        sc.scrim_seen_gen = l.gen;
    }
    bool five = f.flags & kFrameFive, mine = sc.scrim_held == k, build = false,
         worth = !five && !unlent && n.a > 0 && n.a < 256;
    bool scrim5 = five && alpha5(n.a) < 31;
    for (int y = r.y0; worth && y < r.y1 && !build; y++)
        build = (!skip || !skip[y]) && (st[y] & kSeen) && !(mine && (st[y] & kBuilt));
    if (build && !mine) {
        stale(kBuilt, 0, t.s.h);
        sc.scrim_held = k;
        sc.scrim_store = store;
        sc.scrim_ver = q.version;
        sc.scrim_gen = l.gen;
        mine = true;
    }
    if (build && !store) {
        sc.scrim.resize(area);
        store = sc.scrim.data();
        sc.scrim_store = store;
    }
    Surface cs = surface_of(static_cast<Pix*>(const_cast<void*>(store)), t.s.w, t.s.h);
    const FlatRows* fr = n.a < 256 ? flat_of(sc, l) : nullptr;
    auto act = [&](int y) { return five ? 2 : mine && (st[y] & kBuilt) ? 0 : worth && (st[y] & kSeen) ? 1 : 2; };
    bool direct = false, built = false, copied = false;
    for (int y = r.y0; y < r.y1;) {
        if (skip && skip[y]) {
            y++;
            continue;
        }
        int a = act(y), e = y + 1;
        while (e < r.y1 && !(skip && skip[e]) && act(e) == a)
            e++;
        if (a == 2) {
            scrim(l.s, t.s, Rect{r.x0, y, r.x1, e}, n.rgb, n.a, false, fr, scrim5);
            for (int j = y; j < e; j++)
                st[j] |= kSeen;
            sc.scrim_rows_direct += (uint32_t)(e - y);
            sc.scrim_runs++;
            direct = true;
        } else {
            if (a == 1) {
                scrim(l.s, cs, Rect{0, y, t.s.w, e}, n.rgb, n.a, false, fr);
                for (int j = y; j < e; j++)
                    st[j] |= kBuilt;
                if (sc.held)
                    sc.held->comp_valid = false;
                sc.lent_written[1] = sc.lent_written[1] || lent;
                sc.scrim_rows_built += (uint32_t)(e - y);
                sc.scrim_runs++;
                built = true;
            } else {
                sc.scrim_rows_copied += (uint32_t)(e - y);
                copied = true;
            }
            for (int j = y; j < e; j++)
                kern::copy_lines(t.s.px + t.s.index(r.x0, j), cs.px + cs.index(r.x0, j), r.x1 - r.x0);
        }
        y = e;
    }
    sc.scrim_builds += built;
    sc.scrim_hits += copied && !built && !direct;
    return true;
}

FrameScratch::CopySlot* slot_whole(FrameScratch& sc, const Op& q, const PaintedExt& e, const Tgt& t,
                                   const FrameSources& src, Rect& d)
{
    if (e.secret || !e.opaque || !e.copy || !sc.copies || q.version != e.version || !same_rect(e.r, t.s.rect()))
        return nullptr;
    for (FrameScratch::CopySlot& s : sc.copy_slots)
        if (s.key.layer == q.layer && s.key.op == q.id)
            return s.ok && !s.secret && same_rect(s.whole, e.r) && s.key.gen == e.gen && s.key.epoch == e.epoch &&
                           (s.key.version == e.version || src.damage(q.layer, s.key.version, e.version, d))
                       ? &s
                       : nullptr;
    return nullptr;
}

FrameScratch::CopySlot* slot_fresh(FrameScratch& sc, const Op& q, const PaintedExt& e, const Tgt& t,
                                   const FrameSources& src)
{
    Rect d;
    FrameScratch::CopySlot* cs = slot_whole(sc, q, e, t, src, d);
    if (!cs || cs->key.version == e.version)
        return cs;
    Canvas c(surface_of(cs->px.data(), e.r.x1 - e.r.x0, e.r.y1 - e.r.y0));
    c.set_clip(Rect{d.x0 - e.r.x0, d.y0 - e.r.y0, d.x1 - e.r.x0, d.y1 - e.r.y0});
    if (!c.clip().empty() && src.content(q.layer, e.version, c, -e.r.x0, -e.r.y0, 256) != Painted::Done) {
        cs->ok = false;
        cs->whole = Rect{};
        return nullptr;
    }
    cs->key.version = e.version;
    cs->refills++;
    return cs;
}

bool slot_scrim(const Frame& f, const Op& q, const PaintedExt& e, const Op& n, Tgt& t, Rect oc, Rect nc,
                const FrameSources& src, FrameScratch& sc, const Plan* pl)
{
    Rect d;
    LayerRef l{surface_of(nullptr, t.s.w, t.s.h), nullptr, 0, LayerFmt::Opaque, 0, 0};
    l.keyed = false;
    l.gen = e.gen;
    if (!scrim_fits(f, q, l, n, t, oc, nc, 0, 0, d))
        return false;
    FrameScratch::CopySlot* cs = slot_fresh(sc, q, e, t, src);
    if (!cs)
        return false;
    l.s = surface_of(cs->px.data(), t.s.w, t.s.h);
    bool unlent = sc.windows_on && !sc.lent_ok[1];
    for (const FrameScratch::Window& w : sc.windows)
        unlent = unlent || w.place == 1;
    if (!page_scrim(f, q, l, n, t, oc, nc, 0, 0, src, sc, pl, e.epoch, unlent))
        return false;
    cs->used = sc.frames;
    cs->hits++;
    src.kept(q.layer, q.version);
    return true;
}

Op group_quad(const Op& o, fx dx, fx dy)
{
    Op q = o;
    q.kind = OpKind::Quad;
    q.xf.x += dx;
    q.xf.y += dy;
    q.blend = Blend::Over;
    return q;
}

Rect group_area(const Frame& f, const Op& q, int i, int end, Rect reach, int level)
{
    Rect inner = f.ops[i].src.empty() ? range_bounds(f, i + 1, end, level + 1) : f.ops[i].src;
    return inner.intersect(preimage(q, reach));
}

size_t area_bytes(Rect a) { return a.empty() ? 0 : (size_t)(a.x1 - a.x0) * (a.y1 - a.y0) * (sizeof(Pix) + 1); }

bool over_scratch(const Frame& f, int i0, int i1, fx dx, fx dy, Rect clip, size_t used, int level)
{
    for (int i = i0; i < i1; i++) {
        const Op& o = f.ops[i];
        if (o.kind != OpKind::Group)
            continue;
        int end = frame_group_end(f, i, i1);
        Rect oc = shift(o.clip, dx, dy).intersect(clip);
        if (in_place(o, level)) {
            if (over_scratch(f, i + 1, end, dx + o.xf.x, dy + o.xf.y, oc, used, level))
                return true;
        } else {
            Rect whole = group_area(f, group_quad(o, dx, dy), i, end, oc, level);
            size_t need = area_bytes(whole);
            if (used + need > kScratchCap)
                return true;
            if (need && over_scratch(f, i + 1, end, fx_int(-whole.x0), fx_int(-whole.y0),
                                     {0, 0, whole.x1 - whole.x0, whole.y1 - whole.y0}, used + need, level + 1))
                return true;
        }
        i = end;
    }
    return false;
}

int64_t near_tap(int v, fx t, fx s)
{
    int64_t n = ((int64_t)v << kFxBits) + kHalf - t;
    return n >= 0 ? n / s : -((-n + s - 1) / s);
}

#ifndef FD_RESCUE
int run_from(uint32_t to, uint32_t acc, uint32_t step, int n)
{
    if (to <= acc)
        return 0;
    return (int)std::min<uint32_t>((to - acc + step - 1) / step, (uint32_t)n);
}
#endif

bool covers(Rect r, Rect c) { return same_rect(r.intersect(c), c); }

void mark(std::vector<uint8_t>& v, int y0, int y1, uint8_t m)
{
    if (y0 < y1)
        std::fill(v.begin() + y0, v.begin() + y1, m);
}

bool any_row(const std::vector<uint8_t>& v, Rect c, uint8_t m = 1)
{
    return std::find(v.begin() + c.y0, v.begin() + c.y1, m) != v.begin() + c.y1;
}

Rect fill_rows(const Op& o, Rect clip)
{
    if (o.kind != OpKind::Fill || o.layer || o.a < 256)
        return {};
    Rect r = o.src.intersect(o.clip.intersect(kScreen)).intersect(clip);
    return r.empty() || r.x0 > clip.x0 || r.x1 < clip.x1 ? Rect{} : r;
}

bool taps_cover(const Op& q, const LayerRef& l, Rect c)
{
    const Xform& xf = q.xf;
    if (!covers(q.clip.intersect(kScreen), c))
        return false;
    Rect s = q.src.intersect(Rect{l.ox, l.oy, l.ox + l.s.w, l.oy + l.s.h});
    Rect p{s.x0 - l.ox, s.y0 - l.oy, s.x1 - l.ox, s.y1 - l.oy};
    fx tx = xf.x + xf.scale * l.ox, ty = xf.y + xf.scale * l.oy;
    return !s.empty() && near_tap(c.x0, tx, xf.scale) >= p.x0 && near_tap(c.x1 - 1, tx, xf.scale) < p.x1 &&
           near_tap(c.y0, ty, xf.scale) >= p.y0 && near_tap(c.y1 - 1, ty, xf.scale) < p.y1;
}

bool affine_covers(const Op& q, const LayerRef& l, Rect c)
{
    double h[9], inv[9];
    if (c.empty() || !q.part || !affine_ground(q, l) || !ground_h(q, l, h) || !mat3_invert(h, inv) ||
        !covers(q.clip.intersect(kScreen), c))
        return false;
    Rect s = q.src.intersect(Rect{l.ox, l.oy, l.ox + l.s.w, l.oy + l.s.h});
    double u0 = s.x0 - l.ox + 1e-6, u1 = s.x1 - l.ox - 1e-6, v0 = s.y0 - l.oy + 1e-6, v1 = s.y1 - l.oy - 1e-6;
    for (int y : {c.y0, c.y1 - 1})
        for (int x : {c.x0, c.x1 - 1}) {
            double u = inv[0] * (x + 0.5) + inv[1] * (y + 0.5) + inv[2],
                   v = inv[3] * (x + 0.5) + inv[4] * (y + 0.5) + inv[5];
            if (!(u >= u0 && u < u1 && v >= v0 && v < v1))
                return false;
        }
    return true;
}

bool copy_covers(const Op& q, const LayerRef& l, Rect c)
{
    const Xform& xf = q.xf;
    return q.kind == OpKind::Quad && q.blend == Blend::Copy && q.part && opaque_fmt(l.fmt) && !xf.hom &&
           !xf.swivel && xf.angle == 0 && xf.scale > 0 && taps_cover(q, l, c);
}

bool strip_wide(const Op& o, Rect clip, Rect& p)
{
    if (o.kind != OpKind::Strip || turned(o))
        return false;
    p = o.src.intersect(o.clip.intersect(kScreen)).intersect(clip);
    return !p.empty() && p.x0 <= clip.x0 && p.x1 >= clip.x1;
}

#ifndef FD_RESCUE
bool zoom_op(const Op& o, const LayerRef& l)
{
    return o.part && o.sample == Sample::Nearest && o.blend == Blend::Over && !o.xf.hom && !o.xf.swivel &&
           o.xf.angle == 0 && o.xf.scale > 0 && l.fmt == LayerFmt::Masked && l.mask;
}
#endif

bool maps_part(const Op& q, const LayerRef& l)
{
    const Xform& xf = q.xf;
    return q.part && !q.copy && !toned(q) && q.sample == Sample::Nearest && !xf.hom && !xf.swivel && xf.angle == 0 &&
           xf.scale > 0 && l.keyed && l.fmt == LayerFmt::Masked && l.mask;
}

#ifndef FD_RESCUE
bool slide_op(const Op& o, const LayerRef& l)
{
    return o.sample == Sample::Nearest && o.blend == Blend::Over && !o.xf.hom && !o.xf.swivel && o.xf.angle == 0 &&
           o.xf.scale == kOne && (o.xf.x & (kOne - 1)) == 0 && (o.xf.y & (kOne - 1)) == 0 &&
           l.fmt == LayerFmt::Masked && l.mask;
}

bool band_op(const Op& o, const LayerRef& l)
{
    return o.part && o.sample == Sample::Linear && o.blend != Blend::Copy && !toned(o) && !o.xf.hom && !o.xf.swivel &&
           o.xf.angle == 0 && o.xf.scale > 0 && ((l.fmt == LayerFmt::Masked && l.mask) || l.fmt == LayerFmt::Opaque);
}

int set_end(const Frame& f, int i0, const bool* top, Rect& u)
{
    const Op& a = f.ops[i0];
    u = a.src;
    int i1 = i0 + 1;
    while (i1 < f.n && top[i1]) {
        const Op& o = f.ops[i1];
        if (o.kind != OpKind::Quad || o.layer != a.layer || o.xf != a.xf || o.a != a.a || o.part != a.part ||
            o.sample != a.sample || o.blend != a.blend || !same_rect(o.clip, a.clip) || o.src.x0 != u.x0 ||
            o.src.x1 != u.x1 || o.src.y0 != u.y1)
            break;
        u.y1 = o.src.y1;
        i1++;
    }
    return i1;
}

void plan_turn(const Frame& f, const Tgt& t, const FrameSources& src, FrameScratch& sc, int first, Rect clip, Plan& pl)
{
    constexpr int kSet = 8;
    Rect parts[kSet], clips[kSet];
    int n = 0;
    const Xform& xf = f.ops[first].xf;
    while (first + n < f.n && n < kSet) {
        const Op& o = f.ops[first + n];
        LayerRef l;
        bool whole = (o.xf.x & (kOne - 1)) == 0 && (o.xf.y & (kOne - 1)) == 0;
        if (o.over_of || o.kind != OpKind::Quad || !o.part || o.a < 256 || o.sample != Sample::Nearest || o.xf != xf ||
            xf.angle == 0 || xf.swivel || xf.hom || xf.d <= 0 || !xf.front() || xf.scale != kOne || !whole ||
            t.s.w != kPortraitW || t.s.h != kPortraitH || !src.layer(o.layer, l) || l.fmt != LayerFmt::Opaque)
            break;
        parts[n] = o.src.intersect(Rect{l.ox, l.oy, l.ox + l.s.w, l.oy + l.s.h});
        clips[n] = o.clip.intersect(kScreen).intersect(clip);
        n++;
    }
    if (n == 0)
        return;
    int x0 = t.s.w, x1 = 0;
    for (int j = 0; j < n; j++)
        turn_reach(xf, parts[j], clips[j], x0, x1);
    const TurnCol* cols = turn_of(sc, xf, t.s.w, t.s.h, x0, x1);
    size_t w = (size_t)t.s.w;
    sc.col_q.assign(w, -1);
    sc.col_y0.assign(w, 0);
    sc.col_y1.assign(w, 0);
    for (int x = clip.x0; x < clip.x1; x++) {
        const TurnCol& k = cols[x];
        if (k.n <= 0)
            continue;
        int owner = -1, hits = 0;
        for (int j = 0; j < n; j++)
            if (k.src >= parts[j].x0 && k.src < parts[j].x1) {
                hits++;
                owner = j;
            }
        if (hits != 1 || x < clips[owner].x0 || x >= clips[owner].x1)
            continue;
        const Rect& part = parts[owner];
        const Rect& qc = clips[owner];
        uint32_t p0 = (uint32_t)part.y0 << kFxBits, p1 = (uint32_t)part.y1 << kFxBits;
        int lo = 0, hi = k.n, y0 = clip.y0, y1 = clip.y0;
        bool in = true;
        if (k.step) {
            lo = run_from(p0, k.acc, k.step, k.n);
            hi = run_from(p1, k.acc, k.step, k.n);
        } else if (k.acc < p0 || k.acc >= p1) {
            in = false;
        }
        int ya = std::max(k.y0 + lo, qc.y0), yb = std::min(k.y0 + hi, qc.y1);
        if (in && ya < yb) {
            y0 = ya;
            y1 = yb;
        }
        sc.col_q[(size_t)x] = (int16_t)owner;
        sc.col_y0[(size_t)x] = (int16_t)y0;
        sc.col_y1[(size_t)x] = (int16_t)y1;
        pl.cols = true;
    }
}

void plan_fuse(const Frame& f, const Tgt& t, const FrameSources& src, FrameScratch& sc, const bool* top, Rect clip,
               Plan& pl)
{
    int l0 = pl.lead;
    if (!sc.fuse || l0 >= f.n || !top[l0] || f.ops[l0].kind != OpKind::Quad)
        return;
    const Op& lo = f.ops[l0];
    LayerRef ll, bl;
    if (!src.layer(lo.layer, ll) || !zoom_op(lo, ll) || !covers(lo.clip.intersect(kScreen), clip))
        return;
    Rect lu, bu;
    int l1 = set_end(f, l0, top, lu), b0 = l1;
    for (; b0 < f.n; b0++) {
        const Op& o = f.ops[b0];
        if (!top[b0] || o.kind == OpKind::Group)
            return;
        if (o.kind == OpKind::Quad && o.layer != lo.layer && src.layer(o.layer, bl) && slide_op(o, bl))
            break;
    }
    if (b0 >= f.n || !covers(f.ops[b0].clip.intersect(kScreen), clip))
        return;
    int b1 = set_end(f, b0, top, bu);
    Pix key = LiveF::pack(f.ground);
    lu = lu.intersect(Rect{ll.ox, ll.oy, ll.ox + ll.s.w, ll.oy + ll.s.h});
    bu = bu.intersect(Rect{bl.ox, bl.oy, bl.ox + bl.s.w, bl.oy + bl.s.h});
    auto keyed = [key](const LayerRef& l) {
        return l.keyed && (l.key == tok::key_layer || LiveF::pack(l.key) == key);
    };
    if (!keyed(ll) || !keyed(bl) || lu.empty() || bu.empty() || ll.s.px == bl.s.px)
        return;
    sc.row_fuse.assign((size_t)t.s.h, 0);
    mark(sc.row_fuse, clip.y0, clip.y1, 1);
    for (int i = l1; i < b0; i++) {
        Rect b = f.ops[i].kind == OpKind::End ? Rect{} : op_bounds(f.ops[i]).intersect(clip);
        if (!b.empty())
            mark(sc.row_fuse, b.y0, b.y1, 0);
    }
    if (!any_row(sc.row_fuse, clip))
        return;
    for (int i = b1; i < f.n; i++) {
        Rect b = top[i] ? fill_rows(f.ops[i], clip) : Rect{};
        if (!b.empty())
            mark(sc.row_fuse, b.y0, b.y1, 2);
    }
    pl.fuse = true;
    pl.l0 = l0;
    pl.l1 = l1;
    pl.b0 = b0;
    pl.b1 = b1;
    pl.ll = ll;
    pl.bl = bl;
    pl.lt = table_of(sc, ll);
    pl.bt = table_of(sc, bl);
}

void plan_under(const Frame& f, const Tgt& t, const FrameSources& src, FrameScratch& sc, const bool* top, Rect clip,
                Plan& pl)
{
    int k0 = pl.lead;
    LayerRef kl;
    for (; k0 < f.n; k0++) {
        const Op& o = f.ops[k0];
        if (!top[k0] || o.kind == OpKind::Group)
            return;
        if (o.kind == OpKind::Quad && src.layer(o.layer, kl) && band_op(o, kl))
            break;
    }
    if (k0 >= f.n || (kl.keyed && kl.key != tok::key_layer && LiveF::pack(kl.key) != LiveF::pack(f.ground)))
        return;
    Rect u, span;
    int k1 = set_end(f, k0, top, u);
    for (int j = k0; j < k1; j++)
        span = span.unite(geom(f.ops[j]));
    span = span.intersect(clip);
    if (span.empty())
        return;
    sc.row_under.assign((size_t)t.s.h, 0);
    mark(sc.row_under, span.y0, span.y1, 1);
    for (int i = pl.lead; i < k0; i++) {
        Rect b = f.ops[i].kind == OpKind::End ? Rect{} : op_bounds(f.ops[i]).intersect(span);
        if (!b.empty())
            mark(sc.row_under, b.y0, b.y1, 0);
    }
    if (!any_row(sc.row_under, span))
        return;
    for (int y = span.y0; y < span.y1; y++)
        sc.under_rows += sc.row_under[(size_t)y];
    pl.under = true;
    pl.k0 = k0;
    pl.k1 = k1;
    if (!sc.own || f.ops[k0].a <= 0)
        return;
    Rect have{kl.ox, kl.oy, kl.ox + kl.s.w, kl.oy + kl.s.h};
    const Xform& xf = f.ops[k0].xf;
    fx tx = xf.x + xf.scale * kl.ox, ty = xf.y + xf.scale * kl.oy;
    sc.row_fill.assign((size_t)t.s.h, 0);
    bool any = false;
    for (int j = k0; j < k1; j++) {
        const Op& q = f.ops[j];
        Rect s = q.src.intersect(have);
        Rect sp = linear_span(Rect{s.x0 - kl.ox, s.y0 - kl.oy, s.x1 - kl.ox, s.y1 - kl.oy},
                              q.clip.intersect(kScreen).intersect(clip), xf.scale, tx, ty);
        if (sp.empty())
            continue;
        if (!any) {
            pl.ox0 = sp.x0;
            pl.ox1 = sp.x1;
            any = true;
        }
        if (sp.x0 != pl.ox0 || sp.x1 != pl.ox1)
            continue;
        for (int y = sp.y0; y < sp.y1; y++)
            if (sc.row_under[(size_t)y]) {
                sc.row_under[(size_t)y] = 2;
                sc.row_fill[(size_t)y] = 1;
                sc.owned_rows++;
                pl.own = true;
            }
    }
}
#endif

void plan_pane(const Frame& f, const Tgt& t, const FrameSources& src, FrameScratch& sc, const bool* top, Rect clip,
               const Plan& pl)
{
    if (!pl.strips || !pl.ground || pl.fuse || pl.under)
        return;
    auto pane = [&](int i) {
        const Op& o = f.ops[i];
        LayerRef l;
        return top[i] && o.kind == OpKind::Quad && src.layer(o.layer, l) && pane_op(o, l);
    };
    int p = pl.lead;
    while (p < f.n && !pane(p))
        p++;
    if (p >= f.n)
        return;
    std::vector<uint8_t>& k = sc.row_k;
    k.assign((size_t)t.s.h, 0);
    for (int i = pl.lead; i < f.n; i++) {
        if (f.ops[i].kind == OpKind::End)
            continue;
        bool on = i >= p && pane(i);
        Rect b = op_bounds(f.ops[i]).intersect(clip);
        for (int y = b.y0; !b.empty() && y < b.y1; y++) {
            uint8_t& r = k[(size_t)y];
            r = on ? (r == 0 ? 1 : 2) : (r == 0 ? 2 : r);
        }
    }
    if (any_row(k, clip))
        sc.row_k_px = t.s.px;
}

Pix strip_row(const Frame& f, const FrameSources& src, int first, int lead, Rect clip, int y)
{
    Pix g = LiveF::pack(f.ground);
    for (int i = first; i < lead; i++) {
        const Op& o = f.ops[i];
        Rect p;
        uint32_t rgb = 0;
        int ra = 0;
        if (!strip_wide(o, clip, p) || y < p.y0 || y >= p.y1 || !src.strip(o.layer, y - o.src.y0, rgb, ra))
            continue;
        int a = ra * o.a / 256;
        if (a >= 256)
            g = LiveF::pack(rgb);
        else if (a > 0)
            g = LiveF::blend(g, LiveF::pack(rgb), a);
    }
    return g;
}

void strip_rows(const Frame& f, const Tgt& t, const FrameSources& src, FrameScratch& sc, int first, Rect clip,
                const Plan& pl, const std::vector<uint8_t>& rows)
{
    sc.row_g.assign((size_t)t.s.h, LiveF::pack(f.ground));
    for (int y = clip.y0; pl.strips && y < clip.y1; y++)
        if (rows[(size_t)y])
            sc.row_g[(size_t)y] = strip_row(f, src, first, pl.lead, clip, y);
}

#ifndef FD_RESCUE
bool solid_cover(const Op& o, const LayerRef& l, Rect clip)
{
    Rect have{l.ox, l.oy, l.ox + l.s.w, l.oy + l.s.h};
    return l.fmt == LayerFmt::Solid && !toned(o) && !l.ox && !l.oy && o.xf.plain() && !o.xf.swivel && o.xf.still() &&
           o.sample == Sample::Nearest && covers(o.src.intersect(have), clip) &&
           covers(o.clip.intersect(kScreen), clip);
}

bool fill_cover(const Op& o, Rect clip)
{
    return o.kind == OpKind::Fill && !o.layer && covers(o.src.intersect(o.clip.intersect(kScreen)), clip);
}
#endif

#ifndef FD_RESCUE
int cut_rects(Rect clip, const Rect* cov, int nc, Rect* out)
{
    int n = 1;
    out[0] = clip;
    for (int c = 0; c < nc; c++) {
        Rect next[kMixRects];
        int m = 0;
        bool full = false;
        for (int k = 0; k < n && !full; k++) {
            Rect r = out[k], x = r.intersect(cov[c]);
            if (x.empty()) {
                full = m == kMixRects;
                if (!full)
                    next[m++] = r;
                continue;
            }
            Rect parts[4] = {{r.x0, r.y0, r.x1, x.y0},
                             {r.x0, x.y1, r.x1, r.y1},
                             {r.x0, x.y0, x.x0, x.y1},
                             {x.x1, x.y0, r.x1, x.y1}};
            for (const Rect& p : parts) {
                if (p.empty())
                    continue;
                full = m == kMixRects;
                if (full)
                    break;
                next[m++] = p;
            }
        }
        if (full)
            break;
        std::copy(next, next + m, out);
        n = m;
    }
    return n;
}

Rect solid_rect(const Op& c, const FrameSources& src, Rect clip)
{
    LayerRef l;
    Rect r;
    if (c.a < 256 || c.over_of)
        return {};
    if (c.kind == OpKind::Fill && !c.layer)
        r = c.src;
    else if (c.kind == OpKind::Quad && (c.blend == Blend::Copy || c.blend == Blend::Over) && src.layer(c.layer, l) &&
             (l.fmt == LayerFmt::Solid || l.fmt == LayerFmt::Opaque) && !l.keyed && px_translate(c.xf) &&
             c.sample == Sample::Nearest)
        r = shift(c.src.intersect(Rect{l.ox, l.oy, l.ox + l.s.w, l.oy + l.s.h}), c.xf.x, c.xf.y);
    return r.intersect(c.clip.intersect(kScreen)).intersect(clip);
}

void plan_cover(const Frame& f, const FrameSources& src, const bool* top, Rect clip, Plan& pl)
{
    Rect cov[kMixCovers];
    int nc = 0;
    for (int j = pl.m1; j < f.n && nc < kMixCovers; j++) {
        Rect r = top[j] ? solid_rect(f.ops[j], src, clip) : Rect{};
        if (!r.empty())
            cov[nc++] = r;
    }
    if (nc)
        pl.mix_n = cut_rects(clip, cov, nc, pl.mix_r);
}

void plan_mix(const Frame& f, const FrameSources& src, const bool* top, int first, Rect clip, Plan& pl)
{
    const Op& o = f.ops[first];
    BackdropProgram p;
    LayerRef l;
    if (!top[first] || o.a < 256)
        return;
    if (o.kind == OpKind::Quad && src.layer(o.layer, l) && solid_cover(o, l, clip))
        p.copy = l.s;
    else if (fill_cover(o, clip))
        p.fill = o.rgb;
    else
        return;
    int i = first + 1, n = 0;
    for (; n < 2 && i < f.n && top[i]; i++, n++) {
        const Op& q = f.ops[i];
        if (q.kind != OpKind::Quad || q.blend != Blend::Over || !src.layer(q.layer, l) || !solid_cover(q, l, clip))
            break;
        p.src[n] = l.s;
        p.a[n] = q.a;
    }
    if (!n)
        return;
    if (i < f.n && top[i] && fill_cover(f.ops[i], clip)) {
        p.dim = f.ops[i].rgb;
        p.k = f.ops[i].a;
        i++;
    }
    pl.m0 = first;
    pl.m1 = i;
    pl.mix = p;
    pl.ground = false;
}
#endif

bool keyed_shape(const Op& o, const LayerRef& l, Rect clip)
{
    Rect have{l.ox, l.oy, l.ox + l.s.w, l.oy + l.s.h};
    return o.blend == Blend::Over && o.a > 0 && !toned(o) && l.fmt == LayerFmt::Opaque && !l.ox && !l.oy &&
           o.xf.plain() && !o.xf.swivel && o.xf.still() && o.sample == Sample::Nearest &&
           covers(o.src.intersect(have), clip) && covers(o.clip.intersect(kScreen), clip);
}

bool keyed_cover(const Op& o, const LayerRef& l, Rect clip, uint32_t ground)
{
    return keyed_shape(o, l, clip) &&
           (!l.keyed || l.key == tok::key_layer || LiveF::pack(l.key) == LiveF::pack(ground));
}

void plan_run(const Frame& f, const FrameSources& src, const FrameScratch& sc, const bool* top, int first, Rect clip,
              Rect full, Plan& pl)
{
    int n = 0;
    while (n < 2 && first + n < f.n && top[first + n] && f.ops[first + n].kind == OpKind::Quad &&
           src.layer(f.ops[first + n].layer, pl.ql[n]) && keyed_shape(f.ops[first + n], pl.ql[n], clip)) {
        if (pl.ql[n].keyed && pl.ql[n].key != tok::key_layer && LiveF::pack(pl.ql[n].key) != LiveF::pack(f.ground))
            break;
        n++;
    }
    if (!n)
        return;
    pl.q0 = first;
    pl.q1 = first + n;
    pl.ground = false;
    pl.bound = n == 2 && sc.bound && std::is_same_v<LiveF, R565> &&
               keyed_cover(f.ops[first], pl.ql[0], full, f.ground) &&
               keyed_cover(f.ops[first + 1], pl.ql[1], full, f.ground);
    bool one = n == 1 && sc.bound && std::is_same_v<LiveF, R565>;
    if (!pl.bound && !one)
        return;
    fx keys[2][3] = {};
    int nk = 0;
    for (int w = pl.q1; w < f.n && top[w] && f.ops[w].kind != OpKind::Group && pl.nw < kGroundLanes; w++) {
        const Op& o = f.ops[w];
        LayerRef l;
        if (!o.join || o.kind != OpKind::Quad || o.blend != Blend::Over || alpha5(o.a) == 0 || !src.layer(o.layer, l) ||
            !maps_part(o, l))
            continue;
        fx key[3] = {o.xf.scale, o.xf.x + o.xf.scale * l.ox, o.xf.y + o.xf.scale * l.oy};
        int mk = 0;
        while (mk < nk && !std::equal(key, key + 3, keys[mk]))
            mk++;
        if (mk == 2)
            continue;
        Rect b = geom(o).intersect(full);
        int y0 = b.y0, y1 = b.y1;
        for (int i = pl.q1; i < w && y0 < y1; i++) {
            Rect r = op_bounds(f.ops[i]).intersect(full);
            if (r.empty() || r.y1 <= y0 || r.y0 >= y1 || r.x1 <= b.x0 || r.x0 >= b.x1)
                continue;
            if (r.y0 <= y0)
                y0 = r.y1;
            else if (r.y1 >= y1)
                y1 = r.y0;
            else if (r.y0 - y0 >= y1 - r.y1)
                y1 = r.y0;
            else
                y0 = r.y1;
        }
        if (y0 >= y1)
            continue;
        if (mk == nk)
            std::copy(key, key + 3, keys[nk++]);
        pl.w[pl.nw] = w;
        pl.wy0[pl.nw] = y0;
        pl.wy1[pl.nw] = y1;
        pl.wl[pl.nw++] = l;
    }
}

#ifndef FD_RESCUE
bool cover_quad(const Op& q, const LayerRef& l)
{
    return q.kind == OpKind::Quad && l.fmt == LayerFmt::Cover && !q.xf.hom && q.xf.angle == 0 && !q.xf.swivel &&
           q.xf.scale > 0 && !(q.part && l.keyed);
}

void plan_mv(const Frame& f, const FrameSources& src, const bool* top, int first, Rect clip, Plan& pl)
{
    if (pl.m0 >= 0 || pl.q0 >= 0 || pl.fuse || pl.under || pl.strips || pl.page || first >= f.n)
        return;
    const Op& g = f.ops[first];
    LayerRef gl, l;
    double h[9];
    Pix ground = LiveF::pack(f.ground);
    bool key_ground = ground == LiveF::pack(tok::key_layer);
    if (!top[first] || !src.layer(g.layer, gl) ||
        (gl.keyed ? !key_ground && LiveF::pack(gl.key) != ground : key_ground) || g.a <= 0 ||
        !(copy_covers(g, gl, clip) || (g.part && affine_ground(g, gl) && ground_h(g, gl, h))))
        return;
    auto in_run = [&](const Op& o) {
        if (o.kind == OpKind::Fill)
            return !o.layer;
        return src.layer(o.layer, l) &&
               (cover_quad(o, l) || mix_quad(o, l) || page_mix(o, l) || (mix_hom(o, l) && affine_h(o, l, h)));
    };
    int i = first + 1;
    while (i < f.n && top[i] && in_run(f.ops[i]))
        i++;
    if (i == first + 1)
        return;
    pl.v0 = first;
    pl.v1 = i;
    pl.vb = first;
    for (int k = first + 1; k < i; k++) {
        const Op& o = f.ops[k];
        if (o.kind == OpKind::Quad && o.a >= 256 && src.layer(o.layer, l) && mix_quad(o, l) && taps_cover(o, l, clip))
            pl.vb = k;
    }
    const Op& z = f.ops[i - 1];
    if (z.kind == OpKind::Fill && z.a > 0 && z.a < 256 && covers(z.src.intersect(z.clip.intersect(kScreen)), clip)) {
        pl.v1 = i - 1;
        pl.vf = i - 1;
        for (pl.vs = pl.v1; pl.vs > pl.vb; pl.vs--)
            if (const Op& o = f.ops[pl.vs - 1];
                o.kind != OpKind::Fill && (!src.layer(o.layer, l) || !cover_quad(o, l)))
                break;
    }
}
#endif

void solid_rows(const Op& o, const LayerRef& l, Rect clip, int h, FrameScratch& sc, Plan& pl)
{
    bool whole = o.covers && pane_op(o, l);
    if (!whole && (l.fmt != LayerFmt::Masked || !l.mask))
        return;
    int x = fx_floor(o.xf.x), y = fx_floor(o.xf.y);
    Rect s = o.src.intersect(Rect{l.ox, l.oy, l.ox + l.s.w, l.oy + l.s.h});
    Rect r = Rect{s.x0 + x, s.y0 + y, s.x1 + x, s.y1 + y}.intersect(o.clip.intersect(kScreen)).intersect(clip);
    if (r.empty() || r.x0 > clip.x0 || r.x1 < clip.x1)
        return;
    for (int j = r.y0; j < r.y1; j++) {
        if (!whole) {
            const uint8_t* m = l.mask + l.s.index(r.x0 - x - l.ox, j - y - l.oy);
            if (!std::all_of(m, m + (r.x1 - r.x0), [](uint8_t v) { return v == 255; }))
                continue;
        }
        if (!pl.cover)
            sc.row_cover.assign((size_t)h, 0);
        pl.cover = true;
        sc.row_cover[(size_t)j] = 1;
    }
}

#ifndef FD_RESCUE
bool pan_mate(const Op& q, const Op& o, const FrameSources& src);
bool pan_pane(const Op& q, const Op* next, const FrameSources& src, FrameScratch& sc, MipLayer& out,
              FrameScratch::PanSeam& seam);

bool plan_pan(const Frame& f, const Tgt& t, const FrameSources& src, FrameScratch& sc, int first, Plan& pl)
{
    if ((f.flags & (kFramePan | kFrameLines)) != kFramePan)
        return false;
    PanPair& p = pl.pan;
    auto miss = [&](int i, const char* why) {
        p.bad = i;
        p.why = why;
        pl.ground = false;
        return true;
    };
    if (t.m)
        return miss(first, "masked target");
    if (!same_rect(t.clip.intersect(t.s.rect()), t.s.rect()))
        return miss(first, "part clip");
    if (first >= f.n)
        return miss(first, "no op");
    const Op& o = f.ops[first];
    if (o.kind != OpKind::Quad || !src.layer(o.layer, p.ml) || p.ml.fmt != LayerFmt::Mip || !p.ml.mip)
        return miss(first, "menu not a mip quad");
    int i = first + 1;
    for (; i < f.n && p.qp < 0; i++) {
        const Op& q = f.ops[i];
        LayerRef l;
        PaintedExt e;
        if (q.kind == OpKind::Fill && q.layer && !p.fills && src.rects(q.layer, p.fills, p.nfill))
            continue;
        if (q.kind != OpKind::Quad)
            return miss(i, "not a quad");
        if (!src.layer(q.layer, l)) {
            if (!src.extent(q.layer, e))
                continue;
            const Op* next = i + 1 < f.n && pan_mate(q, f.ops[i + 1], src) ? &f.ops[i + 1] : nullptr;
            if (q.cut) {
                if (p.cut >= 0 || !pan_pane(q, next, src, sc, sc.pan_cut, sc.pan_seam[1]))
                    return miss(i, "cut");
                p.cut = i;
                p.cl = LayerRef{};
                p.cl.fmt = LayerFmt::Cover;
                p.cl.mip = &sc.pan_cut;
            } else {
                if (!pan_pane(q, next, src, sc, sc.pan_qp, sc.pan_seam[0]))
                    return miss(i, "painted layer");
                p.qp = i;
                p.ql = LayerRef{};
                p.ql.fmt = LayerFmt::Mip;
                p.ql.mip = &sc.pan_qp;
            }
            i += next != nullptr;
            continue;
        }
        if (l.fmt == LayerFmt::Cover && l.mip && p.cut < 0) {
            p.cut = i;
            p.cl = l;
        } else if (l.fmt != LayerFmt::Mip || !l.mip) {
            return miss(i, "not a mip level");
        } else if (l.over && p.mark < 0) {
            p.mark = i;
            p.kl = l;
        } else if (q.xf == o.xf && p.ring < 0) {
            p.ring = i;
            p.rl = l;
        } else {
            p.qp = i;
            p.ql = l;
        }
    }
    if (p.qp < 0)
        return miss(i, "no quickplay level");
    LayerRef l;
    if (p.ring < 0 && i < f.n && f.ops[i].kind == OpKind::Quad && f.ops[i].xf == o.xf &&
        src.layer(f.ops[i].layer, l) && l.fmt == LayerFmt::Mip && l.mip) {
        p.ring = i++;
        p.rl = l;
    }
    p.menu = first;
    p.end = i;
    pl.on = true;
    pl.ground = false;
    return true;
}
#endif

void pan_draw(const Frame& f, const PanPair& p, Tgt& t, FrameScratch& sc)
{
    prof::Scope ps(prof::FrameMip);
    auto form = [](const Op& o) { return o.sample == Sample::Nearest ? MipForm::Nearest : MipForm::Bilinear; };
    const Op &m = f.ops[p.menu], &q = f.ops[p.qp];
    const Op* r = p.ring >= 0 ? &f.ops[p.ring] : nullptr;
    MipLayer ink = *p.ml.mip;
    ink.l0.src = ink.l0.src.intersect(m.src);
    if (!sc.mip)
        sc.mip = std::make_unique<MipScratch>();
    Projection pc = p.cut >= 0 ? f.ops[p.cut].xf.projection() : q.xf.projection(), pq;
    MipLayer ql = mip_up(*p.ql.mip, q, p.ql.level, pq);
    mip_pan(ql, ink, t.s, pq, mip_alpha<LiveF>(q.a), form(q), q.level, m.xf.projection(),
            mip_alpha<LiveF>(m.a), form(m), m.level, f.ground, *sc.mip, r ? *p.rl.mip : MipLayer{},
            r ? mip_alpha<LiveF>(r->a) : 0, p.ring > p.qp, p.cut >= 0 ? *p.cl.mip : MipLayer{}, p.fills, p.nfill,
            p.mark >= 0 ? *p.kl.mip : MipLayer{}, p.mark >= 0 ? mip_alpha<LiveF>(f.ops[p.mark].a) : 0, &pc);
}

void cover_rows(const Op& o, const LayerRef& l, Rect clip, int h, FrameScratch& sc, Plan& pl)
{
    if (!o.covers || o.kind != OpKind::Quad || o.a < 256 || toned(o) || o.sample != Sample::Nearest ||
        !px_translate(o.xf) || l.fmt != LayerFmt::Opaque || l.keyed ||
        o.blend != (o.part ? Blend::Copy : Blend::Over))
        return;
    int x = fx_floor(o.xf.x), y = fx_floor(o.xf.y);
    Rect s = o.src.intersect(Rect{l.ox, l.oy, l.ox + l.s.w, l.oy + l.s.h});
    Rect r = Rect{s.x0 + x, s.y0 + y, s.x1 + x, s.y1 + y}.intersect(o.clip.intersect(kScreen)).intersect(clip);
    if (r.empty() || r.x0 > clip.x0 || r.x1 < clip.x1)
        return;
    if (!pl.cover)
        sc.row_cover.assign((size_t)h, 0);
    pl.cover = true;
    mark(sc.row_cover, r.y0, r.y1, 1);
}

void plan_frame(const Frame& f, const Tgt& t, const FrameSources& src, FrameScratch& sc, int first, Plan& pl)
{
    sc.row_k_px = nullptr;
    Rect clip = t.clip.intersect(t.s.rect());
#ifdef FD_RESCUE
    if (first < f.n && (f.flags & kFramePan))
        cut_path(f.ops[first]);
#else
    if (plan_pan(f, t, src, sc, first, pl))
        return;
#endif
    if (!sc.occlude || t.m || clip.empty() || first >= f.n)
        return;
    pl.on = true;
    bool top[Frame::kOps];
    for (int i = 0, d = 0; i < f.n; i++) {
        OpKind k = f.ops[i].kind;
        top[i] = d == 0 && k != OpKind::End && !f.ops[i].over_of && !(kLaid && f.ops[i].under);
        d += k == OpKind::Group ? 1 : k == OpKind::End && d > 0 ? -1 : 0;
    }
    const Op& o0 = f.ops[first];
    LayerRef l0;
    bool fused = false;
#ifndef FD_RESCUE
    plan_mix(f, src, top, first, clip, pl);
    if (sc.cover_cut && pl.m0 >= 0)
        plan_cover(f, src, top, clip, pl);
    if (o0.kind == OpKind::Group && held_case(f, first, frame_group_end(f, first, f.n), t, src, sc) == PageCase::Lent) {
        pl.ground = false;
        pl.page = true;
    }
#endif
    if (sc.plated && sc.plate_at == first) {
        pl.ground = pl.ground && o0.a < 256;
        pl.page = true;
    }
    if (pl.m0 < 0 && o0.kind == OpKind::Quad && src.layer(o0.layer, l0)) {
        Rect r;
        fused = first + 1 < f.n && scrim_fits(f, o0, l0, f.ops[first + 1], t, o0.clip.intersect(kScreen),
                                              f.ops[first + 1].clip.intersect(kScreen), 0, 0, r);
        if ((fused && same_rect(r, clip)) || copy_covers(o0, l0, clip) || affine_covers(o0, l0, clip))
            pl.ground = false;
    }
    PaintedExt e0;
    if (pl.m0 < 0 && o0.kind == OpKind::Quad && !src.layer(o0.layer, l0) && src.extent(o0.layer, e0) && e0.opaque &&
        o0.a >= 256 && !toned(o0) && o0.sample == Sample::Nearest && o0.xf.plain() && !o0.xf.swivel && o0.xf.still() &&
        covers(o0.src.intersect(e0.r).intersect(o0.clip), clip)) {
        LayerRef l{surface_of(nullptr, t.s.w, t.s.h), nullptr, 0, LayerFmt::Opaque, 0, 0};
        l.keyed = false;
        Rect r, d;
        fused = first + 1 < f.n && !e0.secret && same_rect(e0.r, t.s.rect()) &&
                (sc.windows_on ? window_kind(e0) : slot_whole(sc, o0, e0, t, src, d) != nullptr) &&
                scrim_fits(f, o0, l, f.ops[first + 1], t, o0.clip.intersect(kScreen),
                           f.ops[first + 1].clip.intersect(kScreen), 0, 0, r);
        pl.ground = false;
        pl.painted = true;
    }
    if (pl.m0 < 0 && pl.ground && !fused && sc.quads)
        plan_run(f, src, sc, top, first, clip, t.s.rect(), pl);
    if (pl.ground && !fused && src.layer(o0.layer, l0))
        cover_rows(o0, l0, clip, t.s.h, sc, pl);
    bool flat = fused || pl.ground || pl.page;
    for (int i = first + (fused ? 2 : 1); i < f.n; i++) {
        const Op& o = f.ops[i];
        LayerRef l;
        flat = flat && o.kind != OpKind::Paint && o.kind != OpKind::Group;
        if (flat && top[i] && o.kind == OpKind::Quad && o.a >= 256 && !o.part && !toned(o) &&
            o.sample == Sample::Nearest && px_translate(o.xf) && src.layer(o.layer, l))
            solid_rows(o, l, clip, t.s.h, sc, pl);
        if (flat && top[i] && o.covers && src.layer(o.layer, l))
            cover_rows(o, l, clip, t.s.h, sc, pl);
        Rect r = top[i] ? fill_rows(o, clip) : Rect{};
        if (r.empty())
            continue;
        if (!pl.cover)
            sc.row_cover.assign((size_t)t.s.h, 0);
        pl.cover = true;
        mark(sc.row_cover, r.y0, r.y1, 1);
    }
    Rect p;
    int lead = first;
    while (lead < f.n && top[lead] && strip_wide(f.ops[lead], clip, p))
        lead++;
    pl.lead = lead;
    pl.strips = lead > first;
    pl.fold = pl.strips && sc.fold;
#ifndef FD_RESCUE
    if (!pl.strips)
        plan_turn(f, t, src, sc, first, clip, pl);
    plan_fuse(f, t, src, sc, top, clip, pl);
    if (!pl.fuse && pl.strips)
        plan_under(f, t, src, sc, top, clip, pl);
#endif
    if (pl.fuse || pl.under)
        strip_rows(f, t, src, sc, first, clip, pl, pl.fuse ? sc.row_fuse : sc.row_under);
    plan_pane(f, t, src, sc, top, clip, pl);
    if (sc.row_k_px)
        strip_rows(f, t, src, sc, first, clip, pl, sc.row_k);
#ifndef FD_RESCUE
    plan_mv(f, src, top, first, clip, pl);
#endif
}

void quad_rows(const Frame& f, const Op& o, Tgt& t, Rect oc, const FrameSources& src, FrameScratch& sc, bool& ok,
               const Band* band)
{
    LayerRef lr;
    if (!src.layer(o.layer, lr)) {
        ok = false;
        return;
    }
    if (run_quad(f, false, o, lr, t, oc, sc, band))
        return;
    ok = false;
    if (lr.fmt != LayerFmt::Mip)
        quad_px(o, lr, t, oc, tone_of(o, sc));
}

void set_rows(const Frame& f, int j0, int j1, Tgt& t, Rect clip, Rect rows, const FrameSources& src,
              FrameScratch& sc, bool& ok)
{
    for (int j = j0; j < j1; j++)
        quad_rows(f, f.ops[j], t, f.ops[j].clip.intersect(clip).intersect(rows), src, sc, ok, nullptr);
}

void rows_draw(const Frame& f, int j0, int j1, Tgt& t, Rect clip, const FrameSources& src, FrameScratch& sc,
               bool& ok, const std::vector<uint8_t>& skip)
{
    Rect c = t.clip.intersect(t.s.rect());
    for (int y = c.y0; y < c.y1;) {
        if (skip[(size_t)y]) {
            y++;
            continue;
        }
        int e = y + 1;
        while (e < c.y1 && !skip[(size_t)e])
            e++;
        set_rows(f, j0, j1, t, clip, Rect{kNoClip.x0, y, kNoClip.x1, e}, src, sc, ok);
        y = e;
    }
}

void fuse_draw(const Plan& pl, const Frame& f, Tgt& t, Rect clip, const FrameSources& src, FrameScratch& sc, bool& ok)
{
    const Op& lo = f.ops[pl.l0];
    const Op& bo = f.ops[pl.b0];
    const LayerRef &ll = pl.ll, &bl = pl.bl;
    Rect c = t.clip.intersect(t.s.rect());
    fx lx = lo.xf.x + lo.xf.scale * ll.ox, ly = lo.xf.y + lo.xf.scale * ll.oy;
    maps_of(sc, lo.xf.scale, lx, ly, t.s.w, t.s.h);
    sc.over_x.resize((size_t)t.s.w);
    sc.over_y.resize((size_t)t.s.h);
    scale_taps(sc.over_x.data(), t.s.w, bo.xf.x + kOne * bl.ox, kOne);
    scale_taps(sc.over_y.data(), t.s.h, bo.xf.y + kOne * bl.oy, kOne);
    Rect ls[Frame::kOps], bs[Frame::kOps];
    int nl = 0, nb = 0;
    for (int j = pl.l0; j < pl.l1; j++) {
        Rect s = f.ops[j].src.intersect(Rect{ll.ox, ll.oy, ll.ox + ll.s.w, ll.oy + ll.s.h});
        ls[nl++] = Rect{s.x0 - ll.ox, s.y0 - ll.oy, s.x1 - ll.ox, s.y1 - ll.oy};
    }
    for (int j = pl.b0; j < pl.b1; j++) {
        Rect s = f.ops[j].src.intersect(Rect{bl.ox, bl.oy, bl.ox + bl.s.w, bl.oy + bl.s.h});
        bs[nb++] = Rect{s.x0 - bl.ox, s.y0 - bl.oy, s.x1 - bl.ox, s.y1 - bl.oy};
    }
    RowSet<LiveF, LiveL> under{ll.s, ll.mask, pl.lt, ll.key, lo.a, sc.map_x.data(), sc.map_y.data(), ls, nl, ll.gen};
    RowSet<LiveF, LiveL> over{bl.s, bl.mask, pl.bt, bl.key, bo.a, sc.over_x.data(), sc.over_y.data(), bs, nb, bl.gen};
    if (!sc.lin)
        sc.lin = std::make_unique<LinearScratch>();
    for (int y = c.y0; y < c.y1;) {
        if (sc.row_fuse[(size_t)y] != 1) {
            y++;
            continue;
        }
        int e = y + 1;
        while (e < c.y1 && sc.row_fuse[(size_t)e] == 1)
            e++;
        Rect rows{c.x0, y, c.x1, e};
        maps_of(sc, lo.xf.scale, lx, ly, t.s.w, t.s.h);
        if (fuse_rows(under, over, t.s, rows, sc.row_g.data(), *sc.lin)) {
            sc.fused_rows += (uint32_t)(e - y);
        } else {
            for (int r = y; r < e; r++)
                kern::fill_lines(t.s.px + t.s.index(c.x0, r), sc.row_g[(size_t)r], c.x1 - c.x0);
            Rect band{kNoClip.x0, y, kNoClip.x1, e};
            set_rows(f, pl.l0, pl.l1, t, clip, band, src, sc, ok);
            set_rows(f, pl.b0, pl.b1, t, clip, band, src, sc, ok);
        }
        y = e;
    }
}

void run_draw(const Plan& pl, const Frame& f, Tgt& t, FrameScratch& sc)
{
    Rect c = t.clip.intersect(t.s.rect());
    int top = pl.q1 - pl.q0 - 1;
    GroundRunT<LiveF, LiveL> g(pl.ql[top].key, f.ground, pl.ql[top].keyed);
    g.n = top + 1;
    for (int k = 0; k < g.n; k++) {
        g.s[k] = pl.ql[k].s;
        g.a[k] = f.ops[pl.q0 + k].a;
    }
    if (g.n == 1)
        g.flat = flat_of(sc, pl.ql[0]);
    g.bound = pl.bound;
    g.five = f.flags & kFrameFive;
    GroundBandT<LiveF, LiveL> b[kGroundLanes];
    fx key[kGroundLanes][3];
    size_t need = 0;
    bool flip = false;
    for (int k = 0; k < pl.nw; k++) {
        const Op& o = f.ops[pl.w[k]];
        const LayerRef& l = pl.wl[k];
        Rect s = o.src.intersect(Rect{l.ox, l.oy, l.ox + l.s.w, l.oy + l.s.h});
        b[k].src = Rect{s.x0 - l.ox, s.y0 - l.oy, s.x1 - l.ox, s.y1 - l.oy};
        need += (size_t)ground_lane_ints(std::max(b[k].src.x1 - b[k].src.x0, 0));
        key[k][0] = o.xf.scale;
        key[k][1] = o.xf.x + o.xf.scale * l.ox;
        key[k][2] = o.xf.y + o.xf.scale * l.oy;
        bool other = !std::equal(key[k], key[k] + 3, key[0]);
        flip = flip || maps_held(sc, key[k][0], key[k][1], key[k][2], t.s.w, t.s.h, !other);
    }
    if (sc.lane_at.size() < need)
        sc.lane_at.resize(need);
    int* at = sc.lane_at.data();
    InkGroups* ig = pl.nw ? groups_of(sc, pl.wl[0]) : nullptr;
    for (int k = 0; k < pl.nw; k++) {
        const Op& o = f.ops[pl.w[k]];
        const LayerRef& l = pl.wl[k];
        bool second = !std::equal(key[k], key[k] + 3, key[0]) != flip;
        maps_of(sc, key[k][0], key[k][1], key[k][2], t.s.w, t.s.h, second);
        b[k].s = l.s;
        b[k].mask = l.mask;
        b[k].clip =
            o.clip.intersect(kScreen).intersect(c).intersect(Rect{kNoClip.x0, pl.wy0[k], kNoClip.x1, pl.wy1[k]});
        b[k].map_x = (second ? sc.map2_x : sc.map_x).data();
        b[k].map_y = (second ? sc.map2_y : sc.map_y).data();
        b[k].groups = ig && ig->same(l.s.px, l.mask, l.s.w, l.s.h, l.s.stride) ? ig : nullptr;
        b[k].scratch = at;
        b[k].key = l.key;
        b[k].base = f.ground;
        b[k].a = o.a;
        at += ground_lane_ints(std::max(b[k].src.x1 - b[k].src.x0, 0));
    }
    GroundRunCount n = ground_run(t.s, c, g, b, pl.nw);
    sc.run_rows += (uint32_t)(c.y1 - c.y0);
    sc.mixed_rows += n.mixed;
    sc.joined_rows += n.joined;
    sc.key_px += n.key;
}

bool px_translate(const Xform& xf)
{
    return xf.plain() && !xf.swivel && (xf.x & (kOne - 1)) == 0 && (xf.y & (kOne - 1)) == 0;
}

template <class S, class Fn> void rect_rows(const S& s, Rect r, Fn fn)
{
    for (int y = r.y0; y < r.y1; y++)
        fn(s.row(y) + r.x0, r.x1 - r.x0);
}

constexpr int kWindowTries = 3;

int band_put(Rect* out, int m, int cap, Rect r, bool cols)
{
    for (;;) {
        bool merged = false;
        for (int i = 0; i < m && !merged; i++)
            if (r.y0 <= out[i].y1 && out[i].y0 <= r.y1 && (!cols || (r.x0 <= out[i].x1 && out[i].x0 <= r.x1))) {
                r = r.unite(out[i]);
                out[i] = out[--m];
                merged = true;
            }
        if (merged)
            continue;
        if (m < cap)
            break;
        int near = 0, gap = 0;
        for (int i = 0; i < m; i++) {
            int g = std::max(out[i].y0 - r.y1, r.y0 - out[i].y1);
            if (i == 0 || g < gap) {
                gap = g;
                near = i;
            }
        }
        r = r.unite(out[near]);
        out[near] = out[--m];
    }
    out[m++] = r;
    return m;
}

void band_next(FrameScratch::Window& w)
{
    if (!w.bn)
        return;
    int k = 0;
    for (int i = 1; i < w.bn; i++)
        if (w.band[i].y0 < w.band[k].y0)
            k = i;
    w.p0 = w.band[k].y0;
    w.p1 = w.band[k].y1;
    w.c0 = w.band[k].x0;
    w.c1 = w.band[k].x1;
    w.band[k] = w.band[--w.bn];
}

void owe_part(FrameScratch::Window& w, Rect r)
{
    r = r.intersect(Rect{w.r.x0, w.y0, w.r.x1, w.y0 + w.n});
    if (!w.cols)
        r = r.empty() ? r : Rect{w.r.x0, r.y0, w.r.x1, r.y1};
    if (r.empty())
        return;
    if (w.p0 < w.p1)
        w.bn = band_put(w.band, w.bn, DamageLog::kParts, Rect{w.c0, w.p0, w.c1, w.p1}, w.cols);
    w.bn = band_put(w.band, w.bn, DamageLog::kParts, r, w.cols);
    band_next(w);
}

void owe_rows(FrameScratch::Window& w, int y0, int y1)
{
    if (y0 >= y1)
        return;
    bool owed = w.p0 < w.p1;
    if (w.bands) {
        owe_part(w, Rect{w.r.x0, y0, w.r.x1, y1});
        return;
    }
    w.p0 = owed ? std::min(w.p0, y0) : y0;
    w.p1 = owed ? std::max(w.p1, y1) : y1;
}

void foreign_clear(FrameScratch::Window& w, int y0, int y1)
{
    if (y0 >= y1)
        return;
    size_t width = (size_t)(w.r.x1 - w.r.x0), at = (size_t)(y0 - w.y0) * width, n = (size_t)(y1 - y0) * width;
    std::fill_n(w.px.data() + at, n, Pix{});
    if (!w.opaque)
        std::fill_n(w.m.data() + at, n, 0);
}

void foreign_wrote(FrameScratch::Window& w, int y0, int y1)
{
    if (w.f0 >= w.f1)
        return;
    if (y0 > w.f0 && y1 < w.f1) {
        foreign_clear(w, w.f0, y0);
        foreign_clear(w, y1, w.f1);
        w.f0 = w.f1 = 0;
        return;
    }
    if (y0 <= w.f0)
        w.f0 = std::max(w.f0, y1);
    else
        w.f1 = std::min(w.f1, y0);
    if (w.f0 < w.f1) {
        foreign_clear(w, w.f0, w.f0 + 1);
        foreign_clear(w, w.f1 - 1, w.f1);
    }
}

Pix* window_px(FrameScratch& sc, FrameScratch::Window& w)
{
    return w.place == FrameScratch::kOwnPlace ? w.px.data() : static_cast<Pix*>(sc.lent[w.place].px) + w.at;
}

uint8_t* window_mask(FrameScratch& sc, FrameScratch::Window& w)
{
    if (w.opaque)
        return nullptr;
    return w.place == FrameScratch::kOwnPlace ? w.m.data() : sc.lent[w.place].mask + w.at;
}

void window_wrote(FrameScratch& sc, const FrameScratch::Window& w)
{
    if (w.place != FrameScratch::kOwnPlace)
        sc.lent_written[w.place] = true;
}

void plane_take(FrameScratch& sc, int p)
{
    if (p == 0 && sc.held)
        sc.held->copy.valid = false;
    if (p == 1 && sc.held)
        sc.held->comp_valid = false;
    if (p == 1 && sc.scrim_store && sc.scrim_store == sc.lent[1].px)
        sc.scrim_held = sc.scrim_seen = FrameScratch::ScrimKey{};
}

bool window_move(FrameScratch& sc, FrameScratch::Window& w, Rect s)
{
    if (s.y1 - s.y0 > w.n)
        return false;
    foreign_clear(w, w.f0, w.f1);
    w.f0 = w.f1 = 0;
    int y0 = std::clamp(s.y0 < w.y0 ? s.y0 : s.y1 - w.n, w.r.y0, w.r.y1 - w.n);
    int k0 = std::max(y0, w.y0), k1 = std::min(y0, w.y0) + w.n, g0 = y0, g1 = y0 + w.n;
    if (k0 < k1) {
        size_t width = (size_t)(w.r.x1 - w.r.x0), from = (size_t)(k0 - w.y0) * width, to = (size_t)(k0 - y0) * width;
        size_t n = (size_t)(k1 - k0) * width;
        std::memmove(window_px(sc, w) + to, window_px(sc, w) + from, n * sizeof(Pix));
        if (uint8_t* m = window_mask(sc, w))
            std::memmove(m + to, m + from, n);
        sc.win_moved += (uint32_t)(k1 - k0);
        if (y0 < w.y0)
            g1 = k0;
        else
            g0 = k1;
    }
    int p0 = std::max(w.p0, k0), p1 = std::min(w.p1, k1), o0 = std::max(w.o0, k0), o1 = std::min(w.o1, k1);
    w.p0 = p0 < p1 ? std::min(p0, g0) : g0;
    w.p1 = p0 < p1 ? std::max(p1, g1) : g1;
    w.o0 = o0 < o1 ? o0 : 0;
    w.o1 = o0 < o1 ? o1 : 0;
    w.gain += g1 - g0;
    w.y0 = y0;
    window_wrote(sc, w);
    return true;
}

Painted window_show(FrameScratch& sc, FrameScratch::Window& w, const FrameSources& src, uint32_t version,
                    uint32_t epoch, Rect s, int ahead = kPortraitH / 8);

bool window_quad(const Frame& f, bool first, const Op& q, const PaintedExt& e, Tgt& t, Rect oc, Rect s,
                 const FrameSources& src, FrameScratch& sc, Painted& out, const Op* next, Rect nc, const Plan* pl,
                 bool& fused)
{
    if (!sc.windows_on || !window_kind(e))
        return false;
    FrameScratch::Window* w = sc.window(q.layer);
    if (w && !window_extent(sc, *w, e)) {
        sc.window_drop(q.layer);
        w = nullptr;
    }
    if (!w) {
        int n = std::min(e.r.y1 - e.r.y0, kPortraitH);
        int y0 = std::clamp(s.y0, e.r.y0, e.r.y1 - n);
        if (s.y1 - s.y0 > n || !(w = window_place(sc, q.layer, e, y0, n, false, true)))
            return false;
        w->version = q.version;
    }
    w->used = sc.win_frame;
    out = Painted::Done;
    if (sampled(q, s).intersect(oc).intersect(t.clip).intersect(t.s.rect()).empty())
        return true;
    if ((s.y0 < w->y0 || s.y1 > w->y0 + w->n) && !window_move(sc, *w, s))
        return false;
    out = window_show(sc, *w, src, q.version, e.epoch, s);
    if (out == Painted::Gone) {
        sc.window_drop(q.layer);
        return true;
    }
    if (next && out == Painted::Done && !e.secret && w->opaque && q.a >= 256 && !w->y0 && w->n == t.s.h &&
        same_rect(w->r, t.s.rect()) && same_rect(s, w->r) && w->p0 >= w->p1 && w->o0 >= w->o1) {
        bool one = false;
        for (const FrameScratch::Window& o : sc.windows)
            one = one || o.place == 1;
        LayerRef l{surface_of(window_px(sc, *w), t.s.w, t.s.h), nullptr, 0, LayerFmt::Opaque, 0, 0};
        l.keyed = false;
        l.gen = e.gen;
        fused = page_scrim(f, q, l, *next, t, oc, nc, 0, 0, src, sc, pl, e.epoch, one);
    }
    LayerRef lr{surface_of(window_px(sc, *w), w->r.x1 - w->r.x0, w->n), window_mask(sc, *w), 0,
                w->opaque ? LayerFmt::Opaque : q.cut ? LayerFmt::Cover : LayerFmt::Masked, w->r.x0, w->y0};
    lr.keyed = false;
    lr.five = e.five;
    lr.key = e.ground;
    lr.painted = true;
    Op p = q;
    p.src = s;
    if (!fused && ((!w->opaque && !flat_xf(p.xf)) || !run_quad(f, first, p, lr, t, oc, sc)))
        quad_px(p, lr, t, oc, tone_of(p, sc));
    if (w->drawn != sc.win_frame) {
        w->drawn = sc.win_frame;
        sc.win_held++;
    }
    return true;
}

#ifndef FD_RESCUE
const FrameScratch::Window* pan_window(const Op& q, const PaintedExt& e, const FrameSources& src, FrameScratch& sc)
{
    Rect s = q.src.intersect(e.r);
    if (!window_kind(e) || s.empty())
        return nullptr;
    FrameScratch::Window* w = sc.window(q.layer);
    if (w && !window_extent(sc, *w, e)) {
        sc.window_drop(q.layer);
        w = nullptr;
    }
    if (!w) {
        int n = std::min(e.r.y1 - e.r.y0, kPortraitH);
        int y0 = std::clamp(s.y0, e.r.y0, e.r.y1 - n);
        if (s.y1 - s.y0 > n || !(w = window_place(sc, q.layer, e, y0, n, window_own(e), true)))
            return nullptr;
        w->version = q.version;
    }
    w->used = sc.win_frame;
    if ((s.y0 < w->y0 || s.y1 > w->y0 + w->n) && !window_move(sc, *w, s))
        return nullptr;
    Painted out = window_show(sc, *w, src, q.version, e.epoch, s, 0);
    if (out == Painted::Gone) {
        sc.window_drop(q.layer);
        return nullptr;
    }
    if (w->drawn != sc.win_frame) {
        w->drawn = sc.win_frame;
        sc.win_held++;
    }
    return w;
}

MipView window_view(FrameScratch& sc, const FrameScratch::Window& w, uint32_t ground)
{
    FrameScratch::Window& m = const_cast<FrameScratch::Window&>(w);
    int width = w.r.x1 - w.r.x0;
    MipView v = mip_view(surface_of(window_px(sc, m), width, w.n), window_mask(sc, m), Rect{0, 0, width, w.n}, ground);
    v.ox = w.r.x0;
    v.oy = w.y0;
    v.r = v.src = Rect{w.r.x0, w.y0, w.r.x1, w.y0 + w.n};
    return v;
}

bool pan_mate(const Op& q, const Op& o, const FrameSources& src)
{
    LayerRef l;
    PaintedExt e;
    return o.kind == OpKind::Quad && o.cut == q.cut && o.xf.scale == q.xf.scale && o.src.x0 == q.src.x0 &&
           o.src.x1 == q.src.x1 && o.src.y0 - o.xf.eye == q.src.y1 - q.xf.eye && !src.layer(o.layer, l) &&
           src.extent(o.layer, e);
}

bool pan_pane(const Op& q, const Op* next, const FrameSources& src, FrameScratch& sc, MipLayer& out,
              FrameScratch::PanSeam& seam)
{
    MipView v[2];
    const Op* ops[2] = {&q, next};
    int n = next ? 2 : 1;
    for (int i = 0; i < n; i++) {
        PaintedExt e;
        const FrameScratch::Window* w = src.extent(ops[i]->layer, e) ? pan_window(*ops[i], e, src, sc) : nullptr;
        if (!w)
            return false;
        v[i] = window_view(sc, *w, e.ground);
        if (q.cut && !v[i].m)
            return false;
        int d = q.xf.eye - ops[i]->xf.eye;
        Rect r = ops[i]->src.intersect(v[i].r);
        v[i].oy += d;
        v[i].r = v[i].src = Rect{r.x0, r.y0 + d, r.x1, r.y1 + d};
    }
    out = MipLayer{};
    out.l0 = v[0];
    if (n > 1) {
        int w = v[0].r.x1 - v[0].r.x0, y = v[1].r.y0;
        if (v[0].r.y1 != y || v[0].ox != v[1].ox || v[0].r.x0 != v[1].r.x0 || w != v[1].r.x1 - v[1].r.x0)
            return false;
        seam.px.resize((size_t)w * 2);
        seam.m.resize((size_t)w * 2);
        MipView s = v[0];
        for (int i = 0; i < 2; i++) {
            size_t at = (size_t)(y - 1 + i - v[i].oy) * v[i].stride + (size_t)(v[i].r.x0 - v[i].ox);
            std::copy_n(v[i].v + at, w, seam.px.data() + i * w);
            if (v[i].m)
                std::copy_n(v[i].m + at, w, seam.m.data() + i * w);
        }
        s.v = seam.px.data();
        s.m = v[0].m ? seam.m.data() : nullptr;
        s.stride = (size_t)w;
        s.ox = v[0].r.x0;
        s.oy = y - 1;
        s.r = Rect{v[0].r.x0, y - 1, v[0].r.x1, y + 1};
        out.l0s = s;
        out.l0b = v[1];
        out.l0.src = out.l0s.src = out.l0b.src = v[0].r.unite(v[1].r);
    }
    if (q.cut)
        for (MipView* l : {&out.l0, &out.l0s, &out.l0b}) {
            if (!l->m)
                continue;
            MipView k = mip_cover(l->m, l->stride, l->src, q.rgb);
            k.r = l->r;
            k.ox = l->ox;
            k.oy = l->oy;
            *l = k;
        }
    return true;
}
#endif

Painted painted_rows(const Op& q, const PaintedExt& e, Rect a, Tgt& t, Rect oc, const FrameSources& src,
                     FrameScratch& sc)
{
    constexpr int kRows = 64;
    int w = e.r.x1 - e.r.x0, ry = q.xf.rows_y();
    Op p = q;
    if (ry)
        p.xf = Xform::at(q.xf.x, q.xf.y);
    Painted out = Painted::Done;
    for (int y0 = a.y0; y0 < a.y1; y0 += kRows) {
        int h = std::min(kRows, a.y1 - y0);
        size_t n = (size_t)w * h;
        sc.quad.px.assign(n, Pix{});
        sc.quad.m.assign(n, 0);
        Surface s = surface_of(sc.quad.px.data(), w, h);
        Canvas c(s, sc.quad.m.data());
        c.set_clip(Rect{a.x0 - e.r.x0, 0, a.x1 - e.r.x0, h});
        Painted r = src.content(q.layer, q.version, c, -e.r.x0, -y0, 256);
        if (r == Painted::Gone)
            return r;
        out = r == Painted::Done ? out : r;
        LayerRef lr{s, sc.quad.m.data(), 0, LayerFmt::Masked, e.r.x0, y0 + ry};
        lr.keyed = false;
        lr.five = e.five;
        lr.key = e.ground;
        lr.painted = true;
        p.src = Rect{a.x0, y0 + ry, a.x1, y0 + h + ry};
        quad_px(p, lr, t, oc, tone_of(p, sc));
    }
    return out;
}

Painted painted_quad(const Frame& f, bool first, const Op& q, const PaintedExt& e, Tgt& t, Rect oc,
                     const FrameSources& src, FrameScratch& sc, const Op* next, Rect nc, const Plan* pl, bool& fused)
{
    Rect s = q.src.intersect(e.r);
    if (s.empty() || q.a <= 0)
        return Painted::Done;
    if (Painted w = Painted::Done; window_quad(f, first, q, e, t, oc, s, src, sc, w, next, nc, pl, fused))
        return w;
    if (next && slot_scrim(f, q, e, *next, t, oc, nc, src, sc, pl)) {
        fused = true;
        return Painted::Done;
    }
    bool composed =
        q.cut || !px_translate(q.xf) || (e.overlap ? q.a < 256 : window_kind(e) && q.blend == Blend::Over && !e.opaque);
    if (composed && sampled(q, s).intersect(oc).intersect(t.clip).intersect(t.s.rect()).empty())
        return Painted::Done;
    if (sc.twin_ref || composed) {
        bool kept = composed && sc.copies && (e.fade_copy ? sc.fade_room && sc.fade_fits(q.layer, e.r) : e.copy);
        Rect a = s;
        if (px_translate(q.xf) && !kept) {
            int ox = fx_round(q.xf.x), oy = fx_round(q.xf.y) + q.xf.rows_y();
            Rect v =
                Rect{s.x0 + ox, s.y0 + oy, s.x1 + ox, s.y1 + oy}.intersect(oc).intersect(t.clip).intersect(t.s.rect());
            if (v.empty())
                return Painted::Done;
            a = Rect{composed ? s.x0 : v.x0 - ox, v.y0 - oy, composed ? s.x1 : v.x1 - ox, v.y1 - oy};
            if (e.bind == PaintedBind::Band && (a.x0 > e.r.x0 || a.x1 < e.r.x1))
                return painted_rows(q, e, a, t, oc, src, sc);
        }
        int w = a.x1 - a.x0, h = a.y1 - a.y0;
        FrameScratch::CopySlot* cs = kept ? &sc.copy_slot(q.layer, q.id, e.fade_copy) : nullptr;
        bool opaque = e.opaque && (cs || toned(q));
        FrameScratch::CopyKey k{q.layer, q.id, q.version, e.gen, e.epoch, -1, 0, 0, a};
        std::vector<Pix>& px = cs ? cs->px : sc.quad.px;
        std::vector<uint8_t>& m = cs ? cs->m : sc.quad.m;
        Painted r = Painted::Done;
        bool hit = cs && cs->ok && cs->key == k;
        Rect d;
        bool take = cs && !hit && opaque && same_rect(cs->whole, e.r) && cs->key.gen == e.gen &&
                    cs->key.epoch == e.epoch &&
                    (cs->key.version == q.version || src.damage(q.layer, cs->key.version, q.version, d));
        if (cs)
            cs->used = sc.frames;
        if (take && cs->key.version != q.version) {
            Canvas c(surface_of(px.data(), e.r.x1 - e.r.x0, e.r.y1 - e.r.y0));
            c.set_clip(Rect{d.x0 - e.r.x0, d.y0 - e.r.y0, d.x1 - e.r.x0, d.y1 - e.r.y0});
            take = c.clip().empty() || src.content(q.layer, q.version, c, -e.r.x0, -e.r.y0, 256) == Painted::Done;
            if (take) {
                cs->key.version = q.version;
                cs->refills++;
            }
        } else if (hit || take) {
            cs->hits++;
        }
        if (!hit && !take) {
            size_t n = (size_t)w * h;
            if (cs) {
                if (cs->secret) {
                    zero_vec(cs->under);
                    if (n > px.capacity())
                        zero_vec(px);
                    if (n > m.capacity())
                        zero_vec(m);
                }
                std::vector<Pix>().swap(cs->under);
            }
            px.assign(n, Pix{});
            m.assign(opaque ? 0 : n, 0);
            Canvas c(surface_of(px.data(), w, h), opaque ? nullptr : m.data());
            r = src.content(q.layer, q.version, c, -a.x0, -a.y0, 256);
        }
        if (cs && !hit && !take) {
            cs->builds++;
            cs->key = k;
            cs->ok = r == Painted::Done;
            cs->owing = r == Painted::Owed;
            cs->whole = Rect{};
        }
        if (cs && !hit)
            cs->secret = cs->secret || e.secret;
        Rect pr = take ? e.r : a;
        const bool scaled = q.xf.rows_y() && q.xf.scale != kOne;
        int ry = scaled ? -a.y0 : q.xf.rows_y();
        LayerRef lr{surface_of(px.data(), pr.x1 - pr.x0, pr.y1 - pr.y0), opaque ? nullptr : m.data(), 0,
                    opaque ? LayerFmt::Opaque : q.cut ? LayerFmt::Cover : LayerFmt::Masked, pr.x0, pr.y0 + ry};
        lr.keyed = false;
        lr.five = e.five;
        lr.key = e.ground;
        lr.painted = true;
        Op p = q;
        p.src = Rect{a.x0, a.y0 + ry, a.x1, a.y1 + ry};
        if (scaled)
            Frame::fold(p, a.y0);
        else if (ry)
            p.xf = Xform::at(q.xf.x, q.xf.y);
        if ((!opaque && !flat_xf(p.xf)) || !run_quad(f, first, p, lr, t, oc, sc))
            quad_px(p, lr, t, oc, tone_of(p, sc));
        return r;
    }
    int ox = fx_round(q.xf.x), oy = fx_round(q.xf.y) + q.xf.rows_y();
    Canvas c(t.s, t.m);
    c.set_clip(Rect{s.x0 + ox, s.y0 + oy, s.x1 + ox, s.y1 + oy}.intersect(oc).intersect(t.clip));
    if (c.clip().empty())
        return Painted::Done;
    if (!e.copy || e.ground_moves || !sc.copies) {
        sc.inplace++;
        return src.content(q.layer, q.version, c, ox, oy, q.a);
    }
    if (t.m || q.version != e.version) {
        sc.copy_direct++;
        sc.inplace++;
        return src.content(q.layer, q.version, c, ox, oy, q.a);
    }
    Rect cr = c.clip();
    if (ox || oy) {
        for (const FrameScratch::CopySlot& o : sc.copy_slots)
            if (e.opaque && q.a >= 256 && o.ok && o.key.layer == q.layer && same_rect(o.whole, e.r) &&
                o.key.gen == e.gen && o.key.epoch == e.epoch && o.key.version == e.version) {
                size_t hw = (size_t)(e.r.x1 - e.r.x0),
                       at = (size_t)(cr.y0 - oy - e.r.y0) * hw + (size_t)(cr.x0 - ox - e.r.x0);
                rect_rows(t.s, cr, [&](Pix* p, int w) {
                    std::copy_n(o.px.begin() + (std::ptrdiff_t)at, w, p);
                    at += hw;
                });
                src.kept(q.layer, q.version);
                return Painted::Done;
            }
        sc.copy_direct++;
        sc.inplace++;
        return src.content(q.layer, q.version, c, ox, oy, q.a);
    }
    if (FrameScratch::CopySlot* s = q.a >= 256 ? slot_fresh(sc, q, e, t, src) : nullptr) {
        size_t hw = (size_t)(e.r.x1 - e.r.x0), at = (size_t)(cr.y0 - e.r.y0) * hw + (size_t)(cr.x0 - e.r.x0);
        rect_rows(t.s, cr, [&](Pix* p, int w) {
            std::copy_n(s->px.begin() + (std::ptrdiff_t)at, w, p);
            at += hw;
        });
        s->used = sc.frames;
        s->hits++;
        src.kept(q.layer, q.version);
        return Painted::Done;
    }
    FrameScratch::CopyKey k{q.layer, q.id, e.version, e.gen, e.epoch, q.a, 0, 0, cr};
    FrameScratch::CopySlot& cs = sc.copy_slot(q.layer, q.id);
    cs.used = sc.frames;
    bool same = cs.ok && cs.key == k, opaque = e.opaque && q.a >= 256;
    if (same) {
        size_t at = 0;
        bool under = true;
        if (!opaque)
            rect_rows(t.s, cr, [&](Pix* p, int w) {
                under = under && std::equal(p, p + w, cs.under.begin() + (std::ptrdiff_t)at);
                at += (size_t)w;
            });
        if (under) {
            Rect hr = cs.whole.empty() ? cr : cs.whole;
            size_t hw = (size_t)(hr.x1 - hr.x0);
            at = (size_t)(cr.y0 - hr.y0) * hw + (size_t)(cr.x0 - hr.x0);
            rect_rows(t.s, cr, [&](Pix* p, int w) {
                std::copy_n(cs.px.begin() + (std::ptrdiff_t)at, w, p);
                at += hw;
            });
            cs.hits++;
            src.kept(q.layer, q.version);
            return Painted::Done;
        }
        cs.redraws++;
    } else if (cs.owing && cs.key == k) {
        cs.refills++;
    } else {
        cs.builds++;
    }
    Rect d;
    bool whole = opaque &&
                 (covers(cr, e.r) || (same_rect(cs.whole, e.r) && cs.key.gen == e.gen && cs.key.epoch == e.epoch &&
                                      (cs.key.version == e.version ||
                                       (src.damage(q.layer, cs.key.version, e.version, d) && covers(cr, d)))));
    Rect pr = whole ? e.r : cr;
    size_t pw = (size_t)(pr.x1 - pr.x0), n = pw * (size_t)(pr.y1 - pr.y0);
    if (cs.secret) {
        zero_vec(cs.m);
        if (n > cs.under.capacity())
            zero_vec(cs.under);
        if (n > cs.px.capacity())
            zero_vec(cs.px);
    }
    std::vector<uint8_t>().swap(cs.m);
    cs.under.resize(opaque ? 0 : n);
    cs.px.resize(n);
    size_t at = 0;
    if (!opaque)
        rect_rows(t.s, cr, [&](Pix* p, int w) {
            std::copy_n(p, w, cs.under.begin() + (std::ptrdiff_t)at);
            at += (size_t)w;
        });
    Painted r = src.content(q.layer, q.version, c, 0, 0, q.a);
    at = (size_t)(cr.y0 - pr.y0) * pw + (size_t)(cr.x0 - pr.x0);
    if (r == Painted::Done)
        rect_rows(t.s, cr, [&](Pix* p, int w) {
            std::copy_n(p, w, cs.px.begin() + (std::ptrdiff_t)at);
            at += pw;
        });
    cs.key = k;
    cs.ok = r == Painted::Done;
    cs.owing = r == Painted::Owed;
    cs.secret = cs.secret || e.secret;
    cs.whole = whole && cs.ok ? e.r : Rect{};
    return r;
}

void draw_range(const Frame& f, int i0, int i1, Tgt& t, fx dx, fx dy, Rect clip, const FrameSources& src,
                FrameScratch& sc, size_t used, int level, int first, bool& ok, const Plan* pl);

bool member_owed(const Frame& f, int k, const FrameSources& src, const FrameScratch& sc)
{
    const Op& o = f.ops[k];
    if (o.kind != OpKind::Quad)
        return false;
    LayerRef l;
    if (src.layer(o.layer, l))
        return false;
    PaintedExt e;
    return !src.extent_at(o.layer, o.version, e) || e.version != o.version || sc.owed[(size_t)k];
}

void draw_members(const Frame& f, int i, int end, Surface ls, Rect clip, const FrameSources& src, FrameScratch& sc,
                  Rect& owed, bool& ok)
{
    for (int k = i + 1; k < end; k++) {
        const Op& o = f.ops[k];
        if (o.kind == OpKind::End)
            continue;
        int ke = o.kind == OpKind::Group ? frame_group_end(f, k, end) + 1 : k + 1;
        Tgt tt{ls, nullptr, clip};
        bool mok = true;
        draw_range(f, k, ke, tt, 0, 0, kScreen, src, sc, 0, 1, -1, mok, nullptr);
        ok = ok && mok;
        bool late = false;
        for (int j = k; j < ke && !late; j++)
            late = member_owed(f, j, src, sc);
        if (late)
            owed = owed.unite(o.kind == OpKind::Group ? range_bounds(f, k, ke, 1) : op_bounds(o));
        k = ke - 1;
    }
}

void fill_level(Surface ls, Rect r, uint32_t rgb)
{
    r = r.intersect(ls.rect());
    Pix v = LiveF::pack(rgb);
    for (int y = r.y0; y < r.y1; y++)
        for (int x = r.x0; x < r.x1; x++)
            ls.at(x, y) = v;
}

void held_check(const Frame& f, int i, int end, Surface ls, const FrameSources& src, FrameScratch& sc)
{
    constexpr uint32_t kEvery = 8;
    HeldGroup& h = *sc.held;
    if (!sc.check || h.frames++ % kEvery != 0)
        return;
    sc.held_check++;
    sc.twin.px.assign((size_t)kPortraitW * kPortraitH, Pix{});
    Surface ws = surface_of(sc.twin.px.data(), kPortraitW, kPortraitH);
    fill_level(ws, kScreen, f.ops[i].rgb);
    Rect owed;
    bool ok = true;
    draw_members(f, i, end, ws, kScreen, src, sc, owed, ok);
    for (int y = 0; y < kPortraitH; y++) {
        bool bad = false;
        for (int x = 0; x < kPortraitW && !bad; x++)
            bad = !(ws.at(x, y) == ls.at(x, y));
        if (!bad)
            continue;
        if (!sc.held_stale)
            sc.held_stale_rect = Rect{0, y, kPortraitW, y + 1};
        sc.held_stale++;
    }
}

GroupTuple tuple_of(const Op& o, const FrameSources& src);

bool plate_same(const HeldPlate& h, const FrameSources& src)
{
    for (int k = 0; k < h.f.n; k++)
        if (h.f.ops[k].kind == OpKind::Quad && !(h.tuples[k] == tuple_of(h.f.ops[k], src)))
            return false;
    return true;
}

void plate_take(HeldPlate& h, const Frame& f, int at, int end, const FrameSources& src)
{
    h.f = f;
    h.f.ground = f.ops[at].rgb;
    std::copy(h.f.ops + at + 1, h.f.ops + end, h.f.ops);
    h.f.n = end - at - 1;
    h.f.flags = 0;
    h.f.over_cap = false;
    for (int k = 0; k < h.f.n; k++) {
        Op& o = h.f.ops[k];
        o.gain = 256;
        o.lift = 0;
        h.tuples[k] = tuple_of(o, src);
    }
    h.next = f.ops[at].version;
    h.back_ok = true;
}

void plate_rows(HeldPlate& h, int p, int y0, int y1, const FrameSources& src)
{
    prof::Scope ps(prof::FramePlate);
    h.px[p].resize((size_t)kPortraitW * kPortraitH);
    Canvas c(surface_of(h.px[p].data(), kPortraitW, kPortraitH));
    c.set_clip(Rect{0, y0, kPortraitW, y1});
    h.back_ok = frame_draw(h.f, c, src, h.sc) && h.back_ok;
}

void plate_turn(HeldPlate& h, int p)
{
    h.front = p;
    h.shown = h.next;
    h.ok = h.back_ok;
    h.half = false;
}

void plate_caches(FrameScratch& sc)
{
    std::swap(sc.mv_rows, sc.plate->sc.mv_rows);
    std::swap(sc.mv_off, sc.plate->sc.mv_off);
}

bool plate_step(const Frame& f, const FrameSources& src, FrameScratch& sc)
{
    int at = sc.plates ? 0 : f.n;
    while (at < f.n && !frame_plate(f.ops[at]))
        at++;
    const int end = at < f.n ? frame_group_end(f, at, f.n) : 0;
    if (end < at + 2 || end >= f.n || f.ops[at + 1].kind != OpKind::Quad) {
        frame_plate_drop(sc);
        return false;
    }
    if (!sc.plate) {
        sc.plate = std::make_unique<HeldPlate>();
        sc.plate->sc.plates = false;
        plate_caches(sc);
    }
    HeldPlate& h = *sc.plate;
    h.sc.mv_keep = sc.mv_keep;
    sc.plate_at = at;
    if (h.next == f.ops[at].version)
        return true;
    if (h.front < 0) {
        plate_take(h, f, at, end, src);
        plate_rows(h, 0, 0, kPortraitH, src);
        plate_turn(h, 0);
        return true;
    }
    const int back = h.front ^ 1;
    if (h.half && plate_same(h, src)) {
        plate_rows(h, back, kPortraitH / 2, kPortraitH, src);
        plate_turn(h, back);
        return true;
    }
    plate_take(h, f, at, end, src);
    plate_rows(h, back, 0, kPortraitH / 2, src);
    h.half = true;
    return true;
}

template <class P> void plate_mix(P* d, const P* s, int n, int a, const Tone* tone)
{
    if constexpr (std::is_same_v<P, uint32_t>)
        if (!tone) {
            kern::mix_span(d, s, a, n);
            return;
        }
    for (int x = 0; x < n; x++)
        d[x] = LiveF::blend(d[x], tone ? (*tone)(s[x]) : s[x], a);
}

const Pix* plate_page(const Op& q, const FrameSources& src, FrameScratch& sc)
{
    LayerRef l;
    PaintedExt e;
    if (!sc.windows_on || q.kind != OpKind::Quad || q.over_of || q.a <= 0 || q.a >= 256 || q.blend != Blend::Over ||
        q.sample != Sample::Nearest || toned(q) || !q.xf.plain() || q.xf.swivel || !q.xf.still() ||
        !covers(q.src.intersect(q.clip), kScreen) || src.layer(q.layer, l) ||
        !src.extent_at(q.layer, q.version, e) || e.secret || !e.opaque || !same_rect(e.r, kScreen))
        return nullptr;
#ifdef FD_RESCUE
    return nullptr;
#else
    const FrameScratch::Window* w = pan_window(q, e, src, sc);
    if (!w || !w->opaque || w->y0 || w->n != kPortraitH || w->p0 < w->p1 || w->o0 < w->o1)
        return nullptr;
    return window_px(sc, const_cast<FrameScratch::Window&>(*w));
#endif
}

int plate_veil(const Frame& f, int i, int i1, Rect clip, FrameScratch& sc, const Plan* pl)
{
    int at = i + 1;
    sc.veil.assign(kPortraitH, 1);
    for (; at < i1; at++) {
        const Op& o = f.ops[at];
        if (o.over_of)
            continue;
        if (o.kind == OpKind::Fill && !o.layer && o.a > 0 && o.a < 256 && covers(o.src.intersect(o.clip), clip))
            break;
        if (o.kind != OpKind::Quad && o.kind != OpKind::Fill && o.kind != OpKind::Strip)
            return -1;
        const Rect r = op_bounds(o).grow(1).intersect(kScreen);
        for (int y = r.y0; y < r.y1; y++)
            sc.veil[(size_t)y] = 0;
    }
    if (at >= i1)
        return -1;
    if (pl) {
        for (int k : {pl->l0, pl->b0, pl->k0, pl->m0, pl->q0, pl->v0})
            if (k > i && k <= at)
                return -1;
        for (int k = 0; k < pl->nw; k++)
            if (pl->w[k] > i && pl->w[k] <= at)
                return -1;
    }
    return at;
}

void plate_put(const Op& o, Tgt& t, Rect clip, FrameScratch& sc, const Plan* pl, const Pix* page = nullptr, int pa = 0,
               const Op* veil = nullptr)
{
    prof::Scope ps(prof::FrameTone);
    const HeldPlate& h = *sc.plate;
    const Pix* px = h.px[h.front].data();
    const Rect r = clip.intersect(t.clip).intersect(t.s.rect()).intersect(kScreen);
    const Tone* tone = tone_of(o, sc);
    const uint8_t* skip = pl && pl->cover ? sc.row_cover.data() : nullptr;
    const int n = r.x1 - r.x0;
    std::conditional_t<std::is_same_v<LiveF, R565>, Blend565, Blend888> dim(veil ? LiveF::pack(veil->rgb) : Pix{},
                                                                            veil ? veil->a : 0);
    Pix row[kPortraitW];
    for (int y = r.y0; y < r.y1; y++) {
        if (skip && skip[y])
            continue;
        const Pix* s = px + (size_t)y * kPortraitW + r.x0;
        Pix* d = t.s.px + t.s.index(r.x0, y);
        if (page) {
            const Pix* g = page + (size_t)y * kPortraitW + r.x0;
            const bool dims = veil && sc.veil[(size_t)y];
            Pix* m = dims ? row : d;
            if (tone)
                for (int x = 0; x < n; x++)
                    m[x] = LiveF::blend((*tone)(s[x]), g[x], pa);
            else
                for (int x = 0; x < n; x++)
                    m[x] = LiveF::blend(s[x], g[x], pa);
            if (dims)
                dim.span(d, row, n);
            continue;
        }
        if (o.a < 256) {
            plate_mix(d, s, n, o.a, tone);
            continue;
        }
        if (!tone) {
            kern::copy_lines(d, s, n);
            continue;
        }
        for (int x = 0; x < n; x++)
            d[x] = (*tone)(s[x]);
    }
}

void veil_rest(const Op& o, Tgt& t, Rect clip, const FrameScratch& sc)
{
    const Rect r = clip.intersect(kScreen);
    for (int y = r.y0; y < r.y1;) {
        int e = y;
        while (e < r.y1 && !sc.veil[(size_t)e])
            e++;
        if (e > y) {
            Canvas c(t.s, t.m);
            c.set_clip(Rect{r.x0, y, r.x1, e}.intersect(t.clip));
            c.blend(o.src.intersect(o.clip), o.rgb, o.a);
        }
        y = e + 1;
    }
}

int held_page(const Frame& f, int i, int end, Tgt& t, Rect oc, const FrameSources& src, FrameScratch& sc, bool& ok,
              const Plan* pl, size_t used)
{
    const Op& g = f.ops[i];
    PageCase pc = held_case(f, i, end, t, src, sc);
    if (pc == PageCase::No || pc == PageCase::Unheld) {
        sc.held_unheld += pc == PageCase::Unheld;
        return -1;
    }
    Rect r = oc.intersect(t.clip).intersect(t.s.rect());
    if (!pl || pl->ground)
        sc.held_ground_rows += (uint32_t)std::max(0, r.y1 - r.y0);
    if (pc != PageCase::Lent) {
        sc.held_unlent++;
        draw_range(f, i + 1, end, t, 0, 0, oc, src, sc, used, 0, -1, ok, nullptr);
        return end;
    }
    if (!sc.held)
        sc.held = std::make_unique<HeldGroup>();
    HeldGroup& h = *sc.held;
    sc.windows_yield(0);
    sc.lent_used[0] = true;
    Surface ls = surface_of(static_cast<Pix*>(sc.lent[0].px), kPortraitW, kPortraitH);
    Rect area = frame_group_area(f, i, end);
    bool moved = h.level.px != sc.lent[0].px || h.level.gen != sc.lent[0].gen;
    bool ground = h.copy.valid && h.copy.f.ops[0].rgb != g.rgb;
    bool shape = h.copy.valid && !same_rect(h.copy.area, area);
    if (!h.copy.valid || moved || ground || shape) {
        if (h.copy.valid)
            sc.held_rebuilds[moved ? 0 : shape ? 2 : 3]++;
        fill_level(ls, area, g.rgb);
        Rect owed;
        bool mok = true;
        draw_members(f, i, end, ls, area, src, sc, owed, mok);
        frame_group_copy(f, i, end, src, h.copy);
        h.level = sc.lent[0];
        h.owed = owed;
        h.ok = mok;
        h.serial = ++sc.held_serial;
        h.comp_valid = false;
        sc.held_builds++;
        sc.held_px += (uint64_t)(area.x1 - area.x0) * (area.y1 - area.y0);
        sc.lent_written[0] = true;
    } else {
        bool same = frame_group_hash(h.copy) == frame_group_hash(f, i, end, src) &&
                    frame_group_same(h.copy, f, i, end, src);
        if (!same || !h.owed.empty()) {
            Rect d = same ? Rect{} : frame_group_damage(h.copy, f, i, end, src);
            if (same_rect(d.intersect(area), area))
                sc.held_rebuilds[1]++;
            d = d.unite(h.owed).intersect(area);
            fill_level(ls, d, g.rgb);
            Rect owed;
            bool mok = true;
            draw_members(f, i, end, ls, d, src, sc, owed, mok);
            frame_group_copy(f, i, end, src, h.copy);
            h.owed = owed;
            h.ok = mok;
            h.serial = ++sc.held_serial;
            h.comp_owed = h.comp_owed.unite(d);
            sc.held_updates++;
            sc.held_px += d.empty() ? 0 : (uint64_t)(d.x1 - d.x0) * (d.y1 - d.y0);
            sc.lent_written[0] = sc.lent_written[0] || !d.empty();
        }
    }
    held_check(f, i, end, ls, src, sc);
    ok = ok && h.ok;
    const uint8_t* skip = pl && pl->cover ? sc.row_cover.data() : nullptr;
    auto copy_rows = [&](Surface from) {
        for (int y = r.y0; y < r.y1; y++)
            if (!skip || !skip[y])
                kern::copy_lines(t.s.px + t.s.index(r.x0, y), from.px + from.index(r.x0, y), r.x1 - r.x0);
    };
    const Op* n = end + 1 < f.n ? &f.ops[end + 1] : nullptr;
    Rect nc = n ? n->clip.intersect(kScreen) : Rect{};
    bool scrim_op = n && n->kind == OpKind::Fill && !n->layer && !n->over_of &&
                    same_rect(nc, g.clip.intersect(kScreen)) && same_rect(n->src.intersect(r), r);
    if (scrim_op) {
        sc.scrim_used = true;
        if (r.empty())
            return end + 1;
        size_t px_n = (size_t)kPortraitW * kPortraitH;
        bool lent = sc.lent_ok[1] && sc.lent[1].bytes >= plane_need();
        if (lent) {
            sc.windows_yield(1);
            sc.lent_used[1] = true;
        }
        if (!lent && sc.scrim.size() != px_n)
            sc.scrim.resize(px_n);
        Pix* store = lent ? static_cast<Pix*>(sc.lent[1].px) : sc.scrim.data();
        Surface cs = surface_of(store, kPortraitW, kPortraitH);
        FrameScratch::ScrimKey k{ls.px, g.layer, 0, n->rgb, n->a};
        bool comp_same = !lent || (h.comp.px == sc.lent[1].px && h.comp.gen == sc.lent[1].gen);
        bool valid = h.comp_valid && h.comp_key == k && h.comp_store == store && comp_same;
        if (!valid && h.comp_seen == k) {
            scrim(ls, cs, cs.rect(), n->rgb, n->a, false);
            sc.scrim_held = sc.scrim_seen = FrameScratch::ScrimKey{};
            h.comp_valid = true;
            h.comp_key = k;
            h.comp_store = store;
            h.comp = lent ? sc.lent[1] : FramePlane{};
            h.comp_serial = h.serial;
            h.comp_owed = {};
            sc.scrim_builds++;
            sc.lent_written[1] = sc.lent_written[1] || lent;
            valid = true;
        } else if (valid && h.comp_serial != h.serial) {
            if (!h.comp_owed.empty())
                scrim(ls, cs, h.comp_owed, n->rgb, n->a, false);
            h.comp_serial = h.serial;
            h.comp_owed = {};
            sc.lent_written[1] = sc.lent_written[1] || lent;
        } else if (valid) {
            sc.scrim_hits++;
        }
        h.comp_seen = k;
        if (valid) {
            copy_rows(cs);
        } else {
            for (int y = r.y0; y < r.y1;) {
                if (skip && skip[y]) {
                    y++;
                    continue;
                }
                int e = y + 1;
                while (e < r.y1 && !(skip && skip[e]))
                    e++;
                scrim(ls, t.s, Rect{r.x0, y, r.x1, e}, n->rgb, n->a, false);
                y = e;
            }
        }
        return end + 1;
    }
    copy_rows(ls);
    return end;
}

#ifndef FD_RESCUE
int turned_end(const Frame& f, int first, const Tgt& t)
{
    int i = first;
    if (t.m || t.s.w != kPortraitW || t.s.h != kPortraitH)
        return i;
    for (; i < f.n && turned(f.ops[i]); i++) {
        const Op &o = f.ops[i], &lead = f.ops[first];
        const Xform& xf = o.xf;
        bool px_whole = (xf.x & (kOne - 1)) == 0 && (xf.y & (kOne - 1)) == 0;
        if (o.over_of || xf.hom || xf.swivel || xf.d <= 0 || !xf.front() || xf.scale != kOne || !px_whole ||
            xf != lead.xf || o.src.x0 != lead.src.x0 || o.src.x1 != lead.src.x1 || !covers(o.clip, kScreen))
            break;
    }
    return i;
}

void turned_ground(const Frame& f, Canvas& c, const FrameSources& src, const Plan& pl, FrameScratch& sc, int first,
                   int end, bool inked)
{
    prof::Scope ps(prof::Ground);
    struct Run {
        int x0, x1;
        Pix v;
    };
    const Op& lead = f.ops[first];
    Surface d = c.surface();
    Rect clip = c.clip().intersect(d.rect()), all;
    int h = d.h;
    Pix g = LiveF::pack(f.ground);
    std::vector<Pix>& px = sc.row_g;
    std::vector<int16_t>& run = sc.col_q;
    px.assign((size_t)h, g);
    run.assign((size_t)h, 0);
    for (int i = first; i < end; i++) {
        const Op& o = f.ops[i];
        all = all.unite(o.src);
        for (int y = std::max(o.src.y0, 0); y < std::min(o.src.y1, h); y++) {
            uint32_t rgb = 0;
            int ra = 0;
            if (src.strip(o.layer, y, rgb, ra))
                px[(size_t)y] = tint_blend(g, LiveF::pack(rgb), ra * o.a / 256);
        }
    }
    for (size_t y = 1; y < (size_t)h; y++)
        run[y] = (int16_t)(run[y - 1] + (px[y] != px[y - 1]));
    int xa = d.w, xb = 0;
    turn_reach(lead.xf, all, clip, xa, xb);
    const TurnCol* cols = turn_of(sc, lead.xf, d.w, h, xa, xb);
    auto off = [&](int x) { return cols[x].n <= 0 || cols[x].src < lead.src.x0 || cols[x].src >= lead.src.x1; };
    while (xa < xb && off(xa))
        xa++;
    while (xa < xb && off(xb - 1))
        xb--;
    if (xa >= xb)
        xa = xb = clip.x1;
    auto row_at = [&](int x, int y) {
        const TurnCol& k = cols[x];
        int j = y - k.y0;
        return j < 0 ? -1 : j >= k.n ? h : (int)((k.acc + (uint32_t)j * k.step) >> kFxBits);
    };
    auto run_of = [&](int r) { return r < 0 || r >= h ? r : (int)run[(size_t)r]; };
    std::vector<Run> row;
    auto put = [&](int x0, int x1, Pix v) {
        if (x0 >= x1)
            return;
        if (!row.empty() && row.back().v == v)
            row.back().x1 = x1;
        else
            row.push_back({x0, x1, v});
    };
    for (int y = clip.y0; y < clip.y1; y++) {
        if (pl.cover && sc.row_cover[(size_t)y])
            continue;
        row.clear();
        put(clip.x0, xa, g);
        int last = xa < xb ? run_of(row_at(xb - 1, y)) : 0;
        for (int x = xa; x < xb;) {
            int r = row_at(x, y), at = run_of(r), e = xb;
            if (at != last) {
                int lo = x;
                e = xb - 1;
                while (e - lo > 1) {
                    int mid = (lo + e) / 2;
                    (run_of(row_at(mid, y)) == at ? lo : e) = mid;
                }
            }
            put(x, e, r < 0 || r >= h ? g : px[(size_t)r]);
            x = e;
        }
        put(xb, clip.x1, g);
        auto fill = [&](int x0, int x1, Pix v) {
            if (x0 < x1)
                kern::fill_lines(d.px + d.index(x0, y), v, x1 - x0);
        };
        if (inked) {
            int i0 = sc.inked.x0[(size_t)y], i1 = sc.inked.x1[(size_t)y];
            for (const Run& k : row)
                fill(k.v == g ? std::max(k.x0, i0) : k.x0, k.v == g ? std::min(k.x1, i1) : k.x1, k.v);
            continue;
        }
        auto wide = std::max_element(row.begin(), row.end(),
                                     [](const Run& p, const Run& q) { return p.x1 - p.x0 < q.x1 - q.x0; });
        if (wide == row.end())
            continue;
        fill(clip.x0, clip.x1, wide->v);
        for (const Run& k : row)
            if (k.v != wide->v)
                fill(k.x0, k.x1, k.v);
    }
}
#endif

constexpr int kDimBetween = 8;

int dim_after(const Frame& f, int i, int i1, const Tgt& t, fx dx, fx dy, Rect clip, const Plan* pl, Rect& mid)
{
    Rect r = clip.intersect(t.clip).intersect(t.s.rect());
    int j = i + 1;
    mid = Rect{};
    for (; j < i1; j++) {
        const Op& o = f.ops[j];
        if ((o.kind != OpKind::Quad && o.kind != OpKind::Fill) || o.over_of || j - i > kDimBetween)
            return -1;
        Rect b = shift(op_bounds(o), dx, dy).intersect(r);
        if (o.kind == OpKind::Fill && !o.layer && same_rect(b, r))
            break;
        mid = mid.unite(b);
    }
    if (t.m || r.empty() || j == i + 1 || j >= i1 || (mid.y1 - mid.y0) * 2 > r.y1 - r.y0)
        return -1;
    if (pl) {
        for (int k : {pl->l0, pl->b0, pl->k0, pl->m0, pl->q0, pl->v0})
            if (k > i && k <= j)
                return -1;
        for (int k = 0; k < pl->nw; k++)
            if (pl->w[k] > i && pl->w[k] <= j)
                return -1;
    }
    return j;
}

bool page_kept(FrameScratch& sc, const Op& q, const PaintedExt& e, const Tgt& t, const FrameSources& src)
{
    if (const FrameScratch::Window* w = sc.windows_on ? sc.window(q.layer) : nullptr)
        return w->n == t.s.h;
    Rect d;
    return slot_whole(sc, q, e, t, src, d) != nullptr;
}

bool laid_quad(const Frame& f, int i, const Op& q, const LayerRef& l, Tgt& t, Rect clip, const FrameSources& src,
               FrameScratch& sc)
{
    const Xform& xf = q.xf;
    bool turns = xf.angle != 0, px_whole = (xf.x & (kOne - 1)) == 0 && (xf.y & (kOne - 1)) == 0;
    if (!op_laid(f, i) || t.m || l.fmt != LayerFmt::Masked || !l.mask || !ground_keyed(l, f.ground) || !px_whole ||
        (turns && (xf.d <= 0 || !xf.front() || t.s.w != kPortraitW || t.s.h != kPortraitH))) {
        if (!sc.laid_said) {
            sc.laid_said = true;
            fprintf(stderr, "funeos: frame %s: op %d id %u layer %u does not go in one with the ground before it\n",
                    f.label, i, (unsigned)q.id, (unsigned)q.layer);
        }
        return false;
    }
    Rect s = q.src.intersect(Rect{l.ox, l.oy, l.ox + l.s.w, l.oy + l.s.h});
    Rect c = clip.intersect(t.clip).intersect(t.s.rect());
    if (s.empty() || c.empty() || q.a <= 0)
        return true;
    prof::Scope ps(prof::FrameQuad);
    Pix g = LiveF::pack(f.ground);
    std::vector<Pix> under((size_t)(s.y1 - s.y0), g);
    for (int y = s.y0; y < s.y1; y++) {
        uint32_t rgb = 0;
        int ra = 0;
        if (src.strip(f.ops[i - 1].layer, y, rgb, ra))
            under[(size_t)(y - s.y0)] = tint_blend(g, LiveF::pack(rgb), ra);
    }
    auto put = [&](int x, int y, int u, int v) {
        size_t at = l.s.index(u - l.ox, v - l.oy);
        Pix k = under[(size_t)(v - s.y0)];
        t.s.at(x, y) = LiveF::blend(g, l.mask[at] ? key_blend(k, l.s.px[at], l.mask[at], g, 256) : k, q.a);
    };
    if (!turns) {
        int tx = xf.x >> kFxBits, ty = xf.y >> kFxBits;
        Rect p = shift(s, xf.x, xf.y).intersect(c);
        for (int y = p.y0; y < p.y1; y++)
            for (int x = p.x0; x < p.x1; x++)
                put(x, y, x - tx, y - ty);
        return true;
    }
    int x0 = t.s.w, x1 = 0;
    turn_reach(xf, s, c, x0, x1);
    const TurnCol* cols = turn_of(sc, xf, t.s.w, t.s.h, x0, x1);
    for (int x = c.x0; x < c.x1; x++) {
        TurnCol k;
        if (!part_run(cols[x], s, 0, c, k))
            continue;
        uint32_t acc = k.acc;
        for (int y = k.y0; y < k.y0 + k.n; y++, acc += k.step)
            put(x, y, k.src, s.y0 + (int)(acc >> kFxBits));
    }
    return true;
}

void draw_range(const Frame& f, int i0, int i1, Tgt& t, fx dx, fx dy, Rect clip, const FrameSources& src,
                FrameScratch& sc, size_t used, int level, int first, bool& ok, const Plan* pl)
{
    for (int i = i0; i < i1; i++) {
        const Op& o = f.ops[i];
        if (o.kind == OpKind::Group && o.over_of)
            i = frame_group_end(f, i, i1);
        if (o.kind == OpKind::End || o.over_of || (kLaid && o.kind == OpKind::Strip && op_laid(f, i + 1)))
            continue;
        if (sc.plated && i == sc.plate_at) {
            const int end = frame_group_end(f, i, i1);
            const Op* q = o.a >= 256 && i == first && !t.m && end + 1 < i1 ? &f.ops[end + 1] : nullptr;
            const Pix* page = q ? plate_page(*q, src, sc) : nullptr;
            sc.veil_at = page ? plate_veil(f, end + 1, i1, clip.intersect(kScreen), sc, pl) : -1;
            const Op* veil = sc.veil_at >= 0 ? &f.ops[sc.veil_at] : nullptr;
            plate_put(o, t, clip, sc, i == first ? pl : nullptr, page, page ? q->a : 0, veil);
            sc.plate_pages += page != nullptr;
            sc.plate_veils += sc.veil_at >= 0;
            ok = ok && sc.plate->ok;
            i = page ? end + 1 : end;
            continue;
        }
        if (sc.plated && i == sc.veil_at) {
            veil_rest(o, t, clip, sc);
            continue;
        }
        if (pl && i == pl->pan.menu
#ifdef FD_RESCUE
            && cut_path(o)
#endif
        ) {
            pan_draw(f, pl->pan, t, sc);
            i = pl->pan.end - 1;
            continue;
        }
        if (pl && i == pl->v0
#ifdef FD_RESCUE
            && cut_path(o)
#endif
        ) {
            prof::Scope pw(prof::FrameRows);
            Rect r = clip.intersect(t.clip).intersect(t.s.rect());
            if (!sc.mv_rows)
                sc.mv_rows = std::make_unique<CoverRows>();
            CoverRows& cr = *sc.mv_rows;
            cr.keep = sc.mv_keep;
            cover_rows_begin(cr, t.s, r);
            bool veil = false;
            auto ink = [&](uint32_t rgb) {
                const Op& v = f.ops[pl->vf >= 0 ? pl->vf : pl->v0];
                return veil ? LiveF::unpack(LiveF::blend(LiveF::pack(rgb), LiveF::pack(v.rgb), v.a)) : rgb;
            };
            for (int k = pl->vb; k < pl->v1; k++) {
                const Op& q = f.ops[k];
                if (q.kind == OpKind::Fill) {
                    cover_rows_fill(cr, q.src.intersect(q.clip).intersect(r), ink(q.rgb), q.a);
                    continue;
                }
                Rect gk = (q.xf.hom ? q.clip : geom(q)).intersect(r);
                LayerRef lr;
                if (gk.empty())
                    continue;
                if (!src.layer(q.layer, lr)) {
                    ok = false;
                    continue;
                }
                Rect s = q.src.intersect(Rect{lr.ox, lr.oy, lr.ox + lr.s.w, lr.oy + lr.s.h});
                Rect p{s.x0 - lr.ox, s.y0 - lr.oy, s.x1 - lr.ox, s.y1 - lr.oy};
                fx tx = q.xf.x + q.xf.scale * lr.ox, ty = q.xf.y + q.xf.scale * lr.oy;
                bool smooth = q.sample == Sample::Linear, grid = smooth && lr.blurred;
                sc.mv_used = sc.mv_used || smooth;
                cr.exact = lr.crisp;
                double h[9];
                if (q.xf.hom && affine_h(q, lr, h)) {
                    const Op* v = pl->vf >= 0 && k + 1 >= pl->vs ? &f.ops[pl->vf] : nullptr;
                    if (k == pl->v0)
                        cover_rows_affine(cr, lr.s, p, gk, h, q.rgb, q.a, tone_of(q, sc), smooth, lr.gen, q.area,
                                          grid);
                    else if (grid && !toned(q) && same_rect(p, lr.s.rect()) && same_rect(q.clip.intersect(r), r) &&
                             cover_rows_blend(cr, lr.s, h, q.a, v ? v->rgb : 0, v ? v->a : 0)) {
                        veil = v != nullptr;
                        continue;
                    } else if (!smooth || grid || affine_smooth(h, q.area))
                        cover_rows_over(cr, lr.s, p, gk, h, q.a, tone_of(q, sc), smooth, q.area, grid);
                    else
                        cover_rows_hom(cr, lr.s, p, gk, h, q.a, !smooth, tone_of(q, sc));
                } else if (k == pl->v0) {
                    cr.keep = cr.keep && !(grid && k + 1 < pl->v1 && level_twin(q, f.ops[k + 1], src));
                    cover_rows_copy(cr, lr.s, p, gk, q.xf.scale, tx, ty, q.rgb, q.a, tone_of(q, sc), smooth, lr.gen,
                                    q.area);
                } else if (mix_quad(q, lr) || page_mix(q, lr))
                    cover_rows_mix(cr, lr.s, p, gk, q.xf.scale, tx, ty, q.a, smooth, tone_of(q, sc), q.area);
                else
                    cover_rows_add(cr, lr.s, lr.mask, p, gk, q.xf.scale, tx, ty, ink(q.rgb), q.a, !q.rest, lr.runs,
                                   lr.dither, smooth);
            }
            const Op* fl = pl->vf >= 0 && !veil ? &f.ops[pl->vf] : nullptr;
            Rect fr = fl ? fl->src.intersect(fl->clip).intersect(r) : Rect{};
            Surface out{};
            int ke = pl->vf >= 0 ? pl->vf + 1 : pl->v1;
            while (ke < i1 && f.ops[ke].kind == OpKind::End)
                ke++;
            if (ke == i1 && i1 == f.n)
                out = sc.rows_out;
            for (int y = r.y0; y < r.y1; y++) {
                Pix* row = cover_rows_draw(cr, y);
                if (y >= fr.y0 && y < fr.y1) {
                    Canvas rc(Surface{row, t.s.w, t.s.w, 1});
                    rc.blend(Rect{fr.x0, 0, fr.x1, 1}, fl->rgb, fl->a);
                }
                cover_rows_put(cr, y);
                if (out.px)
                    stream_px(out.row(y) + r.x0, row + r.x0, r.x1 - r.x0);
            }
            if (out.px)
                sc.rows_done = r;
            sc.mv_runs++;
            sc.mv_folds += pl->vf >= 0;
            i = pl->vf >= 0 ? pl->vf : pl->v1 - 1;
            continue;
        }
        if (pl && i == pl->m0
#ifdef FD_RESCUE
            && cut_path(o)
#endif
        ) {
            prof::Scope pm(prof::FrameMix);
            Canvas c(t.s, t.m);
            c.set_clip(t.clip);
            Rect rs[kMixRects];
            int nr = 0;
            if (pl->mix_n >= 0)
                for (int k = 0; k < pl->mix_n; k++)
                    rs[nr++] = pl->mix_r[k].intersect(clip);
            else
                rs[nr++] = clip;
            backdrop_mix(c, rs, nr, pl->mix);
            for (int k = 0; k < nr; k++) {
                Rect q = rs[k].intersect(t.clip);
                if (!q.empty())
                    sc.mix_px += (uint64_t)(q.x1 - q.x0) * (uint64_t)(q.y1 - q.y0);
            }
            sc.mix_runs++;
            i = pl->m1 - 1;
            continue;
        }
        if (pl && i == pl->q0) {
            prof::Scope pr(prof::FrameRun);
            run_draw(*pl, f, t, sc);
            i = pl->q1 - 1;
            continue;
        }
        Rect oc = shift(o.clip, dx, dy).intersect(clip);
        int wk = 0;
        while (pl && wk < pl->nw && pl->w[wk] != i)
            wk++;
        if (pl && wk < pl->nw) {
            prof::Scope pw(prof::FrameRows);
            for (Rect r : {Rect{kNoClip.x0, kNoClip.y0, kNoClip.x1, pl->wy0[wk]},
                           Rect{kNoClip.x0, pl->wy1[wk], kNoClip.x1, kNoClip.y1}})
                if (!oc.intersect(r).empty())
                    quad_rows(f, o, t, oc.intersect(r), src, sc, ok, nullptr);
            continue;
        }
        if (o.kind == OpKind::Group
#ifdef FD_RESCUE
            && cut_path(o)
#endif
        ) {
            prof::Scope pg(prof::FrameGroup);
            int end = frame_group_end(f, i, i1);
            if (level == 0 && i == first && dx == 0 && dy == 0 && frame_group_keyed(o)) {
                int next = held_page(f, i, end, t, oc, src, sc, ok, pl, used);
                if (next >= 0) {
                    i = next;
                    continue;
                }
            }
            bool flat = in_place(o, level);
            Op q = group_quad(o, dx, dy);
            Rect whole = flat ? Rect{} : group_area(f, q, i, end, oc, level);
            size_t need = area_bytes(whole);
            if (flat || used + need > kScratchCap) {
                ok = ok && flat;
                draw_range(f, i + 1, end, t, dx + o.xf.x, dy + o.xf.y, oc, src, sc, used, level, -1, ok, nullptr);
            } else if (!need) {
                ok = false;
            } else {
                ok = false;
                FrameScratch::Level& lv = sc.lv[level];
                int w = whole.x1 - whole.x0, h = whole.y1 - whole.y0;
                lv.px.assign((size_t)w * h, Pix{});
                lv.m.assign((size_t)w * h, 0);
                Surface s = surface_of(lv.px.data(), w, h);
                Rect seen = whole.intersect(preimage(q, oc.intersect(t.clip).intersect(t.s.rect())));
                Rect local{seen.x0 - whole.x0, seen.y0 - whole.y0, seen.x1 - whole.x0, seen.y1 - whole.y0};
                Tgt st{s, lv.m.data(), local};
                if (!seen.empty())
                    draw_range(f, i + 1, end, st, fx_int(-whole.x0), fx_int(-whole.y0), s.rect(), src, sc,
                               used + need, level + 1, -1, ok, nullptr);
                LayerRef lr{s, lv.m.data(), 0, LayerFmt::Masked, whole.x0, whole.y0};
                q.src = whole;
                quad_px(q, lr, t, oc, tone_of(q, sc));
            }
            i = end;
            continue;
        }
        if (pl && pl->fuse && i == pl->l0
#ifdef FD_RESCUE
            && cut_path(o)
#endif
        ) {
            prof::Scope pw(prof::FrameRows);
            rows_draw(f, pl->l0, pl->l1, t, clip, src, sc, ok, sc.row_fuse);
            fuse_draw(*pl, f, t, clip, src, sc, ok);
            i = pl->l1 - 1;
            continue;
        }
        if (pl && pl->fuse && i == pl->b0
#ifdef FD_RESCUE
            && cut_path(o)
#endif
        ) {
            prof::Scope pw(prof::FrameRows);
            rows_draw(f, pl->b0, pl->b1, t, clip, src, sc, ok, sc.row_fuse);
            i = pl->b1 - 1;
            continue;
        }
        if (pl && pl->under && i == pl->k0
#ifdef FD_RESCUE
            && cut_path(o)
#endif
        ) {
            prof::Scope pw(prof::FrameRows);
            Band b{sc.row_g.data(), pl->own ? sc.row_fill.data() : nullptr};
            for (int j = pl->k0; j < pl->k1; j++)
                quad_rows(f, f.ops[j], t, f.ops[j].clip.intersect(clip), src, sc, ok, &b);
            i = pl->k1 - 1;
            continue;
        }
        if (o.kind == OpKind::Quad) {
            LayerRef lr;
            PaintedExt e;
            Op q = o;
            q.xf.x += dx;
            q.xf.y += dy;
            if (kLaid && o.under) {
                ok = src.layer(o.layer, lr) && laid_quad(f, i, q, lr, t, oc, src, sc) && ok;
                continue;
            }
            if (!src.layer(o.layer, lr)) {
                Rect mid;
                int dim = i == first ? dim_after(f, i, i1, t, dx, dy, clip, pl, mid) : -1;
                if (dim > 0 && src.extent_at(o.layer, o.version, e) && page_kept(sc, q, e, t, src)) {
                    Op n = f.ops[dim];
                    n.src = shift(n.src, dx, dy);
                    Rect nc = shift(n.clip, dx, dy).intersect(clip);
                    for (Rect b : {Rect{kNoClip.x0, kNoClip.y0, kNoClip.x1, mid.y0},
                                   Rect{kNoClip.x0, mid.y1, kNoClip.x1, kNoClip.y1}}) {
                        if (oc.intersect(b).intersect(t.clip).intersect(t.s.rect()).empty())
                            continue;
                        prof::Scope pp(prof::FramePainted);
                        bool fused = false;
                        Painted p = painted_quad(f, true, q, e, t, oc.intersect(b), src, sc, &n, nc.intersect(b), pl,
                                                 fused);
                        ok = ok && p == Painted::Done;
                        if (p == Painted::Owed)
                            sc.owed.set((size_t)i);
                        if (fused)
                            continue;
                        Canvas c(t.s, t.m);
                        c.set_clip(nc.intersect(b).intersect(t.clip));
                        c.blend(n.src, n.rgb, n.a);
                    }
                    draw_range(f, i, dim + 1, t, dx, dy,
                               clip.intersect(Rect{kNoClip.x0, mid.y0, kNoClip.x1, mid.y1}), src, sc, used, level, -1,
                               ok, nullptr);
                    i = dim;
                    continue;
                }
                prof::Scope pp(prof::FramePainted);
                bool fused = false, next = i == first && i + 1 < i1;
                Op n = next ? f.ops[i + 1] : Op{};
                n.src = shift(n.src, dx, dy);
                Rect nc = shift(n.clip, dx, dy).intersect(clip);
                Painted r =
                    src.extent_at(o.layer, o.version, e)
                        ? painted_quad(f, i == first, q, e, t, oc, src, sc, next ? &n : nullptr, nc, pl, fused)
                        : Painted::Gone;
                ok = ok && r == Painted::Done;
                if (r == Painted::Owed)
                    sc.owed.set((size_t)i);
                if (r == Painted::Gone && pl && pl->painted && i == first) {
                    Canvas g(t.s, t.m);
                    g.ground(t.clip.intersect(t.s.rect()), f.ground);
                }
                i += fused;
                continue;
            }
            if (i == first && i + 1 < i1 &&
                page_scrim(f, q, lr, f.ops[i + 1], t, oc, shift(f.ops[i + 1].clip, dx, dy).intersect(clip), dx, dy,
                           src, sc, pl)) {
                i++;
                continue;
            }
            prof::Scope pq(q.blend == Blend::Copy && q.a >= 256 ? prof::FrameCopy : prof::FrameBlend);
            const ColSpan* skip = pl && i == first
#ifdef FD_RESCUE
                                  && false
#endif
                                      ? cover_of(f, i, q, lr, t, src, sc)
                                      : nullptr;
            bool bare = pl && pl->bare && bare_under(f, first, i, lr);
            if (run_quad(f, i == first, q, lr, t, oc, sc, nullptr, skip, bare))
                continue;
            ok = false;
            if (lr.fmt != LayerFmt::Mip)
                quad_px(q, lr, t, oc, tone_of(q, sc));
            continue;
        }
        Rect r = shift(o.src, dx, dy);
        Canvas c(t.s, t.m);
        if (o.kind == OpKind::Paint
#ifdef FD_RESCUE
            && cut_path(o)
#endif
        ) {
            prof::Scope pp(prof::FramePaint);
            Op q = o;
            q.xf.x += dx;
            q.xf.y += dy;
            q.src = r;
            q.clip = oc;
            c.set_clip(r.intersect(oc).intersect(t.clip));
            ok = src.paint(q, c) && ok;
            continue;
        }
        c.set_clip(oc.intersect(t.clip));
        if (o.kind == OpKind::Fill && o.layer
#ifdef FD_RESCUE
            && cut_path(o)
#endif
        ) {
            prof::Scope pf(prof::FrameFill);
            const Rect* rs = nullptr;
            int nr = 0;
            if (!src.rects(o.layer, rs, nr)) {
                ok = false;
                continue;
            }
            for (int k = 0; k < nr; k++)
                c.blend(shift(rs[k], dx, dy).intersect(r), o.rgb, o.a);
            continue;
        }
        if (o.kind == OpKind::Fill) {
            prof::Scope pf(prof::FrameFill);
            c.blend(r, o.rgb, o.a);
            continue;
        }
#ifdef FD_RESCUE
        cut_path(o);
        continue;
#else
        if (turned(o)) {
            if (first >= 0 && i < turned_end(f, first, t))
                continue;
            ok = false;
            if (!sc.strip_said) {
                sc.strip_said = true;
                fprintf(stderr, "funeos: frame strip unread: op %d id %u turns and is not the ground\n", i,
                        (unsigned)o.id);
            }
            continue;
        }
#endif
        Rect p = r.intersect(c.clip());
        bool lead = pl && i < pl->lead, fused = lead && pl->fuse, owned = lead && pl->own;
        if (lead && pl->fold)
            continue;
        prof::Scope ps(prof::FrameStrip);
        for (int y = p.y0; y < p.y1; y++) {
            uint32_t rgb = 0;
            int ra = 0;
            if ((fused && sc.row_fuse[(size_t)y]) || !src.strip(o.layer, y - r.y0, rgb, ra))
                continue;
            if (owned && sc.row_under[(size_t)y] == 2) {
                c.blend(Rect{r.x0, y, std::min(r.x1, pl->ox0), y + 1}, rgb, ra * o.a / 256);
                c.blend(Rect{std::max(r.x0, pl->ox1), y, r.x1, y + 1}, rgb, ra * o.a / 256);
                continue;
            }
            c.blend(Rect{r.x0, y, r.x1, y + 1}, rgb, ra * o.a / 256);
        }
    }
}

void ground_rows(const Frame& f, Canvas& c, const FrameSources& src, Plan& pl, FrameScratch& sc, int first, bool inked)
{
    if (!pl.ground)
        return;
#ifndef FD_RESCUE
    if (int end = turned_end(f, first, Tgt{c.surface(), c.mask(), c.clip()}); end > first) {
        turned_ground(f, c, src, pl, sc, first, end, inked);
        return;
    }
#endif
    Rect clip = c.clip();
    int strips[Frame::kOps], n = 0, depth = 0;
    for (int i = pl.fold ? pl.lead : 0; i < f.n; i++) {
        const Op& o = f.ops[i];
        if (o.kind == OpKind::Group)
            depth++;
        else if (o.kind == OpKind::End)
            depth -= depth > 0;
        else if (depth == 0 && o.kind == OpKind::Strip && o.a >= 256 && !o.over_of && !turned(o) &&
                 !(kLaid && op_laid(f, i + 1))) {
            Rect p = o.src.intersect(o.clip).intersect(kScreen).intersect(clip);
            if (!p.empty() && p.x0 <= clip.x0 && p.x1 >= clip.x1)
                strips[n++] = i;
        }
    }
    pl.bare = !n && !pl.cover && !pl.fuse && !pl.own && !pl.cols && !pl.fold;
    auto covered = [&](int y) {
        for (int k = 0; k < n; k++) {
            const Op& o = f.ops[strips[k]];
            Rect p = o.src.intersect(o.clip).intersect(kScreen).intersect(clip);
            uint32_t rgb = 0;
            int ra = 0;
            if (y >= p.y0 && y < p.y1 && src.strip(o.layer, y - o.src.y0, rgb, ra) && ra * o.a / 256 >= 256)
                return true;
        }
        return false;
    };
    auto state = [&](int y) {
        if ((n && covered(y)) || (pl.cover && sc.row_cover[(size_t)y]) || (pl.fuse && sc.row_fuse[(size_t)y]))
            return 0;
        return pl.own && sc.row_under[(size_t)y] == 2 ? 2 : 1;
    };
    auto cut = [&](int x, bool span) {
        return (pl.cols && sc.col_q[(size_t)x] >= 0) || (span && x >= pl.ox0 && x < pl.ox1);
    };
    for (int y = clip.y0; y < clip.y1;) {
        int s = state(y), e = y + 1;
        while (e < clip.y1 && state(e) == s)
            e++;
        if (s && pl.fold)
            sc.fold_rows += (uint32_t)(e - y);
        for (int x = clip.x0; s && x < clip.x1;) {
            if (cut(x, s == 2)) {
                x++;
                continue;
            }
            int k = x + 1;
            while (k < clip.x1 && !cut(k, s == 2))
                k++;
            if (pl.fold) {
                prof::Scope ps(prof::Ground);
                Surface d = c.surface();
                for (int r = y; r < e; r++)
                    kern::fill_lines(d.px + d.index(x, r), strip_row(f, src, first, pl.lead, clip, r), k - x);
            } else if (inked) {
                prof::Scope ps(prof::Ground);
                Surface d = c.surface();
                Pix g = LiveF::pack(f.ground);
                for (int r = y; r < e; r++) {
                    int a = std::max(x, (int)sc.inked.x0[(size_t)r]), b = std::min(k, (int)sc.inked.x1[(size_t)r]);
                    if (a < b)
                        kern::fill_lines(d.px + d.index(a, r), g, b - a);
                }
            } else {
                c.ground(Rect{x, y, k, e}, f.ground);
            }
            x = k;
        }
        y = e;
    }
}

void owned_ground(const Frame& f, Tgt& t, const Plan& pl, const FrameScratch& sc)
{
    if (!pl.cols || !pl.ground)
        return;
    prof::Scope ps(prof::Ground);
    Rect c = t.clip.intersect(t.s.rect());
    Pix g = LiveF::pack(f.ground);
    for (int x = c.x0; x < c.x1; x++) {
        if (sc.col_q[(size_t)x] < 0)
            continue;
        int y0 = sc.col_y0[(size_t)x], y1 = sc.col_y1[(size_t)x];
        for (int y = c.y0; y < y0; y++)
            t.s.at(x, y) = g;
        for (int y = std::max(y1, c.y0); y < c.y1; y++)
            t.s.at(x, y) = g;
    }
}

}

bool window_kind(const PaintedExt& e) { return !e.nowindow && (e.bind == PaintedBind::Band || e.hold || e.resident); }

bool window_extent(FrameScratch& sc, FrameScratch::Window& w, const PaintedExt& e)
{
    if (w.gen != e.gen || w.opaque != e.opaque || w.r.x0 != e.r.x0 || w.r.x1 != e.r.x1 || w.n > e.r.y1 - e.r.y0)
        return false;
    w.cols = w.bands && w.opaque && e.cols;
    if (same_rect(w.r, e.r))
        return true;
    w.r = e.r;
    int y0 = std::clamp(w.y0, e.r.y0, e.r.y1 - w.n);
    return y0 == w.y0 || window_move(sc, w, Rect{w.r.x0, y0, w.r.x1, y0 + w.n});
}

FrameScratch::Window* window_place(FrameScratch& sc, uint16_t layer, const PaintedExt& e, int y0, int n, bool own,
                                   bool frame)
{
    int width = e.r.x1 - e.r.x0;
    if (width <= 0 || n <= 0 || sc.window(layer))
        return nullptr;
    size_t need = (size_t)width * (size_t)n;
    FrameScratch::Window w;
    w.layer = layer;
    w.r = e.r;
    w.gen = e.gen;
    w.version = e.version;
    w.epoch = e.epoch;
    w.opaque = e.opaque;
    w.bands = e.bands && n == e.r.y1 - e.r.y0;
    w.cols = w.bands && w.opaque && e.cols;
    w.c0 = e.r.x0;
    w.c1 = e.r.x1;
    w.y0 = w.p0 = y0;
    w.n = n;
    w.p1 = y0 + n;
    if (own) {
        w.place = FrameScratch::kOwnPlace;
        if (sc.spares(layer) && sc.spare_px.capacity()) {
            w.px.swap(sc.spare_px);
            w.m.swap(sc.spare_m);
            if (w.px.capacity() < need || (!e.opaque && w.m.capacity() < need)) {
                std::vector<Pix>().swap(w.px);
                std::vector<uint8_t>().swap(w.m);
            } else {
                w.f0 = y0;
                w.f1 = y0 + n;
            }
        }
        w.px.resize(need);
        if (!e.opaque)
            w.m.resize(need);
    } else {
        for (int p : {2, 0, 1}) {
            const FramePlane& l = sc.lent[p];
            if (!l.px || (!l.mask && !e.opaque) || sc.lent_used[p] || (frame && !sc.lent_ok[p]))
                continue;
            size_t end = 0;
            for (const FrameScratch::Window& o : sc.windows)
                if (o.place == p)
                    end = std::max(end, o.at + (size_t)(o.r.x1 - o.r.x0) * (size_t)o.n);
            if (end + need <= (e.opaque ? l.bytes / sizeof(Pix) : std::min(l.bytes / sizeof(Pix), l.mask_bytes))) {
                w.place = p;
                w.at = end;
                break;
            }
        }
        if (w.place < 0)
            return nullptr;
        plane_take(sc, w.place);
    }
    sc.windows.push_back(std::move(w));
    return &sc.windows.back();
}

namespace {

void window_sync(FrameScratch::Window& w, const FrameSources& src, uint32_t version, uint32_t epoch)
{
    if (version == w.version && epoch == w.epoch)
        return;
    Rect d, parts[DamageLog::kParts];
    int end = w.y0 + w.n, k = -1;
    if (w.bands && epoch == w.epoch)
        k = src.damage_bands(w.layer, w.version, version, parts, DamageLog::kParts);
    bool known = k < 0 && epoch == w.epoch && src.damage(w.layer, w.version, version, d);
    if (k < 0)
        owe_rows(w, known ? std::max(d.y0, w.y0) : w.y0, known ? std::min(d.y1, end) : end);
    for (int i = 0; i < k; i++)
        owe_part(w, parts[i]);
    owe_rows(w, w.o0, w.o1);
    w.o0 = w.o1 = w.tries = 0;
    w.version = version;
    w.epoch = epoch;
}

Painted window_rows(FrameScratch& sc, FrameScratch::Window& w, const FrameSources& src, int y0, int y1)
{
    int width = w.r.x1 - w.r.x0, done = y1 - y0;
    size_t off = (size_t)(y0 - w.y0) * (size_t)width, n = (size_t)done * (size_t)width;
    Pix* px = window_px(sc, w) + off;
    uint8_t* m = window_mask(sc, w);
    if (!w.opaque)
        std::fill_n(px, n, Pix{});
    if (m) {
        m += off;
        std::fill_n(m, n, 0);
    }
    Surface ws = surface_of(px, width, done);
    Canvas c(ws, m);
    bool part = w.cols && w.opaque && w.f0 >= w.f1 && (w.c0 > w.r.x0 || w.c1 < w.r.x1);
    if (part)
        c.set_bound(Rect{w.c0 - w.r.x0, 0, w.c1 - w.r.x0, done});
    Painted r = src.content(w.layer, w.version, c, -w.r.x0, -y0, 256);
    int g = std::min(done, w.gain);
    w.gain -= g;
    sc.win_gained += (uint32_t)g;
    sc.win_repainted += (uint32_t)(done - g);
    if (r == Painted::Owed) {
        bool owed = w.o0 < w.o1;
        w.o0 = owed ? std::min(w.o0, y0) : y0;
        w.o1 = owed ? std::max(w.o1, y1) : y1;
    } else if (r == Painted::Done && !part && w.o0 < w.o1) {
        if (y0 <= w.o0 && y1 > w.o0)
            w.o0 = std::min(y1, w.o1);
        else if (y0 < w.o1 && y1 >= w.o1)
            w.o1 = y0;
        if (w.o0 >= w.o1)
            w.o0 = w.o1 = 0;
    }
    if (y0 == w.p0)
        w.p0 = y1;
    else
        w.p1 = y0;
    foreign_wrote(w, y0, y1);
    if (w.p0 >= w.p1)
        band_next(w);
    window_wrote(sc, w);
    return r;
}

Painted window_show(FrameScratch& sc, FrameScratch::Window& w, const FrameSources& src, uint32_t version,
                    uint32_t epoch, Rect s, int ahead)
{
    bool lead = w.drawn != sc.win_frame;
    window_sync(w, src, version, epoch);
    if (lead && w.p0 >= w.p1) {
        owe_rows(w, w.o0, w.o1);
        w.o0 = w.o1 = 0;
    }
    Painted out = Painted::Done;
    int more = lead ? ahead : 0;
    while (out != Painted::Gone && w.p0 < w.p1) {
        int y0 = std::max(s.y0, w.p0), y1 = std::min(s.y1, w.p1);
        bool shown = y0 < y1;
        if (w.bn || (shown && y0 > w.p0 && y1 < w.p1)) {
            y0 = w.p0;
            y1 = w.p1;
        } else if (shown ? y0 == w.p0 : w.p0 >= s.y1) {
            y0 = w.p0;
            y1 = std::min(w.p1, (shown ? y1 : y0) + more);
        } else {
            y1 = w.p1;
            y0 = std::max(w.p0, (shown ? y0 : y1) - more);
        }
        if (y0 >= y1)
            break;
        Painted r = window_rows(sc, w, src, y0, y1);
        out = r == Painted::Done ? out : r;
        more = 0;
    }
    return out == Painted::Done && w.o0 < w.o1 ? Painted::Owed : out;
}

}

Painted window_paint(FrameScratch& sc, FrameScratch::Window& w, const FrameSources& src, uint32_t version,
                     uint32_t epoch, int rows)
{
    window_sync(w, src, version, epoch);
    if (w.p0 >= w.p1)
        return Painted::Done;
    return window_rows(sc, w, src, w.p0, rows >= w.p1 - w.p0 ? w.p1 : w.p0 + rows);
}

Painted window_need(FrameScratch& sc, FrameScratch::Window& w, const FrameSources& src, const PaintedExt& e, int y0,
                    int y1)
{
    Rect s{e.r.x0, std::max(y0, w.y0), e.r.x1, std::min(y1, w.y0 + w.n)};
    return s.empty() ? Painted::Done : window_show(sc, w, src, e.version, e.epoch, s, 0);
}

bool window_retry(FrameScratch::Window& w)
{
    if (w.o0 >= w.o1 || w.tries >= kWindowTries)
        return false;
    owe_rows(w, w.o0, w.o1);
    w.o0 = w.o1 = 0;
    w.tries++;
    return true;
}

bool window_owes(const FrameScratch::Window& w) { return w.p0 < w.p1 || (w.o0 < w.o1 && w.tries < kWindowTries); }

bool Op::same(const Op& o) const
{
    return kind == o.kind && id == o.id && layer == o.layer && same_rect(src, o.src) && same_rect(bounds, o.bounds) &&
           xf == o.xf && a == o.a && same_rect(clip, o.clip) && sample == o.sample && blend == o.blend &&
           rgb == o.rgb && gain == o.gain && lift == o.lift && post_a == o.post_a && post_v == o.post_v &&
           frozen == o.frozen && part == o.part && rest == o.rest && join == o.join && copy == o.copy &&
           known == o.known && under == o.under && covers == o.covers && cut == o.cut && level == o.level &&
           area == o.area && over_of == o.over_of && stand == o.stand && seam == o.seam &&
           solid == o.solid && luma == o.luma && stands == o.stands && rims == o.rims && turn == o.turn &&
           smooth == o.smooth && soft == o.soft && veil == o.veil && pane == o.pane && bare == o.bare &&
           plate == o.plate && lit == o.lit && sung == o.sung && own == o.own && own_a == o.own_a && way == o.way &&
           inner == o.inner && ox == o.ox && oy == o.oy && grain == o.grain;
}

Rect op_bounds(const Op& o) { return o.bounds.empty() ? geom(o) : o.bounds; }

bool op_laid(const Frame& f, int i)
{
    if (!kLaid || i < 1 || i >= f.n || !f.ops[i].under)
        return false;
    const Op &q = f.ops[i], &g = f.ops[i - 1];
    const Xform& xf = q.xf;
    return q.kind == OpKind::Quad && g.kind == OpKind::Strip && same_rect(q.src, g.src) &&
           same_rect(q.clip, g.clip) && xf == g.xf && q.a == g.a && q.blend == Blend::Over &&
           q.sample == Sample::Nearest && !q.copy && !q.known && !toned(q) && !xf.hom && !xf.swivel &&
           xf.scale == kOne && (xf.angle != 0 || xf.still());
}

bool frame_over_scratch(const Frame& f) { return over_scratch(f, 0, f.n, 0, 0, kScreen, 0, 0); }

namespace {

template <class V> void drop_pages(V& v)
{
    page_drop(v.data(), v.capacity() * sizeof(v[0]));
    v.clear();
}

}

size_t FrameScratch::bytes() const
{
    size_t n = (work.capacity() + rest.capacity() + solid.capacity() + leave_walk.capacity() + leave_cur.capacity() +
                part_base.capacity()) *
                   sizeof(TurnCol) +
               leave_idx.capacity() + part_rows.r16.capacity() * sizeof(PartRow<uint16_t>) +
               part_rows.r32.capacity() * sizeof(PartRow<uint32_t>) +
               (map_x.capacity() + map_y.capacity() + map2_x.capacity() + map2_y.capacity() + lane_at.capacity() +
                over_x.capacity() + over_y.capacity()) *
                   sizeof(int) +
               scrim.capacity() * sizeof(Pix) + scrim_rows.capacity() + skip.capacity() * sizeof(ColSpan);
    for (const KeptRows& k : rows)
        n += k.rows.capacity() * sizeof(WarpRow);
    for (const KeptTurn& k : turns)
        n += k.cols.capacity() * sizeof(TurnCol);
    for (const Level& l : lv)
        n += l.px.size() * sizeof(Pix) + l.m.size();
    n += twin.px.size() * sizeof(Pix) + twin.m.size();
    n += quad.px.size() * sizeof(Pix) + quad.m.size();
    n += kept_bytes() + window_bytes();
    n += (held ? sizeof(HeldGroup) : 0) + veil.capacity() + taps.capacity() * sizeof(TurnTap);
    if (plate)
        n += sizeof(HeldPlate) + (plate->px[0].capacity() + plate->px[1].capacity()) * sizeof(Pix) + plate->sc.bytes();
    if (mip)
        n += mip->cols.capacity() * sizeof(MipCol) + mip->runs.capacity() * sizeof(MipRun) +
             mip->idx.capacity() * sizeof(int) + mip->step.capacity() * sizeof(MipStep) +
             (mip->tap.capacity() + mip->first.capacity()) * sizeof(int16_t);
    if (lin)
        n += lin->bytes();
    if (mv_rows)
        n += mv_rows->bytes();
    if (mv_off)
        n += mv_off->bytes();
    if (fresh)
        n += fresh->bytes();
    if (flat)
        n += flat->bytes();
    for (const auto* v : {&inked.x0, &inked.x1, &inked.w0, &inked.w1})
        n += v->capacity() * sizeof(int16_t);
    n += table_bytes(*this) + stale.capacity() * sizeof(stale[0]) +
         (row_cover.capacity() + row_fuse.capacity() + row_under.capacity() + row_fill.capacity() + row_k.capacity()) +
         row_g.capacity() * sizeof(Pix) +
         (col_q.capacity() + col_y0.capacity() + col_y1.capacity()) * sizeof(int16_t);
    return n;
}

size_t FrameScratch::kept_bytes() const
{
    size_t n = 0;
    for (const CopySlot& s : copy_slots)
        n += (s.px.capacity() + s.under.capacity()) * sizeof(Pix) + s.m.capacity();
    for (const CopySlot& s : fade_slots)
        n += (s.px.capacity() + s.under.capacity()) * sizeof(Pix) + s.m.capacity();
    return n;
}

void FrameScratch::release(bool keep_plate)
{
    for (Level& l : lv) {
        drop_pages(l.px);
        drop_pages(l.m);
    }
    drop_pages(twin.px);
    drop_pages(twin.m);
    drop_pages(quad.px);
    drop_pages(quad.m);
    for (CopySlot& s : copy_slots) {
        CopyKey k;
        k.layer = s.key.layer;
        k.op = s.key.op;
        if (s.secret)
            copy_wipe(s);
        s = CopySlot{};
        s.key = k;
    }
    for (CopySlot& s : fade_slots) {
        if (s.secret)
            copy_wipe(s);
        s.key = CopyKey{};
        s.ok = s.secret = false;
    }
    win_dropped += (uint32_t)windows.size();
    std::vector<Window>().swap(windows);
    spare_windows(0, 0);
    held.reset();
    if (!keep_plate)
        plate.reset();
    for (KeptRows& k : rows)
        k = {};
    for (KeptTurn& k : turns)
        k = {};
    std::vector<TurnCol>().swap(work);
    std::vector<TurnCol>().swap(rest);
    std::vector<TurnCol>().swap(solid);
    std::vector<TurnCol>().swap(part_base);
    std::vector<PartRow<uint16_t>>().swap(part_rows.r16);
    std::vector<PartRow<uint32_t>>().swap(part_rows.r32);
    std::vector<ColSpan>().swap(skip);
    std::vector<TurnTap>().swap(taps);
    std::vector<int>().swap(map_x);
    std::vector<int>().swap(map_y);
    std::vector<int>().swap(map2_x);
    std::vector<int>().swap(map2_y);
    std::vector<int>().swap(lane_at);
    std::vector<int>().swap(over_x);
    std::vector<int>().swap(over_y);
    drop_scrim();
    drop_flat();
    inked = Inked{};
    map_scale = 0;
    map2_scale = 0;
    mip.reset();
    lin.reset();
    mv_rows.reset();
    mv_off.reset();
    fresh.reset();
    std::vector<Table>().swap(tables);
    ink_cols.reset();
    if (strip_cols)
        strip_cols->clear();
    std::vector<std::pair<const void*, int>>().swap(stale);
    std::vector<uint8_t>().swap(row_cover);
    std::vector<uint8_t>().swap(veil);
    std::vector<uint8_t>().swap(row_fuse);
    std::vector<uint8_t>().swap(row_under);
    std::vector<uint8_t>().swap(row_fill);
    std::vector<uint8_t>().swap(row_k);
    row_k_px = nullptr;
    std::vector<Pix>().swap(row_g);
    std::vector<int16_t>().swap(col_q);
    std::vector<int16_t>().swap(col_y0);
    std::vector<int16_t>().swap(col_y1);
}

template <class F> void FrameScratch::each_vec(F&& f)
{
    for (Level& l : lv) {
        f(l.px);
        f(l.m);
    }
    f(twin.px);
    f(twin.m);
    f(quad.px);
    f(quad.m);
    for (CopySlot& s : copy_slots) {
        f(s.px);
        f(s.under);
        f(s.m);
    }
    for (KeptRows& k : rows)
        f(k.rows);
    for (KeptTurn& k : turns)
        f(k.cols);
    for (auto* v : {&work, &rest, &solid, &part_base})
        f(*v);
    f(part_rows.r16);
    f(part_rows.r32);
    f(skip);
    for (auto* v : {&map_x, &map_y, &map2_x, &map2_y, &lane_at, &over_x, &over_y})
        f(*v);
    for (auto* v : {&inked.x0, &inked.x1, &inked.w0, &inked.w1, &col_q, &col_y0, &col_y1})
        f(*v);
    f(stale);
    for (auto* v : {&row_cover, &row_fuse, &row_under, &row_fill, &row_k})
        f(*v);
    f(row_g);
}

std::vector<size_t> FrameScratch::shed()
{
    std::vector<size_t> caps;
    each_vec([&caps](auto& v) { caps.push_back(v.capacity()); });
    release();
    for (CopySlot& s : fade_slots) {
        drop_pages(s.px);
        drop_pages(s.m);
    }
    return caps;
}

void FrameScratch::take_back(const std::vector<size_t>& caps)
{
    size_t i = 0, screen = (size_t)kPortraitW * kPortraitH * sizeof(Pix);
    each_vec([&](auto& v) {
        size_t n = i < caps.size() ? std::min(caps[i], screen / sizeof(v[0])) : 0;
        i++;
        if (n > v.capacity()) {
            v.resize(n);
            v.clear();
        }
    });
    fade_reserve(fade_room);
}

namespace {

size_t ink_size(const FrameInk& t)
{
    return t.first.size() * sizeof(int) + t.count.size() * sizeof(uint16_t) + t.runs.size() * sizeof(FrameInk::Run) +
           t.sp.size() * sizeof(FrameInk::W);
}

size_t cols_bytes(const FrameScratch& sc)
{
    size_t n = (sc.ink_cols ? sc.ink_cols->bytes() : 0) + (sc.leave_cols ? sc.leave_cols->bytes() : 0);
    for (size_t i = 0; sc.strip_cols && i < sc.strip_cols->size(); i++)
        if (const InkCols* t = (*sc.strip_cols)[i].get())
            n += sizeof(InkCols) + t->bytes();
    return n;
}

bool ink_same(const FrameInk& a, const FrameInk& b, int j)
{
    const FrameInk::Run *ra = nullptr, *rb = nullptr;
    int na = 0, nb = 0;
    if (!a.row(j, ra, na) || !b.row(j, rb, nb) || na != nb)
        return false;
    for (int i = 0; i < na; i++) {
        const FrameInk::Run &p = ra[i], &q = rb[i];
        if (p.x0 != q.x0 || p.x1 != q.x1 || p.m != q.m || (p.m && p.v != q.v))
            return false;
        if (!p.m && !std::equal(a.sp.begin() + p.at, a.sp.begin() + p.at + (p.x1 - p.x0), b.sp.begin() + q.at))
            return false;
    }
    return true;
}

}

const FrameInk* table_of(FrameScratch& sc, const LayerRef& l)
{
    if (!sc.use_tables || !l.gen || !l.s.px)
        return nullptr;
    for (FrameScratch::Table& e : sc.tables) {
        if (e.px != l.s.px || !e.t)
            continue;
        FrameInk& t = *e.t;
        if (!t.matches(l.s, l.mask, l.key, l.gen) || t.first.size() != (size_t)l.s.h)
            return nullptr;
        if (sc.check && e.seen != sc.frames) {
            e.seen = sc.frames;
            if (!sc.fresh)
                sc.fresh = std::make_unique<FrameInk>();
            sc.fresh->clear();
            ink_rows_build(*sc.fresh, l.s, l.mask, l.key, l.gen, 0, l.s.h);
            uint32_t bad = 0;
            for (int y = 0; y < l.s.h; y++) {
                if (t.first[(size_t)y] < 0)
                    continue;
                sc.checked_rows++;
                if (ink_same(t, *sc.fresh, y))
                    continue;
                bad++;
                if (sc.stale.size() < FrameScratch::kStale)
                    sc.stale.push_back({l.s.px, y});
            }
            if (bad) {
                sc.stale_rows += bad;
                t.clear();
                return nullptr;
            }
        }
        return &t;
    }
    return nullptr;
}

int table_land(FrameScratch& sc, const LayerRef& l, uint32_t was, int y0, int y1)
{
    if (!sc.use_tables || !l.gen || !l.s.px)
        return 0;
    FrameScratch::Table* e = nullptr;
    for (FrameScratch::Table& k : sc.tables)
        if (k.px == l.s.px)
            e = &k;
    if (!e) {
        if (sc.tables.size() >= FrameScratch::kTables)
            sc.tables.erase(sc.tables.begin());
        sc.tables.emplace_back();
        e = &sc.tables.back();
        e->px = l.s.px;
    }
    if (!e->t)
        e->t = std::make_unique<FrameInk>();
    FrameInk& t = *e->t;
    y0 = std::max(y0, 0);
    y1 = std::min(y1, l.s.h);
    bool keep = t.matches(l.s, l.mask, l.key, was) && t.first.size() == (size_t)l.s.h &&
                t.sp.size() <= 2 * (size_t)l.s.w * (size_t)l.s.h;
    if (keep) {
        t.gen = l.gen;
        for (int j = y0; j < y1; j++)
            t.first[(size_t)j] = -1;
    } else {
        t.clear();
    }
    size_t others = cols_bytes(sc);
    for (const FrameScratch::Table& k : sc.tables) {
        if (&k != e && k.t)
            others += ink_size(*k.t);
        others += k.g ? k.g->bytes() : 0;
    }
    size_t cap = sc.table_cap > others ? sc.table_cap - others : 0;
    size_t w = (size_t)l.s.w, row = w * sizeof(FrameInk::W) + (w / 2 + 1) * sizeof(FrameInk::Run);
    size_t base = (size_t)l.s.h * (sizeof(int) + sizeof(uint16_t));
    int built = 0;
    for (int j = y0; j < y1 && std::max(ink_size(t), base) + row <= cap; j++, built++)
        ink_rows_build(t, l.s, l.mask, l.key, l.gen, j, j + 1);
    return built;
}

size_t table_bytes(const FrameScratch& sc)
{
    size_t n = sc.tables.capacity() * sizeof(FrameScratch::Table) + cols_bytes(sc);
    for (const FrameScratch::Table& e : sc.tables)
        n += (e.t ? e.t->bytes() : 0) + (e.g ? e.g->bytes() : 0);
    return n;
}

void table_drop(FrameScratch& sc)
{
    std::vector<FrameScratch::Table>().swap(sc.tables);
    sc.ink_cols.reset();
    sc.leave_cols.reset();
    if (sc.strip_cols)
        sc.strip_cols->clear();
}

InkGroups* groups_of(FrameScratch& sc, const LayerRef& l)
{
    if (!sc.groups || !l.gen || l.strip || !l.s.px || !l.mask || l.fmt != LayerFmt::Masked)
        return nullptr;
    FrameScratch::Table* e = nullptr;
    for (FrameScratch::Table& k : sc.tables)
        if (k.px == l.s.px)
            e = &k;
    int words = ((l.s.w + 3) / 4 + 31) / 32;
    if (!e || !e->g || !e->g->same(l.s.px, l.mask, l.s.w, l.s.h, l.s.stride)) {
        size_t need = (size_t)l.s.h * (2 * (size_t)words * sizeof(uint32_t) + 1);
        size_t others = table_bytes(sc) - (e && e->g ? e->g->bytes() : 0);
        if (need > (sc.table_cap > others ? sc.table_cap - others : 0))
            return nullptr;
        if (!e) {
            if (sc.tables.size() >= FrameScratch::kTables) {
                auto spare = std::find_if(sc.tables.begin(), sc.tables.end(),
                                          [](const FrameScratch::Table& k) { return !k.t; });
                if (spare == sc.tables.end())
                    return nullptr;
                sc.tables.erase(spare);
            }
            sc.tables.emplace_back();
            e = &sc.tables.back();
            e->px = l.s.px;
        }
        if (!e->g)
            e->g = std::make_unique<InkGroups>();
        InkGroups& g = *e->g;
        g.px = l.s.px;
        g.mask = l.mask;
        g.w = l.s.w;
        g.h = l.s.h;
        g.stride = l.s.stride;
        g.words = words;
        g.gen = l.gen;
        g.bits.assign((size_t)l.s.h * 2 * (size_t)words, 0u);
        g.built.assign((size_t)l.s.h, 0);
    }
    InkGroups& g = *e->g;
    if (g.gen != l.gen) {
        std::fill(g.built.begin(), g.built.end(), 0);
        g.gen = l.gen;
    }
    if (sc.check && g.seen != sc.frames) {
        g.seen = sc.frames;
        std::vector<uint32_t> was((size_t)2 * words);
        uint32_t bad = 0;
        for (int y = 0; y < g.h; y++) {
            if (!g.built[(size_t)y])
                continue;
            sc.checked_rows++;
            std::copy_n(g.ink(y), 2 * words, was.begin());
            ink_groups_row(g, y);
            if (std::equal(was.begin(), was.end(), g.ink(y)))
                continue;
            bad++;
            if (sc.stale.size() < FrameScratch::kStale)
                sc.stale.push_back({l.s.px, y});
        }
        if (bad) {
            sc.stale_rows += bad;
            std::fill(g.built.begin(), g.built.end(), 0);
            return nullptr;
        }
    }
    return &g;
}

void groups_land(FrameScratch& sc, const LayerRef& l, uint32_t was, int y0, int y1)
{
    for (FrameScratch::Table& k : sc.tables) {
        if (k.px != l.s.px || !k.g)
            continue;
        InkGroups& g = *k.g;
        if (!g.same(l.s.px, l.mask, l.s.w, l.s.h, l.s.stride))
            return;
        bool keep = g.gen == was && l.gen == was + 1;
        y0 = keep ? std::max(y0, 0) : 0;
        y1 = keep ? std::min(y1, g.h) : g.h;
        if (y0 < y1)
            std::fill(g.built.begin() + y0, g.built.begin() + y1, 0);
        g.gen = l.gen;
        return;
    }
}

namespace {

constexpr int kSolidRows = 8, kSpanGap = 8;

void ink_band(InkCols::Band& b, const uint8_t* mask, int stride, int w, bool spans, bool runs, int solid_rows,
              std::vector<int16_t>& open)
{
    b.ink.assign((size_t)w, ColSpan{});
    if (spans) {
        b.spans.assign((size_t)w * kInkSpans, ColSpan{});
        b.nspan.assign((size_t)w, 0);
    } else {
        std::vector<ColSpan>().swap(b.spans);
        std::vector<uint8_t>().swap(b.nspan);
    }
    if (runs) {
        b.runs.assign((size_t)w * kLeaveRuns, ColSpan{});
        b.nrun.assign((size_t)w, 0);
        b.full.assign((size_t)w, 0);
    } else {
        std::vector<ColSpan>().swap(b.runs);
        std::vector<uint8_t>().swap(b.nrun);
        std::vector<uint32_t>().swap(b.full);
    }
    ColSpan* sp = spans ? b.spans.data() : nullptr;
    uint8_t* ns = spans ? b.nspan.data() : nullptr;
    std::vector<ColSpan> best((size_t)w);
    open.assign((size_t)w, -1);
    std::vector<int16_t> rs(runs ? (size_t)w : 0, -1);
    std::vector<uint8_t> rk(runs ? (size_t)w : 0, 0);
    auto cut = [&](int x, int y) {
        int k = rk[(size_t)x];
        if (!k)
            return;
        uint8_t& n = b.nrun[(size_t)x];
        if (n < kLeaveRuns) {
            b.runs[(size_t)x * kLeaveRuns + n] = {rs[(size_t)x], (int16_t)y};
            if (k == 2)
                b.full[(size_t)x] |= 1u << n;
        }
        n = (uint8_t)std::min(n + 1, kLeaveRuns + 1);
        rk[(size_t)x] = 0;
    };
    auto shut = [&](int x, int y) {
        int16_t s = open[(size_t)x];
        if (s < 0)
            return;
        ColSpan& k = best[(size_t)x];
        if (y - s > k.y1 - k.y0)
            k = {s, (int16_t)y};
        open[(size_t)x] = -1;
    };
    auto put = [&](int x, int m, int y) {
        if (runs) {
            int k = !m ? 0 : m >= 255 ? 2 : 1;
            if (k != rk[(size_t)x]) {
                cut(x, y);
                if (k) {
                    rs[(size_t)x] = (int16_t)y;
                    rk[(size_t)x] = (uint8_t)k;
                }
            }
        }
        if (!m) {
            shut(x, y);
            return;
        }
        ColSpan& e = b.ink[(size_t)x];
        if (e.y0 >= e.y1) {
            e.y0 = (int16_t)y;
            if (sp) {
                ns[x] = 1;
                sp[(size_t)x * kInkSpans].y0 = (int16_t)y;
            }
        } else if (sp && y - e.y1 >= kSpanGap && ns[x] <= kInkSpans) {
            ColSpan* c = sp + (size_t)x * kInkSpans;
            int n = ns[x]++;
            c[n - 1].y1 = e.y1;
            if (n < kInkSpans)
                c[n].y0 = (int16_t)y;
        }
        e.y1 = (int16_t)(y + 1);
        if (m < 255)
            shut(x, y);
        else if (open[(size_t)x] < 0)
            open[(size_t)x] = (int16_t)y;
    };
    const int16_t* o = open.data();
    const uint8_t* q = rk.data();
    for (int y = b.y0; y < b.y1; y++) {
        const uint8_t* m = mask + (size_t)y * stride;
        int x = b.x0;
        for (; x < b.x1 && ((uintptr_t)(m + x) & 3); x++)
            put(x, m[x], y);
        for (; x + 4 <= b.x1; x += 4) {
            if (!*(const PixPair*)(m + x) && (o[x] & o[x + 1] & o[x + 2] & o[x + 3]) < 0 &&
                (!runs || !(q[x] | q[x + 1] | q[x + 2] | q[x + 3])))
                continue;
            for (int k = 0; k < 4; k++)
                put(x + k, m[x + k], y);
        }
        for (; x < b.x1; x++)
            put(x, m[x], y);
    }
    for (int x = 0; runs && x < w; x++)
        cut(x, b.y1);
    int keep = solid_rows > 0 ? solid_rows : std::max(kSolidRows, (b.y1 - b.y0) / 2);
    bool any = false;
    for (int x = 0; x < w; x++) {
        shut(x, b.y1);
        ColSpan& k = best[(size_t)x];
        if (k.y1 - k.y0 < keep)
            k = ColSpan{};
        any = any || k.y0 < k.y1;
    }
    if (any)
        b.solid = std::move(best);
    else
        std::vector<ColSpan>().swap(b.solid);
    for (int x = 0; sp && x < w; x++) {
        ColSpan* c = sp + (size_t)x * kInkSpans;
        if (ns[x] > kInkSpans) {
            std::fill(c, c + kInkSpans, ColSpan{});
            c[0] = b.ink[(size_t)x];
            ns[x] = 1;
        } else if (ns[x]) {
            c[ns[x] - 1].y1 = b.ink[(size_t)x].y1;
        }
    }
}

void key_band(InkCols::Band& b, const Surface& s, Pix key)
{
    b.ink.assign((size_t)s.w, ColSpan{});
    for (int y = b.y0; y < b.y1; y++) {
        const Pix* r = s.px + (size_t)y * s.stride;
        for (int x = b.x0; x < b.x1; x++) {
            if (r[x] == key)
                continue;
            ColSpan& e = b.ink[(size_t)x];
            if (e.y0 >= e.y1)
                e.y0 = (int16_t)y;
            e.y1 = (int16_t)(y + 1);
        }
    }
}

void cols_band(const InkCols& t, InkCols::Band& b, const LayerRef& l, std::vector<int16_t>& open)
{
    if (t.mask)
        ink_band(b, l.mask, l.s.stride, l.s.w, t.spans, t.runs, t.solid_rows, open);
    else
        key_band(b, l.s, (Pix)t.key);
}

bool ink_holds(const InkCols::Band& b, const InkCols::Band& fresh, const LayerRef& l)
{
    for (size_t x = 0; x < fresh.ink.size(); x++) {
        const ColSpan &k = fresh.ink[x], &h = b.ink[x];
        if (k.y0 < k.y1 && (h.y0 > k.y0 || h.y1 < k.y1))
            return false;
    }
    for (size_t x = 0; x < b.solid.size(); x++)
        for (int y = b.solid[x].y0; y < b.solid[x].y1; y++)
            if (l.mask[(size_t)y * l.s.stride + x] != 255)
                return false;
    return true;
}

const InkCols* ink_cols_in(FrameScratch& sc, std::unique_ptr<InkCols>& slot, const LayerRef& l, int y0, int y1)
{
    if (!slot || !slot->matches(l, l.gen))
        return nullptr;
    InkCols& t = *slot;
    std::vector<int16_t> open;
    for (InkCols::Band& b : t.bands)
        if (y0 < y1 && sc.ink_frame != sc.frames && b.owed && b.y0 == y0 && b.y1 == y1) {
            cols_band(t, b, l, open);
            b.owed = false;
            sc.ink_builds++;
            sc.ink_frame = sc.frames;
        }
    if (sc.check && t.seen != sc.frames) {
        t.seen = sc.frames;
        InkCols::Band fresh;
        uint32_t bad = 0;
        for (const InkCols::Band& b : t.bands) {
            if (b.owed)
                continue;
            fresh.y0 = b.y0;
            fresh.y1 = b.y1;
            fresh.x0 = b.x0;
            fresh.x1 = b.x1;
            cols_band(t, fresh, l, open);
            sc.checked_rows += (uint32_t)(b.y1 - b.y0);
            bool ink = l.landed ? ink_holds(b, fresh, l) : fresh.ink == b.ink && fresh.solid == b.solid;
            if (ink && fresh.spans == b.spans && fresh.nspan == b.nspan &&
                fresh.runs == b.runs && fresh.nrun == b.nrun && fresh.full == b.full)
                continue;
            bad += (uint32_t)(b.y1 - b.y0);
            if (sc.stale.size() < FrameScratch::kStale)
                sc.stale.push_back({l.s.px, b.y0});
        }
        if (bad) {
            sc.stale_rows += bad;
            slot.reset();
            return nullptr;
        }
    }
    return &t;
}

}

bool tile_whole(FrameScratch& sc, const LayerRef& l, Rect s) { return covered(sc, l, s); }

const InkCols* ink_cols_of(FrameScratch& sc, const LayerRef& l, int y0, int y1)
{
    if (!sc.extents || !l.gen || !l.s.px || (!l.mask && l.fmt != LayerFmt::Opaque))
        return nullptr;
    if (l.strip) {
        for (size_t i = 0; sc.strip_cols && i < sc.strip_cols->size(); i++)
            if (const InkCols* t = ink_cols_in(sc, (*sc.strip_cols)[i], l, y0, y1))
                return t;
        return nullptr;
    }
    if (const InkCols* t = ink_cols_in(sc, sc.ink_cols, l, y0, y1))
        return t;
    return ink_cols_in(sc, sc.leave_cols, l, 0, 0);
}

int ink_cols_land(FrameScratch& sc, const LayerRef& l, uint32_t was, const Rect* bands, int n, int y0, int y1)
{
    return ink_cols_land(sc, sc.ink_cols, l, was, bands, n, y0, y1);
}

int ink_cols_land(FrameScratch& sc, std::unique_ptr<InkCols>& slot, const LayerRef& l, uint32_t was, const Rect* bands,
                  int n, int y0, int y1)
{
    if (!sc.extents || !l.gen || !l.s.px || (!l.mask && l.fmt != LayerFmt::Opaque))
        return 0;
    std::vector<Rect> rows;
    Rect have{0, 0, l.s.w, l.s.h};
    for (int i = 0; i < n; i++) {
        const Rect& b = bands[i];
        Rect r = Rect{b.x0 - l.ox, b.y0 - l.oy, b.x1 - l.ox, b.y1 - l.oy}.intersect(have);
        bool seen = false;
        for (const Rect& k : rows)
            seen = seen || (k.y0 == r.y0 && k.y1 == r.y1);
        if (!r.empty() && !seen)
            rows.push_back(Rect{0, r.y0, l.s.w, r.y1});
    }
    if (!slot)
        slot = std::make_unique<InkCols>();
    InkCols& t = *slot;
    bool keep = t.matches(l, was) && t.bands.size() == rows.size();
    for (size_t i = 0; keep && i < rows.size(); i++)
        keep = t.bands[i].y0 == rows[i].y0 && t.bands[i].y1 == rows[i].y1;
    size_t need = rows.size() * (sizeof(InkCols::Band) + 2 * (size_t)l.s.w * sizeof(ColSpan));
    size_t others = table_bytes(sc) - t.bytes();
    if (rows.empty() || need > (sc.table_cap > others ? sc.table_cap - others : 0)) {
        slot.reset();
        return 0;
    }
    if (!keep) {
        t = InkCols{};
        t.px = l.s.px;
        t.mask = l.mask;
        t.w = l.s.w;
        t.h = l.s.h;
        t.stride = l.s.stride;
        t.key = (uint32_t)LiveF::pack(l.key);
        t.bands.reserve(rows.size());
        for (const Rect& r : rows) {
            t.bands.emplace_back();
            t.bands.back().y0 = r.y0;
            t.bands.back().y1 = r.y1;
            t.bands.back().x1 = l.s.w;
        }
    }
    t.gen = l.gen;
    int owed = 0;
    for (InkCols::Band& b : t.bands) {
        b.owed = b.owed || !keep || (b.y0 < y1 - l.oy && b.y1 > y0 - l.oy);
        owed += b.owed;
    }
    return owed;
}

int ink_cols_fill(FrameScratch& sc, std::unique_ptr<InkCols>& slot, const LayerRef& l)
{
    if (!slot || !slot->matches(l, l.gen))
        return 0;
    std::vector<int16_t> open;
    int n = 0;
    for (InkCols::Band& b : slot->bands) {
        if (!b.owed)
            continue;
        cols_band(*slot, b, l, open);
        b.owed = false;
        sc.ink_builds++;
        n++;
    }
    return n;
}

void strip_cols_land(FrameScratch& sc, const StripInk* strips, int n)
{
    if (!sc.strip_cols)
        return;
    StripCols& held = *sc.strip_cols;
    auto of = [](const std::unique_ptr<InkCols>& t, const LayerRef& l) { return t && t->matches(l, l.gen); };
    held.erase(std::remove_if(held.begin(), held.end(),
                              [&](const std::unique_ptr<InkCols>& t) {
                                  return std::none_of(strips, strips + n,
                                                      [&](const StripInk& k) { return of(t, k.l); });
                              }),
               held.end());
    for (const StripInk* k = strips; k != strips + n; k++) {
        auto t = std::find_if(held.begin(), held.end(),
                              [&](const std::unique_ptr<InkCols>& h) { return of(h, k->l); });
        if (t == held.end())
            t = held.emplace(t);
        ink_cols_land(sc, *t, k->l, k->l.gen, k->bands.data(), (int)k->bands.size(), 0, 0);
        if (!*t) {
            held.erase(t);
            continue;
        }
        for (InkCols::Band& b : (*t)->bands)
            if (b.owed) {
                b.x0 = k->x0;
                b.x1 = k->x1;
            }
        ink_cols_fill(sc, *t, k->l);
    }
}

int ink_cols_leave(FrameScratch& sc, const LayerRef& l, int y0, int y1)
{
    y0 = std::max(y0, 0);
    y1 = std::min(y1, l.s.h);
    if (!sc.extents || !l.gen || !l.s.px || !l.mask || y0 >= y1)
        return 0;
    const InkCols* k = sc.leave_cols.get();
    if (k && k->matches(l, l.gen) && k->spans == sc.spans && k->runs == sc.runs && k->bands.size() == 1 &&
        k->band(y0, y1, 0, l.s.w))
        return 1;
    sc.leave_cols.reset();
    size_t w = (size_t)l.s.w, tw = (size_t)kPortraitW,
           need = sizeof(InkCols) + sizeof(InkCols::Band) + 2 * w * sizeof(ColSpan) +
                  (sc.spans ? w * (kInkSpans * sizeof(ColSpan) + 1) : 0),
           more = w * (kLeaveRuns * sizeof(ColSpan) + 1 + sizeof(uint32_t)) +
                  (sc.leave_idx.size() < tw ? tw * (2 * sizeof(TurnCol) + 1) : 0);
    size_t others = table_bytes(sc), room = sc.table_cap > others ? sc.table_cap - others : 0;
    if (need > room)
        return 0;
    bool runs = sc.runs && need + more <= room;
    if (runs && sc.leave_idx.size() < tw) {
        sc.leave_walk.resize(tw);
        sc.leave_cur.resize(tw);
        sc.leave_idx.resize(tw);
    }
    auto t = std::make_unique<InkCols>();
    t->px = l.s.px;
    t->mask = l.mask;
    t->w = l.s.w;
    t->h = l.s.h;
    t->stride = l.s.stride;
    t->key = (uint32_t)LiveF::pack(l.key);
    t->gen = l.gen;
    t->spans = sc.spans;
    t->runs = runs;
    t->solid_rows = kSolidRows;
    t->bands.emplace_back();
    InkCols::Band& b = t->bands.back();
    b.y0 = y0;
    b.y1 = y1;
    b.x1 = l.s.w;
    std::vector<int16_t> open;
    ink_band(b, l.mask, l.s.stride, l.s.w, t->spans, t->runs, t->solid_rows, open);
    b.owed = false;
    sc.ink_builds++;
    sc.leave_cols = std::move(t);
    return 1;
}

bool ink_cols_leave_land(FrameScratch& sc, const LayerRef& l, uint32_t was, Rect r, const uint8_t* before, int* cols)
{
    InkCols* t = sc.leave_cols.get();
    if (!t || !l.mask || !t->matches(l, was) || t->bands.size() != 1)
        return false;
    InkCols::Band& b = t->bands.front();
    int x0 = std::clamp(r.x0, 0, l.s.w), x1 = std::clamp(r.x1, 0, l.s.w);
    bool kept = before && x0 == r.x0 && x1 == r.x1 && r.y0 >= 0 && r.y1 <= l.s.h;
    for (int y = r.y0; kept && y < r.y1; y++) {
        const uint8_t* was_row = before + (size_t)(y - r.y0) * (size_t)(x1 - x0);
        kept = std::equal(was_row, was_row + (x1 - x0), l.mask + (size_t)y * l.s.stride + x0);
    }
    if (cols)
        *cols = 0;
    if (!kept && x0 < x1 && r.y0 < b.y1 && r.y1 > b.y0) {
        if (cols)
            *cols = x1 - x0;
        InkCols::Band fresh;
        fresh.y0 = b.y0;
        fresh.y1 = b.y1;
        fresh.x1 = x1 - x0;
        std::vector<int16_t> open;
        ink_band(fresh, l.mask + x0, l.s.stride, x1 - x0, t->spans, t->runs, t->solid_rows, open);
        auto land = [x0](auto& to, const auto& from, size_t per) {
            if (!from.empty())
                std::copy(from.begin(), from.end(), to.begin() + (std::ptrdiff_t)((size_t)x0 * per));
        };
        land(b.ink, fresh.ink, 1);
        land(b.spans, fresh.spans, kInkSpans);
        land(b.nspan, fresh.nspan, 1);
        land(b.runs, fresh.runs, kLeaveRuns);
        land(b.nrun, fresh.nrun, 1);
        land(b.full, fresh.full, 1);
        if (b.solid.empty() && !fresh.solid.empty())
            b.solid.assign((size_t)l.s.w, ColSpan{});
        if (!b.solid.empty()) {
            bool any = false;
            for (int x = 0; x < l.s.w; x++) {
                if (x >= x0 && x < x1)
                    b.solid[(size_t)x] = fresh.solid.empty() ? ColSpan{} : fresh.solid[(size_t)(x - x0)];
                any = any || b.solid[(size_t)x].y0 < b.solid[(size_t)x].y1;
            }
            if (!any)
                std::vector<ColSpan>().swap(b.solid);
        }
    }
    t->gen = l.gen;
    return true;
}

void ink_census(const LayerRef& l, Rect r, uint32_t* n)
{
    std::fill(n, n + kInkSpans + 1, 0u);
    r = r.intersect(Rect{0, 0, l.s.w, l.s.h});
    if (!l.mask || r.empty())
        return;
    int w = r.x1 - r.x0;
    std::vector<int> last((size_t)w, -1), count((size_t)w, 0);
    for (int y = r.y0; y < r.y1; y++) {
        const uint8_t* m = l.mask + (size_t)y * l.s.stride + r.x0;
        for (int x = 0; x < w; x++) {
            if (!m[x])
                continue;
            count[(size_t)x] += last[(size_t)x] < 0 || y - last[(size_t)x] > kSpanGap;
            last[(size_t)x] = y;
        }
    }
    for (int c : count)
        if (c)
            n[std::min(c, kInkSpans + 1) - 1]++;
}

bool ink_full(const LayerRef& l, Rect r)
{
    for (int y = r.y0; y < r.y1; y++) {
        const uint8_t *m = l.mask + (size_t)y * l.s.stride + r.x0, *e = m + (r.x1 - r.x0);
        for (; m < e && ((uintptr_t)m & 3); m++)
            if (*m != 255)
                return false;
        for (; e - m >= 4; m += 4)
            if (*(const PixPair*)m != ~0u)
                return false;
        for (; m < e; m++)
            if (*m != 255)
                return false;
    }
    return true;
}

void ink_scan(const LayerRef& l, Rect r, InkCols::Band& b)
{
    std::vector<int16_t> open;
    b.y0 = r.y0;
    b.y1 = r.y1;
    b.x0 = 0;
    b.x1 = r.x1 - r.x0;
    ink_band(b, l.mask + r.x0, l.s.stride, b.x1, false, false, 1, open);
}

void ink_keep(InkCols::Band& b)
{
    int keep = std::max(kSolidRows, (b.y1 - b.y0) / 2);
    bool any = false;
    for (ColSpan& k : b.solid) {
        if (k.y1 - k.y0 < keep)
            k = ColSpan{};
        any = any || k.y0 < k.y1;
    }
    if (!any)
        std::vector<ColSpan>().swap(b.solid);
}

void FrameScratch::drop_scrim()
{
    std::vector<Pix>().swap(scrim);
    scrim_held = scrim_seen = ScrimKey{};
    scrim_store = nullptr;
    if (held)
        held->comp_valid = false;
}

void FrameScratch::drop_flat() { flat.reset(); }

FrameScratch::CopySlot& FrameScratch::copy_slot(uint16_t layer, uint16_t op, bool fade)
{
    CopySlot *pick = nullptr, *at = fade ? fade_slots : copy_slots, *end = at + (fade ? kFadeSlots : kCopySlots);
    for (CopySlot* s = at; s != end; s++) {
        if (s->key.layer == layer && s->key.op == op)
            return *s;
        if (!pick || (pick->key.layer && (!s->key.layer || (int32_t)(s->used - pick->used) < 0)))
            pick = s;
    }
    if (pick->secret)
        copy_wipe(*pick);
    pick->key = CopyKey{};
    pick->key.layer = layer;
    pick->key.op = op;
    pick->ok = pick->owing = pick->secret = false;
    pick->rows = 0;
    pick->whole = Rect{};
    pick->builds = pick->refills = pick->redraws = pick->hits = 0;
    return *pick;
}

void FrameScratch::copy_wipe(CopySlot& s)
{
    zero_vec(s.px);
    zero_vec(s.under);
    zero_vec(s.m);
}

void FrameScratch::fade_reserve(size_t n)
{
    for (CopySlot& s : fade_slots) {
        s.px.assign(n, Pix{});
        s.px.clear();
        s.m.assign(n, 0);
        s.m.clear();
    }
    fade_room = n;
}

bool FrameScratch::fade_fits(uint16_t layer, Rect r)
{
    int w = r.x1 - r.x0, h = r.y1 - r.y0;
    if ((size_t)w * (size_t)h <= fade_room)
        return true;
    uint64_t k = (uint64_t)layer << 48 | (uint64_t)w << 24 | (uint64_t)h;
    if (std::find(std::begin(fade_said), std::end(fade_said), k) == std::end(fade_said)) {
        fade_said[fade_said_at++ % kFadeSaid] = k;
        fprintf(stderr, "funeos: fade part %u is %dx%d, its slots hold %zu px\n", (unsigned)layer, w, h, fade_room);
    }
    return false;
}

void FrameScratch::drop_mv()
{
    mv_off.reset();
    if (mv_rows)
        mv_rows->drop();
    if (plate)
        plate->sc.drop_mv();
}

bool FrameScratch::lend(FramePlane level, FramePlane composite, FramePlane menu)
{
    const FramePlane in[kPlanes] = {level, composite, menu};
    bool on = level.px || composite.px, start = level.px && !lent[0].px, moved = false;
    bool comp_moved = lent[1].px != composite.px || lent[1].gen != composite.gen;
    bool comp_new = composite.px && (comp_last.px != composite.px || comp_last.gen != composite.gen);
    if (held && held->copy.valid && (held->level.px != level.px || held->level.gen != level.gen)) {
        held_rebuilds[0]++;
        held->copy.valid = false;
        held->comp_valid = false;
    }
    if (held && comp_moved)
        held->comp_valid = false;
    if (comp_new && scrim_store && scrim_store == comp_last.px)
        scrim_held = scrim_seen = ScrimKey{};
    if (composite.px)
        comp_last = composite;
    for (int p = 0; p < kPlanes; p++)
        if (lent[p].px != in[p].px || lent[p].gen != in[p].gen || lent[p].bytes != in[p].bytes ||
            lent[p].mask != in[p].mask || lent[p].mask_bytes != in[p].mask_bytes) {
            windows_yield(p);
            lent_used[p] = lent_refused[p] = false;
            lent[p] = in[p];
            moved = true;
        }
    if (!on)
        held.reset();
    if (start)
        for (Level& l : lv) {
            drop_pages(l.px);
            drop_pages(l.m);
        }
    return moved;
}

Rect FrameScratch::held_owed() const { return held && held->copy.valid ? held->owed : Rect{}; }

void FrameScratch::take_written(bool& level, bool& composite, bool& menu)
{
    level = lent_written[0];
    composite = lent_written[1];
    menu = lent_written[2];
    lent_written[0] = lent_written[1] = lent_written[2] = false;
}

FrameScratch::Window* FrameScratch::window(uint16_t layer)
{
    for (Window& w : windows)
        if (w.layer == layer)
            return &w;
    return nullptr;
}

const FrameScratch::Window* FrameScratch::window(uint16_t layer) const
{
    for (const Window& w : windows)
        if (w.layer == layer)
            return &w;
    return nullptr;
}

void FrameScratch::window_drop(uint16_t layer)
{
    auto at = std::find_if(windows.begin(), windows.end(), [&](const Window& w) { return w.layer == layer; });
    if (at == windows.end())
        return;
    auto page = [&](const Window& w) { return w.place == kOwnPlace && spares(w.layer); };
    if (page(*at) && std::count_if(windows.begin(), windows.end(), page) <= 2 &&
        at->px.capacity() > spare_px.capacity()) {
        spare_px.swap(at->px);
        spare_m.swap(at->m);
    }
    windows.erase(at);
    win_dropped++;
}

void FrameScratch::windows_yield(int place)
{
    size_t n = windows.size();
    windows.erase(std::remove_if(windows.begin(), windows.end(), [&](const Window& w) { return w.place == place; }),
                  windows.end());
    win_dropped += (uint32_t)(n - windows.size());
}

void FrameScratch::spare_windows(uint16_t from, int n)
{
    spare_from = from;
    spare_n = n;
    if (n > 0)
        return;
    std::vector<Pix>().swap(spare_px);
    std::vector<uint8_t>().swap(spare_m);
}

void FrameScratch::spare_open(size_t px)
{
    spare_px.reserve(px);
    spare_m.reserve(px);
}

void FrameScratch::spare_grow(size_t px, size_t part)
{
    size_t n = std::min(px, spare_px.size() + part);
    spare_px.resize(n);
    spare_m.resize(n);
}

size_t FrameScratch::window_bytes() const
{
    size_t n = windows.capacity() * sizeof(Window) + spare_px.capacity() * sizeof(Pix) + spare_m.capacity();
    for (const Window& w : windows)
        n += w.px.capacity() * sizeof(Pix) + w.m.capacity();
    return n;
}

namespace {

bool fill_slid(const Op& p, const Op& n, Rect& strip)
{
    if (n.kind != OpKind::Fill || n.layer || n.over_of || !n.bounds.empty() || n.join || n.seam != Seam::None ||
        toned(n) || !n.xf.plain() || !n.xf.still() || n.xf.swivel || n.xf.cam)
        return false;
    Op moved = p;
    moved.src = n.src;
    if (!moved.same(n))
        return false;
    const Rect in = p.src.intersect(n.src), all = p.src.unite(n.src);
    if (in.empty() || (in.x0 != all.x0) + (in.y0 != all.y0) + (in.x1 != all.x1) + (in.y1 != all.y1) != 1)
        return false;
    strip = all;
    if (in.x0 != all.x0)
        strip.x1 = in.x0;
    else if (in.y0 != all.y0)
        strip.y1 = in.y0;
    else if (in.x1 != all.x1)
        strip.x0 = in.x1;
    else
        strip.y0 = in.y1;
    strip = strip.intersect(n.clip);
    return true;
}

Rect damage_walks(const Frame& prev, const Frame& next, const FrameSources& src, const Walk* pw, const Walk* nw,
                  DamageList* out)
{
    Rect d;
    auto put = [&](Rect b) {
        d = d.unite(b);
        if (out)
            out->add(b);
    };
    for (int i = 0; i < nw->ng; i++) {
        const Entry& e = nw->groups[i];
        const Entry* p = find(pw->groups, pw->ng, e.key);
        if (p && (!prev.ops[p->op].same(next.ops[e.op]) || !chain_same(prev, *p, next, e))) {
            put(p->b);
            put(e.b);
        }
    }
    for (int i = 0; i < pw->ng; i++)
        if (!find(nw->groups, nw->ng, pw->groups[i].key))
            put(pw->groups[i].b);
    int rank_p[Frame::kOps], rank_n[Frame::kOps], match[Frame::kOps];
    int common = 0;
    for (int i = 0; i < nw->nl; i++) {
        const Entry& e = nw->leaves[i];
        const Entry* p = find(pw->leaves, pw->nl, e.key);
        match[i] = p ? (int)(p - pw->leaves) : -1;
        if (!p) {
            put(e.b);
            continue;
        }
        rank_n[common] = i;
        rank_p[common++] = match[i];
        const Op& po = prev.ops[p->op];
        const Op& no = next.ops[e.op];
        if (Rect r; chain_same(prev, *p, next, e) && fill_slid(po, no, r)) {
            put(chain(next, r, e.groups, e.depth));
        } else if (!po.same(no) || !chain_same(prev, *p, next, e)) {
            put(p->b);
            put(e.b);
        } else if (po.version != no.version) {
            Rect r;
            if (no.kind == OpKind::Quad && no.bounds.empty() && sampled_since(no, po.version, src, r)) {
                put(chain(next, r.intersect(no.clip), e.groups, e.depth));
            } else if (no.kind != OpKind::Fill || no.layer) {
                put(p->b);
                put(e.b);
            }
        }
    }
    for (int i = 0; i < pw->nl; i++) {
        bool kept = false;
        for (int j = 0; j < nw->nl && !kept; j++)
            kept = match[j] == i;
        if (!kept)
            put(pw->leaves[i].b);
    }
    for (int a = 0; a < common; a++)
        for (int b = a + 1; b < common; b++) {
            if (rank_p[a] < rank_p[b])
                continue;
            const Entry& na = nw->leaves[rank_n[a]];
            const Entry& nb = nw->leaves[rank_n[b]];
            const Entry& pa = pw->leaves[rank_p[a]];
            const Entry& pb = pw->leaves[rank_p[b]];
            Rect ua = na.b.unite(pa.b), ub = nb.b.unite(pb.b);
            if (!ua.intersect(ub).empty()) {
                put(ua);
                put(ub);
            }
        }
    return d;
}

Rect damage_of(const Frame& prev, const Frame& next, const FrameSources& src, Walk& pws, Walk& nws, DamageList* out)
{
    auto whole = [&] {
        if (out)
            out->whole = true;
        return kScreen;
    };
    if (out) {
        out->n = 0;
        out->whole = false;
    }
    constexpr uint32_t marks = kFrameFull | kFrameRest | kFrameEnd;
    if (prev.n == 0 || prev.ground != next.ground || !prev.glass.same(next.glass) || (next.flags & kFrameFull) ||
        prev.over_cap || next.over_cap || prev.over_depth || next.over_depth || prev.phase != next.phase ||
        prev.over != next.over ||
        (prev.flags & ~marks) != (next.flags & ~marks) || frame_over_scratch(prev) || frame_over_scratch(next))
        return whole();
    if (!walk(prev, 0, prev.n, pws) || !walk(next, 0, next.n, nws))
        return whole();
    return damage_walks(prev, next, src, &pws, &nws, out).intersect(kScreen);
}

}

Rect frame_damage(const Frame& prev, const Frame& next, const FrameSources& src, DamageList* out)
{
    Walk pws, nws;
    return damage_of(prev, next, src, pws, nws, out);
}

Rect frame_damage(const Frame& prev, const Frame& next, const FrameSources& src, FrameScratch& sc, DamageList* out)
{
    if (!sc.walks)
        sc.walks = std::make_unique<FrameWalks>();
    return damage_of(prev, next, src, sc.walks->prev, sc.walks->next, out);
}

int frame_still([[maybe_unused]] const Frame& prev, [[maybe_unused]] const Frame& next,
                [[maybe_unused]] const FrameSources& src, [[maybe_unused]] const FrameScratch& sc,
                [[maybe_unused]] Rect* out, [[maybe_unused]] int cap)
{
    int n = 0;
#ifndef FD_RESCUE
    const Walk &pw = sc.walks->prev, &nw = sc.walks->next;
    auto kept = [&](const Entry& p, const Entry& e, Rect r) {
        const Op &a = prev.ops[p.op], &b = next.ops[e.op];
        if (p.depth || e.depth || b.over_of || (b.kind == OpKind::Fill && b.layer) || !a.same(b))
            return false;
        Rect d;
        return a.version == b.version ||
               (b.kind == OpKind::Quad && b.bounds.empty() && src.damage(b.layer, a.version, b.version, d) &&
                sampled(b, d.intersect(b.src)).intersect(b.clip).intersect(r).empty());
    };
    auto clear = [&](const Entry& p, const Entry& e, Rect r) {
        int last = p.op;
        for (int i = 0; i < nw.nl; i++) {
            const Entry& o = nw.leaves[i];
            if (o.op <= e.op || o.b.intersect(r).empty())
                continue;
            const Entry* q = find(pw.leaves, pw.nl, o.key);
            if (!q || q->op <= last || !kept(*q, o, r))
                return false;
            last = q->op;
        }
        for (int i = 0; i < pw.nl; i++) {
            const Entry& o = pw.leaves[i];
            if (o.op <= p.op || o.b.intersect(r).empty())
                continue;
            const Entry* q = find(nw.leaves, nw.nl, o.key);
            if (!q || q->op <= e.op || !kept(o, *q, r))
                return false;
        }
        return true;
    };
    for (int i = 0; i < nw.nl && n < cap; i++) {
        const Entry& e = nw.leaves[i];
        const Op& o = next.ops[e.op];
        Rect r = e.depth ? Rect{} : solid_rect(o, src, kScreen);
        const Entry* p = r.empty() ? nullptr : find(pw.leaves, pw.nl, e.key);
        if (p && !p->depth && prev.ops[p->op].same(o) && prev.ops[p->op].version == o.version && clear(*p, e, r))
            out[n++] = r;
    }
#endif
    return n;
}

bool FrameSources::extent_at(uint16_t id, uint32_t, PaintedExt& e) const { return extent(id, e); }

void DamageLog::add(uint32_t from, uint32_t to, Rect r) { add(from, to, &r, 1); }

void DamageLog::add(uint32_t from, uint32_t to, const Rect* parts, int k)
{
    Step& s = steps[at];
    s = Step{from, to, {}, {}, 0};
    for (int i = 0; i < k; i++) {
        s.r = s.r.unite(parts[i]);
        if (s.parts < kParts)
            s.part[s.parts++] = parts[i];
        else
            s.part[kParts - 1] = s.part[kParts - 1].unite(parts[i]);
    }
    at = (at + 1) % kDepth;
    n = std::min(n + 1, kDepth);
}

bool DamageLog::span(uint32_t v0, uint32_t v1, Rect& out) const
{
    out = {};
    uint32_t want = v1;
    for (int k = 0; k < n && want != v0; k++) {
        const Step& s = steps[(at - 1 - k + kDepth) % kDepth];
        if (s.to != want)
            return false;
        out = out.unite(s.r);
        want = s.from;
    }
    return want == v0;
}

int DamageLog::bands(uint32_t v0, uint32_t v1, Rect* out, int cap, bool cols) const
{
    if (cap < 1)
        return -1;
    int m = 0;
    uint32_t want = v1;
    for (int k = 0; k < n && want != v0; k++) {
        const Step& s = steps[(at - 1 - k + kDepth) % kDepth];
        if (s.to != want)
            return -1;
        for (int i = 0; i < s.parts; i++)
            if (!s.part[i].empty())
                m = band_put(out, m, cap, s.part[i], cols);
        want = s.from;
    }
    return want == v0 ? m : -1;
}

namespace {

bool overlaps(const void* a, size_t an, const void* b, size_t bn)
{
    auto x = reinterpret_cast<uintptr_t>(a), y = reinterpret_cast<uintptr_t>(b);
    return a && b && an && bn && x < y + bn && y < x + an;
}

void lend_check(const Frame& f, const FrameSources& src, FrameScratch& sc)
{
    bool any = false;
    for (int p = 0; p < FrameScratch::kPlanes; p++) {
        sc.lent_ok[p] = sc.lent[p].px && sc.lent[p].bytes > 0;
        sc.lent_used[p] = false;
        any = any || sc.lent_ok[p];
    }
    if (!any)
        return;
    for (int i = 0; i < f.n; i++) {
        LayerRef l;
        if (f.ops[i].kind != OpKind::Quad || !src.layer(f.ops[i].layer, l) || !l.s.px || l.s.w <= 0 || l.s.h <= 0)
            continue;
        size_t px_bytes = (l.s.index(l.s.w - 1, l.s.h - 1) + 1) * sizeof(Pix), m_bytes = (size_t)l.s.w * l.s.h;
        for (int p = 0; p < FrameScratch::kPlanes; p++) {
            const FramePlane& pl = sc.lent[p];
            bool hit = overlaps(l.s.px, px_bytes, pl.px, pl.bytes) || overlaps(l.mask, m_bytes, pl.px, pl.bytes) ||
                       overlaps(l.s.px, px_bytes, pl.mask, pl.mask_bytes) ||
                       overlaps(l.mask, m_bytes, pl.mask, pl.mask_bytes);
            if (sc.lent_ok[p] && hit) {
                sc.lent_ok[p] = false;
                sc.lent_used[p] = true;
                if (!sc.lent_refused[p])
                    sc.held_refused++;
                sc.lent_refused[p] = true;
            }
        }
    }
    for (int p = 0; p < FrameScratch::kPlanes; p++)
        if (sc.lent_used[p])
            sc.windows_yield(p);
}

void cap_note(const Frame& f, FrameScratch& sc)
{
    if (!f.over_cap)
        return;
    for (const char*& l : sc.cap_labels) {
        if (l == f.label)
            return;
        if (!l) {
            l = f.label;
            fprintf(stderr, "funeos: frame %s holds more than it can draw, %d ops drawn\n", f.label, f.n);
            return;
        }
    }
}

bool too_deep(const Frame& f, FrameScratch& sc)
{
    cap_note(f, sc);
    if (!f.over_depth)
        return false;
    if (!sc.depth_said) {
        sc.depth_said = true;
        fprintf(stderr, "funeos: frame %s nests groups past depth %d, not drawn\n", f.label, kFrameDepth);
    }
    return true;
}

}

bool frame_draw_ops(const Frame& f, int i0, int i1, Canvas& c, const FrameSources& src, FrameScratch& sc)
{
    if (too_deep(f, sc))
        return false;
    Tgt t{c.surface(), c.mask(), c.clip()};
    bool ok = true;
    int from = i0, end = std::min(i1, f.n);
#ifndef FD_RESCUE
    if (i0 == 0) {
        from = std::min(turned_end(f, 0, t), end);
        if (from > 0)
            turned_ground(f, c, src, Plan{}, sc, 0, from, false);
    }
#endif
    draw_range(f, from, end, t, 0, 0, kScreen, src, sc, 0, 0, -1, ok, nullptr);
    return ok;
}

int frame_warm_rows(const Frame& f, const FrameSources& src, FrameScratch& sc)
{
    int n = 0;
    for (int i = 0; i < f.n; i++) {
        const Op& q = f.ops[i];
        const Xform& xf = q.xf;
        LayerRef l;
        if (q.kind != OpKind::Quad || !src.layer(q.layer, l) || !maps_part(q, l))
            continue;
        InkGroups* g = groups_of(sc, l);
        if (!g)
            continue;
        Rect s = q.src.intersect(Rect{l.ox, l.oy, l.ox + l.s.w, l.oy + l.s.h}), c = q.clip.intersect(kScreen);
        maps_of(sc, xf.scale, xf.x + xf.scale * l.ox, xf.y + xf.scale * l.oy, kPortraitW, kPortraitH);
        for (int y = c.y0; y < c.y1; y++) {
            int j = sc.map_y[(size_t)y];
            if (j >= s.y0 - l.oy && j < s.y1 - l.oy && j >= 0 && j < g->h && !g->built[(size_t)j]) {
                ink_groups_row(*g, j);
                n++;
            }
        }
    }
    return n;
}

namespace {

bool copy_drawn(const Op& q, const FrameSources& src, const FrameScratch& sc, LayerRef& l, MipDrawn& m)
{
    return sc.copies && src.layer(q.layer, l) && l.fmt == LayerFmt::Mip && l.mip && mip_drawn(q, l, kScreen, m) &&
           m.keeps;
}

}

bool frame_copy_lacks(const Op& q, uint32_t ground, const FrameSources& src, const FrameScratch& sc)
{
    LayerRef l;
    MipDrawn m;
    if (!copy_drawn(q, src, sc, l, m))
        return false;
    FrameScratch::CopyKey k = mip_key(q, l, LiveF::pack(ground));
    return std::none_of(std::begin(sc.copy_slots), std::end(sc.copy_slots),
                        [&](const FrameScratch::CopySlot& s) { return s.ok && s.key == k; });
}

void frame_copy_step(const Op& q, uint32_t ground, const FrameSources& src, FrameScratch& sc, int rows)
{
    LayerRef l;
    MipDrawn m;
    if (!copy_drawn(q, src, sc, l, m))
        return;
    if (!sc.mip)
        sc.mip = std::make_unique<MipScratch>();
    Pix g = LiveF::pack(ground);
    FrameScratch::CopyKey k = mip_key(q, l, g);
    FrameScratch::CopySlot& s = sc.copy_slot(q.layer, q.id);
    if (!(s.key == k))
        mip_slot_open(s, k, m.r, sc.frames);
    s.used = sc.frames;
    mip_slot_rows(s, m, q.level, g, *sc.mip, rows);
}

int frame_warm_paths(const Frame& f, Canvas& c, const FrameSources& src, FrameScratch& sc, bool store)
{
    int n = 0;
    for (int i = 0; i < f.n; i++) {
        LayerRef l;
        if (f.ops[i].kind != OpKind::Quad || !src.layer(f.ops[i].layer, l) || l.fmt == LayerFmt::Opaque ||
            maps_part(f.ops[i], l))
            continue;
        frame_draw_ops(f, i, i + 1, c, src, sc);
        n++;
    }
    sc.owed.reset();
    if (store) {
        sc.scrim_held = FrameScratch::ScrimKey{};
        for (uint8_t& r : sc.scrim_rows)
            r &= (uint8_t)~FrameScratch::kRowBuilt;
        if (sc.held)
            sc.held->comp_valid = false;
    }
    return n;
}

void frame_mark_owed(Frame& f, const std::bitset<Frame::kOps>& owed)
{
    for (int i = 0; i < f.n; i++)
        if (owed[(size_t)i])
            f.ops[i].version ^= 0x80000000u;
}

namespace {

bool ground_used(const Frame& f, const Tgt& t, const Plan& pl)
{
    if (!(f.flags & kFrameFull) || t.m || !same_rect(t.clip.intersect(t.s.rect()), t.s.rect()) || !pl.on ||
        !pl.ground || pl.strips || pl.cols || pl.fuse || pl.under || pl.own)
        return false;
    for (int i = 0; i < f.n; i++)
        if (f.ops[i].kind == OpKind::Group)
            return false;
    return true;
}

bool ink_held(const Frame& f, const Tgt& t, const FrameScratch& sc)
{
    const FrameScratch::Inked& k = sc.inked;
    return k.ok && k.px == t.s.px && k.w == t.s.w && k.h == t.s.h && k.stride == t.s.stride &&
           k.ground == LiveF::pack(f.ground) && k.takes == sc.ink_was;
}

void ink_write(const Frame& f, const Tgt& t, FrameScratch& sc, bool held)
{
    prof::Scope ps(prof::GroundInk);
    FrameScratch::Inked& k = sc.inked;
    size_t h = (size_t)t.s.h;
    uint64_t n = held ? 0 : (uint64_t)t.s.w * h;
    for (size_t y = 0; held && y < h; y++)
        n += k.x1[y] > k.x0[y] ? (uint64_t)(k.x1[y] - k.x0[y]) : 0;
    sc.ground_inked += n;
    sc.ground_of += (uint64_t)t.s.w * h;
    k.w0.swap(k.x0);
    k.w1.swap(k.x1);
    k.x0.assign(h, (int16_t)t.s.w);
    k.x1.assign(h, 0);
    Rect clip = t.clip.intersect(t.s.rect());
    for (int i = 0; i < f.n; i++) {
        const Op& o = f.ops[i];
        if (o.kind == OpKind::End)
            continue;
        Rect b = (o.kind == OpKind::Quad || turned(o) ? op_bounds(o) : o.src).intersect(o.clip).intersect(kScreen);
        b = b.intersect(clip);
        for (int y = b.y0; y < b.y1; y++) {
            k.x0[(size_t)y] = (int16_t)std::min((int)k.x0[(size_t)y], b.x0);
            k.x1[(size_t)y] = (int16_t)std::max((int)k.x1[(size_t)y], b.x1);
        }
    }
    for (size_t y = 0; held && y < h; y++) {
        k.w0[y] = std::min(k.w0[y], k.x0[y]);
        k.w1[y] = std::max(k.w1[y], k.x1[y]);
    }
    k.px = t.s.px;
    k.w = t.s.w;
    k.h = t.s.h;
    k.stride = t.s.stride;
    k.ground = LiveF::pack(f.ground);
    k.takes = sc.ink_now;
    k.ok = true;
}

}

#ifndef FD_RESCUE
bool frame_level_bake(const Op* q, int n, Canvas& c, const FrameSources& src, FrameScratch& sc)
{
    LayerRef l;
    if (n <= 0)
        return false;
    if (!src.layer(q->layer, l)) {
        if (!pan_pane(*q, n > 1 ? q + 1 : nullptr, src, sc, sc.pan_qp, sc.pan_seam[0]))
            return false;
        l = LayerRef{};
        l.fmt = LayerFmt::Mip;
        l.mip = &sc.pan_qp;
    }
    if (l.fmt != LayerFmt::Mip || !l.mip)
        return false;
    Tgt t{c.surface(), c.mask(), c.clip()};
    up_draw(*q, *l.mip, t, t.clip.intersect(t.s.rect()), sc);
    return true;
}
#endif

namespace {

#ifndef FD_ALSA
using GlassRgb = std::array<float, 3>;

GlassRgb glass_tap(const Surface& s, Rect t, float u, float v)
{
    const int w = t.x1 - t.x0, h = t.y1 - t.y0;
    const float x = std::clamp(u * (float)w, 0.5f, (float)w - 0.5f) - 0.5f,
                y = std::clamp(v * (float)h, 0.5f, (float)h - 0.5f) - 0.5f;
    const int x0 = (int)x, y0 = (int)y, x1 = std::min(x0 + 1, w - 1), y1 = std::min(y0 + 1, h - 1);
    const float right = x - (float)x0, low = y - (float)y0;
    GlassRgb out{};
    auto add = [&](int px, int py, float k) {
        const uint32_t c = LiveF::unpack(s.at(t.x0 + px, t.y0 + py));
        for (int i = 0; i < 3; i++)
            out[(size_t)i] += k * (float)(c >> (16 - 8 * i) & 255) / 255;
    };
    add(x0, y0, (1 - right) * (1 - low));
    add(x1, y0, right * (1 - low));
    add(x0, y1, (1 - right) * low);
    add(x1, y1, right * low);
    return out;
}

GlassRgb glass_at(const GlassLook& g, const Surface& s, float x, float y, const Op* part = nullptr)
{
    const float v = y / kPortraitH;
    const bool lit = x >= (float)g.edge || (x >= (float)g.tab.x0 && y >= (float)g.tab.y0 && y < (float)g.tab.y1);
    const float q = glass_ease(g.p * (1 + kGlassLag) - kGlassLag * std::fabs(v - g.y / kPortraitH));
    const float u = (x + (lit ? 0 : g.a + (g.b - g.a) * q) + g.drift.x) / kGlassWide;
    const float at = 1 - std::fabs(u - 2 * std::floor(u / 2) - 1), down = glass_mirror(v + g.drift.y / kPortraitH);
    auto rect = [&](Rect t) {
        t.y0 += lit || part ? g.lit : 0;
        t.y1 += lit || part ? g.lit : 0;
        return t;
    };
    GlassRgb c = glass_tap(s, rect(g.tile), at, down);
    if (g.song < 1) {
        const float side = x / kGlassPage, d = g.back ? side : 1 - side;
        const float m = lit ? glass_ease((g.song * (1 + kGlassRail) - std::fabs(v - 0.55f)) / kGlassRail)
                            : glass_ease((g.song * (1 + kGlassRun) - d) / kGlassRun);
        const GlassRgb was = glass_tap(s, rect(g.was), at, down);
        for (size_t i = 0; i < 3; i++)
            c[i] = was[i] + (c[i] - was[i]) * m;
    }
    const float open = glass_open(lit, g.level, x / kGlassPage, v) * g.light;
    const float grain = ((float)glass_grain((int)x, (int)y) / 255 - 0.5f) / 255;
    if (part) {
        const float on = (float)part->lit / 255;
        const GlassPlate to = glass_plate(lit, on, part->rgb, part->sung);
        const float t = glass_way((float)part->own_a, (float)part->a, open).to;
        for (size_t i = 0; i < 3; i++) {
            const float own = (float)(part->own >> (16 - 8 * i) & 255) / 255;
            c[i] = own + (c[i] * to.gain + to.add[i] - own) * t + grain;
        }
        return c;
    }
    for (int i = 0; i < 3; i++) {
        const float under = lit ? (float)(g.rail >> (16 - 8 * i) & 255) / 255 : 0;
        float& one = c[(size_t)i];
        one = under + (one - under) * open + grain;
    }
    return c;
}
#endif

bool glass_draw(const Frame& f, Canvas& c, const FrameSources& src, FrameScratch& sc)
{
    auto plain = std::make_unique<Frame>(f);
    plain->n--;
    plain->glass = {};
#ifdef FD_ALSA
    for (int i = 0; i < plain->n; i++) {
        Op& o = plain->ops[i];
        if (o.pane)
            o.rgb = f.glass.rail;
        if (o.plate != 1)
            continue;
        const Rect b = op_bounds(o);
        const bool rail = (b.x0 + b.x1) / 2 >= f.glass.edge;
        const GlassWay t = glass_way((float)o.own_a, (float)o.a, (float)o.way / 256);
        o.rgb = glass_between(
            o.own, glass_rgb(glass_plate(rail, (float)o.lit / 255, o.rgb, o.sung), kGlassFlat), t.to);
        o.a = (int)std::lround(t.a);
    }
#else
    std::vector<Op> parts;
    auto like = [](const Op& p, const Op& o) {
        return p.rgb == o.rgb && p.lit == o.lit && p.sung == o.sung && p.own == o.own && p.own_a == o.own_a &&
               p.a == o.a;
    };
    for (int i = 0; i < plain->n; i++) {
        Op& o = plain->ops[i];
        if (o.plate == 1) {
            if (std::none_of(parts.begin(), parts.end(), [&](const Op& p) { return like(p, o); }))
                parts.push_back(o);
            const Rect b = op_bounds(o);
            const int x = (b.x0 + b.x1) / 2, y = (b.y0 + b.y1) / 2;
            const float open = f.glass.light * glass_open(x >= f.glass.edge, f.glass.level,
                                                          (float)x / kGlassPage, (float)y / kPortraitH);
            o.rgb = 0;
            o.a = (int)std::lround(glass_way((float)o.own_a, (float)o.a, open).a);
        }
    }
#endif
    const bool ok = frame_draw(*plain, c, src, sc);
#ifndef FD_ALSA
    LayerRef l;
    if (!src.layer(f.ops[f.n - 1].layer, l))
        return ok;
    std::bitset<Frame::kOps> bare;
    for (int i = 0; i < plain->n; i++) {
        Op& o = plain->ops[i];
        if (o.plate)
            continue;
        if (o.kind == OpKind::Quad && (o.bare || f.glass.ground(o.layer))) {
            Op fill;
            fill.id = o.id;
            fill.src = op_bounds(o);
            fill.clip = o.clip;
            fill.a = o.a;
            o = fill;
            bare.set((size_t)i);
        } else if (o.kind == OpKind::Fill && !o.layer && !o.veil && o.rgb == f.ground) {
            bare.set((size_t)i);
        }
    }
    const Surface to = c.surface();
    for (int k = 0; k < 2; k++) {
        plain->ground = k ? 0xFFFFFF : 0;
        for (int i = 0; i < plain->n; i++)
            if (bare[(size_t)i])
                plain->ops[i].rgb = plain->ground;
        if (!sc.glass_px[k]) {
            sc.glass_px[k] = std::make_unique<Buffer>();
            sc.glass_sc[k] = std::make_unique<FrameScratch>();
        }
        Canvas part(sc.glass_px[k]->surface());
        part.set_clip(c.clip());
        frame_draw(*plain, part, src, *sc.glass_sc[k]);
    }
    const Surface dark = sc.glass_px[0]->surface(), white = sc.glass_px[1]->surface();
    const Rect r = c.clip().intersect(to.rect()).intersect(kScreen);
    for (int y = r.y0; y < r.y1; y++)
        for (int x = r.x0; x < r.x1; x++) {
            const uint32_t d = LiveF::unpack(dark.at(x, y)), w = LiveF::unpack(white.at(x, y)),
                           p = LiveF::unpack(to.at(x, y));
            if (d == w)
                continue;
            const GlassRgb g = glass_at(f.glass, l.s, (float)x + 0.5f, (float)y + 0.5f);
            uint32_t out = 0;
            for (int sh = 16, i = 0; i < 3; sh -= 8, i++) {
                const int open = std::max((int)(w >> sh & 255) - (int)(d >> sh & 255), 0);
                const float v = (float)(p >> sh & 255) + g[(size_t)i] * (float)open;
                out |= (uint32_t)std::clamp((int)(v + 0.5f), 0, 255) << sh;
            }
            to.at(x, y) = LiveF::pack(out);
        }
    plain->ground = 0;
    for (int i = 0; i < plain->n; i++)
        if (bare[(size_t)i])
            plain->ops[i].rgb = 0;
    for (const Op& q : parts) {
        for (int i = 0; i < plain->n; i++)
            if (f.ops[i].plate == 1)
                plain->ops[i].rgb = like(f.ops[i], q) ? 0xFFFFFF : 0;
        if (!sc.glass_px[2]) {
            sc.glass_px[2] = std::make_unique<Buffer>();
            sc.glass_sc[2] = std::make_unique<FrameScratch>();
        }
        const Surface mask = sc.glass_px[2]->surface();
        Canvas part(mask);
        part.set_clip(c.clip());
        frame_draw(*plain, part, src, *sc.glass_sc[2]);
        for (int y = r.y0; y < r.y1; y++)
            for (int x = r.x0; x < r.x1; x++) {
                const uint32_t d = LiveF::unpack(dark.at(x, y)), w = LiveF::unpack(mask.at(x, y)),
                               p = LiveF::unpack(to.at(x, y));
                if (d == w)
                    continue;
                const GlassRgb g = glass_at(f.glass, l.s, (float)x + 0.5f, (float)y + 0.5f, &q);
                uint32_t out = 0;
                for (int sh = 16, i = 0; i < 3; sh -= 8, i++) {
                    const int open = std::max((int)(w >> sh & 255) - (int)(d >> sh & 255), 0);
                    const float v = (float)(p >> sh & 255) + g[(size_t)i] * (float)open;
                    out |= (uint32_t)std::clamp((int)(v + 0.5f), 0, 255) << sh;
                }
                to.at(x, y) = LiveF::pack(out);
            }
    }
#endif
    return ok;
}

}

bool frame_draw(const Frame& f, Canvas& c, const FrameSources& src, FrameScratch& sc)
{
    if (f.glass.on)
        return glass_draw(f, c, src, sc);
    bool ink_on = sc.ink_on;
    sc.ink_on = false;
    sc.plated = plate_step(f, src, sc);
    sc.veil_at = -1;
    sc.frames++;
    sc.owed.reset();
    lend_check(f, src, sc);
    Tgt t{c.surface(), c.mask(), c.clip()};
    int first = 0;
    while (first < f.n && f.ops[first].kind == OpKind::End)
        first++;
    Plan pl;
    bool ink = false, held = false;
    {
        prof::Scope pp(prof::FramePlan);
        plan_frame(f, t, src, sc, first, pl);
        ink = ink_on && ground_used(f, t, pl);
        held = ink && ink_held(f, t, sc);
        sc.ink_held_now = held;
        ground_rows(f, c, src, pl, sc, first, held);
        owned_ground(f, t, pl, sc);
    }
    bool ok = true;
    sc.scrim_used = false;
    sc.mv_used = false;
    if (too_deep(f, sc)) {
        c.ground(c.clip(), f.ground);
        ok = false;
    } else if (pl.pan.bad >= 0) {
        c.ground(c.clip(), f.ground);
        ok = false;
        if (!sc.pan_said) {
            sc.pan_said = true;
            fprintf(stderr, "funeos: frame pan clause unread: op %d %s\n", pl.pan.bad, pl.pan.why);
        }
    } else {
        draw_range(f, 0, f.n, t, 0, 0, kScreen, src, sc, 0, 0, first, ok, pl.on ? &pl : nullptr);
    }
    if (ink)
        ink_write(f, t, sc, held);
    else if (ink_on)
        sc.inked.ok = false;
    if (!sc.scrim_used)
        sc.drop_scrim();
    if (!sc.mv_used && !sc.plated)
        sc.drop_mv();
    sc.plated = false;
    return ok;
}

bool window_seed(FrameScratch& sc, const Frame& f, const FrameSources& src, uint16_t layer, uint32_t version,
                 const Surface& from)
{
    PaintedExt e;
    const Op *end = f.ops + f.n, *o = std::find_if(f.ops, end, [&](const Op& q) {
        return q.kind == OpKind::Quad && q.layer == layer;
    });
    if (o == end || !sc.windows_on || sc.window(layer) || !from.px || from.w != kPortraitW || from.h != kPortraitH ||
        !src.extent(layer, e) || !window_kind(e) || !e.opaque || e.secret || !same_rect(e.r, kScreen))
        return false;
    lend_check(f, src, sc);
    FrameScratch::Window* w = window_place(sc, layer, e, 0, kPortraitH, false, true);
    if (!w && (!e.copy || !sc.copies))
        return false;
    prof::Scope pc(prof::Copy);
    if (!w) {
        FrameScratch::CopySlot& cs = sc.copy_slot(layer, o->id);
        if (cs.secret)
            sc.copy_wipe(cs);
        cs.px.resize((size_t)kPortraitW * kPortraitH);
        std::vector<Pix>().swap(cs.under);
        std::vector<uint8_t>().swap(cs.m);
        for (int y = 0; y < kPortraitH; y++)
            copy_px(cs.px.data() + (size_t)y * kPortraitW, from.row(y), kPortraitW);
        cs.key = FrameScratch::CopyKey{layer, o->id, version, e.gen, e.epoch, 256, 0, 0, kScreen};
        cs.whole = kScreen;
        cs.used = sc.frames;
        cs.ok = true;
        cs.owing = cs.secret = false;
        return true;
    }
    Surface to = surface_of(window_px(sc, *w), kPortraitW, kPortraitH);
    for (int y = 0; y < kPortraitH; y++)
        copy_px(to.row(y), from.row(y), kPortraitW);
    w->version = version;
    w->p0 = w->p1 = 0;
    window_wrote(sc, *w);
    return true;
}

namespace {

struct Fnv {
    uint64_t h = 1469598103934665603ull;
    template <class T> void put(T v)
    {
        const auto* b = reinterpret_cast<const unsigned char*>(&v);
        for (size_t i = 0; i < sizeof v; i++)
            h = (h ^ b[i]) * 1099511628211ull;
    }
    void rect(Rect r)
    {
        put(r.x0);
        put(r.y0);
        put(r.x1);
        put(r.y1);
    }
};

void hash_op(Fnv& h, const Op& o, bool member, int depth)
{
    h.put((int)o.kind);
    h.put(o.id);
    h.put(o.layer);
    h.rect(o.src);
    h.rect(o.bounds);
    h.put(o.xf.x);
    h.put(o.xf.y);
    h.put(o.xf.rows_y());
    h.put(o.xf.scale);
    h.put(o.xf.angle);
    h.put(o.xf.hinge);
    h.put(o.xf.d);
    h.put(o.xf.swivel);
    h.put(o.xf.eye);
    h.put(o.xf.camera());
    h.put(o.xf.z);
    h.put(o.xf.hom != nullptr);
    for (int k = 0; o.xf.hom && k < 9; k++)
        h.put(o.xf.hom->h[k]);
    h.put(o.a);
    h.rect(o.clip);
    h.put((int)o.sample);
    h.put((int)o.blend);
    h.put(o.rgb);
    if (o.gain != 256 || o.lift) {
        h.put(o.gain);
        h.put(o.lift);
    }
    if (o.post_a) {
        h.put(o.post_a);
        h.put(o.post_v);
    }
    h.put(o.frozen);
    h.put(o.part);
    h.put(o.rest);
    h.put(o.level);
    if (o.stands)
        h.put(o.stands);
    if (o.area)
        h.put(o.area);
    if (o.turn)
        h.put(o.turn);
    if (o.cut)
        h.put(o.cut);
    if (o.seam != Seam::None)
        h.put(o.seam);
    if (o.solid || o.luma || o.inner || o.ox || o.oy) {
        h.put(o.solid);
        h.put(o.luma);
        h.put(o.inner);
        h.put(o.ox);
        h.put(o.oy);
    }
    if (o.plate) {
        h.put(o.plate);
        h.put(o.lit);
        h.put(o.sung);
        h.put(o.own);
        h.put(o.own_a);
        h.put(o.way);
    }
    if (o.over_of)
        h.put(o.over_of);
    h.put(member ? o.version : 0u);
    h.put(depth);
}

void hash_tuple(Fnv& h, const GroupTuple& t)
{
    h.put(t.px);
    h.put(t.w);
    h.put(t.h);
    h.put(t.stride);
    h.put(t.mask);
    h.put(t.key);
    h.put((int)t.fmt);
    h.put(t.ox);
    h.put(t.oy);
    h.put(t.mip);
    h.put(t.gen);
    h.put(t.ok);
}

GroupTuple tuple_of(const Op& o, const FrameSources& src)
{
    GroupTuple t;
    LayerRef l;
    if (o.kind != OpKind::Quad || !src.layer(o.layer, l))
        return t;
    t.px = l.s.px;
    t.w = l.s.w;
    t.h = l.s.h;
    t.stride = l.s.stride;
    t.mask = l.mask;
    t.key = l.key;
    t.fmt = l.fmt;
    t.ox = l.ox;
    t.oy = l.oy;
    t.mip = l.mip;
    t.gen = l.gen;
    t.ok = true;
    return t;
}

template <class Tuple> uint64_t hash_range(const Frame& f, int i, int end, Rect area, Tuple tuple)
{
#ifndef FD_ALSA
    if (frame_group_hash_force)
        return 1;
#endif
    Fnv h;
    hash_op(h, f.ops[i], false, 0);
    h.rect(area);
    int depth = 1;
    for (int k = i + 1; k < end; k++) {
        const Op& o = f.ops[k];
        depth -= o.kind == OpKind::End;
        hash_op(h, o, true, depth);
        depth += o.kind == OpKind::Group;
        if (o.kind == OpKind::Quad)
            hash_tuple(h, tuple(k));
    }
    return h.h;
}

}

#ifndef FD_ALSA
bool frame_group_hash_force = false;
#endif

bool frame_plate(const Op& o)
{
    return o.kind == OpKind::Group && o.layer && o.version && !o.frozen && o.xf.plain() && o.a > 0;
}

uint32_t frame_plate_version(const FrameScratch& sc, uint32_t version)
{
    return sc.plate ? sc.plate->shown : version;
}

void frame_plate_drop(FrameScratch& sc)
{
    if (sc.plate)
        plate_caches(sc);
    sc.plate.reset();
}

bool frame_group_keyed(const Op& o) { return o.kind == OpKind::Group && o.frozen && o.layer; }

Rect frame_group_area(const Frame& f, int i, int end)
{
    const Op& g = f.ops[i];
    return g.src.empty() ? range_bounds(f, i + 1, end, 1) : g.src;
}

void frame_group_copy(const Frame& f, int i, int end, const FrameSources& src, GroupCopy& out)
{
    out.valid = false;
    if (end >= f.n || end - i + 1 > Frame::kOps)
        return;
    out.f.reset(f.ground, f.label, f.phase, f.over, 0);
    for (int k = i; k <= end; k++) {
        Op& o = out.f.ops[out.f.n++];
        o = f.ops[k];
        if (o.xf.hom) {
            if (out.f.nh >= Frame::kHoms)
                return;
            out.f.homs[out.f.nh] = *o.xf.hom;
            o.xf.hom = &out.f.homs[out.f.nh++];
        }
        out.tuples[k - i] = tuple_of(f.ops[k], src);
    }
    out.area = frame_group_area(f, i, end);
    out.valid = true;
}

uint64_t frame_group_hash(const Frame& f, int i, int end, const FrameSources& src)
{
    if (end >= f.n)
        return 0;
    return hash_range(f, i, end, frame_group_area(f, i, end), [&](int k) { return tuple_of(f.ops[k], src); });
}

uint64_t frame_group_hash(const GroupCopy& held)
{
    if (!held.valid)
        return 0;
    return hash_range(held.f, 0, held.f.n - 1, held.area, [&](int k) { return held.tuples[k]; });
}

bool frame_group_same(const GroupCopy& held, const Frame& next, int ni, int nend, const FrameSources& src)
{
    if (!held.valid || nend >= next.n || held.f.n != nend - ni + 1 || !held.f.ops[0].same(next.ops[ni]) ||
        !same_rect(held.area, frame_group_area(next, ni, nend)))
        return false;
    for (int k = 1; k < held.f.n; k++) {
        const Op& a = held.f.ops[k];
        const Op& b = next.ops[ni + k];
        if (!a.same(b) || a.version != b.version || (a.kind == OpKind::Quad && !(held.tuples[k] == tuple_of(b, src))))
            return false;
    }
    return true;
}

Rect frame_group_damage(const GroupCopy& held, const Frame& next, int ni, int nend, const FrameSources& src)
{
    Rect area = nend < next.n ? frame_group_area(next, ni, nend) : Rect{};
    if (!held.valid || nend >= next.n)
        return area.unite(held.area);
    auto w = std::make_unique<FrameWalks>();
    if (!walk(held.f, 1, held.f.n - 1, w->prev) || !walk(next, ni + 1, nend, w->next))
        return area.unite(held.area);
    Rect d = damage_walks(held.f, next, src, &w->prev, &w->next, nullptr);
    for (int i = 0; i < w->next.nl; i++) {
        const Entry& e = w->next.leaves[i];
        const Entry* p = find(w->prev.leaves, w->prev.nl, e.key);
        const Op& no = next.ops[e.op];
        if (p && no.kind == OpKind::Quad && held.f.ops[p->op].same(no) && held.f.ops[p->op].version == no.version &&
            !(held.tuples[p->op] == tuple_of(no, src)))
            d = d.unite(p->b).unite(e.b);
    }
    return d;
}

}
