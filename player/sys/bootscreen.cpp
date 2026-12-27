#include "bootscreen.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#include <zlib.h>

#include "../lib/md5.h"
#include "../lib/util.h"
#include "ext4.h"
#include "gpt.h"

namespace fd {

namespace {

struct Place {
    size_t at, bytes;
};

constexpr size_t kDirectAlign = 4096, kPartBytes = 8388608, kFileMax = 36864, kPictureBytes = 2764854;
constexpr uint32_t kRootInode = 2, kRegular = 0x8000, kNeedsReplay = 0x4, kExtents = 0x80000, kOddFile = 0x10000800;
constexpr uint32_t kResizeInode = 7, kWide = 0x80, kClusters = 0x200;
constexpr size_t kRawAt = 4194304, kJournalInode = 8, kBootBytes = 4194304;
constexpr const char* kFileName = "boot_orange.bmp.gz";
constexpr const char* kPictureMd5 = "aa3cec0845a97be0999451904514d850";
constexpr int kTries = 3;

static_assert(kFileMax % kDirectAlign == 0 && kRawAt + kPictureBytes <= kPartBytes);

std::string md5_of(const uint8_t* p, size_t n)
{
    Md5 m;
    m.update(p, n);
    return m.hex();
}

bool blank(const uint8_t* p, size_t n)
{
    return std::all_of(p, p + n, [](uint8_t v) { return v == 0; });
}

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
    if (!blank(gz + at.size, at.bytes - at.size) || inflateInit2(&z, 16 + MAX_WBITS) != Z_OK)
        return false;
    z.next_in = const_cast<Bytef*>(gz);
    z.avail_in = (uInt)at.size;
    z.next_out = bmp.data();
    z.avail_out = (uInt)bmp.size();
    bool ok = inflate(&z, Z_FINISH) == Z_STREAM_END && z.avail_in == 0 && z.total_out == kPictureBytes;
    inflateEnd(&z);
    return ok && md5_of(bmp.data(), kPictureBytes) == kPictureMd5;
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
    return num(j, 4) == 0x98393bc0 && blank(j + 0x1c, 4);
}

bool cut_slot(const uint8_t* slot, const uint8_t* file, size_t bytes)
{
    for (size_t at = 0; at < kFileMax; at += kSector)
        if (!blank(slot + at, kSector) && (at >= bytes || memcmp(slot + at, file + at, kSector) != 0))
            return false;
    return true;
}

void find_copy(const std::vector<uint8_t>& logo, uint64_t map, const Ext4& x, ScreenPlace& p)
{
    size_t end = (size_t)(x.blocks * x.bs);
    for (bool whole : {true, false})
        for (size_t at = kDirectAlign; at + kFileMax <= end; at += kDirectAlign) {
            const uint8_t* slot = logo.data() + at;
            if (whole ? num(slot, 3) != 0x88b1f : !p.sony)
                continue;
            if (!is_free(logo, map, x.bs, at, kFileMax) ||
                !(whole ? sony_picture(slot, p) : cut_slot(slot, logo.data() + p.file, p.bytes)))
                continue;
            p.copy = at;
            p.copied = whole;
            return;
        }
}

bool read_part(const std::string& dev, size_t bytes, std::vector<uint8_t>& out, const MiscIo& io)
{
    uint64_t have = 0;
    out.clear();
    if (dev.empty() || !block_size(dev, have, io) || have != bytes)
        return false;
    out.reserve(bytes);
    AbError e = block_scan(dev, 0, bytes, [&out](const uint8_t* p, size_t n) {
        out.insert(out.end(), p, p + n);
        return true;
    }, io);
    if (e == AbError::Ok && out.size() == bytes)
        return true;
    out.clear();
    return false;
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

class Part {
public:
    Part(const std::string& dev, const MiscIo& io) : io_(io), dev_(dev)
    {
        fd_ = dev.empty() ? -1 : io.open(dev.c_str(), O_RDWR | O_CLOEXEC | O_DSYNC | io.direct);
        if (fd_ >= 0 && flock(fd_, LOCK_EX) != 0) {
            close(fd_);
            fd_ = -1;
        }
    }
    ~Part()
    {
        if (fd_ >= 0)
            close(fd_);
    }
    Part(const Part&) = delete;
    Part& operator=(const Part&) = delete;
    bool load() { return fd_ >= 0 && read_part(dev_, kPartBytes, want, io_); }

    bool put(size_t at, const uint8_t* p, size_t n)
    {
        uint8_t* b = (uint8_t*)aligned_alloc(kDirectAlign, (n + kDirectAlign - 1) / kDirectAlign * kDirectAlign);
        if (!b)
            return false;
        memcpy(b, p, n);
        memcpy(want.data() + at, b, n);
        size_t done = 0;
        while (done < n) {
            ssize_t w = io_.write(fd_, b + done, n - done, (off_t)(at + done));
            if (w < 0 && errno == EINTR)
                continue;
            if (w <= 0)
                break;
            done += (size_t)w;
        }
        free(b);
        return done == n && io_.sync(fd_) == 0;
    }

    bool same() const
    {
        std::vector<uint8_t> have;
        return read_part(dev_, kPartBytes, have, io_) && have == want;
    }

    bool put_file(const ScreenPlace& p, const std::vector<uint8_t>& gz)
    {
        std::vector<uint8_t> file = gz;
        const std::vector<uint8_t> zero(kSector, 0);
        file.resize(p.bytes, 0);
        return put(p.file, zero.data(), kSector) && put(p.file + kSector, file.data() + kSector, p.bytes - kSector) &&
               put(p.file, file.data(), kSector) && same();
    }

    std::vector<uint8_t> want;

private:
    const MiscIo& io_;
    std::string dev_;
    int fd_ = -1;
};

std::vector<uint8_t> cut(const std::vector<uint8_t>& v, const Place& p)
{
    return {v.begin() + (long)p.at, v.begin() + (long)(p.at + p.bytes)};
}

void tell(const ScreenIo& s, const std::string& line)
{
    if (s.say)
        s.say("bootscreen " + line);
}

bool put_all(Part& part, size_t at, const std::vector<uint8_t>& bytes)
{
    for (int i = 0; i < kTries; i++) {
        part.put(at, bytes.data(), bytes.size());
        if (part.same())
            return true;
    }
    return false;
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
    return loader.size() == kPartBytes && md5_of(loader.data() + kRawAt, kPictureBytes) == kPictureMd5;
}

bool raw_both(const ScreenIo& s, const std::vector<uint8_t>& loader)
{
    std::vector<uint8_t> other;
    return raw_picture(loader) &&
           read_part(block_path("bootloader_b", s.sys_block, s.dev_dir), kPartBytes, other, s.io) && raw_picture(other);
}

ScreenEnd draw_sony(const ScreenIo& s, Part& logo, const ScreenPlace& at)
{
    const std::vector<uint8_t> sony = cut(logo.want, {at.copy, at.bytes}), zero(kSector, 0);
    for (int i = 0; i < 2; i++)
        if (logo.put_file(at, sony))
            return ScreenEnd::Done;
    bool head = logo.put(at.file, zero.data(), kSector);
    tell(s, std::string("picture not proven, its first sector ") + (head ? "zeroed" : "not written"));
    return ScreenEnd::PictureUnproven;
}

ScreenEnd fune_picture(const ScreenIo& s, Part& logo, const ScreenPlace& at, const std::vector<uint8_t>& loader)
{
    ScreenPicture p = screen_picture(logo.want, s.art, at);
    if (p == ScreenPicture::Fune) {
        tell(s, "picture fune already");
        return ScreenEnd::Done;
    }
    bool bare = p == ScreenPicture::Bare && raw_both(s, loader);
    if (p == ScreenPicture::Unlike || p == ScreenPicture::Damaged || (p == ScreenPicture::Bare && !bare)) {
        tell(s, std::string("picture refused, boot_logo reads ") + screen_picture_name(p));
        return ScreenEnd::Refused;
    }
    if (s.art.empty() || s.art.size() > at.size) {
        tell(s, "picture refused, no fune picture that fits in this image");
        return ScreenEnd::Refused;
    }
    if (at.sony) {
        std::vector<uint8_t> sony = cut(logo.want, {at.file, at.bytes});
        sony.resize(kFileMax, 0);
        if (!put_all(logo, at.copy, sony)) {
            put_all(logo, at.copy, std::vector<uint8_t>(kFileMax, 0));
            tell(s, "picture kept, the copy of Sony's did not read back");
            return ScreenEnd::Kept;
        }
    }
    if (logo.put_file(at, s.art)) {
        tell(s, "picture fune written");
        return ScreenEnd::Done;
    }
    if (bare) {
        bool head = put_all(logo, at.file, std::vector<uint8_t>(kSector, 0));
        tell(s, head ? "picture kept, the fune one did not read back" : "picture not proven, no copy of Sony's");
        return head ? ScreenEnd::Kept : ScreenEnd::PictureUnproven;
    }
    if (draw_sony(s, logo, at) != ScreenEnd::Done)
        return ScreenEnd::PictureUnproven;
    tell(s, "picture put back, the fune one did not read back");
    return ScreenEnd::Kept;
}

ScreenEnd stock_picture(const ScreenIo& s, Part& logo, const ScreenPlace& at, const std::vector<uint8_t>& loader)
{
    ScreenPicture p = screen_picture(logo.want, s.art, at);
    if (p == ScreenPicture::Sony) {
        tell(s, "picture Sony's already");
        return ScreenEnd::Done;
    }
    if (p == ScreenPicture::Bare || (p == ScreenPicture::Fune && !at.copied)) {
        if (!raw_both(s, loader)) {
            tell(s, "picture untouched, Sony's copy is gone");
            return ScreenEnd::Refused;
        }
        bool head = p == ScreenPicture::Bare || put_all(logo, at.file, std::vector<uint8_t>(kSector, 0));
        tell(s, head ? "picture Sony's from the bootloader, its copy is gone" : "picture not proven, its copy is gone");
        return head ? ScreenEnd::Done : ScreenEnd::PictureUnproven;
    }
    if (p == ScreenPicture::Unread || p == ScreenPicture::Unlike || p == ScreenPicture::Damaged) {
        tell(s, std::string("picture untouched, boot_logo reads ") + screen_picture_name(p));
        return ScreenEnd::Refused;
    }
    if (p != ScreenPicture::Copying && draw_sony(s, logo, at) != ScreenEnd::Done)
        return ScreenEnd::PictureUnproven;
    bool clear = put_all(logo, at.copy, std::vector<uint8_t>(kFileMax, 0));
    tell(s, clear ? "picture Sony's put back" : "picture Sony's put back, its copy not cleared");
    return clear ? ScreenEnd::Done : ScreenEnd::Kept;
}

ScreenEnd change(bool fune, const ScreenIo& s)
{
    Part logo(block_path("boot_logo", s.sys_block, s.dev_dir), s.io);
    std::vector<uint8_t> loader;
    ScreenPlace at;
    if (!logo.load()) {
        tell(s, "picture untouched, boot_logo not read");
        return ScreenEnd::Kept;
    }
    read_part(block_path("bootloader_a", s.sys_block, s.dev_dir), kPartBytes, loader, s.io);
    screen_place(logo.want, at);
    return fune ? fune_picture(s, logo, at, loader) : stock_picture(s, logo, at, loader);
}

}

const char* screen_picture_name(ScreenPicture p)
{
    switch (p) {
    case ScreenPicture::Unread:
        return "unread";
    case ScreenPicture::Unlike:
        return "unlike";
    case ScreenPicture::Sony:
        return "sony";
    case ScreenPicture::Copying:
        return "copying";
    case ScreenPicture::Fune:
        return "fune";
    case ScreenPicture::Partial:
        return "partial";
    case ScreenPicture::Bare:
        return "bare";
    case ScreenPicture::Damaged:
        return "damaged";
    }
    return "unread";
}

bool screen_place(const std::vector<uint8_t>& logo, ScreenPlace& out)
{
    out = ScreenPlace{};
    if (logo.size() != kPartBytes)
        return false;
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
    p.sony = sony_picture(logo.data() + p.file, p);
    find_copy(logo, map, x, p);
    out = p;
    return true;
}

ScreenPicture screen_picture(const std::vector<uint8_t>& logo, const std::vector<uint8_t>& art, const ScreenPlace& at)
{
    using P = ScreenPicture;
    if (logo.size() != kPartBytes)
        return P::Unread;
    if (!at.file || (at.sony && !at.copy))
        return P::Unlike;
    const uint8_t* file = logo.data() + at.file;
    if (at.sony)
        return blank(logo.data() + at.copy, kFileMax) ? P::Sony : P::Copying;
    if (!art.empty() && art.size() <= at.size && memcmp(file, art.data(), art.size()) == 0 &&
        blank(file + art.size(), at.bytes - art.size()))
        return P::Fune;
    return at.copied ? P::Partial : blank(file, kSector) ? P::Bare : P::Damaged;
}

std::vector<std::string> screen_facts(const ScreenIo& s)
{
    std::vector<uint8_t> logo, loader, other;
    ScreenPlace at;
    read_part(block_path("boot_logo", s.sys_block, s.dev_dir), kPartBytes, logo, s.io);
    read_part(block_path("bootloader_a", s.sys_block, s.dev_dir), kPartBytes, loader, s.io);
    read_part(block_path("bootloader_b", s.sys_block, s.dev_dir), kPartBytes, other, s.io);
    screen_place(logo, at);
    auto md5 = [](const std::vector<uint8_t>& v) {
        return v.empty() ? std::string("unread") : md5_of(v.data(), v.size());
    };
    size_t gz = at.sony ? at.file : at.copied ? at.copy : 0;
    std::string stamp = gz ? std::to_string(num(logo.data() + gz + 4, 4)) : "none";
    std::string spl = part_md5("mmcblk2boot0", kBootBytes, s);
    return {"facts boot_logo " + md5(logo) + " stamp " + stamp + " size " + std::to_string(at.size),
            "facts bootloader_a " + md5(loader) + " " + loader_stamp(loader),
            "facts bootloader_b " + md5(other) + " " + loader_stamp(other),
            "facts boot0 " + (spl.empty() ? "unread" : spl),
            std::string("facts picture ") + screen_picture_name(screen_picture(logo, s.art, at))};
}

ScreenEnd screen_fune(const ScreenIo& s) { return change(true, s); }

ScreenEnd screen_stock(const ScreenIo& s) { return change(false, s); }

ScreenEnd screen_run(bool fune, std::function<void(const std::string&)> say)
{
    constexpr const char* kLog = "/data/funeos/bootscreen.log";
    std::string log;
    ScreenIo s = screen_io();
    s.say = [&log, &say](const std::string& line) {
        log += line + "\n";
        say(line);
    };
    for (const std::string& line : screen_facts(s))
        tell(s, line);
    ScreenEnd end = fune ? screen_fune(s) : screen_stock(s);
    std::string last = std::string("bootscreen ") + (fune ? "fune" : "stock") + " end " + std::to_string((int)end);
    log += last + "\n";
    if (access("/data/funeos/.funeos-dir", F_OK) == 0 && !write_atomic(kLog, log.data(), log.size()))
        fprintf(stderr, "funeos: %s not written\n", kLog);
    say(last);
    return end;
}

ScreenIo screen_io()
{
    ScreenIo s;
    if (!read_file(kScreenArt, s.art, kFileMax))
        s.art.clear();
    return s;
}

}
