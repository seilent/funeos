#pragma once
#include <cstdint>

namespace fa {

constexpr uint32_t kEngineSeed = 0x9e3779b9;
constexpr uint32_t kPipeSeed = 0x85ebca6b;

struct Tpdf {
    uint32_t s;

    int32_t next()
    {
        s ^= s << 13;
        s ^= s >> 17;
        s ^= s << 5;
        return int32_t(s & 0xffff) - int32_t(s >> 16);
    }
};

}
