#include "sleep.h"

#include <cerrno>
#include <cstdlib>
#include <fcntl.h>
#include <sstream>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <vector>

#include "../lib/util.h"
#include "sd.h"

namespace fd {

namespace {

int64_t clock_ms(clockid_t id)
{
    timespec t{};
    clock_gettime(id, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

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

SleepPaths SleepPaths::at(const std::string& root, const std::string& data_dir, const std::string& dev_dir)
{
    SleepPaths p;
    p.state = root + "/sys/power/state";
    p.count = root + "/sys/power/wakeup_count";
    p.epoch = root + "/sys/class/rtc/rtc0/since_epoch";
    p.alarm = root + "/sys/class/rtc/rtc0/wakealarm";
    p.log = data_dir + "/sleep.log";
    p.hung = dev_dir + "/sleep.hung";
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

SleepLatch Sleeper::check_last(int battery)
{
    struct Enter {
        int battery = -1;
        bool returned = false, reported = false, dead = false;
    };
    std::vector<Enter> enters;
    std::istringstream in(slurp(p_.log));
    std::string line;
    while (std::getline(in, line)) {
        std::istringstream ls(line);
        std::string wall, kind, a;
        ls >> wall >> kind;
        if (kind == "enter") {
            Enter n;
            std::string k, v;
            while (ls >> k >> v)
                if (k == "battery")
                    n.battery = atoi(v.c_str());
            enters.push_back(n);
        } else if (enters.empty()) {
            continue;
        } else if (kind == "wake" || kind == "abort") {
            enters.back().returned = true;
        } else if (kind == "latch") {
            ls >> a;
            enters.back().reported = true;
            enters.back().dead = a == "battery";
        }
    }
    if (enters.empty() || enters.back().returned || enters.back().reported)
        return SleepLatch::None;
    Enter& last = enters.back();
    if ((last.battery >= 0 && last.battery <= kSleepBatteryDead) || (battery >= 0 && battery <= kSleepBatteryDead)) {
        log("latch battery");
        return SleepLatch::Battery;
    }
    int streak = 0;
    for (size_t i = enters.size(); i-- > 0 && !enters[i].returned && !enters[i].dead;)
        streak++;
    boot_off_ = true;
    if (streak >= 2) {
        write_atomic(p_.hung, "", 0);
        log("latch hung");
        return SleepLatch::Hung;
    }
    log("latch once");
    return SleepLatch::Once;
}

bool Sleeper::latched() const { return boot_off_ || access(p_.hung.c_str(), F_OK) == 0; }

void Sleeper::clear_latch()
{
    boot_off_ = false;
    unlink(p_.hung.c_str());
}

void Sleeper::returned() { clear_latch(); }

int Sleeper::disarm() { return io_.put(p_.alarm, "0"); }

int Sleeper::arm(int64_t at)
{
    int e = io_.put(p_.alarm, std::to_string(at));
    if (e)
        return e;
    int64_t back = 0;
    return number(io_.get(p_.alarm), back) && back == at ? 0 : EIO;
}

int64_t Sleeper::epoch()
{
    int64_t v = 0;
    return number(io_.get(p_.epoch), v) ? v : -1;
}

int Sleeper::write_count(const std::string& count) { return io_.put(p_.count, trim(count)); }

int Sleeper::enter() { return io_.put(p_.state, "mem"); }

SleepCause Sleeper::cause(int64_t alarm)
{
    int64_t e = epoch();
    return alarm > 0 && e >= alarm ? SleepCause::Rtc : SleepCause::Other;
}

void Sleeper::log(const std::string& line)
{
    struct stat st{};
    if (stat(p_.log.c_str(), &st) == 0 && (size_t)st.st_size >= kSleepLogCap) {
        std::string all = slurp(p_.log);
        size_t from = all.find('\n', all.size() / 2);
        std::string keep = from == std::string::npos ? "" : all.substr(from + 1);
        write_atomic(p_.log, keep.data(), keep.size());
    }
    std::string out = std::to_string(io_.wall()) + " " + line + "\n";
    int fd = ::open(p_.log.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
    if (fd < 0)
        return;
    ssize_t n = write(fd, out.data(), out.size());
    (void)n;
    fsync(fd);
    ::close(fd);
}

}
