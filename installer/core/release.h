#pragma once
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "../../player/lib/rkboot.h"
#include "../../player/lib/upt.h"
#include "../../player/sig/sig.h"

namespace fd::inst {

using fd::DX160Head;
using fd::dx160_head_of;

constexpr uint32_t kMinSeq = 0;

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

struct DX160Release : Release {
    std::vector<DX160Head> heads;
    const DX160Head* row(const std::string& kind, const std::string& fw) const;
};

struct M500Release : Release {};

struct A105Set {
    A105Release latest;
    bool has_latest = false, cancelled = false, offered = false;
    std::vector<A105Release> kept;
    std::vector<std::pair<std::string, std::string>> refused, failed;
    std::vector<std::string> lines;
    std::string none, folder, news;
    bool any() const { return has_latest || !kept.empty(); }
    const A105Release* find(const std::string& sha) const;
};

bool release_build();
std::string trust_class();
ReleasePolicy release_policy();
std::string release_check(const std::string& dir, const ReleasePolicy& p, A105Release& out);
std::string release_check(const std::string& dir, const ReleasePolicy& p, const UptBoard& b, A30Release& out);
std::string release_check(const std::string& dir, const ReleasePolicy& p, DX160Release& out);
std::string release_check(const std::string& dir, const ReleasePolicy& p, M500Release& out);
std::string release_head(const std::string& dir, const UptBoard& b, A30Release& out);
std::string release_head(const std::string& dir, DX160Release& out);
std::string release_head(const std::string& dir, M500Release& out);
std::string release_seq_check(const Release& r, uint32_t unit_seq);
std::string hex(const uint8_t* p, size_t n);
bool entry_data(const std::string& path, const UptEntry& e, uint64_t at, uint64_t n, std::vector<uint8_t>& out);
std::string entry_read(const Release& r, const UptEntry& e, std::vector<uint8_t>& out);
std::string dx160_boot(const DX160Release& r, const DX160Head& b, std::vector<uint8_t>& out);
std::string dx160_kernel_fw(const DX160Release& r, const uint8_t* boot, size_t n);
bool dx160_writer(const std::vector<uint8_t>& boot, const std::string& ramdisk, const std::string& rows,
                  std::vector<uint8_t>& out, std::string& why);
const std::vector<DX160Head>& dx160_stock();
const char* dx160_data_uuid();
int fw_cmp(const std::string& a, const std::string& b);

}
