#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace fd {

enum class SyncGot { absent, ok, bad, newer };

struct SyncPack {
    std::string b;

    void u8(uint8_t v) { b.push_back((char)v); }
    void u64(uint64_t v)
    {
        for (int i = 0; i < 8; i++)
            b.push_back((char)(v >> (8 * i)));
    }
    void raw(const void* p, size_t n) { b.append((const char*)p, n); }
    void str(const std::string& s)
    {
        b.push_back((char)(s.size() & 0xff));
        b.push_back((char)(s.size() >> 8));
        b += s;
    }
};

struct SyncUnpack {
    const uint8_t* p;
    size_t n, at = 0;
    bool ok = true;

    explicit SyncUnpack(const std::vector<uint8_t>& v) : p(v.data()), n(v.size()) {}
    explicit SyncUnpack(const std::string& s) : p((const uint8_t*)s.data()), n(s.size()) {}
    bool raw(void* out, size_t len)
    {
        ok = ok && len <= n - at;
        if (ok) {
            memcpy(out, p + at, len);
            at += len;
        }
        return ok;
    }
    uint8_t u8()
    {
        uint8_t x = 0;
        raw(&x, 1);
        return x;
    }
    uint64_t u64()
    {
        uint8_t v[8] = {};
        raw(v, 8);
        uint64_t x = 0;
        for (int i = 8; i-- > 0;)
            x = x << 8 | v[i];
        return x;
    }
    std::string str(size_t cap)
    {
        uint8_t v[2] = {};
        raw(v, 2);
        size_t len = v[0] | (size_t)v[1] << 8;
        ok = ok && len <= cap && len <= n - at;
        std::string s;
        if (ok) {
            s.assign((const char*)p + at, len);
            at += len;
        }
        return s;
    }
    bool done() const { return ok && at == n; }
};

bool sync_file_write(const std::string& path, const char* magic, const std::string& body);
SyncGot sync_file_read(const std::string& path, const char* magic, size_t cap, std::vector<uint8_t>& body,
                       std::string& why);

}
