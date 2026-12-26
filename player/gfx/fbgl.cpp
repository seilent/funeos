#include "present.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <drm/drm_fourcc.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#include "../core/crash.h"
#include "presentmode.h"

namespace fd {

namespace gp = glproto;

namespace {

int64_t mono_ns()
{
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}

constexpr size_t kDoneCap = 256;
constexpr const char* kFbNode = "/dev/graphics/fb0";

Rect less(Rect a, Rect b)
{
    Rect i = a.intersect(b);
    if (i.empty())
        return a;
    if (i.x0 <= a.x0 && i.x1 >= a.x1) {
        if (i.y0 <= a.y0 && i.y1 >= a.y1)
            return {};
        if (i.y0 <= a.y0)
            return {a.x0, i.y1, a.x1, a.y1};
        if (i.y1 >= a.y1)
            return {a.x0, a.y0, a.x1, i.y0};
    } else if (i.y0 <= a.y0 && i.y1 >= a.y1) {
        if (i.x0 <= a.x0)
            return {i.x1, a.y0, a.x1, a.y1};
        if (i.x1 >= a.x1)
            return {a.x0, a.y0, i.x0, a.y1};
    }
    return a;
}

bool fb_layout()
{
    int fd = ::open(kFbNode, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        fprintf(stderr, "funeos: %s: %s\n", kFbNode, strerror(errno));
        return false;
    }
    fb_var_screeninfo v{};
    bool ok = ioctl(fd, FBIOGET_VSCREENINFO, &v) == 0;
    int e = errno;
    ::close(fd);
    if (!ok) {
        fprintf(stderr, "funeos: %s info: %s\n", kFbNode, strerror(e));
        return false;
    }
    if (v.bits_per_pixel != (unsigned)board::kFbBpp || v.xres != (unsigned)kPortraitW ||
        v.yres != (unsigned)kPortraitH || v.red.offset != (unsigned)board::kFbRed ||
        v.green.offset != (unsigned)board::kFbGreen || v.blue.offset != (unsigned)board::kFbBlue) {
        fprintf(stderr, "funeos: fb %ux%u bpp %u r%u g%u b%u is not the %s layout\n", v.xres, v.yres,
                v.bits_per_pixel, v.red.offset, v.green.offset, v.blue.offset, board::kName);
        return false;
    }
    return true;
}

}

FbGlPresenter::~FbGlPresenter()
{
    stop();
    win_close();
}

bool FbGlPresenter::open(const std::string& spec, bool screen)
{
    PresentMode mode;
    if (!present_mode(spec, mode, kick_))
        return false;
    mem_.open(mode);
    if (!screen)
        return true;
    if (!fb_layout())
        return false;
    if (!gpu_alloc().attach(board::kGlBufDir))
        return false;
    if (!win_start()) {
        win_close();
        return false;
    }
    on_ = true;
    return true;
}

bool FbGlPresenter::win_start()
{
    efd_ = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    qfd_ = eventfd(0, EFD_CLOEXEC);
    gfd_ = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    int e = efd_ < 0 || qfd_ < 0 || gfd_ < 0 ? errno : 0;
    if (!e) {
        pthread_attr_t a;
        e = pthread_attr_init(&a);
        if (!e) {
            e = pthread_attr_setstacksize(&a, 65536);
            if (!e)
                e = pthread_create(&dtid_, &a, win_entry, this);
            pthread_attr_destroy(&a);
        }
    }
    if (e) {
        fprintf(stderr, "funeos: present thread: %s\n", strerror(e));
        return false;
    }
    pthread_setname_np(dtid_, "fd-present");
    dthread_ = true;
    return true;
}

void* FbGlPresenter::win_entry(void* self)
{
    ((FbGlPresenter*)self)->win_run();
    return nullptr;
}

void FbGlPresenter::win_run()
{
    sigset_t all;
    sigfillset(&all);
    crash::fault_mask(&all);
    pthread_sigmask(SIG_BLOCK, &all, nullptr);
    crash::ThreadStack ts;
    std::vector<pollfd> f;
    bool gl = false;
    const char* why = nullptr;
    for (;;) {
        f.assign({{qfd_, POLLIN, 0}, {gfd_, POLLIN, 0}});
        int timeout = -1;
        int64_t d = INT64_MAX;
        gl = gpu_poll(f, d);
        if (gl && d != INT64_MAX)
            timeout = (int)std::clamp<int64_t>((d - mono_ns() + 999999) / 1000000, 0, 1000);
        if (poll(f.data(), f.size(), timeout) < 0) {
            if (errno == EINTR)
                continue;
            why = strerror(errno);
            break;
        }
        if (f[0].revents)
            break;
        if (f[1].revents) {
            uint64_t x;
            ssize_t n = read(gfd_, &x, sizeof x);
            (void)n;
        }
        if (gl)
            gpu_service();
    }
    if (why) {
        std::lock_guard<std::mutex> lk(mu_);
        win_lost(why);
    }
    if (gl)
        gpu_retire_lost();
}

void FbGlPresenter::win_lost(const char* why)
{
    if (lost_)
        return;
    fprintf(stderr, "funeos: gl window presenter lost: %s\n", why);
    lost_ = true;
    cv_.notify_all();
    waiting_ = false;
    scan_event();
}

void FbGlPresenter::win_close()
{
    gpu_close();
    for (int* fd : {&gfd_, &efd_, &qfd_}) {
        if (*fd >= 0)
            ::close(*fd);
        *fd = -1;
    }
    on_ = false;
}

bool FbGlPresenter::claimable() const
{
    if (gpu_in_flight() + 1 > (int)kGlInFlight)
        return false;
    if (!gpu_deep())
        return !gpu_busy();
    return gpu_claimable(false, 0);
}

template <class Ready>
bool FbGlPresenter::win_wait(std::unique_lock<std::mutex>& lk, const char* where, Ready ready)
{
    constexpr int64_t kMostNs = 2000000000;
    constexpr int kStuckLines = 8;
    const int64_t t0 = mono_ns();
    bool waited = false, done = ready();
    while (!done && !(stuck_ && stuck_at_ == gpu_done_seq()) && mono_ns() - t0 < kMostNs) {
        waited = true;
        cv_.wait_for(lk, std::chrono::nanoseconds(board::kFbPeriodNs));
        done = ready();
    }
    if (waited) {
        waits_++;
        wait_ns_ += mono_ns() - t0;
    }
    if (!done && !(stuck_ && stuck_at_ == gpu_done_seq())) {
        stuck_ = true;
        stuck_at_ = gpu_done_seq();
        if (stuck_said_ < kStuckLines && ++stuck_said_)
            fprintf(stderr, "funeos: gl %s waited %lld ms for the gpu, done %u, %d in flight, goes on without it\n",
                    where, (long long)((mono_ns() - t0) / 1000000), stuck_at_, gpu_in_flight());
    }
    return done;
}

bool FbGlPresenter::win_scope(std::unique_lock<std::mutex>& lk)
{
    if (held_)
        return true;
    int b = 1 - lay_last_;
    if (!win_wait(lk, "cpu frame", [&] {
            return lost_ || !gpu_up() || (claimable() && (int32_t)(lay_seq_[b] - gpu_done_seq()) <= 0);
        }))
        return false;
    cpu_seq_ = ++seq_;
    lay_b_ = lay_last_ = b;
    held_ = scope_;
    conv_ns_ = 0;
    rows_ = own_ = {};
    return true;
}

void FbGlPresenter::win_frame(Rect p)
{
    std::unique_lock<std::mutex> lk(mu_);
    if (gpu_cpu_frame(p))
        return;
    scan_owe(p);
    if (lost_ || dark_ || !gpu_up())
        return;
    if (!win_scope(lk)) {
        failed_++;
        return;
    }
    int b = lay_b_;
    Rect r = owed_[b];
    owed_[b] = {};
    rows_ = rows_.unite(r);
    own_ = own_.unite(p.intersect(kScreen));
    uint32_t* px = gpu_win_px(b);
    lk.unlock();
    int64_t t0 = mono_ns();
    S src = mem_.screen();
    for (int y = r.y0; y < r.y1; y++)
        copy_px(px + (size_t)y * kPortraitW + r.x0, src.row(y) + r.x0, r.x1 - r.x0);
    int64_t t1 = mono_ns();
    lk.lock();
    gpu_win_count(r);
    convert_ns_ += t1 - t0;
    conv_ns_ += t1 - t0;
    if (!held_)
        win_post();
}

void FbGlPresenter::win_post()
{
    if (rows_.empty() && own_.empty())
        return;
    int t = -1;
    if (gpu_win_post(lay_b_, rows_, own_, cpu_seq_, t) == GpuPost::Posted) {
        if (t >= 0) {
            lay_seq_[lay_b_] = cpu_seq_;
            screen_seq_ = cpu_seq_;
            lay_t_[t] = true;
            conv_t_[t] = conv_ns_;
            win_seq_[t] = cpu_seq_;
        }
    } else {
        owed_[lay_b_] = owed_[lay_b_].unite(rows_);
        scan_owe(own_);
        failed_++;
    }
    rows_ = own_ = {};
}

void FbGlPresenter::scan_ready(int t, uint32_t seq)
{
    int64_t at = mono_ns() + board::kFbLatchNs;
    front_ = 2 + t;
    front_seq_ = seq;
    vbl_ns_ = at;
    if (!std::exchange(lay_t_[t], false))
        scan_owe_full();
    if (done_.size() >= kDoneCap)
        done_.erase(done_.begin());
    PanDone d{seq, std::exchange(conv_t_[t], 0), board::kFbLatchNs, at};
    gpu_times(d, true);
    d.win = win_seq_[t] == seq;
    done_.push_back(d);
    pans_++;
    cv_.notify_all();
}

void FbGlPresenter::win_part(const Rect* parts, const Rect* painted, int n)
{
    for (int k = 0; k < n; k++)
        if (!painted[k].empty())
            mem_.present(painted[k]);
    std::unique_lock<std::mutex> lk(mu_);
    for (int k = 0; k < n; k++)
        scan_owe(painted[k]);
    part_b_ = -1;
    part_n_ = 0;
    if (lost_ || dark_ || !gpu_up())
        return;
    int b = 1 - lay_last_;
    bool got = win_wait(
        lk, "frame part", [&] { return lost_ || !gpu_up() || (int32_t)(lay_seq_[b] - gpu_done_seq()) <= 0; });
    if (!got || lost_ || !gpu_up())
        return;
    for (int k = 0; k < n; k++)
        part_rows_[k] = owed_[b].intersect(parts[k]);
    for (int k = 0; k < n; k++)
        owed_[b] = less(owed_[b], parts[k]);
    part_b_ = b;
    part_n_ = n;
    uint32_t* px = gpu_win_px(b);
    lk.unlock();
    int64_t t1 = mono_ns();
    S src = mem_.screen();
    for (int k = 0; k < n; k++) {
        const Rect& r = part_rows_[k];
        for (int y = r.y0; y < r.y1; y++)
            copy_px(px + (size_t)y * kPortraitW + r.x0, src.row(y) + r.x0, r.x1 - r.x0);
    }
    int64_t t2 = mono_ns();
    lk.lock();
    for (int k = 0; k < n; k++)
        gpu_win_count(part_rows_[k]);
    part_ns_ = t2 - t1;
    convert_ns_ += part_ns_;
}

void FbGlPresenter::win_part_end()
{
    std::lock_guard<std::mutex> lk(mu_);
    if (part_b_ < 0)
        return;
    for (int k = 0; k < part_n_; k++)
        owed_[part_b_] = owed_[part_b_].unite(part_rows_[k]);
    part_b_ = -1;
    part_n_ = 0;
}

void FbGlPresenter::win_part_posted(int t, uint32_t seq, uint32_t id, gp::Spans& to)
{
    for (int k = 0; k < part_n_ && to.n < (uint32_t)board::kGlUpSpans; k++) {
        Rect r = part_rows_[k];
        if (r.empty())
            continue;
        if (2 * (r.x1 - r.x0) > kPortraitW || r.y1 - r.y0 < 16) {
            r.x0 = 0;
            r.x1 = kPortraitW;
        }
        to.s[to.n++] = gp::Span{id, (uint16_t)r.y0, (uint16_t)r.y1, (uint16_t)r.x0, (uint16_t)r.x1};
    }
    lay_seq_[part_b_] = seq;
    lay_last_ = part_b_;
    lay_t_[t] = true;
    conv_t_[t] = part_ns_;
    part_b_ = -1;
    part_n_ = 0;
}

void FbGlPresenter::win_settle(std::unique_lock<std::mutex>& lk)
{
    win_wait(lk, "settle", [&] { return !dthread_ || lost_ || !gpu_busy(); });
}

FbGlPresenter::S FbGlPresenter::shown(uint32_t* seq) const
{
    int i = 0;
    {
        std::lock_guard<std::mutex> lk(mu_);
        *seq = front_seq_;
        i = (int)(front_seq_ & 1);
        if (!front_seq_ || rb_seq_[i] != front_seq_)
            return {};
    }
    size_t bytes = (size_t)kPortraitW * kPortraitH * sizeof(uint32_t);
    rb_px_.resize((size_t)kPortraitW * kPortraitH);
    if (pread(gpu_win_dump(i), rb_px_.data(), bytes, 0) != (ssize_t)bytes)
        return {};
    return S{rb_px_.data(), kPortraitW};
}

int64_t FbGlPresenter::show_at(int64_t now_ms, bool learn) const
{
    if (!on_)
        return mem_.show_at(now_ms, learn);
    int64_t p = board::kFbPeriodNs, now = mono_ns(), want = now + 2 * p, at = want;
    std::lock_guard<std::mutex> lk(mu_);
    if (vbl_ns_ > 0 && now - vbl_ns_ <= 4 * p)
        at = vbl_ns_ + std::max<int64_t>(1, (want - vbl_ns_ + p - 1) / p) * p;
    return now_ms + (at - now) / 1000000;
}

std::string FbGlPresenter::describe() const
{
    PresentMode mode = mem_.mode();
    const char* m = mode == PresentMode::Direct ? "direct" : mode == PresentMode::Copy ? "copy" : "warp";
    std::string out = std::string(m) + (kick_ ? "+kick" : "") + (on_ ? " gl window" : " (memory)");
    gpu_describe(out);
    return out;
}

bool FbGlPresenter::ready()
{
    if (!on_)
        return true;
    std::lock_guard<std::mutex> lk(mu_);
    return !gpu_busy();
}

bool FbGlPresenter::claim()
{
    if (!on_)
        return true;
    std::lock_guard<std::mutex> lk(mu_);
    if (claimable())
        return true;
    waiting_ = true;
    return false;
}

int FbGlPresenter::frame_wait(int64_t now_ms, int64_t drawn_ms)
{
    return frame_wait_ms(period_us(), claim(), now_ms, drawn_ms);
}

bool FbGlPresenter::take_done(PanDone& d)
{
    std::lock_guard<std::mutex> lk(mu_);
    if (done_.empty())
        return false;
    d = done_.front();
    done_.erase(done_.begin());
    return true;
}

void FbGlPresenter::present(Rect dirty)
{
    note(PresentOp::Dirty, dirty);
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (cpu_full_)
            dirty = kScreen;
        cpu_full_ = false;
    }
    mem_.present(dirty);
    if (on_)
        win_frame(dirty);
}

