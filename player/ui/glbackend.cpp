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

void GlBackend::attach(Presenter& p, GlTwins& t, const std::vector<GpuSlotSize>& classes, uint32_t evict)
{
    detach();
    p_ = &p;
    set_twins(t);
    classes_ = classes;
    evict_ = evict;
    recs_.assign((size_t)kGpuProbeKey + 1, KeyRec{});
    cur_.clear();
    posted_.clear();
    posted_seq_ = 0;
    for (std::vector<uint16_t>& w : warm_)
        w.clear();
    open();
}

GlBackend::~GlBackend()
{
    if (open_ && p_)
        p_->gpu_detach();
}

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
}

bool GlBackend::resident(int key) const
{
    GpuKeyDef d = gpu_key_def(key);
    if (key == kGpuProbeKey)
        return d.cls >= 0 && d.cls < (int)classes_.size() &&
               classes_[(size_t)d.cls].bufs >= gpu_class_need(d.cls) + kGpuProbeBufs;
    return d.cls >= 0 && d.resident && !(evict_ >> d.cls & 1);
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
    std::vector<int> live((size_t)kGpuProbeKey);
    for (int k = 1; k <= kGpuProbeKey; k++)
        live[(size_t)k - 1] = std::max(1, gpu_key_def(k).bufs);
    table_.open(live);
    for (KeyRec& r : recs_)
        r = KeyRec{};
    open_ = true;
    for (int k = 1; k <= kGpuProbeKey; k++)
        if (resident(k) && !bind(k, 1))
            fprintf(stderr, "funeos: gl pool class %d is short for key %d\n", gpu_key_def(k).cls, k);
    p_->gpu_attach(&table_);
    return true;
}

bool GlBackend::up() { return p_ && p_->gpu_up() && open(); }

GpuSlotSize GlBackend::shape(int key) const
{
    int c = gpu_key_def(key).cls;
    return c >= 0 && c < (int)classes_.size() ? classes_[(size_t)c] : GpuSlotSize{};
}

bool GlBackend::keep(int key) const
{
    return std::find(cur_.begin(), cur_.end(), key) != cur_.end() ||
           std::find(posted_.begin(), posted_.end(), key) != posted_.end();
}

bool GlBackend::bind(int key, int tiers)
{
    if (!open_ || key < 1 || key >= (int)recs_.size())
        return false;
    KeyRec& r = recs_[(size_t)key];
    r.used = frame_;
    if (table_.bound(key))
        return true;
    int cls = gpu_key_def(key).cls, need = table_.bufs(key), have = 0;
    for (size_t i = 0; i < pool_.size() && have < need; i++)
        have += pool_cls_[i] == cls && owner_[i] == 0;
    std::vector<int> victims;
    uint32_t done = p_->gpu_done_seq();
    auto warm = [&](int k) {
        for (const std::vector<uint16_t>& w : warm_)
            if (std::find(w.begin(), w.end(), k) != w.end())
                return true;
        return false;
    };
    for (int tier = 2; tier <= tiers && have < need; tier++)
        while (have < need) {
            int best = 0;
            for (int k = 1; k < (int)recs_.size(); k++) {
                if (k == key || !table_.bound(k) || gpu_key_def(k).cls != cls || resident(k) || keep(k) ||
                    table_.sampled(k, done) || std::find(victims.begin(), victims.end(), k) != victims.end())
                    continue;
                if (tier == 2 && warm(k))
                    continue;
                if (!best || (int32_t)(recs_[(size_t)k].used - recs_[(size_t)best].used) < 0)
                    best = k;
            }
            if (!best)
                break;
            victims.push_back(best);
            have += recs_[(size_t)best].n;
        }
    if (have < need)
        return false;
    for (int v : victims)
        evict(v);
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
    return true;
}

