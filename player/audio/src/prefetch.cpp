#include "prefetch.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <fcntl.h>
#include <map>
#include <mutex>
#include <pthread.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <thread>
#include <time.h>
#include <unistd.h>
#include <utility>
#include <vector>

#include "../../core/memledger.h"
#include "../../core/monocond.h"
#include "source.h"

namespace fa::prefetch {

namespace {

using Key = std::pair<const void*, int>;

struct File {
    std::string path;
    uint64_t id = 0;
    int64_t size = 0, pos = 0, hi = 0, origin = 0, target = 0, opened_ms = 0;
    bool planned = false, failed = false;
};

struct State {
    std::mutex mu;
    fd::MonoCond cv;
    std::map<Key, File> files;
    Options o;
    bool off = false, started = false, quit = false;
    std::thread worker;
    uint64_t next_id = 1;
    std::atomic<int> fds{0};
    std::atomic<pid_t> tid{0};
    std::atomic<uint64_t> bursts{0}, bytes{0};
};

State& st()
{
    static State* s = new State;
    return *s;
}

int64_t now_ms()
{
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

int64_t from_of(const File& f) { return std::max(f.hi, f.pos); }

void plan(State& s, File& f, int64_t avail)
{
    int64_t n = (int64_t)s.files.size();
    int64_t w = std::min<int64_t>((int64_t)fd::board::kMem.prefetch, avail / (4 * std::max<int64_t>(1, n)));
    if (f.planned && (from_of(f) < f.target || f.target >= f.size || f.pos < f.origin + w / 2))
        return;
    f.planned = true;
    f.origin = f.pos;
    f.target = w > 0 ? std::min(f.size, f.pos + w) : f.pos;
    if (from_of(f) < f.target) {
        s.bursts++;
        fd::mem::count(fd::mem::Count::Bursts);
    }
}

bool due(const State& s, const File& f, int64_t now)
{
    return !f.failed && (!f.planned || from_of(f) < f.target) && (s.off || now >= f.opened_ms + s.o.start_ms);
}

void run()
{
    State& s = st();
    pid_t me = (pid_t)syscall(SYS_gettid);
    s.tid = me;
    setpriority(PRIO_PROCESS, (id_t)me, 10);
    std::vector<uint8_t> buf(kChunk);
    int fd = -1;
    Key cur{nullptr, 0};
    uint64_t cur_id = 0;
    int64_t paced = 0;
    std::unique_lock<std::mutex> l(s.mu);
    for (;;) {
        if (s.quit)
            break;
        int64_t now = now_ms(), wake = -1, avail = -1;
        File* pick = nullptr;
        Key pk{nullptr, 0};
        for (int slot = 0; slot < 2; slot++)
            for (auto& it : s.files) {
                File& f = it.second;
                if (it.first.second != slot || f.failed)
                    continue;
                if (!s.off && now < f.opened_ms + s.o.start_ms) {
                    int64_t at = f.opened_ms + s.o.start_ms;
                    wake = wake < 0 ? at : std::min(wake, at);
                    continue;
                }
                if (avail < 0) {
                    long kb = fd::mem::available_kb(s.o.meminfo.c_str());
                    avail = kb > 0 ? (int64_t)kb * 1024 : 0;
                }
                plan(s, f, avail);
                if (from_of(f) >= f.target)
                    continue;
                int64_t at = s.off ? 0 : paced;
                if (at > now) {
                    wake = wake < 0 ? at : std::min(wake, at);
                    continue;
                }
                if (!pick || (pk.second == slot && f.id < pick->id)) {
                    pick = &f;
                    pk = it.first;
                }
            }
        if (fd >= 0 && (!pick || pk != cur || pick->id != cur_id)) {
            close(fd);
            fd = -1;
            s.fds--;
            s.cv.notify_all();
        }
        if (!pick) {
            if (wake < 0)
                s.cv.wait(l);
            else
                s.cv.wait_for(l, std::chrono::milliseconds(std::max<int64_t>(1, wake - now)));
            continue;
        }
        uint64_t id = pick->id;
        int64_t from = from_of(*pick);
        size_t n = (size_t)std::min<int64_t>((int64_t)kChunk, pick->target - from);
        if (fd < 0) {
            std::string path = pick->path;
            s.fds++;
            l.unlock();
            fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
            l.lock();
            cur = pk;
            cur_id = id;
            if (fd < 0) {
                s.fds--;
                s.cv.notify_all();
                auto it = s.files.find(cur);
                if (it != s.files.end() && it->second.id == id)
                    it->second.failed = true;
                continue;
            }
            auto it = s.files.find(cur);
            if (it == s.files.end() || it->second.id != id)
                continue;
        }
        l.unlock();
        ssize_t r;
        do {
            r = s.o.pread ? s.o.pread(fd, buf.data(), n, (off_t)from) : music_pread(fd, buf.data(), n, (off_t)from);
        } while (r < 0 && errno == EINTR);
        l.lock();
        auto it = s.files.find(cur);
        if (it == s.files.end() || it->second.id != id)
            continue;
        File& f = it->second;
        if (r <= 0) {
            f.failed = true;
            continue;
        }
        f.hi = std::max(f.hi, from + (int64_t)r);
        s.bytes += (uint64_t)r;
        fd::mem::count(fd::mem::Count::BurstBytes, (size_t)r);
        paced = s.off ? 0 : now_ms() + s.o.pace_ms;
    }
    if (fd >= 0) {
        close(fd);
        s.fds--;
        s.cv.notify_all();
    }
    s.tid = 0;
}

}

void set_options(const Options& o)
{
    State& s = st();
    std::lock_guard<std::mutex> l(s.mu);
    s.o = o;
    s.cv.notify_all();
}

void opened(const void* ra, int slot, const std::string& path)
{
    struct stat sb;
    if (stat(path.c_str(), &sb) != 0 || !S_ISREG(sb.st_mode))
        return;
    State& s = st();
    std::unique_lock<std::mutex> l(s.mu);
    s.cv.wait(l, [&] { return !s.quit; });
    File f;
    f.path = path;
    f.id = s.next_id++;
    f.size = (int64_t)sb.st_size;
    f.opened_ms = now_ms();
    s.files[{ra, slot}] = f;
    if (!s.started) {
        s.started = true;
        s.worker = std::thread(run);
        pthread_setname_np(s.worker.native_handle(), "fd-prefetch");
    }
    s.cv.notify_all();
}

void stop()
{
    State& s = st();
    std::unique_lock<std::mutex> l(s.mu);
    if (!s.started || s.quit)
        return;
    s.quit = true;
    s.cv.notify_all();
    std::thread t = std::move(s.worker);
    l.unlock();
    t.join();
    l.lock();
    s.quit = false;
    s.started = false;
    s.cv.notify_all();
}

void closed(const void* ra, int slot)
{
    State& s = st();
    std::lock_guard<std::mutex> l(s.mu);
    if (!s.files.erase({ra, slot}))
        return;
    s.cv.notify_all();
}

void rotated(const void* ra)
{
    State& s = st();
    std::lock_guard<std::mutex> l(s.mu);
    s.files.erase({ra, 0});
    auto it = s.files.find({ra, 1});
    if (it != s.files.end()) {
        File f = it->second;
        s.files.erase(it);
        s.files[{ra, 0}] = f;
    }
    s.cv.notify_all();
}

void reading(const void* ra, int slot, int64_t pos)
{
    State& s = st();
    std::lock_guard<std::mutex> l(s.mu);
    auto it = s.files.find({ra, slot});
    if (it == s.files.end())
        return;
    File& f = it->second;
    f.pos = pos;
    if (f.planned && from_of(f) >= f.target && f.target < f.size)
        s.cv.notify_all();
}

void screen_off(bool off)
{
    State& s = st();
    std::lock_guard<std::mutex> l(s.mu);
    s.off = off;
    s.cv.notify_all();
}

bool busy()
{
    State& s = st();
    std::lock_guard<std::mutex> l(s.mu);
    if (s.fds.load() > 0)
        return true;
    int64_t now = now_ms();
    for (const auto& it : s.files)
        if (due(s, it.second, now))
            return true;
    return false;
}

int open_fds() { return st().fds.load(); }

pid_t tid() { return st().tid.load(); }

uint64_t bursts() { return st().bursts.load(); }

uint64_t bytes() { return st().bytes.load(); }

}
