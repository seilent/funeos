#include "files.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <mutex>
#include <system_error>
#include <sys/eventfd.h>
#include <sys/statvfs.h>
#include <thread>
#include <unistd.h>
#include <vector>

#include "../lib/util.h"
#include "state.h"

namespace fd::rec {

struct MiscRead::Shared {
    std::mutex mu;
    bool out = false, done = false;
    std::vector<uint8_t> blk;
    ssize_t n = -1;
    int err = 0;
    int efd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    ~Shared()
    {
        if (efd >= 0)
            ::close(efd);
    }
};

MiscRead::MiscRead() : s_(std::make_shared<Shared>()) {}

bool MiscRead::start(const std::string& path, int flags)
{
    {
        std::lock_guard<std::mutex> lk(s_->mu);
        if (s_->out)
            return false;
        s_->out = true;
        s_->done = false;
    }
    std::shared_ptr<Shared> s = s_;
    try {
        std::thread([s, path, flags] {
            std::vector<uint8_t> blk;
            ssize_t n = -1;
            int err = 0;
            void* buf = nullptr;
            int fd = ::open(path.c_str(), flags);
            if (fd < 0) {
                err = errno;
            } else if (posix_memalign(&buf, kMiscRead, kMiscRead) == 0) {
                do
                    n = pread(fd, buf, kMiscRead, 0);
                while (n < 0 && errno == EINTR);
                if (n < 0)
                    err = errno;
                if (n > 0)
                    blk.assign((const uint8_t*)buf, (const uint8_t*)buf + n);
            } else {
                err = ENOMEM;
            }
            if (fd >= 0)
                ::close(fd);
            free(buf);
            {
                std::lock_guard<std::mutex> lk(s->mu);
                s->blk = std::move(blk);
                s->n = n;
                s->err = err;
                s->done = true;
            }
            uint64_t one = 1;
            ssize_t w = ::write(s->efd, &one, sizeof one);
            (void)w;
        }).detach();
    } catch (const std::system_error&) {
        std::lock_guard<std::mutex> lk(s_->mu);
        s_->out = false;
        return false;
    }
    return true;
}

bool MiscRead::busy() const
{
    std::lock_guard<std::mutex> lk(s_->mu);
    return s_->out;
}

bool MiscRead::take(std::vector<uint8_t>& blk, ssize_t& n, int& err)
{
    std::lock_guard<std::mutex> lk(s_->mu);
    if (!s_->out || !s_->done)
        return false;
    blk = std::move(s_->blk);
    n = s_->n;
    err = s_->err;
    s_->out = s_->done = false;
    return true;
}

int MiscRead::event_fd() const { return s_->efd; }

bool Beat::beat()
{
    std::string s = std::to_string(++n_) + "\n";
    return write_atomic(dir_ + "/beat", s.data(), s.size(), dir_ + "/beat.new");
}

bool write_state(const std::string& dir, const std::string& line)
{
    std::string s = line + "\n";
    return write_atomic(dir + "/state", s.data(), s.size(), dir + "/state.new");
}

int read_int(const std::string& path, int fallback)
{
    int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return fallback;
    char b[32];
    ssize_t n = ::read(fd, b, sizeof b - 1);
    ::close(fd);
    if (n <= 0)
        return fallback;
    b[n] = 0;
    char* end = nullptr;
    long v = strtol(b, &end, 10);
    return end == b ? fallback : (int)v;
}

int Light::write()
{
    std::string dir = dir_of(path_);
    int now = read_int(path_, 0), max = read_int(dir + "/max_brightness", board::kBacklightMax);
    int v = now > 0 ? now : max * 2 / 5;
    std::string s = std::to_string(v) + "\n";
    int fd = ::open(path_.c_str(), O_WRONLY | O_TRUNC | O_CLOEXEC);
    bool ok = fd >= 0 && ::write(fd, s.data(), s.size()) == (ssize_t)s.size();
    if (fd >= 0)
        ::close(fd);
    printf("pbrec: backlight %s %s %d of %d, was %d\n", path_.c_str(), ok ? "wrote" : "could not write", v, max, now);
    return ok ? v : -1;
}

bool Light::set(int v)
{
    std::string s = std::to_string(v) + "\n";
    int fd = ::open(path_.c_str(), O_WRONLY | O_TRUNC | O_CLOEXEC);
    bool ok = fd >= 0 && ::write(fd, s.data(), s.size()) == (ssize_t)s.size();
    if (fd >= 0)
        ::close(fd);
    printf("pbrec: backlight %s %s %d\n", path_.c_str(), ok ? "set" : "could not set", v);
    return ok;
}

bool Light::lit(int& now, int& actual) const
{
    now = read_int(path_, 0);
    actual = read_int(dir_of(path_) + "/actual_brightness", -1);
    return now > 0 && actual != 0;
}

namespace {

cpu_set_t g_kept;
bool g_kept_ok = false;

uint64_t cpu_mask(const std::string& s)
{
    uint64_t m = 0;
    size_t i = 0;
    auto num = [&] {
        int v = 0;
        while (i < s.size() && s[i] >= '0' && s[i] <= '9')
            v = v * 10 + (s[i++] - '0');
        return v;
    };
    while (i < s.size()) {
        if (s[i] < '0' || s[i] > '9') {
            i++;
            continue;
        }
        int a = num(), b = a;
        if (i < s.size() && s[i] == '-') {
            i++;
            b = num();
        }
        for (int c = a; c <= b && c < 64; c++)
            m |= 1ull << c;
    }
    return m;
}

std::string cpu_ranges(uint64_t m)
{
    std::string out;
    for (int c = 0; c < 64; c++) {
        if (!(m >> c & 1))
            continue;
        int e = c;
        while (e + 1 < 64 && (m >> (e + 1) & 1))
            e++;
        out += (out.empty() ? "" : ",") + std::to_string(c) + (e > c ? "-" + std::to_string(e) : "");
        c = e;
    }
    return out;
}

}

std::string pin_cpus(const std::string& sys, const std::function<int(const cpu_set_t&)>& set)
{
    struct Policy {
        int n;
        long khz;
        uint64_t cpus;
    };
    std::string cpu = sys + "/devices/system/cpu/";
    CPU_ZERO(&g_kept);
    g_kept_ok = sched_getaffinity(0, sizeof g_kept, &g_kept) == 0;
    uint64_t online = cpu_mask(slurp(cpu + "online", 256));
    if (!online)
        return "pbrec: cpus unpinned (cpu/online unreadable)";
    std::vector<Policy> pols;
    if (DIR* d = opendir((cpu + "cpufreq").c_str())) {
        while (dirent* e = readdir(d)) {
            if (strncmp(e->d_name, "policy", 6) != 0)
                continue;
            std::string p = cpu + "cpufreq/" + e->d_name + "/";
            long khz = atol(slurp(p + "cpuinfo_max_freq", 64).c_str());
            uint64_t cpus = cpu_mask(slurp(p + "related_cpus", 256));
            if (khz > 0 && cpus)
                pols.push_back({atoi(e->d_name + 6), khz, cpus});
        }
        closedir(d);
    }
    if (pols.empty())
        return "pbrec: cpus unpinned (no cpufreq policy)";
    std::sort(pols.begin(), pols.end(),
              [](const Policy& a, const Policy& b) { return a.khz != b.khz ? a.khz > b.khz : a.n < b.n; });
    std::string off;
    for (const Policy& p : pols) {
        uint64_t m = p.cpus & online;
        if (!m) {
            off += "policy" + std::to_string(p.n) + " offline, ";
            continue;
        }
        cpu_set_t s;
        CPU_ZERO(&s);
        for (int c = 0; c < 64; c++)
            if (m >> c & 1)
                CPU_SET(c, &s);
        if (set(s) != 0)
            return std::string("pbrec: cpus unpinned (sched_setaffinity ") + strerror(errno) + ")";
        return "pbrec: cpus " + cpu_ranges(m) + " (" + off + "policy" + std::to_string(p.n) + " " +
               std::to_string(p.khz) + " kHz)";
    }
    return "pbrec: cpus unpinned (no policy has an online cpu)";
}

void child_cpus()
{
    if (g_kept_ok)
        sched_setaffinity(0, sizeof g_kept, &g_kept);
}

int64_t dir_avail(const std::string& dir)
{
    struct statvfs st{};
    return statvfs(dir.c_str(), &st) == 0 ? (int64_t)st.f_bavail * (int64_t)st.f_frsize : -1;
}

bool dump_frame(Presenter& p, const std::string& dir, int64_t avail)
{
    size_t bytes = (size_t)kPortraitW * kPortraitH * sizeof(Pix);
    if (avail < 0) {
        printf("pbrec: frame dump not written: no free space read for %s\n", dir.c_str());
        return false;
    }
    if (avail < (int64_t)bytes + (1 << 20)) {
        printf("pbrec: frame dump not written: %lld bytes free\n", (long long)avail);
        return false;
    }
    Surface s = p.screen();
    std::vector<Pix> rows((size_t)kPortraitW * kPortraitH);
    for (int y = 0; y < kPortraitH; y++)
        std::copy_n(s.row(y), kPortraitW, rows.data() + (size_t)y * kPortraitW);
    bool ok = write_atomic(dir + "/funeos.fb", rows.data(), bytes, "", 0600);
    printf("pbrec: frame dump %s\n", ok ? "written" : "not written");
    return ok;
}

}
