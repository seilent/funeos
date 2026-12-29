#pragma once
#include <cstdint>
#include <string>

namespace fa {

constexpr uint32_t kFxPortBlock = 512;
constexpr uint32_t kFxPortFrames = 4096;
constexpr uint32_t kFxPortDeep = 16384;

struct FxWant {
    bool dsee = false;
    uint8_t dc = 0, vinyl = 0;
};

struct FxFacts {
    uint32_t rate = 0;
    int32_t codec = -1;
    int32_t kbps = -1;
    bool dsee = false;
    uint8_t dc = 0, vinyl = 0;
    bool on() const { return dsee || dc || vinyl; }
    bool operator==(const FxFacts& o) const
    {
        return rate == o.rate && codec == o.codec && kbps == o.kbps && dsee == o.dsee && dc == o.dc && vinyl == o.vinyl;
    }
    bool operator!=(const FxFacts& o) const { return !(*this == o); }
};

enum class FxGot : uint8_t { Wait, Set, Ran, Failed };

struct FxAnswer {
    FxGot got = FxGot::Wait;
    uint32_t frames = 0;
    uint32_t delay = 0;
};

class FxPort {
public:
    virtual ~FxPort() {}
    virtual bool start(int nice) = 0;
    virtual void stop() = 0;
    virtual bool running() const = 0;
    virtual bool has_vinyl() const = 0;
    virtual int fd() const = 0;
    virtual int64_t answer_ms() const = 0;
    virtual bool set(const FxFacts& f) = 0;
    virtual bool run(uint32_t frames) = 0;
    virtual FxAnswer take() = 0;
    virtual void cut() = 0;
    virtual float* in() = 0;
    virtual const float* out() const = 0;
    virtual void nice(int n) = 0;
    virtual const std::string& why() const = 0;
};

}
