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
    if (!s.scan_on() || gl_)
        return;
    if (nogpu) {
        if constexpr (board::kGlLoss == board::GlLoss::End) {
            crash::end("gl end: dev/nogpu is set");
            return;
        }
        gpu_off_ = "dev/nogpu";
        log_info("funeos: gl off: dev/nogpu\n");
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
        ok = ok && alloc_.make(gbuf_[i], kPortraitW, kPortraitH, GpuUse::Target);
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
                 alloc_.make(b, w, gpu_alloc_h(classes[i]), classes[i].group ? GpuUse::Group : GpuUse::Layer);
            if (ok && b.pitch % GpuAlloc::kPitchAlign) {
                fprintf(stderr, "funeos: gl class %zu pitch %u is not a multiple of 64\n", i, b.pitch);
                ok = false;
            }
            b.w = classes[i].w;
            b.logical_h = classes[i].h;
            b.opaque = classes[i].opaque;
            b.group = classes[i].group;
        }
    uint32_t id = 1;
    for (int i = 0; i < ng; i++) {
        GpuBuf& b = gbuf_[i];
        b.id = id++;
        if constexpr (GpuAlloc::kTargetPx)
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
    at = 0;
    for (size_t i = 0; i < classes.size(); i++) {
        uint64_t kb = 0;
        for (int j = 0; j < classes[i].bufs; j++, at++) {
            pool_[at].id = id++;
            pool += pool_[at].size;
            kb += pool_[at].size;
        }
        char one[64];
        snprintf(one, sizeof one, "%s%dx%d%s%s %d %llu", i ? ", " : "", classes[i].w, gpu_alloc_h(classes[i]),
                 classes[i].opaque ? " xr24" : "", classes[i].fold ? " fold" : "", classes[i].bufs,
                 (unsigned long long)(kb >> 10));
        by += one;
    }
    GlConfig cfg = c;
    if (cfg.as_bytes == kGlAsBytes)
        cfg.as_bytes = gl_as_bytes(pool >> 10);
    if (ok)
        log_info("funeos: gl pool %llu KiB, at depth 2 %llu KiB, RLIMIT_AS %llu KiB, classes %s\n",
                 (unsigned long long)(pool >> 10), (unsigned long long)((pool + (ng < 3 ? gbuf_[0].size : 0)) >> 10),
                 (unsigned long long)(cfg.as_bytes >> 10), by.c_str());
    auto g = ok ? std::make_unique<GlClient>(cfg) : nullptr;
    if (!g || !g->start()) {
        gpu_off_ = g ? g->why() : "no gpu buffers";
        if constexpr (board::kGlLoss == board::GlLoss::End)
            crash::end("gl end: " + gpu_off_);
        if (g)
            gpu_mark(*g, g->mark());
        if (!ok)
            fprintf(stderr, "funeos: gl off: no gpu buffers\n");
        for (GpuBuf& b : gbuf_)
            alloc_.free(b);
        for (PoolBuf& b : pool_)
            alloc_.free(b);
        pool_.clear();
        if constexpr (Presenter::kScanCopy)
            gpu_win_close();
        return;
    }
    mail_.reserve(kGlInFlight);
    mail_out_.reserve(kGlInFlight);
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

void GpuDevice::gpu_service()
{
    Presenter& s = static_cast<Presenter&>(*this);
    GlClient& g = *gl_;
    g.service();
    std::vector<std::pair<uint32_t, GlFrameCmd>>& mail = mail_out_;
    mail.clear();
    bool imports = false;
    {
        auto lk = s.scan_lock();
        mail.swap(mail_);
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
    }
    std::vector<size_t> lost;
    flat_bad_.clear();
    for (size_t i = 0; i < mail.size(); i++) {
        const GlFrameCmd& c = mail[i].second;
        bool bad = false;
        for (uint32_t d = 0; d < c.count && !bad; d++)
            for (int k = 0; k < gl_srcs(c.draws[d].op); k++)
                bad = bad || std::find(flat_bad_.begin(), flat_bad_.end(), c.draws[d].src[k]) != flat_bad_.end();
        bool flat = std::find(flat_out_.begin(), flat_out_.end(), mail[i].first) != flat_out_.end();
        bool posted = !bad && g.state() == GlState::Up;
        if constexpr (board::kGlUpSpans > 0) {
            gpu_spans_next(g, i);
            posted = posted && (c.target ? g.frame(mail[i].first, c) : g.spans(mail[i].first));
        } else {
            posted = posted && g.frame(mail[i].first, c);
        }
        if (!posted) {
            lost.push_back(i);
            if (flat && c.target)
                flat_bad_.push_back(c.target);
        }
    }
    bool wake = false;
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
        }
        bool screen = false;
        for (size_t li : lost) {
            uint32_t seq = mail[li].first;
            for (int i = 0; i < ntgt(); i++)
                if (gst_[i] == GState::Gpu && gseq_[i] == seq) {
                    gst_[i] = GState::Free;
                    screen = true;
                }
            const GlFrameCmd& c = mail[li].second;
            for (uint32_t d = 0; d < c.count; d++)
                for (int k = 0; k < gl_srcs(c.draws[d].op); k++)
                    dropped_.push_back(c.draws[d].src[k]);
            if constexpr (board::kGlUpSpans > 0)
                gpu_spans_lost(li);
            if constexpr (Presenter::kScanCopy)
                gpu_win_lost(c);
            auto at = std::find(flat_.begin(), flat_.end(), seq);
            if (at != flat_.end()) {
                flat_.erase(at);
                screen = screen || c.target;
            }
            gstats_.drops++;
        }
        flat_.erase(std::remove_if(flat_.begin(), flat_.end(),
                                   [&](uint32_t seq) {
                                       if (!g.complete(seq))
                                           return false;
                                       g.release(seq);
                                       return true;
                                   }),
                    flat_.end());
        gpu_done_store();
        if (screen && !gpu_gone_)
            gpu_bump();
        if constexpr (Presenter::kScanCopy)
            gpu_win_done(g);
        else
            for (int i = 0; i < ntgt(); i++)
                if (gst_[i] == GState::Gpu && g.complete(gseq_[i])) {
                    gdone_at_[i] = g.done_at(gseq_[i]);
                    gsent_at_[i] = g.sent_at(gseq_[i]);
                    g.release(gseq_[i]);
                    gst_[i] = s.scan_dark() ? GState::Free : GState::Ready;
                    gstats_.drops += s.scan_dark();
                    gready_[i] = now_ns();
                    tlast_[i] = gidx_[i];
                    tfull_[i] = false;
                }
        gpu_done_store();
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
        if (board::kGlLoss != board::GlLoss::End && gpu_retry_wait_ && !gpu_park_.load(std::memory_order_relaxed)) {
            if (g.hung()) {
                gpu_retry_wait_ = false;
                fprintf(stderr, "funeos: gl no retry, the helper was not reaped\n");
            } else if (g.reaped() || g.pid() <= 0) {
                gpu_retry_wait_ = false;
                gpu_retry_at_ = now_ns() + g.config().retry_ns[gstats_.retries];
                gpu_park_.store(true, std::memory_order_release);
                wake = true;
            }
        }
    }
    if (wake)
        s.scan_event();
}

