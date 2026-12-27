#pragma once
#include <algorithm>
#include <cstdint>
#include <iterator>
#include <sstream>
#include <string>
#include <utility>

#include "../board/board.h"

namespace fd {

enum class BatteryUse : uint8_t { Screen, StaticMv, Saver, MusicDark, PausedDark, Sleep, Count };
constexpr int kBatteryUses = (int)BatteryUse::Count;
constexpr int64_t kUseHourMs = 3600000, kUsePercent = 1000, kUseKept = 5 * kUsePercent,
                   kUseSettleMs = board::kBatteryGauge ? 0 : 1200000;
constexpr int kUseChargeStep = 10, kUseRest = 3, kUseStartStep = board::kBatteryGauge ? kUseChargeStep : 25;
constexpr int64_t kUseWeight[kBatteryUses] = {6, 6, 6, 3, 3, 1};

struct BatterySample {
    int capacity = -1;
    bool charging = false, external = false, cable = false, screen = false, playing = false, bt = false, wifi = false;
    uint8_t saver = 0;
    bool operator==(const BatterySample& o) const
    {
        return capacity == o.capacity && charging == o.charging && external == o.external && cable == o.cable &&
               screen == o.screen && playing == o.playing && bt == o.bt && wifi == o.wifi && saver == o.saver;
    }
    BatteryUse use() const
    {
        return !screen      ? playing ? BatteryUse::MusicDark : BatteryUse::PausedDark
               : saver == 2 ? BatteryUse::StaticMv
               : saver == 1 ? BatteryUse::Saver
                            : BatteryUse::Screen;
    }
};

struct BatteryTally {
    int64_t ms[kBatteryUses] = {}, lost[kBatteryUses] = {}, open[kBatteryUses] = {};
    int64_t bt_ms = 0, wifi_ms = 0;
    int low = -1;

    static int64_t sum(const int64_t (&v)[kBatteryUses])
    {
        int64_t n = 0;
        for (int64_t x : v)
            n += x;
        return n;
    }
    int64_t total_ms() const { return sum(ms); }
    int64_t total_lost() const { return sum(lost); }
    bool operator==(const BatteryTally& o) const
    {
        return std::equal(ms, std::end(ms), o.ms) && std::equal(lost, std::end(lost), o.lost) &&
               std::equal(open, std::end(open), o.open) && bt_ms == o.bt_ms && wifi_ms == o.wifi_ms && low == o.low;
    }

    void spend(BatteryUse u, int64_t t)
    {
        ms[(int)u] += t;
        open[(int)u] += t * kUseWeight[(int)u];
    }

    void rest(int at)
    {
        std::fill(open, std::end(open), 0);
        low = at;
    }

    void fall(int to)
    {
        int64_t all = sum(open), left = (int64_t)(low - to) * kUsePercent, part = left, seen = 0;
        for (int i = 0; i < kBatteryUses && all > 0; i++) {
            seen += open[i];
            int64_t rest = part - part * seen / all;
            lost[i] += left - rest;
            left = rest;
            open[i] = 0;
        }
        low = to;
    }

    template <class Io> bool each(Io io)
    {
        for (int64_t* v : {ms, lost, open})
            for (int i = 0; i < kBatteryUses; i++)
                if (!io(v[i]))
                    return false;
        int64_t l = low;
        bool ok = io(bt_ms) && io(wifi_ms) && io(l);
        low = (int)l;
        return ok;
    }
};

class BatteryUses {
public:
    void start() { fresh_ = true; }

    bool step(const BatterySample& was, const BatterySample& s, int64_t awake_ms, int64_t slept_ms)
    {
        if (s.capacity < 0 || s.capacity > 100)
            return false;
        bool first = std::exchange(fresh_, false);
        if (s.external) {
            bool news = peak_ < s.capacity;
            peak_ = std::max<int64_t>(peak_, s.capacity);
            return news;
        }
        bool plugged = peak_ >= 0;
        int64_t top = std::max<int64_t>(std::exchange(peak_, -1), first ? s.capacity : -1);
        int rise = first && !plugged ? kUseStartStep : kUseChargeStep;
        if (now_.low < 0 || charged(top, rise, plugged)) {
            if (now_.total_lost() >= kUseKept)
                before_ = now_;
            now_ = BatteryTally{};
            now_.low = s.capacity;
        } else if (plugged || (first && (kUseSettleMs || s.capacity > now_.low + kUseRest))) {
            now_.rest(s.capacity);
        }
        if (first || plugged) {
            settle_ = kUseSettleMs;
            now_.low = std::min(now_.low, s.capacity);
            return true;
        }
        awake_ms = std::max<int64_t>(0, awake_ms);
        slept_ms = std::max<int64_t>(0, slept_ms);
        if (settle_ > 0) {
            settle_ = std::max<int64_t>(0, settle_ - awake_ms - slept_ms);
            now_.low = std::min(now_.low, s.capacity);
            return true;
        }
        now_.spend(was.use(), awake_ms);
        now_.spend(was.playing ? BatteryUse::MusicDark : BatteryUse::Sleep, slept_ms);
        now_.bt_ms += was.bt ? awake_ms : 0;
        now_.wifi_ms += was.wifi ? awake_ms : 0;
        if (s.capacity < now_.low)
            now_.fall(s.capacity);
        return true;
    }

    const BatteryTally& now() const { return now_; }
    const BatteryTally& before() const { return before_; }
    bool over() const { return now_.low >= 0 && peak_ >= 0 && charged(peak_, kUseChargeStep, true); }

    std::string text() const
    {
        BatteryUses c = *this;
        std::string out = "1";
        c.each([&](int64_t& v) {
            out += ' ' + std::to_string(v);
            return true;
        });
        return out + "\n";
    }

    bool parse(const std::string& s)
    {
        std::istringstream in(s);
        int form = 0;
        BatteryUses c;
        if (!(in >> form) || form != 1 || !c.each([&](int64_t& v) { return (bool)(in >> v) && v >= -1; }))
            return false;
        *this = c;
        return true;
    }

private:
    bool charged(int64_t top, int rise, bool plugged) const
    {
        return top >= now_.low + rise || (plugged && top >= 100 && now_.low < 100);
    }
    template <class Io> bool each(Io io)
    {
        return now_.each(io) && before_.each(io) && io(peak_) && io(settle_);
    }

    BatteryTally now_, before_;
    int64_t peak_ = -1, settle_ = 0;
    bool fresh_ = true;
};

}
