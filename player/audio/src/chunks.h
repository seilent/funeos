#pragma once
#include <cstdint>
#include <mutex>
#include <vector>

namespace fa {

constexpr uint32_t kPoolChunk = 64u << 10;

enum class ChunkOwner : uint8_t { Svc, Phone };

class ChunkPool {
public:
    ChunkPool(uint32_t cap, uint32_t svc_cap, uint32_t phone_cap, bool required = false);
    ~ChunkPool();
    ChunkPool(const ChunkPool&) = delete;
    ChunkPool& operator=(const ChunkPool&) = delete;

    uint32_t reserve(ChunkOwner o, uint32_t want, uint32_t have = 0, uint32_t least = 0);
    void release(ChunkOwner o, uint32_t n);
    uint8_t* take(ChunkOwner o);
    void give(ChunkOwner o, uint8_t* p);

    uint32_t cap() const { return cap_; }
    uint32_t cap(ChunkOwner o) const;
    uint32_t reserved() const;
    uint32_t reserved(ChunkOwner o) const;
    uint32_t mapped() const;
    uint32_t mapped(ChunkOwner o) const;
    uint32_t locked() const;
    uint32_t locked_peak() const;
    void counts(uint32_t& reserved, uint32_t owner_reserved[2], uint32_t owner_mapped[2]) const;

    static void keep_freed(bool on);

private:
    struct Owner {
        uint32_t cap = 0, reserved = 0, mapped = 0;
        bool refused = false;
    };

    mutable std::mutex mu_;
    uint32_t cap_, reserved_ = 0, locked_ = 0, locked_peak_ = 0;
    Owner owners_[2];
    std::vector<uint8_t*> unlocked_chunks_;
    bool told_ = false;
    bool required_;
};

ChunkPool& chunk_pool();
void set_chunk_pool(ChunkPool* p);

}
