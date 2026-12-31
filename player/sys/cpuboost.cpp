#include "cpuboost.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <unistd.h>

#include "../core/log.h"
#include "../lib/util.h"
#include "sd.h"

namespace fd {

namespace {

constexpr int32_t kWakeUs = 100;

std::string digits(const std::string& v)
{
    return v.find_first_not_of("0123456789") == std::string::npos ? v : std::string();
}

std::string freq(const std::string& path) { return digits(trim(read_small(path))); }

uint64_t khz_of(const std::string& v) { return strtoull(v.c_str(), nullptr, 10); }

int write_line(const std::string& path, const std::string& v)
{
    char line[32];
    int n = snprintf(line, sizeof line, "%s\n", v.c_str());
    errno = 0;
    int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0666);
    int err = fd >= 0 ? 0 : errno;
    if (fd >= 0) {
        errno = 0;
        if (n <= 0 || (size_t)n >= sizeof line || ::write(fd, line, (size_t)n) != n)
            err = errno ? errno : EIO;
        errno = 0;
        if (::close(fd) != 0 && !err)
            err = errno ? errno : EIO;
    }
    return err;
}

}

bool CpuBoost::open(const char* policy, const std::string& run)
{
    std::string dir = policy;
    std::string max = freq(dir + "/scaling_max_freq"), min = freq(dir + "/cpuinfo_min_freq"),
                cur = freq(dir + "/scaling_min_freq");
    if (max.empty() || min.empty() || cur.empty()) {
        fprintf(stderr, "funeos: cpu boost: no frequency range in %s\n", policy);
        return false;
    }
    Policy& p = pols_.emplace_back();
    p.name = dir.substr(dir.rfind('/') + 1);
    p.path = dir + "/scaling_min_freq";
    p.max_path = dir + "/scaling_max_freq";
    p.avail_path = dir + "/scaling_available_frequencies";
    p.max = max;
    p.min = min;
    p.top = freq(dir + "/cpuinfo_max_freq");
    if constexpr (board::kBoostRestKhz > 0)
        p.max_refused = khz_of(max) < khz_of(p.top);
    if (strtoull(cur.c_str(), nullptr, 10) > strtoull(min.c_str(), nullptr, 10))
        put(p, p.min);
    p.capped = p.max;
    if constexpr (board::kHasHold) {
        p.mark = run + "/funeos.cpucap." + p.name;
        p.orig = digits(read_mark(p.mark));
        if (!p.orig.empty() && !restore(p))
            cap_stuck_ = true;
    }
    std::string gov = trim(read_small(dir + "/scaling_governor")), rate;
    std::string lat = freq(dir + "/cpuinfo_transition_latency");
    if (!gov.empty()) {
        rate = freq(dir + "/" + gov + "/sampling_rate");
        if (rate.empty())
            rate = freq(dir + "/../" + gov + "/sampling_rate");
    }
    int lead = rate.empty() ? 0
                            : (int)(strtoull(rate.c_str(), nullptr, 10) / 1000 +
                                    (strtoull(lat.c_str(), nullptr, 10) + 999999) / 1000000);
    lead_ = std::max(lead_, lead);
    log_info("funeos: cpu boost %s lead %d ms (%s sampling %s us, transition %s ns)\n", p.name.c_str(), lead,
             gov.c_str(), rate.empty() ? "none" : rate.c_str(), lat.empty() ? "none" : lat.c_str());
    return true;
}

bool CpuBoost::put(Policy& p, const std::string& v)
{
    int err = write_line(p.path, v);
    if (!err) {
        p.refused = false;
        return true;
    }
    if (!p.refused)
        fprintf(stderr, "funeos: cpu boost: write %s to %s: %s\n", v.c_str(), p.path.c_str(), strerror(err));
    p.refused = true;
    errors_++;
    if (err == ENOENT || err == EACCES) {
        p.path.clear();
        p.on = false;
    }
    return false;
}

std::string CpuBoost::wanted(Policy& p, uint32_t khz)
{
    if constexpr (board::kBoostRestKhz > 0)
        if (p.max_refused)
            p.max_refused = write_line(p.max_path, p.top) != 0;
    std::string max = freq(p.max_path);
    if (!max.empty())
        p.max = max;
    return khz && khz_of(p.max) > khz ? std::to_string(khz) : p.max;
}

void CpuBoost::raise(int64_t now, uint32_t khz)
{
    if (now - raised_ < kBoostRaiseMs)
        return;
    raised_ = now;
    for (Policy& p : pols_) {
        if (!p.on || p.path.empty() || khz_of(p.floor) >= (khz ? khz : khz_of(p.top)))
            continue;
        std::string v = wanted(p, khz);
        if (khz_of(v) <= khz_of(p.floor) || !put(p, v))
            continue;
        p.floor = v;
        log_info("funeos: cpu boost raised, %s min %s\n", p.name.c_str(), v.c_str());
    }
}

