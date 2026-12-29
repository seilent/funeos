#pragma once
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <string>

#include "fxport.h"
#include "ring.h"

namespace fa {

enum class FxStep : uint8_t { Idle, Moved, Answer, Room, Failed };

class FxStage {
public:
    static constexpr uint32_t kRecBytes = kFxPortDeep * 8;
    static constexpr uint32_t kRoomRecs = 8;
    static constexpr uint32_t kRamp = 480;

    explicit FxStage(FxPort& port) : port_(port), tail_(new float[size_t(kRamp) * 2]) {}

    static bool fits(const PcmFormat& f);
    static bool fits_dsee(uint32_t rate) { return rate == 44100 || rate == 48000; }
    bool active() const { return cur_.on() || own_ready_ || holds() || state_ != State::Idle; }
    bool holds() const { return !segs_.empty(); }
    bool free() const { return !own_ready_; }
    int fd() const { return port_.fd(); }
    int64_t until() const { return until_; }
    uint32_t room() const;
    std::string why() const { return late_ ? "no answer in " + std::to_string(late_) + " ms" : port_.why(); }

    RecHeader* own(uint32_t payload);
    bool owns(const RecHeader* r) const { return r && reinterpret_cast<const uint8_t*>(r) == own_.get(); }
    void prime(const RecHeader* before, const RecHeader* last);
    void put(const FxFacts& want, bool flows);
    FxStep step(PcmRing& ring, bool drain, bool deep, int nice, const std::function<void(RecHeader*)>& commit);
    void flush();
    void drop(uint32_t lo, uint32_t hi);
    void off();

private:
    enum class State : uint8_t { Idle, Setting, Running, Out };
    struct Seg {
        RecHeader h;
        uint32_t left;
        bool dead;
    };

    bool emit(PcmRing& ring, const std::function<void(RecHeader*)>& commit);
    FxStep send(uint32_t frames);
    FxStep set(const FxFacts& f, int nice);
    void feed(uint32_t top);
    bool copy(PcmRing& ring, const std::function<void(RecHeader*)>& commit);
    float* past(uint32_t n);
    void keep_plain(const RecHeader* r);
    void spare(const float* out, uint32_t frames);
    bool short_tail() const;
    bool leaving() const { return own_ready_ && flows_ && cur_.on(); }
    void blend(const float* in, const PcmFormat& f, uint32_t frames, uint8_t* p);
    FxStep opened(uint32_t delay);

    FxPort& port_;
    std::unique_ptr<float[]> tail_;
    State state_ = State::Idle;
    FxFacts cur_, want_, asked_, passed_;
    std::unique_ptr<uint8_t[]> own_;
    uint32_t own_cap_ = 0, own_at_ = 0;
    std::unique_ptr<float[]> past_;
    uint32_t past_n_ = 0, shown_ = 0;
    uint32_t tail_n_ = 0, tail_at_ = 0, tail_got_ = 0;
    bool own_ready_ = false, own_seg_ = false, dead_ = false, flows_ = false, primed_ = false, leaves_ = false;
    std::deque<Seg> segs_;
    uint32_t fill_ = 0, sent_ = 0, out_at_ = 0, cut_ = 0;
    int64_t until_ = 0, late_ = 0, wait_ms_ = 0;
};

}
