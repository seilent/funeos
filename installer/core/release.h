#pragma once
#include <cstddef>
#include <cstdint>
#include <string>

#include "../../player/sig/sig.h"

namespace fd::inst {

constexpr size_t kUptHead = 4096, kUptEntries = 5, kUptName = 16, kUptEntrySize = 64, kUptRelease = 64;
constexpr uint32_t kUptVersion = 2, kMinSeq = 0;
constexpr uint64_t kUptTotalMax = 256ull << 20;
constexpr const char* kUptNames[kUptEntries] = {"system", "dtbo", "dtbo-004", "vbmeta", "boot"};
constexpr uint64_t kUptCaps[kUptEntries] = {3145728000ull, 4194304, 4194304, 1048576, 50331648};
constexpr const char* kUptFile = "a105.upt";
constexpr const char* kUptSigFile = "a105.upt.sig";
constexpr const char* kBoard = "a105";

struct UptEntry {
    std::string name;
    uint64_t off = 0, size = 0;
    uint8_t sha[32] = {};
};

struct UptHeader {
    uint32_t version = 0;
    uint64_t seq = 0;
    std::string release;
    UptEntry e[kUptEntries];
};

struct ReleasePolicy {
    bool release_build = false;
    uint32_t min_seq = kMinSeq;
};

struct Release {
    std::string dir, upt, sig, sha_hex, version;
    uint64_t size = 0;
    uint32_t seq = 0;
    bool test_signed = false;
    uint8_t sha[32] = {};
    UptHeader head;
    const UptEntry* entry(const std::string& name) const;
    const UptEntry* dtbo_for(const std::string& model) const;
};

uint32_t upt_crc32(const uint8_t* p, size_t n);
std::string upt_parse(const uint8_t* raw, uint64_t file_size, UptHeader& out);
bool release_build();
ReleasePolicy release_policy();
std::string release_check(const std::string& dir, const ReleasePolicy& p, Release& out);
std::string release_seq_check(const Release& r, uint32_t unit_seq);
std::string hex(const uint8_t* p, size_t n);

}
