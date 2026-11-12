#include "present.h"

#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <sys/eventfd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#include "../core/crash.h"
#include "../core/prof.h"

namespace fd {

std::atomic<uint32_t> g_present_check_fails{0};

namespace {

int sys_ioctl(int fd, unsigned long req, void* arg) { return ioctl(fd, req, arg); }

bool covers(Rect r) { return r.x0 <= 0 && r.y0 <= 0 && r.x1 >= kPortraitW && r.y1 >= kPortraitH; }

int64_t mono_ns()
{
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}

bool env_threaded()
{
    const char* s = getenv("FD_PRESENT_SYNC");
    return !s || strcmp(s, "1") != 0;
}

constexpr size_t kDoneCap = 256;

}

uint16_t rgb565(uint32_t c) { return pack565(c); }

#ifdef FD_ROT
namespace {

constexpr int64_t kTeDMax = 8700000;
constexpr int64_t kTeEdge = 200000;
constexpr int64_t kTeLead = 400000;
constexpr int64_t kTeGrid = 1000000;
constexpr int64_t kTeCreep = 50000;
constexpr int64_t kTePoll = 500000;
constexpr int64_t kTeAnim = 100000000;
constexpr int64_t kTeWorkCap = 12000000;
constexpr int64_t kSampleNs = 20000;
constexpr int64_t kSpinBound = 30000000;
constexpr int64_t kSpinWall = 100000000;
constexpr int64_t kTeTMin = 16300000, kTeTMax = 17000000;
constexpr int64_t kTeDMin = 8500000;
constexpr int64_t kTeConfirm = kTePoll + kTeEdge + kTeDMax - kTeDMin;
constexpr int64_t kTeLightGap = 500000;
constexpr int64_t kTeGateWait = 200000;
constexpr int64_t kTeWake = 300000;
constexpr int kTeBand = 16;
constexpr int64_t kTeFresh = 8;
constexpr int64_t kTeHeavyEdge = 1000000;

int64_t cpu_ns()
{
    timespec t;
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t);
    return (int64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}

}

PresenterT<X888, Rot>::~PresenterT()
{
    if (!own_)
        return;
    if (map_)
        munmap(map_, len_);
    if (fd_ >= 0)
        ::close(fd_);
}

bool PresenterT<X888, Rot>::mode_from(const std::string& spec)
{
    std::string m = spec;
    kick_ = false;
    pace_ = Pace::None;
    size_t plus = m.find('+');
    if (plus != std::string::npos) {
        std::string k = m.substr(plus + 1);
        if (k == "kick")
            pace_ = Pace::Kick;
        else if (board::kFbTe && k == "wait")
            pace_ = Pace::Wait;
        else if (board::kFbTe && k == "te")
            pace_ = Pace::Te;
        else {
            fprintf(stderr, "funeos: FD_PRESENT %s: want MODE, MODE+kick%s\n", spec.c_str(),
                    board::kFbTe ? ", MODE+wait or MODE+te" : "");
            return false;
        }
        kick_ = true;
        m = m.substr(0, plus);
    }
    if (m == "direct")
        mode_ = PresentMode::Direct;
    else if (m == "copy")
        mode_ = PresentMode::Copy;
    else if (m == "warp")
        mode_ = PresentMode::Warp;
    else {
        fprintf(stderr, "funeos: FD_PRESENT %s: mode is direct, copy or warp\n", spec.c_str());
        return false;
    }
    if (mode_ != PresentMode::Direct) {
        back_buf_.assign((size_t)kMemW * kMemH, 0);
        back_ = {back_buf_.data(), kMemW};
    }
    return true;
}

bool PresenterT<X888, Rot>::open(const std::string& spec, bool screen)
{
    if (!mode_from(spec))
        return false;
    if (screen) {
        int fd = ::open("/dev/fb0", O_RDWR | O_CLOEXEC);
        if (fd < 0) {
            perror("funeos: /dev/fb0");
            return false;
        }
        return attach(fd, sys_ioctl, nullptr);
    }
    kick_ = false;
    pace_ = Pace::None;
    mem_fb_.assign((size_t)kMemW * kMemH, 0);
    fb_ = {mem_fb_.data(), kMemW};
    return true;
}

bool PresenterT<X888, Rot>::open_fb(const std::string& spec, int fd, FbIoctl io, void* map)
{
    return mode_from(spec) && attach(fd, io, map);
}

bool PresenterT<X888, Rot>::attach(int fd, FbIoctl io, void* map)
{
    fd_ = fd;
    io_ = io;
    own_ = map == nullptr;
    size_t frame = (size_t)kMemW * kMemH;
    fb_fix_screeninfo fix{};
    if (io_(fd_, FBIOGET_VSCREENINFO, &var_) || io_(fd_, FBIOGET_FSCREENINFO, &fix)) {
        perror("funeos: fb info");
        return false;
    }
    if (var_.bits_per_pixel != (unsigned)board::kFbBpp || var_.xres * var_.yres != (unsigned)frame ||
        fix.smem_len < frame * 4 || var_.red.offset != (unsigned)board::kFbRed ||
        var_.green.offset != (unsigned)board::kFbGreen || var_.blue.offset != (unsigned)board::kFbBlue) {
        fprintf(stderr, "funeos: fb %ux%u bpp %u r%u g%u b%u smem %u is not the %s layout\n", var_.xres, var_.yres,
                var_.bits_per_pixel, var_.red.offset, var_.green.offset, var_.blue.offset, fix.smem_len, board::kName);
        return false;
    }
    len_ = fix.smem_len;
    map_ = map;
    if (own_) {
        map_ = mmap(nullptr, len_, PROT_READ | PROT_WRITE, MAP_SHARED, fd_, 0);
        if (map_ == MAP_FAILED) {
            map_ = nullptr;
            perror("funeos: fb mmap");
            return false;
        }
    }
    var_.yoffset = 0;
    fb_ = {(uint32_t*)map_, kMemW};
    return true;
}

std::string PresenterT<X888, Rot>::describe() const
{
    const char* m = mode_ == PresentMode::Direct ? "direct" : mode_ == PresentMode::Copy ? "copy" : "warp";
    const char* k = pace_ == Pace::Te ? "+te" : pace_ == Pace::Wait ? "+wait" : kick_ ? "+kick" : "";
    return std::string(m) + k + (te_off_ ? " (te off)" : "") + (fd_ < 0 ? " (memory)" : "");
}

void PresenterT<X888, Rot>::copy_rows(Rect m)
{
    if (m.empty())
        return;
    for (int r = m.y0; r < m.y1; r++)
        copy_px(fb_.mem_row(r) + m.x0, back_.mem_row(r) + m.x0, m.x1 - m.x0);
}

void PresenterT<X888, Rot>::pan()
{
    if (!kick_ || fd_ < 0)
        return;
    if (pace_ == Pace::Wait && !te_off_)
        spin();
    else if (te_on() && !synced_)
        sync();
    synced_ = false;
    io_(fd_, FBIOPAN_DISPLAY, &var_);
    pans_++;
    if (pace_ == Pace::Te)
        te_last_pan_ = clock_now();
    if (!te_on())
        return;
    te_pan_ = te_last_pan_;
    if (te_sync_l_ >= 0 && te_l_ >= 0 && due(te_pan_) > te_sync_l_ + te_t_ + kTeEdge)
        pf_.late = true;
    te_sync_l_ = -1;
    if (te_l_ >= 0 || acquire())
        return;
    io_(fd_, FBIOPAN_DISPLAY, &var_);
    pans_++;
    te_pan_ = te_last_pan_ = clock_now();
    if (acquire())
        return;
    te_kick_ = true;
    te_pan_ = -1;
    if (!te_logged_)
        fprintf(stderr, "funeos: present: no transfer end after two pans, kick for this animation\n");
    te_logged_ = true;
}

int64_t PresenterT<X888, Rot>::clock_now() const { return seam_.now ? seam_.now(seam_.ctx) : mono_ns(); }

int64_t PresenterT<X888, Rot>::clock_cpu() const { return seam_.cpu ? seam_.cpu(seam_.ctx) : cpu_ns(); }

void PresenterT<X888, Rot>::clock_sleep(int64_t ns)
{
    if (seam_.sleep_until) {
        seam_.sleep_until(seam_.ctx, ns);
        return;
    }
    timespec t{(time_t)(ns / 1000000000), (long)(ns % 1000000000)};
    while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &t, nullptr) == EINTR) {
    }
}

