#include "gpufloor.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <unistd.h>

#include "../core/crash.h"
#include "../core/log.h"
#include "../lib/util.h"

namespace fd {

namespace {

char g_path[256];
char g_rest[24];
size_t g_rest_n = 0;
std::atomic<bool> g_held{false}, g_busy{false};

void fault_release()
{
    if (!g_held.load() || g_busy.load())
        return;
    int fd = ::open(g_path, O_WRONLY | O_CLOEXEC);
    if (fd < 0)
        return;
    crash::write_all(fd, g_rest, g_rest_n);
    ::close(fd);
}

bool hz(const std::string& path, uint64_t& v)
{
    std::string s = trim(read_small(path));
    if (s.empty() || s.find_first_not_of("0123456789") != std::string::npos)
        return false;
    v = strtoull(s.c_str(), nullptr, 10);
    return true;
}

bool lowest(const std::string& path, uint64_t& v)
{
    std::string s = read_small(path);
    bool any = false;
    for (size_t a = s.find_first_of("0123456789"); a != std::string::npos;
         a = s.find_first_of("0123456789", s.find_first_not_of("0123456789", a))) {
        uint64_t f = strtoull(s.c_str() + a, nullptr, 10);
        if (!any || f < v)
            v = f;
        any = true;
    }
    return any;
}

int put(const std::string& path, uint64_t v)
{
    char b[24];
    int n = snprintf(b, sizeof b, "%llu\n", (unsigned long long)v);
    errno = 0;
    int fd = ::open(path.c_str(), O_WRONLY | O_CLOEXEC);
    if (fd < 0)
        return errno ? errno : EIO;
    errno = 0;
    int err = ::write(fd, b, (size_t)n) == n ? 0 : errno ? errno : EIO;
    if (::close(fd) != 0 && !err)
        err = errno ? errno : EIO;
    return err;
}

}

GpuFloor::~GpuFloor() { stop(last_); }

bool GpuFloor::open(const char* node, uint64_t floor, uint64_t rest, uint64_t easy)
{
    std::string dir = node, path = dir + "/min_freq";
    if (access(path.c_str(), W_OK) != 0) {
        fprintf(stderr, "funeos: gpu floor: %s: %s, no floor\n", path.c_str(), strerror(errno));
        return false;
    }
    uint64_t found = rest, low = rest;
    bool got = hz(path, found), listed = lowest(dir + "/available_frequencies", low);
    floor_ = floor;
    easy_hz_ = easy;
    rest_ = std::min(found, low);
    on_ = gone_ = false;
    since_ = -1;
    s_ = std::make_shared<Shared>();
    s_->path = path;
    clock_ = dir + "/target_freq";
    s_->hz[0] = rest_;
    s_->hz[1] = floor_;
    s_->hz[2] = easy_hz_;
    s_->written = got && found == rest_ ? 0 : -1;
    g_rest_n = (size_t)snprintf(g_rest, sizeof g_rest, "%llu\n", (unsigned long long)rest_);
    if (snprintf(g_path, sizeof g_path, "%s", path.c_str()) < (int)sizeof g_path)
        crash::at_fault(fault_release);
    th_ = std::thread(run, s_);
    log_info("funeos: gpu floor %llu while a motion runs, release %llu, min_freq %s, lowest %s\n",
             (unsigned long long)floor_, (unsigned long long)rest_, got ? std::to_string(found).c_str() : "unread",
             listed ? std::to_string(low).c_str() : "unread");
    return true;
}

void GpuFloor::post(int v, int64_t now)
{
    std::lock_guard<std::mutex> l(s_->mu);
    s_->want = v;
    if (s_->want != s_->written && since_ < 0)
        since_ = now;
    s_->cv.notify_all();
}

bool GpuFloor::late(int64_t now)
{
    std::lock_guard<std::mutex> l(s_->mu);
    if (s_->failed) {
        gone_ = true;
        return true;
    }
    if (s_->want == s_->written) {
        since_ = -1;
        return false;
    }
    if (since_ < 0)
        since_ = now;
    if (now - since_ < kFloorBoundMs)
        return false;
    fprintf(stderr, "funeos: gpu floor: write %llu to %s not back after %d ms, no floor\n",
            (unsigned long long)s_->hz[s_->want], s_->path.c_str(), kFloorBoundMs);
    s_->want = 0;
    s_->cv.notify_all();
    gone_ = true;
    return true;
}

void GpuFloor::unease()
{
    easy_ = false;
    easy_from_ = -1;
    easy_n_ = slow_n_ = 0;
}

void GpuFloor::took(int64_t now, int64_t gpu_ns)
{
    if (!easy_hz_ || !drift_ || gpu_ns < 0)
        return;
    if (easy_) {
        slow_n_ = gpu_ns > kEasySlowNs ? slow_n_ + 1 : 0;
        if (slow_n_ >= kEasySlow || gpu_ns > kEasyEndNs)
            unease();
        return;
    }
    if (gpu_ns > kEasyNs) {
        unease();
        return;
    }
    if (easy_from_ < 0)
        easy_from_ = now;
    easy_ = ++easy_n_ >= kEasyFrames && now - easy_from_ >= kEasySpanMs;
}

void GpuFloor::tick(int64_t now, const char* motion, bool drift)
{
    if (!s_ || gone_ || late(now))
        return;
    if (motion) {
        last_ = now;
        drift_ = drift;
        if (!drift)
            unease();
        int level = easy_ ? 2 : 1;
        if (on_ && level == level_)
            return;
        if (on_) {
            log_info("funeos: gpu floor %llu for %s at %lld ms\n",
                     (unsigned long long)(level == 2 ? easy_hz_ : floor_), motion, (long long)now);
        } else {
            first_ = now;
            motion_ = motion;
        }
        on_ = true;
        level_ = level;
        post(level, now);
        return;
    }
    if (on_ && now - last_ >= kBoostIdleMs)
        off(now);
}

void GpuFloor::off(int64_t now)
{
    uint64_t held = level_ == 2 ? easy_hz_ : floor_;
    on_ = drift_ = false;
    level_ = 0;
    unease();
    post(0, now);
    log_info("funeos: gpu floor %llu for %s from the frame at %lld ms to the frame at %lld ms, released at %lld ms "
             "to %llu\n",
             (unsigned long long)held, motion_, (long long)first_, (long long)last_, (long long)now,
             (unsigned long long)rest_);
}

int64_t GpuFloor::next_at() const
{
    if (!s_ || gone_)
        return -1;
    int64_t t = on_ ? last_ + kBoostIdleMs : -1;
    std::lock_guard<std::mutex> l(s_->mu);
    if (s_->want != s_->written && since_ >= 0 && (t < 0 || since_ + kFloorBoundMs < t))
        t = since_ + kFloorBoundMs;
    return t;
}

int GpuFloor::clock_mhz() const
{
    uint64_t v = 0;
    return !clock_.empty() && hz(clock_, v) ? (int)(v / 1000000) : -1;
}

void GpuFloor::stop(int64_t now)
{
    if (!s_)
        return;
    if (on_ && !gone_)
        off(now);
    on_ = false;
    bool done;
    {
        std::unique_lock<std::mutex> l(s_->mu);
        s_->want = 0;
        s_->cv.notify_all();
        done = s_->cv.wait_for(l, std::chrono::milliseconds(gone_ ? 0 : kFloorBoundMs),
                               [this] { return s_->written == 0 || s_->failed; });
        done = done && !s_->busy;
        s_->quit = true;
        s_->cv.notify_all();
    }
    if (done)
        th_.join();
    else
        th_.detach();
    s_.reset();
}

void GpuFloor::run(std::shared_ptr<Shared> s)
{
    std::unique_lock<std::mutex> l(s->mu);
    for (;;) {
        s->cv.wait(l, [&s] { return s->quit || s->want != s->written; });
        if (s->want == s->written)
            break;
        int v = s->want;
        s->busy = true;
        l.unlock();
        g_busy.store(true);
        if (v)
            g_held.store(true);
        int err = put(s->path, s->hz[v]);
        g_busy.store(false);
        l.lock();
        s->busy = false;
        if (!err) {
            s->written = v;
            if (!v)
                g_held.store(false);
            s->cv.notify_all();
            continue;
        }
        if (v)
            g_held.store(false);
        fprintf(stderr, "funeos: gpu floor: write %llu to %s: %s, no floor\n", (unsigned long long)s->hz[v],
                s->path.c_str(), strerror(err));
        s->failed = true;
        s->cv.notify_all();
        break;
    }
}

}
