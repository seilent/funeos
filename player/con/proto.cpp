#include "proto.h"

#include <cstring>

#include "mbedtls/sha256.h"

namespace fd::con {

void put_u16(std::string& s, uint16_t v)
{
    s += (char)(v & 0xff);
    s += (char)(v >> 8);
}

void put_u32(std::string& s, uint32_t v)
{
    for (int i = 0; i < 4; i++)
        s += (char)(v >> (8 * i));
}

void put_u64(std::string& s, uint64_t v)
{
    for (int i = 0; i < 8; i++)
        s += (char)(v >> (8 * i));
}

uint16_t get_u16(const void* p)
{
    const uint8_t* b = (const uint8_t*)p;
    return (uint16_t)(b[0] | b[1] << 8);
}

uint32_t get_u32(const void* p)
{
    const uint8_t* b = (const uint8_t*)p;
    return (uint32_t)b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24;
}

uint64_t get_u64(const void* p)
{
    const uint8_t* b = (const uint8_t*)p;
    return (uint64_t)get_u32(b) | (uint64_t)get_u32(b + 4) << 32;
}

void header(uint8_t* h, uint32_t len, uint8_t type, uint8_t flags, uint16_t job)
{
    for (int i = 0; i < 4; i++)
        h[i] = (uint8_t)(len >> (8 * i));
    h[4] = type;
    h[5] = flags;
    h[6] = (uint8_t)(job & 0xff);
    h[7] = (uint8_t)(job >> 8);
}

void parse_header(const uint8_t* h, uint32_t& len, Frame& f)
{
    len = get_u32(h);
    f.type = h[4];
    f.flags = h[5];
    f.job = get_u16(h + 6);
}

std::string encode(const Frame& f)
{
    uint8_t h[kHeader];
    header(h, (uint32_t)f.body.size(), f.type, f.flags, f.job);
    std::string s((const char*)h, kHeader);
    return s + f.body;
}

Hmac::Hmac(const uint8_t* key, size_t n)
{
    uint8_t k[64] = {};
    if (n > 64)
        sha256(key, n, k);
    else
        memcpy(k, key, n);
    auto* c = new mbedtls_sha256_context;
    mbedtls_sha256_init(c);
    mbedtls_sha256_starts(c, 0);
    uint8_t ipad[64];
    for (int i = 0; i < 64; i++) {
        ipad[i] = k[i] ^ 0x36;
        pad_[i] = k[i] ^ 0x5c;
    }
    mbedtls_sha256_update(c, ipad, 64);
    ctx_ = c;
    wipe(k, sizeof k);
    wipe(ipad, sizeof ipad);
}

Hmac::~Hmac()
{
    auto* c = (mbedtls_sha256_context*)ctx_;
    mbedtls_sha256_free(c);
    delete c;
    wipe(pad_, sizeof pad_);
}

void Hmac::add(const void* data, size_t n) { mbedtls_sha256_update((mbedtls_sha256_context*)ctx_, (const uint8_t*)data, n); }

void Hmac::end(uint8_t* out)
{
    auto* c = (mbedtls_sha256_context*)ctx_;
    uint8_t inner[32];
    mbedtls_sha256_finish(c, inner);
    mbedtls_sha256_starts(c, 0);
    mbedtls_sha256_update(c, pad_, 64);
    mbedtls_sha256_update(c, inner, 32);
    mbedtls_sha256_finish(c, out);
}

void sha256(const void* data, size_t n, uint8_t* out) { mbedtls_sha256((const uint8_t*)data, n, out, 0); }

void hmac(const uint8_t* key, size_t kn, const void* data, size_t n, uint8_t* out)
{
    Hmac h(key, kn);
    h.add(data, n);
    h.end(out);
}

bool same(const uint8_t* a, const uint8_t* b, size_t n)
{
    uint8_t d = 0;
    for (size_t i = 0; i < n; i++)
        d |= a[i] ^ b[i];
    return d == 0;
}

void wipe(void* p, size_t n)
{
    volatile unsigned char* v = (volatile unsigned char*)p;
    while (n--)
        *v++ = 0;
}

void proof(const uint8_t* key, const char* label, const uint8_t* nd, const uint8_t* nc, uint8_t* out)
{
    Hmac h(key, kKey);
    h.add(label, strlen(label));
    h.add(nd, kNonce);
    h.add(nc, kNonce);
    h.end(out);
}

void tag(const uint8_t* ks, char dir, uint64_t ctr, const uint8_t* hd, const void* body, size_t n, uint8_t* out)
{
    std::string pre(1, dir);
    put_u64(pre, ctr);
    Hmac h(ks, kKey);
    h.add(pre.data(), pre.size());
    h.add(hd, kHeader);
    h.add(body, n);
    uint8_t full[32];
    h.end(full);
    memcpy(out, full, kTag);
}

std::string seal(const uint8_t* ks, char dir, uint64_t ctr, const Frame& f)
{
    std::string s = encode(f);
    uint8_t t[kTag];
    tag(ks, dir, ctr, (const uint8_t*)s.data(), f.body.data(), f.body.size(), t);
    s.append((const char*)t, kTag);
    return s;
}

std::string hex(const void* p, size_t n)
{
    static const char* x = "0123456789abcdef";
    const uint8_t* b = (const uint8_t*)p;
    std::string s;
    for (size_t i = 0; i < n; i++) {
        s += x[b[i] >> 4];
        s += x[b[i] & 15];
    }
    return s;
}

bool unhex(const std::string& s, std::string& out)
{
    auto v = [](char c) {
        if (c >= '0' && c <= '9')
            return c - '0';
        if (c >= 'a' && c <= 'f')
            return c - 'a' + 10;
        if (c >= 'A' && c <= 'F')
            return c - 'A' + 10;
        return -1;
    };
    if (s.size() % 2)
        return false;
    out.clear();
    for (size_t i = 0; i < s.size(); i += 2) {
        int a = v(s[i]), b = v(s[i + 1]);
        if (a < 0 || b < 0)
            return false;
        out += (char)(a << 4 | b);
    }
    return true;
}

}
