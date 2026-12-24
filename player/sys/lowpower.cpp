#include "lowpower.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <unistd.h>

#include "../board/board.h"
#include "../core/log.h"
#include "../core/logevent.h"
#include "../core/plat.h"
#include "../lib/util.h"

namespace fd {

namespace {

enum Said : unsigned {
    kSaidLock = 1,
    kSaidMem = 2,
    kSaidMode = 4,
    kSaidLimit = 8,
    kSaidAlarm = 16,
    kSaidOn = 32,
    kSaidUnlock = 64,
    kSaidFb = 128,
    kSaidState = 256,
    kSaidClear = 512,
    kSaidOpen = 1024,
    kSaidShut = 2048,
    kSaidLift = 4096
};

constexpr const char* kDmaBlocks = "disable 12";
constexpr const char* kDmaPasses = "enable 12";

int number(const std::string& s)
{
    std::string t = trim(s);
    if (t.empty() || t.size() > 9 || t.find_first_not_of("0123456789") != std::string::npos)
        return 0;
    return atoi(t.c_str());
}

int fd_write(int fd, const char* v)
{
    size_t n = strlen(v);
    ssize_t w = write(fd, v, n);
    return w == (ssize_t)n ? 0 : w < 0 ? errno : EIO;
}

}

struct LowPower::Shared {
    RealSleepIo io;
    plat::WakeFd wake = plat::wake_open();
    std::atomic<uint32_t> sleeps{0}, wakes{0};
    std::atomic<bool> fb_end{false}, on_done{false};
    std::atomic<int> on_err{0}, unlock_err{0};
    ~Shared()
    {
        if (plat::wake_ok(wake))
            plat::wake_close(wake);
    }
};

LowPower::LowPower(const SleepPaths& p, SleepIo& io, const std::string& root, const std::string& run)
    : s_(p, io), io_(io), sh_(std::make_shared<Shared>())
{
    dpidle_ = root + board::kIdleNodes.dpidle;
    cpulimit_ = root + board::kIdleNodes.cpulimit;
    lock_ = root + "/sys/power/wake_lock";
    unlock_ = root + "/sys/power/wake_unlock";
    fb_sleep_ = root + "/sys/power/wait_for_fb_sleep";
    fb_wake_ = root + "/sys/power/wait_for_fb_wake";
    state_file_ = run + "/funeos.lowpower";
    found_ = number(io_.get(run + "/funeos.cpulimit"));
    if (!found_)
        found_ = number(io_.get(cpulimit_));
    if (!found_)
        fprintf(stderr, "funeos: screen off idle: no found cpu_num_limit, the limit stays as it is\n");
    limit_ = found_;
    if (!plat::wake_ok(sh_->wake)) {
        fprintf(stderr, "funeos: screen off idle: no wake fd, the form stays off\n");
        broken_ = true;
    } else {
        std::shared_ptr<Shared> sh = sh_;
        std::string asleep = fb_sleep_, awake = fb_wake_;
        fb_ = std::thread([sh, asleep, awake] {
            while (!sh->io.get(asleep).empty()) {
                sh->sleeps.fetch_add(1);
                if (sh->io.get(awake).empty())
                    break;
                sh->wakes.fetch_add(1);
                plat::wake_signal(sh->wake);
            }
            sh->fb_end.store(true);
            plat::wake_signal(sh->wake);
        });
        plat::name_thread(fb_.native_handle(), "fd-lpfb");
    }
    dma_blocks(false);
    save();
}

LowPower::~LowPower() { stop(); }

void LowPower::close_power()
{
    if (power_fd_ < 0)
        return;
    ::close(power_fd_);
    power_fd_ = -1;
}

void LowPower::stop()
{
    engaged_ = tripped_ = false;
    settle();
    save();
    close_power();
    if (on_.joinable()) {
        if (sh_->on_done.load())
            on_.join();
        else
            on_.detach();
    }
    if (fb_.joinable())
        fb_.detach();
}

int LowPower::event_fd() const { return plat::wake_ok(sh_->wake) ? plat::wake_fd(sh_->wake) : -1; }

bool LowPower::once(unsigned bit)
{
    bool first = !(said_ & bit);
    said_ |= bit;
    return first;
}

bool LowPower::put(const std::string& path, const std::string& v, unsigned bit, const char* what)
{
    int e = io_.put(path, v);
    if (!e)
        return true;
    if (once(bit))
        fprintf(stderr, "funeos: screen off idle: %s %s not written: %s\n", what, v.c_str(), strerror(e));
    return false;
}

bool LowPower::dma_blocks(bool on)
{
    return put(dpidle_, on ? kDmaBlocks : kDmaPasses, on ? kSaidShut : kSaidLift, "dpidle_state");
}

void LowPower::save()
{
    char b[128];
    int n = snprintf(b, sizeof b, "engaged %d mode %d limit %d alarm %lld writes %u trips %u\n", engaged_ ? 1 : 0,
                     mode_, limit_, (long long)alarm_, writes_, trips_);
    if (n > 0 && !write_atomic(state_file_, b, (size_t)n) && once(kSaidState))
        fprintf(stderr, "funeos: screen off idle: %s not written\n", state_file_.c_str());
}

void LowPower::idle(const IdleFacts& f, int64_t now)
{
    if (!engaged_)
        return;
    int m = !tripped_ && !f.screen_on && f.idle && !f.radios && !f.keys ? 1 : 0;
    if (m != mode_)
        set_mode(m, f, now);
    int l = f.on && f.deep ? 1 : found_;
    if (found_ && l != limit_ && put(cpulimit_, std::to_string(l), kSaidLimit, "cpu_num_limit")) {
        limit_ = l;
        log_event("funeos: screen off idle cpu_num_limit %d\n", l);
        save();
    }
}

void LowPower::set_mode(int m, const IdleFacts& f, int64_t now)
{
    if (m && !arm(f, now))
        return;
    if (!m)
        dma_blocks(true);
    if (!put(dpidle_, m ? "mode 1" : "mode 0", kSaidMode, "dpidle_state"))
        return;
    if (m)
        dma_blocks(false);
    mode_ = m;
    writes_++;
    if (!m)
        due_ = -1;
    log_event("funeos: screen off idle mode %d, %u writes\n", m, writes_);
    save();
}

bool LowPower::arm(const IdleFacts& f, int64_t now)
{
    int e = s_.disarm();
    int64_t wall = e ? -1 : s_.epoch();
    int64_t secs = std::max<int64_t>(1, (f.ring_ms + int64_t(board::kLpaNoStepMs) + 999) / 1000);
    if (!e && wall < 0)
        e = EIO;
    if (!e)
        e = s_.arm(wall + secs);
    if (e) {
        if (once(kSaidAlarm))
            fprintf(stderr, "funeos: screen off idle: wakealarm not armed: %s, mode 1 not written\n", strerror(e));
        alarm_ = 0;
        due_ = -1;
        return false;
    }
    alarm_ = wall + secs;
    due_ = now + (secs - 1) * 1000;
    steps0_ = f.steps;
    return true;
}

void LowPower::due(const IdleFacts& f, int64_t now)
{
    int64_t wall = s_.epoch();
    if (wall >= 0 && wall < alarm_) {
        due_ = now + kIdlePollMs;
        return;
    }
    due_ = -1;
    if (!mode_) {
        alarm_ = 0;
        save();
        return;
    }
    if (f.steps != steps0_) {
        if (!arm(f, now))
            set_mode(0, f, now);
        save();
        return;
    }
    alarm_ = 0;
    trips_++;
    tripped_ = true;
    set_mode(0, f, now);
    fprintf(stderr, "funeos: screen off idle: no low power step by the alarm, steps %u, remaining %lld ms, mode 0\n",
            f.steps, (long long)f.remaining_ms);
    save();
}

void LowPower::engage(int64_t now)
{
    done_ = true;
    power_fd_ = ::open(s_.paths().state.c_str(), O_WRONLY | O_CLOEXEC);
    if (power_fd_ < 0) {
        int e = errno;
        broken_ = true;
        if (once(kSaidOpen))
            fprintf(stderr, "funeos: screen off idle: %s not opened: %s\n", s_.paths().state.c_str(), strerror(e));
        return;
    }
    if (!put(lock_, kIdleLock, kSaidLock, "wake_lock")) {
        broken_ = true;
        close_power();
        return;
    }
    if (!dma_blocks(true)) {
        broken_ = true;
        close_power();
        put(unlock_, kIdleLock, kSaidUnlock, "wake_unlock");
        return;
    }
    sleeps0_ = sh_->sleeps.load();
    wakes0_ = sh_->wakes.load();
    if (int e = fd_write(power_fd_, "mem")) {
        broken_ = true;
        if (once(kSaidMem))
            fprintf(stderr, "funeos: screen off idle: state mem not written: %s\n", strerror(e));
        close_power();
        dma_blocks(false);
        put(unlock_, kIdleLock, kSaidUnlock, "wake_unlock");
        return;
    }
    engaged_ = hold_ = true;
    log_event("funeos: screen off idle engaged at %lld ms\n", (long long)now);
    save();
}

void LowPower::settle()
{
    due_ = -1;
    if (mode_) {
        dma_blocks(true);
        if (put(dpidle_, "mode 0", kSaidMode, "dpidle_state")) {
            mode_ = 0;
            writes_++;
        }
    }
    if (found_ && limit_ != found_ && put(cpulimit_, std::to_string(found_), kSaidLimit, "cpu_num_limit"))
        limit_ = found_;
    if (alarm_) {
        int e = s_.disarm();
        if (!e)
            alarm_ = 0;
        else if (once(kSaidClear))
            fprintf(stderr, "funeos: screen off idle: wakealarm not cleared: %s\n", strerror(e));
    }
}

void LowPower::release(int64_t now)
{
    engaged_ = tripped_ = false;
    settle();
    on_at_ = now;
    sh_->on_done.store(false);
    std::shared_ptr<Shared> sh = sh_;
    std::string unlock = unlock_;
    int fd = power_fd_;
    power_fd_ = -1;
    on_ = std::thread([sh, fd, unlock] {
        int e = fd_write(fd, "on");
        ::close(fd);
        sh->on_err.store(e);
        sh->unlock_err.store(e ? 0 : sh->io.put(unlock, kIdleLock));
        sh->on_done.store(true);
        plat::wake_signal(sh->wake);
    });
    plat::name_thread(on_.native_handle(), "fd-lpon");
    log_event("funeos: screen off idle released, %u mode writes, %u trips\n", writes_, trips_);
    save();
}

void LowPower::reap(int64_t now)
{
    if (!on_.joinable() || !sh_->on_done.load())
        return;
    on_.join();
    int e = sh_->on_err.load(), u = sh_->unlock_err.load();
    if (e) {
        broken_ = true;
        if (once(kSaidOn))
            fprintf(stderr, "funeos: screen off idle: state on not written: %s, funeos-lp kept\n", strerror(e));
        return;
    }
    dma_blocks(false);
    if (u && once(kSaidUnlock))
        fprintf(stderr, "funeos: screen off idle: wake_unlock %s not written: %s\n", kIdleLock, strerror(u));
    log_event("funeos: screen off idle on returned %lld ms after the screen on\n", (long long)(now - on_at_));
    if (hold_ && sh_->sleeps.load() == sleeps0_) {
        hold_ = false;
        log_event("funeos: screen off idle: the early suspend did not run, panel back with on\n");
    }
}

void LowPower::drain(int64_t now)
{
    plat::wake_drain(event_fd());
    if (hold_ && sh_->wakes.load() != wakes0_) {
        hold_ = false;
        log_event("funeos: screen off idle panel back %lld ms after the screen on\n", (long long)(now - on_at_));
    }
    if (sh_->fb_end.load() && once(kSaidFb))
        fprintf(stderr, "funeos: screen off idle: %s or %s not read, the form stays off\n", fb_sleep_.c_str(),
                fb_wake_.c_str());
    reap(now);
    if (hold_ && sh_->fb_end.load() && !engaged_ && !on_.joinable() && !broken_) {
        hold_ = false;
        log_event("funeos: screen off idle: no fb wake read, panel back with on\n");
    }
}

void LowPower::tick(const IdleFacts& f, int64_t now)
{
    reap(now);
    if (f.screen_on) {
        done_ = false;
        if (engaged_)
            release(now);
        return;
    }
    if (!engaged_ && !done_ && !broken_ && !hold_ && !on_.joinable() && !sh_->fb_end.load() && f.dark && !f.boost &&
        f.on && f.full)
        engage(now);
    if (!engaged_)
        return;
    idle(f, now);
    if (due_ >= 0 && now >= due_)
        due(f, now);
}

}
