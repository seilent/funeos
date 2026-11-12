#include "gllower.h"

#include <algorithm>
#include <cmath>

#include "../gfx/xform.h"

namespace fd {

namespace {

constexpr double kId[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};

Rect shifted(Rect r, fx dx, fx dy)
{
    int x = fx_round(dx), y = fx_round(dy);
    return {r.x0 + x, r.y0 + y, r.x1 + x, r.y1 + y};
}

bool unbounded(Rect r)
{
    return r.x0 <= kNoClip.x0 / 2 && r.y0 <= kNoClip.y0 / 2 && r.x1 >= kNoClip.x1 / 2 && r.y1 >= kNoClip.y1 / 2;
}

Rect mapped(const double* m, Rect r, bool centres = false)
{
    if (std::equal(m, m + 9, kId) || unbounded(r) || r.empty())
        return r;
    double x0 = 1e18, y0 = 1e18, x1 = -1e18, y1 = -1e18;
    for (int px : {r.x0, r.x1})
        for (int py : {r.y0, r.y1}) {
            double w = m[6] * px + m[7] * py + m[8];
            if (!(w > 0))
                return kNoClip;
            double u = (m[0] * px + m[1] * py + m[2]) / w, v = (m[3] * px + m[4] * py + m[5]) / w;
            x0 = std::min(x0, u);
            y0 = std::min(y0, v);
            x1 = std::max(x1, u);
            y1 = std::max(y1, v);
        }
    auto c = [](double v) { return std::clamp(v, -1e6, 1e6); };
    if (centres)
        return {(int)std::ceil(c(x0) - 0.5), (int)std::ceil(c(y0) - 0.5), (int)std::ceil(c(x1) - 0.5),
                (int)std::ceil(c(y1) - 0.5)};
    return {(int)std::floor(c(x0)), (int)std::floor(c(y0)), (int)std::ceil(c(x1)), (int)std::ceil(c(y1))};
}

GlRect gl_of(Rect r) { return GlRect{r.x0, r.y0, r.x1, r.y1}; }

int times(int a, int b) { return std::clamp((a * b + 128) >> 8, 0, (int)kGlAlphaOne); }

void rect_matrix(const double* gm, Rect r, float* m)
{
    double u[9] = {(double)(r.x1 - r.x0), 0, (double)r.x0, 0, (double)(r.y1 - r.y0), (double)r.y0, 0, 0, 1}, h[9];
    mat3_mul(gm, u, h);
    gl_homography(m, h, kPortraitW, kPortraitH);
}

void kernel_picks(double* fw, bool swivel)
{
    double row = swivel ? 0.5 : 0;
    double to[9] = {1, 0, 0.5, 0, 1, row, 0, 0, 1}, from[9] = {1, 0, -0.5, 0, 1, -row, 0, 0, 1}, t[9];
    mat3_mul(to, fw, t);
    mat3_mul(t, from, fw);
}

bool same(Rect a, Rect b) { return a.x0 == b.x0 && a.y0 == b.y0 && a.x1 == b.x1 && a.y1 == b.y1; }

bool joins(const Op& n, const Op& o)
{
    if (n.kind != OpKind::Quad || n.layer != o.layer || n.level != o.level || n.xf != o.xf || n.a != o.a ||
        n.sample != o.sample || n.blend != o.blend || n.frozen != o.frozen || !same(n.clip, o.clip))
        return false;
    Rect a = o.src, b = n.src;
    return (a.y0 == b.y0 && a.y1 == b.y1 && (a.x1 == b.x0 || b.x1 == a.x0)) ||
           (a.x0 == b.x0 && a.x1 == b.x1 && (a.y1 == b.y0 || b.y1 == a.y0));
}

bool screen_rect(const float* m, Rect& r)
{
    const float uv[4][2] = {{0, 0}, {1, 0}, {0, 1}, {1, 1}};
    float x[4], y[4];
    for (int k = 0; k < 4; k++)
        if (!gl_corner(m, uv[k][0], uv[k][1], kPortraitW, kPortraitH, &x[k], &y[k]))
            return false;
    auto near = [](float a, float b) { return std::fabs(a - b) < 1e-3f; };
    r = {(int)std::lround(x[0]), (int)std::lround(y[0]), (int)std::lround(x[3]), (int)std::lround(y[3])};
    return near(x[0], x[2]) && near(x[1], x[3]) && near(y[0], y[1]) && near(y[2], y[3]) && near(x[0], r.x0) &&
           near(y[0], r.y0) && near(x[3], r.x1) && near(y[3], r.y1) && r.x1 > r.x0 && r.y1 > r.y0;
}

void fuse(GlFrameCmd& c)
{
    if (c.count < 2)
        return;
    GlDraw& a = c.draws[c.count - 2];
    const GlDraw& b = c.draws[c.count - 1];
    if (a.op != GlOp::Quad || a.fmt != GlFmt::Opaque || a.alpha != kGlAlphaOne)
        return;
    if (b.op != GlOp::Fill && (b.op != GlOp::Strip || b.alpha != kGlAlphaOne))
        return;
    Rect ra, rb;
    if (!screen_rect(a.m, ra) || !screen_rect(b.m, rb) || !same(ra, rb))
        return;
    Rect ca = Rect{a.clip.x0, a.clip.y0, a.clip.x1, a.clip.y1}.intersect(ra);
    if (!same(ca, Rect{b.clip.x0, b.clip.y0, b.clip.x1, b.clip.y1}.intersect(rb)))
        return;
    a.clip = gl_of(ca);
    if (b.op == GlOp::Fill) {
        a.op = GlOp::ScrimMix;
        a.color = (b.alpha * 255 + 128) / 256 << 24 | (b.color & 0xFFFFFF);
    } else {
        a.op = GlOp::StripMix;
        a.src[1] = b.src[0];
        a.sub[1] = b.sub[0];
    }
    c.count--;
}

struct Lower {
    const Frame& f;
    const FrameSources& fs;
    const GlSources& s;
    GlFrameCmd& c;
    GlStale stale;
    GlLowered r = GlLowered::Ok;
    GlMiss miss;

