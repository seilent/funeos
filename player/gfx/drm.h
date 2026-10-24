#pragma once
#include <cstddef>
#include <cstdint>

#include "canvas.h"

namespace fd {

using DrmIoctl = int (*)(int fd, unsigned long req, void* arg);
using DrmMap = void* (*)(int fd, size_t len, uint64_t offset);

constexpr const char* kDrmCard = "/dev/dri/card0";
constexpr int64_t kFlipBoundNs = 100000000;

void portrait_rows(const Surface& s, Rect portrait, uint32_t* dst, int line);

}
