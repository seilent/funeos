#include "inflate.h"

#include <algorithm>
#include <cstring>
#include <vector>
#include <zlib.h>

namespace fd {

bool inflate_exact(const uint8_t* in, size_t n, uint8_t* out, size_t m)
{
    uint8_t none = 0;
    z_stream z{};
    if (inflateInit(&z) != Z_OK)
        return false;
    z.next_in = const_cast<Bytef*>(in);
    z.avail_in = (uInt)n;
    z.next_out = m ? out : &none;
    z.avail_out = m ? (uInt)m : 1;
    bool ok = inflate(&z, Z_FINISH) == Z_STREAM_END && z.total_out == m && z.avail_in == 0;
    inflateEnd(&z);
    return ok;
}

bool gunzip_has(const uint8_t* in, size_t n, const char* word)
{
    constexpr uint64_t kMost = 64u << 20;
    const size_t len = strlen(word);
    std::vector<uint8_t> b(65536 + len);
    z_stream z{};
    if (inflateInit2(&z, 16 + MAX_WBITS) != Z_OK)
        return false;
    z.next_in = const_cast<Bytef*>(in);
    z.avail_in = (uInt)n;
    bool hit = false;
    int r = Z_OK;
    for (size_t kept = 0; r == Z_OK && z.total_out < kMost;) {
        z.next_out = b.data() + kept;
        z.avail_out = (uInt)(b.size() - kept);
        r = inflate(&z, Z_NO_FLUSH);
        size_t have = b.size() - z.avail_out;
        const uint8_t* end = b.data() + have;
        hit = hit || std::search((const uint8_t*)b.data(), end, word, word + len) != end;
        kept = std::min(have, len - 1);
        memmove(b.data(), b.data() + have - kept, kept);
    }
    inflateEnd(&z);
    return hit && r == Z_STREAM_END;
}

}
