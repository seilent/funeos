#include "gllower.h"

#include <algorithm>
#include <cmath>
#include <utility>
#include <vector>

#include "../core/log.h"
#include "../gfx/xform.h"
#include "backend.h"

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

void rect_matrix(const double* gm, Rect r, float* m, float tw, float th)
{
    double u[9] = {(double)(r.x1 - r.x0), 0, (double)r.x0, 0, (double)(r.y1 - r.y0), (double)r.y0, 0, 0, 1}, h[9];
    mat3_mul(gm, u, h);
    gl_homography(m, h, tw, th);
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
        n.sample != o.sample || n.blend != o.blend || n.frozen != o.frozen || n.gain != o.gain || n.lift != o.lift ||
        n.post_a != o.post_a || n.post_v != o.post_v || n.copy != o.copy || n.known != o.known || n.under || o.under ||
        n.ox != o.ox || n.oy != o.oy || n.luma != o.luma || n.solid != o.solid || n.cut != o.cut ||
        n.stands != o.stands || n.turn != o.turn || n.plate != o.plate || n.lit != o.lit ||
        ((n.cut || n.plate) && n.rgb != o.rgb) || !same(n.clip, o.clip))
        return false;
    Rect a = o.src, b = n.src;
    return (a.y0 == b.y0 && a.y1 == b.y1 && (a.x1 == b.x0 || b.x1 == a.x0)) ||
           (a.x0 == b.x0 && a.x1 == b.x1 && (a.y1 == b.y0 || b.y1 == a.y0));
}

bool screen_rect(const float* m, float tw, float th, Rect& r)
{
    const float uv[4][2] = {{0, 0}, {1, 0}, {0, 1}, {1, 1}};
    float x[4], y[4];
    for (int k = 0; k < 4; k++)
        if (m[3] * uv[k][0] + m[7] * uv[k][1] + m[15] <= 0 || !gl_corner(m, uv[k][0], uv[k][1], tw, th, &x[k], &y[k]))
            return false;
    auto near = [](float a, float b) { return std::fabs(a - b) < 1e-3f; };
    r = {(int)std::lround(x[0]), (int)std::lround(y[0]), (int)std::lround(x[3]), (int)std::lround(y[3])};
    return near(x[0], x[2]) && near(x[1], x[3]) && near(y[0], y[1]) && near(y[2], y[3]) && near(x[0], r.x0) &&
           near(y[0], r.y0) && near(x[3], r.x1) && near(y[3], r.y1) && r.x1 > r.x0 && r.y1 > r.y0;
}

struct Box {
    double x0 = 0, y0 = 0, x1 = 0, y1 = 0;
};

bool axis_box(const float* m, float tw, float th, Box& b)
{
    const float uv[4][2] = {{0, 0}, {1, 0}, {0, 1}, {1, 1}};
    float x[4], y[4];
    for (int k = 0; k < 4; k++)
        if (!gl_corner(m, uv[k][0], uv[k][1], tw, th, &x[k], &y[k]))
            return false;
    auto near = [](float a, float b) { return std::fabs(a - b) < 1e-3f; };
    b = Box{std::min(x[0], x[3]), std::min(y[0], y[3]), std::max(x[0], x[3]), std::max(y[0], y[3])};
    return near(x[0], x[2]) && near(x[1], x[3]) && near(y[0], y[1]) && near(y[2], y[3]) && b.x1 > b.x0 && b.y1 > b.y0;
}

Rect centres(const Box& b)
{
    auto c = [](double v) { return (int)std::ceil(std::clamp(v, -1e6, 1e6) - 0.5); };
    return {c(b.x0), c(b.y0), c(b.x1), c(b.y1)};
}

Rect rect_of(const GlRect& r) { return {r.x0, r.y0, r.x1, r.y1}; }

bool solid(const GlDraw& g)
{
    return g.alpha == kGlAlphaOne && (g.bare != kGlPlate || g.scrim_k == kGlAlphaOne) &&
           ((g.op == GlOp::Mix && g.fmt == GlFmt::Opaque) || (g.op == GlOp::Quad && g.fmt == GlFmt::Opaque) ||
            (g.op == GlOp::Strip && g.fmt == GlFmt::Opaque) ||
            ((g.op == GlOp::ScrimMix || g.op == GlOp::ScrimOver) && g.fmt == GlFmt::Opaque) ||
            (g.op == GlOp::Fill && (g.color >> 24) == 255));
}

float cell_scale(const GlDraw& g, float tw, float th)
{
    const GlRect& s = g.sub[0];
    return std::fabs(g.m[0] * g.m[5]) * tw * th / (4.0f * (float)(s.x1 - s.x0) * (float)(s.y1 - s.y0));
}

uint32_t dim_color(const GlDraw& dim) { return (dim.alpha * 255 + 128) / 256 << 24 | (dim.color & 0xFFFFFF); }

bool page_dim(GlFrameCmd& c, float tw, float th)
{
    if (c.count < 2)
        return false;
    const Rect all{0, 0, (int)tw, (int)th};
    auto quad = [&](const GlDraw& g) {
        return g.op == GlOp::Quad && g.src[0] && g.filter != GlFilter::Turn && !gl_toned(g) &&
               ((g.blend == GlBlend::Over && g.fmt == GlFmt::Premul) ||
                (g.fmt == GlFmt::Opaque && (g.blend == GlBlend::Over || g.alpha == kGlAlphaOne)));
    };
    auto whole = [&](const GlDraw& g) {
        Rect r;
        return screen_rect(g.m, tw, th, r) && same(r.intersect(rect_of(g.clip)), all);
    };
    auto covers = [&](const GlDraw& g) {
        const float uv[4][2] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};
        const Rect clip = rect_of(g.clip).intersect(all);
        float x[4], y[4], x0 = tw, y0 = th, x1 = 0, y1 = 0, twice = 0;
        for (int k = 0; k < 4; k++) {
            if (g.m[3] * uv[k][0] + g.m[7] * uv[k][1] + g.m[15] <= 0 ||
                !gl_corner(g.m, uv[k][0], uv[k][1], tw, th, &x[k], &y[k]))
                return clip.empty() ? 0.0f : (float)(clip.x1 - clip.x0) * (float)(clip.y1 - clip.y0);
            x0 = std::min(x0, std::clamp(x[k], 0.0f, tw));
            y0 = std::min(y0, std::clamp(y[k], 0.0f, th));
            x1 = std::max(x1, std::clamp(x[k], 0.0f, tw));
            y1 = std::max(y1, std::clamp(y[k], 0.0f, th));
        }
        for (int k = 0; k < 4; k++)
            twice += x[k] * y[(k + 1) % 4] - x[(k + 1) % 4] * y[k];
        Rect r = Rect{(int)std::floor(x0), (int)std::floor(y0), (int)std::ceil(x1), (int)std::ceil(y1)}.intersect(clip);
        return r.empty() ? 0.0f : std::min(std::fabs(twice) / 2, (float)(r.x1 - r.x0) * (float)(r.y1 - r.y0));
    };
    GlDraw& page = c.draws[0];
    const GlDraw& dim = c.draws[c.count - 1];
    bool clear = board::kGlPageOver && dim.color == (0xFF000000u | c.ground);
    if (dim.op != GlOp::Fill || dim.alpha == 0 || dim.alpha >= kGlAlphaOne || (!clear && c.count < 3) ||
        !quad(page) || page.fmt != GlFmt::Opaque || page.alpha != kGlAlphaOne || !whole(page) || !whole(dim))
        return false;
    float over = 0;
    for (uint32_t i = 1; i + 1 < c.count; i++) {
        const GlDraw& g = c.draws[i];
        if (!quad(g))
            return false;
        for (const GlCell *k = c.cells + gl_cell_at(g), *end = k + gl_cells(g); k < end; k++)
            over += (float)(k->x1 - k->x0) * (float)(k->y1 - k->y0) * cell_scale(g, tw, th);
        if (!gl_cells(g))
            over += covers(g);
    }
    if (over > tw * th + 1)
        return false;
    for (uint32_t i = 1; i + 1 < c.count; i++) {
        c.draws[i].op = GlOp::ScrimMix;
        c.draws[i].color = dim_color(dim);
    }
    if (clear) {
        page.alpha = kGlAlphaOne - dim.alpha;
        page.blend = GlBlend::Over;
    } else {
        page.op = GlOp::ScrimMix;
        page.color = dim_color(dim);
    }
    page.clip = gl_of(all);
    c.count--;
    return true;
}

