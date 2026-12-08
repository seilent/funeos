#include "ext4.h"

#include <algorithm>
#include <cstring>

#include "release.h"
#include "unit.h"

namespace fd::inst {

namespace {

constexpr uint32_t kExtKnown = 0x2 | 0x4 | 0x40 | 0x80 | 0x100 | 0x200 | 0x2000 | 0x4000;
constexpr uint32_t kExtExtents = 0x80000, kExtInline = 0x10000000, kExtCrypt = 0x800;
constexpr uint64_t kDirMax = 4 << 20;

uint32_t le32(const uint8_t* p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

bool ext_fail(Ext4& x, const char* why)
{
    if (!x.why)
        x.why = why;
    return false;
}

bool ext_read(Ext4& x, uint64_t off, uint64_t n, std::vector<uint8_t>& out)
{
    if (off + n > x.span)
        return ext_fail(x, "a read past the partition");
    out.clear();
    return x.read(x.arg, off, n, out);
}

bool ext_block(Ext4& x, uint64_t b, std::vector<uint8_t>& out)
{
    return b < x.blocks ? ext_read(x, b * x.bs, x.bs, out) : ext_fail(x, "a block past the filesystem");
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
        for (uint32_t k = 0; k < len - blank * 32768 && (lb + k) * x.bs < out.size(); k++) {
            if (!blank && !ext_block(x, start + k, b))
                return false;
            if (!blank)
                memcpy(&out[(lb + k) * x.bs], b.data(), std::min<uint64_t>(x.bs, out.size() - (lb + k) * x.bs));
        }
    }
    return true;
}

}

std::string ext4_uuid(const uint8_t* sb)
{
    const uint8_t* u = sb + 0x68;
    bool zero = std::all_of(u, u + kUuidLen, [](uint8_t b) { return b == 0; });
    bool ones = std::all_of(u, u + kUuidLen, [](uint8_t b) { return b == 0xff; });
    return sb[0x38] != 0x53 || sb[0x39] != 0xef || zero || ones ? "" : hex(u, kUuidLen);
}

bool ext_open(Ext4& x)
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
    return true;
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
