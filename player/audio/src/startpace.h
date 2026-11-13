#pragma once
#include <algorithm>
#include <cstdint>

namespace fa {

constexpr int64_t kStartShareNum = 110;
constexpr int64_t kStartShareDen = 1244;
constexpr int64_t kStartSpareNs = 100000000;
constexpr int64_t kCalmShareDen = 2158;
constexpr int64_t kCalmUnitNs = 12700000;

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
    bool holding = false;

    bool on() const { return phase == Phase::Fill || phase == Phase::Upper; }
    bool measuring() const { return phase == Phase::Armed || phase == Phase::Fill; }

    void arm(bool want)
    {
        phase = want ? Phase::Armed : Phase::Off;
        from = -1;
        holding = false;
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
        }
        if (phase == Phase::Fill) {
            cpu += cost;
            unit = std::max(unit, cost);
            audio += audio_ns;
        }
    }

    bool cheap(int pct) const { return cpu * 100 <= int64_t(pct) * audio; }

    bool fits(int64_t low_ns, int64_t sink_ns) const
    {
        return unit * kStartShareDen / kStartShareNum <= low_ns - sink_ns - kStartSpareNs;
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
            s.nice = phase == Phase::Upper ? 10 : 0;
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
