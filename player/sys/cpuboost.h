#pragma once
#include <cstdint>
#include <string>
#include <type_traits>
#include <vector>

#include "../board/board.h"
#include "../core/event.h"

namespace fd {

constexpr int kBoostIdleMs = 300;

class CpuBoost {
public:
    bool open(const char* policy);
    void tick(int64_t now_ms, bool drawing);
    void hold(int64_t now_ms, bool on);
    int64_t next_at() const { return on_ && !start_hold_ && !stuck_ ? last_ + kBoostIdleMs : -1; }
    void stop();
    bool on() const { return on_; }
    int errors() const { return errors_; }
    int lead_ms() const { return lead_; }

private:
    struct Policy {
        std::string dir, name, path, max, min;
        bool on = false, refused = false;
    };
    bool put(Policy& p, const std::string& v);
    void off();

    std::vector<Policy> pols_;
    bool on_ = false, held_ = false, start_hold_ = false, stuck_ = false;
    int errors_ = 0, lead_ = 0;
    int64_t last_ = 0;
};

struct NoBoost {
    bool open(const char*) { return false; }
    void tick(int64_t, bool) {}
    void hold(int64_t, bool) {}
    int64_t next_at() const { return -1; }
    void stop() {}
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

template <class B> void boost_frame(B& boost, int64_t now_ms, bool starting, bool drawn, bool move, bool motion)
{
    boost.hold(now_ms, starting && !board::kBoostMotionOnly);
    boost.tick(now_ms, board::kBoostMotionOnly ? motion : drawn && (!board::kBoostMovesOnly || move));
}

}
