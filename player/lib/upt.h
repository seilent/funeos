#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "../sig/sig.h"

namespace fd {

constexpr size_t kUptHead = 4096, kUptName = 16, kUptEntrySize = 64, kUptRelease = 64;
constexpr size_t kUptMagic = 8, kUptEntriesAt = 24, kUptCrcAt = kUptHead - 4, kUptChangeAt = kUptMagic + 4;
constexpr size_t kUptPackRow = 8 + 32;
constexpr char kUptPack[] = "FNPACK01";
constexpr uint64_t kUptPiece = 1ull << 20;
constexpr uint32_t kUptVersion = 2, kUptPacked = 3, kMinSeqRecFirst = 0, kMinSeqA30 = 0, kMinSeqA40 = 0,
                   kMinSeqA50 = 0, kMinSeqDX160 = 0, kMinSeqM500 = 0;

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
    const char* packed = nullptr;
    uint64_t unit = kUptHead;
};

inline constexpr const char* kA105Names[] = {"system", "dtbo", "dtbo-004", "vbmeta", "boot"};
inline constexpr uint64_t kA105Caps[] = {3145728000ull, 4194304, 4194304, 1048576, 50331648};
inline constexpr UptBoard kA105Board = {"a105", "A105", "a105.upt", "a105.upt.sig", "FNA105U1", "FNA105C1",
                            std::size(kA105Names), kA105Names, kA105Caps, 256ull << 20, kMinSeqRecFirst};
inline constexpr const char* kA30Names[] = {"heads", "windows", "bootimg", "tee", "android"};
inline constexpr uint64_t kA30Caps[] = {65536, 4096, 0x1000000, 0x500000, 0x32000000};
inline constexpr UptBoard kA30Board = {"a30", "NW-A30", "a30.upg", "a30.upg.sig", "FNA030U1", nullptr,
                           std::size(kA30Names), kA30Names, kA30Caps, UINT64_MAX, kMinSeqA30, "android"};
inline constexpr const char* kA40Names[] = {"heads", "windows", "bootimg", "tee", "android"};
inline constexpr uint64_t kA40Caps[] = {65536, 4096, 0x1000000, 0x500000, 0x32000000};
inline constexpr UptBoard kA40Board = {"a40", "NW-A40", "a40.upg", "a40.upg.sig", "FNA040U1", nullptr,
                           std::size(kA40Names), kA40Names, kA40Caps, UINT64_MAX, kMinSeqA40, "android"};
inline constexpr const char* kA50Names[] = {"heads", "windows", "bootimg", "tee", "android"};
inline constexpr uint64_t kA50Caps[] = {65536, 4096, 0x1000000, 0x500000, 0x32000000};
inline constexpr UptBoard kA50Board = {"a50", "NW-A50", "a50.upg", "a50.upg.sig", "FNA050U1", nullptr,
                           std::size(kA50Names), kA50Names, kA50Caps, UINT64_MAX, kMinSeqA50, "android"};
inline constexpr const char* kA345Names[] = {"heads-a30",   "heads-a40",   "heads-a50", "windows",
                                             "bootimg-a30", "bootimg-a40", "bootimg-a50", "tee-a30",
                                             "tee-a40",     "tee-a50",     "android"};
inline constexpr uint64_t kA345Caps[] = {65536,     65536,    65536,    4096,     0x1000000, 0x1000000,
                                         0x1000000, 0x500000, 0x500000, 0x500000, 0x32000000};
inline constexpr UptBoard kA345Board = {"a345", "NW-A30, NW-A40 and NW-A50", "a30-a40-a50.upg", "a30-a40-a50.upg.sig",
                            "FNA345U1", nullptr, std::size(kA345Names), kA345Names, kA345Caps, UINT64_MAX, 0,
                            "android"};
inline constexpr const char* kDX160Names[] = {"heads", "boots", "system", "logo"};
inline constexpr uint64_t kDX160Caps[] = {65536, 134217728, 117440512, 16777216};
inline constexpr UptBoard kDX160Board = {"dx160", "iBasso DX160", "dx160.upt", "dx160.upt.sig", "FND160U1", "FND160C1",
                             std::size(kDX160Names), kDX160Names, kDX160Caps, 256ull << 20, kMinSeqDX160, "boots", 1};
inline constexpr const char* kM500Names[] = {"boot", "initboot", "rootfs"};
inline constexpr uint64_t kM500Caps[] = {100663296, 33554432, 805306368};
inline constexpr UptBoard kM500Board = {"m500", "HiBy M500", "m500.upt", "m500.upt.sig", "FNM500U1", "FNM500C1",
                            std::size(kM500Names), kM500Names, kM500Caps, 1ull << 30, kMinSeqM500};
