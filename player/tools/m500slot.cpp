#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <linux/fs.h>
#include <linux/reboot.h>
#include <string>
#include <string_view>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/sysmacros.h>
#include <unistd.h>
#include <vector>

#include "../board/board.h"
#include "../lib/util.h"

namespace {

static_assert(std::string_view(fd::board::kName) == "m500", "funeos-m500slot writes the M500's partition table only");

constexpr size_t kSector = 512;
constexpr size_t kHeader = 92;
constexpr uint32_t kMaxCount = 128;
constexpr uint32_t kEntry = 128;
constexpr uint64_t kReserved = kMaxCount * kEntry / kSector;
constexpr size_t kAttrByte = 48 + 6;
constexpr size_t kGuid = 16;
constexpr uint8_t kActive = 0x04;
constexpr uint8_t kSwitched = 0x3f;
constexpr uint8_t kSuccessful = 0x40;
constexpr uint8_t kUnbootable = 0x80;
constexpr uint8_t kRetry = 0x38;
constexpr uint8_t kRetryMax = 7;
constexpr char kDisk[] = "/dev/mmcblk0";
constexpr char kSysDisk[] = "/sys/class/block/mmcblk0";
constexpr char kEmmcHost[] = "/4744000.sdhci/";

constexpr uint32_t kOff = 0x77036cd4;
struct Pair {
    const char* name;
    uint32_t on, off = kOff;
};
constexpr Pair kPairs[] = {{"xbl", 0xdea0ba2c},
                           {"xbl_config", 0x5a325ae4},
                           {"multiimgoem", 0xe126a436},
                           {"rpm", 0x098df793},
                           {"tz", 0xa053aa7f},
                           {"abl", 0xbd6928a1},
                           {"hyp", 0xe1a6a689},
                           {"keymaster", 0xa11d2a7c},
                           {"cmnlib", 0x73471795},
                           {"cmnlib64", 0x8ea64893},
                           {"devcfg", 0xf65d4b16},
                           {"mdtp", 0x3878408a},
                           {"mdtpsecapp", 0xea02d680},
                           {"dsp", 0x7efe5010},
                           {"qupfw", 0x21d1219f},
                           {"vbmeta", 0x4b7a15d6},
                           {"dtbo", 0x24d0d418},
                           {"imagefv", 0x17911177},
                           {"uefisecapp", 0xbe8a7e08},
                           {"featenabler", 0x741813d2},
                           {"vendor_boot", 0x6d286a7f},
                           {"recovery", 0xd504d6db, 0x352b8083},
                           {"init_boot", 0xe5b0f3f7, 0xe5b0f3f7},
                           {"boot", 0x20117f86},
                           {"modem", 0xebd0a0a2},
                           {"bluetooth", 0x6cb747f1}};

uint32_t rd32(const uint8_t* p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

uint64_t rd64(const uint8_t* p) { return rd32(p) | (uint64_t)rd32(p + 4) << 32; }

void wr32(uint8_t* p, uint32_t v)
{
    for (int i = 0; i < 4; i++)
        p[i] = v >> (8 * i);
}

void wr64(uint8_t* p, uint64_t v)
{
    wr32(p, (uint32_t)v);
    wr32(p + 4, (uint32_t)(v >> 32));
}

enum class Got { Ok, Bad, Fail };

struct Table {
    uint64_t lba = 0;
    uint64_t entries_lba = 0;
    uint32_t count = 0;
    size_t bytes = 0;
    std::vector<uint8_t> hdr;
    std::vector<uint8_t> ent;
};

struct Disk {
    int fd = -1;
    uint64_t sectors = 0;
};

int fail(const std::string& why)
{
    fprintf(stderr, "funeos-m500slot: %s\n", why.c_str());
    return 1;
}

std::string err(const std::string& what) { return what + ": " + strerror(errno); }

bool read_at(int fd, uint64_t lba, void* buf, size_t n)
{
    uint8_t* p = (uint8_t*)buf;
    off_t at = (off_t)(lba * kSector);
    while (n) {
        ssize_t r = pread(fd, p, n, at);
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0)
            return false;
        p += r;
        at += r;
        n -= (size_t)r;
    }
    return true;
}

bool write_at(int fd, uint64_t lba, const void* buf, size_t n)
{
    const uint8_t* p = (const uint8_t*)buf;
    off_t at = (off_t)(lba * kSector);
    while (n) {
        ssize_t r = pwrite(fd, p, n, at);
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0)
            return false;
        p += r;
        at += r;
        n -= (size_t)r;
    }
    return fsync(fd) == 0;
}

