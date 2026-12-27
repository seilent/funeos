#pragma once
#include <algorithm>
#include <cstdint>

namespace fa {

constexpr int64_t kStartShareNum = 110;
constexpr int64_t kStartShareDen = 1244;
constexpr int64_t kStartSpareNs = 100000000;
constexpr int64_t kEaseUnitNs = 20000000;

struct StartPace {
    enum class Phase : uint8_t { Off, Armed, Fill, Upper };
    struct Step {
        int nice = 0;
        bool back = false;
        bool decided = false;
    };

    Phase phase = Phase::Off;
    uint32_t at = 0, put = 0;
    int64_t cpu = 0, unit = 0, audio = 0, from = -1;
    int64_t out_at = -1;
    uint32_t recs = 0;
    bool holding = false, eased = false;

    bool on() const { return phase == Phase::Fill || phase == Phase::Upper; }
    bool measuring() const { return phase == Phase::Armed || phase == Phase::Fill; }
    bool easing() const { return phase == Phase::Fill && eased; }

    void arm(bool want)
    {
        phase = want ? Phase::Armed : Phase::Off;
        from = out_at = -1;
        holding = eased = false;
    }

    void end_track()
    {
        if (on())
            phase = Phase::Off;
    }

    void committed(uint32_t rec_at, uint32_t put_before, int64_t cost, int64_t audio_ns)
    {
        if (phase == Phase::Armed) {
            phase = Phase::Fill;
            at = rec_at;
            put = put_before;
            cpu = unit = audio = 0;
            out_at = -1;
            eased = false;
            recs = 0;
        }
        if (phase == Phase::Fill) {
            cpu += cost;
            unit = std::max(unit, cost);
            audio += audio_ns;
            ++recs;
        }
    }

    bool cheap(int pct) const { return cpu * 100 <= int64_t(pct) * audio; }

    bool fits(int64_t low_ns, int64_t sink_ns) const
    {
        return unit * kStartShareDen / kStartShareNum <= low_ns - sink_ns - kStartSpareNs;
    }

    int ease(uint32_t start, uint32_t low, uint32_t took, uint32_t put_new, uint64_t rate, int pct, int64_t now)
    {
        if (phase != Phase::Fill || !start || took < start)
            return 0;
        if (out_at < 0)
            out_at = now;
        uint64_t played = uint64_t(std::clamp<int64_t>(now - out_at, 0, 10000000000)) * rate / 1000000000;
        uint32_t ahead = put_new - uint32_t(std::min<uint64_t>(put_new, played));
        if (!eased && ahead >= start && cheap(pct) && fits(int64_t(uint64_t(start / 2) * 1000000000 / rate), 0)) {
            eased = true;
            return 10;
        }
        if (eased && ahead <= low) {
            eased = false;
            return -5;
        }
        return 0;
    }

    int fill_nice(int64_t put_ns, int64_t filled_ns, int64_t sink_ns, bool sounding, int pct, int64_t den) const
    {
        if (phase != Phase::Fill || put_ns < sink_ns)
            return -5;
        int64_t most = std::max(unit, kEaseUnitNs);
        if (recs >= 2 && sounding && cheap(pct) && filled_ns >= most * den / kStartShareNum)
            return 10;
        return filled_ns >= 4 * (recs < 2 ? most : unit) ? 0 : -5;
    }

    Step step(uint32_t high, uint32_t filled, uint32_t put_new, uint32_t cap, int nice, int pct, int64_t low_ns,
              int64_t sink_ns)
    {
        Step s;
        if (on() && put_new - filled >= cap)
            phase = Phase::Off;
        if (phase == Phase::Fill && filled >= high) {
            phase = cheap(pct) && fits(low_ns, sink_ns) ? Phase::Upper : Phase::Off;
            s.decided = true;
            s.nice = phase == Phase::Upper ? 10 : eased ? -5 : 0;
        } else if (phase == Phase::Upper && nice == 10 && filled <= high / 2) {
            s.nice = -5;
            s.back = true;
        } else if (phase == Phase::Upper && nice != 10 && filled >= high) {
            s.nice = 10;
        }
        return s;
    }

    bool hold(uint32_t high, uint32_t filled, bool active)
    {
        holding = phase == Phase::Upper && active && (filled >= high || (holding && filled > high / 2));
        return holding;
    }

    bool full(bool passed)
    {
        if (phase == Phase::Armed || (phase != Phase::Off && !passed))
            return false;
        phase = Phase::Off;
        return true;
    }
};

}
