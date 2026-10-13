#pragma once
#include <cstdint>

#include "../core/input.h"

namespace fd {

class PlayGuard {
public:
    static constexpr int64_t kWaitMs = 1000;

    bool request(bool transport_active, int64_t now)
    {
        if (!transport_active) {
            pending_ = false;
            return true;
        }
        pending_ = true;
        at_ = now;
        return false;
    }

    bool due(bool transport_active, int64_t now)
    {
        if (!pending_ || (transport_active && now - at_ < kWaitMs))
            return false;
        pending_ = false;
        return true;
    }

    void cancel() { pending_ = false; }
    bool pending() const { return pending_; }
    int64_t deadline() const { return pending_ ? at_ + kWaitMs : -1; }

private:
    bool pending_ = false;
    int64_t at_ = 0;
};

inline const char* phone_method(Ev e, bool playing)
{
    switch (e) {
    case Ev::Play:
        return playing ? "Pause" : "Play";
    case Ev::Next:
        return "Next";
    case Ev::Prev:
        return "Previous";
    case Ev::NextHold:
    case Ev::RemoteFf:
        return "FastForward";
    case Ev::PrevHold:
    case Ev::RemoteRew:
        return "Rewind";
    case Ev::NextHoldEnd:
    case Ev::PrevHoldEnd:
    case Ev::RemoteFfEnd:
    case Ev::RemoteRewEnd:
        return "Play";
    default:
        return nullptr;
    }
}

}
