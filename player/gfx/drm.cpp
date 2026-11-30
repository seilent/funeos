#include "present.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <drm/drm.h>
#include <drm/drm_fourcc.h>
#include <drm/drm_mode.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#include "../core/crash.h"
#include "../core/log.h"
#include "fblayout.h"

#if defined(__aarch64__)
#include <arm_neon.h>
#endif

namespace fd {

namespace {

int sys_ioctl(int fd, unsigned long req, void* arg) { return ioctl(fd, req, arg); }

void* sys_map(int fd, size_t len, uint64_t off)
{
    void* p = mmap(nullptr, len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (off_t)off);
    return p == MAP_FAILED ? nullptr : p;
}

int64_t mono_ns()
{
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}

template <class T>
uint64_t ptr(T* p)
{
    return (uint64_t)(uintptr_t)p;
}

constexpr size_t kDoneCap = 256;
constexpr int64_t kCrtcSlowNs = 1000000000;
#ifdef FD_BOARD_PBREC
constexpr bool kFlipFallback = true, kDsiOnly = true;
#else
constexpr bool kFlipFallback = false, kDsiOnly = false;
#endif
static_assert(board::kOutputW == kPortraitW && board::kOutputH == kPortraitH, "the canvas fills the output");

bool present_mode(const std::string& spec, PresentMode& mode, bool& kick)
{
    std::string m = spec;
    kick = false;
    size_t plus = m.find('+');
    if (plus != std::string::npos) {
        if (m.substr(plus + 1) != "kick") {
            fprintf(stderr, "funeos: FD_PRESENT %s: want MODE or MODE+kick\n", spec.c_str());
            return false;
        }
        kick = true;
        m = m.substr(0, plus);
    }
    if (m == "direct")
        mode = PresentMode::Direct;
    else if (m == "copy")
        mode = PresentMode::Copy;
    else if (m == "warp")
        mode = PresentMode::Warp;
    else {
        fprintf(stderr, "funeos: FD_PRESENT %s: mode is direct, copy or warp\n", spec.c_str());
        return false;
    }
    return true;
}

}

DrmPresenter::~DrmPresenter()
{
    stop();
    drm_close();
}

bool DrmPresenter::open(const std::string& spec, bool screen)
{
    if (!screen) {
        PresentMode mode;
        bool kick;
        if (!present_mode(spec, mode, kick))
            return false;
        mem_.open(mode);
        return true;
    }
    int fd = ::open(kDrmCard, O_RDWR | O_CLOEXEC);
    if (fd < 0) {
        fprintf(stderr, "funeos: %s: %s\n", kDrmCard, strerror(errno));
        return false;
    }
    return drm_attach(spec, fd, sys_ioctl, sys_map, true);
}

bool DrmPresenter::open_drm(const std::string& spec, int fd, DrmIoctl io, DrmMap map)
{
    return drm_attach(spec, fd, io, map, false);
}

bool DrmPresenter::drm_attach(const std::string& spec, int fd, DrmIoctl io, DrmMap map, bool own)
{
    dfd_ = fd;
    dio_ = io;
    dmap_ = map;
    own_drm_ = own;
    PresentMode mode;
    if (!present_mode(spec, mode, kick_)) {
        drm_close();
        return false;
    }
    mem_.open(mode);
    if (!drm_setup() || !drm_start()) {
        drm_close();
        return false;
    }
    on_ = true;
    return true;
}

int DrmPresenter::drm_io(unsigned long req, void* arg)
{
    if (dfd_ < 0 || !dio_)
        return -1;
    int r;
    do
        r = dio_(dfd_, req, arg);
    while (r == -1 && (errno == EINTR || errno == EAGAIN));
    return r;
}

bool DrmPresenter::drm_setup()
{
    if (drm_io(DRM_IOCTL_SET_MASTER, nullptr)) {
        perror("funeos: drm master");
        return false;
    }
    master_ = true;
    drm_mode_card_res res{};
    if (drm_io(DRM_IOCTL_MODE_GETRESOURCES, &res)) {
        perror("funeos: drm resources");
        return false;
    }
    std::vector<uint32_t> crtcs(res.count_crtcs), conns(res.count_connectors);
    drm_mode_card_res got{};
    got.count_crtcs = res.count_crtcs;
    got.crtc_id_ptr = ptr(crtcs.data());
    got.count_connectors = res.count_connectors;
    got.connector_id_ptr = ptr(conns.data());
    if (drm_io(DRM_IOCTL_MODE_GETRESOURCES, &got)) {
        perror("funeos: drm resources");
        return false;
    }
    crtcs.resize(std::min<size_t>(crtcs.size(), got.count_crtcs));
    conns.resize(std::min<size_t>(conns.size(), got.count_connectors));
    std::vector<uint32_t> encs, props;
    uint32_t enc = 0;
    drm_mode_modeinfo mode{};
    for (uint32_t id : conns) {
        drm_mode_get_connector c{};
        c.connector_id = id;
        if (drm_io(DRM_IOCTL_MODE_GETCONNECTOR, &c) || c.connection != 1 || !c.count_modes)
            continue;
        if constexpr (kDsiOnly)
            if (c.connector_type != DRM_MODE_CONNECTOR_DSI)
                continue;
        std::vector<drm_mode_modeinfo> modes(c.count_modes);
        encs.assign(c.count_encoders, 0);
        props.assign(c.count_props, 0);
        std::vector<uint64_t> vals(c.count_props);
        drm_mode_get_connector full{};
        full.connector_id = id;
        full.count_modes = c.count_modes;
        full.modes_ptr = ptr(modes.data());
        full.count_encoders = c.count_encoders;
        full.encoders_ptr = ptr(encs.data());
        full.count_props = c.count_props;
        full.props_ptr = ptr(props.data());
        full.prop_values_ptr = ptr(vals.data());
        if (drm_io(DRM_IOCTL_MODE_GETCONNECTOR, &full) || full.connection != 1 || !full.count_modes)
            continue;
        modes.resize(std::min<size_t>(modes.size(), full.count_modes));
        encs.resize(std::min<size_t>(encs.size(), full.count_encoders));
        props.resize(std::min<size_t>(props.size(), full.count_props));
        mode = modes[0];
        for (const drm_mode_modeinfo& m : modes)
            if (m.type & DRM_MODE_TYPE_PREFERRED) {
                mode = m;
                break;
            }
        conn_ = id;
        enc = full.encoder_id;
        break;
    }
    if (!conn_) {
        fprintf(stderr, "funeos: drm has no connected connector with a mode\n");
        return false;
    }
    if (mode.hdisplay != board::kOutputW || mode.vdisplay != board::kOutputH) {
        fprintf(stderr, "funeos: drm mode %ux%u is not the %s layout\n", mode.hdisplay, mode.vdisplay,
                board::kName);
        return false;
    }
    period_ns_ = mode.clock ? (int64_t)mode.htotal * mode.vtotal * 1000000 / mode.clock : 16666667;
    if constexpr (kFlipFallback)
        mode_ = mode;
    if (enc)
        encs.insert(encs.begin(), enc);
    for (uint32_t e : encs) {
        drm_mode_get_encoder g{};
        g.encoder_id = e;
        if (drm_io(DRM_IOCTL_MODE_GETENCODER, &g))
            continue;
        crtc_ = g.crtc_id;
        for (size_t i = 0; !crtc_ && i < crtcs.size() && i < 32; i++)
            if (g.possible_crtcs >> i & 1)
                crtc_ = crtcs[i];
        if (crtc_)
            break;
    }
    if (!crtc_) {
        fprintf(stderr, "funeos: drm connector %u has no crtc\n", conn_);
        return false;
    }
    for (uint32_t id : props) {
        drm_mode_get_property g{};
        g.prop_id = id;
        if (!drm_io(DRM_IOCTL_MODE_GETPROPERTY, &g) && strncmp(g.name, "DPMS", sizeof g.name) == 0) {
            dpms_prop_ = id;
            break;
        }
    }
    if (!dpms_prop_) {
        fprintf(stderr, "funeos: drm connector %u has no DPMS property\n", conn_);
        return false;
    }
    for (Buf& b : buf_)
        if (!drm_buffer(b, board::kOutputW, board::kOutputH, true, false))
            return false;
    for (int y = 0; y < kPortraitH; y++)
        fill_px(buf_[0].px + (size_t)y * (buf_[0].pitch / 4), 0, board::kOutputW);
    drm_mode_crtc c{};
    c.set_connectors_ptr = ptr(&conn_);
    c.count_connectors = 1;
    c.crtc_id = crtc_;
    c.fb_id = buf_[0].fb;
    c.mode_valid = 1;
    c.mode = mode;
    if (drm_io(DRM_IOCTL_MODE_SETCRTC, &c)) {
        perror("funeos: drm setcrtc");
        return false;
    }
    front_ = 0;
    owed_[0] = owed_[1] = kScreen;
    return true;
}

bool DrmPresenter::drm_buffer(Buf& b, int w, int h, bool scanout, bool prime)
{
    drm_mode_create_dumb c{};
    c.width = (uint32_t)w;
    c.height = (uint32_t)h;
    c.bpp = 32;
    if (drm_io(DRM_IOCTL_MODE_CREATE_DUMB, &c)) {
        perror("funeos: drm dumb buffer");
        return false;
    }
    b.handle = c.handle;
    b.pitch = c.pitch;
    b.size = c.size;
    b.w = w;
    b.h = h;
    if (b.pitch < (uint32_t)w * 4 || b.pitch % 4 || b.size < (uint64_t)b.pitch * h) {
        fprintf(stderr, "funeos: drm dumb buffer pitch %u size %llu is not a %dx%d XRGB8888 buffer\n", b.pitch,
                (unsigned long long)b.size, w, h);
        return false;
    }
    if (scanout) {
        drm_mode_fb_cmd2 f{};
        f.width = (uint32_t)w;
        f.height = (uint32_t)h;
        f.pixel_format = DRM_FORMAT_XRGB8888;
        f.handles[0] = b.handle;
        f.pitches[0] = b.pitch;
        if (drm_io(DRM_IOCTL_MODE_ADDFB2, &f)) {
            perror("funeos: drm addfb");
            return false;
        }
        b.fb = f.fb_id;
    }
    if (prime) {
        drm_prime_handle ph{};
        ph.handle = b.handle;
        ph.flags = DRM_CLOEXEC | DRM_RDWR;
        ph.fd = -1;
        if (drm_io(DRM_IOCTL_PRIME_HANDLE_TO_FD, &ph) || ph.fd < 0) {
            perror("funeos: drm prime");
            return false;
        }
        b.fd = ph.fd;
    }
    drm_mode_map_dumb m{};
    m.handle = b.handle;
    if (drm_io(DRM_IOCTL_MODE_MAP_DUMB, &m)) {
        perror("funeos: drm map");
        return false;
    }
    b.px = (uint32_t*)dmap_(dfd_, b.size, m.offset);
    if (!b.px) {
        perror("funeos: drm mmap");
        return false;
    }
    return true;
}

void DrmPresenter::drm_free(Buf& b)
{
    if (b.px && own_drm_)
        munmap(b.px, b.size);
    b.px = nullptr;
    if (b.fd >= 0)
        ::close(b.fd);
    b.fd = -1;
    if (b.fb) {
        uint32_t id = b.fb;
        drm_io(DRM_IOCTL_MODE_RMFB, &id);
        b.fb = 0;
    }
    if (b.handle) {
        drm_mode_destroy_dumb d{};
        d.handle = b.handle;
        drm_io(DRM_IOCTL_MODE_DESTROY_DUMB, &d);
        b.handle = 0;
    }
}

bool DrmPresenter::drm_start()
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
                e = pthread_create(&dtid_, &a, drm_entry, this);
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

void* DrmPresenter::drm_entry(void* self)
{
    ((DrmPresenter*)self)->drm_run();
    return nullptr;
}

void DrmPresenter::drm_run()
{
    sigset_t all;
    sigfillset(&all);
    crash::fault_mask(&all);
    pthread_sigmask(SIG_BLOCK, &all, nullptr);
    crash::ThreadStack ts;
    alignas(8) char b[1024];
    std::vector<pollfd> f;
    GlClient* gl = nullptr;
    const char* why = nullptr;
    for (;;) {
        f.assign({{dfd_, POLLIN, 0}, {qfd_, POLLIN, 0}, {gfd_, POLLIN, 0}});
        int timeout = -1;
        gl = glp_.load(std::memory_order_acquire);
        if (gl && gpu_park_.load(std::memory_order_acquire))
            gl = nullptr;
        if (gl) {
            gl->poll_fds(f);
            int64_t d = gl->next_deadline();
            {
                std::lock_guard<std::mutex> lk(mu_);
                if (pending_ && !lost_ && (pend_buf_ >= 2 || waiting_))
                    d = std::min(d, flip_ns_ + kFlipBoundNs);
                for (int i = 0; i < ntgt(); i++)
                    if (gst_[i] == GState::Ready)
                        d = std::min(d, mono_ns() + period_ns_);
            }
            if (d != INT64_MAX)
                timeout = (int)std::clamp<int64_t>((d - mono_ns() + 999999) / 1000000, 0, 1000);
        }
        if (poll(f.data(), f.size(), timeout) < 0) {
            if (errno == EINTR)
                continue;
            why = strerror(errno);
            break;
        }
        if (f[1].revents)
            break;
        if (f[2].revents) {
            uint64_t x;
            ssize_t n = read(gfd_, &x, sizeof x);
            (void)n;
        }
        if (f[0].revents & (POLLERR | POLLHUP | POLLNVAL)) {
            why = "event fd closed";
            break;
        }
        if (f[0].revents & POLLIN) {
#ifndef FD_ALSA
            if (void (*hold)(bool) = event_hold.load())
                hold(false);
#endif
            bool wake = false;
            {
                std::lock_guard<std::mutex> lk(mu_);
                ssize_t n = read(dfd_, b, sizeof b);
                if (n == 0 || (n < 0 && errno != EINTR && errno != EAGAIN)) {
                    why = n ? strerror(errno) : "event fd at end";
                    break;
                }
#ifndef FD_ALSA
                if (void (*hold)(bool) = event_hold.load())
                    hold(true);
#endif
                for (size_t at = 0; n > 0 && at + sizeof(drm_event) <= (size_t)n;) {
                    drm_event h;
                    memcpy(&h, b + at, sizeof h);
                    if (h.length < sizeof h || at + h.length > (size_t)n)
                        break;
                    if (h.type == DRM_EVENT_FLIP_COMPLETE && h.length >= sizeof(drm_event_vblank)) {
                        drm_event_vblank v;
                        memcpy(&v, b + at, sizeof v);
                        wake = drm_done(v) || wake;
                    }
                    at += h.length;
                }
            }
            if (wake) {
                uint64_t one = 1;
                ssize_t w = write(efd_, &one, sizeof one);
                (void)w;
            }
        }
        if (gl)
            gpu_tick();
    }
    if (why) {
        std::lock_guard<std::mutex> lk(mu_);
        drm_lost(why);
    }
    if (!gl)
        return;
    gl->stop();
    std::lock_guard<std::mutex> lk(mu_);
    gpu_keep_ = gpu_keep_ || gpu_kept(*gl);
    gpu_retire();
}

void DrmPresenter::drm_lost(const char* why)
{
    if (lost_)
        return;
    fprintf(stderr, "funeos: drm presenter lost: %s\n", why);
    present_fail(why);
    lost_ = true;
    cv_.notify_all();
    waiting_ = false;
    uint64_t one = 1;
    ssize_t n = write(efd_, &one, sizeof one);
    (void)n;
}

bool DrmPresenter::drm_done(const drm_event_vblank& v)
{
    int64_t t = (int64_t)v.tv_sec * 1000000000 + (int64_t)v.tv_usec * 1000;
    bool wake = false;
    vbl_ns_ = t;
    if constexpr (kFlipFallback) {
        stuck_ = false;
        show_.events++;
    }
    if (pending_ && v.user_data == pend_seq_) {
        if constexpr (kFlipFallback) {
            if (show_.first == FirstPath::None)
                show_.first = FirstPath::Flip;
            show_.shown++;
        }
        pending_ = false;
        for (int i = 0; i < ntgt(); i++)
            if (gst_[i] == GState::Shown)
                gst_[i] = GState::Free;
        front_ = pend_buf_;
        front_seq_ = pend_seq_;
        if (front_ >= 2)
            gst_[front_ - 2] = GState::Shown;
        else
            cpu_last_ = front_;
        if (done_.size() >= kDoneCap)
            done_.erase(done_.begin());
        PanDone d{pend_seq_, conv_ns_, t - flip_ns_, t};
        d.gpu_ns = pend_buf_ >= 2 ? flip_gpu_ns_ : -1;
        d.ready_ns = pend_buf_ >= 2 ? flip_ready_ns_ : -1;
        d.post_ns = pend_buf_ >= 2 ? flip_post_ns_ : -1;
        done_.push_back(d);
        cv_.notify_all();
    } else {
        stale_++;
        if constexpr (kFlipFallback)
            if (show_.crtc)
                show_.late++;
    }
    if (!pending_ && retry_ && !dark_)
        drm_flip(retry_buf_);
    if (waiting_ && claimable()) {
        waiting_ = false;
        wake = true;
    }
    return wake;
}

int DrmPresenter::drm_page(int b, uint32_t seq)
{
    if (lost_)
        return EIO;
    if constexpr (kFlipFallback) {
        if (show_.crtc)
            return drm_crtc(b, seq);
        if (stuck_ && !show_.shown)
            return drm_switch(stuck_buf_, b, seq, "no event");
    }
    drm_mode_crtc_page_flip f{};
    f.crtc_id = crtc_;
    f.fb_id = drm_buf(b).fb;
    f.flags = DRM_MODE_PAGE_FLIP_EVENT;
    f.user_data = seq;
    int64_t t = mono_ns();
    if (dio_(dfd_, DRM_IOCTL_MODE_PAGE_FLIP, &f) == 0) {
        pending_ = true;
        pend_buf_ = b;
        pend_seq_ = seq;
        flip_ns_ = t;
        last_err_ = 0;
        pans_++;
        if constexpr (kFlipFallback)
            stuck_ = false;
        return 0;
    }
    int e = errno;
    if constexpr (kFlipFallback) {
        if (e != EBUSY) {
            failed_++;
            last_err_ = e;
            return drm_switch(b, b, seq, strerror(e));
        }
        if (stuck_) {
            busy_++;
            last_err_ = e;
            present_fail("flip stuck");
            return e;
        }
    }
    if (e == EBUSY)
        busy_++;
    else {
        failed_++;
        if (e != last_err_)
            fprintf(stderr, "funeos: drm flip: %s\n", strerror(e));
    }
    last_err_ = e;
    return e;
}

int DrmPresenter::drm_crtc(int b, uint32_t seq)
{
    drm_mode_crtc c{};
    c.set_connectors_ptr = ptr(&conn_);
    c.count_connectors = 1;
    c.crtc_id = crtc_;
    c.fb_id = drm_buf(b).fb;
    c.mode_valid = 1;
    c.mode = mode_;
    int64_t t0 = mono_ns();
    int r = drm_io(DRM_IOCTL_MODE_SETCRTC, &c);
    int e = errno;
    int64_t t1 = mono_ns();
    if (r) {
        failed_++;
        fprintf(stderr, "funeos: drm setcrtc: %s\n", strerror(e));
        present_fail("setcrtc failed");
        return e ? e : EIO;
    }
    if (t1 - t0 > kCrtcSlowNs) {
        fprintf(stderr, "funeos: drm setcrtc took %lld ms\n", (long long)((t1 - t0) / 1000000));
        present_fail("setcrtc slow");
    }
    front_ = b;
    front_seq_ = seq;
    cpu_last_ = b;
    show_.crtcs++;
    show_.shown++;
    if (show_.first == FirstPath::None)
        show_.first = FirstPath::Crtc;
    if (done_.size() >= kDoneCap)
        done_.erase(done_.begin());
    done_.push_back(PanDone{seq, conv_ns_, t1 - t0, t1});
    cv_.notify_all();
    return 0;
}

int DrmPresenter::drm_switch(int s, int b, uint32_t seq, const char* why)
{
    show_.crtc = true;
    stuck_ = false;
    pending_ = false;
    fprintf(stderr, "funeos: drm flip %s, frames by setcrtc\n", why);
    int r = drm_crtc(s, s == b ? seq : pend_seq_);
    if (r || s == b)
        return r;
    return drm_crtc(b, seq);
}

void DrmPresenter::present_fail(const char* why)
{
    if (!show_.err.empty())
        return;
    show_.err = why;
    show_.err_after = show_.shown;
}

ShowState DrmPresenter::show_state() const
{
    std::lock_guard<std::mutex> lk(mu_);
    ShowState s = show_;
    s.conn = conn_;
    s.crtc_id = crtc_;
    return s;
}

void DrmPresenter::drm_flip(int b)
{
    retry_buf_ = b;
    retry_ = drm_page(b, cpu_seq_) != 0;
}

bool DrmPresenter::drm_expire()
{
    if (!pending_ || lost_ || mono_ns() - flip_ns_ < kFlipBoundNs)
        return false;
    if constexpr (!kFlipFallback) {
        pollfd q{dfd_, POLLIN, 0};
        int r = poll(&q, 1, 0);
        if (r < 0 && errno == EINTR)
            return false;
        if (r < 0) {
            drm_lost(strerror(errno));
        } else if (r == 0 || !(q.revents & POLLIN)) {
            char why[48];
            snprintf(why, sizeof why, "no flip event in %lld ms", (long long)(kFlipBoundNs / 1000000));
            drm_lost(why);
        }
        return false;
    }
    missed_++;
    pending_ = false;
    if constexpr (kFlipFallback) {
        stuck_ = true;
        stuck_buf_ = pend_buf_;
    }
    for (int i = 0; i < ntgt(); i++)
        if (gst_[i] == GState::Shown)
            gst_[i] = GState::Free;
    front_ = pend_buf_;
    front_seq_ = pend_seq_;
    if (front_ >= 2)
        gst_[front_ - 2] = GState::Shown;
    else
        cpu_last_ = front_;
    return true;
}

void DrmPresenter::drm_settle(std::unique_lock<std::mutex>& lk)
{
    while (pending_ && dthread_ && !drm_expire() && !lost_) {
        int64_t left = flip_ns_ + kFlipBoundNs - mono_ns();
        cv_.wait_for(lk, std::chrono::nanoseconds(left > 0 ? left : period_ns_));
    }
}

void DrmPresenter::drm_scope(std::unique_lock<std::mutex>& lk)
{
    if (held_)
        return;
    if (pending_) {
        int64_t t0 = mono_ns();
        drm_settle(lk);
        waits_++;
        wait_ns_ += mono_ns() - t0;
    }
    cpu_seq_ = ++seq_;
    for (int i = 0; i < ntgt(); i++)
        tfull_[i] = true;
    scope_buf_ = front_ < 2 ? 1 - front_ : 1 - cpu_last_;
    held_ = scope_;
    conv_ns_ = 0;
    rows_ = {};
}

DrmPresenter::S DrmPresenter::rows_out()
{
    std::unique_lock<std::mutex> lk(mu_);
    if (!on_ || !scope_ || gscope_ || dark_ || lost_ || (!held_ && pending_))
        return {};
    drm_scope(lk);
    retry_ = false;
    const Buf& b = buf_[scope_buf_];
    return b.px ? S{b.px, (int)(b.pitch / 4)} : S{};
}

void DrmPresenter::rows_wrote(Rect r)
{
    std::lock_guard<std::mutex> lk(mu_);
    rows_ = r;
}

void DrmPresenter::drm_frame(Rect p, bool rows)
{
    std::unique_lock<std::mutex> lk(mu_);
    if (gscope_) {
        p = p.intersect(kScreen);
        owed_[0] = owed_[0].unite(p);
        owed_[1] = owed_[1].unite(p);
        gpu_mixed("a present after a gpu frame");
        return;
    }
    gafter_ = false;
    drm_scope(lk);
    int b = scope_buf_;
    p = p.intersect(kScreen);
    owed_[0] = owed_[0].unite(p);
    owed_[1] = owed_[1].unite(p);
    Rect r = owed_[b];
    owed_[b] = {};
    if (rows && !rows_.empty() && rows_.x0 <= r.x0 && rows_.y0 <= r.y0 && rows_.x1 >= r.x1 && rows_.y1 >= r.y1)
        r = {};
    rows_ = {};
    retry_ = false;
    lk.unlock();
    int64_t t0 = mono_ns();
    size_t line = buf_[b].pitch / 4;
    S src = mem_.screen();
    for (int y = r.y0; y < r.y1; y++)
        stream_px(buf_[b].px + (size_t)y * line + r.x0, src.row(y) + r.x0, r.x1 - r.x0);
    int64_t t1 = mono_ns();
    lk.lock();
    convert_ns_ += t1 - t0;
    conv_ns_ += t1 - t0;
    if (!held_)
        drm_post(b);
}

void DrmPresenter::drm_post(int b)
{
    if (dark_) {
        retry_ = true;
        retry_buf_ = b;
        return;
    }
    drm_flip(b);
}

void DrmPresenter::drm_dpms(uint64_t v)
{
    drm_mode_obj_set_property s{};
    s.value = v;
    s.prop_id = dpms_prop_;
    s.obj_id = conn_;
    s.obj_type = DRM_MODE_OBJECT_CONNECTOR;
    if (drm_io(DRM_IOCTL_MODE_OBJ_SETPROPERTY, &s))
        perror("funeos: drm dpms");
}

void DrmPresenter::touch_fb(bool off)
{
    if constexpr (!*board::kTouchBlankFb)
        return;
    if (touch_mark_.empty() || (!off && !touch_off_))
        return;
    if (off) {
        int m = ::open(touch_mark_.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
        if (m < 0) {
            if (errno != EEXIST)
                fprintf(stderr, "funeos: %s: %s\n", touch_mark_.c_str(), strerror(errno));
            return;
        }
        ::close(m);
    }
    std::string dev = std::string("/dev/") + board::kTouchBlankFb;
    int fd = ::open(dev.c_str(), O_RDWR | O_CLOEXEC);
    int e = fd < 0 ? errno : fb_blank(fd, off ? FB_BLANK_POWERDOWN : FB_BLANK_UNBLANK);
    if (fd >= 0)
        ::close(fd);
    if (e) {
        fprintf(stderr, "funeos: %s blank: %s\n", dev.c_str(), strerror(e));
        if (off)
            unlink(touch_mark_.c_str());
        return;
    }
    touch_off_ = off;
    if (!off)
        unlink(touch_mark_.c_str());
}

void DrmPresenter::drm_close()
{
    if (on_)
        touch_fb(true);
    for (Buf& b : buf_)
        drm_free(b);
    if (!gpu_keep_) {
        for (Buf& b : gbuf_)
            drm_free(b);
        for (Buf& b : pool_)
            drm_free(b);
    }
    if (gfd_ >= 0)
        ::close(gfd_);
    gfd_ = -1;
    if (master_)
        drm_io(DRM_IOCTL_DROP_MASTER, nullptr);
    master_ = false;
    if (efd_ >= 0)
        ::close(efd_);
    efd_ = -1;
    if (qfd_ >= 0)
        ::close(qfd_);
    qfd_ = -1;
    if (own_drm_ && dfd_ >= 0)
        ::close(dfd_);
    dfd_ = -1;
    on_ = false;
}

std::string DrmPresenter::describe() const
{
    PresentMode mode = mem_.mode();
    const char* m = mode == PresentMode::Direct ? "direct" : mode == PresentMode::Copy ? "copy" : "warp";
    std::string out = std::string(m) + (kick_ ? "+kick" : "") + (on_ ? " drm" : " (memory)");
    if (gl_) {
        GpuStats g = gpu_stats();
        char b[192];
        snprintf(b, sizeof b, ", gpu %s frames %u flips %u drops %u skips %u late %u hung %u exits %u fences %d",
                 g.up ? "up" : g.gone ? "gone" : "starting", g.frames, g.flips, g.drops, g.skips, g.late, g.hung,
                 g.exits, g.fences);
        out += b;
    } else if (!gpu_off_.empty()) {
        out += ", gpu off: " + gpu_off_;
    }
    return out;
}

DrmPresenter::S DrmPresenter::screen() const
{
#ifndef FD_ALSA
    if (shot_screen) {
        S s{};
        uint32_t seq = 0;
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (front_ < 2 || !gbuf_[front_ - 2].px)
                return mem_.screen();
            s = S{gbuf_[front_ - 2].px, (int)(gbuf_[front_ - 2].pitch / 4)};
            seq = front_seq_;
        }
        shot_screen(*this, seq, s.px, s.stride);
        return s;
    }
#endif
    std::lock_guard<std::mutex> lk(mu_);
    if (front_ >= 2 && gbuf_[front_ - 2].px)
        return S{gbuf_[front_ - 2].px, (int)(gbuf_[front_ - 2].pitch / 4)};
    return mem_.screen();
}

DrmPresenter::S DrmPresenter::shown(uint32_t* seq) const
{
    std::lock_guard<std::mutex> lk(mu_);
    const Buf& b = front_ < 2 ? buf_[front_] : gbuf_[front_ - 2];
    *seq = front_seq_;
    return b.px ? S{b.px, (int)(b.pitch / 4)} : S{};
}

void DrmPresenter::gpu_open(const GlConfig& c, const std::vector<GpuSlotSize>& classes, bool nogpu, bool depth2)
{
    if (!on_ || gl_)
        return;
    if (nogpu) {
        gpu_off_ = "dev/nogpu";
        log_info("funeos: gl off: dev/nogpu\n");
        return;
    }
    bool ok = true;
    int ng = depth2 ? 3 : 2;
    for (int i = 0; i < ng; i++)
        ok = ok && drm_buffer(gbuf_[i], kPortraitW, kPortraitH, true, true);
    size_t total = 0;
    for (const GpuSlotSize& k : classes)
        total += (size_t)std::max(0, k.bufs);
    pool_.assign(total, Buf{});
    pool_cls_.assign(total, 0);
    size_t at = 0;
    for (size_t i = 0; ok && i < classes.size(); i++)
        for (int j = 0; ok && j < classes[i].bufs; j++, at++) {
            Buf& b = pool_[at];
            pool_cls_[at] = (int)i;
            int w = (classes[i].w + 15) & ~15;
            ok = ok && classes[i].w > 0 && classes[i].h > 0 && drm_buffer(b, w, gpu_alloc_h(classes[i]), false, true);
            if (ok && b.pitch % 64) {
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
        Buf& b = gbuf_[i];
        b.id = id++;
        for (int y = 0; ok && y < kPortraitH; y++)
            fill_px(b.px + (size_t)y * (b.pitch / 4), 0, kPortraitW);
    }
    uint64_t pool = 0;
    for (int i = 0; i < ng; i++)
        pool += gbuf_[i].size;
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
        if (!ok)
            fprintf(stderr, "funeos: gl off: no gpu buffers\n");
        for (Buf& b : gbuf_)
            drm_free(b);
        for (Buf& b : pool_)
            drm_free(b);
        pool_.clear();
        pool_cls_.clear();
        return;
    }
    mail_.reserve(kGlInFlight);
    mail_out_.reserve(kGlInFlight);
    dropped_.reserve(kGlInFlight * kGlMaxDraws * kGlSrcs);
    {
        std::lock_guard<std::mutex> lk(mu_);
        ngb_ = ng;
    }
    gl_ = std::move(g);
    glp_.store(gl_.get(), std::memory_order_release);
    uint64_t one = 1;
    ssize_t n = write(gfd_, &one, sizeof one);
    (void)n;
}

std::vector<SlotBuf> DrmPresenter::gpu_pool(std::vector<int>* cls) const
{
    std::vector<SlotBuf> out;
    if (cls)
        cls->clear();
    if (!gl_)
        return out;
    for (size_t i = 0; i < pool_.size(); i++) {
        const Buf& b = pool_[i];
        out.push_back({b.id, b.px, (int)(b.pitch / 4), b.w, b.logical_h ? b.logical_h : b.h});
        if (cls)
            cls->push_back(pool_cls_[i]);
    }
    return out;
}

void DrmPresenter::gpu_attach(SlotTable* t)
{
    std::lock_guard<std::mutex> lk(mu_);
    table_ = t;
}

void DrmPresenter::gpu_detach()
{
    std::lock_guard<std::mutex> lk(mu_);
    table_ = nullptr;
}

bool DrmPresenter::gpu_kept(const GlClient& g) const
{
    return (g.fault() != GlFault::None && g.fault() != GlFault::Refused) || (g.pid() > 0 && !g.reaped());
}

int DrmPresenter::gpu_queued() const
{
    int n = 0;
    for (int i = 0; i < ntgt(); i++)
        n += gst_[i] == GState::Gpu || gst_[i] == GState::Ready || gst_[i] == GState::Flipping;
    return n;
}

bool DrmPresenter::claimable() const
{
    if (depth_ < 2 || ntgt() < 3)
        return !pending_ && !gpu_busy();
    bool free = false;
    for (int i = 0; i < ntgt(); i++)
        free = free || gst_[i] == GState::Free;
    return free && gpu_queued() + (pending_ && pend_buf_ < 2) < 2;
}

void DrmPresenter::gpu_depth(int d)
{
    std::lock_guard<std::mutex> lk(mu_);
    depth_ = d >= 2 && ntgt() >= 3 ? 2 : 1;
}

int64_t DrmPresenter::gpu_due(int64_t now) const
{
    std::lock_guard<std::mutex> lk(mu_);
    if (vbl_ns_ <= 0 || period_ns_ <= 0)
        return now;
    int64_t next = vbl_ns_ + std::max<int64_t>(1, (now - vbl_ns_ + period_ns_ - 1) / period_ns_) * period_ns_;
    return next + (int64_t)(gpu_queued() + (pending_ && pend_buf_ < 2)) * period_ns_;
}

bool DrmPresenter::gpu_busy() const
{
    for (int i = 0; i < ntgt(); i++)
        if (gst_[i] == GState::Gpu || gst_[i] == GState::Ready)
            return true;
    return false;
}

void DrmPresenter::gpu_tick()
{
    GlClient& g = *gl_;
    g.service();
    std::vector<std::pair<uint32_t, GlFrameCmd>>& mail = mail_out_;
    mail.clear();
    bool imports = false;
    {
        std::lock_guard<std::mutex> lk(mu_);
        mail.swap(mail_);
        flat_out_ = flat_;
        imports = g.state() == GlState::Up && !gpu_imported_;
        gpu_imported_ = gpu_imported_ || imports;
    }
    bool sent = true;
    if (imports) {
        for (int i = 0; i < ntgt(); i++)
            sent = sent && g.import(gbuf_[i].id, gbuf_[i].fd, (uint32_t)gbuf_[i].w, (uint32_t)gbuf_[i].h,
                                    gbuf_[i].pitch, DRM_FORMAT_XRGB8888, glproto::Role::Target);
        for (const Buf& b : pool_)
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
        if (bad || g.state() != GlState::Up || !g.frame(mail[i].first, c)) {
            lost.push_back(i);
            if (flat)
                flat_bad_.push_back(c.target);
        }
    }
    bool wake = false;
    {
        std::lock_guard<std::mutex> lk(mu_);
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
            for (const Buf& b : pool_)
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
            auto at = std::find(flat_.begin(), flat_.end(), seq);
            if (at != flat_.end()) {
                flat_.erase(at);
                screen = true;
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
        for (int i = 0; i < ntgt(); i++)
            if (gst_[i] == GState::Gpu && g.complete(gseq_[i])) {
                g.release(gseq_[i]);
                gst_[i] = dark_ ? GState::Free : GState::Ready;
                gstats_.drops += dark_;
                gready_[i] = mono_ns();
                tlast_[i] = gidx_[i];
                tfull_[i] = false;
            }
        gpu_done_store();
        if (g.state() == GlState::Gone && !gpu_gone_)
            gpu_lost(g);
        drm_expire();
        if (!gpu_gone_)
            gpu_flip();
        gstats_.late = (uint32_t)g.stats().late;
        gstats_.fences = g.stats().fences;
        gstats_.hung = (uint32_t)g.stats().hung;
        gstats_.exits = (uint32_t)g.stats().exits;
        if (waiting_ && claimable()) {
            waiting_ = false;
            wake = true;
        }
        cv_.notify_all();
        if (gpu_retry_wait_ && !gpu_park_.load(std::memory_order_relaxed)) {
            if (g.hung()) {
                gpu_retry_wait_ = false;
                fprintf(stderr, "funeos: gl no retry, the helper was not reaped\n");
            } else if (g.reaped() || g.pid() <= 0) {
                gpu_retry_wait_ = false;
                gpu_retry_at_ = mono_ns() + g.config().retry_ns[gstats_.retries];
                gpu_park_.store(true, std::memory_order_release);
                wake = true;
            }
        }
    }
    if (wake) {
        uint64_t one = 1;
        ssize_t n = write(efd_, &one, sizeof one);
        (void)n;
    }
}

void DrmPresenter::gpu_flip()
{
    if (pending_ || dark_ || held_)
        return;
    int best = -1;
    bool ahead = depth_ >= 2;
    for (int i = 0; i < ntgt(); i++)
        if (gst_[i] == GState::Ready && (best < 0 || ((int32_t)(gseq_[i] - gseq_[best]) > 0) != ahead))
            best = i;
    if (best < 0)
        return;
    for (int i = 0; i < ntgt(); i++)
        if (gst_[i] == GState::Ready && (int32_t)(gseq_[i] - cpu_seq_) < 0) {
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
    int64_t conv = conv_ns_;
    conv_ns_ = 0;
    int e = drm_page(2 + best, gseq_[best]);
    if (e)
        conv_ns_ = conv;
    if (e == EBUSY)
        return;
    if (e) {
        gst_[best] = GState::Free;
        gstats_.drops++;
        return;
    }
    gst_[best] = GState::Flipping;
    flip_gpu_ns_ = gready_[best] - gpost_[best];
    flip_ready_ns_ = flip_ns_ - gready_[best];
    flip_post_ns_ = gpost_[best];
    retry_ = false;
    owed_[0] = owed_[1] = kScreen;
    cpu_full_ = true;
    gstats_.flips++;
}

void DrmPresenter::gpu_bump()
{
    lost_gen_.fetch_add(1, std::memory_order_release);
    uint64_t one = 1;
    ssize_t n = write(efd_, &one, sizeof one);
    (void)n;
}

void DrmPresenter::gpu_done_store()
{
    uint32_t done = seq_;
    for (int i = 0; i < ntgt(); i++)
        if (gst_[i] == GState::Gpu && (int32_t)(gseq_[i] - 1 - done) < 0)
            done = gseq_[i] - 1;
    for (uint32_t f : flat_)
        if ((int32_t)(f - 1 - done) < 0)
            done = f - 1;
    gdone_.store(done, std::memory_order_release);
}

void DrmPresenter::gpu_lost(const GlClient& g)
{
    gpu_keep_ = gpu_keep_ || gpu_kept(g);
    gpu_retire();
    gpu_bump();
    if (g.fault() != GlFault::Init)
        return;
    if (g.terminal())
        fprintf(stderr, "funeos: gl helper proto mismatch, CPU for the session\n");
    else if (gstats_.retries < g.config().retry_ns.size())
        gpu_retry_wait_ = true;
    else
        fprintf(stderr, "funeos: gl gave up after %u retries, CPU for the session\n", gstats_.retries);
}

void DrmPresenter::gpu_retry(int64_t now, bool idle)
{
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (!gl_ || gpu_retry_at_ < 0 || now < gpu_retry_at_)
            return;
        if (!gpu_prepped_ && !idle && now < gpu_retry_at_ + gl_->config().retry_wait_ns)
            return;
    }
    size_t of = gl_->config().retry_ns.size();
    if (!gpu_prepped_) {
        if (!gl_->retry_prep()) {
            std::lock_guard<std::mutex> lk(mu_);
            gpu_retry_at_ = -1;
            fprintf(stderr, "funeos: gl retry %u of %zu not possible: %s, CPU for the session\n", gstats_.retries + 1,
                    of, gl_->why().c_str());
            return;
        }
        std::lock_guard<std::mutex> lk(mu_);
        gpu_prepped_ = true;
    }
    if (!gl_->retry_ready())
        return;
    uint32_t n = 0;
    {
        std::lock_guard<std::mutex> lk(mu_);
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
        std::lock_guard<std::mutex> lk(mu_);
        gpu_gone_ = false;
        gpu_imported_ = false;
    }
    gpu_park_.store(false, std::memory_order_release);
    uint64_t one = 1;
    ssize_t w = write(gfd_, &one, sizeof one);
    (void)w;
}

int64_t DrmPresenter::gpu_retry_at(bool idle) const
{
    std::lock_guard<std::mutex> lk(mu_);
    if (gpu_retry_at_ < 0 || !gl_)
        return -1;
    if (gpu_prepped_)
        return mono_ns() + 2000000;
    return idle ? gpu_retry_at_ : gpu_retry_at_ + gl_->config().retry_wait_ns;
}

void DrmPresenter::gpu_retire()
{
    gpu_gone_ = true;
    gpu_up_ = false;
    mail_.clear();
    flat_.clear();
    for (int i = 0; i < ntgt(); i++)
        if (gst_[i] != GState::Shown && !(pending_ && pend_buf_ == 2 + i))
            gst_[i] = GState::Free;
    gpu_done_store();
    owed_[0] = owed_[1] = kScreen;
    cpu_full_ = true;
    for (int i = 0; i < ntgt(); i++)
        tfull_[i] = true;
    cv_.notify_all();
}

void SlotTable::open(const std::vector<int>& slot_bufs)
{
    slots_.assign(slot_bufs.size(), Slot{});
    for (size_t i = 0; i < slot_bufs.size(); i++)
        slots_[i].n = std::clamp(slot_bufs[i], 1, 2);
}

void SlotTable::assign(int slot, const SlotBuf* b, int n)
{
    if (slot < 1 || slot > (int)slots_.size() || n != slots_[slot - 1].n)
        return;
    Slot& sl = slots_[slot - 1];
    sl = Slot{};
    sl.n = n;
    for (int j = 0; j < n; j++) {
        static_cast<SlotBuf&>(sl.b[j]) = b[j];
        sl.b[j].dirty = true;
        sl.b[j].last = b[j].id < last_.size() ? last_[b[j].id] : 0;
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
    }
    int n = sl.n;
    sl = Slot{};
    sl.n = n;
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

bool SlotTable::write(int slot, uint32_t layer, uint32_t version, bool both, GpuWrite& w, bool band, uint32_t done,
                      const SlotDamage* d, bool cells)
{
    if (!bound(slot))
        return false;
    Slot& sl = slots_[slot - 1];
    auto sampled = [&](const Rec& b) {
        return (b.last && (int32_t)(b.last - done) > 0) || (b.packed && id_busy(b.id, done));
    };
    auto owed = [&](const Rec& b, bool& span, Rect* bs, int& nb, Rect& wait) {
        Rect all{0, 0, b.w, b.h}, r, base;
        uint32_t from = 0;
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
        if (b.version == version)
            return b.owed;
        if (!d || !d->span || !d->span(d->ctx, layer, b.version, version, r))
            return all;
        span = true;
        int got = d->bands ? d->bands(d->ctx, layer, b.version, version, bs, kGpuBands - 1) : -1;
        for (int i = 0; i < got; i++)
            if (Rect c = bs[i].intersect(all); !c.empty())
                bs[nb++] = c;
        if (got >= 0 && !b.owed.empty())
            bs[nb++] = b.owed;
        return r.intersect(all).unite(b.owed);
    };
    int k = -1;
    if (both) {
        if (sampled(sl.b[0]) || (sl.n > 1 && sampled(sl.b[1]))) {
            skips_++;
            return false;
        }
    } else {
        if (band && sl.band >= 0 && sl.b[sl.band].layer == layer && sl.b[sl.band].version == version &&
            !sl.b[sl.band].whole)
            k = sl.band;
        for (int j = 0; j < sl.n && k < 0; j++)
            if ((j != sl.cur || sl.n == 1) && (!sampled(sl.b[j]) || (cells && sl.n == 1)))
                k = j;
        if (k < 0) {
            skips_++;
            return false;
        }
    }
    w = GpuWrite{};
    w.n = both ? sl.n : 1;
    for (int j = 0; j < w.n; j++) {
        int m = both ? j : k;
        w.px[j] = sl.b[m].px;
        w.owed[j] = sl.wbase[m] = owed(sl.b[m], sl.wspan[m], w.band[j], w.bands[j], sl.wwait[m]);
    }
    w.stride = sl.b[0].stride;
    sl.writing = both ? 0 : k;
    sl.cur = sl.n == 1 ? -1 : sl.cur;
    sl.both = both;
    sl.wlayer = layer;
    sl.wversion = version;
    return true;
}

void SlotTable::wrote(int slot, Rect dirty, bool whole, int64_t bytes, const Rect* paid)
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
    bool kept = whole;
    for (int j = 0; j < sl.n && kept; j++)
        if ((sl.both || j == sl.writing) &&
            (!minus(sl.wbase[j], paid ? *paid : dirty).empty() || !minus(sl.wwait[j], dirty).empty()))
            kept = false;
    guard_ += whole && !kept;
    whole = kept;
    for (int j = 0; j < sl.n; j++) {
        Rec& b = sl.b[j];
        if (sl.both || j == sl.writing) {
            bool same = b.layer == sl.wlayer && b.version == sl.wversion;
            Rect left = minus(sl.wbase[j], paid ? *paid : dirty), wait = minus(sl.wwait[j], dirty);
            if (whole)
                b.rows = b.h;
            else if (!same && sl.wspan[j])
                b.rows = left.empty() ? b.h : left.y0;
            else if (!same)
                b.rows = dirty.y0 <= 0 ? dirty.y1 : 0;
            else if (dirty.y0 <= b.rows)
                b.rows = std::max(b.rows, dirty.y1);
            if (!wait.empty())
                b.rows = std::min(b.rows, wait.y0);
            b.owed = left;
            b.wait = wait;
            b.layer = sl.wlayer;
            b.version = sl.wversion;
            b.whole = whole;
            b.dirty = true;
        } else if (b.layer == sl.wlayer && b.version == sl.wversion) {
            b.owed = b.owed.unite(dirty);
        }
    }
    sl.band = whole || sl.both ? -1 : sl.writing;
    if (whole)
        sl.cur = sl.both ? (sl.cur < 0 ? 0 : sl.cur) : sl.writing;
    else if (sl.both)
        sl.cur = -1;
    sl.writing = -1;
    sl.both = false;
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
    if (!layer || slot < 1 || slot > (int)slots_.size() || slots_[slot - 1].cur < 0)
        return false;
    const Rec& b = slots_[slot - 1].b[slots_[slot - 1].cur];
    return b.whole && b.layer == layer && b.version == version;
}

int64_t SlotTable::owed_px(int slot, uint32_t layer, uint32_t version, int rows) const
{
    if (!bound(slot))
        return 0;
    const Slot& sl = slots_[slot - 1];
    int64_t px = 0;
    for (int j = 0; j < sl.n; j++) {
        const Rec& b = sl.b[j];
        Rect o = b.layer != layer || b.version != version ? Rect{0, 0, b.w, b.h} : b.owed;
        o = o.intersect({o.x0, 0, o.x1, rows});
        px += o.empty() ? 0 : (int64_t)(o.x1 - o.x0) * (o.y1 - o.y0);
    }
    return px;
}

uint32_t SlotTable::buf_id(int slot, int j) const
{
    if (!bound(slot) || j < 0 || j >= slots_[slot - 1].n)
        return 0;
    return slots_[slot - 1].b[j].id;
}

bool SlotTable::buf_sampled(int slot, int j, uint32_t done) const
{
    if (!bound(slot) || j < 0 || j >= slots_[slot - 1].n)
        return true;
    const Rec& b = slots_[slot - 1].b[j];
    return (b.last && (int32_t)(b.last - done) > 0) || (b.packed && id_busy(b.id, done));
}

void SlotTable::flat(int slot, int j, uint32_t seq)
{
    if (!bound(slot) || j < 0 || j >= slots_[slot - 1].n)
        return;
    Slot& sl = slots_[slot - 1];
    sl.cur = j;
    sl.band = -1;
    sl.b[j].whole = true;
    sl.b[j].last = seq;
}

void SlotTable::flat(int slot, int j, uint32_t seq, uint32_t layer, uint32_t version)
{
    if (!bound(slot) || j < 0 || j >= slots_[slot - 1].n)
        return;
    flat(slot, j, seq);
    Rec& b = slots_[slot - 1].b[j];
    b.layer = layer;
    b.version = version;
    b.rows = b.h;
    b.owed = b.wait = {};
}

void SlotTable::ring(int slot, int j, int w, int h)
{
    if (!bound(slot) || j < 0 || j >= slots_[slot - 1].n)
        return;
    Rec& b = slots_[slot - 1].b[j];
    w = std::min(w, b.w);
    h = std::min(h, b.h);
    if (!b.px || w <= 0 || h <= 0)
        return;
    std::fill(b.px, b.px + w, 0u);
    std::fill(b.px + (size_t)(h - 1) * b.stride, b.px + (size_t)(h - 1) * b.stride + w, 0u);
    for (int y = 1; y < h - 1; y++)
        b.px[(size_t)y * b.stride] = b.px[(size_t)y * b.stride + w - 1] = 0u;
}

bool SlotTable::whole(int slot, uint32_t layer) const
{
    if (slot < 1 || slot > (int)slots_.size() || slots_[slot - 1].cur < 0)
        return false;
    const Rec& b = slots_[slot - 1].b[slots_[slot - 1].cur];
    return b.whole && b.layer == layer;
}

int SlotTable::rows(int slot, uint32_t layer, uint32_t version) const
{
    if (!layer || slot < 1 || slot > (int)slots_.size() || slots_[slot - 1].band < 0)
        return -1;
    const Rec& b = slots_[slot - 1].b[slots_[slot - 1].band];
    return b.layer == layer && b.version == version && !b.whole ? b.rows : -1;
}

bool SlotTable::resolve(GlFrameCmd& c)
{
    if (c.count > kGlMaxDraws)
        return false;
    for (uint32_t d = 0; d < c.count; d++)
        for (int k = 0; k < gl_srcs(c.draws[d].op); k++) {
            uint32_t src = c.draws[d].src[k];
            int sl = (int)(src & ~kGpuBandSrc);
            if (sl < 1 || sl > (int)slots_.size())
                return false;
            int j = src & kGpuBandSrc ? slots_[sl - 1].band : slots_[sl - 1].cur;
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
    for (uint32_t d = 0; d < c.count; d++) {
        c.draws[d].dirty = 0;
        for (int k = 0; k < gl_srcs(c.draws[d].op); k++) {
            used_[d][k]->last = seq;
            if (used_[d][k]->dirty)
                c.draws[d].dirty |= 1u << k;
        }
    }
    for (uint32_t d = 0; d < c.count; d++)
        for (int k = 0; k < gl_srcs(c.draws[d].op); k++)
            used_[d][k]->dirty = false;
}

void SlotTable::redirty(const uint32_t* ids, size_t n)
{
    for (size_t i = 0; i < n; i++)
        for (Slot& sl : slots_)
            for (int j = 0; j < sl.n; j++)
                if (sl.b[j].id == ids[i])
                    sl.b[j].dirty = true;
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

GpuPost DrmPresenter::gpu_present(const GlFrameCmd& cmd, uint32_t& seq)
{
    seq = 0;
    std::lock_guard<std::mutex> lk(mu_);
    gwhy_ = GpuWhy::Table;
    if (!table_)
        return GpuPost::Gone;
    table_->redirty(dropped_.data(), dropped_.size());
    dropped_.clear();
    gwhy_ = GpuWhy::Down;
    if (!gpu_up_)
        return GpuPost::Gone;
    gwhy_ = GpuWhy::AfterPresent;
    if (held_) {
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
    seq = ++seq_;
    gpu_seq_ = seq;
    table_->commit(seq, c);
    gst_[i] = GState::Gpu;
    gseq_[i] = seq;
    gpu_done_store();
    gpost_[i] = mono_ns();
    gscope_ = scope_;
    gafter_ = true;
    mail_.push_back({seq, c});
#ifndef FD_ALSA
    if (keep_posted_) {
        if (!posted_)
            posted_ = std::make_unique<GlFrameCmd>();
        *posted_ = c;
        have_posted_ = true;
    }
#endif
    gstats_.frames++;
    uint64_t one = 1;
    ssize_t n = write(gfd_, &one, sizeof one);
    (void)n;
    return GpuPost::Posted;
}

GpuPost DrmPresenter::gpu_flatten(const GlFrameCmd& cmd, int slot, int buf, uint32_t& seq)
{
    seq = 0;
    std::lock_guard<std::mutex> lk(mu_);
    gwhy_ = !table_ ? GpuWhy::Table : GpuWhy::Down;
    if (!table_ || !gpu_up_)
        return GpuPost::Gone;
    gwhy_ = held_ ? GpuWhy::AfterPresent : GpuWhy::InScope;
    if (held_ || gscope_) {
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
    seq = ++seq_;
    flat_seq_ = seq;
    table_->commit(seq, c);
    flat_.push_back(seq);
    gpu_done_store();
    mail_.push_back({seq, c});
    gstats_.flats++;
    uint64_t one = 1;
    ssize_t n = write(gfd_, &one, sizeof one);
    (void)n;
    return GpuPost::Posted;
}

uint32_t DrmPresenter::gpu_posted_seq() const
{
    std::lock_guard<std::mutex> lk(mu_);
    return gpu_seq_;
}

uint32_t DrmPresenter::last_flat_seq() const
{
    std::lock_guard<std::mutex> lk(mu_);
    return flat_seq_;
}

GpuWhy DrmPresenter::gpu_why() const
{
    std::lock_guard<std::mutex> lk(mu_);
    return gwhy_;
}

GpuLand DrmPresenter::gpu_land(uint32_t seq) const
{
    std::lock_guard<std::mutex> lk(mu_);
    if (!seq || dark_)
        return GpuLand::Gone;
    if (front_seq_ == seq && front_ >= 2)
        return GpuLand::Shown;
    for (int i = 0; i < ntgt(); i++)
        if (gseq_[i] == seq && (gst_[i] == GState::Gpu || gst_[i] == GState::Ready || gst_[i] == GState::Flipping))
            return GpuLand::Wait;
    return GpuLand::Gone;
}

#ifndef FD_ALSA
bool DrmPresenter::gpu_posted(GlFrameCmd& out) const
{
    std::lock_guard<std::mutex> lk(mu_);
    if (!have_posted_)
        return false;
    out = *posted_;
    return true;
}
#endif

void DrmPresenter::gpu_mixed(const char* what)
{
    gstats_.mixed++;
    if (mixed_said_)
        return;
    mixed_said_ = true;
    fprintf(stderr, "funeos: gl frame scope mixed: %s, the first frame kept\n", what);
}

bool DrmPresenter::gpu_after() const
{
    std::lock_guard<std::mutex> lk(mu_);
    return gafter_;
}

bool DrmPresenter::gpu_off() const
{
    std::lock_guard<std::mutex> lk(mu_);
    if (!gl_)
        return !gpu_off_.empty();
    return gpu_gone_ && !gpu_up_ && !gpu_retry_wait_ && gpu_retry_at_ < 0;
}

GpuStats DrmPresenter::gpu_stats() const
{
    std::lock_guard<std::mutex> lk(mu_);
    GpuStats g = gstats_;
    g.up = gpu_up_;
    g.gone = gpu_gone_;
    for (int i = 0; i < ntgt(); i++)
        g.ready += gst_[i] == GState::Ready;
    return g;
}

bool DrmPresenter::ready()
{
    if (!on_)
        return true;
    std::lock_guard<std::mutex> lk(mu_);
    drm_expire();
    return !pending_ && !gpu_busy();
}

bool DrmPresenter::claim()
{
    if (!on_)
        return true;
    std::lock_guard<std::mutex> lk(mu_);
    drm_expire();
    if constexpr (kFlipFallback)
        if (stuck_ && !show_.shown && !show_.crtc && !pending_ && !dark_)
            drm_flip(front_);
    if (claimable())
        return true;
    waiting_ = true;
    return false;
}

int DrmPresenter::frame_wait(int64_t now_ms, int64_t drawn_ms)
{
    int64_t period = period_us();
    if (!claim())
        return (int)((period + 999) / 1000);
    return (int)std::clamp<int64_t>(drawn_ms + period / 1000 - now_ms, 0, period / 1000);
}

bool DrmPresenter::take_done(PanDone& d)
{
    std::lock_guard<std::mutex> lk(mu_);
    if (done_.empty())
        return false;
    d = done_.front();
    done_.erase(done_.begin());
    return true;
}

void DrmPresenter::present(Rect dirty)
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
        drm_frame(dirty, true);
}

void DrmPresenter::present_warp()
{
    note(PresentOp::Warp);
    mem_.present_warp();
    if (on_)
        drm_frame(kScreen, false);
}

void DrmPresenter::present_turn()
{
    note(PresentOp::Turn);
    mem_.present_warp();
    if (on_)
        drm_frame(kScreen, false);
}

void DrmPresenter::flip()
{
    note(PresentOp::Flip);
    mem_.flip();
    if (!scope_)
        return;
    scope_ = gscope_ = false;
    std::unique_lock<std::mutex> lk(mu_);
    rows_ = {};
    if (!held_)
        return;
    held_ = false;
    drm_post(scope_buf_);
}

void DrmPresenter::sleep(bool on)
{
    if (!on_)
        return;
    std::unique_lock<std::mutex> lk(mu_);
    if (on) {
        dark_ = true;
        for (int i = 0; i < ntgt(); i++)
            if (gst_[i] == GState::Ready) {
                gst_[i] = GState::Free;
                gstats_.drops++;
            }
        owed_[0] = owed_[1] = kScreen;
        cpu_full_ = true;
        lk.unlock();
        touch_fb(true);
        drm_dpms(DRM_MODE_DPMS_OFF);
        lk.lock();
        drm_settle(lk);
        return;
    }
    lk.unlock();
    drm_dpms(DRM_MODE_DPMS_ON);
    touch_fb(false);
    lk.lock();
    dark_ = false;
    if (retry_ && !pending_)
        drm_flip(retry_buf_);
    uint64_t one = 1;
    ssize_t n = write(gfd_, &one, sizeof one);
    (void)n;
}

void DrmPresenter::flush()
{
    if (!on_)
        return;
    std::unique_lock<std::mutex> lk(mu_);
    drm_settle(lk);
}

void DrmPresenter::stop()
{
    if (!dthread_)
        return;
    bool gone;
    {
        std::lock_guard<std::mutex> lk(mu_);
        gone = gpu_gone_;
    }
    if (!gone)
        flush();
    uint64_t one = 1;
    ssize_t n = write(qfd_, &one, sizeof one);
    (void)n;
    pthread_join(dtid_, nullptr);
    dthread_ = false;
    if (gl_)
        gl_->files();
}

void DrmPresenter::gpu_files()
{
    if (GlClient* g = glp_.load(std::memory_order_acquire))
        g->files();
}

}