uint32_t header_crc(std::vector<uint8_t> h)
{
    wr32(&h[16], 0);
    return fd::crc32(h.data(), kHeader);
}

Got load(const Disk& d, uint64_t lba, bool primary, Table& t, std::string& why)
{
    uint64_t last = d.sectors - 1;
    t.lba = lba;
    t.hdr.assign(kSector, 0);
    if (!read_at(d.fd, lba, t.hdr.data(), kSector)) {
        why = err("read header at " + std::to_string(lba));
        return Got::Fail;
    }
    const uint8_t* h = t.hdr.data();
    if (memcmp(h, "EFI PART", 8) != 0 || rd32(h + 12) != kHeader) {
        why = "no GPT header at " + std::to_string(lba);
        return Got::Bad;
    }
    if (header_crc(t.hdr) != rd32(h + 16)) {
        why = "header crc wrong at " + std::to_string(lba);
        return Got::Bad;
    }
    t.entries_lba = rd64(h + 72);
    t.count = rd32(h + 80);
    t.bytes = (size_t)t.count * kEntry;
    uint64_t esec = (t.bytes + kSector - 1) / kSector;
    if (t.count == 0 || t.count > kMaxCount || rd32(h + 84) != kEntry || rd64(h + 24) != lba ||
        rd64(h + 32) != (primary ? last : 1) || t.entries_lba != (primary ? 2 : last - kReserved)) {
        why = "header at " + std::to_string(lba) + " is not the layout this tool writes";
        return Got::Fail;
    }
    t.ent.assign(esec * kSector, 0);
    if (!read_at(d.fd, t.entries_lba, t.ent.data(), t.ent.size())) {
        why = err("read entries at " + std::to_string(t.entries_lba));
        return Got::Fail;
    }
    if (fd::crc32(t.ent.data(), t.bytes) != rd32(h + 88)) {
        why = "entries crc wrong at " + std::to_string(t.entries_lba);
        return Got::Bad;
    }
    return Got::Ok;
}

bool open_disk(bool write, Disk& d, std::string& why)
{
    d.fd = open(kDisk, (write ? O_RDWR : O_RDONLY) | O_CLOEXEC);
    struct stat st;
    if (d.fd < 0 || fstat(d.fd, &st) != 0) {
        why = err(kDisk);
        return false;
    }
    if (!S_ISBLK(st.st_mode)) {
        why = std::string(kDisk) + " is not a block device";
        return false;
    }
    char* rp = realpath(kSysDisk, nullptr);
    std::string at = rp ? rp : "";
    free(rp);
    if (at.empty()) {
        why = err(kSysDisk);
        return false;
    }
    if (at.find(kEmmcHost) == std::string::npos) {
        why = std::string(kDisk) + " is not on the eMMC host: " + at;
        return false;
    }
    unsigned ma = 0, mi = 0;
    FILE* f = fopen((std::string(kSysDisk) + "/dev").c_str(), "re");
    bool got = f && fscanf(f, "%u:%u", &ma, &mi) == 2;
    if (f)
        fclose(f);
    if (!got || major(st.st_rdev) != ma || minor(st.st_rdev) != mi) {
        why = std::string(kDisk) + " is not the node of " + kSysDisk;
        return false;
    }
    int ss = 0;
    uint64_t bytes = 0;
    if (ioctl(d.fd, BLKSSZGET, &ss) != 0 || ss != (int)kSector || ioctl(d.fd, BLKGETSIZE64, &bytes) != 0) {
        why = "sector size is not 512";
        return false;
    }
    if (flock(d.fd, LOCK_EX) != 0) {
        why = err(std::string("lock ") + kDisk);
        return false;
    }
    d.sectors = bytes / kSector;
    if (d.sectors < 100) {
        why = "disk too small";
        return false;
    }
    return true;
}

