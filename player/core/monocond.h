#pragma once
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <pthread.h>
#include <time.h>

#ifdef FD_PLATFORM_HEADER
#include "plat.h"
#define FD_COND_TIMEDWAIT plat::cond_wait_until
#else
#define FD_COND_TIMEDWAIT pthread_cond_timedwait
#endif

namespace fd {

class MonoCond {
public:
#ifdef FD_PLATFORM_HEADER
    MonoCond()
    {
        if (!plat::cond_init(&c_)) {
            fprintf(stderr, "funeos: monocond: no condition variable\n");
            abort();
        }
    }
#else
    MonoCond()
    {
        pthread_condattr_t a;
        if (pthread_condattr_init(&a) != 0 || pthread_condattr_setclock(&a, CLOCK_MONOTONIC) != 0 ||
            pthread_cond_init(&c_, &a) != 0) {
            fprintf(stderr, "funeos: monocond: no CLOCK_MONOTONIC condition\n");
            abort();
        }
        pthread_condattr_destroy(&a);
    }
#endif
    ~MonoCond() { pthread_cond_destroy(&c_); }
    MonoCond(const MonoCond&) = delete;
    MonoCond& operator=(const MonoCond&) = delete;

    void notify_one() { pthread_cond_signal(&c_); }
    void notify_all() { pthread_cond_broadcast(&c_); }
    void wait(std::unique_lock<std::mutex>& l) { pthread_cond_wait(&c_, l.mutex()->native_handle()); }

    template <class P> void wait(std::unique_lock<std::mutex>& l, P done)
    {
        while (!done())
            wait(l);
    }

    template <class R, class D> bool wait_for(std::unique_lock<std::mutex>& l, std::chrono::duration<R, D> d)
    {
        timespec at = deadline(std::chrono::duration_cast<std::chrono::nanoseconds>(d).count());
        return FD_COND_TIMEDWAIT(&c_, l.mutex()->native_handle(), &at) == 0;
    }

    template <class R, class D, class P>
    bool wait_for(std::unique_lock<std::mutex>& l, std::chrono::duration<R, D> d, P done)
    {
        timespec at = deadline(std::chrono::duration_cast<std::chrono::nanoseconds>(d).count());
        while (!done())
            if (FD_COND_TIMEDWAIT(&c_, l.mutex()->native_handle(), &at) != 0)
                return done();
        return true;
    }

    template <class D>
    bool wait_until(std::unique_lock<std::mutex>& l, std::chrono::time_point<std::chrono::steady_clock, D> at)
    {
        return wait_for(l, at - std::chrono::steady_clock::now());
    }

    template <class D, class P>
    bool wait_until(std::unique_lock<std::mutex>& l, std::chrono::time_point<std::chrono::steady_clock, D> at, P done)
    {
        return wait_for(l, at - std::chrono::steady_clock::now(), done);
    }

private:
    timespec deadline(int64_t ns) const
    {
        timespec t;
        clock_gettime(CLOCK_MONOTONIC, &t);
        int64_t at = (int64_t)t.tv_nsec + (ns > 0 ? ns : 0);
        t.tv_sec += (time_t)(at / 1000000000);
        t.tv_nsec = (long)(at % 1000000000);
        return t;
    }

    pthread_cond_t c_;
};

}

#undef FD_COND_TIMEDWAIT
