#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <linux/dm-ioctl.h>
#include <string>
#include <string_view>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>
#include <vector>

#include "../board/board.h"
#include "../lib/util.h"
#include "../sig/sig.h"

namespace {

static_assert(std::string_view(fd::board::kName) == "m500", "funeos-m500vendor reads the M500's super partition only");

constexpr char kSuper[] = "/dev/block/by-name/super";
constexpr char kControl[] = "/dev/mapper/control";
constexpr char kDmName[] = "funeos-m500vendor";
constexpr char kAcdb[] = "etc/acdbdata/bengal_idp";
constexpr const char* kAcdbFiles[] = {"IDP_acdb_cal.acdb", "IDP_workspaceFileXml.qwsp"};
constexpr off_t kFileCap = 64 << 20;
constexpr uint64_t kReserved = 4096;
constexpr uint64_t kGeometrySize = 4096;
constexpr uint32_t kGeometryMagic = 0x616c4467;
constexpr uint32_t kGeometryBytes = 52;
constexpr uint32_t kHeaderMagic = 0x414c5030;
constexpr uint16_t kMajor = 10;
constexpr uint16_t kMinorWide = 2;
constexpr uint32_t kHeaderNarrow = 128;
constexpr uint32_t kHeaderWide = 256;
constexpr uint32_t kPartitionBytes = 52;
constexpr uint32_t kExtentBytes = 24;
constexpr uint32_t kDeviceBytes = 64;
constexpr size_t kNameBytes = 36;
constexpr uint32_t kLinear = 0;
constexpr uint64_t kSector = 512;

uint16_t rd16(const uint8_t* p) { return (uint16_t)(p[0] | p[1] << 8); }

uint32_t rd32(const uint8_t* p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

uint64_t rd64(const uint8_t* p) { return rd32(p) | (uint64_t)rd32(p + 4) << 32; }

std::string_view name_at(const uint8_t* p) { return {(const char*)p, strnlen((const char*)p, kNameBytes)}; }

int fail(const std::string& why)
{
    fprintf(stderr, "funeos-m500vendor: %s\n", why.c_str());
    return 1;
}

std::string err(const std::string& what) { return what + ": " + strerror(errno); }

bool read_at(int fd, uint64_t at, void* buf, size_t n)
{
    uint8_t* p = (uint8_t*)buf;
    while (n) {
        ssize_t r = pread(fd, p, n, (off_t)at);
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0)
            return false;
        p += r;
        at += (uint64_t)r;
        n -= (size_t)r;
    }
    return true;
}

bool sum_ok(std::vector<uint8_t> b, size_t sum_at, size_t n)
{
    uint8_t want[32], got[32];
    memcpy(want, &b[sum_at], sizeof want);
    memset(&b[sum_at], 0, sizeof want);
    fd::sig::sha256(b.data(), n, got);
    return !memcmp(want, got, sizeof got);
}

struct Geometry {
    uint32_t max_size = 0;
    uint32_t slots = 0;
};

bool geometry(int fd, uint64_t at, Geometry& g, std::string& why)
{
    std::vector<uint8_t> b(kGeometryBytes);
    if (!read_at(fd, at, b.data(), b.size())) {
        why = err("read the LP geometry at " + std::to_string(at));
        return false;
    }
    if (rd32(&b[0]) != kGeometryMagic || rd32(&b[4]) != kGeometryBytes) {
        why = "no LP geometry at " + std::to_string(at);
        return false;
    }
    if (!sum_ok(b, 8, kGeometryBytes)) {
        why = "LP geometry checksum wrong at " + std::to_string(at);
        return false;
    }
    g.max_size = rd32(&b[40]);
    g.slots = rd32(&b[44]);
    if (g.max_size < kHeaderNarrow || g.max_size % kSector || g.slots == 0) {
        why = "LP geometry sizes out of range at " + std::to_string(at);
        return false;
    }
    return true;
}

struct Table {
    uint32_t offset = 0;
    uint32_t count = 0;
    uint32_t size = 0;
};

struct Metadata {
    std::vector<uint8_t> tables;
    Table parts;
    Table extents;
    Table devices;
};

Table table_at(const uint8_t* p) { return {rd32(p), rd32(p + 4), rd32(p + 8)}; }

bool fits(const Table& t, uint32_t entry, size_t total)
{
    return t.size == entry && (uint64_t)t.offset + (uint64_t)t.count * entry <= total;
}

bool metadata(int fd, uint64_t at, const Geometry& g, Metadata& m, std::string& why)
{
    std::string where = " at " + std::to_string(at);
    std::vector<uint8_t> h(kHeaderNarrow);
    if (!read_at(fd, at, h.data(), h.size())) {
        why = err("read the LP header" + where);
        return false;
    }
    uint32_t hs = rd16(&h[6]) >= kMinorWide ? kHeaderWide : kHeaderNarrow;
    if (rd32(&h[0]) != kHeaderMagic || rd16(&h[4]) != kMajor || rd32(&h[8]) != hs || hs > g.max_size) {
        why = "no LP header" + where;
        return false;
    }
    h.resize(hs);
    if (hs > kHeaderNarrow && !read_at(fd, at + kHeaderNarrow, &h[kHeaderNarrow], hs - kHeaderNarrow)) {
        why = err("read the LP header" + where);
        return false;
    }
    if (!sum_ok(h, 12, hs)) {
        why = "LP header checksum wrong" + where;
        return false;
    }
    uint32_t ts = rd32(&h[44]);
    if (ts == 0 || ts > g.max_size - hs) {
        why = "LP tables size out of range" + where;
        return false;
    }
    m.tables.assign(ts, 0);
    if (!read_at(fd, at + hs, m.tables.data(), ts)) {
        why = err("read the LP tables" + where);
        return false;
    }
    uint8_t got[32];
    fd::sig::sha256(m.tables.data(), ts, got);
    if (memcmp(got, &h[48], sizeof got)) {
        why = "LP tables checksum wrong" + where;
        return false;
    }
    m.parts = table_at(&h[80]);
    m.extents = table_at(&h[92]);
    m.devices = table_at(&h[116]);
    if (!fits(m.parts, kPartitionBytes, ts) || !fits(m.extents, kExtentBytes, ts) || !fits(m.devices, kDeviceBytes, ts) ||
        m.devices.count == 0) {
        why = "LP table bounds wrong" + where;
        return false;
    }
    return true;
}

bool load(int fd, uint32_t slot, Metadata& m, std::string& why)
{
    Geometry g;
    std::string w1, w2;
    if (!geometry(fd, kReserved, g, w1) && !geometry(fd, kReserved + kGeometrySize, g, w2)) {
        why = w1 + "; " + w2;
        return false;
    }
    if (slot >= g.slots) {
        why = "the LP metadata holds " + std::to_string(g.slots) + " slots, not slot " + std::to_string(slot);
        return false;
    }
    uint64_t first = kReserved + 2 * kGeometrySize;
    if (metadata(fd, first + (uint64_t)g.max_size * slot, g, m, w1))
        return true;
    if (metadata(fd, first + (uint64_t)g.max_size * (g.slots + slot), g, m, w2))
        return true;
    why = w1 + "; " + w2;
    return false;
}

struct Extent {
    uint64_t sectors = 0;
    uint64_t start = 0;
};

bool extents_of(const Metadata& m, const std::string& name, uint64_t super_sectors, std::vector<Extent>& out,
                std::string& why)
{
    const uint8_t* t = m.tables.data();
    if (name_at(t + m.devices.offset + 24) != "super") {
        why = "LP block device 0 is not super";
        return false;
    }
    for (uint32_t i = 0; i < m.parts.count; i++) {
        const uint8_t* p = t + m.parts.offset + (size_t)i * kPartitionBytes;
        if (name_at(p) != name)
            continue;
        uint32_t first = rd32(p + 40), n = rd32(p + 44);
        if (n == 0 || first > m.extents.count || n > m.extents.count - first) {
            why = name + " has its extents out of range";
            return false;
        }
        for (uint32_t j = 0; j < n; j++) {
            const uint8_t* e = t + m.extents.offset + (size_t)(first + j) * kExtentBytes;
            uint64_t sectors = rd64(e), start = rd64(e + 12);
            if (rd32(e + 8) != kLinear || rd32(e + 20) != 0 || sectors == 0 || start > super_sectors ||
                sectors > super_sectors - start) {
                why = name + " extent " + std::to_string(j) + " is not a linear range of super";
                return false;
            }
            out.push_back({sectors, start});
        }
        return true;
    }
    why = "no " + name + " in the LP metadata";
    return false;
}

std::vector<uint64_t> dm_buf(size_t extra)
{
    std::vector<uint64_t> b((sizeof(dm_ioctl) + extra + 7) / 8, 0);
    auto* io = (dm_ioctl*)b.data();
    io->version[0] = DM_VERSION_MAJOR;
    io->data_size = (uint32_t)(b.size() * 8);
    io->data_start = sizeof(dm_ioctl);
    snprintf(io->name, sizeof io->name, "%s", kDmName);
    return b;
}

bool dm_call(int ctl, unsigned long req, std::vector<uint64_t>& b) { return ioctl(ctl, req, b.data()) == 0; }

bool dm_remove(int ctl)
{
    auto b = dm_buf(0);
    return dm_call(ctl, DM_DEV_REMOVE, b);
}

bool dm_create(int ctl, dev_t& dev, std::string& why)
{
    auto b = dm_buf(0);
    if (!dm_call(ctl, DM_DEV_CREATE, b)) {
        if (errno != EBUSY) {
            why = err(std::string("create ") + kDmName);
            return false;
        }
        if (!dm_remove(ctl)) {
            why = err(std::string("remove the ") + kDmName + " device an earlier run left");
            return false;
        }
        b = dm_buf(0);
        if (!dm_call(ctl, DM_DEV_CREATE, b)) {
            why = err(std::string("create ") + kDmName);
            return false;
        }
    }
    dev = (dev_t)((dm_ioctl*)b.data())->dev;
    return true;
}

size_t spec_len(const std::string& params) { return sizeof(dm_target_spec) + ((params.size() + 1 + 7) & ~(size_t)7); }

bool dm_load(int ctl, const std::vector<Extent>& ex, dev_t super, std::string& why)
{
    std::vector<std::string> params;
    size_t extra = 0;
    for (const auto& e : ex) {
        params.push_back(std::to_string(major(super)) + ":" + std::to_string(minor(super)) + " " + std::to_string(e.start));
        extra += spec_len(params.back());
    }
    auto b = dm_buf(extra);
    auto* io = (dm_ioctl*)b.data();
    io->target_count = (uint32_t)ex.size();
    io->flags = DM_READONLY_FLAG;
    uint8_t* at = (uint8_t*)b.data() + sizeof(dm_ioctl);
    uint64_t sector = 0;
    for (size_t i = 0; i < ex.size(); i++) {
        auto* sp = (dm_target_spec*)at;
        size_t len = spec_len(params[i]);
        sp->sector_start = sector;
        sp->length = ex[i].sectors;
        sp->next = (uint32_t)len;
        snprintf(sp->target_type, sizeof sp->target_type, "linear");
        memcpy(at + sizeof(dm_target_spec), params[i].c_str(), params[i].size() + 1);
        at += len;
        sector += ex[i].sectors;
    }
    if (!dm_call(ctl, DM_TABLE_LOAD, b)) {
        why = err(std::string("load the ") + kDmName + " table");
        return false;
    }
    auto r = dm_buf(0);
    if (!dm_call(ctl, DM_DEV_SUSPEND, r)) {
        why = err(std::string("resume ") + kDmName);
        return false;
    }
    return true;
}

struct Stage {
    int ctl = -1;
    bool dm = false;
    std::string dir;
    std::string node;
    std::string mnt;
    bool made_node = false;
    bool made_mnt = false;
    bool mounted = false;
};

bool undo(Stage& s)
{
    bool ok = true;
    if (s.mounted && umount(s.mnt.c_str()) != 0) {
        fail(err("unmount " + s.mnt) + ", so the work dir and the device stay");
        return false;
    }
    if (s.made_mnt && rmdir(s.mnt.c_str()) != 0)
        ok = !fail(err("remove " + s.mnt));
    if (s.made_node && unlink(s.node.c_str()) != 0)
        ok = !fail(err("remove " + s.node));
    if (!s.dir.empty() && rmdir(s.dir.c_str()) != 0)
        ok = !fail(err("remove " + s.dir));
    if (s.dm && !dm_remove(s.ctl))
        ok = !fail(err(std::string("remove ") + kDmName));
    if (s.ctl >= 0)
        close(s.ctl);
    return ok;
}

bool copy_one(const std::string& from, const std::string& to, const char*& said, off_t& size, std::string& why)
{
    struct stat st;
    if (stat(from.c_str(), &st) != 0) {
        why = err(from);
        return false;
    }
    if (!S_ISREG(st.st_mode) || st.st_size > kFileCap) {
        why = from + " is not a regular file of at most 64 MiB";
        return false;
    }
    size = st.st_size;
    std::vector<uint8_t> src, old;
    if (!fd::read_file(from, src, (size_t)kFileCap)) {
        why = err("read " + from);
        return false;
    }
    if (fd::read_file(to, old, (size_t)kFileCap) && old == src) {
        said = "same";
        return true;
    }
    if (!fd::write_atomic(to, src.data(), src.size(), "", 0600, fd::WriteForm::Synced)) {
        why = err("write " + to);
        return false;
    }
    said = "copied";
    return true;
}

int acdb(const char* slot, const std::string& dest)
{
    std::string name = std::string("vendor_") + slot;
    int sfd = open(kSuper, O_RDONLY | O_CLOEXEC);
    if (sfd < 0)
        return fail(err(kSuper));
    struct stat st;
    off_t end = lseek(sfd, 0, SEEK_END);
    if (fstat(sfd, &st) != 0 || !S_ISBLK(st.st_mode) || end <= 0) {
        close(sfd);
        return fail(std::string(kSuper) + " is not a readable block device");
    }
    Metadata m;
    std::vector<Extent> ex;
    std::string why;
    bool got = load(sfd, slot[0] == 'a' ? 0 : 1, m, why) && extents_of(m, name, (uint64_t)end / kSector, ex, why);
    close(sfd);
    if (!got)
        return fail(why);
    uint64_t total = 0;
    for (const auto& e : ex)
        total += e.sectors;
    printf("%s %llu sectors in %zu extents\n", name.c_str(), (unsigned long long)total, ex.size());
    if (!fd::mkdirs(dest, 0700))
        return fail(err("make " + dest));
    Stage s;
    s.ctl = open(kControl, O_RDWR | O_CLOEXEC);
    if (s.ctl < 0)
        return fail(err(kControl));
    dev_t dev = 0;
    if (!dm_create(s.ctl, dev, why)) {
        undo(s);
        return fail(why);
    }
    s.dm = true;
    if (!dm_load(s.ctl, ex, st.st_rdev, why)) {
        undo(s);
        return fail(why);
    }
    char tmpl[] = "/tmp/funeos-m500vendor.XXXXXX";
    if (!mkdtemp(tmpl)) {
        why = err("make a work dir under /tmp");
        undo(s);
        return fail(why);
    }
    s.dir = tmpl;
    s.node = s.dir + "/dev";
    s.mnt = s.dir + "/m";
    if (mknod(s.node.c_str(), S_IFBLK | 0600, dev) != 0) {
        why = err("make " + s.node);
        undo(s);
        return fail(why);
    }
    s.made_node = true;
    if (mkdir(s.mnt.c_str(), 0700) != 0) {
        why = err("make " + s.mnt);
        undo(s);
        return fail(why);
    }
    s.made_mnt = true;
    if (mount(s.node.c_str(), s.mnt.c_str(), "ext4", MS_RDONLY | MS_NODEV | MS_NOSUID | MS_NOEXEC, "noload") != 0) {
        why = err("mount " + name + " ext4 read only");
        undo(s);
        return fail(why);
    }
    s.mounted = true;
    bool ok = true;
    for (const char* f : kAcdbFiles) {
        const char* said = nullptr;
        off_t size = 0;
        if (!copy_one(s.mnt + "/" + kAcdb + "/" + f, dest + "/" + f, said, size, why)) {
            ok = !fail(why);
            break;
        }
        printf("%s %s %lld bytes\n", said, f, (long long)size);
    }
    if (!undo(s))
        return 1;
    return ok ? 0 : 1;
}

int usage()
{
    fprintf(stderr, "usage: funeos-m500vendor acdb a|b DIR\n"
                    "acdb: the slot's vendor partition from super, mapped read only for the copy, gives\n"
                    "      %s/%s and %s into DIR, each rewritten only when its bytes differ\n",
            kAcdb, kAcdbFiles[0], kAcdbFiles[1]);
    return 2;
}

}

int main(int argc, char** argv)
{
    setvbuf(stdout, nullptr, _IOLBF, 0);
    if (argc == 4 && !strcmp(argv[1], "acdb") && (!strcmp(argv[2], "a") || !strcmp(argv[2], "b")) && argv[3][0] == '/')
        return acdb(argv[2], argv[3]);
    return usage();
}