void PresenterT<X888, Rot>::trip(int64_t ns)
{
    te_off_ = true;
    fprintf(stderr, "funeos: present: transfer wait %lld ms, pacing off\n", (long long)(ns / 1000000));
    if (tefail_.empty())
        return;
    int n = 0;
    if (FILE* f = fopen(tefail_.c_str(), "r")) {
        if (fscanf(f, "%d", &n) != 1)
            n = 0;
        fclose(f);
    }
    std::string tmp = tefail_ + ".tmp";
    if (FILE* f = fopen(tmp.c_str(), "w")) {
        fprintf(f, "%d\n", std::max(n, 0) + 1);
        fflush(f);
        fsync(fileno(f));
        fclose(f);
        rename(tmp.c_str(), tefail_.c_str());
    }
    if (FILE* f = fopen((tefail_ + ".session").c_str(), "w"))
        fclose(f);
}

int64_t PresenterT<X888, Rot>::spin()
{
    prof::Scope pw(prof::Wait);
    int64_t c0 = clock_cpu(), a = clock_now();
    spin_at_ = a;
    int v = 0;
    io_(fd_, kFbWaitDone, &v);
    int64_t b = clock_now(), c = clock_cpu() - c0, s = b - a;
    pf_.spin_ns = std::max<int64_t>(pf_.spin_ns, 0) + s;
    if (s > kSpinWall || c > kSpinBound) {
        trip(std::max(s, c));
        return 0;
    }
    if (pace_ == Pace::Te && s >= kSampleNs)
        sample(b);
    return s;
}

bool PresenterT<X888, Rot>::fresh(int64_t now) const
{
    return te_l_ >= 0 && now - te_sample_at_ <= kTeFresh * te_t_;
}

void PresenterT<X888, Rot>::sample(int64_t l)
{
    te_sync_l_ = l;
    te_sample_at_ = l;
    if (te_l_ < 0) {
        te_l_ = l;
        te_ok_ = false;
        te_grid_ = false;
        te_strikes_ = 0;
        return;
    }
    int64_t dt = l - te_l_;
    int64_t k = (dt + te_t_ / 2) / te_t_;
    int64_t off = dt - k * te_t_;
    if (k >= 1 && std::llabs(off) <= kTeGrid) {
        te_iv_.push_back(dt / k);
        if (te_iv_.size() > 16)
            te_iv_.erase(te_iv_.begin());
        if (te_iv_.size() >= 4) {
            std::vector<int64_t> v = te_iv_;
            std::nth_element(v.begin(), v.begin() + v.size() / 2, v.end());
            te_t_ = std::clamp(v[v.size() / 2], kTeTMin, kTeTMax);
        }
        te_l_ = std::min(l, te_l_ + k * te_t_ + kTeCreep);
        te_ok_ = true;
        te_grid_ = true;
        te_strikes_ = 0;
    } else if (off < 0 || ++te_strikes_ >= 3) {
        te_l_ = l;
        te_ok_ = off < 0;
        te_grid_ = false;
        te_iv_.clear();
        te_strikes_ = 0;
    }
}

int64_t PresenterT<X888, Rot>::l_after(int64_t t) const
{
    if (t < te_l_)
        return te_l_;
    return te_l_ + ((t - te_l_) / te_t_ + 1) * te_t_;
}

