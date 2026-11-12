#pragma once
#include <cstddef>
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

inline bool ct_equal(const void* a, const void* b, size_t n)
{
    const unsigned char* x = (const unsigned char*)a;
    const unsigned char* y = (const unsigned char*)b;
    unsigned char d = 0;
    for (size_t i = 0; i < n; i++)
        d |= (unsigned char)(x[i] ^ y[i]);
    return d == 0;
}

}
