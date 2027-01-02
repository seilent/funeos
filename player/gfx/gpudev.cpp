#include "present.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <drm/drm_fourcc.h>

#include "../core/crash.h"
#include "../core/log.h"
#include "../lib/util.h"

namespace fd {

void GpuDevice::gpu_open(const GlConfig& c, const std::vector<GpuSlotSize>& classes, bool nogpu, bool depth2)
{
    Presenter& s = static_cast<Presenter&>(*this);
    if constexpr (board::kGlLoss == board::GlLoss::End)
        if (!s.scan_on()) {
            crash::end("gl end: no scanout");
            return;
        }
    if (gl_)
        return;
    if (!s.scan_on()) {
        gpu_off_ = "no scanout";
        gpu_offed_.store(true, std::memory_order_release);
        log_info("funeos: gl off for the boot, the cpu draws: start: %s\n", gpu_off_.c_str());
        return;
    }
    if (nogpu) {
        if constexpr (board::kGlLoss == board::GlLoss::End) {
            crash::end("gl end: dev/nogpu is set");
            return;
        }
        gpu_off_ = "dev/nogpu";
        gpu_offed_.store(true, std::memory_order_release);
        log_info("funeos: gl off for the boot, the cpu draws: start: %s\n", gpu_off_.c_str());
        return;
    }
    if constexpr (board::kGlLoss == board::GlLoss::End) {
        uint64_t kb = gpu_pool_bytes(classes, depth2 || Presenter::kScanCopy ? 3 : 2) >> 10;
        uint64_t bound = (uint64_t)board::kGpuPoolKb;
        if (kb > bound) {
            std::string by;
            for (const GpuSlotSize& k : classes)
                by += (by.empty() ? "" : ", ") + std::to_string(k.w) + "x" + std::to_string(gpu_alloc_h(k)) + " " +
                      std::to_string(k.bufs);
            crash::end("gl end: pool " + std::to_string(kb) + " KiB over its bound " + std::to_string(bound) +
                       " KiB, classes " + by);
            return;
        }
        if (kb * 100 > bound * 95)
            log_info("funeos: gl pool %llu KiB is %llu %% of its bound %llu KiB\n", (unsigned long long)kb,
                     (unsigned long long)(kb * 100 / bound), (unsigned long long)bound);
    }
    bool ok = true;
    int ng = depth2 || Presenter::kScanCopy ? 3 : 2;
    for (int i = 0; i < ng; i++)
        ok = ok && alloc_.target().make(gbuf_[i], kPortraitW, kPortraitH, GpuUse::Target);
    size_t total = 0;
    for (const GpuSlotSize& k : classes)
        total += (size_t)std::max(0, k.bufs);
    pool_.assign(total, PoolBuf{});
    size_t at = 0;
    for (size_t i = 0; ok && i < classes.size(); i++)
        for (int j = 0; ok && j < classes[i].bufs; j++, at++) {
            PoolBuf& b = pool_[at];
            b.cls = (int)i;
            int w = gpu_alloc_w(classes[i]);
            ok = ok && classes[i].w > 0 && classes[i].h > 0 &&
                 alloc_.pool().make(b, w, gpu_alloc_h(classes[i]),
                                    classes[i].group ? GpuUse::Group
                                    : classes[i].top ? GpuUse::Word
                                    : j >= classes[i].bufs - classes[i].book ? GpuUse::Book
                                                                             : GpuUse::Layer);
            if (ok && b.pitch % GpuAlloc::kPitchAlign) {
                fprintf(stderr, "funeos: gl class %zu pitch %u is not a multiple of 64\n", i, b.pitch);
                ok = false;
            }
            b.w = classes[i].w;
            b.logical_h = classes[i].h;
            b.top = classes[i].top;
            b.opaque = classes[i].opaque;
            b.group = classes[i].group;
        }
    uint32_t id = 1;
    for (int i = 0; i < ng; i++) {
        GpuBuf& b = gbuf_[i];
        b.id = id++;
        if constexpr (GpuTargetAlloc::kTargetPx)
            for (int y = 0; ok && y < kPortraitH; y++)
                fill_px(b.px + (size_t)y * (b.pitch / 4), 0, kPortraitW);
    }
    uint64_t pool = 0;
    for (int i = 0; i < ng; i++)
        pool += gbuf_[i].size;
    if constexpr (Presenter::kScanCopy) {
        ok = ok && gpu_win_open(id + (uint32_t)pool_.size());
        pool += gpu_win_size();
    }
    std::string by;
    uint64_t owned = 0, sheet = 0;
    at = 0;
    for (size_t i = 0; i < classes.size(); i++) {
        uint64_t kb = 0;
        for (int j = 0; j < classes[i].bufs; j++, at++) {
            pool_[at].id = id++;
            pool += pool_[at].size;
            kb += pool_[at].size;
            if (glproto::strips((uint64_t)classes[i].w * gpu_alloc_h(classes[i])))
                sheet = std::max<uint64_t>(sheet, pool_[at].size);
        }
        owned += kb;
        char one[64];
        snprintf(one, sizeof one, "%s%dx%d%s%s %d %llu", i ? ", " : "", classes[i].w, gpu_alloc_h(classes[i]),
                 classes[i].opaque ? " xr24" : "", classes[i].fold ? " fold" : "", classes[i].bufs,
                 (unsigned long long)(kb >> 10));
        by += one;
    }
    GlConfig cfg = c;
    if (cfg.as_bytes == kGlAsBytes)
        cfg.as_bytes = gl_as_bytes(pool >> 10, (owned + glproto::kStrips * sheet) >> 10);
    if (ok)
        log_info("funeos: gl pool %llu KiB, at depth 2 %llu KiB, RLIMIT_AS %llu KiB, classes %s\n",
                 (unsigned long long)(pool >> 10), (unsigned long long)((pool + (ng < 3 ? gbuf_[0].size : 0)) >> 10),
                 (unsigned long long)(cfg.as_bytes >> 10), by.c_str());
    auto g = ok ? std::make_unique<GlClient>(cfg) : nullptr;
    if (!g || !g->start()) {
        gpu_off_ = g ? g->why() : "no gpu buffers";
        if constexpr (board::kGlLoss == board::GlLoss::End)
            crash::end("gl end: " + gpu_off_);
        gpu_offed_.store(true, std::memory_order_release);
        if (!g || !gpu_mark(*g, g->mark()))
            gpu_off_say("start", gpu_off_);
        for (GpuBuf& b : gbuf_)
            alloc_.target().free(b);
        for (PoolBuf& b : pool_)
            alloc_.pool().free(b);
        pool_.clear();
        if constexpr (Presenter::kScanCopy)
            gpu_win_close();
        return;
    }
    mail_.v.reserve(kGlInFlight);
    names_.reserve(kGlInFlight);
    names_out_.reserve(kGlInFlight);
    mail_out_.v.reserve(kGlInFlight);
    if constexpr (board::kGlUpSpans > 0)
        gpu_spans_open();
    dropped_.reserve(kGlInFlight * kGlMaxDraws * kGlSrcs);
    for (int i = 0; i < ng; i++)
        s.scan_target(i, gbuf_[i]);
    {
        auto lk = s.scan_lock();
        ngb_ = ng;
    }
    gl_ = std::move(g);
    glp_.store(gl_.get(), std::memory_order_release);
    s.scan_wake();
}

std::vector<SlotBuf> GpuDevice::gpu_pool(std::vector<int>* cls) const
{
    std::vector<SlotBuf> out;
    if (cls)
        cls->clear();
    if (!gl_)
        return out;
    for (size_t i = 0; i < pool_.size(); i++) {
        const PoolBuf& b = pool_[i];
        out.push_back({b.id, b.px, (int)(b.pitch / 4), b.w, b.logical_h ? b.logical_h : b.h});
        out.back().bytes = (uint64_t)b.pitch * (uint64_t)b.h;
        if (cls)
            cls->push_back(b.cls);
    }
    return out;
}

void GpuDevice::gpu_attach(SlotTable* t)
{
    auto lk = static_cast<Presenter&>(*this).scan_lock();
    table_ = t;
}

void GpuDevice::gpu_detach()
{
    auto lk = static_cast<Presenter&>(*this).scan_lock();
    table_ = nullptr;
}

bool GpuDevice::gpu_kept(const GlClient& g) const
{
    return (g.fault() != GlFault::None && g.fault() != GlFault::Refused) || (g.pid() > 0 && !g.reaped());
}

void GpuDevice::gpu_depth(int d)
{
    auto lk = static_cast<Presenter&>(*this).scan_lock();
    depth_ = (d >= 2 || Presenter::kScanCopy) && ntgt() >= 3 ? 2 : 1;
}

void GpuDevice::gpu_unqueue()
{
    if constexpr (Presenter::kScanCopy)
        return;
    Presenter& s = static_cast<Presenter&>(*this);
    auto lk = s.scan_lock();
    if (depth_ < 2 || gpu_gone_ || !gpu_seq_)
        return;
    cut_seq_ = gpu_seq_;
    if (gpu_cut())
        s.scan_notify();
}

int GpuDevice::gpu_cut()
{
    int n = 0;
    for (int i = 0; i < ntgt() && cut_seq_; i++)
        if (gst_[i] == GState::Ready && (int32_t)(gseq_[i] - cut_seq_) <= 0) {
            gst_[i] = GState::Free;
            gstats_.drops++;
            n++;
            log_info("funeos: gl queued frame %u thrown away, %.1f ms after its post\n", (unsigned)gseq_[i],
                     (double)(now_ns() - gpost_[i]) / 1e6);
        }
    return n;
}

int64_t GpuDevice::gpu_due(int64_t now) const
{
    auto lk = static_cast<const Presenter&>(*this).scan_lock();
    return due_at(now);
}

int64_t GpuDevice::due_at(int64_t now) const
{
    const Presenter& s = static_cast<const Presenter&>(*this);
    int64_t vbl = s.scan_vbl_ns(), period = s.scan_period_ns();
    if (vbl <= 0 || period <= 0)
        return now;
    int64_t next = vbl + std::max<int64_t>(1, (now - vbl + period - 1) / period) * period;
    int pb = 0;
    bool pend = s.scan_pending(&pb);
    return next + (int64_t)(gpu_queued() + (pend && pb < 2)) * period;
}

int64_t GpuDevice::gpu_vblank(int64_t now) const
{
    const Presenter& s = static_cast<const Presenter&>(*this);
    auto lk = s.scan_lock();
    int64_t vbl = s.scan_vbl_ns(), period = s.scan_period_ns();
    if (vbl <= 0 || period <= 0)
        return -1;
    return vbl + std::max<int64_t>(1, (now - vbl + period - 1) / period) * period;
}

int64_t GpuDevice::gpu_last_ns(int64_t now, int64_t& due, uint32_t& seq) const
{
    auto lk = static_cast<const Presenter&>(*this).scan_lock();
    due = due_at(now);
    seq = flip_seq_;
    return flip_gpu_ns_;
}

void GpuDevice::gpu_make(uint32_t late)
{
    if (late_want_.exchange(late, std::memory_order_acq_rel) != late)
        static_cast<Presenter&>(*this).scan_wake();
}

void GpuDevice::gpu_service()
{
    Presenter& s = static_cast<Presenter&>(*this);
    GlClient& g = *gl_;
    g.service();
    const bool made = late_made_.exchange(g.made(), std::memory_order_acq_rel) != g.made();
    GpuMail& mail = mail_out_;
    mail.clear();
    names_out_.clear();
    bool imports = false;
    {
        auto lk = s.scan_lock();
        mail.swap(mail_);
        names_out_.swap(names_);
        if constexpr (board::kGlUpSpans > 0)
            gpu_spans_swap();
        flat_out_ = flat_;
        imports = g.state() == GlState::Up && !gpu_imported_;
        gpu_imported_ = gpu_imported_ || imports;
    }
    bool sent = true;
    if (imports) {
        for (int i = 0; i < ntgt(); i++)
            sent = sent && g.import(gbuf_[i].id, gbuf_[i].fd, (uint32_t)gbuf_[i].w, (uint32_t)gbuf_[i].h,
                                    gbuf_[i].pitch, DRM_FORMAT_XRGB8888, glproto::Role::Target);
        if constexpr (Presenter::kScanCopy)
            sent = sent && gpu_win_import(g);
        for (const PoolBuf& b : pool_)
            sent = sent && g.import(b.id, b.fd, (uint32_t)b.w, (uint32_t)b.h, b.pitch,
                                    b.opaque ? DRM_FORMAT_XRGB8888 : DRM_FORMAT_ARGB8888,
                                    b.group ? glproto::Role::Group : glproto::Role::Layer);
        log_info("funeos: gl imports sent at %lld ms, %d targets and %zu pool buffers\n",
                 (long long)(now_ns() / 1000000), ntgt(), pool_.size());
    }
    if constexpr (board::kGpuBookBufs > 0)
        gpu_gives(g);
    struct Lost {
        size_t i;
        bool again, spans;
    };
    std::vector<Lost> lost;
    bool given_up = false;
    flat_bad_.clear();
    for (size_t i = 0; i < mail.n; i++) {
        const GlFrameCmd& c = mail.v[i].second;
        bool bad = false;
        for (uint32_t d = 0; d < c.count && !bad; d++)
            for (int k = 0; k < gl_srcs(c.draws[d].op); k++)
                bad = bad || std::find(flat_bad_.begin(), flat_bad_.end(), c.draws[d].src[k]) != flat_bad_.end();
        bool flat = std::find(flat_out_.begin(), flat_out_.end(), mail.v[i].first) != flat_out_.end();
        bool up = !bad && g.state() == GlState::Up;
        GlRefuse why = GlRefuse::NotUp;
#if FD_DEVCTL
        if (up && !flat && dev_refuse > 0) {
            dev_refuse--;
            up = false;
            why = GlRefuse::Bad;
        }
#endif
        g.named(names_out_[i]);
        if constexpr (board::kGlUpSpans > 0) {
            gpu_spans_next(g, i);
            if (up)
                why = c.target ? g.frame(mail.v[i].first, c) : g.spans(mail.v[i].first);
        } else if (up) {
            why = g.frame(mail.v[i].first, c);
        }
        bool again = !(bad && given_up);
        if (why == GlRefuse::Full || why == GlRefuse::Again) {
            static int said = 0;
            if (said < 64 && ++said)
                fprintf(stderr, "funeos: gl frame %u not sent, %s, %zu in flight, drawn again\n",
                        (unsigned)mail.v[i].first, gl_refuse_name(why), g.queued_frames());
        } else if (why != GlRefuse::None && why != GlRefuse::NotUp && why != GlRefuse::Send) {
            again = gpu_refused(g, mail.v[i].first, c.target, c.count, flat, gl_refuse_name(why));
            given_up = given_up || (flat && !again);
        }
        if (why != GlRefuse::None) {
            lost.push_back({i, again, again || why != GlRefuse::Spans});
            if (flat && c.target)
                flat_bad_.push_back(c.target);
        }
    }
    if (!mail.n)
        g.make(late_want_.load(std::memory_order_acquire));
    bool wake = made, came_up = false;
    {
        auto lk = s.scan_lock();
        flat_lost_.insert(flat_lost_.end(), flat_bad_.begin(), flat_bad_.end());
        if (!sent) {
            gstats_.import_errno = g.send_errno();
            g.abort(GlFault::Init, "imports not sent");
            gpu_keep_ = true;
            gpu_lost(g);
        }
        if (!gpu_up_ && !gpu_gone_ && gpu_imported_ && g.state() == GlState::Up) {
            bool all = true;
            for (int i = 0; i < ntgt(); i++)
                all = all && g.imported(gbuf_[i].id);
            if constexpr (Presenter::kScanCopy)
                all = all && gpu_win_imported(g);
            for (const PoolBuf& b : pool_)
                all = all && g.imported(b.id);
            gpu_up_ = all;
            came_up = all;
            wake = wake || all;
        }
        bool screen = false;
        for (auto [li, again, spans] : lost) {
            uint32_t seq = mail.v[li].first;
            for (int i = 0; i < ntgt(); i++)
                if (gst_[i] == GState::Gpu && gseq_[i] == seq) {
                    gst_[i] = GState::Free;
                    screen = screen || again;
                }
            const GlFrameCmd& c = mail.v[li].second;
            for (uint32_t d = 0; d < c.count; d++)
                for (int k = 0; k < gl_srcs(c.draws[d].op); k++)
                    dropped_.push_back(c.draws[d].src[k]);
            if constexpr (board::kGlOwnAhead > 0)
                for (uint32_t d = 0; d < c.count; d++)
                    if (const GlDraw& o = c.draws[d]; o.op == GlOp::Own && o.mode != kGlOwnDrop)
                        dropped_own_.push_back(
                            {o.src[0], Rect{o.sub[0].x0, o.sub[0].y0, o.sub[0].x1, o.sub[0].y1}});
            if constexpr (board::kGlUpSpans > 0)
                if (spans)
                    gpu_spans_lost(li);
            if constexpr (Presenter::kScanCopy)
                gpu_win_lost(c);
            auto at = std::find(flat_.begin(), flat_.end(), seq);
            if (at != flat_.end()) {
                flat_.erase(at);
                screen = screen || (c.target && again);
                if constexpr (board::kGlOwnAhead > 0)
                    dropped_.push_back(c.target);
            }
            gstats_.drops++;
        }
        flat_.erase(std::remove_if(flat_.begin(), flat_.end(),
                                   [&](uint32_t seq) {
                                       if (!g.complete(seq))
                                           return false;
                                       gpu_drawn(g, seq, true, screen);
                                       g.release(seq);
                                       return true;
                                   }),
                    flat_.end());
        gpu_done_store();
        if constexpr (board::kGlUpSpans > 0)
            screen = gpu_spans_missed(g) || screen;
        if constexpr (Presenter::kScanCopy)
            screen = gpu_win_done(g) || screen;
        else
            for (int i = 0; i < ntgt(); i++)
                if (gst_[i] == GState::Gpu && g.complete(gseq_[i])) {
                    if (!gpu_drawn(g, gseq_[i], false, screen)) {
                        g.release(gseq_[i]);
                        gst_[i] = GState::Free;
                        tfull_[i] = true;
                        continue;
                    }
                    gdone_at_[i] = g.done_at(gseq_[i]);
                    gsent_at_[i] = g.sent_at(gseq_[i]);
                    g.release(gseq_[i]);
                    gst_[i] = s.scan_dark() ? GState::Free : GState::Ready;
                    gstats_.drops += s.scan_dark();
                    gready_[i] = now_ns();
                    gpu_own_at(i);
                    tlast_[i] = gidx_[i];
                    tfull_[i] = tstale_[i];
                }
        gpu_done_store();
        if constexpr (Presenter::kScanCopy)
            screen = gpu_win_moves() || screen;
        if (screen && !gpu_gone_)
            gpu_bump();
        if (g.state() == GlState::Gone && !gpu_gone_)
            gpu_lost(g);
        s.scan_expire();
        if (!gpu_gone_)
            gpu_flip();
        gstats_.late = (uint32_t)g.stats().late;
        gstats_.fences = g.stats().fences;
        gstats_.hung = (uint32_t)g.stats().hung;
        gstats_.exits = (uint32_t)g.stats().exits;
        if (s.scan_waiter())
            wake = true;
        s.scan_notify();
    }
    if (came_up)
        log_info("funeos: gl gpu up at %lld ms, %zu imports acked\n", (long long)(now_ns() / 1000000),
                 (size_t)ntgt() + pool_.size());
    if (wake)
        s.scan_event();
}

bool GpuDevice::gpu_drawn(const GlClient& g, uint32_t seq, bool flat, bool& screen)
{
    uint32_t target = 0, draws = 0, err = g.failed(seq, target, draws);
    if (!err) {
        if (Refused& r = gpu_refusals(target, flat); !flat || r.id == target)
            r.n = 0;
        return true;
    }
    if (err == glproto::kNoMemory)
        gpu_short_.store(true, std::memory_order_release);
    char why[48];
    if (err == glproto::kErrBase)
        std::snprintf(why, sizeof why, "a picture under it failed");
    else if (err == glproto::kErrCopy)
        std::snprintf(why, sizeof why, "not copied to the panel's buffer");
    else
        std::snprintf(why, sizeof why, "gl 0x%x in its draws", (unsigned)err);
    bool again = gpu_refused(g, seq, target, draws, flat, why);
    screen = screen || (target && again);
    if (flat && target)
        flat_lost_.push_back(target);
    for (const PoolBuf& b : pool_)
        dropped_.push_back(b.id);
    gstats_.drops++;
    return false;
}

bool GpuDevice::gpu_refused(const GlClient& g, uint32_t seq, uint32_t target, uint32_t draws, bool flat,
                            const char* why)
{
    constexpr int kRefusedAsks = 60;
    constexpr int64_t kRefusedGapNs = 10000000000;
    static int said = 0;
    Refused& r = gpu_refusals(target, flat);
    r.id = target;
    int64_t now = now_ns();
    if (now - std::exchange(r.at, now) > kRefusedGapNs)
        r.n = 0;
    r.n = std::min(r.n + 1, kRefusedAsks + 1);
    if ((r.n == 1 || r.n == kRefusedAsks) && said < 64 && ++said)
        fprintf(stderr, "funeos: gl frame %u refused, %s, %u draws, %zu in flight, target %u, %d in a row, %s\n",
                (unsigned)seq, why, (unsigned)draws, g.queued_frames(), (unsigned)target, r.n,
                r.n == 1 ? "drawn again" : "not asked for again until the screen moves");
    return r.n < kRefusedAsks;
}

void GpuDevice::gpu_flip()
{
    Presenter& s = static_cast<Presenter&>(*this);
    gpu_cut();
    if (s.scan_pending(nullptr) || s.scan_dark() || s.scan_held())
        return;
    int best = -1;
    bool ahead = depth_ >= 2;
    for (int i = 0; i < ntgt(); i++)
        if (gst_[i] == GState::Ready && (best < 0 || ((int32_t)(gseq_[i] - gseq_[best]) > 0) != ahead))
            best = i;
    if (best < 0)
        return;
    for (int i = 0; i < ntgt(); i++)
        if (gst_[i] == GState::Ready && (int32_t)(gseq_[i] - s.scan_cpu_seq()) < 0) {
            gst_[i] = GState::Free;
            gstats_.drops++;
            if (i == best)
                best = -1;
        }
    if (best < 0)
        return;
    for (int i = 0; i < ntgt(); i++)
        if (!ahead && i != best && gst_[i] == GState::Ready) {
            gst_[i] = GState::Free;
            gstats_.drops++;
        }
    int64_t at;
    int e = s.scan_flip(best, gseq_[best], at);
    if (e == EBUSY)
        return;
    if (e) {
        gst_[best] = GState::Free;
        gstats_.drops++;
        return;
    }
    gst_[best] = GState::Flipping;
    flip_gpu_ns_ = gready_[best] - gpost_[best];
    flip_seq_ = gseq_[best];
    flip_idx_ = gidx_[best];
    flip_ready_ns_ = at - gready_[best];
    flip_post_ns_ = gpost_[best];
    flip_done_ns_ = gdone_at_[best] >= gpost_[best] ? gdone_at_[best] - gpost_[best] : -1;
    flip_sent_ns_ = gsent_at_[best] >= gpost_[best] ? gsent_at_[best] - gpost_[best] : -1;
    s.scan_flipped();
    gstats_.flips++;
}

void GpuDevice::gpu_own_at(int i)
{
    gown_ns_.store(gready_[i] - std::max(gpost_[i], gready_last_), std::memory_order_relaxed);
    gready_last_ = gready_[i];
}

int GpuDevice::gpu_open_rows() const
{
    int64_t own = gown_ns_.load(std::memory_order_relaxed);
    if (own < 0 || board::kGlOpenRowNs <= 0)
        return board::kGlOwnAhead;
    return (int)std::max<int64_t>((board::kGlOpenSpanNs - own) / std::max<int64_t>(board::kGlOpenRowNs, 1), 0);
}

int64_t GpuDevice::gpu_spare() const
{
    const Presenter& s = static_cast<const Presenter&>(*this);
    int64_t own = gown_ns_.load(std::memory_order_relaxed), period = s.scan_period_ns(), now = now_ns();
    if (own < 0 || s.scan_vbl_ns() <= 0 || period <= 0)
        return INT64_MAX;
    return std::min(due_at(now) - now, period) - own;
}

void GpuDevice::gpu_bump()
{
    lost_gen_.fetch_add(1, std::memory_order_release);
    static_cast<Presenter&>(*this).scan_event();
}

void GpuDevice::gpu_done_store()
{
    uint32_t done = static_cast<Presenter&>(*this).scan_seq();
    for (int i = 0; i < ntgt(); i++)
        if (gst_[i] == GState::Gpu && (int32_t)(gseq_[i] - 1 - done) < 0)
            done = gseq_[i] - 1;
    for (uint32_t f : flat_)
        if ((int32_t)(f - 1 - done) < 0)
            done = f - 1;
    gdone_.store(done, std::memory_order_release);
}

bool GpuDevice::gpu_mark(const GlClient& g, const char* word)
{
    if (!board::kPlayerPkg || !g.config().package || g.was_up() || !word)
        return false;
    std::string line = std::string(word) + "\n", path = g.config().run_dir + "/funeos.plgl";
    if (!write_atomic(path, line.data(), line.size(), "", 0600))
        fprintf(stderr, "funeos: gl %s not written: %s\n", path.c_str(), strerror(errno));
    crash::end(std::string("gl end: player update helper ") + word + ": " + g.why());
    return true;
}

void GpuDevice::gpu_lost(const GlClient& g)
{
    if (glproto::late_ground(g.making()))
        ground_lost_.store(g.making(), std::memory_order_release);
    if constexpr (board::kGlLoss == board::GlLoss::End)
        crash::end(std::string("gl end: ") + gl_fault_name(g.fault()) + ": " + g.why());
    bool marked = gpu_mark(g, g.fault() == GlFault::Init ? "init" : "exit");
    gpu_keep_ = gpu_keep_ || gpu_kept(g);
    gpu_retire();
    gpu_bump();
    if (!marked)
        gpu_off_say(gl_fault_name(g.fault()), g.why());
}

void GpuDevice::gpu_off_say(const char* fault, const std::string& why)
{
    if constexpr (board::kGlLoss != board::GlLoss::End)
        if (!std::exchange(gpu_off_said_, true))
            fprintf(stderr, "funeos: gl off for the boot, the cpu draws: %s: %s\n", fault, why.c_str());
}

void GpuDevice::gpu_retire()
{
    Presenter& s = static_cast<Presenter&>(*this);
    gpu_gone_ = true;
    gpu_up_ = false;
    gpu_offed_.store(true, std::memory_order_release);
    mail_.clear();
    names_.clear();
    if constexpr (board::kGlUpSpans > 0)
        gpu_spans_drop();
    flat_.clear();
    int pb = 0;
    bool pend = s.scan_pending(&pb);
    for (int i = 0; i < ntgt(); i++)
        if (gst_[i] != GState::Shown && !(pend && pb == 2 + i))
            gst_[i] = GState::Free;
    gpu_done_store();
    s.scan_owe_full();
    for (int i = 0; i < ntgt(); i++)
        tfull_[i] = true;
    s.scan_notify();
}

void GpuDevice::gpu_retire_lost()
{
    gl_->stop();
    auto lk = static_cast<Presenter&>(*this).scan_lock();
    gpu_keep_ = gpu_keep_ || gpu_kept(*gl_);
    gpu_retire();
}

void GpuDevice::gpu_dropped()
{
    table_->redirty(dropped_.data(), dropped_.size());
    dropped_.clear();
    if constexpr (board::kGlOwnAhead > 0) {
        table_->rects_back(dropped_own_.data(), dropped_own_.size());
        dropped_own_.clear();
    }
}

GpuPost GpuDevice::gpu_present(const GlFrameCmd& cmd, GlPostParts& parts, uint32_t& seq)
{
    Presenter& s = static_cast<Presenter&>(*this);
    seq = 0;
    auto lk = s.scan_lock();
    gwhy_ = GpuWhy::Table;
    if (!table_)
        return GpuPost::Gone;
    gpu_dropped();
    if constexpr (board::kGlUpSpans > 0)
        gpu_spans_back();
    gwhy_ = GpuWhy::Down;
    if (!gpu_up_)
        return GpuPost::Gone;
    if (!flat_lost_.empty()) {
        gwhy_ = GpuWhy::None;
        gstats_.skips++;
        return GpuPost::Skip;
    }
    gwhy_ = GpuWhy::AfterPresent;
    if (s.scan_held()) {
        gpu_mixed("a gpu frame after a present");
        return GpuPost::Mixed;
    }
    gwhy_ = GpuWhy::InScope;
    if (gscope_) {
        gpu_mixed("a second gpu frame in a scope");
        return GpuPost::Mixed;
    }
    gwhy_ = GpuWhy::None;
    if (cmd.damage.x1 <= cmd.damage.x0 || cmd.damage.y1 <= cmd.damage.y0)
        return GpuPost::Posted;
    if (cmd.count > kGlMaxDraws) {
        gstats_.caps++;
        gwhy_ = GpuWhy::Draws;
        return GpuPost::Gone;
    }
    int i = -1, cap = ntgt() < 3 ? 2 : depth_;
    for (int k = 0; k < ntgt() && i < 0 && gpu_queued() < cap; k++)
        if (gst_[k] == GState::Free)
            i = k;
    if (i < 0 || gpu_in_flight() + 1 > (int)kGlInFlight) {
        gstats_.skips++;
        return GpuPost::Skip;
    }
    GlFrameCmd& c = gcmd_;
    gl_copy(c, cmd);
    c.target = gbuf_[i].id;
    if constexpr (Presenter::kScanCopy)
        if (!gpu_part_mask(&c))
            return GpuPost::Unready;
    Rect own{cmd.damage.x0, cmd.damage.y0, cmd.damage.x1, cmd.damage.y1}, sc = own;
    uint32_t idx = gpost_n_ + 1;
    bool whole = tfull_[i] || idx - tlast_[i] > 8;
    Rect pr[8 * 4 + 4];
    int pn = 0;
    if (!whole)
        for (uint32_t j = tlast_[i] + 1; j < idx; j++) {
            const GpuHist& e = thist_[j % 8];
            sc = sc.unite(e.r);
            for (int k = 0; k < e.n; k++)
                pr[pn++] = e.parts[k];
        }
    sc = whole ? kScreen : sc.intersect(kScreen);
    if ((c.flags & kGlCmdNoClear) && !same_rect(sc, own) && !parts.screen)
        c.flags &= ~kGlCmdNoClear;
    GpuHist own_hist{own, {}, 0};
    for (int k = 0; k < parts.n; k++)
        own_hist.parts[own_hist.n++] = pr[pn++] = Rect{parts.in[k].x0, parts.in[k].y0, parts.in[k].x1, parts.in[k].y1};
    if (!own_hist.n)
        own_hist.parts[own_hist.n++] = own;
    Rect up[4];
    int un = whole || !parts.n ? -1 : row_merge(pr, pn, up, 4);
    parts.posted = 0;
    parts.ground = 0;
    parts.united = GlRect{sc.x0, sc.y0, sc.x1, sc.y1};
    parts.target = i;
    if (un >= 2)
        gpu_split(c, parts, up, un);
    if (!table_->resolve(c))
        return GpuPost::Unready;
    if (!gl_->pend_ready()) {
        gstats_.skips++;
        return GpuPost::Skip;
    }
    ++gpost_n_;
    c.damage = parts.united;
    thist_[idx % 8] = own_hist;
    gidx_[i] = idx;
    tstale_[i] = false;
    seq = s.scan_screen_seq();
    gpu_seq_ = seq;
    table_->open_rows(gpu_open_rows(), true, gpu_hand(idx), gpu_spare());
    table_->commit(seq, c);
    if constexpr (Presenter::kScanCopy) {
        gpu_part_srcs(&c);
        gpu_win_mark(&c, seq);
    }
    gst_[i] = GState::Gpu;
    gseq_[i] = seq;
    gframe_[i] = true;
    gpu_done_store();
    gpost_[i] = now_ns();
    gscope_ = s.scan_scope();
    gafter_ = true;
    gpu_mail(seq, c, parts.label);
    if constexpr (board::kGlUpSpans > 0)
        gpu_spans_post();
    if constexpr (Presenter::kScanCopy)
        gpu_part_tail(i, seq);
#ifndef FD_ALSA
    if (keep_posted_) {
        if (!posted_)
            posted_ = std::make_unique<GlFrameCmd>();
        *posted_ = c;
        have_posted_ = true;
    }
#endif
    gstats_.frames++;
    s.scan_wake();
    return GpuPost::Posted;
}

GpuPost GpuDevice::gpu_flatten(const GlFrameCmd& cmd, int slot, int buf, uint32_t& seq)
{
    Presenter& s = static_cast<Presenter&>(*this);
    seq = 0;
    auto lk = s.scan_lock();
    gwhy_ = !table_ ? GpuWhy::Table : GpuWhy::Down;
    if (!table_ || !gpu_up_)
        return GpuPost::Gone;
    gpu_dropped();
    if constexpr (board::kGlUpSpans > 0)
        gpu_spans_back();
    gwhy_ = s.scan_held() ? GpuWhy::AfterPresent : GpuWhy::InScope;
    if (s.scan_held() || gscope_) {
        gpu_mixed("a flatten after a present");
        return GpuPost::Mixed;
    }
    gwhy_ = GpuWhy::FlatCap;
    if (cmd.count > kGlMaxDraws) {
        gstats_.caps++;
        return GpuPost::Gone;
    }
    gwhy_ = GpuWhy::None;
    uint32_t id = table_->buf_id(slot, buf);
    if (!id || gpu_in_flight() + 2 > (int)kGlInFlight || !flat_lost_.empty()) {
        gstats_.skips++;
        return GpuPost::Skip;
    }
    GlFrameCmd& c = gcmd_;
    gl_copy(c, cmd);
    c.target = id;
    if (!table_->resolve(c))
        return GpuPost::Unready;
    for (uint32_t d = 0; d < c.count; d++)
        for (int k = 0; k < gl_srcs(c.draws[d].op); k++)
            if (c.draws[d].src[k] == id) {
                gwhy_ = GpuWhy::SelfSample;
                return GpuPost::Gone;
            }
    if (!gl_->pend_ready()) {
        gstats_.skips++;
        return GpuPost::Skip;
    }
    seq = s.scan_next_seq();
    flat_seq_ = seq;
    table_->open_rows(gpu_open_rows(), false);
    table_->commit(seq, c);
    table_->flattened(slot, buf, c.damage);
    flat_.push_back(seq);
    gpu_done_store();
    gpu_mail(seq, c, "flatten");
    if constexpr (board::kGlUpSpans > 0)
        gpu_spans_post();
    gstats_.flats++;
    s.scan_wake();
    return GpuPost::Posted;
}

bool GpuDevice::gpu_rest_copy(uint32_t target, int slot, uint32_t layer, uint32_t version, bool slim,
                              const Rect* rows)
{
    Presenter& s = static_cast<Presenter&>(*this);
    auto lk = s.scan_lock();
    if (!table_ || !gpu_up_ || !target || s.scan_held() || gscope_ || gpu_in_flight() + 2 > (int)kGlInFlight ||
        !gl_->pend_ready())
        return false;
    gpu_dropped();
    GlFrameCmd c;
    c.target = target;
    c.flags = kGlCmdNoClear;
    c.damage = GlRect{0, 0, 1, 1};
    uint32_t seq = s.scan_seq() + 1;
    if (!table_->rest_copy(seq, c, slot, layer, version, slim, rows))
        return false;
    s.scan_next_seq();
    flat_seq_ = seq;
    flat_.push_back(seq);
    gpu_done_store();
    gpu_mail(seq, c, "rest copy");
    gstats_.flats++;
    s.scan_wake();
    return true;
}

GpuPost GpuDevice::gpu_spans_only(uint32_t& seq)
{
    seq = 0;
    if constexpr (board::kGlUpSpans == 0) {
        return GpuPost::Gone;
    } else {
        Presenter& s = static_cast<Presenter&>(*this);
        auto lk = s.scan_lock();
        gwhy_ = !table_ ? GpuWhy::Table : GpuWhy::Down;
        if (!table_ || !gpu_up_)
            return GpuPost::Gone;
        gwhy_ = GpuWhy::None;
        gpu_spans_back();
        if (!table_->ahead_owed())
            return GpuPost::Posted;
        if (gpu_in_flight() + 2 > (int)kGlInFlight || !gl_->pend_ready()) {
            gstats_.skips++;
            return GpuPost::Skip;
        }
        uint32_t next = s.scan_next_seq();
        if (!table_->span_only(next))
            return GpuPost::Posted;
        seq = next;
        flat_.push_back(seq);
        gpu_done_store();
        static const GlFrameCmd none{};
        gpu_mail(seq, none, "rows");
        gpu_spans_post();
        s.scan_wake();
        return GpuPost::Posted;
    }
}

int GpuDevice::gpu_in_flight() const
{
    int busy = (int)flat_.size();
    for (int i = 0; i < ntgt(); i++)
        busy += gst_[i] == GState::Gpu;
    return busy;
}

void GpuDevice::gpu_split(GlFrameCmd& c, GlPostParts& parts, const Rect* up, int un)
{
    Rect all = Rect{parts.united.x0, parts.united.y0, parts.united.x1, parts.united.y1};
    const bool lit = c.count && c.draws[c.count - 1].op == GlOp::Glass;
    uint32_t need = (parts.covers ? 0 : (uint32_t)un) + lit;
    for (uint32_t d = 0; d < c.count; d++) {
        const GlDraw& g = c.draws[d];
        Rect cl = Rect{g.clip.x0, g.clip.y0, g.clip.x1, g.clip.y1}.intersect(all);
        int met = 0;
        for (int k = 0; k < un; k++)
            met += !cl.intersect(up[k]).empty();
        if (g.op == GlOp::Fill && g.src[0] == kGpuPartMark && met > 1)
            return;
        need += (uint32_t)met;
    }
    if (need > kGlMaxDraws)
        return;
    gsplit_.count = c.count;
    std::copy(c.draws, c.draws + c.count, gsplit_.draws);
    uint32_t n = 0;
    for (int k = 0; k < un; k++) {
        const Rect& p = up[k];
        if (!parts.covers) {
            GlDraw& f = c.draws[n++];
            f = GlDraw{};
            f.op = GlOp::Fill;
            f.bare = lit ? kGlBare : 0;
            f.color = 0xFF000000u | (c.ground & 0xFFFFFFu);
            f.clip = GlRect{p.x0, p.y0, p.x1, p.y1};
            gl_rect(f.m, (float)p.x0, (float)p.y0, (float)(p.x1 - p.x0), (float)(p.y1 - p.y0), kPortraitW, kPortraitH);
            parts.ground += (int64_t)(p.x1 - p.x0) * (p.y1 - p.y0);
        }
        for (uint32_t d = 0; d < gsplit_.count; d++) {
            const GlDraw& g = gsplit_.draws[d];
            Rect cl = Rect{g.clip.x0, g.clip.y0, g.clip.x1, g.clip.y1}.intersect(p);
            if (cl.empty())
                continue;
            GlDraw& o = c.draws[n++];
            o = g;
            o.clip = GlRect{cl.x0, cl.y0, cl.x1, cl.y1};
        }
        parts.out[k] = GlRect{p.x0, p.y0, p.x1, p.y1};
    }
    if (lit) {
        c.draws[n] = gsplit_.draws[gsplit_.count - 1];
        c.draws[n++].clip = GlRect{};
    }
    c.count = n;
    c.flags |= kGlCmdNoClear;
    parts.posted = un;
}

uint32_t GpuDevice::gpu_posted_seq() const
{
    auto lk = static_cast<const Presenter&>(*this).scan_lock();
    return gpu_seq_;
}

bool GpuDevice::gpu_flats_idle() const
{
    auto lk = static_cast<const Presenter&>(*this).scan_lock();
    return flat_.empty();
}

bool GpuDevice::gpu_flats_fit(int n) const
{
    auto lk = static_cast<const Presenter&>(*this).scan_lock();
    return gpu_in_flight() + 1 + n <= (int)kGlInFlight;
}

uint32_t GpuDevice::last_flat_seq() const
{
    auto lk = static_cast<const Presenter&>(*this).scan_lock();
    return flat_seq_;
}

void GpuDevice::gpu_flats_lost(std::vector<uint32_t>& out)
{
    auto lk = static_cast<Presenter&>(*this).scan_lock();
    out.clear();
    out.swap(flat_lost_);
}

GpuWhy GpuDevice::gpu_why() const
{
    auto lk = static_cast<const Presenter&>(*this).scan_lock();
    return gwhy_;
}

GpuLand GpuDevice::gpu_land(uint32_t seq) const
{
    const Presenter& s = static_cast<const Presenter&>(*this);
    auto lk = s.scan_lock();
    if (!seq || s.scan_dark())
        return GpuLand::Gone;
    uint32_t fs = 0;
    int f = s.scan_front(&fs);
    if (fs == seq && f >= 2)
        return GpuLand::Shown;
    for (int i = 0; i < ntgt(); i++)
        if (gseq_[i] == seq && (gst_[i] == GState::Gpu || gst_[i] == GState::Ready || gst_[i] == GState::Flipping))
            return GpuLand::Wait;
    return GpuLand::Gone;
}

#ifndef FD_ALSA
bool GpuDevice::gpu_posted(GlFrameCmd& out) const
{
    auto lk = static_cast<const Presenter&>(*this).scan_lock();
    if (!have_posted_)
        return false;
    out = *posted_;
    return true;
}
#endif

void GpuDevice::gpu_mixed(const char* what)
{
    gstats_.mixed++;
    if (mixed_said_)
        return;
    mixed_said_ = true;
    fprintf(stderr, "funeos: gl frame scope mixed: %s, the first frame kept\n", what);
}

bool GpuDevice::gpu_after() const
{
    auto lk = static_cast<const Presenter&>(*this).scan_lock();
    return gafter_;
}

bool GpuDevice::gpu_off() const { return gpu_offed_.load(std::memory_order_acquire); }

GpuStats GpuDevice::gpu_stats() const
{
    auto lk = static_cast<const Presenter&>(*this).scan_lock();
    GpuStats g = gstats_;
    g.up = gpu_up_;
    g.gone = gpu_gone_;
    for (int i = 0; i < ntgt(); i++)
        g.ready += gst_[i] == GState::Ready;
    return g;
}

void GpuDevice::gpu_describe(std::string& out) const
{
    if (gl_) {
        GpuStats g = gpu_stats();
        char b[192];
        snprintf(b, sizeof b, ", gpu %s frames %u flips %u drops %u skips %u late %u hung %u exits %u fences %d",
                 g.up ? "up" : g.gone ? "gone" : "starting", g.frames, g.flips, g.drops, g.skips, g.late, g.hung,
                 g.exits, g.fences);
        out += b;
        if constexpr (Presenter::kScanCopy)
            out += " wins " + std::to_string(g.wins);
    } else if (!gpu_off_.empty()) {
        out += ", gpu off: " + gpu_off_;
    }
}

bool GpuDevice::gpu_stop()
{
    auto lk = static_cast<Presenter&>(*this).scan_lock();
    return gpu_gone_;
}

void GpuDevice::gpu_joined()
{
    if (gl_)
        gl_->files();
}

void GpuDevice::gpu_close()
{
    if constexpr (board::kGlUpSpans > 0)
        gpu_word_stop();
    if (gpu_keep_)
        return;
    Presenter& s = static_cast<Presenter&>(*this);
    for (GpuBuf& b : gbuf_)
        alloc_.target().free(b);
    for (int i = 0; i < ntgt(); i++)
        s.scan_untarget(i);
    for (PoolBuf& b : pool_)
        alloc_.pool().free(b);
    if constexpr (Presenter::kScanCopy)
        gpu_win_close();
}

void GpuDevice::gpu_files()
{
    if (GlClient* g = glp_.load(std::memory_order_acquire))
        g->files();
}

}