void FbGlPresenter::present_warp()
{
    note(PresentOp::Warp);
    mem_.present_warp();
    if (on_)
        win_frame(kScreen);
}

void FbGlPresenter::present_turn()
{
    note(PresentOp::Turn);
    mem_.present_warp();
    if (on_)
        win_frame(kScreen);
}

void FbGlPresenter::flip()
{
    note(PresentOp::Flip);
    mem_.flip();
    if (!scope_)
        return;
    gpu_frame_begin();
    scope_ = false;
    std::lock_guard<std::mutex> lk(mu_);
    if (!held_)
        return;
    held_ = false;
    win_post();
}

void FbGlPresenter::sleep(bool on)
{
    if (!on_)
        return;
    std::unique_lock<std::mutex> lk(mu_);
    if (on) {
        dark_ = true;
        gpu_sleep();
        scan_owe_full();
        win_settle(lk);
        return;
    }
    dark_ = false;
    lk.unlock();
    scan_wake();
}

void FbGlPresenter::flush()
{
    if (!on_)
        return;
    std::unique_lock<std::mutex> lk(mu_);
    win_settle(lk);
}

void FbGlPresenter::stop()
{
    if (!dthread_)
        return;
    if (!gpu_stop())
        flush();
    uint64_t one = 1;
    ssize_t n = write(qfd_, &one, sizeof one);
    (void)n;
    pthread_join(dtid_, nullptr);
    dthread_ = false;
    gpu_joined();
}

