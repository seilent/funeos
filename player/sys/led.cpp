#include "led.h"

#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <strings.h>
#include <fcntl.h>
#include <unistd.h>

namespace fd {

namespace {

int rate_color(uint32_t r)
{
    if (r == 0)
        return 1;
    if (r <= 48000)
        return 2;
    if (r <= 192000)
        return 3;
    if (r <= 2822399)
        return 4;
    return kLedLamp;
}

int codec_color(const std::string& c)
{
    auto starts = [&c](const char* p) { return strncasecmp(c.c_str(), p, strlen(p)) == 0; };
    if (starts("aac") || starts("aptx"))
        return 9;
    if (starts("ldac"))
        return 10;
    return 8;
}

}

int led_id(const LedState& s)
{
    if (s.level == LedLevel::Off)
        return 0;
    int c = 1;
    if (s.usb_live)
        c = rate_color(s.usb_rate);
    else if (s.phone)
        c = rate_color(s.phone_rate);
    else if (s.playing && !s.bt_codec.empty())
        c = codec_color(s.bt_codec);
    else if (s.playing && s.dsd)
        c = kLedLamp;
    else if (s.playing)
        c = rate_color(s.rate);
    else if (s.charging)
        c = 6;
    if (c == kLedLamp)
        return c;
    return c + 10 * (s.level == LedLevel::High ? 0 : s.level == LedLevel::Mid ? 1 : 2);
}

Led::~Led() { close(-1); }

void Led::open(const std::string& path, int retry_ms)
{
    close(-1);
    if (path.empty())
        return;
    s_ = std::make_shared<Shared>();
    s_->path = path;
    s_->retry_ms = retry_ms;
    s_->fd = ::open(path.c_str(), O_WRONLY | O_CLOEXEC);
    s_->ok = s_->fd >= 0;
    th_ = std::thread(run, s_);
}

bool Led::writable() const
{
    if (!s_)
        return false;
    std::lock_guard<std::mutex> l(s_->mu);
    return s_->ok;
}

void Led::show(int id)
{
    if (!s_)
        return;
    std::lock_guard<std::mutex> l(s_->mu);
    if (id == s_->want)
        return;
    s_->want = id;
    s_->cv.notify_all();
}

void Led::close(int last, int wait_ms)
{
    if (!s_)
        return;
    bool done = true;
    {
        std::unique_lock<std::mutex> l(s_->mu);
        if (last >= 0) {
            s_->want = last;
            s_->cv.notify_all();
            done = s_->cv.wait_for(l, std::chrono::milliseconds(wait_ms),
                                   [this] { return s_->written == s_->want || !s_->ok; });
        }
        done = done && !s_->busy;
        s_->quit = true;
        s_->cv.notify_all();
    }
    if (done)
        th_.join();
    else
        th_.detach();
    s_.reset();
}

int Led::written() const
{
    if (!s_)
        return -1;
    std::lock_guard<std::mutex> l(s_->mu);
    return s_->written;
}

bool Led::settled() const
{
    if (!s_)
        return true;
    std::lock_guard<std::mutex> l(s_->mu);
    return !s_->busy && (s_->want == s_->written || s_->want < 0);
}

void Led::run(std::shared_ptr<Shared> s)
{
    std::unique_lock<std::mutex> l(s->mu);
    while (!s->quit) {
        s->cv.wait(l, [&s] { return s->quit || (s->want >= 0 && s->want != s->written); });
        if (s->quit)
            break;
        int id = s->want;
        s->busy = true;
        int fd = s->fd;
        l.unlock();
        if (fd < 0)
            fd = ::open(s->path.c_str(), O_WRONLY | O_CLOEXEC);
        char b[16];
        int n = snprintf(b, sizeof b, "%d\n", id);
        bool ok = fd >= 0 && pwrite(fd, b, (size_t)n, 0) == n;
        int err = errno;
        l.lock();
        s->busy = false;
        s->fd = fd;
        s->ok = fd >= 0;
        if (ok) {
            s->written = id;
            s->logged = false;
            s->cv.notify_all();
            continue;
        }
        if (!s->logged)
            fprintf(stderr, "funeos: led %s write %d failed: %s\n", s->path.c_str(), id, strerror(err));
        s->logged = true;
        s->cv.notify_all();
        s->cv.wait_for(l, std::chrono::milliseconds(s->retry_ms), [&s, id] { return s->quit || s->want != id; });
    }
    if (s->fd >= 0)
        ::close(s->fd);
    s->fd = -1;
}

}
