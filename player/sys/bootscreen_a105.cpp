#include <algorithm>
#include <cstring>
#include <zlib.h>

#include "../lib/util.h"
#include "bootscreen.h"
#include "ext4.h"
#include "gpt.h"

namespace fd {

namespace {

constexpr size_t kDirectAlign = 4096, kPartBytes = 8388608, kFileMax = 36864, kPictureBytes = 2764854;
constexpr uint32_t kRootInode = 2, kRegular = 0x8000, kNeedsReplay = 0x4, kExtents = 0x80000, kOddFile = 0x10000800;
constexpr uint32_t kResizeInode = 7, kWide = 0x80, kClusters = 0x200;
constexpr size_t kRawAt = 4194304, kJournalInode = 8, kBootBytes = 4194304;
constexpr const char* kFileName = "boot_orange.bmp.gz";
constexpr const char* kPictureMd5 = "aa3cec0845a97be0999451904514d850";

static_assert(kFileMax % kDirectAlign == 0 && kRawAt + kPictureBytes <= kPartBytes);

uint32_t num(const uint8_t* p, int n)
{
    uint32_t v = 0;
    for (int i = n; i-- > 0;)
        v = v << 8 | p[i];
    return v;
}

bool sony_picture(const uint8_t* gz, const ScreenPlace& at)
{
    std::vector<uint8_t> bmp(kPictureBytes + 1);
    z_stream z{};
    if (!screen_blank(gz + at.size, at.bytes - at.size) || inflateInit2(&z, 16 + MAX_WBITS) != Z_OK)
        return false;
    z.next_in = const_cast<Bytef*>(gz);
    z.avail_in = (uInt)at.size;
    z.next_out = bmp.data();
    z.avail_out = (uInt)bmp.size();
    bool ok = inflate(&z, Z_FINISH) == Z_STREAM_END && z.avail_in == 0 && z.total_out == kPictureBytes;
    inflateEnd(&z);
    return ok && screen_md5(bmp.data(), kPictureBytes) == kPictureMd5;
}

bool is_free(const std::vector<uint8_t>& logo, uint64_t map, uint32_t bs, size_t at, size_t bytes)
{
    for (uint64_t b = at / bs; b < (at + bytes + bs - 1) / bs; b++)
        if (logo[map + b / 8] >> (b % 8) & 1)
            return false;
    return true;
}

bool own_blocks(Ext4& x, uint32_t file, uint64_t first, uint64_t n)
{
    std::vector<uint8_t> ino;
    for (uint32_t id = 1; id <= x.inodes; id++) {
        if (id == file)
            continue;
        if (!ext_inode(x, id, ino))
            return false;
        const uint8_t* e = ino.data() + 0x28;
        if (!num(ino.data(), 2) || !num(ino.data() + 0x1a, 2) || id == kResizeInode)
            continue;
        if (!(num(ino.data() + 0x20, 4) & kExtents))
            return false;
        uint32_t runs = num(e + 2, 2);
        if (num(e, 2) != 0xf30a || num(e + 6, 2) || runs > 4)
            return false;
        for (uint32_t i = 1; i <= runs; i++) {
            uint64_t at = num(e + 12 * i + 8, 4), len = num(e + 12 * i + 4, 2);
            if (at < first + n && first < at + len)
                return false;
        }
    }
    return true;
}

bool clean(Ext4& x, const uint8_t* super)
{
    std::vector<uint8_t> ino;
    if (num(super + 0x3a, 2) != 1 || x.incompat & kNeedsReplay)
        return false;
    if (!(num(super + 0x5c, 4) & 4))
        return true;
    if (num(super + 0xe0, 4) != kJournalInode || !ext_inode(x, kJournalInode, ino) ||
        !(num(ino.data() + 0x20, 4) & kExtents))
        return false;
    const uint8_t* e = ino.data() + 0x28;
    uint64_t at = (uint64_t)num(e + 20, 4) * x.bs;
    if (num(e, 2) != 0xf30a || num(e + 6, 2) || num(e + 12, 4) || !at || at + kSector > x.blocks * x.bs)
        return false;
    const uint8_t* j = (const uint8_t*)x.arg + at;
    return num(j, 4) == 0x98393bc0 && screen_blank(j + 0x1c, 4);
}

void find_copy(const std::vector<uint8_t>& logo, uint64_t map, const Ext4& x, ScreenPlace& p)
{
    size_t end = (size_t)(x.blocks * x.bs);
    for (bool whole : {true, false})
        for (size_t at = kDirectAlign; at + kFileMax <= end; at += kDirectAlign) {
            const uint8_t* slot = logo.data() + at;
            if (whole ? num(slot, 3) != 0x88b1f : !p.stock)
                continue;
            if (!is_free(logo, map, x.bs, at, kFileMax) ||
                !(whole ? sony_picture(slot, p) : screen_cut_slot(slot, logo.data() + p.file, p.bytes, kFileMax)))
                continue;
            p.copy = at;
            p.copied = whole;
            return;
        }
}

std::string part_md5(const std::string& name, uint64_t bytes, const ScreenIo& s)
{
    std::string dev = block_path(name, s.sys_block, s.dev_dir), hex;
    uint64_t have = 0;
    if (dev.empty() || !block_size(dev, have, s.io) || have != bytes ||
        block_md5(dev, 0, bytes, hex, -1, s.io) != AbError::Ok)
        return "";
    return hex;
}

std::string loader_stamp(const std::vector<uint8_t>& loader)
{
    static const char key[] = "U-Boot 2";
    for (auto at = loader.begin();; ++at) {
        at = std::search(at, loader.end(), key, key + sizeof key - 1);
        auto end = std::find_if(at, loader.end(), [](uint8_t c) { return c < 0x20 || c > 0x7e; });
        std::string line(at, end - at > 90 ? at + 90 : end);
        if (at == loader.end() || line.find('(') != std::string::npos)
            return line;
    }
}

bool raw_picture(const std::vector<uint8_t>& loader)
{
    return loader.size() == kPartBytes && screen_md5(loader.data() + kRawAt, kPictureBytes) == kPictureMd5;
}

bool raw_both(const ScreenIo& s)
{
    std::vector<uint8_t> loader, other;
    return screen_read(block_path("bootloader_a", s.sys_block, s.dev_dir), kPartBytes, loader, s.io) &&
           raw_picture(loader) &&
           screen_read(block_path("bootloader_b", s.sys_block, s.dev_dir), kPartBytes, other, s.io) && raw_picture(other);
}

bool place(const std::vector<uint8_t>& logo, ScreenPlace& out)
{
    auto read = [](void* arg, uint64_t off, uint64_t n, std::vector<uint8_t>& to) {
        const uint8_t* p = (const uint8_t*)arg + off;
        to.assign(p, p + n);
        return true;
    };
    Ext4 x{read, const_cast<uint8_t*>(logo.data()), logo.size()};
    uint32_t id = 0;
    std::vector<uint8_t> ino;
    const uint8_t* super = logo.data() + 1024;
    if (!ext_open(x, false) || (x.bs != 2048 && x.bs != 4096) || x.first || x.incompat & kWide ||
        num(super + 0x64, 4) & kClusters || x.blocks > num(super + 0x20, 4) || x.blocks > (uint64_t)x.bs * 8 ||
        x.inodes > x.ipg || !clean(x, super))
        return false;
    const uint8_t* group = logo.data() + x.bs;
    uint64_t map = (uint64_t)num(group, 4) * x.bs;
    uint64_t meta = num(group + 8, 4) + ((uint64_t)x.inodes * x.isz + x.bs - 1) / x.bs;
    if (!map || map + x.bs > x.blocks * x.bs || num(group + 0x12, 2) & 2)
        return false;
    if (!ext_find(x, kRootInode, kFileName, id) || !id || !ext_inode(x, id, ino) ||
        !ext_kind(x, ino, kRegular, "no file"))
        return false;
    const uint8_t* e = ino.data() + 0x28;
    uint32_t flags = num(ino.data() + 0x20, 4);
    uint64_t size = num(ino.data() + 4, 4), start = num(e + 20, 4), n = (size + x.bs - 1) / x.bs;
    bool one_run = num(e, 2) == 0xf30a && num(e + 2, 2) == 1 && !num(e + 6, 2) && !num(e + 12, 4) &&
                   !num(e + 18, 2) && num(e + 16, 2) == n;
    if (!(flags & kExtents) || flags & kOddFile || num(ino.data() + 0x6c, 4) || !one_run || size <= kSector ||
        size > kFileMax || start < meta || start + n > x.blocks || !own_blocks(x, id, start, n))
        return false;
    ScreenPlace p;
    p.file = (size_t)(start * x.bs), p.size = (size_t)size, p.bytes = (size_t)(n * x.bs);
    if (p.file % kDirectAlign || p.bytes % kDirectAlign || p.bytes > kFileMax)
        return false;
    p.stock = sony_picture(logo.data() + p.file, p);
    find_copy(logo, map, x, p);
    out = p;
    return true;
}

std::vector<uint8_t> art()
{
    std::vector<uint8_t> gz;
    if (!read_file(kScreenArt, gz, kFileMax))
        gz.clear();
    return gz;
}

std::vector<std::string> facts(const ScreenIo& s, const std::vector<uint8_t>& logo, const ScreenPlace& at)
{
    std::vector<uint8_t> loader, other;
    screen_read(block_path("bootloader_a", s.sys_block, s.dev_dir), kPartBytes, loader, s.io);
    screen_read(block_path("bootloader_b", s.sys_block, s.dev_dir), kPartBytes, other, s.io);
    auto md5 = [](const std::vector<uint8_t>& v) {
        return v.empty() ? std::string("unread") : screen_md5(v.data(), v.size());
    };
    size_t gz = at.stock ? at.file : at.copied ? at.copy : 0;
    std::string stamp = gz ? std::to_string(num(logo.data() + gz + 4, 4)) : "none";
    std::string spl = part_md5("mmcblk2boot0", kBootBytes, s);
    return {"facts boot_logo " + md5(logo) + " stamp " + stamp + " size " + std::to_string(at.size),
            "facts bootloader_a " + md5(loader) + " " + loader_stamp(loader),
            "facts bootloader_b " + md5(other) + " " + loader_stamp(other),
            "facts boot0 " + (spl.empty() ? "unread" : spl)};
}

std::string node(const ScreenIo& s) { return block_path("boot_logo", s.sys_block, s.dev_dir); }

}

const ScreenBoard kScreenBoard = {"boot_logo", "sony", "Sony's", "/data/funeos", kPartBytes, kFileMax, ScreenOrder::HeadLast,
                                  node, place, raw_both, art, facts};

}
