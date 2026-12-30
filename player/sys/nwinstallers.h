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
    {"a30", "v0.6.2", 5179392, "4cca981c22b0e0c629d8d71073d82ca156ef7e534023cbf83e2ae65650944405"},
    {"a40", "v0.6.2", 5146624, "cd432f0cc95b813242f57c9675394e8e5f28dba482afe063913cbe1ac4997ae5"},
    {"a50", "v0.6.2", 5177344, "4b5db3322caa6c54a27107b89d062e5dda538fac9b679b5d021de77688568393"},
};

}
