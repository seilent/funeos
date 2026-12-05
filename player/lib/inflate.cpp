#include "inflate.h"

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

}
