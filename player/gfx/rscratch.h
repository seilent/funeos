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

namespace fd {

constexpr size_t raster_block(size_t n) { return (n + 31) & ~(size_t)15; }

void* raster_alloc(size_t n);
void raster_free(void* p);
bool raster_failed();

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
