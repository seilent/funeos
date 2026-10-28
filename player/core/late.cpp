#include "late.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <sys/inotify.h>
#include <unistd.h>

namespace fd {

namespace {

constexpr const char* kLate = "funeos.late";

}

void LateGate::start(const std::string& run_dir, bool staged, int64_t wait_ms)
{
    close();
    dir_ = run_dir;
    staged_ = staged;
    wait_ms_ = wait_ms;
    late_ = radios_ = false;
    home_ = -1;
    poll_at_ = 0;
    if (!staged_)
        return;
    fd_ = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (fd_ >= 0 && inotify_add_watch(fd_, dir_.c_str(), IN_CREATE | IN_MOVED_TO) < 0)
        close();
    check();
}

void LateGate::check()
{
    FILE* f = fopen((dir_ + "/" + kLate).c_str(), "r");
    if (!f)
        return;
    bool waits = false;
    char line[128];
    while (fgets(line, sizeof line, f))
        waits = waits || strncmp(line, "wait ", 5) == 0;
    fclose(f);
    if (waits)
        return;
    late_ = true;
    close();
}

void LateGate::read()
{
    if (fd_ < 0)
        return;
    alignas(inotify_event) char buf[4096];
    bool seen = false;
    for (;;) {
        ssize_t n = ::read(fd_, buf, sizeof buf);
        if (n <= 0)
            break;
        for (ssize_t i = 0; i < n;) {
            const inotify_event* e = reinterpret_cast<const inotify_event*>(buf + i);
            seen = seen || (e->mask & IN_Q_OVERFLOW) || (e->len && strcmp(e->name, kLate) == 0);
            i += (ssize_t)sizeof(inotify_event) + e->len;
        }
    }
    if (seen)
        check();
}

void LateGate::home(int64_t now)
{
    if (home_ < 0)
        home_ = now;
}

bool LateGate::radios(int64_t now)
{
    if (radios_ || home_ < 0)
        return false;
    if (staged_ && !late_ && fd_ < 0 && now >= poll_at_) {
        check();
        poll_at_ = now + kLatePollMs;
    }
    if (staged_ && !late_) {
        if (now < home_ + wait_ms_)
            return false;
        fprintf(stderr, "funeos: late stage not done after %lld ms\n", (long long)(now - home_));
    }
    radios_ = true;
    return true;
}

int64_t LateGate::next_at() const
{
    if (radios_ || home_ < 0 || !staged_ || late_)
        return -1;
    return fd_ < 0 ? std::min(home_ + wait_ms_, poll_at_) : home_ + wait_ms_;
}

void LateGate::close()
{
    if (fd_ >= 0)
        ::close(fd_);
    fd_ = -1;
}

}
