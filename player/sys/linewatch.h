#pragma once
#include <algorithm>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <fcntl.h>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <sys/eventfd.h>
#include <system_error>
#include <thread>
#include <unistd.h>
#include <utility>

#include "../board/board.h"
#include "../core/clock.h"
#include "../core/logevent.h"
#include "../core/plat.h"
#include "../lib/util.h"
#include "debugfs.h"

namespace fd {

class LineLook {
public:
    explicit LineLook(std::string dir) : dir_(std::move(dir)) {}
    LineLook(const LineLook&) = delete;
    LineLook& operator=(const LineLook&) = delete;
    ~LineLook() { shut(); }
    const char* open()
    {
        if (fd_ < 0)
            in_debugfs("/proc/mounts", dir_, [this](const std::string& at) {
                fd_ = ::open((at + "/gpio").c_str(), O_RDONLY | O_CLOEXEC);
                return fd_ < 0 ? errno : 0;
            });
        if (fd_ < 0)
            return "jack pin not opened";
        at_ = -1;
        const char* why = read(rest_);
        return why ? why : settle(rest_);
    }
    const char* look()
    {
        Jacks now = rest_;
        volts_turn_ = !volts_turn_;
        const char* why = read(now, volts_turn_);
        if (why || now == rest_)
            return why;
        why = settle(now);
        return why ? why : now == rest_ ? nullptr : "a jack changed";
    }

private:
    static constexpr int kGapMs = 300, kAgreeMs = 10, kAgree = 3, kShakyMs = 300;
    struct Jacks {
        int pin = -1, volts = -1;
        bool operator==(const Jacks& o) const { return pin == o.pin && volts == o.volts; }
    };
    void shut()
    {
        if (fd_ >= 0)
            ::close(fd_);
        fd_ = -1;
    }
    const char* settle(Jacks& last)
    {
        int64_t since = at_;
        for (int same = 1; same < kAgree;) {
            if (at_ - since >= kShakyMs)
                return "a jack does not settle";
            ::usleep(kAgreeMs * 1000);
            Jacks now;
            if (const char* why = read(now))
                return why;
            same = now == last ? same + 1 : 1;
            last = now;
        }
        return nullptr;
    }
    const char* read(Jacks& now, bool volts = true)
    {
        now.pin = pin();
        if (now.pin < 0) {
            shut();
            return "jack pin not read";
        }
        if (volts) {
            std::string s = read_small(board::kJackAdc);
            char* end = nullptr;
            long v = std::strtol(s.c_str(), &end, 10);
            if (end == s.c_str())
                return "jack voltage not read";
            now.volts = v <= board::kJackAdcIn;
        }
        int64_t was = at_;
        at_ = clock_ms(CLOCK_BOOTTIME);
        return was >= 0 && at_ - was > kGapMs ? "jack watch late" : nullptr;
    }
    int pin() const
    {
        char buf[16384];
        size_t n = 0;
        while (n < sizeof buf) {
            ssize_t r = ::pread(fd_, buf + n, sizeof buf - n, off_t(n));
            if (r < 0 && errno == EINTR)
                continue;
            if (r <= 0)
                return -1;
            n += size_t(r);
            std::string_view s(buf, n);
            size_t at = s.find(board::kJackPin);
            size_t end = at == s.npos ? at : s.find('\n', at);
            if (end == s.npos)
                continue;
            s = s.substr(at, end - at);
            size_t level = s.find(") in  ");
            s = level == s.npos ? std::string_view() : s.substr(level + 6, 2);
            return s == "hi" ? 1 : s == "lo" ? 0 : -1;
        }
        return -1;
    }