bool load_both(const Disk& d, Table& p, Table& b, std::string& why)
{
    if (load(d, 1, true, p, why) != Got::Ok || load(d, d.sectors - 1, false, b, why) != Got::Ok)
        return false;
    if (p.count != b.count || memcmp(p.ent.data(), b.ent.data(), p.bytes) != 0) {
        why = "primary and backup entries differ";
        return false;
    }
    return true;
}

bool name_is(const uint8_t* e, const std::string& want)
{
    for (size_t i = 0; i < 36; i++) {
        unsigned c = e[56 + 2 * i] | e[57 + 2 * i] << 8;
        if (i < want.size() ? c != (unsigned char)want[i] : c != 0)
            return false;
    }
    return true;
}

int find_entry(const Table& t, const std::string& name)
{
    int at = -1;
    for (uint32_t i = 0; i < t.count; i++) {
        if (name_is(&t.ent[i * kEntry], name)) {
            if (at >= 0)
                return -2;
            at = (int)i;
        }
    }
    return at;
}

std::string decode(uint8_t b)
{
    char s[96];
    snprintf(s, sizeof s, "0x%02x priority %d active %d retry %d successful %d unbootable %d", b, b & 3, b >> 2 & 1,
             b >> 3 & 7, b >> 6 & 1, b >> 7 & 1);
    return s;
}

int active_slot(const Table& t, std::string& why)
{
    int slot = -1;
    for (const Pair& r : kPairs) {
        int at[2] = {find_entry(t, std::string(r.name) + "_a"), find_entry(t, std::string(r.name) + "_b")};
        if (at[0] < 0 || at[1] < 0) {
            why = std::string(r.name) + "_a and " + r.name + "_b are not there once each";
            return -1;
        }
        const uint8_t* e[2] = {&t.ent[(size_t)at[0] * kEntry], &t.ent[(size_t)at[1] * kEntry]};
        int on = e[0][kAttrByte] & kActive ? 0 : 1;
        if (!((e[0][kAttrByte] ^ e[1][kAttrByte]) & kActive) || rd32(e[on]) != r.on || rd32(e[1 - on]) != r.off) {
            why = std::string(r.name) + "_a and " + r.name + "_b do not say which one is active";
            return -1;
        }
        if (slot >= 0 && on != slot) {
            why = std::string(r.name) + " is active in the other slot than " + kPairs[0].name;
            return -1;
        }
        slot = on;
    }
    return slot;
}

void seal(Table& t)
{
    uint8_t* h = t.hdr.data();
    wr32(h + 88, fd::crc32(t.ent.data(), t.bytes));
    wr32(h + 16, header_crc(t.hdr));
}

void rebuild(const Disk& d, const Table& from, bool primary, Table& t)
{
    uint64_t last = d.sectors - 1;
    t = from;
    t.lba = primary ? 1 : last;
    t.entries_lba = primary ? 2 : last - kReserved;
    uint8_t* h = t.hdr.data();
    wr64(h + 24, t.lba);
    wr64(h + 32, primary ? last : 1);
    wr64(h + 72, t.entries_lba);
    seal(t);
}

