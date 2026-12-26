#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <iterator>
#include <linux/dm-ioctl.h>
#include <linux/qrtr.h>
#include <poll.h>
#include <string>
#include <string_view>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <time.h>
#include <unistd.h>
#include <vector>

#include "../board/board.h"
#include "../gfx/m500libs.h"
#include "../lib/util.h"
#include "../sig/sig.h"

namespace {

static_assert(std::string_view(fd::board::kName) == "m500", "funeos-m500vendor reads the M500's super partition only");

constexpr bool libs_match()
{
    if (std::size(fd::kM500Libs) != std::size(fd::board::kGlLibs))
        return false;
    for (size_t i = 0; i < std::size(fd::kM500Libs); i++)
        if (std::string_view(fd::kM500Libs[i].name) != fd::board::kGlLibs[i])
            return false;
    return true;
}

static_assert(libs_match(), "every GPU library the helper loads is on the checked list, in its order");

constexpr char kSuper[] = "/dev/block/by-name/super";
constexpr char kControl[] = "/dev/mapper/control";
constexpr char kPlayerVendor[] = "/vendor";
constexpr int kUnknown = 3;
constexpr char kAcdb[] = "etc/acdbdata/bengal_idp";
constexpr const char* kAcdbFiles[] = {"IDP_acdb_cal.acdb", "IDP_workspaceFileXml.qwsp"};
constexpr const char* kWifiMods[] = {"wlan_firmware_service", "cnss_prealloc", "icnss2", "cnss_nl", "cfg80211", "qca_cld3_wlan"};
constexpr off_t kFileCap = 64 << 20;
constexpr uint32_t kWlanService = 0x45;
constexpr uint32_t kModemNode = 0;
constexpr uint16_t kNotifyMsg = 0x20, kReadyMsg = 0x21, kAboutMsg = 0x24, kBoardMsg = 0x25, kCalMsg = 0x26, kMemoryMsg = 0x2b;
constexpr uint64_t kReadyBit = 2, kMemoryBit = 4;
constexpr uint16_t kMalformed = 1;
constexpr size_t kMsgHead = 7, kBoardPart = 6144;
constexpr off_t kBoardCap = 256 << 10;
constexpr uint32_t kClientId = 0x444d4f4e, kNoBoard = 0xff;
constexpr int kWholeMs = 20000, kAnswerMs = 5000, kDeadS = 60;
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

std::vector<uint64_t> dm_buf(const char* name, size_t extra)
{
    std::vector<uint64_t> b((sizeof(dm_ioctl) + extra + 7) / 8, 0);
    auto* io = (dm_ioctl*)b.data();
    io->version[0] = DM_VERSION_MAJOR;
    io->data_size = (uint32_t)(b.size() * 8);
    io->data_start = sizeof(dm_ioctl);
    snprintf(io->name, sizeof io->name, "%s", name);
    return b;
}

bool dm_call(int ctl, unsigned long req, std::vector<uint64_t>& b) { return ioctl(ctl, req, b.data()) == 0; }

bool dm_remove(int ctl, const char* name)
{
    auto b = dm_buf(name, 0);
    return dm_call(ctl, DM_DEV_REMOVE, b);
}

bool dm_create(int ctl, const char* name, dev_t& dev, std::string& why)
{
    auto b = dm_buf(name, 0);
    if (!dm_call(ctl, DM_DEV_CREATE, b)) {
        if (errno != EBUSY) {
            why = err(std::string("create ") + name);
            return false;
        }
        if (!dm_remove(ctl, name)) {
            why = err(std::string("remove the ") + name + " device an earlier run left");
            return false;
        }
        b = dm_buf(name, 0);
        if (!dm_call(ctl, DM_DEV_CREATE, b)) {
            why = err(std::string("create ") + name);
            return false;
        }
    }
    dev = (dev_t)((dm_ioctl*)b.data())->dev;
    return true;
}

size_t spec_len(const std::string& params) { return sizeof(dm_target_spec) + ((params.size() + 1 + 7) & ~(size_t)7); }

bool dm_load(int ctl, const char* name, const std::vector<Extent>& ex, dev_t super, std::string& why)
{
    std::vector<std::string> params;
    size_t extra = 0;
    for (const auto& e : ex) {
        params.push_back(std::to_string(major(super)) + ":" + std::to_string(minor(super)) + " " + std::to_string(e.start));
        extra += spec_len(params.back());
    }
    auto b = dm_buf(name, extra);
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
        why = err(std::string("load the ") + name + " table");
        return false;
    }
    auto r = dm_buf(name, 0);
    if (!dm_call(ctl, DM_DEV_SUSPEND, r)) {
        why = err(std::string("resume ") + name);
        return false;
    }
    return true;
}

