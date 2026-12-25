#pragma once
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <type_traits>

#include "../board/board.h"
#include "cpuboost.h"

namespace fd {

constexpr int kFloorBoundMs = 1000;

class GpuFloor {
public:
    ~GpuFloor();
    bool open(const char* node, uint64_t floor, uint64_t rest);
    void tick(int64_t now_ms, const char* motion);
    int64_t next_at() const;
    int clock_mhz() const;
    void stop(int64_t now_ms);

private:
    struct Shared {
        std::string path;
        uint64_t hz[2] = {};
        std::mutex mu;
        std::condition_variable cv;
        int want = 0, written = -1;
        bool quit = false, busy = false, failed = false;
    };
    static void run(std::shared_ptr<Shared> s);
    void post(int v, int64_t now);
    bool late(int64_t now);
    void off(int64_t now);

    std::shared_ptr<Shared> s_;
    std::string clock_;
    std::thread th_;
    uint64_t floor_ = 0, rest_ = 0;
    bool on_ = false, gone_ = false;
    const char* motion_ = "";
    int64_t first_ = 0, last_ = 0, since_ = -1;
};

struct NoFloor {
    bool open(const char*, uint64_t, uint64_t) { return false; }
    void tick(int64_t, const char*) {}
    int64_t next_at() const { return -1; }
    int clock_mhz() const { return -1; }
    void stop(int64_t) {}
};

constexpr bool kGpuFloorOn = *board::kGpuFloorNode != '\0';
using Floor = std::conditional_t<kGpuFloorOn, GpuFloor, NoFloor>;

}
