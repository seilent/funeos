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
#include "kernels.h"
#include "presentmode.h"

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
#if FD_DEVCTL
    const char* s = getenv("FD_PRESENT_SYNC");
    return !s || strcmp(s, "1") != 0;
#else
    return true;
#endif
}

constexpr size_t kDoneCap = 256;

}

uint16_t rgb565(uint32_t c) { return pack565(c); }

void PanelStep::flip(int64_t at, int64_t asked, int64_t period)
{
    step = step > 0 ? step : period;
    const int64_t d = at - std::exchange(vbl, at), n = (d + step / 2) / step;
    seen = std::min(seen, 14);
    if (const int64_t one = n >= 1 && n <= 4 ? d / n : 0; one > step - step / 8 && one < step + step / 8)
        step += (one - step) / std::min(16, 2 + seen++);
    wait = at - asked;
}

int64_t PanelStep::tick(int64_t now, int64_t fallback) const
{
    constexpr int64_t kBackNs = 200000, kOnNs = 300000;
    if (step <= 0 || fallback <= now || now - vbl > 4 * step)
        return fallback;
    return std::max(fallback - kTickNs + step - std::clamp((step * 3 / 4 - wait) / 8, -kBackNs, kOnNs), now);
}

void turn_rows(const SurfaceT<X888, Rot>& fb, const SurfaceT<X888, Rows>& back, Rect m, uint32_t* band)
{
    int x0 = kMemH - m.y1, n = m.y1 - m.y0;
    for (int c0 = m.x0; c0 < m.x1; c0 += kTurnBand) {
        int c1 = std::min(m.x1, c0 + kTurnBand);
        for (int y = c0; y < c1; y++) {
            const uint32_t* s = back.row(y) + x0;
            uint32_t* d = band + (y - c0);
            for (int i = 0; i < n; i++)
                d[(size_t)(n - 1 - i) * kTurnBand] = s[i];
        }
        for (int r = m.y0; r < m.y1; r++)
            copy_px(fb.mem_row(r) + c0, band + (size_t)(r - m.y0) * kTurnBand, c1 - c0);
    }
}

void turn_tiles(const SurfaceT<X888, Rot>& fb, const SurfaceT<X888, Rows>& back, Rect m)
{
    constexpr int s = 8;
    for (int r0 = m.y0; r0 < m.y1; r0 += s) {
        int r1 = std::min(m.y1, r0 + s);
        for (int c0 = m.x0; c0 < m.x1; c0 += s) {
            int c1 = std::min(m.x1, c0 + s);
            for (int r = r0; r < r1; r++) {
                uint32_t* d = fb.mem_row(r);
                int x = kMemH - 1 - r;
                for (int c = c0; c < c1; c++)
                    d[c] = back.row(c)[x];
            }
        }
    }
}

