#pragma once
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "../../player/sig/sig.h"

namespace fd::inst {

constexpr size_t kUptHead = 4096, kUptName = 16, kUptEntrySize = 64, kUptRelease = 64;
constexpr uint32_t kUptVersion = 2, kMinSeq = 0, kMinSeqRecFirst = 0, kMinSeqA30 = 0, kMinSeqA40 = 0, kMinSeqA50 = 0,
                   kMinSeqDX160 = 0;

struct UptBoard {
    const char* board;
    const char* label;
    const char* file;
    const char* sig;
    const char* magic;
    const char* changes;
    size_t entries;
    const char* const* names;
    const uint64_t* caps;
    uint64_t total;
    uint32_t min_seq;
};

inline constexpr const char* kA105Names[] = {"system", "dtbo", "dtbo-004", "vbmeta", "boot"};
inline constexpr uint64_t kA105Caps[] = {3145728000ull, 4194304, 4194304, 1048576, 50331648};
inline constexpr UptBoard kA105Board = {"a105", "A105", "a105.upt", "a105.upt.sig", "FNA105U1", "FNA105C1",
                            std::size(kA105Names), kA105Names, kA105Caps, 256ull << 20, kMinSeqRecFirst};
inline constexpr const char* kA30Names[] = {"heads", "windows", "bootimg", "tee", "android"};
inline constexpr uint64_t kA30Caps[] = {65536, 4096, 0x1000000, 0x500000, 0x32000000};
inline constexpr UptBoard kA30Board = {"a30", "NW-A30", "a30.upg", "a30.upg.sig", "FNA030U1", nullptr,
                           std::size(kA30Names), kA30Names, kA30Caps, UINT64_MAX, kMinSeqA30};
inline constexpr const char* kA40Names[] = {"heads", "windows", "bootimg", "tee", "android"};
inline constexpr uint64_t kA40Caps[] = {65536, 4096, 0x1000000, 0x500000, 0x32000000};
inline constexpr UptBoard kA40Board = {"a40", "NW-A40", "a40.upg", "a40.upg.sig", "FNA040U1", nullptr,
                           std::size(kA40Names), kA40Names, kA40Caps, UINT64_MAX, kMinSeqA40};
inline constexpr const char* kA50Names[] = {"heads", "windows", "bootimg", "tee", "android"};
inline constexpr uint64_t kA50Caps[] = {65536, 4096, 0x1000000, 0x500000, 0x32000000};
inline constexpr UptBoard kA50Board = {"a50", "NW-A50", "a50.upg", "a50.upg.sig", "FNA050U1", nullptr,
                           std::size(kA50Names), kA50Names, kA50Caps, UINT64_MAX, kMinSeqA50};
inline constexpr const UptBoard* kSonyBoards[] = {&kA30Board, &kA40Board, &kA50Board};
inline constexpr size_t kSonyCount = std::size(kSonyBoards);
static_assert(kSonyCount == 3);

inline constexpr std::string_view kBuildBoards[] = {
#define FD_BUILD_BOARD(b) b,
#include "boards.inc"
#undef FD_BUILD_BOARD
};

constexpr bool build_has(std::string_view board)
{
    for (std::string_view b : kBuildBoards)
        if (b == board)
            return true;
    return false;
}

constexpr bool kA40Ships = build_has("a40");

inline bool sony_ships(const UptBoard& b) { return &b != &kA40Board || kA40Ships; }

inline size_t sony_index(const UptBoard& b)
{
    for (size_t i = 0; i < kSonyCount; i++)
        if (kSonyBoards[i] == &b)
            return i;
    return kSonyCount;
}

inline const UptBoard* sony_board(const std::string& series)
{
    for (const UptBoard* b : kSonyBoards)
        if (sony_ships(*b) && series == b->board)
            return b;
    return nullptr;
}

inline std::string sony_file_words(const std::string& series)
{
    if (const UptBoard* b = sony_board(series))
        return b->file;
    std::string all;
    for (const UptBoard* b : kSonyBoards) {
        if (!sony_ships(*b))
            continue;
        all += (all.empty() ? "" : " or ") + std::string(b->file);
    }
    return all;
}

inline constexpr const char* kDX160Names[] = {"heads", "boots", "system", "logo"};
inline constexpr uint64_t kDX160Caps[] = {65536, 134217728, 117440512, 16777216};
inline constexpr UptBoard kDX160Board = {"dx160", "iBasso DX160", "dx160.upt", "dx160.upt.sig", "FND160U1", "FND160C1",
                             std::size(kDX160Names), kDX160Names, kDX160Caps, 256ull << 20, kMinSeqDX160};

struct UptEntry {
    std::string name;
    uint64_t off = 0, size = 0;
    uint8_t sha[32] = {};
};

struct UptHeader {
    uint32_t version = 0;
    uint64_t seq = 0;
    std::string release;
    std::vector<UptEntry> e;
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
};

struct A105Release : Release {
    const UptEntry* dtbo_for(const std::string& model) const;
};

struct A30Release : Release {
    const UptBoard* board = nullptr;
    bool whole = false;
};

struct DX160Head {
    std::string kind, fw, sha, system_sha;
    uint64_t seq = 0, off = 0, len = 0, system_len = 0;
};

struct DX160Release : Release {
    std::vector<DX160Head> heads;
    const DX160Head* row(const std::string& kind, const std::string& fw) const;
};

struct A105Set {
    A105Release latest;
    bool has_latest = false, cancelled = false, offered = false;
    std::vector<A105Release> kept;
    std::vector<std::pair<std::string, std::string>> refused, failed;
    std::vector<std::string> lines;
    std::string none, folder;
    bool any() const { return has_latest || !kept.empty(); }
    const A105Release* find(const std::string& sha) const;
};

std::string upt_parse(const uint8_t* raw, uint64_t file_size, const UptBoard& b, UptHeader& out);
bool release_build();
std::string trust_class();
ReleasePolicy release_policy();
std::string release_check(const std::string& dir, const ReleasePolicy& p, A105Release& out);
std::string release_check(const std::string& dir, const ReleasePolicy& p, const UptBoard& b, A30Release& out);
std::string release_check(const std::string& dir, const ReleasePolicy& p, DX160Release& out);
std::string release_head(const std::string& dir, const UptBoard& b, A30Release& out);
std::string release_head(const std::string& dir, DX160Release& out);
std::string release_seq_check(const Release& r, uint32_t unit_seq);
std::string hex(const uint8_t* p, size_t n);
std::string entry_read(const Release& r, const UptEntry& e, std::vector<uint8_t>& out);
std::string dx160_heads(const std::string& text, uint64_t boots, std::vector<DX160Head>& out);
std::string dx160_boot(const DX160Release& r, const DX160Head& b, std::vector<uint8_t>& out);
std::string boot_rule(const uint8_t* d, size_t n);
const DX160Head* dx160_head_of(const uint8_t* boot, size_t n, const std::vector<DX160Head>& rows);
const std::vector<DX160Head>& dx160_stock();
const char* dx160_data_uuid();
int fw_cmp(const std::string& a, const std::string& b);
bool fw_form(const std::string& v);

}