struct Stage {
    const char* name = "";
    int ctl = -1;
    bool dm = false;
    std::string dir;
    std::string node;
    std::string mnt;
    bool made_node = false;
    bool made_mnt = false;
    bool mounted = false;
};

bool leave(Stage& s)
{
    bool ok = true;
    if (s.made_mnt && rmdir(s.mnt.c_str()) != 0)
        ok = !fail(err("remove " + s.mnt));
    if (s.made_node && unlink(s.node.c_str()) != 0)
        ok = !fail(err("remove " + s.node));
    if (!s.dir.empty() && rmdir(s.dir.c_str()) != 0)
        ok = !fail(err("remove " + s.dir));
    if (s.dm && !dm_remove(s.ctl, s.name))
        ok = !fail(err(std::string("remove ") + s.name));
    if (s.ctl >= 0)
        close(s.ctl);
    s.ctl = -1;
    return ok;
}

bool undo(Stage& s)
{
    if (s.mounted && umount(s.mnt.c_str()) != 0) {
        fail(err("unmount " + s.mnt) + ", so the work dir and the device stay");
        return false;
    }
    s.mounted = false;
    return leave(s);
}

bool keep(Stage& s)
{
    s.dm = false;
    return leave(s);
}

bool stage_up(Stage& s, const char* name, const std::string& part, char slot, const std::string& at, unsigned long flags,
           std::string& why)
{
    s.name = name;
    int sfd = open(kSuper, O_RDONLY | O_CLOEXEC);
    if (sfd < 0) {
        why = err(kSuper);
        return false;
    }
    struct stat st;
    off_t end = lseek(sfd, 0, SEEK_END);
    if (fstat(sfd, &st) != 0 || !S_ISBLK(st.st_mode) || end <= 0) {
        close(sfd);
        why = std::string(kSuper) + " is not a readable block device";
        return false;
    }
    Metadata m;
    std::vector<Extent> ex;
    bool got = load(sfd, slot == 'a' ? 0 : 1, m, why) && extents_of(m, part, (uint64_t)end / kSector, ex, why);
    close(sfd);
    if (!got)
        return false;
    uint64_t total = 0;
    for (const auto& e : ex)
        total += e.sectors;
    printf("%s %llu sectors in %zu extents\n", part.c_str(), (unsigned long long)total, ex.size());
    s.ctl = open(kControl, O_RDWR | O_CLOEXEC);
    if (s.ctl < 0) {
        why = err(kControl);
        return false;
    }
    dev_t dev = 0;
    if (!dm_create(s.ctl, name, dev, why))
        return false;
    s.dm = true;
    if (!dm_load(s.ctl, name, ex, st.st_rdev, why))
        return false;
    char tmpl[] = "/tmp/funeos-m500vendor.XXXXXX";
    if (!mkdtemp(tmpl)) {
        why = err("make a work dir under /tmp");
        return false;
    }
    s.dir = tmpl;
    s.node = s.dir + "/dev";
    if (mknod(s.node.c_str(), S_IFBLK | 0600, dev) != 0) {
        why = err("make " + s.node);
        return false;
    }
    s.made_node = true;
    s.mnt = at;
    if (at.empty()) {
        s.mnt = s.dir + "/m";
        if (mkdir(s.mnt.c_str(), 0700) != 0) {
            why = err("make " + s.mnt);
            return false;
        }
        s.made_mnt = true;
    }
    if (mount(s.node.c_str(), s.mnt.c_str(), "ext4", MS_RDONLY | MS_NODEV | MS_NOSUID | flags, "noload") != 0) {
        why = err("mount " + part + " ext4 read only");
        return false;
    }
    s.mounted = true;
    return true;
}