bool GpuDevice::gpu_win_open(uint32_t id)
{
    for (GpuBuf& b : lay_) {
        if (!alloc_.pool().make(b, kPortraitW, kPortraitH, GpuUse::Layer))
            return false;
        b.id = id++;
    }
    for (GpuBuf& b : dump_) {
        if (!alloc_.pool().make(b, kPortraitW, kPortraitH, GpuUse::Dump))
            return false;
        b.id = id++;
    }
    return true;
}

uint64_t GpuDevice::gpu_win_size() const { return lay_[0].size + lay_[1].size + dump_[0].size + dump_[1].size; }

void GpuDevice::gpu_win_close()
{
    for (GpuBuf& b : lay_)
        alloc_.pool().free(b);
    for (GpuBuf& b : dump_)
        alloc_.pool().free(b);
}

bool GpuDevice::gpu_win_import(GlClient& g)
{
    bool sent = true;
    for (const GpuBuf& b : lay_)
        sent = sent && g.import(b.id, b.fd, (uint32_t)b.w, (uint32_t)b.h, b.pitch, DRM_FORMAT_XRGB8888,
                                gp::Role::Layer);
    for (const GpuBuf& b : dump_)
        sent = sent && g.import(b.id, b.fd, (uint32_t)b.w, (uint32_t)b.h, b.pitch, DRM_FORMAT_XRGB8888,
                                gp::Role::Dump);
    return sent;
}