int64_t PresenterT<X888, Rot>::due(int64_t pan) const
{
    int64_t l = l_after(pan);
    return pan < l - kTeDMax - kTeEdge - (te_grid_ ? 0 : kTeConfirm) ? l : l + te_t_;
}

void PresenterT<X888, Rot>::note_work()
{
    if (frame_at_ < 0)
        return;
    work_[work_n_ % 8] = std::max<int64_t>(0, clock_now() - frame_at_);
    work_n_ = work_n_ == 15 ? 8 : work_n_ + 1;
    frame_at_ = -1;
}

int64_t PresenterT<X888, Rot>::work_pred() const
{
    int64_t w = 0;
    for (int i = 0; i < std::min(work_n_, 8); i++)
        w = std::max(w, work_[i]);
    return std::min(w, kTeWorkCap);
}

void PresenterT<X888, Rot>::sync()
{
    note_work();
    pf_.unlocked = te_l_ < 0;
    if (te_pan_ < 0)
        return;
    int64_t now = clock_now();
    int64_t started = te_pan_ + kTeTMax + kTeEdge;
    int64_t d = fresh(now) ? due(te_pan_) : -1;
    if (d >= 0 && d - kTeLead > now) {
        prof::Scope pw(prof::Wait);
        clock_sleep(d - kTeLead);
    }
    bool past = d >= 0 && clock_now() >= d;
    for (;;) {
        int64_t s = spin();
        if (te_off_ || s >= kSampleNs)
            break;
        now = clock_now();
        if (d >= 0 && now >= d + kTeEdge) {
            pf_.missed = true;
            if (past && te_ok_ && spin_at_ >= d + kTeEdge)
                break;
        }
        if (spin_at_ >= started) {
            pf_.missed = true;
            if (d >= 0 && !past)
                te_reset();
            break;
        }
        prof::Scope pw(prof::Wait);
        clock_sleep(std::min(now + kTePoll, started));
    }
    te_pan_ = -1;
}

bool PresenterT<X888, Rot>::acquire()
{
    pf_.unlocked = true;
    int64_t bound = te_pan_ + 2 * te_t_ + kTeDMax + kTeEdge;
    int64_t idle = -1;
    for (;;) {
        int64_t s = spin();
        if (te_off_)
            return true;
        if (s >= kSampleNs && idle >= 0 && te_sync_l_ < idle + kTeDMin - kTeEdge) {
            pf_.dropped++;
            te_l_ = -1;
            te_sync_l_ = -1;
            te_sample_at_ = -1;
        } else if (s >= kSampleNs) {
            te_ok_ = te_ok_ || (idle >= 0 && te_sync_l_ - idle - kTeDMin <= kTeConfirm);
            te_pan_ = -1;
            return true;
        }
        idle = spin_at_;
        int64_t now = clock_now();
        if (now >= bound)
            return false;
        prof::Scope pw(prof::Wait);
        clock_sleep(std::min(now + kTePoll, bound));
    }
}

void PresenterT<X888, Rot>::wrote(int r0, int r1, Rect m)
{
    if (seam_.wrote && r1 > r0)
        seam_.wrote(seam_.ctx, r0, r1, m.x1 - m.x0);
}

bool PresenterT<X888, Rot>::heavy(Rect m) const
{
    int64_t w = (int64_t)(m.y1 - m.y0) * (m.x1 - m.x0) * kpx_ns_ / 1024;
    return w > te_t_ - kTeDMax - kTeLightGap;
}

int64_t PresenterT<X888, Rot>::gate(int row_end, int64_t l) const
{
    return l + kTeHeavyEdge - kTeDMin * (kMemH - row_end) / kMemH;
}

void PresenterT<X888, Rot>::write(Rect m)
{
    int64_t a = clock_now();
    copy_rows(m);
    wrote(m.y0, m.y1, m);
    int64_t px = (int64_t)(m.y1 - m.y0) * (m.x1 - m.x0);
    if (px >= 4096 && !seam_.wrote)
        kpx_ns_ += ((clock_now() - a) * 1024 / px - kpx_ns_) / 8;
}

bool PresenterT<X888, Rot>::burst(Rect m, const std::function<void(int, int)>* fn)
{
    note_work();
    pf_.heavy = true;
    pf_.unlocked = te_l_ < 0;
    int64_t now = clock_now();
    int64_t l = te_pan_ >= 0 && fresh(now) ? due(te_pan_) : -1;
    if (l < 0 || now >= l + kTeEdge) {
        if (te_pan_ >= 0 && (l < 0 || !te_ok_))
            sync();
        te_pan_ = -1;
        if (fn) {
            (*fn)(m.y0, m.y1);
            wrote(m.y0, m.y1, m);
        } else {
            write(m);
        }
        return true;
    }
    int first = std::min(m.y1, (m.y0 / kTeBand + 1) * kTeBand);
    int64_t s = gate(first, l);
    if (s - kTeWake > now) {
        prof::Scope pw(prof::Wait);
        clock_sleep(s - kTeWake);
    }
    bool sampled = false;
    int64_t band = (int64_t)kTeBand * (m.x1 - m.x0) * kpx_ns_ / 1024;
    int64_t stamp[kMemH / kTeBand + 2];
    int nb = 0;
    int b0 = m.y0;
    int64_t a = clock_now();
    while (b0 < m.y1) {
        int b1 = std::min(m.y1, (b0 / kTeBand + 1) * kTeBand);
        int64_t g = gate(b1, l);
        now = clock_now();
        if (now < g && !sampled) {
            if (b0 > m.y0 && g - now > kTeGateWait) {
                if (!fn)
                    pending_ = pending_.empty() ? Rect{m.x0, b0, m.x1, m.y1}
                                                : pending_.unite({m.x0, b0, m.x1, m.y1});
                pf_.deferred = true;
                return false;
            }
            pf_.gates++;
            pf_.gate_ns += g - now;
            prof::Scope pw(prof::Wait);
            if (seam_.sleep_until)
                clock_sleep(g);
            while (clock_now() < g) {
            }
        }
        if (!sampled && clock_now() + band >= l - kTeLead) {
            int64_t sp = spin();
            if (te_off_)
                return true;
            sampled = true;
            if (sp >= kSampleNs)
                l = te_sync_l_;
            te_pan_ = -1;
        }
        stamp[nb++] = clock_now();
        Rect r{m.x0, b0, m.x1, b1};
        if (fn)
            (*fn)(b0, b1);
        else
            copy_rows(r);
        wrote(b0, b1, r);
        b0 = b1;
    }
    int64_t px = (int64_t)(m.y1 - m.y0) * (m.x1 - m.x0);
    if (px >= 4096 && !seam_.wrote && !fn)
        kpx_ns_ += ((clock_now() - a) * 1024 / px - kpx_ns_) / 8;
    if (!sampled)
        sync();
    for (int i = 0, r = m.y0; i < nb; i++) {
        int e = std::min(m.y1, (r / kTeBand + 1) * kTeBand);
        if (stamp[i] < l - kTeDMin * (kMemH - e) / kMemH)
            pf_.risky++;
        r = e;
    }
    return true;
}