#ifdef FD_FB_ROTATED
namespace {

template <class Get> inline void put_line(uint32_t* d, Get get)
{
#if defined(__mips__)
    kern::line_store(d);
#endif
    for (int k = 0; k < 8; k++)
        d[k] = get(k);
}

void turn_lines(const SurfaceT<X888, Rot>& fb, const SurfaceT<X888, Rows>& back, Rect m)
{
    constexpr int s = 8;
    static_assert(kMemW % s == 0 && kMemH % s == 0);
    int x0 = (m.x0 + s - 1) / s * s, x1 = m.x1 / s * s;
    if (x0 >= x1 || (uintptr_t)fb.mem_row(0) % (s * sizeof(uint32_t))) {
        turn_tiles(fb, back, m);
        return;
    }
    turn_tiles(fb, back, {m.x0, m.y0, x0, m.y1});
    for (int r0 = m.y0; r0 < m.y1; r0 += s) {
        int r1 = std::min(m.y1, r0 + s);
        for (int c = x0; c < x1; c += s)
            for (int r = r0; r < r1; r++) {
                int x = kMemH - 1 - r;
                put_line(fb.mem_row(r) + c, [&](int k) { return back.row(c + k)[x]; });
            }
    }
    turn_tiles(fb, back, {x1, m.y0, m.x1, m.y1});
}

void copy_rows(const SurfaceT<X888, Rot>& fb, const SurfaceT<X888, Rows>& back, Rect m, bool lines)
{
    int x = kMemH - m.y1, n = m.y1 - m.y0;
    uint32_t* d = fb.mem_row(0) + x;
    for (int y = m.x0; y < m.x1; y++)
        if (lines)
            kern::copy_lines(d + (size_t)y * kMemH, back.row(y) + x, n);
        else
            copy_px(d + (size_t)y * kMemH, back.row(y) + x, n);
}

constexpr int kPageCombine = 0, kPageThrough = 1, kPageBack = 2;

int driver_param(const char* name)
{
    std::string p = board::kernel().flip_marker;
    size_t at = p.rfind('/');
    if (at == std::string::npos)
        return 0;
    FILE* f = fopen((p.substr(0, at + 1) + name).c_str(), "re");
    int v = 0;
    if (!f || fscanf(f, "%d", &v) != 1)
        v = 0;
    if (f)
        fclose(f);
    return v;
}

int page_mode()
{
    int v = driver_param("cached");
    return v == kPageThrough || v == kPageBack ? v : kPageCombine;
}

constexpr const char* kPageSays[] = {"", "funeos: fb mapped cached, turned in tiles\n",
                                     "funeos: fb mapped write back, turned in whole lines\n"};
constexpr const char* kRowsSays[] = {"funeos: fb page in rows, not turned\n",
                                     "funeos: fb mapped cached, page in rows, not turned\n",
                                     "funeos: fb mapped write back, page in rows, not turned\n"};

constexpr int64_t kTeDMax = 8700000;
constexpr int64_t kTeEdge = 200000;
constexpr int64_t kTeMargin = 1000000;
constexpr int64_t kTeLead = 400000;
constexpr int64_t kTeGrid = 1000000;
constexpr int64_t kTeCreep = 50000;
constexpr int64_t kTePoll = 500000;
constexpr int64_t kTeAnim = 100000000;
constexpr int64_t kTeWorkCap = 12000000;
constexpr int64_t kSampleNs = 50000;
constexpr int64_t kSpinBound = 30000000;
constexpr int64_t kSpinWall = 100000000;
constexpr int64_t kTeTMin = 16300000, kTeTMax = 17000000;
constexpr int64_t kTeDMin = 8500000;
constexpr int64_t kTeConfirm = kTePoll + kTeEdge + kTeDMax - kTeDMin;
constexpr int64_t kTeWake = 300000;
constexpr int64_t kTeLightGap = 500000;
constexpr int kTeBand = 16;
constexpr int64_t kTeFresh = 16;
constexpr int64_t kTeKeep = 24;
constexpr int64_t kTeRestKeep = 72;
constexpr int64_t kTeKeepEdge = 700000;
constexpr int64_t kTeHomeW = 3300000, kTeHomeG = 940000, kTeHomeLo = 2500000, kTeHomeR = 2100000;
constexpr int64_t kTeHeavyEdge = 1000000;
constexpr int64_t kTeHeavyCopy = 3000000;
constexpr int64_t kTeSolid = 12;
constexpr int kLineCap = 16;

static_assert(kTurnBand == PanelTiles::kSide && kTeBand % PanelTiles::kSide == 0);
static_assert(kPortraitW % PanelTiles::kSide == 0 && kPortraitH % PanelTiles::kSide == 0 && PanelTiles::kCols < 64);

uint64_t tile_cols(Rect mem)
{
    return PanelTiles::cols((kMemH - mem.y1) / PanelTiles::kSide,
                            (kMemH - mem.y0 + PanelTiles::kSide - 1) / PanelTiles::kSide);
}

int64_t tile_px(const PanelTiles& t, Rect mem)
{
    return (int64_t)t.count(tile_cols(mem)) * PanelTiles::kSide * PanelTiles::kSide;
}

int64_t cpu_ns()
{
    timespec t;
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t);
    return (int64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}

int64_t others_ns() { return prof::clock_ns(CLOCK_PROCESS_CPUTIME_ID) - cpu_ns(); }

}

RotPresenter::~RotPresenter()
{
    stop();
    if (irq_fd_ >= 0)
        ::close(irq_fd_);
    if (!own_)
        return;
    if (map_)
        munmap(map_, len_);
    if (fd_ >= 0)
        ::close(fd_);
}

bool RotPresenter::mode_from(const std::string& spec)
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
    if (m != "warp") {
        fprintf(stderr, "funeos: FD_PRESENT %s: mode is warp\n", spec.c_str());
        return false;
    }
    mode_ = PresentMode::Warp;
    back_buf_.assign((size_t)kPortraitW * kPortraitH, 0);
    back_ = {back_buf_.data(), kPortraitW};
    band_.assign((size_t)kTurnBand * kMemH, 0);
    return true;
}

bool RotPresenter::open(const std::string& spec, bool screen)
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

bool RotPresenter::open_fb(const std::string& spec, int fd, FbIoctl io, void* map)
{
    return mode_from(spec) && attach(fd, io, map);
}

bool RotPresenter::attach(int fd, FbIoctl io, void* map)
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
        cache_ = page_mode();
        rows_ = (driver_param("scan") & 0xff) != 0;
        map_ = mmap(nullptr, len_, PROT_READ | PROT_WRITE, MAP_SHARED, fd_, 0);
        if (map_ == MAP_FAILED) {
            map_ = nullptr;
            perror("funeos: fb mmap");
            return false;
        }
        if (rows_ || cache_ != kPageCombine)
            fputs((rows_ ? kRowsSays : kPageSays)[cache_], stderr);
    }
    size_t page = (size_t)var_.yres * fix.line_length;
    const char* marker = board::kernel().flip_marker;
    two_ = kick_ && !one_ && *marker && access(marker, F_OK) == 0 && var_.yres_virtual >= var_.yres * 2 &&
           page >= frame * 4 && len_ >= page * 2;
    if (two_) {
        page_[0] = (uint32_t*)map_;
        page_[1] = (uint32_t*)((char*)map_ + page);
        shown_ = var_.yoffset >= var_.yres ? 1 : 0;
        owed_[0].add(kScreen);
        owed_[1].add(kScreen);
    }
    var_.yoffset = 0;
    fb_ = {(uint32_t*)map_, kMemW};
    return !two_ || start();
}