bool GpuDevice::gpu_win_imported(const GlClient& g) const
{
    return g.imported(lay_[0].id) && g.imported(lay_[1].id) && g.imported(dump_[0].id) && g.imported(dump_[1].id);
}

bool GpuDevice::gpu_win_done(GlClient& g)
{
    Presenter& s = static_cast<Presenter&>(*this);
    bool screen = false;
    for (;;) {
        int i = -1;
        for (int k = 0; k < ntgt(); k++)
            if (gst_[k] == GState::Gpu && (i < 0 || (int32_t)(gseq_[k] - gseq_[i]) < 0))
                i = k;
        if (i < 0 || !g.complete(gseq_[i]))
            return screen;
        if (!gpu_drawn(g, gseq_[i], false, screen)) {
            g.release(gseq_[i]);
            gst_[i] = GState::Free;
            tfull_[i] = true;
            s.win_failed(i);
            continue;
        }
        gdone_at_[i] = g.done_at(gseq_[i]);
        gsent_at_[i] = g.sent_at(gseq_[i]);
        g.release(gseq_[i]);
        gst_[i] = GState::Free;
        int64_t now = now_ns();
        gready_[i] = now;
        gpu_own_at(i);
        tlast_[i] = gidx_[i];
        tfull_[i] = false;
        if (gframe_[i]) {
            flip_gpu_ns_ = now - gpost_[i];
            flip_seq_ = gseq_[i];
        }
        flip_ready_ns_ = 0;
        flip_post_ns_ = gpost_[i];
        flip_done_ns_ = gdone_at_[i] >= gpost_[i] ? gdone_at_[i] - gpost_[i] : -1;
        flip_sent_ns_ = gsent_at_[i] >= gpost_[i] ? gsent_at_[i] - gpost_[i] : -1;
        gstats_.flips++;
        s.scan_ready(i, gseq_[i]);
    }
}