void GpuDevice::gpu_flip()
{
    Presenter& s = static_cast<Presenter&>(*this);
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
    flip_ready_ns_ = at - gready_[best];
    flip_post_ns_ = gpost_[best];
    flip_done_ns_ = gdone_at_[best] >= gpost_[best] ? gdone_at_[best] - gpost_[best] : -1;
    flip_sent_ns_ = gsent_at_[best] >= gpost_[best] ? gsent_at_[best] - gpost_[best] : -1;
    s.scan_flipped();
    gstats_.flips++;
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
    if constexpr (board::kGlLoss == board::GlLoss::End)
        crash::end(std::string("gl end: ") + gl_fault_name(g.fault()) + ": " + g.why());
    bool marked = gpu_mark(g, g.fault() == GlFault::Init ? "init" : "exit");
    gpu_keep_ = gpu_keep_ || gpu_kept(g);
    gpu_retire();
    gpu_bump();
    if constexpr (board::kGlLoss != board::GlLoss::End) {
        if (marked || g.fault() != GlFault::Init)
            return;
        if (g.terminal())
            fprintf(stderr, "funeos: gl helper proto mismatch, CPU for the session\n");
        else if (gstats_.retries < g.config().retry_ns.size())
            gpu_retry_wait_ = true;
        else
            fprintf(stderr, "funeos: gl gave up after %u retries, CPU for the session\n", gstats_.retries);
    }
}