bool RotPresenter::start()
{
    pthread_attr_t a;
    int e = pthread_attr_init(&a);
    if (!e) {
        e = pthread_attr_setstacksize(&a, 65536);
        if (!e)
            e = pthread_create(&tid_, &a, entry, this);
        pthread_attr_destroy(&a);
    }
    if (e) {
        fprintf(stderr, "funeos: pan thread: %s\n", strerror(e));
        return false;
    }
    pthread_setname_np(tid_, "fd-pan");
    thread_ = true;
    return true;
}

void* RotPresenter::entry(void* self)
{
    ((RotPresenter*)self)->run();
    return nullptr;
}

void RotPresenter::run()
{
    sigset_t all;
    sigfillset(&all);
    crash::fault_mask(&all);
    pthread_sigmask(SIG_BLOCK, &all, nullptr);
    crash::ThreadStack ts;
    std::unique_lock<std::mutex> lk(mu_);
    fb_var_screeninfo v = var_;
    static int lines = 0;
    for (;;) {
        cv_.wait(lk, [&] { return quit_ || flying_ >= 0; });
        if (flying_ < 0)
            return;
        v.yoffset = (unsigned)flying_ * v.yres;
        int page = flying_;
        lk.unlock();
        bool ok = io_(fd_, FBIOPAN_DISPLAY, &v) == 0;
        if (!ok && lines < kLineCap) {
            fprintf(stderr, "funeos: present: flip to page %d: %m\n", page);
            if (++lines == kLineCap)
                fprintf(stderr, "funeos: present: flip lines stop at %d, the panel stats keep counting\n", kLineCap);
        }
        lk.lock();
        if (ok)
            shown_ = flying_;
        flying_ = -1;
        cv_.notify_all();
    }
}

void RotPresenter::flush()
{
    if (!thread_)
        return;
    std::unique_lock<std::mutex> lk(mu_);
    cv_.wait(lk, [&] { return flying_ < 0; });
}

void RotPresenter::stop()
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

std::string RotPresenter::describe() const
{
    const char* k = pace_ == Pace::Te ? "+te" : pace_ == Pace::Wait ? "+wait" : kick_ ? "+kick" : "";
    return std::string("warp") + k + (two_ ? " (pages)" : "") + (fd_ < 0 ? " (memory)" : "");
}

void RotPresenter::copy_tiles(PanelTiles& t, Rect m, bool solid)
{
    if (m.empty())
        return;
    prof::Scope pc(prof::Copy);
    constexpr int s = PanelTiles::kSide;
    uint64_t in = tile_cols(m);
    auto turn = [&](Rect r) {
        if (rows_)
            copy_rows(fb_, back_, r, cache_ == kPageBack);
        else if (cache_ == kPageBack)
            turn_lines(fb_, back_, r);
        else if (cache_ == kPageThrough)
            turn_tiles(fb_, back_, r);
        else
            turn_rows(fb_, back_, r, band_.data());
    };
    if (solid) {
        turn(m);
        return;
    }
    for (int y = m.x0 / s; y < (m.x1 + s - 1) / s; y++) {
        uint64_t left = t.row[y] & in;
        t.row[y] &= ~in;
        while (left) {
            int c0 = __builtin_ctzll(left), c1 = c0 + __builtin_ctzll(~(left >> c0));
            left &= ~PanelTiles::cols(c0, c1);
            turn({y * s, kMemH - c1 * s, y * s + s, kMemH - c0 * s});
        }
    }
}

void RotPresenter::pan()
{
    if (!kick_ || fd_ < 0)
        return;
    if (pace_ == Pace::Wait)
        spin();
    else if (te_on() && !synced_)
        sync();
    synced_ = false;
    if (*board::kernel().flip_marker) {
        prof::Scope pw(prof::Wait);
        int64_t t0 = clock_now();
        io_(fd_, FBIOPAN_DISPLAY, &var_);
        wait_ns_ += clock_now() - t0;
    } else {
        io_(fd_, FBIOPAN_DISPLAY, &var_);
    }
    pans_++;
    if (pace_ == Pace::Te) {
        te_last_pan_ = clock_now();
        te_last_seq_ = pans_;
    }
    if (!te_on())
        return;
    te_pan_ = te_last_pan_;
    te_pan_margin_ = te_l_ >= 0 ? cutoff(due(te_pan_)) - te_pan_ : 0;
    te_irq_ = amb(te_pan_) ? irq_read(irq_fd_, board::kernel().panel_irq) : -1;
    if (te_sync_l_ >= 0 && te_l_ >= 0 && due(te_pan_) > te_sync_l_ + te_t_ + kTeEdge)
        pf_.late = true;
    te_sync_l_ = -1;
    if (te_l_ >= 0)
        return;
    static int lines = 0;
    bool line = !te_logged_ && lines < kLineCap;
    prof::Use u0;
    if (line)
        u0 = prof::use_now();
    bool ok = acquire(line);
    rest_l_ = -1;
    if (ok)
        return;
    pf_.missed = true;
    int64_t now = clock_now();
    if (line) {
        prof::Use u1 = prof::use_now();
        fprintf(stderr,
                "funeos: present: no transfer end %lld ms after the pan, te period %lld us, last sample %lld ms ago, "
                "pans %u, first poll %lld us after the pan, polls %d, longest poll gap %lld us, nivcsw %ld, "
                "longest gap oversleep %lld us, other threads %lld us over that sleep\n",
                (long long)((now - te_pan_) / 1000000), (long long)(te_t_ / 1000),
                te_sample_at_ < 0 ? -1LL : (long long)((now - te_sample_at_) / 1000000), pans_,
                (long long)(acq_first_ / 1000), acq_polls_, (long long)(acq_gap_ / 1000),
                u0.ok && u1.ok ? u1.nivcsw - u0.nivcsw : -1L, (long long)(acq_over_ / 1000),
                acq_cpu_ < 0 ? -1LL : (long long)(acq_cpu_ / 1000));
        if (++lines == kLineCap)
            fprintf(stderr, "funeos: present: no transfer end lines stop at %d, the pace stats keep counting\n",
                    kLineCap);
    }
    te_logged_ = true;
    te_pan_ = -1;
}

