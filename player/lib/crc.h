#pragma once
#include <cstddef>
#include <cstdint>

namespace fd {

struct CrcTable {
    uint32_t t[4][256];
};

constexpr CrcTable make_crc()
{
    CrcTable r{};
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t c = i;
        for (int k = 0; k < 8; k++)
            c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
        r.t[0][i] = c;
    }
    for (int k = 1; k < 4; k++)
        for (uint32_t i = 0; i < 256; i++)
            r.t[k][i] = r.t[0][r.t[k - 1][i] & 0xFF] ^ (r.t[k - 1][i] >> 8);
    return r;
}

inline constexpr CrcTable kCrc = make_crc();

constexpr uint32_t crc_core(const uint8_t* p, size_t n, uint32_t crc)
{
    crc = ~crc;
    for (; n >= 4; n -= 4, p += 4) {
        crc ^= uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
        crc = kCrc.t[3][crc & 0xFF] ^ kCrc.t[2][(crc >> 8) & 0xFF] ^ kCrc.t[1][(crc >> 16) & 0xFF] ^
              kCrc.t[0][crc >> 24];
    }
    for (; n; n--, p++)
        crc = kCrc.t[0][(crc ^ *p) & 0xFF] ^ (crc >> 8);
    return ~crc;
}

}