bool settle(const Disk& d, Table& p, Table& b, Table*& fixed, std::string& state, std::string& why)
{
    std::string pw, bw;
    Got gp = load(d, 1, true, p, pw);
    Got gb = load(d, d.sectors - 1, false, b, bw);
    fixed = nullptr;
    if (gp == Got::Fail) {
        why = pw;
        return false;
    }
    if (gb == Got::Fail) {
        why = bw;
        return false;
    }
    if (gp == Got::Bad && gb == Got::Bad) {
        why = "both tables bad: " + pw + ", " + bw;
        return false;
    }
    if (gp == Got::Bad) {
        rebuild(d, b, true, p);
        fixed = &p;
        state = "primary from backup: " + pw;
        return true;
    }
    if (gb == Got::Bad) {
        rebuild(d, p, false, b);
        fixed = &b;
        state = "backup from primary: " + bw;
        return true;
    }
    if (p.count != b.count) {
        why = "primary and backup entry counts differ";
        return false;
    }
    if (memcmp(p.ent.data(), b.ent.data(), p.bytes) == 0)
        return true;
    bool guids = false;
    for (size_t i = 0; i < p.bytes; i++) {
        if (p.ent[i] == b.ent[i] || i % kEntry == kAttrByte)
            continue;
        guids = i % kEntry < kGuid;
        if (!guids) {
            why = "primary and backup entries differ";
            return false;
        }
    }
    std::string mixed;
    if (guids && active_slot(p, mixed) < 0) {
        why = "primary and backup entries differ, " + mixed;
        return false;
    }
    Table t;
    rebuild(d, p, false, t);
    if (memcmp(t.hdr.data(), b.hdr.data(), 16) != 0 || memcmp(&t.hdr[20], &b.hdr[20], 88 - 20) != 0) {
        why = "primary and backup headers differ";
        return false;
    }
    b = t;
    fixed = &b;
    state = guids ? "backup from primary: active slots differ" : "backup from primary: attribute bytes differ";
    return true;
}

int show()
{
    Disk d;
    std::string why, state;
    if (!open_disk(false, d, why))
        return fail(why);
    Table p, b;
    Table* fixed = nullptr;
    if (!settle(d, p, b, fixed, state, why))
        return fail(why);
    if (fixed)
        printf("mark repairs %s\n", state.c_str());
    for (const char* n : {"boot_a", "boot_b"}) {
        int i = find_entry(p, n);
        if (i < 0)
            return fail(std::string(n) + (i == -2 ? " is listed twice" : " not found"));
        printf("%s %s\n", n, decode(p.ent[(size_t)i * kEntry + kAttrByte]).c_str());
    }
    int slot = active_slot(p, why);
    printf("active %s\n", slot < 0 ? why.c_str() : slot ? "b" : "a");
    close(d.fd);
    return 0;
}

bool put(const Disk& d, const Table& t)
{
    return write_at(d.fd, t.lba, t.hdr.data(), kSector) && write_at(d.fd, t.entries_lba, t.ent.data(), t.ent.size());
}

bool holds(const Disk& d, const Table& p, const Table& b, std::string& why)
{
    Table p2, b2;
    if (ioctl(d.fd, BLKFLSBUF, 0) != 0) {
        why = err("flush");
        return false;
    }
    if (!load_both(d, p2, b2, why)) {
        why = "readback: " + why;
        return false;
    }
    if (p2.ent != p.ent || p2.hdr != p.hdr || b2.ent != b.ent || b2.hdr != b.hdr) {
        why = "readback differs from what was written";
        return false;
    }
    return true;
}

int running_slot()
{
    const std::string key = "androidboot.slot_suffix = \"_", text = fd::read_small("/proc/bootconfig");
    size_t at = text.find(key);
    char c = at == std::string::npos || at + key.size() >= text.size() ? 0 : text[at + key.size()];
    return c == 'a' ? 0 : c == 'b' ? 1 : -1;
}