void GlBackend::evict(int key)
{
    KeyRec& r = recs_[(size_t)key];
    for (int j = 0; j < r.n; j++)
        owner_[(size_t)r.buf[j]] = 0;
    r.n = 0;
    r.buf[0] = r.buf[1] = -1;
    r.serial++;
    evictions_++;
    table_.release(key);
    if (key >= gl::QpL0 && key <= gl::PanRing)
        pan_stale(key - gl::QpL0);
    if (key < (int)ink_.size())
        std::fill(ink_[(size_t)key].begin(), ink_[(size_t)key].end(), (uint8_t)2);
    if (twins_)
        twins_->evicted((uint16_t)key);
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
    for (int k = 1; k < (int)recs_.size(); k++)
        if (resident(k))
            bind(k, 1);
}

void GlBackend::warm(Warm owner, const uint16_t* keys, int n)
{
    std::vector<uint16_t>& w = warm_[(int)owner];
    w.assign(keys, keys + n);
    if (!up())
        return;
    for (uint16_t k : w)
        if (!bind(k, 2))
            paths_.warmmiss++;
}

bool GlBackend::write(int key, uint32_t layer, uint32_t version, bool both, GpuWrite& w, bool band)
{
    uint32_t done = p_ ? p_->gpu_done_seq() : 0;
    if (!up())
        return false;
    if (!bind(key, 2)) {
        paths_.warmmiss++;
        return false;
    }
    return table_.write(key, layer, version, both, w, band, done);
}

void GlBackend::wrote(int key, Rect dirty, bool whole, int64_t bytes, const Rect* paid)
{
    if (!open_)
        return;
    table_.wrote(key, dirty, whole, bytes, paid);
    if (key <= 0 || key >= (int)ink_.size())
        return;
    std::vector<uint8_t>& in = ink_[(size_t)key];
    for (int b = std::max(0, dirty.y0 / kGlInkRows); b < (int)in.size() && b * kGlInkRows < dirty.y1; b++)
        in[(size_t)b] = 2;
}

void GlBackend::ink_scan(int key, const MipView& v, std::initializer_list<const std::vector<Rect>*> owed,
                         uint32_t layer, uint32_t version)
{
    if (key <= 0 || !open_ || v.shift != 0 || !v.v)
        return;
    if ((int)ink_.size() <= key)
        ink_.resize((size_t)key + 1);
    std::vector<uint8_t>& in = ink_[(size_t)key];
    size_t bins = (size_t)(shape(key).h + kGlInkRows - 1) / kGlInkRows;
    if (in.size() != bins)
        in.assign(bins, 2);
    if (!held(key, layer, version))
        return;
    prof::Scope pc(prof::Copy);
    int top = v.r.y0 - 1, w = v.r.x1 - v.r.x0;
    uint32_t k = v.k & 0xFFFFFF;
    for (size_t b = 0; b < bins; b++) {
        if (in[b] != 2)
            continue;
        int r0 = top + (int)b * kGlInkRows, r1 = r0 + kGlInkRows;
        bool owe = false;
        for (const std::vector<Rect>* list : owed)
            for (size_t i = 0; list && i < list->size() && !owe; i++)
                owe = (*list)[i].y0 - 1 < r1 && (*list)[i].y1 + 1 > r0;
        if (owe)
            continue;
        bool ink = false;
        for (int y = std::max(r0, v.r.y0); y < std::min(r1, v.r.y1) && !ink; y++) {
            size_t a = (size_t)(y - v.oy) * v.stride + (size_t)(v.r.x0 - v.ox);
            ink = v.m ? std::any_of(v.m + a, v.m + a + w, [](uint8_t m) { return m != 0; })
                      : std::any_of(v.v + a, v.v + a + w, [&](uint32_t p) { return (p & 0xFFFFFF) != k; });
        }
        in[b] = ink;
    }
}

const uint8_t* GlBackend::ink(int key, int& bins) const
{
    bins = 0;
    if (key <= 0 || key >= (int)ink_.size() || ink_[(size_t)key].empty())
        return nullptr;
    bins = (int)ink_[(size_t)key].size();
    return ink_[(size_t)key].data();
}

