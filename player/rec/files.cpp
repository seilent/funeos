#include "files.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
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
