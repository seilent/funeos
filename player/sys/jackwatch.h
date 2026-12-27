#pragma once
#include <algorithm>
#include <cstdint>
#include <string>
#include <type_traits>

#include "../audio/src/jack.h"
#include "../audio/src/jackext.h"
#include "../board/board.h"

namespace fd {

enum class JackState : uint8_t { Unknown, In, Out };

constexpr bool kJackPair = *board::kJackSwitch2 != '\0';

class JackPair {
public:
    bool open(const std::string& spec, int event_fd)
    {
        bool first = first_.open(spec, event_fd);
        bool second = !spec.empty() && second_.open(board::kJackSwitch2, -1);
        return first || second;
    }
    int fd() const { return first_.fd(); }
    int state() const { return std::max(first_.state(), second_.state()); }
    bool second() const { return second_.state() > 0; }
    bool handle()
    {
        bool seen = first_.handle();
        return read(first_.reread() || seen);
    }
    bool reread() { return read(first_.reread()); }

private:
    bool read(bool first) { return second_.reread() || first; }

    fa::Headset first_, second_;
};

template <class Source> class JackWatchT {
public:
    bool open(const std::string& spec, int event_fd = -2)
    {
        present_ = hs_.open(spec, event_fd);
        detects_ = kJackPair ? present_ : !spec.empty();
        return present_;
    }
    bool detects() const { return detects_; }
    int fd() const { return hs_.fd(); }
    JackState state() const
    {
        if (!present_ || hs_.state() < 0)
            return JackState::Unknown;
        return hs_.state() > 0 ? JackState::In : JackState::Out;
    }
    bool second() const
    {
        if constexpr (kJackPair)
            return present_ && hs_.second();
        else
            return false;
    }
    bool handle() { return hs_.handle() && present_; }
    bool reread() { return hs_.reread() && present_; }
    bool take_dip()
    {
        if constexpr (board::kLineNeedsJack)
            return hs_.take_dip() && present_;
        else
            return false;
    }

private:
    Source hs_;
    bool present_ = false;
    bool detects_ = false;
};

inline fa::JackRead engine_jack(JackState s)
{
    return s == JackState::In ? fa::JackRead::In : s == JackState::Out ? fa::JackRead::Out : fa::JackRead::Unknown;
}

template <class E> void jack_to_engine(E& e, JackState s)
{
    e.set_jack(engine_jack(s));
}

using JackWatch =
    JackWatchT<std::conditional_t<board::kJackKind == board::JackKind::Extcon, fa::ExtconJack,
                                  std::conditional_t<kJackPair, JackPair, fa::Headset>>>;
constexpr const char* kJackSource =
    board::kJackKind == board::JackKind::Extcon ? board::kJackExtcon : board::kJackSwitch;

}
