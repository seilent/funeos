#include "uac.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/ioctl.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>
#include <vector>

#include "../core/log.h"
#include "../core/logevent.h"

namespace fd {

namespace {

constexpr int kPipeChunks = 4;
constexpr int kRelayNice = -5;
constexpr int kIdleMs = 2000;
constexpr int kQuietMs = 500;

int64_t mono_ms()
{
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return int64_t(t.tv_sec) * 1000 + t.tv_nsec / 1000000;
}

size_t chunk_bytes(int rate) { return (size_t(rate) * 8 / 100 + 7) & ~size_t(7); }

}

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

bool UacRelay::nap(int ms)
{
    pollfd p{wake_, POLLIN, 0};
    poll(&p, 1, ms);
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

int UacRelay::pass(int fd, const uint8_t* buf, size_t n)
{
    size_t off = 0;
    while (off < n) {
        if (quit_)
            return 0;
        pollfd p[2] = {{fd, POLLOUT, 0}, {wake_, POLLIN, 0}};
        if (poll(p, 2, 100) <= 0 || !(p[0].revents & (POLLOUT | POLLERR | POLLHUP)))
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
    if (setpriority(PRIO_PROCESS, id_t(syscall(SYS_gettid)), kRelayNice) != 0)
        fprintf(stderr, "funeos: usb audio relay nice %d failed: %s\n", kRelayNice, strerror(errno));
    std::vector<int32_t> buf;
    int64_t idle_since = -1;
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
            if (idle_since < 0)
                idle_since = now;
            nap(!host_.load() ? 200 : now - idle_since >= 1000 ? 100 : 10);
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
        while (!quit_) {
            ssize_t n = dev_.read(buf.data(), chunk);
            if (n == 0) {
                int64_t now = mono_ms();
                if (zero_since < 0)
                    zero_since = now;
                if (now - zero_since >= kIdleMs) {
                    log_event("funeos: usb audio idle %d ms\n", kIdleMs);
                    break;
                }
                nap(2);
                continue;
            }
            if (n < 0)
                break;
            zero_since = -1;
            size_t frames = size_t(n) / 8;
            bool dop = dop_rate && (frames < 32 ? dop_now_.load() : uac_dop(buf.data(), frames));
            dop_now_ = dop;
            if (dop) {
                std::fill(buf.begin(), buf.begin() + frames * 2, 0);
                if (!muted_++)
                    log_event("funeos: usb audio DoP muted, PCM only\n");
            }
            int r = pass(p[1], reinterpret_cast<const uint8_t*>(buf.data()), size_t(n));
            if (r <= 0) {
                gone = r < 0;
                break;
            }
            frames_ += uint32_t(frames);
        }
        ::close(p[1]);
        dop_now_ = false;
        post({UacEvent::End, -1, uint32_t(in.rate), in.bits});
        log_event("funeos: usb audio stream end%s\n",
                 gone ? ", taken over, waiting for the host to restart" : "");
        if (gone)
            discard(buf, chunk);
    }
    dev_.close();
}

}