    void fail(GlLowered v, int at, const Op& o, uint8_t why)
    {
        r = v;
        miss = GlMiss{at, o.id, o.layer, why};
    }

    GlDraw* add()
    {
        if (c.count >= kGlMaxDraws) {
            r = GlLowered::Cap;
            return nullptr;
        }
        GlDraw& g = c.draws[c.count++];
        g = GlDraw{};
        return &g;
    }

    bool over_strip(int gi, const GlSrc& src, const Box& q)
    {
        const GlDraw st = c.draws[gi - 1], p = c.draws[gi];
        Rect sc = rect_of(st.clip), pc = rect_of(p.clip);
        if (src.fmt != GlFmt::Opaque || p.alpha != kGlAlphaOne || !same(pc.intersect(sc), pc) || sc.empty())
            return false;
        Rect inner = centres(q).grow(-1).intersect(pc);
        if (inner.empty())
            return false;
        const Rect piece[4] = {{sc.x0, sc.y0, sc.x1, inner.y0},
                               {sc.x0, inner.y1, sc.x1, sc.y1},
                               {sc.x0, inner.y0, inner.x0, inner.y1},
                               {inner.x1, inner.y0, sc.x1, inner.y1}};
        c.count = (uint32_t)gi - 1;
        for (const Rect& r : piece) {
            if (r.empty())
                continue;
            GlDraw* g = add();
            if (!g)
                return true;
            *g = st;
            g->clip = gl_of(r);
        }
        if (GlDraw* g = add())
            *g = p;
        return true;
    }