void PresenterT<X888, Rot>::te_reset()
{
    te_l_ = -1;
    te_pan_ = -1;
    te_sync_l_ = -1;
    te_iv_.clear();
    te_strikes_ = 0;
    te_ok_ = false;
    te_grid_ = false;
}

void PresenterT<X888, Rot>::begin_frame(int64_t now, int64_t target)
{
    pf_ = {};
    if (pace_ != Pace::Te || fd_ < 0)
        return;
    if (te_last_pan_ >= 0 && now - te_last_pan_ > 3 * te_t_)
        te_reset();
    if (te_last_pan_ >= 0 && now - te_last_pan_ > kTeAnim)
        te_kick_ = false;
    if (target > 0 && now >= target)
        pf_.wake_ns = now - target;
    frame_at_ = now;
}

int64_t PresenterT<X888, Rot>::next_tick(int64_t now, int64_t fallback) const
{
    if (!te_on() || !fresh(now))
        return fallback;
    int64_t w = work_pred();
    int64_t base = te_pan_ >= 0 ? due(te_pan_) : l_after(now + w + kTeLead);
    if (heavy_last_ && te_pan_ >= 0)
        base = gate(kTeBand, base) + kTeLead - kTeWake;
    return std::max(base - w - kTeLead, now);
}

bool PresenterT<X888, Rot>::take_pace(PaceFrame& f)
{
    if (pace_ != Pace::Te)
        return false;
    f = pf_;
    pf_ = {};
    return true;
}

void PresenterT<X888, Rot>::present(Rect dirty)
{
    presents_++;
    if (covers(dirty))
        fulls_++;
    if (mode_ == PresentMode::Direct) {
        pan();
        return;
    }
    Rect m = mem_rect(dirty);
    if (!te_on()) {
        copy_rows(m);
        pan();
        return;
    }
    if (!pending_.empty()) {
        m = m.empty() ? pending_ : m.unite(pending_);
        pending_ = {};
    }
    heavy_last_ = heavy(m);
    if (heavy_last_) {
        if (!burst(m))
            return;
    } else {
        sync();
        write(m);
    }
    synced_ = true;
    pan();
}

void PresenterT<X888, Rot>::sleep(bool on)
{
    int v = on ? 1 : 0;
    if (fd_ >= 0 && io_(fd_, kFbSleep, &v))
        perror("funeos: fb sleep");
    te_reset();
    synced_ = false;
    if (!on)
        pan();
}

void PresenterT<X888, Rot>::present_warp()
{
    if (mode_ == PresentMode::Copy) {
        present(kScreen);
        return;
    }
    presents_++;
    fulls_++;
    pan();
}

bool PresenterT<X888, Rot>::burst_rows(const std::function<void(int, int)>& fn)
{
    presents_++;
    fulls_++;
    heavy_last_ = true;
    pending_ = {};
    if (!burst({0, 0, kMemW, kMemH}, &fn))
        return false;
    synced_ = true;
    pan();
    return true;
}

void PresenterT<X888, Rot>::present_turn()
{
    if (te_on() && mode_ != PresentMode::Direct)
        present(kScreen);
    else
        present_warp();
}

#endif

namespace {

bool env_on(const char* name)
{
    const char* s = getenv(name);
    return s && strcmp(s, "1") == 0;
}

}

PresenterT<R565, Rows>::~PresenterT()
{
    stop();
    if (efd_ >= 0)
        ::close(efd_);
    if (!own_)
        return;
    if (map_)
        munmap(map_, len_);
    if (fd_ >= 0)
        ::close(fd_);
}

bool PresenterT<R565, Rows>::mode_from(const std::string& spec)
{
    std::string m = spec;
    kick_ = false;
    size_t plus = m.find('+');
    if (plus != std::string::npos) {
        if (m.substr(plus + 1) != "kick") {
            fprintf(stderr, "funeos: FD_PRESENT %s: want MODE or MODE+kick\n", spec.c_str());
            return false;
        }
        kick_ = true;
        m = m.substr(0, plus);
    }
    if (m == "direct")
        mode_ = PresentMode::Direct;
    else if (m == "copy")
        mode_ = PresentMode::Copy;
    else if (m == "warp")
        mode_ = PresentMode::Warp;
    else {
        fprintf(stderr, "funeos: FD_PRESENT %s: mode is direct, copy or warp\n", spec.c_str());
        return false;
    }
    const char* d = getenv("FD_PAGE_FREE_US");
    free_delay_ns_ = d ? std::max(0L, atol(d)) * 1000 : 0;
    return true;
}

