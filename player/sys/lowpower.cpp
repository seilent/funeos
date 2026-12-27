#include "lowpower.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <functional>
#include <sstream>
#include <sys/mount.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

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
    kSaidLift = 4096,
    kSaidDeep = 8192
};

constexpr const char* kDmaBlocks = "disable 12";
constexpr const char* kDmaPasses = "enable 12";
constexpr int64_t kGpuFirstMs = 2000, kGpuSureMs = 1000, kGpuEachMs = 60000;
constexpr useconds_t kGpuSettleMs = 100;
constexpr int64_t kRestMs = 15000, kRestAgainMs = 1000, kRestLongMs = 60000, kDeepAgainMs = 15000;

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

namespace {

int in_debugfs(const std::string& mounts, const std::string& dir, const std::function<int(const std::string&)>& f)
{
    auto leave = [&] {
        umount2(dir.c_str(), MNT_DETACH);
        rmdir(dir.c_str());
    };
    std::istringstream in(read_small(mounts));
    std::string dev, at, type, rest;
    while (in >> dev >> at >> type && std::getline(in, rest))
        if (type == "debugfs") {
            int e = f(at);
            if (at == dir)
                leave();
            return e;
        }
    if (mkdir(dir.c_str(), 0700) != 0 && errno != EEXIST)
        return errno;
    int e = 0;
    if (mount("debugfs", dir.c_str(), "debugfs", MS_NOSUID | MS_NODEV | MS_NOEXEC, "mode=0700") != 0)
        e = errno;
    else
        e = f(dir);
    leave();
    return e;
}

}

struct GpuLeft::Clear {
    std::string mounts, dir;
    std::atomic<bool> off{true}, done{false};
    std::atomic<int> err{0};

    int put(const std::string& at)
    {
        int fd = ::open((at + "/mali/power/always_on").c_str(), O_WRONLY | O_CLOEXEC);
        if (fd < 0)
            return errno;
        int e = ECANCELED;
        if (off.load()) {
            e = fd_write(fd, "1");
            usleep(kGpuSettleMs * 1000);
            int z = fd_write(fd, "0");
            e = e ? e : z;
        }
        ::close(fd);
        return e;
    }

    int run()
    {
        return in_debugfs(mounts, dir, [this](const std::string& at) { return put(at); });
    }
};

GpuLeft::GpuLeft(SleepIo& io, const std::string& root, const std::string& run)
    : io_(io), clocks_(root + "/proc/clkmgr/clk_test"), irqs_(root + "/proc/interrupts"),
      mounts_(root + "/proc/mounts"), dir_(run + "/gpu-debug")
{
}

GpuLeft::~GpuLeft() { stop(); }

void GpuLeft::stop()
{
    if (job_)
        job_->off.store(false);
    if (th_.joinable())
        th_.detach();
    job_.reset();
    due_ = -1;
    ended_ = true;
}

bool GpuLeft::busy() const { return job_ && !job_->done.load(); }

GpuLeft::Clocks GpuLeft::read()
{
    Clocks c;
    std::string l;
    std::istringstream in(io_.get(clocks_));
    while (std::getline(in, l)) {
        char state[5] = "", name[32] = "";
        if (sscanf(l.c_str(), "[ %*d,%*d, %4[^, ], %*x, %31[^, ]", state, name) != 2)
            continue;
        std::string n = name;
        bool on = !strcmp(state, "ON");
        if (n == "MT_CG_MFG_G3D")
            c.gpu = on;
        else if (n == "MT_CG_DISP0_SMI_COMMON")
            c.common = on;
        else if (n == "MT_CG_DISP0_SMI_LARB0")
            c.larb = on;
    }
    if (!c.left())
        return c;
    std::istringstream all(io_.get(irqs_));
    while (std::getline(all, l))
        if (size_t at = l.find(':'); at != std::string::npos && l.find("Mali") != std::string::npos) {
            std::istringstream row(l.substr(at + 1));
            for (uint64_t n; row >> n;)
                c.irqs += n;
        }
    return c;
}

void GpuLeft::clear()
{
    job_ = std::make_shared<Clear>();
    job_->mounts = mounts_;
    job_->dir = dir_;
    th_ = std::thread([j = job_] {
        j->err.store(j->run());
        j->done.store(true);
    });
    plat::name_thread(th_.native_handle(), "fd-gpuoff");
}

