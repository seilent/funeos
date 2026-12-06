#pragma once
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace fa {
class Source;
}

namespace fd {

constexpr uint64_t kOggPacketCap = 64u << 20;

uint32_t ogg_crc(const uint8_t* p, size_t n, uint32_t crc = 0);

class OggPackets {
public:
    OggPackets(int fd, uint64_t size, int* err = nullptr, const std::atomic<bool>* stop = nullptr,
               bool* stopped = nullptr, fa::Source* src = nullptr)
        : fd_(fd), size_(size), err_(err), stop_(stop), stopped_(stopped), src_(src)
    {
    }
    bool open();
    size_t read(void* dst, size_t n);
    bool skip(uint64_t n);
    bool next();
    uint64_t tell();
    bool bad() const { return bad_; }
    uint32_t serial() const { return serial_; }

private:
    bool get(uint64_t off, void* dst, size_t n) const;
    bool load(uint64_t pos, bool first);
    bool body();
    bool advance();
    bool fail();

    int fd_;
    uint64_t size_;
    int* err_;
    const std::atomic<bool>* stop_;
    bool* stopped_;
    fa::Source* src_;
    uint32_t serial_ = 0;
    uint64_t body_off_ = 0, next_ = 0, taken_ = 0;
    uint8_t head_[27 + 255] = {};
    int nseg_ = 0, seg_ = 0;
    uint32_t body_len_ = 0, pos_ = 0, rem_ = 0;
    bool loaded_ = false, end_ = false, bad_ = false;
    std::vector<uint8_t> buf_;
};

bool ogg_last_granule(int fd, uint64_t size, uint32_t serial, uint64_t& granule, int* err = nullptr);

}
