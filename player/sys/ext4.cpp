#include "ext4.h"

#include <algorithm>
#include <array>
#include <cstring>

#include "../lib/hex.h"

namespace fd {

namespace {

constexpr uint32_t kExtKnown = 0x2 | 0x4 | 0x40 | 0x80 | 0x100 | 0x200 | 0x2000 | 0x4000;
constexpr uint32_t kExtExtents = 0x80000, kExtInline = 0x10000000, kExtCrypt = 0x800;
constexpr uint64_t kDirMax = 4 << 20;
constexpr size_t kExtUuid = 16;
constexpr uint32_t kJbdMagic = 0xc03b3998, kJbd64 = 0x2, kJbdCsum2 = 0x8, kJbdCsum3 = 0x10;
constexpr uint32_t kJbdKnown = 0x1 | kJbd64 | 0x4 | kJbdCsum2 | kJbdCsum3;
constexpr uint64_t kJbdMax = 1 << 30, kJbdRead = 1 << 20;

uint32_t le32(const uint8_t* p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

uint32_t be32(const uint8_t* p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | (uint32_t)p[3];
}

uint32_t crc32c(uint32_t c, const uint8_t* p, size_t n)
{
    static const std::array<uint32_t, 256> table = [] {
        std::array<uint32_t, 256> t{};
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t v = i;
            for (int k = 0; k < 8; k++)
                v = v & 1 ? 0x82f63b78u ^ (v >> 1) : v >> 1;
            t[i] = v;
        }
        return t;
    }();
    for (size_t i = 0; i < n; i++)
        c = table[(c ^ p[i]) & 0xff] ^ (c >> 8);
    return c;
}

uint32_t jbd_sum(uint32_t seed, const uint8_t* p, size_t n, size_t at)
{
    const uint8_t zero[4] = {};
    return crc32c(crc32c(crc32c(seed, p, at), zero, 4), p + at + 4, n - at - 4);
}

bool ext_fail(Ext4& x, const char* why)
{
    if (!x.why)
        x.why = why;
    return false;
}

bool ext_read(Ext4& x, uint64_t off, uint64_t n, std::vector<uint8_t>& out)
{
    if (n > x.span || off > x.span - n)
        return ext_fail(x, "a read past the partition");
    out.clear();
    return x.read(x.arg, off, n, out);
}

bool ext_block(Ext4& x, uint64_t b, std::vector<uint8_t>& out, uint64_t n = 1)
{
    if (n == 1) {
        auto j = x.log.find(b);
        if (j != x.log.end()) {
            out = j->second;
            return true;
        }
    }
    if (n > x.blocks || b > x.blocks - n)
        return ext_fail(x, "a block past the filesystem");
    if (!ext_read(x, b * x.bs, n * x.bs, out))
        return false;
    for (uint64_t i = 0; i < n && !x.log.empty(); i++) {
        auto j = x.log.find(b + i);
        if (j != x.log.end())
            std::copy(j->second.begin(), j->second.end(), out.begin() + i * x.bs);
    }
    return true;
}

bool ext_map(Ext4& x, const uint8_t* node, size_t room, int depth, std::string& out)
{
    auto u16 = [&](size_t at) { return (uint32_t)node[at] | (uint32_t)node[at + 1] << 8; };
    uint32_t n = u16(2);
    if (u16(0) != 0xf30a || (int)u16(6) != depth || depth > 5 || 12 + (uint64_t)n * 12 > room)
        return ext_fail(x, "an extent node it does not read");
    std::vector<uint8_t> b;
    for (uint32_t i = 0; i < n; i++) {
        size_t e = 12 + i * 12;
        uint64_t lb = le32(node + e);
        uint64_t start = (uint64_t)u16(e + (depth ? 8 : 6)) << 32 | le32(node + e + (depth ? 4 : 8));
        if (depth) {
            if (lb * x.bs >= out.size())
                continue;
            if (!x.nodes)
                return ext_fail(x, "an extent tree it does not read");
            x.nodes--;
            if (!ext_block(x, start, b) || !ext_map(x, b.data(), b.size(), depth - 1, out))
                return false;
            continue;
        }
        uint32_t len = u16(e + 4), blank = len > 32768;
        if (lb < x.mapped)
            return ext_fail(x, "an extent tree it does not read");
        x.mapped = lb + len - blank * 32768;
        uint64_t per = std::max<uint64_t>(1, x.piece / x.bs), run = len - blank * 32768;
        for (uint64_t k = 0; k < run && (lb + k) * x.bs < out.size(); k += per) {
            uint64_t left = out.size() - (lb + k) * x.bs, n = std::min({per, run - k, (left + x.bs - 1) / x.bs});
            if (!blank && !ext_block(x, start + k, b, n))
                return false;
            if (!blank)
                memcpy(&out[(lb + k) * x.bs], b.data(), std::min<uint64_t>(n * x.bs, left));
        }
    }
    return true;
}

bool ext_runs(Ext4& x, const uint8_t* node, size_t room, int depth, uint64_t want, std::vector<uint64_t>& out)
{
    auto u16 = [&](size_t at) { return (uint32_t)node[at] | (uint32_t)node[at + 1] << 8; };
    uint32_t n = u16(2);
    if (u16(0) != 0xf30a || (int)u16(6) != depth || depth > 5 || 12 + (uint64_t)n * 12 > room)
        return ext_fail(x, "a journal it does not read");
    std::vector<uint8_t> b;
    for (uint32_t i = 0; i < n; i++) {
        size_t e = 12 + i * 12;
        uint64_t lb = le32(node + e);
        uint64_t start = (uint64_t)u16(e + (depth ? 8 : 6)) << 32 | le32(node + e + (depth ? 4 : 8));
        if (depth) {
            if (lb >= want)
                continue;
            if (!x.nodes)
                return ext_fail(x, "a journal it does not read");
            x.nodes--;
            if (!ext_block(x, start, b) || !ext_runs(x, b.data(), b.size(), depth - 1, want, out))
                return false;
            continue;
        }
        uint32_t len = u16(e + 4);
        if (lb != x.mapped || len > 32768 || start + len > x.blocks)
            return ext_fail(x, "a journal it does not read");
        for (uint32_t k = 0; k < len && out.size() < want; k++)
            out.push_back(start + k);
        x.mapped = lb + len;
    }
    return true;
}

bool ext_replay(Ext4& x, const std::vector<uint8_t>& s)
{
    std::vector<uint8_t> ino, b;
    if (!(le32(&s[0x5c]) & 0x4) || le32(&s[0xe0]) != 8)
        return ext_fail(x, "a journal it does not read");
    if (!ext_inode(x, 8, ino))
        return false;
    uint32_t flags = le32(&ino[0x20]);
    uint64_t size = le32(&ino[4]) | (uint64_t)le32(&ino[0x6c]) << 32, want = size / x.bs;
    int depth = (int)((uint32_t)ino[0x28 + 6] | (uint32_t)ino[0x28 + 7] << 8);
    if (!(flags & kExtExtents) || (flags & (kExtInline | kExtCrypt)) || size > kJbdMax || size % x.bs || want < 2)
        return ext_fail(x, "a journal it does not read");
    std::vector<uint64_t> at;
    x.nodes = want + depth;
    x.mapped = 0;
    if (!ext_runs(x, &ino[0x28], 60, depth, want, at))
        return false;
    if (at.size() != want)
        return ext_fail(x, "a journal it does not read");
    if (!ext_block(x, at[0], b))
        return false;
    const uint8_t* j = b.data();
    uint32_t type = be32(j + 4), maxlen = be32(j + 0x10), first = be32(j + 0x14), seq = be32(j + 0x18);
    uint32_t start = be32(j + 0x1c), incompat = type == 4 ? be32(j + 0x28) : 0;
    bool csum = incompat & (kJbdCsum2 | kJbdCsum3);
    if (be32(j) != kJbdMagic || (type != 3 && type != 4) || be32(j + 0xc) != x.bs || maxlen > want || !first ||
        first >= maxlen || (start && (start < first || start >= maxlen)))
        return ext_fail(x, "a journal it does not read");
    if ((type == 4 && (be32(j + 0x24) || be32(j + 0x2c))) || (incompat & ~kJbdKnown) ||
        ((incompat & kJbdCsum2) && (incompat & kJbdCsum3)) || (csum && j[0x50] != 4))
        return ext_fail(x, "a journal feature it does not read");
    if (csum && be32(j + 0xfc) != jbd_sum(~0u, j, 1024, 0xfc))
        return ext_fail(x, "a journal checksum that does not match");
    if (!start)
        return true;
    uint32_t seed = crc32c(~0u, j + 0x30, 16);
    size_t tag = incompat & kJbdCsum3 ? 16 : (incompat & kJbdCsum2 ? 10 : 8) + (incompat & kJbd64 ? 4 : 0);
    size_t room = x.bs - (csum ? 4 : 0);
    std::vector<uint8_t> chunk;
    uint64_t from = 0, have = 0, left = maxlen - first, lb = start;
    const char* bad = nullptr;
    bool out = false;
    auto next = [&](const uint8_t*& p) {
        if (out || !left) {
            out = bad != nullptr;
            return out ? false : ext_fail(x, "a journal it does not read");
        }
        left--;
        if (lb < from || lb >= from + have) {
            uint64_t n = 1;
            while (n < kJbdRead / x.bs && lb + n < maxlen && at[lb + n] == at[lb] + n)
                n++;
            have = 0;
            if (!ext_read(x, at[lb] * x.bs, n * x.bs, chunk))
                return false;
            from = lb;
            have = n;
        }
        p = &chunk[(lb - from) * x.bs];
        lb = lb + 1 == maxlen ? first : lb + 1;
        return true;
    };
    struct Copy {
        uint64_t fs;
        uint32_t sum;
        bool escape;
        std::vector<uint8_t> data;
    };
    std::vector<Copy> pend;
    std::vector<uint64_t> gone;
    std::map<uint64_t, std::vector<uint8_t>> copies;
    auto mark = [&](const char* why) {
        if (!bad)
            bad = why;
    };
    for (const uint8_t* p = nullptr;;) {
        if (!next(p)) {
            if (out)
                break;
            return false;
        }
        uint32_t kind = be32(p + 4);
        if (be32(p) != kJbdMagic || be32(p + 8) != seq)
            break;
        if (kind == 1) {
            if (csum && be32(p + x.bs - 4) != jbd_sum(seed, p, x.bs, x.bs - 4))
                mark("a journal checksum that does not match");
            std::vector<uint8_t> d(p, p + x.bs);
            for (size_t t = 12; t + tag <= room;) {
                const uint8_t* g = &d[t];
                uint32_t f = incompat & kJbdCsum3 ? be32(g + 4) : (uint32_t)g[6] << 8 | g[7];
                uint32_t sum = incompat & kJbdCsum3 ? be32(g + 12) : (uint32_t)g[4] << 8 | g[5];
                uint64_t fs = be32(g) | (incompat & kJbd64 ? (uint64_t)be32(g + 8) << 32 : 0);
                const uint8_t* q = nullptr;
                if (!next(q)) {
                    if (out)
                        break;
                    return false;
                }
                if (fs >= x.blocks)
                    mark("a journal block past the filesystem");
                else
                    pend.push_back({fs, sum, (f & 1) != 0, std::vector<uint8_t>(q, q + x.bs)});
                t += tag + (f & 2 ? 0 : 16);
                if (f & 8)
                    break;
            }
        } else if (kind == 2) {
            if (csum && be32(p + 16) != jbd_sum(seed, p, x.bs, 16)) {
                x.cut = true;
                x.cut_seq = seq;
                break;
            }
            if (bad)
                return ext_fail(x, bad);
            const uint8_t id[4] = {(uint8_t)(seq >> 24), (uint8_t)(seq >> 16), (uint8_t)(seq >> 8), (uint8_t)seq};
            for (Copy& c : pend) {
                uint32_t got = csum ? crc32c(crc32c(seed, id, 4), c.data.data(), x.bs) : 0;
                if (csum && (incompat & kJbdCsum3 ? got : got & 0xffff) != c.sum)
                    return ext_fail(x, "a journal checksum that does not match");
                if (c.escape)
                    memcpy(c.data.data(), "\xc0\x3b\x39\x98", 4);
                copies[c.fs] = std::move(c.data);
            }
            for (uint64_t g : gone)
                copies.erase(g);
            pend.clear();
            gone.clear();
            seq++;
        } else if (kind == 5) {
            uint32_t used = be32(p + 12), r = incompat & kJbd64 ? 8 : 4;
            if (csum && be32(p + x.bs - 4) != jbd_sum(seed, p, x.bs, x.bs - 4))
                mark("a journal checksum that does not match");
            else if (used < 16 || used > room)
                mark("a journal it does not read");
            else if (gone.size() + (used - 16) / r > 4ull * maxlen)
                mark("a journal with too many revoked blocks");
            else
                for (uint32_t o = 16; o + r <= used; o += r)
                    gone.push_back(r == 8 ? (uint64_t)be32(p + o) << 32 | be32(p + o + 4) : be32(p + o));
        } else {
            break;
        }
    }
    x.log = std::move(copies);
    return true;
}

}

std::string ext4_uuid(const uint8_t* sb)
{
    const uint8_t* u = sb + 0x68;
    bool zero = std::all_of(u, u + kExtUuid, [](uint8_t b) { return b == 0; });
    bool ones = std::all_of(u, u + kExtUuid, [](uint8_t b) { return b == 0xff; });
    return sb[0x38] != 0x53 || sb[0x39] != 0xef || zero || ones ? "" : hex_str(u, kExtUuid);
}

std::string ext_cut(const Ext4& x)
{
    return x.cut ? "the journal replay ended before transaction " + std::to_string(x.cut_seq) +
                       ", whose commit block checksum does not match"
                 : "";
}

bool ext_open(Ext4& x, bool replay)
{
    std::vector<uint8_t> s;
    if (!ext_read(x, 1024, 1024, s))
        return false;
    auto u16 = [&](size_t at) { return (uint32_t)s[at] | (uint32_t)s[at + 1] << 8; };
    if (u16(0x38) != 0xef53)
        return ext_fail(x, "no ext4 superblock");
    uint32_t log = le32(&s[0x18]);
    x.incompat = le32(&s[0x60]);
    bool wide = x.incompat & 0x80;
    x.bs = 1024u << (log & 7);
    x.inodes = le32(&s[0]);
    x.ipg = le32(&s[0x28]);
    x.first = le32(&s[0x14]);
    x.isz = le32(&s[0x4c]) ? u16(0x58) : 128;
    x.dsz = wide ? u16(0xfe) : 32;
    x.blocks = le32(&s[4]) | (wide ? (uint64_t)le32(&s[0x150]) << 32 : 0);
    if (log > 6 || (x.incompat & ~kExtKnown) || !x.ipg || x.isz < 128 || x.isz > x.bs || x.dsz < 32 ||
        x.dsz > x.bs || x.blocks > x.span / x.bs)
        return ext_fail(x, "a superblock it does not read");
    x.sb = true;
    return !replay || !(x.incompat & 0x4) || ext_replay(x, s);
}

bool ext_inode(Ext4& x, uint32_t ino, std::vector<uint8_t>& out)
{
    uint64_t g = (ino - 1ull) / x.ipg, at = g * x.dsz, off = (uint64_t)((ino - 1ull) % x.ipg) * x.isz;
    std::vector<uint8_t> b;
    if (!ino || ino > x.inodes || at % x.bs + x.dsz > x.bs || off % x.bs + x.isz > x.bs)
        return ext_fail(x, "an inode it does not read");
    if (!ext_block(x, (uint64_t)x.first + 1 + at / x.bs, b))
        return false;
    const uint8_t* d = &b[at % x.bs];
    uint64_t table = le32(d + 8) | (x.dsz >= 64 ? (uint64_t)le32(d + 0x28) << 32 : 0);
    if (!ext_block(x, table + off / x.bs, b))
        return false;
    out.assign(b.begin() + (off % x.bs), b.begin() + (off % x.bs) + x.isz);
    return true;
}

bool ext_file(Ext4& x, const std::vector<uint8_t>& ino, uint64_t max, std::string& out)
{
    uint32_t flags = le32(&ino[0x20]);
    uint64_t size = le32(&ino[4]) | (uint64_t)le32(&ino[0x6c]) << 32;
    if (!(flags & kExtExtents) || (flags & (kExtInline | kExtCrypt)) || size > max)
        return ext_fail(x, "a file stored in a form or at a size it does not read");
    int depth = (int)((uint32_t)ino[0x28 + 6] | (uint32_t)ino[0x28 + 7] << 8);
    out.assign((size_t)size, '\0');
    x.nodes = (size + x.bs - 1) / x.bs + depth;
    x.mapped = 0;
    return ext_map(x, &ino[0x28], 60, depth, out);
}

bool ext_kind(Ext4& x, const std::vector<uint8_t>& ino, uint32_t kind, const char* why)
{
    return (((uint32_t)ino[0] | (uint32_t)ino[1] << 8) & 0xf000) == kind || ext_fail(x, why);
}

bool ext_find(Ext4& x, uint32_t dir, const std::string& name, uint32_t& found)
{
    std::vector<uint8_t> ino;
    std::string d;
    found = 0;
    if (!ext_inode(x, dir, ino) || !ext_kind(x, ino, 0x4000, "a path part that is no directory"))
        return false;
    if (!ext_file(x, ino, kDirMax, d))
        return false;
    bool typed = x.incompat & 0x2;
    for (size_t at = 0; at + 8 <= d.size();) {
        const uint8_t* e = (const uint8_t*)d.data() + at;
        uint32_t rec = (uint32_t)e[4] | (uint32_t)e[5] << 8, len = typed ? e[6] : (uint32_t)e[6] | (uint32_t)e[7] << 8;
        if (rec < 8 || rec % 4 || at + rec > d.size() || 8 + len > rec || at / x.bs != (at + rec - 1) / x.bs)
            return ext_fail(x, "a directory entry it does not read");
        if (le32(e) && name == std::string((const char*)e + 8, len))
            found = le32(e);
        at += rec;
    }
    return true;
}

}