bool GpuDevice::gpu_win_moves() { return static_cast<Presenter&>(*this).win_moves(); }

void GpuDevice::gpu_win_lost(const GlFrameCmd& c)
{
    for (uint32_t d = 0; d < c.count; d++)
        for (int k = 0; k < gl_srcs(c.draws[d].op); k++)
            if (c.draws[d].src[k] == lay_[0].id || c.draws[d].src[k] == lay_[1].id)
                static_cast<Presenter&>(*this).scan_owe_full();
}

uint32_t* GpuDevice::gpu_win_px(int b) const { return lay_[b].px; }

void GpuDevice::gpu_win_count(const Rect& r)
{
    gstats_.win_bytes += (uint64_t)std::max(r.x1 - r.x0, 0) * (uint64_t)std::max(r.y1 - r.y0, 0) * sizeof(uint32_t);
}

int GpuDevice::gpu_win_dump(int i) const { return dump_[i].fd; }

void GpuDevice::gpu_win_mark(GlFrameCmd* c, uint32_t seq)
{
    if (static_cast<Presenter&>(*this).win_mark(seq))
        c->flags |= kGlCmdReadback;
}

void GpuDevice::gpu_readback(bool on) { static_cast<Presenter&>(*this).win_readback(on); }

const char* GpuDevice::gpu_slot_read(int slot, int buf, int w, int h, std::vector<uint32_t>& out)
{
    GlClient* g = glp_.load(std::memory_order_acquire);
    if (!g || !g->config().slot_read)
        return "the helper started without dev/slotdump";
    if ((uint64_t)w * (uint64_t)h > (uint64_t)kPortraitW * kPortraitH)
        return "past the dump buffer";
    GlFrameCmd c;
    c.flags = kGlCmdNoClear | kGlCmdSlotRead;
    c.damage = GlRect{0, 0, w, h};
    uint32_t seq = 0, lost = gpu_lost_gen();
    if (gpu_flatten(c, slot, buf, seq) != GpuPost::Posted)
        return "not posted";
    static_cast<Presenter&>(*this).win_slot(seq);
    for (int k = 0; k < 250 && (int32_t)(gpu_done_seq() - seq) < 0 && gpu_lost_gen() == lost; k++)
        usleep(2000);
    if (gpu_lost_gen() != lost || (int32_t)(gpu_done_seq() - seq) < 0)
        return "not done";
    out.resize((size_t)w * h);
    size_t bytes = out.size() * sizeof(uint32_t);
    if (pread(dump_[seq & 1].fd, out.data(), bytes, 0) != (ssize_t)bytes)
        return "not read";
    return nullptr;
}

