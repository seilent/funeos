#pragma once
#include <cstdint>
#include <memory>

namespace fa {

enum class AacStep : uint8_t { Ok, Open, Config, Fill, Frame };

constexpr uint32_t kAacLc = 2;

struct AacInfo {
    uint32_t rate = 0;
    uint32_t channels = 0;
    uint32_t aot = 0;
    uint32_t frame_length = 0;
};

class AacCore {
public:
    virtual ~AacCore() {}
    virtual AacStep open_asc(const uint8_t* asc, uint32_t n) = 0;
    virtual AacStep open_adts() = 0;
    virtual AacStep decode(const uint8_t* unit, uint32_t n, int16_t* pcm, uint32_t cap, uint32_t& frames) = 0;
    virtual AacStep drain(int16_t* pcm, uint32_t cap, uint32_t& frames) = 0;
    virtual AacInfo info() const = 0;
    virtual void flush() = 0;
};

std::unique_ptr<AacCore> make_aac_core();
std::unique_ptr<AacCore> make_aac_fdk();
bool adts_asc(const uint8_t* h, uint32_t n, uint8_t asc[2]);

}
