#pragma once
#include <atomic>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <fcntl.h>
#include <mutex>
#include <poll.h>
#include <sys/random.h>
#include <unistd.h>

#include "../board/board.h"

namespace fd {

inline std::atomic<bool> g_random_ready{false};

constexpr size_t kRandomSeed = 16;

struct RandomSeed {
    std::mutex m;
    uint8_t b[kRandomSeed] = {};
    size_t got = 0;
};

inline RandomSeed g_random_seed;

inline bool random_gather()
{
    if (g_random_ready.load(std::memory_order_acquire))
        return true;
    RandomSeed& s = g_random_seed;
    std::lock_guard<std::mutex> l(s.m);
    if (g_random_ready.load(std::memory_order_relaxed))
        return true;
    if (s.got < sizeof s.b) {
        int fd = open("/dev/random", O_RDONLY | O_CLOEXEC | O_NONBLOCK);
        if (fd < 0)
            return false;
        ssize_t r = read(fd, s.b + s.got, sizeof s.b - s.got);
        int e = r < 0 ? errno : EAGAIN;
        close(fd);
        if (r > 0)
            s.got += (size_t)r;
        if (s.got < sizeof s.b) {
            errno = e;
            return false;
        }
    }
    int fd = open("/dev/urandom", O_WRONLY | O_CLOEXEC);
    if (fd < 0)
        return false;
    ssize_t r = write(fd, s.b, sizeof s.b);
    int e = r < 0 ? errno : EIO;
    close(fd);
    if (r != (ssize_t)sizeof s.b) {
        errno = e;
        return false;
    }
    explicit_bzero(s.b, sizeof s.b);
    s.got = 0;
    g_random_ready.store(true, std::memory_order_release);
    return true;
}

inline bool random_waits() { return !board::kGetrandom && !g_random_ready.load(std::memory_order_acquire); }

inline ssize_t urandom_fill(void* b, size_t n)
{
    if (!random_gather())
        return -1;
    int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return -1;
    size_t got = 0;
    while (got < n) {
        ssize_t r = read(fd, (char*)b + got, n - got);
        if (r <= 0)
            break;
        got += (size_t)r;
    }
    close(fd);
    return got == n ? (ssize_t)n : -1;
}

inline ssize_t rand_fill(void* b, size_t n)
{
    if constexpr (board::kGetrandom)
        return getrandom(b, n, GRND_NONBLOCK);
    else
        return urandom_fill(b, n);
}

inline bool rand64(uint64_t& v)
{
    v = 0;
    return rand_fill(&v, sizeof v) == (ssize_t)sizeof v;
}

constexpr int kRandWaitMs = 250;

inline bool rand64_wait(uint64_t& v, int stop_fd)
{
    v = 0;
    uint8_t* p = (uint8_t*)&v;
    int fd = -1;
    if constexpr (!board::kGetrandom) {
        fd = open("/dev/random", O_RDONLY | O_CLOEXEC | O_NONBLOCK);
        if (fd < 0)
            return false;
    }
    size_t got = 0;
    while (got < sizeof v) {
        ssize_t n;
        if constexpr (board::kGetrandom)
            n = getrandom(p + got, sizeof v - got, GRND_NONBLOCK);
        else
            n = read(fd, p + got, sizeof v - got);
        if (n > 0) {
            got += (size_t)n;
            continue;
        }
        if (n == 0 || (errno != EAGAIN && errno != EINTR))
            break;
        if (errno == EINTR)
            continue;
        pollfd w[2] = {{stop_fd, POLLIN, 0}, {fd, POLLIN, 0}};
        int r = poll(w, fd >= 0 ? 2 : 1, fd >= 0 ? -1 : kRandWaitMs);
        if ((r < 0 && errno != EINTR) || (r > 0 && (w[0].revents & POLLIN)))
            break;
    }
    if (fd >= 0)
        close(fd);
    return got == sizeof v;
}

}
