#include "rscratch.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/mman.h>
#ifdef __SANITIZE_ADDRESS__
#include <sanitizer/asan_interface.h>
#endif

#include "../board/board.h"

namespace fd {

namespace {

constexpr size_t kAlign = 16;
constexpr uint32_t kNone = UINT32_MAX;

struct Block {
    uint32_t prev, n, freed;
};

struct Stack {
    unsigned char* base = nullptr;
    size_t top = 0, high = 0;
    uint32_t last = kNone;
    int depth = 0;
    bool fail = false;
};

thread_local Stack t_stack;
std::atomic<uint32_t> g_peak{0}, g_tails{0};

#ifdef __SANITIZE_ADDRESS__
void hide(const void* p, size_t n) { ASAN_POISON_MEMORY_REGION(p, n); }
void show(const void* p, size_t n) { ASAN_UNPOISON_MEMORY_REGION(p, n); }
#else
void hide(const void*, size_t) {}
void show(const void*, size_t) {}
#endif

size_t page_up(size_t n) { return (n + 4095) & ~(size_t)4095; }

Block head_at(const Stack& s, uint32_t at)
{
    Block b;
    show(s.base + at, sizeof b);
    memcpy(&b, s.base + at, sizeof b);
    hide(s.base + at, sizeof b);
    return b;
}

void put_head(Stack& s, uint32_t at, const Block& b)
{
    show(s.base + at, sizeof b);
    memcpy(s.base + at, &b, sizeof b);
    hide(s.base + at, sizeof b);
}

void note(size_t want)
{
    uint32_t w = (uint32_t)std::min<size_t>(want, UINT32_MAX), p = g_peak.load(std::memory_order_relaxed);
    while (w > p && !g_peak.compare_exchange_weak(p, w, std::memory_order_relaxed)) {
    }
}

}

void* raster_alloc(size_t n)
{
    Stack& s = t_stack;
    if (!s.base)
        return malloc(n);
    size_t want = n > SIZE_MAX - s.top - 2 * kAlign ? SIZE_MAX : s.top + raster_block(n);
    note(want);
    if (want > board::kRasterRange) {
        s.fail = true;
        fprintf(stderr, "funeos: raster scratch %zu B over %zu B\n", want, board::kRasterRange);
        return nullptr;
    }
    uint32_t at = (uint32_t)s.top;
    put_head(s, at, {s.last, (uint32_t)n, 0});
    show(s.base + at + kAlign, n);
    s.last = at;
    s.top = want;
    s.high = std::max(s.high, want);
    return s.base + at + kAlign;
}

void raster_free(void* p)
{
    Stack& s = t_stack;
    size_t at = (uintptr_t)p - (uintptr_t)s.base;
    if (!s.base || at >= board::kRasterRange) {
        free(p);
        return;
    }
    Block b = head_at(s, (uint32_t)(at - kAlign));
    b.freed = 1;
    put_head(s, (uint32_t)(at - kAlign), b);
    hide(p, b.n);
    while (s.last != kNone) {
        Block t = head_at(s, s.last);
        if (!t.freed)
            break;
        s.top = s.last;
        s.last = t.prev;
    }
}

bool raster_failed() { return t_stack.fail; }

RasterScratch::RasterScratch()
{
    void* p = mmap(nullptr, board::kRasterRange, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE,
                   -1, 0);
    if (p == MAP_FAILED) {
        fprintf(stderr, "funeos: raster scratch: %s\n", strerror(errno));
        return;
    }
    base_ = (unsigned char*)p;
    memset(base_, 0, board::kRasterTouch);
    hide(base_, board::kRasterRange);
}

RasterScratch::~RasterScratch()
{
    if (!base_)
        return;
    if (t_stack.base == base_)
        t_stack = Stack{};
    show(base_, board::kRasterRange);
    munmap(base_, board::kRasterRange);
}

void RasterScratch::bind()
{
    t_stack = Stack{};
    t_stack.base = base_;
}

RasterScope::RasterScope() : top_(t_stack.top), last_(t_stack.last)
{
    if (!t_stack.depth++)
        t_stack.fail = false;
}

RasterScope::~RasterScope()
{
    Stack& s = t_stack;
    bool outer = !--s.depth;
    if (!s.base)
        return;
    hide(s.base + top_, s.top - top_);
    s.top = top_;
    s.last = last_;
    if (!outer)
        return;
    size_t lo = std::max(board::kRasterTouch, page_up(top_)), hi = page_up(s.high);
    if (hi > lo) {
        madvise(s.base + lo, hi - lo, MADV_DONTNEED);
        g_tails.fetch_add(1, std::memory_order_relaxed);
    }
    s.high = top_;
}

RasterUse raster_take()
{
    return {g_peak.exchange(0, std::memory_order_relaxed), g_tails.exchange(0, std::memory_order_relaxed)};
}

}

extern "C" void* fd_raster_malloc(size_t n) { return fd::raster_alloc(n); }

extern "C" void fd_raster_free(void* p) { fd::raster_free(p); }
