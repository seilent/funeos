#pragma once
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <string>

#include "../board/board.h"

namespace fd {

struct MemGatePaths {
    std::string proc, meminfo, run_dir, dev_dir;
};

struct PageIn {
    const void* p = nullptr;
    size_t bytes = 0, at = 0;

    int run(int cap);
    bool done() const { return at >= bytes; }
};

template <bool Ledger> struct GateModeSlot {
    static constexpr board::GateMode mode = board::kMem.gate;
    static constexpr long net_kb = board::kMem.gate_net_kb;
    void set_mode(board::GateMode, long) {}
};

template <> struct GateModeSlot<true> {
    board::GateMode mode = board::kMem.gate;
    long net_kb = board::kMem.gate_net_kb;
    void set_mode(board::GateMode m, long kb)
    {
        mode = m;
        net_kb = kb;
    }
};

enum class GateStep { Ok, Low, Exit };

class MemGate : public GateModeSlot<board::kMem.ledger> {
public:
    static constexpr clockid_t kClock = board::kLpaSleep ? CLOCK_MONOTONIC : CLOCK_BOOTTIME;

    void start(const MemGatePaths& p, long gate_kb);
    GateStep tick(int64_t ms, bool healthy);
    long gate_kb() const { return gate_kb_; }
    long avail_kb() const { return avail_kb_; }
    long floor_kb() const { return floor_kb_; }
    bool read_now() const { return fresh_; }

private:
    MemGatePaths p_;
    GateStep floor_step(long anon, long swap);
    void end();

    long gate_kb_ = 0, floor_kb_ = board::kMemFloorKb, avail_kb_ = -1;
    bool off_ = false, dev_ = false, fresh_ = false;
    int beats_ = 0, over_ = 0;
    int64_t last_ = -1;
};

}