void GpuLeft::cleared(const Clocks& c)
{
    int e = job_->err.load();
    done_ = c.gpu;
    log_event("funeos: gpu left on with the screen off, %s%s%s\n",
              done_ ? "still on" : e ? "off by itself" : "cleared", e ? ": " : "", e ? strerror(e) : "");
}

void GpuLeft::tick(const IdleFacts& f, int64_t now)
{
    if (ended_)
        return;
    if (job_ && !job_->done.load()) {
        if (f.screen_on) {
            job_->off.store(false);
            off_ = after_ = own_ = looked_ = false;
        } else {
            own_ = !f.playing;
            if (now >= due_)
                due_ = now + kGpuSureMs;
        }
        return;
    }
    if (th_.joinable())
        th_.join();
    if (f.screen_on) {
        off_ = sure_ = after_ = done_ = own_ = looked_ = false;
        due_ = -1;
        job_.reset();
        return;
    }
    if (!off_) {
        off_ = true;
        from_ = now;
        due_ = now + kGpuFirstMs;
    }
    own_ = !f.playing && !done_;
    if (now < due_ || done_)
        return;
    due_ = now + (f.drawn || looked_ ? kGpuEachMs : kGpuSureMs);
    if (!f.drawn)
        return;
    Clocks c = read();
    if (after_) {
        after_ = false;
        cleared(c);
        looked_ = true;
        own_ = own_ && !done_;
        job_.reset();
        return;
    }
    bool still = sure_ && c.left() && c.irqs == seen_.irqs;
    sure_ = c.left() && !sure_;
    seen_ = c;
    looked_ = looked_ || !c.left() || now - from_ >= kGpuEachMs;
    if (sure_ || !looked_)
        due_ = now + kGpuSureMs;
    if (!still)
        return;
    if (c.gpu) {
        after_ = true;
        due_ = now + kGpuSureMs;
        clear();
    } else {
        done_ = looked_ = true;
        own_ = false;
        if (!said_)
            log_event("funeos: smi clock on with the screen off, the gpu and the display off\n");
        said_ = true;
    }
}

