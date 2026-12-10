#pragma once
#include <atomic>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <sys/random.h>
#include <unistd.h>

#include "../board/board.h"

namespace fd {

inline std::atomic<bool> g_random_ready{false};

constexpr size_t kRandomSeed = 16;

inline ssize_t urandom_fill(void* b, size_t n)
{
    int fd;
    if (!g_random_ready.load(std::memory_order_acquire)) {
        char t[16];
        fd = open("/proc/sys/kernel/random/entropy_avail", O_RDONLY | O_CLOEXEC);
        if (fd < 0)
            return -1;
        ssize_t r = read(fd, t, sizeof t - 1);
        int e = errno;
        close(fd);
        if (r < 0) {
            errno = e;
            return -1;
        }
        t[r] = 0;
        char* end;
        errno = 0;
        long bits = strtol(t, &end, 10);
        if (errno || end == t || (*end && *end != '\n')) {
            errno = EIO;
            return -1;
        }
        if (bits < (long)kRandomSeed * 8) {
            errno = EAGAIN;
            return -1;
        }
        uint8_t s[kRandomSeed];
        fd = open("/dev/random", O_RDONLY | O_CLOEXEC | O_NONBLOCK);
        if (fd < 0)
            return -1;
        r = read(fd, s, sizeof s);
        e = r < 0 ? errno : EAGAIN;
        close(fd);
        if (r == (ssize_t)sizeof s) {
            fd = open("/dev/urandom", O_WRONLY | O_CLOEXEC);
            r = fd < 0 ? -1 : write(fd, s, sizeof s);
            e = r < 0 ? errno : EIO;
            if (fd >= 0)
                close(fd);
        }
        explicit_bzero(s, sizeof s);
        if (r != (ssize_t)sizeof s) {
            errno = e;
            return -1;
        }
        g_random_ready.store(true, std::memory_order_release);
    }
    fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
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

inline uint64_t rnd64()
{
    uint64_t v = 0;
    if (rand64(v))
        return v;
    int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
        ssize_t n = read(fd, &v, sizeof v);
        (void)n;
        close(fd);
    }
    return v;
}

}
