#pragma once
#include <cstdint>

#include "pixel.h"

namespace fd {

template <class Fn> inline void pair_span(uint16_t* d, int from, int to, Fn f)
{
    int x = from;
    if (x < to && (uintptr_t)(d + x) & 2) {
        d[x] = f(x);
        x++;
    }
    for (; x + 1 < to; x += 2) {
        uint32_t lo = f(x);
        uint32_t hi = f(x + 1);
        *(PixPair*)(d + x) = lo | hi << 16;
    }
    if (x < to)
        d[x] = f(x);
}

}
