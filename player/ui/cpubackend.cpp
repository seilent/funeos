#include "backend.h"

#include <algorithm>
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

constexpr int kWindowBand = 160;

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

template <class P> Surface last_shown([[maybe_unused]] const P& p)
{
    if constexpr (std::is_same_v<P, RotPresenter>)
        return p.screen();
    else if constexpr (std::is_same_v<P, PresenterT<R565, Rows>>)
        return p.last();
    else
        return {};
}

template <class P> uint32_t takes_of(const P& p)
{
    if constexpr (board::kGroundInked)
        return p.takes();
    else
        return 0;
}

int64_t area(Rect r) { return r.empty() ? 0 : (int64_t)(r.x1 - r.x0) * (r.y1 - r.y0); }

DamageList joined(DamageList l)
{
    for (bool hit = true; hit;) {
        hit = false;
        for (int i = 0; i < l.n && !hit; i++)
            for (int j = i + 1; j < l.n && !hit; j++) {
                Rect u = l.r[i].unite(l.r[j]);
                hit = area(u) <= area(l.r[i]) + area(l.r[j]);
                if (hit) {
                    l.r[i] = u;
                    l.r[j] = l.r[--l.n];
                }
            }
    }
    return l;
}

}

Rect CpuBackend::diff(Frame& f, const FrameSources& src, Rect extra)
{
    prof::Scope pd(prof::FrameDiff);
    DamageList l;
    own_ = frame_damage(base(), f, src, sc_, &l);
    Rect d = own_.unite(pend_).unite(extra);
    still_n_ = 0;
    if constexpr (kTilesOut<Presenter>)
        if (!l.whole && 2 * area(d.intersect(kScreen)) >= area(kScreen)) {
            int n = frame_still(base(), f, src, sc_, stills_, kStills);
            for (int i = 0; i < n; i++)
                if (stills_[i].intersect(pend_).empty() && stills_[i].intersect(extra).empty())
                    stills_[still_n_++] = stills_[i];
        }
    l.add(pend_);
    l.add(extra);
    f.parts = l;
    return d.intersect(kScreen);
}

template <class P>
void CpuBackend::tell([[maybe_unused]] P& p, [[maybe_unused]] bool all, [[maybe_unused]] const DamageList& parts,
                      [[maybe_unused]] uint32_t was)
{
    if constexpr (kTilesOut<P>) {
        PanelTiles t;
        if (all && sc_.ink_held_now && sc_.inked.ok) {
            const FrameScratch::Inked& k = sc_.inked;
            for (int y = 0; y < k.h; y++)
                t.add(Rect{k.w0[(size_t)y], y, k.w1[(size_t)y], y + 1});
        } else if (parts.n > 1) {
            for (int i = 0; i < parts.n; i++)
                t.add(parts.r[i]);
        } else if (still_n_ > 0 && was == take_) {
            t.add(kScreen);
            for (int i = 0; i < still_n_; i++)
                t.cut(stills_[i]);
        } else {
            return;
        }
        p.changed(t);
    }
}

void CpuBackend::differs(const Frame& f, const FrameSources& src, DamageList& out)
{
    frame_damage(loose_ ? next() : base(), f, src, sc_, &out);
    out.add(loose_ ? stray_ : pend_);
}

bool CpuBackend::seed(const Frame& f, const FrameSources& src, uint16_t layer, uint32_t version, const Presenter& p)
{
    return window_seed(sc_, f, src, layer, version, last_shown(p));
}

Rect CpuBackend::cpu(const Frame& f, const FrameSources& src, Presenter& p, FrameHooks& h, bool sole)
{
    bool part = !(f.flags & kFrameFull) && !f.damage.empty() && !whole(f.damage);
    bool apart = (f.flags & kFrameParts) && !(f.flags & kFrameFull) && p.keeps_last() && !f.parts.whole;
    DamageList parts = apart ? joined(f.parts) : DamageList{};
    int n = parts.n > 1 ? parts.n : 0;
    if (!h.begin(f, p) && !n) {
        if (part || (f.flags & kFrameParts))
            p.begin_cover(f.damage);
        else
            p.begin_full();
    }
    h.cpu();
    sc_.owed.reset();
    sc_.win_frame++;
    for (FrameScratch::CopySlot& s : sc_.copy_slots)
        if (s.key.mip) {
            int i = f.flags & kFramePan ? f.n : 0;
            while (i < f.n && f.ops[i].layer != s.key.layer)
                i++;
            if (i == f.n)
                s = FrameScratch::CopySlot{};
        }
    uint32_t was = takes_of(p);
    bool pan = f.flags & kFramePan, hooked = false;
    Canvas c(kPanWarp && pan ? p.warp_target() : p.draw_target());
    if (part)
        c.set_clip(f.damage);
    if (sole && !part)
        rows_take(p, sc_);
    sc_.ink_on = board::kGroundInked && p.keeps_last() && !part;
    sc_.ink_was = was;
    sc_.ink_now = takes_of(p);
    sc_.mip_keep = !pan;
    if (n) {
        std::bitset<Frame::kOps> owed;
        ok_ = true;
        for (int i = 0; i < n; i++) {
            c.set_clip(parts.r[i]);
            ok_ = frame_draw(f, c, src, sc_) && ok_;
            owed |= sc_.owed;
        }
        sc_.owed = owed;
    } else if (!part && h.paint(c)) {
        hooked = true;
        sc_.ink_on = sc_.inked.ok = false;
        sc_.drop_scrim();
        sc_.drop_mv();
        ok_ = true;
    } else {
        ok_ = frame_draw(f, c, src, sc_);
    }
    sc_.mip_keep = false;
    rows_give(p, sc_);
    if (!pan && !hooked)
        tell(p, !part && !n, n ? parts : DamageList{}, was);
    take_ = takes_of(p);
    still_n_ = 0;
    if (pan) {
        if constexpr (kPanWarp)
            p.present_warp();
        else
            p.present(kScreen);
    }
    Rect drawn = part ? f.damage : kScreen;
    if (shows_own_ && !pan)
        p.present(drawn);
    return drawn;
}