int64_t RotPresenter::clock_now() const { return seam_.now ? seam_.now(seam_.ctx) : mono_ns(); }

int64_t RotPresenter::clock_cpu() const { return seam_.cpu ? seam_.cpu(seam_.ctx) : cpu_ns(); }

void RotPresenter::clock_sleep(int64_t ns)
{
    if (seam_.sleep_until) {
        seam_.sleep_until(seam_.ctx, ns);
        return;
    }
    timespec t{(time_t)(ns / 1000000000), (long)(ns % 1000000000)};
    while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &t, nullptr) == EINTR) {
    }
}

int64_t RotPresenter::spin()
{
    prof::Scope pw(prof::Wait);
    int64_t c0 = clock_cpu(), a = clock_now();
    spin_at_ = a;
    int v = 0;
    io_(fd_, board::kernel().fb_wait, &v);
    int64_t b = clock_now(), c = clock_cpu() - c0, s = b - a;
    wait_ns_ += s;
    pf_.spin_ns = std::max<int64_t>(pf_.spin_ns, 0) + s;
    if (s > kSpinWall || c > kSpinBound) {
        pf_.late = true;
        static int lines = 0;
        if (lines < kLineCap) {
            fprintf(stderr, "funeos: present: transfer wait %lld ms\n", (long long)(std::max(s, c) / 1000000));
            if (++lines == kLineCap)
                fprintf(stderr, "funeos: present: transfer wait lines stop at %d, the pace stats keep counting\n",
                        kLineCap);
        }
    }
    if (pace_ == Pace::Te && s >= kSampleNs)
        sample(b);
    return s;
}

bool RotPresenter::fresh(int64_t now) const
{
    return te_l_ >= 0 && now - te_sample_at_ <= kTeFresh * te_t_;
}

void RotPresenter::sample(int64_t l)
{
    te_sync_l_ = l;
    te_sample_at_ = l;
    if (te_l_ < 0) {
        te_l_ = l;
        te_l_pans_ = pans_;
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
        te_l_pans_ = pans_;
        te_ok_ = true;
        te_grid_ = true;
        te_strikes_ = 0;
    } else if (off < 0 || ++te_strikes_ >= 3) {
        te_l_ = l;
        te_l_pans_ = pans_;
        te_ok_ = off < 0;
        te_grid_ = false;
        te_iv_.clear();
        te_strikes_ = 0;
    }
}

int64_t RotPresenter::l_after(int64_t t) const
{
    if (t < te_l_)
        return te_l_;
    return te_l_ + ((t - te_l_) / te_t_ + 1) * te_t_;
}

int64_t RotPresenter::rest_after(int64_t t) const
{
    int64_t o = te_l_ + (int64_t)(pans_ - te_l_pans_) * (te_t_ - te_rt_);
    return o + ((t - o) / te_rt_ + 1) * te_rt_;
}

int64_t RotPresenter::slack() const { return te_grid_ ? kTeEdge : kTeConfirm; }

int64_t RotPresenter::cutoff(int64_t l) const { return l - kTeDMax - kTeEdge - (te_grid_ ? 0 : kTeConfirm); }

int64_t RotPresenter::due(int64_t pan) const
{
    int64_t l = l_after(pan);
    return pan < cutoff(l) ? l : l + te_t_;
}

bool RotPresenter::amb(int64_t pan) const
{
    if (te_l_ < 0 || !te_ok_)
        return false;
    int64_t l = l_after(pan);
    return pan >= cutoff(l) && pan < l - kTeDMin + kTeEdge;
}

int RotPresenter::probe(int64_t l)
{
    int64_t at = l - slack() - kTeLead;
    if (at > clock_now()) {
        prof::Scope pw(prof::Wait);
        int64_t t0 = clock_now();
        clock_sleep(at);
        wait_ns_ += clock_now() - t0;
    }
    if (spin() >= kSampleNs)
        return te_sync_l_ >= te_pan_ + kTeDMin - kTeEdge ? 1 : -1;
    if (spin_at_ <= l - slack() - kTeEdge)
        return 0;
    if (te_irq_ < 0 || irq_read(irq_fd_, board::kernel().panel_irq) <= te_irq_)
        return -1;
    if (spin() >= kSampleNs)
        return te_sync_l_ >= te_pan_ + kTeDMin - kTeEdge ? 1 : -1;
    return 2;
}

