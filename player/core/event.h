#pragma once
#include <cstdint>

#include "fx.h"

namespace fd {

enum class Ev {
    KnobCw,
    KnobCcw,
    KnobSelect,
    KnobDouble,
    Prev,
    PrevHold,
    Play,
    PlayHold,
    PlayHoldLong,
    PlayDouble,
    Next,
    NextHold,
    PrevHoldEnd,
    NextHoldEnd,
    TouchDown,
    TouchMove,
    TouchUp,
    MediaPlay,
    MediaPause,
    RemoteRew,
    RemoteFf,
    RemoteRewEnd,
    RemoteFfEnd,
    VolUp,
    VolDown,
    PowerTap,
    PowerHold,
    PowerDouble,
    PowerHoldShort,
    PowerHoldShortEnd,
    VolUpHold,
    VolDownHold,
    VolUpRelease,
    VolDownRelease,
    SelectDown,
    SelectUp,
    HoldLocked,
    PivotPrev,
    PivotNext,
    Pad,
    PadHold,
    PadUp,
    PrevDown,
    PlayDown,
    NextDown,
    PlayUp,
};

enum class Src : uint8_t { Board, Remote, Avrcp };

enum class PadKey : uint8_t { None, Up, Down, Left, Right, Accept, Back, Context, Start, Y, L1, R1, L2, R2, Select };

constexpr fx kNoPx = INT32_MIN;

struct Event {
    Ev kind;
    int64_t ms = 0;
    fx x = 0, y = 0;
    Src src = Src::Board;
    bool nav = false;
    int64_t tap_at = -1;
    bool bare_lift = false;
    int64_t press_at = -1;
    fx px_x = kNoPx, px_y = kNoPx, ppu = 0;
    PadKey pad = PadKey::None;
    bool pad_rep = false;
    bool pad_kb = false;
    int64_t ns = -1;
    int64_t pressed() const { return press_at < 0 ? ms : press_at; }
};

constexpr int kDownPrev = 1, kDownPlay = 2, kDownNext = 4;

inline bool press_end(Ev k)
{
    return k == Ev::PrevHoldEnd || k == Ev::NextHoldEnd || k == Ev::RemoteRewEnd || k == Ev::RemoteFfEnd ||
           k == Ev::VolUpRelease || k == Ev::VolDownRelease || k == Ev::SelectUp || k == Ev::PowerHoldShortEnd;
}

inline bool blind_passes(Ev k)
{
    return press_end(k) || k == Ev::TouchUp || k == Ev::PadUp || k == Ev::VolUpHold || k == Ev::VolDownHold ||
           k == Ev::PlayUp;
}

inline Ev key_of(Ev k)
{
    switch (k) {
    case Ev::PrevHold:
    case Ev::PrevHoldEnd:
        return Ev::Prev;
    case Ev::NextHold:
    case Ev::NextHoldEnd:
        return Ev::Next;
    case Ev::PlayHold:
    case Ev::PlayHoldLong:
    case Ev::PlayDouble:
    case Ev::SelectDown:
    case Ev::SelectUp:
        return Ev::Play;
    case Ev::VolUpHold:
    case Ev::VolUpRelease:
        return Ev::VolUp;
    case Ev::VolDownHold:
    case Ev::VolDownRelease:
        return Ev::VolDown;
    case Ev::PowerHold:
    case Ev::PowerDouble:
    case Ev::PowerHoldShort:
    case Ev::PowerHoldShortEnd:
        return Ev::PowerTap;
    case Ev::RemoteRewEnd:
        return Ev::RemoteRew;
    case Ev::RemoteFfEnd:
        return Ev::RemoteFf;
    default:
        return k;
    }
}

inline Event std_event(Event e)
{
    e.ppu = tok::u;
    e.px_x = fx_mul(e.x, tok::u);
    e.px_y = fx_mul(e.y, tok::u);
    return e;
}

inline Event scoped(Event e)
{
    if (e.px_x == kNoPx) {
        e.ppu = fd::ppu();
        e.px_x = fx_mul(e.x, e.ppu);
        e.px_y = fx_mul(e.y, e.ppu);
    } else if (e.ppu != fd::ppu()) {
        e.ppu = fd::ppu();
        e.x = fx_div(e.px_x, e.ppu);
        e.y = fx_div(e.px_y, e.ppu);
    }
    return e;
}

}
