#pragma once
#include <cstdint>
#include <string>

#include "../audio/src/jack.h"

namespace fd {

enum class JackState : uint8_t { Unknown, In, Out };

class JackWatch {
public:
    bool open(const std::string& state_path, int event_fd = -2)
    {
        detects_ = !state_path.empty();
        present_ = hs_.open(state_path, event_fd);
        return present_;
    }
    bool detects() const { return detects_; }
    bool keeps_volume() const { return !detects_ || state() == JackState::In; }
    int fd() const { return hs_.fd(); }
    JackState state() const
    {
        if (!present_ || (hs_.state() != 0 && hs_.state() != 1))
            return JackState::Unknown;
        return hs_.state() ? JackState::In : JackState::Out;
    }
    bool handle() { return hs_.handle() && present_; }
    bool reread() { return hs_.reread() && present_; }

private:
    fa::Headset hs_;
    bool present_ = false;
    bool detects_ = false;
};

}
