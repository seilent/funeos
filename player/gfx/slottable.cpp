#include "gpuslot.h"

#include <algorithm>
#include <ctime>
#include <utility>

#include "../core/log.h"

namespace fd {

namespace {

constexpr std::pair<int, int> kStaleAll{0, INT32_MAX};
constexpr int kDueRows = 240;
constexpr int64_t kHandNs = 10000000, kOwedNs = 600000;
constexpr int64_t kTexelPs = 8500, kRowPs = std::max<int64_t>(board::kGlOpenRowNs, 1) * 1000;
constexpr int64_t kRectNs = 100000, kRectBufPs = 2200, kRectTexelPs = 6200;
constexpr int kRectWaits = 3, kRectRows = 16, kRectSlice = 128;

bool tap_meets(const GlDraw& d, int k, int ox, int oy, const Rect& r)
{
    const GlRect& t = gl_tap(d, k);
    const int ring = d.filter == GlFilter::Nearest && gl_upright(d.m) ? 0 : 1;
    return !Rect{t.x0 - ox, t.y0 - oy, t.x1 - ox, t.y1 - oy}.grow(ring).intersect(r).empty();
}

template <class B> int own_cols(const B& b) { return b.stacked && b.cols > 0 ? b.cols : b.w; }

template <class B> int own_rows(const B& b, int rows)
{
    return b.stacked ? (int)(((int64_t)rows * own_cols(b) * kTexelPs + kRowPs - 1) / kRowPs) : rows;
}

}

void SlotTable::open(const std::vector<int>& slot_bufs, const std::vector<uint8_t>& kinds)
{
    slots_.assign(slot_bufs.size(), Slot{});
    stale_.clear();
    rects_.clear();
    for (size_t i = 0; i < slot_bufs.size(); i++) {
        slots_[i].n = slots_[i].n0 = std::clamp(slot_bufs[i], 1, 2);
        slots_[i].kind = i < kinds.size() ? kinds[i] : 0;
    }
}

void SlotTable::assign(int slot, const SlotBuf* b, int n)
{
    if (slot < 1 || slot > (int)slots_.size() || n != slots_[slot - 1].n)
        return;
    Slot& sl = slots_[slot - 1];
    int n0 = sl.n0;
    uint8_t kind = sl.kind;
    sl = Slot{};
    sl.n = n;
    sl.n0 = n0;
    sl.kind = kind;
    for (int j = 0; j < n; j++) {
        static_cast<SlotBuf&>(sl.b[j]) = b[j];
        sl.b[j].dirty = true;
        stale_take(sl.b[j]);
        sl.b[j].last = b[j].id < last_.size() ? last_[b[j].id] : 0;
        sl.b[j].kind = kind;
        sl.b[j].slot = slot;
        if constexpr (board::kGlUpSpans > 0)
            wipe_fit(sl.b[j]);
    }
    sl.on = true;
}

void SlotTable::release(int slot)
{
    if (slot < 1 || slot > (int)slots_.size())
        return;
    Slot& sl = slots_[slot - 1];
    for (int j = 0; sl.on && j < sl.n; j++) {
        if (sl.b[j].id >= last_.size())
            last_.resize((size_t)sl.b[j].id + 1, 0);
        last_[sl.b[j].id] = sl.b[j].last;
        stale_keep(sl.b[j]);
        rect_drop(sl.b[j].id);
    }
    int n0 = sl.n0;
    uint8_t kind = sl.kind;
    sl = Slot{};
    sl.n = sl.n0 = n0;
    sl.kind = kind;
}

void SlotTable::ahead_open(int slot, bool on)
{
    if (slot < 1 || slot > (int)slots_.size())
        return;
    kind_set(slots_[slot - 1], kSlotOpen | (on ? kSlotWatch : 0), on);
}

void SlotTable::kind_set(Slot& sl, uint8_t bits, bool on)
{
    sl.kind = on ? (uint8_t)(sl.kind | bits) : (uint8_t)(sl.kind & ~bits);
    for (int j = 0; j < sl.n; j++)
        sl.b[j].kind = sl.kind;
}

bool SlotTable::grow(int slot, const SlotBuf& b)
{
    if (!bound(slot) || slots_[slot - 1].n != 1)
        return false;
    Slot& sl = slots_[slot - 1];
    sl.b[1] = Rec{};
    static_cast<SlotBuf&>(sl.b[1]) = b;
    sl.b[1].dirty = true;
    stale_take(sl.b[1]);
    sl.b[1].last = b.id < last_.size() ? last_[b.id] : 0;
    sl.b[1].kind = sl.kind;
    sl.b[1].slot = slot;
    sl.n = 2;
    return true;
}

int SlotTable::shrink(int slot, uint32_t done)
{
    if (!bound(slot))
        return -1;
    Slot& sl = slots_[slot - 1];
    if (sl.n != 2 || sl.n0 != 1 || sl.cur < 0 || sl.band >= 0 || sl.pend >= 0 || sl.writing >= 0 || sl.pin >= 0)
        return -1;
    int o = 1 - sl.cur;
    if (!sl.b[o].whole || buf_sampled(slot, o, done))
        return -1;
    if (sl.b[o].id >= last_.size())
        last_.resize((size_t)sl.b[o].id + 1, 0);
    last_[sl.b[o].id] = sl.b[o].last;
    stale_keep(sl.b[o]);
    if (sl.cur == 1)
        sl.b[0] = sl.b[1];
    sl.b[1] = Rec{};
    sl.cur = 0;
    sl.n = 1;
    return o;
}

bool SlotTable::sampled(int slot, uint32_t done) const
{
    if (!bound(slot))
        return false;
    const Slot& sl = slots_[slot - 1];
    for (int j = 0; j < sl.n; j++)
        if ((sl.b[j].last && (int32_t)(sl.b[j].last - done) > 0) || (sl.b[j].packed && id_busy(sl.b[j].id, done)))
            return true;
    return false;
}

bool SlotTable::id_busy(uint32_t id, uint32_t done) const
{
    for (const Slot& sl : slots_)
        for (int j = 0; sl.on && j < sl.n; j++)
            if (sl.b[j].id == id && sl.b[j].last && (int32_t)(sl.b[j].last - done) > 0)
                return true;
    return false;
}

int SlotTable::pick(const Slot& sl, uint32_t layer, uint32_t version, bool both, bool band, uint32_t done,
                    bool cells) const
{
    auto sampled = [&](const Rec& b) {
        return (b.last && (int32_t)(b.last - done) > 0) || (b.packed && id_busy(b.id, done));
    };
    bool held_buf = sl.pin >= 0;
    if (both)
        return sampled(sl.b[0]) || (sl.n > 1 && sampled(sl.b[1])) ? -1 : 0;
    if (band && sl.band >= 0 && sl.band != sl.pin && sl.b[sl.band].layer == layer &&
        sl.b[sl.band].version == version && !sl.b[sl.band].whole)
        return sl.band;
    for (int j = 0; j < sl.n; j++)
        if (j != sl.pin && (j != sl.cur || sl.n == 1 || held_buf) && (!sampled(sl.b[j]) || (cells && sl.n == 1)))
            return j;
    return -1;
}

bool SlotTable::adopt(int slot, uint32_t layer, uint32_t version, uint32_t done)
{
    if (!writable(slot) || slots_[slot - 1].n != 1 || slots_[slot - 1].pin >= 0 || sampled(slot, done))
        return false;
    Slot& sl = slots_[slot - 1];
    Rec& b = sl.b[0];
    b.owed = b.wait = Rect{};
    b.layer = layer;
    b.version = version;
    b.whole = true;
    b.prefix = b.dirty = false;
    b.first = b.ahead = b.gx = 0;
    b.gnd = 0;
    b.rows = b.ink = b.h;
    b.cols = b.w;
    stale_none(b);
    rect_drop(b.id);
    sl.cur = 0;
    sl.band = sl.pend = sl.writing = -1;
    sl.named = false;
    return true;
}

int SlotTable::target(int slot, uint32_t layer, uint32_t version, bool band, uint32_t done) const
{
    return writable(slot) ? pick(slots_[slot - 1], layer, version, false, band, done, false) : -1;
}

bool SlotTable::write(int slot, uint32_t layer, uint32_t version, bool both, GpuWrite& w, bool band, uint32_t done,
                      const SlotDamage* d, bool cells, bool range, bool copy, int64_t room)
{
    if (!writable(slot))
        return false;
    Slot& sl = slots_[slot - 1];
    uint32_t trace = 0;
    bool traced = false;
    auto rest = [&](const Rec& b, Rect* bs, int nb) {
        Rect parts[kGpuBands];
        int got = b.traced && d && d->bands ? d->bands(d->ctx, layer, b.from, b.version, parts, kGpuBands - 1) : -1;
        int n = nb;
        for (int i = 0; i < got; i++)
            if (Rect c = parts[i].intersect(b.owed); !c.empty()) {
                if (n >= kGpuBands - 1)
                    return -1;
                bs[n++] = c;
            }
        return n > nb ? n : -1;
    };
    auto apart = [](Rect* bs, int& nb) {
        for (int i = 0; i < nb; i++)
            for (int j = i + 1; j < nb; j++)
                if (bs[i].y0 < bs[j].y1 && bs[j].y0 < bs[i].y1) {
                    bs[i] = bs[i].unite(bs[j]);
                    bs[j] = bs[--nb];
                    i = -1;
                    break;
                }
        Rect all;
        for (int i = 0; i < nb; i++)
            all = all.unite(bs[i]);
        return all;
    };
    auto owed = [&](const Rec& b, bool& span, Rect* bs, int& nb, Rect& wait) {
        Rect all{0, 0, b.w, b.h}, r, base;
        uint32_t from = 0;
        traced = false;
        span = false;
        nb = 0;
        wait = b.layer == layer ? b.wait : Rect{};
        if (d && d->base && d->base(d->ctx, layer, base, from) &&
            (b.layer != layer || (int32_t)(b.version - from) <= 0)) {
            wait = base.intersect(all);
            if (version == from)
                return Rect{};
            if (!d->span || !d->span(d->ctx, layer, from, version, r)) {
                wait = {};
                return all;
            }
            span = true;
            int got = d->bands ? d->bands(d->ctx, layer, from, version, bs, kGpuBands - 1) : -1;
            for (int i = 0; i < got; i++)
                if (Rect c = bs[i].intersect(all); !c.empty())
                    bs[nb++] = c;
            return r.intersect(all);
        }
        if (b.layer != layer)
            return all;
        if (b.version == version) {
            int n = b.owed.empty() ? -1 : rest(b, bs, 0);
            if (n < 0)
                return b.owed;
            nb = n;
            traced = true;
            trace = b.from;
            return apart(bs, nb);
        }
        if (!d || !d->span || !d->span(d->ctx, layer, b.version, version, r))
            return all;
        span = true;
        int got = d->bands ? d->bands(d->ctx, layer, b.version, version, bs, kGpuBands - 1) : -1;
        for (int i = 0; i < got; i++)
            if (Rect c = bs[i].intersect(all); !c.empty())
                bs[nb++] = c;
        traced = got >= 0;
        trace = b.version;
        if (got >= 0 && !b.owed.empty()) {
            if (int n = rest(b, bs, nb); n > 0) {
                nb = n;
                trace = b.from;
                return apart(bs, nb);
            }
            bs[nb++] = b.owed;
            traced = false;
        }
        return r.intersect(all).unite(b.owed);
    };
    both = both && sl.pin < 0;
    int k = pick(sl, layer, version, both, band, done, cells);
    if (k < 0) {
        skips_++;
        return false;
    }
    bool here = false;
    if (room > 0 && band && d && !both && !range && sl.n == 2 && sl.cur >= 0 && sl.pin < 0 && sl.pend < 0) {
        const Rec& c = sl.b[sl.cur];
        const Rec& t = sl.b[k];
        auto full = [](Rect r, const Rec& b) { return r.x0 <= 0 && r.y0 <= 0 && r.x1 >= b.w && r.y1 >= b.h; };
        auto size = [](Rect r) {
            return r.empty() ? 0 : (int64_t)(r.x1 - r.x0) * (r.y1 - r.y0) * (int64_t)sizeof(uint32_t);
        };
        bool span = false;
        Rect bs[kGpuBands], wait, o{0, 0, c.w, c.h};
        int nb = 0;
        int64_t due = 0;
        if (c.whole && c.layer == layer && c.version != version && !buf_sampled(slot, sl.cur, done)) {
            Rect r = owed(t, span, bs, nb, wait);
            due = full(r, t) ? room + 1 : nb ? 0 : size(r);
            for (int i = 0; i < nb; i++)
                due += size(bs[i]);
        }
        if (due > room)
            o = owed(c, span, bs, nb, wait);
        here = !full(o, c) && size(o) <= room;
        k = here ? sl.cur : k;
    }
    if (sl.named) {
        sl.pend = -1;
        sl.named = false;
    }
    w = GpuWrite{};
    w.n = both ? sl.n : 1;
    for (int j = 0; j < w.n; j++) {
        int m = both ? j : k;
        w.px[j] = sl.b[m].px;
        w.owed[j] = sl.wbase[m] = owed(sl.b[m], sl.wspan[m], w.band[j], w.bands[j], sl.wwait[m]);
        sl.wtraced[m] = traced && !here;
        sl.wfrom[m] = trace;
        if (here)
            w.bands[j] = 0;
    }
    w.stride = sl.b[0].stride;
    sl.writing = both ? 0 : k;
    sl.cur = sl.n == 1 || here ? -1 : sl.cur;
    sl.both = both;
    sl.wrange = range;
    sl.wcopy = copy || here;
    sl.wlayer = layer;
    sl.wversion = version;
    return true;
}

void SlotTable::wrote(int slot, Rect dirty, bool whole, int64_t bytes, const Rect* paid, GpuDefer defer, int gx,
                      uint32_t gnd, const Rect* owe, const GpuRows& put)
{
    if (slot < 1 || slot > (int)slots_.size() || slots_[slot - 1].writing < 0)
        return;
    upload_ += (uint64_t)bytes;
    Slot& sl = slots_[slot - 1];
    auto minus = [](Rect o, Rect d) {
        if (o.empty() || d.x0 > o.x0 || d.x1 < o.x1 || d.y1 <= o.y0 || d.y0 >= o.y1)
            return o;
        if (d.y0 <= o.y0 && d.y1 >= o.y1)
            return Rect{};
        if (d.y0 <= o.y0)
            return Rect{o.x0, d.y1, o.x1, o.y1};
        if (d.y1 >= o.y1)
            return Rect{o.x0, o.y0, o.x1, d.y0};
        return o;
    };
    const Rect all = paid ? dirty.unite(*paid) : dirty, *at = put.r ? put.r : &all;
    const int puts = put.r ? put.n : 1;
    bool kept = whole;
    for (int j = 0; j < sl.n && kept && !sl.wrange; j++)
        if ((sl.both || j == sl.writing) &&
            (!minus(sl.wbase[j], paid ? *paid : dirty).empty() || !minus(sl.wwait[j], dirty).empty()))
            kept = false;
    guard_ += whole && !kept;
    whole = kept;
    bool keep = whole && defer != GpuDefer::None && !sl.both && sl.n == 2 && sl.cur >= 0 && sl.b[sl.cur].whole &&
                sl.b[sl.cur].layer == sl.wlayer;
    for (int j = 0; j < sl.n; j++) {
        Rec& b = sl.b[j];
        if (sl.both || j == sl.writing) {
            bool same = b.layer == sl.wlayer && b.version == sl.wversion;
            Rect left = minus(sl.wbase[j], paid ? *paid : dirty), wait = minus(sl.wwait[j], dirty);
            bool joined = same && dirty.y0 <= b.rows && dirty.y1 >= b.first;
            bool prefix = !sl.wrange && wait.empty() && (same ? b.prefix && dirty.y0 <= b.rows : dirty.y0 <= 0);
            b.ahead = !prefix || !same || dirty.x1 > b.cols ? 0 : std::min(b.ahead, dirty.y0);
            b.cols = same ? std::max(b.cols, dirty.x1) : dirty.x1;
            bool fresh = !sl.wspan[j] && same_rect(sl.wbase[j], Rect{0, 0, b.w, b.h}) && !dirty.empty();
            b.ink = same ? std::max(b.ink, dirty.y1) : fresh ? dirty.y1 : b.h;
            b.prefix = prefix;
            b.first = whole || !sl.wrange ? 0 : joined ? std::min(b.first, dirty.y0) : dirty.y0;
            if (whole)
                b.rows = b.h;
            else if (sl.wrange)
                b.rows = joined ? std::max(b.rows, dirty.y1) : dirty.y1;
            else if (!same && sl.wspan[j])
                b.rows = left.empty() ? b.h : left.y0;
            else if (!same)
                b.rows = dirty.y0 <= 0 ? dirty.y1 : 0;
            else if (dirty.y0 <= b.rows)
                b.rows = std::max(b.rows, sl.wtraced[j] && !left.empty() ? left.y0 : dirty.y1);
            if (!wait.empty())
                b.rows = std::min(b.rows, wait.y0);
            b.owed = left;
            b.wait = wait;
            b.traced = sl.wtraced[j] && !sl.wrange;
            b.from = sl.wfrom[j];
            b.layer = sl.wlayer;
            b.version = sl.wversion;
            b.whole = whole;
            b.gx = gx;
            b.gnd = gnd;
            const bool rects = sl.kind & kSlotRects;
            b.dirty = !rects;
            bool any = rects;
            for (int i = 0; i < puts; i++) {
                bool narrow = put.r && (at[i].x0 > 0 || at[i].x1 < dirty.x1);
                if (rects)
                    rect_add(b, narrow ? Rect{0, at[i].y0, dirty.x1, at[i].y1} : at[i]);
                else if (narrow)
                    stale_add(b, at[i].y0, at[i].y1, at[i].x0, at[i].x1);
                else
                    stale_add(b, at[i].y0, at[i].y1);
                any = any || !at[i].empty();
            }
            if (!any && bytes > 0) {
                stale_add(b, 0, b.h);
                b.ink = b.h;
            }
            b.wrote_at = commits_;
            if ((sl.kind & kSlotWatch) && log_frames_on()) {
                timespec ts{};
                clock_gettime(CLOCK_MONOTONIC, &ts);
                log_info("funeos: gl np write key %d layer %u ver %u dirty %d %d, rows %d of %d, prefix %d whole %d, "
                         "commit %u at %lld us\n",
                         slot, b.layer, b.version, dirty.y0, dirty.y1, b.rows, b.h, (int)prefix, (int)whole, commits_,
                         (long long)ts.tv_sec * 1000000 + ts.tv_nsec / 1000);
            }
        } else if (!sl.wcopy && b.layer == sl.wlayer && b.version == sl.wversion) {
            b.owed = b.owed.unite(owe ? *owe : dirty);
            b.traced = false;
        }
    }
    sl.band = whole || sl.both ? -1 : sl.writing;
    if (keep) {
        sl.pend = sl.writing;
        sl.named = defer == GpuDefer::Named;
    } else if (whole)
        sl.cur = sl.both ? (sl.cur < 0 ? 0 : sl.cur) : sl.writing;
    else if (sl.both)
        sl.cur = -1;
    sl.writing = -1;
    sl.both = sl.wrange = sl.wcopy = false;
}

void SlotTable::owe(int slot, uint32_t layer, uint32_t version, Rect r)
{
    if (!bound(slot))
        return;
    Slot& sl = slots_[slot - 1];
    for (int j = 0; j < sl.n; j++) {
        Rec& b = sl.b[j];
        if (b.layer == layer && b.version == version) {
            b.owed = b.owed.unite(r.intersect(Rect{0, 0, b.w, b.h}));
            b.traced = false;
        }
    }
}

void SlotTable::land()
{
    for (Slot& sl : slots_) {
        if (sl.named)
            continue;
        if (sl.pend >= 0 && sl.b[sl.pend].whole)
            sl.cur = sl.pend;
        sl.pend = -1;
    }
}

namespace {

template <class B> bool spans_sent(const B& b)
{
    if constexpr (board::kGlUpSpans > 0)
        return b.nsp == 0;
    else
        return true;
}

}

bool SlotTable::writes(int slot, uint32_t& layer, uint32_t& version) const
{
    if (!bound(slot) || slots_[slot - 1].writing < 0)
        return false;
    layer = slots_[slot - 1].wlayer;
    version = slots_[slot - 1].wversion;
    return true;
}

bool SlotTable::pend_done(int slot, uint32_t layer, uint32_t version) const
{
    if (!bound(slot))
        return false;
    const Slot& sl = slots_[slot - 1];
    return sl.pend >= 0 && sl.b[sl.pend].whole && sl.b[sl.pend].layer == layer && sl.b[sl.pend].version == version;
}

bool SlotTable::pend_whole(int slot, uint32_t layer, uint32_t version) const
{
    return pend_done(slot, layer, version) && slots_[slot - 1].named;
}

bool SlotTable::pend_held(int slot, uint32_t layer, uint32_t version) const
{
    return pend_whole(slot, layer, version) && spans_sent(slots_[slot - 1].b[slots_[slot - 1].pend]);
}

void SlotTable::land_pend(int slot, uint32_t layer, uint32_t version)
{
    if (!pend_held(slot, layer, version))
        return;
    Slot& sl = slots_[slot - 1];
    sl.cur = sl.pend;
    sl.pend = -1;
    sl.named = false;
}

void SlotTable::land_named(int slot)
{
    if (!bound(slot) || !slots_[slot - 1].named)
        return;
    Slot& sl = slots_[slot - 1];
    const Rec& b = sl.b[sl.pend];
    bool same = sl.cur >= 0 && sl.b[sl.cur].whole && sl.b[sl.cur].layer == b.layer &&
                sl.b[sl.cur].version == b.version && sl.b[sl.cur].owed.empty();
    if (b.whole && !same)
        sl.cur = sl.pend;
    sl.pend = -1;
    sl.named = false;
}

const uint32_t* SlotTable::now(int slot, int* stride, bool other, Rect* owed, uint32_t* version,
                               uint32_t* layer, bool* whole) const
{
    if (slot < 1 || slot > (int)slots_.size() || slots_[slot - 1].cur < 0 || (other && slots_[slot - 1].n < 2))
        return nullptr;
    const Rec& b = slots_[slot - 1].b[slots_[slot - 1].cur ^ (other ? 1 : 0)];
    *stride = b.stride;
    if (owed)
        *owed = b.owed;
    if (version)
        *version = b.version;
    if (layer)
        *layer = b.layer;
    if (whole)
        *whole = b.whole;
    return b.px;
}

bool SlotTable::held(int slot, uint32_t layer, uint32_t version) const
{
    if (!layer || slot < 1 || slot > (int)slots_.size())
        return false;
    const Slot& sl = slots_[slot - 1];
    auto at = [&](int j) { return j >= 0 && sl.b[j].whole && sl.b[j].layer == layer && sl.b[j].version == version; };
    return at(sl.cur) || at(sl.pin);
}

bool SlotTable::pin(int slot, uint32_t layer, uint32_t version)
{
    if (!layer || !bound(slot))
        return false;
    Slot& sl = slots_[slot - 1];
    auto at = [&](int j) { return j >= 0 && sl.b[j].whole && sl.b[j].layer == layer && sl.b[j].version == version; };
    sl.pin = at(sl.cur) ? sl.cur : -1;
    for (int j = 0; j < sl.n && sl.pin < 0; j++)
        if (at(j))
            sl.pin = j;
    return sl.pin >= 0;
}

void SlotTable::unpin(int slot)
{
    if (slot < 1 || slot > (int)slots_.size())
        return;
    Slot& sl = slots_[slot - 1];
    if (sl.pin >= 0 && sl.pin != sl.cur && sl.cur >= 0 && !sl.b[sl.cur].whole && sl.b[sl.pin].whole)
        sl.cur = sl.pin;
    sl.pin = -1;
}

bool SlotTable::held_src(int slot, uint32_t layer, uint32_t version) const
{
    if (!layer || !pinned(slot))
        return false;
    const Slot& sl = slots_[slot - 1];
    const Rec& b = sl.b[sl.pin];
    return sl.pin != sl.cur && b.whole && b.layer == layer && b.version == version;
}

bool SlotTable::owed_rect(int slot, uint32_t layer, uint32_t version, Rect& out) const
{
    if (!layer || !bound(slot))
        return false;
    const Slot& sl = slots_[slot - 1];
    if (sl.band < 0 || sl.band == sl.pin)
        return false;
    const Rec& b = sl.b[sl.band];
    if (b.layer != layer || b.version != version || b.whole)
        return false;
    out = b.owed.unite(b.wait);
    return true;
}

uint32_t SlotTable::buf_id(int slot, int j) const
{
    if (!bound(slot) || j < 0 || j >= slots_[slot - 1].n)
        return 0;
    return slots_[slot - 1].b[j].id;
}

uint32_t SlotTable::buf_last(int slot, int j) const
{
    if (!bound(slot) || j < 0 || j >= slots_[slot - 1].n)
        return 0;
    return slots_[slot - 1].b[j].last;
}

bool SlotTable::buf_sampled(int slot, int j, uint32_t done) const
{
    if (!bound(slot) || j < 0 || j >= slots_[slot - 1].n)
        return true;
    const Rec& b = slots_[slot - 1].b[j];
    return (b.last && (int32_t)(b.last - done) > 0) || (b.packed && id_busy(b.id, done));
}

void SlotTable::stale_add(Rec& b, int y0, int y1, int x0, int x1)
{
    y0 = std::clamp(y0, 0, b.h);
    y1 = std::clamp(y1, 0, b.h);
    if (y0 >= y1)
        return;
    x0 = std::clamp(x0, 0, b.w);
    x1 = std::clamp(x1, 0, b.w);
    using Rows = std::pair<int, int>;
    auto more = [](Rows a, Rows o) { return a.second - a.first >= o.second - o.first ? a : o; };
    bool none = b.stale0 >= b.stale1;
    Rows done{0, 0};
    if (board::kGlOwnAhead > 0 && !none && (b.kind & kSlotPart)) {
        done = more(done, Rows{b.done0, std::min(b.done1, y0)});
        done = more(done, Rows{std::max(b.done0, y1), b.done1});
        done = more(done, Rows{b.stale1, y0});
        done = more(done, Rows{y1, b.stale0});
    }
    b.done0 = done.first;
    b.done1 = done.second;
    b.stale0 = none ? y0 : std::min(b.stale0, y0);
    b.stale1 = none ? y1 : std::max(b.stale1, y1);
    b.nrects = none ? 0 : b.nrects;
    for (int i = 0; i < b.nrects; i++)
        if (Rect& r = b.rects[i]; r.x0 <= x0 && r.x1 >= x1 && y0 <= r.y1 && y1 >= r.y0) {
            r = {r.x0, std::min(r.y0, y0), r.x1, std::max(r.y1, y1)};
            return;
        }
    Rect in{x0, y0, x1, y1};
    if (b.nrects == Rec::kStaleRects)
        stale_join(b, in);
    b.rects[b.nrects++] = in;
}

void SlotTable::stale_join(Rec& b, Rect& in)
{
    auto area = [](const Rect& r) { return (int64_t)(r.x1 - r.x0) * (r.y1 - r.y0); };
    auto at = [&](int i) -> Rect& { return i < b.nrects ? b.rects[i] : in; };
    int p = 0, q = 1;
    int64_t least = INT64_MAX;
    for (int i = 0; i < b.nrects; i++)
        for (int j = i + 1; j <= b.nrects; j++)
            if (int64_t more = area(at(i).unite(at(j))) - area(at(i)) - area(at(j)); more < least) {
                least = more;
                p = i;
                q = j;
            }
    b.rects[p] = at(p).unite(at(q));
    if (q < b.nrects)
        b.rects[q] = in;
    in = b.rects[--b.nrects];
}

GlRect SlotTable::stale_rect(const Rec& b, int y0, int y1)
{
    int x0 = b.w, x1 = 0;
    for (int i = 0; i < b.nrects && !b.stacked; i++)
        if (b.rects[i].y0 < y1 && b.rects[i].y1 > y0) {
            x0 = std::min(x0, b.rects[i].x0);
            x1 = std::max(x1, b.rects[i].x1);
        }
    if (x0 >= x1) {
        x0 = 0;
        x1 = std::min(own_cols(b), b.w);
    }
    return {b.ox + x0, b.oy + y0, b.ox + x1, b.oy + std::min(y1, b.h)};
}

void SlotTable::stale_none(Rec& b) { b.stale0 = b.stale1 = b.done0 = b.done1 = 0; }

void SlotTable::stale_cut(Rec& b, int y0, int y1)
{
    if (y0 <= b.stale0)
        b.stale0 = std::max(b.stale0, y1);
    else if (y1 >= b.stale1)
        b.stale1 = std::min(b.stale1, y0);
    else if ((b.kind & kSlotPart) && y0 < y1) {
        bool meets = b.done0 < b.done1 && y0 <= b.done1 && y1 >= b.done0;
        if (meets || y1 - y0 > b.done1 - b.done0) {
            b.done0 = meets ? std::min(b.done0, y0) : y0;
            b.done1 = meets ? std::max(b.done1, y1) : y1;
        }
    }
    stale_close(b);
    if (b.stale0 >= b.stale1)
        return stale_none(b);
    auto copied = [&](const Rect& r) {
        const int a = std::max(r.y0, b.stale0), e = std::min(r.y1, b.stale1);
        return a >= e || (a >= b.done0 && e <= b.done1);
    };
    b.nrects = (int)(std::remove_if(b.rects, b.rects + b.nrects, copied) - b.rects);
    if constexpr (board::kGlOwnAhead > 0)
        if (!b.stacked)
            stale_fit(b);
}

void SlotTable::stale_close(Rec& b)
{
    if (b.done0 >= b.done1 || (b.stale0 < b.done0 && b.stale1 > b.done1))
        return;
    if (b.stale0 >= b.done0)
        b.stale0 = std::max(b.stale0, b.done1);
    else
        b.stale1 = std::min(b.stale1, b.done0);
    b.done0 = b.done1 = 0;
}

void SlotTable::stale_fit(Rec& b)
{
    const bool hole = b.done0 < b.done1;
    int top = b.stale1, end = b.stale0, up = b.stale0, down = b.stale1;
    for (int i = 0; i < b.nrects; i++) {
        const int a = std::max(b.rects[i].y0, b.stale0), e = std::min(b.rects[i].y1, b.stale1);
        top = std::min(top, a);
        end = std::max(end, e);
        up = a < b.done0 ? std::max(up, std::min(e, b.done0)) : up;
        down = e > b.done1 ? std::min(down, std::max(a, b.done1)) : down;
    }
    if (top >= end)
        return stale_none(b);
    b.stale0 = top;
    b.stale1 = end;
    if (hole) {
        b.done0 = up;
        b.done1 = down;
        stale_close(b);
    }
}

int SlotTable::part_rows(const Rec& b, int y0, int y1)
{
    int rows = own_rows(b, y1 - y0);
    if (y0 >= y1 || board::kGlOpenRowNs <= 0)
        return rows;
    GlRect r = stale_rect(b, y0, y1);
    if ((r.x1 - r.x0) * 4 > b.w)
        return rows;
    int64_t ps = (int64_t)b.w * b.h * kRectBufPs + (int64_t)(r.x1 - r.x0) * (r.y1 - r.y0) * kRectTexelPs;
    return std::min(rows, (int)(ps / kRowPs) + 1);
}

SlotTable::Parts SlotTable::stale_part(const Rec& b, int y0, int y1)
{
    constexpr int kPartLeft = 128;
    if (!(b.kind & kSlotPart))
        return {{{b.stale0, b.stale1}, {0, 0}}};
    bool hole = b.done0 < b.done1;
    y0 -= b.oy + 1;
    y1 -= b.oy - 1;
    int more = hole && y0 < b.done0 && y1 > b.done1 ? 0 : board::kGlOwnAhead;
    auto side = [&](int top, int end) -> std::pair<int, int> {
        int a = std::max(y0, top), e = std::min(y1, end);
        if (a >= e)
            return {0, 0};
        bool inside = a > top && e < end;
        if (inside && hole) {
            if (a - top <= end - e)
                a = top;
            else
                e = end;
        }
        if (a == top)
            e = std::min(std::max(e, a + more), end);
        else if (hole || !inside)
            a = std::max(std::min(a, e - more), top);
        if (end - top - (e - a) < kPartLeft)
            return {top, end};
        return {a, e};
    };
    if (!hole)
        return {{side(b.stale0, b.stale1), {0, 0}}};
    return {{side(b.stale0, b.done0), side(b.done1, b.stale1)}};
}

template <class Meets> SlotTable::Parts SlotTable::part_used(const Rec& b, Parts parts, const Meets& meets)
{
    if (!(b.kind & kSlotPart) || b.stacked)
        return parts;
    for (auto& [a, e] : parts) {
        int y0 = e, y1 = a;
        for (int i = 0; i < b.nrects; i++) {
            const Rect r = b.rects[i].intersect(Rect{0, a, b.w, e});
            if (r.empty() || ((r.x0 > 0 || r.x1 < b.w) && !meets(r)))
                continue;
            y0 = std::min(y0, r.y0);
            y1 = std::max(y1, r.y1);
        }
        const bool ends = y0 == b.stale0 || y1 == b.stale1 || y1 == b.done0 || y0 == b.done1;
        if (y0 >= y1)
            a = e = 0;
        else if (ends || b.done0 >= b.done1) {
            a = y0;
            e = y1;
        }
    }
    return parts;
}

std::pair<int, int> SlotTable::stale_at(const Rec& b, Rect r)
{
    if (b.stacked)
        return {r.y0, r.y1};
    int y0 = r.y1, y1 = r.y0;
    for (int i = 0; i < b.nrects; i++)
        if (Rect in = b.rects[i].intersect(r); !in.empty()) {
            y0 = std::min(y0, in.y0);
            y1 = std::max(y1, in.y1);
        }
    return {y0, y1};
}

std::pair<int, int> SlotTable::stale_pass(const Rec& b, Rect r)
{
    auto [a, e] = stale_at(b, r);
    const bool hole = b.done0 < b.done1;
    a = std::max(a, b.stale0);
    e = std::min(e, b.stale1);
    if (hole && a >= b.done0)
        a = std::max(a, b.done1);
    if (hole && e <= b.done1)
        e = std::min(e, b.done0);
    if (a >= e || a <= b.stale0 || e >= b.stale1)
        return {a, e};
    const bool part = b.kind & kSlotPart, above = part && hole && e <= b.done0, below = part && hole && a >= b.done1;
    if (part && !above && !below)
        return {a, e};
    const int top = below ? b.done1 : b.stale0, end = above ? b.done0 : b.stale1;
    const int most = std::max(board::kGlOwnAhead, e - a);
    if (a - top <= end - e)
        return {top, std::min(e, top + most)};
    return {std::max(a, end - most), end};
}

void SlotTable::stale_keep(const Rec& b)
{
    if constexpr (board::kGlOwnAhead > 0) {
        if (b.stacked)
            return;
        if (b.id >= stale_.size())
            stale_.resize((size_t)b.id + 1, kStaleAll);
        stale_[b.id] = b.by_row && !(b.kind & kSlotRects) ? std::pair<int, int>{b.stale0, b.stale1} : kStaleAll;
    }
}

void SlotTable::stale_take(Rec& b) const
{
    b.by_row = !b.packed && (b.stacked || b.bytes == (uint64_t)b.stride * sizeof(uint32_t) * (uint64_t)b.h);
    bool known = b.by_row && !b.stacked && b.id < stale_.size();
    b.stale0 = known ? std::min(stale_[b.id].first, b.h) : 0;
    b.stale1 = known ? std::min(stale_[b.id].second, b.h) : b.stacked ? 0 : b.h;
    b.rects[0] = {0, 0, b.w, b.h};
    b.nrects = 1;
}

SlotTable::Rec* SlotTable::rect_buf(uint32_t id)
{
    for (Slot& sl : slots_)
        for (int j = 0; sl.on && (sl.kind & kSlotRects) && j < sl.n; j++)
            if (sl.b[j].id == id)
                return &sl.b[j];
    return nullptr;
}

void SlotTable::rect_add(const Rec& b, Rect r)
{
    r = r.intersect(Rect{0, 0, b.w, b.h});
    if (r.empty())
        return;
    for (GpuOwnRect& o : rects_) {
        if (o.id != b.id || o.r.x0 != r.x0 || o.r.x1 != r.x1 || r.y0 > o.r.y1 || o.r.y0 > r.y1)
            continue;
        o.r = o.r.unite(r);
        return;
    }
    rect_waits_ = rects_.empty() ? 0 : rect_waits_;
    rects_.push_back({b.id, r});
}

void SlotTable::rect_drop(uint32_t id)
{
    rects_.erase(std::remove_if(rects_.begin(), rects_.end(), [&](const GpuOwnRect& o) { return o.id == id; }),
                 rects_.end());
}

void SlotTable::rects_back(const GpuOwnRect* r, size_t n)
{
    for (size_t i = n; i-- > 0;)
        if (const Rec* b = rect_buf(r[i].id))
            rects_.insert(rects_.begin(), GpuOwnRect{b->id, Rect{r[i].r.x0 - b->ox, r[i].r.y0 - b->oy,
                                                                 r[i].r.x1 - b->ox, r[i].r.y1 - b->oy}});
}

bool SlotTable::rect_copied(int slot, Rect r) const
{
    uint32_t id = buf_id(slot, 0);
    return id && std::none_of(rects_.begin(), rects_.end(),
                              [&](const GpuOwnRect& o) { return o.id == id && !o.r.intersect(r).empty(); });
}

void SlotTable::rect_say(uint32_t seq, const Rec& b, Rect r) const
{
    if (log_info_on() && log_frames_on())
        log_info("funeos: gl own rect seq %u key %d id %u rect %d %d %d %d, %zu owed\n", seq, b.slot, b.id, r.x0, r.y0,
                 r.x1, r.y1, rects_.size());
}

void SlotTable::rect_send(uint32_t seq, GlFrameCmd& c, Rec& b, Rect r, bool after)
{
    GlDraw& o = c.draws[c.count++];
    o = GlDraw{};
    o.op = GlOp::Own;
    o.src[0] = b.id;
    o.sub[0] = GlRect{b.ox + r.x0, b.oy + r.y0, b.ox + r.x1, b.oy + r.y1};
    o.mode = after;
    b.last = seq;
    hand_from_ = seq;
    rect_say(seq, b, r);
}

bool SlotTable::rect_take(uint32_t seq, GlFrameCmd& c, int rows, bool late, bool after)
{
    const uint32_t id = rects_.front().id;
    Rec* b = rect_buf(id);
    if (!b) {
        rect_drop(id);
        return false;
    }
    if (std::find(owed_.begin(), owed_.end(), id) != owed_.end()) {
        if (!late || c.count >= kGlMaxDraws)
            return false;
        rect_send(seq, c, *b, rects_.front().r, after);
        rect_drop(id);
        return true;
    }
    int64_t left = (int64_t)rows * board::kGlOpenRowNs - kRectNs - (int64_t)b->w * b->h * kRectBufPs / 1000;
    bool any = false;
    for (size_t i = 0; i < rects_.size() && c.count < kGlMaxDraws;) {
        if (rects_[i].id != id) {
            i++;
            continue;
        }
        Rect& r = rects_[i].r;
        const int h = r.y1 - r.y0;
        const int64_t row = std::max<int64_t>((int64_t)(r.x1 - r.x0) * kRectTexelPs / 1000, 1);
        const int fit = (int)std::clamp<int64_t>(left / row, 0, h);
        if (fit < std::min(h, late ? kRectRows : kRectSlice))
            break;
        rect_send(seq, c, *b, Rect{r.x0, r.y0, r.x1, r.y0 + fit}, after);
        left -= row * fit;
        any = true;
        if (fit < h) {
            r.y0 += fit;
            break;
        }
        rects_.erase(rects_.begin() + (std::ptrdiff_t)i);
    }
    return any;
}

bool SlotTable::rect_commit(uint32_t seq, GlFrameCmd& c, uint32_t draws, int used, bool busy)
{
    auto drawn = [&](const GpuOwnRect& o) {
        for (uint32_t d = 0; d < draws; d++)
            for (int k = 0; k < gl_srcs(c.draws[d].op); k++) {
                const Rec& u = *used_[d][k];
                const GlRect& t = gl_tap(c.draws[d], k);
                if (u.id == o.id && !Rect{t.x0 - u.ox, t.y0 - u.oy, t.x1 - u.ox, t.y1 - u.oy}.intersect(o.r).empty())
                    return true;
            }
        return false;
    };
    bool any = false;
    for (size_t i = 0; i < rects_.size() && c.count < kGlMaxDraws;) {
        Rec* b = drawn(rects_[i]) ? rect_buf(rects_[i].id) : nullptr;
        if (!b) {
            i++;
            continue;
        }
        rect_send(seq, c, *b, rects_[i].r, false);
        rects_.erase(rects_.begin() + (std::ptrdiff_t)i);
        any = true;
    }
    if (!any && !busy && screen_ && !rects_.empty()) {
        const bool late = ++rect_waits_ > kRectWaits;
        any = rect_take(seq, c, (late ? std::max(open_rows_, board::kGlOwnAhead) : open_rows_) - used, late, true);
    }
    rect_waits_ = any ? 0 : rect_waits_;
    return any;
}

void SlotTable::spoil(int slot)
{
    if (bound(slot))
        for (int j = 0; j < slots_[slot - 1].n; j++)
            stale_add(slots_[slot - 1].b[j], 0, slots_[slot - 1].b[j].h);
}

void SlotTable::flattened(int slot, int j, const GlRect& d)
{
    if constexpr (board::kGlOwnAhead > 0) {
        if (!bound(slot) || j < 0 || j >= slots_[slot - 1].n)
            return;
        Rec& b = slots_[slot - 1].b[j];
        int in = b.rung ? 1 : 0;
        if (!b.by_row || d.x0 > in || d.x1 < b.w - in)
            return;
        stale_cut(b, d.y0 <= in ? 0 : d.y0, d.y1 >= b.h - in ? b.h : d.y1);
        b.dirty = b.dirty && b.stale1 > b.stale0;
    }
}

void SlotTable::flat(int slot, int j, uint32_t seq)
{
    if (!bound(slot) || j < 0 || j >= slots_[slot - 1].n)
        return;
    Slot& sl = slots_[slot - 1];
    sl.cur = j;
    sl.band = -1;
    sl.b[j].whole = true;
    sl.b[j].gx = 0;
    sl.b[j].gnd = 0;
    sl.b[j].last = seq;
    if constexpr (board::kGlUpSpans > 0)
        span_clear(sl.b[j]);
}

void SlotTable::flat(int slot, int j, uint32_t seq, uint32_t layer, uint32_t version)
{
    if (!bound(slot) || j < 0 || j >= slots_[slot - 1].n)
        return;
    flat(slot, j, seq);
    Rec& b = slots_[slot - 1].b[j];
    b.layer = layer;
    b.version = version;
    b.rows = b.ink = b.h;
    b.first = 0;
    b.owed = b.wait = {};
}

void SlotTable::drop(int slot, int j)
{
    if (!bound(slot) || j < 0 || j >= slots_[slot - 1].n)
        return;
    Slot& sl = slots_[slot - 1];
    Rec& b = sl.b[j];
    b.whole = false;
    b.layer = b.version = 0;
    b.rows = b.first = 0;
    b.gx = 0;
    b.gnd = 0;
    b.ahead = b.ink = b.cols = 0;
    stale_add(b, 0, b.h);
    b.prefix = false;
    sl.band = sl.band == j ? -1 : sl.band;
    sl.pin = sl.pin == j ? -1 : sl.pin;
    if (sl.pend == j) {
        sl.pend = -1;
        sl.named = false;
    }
}

void SlotTable::ring(int slot, int j, int w, int h, bool edge)
{
    if (!bound(slot) || j < 0 || j >= slots_[slot - 1].n)
        return;
    Rec& b = slots_[slot - 1].b[j];
    w = std::min(w, b.w);
    h = std::min(h, b.h);
    if (!b.px || w <= 0 || h <= 0)
        return;
    if constexpr (board::kGlUpSpans > 0)
        span_ring(slot, j);
    std::fill(b.px, b.px + w, 0u);
    std::fill(b.px + (size_t)(h - 1) * b.stride, b.px + (size_t)(h - 1) * b.stride + w, 0u);
    for (int y = 1; y < h - 1; y++)
        b.px[(size_t)y * b.stride] = b.px[(size_t)y * b.stride + w - 1] = 0u;
    if constexpr (board::kGlOwnAhead > 0) {
        stale_add(b, 0, b.h);
        b.rung = edge;
    }
}

bool SlotTable::whole(int slot, uint32_t layer) const
{
    if (slot < 1 || slot > (int)slots_.size() || slots_[slot - 1].cur < 0)
        return false;
    const Rec& b = slots_[slot - 1].b[slots_[slot - 1].cur];
    return b.whole && b.layer == layer;
}

int SlotTable::rows(int slot, uint32_t layer, uint32_t version, int* first) const
{
    if (!layer || slot < 1 || slot > (int)slots_.size() || slots_[slot - 1].band < 0)
        return -1;
    const Rec& b = slots_[slot - 1].b[slots_[slot - 1].band];
    if (first)
        *first = b.first;
    return b.layer == layer && b.version == version && !b.whole ? b.rows : -1;
}

void SlotTable::carry(int slot, uint32_t layer, uint32_t version, bool whole, int first, int rows)
{
    if (!bound(slot))
        return;
    Slot& sl = slots_[slot - 1];
    Rec& b = sl.b[0];
    if (sl.n != 1 || sl.writing >= 0 || sl.pin >= 0 || b.layer != layer)
        return;
    b.version = version;
    b.whole = whole;
    b.first = whole ? 0 : first;
    b.rows = whole ? b.h : rows;
    b.ink = b.h;
    sl.cur = whole ? 0 : -1;
    sl.band = whole ? -1 : 0;
}

void SlotTable::ground_of(int slot, uint32_t src, int& gx, uint32_t& gnd) const
{
    gx = 0;
    gnd = 0;
    if (!bound(slot))
        return;
    const Slot& sl = slots_[slot - 1];
    int j = src & kGpuBandSrc ? sl.band : src & kGpuHeldSrc ? sl.pin : sl.cur;
    if (j < 0 || sl.b[j].gx <= 0)
        return;
    gx = sl.b[j].gx;
    gnd = sl.b[j].gnd;
}

bool SlotTable::resolve(GlFrameCmd& c)
{
    if (c.count > kGlMaxDraws)
        return false;
    for (uint32_t d = 0; d < c.count; d++)
        for (int k = 0; k < gl_srcs(c.draws[d].op); k++) {
            uint32_t src = c.draws[d].src[k];
            int sl = (int)(src & ~(kGpuBandSrc | kGpuHeldSrc));
            if (sl < 1 || sl > (int)slots_.size())
                return false;
            int j = src & kGpuBandSrc   ? slots_[sl - 1].band
                    : src & kGpuHeldSrc ? slots_[sl - 1].pin
                                        : slots_[sl - 1].cur;
            if (j < 0)
                return false;
            used_[d][k] = &slots_[sl - 1].b[j];
        }
    auto shift = [](GlRect& r, const Rec* u) {
        r.x0 += u->ox;
        r.x1 += u->ox;
        r.y0 += u->oy;
        r.y1 += u->oy;
    };
    for (uint32_t d = 0; d < c.count; d++) {
        GlDraw& g = c.draws[d];
        int n = gl_srcs(g.op);
        for (int k = 0; k < n; k++) {
            g.src[k] = used_[d][k]->id;
            if (used_[d][k]->ox || used_[d][k]->oy)
                shift(g.sub[k], used_[d][k]);
        }
        const GlRect& t = g.sub[1];
        if (n == 1 && t.x0 < t.x1 && t.y0 < t.y1 && (used_[d][0]->ox || used_[d][0]->oy))
            shift(g.sub[1], used_[d][0]);
    }
    return true;
}

void SlotTable::commit(uint32_t seq, GlFrameCmd& c)
{
    commits_++;
    tally_ = CopyTally{};
    if constexpr (board::kGlUpSpans > 0)
        span_emit(c, seq);
    int due = std::exchange(dues_, 0), nears = std::exchange(nears_, 0);
    int once = std::exchange(once_, 0), share = std::exchange(once_rows_, 0);
    Slot* opened = bound(once) && !(slots_[once - 1].kind & kSlotOpen) ? &slots_[once - 1] : nullptr;
    bool pane = opened && once_pane_, stale = std::exchange(once_stale_, false);
    int least = stale ? std::exchange(once_least_, 0) : 0;
    if (opened)
        kind_set(*opened, kSlotOpen, true);
    struct Part {
        const Rec* b;
        int y0, y1;
        GlRect at;
    };
    Part parts[kGpuParts + 1];
    int np = 0;
    Rec* own = nullptr;
    int y0 = 0, y1 = 0, whole = 0;
    bool room = c.count < kGlMaxDraws && !(c.flags & kGlCmdSlotRead);
    for (uint32_t d = 0; d < c.count; d++) {
        c.draws[d].dirty = 0;
        for (int k = 0; k < gl_srcs(c.draws[d].op); k++) {
            Rec* u = used_[d][k];
            u->last = seq;
            if (!u->dirty)
                continue;
            if constexpr (board::kGlOwnAhead > 0) {
                bool prefix = (u->kind & (kSlotAhead | kSlotOpen)) && u->by_row && u->prefix;
                if (prefix) {
                    if (u == own || u->ahead >= u->rows)
                        continue;
                    if (int end = copy_end(*u); !own && room && u->cols > 0 &&
                                                (end - u->ahead <= board::kGlOwnAhead ||
                                                 (u->ahead > 0 && !(u->kind & kSlotPart)))) {
                        own = u;
                        y0 = u->ahead;
                        y1 = end;
                        u->ahead = u->rows;
                        copy_say("land", seq, *u, y0, y1);
                        continue;
                    }
                    u->ahead = u->h;
                }
                if (u->part_at == seq)
                    continue;
                if ((u->kind & (kSlotRest | kSlotPart)) && u->by_row && room && np < kGpuParts &&
                    c.count + (uint32_t)np + (u->kind & kSlotPart ? 2 : 1) < kGlMaxDraws &&
                    (u->stacked ||
                     (u->h >= kGpuCopyRows && ((u->kind & kSlotPart) || u->stale1 - u->stale0 < u->h)))) {
                    int r0 = INT32_MAX, r1 = 0;
                    for (uint32_t i = d; i < c.count; i++)
                        for (int j = 0; j < gl_srcs(c.draws[i].op); j++)
                            if (used_[i][j] == u) {
                                r0 = std::min(r0, (int)c.draws[i].sub[j].y0);
                                r1 = std::max(r1, (int)c.draws[i].sub[j].y1);
                            }
                    auto meets = [&](const Rect& r) {
                        for (uint32_t i = d; i < c.count; i++)
                            for (int j = 0; j < gl_srcs(c.draws[i].op); j++)
                                if (used_[i][j] == u && tap_meets(c.draws[i], j, u->ox, u->oy, r))
                                    return true;
                        return false;
                    };
                    for (auto [a, e] : part_used(*u, stale_part(*u, r0, r1), meets)) {
                        if (e > a) {
                            parts[np++] = {u, a, e, stale_rect(*u, a, e)};
                            copy_say("part", seq, *u, a, e);
                        }
                        stale_cut(*u, a, e);
                    }
                    u->part_at = seq;
                    u->dirty = u->stale0 < u->stale1;
                    u->prefix = u->prefix && !u->dirty;
                    continue;
                }
            }
            c.draws[d].dirty |= 1u << k;
        }
    }
    for (uint32_t d = 0; d < c.count; d++)
        for (int k = 0; k < gl_srcs(c.draws[d].op); k++) {
            Rec* u = used_[d][k];
            if constexpr (board::kGlOwnAhead > 0) {
                bool copied = u->dirty && (c.draws[d].dirty >> k & 1);
                if (copied && u != own && (u->stacked || u->h >= kGpuCopyRows)) {
                    copy_say("whole", seq, *u, 0, u->h, true);
                    whole += u->h;
                }
                if (u == own || (copied && !u->stacked && u->h >= kGpuCopyRows))
                    hand_from_ = seq;
                if (copied)
                    stale_none(*u);
            }
            u->dirty = u->dirty && u->part_at == seq;
        }
    if constexpr (board::kGlOwnAhead > 0) {
        auto emit = [&](const Rec& r, int a, int b, int w) {
            GlDraw& o = c.draws[c.count++];
            o = GlDraw{};
            o.op = GlOp::Own;
            o.src[0] = r.id;
            o.sub[0] = GlRect{r.ox, r.oy + a, r.ox + std::min(w, r.w), r.oy + std::min(b, r.h)};
        };
        constexpr int kFixed = (int)(board::kGlOpenCopyNs / std::max<int64_t>(board::kGlOpenRowNs, 1));
        constexpr int64_t kPaneSpareNs = 1400000, kPaneRowNs = 5000, kLateNs = 2500000;
        const uint32_t draws = c.count;
        const int64_t free = spare_ - (pane ? 0 : kLateNs);
        open_rows_ = (int)std::clamp<int64_t>(free / std::max<int64_t>(board::kGlOpenRowNs, 1), 0, open_rows_);
        int left = open_rows_;
        if (own) {
            emit(*own, y0, y1, own->cols);
            if (own->cols >= own->w)
                stale_cut(*own, y0, own->ahead);
        }
        for (int i = 0; i < np; i++) {
            emit(*parts[i].b, parts[i].y0, parts[i].y1, own_cols(*parts[i].b));
            c.draws[c.count - 1].sub[0] = parts[i].at;
            left -= own_rows(*parts[i].b, parts[i].y1 - parts[i].y0) + kFixed;
        }
        int word = kDueRows;
        bool turn = share > 0 && word_step_;
        for (int i = 0; i < due && !turn && !own && room && std::min(left - kFixed, word) > 0 && c.count < kGlMaxDraws;
             i++) {
            if (cur(due_[i]) < 0)
                continue;
            Rec& b = slots_[due_[i] - 1].b[cur(due_[i])];
            if (!b.stacked || !b.whole || !b.dirty || b.last == seq ||
                std::find(owed_.begin(), owed_.end(), b.id) != owed_.end())
                continue;
            int fit = std::max<int>(1, (int)(std::min(left - kFixed, word) * kRowPs / (own_cols(b) * kTexelPs)));
            int a = b.stale0, e = std::min(b.stale1, a + fit);
            if (a < e) {
                copy_say("ahead", seq, b, a, e);
                emit(b, a, e, own_cols(b));
                word -= own_rows(b, e - a);
                left -= own_rows(b, e - a) + kFixed;
                b.last = seq;
                stale_cut(b, a, e);
            }
            b.dirty = b.stale0 < b.stale1;
        }
        word_step_ = np > 0 || word < kDueRows;
        const bool rect = !rects_.empty() &&
                          rect_commit(seq, c, draws, open_rows_ - left + whole + (own ? y1 - y0 + kFixed : 0),
                                      share > 0 || opened || !room);
        auto make = [&](size_t at) {
            uint32_t id = owed_[at];
            owed_.erase(owed_.begin() + (std::ptrdiff_t)at);
            owed_rest_++;
            hand_from_ = seq;
            GlDraw& o = c.draws[c.count++];
            o = GlDraw{};
            o.op = GlOp::Quad;
            o.src[0] = id;
            o.sub[0] = GlRect{0, 0, 1, 1};
            o.dirty = 1;
            Rec r = own_made(id, seq);
            copy_say("owed", seq, r, 0, r.h);
        };
        const Rec* page = opened && !pane && opened->cur >= 0 ? &opened->b[opened->cur] : nullptr;
        const size_t first_at = page && page->whole && page->dirty && page->last != seq
                                    ? (size_t)(std::find(owed_.begin(), owed_.end(), page->id) - owed_.begin())
                                    : owed_.size();
        const bool owes = first_at < owed_.size();
        bool alone = true;
        for (uint32_t d = 0; owes && d < draws; d++)
            for (int k = 0; k < gl_srcs(c.draws[d].op); k++)
                alone = alone && (c.draws[d].src[k] == page->id ||
                                  std::find(owed_.begin(), owed_.end(), c.draws[d].src[k]) == owed_.end());
        const bool fits = owes && alone && screen_ && spare_ < INT64_MAX && room && !own && np == 0 && whole == 0 &&
                          !rect && word == kDueRows && c.count < kGlMaxDraws &&
                          spare_ >= (int64_t)page->w * page->h * kTexelPs / 1000 + kOwedNs;
        if (fits)
            make(first_at);
        if (share > 0)
            left = word_step_ ? 0 : std::max(left, share + kFixed);
        constexpr int64_t kSliceNs = 3000000;
        bool tight = opened && !stale && share == 0 && tight_ < kTightFrames &&
                     (spare_ < kSliceNs || whole > 0 || word_step_);
        tight_ = owes && !fits ? std::min(tight_ + 1, kTightFrames) : tight ? tight_ + 1 : 0;
        if (tight && log_info_on() && log_frames_on())
            log_info("funeos: gl own wait seq %u key %d, room %.1f ms, whole %d, word %d\n", seq, once, spare_ / 1e6,
                     whole, (int)word_step_);
        bool more = !own && room && !rect && !tight && !fits && alone, open = false, by_hand = false;
        bool hand = screen_ && (quiet_ || quiet_late_) && hand_.ns >= kHandNs &&
                    (int32_t)(hand_.seq - hand_from_) >= 0 && np == 0 && word == kDueRows && !opened && share == 0;
        const bool opens = std::any_of(slots_.begin(), slots_.end(),
                                       [](const Slot& o) { return o.on && (o.kind & kSlotOpen); });
        const size_t near = opens ? 0 : (size_t)nears, turn_n = near + slots_.size();
        for (size_t s = 0; more && s < (screen_ ? 4 : 3) * turn_n; s++) {
            if (s == (quiet_ ? 2 : 3) * turn_n && hand && left < board::kGlOwnAhead + kFixed) {
                left = board::kGlOwnAhead + kFixed;
                by_hand = true;
            }
            const size_t at = s % turn_n;
            Slot& sl = slots_[at < near ? near_[at] - 1u : at - near];
            bool first = s < turn_n, wholes = !first && s < 2 * turn_n, late = s >= 3 * turn_n;
            if (!sl.on || !(sl.kind & (kSlotAhead | kSlotOpen)) || first != ((sl.kind & kSlotFirst) != 0) ||
                late != ((sl.kind & kSlotLate) != 0) ||
                (open && !(sl.kind & kSlotOpen)) || ((pane || first) && opened && &sl != opened) ||
                (left <= kFixed && !least) || (wholes && !(sl.kind & kSlotOpen)))
                continue;
            int both = (sl.kind & kSlotOpen) && sl.n == 2 && sl.cur < 0 && sl.band < 0 && sl.pend < 0 ? 0 : -1;
            for (int j : {sl.band, sl.pend, sl.cur, both}) {
                Rec* b = j >= 0 && more && c.count < kGlMaxDraws ? &sl.b[j] : nullptr;
                if (!b || !b->by_row || b->last == seq || b->id == c.target || (wholes && !b->whole) ||
                    (pane && &sl == opened && j == sl.cur && sl.band >= 0) ||
                    ((j == sl.cur || j == both || !b->prefix) && !b->dirty) ||
                    std::find(owed_.begin(), owed_.end(), b->id) != owed_.end())
                    continue;
                bool range = stale && &sl == opened, band = !b->prefix || range;
                int run = b->done0 < b->done1 ? b->done0 : b->stale1;
                int a = band ? b->stale0 : b->ahead;
                int most = band ? std::min(stale_end(*b), run) : copy_end(*b);
                if (a >= most || (band ? !pane : b->cols <= 0) ||
                    (first && !b->whole && most - a < board::kGlOwnAhead))
                    continue;
                int fit = band || late ? (int)((left * board::kGlOpenRowNs - kPaneSpareNs) / kPaneRowNs)
                                       : left - kFixed;
                fit = range ? std::max(fit, std::exchange(least, 0)) : fit;
                if (fit <= 0)
                    continue;
                int e = std::min(most, a + std::min(fit, (range ? 2 : 1) * board::kGlOwnAhead));
                int end = !band && e == most ? b->rows : e;
                if (!band || (b->prefix && a <= b->ahead))
                    b->ahead = std::max(end, band ? b->ahead : 0);
                const GlRect at = stale_rect(*b, a, e);
                copy_say(late ? "late" : "ahead", seq, *b, a, e);
                if (band || b->cols >= b->w)
                    stale_cut(*b, a, end);
                if (j != both)
                    b->last = seq;
                if (band ? b->stale0 >= b->stale1
                         : (sl.kind & (kSlotOpen | kSlotFirst | kSlotLate)) && b->whole && b->ahead >= b->rows)
                    b->dirty = false;
                if (log_info_on() && log_frames_on())
                    log_info("funeos: gl own slice seq %u key %d rows %d %d by %s, own room %d rows, in hand %.1f ms of "
                             "seq %u\n",
                             seq, b->slot, a, e, by_hand ? "time in hand" : "own time", open_rows_, hand_.ns / 1e6,
                             hand_.seq);
                hand = false;
                hand_from_ = seq;
                emit(*b, a, e, band ? b->w : b->cols);
                if (band)
                    c.draws[c.count - 1].sub[0] = at;
                open = (sl.kind & kSlotOpen) != 0;
                left -= e - a + kFixed;
                more = (first || open) && left > kFixed;
            }
        }
        if (int at = hand && more && quiet_ && !whole ? owed_near(seq) : -1; at >= 0)
            make((size_t)at);
    }
    if (opened)
        kind_set(*opened, kSlotOpen, false);
    for (uint32_t d = 0; d < c.count && !owed_.empty(); d++)
        for (int k = 0; k < gl_srcs(c.draws[d].op); k++)
            if (auto at = std::find(owed_.begin(), owed_.end(), c.draws[d].src[k]); at != owed_.end()) {
                owed_.erase(at);
                owed_forced_++;
                log_info("funeos: gl own copy forced id %u seq %u\n", c.draws[d].src[k], seq);
            }
}

bool SlotTable::rest_ok(const Slot& sl, int j, bool packed)
{
    const Rec& b = sl.b[j];
    return sl.on && (sl.kind & kSlotRest) && b.dirty && b.whole && (packed || !b.packed) && j != sl.writing &&
           j != sl.band && b.h >= kGpuCopyRows;
}

template <class Slots> auto SlotTable::rest_pick(Slots& slots, int pass) const -> decltype(&slots.front().b[0])
{
    for (auto& sl : slots)
        for (int j = 0; j < sl.n && &sl - &slots.front() != slim_ - 1; j++)
            if ((pass != 0 || j == sl.pend) && (pass != 2 || (sl.kind & kSlotAhead)) && rest_ok(sl, j))
                return &sl.b[j];
    return nullptr;
}

int SlotTable::copy_at(int slot, uint32_t layer, uint32_t version) const
{
    if (!layer || !bound(slot))
        return -1;
    const Slot& sl = slots_[(size_t)slot - 1];
    for (int j = 0; j < sl.n; j++)
        if (rest_ok(sl, j, true) && sl.b[j].layer == layer && sl.b[j].version == version)
            return j;
    return -1;
}

bool SlotTable::edge_owed(const GlFrameCmd& c, uint32_t since, int& slot, uint32_t& layer, uint32_t& version) const
{
    const Rec* cut[kGpuParts] = {};
    int cuts = 0, rows = 0;
    for (uint32_t d = 0; d < c.count && d < kGlMaxDraws; d++)
        for (int k = 0; k < gl_srcs(c.draws[d].op); k++) {
            uint32_t src = c.draws[d].src[k];
            int sl = (int)src;
            if ((src & (kGpuBandSrc | kGpuHeldSrc)) || !bound(sl))
                continue;
            const Slot& s = slots_[(size_t)sl - 1];
            if (s.cur < 0 || !rest_ok(s, s.cur, true) || !s.b[s.cur].layer ||
                (int32_t)(s.b[s.cur].wrote_at - since) < 0)
                continue;
            if constexpr (board::kGlOwnAhead > 0) {
                const Rec& b = s.b[s.cur];
                if (std::find(cut, cut + cuts, &b) != cut + cuts)
                    continue;
                int r0 = INT32_MAX, r1 = 0;
                for (uint32_t i = 0; i < c.count && i < kGlMaxDraws; i++)
                    for (int j = 0; j < gl_srcs(c.draws[i].op); j++)
                        if (c.draws[i].src[j] == src) {
                            r0 = std::min(r0, (int)c.draws[i].sub[j].y0 + b.oy);
                            r1 = std::max(r1, (int)c.draws[i].sub[j].y1 + b.oy);
                        }
                int all = 0;
                auto meets = [&](const Rect& r) {
                    for (uint32_t i = 0; i < c.count && i < kGlMaxDraws; i++)
                        for (int j = 0; j < gl_srcs(c.draws[i].op); j++)
                            if (c.draws[i].src[j] == src && tap_meets(c.draws[i], j, 0, 0, r))
                                return true;
                    return false;
                };
                for (auto [y0, y1] : part_used(b, stale_part(b, r0, r1), meets))
                    all += part_rows(b, y0, y1);
                if (b.by_row && cuts < kGpuParts && rows + all <= board::kGlOwnAhead) {
                    rows += all;
                    cut[cuts++] = &b;
                    continue;
                }
            }
            slot = sl;
            layer = s.b[s.cur].layer;
            version = s.b[s.cur].version;
            return true;
        }
    return false;
}

int SlotTable::owed_near(uint32_t seq) const
{
    auto drawn = [&](uint32_t id) {
        for (const Slot& sl : slots_)
            for (int j = 0; sl.on && j < sl.n; j++)
                if (sl.b[j].id == id && sl.b[j].last == seq)
                    return true;
        return false;
    };
    const int64_t room = spare_ < INT64_MAX ? spare_ - kOwedNs : 0;
    auto fits = [&](uint32_t id) {
        return std::any_of(light_.begin(), light_.end(),
                           [&](const GpuLight& l) { return l.id == id && l.px * kTexelPs / 1000 <= room; });
    };
    for (size_t i = 0; owed_go_ && i < owed_.size(); i++)
        if (uint32_t id = owed_[i]; fits(id) && own_ready(id) && !drawn(id))
            return (int)i;
    return -1;
}

SlotTable::Rec SlotTable::own_made(uint32_t id, uint32_t seq)
{
    Rec r;
    r.id = id;
    for (Slot& sl : slots_)
        for (int j = 0; sl.on && j < sl.n; j++)
            if (sl.b[j].id == id) {
                sl.b[j].last = seq;
                stale_none(sl.b[j]);
                if (sl.b[j].whole) {
                    sl.b[j].dirty = false;
                    sl.b[j].ahead = sl.b[j].rows;
                }
                r = sl.b[j];
            }
    stale_keep(r);
    rect_drop(id);
    return r;
}

int SlotTable::owed_pick() const
{
    if (!owed_go_ || owed_.empty())
        return -1;
    uint32_t top = *std::max_element(owed_.begin(), owed_.end());
    std::vector<uint8_t> at((size_t)top + 1, 0);
    for (const Slot& sl : slots_)
        for (int j = 0; sl.on && j < sl.n; j++)
            if (sl.b[j].id <= top)
                at[sl.b[j].id] = j == sl.writing || j == sl.band ? 2 : 1;
    for (int want : {1, 0})
        for (size_t i = 0; i < owed_.size(); i++)
            if (at[owed_[i]] == want)
                return (int)i;
    return -1;
}

bool SlotTable::rest_band(const Slot& sl)
{
    constexpr uint8_t kBoth = kSlotRest | kSlotPart;
    if (!sl.on || (sl.kind & kBoth) != kBoth || sl.band < 0 || sl.band == sl.writing)
        return false;
    const Rec& b = sl.b[sl.band];
    return b.dirty && b.by_row && b.stale0 < b.stale1;
}

bool SlotTable::rest_owed() const
{
    return !drops_.empty() || rest_pick(slots_, 0) != nullptr || owed_pick() >= 0 || rest_pick(slots_, 1) != nullptr ||
           std::any_of(slots_.begin(), slots_.end(), rest_band) || !rects_.empty();
}

bool SlotTable::own_ready(uint32_t id) const
{
    if (std::find(owed_.begin(), owed_.end(), id) == owed_.end())
        return false;
    for (const Slot& sl : slots_)
        for (int j = 0; sl.on && j < sl.n; j++)
            if (sl.b[j].id == id && (j == sl.writing || j == sl.band))
                return false;
    return true;
}

void SlotTable::own_more(const std::vector<uint32_t>& ids)
{
    for (uint32_t id : ids)
        if (std::find(owed_.begin(), owed_.end(), id) == owed_.end())
            owed_.push_back(id);
}

void SlotTable::own_drop(std::vector<uint32_t> ids)
{
    drops_ = std::move(ids);
    owed_.erase(std::remove_if(owed_.begin(), owed_.end(),
                               [&](uint32_t id) {
                                   return std::find(drops_.begin(), drops_.end(), id) != drops_.end();
                               }),
                owed_.end());
}

void SlotTable::drop_send(uint32_t seq, GlFrameCmd& c)
{
    c.count = 0;
    while (!drops_.empty() && c.count < kGlMaxDraws) {
        uint32_t id = drops_.back();
        drops_.pop_back();
        GlDraw& o = c.draws[c.count++];
        o = GlDraw{};
        o.op = GlOp::Own;
        o.mode = kGlOwnDrop;
        o.src[0] = id;
        o.sub[0] = GlRect{0, 0, 1, 1};
        for (Slot& sl : slots_)
            for (int j = 0; sl.on && !(sl.kind & kSlotRects) && j < sl.n; j++)
                if (Rec& b = sl.b[j]; b.id == id && b.whole && j != sl.writing && j != sl.band) {
                    b.dirty = false;
                    b.ahead = b.rows;
                    stale_none(b);
                }
    }
    hand_from_ = seq;
    log_info("funeos: gl own drop seq %u: %u layers, %zu left\n", seq, c.count, drops_.size());
}

bool SlotTable::rest_copy(uint32_t seq, GlFrameCmd& c, int slot, uint32_t layer, uint32_t version, bool slim,
                          const Rect* rows)
{
    if (!slot && !only_ && !drops_.empty()) {
        drop_send(seq, c);
        return true;
    }
    GlDraw& d = c.draws[0];
    c.count = 1;
    int hj = slot > 0 ? copy_at(slot, layer, version) : -1;
    if (hj >= 0 && rows) {
        const Slot& sl = slots_[(size_t)slot - 1];
        hj = read_at(sl);
        if (hj < 0 || !rest_ok(sl, hj, true) || sl.b[hj].layer != layer || sl.b[hj].version != version)
            return false;
    }
    if (slot > 0 && hj < 0)
        return false;
    Rec* pick = hj >= 0 ? &slots_[(size_t)slot - 1].b[hj] : nullptr;
    int at = -1;
    if (only_) {
        if (pick || !own_ready(only_))
            return false;
        at = (int)(std::find(owed_.begin(), owed_.end(), only_) - owed_.begin());
    } else if (!pick) {
        int owe = owed_pick();
        pick = rest_pick(slots_, 0);
        pick = pick ? pick : rest_pick(slots_, 2);
        if (!pick && (owe < 0 || owed_skips_ < kOwedEvery - 1))
            pick = rest_pick(slots_, 1);
        at = pick ? -1 : owe;
        owed_skips_ = at >= 0 ? 0 : owed_skips_ + (pick && owe >= 0);
        for (Slot& sl : slots_)
            if (!pick && at < 0 && bands_ && rest_band(sl))
                pick = &sl.b[sl.band];
    }
    uint32_t id = at >= 0 ? owed_[(size_t)at] : 0;
    if (!pick && !id && !rects_.empty()) {
        c.count = 0;
        if (!rect_take(seq, c, board::kGlOwnAhead, true, false))
            return false;
        rect_waits_ = 0;
        if (auto own = std::find(owed_.begin(), owed_.end(), d.src[0]); own != owed_.end()) {
            owed_.erase(own);
            owed_rest_++;
        }
        return true;
    }
    if (!pick && !id)
        return false;
    if (slim && pick && std::find(owed_.begin(), owed_.end(), pick->id) != owed_.end())
        return false;
    rows = pick && pick->by_row && !pick->stacked &&
                   std::find(owed_.begin(), owed_.end(), pick->id) == owed_.end()
               ? rows
               : nullptr;
    const auto [r0, r1] = rows ? stale_pass(*pick, *rows) : std::pair<int, int>{};
    if (rows && r0 >= r1)
        return false;
    hand_from_ = seq;
    id = pick ? pick->id : id;
    bool part = pick && (pick->kind & kSlotPart) && pick->by_row && pick->stale0 < pick->stale1;
    if (auto at = std::find(owed_.begin(), owed_.end(), id); at != owed_.end()) {
        owed_.erase(at);
        owed_rest_++;
        part = false;
    }
    d = GlDraw{};
    d.op = GlOp::Quad;
    d.src[0] = id;
    d.sub[0] = GlRect{0, 0, 1, 1};
    d.dirty = 1;
    if (!pick) {
        Rec r = own_made(id, seq);
        copy_say("owed", seq, r, 0, r.h);
        return true;
    }
    if (rows) {
        d.op = GlOp::Own;
        d.sub[0] = stale_rect(*pick, r0, r1);
        d.dirty = 0;
        pick->last = seq;
        copy_say("asked", seq, *pick, r0, r1);
        stale_cut(*pick, r0, r1);
        pick->dirty = pick->stale0 < pick->stale1;
        pick->ahead = pick->dirty ? pick->ahead : pick->rows;
        return true;
    }
    if (slim && pick->by_row && pick->stale0 >= pick->stale1)
        stale_add(*pick, 0, pick->h);
    if (slim && (pick->packed || pick->by_row)) {
        int a = pick->packed ? 0 : pick->stale0,
            e = pick->packed ? pick->h : std::min(pick->stale1, a + std::max(board::kGlOwnAhead / 2, 1));
        d.op = GlOp::Own;
        d.sub[0] = pick->packed ? GlRect{pick->ox, pick->oy + a, pick->ox + pick->w, pick->oy + e}
                                : stale_rect(*pick, a, e);
        d.dirty = 0;
        pick->last = seq;
        copy_say("slice", seq, *pick, a, e);
        if (pick->packed)
            stale_none(*pick);
        else
            stale_cut(*pick, a, e);
        pick->dirty = pick->stale0 < pick->stale1;
        pick->ahead = pick->dirty ? pick->ahead : pick->rows;
        return true;
    }
    bool hole = part && hj >= 0 && pick->done0 < pick->done1;
    int y0 = part ? pick->stale0 : 0, y1 = hole ? pick->done0 : part ? pick->stale1 : pick->h;
    if (part) {
        d.op = GlOp::Own;
        d.sub[0] = stale_rect(*pick, y0, y1);
        d.dirty = 0;
    }
    if (hole) {
        copy_say("hold", seq, *pick, y0, y1);
        y0 = pick->done1;
        y1 = pick->stale1;
        c.draws[c.count] = d;
        c.draws[c.count++].sub[0] = stale_rect(*pick, y0, y1);
    }
    pick->dirty = false;
    pick->last = seq;
    pick->ahead = pick->rows;
    stale_none(*pick);
    if (pick->packed || pick->stacked)
        for (Slot& sl : slots_)
            for (int j = 0; sl.on && j < sl.n; j++) {
                Rec& b = sl.b[j];
                if (&b != pick && b.id == pick->id && b.dirty && b.whole && j != sl.writing && j != sl.band) {
                    b.dirty = false;
                    b.last = seq;
                    b.ahead = b.rows;
                    stale_none(b);
                }
            }
    copy_say(hj >= 0 ? "hold" : "rest", seq, *pick, y0, y1);
    return true;
}

void SlotTable::copy_say(const char* how, uint32_t seq, const Rec& b, int y0, int y1, bool drawn)
{
    constexpr int kCopyLines = 512;
    int& lines = drawn ? whole_lines_ : copy_lines_;
    tally_.passes += !tally_.n || tally_.last != b.id;
    tally_.n++;
    tally_.last = b.id;
    GlRect r = stale_rect(b, y0, y1);
    tally_.px += (int64_t)(drawn || y1 - y0 >= b.h ? b.w : r.x1 - r.x0) * std::max(y1 - y0, 0);
    if (!log_info_on() || lines >= kCopyLines)
        return;
    log_info("funeos: gl own copy seq %u key %d layer %u ver %u id %u rows %d %d how %s\n", seq, b.slot, b.layer,
             b.version, b.id, y0, y1, how);
    if (++lines == kCopyLines)
        log_info("funeos: gl own copy: %d %slines logged, no more\n", kCopyLines, drawn ? "whole " : "");
}

void SlotTable::redirty(const uint32_t* ids, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        if (ids[i] < stale_.size())
            stale_[ids[i]] = kStaleAll;
        for (Slot& sl : slots_)
            for (int j = 0; j < sl.n; j++)
                if (sl.b[j].id == ids[i] && !(sl.kind & kSlotRects)) {
                    sl.b[j].dirty = true;
                    stale_add(sl.b[j], 0, sl.b[j].h);
                    sl.b[j].ahead = 0;
                }
    }
}

#ifndef FD_ALSA
bool SlotTable::buf(uint32_t id, uint32_t& layer, uint32_t& version) const
{
    for (const Slot& sl : slots_)
        for (const Rec& b : sl.b)
            if (b.id == id) {
                layer = b.layer;
                version = b.version;
                return b.whole;
            }
    return false;
}
#endif

}
