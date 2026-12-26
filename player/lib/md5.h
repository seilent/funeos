#pragma once
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string>

namespace fd {

struct Md5 {
    uint32_t h[4] = {0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476};
    uint64_t len = 0;
    uint8_t buf[64];

    static uint32_t rol(uint32_t x, int c) { return (x << c) | (x >> (32 - c)); }

    static constexpr uint32_t kSine[64] = {
        0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee, 0xf57c0faf, 0x4787c62a, 0xa8304613, 0xfd469501,
        0x698098d8, 0x8b44f7af, 0xffff5bb1, 0x895cd7be, 0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821,
        0xf61e2562, 0xc040b340, 0x265e5a51, 0xe9b6c7aa, 0xd62f105d, 0x02441453, 0xd8a1e681, 0xe7d3fbc8,
        0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed, 0xa9e3e905, 0xfcefa3f8, 0x676f02d9, 0x8d2a4c8a,
        0xfffa3942, 0x8771f681, 0x6d9d6122, 0xfde5380c, 0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70,
        0x289b7ec6, 0xeaa127fa, 0xd4ef3085, 0x04881d05, 0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665,
        0xf4292244, 0x432aff97, 0xab9423a7, 0xfc93a039, 0x655b59c3, 0x8f0ccc92, 0xffeff47d, 0x85845dd1,
        0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1, 0xf7537e82, 0xbd3af235, 0x2ad7d2bb, 0xeb86d391};

    void block(const uint8_t* p)
    {
        uint32_t word[16];
        for (uint32_t& w : word) {
            w = (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
            p += 4;
        }
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3];
        const uint32_t* sine = kSine;
        auto round = [&](unsigned at, unsigned stride, int s1, int s2, int s3, int s4,
                         auto mix) __attribute__((always_inline)) {
            auto step = [&](uint32_t& to, uint32_t x, uint32_t y, uint32_t z,
                            int turn) __attribute__((always_inline)) {
                to = x + rol(to + mix(x, y, z) + word[at % 16] + *sine++, turn);
                at += stride;
            };
            for (int four = 0; four < 4; four++) {
                step(a, b, c, d, s1);
                step(d, a, b, c, s2);
                step(c, d, a, b, s3);
                step(b, c, d, a, s4);
            }
        };
        round(0, 1, 7, 12, 17, 22, [](uint32_t x, uint32_t y, uint32_t z) { return (x & y) | (~x & z); });
        round(1, 5, 5, 9, 14, 20, [](uint32_t x, uint32_t y, uint32_t z) { return (x & z) | (y & ~z); });
        round(5, 3, 4, 11, 16, 23, [](uint32_t x, uint32_t y, uint32_t z) { return x ^ y ^ z; });
        round(0, 7, 6, 10, 15, 21, [](uint32_t x, uint32_t y, uint32_t z) { return y ^ (x | ~z); });
        h[0] += a;
        h[1] += b;
        h[2] += c;
        h[3] += d;
    }

    __attribute__((noinline)) void update(const void* data, size_t size)
    {
        const uint8_t* p = (const uint8_t*)data;
        size_t have = (size_t)(len % 64);
        len += size;
        if (have) {
            size_t take = std::min(size, 64 - have);
            memcpy(buf + have, p, take);
            if (have + take < 64)
                return;
            block(buf);
            p += take;
            size -= take;
        }
        for (; size >= 64; p += 64, size -= 64)
            block(p);
        if (size)
            memcpy(buf, p, size);
    }

    void digest(uint8_t out[16])
    {
        uint64_t bits = len * 8;
        uint8_t pad[72] = {0x80};
        size_t fill = 64 - (size_t)((len + 8) % 64);
        for (int i = 0; i < 8; i++)
            pad[fill + i] = (uint8_t)(bits >> (8 * i));
        update(pad, fill + 8);
        for (int i = 0; i < 16; i++)
            out[i] = (uint8_t)(h[i / 4] >> (8 * (i % 4)));
    }

    std::string hex()
    {
        uint8_t d[16];
        digest(d);
        static const char* x = "0123456789abcdef";
        std::string out;
        for (uint8_t b : d) {
            out += x[b >> 4];
            out += x[b & 15];
        }
        return out;
    }
};

}
