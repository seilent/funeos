#include "led.h"

#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <strings.h>
#include <fcntl.h>
#include <unistd.h>

#include "../board/board.h"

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
    if (c == kLedLamp && !board::kLedLampLevels)
        return c;
    int lv = s.level == LedLevel::High ? 0 : s.level == LedLevel::Mid ? 1 : 2;
    return c == kLedLamp ? c + lv : c + 10 * lv;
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

void Led::open(const std::string& dir, const std::string& red, const std::string& blue, const board::LedPwm* table,
               size_t n, int retry_ms)
{
    close(-1);
    if (dir.empty())
        return;
    s_ = std::make_shared<Shared>();
    s_->pwm = true;
    s_->path = dir;
    s_->paths[0] = dir + "/" + red + "/brightness";
    s_->paths[1] = dir + "/" + red + "/trigger";
    s_->paths[2] = dir + "/" + blue + "/brightness";
    s_->table.assign(table, table + n);
    s_->retry_ms = retry_ms;
    s_->ok = true;
    for (int i = 0; i < 3; i++) {
        s_->fds[i] = ::open(s_->paths[i].c_str(), O_WRONLY | O_CLOEXEC);
        s_->ok = s_->ok && s_->fds[i] >= 0;
    }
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
            s_->want = s_->pwm ? (int)s_->table.size() : last;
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
        bool ok = false, opened = false;
        int err = 0;
        std::string bad = s->path;
        if (s->pwm) {
            ok = write_pwm(*s, id, err, bad, opened);
        } else {
            if (fd < 0) {
                fd = ::open(s->path.c_str(), O_WRONLY | O_CLOEXEC);
                err = errno;
            }
            opened = fd >= 0;
            if (opened) {
                char b[16];
                int n = snprintf(b, sizeof b, "%d\n", id);
                ok = pwrite(fd, b, (size_t)n, 0) == n;
                err = errno;
                if (!ok) {
                    ::close(fd);
                    fd = -1;
                }
            }
        }
        l.lock();
        s->busy = false;
        s->fd = fd;
        s->ok = opened;
        if (ok) {
            s->written = id;
            s->logged = false;
            s->cv.notify_all();
            continue;
        }
        if (!s->logged)
            fprintf(stderr, "funeos: led %s write %d failed: %s\n", bad.c_str(), id, strerror(err));
        s->logged = true;
        s->cv.notify_all();
        s->cv.wait_for(l, std::chrono::milliseconds(s->retry_ms), [&s, id] { return s->quit || s->want != id; });
    }
    if (s->fd >= 0)
        ::close(s->fd);
    s->fd = -1;
    for (int& f : s->fds) {
        if (f >= 0)
            ::close(f);
        f = -1;
    }
}

bool Led::write_pwm(Shared& s, int id, int& err, std::string& bad, bool& opened)
{
    opened = true;
    for (int i = 0; i < 3; i++) {
        if (s.fds[i] >= 0)
            continue;
        s.fds[i] = ::open(s.paths[i].c_str(), O_WRONLY | O_CLOEXEC);
        if (s.fds[i] < 0 && opened) {
            err = errno;
            bad = s.paths[i];
            opened = false;
        }
    }
    if (!opened) {
        s.trig = s.red = s.blue = -1;
        return false;
    }
    board::LedPwm t{0, 0, true};
    if (id >= 0 && (size_t)id < s.table.size())
        t = s.table[(size_t)id];
    auto put = [&](int i, const char* v) {
        size_t n = strlen(v);
        if (pwrite(s.fds[i], v, n, 0) == (ssize_t)n)
            return true;
        err = errno;
        bad = s.paths[i];
        ::close(s.fds[i]);
        s.fds[i] = -1;
        return false;
    };
    char b[16];
    int trig = t.breathe ? 1 : 0;
    if (s.trig != trig) {
        s.trig = -1;
        s.red = -1;
        if (!put(1, t.breathe ? "breathing\n" : "none\n"))
            return false;
        s.trig = trig;
    }
    if (!t.breathe && s.red != t.red) {
        s.red = -1;
        snprintf(b, sizeof b, "%d\n", t.red);
        if (!put(0, b))
            return false;
        s.red = t.red;
    }
    if (s.blue != t.blue) {
        s.blue = -1;
        snprintf(b, sizeof b, "%d\n", t.blue);
        if (!put(2, b))
            return false;
        s.blue = t.blue;
    }
    return true;
}

}
