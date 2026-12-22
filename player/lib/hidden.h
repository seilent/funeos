#pragma once
#include <cstddef>
#include <cstdint>
#include "util.h"

namespace fd {

inline bool text_mark(uint32_t c)
{
    return text_hidden(c) || c == 0xad || c == 0x61c || c == 0x180e || c == 0x200e || c == 0x200f ||
           (c >= 0xfff9 && c <= 0xfffb) || (c >= 0xe0000 && c <= 0xe007f);
}

inline size_t text_flag_tags(const char* p, const char* end)
{
    const char* q = p;
    bool tag = false;
    while (q < end) {
        uint32_t c = utf8_next(q, end);
        if (c == 0xe007f)
            return tag ? (size_t)(q - p) : 0;
        if (c < 0xe0020 || c > 0xe007e)
            return 0;
        tag = true;
    }
    return 0;
}

}