void RotPresenter::note_work()
{
    if (frame_at_ < 0)
        return;
    work_[work_n_ % 8] = std::max<int64_t>(0, clock_now() - frame_at_);
    wake_[work_n_ % 8] = frame_wake_;
    work_slot_ = work_n_ % 8;
    work_n_ = work_n_ == 15 ? 8 : work_n_ + 1;
    frame_at_ = -1;
}

int64_t RotPresenter::work_last() const
{
    int64_t w = 0;
    for (int i = 0; i < std::min(work_n_, 8); i++)
        w = std::max(w, work_[i]);
    return w;
}

int64_t RotPresenter::work_min() const
{
    int n = std::min(work_n_, 8);
    int64_t w = n > 0 ? work_[0] : 0;
    for (int i = 1; i < n; i++)
        w = std::min(w, work_[i]);
    return w;
}

int64_t RotPresenter::wake_min() const
{
    int64_t g = -1;
    for (int i = 0; i < std::min(work_n_, 8); i++)
        if (wake_[i] >= 0 && (g < 0 || wake_[i] < g))
            g = wake_[i];
    return std::max<int64_t>(g, 0);
}

int64_t RotPresenter::copy_min() const
{
    int n = std::min(work_n_, 8);
    int64_t r = n > 0 ? copy_[0] : 0;
    bool light = n > 0 && light_[0];
    for (int i = 1; i < n; i++) {
        r = std::min(r, copy_[i]);
        light = light || light_[i];
    }
    return light ? r : 0;
}

int64_t RotPresenter::work_pred() const
{
    return std::min(work_last(), kTeWorkCap);
}

int64_t RotPresenter::rest_at() const
{
    int64_t rest = te_pan_ < 0 ? std::max(te_last_pan_, te_sample_at_) : te_last_pan_;
    return te_last_pan_ >= 0 ? rest + 3 * te_t_ : -1;
}

bool RotPresenter::rested(int64_t now) const
{
    int64_t at = rest_at();
    return at >= 0 && now > at;
}

void RotPresenter::sync()
{
    note_work();
    pf_.unlocked = te_l_ < 0;
    if (te_pan_ < 0)
        return;
    int64_t now = clock_now();
    int64_t started = te_pan_ + kTeTMax + kTeEdge;
    int64_t d = fresh(now) ? due(te_pan_) : -1;
    int p = d >= 0 && amb(te_pan_) ? probe(l_after(te_pan_)) : 0;
    if (p > 0) {
        te_pan_ = -1;
        return;
    }
    now = clock_now();
    if (d >= 0 && d - kTeLead > now) {
        prof::Scope pw(prof::Wait);
        int64_t t0 = clock_now();
        clock_sleep(d - kTeLead);
        wait_ns_ += clock_now() - t0;
    }
    int64_t first = -1;
    for (;;) {
        int64_t s = spin();
        if (first < 0)
            first = spin_at_;
        if (s >= kSampleNs)
            break;
        bool past = d >= 0 && first >= d - kSampleNs;
        now = clock_now();
        if (d >= 0 && now >= d + kTeEdge) {
            pf_.missed = true;
            if (past && te_ok_ && spin_at_ >= d + kTeEdge)
                break;
        }
        if (spin_at_ >= started) {
            pf_.missed = true;
            if (d >= 0 && !past && p == 0)
                te_reset();
            break;
        }
        prof::Scope pw(prof::Wait);
        int64_t t0 = clock_now();
        clock_sleep(std::min(now + kTePoll, started));
        wait_ns_ += clock_now() - t0;
    }
    te_pan_ = -1;
}

void RotPresenter::late_sync(int64_t l, int64_t now)
{
    pf_.late_path++;
    if (now - l < kTeDMin)
        pf_.path_early++;
    int64_t start = l + te_t_ + kTeEdge - kTeDMin;
    if (spin() >= kSampleNs) {
        pf_.path_waited++;
    } else if (spin_at_ >= start) {
        pf_.path_quick++;
    } else if (te_pan_margin_ >= kTeMargin) {
        pf_.path_ontime++;
    } else {
        if (start > clock_now()) {
            prof::Scope pw(prof::Wait);
            int64_t t0 = clock_now();
            clock_sleep(start);
            wait_ns_ += clock_now() - t0;
        }
        if (spin() >= kSampleNs)
            pf_.path_started++;
        else
            pf_.path_none++;
    }
    pf_.late_path_ns += clock_now() - now;
}

void RotPresenter::rest_learn(int64_t l)
{
    int64_t span = l - rest_l_ - rest_x_ * rest_t_;
    int64_t t = te_rt_;
    int64_t k = (span + t / 2) / t;
    if (rest_x_ > 2 || k + rest_x_ < kTeKeep || k + rest_x_ > kTeRestKeep)
        return;
    int64_t v = span / k;
    if (v < kTeTMin || v > kTeTMax)
        return;
    rest_v_[rest_n_ % 3] = v;
    rest_n_ = rest_n_ == 5 ? 3 : rest_n_ + 1;
    int n = std::min(rest_n_, 3);
    if (n < 2)
        return;
    int64_t s[3] = {rest_v_[0], rest_v_[1], rest_v_[2]};
    std::sort(s, s + n);
    te_rt_ = s[(n - 1) / 2];
}