    void bands(int gi, const GlSrc& src, const GlRect& sub, const Box& q)
    {
        struct Run {
            int t0, t1, top, bot;
        };
        constexpr int kMax = 8, kRuns = 128;
        Run runs[kRuns];
        const GlDraw p = c.draws[gi];
        Rect pc = rect_of(p.clip);
        int y0 = sub.y0, y1 = sub.y1, n = 0;
        double step = (q.y1 - q.y0) / (y1 - y0);
        int e = std::max(1, (int)std::ceil(step));
        auto row = [&](int t) { return (int)std::lround(q.y0 + (t - y0) * step); };
        for (int b = y0 / kGlInkRows; b * kGlInkRows < y1; b++) {
            if (b < src.bins && !src.ink[b])
                continue;
            int t0 = std::max(y0, b * kGlInkRows), t1 = std::min(y1, (b + 1) * kGlInkRows);
            if (n && runs[n - 1].t1 == t0) {
                runs[n - 1].t1 = t1;
            } else {
                if (n == kRuns)
                    return;
                runs[n++] = Run{t0, t1, 0, 0};
            }
        }
        for (int i = 0; i < n; i++) {
            runs[i].top = runs[i].t0 == y0 ? pc.y0 : std::max(pc.y0, row(runs[i].t0) - e);
            runs[i].bot = runs[i].t1 == y1 ? pc.y1 : std::min(pc.y1, row(runs[i].t1) + e);
        }
        auto join = [&](int i) {
            runs[i - 1].t1 = runs[i].t1;
            runs[i - 1].bot = runs[i].bot;
            std::copy(runs + i + 1, runs + n, runs + i);
            n--;
        };
        for (int i = 1; i < n;)
            if (runs[i].top <= runs[i - 1].bot)
                join(i);
            else
                i++;
        while (n > kMax) {
            int at = 1;
            for (int i = 2; i < n; i++)
                if (runs[i].top - runs[i - 1].bot < runs[at].top - runs[at - 1].bot)
                    at = i;
            join(at);
        }
        if (n == 1 && runs[0].t0 == y0 && runs[0].t1 == y1)
            return;
        cut_used = true;
        c.count = (uint32_t)gi;
        for (int i = 0; i < n; i++) {
            if (runs[i].top >= runs[i].bot)
                continue;
            GlDraw* g = add();
            if (!g)
                return;
            *g = p;
            g->clip = GlRect{pc.x0, runs[i].top, pc.x1, runs[i].bot};
        }
    }

    void pane(const GlSrc& src, const GlRect& sub)
    {
        int gi = (int)c.count - 1;
        const GlDraw& p = c.draws[gi];
        Box q;
        if (!cuts || !src.move || src.fold > 0 || (src.fmt != GlFmt::Premul && src.fmt != GlFmt::Opaque) ||
            p.op != GlOp::Quad || !axis_box(p.m, tw, th, q))
            return;
        if ((cuts & kGlCutMix) && gi > 0 && strip_at == gi - 1 && over_strip(gi, src, q)) {
            strip_at = -1;
            cut_used = true;
            return;
        }
        if ((cuts & kGlCutBands) && src.fmt == GlFmt::Premul && src.ink)
            bands(gi, src, sub, q);
    }

    void strip(const GlSrc& src)
    {
        int gi = (int)c.count - 1;
        GlDraw& g = c.draws[gi];
        Box a, b;
        if ((cuts & kGlCutMix) && src.move && gi > 0 && strip_at == gi - 1 && g.alpha == kGlAlphaOne &&
            axis_box(g.m, tw, th, a) && axis_box(c.draws[gi - 1].m, tw, th, b) && a.x0 <= b.x0 && a.y0 <= b.y0 &&
            a.x1 >= b.x1 && a.y1 >= b.y1 &&
            same(rect_of(c.draws[gi - 1].clip).intersect(rect_of(g.clip)), rect_of(c.draws[gi - 1].clip))) {
            c.draws[gi - 1] = g;
            c.count--;
            cut_used = true;
        }
        uint32_t n = c.count;
        fuse(c, tw, th);
        strip_at = c.count == n && src.move ? (int)c.count - 1 : -1;
    }

    void range(int i0, int i1, const double* gm, fx dx, fx dy, int ga, Rect clip, Rect sclip)
    {
        RetainedOps ro;
        for (int i = i0; i < i1 && r == GlLowered::Ok; i++) {
            Op o = f.ops[i];
            if (o.kind == OpKind::End)
                continue;
            Rect oc = shifted(o.clip, dx, dy).intersect(clip);
            if (o.kind == OpKind::Group) {
                int end = frame_group_end(f, i, i1);
                if (o.xf.plain() && o.a >= 256 && !o.frozen) {
                    range(i + 1, end, gm, dx + o.xf.x, dy + o.xf.y, ga, oc, sclip);
                } else if (o.xf.angle != 0 || o.frozen) {
                    r = GlLowered::Flatten;
                } else {
                    Xform g = o.xf;
                    g.x += dx;
                    g.y += dy;
                    double fw[9], m[9];
                    g.forward(fw);
                    mat3_mul(gm, fw, m);
                    Rect gs = o.src.empty() ? kNoClip : mapped(m, o.src, true);
                    range(i + 1, end, m, 0, 0, times(ga, o.a), kNoClip,
                          mapped(gm, oc).intersect(sclip).intersect(gs));
                }
                i = end;
                continue;
            }
            ro.n = 0;
            if (fs.retained(o, ro)) {
                for (int k = 0; k < ro.n && r == GlLowered::Ok; k++) {
                    const Op& q = ro.ops[k];
                    if (q.kind == OpKind::Paint || q.kind == OpKind::Group || q.kind == OpKind::End ||
                        (q.kind == OpKind::Quad && q.layer == 0)) {
                        fail(GlLowered::Missing, i, q, 1);
                        return;
                    }
                    leaf(i, i, q, gm, dx, dy, ga, oc, sclip);
                }
                continue;
            }
            if (o.kind == OpKind::Paint || (o.kind == OpKind::Quad && o.layer == 0)) {
                r = GlLowered::Paint;
                return;
            }
            int from = i;
            if (o.kind == OpKind::Quad)
                while (i + 1 < i1 && joins(f.ops[i + 1], o))
                    o.src = o.src.unite(f.ops[++i].src);
            leaf(from, i, o, gm, dx, dy, ga, clip, sclip);
        }
    }

