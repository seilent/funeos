#pragma once
#include <cstdint>
#include <string>
#include <type_traits>

#include "../board/board.h"

namespace fd {

struct DarkFacts {
    bool dark = false, plays = false;
    const char* hold = nullptr;
    uint32_t load = 0, key = 0;
};

class DarkRest {
public:
    bool open(const char* node, uint64_t low);
    void tick(int64_t now_ms, const DarkFacts& f);
    void up(const char* why);
    void start();
    void wake();
    void lit();
    int64_t next_at() const { return due_; }

private:
    enum class Wrote { Ok, Refused, Unmoved };
    Wrote put(uint64_t v, uint64_t& back, int& err);
    void down();

    std::string max_, cur_;
    uint64_t top_ = 0, low_ = 0;
    bool asked_ = false, down_ = false, tried_ = false, owed_ = false, heavy_ = false;
    uint32_t load_seen_ = 0, heavy_key_ = 0;
    int64_t due_ = -1;
};

struct NoDarkRest {
    bool open(const char*, uint64_t) { return false; }
    void tick(int64_t, const DarkFacts&) {}
    void up(const char*) {}
    void start() {}
    void wake() {}
    void lit() {}
    int64_t next_at() const { return -1; }
};

constexpr bool kDarkRestOn = *board::kDarkMemNode != '\0';
using MemRest = std::conditional_t<kDarkRestOn, DarkRest, NoDarkRest>;

}
