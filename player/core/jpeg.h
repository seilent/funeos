#pragma once
#include <cstddef>
#include <cstdint>

namespace fd {

bool jpeg_info(const uint8_t* b, size_t n, int& w, int& h, bool& progressive);

}
