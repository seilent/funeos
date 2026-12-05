#include "release.h"

#include <algorithm>
#include <cstring>
#include <vector>

#include "gpt.h"
#include "os.h"
#include "stock.h"

namespace fd::inst {

namespace {

constexpr size_t kMagicLen = 8, kEntriesAt = 24, kCrcAt = kUptHead - 4;
constexpr size_t kChunk = 1u << 20, kChangeAt = kMagicLen + 4, kChangeText = 40, kChangeRun = 3, kChangeVersions = 16;
constexpr size_t kA105ChangeMax = 3672, kDX160ChangeMax = 3800;

constexpr size_t slot_at(const UptBoard& b) { return kEntriesAt + b.entries * kUptEntrySize + kUptRelease; }

static_assert(slot_at(kA105Board) + kChangeAt <= kCrcAt && slot_at(kA30Board) + kChangeAt <= kCrcAt &&
              slot_at(kA50Board) + kChangeAt <= kCrcAt && slot_at(kDX160Board) + kChangeAt <= kCrcAt);
static_assert(kCrcAt - slot_at(kA105Board) - kChangeAt == kA105ChangeMax);
static_assert(kCrcAt - slot_at(kDX160Board) - kChangeAt == kDX160ChangeMax);

uint32_t le32(const uint8_t* p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

uint64_t le64(const uint8_t* p) { return (uint64_t)le32(p) | (uint64_t)le32(p + 4) << 32; }

bool padded(const uint8_t* p, size_t n, std::string& out)
{
    size_t len = 0;
    while (len < n && p[len])
        len++;
    for (size_t i = len; i < n; i++)
        if (p[i])
            return false;
    out.assign((const char*)p, len);
    for (char c : out)
        if (c < 0x21 || c > 0x7e)
            return false;
    return true;
}

bool zero(const uint8_t* p, size_t n)
{
    for (size_t i = 0; i < n; i++)
        if (p[i])
            return false;
    return true;
}

bool change_version_ok(const std::string& v)
{
    const char* ok = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._+-";
    return !v.empty() && v.size() <= sig::kVersionMax && v[0] != '.' && v[0] != '-' &&
           v.find("..") == std::string::npos && v.find_first_not_of(ok) == std::string::npos;
}

bool change_lines_ok(const std::string& t)
{
    std::vector<std::string> seen;
    size_t run = 0, at = 0;
    if (t.empty() || t.back() != '\n')
        return false;
    while (at < t.size()) {
        size_t nl = t.find('\n', at), sp = t.find(' ', at);
        if (sp >= nl)
            return false;
        std::string v = t.substr(at, sp - at), text = t.substr(sp + 1, nl - sp - 1);
        at = nl + 1;
        if (!change_version_ok(v) || text.empty() || text.size() > kChangeText || text.front() == ' ' ||
            text.back() == ' ')
            return false;
        for (char c : text)
            if ((unsigned char)c < 0x20 || (unsigned char)c > 0x7e)
                return false;
        if (!seen.empty() && seen.back() == v) {
            if (++run > kChangeRun)
                return false;
            continue;
        }
        if (seen.size() == kChangeVersions || std::find(seen.begin(), seen.end(), v) != seen.end())
            return false;
        seen.push_back(v);
        run = 1;
    }
    return true;
}

bool change_block_ok(const uint8_t* p, size_t n, const char* magic)
{
    if (zero(p, n))
        return true;
    if (!magic || n <= kChangeAt || memcmp(p, magic, kMagicLen) != 0)
        return false;
    uint32_t len = le32(p + kMagicLen);
    if (len == 0 || len > n - kChangeAt || !zero(p + kChangeAt + len, n - kChangeAt - len))
        return false;
    return change_lines_ok(std::string((const char*)p + kChangeAt, len));
}

}

std::string hex(const uint8_t* p, size_t n)
{
    static const char* x = "0123456789abcdef";
    std::string s;
    for (size_t i = 0; i < n; i++) {
        s += x[p[i] >> 4];
        s += x[p[i] & 15];
    }
    return s;
}

std::string upt_parse(const uint8_t* raw, uint64_t file_size, const UptBoard& b, UptHeader& out)
{
    out = UptHeader();
    if (memcmp(raw, b.magic, kMagicLen) != 0)
        return std::string("not an ") + b.label + " container";
    out.version = le32(raw + 8);
    if (out.version != kUptVersion)
        return "container version " + std::to_string(out.version) + ", want " + std::to_string(kUptVersion);
    if (le32(raw + kCrcAt) != crc32(raw, kCrcAt))
        return "bad header crc";
    if (le32(raw + 12) != b.entries)
        return "container has " + std::to_string(le32(raw + 12)) + " entries, want " + std::to_string(b.entries);
    out.seq = le64(raw + 16);
    size_t release_at = kEntriesAt + b.entries * kUptEntrySize;
    if (!padded(raw + release_at, kUptRelease, out.release) || out.release.empty())
        return "bad release name";
    if (!change_block_ok(raw + slot_at(b), kCrcAt - slot_at(b), b.changes))
        return "bad header padding";
    if (file_size > b.total)
        return "container of " + std::to_string(file_size) + " bytes";
    uint64_t end = kUptHead;
    out.e.resize(b.entries);
    for (size_t i = 0; i < b.entries; i++) {
        const uint8_t* p = raw + kEntriesAt + i * kUptEntrySize;
        UptEntry& e = out.e[i];
        if (!padded(p, kUptName, e.name) || e.name != b.names[i])
            return std::string("entry ") + std::to_string(i) + " is not " + b.names[i];
        e.off = le64(p + 16);
        e.size = le64(p + 24);
        memcpy(e.sha, p + 32, sizeof e.sha);
        if (e.off != end)
            return "entry " + e.name + " offset";
        if (e.size == 0 || e.size > b.caps[i] || e.size > b.total)
            return "entry " + e.name + " size";
        end = (e.off + e.size + kUptHead - 1) / kUptHead * kUptHead;
    }
    return end == file_size ? "" : "container size";
}

const UptEntry* Release::entry(const std::string& name) const
{
    for (const UptEntry& e : head.e)
        if (e.name == name)
            return &e;
    return nullptr;
}

const A105Release* A105Set::find(const std::string& sha) const
{
    if (has_latest && latest.sha_hex == sha)
        return &latest;
    for (const A105Release& r : kept)
        if (r.sha_hex == sha)
            return &r;
    return nullptr;
}

const UptEntry* A105Release::dtbo_for(const std::string& model) const
{
    if (!model_known(model))
        return nullptr;
    return entry(model == "icx1293_004" ? "dtbo-004" : "dtbo");
}

bool release_build()
{
#ifdef FD_SIG_FWTEST
    return false;
#else
    return true;
#endif
}

std::string trust_class()
{
    const std::string key = "\nfuneos-trust ", mark = sig::trust_mark();
    size_t at = mark.find(key) + key.size();
    return mark.substr(at, mark.find('\n', at) - at);
}

ReleasePolicy release_policy()
{
    ReleasePolicy p;
    p.release_build = release_build();
    return p;
}

namespace {

std::string board_check(const std::string& dir, const ReleasePolicy& p, const UptBoard& b, Release& out)
{
    out.dir = dir;
    out.upt = path_join(dir, b.file);
    out.sig = path_join(dir, b.sig);
    if (!file_size(out.upt, out.size))
        return std::string("no ") + b.file + " in " + dir;
    std::string st;
    if (!read_file(out.sig, st))
        return std::string("no ") + b.sig + " in " + dir;
    if (out.size < kUptHead)
        return std::string(b.file) + " is too small";
    FILE* f = open_file(out.upt, "rb");
    if (!f)
        return std::string("cannot read ") + b.file;
    std::vector<uint8_t> buf(kChunk);
    std::string why;
    sig::Sha256 whole;
    std::vector<sig::Sha256> part(b.entries);
    uint64_t at = 0;
    while (why.empty() && at < out.size) {
        size_t want = (size_t)std::min<uint64_t>(kChunk, out.size - at);
        if (fread(buf.data(), 1, want, f) != want) {
            why = std::string("cannot read ") + b.file;
            break;
        }
        if (at == 0) {
            why = upt_parse(buf.data(), out.size, b, out.head);
            if (!why.empty())
                break;
        }
        whole.add(buf.data(), want);
        for (size_t i = 0; i < b.entries; i++) {
            const UptEntry& e = out.head.e[i];
            uint64_t lo = std::max(at, e.off), hi = std::min(at + want, e.off + e.size);
            if (lo < hi)
                part[i].add(buf.data() + (lo - at), (size_t)(hi - lo));
        }
        at += want;
    }
    fclose(f);
    if (!why.empty())
        return std::string(b.file) + ": " + why;
    whole.end(out.sha);
    out.sha_hex = hex(out.sha, sizeof out.sha);
    for (size_t i = 0; i < b.entries; i++) {
        uint8_t got[32];
        part[i].end(got);
        if (memcmp(got, out.head.e[i].sha, sizeof got) != 0)
            return std::string(b.file) + ": entry " + out.head.e[i].name + " does not match its hash";
    }
    sig::FwStatement s;
    why = sig::fw_problem((const uint8_t*)st.data(), st.size(), b.board, out.size, out.sha, s);
    if (!why.empty())
        return std::string(b.sig) + ": " + why;
    if (s.seq != out.head.seq)
        return std::string(b.sig) + ": seq " + std::to_string(s.seq) + ", the container's " +
               std::to_string(out.head.seq);
    out.seq = s.seq;
    out.version = s.version;
    out.test_signed = sig::test_key(sig::Purpose::Firmware, s.id);
    if (p.release_build && out.seq == 0)
        return std::string(b.file) + " has seq 0";
    if (p.release_build && out.test_signed)
        return std::string(b.file) + " is test signed";
    uint32_t floor = p.release_build ? std::max(p.min_seq, b.min_seq) : p.min_seq;
    if (sig::check_seq(s, floor) != sig::FwCheck::Ok)
        return std::string(b.file) + " seq " + std::to_string(out.seq) + " is under " + std::to_string(floor);
    return "";
}

std::string board_head(const std::string& dir, const UptBoard& b, Release& out)
{
    out.dir = dir;
    out.upt = path_join(dir, b.file);
    out.sig = path_join(dir, b.sig);
    if (!file_size(out.upt, out.size))
        return std::string("no ") + b.file + " in " + dir;
    if (out.size < kUptHead)
        return std::string(b.file) + " is too small";
    FILE* f = open_file(out.upt, "rb");
    if (!f)
        return std::string("cannot read ") + b.file;
    std::vector<uint8_t> buf(kUptHead);
    bool read = fread(buf.data(), 1, kUptHead, f) == kUptHead;
    fclose(f);
    if (!read)
        return std::string("cannot read ") + b.file;
    std::string why = upt_parse(buf.data(), out.size, b, out.head);
    return why.empty() ? "" : std::string(b.file) + ": " + why;
}

}

std::string release_check(const std::string& dir, const ReleasePolicy& p, A105Release& out)
{
    out = A105Release();
    return board_check(dir, p, kA105Board, out);
}

std::string release_check(const std::string& dir, const ReleasePolicy& p, const UptBoard& b, A30Release& out)
{
    out = A30Release();
    out.board = &b;
    std::string why = board_check(dir, p, b, out);
    out.whole = why.empty();
    return why;
}

std::string release_check(const std::string& dir, const ReleasePolicy& p, DX160Release& out)
{
    out = DX160Release();
    return board_check(dir, p, kDX160Board, out);
}

std::string release_head(const std::string& dir, const UptBoard& b, A30Release& out)
{
    out = A30Release();
    out.board = &b;
    return board_head(dir, b, out);
}

std::string release_head(const std::string& dir, DX160Release& out)
{
    out = DX160Release();
    return board_head(dir, kDX160Board, out);
}

std::string release_seq_check(const Release& r, uint32_t unit_seq)
{
    return r.seq < unit_seq ? "This funeOS is older than the one on the player." : "";
}

}
