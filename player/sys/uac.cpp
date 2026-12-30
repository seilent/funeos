#include "uac.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <sched.h>
#include <sys/eventfd.h>
#include <sys/ioctl.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>
#include <utility>
#include <vector>

#include "../board/board.h"
#include "../core/log.h"
#include "../core/logevent.h"

namespace fd {

namespace {

constexpr int kPipeChunks = 4;
constexpr int kRelayNice = -5, kRelayPriority = 9;
constexpr int kIdleMs = 2000;
constexpr int kQuietMs = 500;

int64_t mono_ms()
{
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return int64_t(t.tv_sec) * 1000 + t.tv_nsec / 1000000;
}

int64_t mono_us()
{
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return int64_t(t.tv_sec) * 1000000 + t.tv_nsec / 1000;
}

struct Longest {
    int64_t us = 0;
    uint64_t at = 0;
    void take(int64_t d, uint64_t frame)
    {
        if (d > us) {
            us = d;
            at = frame;
        }
    }
};

size_t chunk_bytes(int rate) { return (size_t(rate) * 8 / 100 + 7) & ~size_t(7); }

class HostSteer {
public:
    HostSteer(UacDev& dev, const std::function<uint32_t()>& ring, int target_ms, int pipe_fd, int rate)
        : dev_(dev), ring_(ring), fd_(pipe_fd), rate_(rate), over0_(dev.overruns())
    {
        int lo = 0, hi = 0, pipe = fcntl(pipe_fd, F_GETPIPE_SZ);
        on_ = ring_ && pipe > 0 && dev.pitch_range(lo, hi);
        if (!on_)
            return;
        lo_ = std::max(lo, kPitchUnity - kPitchSpan);
        hi_ = std::min(hi, kPitchUnity + kPitchSpan);
        dev.steer(kPitchUnity);
        set_us_ = int64_t(target_ms) * 1000 + us(pipe / kFrame / 2);
        edge_us_ = int64_t(target_ms) * 1000 + us(pipe / kFrame + dev.capacity());
    }

    uint32_t overruns() const { return dev_.overruns() - over0_; }

    void check_overrun()
    {
        if (over_said_ || !overruns())
            return;
        over_said_ = true;
        log_event("funeos: usb audio capture overrun, queue %.1f ms, set %.1f ms, pitch %d\n", ms(last_us_), ms(set_us_),
                  pitch_);
    }

    void sample(uint64_t passed)
    {
        if (!on_)
            return;
        int held = dev_.queued(), bytes = 0;
        if (held < 0 || ioctl(fd_, FIONREAD, &bytes) != 0)
            return;
        int64_t ahead = bytes / kFrame + int64_t(ring_()), q = held + ahead, now = mono_ms();
        last_us_ = us(q);
        if (!playing_) {
            if (int64_t(passed) - ahead <= rate_ / 5)
                return;
            playing_ = true;
            next_ = now + 1000;
        }
        sum_ += q;
        n_++;
        if (now < next_)
            return;
        next_ = now + 1000;
        int64_t mean = us(sum_ / n_);
        sum_ = 0;
        n_ = 0;
        update(mean);
        if (++ticks_ % 10 == 0)
            log_info("funeos: usb audio queue %.1f ms, set %.1f ms, off %.1f ms, room %.1f ms, pitch %d, %llu frames, "
                     "%d Hz, %u overruns\n",
                     ms(mean), ms(set_us_), ms(mean - set_us_), ms(edge_us_ - mean), pitch_,
                     static_cast<unsigned long long>(passed), rate_, overruns());
    }

private:
    static constexpr int kFrame = 8, kPitchUnity = 1000000, kPitchSpan = 1000, kPitchPerMs = 50, kStuckSecs = 10;

    int64_t us(int64_t frames) const { return frames * 1000000 / rate_; }
    static double ms(int64_t v) { return double(v) / 1000; }

