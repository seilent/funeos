#pragma once
#include <cstdint>
#include "eq.h"

namespace fa {

constexpr int16_t kLoudSilent = INT16_MIN;
constexpr uint32_t kLoudChunk = 1024;
constexpr int kLoudBins = 800;

struct LoudDone {
    uint32_t key, begin_ms, end_ms;
    int16_t lufs;
    uint16_t peak;
};

class LoudMeter {
public:
    bool start(uint32_t rate, uint32_t channels, uint64_t want);
    void stop() { on_ = false; }
    bool on() const { return on_; }
    bool counted() const { return subs_ >= 4; }
    uint64_t count() const { return count_; }
    uint64_t want() const { return want_; }
    void feed(const void* pcm, uint32_t bytes, uint32_t frames, int32_t* work);
    void result(int16_t& lufs, uint16_t& peak) const;

private:
    void close_sub();

    EqRateRow row_{};
    EqState st_{};
    uint32_t row_rate_ = 0, rate_ = 0, channels_ = 0, subs_ = 0, peak_ = 0;
    bool on_ = false;
    uint64_t want_ = 0, count_ = 0, edge_ = 0, sum_ = 0;
    uint64_t part_[4] = {};
    uint32_t bins_[kLoudBins] = {};
};

}
