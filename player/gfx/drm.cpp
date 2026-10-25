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

namespace fd {

namespace {

int sys_ioctl(int fd, unsigned long req, void* arg) { return ioctl(fd, req, arg); }

bool covers(Rect r) { return r.x0 <= 0 && r.y0 <= 0 && r.x1 >= kPortraitW && r.y1 >= kPortraitH; }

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

void PresenterT<X888, Rows>::open(PresentMode mode)
{
    mode_ = mode;
    if (mode_ != PresentMode::Direct) {
        back_buf_.assign((size_t)kPortraitW * kPortraitH, 0);
        back_ = {back_buf_.data(), kPortraitW};
    }
    mem_fb_.assign((size_t)kPortraitW * kPortraitH, 0);
    fb_ = {mem_fb_.data(), kPortraitW};
}

void PresenterT<X888, Rows>::copy_rows(Rect p)
{
    p = p.intersect(kScreen);
    if (p.empty())
        return;
    for (int y = p.y0; y < p.y1; y++)
        copy_px(fb_.row(y) + p.x0, back_.row(y) + p.x0, p.x1 - p.x0);
}

void PresenterT<X888, Rows>::present(Rect dirty)
{
    presents_++;
    if (covers(dirty))
        fulls_++;
    if (mode_ != PresentMode::Direct)
        copy_rows(dirty);
}

void PresenterT<X888, Rows>::present_warp()
{
    presents_++;
    fulls_++;
    if (mode_ == PresentMode::Copy)
        copy_rows(kScreen);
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
    if (mode.hdisplay != kPortraitW || mode.vdisplay != kPortraitH) {
        fprintf(stderr, "funeos: drm mode %ux%u is not the %s layout\n", mode.hdisplay, mode.vdisplay,
                board::kName);
        return false;
    }
    period_ns_ = mode.clock ? (int64_t)mode.htotal * mode.vtotal * 1000000 / mode.clock : 16666667;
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
    for (Buf& b : buf_) {
        drm_mode_create_dumb c{};
        c.width = kPortraitW;
        c.height = kPortraitH;
        c.bpp = 32;
        if (drm_io(DRM_IOCTL_MODE_CREATE_DUMB, &c)) {
            perror("funeos: drm dumb buffer");
            return false;
        }
        b.handle = c.handle;
        b.pitch = c.pitch;
        b.size = c.size;
        if (b.pitch < (uint32_t)kPortraitW * 4 || b.pitch % 4 || b.size < (uint64_t)b.pitch * kPortraitH) {
            fprintf(stderr, "funeos: drm dumb buffer pitch %u size %llu is not a %dx%d XRGB8888 buffer\n", b.pitch,
                    (unsigned long long)b.size, kPortraitW, kPortraitH);
            return false;
        }
        drm_mode_fb_cmd2 f{};
        f.width = kPortraitW;
        f.height = kPortraitH;
        f.pixel_format = DRM_FORMAT_XRGB8888;
        f.handles[0] = b.handle;
        f.pitches[0] = b.pitch;
        if (drm_io(DRM_IOCTL_MODE_ADDFB2, &f)) {
            perror("funeos: drm addfb");
            return false;
        }
        b.fb = f.fb_id;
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
    }
    for (int y = 0; y < kPortraitH; y++)
        fill_px(buf_[0].px + (size_t)y * (buf_[0].pitch / 4), 0, kPortraitW);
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

bool DrmPresenter::drm_start()
{
    efd_ = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    qfd_ = eventfd(0, EFD_CLOEXEC);
    int e = efd_ < 0 || qfd_ < 0 ? errno : 0;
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
    pthread_sigmask(SIG_BLOCK, &all, nullptr);
    alignas(8) char b[1024];
    pollfd f[2] = {{dfd_, POLLIN, 0}, {qfd_, POLLIN, 0}};
    for (;;) {
        if (poll(f, 2, -1) < 0) {
            if (errno == EINTR)
                continue;
            drm_lost(strerror(errno));
            return;
        }
        if (f[1].revents)
            return;
        if (f[0].revents & (POLLERR | POLLHUP | POLLNVAL)) {
            drm_lost("event fd closed");
            return;
        }
        if (!(f[0].revents & POLLIN))
            continue;
        ssize_t n = read(dfd_, b, sizeof b);
        if (n < 0 && (errno == EINTR || errno == EAGAIN))
            continue;
        if (n <= 0) {
            drm_lost(n ? strerror(errno) : "event fd at end");
            return;
        }
        for (size_t at = 0; at + sizeof(drm_event) <= (size_t)n;) {
            drm_event h;
            memcpy(&h, b + at, sizeof h);
            if (h.length < sizeof h || at + h.length > (size_t)n)
                break;
            if (h.type == DRM_EVENT_FLIP_COMPLETE && h.length >= sizeof(drm_event_vblank)) {
                drm_event_vblank v;
                memcpy(&v, b + at, sizeof v);
                drm_done(v);
            }
            at += h.length;
        }
    }
}

void DrmPresenter::drm_lost(const char* why)
{
    bool wake = false;
    {
        std::lock_guard<std::mutex> lk(mu_);
        deaf_ = true;
        fprintf(stderr, "funeos: drm events: %s, flips free after %lld ms from now\n", why,
                (long long)(2 * period_ns_ / 1000000));
        cv_.notify_all();
        if (waiting_) {
            waiting_ = false;
            wake = true;
        }
    }
    if (wake) {
        uint64_t one = 1;
        ssize_t n = write(efd_, &one, sizeof one);
        (void)n;
    }
}

void DrmPresenter::drm_done(const drm_event_vblank& v)
{
    int64_t t = (int64_t)v.tv_sec * 1000000000 + (int64_t)v.tv_usec * 1000;
    bool wake = false;
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (pending_ && v.user_data == pend_seq_) {
            pending_ = false;
            front_ = pend_buf_;
            if (done_.size() >= kDoneCap)
                done_.erase(done_.begin());
            done_.push_back({pend_seq_, conv_ns_, t - flip_ns_, t});
            cv_.notify_all();
        } else
            stale_++;
        if (!pending_ && retry_ && !dark_)
            drm_flip(1 - front_);
        if (waiting_ && !pending_) {
            waiting_ = false;
            wake = true;
        }
    }
    if (wake) {
        uint64_t one = 1;
        ssize_t n = write(efd_, &one, sizeof one);
        (void)n;
    }
}

void DrmPresenter::drm_flip(int b)
{
    drm_mode_crtc_page_flip f{};
    f.crtc_id = crtc_;
    f.fb_id = buf_[b].fb;
    f.flags = deaf_ ? 0 : DRM_MODE_PAGE_FLIP_EVENT;
    f.user_data = seq_;
    int64_t t = mono_ns();
    if (dio_(dfd_, DRM_IOCTL_MODE_PAGE_FLIP, &f) == 0) {
        pending_ = true;
        pend_buf_ = b;
        pend_seq_ = seq_;
        flip_ns_ = t;
        retry_ = false;
        last_err_ = 0;
        pans_++;
        return;
    }
    int e = errno;
    retry_ = true;
    if (e == EBUSY)
        busy_++;
    else {
        failed_++;
        if (e != last_err_)
            fprintf(stderr, "funeos: drm flip: %s\n", strerror(e));
    }
    last_err_ = e;
}

bool DrmPresenter::drm_expire()
{
    if (!pending_ || mono_ns() - flip_ns_ < (deaf_ ? 2 * period_ns_ : kFlipBoundNs))
        return false;
    if (deaf_)
        blind_++;
    else
        missed_++;
    pending_ = false;
    front_ = pend_buf_;
    return true;
}

void DrmPresenter::drm_settle(std::unique_lock<std::mutex>& lk)
{
    while (pending_ && !drm_expire())
        cv_.wait_for(lk, std::chrono::nanoseconds(flip_ns_ + (deaf_ ? 2 * period_ns_ : kFlipBoundNs) - mono_ns()));
}

void DrmPresenter::drm_frame(Rect p)
{
    std::unique_lock<std::mutex> lk(mu_);
    if (pending_) {
        int64_t t0 = mono_ns();
        drm_settle(lk);
        waits_++;
        wait_ns_ += mono_ns() - t0;
    }
    seq_++;
    p = p.intersect(kScreen);
    owed_[0] = owed_[0].unite(p);
    owed_[1] = owed_[1].unite(p);
    int b = 1 - front_;
    Rect r = owed_[b];
    owed_[b] = {};
    retry_ = false;
    lk.unlock();
    int64_t t0 = mono_ns();
    size_t line = buf_[b].pitch / 4;
    for (int y = r.y0; y < r.y1; y++)
        copy_px(buf_[b].px + (size_t)y * line + r.x0, mem_.screen().row(y) + r.x0, r.x1 - r.x0);
    int64_t t1 = mono_ns();
    lk.lock();
    convert_ns_ += t1 - t0;
    conv_ns_ = t1 - t0;
    if (dark_) {
        retry_ = true;
        return;
    }
    drm_flip(b);
    if (!deaf_ || !retry_)
        return;
    int64_t at = mono_ns() + 2 * period_ns_;
    while (!dark_ && mono_ns() < at)
        cv_.wait_for(lk, std::chrono::nanoseconds(at - mono_ns()));
    if (!dark_ && !pending_)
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

void DrmPresenter::drm_close()
{
    for (Buf& b : buf_) {
        if (b.px && own_drm_)
            munmap(b.px, b.size);
        b.px = nullptr;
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
    return std::string(m) + (kick_ ? "+kick" : "") + (on_ ? " drm" : " (memory)");
}

bool DrmPresenter::ready()
{
    if (!on_)
        return true;
    std::lock_guard<std::mutex> lk(mu_);
    drm_expire();
    return !pending_;
}

bool DrmPresenter::claim()
{
    if (!on_)
        return true;
    std::lock_guard<std::mutex> lk(mu_);
    drm_expire();
    if (deaf_ && retry_ && !pending_ && !dark_)
        drm_flip(1 - front_);
    if (!pending_)
        return true;
    waiting_ = true;
    return false;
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
    mem_.present(dirty);
    if (on_)
        drm_frame(dirty);
}

void DrmPresenter::present_warp()
{
    mem_.present_warp();
    if (on_)
        drm_frame(kScreen);
}

void DrmPresenter::sleep(bool on)
{
    if (!on_)
        return;
    std::unique_lock<std::mutex> lk(mu_);
    if (on) {
        dark_ = true;
        lk.unlock();
        drm_dpms(DRM_MODE_DPMS_OFF);
        lk.lock();
        drm_settle(lk);
        return;
    }
    lk.unlock();
    drm_dpms(DRM_MODE_DPMS_ON);
    lk.lock();
    dark_ = false;
    if (retry_ && !pending_)
        drm_flip(1 - front_);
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
    flush();
    uint64_t one = 1;
    ssize_t n = write(qfd_, &one, sizeof one);
    (void)n;
    pthread_join(dtid_, nullptr);
    dthread_ = false;
}

}
