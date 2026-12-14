#include "cpuboost.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "../core/log.h"
#include "../lib/util.h"
#include "sd.h"

namespace fd {

namespace {

std::string freq(const std::string& path)
{
    std::string v = trim(read_small(path));
    return v.find_first_not_of("0123456789") == std::string::npos ? v : std::string();
}

}

bool CpuBoost::open(const char* policy)
{
    std::string dir = policy;
    std::string max = freq(dir + "/scaling_max_freq"), min = freq(dir + "/cpuinfo_min_freq"),
                cur = freq(dir + "/scaling_min_freq");
    if (max.empty() || min.empty() || cur.empty()) {
        fprintf(stderr, "funeos: cpu boost: no frequency range in %s\n", policy);
        return false;
    }
    Policy& p = pols_.emplace_back();
    p.dir = dir;
    p.name = dir.substr(dir.rfind('/') + 1);
    p.path = dir + "/scaling_min_freq";
    p.max = max;
    p.min = min;
    if (strtoull(cur.c_str(), nullptr, 10) > strtoull(min.c_str(), nullptr, 10))
        put(p, p.min);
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
    errno = 0;
    FILE* f = fopen(p.path.c_str(), "w");
    int err = f ? 0 : errno;
    if (f) {
        errno = 0;
        if (fprintf(f, "%s\n", v.c_str()) <= 0)
            err = errno ? errno : EIO;
        errno = 0;
        if (fclose(f) != 0 && !err)
            err = errno ? errno : EIO;
    }
    if (!err) {
        p.refused = false;
        return true;
    }
    if (!p.refused)
        fprintf(stderr, "funeos: cpu boost: write %s to %s: %s\n", v.c_str(), p.path.c_str(), strerror(err));
    p.refused = true;
    errors_++;
    if (err == ENOENT || err == EACCES)
        p.path.clear();
    return false;
}

void CpuBoost::tick(int64_t now, bool drawing)
{
    if (drawing) {
        if (held_ && now - last_ >= kBoostIdleMs)
            held_ = false;
        last_ = now;
        if (on_ || held_)
            return;
        for (Policy& p : pols_) {
            if (p.path.empty())
                continue;
            std::string max = freq(p.dir + "/scaling_max_freq");
            if (!max.empty())
                p.max = max;
            std::string v = board::kBoostKhz && strtoull(p.max.c_str(), nullptr, 10) > board::kBoostKhz
                                ? std::to_string(board::kBoostKhz)
                                : p.max;
            p.on = put(p, v);
            if (!p.on)
                continue;
            on_ = true;
            log_info("funeos: cpu boost on, %s min %s\n", p.name.c_str(), v.c_str());
        }
        held_ = !on_;
        return;
    }
    if constexpr (board::kBoostMotionOnly)
        held_ = false;
    if (on_ && !start_hold_ && (board::kBoostMotionOnly || now - last_ >= kBoostIdleMs))
        off();
}

void CpuBoost::off()
{
    on_ = false;
    for (Policy& p : pols_) {
        if (!p.on)
            continue;
        if (put(p, p.min)) {
            p.on = false;
            log_info("funeos: cpu boost off, %s min %s\n", p.name.c_str(), p.min.c_str());
            continue;
        }
        on_ = true;
    }
    stuck_ = on_;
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

void CpuBoost::stop()
{
    start_hold_ = false;
    if (on_)
        off();
}

}
