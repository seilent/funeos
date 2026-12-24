#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <thread>

#include "sleep.h"

namespace fd {

struct IdleFacts {
    bool screen_on = true, dark = false, boost = false, radios = false, keys = false;
    bool on = false, full = false, idle = false, deep = false;
    uint32_t steps = 0;
    int64_t remaining_ms = 0, ring_ms = 0;
};

constexpr const char* kIdleLock = "funeos-lp";
constexpr int64_t kIdlePollMs = 100;

class LowPower {
public:
    LowPower(const SleepPaths& p, SleepIo& io, const std::string& root, const std::string& run);
    ~LowPower();
    LowPower(const LowPower&) = delete;
    LowPower& operator=(const LowPower&) = delete;

    int event_fd() const;
    bool hold() const { return hold_; }
    int64_t next_at() const { return due_; }
    void idle(const IdleFacts& f, int64_t now);
    void tick(const IdleFacts& f, int64_t now);
    void drain(int64_t now);
    void stop();

private:
    struct Shared;
    bool once(unsigned bit);
    bool put(const std::string& path, const std::string& v, unsigned bit, const char* what);
    void engage(int64_t now);
    void release(int64_t now);
    void set_mode(int m, const IdleFacts& f, int64_t now);
    bool arm(const IdleFacts& f, int64_t now);
    void due(const IdleFacts& f, int64_t now);
    void reap(int64_t now);
    void settle();
    void save();
    void close_power();
    bool dma_blocks(bool on);

    Sleeper s_;
    SleepIo& io_;
    std::string dpidle_, cpulimit_, state_file_, lock_, unlock_, fb_sleep_, fb_wake_;
    std::shared_ptr<Shared> sh_;
    std::thread fb_, on_;
    bool engaged_ = false, hold_ = false, done_ = false, tripped_ = false, broken_ = false;
    int mode_ = 0, limit_ = 0, found_ = 0, power_fd_ = -1;
    uint32_t sleeps0_ = 0, wakes0_ = 0, steps0_ = 0, writes_ = 0, trips_ = 0, said_ = 0;
    int64_t alarm_ = 0, due_ = -1, on_at_ = -1;
};

}
