#include "release.h"

#include <algorithm>
#include <cstring>
#include <vector>

#include "os.h"
#include "stock.h"

namespace fd::inst {

namespace {

constexpr char kMagic[8] = {'F', 'N', 'A', '1', '0', '5', 'U', '1'};
constexpr size_t kEntriesAt = 24, kReleaseAt = kEntriesAt + kUptEntries * kUptEntrySize, kCrcAt = kUptHead - 4;
constexpr size_t kChunk = 1u << 20;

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

}

uint32_t upt_crc32(const uint8_t* p, size_t n)
{
    static uint32_t table[256];
    static bool made = false;
    if (!made) {
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;
            for (int k = 0; k < 8; k++)
                c = c & 1 ? 0xedb88320u ^ (c >> 1) : c >> 1;
            table[i] = c;
        }
        made = true;
    }
    uint32_t c = 0xffffffffu;
    for (size_t i = 0; i < n; i++)
        c = table[(c ^ p[i]) & 0xff] ^ (c >> 8);
    return c ^ 0xffffffffu;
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

std::string upt_parse(const uint8_t* raw, uint64_t file_size, UptHeader& out)
{
    out = UptHeader();
    if (memcmp(raw, kMagic, sizeof kMagic) != 0)
        return "not an A105 container";
    out.version = le32(raw + 8);
    if (out.version != kUptVersion)
        return "container version " + std::to_string(out.version) + ", want " + std::to_string(kUptVersion);
    if (le32(raw + kCrcAt) != upt_crc32(raw, kCrcAt))
        return "bad header crc";
    if (le32(raw + 12) != kUptEntries)
        return "container has " + std::to_string(le32(raw + 12)) + " entries, want " + std::to_string(kUptEntries);
    out.seq = le64(raw + 16);
    if (!padded(raw + kReleaseAt, kUptRelease, out.release) || out.release.empty())
        return "bad release name";
    for (size_t i = kReleaseAt + kUptRelease; i < kCrcAt; i++)
        if (raw[i])
            return "bad header padding";
    if (file_size > kUptTotalMax)
        return "container of " + std::to_string(file_size) + " bytes";
    uint64_t end = kUptHead;
    for (size_t i = 0; i < kUptEntries; i++) {
        const uint8_t* p = raw + kEntriesAt + i * kUptEntrySize;
        UptEntry& e = out.e[i];
        if (!padded(p, kUptName, e.name) || e.name != kUptNames[i])
            return std::string("entry ") + std::to_string(i) + " is not " + kUptNames[i];
        e.off = le64(p + 16);
        e.size = le64(p + 24);
        memcpy(e.sha, p + 32, sizeof e.sha);
        if (e.off != end)
            return "entry " + e.name + " offset";
        if (e.size == 0 || e.size > kUptCaps[i] || e.size > kUptTotalMax)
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

const UptEntry* Release::dtbo_for(const std::string& model) const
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

ReleasePolicy release_policy()
{
    ReleasePolicy p;
    p.release_build = release_build();
    return p;
}

std::string release_check(const std::string& dir, const ReleasePolicy& p, Release& out)
{
    out = Release();
    out.dir = dir;
    out.upt = path_join(dir, kUptFile);
    out.sig = path_join(dir, kUptSigFile);
    if (!file_size(out.upt, out.size))
        return std::string("no ") + kUptFile + " in " + dir;
    std::string st;
    if (!read_file(out.sig, st))
        return std::string("no ") + kUptSigFile + " in " + dir;
    if (out.size < kUptHead)
        return std::string(kUptFile) + " is too small";
    FILE* f = open_file(out.upt, "rb");
    if (!f)
        return std::string("cannot read ") + kUptFile;
    std::vector<uint8_t> buf(kChunk);
    std::string why;
    sig::Sha256 whole;
    sig::Sha256 part[kUptEntries];
    uint64_t at = 0;
    while (why.empty() && at < out.size) {
        size_t want = (size_t)std::min<uint64_t>(kChunk, out.size - at);
        if (fread(buf.data(), 1, want, f) != want) {
            why = std::string("cannot read ") + kUptFile;
            break;
        }
        if (at == 0) {
            why = upt_parse(buf.data(), out.size, out.head);
            if (!why.empty())
                break;
        }
        whole.add(buf.data(), want);
        for (size_t i = 0; i < kUptEntries; i++) {
            const UptEntry& e = out.head.e[i];
            uint64_t a = std::max(at, e.off), b = std::min(at + want, e.off + e.size);
            if (a < b)
                part[i].add(buf.data() + (a - at), (size_t)(b - a));
        }
        at += want;
    }
    fclose(f);
    if (!why.empty())
        return std::string(kUptFile) + ": " + why;
    whole.end(out.sha);
    out.sha_hex = hex(out.sha, sizeof out.sha);
    for (size_t i = 0; i < kUptEntries; i++) {
        uint8_t got[32];
        part[i].end(got);
        if (memcmp(got, out.head.e[i].sha, sizeof got) != 0)
            return std::string(kUptFile) + ": entry " + out.head.e[i].name + " does not match its hash";
    }
    sig::FwStatement s;
    why = sig::fw_problem((const uint8_t*)st.data(), st.size(), kBoard, out.size, out.sha, s);
    if (!why.empty())
        return std::string(kUptSigFile) + ": " + why;
    if (s.seq != out.head.seq)
        return std::string(kUptSigFile) + ": seq " + std::to_string(s.seq) + ", the container's " +
               std::to_string(out.head.seq);
    out.seq = s.seq;
    out.version = s.version;
    out.test_signed = sig::test_key(sig::Purpose::Firmware, s.id);
    if (p.release_build && out.seq == 0)
        return std::string(kUptFile) + " has seq 0";
    if (p.release_build && out.test_signed)
        return std::string(kUptFile) + " is test signed";
    if (sig::check_seq(s, p.min_seq) != sig::FwCheck::Ok)
        return std::string(kUptFile) + " seq " + std::to_string(out.seq) + " is under " + std::to_string(p.min_seq);
    return "";
}

std::string release_seq_check(const Release& r, uint32_t unit_seq)
{
    return r.seq < unit_seq ? "This funeOS is older than the one on the player." : "";
}

}
