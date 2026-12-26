#pragma once
#include "fx.h"

namespace fd {

enum class Curve {
    Linear,
    ExpOut6,
    ExpIn6,
    ExpIn1,
    ExpOut1,
    ExpIn15,
    ExpIn2,
    ExpInOut2,
    Decel,
    Strip,
    Sine,
    Pop,
    BezierPop,
    EaseIn,
    EaseOut,
    PowOut17,
    CubicOut,
    SmoothStep,
    PowOut15,
    QuartOut,
    PowIn15,
    Sweep,
    Lift,
    Arrive,
    Roll,
    Soft,
    Level,
    Wipe,
};

fx curve(Curve c, fx t);
fx soft_slope(fx t);
fx exp_in(fx k, fx t);
fx sin_deg(fx deg);
fx cos_deg(fx deg);

}
