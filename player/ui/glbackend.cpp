#include "glbackend.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <utility>

#include "../core/log.h"
#include "../core/prof.h"

namespace fd {

namespace {

int64_t sprite_rows(const Sprite& sp, int y0, int y1, uint32_t* dst, int stride)
{
    int w = sp.r.x1 - sp.r.x0, h = sp.r.y1 - sp.r.y0;
    for (int j = y0; j < y1; j++) {
        uint32_t* row = dst + (size_t)j * stride;
        std::fill_n(row, w + 2, 0u);
        if (j < 1 || j > h)
            continue;
        const uint32_t* src = sp.px.data() + (size_t)(j - 1) * w;
        for (int i = 0; i < w; i++) {
            uint32_t v = src[i], m = v >> 24;
            uint32_t p = m << 24;
            for (int sh = 0; sh < 24; sh += 8)
                p |= ((v >> sh & 255) * m + 127) / 255 << sh;
            row[i + 1] = p;
        }
    }
    return (int64_t)(y1 - y0) * (w + 2) * (int64_t)sizeof(uint32_t);
}

}

void GlBackend::attach(Presenter* p, GlTwins* t, const std::vector<GpuSlotSize>* sizes)
{
    p_ = p;
    twins_ = t;
    sizes_ = sizes;
    src_.twins = t;
}

GpuSlotSize GlBackend::size(int role) const
{
    return sizes_ && role > 0 && role <= (int)sizes_->size() ? (*sizes_)[(size_t)role - 1] : GpuSlotSize{};
}

void GlBackend::fit(GpuLayer& l, int role)
{
    GpuSlotSize want = size(role);
    l.over = l.t.w > want.w || l.t.h > want.h;
    if (l.t.w != l.gw || l.t.h != l.gh || l.t.x0 != l.gx || l.t.y0 != l.gy) {
        l.gen++;
        l.gw = l.t.w;
        l.gh = l.t.h;
        l.gx = l.t.x0;
        l.gy = l.t.y0;
    }
    if (l.over && !l.said) {
        l.said = true;
        fprintf(stderr, "funeos: gl slot overflow, role %d is %dx%d, its slot %dx%d\n", role, l.t.w, l.t.h, want.w,
                want.h);
    }
    l.ver++;
    l.rows = 0;
    l.painted = true;
}

bool GlBackend::upload(Presenter& p, int role, uint16_t id, GpuLayer& l, int64_t& budget, bool both)
{
    if (!l.painted || l.over || role <= 0)
        return false;
    int h = l.t.h, lim = std::min(h, l.avail);
    if (l.rows >= h)
        return true;
    int64_t row = (int64_t)l.t.w * (int64_t)sizeof(uint32_t) * (both ? 2 : 1);
    if (budget < row || l.rows >= lim)
        return false;
    int n = (int)std::min<int64_t>(lim - l.rows, budget / row);
    GpuWrite w;
    if (!p.gpu_write(role, gpu_key(id, l), l.ver, both, w, role == gl::MvB1 || l.band))
        return false;
    prof::Scope pc(prof::Copy);
    int64_t up = 0;
    if (l.sprite) {
        for (int j = 0; j < w.n; j++)
            up += sprite_rows(*l.sprite, l.rows, l.rows + n, w.px[j], w.stride);
    } else {
        Rect rows{l.v.r.x0 - 1, l.v.r.y0 - 1 + l.rows, l.v.r.x1 + 1, l.v.r.y0 - 1 + l.rows + n};
        up = gl_pan_write_rect(l.v, !l.opaque, rows, w.px, w.n, w.stride);
    }
    l.rows += n;
    GpuSlotSize slot = size(role);
    Rect paid = l.rows >= h ? Rect{0, 0, slot.w, slot.h} : Rect{0, l.rows - n, slot.w, l.rows};
    p.gpu_wrote(role, {0, l.rows - n, l.t.w, l.rows}, l.rows >= h, up, &paid);
    budget -= std::max<int64_t>(up, row);
    return l.rows >= h;
}

void GlBackend::uploads(const Frame& f, const FrameSources& src, Presenter& p, int64_t budget, FrameHooks& h)
{
    uint16_t ids[RetainedOps::kMax * Frame::kOps];
    int n = 0;
    auto want = [&](uint16_t id) {
        const GpuLayer* l = twins_->twin(id);
        if (l && l->painted && !l->over && l->rows < l->t.h && std::find(ids, ids + n, id) == ids + n)
            ids[n++] = id;
    };
    h.bind(f, p);
    RetainedOps ro;
    for (int i = 0; i < f.n; i++) {
        ro.n = 0;
        if (src.retained(f.ops[i], ro)) {
            for (int k = 0; k < ro.n; k++)
                want(ro.ops[k].layer);
        } else if (f.ops[i].kind == OpKind::Quad) {
            want(f.ops[i].layer);
        }
    }
    uint16_t warm[4];
    for (int k = 0, m = h.warm(warm, 4); k < m; k++)
        want(warm[k]);
    ups_.paint = ups_.budget - budget;
    uint64_t sent = table_.upload();
    uint32_t misses = paths_.warmmiss, skips = table_.skips();
    for (int pass = 0; pass < 2 && budget > 0; pass++)
        for (int k = 0; k < n && budget > 0; k++) {
            GpuLayer* l = twins_->twin(ids[k]);
            int role = twins_->role(ids[k]);
            uint16_t key = twins_->tag(ids[k], role);
            bool fresh = !p.gpu_whole(role, gpu_key(key, *l));
            if (fresh == (pass == 0))
                upload(p, role, key, *l, budget);
        }
    for (int k = 0; k < n && !ups_.miss_key; k++)
        if (const GpuLayer* l = twins_->twin(ids[k]); l->rows < l->t.h) {
            ups_.miss_key = twins_->key(ids[k]);
            ups_.miss_rows = l->rows;
            ups_.miss_h = l->t.h;
            ups_.miss_budget = budget;
        }
    ups_.twins = (int64_t)(table_.upload() - sent);
    ups_.warmmiss = paths_.warmmiss - misses;
    ups_.skips = table_.skips() - skips;
    h.after(p, budget);
}

GlLowered GlBackend::lower(const Frame& f, const FrameSources& src, GlFrameCmd& c)
{
    return gl_lower(f, src, src_, c);
}

GlBackend::Try GlBackend::attempt(Frame& f, const FrameSources& src, Presenter& p, FrameHooks& h, const ShowOpts& o,
                                  GlStale& stale)
{
    stale.reset();
    miss_ = GlMiss{};
    ups_ = GlUps{ahead_used_, spent_[(int)Spend::Ahead], spent_[(int)Spend::Prep]};
    uint64_t sent = table_.upload();
    int g = h.gpu(p);
    ups_.hook = (int64_t)(table_.upload() - sent);
    why_ = g == 0 ? 1 : 2;
    if (g == 0 || twins_->bad())
        return Try::Slot;
    if (o.cpu_run_uploads || run_.path != GpuPath::Cpu)
        uploads(f, src, p, tick_ - ahead_used_, h);
    why_ = 3;
    if (g < 0)
        return Try::Hold;
#ifndef FD_ALSA
    why_ = 6;
    if (force_ > 0) {
        force_--;
        return force_kind_ == 1 ? Try::Cap : force_kind_ == 2 ? Try::Paint : Try::Hold;
    }
#endif
    why_ = 4;
    switch (gl_lower(f, src, src_, cmd_, &stale, &miss_)) {
    case GlLowered::Ok:
        return stale.any() ? Try::Stale : Try::Ok;
    case GlLowered::Hold:
        return Try::Hold;
    case GlLowered::Cap:
        return Try::Cap;
    case GlLowered::Paint:
    case GlLowered::Flatten:
        return Try::Paint;
    case GlLowered::Missing:
        break;
    }
    return Try::Slot;
}

void GlBackend::say_cpu(const Frame& f, Try t, const GlStale* stale)
{
    static const char* const kTry[] = {"ok", "stale", "hold", "cap", "paint", "slot", "gone", "moved"};
    static const char* const kWhy[] = {"",          "no gpu form", "twins bad", "prep hold",
                                       "lowering", "unready post", "forced",   "no quad source"};
    static const char* const kMiss[] = {"", "retained part", "fill rects", "no source", "held", "rows short"};
    char more[160] = "";
    if (why_ == 4 && miss_.op >= 0) {
        int role = twins_->role(miss_.layer);
        const GpuLayer* l = twins_->twin(miss_.layer);
        std::snprintf(more, sizeof more, ", op %d id %u layer %u role %d %s (painted %d over %d rows %d of %d)",
                      miss_.op, (unsigned)miss_.id, (unsigned)miss_.layer, role, kMiss[miss_.why],
                      l ? (int)l->painted : -1, l ? (int)l->over : -1, l ? l->rows : -1, l ? l->t.h : -1);
    } else if (why_ == 4 && t == Try::Stale && stale) {
        for (int i = 0; i < f.n; i++)
            if ((*stale)[(size_t)i]) {
                std::snprintf(more, sizeof more, ", op %d id %u layer %u role %d stale", i, (unsigned)f.ops[i].id,
                              (unsigned)f.ops[i].layer, twins_->role(f.ops[i].layer));
                break;
            }
    }
    const char* why = kWhy[why_ < 8 ? why_ : 0];
    log_info("funeos: gl cpu %s: %s%s%s%s\n", f.label, kTry[(int)t], *why ? ", " : "", why, more);
}

void GlBackend::count(Try r)
{
    switch (r) {
    case Try::Cap:
        paths_.cap++;
        break;
    case Try::Paint:
        paths_.paint++;
        break;
    case Try::Gone:
        paths_.lost++;
        break;
    case Try::Moved:
        paths_.path++;
        break;
    default:
        paths_.slot++;
        break;
    }
}

bool GlBackend::land_skip(Presenter& p, bool& ended)
{
    ended = false;
    Run& run = run_;
    if (p_ != &p || !run.run || !run.post || run.path != GpuPath::Gpu)
        return false;
    GpuLand l = run.land && !run.post_stale ? p.gpu_land(run.post) : GpuLand::Gone;
    due_ = l == GpuLand::Wait;
    if (due_)
        return true;
    run.post = 0;
    ended = true;
    if (l == GpuLand::Gone) {
        paths_.paint++;
        return false;
    }
    return true;
}

void GlBackend::lost()
{
    if (run_.path == GpuPath::Gpu) {
        run_.path = GpuPath::Cpu;
        run_.lost = true;
        paths_.path++;
    }
}

void GlBackend::tick(bool animating)
{
    if (!animating)
        run_.seq = 0;
    if (!animating || !framed_) {
        ahead_used_ = 0;
        std::fill_n(spent_, 3, 0);
    }
}

bool GlBackend::probe_none(const Frame& f, Presenter& p, uint32_t epoch)
{
    if (probe_ != epoch) {
        GlSrc s;
        bool any = false;
        for (int i = 0; i < f.n && !any; i++)
            any = f.ops[i].kind == OpKind::Quad && twins_->source(f.ops[i], s);
        probe_ = epoch;
        probe_none_ = !any;
    }
    if (probe_none_ && !twins_->bad() && p.gpu_up()) {
        count(Try::Slot);
        if (log_info_on()) {
            why_ = 7;
            say_cpu(f, Try::Slot);
        }
    }
    return probe_none_;
}

Shown GlBackend::run(Frame& f, const FrameSources& src, Presenter& p, int64_t now, FrameHooks& h, const ShowOpts& o)
{
    bool full = false;
    Run& run = run_;
    bool quiet = false, next = f.run ? run.run != f.run : run.phase != f.phase;
    if (std::exchange(rest_, false) || run.seq + 1 != o.seq || next || std::strcmp(run.label, f.label) != 0) {
        run = Run{};
        run.label = f.label;
        run.phase = f.phase;
        run.run = f.run;
        run.at = now;
    }
    run.seq = o.seq;
    bool up = !twins_->bad() && p.gpu_up();
    GlStale stale;
    why_ = 0;
    miss_ = GlMiss{};
    Try t = !up ? Try::Gone : o.cpu ? Try::Paint : attempt(f, src, p, h, o, stale);
    ahead_used_ = 0;
    std::fill_n(spent_, 3, 0);
    framed_ = true;
    bool lowered = t == Try::Ok || t == Try::Stale, post = false;
    auto held = [&] {
        held_ = GlHeld{why_, (uint8_t)t, miss_, -1, 0, ups_};
        for (int i = 0; i < f.n && held_.stale_op < 0; i++)
            if (stale[(size_t)i]) {
                held_.stale_op = i;
                held_.stale_layer = f.ops[i].layer;
            }
        paths_.hold++;
        due_ = true;
        return Shown::Held;
    };
    if (run.path == GpuPath::None) {
        post = t == Try::Ok;
        if (!post && (t == Try::Hold || t == Try::Stale) && now - run.at < kGpuBeginMs)
            return held();
        paths_.begin50 += !post && (t == Try::Hold || t == Try::Stale);
    } else if (run.path == GpuPath::Gpu) {
        post = lowered;
        if (!post && (t == Try::Hold || t == Try::Cap) && ++run.holds < kGpuHolds)
            return held();
        if (!post) {
            run.path = GpuPath::Cpu;
            run.lost = t == Try::Gone;
            paths_.path++;
            full = true;
        }
    } else {
        post = t == Try::Ok && !run.lost && !run.moved;
    }
    if (post) {
        GpuPost r = p.gpu_present(cmd_);
        if (r == GpuPost::Posted && log_info_on()) {
            int64_t px = 0, blended = 0;
            uint32_t linear = 0, fills = 0;
            bool list = run.posts++ % 8 == 0;
            for (uint32_t d = 0; d < cmd_.count; d++) {
                const GlDraw& g = cmd_.draws[d];
                Rect c = Rect{g.clip.x0, g.clip.y0, g.clip.x1, g.clip.y1}.intersect(kScreen);
                float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
                for (float u : {0.0f, 1.0f})
                    for (float v : {0.0f, 1.0f}) {
                        float x = 0, y = 0;
                        if (gl_corner(g.m, u, v, kPortraitW, kPortraitH, &x, &y)) {
                            x0 = std::min(x0, x);
                            y0 = std::min(y0, y);
                            x1 = std::max(x1, x);
                            y1 = std::max(y1, y);
                        }
                    }
                if (x1 > x0 && y1 > y0)
                    c = c.intersect(Rect{(int)x0, (int)y0, (int)x1 + 1, (int)y1 + 1});
                int64_t a = c.empty() ? 0 : (int64_t)(c.x1 - c.x0) * (c.y1 - c.y0);
                px += a;
                bool solid = g.op == GlOp::Fill ? (g.color >> 24) == 255 : g.fmt == GlFmt::Opaque;
                bool blend = g.blend == GlBlend::Over && (g.alpha < kGlAlphaOne || !solid);
                if (blend)
                    blended += a;
                if (list)
                    log_info("funeos: gl draw %s %d %u: op %u key %d fmt %u blend %u alpha %u clip %d,%d,%d,%d "
                             "kpx %lld%s\n",
                             run.label, run.posts - 1, d, (unsigned)g.op, g.op == GlOp::Fill ? 0 : buf_key(g.src[0]),
                             (unsigned)g.fmt, (unsigned)g.blend, g.alpha, c.x0, c.y0, c.x1, c.y1,
                             (long long)(a / 1000), blend ? " blended" : "");
                linear += g.filter == GlFilter::Linear;
                fills += g.op == GlOp::Fill;
            }
            log_info("funeos: gl frame %s: %u draws, %lld kpx, %lld kpx blended, %u linear, %u fills\n", run.label,
                     cmd_.count, (long long)(px / 1000), (long long)(blended / 1000), linear, fills);
        }
        if (r == GpuPost::Posted) {
            if (run.path == GpuPath::Cpu) {
                run.moved = true;
                paths_.path++;
            }
            run.path = GpuPath::Gpu;
            run.holds = 0;
            run.post = p.gpu_posted_seq();
            run.post_stale = stale.any();
            run.land = o.land;
            gl_mark_stale(f, stale);
            paths_.stale += stale.any();
            due_ = stale.any();
            cmd_at_ = now;
            return Shown::Gpu;
        }
        if (r == GpuPost::Skip) {
            due_ = true;
            return Shown::Held;
        }
        bool mixed = r == GpuPost::Mixed, kept = mixed || r == GpuPost::Unready;
        why_ = r == GpuPost::Unready ? 5 : why_;
        t = mixed ? t : r == GpuPost::Unready ? Try::Slot : Try::Gone;
        if (run.path == GpuPath::Gpu) {
            run.lost = !kept;
            paths_.path++;
            full = true;
        } else if (kept) {
            run.moved = true;
        }
        full = full || kept;
        quiet = quiet || mixed;
        run.path = GpuPath::Cpu;
    }
    if (run.path == GpuPath::None)
        run.path = GpuPath::Cpu;
    else if (!post && t == Try::Ok)
        t = run.lost ? Try::Gone : Try::Moved;
    if (up && !quiet) {
        count(t);
        if (log_info_on() && t != Try::Ok)
            say_cpu(f, t, &stale);
    }
    due_ = false;
    if (full || p.gpu_after()) {
        f.flags |= kFrameFull;
        f.damage = kScreen;
    }
    return Shown::Cpu;
}

Shown GlBackend::show(Frame& f, const FrameSources& src, Presenter& p, int64_t now, FrameHooks& h, const ShowOpts& o)
{
    if (o.commit) {
        f.damage = cpu_.diff(f, src, o.extra, o.overlap);
        if (f.damage.empty())
            return Shown::None;
    }
    Shown s = Shown::Cpu;
    if (p_ == &p && !(o.probe && probe_none(f, p, o.probe)))
        s = run(f, src, p, now, h, o);
    if (s == Shown::Held)
        return s;
    Rect drawn = (f.flags & kFrameFull) || f.damage.empty() ? kScreen : f.damage;
    if (s == Shown::Cpu)
        drawn = cpu_.cpu(f, src, p, now, h);
    cpu_.shown(f, o.commit, drawn);
    return s;
}

}