void GpuLeft::woke(int64_t now)
{
    if (!off_ || done_)
        return;
    sure_ = looked_ = false;
    from_ = now;
    due_ = now + kGpuFirstMs;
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
    : s_(p, io), io_(io), gpu_(io, root, run), sh_(std::make_shared<Shared>())
{
    dpidle_ = root + board::kIdleNodes.dpidle;
    cpulimit_ = root + board::kIdleNodes.cpulimit;
    lock_ = root + "/sys/power/wake_lock";
    unlock_ = root + "/sys/power/wake_unlock";
    fb_sleep_ = root + "/sys/power/wait_for_fb_sleep";
    fb_wake_ = root + "/sys/power/wait_for_fb_wake";
    state_file_ = run + "/funeos.lowpower";
    mounts_ = root + "/proc/mounts";
    idles_ = root + "/sys/power/idle_state";
    debug_dir_ = run + "/sleep-debug";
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
                plat::wake_signal(sh->wake);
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
    gpu_.stop();
    relock();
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

void LowPower::deep(bool on)
{
    if (on != deep_ && dma_blocks(!on)) {
        deep_ = on;
        deeps0_ = -1;
        log_event("funeos: screen off idle deep idle %s\n", on ? "on, nothing plays" : "off");
    }
    if (deep_)
        put(dpidle_, "1", kSaidDeep, "dpidle_state");
}

bool LowPower::down() const
{
    return engaged_ && !broken_ && sh_->sleeps.load() != sleeps0_ && gpu_.looked() && !gpu_.busy();
}

int64_t LowPower::deeps()
{
    std::string all = io_.get(idles_);
    size_t k = all.find("dpidle_cnt[0]=");
    return k == std::string::npos ? -1 : strtoll(all.c_str() + k + 14, nullptr, 10);
}

bool LowPower::settled()
{
    if (!unsettled_)
        return true;
    if (!deep_)
        return false;
    int64_t n = deeps();
    if (deeps0_ < 0)
        deeps0_ = n;
    unsettled_ = n <= deeps0_;
    return !unsettled_;
}

bool LowPower::relock()
{
    bool was = loose_;
    parked_ = loose_ = false;
    return !was || put(lock_, kIdleLock, kSaidLock, "wake_lock");
}

int LowPower::park()
{
    if (!down() || parked_)
        return EBUSY;
    settle();
    if (mode_ || alarm_)
        return EIO;
    parked_ = true;
    save();
    return 0;
}

int LowPower::let_go()
{
    if (!parked_)
        return ECANCELED;
    int e = io_.put(unlock_, kIdleLock);
    loose_ = !e;
    return e;
}

void LowPower::take_back()
{
    if (!parked_)
        return;
    gpu_.woke(io_.mono_ms());
    bool held = relock();
    if (held)
        return;
    broken_ = true;
    if (engaged_)
        release(io_.mono_ms());
}

std::string LowPower::holders()
{
    std::string out;
    int e = in_debugfs(mounts_, debug_dir_, [&](const std::string& at) {
        std::string l;
        std::istringstream in(read_small(at + "/wakeup_sources"));
        std::getline(in, l);
        while (std::getline(in, l)) {
            std::istringstream row(l);
            std::vector<std::string> w;
            for (std::string x; row >> x;)
                w.push_back(x);
            if (w.size() < 9 || w[w.size() - 5] == "0")
                continue;
            std::string name = w.size() == 9 ? "unnamed" : w[0];
            for (size_t i = 1; i + 9 < w.size(); i++)
                name += "_" + w[i];
            if (name != kIdleLock)
                out += (out.empty() ? "" : " ") + name;
        }
        std::istringstream st(read_small(at + "/suspend_stats"));
        while (std::getline(st, l))
            if (size_t k = l.find("last_failed_dev:"); k != std::string::npos) {
                std::string dev = trim(l.substr(k + 16));
                if (!dev.empty())
                    out += (out.empty() ? "refused_by_" : " refused_by_") + dev;
                break;
            }
        return 0;
    });
    return e ? std::string("unread: ") + strerror(e) : out.empty() ? "nothing" : out;
}

void LowPower::starts()
{
    take_back();
    deep(false);
    quiet_ = -1;
    unsettled_ = true;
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
    if (!engaged_ || parked_)
        return;
    int m = !tripped_ && !f.screen_on && f.idle && !f.radios && !f.keys ? 1 : 0;
    bool rests = !m && !f.playing && !f.on && !f.open && !f.screen_on;
    unsettled_ = unsettled_ || f.playing || f.on || f.open;
    bool clears = gpu_.busy();
    if (!rests || clears) {
        deep(false);
        quiet_ = rests ? now + kIdlePollMs : -1;
    } else if (quiet_ < 0) {
        quiet_ = now;
    }
    if (m != mode_)
        set_mode(m, f, now);
    if (rests && !clears && !mode_ && now >= quiet_) {
        deep(true);
        quiet_ = now + kDeepAgainMs;
    }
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
    deep(false);
    deep_ = false;
    due_ = quiet_ = -1;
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
    relock();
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
    if (!parked_)
        gpu_.tick(f, now);
    reap(now);
    if (f.screen_on) {
        done_ = false;
        rest_ = -1;
        if (engaged_)
            release(now);
        return;
    }
    bool owed = !engaged_ && !done_ && !broken_ && !sh_->fb_end.load();
    if (owed && rest_ < 0)
        rest_ = rest0_ = now + kRestMs;
    bool rest = now >= rest_ || (owed && f.dark && !f.playing && rest_ == rest0_);
    if (owed && !hold_ && !on_.joinable() && f.dark && !f.boost && ((f.on && f.full) || rest))
        engage(now);
    if (!owed || done_)
        rest_ = -1;
    else if (rest)
        rest_ = now + (now - rest0_ < kRestLongMs ? kRestAgainMs : kRestLongMs);
    bool is = down();
    if (is && !was_down_)
        plat::wake_signal(sh_->wake);
    was_down_ = is;
    if (!engaged_ || parked_)
        return;
    idle(f, now);
    if (due_ >= 0 && now >= due_)
        due(f, now);
}

}