void fuse(GlFrameCmd& c, float tw, float th, int skip)
{
    if (c.count < 2 || (int)c.count - 2 == skip)
        return;
    GlDraw& a = c.draws[c.count - 2];
    const GlDraw& b = c.draws[c.count - 1];
    if constexpr (kGlPartLayer)
        if (a.op == GlOp::Quad && a.src[0] == 0)
            return;
    if (a.op != GlOp::Quad || a.filter == GlFilter::Turn || a.fmt != GlFmt::Opaque || a.alpha != kGlAlphaOne ||
        gl_toned(a))
        return;
    if (b.op != GlOp::Fill && (b.op != GlOp::Strip || b.alpha != kGlAlphaOne))
        return;
    if (a.bare && !b.bare)
        return;
    Rect ra, rb;
    if (!screen_rect(a.m, tw, th, ra) || !screen_rect(b.m, tw, th, rb) || !same(ra, rb))
        return;
    Rect ca = Rect{a.clip.x0, a.clip.y0, a.clip.x1, a.clip.y1}.intersect(ra);
    if (!same(ca, Rect{b.clip.x0, b.clip.y0, b.clip.x1, b.clip.y1}.intersect(rb)))
        return;
    a.clip = gl_of(ca);
    if (b.op == GlOp::Fill) {
        a.op = GlOp::ScrimMix;
        a.color = dim_color(b);
    } else {
        a.op = GlOp::StripMix;
        a.src[1] = b.src[0];
        a.sub[1] = b.sub[0];
    }
    c.count--;
}

void fuse_over(GlFrameCmd& c, float tw, float th, int skip)
{
    if (c.count < 2 || (int)c.count - 2 == skip)
        return;
    GlDraw& a = c.draws[c.count - 2];
    GlDraw& b = c.draws[c.count - 1];
    if (a.op != GlOp::ScrimMix || a.fmt != GlFmt::Opaque || a.alpha != kGlAlphaOne || a.filter != GlFilter::Nearest ||
        a.sub[1].x0 < a.sub[1].x1)
        return;
    if (b.op != GlOp::Quad || (b.fmt != GlFmt::Premul && b.fmt != GlFmt::Opaque) || b.blend != GlBlend::Over ||
        b.filter != GlFilter::Nearest || gl_toned(b) || b.src[0] == 0 ||
        b.sub[1].x0 < b.sub[1].x1 || solid(b) || a.bare != b.bare)
        return;
    Rect ra, rb;
    if (!screen_rect(a.m, tw, th, ra) || !screen_rect(b.m, tw, th, rb) || ra.x0 != rb.x0 || ra.x1 != rb.x1)
        return;
    const GlRect sa = a.sub[0], sb = b.sub[0];
    if (sa.x1 - sa.x0 != ra.x1 - ra.x0 || sa.y1 - sa.y0 != ra.y1 - ra.y0 || sb.x1 - sb.x0 != rb.x1 - rb.x0 ||
        sb.y1 - sb.y0 != rb.y1 - rb.y0)
        return;
    Rect ov = ra.intersect(rb), ca = rect_of(a.clip), cb = rect_of(b.clip).intersect(rb);
    if (ov.empty() || !same(ca.intersect(ov), rect_of(b.clip).intersect(ov)) || (rb.y0 > ra.y0 && rb.y1 < ra.y1) ||
        !same(cb.intersect(ra), cb))
        return;
    GlDraw page = a;
    float h = (float)(ra.y1 - ra.y0), sy = (float)(ov.y1 - ov.y0) / h, oy = (float)(ov.y0 - ra.y0) / h;
    for (int i = 0; i < 4; i++) {
        a.m[12 + i] += a.m[4 + i] * oy;
        a.m[4 + i] *= sy;
    }
    Rect got;
    if (!screen_rect(a.m, tw, th, got) || !same(got, ov)) {
        a = page;
        return;
    }
    a.op = GlOp::ScrimOver;
    a.blend = GlBlend::Over;
    a.sub[0] = GlRect{sa.x0, sa.y0 + (ov.y0 - ra.y0), sa.x1, sa.y0 + (ov.y1 - ra.y0)};
    a.src[1] = b.src[0];
    a.sub[1] = GlRect{sb.x0, sb.y0 + (ov.y0 - rb.y0), sb.x1, sb.y0 + (ov.y1 - rb.y0)};
    a.sa[1] = b.alpha;
    a.clip = gl_of(ca.intersect(ov));
    Rect rest = rb.y0 > ra.y0 ? Rect{ra.x0, ra.y0, ra.x1, ov.y0} : Rect{ra.x0, ov.y1, ra.x1, ra.y1};
    Rect cr = ca.intersect(rest);
    if (cr.empty()) {
        c.count--;
        return;
    }
    b = page;
    b.clip = gl_of(cr);
}

Rect open_box(Rect d, const std::vector<Rect>& rs, bool any = false)
{
    std::vector<int> xs{d.x0, d.x1}, ys{d.y0, d.y1};
    for (const Rect& r : rs) {
        xs.push_back(std::clamp(r.x0, d.x0, d.x1));
        xs.push_back(std::clamp(r.x1, d.x0, d.x1));
        ys.push_back(std::clamp(r.y0, d.y0, d.y1));
        ys.push_back(std::clamp(r.y1, d.y0, d.y1));
    }
    std::sort(xs.begin(), xs.end());
    std::sort(ys.begin(), ys.end());
    Rect box;
    for (size_t a = 0; a + 1 < ys.size(); a++)
        for (size_t b = 0; b + 1 < xs.size(); b++) {
            if (ys[a] == ys[a + 1] || xs[b] == xs[b + 1])
                continue;
            int x = xs[b], y = ys[a];
            bool in = false;
            for (const Rect& r : rs)
                in = in || (x >= r.x0 && x < r.x1 && y >= r.y0 && y < r.y1);
            if (in)
                continue;
            box = box.unite(Rect{xs[b], ys[a], xs[b + 1], ys[a + 1]});
            if (any)
                return box;
        }
    return box;
}

constexpr int kGlassSeam = 2, kGlassHidden = glass_px(160) * glass_px(100);
constexpr size_t kGlassPieces = 6;

void glass_cut(std::vector<Rect>& rs, Rect d)
{
    std::vector<Rect> kept;
    for (const Rect& r : rs) {
        const Rect h = r.intersect(d);
        if (h.empty()) {
            kept.push_back(r);
            continue;
        }
        for (const Rect& p : {Rect{r.x0, r.y0, r.x1, h.y0}, Rect{r.x0, h.y0, h.x0, h.y1}, Rect{h.x1, h.y0, r.x1, h.y1},
                              Rect{r.x0, h.y1, r.x1, r.y1}})
            if (!p.empty())
                kept.push_back(p);
    }
    rs.swap(kept);
}

Rect glass_reach(const GlDraw& g, float tw, float th, Rect all)
{
    float lo[2] = {tw, th}, hi[2] = {};
    for (int k = 0; k < 4; k++) {
        const float u = (float)(k & 1), v = (float)(k >> 1);
        float at[2];
        if (g.m[3] * u + g.m[7] * v + g.m[15] <= 0 || !gl_corner(g.m, u, v, tw, th, &at[0], &at[1]))
            return all;
        for (int i = 0; i < 2; i++) {
            lo[i] = std::min(lo[i], at[i]);
            hi[i] = std::max(hi[i], at[i]);
        }
    }
    return Rect{(int)std::floor(std::max(lo[0], 0.0f)), (int)std::floor(std::max(lo[1], 0.0f)),
                (int)std::ceil(std::min(hi[0], tw)), (int)std::ceil(std::min(hi[1], th))}
        .intersect(all);
}

bool glass_page(const GlDraw& g)
{
    return g.op == GlOp::Quad && g.fmt == GlFmt::Opaque && g.alpha == kGlAlphaOne && !gl_toned(g) && !gl_cells(g) &&
           g.sub[1].x0 >= g.sub[1].x1;
}

bool glass_even(const GlDraw& g, Rect r)
{
    const GlRect& s = g.sub[0];
    return g.filter == GlFilter::Nearest && s.x1 - s.x0 == r.x1 - r.x0 && s.y1 - s.y0 == r.y1 - r.y0;
}

bool glass_scaled(const GlDraw& g, float tw, float th, Rect d)
{
    Box b;
    if (g.filter != GlFilter::Linear || !gl_upright(g.m) || g.m[0] < 0 || g.m[5] < 0 || !axis_box(g.m, tw, th, b))
        return false;
    const GlRect& s = g.sub[0];
    const double x = (b.x1 - b.x0) / (s.x1 - s.x0) / 2, y = (b.y1 - b.y0) / (s.y1 - s.y0) / 2;
    return d.x0 + 0.5 >= b.x0 + x && d.x1 - 0.5 <= b.x1 - x && d.y0 + 0.5 >= b.y0 + y && d.y1 - 0.5 <= b.y1 - y;
}