void CpuBoost::tick(int64_t now, bool drawing)
{
    if (drawing) {
        steady(false, false);
        if (held_ && now - last_ >= kBoostIdleMs)
            held_ = false;
        last_ = now;
        if (on_)
            raise(now, board::kBoostKhz);
        if (on_ || held_)
            return;
        drift_ = false;
        raised_ = now;
        for (Policy& p : pols_) {
            if (p.path.empty())
                continue;
            std::string v = wanted(p, board::kBoostKhz);
            p.on = put(p, v);
            p.floor = v;
            if (!p.on) {
                if (!p.path.empty())
                    write_line(p.path, p.min);
                continue;
            }
            on_ = true;
            log_info("funeos: cpu boost on, %s min %s\n", p.name.c_str(), v.c_str());
        }
        held_ = !on_;
        awake(on_);
        place(on_);
        return;
    }
    if constexpr (board::kBoostMotionOnly)
        held_ = false;
    if (on_ && !start_hold_ && (board::kBoostMotionOnly || now - last_ >= kBoostIdleMs))
        off();
}

void CpuBoost::drift(int64_t now, bool on)
{
    if (!on) {
        if (drift_)
            off();
        return;
    }
    last_ = now;
    if (drift_) {
        raise(now, board::kBoostDriftKhz);
        return;
    }
    on_ = stuck_ = false;
    drift_ = true;
    raised_ = now;
    awake(false);
    place(false);
    for (Policy& p : pols_) {
        if (p.path.empty())
            continue;
        std::string v = wanted(p, board::kBoostDriftKhz);
        p.on = put(p, v);
        p.floor = v;
        if (p.on) {
            settle(p, board::kBoostDriftKhz);
            log_info("funeos: cpu boost drift, %s min %s\n", p.name.c_str(), v.c_str());
        } else if (!p.path.empty())
            write_line(p.path, p.min);
    }
}

void CpuBoost::off()
{
    on_ = drift_ = false;
    for (Policy& p : pols_) {
        if (!p.on)
            continue;
        if (put(p, p.min)) {
            p.on = false;
            settle(p, board::kBoostRestKhz);
            log_info("funeos: cpu boost off, %s min %s\n", p.name.c_str(), p.min.c_str());
            continue;
        }
        on_ = on_ || p.on;
    }
    stuck_ = on_;
    awake(false);
    place(false);
}

void CpuBoost::settle(Policy& p, uint32_t khz)
{
    if constexpr (board::kBoostRestKhz > 0) {
        if (!khz || khz_of(p.top) <= khz)
            return;
        int err = write_line(p.max_path, std::to_string(khz));
        if (!err)
            err = write_line(p.max_path, p.top);
        if (err && !p.max_refused)
            fprintf(stderr, "funeos: cpu boost: the clock of %s not let down: %s\n", p.name.c_str(),
                    strerror(err));
        p.max_refused = err != 0;
    }
}

void CpuBoost::place(bool on)
{
    if constexpr (*board::kBoostPlaceNode != '\0') {
        if (on == placed_ || place_gone_)
            return;
        int err = write_line(board::kBoostPlaceNode, on ? "1" : "0");
        if (!err) {
            placed_ = on;
            return;
        }
        fprintf(stderr, "funeos: cpu boost: write %d to %s: %s, %s\n", (int)on, board::kBoostPlaceNode, strerror(err),
                on ? "moves may start on a small core" : "work stays on the big cores");
        place_gone_ = on;
        errors_++;
    }
}

void CpuBoost::awake(bool on)
{
    if constexpr (*board::kBoostWakeNode != '\0') {
        if (on == (wake_fd_ >= 0) || (on && wake_gone_))
            return;
        if (!on) {
            ::close(wake_fd_);
            wake_fd_ = -1;
            return;
        }
        errno = 0;
        wake_fd_ = ::open(board::kBoostWakeNode, O_WRONLY | O_CLOEXEC);
        if (wake_fd_ >= 0 && ::write(wake_fd_, &kWakeUs, sizeof kWakeUs) == (ssize_t)sizeof kWakeUs)
            return;
        fprintf(stderr, "funeos: cpu boost: %s: %s, the cores may sleep deep in a motion\n", board::kBoostWakeNode,
                strerror(errno ? errno : EIO));
        if (wake_fd_ >= 0)
            ::close(wake_fd_);
        wake_fd_ = -1;
        wake_gone_ = true;
        errors_++;
    }
}

void CpuBoost::hold(int64_t now, bool on)
{
    if (on == start_hold_)
        return;
    start_hold_ = on;
    if (on)
        tick(now, true);
    else
        last_ = now;
}

void CpuBoost::start(int64_t now)
{
    start_until_ = now + kBoostStartMs;
    hold(now, true);
}

bool CpuBoost::start_held(int64_t now, bool busy)
{
    if (!busy || now >= start_until_)
        start_until_ = -1;
    return start_until_ >= 0;
}

bool CpuBoost::put_max(Policy& p, const std::string& v)
{
    int err = write_line(p.max_path, v);
    if (!err) {
        p.max_refused = p.max_gone = false;
        return true;
    }
    if (!p.max_refused)
        fprintf(stderr, "funeos: cpu cap: write %s to %s: %s\n", v.c_str(), p.max_path.c_str(), strerror(err));
    p.max_refused = true;
    errors_++;
    if (err == ENOENT || err == EACCES)
        p.max_gone = true;
    return false;
}

