#pragma once
#include <algorithm>
#include <cstdint>
#include <string>
#include <string_view>

#include "../lib/util.h"
#include "font.h"
#include "fontcase.h"

namespace fd::fontkey {

using CaseRow = uint16_t[2];

inline uint32_t apply_case(uint32_t c, Case k)
{
    if (k == Case::Mixed || c > 0xFFFF)
        return c;
    if (c < 0x80) {
        if (k == Case::Lower && c >= 'A' && c <= 'Z')
            return c + 32;
        if (k == Case::Upper && c >= 'a' && c <= 'z')
            return c - 32;
        return c;
    }
    const uint16_t* page = k == Case::Upper ? kUpperCasePage : kLowerCasePage;
    const CaseRow* pairs = k == Case::Upper ? kUpperCase : kLowerCase;
    const CaseRow* b = pairs + page[c >> 8];
    const CaseRow* e = pairs + page[(c >> 8) + 1];
    const CaseRow* at = std::lower_bound(b, e, c, [](const uint16_t* p, uint32_t v) { return p[0] < v; });
    return at != e && (*at)[0] == c ? (*at)[1] : c;
}

inline std::string case_text(std::string_view s, Case k)
{
    std::string out;
    out.reserve(s.size());
    for (const char *p = s.data(), *e = p + s.size(); p < e;) {
        const char* at = p;
        uint32_t c = utf8_next(p, e), t = apply_case(c, k);
        if (t != c)
            utf8_put(out, t);
        else
            out.append(at, (size_t)(p - at));
    }
    return out;
}

inline int scale64(int fu, int px, int upem) { return (int)((int64_t)fu * px * 64 / upem); }

inline int round64(int v) { return ((v + 32) >> 6) * 64; }

inline int rpx64(int fu, int px, int upem)
{
    int64_t n = (int64_t)fu * px * 2 + upem, d = (int64_t)upem * 2;
    return (int)((n >= 0 ? n / d : -((-n + d - 1) / d)) * 64);
}

inline uint64_t key_of(int b, int fi, int px, int gid)
{
    return ((uint64_t)b << 56) | ((uint64_t)fi << 40) | ((uint64_t)px << 24) | (uint64_t)gid;
}

inline int key_bucket(uint64_t k) { return (int)(k >> 56); }

inline int inside(int v, int lo, int hi) { return std::max(lo, std::min(hi - 1, v)); }

}
