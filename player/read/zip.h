#pragma once
#include <cstddef>
#include <cstdint>
#include <string_view>

#include "read.h"

namespace fd {

constexpr size_t kReadChunk = 64u << 10;
constexpr size_t kOutChunk = 32u << 10;
constexpr int kRawBits = 15;
constexpr size_t kInflateWindow = (size_t)1 << kRawBits;
constexpr size_t kInflateState = 8u << 10;

enum class RawStep { More, End, Bad, Room };

class RawInflate {
public:
    bool init(Arena& arena);
    bool reset();
    RawStep step(const uint8_t* in, size_t n, size_t& used, uint8_t* out, size_t m, size_t& made);

private:
    void* z_ = nullptr;
};

struct ZipEntry {
    uint32_t hash = 0;
    uint32_t meta = 0;
    uint32_t data = 0;
    uint32_t csize = 0;
    uint32_t usize = 0;
    uint32_t crc = 0;

    uint32_t cd_off() const { return meta & 0xFFFFFu; }
    uint32_t name_len() const { return meta >> 20 & 0x7FFu; }
    bool deflated() const { return meta >> 31; }
};
static_assert(sizeof(ZipEntry) == 24, "zip entry index");
static_assert(kCdMax <= (1u << 20) && kZipNameMax <= 0x7FFu, "zip entry meta holds the cd offset and the name length");

constexpr int kZipNone = -1;
constexpr int kZipIo = -2;

class Zip {
public:
    ReadStatus open(ReadJob& j, Arena& keep);
    int find(std::string_view name) const;
    bool name(uint32_t i, char* out, uint32_t& n) const;
    uint32_t count() const { return n_; }
    const ZipEntry& at(uint32_t i) const { return e_[i]; }

private:
    ZipEntry* e_ = nullptr;
    uint32_t n_ = 0;
    int fd_ = -1;
    uint64_t cd_ = 0;
};

class ZipRead {
public:
    ReadStatus open(ReadJob& j, const Zip& z, uint32_t entry, uint64_t cap, ReadPart part);
    ReadStatus next(ReadJob& j, const uint8_t*& p, size_t& n);
    void scratch(Arena& a) { scratch_ = &a; }

private:
    ReadStatus finish(ReadJob& j);
    ReadStatus refill();

    Arena* scratch_ = nullptr;
    Arena* from_ = nullptr;
    int fd_ = -1;
    ZipEntry e_{};
    uint64_t in_at_ = 0, in_left_ = 0, out_left_ = 0, since_ = 0;
    uint32_t crc_ = 0;
    uint8_t* in_ = nullptr;
    uint8_t* out_ = nullptr;
    size_t in_pos_ = 0, in_len_ = 0;
    RawInflate inf_;
    bool inf_ready_ = false, end_ = false, done_ = true;
};

enum class Href : uint8_t { Ok, Drop };

Href href_zip(std::string_view base, std::string_view href, char* out, uint32_t& n, uint64_t& frag, bool self);
std::string_view zip_dir(std::string_view name);

}
