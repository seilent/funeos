#pragma once
#include <cstddef>
#include <cstdint>
#include "format.h"

namespace fa {

constexpr uint32_t kStretchUnity = 100;
constexpr uint32_t kStretchMin = 75;
constexpr uint32_t kStretchMax = 200;
constexpr uint32_t kStretchRateMin = 8000;
constexpr uint32_t kStretchRateMax = 96000;
constexpr uint32_t kStretchPitchLo = 65;
constexpr uint32_t kStretchPitchHi = 400;
constexpr uint32_t kStretchBlock = 4096;

class Stretch {
public:
    Stretch();
    ~Stretch();
    Stretch(const Stretch&) = delete;
    Stretch& operator=(const Stretch&) = delete;

    static bool fits(const PcmFormat& f, uint32_t speed);
    bool open(const PcmFormat& f, uint32_t speed);
    void reset();
    uint8_t* input(uint32_t& room);
    uint32_t run(uint32_t frames, uint8_t* out, uint32_t cap);
    uint32_t drain(uint8_t* out, uint32_t cap);
    uint32_t held() const;
    uint64_t source() const { return src_ / kStretchUnity; }
    size_t bytes() const { return bytes_; }
    size_t used() const { return used_; }

private:
    enum class Phase : uint8_t { Pick, Copy, Lead, Fade };

    template <typename T>
    void decimate();
    template <typename T>
    uint32_t search(uint32_t at) const;
    template <typename T>
    uint32_t produce(uint8_t* out, uint32_t cap);
    void more();
    uint32_t make(uint8_t* out, uint32_t cap);
    void compact();
    void finish();

    uint8_t* in_ = nullptr;
    int32_t* y1_ = nullptr;
    int32_t* y2_ = nullptr;
    size_t bytes_ = 0, used_ = 0;
    PcmFormat fmt_;
    uint32_t fb_ = 0, cap_ = 0, need_ = 0;
    uint32_t d1_ = 1, d2_ = 3, lo2_ = 0, hi2_ = 0;
    uint32_t rd_ = 0, wr_ = 0, n1_ = 0, n2_ = 0, rest_ = 0;
    uint32_t speed_ = kStretchUnity;
    int32_t err_ = 0;
    Phase phase_ = Phase::Pick;
    bool tail_ = false;
    uint32_t left_ = 0, from_ = 0, to_ = 0, next_ = 0, fade_ = 0, at_ = 0, step_ = 0;
    uint64_t wrote_ = 0, src_ = 0;
};

}
