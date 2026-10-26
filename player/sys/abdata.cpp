#include "abdata.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <sys/file.h>

#include "../lib/util.h"

namespace fd {

namespace {

constexpr uint8_t kMagic[4] = {0, 'A', 'B', '0'};

uint8_t* slot_bytes(uint8_t* raw, int slot) { return raw + 8 + 4 * slot; }

bool io_all(ssize_t got, size_t n) { return got >= 0 && (size_t)got == n; }

constexpr size_t kAlign = 4096;
constexpr uint8_t kRecMagic[8] = {'F', 'N', 'U', 'P', 'D', '1', 0, 0};
constexpr const char* kResult = "funeos res=";
constexpr const char* kRecNames[kRecEntries] = {"system", "dtbo", "vbmeta", "boot"};

struct Buf {
    uint8_t* p = (uint8_t*)aligned_alloc(kAlign, kAlign);
    ~Buf() { free(p); }
};

AbError read_sector(int fd, off_t at, uint8_t* out, const MiscIo& io)
{
    Buf b;
    if (!b.p || !io_all(io.read(fd, b.p, kMiscSector, at), kMiscSector))
        return AbError::Io;
    memcpy(out, b.p, kMiscSector);
    return AbError::Ok;
}

AbError get(const std::string& dev, off_t at, uint8_t* sector, const MiscIo& io)
{
    int fd = io.open(dev.c_str(), O_RDONLY | O_CLOEXEC | io.direct);
    if (fd < 0)
        return AbError::Io;
    AbError r = read_sector(fd, at, sector, io);
    close(fd);
    return r;
}

AbError put(int fd, const std::string& dev, off_t at, const uint8_t* sector, const MiscIo& io)
{
    Buf b;
    if (!b.p)
        return AbError::Io;
    memcpy(b.p, sector, kMiscSector);
    if (!io_all(io.write(fd, b.p, kMiscSector, at), kMiscSector) || io.sync(fd) != 0)
        return AbError::Io;
    uint8_t back[kMiscSector];
    AbError r = get(dev, at, back, io);
    if (r != AbError::Ok)
        return r;
    return memcmp(back, sector, kMiscSector) == 0 ? AbError::Ok : AbError::Readback;
}

int locked(const std::string& dev, const MiscIo& io)
{
    int fd = io.open(dev.c_str(), O_RDWR | O_CLOEXEC | io.direct);
    if (fd >= 0 && flock(fd, LOCK_EX) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

uint32_t le32(const uint8_t* p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

uint64_t le64(const uint8_t* p) { return (uint64_t)le32(p) | (uint64_t)le32(p + 4) << 32; }

void put32(uint8_t* p, uint32_t v)
{
    for (int i = 0; i < 4; i++)
        p[i] = (uint8_t)(v >> (8 * i));
}

void put64(uint8_t* p, uint64_t v)
{
    put32(p, (uint32_t)v);
    put32(p + 4, (uint32_t)(v >> 32));
}

void put_text(uint8_t* p, size_t n, const std::string& s) { memcpy(p, s.data(), std::min(s.size(), n - 1)); }

bool get_text(const uint8_t* p, size_t n, std::string& out)
{
    size_t len = strnlen((const char*)p, n);
    if (len == n)
        return false;
    for (size_t i = len; i < n; i++)
        if (p[i])
            return false;
    out.assign((const char*)p, len);
    return true;
}

}

int misc_open(const char* path, int flags) { return ::open(path, flags); }

std::string read_text(const std::string& path)
{
    int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return "";
    char buf[4096];
    ssize_t n = read(fd, buf, sizeof(buf));
    close(fd);
    return n > 0 ? std::string(buf, (size_t)n) : std::string();
}

const char* ab_error_name(AbError e)
{
    switch (e) {
    case AbError::Ok:
        return "ok";
    case AbError::Io:
        return "io error";
    case AbError::Magic:
        return "bad magic";
    case AbError::Version:
        return "unsupported version";
    case AbError::Crc:
        return "bad crc";
    case AbError::Slot:
        return "no such slot";
    case AbError::Unbootable:
        return "slot unbootable";
    case AbError::Readback:
        return "read back differs";
    }
    return "unknown";
}

const char* bcb_text(BcbCommand c)
{
    switch (c) {
    case BcbCommand::Recovery:
        return "boot-recovery";
    case BcbCommand::Bootloader:
        return "bootonce-bootloader";
    case BcbCommand::Clear:
        break;
    }
    return "";
}

AbError ab_check(const uint8_t* raw)
{
    if (memcmp(raw, kMagic, sizeof(kMagic)) != 0)
        return AbError::Magic;
    if (raw[4] != kAbMajor)
        return AbError::Version;
    uint32_t want = (uint32_t)raw[28] << 24 | (uint32_t)raw[29] << 16 | (uint32_t)raw[30] << 8 | raw[31];
    return crc32(raw, kAbCrcSpan) == want ? AbError::Ok : AbError::Crc;
}

AbSlot ab_slot(const uint8_t* raw, int slot)
{
    const uint8_t* s = raw + 8 + 4 * slot;
    return {s[0], s[1], s[2], s[3]};
}

void ab_seal(uint8_t* raw)
{
    uint32_t c = crc32(raw, kAbCrcSpan);
    raw[28] = (uint8_t)(c >> 24);
    raw[29] = (uint8_t)(c >> 16);
    raw[30] = (uint8_t)(c >> 8);
    raw[31] = (uint8_t)c;
}

AbError ab_edit(uint8_t* raw, int slot, AbEdit e)
{
    if (slot != 0 && slot != 1)
        return AbError::Slot;
    AbError r = ab_check(raw);
    if (r != AbError::Ok)
        return r;
    uint8_t* s = slot_bytes(raw, slot);
    switch (e) {
    case AbEdit::Refill:
        if (s[0] == 0)
            return AbError::Unbootable;
        s[1] = kAbMaxTries;
        s[2] = 0;
        break;
    case AbEdit::Reset:
        s[0] = kAbMaxPriority;
        s[1] = kAbMaxTries;
        s[2] = 0;
        s[3] = 0;
        if (slot_bytes(raw, 1 - slot)[0] == kAbMaxPriority)
            slot_bytes(raw, 1 - slot)[0] = kAbMaxPriority - 1;
        break;
    case AbEdit::Unbootable:
        s[0] = 0;
        s[1] = 0;
        s[2] = 0;
        break;
    }
    ab_seal(raw);
    return AbError::Ok;
}

AbError ab_read(const std::string& dev, uint8_t* raw, const MiscIo& io)
{
    uint8_t s[kMiscSector];
    AbError r = get(dev, kAbOffset, s, io);
    if (r != AbError::Ok)
        return r;
    memcpy(raw, s, kAbSize);
    return ab_check(raw);
}

AbError ab_write(const std::string& dev, int slot, AbEdit e, const MiscIo& io)
{
    int fd = locked(dev, io);
    if (fd < 0)
        return AbError::Io;
    uint8_t was[kMiscSector], now[kMiscSector];
    AbError r = read_sector(fd, kAbOffset, was, io);
    if (r == AbError::Ok) {
        memcpy(now, was, kMiscSector);
        r = ab_edit(now, slot, e);
    }
    if (r == AbError::Ok && memcmp(now, was, kMiscSector) != 0)
        r = put(fd, dev, kAbOffset, now, io);
    close(fd);
    return r;
}

AbError bcb_read(const std::string& dev, std::string& out, const MiscIo& io)
{
    uint8_t s[kMiscSector];
    AbError r = get(dev, 0, s, io);
    out = r == AbError::Ok ? std::string((const char*)s, strnlen((const char*)s, kBcbCommandSize)) : std::string();
    return r;
}

AbError bcb_write(const std::string& dev, BcbCommand c, const MiscIo& io)
{
    uint8_t s[kMiscSector];
    bcb_compose(s, c);
    return sector_write(dev, s, io);
}

AbError sector_read(const std::string& dev, uint8_t* sector, const MiscIo& io) { return get(dev, 0, sector, io); }

AbError sector_write(const std::string& dev, const uint8_t* sector, const MiscIo& io)
{
    int fd = locked(dev, io);
    if (fd < 0)
        return AbError::Io;
    AbError r = put(fd, dev, 0, sector, io);
    close(fd);
    return r;
}

void bcb_compose(uint8_t* sector, BcbCommand c, const std::string& result, const UpdRecord* rec)
{
    memset(sector, 0, kMiscSector);
    put_text(sector, kBcbCommandSize, bcb_text(c));
    if (!result.empty())
        put_text(sector + kStatusAt, kStatusSize, kResult + result);
    if (rec)
        rec_encode(*rec, sector);
}

std::string bcb_result(const uint8_t* sector)
{
    std::string s((const char*)sector + kStatusAt, strnlen((const char*)sector + kStatusAt, kStatusSize));
    size_t n = strlen(kResult);
    return s.compare(0, n, kResult) == 0 ? s.substr(n) : std::string();
}

void rec_encode(const UpdRecord& r, uint8_t* sector)
{
    uint8_t* p = sector + kRecordAt;
    memset(p, 0, kRecordSize);
    memcpy(p, kRecMagic, sizeof(kRecMagic));
    p[8] = r.version;
    p[9] = (uint8_t)r.kind;
    p[10] = (uint8_t)r.state;
    p[11] = (uint8_t)r.stage;
    p[12] = r.count;
    p[13] = r.target;
    p[14] = r.source;
    p[15] = (uint8_t)kRecEntries;
    put64(p + 16, r.file_size);
    memcpy(p + 24, r.file_sha, 32);
    put64(p + 56, r.seq);
    put64(p + 64, r.floor);
    memcpy(p + 72, r.boot_before, 32);
    for (size_t i = 0; i < kRecEntries; i++) {
        uint8_t* e = p + 104 + 56 * i;
        put_text(e, kRecName, r.e[i].name);
        put64(e + 16, r.e[i].size);
        memcpy(e + 24, r.e[i].sha, 32);
    }
    put_text(p + 328, kRecFile, r.file);
    memcpy(p + 392, r.reserved, kRecReserved);
    put32(p + 444, crc32(p, 444));
}

RecRead rec_decode(const uint8_t* sector, UpdRecord& out)
{
    out = UpdRecord{};
    const uint8_t* p = sector + kRecordAt;
    if (memcmp(p, kRecMagic, sizeof(kRecMagic)) != 0 || p[8] == 0)
        return RecRead::None;
    out.version = p[8];
    if (p[8] != kRecVersion)
        return RecRead::Unknown;
    if (le32(p + 444) != crc32(p, 444))
        return RecRead::None;
    out.kind = (RecKind)p[9];
    out.state = (RecState)p[10];
    out.stage = (RecStage)p[11];
    out.count = p[12];
    out.target = p[13];
    out.source = p[14];
    out.file_size = le64(p + 16);
    memcpy(out.file_sha, p + 24, 32);
    out.seq = le64(p + 56);
    out.floor = le64(p + 64);
    memcpy(out.boot_before, p + 72, 32);
    memcpy(out.reserved, p + 392, kRecReserved);
    bool ok = (p[9] == 1 || p[9] == 2) && (p[10] == 1 || p[10] == 2) && p[11] <= 5 && p[13] <= 1 &&
              p[15] == kRecEntries && get_text(p + 328, kRecFile, out.file);
    for (size_t i = 0; ok && i < kRecEntries; i++) {
        const uint8_t* e = p + 104 + 56 * i;
        ok = get_text(e, kRecName, out.e[i].name) && out.e[i].name == kRecNames[i];
        out.e[i].size = le64(e + 16);
        memcpy(out.e[i].sha, e + 24, 32);
    }
    return ok ? RecRead::Mine : RecRead::Unknown;
}

int funeos_slot(const AbConfig& cfg)
{
    if (cfg.own < 0 || (cfg.self == SlotRole::Funeos) == (cfg.other == SlotRole::Funeos))
        return -1;
    return cfg.self == SlotRole::Funeos ? cfg.own : 1 - cfg.own;
}

bool stock_bootable(const uint8_t* raw, int slot)
{
    if ((slot != 0 && slot != 1) || ab_check(raw) != AbError::Ok)
        return false;
    AbSlot s = ab_slot(raw, slot);
    return s.priority > 0 && (s.tries > 0 || s.successful == 1) && !(s.successful == 1 && s.tries > 0);
}

int slot_of(const std::string& cmdline)
{
    const std::string key = "androidboot.slot_suffix=";
    int slot = -1;
    for (size_t at = 0; (at = cmdline.find(key, at)) != std::string::npos; at += key.size()) {
        if (at > 0 && cmdline[at - 1] != ' ')
            continue;
        size_t v = at + key.size(), end = cmdline.find_first_of(" \n", v);
        std::string s = cmdline.substr(v, end == std::string::npos ? std::string::npos : end - v);
        int got = s == "_a" ? 0 : s == "_b" ? 1 : -1;
        if (got < 0 || (slot >= 0 && got != slot))
            return -1;
        slot = got;
    }
    return slot;
}

bool ab_config(const std::string& text, const std::string& cmdline, AbConfig& out)
{
    out = AbConfig{};
    out.own = slot_of(cmdline);
    int roles = 0, selves = 0;
    for (size_t at = 0; at < text.size();) {
        size_t end = text.find('\n', at);
        std::string line = text.substr(at, end == std::string::npos ? std::string::npos : end - at);
        at = end == std::string::npos ? text.size() : end + 1;
        if (line.empty())
            continue;
        if (line == "other=stock" || line == "other=funeos") {
            out.other = line == "other=stock" ? SlotRole::Stock : SlotRole::Funeos;
            roles++;
        } else if (line == "own=stock" || line == "own=funeos") {
            out.self = line == "own=stock" ? SlotRole::Stock : SlotRole::Funeos;
            selves++;
        } else {
            return false;
        }
    }
    return out.own >= 0 && roles == 1 && selves <= 1;
}

std::string emmc_part(const std::string& part, const std::string& sys_block, const std::string& dev_dir)
{
    if (read_text(sys_block + "/mmcblk2/device/type") != "MMC\n")
        return "";
    DIR* d = opendir(sys_block.c_str());
    if (!d)
        return "";
    std::string found;
    int n = 0;
    while (dirent* e = readdir(d)) {
        if (strncmp(e->d_name, "mmcblk2p", 8) != 0)
            continue;
        std::string s = read_text(sys_block + "/" + e->d_name + "/uevent"), name;
        bool hit = false;
        for (size_t at = 0; at < s.size();) {
            size_t end = s.find('\n', at);
            std::string line = s.substr(at, end == std::string::npos ? std::string::npos : end - at);
            if (line == "PARTNAME=" + part)
                hit = true;
            else if (line.compare(0, 8, "DEVNAME=") == 0)
                name = line.substr(8);
            at = end == std::string::npos ? s.size() : end + 1;
        }
        if (hit && !name.empty() && name.find('/') == std::string::npos) {
            found = dev_dir + "/" + name;
            n++;
        }
    }
    closedir(d);
    return n == 1 ? found : "";
}

std::string misc_device(const std::string& sys_block, const std::string& dev_dir)
{
    return emmc_part("misc", sys_block, dev_dir);
}

}
