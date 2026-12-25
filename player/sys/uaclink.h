#pragma once
#include <cstdint>

#include "uac.h"

namespace fa {
class Engine;
}

namespace fd {

class Player;

constexpr int kUsbFirstVolume = 60;

class UacLink {
public:
    UacLink(UacRelay& relay, fa::Engine* eng, Player* player) : relay_(relay), eng_(eng), player_(player) {}
    void tick(bool audio, bool configured, int64_t now);
    void stop();
    void on_event(int64_t now);
    bool live() const { return live_; }
    bool parked() const { return parked_; }
    bool feeding() const { return live_ || relay_.running(); }
    uint32_t rate() const { return live_ ? rate_ : 0; }
    bool dop() const { return live_ && relay_.dop_now(); }

private:
    void clamp(int64_t now);

    UacRelay& relay_;
    fa::Engine* eng_;
    Player* player_;
    bool live_ = false, clamp_ = false, was_audio_ = false, was_conf_ = false;
    uint32_t rate_ = 0;
    uint32_t token_ = 0, jack_word_ = 0;
    bool parked_ = false;
};

}
