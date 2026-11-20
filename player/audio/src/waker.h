#pragma once
#include <algorithm>
#include <atomic>
#include <cerrno>
#include <climits>
#include <cstdint>
#include <poll.h>
#include <sys/eventfd.h>
#include <time.h>
#include <unistd.h>

namespace fa {

enum WakeKind : uint32_t { WakeCmd = 1, WakeData = 2, WakeRoom = 4, WakeAck = 8, WakePrefs = 16 };

enum class WaitEnd : uint8_t { Ready, Woken, TimedOut, Fd, FdError };

struct WaitStats {
    uint32_t waits = 0, wakes = 0, timeouts = 0, late = 0, ack_timeouts = 0, armed = 0;
};

inline std::atomic<uint32_t> g_wait_late{0};

inline int64_t mono_ns()
{
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return int64_t(ts.tv_sec) * 1000000000 + ts.tv_nsec;
}

struct NoSeam {
    static void before_poll() {}
    static void before_cas() {}
};

template <typename Seam>
class WakerT {
public:
    WakerT() : efd_(eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC)) {}
    ~WakerT()
    {
        if (efd_ >= 0)
            close(efd_);
    }
    WakerT(const WakerT&) = delete;
    WakerT& operator=(const WakerT&) = delete;

    bool ok() const { return efd_ >= 0; }
    short revents() const { return revents_; }

    template <typename Ready>
    WaitEnd wait(uint32_t mask, int64_t until, long nap_us, Ready ready, int fd = -1, short events = POLLIN)
    {
        WaitEnd e = run(mask, until, nap_us, ready, fd, events);
        timed_ = e == WaitEnd::TimedOut && efd_ >= 0 && ready_at_timeout_;
        if (e == WaitEnd::TimedOut)
            add(timeouts_);
        return e;
    }

    template <typename Ready>
    WaitEnd wait_deadline(uint32_t mask, int64_t until, long nap_us, Ready ready)
    {
        WaitEnd e = run(mask, until, nap_us, ready, -1, POLLIN);
        if (e == WaitEnd::TimedOut && mono_ns() < until)
            return WaitEnd::Woken;
        if (e == WaitEnd::TimedOut)
            add(ack_timeouts_);
        return e;
    }

    void worked()
    {
        if (!timed_)
            return;
        timed_ = false;
        add(late_);
        g_wait_late.fetch_add(1, std::memory_order_relaxed);
    }

    void wake(uint32_t kind)
    {
        std::atomic_thread_fence(std::memory_order_seq_cst);
        uint32_t v = armed_.load(std::memory_order_relaxed);
        while (v & kind) {
            Seam::before_cas();
            if (armed_.compare_exchange_strong(v, 0)) {
                signal();
                return;
            }
        }
    }

    void wake_all()
    {
        std::atomic_thread_fence(std::memory_order_seq_cst);
        signal();
    }

    WaitStats stats() const
    {
        WaitStats s;
        s.waits = waits_.load(std::memory_order_relaxed);
        s.wakes = wakes_.load(std::memory_order_relaxed);
        s.timeouts = timeouts_.load(std::memory_order_relaxed);
        s.late = late_.load(std::memory_order_relaxed);
        s.ack_timeouts = ack_timeouts_.load(std::memory_order_relaxed);
        s.armed = armed_.load(std::memory_order_relaxed);
        return s;
    }

private:
    static void add(std::atomic<uint32_t>& c) { c.store(c.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed); }

    void signal()
    {
        if (efd_ < 0)
            return;
        uint64_t one = 1;
        ssize_t n = write(efd_, &one, sizeof one);
        (void)n;
    }

    template <typename Ready>
    WaitEnd run(uint32_t mask, int64_t until, long nap_us, Ready& ready, int fd, short events)
    {
        add(waits_);
        armed_.store(mask, std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_seq_cst);
        if (ready()) {
            armed_.store(0, std::memory_order_relaxed);
            return WaitEnd::Ready;
        }
        Seam::before_poll();
        pollfd p[2];
        nfds_t n = 0;
        if (efd_ >= 0)
            p[n++] = pollfd{efd_, POLLIN, 0};
        nfds_t at = n;
        if (fd >= 0)
            p[n++] = pollfd{fd, events, 0};
        int r;
        for (;;) {
            int64_t left = until - mono_ns();
            int64_t ms = left <= 0 ? 0 : std::min<int64_t>((left + 999999) / 1000000, INT_MAX);
            if (efd_ < 0)
                ms = std::min<int64_t>(ms, (nap_us + 999) / 1000);
            r = ::poll(p, n, int(ms));
            if (r >= 0 || errno != EINTR)
                break;
        }
        ready_at_timeout_ = r == 0 && ready();
        uint32_t was = armed_.exchange(0, std::memory_order_relaxed);
        if (r > 0 && efd_ >= 0 && (p[0].revents & POLLIN)) {
            uint64_t v;
            ssize_t k = read(efd_, &v, sizeof v);
            (void)k;
        }
        WaitEnd e = WaitEnd::TimedOut;
        revents_ = r > 0 && fd >= 0 ? p[at].revents : 0;
        if (r > 0 && fd >= 0 && p[at].revents)
            e = (events == POLLOUT && (p[at].revents & (POLLERR | POLLNVAL))) || !(p[at].revents & (events | POLLHUP))
                    ? WaitEnd::FdError
                    : WaitEnd::Fd;
        else if (r > 0 || was == 0)
            e = WaitEnd::Woken;
        if (e != WaitEnd::TimedOut)
            add(wakes_);
        return e;
    }

    int efd_;
    bool timed_ = false;
    bool ready_at_timeout_ = false;
    short revents_ = 0;
    std::atomic<uint32_t> armed_{0};
    std::atomic<uint32_t> waits_{0}, wakes_{0}, timeouts_{0}, late_{0}, ack_timeouts_{0};
};

using Waker = WakerT<NoSeam>;

}