bool CpuBoost::restore(Policy& p)
{
    if (p.orig != p.capped) {
        if (!put_max(p, p.orig))
            return false;
        p.capped = p.max = p.orig;
        log_info("funeos: cpu cap off %s max %s\n", p.name.c_str(), p.orig.c_str());
    }
    unlink(p.mark.c_str());
    p.orig.clear();
    return true;
}

unsigned CpuBoost::cap_share() const
{
    static const unsigned kPercent[kCpuCapSteps + 1] = {100, 75, 50, 35};
    bool held = steady_ && board::kBoostSteadyPct > 0;
    return std::max(held ? std::min(kPercent[cap_], board::kBoostSteadyPct) : kPercent[cap_], unsigned(need_));
}

void CpuBoost::steady(bool on, bool floor)
{
    if (on == steady_ || (on && on_))
        return;
    steady_ = on;
    if constexpr (board::kDriftKhz > 0) {
        for (Policy& p : pols_) {
            if (!floor || p.path.empty())
                continue;
            uint64_t top = on ? strtoull(freq(p.max_path).c_str(), nullptr, 10) : 0;
            std::string v = top ? std::to_string(std::min<uint64_t>(top, board::kDriftKhz)) : p.min;
            if (put(p, v))
                log_info("funeos: cpu drift %s, %s min %s\n", on ? "on" : "off", p.name.c_str(), v.c_str());
        }
        return;
    }
    if (on)
        put_caps();
    for (Policy& p : pols_) {
        if (!on && !cap_ && !p.orig.empty() && p.capped != p.orig) {
            if (put_max(p, p.orig)) {
                p.capped = p.max = p.orig;
                log_info("funeos: cpu cap off %s max %s\n", p.name.c_str(), p.orig.c_str());
            } else {
                cap_stuck_ = true;
            }
        }
        if (floor && !p.path.empty())
            put(p, on && !p.orig.empty() && p.capped != p.orig ? p.capped : p.min);
    }
    if (!on && cap_)
        put_caps();
}

void CpuBoost::cap(int step, int need, int64_t now)
{
    step = std::clamp(step, 0, kCpuCapSteps);
    need = step ? std::clamp(need, 0, 100) : 0;
    if (step == cap_ && need == need_ && (!cap_stuck_ || now < cap_retry_))
        return;
    if (step != cap_ || need != need_)
        steady(false);
    unsigned was = cap_share();
    cap_ = step;
    need_ = need;
    if (on_ && cap_share() < was)
        off();
    put_caps();
    cap_retry_ = now + kCpuCapRetryMs;
}

void CpuBoost::put_caps()
{
    cap_stuck_ = false;
    for (Policy& p : pols_) {
        if (p.mark.empty())
            continue;
        if (!cap_ && !(steady_ && board::kBoostSteadyPct > 0)) {
            if (!p.orig.empty() && !restore(p))
                cap_stuck_ = true;
            continue;
        }
        if (p.top.empty() || p.max_gone)
            continue;
        if (p.orig.empty()) {
            std::string was = freq(p.max_path);
            char line[32];
            int n = was.empty() ? 0 : snprintf(line, sizeof line, "%s\n", was.c_str());
            if (n <= 0 || (size_t)n >= sizeof line || !write_atomic(p.mark, line, (size_t)n)) {
                if (!p.max_refused)
                    fprintf(stderr, "funeos: cpu cap: no record of %s max in %s: %s\n", p.name.c_str(),
                            p.mark.c_str(), was.empty() ? "no scaling_max_freq" : strerror(errno));
                p.max_refused = true;
                errors_++;
                cap_stuck_ = true;
                continue;
            }
            p.orig = p.capped = was;
        }
        unsigned long long top = strtoull(p.top.c_str(), nullptr, 10);
        unsigned long long floor = strtoull(p.min.c_str(), nullptr, 10);
        unsigned long long orig = strtoull(p.orig.c_str(), nullptr, 10);
        unsigned long long want = std::min(std::max((top * cap_share() + 99) / 100, floor), orig), best = 0;
        std::string table = trim(read_small(p.avail_path));
        for (size_t at = 0; at < table.size();) {
            size_t end = table.find_first_not_of("0123456789", at);
            if (end == at) {
                at++;
                continue;
            }
            unsigned long long f = strtoull(table.substr(at, end - at).c_str(), nullptr, 10);
            if (f >= want && f <= orig && (!best || f < best))
                best = f;
            at = end == std::string::npos ? table.size() : end;
        }
        std::string v = std::to_string(best ? best : orig);
        if (v == p.capped)
            continue;
        if (!put_max(p, v)) {
            if (!p.max_gone)
                cap_stuck_ = true;
            continue;
        }
        p.capped = p.max = v;
        log_info("funeos: cpu cap %s max %s\n", p.name.c_str(), v.c_str());
    }
}

void CpuBoost::stop()
{
    start_hold_ = false;
    start_until_ = -1;
    if (on_ || drift_)
        off();
    steady(false);
    cap_ = need_ = 0;
    put_caps();
}

}