Rect glass_hides(const GlDraw& g, float tw, float th)
{
    Rect r;
    Box b;
    if (!solid(g) || g.bare == kGlAdd)
        return {};
    if (!screen_rect(g.m, tw, th, r)) {
        if (!gl_upright(g.m) || !axis_box(g.m, tw, th, b))
            return {};
        r = {(int)std::ceil(b.x0) + 1, (int)std::ceil(b.y0) + 1, (int)std::floor(b.x1) - 1,
             (int)std::floor(b.y1) - 1};
    }
    return r.intersect(rect_of(g.clip));
}

void glass_trim(GlFrameCmd& c, float tw, float th)
{
    auto area = [](const Rect& r) { return (r.x1 - r.x0) * (r.y1 - r.y0); };
    std::vector<Rect> hides, over, left, cut;
    for (uint32_t i = 0; i < c.count; i++)
        hides.push_back(glass_hides(c.draws[i], tw, th));
    for (uint32_t i = c.count - 1; i-- > 0;) {
        if (c.draws[i].bare != kGlLit)
            continue;
        const Rect d = rect_of(c.draws[i].clip);
        over.clear();
        for (size_t k = i + 1; k < hides.size(); k++)
            if (const Rect h = hides[k].intersect(d); !h.empty() && area(h) >= kGlassHidden)
                over.push_back(h);
        std::sort(over.begin(), over.end(), [&](const Rect& p, const Rect& q) { return area(p) > area(q); });
        left.assign(1, d);
        for (const Rect& h : over) {
            cut = left;
            glass_cut(cut, h);
            if (cut.size() <= kGlassPieces && c.count + cut.size() <= (size_t)kGlMaxDraws + 1)
                left.swap(cut);
        }
        const GlDraw g = c.draws[i];
        GlDraw *from = c.draws + i + 1, *end = c.draws + c.count;
        if (left.empty())
            std::copy(from, end, from - 1);
        else if (left.size() > 1)
            std::copy_backward(from, end, end + left.size() - 1);
        c.count = (uint32_t)(c.count + left.size() - 1);
        for (size_t k = 0; k < left.size(); k++) {
            c.draws[i + k] = g;
            c.draws[i + k].clip = gl_of(left[k]);
        }
    }
}

void glass_fuse(GlFrameCmd& c, float tw, float th)
{
    if (!c.count || c.draws[c.count - 1].op != GlOp::Glass || c.ground)
        return;
    const Rect all{0, 0, (int)tw, (int)th};
    std::vector<Rect> open{all}, laid;
    auto meets = [](const std::vector<Rect>& rs, Rect d) {
        return std::any_of(rs.begin(), rs.end(), [d](const Rect& r) { return !r.intersect(d).empty(); });
    };
    for (uint32_t i = 0; i + 1 < c.count; i++) {
        GlDraw& g = c.draws[i];
        Rect r;
        const bool flat = screen_rect(g.m, tw, th, r);
        const Rect d = rect_of(g.clip).intersect(flat ? r.intersect(all) : glass_reach(g, tw, th, all));
        if (d.empty())
            continue;
        const bool fill = g.op == GlOp::Fill && flat && solid(g);
        const bool lone = !meets(open, d) && !meets(laid, flat ? d : d.grow(-kGlassSeam));
        if (g.bare == kGlBare && (g.op == GlOp::Quad || g.op == GlOp::Strip) && lone) {
            g.bare = kGlAdd;
        } else if (g.bare == kGlBare &&
                   (fill || (glass_page(g) && ((flat && glass_even(g, r)) || glass_scaled(g, tw, th, d))))) {
            g.bare = kGlLit;
            g.clip = gl_of(d);
            glass_cut(open, d);
        } else if (g.bare == kGlBare) {
            open.push_back(d);
        } else if ((!g.bare || g.bare == kGlPlate) && flat && solid(g)) {
            glass_cut(open, d);
        }
        if (g.bare == kGlLit && fill)
            glass_cut(laid, d);
        else
            laid.push_back(d);
    }
    Rect box;
    for (const Rect& r : open)
        box = box.unite(r);
    c.draws[c.count - 1].clip = gl_of(box);
    glass_trim(c, tw, th);
}

}

bool gl_solid_covers(const GlFrameCmd& c, Rect area, float tw, float th)
{
    std::vector<Rect> rs;
    for (uint32_t i = 0; i < c.count; i++) {
        const GlDraw& g = c.draws[i];
        Rect r;
        if (solid(g) && screen_rect(g.m, tw, th, r))
            rs.push_back(r.intersect(rect_of(g.clip)));
    }
    return !rs.empty() && open_box(area, rs, true).empty();
}

namespace {

constexpr size_t kCoverRects = 8;

void drop_covered(GlFrameCmd& c, float tw, float th)
{
    std::vector<Rect> over, hit;
    bool gone[kGlMaxDraws] = {};
    for (int i = (int)c.count - 1; i >= 0; i--) {
        GlDraw& g = c.draws[i];
        Rect r;
        if (!screen_rect(g.m, tw, th, r))
            continue;
        Rect d = r.intersect(rect_of(g.clip));
        if (d.empty())
            continue;
        hit.clear();
        for (const Rect& o : over)
            if (!o.intersect(d).empty())
                hit.push_back(o);
        if (!hit.empty() && hit.size() <= kCoverRects) {
            Rect box = open_box(d, hit);
            if (box.empty()) {
                gone[i] = true;
                continue;
            }
            if (!same(box, d))
                g.clip = gl_of(box);
        }
        if (solid(g))
            over.push_back(d);
    }
    uint32_t n = 0;
    for (uint32_t i = 0; i < c.count; i++)
        if (!gone[i])
            c.draws[n++] = c.draws[i];
    c.count = n;
}

void first_plain(GlFrameCmd& c)
{
    GlDraw& g = c.draws[0];
    if (c.count && !c.ground && g.op == GlOp::Quad && g.src[0] && g.fmt == GlFmt::Opaque && g.alpha < kGlAlphaOne &&
        !gl_cells(g))
        g.blend = GlBlend::Copy;
}

bool first_covers(const GlFrameCmd& c, Rect area, float tw, float th)
{
    const GlDraw& g = c.draws[0];
    Rect r;
    return c.count && g.op == GlOp::Quad && g.blend == GlBlend::Copy && !gl_cells(g) && screen_rect(g.m, tw, th, r) &&
           same(r.intersect(rect_of(g.clip)).intersect(area), area);
}

void no_clear(GlFrameCmd& c, float tw, float th)
{
    const Rect area = rect_of(c.damage);
    if (gl_solid_covers(c, area, tw, th) || (board::kGlPageOver && first_covers(c, area, tw, th)))
        c.flags |= kGlCmdNoClear;
}

struct Lower {
    const Frame& f;
    const FrameSources& fs;
    const GlSources& s;
    GlFrameCmd& c;
    GlStale stale;
    GlLowered r = GlLowered::Ok;
    GlMiss miss;
    GlFlat* flat = nullptr;
    float tw = kPortraitW, th = kPortraitH;
    int cuts = 0;
    bool cut_used = false;
    int strip_at = -1, top = 0;
    const GlSrc* piece = nullptr;
    bool into = false;
    int composed_at = -1;
    GlStale may, over;

    Rect target() const { return {0, 0, (int)tw, (int)th}; }

    bool pass(int at)
    {
        if (!may[(size_t)at])
            return false;
        over.set((size_t)at);
        return true;
    }

