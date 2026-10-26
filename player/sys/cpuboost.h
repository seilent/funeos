#pragma once
#include <cstdint>
#include <string>
#include <type_traits>

#include "../board/board.h"

namespace fd {

constexpr int kBoostIdleMs = 300;

class CpuBoost {
public:
    bool open(const char* policy);
    void tick(int64_t now_ms, bool drawing);
    int64_t next_at() const { return on_ ? last_ + kBoostIdleMs : -1; }
    void stop();
    bool on() const { return on_; }
    int errors() const { return errors_; }

private:
    bool put(const std::string& v);

    std::string dir_, path_, max_, min_;
    bool on_ = false, held_ = false;
    int errors_ = 0;
    int64_t last_ = 0;
};

struct NoBoost {
    bool open(const char*) { return false; }
    void tick(int64_t, bool) {}
    int64_t next_at() const { return -1; }
    void stop() {}
};

using Boost = std::conditional_t<board::kCpuBoost, CpuBoost, NoBoost>;

}
