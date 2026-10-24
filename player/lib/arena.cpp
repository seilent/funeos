#include "arena.h"

#include <cstring>
#include <sys/mman.h>

namespace fd {

namespace {

thread_local Arena* g_arena = nullptr;
constexpr size_t kAlign = 16;

}

Arena::~Arena()
{
    if (base_)
        munmap(base_, map_);
}

bool Arena::init(size_t bytes)
{
    if (base_)
        munmap(base_, map_);
    map_ = (bytes + 4095) & ~(size_t)4095;
    void* p = mmap(nullptr, map_, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED) {
        base_ = nullptr;
        cap_ = 0;
        return false;
    }
#ifdef MADV_NOHUGEPAGE
    madvise(p, map_, MADV_NOHUGEPAGE);
#endif
    base_ = (unsigned char*)p;
    cap_ = bytes;
    used_ = peak_ = 0;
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
    if (base_ && peak_)
        madvise(base_, map_, MADV_DONTNEED);
    used_ = peak_ = 0;
}

void Arena::bind() { g_arena = this; }

void Arena::unbind() { g_arena = nullptr; }

Arena* Arena::bound() { return g_arena; }

}

extern "C" void* fd_arena_alloc(size_t n) { return fd::g_arena ? fd::g_arena->alloc(n) : nullptr; }

extern "C" size_t fd_arena_left(void) { return fd::g_arena ? fd::g_arena->left() : 0; }
