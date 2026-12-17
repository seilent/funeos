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
#include "fblayout.h"
#include "presentmode.h"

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

int card_io(int fd, DrmIoctl io, unsigned long req, void* arg)
{
    if (fd < 0 || !io)
        return -1;
    int r;
    do
        r = io(fd, req, arg);
    while (r == -1 && (errno == EINTR || errno == EAGAIN));
    return r;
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
    own_drm_ = own;
    dumb_.attach(fd, io, map, own);
#ifdef FD_GL
    gpu_alloc().attach(fd, io, map, own);
#endif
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

int DrmPresenter::drm_io(unsigned long req, void* arg) { return card_io(dfd_, dio_, req, arg); }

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
    for (GpuBuf& b : buf_)
        if (!dumb_.make(b, board::kOutputW, board::kOutputH, GpuUse::Screen))
            return false;
    for (int y = 0; y < kPortraitH; y++)
        fill_px(buf_[0].px + (size_t)y * (buf_[0].pitch / 4), 0, board::kOutputW);
    if constexpr (board::kDrmDisableFirst) {
        drm_mode_crtc off{};
        off.crtc_id = crtc_;
        if (drm_io(DRM_IOCTL_MODE_SETCRTC, &off)) {
            perror("funeos: drm crtc disable");
            return false;
        }
    }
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

bool DrmDumb::make(GpuBuf& b, int w, int h, GpuUse use)
{
    drm_mode_create_dumb c{};
    c.width = (uint32_t)w;
    c.height = (uint32_t)h;
    c.bpp = 32;
    if (card_io(fd_, io_, DRM_IOCTL_MODE_CREATE_DUMB, &c)) {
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
    if (use == GpuUse::Screen || use == GpuUse::Target) {
        drm_mode_fb_cmd2 f{};
        f.width = (uint32_t)w;
        f.height = (uint32_t)h;
        f.pixel_format = DRM_FORMAT_XRGB8888;
        f.handles[0] = b.handle;
        f.pitches[0] = b.pitch;
        if (card_io(fd_, io_, DRM_IOCTL_MODE_ADDFB2, &f)) {
            perror("funeos: drm addfb");
            return false;
        }
        b.fb = f.fb_id;
    }
    if (use != GpuUse::Screen) {
        drm_prime_handle ph{};
        ph.handle = b.handle;
        ph.flags = DRM_CLOEXEC | DRM_RDWR;
        ph.fd = -1;
        if (card_io(fd_, io_, DRM_IOCTL_PRIME_HANDLE_TO_FD, &ph) || ph.fd < 0) {
            perror("funeos: drm prime");
            return false;
        }
        b.fd = ph.fd;
    }
    drm_mode_map_dumb m{};
    m.handle = b.handle;
    if (card_io(fd_, io_, DRM_IOCTL_MODE_MAP_DUMB, &m)) {
        perror("funeos: drm map");
        return false;
    }
    b.px = (uint32_t*)map_(fd_, b.size, m.offset);
    if (!b.px) {
        perror("funeos: drm mmap");
        return false;
    }
    return true;
}

void DrmDumb::free(GpuBuf& b)
{
    if (b.px && own_)
        munmap(b.px, b.size);
    b.px = nullptr;
    if (b.fd >= 0)
        ::close(b.fd);
    b.fd = -1;
    if (b.fb) {
        uint32_t id = b.fb;
        card_io(fd_, io_, DRM_IOCTL_MODE_RMFB, &id);
        b.fb = 0;
    }
    if (b.handle) {
        drm_mode_destroy_dumb d{};
        d.handle = b.handle;
        card_io(fd_, io_, DRM_IOCTL_MODE_DESTROY_DUMB, &d);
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
#ifdef FD_GL
    bool gl = false;
#endif
    const char* why = nullptr;
    for (;;) {
        f.assign({{dfd_, POLLIN, 0}, {qfd_, POLLIN, 0}, {gfd_, POLLIN, 0}});
        int timeout = -1;
#ifdef FD_GL
        int64_t d = INT64_MAX;
        gl = gpu_poll(f, d);
        if (gl) {
            {
                std::lock_guard<std::mutex> lk(mu_);
                if (pending_ && !lost_ && (pend_buf_ >= 2 || waiting_))
                    d = std::min(d, flip_ns_ + kFlipBoundNs);
                d = gpu_deadline(d);
            }
            if (d != INT64_MAX)
                timeout = (int)std::clamp<int64_t>((d - mono_ns() + 999999) / 1000000, 0, 1000);
        }
#endif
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
#if defined(FD_GL) && !defined(FD_ALSA)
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
#if defined(FD_GL) && !defined(FD_ALSA)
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
#ifdef FD_GL
        if (gl)
            gpu_service();
#endif
    }
    if (why) {
        std::lock_guard<std::mutex> lk(mu_);
        drm_lost(why);
    }
#ifdef FD_GL
    if (gl)
        gpu_retire_lost();
#endif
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

void DrmPresenter::drm_refused(int64_t now)
{
    if (now - refused_ns_ < kFlipBoundNs)
        return;
    char why[96];
    snprintf(why, sizeof why, "no flip taken in %lld ms: %s", (long long)(kFlipBoundNs / 1000000), strerror(last_err_));
    drm_lost(why);
}

bool DrmPresenter::drm_done(const drm_event_vblank& v)
{
    int64_t t = (int64_t)v.tv_sec * 1000000000 + (int64_t)v.tv_usec * 1000;
    if constexpr (board::kFlipStampNow)
        t = mono_ns();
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
#ifdef FD_GL
        gpu_unshow();
#endif
        front_ = pend_buf_;
        front_seq_ = pend_seq_;
        if (front_ < 2)
            cpu_last_ = front_;
#ifdef FD_GL
        else
            gpu_show(front_ - 2);
#endif
        if (done_.size() >= kDoneCap)
            done_.erase(done_.begin());
        PanDone d{pend_seq_, conv_ns_, t - flip_ns_, t};
#ifdef FD_GL
        gpu_times(d, pend_buf_ >= 2);
#endif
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
        refused_ns_ = -1;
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
    if constexpr (!kFlipFallback) {
        if (refused_ns_ < 0)
            refused_ns_ = t;
        else
            drm_refused(t);
    }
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
    if constexpr (!kFlipFallback)
        if (refused_ns_ >= 0 && !lost_)
            drm_refused(mono_ns());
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
#ifdef FD_GL
    gpu_unshow();
#endif
    front_ = pend_buf_;
    front_seq_ = pend_seq_;
    if (front_ < 2)
        cpu_last_ = front_;
#ifdef FD_GL
    else
        gpu_show(front_ - 2);
#endif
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
    cpu_seq_ = screen_seq_ = ++seq_;
#ifdef FD_GL
    gpu_stale();
#endif
    scope_buf_ = front_ < 2 ? 1 - front_ : 1 - cpu_last_;
    held_ = scope_;
    conv_ns_ = 0;
    rows_ = {};
}

DrmPresenter::S DrmPresenter::rows_out()
{
    std::unique_lock<std::mutex> lk(mu_);
#ifdef FD_GL
    if (gpu_scoped())
        return {};
#endif
    if (!on_ || !scope_ || dark_ || lost_ || (!held_ && pending_))
        return {};
    drm_scope(lk);
    retry_ = false;
    const GpuBuf& b = buf_[scope_buf_];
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
#ifdef FD_GL
    if (gpu_cpu_frame(p))
        return;
#endif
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

#ifdef FD_GL
bool DrmPresenter::scan_copy(Rect p)
{
    std::unique_lock<std::mutex> lk(mu_);
    if (!on_ || dark_ || lost_ || held_ || pending_ || retry_ || front_ < 2 || !buf_[0].px || !buf_[1].px)
        return false;
    p = p.intersect(kScreen);
    lk.unlock();
    mem_.sync(p);
    S src = mem_.screen();
    for (const GpuBuf& b : buf_) {
        size_t line = b.pitch / 4;
        for (int y = p.y0; y < p.y1; y++)
            stream_px(b.px + (size_t)y * line + p.x0, src.row(y) + p.x0, p.x1 - p.x0);
    }
    lk.lock();
    auto in = [&](Rect r) { return p.x0 <= r.x0 && p.y0 <= r.y0 && p.x1 >= r.x1 && p.y1 >= r.y1; };
    for (Rect& o : owed_)
        if (in(o))
            o = {};
    cpu_full_ = cpu_full_ && !in(kScreen);
    return true;
}
#endif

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
    for (GpuBuf& b : buf_)
        dumb_.free(b);
#ifdef FD_GL
    gpu_close();
#endif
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
#ifdef FD_GL
    gpu_describe(out);
#endif
    return out;
}

DrmPresenter::S DrmPresenter::screen() const
{
#if defined(FD_GL) && !defined(FD_ALSA)
    if (shot_screen) {
        S s{};
        uint32_t seq = 0;
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (front_ < 2 || !tgt_[front_ - 2].px)
                return mem_.screen();
            s = S{tgt_[front_ - 2].px, (int)(tgt_[front_ - 2].pitch / 4)};
            seq = front_seq_;
        }
        shot_screen(*this, seq, s.px, s.stride);
        return s;
    }
#endif
    std::lock_guard<std::mutex> lk(mu_);
#ifdef FD_GL
    if (front_ >= 2 && tgt_[front_ - 2].px)
        return S{tgt_[front_ - 2].px, (int)(tgt_[front_ - 2].pitch / 4)};
#endif
    return mem_.screen();
}

DrmPresenter::S DrmPresenter::shown(uint32_t* seq) const
{
    std::lock_guard<std::mutex> lk(mu_);
#ifdef FD_GL
    const GpuBuf& b = front_ < 2 ? buf_[front_] : tgt_[front_ - 2];
#else
    const GpuBuf& b = buf_[front_];
#endif
    *seq = front_seq_;
    return b.px ? S{b.px, (int)(b.pitch / 4)} : S{};
}

bool DrmPresenter::claimable() const
{
#ifdef FD_GL
    if (!gpu_deep())
        return !pending_ && !gpu_busy();
    return gpu_claimable(pending_, pend_buf_);
#else
    return !pending_;
#endif
}

bool DrmPresenter::ready()
{
    if (!on_)
        return true;
    std::lock_guard<std::mutex> lk(mu_);
    drm_expire();
#ifdef FD_GL
    return !pending_ && !gpu_busy();
#else
    return !pending_;
#endif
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
    return frame_wait_ms(period_us(), claim(), now_ms, drawn_ms);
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
#ifdef FD_GL
    gpu_frame_begin();
#endif
    scope_ = false;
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
        refused_ns_ = -1;
#ifdef FD_GL
        gpu_sleep();
#endif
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
    bool gone = false;
#ifdef FD_GL
    gone = gpu_stop();
#endif
    if (!gone)
        flush();
    uint64_t one = 1;
    ssize_t n = write(qfd_, &one, sizeof one);
    (void)n;
    pthread_join(dtid_, nullptr);
    dthread_ = false;
#ifdef FD_GL
    gpu_joined();
#endif
}

}