void GpuDevice::gpu_part(const Rect* parts, const Rect* painted, int n)
{
    static_cast<Presenter&>(*this).win_part(parts, painted, n);
}

void GpuDevice::gpu_part_end() { static_cast<Presenter&>(*this).win_part_end(); }

bool GpuDevice::gpu_part_mask(GlFrameCmd* c)
{
    bool staged = static_cast<Presenter&>(*this).win_part_b() >= 0;
    for (uint32_t d = 0; d < c->count; d++) {
        GlDraw& g = c->draws[d];
        if (g.op != GlOp::Quad || g.src[0] != 0)
            continue;
        if (!staged)
            return false;
        g.op = GlOp::Fill;
        g.src[0] = kGpuPartMark;
    }
    return true;
}

void GpuDevice::gpu_part_srcs(GlFrameCmd* c)
{
    int b = static_cast<Presenter&>(*this).win_part_b();
    for (uint32_t d = 0; d < c->count; d++) {
        GlDraw& g = c->draws[d];
        if (g.op == GlOp::Fill && g.src[0] == kGpuPartMark) {
            g.op = GlOp::Quad;
            g.src[0] = lay_[b].id;
        }
    }
}

void GpuDevice::gpu_part_tail(int t, uint32_t seq)
{
    Presenter& s = static_cast<Presenter&>(*this);
    int b = s.win_part_b();
    if (b >= 0)
        s.win_part_posted(t, seq, lay_[b].id, tails_.back());
}

