#pragma once
#include <cstddef>
#include <cstdint>

#include "mbedtls/sha1.h"
#include "rkboot.h"

namespace fd {

inline bool rk_sha1(const RkSpan* spans, size_t n, uint8_t* id)
{
    mbedtls_sha1_context c;
    mbedtls_sha1_init(&c);
    bool ok = mbedtls_sha1_starts(&c) == 0;
    for (size_t i = 0; ok && i < n; i++)
        ok = mbedtls_sha1_update(&c, spans[i].data, spans[i].size) == 0;
    ok = ok && mbedtls_sha1_finish(&c, id) == 0;
    mbedtls_sha1_free(&c);
    return ok;
}

}