const uint32_t* GlBackend::now(int key, int* stride, bool other, Rect* owed, uint32_t* version) const
{
    return open_ ? table_.now(key, stride, other, owed, version) : nullptr;
}

bool GlBackend::held(int key, uint32_t layer, uint32_t version) const
{
    return open_ && p_->gpu_up() && table_.held(key, layer, version);
}

bool GlBackend::whole(int key, uint32_t layer) const { return open_ && p_->gpu_up() && table_.whole(key, layer); }

int GlBackend::rows(int key, uint32_t layer, uint32_t version) const
{
    return open_ && p_->gpu_up() ? table_.rows(key, layer, version) : -1;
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
        if (pool_[i].id == id)
            return owner_[i];
    return 0;
}

#ifndef FD_ALSA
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
    return false;
}
#endif

bool GlBackend::Src::source(const Op& o, GlSrc& s) const
{
    if (!twins->source(o, s))
        return false;
    int key = (int)(s.slot & ~kGpuBandSrc);
    if (!gl->open_ || gl->table_.bound(key))
        return true;
    if (!gl->bind(key, 3)) {
        gl->pool_fail_ = true;
        return false;
    }
    gl->resampled_ += gl->recs_[(size_t)key].serial > 0;
    gl->ups_.bindhold++;
    s.hold = true;
    return true;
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
    if (l.over && !l.said) {
        l.said = true;
        fprintf(stderr, "funeos: gl slot overflow, key %d is %dx%d, its class %dx%d\n", key, l.t.w, l.t.h, want.w,
                want.h);
    }
    l.ver++;
    l.rows = 0;
    l.painted = true;
}

bool GlBackend::upload(int key, GpuLayer& l, int64_t& budget, bool both)
{
    if (!l.painted || l.over || key <= 0)
        return false;
    int h = l.t.h, lim = std::min(h, l.avail);
    if (l.rows >= h)
        return true;
    int64_t row = (int64_t)l.t.w * (int64_t)sizeof(uint32_t) * (both ? 2 : 1);
    if (budget < row || l.rows >= lim)
        return false;
    int n = (int)std::min<int64_t>(lim - l.rows, budget / row);
    GpuWrite w;
    if (!write(key, gpu_key((uint16_t)key, l), l.ver, both, w, key == gl::MvB1 || l.band))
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
        up = gl_pan_write_rect(l.v, !l.opaque, rows, w.px, w.n, w.stride);
    }
    l.rows += n;
    GpuSlotSize slot = shape(key);
    Rect paid = l.rows >= h ? Rect{0, 0, slot.w, slot.h} : Rect{0, l.rows - n, slot.w, l.rows};
    wrote(key, {0, l.rows - n, l.t.w, l.rows}, l.rows >= h, up, &paid);
    budget -= std::max<int64_t>(up, row);
    return l.rows >= h;
}

bool GlBackend::pan_fill(int s, const MipView& v, int avail, int budget, Rect hole)
{
    if (!v.v)
        return false;
    int h = v.r.y1 - v.r.y0 + 2;
    int& done = pan_rows_[s];
    if (done >= h)
        return true;
    if (done == 0) {
        pan_tex_[s] = gl_pan_geom(v);
        GpuSlotSize want = shape(s + 1);
        if (pan_tex_[s].w != want.w || pan_tex_[s].h != want.h) {
            fprintf(stderr, "funeos: gl pan level %d is %dx%d, its class %dx%d\n", s, pan_tex_[s].w, pan_tex_[s].h,
                    want.w, want.h);
            pan_bad_ = true;
            return false;
        }
    }
    int to = std::min({h, avail, budget >= h - done ? h : done + budget});
    if (to <= done)
        return false;
    Rect rows{v.r.x0 - 1, v.r.y0 - 1 + done, v.r.x1 + 1, v.r.y0 - 1 + to};
    prof::Scope pc(prof::Copy);
    GpuWrite w;
    if (!write(s + 1, (uint32_t)s + 1, pan_ver_[s] + (done == 0), true, w))
        return false;
    pan_ver_[s] += done == 0;
    int64_t up = gl_pan_write_rect(v, true, rows, w.px, 2, w.stride);
    if (!hole.empty())
        up += gl_pan_clear_rect(v, hole.intersect(rows), w.px, 2, w.stride);
    wrote(s + 1, {0, done, rows.x1 - rows.x0, to}, to >= h, up);
    done = to;
    return done >= h;
}