GpuPost GpuDevice::gpu_win_post(int b, Rect rows, Rect own, uint32_t seq, int& t)
{
    Presenter& s = static_cast<Presenter&>(*this);
    t = -1;
    if (!gpu_up_)
        return GpuPost::Gone;
    own = own.intersect(kScreen);
    rows = rows.intersect(kScreen);
    if (own.empty() && rows.empty())
        return GpuPost::Posted;
    int i = -1;
    for (int k = 0; k < ntgt() && i < 0 && gpu_queued() < 2; k++)
        if (gst_[k] == GState::Free)
            i = k;
    if (i < 0 || gpu_in_flight() + 1 > (int)kGlInFlight || !gl_->pend_ready()) {
        gstats_.skips++;
        return GpuPost::Skip;
    }
    GlFrameCmd c;
    c.target = gbuf_[i].id;
    c.flags = kGlCmdNoClear;
    c.count = 1;
    GlDraw& d = c.draws[0];
    d.op = GlOp::Quad;
    d.src[0] = lay_[b].id;
    d.sub[0] = GlRect{0, 0, kPortraitW, kPortraitH};
    d.fmt = GlFmt::Opaque;
    d.blend = GlBlend::Copy;
    d.clip = GlRect{0, 0, kPortraitW, kPortraitH};
    gl_rect(d.m, 0, 0, kPortraitW, kPortraitH, kPortraitW, kPortraitH);
    Rect sc = own;
    uint32_t idx = ++gpost_n_;
    if (tfull_[i] || idx - tlast_[i] > 8)
        sc = kScreen;
    else
        for (uint32_t j = tlast_[i] + 1; j < idx; j++)
            sc = sc.unite(thist_[j % 8].r);
    sc = sc.intersect(kScreen);
    c.damage = GlRect{sc.x0, sc.y0, sc.x1, sc.y1};
    thist_[idx % 8] = GpuHist{own, {own}, 1};
    gidx_[i] = idx;
    gst_[i] = GState::Gpu;
    gseq_[i] = seq;
    gframe_[i] = false;
    gpost_[i] = now_ns();
    gpu_done_store();
    gpu_win_mark(&c, seq);
    gpu_mail(seq, c, "cpu frame");
    tails_.emplace_back();
    gp::Spans& to = tails_.back();
    to.n = 0;
    if (!rows.empty()) {
        if (2 * (rows.x1 - rows.x0) > lay_[b].w || rows.y1 - rows.y0 < 16) {
            rows.x0 = 0;
            rows.x1 = lay_[b].w;
        }
        to.s[to.n++] = gp::Span{lay_[b].id, (uint16_t)rows.y0, (uint16_t)rows.y1, (uint16_t)rows.x0,
                                (uint16_t)rows.x1};
    }
    gstats_.wins++;
    t = i;
    s.scan_wake();
    return GpuPost::Posted;
}

}
