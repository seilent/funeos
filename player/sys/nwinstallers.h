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
    {"a30", "v0.6.2.1", 5179392, "9628254c7174d97570f81e75618397803a8d386631dd0f75de94bd46c6901bda"},
    {"a40", "v0.6.2.1", 5146624, "450431b495ab7d203e76346c3e0d3200a89b22359b1ae721e8fb03d440e8b003"},
    {"a50", "v0.6.2.1", 5177344, "15d6e933dcb8860b852b4f5ffa299d79cddb0513f07cc8daf169e64c12c1263c"},
    {"a30", "v0.6.2.2", 5181440, "7ccea285cff3e8a68696f148bee319a6932238e28bb88be53f9a724f6eeaddd5"},
    {"a40", "v0.6.2.2", 5148672, "9bde070af5c7dde5b921a8e677794d6a1453b649db85a296529d21b8be6e3dd9"},
    {"a50", "v0.6.2.2", 5179392, "0a042ecf9dd25a607e9b024452d8fd2e98742313c277798d25fd044383ae7ea3"},
    {"a30", "v0.6.2.3", 0, ""},
    {"a40", "v0.6.2.3", 0, ""},
    {"a50", "v0.6.2.3", 0, ""},
};

}
