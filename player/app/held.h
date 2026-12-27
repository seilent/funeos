#pragma once
#include <cstdint>
#include <string>

#include "../board/board.h"

namespace fd {

using RescueClock = int64_t (*)();
using RescueIoctl = int (*)(int fd, unsigned long req, void* arg);

struct HeldEnv {
    std::string root;
    int key = board::kRescueKey;
    bool logo = false;
    int open_ms = 2000, window_ms = 300, after_ms = 3000, cap_ms = 15000, step_ms = 20;
    RescueClock now = nullptr;
    void (*sleep_ms)(int) = nullptr;
    RescueIoctl io = nullptr;
};

struct HeldRead {
    bool held = false, opened = false, logo_seen = false;
    int64_t at = -1, end = -1;
};

HeldRead held_read(const HeldEnv& e);

}
