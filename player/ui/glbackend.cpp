#include "glbackend.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <utility>
#include <unistd.h>
#if defined(__ARM_NEON)
#include <arm_neon.h>
#endif

#include "../core/crash.h"
#include "../core/log.h"
#include "../core/prof.h"
#include "../lib/util.h"
#include "palette.h"
#include "tokens.h"

namespace fd {

static_assert((board::kMvGroundMax + 1) / 2 + 1 <= kPortraitW,
              "a half of the mv ground fits a buffer of the screen class");

namespace {

constexpr board::GlRoute gl_route(board::GlKey k) { return board::kGlRoutes[(int)k]; }
static_assert(std::size(board::kGlRoutes) == (size_t)board::GlKey::Stale + 1, "a GL route for every GL key");

constexpr int kCopyLeast = 64;
constexpr int64_t kPassStillTicks = 4, kHeldTicks = 7;
constexpr int64_t kGpuBeginBytes = ((kGpuBeginMs * 1000000 + kFrameNs - 1) / kFrameNs + 1) * kGpuUpTick;

constexpr const char* kWarmByName[] = {"HomeRest", "RestPage", "RestSwitch", "Jump", "Press",      "NpUnder", "NpAhead",
                                       "QpPages",  "Fan",      "BootLogo",   "Lock", "PageArrive", "PageDrag",
                                       "OvPage",   "StyleRest", "StyleMove", "Read", "JumpAhead", "Nav", "Lift",
                                       "HomeSubs", "MovePrep",  "WordRest",  "MoveWords", "AlbumArt", "Pull",
                                       "PanPress", "KbAhead",   "Picker",    "OvRows",    "NpLyr",    "NpStatus",
                                       "UnderParts", "Power",    "SaverText", "Pane",      "PageLeave", "SaverNp"};
static_assert(std::size(kWarmByName) == (size_t)WarmBy::SaverNp + 1, "a log name for every warm set tag");
constexpr const char* kRestGates[] = {"none", "run", "press", "down", "wait", "none, the drag set through the press",
                                      "finger"};
constexpr const char* kDrawNames[] = {"pinned", "whole", "stand", "stale", "hold"};
constexpr int kSaidGpuRun = 60;

constexpr GpuFail flat_fail_of(GpuWhy fw)
{
    return fw == GpuWhy::FlatCap ? kFailFlatCap : fw == GpuWhy::SelfSample ? kFailSelf : kFailFlat;
}

void class_census(int cls, const std::vector<int>& of, const std::vector<int>& owner, int bufs)
{
    static int high[kGpuClassesAll] = {};
    if (!log_info_on() || cls < 0 || cls >= kGpuClassesAll)
        return;
    int n = 0;
    for (size_t i = 0; i < of.size() && i < owner.size(); i++)
        n += of[i] == cls && owner[i] != 0 && owner[i] != -2;
    if (n <= high[cls])
        return;
    high[cls] = n;
    log_info("funeos: gl class %d high %d of %d\n", cls, n, bufs);
}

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

Rect band_left(Rect left, Rect band)
{
    if (left.empty() || band.y0 > left.y0 || band.x0 > left.x0 || band.x1 < left.x1)
        return left;
    return band.y1 >= left.y1 ? Rect{} : Rect{left.x0, band.y1, left.x1, left.y1};
}

struct StallClock {
    uint64_t first = 0;
    int64_t start = -1;
};

StallClock& stall_clock()
{
    static StallClock c;
    return c;
}

constexpr bool warm_order_once()
{
    for (int o = 0; o < kWarmOwners; o++) {
        int n = 0;
        for (Warm w : kWarmOrder)
            n += (int)w == o;
        if (n != 1)
            return false;
    }
    return true;
}
static_assert(std::size(kWarmOrder) == (size_t)kWarmOwners && warm_order_once(),
              "the warm order names every owner once");

}

void GpuBandList::add(Rect b)
{
    if (b.empty())
        return;
    for (int i = 0; i < n; i++)
        if (b.x0 <= r[i].x1 && r[i].x0 <= b.x1 && b.y0 <= r[i].y1 && r[i].y0 <= b.y1) {
            Rect u = b.unite(r[i]);
            r[i] = r[--n];
            add(u);
            return;
        }
    if (n < kGpuBands) {
        r[n++] = b;
        return;
    }
    int near = 0;
    int64_t gap = -1;
    for (int i = 0; i < n; i++) {
        int64_t g = std::max({0, r[i].x0 - b.x1, b.x0 - r[i].x1}) + std::max({0, r[i].y0 - b.y1, b.y0 - r[i].y1});
        if (gap < 0 || g < gap) {
            gap = g;
            near = i;
        }
    }
    Rect u = b.unite(r[near]);
    r[near] = r[--n];
    add(u);
}

void GpuBandList::join_rows()
{
    for (int i = 0; i < n; i++)
        for (int j = i + 1; j < n; j++)
            if (r[i].y0 < r[j].y1 && r[j].y0 < r[i].y1) {
                r[i] = r[i].unite(r[j]);
                r[j] = r[--n];
                i = -1;
                break;
            }
}

namespace {

struct SpanRows {
    int n = 0, y0[2 * kGpuBands] = {}, rows[2 * kGpuBands] = {}, x0[2 * kGpuBands] = {}, x1[2 * kGpuBands] = {};
    bool done = false;
    Rect paid;
    int top = 0;
    Rect dirty(int w) const
    {
        int end = top;
        for (int i = 0; i < n; i++)
            end = std::max(end, y0[i] + rows[i]);
        return n ? Rect{0, y0[0], w, end} : Rect{0, top, w, top};
    }
    bool whole(int w, int h) const
    {
        return n == 1 && !y0[0] && rows[0] >= h && !x0[0] && (!x1[0] || x1[0] >= w);
    }
    int strips(int w, Rect* out) const
    {
        for (int i = 0; i < n; i++)
            out[i] = Rect{x1[i] ? x0[i] : 0, y0[i], x1[i] ? x1[i] : w, y0[i] + rows[i]};
        return n;
    }
};

SpanRows span_rows(const GpuWrite& w, int tex_w, int tex_h, GpuSlotSize slot, int64_t budget, int64_t row, bool cols)
{
    Rect clip{0, 0, cols ? tex_w : slot.w, tex_h}, need[2 * kGpuBands];
    int k = 0;
    auto add = [&](Rect r) {
        if (Rect c = r.intersect(clip); !c.empty())
            need[k++] = c;
    };
    for (int j = 0; j < w.n; j++) {
        for (int i = 0; i < w.bands[j]; i++)
            add(w.band[j][i]);
        if (!w.bands[j])
            add(w.owed[j]);
    }
    SpanRows s;
    if (cols) {
        for (bool merged = true; merged;) {
            merged = false;
            for (int i = 0; i < k && !merged; i++)
                for (int j = i + 1; j < k && !merged; j++)
                    if (need[i].x0 <= need[j].x1 && need[j].x0 <= need[i].x1 && need[i].y0 <= need[j].y1 &&
                        need[j].y0 <= need[i].y1) {
                        need[i] = need[i].unite(need[j]);
                        need[j] = need[--k];
                        merged = true;
                    }
        }
        std::sort(need, need + k,
                  [](const Rect& a, const Rect& b) { return a.y0 != b.y0 ? a.y0 < b.y0 : a.x0 < b.x0; });
        s.top = k ? need[0].y0 : 0;
        int unpaid = -1;
        for (int i = 0; i < k && unpaid < 0; i++) {
            int64_t cost = (int64_t)(need[i].x1 - need[i].x0) * w.n * (int64_t)sizeof(uint32_t);
            int take = w.fold ? gl_fold_fit(need[i].y0, need[i].y1 - need[i].y0, w.fold, budget / cost)
                              : (int)std::min<int64_t>(need[i].y1 - need[i].y0, budget / cost);
            if (take > 0) {
                s.x0[s.n] = need[i].x0;
                s.x1[s.n] = need[i].x1;
                s.y0[s.n] = need[i].y0;
                s.rows[s.n++] = take;
            }
            budget -= (w.fold ? gl_fold_touched(need[i].y0, need[i].y0 + take, w.fold) : take) * cost;
            if (take < need[i].y1 - need[i].y0)
                unpaid = i + 1 < k ? std::min(need[i].y0 + take, need[i + 1].y0) : need[i].y0 + take;
        }
        s.done = unpaid < 0;
        s.paid = {0, s.top, slot.w, s.done ? slot.h : unpaid};
        return s;
    }
    std::sort(need, need + k, [](const Rect& a, const Rect& b) { return a.y0 < b.y0; });
    s.top = k ? need[0].y0 : 0;
    int64_t left = budget / row;
    int end = s.top, unpaid = -1;
    for (int i = 0; i < k && unpaid < 0; i++) {
        int y0 = std::max(need[i].y0, end), y1 = need[i].y1;
        if (y1 <= y0)
            continue;
        int take = w.fold ? gl_fold_fit(y0, y1 - y0, w.fold, left) : (int)std::min<int64_t>(y1 - y0, left);
        if (take > 0 && s.n > 0 && s.y0[s.n - 1] + s.rows[s.n - 1] == y0) {
            s.rows[s.n - 1] += take;
        } else if (take > 0) {
            s.y0[s.n] = y0;
            s.rows[s.n++] = take;
        }
        left -= w.fold ? gl_fold_touched(y0, y0 + take, w.fold) : take;
        end = y0 + take;
        if (take < y1 - y0)
            unpaid = end;
    }
    s.done = unpaid < 0;
    s.paid = {0, s.top, slot.w, s.done ? slot.h : unpaid};
    return s;
}

MipView painted_view(Layer& l, Rect at)
{
    MipView v = mip_view(l.surface(), l.mask.data(), l.surface().rect(), tok::key_layer);
    v.ox = at.x0;
    v.oy = at.y0;
    v.r = v.src = Rect{at.x0, at.y0, at.x0 + v.r.x1, at.y0 + v.r.y1};
    return v;
}

Rect span_place(Rect at, Rect slot, Rect r)
{
    return r.empty() ? Rect{} : Rect{r.x0 - at.x0, r.y0 - at.y0, r.x1 - at.x0 + 2, r.y1 - at.y0 + 2}.intersect(slot);
}

int span_bands(Rect at, Rect slot, Rect* out, int n)
{
    int m = 0;
    for (int i = 0; i < n; i++)
        if (Rect r = span_place(at, slot, out[i]); !r.empty())
            out[m++] = r;
    return n < 0 ? -1 : m;
}

int damage_parts(const FrameSources& src, uint16_t layer, uint32_t from, uint32_t to, Rect* parts)
{
    Rect d;
    int n = src.damage_bands(layer, from, to, parts, kGpuBands);
    if (n < 0 && src.damage(layer, from, to, d)) {
        parts[0] = d;
        n = 1;
    }
    return n;
}

constexpr int kLandKeys = 15;

const MipView* mip_level(const LayerRef& r)
{
    return r.fmt == LayerFmt::Mip && r.mip ? r.level ? &r.mip->l1 : &r.mip->l0 : nullptr;
}

const MipView* mip_part(const LayerRef& r)
{
    return r.fmt == LayerFmt::Mip && r.mip && r.level && (r.mip->l1b.v || r.mip->l1b.m) ? &r.mip->l1b : nullptr;
}

uint32_t band_ver(const LayerRef& r, int b)
{
    int i = b - r.band0;
    return i >= 0 && i < r.bands ? r.band_ver[i] : r.gen;
}

bool maskless_cover(const LayerRef& r) { return r.fmt == LayerFmt::Cover && !r.mask; }

bool opaque_bytes(const LayerRef& r) { return opaque_fmt(r.fmt) || maskless_cover(r); }

const void* layer_px(const LayerRef& r)
{
    const MipView* v = mip_level(r);
    return !v ? (const void*)r.s.px : v->v ? (const void*)v->v : (const void*)v->m;
}

MipView master_view(const LayerRef& r)
{
    return mip_view(r.s, r.mask, r.s.rect(), r.mask ? r.key : tok::key_layer);
}

bool unbound(int key, const LayerRef& r) { return !gpu_key_def(key).layer && r.bind == LayerBind::None; }

MasterSpan master_span(const FrameSources& src, uint16_t layer, const GpuLayer& l)
{
    return MasterSpan{&src, layer, Rect{l.v.r.x0 + l.ox, l.v.r.y0 + l.oy, l.v.r.x1 + l.ox, l.v.r.y1 + l.oy},
                      Rect{0, 0, l.t.w, l.t.h}};
}

}

bool GpuSpan::span(const void* ctx, uint32_t, uint32_t v0, uint32_t v1, Rect& out)
{
    const GpuSpan& t = *static_cast<const GpuSpan*>(ctx);
    Rect r;
    if (!t.log || !t.log->span(v0, v1, r))
        return false;
    out = span_place(t.at, t.slot, r);
    return true;
}

int GpuSpan::bands(const void* ctx, uint32_t, uint32_t v0, uint32_t v1, Rect* out, int cap)
{
    const GpuSpan& t = *static_cast<const GpuSpan*>(ctx);
    return span_bands(t.at, t.slot, out, t.log ? t.log->bands(v0, v1, out, cap, t.cols) : -1);
}

bool MasterSpan::span(const void* ctx, uint32_t, uint32_t v0, uint32_t v1, Rect& out)
{
    const MasterSpan& t = *static_cast<const MasterSpan*>(ctx);
    Rect r;
    if (!t.src->damage(t.layer, v0, v1, r))
        return false;
    out = span_place(t.at, t.slot, r);
    return true;
}

int MasterSpan::bands(const void* ctx, uint32_t, uint32_t v0, uint32_t v1, Rect* out, int cap)
{
    const MasterSpan& t = *static_cast<const MasterSpan*>(ctx);
    return span_bands(t.at, t.slot, out, t.src->damage_bands(t.layer, v0, v1, out, cap));
}

bool MasterSpan::base(const void* ctx, uint32_t, Rect& out, uint32_t& version)
{
    const MasterSpan& t = *static_cast<const MasterSpan*>(ctx);
    Rect r;
    if (!t.src->damage_base(t.layer, r, version))
        return false;
    out = span_place(t.at, t.slot, r);
    return !out.empty();
}

void GlBackend::attach(Presenter& p, GlTwins& t, const std::vector<GpuSlotSize>& classes, GpuClassMask evict,
                       bool probe)
{
    detach();
    p_ = &p;
    set_twins(t);
    classes_ = classes;
    evict_ = evict;
    up_probe_ = probe;
    recs_.assign((size_t)kGpuKeys + 1, KeyRec{});
    for (PaintRec& r : paint_)
        paint_wipe(r);
    paint_.assign((size_t)kGpuKeys + 1, PaintRec{});
    master_.assign((size_t)kGpuKeys + 1, MasterRec{});
    groups_.clear();
    groups_.resize((size_t)kGpuKeys + 1);
    scratch_.assign((size_t)kGpuClassesAll, Layer(0, 0));
    cur_.clear();
    posted_.clear();
    posted_seq_ = 0;
    for (std::vector<uint16_t>& w : warm_)
        w.clear();
    id_layers_.assign((size_t)(kGpuKeys - kGpuLastKey), 0);
    sets_.clear();
    pins_.clear();
    if constexpr (kGlPartLayer)
        part_bind(flat_);
    open();
}

GlBackend::~GlBackend() { detach(); }

void GlBackend::detach()
{
    for (int k = 1; open_ && k < (int)recs_.size(); k++)
        if (table_.bound(k))
            evict(k);
    if (open_ && p_)
        p_->gpu_detach();
    open_ = false;
    table_.clear();
    pool_.clear();
    pool_cls_.clear();
    owner_.clear();
    packs_.clear();
}

bool GlBackend::resident(int key) const
{
    GpuKeyDef d = gpu_key_def(key);
    if (key == kGpuProbeKey)
        return up_probe_ && d.cls >= 0 && d.cls < (int)classes_.size() &&
               classes_[(size_t)d.cls].bufs >= gpu_class_need(d.cls) + kGpuProbeBufs;
    return d.cls >= 0 && d.resident && !(evict_ & gpu_class_bit(d.cls));
}

bool GlBackend::open()
{
    if (open_)
        return true;
    if (!p_ || recs_.empty())
        return false;
    std::vector<int> cls;
    std::vector<SlotBuf> bufs = p_->gpu_pool(&cls);
    if (bufs.empty())
        return false;
    pool_ = std::move(bufs);
    pool_cls_ = std::move(cls);
    owner_.assign(pool_.size(), 0);
    if constexpr (board::kGpuBookBufs > 0) {
        book_at_ = 0;
        for (size_t i = 0; i < pool_cls_.size(); i++)
            if (pool_cls_[i] == kClsScreen)
                book_at_ = i + 1;
        book_at_ -= board::kGpuBookBufs;
        for (size_t i = book_at_; !book_out_ && i < book_at_ + board::kGpuBookBufs; i++)
            owner_[i] = kHeldBack;
    }
    std::vector<int> live((size_t)kGpuKeys);
    std::vector<uint8_t> kinds((size_t)(kCopyClasses > 0 ? kGpuKeys : 0));
    for (int k = 1; k <= kGpuKeys; k++) {
        GpuKeyDef d = gpu_key_def(k);
        live[(size_t)k - 1] = std::max(1, d.bufs);
        if (!kinds.empty() && k == gl::Np)
            kinds[(size_t)k - 1] = kSlotAhead | kSlotPart | kSlotFirst;
        if (kinds.empty() || d.cls < 0 || d.cls >= (int)classes_.size() || classes_[(size_t)d.cls].group ||
            d.kind == GpuKind::Group)
            continue;
        kinds[(size_t)k - 1] =
            gpu_text(k) ? kSlotRects
                        : (uint8_t)(kSlotRest | (d.kind == GpuKind::Band && !d.piece ? kSlotAhead : 0));
    }
    table_.open(live, kinds);
    if constexpr (board::kGlOwnCopy && board::kGlUpSpans == 0) {
        constexpr int64_t kOwedLight = 1 << 20;
        std::vector<uint32_t> owed = own_ids(own_style_, false);
        std::vector<GpuLight> light;
        own_kept_ = own_style_;
        for (size_t i = 0; i < pool_.size(); i++) {
            if (int64_t px = (int64_t)pool_[i].w * pool_[i].h; px <= kOwedLight)
                light.push_back({pool_[i].id, px});
        }
        table_.own_owe(std::move(owed), std::move(light));
    }
    owed_from_ = -1;
    owed_armed_ = false;
    for (KeyRec& r : recs_)
        r = KeyRec{};
    open_ = true;
    for (int k = 1; k <= kGpuKeys; k++)
        if (resident(k))
            bind(k, 1);
    p_->gpu_attach(&table_);
    return true;
}

std::vector<uint32_t> GlBackend::own_ids(bool style, bool fresh) const
{
    std::vector<uint32_t> ids;
    for (size_t i = 0; i < pool_.size(); i++) {
        int c = pool_cls_[i];
        if (c >= 0 && c < (int)classes_.size() && (!classes_[(size_t)c].group || c == kClsNpSnap) &&
            gpu_own_class(c, style) && !(fresh && gpu_own_class(c, !style)))
            ids.push_back(pool_[i].id);
    }
    return ids;
}

void GlBackend::own_drop(bool on)
{
    std::vector<uint32_t> ids;
    for (size_t i = 0; i < pool_.size(); i++)
        if (int c = pool_cls_[i]; c >= 0 && c != kClsCopy && !gpu_own_class(c, on))
            ids.push_back(pool_[i].id);
    table_.own_drop(std::move(ids));
}

void GlBackend::own_leave(bool on)
{
    if constexpr (kOwnByStyle)
        if (std::exchange(own_kept_, on) != on && open_)
            own_drop(on);
}

bool GlBackend::own_leaving() const { return kOwnByStyle && open_ && !p_->gpu_off() && table_.drops_owed(); }

void GlBackend::own_style(bool on)
{
    if constexpr (kOwnByStyle) {
        if (own_style_ == on && own_kept_ == on)
            return;
        own_style_ = own_kept_ = on;
        if (!open_)
            return;
        own_drop(on);
        table_.own_more(own_ids(on, true));
        owed_from_ = owed_armed_ ? prof::mono_ns() : -1;
    }
}

bool GlBackend::up() { return p_ && p_->gpu_up() && open(); }

GpuSlotSize GlBackend::shape(int key) const
{
    if (gpu_key_def(key).packed)
        return GpuSlotSize{kGpuPackW, kGpuPackH, true, 1};
    int c = gpu_key_def(key).cls;
    if (c < 0 || c >= (int)classes_.size())
        return GpuSlotSize{};
    GpuSlotSize s = classes_[(size_t)c];
    if (gpu_stacked(key)) {
        s.h = gpu_stack_level(key) ? s.h - s.top : s.top;
        s.top = 0;
    }
    return s;
}

bool GlBackend::keep(int key) const
{
    return std::find(cur_.begin(), cur_.end(), key) != cur_.end() ||
           std::find(posted_.begin(), posted_.end(), key) != posted_.end();
}

void GlBackend::demand(int cls, int key)
{
    if (cls != kClsScreen || !log_info_on())
        return;
    uint32_t done = p_->gpu_done_seq();
    std::vector<uint16_t> ids;
    union_keys(ids);
    auto fixed = [&](int k) {
        bool warmed = std::find(ids.begin(), ids.end(), k) != ids.end();
        for (const std::vector<uint16_t>& w : warm_)
            warmed = warmed || std::find(w.begin(), w.end(), k) != w.end();
        return k == key || keep(k) || pinned(k) || table_.sampled(k, done) || resident(k) || warmed;
    };
    int n = 0;
    for (size_t i = 0; i < pool_.size(); i++) {
        if (pool_cls_[i] != cls || owner_[i] == 0)
            continue;
        bool kept = owner_[i] > 0 && fixed(owner_[i]);
        for (const PackRec& pk : packs_)
            for (uint16_t k : pk.key)
                kept = kept || (pk.buf == (int)i && k && fixed(k));
        n += kept;
    }
    demand_high_ = std::max(demand_high_, n);
    log_info("funeos: gl class %d demand %d high %d of %d\n", cls, n, demand_high_,
             class_bufs(cls));
}

void GlBackend::named_high(const char* label)
{
    if (!log_info_on())
        return;
    auto bufs = [&](bool before) {
        auto in = [&](int k) {
            auto has = [&](const std::vector<uint16_t>& v) { return std::find(v.begin(), v.end(), k) != v.end(); };
            return has(cur_) || (before && (has(posted_) || has(pins_)));
        };
        int n = 0;
        for (int k = 1; k <= kGpuKeys; k++)
            n += gpu_key_def(k).cls == kClsScreen && !gpu_key_def(k).packed && in(k) ? table_.bufs(k) : 0;
        for (const PackRec& pk : packs_)
            n += pool_cls_[(size_t)pk.buf] == kClsScreen &&
                 std::any_of(std::begin(pk.key), std::end(pk.key), [&](uint16_t k) { return k && in(k); });
        return n;
    };
    int own = bufs(false), all = bufs(true);
    if (own <= named_ && all <= named_all_)
        return;
    named_ = std::max(named_, own);
    named_all_ = std::max(named_all_, all);
    log_info("funeos: gl class %d named %d of %d, %d with the frame before, in %s\n", kClsScreen, own,
             class_bufs(kClsScreen), all, label);
}

void GlBackend::say_sent(const char* label)
{
    constexpr int64_t kSayBytes = 256 * 1024;
    int64_t all = 0;
    std::string keys;
    for (const auto& [key, bytes] : sent_keys_) {
        all += bytes;
        if (uint16_t layer = layer_of(key); layer >= kNpLyr0 && layer < kPlainLayer &&
                                            std::find(cur_.begin(), cur_.end(), key) == cur_.end())
            lyr_early_ += bytes;
        if (keys.size() < 200)
            keys += ", key " + std::to_string(key) + " layer " + std::to_string(layer_of(key)) + " " +
                    std::to_string(bytes);
    }
    sent_keys_.clear();
    if (all >= kSayBytes)
        log_info("funeos: gl before post %s: %lld B%s\n", label, (long long)all, keys.c_str());
}

void GlBackend::say_short(int key)
{
    if (!std::exchange(recs_[(size_t)key].said, true))
        fprintf(stderr, "funeos: gl pool class %d is short for key %d\n", gpu_key_def(key).cls, key);
}

bool GlBackend::bind(int key, int tiers, bool quiet)
{
    if (!open_ || key < 1 || key >= (int)recs_.size())
        return false;
    KeyRec& r = recs_[(size_t)key];
    r.used = frame_;
    if (table_.bound(key))
        return true;
    if (gpu_key_def(key).packed)
        return bind_packed(key, tiers);
    if (gpu_stacked(key))
        return bind_stacked(key, tiers, quiet);
    int cls = gpu_key_def(key).cls, need = table_.bufs(key);
    if (!make_room(cls, need, tiers, key)) {
        if (!quiet)
            say_short(key);
        return false;
    }
    SlotBuf got[2];
    int n = 0;
    for (size_t i = 0; i < pool_.size() && n < need; i++)
        if (pool_cls_[i] == cls && owner_[i] == 0) {
            owner_[i] = key;
            r.buf[n] = (int)i;
            got[n++] = pool_[i];
        }
    r.n = n;
    table_.assign(key, got, n);
    demand(cls, key);
    if constexpr (board::kGlLoss == board::GlLoss::End)
        class_census(cls, pool_cls_, owner_, class_bufs(cls));
    return true;
}

int GlBackend::pack_of(int key) const
{
    for (int p = 0; key > 0 && p < (int)packs_.size(); p++)
        for (uint16_t k : packs_[(size_t)p].key)
            if (k == key)
                return p;
    return -1;
}

bool GlBackend::bind_packed(int key, int tiers)
{
    KeyRec& r = recs_[(size_t)key];
    uint32_t done = p_->gpu_done_seq();
    auto free_q = [&](int p) {
        if (pool_cls_[(size_t)packs_[(size_t)p].buf] != gpu_key_def(key).cls)
            return -1;
        for (int q = 0; q < kGpuPacks; q++)
            if (!packs_[(size_t)p].key[q])
                return q;
        return -1;
    };
    auto busy = [&](int p) { return table_.id_busy(pool_[(size_t)packs_[(size_t)p].buf].id, done); };
    int p = place_ ? pack_of(pack_hint_) : -1;
    if (p >= 0 && free_q(p) < 0)
        p = -1;
    for (int pass = place_ ? 0 : 1; pass < 2 && p < 0; pass++)
        for (int i = 0; i < (int)packs_.size() && p < 0; i++)
            if (free_q(i) >= 0 && (pass || !busy(i)))
                p = i;
    bool claimed = p < 0;
    if (p < 0) {
        int i = claim(gpu_key_def(key).cls, tiers, key);
        if (i < 0 || pool_[(size_t)i].w < 2 * kGpuPackW || pool_[(size_t)i].h < 2 * kGpuPackH)
            return false;
        owner_[(size_t)i] = -1;
        packs_.push_back(PackRec{i, {}});
        p = (int)packs_.size() - 1;
        if constexpr (board::kGlLoss == board::GlLoss::End)
            class_census(gpu_key_def(key).cls, pool_cls_, owner_, class_bufs(gpu_key_def(key).cls));
    }
    int q = free_q(p);
    PackRec& pk = packs_[(size_t)p];
    pk.key[q] = (uint16_t)key;
    if (claimed)
        demand(gpu_key_def(key).cls, key);
    SlotBuf v = pool_[(size_t)pk.buf];
    v.ox = q % 2 * kGpuPackW;
    v.oy = q / 2 * kGpuPackH;
    v.px += v.ox + (size_t)v.oy * (size_t)v.stride;
    v.w = kGpuPackW;
    v.h = kGpuPackH;
    v.packed = true;
    r.n = 1;
    r.buf[0] = pk.buf;
    table_.assign(key, &v, 1);
    return true;
}

bool GlBackend::bind_stacked(int key, int tiers, bool quiet)
{
    int cls = gpu_key_def(key).cls, lv = gpu_stack_level(key), p = pack_of(lv ? key - 1 : key + 1);
    const GpuSlotSize& c = classes_[(size_t)cls];
    bool claimed = p < 0;
    if (claimed) {
        int i = claim(cls, tiers, key);
        if (i < 0) {
            if (!quiet)
                say_short(key);
            return false;
        }
        owner_[(size_t)i] = -1;
        packs_.push_back(PackRec{i, {}});
        p = (int)packs_.size() - 1;
        if constexpr (board::kGlLoss == board::GlLoss::End)
            class_census(cls, pool_cls_, owner_, class_bufs(cls));
    }
    PackRec& pk = packs_[(size_t)p];
    pk.key[lv] = (uint16_t)key;
    if (claimed)
        demand(cls, key);
    SlotBuf v = pool_[(size_t)pk.buf];
    v.stacked = true;
    v.oy = lv ? c.top : 0;
    v.px += (size_t)v.oy * (size_t)v.stride;
    v.h = lv ? c.h - c.top : c.top;
    KeyRec& r = recs_[(size_t)key];
    r.n = 1;
    r.buf[0] = pk.buf;
    table_.assign(key, &v, 1);
    return true;
}

bool GlBackend::make_room(int cls, int need, int tiers, int key, bool dry)
{
    int have = 0;
    for (size_t i = 0; i < pool_.size() && have < need; i++)
        have += pool_cls_[i] == cls && owner_[i] == 0;
    std::vector<int> victims;
    std::vector<bool> firsts;
    std::vector<uint16_t> ids;
    union_keys(ids);
    uint32_t done = p_->gpu_done_seq();
    auto warm = [&](int k) {
        for (const std::vector<uint16_t>& w : warm_)
            if (std::find(w.begin(), w.end(), k) != w.end())
                return true;
        return std::find(ids.begin(), ids.end(), k) != ids.end();
    };
    auto free_key = [&](int k, int tier) {
        return k != key && table_.bound(k) && gpu_key_def(k).cls == cls && !resident(k) && !keep(k) && !pinned(k) &&
               (dry || !table_.sampled(k, done)) && std::find(victims.begin(), victims.end(), k) == victims.end() &&
               !(tier == 2 && warm(k)) && !(warm_bind_ && recs_[(size_t)k].used == frame_);
    };
    auto left = [&](int k) {
        const KeyRec& r = recs_[(size_t)k];
        return r.left && (!r.seen || (int32_t)(r.left - r.seen) > 0);
    };
    for (int tier = 2; tier <= tiers && have < need; tier++)
        while (have < need) {
            int best = 0, best_pack = -1;
            uint32_t best_at = 0;
            bool best_left = false;
            auto first = [&](bool l, uint32_t at) {
                return !(best || best_pack >= 0) || (l != best_left ? l : (int32_t)(at - best_at) < 0);
            };
            for (int k = 1; k < (int)recs_.size(); k++) {
                if (gpu_key_def(k).packed || gpu_stacked(k) || !free_key(k, tier))
                    continue;
                bool l = left(k);
                uint32_t at = l ? recs_[(size_t)k].left : recs_[(size_t)k].used;
                if (first(l, at)) {
                    best = k;
                    best_at = at;
                    best_left = l;
                }
            }
            for (int p = 0; p < (int)packs_.size(); p++) {
                const PackRec& pk = packs_[(size_t)p];
                bool all = pool_cls_[(size_t)pk.buf] == cls, l = true;
                uint32_t used = 0, at = 0;
                for (uint16_t k : pk.key)
                    if (k) {
                        all = all && free_key(k, tier);
                        l = l && left(k);
                        used = std::max(used, recs_[(size_t)k].used);
                        at = std::max(at, recs_[(size_t)k].left);
                    }
                if (all && first(l, l ? at : used)) {
                    best = 0;
                    best_pack = p;
                    best_at = l ? at : used;
                    best_left = l;
                }
            }
            if (best_pack >= 0) {
                for (uint16_t k : packs_[(size_t)best_pack].key)
                    if (k) {
                        victims.push_back(k);
                        firsts.push_back(best_left);
                    }
                have++;
                continue;
            }
            if (!best)
                break;
            victims.push_back(best);
            firsts.push_back(best_left);
            have += recs_[(size_t)best].n;
        }
    if (have < need || dry)
        return have >= need;
    for (size_t i = 0; i < victims.size(); i++) {
        if (firsts[i] && log_info_on())
            log_info("funeos: gl evict key %d, left warm, for key %d\n", victims[i], key);
        evict(victims[i], key);
    }
    return true;
}

GlBackend::Busy GlBackend::busy_bind(int key)
{
    if (resident(key))
        return Busy::Pool;
    int cls = gpu_key_def(key).cls;
    std::vector<uint16_t> posted = posted_, pins = pins_;
    auto in_cls = [&](uint16_t k) { return gpu_key_def(k).cls == cls; };
    posted_.erase(std::remove_if(posted_.begin(), posted_.end(), in_cls), posted_.end());
    pins_.erase(std::remove_if(pins_.begin(), pins_.end(), in_cls), pins_.end());
    bool room = make_room(cls, table_.bufs(key), 3, key, true);
    if (!room || !p_->ready()) {
        posted_.swap(posted);
        pins_.swap(pins);
        return room ? Busy::Wait : Busy::Pool;
    }
    return bind(key, 3, true) ? Busy::Bound : Busy::Wait;
}

int GlBackend::claim(int cls, int tiers, int key)
{
    if (!make_room(cls, 1, tiers, key))
        return -1;
    for (size_t i = 0; i < pool_.size(); i++)
        if (pool_cls_[i] == cls && owner_[i] == 0)
            return (int)i;
    return -1;
}

void GlBackend::evict(int key, int by)
{
    KeyRec& r = recs_[(size_t)key];
    if (key < (int)paint_.size() && paint_[(size_t)key].secret && pack_of(key) < 0) {
        for (int j = 0; j < r.n; j++)
            if (const SlotBuf& b = pool_[(size_t)r.buf[j]]; b.px)
                explicit_bzero(b.px, (size_t)b.bytes);
        table_.spoil(key);
        if constexpr (board::kGlUpSpans > 0)
            table_.wipe(key);
    }
    if (int p = pack_of(key); p >= 0) {
        PackRec& pk = packs_[(size_t)p];
        for (uint16_t& k : pk.key)
            if (k == key)
                k = 0;
        bool empty = std::all_of(std::begin(pk.key), std::end(pk.key), [](uint16_t k) { return k == 0; });
        if (empty) {
            owner_[(size_t)pk.buf] = 0;
            packs_.erase(packs_.begin() + p);
        }
        r.n = 0;
    }
    for (int j = 0; j < r.n; j++)
        owner_[(size_t)r.buf[j]] = 0;
    r.n = 0;
    r.buf[0] = r.buf[1] = -1;
    r.serial++;
    evictions_++;
    pool_gen_++;
    table_.release(key);
    if (key < (int)ink_.size())
        std::fill(ink_[(size_t)key].begin(), ink_[(size_t)key].end(), kGlInkOwed);
    if (key < (int)groups_.size()) {
        GroupRec& g = groups_[(size_t)key];
        g.cur = -1;
        g.whole[0] = g.whole[1] = false;
    }
    if (key < (int)master_.size())
        master_[(size_t)key].known = false;
    if ((gpu_key_def(key).kind == GpuKind::Band || gpu_key_def(key).piece) && key < (int)paint_.size())
        paint_[(size_t)key] = PaintRec{};
    bool flat = key != gl::Np && key == snap_twin(gl::Np);
    if (twins_)
        twins_->evicted((uint16_t)(flat ? gl::Np : key), flat);
}

void GlBackend::shrink()
{
    uint32_t done = p_->gpu_done_seq();
    for (int k = kGpuIdKey0; k <= kGpuKeys; k++) {
        KeyRec& r = recs_[(size_t)k];
        int o = r.n == 2 ? table_.shrink(k, done) : -1;
        if (o < 0)
            continue;
        owner_[(size_t)r.buf[o]] = 0;
        r.buf[0] = r.buf[1 - o];
        r.buf[1] = -1;
        r.n = 1;
        pool_gen_++;
    }
}

void GlBackend::buffers_lost()
{
    if (!open_)
        return;
    for (int k = 1; k < (int)recs_.size(); k++)
        if (table_.bound(k))
            evict(k);
    for (const std::vector<uint16_t>& w : warm_)
        for (uint16_t k : w)
            bind(k, 2);
    std::vector<uint16_t> ids;
    union_keys(ids);
    for (uint16_t k : ids)
        bind(k, 2);
    for (int k = 1; k < (int)recs_.size(); k++)
        if (resident(k))
            bind(k, 1);
}

namespace {

int snap_split(Rect damage, const DamageList* parts, Rect box[2])
{
    auto area = [](Rect r) { return (int64_t)(r.x1 - r.x0) * (r.y1 - r.y0); };
    box[0] = damage;
    if (!parts || parts->whole || damage.empty())
        return 1;
    int n = 1;
    int64_t least = area(damage) / 2;
    for (int i = 0; i < parts->n; i++) {
        Rect two[2];
        for (int k = 0; k < parts->n; k++) {
            Rect& t = two[parts->r[k].y0 >= parts->r[i].y0];
            t = t.unite(parts->r[k]);
        }
        if (two[0].empty() || two[0].y1 > two[1].y0 || area(two[0]) + area(two[1]) >= least)
            continue;
        least = area(two[0]) + area(two[1]);
        std::copy(two, two + 2, box);
        n = 2;
    }
    return n;
}

}

bool GlBackend::snapshot(const Frame& f, const FrameSources& src, int key, uint32_t layer, uint32_t version,
                         Rect damage, bool ring, const DamageList* parts)
{
    key = snap_twin(key);
    snap_ = SnapWhy{};
    snap_.step = 1;
    if constexpr (board::kGlUpSpans > 0)
        if (!shape(key).group)
            return false;
    if (!up() || !bind(key, 2))
        return false;
    flats_lost();
    if (!flats_.empty()) {
        snap_.step = 2;
        return false;
    }
    uint32_t done = p_->gpu_done_seq();
    int at = damage.empty() ? -1 : table_.cur(key), j = at >= 0 && !table_.buf_sampled(key, at, done) ? at : -1;
    for (int k = 0; k < table_.bufs(key) && j < 0; k++)
        if (!table_.buf_sampled(key, k, done))
            j = k;
    if (j != at) {
        damage = {};
        ring = true;
    }
    snap_.rows = damage.empty() ? kScreen : damage;
    snap_.done = done;
    snap_.last = table_.buf_last(key, std::max(j, 0));
    snap_.step = 2;
    if (j < 0)
        return false;
    GpuSlotSize slot = shape(key);
    Rect box[2];
    snap_.boxes = snap_split(damage, parts, box);
    if (snap_.boxes > 1 && !p_->gpu_flats_fit(snap_.boxes)) {
        snap_.boxes = 1;
        box[0] = damage;
    }
    uint32_t seq = 0;
    for (int b = 0; b < snap_.boxes; b++) {
        GlStale stale;
        pool_fail_ = false;
        GlFrameCmd cmd;
        snap_.step = 3;
        snap_.lw = gl_lower_into(f, src, src_, cmd, slot.w, slot.h, box[b], &stale, &snap_.miss);
        for (int i = 0; i < f.n && snap_.stale_op < 0; i++)
            if (stale[(size_t)i])
                snap_.stale_op = i;
        snap_.pool = pool_fail_;
        if (snap_.lw != GlLowered::Ok || stale.any() || pool_fail_)
            return false;
        if (ring)
            table_.ring(key, j, slot.w, slot.h, key == kGpuPageSnapKey);
        snap_.step = 4;
        snap_.post = p_->gpu_flatten(cmd, key, j, seq);
        if (snap_.post != GpuPost::Posted)
            return false;
        pass_note(seq, "flatten", key);
        table_.flat(key, j, seq, b + 1 < snap_.boxes ? 0 : layer, version);
#ifndef FD_ALSA
        if (shot_snap_fn)
            shot_snap_fn(shot_snap_ctx, cmd, key);
#endif
    }
    snap_.step = 5;
    snap_.seq = seq;
    return true;
}

std::string GlBackend::snap_holder() const
{
    char b[128];
    std::snprintf(b, sizeof b, "step %d post %d, buffer in seq %u, done %u, last frame seq %u, in flight", snap_.step,
                  (int)snap_.post, snap_.last, snap_.done, posted_seq_);
    std::string out = b;
    bool any = false;
    for (uint32_t i = std::min(passes_at_, kPasses); i > 0; i--) {
        const Pass& q = passes_[(passes_at_ - i) % kPasses];
        if ((int32_t)(q.seq - snap_.done) <= 0)
            continue;
        std::snprintf(b, sizeof b, "%s %s%s%s key %d seq %u%s", any ? "," : "", q.kind, *q.name ? " " : "", q.name,
                      q.key, q.seq, q.seq == snap_.last ? " holds" : "");
        out += b;
        any = true;
    }
    return any ? out : out + " none";
}

bool GlBackend::snap_held(int key, uint32_t layer, uint32_t version)
{
    if (open_)
        flats_lost();
    return held(key, layer, version);
}

bool GlBackend::snap_carry(int key, uint32_t layer, uint32_t version)
{
    if (!open_ || pinned(key))
        return false;
    table_.carry(key, layer, version, true, 0, 0);
    return held(key, layer, version);
}

void GlBackend::snap_drop(int key)
{
    for (int j = 0; j < table_.bufs(key); j++)
        table_.drop(key, j);
}

void GlBackend::snap_gone()
{
    GpuWhy fw = p_->gpu_why();
    GpuFail why = flat_fail_of(fw);
    paths_.failed[why]++;
    static bool said = false;
    if (fw != GpuWhy::Down && !std::exchange(said, true))
        fprintf(stderr, "funeos: gl page snap not made: %s\n", kGpuFailName[why]);
}

bool GlBackend::sampled(int key) const
{
    if (!p_ || table_.bufs(key) <= 0)
        return false;
    uint32_t done = p_->gpu_done_seq();
    for (int k = 0; k < table_.bufs(key); k++)
        if (!table_.buf_sampled(key, k, done))
            return false;
    return true;
}

void GlBackend::touch(const FrameSources& src, uint16_t layer, const PaintedExt& e)
{
    int key = painted_key(layer);
    if (!open_ || !key || key >= (int)paint_.size() || e.r.empty())
        return;
    int w = e.r.x1 - e.r.x0, h = e.r.y1 - e.r.y0;
    PaintRec& r = paint_[(size_t)key];
    GpuKind kind = gpu_key_def(key).kind;
    if (kind == GpuKind::Scratch) {
        Layer& sc = scratch_[(size_t)gpu_key_def(key).cls];
        if (sc.buf.w != w || sc.buf.h != h)
            sc = Layer(w, h);
    } else if (kind == GpuKind::Painted && !r.known && r.dw() == 0) {
        int64_t budget = 0, left = 0;
        r.e = e;
        paint_twin(key, r, src, budget, left);
    }
}

void GlBackend::touch_vacant(const FrameSources& src, uint16_t layer, const PaintedExt& e)
{
    int w = e.r.x1 - e.r.x0 + 2, h = e.r.y1 - e.r.y0 + 2;
    bool vacant = false;
    for (int k = kGpuIdKey0; k <= kGpuKeys && open_ && !painted_key(layer) && !vacant; k++) {
        GpuKeyDef d = gpu_key_def(k);
        GpuSlotSize s = shape(k);
        vacant = d.kind == GpuKind::Painted && !d.piece && d.bufs == 2 && !s.fold && s.w >= w && s.h >= h &&
                 !id_layers_[(size_t)(k - kGpuIdKey0)] && !table_.bound(k);
    }
    vacant = vacant && id_make(layer, GpuKind::Painted, w, h, 2, false, false, false);
    if (vacant)
        touch(src, layer, e);
    log_info("funeos: gl layer %u %s at rest, key %d\n", (unsigned)layer, vacant ? "made" : "not made",
             painted_key(layer));
}

void GlBackend::pin(const uint16_t* keys, int n)
{
    if (pins_.size() == (size_t)n && std::equal(pins_.begin(), pins_.end(), keys))
        return;
    bool moved = pins_.size() == (size_t)n && std::is_permutation(pins_.begin(), pins_.end(), keys);
    pins_.assign(keys, keys + n);
    if (moved || !up())
        return;
    for (uint16_t k : pins_)
        if (!bind(k, 3))
            paths_.warmmiss++;
}

void GlBackend::warm(Warm owner, const uint16_t* keys, int n)
{
    std::vector<uint16_t>& w = warm_[(int)owner];
    bool same = w.size() == (size_t)n && std::equal(w.begin(), w.end(), keys);
    w.assign(keys, keys + n);
    if (!same)
        warm_spans();
    if (!up())
        return;
    for (uint16_t k : w)
        if (!bind(k, 2))
            paths_.warmmiss++;
}

void GlBackend::warm_first(Warm owner, int key)
{
    const std::vector<uint16_t>& was = warm_[(int)owner];
    if (std::find(was.begin(), was.end(), key) != was.end())
        return;
    std::vector<uint16_t> keys{(uint16_t)key};
    keys.insert(keys.end(), was.begin(), was.end());
    warm(owner, keys.data(), (int)keys.size());
}

void GlBackend::span_ahead(const uint16_t* keys, int n, int64_t cap)
{
    if constexpr (board::kGlUpSpans > 0)
        table_.ahead(keys, n, cap);
}

bool GlBackend::span_post()
{
    if constexpr (board::kGlUpSpans > 0) {
        uint32_t seq = 0;
        if (!up() || p_->gpu_spans_only(seq) != GpuPost::Posted || !seq)
            return false;
        pass_note(seq, "spans", 0);
        if (log_frames_on()) {
            const glproto::Spans& t = table_.tail();
            int64_t bytes = 0;
            uint32_t ids[board::kGlUpSpans > 0 ? board::kGlUpSpans : 1];
            int keys = 0;
            for (uint32_t i = 0; i < t.n; i++) {
                const glproto::Span& s = t.s[i];
                bytes += (int64_t)(s.y1 - s.y0) * (s.x1 - s.x0) * (int64_t)sizeof(uint32_t);
                if (std::find(ids, ids + keys, s.id) == ids + keys)
                    ids[keys++] = s.id;
            }
            log_info("funeos: gl spans only seq %u: %lld bytes, %d keys\n", seq, (long long)bytes, keys);
        }
        return true;
    }
    return false;
}

void GlBackend::span_keys(const uint16_t* keys, int n, bool input)
{
    if constexpr (board::kGlUpSpans > 0) {
        span_ahead(keys, n, kGpuUpTick);
        if (up() && table_.ahead_owed() && !input &&
            (!posted_seq_ || (int32_t)(p_->gpu_done_seq() - posted_seq_) >= 0) && p_->gpu_flats_idle())
            span_post();
    }
}

int GlBackend::painted_key(uint16_t layer) const
{
    if (int k = gpu_painted_key(layer))
        return k;
    int k = id_key(layer);
    GpuKind kind = gpu_key_def(k).kind;
    return k && (kind == GpuKind::Painted || kind == GpuKind::Scratch || kind == GpuKind::Band) ? k : 0;
}

int GlBackend::master_key(uint16_t layer) const
{
    if (int k = gpu_master_key(layer))
        return k;
    int k = id_key(layer);
    return k && gpu_key_def(k).kind == GpuKind::Master ? k : 0;
}

int GlBackend::id_key(uint16_t layer) const
{
    for (size_t i = 0; layer && i < id_layers_.size(); i++)
        if (id_layers_[i] == layer)
            return kGpuIdKey0 + (int)i;
    return 0;
}

uint16_t GlBackend::layer_of(int key) const
{
    size_t i = (size_t)(key - kGpuIdKey0);
    return key >= kGpuIdKey0 && i < id_layers_.size() ? id_layers_[i] : gpu_key_def(key).layer;
}

int GlBackend::set_key(uint16_t layer) const
{
    if (int k = gpu_painted_key(layer))
        return k;
    if (int k = gpu_master_key(layer))
        return k;
    return id_key(layer);
}

bool GlBackend::in_sets(uint16_t layer) const
{
    for (const WarmSet& w : sets_)
        if (std::find(w.ids.begin(), w.ids.end(), layer) != w.ids.end())
            return true;
    return false;
}

const GlBackend::WarmSet* GlBackend::first_set(uint16_t layer, const WarmSet* but) const
{
    for (Warm owner : kWarmOrder)
        for (const WarmSet& w : sets_)
            if (w.owner == owner && &w != but && std::find(w.ids.begin(), w.ids.end(), layer) != w.ids.end())
                return &w;
    return nullptr;
}

void GlBackend::union_keys(std::vector<uint16_t>& out) const
{
    for (Warm owner : kWarmOrder)
        for (const WarmSet& w : sets_)
            for (size_t i = 0; w.owner == owner && i < w.ids.size(); i++) {
                int keys[kGlPieces], n = piece_keys(w.ids[i], keys);
                if (!n)
                    keys[n++] = set_key(w.ids[i]);
                for (int j = 0; j < n; j++)
                    if (keys[j] && std::find(out.begin(), out.end(), keys[j]) == out.end())
                        out.push_back((uint16_t)keys[j]);
            }
}

bool GlBackend::id_maps(uint16_t layer, const FrameSources& src, PaintedExt& e, LayerRef& r, GpuKind& kind) const
{
    if (!layer)
        return false;
    if (src.extent(layer, e) && e.bind != PaintedBind::None && !e.r.empty()) {
        kind = e.bind == PaintedBind::Whole   ? GpuKind::Scratch
               : e.bind == PaintedBind::Band  ? GpuKind::Band
               : e.bind == PaintedBind::Strip ? GpuKind::Strip
                                              : GpuKind::Painted;
        return true;
    }
    if (!src.layer(layer, r) || r.bind == LayerBind::None || !layer_px(r))
        return false;
    if (mip_level(r)) {
        kind = GpuKind::Master;
        return true;
    }
    if (r.fmt != LayerFmt::Opaque && r.fmt != LayerFmt::Masked && !maskless_cover(r)) {
        if (!std::exchange(fmt_said_, true))
            fprintf(stderr, "funeos: gl layer %u asks a bind in format %d\n", (unsigned)layer, (int)r.fmt);
        return false;
    }
    kind = GpuKind::Master;
    return true;
}

int GlBackend::id_ask(uint16_t layer, const FrameSources& src, bool frame)
{
    PaintedExt e;
    LayerRef r;
    GpuKind kind{};
    if (!id_maps(layer, src, e, r, kind))
        return 0;
    int k = 0, grow = frame && dev_grow_ ? kPortraitW * 4 : 0;
    if (kind == GpuKind::Master) {
        const MipView* mv = mip_level(r);
        GlPanTex t = gl_pan_geom(mv ? *mv : master_view(r));
        k = id_make(layer, kind, t.w + grow, t.h, r.bind == LayerBind::Live ? 2 : 1, mv && layer == kLayerPanRing,
                    r.pieces, false, frame);
        if (k > 0)
            table_.part_copy(k, r.part_copy);
    } else {
        const PaintRec& was = paint_[(size_t)id_key(layer)];
        bool fresh = !was.known || was.e.version != e.version;
        k = id_make(layer, kind, e.r.x1 - e.r.x0 + 2 + grow, e.r.y1 - e.r.y0 + 2, e.bind == PaintedBind::Twin ? 2 : 0,
                    e.fmt == PaintedFmt::Cover, e.pieces, e.tight && fresh, frame);
        int keys[kGlPieces], n = e.pieces ? piece_keys(layer, keys) : 0;
        for (int i = 0; i < n; i++)
            table_.part_copy(keys[i], e.part_copy);
        if (k > 0 && !e.pieces && kind == GpuKind::Band && gpu_key_def(k).kind == GpuKind::Band)
            table_.part_copy(k, e.part_copy);
    }
    return k ? k : -1;
}

bool GlBackend::drawn_later(int key)
{
    const Frame* f = std::exchange(later_f_, nullptr);
    for (int i = 0; f && i < f->n; i++) {
        auto add = [&](const Op& o) {
            int keys[kGlPieces], n = 0;
            if (o.kind == OpKind::Quad || o.kind == OpKind::Strip)
                n = layer_keys(o.layer, keys);
            later_.insert(later_.end(), keys, keys + n);
        };
        RetainedOps ro;
        if (!later_src_->retained(f->ops[i], ro))
            add(f->ops[i]);
        for (int k = 0; k < ro.n; k++)
            add(ro.ops[k]);
    }
    return std::find(later_.begin(), later_.end(), key) != later_.end();
}

template <class Fn> GlBackend::Rows GlBackend::rows_free(Fn&& of, bool later, uint32_t done)
{
    bool any = false, busy = false;
    auto theirs = [&](int k) {
        return k >= kGpuIdKey0 && of(k) && std::find(cur_.begin(), cur_.end(), k) == cur_.end();
    };
    auto drop = [&](int k) { return theirs(k) && (later || !drawn_later(k)); };
    for (int k = kGpuIdKey0; k <= kGpuKeys; k++) {
        row_wait_ = row_wait_ || theirs(k);
        if (!drop(k))
            continue;
        any = true;
        busy = busy || (table_.bound(k) && table_.sampled(k, done));
    }
    if (!any)
        return Rows::None;
    if (!p_->ready())
        return Rows::Wait;
    size_t n = posted_.size();
    posted_.erase(std::remove_if(posted_.begin(), posted_.end(), drop), posted_.end());
    return posted_.size() < n ? Rows::Freed : busy ? Rows::Wait : Rows::None;
}

int GlBackend::id_make(uint16_t layer, GpuKind kind, int w, int h, int bufs, bool cover, bool pieces, bool tight,
                       bool frame)
{
    auto fits = [&](int k) {
        GpuSlotSize s = shape(k);
        GpuKeyDef d = gpu_key_def(k);
        bool own = d.layer ? d.layer == layer : !gpu_text_key(layer);
        own = own && (!gpu_book_row(k) || (layer >= kReadPage0 && layer < kReadPage0 + kReadPages));
        return d.kind == kind && !d.piece && own && (!bufs || d.bufs == bufs) && s.w >= w && s.h >= h &&
               (cover || !s.fold) && (!kOwnByStyle || own_style_ || !gpu_style_class(d.cls));
    };
    auto misfit = [&] {
        int near = 0, any = 0;
        int64_t gap = 0;
        for (int k = kGpuIdKey0; k <= kGpuKeys; k++) {
            GpuKeyDef d = gpu_key_def(k);
            if (d.kind != kind)
                continue;
            any = any ? any : k;
            if (d.piece || (bufs && d.bufs != bufs) || (gpu_text(k) && d.layer != layer))
                continue;
            int64_t g = std::max(0, w - shape(k).w) + (int64_t)std::max(0, h - shape(k).h);
            if (!near || g < gap) {
                near = k;
                gap = g;
            }
        }
        if (!any)
            return 0;
        misfit_ = true;
        uint16_t* said = std::find_if(std::begin(misfits_), std::end(misfits_),
                                      [&](uint16_t l) { return !l || l == layer; });
        if (said == std::end(misfits_) || *said)
            return 0;
        *said = layer;
        int row = near ? near : any;
        fprintf(stderr, "funeos: gl misfit: layer %u %dx%d over its class %dx%d (%s)\n", (unsigned)layer, w, h,
                shape(row).w, shape(row).h, !near ? "bufs" : gap ? "size" : "fold");
        return 0;
    };
    if (kind == GpuKind::Band || (kind == GpuKind::Master && pieces)) {
        bool one = false;
        for (int k = kGpuIdKey0; k <= kGpuKeys && !pieces && !one; k++)
            one = fits(k);
        if (!one) {
            int pk = piece_make(layer, kind, w, frame);
            bool wide = false;
            for (int k = kGpuIdKey0; k <= kGpuKeys && !wide; k++)
                wide = gpu_key_def(k).kind == kind && gpu_key_def(k).piece && shape(k).w >= w;
            return pk || wide ? pk : misfit();
        }
    }
    for (size_t i = 0; i < id_layers_.size(); i++)
        if (id_layers_[i] == layer && gpu_key_def(kGpuIdKey0 + (int)i).piece)
            id_layers_[i] = 0;
    uint32_t done = p_ ? p_->gpu_done_seq() : 0;
    auto spare = [&](int k) { return !keep(k) && !(table_.bound(k) && table_.sampled(k, done)); };
    gone_.erase(std::remove(gone_.begin(), gone_.end(), layer), gone_.end());
    int have = id_key(layer);
    bool kept = have && fits(have);
    if (kept && !tight)
        return have;
    if (have && !kept)
        id_layers_[(size_t)(have - kGpuIdKey0)] = 0;
    int best = 0;
    int64_t best_area = 0;
    bool best_vacant = false;
    auto pick = [&](bool take, bool later) {
        for (int k = kGpuIdKey0; k <= kGpuKeys; k++) {
            uint16_t was = id_layers_[(size_t)(k - kGpuIdKey0)];
            bool vacant = !was;
            if (k == have || !fits(k) || (!vacant && (take ? !later && drawn_later(k) : in_sets(was))) ||
                ((!vacant || table_.bound(k)) && !spare(k)))
                continue;
            int64_t area = (int64_t)shape(k).w * shape(k).h;
            bool older = best && (int32_t)(recs_[(size_t)k].used - recs_[(size_t)best].used) < 0;
            bool first = vacant != best_vacant ? vacant : older;
            if (!best || area < best_area || (area == best_area && first)) {
                best = k;
                best_area = area;
                best_vacant = vacant;
            }
        }
    };
    pick(false, false);
    if (!best && frame && !kept) {
        pick(true, false);
        if (best)
            log_info("funeos: gl rows short: layer %u takes key %d of warm layer %u\n", (unsigned)layer, best,
                     (unsigned)id_layers_[(size_t)(best - kGpuIdKey0)]);
    }
    if (kept && (!best || best_area >= (int64_t)shape(have).w * shape(have).h))
        return have;
    if (kept)
        id_layers_[(size_t)(have - kGpuIdKey0)] = 0;
    if (!best && frame) {
        auto rows = [&](int k) { return k != have && fits(k); };
        Rows r = rows_free(rows, false, done);
        if (r == Rows::None) {
            pick(true, true);
            if (best)
                log_info("funeos: gl rows short: layer %u takes key %d of layer %u, drawn later in the frame\n",
                         (unsigned)layer, best, (unsigned)id_layers_[(size_t)(best - kGpuIdKey0)]);
            else
                r = rows_free(rows, true, done);
        }
        if (r == Rows::Freed) {
            log_info("funeos: gl rows short: layer %u lets the rows of the frame before go\n", (unsigned)layer);
            return id_make(layer, kind, w, h, bufs, cover, pieces, tight, true);
        }
    }
    if (!best) {
        bool any = false;
        for (int k = kGpuIdKey0; k <= kGpuKeys && !any; k++)
            any = fits(k);
        return any ? 0 : misfit();
    }
    if (table_.bound(best))
        evict(best);
    id_layers_[(size_t)(best - kGpuIdKey0)] = layer;
    paint_wipe(paint_[(size_t)best]);
    paint_[(size_t)best] = PaintRec{};
    master_[(size_t)best] = MasterRec{};
    recs_[(size_t)best].left = recs_[(size_t)best].seen = 0;
    return best;
}

int GlBackend::piece_keys(uint16_t layer, int* keys) const
{
    constexpr GpuPieceSpan span = gpu_piece_span();
    int n = 0;
    for (size_t i = (size_t)span.from; layer && i < std::min(id_layers_.size(), (size_t)span.to) && n < kGlPieces; i++)
        if (id_layers_[i] == layer && gpu_key_def(kGpuIdKey0 + (int)i).piece)
            keys[n++] = kGpuIdKey0 + (int)i;
    return n;
}

bool GlBackend::piece_bound(uint16_t layer) const
{
    int keys[kGlPieces], n = piece_keys(layer, keys);
    return n > 0 && std::all_of(keys, keys + n, [&](int k) { return bound(k); });
}

int GlBackend::layer_keys(uint16_t layer, int* keys) const
{
    int n = open_ ? piece_keys(layer, keys) : 0;
    if (int key = n || !open_ ? 0 : set_key(layer))
        keys[n++] = key;
    return n;
}

void GlBackend::near_copies()
{
    uint16_t keys[kNpLyrs];
    int n = 0;
    for (const WarmSet& w : sets_)
        for (size_t i = 0; w.by == WarmBy::NpLyr && i < w.ids.size() && n < kNpLyrs; i++)
            if (int k = id_key(w.ids[i]))
                keys[n++] = (uint16_t)k;
    table_.own_near(keys, n);
}

Rect GlBackend::key_place(int key) const
{
    if (const GpuKeyDef& def = gpu_key_def(key); def.kind != GpuKind::Master || def.piece)
        return paint_[(size_t)key].e.r;
    const GpuLayer& l = master_[(size_t)key].l;
    return Rect{l.v.r.x0 + l.ox, l.v.r.y0 + l.oy, l.v.r.x1 + l.ox, l.v.r.y1 + l.oy};
}

Rect GlBackend::key_part(int key, Rect r) const
{
    const Rect at = key_place(key), in = at.intersect(r);
    const int dx = 1 - at.x0, dy = 1 - at.y0;
    return in.empty() ? Rect{} : Rect{in.x0 + dx, in.y0 + dy, in.x1 + dx, in.y1 + dy};
}

int GlBackend::copy_rows(uint16_t layer, Rect rows) const
{
    int most = 0;
    if constexpr (kCopyClasses > 0) {
        int keys[kGlPieces], n = layer_keys(layer, keys);
        for (int i = 0; i < n; i++)
            if (rows.empty() || !key_place(keys[i]).intersect(rows).empty())
                most = std::max(most, table_.stale_rows(keys[i]));
    } else {
        (void)layer;
        (void)rows;
    }
    return most;
}

int GlBackend::copy_in(uint16_t layer, Rect rows) const
{
    int left = 0;
    if constexpr (kCopyClasses > 0) {
        int keys[kGlPieces], n = layer_keys(layer, keys);
        for (int i = 0; i < n; i++) {
            const Rect own = key_part(keys[i], rows);
            left += own.empty() ? 0 : table_.stale_in(keys[i], own);
        }
    } else {
        (void)layer;
        (void)rows;
    }
    return left;
}

void GlBackend::copy_stale(uint16_t layer, Rect drawn, int least)
{
    if constexpr (kCopyClasses > 0) {
        int keys[kGlPieces], n = layer_keys(layer, keys), best = 0, most = 0;
        for (int i = 0; i < n; i++) {
            const PaintRec& r = paint_[(size_t)keys[i]];
            bool off = !gpu_key_def(keys[i]).piece || (r.known && r.e.r.intersect(drawn).empty());
            int left = off ? table_.stale_rows(keys[i]) : 0;
            if (left > most && (left >= kCopyLeast || table_.cur(keys[i]) >= 0)) {
                best = keys[i];
                most = left;
            }
        }
        if (best)
            table_.ahead_stale(best, least);
    } else {
        (void)layer;
        (void)drawn;
        (void)least;
    }
}

void GlBackend::copy_seen(uint16_t layer, Rect seen, int near, int least)
{
    if constexpr (kCopyClasses > 0) {
        int keys[kGlPieces], n = layer_keys(layer, keys), best = 0, most = near;
        for (int i = 0; i < n; i++) {
            const PaintRec& r = paint_[(size_t)keys[i]];
            int left = r.known && !r.e.r.intersect(seen).empty() ? table_.stale_rows(keys[i]) : 0;
            if (left > most) {
                best = keys[i];
                most = left;
            }
        }
        if (best)
            table_.ahead_stale(best, least);
    } else {
        (void)layer;
        (void)seen;
        (void)near;
        (void)least;
    }
}

int GlBackend::piece_make(uint16_t layer, GpuKind kind, int w, bool frame)
{
    uint32_t done = p_ ? p_->gpu_done_seq() : 0;
    int keys[kGlPieces], n = 0, cls = -1, need = 0, got = 0;
    int64_t area = 0;
    for (int k = kGpuIdKey0; k <= kGpuKeys; k++) {
        GpuSlotSize sh = shape(k);
        if (gpu_key_def(k).piece && gpu_key_def(k).kind == kind && sh.w >= w &&
            (cls < 0 || (int64_t)sh.w * sh.h < area)) {
            cls = gpu_key_def(k).cls;
            area = (int64_t)sh.w * sh.h;
        }
    }
    for (int k = kGpuIdKey0; k <= kGpuKeys; k++)
        need += gpu_key_def(k).piece && gpu_key_def(k).cls == cls;
    need = std::min(need, kGlPieces);
    if (cls < 0)
        return 0;
    for (size_t i = 0; i < id_layers_.size(); i++)
        if (id_layers_[i] == layer &&
            (!gpu_key_def(kGpuIdKey0 + (int)i).piece || gpu_key_def(kGpuIdKey0 + (int)i).cls != cls))
            id_layers_[i] = 0;
    n = got = piece_keys(layer, keys);
    if (n == need)
        return keys[0];
    bool take = false, later = false;
    auto spare = [&](int k) {
        uint16_t was = id_layers_[(size_t)(k - kGpuIdKey0)];
        return gpu_key_def(k).piece && gpu_key_def(k).cls == cls && was != layer &&
               !(was && (take ? !later && drawn_later(k) : in_sets(was))) &&
               !keep(k) && !(table_.bound(k) && table_.sampled(k, done));
    };
    auto count = [&] {
        got = n;
        for (int k = kGpuIdKey0; k <= kGpuKeys && got < need; k++)
            got += spare(k);
        return got >= need;
    };
    auto theirs = [&](int k) {
        return gpu_key_def(k).piece && gpu_key_def(k).cls == cls && id_layers_[(size_t)(k - kGpuIdKey0)] != layer;
    };
    auto let_go = [&] {
        Rows r = rows_free(theirs, later, done);
        while (r == Rows::Freed && !count())
            r = rows_free(theirs, later, done);
        return r;
    };
    if (!count() && frame) {
        const char* of = "a warm layer";
        size_t posted = posted_.size();
        take = true;
        if (!count() && let_go() == Rows::None) {
            of = "a layer drawn later in the frame";
            later = true;
            if (!count())
                let_go();
        } else if (posted_.size() < posted) {
            of = "the frame before";
        }
        if (got >= need)
            log_info("funeos: gl rows short: layer %u takes the pieces of %s\n", (unsigned)layer, of);
    }
    if (got < need)
        return 0;
    for (bool last : {false, later}) {
        later = last;
        for (int k = kGpuIdKey0; k <= kGpuKeys && n < need; k++) {
            if (!spare(k))
                continue;
            if (table_.bound(k))
                evict(k);
            id_layers_[(size_t)(k - kGpuIdKey0)] = layer;
            paint_wipe(paint_[(size_t)k]);
            paint_[(size_t)k] = PaintRec{};
            master_[(size_t)k] = MasterRec{};
            recs_[(size_t)k].left = recs_[(size_t)k].seen = 0;
            n++;
        }
    }
    return piece_keys(layer, keys) > 0 ? keys[0] : 0;
}

bool GlBackend::piece_ext(int key, const PaintedExt& e, Rect view, const LayerRef* bands, bool steer)
{
    int keys[kGlPieces], n = piece_keys(layer_of(key), keys), j = 0, hp = shape(key).h - 2;
    while (j < n && keys[j] != key)
        j++;
    if (j == n || hp <= 0 || e.r.empty())
        return false;
    Rect seen = view;
    if (!view.empty()) {
        seen.y0 -= seen.y0 > e.r.y0 && seen.y0 % hp != 0;
        seen.y1 += seen.y1 < e.r.y1 && seen.y1 % hp != 0;
    }
    for (int i = 0; i < n && seen.empty(); i++)
        if (!paint_[(size_t)keys[i]].view.intersect(e.r).empty())
            seen = paint_[(size_t)keys[i]].view;
    for (int i = 0; i < n; i++) {
        PaintRec& q = paint_[(size_t)keys[i]];
        if (steer || seen.empty())
            q.way = 0;
        else if (!q.view.empty() && seen.y0 != q.view.y0)
            q.way = seen.y0 > q.view.y0 ? 1 : -1;
        q.reach = e.r;
        q.view = seen;
    }
    PaintRec& r = paint_[(size_t)key];
    int at = r.view.empty() ? (e.r.y0 + e.r.y1) / 2 : r.view.y0, band = 0;
    bool found = false;
    auto gap = [&](int b) { return b * hp + hp / 2 > at ? b * hp + hp / 2 - at : at - b * hp - hp / 2; };
    for (int b = fdiv(e.r.y0, hp); b <= fdiv(e.r.y1 - 1, hp); b++)
        if (wrap(b, n) == j && (!found || gap(b) < gap(band))) {
            band = b;
            found = true;
        }
    if (!found)
        return false;
    uint32_t ver = bands ? band_ver(*bands, band) : e.gen;
    auto holds = [&](int y) { return y >= e.r.y0 && y < e.r.y1; };
    bool edge = r.known && band == r.band && ((r.edge0 && holds(band * hp - 1)) || (r.edge1 && holds((band + 1) * hp)));
    if (!r.known || band != r.band || ver != r.lgen || e.r.x0 != r.e.r.x0 || e.r.x1 != r.e.r.x1 || edge) {
        r.band = band;
        r.lgen = ver;
        r.pgen++;
        r.good = {};
        r.edge0 = r.edge1 = false;
    }
    r.good = r.e.rows_gen == e.rows_gen ? r.good : Rect{};
    r.e = e;
    if (bands)
        r.e.version = ver;
    r.e.gen = r.pgen;
    r.e.r = Rect{e.r.x0, band * hp, e.r.x1, (band + 1) * hp};
    r.known = true;
    return true;
}

int64_t GlBackend::piece_owed(int key, uint32_t version) const
{
    int keys[kGlPieces], n = piece_keys(layer_of(key), keys), j = 0, hp = shape(key).h - 2;
    while (j < n && keys[j] != key)
        j++;
    const PaintRec& r = paint_[(size_t)key];
    if (j == n || hp <= 0 || r.view.empty() || r.reach.empty())
        return 0;
    if (gpu_key_def(key).kind == GpuKind::Master)
        version = r.e.version;
    for (int b = fdiv(r.view.y0, hp); b <= fdiv(r.view.y1 - 1, hp); b++) {
        int lo = std::max(r.reach.y0, b * hp), hi = std::min(r.reach.y1, (b + 1) * hp), first = 0;
        if (wrap(b, n) != j || hi <= lo)
            continue;
        uint32_t id = gpu_painted_id(key, r.e.gen);
        bool mine = r.known && r.band == b;
        if (mine && held(key, id, version))
            return 0;
        if (mine && !r.left.empty() && r.left_ver == version && r.e.version == version &&
            (held(key, id, r.ram) || rows(key, id, r.ram) >= 0)) {
            int y = r.e.r.y0, h = r.e.r.y1 - y;
            int k0 = std::max(lo, y + (r.keep.y0 > 0 ? r.keep.y0 - 1 : 0));
            int k1 = std::min(hi, y + (r.keep.y1 > h ? h : r.keep.y1 - 1));
            int owe = hi - lo - std::max(0, k1 - k0);
            for (int i = 0; i < r.left.n; i++)
                owe += std::max(0, std::min(hi, y + r.left.r[i].y1) - std::max(lo, y + r.left.r[i].y0));
            return (int64_t)owe * (r.reach.x1 - r.reach.x0 + 2) * (int64_t)sizeof(uint32_t);
        }
        int done = mine ? rows(key, id, version, &first) : -1;
        int c0 = b * hp + (first > 0 ? first - 1 : 0), c1 = b * hp + (done > hp ? hp : done - 1);
        int got = done < 0 ? 0 : std::max(0, std::min(hi, c1) - std::max(lo, c0));
        return (int64_t)(hi - lo - got) * (r.reach.x1 - r.reach.x0 + 2) * (int64_t)sizeof(uint32_t);
    }
    return 0;
}

bool GlBackend::band_whole(int key, int b, Rect reach, int hp, uint32_t version) const
{
    const PaintRec& r = paint_[(size_t)key];
    uint32_t id = gpu_painted_id(key, r.e.gen);
    if (!r.known || r.band != b)
        return false;
    if (held(key, id, version))
        return true;
    int first = 0, done = rows(key, id, version, &first);
    int y0 = std::max(reach.y0, b * hp) - b * hp + 1, y1 = std::min(reach.y1, (b + 1) * hp) - b * hp + 1;
    return done >= 0 && first <= y0 && done >= y1;
}

bool GlBackend::pieces_whole(const int* keys, int n, uint32_t version, Rect rows, const LayerRef* bands) const
{
    Rect reach = paint_[(size_t)keys[0]].reach;
    int hp = shape(keys[0]).h - 2;
    if (!rows.empty()) {
        if (rows.y0 < reach.y0 || rows.y1 > reach.y1)
            return false;
        reach = Rect{reach.x0, rows.y0, reach.x1, rows.y1};
    }
    if (hp <= 0 || reach.empty())
        return false;
    for (int b = fdiv(reach.y0, hp); b <= fdiv(reach.y1 - 1, hp); b++)
        if (!band_whole(keys[wrap(b, n)], b, reach, hp, bands ? band_ver(*bands, b) : version))
            return false;
    return true;
}

void GlBackend::warm_layers(WarmBy by, Warm owner, const FrameSources* src, const uint16_t* ids, int n)
{
    auto at = std::find_if(sets_.begin(), sets_.end(), [&](const WarmSet& w) { return w.by == by; });
    auto stamp = [&](uint16_t id, uint32_t left) {
        int keys[kGlPieces], np = piece_keys(id, keys);
        if (!np)
            keys[np++] = set_key(id);
        bool had = false;
        for (int j = 0; j < np; j++)
            if (keys[j] > 0 && keys[j] < (int)recs_.size()) {
                recs_[(size_t)keys[j]].left = left;
                had = had || bound(keys[j]);
            }
        return had;
    };
    auto changed = [&](const std::vector<uint16_t>& was) {
        stamp_++;
        bool freed = false;
        for (uint16_t id : was)
            if (!in_sets(id))
                freed = stamp(id, stamp_) || freed;
        if (freed)
            pool_gen_++;
        for (int i = 0; i < n; i++)
            if (std::find(was.begin(), was.end(), ids[i]) == was.end())
                stamp(ids[i], 0);
    };
    if (n <= 0) {
        if (at != sets_.end()) {
            std::vector<uint16_t> was = std::move(at->ids);
            sets_.erase(at);
            changed(was);
            if (log_info_on())
                log_info("funeos: gl warm %s: none\n", kWarmByName[(int)by]);
        }
        warm_spans();
        return;
    }
    if (!src) {
        if (!std::exchange(src_said_, true))
            fprintf(stderr, "funeos: gl warm set %d has no source\n", (int)by);
        return;
    }
    if (at == sets_.end())
        at = sets_.insert(sets_.end(), WarmSet{by});
    if (at->ids.size() != (size_t)n || !std::equal(at->ids.begin(), at->ids.end(), ids)) {
        std::vector<uint16_t> was;
        was.swap(at->ids);
        at->ids.assign(ids, ids + n);
        changed(was);
        at->miss.assign((size_t)n, 0);
        at->named = prof::mono_ns();
        at->whole = false;
        if (log_info_on()) {
            char b[200];
            int k = 0;
            for (int i = 0; i < n && k < (int)sizeof b - 8; i++)
                k += std::snprintf(b + k, sizeof b - (size_t)k, "%s%u", i ? " " : "", (unsigned)ids[i]);
            log_info("funeos: gl warm %s: %s\n", kWarmByName[(int)by], b);
        }
    }
    at->owner = owner;
    at->src = src;
    if (!up())
        return;
    for (int i = 0; i < n; i++) {
        int k = gpu_painted_key(ids[i]);
        k = k ? k : gpu_master_key(ids[i]);
        k = k ? k : id_ask(ids[i], *src);
        int keys[kGlPieces], np = k > 0 ? piece_keys(ids[i], keys) : 0, ok = 0;
        for (int j = 0; j < np; j++)
            ok += bind(keys[j], 2, true);
        bool bound = np ? ok > 0 : k > 0 && bind(k, 2, k >= kGpuIdKey0);
        if (bound) {
            at->miss[(size_t)i] = 0;
            continue;
        }
        if (k != 0 && at->miss[(size_t)i] != pool_gen_ + 1 && first_set(ids[i], nullptr) == &*at)
            paths_.warmmiss++;
        at->miss[(size_t)i] = k != 0 ? pool_gen_ + 1 : 0;
    }
    warm_spans();
}

bool GlBackend::layer_waits(uint16_t layer, int key, uint32_t version, bool landing) const
{
    auto waits = [&](int k) {
        const PaintRec& r = paint_[(size_t)k];
        return r.waits_at(version, landing ? landed_ : r.wait_land);
    };
    int keys[kGlPieces], n = gpu_key_def(key).piece ? piece_keys(layer, keys) : 0;
    if (!n)
        return waits(key);
    Rect reach = paint_[(size_t)keys[0]].reach;
    int hp = shape(keys[0]).h - 2;
    if (hp <= 0 || reach.empty())
        return false;
    bool any = false;
    for (int b = fdiv(reach.y0, hp); b <= fdiv(reach.y1 - 1, hp); b++) {
        int k = keys[wrap(b, n)];
        if (band_whole(k, b, reach, hp, version))
            continue;
        if (!waits(k))
            return false;
        any = true;
    }
    return any;
}

bool GlBackend::set_owed(const WarmSet& w, bool landing) const
{
    for (size_t i = 0; i < w.ids.size(); i++) {
        if (w.miss[i] == pool_gen_ + 1)
            continue;
        int k = set_key(w.ids[i]);
        if (!k) {
            PaintedExt e;
            LayerRef r;
            GpuKind kind{};
            if (id_maps(w.ids[i], *w.src, e, r, kind))
                return true;
            continue;
        }
        if (!table_.bound(k))
            return true;
        GpuKind kind = gpu_key_def(k).kind;
        if (kind == GpuKind::Master) {
            if (master_owes(k, *w.src, true))
                return true;
            continue;
        }
        PaintedExt e;
        if ((kind != GpuKind::Painted && kind != GpuKind::Scratch && kind != GpuKind::Band) ||
            !w.src->extent(w.ids[i], e) || e.r.empty())
            continue;
        if (k >= kGpuIdKey0 && !gpu_key_def(k).piece &&
            (shape(k).w < e.r.x1 - e.r.x0 + 2 || shape(k).h < e.r.y1 - e.r.y0 + 2))
            return true;
        if (!layer_waits(w.ids[i], k, e.version, landing) &&
            (!layer_whole(w.ids[i], e.version) ||
             (e.wiped && !table_.pinned(k) && !clean(paint_[(size_t)k], e.version))))
            return true;
        if (e.pair && pair_owed(k, e.version))
            return true;
    }
    return false;
}

void GlBackend::drop_layers(const uint16_t* ids, int n)
{
    for (int i = 0; i < n; i++)
        if (id_key(ids[i]) && std::find(gone_.begin(), gone_.end(), ids[i]) == gone_.end())
            gone_.push_back(ids[i]);
    drop_gone();
}

void GlBackend::drop_gone()
{
    uint32_t done = p_ ? p_->gpu_done_seq() : 0;
    for (size_t i = 0; i < gone_.size();) {
        uint16_t layer = gone_[i];
        int k = id_key(layer);
        if (k && (in_sets(layer) || keep(k) || (table_.bound(k) && table_.sampled(k, done)))) {
            i++;
            continue;
        }
        if (k) {
            if (table_.bound(k))
                evict(k);
            id_layers_[(size_t)(k - kGpuIdKey0)] = 0;
            paint_wipe(paint_[(size_t)k]);
            paint_[(size_t)k] = PaintRec{};
            master_[(size_t)k] = MasterRec{};
        }
        gone_.erase(gone_.begin() + (std::ptrdiff_t)i);
    }
}

bool GlBackend::warm_owed() const
{
    if (!open_ || p_->gpu_off())
        return false;
    for (const WarmSet& w : sets_)
        if (set_owed(w))
            return true;
    return own_owed();
}

bool GlBackend::own_owed() const
{
    if constexpr (board::kGlUpSpans > 0)
        return table_.ahead_owed();
    if constexpr (kCopyClasses > 0)
        return table_.rest_owed();
    return false;
}

bool GlBackend::warm_owed(WarmBy by) const
{
    if (!open_ || p_->gpu_off())
        return false;
    for (const WarmSet& w : sets_)
        if (w.by == by)
            return set_owed(w);
    return false;
}

bool GlBackend::warm_miss(uint16_t layer) const
{
    for (const WarmSet& w : sets_)
        for (size_t i = 0; i < w.ids.size() && i < w.miss.size(); i++)
            if (w.ids[i] == layer && w.miss[i] == pool_gen_ + 1)
                return true;
    return false;
}

int64_t GlBackend::post_end(int64_t t0) const
{
    int64_t vbl = p_ ? p_->gpu_vblank(t0) : -1;
    if (vbl < 0 || show_tick_ < 0)
        return -1;
    return std::min(vbl, show_tick_ + kFrameNs) - kGpuPostSlackNs;
}

int64_t GlBackend::window_bytes(int64_t budget) const
{
    if (warm_end_ < 0)
        return budget;
    return std::min(budget, kGpuSendRate * std::max<int64_t>(warm_end_ - prof::mono_ns(), 0) / 1000000);
}

bool GlBackend::window_fits(int64_t ns) const { return warm_end_ >= 0 && warm_end_ - prof::mono_ns() > ns; }

int64_t GlBackend::window_part(int64_t most, int64_t row) const
{
    const TickRate& r = copy_rate_[0];
    int64_t left = std::max<int64_t>(warm_end_ - prof::mono_ns(), 0),
            rate = r.b && r.ns > 0 ? std::max(r.b * 1000000 / r.ns, kGpuSendRate / 4) : kGpuSendRate / 2;
    int64_t n = std::min(most, left * rate / 1000000) / row;
    return n < kWindowRows ? 0 : n * row;
}

bool GlBackend::warm_late(int64_t& budget, int64_t paint, int64_t copy, bool one) const
{
    if (warm_end_ < 0)
        return false;
    int64_t now = prof::mono_ns();
    budget = std::min(budget, kGpuSendRate * std::max<int64_t>(warm_end_ - now, 0) / 1000000);
    if (budget <= 0 || (warm_end_ == named_end_ && touched()))
        return true;
    if (((paint && !paint_rate_[one].b) || (copy && !copy_rate_[one].b)) &&
        paint + copy > 2 * (int64_t)gl::kScreenSlotW * kGpuPageBand * (int64_t)sizeof(uint32_t))
        return true;
    return now + paint_rate_[one].of(paint) + copy_rate_[one].of(copy) > warm_end_;
}

int64_t GlBackend::named_bytes() const
{
    if (named_end_ < 0 || touched())
        return 0;
    return kGpuSendRate * std::max<int64_t>(named_end_ - prof::mono_ns(), 0) / 1000000;
}

template <class Fn> bool GlBackend::by_clock(int64_t row, Fn&& send, bool half)
{
    if (named_end_ < 0 || row <= 0)
        return false;
    int64_t end = std::exchange(warm_end_, named_end_);
    if (copy_rate_[0].of(kGpuSendRate) > 4000000)
        copy_rate_[0] = TickRate{};
    TickRate was = copy_rate_[0];
    bool done = false;
    while (!done) {
        int64_t part = row * (half ? kGpuHalfBand : kGpuPageBand);
        if (warm_late(part, 0, part))
            break;
        int64_t t0 = prof::mono_ns();
        uint64_t at = table_.upload();
        done = send(part);
        int64_t sent = (int64_t)(table_.upload() - at);
        if (sent <= 0)
            break;
        copy_rate_[0].ns = prof::mono_ns() - t0;
        copy_rate_[0].b = sent;
    }
    warm_end_ = end;
    if (half)
        copy_rate_[0] = was;
    return done;
}

bool GlBackend::upload_named(int key, GpuLayer& l, const SlotDamage* d)
{
    const int64_t row = (int64_t)l.t.w * (int64_t)sizeof(uint32_t);
    if (int64_t own = tick_left(); own > 0) {
        int64_t t0 = prof::mono_ns();
        uint64_t at = table_.upload();
        if (upload(key, l, own, false, d))
            return true;
        if (int64_t sent = (int64_t)(table_.upload() - at); sent > 0 && sent >= kWindowRows * row)
            copy_rate_[0] = {prof::mono_ns() - t0, sent};
    }
    return by_clock(row, [&](int64_t& part) { return upload(key, l, part, false, d); });
}

namespace {

bool op_shown(const Op& o) { return o.a > 0 && !op_bounds(o).intersect(o.clip).intersect(kScreen).empty(); }

}

int64_t GlBackend::warm_up(int64_t& budget, int64_t left, bool frame, int64_t end, uint16_t only,
                           const FrameHooks* h)
{
    uint64_t sent = table_.upload();
    bool mapped = false;
    warm_end_ = end;
    for (Warm owner : kWarmOrder)
        for (WarmSet& w : sets_)
            for (size_t i = 0; w.owner == owner && (!drag_pass_ || w.by == WarmBy::PageDrag) &&
                               !(h && h->holds(w.by)) && i < w.ids.size() &&
                               budget > 0 && !warm_late(budget, 0, 0);
                 i++) {
                if ((only && w.ids[i] != only) || !passes(w.ids[i]))
                    continue;
                bool lyr = (end >= 0 || lyr_slow_) && w.by == WarmBy::NpLyr;
                bool slim = slim_on_ && (w.by == WarmBy::SaverText || w.by == WarmBy::SaverNp);
                if (slim && (frame || slim_left_ <= 0))
                    continue;
                if (w.miss[i] == pool_gen_ + 1 || (lyr && lyr_room_ <= 0) ||
                    (frame && end < 0 && lyr_after_ && run_.path != GpuPath::Cpu && w.by == WarmBy::NpLyr))
                    continue;
                bool share = !frame && w.by != WarmBy::NpLyr && rest_room_ != INT64_MAX;
                if (share && rest_room_ <= 0)
                    continue;
                int k = set_key(w.ids[i]);
                if (!k || k >= kGpuIdKey0) {
                    int a = id_ask(w.ids[i], *w.src);
                    if (a < 0) {
                        paths_.warmmiss += first_set(w.ids[i], nullptr) == &w;
                        mapped = mapped || set_key(w.ids[i]) != k;
                        w.miss[i] = pool_gen_ + 1;
                        continue;
                    }
                    mapped = mapped || (a > 0 && a != k);
                    k = a ? a : k;
                }
                if (!k)
                    continue;
                int keys[kGlPieces], np = gpu_key_def(k).piece ? piece_keys(w.ids[i], keys) : 0;
                if (!np)
                    keys[np++] = k;
                std::stable_partition(keys, keys + np, [&](int key) {
                    const PaintRec& q = paint_[(size_t)key];
                    return q.known && q.e.r.y0 < q.view.y1 && q.view.y0 < q.e.r.y1;
                });
                int64_t cap[kGlPieces];
                bool wide = board::kGlUpSpans == 0 && gpu_key_def(keys[0]).kind == GpuKind::Master,
                     wanted = wide && start_held() && held_key() == keys[0];
                std::fill(cap, cap + np,
                          wanted                ? kHeldTicks * kGpuUpTick
                          : wide && pass_still_ ? kPassStillTicks * kGpuUpTick
                                                : wait_tick());
                for (int pi = 0; pi < (gpu_key_def(keys[0]).piece ? 2 * np : np) && budget > 0 &&
                                 !(share && rest_room_ <= 0);
                     pi++) {
                    k = keys[pi % np];
                    bool piece = gpu_key_def(k).piece;
                    if (!frame && cap[pi % np] <= 0)
                        continue;
                    PaintedExt e;
                    if (end >= 0 && !piece && table_.bufs(k) == 1 &&
                        std::find(posted_.begin(), posted_.end(), k) != posted_.end() &&
                        !(w.src->extent(w.ids[i], e) &&
                          grows(k, gpu_painted_id(k, e.gen), e.version, e.stamp_move) &&
                          paint_[(size_t)k].nogrow != pool_gen_ + 1))
                        continue;
                    warm_bind_ = frame;
                    bool bound = k > 0 && bind(k, 2, k >= kGpuIdKey0);
                    warm_bind_ = false;
                    if (!bound) {
                        paths_.warmmiss += (!piece || pi < np) && first_set(w.ids[i], nullptr) == &w;
                        w.miss[i] = piece ? w.miss[i] : pool_gen_ + 1;
                        continue;
                    }
                    GpuKind kind = gpu_key_def(k).kind;
                    uint64_t was = table_.upload();
                    bool part = share && kind != GpuKind::Scratch;
                    int64_t own = std::min(frame ? budget : std::min(budget, cap[pi % np]), lyr ? lyr_room_ : budget);
                    own = part ? std::min(own, rest_room_) : own;
                    own = slim ? std::min(own, slim_left_) : own;
                    int64_t had = own, drew = painted_;
                    LayerRef l;
                    if (kind == GpuKind::Master) {
                        int64_t unlimited = INT64_MAX;
                        if (piece && w.src->layer(w.ids[i], l) && master_ext(k, l, Rect{}))
                            paint_band(k, paint_[(size_t)k], *w.src, own, unlimited, pi < np);
                        else if (!piece && w.src->layer(w.ids[i], l) && layer_px(l))
                            master_warm(*w.src, w.ids[i], l.gen, own,
                                        !frame && !page_wait_ && !wanted && table_.bufs(k) > 1);
                    } else if ((kind == GpuKind::Painted || kind == GpuKind::Scratch || kind == GpuKind::Band) &&
                               w.src->extent(w.ids[i], e) && !e.r.empty()) {
                        PaintRec& r = paint_[(size_t)k];
                        if (r.waits_at(e.version, landed_) || (piece && !piece_ext(k, e, Rect{})))
                            continue;
                        if (!piece)
                            take_ext(r, e);
                        uint32_t id = gpu_painted_id(k, r.e.gen), at = 0, ver = 0;
                        int stride = 0;
                        bool whole_at = false,
                             sw = !frame && std::find(posted_.begin(), posted_.end(), k) != posted_.end() &&
                                  !held(k, id, r.e.version) &&
                                  table_.now(k, &stride, false, nullptr, &ver, &at, &whole_at) && whole_at &&
                                  at == id && ver != r.e.version;
                        int64_t alone = own;
                        int64_t& allow = joint_ ? own : sw || part ? alone : left;
                        if (kind == GpuKind::Scratch)
                            paint_scratch(k, r, *w.src, own, allow, false);
                        else if (kind == GpuKind::Band) {
                            warm_bind_ = frame;
                            paint_band(k, r, *w.src, own, allow, piece && pi < np);
                            warm_bind_ = false;
                        } else
                            paint_twin(k, r, *w.src, own, allow);
                    }
                    budget -= had - own;
                    slim_left_ -= slim ? had - own : 0;
                    lyr_room_ -= lyr ? had - own : 0;
                    rest_room_ -= share ? std::max(had - own, painted_ - drew) : 0;
                    cap[pi % np] -= had - own;
                    if (std::find(cur_.begin(), cur_.end(), k) == cur_.end())
                        warm_aside_ += table_.upload() - was;
                }
            }
    warm_end_ = -1;
    if (mapped)
        warm_spans();
    return (int64_t)(table_.upload() - sent);
}

bool GlBackend::warm_first(uint16_t layer, int64_t& budget)
{
    if constexpr (board::kGlUpSpans == 0)
        return false;
    int64_t cap = 3 * kGpuUpTick, was = cap;
    warm_now(layer, cap);
    budget = std::max<int64_t>(budget - (was - cap), 0);
    int at[kGlPieces], n = layer_keys(layer, at);
    uint16_t keys[kGlPieces];
    std::copy_n(at, n, keys);
    span_ahead(keys, n, wait_tick());
    return true;
}

bool GlBackend::layer_near(uint16_t layer) const
{
    bool near = true;
    if constexpr (board::kGlUpSpans > 0) {
        int keys[kGlPieces], n = layer_keys(layer, keys);
        for (int i = 0; i < n && near; i++)
            copy_left(keys[i], near);
    }
    return near;
}

void GlBackend::warm_now(uint16_t layer, int64_t& budget, int64_t spare, int64_t end)
{
    if (!open_ || budget <= 0)
        return;
    int64_t now = prof::mono_ns(), late = std::min(budget, kGpuSendRate * spare / 1000000);
    int64_t by = now + (budget - late) * 1000000 / kGpuUpRate + late * 1000000 / kGpuSendRate;
    warm_up(budget, budget, true, end < 0 ? by : std::min(end, now + budget * 1000000 / kGpuSendRate), layer);
}

bool GlBackend::warm_drag(int64_t end)
{
    if (!open_ || p_->gpu_off() || !warm_owed(WarmBy::PageDrag))
        return false;
    auto unpainted = [&] {
        int rows = 0;
        for (const WarmSet& w : sets_)
            for (size_t i = 0; w.by == WarmBy::PageDrag && i < w.ids.size(); i++)
                if (int k = painted_key(w.ids[i]); k > 0 && k < (int)paint_.size())
                    for (int j = 0; j < paint_[(size_t)k].left.n; j++)
                        rows += paint_[(size_t)k].left.r[j].y1 - paint_[(size_t)k].left.r[j].y0;
        return rows;
    };
    int64_t budget = kGpuUpTick;
    int was = unpainted();
    bool drag = std::exchange(drag_pass_, true);
    int64_t up = warm_up(budget, kGpuUpTick, false, end);
    drag_pass_ = drag;
    int left = unpainted();
    return up > 0 || (left > 0 && left != was);
}

void GlBackend::late_step(const RestTick& tick)
{
    if (!tick.ground || !owed_armed_ || !edge_quiet_ || tick.pan || tick.pan_wait || tick.page_wait ||
        tick.wait_n > 0 || tick.held || tick.rest_wait || run_.in_hold || tick.drawing || tick.first)
        return;
    const uint32_t left = glproto::kLateGround & ~p_->gpu_made();
    if (left)
        p_->gpu_make((uint32_t)__builtin_ctz(left));
}

void GlBackend::rest_step(const RestTick& tick)
{
    landed_ = tick.landed;
    page_wait_ = tick.page_wait || tick.wait_n > 0;
    if (!tick.pan && std::exchange(rest_due_, false) && open_) {
        pend_free();
        shrink();
        warm_spans();
    }
    if (own_leaving())
        rest_post(0, 0, 0);
    const bool was_open = open_;
    int owed = log_info_on() ? (int)warm_said() : -1;
    edge_quiet_ = !(tick.input || tick.finger || tick.down || tick.press);
    if (!edge_quiet_)
        edge_end("input");
    wait_copies(tick.page_wait);
    if (!tick.pan && !tick.drawing && !tick.press && !tick.pan_wait && !tick.down && !tick.input && !tick.finger &&
        !run_.in_hold) {
        if (owed < 0)
            owed = sets_owed();
        table_.rest_bands(!owed);
        if constexpr (kCopyClasses > 0) {
            auto first = [&]() -> uint32_t {
                for (int cls : {kClsWord, kClsScreen})
                    for (size_t i = 0, n = 0; i < pool_.size() && n < 2; i++) {
                        if (pool_cls_[i] != cls || (cls == kClsScreen && owner_[i] != 0))
                            continue;
                        n++;
                        if (table_.own_ready(pool_[i].id))
                            return pool_[i].id;
                    }
                return 0;
            };
            table_.own_only(posted_seq_ && table_.owed_left() > 0 ? first() : 0);
        }
        rest_post(0, 0, 0);
        if constexpr (kCopyClasses > 0)
            table_.own_only(0);
    }
    if constexpr (board::kGlOwnCopy && kStyleClasses > 0) {
        bool starts = !posted_seq_ && edge_quiet_ && !edge_holds_ && open_;
        for (size_t i = 0; starts && i < pool_.size(); i++)
            if (pool_cls_[i] == kClsStyArt && owner_[i] && table_.own_ready(pool_[i].id)) {
                table_.own_only(pool_[i].id);
                rest_post(0, 0, 0);
                table_.own_only(0);
                break;
            }
    }
    auto due = [&] { return owed == 0 && was_open && !p_->gpu_off() ? own_owed() : warm_owed(); };
    if (owed_from_ >= 0 && !due()) {
        int64_t now = prof::mono_ns();
        log_info("funeos: gl warm owed done at %lld ms, %lld ms after the first frame, own copies %d at rest and %d "
                 "forced, %d left\n",
                 (long long)(now / 1000000), (long long)((now - owed_from_) / 1000000), table_.owed_rest(),
                 table_.owed_forced(), table_.owed_left());
        owed_from_ = -1;
    }
    if (tick.pan || !p_ || p_->gpu_off() || !open())
        return;
    const bool owes = due();
    if (!owes) {
        late_step(tick);
        return;
    }
    uint16_t hl = held_.t == (uint8_t)Try::Stale ? held_.stale_layer : held_.miss.layer;
    bool own = run_.path == GpuPath::None && held_key() != 0 && in_sets(hl),
         run = run_.seq != 0 && run_.uploads && !own,
         wanted = board::kGlUpSpans == 0 && own && picture_waits();
    int gate = 0;
    if ((run || tick.first || tick.press) && !tick.held && !tick.pan_wait && !tick.rest_wait && !tick.page_wait) {
        rest_at_ = std::max(rest_at_, tick.now + kGpuAheadMs);
        gate = run || tick.first ? 1 : 2;
    } else if (!tick.held && !tick.pan_wait && !tick.rest_wait && !tick.page_wait &&
               (tick.down || tick.input || (!wanted && tick.now < rest_at_))) {
        gate = tick.down ? 3 : 4;
    } else if (tick.finger && !tick.held && !tick.pan_wait && !tick.page_wait && !tick.np_touch) {
        gate = 6;
    }
    bool drag = (gate == 2 || gate == 6 || (gate == 1 && !run)) && warm_owed(WarmBy::PageDrag);
    if (gate && !drag) {
        if (gate != rest_gate_ && log_info_on())
            log_info("funeos: gl rest: spent 0 of 0, owed %d, stood down %s\n", sets_owed(), kRestGates[gate]);
        rest_gate_ = gate;
        warm_waits(tick);
        wait_copies(false);
        return;
    }
    rest_at_ = tick.now + kGpuAheadMs;
    drag_pass_ = drag;
    pass_ = tick.only;
    pass_n_ = tick.only_n;
    pass_still_ = tick.only && tick.still;
    warm_rest(tick, wanted ? hl : 0);
    pass_ = nullptr;
    pass_still_ = false;
    drag_pass_ = false;
    wait_copies(false);
}

void GlBackend::wait_copies(bool waits)
{
    if constexpr (kCopyClasses > 0 && kStyleClasses > 0) {
        wait_copy_ = wait_copy_ || waits;
        if (!wait_copy_ || !edge_quiet_ || !open_ || !p_ || p_->gpu_off())
            return;
        for (WarmBy by : {WarmBy::StyleMove, WarmBy::StyleRest})
            for (const WarmSet& w : sets_)
                for (size_t i = 0; w.by == by && i < w.ids.size(); i++) {
                    uint16_t layer = w.ids[i];
                    int key = set_key(layer);
                    PaintedExt e;
                    if (key <= 0 || table_.stale_rows(key) <= board::kGlOwnAhead ||
                        gpu_key_def(key).kind == GpuKind::Master)
                        continue;
                    if (!w.src->extent(layer, e) || e.r.empty() ||
                        !table_.copy_owed(key, gpu_painted_id(key, e.gen), e.version))
                        continue;
                    rest_post(key, gpu_painted_id(key, e.gen), e.version);
                    return;
                }
    } else {
        (void)waits;
    }
}

void GlBackend::warm_waits(const RestTick& tick)
{
    int64_t budget = std::max<int64_t>(tick_ - ahead_used_, 0), cap = budget, up = 0;
    bool was = std::exchange(joint_, true);
    for (int i = 0; i < tick.wait_n && budget > 0; i++)
        up += warm_up(budget, paint_tick_, false, -1, tick.wait[i]);
    joint_ = was;
    if (up <= 0)
        return;
    rest_up_ += up;
    spend(up, Spend::Ahead);
    warm_spans();
    if (log_frames_on())
        log_info("funeos: gl rest: spent %lld of %lld for %d waited layers\n", (long long)up, (long long)cap,
                 tick.wait_n);
}

int GlBackend::sets_owed(bool landing) const
{
    return (int)std::count_if(sets_.begin(), sets_.end(), [&](const WarmSet& w) { return set_owed(w, landing); });
}

void GlBackend::warm_rest(const RestTick& tick, uint16_t wanted)
{
    bool joint = !tick.page_wait &&
                 (tick.np_touch || (drag_pass_ && tick.finger && (board::kGlUpSpans > 0 || !run_.in_hold)) ||
                  (tick.moving && (tick.direct || (directed_ && !run_.in_hold)))),
         hold = tick.home_hold && !tick.finger && !tick.down && run_.in_hold && !tick.input;
    int64_t budget = joint ? std::max<int64_t>(tick_ - ahead_used_, 0)
                           : kGpuRestTick - (hold ? std::min(twins_owed_, kGpuRestTick) : 0) - ahead_used_;
    if constexpr (board::kGlUpSpans > 0)
        budget = std::min(budget, wait_tick());
    int64_t cap = budget, up = 0;
    stand_idle_ += !pass_ && budget > 0 && paint_tick_ > 0 && sets_owed(false);
    if (budget > 0) {
        bool was_joint = std::exchange(joint_, joint);
        bool was_paint = std::exchange(rest_paint_, !tick.finger && (!tick.moving || run_.in_hold));
        int64_t from = prof::mono_ns();
        up = wanted ? warm_up(budget, paint_tick_, false, -1, wanted) : 0;
        up = up > 0 ? up : warm_up(budget, paint_tick_, false);
        rest_ns_ += prof::mono_ns() - from;
        joint_ = was_joint;
        rest_paint_ = was_paint;
    }
    rest_up_ += up;
    spend(up, Spend::Ahead);
    if (!sets_owed(false))
        stand_reset();
    warm_spans();
    if constexpr (board::kGlUpSpans > 0)
        if (table_.ahead_owed() && !tick.input && (!tick.finger || tick.page_wait) &&
            (!posted_seq_ || (int32_t)(p_->gpu_done_seq() - posted_seq_) >= 0) && p_->gpu_flats_idle())
            span_post();
    int gate = drag_pass_ ? 5 : 0;
    if ((up > 0 && log_frames_on()) || (rest_gate_ != gate && log_info_on()))
        log_info("funeos: gl rest: spent %lld of %lld, owed %d, stood down %s\n", (long long)up, (long long)cap,
                 sets_owed(), kRestGates[gate]);
    rest_gate_ = gate;
}

bool GlBackend::warm_said()
{
    int64_t now = prof::mono_ns();
    bool any = false;
    for (WarmSet& w : sets_) {
        bool owed = set_owed(w);
        any = any || owed;
        if (owed && w.whole) {
            w.whole = false;
            w.named = now;
        } else if (!owed && !w.whole) {
            w.whole = true;
            log_info("funeos: gl warm done %s: %.1f ms\n", kWarmByName[(int)w.by], (now - w.named) / 1e6);
        }
    }
    return any;
}

void GlBackend::warm_spans()
{
    if constexpr (board::kGlUpSpans > 0) {
        std::vector<uint16_t> ids;
        union_keys(ids);
        for (Warm owner : kWarmOrder)
            for (uint16_t k : warm_[(int)owner])
                if (std::find(ids.begin(), ids.end(), k) == ids.end())
                    ids.push_back(k);
        span_ahead(ids.data(), (int)ids.size(), wait_tick());
    }
}

bool GlBackend::write(int key, uint32_t layer, uint32_t version, bool both, GpuWrite& w, bool band,
                      const SlotDamage* d, bool cells, bool copy, int64_t room)
{
    uint32_t done;
    if (!slot_ready(key, done) ||
        !table_.write(key, layer, version, both, w, band, done, d, cells, gpu_key_def(key).piece, copy, room))
        return false;
    w.fold = gpu_fold_rows(shape(key));
    if constexpr (board::kGlUpSpans > 0)
        if (gpu_stacked(key))
            w.stride = table_.pitch(key, master_[(size_t)key].l.t.w);
    return true;
}

bool GlBackend::book_waits() const
{
    if constexpr (board::kGpuBookBufs > 0)
        return open_ && p_->gpu_giving();
    return false;
}

bool GlBackend::book_shorts() const
{
    if (open_ && p_->gpu_gave())
        return true;
    return std::any_of(table_.shorts().begin(), table_.shorts().end(), [&](const SlotTable::ShortKey& k) {
        int s = layer_of(k.key) - kReadPage0;
        return s >= 0 && s < kReadPages;
    });
}

uint32_t GlBackend::book_short(const uint32_t* from)
{
    uint32_t out = 0;
    if constexpr (board::kGlUpSpans > 0)
        if (open_)
            p_->gpu_gave_read();
    for (const SlotTable::ShortKey& k : table_.take_short())
        if (int s = layer_of(k.key) - kReadPage0; s >= 0 && s < kReadPages && k.version >= from[s])
            out |= 1u << s;
    return out;
}

bool GlBackend::book_take()
{
    if constexpr (board::kGlUpSpans > 0)
        if (open_)
            p_->gpu_gave_read();
    table_.take_short();
    if constexpr (board::kGpuBookBufs > 0) {
        if (!open_)
            return true;
        uint32_t ids[std::max(board::kGpuBookBufs, 1)];
        int n = 0;
        for (size_t i = book_at_; i < book_at_ + board::kGpuBookBufs; i++)
            if (owner_[i] == kHeldBack)
                ids[n++] = pool_[i].id;
        if (n && !p_->gpu_book_room(ids, n))
            return false;
        for (size_t i = book_at_; i < book_at_ + board::kGpuBookBufs; i++)
            if (owner_[i] == kHeldBack)
                owner_[i] = 0;
        table_.given_clear();
        book_out_ = true;
        pool_gen_++;
    }
    if (open_)
        p_->gpu_book(true);
    return true;
}

void GlBackend::book_over()
{
    if (open_)
        p_->gpu_book(false);
}

bool GlBackend::book_back()
{
    if constexpr (board::kGpuBookBufs > 0) {
        if (!open_ || !book_out_)
            return false;
        uint32_t done = p_->gpu_done_seq();
        bool left = false;
        for (size_t i = book_at_; i < book_at_ + board::kGpuBookBufs; i++) {
            if (owner_[i] == kHeldBack)
                continue;
            std::vector<uint16_t> keys;
            if (owner_[i] > 0)
                keys.push_back((uint16_t)owner_[i]);
            for (const PackRec& pk : packs_)
                for (uint16_t k : pk.key)
                    if (pk.buf == (int)i && k)
                        keys.push_back(k);
            if (std::any_of(keys.begin(), keys.end(), [&](uint16_t k) {
                    return resident(k) || keep(k) || pinned(k) || table_.sampled(k, done);
                })) {
                left = true;
                continue;
            }
            for (uint16_t k : keys)
                evict(k);
            if (owner_[i] != 0) {
                left = true;
                continue;
            }
            owner_[i] = kHeldBack;
            table_.wipe_drop(pool_[i].id);
            p_->gpu_give(pool_[i].id);
            return true;
        }
        book_out_ = left;
    }
    return false;
}

void GlBackend::word_room(int w, int h)
{
    if constexpr (board::kGlUpSpans > 0)
        if (open_)
            p_->gpu_word_room(w, h);
}

bool GlBackend::word_short(int cols, int rows, int half) const
{
    if constexpr (board::kGlUpSpans > 0)
        return open_ && p_->gpu_word_short(cols, rows, half);
    return false;
}

bool GlBackend::text_short(int key)
{
    if constexpr (glproto::kPackWords) {
        uint32_t ids[kGpuTexts];
        int n = 0;
        for (int k = kGpuTextKey0; gpu_text(key) && k <= kGpuKeys; k++)
            if (table_.bound(k) && (k == key || layer_whole(gpu_key_def(k).layer, 1)))
                ids[n++] = pool_[(size_t)recs_[(size_t)k].buf[0]].id;
        return n > 0 && p_->gpu_text_short(ids, n);
    }
    return false;
}

namespace {

void halve(uint32_t* d, const uint32_t* a, const uint32_t* b, int w)
{
    auto mean = [](uint32_t p, uint32_t q, uint32_t r, uint32_t s) {
        constexpr uint32_t m = 0xFF00FF, g = 0xFF00;
        uint32_t rb = ((p & m) + (q & m) + (r & m) + (s & m) + 0x20002) >> 2 & m;
        return 0xFF000000u | rb | (((p & g) + (q & g) + (r & g) + (s & g) + 0x200) >> 2 & g);
    };
    int from = 0;
#if defined(__ARM_NEON)
    auto four = [](uint8x8_t p, uint8x8_t q, uint8x8_t r, uint8x8_t s) {
        return vrshrn_n_u16(vaddw_u8(vaddw_u8(vaddl_u8(p, q), r), s), 2);
    };
    for (; from + 4 <= w / 2; from += 4) {
        uint32x4x2_t p = vld2q_u32(a + 2 * from), q = vld2q_u32(b + 2 * from);
        uint8x16_t a0 = vreinterpretq_u8_u32(p.val[0]), a1 = vreinterpretq_u8_u32(p.val[1]),
                   b0 = vreinterpretq_u8_u32(q.val[0]), b1 = vreinterpretq_u8_u32(q.val[1]);
        uint8x16_t m = vcombine_u8(four(vget_low_u8(a0), vget_low_u8(a1), vget_low_u8(b0), vget_low_u8(b1)),
                                   four(vget_high_u8(a0), vget_high_u8(a1), vget_high_u8(b0), vget_high_u8(b1)));
        vst1q_u32(d + from, vorrq_u32(vreinterpretq_u32_u8(m), vdupq_n_u32(0xFF000000u)));
    }
#endif
    for (int j = from; j < w / 2; j++)
        d[j] = mean(a[2 * j], a[2 * j + 1], b[2 * j], b[2 * j + 1]);
    if (w & 1)
        d[w / 2] = mean(a[w - 1], a[w - 1], b[w - 1], b[w - 1]);
}

}

bool GlBackend::cells_open(uint16_t layer, const FrameSources& src)
{
    PaintedExt e;
    if (!up() || !src.extent(layer, e) || e.bind != PaintedBind::Band || e.pieces)
        return false;
    int k = id_ask(layer, src, false);
    if (k <= 0 || gpu_key_def(k).kind != GpuKind::Band || gpu_key_def(k).piece)
        return false;
    take_ext(paint_[(size_t)k], e);
    uint32_t id = gpu_painted_id(k, e.gen);
    return held(k, id, e.version) ||
           (bind(k, 2, true) && !text_short(k) && table_.adopt(k, id, e.version, p_->gpu_done_seq()));
}

bool GlBackend::cells_put(uint16_t layer, Rect r, const InkArt* arts, size_t n, bool half)
{
    static_assert(std::is_same_v<Pix, uint32_t>, "a cover's pixels go to the gpu as they are");
    int k = id_key(layer);
    if (!k || !paint_[(size_t)k].known)
        return false;
    const PaintedExt& e = paint_[(size_t)k].e;
    uint32_t id = gpu_painted_id(k, e.gen);
    GpuWrite w;
    if (!held(k, id, e.version) ||
        !table_.write(k, id, e.version, false, w, false, p_->gpu_done_seq(), nullptr, true))
        return false;
    Rect to{r.x0 - e.r.x0 + 1, r.y0 - e.r.y0 + 1, r.x1 - e.r.x0 + 1, r.y1 - e.r.y0 + 1};
    int left = n ? arts->r.x0 : 0, wide = r.x1 - r.x0;
    for (int y = 0; y < r.y1 - r.y0; y++) {
        uint32_t* d = w.px[0] + (size_t)(to.y0 + y) * (size_t)w.stride + to.x0;
        int x = 0;
        for (size_t i = 0; i < n; i++) {
            const Image& img = *static_cast<const Image*>(arts[i].img);
            int x0 = (arts[i].r.x0 - left) >> half, w = half ? (img.w + 1) / 2 : img.w;
            const Pix* from = img.mem.data() + (size_t)(y << half) * (size_t)img.w;
            std::fill_n(d + x, std::max(0, x0 - x), 0u);
            if (half)
                halve(d + x0, from, 2 * y + 1 < img.h ? from + img.w : from, img.w);
            else
                for (int j = 0; j < w; j++)
                    d[x0 + j] = 0xFF000000u | from[j];
            x = x0 + w;
        }
        std::fill_n(d + x, std::max(0, wide - x), 0u);
    }
    wrote(k, to, true, (int64_t)wide * (r.y1 - r.y0) * (int64_t)sizeof(uint32_t));
    return true;
}

namespace {

void cell_ink(uint32_t* d, const uint8_t* cov, std::ptrdiff_t step, int n)
{
    for (int j = 0; j < n; j++)
        d[j] = cov[j * step] * 0x01010101u;
}

void cell_ink(uint32_t* d, const Pix* px, std::ptrdiff_t step, int n)
{
    for (int j = 0; j < n; j++)
        d[j] = 0xFF000000u | px[j * step];
}

}

template <class T>
int64_t GlBackend::cells_piece(uint16_t layer, Rect at, bool turned, const CellPic<T>& pic, int y0, int& y1, bool edge)
{
    static_assert(std::is_same_v<Pix, uint32_t>, "a cover's pixels go to the gpu as they are");
    int k = id_key(layer), w = at.x1 - at.x0, h = at.y1 - at.y0;
    const int pw = turned ? pic.h : pic.w, ph = turned ? pic.w : pic.h;
    if (!gpu_text(k) || !paint_[(size_t)k].known || !pic.px || pw <= 0 || ph <= 0 || w < pw + 2 * kPieceEdge ||
        h < ph + 2 * kPieceEdge || y0 < 0 || y0 >= h)
        return 0;
    const PaintedExt& e = paint_[(size_t)k].e;
    uint32_t id = gpu_painted_id(k, e.gen);
    GpuWrite wr;
    if (!same_rect(at.intersect(e.r), at) || !held(k, id, e.version) ||
        !table_.write(k, id, e.version, false, wr, false, p_->gpu_done_seq(), nullptr, true))
        return 0;
    int to = std::min(h, std::max(y1, y0 + kCellRows));
    to = h - to < kCellRows ? h : to;
    const int from = std::min(y0, std::max(0, to - kCellRows));
    const Rect put{at.x0 - e.r.x0 + 1, at.y0 - e.r.y0 + 1 + from, at.x1 - e.r.x0 + 1, at.y0 - e.r.y0 + 1 + to};
    for (int y = from; y < to; y++) {
        uint32_t* d = wr.px[0] + (size_t)(put.y0 + y - from) * (size_t)wr.stride + put.x0;
        int row = y - kPieceEdge;
        if (edge && !turned) {
            const T* line = pic.px + (std::ptrdiff_t)std::clamp(row, 0, ph - 1) * pic.stride;
            uint32_t side[2];
            cell_ink(side, line, pw - 1, 2);
            std::fill_n(d, kPieceEdge, side[0]);
            cell_ink(d + kPieceEdge, line, 1, pw);
            std::fill_n(d + kPieceEdge + pw, w - kPieceEdge - pw, side[1]);
            continue;
        }
        if (row < 0 || row >= ph) {
            std::fill_n(d, w, 0u);
            continue;
        }
        std::fill_n(d, kPieceEdge, 0u);
        if (turned)
            cell_ink(d + kPieceEdge, pic.px + (std::ptrdiff_t)(pic.h - 1) * pic.stride + row,
                     -(std::ptrdiff_t)pic.stride, pw);
        else
            cell_ink(d + kPieceEdge, pic.px + (std::ptrdiff_t)row * pic.stride, 1, pw);
        std::fill_n(d + kPieceEdge + pw, w - kPieceEdge - pw, 0u);
    }
    y1 = to;
    const int64_t bytes = (int64_t)w * (to - from) * (int64_t)sizeof(uint32_t);
    wrote(k, put, true, bytes);
    return bytes;
}

template int64_t GlBackend::cells_piece(uint16_t, Rect, bool, const CellPic<uint8_t>&, int, int&, bool);
template int64_t GlBackend::cells_piece(uint16_t, Rect, bool, const CellPic<Pix>&, int, int&, bool);

bool GlBackend::cells_extent(uint16_t layer, PaintedExt& e) const
{
    int k = gpu_text_key(layer);
    GpuSlotSize s = k ? shape(k) : GpuSlotSize{};
    if (s.w <= 2 || s.h <= 2)
        return false;
    e = PaintedExt{};
    e.r = Rect{0, 0, s.w - 2, s.h - 2};
    e.version = e.gen = 1;
    e.bind = PaintedBind::Band;
    return true;
}

bool GlBackend::cells_copied(uint16_t layer, Rect at) const
{
    int k = id_key(layer);
    if (!gpu_text(k) || !paint_[(size_t)k].known)
        return false;
    const PaintedExt& e = paint_[(size_t)k].e;
    return held(k, gpu_painted_id(k, e.gen), e.version) &&
           table_.rect_copied(k, Rect{at.x0 - e.r.x0 + 1, at.y0 - e.r.y0 + 1, at.x1 - e.r.x0 + 1, at.y1 - e.r.y0 + 1});
}

bool GlBackend::cells_idle() const
{
    uint32_t done = p_ ? p_->gpu_done_seq() : 0;
    for (int k = kGpuTextKey0; k <= kGpuKeys; k++)
        if (table_.bound(k) && (keep(k) || in_sets(layer_of(k)) || table_.sampled(k, done)))
            return false;
    return true;
}

bool GlBackend::cells_post(bool twice, const uint16_t* more, int nm)
{
    if constexpr (board::kGlUpSpans > 0) {
        constexpr int kMore = 10;
        uint16_t keys[kGpuTexts + kMore];
        auto owed = [&] {
            int n = 0;
            for (int i = 0; i < std::min(nm, kMore); i++)
                if (int k = set_key(more[i]); k > 0 && table_.bound(k) && table_.span_left(k) > 0)
                    keys[n++] = (uint16_t)k;
            for (int k = kGpuTextKey0; k <= kGpuKeys; k++)
                if (table_.span_left(k) > 0)
                    keys[n++] = (uint16_t)k;
            return n;
        };
        int n = owed();
        if (!n || !up() || (posted_seq_ && (int32_t)(p_->gpu_done_seq() - posted_seq_) < 0) || !p_->gpu_flats_idle())
            return n > 0;
        span_ahead(keys, n, (twice ? 2 : 1) * kGpuUpTick);
        span_post();
        warm_spans();
        return owed() > 0;
    } else {
        (void)twice;
        (void)more;
        (void)nm;
        return false;
    }
}

void GlBackend::cells_hold(const FrameSources& src, const uint16_t* more, int n)
{
    uint16_t ids[kGpuTexts + 2];
    for (int i = 0; i < kGpuTexts; i++)
        ids[i] = (uint16_t)(kSaverText + i);
    n = std::min(n, 2);
    std::copy_n(more, n, ids + kGpuTexts);
    warm_layers(WarmBy::SaverText, Warm::Rest, &src, ids, kGpuTexts + n);
}

uint32_t GlBackend::cells_last(uint16_t layer) const
{
    int k = id_key(layer);
    return k && table_.bound(k) ? table_.buf_last(k, 0) : 0;
}

bool GlBackend::slot_ready(int key, uint32_t& done)
{
    done = p_ ? p_->gpu_done_seq() : 0;
    if (!up())
        return false;
    if (!bind(key, 2, key >= kGpuIdKey0)) {
        paths_.warmmiss++;
        return false;
    }
    return true;
}

bool GlBackend::takes(int key, uint32_t layer, uint32_t version, bool band)
{
    uint32_t done;
    if (!slot_ready(key, done))
        return false;
    if (table_.target(key, layer, version, band, done) >= 0)
        return true;
    table_.skip(key);
    return false;
}

void GlBackend::wrote(int key, Rect dirty, bool whole, int64_t bytes, const Rect* paid, int gx, uint32_t gnd,
                      const Rect* owe, const GpuRows& put)
{
    if (!open_)
        return;
    if constexpr (board::kGlUpSpans > 0) {
        if (gpu_stacked(key))
            table_.picture(key, master_[(size_t)key].l.t.w, master_[(size_t)key].l.t.h);
        if (put.n > 1) {
            for (int i = 0; i < put.n; i++)
                table_.spans(key, {dirty.x0, put.r[i].y0, dirty.x1, put.r[i].y1}, nullptr,
                             gpu_fold_rows(shape(key)));
        } else {
            Rect sent = paid ? *paid : Rect{};
            if (put.n == 1 && !whole)
                sent.y1 = std::min(sent.y1, dirty.y1);
            table_.spans(key, dirty, paid ? &sent : nullptr, gpu_fold_rows(shape(key)));
        }
    }
    GpuKind kind = gpu_key_def(key).kind;
    GpuDefer defer = in_run_ && key >= kGpuIdKey0 && kind == GpuKind::Master ? GpuDefer::Run : GpuDefer::None;
    uint32_t wl = 0, wv = 0;
    bool id = whole && key >= kGpuIdKey0 && table_.writes(key, wl, wv);
    auto op = std::find_if(id_ops_.begin(), id_ops_.end(),
                           [&](const std::pair<uint16_t, uint32_t>& o) { return o.first == key; });
    bool named = id && in_run_ && op != id_ops_.end() && op->second == wv;
    if (named && kind == GpuKind::Master)
        defer = GpuDefer::None;
    if (id && !named && (kind == GpuKind::Band || kind == GpuKind::Painted) && !gpu_key_def(key).piece &&
        (keep(key) || held(key, wl, wv)))
        defer = GpuDefer::Named;
    if (bytes > 0 && log_frames_on()) {
        const Rect& at = put.n ? put.r[0] : dirty;
        log_info("funeos: gl wrote layer %u key %d box %d %d %d %d, %lld B, whole %d\n", (unsigned)layer_of(key), key,
                 at.x0, at.y0, at.x1, at.y1, (long long)bytes, (int)whole);
    }
    table_.wrote(key, dirty, whole, bytes, paid, defer, gx, gnd, owe, put);
    if (bytes > 0 && log_info_on()) {
        auto of = std::find_if(sent_keys_.begin(), sent_keys_.end(),
                               [&](const std::pair<uint16_t, int64_t>& s) { return s.first == key; });
        if (of == sent_keys_.end())
            sent_keys_.emplace_back((uint16_t)key, bytes);
        else
            of->second += bytes;
    }
    ink_owe(key, dirty);
}

int GlBackend::ink_scan(int key, const MipView& v, std::initializer_list<const std::vector<Rect>*> owed,
                        uint32_t layer, uint32_t version, bool cols)
{
    if (key <= 0 || !open_ || !v.v)
        return 0;
    if ((int)ink_.size() <= key)
        ink_.resize((size_t)key + 1);
    std::vector<uint32_t>& in = ink_[(size_t)key];
    size_t bins = (size_t)(shape(key).h + kGlInkRows - 1) / kGlInkRows;
    if (in.size() != bins)
        in.assign(bins, kGlInkOwed);
    if (!held(key, layer, version))
        return 0;
    prof::Scope pc(prof::Copy);
    int top = v.r.y0 - 1, w = v.r.x1 - v.r.x0, done = 0;
    uint32_t k = v.k & 0xFFFFFF;
    for (size_t b = 0; b < bins; b++) {
        if (in[b] != kGlInkOwed)
            continue;
        int r0 = top + (int)b * kGlInkRows - 1, r1 = r0 + kGlInkRows + 2;
        bool owe = false;
        for (const std::vector<Rect>* list : owed)
            for (size_t i = 0; list && i < list->size() && !owe; i++)
                owe = (*list)[i].y0 - 1 < r1 && (*list)[i].y1 + 1 > r0;
        if (owe)
            continue;
        uint32_t ink = 0;
        for (int y = std::max(r0, v.r.y0); y < std::min(r1, v.r.y1) && ink != kGlInkAll; y++) {
            size_t a = (size_t)(y - v.oy) * v.stride + (size_t)(v.r.x0 - v.ox);
            for (int c = 0; c < kGlInkCols; c++) {
                int x = std::max(c * kGlInkW - 2, 0), e = c + 1 < kGlInkCols ? std::min(w, (c + 1) * kGlInkW) : w;
                if (ink >> c & 1)
                    continue;
                uint32_t any = 0;
                if (v.m)
                    for (int i = x; i < e; i++)
                        any |= v.m[a + (size_t)i];
                else
                    for (int i = x; i < e; i++)
                        any |= (v.v[a + (size_t)i] ^ k) & 0xFFFFFF;
                if (any)
                    ink = cols ? ink | 1u << c : kGlInkAll;
            }
        }
        in[b] = ink;
        done++;
    }
    return done;
}

int GlBackend::ink_owed(int key, uint32_t layer, uint32_t version) const
{
    if (key <= 0 || !held(key, layer, version))
        return 0;
    size_t bins = (size_t)(shape(key).h + kGlInkRows - 1) / kGlInkRows;
    if (key >= (int)ink_.size() || ink_[(size_t)key].size() != bins)
        return (int)bins;
    return (int)std::count(ink_[(size_t)key].begin(), ink_[(size_t)key].end(), kGlInkOwed);
}

const uint32_t* GlBackend::ink(int key, int& bins) const
{
    bins = 0;
    if (key <= 0 || key >= (int)ink_.size() || ink_[(size_t)key].empty())
        return nullptr;
    bins = (int)ink_[(size_t)key].size();
    return ink_[(size_t)key].data();
}

const uint32_t* GlBackend::now(int key, int* stride, bool other, Rect* owed, uint32_t* version,
                               uint32_t* layer) const
{
    return open_ ? table_.now(key, stride, other, owed, version, layer) : nullptr;
}

bool GlBackend::held(int key, uint32_t layer, uint32_t version) const
{
    return open_ && p_->gpu_up() &&
           (table_.held(key, layer, version) || (snap_twin(key) != key && table_.held(snap_twin(key), layer, version)));
}

bool GlBackend::whole(int key, uint32_t layer) const { return open_ && p_->gpu_up() && table_.whole(key, layer); }

bool GlBackend::layer_whole(uint16_t layer, uint32_t version, Rect rows) const
{
    if (!open_ && scr_ && !scr_->scan_on())
        return true;
    if constexpr (gl_route(board::GlKey::NotUp) == board::GlRoute::CpuSession)
        if (!open_ || (!p_->gpu_up() && p_->gpu_off()))
            return true;
    if (int keys[kGlPieces], n = piece_keys(layer, keys); n > 0)
        return pieces_whole(keys, n, version, rows);
    if (int key = painted_key(layer)) {
        if (key >= (int)paint_.size() || !paint_[(size_t)key].known)
            return false;
        uint32_t id = gpu_painted_id(key, paint_[(size_t)key].e.gen);
        bool pend = gpu_key_def(key).kind == GpuKind::Painted ? table_.pend_whole(key, id, version)
                                                              : table_.pend_held(key, id, version);
        return held(key, id, version) || (open_ && p_->gpu_up() && pend);
    }
    if (int key = id_key(layer); key && gpu_key_def(key).kind == GpuKind::Strip)
        return paint_[(size_t)key].known && held(key, gpu_painted_id(key, paint_[(size_t)key].e.gen), version);
    if (int key = master_key(layer); key && key < (int)master_.size())
        return held(key, gpu_key((uint16_t)key, master_[(size_t)key].l), version);
    int key = twins_ ? twins_->key(layer) : 0;
    const GpuLayer* l = key > 0 ? twins_->twin(layer) : nullptr;
    return l && l->painted && held(key, gpu_key((uint16_t)key, *l), version);
}

bool GlBackend::layer_stands(uint16_t layer, Rect at, uint32_t gen, uint32_t rows_gen) const
{
    int keys[kGlPieces], n = piece_keys(layer, keys), hp = n ? shape(keys[0]).h - 2 : 0;
    if (hp <= 0 || at.empty())
        return false;
    for (int b = fdiv(at.y0, hp); b <= fdiv(at.y1 - 1, hp); b++) {
        const int key = keys[wrap(b, n)], y0 = std::max(at.y0 - b * hp, 0) + 1, y1 = std::min(at.y1 - b * hp, hp) + 1;
        const PaintRec& r = paint_[(size_t)key];
        const uint32_t id = gpu_painted_id(key, r.e.gen);
        if (!r.known || r.band != b || r.lgen != gen || r.e.rows_gen != rows_gen || r.good.y0 > y0 || r.good.y1 < y1 ||
            (!held(key, id, r.ram) && rows(key, id, r.ram) < 0))
            return false;
    }
    return true;
}

bool GlBackend::stand_take(uint16_t layer, Rect at)
{
    int keys[kGlPieces], n = piece_keys(layer, keys), hp = n ? shape(keys[0]).h - 2 : 0;
    if (hp <= 0 || at.empty())
        return false;
    for (int b = fdiv(at.y0, hp); b <= fdiv(at.y1 - 1, hp); b++) {
        const int key = keys[wrap(b, n)], y0 = std::max(at.y0 - b * hp, 0) + 1, y1 = std::min(at.y1 - b * hp, hp) + 1;
        PaintRec& r = paint_[(size_t)key];
        const uint32_t id = gpu_painted_id(key, r.e.gen);
        r.good = r.left.empty() ? r.good : r.keep;
        if (!r.known || r.band != b || r.good.y0 > y0 || r.good.y1 < y1 ||
            (!held(key, id, r.ram) && rows(key, id, r.ram) < 0))
            return false;
    }
    return true;
}

int GlBackend::rows_owed(uint16_t layer, uint32_t version) const
{
    int keys[kGlPieces], n = piece_keys(layer, keys);
    int64_t rows = 0;
    for (int i = 0; i < n; i++) {
        const Rect& reach = paint_[(size_t)keys[i]].reach;
        rows += piece_owed(keys[i], version) / ((reach.x1 - reach.x0 + 2) * (int64_t)sizeof(uint32_t));
    }
    return (int)rows;
}

uint32_t GlBackend::layer_held(uint16_t layer) const
{
    int key = painted_key(layer), stride = 0;
    uint32_t at = 0, ver = 0;
    bool whole = false;
    if (!key || key >= (int)paint_.size() || !paint_[(size_t)key].known || !open_ || !p_->gpu_up())
        return 0;
    return table_.now(key, &stride, false, nullptr, &ver, &at, &whole) && whole &&
                   at == gpu_painted_id(key, paint_[(size_t)key].e.gen)
               ? ver
               : 0;
}

bool GlBackend::pair_held(int key, uint32_t version) const
{
    if (key <= 0 || key >= (int)paint_.size() || !paint_[(size_t)key].known)
        return false;
    const PaintRec& r = paint_[(size_t)key];
    uint32_t id = gpu_painted_id(key, r.e.gen), ov = 0, ol = 0;
    int stride = 0;
    Rect owed;
    bool whole = false;
    if (!held(key, id, version) || !table_.now(key, &stride, true, &owed, &ov, &ol, &whole) || ol != id || !whole ||
        !owed.empty())
        return false;
    uint32_t want = version;
    for (int k = 0; k < r.log.n && want != ov; k++) {
        const DamageLog::Step& st = r.log.steps[(r.log.at - 1 - k + DamageLog::kDepth) % DamageLog::kDepth];
        if (st.to != want || (st.r.x0 <= r.e.r.x0 && st.r.y0 <= r.e.r.y0 && st.r.x1 >= r.e.r.x1 && st.r.y1 >= r.e.r.y1))
            return false;
        want = st.from;
    }
    return want == ov;
}

bool GlBackend::pair_owed(int key, uint32_t version) const
{
    if (key <= 0 || key >= (int)paint_.size() || table_.bufs(key) != 2 || table_.pinned(key))
        return false;
    uint32_t id = gpu_painted_id(key, paint_[(size_t)key].e.gen), at = 0, ver = 0;
    int stride = 0;
    Rect owed;
    bool whole = false, same = table_.now(key, &stride, true, &owed, &ver, &at, &whole) && whole && at == id &&
                              ver == version && owed.empty();
    return !same && held(key, id, version);
}

bool GlBackend::pin_view(uint16_t layer, uint32_t version, const PaintedExt* at)
{
    int key = painted_key(layer);
    if (!open_ || !key || key >= (int)paint_.size() || !paint_[(size_t)key].known)
        return false;
    PaintedExt e = at ? *at : paint_[(size_t)key].e;
    if (e.secret || paint_[(size_t)key].secret)
        return false;
    uint32_t id = gpu_painted_id(key, e.gen);
    if (!table_.pin(key, id, version))
        return false;
    e.version = version;
    int bins = 0;
    const uint32_t* in = table_.held_src(key, id, version) ? nullptr : ink(key, bins);
    held_pins_.push_back({key, e, std::vector<uint32_t>(in, in + bins)});
    return true;
}

void GlBackend::unpin_view()
{
    for (const HoldRec& h : held_pins_)
        table_.unpin(h.key);
    held_pins_.clear();
}

const GlBackend::HoldRec* GlBackend::hold_of(int key, uint32_t version) const
{
    for (const HoldRec& h : held_pins_)
        if (h.key == key && h.e.version == version)
            return &h;
    return nullptr;
}

void GlBackend::paint_share(const FrameSources& src, uint16_t layer, int64_t& budget, int64_t allowance, int64_t& room)
{
    if (room <= 0)
        return;
    int k = painted_key(layer);
    bool whole = k > 0 && gpu_key_def(k).kind == GpuKind::Scratch;
    int64_t own = whole ? budget : std::min(budget, room), was = own, drew = painted_;
    paint_ahead(src, &layer, 1, own, whole ? allowance : std::min(allowance, own));
    budget -= was - own;
    room -= std::max(was - own, painted_ - drew);
}

void GlBackend::paint_ahead(const FrameSources& src, const uint16_t* layers, int n, int64_t& budget, int64_t allowance,
                            int64_t end)
{
    static const Frame none{};
    int64_t was = std::exchange(warm_end_, end < 0 ? warm_end_ : end);
    paint(none, src, layers, n, budget, allowance, true);
    warm_end_ = was;
}

int64_t GlBackend::paint_unspent(const FrameSources& src, const uint16_t* layers, int n, bool still)
{
    still = still && board::kGlUpSpans == 0;
    int64_t budget = (still ? std::max(tick_, kGpuRestTick / 2) : tick_) - ahead_used_;
    paint_ahead(src, layers, budget > 0 ? n : 0, budget, still ? budget : -1);
    return budget;
}

void GlBackend::paint_since(const FrameSources& src, const uint16_t* layers, int n, const AheadMark& m,
                            const uint16_t* masters, const uint32_t* versions, int nm)
{
    uint64_t at = stats().upload;
    int64_t budget = tick_ - m.used - (int64_t)(at - m.sent);
    if (budget > 0)
        paint_ahead(src, layers, n, budget);
    for (int i = 0; i < nm; i++)
        master_warm(src, masters[i], versions[i], budget);
    spend((int64_t)(stats().upload - at), Spend::Ahead);
}

int GlBackend::rows(int key, uint32_t layer, uint32_t version, int* first) const
{
    return open_ && p_->gpu_up() ? table_.rows(key, layer, version, first) : -1;
}

GpuStats GlBackend::stats() const
{
    GpuStats g = p_ ? p_->gpu_stats() : GpuStats{};
    g.skips += table_.skips();
    g.upload += table_.upload();
    g.guard += table_.guard_misses();
    return g;
}

int GlBackend::buf_key(uint32_t id) const
{
    for (size_t i = 0; i < pool_.size(); i++)
        if (pool_[i].id == id) {
            for (const PackRec& pk : packs_)
                if (pk.buf == (int)i)
                    for (uint16_t k : pk.key)
                        if (k)
                            return k;
            return std::max(owner_[i], 0);
        }
    return 0;
}

#ifndef FD_ALSA
bool GlBackend::painted_twin(int key, uint32_t& ram, uint32_t& want, Rect& left) const
{
    if (key <= 0 || key >= (int)paint_.size() || !paint_[(size_t)key].known)
        return false;
    const PaintRec& r = paint_[(size_t)key];
    ram = r.ram;
    want = r.want;
    left = r.left.all();
    return r.have;
}

bool GlBackend::painted_held(int key) const
{
    if (key <= 0 || key >= (int)paint_.size() || !paint_[(size_t)key].have)
        return false;
    const PaintRec& r = paint_[(size_t)key];
    return held(key, gpu_painted_id(key, r.e.gen), r.ram);
}

bool GlBackend::painted_fit(int key, int& w, int& h, int64_t& bytes) const
{
    if (key <= 0 || key >= (int)paint_.size() || !paint_[(size_t)key].have)
        return false;
    const PaintRec& r = paint_[(size_t)key];
    GpuSlotSize slot = shape(key);
    w = r.t.w;
    h = r.t.h;
    bytes = (int64_t)(r.px.buf.pix.size() * sizeof r.px.buf.pix[0] + r.px.mask.size() + r.cov.size());
    return r.t.w <= slot.w && r.t.h <= slot.h;
}

bool GlBackend::buf(uint32_t id, uint32_t& layer, uint32_t& version) const
{
    return open_ && table_.buf(id, layer, version);
}

void GlBackend::shot_evict(int key)
{
    if (bound(key))
        evict(key);
}

bool GlBackend::posted_has(int key) const { return std::find(posted_.begin(), posted_.end(), key) != posted_.end(); }

bool GlBackend::warm_has(int key) const
{
    for (const std::vector<uint16_t>& w : warm_)
        if (std::find(w.begin(), w.end(), key) != w.end())
            return true;
    std::vector<uint16_t> ids;
    union_keys(ids);
    return std::find(ids.begin(), ids.end(), key) != ids.end();
}
#endif

bool GlBackend::Src::group(const Frame& f, int i, int end, const FrameSources& fs, Rect area, GlGroup& g) const
{
    return gl->group_source(f, i, end, fs, area, g);
}

bool GlBackend::group_source(const Frame& f, int i, int end, const FrameSources& fs, Rect area, GlGroup& g)
{
    const Op& o = f.ops[i];
    int key = gpu_group_key(o.layer);
    if (!key || !open_ || !frame_group_keyed(o) || end >= f.n || key >= (int)groups_.size())
        return false;
    RetainedOps ro;
    for (int k = i + 1; k < end; k++) {
        ro.n = 0;
        if (f.ops[k].kind == OpKind::Paint || fs.retained(f.ops[k], ro))
            return false;
    }
    if (!table_.bound(key) && !bind(key, 3)) {
        pool_fail_ = true;
        pool_layer_ = o.layer;
        return false;
    }
    GroupRec& gr = groups_[(size_t)key];
    uint32_t lost = p_->gpu_lost_gen();
    if (gr.lost != lost) {
        gr.lost = lost;
        gr.cur = -1;
        gr.whole[0] = gr.whole[1] = false;
    }
    uint32_t slots[Frame::kOps] = {};
    for (int k = i; k <= end; k++) {
        GlSrc ss;
        slots[k - i] = f.ops[k].kind == OpKind::Quad && src_.source(f.ops[k], ss) ? ss.slot : 0;
    }
    bool had = gr.copy && gr.copy->valid;
    bool same = had && frame_group_hash(*gr.copy) == frame_group_hash(f, i, end, fs) &&
                frame_group_same(*gr.copy, f, i, end, fs) &&
                std::equal(slots, slots + (end - i + 1), gr.slots);
    if (!same) {
        Rect d = had ? frame_group_damage(*gr.copy, f, i, end, fs) : area;
        gr.log.add(gr.ver, gr.ver + 1, d);
        gr.ver++;
        if (!gr.copy)
            gr.copy = std::make_unique<GroupCopy>();
        frame_group_copy(f, i, end, fs, *gr.copy);
        std::copy(slots, slots + Frame::kOps, gr.slots);
    }
    bool churn = !same && had && gr.changed;
    gr.changed = !same && had;
    GpuSlotSize slot = shape(key);
    g.s = GlSrc{(uint32_t)key, 0, 0, slot.w, slot.h, 0, 0, 1, slot.opaque ? GlFmt::Opaque : GlFmt::Premul};
    g.key = key;
    g.clear = slot.opaque ? o.rgb : 0;
    if (gr.cur >= 0 && gr.whole[gr.cur] && gr.bver[gr.cur] == gr.ver) {
        g.held = true;
        return true;
    }
    uint32_t done = p_->gpu_done_seq();
    int j = -1;
    for (int k = 0; k < table_.bufs(key) && j < 0; k++)
        if (k != gr.cur && !table_.buf_sampled(key, k, done))
            j = k;
    if (churn || j < 0) {
        g.inline_draw = true;
        return true;
    }
    Rect span;
    int w = area.x1 - area.x0 + 2, h = area.y1 - area.y0 + 2;
    if (gr.whole[j] && gr.log.span(gr.bver[j], gr.ver, span)) {
        Rect b{span.x0 - area.x0, span.y0 - area.y0, span.x1 - area.x0 + 2, span.y1 - area.y0 + 2};
        g.damage = span.empty() ? Rect{} : b.intersect({0, 0, w, h});
    } else {
        g.damage = {0, 0, w, h};
    }
    g.buf = j;
    return true;
}

void GlBackend::group_posted(uint32_t seq)
{
    if (!flat_.used || flat_.key <= 0 || flat_.key >= (int)groups_.size())
        return;
    GroupRec& gr = groups_[(size_t)flat_.key];
    gr.bver[flat_.buf] = gr.ver;
    gr.whole[flat_.buf] = !flat_.stale;
    gr.cur = flat_.buf;
    table_.flat(flat_.key, flat_.buf, seq);
}

bool GlBackend::Src::source(const Op& o, GlSrc& s) const
{
    int snap = 0;
    uint32_t label = 0;
    uint32_t sid = twins->page_snap(o, snap, label);
    if (sid && gl->held(snap, sid, label)) {
        if (!gl->table_.held(snap, sid, label))
            snap = snap_twin(snap);
        s = GlSrc{(uint32_t)snap, 0, 0, gl::kScreenSlotW, gl::kScreenSlotH, -1, -1, 1, GlFmt::Opaque};
        return true;
    }
    if (gl->snap_only_ && twins->page_band(o)) {
        if (!std::exchange(gl->snap_missed_, true))
            fprintf(stderr, "funeos: gl held: a cut frame's page snapshot is gone, the next draws uncut\n");
        s.hold = true;
        return true;
    }
    int pk = gl->painted_key(o.layer), mk = pk ? 0 : gpu_master_key(o.layer);
    if (mk ? !gl->master_source(mk, o, s) : pk ? !gl->painted_source(pk, o, s) : !twins->source(o, s)) {
        int ik = pk || mk ? 0 : gl->id_key(o.layer);
        if (!ik)
            return false;
        GpuKind kind = gpu_key_def(ik).kind;
        if ((kind != GpuKind::Master && kind != GpuKind::Strip) ||
            !(kind == GpuKind::Master ? gl->master_source(ik, o, s) : gl->strip_source(ik, o, s)))
            return false;
    }
    int key = (int)(s.slot & ~(kGpuBandSrc | kGpuHeldSrc));
    if (s.snap && snap_twin(key) != key)
        if (const GpuLayer* l = gl->twins_->twin(o.layer);
            l && gl->table_.held(snap_twin(key), gpu_key((uint16_t)key, *l), l->ver)) {
            key = snap_twin(key);
            s.slot = (uint32_t)key;
        }
    if (int fold = gpu_fold_rows(gl->shape(key))) {
        s.fold = fold;
        s.fmt = GlFmt::Cover;
    }
    if (gl->open_ && !gl->table_.bound(key)) {
        if (gl->lean_) {
            s.hold = true;
            return true;
        }
        Busy b = gl->bind(key, 3, key >= kGpuIdKey0) ? Busy::Bound : gl->busy_bind(key);
        if (b == Busy::Pool) {
            if (key >= kGpuIdKey0)
                gl->say_short(key);
            gl->pool_fail_ = true;
            gl->pool_layer_ = o.layer;
            return false;
        }
        if (b == Busy::Wait) {
            s.hold = true;
            return true;
        }
        gl->resampled_ += gl->recs_[(size_t)key].serial > 0;
        gl->ups_.bindhold++;
        s.hold = true;
    }
    if (pk && s.hold && gpu_key_def(pk).nostale && !gl->nostale_held_) {
        gl->nostale_held_ = true;
        gl->nostale_key_ = pk;
        gl->nostale_ver_ = o.version;
    }
    return true;
}

int GlBackend::Src::pieces(const Op& o, GlSrc* out, int cap) const
{
    int keys[kGlPieces], n = gl->piece_keys(o.layer, keys), hp = n ? gl->shape(keys[0]).h - 2 : 0, m = 0;
    if (!n || hp <= 0 || o.src.empty() || twins->op_key(o))
        return 0;
    int st = 1;
    bool master = gpu_key_def(keys[0]).kind == GpuKind::Master;
    for (int i = 0; i < n && master && st == 1; i++) {
        const GlPanTex& pt = gl->paint_[(size_t)keys[i]].t;
        st = pt.w > 0 ? (int)(pt.sw / pt.w) : 1;
    }
    Rect q{fdiv(o.src.x0, st), fdiv(o.src.y0, st), fdiv(o.src.x1 + st - 1, st), fdiv(o.src.y1 + st - 1, st)};
    for (int b = fdiv(q.y0, hp), last = fdiv(q.y1 - 1, hp); b <= last && m < cap; b++) {
        int key = keys[wrap(b, n)], first = 0;
        const PaintRec& r = gl->paint_[(size_t)key];
        bool mine = r.known && r.band == b;
        Rect v = mine ? r.e.r : Rect{q.x0, b * hp, q.x1, (b + 1) * hp};
        GlSrc& s = out[m++];
        s = GlSrc{(uint32_t)key, 0, 0, v.x1 - v.x0 + 2, v.y1 - v.y0 + 2, (double)(v.x0 - 1) * st,
                  (double)(v.y0 - 1) * st, (double)st,
                  r.e.fmt == PaintedFmt::Cover || o.cut ? GlFmt::Cover : GlFmt::Premul};
        if (int fold = gpu_fold_rows(gl->shape(key))) {
            s.fold = fold;
            s.fmt = GlFmt::Cover;
        }
        s.hold = m == cap && b < last;
        if (gl->open_ && !gl->table_.bound(key)) {
            Busy got = gl->bind(key, 3, true) ? Busy::Bound : gl->busy_bind(key);
            if (got == Busy::Pool) {
                gl->say_short(key);
                gl->pool_fail_ = true;
                gl->pool_layer_ = o.layer;
            } else if (got != Busy::Wait) {
                gl->resampled_ += gl->recs_[(size_t)key].serial > 0;
                gl->ups_.bindhold++;
            }
            s.hold = true;
            continue;
        }
        uint32_t id = gpu_painted_id(key, r.e.gen), ver = master ? r.e.version : o.version;
        bool stands = o.stands && mine && !r.good.empty() && !gl->held(key, id, ver);
        ver = stands ? r.ram : ver;
        int got = mine ? gl->rows(key, id, ver, &first) : -1;
        if (s.hold || !mine || (!gl->held(key, id, ver) && got < 0)) {
            s.hold = true;
        } else if (got >= 0) {
            s.slot |= kGpuBandSrc;
            s.rows = stands ? r.good.y1 : got;
            s.first = stands ? r.good.y0 : first;
        }
    }
    return m;
}

void GlBackend::fit(GpuLayer& l, int key)
{
    GpuSlotSize want = shape(key);
    l.over = l.t.w > want.w || l.t.h > want.h;
    if (l.t.w != l.gw || l.t.h != l.gh || l.t.x0 != l.gx || l.t.y0 != l.gy) {
        l.gen++;
        l.gw = l.t.w;
        l.gh = l.t.h;
        l.gx = l.t.x0;
        l.gy = l.t.y0;
    }
    if (l.over && !l.said && !classes_.empty()) {
        l.said = true;
        fprintf(stderr, "funeos: gl slot overflow, key %d is %dx%d, its class %dx%d\n", key, l.t.w, l.t.h, want.w,
                want.h);
    }
    l.ver++;
    l.rows = 0;
    l.painted = true;
}

void GlBackend::page_up(GpuLayer& l, int64_t& budget, int64_t end, int rows, const std::function<bool()>& stop,
                        int key)
{
    if (end < 0) {
        upload(key, l, budget);
        return;
    }
    const int64_t row = (int64_t)l.t.w * (int64_t)sizeof(uint32_t), part = row * rows;
    int64_t cost = part * 1000000 / kGpuSendRate;
    while (l.rows < l.t.h && budget > 0) {
        int64_t at = prof::mono_ns(), most = std::min({budget, part, row * (l.t.h - l.rows)});
        int64_t fit = cost > 0 ? std::max<int64_t>(end - at, 0) * part / cost / row * row : most;
        int64_t give = std::min(most, fit), was = give;
        if (give < std::min(most, row * kWindowRows) || (stop && stop()))
            break;
        upload(key, l, give);
        if (give == was)
            break;
        budget -= was - give;
        cost = (prof::mono_ns() - at) * part / (was - give);
    }
    budget = std::min(budget, kGpuSendRate * std::max<int64_t>(end - prof::mono_ns(), 0) / 1000000);
}

void GlBackend::owe_rects(int key, uint32_t layer, uint32_t version, std::vector<Rect>& rects)
{
    for (bool more = true; more;) {
        Rect left;
        bool half = spans() && table_.owed_rect(key, layer, version, left);
        auto at = std::remove_if(rects.begin(), rects.end(), [&](const Rect& r) {
            Rect t{r.x0 <= 0 ? 0 : r.x0 + 1, r.y0 <= 0 ? 0 : r.y0 + 1, r.x1 >= kPortraitW ? kPortraitW + 2 : r.x1 + 1,
                   r.y1 >= kPortraitH ? kPortraitH + 2 : r.y1 + 1};
            if (half && t.y1 <= left.y0)
                return false;
            table_.owe(key, layer, version, t);
            return true;
        });
        more = half && at != rects.end();
        rects.erase(at, rects.end());
    }
}

bool GlBackend::page_left(const GpuLayer& l) const
{
    bool near = true;
    return l.rows < l.t.h || (spans() && copy_left(gl::MvB1, near) > 0);
}

bool GlBackend::upload(int key, GpuLayer& l, int64_t& budget, bool both, const SlotDamage* d)
{
    if (!l.painted || l.over || key <= 0)
        return false;
    if (d) {
        uint32_t id = gpu_key((uint16_t)key, l), ver = 0, layer = 0;
        int stride = 0;
        Rect owed;
        bool cur = held(key, id, l.ver);
        both = both && (cur || rows(key, id, l.ver) < 0);
        bool kept = !now(key, &stride, true, &owed, &ver, &layer) || (layer == id && ver == l.ver && owed.empty());
        if (cur && (!both || kept))
            return true;
        int64_t row = (int64_t)l.t.w * (int64_t)sizeof(uint32_t) * (both && !cur ? 2 : 1);
        bool cols = gpu_key_def(key).kind == GpuKind::Master || key == gl::MvB1;
        auto drawn = [&](const auto& o) { return o.first == key && table_.held(key, id, o.second); };
        bool alone = !in_run_ || (key >= kGpuIdKey0 && std::none_of(id_ops_.begin(), id_ops_.end(), drawn));
        GpuWrite w;
        if (budget < row ||
            !write(key, id, l.ver, both && !cur, w, true, d, false, both && cur,
                   alone && cols && !gpu_fold_rows(shape(key)) ? budget : 0))
            return false;
        SpanRows sr = span_rows(w, l.t.w, l.t.h, shape(key), budget, row, cols);
        if constexpr (board::kGlUpSpans == 0)
            if (!sr.done)
                if (SpanRows all = span_rows(w, l.t.w, l.t.h, shape(key), budget + kGpuUpTail, row, cols); all.done)
                    sr = all;
        prof::Scope pc(prof::Copy);
        int64_t up = 0;
        for (int i = 0; i < sr.n; i++) {
            int x0 = cols ? l.v.r.x0 - 1 + sr.x0[i] : l.v.r.x0 - 1, x1 = cols ? l.v.r.x0 - 1 + sr.x1[i] : l.v.r.x1 + 1;
            Rect rows{x0, l.v.r.y0 - 1 + sr.y0[i], x1, l.v.r.y0 - 1 + sr.y0[i] + sr.rows[i]};
            up += gl_pan_write_rect(l.v, !l.opaque, rows, w.px, w.n, w.stride, w.fold, palette(ui_scheme()).bg);
        }
        Rect none, put[2 * kGpuBands];
        int puts = sr.strips(l.t.w, put);
        wrote(key, sr.dirty(l.t.w), sr.done, up, &sr.paid, 0, 0, cur ? &none : nullptr, {put, puts});
        budget -= std::max<int64_t>(up, row);
        return sr.done;
    }
    int h = l.t.h, lim = std::min(h, l.avail);
    if (l.rows >= h)
        return true;
    int64_t row = (int64_t)l.t.w * (int64_t)sizeof(uint32_t) * (both ? 2 : 1);
    if (budget < row || l.rows >= lim)
        return false;
    int n = (int)std::min<int64_t>(lim - l.rows, budget / row);
    if (l.sprite && gpu_fold_rows(shape(key)))
        return false;
    if (int fold = gpu_fold_rows(shape(key))) {
        n = gl_fold_fit(l.rows, lim - l.rows, fold, budget / row);
        if (n <= 0)
            return false;
    }
    GpuWrite w;
    bool grows = key == gl::MvB1 || key == gl::Tile || l.band || (kCopyClasses > 0 && table_.first_copies(key));
    if (!write(key, gpu_key((uint16_t)key, l), l.ver, both, w, grows))
        return false;
    uint32_t serial = recs_[(size_t)key].serial;
    serial_misses_ += l.rows > 0 && l.serial != serial;
    l.serial = serial;
    prof::Scope pc(prof::Copy);
    int64_t up = 0;
    if (l.sprite) {
        for (int j = 0; j < w.n; j++)
            up += sprite_rows(*l.sprite, l.rows, l.rows + n, w.px[j], w.stride);
    } else {
        Rect rows{l.v.r.x0 - 1, l.v.r.y0 - 1 + l.rows, l.v.r.x1 + 1, l.v.r.y0 - 1 + l.rows + n};
        up = gl_pan_write_rect(l.v, !l.opaque, rows, w.px, w.n, w.stride, w.fold, palette(ui_scheme()).bg);
    }
    l.rows += n;
    GpuSlotSize slot = shape(key);
    Rect paid = l.rows >= h ? Rect{0, 0, slot.w, slot.h} : Rect{0, l.rows - n, slot.w, l.rows};
    Rect put{0, l.rows - n, l.t.w, l.rows};
    wrote(key, put, l.rows >= h, up, &paid, 0, 0, nullptr, {&put, 1});
    budget -= std::max<int64_t>(up, row);
    return l.rows >= h;
}

void GlBackend::flats_lost()
{
    p_->gpu_flats_lost(flats_);
    for (uint32_t id : flats_) {
        int key = buf_key(id), j = -1;
        for (int k = 0; k < table_.bufs(key); k++)
            j = table_.buf_id(key, k) == id ? k : j;
        table_.drop(key, j);
        if (key > 0 && key < (int)master_.size())
            master_[(size_t)key].known = false;
        if (j >= 0 && key < (int)groups_.size()) {
            GroupRec& g = groups_[(size_t)key];
            g.whole[j] = false;
            g.cur = g.cur == j ? -1 : g.cur;
        }
    }
}

bool GlBackend::master_read(uint16_t layer, SlotRead& out)
{
    out = SlotRead{};
    int key = master_key(layer), j = key > 0 ? table_.cur(key) : -1;
    const MasterRec* m = key > 0 && key < (int)master_.size() ? &master_[(size_t)key] : nullptr;
    if (!open_ || !up())
        out.why = "gl not up";
    else if (!m || !m->known || j < 0 || !held(key, gpu_key((uint16_t)key, m->l), m->l.ver))
        out.why = "not whole";
    if (out.why)
        return false;
    out.version = out.from = m->l.ver;
    return read_buf(key, j, m->l.t, out);
}

GlPanTex GlBackend::master_tex(uint16_t layer) const
{
    int key = master_key(layer);
    bool known = key > 0 && key < (int)master_.size() && master_[(size_t)key].known;
    return known ? master_[(size_t)key].l.t : GlPanTex{};
}

bool GlBackend::master_held(uint16_t layer) const
{
    int key = master_key(layer);
    if (key <= 0 || key >= (int)master_.size())
        return false;
    const MasterRec& m = master_[(size_t)key];
    return m.known && held(key, gpu_key((uint16_t)key, m.l), m.l.ver);
}

bool GlBackend::read_buf(int key, int j, const GlPanTex& t, SlotRead& out)
{
    int stride = 0;
    out.w = t.w;
    out.h = t.h;
    out.twin = j;
    uint32_t lost = p_->gpu_lost_gen();
    const uint32_t* px = table_.now(key, &stride, false, nullptr, nullptr, nullptr, nullptr);
    if (px) {
        for (int k = 0; k < 100 && table_.buf_sampled(key, j, p_->gpu_done_seq()); k++)
            usleep(2000);
        if (table_.buf_sampled(key, j, p_->gpu_done_seq())) {
            out.why = "busy";
        } else {
            out.px.resize((size_t)t.w * t.h);
            for (int y = 0; y < t.h; y++)
                std::copy_n(px + (size_t)y * stride, t.w, out.px.data() + (size_t)y * t.w);
        }
    } else if constexpr (glproto::kReadback) {
        out.why = p_->gpu_slot_read(key, j, t.w, t.h, out.px);
    } else {
        out.why = "no mapping";
    }
    out.seq = p_->gpu_done_seq();
    if (!out.why && (p_->gpu_lost_gen() != lost || table_.cur(key) != j))
        out.why = "torn";
    return !out.why;
}

bool GlBackend::painted_source(int key, const Op& o, GlSrc& s) const
{
    bool by_id = key >= kGpuIdKey0;
    if (key >= (int)paint_.size() || (!by_id && !paint_[(size_t)key].known))
        return false;
    const PaintRec& r = paint_[(size_t)key];
    auto said = [&](const char* how) {
        if (!by_id || !log_info_on())
            return;
        uint16_t l = layer_of(key);
        if (l < kQpPage0 || l >= kQpPage0 + kQpPageIds)
            return;
        QpSaid& q = qp_said_[l - kQpPage0];
        if (q.ver == o.version && q.stand == o.stand && q.newest == r.e.version && q.how == how)
            return;
        q = {o.version, o.stand, r.e.version, how};
        log_info("funeos: gl qp page %d layer %u ver %u newest %u stand %u: %s\n", (int)r.e.gen - 1, (unsigned)l,
                 o.version, r.e.version, o.stand, how);
    };
    if (!r.known) {
        s = GlSrc{(uint32_t)key};
        s.hold = true;
        said("unknown");
        return true;
    }
    const HoldRec* h = hold_of(key, o.version);
    const PaintedExt& e = h ? h->e : r.e;
    Rect v = e.r;
    s = GlSrc{(uint32_t)key, 0, 0, v.x1 - v.x0 + 2, v.y1 - v.y0 + 2, v.x0 - 1.0 - o.ox, v.y0 - 1.0 - o.oy, 1,
              e.fmt == PaintedFmt::Cover || o.cut ? GlFmt::Cover : e.opaque || o.solid ? GlFmt::Opaque : GlFmt::Premul};
    s.luma = o.luma;
    uint32_t id = gpu_painted_id(key, e.gen);
    Draw d = draw_of(key, o.version, o.stand);
    static_assert(std::size(kDrawNames) == (size_t)Draw::Hold + 1, "a log name for every draw kind");
    said(kDrawNames[(int)d]);
    bool via_pin = d == Draw::Pinned;
    if (via_pin) {
        s.slot |= kGpuHeldSrc;
    } else if (d == Draw::Stand) {
        stand_used_ = true;
    } else if (d != Draw::Cur) {
        if (by_id && o.stand && held(key, id, o.stand))
            stand_expired(key, o);
        s.stale = d == Draw::Stale;
        s.hold = !s.stale;
    }
    if (!s.hold)
        table_.ground_of(key, s.slot, s.gx, s.gnd);
    uint16_t layer = layer_of(key);
    if (s.stale || s.hold ||
        !(layer == kNpRest || layer == kTailNpRest1 || layer == kNpText0 || layer == kNpText0 + 1 || layer == kNpGlow))
        return true;
    s.inked = layer != kNpGlow;
    if (via_pin) {
        s.bins = (int)h->ink.size();
        s.ink = s.bins ? h->ink.data() : nullptr;
    } else {
        s.ink = ink(key, s.bins);
    }
    return true;
}

GlBackend::Draw GlBackend::draw_of(int key, uint32_t version, uint32_t stand) const
{
    const PaintRec& r = paint_[(size_t)key];
    if (!r.known)
        return Draw::Hold;
    bool by_id = key >= kGpuIdKey0;
    const HoldRec* h = hold_of(key, version);
    uint32_t id = gpu_painted_id(key, (h ? h->e : r.e).gen);
    if (h && open_ && p_->gpu_up() && table_.held_src(key, id, version))
        return Draw::Pinned;
    if (held(key, id, version))
        return Draw::Cur;
    if (by_id && stand && held(key, id, stand) && stand_live(key))
        return Draw::Stand;
    return !by_id && !gpu_key_def(key).nostale && whole(key, id) ? Draw::Stale : Draw::Hold;
}

bool GlBackend::stand_live(int key) const { return in_sets(layer_of(key)) && stand_idle_ < kStandTicks; }

void GlBackend::stand_expired(int key, const Op& o) const
{
    if (!in_sets(layer_of(key)) || stand_idle_ < kStandTicks)
        return;
    stand_on_ = false;
    if (!std::exchange(stand_said_, true))
        fprintf(stderr, "funeos: gl stand-in: layer %u at %u holds, its stand-in %u, no band rows in %u ticks\n",
                (unsigned)o.layer, o.version, o.stand, stand_idle_);
}

void GlBackend::stand_reset()
{
    stand_idle_ = 0;
    stand_said_ = false;
}

void GlBackend::take_ext(PaintRec& r, const PaintedExt& e)
{
    if (r.e.version != e.version)
        stand_reset();
    r.e = e;
    r.known = true;
}

bool GlBackend::strip_source(int key, const Op& o, GlSrc& s) const
{
    if (key >= (int)paint_.size())
        return false;
    const PaintRec& r = paint_[(size_t)key];
    s = GlSrc{(uint32_t)key, 1, 1, 1, r.e.r.y1 - r.e.r.y0, 0, 0, 1, GlFmt::Opaque};
    s.move = true;
    s.flat = r.flat;
    s.hold = o.kind != OpKind::Strip || !r.known || !held(key, gpu_painted_id(key, r.e.gen), o.version);
    return true;
}

bool GlBackend::master_source(int key, const Op& o, GlSrc& s) const
{
    if (key >= (int)master_.size())
        return false;
    const MasterRec& m = master_[(size_t)key];
    if constexpr (board::kGlUpSpans > 0)
        if (mix_flat_src(key, m, o, s))
            return true;
    bool fits = m.known && !m.l.over, cur = fits && held(key, gpu_key((uint16_t)key, m.l), o.version);
    bool stale = !cur && fits && m.stale_ok && whole(key, gpu_key((uint16_t)key, m.l));
    if (!cur && !stale) {
        s = GlSrc{(uint32_t)key};
        s.hold = true;
        return true;
    }
    const GpuLayer& l = m.l;
    if (gpu_half(key))
        s = GlSrc{(uint32_t)key, 0, 0, kGpuPackW, kGpuPackH, (double)l.ox, (double)l.oy, 2, GlFmt::Opaque};
    else if (o.kind == OpKind::Strip)
        s = GlSrc{(uint32_t)key, 1, 1, 1, l.t.h - 2, 0, 0, 1, l.opaque ? GlFmt::Opaque : GlFmt::Premul};
    else {
        GlFmt f = !l.opaque ? GlFmt::Premul : m.cover ? GlFmt::CoverG : GlFmt::Opaque;
        s = GlSrc{(uint32_t)key, 0, 0, l.t.w, l.t.h, (double)(l.t.x0 + l.ox), (double)(l.t.y0 + l.oy),
                  l.t.w > 0 ? l.t.sw / l.t.w : 1, f};
    }
    s.stale = stale;
    s.move = m.move;
    s.luma = o.luma;
    if (!l.opaque && !stale)
        s.ink = ink(key, s.bins);
    return true;
}

int GlBackend::pack_rows(uint16_t layer, uint32_t version) const
{
    int key = id_key(layer);
    if (!key || gpu_key_def(key).kind != GpuKind::Master || !master_[(size_t)key].known || master_[(size_t)key].l.over)
        return 0;
    const GpuLayer& l = master_[(size_t)key].l;
    uint32_t id = gpu_key((uint16_t)key, l);
    return held(key, id, version) ? l.t.h : std::max(rows(key, id, version), 0);
}

bool GlBackend::pack_source(uint16_t layer, const Op& o, GlSrc& s) const
{
    int key = id_key(layer), n = pack_rows(layer, o.version);
    if (!key)
        return false;
    const GpuLayer& l = master_[(size_t)key].l;
    s = GlSrc{(uint32_t)key, 0, 0, l.t.w, l.t.h, (double)l.t.x0, (double)l.t.y0, 1, GlFmt::Premul};
    if (n > 0 && n < l.t.h) {
        s.slot |= kGpuBandSrc;
        s.rows = n;
    }
    s.hold = n <= 0;
    return true;
}

bool GlBackend::mix_flatten(int key, MasterRec& m, uint32_t version)
{
    GpuMix r;
    int fk = key;
    if constexpr (board::kGlUpSpans > 0) {
        fk = kGpuNpMixFlatKey;
        if (mix_flat_holds(version))
            return true;
    }
    if (!twins_ || !twins_->mix_recipe(version, r) || r.n < 1 || !up() || !bind(fk, 2))
        return false;
    GlFrameCmd c;
    c.damage = GlRect{0, 0, kGpuPackW, kGpuPackH};
    c.count = 1;
    GlDraw& d = c.draws[0];
    d.op = GlOp::Mix;
    d.fmt = GlFmt::Opaque;
    d.blend = GlBlend::Copy;
    d.color = r.fill & 0xFFFFFF;
    d.clip = c.damage;
    gl_rect(d.m, 0, 0, kGpuPackW, kGpuPackH, kGpuPackW, kGpuPackH);
    for (int k = 0; k < kGlSrcs; k++) {
        int j = k < r.n ? k : 0, src = gpu_master_key(r.layer[j]);
        if (!src || !gpu_half(src) || src >= (int)master_.size())
            return false;
        bool self = src == key;
        if constexpr (board::kGlUpSpans > 0)
            if (self && mix_flat_holds(r.ver[j])) {
                src = fk;
                self = false;
            }
        const MasterRec& s = master_[(size_t)src];
        if (!s.known || (self ? s.prev_ver : s.ver) != r.ver[j] ||
            !held(src, gpu_key((uint16_t)src, s.l), self ? s.prev_lver : s.l.ver))
            return false;
        d.src[k] = (uint32_t)src;
        d.sub[k] = GlRect{0, 0, kGpuPackW, kGpuPackH};
        d.sa[k] = k < r.n ? (uint32_t)std::clamp(r.a[k], 0, 256) : 0;
    }
    uint32_t done = p_->gpu_done_seq(), seq = 0;
    int j = -1;
    for (int b = 0; b < table_.bufs(fk) && j < 0; b++)
        if (!table_.buf_sampled(fk, b, done) && p_->gpu_flatten(c, fk, b, seq) == GpuPost::Posted)
            j = b;
    if (j < 0)
        return false;
    pass_note(seq, "mix", fk);
    if constexpr (board::kGlUpSpans > 0) {
        mix_flat_mark(m, version, j, seq);
        return true;
    }
    m.l.painted = true;
    m.l.rows = m.l.t.h;
    table_.flat(key, j, seq, gpu_key((uint16_t)key, m.l), m.l.ver);
    return true;
}

bool GlBackend::upload_half(int key, const LayerRef& r, MasterRec& m, int64_t& budget)
{
    GpuLayer& l = m.l;
    if (!l.painted || l.over)
        return false;
    if (l.rows >= l.t.h)
        return true;
    int64_t row = (int64_t)kGpuPackW * (int64_t)sizeof(uint32_t);
    if (budget < row)
        return false;
    int n = (int)std::min<int64_t>(l.t.h - l.rows, budget / row);
    GpuWrite w;
    if (!write(key, gpu_key((uint16_t)key, l), l.ver, false, w))
        return false;
    prof::Scope pc(prof::Copy);
    int hh = (r.s.h + 1) / 2;
    const bool twice = r.s.w == 2 * kGpuPackW && r.s.h == 2 * kGpuPackH;
    for (int y = l.rows; twice && y < l.rows + n; y++)
        halve(w.px[0] + (size_t)y * w.stride, r.s.row(2 * y), r.s.row(2 * y + 1), r.s.w);
    for (int y0 = l.rows, y1 = y0; !twice && y0 < l.rows + n; y0 = y1) {
        y1 = std::min(y0 + kGpuHalfBand, l.rows + n);
        int s0 = std::min(y0, hh - 1), s1 = std::clamp(y1, s0 + 1, hh);
        mip_build(r.s, nullptr, Rect{0, 2 * s0, r.s.w, 2 * s1}, tok::key_layer, half_);
        MipViewT<X888> v = mip_view(half_);
        for (int y = y0; y < y1; y++) {
            uint32_t* d = w.px[0] + (size_t)y * w.stride;
            for (int x = 0; x < kGpuPackW; x++) {
                int i = std::clamp(x, v.r.x0, v.r.x1 - 1), j = std::clamp(y, v.r.y0, v.r.y1 - 1);
                d[x] = 0xFF000000u | (v.v[(size_t)(j - v.oy) * v.stride + (size_t)(i - v.ox)] & 0xFFFFFF);
            }
        }
    }
    int64_t up = (int64_t)n * row;
    l.rows += n;
    wrote(key, {0, l.rows - n, kGpuPackW, l.rows}, l.rows >= l.t.h, up);
    budget -= up;
    return l.rows >= l.t.h;
}

void GlBackend::master_fit(int key, const LayerRef& r, uint32_t version)
{
    MasterRec& m = master_[(size_t)key];
    m.prev_ver = m.ver;
    m.prev_lver = m.l.ver;
    const MipView* mv = mip_level(r);
    m.l.v = mv ? *mv : master_view(r);
    m.l.t = gl_pan_geom(m.l.v);
    if (gpu_half(key)) {
        m.l.t = GlPanTex{};
        m.l.t.w = kGpuPackW;
        m.l.t.h = kGpuPackH;
        m.l.t.sw = kPortraitW;
        m.l.t.sh = kPortraitH;
    }
    m.l.ox = r.ox;
    m.l.oy = r.oy;
    m.l.opaque = !mv && opaque_bytes(r);
    m.cover = maskless_cover(r);
    fit(m.l, key);
    m.ver = m.l.ver = version;
    m.known = true;
}

void GlBackend::master_sync(int key, const LayerRef& r, uint32_t version)
{
    MasterRec& m = master_[(size_t)key];
    const MipView* mv = mip_level(r);
    bool opaque = !mv && opaque_bytes(r);
    if (gpu_half(key)) {
        bool relabel = m.known && m.l.opaque != opaque;
        if (!m.known || m.ver != version || relabel) {
            master_fit(key, r, version);
            m.l.gen += relabel;
        }
    } else {
        MipView v = mv ? *mv : master_view(r);
        GlPanTex t = gl_pan_geom(v);
        bool relabel = !mv && m.known && opaque != m.l.opaque;
        if (!m.known || relabel || t.w != m.l.t.w || t.h != m.l.t.h || t.x0 != m.l.t.x0 || t.y0 != m.l.t.y0) {
            master_fit(key, r, version);
            m.l.gen += relabel;
        } else {
            m.l.v = v;
            m.ver = m.l.ver = version;
        }
    }
    m.l.ox = r.ox;
    m.l.oy = r.oy;
    m.cover = maskless_cover(r);
    m.stale_ok = r.stale_ok;
    m.stale_start = r.stale_start;
    m.move = r.move;
}

bool GlBackend::master_owes(int key, const FrameSources& src, bool follow) const
{
    const MasterRec& m = master_[(size_t)key];
    LayerRef r;
    if constexpr (board::kGlUpSpans > 0)
        if (key == gl::NpMix && mix_flat_holds(m.ver))
            return false;
    if (int keys[kGlPieces], n = gpu_key_def(key).piece ? piece_keys(layer_of(key), keys) : 0; n > 0)
        return keys[0] == key && src.layer(layer_of(key), r) && layer_px(r) && r.bind != LayerBind::None &&
               !pieces_whole(keys, n, r.gen, {}, &r);
    if (!src.layer(layer_of(key), r) || !layer_px(r) || unbound(key, r) || m.l.over)
        return false;
    bool at = m.known && m.ver == r.gen, held_at = at && held(key, gpu_key((uint16_t)key, m.l), m.l.ver);
    return follow ? !held_at : at && !held_at;
}

void GlBackend::strips(const Frame& f, const FrameSources& src, int64_t& budget)
{
    if (!open_)
        return;
    for (int i = 0; i < f.n; i++) {
        const Op& o = f.ops[i];
        PaintedExt e;
        if (int k = o.kind == OpKind::Strip ? id_key(o.layer) : 0;
            k && src.extent(o.layer, e) && e.version == o.version)
            strip_put(k, o.layer, e, src, budget);
    }
}

bool GlBackend::strip_rest(const FrameSources& src, uint16_t layer, int64_t& budget)
{
    if (!up())
        return false;
    PaintedExt e;
    int k = id_ask(layer, src);
    if (k <= 0 || !src.extent(layer, e) || !bind(k, 2, true))
        return false;
    strip_put(k, layer, e, src, budget);
    return true;
}

void GlBackend::strip_put(int k, uint16_t layer, const PaintedExt& e, const FrameSources& src, int64_t& budget)
{
    if (gpu_key_def(k).kind != GpuKind::Strip || e.bind != PaintedBind::Strip || e.r.empty())
        return;
    PaintRec& r = paint_[(size_t)k];
    uint32_t id = gpu_painted_id(k, e.gen);
    int rows = e.r.y1 - e.r.y0, h = rows + 2;
    int64_t bytes = (int64_t)3 * h * (int64_t)sizeof(uint32_t);
    if (held(k, id, e.version) || (board::kGlUpSpans > 0 && budget < bytes))
        return;
    std::vector<uint32_t>& col = strip_col_;
    col.resize((size_t)h);
    bool answered = true, opaque = true, flat = true;
    for (int y = 0; y < h && opaque; y++) {
        uint32_t rgb = 0;
        int a = 0;
        answered = src.strip(layer, std::clamp(y - 1, 0, rows - 1), rgb, a);
        opaque = answered && a >= 256;
        col[(size_t)y] = 0xFF000000u | (rgb & 0xFFFFFF);
        flat = flat && col[(size_t)y] == col[0];
    }
    if (!opaque) {
        if (!std::exchange(r.said, true))
            fprintf(stderr, "funeos: gl strip layer %u has a row %s\n", (unsigned)layer,
                    answered ? "that is not opaque" : "its source does not answer");
        return;
    }
    GpuWrite w;
    if (!write(k, id, e.version, false, w))
        return;
    for (int j = 0; j < w.n; j++)
        for (int y = 0; y < h; y++)
            std::fill_n(w.px[j] + (size_t)y * w.stride, 3, col[(size_t)y]);
    r.e = e;
    r.known = true;
    r.flat = flat ? (int)(col[0] & 0xFFFFFF) : -1;
    int64_t up = (int64_t)w.n * bytes;
    wrote(k, {0, 0, 3, h}, true, up);
    budget -= up;
}

void GlBackend::masters(const Frame& f, const FrameSources& src, int64_t& budget, bool parts)
{
    if (!open_ || master_.empty())
        return;
    pack_hint_ = 0;
    int done[kGpuKeys + 1];
    int n = 0;
    const Op* level1 = nullptr;
    auto put = [&](const Op& o, int i) {
        int key = o.kind == OpKind::Quad || o.kind == OpKind::Strip ? master_key(o.layer) : 0;
        if (!key || std::find(done, done + n, key) != done + n)
            return;
        done[n++] = key;
        if (gpu_key_def(key).piece) {
            level1 = twins_->op_key(o) ? level1 : &o;
            return;
        }
        LayerRef r;
        if (!src.layer(o.layer, r) || !layer_px(r) || unbound(key, r))
            return;
        MasterRec& m = master_[(size_t)key];
        master_sync(key, r, r.gen);
        if (gpu_key_def(key).packed && !table_.bound(key))
            for (int j = 0; j + 1 < n; j++)
                if (gpu_key_def(done[j]).packed && table_.bound(done[j])) {
                    pack_hint_ = done[j];
                    break;
                }
        if ((key == gl::NpMix && m.l.rows < m.l.t.h && mix_flatten(key, m, o.version)) ||
            (budget <= 0 && named_end_ < 0))
            return;
        bool half = gpu_half(key);
        auto send = [&](int64_t& part) {
            if (half)
                return upload_half(key, r, m, part);
            MasterSpan ms = master_span(src, o.layer, m.l);
            SlotDamage d = ms.damage();
            return upload(key, m.l, part, false, &d);
        };
        auto holds = [&](const Op& q) { return q.layer == o.layer && q.version == m.l.ver && op_shown(q); };
        bool done = budget > 0 && send(budget);
        if (!done && named_end_ >= 0 && (holds(o) || std::any_of(f.ops + i, f.ops + f.n, holds)) &&
            (strict_ || !m.stale_ok || !whole(key, gpu_key((uint16_t)key, m.l))))
            by_clock((int64_t)(half ? kGpuPackW : m.l.t.w) * (int64_t)sizeof(uint32_t), send, half);
        if (!half)
            master_ink(key);
    };
    RetainedOps ro;
    for (int i = 0; i < f.n; i++) {
        ro.n = 0;
        if (!src.retained(f.ops[i], ro) && !parts)
            put(f.ops[i], i);
        for (int k = 0; k < ro.n; k++)
            put(ro.ops[k], i);
    }
    if (level1) {
        uint64_t at = table_.upload();
        int64_t own = INT64_MAX;
        master_pieces(src, level1->layer, level1->src, own);
        budget -= (int64_t)(table_.upload() - at);
    }
}

bool GlBackend::master_ext(int key, const LayerRef& r, Rect view)
{
    const MipView* v = mip_level(r);
    if (!v || !v->v)
        return false;
    const MipView* b = mip_part(r);
    PaintedExt e;
    e.r = b ? v->r.unite(b->r) : v->r;
    e.version = e.gen = r.gen;
    e.bind = PaintedBind::Band;
    e.pieces = true;
    if (!piece_ext(key, e, view, &r))
        return false;
    paint_[(size_t)key].t = gl_pan_geom(*v);
    return true;
}

void GlBackend::master_pieces(const FrameSources& src, uint16_t layer, Rect at, int64_t& budget)
{
    LayerRef r;
    int keys[kGlPieces], n = piece_keys(layer, keys);
    const MipView* v = n && src.layer(layer, r) && r.bind != LayerBind::None ? mip_level(r) : nullptr;
    if (!v || !v->v)
        return;
    int st = 1 << v->shift;
    Rect view = at.empty() ? Rect{}
                           : Rect{fdiv(at.x0, st), fdiv(at.y0, st), fdiv(at.x1 + st - 1, st), fdiv(at.y1 + st - 1, st)};
    for (int i = 0; i < n; i++)
        master_ext(keys[i], r, view);
    std::stable_partition(keys, keys + n, [&](int key) {
        const PaintRec& q = paint_[(size_t)key];
        return q.known && q.e.r.y0 < q.view.y1 && q.view.y0 < q.e.r.y1;
    });
    int64_t left = INT64_MAX;
    for (int i = 0; i < n && budget > 0; i++)
        paint_band(keys[i], paint_[(size_t)keys[i]], src, budget, left, true);
}

void GlBackend::master_ink(int key)
{
    const MasterRec& m = master_[(size_t)key];
    if (m.known && !m.l.opaque && !gpu_fold_rows(shape(key)))
        ink_scan(key, m.l.v, {}, gpu_key((uint16_t)key, m.l), m.l.ver);
}

void GlBackend::master_warm(const FrameSources& src, uint16_t layer, uint32_t version, int64_t& budget, bool both)
{
    int key = master_key(layer);
    LayerRef r;
    if (!open_ || !key || key >= (int)master_.size() || budget <= 0 || !src.layer(layer, r) || !layer_px(r) ||
        unbound(key, r))
        return;
    MasterRec& m = master_[(size_t)key];
    master_sync(key, r, version);
    int64_t row = (int64_t)shape(key).w * (int64_t)sizeof(uint32_t),
            chunk = row * (gpu_half(key) ? kGpuHalfBand : kGpuPageBand);
    auto next = [&](int64_t copy) -> int64_t {
        if (warm_late(budget, 0, copy))
            return 0;
        return sized_ ? window_part(std::min(budget, chunk), row) : warm_end_ < 0 ? budget : std::min(budget, chunk);
    };
    int64_t part = next(0);
    if (part <= 0)
        return;
    MasterSpan ms = master_span(src, layer, m.l);
    SlotDamage d = ms.damage();
    TickRate rate = copy_rate_[0];
    while (part > 0) {
        int64_t was = part;
        int64_t t0 = warm_end_ < 0 ? 0 : prof::mono_ns();
        uint64_t at = table_.upload();
        bool done = gpu_half(key) ? upload_half(key, r, m, part) : upload(key, m.l, part, both, &d);
        budget -= was - part;
        int64_t sent = (int64_t)(table_.upload() - at);
        if (warm_end_ >= 0 && sent > 0) {
            copy_rate_[0].ns = prof::mono_ns() - t0;
            copy_rate_[0].b = sent;
        }
        part = warm_end_ >= 0 && sent > 0 && !done && budget > 0 ? next(sized_ ? 0 : std::min(budget, chunk)) : 0;
    }
    if (gpu_half(key))
        copy_rate_[0] = rate;
    master_ink(key);
}

void GlBackend::ahead_open(const uint16_t* layers, int n, bool on, bool issue)
{
    if constexpr (kCopyClasses > 0) {
        for (int i = 0; i < n; i++) {
            int keys[kGlPieces], np = piece_keys(layers[i], keys);
            if (int key = np ? 0 : set_key(layers[i]))
                keys[np++] = key;
            for (int j = 0; j < np; j++)
                table_.ahead_open(keys[j], on);
        }
        if (on && issue) {
            issue_on_ = log_frames_on();
            issue_go_ = false;
            issue_np_ = 4;
        }
    } else {
        (void)layers;
        (void)n;
        (void)on;
        (void)issue;
    }
}

void GlBackend::masters_ahead(const FrameSources& src, int64_t& budget)
{
    for (int key = 1; key < (int)master_.size() && budget > 0; key++) {
        MasterRec& m = master_[(size_t)key];
        LayerRef r;
        if (!master_owes(key, src, false) || !src.layer(layer_of(key), r))
            continue;
        if (warm_end_ >= 0) {
            master_warm(src, layer_of(key), r.gen, budget);
            continue;
        }
        master_sync(key, r, r.gen);
        if (gpu_half(key)) {
            upload_half(key, r, m, budget);
            continue;
        }
        MasterSpan ms = master_span(src, layer_of(key), m.l);
        SlotDamage d = ms.damage();
        upload(key, m.l, budget, false, &d);
        master_ink(key);
    }
}

bool GlBackend::masters_owed(const FrameSources& src) const
{
    for (int key = 1; key < (int)master_.size(); key++)
        if (master_owes(key, src, false))
            return true;
    return false;
}

bool GlBackend::master_whole(const FrameSources& src, uint16_t layer, uint32_t version) const
{
    int key = master_key(layer);
    LayerRef r;
    if (!open_ || !key || key >= (int)master_.size() || !src.layer(layer, r) || !layer_px(r))
        return true;
    if constexpr (board::kGlUpSpans > 0)
        if (key == gl::NpMix && mix_flat_holds(version))
            return true;
    return held(key, gpu_key((uint16_t)key, master_[(size_t)key].l), version);
}

bool GlBackend::rest_post(int slot, uint32_t layer, uint32_t version, bool slim, const Rect* rows)
{
    if constexpr (kCopyClasses > 0) {
        if (!p_ || !open_ || p_->gpu_off() || (posted_seq_ && (int32_t)(p_->gpu_done_seq() - posted_seq_) < 0) ||
            !p_->gpu_flats_idle())
            return false;
        for (size_t i = 0; i < pool_.size(); i++)
            if (pool_cls_[i] == kClsCopy) {
                if (!p_->gpu_rest_copy(pool_[i].id, slot, layer, version, slim, rows))
                    return false;
                pass_note(p_->last_flat_seq(), "rest copy", slot);
                return true;
            }
    } else {
        (void)slot;
        (void)layer;
        (void)version;
        (void)slim;
        (void)rows;
    }
    return false;
}

void GlBackend::edge_end(const char* why)
{
    if (!std::exchange(edge_, false) || !edge_holds_)
        return;
    issue_go_ = issue_on_;
    log_info("funeos: gl edge %s %s: %d copies in %d holds\n", edge_label_, why, edge_copies_, edge_holds_);
}

int GlBackend::master_copy_slot(const FrameSources& src, uint16_t layer, uint32_t version, uint32_t& id) const
{
    int key = master_key(layer);
    LayerRef r;
    if (!open_ || !key || key >= (int)master_.size() || !src.layer(layer, r) || !layer_px(r))
        return 0;
    id = gpu_key((uint16_t)key, master_[(size_t)key].l);
    for (int k : {key, snap_twin(key)})
        if (table_.copy_owed(k, id, version))
            return k;
    return 0;
}

bool GlBackend::master_owed(const FrameSources& src, uint16_t layer, uint32_t version) const
{
    int key = master_key(layer);
    LayerRef r;
    if (!open_ || !p_ || !p_->gpu_up() || p_->gpu_off() || !key || key >= (int)master_.size() ||
        !src.layer(layer, r) || !layer_px(r) || unbound(key, r))
        return false;
    uint32_t id = 0;
    return !master_whole(src, layer, version) || master_copy_slot(src, layer, version, id) != 0;
}

bool GlBackend::master_copy(const FrameSources& src, uint16_t layer, uint32_t version, bool slim)
{
    uint32_t id = 0;
    int k = master_copy_slot(src, layer, version, id);
    return k && rest_post(k, id, version, slim);
}

bool GlBackend::master_copy(const FrameSources& src, uint16_t layer, uint32_t version, Rect rows)
{
    uint32_t id = 0;
    int k = master_copy_slot(src, layer, version, id);
    const Rect own = k ? key_part(master_key(layer), rows) : Rect{};
    return !own.empty() && rest_post(k, id, version, false, &own);
}

bool GlBackend::master_copying(const FrameSources& src, uint16_t layer, uint32_t version) const
{
    uint32_t id = 0;
    return kCopyClasses > 0 && master_copy_slot(src, layer, version, id) != 0;
}

void GlBackend::late_copies(const uint16_t* layers, int n)
{
    if constexpr (kCopyClasses > 0) {
        for (int key : late_keys_)
            table_.late_copy(key, false);
        late_keys_ = {};
        for (int i = 0; i < std::min(n, (int)late_keys_.size()); i++) {
            late_keys_[(size_t)i] = set_key(layers[i]);
            table_.late_copy(late_keys_[(size_t)i], true);
        }
    } else {
        (void)layers;
        (void)n;
    }
}

bool GlBackend::pieces_rows(const FrameSources& src, uint16_t layer, Rect at) const
{
    if (!gpu_on())
        return true;
    LayerRef r;
    int keys[kGlPieces], n = open_ ? piece_keys(layer, keys) : 0;
    const MipView* v = n && src.layer(layer, r) && r.bind != LayerBind::None ? mip_level(r) : nullptr;
    if (!v || !v->v)
        return false;
    int st = 1 << v->shift;
    return pieces_whole(keys, n, r.gen, Rect{0, fdiv(at.y0, st), 1, fdiv(at.y1 + st - 1, st)}, &r);
}

bool GlBackend::copy_owed(uint16_t layer, uint32_t version) const
{
    if constexpr (board::kGlUpSpans > 0)
        if (int word = gpu_master_key(layer)) {
            bool near = true;
            copy_left(word, near);
            return open_ && p_->gpu_up() && !cpu_run() && !(near && layer_whole(layer, version));
        }
    int key = kCopyClasses > 0 && open_ ? painted_key(layer) : 0;
    return key > 0 && key < (int)paint_.size() && paint_[(size_t)key].known &&
           table_.copy_owed(key, gpu_painted_id(key, paint_[(size_t)key].e.gen), version);
}

bool GlBackend::layer_rows(uint16_t layer, uint32_t version, int y0, int y1) const
{
    if (!gpu_on() || layer_whole(layer, version))
        return true;
    int key = painted_key(layer), first = 0;
    if (key <= 0 || key >= (int)paint_.size() || !paint_[(size_t)key].known)
        return false;
    int done = rows(key, gpu_painted_id(key, paint_[(size_t)key].e.gen), version, &first);
    return first <= y0 && done >= y1 + 2;
}

void GlBackend::page_copy(uint16_t layer, uint32_t version)
{
    if (int key = painted_key(layer); copy_owed(layer, version))
        rest_post(key, gpu_painted_id(key, paint_[(size_t)key].e.gen), version);
}

void GlBackend::paint_scratch(int key, PaintRec& r, const FrameSources& src, int64_t& budget, int64_t& left,
                              bool lead)
{
    const PaintedExt& e = r.e;
    uint32_t id = gpu_painted_id(key, e.gen);
    if (held(key, id, e.version) || (table_.pinned(key) && table_.bufs(key) == 1))
        return;
    int w = e.r.x1 - e.r.x0, h = e.r.y1 - e.r.y0;
    int64_t bytes = (int64_t)w * h * (int64_t)sizeof(uint32_t), up_bytes = (int64_t)(w + 2) * (h + 2) * 4;
    GpuSlotSize slot = shape(key);
    if (w + 2 > slot.w || h + 2 > slot.h) {
        if (!std::exchange(r.said, true))
            fprintf(stderr, "funeos: gl painted key %d is %dx%d, its class %dx%d\n", key, w + 2, h + 2, slot.w, slot.h);
        if (std::exchange(scheme_hold_, false))
            fprintf(stderr, "funeos: gl hold refused key %d\n", key);
        return;
    }
    int64_t room = (rest_paint_ || lead) && !joint_ && left > 0 ? std::max(left, bytes) : left;
    if (warm_late(budget, bytes, up_bytes) || room < bytes || (!lead && budget < up_bytes + (joint_ ? bytes : 0)) ||
        !takes(key, id, e.version))
        return;
    int cls = gpu_key_def(key).cls;
    Layer& sc = scratch_[(size_t)cls];
    if (sc.buf.w != w || sc.buf.h != h)
        sc = Layer(w, h);
    Painted a = Painted::Gone;
    int64_t t0 = prof::mono_ns();
    {
        prof::Scope pp(prof::Paint);
        Canvas c(sc);
        c.ground(sc.surface().rect(), tok::key_layer);
        c.set_keyed(e.keyed);
        a = src.content(layer_of(key), e.version, c, -e.r.x0, -e.r.y0, 256);
    }
    int64_t t1 = prof::mono_ns();
    scratch_paint_ns_ += t1 - t0;
    paint_rate_[0].ns = t1 - t0;
    paint_rate_[0].b = bytes;
    r.calls++;
    r.waits = a != Painted::Done;
    r.gone = a == Painted::Gone;
    r.wait_ver = e.version;
    r.wait_land = landed_;
    left = std::max<int64_t>(left - bytes, 0);
    painted_add(bytes);
    if (a == Painted::Gone || (lead && a == Painted::Owed && whole(key, id)))
        return;
    MipView v = painted_view(sc, e.r);
    GlPanTex t = gl_pan_geom(v);
    GpuWrite wr;
    if (!write(key, id, a == Painted::Owed ? e.version ^ 0x80000000u : e.version, false, wr))
        return;
    prof::Scope pc(prof::Copy);
    int64_t up = gl_pan_cover_rect(v, v.r.grow(1), wr.px, wr.n, wr.stride, wr.fold);
    int64_t t2 = prof::mono_ns();
    scratch_copy_ns_ += t2 - t1;
    copy_rate_[0].ns = t2 - t1;
    copy_rate_[0].b = std::max(up, up_bytes);
    Rect paid{0, 0, slot.w, slot.h}, put{0, 0, t.w, t.h};
    wrote(key, put, true, up, &paid, 0, 0, nullptr, {&put, 1});
    budget -= std::max(up, up_bytes);
    r.t = t;
    if (a == Painted::Done)
        ink_scan(key, v, {}, id, e.version);
}

int GlBackend::band_rows(int w, int64_t left, int64_t budget)
{
    int64_t row = (int64_t)w * (int64_t)sizeof(uint32_t);
    return (int)std::min<int64_t>({kGpuPageBand, left / row, budget / row - 2});
}

bool GlBackend::grows(int key, uint32_t layer, uint32_t version, bool stamp) const
{
    GpuKeyDef d = gpu_key_def(key);
    uint32_t at = 0, ver = 0;
    int stride = 0;
    bool whole = false;
    return key >= kGpuIdKey0 && d.kind == GpuKind::Band && !d.piece && open_ && p_->gpu_up() &&
           (keep(key) || (stamp && in_sets(layer_of(key)))) && table_.bufs(key) == 1 &&
           table_.now(key, &stride, false, nullptr, &ver, &at, &whole) && whole && at == layer && ver != version;
}

void GlBackend::grow(int key, uint32_t layer, uint32_t version, bool stamp)
{
    if (!grows(key, layer, version, stamp))
        return;
    int cls = gpu_key_def(key).cls, i = claim(cls, 2, key);
    if (i < 0) {
        if (std::exchange(paint_[(size_t)key].nogrow, pool_gen_ + 1) != pool_gen_ + 1)
            paths_.warmmiss++;
        return;
    }
    if (!table_.grow(key, pool_[(size_t)i]))
        return;
    KeyRec& r = recs_[(size_t)key];
    owner_[(size_t)i] = key;
    r.buf[1] = i;
    r.n = 2;
    demand(cls, key);
    if constexpr (board::kGlLoss == board::GlLoss::End)
        class_census(cls, pool_cls_, owner_, class_bufs(cls));
}

void GlBackend::paint_band(int key, PaintRec& r, const FrameSources& src, int64_t& budget, int64_t& left, bool view)
{
    const PaintedExt& e = r.e;
    uint32_t id = gpu_painted_id(key, e.gen);
    if (!r.known || e.r.empty() || held(key, id, e.version) || table_.pend_whole(key, id, e.version))
        return;
    if (gpu_text(key)) {
        r.waits = r.gone = true;
        r.wait_ver = e.version;
        r.wait_land = landed_;
        return;
    }
    int w = e.r.x1 - e.r.x0, h = e.r.y1 - e.r.y0;
    GpuSlotSize slot = shape(key);
    if (w + 2 > slot.w || h + 2 > slot.h) {
        if (!std::exchange(r.said, true))
            fprintf(stderr, "funeos: gl painted key %d is %dx%d, its class %dx%d\n", key, w + 2, h + 2, slot.w, slot.h);
        return;
    }
    uint16_t layer = layer_of(key);
    bool piece = gpu_key_def(key).piece, master = gpu_key_def(key).kind == GpuKind::Master;
    LayerRef ref;
    const MipView* lv = master && src.layer(layer, ref) ? mip_level(ref) : nullptr;
    if (master && !(lv && lv->v))
        return;
    const MipView* lb = master ? mip_part(ref) : nullptr;
    if (!master && (band_.buf.w != w || band_.buf.h != kGpuPageBand))
        band_ = Layer(w, kGpuPageBand);
    int lo = std::clamp(r.reach.y0 - e.r.y0, 0, h), hi = std::clamp(r.reach.y1 - e.r.y0, 0, h);
    if (piece && view && !r.view.empty()) {
        lo = std::max(lo, std::clamp(r.view.y0 - e.r.y0, 0, h));
        hi = std::min(hi, std::clamp(r.view.y1 - e.r.y0, 0, h));
    }
    if (piece && lo >= hi)
        return;
    int from = r.view.empty() ? (r.reach.y0 + r.reach.y1) / 2 : view && r.way > 0 ? r.view.y1 : r.view.y0;
    int at = std::clamp(from - e.r.y0, lo, hi), first = 0;
    int done = rows(key, id, e.version, &first);
    if (piece && !master && done < 0) {
        bool going = !r.left.empty() && rows(key, id, r.ram) >= 0,
             all = going ? r.keep_all : held(key, id, r.ram);
        int f = 0, d = all ? h + 2 : going ? r.keep.y1 : rows(key, id, r.ram, &f);
        f = going && !all ? r.keep.y0 : f;
        Rect parts[kGpuBands];
        int n = d > f && !table_.pinned(key) ? damage_parts(src, layer, going ? r.left_ver : r.ram, e.version, parts)
                                                : -1;
        int c0 = f > 0 ? f - 1 : 0, c1 = d > h ? h : d - 1;
        if (!going || n < 0)
            r.left.clear();
        r.keep = Rect{0, f, w + 2, d};
        r.keep_all = all;
        r.left_ver = e.version;
        for (int i = 0; i < n; i++)
            r.left.add(Rect{std::clamp(parts[i].x0 - e.r.x0 - 1, 0, w), std::clamp(parts[i].y0 - e.r.y0 - 1, c0, c1),
                            std::clamp(parts[i].x1 - e.r.x0 + 1, 0, w), std::clamp(parts[i].y1 - e.r.y0 + 1, c0, c1)});
        r.left.join_rows();
        if (!r.left.empty())
            r.good = {};
        if (n >= 0 && r.left.empty()) {
            table_.carry(key, id, e.version, all, f, d);
            r.ram = e.version;
            r.good = r.keep;
            if (held(key, id, e.version))
                return;
            done = rows(key, id, e.version, &first);
        }
    }
    while (piece || done < h + 2) {
        if (warm_late(budget, 0, 0))
            return;
        bool owe = piece && !r.left.empty(), moved = false;
        int x0 = owe ? r.left.r[0].x0 : 0, x1 = owe ? r.left.r[0].x1 : w;
        int n = joint_ ? band_rows(x1 - x0 + 2, budget / 2, budget / 2) : band_rows(x1 - x0 + 2, left, budget);
        n = e.edges ? n - 2 : piece ? std::min(n, kGpuPageBand - 2) : n;
        if (n < 1)
            return;
        int y0 = done > 0 ? done - 1 : 0, y1 = std::min(y0 + n, h);
        bool full = y1 == h;
        if (owe) {
            y0 = r.left.r[0].y0;
            y1 = std::min(y0 + n, r.left.r[0].y1);
            full = false;
        } else if (piece) {
            int c0 = first > 0 ? first - 1 : 0, c1 = done > h ? h : done - 1;
            moved = done >= 0 && (c1 < lo || c0 > hi);
            if (done < 0 || moved)
                c0 = c1 = at;
            if (c1 < hi) {
                y0 = c1;
                y1 = std::min(c1 + n, hi);
            } else if (c0 > lo) {
                y1 = c0;
                y0 = std::max(c0 - n, lo);
            } else {
                return;
            }
            full = std::min(c0, y0) == 0 && std::max(c1, y1) == h;
        }
        int r0 = y0 ? y0 + 1 : 0, r1 = y1 == h ? h + 2 : y1 + 1;
        int ext0 = y0 == 0 && (e.edges || (piece && e.r.y0 > r.reach.y0)),
            ext1 = y1 == h && (e.edges || (piece && e.r.y1 < r.reach.y1));
        int64_t bytes = master ? 0 : (int64_t)(x1 - x0) * (y1 - y0 + ext0 + ext1) * (int64_t)sizeof(uint32_t);
        int64_t up_bytes = (int64_t)(x1 - x0 + 2) * (r1 - r0) * 4;
        if (warm_late(budget, bytes, up_bytes) || left < bytes || budget < up_bytes + (joint_ ? bytes : 0))
            return;
        if (done < 0)
            grow(key, id, e.version, e.stamp_move);
        if (done < 0 && log_info_on() && key >= kGpuIdKey0 && !piece && !master && table_.bufs(key) == 1 &&
            r.nogrow_ver != e.version) {
            uint32_t was_id = 0, was_ver = 0;
            int stride = 0;
            bool whole = false, had = table_.now(key, &stride, false, nullptr, &was_ver, &was_id, &whole) && whole,
                 kept = keep(key), sets = in_sets(layer);
            const char* why = !had                                ? "no whole copy"
                              : was_id != id                      ? "slot holds another page"
                              : !(kept || (e.stamp_move && sets)) ? "key not kept"
                              : r.nogrow == pool_gen_ + 1         ? "pool claim refused"
                                                                  : "grow refused";
            r.nogrow_ver = e.version;
            log_info("funeos: gl nogrow key %d page %d layer %u ver %u over %u gen %u: %s, kept %d stamp %d sets %d\n",
                     key, (int)e.gen - 1, (unsigned)layer, e.version, had ? was_ver : 0u, had ? was_id >> 16 : 0u,
                     why, (int)kept, (int)e.stamp_move, (int)sets);
        }
        if (!takes(key, id, e.version, piece ? done >= 0 && !moved : done > 0))
            return;
        int64_t t0 = prof::mono_ns(), t1 = t0;
        if (!master) {
            Painted a = Painted::Gone;
            {
                prof::Scope pp(prof::Paint);
                Canvas c(band_);
                Rect lb{x0, 0, x1, y1 - y0 + ext0 + ext1};
                c.ground(lb, tok::key_layer);
                c.set_keyed(e.keyed);
                c.set_clip(lb);
                a = src.content(layer, e.version, c, -e.r.x0, -(e.r.y0 + y0 - ext0), 256);
            }
            t1 = prof::mono_ns();
            scratch_paint_ns_ += t1 - t0;
            paint_rate_[0].ns = t1 - t0;
            paint_rate_[0].b = bytes;
            r.calls++;
            left = std::max<int64_t>(left - bytes, 0);
            painted_add(bytes);
            r.waits = a == Painted::Gone;
            r.gone = a == Painted::Gone;
            r.wait_ver = e.version;
            r.wait_land = landed_;
            if (a != Painted::Done)
                return;
        }
        GpuWrite wr;
        if (!write(key, id, e.version, false, wr, piece ? done >= 0 && !moved : done > 0))
            return;
        MipView pv;
        if (!master) {
            pv = painted_view(band_, Rect{e.r.x0, e.r.y0 + y0 - ext0, e.r.x1, e.r.y0 + y0 - ext0 + kGpuPageBand});
            pv.r = pv.src = Rect{e.r.x0, e.r.y0 - ext0, e.r.x1, e.r.y1 + ext1};
        }
        const MipView& v = master ? *lv : pv;
        prof::Scope pc(prof::Copy);
        int gx = e.ground_x1 > 0 && !wr.fold && !master && !piece ? std::min(e.ground_x1, w) : 0;
        Rect tx{x0 > 0 ? e.r.x0 + x0 : e.r.x0 - 1, e.r.y0 - 1 + r0, x1 < w ? e.r.x0 + x1 : e.r.x1 + 1,
                e.r.y0 - 1 + r1};
        int tw = lb ? lb->r.y0 : tx.y1;
        int64_t up = gl_pan_cover_at(v, e.r.y0, slot.h, master ? lv->r.y1 - lv->oy : band_.buf.h,
                                     Rect{tx.x0, tx.y0, tx.x1, std::min(tx.y1, tw)}, wr.px, wr.n, wr.stride, wr.fold,
                                     gx, e.ground & 0xFFFFFF);
        if (tx.y1 > tw)
            up += gl_pan_cover_at(*lb, e.r.y0, slot.h, lb->r.y1 - lb->oy,
                                  Rect{tx.x0, std::max(tx.y0, tw), tx.x1, tx.y1}, wr.px, wr.n, wr.stride, wr.fold, gx,
                                  e.ground & 0xFFFFFF);
        auto outside = [&](int j) { return j < r.reach.y0 || j >= r.reach.y1; };
        r.edge0 = r.edge0 || (master && r0 == 0 && outside(tx.y0));
        r.edge1 = r.edge1 || (master && r1 == h + 2 && outside(tx.y1 - 1));
        int64_t t2 = prof::mono_ns();
        scratch_copy_ns_ += t2 - t1;
        copy_rate_[0].ns = t2 - t1;
        copy_rate_[0].b = std::max(up, up_bytes);
        Rect paid{0, r0, slot.w, y1 == h ? slot.h : r1}, put{0, r0, w + 2, r1};
        wrote(key, put, full, up, &paid, gx > 0 ? gx + (gx >= w ? 2 : 1) : 0, e.ground & 0xFFFFFF, nullptr, {&put, 1});
        if (!master)
            stand_reset();
        budget -= std::max(up, up_bytes);
        r.t = gl_pan_geom(v);
        if (piece) {
            const Rect put{0, r0, w + 2, r1};
            r.ram = e.version;
            r.good = r.good.y0 <= r1 && r.good.y1 >= r0 ? r.good.unite(put) : put;
        }
        if (owe) {
            r.left.r[0].y0 = y1;
            if (r.left.r[0].y0 >= r.left.r[0].y1)
                r.left.r[0] = r.left.r[--r.left.n];
            if (r.left.empty()) {
                table_.carry(key, id, e.version, r.keep_all, r.keep.y0, r.keep.y1);
                r.good = r.keep;
            }
        }
        if (full || (owe && held(key, id, e.version)))
            return;
        done = piece ? rows(key, id, e.version, &first) : r1;
    }
}

void GlBackend::paint_wipe(PaintRec& r)
{
    if (!r.secret)
        return;
    zero_vec(r.px.buf.pix);
    zero_vec(r.px.mask);
    zero_vec(r.cov);
    r.secret = false;
}

bool GlBackend::clean(const PaintRec& r, uint32_t version) const
{
    return !r.secret || (r.have && !r.both && !r.dirty && r.ram == version);
}

bool GlBackend::drop_secret(uint16_t layer, uint32_t version)
{
    int k = id_key(layer);
    if (k <= 0 || k >= (int)paint_.size())
        return true;
    PaintRec& r = paint_[(size_t)k];
    if (clean(r, version))
        r.secret = false;
    return !r.secret;
}

void GlBackend::paint_twin(int key, PaintRec& r, const FrameSources& src, int64_t& budget, int64_t& left)
{
    const PaintedExt& e = r.e;
    uint16_t layer = layer_of(key);
    bool pair = layer == kNpRest || layer == kTailNpRest1 || layer == kTailNpTicks;
    int w = e.r.x1 - e.r.x0, h = e.r.y1 - e.r.y0;
    Rect all{e.r.x0, e.r.y0, e.r.x1, e.r.y1};
    uint32_t id = gpu_painted_id(key, e.gen);
    bool one = src.covers(layer), clocked = e.once && warm_end_ >= 0;
    int64_t bpp = one ? 1 : (int64_t)sizeof(uint32_t);
    if (r.dw() != w || r.dh() != h || r.gen != e.gen || r.one != one) {
        if (r.dw() != w || r.dh() != h || r.one != one) {
            bool held = r.secret;
            paint_wipe(r);
            r.px = Layer(one ? 0 : w, one ? 0 : h);
            r.cov.assign(one ? (size_t)w * h : 0, 0);
            r.cw = one ? w : 0;
            r.ch = one ? h : 0;
            r.one = one;
            r.secret = held;
        }
        r.have = r.dirty = false;
        r.gen = e.gen;
        r.want = e.version;
        r.left.clear();
        r.left.add(all);
        r.acc.clear();
        r.acc.add(all);
        r.log.clear();
    } else if (e.version != r.want) {
        auto owe = [&](uint32_t from) {
            Rect parts[kGpuBands];
            int n = damage_parts(src, layer, from, e.version, parts);
            for (int i = 0; i < n; i++)
                r.left.add(parts[i].intersect(all));
            return n >= 0;
        };
        if (!owe(r.want) && !(r.have && owe(r.ram))) {
            r.left.clear();
            r.left.add(all);
        }
        for (int i = 0; i < r.left.n; i++)
            r.acc.add(r.left.r[i]);
        r.want = e.version;
    }
    bool writing = !e.once && r.have && (r.both || !held(key, id, r.ram)) && rows(key, id, r.ram) >= 0;
    if (!r.left.empty() && !writing) {
        while (!r.left.empty() && left >= (int64_t)(r.left.r[0].x1 - r.left.r[0].x0) * bpp) {
            Rect& part = r.left.r[0];
            int64_t row = (int64_t)(part.x1 - part.x0) * bpp;
            int n = (int)std::min<int64_t>(part.y1 - part.y0, left / row);
            bool paced = warm_end_ >= 0;
            n = e.once ? part.y1 - part.y0 : paced ? std::min(n, kGpuPageBand) : n;
            Rect band{part.x0, part.y0, part.x1, part.y0 + n};
            if (clocked ? prof::mono_ns() >= warm_end_
                        : warm_late(budget, row * (paced ? std::min(n, kGpuPageBand) : n), 0, one))
                return;
            Painted a;
            int64_t t0 = paced ? prof::mono_ns() : 0;
            {
                prof::Scope pp(prof::Paint);
                Rect lb{band.x0 - e.r.x0, band.y0 - e.r.y0, band.x1 - e.r.x0, band.y1 - e.r.y0};
                if (one) {
                    for (int y = lb.y0; y < lb.y1; y++)
                        std::fill_n(r.cov.data() + (size_t)y * w + lb.x0, lb.x1 - lb.x0, (uint8_t)0);
                    a = src.cover(layer, r.want, r.cov.data(), w, lb, -e.r.x0, -e.r.y0);
                } else {
                    Canvas c(r.px);
                    c.ground(lb, tok::key_layer);
                    c.set_keyed(e.keyed);
                    c.set_clip(lb);
                    a = src.content(layer, r.want, c, -e.r.x0, -e.r.y0, 256);
                }
            }
            if (paced)
                paint_rate_[one] = {prof::mono_ns() - t0, row * n};
            r.calls++;
            r.secret = r.secret || e.secret;
            r.dirty = true;
            r.waits = a == Painted::Gone;
            r.gone = a == Painted::Gone;
            r.wait_ver = r.want;
            r.wait_land = landed_;
            left -= (int64_t)(band.x1 - band.x0) * n * bpp;
            painted_add((int64_t)(band.x1 - band.x0) * n * bpp, one ? 0 : 2);
            if (a == Painted::Gone)
                return;
            if (a == Painted::Owed)
                break;
            part = band_left(part, band);
            if (part.empty())
                r.left.r[0] = r.left.r[--r.left.n];
        }
        if (r.left.empty()) {
            Rect acc = r.acc.all();
            if (r.have)
                r.log.add(r.ram, r.want, r.acc.r, r.acc.n);
            if (e.wiped || (pair && acc.x0 <= all.x0 && acc.y0 <= all.y0 && acc.x1 >= all.x1 && acc.y1 >= all.y1))
                r.both = true;
            r.ram = r.want;
            r.have = true;
            r.dirty = false;
            r.acc.clear();
            if (one) {
                r.v = mip_cover<X888>(r.cov.data(), (size_t)w, e.r, 0xFFFFFF);
                r.v.ox = e.r.x0;
                r.v.oy = e.r.y0;
            } else {
                r.v = painted_view(r.px, e.r);
            }
            r.t = gl_pan_geom(r.v);
        }
    }
    if (pair && r.have) {
        uint32_t l0 = 0, l1 = 0;
        int st = 0;
        bool cur = now(key, &st, false, nullptr, nullptr, &l0) && l0 == id;
        bool other = now(key, &st, true, nullptr, nullptr, &l1) && l1 == id;
        r.both = r.both || (!cur && !other);
    }
    bool fresh = r.have && held(key, id, r.ram),
         fill = (rest_paint_ || page_wait_) && e.pair && r.left.empty() && pair_owed(key, r.ram);
    if (!r.have || r.dirty ||
        ((!(r.both || fill) || table_.pinned(key)) && (fresh || table_.pend_whole(key, id, r.ram))))
        return;
    GpuSlotSize slot = shape(key);
    if (r.t.w > slot.w || r.t.h > slot.h)
        return;
    int fold = gpu_fold_rows(slot);
    int64_t urow = (int64_t)r.t.w * (int64_t)sizeof(uint32_t),
            chunk = urow * (e.once && fold ? gl_fold_touched(0, r.t.h, fold) : kGpuPageBand);
    if (clocked ? prof::mono_ns() >= warm_end_ : warm_late(budget, 0, std::min(budget, chunk), one) || budget < urow)
        return;
    GpuSpan ts{&r.log, all, Rect{0, 0, r.t.w, r.t.h}, true};
    SlotDamage sd = ts.damage();
    GpuWrite wr;
    if (!write(key, id, r.ram, r.both && !fresh && rows(key, id, r.ram) < 0, wr, true, &sd, false, fill))
        return;
    int64_t part = clocked ? std::max(budget, chunk) : warm_end_ < 0 ? budget : std::min(budget, chunk);
    SpanRows sr = span_rows(wr, r.t.w, r.t.h, slot, part, urow, ts.cols);
    int64_t c0 = warm_end_ < 0 ? 0 : prof::mono_ns();
    prof::Scope pc(prof::Copy);
    int64_t up = 0;
    bool ink = one && wr.fold && sr.whole(r.t.w, r.t.h);
    for (int j = 0; j < wr.n && ink; j++)
        up += gl_ink_write(r.cov.data(), w, h, wr.px[j], wr.stride, wr.fold);
    for (int i = 0; i < sr.n && !ink; i++)
        up += gl_pan_cover_rect(r.v,
                                Rect{r.v.r.x0 - 1 + sr.x0[i], r.v.r.y0 - 1 + sr.y0[i], r.v.r.x0 - 1 + sr.x1[i],
                                     r.v.r.y0 - 1 + sr.y0[i] + sr.rows[i]},
                                wr.px, wr.n, wr.stride, wr.fold);
    if (warm_end_ >= 0)
        copy_rate_[one] = {prof::mono_ns() - c0, std::max(up, urow)};
    Rect put[2 * kGpuBands];
    int puts = sr.strips(r.t.w, put);
    wrote(key, sr.dirty(r.t.w), sr.done, up, &sr.paid, 0, 0, nullptr, {put, puts});
    if (sr.done && !table_.pinned(key) && (wr.n > 1 || fresh))
        r.both = false;
    if ((sr.done || warm_end_ < 0) &&
        (layer == kNpText0 || layer == kNpText0 + 1 || layer == kNpRest || layer == kTailNpRest1))
        ink_scan(key, r.v, {}, id, r.ram, true);
    budget -= std::max(up, urow);
    if ((sr.done && writing && !r.left.empty()) || (!sr.done && warm_end_ >= 0))
        paint_twin(key, r, src, budget, left);
}

int64_t GlBackend::paint(const Frame& f, const FrameSources& src, const uint16_t* warm, int nw, int64_t& budget,
                         int64_t allowance, bool ahead, int64_t room, bool later)
{
    struct Pick {
        int key = 0, rank = 0;
        bool warm = false;
        uint32_t ver = 0;
        Rect view;
        uint32_t stand = 0;
        int64_t cost = 0, up = 0, rem = 0;
        bool drawn = false;
        uint32_t op_ver = 0, op_stand = 0;
        Rect rows;
        int named = 0, spare = 0;
        bool steer = false;
    };
    Pick picks[kGpuKeys];
    int n = 0;
    const bool clock = named_end_ >= 0 && !ahead, rest = run_.rest && !clock && !ahead;
    bool none = paint_.empty() || !open_, cpu_only = none || (f.n > 0 && run_.path == GpuPath::Cpu);
    for (int i = 0; i < f.n && !cpu_only; i++)
        if (f.ops[i].kind == OpKind::Paint) {
            RetainedOps ro;
            cpu_only = !src.retained(f.ops[i], ro);
        }
    auto add = [&](uint16_t layer, bool w, uint32_t ver, Rect view, uint32_t stand, bool steer) {
        int k = painted_key(layer), keys[kGlPieces], m = 0;
        if (!k || (!ahead && k < kGpuIdKey0 && gpu_key_def(k).kind == GpuKind::Band))
            return;
        if (gpu_key_def(k).piece)
            m = piece_keys(layer, keys);
        if (!m)
            keys[m++] = k;
        for (int i = 0; i < m && n < kGpuKeys; i++) {
            bool have = false;
            for (int j = 0; j < n && !have; j++)
                have = picks[j].key == keys[i];
            if (!have) {
                picks[n] = Pick{keys[i], 0, w, ver, view, stand};
                picks[n++].steer = steer;
            }
        }
    };
    int lead = held_key();
    GpuKind lk = gpu_key_def(lead).kind;
    if (lead && lk != GpuKind::Scratch && lk != GpuKind::Painted && lk != GpuKind::Band)
        lead = 0;
    for (int i = 0; i < f.n && !none; i++) {
        int k = f.ops[i].kind == OpKind::Quad ? painted_key(f.ops[i].layer) : 0;
        if (f.ops[i].kind == OpKind::Quad && (!cpu_only || gpu_key_def(k).nostale || (lead && k == lead)))
            add(f.ops[i].layer, false, f.ops[i].version, f.ops[i].src, f.ops[i].stand, f.ops[i].a == 0);
    }
    for (int i = 0; i < f.n && (clock || rest); i++) {
        const Op& o = f.ops[i];
        if (o.kind != OpKind::Quad || !op_shown(o))
            continue;
        for (int j = 0; j < n; j++) {
            Pick& q = picks[j];
            if (layer_of(q.key) != o.layer)
                continue;
            q.rows = q.drawn ? q.rows.unite(o.src) : o.src;
            q.op_ver = q.drawn ? q.op_ver : o.version;
            q.op_stand = q.drawn ? q.op_stand : o.stand;
            q.drawn = true;
        }
    }
    for (int k = 0; k < nw && !paint_.empty() && open_; k++)
        add(warm[k], true, 0, Rect{}, 0, false);
    int64_t rise_paint = 0, rise_up = 0;
    for (int j = 0; j < n; j++) {
        PaintRec& r = paint_[(size_t)picks[j].key];
        PaintedExt e;
        bool piece = gpu_key_def(picks[j].key).piece;
        if (!src.extent(layer_of(picks[j].key), e) || e.r.empty() ||
            (piece && !piece_ext(picks[j].key, e, picks[j].view, nullptr, picks[j].steer)) ||
            (later && !picks[j].warm && picks[j].ver != e.version)) {
            picks[j].key = 0;
            continue;
        }
        if (!piece)
            take_ext(r, e);
        Draw dr = picks[j].warm ? Draw::Cur : draw_of(picks[j].key, picks[j].ver, picks[j].stand);
        bool page = !picks[j].warm && !piece && picks[j].key >= kGpuIdKey0 &&
                    gpu_key_def(picks[j].key).kind == GpuKind::Band && in_sets(layer_of(picks[j].key));
        if (page && ((dr == Draw::Cur && picks[j].ver != e.version) || dr == Draw::Stand)) {
            picks[j].key = 0;
            continue;
        }
        if (picks[j].drawn && picks[j].op_ver == r.e.version) {
            Draw d = piece ? Draw::Hold : draw_of(picks[j].key, picks[j].op_ver, picks[j].op_stand);
            if (d == Draw::Hold || (strict_ && d == Draw::Stale))
                picks[j].named = picks[j].key;
        }
        if (clock && e.once && picks[j].named) {
            picks[j].key = 0;
            continue;
        }
        uint32_t id = gpu_painted_id(picks[j].key, r.e.gen);
        bool owed_before = gpu_key_def(picks[j].key).kind == GpuKind::Painted && r.dw() > 0 &&
                           !r.left.empty() && r.gen == e.gen;
        bool seen = piece && r.e.r.y0 < r.view.y1 && r.view.y0 < r.e.r.y1;
        bool due = !picks[j].warm && !held(picks[j].key, id, r.e.version);
        uint16_t lay = layer_of(picks[j].key);
        bool fresh_glow = false;
        GpuKind kind = gpu_key_def(picks[j].key).kind;
        if (due && !ahead && kind == GpuKind::Painted) {
            int fold = gpu_fold_rows(shape(picks[j].key)), pw = r.e.r.x1 - r.e.r.x0, ph = r.e.r.y1 - r.e.r.y0;
            bool one = src.covers(lay), fresh = r.dw() != pw || r.dh() != ph || r.gen != e.gen || r.one != one ||
                                                e.version != r.want;
            GpuBandList owe;
            if (!fresh) {
                for (int q = 0; q < r.left.n; q++)
                    owe.add(r.left.r[q]);
                for (int q = 0; q < r.acc.n; q++)
                    owe.add(r.acc.r[q]);
            }
            Rect span = fresh || owe.empty() ? Rect{0, 0, pw, ph} : owe.all();
            if (!fresh && !owe.empty())
                span = Rect{0, span.y0 - r.e.r.y0, pw, span.y1 - r.e.r.y0};
            int64_t cost = fresh ? (int64_t)pw * ph * (one ? 1 : (int64_t)sizeof(uint32_t)) : 0;
            for (int q = 0; q < r.left.n && !fresh; q++)
                cost += (int64_t)(r.left.r[q].x1 - r.left.r[q].x0) * (r.left.r[q].y1 - r.left.r[q].y0) *
                        (one ? 1 : (int64_t)sizeof(uint32_t));
            int64_t bytes = (int64_t)(pw + 2) *
                            (fold ? gl_fold_touched(span.y0, span.y1 + 2, fold) : span.y1 + 2 - span.y0) *
                            (int64_t)sizeof(uint32_t);
            picks[j].rem = bytes;
            bool fits = rise_paint + cost <= 2 * paint_tick_ && rise_up + bytes <= 2 * tick_ - ahead_used_;
            if (lay == kLayerTileGlow || lay == kLayerTileGlow + 1 || lay == kLayerGlow || lay == kLayerGlow + 1) {
                fresh_glow = fresh && fits;
                if ((cost > paint_tick_ || bytes > budget) && fits) {
                    picks[j].cost = cost;
                    picks[j].up = bytes;
                    rise_paint += cost;
                    rise_up += bytes;
                }
            }
        }
        if (!picks[j].warm && !ahead && kind == GpuKind::Band && !piece && dr == Draw::Hold) {
            int first = 0, done = std::max(rows(picks[j].key, id, r.e.version, &first), 0),
                fold = gpu_fold_rows(shape(picks[j].key)), ph = r.e.r.y1 - r.e.r.y0 + 2;
            picks[j].rem = (int64_t)(r.e.r.x1 - r.e.r.x0 + 2) * (fold ? gl_fold_touched(done, ph, fold) : ph - done) *
                           (int64_t)sizeof(uint32_t);
        }
        bool early = picks[j].up > 0 || fresh_glow || (lay == kTailNpTicks && due) ||
                     (dr == Draw::Hold && !piece);
        picks[j].rank = picks[j].key == lead                                          ? -3
                        : gpu_key_def(picks[j].key).nostale && (due || picks[j].warm) ? -2
                        : early                                                       ? -1
                        : owed_before || seen                                         ? 0
                        : !whole(picks[j].key, id)                                    ? 1
                                                                                    : 2;
    }
    int64_t left = std::max(paint_tick_, allowance), start = budget, took = 0;
    auto meets = [&](int key) {
        const PaintRec& r = paint_[(size_t)key];
        return r.e.r.y0 < r.view.y1 && r.view.y0 < r.e.r.y1;
    };
    auto in_room = [&](const Pick& q) {
        return !q.warm && q.key >= kGpuIdKey0 && gpu_key_def(q.key).kind == GpuKind::Band && meets(q.key) &&
               q.ver == paint_[(size_t)q.key].e.version &&
               !held(q.key, gpu_painted_id(q.key, paint_[(size_t)q.key].e.gen), q.ver);
    };
    auto band_view = [&](const Pick& q, bool shown) {
        PaintRec& r = paint_[(size_t)q.key];
        Rect was = r.view, rows = q.rows;
        int edge = gpu_key_def(q.key).piece;
        rows.y0 -= edge;
        rows.y1 += edge;
        rows = shown && q.drawn ? rows.intersect(was) : was;
        r.view = rows.empty() ? was : rows;
        return was;
    };
    auto room_draw = [&](const Pick& q, bool shown) {
        Rect view = band_view(q, shown);
        int64_t own = clock ? budget : std::max(budget, room - (start - budget) - took), was = own, before = budget;
        paint_band(q.key, paint_[(size_t)q.key], src, own, left, true);
        paint_[(size_t)q.key].view = view;
        took += was - own;
        budget = std::min(budget, own);
        ups_.room_used += (was - own) - (before - budget);
    };
    auto clock_draw = [&](const Pick& q, bool shown, int64_t end) {
        PaintRec& r = paint_[(size_t)q.key];
        if (r.waits_at(r.e.version, landed_))
            return;
        bool piece = gpu_key_def(q.key).piece;
        GpuKind kind = gpu_key_def(q.key).kind;
        GpuSlotSize sh = shape(q.key);
        int64_t most = 2 * (int64_t)sh.w * sh.h * (int64_t)sizeof(uint32_t), all = most;
        uint64_t at = table_.upload();
        Rect view = band_view(q, shown);
        end = std::exchange(warm_end_, end);
        if (kind == GpuKind::Band)
            paint_band(q.key, r, src, most, all, piece);
        else if (kind == GpuKind::Scratch)
            paint_scratch(q.key, r, src, most, all, true);
        else
            paint_twin(q.key, r, src, most, all);
        warm_end_ = end;
        r.view = view;
        int64_t sent = (int64_t)(table_.upload() - at), in = std::min(std::max<int64_t>(budget, 0), sent);
        budget -= in;
        took += sent - in;
        ups_.room_used += sent - in;
    };
    auto draw = [&](int key, bool view, int64_t rise_cost, int64_t rise_bytes) {
        PaintRec& r = paint_[(size_t)key];
        GpuKind kind = gpu_key_def(key).kind;
        if (kind == GpuKind::Band) {
            paint_band(key, r, src, budget, joint_ ? budget : left, view);
        } else if (kind == GpuKind::Scratch) {
            paint_scratch(key, r, src, budget, joint_ ? budget : left, key == lead);
        } else if (rise_bytes > 0) {
            int64_t own = std::max(budget, rise_bytes), own_left = std::max(left, rise_cost);
            ups_.budget = std::max(ups_.budget, own);
            paint_twin(key, r, src, own, own_left);
            budget = std::min(budget, own);
            left = std::min(left, own_left);
        } else {
            paint_twin(key, r, src, budget, joint_ ? budget : left);
        }
    };
    auto take = [&](int j) {
        bool piece = gpu_key_def(picks[j].key).piece;
        if (in_room(picks[j]))
            room_draw(picks[j], clock);
        else
            draw(picks[j].key, piece, picks[j].cost, picks[j].up);
        picks[j].key = piece ? picks[j].key : 0;
    };
    for (int j = 0; j < n && rest; j++)
        if (gpu_key_def(picks[j].key).piece && !picks[j].warm && !picks[j].drawn)
            picks[j].spare = std::exchange(picks[j].key, 0);
    for (int rank = -3; rank < 0; rank++)
        for (bool w : {false, true}) {
            if (rank == -1 && !w) {
                int fit[kGpuKeys], nf = 0;
                for (int j = 0; j < n; j++)
                    if (picks[j].key && !gpu_key_def(picks[j].key).piece && picks[j].rank == -1 && !picks[j].warm &&
                        picks[j].rem > 0)
                        fit[nf++] = j;
                std::sort(fit, fit + nf, [&](int a, int b) {
                    return picks[a].rem != picks[b].rem ? picks[a].rem < picks[b].rem : a < b;
                });
                for (int i = 0; i < nf && picks[fit[i]].rem <= budget; i++)
                    take(fit[i]);
            }
            for (int j = 0; j < n; j++)
                if (picks[j].key && picks[j].rank == rank && picks[j].warm == w)
                    take(j);
        }
    std::stable_sort(picks, picks + n, [](const Pick& a, const Pick& b) {
        return a.rank != b.rank ? a.rank < b.rank : (int)a.warm < (int)b.warm;
    });
    for (int j = 0; j < n; j++)
        if (picks[j].key && gpu_key_def(picks[j].key).piece) {
            if (in_room(picks[j]))
                room_draw(picks[j], clock);
            else
                draw(picks[j].key, true, picks[j].cost, picks[j].up);
        }
    for (int j = 0; j < n; j++)
        if (picks[j].key && !(clock && in_room(picks[j])))
            draw(picks[j].key, false, picks[j].cost, picks[j].up);
    if (int64_t spare = room - (start - budget) - took; rest && spare > 0) {
        int64_t kept = std::max<int64_t>(budget - spare, 0);
        int64_t end = std::exchange(warm_end_, prof::mono_ns() + spare * 1000000 / kGpuSendRate);
        budget -= kept;
        for (bool view : {true, false})
            for (int j = 0; j < n; j++)
                if ((picks[j].key = picks[j].spare)) {
                    if (view && in_room(picks[j]))
                        room_draw(picks[j], false);
                    else
                        draw(picks[j].key, view, picks[j].cost, picks[j].up);
                }
        budget += kept;
        warm_end_ = end;
    }
    if (!clock)
        return left;
    masters(f, src, budget, true);
    for (int j = 0; j < n; j++)
        if (picks[j].named) {
            Pick q = picks[j];
            q.key = q.named;
            clock_draw(q, true, named_end_);
        }
    for (int j = 0; j < n; j++)
        if (picks[j].key && in_room(picks[j])) {
            room_draw(picks[j], false);
            if (ahead_end_ >= 0)
                clock_draw(picks[j], false, ahead_end_);
            draw(picks[j].key, false, picks[j].cost, picks[j].up);
        }
    return left;
}

int GlBackend::chain_key(const Op& o) const
{
    int k = o.kind == OpKind::Group ? gpu_group_key(o.layer) : gpu_painted_key(o.layer);
    if (!k && o.kind != OpKind::Group)
        k = gpu_master_key(o.layer);
    if (!k && o.kind != OpKind::Group)
        k = twins_->op_key(o);
    if (!k && o.kind != OpKind::Group)
        k = id_key(o.layer);
    return k;
}

void GlBackend::collect(const Frame& f, const FrameSources& src)
{
    cur_.clear();
    left_ask_.reset();
    no_key_ = rows_wait_ = false;
    later_.clear();
    if (!open_)
        return;
    shrink();
    later_f_ = &f;
    later_src_ = &src;
    if (evict_)
        frame_++;
    dev_grow_ = dev_misfit_ > 0 && !dev_late_ && std::strcmp(f.label, "overlay") == 0;
    dev_misfit_ -= dev_grow_;
    auto add = [&](const Op& o, int at) {
        row_wait_ = misfit_ = false;
        int k = chain_key(o), keys[kGlPieces], n = 0;
        bool by_id = (o.kind == OpKind::Quad || o.kind == OpKind::Strip) && (!k || k >= kGpuIdKey0);
        if (by_id) {
            int a = id_ask(o.layer, src, true);
            bool leave = a < 0 && (misfit_ || !row_wait_ || left_late_ || left_of(f.label, f.ops[at]));
            if (leave) {
                left_ask_.set((size_t)at);
                row_wait_ = false;
            }
            no_key_ = no_key_ || (a < 0 && !row_wait_ && !leave);
            if (a < 0 && row_wait_ && !rows_wait_)
                log_info("funeos: gl rows short: layer %u waits for the frame before\n", (unsigned)o.layer);
            rows_wait_ = rows_wait_ || (a < 0 && row_wait_);
            if (a)
                k = std::max(a, 0);
            const GpuKeyDef& def = gpu_key_def(k);
            if (k >= kGpuIdKey0 && !def.piece && paint_[(size_t)k].known) {
                uint32_t id = gpu_painted_id(k, paint_[(size_t)k].e.gen);
                if (def.kind == GpuKind::Band)
                    table_.land_pend(k, id, o.version);
                else if (def.kind == GpuKind::Painted && table_.pend_whole(k, id, o.version))
                    table_.land_named(k);
            }
        }
        if (k >= kGpuIdKey0 && gpu_key_def(k).piece)
            n = piece_keys(o.layer, keys);
        if (by_id && k >= kGpuIdKey0) {
            int snap = 0;
            uint32_t label = 0, sid = twins_->page_snap(o, snap, label);
            bool first = std::none_of(id_ops_.begin(), id_ops_.end(),
                                      [&](const std::pair<uint16_t, uint32_t>& p) { return p.first == k; });
            if (sid && held(snap, sid, label))
                snapped_ = first ? k : snapped_;
            else if (snapped_ == k)
                snapped_ = 0;
        }
        if (!n)
            keys[n++] = k;
        for (int i = 0; i < n; i++) {
            auto seen = [&](const std::pair<uint16_t, uint32_t>& p) { return p.first == keys[i]; };
            if (by_id && keys[i] >= kGpuIdKey0 && std::none_of(id_ops_.begin(), id_ops_.end(), seen))
                id_ops_.emplace_back((uint16_t)keys[i], o.version);
            if (keys[i] > 0 && std::find(cur_.begin(), cur_.end(), keys[i]) == cur_.end())
                cur_.push_back((uint16_t)keys[i]);
        }
    };
    auto note = [&](const Op& q) {
        const GpuLayer* l = twins_->twin(q.layer);
        if (l && hold_n_ < 16 && std::find(hold_ids_, hold_ids_ + hold_n_, q.layer) == hold_ids_ + hold_n_) {
            hold_ids_[hold_n_] = q.layer;
            hold_vers_[hold_n_] = q.version;
            int stride = 0;
            hold_in_[hold_n_] = 0;
            now(twins_->key(q.layer), &stride, false, nullptr, &hold_in_[hold_n_]);
            hold_rows_[hold_n_++] = l->rows;
        }
    };
    bool said = log_info_on();
    RetainedOps ro;
    for (int i = 0; i < f.n; i++) {
        ro.n = 0;
        if (src.retained(f.ops[i], ro)) {
            for (int k = 0; k < ro.n; k++) {
                if (said)
                    note(ro.ops[k]);
                add(ro.ops[k], i);
            }
        } else if (f.ops[i].kind == OpKind::Quad || f.ops[i].kind == OpKind::Strip ||
                   frame_group_keyed(f.ops[i])) {
            if (said && f.ops[i].kind == OpKind::Quad)
                note(f.ops[i]);
            add(f.ops[i], i);
        }
    }
    later_f_ = nullptr;
    dev_grow_ = false;
    stamp_++;
    for (uint16_t k : cur_) {
        recs_[k].seen = stamp_;
        if (evict_)
            recs_[k].used = frame_;
    }
    pend_free();
    drop_gone();
}

bool GlBackend::drawn_kept() const
{
    for (uint32_t d = 0; d < cmd_.count; d++)
        for (int k = 0; k < gl_srcs(cmd_.draws[d].op); k++)
            if (uint32_t key = cmd_.draws[d].src[k] & ~(kGpuBandSrc | kGpuHeldSrc);
                std::find(cur_.begin(), cur_.end(), key) == cur_.end())
                return false;
    return true;
}

#if FD_DEVCTL
void GlBackend::lean_check(const GlFrameCmd& was, const std::vector<uint16_t>& keys, Try t)
{
    const auto *a = reinterpret_cast<const uint8_t*>(&was), *b = reinterpret_cast<const uint8_t*>(&cmd_);
    const size_t at = (size_t)(std::mismatch(a, a + sizeof was, b).first - a), from = offsetof(GlFrameCmd, draws);
    const bool same = t == Try::Ok && at == sizeof was,
               held = std::all_of(cur_.begin(), cur_.end(),
                                  [&](uint16_t k) { return std::find(keys.begin(), keys.end(), k) != keys.end(); });
    lean_seen_++;
    lean_off_ += !same;
    lean_keys_ += !held;
    lean_wrote_ += table_.upload() != ups_.from;
    if (!same && lean_off_ == 1)
        log_info("funeos: gl lean differs: try %d, byte %zu of %zu, draw %d, %u and %u draws, %zu and %zu keys\n",
                 (int)t, at, sizeof was, at < from ? -1 : (int)((at - from) / sizeof(GlDraw)), was.count, cmd_.count,
                 keys.size(), cur_.size());
    if (lean_seen_ % 1024 == 0)
        log_info("funeos: gl lean check: %u frames, %u differ, %u with new keys, %u with rows written\n", lean_seen_,
                 lean_off_, lean_keys_, lean_wrote_);
}
#endif

void GlBackend::pend_free()
{
    for (int k = kGpuIdKey0; k <= kGpuKeys; k++) {
        GpuKind kind = gpu_key_def(k).kind;
        if ((kind == GpuKind::Band || kind == GpuKind::Painted) && table_.named(k) && !keep(k))
            table_.land_named(k);
    }
}

void GlBackend::uploads(const Frame& f, const FrameSources& src, Presenter& p, int64_t budget, int64_t cap,
                        FrameHooks& h, bool late_warm)
{
    uint64_t at = table_.upload();
    int64_t p0 = painted_;
    constexpr int kIds = RetainedOps::kMax * Frame::kOps;
    uint16_t ids[kIds];
    bool on[kIds] = {};
    int n = 0;
    auto want = [&](uint16_t id, bool shown) {
        const GpuLayer* l = twins_->twin(id);
        if (!l || !l->painted || l->over || l->rows >= l->t.h)
            return;
        int k = (int)(std::find(ids, ids + n, id) - ids);
        if (k == n)
            ids[n++] = id;
        on[k] = on[k] || shown;
    };
    h.bind(f, p);
    RetainedOps ro;
    for (int i = 0; i < f.n; i++) {
        ro.n = 0;
        if (src.retained(f.ops[i], ro)) {
            for (int k = 0; k < ro.n; k++)
                want(ro.ops[k].layer, f.ops[i].a > 0 && ro.ops[k].a > 0);
        } else if (f.ops[i].kind == OpKind::Quad) {
            want(f.ops[i].layer, op_shown(f.ops[i]));
        }
    }
    uint16_t warm[4], keys[kLandKeys];
    int nk = 0;
    int nw = h.warm(warm, 4);
    for (int k = 0; k < nw; k++) {
        want(warm[k], false);
        int key = painted_key(warm[k]);
        key = key ? key : twins_->key(warm[k]);
        if (key > 0 && nk < 4)
            keys[nk++] = (uint16_t)key;
    }
    nk += h.land(keys + nk, kLandKeys - nk);
    if (nk || !warm_[(int)Warm::Move].empty())
        this->warm(Warm::Move, keys, nk);
    int64_t own = std::max<int64_t>(std::max(tick_, hold_tick_) - (ahead_used_ - spent_[(int)Spend::Press]), 0);
    own = std::min(own, tick_ - ups_.hook);
    int64_t was = own;
    h.first(p, own);
    budget -= was - own;
    const bool clock = named_end_ >= 0;
    tick_own_ = budget;
    tick_from_ = table_.upload();
    ups_.budget = budget;
    strips(f, src, budget);
    uint64_t pu = table_.upload();
    int64_t left = paint(f, src, warm, nw, budget,
                         unshown_         ? (int64_t)board::kGpuPoolKb * 1024
                         : !run_.in_hold ? run_paint_
                         : list_hold_    ? 3 * paint_tick_
                                         : -1,
                         false, ups_.room, h.live_later());
    ups_.paint = (int64_t)(table_.upload() - pu);
    auto owed = [&] {
        int64_t own = clock ? tick_left() : budget;
        bool done = h.owed(p, own);
        budget = clock ? tick_left() : own;
        return done;
    };
    if (clock)
        budget = tick_left();
    masters(f, src, budget);
    if (clock)
        budget = tick_left();
    bool paid = owed();
    uint64_t sent = table_.upload();
    uint32_t misses = paths_.warmmiss, skips = table_.skips();
    for (int pass = 0; pass < 3 && budget > 0; pass++)
        for (int k = 0; k < n && budget > 0; k++) {
            GpuLayer* l = twins_->twin(ids[k]);
            int key = twins_->key(ids[k]);
            bool fresh = !whole(key, gpu_key((uint16_t)key, *l));
            bool fit = key != gl::MvB1 && !l->band &&
                       (int64_t)(l->t.h - l->rows) * l->t.w * (int64_t)sizeof(uint32_t) <= budget;
            if (pass != (fit ? 0 : fresh ? 1 : 2))
                continue;
            int64_t was = budget;
            upload(key, *l, budget);
            if (l->rows < l->t.h && !ups_.miss_key) {
                ups_.miss_key = key;
                ups_.miss_rows = l->rows;
                ups_.miss_h = l->t.h;
                ups_.miss_budget = was;
            }
        }
    for (int k = 0; k < n && clock; k++) {
        GpuLayer* l = twins_->twin(ids[k]);
        if (!on[k] || l->rows >= l->t.h)
            continue;
        int key = twins_->key(ids[k]);
        by_clock((int64_t)l->t.w * (int64_t)sizeof(uint32_t),
                 [&](int64_t& part) { return upload(key, *l, part); });
        bool copied = edge_ && key == gl::MvB0 && !run_.in_hold && !run_.rest && run_.path == GpuPath::None;
        if (int64_t left = (int64_t)(l->t.h - l->rows) * l->t.w * (int64_t)sizeof(uint32_t);
            copied && left > 0 && l->avail >= l->t.h)
            upload(key, *l, left);
        ups_.miss_key = 0;
    }
    if (clock)
        budget = tick_left();
    for (int k = 0; k < n && !ups_.miss_key; k++)
        if (const GpuLayer* l = twins_->twin(ids[k]); l->rows < l->t.h) {
            ups_.miss_key = twins_->key(ids[k]);
            ups_.miss_rows = l->rows;
            ups_.miss_h = l->t.h;
            ups_.miss_budget = budget;
        }
    twins_owed_ = 0;
    for (int k = 0; k < n; k++)
        if (const GpuLayer* l = twins_->twin(ids[k]); l->rows < l->t.h)
            twins_owed_ += (int64_t)(l->t.h - l->rows) * l->t.w * (int64_t)sizeof(uint32_t);
    ups_.twins = (int64_t)(table_.upload() - sent);
    ups_.warmmiss = paths_.warmmiss - misses;
    ups_.skips = table_.skips() - skips;
    if (!paid)
        owed();
    if (clock && run_.in_hold) {
        uint16_t due[4];
        for (int i = 0, k = h.due(due, (int)std::size(due)); i < k; i++) {
            int64_t own = std::max(named_bytes(), tick_left());
            warm_now(due[i], own, 0, named_end_);
        }
        budget = tick_left();
    }
    tick_over_ = clock && ((int64_t)(table_.upload() - tick_from_) > std::max<int64_t>(tick_own_, 0) ||
                           prof::mono_ns() >= named_end_);
    named_end_ = -1;
    const int64_t given = roomy_ && !run_.in_hold ? frame_room(budget) : budget;
    int64_t rest = given;
    h.after(p, rest);
    budget -= given - rest;
    if constexpr (kCopyClasses > 0) {
        uint16_t due[4], due_keys[4];
        int nd = 0;
        for (int i = 0, k = h.due(due, (int)std::size(due)); i < k; i++)
            if (int key = master_key(due[i]))
                due_keys[nd++] = (uint16_t)key;
        table_.own_due(due_keys, nd);
    }
    budget = std::min(budget, cap - (int64_t)(table_.upload() - at));
    budget = std::min(budget, std::max<int64_t>(ups_.room - (int64_t)(table_.upload() - at), 0));
    left = std::min(left, paint_tick_ - (painted_ - p0));
    if (!late_warm || run_.in_hold)
        ups_.warm = warm_up(budget, left, true, -1, 0, &h);
}

int64_t GlBackend::on_time_room(const Presenter& p) const
{
    bool none = start_held();
    if (!none && (run_.lower < 0 || !run_.first))
        return 0;
    int64_t now = prof::mono_ns(), due = now;
    uint32_t seq = 0;
    int64_t gpu = p.gpu_last_ns(now, due, seq), window = std::min(due - now, p.scan_period_ns());
    if (none)
        return kGpuSendRate * std::max<int64_t>(0, window) / 1000000;
    if (gpu < 0 || (int32_t)(seq - run_.first) < 0)
        return 0;
    return kGpuSendRate * std::max<int64_t>(0, window - gpu - run_.lower) / 1000000;
}

GpuUps GlBackend::ups_of(uint32_t seq) const
{
    for (const GpuUps& u : ups_ring_)
        if (u.seq == seq)
            return u;
    return GpuUps{};
}

GlLowered GlBackend::lower(const Frame& f, const FrameSources& src, GlFrameCmd& c)
{
    return gl_lower(f, src, src_, c);
}

GlBackend::LeftOp* GlBackend::left_of(const char* label, const Op& o)
{
    for (LeftOp& l : lefts_)
        if (l.on && l.id == o.id && l.layer == o.layer && std::strcmp(l.label, label) == 0)
            return &l;
    return nullptr;
}

const char* GlBackend::left_why(const Frame& f, GlLowered lw)
{
    int at = left_at();
    if (lw == GlLowered::Ok || at < 0 || at >= f.n)
        return nullptr;
    if (pool_fail_ && (lw == GlLowered::Missing || lw == GlLowered::Flatten || pool_layer_ == miss_.layer))
        return kGpuFailName[kFailPool];
    if (lw == GlLowered::Hold)
        return left_late_ || left_of(f.label, f.ops[at]) ? "late" : nullptr;
    if (lw != GlLowered::Missing)
        return !cpu_frames() && (lw == GlLowered::Paint || lw == GlLowered::Flatten) ? "no form" : nullptr;
    if (miss_.why == 1 || miss_.why == 2 || miss_.why == 6)
        return kGpuFailName[miss_.why == 1 ? kFailPart : miss_.why == 2 ? kFailRects : kFailFold];
    Op q = f.ops[at];
    q.layer = miss_.layer;
    if (miss_.why == 7 || miss_.why == 9 || twins_->refused(f.ops[at]))
        return kGpuFailName[kFailRefused];
    const GpuLayer* l = twins_->twin(miss_.layer);
    bool short_of = l && !l->over && (!l->painted || l->rows < l->t.h);
    const bool key = chain_key(q) > 0;
    if (key && !short_of)
        return kGpuFailName[kFailKey];
    if (cpu_frames())
        return nullptr;
    return !key ? "no form" : left_late_ ? "late" : nullptr;
}

void GlBackend::left_note(const Frame& f, int at, const char* why)
{
    Op q = at < f.n ? f.ops[at] : Op{};
    if (left_of(f.label, q))
        return;
    LeftOp* l = std::find_if(std::begin(lefts_), std::end(lefts_), [](const LeftOp& e) { return !e.on; });
    if (l == std::end(lefts_))
        l = &lefts_[left_at_++ % std::size(lefts_)];
    *l = LeftOp{f.label, why, q.id, q.layer, true};
    if (left_said_ >= kLeftSays)
        return;
    left_said_++;
    int key = at < f.n ? chain_key(q) : 0;
    GpuSlotSize c = key > 0 ? shape(key) : GpuSlotSize{};
    fprintf(stderr, "funeos: gl left out %s: %s, op %d of %d id %u layer %u key %d class %d %dx%d\n", f.label, why, at,
            f.n, (unsigned)q.id, (unsigned)q.layer, key, key > 0 ? gpu_key_def(key).cls : -1, c.w, c.h);
}

void GlBackend::left_flat(const Frame& f, const char* why)
{
    for (int i = 0; i < f.n; i++)
        if (f.ops[i].kind == OpKind::Group && gpu_group_key(f.ops[i].layer) == flat_.key) {
            left_note(f, i, why);
            if (LeftOp* l = left_of(f.label, f.ops[i]))
                l->flat = true;
        }
}

GlLowered GlBackend::lower_left(Frame& f, const FrameSources& src, GlStale& stale)
{
    int was[Frame::kOps] = {};
    auto leave = [&](int i, const char* why) {
        if (left_[(size_t)i])
            return false;
        left_note(f, i, why);
        left_.set((size_t)i);
        was[i] = std::exchange(f.ops[i].a, 0);
        return true;
    };
    left_.reset();
    for (int i = 0; i < f.n && left_ask_.any(); i++)
        if (left_ask_[(size_t)i])
            leave(i, kGpuFailName[kFailPool]);
    for (int i = 0; i < f.n; i++)
        if (const LeftOp* l = f.ops[i].kind == OpKind::Group ? left_of(f.label, f.ops[i]) : nullptr; l && l->flat)
            leave(i, l->why);
#if FD_DEVCTL
    auto forced = [&](int& left, auto is) {
        int at = left > 0 ? f.n - 1 : -1;
        while (at >= 0 && (f.ops[at].kind != OpKind::Quad || f.ops[at].a <= 0 || !is(f.ops[at])))
            at--;
        left -= at >= 0 && leave(at, "forced");
    };
    auto keyed = [&](const Op& o) { return chain_key(o) > 0; };
    if (std::strcmp(f.label, "overlay") == 0)
        forced(dev_late_, keyed);
    if (f.flags & kFrameEnd)
        forced(dev_end_, keyed);
    forced(dev_shade_, [](const Op& o) { return o.layer == kTailNpShade; });
#endif
    GlLowered lw = GlLowered::Ok;
    GlStale known;
    for (const LeftOp& l : lefts_)
        for (int i = 0; l.on && i < f.n; i++)
            if (f.ops[i].id == l.id && f.ops[i].layer == l.layer && std::strcmp(l.label, f.label) == 0)
                known.set((size_t)i);
    for (;;) {
        pool_fail_ = nostale_held_ = stand_used_ = false;
        GlStale over = known & ~left_;
        lw = gl_lower(f, src, src_, cmd_, &stale, &miss_, &flat_, true, &over);
        for (int i = 0; i < f.n && over.any(); i++)
            if (over[(size_t)i])
                leave(i, "late");
        if (over.any())
            continue;
        const char* why = lean_ ? nullptr : left_why(f, lw);
        if (!why || !leave(left_at(), why))
            break;
    }
    for (int i = 0; i < f.n && left_.any(); i++)
        if (left_[(size_t)i])
            f.ops[i].a = was[i];
    pool_fail_ = false;
    if (lw == GlLowered::Ok && miss_.cut >= 0)
        left_note(f, miss_.cut, kGpuFailName[kFailCap]);
    return lw;
}

bool GlBackend::left_land(Frame& f)
{
    bool cut = miss_.cut >= 0, any = left_.any();
    for (LeftOp& l : lefts_) {
        bool here = l.on && std::strcmp(l.label, f.label) == 0;
        if (!l.on || (here && cut && std::strcmp(l.why, kGpuFailName[kFailCap]) == 0))
            continue;
        int at = here ? 0 : f.n;
        while (at < f.n && !(left_[(size_t)at] && f.ops[at].id == l.id && f.ops[at].layer == l.layer))
            at++;
        if (at == f.n)
            l = LeftOp{};
    }
    uint64_t form = 14695981039346656037ull;
    for (int i = 0; i < f.n && any; i++) {
        Rect r = op_bounds(f.ops[i]);
        for (int v : {(int)f.ops[i].id, f.ops[i].a, r.x0, r.y0, r.x1, r.y1, (int)f.ops[i].xf.x, (int)f.ops[i].xf.y})
            form = (form ^ (uint32_t)v) * 1099511628211ull;
    }
    if (std::exchange(left_form_, form) != form)
        left_asks_ = std::min(left_asks_, kLeftAsks - kLeftAfter);
    if (!any || std::strcmp(left_run_, f.label) != 0)
        left_seen_.reset();
    if ((left_ & ~left_seen_).any() || !any)
        left_asks_ = 0;
    left_seen_ |= left_;
    left_run_ = f.label;
    bool again = any && left_asks_ < kLeftAsks;
    left_asks_ += again;
    left_owed_ = cut || (any && !again);
    if (again)
        gl_mark_stale(f, left_);
    return again;
}

bool GlBackend::old_known(const Frame& f) const
{
    return old_asks_ >= kLeftAsks && std::strcmp(old_run_, f.label) == 0;
}

bool GlBackend::old_warm(const Frame& f, const GlStale& stale) const
{
    for (int i = 0; i < f.n; i++)
        if (stale[(size_t)i] && !in_sets(f.ops[i].layer))
            return false;
    return true;
}

bool GlBackend::old_same(const Frame& f, const FrameSources& src, const GlStale& stale) const
{
    for (int i = 0; i < f.n; i++) {
        if (!stale[(size_t)i])
            continue;
        const Op& o = f.ops[i];
        int key = o.kind == OpKind::Quad ? chain_key(o) : 0, stride = 0;
        uint32_t ver = 0, layer = 0;
        if (key <= 0 || key >= (int)master_.size() || !master_[(size_t)key].stale_start || gpu_half(key) ||
            !table_.now(key, &stride, false, nullptr, &ver, &layer) ||
            layer != gpu_key((uint16_t)key, master_[(size_t)key].l))
            return false;
        Rect parts[DamageLog::kParts];
        int n = src.damage_bands(o.layer, ver, o.version, parts, DamageLog::kParts);
        if (n < 0)
            n = src.damage(o.layer, ver, o.version, parts[0]) ? 1 : -1;
        Rect in = o.src.grow(o.sample == Sample::Linear || o.turn);
        if (n < 0 || std::any_of(parts, parts + n, [&](Rect r) { return !r.intersect(in).empty(); }))
            return false;
    }
    return true;
}

bool GlBackend::old_land(const Frame& f, const GlStale& stale)
{
    if (!stale.any() || std::strcmp(old_run_, f.label) != 0) {
        old_asks_ = old_posts_ = 0;
        old_said_ = false;
    }
    old_run_ = f.label;
    if (!stale.any())
        return false;
    int at = -1;
    uint64_t form = 14695981039346656037ull, got = table_.upload() + (uint64_t)painted_;
    for (int i = f.n - 1; i >= 0; i--)
        if (stale[(size_t)i]) {
            at = i;
            for (uint32_t v : {(uint32_t)f.ops[i].id, (uint32_t)f.ops[i].layer, f.ops[i].version & 0x7FFFFFFFu})
                form = (form ^ v) * 1099511628211ull;
        }
    bool other = std::exchange(old_form_, form) != form, more = std::exchange(old_got_, got) != got;
    old_posts_ = other ? 0 : std::min(old_posts_ + 1, kOldPosts);
    if (old_posts_ == kOldPosts)
        old_asks_ = kLeftAsks;
    else if (other || more)
        old_asks_ = std::min(old_asks_, kLeftAsks - kLeftAfter);
    if (old_asks_ < kLeftAsks) {
        old_asks_++;
        return true;
    }
    if (at >= 0 && left_said_ < kLeftSays && !std::exchange(old_said_, true)) {
        left_said_++;
        fprintf(stderr, "funeos: gl old picture %s: op %d of %d id %u layer %u key %d, not asked for again\n", f.label,
                at, f.n, (unsigned)f.ops[at].id, (unsigned)f.ops[at].layer, chain_key(f.ops[at]));
    }
    return false;
}

GlBackend::Try GlBackend::attempt(Frame& f, const FrameSources& src, Presenter& p, FrameHooks& h, const ShowOpts& o,
                                  GlStale& stale, bool skip)
{
    stand_on_ = stand_on_ && stand_idle_ < kStandTicks;
    stale.reset();
    miss_ = GlMiss{};
    ups_ = GlUps{ahead_used_, spent_[(int)Spend::Ahead], spent_[(int)Spend::Prep] + spent_[(int)Spend::Press]};
    leaned_ = false;
    const bool lean = skip && o.lean && !due_ && run_.path == GpuPath::Gpu &&
                      !(dev_late_ | dev_misfit_ | dev_shade_ | dev_end_);
    if (!lean)
        collect(f, src);
    uint64_t sent = ups_.from = table_.upload();
    int g = h.gpu(p);
    ups_.hook = (int64_t)(table_.upload() - sent);
    why_ = g == 0 ? 1 : 2;
    if (g == 0)
        return Try::Slot;
    int64_t budget = std::max(tick_, hold_tick_) - ahead_used_, cap = tick_ - ahead_used_ - ups_.hook;
    ups_.room = on_time_room(p);
    const int64_t at = room_at_ = prof::mono_ns();
    int64_t end = post_end(at);
    const bool held = run_.in_hold && (!o.spare || start_held()),
               opens = !run_.in_hold && !o.spare && !run_.rest && run_.path == GpuPath::None,
               own = o.timed && run_.path != GpuPath::Cpu &&
                     (o.lead >= 0 || o.newest || (run_.path == GpuPath::Gpu && run_.first));
    ups_.left_ns = end < 0 ? -1 : std::max<int64_t>(end - at, 0);
    constexpr int64_t kHoldLeastNs =
        (kGpuUpTick + 2 * (int64_t)gl::kScreenSlotW * kGpuPageBand * (int64_t)sizeof(uint32_t)) * 1000000 /
        kGpuSendRate;
    if (held && end >= 0 && end - at < kHoldLeastNs) {
        end = p.gpu_vblank(at) - kGpuPostSlackNs;
        end += end - at < kHoldLeastNs ? p.scan_period_ns() : 0;
        if (log_info_on() && !std::exchange(run_.long_said, true))
            log_info("funeos: gl hold %s: %lld us to the refresh, sent for %lld us\n", run_.label,
                     (long long)ups_.left_ns / 1000, (long long)(end - at) / 1000);
    }
    named_end_ = (held || opens || own) && end > at ? end : -1;
    ahead_end_ = o.timed && o.lead < 0 ? at + ups_.room * 1000000 / kGpuSendRate - kGpuPostSlackNs : -1;
    if (ahead_end_ <= at)
        ahead_end_ = -1;
    strict_ = run_.path == GpuPath::None || o.lead >= 0;
    stop_ = o.stop;
    roomy_ = o.roomy;
    run_.uploads = true;
    if (lean) {
        named_end_ = -1;
        tick_over_ = false;
    } else if (o.cpu_run_uploads || run_.path != GpuPath::Cpu) {
        uploads(f, src, p, budget, cap, h,
                o.late_warm && !(o.late_floor && window_dry_) && kOpenAfterPost && run_.path != GpuPath::Cpu);
    } else {
        ups_.warm = warm_up(cap, paint_tick_, true);
    }
    why_ = 3;
    if (g < 0 && !left_late_)
        return Try::Hold;
#ifndef FD_ALSA
    why_ = 6;
    if (force_ > 0) {
        force_--;
        return force_kind_ == 1 ? Try::Cap : force_kind_ == 2 ? Try::Paint : Try::Hold;
    }
#endif
    why_ = 4;
    named_high(f.label);
    lower_at_ = prof::mono_ns();
    lean_ = lean;
    GlLowered lw = lower_left(f, src, stale);
    lean_ = false;
    if (lean) {
        leaned_ = lw == GlLowered::Ok && !stale.any() && !left_.any() && !stand_used_ && drawn_kept();
#if FD_DEVCTL
        if (leaned_ && dev_lean_ && log_info_on()) {
            const auto was = std::make_unique<GlFrameCmd>(cmd_);
            const std::vector<uint16_t> keys = cur_;
            Try t = attempt(f, src, p, h, o, stale, false);
            lean_check(*was, keys, t);
            return t;
        }
#endif
        return leaned_ ? Try::Ok : attempt(f, src, p, h, o, stale, false);
    }
    if (nostale_held_) {
        paths_.failed[kFailNpRest]++;
        if (log_info_on() && !std::exchange(run_.nostale_said, true)) {
            uint32_t v[2] = {}, l[2] = {};
            int stride = 0;
            for (int b = 0; b < 2; b++)
                table_.now(nostale_key_, &stride, b == 1, nullptr, &v[b], &l[b]);
            log_info("funeos: gl %s held: key %d op version %u, buffers layer %u version %u and layer %u version %u\n",
                     f.label, nostale_key_, nostale_ver_, l[0], v[0], l[1], v[1]);
        }
    }
    if (pool_fail_ || no_key_)
        return Try::Pool;
    if (rows_wait_)
        return Try::Hold;
    switch (lw) {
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
    static const char* const kTry[] = {"ok",   "stale", "hold",  "cap",    "paint",
                                       "slot", "gone",  "moved", "direct", "pool"};
    static const char* const kWhy[] = {"",         "pan prep refused", "twins bad", "prep hold",
                                       "lowering", "unready post",     "forced",    "no quad source"};
    static const char* const kMiss[] = {"",     "retained part", "fill rects",        "no source",
                                        "held", "rows short",    "folded not a quad", "toned not opaque", "ground",
                                        "apart from its ground"};
    char more[160] = "";
    if (why_ == 4 && miss_.op >= 0) {
        Op q = f.ops[miss_.op];
        q.layer = miss_.layer;
        int key = chain_key(q);
        const GpuLayer* l = twins_->twin(miss_.layer);
        const char* miss = kMiss[(size_t)miss_.why < std::size(kMiss) ? miss_.why : 0];
        std::snprintf(more, sizeof more, ", op %d id %u layer %u key %d %s (painted %d over %d rows %d of %d)",
                      miss_.op, (unsigned)miss_.id, (unsigned)miss_.layer, key, miss,
                      l ? (int)l->painted : -1, l ? (int)l->over : -1, l ? l->rows : -1, l ? l->t.h : -1);
    } else if (why_ == 4 && t == Try::Stale && stale) {
        for (int i = 0; i < f.n; i++)
            if ((*stale)[(size_t)i]) {
                std::snprintf(more, sizeof more, ", op %d id %u layer %u key %d stale", i, (unsigned)f.ops[i].id,
                              (unsigned)f.ops[i].layer, chain_key(f.ops[i]));
                break;
            }
    }
    const char* why = kWhy[why_ < 8 ? why_ : 0];
    fprintf(stderr, "funeos: gl cpu %s: %s%s%s%s\n", f.label, kTry[(int)t], *why ? ", " : "", why, more);
}

int GlBackend::say_key(Try t, int why) { return kSayTry + 16 * (int)t + why; }

int GlBackend::down_of(const Presenter& p) const { return !p.gpu_up() ? 1 : 2; }

void GlBackend::say_down(const Frame& f, int cause) const
{
    static const char* const kDown[] = {"twins bad", "gpu down", "not open"};
    fprintf(stderr, "funeos: gl cpu %s: not up, %s\n", f.label, kDown[cause]);
}

bool GlBackend::cpu_onset(const char* label, int key)
{
    gpu_said_run_ = 0;
    int n = (int)std::size(said_);
    for (int i = 0; i < std::min(said_n_, n); i++)
        if (said_[i].key == key && std::strcmp(said_[i].label, label) == 0)
            return false;
    if (said_n_ < n) {
        said_[said_n_++] = Said{label, key};
        return true;
    }
    if (said_n_ == n) {
        said_n_++;
        fprintf(stderr, "funeos: gl cpu: %d reasons said, the rest unsaid until a run of gpu frames\n", n);
    }
    return false;
}

void GlBackend::page_cpu(const char* why)
{
    paths_.page++;
    if (cpu_onset("page", kSayPage))
        fprintf(stderr, "funeos: gl cpu page: %s, drawn by the page on the cpu\n", why);
}

void GlBackend::page_owed(const char* page, const char* owed)
{
    undrawn_ = owed ? undrawn_ + 1 : 0;
    if (undrawn_ == kUndrawnTicks)
        fprintf(stderr, "funeos: gl page undrawn: %s, %s owed for %u ticks, no frame takes it\n", page, owed, undrawn_);
}

void GlBackend::tally(Cls c, GpuFail r)
{
    cls_ = true;
    switch (c) {
    case Cls::NoForm:
        paths_.noform++;
        break;
    case Cls::Moved:
        paths_.moved++;
        break;
    case Cls::Down:
        paths_.down++;
        break;
    case Cls::Failed:
        paths_.failed[r < kGpuFails ? r : kFailKey]++;
        break;
    }
}

void GlBackend::tally_post(GpuPost r, GpuWhy w)
{
    if (r == GpuPost::Mixed)
        tally(w == GpuWhy::AfterPresent ? Cls::NoForm : Cls::Failed, kFailScope);
    else
        tally(Cls::Failed, w == GpuWhy::Table ? kFailTable : kFailDraws);
}

void GlBackend::tally_try(const Frame& f, Try t)
{
    switch (t) {
    case Try::Direct:
        tally(Cls::NoForm);
        return;
    case Try::Moved:
    case Try::Gone:
        tally(Cls::Moved);
        return;
    case Try::Hold:
        tally(Cls::Failed, kFailHold);
        return;
    case Try::Stale:
        tally(Cls::Failed, kFailStale);
        return;
    case Try::Cap:
        tally(Cls::Failed, kFailCap);
        return;
    case Try::Pool:
        tally(Cls::Failed, kFailPool);
        return;
    case Try::Paint:
        if (miss_.paint >= 0 && miss_.paint < f.n && twins_->refused(f.ops[miss_.paint]))
            tally(Cls::Failed, kFailRefused);
        else
            tally(Cls::NoForm);
        return;
    case Try::Ok:
        tally(Cls::Moved);
        return;
    case Try::Slot:
        break;
    }
    if (why_ == 1) {
        tally(Cls::Failed, kFailPrep);
    } else if (why_ == 2) {
        tally(Cls::Failed, kFailTwins);
    } else if (why_ != 4 || miss_.op < 0 || miss_.op >= f.n) {
        tally(Cls::Failed, kFailKey);
    } else if (miss_.why == 1) {
        tally(Cls::Failed, kFailPart);
    } else if (miss_.why == 2) {
        tally(Cls::Failed, kFailRects);
    } else if (miss_.why == 6) {
        tally(Cls::Failed, kFailFold);
    } else if (miss_.why == 7 || miss_.why == 9) {
        tally(Cls::Failed, kFailRefused);
    } else {
        Op q = f.ops[miss_.op];
        q.layer = miss_.layer;
        if (twins_->refused(f.ops[miss_.op]))
            tally(Cls::Failed, kFailRefused);
        else if (chain_key(q) > 0)
            tally(Cls::Failed, kFailKey);
        else
            tally(Cls::NoForm);
    }
}

void GlBackend::drop_held()
{
    scheme_held_ = false;
    if (due_) {
        paths_.failed[kFailDrop]++;
        log_info("funeos: gl drop held %s: try %u why %u\n", run_.label, (unsigned)held_.t, (unsigned)held_.why);
    }
    run_.in_hold = false;
    due_ = false;
    owed_ = {};
}

void GlBackend::supersede(Rect r)
{
    if (!due_ || owed_.empty() || r.x0 > owed_.x0 || r.y0 > owed_.y0 || r.x1 < owed_.x1 || r.y1 < owed_.y1)
        return;
    paths_.superseded++;
    log_info("funeos: gl superseded %s: try %u why %u\n", run_.label, (unsigned)held_.t, (unsigned)held_.why);
    due_ = false;
    owed_ = {};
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
    case Try::Direct:
        paths_.direct++;
        break;
    case Try::Pool:
        paths_.pool++;
        break;
    default:
        paths_.slot++;
        break;
    }
}

bool GlBackend::land_skip(Presenter& p, Land& land)
{
    land = Land::None;
    Run& run = run_;
    if (p_ != &p || !run.run || !run.post || run.path != GpuPath::Gpu)
        return false;
    if (run.land && !run.post_stale && !run.end_posted) {
        due_ = false;
        owed_ = {};
        run.post = 0;
        land = Land::Whole;
        return false;
    }
    GpuLand l = run.land && !run.post_stale ? p.gpu_land(run.post) : GpuLand::Gone;
    due_ = l == GpuLand::Wait;
    if (due_)
        return true;
    owed_ = {};
    run.post = 0;
    if (l == GpuLand::Gone) {
        land = Land::Whole;
        paths_.paint++;
        return false;
    }
    land = Land::End;
    return true;
}

void GlBackend::lost()
{
    scheme_end();
    if constexpr (board::kGlUpSpans > 0)
        if (kGpuNpMixFlatKey < (int)master_.size())
            master_[(size_t)kGpuNpMixFlatKey].known = false;
    if (up())
        return;
    if (run_.path == GpuPath::Gpu) {
        run_.path = GpuPath::Cpu;
        run_.lost = true;
        paths_.path++;
    }
    for (int k = 1; k < (int)paint_.size(); k++)
        if (paint_[(size_t)k].secret) {
            if (bound(k))
                evict(k);
            paint_wipe(paint_[(size_t)k]);
        }
}

void GlBackend::tick(bool animating)
{
    if (!animating)
        run_.seq = 0;
    if (!animating || !framed_) {
        ahead_used_ = 0;
        std::fill_n(spent_, 4, 0);
    } else {
        ahead_used_ -= spent_[(int)Spend::Ahead];
        spent_[(int)Spend::Ahead] = 0;
    }
    rest_up_ = 0;
    sent_keys_.clear();
    rest_due_ = !animating;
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
    if (probe_none_ && p.gpu_up()) {
        count(Try::Slot);
        tally(Cls::NoForm);
    } else if (probe_none_) {
        if (gl_route(board::GlKey::NotUp) != board::GlRoute::CpuSession || !p.gpu_off())
            return false;
        tally(p.gpu_up() ? Cls::Failed : Cls::Down, kFailTwins);
    }
    return probe_none_;
}

template <class P> bool GlBackend::part_of(const void* ctx, const Op& o, uint8_t why)
{
    const GlBackend& g = *static_cast<const GlBackend*>(ctx);
    if (g.twins_->refused(o))
        return false;
    if (why == 0)
        return true;
    const GpuLayer* l = g.twins_->twin(o.layer);
    if (why == 3)
        return g.chain_key(o) == 0 || (l && !l->over && (!l->painted || l->rows < l->t.h));
    return why == 5 && l && !l->over;
}

template <class P, class S>
int64_t GlBackend::part_paint(P& q, const Frame& f, const FrameSources& src, S& p)
{
    static_assert(S::kParts >= kGlParts, "the presenter stages a row set for every part rect");
    if (q.nparts == 0) {
        q.nprev = 0;
        return -1;
    }
    Rect dmg = (f.flags & kFrameFull) || f.damage.empty() ? kScreen : f.damage.intersect(kScreen);
    bool same = q.prev_at == q.part_at && q.prev_id == q.part_id;
    Rect painted[kGlParts];
    Canvas c(p.draw_target());
    int64_t px = 0;
    bool ok = true;
    for (int k = 0; k < q.nparts; k++) {
        const Rect& r = q.parts[k];
        bool kept = false;
        for (int j = 0; j < q.nprev && same && !kept; j++)
            kept = r.x0 >= q.prev[j].x0 && r.y0 >= q.prev[j].y0 && r.x1 <= q.prev[j].x1 && r.y1 <= q.prev[j].y1;
        Rect a = kept ? r.intersect(dmg) : r;
        if (a.empty())
            continue;
        c.set_clip(a);
        c.fill(a, f.ground & 0xFFFFFF);
        cpu_draws_ = true;
        ok = frame_draw_ops(f, 0, q.part_at + 1, c, src, cpu_.scratch()) && ok;
        cpu_draws_ = false;
        painted[k] = a;
        px += (int64_t)(a.x1 - a.x0) * (a.y1 - a.y0);
    }
    std::copy(q.parts, q.parts + q.nparts, q.prev);
    q.nprev = q.nparts;
    q.prev_at = q.part_at;
    q.prev_id = q.part_id;
    p.gpu_part(q.parts, painted, q.nparts);
    if (!ok && !std::exchange(parts_said_, true))
        fprintf(stderr, "funeos: gl parts %s: ops to op %d did not draw, op id %u, layer %u\n", run_.label, q.part_at,
                (unsigned)f.ops[q.part_at].id, (unsigned)f.ops[q.part_at].layer);
    if (log_frames_on())
        log_info("funeos: gl parts %s: %d rects to op %d, %lld px painted, op id %u, layer %u\n", run_.label, q.nparts,
                 q.part_at, (long long)px, (unsigned)f.ops[q.part_at].id, (unsigned)f.ops[q.part_at].layer);
    return px;
}

int64_t GlBackend::begin_budget() const { return kGpuBeginBytes; }

int64_t GlBackend::frame_room(int64_t budget) const
{
    if constexpr (board::kGlUpSpans > 0 || board::kGlOwnCopy)
        return budget;
    const int64_t end = room_at_ + ups_.room * 1000000 / kGpuSendRate - kGpuPostSlackNs;
    return std::max(budget, kGpuSendRate * ((end - prof::mono_ns()) / 2) / 1000000);
}

bool GlBackend::joins(const Frame& f, uint64_t seq) const
{
    return !rest_ && run_.seq + 1 == seq && (f.run ? run_.run == f.run : run_.phase == f.phase) &&
           std::strcmp(run_.label, f.label) == 0;
}

Shown GlBackend::run(Frame& f, const FrameSources& src, Presenter& p, int64_t now, FrameHooks& h, const ShowOpts& o,
                     const GlPostParts& parts)
{
    bool full = false;
    Run& run = run_;
    bool quiet = false, fresh = !joins(f, o.seq) || anew_;
    rest_ = anew_ = false;
    if (fresh) {
        uint32_t from = std::exchange(run_from_, table_.commits());
        if (!edge_ || !edge_holds_ || std::strcmp(edge_label_, f.label) != 0) {
            edge_end("frame");
            if constexpr (kCopyClasses > 0) {
                edge_ = edge_quiet_ && !(f.flags & kFramePan);
                edge_label_ = f.label;
                edge_holds_ = edge_copies_ = 0;
                edge_since_ = from;
            }
        }
        run = Run{};
        run.label = f.label;
        run.phase = f.phase;
        run.run = f.run;
        run.rest = (f.flags & kFrameRest) != 0;
    }
    run.seq = o.seq;
    if (open_)
        flats_lost();
    bool up = this->up();
    GlStale stale;
    why_ = 0;
    miss_ = GlMiss{};
    static_assert(gl_route(board::GlKey::NotUp) == board::GlRoute::Held ||
                      gl_route(board::GlKey::NotUp) == board::GlRoute::CpuSession,
                  "a frame holds while the helper starts and draws on the cpu once the gpu is off for the player");
    static_assert(gl_route(board::GlKey::Lost) == (board::kGlLoss == board::GlLoss::End ? board::GlRoute::End
                                                                                         : board::GlRoute::CpuSession),
                  "a lost helper ends the player or leaves the boot to the cpu");
    static_assert(gl_route(board::GlKey::Part) == board::GlRoute::CpuFrame ||
                      gl_route(board::GlKey::Part) == board::GlRoute::Layer,
                  "a direct part is drawn on the cpu or its layer");
    static_assert(gl_route(board::GlKey::Part) != board::GlRoute::Layer || Presenter::kScanCopy,
                  "a part routed to the screen layer takes the window presenter, which draws its cpu frame there");
    id_ops_.clear();
    snapped_ = 0;
    run.uploads = false;
    tick_vbl_ = up ? p.gpu_vblank(prof::mono_ns()) : -1;
    left_.reset();
    left_late_ = false;
    if (run.in_hold && !first_up_) {
        const StallClock& c = stall_clock();
        left_late_ = now - c.start >= kLeftMs ||
                     table_.upload() - warm_aside_ - c.first > (uint64_t)board::kGpuPoolKb * 1024;
    }
    Try t = !up ? Try::Gone : o.cpu ? Try::Direct : attempt(f, src, p, h, o, stale);
    if ((t == Try::Hold || t == Try::Cap || t == Try::Stale) &&
        (o.spare || tick_vbl_ < 0 || run.hold_vbl < 0 || tick_vbl_ - run.hold_vbl > kFrameNs / 2)) {
        run.hold_vbl = tick_vbl_;
        run.holds++;
    }
    if (fresh && log_info_on())
        log_info("funeos: gl run start %s: budget %lld of %lld, ahead %lld, prep %lld\n", f.label,
                 (long long)ups_.budget, (long long)tick_, (long long)ups_.ahead, (long long)ups_.tick_prep);
    ahead_used_ = rest_up_ = 0;
    std::fill_n(spent_, 4, 0);
    framed_ = true;
    static_assert(gl_route(board::GlKey::Stale) == board::GlRoute::LastWhole,
                  "a stale post has the last whole version arm only");
    bool lowered = t == Try::Ok || t == Try::Stale, post = false;
    auto owe = [&] { return (f.flags & kFrameFull) || f.damage.empty() ? kScreen : f.damage.intersect(kScreen); };
    auto own_up = [&] { return table_.upload() - warm_aside_; };
    auto held = [&] {
        if (!run.in_hold)
            stall_clock() = StallClock{own_up(), now};
        held_ = GlHeld{why_, (uint8_t)t, miss_, -1, 0, ups_};
        held_.n = std::exchange(run.in_hold, true) ? holds_ : ++holds_;
        held_.refresh = run.holds;
        for (int i = 0; i < f.n && held_.stale_op < 0; i++)
            if (stale[(size_t)i]) {
                held_.stale_op = i;
                held_.stale_layer = f.ops[i].layer;
            }
        int at = t == Try::Hold && why_ == 4 ? miss_.op : t == Try::Stale ? held_.stale_op : -1;
        if (at >= 0 && at < f.n) {
            Op q = f.ops[at];
            if (at == miss_.op)
                q.layer = miss_.layer;
            int slot = at == miss_.op ? (int)(miss_.slot & ~(kGpuBandSrc | kGpuHeldSrc)) : 0;
            held_.key = slot > 0 && slot < (int)recs_.size() && gpu_key_def(slot).piece ? slot : chain_key(q);
        }
        paths_.hold++;
        due_ = true;
        owed_ = owed_.unite(owe());
        return Shown::Held;
    };
    auto refuse = [&](const char* why) {
        if (std::exchange(refused_, why) != why && refused_said_ < kLeftSays && ++refused_said_)
            fprintf(stderr, "funeos: gl refused %s: %s, the frame is made again\n", run.label, why);
    };
    auto stall = [&] {
        if (!left_late_)
            return held();
        const StallClock& c = stall_clock();
        bool again = stalls_ < kStallRuns, said = stalls_ > kStallRuns;
        stalls_ += !said;
        if (!said && left_said_ < kLeftSays) {
            left_said_++;
            fprintf(stderr, "funeos: gl stall %s: try %u why %u, op %d id %u layer %u, %llu KiB in %lld ms%s%s, %s\n",
                    run.label, (unsigned)t, (unsigned)why_, miss_.op, (unsigned)miss_.id, (unsigned)miss_.layer,
                    (unsigned long long)((own_up() - c.first) / 1024), (long long)(now - c.start),
                    *refused_ ? ", last " : "", refused_,
                    again ? "the run starts anew" : "not asked for again until the screen moves");
        }
        anew_ = left_owed_ = true;
        if (again)
            return held();
        due_ = false;
        owed_ = {};
        return Shown::Gpu;
    };
#ifndef FD_ALSA
    if (wedge_ > 0) {
        wedge_--;
        return held();
    }
#endif
    if (!up) {
        first_up_ = unshown_ = true;
        tally(Cls::Down, kFailTwins);
    }
    if (crash::ended() || (!up && (gl_route(board::GlKey::NotUp) != board::GlRoute::CpuSession || !p.gpu_off())))
        return held();
    if (up && std::exchange(first_up_, false)) {
        run.rest = true;
        stall_clock() = StallClock{own_up(), now};
    }
    scheme_hold_ = scheme_hold_ && up && run.path != GpuPath::Cpu;
    scheme_held_ = scheme_hold_ && (t == Try::Hold || t == Try::Stale);
    if (scheme_held_ && ++scheme_ticks_ > 15) {
        fprintf(stderr, "funeos: gl scheme hold past 15 ticks on %s\n", f.label);
        scheme_end();
    }
    if (scheme_held_)
        return held();
    static_assert(gl_route(board::GlKey::Lead) == board::GlRoute::Held &&
                      gl_route(board::GlKey::Holds) == board::GlRoute::Held &&
                      gl_route(board::GlKey::Post) == board::GlRoute::Held &&
                      gl_route(board::GlKey::Cap) == board::GlRoute::End,
                  "every board holds a late layer and an unready post and cuts a frame past the cap");
    const bool unseen = t == Try::Stale && old_same(f, src, stale), still = unseen && old_warm(f, stale);
    bool same = unseen && run.path == GpuPath::None && run.rest && o.lead < 0;
    bool old = same || (t == Try::Stale && (left_late_ || old_known(f)));
    if (same && log_info_on())
        log_info("funeos: gl start %s: a waiting layer is drawn as it was, its shown part is the same\n", f.label);
    if (up) {
        if (run.path != GpuPath::Cpu &&
            (t == Try::Hold || (t == Try::Stale && !old && (run.path == GpuPath::None || o.lead >= 0))))
            return stall();
        if (!lowered) {
            uint32_t was[kGpuFails];
            std::copy_n(paths_.failed, kGpuFails, was);
            tally_try(f, t);
            int r = (int)(std::mismatch(was, was + kGpuFails, paths_.failed).first - was);
            const GpuLayer* l = r == kFailKey && miss_.op >= 0 && miss_.op < f.n ? twins_->twin(miss_.layer) : nullptr;
            bool unready = l && !l->over && (!l->painted || l->rows < l->t.h);
            if (r < kGpuFails && r != kFailPrep && r != kFailHold && r != kFailStale && !unready) {
                refuse(kGpuFailName[r]);
                return stall();
            }
            if (!cpu_frames())
                return stall();
        }
    }
    if (run.path == GpuPath::None) {
        post = t == Try::Ok || old;
    } else if (run.path == GpuPath::Gpu) {
        post = lowered;
        if (!post) {
            run.path = GpuPath::Cpu;
            run.lost = t == Try::Gone;
            paths_.path++;
            full = true;
        }
    } else {
        post = t == Try::Ok && !run.lost && !run.moved;
    }
    int64_t ahead = -1;
    if constexpr (board::kGlUpSpans > 0)
        if (post && !run.first && f.run)
            ahead = table_.ahead_cap(0);
    auto ahead_back = [&] {
        if constexpr (board::kGlUpSpans > 0)
            if (ahead >= 0)
                table_.ahead_cap(ahead);
    };
    auto flat_fail = [&](GpuPost fr) {
        ahead_back();
        GpuWhy fw = fr == GpuPost::Gone ? p.gpu_why() : GpuWhy::None;
        GpuFail why = flat_fail_of(fw);
        paths_.failed[why]++;
        if (fr == GpuPost::Gone && fw != GpuWhy::Down) {
            refuse(kGpuFailName[why]);
            left_flat(f, kGpuFailName[why]);
        }
        return stall();
    };
    if (post && edge_) {
        int slot = 0;
        uint32_t layer = 0, version = 0;
        if (edge_holds_ >= kGpuEdgeHolds) {
            edge_end("bound");
        } else if (table_.edge_owed(cmd_, edge_since_, slot, layer, version)) {
            if (!edge_holds_)
                log_info("funeos: gl edge %s armed seq %llu: slot %d layer %u ver %u\n", edge_label_,
                         (unsigned long long)o.seq, slot, (unsigned)layer, (unsigned)version);
            bool sent = rest_post(slot, layer, version);
            edge_holds_++;
            edge_copies_ += sent;
            log_info("funeos: gl edge %s copy %d: slot %d layer %u ver %u, posted %d\n", edge_label_, edge_holds_, slot,
                     (unsigned)layer, (unsigned)version, sent ? 1 : 0);
            ahead_back();
            return held();
        } else {
            edge_end("done");
        }
    }
    if (post && flat_.used) {
        uint32_t fseq = 0;
        if (GpuPost fr = p.gpu_flatten(flat_.cmd, flat_.key, flat_.buf, fseq); fr != GpuPost::Posted)
            return flat_fail(fr);
        pass_note(fseq, "group", flat_.key);
        group_posted(fseq);
    }
    if (post) {
        int64_t part_px = -1;
        if constexpr (kGlPartLayer)
            part_px = part_paint(flat_, f, src, p);
        uint32_t seq = 0;
        GlPostParts pp = parts;
        if (!same_rect(Rect{cmd_.damage.x0, cmd_.damage.y0, cmd_.damage.x1, cmd_.damage.y1}, f.damage))
            pp.n = 0;
        pp.screen = gl_solid_covers(cmd_, kScreen, kPortraitW, kPortraitH);
        pp.covers = pp.n && pp.screen;
        pp.label = run.label;
        if (issue_on_)
            cmd_.flags |= kGlCmdIssue;
        table_.quiet(o.quiet, o.quiet_late);
        if constexpr (kCopyClasses > 0)
            near_copies();
        GpuPost r = p.gpu_present(cmd_, pp, seq);
        if (issue_on_ && issue_go_ && r == GpuPost::Posted && --issue_np_ <= 0)
            issue_on_ = false;
        ahead_back();
        int64_t lower_ns = prof::mono_ns() - lower_at_;
        if constexpr (kGlPartLayer)
            p.gpu_part_end();
        if (r == GpuPost::Posted && log_frames_on()) {
            int64_t px = 0, blended = 0, drawn = 0;
            Rect in[4] = {}, united{pp.united.x0, pp.united.y0, pp.united.x1, pp.united.y1};
            int ins = pp.posted ? pp.posted : 1;
            for (int k = 0; k < pp.posted; k++)
                in[k] = Rect{pp.out[k].x0, pp.out[k].y0, pp.out[k].x1, pp.out[k].y1};
            if (!pp.posted)
                in[0] = united;
            uint32_t linear = 0, fills = 0;
            bool list = run.posts++ % 8 == 0 || (f.flags & kFramePan);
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
                int64_t a = 0;
                const int64_t was = drawn;
                auto add = [&](Rect r) {
                    a += r.empty() ? 0 : (int64_t)(r.x1 - r.x0) * (r.y1 - r.y0);
                    for (int k = 0; k < ins; k++)
                        if (Rect q = r.intersect(in[k]); !q.empty())
                            drawn += (int64_t)(q.x1 - q.x0) * (q.y1 - q.y0);
                };
                uint32_t cells = gl_cells(g);
                float sx = (x1 - x0) / (float)std::max(g.sub[0].x1 - g.sub[0].x0, 1);
                float sy = (y1 - y0) / (float)std::max(g.sub[0].y1 - g.sub[0].y0, 1);
                auto px_at = [](float from, float s, int at) { return (int)std::lround(from + s * (float)at); };
                for (const GlCell *k = cmd_.cells + gl_cell_at(g), *end = k + cells; k < end; k++)
                    add(Rect{px_at(x0, sx, k->x0 - g.sub[0].x0), px_at(y0, sy, k->y0 - g.sub[0].y0),
                             px_at(x0, sx, k->x1 - g.sub[0].x0), px_at(y0, sy, k->y1 - g.sub[0].y0)}
                            .intersect(c));
                if (!cells)
                    add(c);
                if (gl_grain(g)) {
                    a /= grain_every(g.mode);
                    drawn = was + (drawn - was) / grain_every(g.mode);
                }
                px += a;
                bool solid = g.op == GlOp::Fill ? (g.color >> 24) == 255 : g.fmt == GlFmt::Opaque;
                bool blend = g.blend == GlBlend::Over && (g.alpha < kGlAlphaOne || !solid);
                if (blend)
                    blended += a;
                std::string of = cells ? " cells " + std::to_string(cells) : gl_grain(g) ? " points" : "";
                if (list)
                    log_info("funeos: gl draw %s %d %u: op %u key %d fmt %u blend %u alpha %u clip %d,%d,%d,%d "
                             "kpx %lld%s%s%s%s\n",
                             run.label, run.posts - 1, d, (unsigned)g.op,
                             g.op == GlOp::Fill ? 0 : (int)(g.src[0] & ~(kGpuBandSrc | kGpuHeldSrc)), (unsigned)g.fmt,
                             (unsigned)g.blend, g.alpha, c.x0, c.y0, c.x1, c.y1, (long long)(a / 1000),
                             blend ? " blended" : "", g.op != GlOp::Fill && (g.src[0] & kGpuBandSrc) ? " band 1" : "",
                             g.op != GlOp::Fill && (g.src[0] & kGpuHeldSrc) ? " held 1" : "", of.c_str());
                linear += g.filter != GlFilter::Nearest;
                fills += g.op == GlOp::Fill;
            }
            log_info("funeos: gl frame %s: %u draws, %lld kpx, %lld kpx blended, %u linear, %u fills, %d parts, "
                     "%lld kpx drawn, %lld kpx ground, target %d, copies %u in %u passes, %lld kpx, deep %d\n",
                     run.label, cmd_.count, (long long)(px / 1000), (long long)(blended / 1000), linear, fills,
                     pp.posted, (long long)(drawn / 1000), (long long)(pp.ground / 1000), pp.target,
                     table_.copies().n, table_.copies().passes, (long long)(table_.copies().px / 1000),
                     p.gpu_flights());
        }
        if (r == GpuPost::Posted) {
            if (part_px >= 0) {
                paths_.parts++;
                paths_.part_px += (uint32_t)part_px;
            }
            stand_on_ = std::exchange(stand_used_, false);
            paths_.stand += stand_on_;
            if (run.path == GpuPath::Cpu) {
                run.moved = true;
                paths_.path++;
            }
            run.path = GpuPath::Gpu;
            refused_ = "";
            run.holds = 0;
            run.hold_vbl = -1;
            run.lower = lower_ns;
            if (seq && !run.first)
                run.first = seq;
            if (seq && log_info_on()) {
                int64_t last = ups_ring_[(ups_at_ - 1) % std::size(ups_ring_)].over;
                GpuUps& u = ups_ring_[ups_at_++ % std::size(ups_ring_)];
                u = GpuUps{seq, ups_.warm, ups_.room, ups_.room_used, lower_ns};
                u.begin = show_tick_;
                u.last = last;
            }
            directed_ = false;
            scheme_hold_ = false;
            stalls_ = 0;
            run.post = p.gpu_posted_seq();
            if (seq) {
                posted_seq_ = seq;
                wait_copy_ = false;
                pass_note(seq, "frame", 0, run.label);
                posted_ = cur_;
                if (!std::exchange(owed_armed_, true))
                    owed_from_ = prof::mono_ns();
                table_.own_go();
            }
            say_sent(run.label);
            h.posted(seq);
            window_dry_ = false;
            bool ahead_rows = o.timed && o.lead < 0;
            if (bool fills = h.fills(); fills || ahead_rows || warm_owed()) {
                int64_t t0 = prof::mono_ns(), until = post_end(t0);
                uint64_t from = table_.upload();
                sized_ = h.sized();
                auto room = [&]() -> int64_t {
                    if (until < 0)
                        return 0;
                    int64_t b = std::min(kGpuSendRate * std::max<int64_t>(until - prof::mono_ns(), 0) / 1000000,
                                         h.tick_cap() - ups_.ahead - (int64_t)(table_.upload() - ups_.from));
                    if constexpr (board::kGlUpSpans > 0)
                        b = std::min(b, kGpuUpTick - table_.ahead_bytes());
                    return std::max<int64_t>(b, 0);
                };
                for (size_t i = 0; i < id_ops_.size() && ahead_rows && until >= 0; i++) {
                    int k = id_ops_[i].first;
                    const GpuKeyDef& def = gpu_key_def(k);
                    PaintRec& r = paint_[(size_t)k];
                    PaintedExt ext;
                    int64_t b = room(), all = INT64_MAX;
                    if (!def.piece || def.kind != GpuKind::Band || !r.known || r.e.version != id_ops_[i].second ||
                        r.waits_at(r.e.version, landed_) || b <= 0 || !src.extent(layer_of(k), ext))
                        continue;
                    warm_end_ = until;
                    paint_band(k, r, src, b, all, true);
                    warm_end_ = -1;
                }
                if (fills && until >= 0) {
                    uint16_t due[4];
                    for (int i = 0, n = h.due(due, (int)std::size(due)); i < n; i++)
                        if (int64_t b = room(); b > 0)
                            warm_up(b, b, true, until, due[i]);
                    if (int64_t b = room(); b > 0) {
                        warm_end_ = until;
                        h.fill(b);
                        warm_end_ = -1;
                    }
                }
                bool next = o.follows && seq && run.first == seq && depth() > 1;
                if (int64_t b = room(); b > 0 && !next && warm_owed())
                    warm_up(b, b, true, until, 0, &h);
                sized_ = false;
                int64_t up = (int64_t)(table_.upload() - from);
                window_dry_ = up == 0 && warm_owed();
                GpuUps& u = ups_ring_[(ups_at_ - 1) % std::size(ups_ring_)];
                if (up > 0 && seq && log_info_on() && u.seq == seq) {
                    u.post = up;
                    u.post_ns = prof::mono_ns() - t0;
                }
            }
            if (GpuUps& u = ups_ring_[(ups_at_ - 1) % std::size(ups_ring_)]; seq && log_info_on() && u.seq == seq)
                u.over = prof::mono_ns();
            sent_keys_.clear();
            if (still)
                stale.reset();
            run.post_stale = stale.any() || left_.any() || miss_.cut >= 0;
            run.land = o.land;
            run.end_posted = (f.flags & kFrameEnd) != 0;
            bool late = old_land(f, stale), gone = stale.any() && !late && !old_same(f, src, stale);
            gl_mark_stale(f, stale);
            paths_.stale += stale.any();
            due_ = left_land(f) || late;
            left_owed_ = left_owed_ || gone;
            owed_ = due_ ? owe() : Rect{};
            cmd_at_ = now;
            return Shown::Gpu;
        }
        if (r == GpuPost::Skip) {
            due_ = true;
            owed_ = owed_.unite(owe());
            return Shown::Held;
        }
        GpuWhy w = p.gpu_why();
        if (r == GpuPost::Unready || (r == GpuPost::Mixed && (w != GpuWhy::AfterPresent || !cpu_frames())))
            return stall();
        if (r == GpuPost::Gone && w == GpuWhy::Down)
            return held();
        if (r == GpuPost::Gone) {
            tally_post(r, w);
            refuse(kGpuFailName[w == GpuWhy::Table ? kFailTable : kFailDraws]);
            return stall();
        }
        tally_post(r, w);
        why_ = 0;
        paths_.path += run.path == GpuPath::Gpu;
        run.moved = run.moved || run.path != GpuPath::Gpu;
        full = quiet = true;
        run.path = GpuPath::Cpu;
    }
    if (run.path == GpuPath::None)
        run.path = GpuPath::Cpu;
    else if (!post && t == Try::Ok) {
        t = run.lost ? Try::Gone : Try::Moved;
        why_ = 0;
    }
    if (o.snap_only) {
        fprintf(stderr, "funeos: gl %s held: a frame cut for the page snapshot has no cpu form, the next draws uncut\n",
                f.label);
        return held();
    }
    if (!cls_)
        tally_try(f, t);
    if (up && !quiet)
        count(t);
    int cause = up ? 0 : down_of(p);
    if (cpu_onset(f.label, !up ? kSayDown + cause : quiet ? kSayMixed : say_key(t, why_))) {
        if (!up)
            say_down(f, cause);
        else if (quiet)
            fprintf(stderr, "funeos: gl cpu %s: mixed post\n", f.label);
        else
            say_cpu(f, t, &stale);
    }
    due_ = left_owed_ = false;
    owed_ = {};
    if (full || p.gpu_after()) {
        f.flags |= kFrameFull;
        f.damage = kScreen;
    }
    if constexpr (kGlPartLayer)
        part_none(flat_);
    return Shown::Cpu;
}

