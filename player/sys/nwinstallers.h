#pragma once
#include <cstdint>
#include <initializer_list>

namespace fd {

struct NwInstaller {
    const char* board;
    const char* version;
    uint32_t size;
    const char* sha;
};

inline constexpr std::initializer_list<NwInstaller> kNwInstallers = {
};

}
