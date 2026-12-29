#pragma once
#include <cstdint>
#include <vector>
#include "ring.h"

namespace fa {

constexpr int kBeatHopMs = 10, kBeatWindow = 1200, kBeatFresh = 400;

struct BeatHop {
    uint32_t track, ms;
    uint8_t low, high;
};

struct BeatGrid {
    double at = 0, period = 0;
    bool on() const { return period > 0; }
    double off(double ms) const;
};

class BeatTap {
public:
    void stop() { on_ = false; }
    template <class F> void feed(const RecHeader& r, const uint8_t* pcm, F out)
    {
        if (!open(r))
            return;
        for (uint32_t at = 0; at < r.frames;)
            if (run(r, pcm, at))
                out(hop());
    }

private:
    bool open(const RecHeader& r);
    bool run(const RecHeader& r, const uint8_t* pcm, uint32_t& at);
    BeatHop hop();

    bool on_ = false;
    uint32_t track_ = 0, rate_ = 0, speed_ = 0, stride_ = 1, skip_ = 0, hop_ = 0, left_ = 0, n_ = 0, ms_ = 0;
    uint64_t next_ = 0;
    float k_ = 0, a_ = 0, b_ = 0, low_ = 0, high_ = 0;
};

struct BeatFit {
    float period = 0, phase = 0, clear = 0;
};

std::vector<float> beat_rises(const uint8_t* low, const uint8_t* high, int n);
BeatFit beat_fit(const std::vector<float>& rise);

class BeatTracker {
public:
    bool window(uint32_t from_ms, const uint8_t* low, const uint8_t* high, int n);
    const BeatGrid& grid() const { return grid_; }
    float clear() const { return clear_; }

private:
    BeatGrid grid_;
    BeatFit had_;
    double had_at_ = 0, first_ = 0, set_ = 0;
    float clear_ = 0;
    int half_ = 0, other_ = 0;
};

class BeatSong {
public:
    void hop(const BeatHop& h);
    bool due() const { return fresh_ >= kBeatFresh && (int)low_.size() >= kBeatWindow; }
    uint32_t track() const { return track_; }
    struct Window {
        uint32_t track = 0, from = 0;
        std::vector<uint8_t> low, high;
        BeatTracker state;
    };
    Window take();
    void put(const Window& w);
    const BeatTracker& state() const { return state_; }
    void start(uint32_t track);

private:
    uint32_t track_ = 0, next_ = 0;
    int fresh_ = 0;
    std::vector<uint8_t> low_, high_;
    BeatTracker state_;
};

}