bool GlBackend::pan_put(int s, const MipView& v, const Rect* rs, int n, bool both, Rect hole)
{
    GpuWrite w;
    if (!write(s + 1, (uint32_t)s + 1, pan_ver_[s], both, w))
        return false;
    int ox = v.r.x0 - 1, oy = v.r.y0 - 1;
    Rect dirty, paid;
    int64_t up = 0;
    for (int j = 0; j < w.n; j++) {
        uint32_t* d = w.px[j];
        Rect due = w.owed[j].intersect({w.owed[j].x0, 0, w.owed[j].x1, pan_rows_[s]});
        Rect owed{due.x0 + ox, due.y0 + oy, due.x1 + ox, due.y1 + oy}, all;
        bool inside = false;
        for (int k = 0; k < n && !due.empty(); k++)
            inside = inside ||
                     (rs[k].x0 <= owed.x0 && rs[k].y0 <= owed.y0 && rs[k].x1 >= owed.x1 && rs[k].y1 >= owed.y1);
        if (!due.empty() && !inside)
            up += gl_pan_write_rect(v, true, owed, &d, 1, w.stride);
        all = due.empty() ? Rect{} : owed;
        paid = paid.unite(due);
        for (int k = 0; k < n; k++) {
            up += gl_pan_write_rect(v, true, rs[k], &d, 1, w.stride);
            all = all.unite(rs[k]);
            dirty = dirty.unite(rs[k]);
        }
        if (!hole.empty())
            up += gl_pan_clear_rect(v, hole.intersect(all), &d, 1, w.stride);
    }
    wrote(s + 1, {dirty.x0 - ox, dirty.y0 - oy, dirty.x1 - ox, dirty.y1 - oy}, pan_rows_[s] >= v.r.y1 - v.r.y0 + 2, up,
          &paid);
#ifndef FD_ALSA
    if (pan_rows_[s] < v.r.y1 - v.r.y0 + 2)
        part_put_ = std::max(part_put_, up);
#endif
    return true;
}

bool GlBackend::pan_flat(int s, const MipView& v)
{
    GlPanTex& t = pan_tex_[s];
    if (pan_rows_[s])
        return true;
    t = gl_pan_geom(v);
    GpuSlotSize want = shape(s + 1);
    if (t.w > want.w || t.h > want.h) {
        fprintf(stderr, "funeos: gl pan layer %d is %dx%d, its class %dx%d\n", s, t.w, t.h, want.w, want.h);
        pan_bad_ = true;
        return false;
    }
    t.w = want.w;
    t.h = want.h;
    t.sw = want.w;
    t.sh = want.h;
    prof::Scope pc(prof::Copy);
    GpuWrite w;
    if (!write(s + 1, (uint32_t)s + 1, pan_ver_[s] + 1, true, w))
        return false;
    pan_ver_[s]++;
    for (uint32_t* b : w.px)
        for (int y = 0; y < t.h; y++)
            std::fill_n(b + (size_t)y * w.stride, t.w, 0u);
    int64_t up = gl_pan_write_rect(v, true, v.r.grow(1), w.px, 2, w.stride);
    wrote(s + 1, {0, 0, t.w, t.h}, true, up + (int64_t)t.w * t.h * 2 * (int64_t)sizeof(uint32_t));
    pan_rows_[s] = t.h;
    return true;
}

