#pragma once
#include <cstdint>
#include <string>

#include "canvas.h"
#include "drm.h"

namespace fd {

struct GpuBuf {
    uint32_t id = 0;
    uint32_t* px = nullptr;
    int w = 0, h = 0;
    uint32_t pitch = 0;
    uint64_t size = 0;
    int fd = -1;
    uint32_t handle = 0, fb = 0;
};

enum class GpuUse { Screen, Target, Layer, Word, Book, Group, Dump };

class DrmDumb {
public:
    static constexpr uint32_t kPitchAlign = 64;
    static constexpr int kWidthAlign = 16;
    static constexpr bool kTargetPx = true;
    static constexpr int kCpuCopies = 1;

    void attach(int fd, DrmIoctl io, DrmMap map, bool own)
    {
        fd_ = fd;
        io_ = io;
        map_ = map;
        own_ = own;
    }
    bool make(GpuBuf& b, int w, int h, GpuUse use);
    void free(GpuBuf& b);
    static constexpr void wrote(GpuBuf&, Rect) {}
    static constexpr void read(GpuBuf&) {}

private:
    int fd_ = -1;
    DrmIoctl io_ = nullptr;
    DrmMap map_ = nullptr;
    bool own_ = false;
};

class ShmFile {
public:
    static constexpr uint32_t kPitchAlign = 4;
    static constexpr int kWidthAlign = 1;
    static constexpr bool kTargetPx = false;
    static constexpr int kCpuCopies = 2;

    bool attach(const char* dir);
    bool make(GpuBuf& b, int w, int h, GpuUse use);
    void free(GpuBuf& b);
    static constexpr void wrote(GpuBuf&, Rect) {}
    static constexpr void read(GpuBuf&) {}

private:
    std::string dir_;
    uint32_t made_ = 0;
};

}
