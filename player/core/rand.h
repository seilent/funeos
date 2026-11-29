#pragma once
#include <cstdint>
#include <fcntl.h>
#include <sys/random.h>
#include <unistd.h>

namespace fd {

inline bool rand64(uint64_t& v)
{
    v = 0;
    return getrandom(&v, sizeof v, GRND_NONBLOCK) == (ssize_t)sizeof v;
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