    void fail(GlLowered v, int at, const Op& o, uint8_t why)
    {
        if (pass(at))
            return;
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

    template <class P> Rect extent(P&, const Op& o, const double* gm, fx dx, fx dy) const
    {
        if (o.kind == OpKind::Strip && o.xf.angle == 0)
            return mapped(gm, shifted(o.src, dx, dy));
        if ((o.kind != OpKind::Quad && o.kind != OpKind::Strip) || o.src.empty())
            return kNoClip;
        Xform q = o.xf;
        q.x += dx;
        q.y += dy;
        double qf[9], fw[9];
        q.forward(qf);
        mat3_mul(gm, qf, fw);
        return mapped(fw, o.src);
    }

    template <class P> bool part(P& p, int i, const Op& o, Rect q, uint8_t why)
    {
        if (!p.part_of(p.part_ctx, o, why))
            return false;
        if (p.part_emit) {
            if (i != p.part_at)
                return true;
            for (int k = 0; k < p.nparts; k++) {
                GlDraw* g = add();
                if (!g)
                    return true;
                const Rect& r = p.parts[k];
                g->op = GlOp::Quad;
                g->sub[0] = gl_of(r);
                g->fmt = GlFmt::Opaque;
                g->blend = GlBlend::Copy;
                g->clip = gl_of(r);
                gl_rect(g->m, (float)r.x0, (float)r.y0, (float)(r.x1 - r.x0), (float)(r.y1 - r.y0), tw, th);
            }
            strip_at = -1;
            return true;
        }
        if (q.empty() || o.a <= 0)
            return true;
        for (int k = 0; k < p.nparts;)
            if (p.nparts == kGlParts || !q.intersect(p.parts[k]).empty()) {
                q = q.unite(p.parts[k]);
                p.parts[k] = p.parts[--p.nparts];
                k = 0;
            } else {
                k++;
            }
        p.parts[p.nparts++] = q;
        p.part_at = i;
        p.part_id = o.id;
        return true;
    }

    void flatten(int i, int end, const Op& o, const double* gm, fx dx, fx dy, int ga, Rect oc, Rect sclip)
    {
        Rect area = frame_group_area(f, i, end);
        GlGroup gg;
        if (!flat || area.empty() || !s.group(f, i, end, fs, area, gg)) {
            if (pass(i))
                return;
            r = GlLowered::Flatten;
            miss.paint = i;
            return;
        }
        if (gg.inline_draw) {
            if (!o.xf.plain() || o.a < 256) {
                r = GlLowered::Flatten;
                miss.paint = i;
                return;
            }
            range(i + 1, end, gm, dx + o.xf.x, dy + o.xf.y, ga, oc, sclip);
            return;
        }
        int w = area.x1 - area.x0 + 2, h = area.y1 - area.y0 + 2;
        if (w > gg.s.w || h > gg.s.h) {
            r = GlLowered::Flatten;
            miss.paint = i;
            return;
        }
        if (!gg.held) {
            if (flat->used) {
                fail(GlLowered::Hold, i, o, 4);
                return;
            }
            flat->used = true;
            flat->key = gg.key;
            flat->buf = gg.buf;
            gl_clear(flat->cmd);
            flat->cmd.ground = gg.clear & 0xFFFFFF;
            Rect dm = gg.damage.intersect({0, 0, w, h});
            flat->cmd.damage = gl_of(dm.empty() ? Rect{0, 0, w, h} : dm);
            Lower in{f, fs, s, flat->cmd};
            in.tw = (float)gg.s.w;
            in.th = (float)gg.s.h;
            in.cuts = cuts;
            in.into = true;
            in.may = may;
            Rect local{1, 1, w - 1, h - 1};
            in.range(i + 1, end, kId, fx_int(1 - area.x0), fx_int(1 - area.y0), (int)kGlAlphaOne, local, local);
            cut_used = cut_used || in.cut_used;
            over |= in.over;
            if (in.r != GlLowered::Ok) {
                r = in.r;
                miss = in.miss;
                return;
            }
            flat->stale = in.stale.any();
            if (flat->stale)
                stale.set((size_t)i);
        }
        Rect dc = mapped(gm, oc).intersect(sclip).intersect(target());
        if (dc.empty() || o.a <= 0)
            return;
        Xform q = o.xf;
        q.x += dx;
        q.y += dy;
        bool kernel = o.sample == Sample::Nearest && q.angle != 0;
        double qf[9], fw[9];
        q.forward(qf, kernel);
        mat3_mul(gm, qf, fw);
        if (kernel)
            kernel_picks(fw, q.swivel);
        GlSrc qs = gg.s;
        qs.tx = qs.ty = 0;
        qs.w = w;
        qs.h = h;
        qs.x0 = area.x0 - 1;
        qs.y0 = area.y0 - 1;
        qs.step = 1;
        Op go = o;
        go.kind = OpKind::Quad;
        go.src = area;
        go.part = false;
        GlRect sub = gl_sub(go, qs);
        GlDraw* g = add();
        if (!g)
            return;
        g->op = GlOp::Quad;
        g->src[0] = qs.slot;
        g->sub[0] = sub;
        g->alpha = (uint32_t)times(ga, o.a);
        g->filter = o.sample == Sample::Linear ? GlFilter::Linear : GlFilter::Nearest;
        g->fmt = qs.fmt;
        g->blend = GlBlend::Over;
        g->clip = gl_of(dc);
        gl_quad(fw, qs, sub, g->m, tw, th);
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

    static constexpr int kInkCells = 64, kInkRuns = 3;

    static int ink_cells(const GlSrc& src, const GlRect& sub, Rect* out)
    {
        int n = 0, at = 0;
        uint32_t last = 0;
        for (int b = sub.y0 / kGlInkRows; b * kGlInkRows < sub.y1; b++) {
            uint32_t m = b < src.bins && src.ink[b] != kGlInkOwed ? src.ink[b] : kGlInkAll;
            m |= m << 1 & m >> 1;
            if (__builtin_popcount(m & ~(m << 1)) > kInkRuns)
                m = (2u << (31 - __builtin_clz(m))) - (1u << __builtin_ctz(m));
            if (m && m == last) {
                for (int i = at; i < n; i++)
                    out[i].y1 += kGlInkRows;
                continue;
            }
            last = m;
            at = n;
            for (int x = 0; x < kGlInkCols; x++) {
                if (!(m >> x & 1))
                    continue;
                if (n == kInkCells)
                    return -1;
                int x0 = x;
                while (x + 1 < kGlInkCols && m >> (x + 1) & 1)
                    x++;
                out[n++] = Rect{x0 * kGlInkW, b * kGlInkRows, x + 1 < kGlInkCols ? (x + 1) * kGlInkW : sub.x1,
                                (b + 1) * kGlInkRows};
            }
        }
        return n;
    }

    bool cells(const Op& o, const GlSrc& src, const GlRect& sub, const double* fw)
    {
        GlDraw& g = c.draws[c.count - 1];
        const Rect* rs = nullptr;
        Rect ink[kInkCells];
        int n = 0, dx = (int)std::lround(fw[2]), dy = (int)std::lround(fw[5]);
        const double at1[9] = {1, 0, (double)dx, 0, 1, (double)dy, 0, 0, 1};
        if (into || src.step != 1 || g.fmt != GlFmt::Premul || g.blend != GlBlend::Over)
            return false;
        bool still = g.filter == GlFilter::Nearest && std::equal(fw, fw + 9, at1);
        if (!still && (!(fw[0] > 0) || !(fw[4] > 0) || fw[1] != 0 || fw[3] != 0 || fw[6] != 0 || fw[7] != 0 ||
                       fw[8] != 1 || g.filter != GlFilter::Linear))
            return false;
        int tx = src.tx - (int)src.x0, ty = src.ty - (int)src.y0;
        Rect in = rect_of(g.clip);
        if (still) {
            in = shifted(in, fx_int(tx - dx), fx_int(ty - dy));
        } else {
            auto low = [&](int v, int ax) { return (int)std::floor((v - fw[ax ? 5 : 2]) / fw[ax ? 4 : 0]) - 1; };
            auto top = [&](int v, int ax) { return (int)std::ceil((v - fw[ax ? 5 : 2]) / fw[ax ? 4 : 0]) + 1; };
            in = Rect{low(in.x0, 0) + tx, low(in.y0, 1) + ty, top(in.x1, 0) + tx, top(in.y1, 1) + ty};
        }
        in = in.intersect(rect_of(sub));
        bool own = !fs.rects(o.layer, rs, n);
        if (!own && !still)
            return false;
        if (own) {
            n = src.inked && src.ink && (cuts & kGlCutBands) ? ink_cells(src, sub, ink) : -1;
            if (n < 0)
                return false;
            rs = ink;
            tx = ty = 0;
            cut_used = true;
        }
        uint32_t from = gl_cells_end(c), k = from;
        for (int i = 0; i < n; i++) {
            Rect t = Rect{rs[i].x0 + tx, rs[i].y0 + ty, rs[i].x1 + tx, rs[i].y1 + ty}.intersect(in);
            if (t.empty())
                continue;
            if (k == kGlCells) {
                static bool said = false;
                if (!own && !std::exchange(said, true))
                    log_info("funeos: gl cells: layer %u needs more than %u, drawn whole\n", (unsigned)o.layer,
                             kGlCells);
                return false;
            }
            c.cells[k++] = GlCell{(uint16_t)t.x0, (uint16_t)t.y0, (uint16_t)t.x1, (uint16_t)t.y1};
        }
        if (k == from) {
            c.count--;
            return true;
        }
        GlDraw* p = c.count > 1 ? &c.draws[c.count - 2] : nullptr;
        if (still && p && p->op == g.op && gl_cells(*p) && gl_cell_at(*p) + gl_cells(*p) == from &&
            p->src[0] == g.src[0] && p->alpha == g.alpha && p->filter == g.filter &&
            same(rect_of(p->sub[0]), rect_of(sub)) && std::equal(p->m, p->m + 16, g.m)) {
            from = gl_cell_at(*p);
            p->clip = gl_of(rect_of(p->clip).unite(rect_of(g.clip)));
            c.count--;
        } else {
            p = &g;
        }
        p->mode = gl_cell_mode(from, k - from);
        std::sort(c.cells + from, c.cells + k, [](const GlCell& a, const GlCell& b) { return a.y0 < b.y0; });
        return true;
    }

    void grain(const Op& o, const GlSrc& src, const GlRect& sub)
    {
        GlDraw& g = c.draws[c.count - 1];
        if (!o.grain.mode || into || gl_lane(g.fmt) < 0 || g.filter != GlFilter::Nearest || src.step != 1 ||
            !gl_upright(g.m))
            return;
        g.mode = o.grain.mode;
        g.sub[2] = GlRect{sub.x0 - src.tx + (int)src.x0, sub.y0 - src.ty + (int)src.y0, o.grain.w, o.grain.h};
    }

    void pane(const GlSrc& src, const GlRect& sub)
    {
        int gi = (int)c.count - 1;
        const GlDraw& p = c.draws[gi];
        Box q;
        if (!cuts || (!src.move && !src.ink) || src.fold > 0 ||
            (src.fmt != GlFmt::Premul && src.fmt != GlFmt::Opaque) || p.op != GlOp::Quad || !axis_box(p.m, tw, th, q))
            return;
        if ((cuts & kGlCutMix) && src.move && gi > 0 && strip_at == gi - 1 && over_strip(gi, src, q)) {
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
        fuse(c, tw, th, composed_at);
        strip_at = c.count == n && src.move ? (int)c.count - 1 : -1;
    }

    bool bare_strip(const GlSrc& b) const
    {
        return (cuts & kGlCutMix) && b.move && b.flat >= 0 && (uint32_t)b.flat == c.ground && c.count == 0;
    }

    bool lay(int at, const GlSrc& src, const GlRect& sub, GlSrc& bed, GlRect& col)
    {
        const Op& q = f.ops[at];
        int y0 = (int)std::lround(src.y0) + sub.y0 - src.ty, y1 = y0 + sub.y1 - sub.y0;
        bool one = op_laid(f, at) && src.fmt == GlFmt::Premul && src.step == 1 && src.fold <= 0 && src.gx <= 0;
        bool on = one && s.source(f.ops[at - 1], bed);
        if (one && (!on || bed.hold)) {
            fail(on ? GlLowered::Hold : GlLowered::Missing, at, f.ops[at - 1], on ? 4 : 3);
            miss.slot = bed.slot;
            return false;
        }
        if (!one || bed.fmt != GlFmt::Opaque || y0 < 0 || y1 > bed.h) {
            fail(GlLowered::Missing, at, q, 9);
            return false;
        }
        if (bed.stale)
            stale.set((size_t)at - 1);
        col = GlRect{bed.tx, bed.ty + y0, bed.tx + 1, bed.ty + y1};
        return true;
    }

    int mix_run(int i, int i1, const double* gm, fx dx, fx dy, int ga, Rect clip)
    {
        const Op& b = f.ops[i];
        if (gm != kId || (ga != (int)kGlAlphaOne && b.kind != OpKind::Fill) || ga <= 0)
            return 0;
        Rect rr = shifted(b.src, dx, dy);
        bool copy = b.kind == OpKind::Quad && b.blend == Blend::Copy && b.a >= 256 && b.xf.plain() &&
                    b.xf.still() && b.gain == 256 && !b.lift && !b.post_a;
        if ((!copy && !(b.kind == OpKind::Fill && b.a >= 256 && !b.layer)) || rr.empty())
            return 0;
        auto alike = [&](const Op& o) { return same(o.src, b.src) && same(o.clip, b.clip); };
        int ids[kGlSrcs], n = 0, used = 1, at = i + 1;
        if (copy)
            ids[n++] = i;
        while (at < i1 && n < kGlSrcs) {
            const Op& o = f.ops[at];
            if (o.kind == OpKind::End) {
                at++;
                continue;
            }
            if (o.kind != OpKind::Quad || o.blend != Blend::Over || !o.xf.plain() || !o.xf.still() || o.a <= 0 ||
                o.gain != 256 || o.lift || o.post_a || !alike(o))
                break;
            ids[n++] = at++;
        }
        int dim = -1;
        while (at < i1 && f.ops[at].kind == OpKind::End)
            at++;
        if (at < i1 && f.ops[at].kind == OpKind::Fill && !f.ops[at].layer && alike(f.ops[at])) {
            dim = at;
            at++;
        }
        if (n == 0 || (copy && n == 1 && dim < 0))
            return 0;
        GlSrc src[kGlSrcs];
        GlRect sub[kGlSrcs];
        double step = 0;
        for (int k = 0; k < n; k++) {
            const Op& o = f.ops[ids[k]];
            if (!s.source(o, src[k]) || src[k].fmt != GlFmt::Opaque || src[k].fold > 0 || src[k].rows >= 0 ||
                src[k].luma || (step && src[k].step != step))
                return 0;
            step = src[k].step;
            sub[k] = gl_sub(o, src[k]);
            auto edge = [&](int t, int t0, double o0) { return o0 + (t - t0) * src[k].step; };
            if (edge(sub[k].x0, src[k].tx, src[k].x0) != rr.x0 || edge(sub[k].x1, src[k].tx, src[k].x0) != rr.x1 ||
                edge(sub[k].y0, src[k].ty, src[k].y0) != rr.y0 || edge(sub[k].y1, src[k].ty, src[k].y0) != rr.y1)
                return 0;
        }
        for (int k = 0; k < n; k++) {
            if (src[k].hold) {
                fail(GlLowered::Hold, ids[k], f.ops[ids[k]], 4);
                return at - i;
            }
            if (src[k].stale)
                stale.set((size_t)ids[k]);
        }
        used = at - i;
        const bool bare = (copy || glass_ground(b)) &&
                          std::all_of(ids, ids + n, [&](int k) { return glass_ground(f.ops[k]); });
        Rect area = shifted(b.clip, dx, dy).intersect(clip).intersect(rr).intersect(target());
        std::vector<Rect> parts{area};
        if (Rect hole = solid_hole(at, i1, dx, dy, area); !hole.empty())
            parts = around(area, hole);
        for (const Rect& p : parts) {
            if (p.empty())
                continue;
            GlDraw* g = add();
            if (!g)
                return used;
            g->op = GlOp::Mix;
            g->fmt = GlFmt::Opaque;
            g->blend = ga < (int)kGlAlphaOne ? GlBlend::Over : GlBlend::Copy;
            g->alpha = (uint32_t)ga;
            g->filter = step == 2 ? GlFilter::Linear : GlFilter::Nearest;
            g->color = copy ? 0 : b.rgb & 0xFFFFFF;
            g->bare = bare;
            for (int k = 0; k < kGlSrcs; k++) {
                int j = k < n ? k : 0;
                g->src[k] = src[j].slot;
                g->sub[k] = sub[j];
                g->sa[k] = k < n ? (uint32_t)std::clamp(f.ops[ids[k]].a, 0, 256) : 0;
            }
            if (dim >= 0) {
                g->scrim = f.ops[dim].rgb & 0xFFFFFF;
                g->scrim_k = (uint32_t)std::clamp(f.ops[dim].a, 0, 256);
            }
            g->clip = gl_of(p);
            rect_matrix(gm, rr, g->m, tw, th);
        }
        return used;
    }

    bool solid_op(const Op& o, GlSrc& q) const
    {
        if (o.kind == OpKind::Fill)
            return o.a >= 256 && !o.layer;
        return o.kind == OpKind::Quad && o.blend == Blend::Copy && o.a >= 256 && o.xf.plain() && o.xf.still() &&
               o.gain == 256 && !o.lift && !o.post_a && s.source(o, q) && q.fmt == GlFmt::Opaque;
    }

    Rect solid_hole(int at, int i1, fx dx, fx dy, Rect area) const
    {
        for (; at < i1; at++) {
            const Op& o = f.ops[at];
            if (o.kind == OpKind::Group) {
                at = frame_group_end(f, at, i1);
                continue;
            }
            GlSrc q;
            if (o.kind == OpKind::End || !solid_op(o, q))
                continue;
            Rect drawn = o.src;
            if (o.kind == OpKind::Quad)
                drawn = drawn.intersect(Rect{(int)std::ceil(q.x0 - 1e-9), (int)std::ceil(q.y0 - 1e-9),
                                             (int)std::floor(q.x0 + q.w * q.step + 1e-9),
                                             (int)std::floor(q.y0 + q.h * q.step + 1e-9)});
            Rect hole = shifted(drawn, dx, dy).intersect(shifted(o.clip, dx, dy)).intersect(area);
            if (!hole.empty())
                return hole;
        }
        return {};
    }

    static std::vector<Rect> around(Rect area, Rect hole)
    {
        return {Rect{area.x0, area.y0, area.x1, hole.y0}, Rect{area.x0, hole.y0, hole.x0, hole.y1},
                Rect{hole.x1, hole.y0, area.x1, hole.y1}, Rect{area.x0, hole.y1, area.x1, area.y1}};
    }

    bool fuses(int at, int i1, const Op& q) const
    {
        while (at < i1 && f.ops[at].kind == OpKind::End)
            at++;
        if (at >= i1)
            return false;
        const Op& o = f.ops[at];
        bool dim = (o.kind == OpKind::Fill && !o.layer) ||
                   (o.kind == OpKind::Strip && o.a >= 256 && o.xf.angle == 0);
        return dim && same(o.src, q.src) && same(o.clip, q.clip);
    }

    void range(int i0, int i1, const double* gm, fx dx, fx dy, int ga, Rect clip, Rect sclip)
    {
        RetainedOps ro;
        for (int i = i0; i < i1 && r == GlLowered::Ok; i++) {
            Op o = f.ops[i];
            top = i;
            if (o.kind == OpKind::End)
                continue;
            if (f.glassed(i)) {
                if (o.a > 0)
                    glass(i, o);
                continue;
            }
            if ((cuts & kGlCutMix) && o.kind != OpKind::Group) {
                int used = mix_run(i, i1, gm, dx, dy, ga, clip);
                if (used > 0) {
                    i += used - 1;
                    continue;
                }
            }
            Rect oc = shifted(o.clip, dx, dy).intersect(clip);
            if (o.kind == OpKind::Group) {
                int end = frame_group_end(f, i, i1);
                if (o.a <= 0) {
                    i = end;
                    continue;
                }
                if (o.xf.plain() && o.a >= 256 && !o.frozen) {
                    range(i + 1, end, gm, dx + o.xf.x, dy + o.xf.y, ga, oc, sclip);
                } else if (o.xf.angle != 0 || o.frozen) {
                    flatten(i, end, o, gm, dx, dy, ga, oc, sclip);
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
                if (o.a <= 0)
                    continue;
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
                if constexpr (kGlPartLayer)
                    if (flat && part(*flat, i, o,
                                     mapped(gm, oc).intersect(sclip).intersect(target()).intersect(
                                         extent(*flat, o, gm, dx, dy)),
                                     0))
                        continue;
                if (o.a <= 0)
                    continue;
                r = GlLowered::Paint;
                miss.paint = i;
                return;
            }
            if (o.kind == OpKind::Strip && op_laid(f, i + 1))
                continue;
            int from = i;
            if (o.kind == OpKind::Quad)
                while (i + 1 < i1 && joins(f.ops[i + 1], o)) {
                    o.src = o.src.unite(f.ops[++i].src);
                    o.inner &= f.ops[i].inner;
                }
            if (o.known && o.a < 256 && !o.turn) {
                o.lift = ((int)(c.ground & 0xFF) * (256 - o.a) + 128) >> 8;
                o.gain = o.a;
                o.a = 256;
            }
            GlSrc ls;
            bool lone = (cuts & kGlCutMix) && gm == kId && ga == (int)kGlAlphaOne && o.kind == OpKind::Quad &&
                        solid_op(o, ls);
            if (lone && (ls.luma || !fuses(i + 1, i1, o))) {
                Rect area = shifted(o.src, dx, dy).intersect(shifted(o.clip, dx, dy)).intersect(clip);
                if (Rect hole = solid_hole(i + 1, i1, dx, dy, area); !hole.empty()) {
                    int pieces = 0;
                    for (const Rect& p : around(area, hole))
                        if (!p.empty()) {
                            leaf(from, i, o, gm, dx, dy, ga, clip.intersect(p), sclip);
                            pieces++;
                        }
                    cut_used = cut_used || pieces > 1;
                    continue;
                }
            }
            leaf(from, i, o, gm, dx, dy, ga, clip, sclip);
        }
    }

    static bool seam(const Op& o, const GlSrc& src, const double* fw, int a, Rect& dc, GlRect& sub, GlRect& tap)
    {
        bool left = o.seam == Seam::Left;
        if (!gl_padded(o, src))
            (left ? sub.x1 : sub.x0) += left ? 1 : -1;
        if (fw[1] == 0 && fw[3] == 0 && fw[6] == 0 && fw[7] == 0) {
            dc = dc.intersect(mapped(fw, o.src, true));
            return !dc.empty();
        }
        if (left && a == (int)kGlAlphaOne)
            return true;
        Op bare = o;
        bare.sample = Sample::Nearest;
        GlRect in = gl_sub(bare, src);
        tap = sub;
        if (left)
            sub.x1 = in.x1;
        else
            sub.x0 = in.x0;
        return sub.x1 > sub.x0;
    }

    bool glass_ground(const Op& o) const
    {
        if (!f.glass.on || into)
            return false;
        return o.kind == OpKind::Fill ? !o.layer && !o.veil && (o.rgb & 0xFFFFFF) == c.ground
                                      : o.kind == OpKind::Quad && (o.bare || f.glass.ground(o.layer));
    }

    void glass(int at, const Op& o)
    {
        GlSrc src;
        if (!s.source(o, src)) {
            fail(GlLowered::Missing, at, o, 3);
            return;
        }
        if (src.hold) {
            fail(GlLowered::Hold, at, o, 4);
            miss.slot = src.slot;
            return;
        }
        if (src.stale)
            stale.set((size_t)at);
        GlDraw* g = add();
        if (!g)
            return;
        const GlassLook& k = f.glass;
        g->op = GlOp::Glass;
        g->filter = GlFilter::Linear;
        g->fmt = GlFmt::Opaque;
        g->clip = gl_of(target());
        for (int i = 0; i < 2; i++) {
            Op part = o;
            part.src = i ? k.was : k.tile;
            part.src.y1 += k.lit;
            g->src[i] = src.slot;
            g->sub[i] = gl_sub(part, src);
        }
        g->color = k.rail & 0xFFFFFF;
        glass_put(*g, {k.a, k.b, k.p, k.y, k.song, k.back ? 1.0f : 0.0f, k.light, (float)k.edge, (float)k.lit,
                       k.level, (float)k.tab.x0, (float)k.tab.y0, (float)k.tab.y1, k.drift.x, k.drift.y});
    }

    void plate(const Op& o, const double* gm, fx dx, fx dy, int ga, Rect dc)
    {
        double to[9];
        std::copy(gm, gm + 9, to);
        Rect at = o.src;
        if (o.kind == OpKind::Quad) {
            Xform q = o.xf;
            q.x += dx;
            q.y += dy;
            double qf[9] = {};
            q.forward(qf, false);
            mat3_mul(gm, qf, to);
        } else {
            at = shifted(o.src, dx, dy);
            dc = dc.intersect(mapped(gm, at));
        }
        if (at.empty() || dc.empty())
            return;
        GlDraw* g = add();
        if (!g)
            return;
        const GlassPlate p = glass_plate((dc.x0 + dc.x1) / 2 >= f.glass.edge, (float)o.lit / 255, o.rgb,
                                         o.sung);
        const float open = f.glass.level * f.glass.light;
        g->op = GlOp::Fill;
        if (into) {
            const GlassWay t = glass_way((float)o.own_a, (float)o.a, (float)o.way / 256);
            g->color = 0xFF000000u | glass_between(o.own, glass_rgb(p, kGlassFlat), t.to);
            g->alpha = (uint32_t)times(ga, (int)std::lround(t.a));
        } else {
            g->color = 0xFF000000u | glass_rgb(p, 0);
            g->gain = (uint32_t)std::lround(p.gain * kGlAlphaOne);
            g->alpha = (uint32_t)times(ga, o.a);
            g->bare = kGlPlate;
            g->scrim = o.own & 0xFFFFFF;
            g->scrim_k = open < 1 ? (uint32_t)times(ga, o.own_a) : g->alpha;
        }
        g->clip = gl_of(dc);
        rect_matrix(to, at, g->m, tw, th);
    }

    void leaf(int from, int at, const Op& o, const double* gm, fx dx, fx dy, int ga, Rect clip, Rect sclip)
    {
        if (o.a <= 0)
            return;
        Rect oc = shifted(o.clip, dx, dy).intersect(clip);
        Rect dc = mapped(gm, oc).intersect(sclip).intersect(target());
        if (dc.empty())
            return;
        if (board::kStyleUi && f.glass.on && o.plate == 1) {
            plate(o, gm, dx, dy, ga, dc);
            return;
        }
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
                rect_matrix(gm, rk, g->m, tw, th);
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
            g->bare = glass_ground(o) ? kGlBare : f.glass.on && o.veil ? kGlVeil : 0;
            g->clip = gl_of(dc);
            rect_matrix(gm, rr, g->m, tw, th);
            if (into || composed_at >= 0 || f.glass.on || !page_dim(c, tw, th))
                fuse(c, tw, th, composed_at);
            return;
        }
        Xform q = o.xf;
        q.x += dx;
        q.y += dy;
        bool strip_turn = o.kind == OpKind::Strip && o.xf.angle != 0;
        bool kernel =
            strip_turn || (o.kind == OpKind::Quad && o.sample == Sample::Nearest && !o.turn && q.angle != 0);
        double qf[9] = {};
        if (o.kind == OpKind::Quad || strip_turn) {
            q.forward(qf, kernel);
            if (std::all_of(qf, qf + 9, [](double v) { return v == 0; }))
                return;
        }
        GlSrc src, ps[kGlPieces];
        int np = !piece && o.kind == OpKind::Quad ? s.pieces(o, ps, kGlPieces) : 0;
        if (np > 0) {
            double pw[9];
            mat3_mul(gm, qf, pw);
            for (int k = 0; k < np && r == GlLowered::Ok; k++) {
                int st = (int)ps[k].step, bx = (int)ps[k].x0 + st, by = (int)ps[k].y0 + st;
                Op v = o;
                v.src = o.src.intersect({bx, by, bx + (ps[k].w - 2) * st, by + (ps[k].h - 2) * st});
                if (v.src.empty())
                    continue;
                if (o.turn)
                    v.inner = (uint8_t)(o.inner | (v.src.x0 > o.src.x0) | (v.src.y0 > o.src.y0) << 1 |
                                        (v.src.x1 < o.src.x1) << 2 | (v.src.y1 < o.src.y1) << 3);
                piece = &ps[k];
                leaf(from, at, v, gm, dx, dy, ga, clip, sclip.intersect(mapped(pw, v.src, true)));
                piece = nullptr;
            }
            return;
        }
        if (piece) {
            src = *piece;
        } else if (!s.source(o, src)) {
            if constexpr (kGlPartLayer)
                if (flat && part(*flat, at, o, dc.intersect(extent(*flat, o, gm, dx, dy)), 3))
                    return;
            fail(GlLowered::Missing, from, o, 3);
            return;
        }
        if (src.fold > 0 && o.kind != OpKind::Quad) {
            fail(GlLowered::Missing, from, o, 6);
            return;
        }
        if (src.hold) {
            fail(GlLowered::Hold, from, o, 4);
            miss.slot = src.slot;
            return;
        }
        if (src.stale)
            stale.set((size_t)from);
        for (int k = from + 1; k <= at; k++) {
            GlSrc joined;
            if (s.source(f.ops[k], joined) && joined.stale)
                stale.set((size_t)k);
        }
        GlRect sub, tap{};
        double fw[9];
        if (o.kind == OpKind::Strip && bare_strip(src)) {
            cut_used = true;
            return;
        }
        if (o.kind == OpKind::Strip) {
            Rect rr = strip_turn ? o.src : shifted(o.src, dx, dy);
            bool of_page = strip_turn || (at + 1 < f.n && f.ops[at + 1].under);
            int row = of_page ? std::clamp(o.src.y0, 0, src.h) : 0;
            sub = GlRect{src.tx, src.ty + row, src.tx + 1, src.ty + std::min(row + rr.y1 - rr.y0, src.h)};
            if (rr.empty() || sub.y1 <= sub.y0)
                return;
            double pose[9];
            std::copy(gm, gm + 9, pose);
            if (strip_turn) {
                mat3_mul(gm, qf, pose);
                kernel_picks(pose, q.swivel);
            }
            double u[9] = {(double)(rr.x1 - rr.x0), 0, (double)rr.x0, 0, (double)(sub.y1 - sub.y0), (double)rr.y0, 0, 0,
                           1};
            mat3_mul(pose, u, fw);
        } else {
            sub = gl_sub(o, src);
            if (o.inner && !o.turn && gl_padded(o, src))
                sub = GlRect{sub.x0 + (o.inner & 1), sub.y0 + (o.inner >> 1 & 1), sub.x1 - (o.inner >> 2 & 1),
                             sub.y1 - (o.inner >> 3 & 1)};
            if (sub.x1 <= sub.x0 || sub.y1 <= sub.y0)
                return;
            mat3_mul(gm, qf, fw);
            if (o.seam != Seam::None && !seam(o, src, fw, times(ga, o.a), dc, sub, tap))
                return;
            int need = sub.y1, need0 = sub.y0;
            if (src.rows >= 0 && fw[1] == 0 && fw[3] == 0 && fw[6] == 0 && fw[7] == 0 && fw[8] == 1 && fw[4] > 0) {
                Op v = o, u = o;
                v.src.y1 = std::min(o.src.y1, (int)std::ceil((dc.y1 - fw[5]) / fw[4] - 1e-9));
                need = v.src.y1 > v.src.y0 ? gl_sub(v, src).y1 : sub.y0;
                u.src.y0 = std::max(o.src.y0, (int)std::floor((dc.y0 - fw[5]) / fw[4] + 1e-9));
                need0 = u.src.y1 > u.src.y0 ? gl_sub(u, src).y0 : need;
            }
            if (src.rows >= 0 && (need > src.ty + src.rows || need0 < src.ty + src.first)) {
                if constexpr (kGlPartLayer)
                    if (flat && part(*flat, at, o, dc.intersect(extent(*flat, o, gm, dx, dy)), 5))
                        return;
                fail(GlLowered::Hold, from, o, 5);
                miss.slot = src.slot;
                return;
            }
            if (kernel)
                kernel_picks(fw, q.swivel);
        }
        GlSrc bed;
        GlRect col;
        if (o.under && !lay(from, src, sub, bed, col))
            return;
        bool laid = o.under && !bare_strip(bed);
        cut_used = cut_used || (o.under && !laid);
        int folds = src.fold > 0 ? 4 : 1;
        if (o.known && !o.turn && src.fmt == GlFmt::Premul)
            src.fmt = GlFmt::Opaque;
        if ((o.gain != 256 || o.lift || o.post_a || src.luma) &&
            (o.kind != OpKind::Quad || src.fmt != GlFmt::Opaque || folds > 1)) {
            fail(GlLowered::Missing, from, o, 7);
            return;
        }
        bool over_composed = o.kind == OpKind::Quad && src.gx > 0 && sub.x0 - src.tx < src.gx;
        bool ground_arm = o.blend == Blend::Ground && o.kind == OpKind::Quad && folds == 1 &&
                          src.fmt == GlFmt::Premul && (uint32_t)times(ga, o.a) == kGlAlphaOne &&
                          o.sample != Sample::Linear && !o.turn;
        bool unground = over_composed && !ground_arm && o.blend == Blend::Over && folds == 1 &&
                        src.fmt == GlFmt::Premul && sub.x1 - src.tx <= src.gx;
        if (over_composed && !unground && src.fmt != GlFmt::Cover &&
            !(ground_arm && sub.x0 - src.tx >= 1 && sub.x1 - src.tx <= src.gx)) {
            if constexpr (kGlPartLayer)
                if (flat && part(*flat, at, o, dc.intersect(extent(*flat, o, gm, dx, dy)), 8))
                    return;
            fail(GlLowered::Hold, from, o, 8);
            miss.slot = src.slot;
            return;
        }
        bool taps = o.turn && folds == 1 && !unground && o.gain == 256 && !o.lift && !o.post_a && !src.luma;
        for (int k = 0; k < folds; k++) {
            GlRect cut = sub;
            if (folds > 1) {
                cut.y0 = std::max(sub.y0, k * src.fold);
                cut.y1 = std::min(sub.y1, (k + 1) * src.fold);
                if (cut.y1 <= cut.y0)
                    continue;
            }
            GlDraw* g = add();
            if (!g)
                return;
            g->op = o.kind == OpKind::Strip ? GlOp::Strip : GlOp::Quad;
            g->src[0] = src.slot;
            g->bare = glass_ground(o);
            g->sub[0] = cut;
            g->alpha = (uint32_t)times(ga, o.a);
            g->gain = (uint32_t)o.gain;
            g->lift = o.lift;
            g->scrim = (src.luma ? kGlLuma : 0) | (o.post_a ? (uint32_t)o.post_v : 0);
            g->scrim_k = (uint32_t)o.post_a;
            g->filter = taps ? GlFilter::Turn
                        : o.kind == OpKind::Quad && (o.sample == Sample::Linear || o.turn) ? GlFilter::Linear
                                                                                           : GlFilter::Nearest;
            g->fmt = folds > 1 ? gl_lane_fmt(k) : src.fmt;
            if (gl_lane(src.fmt) >= 0)
                g->color = 0xFF000000u | (o.rgb & 0xFFFFFF);
            g->blend = o.blend == Blend::Copy && src.fmt == GlFmt::Opaque && g->alpha == kGlAlphaOne ? GlBlend::Copy
                                                                                                    : GlBlend::Over;
            if (ground_arm) {
                uint32_t frame = c.ground & 0xFFFFFF;
                g->fmt = GlFmt::Ground;
                g->color = 0xFF000000u | frame;
                g->blend = GlBlend::Copy;
                if (over_composed) {
                    g->fmt = src.gnd == frame && !into ? GlFmt::Opaque : GlFmt::Reground;
                    g->rec = g->fmt == GlFmt::Reground ? src.gnd : 0;
                    composed_at = (int)c.count - 1;
                }
            }
            if (unground && (src.gnd & 0xFFFFFF)) {
                g->fmt = GlFmt::Unground;
                g->rec = src.gnd;
            }
            g->clip = gl_of(dc);
            if (o.kind == OpKind::Strip) {
                gl_homography(g->m, fw, tw, th);
                strip(src);
                strip_at = strip_turn ? -1 : strip_at;
                continue;
            }
            gl_quad(fw, src, cut, g->m, tw, th);
            if (laid) {
                g->op = GlOp::StripMix;
                g->src[1] = g->src[0];
                g->sub[1] = g->sub[0];
                g->src[0] = bed.slot;
                g->sub[0] = col;
                g->blend = g->alpha == kGlAlphaOne ? GlBlend::Copy : GlBlend::Over;
            }
            if (laid || unground)
                continue;
            if (folds == 1) {
                if (cells(o, src, sub, fw))
                    continue;
                grain(o, src, sub);
                g->sub[1] = tap;
                pane(src, sub);
                fuse_over(c, tw, th, composed_at);
                continue;
            }
            int dy = 1 - k * src.fold;
            g->sub[0] = GlRect{cut.x0, cut.y0 + dy, cut.x1, cut.y1 + dy};
            if (g->filter == GlFilter::Linear)
                g->sub[1] = GlRect{cut.x0, cut.y0 + dy - (cut.y0 > sub.y0), cut.x1,
                                   cut.y1 + dy + (cut.y1 < sub.y1)};
        }
    }
};

template <class P> void part_clear(P& p)
{
    p.nparts = 0;
    p.part_at = -1;
    p.part_emit = false;
}

template <class P> void part_pass(P& p, Lower& l, int cut)
{
    if (l.r != GlLowered::Ok || p.nparts == 0)
        return;
    p.used = p.stale = false;
    p.key = 0;
    p.buf = -1;
    p.part_emit = true;
    GlRect dm = l.c.damage;
    gl_clear(l.c);
    l.c.ground = l.f.ground & 0xFFFFFF;
    l.c.damage = dm;
    Lower e{l.f, l.fs, l.s, l.c};
    e.flat = &p;
    e.cuts = cut;
    e.may = l.may;
    e.range(0, l.f.n, kId, 0, 0, (int)kGlAlphaOne, kNoClip, kScreen);
    l.over |= e.over;
    l.r = e.r;
    l.stale = e.stale;
    l.miss = e.miss;
    l.cut_used = e.cut_used;
    l.top = e.top;
}

}

bool gl_padded(const Op& o, const GlSrc& s)
{
    bool part = o.part && !o.xf.hom && !o.xf.swivel && o.xf.angle == 0 && o.xf.scale > 0 && o.blend != Blend::Copy &&
                gl_lane(s.fmt) < 0;
    return (o.sample == Sample::Linear || o.turn) && !part;
}

GlRect gl_sub(const Op& o, const GlSrc& s)
{
    auto lo = [&](int v, double o0) { return (int)std::floor((v - o0) / s.step + 1e-9); };
    auto hi = [&](int v, double o0) { return (int)std::ceil((v - o0) / s.step - 1e-9); };
    int x0 = lo(o.src.x0, s.x0), y0 = lo(o.src.y0, s.y0), x1 = hi(o.src.x1, s.x0), y1 = hi(o.src.y1, s.y0);
    if (o.turn) {
        x0 -= !(o.inner & 1) && x0 != s.gx;
        y0 -= !(o.inner & 2) && y0 != s.first;
        x1 += !(o.inner & 4) && x1 != s.gx;
        y1 += !(o.inner & 8) && y1 != s.rows;
    } else if (gl_padded(o, s)) {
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

void gl_quad(const double* fwd, const GlSrc& s, const GlRect& sub, float* m, float tw, float th)
{
    double u[9] = {(sub.x1 - sub.x0) * s.step, 0, s.x0 + (sub.x0 - s.tx) * s.step, 0, (sub.y1 - sub.y0) * s.step,
                   s.y0 + (sub.y0 - s.ty) * s.step, 0, 0, 1};
    double h[9];
    mat3_mul(fwd, u, h);
    gl_homography(m, h, tw, th);
}

GlLowered gl_lower(const Frame& f, const FrameSources& fs, const GlSources& s, GlFrameCmd& out, GlStale* stale,
                   GlMiss* miss, GlFlat* flat, bool fit, GlStale* over)
{
    const GlStale may = over ? *over : GlStale{};
    if (over)
        over->reset();
    bool used = false;
    auto once = [&](int cut, bool part) {
        if (flat) {
            flat->used = flat->stale = false;
            flat->key = 0;
            flat->buf = -1;
        }
        gl_clear(out);
        out.ground = f.ground & 0xFFFFFF;
        Rect d = (f.flags & kFrameFull) || f.damage.empty() ? kScreen : f.damage.intersect(kScreen);
        out.damage = gl_of(d);
        if ((f.over_cap || f.over_depth) && !part)
            return GlLowered::Cap;
        Lower l{f, fs, s, out};
        l.flat = flat;
        l.cuts = cut;
        l.may = may;
        if constexpr (kGlPartLayer)
            if (flat)
                part_clear(*flat);
        int at = f.n;
        auto fits = [&] {
            if (part && l.r == GlLowered::Cap) {
                at = l.top;
                l.r = GlLowered::Ok;
            }
        };
        l.range(0, f.n, kId, 0, 0, (int)kGlAlphaOne, kNoClip, kScreen);
        fits();
        if constexpr (kGlPartLayer)
            if (flat)
                part_pass(*flat, l, cut);
        fits();
        if (part && l.r == GlLowered::Ok)
            l.miss.cut = at;
        if (l.r == GlLowered::Ok) {
            drop_covered(out, l.tw, l.th);
            first_plain(out);
            no_clear(out, l.tw, l.th);
            glass_fuse(out, l.tw, l.th);
        }
        used = l.cut_used;
        if (over)
            *over = l.over;
        if (stale)
            *stale = l.stale;
        if (miss)
            *miss = l.miss;
        return l.r;
    };
    GlLowered r = once(s.cut(), false);
    if (r == GlLowered::Cap && used)
        r = once(0, false);
    if (r == GlLowered::Cap && fit)
        r = once(0, true);
    return r;
}

GlLowered gl_lower_into(const Frame& f, const FrameSources& fs, const GlSources& s, GlFrameCmd& out, int w, int h,
                        Rect damage, GlStale* stale, GlMiss* miss)
{
    gl_clear(out);
    out.ground = f.ground & 0xFFFFFF;
    Rect inner{1, 1, w - 1, h - 1};
    Rect d = damage.empty() ? inner : Rect{damage.x0, damage.y0, damage.x1 + 2, damage.y1 + 2}.intersect(inner);
    out.damage = gl_of(d);
    if (f.over_cap || f.over_depth)
        return GlLowered::Cap;
    Lower l{f, fs, s, out};
    l.tw = (float)w;
    l.th = (float)h;
    l.into = true;
    l.cuts = s.cut();
    Rect local{1, 1, w - 1, h - 1};
    l.range(0, f.n, kId, fx_int(1), fx_int(1), (int)kGlAlphaOne, local, local);
    if (l.r == GlLowered::Ok) {
        drop_covered(out, l.tw, l.th);
        no_clear(out, l.tw, l.th);
    }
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