bool RotPresenter::acquire(bool cpu)
{
    pf_.unlocked = true;
    int64_t bound = te_pan_ + 2 * te_t_ + kTeDMax + kTeEdge;
    int64_t idle = -1, over = 0, other = -1;
    acq_polls_ = 0;
    acq_first_ = 0;
    acq_gap_ = 0;
    acq_over_ = 0;
    acq_cpu_ = -1;
    for (;;) {
        int64_t s = spin();
        if (acq_polls_++ == 0)
            acq_first_ = spin_at_ - te_pan_;
        if (idle >= 0 && spin_at_ - idle > acq_gap_) {
            acq_gap_ = spin_at_ - idle;
            acq_over_ = over;
            acq_cpu_ = other;
        }
        if (s >= kSampleNs && te_sync_l_ < std::max(idle, te_pan_) + kTeDMin - kTeEdge) {
            pf_.dropped++;
            te_l_ = -1;
            te_sync_l_ = -1;
            te_sample_at_ = -1;
        } else if (s >= kSampleNs) {
            te_ok_ = te_ok_ || (idle >= 0 && te_sync_l_ - idle - kTeDMin <= kTeConfirm);
            if (rest_l_ >= 0 && te_ok_)
                rest_learn(te_sync_l_);
            te_pan_ = -1;
            te_now_ = true;
            return true;
        }
        idle = spin_at_;
        int64_t now = clock_now();
        if (now >= bound)
            return false;
        prof::Scope pw(prof::Wait);
        int64_t c0 = cpu ? others_ns() : -1;
        int64_t t0 = clock_now(), to = std::min(now + kTePoll, bound);
        clock_sleep(to);
        int64_t t1 = clock_now();
        wait_ns_ += t1 - t0;
        over = t1 - to;
        other = cpu ? std::max<int64_t>(0, others_ns() - c0) : -1;
    }
}

void RotPresenter::wrote(int r0, int r1, Rect m)
{
    if (seam_.wrote && r1 > r0)
        seam_.wrote(seam_.ctx, r0, r1, m.x1 - m.x0);
}

bool RotPresenter::heavy() const { return px_ * kpx_ns_ / 1024 > kTeHeavyCopy; }

int64_t RotPresenter::early(Rect m, Rect asked) const
{
    int64_t box = (int64_t)(asked.y1 - asked.y0) * (asked.x1 - asked.x0) * kpx_ns_ / 1024;
    if (box > te_t_ - kTeDMax - kTeLightGap)
        return kTeWake - kTeLead - gate(kTeBand, 0);
    return heavy() ? kTeWake - kTeLead - start_gate(m, 0) : 0;
}

int64_t RotPresenter::gate(int row_end, int64_t l) const
{
    return l + kTeHeavyEdge - kTeDMin * (kMemH - row_end) / kMemH;
}

void RotPresenter::write(Rect m)
{
    int64_t a = clock_now();
    copy_tiles(dirty_, m, solid_);
    wrote(m.y0, m.y1, m);
    copy_ns_ = clock_now() - a;
    if (px_ >= 4096 && !seam_.wrote)
        kpx_ns_ += (copy_ns_ * 1024 / px_ - kpx_ns_) / 8;
}

int64_t RotPresenter::start_gate(Rect m, int64_t l) const
{
    int n[PanelTiles::kCols] = {};
    for (uint64_t r : dirty_.row)
        for (int c = 0; r && !solid_; c++, r >>= 1)
            n[c] += (int)(r & 1);
    constexpr int t = PanelTiles::kSide;
    int64_t s = INT64_MIN, cost = 0;
    for (int b0 = m.y0; b0 < m.y1;) {
        int b1 = std::min(m.y1, (b0 / kTeBand + 1) * kTeBand);
        s = std::max(s, gate(b1, l) - cost);
        int64_t px = solid_ ? (int64_t)(b1 - b0) * (m.x1 - m.x0) : 0;
        for (int r = b0; r < b1 && !solid_; r += t)
            px += n[(kMemH - r) / t - 1] * t * t;
        cost += px * kpx_ns_ / 1024 * 15 / 16;
        b0 = b1;
    }
    return s;
}

int64_t RotPresenter::wait_to(int64_t at)
{
    int64_t t0 = clock_now();
    if (t0 >= at)
        return 0;
    prof::Scope pw(prof::Wait);
    if (seam_.sleep_until)
        clock_sleep(at);
    else if (at - kTeWake > t0)
        clock_sleep(at - kTeWake);
    while (clock_now() < at) {
    }
    wait_ns_ += clock_now() - t0;
    return at - t0;
}