    void update(int64_t mean)
    {
        int want = int(std::clamp<int64_t>(kPitchUnity - kPitchPerMs * (mean - set_us_) / 1000, lo_, hi_));
        if (dev_.steer(want)) {
            pitch_ = want;
        } else if (!steer_said_) {
            steer_said_ = true;
            log_event("funeos: usb audio pitch %d not taken: %s\n", want, strerror(errno));
        }
        int side = pitch_ == lo_ ? -1 : pitch_ == hi_ ? 1 : 0;
        if (!side || side != side_) {
            side_ = side;
            stuck_ = 0;
            stuck_us_ = mean;
            return;
        }
        if (++stuck_ < kStuckSecs)
            return;
        if (!stuck_said_ && (side < 0 ? mean >= stuck_us_ : mean <= stuck_us_)) {
            stuck_said_ = true;
            log_event("funeos: usb audio queue moves against the pitch at its bound, pitch %d, queue %.1f ms, "
                      "set %.1f ms\n",
                      pitch_, ms(mean), ms(set_us_));
        }
        stuck_ = 0;
        stuck_us_ = mean;
    }

    UacDev& dev_;
    const std::function<uint32_t()>& ring_;
    int fd_, rate_, lo_ = kPitchUnity, hi_ = kPitchUnity, pitch_ = kPitchUnity, side_ = 0, stuck_ = 0;
    uint32_t over0_, ticks_ = 0;
    int64_t set_us_ = 0, edge_us_ = 0, last_us_ = 0, next_ = 0, sum_ = 0, n_ = 0, stuck_us_ = 0;
    bool on_ = false, playing_ = false, over_said_ = false, steer_said_ = false, stuck_said_ = false;
};

}

bool RealUacDev::exists() const { return access(path_.c_str(), F_OK) == 0; }

bool RealUacDev::open()
{
    if (fd_ < 0)
        fd_ = ::open(path_.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    return fd_ >= 0;
}

void RealUacDev::close()
{
    if (fd_ >= 0)
        ::close(fd_);
    fd_ = -1;
}

int RealUacDev::prepare(int& ready)
{
    ready = 0;
    return ioctl(fd_, 0, &ready) == 0 ? 0 : -errno;
}

int RealUacDev::info(UacInfo& out)
{
    int v[3] = {0, 0, 0};
    if (ioctl(fd_, 1, v) != 0)
        return -errno;
    out = UacInfo{v[0], v[1], v[2]};
    return 0;
}

ssize_t RealUacDev::read(void* buf, size_t n) { return ::read(fd_, buf, n); }

bool uac_dop(const int32_t* s, size_t frames)
{
    if (frames < 32)
        return false;
    for (size_t i = 0; i < 32; i++) {
        uint32_t m = uint32_t(s[2 * i]) >> 24, k = uint32_t(s[2 * i + 1]) >> 24;
        uint32_t want = (i & 1) ? 0xfa : 0x05, alt = (i & 1) ? 0x05 : 0xfa;
        if (!((m == want && k == want) || (m == alt && k == alt)) || (i && m == uint32_t(s[2 * i - 2]) >> 24))
            return false;
    }
    return true;
}

int uac_pipe_bytes(int rate) { return int(chunk_bytes(rate)) * kPipeChunks; }

UacRelay::~UacRelay()
{
    stop();
    if (efd_ >= 0)
        ::close(efd_);
    if (wake_ >= 0)
        ::close(wake_);
}

bool UacRelay::start()
{
    if (th_.joinable())
        return true;
    if (efd_ < 0)
        efd_ = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (wake_ < 0)
        wake_ = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (efd_ < 0 || wake_ < 0)
        return false;
    quit_ = false;
    th_ = std::thread([this] { run(); });
    return true;
}

void UacRelay::stop()
{
    quit_ = true;
    if (wake_ >= 0) {
        uint64_t one = 1;
        ssize_t n = write(wake_, &one, sizeof one);
        (void)n;
    }
    if (th_.joinable())
        th_.join();
    if (wake_ >= 0) {
        uint64_t v;
        ssize_t n = read(wake_, &v, sizeof v);
        (void)n;
    }
    std::lock_guard<std::mutex> l(mu_);
    for (const UacEvent& e : ev_)
        if (e.fd >= 0)
            ::close(e.fd);
    ev_.clear();
}

void UacRelay::set_ring(std::function<uint32_t()> ring, int target_ms)
{
    if (th_.joinable())
        return;
    ring_ = std::move(ring);
    target_ms_ = target_ms;
}

bool UacRelay::nap(int ms, int fd)
{
    pollfd p[2] = {{wake_, POLLIN, 0}, {fd, POLLIN, 0}};
    poll(p, 2, ms);
    return !quit_;
}

void UacRelay::post(const UacEvent& e)
{
    {
        std::lock_guard<std::mutex> l(mu_);
        ev_.push_back(e);
    }
    uint64_t one = 1;
    ssize_t n = write(efd_, &one, sizeof one);
    (void)n;
}

bool UacRelay::take(UacEvent& e)
{
    uint64_t v;
    ssize_t n = read(efd_, &v, sizeof v);
    (void)n;
    std::lock_guard<std::mutex> l(mu_);
    if (ev_.empty())
        return false;
    e = ev_.front();
    ev_.pop_front();
    return true;
}

int UacRelay::pass(int fd, const uint8_t* buf, size_t n, int64_t& waited)
{
    size_t off = 0;
    while (off < n) {
        if (quit_)
            return 0;
        pollfd p[2] = {{fd, POLLOUT, 0}, {wake_, POLLIN, 0}};
        int got = poll(p, 2, 0);
        if (!got) {
            int64_t a = mono_us();
            got = poll(p, 2, 100);
            waited += mono_us() - a;
        }
        if (got <= 0 || !(p[0].revents & (POLLOUT | POLLERR | POLLHUP)))
            continue;
        ssize_t w = write(fd, buf + off, n - off);
        if (w < 0 && (errno == EAGAIN || errno == EINTR))
            continue;
        if (w <= 0)
            return -1;
        off += size_t(w);
    }
    return 1;
}

void UacRelay::discard(std::vector<int32_t>& buf, size_t chunk)
{
    int64_t zero_since = -1;
    while (!quit_) {
        ssize_t n = dev_.read(buf.data(), chunk);
        if (n < 0)
            return;
        if (n > 0) {
            zero_since = -1;
            nap(10);
            continue;
        }
        int64_t now = mono_ms();
        if (zero_since < 0)
            zero_since = now;
        if (now - zero_since >= kQuietMs)
            return;
        nap(2);
    }
}

void UacRelay::run()
{
    pthread_setname_np(pthread_self(), "fd-usb");
    if constexpr (board::kUacKind == board::UacKind::Sony) {
        sched_param sp{};
        sp.sched_priority = kRelayPriority;
        if (int e = pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp))
            fprintf(stderr, "funeos: usb audio relay SCHED_FIFO %d: %s\n", kRelayPriority, strerror(e));
    } else if (setpriority(PRIO_PROCESS, id_t(syscall(SYS_gettid)), kRelayNice) != 0) {
        fprintf(stderr, "funeos: usb audio relay nice %d failed: %s\n", kRelayNice, strerror(errno));
    }
    std::vector<int32_t> buf;
    int64_t idle_since = -1, look = mono_ms();
    while (!quit_) {
        if (!dev_.open()) {
            nap(200);
            continue;
        }
        int ready = 0;
        if (dev_.prepare(ready) < 0) {
            dev_.close();
            nap(200);
            continue;
        }
        UacInfo in;
        if (ready != 1 || dev_.info(in) < 0 || in.rate <= 0) {
            int64_t now = mono_ms();
            look = now;
            if (idle_since < 0)
                idle_since = now;
            int fd = dev_.wait_fd();
            nap(!host_.load() ? 200 : now - idle_since < 1000 ? 10 : fd < 0 ? 20 : 100, fd);
            continue;
        }
        idle_since = -1;
        int p[2];
        if (pipe2(p, O_CLOEXEC | O_NONBLOCK) != 0) {
            nap(200);
            continue;
        }
        size_t chunk = chunk_bytes(in.rate);
        int want = uac_pipe_bytes(in.rate);
        int got = fcntl(p[1], F_SETPIPE_SZ, want), e = errno;
        if (got < want)
            fprintf(stderr, "funeos: usb audio pipe of %d bytes refused: %s, kept %d\n", want,
                    got < 0 ? strerror(e) : "short", fcntl(p[1], F_GETPIPE_SZ));
        buf.resize(chunk / 4);
        streams_++;
        dop_now_ = false;
        log_event("funeos: usb audio stream format %d rate %d bits %d\n", in.format, in.rate, in.bits);
        post({UacEvent::Start, p[0], uint32_t(in.rate), in.bits});
        bool dop_rate = in.rate == 176400 || in.rate == 352800, gone = false;
        int64_t zero_since = -1;
        uint64_t heard = 0;
        HostSteer steer(dev_, ring_, target_ms_, p[1], in.rate);
        Longest late, full, dry;
        int64_t due = mono_us(), dry_us = -1, dry_end = -1, first = mono_ms() - look;
        while (!quit_) {
            int64_t t = mono_us();
            ssize_t n = dev_.read(buf.data(), chunk);
            steer.check_overrun();
            if (n >= 0)
                look = t / 1000;
            if (n == 0) {
                int64_t now = mono_ms();
                if (zero_since < 0)
                    zero_since = now;
                if (now - zero_since >= kIdleMs) {
                    log_event("funeos: usb audio idle %d ms\n", kIdleMs);
                    break;
                }
                if (dry_us < 0)
                    dry_us = t;
                dry_end = t;
                due = t + 2000;
                nap(2);
                continue;
            }
            if (n < 0)
                break;
            zero_since = -1;
            if (dry_us >= 0)
                dry.take(dry_end - dry_us, heard);
            dry_us = -1;
            size_t frames = size_t(n) / 8;
            heard += frames;
            bool dop = dop_rate && (frames < 32 ? dop_now_.load() : uac_dop(buf.data(), frames));
            dop_now_ = dop;
            if (dop) {
                std::fill(buf.begin(), buf.begin() + frames * 2, 0);
                if (!muted_++)
                    log_event("funeos: usb audio DoP muted, PCM only\n");
            }
            int64_t waited = 0;
            int r = pass(p[1], reinterpret_cast<const uint8_t*>(buf.data()), size_t(n), waited);
            t = mono_us();
            late.take(t - due - waited, heard);
            full.take(waited, heard);
            due = t;
            if (r <= 0) {
                gone = r < 0;
                break;
            }
            frames_ += uint32_t(frames);
            steer.sample(heard);
        }
        ::close(p[1]);
        dop_now_ = false;
        post({UacEvent::End, -1, uint32_t(in.rate), in.bits});
        char lost[32] = "";
        if (uint32_t o = steer.overruns())
            snprintf(lost, sizeof lost, ", %u overruns", o);
        log_event("funeos: usb audio stream end, %llu frames%s%s\n", static_cast<unsigned long long>(heard), lost,
                  gone ? ", taken over, waiting for the host to restart" : "");
        auto ms = [&](uint64_t f) { return static_cast<unsigned long long>(f * 1000 / uint64_t(in.rate)); };
        log_info("funeos: usb audio longest: start %lld ms, read late %lld ms at %llu ms, pipe full %lld ms at %llu ms, "
                 "no data %lld ms at %llu ms\n",
                 static_cast<long long>(first), static_cast<long long>(late.us / 1000), ms(late.at),
                 static_cast<long long>(full.us / 1000), ms(full.at),
                 static_cast<long long>(dry.us / 1000), ms(dry.at));
        if (gone) {
            discard(buf, chunk);
            look = mono_ms();
        }
    }
    dev_.close();
}

}
