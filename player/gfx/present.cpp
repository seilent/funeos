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

#include "../core/prof.h"

namespace fd {

std::atomic<uint32_t> g_present_check_fails{0};

namespace {

int sys_ioctl(int fd, unsigned long req, void* arg) { return ioctl(fd, req, arg); }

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

#ifndef FD_PIX16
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
    return std::string(m) + (kick_ ? "+kick" : "") + (fd_ < 0 ? " (memory)" : "");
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
    if (kick_ && fd_ >= 0) {
        io_(fd_, FBIOPAN_DISPLAY, &var_);
        pans_++;
    }
}

void PresenterT<X888, Rot>::present(Rect dirty)
{
    presents_++;
    if (mode_ != PresentMode::Direct)
        copy_rows(mem_rect(dirty));
    pan();
}

void PresenterT<X888, Rot>::sleep(bool on)
{
    int v = on ? 1 : 0;
    if (fd_ >= 0 && io_(fd_, kFbSleep, &v))
        perror("funeos: fb sleep");
    if (!on)
        pan();
}

void PresenterT<X888, Rot>::present_warp()
{
    presents_++;
    if (mode_ == PresentMode::Copy)
        copy_rows({0, 0, kMemW, kMemH});
    pan();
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
    if (two_) {
        shown_ = var_.yoffset >= var_.yres ? 1 : 0;
        rampage_ = env_on("FD_RAMPAGE");
        if (rampage_)
            rambuf_.assign((size_t)kPortraitW * kPortraitH, 0);
    } else {
        var_.yoffset = 0;
        back_.assign((size_t)kPortraitW * kPortraitH, 0);
    }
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
    pthread_sigmask(SIG_BLOCK, &all, nullptr);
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
            cv_.notify_all();
            lk.unlock();
            int64_t t0 = mono_ns();
            write_rows(r, first);
            write_ns = mono_ns() - t0;
            lk.lock();
        }
        phase_ = Phase::Panning;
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
        int64_t t1 = mono_ns();
        bool ok = io_(fd_, FBIOPAN_DISPLAY, &pan_var_) == 0;
        int64_t t2 = mono_ns();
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

void PresenterT<R565, Rows>::begin_full()
{
    if (!open_frame_)
        full_ = true;
}

void PresenterT<R565, Rows>::begin_cover(Rect r)
{
    if (!open_frame_)
        cover_ = cover_.unite(r.intersect(kScreen));
}

void PresenterT<R565, Rows>::present(Rect dirty)
{
    presents_++;
    dirty_ = dirty_.unite(dirty.intersect(kScreen));
}

void PresenterT<R565, Rows>::present_warp()
{
    presents_++;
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
    int64_t t0 = mono_ns(), t1 = t0;
    if (fd_ >= 0) {
        var_.yoffset = (unsigned)page * var_.yres;
        ok = io_(fd_, FBIOPAN_DISPLAY, &var_) == 0;
        t1 = mono_ns();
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
    if (fd_ >= 0) {
        if (done_.size() >= kDoneCap)
            done_.erase(done_.begin());
        done_.push_back({seq, write_ns, t1 - t0, t1, ok});
    }
    return ok;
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
        seq_++;
        if (!thread_) {
            prof::Scope pc(prof::Copy);
            int64_t t0 = mono_ns();
            write_rows(d, first_);
            pan_to(0, seq_, page_[0] ? mono_ns() - t0 : -1);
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