bool PresenterT<R565, Rows>::open(const std::string& spec, bool screen)
{
    if (!mode_from(spec))
        return false;
    if (screen) {
        int fd = ::open("/dev/fb0", O_RDWR | O_CLOEXEC);
        if (fd < 0) {
            perror("funeos: /dev/fb0");
            return false;
        }
        return attach(fd, sys_ioctl, nullptr, env_threaded());
    }
    kick_ = false;
    size_t page = (size_t)kPortraitW * kPortraitH;
    two_ = want_pages_ == Pages::Two || (want_pages_ == Pages::Auto && board::kFbFlip);
    if (two_) {
        ram_.assign(page * 2, kPoison);
        page_[0] = ram_.data();
        page_[1] = ram_.data() + page;
        check_ = true;
        rampage_ = env_on("FD_RAMPAGE");
        if (rampage_)
            rambuf_.assign(page, 0);
    } else
        back_.assign(page, 0);
    return true;
}

bool PresenterT<R565, Rows>::open_fb(const std::string& spec, int fd, FbIoctl io, void* map)
{
    return mode_from(spec) && attach(fd, io, map, env_threaded());
}

bool PresenterT<R565, Rows>::open_fb(const std::string& spec, int fd, FbIoctl io, void* map, bool threaded)
{
    return mode_from(spec) && attach(fd, io, map, threaded);
}

bool PresenterT<R565, Rows>::open_fb(const std::string& spec, int fd, FbIoctl io, void* map, bool threaded, bool flip)
{
    want_pages_ = flip ? Pages::Two : Pages::One;
    return mode_from(spec) && attach(fd, io, map, threaded);
}

bool PresenterT<R565, Rows>::attach(int fd, FbIoctl io, void* map, bool threaded)
{
    fd_ = fd;
    io_ = io;
    own_ = map == nullptr;
    fb_fix_screeninfo fix{};
    if (io_(fd_, FBIOGET_VSCREENINFO, &var_) || io_(fd_, FBIOGET_FSCREENINFO, &fix)) {
        perror("funeos: fb info");
        return false;
    }
    size_t page = (size_t)var_.yres * fix.line_length;
    if (var_.bits_per_pixel != 16 || var_.xres != (unsigned)kPortraitW || var_.yres != (unsigned)kPortraitH ||
        var_.yres_virtual < var_.yres * 2 || fix.line_length != var_.xres * 2 || fix.smem_len < page * 2 ||
        var_.red.offset != 11 || var_.red.length != 5 || var_.green.offset != 5 || var_.green.length != 6 ||
        var_.blue.offset != 0 || var_.blue.length != 5) {
        fprintf(stderr,
                "funeos: fb %ux%u virtual %ux%u bpp %u line %u r%u/%u g%u/%u b%u/%u smem %u is not the %s rgb565 "
                "layout\n",
                var_.xres, var_.yres, var_.xres_virtual, var_.yres_virtual, var_.bits_per_pixel, fix.line_length,
                var_.red.offset, var_.red.length, var_.green.offset, var_.green.length, var_.blue.offset,
                var_.blue.length, fix.smem_len, board::kName);
        return false;
    }
    len_ = fix.smem_len;
    map_ = map;
    if (own_) {
        map_ = mmap(nullptr, len_, PROT_READ | PROT_WRITE, MAP_SHARED, fd_, 0);
        if (map_ == MAP_FAILED) {
            map_ = nullptr;
            perror("funeos: fb mmap");
            return false;
        }
    }
    line_ = (int)fix.line_length / 2;
    page_[0] = (uint16_t*)map_;
    page_[1] = page_[0] + (size_t)kPortraitH * line_;
    two_ = want_pages_ == Pages::Two ||
           (want_pages_ == Pages::Auto && board::kFbFlip && access(marker_.c_str(), F_OK) == 0);
    publish_period();
    if (two_) {
        shown_ = var_.yoffset >= var_.yres ? 1 : 0;
        rampage_ = env_on("FD_RAMPAGE");
        if (rampage_)
            rambuf_.assign((size_t)kPortraitW * kPortraitH, 0);
    } else {
        var_.yoffset = 0;
        back_.assign((size_t)kPortraitW * kPortraitH, 0);
    }
    if (io_(fd_, FBIOBLANK, (void*)(intptr_t)FB_BLANK_UNBLANK))
        perror("funeos: fb unblank");
    first_ = true;
    if (threaded)
        start();
    return true;
}

void PresenterT<R565, Rows>::start()
{
    efd_ = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    if (efd_ < 0) {
        perror("funeos: present eventfd");
        return;
    }
    pan_var_ = var_;
    pthread_attr_t a;
    int e = pthread_attr_init(&a);
    if (!e) {
        e = pthread_attr_setstacksize(&a, 65536);
        if (!e)
            e = pthread_create(&tid_, &a, entry, this);
        pthread_attr_destroy(&a);
    }
    if (e) {
        fprintf(stderr, "funeos: present thread: %s\n", strerror(e));
        ::close(efd_);
        efd_ = -1;
        return;
    }
    pthread_setname_np(tid_, "fd-present");
    thread_ = true;
    threaded_ = true;
}

void* PresenterT<R565, Rows>::entry(void* self)
{
    ((PresenterT*)self)->run();
    return nullptr;
}

