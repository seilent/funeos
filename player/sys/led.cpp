#include "led.h"

#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <strings.h>
#include <fcntl.h>
#include <unistd.h>

#include "../board/board.h"
#include "../lib/util.h"

namespace fd {

namespace {

LedSlot rate_slot(uint32_t r)
{
    if (r == 0)
        return LedSlot::Idle;
    if (r <= 48000)
        return LedSlot::UpTo48k;
    if (r <= 192000)
        return LedSlot::UpTo192k;
    if (r <= 2822399)
        return LedSlot::Higher;
    return LedSlot::Dsd;
}

LedSlot codec_slot(const std::string& c)
{
    auto starts = [&c](const char* p) { return strncasecmp(c.c_str(), p, strlen(p)) == 0; };
    if (starts("aac") || starts("aptx"))
        return LedSlot::Aac;
    if (starts("ldac"))
        return LedSlot::Ldac;
    return LedSlot::Sbc;
}

constexpr int kSlotIds[kLedSlots] = {1, 2, 3, 4, kLedLamp, 8, 9, 10, 1, 1, 6};
static_assert(board::kLedDefaults.size() == (size_t)kLedSlots);

constexpr int kLedRegsLen = 20;

constexpr bool led_blocks_hold()
{
    for (const auto& row : board::kLedLights)
        for (uint8_t b : row)
            if (b >= board::kLedBlocks.size())
                return false;
    return true;
}

constexpr int led_top()
{
    return board::kLedKind == board::LedKind::Pwm2   ? (int)board::kLedPwm.size() - 1
           : board::kLedKind == board::LedKind::Regs ? (int)board::kLedRegs.size() - 1
                                                     : board::kLedPatterns;
}

constexpr bool led_ids_hold()
{
    if (!board::kLed[0])
        return true;
    int c = 0;
    for (int id : kSlotIds)
        if (id != kLedLamp && id > c)
            c = id;
    for (const board::LedPick& p : board::kLedPicks)
        if (p.id != kLedLamp && p.id > c)
            c = p.id;
    if (!board::kLedLampLevels && kLedLamp > led_top())
        return false;
    for (const auto& row : board::kLedLights)
        for (uint8_t b : row) {
            if (b >= board::kLedBlocks.size())
                return false;
            const board::LedLight& l = board::kLedBlocks[b];
            if (l.base < 0 || l.base + c > led_top() || (board::kLedLampLevels && (l.lamp < 0 || l.lamp > led_top())))
                return false;
        }
    return true;
}

constexpr bool led_regs_hold()
{
    for (const char* row : board::kLedRegs) {
        int n = 0;
        for (; row[n]; n++)
            if (n >= kLedRegsLen || !((row[n] >= '0' && row[n] <= '9') || (row[n] >= 'A' && row[n] <= 'F')))
                return false;
        if (n != kLedRegsLen)
            return false;
    }
    return board::kLedRegs.empty() == (board::kLedKind != board::LedKind::Regs);
}

static_assert(led_regs_hold(), "a register row is 20 hex digits, the kernel driver panics on any other text");
static_assert(led_blocks_hold(), "every kLedLights entry indexes inside kLedBlocks");
static_assert(led_ids_hold(), "every id led_id returns is inside the board's LED rows");

}

LedSlot led_slot(const LedState& s)
{
    if (s.usb_live)
        return LedSlot::Usb;
    if (s.phone)
        return LedSlot::Phone;
    if (s.playing && !s.bt_codec.empty())
        return codec_slot(s.bt_codec);
    if (s.playing && s.dsd)
        return LedSlot::Dsd;
    if (s.playing)
        return rate_slot(s.rate);
    if (s.charging)
        return LedSlot::Charging;
    return LedSlot::Idle;
}

int led_color(LedSlot slot, int8_t pick)
{
    int p = pick < (int)board::kLedPicks.size() ? pick : -1;
    if (p < 0 && (slot == LedSlot::Phone || slot == LedSlot::Usb))
        return -1;
    int c = kSlotIds[(size_t)slot];
    if constexpr (!board::kLedPicks.empty())
        if (p >= 0)
            c = board::kLedPicks[(size_t)p].id;
    return c;
}

bool led_dims(LedSlot slot, int8_t pick)
{
    int c = led_color(slot, pick);
    return c > 0 && c != kLedPulse && (c != kLedLamp || board::kLedLampLevels);
}

int led_id(const LedState& s)
{
    if (s.level == LedLevel::Off)
        return 0;
    LedSlot slot = s.show >= 0 && s.show < kLedSlots ? (LedSlot)s.show : led_slot(s);
    int c = led_color(slot, s.pick[(size_t)slot]);
    if (c < 0) {
        slot = rate_slot(slot == LedSlot::Phone ? (s.phone ? s.phone_rate : 0) : (s.usb_live ? s.usb_rate : 0));
        c = led_color(slot, s.pick[(size_t)slot]);
    }
    if (c == 0 || (c == kLedLamp && !board::kLedLampLevels))
        return c;
    auto index = [](LedLevel l) { return l == LedLevel::High ? 0 : l == LedLevel::Mid ? 1 : 2; };
    int step = c == kLedPulse ? 0 : index(s.levels[(size_t)slot]);
    const board::LedLight& b = board::kLedBlocks[board::kLedLights[(size_t)index(s.level)][(size_t)step]];
    return c == kLedLamp ? b.lamp : b.base + c;
}

Led::~Led() { close(-1); }

void Led::open(const std::string& path, const char* const* rows, size_t n, int retry_ms)
{
    close(-1);
    if (path.empty())
        return;
    s_ = std::make_shared<Shared>();
    s_->path = path;
    s_->rows.assign(rows, rows + n);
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
    if (!s_->ok)
        return true;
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
                const char* v = b;
                if (s->rows.empty())
                    snprintf(b, sizeof b, "%d\n", id);
                else
                    v = s->rows[(size_t)id < s->rows.size() ? (size_t)id : 0];
                size_t n = strlen(v);
                ok = pwrite_at(fd, v, n, 0) == (ssize_t)n;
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
        if (opened || err != ENOENT) {
            fprintf(stderr, "funeos: led %s write %d failed: %s, led stopped\n", bad.c_str(), id, strerror(err));
            s->ok = false;
            s->cv.notify_all();
            break;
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
        if (pwrite_at(s.fds[i], v, n, 0) == (ssize_t)n)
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