void GlBackend::collect(const Frame& f, const FrameSources& src)
{
    cur_.clear();
    if (!evict_ || !open_)
        return;
    frame_++;
    auto add = [&](const Op& o) {
        int k = twins_->op_key(o);
        if (k > 0 && std::find(cur_.begin(), cur_.end(), k) == cur_.end())
            cur_.push_back((uint16_t)k);
    };
    RetainedOps ro;
    for (int i = 0; i < f.n; i++) {
        ro.n = 0;
        if (src.retained(f.ops[i], ro)) {
            for (int k = 0; k < ro.n; k++)
                add(ro.ops[k]);
        } else if (f.ops[i].kind == OpKind::Quad || f.ops[i].kind == OpKind::Strip) {
            add(f.ops[i]);
        }
    }
    for (uint16_t k : cur_)
        recs_[k].used = frame_;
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
    uint16_t warm[4], keys[gl::Glow1 + 8];
    int nk = 0;
    for (int k = 0, m = h.warm(warm, 4); k < m; k++) {
        want(warm[k]);
        if (int key = twins_->key(warm[k]); key > 0 && nk < 4)
            keys[nk++] = (uint16_t)key;
    }
    nk += h.land(keys + nk, gl::Glow1 + 8 - nk);
    if (nk || !warm_[(int)Warm::Move].empty())
        this->warm(Warm::Move, keys, nk);
    ups_.budget = budget;
    ups_.glow_bound = table_.bound(gl::Glow0);
    ups_.paint = ups_.budget - budget;
    uint64_t sent = table_.upload();
    uint32_t misses = paths_.warmmiss, skips = table_.skips();
    for (int pass = 0; pass < 2 && budget > 0; pass++)
        for (int k = 0; k < n && budget > 0; k++) {
            GpuLayer* l = twins_->twin(ids[k]);
            int key = twins_->key(ids[k]);
            bool fresh = !whole(key, gpu_key((uint16_t)key, *l));
            if (fresh != (pass == 0))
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
    collect(f, src);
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
    pool_fail_ = false;
    GlLowered lw = gl_lower(f, src, src_, cmd_, &stale, &miss_);
    if (pool_fail_)
        return Try::Pool;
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
    static const char* const kWhy[] = {"",          "no gpu form", "twins bad", "prep hold",
                                       "lowering", "unready post", "forced",   "no quad source"};
    static const char* const kMiss[] = {"", "retained part", "fill rects", "no source", "held", "rows short"};
    char more[160] = "";
    if (why_ == 4 && miss_.op >= 0) {
        int key = twins_->key(miss_.layer);
        const GpuLayer* l = twins_->twin(miss_.layer);
        std::snprintf(more, sizeof more, ", op %d id %u layer %u key %d %s (painted %d over %d rows %d of %d)",
                      miss_.op, (unsigned)miss_.id, (unsigned)miss_.layer, key, kMiss[miss_.why],
                      l ? (int)l->painted : -1, l ? (int)l->over : -1, l ? l->rows : -1, l ? l->t.h : -1);
    } else if (why_ == 4 && t == Try::Stale && stale) {
        for (int i = 0; i < f.n; i++)
            if ((*stale)[(size_t)i]) {
                std::snprintf(more, sizeof more, ", op %d id %u layer %u key %d stale", i, (unsigned)f.ops[i].id,
                              (unsigned)f.ops[i].layer, twins_->key(f.ops[i].layer));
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
    bool up = !twins_->bad() && this->up();
    GlStale stale;
    why_ = 0;
    miss_ = GlMiss{};
    Try t = !up ? Try::Gone : o.cpu ? Try::Direct : attempt(f, src, p, h, o, stale);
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
        uint32_t seq = 0;
        GpuPost r = p.gpu_present(cmd_, seq);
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
            if (seq) {
                posted_seq_ = seq;
                posted_ = cur_;
            }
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
    if (s == Shown::Cpu) {
        drawn = cpu_.cpu(f, src, p, now, h);
        posted_.clear();
        posted_seq_ = 0;
    }
    cpu_.shown(f, o.commit, drawn);
    return s;
}

}
