#include "sleep.h"

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <fcntl.h>
#include <sstream>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <vector>

#include "../board/board.h"
#include "../core/clock.h"
#include "../core/log.h"
#include "../core/logevent.h"
#include "../lib/util.h"
#include "sd.h"

namespace fd {

namespace {

std::string slurp(const std::string& path)
{
    std::vector<uint8_t> in;
    return read_file(path, in, 4 * kSleepLogCap) ? std::string(in.begin(), in.end()) : "";
}

bool number(const std::string& s, int64_t& out)
{
    std::string t = trim(s);
    if (t.empty() || t.size() > 18 || t.find_first_not_of("0123456789") != std::string::npos)
        return false;
    out = strtoll(t.c_str(), nullptr, 10);
    return true;
}

}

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

std::string kept_awake(const std::string& at, const std::string& own)
{
    std::string out, l;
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
        if (name != own)
            out += (out.empty() ? "" : " ") + name;
    }
    return out;
}

SleepPaths SleepPaths::at(const std::string& root, const std::string& data_dir)
{
    SleepPaths p;
    p.state = root + "/sys/power/state";
    p.count = root + "/sys/power/wakeup_count";
    p.epoch = root + "/sys/class/rtc/rtc0/since_epoch";
    p.alarm = root + "/sys/class/rtc/rtc0/wakealarm";
    p.log = data_dir + "/sleep.log";
    p.wake_irq = root + "/sys/power/pm_wakeup_irq";
    p.irqs = root + "/proc/interrupts";
    if (*board::kBtUart) {
        std::string tty = root + "/sys/class/tty/" + board::kBtUart + "/power/";
        p.tty_wake = tty + "wakeup";
        p.tty_count = tty + "wakeup_count";
    }
    p.spm_wake = root + board::kSpmWake;
    p.spm_lines = root + board::kSpmLines;
    p.spm_timer = root + board::kSpmTimer;
    if (*board::kUsbRoleRead && !board::kUsbHost) {
        p.usb_role = root + board::kUsbRoleRead;
        p.usb_set = root + board::kUsbRoleSet;
    }
    p.jack = *board::kJackWakeCount ? root + board::kJackWakeCount : "";
    return p;
}

int RealSleepIo::put(const std::string& path, const std::string& data)
{
    int fd = ::open(path.c_str(), O_WRONLY | O_CLOEXEC);
    if (fd < 0)
        return errno;
    ssize_t n = write(fd, data.data(), data.size());
    int e = n == (ssize_t)data.size() ? 0 : n < 0 ? errno : EIO;
    if (::close(fd) != 0 && !e)
        e = errno;
    return e;
}

std::string RealSleepIo::get(const std::string& path) { return read_small(path); }

int64_t RealSleepIo::boot_ms() { return clock_ms(CLOCK_BOOTTIME); }

int64_t RealSleepIo::mono_ms() { return clock_ms(CLOCK_MONOTONIC); }

int64_t RealSleepIo::wall() { return (int64_t)time(nullptr); }

void RealSleepIo::sync() { ::sync(); }

SleepLast Sleeper::check_last(int battery)
{
    struct Enter {
        int battery = -1;
        bool returned = false, reported = false, lost = false;
    };
    Enter last;
    bool seen = false;
    int64_t now = io_.wall();
    lost_n_ = 0;
    std::istringstream in(slurp(p_.log));
    std::string line;
    while (std::getline(in, line)) {
        std::istringstream ls(line);
        std::string wall, kind, a;
        ls >> wall >> kind;
        if (kind == "enter") {
            Enter n;
            std::string k, v;
            while (ls >> k) {
                if (k == "play")
                    continue;
                if (!(ls >> v))
                    break;
                if (k == "battery")
                    n.battery = atoi(v.c_str());
            }
            last = n;
            seen = true;
        } else if (!seen) {
            continue;
        } else if (kind == "wake" || (kind == "abort" && !last.reported)) {
            last.returned = true;
        } else if (kind == "latch" || kind == "last") {
            ls >> a;
            last.reported = true;
            last.lost = a != "battery";
            int64_t ago = now - atoll(wall.c_str());
            lost_n_ += last.lost && ago >= 0 && ago < kSleepLostAgainS;
        }
    }
    if (!seen || last.returned)
        return SleepLast::None;
    if (last.reported) {
        lost_ = last.lost;
        return SleepLast::None;
    }
    if ((last.battery >= 0 && last.battery <= kSleepBatteryDead) || (battery >= 0 && battery <= kSleepBatteryDead)) {
        log("last battery");
        return SleepLast::Battery;
    }
    lost_ = true;
    lost_n_++;
    log("last lost");
    return SleepLast::Lost;
}

