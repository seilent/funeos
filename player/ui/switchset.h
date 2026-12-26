#pragma once
#include <cstdint>

#include "prefs.h"

namespace fd {

struct SwitchPlan {
    Overlay ov;
    int cpu = 0;
};

SwitchPlan switch_plan(bool held, const Prefs& base);

}
