#pragma once
#include <cstdint>
#include <string>
#include <type_traits>
#include <vector>

#include "../board/board.h"
#include "../core/event.h"

namespace fd {

constexpr int kBoostIdleMs = 300;
constexpr int kBoostStartMs = 5000 - kBoostIdleMs;
constexpr int kBoostRaiseMs = 1000;
constexpr int kCpuCapSteps = 3;
constexpr int kCpuCapRetryMs = 1000;
constexpr bool kBoostTermOn = board::kCpuBoost && !board::kBoostMovesOnly && !board::kBoostMotionOnly;

class CpuBoost {
public:
    bool open(const char* policy, const std::string& run);
    void tick(int64_t now_ms, bool drawing);
    void hold(int64_t now_ms, bool on);
    void start(int64_t now_ms);
    bool start_held(int64_t now_ms, bool busy);
    int64_t next_at() const
    {
        if (start_until_ >= 0)
            return start_until_;
        return (on_ || drift_) && !start_hold_ && !stuck_ ? last_ + kBoostIdleMs : -1;
    }
    void stop();
    void cap(int step, int need, int64_t now_ms);
    void steady(bool on, bool floor = true);
    void drift(int64_t now_ms, bool on);
    bool on() const { return on_; }
    int errors() const { return errors_; }
    int lead_ms() const { return lead_; }

private:
    struct Policy {
        std::string name, path, max_path, avail_path, max, min, top, capped, orig, mark, floor;
        bool on = false, refused = false, max_refused = false, max_gone = false;
    };
    bool put(Policy& p, const std::string& v);
    bool put_max(Policy& p, const std::string& v);
    std::string wanted(Policy& p, uint32_t khz);
    void raise(int64_t now_ms, uint32_t khz);
    bool restore(Policy& p);
    unsigned cap_share() const;
    void put_caps();
    void off();
    void settle(Policy& p, uint32_t khz);
    void awake(bool on);
    void place(bool on);

    std::vector<Policy> pols_;
    bool on_ = false, held_ = false, start_hold_ = false, stuck_ = false, cap_stuck_ = false, wake_gone_ = false,
         steady_ = false, placed_ = false, place_gone_ = false, drift_ = false;
    int errors_ = 0, lead_ = 0, cap_ = 0, need_ = 0, wake_fd_ = -1;
    int64_t last_ = 0, cap_retry_ = 0, start_until_ = -1, raised_ = 0;
};

struct NoBoost {
    bool open(const char*, const std::string&) { return false; }
    void tick(int64_t, bool) {}
    void hold(int64_t, bool) {}
    void start(int64_t) {}
    bool start_held(int64_t, bool) { return false; }
    int64_t next_at() const { return -1; }
    void stop() {}
    void cap(int, int, int64_t) {}
    void steady(bool) {}
    void drift(int64_t, bool) {}
    int lead_ms() const { return 0; }
};

using Boost = std::conditional_t<board::kCpuBoost, CpuBoost, NoBoost>;

inline bool boost_starts(const Event& e)
{
    if (e.src == Src::Avrcp)
        return false;
    switch (e.kind) {
    case Ev::TouchDown:
    case Ev::TouchUp:
    case Ev::SelectDown:
    case Ev::KnobCw:
    case Ev::KnobCcw:
    case Ev::KnobSelect:
    case Ev::KnobDouble:
    case Ev::Prev:
    case Ev::PrevHold:
    case Ev::Play:
    case Ev::PlayHold:
    case Ev::PlayHoldLong:
    case Ev::PlayDouble:
    case Ev::Next:
    case Ev::NextHold:
    case Ev::RemoteRew:
    case Ev::RemoteFf:
    case Ev::VolUp:
    case Ev::VolDown:
    case Ev::VolUpHold:
    case Ev::VolDownHold:
    case Ev::PowerTap:
    case Ev::PowerHold:
    case Ev::PowerDouble:
    case Ev::PowerHoldShort:
    case Ev::PivotPrev:
    case Ev::PivotNext:
        return true;
    default:
        return false;
    }
}

template <class B> bool boost_input(B& boost, const std::vector<Event>& evs, int64_t now_ms)
{
    for (const Event& e : evs)
        if (boost_starts(e)) {
            boost.tick(now_ms, true);
            return true;
        }
    return false;
}

template <class B> void boost_keys(B& boost, const std::vector<Event>& evs, int64_t now_ms)
{
    if constexpr (board::kBoostMovesOnly || board::kBoostAtInput)
        boost_input(boost, evs, now_ms);
}

template <class B>
void boost_frame(B& boost, int64_t now_ms, bool held, bool drawn, bool move, bool motion, bool steady = false)
{
    boost.hold(now_ms, held && !board::kBoostMotionOnly);
    if constexpr (board::kBoostDriftKhz > 0)
        if (!motion)
            boost.drift(now_ms, steady);
    boost.tick(now_ms, board::kBoostMotionOnly ? motion : drawn && (board::kBoostMovesOnly ? move : motion));
    if constexpr (board::kBoostSteadyPct > 0 || board::kDriftKhz > 0)
        boost.steady(steady && !motion);
}

}
