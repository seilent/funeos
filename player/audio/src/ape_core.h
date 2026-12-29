#pragma once

#include <cstddef>
#include <cstdint>

namespace fa {

constexpr uint32_t kApeChannels = 8;
constexpr uint32_t kApeBlocks = 1024;
constexpr uint32_t kApeMinInput = 16384;
constexpr uint32_t kApePad = 4;
#if defined(FA_APE_32)
constexpr bool kApe32 = true;
#else
constexpr bool kApe32 = false;
#endif

struct ApeBits;

struct ApeInfo {
    uint32_t version, level, flags, bits, channels, rate, blocks_per_frame, final_blocks, frames, seek_count;
    uint64_t seek_at, first_frame, audio_bytes;
};

bool ape_info(const uint8_t* head, size_t bytes, ApeInfo& out, const char*& why);

#if defined(FA_APE_32)
uint32_t ape_float_bits(int32_t v);
#endif

class ApeCore {
public:
    ApeCore() = default;
    ~ApeCore();
    ApeCore(const ApeCore&) = delete;
    ApeCore& operator=(const ApeCore&) = delete;

    bool setup(const ApeInfo& info);
    bool frame(uint32_t blocks, uint32_t skip, bool second = false);
    int decode(const uint8_t* in, uint32_t avail, uint32_t& used, int32_t* const* out, uint32_t n);
    bool sound() const;
    bool split() const;
    size_t state_bytes() const;
    void* state();
    const void* state() const;

private:
    struct State;
    struct Channel;

    template <class T>
    uint32_t run(ApeBits& bits, T* const* x, int32_t* const* out, uint32_t n, uint32_t keep);
    bool finish(int32_t* const* out, uint32_t n);
    Channel& channel(uint32_t c);
    template <class T>
    bool filters(uint32_t c, T* x, uint32_t n);

    uint8_t* raw_ = nullptr;
    uint8_t* mem_ = nullptr;
    int64_t* wide_ = nullptr;
    size_t bytes_ = 0;
    size_t first_ = 0;
    size_t stride_ = 0;
    size_t taps_at_ = 0;
    uint32_t level_ = 0;
    uint32_t bits_ = 0;
    uint32_t channels_ = 0;
    uint32_t max_blocks_ = 0;
    bool old_ = false;
};

}