void GpuDevice::gpu_retry(int64_t now, bool idle)
{
    if constexpr (board::kGlLoss != board::GlLoss::End) {
        Presenter& s = static_cast<Presenter&>(*this);
        {
            auto lk = s.scan_lock();
            if (!gl_ || gpu_retry_at_ < 0 || now < gpu_retry_at_)
                return;
            if (!gpu_prepped_ && !idle && now < gpu_retry_at_ + gl_->config().retry_wait_ns)
                return;
        }
        size_t of = gl_->config().retry_ns.size();
        if (!gpu_prepped_) {
            if (!gl_->retry_prep()) {
                auto lk = s.scan_lock();
                gpu_retry_at_ = -1;
                fprintf(stderr, "funeos: gl retry %u of %zu not possible: %s, CPU for the session\n",
                        gstats_.retries + 1, of, gl_->why().c_str());
                return;
            }
            auto lk = s.scan_lock();
            gpu_prepped_ = true;
        }
        if (!gl_->retry_ready())
            return;
        uint32_t n = 0;
        {
            auto lk = s.scan_lock();
            gpu_retry_at_ = -1;
            gpu_prepped_ = false;
            n = ++gstats_.retries;
        }
        if (!gl_->retry()) {
            fprintf(stderr, "funeos: gl retry %u of %zu refused: %s, CPU for the session\n", n, of, gl_->why().c_str());
            return;
        }
        fprintf(stderr, "funeos: gl retry %u of %zu after a failed start, helper %d\n", n, of, (int)gl_->pid());
        {
            auto lk = s.scan_lock();
            gpu_gone_ = false;
            gpu_imported_ = false;
        }
        gpu_park_.store(false, std::memory_order_release);
        s.scan_wake();
    }
}

int64_t GpuDevice::gpu_retry_at(bool idle) const
{
    if constexpr (board::kGlLoss == board::GlLoss::End) {
        return -1;
    } else {
        auto lk = static_cast<const Presenter&>(*this).scan_lock();
        if (gpu_retry_at_ < 0 || !gl_)
            return -1;
        if (gpu_prepped_)
            return now_ns() + 2000000;
        return idle ? gpu_retry_at_ : gpu_retry_at_ + gl_->config().retry_wait_ns;
    }
}

