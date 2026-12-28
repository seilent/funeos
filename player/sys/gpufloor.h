#pragma once
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <type_traits>

#include "../board/board.h"
#include "../core/monocond.h"
#include "cpuboost.h"

namespace fd {

constexpr int kFloorBoundMs = 1000;
constexpr int kEasySpanMs = 1000, kEasyFrames = 20, kEasySlow = 3;
constexpr int64_t kEasyNs = 7000000, kEasySlowNs = 10000000, kEasyEndNs = 12000000;

class GpuFloor {
public:
    ~GpuFloor();
    bool open(const char* node, uint64_t floor, uint64_t rest, uint64_t easy);
    void tick(int64_t now_ms, const char* motion, bool drift);
    void took(int64_t now_ms, int64_t gpu_ns);
    int64_t next_at() const;
    int clock_mhz() const;
    void stop(int64_t now_ms);

private:
    struct Shared {
        std::string path;
        uint64_t hz[3] = {};
        std::mutex mu;
        MonoCond cv;
        int want = 0, written = -1;
        bool quit = false, busy = false, failed = false;
    };
    static void run(std::shared_ptr<Shared> s);
    void post(int v, int64_t now);
    bool late(int64_t now);
    void off(int64_t now);
    void unease();

    std::shared_ptr<Shared> s_;
    std::string clock_;
    std::thread th_;
    uint64_t floor_ = 0, rest_ = 0, easy_hz_ = 0;
    bool on_ = false, gone_ = false, drift_ = false, easy_ = false;
    int level_ = 0, easy_n_ = 0, slow_n_ = 0;
    const char* motion_ = "";
    int64_t first_ = 0, last_ = 0, since_ = -1, easy_from_ = -1;
};

struct NoFloor {
    bool open(const char*, uint64_t, uint64_t, uint64_t) { return false; }
    void tick(int64_t, const char*, bool) {}
    void took(int64_t, int64_t) {}
    int64_t next_at() const { return -1; }
    int clock_mhz() const { return -1; }
    void stop(int64_t) {}
};

constexpr bool kGpuFloorOn = *board::kGpuFloorNode != '\0';
using Floor = std::conditional_t<kGpuFloorOn, GpuFloor, NoFloor>;

}
