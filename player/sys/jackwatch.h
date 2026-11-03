#pragma once
#include <cstdint>
#include <string>
#include <type_traits>

#include "../audio/src/jack.h"
#include "../audio/src/jackext.h"
#include "../board/board.h"

namespace fd {

enum class JackState : uint8_t { Unknown, In, Out };

template <class Source> class JackWatchT {
public:
    bool open(const std::string& spec, int event_fd = -2)
    {
        detects_ = !spec.empty();
        present_ = hs_.open(spec, event_fd);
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
    Source hs_;
    bool present_ = false;
    bool detects_ = false;
};

inline bool engine_jack_in(JackState s)
{
    return board::kJackDetectMs ? s == JackState::In : s != JackState::Out;
}

inline fa::JackRead engine_jack(JackState s)
{
    return s == JackState::In ? fa::JackRead::In : s == JackState::Out ? fa::JackRead::Out : fa::JackRead::Unknown;
}

template <class E> void jack_to_engine(E& e, JackState s)
{
    e.set_jack(engine_jack(s));
}

using JackWatch =
    JackWatchT<std::conditional_t<board::kJackKind == board::JackKind::Extcon, fa::ExtconJack, fa::Headset>>;
constexpr const char* kJackSource =
    board::kJackKind == board::JackKind::Extcon ? board::kJackExtcon : board::kJackSwitch;

}
