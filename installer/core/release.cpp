#include "release.h"

#include <algorithm>
#include <cstring>
#include <vector>

#include "gpt.h"
#include "mbedtls/sha1.h"
#include "os.h"
#include "stock.h"

namespace fd::inst {

namespace {

constexpr size_t kMagicLen = 8, kEntriesAt = 24, kCrcAt = kUptHead - 4;
constexpr size_t kChunk = 1u << 20, kChangeAt = kMagicLen + 4, kChangeText = 40, kChangeRun = 3, kChangeVersions = 16;
constexpr size_t kA105ChangeMax = 3672, kDX160ChangeMax = 3736;
constexpr uint64_t kBootMax = 33554432, kBootPage = 2048;

struct StockRow {
    const char* fw;
    uint64_t len;
    const char* sha;
};

constexpr StockRow kStockRows[] = {
#define FD_DX160_LAYOUT(n, s, z, g)
#define FD_DX160_IBASSO(f, n, s) {f, n, s},
#define FD_DX160_DATA_UUID(u)
#include "dx160.inc"
#undef FD_DX160_LAYOUT
#undef FD_DX160_IBASSO
#undef FD_DX160_DATA_UUID
};

constexpr const char* kDataUuid =
#define FD_DX160_LAYOUT(n, s, z, g)
#define FD_DX160_IBASSO(f, n, s)
#define FD_DX160_DATA_UUID(u) u
#include "dx160.inc"
#undef FD_DX160_LAYOUT
#undef FD_DX160_IBASSO
#undef FD_DX160_DATA_UUID
    ;

constexpr size_t slot_at(const UptBoard& b) { return kEntriesAt + b.entries * kUptEntrySize + kUptRelease; }

static_assert(slot_at(kA105Board) + kChangeAt <= kCrcAt && slot_at(kA30Board) + kChangeAt <= kCrcAt &&
              slot_at(kA40Board) + kChangeAt <= kCrcAt && slot_at(kA50Board) + kChangeAt <= kCrcAt &&
              slot_at(kDX160Board) + kChangeAt <= kCrcAt);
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

std::vector<std::string> fields(const std::string& line)
{
    std::vector<std::string> w;
    size_t at = 0;
    for (size_t sp; (sp = line.find(' ', at)) != std::string::npos; at = sp + 1)
        w.push_back(line.substr(at, sp - at));
    w.push_back(line.substr(at));
    return w;
}

bool dec(const std::string& s, uint64_t& v)
{
    if (s.empty() || s.size() > 10 || (s.size() > 1 && s[0] == '0') ||
        s.find_first_not_of("0123456789") != std::string::npos)
        return false;
    v = 0;
    for (char c : s)
        v = v * 10 + (uint64_t)(c - '0');
    return true;
}

bool length_ok(const std::string& s, uint64_t cap, uint64_t& v) { return dec(s, v) && v && v <= cap; }

bool sha_ok(const std::string& s)
{
    return s.size() == 64 && s.find_first_not_of("0123456789abcdef") == std::string::npos;
}

uint64_t paged(uint64_t n) { return (n + kBootPage - 1) / kBootPage * kBootPage; }

std::string digits(const std::string& s)
{
    size_t at = s.find_first_not_of('0');
    return at == std::string::npos ? "0" : s.substr(at);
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
    std::string why = board_check(dir, p, kDX160Board, out);
    if (!why.empty())
        return why;
    std::vector<uint8_t> text;
    why = entry_read(out, *out.entry("heads"), text);
    if (!why.empty())
        return std::string(kDX160Board.file) + ": " + why;
    why = dx160_heads(std::string(text.begin(), text.end()), out.entry("boots")->size, out.heads);
    const UptEntry& sys = *out.entry("system");
    for (const DX160Head& h : out.heads) {
        const DX160Head* b = h.kind == "funeos" && h.seq == out.seq ? out.row("boot", h.fw) : nullptr;
        if (why.empty() && b && (b->len != h.len || b->sha != h.sha || h.system_len != sys.size ||
                                 h.system_sha != hex(sys.sha, sizeof sys.sha)))
            why = "the funeos row of seq " + std::to_string(h.seq) + " and firmware " + h.fw +
                  " is not this file's boot image and system";
    }
    if (why.empty())
        return "";
    out.heads.clear();
    return std::string(kDX160Board.file) + ": heads: " + why;
}

const DX160Head* DX160Release::row(const std::string& kind, const std::string& fw) const
{
    for (const DX160Head& h : heads)
        if (h.kind == kind && h.fw == fw)
            return &h;
    return nullptr;
}

std::string entry_read(const Release& r, const UptEntry& e, std::vector<uint8_t>& out)
{
    out.assign((size_t)e.size, 0);
    FILE* f = open_file(r.upt, "rb");
    bool ok = f && seek_file(f, e.off) && fread(out.data(), 1, out.size(), f) == out.size();
    if (f)
        fclose(f);
    uint8_t sha[32];
    sig::sha256(out.data(), out.size(), sha);
    std::string why = !ok                                 ? "entry " + e.name + " did not read"
                      : memcmp(sha, e.sha, sizeof sha) != 0 ? "entry " + e.name + " does not match its hash"
                                                            : "";
    if (!why.empty())
        out.clear();
    return why;
}

std::string dx160_heads(const std::string& text, uint64_t boots, std::vector<DX160Head>& out)
{
    out.clear();
    if (text.empty() || text.back() != '\n')
        return "the last line has no newline";
    int stage = 0;
    for (size_t at = 0, n = 1; at < text.size(); n++) {
        size_t nl = text.find('\n', at);
        std::vector<std::string> w = fields(text.substr(at, nl - at));
        at = nl + 1;
        DX160Head h;
        h.kind = w[0];
        int k = h.kind == "ibasso" ? 0 : h.kind == "boot" ? 1 : h.kind == "funeos" ? 2 : -1;
        bool ok = k == 0 ? w.size() == 5 && fw_form(w[1]) && w[2] == "image" && length_ok(w[3], kBootMax, h.len) &&
                               sha_ok(w[4])
                  : k == 1 ? w.size() == 5 && fw_form(w[1]) && dec(w[2], h.off) && length_ok(w[3], kBootMax, h.len) &&
                                 sha_ok(w[4])
                  : k == 2 ? w.size() == 9 && dec(w[1], h.seq) && fw_form(w[2]) && w[3] == "boot" &&
                                 length_ok(w[4], kBootMax, h.len) && sha_ok(w[5]) && w[6] == "system" &&
                                 length_ok(w[7], kDX160Caps[2], h.system_len) && sha_ok(w[8])
                           : false;
        if (!ok || k < stage)
            return "line " + std::to_string(n) + " is no ibasso, boot or funeos row in its place";
        stage = k;
        h.fw = w[k == 2 ? 2 : 1];
        h.sha = w[k == 2 ? 5 : 4];
        if (k == 2)
            h.system_sha = w[8];
        out.push_back(h);
    }
    std::vector<const DX160Head*> ib, bo, fu;
    for (const DX160Head& h : out)
        (h.kind == "ibasso" ? ib : h.kind == "boot" ? bo : fu).push_back(&h);
    if (ib.empty() || bo.size() != ib.size())
        return "the boot rows are not one per ibasso row";
    uint64_t at = 0;
    for (size_t i = 0; i < ib.size(); i++) {
        for (size_t k = 0; k < i; k++)
            if (ib[k]->fw == ib[i]->fw)
                return "firmware " + ib[i]->fw + " has two ibasso rows";
        if (bo[i]->fw != ib[i]->fw || bo[i]->off != at)
            return "the boot row of " + bo[i]->fw + " is not in its ibasso row's place";
        at += (bo[i]->len + kUptHead - 1) / kUptHead * kUptHead;
    }
    if (at != boots)
        return "the boot rows cover " + std::to_string(at) + " bytes, the boots entry " + std::to_string(boots);
    for (size_t i = 0; i < fu.size(); i++) {
        bool known = false;
        for (const DX160Head* b : ib)
            known = known || b->fw == fu[i]->fw;
        if (!known || (i && fu[i]->seq < fu[i - 1]->seq))
            return "funeos row " + std::to_string(i + 1) + " names no ibasso firmware or falls in seq";
        for (size_t k = 0; k < i; k++)
            if (fu[k]->seq == fu[i]->seq && fu[k]->fw == fu[i]->fw)
                return "funeos row " + std::to_string(i + 1) + " comes twice";
    }
    return "";
}

std::string dx160_boot(const DX160Release& r, const DX160Head& b, std::vector<uint8_t>& out)
{
    out.clear();
    const UptEntry* e = r.entry("boots");
    if (b.kind != "boot" || !e || b.off + b.len > e->size)
        return "no boot row inside the boots entry";
    out.assign((size_t)b.len, 0);
    FILE* f = open_file(r.upt, "rb");
    bool ok = f && seek_file(f, e->off + b.off) && fread(out.data(), 1, out.size(), f) == out.size();
    if (f)
        fclose(f);
    uint8_t sha[32];
    sig::sha256(out.data(), out.size(), sha);
    std::string why = !ok                              ? "the image did not read"
                      : hex(sha, sizeof sha) != b.sha ? "the image does not match its boot row"
                                                      : boot_rule(out.data(), out.size());
    if (!why.empty())
        out.clear();
    return why;
}

std::string boot_rule(const uint8_t* d, size_t n)
{
    if (n < kBootPage || n > kBootMax || memcmp(d, "ANDROID!", 8) != 0)
        return "no Android boot image of at most 33554432 bytes";
    uint32_t ks = le32(d + 8), rs = le32(d + 16), ss = le32(d + 24), ps = le32(d + 36);
    if (ps != kBootPage || ks % 4 || rs % 4 || ss % 4)
        return "page size " + std::to_string(ps) + " or a kernel, ramdisk or second size off a 4 byte word";
    uint64_t ro = kBootPage + paged(ks), so = ro + paged(rs);
    if (so + paged(ss) > n)
        return "its header sizes end past the image";
    uint8_t id[20];
    mbedtls_sha1_context c;
    mbedtls_sha1_init(&c);
    bool ok = mbedtls_sha1_starts(&c) == 0 && mbedtls_sha1_update(&c, d + kBootPage, ks) == 0 &&
              mbedtls_sha1_update(&c, d + 8, 4) == 0 && mbedtls_sha1_update(&c, d + ro, rs) == 0 &&
              mbedtls_sha1_update(&c, d + 16, 4) == 0 && mbedtls_sha1_update(&c, d + so, ss) == 0 &&
              mbedtls_sha1_update(&c, d + 24, 4) == 0 && mbedtls_sha1_update(&c, d + 32, 8) == 0 &&
              mbedtls_sha1_update(&c, d + 40, 536) == 0 && mbedtls_sha1_finish(&c, id) == 0;
    mbedtls_sha1_free(&c);
    return ok && memcmp(id, d + 576, sizeof id) == 0 ? "" : "its Rockchip id does not match its header";
}

const DX160Head* dx160_head_of(const uint8_t* boot, size_t n, const std::vector<DX160Head>& rows)
{
    for (const DX160Head& h : rows) {
        uint8_t sha[32];
        if ((h.kind != "ibasso" && h.kind != "funeos") || h.len > n)
            continue;
        sig::sha256(boot, (size_t)h.len, sha);
        if (hex(sha, sizeof sha) == h.sha)
            return &h;
    }
    return nullptr;
}

const std::vector<DX160Head>& dx160_stock()
{
    static const std::vector<DX160Head> rows = [] {
        std::vector<DX160Head> v;
        for (const StockRow& s : kStockRows) {
            DX160Head h;
            h.kind = "ibasso";
            h.fw = s.fw;
            h.len = s.len;
            h.sha = s.sha;
            v.push_back(h);
        }
        return v;
    }();
    return rows;
}

const char* dx160_data_uuid() { return kDataUuid; }

bool fw_form(const std::string& v)
{
    bool dot = false;
    for (size_t i = 0; i < v.size(); i++) {
        if (v[i] == '.' && (!i || i + 1 == v.size() || v[i - 1] == '.'))
            return false;
        if (v[i] != '.' && (v[i] < '0' || v[i] > '9'))
            return false;
        dot = dot || v[i] == '.';
    }
    return dot;
}

int fw_cmp(const std::string& a, const std::string& b)
{
    for (size_t i = 0, k = 0; i < a.size() || k < b.size();) {
        size_t ie = std::min(a.find('.', i), a.size()), ke = std::min(b.find('.', k), b.size());
        std::string p = i < a.size() ? digits(a.substr(i, ie - i)) : "0";
        std::string q = k < b.size() ? digits(b.substr(k, ke - k)) : "0";
        if (p != q)
            return p.size() != q.size() ? (p.size() < q.size() ? -1 : 1) : p < q ? -1 : 1;
        i = ie + 1;
        k = ke + 1;
    }
    return 0;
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
