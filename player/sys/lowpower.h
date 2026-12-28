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
    bool playing = false, drawn = false, open = false;
    uint32_t steps = 0;
    int64_t remaining_ms = 0, ring_ms = 0;
};

constexpr const char* kIdleLock = "funeos-lp";
constexpr int64_t kIdlePollMs = 100;

class GpuLeft {
public:
    GpuLeft(SleepIo& io, const std::string& root, const std::string& run);
    ~GpuLeft();
    GpuLeft(const GpuLeft&) = delete;
    GpuLeft& operator=(const GpuLeft&) = delete;

    int64_t next_at() const { return own_ ? due_ : -1; }
    void tick(const IdleFacts& f, int64_t now);
    void stop();
    void woke(int64_t now);
    bool busy() const;
    bool looked() const { return looked_; }

private:
    struct Clocks {
        bool gpu = false, common = false, larb = false;
        uint64_t irqs = 0;
        bool left() const { return gpu || (common && !larb); }
    };
    struct Clear;
    Clocks read();
    void clear();
    void cleared(const Clocks& c);

    SleepIo& io_;
    std::string clocks_, irqs_, mounts_, dir_;
    std::shared_ptr<Clear> job_;
    std::thread th_;
    Clocks seen_;
    int64_t due_ = -1, from_ = 0;
    bool own_ = false, off_ = false, sure_ = false, after_ = false, done_ = false, said_ = false,
         ended_ = false, looked_ = false;
};

class LowPower {
public:
    LowPower(const SleepPaths& p, SleepIo& io, const std::string& root, const std::string& run);
    ~LowPower();
    LowPower(const LowPower&) = delete;
    LowPower& operator=(const LowPower&) = delete;

    int event_fd() const;
    bool hold() const { return hold_; }
    int64_t next_at() const
    {
        int64_t t = due_;
        for (int64_t x : {parked_ ? -1 : gpu_.next_at(), rest_, deep_ ? -1 : quiet_})
            if (x >= 0 && (t < 0 || x < t))
                t = x;
        return t;
    }
    void idle(const IdleFacts& f, int64_t now);
    void tick(const IdleFacts& f, int64_t now);
    void drain(int64_t now);
    void starts();
    void stop();
    bool down() const;
    bool settled();
    int park();
    int let_go();
    void take_back();
    std::string holders();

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
    void deep(bool on);
    bool relock();
    int64_t deeps();

    Sleeper s_;
    SleepIo& io_;
    GpuLeft gpu_;
    std::string dpidle_, cpulimit_, state_file_, lock_, unlock_, fb_sleep_, fb_wake_, mounts_, debug_dir_, idles_;
    std::shared_ptr<Shared> sh_;
    std::thread fb_, on_;
    bool engaged_ = false, hold_ = false, done_ = false, tripped_ = false, broken_ = false,
         deep_ = false, parked_ = false, loose_ = false, unsettled_ = true, was_down_ = false;
    int mode_ = 0, limit_ = 0, found_ = 0, power_fd_ = -1;
    uint32_t sleeps0_ = 0, wakes0_ = 0, steps0_ = 0, writes_ = 0, trips_ = 0, said_ = 0;
    int64_t alarm_ = 0, due_ = -1, on_at_ = -1, rest_ = -1, rest0_ = 0, quiet_ = -1, deeps0_ = -1;
};

}