bool copy_one(const std::string& from, const std::string& to, mode_t mode, const char*& said, off_t& size,
              std::string& why)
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
    if (!fd::write_atomic(to, src.data(), src.size(), "", mode, fd::WriteForm::Synced)) {
        why = err("write " + to);
        return false;
    }
    said = "copied";
    return true;
}

int copy_out(char slot, const std::string& part, const std::string& sub, const std::vector<std::string>& files,
             const std::string& dest)
{
    if (!fd::mkdirs(dest, 0700))
        return fail(err("make " + dest));
    Stage s;
    std::string why;
    if (!stage_up(s, "funeos-m500vendor", part + slot, slot, "", MS_NOEXEC, why)) {
        undo(s);
        return fail(why);
    }
    bool ok = true;
    for (const auto& f : files) {
        const char* said = nullptr;
        off_t size = 0;
        if (!copy_one(s.mnt + "/" + sub + "/" + f, dest + "/" + f, 0600, said, size, why)) {
            ok = !fail(why);
            break;
        }
        printf("%s %s %lld bytes\n", said, f.c_str(), (long long)size);
    }
    if (!undo(s))
        return 1;
    return ok ? 0 : 1;
}

int acdb(char slot, const std::string& dest)
{
    return copy_out(slot, "vendor_", kAcdb, {std::begin(kAcdbFiles), std::end(kAcdbFiles)}, dest);
}

int wifi(char slot, const std::string& dest)
{
    std::vector<std::string> files;
    for (const char* m : kWifiMods)
        files.push_back(std::string(m) + ".ko");
    return copy_out(slot, "vendor_dlkm_", "lib/modules", files, dest);
}

using Bytes = std::vector<uint8_t>;

