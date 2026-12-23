#pragma once
#include <cstdint>
#include <cstring>
#include <vector>

#include "../lib/util.h"

namespace fd {

inline std::vector<uint8_t> frame(const char* magic, uint32_t n, const std::vector<uint8_t>& body)
{
    std::vector<uint8_t> out(magic, magic + 8);
    out.resize(12);
    memcpy(out.data() + 8, &n, 4);
    out.insert(out.end(), body.begin(), body.end());
    uint32_t crc = crc32(out.data(), out.size());
    out.resize(out.size() + 4);
    memcpy(out.data() + out.size() - 4, &crc, 4);
    return out;
}

inline bool unframe(const std::vector<uint8_t>& in, const char* magic, size_t rec, uint32_t& n, const uint8_t*& body)
{
    if (in.size() < 16 || memcmp(in.data(), magic, 8) != 0)
        return false;
    memcpy(&n, in.data() + 8, 4);
    if (n > (in.size() - 16) / rec || in.size() != 16 + (size_t)n * rec)
        return false;
    uint32_t crc;
    memcpy(&crc, in.data() + in.size() - 4, 4);
    if (crc != crc32(in.data(), in.size() - 4))
        return false;
    body = in.data() + 12;
    return true;
}

}
