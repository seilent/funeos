#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stddef.h>
#include <stdio.h>
#include <sys/random.h>
#include <time.h>
#include <unistd.h>

#include "mbedtls/entropy.h"
#include "mbedtls/platform_time.h"
#include "entropy_poll.h"

int mbedtls_hardware_poll(void* data, unsigned char* out, size_t len, size_t* olen)
{
    (void)data;
    size_t n = 0;
    while (n < len) {
        ssize_t r = getrandom(out + n, len - n, GRND_NONBLOCK);
        if (r > 0)
            n += (size_t)r;
        else if (r < 0 && errno == EINTR)
            continue;
        else
            break;
    }
    if (n < len) {
        static int logged;
        if (errno == EAGAIN && !__atomic_exchange_n(&logged, 1, __ATOMIC_RELAXED))
            printf("funeos: net entropy from /dev/urandom before crng init\n");
        int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
        if (fd < 0) {
            *olen = 0;
            return MBEDTLS_ERR_ENTROPY_SOURCE_FAILED;
        }
        while (n < len) {
            ssize_t r = read(fd, out + n, len - n);
            if (r > 0)
                n += (size_t)r;
            else if (!(r < 0 && errno == EINTR))
                break;
        }
        close(fd);
    }
    *olen = n;
    return n == len ? 0 : MBEDTLS_ERR_ENTROPY_SOURCE_FAILED;
}

mbedtls_ms_time_t mbedtls_ms_time(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (mbedtls_ms_time_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}
