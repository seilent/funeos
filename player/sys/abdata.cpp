#include "abdata.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <linux/fs.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/stat.h>

#include "../lib/instwords.h"
#include "../lib/md5.h"
#include "../lib/util.h"
#include "avb.h"
#include "fwlist.h"

namespace fd {

namespace {

constexpr uint8_t kMagic[4] = {0, 'A', 'B', '0'};

uint8_t* slot_bytes(uint8_t* raw, int slot) { return raw + 8 + 4 * slot; }

bool io_all(ssize_t got, size_t n) { return got >= 0 && (size_t)got == n; }

constexpr size_t kAlign = 4096;
constexpr const char* kResult = "funeos res=";
constexpr const char* kWhy = "funeos why=";
constexpr bool kRk = board::kUpdateKind == board::UpdateKind::RkRec;
static_assert(!kRk || board::kEmmcDisk[0] != '\0', "a board with an rkrec update names its emmc disk");
constexpr const char* kDisk = *board::kEmmcDisk ? board::kEmmcDisk : "mmcblk2";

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

constexpr uint64_t kDiskSector = 512;

struct Chunk {
    uint8_t* p = (uint8_t*)aligned_alloc(kAlign, kCopyChunk);
    ~Chunk() { free(p); }
};

bool read_all(int fd, uint8_t* buf, size_t want, size_t need, off_t at, const MiscIo& io)
{
    size_t done = 0;
    while (done < want) {
        ssize_t r = io.read(fd, buf + done, want - done, at + (off_t)done);
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0)
            break;
        done += (size_t)r;
    }
    return done >= need;
}

bool write_all(int fd, const uint8_t* buf, size_t n, off_t at, const MiscIo& io)
{
    for (size_t done = 0; done < n;) {
        ssize_t w = io.write(fd, buf + done, n - done, at + (off_t)done);
        if (w < 0 && errno == EINTR)
            continue;
        if (w <= 0)
            return false;
        done += (size_t)w;
    }
    return true;
}

bool put_out(int fd, const uint8_t* buf, size_t n)
{
    for (size_t done = 0; done < n;) {
        ssize_t w = ::write(fd, buf + done, n - done);
        if (w < 0 && errno == EINTR)
            continue;
        if (w <= 0)
            return false;
        done += (size_t)w;
    }
    return true;
}

}

AbError scan(int fd, uint64_t at, uint64_t bytes, const MiscIo& io,
             const std::function<bool(const uint8_t*, size_t)>& fn)
{
    Chunk b;
    if (!b.p || at % kDiskSector)
        return AbError::Io;
    for (uint64_t done = 0; done < bytes;) {
        size_t n = (size_t)std::min<uint64_t>(kCopyChunk, bytes - done);
        size_t want = (size_t)((n + kDiskSector - 1) / kDiskSector * kDiskSector);
        if (!read_all(fd, b.p, want, n, (off_t)(at + done), io) || !fn(b.p, n))
            return AbError::Io;
        done += n;
    }
    return AbError::Ok;
}

