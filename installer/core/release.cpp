#include "release.h"

#include <algorithm>
#include <cstring>
#include <vector>

#include "../../player/lib/hex.h"
#include "../../player/lib/rksha1.h"
#include "gpt.h"
#include "os.h"
#include "stock.h"

namespace fd::inst {

namespace {

constexpr size_t kChunk = 1u << 20;
constexpr size_t kA105ChangeMax = 3672, kDX160ChangeMax = 3736, kM500ChangeMax = 3800;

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

static_assert(kUptCrcAt - upt_changes_at(kA105Board) - kUptChangeAt == kA105ChangeMax);
static_assert(kUptCrcAt - upt_changes_at(kDX160Board) - kUptChangeAt == kDX160ChangeMax);
static_assert(kUptCrcAt - upt_changes_at(kM500Board) - kUptChangeAt == kM500ChangeMax);

uint32_t le32(const uint8_t* p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

std::string digits(const std::string& s)
{
    size_t at = s.find_first_not_of('0');
    return at == std::string::npos ? "0" : s.substr(at);
}

}

std::string hex(const uint8_t* p, size_t n) { return hex_str(p, n); }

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

std::string head_why(const uint8_t* raw, uint64_t file_size, const UptBoard& b, UptHeader& out)
{
    size_t at = 0;
    switch (upt_parse(raw, file_size, b, crc32(raw, kUptCrcAt), out, at)) {
    case UptFault::Ok:
        return "";
    case UptFault::Magic:
        return std::string("not an ") + b.label + " container";
    case UptFault::Version:
        return "container version " + std::to_string(out.version) + ", want " + std::to_string(kUptVersion) +
               (b.packed ? " or " + std::to_string(kUptPacked) : "");
    case UptFault::Crc:
        return "bad header crc";
    case UptFault::Count:
        return "container has " + std::to_string(le32(raw + 12)) + " entries, want " + std::to_string(b.entries);
    case UptFault::Release:
        return "bad release name";
    case UptFault::Changes:
        return "bad header padding";
    case UptFault::Total:
        return "container of " + std::to_string(file_size) + " bytes";
    case UptFault::Name:
        return std::string("entry ") + std::to_string(at) + " is not " + b.names[at];
    case UptFault::Offset:
        return "entry " + out.e[at].name + " offset";
    case UptFault::Size:
        return "entry " + out.e[at].name + " size";
    case UptFault::End:
        break;
    }
    return "container size";
}

std::string unpacked_dir() { return path_join(data_dir(), "unpacked"); }

std::string board_pair(const std::string& dir, const UptBoard& b, Release& out)
{
    out.dir = dir;
    out.upt = out.given = path_join(dir, b.file);
    out.sig = path_join(dir, b.sig);
    if (!file_size(out.upt, out.size))
        return std::string("no ") + b.file + " in " + dir;
    std::vector<uint8_t> buf(kChunk);
    size_t n = (size_t)std::min<uint64_t>(out.size, sig::kFwStatementMax + sig::kFwTrailerTail);
    FILE* in = open_file(out.upt, "rb");
    std::string inside;
    uint64_t body = out.size;
    if (in && seek_file(in, out.size - n) && fread(buf.data(), 1, n, in) == n)
        body -= sig::fw_tail(buf.data(), n, inside);
    if (!in || inside.empty()) {
        if (in)
            fclose(in);
        return "";
    }
    Release to;
    to.dir = unpacked_dir();
    to.upt = path_join(to.dir, b.file);
    to.sig = path_join(to.dir, b.sig);
    std::string part = to.upt + ".part";
    bool ok = make_dirs(to.dir) && remove_file(part);
    if (absolute_path(dir) != absolute_path(to.dir))
        ok = ok && remove_file(to.sig) && remove_file(to.upt);
    uint64_t room = 0;
    if (ok && free_space(to.dir, room) && room < body) {
        fclose(in);
        return std::string("not enough free space for a copy of ") + b.file;
    }
    FILE* f = ok && seek_file(in, 0) ? open_new(part) : nullptr;
    ok = f;
    for (uint64_t at = 0; ok && at < body;) {
        size_t want = (size_t)std::min<uint64_t>(kChunk, body - at);
        ok = fread(buf.data(), 1, want, in) == want && fwrite(buf.data(), 1, want, f) == want;
        at += want;
    }
    ok = ok && flush_file(f);
    ok = f && fclose(f) == 0 && ok;
    fclose(in);
    ok = ok && remove_file(to.sig) && rename_file(part, to.upt) && write_file(to.sig, inside);
    if (!ok)
        remove_file(part);
    if (!ok)
        return std::string("cannot write a copy of ") + b.file + " in " + to.dir;
    out.dir = to.dir;
    out.upt = to.upt;
    out.sig = to.sig;
    out.size = body;
    return "";
}

std::string board_check(const std::string& dir, const ReleasePolicy& p, const UptBoard& b, Release& out)
{
    std::string pair = board_pair(dir, b, out);
    if (!pair.empty())
        return pair;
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
            why = head_why(buf.data(), out.size, b, out.head);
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
    std::string pair = board_pair(dir, b, out);
    if (!pair.empty())
        return pair;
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
    std::string why = head_why(buf.data(), out.size, b, out.head);
    return why.empty() ? "" : std::string(b.file) + ": " + why;
}

}

void unpacked_clear(const std::string& given)
{
    std::string dir = unpacked_dir();
    if (!given.empty() && absolute_path(given) == absolute_path(dir))
        return;
    for (const UptBoard* b : {&kA105Board, &kA30Board, &kA40Board, &kA50Board, &kA345Board, &kDX160Board, &kM500Board})
        for (const std::string& f : {std::string(b->file), std::string(b->sig)}) {
            remove_file(path_join(dir, f));
            remove_file(path_join(dir, f + ".part"));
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

std::string release_check(const std::string& dir, const ReleasePolicy& p, M500Release& out)
{
    out = M500Release();
    return board_check(dir, p, kM500Board, out);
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
                                                      : boot_rule(out.data(), out.size(), rk_sha1);
    if (!why.empty())
        out.clear();
    return why;
}

std::string dx160_kernel_fw(const DX160Release& r, const uint8_t* boot, size_t n)
{
    return rk_kernel_fw(boot, n, r.heads,
                        [&r](const DX160Head& h, std::vector<uint8_t>& img) { return dx160_boot(r, h, img); });
}

bool dx160_writer(const std::vector<uint8_t>& boot, const std::string& ramdisk, const std::string& rows,
                  std::vector<uint8_t>& out, std::string& why)
{
    uint8_t d[32];
    return rk_writer_listed(boot.data(), boot.size(), (const uint8_t*)ramdisk.data(), ramdisk.size(), rows, rk_sha1,
                            out, d, why);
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

std::string release_head(const std::string& dir, M500Release& out)
{
    out = M500Release();
    return board_head(dir, kM500Board, out);
}

std::string release_seq_check(const Release& r, uint32_t unit_seq)
{
    return r.seq < unit_seq ? "This funeOS is older than the one on the player." : "";
}

}