Shown GlBackend::show(Frame& f, const FrameSources& src, Presenter& p, int64_t now, FrameHooks& h, const ShowOpts& o)
{
    undrawn_ = 0;
    scheme_held_ = false;
    show_tick_ = o.tick;
    GlPostParts parts;
    if (o.commit) {
        f.damage = cpu_.diff(f, src, o.extra);
        if (f.damage.empty() && !due_) {
            run_.seq = joins(f, o.seq) ? o.seq : run_.seq;
            return Shown::None;
        }
        Rect m[4];
        int n = (f.flags & kFrameFull) || f.parts.whole ? -1 : row_merge(f.parts.r, f.parts.n, m, 4);
        for (int k = 0; k < n && n >= 2; k++)
            parts.in[parts.n++] = GlRect{m[k].x0, m[k].y0, m[k].x1, m[k].y1};
    }
    if (left_owed_) {
        f.damage = kScreen;
        parts.n = 0;
    }
    Shown s = Shown::Cpu;
    cls_ = false;
    bool said = log_info_on(), was = run_.in_hold;
    if (said) {
        hold_n_ = 0;
        hold_skips_ = table_.skips();
    }
    if (p_ == &p && !(cpu_frames() && o.probe && probe_none(f, p, o.probe))) {
        in_run_ = true;
        snap_only_ = o.snap_only;
        snap_missed_ = snap_bar_ = false;
        s = run(f, src, p, now, h, o, parts);
        in_run_ = snap_only_ = false;
        table_.land();
        drop_gone();
        if (s == Shown::Gpu && gpu_said_run_ < kSaidGpuRun && ++gpu_said_run_ == kSaidGpuRun)
            said_n_ = 0;
    } else if (p_ && o.snap_only) {
        fprintf(stderr, "funeos: gl %s held: a frame cut for the page snapshot is not run, the next draws uncut\n",
                f.label);
        snap_bar_ = true;
        due_ = true;
        s = Shown::Held;
    } else if (!cpu_frames() && p_) {
        due_ = true;
        s = Shown::Held;
    } else if (p_) {
        bool other = p_ != &p, down = !other && !p.gpu_up();
        int cause = down ? down_of(p) : 0;
        if (cpu_onset(f.label, other ? kSayOther : down ? kSayDown + cause : say_key(Try::Slot, kWhyNoQuad))) {
            if (other) {
                fprintf(stderr, "funeos: gl cpu %s: not run, other presenter\n", f.label);
            } else if (down) {
                say_down(f, cause);
            } else {
                why_ = kWhyNoQuad;
                say_cpu(f, Try::Slot);
            }
        }
    }
    unshown_ = unshown_ && (s == Shown::Held || s == Shown::None);
    if (bool hold = s == Shown::Held && run_.in_hold; said && hold != was && s != Shown::None) {
        log_info("funeos: gl hold %s %s at %lld: miss op %d id %u layer %u why %u\n", hold ? "start" : "end",
                 run_.label, (long long)now, miss_.op, (unsigned)miss_.id, (unsigned)miss_.layer, (unsigned)miss_.why);
        for (int k = 0; k < hold_n_; k++)
            if (const GpuLayer* l = twins_->twin(hold_ids_[k])) {
                int key = twins_->key(hold_ids_[k]);
                log_info("funeos: gl hold %s layer %u: op version %u, bound version %u rows %d of %d, %d before the "
                         "frame, version %u in place before it, written to row %d, %u writes refused\n",
                         hold ? "start" : "end", (unsigned)hold_ids_[k], hold_vers_[k], l->ver, l->rows, l->t.h,
                         hold_rows_[k], hold_in_[k], rows(key, gpu_key((uint16_t)key, *l), l->ver),
                         table_.skips() - hold_skips_);
            }
    }
    if (s == Shown::Held)
        return s;
    run_.in_hold = false;
    if (s == Shown::Cpu) {
        paths_.cpu++;
        if (!cls_)
            tally(Cls::Down);
    }
    Rect drawn = (f.flags & kFrameFull) || f.damage.empty() ? kScreen : f.damage;
    Frame& d = s == Shown::Cpu && o.plain ? *o.plain : f;
    if (s == Shown::Cpu) {
        if (!o.commit)
            cpu_.owe(d);
        cpu_draws_ = true;
        drawn = cpu_.cpu(d, src, p, h, o.sole);
        cpu_draws_ = false;
        posted_.clear();
        posted_seq_ = 0;
        supersede(drawn);
    }
    cpu_.shown(d, o.commit, drawn);
    return s;
}

}