int64_t mono_ms()
{
    timespec t{};
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

void add(Bytes& b, uint8_t type, const void* p, uint16_t n)
{
    size_t at = b.size();
    b.resize(at + 3 + n);
    b[at] = type;
    memcpy(&b[at + 1], &n, 2);
    if (n)
        memcpy(&b[at + 3], p, n);
}

bool whole(const Bytes& b)
{
    size_t at = 0;
    while (at < b.size()) {
        uint16_t n = 0;
        if (b.size() - at < 3)
            return false;
        memcpy(&n, &b[at + 1], 2);
        if (b.size() - at - 3 < n)
            return false;
        at += 3 + (size_t)n;
    }
    return true;
}

bool field(const Bytes& b, uint8_t type, void* out, size_t want)
{
    for (size_t at = 0; at < b.size();) {
        uint16_t n = 0;
        memcpy(&n, &b[at + 1], 2);
        if (b[at] == type) {
            if (n != want)
                return false;
            memcpy(out, &b[at + 3], want);
            return true;
        }
        at += 3 + (size_t)n;
    }
    return false;
}

struct Wlan {
    int fd = -1;
    sockaddr_qrtr to{};
    uint16_t txn = 0;
    int64_t until = 0;
    bool ready = false, memory = false;
    std::string why;
    ~Wlan()
    {
        if (fd >= 0)
            close(fd);
    }
};

int take(Wlan& w, int64_t until, Bytes& b, sockaddr_qrtr& from)
{
    for (;;) {
        int64_t left = until - mono_ms();
        pollfd p{w.fd, POLLIN, 0};
        int r = left > 0 ? poll(&p, 1, (int)left) : 0;
        if (r == 0)
            return 0;
        if (r < 0 && errno == EINTR)
            continue;
        b.resize(16384);
        socklen_t n = sizeof from;
        from = {};
        ssize_t got = r < 0 ? -1 : recvfrom(w.fd, b.data(), b.size(), MSG_DONTWAIT, (sockaddr*)&from, &n);
        if (got < 0 && (errno == EINTR || errno == EAGAIN))
            continue;
        if (got < 0) {
            w.why = err("read from the modem");
            return -1;
        }
        if (n != sizeof from || from.sq_family != AF_QIPCRTR)
            continue;
        b.resize((size_t)got);
        return 1;
    }
}

bool reach(Wlan& w)
{
    w.fd = socket(AF_QIPCRTR, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    sockaddr_qrtr own{};
    socklen_t n = sizeof own;
    if (w.fd < 0 || getsockname(w.fd, (sockaddr*)&own, &n) != 0 || own.sq_family != AF_QIPCRTR) {
        w.why = err("modem socket");
        return false;
    }
    qrtr_ctrl_pkt c{};
    c.cmd = QRTR_TYPE_NEW_LOOKUP;
    c.server.service = kWlanService;
    own.sq_port = QRTR_PORT_CTRL;
    if (sendto(w.fd, &c, sizeof c, 0, (const sockaddr*)&own, sizeof own) != (ssize_t)sizeof c) {
        w.why = err("service lookup");
        return false;
    }
    Bytes b;
    sockaddr_qrtr from{};
    int r;
    while ((r = take(w, w.until, b, from)) > 0) {
        if (from.sq_port != QRTR_PORT_CTRL || from.sq_node != own.sq_node || b.size() < sizeof c)
            continue;
        memcpy(&c, b.data(), sizeof c);
        if (c.cmd != QRTR_TYPE_NEW_SERVER || c.server.service != kWlanService || c.server.node != kModemNode)
            continue;
        w.to.sq_family = AF_QIPCRTR;
        w.to.sq_node = c.server.node;
        w.to.sq_port = c.server.port;
        return true;
    }
    if (r == 0)
        w.why = "the modem offers no wi-fi service";
    return false;
}

int step(Wlan& w, int64_t until, uint16_t id, uint16_t txn, Bytes& body)
{
    for (;;) {
        Bytes b;
        sockaddr_qrtr from{};
        int r = take(w, until, b, from);
        if (r <= 0)
            return r;
        if (from.sq_node != w.to.sq_node || from.sq_port != w.to.sq_port || b.size() < kMsgHead)
            continue;
        uint16_t t = 0, m = 0, n = 0;
        memcpy(&t, &b[1], 2);
        memcpy(&m, &b[3], 2);
        memcpy(&n, &b[5], 2);
        uint8_t kind = b[0];
        b.erase(b.begin(), b.begin() + kMsgHead);
        if (n != b.size() || !whole(b))
            continue;
        if (kind == 4) {
            w.ready |= m == kReadyMsg;
            w.memory |= m == kMemoryMsg;
            if (!id)
                return 1;
        } else if (kind == 2 && id && m == id && t == txn) {
            body = std::move(b);
            return 1;
        }
    }
}

bool ask(Wlan& w, uint16_t id, const Bytes& body, Bytes& out, const char* what, uint16_t passed = 0)
{
    Bytes b(kMsgHead);
    uint16_t txn = ++w.txn, n = (uint16_t)body.size(), res[2] = {1, 0};
    memcpy(&b[1], &txn, 2);
    memcpy(&b[3], &id, 2);
    memcpy(&b[5], &n, 2);
    b.insert(b.end(), body.begin(), body.end());
    if (sendto(w.fd, b.data(), b.size(), 0, (const sockaddr*)&w.to, sizeof w.to) != (ssize_t)b.size()) {
        w.why = err(what);
        return false;
    }
    int r = step(w, std::min(w.until, mono_ms() + kAnswerMs), id, txn, out);
    if (r <= 0) {
        w.why = r ? w.why : std::string(what) + ": no answer";
        return false;
    }
    if (!field(out, 2, res, sizeof res)) {
        w.why = std::string(what) + ": an answer with no result";
        return false;
    }
    if (res[0] && !(passed && res[1] == passed)) {
        w.why = std::string(what) + ": refused, error " + std::to_string(res[1]);
        return false;
    }
    if (res[0])
        printf("%s: error %u, passed over\n", what, res[1]);
    return true;
}

bool heard(Wlan& w, const bool& flag, const char* what)
{
    Bytes none;
    int r = 1;
    while (!flag && (r = step(w, w.until, 0, 0, none)) > 0)
        ;
    if (!flag && r == 0)
        w.why = std::string("the wi-fi firmware ") + what;
    return flag;
}

std::string board_name(uint32_t id)
{
    char b[24];
    if (id == kNoBoard)
        return "bdwlan.bin";
    snprintf(b, sizeof b, id < 0xff ? "bdwlan.b%02x" : "bdwlan.%03x", id);
    return b;
}

bool board_file(const std::string& path, Bytes& b, std::string& why)
{
    int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    struct stat st{};
    bool ok = fd >= 0 && fstat(fd, &st) == 0;
    if (!ok)
        why = err(path);
    else if (!S_ISREG(st.st_mode) || st.st_size <= 0 || st.st_size > kBoardCap)
        ok = false, why = path + ": " + std::to_string((long long)st.st_size) + " bytes, not a board file";
    if (ok) {
        b.resize((size_t)st.st_size);
        ok = read_at(fd, 0, b.data(), b.size());
        why = ok ? "" : err(path);
    }
    if (fd >= 0)
        close(fd);
    return ok;
}

bool board_id(Wlan& w, uint32_t& id)
{
    Bytes a;
    if (!ask(w, kAboutMsg, {}, a, "about the chip"))
        return false;
    bool named = false, read = field(a, 0x11, &id, sizeof id);
    printf("the modem's answer has");
    for (size_t at = 0; at < a.size();) {
        uint16_t n = 0;
        memcpy(&n, &a[at + 1], 2);
        named |= a[at] == 0x11;
        printf(" %02x:%u", a[at], n);
        at += 3 + (size_t)n;
    }
    printf("\n");
    if (named && !read) {
        w.why = "the modem's board number is not 4 bytes long";
        return false;
    }
    if (named) {
        printf("board 0x%x\n", id);
    } else {
        id = kNoBoard;
        printf("no board number, the general file\n");
    }
    return true;
}

int board(const std::string& dir)
{
    alarm(kDeadS);
    Wlan w;
    Bytes q, a, f;
    uint8_t one = 1, none = 0;
    uint64_t state = 0;
    uint32_t id = 0;
    w.until = mono_ms() + kWholeMs;
    if (!reach(w))
        return fail(w.why);
    if (dir.empty())
        return board_id(w, id) ? 0 : fail(w.why);
    add(q, 0x10, &one, 1);
    add(q, 0x13, &one, 1);
    add(q, 0x15, &kClientId, 4);
    if (!ask(w, kNotifyMsg, q, a, "notices"))
        return fail(w.why);
    field(a, 0x10, &state, sizeof state);
    if (state & kReadyBit) {
        printf("the wi-fi firmware is ready already\n");
        return 0;
    }
    w.memory |= (state & kMemoryBit) != 0;
    if (!heard(w, w.memory, "has no memory yet") || !board_id(w, id))
        return fail(w.why);
    std::string name = board_name(id), why;
    size_t dot = name.find('.');
    for (char c : {'s', 't', 'u'})
        if (access((dir + "/" + name.substr(0, dot) + c + name.substr(dot)).c_str(), F_OK) == 0)
            return fail(name + " is there for more than one chip maker");
    if (!board_file(dir + "/" + name, f, why))
        return fail(why);
    uint32_t total = (uint32_t)f.size(), part = 0, file = 0;
    for (size_t at = 0; at < f.size(); part++) {
        uint16_t n = (uint16_t)std::min(kBoardPart, f.size() - at);
        uint8_t end = at + n == f.size();
        Bytes d(2 + (size_t)n);
        memcpy(d.data(), &n, 2);
        memcpy(&d[2], &f[at], n);
        q.clear();
        add(q, 0x01, &one, 1);
        add(q, 0x10, &file, 4);
        add(q, 0x11, &total, 4);
        add(q, 0x12, &part, 4);
        add(q, 0x13, d.data(), (uint16_t)d.size());
        add(q, 0x14, &end, 1);
        add(q, 0x15, &none, 1);
        if (!ask(w, kBoardMsg, q, a, "board file", end ? kMalformed : 0))
            return fail(w.why);
        at += n;
    }
    printf("%s sent, %u bytes in %u parts\n", name.c_str(), total, part);
    q.clear();
    add(q, 0x01, &none, 1);
    if (!ask(w, kCalMsg, q, a, "calibration report"))
        return fail(w.why);
    int64_t t0 = mono_ms();
    if (!heard(w, w.ready, "did not get ready"))
        return fail(w.why);
    printf("the wi-fi firmware is ready after %lld ms\n", (long long)(mono_ms() - t0));
    return 0;
}

std::string hex_sum(const std::string& path)
{
    std::vector<uint8_t> b;
    struct stat st;
    if (lstat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode) || st.st_size > kFileCap ||
        !fd::read_file(path, b, (size_t)kFileCap))
        return "";
    uint8_t sum[32];
    fd::sig::sha256(b.data(), b.size(), sum);
    std::string out;
    char two[3];
    for (uint8_t v : sum) {
        snprintf(two, sizeof two, "%02x", v);
        out += two;
    }
    return out;
}

std::string hiby_version(const std::string& vendor)
{
    constexpr std::string_view key = "\nro.vendor.build.version.incremental=";
    std::vector<uint8_t> b;
    if (!fd::read_file(vendor + "/build.prop", b, (size_t)1 << 20))
        return "";
    std::string t = "\n" + std::string(b.begin(), b.end());
    size_t at = t.find(key);
    if (at == std::string::npos)
        return "";
    at += key.size();
    return t.substr(at, t.find_first_of("\r\n", at) - at);
}

struct Gpu {
    Stage vendor;
    Stage system;
};

std::string lib_path(const Gpu& g, const fd::M500Lib& l)
{
    return (l.system ? g.system.mnt + "/system/lib64/" : g.vendor.mnt + "/lib64/") + l.name;
}

bool drop(Gpu& g)
{
    bool a = undo(g.system), b = undo(g.vendor);
    return a && b;
}

int gpu_open(Gpu& g, char slot, const char* vname, const char* sname, const std::string& at)
{
    std::string why;
    if (!stage_up(g.vendor, vname, std::string("vendor_") + slot, slot, at, at.empty() ? (unsigned long)MS_NOEXEC : 0ul, why) ||
        !stage_up(g.system, sname, std::string("system_") + slot, slot, "", MS_NOEXEC, why)) {
        drop(g);
        return fail(why);
    }
    std::string version = hiby_version(g.vendor.mnt);
    if (version.empty())
        version = "with no version in its vendor build.prop";
    auto known = [&](const std::string& path, const char* name, const char* want) {
        std::string sum = hex_sum(path);
        if (sum == want)
            return true;
        fail("HiBy firmware " + version + " is not supported: its " + name + " is " +
             (sum.empty() ? "missing or unreadable" : "another file, sha256 " + sum));
        return false;
    };
    bool ok = true;
    for (const auto& l : fd::kM500Libs)
        ok = ok && known(lib_path(g, l), l.name, l.sha256);
    for (const auto& f : fd::kM500Firmware)
        ok = ok && known(g.vendor.mnt + "/firmware/" + f.name, f.name, f.sha256);
    if (!ok) {
        drop(g);
        return kUnknown;
    }
    printf("HiBy firmware %s: its %zu GPU libraries and %zu GPU firmware files are known\n", version.c_str(),
           std::size(fd::kM500Libs), std::size(fd::kM500Firmware));
    return 0;
}

int check(char slot)
{
    Gpu g;
    int rc = gpu_open(g, slot, "funeos-m500check", "funeos-m500checksys", "");
    if (rc)
        return rc;
    return drop(g) ? 0 : 1;
}

int gl(char slot, const std::string& vendor, const std::string& libs)
{
    Gpu g;
    int rc = gpu_open(g, slot, "funeos-m500gl", "funeos-m500glsys", vendor);
    if (rc)
        return rc;
    std::string why;
    bool ok = fd::mkdirs(libs + "/egl", 0755);
    if (!ok)
        why = err("make " + libs + "/egl");
    for (const auto& l : fd::kM500Libs) {
        if (!ok)
            break;
        std::string to = libs + "/" + l.name;
        if (l.system) {
            const char* said = nullptr;
            off_t size = 0;
            ok = copy_one(lib_path(g, l), to, 0644, said, size, why);
            continue;
        }
        unlink(to.c_str());
        ok = symlink((std::string(kPlayerVendor) + "/lib64/" + l.name).c_str(), to.c_str()) == 0;
        if (!ok)
            why = err("link " + to);
    }
    if (!ok) {
        drop(g);
        return fail(why);
    }
    undo(g.system);
    keep(g.vendor);
    return 0;
}

constexpr unsigned kKlogSets = 3, kKlogParts = 4;
constexpr size_t kKlogPart = 256 * 1024, kKlogHeld = 64 * 1024;
constexpr int64_t kKlogEvery = 1000, kKlogUrgent = 100;

struct Klog {
    std::string dir, boot, held;
    unsigned part = 0;
    int fd = -1;
    size_t at = 0;
};

std::string klog_path(const Klog& k, unsigned set, unsigned slot)
{
    return k.dir + "/klog" + std::to_string(set) + "." + std::to_string(slot);
}

bool klog_put(int fd, const char* p, size_t n, off_t at)
{
    while (n) {
        ssize_t w = pwrite(fd, p, n, at);
        if (w < 0 && errno == EINTR)
            continue;
        if (w <= 0)
            return false;
        p += w;
        n -= (size_t)w;
        at += w;
    }
    return true;
}

bool klog_next(Klog& k)
{
    if (k.fd >= 0)
        close(k.fd);
    k.part++;
    std::string head = "klog boot " + k.boot + " part " + std::to_string(k.part) + "\n";
    std::string fill = head + std::string(kKlogPart - head.size(), '\n');
    k.fd = open(klog_path(k, 0, k.part % kKlogParts).c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC,
                0600);
    k.at = head.size();
    return k.fd >= 0 && klog_put(k.fd, fill.data(), fill.size(), 0) && fsync(k.fd) == 0;
}

bool klog_flush(Klog& k)
{
    size_t from = 0;
    while (from < k.held.size()) {
        size_t n = k.held.size() - from, room = kKlogPart - k.at;
        if (n > room) {
            size_t cut = room ? k.held.rfind('\n', from + room - 1) : std::string::npos;
            n = cut == std::string::npos || cut < from ? 0 : cut + 1 - from;
        }
        if (n && !klog_put(k.fd, k.held.data() + from, n, (off_t)k.at))
            return false;
        k.at += n;
        from += n;
        if (from < k.held.size() && (fdatasync(k.fd) != 0 || !klog_next(k)))
            return false;
    }
    k.held.clear();
    return fdatasync(k.fd) == 0;
}

bool klog_line(const char* rec, std::string& out)
{
    unsigned pri = 0;
    unsigned long long us = 0;
    const char* text = strchr(rec, ';');
    if (!text || sscanf(rec, "%u,%*[^,],%llu", &pri, &us) != 2)
        return false;
    text++;
    std::string_view line(text, strcspn(text, "\n"));
    if (line.find("irq_count)-") != line.npos)
        return false;
    char head[64];
    snprintf(head, sizeof head, "<%u>[%5llu.%06llu] ", pri, us / 1000000, us % 1000000);
    out.append(head).append(line).append("\n");
    return (pri & 7) <= 2;
}

void klog_sets(Klog& k)
{
    bool any = false;
    for (unsigned i = 0; i < kKlogParts; i++) {
        char head[128] = "", boot[64] = "";
        unsigned part = 0;
        int fd = open(klog_path(k, 0, i).c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
        if (fd < 0)
            continue;
        any = true;
        ssize_t n = read(fd, head, sizeof head - 1);
        close(fd);
        if (n > 0 && sscanf(head, "klog boot %63s part %u", boot, &part) == 2 && k.boot == boot)
            k.part = std::max(k.part, part);
    }
    if (!any || k.part)
        return;
    for (unsigned set = kKlogSets - 1; set > 0; set--)
        for (unsigned i = 0; i < kKlogParts; i++) {
            unlink(klog_path(k, set, i).c_str());
            rename(klog_path(k, set - 1, i).c_str(), klog_path(k, set, i).c_str());
        }
}

int64_t klog_ms()
{
    timespec t{};
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

int klog(const char* dir, const char* flag, const char* lock)
{
    int lk = open(lock, O_RDWR | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (lk < 0)
        return fail(err("open " + std::string(lock)));
    if (flock(lk, LOCK_EX | LOCK_NB) != 0)
        return 0;
    Klog k;
    k.dir = dir;
    k.boot = fd::read_small("/proc/sys/kernel/random/boot_id");
    k.boot.resize(std::min(k.boot.size(), k.boot.find_first_of(" \n")));
    if (k.boot.empty())
        return fail("klog: no boot id");
    klog_sets(k);
    int in = open("/dev/kmsg", O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (in < 0)
        return fail(err("open /dev/kmsg"));
    if (k.part)
        lseek(in, 0, SEEK_END);
    if (!klog_next(k))
        return fail(err("write " + klog_path(k, 0, k.part % kKlogParts)));
    int64_t last = klog_ms() - kKlogEvery;
    bool urgent = false;
    char rec[8193];
    while (access(flag, F_OK) == 0) {
        int64_t due = last + (urgent ? kKlogUrgent : kKlogEvery) - klog_ms();
        pollfd p{in, POLLIN, 0};
        if (poll(&p, 1, k.held.empty() ? -1 : (int)std::max<int64_t>(due, 0)) < 0 && errno != EINTR)
            return fail(err("poll /dev/kmsg"));
        while (k.held.size() < kKlogHeld) {
            ssize_t n = read(in, rec, sizeof rec - 1);
            if (n > 0) {
                rec[n] = 0;
                urgent |= klog_line(rec, k.held);
            } else if (n < 0 && errno == EPIPE) {
                k.held += "klog: lines lost here\n";
            } else if (n < 0 && errno == EINTR) {
                continue;
            } else if (n < 0 && errno == EAGAIN) {
                break;
            } else {
                return fail(err("read /dev/kmsg"));
            }
        }
        int64_t now = klog_ms();
        if (k.held.empty() || (k.held.size() < kKlogHeld && now - last < (urgent ? kKlogUrgent : kKlogEvery)))
            continue;
        if (!klog_flush(k))
            return fail(err("write " + klog_path(k, 0, k.part % kKlogParts)));
        last = now;
        urgent = false;
    }
    klog_flush(k);
    return 0;
}

int usage()
{
    fprintf(stderr, "usage: funeos-m500vendor acdb a|b DIR\n"
                    "       funeos-m500vendor wifi a|b DIR\n"
                    "       funeos-m500vendor gl a|b VENDOR LIBS\n"
                    "       funeos-m500vendor check a|b\n"
                    "       funeos-m500vendor board [DIR]\n"
                    "       funeos-m500vendor klog DIR FLAG LOCK\n"
                    "acdb:  the slot's vendor partition from super, mapped read only for the copy, gives\n"
                    "       %s/%s and %s into DIR, each rewritten only when its bytes differ\n"
                    "wifi:  the same from the slot's vendor_dlkm partition, its Wi-Fi modules\n"
                    "gl:    mounts the slot's vendor partition read only at VENDOR, where the player sees it as %s,\n"
                    "       and fills LIBS with the GPU libraries, once each one is a known file\n"
                    "check: reads the same libraries and leaves nothing behind\n"
                    "board: names the Wi-Fi board the modem reports; with DIR, sends the modem that board's file from DIR\n"
                    "       and waits until its Wi-Fi firmware is ready\n"
                    "klog:  keeps the kernel log in DIR while the file FLAG exists, one at a time by LOCK\n"
                    "gl and check end 3 on a HiBy firmware whose libraries are not known\n",
            kAcdb, kAcdbFiles[0], kAcdbFiles[1], kPlayerVendor);
    return 2;
}

}

int main(int argc, char** argv)
{
    setvbuf(stdout, nullptr, _IOLBF, 0);
    std::string_view verb = argc > 1 ? argv[1] : "", slot = argc > 2 ? argv[2] : "";
    if (verb == "board" && (argc == 2 || (argc == 3 && argv[2][0] == '/')))
        return board(argc == 3 ? argv[2] : "");
    if (verb == "klog" && argc == 5 && argv[2][0] == '/' && argv[3][0] == '/' && argv[4][0] == '/')
        return klog(argv[2], argv[3], argv[4]);
    if (slot != "a" && slot != "b")
        return usage();
    if (verb == "acdb" && argc == 4 && argv[3][0] == '/')
        return acdb(slot[0], argv[3]);
    if (verb == "wifi" && argc == 4 && argv[3][0] == '/')
        return wifi(slot[0], argv[3]);
    if (verb == "gl" && argc == 5 && argv[3][0] == '/' && argv[4][0] == '/')
        return gl(slot[0], argv[3], argv[4]);
    if (verb == "check" && argc == 3)
        return check(slot[0]);
    return usage();
}
