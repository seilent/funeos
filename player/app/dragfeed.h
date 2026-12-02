#pragma once
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>
#include <vector>

#include "../board/board.h"
#include "../core/curves.h"
#include "../core/event.h"
#include "../core/log.h"

namespace fd {

struct DragFeed {
    static constexpr int kMaxSteps = 600;
    static constexpr size_t kLineMax = 128, kQueue = 8, kReadMax = 512;

    int fd = -1, keep = -1;
    std::string part;
    std::vector<std::pair<std::string, bool>> queued;
    bool junk = false, live = false, down = false, hold = false, lift = false, fresh = false, ease = false;
    int x0 = 0, y0 = 0, x1 = 0, y1 = 0, n = 0, step = 0, at_x = 0, at_y = 0;
    uint32_t seen = 0, refused = 0;
    int64_t last_ms = 0;

    DragFeed() = default;
    DragFeed(const DragFeed&) = delete;
    DragFeed& operator=(const DragFeed&) = delete;
    ~DragFeed() { close_fifo(); }

    bool open_fifo(const std::string& path)
    {
        struct stat st;
        if (fd >= 0 || lstat(path.c_str(), &st) != 0 || !S_ISFIFO(st.st_mode))
            return fd >= 0;
        fd = ::open(path.c_str(), O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
        if (fd >= 0 && (fstat(fd, &st) != 0 || !S_ISFIFO(st.st_mode))) {
            close_fifo();
            return false;
        }
        if (fd >= 0)
            keep = ::open(path.c_str(), O_WRONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
        if (fd >= 0 && keep < 0)
            close_fifo();
        return fd >= 0;
    }

    void close_fifo()
    {
        if (keep >= 0)
            ::close(keep);
        if (fd >= 0)
            ::close(fd);
        fd = keep = -1;
        part.clear();
        junk = false;
    }

    static int clamp(int v, int hi) { return v < 0 ? 0 : v > hi ? hi : v; }

    bool line(const char* s, bool eased = false)
    {
        if (!live)
            return start(s, eased);
        if (queued.size() >= kQueue)
            return refuse(s);
        queued.push_back({s, eased});
        return true;
    }

    bool start(const char* s, bool eased = false)
    {
        if (!strcmp(s, "up")) {
            if (!down)
                return refuse(s);
            lift = live = fresh = true;
            return true;
        }
        int a = 0, b = 0, c = 0, d = 0, k = 0;
        char w[8] = {};
        char more = 0;
        int got = sscanf(s, "%d %d %d %d %d %7s %c", &a, &b, &c, &d, &k, w, &more);
        if (k < 1 || (got != 5 && !(got == 6 && !strcmp(w, "hold"))))
            return refuse(s);
        x0 = clamp(a, board::kScreenW - 1);
        y0 = clamp(b, board::kScreenH - 1);
        x1 = clamp(c, board::kScreenW - 1);
        y1 = clamp(d, board::kScreenH - 1);
        n = k > kMaxSteps ? kMaxSteps : k;
        hold = got == 6;
        ease = eased;
        step = 0;
        lift = false;
        live = fresh = true;
        return true;
    }

    void release()
    {
        queued.clear();
        lift = live = fresh = down;
    }

    void drop()
    {
        queued.clear();
        live = down = lift = fresh = false;
    }

    void next()
    {
        while (!live && !queued.empty()) {
            std::pair<std::string, bool> s = queued.front();
            queued.erase(queued.begin());
            start(s.first.c_str(), s.second);
        }
        fresh = false;
    }

    bool refuse(const char* s)
    {
        refused++;
        log_info("funeos: drag line refused: %s\n", s);
        return false;
    }

    void read_fifo()
    {
        char b[kReadMax];
        ssize_t r = fd >= 0 ? ::read(fd, b, sizeof b) : -1;
        for (ssize_t i = 0; i < r; i++) {
            if (b[i] != '\n') {
                junk = junk || part.size() >= kLineMax;
                if (!junk)
                    part += b[i];
                continue;
            }
            if (junk)
                refuse("(over 128 bytes)");
            else
                line(part.c_str());
            part.clear();
            junk = false;
        }
    }

    static Event touch(Ev k, int64_t ms, int x, int y)
    {
        Event e{k, ms};
        e.px_x = fx_int(x);
        e.px_y = fx_int(y);
        e.ppu = tok::u;
        e.x = fx_div(e.px_x, tok::u);
        e.y = fx_div(e.px_y, tok::u);
        return e;
    }

    bool take(uint32_t frames, int64_t ms, int period_ms, Event& e)
    {
        if (!live || (!fresh && frames == seen && ms - last_ms < 2 * (int64_t)period_ms))
            return false;
        fresh = false;
        seen = frames;
        last_ms = ms;
        if (lift || step > n) {
            e = touch(Ev::TouchUp, ms, lift ? at_x : x1, lift ? at_y : y1);
            down = live = lift = false;
            next();
            return true;
        }
        if (step == 0) {
            at_x = x0;
            at_y = y0;
            e = touch(down ? Ev::TouchMove : Ev::TouchDown, ms, at_x, at_y);
            down = true;
        } else {
            fx f = ease ? curve(Curve::SmoothStep, fx_div(fx_int(step), fx_int(n))) : 0;
            at_x = ease ? x0 + fx_round(fx_mul(fx_int(x1 - x0), f)) : x0 + (x1 - x0) * step / n;
            at_y = ease ? y0 + fx_round(fx_mul(fx_int(y1 - y0), f)) : y0 + (y1 - y0) * step / n;
            e = touch(Ev::TouchMove, ms, at_x, at_y);
        }
        step++;
        if (step > n && hold) {
            live = false;
            next();
        }
        return true;
    }
};

}
