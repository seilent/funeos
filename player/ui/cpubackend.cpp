#include "backend.h"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <sys/mman.h>

#include "../core/prof.h"

extern "C" {
extern char __saverstart_start[] __attribute__((weak));
extern char __saverstart_end[] __attribute__((weak));
}

namespace fd {

namespace {

bool whole(Rect r)
{
    r = r.intersect(kScreen);
    return r.x0 == 0 && r.y0 == 0 && r.x1 == kPortraitW && r.y1 == kPortraitH;
}

template <class P> void rows_take(P& p, FrameScratch& sc)
{
    if constexpr (kRowsOut<P>)
        sc.rows_out = p.rows_out();
}

template <class P> void rows_give(P& p, FrameScratch& sc)
{
    if constexpr (kRowsOut<P>)
        if (sc.rows_out.px)
            p.rows_wrote(sc.rows_done);
    sc.rows_out = {};
    sc.rows_done = {};
}

template <class P> uint32_t takes_of(const P& p)
{
    if constexpr (board::kGroundInked)
        return p.takes();
    else
        return 0;
}

}

Rect CpuBackend::diff(Frame& f, const FrameSources& src, Rect extra)
{
    prof::Scope pd(prof::FrameDiff);
    DamageList l;
    Rect d = frame_damage(base(), f, src, sc_, &l).unite(pend_).unite(extra);
    l.add(pend_);
    l.add(extra);
    f.parts = l;
    return d.intersect(kScreen);
}

Rect CpuBackend::cpu(const Frame& f, const FrameSources& src, Presenter& p, int64_t now, FrameHooks& h, bool sole)
{
    bool part = !(f.flags & kFrameFull) && !f.damage.empty() && !whole(f.damage);
    bool apart = (f.flags & kFrameParts) && !(f.flags & kFrameFull) && p.keeps_last() && !f.parts.whole;
    int n = apart && f.parts.n > 1 ? f.parts.n : 0;
    if (!h.begin(f, p) && !n) {
        if (part || (f.flags & kFrameParts))
            p.begin_cover(f.damage);
        else
            p.begin_full();
    }
    h.cpu();
    sc_.owed.reset();
    Rect drawn;
    if (h.draw(f, p, now, drawn))
        return drawn;
    uint32_t was = takes_of(p);
    bool pan = f.flags & kFramePan;
    Canvas c(kPanWarp && pan ? p.warp_target() : p.draw_target());
    if (part)
        c.set_clip(f.damage);
    if (sole && !part)
        rows_take(p, sc_);
    sc_.ink_on = board::kGroundInked && p.keeps_last() && !part;
    sc_.ink_was = was;
    sc_.ink_now = takes_of(p);
    if (n) {
        std::bitset<Frame::kOps> owed;
        ok_ = true;
        for (int i = 0; i < n; i++) {
            c.set_clip(f.parts.r[i]);
            ok_ = frame_draw(f, c, src, sc_) && ok_;
            owed |= sc_.owed;
        }
        sc_.owed = owed;
    } else {
        ok_ = frame_draw(f, c, src, sc_);
    }
    rows_give(p, sc_);
    if (pan) {
        if constexpr (kPanWarp)
            p.present_warp();
        else
            p.present(kScreen);
    }
    return part ? f.damage : kScreen;
}

void CpuBackend::shown(Frame& f, bool commit, Rect drawn)
{
    Rect held = sc_.held_owed();
    due_ = sc_.owed.any() || !held.empty();
    if (!commit) {
        pend_ = pend_.unite(drawn).unite(held);
        sc_.owed.reset();
        return;
    }
    if (&f != &next())
        next() = f;
    frame_mark_owed(next(), sc_.owed);
    sc_.owed.reset();
    fi_ ^= 1;
    pend_ = held;
}

Shown CpuBackend::show(Frame& f, const FrameSources& src, Presenter& p, int64_t now, FrameHooks& h, const ShowOpts& o)
{
    if (o.commit) {
        f.damage = diff(f, src, o.extra);
        if (f.damage.empty())
            return Shown::None;
    }
    shown(f, o.commit, cpu(f, src, p, now, h, o.sole));
    return Shown::Cpu;
}

int CpuBackend::warm_show(const Frame& f, const FrameSources& src, Surface to)
{
    bool store = !to.px;
    if (store) {
        sc_.scrim.resize((size_t)kPortraitW * kPortraitH);
        to = Surface{sc_.scrim.data(), kPortraitW, kPortraitW, kPortraitH};
    }
    Canvas c(to);
    return frame_warm_paths(f, c, src, sc_, store);
}

size_t CpuBackend::lock_saver_code()
{
    if (!__saverstart_start || uintptr_t(__saverstart_end) <= uintptr_t(__saverstart_start))
        return 0;
    size_t n = uintptr_t(__saverstart_end) - uintptr_t(__saverstart_start);
    if (mlock(__saverstart_start, n) == 0)
        return n;
    int e = errno;
    munlock(__saverstart_start, n);
    fprintf(stderr, "funeos: saver start text lock failed: %s\n", strerror(e));
    return 0;
}

}
