#include "arena.h"

#include <cstring>
#include <sys/mman.h>

#include "../core/memledger.h"

namespace fd {

namespace {

thread_local Arena* g_arena = nullptr;
constexpr size_t kAlign = 16;

void* map_pages(void* at, size_t n)
{
    void* p = mmap(at, n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | (at ? MAP_FIXED : 0), -1, 0);
#ifdef MADV_NOHUGEPAGE
    if (p != MAP_FAILED)
        madvise(p, n, MADV_NOHUGEPAGE);
#endif
    return p;
}

void charge(const Arena* a, size_t map, size_t used)
{
    if constexpr (board::kMem.ledger) {
        mem::set(a, mem::Class::Decode, map, mem::pages(used));
        mem::decode_peak(mem::pages(used), map);
    }
}

}

Arena::~Arena()
{
    if (base_)
        munmap(base_, map_);
    if constexpr (board::kMem.ledger)
        mem::drop(this);
}

bool Arena::init(size_t bytes)
{
    if (base_)
        munmap(base_, map_);
    map_ = (bytes + 4095) & ~(size_t)4095;
    void* p = map_pages(nullptr, map_);
    if (p == MAP_FAILED) {
        base_ = nullptr;
        cap_ = 0;
        charge(this, map_, 0);
        return false;
    }
    base_ = (unsigned char*)p;
    cap_ = bytes;
    used_ = peak_ = 0;
    charge(this, map_, 0);
    return true;
}

void* Arena::alloc(size_t n)
{
    if (!base_ || n > cap_)
        return nullptr;
    size_t need = (n + kAlign + kAlign - 1) & ~(kAlign - 1);
    if (need > cap_ - used_)
        return nullptr;
    unsigned char* p = base_ + used_;
    memcpy(p, &n, sizeof n);
    if constexpr (board::kMem.ledger)
        if (mem::pages(used_ + need) != mem::pages(used_))
            charge(this, map_, used_ + need);
    used_ += need;
    if (used_ > peak_)
        peak_ = used_;
    return p + kAlign;
}

void* Arena::realloc(void* old, size_t n)
{
    if (!old)
        return alloc(n);
    size_t had;
    memcpy(&had, (unsigned char*)old - kAlign, sizeof had);
    if (n <= had)
        return old;
    void* p = alloc(n);
    if (p)
        memcpy(p, old, had);
    return p;
}

void Arena::reset()
{
    if (base_ && peak_ && map_pages(base_, map_) == MAP_FAILED) {
        munmap(base_, map_);
        base_ = nullptr;
        cap_ = 0;
    }
    used_ = peak_ = 0;
    charge(this, map_, 0);
}

void Arena::bind() { g_arena = this; }

void Arena::unbind() { g_arena = nullptr; }

Arena* Arena::bound() { return g_arena; }

}

extern "C" void* fd_arena_alloc(size_t n) { return fd::g_arena ? fd::g_arena->alloc(n) : nullptr; }

extern "C" size_t fd_arena_left(void) { return fd::g_arena ? fd::g_arena->left() : 0; }
