#include "darkrest.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <unistd.h>

#include "../core/log.h"
#include "../core/logevent.h"
#include "../lib/util.h"

namespace fd {

namespace {

uint64_t hz(const std::string& path) { return strtoull(read_small(path).c_str(), nullptr, 10); }

uint64_t highest(const std::string& path)
{
    std::string s = read_small(path);
    uint64_t top = 0;
    for (const char* p = s.c_str(); *p;) {
        char* end = nullptr;
        uint64_t v = strtoull(p, &end, 10);
        if (end == p)
            break;
        top = std::max(top, v);
        p = end;
    }
    return top;
}

int64_t clock_ms()
{
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return int64_t(t.tv_sec) * 1000 + t.tv_nsec / 1000000;
}

unsigned long long mhz(uint64_t v) { return v / 1000000; }

}

DarkRest::Wrote DarkRest::put(uint64_t v, uint64_t& back, int& err)
{
    char b[24];
    int n = snprintf(b, sizeof b, "%llu\n", (unsigned long long)v);
    errno = 0;
    int fd = ::open(max_.c_str(), O_WRONLY | O_CLOEXEC);
    err = fd < 0 ? errno ? errno : EIO : 0;
    if (fd >= 0) {
        errno = 0;
        if (::write(fd, b, (size_t)n) != n)
            err = errno ? errno : EIO;
        ::close(fd);
    }
    back = hz(max_);
    return err ? Wrote::Refused : back == v ? Wrote::Ok : Wrote::Unmoved;
}

bool DarkRest::open(const char* node, uint64_t low)
{
    std::string dir = node;
    max_ = dir + "/max_freq";
    cur_ = dir + "/cur_freq";
    low_ = low;
    top_ = highest(dir + "/available_frequencies");
    uint64_t found = hz(max_);
    if (top_ <= low_ || !found) {
        fprintf(stderr, "funeos: memory clock: %s reads a highest step of %llu and a limit of %llu, left alone\n", node,
                (unsigned long long)top_, (unsigned long long)found);
        max_.clear();
        return false;
    }
    log_event("funeos: memory clock %llu MHz with the screen off, limit found %llu, highest %llu\n", mhz(low_),
              (unsigned long long)found, (unsigned long long)top_);
    down_ = found != top_;
    if (down_)
        up("the start");
    return true;
}

void DarkRest::down()
{
    asked_ = down_ = true;
    due_ = -1;
    int64_t t = clock_ms();
    uint64_t back = 0;
    int err = 0;
    Wrote w = put(low_, back, err);
    uint64_t cur = hz(cur_);
    if (w == Wrote::Ok && cur == low_) {
        log_event("funeos: memory clock down to %llu MHz, screen off, took %lld ms\n", mhz(low_),
                  (long long)(clock_ms() - t));
        return;
    }
    fprintf(stderr, "funeos: memory clock: %llu to %s: %s, it reads %llu, the clock %llu\n", (unsigned long long)low_,
            max_.c_str(), w == Wrote::Refused ? strerror(err) : "taken but not done", (unsigned long long)back,
            (unsigned long long)cur);
    tried_ = true;
    up("a failed step down");
}

void DarkRest::up(const char* why)
{
    due_ = -1;
    asked_ = false;
    if (max_.empty() || !down_)
        return;
    int64_t t = clock_ms();
    uint64_t back = 0;
    int err = 0;
    Wrote w = put(top_, back, err);
    down_ = w != Wrote::Ok;
    if (down_)
        fprintf(stderr, "funeos: memory clock: %llu to %s for %s: %s, it reads %llu\n", (unsigned long long)top_,
                max_.c_str(), why, w == Wrote::Refused ? strerror(err) : "taken but not done",
                (unsigned long long)back);
    else
        log_event("funeos: memory clock up for %s, limit %llu, clock %llu MHz, took %lld ms\n", why, mhz(back),
                  mhz(hz(cur_)), (long long)(clock_ms() - t));
}

void DarkRest::start()
{
    heavy_ = false;
    up("a start");
}

void DarkRest::wake()
{
    owed_ = down_;
    up("the screen");
}

void DarkRest::lit()
{
    if (!owed_)
        return;
    owed_ = false;
    if (hz(cur_) > low_)
        return;
    uint64_t back = 0;
    int err = 0;
    Wrote w = put(top_, back, err);
    uint64_t cur = hz(cur_);
    down_ = w != Wrote::Ok || cur <= low_;
    const char* end = w == Wrote::Refused ? strerror(err) : cur > low_ ? "up" : "not up";
    fprintf(stderr, "funeos: memory clock: %llu MHz at the first frame, written again: %s, limit %llu, clock %llu\n",
            mhz(low_), end, (unsigned long long)back, (unsigned long long)cur);
}

void DarkRest::tick(int64_t now, const DarkFacts& f)
{
    if (max_.empty())
        return;
    if (f.load != load_seen_) {
        load_seen_ = f.load;
        unsigned pct = f.load & 0xffff;
        log_info("funeos: decode load %u %% of a fill, key %u, memory clock %s\n", pct, f.key, down_ ? "low" : "up");
        if (down_ && pct > board::kDarkLoadPct) {
            heavy_ = true;
            heavy_key_ = f.key;
            log_event("funeos: memory clock: the last fill needed %u %% of its playing time\n", pct);
        }
    }
    if (heavy_ && f.key && f.key != heavy_key_)
        heavy_ = false;
    if (!f.dark)
        tried_ = false;
    const char* hold = !f.dark ? "the screen" : f.hold ? f.hold : heavy_ && f.plays ? "the decode load" : nullptr;
    if (hold) {
        due_ = -1;
        if (asked_)
            up(hold);
        return;
    }
    if (asked_ || tried_)
        return;
    if (due_ < 0)
        due_ = now + board::kDarkRestMs;
    else if (now >= due_)
        down();
}

}