inline constexpr uint64_t kM500UnpackFactor = 5;

constexpr size_t upt_changes_at(const UptBoard& b) { return kUptEntriesAt + b.entries * kUptEntrySize + kUptRelease; }

constexpr size_t upt_packed_from(const UptBoard& b)
{
    size_t i = 0;
    while (i < b.entries && !(b.packed && std::string_view(b.names[i]) == b.packed))
        i++;
    return i;
}

constexpr size_t upt_pack_size(const UptBoard& b)
{
    return kUptMagic + (b.entries - upt_packed_from(b)) * kUptPackRow + 4;
}

constexpr size_t upt_pack_at(const UptBoard& b)
{
    return b.changes ? kUptCrcAt - upt_pack_size(b) : upt_changes_at(b);
}

static_assert(upt_changes_at(kA105Board) + kUptChangeAt <= kUptCrcAt &&
              upt_changes_at(kA30Board) + kUptChangeAt <= kUptCrcAt &&
              upt_changes_at(kA40Board) + kUptChangeAt <= kUptCrcAt &&
              upt_changes_at(kA50Board) + kUptChangeAt <= kUptCrcAt &&
              upt_pack_at(kA345Board) + upt_pack_size(kA345Board) <= kUptCrcAt &&
              upt_changes_at(kDX160Board) + kUptChangeAt < upt_pack_at(kDX160Board) &&
              upt_changes_at(kM500Board) + kUptChangeAt <= kUptCrcAt);

struct UptEntry {
    std::string name;
    uint64_t off = 0, size = 0, full = 0, from = 0, rest = 0;
    uint8_t sha[32] = {}, full_sha[32] = {};
    uint32_t pieces = 0;
};

inline UptEntry upt_slice(const UptEntry& e, uint64_t from, uint64_t n)
{
    UptEntry s = e;
    s.from = e.from + from;
    s.full = n;
    s.rest = e.rest + (e.full - from - n);
    return s;
}

struct UptHeader {
    uint32_t version = 0;
    uint64_t seq = 0;
    std::string release, changes, inside;
    std::vector<UptEntry> e;
    std::vector<std::pair<uint64_t, uint64_t>> fill;
    uint8_t sha[32] = {};
    uint64_t inside_at = 0;
    bool marked = false, clean = true;
};

template <class Read> bool upt_inside(UptHeader& h, const uint8_t* raw, Read read)
{
    sig::sha256(raw, kUptHead, h.sha);
    h.marked = false;
    h.clean = true;
    h.inside.clear();
    for (const auto& [from, end] : h.fill) {
        uint8_t b[sig::kFwStatementMax + sig::kFwTrailerTail];
        size_t n = end - from < sizeof b ? (size_t)(end - from) : sizeof b;
        if (n < sig::kFwTrailerTail)
            continue;
        if (!read(b, n, end - n))
            return false;
        if (!sig::fw_marked(b, n, h.inside))
            continue;
        h.marked = true;
        h.inside_at = end - sig::kFwTrailerTail - h.inside.size();
        break;
    }
    return true;
}

inline void upt_fill(UptHeader& h, const uint8_t* p, size_t n, uint64_t at)
{
    for (const auto& [from, end] : h.fill) {
        uint64_t to = h.marked && h.inside_at >= from && h.inside_at < end ? h.inside_at : end;
        for (uint64_t i = from > at ? from : at; i < to && i < at + n; i++)
            h.clean = h.clean && p[i - at] == 0;
    }
}

inline std::string upt_inside_why(const UptHeader& h, const char* board, uint64_t size, sig::FwStatement& s)
{
    if (!h.clean)
        return "bytes between the parts";
    return sig::fw_problem((const uint8_t*)h.inside.data(), h.inside.size(), board, size, h.sha, s);
}

enum class UptFault { Ok, Magic, Version, Crc, Count, Release, Changes, Total, Name, Offset, Size, End };