void GpuDevice::gpu_retire()
{
    Presenter& s = static_cast<Presenter&>(*this);
    gpu_gone_ = true;
    gpu_up_ = false;
    mail_.clear();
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

GpuPost GpuDevice::gpu_present(const GlFrameCmd& cmd, uint32_t& seq)
{
    Presenter& s = static_cast<Presenter&>(*this);
    seq = 0;
    auto lk = s.scan_lock();
    gwhy_ = GpuWhy::Table;
    if (!table_)
        return GpuPost::Gone;
    table_->redirty(dropped_.data(), dropped_.size());
    dropped_.clear();
    if constexpr (board::kGlUpSpans > 0)
        gpu_spans_back();
    gwhy_ = GpuWhy::Down;
    if (!gpu_up_)
        return GpuPost::Gone;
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
    if (i < 0) {
        gstats_.skips++;
        return GpuPost::Skip;
    }
    GlFrameCmd c = cmd;
    c.target = gbuf_[i].id;
    if constexpr (Presenter::kScanCopy)
        if (!gpu_part_mask(&c))
            return GpuPost::Unready;
    if (!table_->resolve(c))
        return GpuPost::Unready;
    Rect own{cmd.damage.x0, cmd.damage.y0, cmd.damage.x1, cmd.damage.y1}, sc = own;
    uint32_t idx = ++gpost_n_;
    if (tfull_[i] || idx - tlast_[i] > 8)
        sc = kScreen;
    else
        for (uint32_t j = tlast_[i] + 1; j < idx; j++)
            sc = sc.unite(thist_[j % 8]);
    sc = sc.intersect(kScreen);
    c.damage = GlRect{sc.x0, sc.y0, sc.x1, sc.y1};
    thist_[idx % 8] = own;
    gidx_[i] = idx;
    seq = s.scan_screen_seq();
    gpu_seq_ = seq;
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
    mail_.push_back({seq, c});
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
    int busy = (int)flat_.size();
    for (int i = 0; i < ntgt(); i++)
        busy += gst_[i] == GState::Gpu;
    uint32_t id = table_->buf_id(slot, buf);
    if (!id || busy + 2 > (int)kGlInFlight) {
        gstats_.skips++;
        return GpuPost::Skip;
    }
    GlFrameCmd c = cmd;
    c.target = id;
    if (!table_->resolve(c))
        return GpuPost::Unready;
    for (uint32_t d = 0; d < c.count; d++)
        for (int k = 0; k < gl_srcs(c.draws[d].op); k++)
            if (c.draws[d].src[k] == id) {
                gwhy_ = GpuWhy::SelfSample;
                return GpuPost::Gone;
            }
    seq = s.scan_next_seq();
    flat_seq_ = seq;
    table_->commit(seq, c);
    flat_.push_back(seq);
    gpu_done_store();
    mail_.push_back({seq, c});
    if constexpr (board::kGlUpSpans > 0)
        gpu_spans_post();
    gstats_.flats++;
    s.scan_wake();
    return GpuPost::Posted;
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
        int busy = (int)flat_.size();
        for (int i = 0; i < ntgt(); i++)
            busy += gst_[i] == GState::Gpu;
        if (busy + 2 > (int)kGlInFlight) {
            gstats_.skips++;
            return GpuPost::Skip;
        }
        uint32_t next = s.scan_next_seq();
        if (!table_->span_only(next))
            return GpuPost::Posted;
        seq = next;
        flat_.push_back(seq);
        gpu_done_store();
        mail_.push_back({seq, GlFrameCmd{}});
        gpu_spans_post();
        s.scan_wake();
        return GpuPost::Posted;
    }
}

uint32_t GpuDevice::gpu_posted_seq() const
{
    auto lk = static_cast<const Presenter&>(*this).scan_lock();
    return gpu_seq_;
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

void GpuDevice::gpu_resync()
{
    Presenter& s = static_cast<Presenter&>(*this);
    bool copied = s.scan_copy(kScreen);
    auto lk = s.scan_lock();
    if (!copied)
        s.scan_owe_full();
    gafter_ = false;
}

bool GpuDevice::gpu_off() const
{
    auto lk = static_cast<const Presenter&>(*this).scan_lock();
    if (!gl_)
        return !gpu_off_.empty();
    return gpu_gone_ && !gpu_up_ && !gpu_retry_wait_ && gpu_retry_at_ < 0;
}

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
    if (gpu_keep_)
        return;
    Presenter& s = static_cast<Presenter&>(*this);
    for (GpuBuf& b : gbuf_)
        alloc_.free(b);
    for (int i = 0; i < ntgt(); i++)
        s.scan_untarget(i);
    for (PoolBuf& b : pool_)
        alloc_.free(b);
    if constexpr (Presenter::kScanCopy)
        gpu_win_close();
}

void GpuDevice::gpu_files()
{
    if (GlClient* g = glp_.load(std::memory_order_acquire))
        g->files();
}

}