void RotPresenter::burst(Rect m)
{
    note_work();
    pf_.heavy = true;
    pf_.unlocked = te_l_ < 0;
    int64_t now = clock_now();
    int64_t l = te_pan_ >= 0 && fresh(now) ? due(te_pan_) : -1;
    if (l >= 0 && amb(te_pan_)) {
        if (probe(l_after(te_pan_)) > 0) {
            te_pan_ = -1;
            write(m);
            return;
        }
        now = clock_now();
    }
    if (l < 0 || now >= l + kTeEdge || !te_ok_) {
        if (te_pan_ >= 0 && (l < 0 || !te_ok_))
            sync();
        else if (l >= 0)
            late_sync(l, now);
        te_pan_ = -1;
        write(m);
        return;
    }
    wait_to(start_gate(m, l));
    bool sampled = false;
    int64_t band = (int64_t)kTeBand * (m.x1 - m.x0) * kpx_ns_ / 1024;
    int64_t stamp[kMemH / kTeBand + 2];
    int nb = 0;
    int b0 = m.y0;
    int64_t spent = 0;
    while (b0 < m.y1) {
        int b1 = std::min(m.y1, (b0 / kTeBand + 1) * kTeBand);
        if (int64_t w = sampled ? 0 : wait_to(gate(b1, l))) {
            pf_.gates++;
            pf_.gate_ns += w;
        }
        if (!sampled && clock_now() + band >= l - kTeLead) {
            int64_t sp = spin();
            sampled = true;
            if (sp >= kSampleNs)
                l = te_sync_l_;
            te_pan_ = -1;
        }
        if (sampled)
            b1 = m.y1;
        int64_t t = clock_now();
        for (int e = b0; e < b1; e = std::min(b1, (e / kTeBand + 1) * kTeBand))
            stamp[nb++] = t;
        Rect r{m.x0, b0, m.x1, b1};
        copy_tiles(dirty_, r, solid_);
        wrote(b0, b1, r);
        spent += clock_now() - t;
        b0 = b1;
    }
    copy_ns_ = spent;
    if (px_ >= 4096 && !seam_.wrote)
        kpx_ns_ += (spent * 1024 / px_ - kpx_ns_) / 8;
    if (!sampled)
        sync();
    for (int i = 0, r = m.y0; i < nb; i++) {
        int e = std::min(m.y1, (r / kTeBand + 1) * kTeBand);
        if (stamp[i] < l - kTeDMin * (kMemH - e) / kMemH)
            pf_.risky++;
        r = e;
    }
}

void RotPresenter::te_reset()
{
    te_l_ = -1;
    te_pan_ = -1;
    te_sync_l_ = -1;
    te_iv_.clear();
    te_strikes_ = 0;
    te_ok_ = false;
    te_grid_ = false;
}

void RotPresenter::begin_frame(int64_t now, int64_t target)
{
    pf_ = {};
    scope_ = true;
    if (pace_ != Pace::Te || fd_ < 0 || two_)
        return;
    if (rested(now)) {
        if (te_l_ >= 0) {
            rest_l_ = te_ok_ && te_grid_ ? te_l_ : -1;
            rest_t_ = te_t_;
            rest_x_ = pans_ - te_l_pans_;
        }
        te_reset();
        if (work_n_ > 0)
            te_first_ = false;
        home_next_ = false;
        work_n_ = 0;
    }
    if (te_last_pan_ >= 0 && now - te_last_pan_ > kTeAnim)
        te_logged_ = false;
    if (target > 0 && now >= target)
        pf_.wake_ns = now - target;
    frame_wake_ = work_n_ > 0 ? pf_.wake_ns : -1;
    frame_at_ = now;
}

int64_t RotPresenter::next_tick(int64_t now, int64_t fallback) const
{
    if (!te_on() || te_l_ < 0)
        return fallback;
    int64_t w = work_pred();
    if (rested(now)) {
        bool pr = te_first_ && home_next_;
        int64_t ww = pr ? kTeHomeW : w, g = pr ? kTeHomeG : wake_min(), lo = pr ? kTeHomeLo : work_min(),
                r = pr ? kTeHomeR : copy_min();
        if (!te_ok_ || (!pr && work_n_ == 0) || ww >= kTeWorkCap)
            return fallback;
        bool far = now - te_l_ > kTeKeep * te_t_;
        if (far && (now - te_l_ > kTeRestKeep * te_t_ || pans_ - te_l_pans_ > kTeFresh))
            return fallback;
        int64_t p = far ? te_rt_ : te_t_;
        int64_t c = kTeDMax + kTeEdge + kTeConfirm + kTeKeepEdge + kTeFirstWake;
        int64_t full = (int64_t)kMemH * kMemW * kpx_ns_ / 1024;
        int64_t l = far ? rest_after(now + ww + c) : l_after(now + ww + c);
        int64_t prev = l - p - kTeDMin + kTeGrid - kTeCreep + kTeKeepEdge;
        return l > now + ww + c + full && now + g + lo + r >= prev ? l - ww - c - full : fallback;
    }
    if (!fresh(now))
        return fallback;
    if (te_pan_ < 0 && std::exchange(te_now_, false))
        return now;
    const bool pan = te_pan_ >= 0 && !te_idle_;
    if (pan && amb(te_pan_))
        return std::max(l_after(te_pan_) - slack() - w - kTeLead, now);
    int64_t base = pan ? due(te_pan_) : l_after(now + w + kTeLead);
    if (pan)
        base -= early_;
    return std::max(base - w - kTeLead, now);
}

bool RotPresenter::take_pace(PaceFrame& f)
{
    if (pace_ != Pace::Te || two_)
        return false;
    f = pf_;
    pf_ = {};
    return true;
}

void RotPresenter::changed(const PanelTiles& t)
{
    changed_on_ = any_shown_ && takes_ == shown_takes_ + 1;
    changed_take_ = takes_;
    if (changed_on_)
        changed_ = t;
}

