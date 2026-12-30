#include "chunks.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/mman.h>

namespace fa {

namespace {

std::atomic<ChunkPool*> g_pool{nullptr};
std::atomic<bool> g_keep{false};

struct Kept {
    std::mutex mu;
    std::vector<uint8_t*> list;
};

Kept& kept()
{
    static Kept* k = new Kept;
    return *k;
}

}

ChunkPool::ChunkPool(uint32_t cap, uint32_t svc_cap, uint32_t phone_cap, uint32_t radio_cap, bool required)
    : cap_(cap), required_(required)
{
    owners_[(int)ChunkOwner::Svc].cap = svc_cap;
    owners_[(int)ChunkOwner::Phone].cap = phone_cap;
    owners_[(int)ChunkOwner::Radio].cap = radio_cap;
}

ChunkPool::~ChunkPool()
{
    ChunkPool* self = this;
    g_pool.compare_exchange_strong(self, nullptr);
}

uint32_t ChunkPool::reserve(ChunkOwner o, uint32_t want, uint32_t have, uint32_t least)
{
    std::lock_guard<std::mutex> g(mu_);
    Owner& w = owners_[(int)o];
    uint32_t mine = w.cap > w.reserved ? w.cap - w.reserved : 0;
    uint32_t all = cap_ > reserved_ ? cap_ - reserved_ : 0;
    uint32_t n = std::min({want, mine, all});
    if (have + n < least && have + want >= least)
        n = 0;
    w.reserved += n;
    reserved_ += n;
    return n;
}

void ChunkPool::release(ChunkOwner o, uint32_t n)
{
    std::lock_guard<std::mutex> g(mu_);
    Owner& w = owners_[(int)o];
    n = std::min(n, w.reserved);
    w.reserved -= n;
    reserved_ -= n;
}

uint8_t* ChunkPool::take(ChunkOwner o)
{
    {
        std::lock_guard<std::mutex> g(mu_);
        Owner& w = owners_[(int)o];
        if (w.mapped >= w.reserved)
            return nullptr;
        w.mapped++;
    }
    void* p = mmap(nullptr, kPoolChunk, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED) {
        std::lock_guard<std::mutex> g(mu_);
        owners_[(int)o].mapped--;
        return nullptr;
    }
    bool locked = mlock(p, kPoolChunk) == 0;
    int e = errno;
    bool tell = false;
    {
        std::lock_guard<std::mutex> g(mu_);
        Owner& w = owners_[(int)o];
        if (locked) {
            locked_++;
            locked_peak_ = std::max(locked_peak_, locked_);
            w.refused = false;
        } else if (required_) {
            w.mapped--;
            tell = !w.refused;
            w.refused = true;
        } else {
            unlocked_chunks_.push_back(static_cast<uint8_t*>(p));
            tell = !told_;
            told_ = true;
        }
    }
    if (!locked && required_) {
        munmap(p, kPoolChunk);
        if (tell)
            fprintf(stderr, "funeos: stream pool chunk mlock: %s, the chunk is not taken\n", strerror(e));
        return nullptr;
    }
    if (tell)
        fprintf(stderr, "funeos: stream pool chunk not locked in RAM: %s\n", strerror(e));
    return static_cast<uint8_t*>(p);
}

void ChunkPool::give(ChunkOwner o, uint8_t* p)
{
    if (!p)
        return;
    {
        std::lock_guard<std::mutex> g(mu_);
        Owner& w = owners_[(int)o];
        if (w.mapped)
            w.mapped--;
        auto it = std::find(unlocked_chunks_.begin(), unlocked_chunks_.end(), p);
        if (it != unlocked_chunks_.end())
            unlocked_chunks_.erase(it);
        else if (locked_)
            locked_--;
    }
    if (g_keep.load()) {
        mprotect(p, kPoolChunk, PROT_NONE);
        std::lock_guard<std::mutex> g(kept().mu);
        kept().list.push_back(p);
        return;
    }
    munmap(p, kPoolChunk);
}

uint32_t ChunkPool::cap(ChunkOwner o) const
{
    std::lock_guard<std::mutex> g(mu_);
    return owners_[(int)o].cap;
}

uint32_t ChunkPool::reserved() const
{
    std::lock_guard<std::mutex> g(mu_);
    return reserved_;
}

uint32_t ChunkPool::reserved(ChunkOwner o) const
{
    std::lock_guard<std::mutex> g(mu_);
    return owners_[(int)o].reserved;
}

uint32_t ChunkPool::mapped() const
{
    std::lock_guard<std::mutex> g(mu_);
    uint32_t n = 0;
    for (const Owner& o : owners_)
        n += o.mapped;
    return n;
}

uint32_t ChunkPool::mapped(ChunkOwner o) const
{
    std::lock_guard<std::mutex> g(mu_);
    return owners_[(int)o].mapped;
}

uint32_t ChunkPool::locked() const
{
    std::lock_guard<std::mutex> g(mu_);
    return locked_;
}

uint32_t ChunkPool::locked_peak() const
{
    std::lock_guard<std::mutex> g(mu_);
    return locked_peak_;
}

void ChunkPool::counts(uint32_t& reserved, uint32_t owner_reserved[kChunkOwners],
                       uint32_t owner_mapped[kChunkOwners]) const
{
    std::lock_guard<std::mutex> g(mu_);
    reserved = reserved_;
    for (int i = 0; i < kChunkOwners; i++) {
        owner_reserved[i] = owners_[i].reserved;
        owner_mapped[i] = owners_[i].mapped;
    }
}

void ChunkPool::keep_freed(bool on)
{
    g_keep = on;
    if (on)
        return;
    std::lock_guard<std::mutex> g(kept().mu);
    for (uint8_t* p : kept().list)
        munmap(p, kPoolChunk);
    kept().list.clear();
}

ChunkPool& chunk_pool()
{
    ChunkPool* p = g_pool.load();
    if (!p) {
        fprintf(stderr, "funeos: no stream chunk pool set\n");
        abort();
    }
    return *p;
}

void set_chunk_pool(ChunkPool* p) { g_pool = p; }

}