namespace {

struct CopyPair {
    std::string kind, src, dst, src_name, row_md5, full;
    std::string version;
    uint64_t row_bytes = 0, size = 0;
};

enum class CopyEnd { Copied, Differs, Io, Stopped };

bool halted(const StockCopyIo& c) { return c.stop && *c.stop; }

CopyEnd copy_once(const CopyPair& p, const StockCopyIo& c)
{
    const MiscIo& io = c.io;
    int in = io.open(p.src.c_str(), O_RDONLY | O_CLOEXEC | io.direct);
    int out = io.open(p.dst.c_str(), O_RDWR | O_CLOEXEC | O_DSYNC | io.direct);
    Chunk b;
    Buf h;
    bool head = false;
    auto zero = [&] {
        memset(h.p, 0, kCopyHead);
        return write_all(out, h.p, kDiskSector, 0, io) &&
               write_all(out, h.p + kDiskSector, kCopyHead - kDiskSector, (off_t)kDiskSector, io);
    };
    auto run = [&]() -> CopyEnd {
        if (in < 0 || out < 0 || !b.p || !h.p || flock(out, LOCK_EX) != 0)
            return CopyEnd::Io;
        if (halted(c))
            return CopyEnd::Stopped;
        if (!zero())
            return CopyEnd::Io;
        Md5 body, back, all;
        for (uint64_t at = kCopyHead; at < p.size;) {
            size_t n = (size_t)std::min<uint64_t>(kCopyChunk - at % kCopyChunk, p.size - at);
            if (halted(c))
                return CopyEnd::Stopped;
            if (!read_all(in, b.p, n, n, (off_t)at, io) || !write_all(out, b.p, n, (off_t)at, io))
                return CopyEnd::Io;
            body.update(b.p, n);
            at += n;
        }
        auto add = [&c](Md5& m) {
            return [&c, &m](const uint8_t* d, size_t n) {
                m.update(d, n);
                return !halted(c);
            };
        };
        if (scan(out, kCopyHead, p.size - kCopyHead, io, add(back)) != AbError::Ok)
            return halted(c) ? CopyEnd::Stopped : CopyEnd::Io;
        if (back.hex() != body.hex())
            return CopyEnd::Differs;
        if (halted(c))
            return CopyEnd::Stopped;
        if (!read_all(in, h.p, kCopyHead, kCopyHead, 0, io))
            return CopyEnd::Io;
        head = true;
        if (!write_all(out, h.p + kDiskSector, kCopyHead - kDiskSector, (off_t)kDiskSector, io) ||
            !write_all(out, h.p, kDiskSector, 0, io))
            return CopyEnd::Io;
        if (scan(out, 0, p.size, io, add(all)) != AbError::Ok)
            return halted(c) ? CopyEnd::Stopped : CopyEnd::Io;
        return all.hex() == p.full ? CopyEnd::Copied : CopyEnd::Differs;
    };
    CopyEnd e = run();
    if (head && e != CopyEnd::Copied && !zero())
        e = CopyEnd::Io;
    if (in >= 0)
        close(in);
    if (out >= 0)
        close(out);
    return e;
}

bool mark_head(const CopyPair& p, const StockCopyIo& c)
{
    const MiscIo& io = c.io;
    int in = io.open(p.src.c_str(), O_RDONLY | O_CLOEXEC | io.direct);
    int out = io.open(p.dst.c_str(), O_RDWR | O_CLOEXEC | O_DSYNC | io.direct);
    Buf h;
    bool ok = in >= 0 && out >= 0 && h.p && read_all(in, h.p, kDiskSector, kDiskSector, 0, io) &&
              flock(out, LOCK_EX) == 0 && io.ro(out, 0) == 0;
    if (ok) {
        for (size_t i = 0; i < kDiskSector; i++)
            h.p[i] = (uint8_t)~h.p[i];
        ok = write_all(out, h.p, kDiskSector, 0, io);
    }
    if (out >= 0) {
        ok = io.ro(out, 1) == 0 && ok;
        close(out);
    }
    if (in >= 0)
        close(in);
    return ok;
}

bool mounted(const std::string& mounts, const std::string& dev)
{
    for (size_t at = 0; at < mounts.size();) {
        size_t end = mounts.find('\n', at);
        std::string line = mounts.substr(at, end == std::string::npos ? std::string::npos : end - at);
        at = end == std::string::npos ? mounts.size() : end + 1;
        if (line.compare(0, dev.size() + 1, dev + " ") == 0)
            return true;
    }
    return false;
}

std::vector<std::string> words(const std::string& line)
{
    std::vector<std::string> w;
    for (size_t at = 0; at < line.size();) {
        size_t b = line.find_first_not_of(" \t\r", at);
        if (b == std::string::npos)
            break;
        size_t e = line.find_first_of(" \t\r", b);
        w.push_back(line.substr(b, e == std::string::npos ? std::string::npos : e - b));
        at = e == std::string::npos ? line.size() : e;
    }
    return w;
}

bool md5_text(const std::string& s)
{
    return s.size() == 32 && s.find_first_not_of("0123456789abcdef") == std::string::npos;
}

uint64_t count_of(const std::string& s)
{
    if (s.empty() || s.find_first_not_of("0123456789") != std::string::npos || s.size() > 18)
        return 0;
    return strtoull(s.c_str(), nullptr, 10);
}

bool part_node(const std::string& s)
{
    const std::string pre = "/dev/block/mmcblk";
    size_t i = pre.size(), d = i;
    if (s.compare(0, i, pre) != 0)
        return false;
    while (i < s.size() && s[i] >= '0' && s[i] <= '9')
        i++;
    if (i == d || i + 1 >= s.size() || s[i] != 'p' || s[i + 1] < '1' || s[i + 1] > '9')
        return false;
    i += 2;
    while (i < s.size() && s[i] >= '0' && s[i] <= '9')
        i++;
    return i == s.size();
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
        return instwords::kBadMagic;
    case AbError::Version:
        return instwords::kBadVersion;
    case AbError::Crc:
        return instwords::kBadCrc;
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
        return kBcbRecovery;
    case BcbCommand::Bootloader:
        return kBcbBootloader;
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

const char* bcb_crash_word(BcbCrash c)
{
    return c == BcbCrash::Crash        ? "crash"
           : c == BcbCrash::CrashAdb   ? "crashadb"
           : c == BcbCrash::Package    ? "package"
           : c == BcbCrash::PackageAdb ? "packageadb"
                                       : "";
}

void bcb_crash_compose(uint8_t* sector, BcbCrash c)
{
    bcb_compose(sector, BcbCommand::Recovery);
    if (c != BcbCrash::None)
        put_text(sector + kStatusAt, kStatusSize, std::string(kWhy) + bcb_crash_word(c));
}

BcbCrash bcb_crash(const uint8_t* sector)
{
    std::string s((const char*)sector + kStatusAt, strnlen((const char*)sector + kStatusAt, kStatusSize));
    for (BcbCrash c : {BcbCrash::Crash, BcbCrash::CrashAdb, BcbCrash::Package, BcbCrash::PackageAdb})
        if (s == std::string(kWhy) + bcb_crash_word(c))
            return c;
    return BcbCrash::None;
}

void rec_encode(const UpdRecord& r, uint8_t* sector)
{
    uint8_t* p = sector + kRecordAt;
    memset(p, 0, kRecordSize);
    memcpy(p, kRecMagic, sizeof(kRecMagic));
    p[recat::kVersion] = r.version;
    p[recat::kKind] = (uint8_t)r.kind;
    p[recat::kState] = (uint8_t)r.state;
    p[recat::kStage] = (uint8_t)r.stage;
    p[recat::kCount] = r.count;
    p[recat::kTarget] = r.target;
    p[recat::kSource] = r.source;
    p[recat::kEntries] = (uint8_t)kRecEntries;
    put64(p + recat::kFileSize, r.file_size);
    memcpy(p + recat::kFileSha, r.file_sha, 32);
    put64(p + recat::kSeq, r.seq);
    put64(p + recat::kFloor, r.floor);
    memcpy(p + recat::kBootBefore, r.boot_before, 32);
    for (size_t i = 0; i < kRecEntries; i++) {
        uint8_t* e = p + recat::kEntry + recat::kEntrySize * i;
        put_text(e, kRecName, r.e[i].name);
        put64(e + recat::kEntryBytes, r.e[i].size);
        memcpy(e + recat::kEntrySha, r.e[i].sha, 32);
    }
    put_text(p + recat::kFile, kRecFile, r.file);
    memcpy(p + recat::kReserved, r.reserved, kRecReserved);
    put32(p + recat::kCrc, crc32(p, recat::kCrc));
}

bool rec_magic(const uint8_t* sector)
{
    const uint8_t* p = sector + kRecordAt;
    return memcmp(p, kRecMagic, sizeof(kRecMagic)) == 0 && p[recat::kVersion] != 0;
}

RecRead rec_decode(const uint8_t* sector, UpdRecord& out)
{
    out = UpdRecord{};
    const uint8_t* p = sector + kRecordAt;
    if (!rec_magic(sector))
        return RecRead::None;
    out.version = p[recat::kVersion];
    if (p[recat::kVersion] != kRecVersion)
        return RecRead::Unknown;
    if (le32(p + recat::kCrc) != crc32(p, recat::kCrc))
        return RecRead::None;
    out.kind = (RecKind)p[recat::kKind];
    out.state = (RecState)p[recat::kState];
    out.stage = (RecStage)p[recat::kStage];
    out.count = p[recat::kCount];
    out.target = p[recat::kTarget];
    out.source = p[recat::kSource];
    out.file_size = le64(p + recat::kFileSize);
    memcpy(out.file_sha, p + recat::kFileSha, 32);
    out.seq = le64(p + recat::kSeq);
    out.floor = le64(p + recat::kFloor);
    memcpy(out.boot_before, p + recat::kBootBefore, 32);
    memcpy(out.reserved, p + recat::kReserved, kRecReserved);
    bool ok = out.kind >= RecKind::Update && out.kind <= RecKind::Install &&
              (out.state == RecState::Armed || out.state == RecState::Writing) && p[recat::kStage] <= kRecLast &&
              out.target <= 1 && p[recat::kEntries] == kRecEntries &&
              get_text(p + recat::kFile, kRecFile, out.file) && fw_name_ok(out.file);
    for (size_t i = 0; ok && i < kRecEntries; i++) {
        const uint8_t* e = p + recat::kEntry + recat::kEntrySize * i;
        ok = get_text(e, kRecName, out.e[i].name) && out.e[i].name == board::kRecNames[i];
        out.e[i].size = le64(e + recat::kEntryBytes);
        memcpy(out.e[i].sha, e + recat::kEntrySha, 32);
    }
    return ok ? RecRead::Mine : RecRead::Unknown;
}

const char* rec_stage_name(RecStage s)
{
    size_t i = (size_t)s;
    return i == 0 ? "none" : i <= kRecEntries ? board::kRecNames[i - 1] : i == kRecLast ? "reset" : "?";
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

bool ab_stock_next(const AbConfig& cfg, const uint8_t* raw)
{
    int fs = funeos_slot(cfg);
    if (fs < 0 || ab_check(raw) != AbError::Ok)
        return true;
    auto starts = [](const AbSlot& s) { return s.priority > 0 && (s.tries > 0 || s.successful); };
    AbSlot own = ab_slot(raw, fs), other = ab_slot(raw, 1 - fs);
    bool first = other.priority > own.priority || (other.priority == own.priority && fs == 1);
    return !starts(own) || (starts(other) && first);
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
    if (read_text(sys_block + "/" + kDisk + "/device/type") != "MMC\n")
        return "";
    DIR* d = opendir(sys_block.c_str());
    if (!d)
        return "";
    std::string found;
    int n = 0;
    size_t k = strlen(kDisk);
    while (dirent* e = readdir(d)) {
        if (strncmp(e->d_name, kDisk, k) != 0 || e->d_name[k] != 'p')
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

std::string dumchar_part(const std::string& part, const std::string& table, const std::string& sys_block)
{
    std::string t = read_text(table), found;
    unsigned long long start = 0;
    int n = 0;
    for (size_t at = 0; at < t.size();) {
        size_t end = t.find('\n', at);
        std::string line = t.substr(at, end == std::string::npos ? std::string::npos : end - at);
        at = end == std::string::npos ? t.size() : end + 1;
        char name[64], node[128];
        unsigned long long from = 0;
        if (sscanf(line.c_str(), "%63s %*s %llx %*s %127s", name, &from, node) == 3 && part == name) {
            found = node;
            start = from;
            n++;
        }
    }
    if (n != 1 || !part_node(found))
        return "";
    uint64_t k = count_of(trim(read_text(sys_block + "/" + base_of(found) + "/start")));
    return k > 0 && k * kDiskSector == start ? found : "";
}

std::string misc_device(const std::string& sys_block, const std::string& dev_dir)
{
    return emmc_part("misc", sys_block, dev_dir);
}

std::string slot_suffix(int slot) { return slot == 0 ? "_a" : slot == 1 ? "_b" : ""; }

std::string block_path(const std::string& name, const std::string& sys_block, const std::string& dev_dir)
{
    const std::string disk = kDisk;
    if (name != disk && name != disk + "boot0" && name != disk + "boot1")
        return emmc_part(name, sys_block, dev_dir);
    if (read_text(sys_block + "/" + disk + "/device/type") != "MMC\n" ||
        access((sys_block + "/" + name).c_str(), F_OK) != 0)
        return "";
    return dev_dir + "/" + name;
}

bool block_size(const std::string& path, uint64_t& bytes, const MiscIo& io)
{
    int fd = io.open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return false;
    struct stat st;
    bool ok = ioctl(fd, BLKGETSIZE64, &bytes) == 0;
    if (!ok && fstat(fd, &st) == 0 && S_ISREG(st.st_mode)) {
        bytes = (uint64_t)st.st_size;
        ok = true;
    }
    close(fd);
    return ok;
}

AbError block_scan(const std::string& path, uint64_t at, uint64_t bytes,
                   const std::function<bool(const uint8_t*, size_t)>& fn, const MiscIo& io)
{
    int fd = io.open(path.c_str(), O_RDONLY | O_CLOEXEC | io.direct);
    if (fd < 0)
        return AbError::Io;
    AbError r = scan(fd, at, bytes, io, fn);
    close(fd);
    return r;
}

AbError block_md5(const std::string& path, uint64_t at, uint64_t bytes, std::string& hex, int out, const MiscIo& io)
{
    int fd = io.open(path.c_str(), O_RDONLY | O_CLOEXEC | io.direct);
    if (fd < 0)
        return AbError::Io;
    Md5 m;
    AbError r = scan(fd, at, bytes, io, [&m, out](const uint8_t* d, size_t n) {
        m.update(d, n);
        return out < 0 || put_out(out, d, n);
    });
    close(fd);
    if (r == AbError::Ok)
        hex = m.hex();
    return r;
}

AbError block_dump(const std::string& path, uint64_t at, uint64_t bytes, int out, const std::string& sums,
                   const MiscIo& io)
{
    std::string hex;
    unlink(sums.c_str());
    AbError r = block_md5(path, at, bytes, hex, out, io);
    if (r != AbError::Ok)
        return r;
    std::string line = hex + " " + std::to_string(bytes) + "\n";
    return write_atomic(sums, line.data(), line.size()) ? AbError::Ok : AbError::Io;
}

std::string prop_value(const std::string& text, const std::string& key)
{
    std::string want = key + "=";
    for (size_t at = 0; at < text.size();) {
        size_t end = text.find('\n', at);
        std::string line = text.substr(at, end == std::string::npos ? std::string::npos : end - at);
        at = end == std::string::npos ? text.size() : end + 1;
        if (line.compare(0, want.size(), want) == 0)
            return trim(line.substr(want.size()));
    }
    return "";
}

bool stock_rows(const std::string& table, const std::string& model, StockRows& out)
{
    out = StockRows{};
    for (size_t at = 0; at < table.size();) {
        size_t end = table.find('\n', at);
        std::vector<std::string> f = words(table.substr(at, end == std::string::npos ? std::string::npos : end - at));
        at = end == std::string::npos ? table.size() : end + 1;
        if (f.size() < 3 || f[0] != model)
            continue;
        if (f[1] == "version") {
            out.version = f[2];
        } else if (f[1] == "vendor.img" && f.size() == 4 && md5_text(f[2])) {
            out.vendor_md5 = f[2];
            out.vendor_bytes = count_of(f[3]);
        } else if (f[1] == "m4_os.img" && f.size() == 4 && md5_text(f[2])) {
            out.m4_os_md5 = f[2];
            out.m4_os_bytes = count_of(f[3]);
        } else if (f[1] == "also" && f.size() == 6 && md5_text(f[3]) && md5_text(f[4]) && md5_text(f[5])) {
            out.also.push_back({f[2], f[3], f[4], f[5]});
        } else if (f[1] == "part" && f.size() == 5) {
            out.parts.emplace_back(f[2], count_of(f[4]));
        } else if (f[1] == "relock" && f.size() == 5 && f[2] == "vbmeta" && md5_text(f[4])) {
            out.vbmeta_md5 = f[4];
            out.vbmeta_bytes = count_of(f[3]);
        }
    }
    return !out.vendor_md5.empty() && out.vendor_bytes && !out.m4_os_md5.empty() && out.m4_os_bytes;
}

std::string stock_source(const StockCopyIo& c, int& f, std::string& model, StockRows& rows)
{
    f = slot_of(c.cmdline);
    AbConfig cfg;
    if (f < 0)
        return "no slot on the cmdline";
    if (!ab_config(c.ab_conf, c.cmdline, cfg) || cfg.self != SlotRole::Funeos || cfg.other != SlotRole::Stock)
        return "ab.conf is not other=stock";
    model = prop_value(c.build_prop, "ro.product.vendor.name");
    if (model.empty())
        model = trim(c.model.substr(0, c.model.find('\n')));
    if (model.empty())
        return "no model id in /vendor/build.prop or /data/funeos/model";
    if (!stock_rows(c.table, model, rows))
        return "no stock rows for " + model;
    return "";
}

int stock_copy(const StockCopyIo& c)
{
    static const char* const kKinds[] = {"vendor", "m4_os"};
    auto say = [&c](const std::string& s) {
        if (c.say)
            c.say(s);
    };
    auto all = [&say](const std::string& what, int rc) {
        for (const char* k : kKinds)
            say(std::string(instwords::kStockCopy) + k + " " + what);
        return rc;
    };
    auto refuse = [&all](const std::string& why) { return all(instwords::kCopyRefused + why, 2); };
    int f = -1;
    std::string model;
    StockRows rows;
    std::string why = stock_source(c, f, model, rows);
    if (!why.empty())
        return refuse(why);
    CopyPair pairs[2];
    for (int i = 0; i < 2; i++) {
        CopyPair& p = pairs[i];
        p.kind = kKinds[i];
        p.row_md5 = i == 0 ? rows.vendor_md5 : rows.m4_os_md5;
        p.row_bytes = i == 0 ? rows.vendor_bytes : rows.m4_os_bytes;
        for (int s : {1 - f, f}) {
            std::string name = p.kind + slot_suffix(s), path = block_path(name, c.sys_block, c.dev_dir);
            uint64_t want = 0, have = 0;
            for (const auto& r : rows.parts)
                if (r.first == name && !want)
                    want = r.second * kDiskSector;
            if (path.empty())
                return refuse(name + " not one partition on mmcblk2");
            if (!want)
                return refuse("no part row for " + name);
            if (!block_size(path, have, c.io) || have != want)
                return refuse(name + " " + std::to_string(have) + " bytes, the table has " + std::to_string(want));
            if (s == f && want != p.size)
                return refuse(name + " " + std::to_string(want) + " bytes, " + p.src_name + " " +
                              std::to_string(p.size));
            if (s == f) {
                p.dst = path;
            } else {
                p.src = path;
                p.src_name = name;
                p.size = want;
            }
        }
        if (p.size <= kCopyHead || p.row_bytes > p.size)
            return refuse(p.src_name + " " + std::to_string(p.size) + " bytes, " + p.kind + " image " +
                          std::to_string(p.row_bytes));
    }
    for (CopyPair& p : pairs) {
        int fd = c.io.open(p.src.c_str(), O_RDONLY | O_CLOEXEC | c.io.direct);
        Md5 pre, whole;
        bool zero = true;
        uint64_t seen = 0;
        AbError r = fd < 0 ? AbError::Io : scan(fd, 0, p.size, c.io, [&](const uint8_t* d, size_t n) {
            size_t k = seen < p.row_bytes ? (size_t)std::min<uint64_t>(n, p.row_bytes - seen) : 0;
            pre.update(d, k);
            whole.update(d, n);
            zero = zero && std::all_of(d + k, d + n, [](uint8_t v) { return v == 0; });
            seen += n;
            return !halted(c);
        });
        if (fd >= 0)
            close(fd);
        if (r != AbError::Ok)
            return all(halted(c) ? "stopped" : "failed " + p.src_name + " unreadable", 4);
        std::string have = pre.hex();
        Md5 fed;
        auto feed = [&fed, &c](const uint8_t* d, size_t n) {
            fed.update(d, n);
            return !halted(c);
        };
        p.version = rows.version;
        for (const StockSet& s : rows.also)
            if (have != p.row_md5 && have == (p.kind == "vendor" ? s.vendor_md5 : s.m4_os_md5)) {
                p.row_md5 = have;
                p.version = s.version;
            }
        std::string avb =
            p.kind == "vendor" && (have != p.row_md5 || !zero) ? stock_avb(c, false, p.size, feed).vendor : "";
        if (avb == "stopped")
            return all("stopped", 4);
        std::string also = avb.empty() ? "" : ", avb " + avb;
        if (have != p.row_md5 && avb != "ok")
            return refuse(p.src_name + " md5 " + have + ", " + model + " has " + p.row_md5 + also);
        if (!zero && avb != "ok")
            return refuse(p.src_name + " not zero after " + std::to_string(p.row_bytes) + " bytes" + also);
        p.full = avb.empty() ? whole.hex() : fed.hex();
    }
    if (pairs[0].version != pairs[1].version)
        return refuse(pairs[0].src_name + " is Sony " + pairs[0].version + ", " + pairs[1].src_name + " is Sony " +
                      pairs[1].version);
    int rc = 0;
    for (const CopyPair& p : pairs) {
        std::string line = instwords::kStockCopy + p.kind + " ";
        int fd = c.io.open(p.dst.c_str(), O_RDONLY | O_CLOEXEC | c.io.direct);
        Md5 m;
        AbError r = fd < 0 ? AbError::Io : scan(fd, 0, p.size, c.io, [&](const uint8_t* d, size_t n) {
            m.update(d, n);
            return !halted(c);
        });
        if (fd >= 0)
            close(fd);
        CopyEnd e = CopyEnd::Copied;
        if (halted(c)) {
            e = CopyEnd::Stopped;
        } else if (r != AbError::Ok) {
            e = CopyEnd::Io;
        } else if (m.hex() == p.full) {
            say(line + instwords::kCopyOk);
            continue;
        } else if (mounted(c.mounts, p.dst)) {
            bool ok = mark_head(p, c);
            say(line + (ok ? instwords::kCopyMounted : "failed io"));
            rc = std::max(rc, ok ? 2 : 4);
            continue;
        } else {
            e = copy_once(p, c);
            if (e == CopyEnd::Differs)
                e = copy_once(p, c);
        }
        say(line + (e == CopyEnd::Copied    ? instwords::kCopied
                    : e == CopyEnd::Differs ? "failed read back differs"
                    : e == CopyEnd::Stopped ? "stopped"
                                            : "failed io"));
        rc = std::max(rc, e == CopyEnd::Copied ? 0 : e == CopyEnd::Differs ? 3 : 4);
    }
    return rc;
}

}