void CpuBackend::take_screen(Presenter& p, Rect r, const Surface& to, int x0, int y0)
{
    auto s = p.screen();
    for (int y = r.y0; y < r.y1; y++)
        std::copy_n(s.row(y) + r.x0, r.x1 - r.x0, to.row(y - y0) + (r.x0 - x0));
}

void CpuBackend::shown(Frame& f, bool commit, Rect drawn)
{
    draws_++;
    if (commit)
        for (FrameScratch::Window& w : sc_.windows)
            w.shown = w.used == sc_.win_frame;
    shed_own();
    Rect held = sc_.held_owed();
    due_ = sc_.owed.any() || !held.empty();
    owed_ = {};
    for (int i = 0; i < f.n; i++)
        if (sc_.owed[(size_t)i]) {
            const Op& o = f.ops[i];
            Rect b = op_bounds(o).intersect(o.clip).intersect(kScreen);
            if (!b.empty())
                owed_ = owed_.empty() ? b : owed_.unite(b);
        }
    loose_ = !commit && &f == &next();
    stray_ = commit || whole(drawn) ? held : stray_.unite(held);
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

Rect CpuBackend::slice(Frame& f, int n)
{
    slices_ = n > 1 ? n : own_.empty() ? slices_ : 0;
    if (slices_ < 2)
        return {};
    Rect all = f.damage;
    f.damage.y1 = all.y0 + (all.y1 - all.y0) / slices_--;
    still_n_ = 0;
    return {all.x0, f.damage.y1, all.x1, all.y1};
}

Shown CpuBackend::show(Frame& f, const FrameSources& src, Presenter& p, int64_t, FrameHooks& h, const ShowOpts& o)
{
    Rect left;
    if (o.commit) {
        f.damage = diff(f, src, o.extra);
        if (f.damage.empty())
            return Shown::None;
        if (const Rect& d = f.damage;
            (d.x1 - d.x0) * (d.y1 - d.y0) * 100L >= (long)kPortraitW * kPortraitH * o.whole_from)
            f.damage = kScreen;
        left = slice(f, o.slices);
    } else {
        still_n_ = slices_ = 0;
        owe(f);
    }
    shown(f, o.commit, cpu(f, src, p, h, o.sole));
    if (!left.empty()) {
        pend_ = pend_.unite(left);
        due_ = true;
    }
    return Shown::Cpu;
}

void CpuBackend::owe(Frame& f) const
{
    if (!(f.flags & kFrameParts) || owed_.empty())
        return;
    f.parts.add(owed_);
    f.damage = f.damage.empty() ? owed_ : f.damage.unite(owed_);
}

void CpuBackend::warm_layers(WarmBy by, Warm owner, const FrameSources* src, const uint16_t* ids, int n)
{
    auto at = std::find_if(sets_.begin(), sets_.end(), [&](const WarmSet& w) { return w.by == by; });
    if (n <= 0) {
        if (at != sets_.end()) {
            sets_.erase(at);
            place();
        }
        return;
    }
    if (!src) {
        if (!std::exchange(src_said_, true))
            fprintf(stderr, "funeos: cpu warm set %d has no source\n", (int)by);
        return;
    }
    if (at != sets_.end() && at->owner == owner && at->src == src && at->ids.size() == (size_t)n &&
        std::equal(at->ids.begin(), at->ids.end(), ids)) {
        bool moved = sc_.windows_on && std::any_of(ids, ids + n, [&](uint16_t id) {
            const FrameScratch::Window* w = sc_.window(id);
            PaintedExt e;
            return src->extent(id, e) && !e.r.empty() && window_kind(e) &&
                   (w && w->place == FrameScratch::kOwnPlace) != window_own(e);
        });
        if (moved)
            place();
        return;
    }
    if (at == sets_.end())
        at = sets_.insert(sets_.end(), WarmSet{by});
    at->owner = owner;
    at->src = src;
    at->ids.assign(ids, ids + n);
    place();
}

void CpuBackend::place()
{
    if (!sc_.windows_on)
        return;
    for (FrameScratch::Window& w : sc_.windows)
        w.warm = false;
    if (sc_.spare_n > 0)
        for (const WarmSet& s : sets_)
            for (uint16_t id : s.ids) {
                const FrameScratch::Window* w = sc_.window(id);
                PaintedExt e;
                if (w && w->place == FrameScratch::kOwnPlace && s.src->extent(id, e) && !e.r.empty() &&
                    window_kind(e) && !window_own(e))
                    sc_.window_drop(id);
            }
    for (Warm owner : kWarmOrder)
        for (const WarmSet& s : sets_)
            for (size_t i = 0; s.owner == owner && i < s.ids.size(); i++)
                place(s, s.ids[i]);
    shed_own();
}

void CpuBackend::place(const WarmSet& s, uint16_t id)
{
    FrameScratch::Window* w = sc_.window(id);
    PaintedExt e;
    if ((w && w->warm) || !s.src->extent(id, e) || e.r.empty() || !window_kind(e))
        return;
    bool press = std::any_of(sets_.begin(), sets_.end(), [&](const WarmSet& o) {
        return o.owner == Warm::Press && std::find(o.ids.begin(), o.ids.end(), id) != o.ids.end();
    });
    int h = e.r.y1 - e.r.y0, n = press ? h : std::min(h, kPortraitH), y0 = std::clamp(0, e.r.y0, e.r.y1 - n);
    if (w && (w->n != n || (w->place == FrameScratch::kOwnPlace) != window_own(e) || !window_extent(sc_, *w, e))) {
        sc_.window_drop(id);
        w = nullptr;
    }
    if (!w)
        w = window_place(sc_, id, e, y0, n, window_own(e), false);
    size_t need = (size_t)(e.r.x1 - e.r.x0) * (size_t)n;
    for (int p : {2, 0, 1}) {
        const FramePlane& l = sc_.lent[p];
        if (w || window_own(e) || !l.px || (!l.mask && !e.opaque) || sc_.lent_used[p])
            continue;
        size_t end = 0;
        for (const FrameScratch::Window& o : sc_.windows)
            if (o.place == p && o.warm)
                end = std::max(end, o.at + (size_t)(o.r.x1 - o.r.x0) * (size_t)o.n);
        if (end + need > (e.opaque ? l.bytes / sizeof(Pix) : std::min(l.bytes / sizeof(Pix), l.mask_bytes)))
            continue;
        for (size_t i = sc_.windows.size(); i-- > 0;)
            if (sc_.windows[i].place == p && !sc_.windows[i].warm)
                sc_.window_drop(sc_.windows[i].layer);
        w = window_place(sc_, id, e, y0, n, false, false);
    }
    if (w)
        w->warm = true;
}

void CpuBackend::shed_own()
{
    for (size_t i = sc_.windows.size(); i-- > 0;) {
        const FrameScratch::Window& w = sc_.windows[i];
        if (w.place == FrameScratch::kOwnPlace && !w.warm && !w.shown)
            sc_.window_drop(w.layer);
    }
}

void CpuBackend::rest_step(const RestTick& tick)
{
    int64_t spare = tick.spare;
    if (spare <= 0 || sc_.windows.empty())
        return;
    int64_t t0 = prof::mono_ns();
    bool first = true;
    visited_.clear();
    for (Warm owner : kWarmOrder)
        for (const WarmSet& s : sets_)
            for (size_t i = 0; s.owner == owner && i < s.ids.size(); i++) {
                uint16_t id = s.ids[i];
                if (std::find(visited_.begin(), visited_.end(), id) != visited_.end())
                    continue;
                FrameScratch::Window* w = sc_.window(id);
                PaintedExt e;
                if (!w || !w->warm || !s.src->extent(id, e))
                    continue;
                visited_.push_back(id);
                if (!window_kind(e) || !window_extent(sc_, *w, e)) {
                    sc_.window_drop(id);
                    place(s, id);
                    if (!(w = sc_.window(id)))
                        continue;
                }
                for (bool retried = false;;) {
                    if (w->version == e.version && w->epoch == e.epoch && w->p0 >= w->p1) {
                        if (retried || !window_retry(*w))
                            break;
                        retried = true;
                    }
                    int64_t t = prof::mono_ns();
                    if (!std::exchange(first, false) && t - t0 + band_ns_ > spare)
                        return;
                    if (window_paint(sc_, *w, *s.src, e.version, e.epoch, kWindowBand) == Painted::Gone) {
                        sc_.window_drop(id);
                        break;
                    }
                    band_ns_ = prof::mono_ns() - t;
                }
            }
}

bool CpuBackend::warm_owed() const
{
    for (const WarmSet& s : sets_)
        for (uint16_t id : s.ids) {
            const FrameScratch::Window* w = sc_.window(id);
            PaintedExt e;
            if (w && w->warm &&
                (window_owes(*w) ||
                 (s.src->extent(id, e) && (e.version != w->version || e.epoch != w->epoch || e.opaque != w->opaque))))
                return true;
        }
    return false;
}

bool CpuBackend::warm_owed(WarmBy by) const
{
    for (const WarmSet& s : sets_)
        for (uint16_t id : s.ids) {
            const FrameScratch::Window* w = sc_.window(id);
            PaintedExt e;
            if (s.by == by && w && w->warm &&
                (window_owes(*w) ||
                 (s.src->extent(id, e) && (e.version != w->version || e.epoch != w->epoch || e.opaque != w->opaque))))
                return true;
        }
    return false;
}

bool CpuBackend::layer_whole(uint16_t layer, uint32_t version, Rect) const
{
    const FrameScratch::Window* w = sc_.window(layer);
    if (!w || !w->warm || w->shown)
        return true;
    if (w->version != version || window_owes(*w))
        return false;
    for (const WarmSet& s : sets_)
        if (PaintedExt e; std::find(s.ids.begin(), s.ids.end(), layer) != s.ids.end() && s.src->extent(layer, e))
            return e.epoch == w->epoch && e.opaque == w->opaque;
    return true;
}

bool CpuBackend::layer_kept(uint16_t layer, uint32_t version) const
{
    const FrameScratch::Window* w = sc_.windows_on ? sc_.window(layer) : nullptr;
    return w && w->version == version && !window_owes(*w);
}

bool CpuBackend::layer_rows(uint16_t layer, uint32_t version, int y0, int y1) const
{
    const FrameScratch::Window* w = sc_.window(layer);
    if (!sc_.windows_on)
        return true;
    return w && w->version == version && !w->bn && w->y0 <= y0 && w->y0 + w->n >= y1 &&
           (w->p0 >= w->p1 || w->p1 <= y0 || w->p0 >= y1);
}

bool CpuBackend::held_rows(uint16_t layer, uint32_t version, int y0, int y1, WindowRows& out) const
{
    const FrameScratch::Window* w = sc_.windows_on ? sc_.window(layer) : nullptr;
    if (!w || y0 >= y1 || w->place != FrameScratch::kOwnPlace || w->opaque || !layer_rows(layer, version, y0, y1))
        return false;
    int width = w->r.x1 - w->r.x0;
    size_t at = (size_t)(y0 - w->y0) * (size_t)width;
    out = {w->px.data() + at, w->m.data() + at, w->r.x0, width, y1 - y0};
    return true;
}

void CpuBackend::show_rows(const FrameSources& src, uint16_t layer, int y0, int y1)
{
    FrameScratch::Window* w = sc_.windows_on ? sc_.window(layer) : nullptr;
    PaintedExt e;
    if (w && src.extent(layer, e) && window_kind(e) && window_extent(sc_, *w, e) &&
        window_need(sc_, *w, src, e, y0, y1) == Painted::Gone)
        sc_.window_drop(layer);
}

void CpuBackend::show_apart(const FrameSources& src, uint16_t layer)
{
    constexpr int kMenuPlane = 2;
    PaintedExt e;
    if (!sc_.windows_on || !src.extent(layer, e) || e.r.empty() || !window_kind(e))
        return;
    FrameScratch::Window* w = sc_.window(layer);
    const bool warm = w && w->warm;
    if (w && (w->place != kMenuPlane || !window_extent(sc_, *w, e))) {
        sc_.window_drop(layer);
        w = nullptr;
    }
    if (!w)
        w = window_place(sc_, layer, e, e.r.y0, std::min(e.r.y1 - e.r.y0, kPortraitH), window_own(e), false);
    if (w)
        w->warm = warm;
    if (w && (w->place != kMenuPlane || window_need(sc_, *w, src, e, e.r.y0, e.r.y1) == Painted::Gone))
        sc_.window_drop(layer);
}

void CpuBackend::hold_windows(bool on)
{
    sc_.windows_on = on;
    if (on)
        return;
    sc_.win_dropped += (uint32_t)sc_.windows.size();
    sc_.windows.clear();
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
    fprintf(stderr, "funeos: motion text lock failed: %s\n", strerror(e));
    return 0;
}

}