    std::string dir_;
    int fd_ = -1;
    int64_t at_ = -1;
    Jacks rest_;
    bool volts_turn_ = false;
};

class LineWatch {
public:
    LineWatch() = default;
    LineWatch(const LineWatch&) = delete;
    LineWatch& operator=(const LineWatch&) = delete;
    ~LineWatch()
    {
        if (!th_.joinable())
            return;
        bool busy;
        {
            std::lock_guard<std::mutex> l(s_->mu);
            busy = s_->busy;
            s_->quit = true;
            s_->cv.notify_all();
        }
        if (busy)
            th_.detach();
        else
            th_.join();
    }
    void open(const std::string& run, std::function<void()> cut)
    {
        s_ = std::make_shared<Shared>();
        s_->dir = run + "/jack-debug";
        s_->cut = std::move(cut);
        s_->efd = ::eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    }
    int fd() const { return s_ ? s_->efd : -1; }
    bool sees() const { return at_ == At::On; }
    int64_t next_at() const
    {
        return at_ == At::Off || at_ == At::Ended ? -1 : off_at_ >= 0 ? std::min(off_at_, check_at_) : check_at_;
    }
    void run(bool sounds, bool line, int64_t ms)
    {
        if (sounds) {
            off_at_ = -1;
            if (at_ == At::Off)
                start(ms);
        } else if (at_ == At::Off) {
            return;
        } else if (at_ != At::On || !line) {
            end(At::Off);
        } else if (off_at_ < 0) {
            off_at_ = ms + kTailMs;
        } else if (ms >= off_at_) {
            end(At::Off);
        }
    }
    bool changed(int64_t ms)
    {
        if (at_ == At::Off || at_ == At::Ended)
            return false;
        const char* why;
        int64_t beat;
        {
            std::lock_guard<std::mutex> l(s_->mu);
            why = s_->why;
            beat = s_->beat;
            s_->loop = clock_ms(CLOCK_MONOTONIC);
        }
        if (!why && at_ == At::Starting && beat >= 0)
            at_ = At::On;
        if (!why && ms - (at_ == At::On ? beat : asked_at_) >= kLateMs)
            why = at_ == At::On ? "jack watch stopped" : "jack watch not started";
        check_at_ = ms + kLateMs;
        if (!why)
            return false;
        log_event("funeos: line out muted, %s\n", why);
        end(At::Ended);
        return true;
    }
    void alive()
    {
        if (at_ == At::Off || at_ == At::Ended)
            return;
        std::lock_guard<std::mutex> l(s_->mu);
        s_->loop = clock_ms(CLOCK_MONOTONIC);
    }
    bool take_cut() { return std::exchange(cut_, false); }

private:
    static constexpr int kLookMs = 50, kLateMs = 1000, kLoopMs = 1500, kTailMs = 1000;
    enum class At : uint8_t { Off, Starting, On, Ended };
    struct Shared {
        ~Shared()
        {
            if (efd >= 0)
                ::close(efd);
        }
        std::mutex mu;
        std::condition_variable cv;
        std::string dir;
        std::function<void()> cut;
        int efd = -1;
        uint32_t gen = 0;
        int64_t beat = -1, loop = 0;
        const char* why = nullptr;
        bool on = false, was_cut = false, busy = false, quit = false;
    };

    static void watch(std::shared_ptr<Shared> s)
    {
        plat::set_nice(plat::self_tid(), -10);
        auto wake = [&s] {
            uint64_t one = 1;
            ssize_t n = ::write(s->efd, &one, sizeof one);
            (void)n;
        };
        LineLook look(s->dir);
        std::unique_lock<std::mutex> l(s->mu);
        for (;;) {
            s->cv.wait(l, [&s] { return s->quit || s->on; });
            if (s->quit)
                return;
            uint32_t gen = s->gen;
            auto off = [&s, gen] { return s->quit || !s->on || s->gen != gen; };
            s->busy = true;
            l.unlock();
            const char* why = look.open();
            l.lock();
            s->busy = false;
            while (!off()) {
                bool first = s->beat < 0;
                s->beat = clock_ms(CLOCK_MONOTONIC);
                if (!why && s->beat - s->loop > kLoopMs)
                    why = "player busy";
                if (why) {
                    s->cut();
                    s->was_cut = true;
                    s->why = why;
                    s->on = false;
                }
                if (why || first)
                    wake();
                if (why || s->cv.wait_for(l, std::chrono::milliseconds(kLookMs), off))
                    break;
                s->busy = true;
                l.unlock();
                why = look.look();
                l.lock();
                s->busy = false;
            }
        }
    }
    void start(int64_t ms)
    {
        at_ = At::Starting;
        asked_at_ = ms;
        check_at_ = ms + kLateMs;
        if (s_->efd < 0)
            return;
        {
            std::lock_guard<std::mutex> l(s_->mu);
            s_->gen++;
            s_->beat = -1;
            s_->loop = clock_ms(CLOCK_MONOTONIC);
            s_->why = nullptr;
            s_->on = true;
            s_->cv.notify_all();
        }
        if (th_.joinable())
            return;
        try {
            th_ = std::thread(watch, s_);
            plat::name_thread(th_.native_handle(), "fd-line");
        } catch (const std::system_error&) {
        }
    }
    void end(At at)
    {
        at_ = at;
        off_at_ = -1;
        std::lock_guard<std::mutex> l(s_->mu);
        cut_ = std::exchange(s_->was_cut, false) || cut_;
        s_->on = false;
        s_->cv.notify_all();
    }

    std::shared_ptr<Shared> s_;
    std::thread th_;
    At at_ = At::Off;
    int64_t asked_at_ = 0, check_at_ = 0, off_at_ = -1;
    bool cut_ = false;
};

}