void PresenterT<R565, Rows>::run()
{
    sigset_t all;
    sigfillset(&all);
    crash::fault_mask(&all);
    pthread_sigmask(SIG_BLOCK, &all, nullptr);
    crash::ThreadStack ts;
    std::unique_lock<std::mutex> lk(mu_);
    for (;;) {
        cv_.wait(lk, [&] { return quit_ || posted_; });
        if (!posted_)
            return;
        uint32_t seq = slot_seq_;
        int page = slot_page_;
        Rect r = slot_rect_;
        bool first = slot_first_;
        posted_ = false;
        int64_t write_ns = -1;
        if (!two_) {
            phase_ = Phase::Writing;
            write_t0_ns_ = clk();
            cv_.notify_all();
            lk.unlock();
            int64_t t0 = clk();
            write_rows(r, first);
            write_ns = clk() - t0;
            lk.lock();
        }
        phase_ = Phase::Panning;
        pan_t1_ns_ = clk();
        bool wake = !two_ && waiting_;
        if (wake)
            waiting_ = false;
        cv_.notify_all();
        lk.unlock();
        if (wake) {
            uint64_t one = 1;
            ssize_t n = write(efd_, &one, sizeof one);
            (void)n;
        }
        pan_var_.yoffset = (unsigned)page * var_.yres;
        int64_t t1 = clk();
        bool ok = io_(fd_, FBIOPAN_DISPLAY, &pan_var_) == 0;
        int64_t t2 = clk();
        if (ok && two_ && free_delay_ns_ > 0) {
            timespec d{(time_t)(free_delay_ns_ / 1000000000), (long)(free_delay_ns_ % 1000000000)};
            nanosleep(&d, nullptr);
        }
        pans_++;
        lk.lock();
        if (two_) {
            if (ok)
                shown_ = page;
            else
                failed_pans_++;
            failed_ = !ok;
        }
        if (ok)
            learn_pan(write_ns, t1, t2);
        if (done_.size() >= kDoneCap)
            done_.erase(done_.begin());
        done_.push_back({seq, write_ns, t2 - t1, t2, ok});
        phase_ = Phase::Idle;
        cv_.notify_all();
        if (two_) {
            waiting_ = false;
            lk.unlock();
            uint64_t one = 1;
            ssize_t n = write(efd_, &one, sizeof one);
            (void)n;
            lk.lock();
        }
    }
}

int PresenterT<R565, Rows>::set_thread_policy(int policy, int level)
{
    if (!thread_)
        return 0;
    sched_param sp{};
    sp.sched_priority = level;
    return pthread_setschedparam(tid_, policy, &sp);
}

int PresenterT<R565, Rows>::thread_policy() const
{
    if (!thread_)
        return -ESRCH;
    int policy = 0;
    sched_param sp{};
    int e = pthread_getschedparam(tid_, &policy, &sp);
    return e ? -e : policy;
}

bool PresenterT<R565, Rows>::thread_clock(clockid_t* c) const { return thread_ && pthread_getcpuclockid(tid_, c) == 0; }

bool PresenterT<R565, Rows>::busy() const
{
    if (posted_)
        return true;
    if (two_)
        return rampage_ ? false : phase_ != Phase::Idle;
    return phase_ == Phase::Writing;
}

bool PresenterT<R565, Rows>::ready()
{
    if (!thread_)
        return true;
    std::lock_guard<std::mutex> lk(mu_);
    return !busy();
}

bool PresenterT<R565, Rows>::claim()
{
    if (!thread_)
        return true;
    std::lock_guard<std::mutex> lk(mu_);
    if (!busy())
        return true;
    waiting_ = true;
    return false;
}

bool PresenterT<R565, Rows>::page_free()
{
    if (!two_)
        return ready();
    if (!thread_)
        return true;
    std::lock_guard<std::mutex> lk(mu_);
    return !posted_ && phase_ == Phase::Idle;
}

bool PresenterT<R565, Rows>::pacing()
{
    if (!thread_ || !two_)
        return false;
    std::lock_guard<std::mutex> lk(mu_);
    return !failed_ && (posted_ || phase_ != Phase::Idle);
}

bool PresenterT<R565, Rows>::take_done(PanDone& d)
{
    std::lock_guard<std::mutex> lk(mu_);
    if (done_.empty())
        return false;
    d = done_.front();
    done_.erase(done_.begin());
    return true;
}

void PresenterT<R565, Rows>::wait_free(std::unique_lock<std::mutex>& lk)
{
    auto free = [&] { return !posted_ && (two_ ? phase_ == Phase::Idle : phase_ != Phase::Writing); };
    if (free())
        return;
    prof::Scope pw(prof::Wait);
    int64_t t0 = mono_ns();
    cv_.wait(lk, free);
    waits_++;
    wait_ns_ += mono_ns() - t0;
}

void PresenterT<R565, Rows>::flush()
{
    if (!thread_)
        return;
    std::unique_lock<std::mutex> lk(mu_);
    cv_.wait(lk, [&] { return phase_ == Phase::Idle && !posted_; });
}

void PresenterT<R565, Rows>::stop()
{
    if (!thread_)
        return;
    flush();
    {
        std::lock_guard<std::mutex> lk(mu_);
        quit_ = true;
        cv_.notify_all();
    }
    pthread_join(tid_, nullptr);
    thread_ = false;
}

std::string PresenterT<R565, Rows>::describe() const
{
    const char* m = mode_ == PresentMode::Direct ? "direct" : mode_ == PresentMode::Copy ? "copy" : "warp";
    return std::string(m) + (kick_ ? "+kick" : "") + (fd_ < 0 ? " (memory)" : "") + (two_ ? " flip" : " page") +
           (rampage_ ? " rampage" : "") + (threaded_ ? " thread" : " sync");
}

void PresenterT<R565, Rows>::copy_rect(uint16_t* dst, const uint16_t* src, Rect r)
{
    r = r.intersect(kScreen);
    for (int y = r.y0; y < r.y1; y++)
        copy_px(dst + (size_t)y * line_ + r.x0, src + (size_t)y * line_ + r.x0, r.x1 - r.x0);
}

void PresenterT<R565, Rows>::fill_rect(uint16_t* dst, Rect r, uint16_t v)
{
    r = r.intersect(kScreen);
    for (int y = r.y0; y < r.y1; y++)
        fill_px(dst + (size_t)y * line_ + r.x0, v, r.x1 - r.x0);
}

