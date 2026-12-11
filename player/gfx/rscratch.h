#pragma once
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

void* fd_raster_malloc(size_t n);
void fd_raster_free(void* p);

#ifdef __cplusplus
}

#include <cstdint>
#ifdef __SANITIZE_ADDRESS__
#include <sanitizer/asan_interface.h>
#endif

namespace fd {

#ifdef __SANITIZE_ADDRESS__
inline void asan_hide(const void* p, size_t n) { ASAN_POISON_MEMORY_REGION(p, n); }
inline void asan_show(const void* p, size_t n) { ASAN_UNPOISON_MEMORY_REGION(p, n); }
#else
inline void asan_hide(const void*, size_t) {}
inline void asan_show(const void*, size_t) {}
#endif

constexpr size_t raster_block(size_t n) { return (n + 31) & ~(size_t)15; }

void* raster_alloc(size_t n);
void raster_free(void* p);
bool raster_failed();
uint32_t raster_own_tails();

class RasterScratch {
public:
    RasterScratch();
    ~RasterScratch();
    RasterScratch(const RasterScratch&) = delete;
    RasterScratch& operator=(const RasterScratch&) = delete;
    bool ok() const { return base_ != nullptr; }
    void bind();

private:
    unsigned char* base_ = nullptr;
};

class RasterScope {
public:
    RasterScope();
    ~RasterScope();
    RasterScope(const RasterScope&) = delete;
    RasterScope& operator=(const RasterScope&) = delete;

private:
    size_t top_;
    uint32_t last_;
};

struct RasterUse {
    uint32_t peak, tails;
};

RasterUse raster_take();

}
#endif