void Sleeper::returned() { lost_ = false; }

int Sleeper::disarm() { return io_.put(p_.alarm, "0"); }

int Sleeper::arm(int64_t at)
{
    int e = io_.put(p_.alarm, std::to_string(at));
    if (e)
        return e;
    int64_t back = 0;
    return number(io_.get(p_.alarm), back) && back == at ? 0 : EIO;
}

int64_t Sleeper::armed()
{
    int64_t v = 0;
    return number(io_.get(p_.alarm), v) ? v : -1;
}

int64_t Sleeper::epoch()
{
    int64_t v = 0;
    return number(io_.get(p_.epoch), v) ? v : -1;
}

int64_t Sleeper::jack_wakes()
{
    int64_t v = 0;
    return !p_.jack.empty() && number(io_.get(p_.jack), v) ? v : -1;
}

int Sleeper::write_count(const std::string& count) { return io_.put(p_.count, trim(count)); }

int Sleeper::enter() { return io_.put(p_.state, "mem"); }

int Sleeper::guard(int64_t alarm_s)
{
    int64_t s = guard_s_ > 0 ? guard_s_ : alarm_s > 0 ? std::min(kSleepGuardS, alarm_s + kSleepGuardAfterS) : kSleepGuardS;
    int e = io_.put(p_.spm_timer, std::to_string(s));
    if (e)
        return e;
    int64_t back = 0;
    return number(io_.get(p_.spm_timer), back) && back == s ? 0 : EIO;
}

uint32_t Sleeper::spm_wake() { return (uint32_t)strtoul(trim(io_.get(p_.spm_wake)).c_str(), nullptr, 0); }

std::string Sleeper::spm_lines() { return trim(io_.get(p_.spm_lines)); }

