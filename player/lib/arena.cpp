#include "arena.h"

#include <algorithm>
#include <cstring>
#include <sys/mman.h>
#ifdef __SANITIZE_ADDRESS__
#include <sanitizer/asan_interface.h>
#endif

#include "../core/memledger.h"

namespace fd {

namespace {

thread_local Arena* g_arena = nullptr;

#ifdef __SANITIZE_ADDRESS__
void hide(const void* p, size_t n) { ASAN_POISON_MEMORY_REGION(p, n); }
void show(const void* p, size_t n) { ASAN_UNPOISON_MEMORY_REGION(p, n); }
#else
void hide(const void*, size_t) {}
void show(const void*, size_t) {}
#endif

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
    if (base_) {
        show(base_, map_);
        munmap(base_, map_);
    }
    if constexpr (board::kMem.ledger)
        mem::drop(this);
}

bool Arena::init(size_t bytes)
{
    if (base_) {
        show(base_, map_);
        munmap(base_, map_);
    }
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
    used_ = peak_ = want_ = 0;
    limit_ = kNoLimit;
    hide(base_, map_);
    charge(this, map_, 0);
    return true;
}

void* Arena::alloc(size_t n)
{
    if (!base_ || n > cap_)
        return nullptr;
    size_t need = taken(n);
    if (need > left())
        return nullptr;
    unsigned char* p = base_ + used_;
    show(p, sizeof n);
    memcpy(p, &n, sizeof n);
    hide(p, sizeof n);
    show(p + kAlign, n);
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
    show((unsigned char*)old - kAlign, sizeof had);
    memcpy(&had, (unsigned char*)old - kAlign, sizeof had);
    hide((unsigned char*)old - kAlign, sizeof had);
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
        show(base_, map_);
        munmap(base_, map_);
        base_ = nullptr;
        cap_ = 0;
    }
    if (base_)
        hide(base_, map_);
    used_ = peak_ = want_ = 0;
    limit_ = kNoLimit;
    charge(this, map_, 0);
}

bool Arena::admit(size_t base, size_t more)
{
    if (want_ || !room_)
        return !pressed() || limit_ > used_;
    size_t full = std::max<size_t>(std::min(base + std::min(more, cap_), left()), 1), got = room_();
    want_ = full;
    if (got >= full)
        return true;
    bool some = got > base;
    limit_ = some ? used_ + got : used_;
    want_ = std::min(full, some ? got + kRoomStep : base + 1) + ((used_ + 4095) & ~(size_t)4095) + kRoomSlack;
    return some;
}

void Arena::rewind(size_t to)
{
    if (!base_ || to >= used_ || (to & (kAlign - 1)))
        return;
    size_t keep = (to + 4095) & ~(size_t)4095, top = (used_ + 4095) & ~(size_t)4095;
    show(base_ + to, keep - to);
    memset(base_ + to, 0, keep - to);
    hide(base_ + to, (keep > used_ ? keep : used_) - to);
    bool given = keep >= top || madvise(base_ + keep, top - keep, MADV_DONTNEED) == 0;
    used_ = to;
    charge(this, map_, given ? used_ : top);
}

bool Arena::shift(size_t from, size_t to)
{
    if (!base_ || to >= from || from > used_ || ((from | to) & (kAlign - 1)))
        return false;
    size_t n = used_ - from, end = to + n;
    show(base_ + to, used_ - to);
    memmove(base_ + to, base_ + from, n);
    for (size_t at = to; at < end;) {
        size_t had, step;
        memcpy(&had, base_ + at, sizeof had);
        step = taken(had);
        hide(base_ + at, kAlign);
        hide(base_ + at + kAlign + had, step - kAlign - had);
        at += step;
    }
    rewind(end);
    return true;
}

void Arena::bind() { g_arena = this; }

void Arena::unbind() { g_arena = nullptr; }

Arena* Arena::bound() { return g_arena; }

}

extern "C" void* fd_arena_alloc(size_t n) { return fd::g_arena ? fd::g_arena->alloc(n) : nullptr; }

extern "C" size_t fd_arena_left(void) { return fd::g_arena ? fd::g_arena->left() : 0; }

extern "C" int fd_arena_admit(size_t base, size_t more) { return !fd::g_arena || fd::g_arena->admit(base, more); }