void PresenterT<R565, Rows>::write_rows(Rect r, bool first)
{
    if (!page_[0])
        return;
    if (first) {
        for (int y = 0; y < kPortraitH; y++) {
            copy_px(page_[0] + (size_t)y * line_, back_.data() + (size_t)y * kPortraitW, kPortraitW);
            copy_px(page_[1] + (size_t)y * line_, back_.data() + (size_t)y * kPortraitW, kPortraitW);
        }
        return;
    }
    for (int y = r.y0; y < r.y1; y++)
        copy_px(page_[0] + (size_t)y * line_ + r.x0, back_.data() + (size_t)y * kPortraitW + r.x0, r.x1 - r.x0);
}

void PresenterT<R565, Rows>::take_targets()
{
    open_frame_ = true;
    if (!two_) {
        if (thread_) {
            std::unique_lock<std::mutex> lk(mu_);
            wait_free(lk);
        }
        return;
    }
    {
        std::unique_lock<std::mutex> lk(mu_);
        if (rampage_ && full_ && (posted_ || phase_ != Phase::Idle)) {
            in_ram_ = true;
            return;
        }
        auto free = [&] { return !posted_ && phase_ == Phase::Idle; };
        if (!free()) {
            prof::Scope pw(prof::Wait);
            int64_t t0 = mono_ns();
            cv_.wait(lk, free);
            waits_++;
            wait_ns_ += mono_ns() - t0;
        }
        hidden_ = 1 - shown_;
        if (hidden_ == last_)
            last_ = -1;
    }
    prof::Scope pc(prof::Copy);
    int h = hidden_;
    Rect st = stale_[h];
    saved_stale_ = st;
    if (full_) {
        if (check_)
            fill_rect(page_[h], kScreen, kPoison);
        st = {};
    } else if (!cover_.empty()) {
        if (check_)
            fill_rect(page_[h], cover_, kPoison);
        if (!st.empty() && cover_.x0 <= st.x0 && cover_.x1 >= st.x1) {
            copy_rect(page_[h], page_[1 - h], {st.x0, st.y0, st.x1, std::min(st.y1, cover_.y0)});
            copy_rect(page_[h], page_[1 - h], {st.x0, std::max(st.y0, cover_.y1), st.x1, st.y1});
            st = {};
        }
    }
    copy_rect(page_[h], page_[1 - h], st);
    stale_[h] = {};
}

PresenterT<R565, Rows>::S PresenterT<R565, Rows>::draw_target()
{
    if (!open_frame_)
        take_targets();
    if (!two_)
        return {back_.data(), kPortraitW};
    if (in_ram_)
        return {rambuf_.data(), kPortraitW};
    return {page_[hidden_], line_};
}

PresenterT<R565, Rows>::S PresenterT<R565, Rows>::screen() const
{
    if (!two_)
        return {const_cast<uint16_t*>(back_.data()), kPortraitW};
    return {page_[shown_], line_};
}

PresenterT<R565, Rows>::S PresenterT<R565, Rows>::last() const
{
    if (last_ < 0)
        return {};
    if (!two_)
        return {const_cast<uint16_t*>(back_.data()), kPortraitW};
    return {page_[last_], line_};
}

void PresenterT<R565, Rows>::begin_full()
{
    note(PresentOp::Full);
    if (!open_frame_)
        full_ = true;
}

void PresenterT<R565, Rows>::begin_cover(Rect r)
{
    note(PresentOp::Cover, r);
    if (!open_frame_)
        cover_ = cover_.unite(r.intersect(kScreen));
}

void PresenterT<R565, Rows>::present(Rect dirty)
{
    note(PresentOp::Dirty, dirty);
    presents_++;
    if (covers(dirty))
        fulls_++;
    dirty_ = dirty_.unite(dirty.intersect(kScreen));
}

void PresenterT<R565, Rows>::present_warp()
{
    note(PresentOp::Warp);
    presents_++;
    dirty_ = kScreen;
}

void PresenterT<R565, Rows>::present_turn()
{
    note(PresentOp::Turn);
    presents_++;
    fulls_++;
    dirty_ = kScreen;
}

void PresenterT<R565, Rows>::end_frame()
{
    frame_presents_ = presents_;
    presents_ = 0;
    open_frame_ = false;
    full_ = false;
    in_ram_ = false;
    cover_ = {};
    dirty_ = {};
}

bool PresenterT<R565, Rows>::pan_to(int page, uint32_t seq, int64_t write_ns)
{
    bool ok = true;
    int64_t t0 = clk(), t1 = t0;
    if (fd_ >= 0) {
        var_.yoffset = (unsigned)page * var_.yres;
        ok = io_(fd_, FBIOPAN_DISPLAY, &var_) == 0;
        t1 = clk();
        pans_++;
    }
    std::lock_guard<std::mutex> lk(mu_);
    if (two_) {
        if (ok)
            shown_ = page;
        else
            failed_pans_++;
        failed_ = !ok;
    }
    if (fd_ >= 0 && ok)
        learn_pan(write_ns, t0, t1);
    if (fd_ >= 0) {
        if (done_.size() >= kDoneCap)
            done_.erase(done_.begin());
        done_.push_back({seq, write_ns, t1 - t0, t1, ok});
    }
    return ok;
}

void PresenterT<R565, Rows>::learn_pan(int64_t write_ns, int64_t t1, int64_t t2)
{
    if (two_) {
        int64_t p = vsync_period_ns_;
        if (vsync_ns_ >= 0) {
            int64_t d = t2 - vsync_ns_, n = (d + p / 2) / p;
            if (n >= 1 && n <= 4) {
                int64_t one = d / n;
                if (one > p - p / 8 && one < p + p / 8)
                    vsync_period_ns_ += (one - p) / 8;
            }
        }
        vsync_ns_ = t2;
        publish_period();
        return;
    }
    pan_est_ns_ += (t2 - t1 - pan_est_ns_) / 8;
    if (write_ns >= 0)
        write_est_ns_ += (write_ns - write_est_ns_) / 8;
    publish_period();
}

int64_t PresenterT<R565, Rows>::clk() const { return clock_ ? clock_() : mono_ns(); }