void RotPresenter::present(Rect dirty)
{
    presents_++;
    if (covers(dirty))
        fulls_++;
    Rect r = dirty.intersect(kScreen);
    if (std::exchange(changed_on_, false) && changed_take_ == takes_) {
        PanelTiles t;
        t.add(r);
        t.keep(changed_);
        dirty_.add(t);
        parts_ = true;
    } else {
        whole_ = whole_.unite(r);
    }
    asked_ = asked_.unite(r);
    shown_takes_ = takes_;
    any_shown_ = true;
    held_ = true;
    if (!scope_)
        post();
}

void RotPresenter::flip()
{
    frame_presents_ = presents_;
    presents_ = 0;
    scope_ = false;
    if (held_)
        post();
    else
        te_idle_ = true;
}

void RotPresenter::post()
{
    held_ = te_idle_ = false;
    Rect asked = std::exchange(asked_, Rect{}), box = std::exchange(whole_, Rect{});
    bool parts = std::exchange(parts_, false);
    if (parts || two_)
        dirty_.add(box);
    if (two_) {
        page_post();
        return;
    }
    if (parts)
        box = dirty_.bounds();
    Rect m = mem_rect(box);
    int64_t area = (int64_t)(m.y1 - m.y0) * (m.x1 - m.x0);
    px_ = parts ? tile_px(dirty_, m) : area;
    solid_ = px_ >= area - area / kTeSolid;
    if (solid_) {
        m = mem_rect(asked.intersect(box));
        dirty_ = {};
        px_ = (int64_t)(m.y1 - m.y0) * (m.x1 - m.x0);
    }
    if (!te_on()) {
        copy_tiles(dirty_, m, solid_);
        pan();
        return;
    }
    work_slot_ = -1;
    early_ = early(m, asked);
    bool burst_on = heavy();
    if (burst_on) {
        burst(m);
    } else {
        sync();
        write(m);
    }
    if (work_slot_ >= 0) {
        copy_[work_slot_] = copy_ns_;
        light_[work_slot_] = !burst_on;
    }
    synced_ = true;
    pan();
}

void RotPresenter::page_post()
{
    std::unique_lock<std::mutex> lk(mu_);
    int b = (flying_ >= 0 ? flying_ : shown_) ^ 1;
    lk.unlock();
    owed_[0].add(dirty_);
    owed_[1].add(dirty_);
    dirty_ = {};
    fb_ = {page_[b], kMemW};
    copy_tiles(owed_[b], mem_rect(owed_[b].bounds()), false);
    lk.lock();
    if (flying_ >= 0) {
        prof::Scope pw(prof::Wait);
        int64_t t0 = clock_now();
        cv_.wait(lk, [&] { return flying_ < 0; });
        wait_ns_ += clock_now() - t0;
    }
    flying_ = b;
    cv_.notify_all();
    pans_++;
}

void RotPresenter::sleep(bool on)
{
    flush();
    int v = on ? 1 : 0;
    if (fd_ >= 0 && io_(fd_, board::kernel().fb_sleep, &v))
        perror("funeos: fb sleep");
    te_reset();
    work_n_ = 0;
    rest_n_ = 0;
    rest_l_ = -1;
    te_first_ = true;
    frame_at_ = -1;
    synced_ = false;
    if (on)
        return;
    if (two_)
        page_post();
    else
        pan();
}

#endif

namespace {

bool rampage_on()
{
#if FD_DEVCTL
    const char* s = getenv("FD_RAMPAGE");
    return s && strcmp(s, "1") == 0;
#else
    return false;
#endif
}

}

PresenterT<R565, Rows>::PresenterT() = default;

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
    if (!present_mode(spec, mode_, kick_))
        return false;
#if FD_DEVCTL
    const char* d = getenv("FD_PAGE_FREE_US");
    free_delay_ns_ = d ? std::max(0L, atol(d)) * 1000 : 0;
#else
    free_delay_ns_ = 0;
#endif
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
        rampage_ = rampage_on();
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
    two_ = want_pages_ == Pages::Two || (want_pages_ == Pages::Auto && board::kFbFlip);
    publish_period();
    if (two_) {
        shown_ = var_.yoffset >= var_.yres ? 1 : 0;
        rampage_ = rampage_on();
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
    if (!two_)
        if (int f = set_thread_policy(SCHED_FIFO, kPanFifo))
            fprintf(stderr, "funeos: present thread fifo %d: %s\n", kPanFifo, strerror(f));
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
        step_.flip(t2, t1, vsync_period_ns_);
        publish_period();
        return;
    }
    pan_est_ns_ += (t2 - t1 - pan_est_ns_) / 8;
    if (write_ns >= 0)
        write_est_ns_ += (write_ns - write_est_ns_) / 8;
    publish_period();
}

int64_t PresenterT<R565, Rows>::next_tick(int64_t now, int64_t fallback) const
{
    std::lock_guard<std::mutex> lk(mu_);
    return step_.tick(now, fallback);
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
    if (int64_t call = std::exchange(show_call_ns_, 0); call && !dirty_.empty())
        rest_est_ns_ += (clk() - call - rest_est_ns_) / 8;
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
