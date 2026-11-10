#pragma once
#include <cstdint>
#include <string>

namespace fd {

inline std::string mb_tenths_word(uint64_t bytes)
{
    uint64_t tenths = (bytes + 50000) / 100000;
    return std::to_string(tenths / 10) + "." + std::to_string(tenths % 10);
}

inline std::string size_mb_word(uint64_t bytes) { return mb_tenths_word(bytes) + " mb"; }

}