int64_t PresenterT<R565, Rows>::show_at(int64_t now_ms, bool learn)
{
    if (fd_ < 0)
        return now_ms + show_lead_ms_;
    int64_t t = clk();
    if (learn)
        show_call_ns_ = t;
    int64_t done = t + rest_est_ns_, at;
    std::lock_guard<std::mutex> lk(mu_);
    if (two_) {
        int64_t p = vsync_period_ns_;
        if (vsync_ns_ < 0 || t - vsync_ns_ > 4 * p)
            at = done;
        else
            at = vsync_ns_ + std::max<int64_t>(1, (done - vsync_ns_ + p - 1) / p) * p;
    } else {
        int64_t free = t;
        if (thread_) {
            if (phase_ == Phase::Panning)
                free = pan_t1_ns_ + pan_est_ns_;
            else if (phase_ == Phase::Writing)
                free = write_t0_ns_ + write_est_ns_ + pan_est_ns_;
            if (posted_)
                free = std::max(free, t) + write_est_ns_ + pan_est_ns_;
        }
        at = std::max(done, free) + write_est_ns_;
    }
    return std::max(now_ms, at / 1000000);
}

int PresenterT<R565, Rows>::period_ms()
{
    if (fd_ < 0)
        return 16;
    std::lock_guard<std::mutex> lk(mu_);
    return (int)((two_ ? vsync_period_ns_ : pan_est_ns_ + write_est_ns_) / 1000000);
}

void PresenterT<R565, Rows>::publish_period()
{
    uint32_t us = (uint32_t)((two_ ? vsync_period_ns_ : pan_est_ns_ + write_est_ns_) / 1000);
    if (period_us_.load(std::memory_order_relaxed) != us)
        period_us_.store(us, std::memory_order_relaxed);
}

void PresenterT<R565, Rows>::check_post(int h, Rect allowed)
{
    const uint16_t* a = page_[h];
    const uint16_t* b = page_[1 - h];
    uint32_t miss = 0, poison = 0;
    for (int y = 0; y < kPortraitH; y++) {
        bool in_y = y >= allowed.y0 && y < allowed.y1;
        const uint16_t* ra = a + (size_t)y * line_;
        const uint16_t* rb = b + (size_t)y * line_;
        for (int x = 0; x < kPortraitW; x++) {
            poison += ra[x] == kPoison;
            if (ra[x] != rb[x] && !(in_y && x >= allowed.x0 && x < allowed.x1))
                miss++;
        }
    }
    if (miss && !diff_misses_)
        fprintf(stderr, "funeos: present check: frame %u differs from frame %u in %u pixels outside its dirty rect\n",
                seq_, seq_ - 1, miss);
    if (poison && !poison_hits_)
        fprintf(stderr, "funeos: present check: frame %u shows %u poison pixels\n", seq_, poison);
    diff_misses_ += miss != 0;
    poison_hits_ += poison != 0;
    if (miss || poison)
        g_present_check_fails++;
}

void PresenterT<R565, Rows>::flip()
{
    note(PresentOp::Flip);
    if (show_call_ns_) {
        rest_est_ns_ += (clk() - show_call_ns_ - rest_est_ns_) / 8;
        show_call_ns_ = 0;
    }
    flipped_ = {};
    if (!open_frame_ && dirty_.empty()) {
        end_frame();
        return;
    }
    if (!open_frame_)
        take_targets();
    if (dirty_.empty()) {
        if (two_ && !in_ram_)
            stale_[hidden_] = full_ ? kScreen : saved_stale_.unite(cover_);
        end_frame();
        return;
    }
    Rect d = first_ || full_ ? kScreen : dirty_;
    if (!two_) {
        flipped_ = d;
        seq_++;
        if (!thread_) {
            prof::Scope pc(prof::Copy);
            int64_t t0 = clk();
            write_rows(d, first_);
            pan_to(0, seq_, page_[0] ? clk() - t0 : -1);
        } else {
            std::unique_lock<std::mutex> lk(mu_);
            wait_free(lk);
            slot_seq_ = seq_;
            slot_page_ = 0;
            slot_rect_ = d;
            slot_first_ = first_;
            posted_ = true;
            cv_.notify_all();
        }
        last_ = 0;
        first_ = false;
        end_frame();
        return;
    }
    if (in_ram_) {
        {
            std::unique_lock<std::mutex> lk(mu_);
            wait_free(lk);
            hidden_ = 1 - shown_;
        }
        int h = hidden_;
        prof::Scope pc(prof::Copy);
        copy_rect(page_[h], rambuf_.data(), kScreen);
        stale_[h] = {};
        d = kScreen;
    }
    int h = hidden_;
    stale_[1 - h] = stale_[1 - h].unite(d);
    flipped_ = d;
    last_ = h;
    seq_++;
    if (check_)
        check_post(h, stale_[1 - h]);
    if (first_) {
        prof::Scope pc(prof::Copy);
        copy_rect(page_[1 - h], page_[h], kScreen);
        stale_[1 - h] = {};
        first_ = false;
    }
    if (thread_) {
        std::lock_guard<std::mutex> lk(mu_);
        slot_seq_ = seq_;
        slot_page_ = h;
        posted_ = true;
        cv_.notify_all();
    } else
        pan_to(h, seq_, -1);
    if (check_)
        fill_rect(page_[1 - h], stale_[1 - h], kPoison);
    end_frame();
}

void PresenterT<R565, Rows>::sleep(bool on)
{
    flush();
    if (fd_ < 0)
        return;
    if (io_(fd_, FBIOBLANK, (void*)(intptr_t)(on ? FB_BLANK_POWERDOWN : FB_BLANK_UNBLANK)))
        perror("funeos: fb blank");
    if (!on && !first_) {
        var_.yoffset = (unsigned)(two_ ? shown_ : 0) * var_.yres;
        io_(fd_, FBIOPAN_DISPLAY, &var_);
        pans_++;
    }
}

}
