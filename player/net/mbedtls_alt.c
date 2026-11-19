#define _GNU_SOURCE
#include <errno.h>
#include <stddef.h>
#include <sys/random.h>
#include <time.h>
#include <unistd.h>

#include "mbedtls/entropy.h"
#include "mbedtls/platform_time.h"
#include "entropy_poll.h"

#if FD_NET_TEST
static int held;

void funeos_entropy_hold(int on) { __atomic_store_n(&held, on, __ATOMIC_RELAXED); }
#endif

static ssize_t take(unsigned char* out, size_t len)
{
#if FD_NET_TEST
    if (__atomic_load_n(&held, __ATOMIC_RELAXED)) {
        errno = EAGAIN;
        return -1;
    }
#endif
    return getrandom(out, len, GRND_NONBLOCK);
}

int mbedtls_hardware_poll(void* data, unsigned char* out, size_t len, size_t* olen)
{
    (void)data;
    size_t n = 0;
    while (n < len) {
        ssize_t r = take(out + n, len - n);
        if (r > 0)
            n += (size_t)r;
        else if (!(r < 0 && errno == EINTR))
            break;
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
