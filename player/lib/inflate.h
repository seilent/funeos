#pragma once
#include <cstddef>
#include <cstdint>

namespace fd {

bool inflate_exact(const uint8_t* in, size_t n, uint8_t* out, size_t m);
bool gunzip_has(const uint8_t* in, size_t n, const char* word);

}
