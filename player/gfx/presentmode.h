#pragma once
#include <cstdio>
#include <string>

#include "mempresent.h"

namespace fd {

namespace {

bool present_mode(const std::string& spec, PresentMode& mode, bool& kick)
{
    std::string m = spec;
    kick = false;
    size_t plus = m.find('+');
    if (plus != std::string::npos) {
        if (m.substr(plus + 1) != "kick") {
            fprintf(stderr, "funeos: FD_PRESENT %s: want MODE or MODE+kick\n", spec.c_str());
            return false;
        }
        kick = true;
        m = m.substr(0, plus);
    }
    if (m == "direct")
        mode = PresentMode::Direct;
    else if (m == "copy")
        mode = PresentMode::Copy;
    else if (m == "warp")
        mode = PresentMode::Warp;
    else {
        fprintf(stderr, "funeos: FD_PRESENT %s: mode is direct, copy or warp\n", spec.c_str());
        return false;
    }
    return true;
}

}

}
