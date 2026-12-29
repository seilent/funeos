#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <dirent.h>
#include <functional>
#include <memory>
#include <string>
#include <unistd.h>
#include <vector>

#include "../board/board.h"
#include "../lib/util.h"
#include "battuse.h"

namespace fd {

constexpr size_t kBatteryLogCap = 128 * 1024;
constexpr int64_t kBatteryLogMs = 300000, kBatteryLevelGapMs = 60000, kBatteryCheckMs = 1000;
constexpr int64_t kBatterySleptMs = 60000, kSocSleptMs = 500, kSocWarmMs = 120000;

struct BatteryClock {
    int64_t wall = 0, up_ms = 0, awake_ms = 0;
};

class BatteryRecord {
public:
    BatteryRecord(std::string supply, std::function<void(const char*, std::function<std::string()>)> write,
                  std::function<void(std::string)> save, std::function<BatteryClock()> clock)
        : files_(std::make_shared<Files>()), write_(std::move(write)), save_(std::move(save)), clock_(std::move(clock))
    {
        files_->supply = std::move(supply);
    }

    void load(const std::string& text)
    {
        if (!uses_.parse(text) && !text.empty())
            printf("funeos: battery.use not read, %zu bytes\n", text.size());
    }
    const BatteryUses& uses() const { return uses_; }

    bool due(int64_t now_ms) const { return !seen_ || now_ms >= check_; }

    void tick(int64_t now_ms, const BatterySample& s)
    {
        BatteryClock c = clock_();
        int64_t slept = c.up_ms - c.awake_ms;
        rested(c);
        BatterySample was = last_;
        was.capacity = s.capacity;
        const char* why = nullptr;
        if (!seen_)
            why = "start";
        else if (slept - slept_ms_ >= kBatterySleptMs)
            why = "wake";
        else if (!(s == was))
            why = "state";
        else if (s.capacity != last_.capacity && now_ms - at_ >= kBatteryLevelGapMs)
            why = "level";
        else if (now_ms - at_ >= kBatteryLogMs)
            why = "tick";
        seen_ = true;
        check_ = now_ms + kBatteryCheckMs;
        slept_ms_ = slept;
        if (!why)
            return;
        count(s, c);
        last_ = s;
        at_ = now_ms;
        write_(why, line(why, s, c));
    }

    void mark(const char* why, const BatterySample& s)
    {
        BatteryClock c = clock_();
        rested(c);
        count(s, c);
        last_ = s;
        write_(why, line(why, s, c));
    }

private:
    void rested(const BatteryClock& c)
    {
        int64_t slept = c.up_ms - c.awake_ms;
        if (slept - soc_slept_ >= kSocSleptMs)
            soc_from_ = c.awake_ms + kSocWarmMs;
        soc_slept_ = slept;
    }

    struct Files {
        std::string supply, mv, ma, temp, soc;
        bool found = false;
    };

    void count(const BatterySample& s, const BatteryClock& c)
    {
        int64_t awake = c.awake_ms - said_.awake_ms, slept = c.up_ms - said_.up_ms - awake;
        if (uses_.step(last_, s, awake, slept))
            save_(uses_.text());
        said_ = c;
    }

    static std::string scaled(const std::string& path, long long div, bool tenths, const char* unit)
    {
        std::string s = trim(read_small(path));
        char* end = nullptr;
        long long v = s.empty() || s.size() > 12 ? 0 : strtoll(s.c_str(), &end, 10);
        if (!end || *end)
            return std::string("-") + unit;
        char b[32];
        if (tenths)
            snprintf(b, sizeof b, "%.1f%s", (double)v / (double)div, unit);
        else
            snprintf(b, sizeof b, "%lld%s", v / div, unit);
        return b;
    }

    static std::string secs(int64_t ms)
    {
        char b[24];
        snprintf(b, sizeof b, "%lld.%lld", (long long)(ms / 1000), (long long)(ms % 1000 / 100));
        return b;
    }

    static std::string field(const std::string& supply, const char* name)
    {
        std::string own = supply + "/" + name;
        if (access(own.c_str(), R_OK) == 0)
            return own;
        std::string dir = supply.substr(0, supply.rfind('/'));
        std::vector<std::string> names;
        if (DIR* d = opendir(dir.c_str())) {
            while (dirent* e = readdir(d))
                if (e->d_name[0] != '.')
                    names.push_back(e->d_name);
            closedir(d);
        }
        std::sort(names.begin(), names.end());
        for (const std::string& n : names) {
            std::string p = dir + "/" + n + "/" + name;
            if (trim(read_small(dir + "/" + n + "/type")) == "Battery" && access(p.c_str(), R_OK) == 0)
                return p;
        }
        return own;
    }

    static std::string zone(const std::string& supply, const char* type)
    {
        std::string dir = supply.substr(0, supply.rfind('/')) + "/../thermal/", at;
        if (DIR* d = opendir(dir.c_str())) {
            while (dirent* e = readdir(d))
                if (at.empty() && e->d_name[0] != '.' && trim(read_small(dir + e->d_name + "/type")) == type)
                    at = dir + e->d_name + "/temp";
            closedir(d);
        }
        return at;
    }

    static std::string soc(const Files& f) { return f.soc.empty() ? "" : " soc " + scaled(f.soc, 1000, true, "C"); }

    static std::string reads(Files& f)
    {
        if (!f.found) {
            f.found = true;
            f.mv = field(f.supply, "voltage_now");
            if constexpr (!*board::kAxpReg)
                f.ma = field(f.supply, "current_now");
            f.temp = field(f.supply, "temp");
            f.soc = zone(f.supply, "mtktscpu");
        }
        std::string st = trim(read_small(f.supply + "/status"));
        return (st.empty() ? "-" : st) + " " + scaled(f.mv, 1000, false, "mV") + " " +
               scaled(f.ma, 1000, false, "mA") + " " + scaled(f.temp, 10, true, "C");
    }

    std::function<std::string()> line(const char* why, const BatterySample& s, const BatteryClock& c) const
    {
        auto bit = [](bool on) { return on ? " 1" : " 0"; };
        std::string head = std::to_string(c.wall) + " up " + secs(c.up_ms) + " awake " + secs(c.awake_ms) + " " + why +
                           " " + (s.capacity < 0 ? std::string("-") : std::to_string(s.capacity)) + "% ";
        std::string tail = std::string(" ext") + bit(s.external) + " cable" + bit(s.cable) + " charging" +
                           bit(s.charging) + " screen" + bit(s.screen) + " play" + bit(s.playing) + " bt" + bit(s.bt) +
                           " wifi" + bit(s.wifi);
        std::string end = " saver " + std::to_string(s.saver);
        return [f = files_, head = std::move(head), tail = std::move(tail), end = std::move(end),
                warm = c.awake_ms >= soc_from_] {
            std::string mid = reads(*f);
            return head + mid + tail + (warm ? soc(*f) : "") + end;
        };
    }

    std::shared_ptr<Files> files_;
    std::function<void(const char*, std::function<std::string()>)> write_;
    std::function<void(std::string)> save_;
    std::function<BatteryClock()> clock_;
    BatteryUses uses_;
    BatteryClock said_;
    BatterySample last_;
    int64_t at_ = -1, check_ = 0, slept_ms_ = 0, soc_slept_ = 0, soc_from_ = 0;
    bool seen_ = false;
};

}