    void leaf(int from, int at, const Op& o, const double* gm, fx dx, fx dy, int ga, Rect clip, Rect sclip)
    {
        if (o.a <= 0)
            return;
        Rect oc = shifted(o.clip, dx, dy).intersect(clip);
        Rect dc = mapped(gm, oc).intersect(sclip).intersect(kScreen);
        if (dc.empty())
            return;
        if (o.kind == OpKind::Fill && o.layer) {
            const Rect* rs = nullptr;
            int nr = 0;
            if (!fs.rects(o.layer, rs, nr)) {
                fail(GlLowered::Missing, from, o, 2);
                return;
            }
            Rect rr = shifted(o.src, dx, dy);
            for (int k = 0; k < nr && r == GlLowered::Ok; k++) {
                Rect rk = shifted(rs[k], dx, dy).intersect(rr);
                Rect dk = dc.intersect(mapped(gm, rk));
                if (rk.empty() || dk.empty())
                    continue;
                GlDraw* g = add();
                if (!g)
                    return;
                g->op = GlOp::Fill;
                g->color = 0xFF000000u | (o.rgb & 0xFFFFFF);
                g->alpha = (uint32_t)times(ga, o.a);
                g->clip = gl_of(dk);
                rect_matrix(gm, rk, g->m);
            }
            return;
        }
        if (o.kind == OpKind::Fill) {
            Rect rr = shifted(o.src, dx, dy);
            dc = dc.intersect(mapped(gm, rr));
            if (rr.empty() || dc.empty())
                return;
            GlDraw* g = add();
            if (!g)
                return;
            g->op = GlOp::Fill;
            g->color = 0xFF000000u | (o.rgb & 0xFFFFFF);
            g->alpha = (uint32_t)times(ga, o.a);
            g->clip = gl_of(dc);
            rect_matrix(gm, rr, g->m);
            fuse(c);
            return;
        }
        Xform q = o.xf;
        q.x += dx;
        q.y += dy;
        bool kernel = o.kind == OpKind::Quad && o.sample == Sample::Nearest && q.angle != 0;
        double qf[9] = {};
        if (o.kind == OpKind::Quad) {
            q.forward(qf, kernel);
            if (std::all_of(qf, qf + 9, [](double v) { return v == 0; }))
                return;
        }
        GlSrc src;
        if (!s.source(o, src)) {
            fail(GlLowered::Missing, from, o, 3);
            return;
        }
        if (src.hold) {
            fail(GlLowered::Hold, from, o, 4);
            return;
        }
        if (src.stale)
            stale.set((size_t)from);
        for (int k = from + 1; k <= at; k++) {
            GlSrc joined;
            if (s.source(f.ops[k], joined) && joined.stale)
                stale.set((size_t)k);
        }
        GlRect sub;
        double fw[9];
        if (o.kind == OpKind::Strip && (cuts & kGlCutMix) && src.move && src.flat >= 0 && (uint32_t)src.flat == c.ground &&
            c.count == 0) {
            cut_used = true;
            return;
        }
        if (o.kind == OpKind::Strip) {
            Rect rr = shifted(o.src, dx, dy);
            sub = GlRect{src.tx, src.ty, src.tx + 1, src.ty + std::min(rr.y1 - rr.y0, src.h)};
            if (rr.empty() || sub.y1 <= sub.y0)
                return;
            double u[9] = {(double)(rr.x1 - rr.x0), 0, (double)rr.x0, 0, (double)(sub.y1 - sub.y0), (double)rr.y0, 0, 0,
                           1};
            mat3_mul(gm, u, fw);
        } else {
            sub = gl_sub(o, src);
            if (sub.x1 <= sub.x0 || sub.y1 <= sub.y0)
                return;
            if (src.rows >= 0 && sub.y1 > src.ty + src.rows) {
                fail(GlLowered::Hold, from, o, 5);
                return;
            }
            mat3_mul(gm, qf, fw);
            if (kernel)
                kernel_picks(fw, q.swivel);
        }
        GlDraw* g = add();
        if (!g)
            return;
        g->op = o.kind == OpKind::Strip ? GlOp::Strip : GlOp::Quad;
        g->src[0] = src.slot;
        g->sub[0] = sub;
        g->alpha = (uint32_t)times(ga, o.a);
        g->filter = o.kind == OpKind::Quad && o.sample == Sample::Linear ? GlFilter::Linear : GlFilter::Nearest;
        g->fmt = src.fmt;
        if (src.fmt == GlFmt::Cover)
            g->color = 0xFF000000u | (o.rgb & 0xFFFFFF);
        g->blend = o.blend == Blend::Copy && src.fmt == GlFmt::Opaque && g->alpha == kGlAlphaOne ? GlBlend::Copy
                                                                                                : GlBlend::Over;
        g->clip = gl_of(dc);
        if (o.kind == OpKind::Strip) {
            gl_homography(g->m, fw, kPortraitW, kPortraitH);
            fuse(c);
        } else {
            gl_quad(fw, src, sub, g->m);
        }
    }
};

}

bool gl_padded(const Op& o, const GlSrc& s)
{
    bool part = o.part && !o.xf.hom && !o.xf.swivel && o.xf.angle == 0 && o.xf.scale > 0 && o.blend != Blend::Copy &&
                gl_lane(s.fmt) < 0;
    return o.sample == Sample::Linear && !part;
}

GlRect gl_sub(const Op& o, const GlSrc& s)
{
    auto lo = [&](int v, double o0) { return (int)std::floor((v - o0) / s.step + 1e-9); };
    auto hi = [&](int v, double o0) { return (int)std::ceil((v - o0) / s.step - 1e-9); };
    int x0 = lo(o.src.x0, s.x0), y0 = lo(o.src.y0, s.y0), x1 = hi(o.src.x1, s.x0), y1 = hi(o.src.y1, s.y0);
    bool part = o.part && !o.xf.hom && !o.xf.swivel && o.xf.angle == 0 && o.xf.scale > 0 && o.blend != Blend::Copy &&
                s.fmt != GlFmt::Cover;
    if (o.sample == Sample::Linear && !part) {
        x0--;
        y0--;
        x1++;
        y1++;
    }
    x0 = std::clamp(x0, 0, s.w);
    x1 = std::clamp(x1, 0, s.w);
    y0 = std::clamp(y0, 0, s.h);
    y1 = std::clamp(y1, 0, s.h);
    return GlRect{s.tx + x0, s.ty + y0, s.tx + x1, s.ty + y1};
}

void gl_quad(const double* fwd, const GlSrc& s, const GlRect& sub, float* m)
{
    double u[9] = {(sub.x1 - sub.x0) * s.step, 0, s.x0 + (sub.x0 - s.tx) * s.step, 0, (sub.y1 - sub.y0) * s.step,
                   s.y0 + (sub.y0 - s.ty) * s.step, 0, 0, 1};
    double h[9];
    mat3_mul(fwd, u, h);
    gl_homography(m, h, kPortraitW, kPortraitH);
}

GlLowered gl_lower(const Frame& f, const FrameSources& fs, const GlSources& s, GlFrameCmd& out, GlStale* stale,
                   GlMiss* miss)
{
    out = GlFrameCmd{};
    out.ground = f.ground & 0xFFFFFF;
    Rect d = (f.flags & kFrameFull) || f.damage.empty() ? kScreen : f.damage.intersect(kScreen);
    out.damage = gl_of(d);
    if (f.over_cap || f.over_depth)
        return GlLowered::Cap;
    Lower l{f, fs, s, out};
    l.range(0, f.n, kId, 0, 0, (int)kGlAlphaOne, kNoClip, kScreen);
    if (stale)
        *stale = l.stale;
    if (miss)
        *miss = l.miss;
    return l.r;
}

void gl_mark_stale(Frame& f, const GlStale& stale)
{
    for (int i = 0; i < f.n; i++)
        if (stale[(size_t)i])
            f.ops[i].version ^= 0x80000000u;
}

}