int change(const std::string& slot, bool write)
{
    Disk d;
    std::string why, state;
    if (!open_disk(write, d, why))
        return fail(why);
    Table p, b;
    Table* fixed = nullptr;
    if (!settle(d, p, b, fixed, state, why))
        return fail(why);
    int to = slot == "b", from = active_slot(p, why);
    if (from < 0)
        return fail(why);
    if (from == to && running_slot() == to)
        return fail("slot " + slot + " is the running one");
    if (from == to) {
        printf("active %s already\n", slot.c_str());
        close(d.fd);
        return 0;
    }
    if (running_slot() != from)
        return fail("the running slot is not the active one");
    const std::string s[2] = {"_a", "_b"};
    uint8_t boot = p.ent[(size_t)find_entry(p, "boot" + s[to]) * kEntry + kAttrByte];
    bool started = (boot & kSuccessful) && !(boot & kUnbootable);
    bool spent = (boot & (kSuccessful | kUnbootable | kRetry)) == kUnbootable;
    if (!started && !spent)
        return fail("boot" + s[to] + " " + decode(boot) + ", not a system that started");
    if (!write) {
        printf("ready boot%s %s\n", s[to].c_str(), decode(boot).c_str());
        close(d.fd);
        return 0;
    }
    if (fixed) {
        if (!write_at(d.fd, fixed->entries_lba, fixed->ent.data(), fixed->ent.size()) ||
            !write_at(d.fd, fixed->lba, fixed->hdr.data(), kSector))
            return fail(err("write"));
        if (!holds(d, p, b, why))
            return fail(why);
        printf("repaired %s\n", state.c_str());
    }
    Table was = p, got;
    for (const Pair& r : kPairs) {
        size_t n = (size_t)find_entry(p, r.name + s[to]) * kEntry, o = (size_t)find_entry(p, r.name + s[from]) * kEntry;
        for (Table* t : {&p, &b}) {
            std::vector<uint8_t> guid(&t->ent[n], &t->ent[n] + kGuid);
            memcpy(&t->ent[n], &t->ent[o], kGuid);
            memcpy(&t->ent[o], guid.data(), kGuid);
            t->ent[n + kAttrByte] = kSwitched;
            t->ent[o + kAttrByte] &= (uint8_t)~kActive;
        }
    }
    seal(p);
    seal(b);
    auto primary = [&](const Table& want) {
        if (!put(d, want)) {
            why = err("write");
            return false;
        }
        if (ioctl(d.fd, BLKFLSBUF, 0) != 0 || load(d, 1, true, got, why) != Got::Ok)
            return false;
        why = "readback differs from what was written";
        return got.ent == want.ent && got.hdr == want.hdr;
    };
    if (!primary(p)) {
        std::string first = why;
        bool undone = primary(was);
        return fail(first + (undone ? std::string(", the table holds what it held before")
                                    : ", the first table was not put back: " + why));
    }
    if (!(put(d, b) && holds(d, p, b, why)) && !(put(d, b) && holds(d, p, b, why)))
        fprintf(stderr, "funeos-m500slot: the second table is stale: %s\n", why.c_str());
    printf("active %s\n", slot.c_str());
    close(d.fd);
    return 0;
}

int mark(const std::string& slot, bool on)
{
    Disk d;
    std::string why, state;
    if (!open_disk(true, d, why))
        return fail(why);
    Table p, b;
    Table* fixed = nullptr;
    if (!settle(d, p, b, fixed, state, why))
        return fail(why);
    std::string name = "boot_" + slot;
    int i = find_entry(p, name);
    if (i < 0)
        return fail(name + (i == -2 ? " is listed twice" : " not found"));
    size_t at = (size_t)i * kEntry + kAttrByte;
    uint8_t found = p.ent[at];
    printf("found %s %s\n", name.c_str(), decode(found).c_str());
    if (found & kUnbootable)
        return fail(name + " is marked unbootable, not touched");
    if (fixed) {
        if (!write_at(d.fd, fixed->entries_lba, fixed->ent.data(), fixed->ent.size()) ||
            !write_at(d.fd, fixed->lba, fixed->hdr.data(), kSector))
            return fail(err("write"));
        if (ioctl(d.fd, BLKFLSBUF, 0) != 0)
            return fail(err("flush"));
        Table p2, b2;
        if (!load_both(d, p2, b2, why))
            return fail("readback: " + why);
        if (p2.ent != p.ent || p2.hdr != p.hdr || b2.ent != b.ent || b2.hdr != b.hdr)
            return fail("readback differs from what was written");
        printf("repaired %s\n", state.c_str());
    }
    uint8_t want = (uint8_t)((found & ~(kSuccessful | kRetry)) | kRetryMax << 3 | (on ? kSuccessful : 0));
    if (want == found) {
        printf(on ? "already successful\n" : "already not successful, retry 7\n");
        close(d.fd);
        return 0;
    }
    p.ent[at] = want;
    b.ent[at] = want;
    seal(p);
    seal(b);
    size_t sec = (size_t)i * kEntry / kSector;
    if (!write_at(d.fd, p.entries_lba + sec, &p.ent[sec * kSector], kSector) || !write_at(d.fd, p.lba, p.hdr.data(), kSector) ||
        !write_at(d.fd, b.entries_lba + sec, &b.ent[sec * kSector], kSector) || !write_at(d.fd, b.lba, b.hdr.data(), kSector))
        return fail(err("write"));
    if (ioctl(d.fd, BLKFLSBUF, 0) != 0)
        return fail(err("flush"));
    Table p2, b2;
    if (!load_both(d, p2, b2, why))
        return fail("readback: " + why);
    if (p2.ent != p.ent || p2.hdr != p.hdr || b2.hdr != b.hdr || p2.ent[at] != want)
        return fail("readback differs from what was written");
    printf("%s %s %s\n", on ? "marked" : "cleared", name.c_str(), decode(want).c_str());
    close(d.fd);
    return 0;
}

