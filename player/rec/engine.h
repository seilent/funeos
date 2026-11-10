#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <sys/types.h>
#include <vector>

namespace fd::rec {

constexpr int64_t kLockRetryMs = 1000, kUsbWaitMs = 12000;
constexpr int kLockFdMin = 10, kEngineNice = 10;

struct EngineState {
    bool valid = false, paused = false;
    std::string row, step, end;
    int64_t start = -1;
    uint64_t done = 0, total = 0, io = 0;
    bool ended() const { return !end.empty(); }
    bool ok() const { return end == "ok" || !end.compare(0, 3, "ok "); }
    std::string what() const;
};

EngineState parse_engine_state(const std::string& s);
bool lock_held(const std::string& locks, const std::string& path);
int open_lock(const std::string& path, std::string& why);
int64_t uptime_cs(const std::string& path);
bool uevent_card(const char* buf, size_t n);
int uevent_open();

struct Spawn {
    std::vector<std::string> argv, envp;
    int out = -1, lock = -1, nice = 0;
    bool ignore_pipe = false;
};

pid_t spawn(const Spawn& s, std::string& why);
bool reaped(pid_t pid, int& rc);

}
