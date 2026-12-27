#pragma once
#include <cstdint>
#include <string>

namespace fa {

constexpr uint32_t kFxPortBlock = 512;
constexpr uint32_t kFxPortFrames = 4096;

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
    virtual int fd() const = 0;
    virtual int64_t answer_ms() const = 0;
    virtual bool set(uint32_t rate, int32_t codec, int32_t kbps) = 0;
    virtual bool run(uint32_t frames) = 0;
    virtual FxAnswer take() = 0;
    virtual float* in() = 0;
    virtual const float* out() const = 0;
    virtual void nice(int n) = 0;
    virtual const std::string& why() const = 0;
};

}
