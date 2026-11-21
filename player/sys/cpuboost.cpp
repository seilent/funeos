#include "cpuboost.h"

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
    dir_ = dir;
    path_ = dir + "/scaling_min_freq";
    max_ = max;
    min_ = min;
    on_ = held_ = false;
    if (strtoull(cur.c_str(), nullptr, 10) > strtoull(min.c_str(), nullptr, 10))
        put(min_);
    std::string gov = trim(read_small(dir + "/scaling_governor")), rate;
    std::string lat = freq(dir + "/cpuinfo_transition_latency");
    if (!gov.empty()) {
        rate = freq(dir + "/" + gov + "/sampling_rate");
        if (rate.empty())
            rate = freq(dir + "/../" + gov + "/sampling_rate");
    }
    lead_ = rate.empty() ? 0
                         : (int)(strtoull(rate.c_str(), nullptr, 10) / 1000 +
                                 (strtoull(lat.c_str(), nullptr, 10) + 999999) / 1000000);
    log_info("funeos: cpu boost lead %d ms (%s sampling %s us, transition %s ns)\n", lead_, gov.c_str(),
             rate.empty() ? "none" : rate.c_str(), lat.empty() ? "none" : lat.c_str());
    return true;
}

bool CpuBoost::put(const std::string& v)
{
    errno = 0;
    FILE* f = fopen(path_.c_str(), "w");
    int err = f ? 0 : errno;
    if (f) {
        errno = 0;
        if (fprintf(f, "%s\n", v.c_str()) <= 0)
            err = errno ? errno : EIO;
        errno = 0;
        if (fclose(f) != 0 && !err)
            err = errno ? errno : EIO;
    }
    if (!err)
        return true;
    fprintf(stderr, "funeos: cpu boost: write %s to %s: %s\n", v.c_str(), path_.c_str(), strerror(err));
    errors_++;
    if (err == ENOENT || err == EACCES)
        path_.clear();
    return false;
}

void CpuBoost::tick(int64_t now, bool drawing)
{
    if (path_.empty())
        return;
    if (drawing) {
        if (held_ && now - last_ >= kBoostIdleMs)
            held_ = false;
        last_ = now;
        if (on_ || held_)
            return;
        std::string max = freq(dir_ + "/scaling_max_freq");
        if (!max.empty())
            max_ = max;
        if (!put(max_)) {
            held_ = true;
            return;
        }
        on_ = true;
        log_info("funeos: cpu boost on, min %s\n", max_.c_str());
        return;
    }
    if (on_ && !start_hold_ && now - last_ >= kBoostIdleMs) {
        on_ = false;
        if (put(min_))
            log_info("funeos: cpu boost off, min %s\n", min_.c_str());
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

void CpuBoost::stop()
{
    start_hold_ = false;
    if (path_.empty() || !on_)
        return;
    on_ = false;
    put(min_);
}

}