int lock()
{
    int bad = 0;
    for (const char* n : {"modemst1", "modemst2", "fsc", "fsg", "persist"}) {
        std::string p = std::string("/dev/block/by-name/") + n;
        int on = 1, ro = 0, fd = open(p.c_str(), O_RDONLY | O_CLOEXEC);
        if (fd < 0 || ioctl(fd, BLKROSET, &on) != 0 || ioctl(fd, BLKROGET, &ro) != 0 || !ro) {
            fprintf(stderr, "%s not set read only: %s\n", n, strerror(errno));
            bad = 1;
        }
        if (fd >= 0)
            close(fd);
    }
    return bad;
}

int restart(const char* to)
{
    sync();
    syscall(SYS_reboot, LINUX_REBOOT_MAGIC1, LINUX_REBOOT_MAGIC2, LINUX_REBOOT_CMD_RESTART2, to);
    fprintf(stderr, "restart to %s: %s\n", to, strerror(errno));
    return 1;
}

int usage()
{
    fprintf(stderr, "usage: funeos-m500slot show\n"
                    "       funeos-m500slot lock\n"
                    "       funeos-m500slot restart REASON\n"
                    "       funeos-m500slot mark a|b\n"
                    "       funeos-m500slot clear a|b\n"
                    "       funeos-m500slot ready a|b\n"
                    "       funeos-m500slot switch a|b\n"
                    "lock: the modem's partitions and persist set read only until the next restart\n"
                    "restart: at once, with REASON for the bootloader\n"
                    "show: boot_a and boot_b attribute bytes, after 'mark repairs ...' when a GPT copy needs a repair\n"
                    "mark: the successful bit and retry 7 set in both GPT copies, after 'repaired ...' when one\n"
                    "      needed a repair\n"
                    "clear: the successful bit cleared and the retry count set to 7 the same way, so the next boots\n"
                    "       spend retries until a mark\n"
                    "ready: exit 0 when a switch to that slot can be written, nothing is written\n"
                    "switch: that slot made the active one for the next start, in both GPT copies\n");
    return 2;
}

}

int main(int argc, char** argv)
{
    setvbuf(stdout, nullptr, _IOLBF, 0);
    if (argc == 2 && !strcmp(argv[1], "show"))
        return show();
    if (argc == 2 && !strcmp(argv[1], "lock"))
        return lock();
    if (argc == 3 && !strcmp(argv[1], "restart") && *argv[2])
        return restart(argv[2]);
    bool ab = argc == 3 && (!strcmp(argv[2], "a") || !strcmp(argv[2], "b"));
    if (ab && !strcmp(argv[1], "mark"))
        return mark(argv[2], true);
    if (ab && (!strcmp(argv[1], "ready") || !strcmp(argv[1], "switch")))
        return change(argv[2], !strcmp(argv[1], "switch"));
    if (ab && !strcmp(argv[1], "clear"))
        return mark(argv[2], false);
    return usage();
}