inline UptFault upt_parse(const uint8_t* raw, uint64_t file_size, const UptBoard& b, uint32_t crc, UptHeader& out,
                          size_t& at)
{
    auto le32 = [](const uint8_t* p) {
        return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
    };
    auto le64 = [&](const uint8_t* p) { return (uint64_t)le32(p) | (uint64_t)le32(p + 4) << 32; };
    auto zero = [](const uint8_t* p, size_t n) {
        for (size_t i = 0; i < n; i++)
            if (p[i])
                return false;
        return true;
    };
    auto text = [&](const uint8_t* p, size_t n, std::string& s) {
        size_t len = 0;
        while (len < n && p[len])
            len++;
        if (!zero(p + len, n - len))
            return false;
        s.assign((const char*)p, len);
        for (char c : s)
            if (c < 0x21 || c > 0x7e)
                return false;
        return true;
    };
    out = UptHeader();
    at = 0;
    if (memcmp(raw, b.magic, kUptMagic) != 0)
        return UptFault::Magic;
    out.version = le32(raw + 8);
    const bool pack = b.packed && out.version == kUptPacked;
    if (out.version != kUptVersion && !pack)
        return UptFault::Version;
    if (le32(raw + kUptCrcAt) != crc)
        return UptFault::Crc;
    if (le32(raw + 12) != b.entries)
        return UptFault::Count;
    out.seq = le64(raw + 16);
    if (!text(raw + kUptEntriesAt + b.entries * kUptEntrySize, kUptRelease, out.release) || out.release.empty())
        return UptFault::Release;
    const uint8_t* c = raw + upt_changes_at(b);
    const uint8_t* k = raw + upt_pack_at(b);
    const size_t held = upt_pack_size(b), first = upt_packed_from(b);
    size_t room = kUptCrcAt - upt_changes_at(b) - (pack ? held : 0);
    if (pack && memcmp(k, kUptPack, kUptMagic) != 0)
        return UptFault::Changes;
    if (pack && !b.changes) {
        if (!zero(k + held, room))
            return UptFault::Changes;
    } else if (!zero(c, room)) {
        uint32_t n = le32(c + kUptMagic);
        if (!b.changes || memcmp(c, b.changes, kUptMagic) != 0 || n == 0 || n > room - kUptChangeAt ||
            !zero(c + kUptChangeAt + n, room - kUptChangeAt - n) ||
            !sig::changes_problem((const char*)c + kUptChangeAt, n, "").empty())
            return UptFault::Changes;
        out.changes.assign((const char*)c + kUptChangeAt, n);
    }
    if (file_size > b.total)
        return UptFault::Total;
    uint64_t end = kUptHead;
    out.e.resize(b.entries);
    for (; at < b.entries; at++) {
        const uint8_t* p = raw + kUptEntriesAt + at * kUptEntrySize;
        UptEntry& e = out.e[at];
        if (!text(p, kUptName, e.name) || e.name != b.names[at])
            return UptFault::Name;
        e.off = le64(p + 16);
        e.size = le64(p + 24);
        memcpy(e.sha, p + 32, sizeof e.sha);
        if (e.off != end)
            return UptFault::Offset;
        if (e.size == 0 || e.size > b.caps[at] || e.size > b.total)
            return UptFault::Size;
        e.full = e.size;
        memcpy(e.full_sha, e.sha, sizeof e.full_sha);
        if (pack && at >= first) {
            const uint8_t* row = k + kUptMagic + (at - first) * kUptPackRow;
            e.full = le64(row);
            memcpy(e.full_sha, row + 8, sizeof e.full_sha);
            if (e.full == 0 || e.full > b.caps[at] || e.full % b.unit || le32(k + held - 4) != kUptPiece)
                return UptFault::Size;
            e.pieces = (uint32_t)((e.full + kUptPiece - 1) / kUptPiece);
            if ((uint64_t)e.pieces * 4 >= e.size)
                return UptFault::Size;
        }
        end = (e.off + e.size + kUptHead - 1) / kUptHead * kUptHead;
        out.fill.push_back({e.off + e.size, end});
    }
    return end == file_size ? UptFault::Ok : UptFault::End;
}

constexpr size_t upt_own(const UptBoard& joint, const UptBoard& own, size_t i)
{
    std::string_view name = own.names[i], board = own.board;
    for (size_t k = 0; k < joint.entries; k++) {
        std::string_view n = joint.names[k];
        if (n == name || (n.size() == name.size() + 1 + board.size() && n.substr(0, name.size()) == name &&
                          n[name.size()] == '-' && n.substr(name.size() + 1) == board))
            return k;
    }
    return joint.entries;
}

constexpr bool upt_holds(const UptBoard& joint, const UptBoard& own)
{
    for (size_t i = 0; i < own.entries; i++)
        if (upt_own(joint, own, i) == joint.entries)
            return false;
    return true;
}

static_assert(upt_holds(kA345Board, kA30Board) && upt_holds(kA345Board, kA40Board) && upt_holds(kA345Board, kA50Board),
              "the joint file holds every entry of the a30, a40 and a50");

inline void upt_take(const UptBoard& joint, const UptBoard& own, UptHeader& h)
{
    std::vector<UptEntry> e(own.entries);
    for (size_t i = 0; i < own.entries; i++) {
        e[i] = h.e[upt_own(joint, own, i)];
        e[i].name = own.names[i];
    }
    h.e = std::move(e);
}

}