int Sleeper::resume_key()
{
    if (!*board::kWakeKeyDev)
        return -1;
    int fd = ::open(board::kWakeKeyDev, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return -1;
    int code = ioctl(fd, _IOR('p', 3, uint32_t), nullptr);
    ::close(fd);
    return code > 0 ? code : -1;
}

void Sleeper::usb_back()
{
    if (p_.usb_role.empty() || trim(io_.get(p_.usb_role)) != "1")
        return;
    int e = io_.put(p_.usb_set, "0");
    if (!e)
        e = io_.put(p_.usb_set, "1");
    if (!e && trim(io_.get(p_.usb_role)) != "0")
        e = EIO;
    if (!e)
        return;
    log("usb host " + std::to_string(e));
    log_event("funeos: usb stays in host mode after a sleep, error %d\n", e);
}

void Sleeper::mark_rtc()
{
    rtc0_ = -1;
    if (board::kWakeIrqRtc.empty())
        return;
    read_irqs();
    rtc0_ = rtc_n_;
    cols0_ = rtc_cols_;
}

void Sleeper::read_irqs()
{
    irq_rtc_.clear();
    irq_bt_.clear();
    irq_key_.clear();
    irq_nest_.clear();
    rtc_n_ = -1;
    rtc_cols_ = 0;
    std::string all = io_.get(p_.irqs), line;
    std::istringstream in(all);
    std::vector<std::string> chips;
    auto ends = [&](const std::string& tail) {
        std::string t = trim(line);
        return t.size() >= tail.size() && t.compare(t.size() - tail.size(), tail.size(), tail) == 0;
    };
    auto names = [&](const auto& set) {
        for (const char* name : set) {
            std::string tail = std::string(" ") + name;
            if (ends(tail) || trim(line).find(tail + ",") != std::string::npos)
                return true;
        }
        return false;
    };
    auto irq_of = [&] {
        int irq = atoi(line.c_str());
        size_t k = line.find(':');
        return k != std::string::npos && trim(line.substr(0, k)) == std::to_string(irq) ? irq : -1;
    };
    while (std::getline(in, line)) {
        irqs_ = true;
        int irq = irq_of();
        if (irq < 0)
            continue;
        if (names(board::kWakeIrqRtc)) {
            irq_rtc_.push_back(irq);
            std::istringstream cols(line.substr(line.find(':') + 1));
            std::string c;
            int64_t v = 0;
            rtc_n_ = std::max<int64_t>(rtc_n_, 0);
            while (cols >> c && number(c, v)) {
                rtc_n_ += v;
                rtc_cols_++;
            }
            if (cols && std::find(chips.begin(), chips.end(), c) == chips.end())
                chips.push_back(c);
        }
        if (names(board::kWakeIrqBt))
            irq_bt_.push_back(irq);
        if (names(board::kWakeIrqKey))
            irq_key_.push_back(irq);
    }
    std::istringstream again(all);
    while (!chips.empty() && std::getline(again, line)) {
        int irq = irq_of();
        for (const std::string& chip : chips)
            if (irq >= 0 && ends(" " + chip))
                irq_nest_.push_back(irq);
    }
}

WakeIrq Sleeper::wake_irq()
{
    int64_t n = 0, before = rtc0_;
    int cols = cols0_;
    rtc0_ = -1;
    if ((board::kWakeIrqRtc.empty() && board::kWakeIrqBt.empty() && board::kWakeIrqKey.empty()) ||
        !number(io_.get(p_.wake_irq), n))
        return WakeIrq::None;
    auto in = [&](const std::vector<int>& v) { return std::find(v.begin(), v.end(), (int)n) != v.end(); };
    bool fresh = !irqs_;
    if (fresh)
        read_irqs();
    if (!fresh && !in(irq_rtc_) && !in(irq_bt_) && !in(irq_key_))
        read_irqs();
    if (in(irq_rtc_) || in(irq_bt_) || in(irq_key_) || !in(irq_nest_) || before < 0 || rtc_n_ <= before ||
        rtc_cols_ != cols)
        return in(irq_rtc_) ? WakeIrq::Rtc : in(irq_bt_) ? WakeIrq::Bt : in(irq_key_) ? WakeIrq::Key : WakeIrq::Other;
    log_event("funeos: sleep wake irq %lld, rtc by count %lld to %lld\n", (long long)n, (long long)before,
              (long long)rtc_n_);
    return WakeIrq::Rtc;
}

bool Sleeper::tty_wake() { return !p_.tty_wake.empty() && trim(io_.get(p_.tty_wake)) == "enabled"; }

std::string Sleeper::tty_count() { return p_.tty_count.empty() ? "" : trim(io_.get(p_.tty_count)); }

bool capped_append(const std::string& path, const std::string& line, size_t cap, mode_t mode)
{
    struct stat st{};
    if (stat(path.c_str(), &st) == 0 && (size_t)st.st_size >= cap) {
        std::vector<uint8_t> in;
        std::string all = read_file(path, in, 4 * cap) ? std::string(in.begin(), in.end()) : "";
        size_t from = all.find('\n', all.size() / 2);
        std::string keep = from == std::string::npos ? "" : all.substr(from + 1);
        write_atomic(path, keep.data(), keep.size(), "", mode);
    }
    std::string out = line + "\n";
    int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, mode);
    if (fd < 0)
        return false;
    bool ok = write(fd, out.data(), out.size()) == (ssize_t)out.size();
    ok = fsync(fd) == 0 && ok;
    ::close(fd);
    return ok;
}

void Sleeper::log(const std::string& line)
{
    capped_append(p_.log, std::to_string(io_.wall()) + " " + line, kSleepLogCap, board::kDataMode);
}

}
