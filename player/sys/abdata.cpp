#include "abdata.h"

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

constexpr size_t kBlock = 4096;

AbError verify(const std::string& dev, off_t at, const uint8_t* bytes, size_t n, const MiscIo& io)
{
    off_t base = at - at % (off_t)kBlock;
    size_t skip = (size_t)(at - base);
    if (skip + n > kBlock)
        return AbError::Io;
    int fd = open(dev.c_str(), O_RDONLY | O_CLOEXEC | io.direct);
    if (fd < 0)
        return AbError::Io;
    uint8_t* buf = (uint8_t*)aligned_alloc(kBlock, kBlock);
    ssize_t got = buf ? io.read(fd, buf, kBlock, base) : -1;
    close(fd);
    AbError r = AbError::Io;
    if (got >= 0 && (size_t)got >= skip + n)
        r = memcmp(buf + skip, bytes, n) == 0 ? AbError::Ok : AbError::Readback;
    free(buf);
    return r;
}

AbError put(int fd, const std::string& dev, off_t at, const uint8_t* bytes, size_t n, const MiscIo& io)
{
    if (!io_all(io.write(fd, bytes, n, at), n) || io.sync(fd) != 0)
        return AbError::Io;
    return verify(dev, at, bytes, n, io);
}

int locked(const std::string& dev)
{
    int fd = open(dev.c_str(), O_RDWR | O_CLOEXEC);
    if (fd >= 0 && flock(fd, LOCK_EX) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

AbError get(const std::string& dev, off_t at, uint8_t* bytes, size_t n, const MiscIo& io)
{
    int fd = open(dev.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return AbError::Io;
    bool ok = io_all(io.read(fd, bytes, n, at), n);
    close(fd);
    return ok ? AbError::Ok : AbError::Io;
}

}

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
    AbError r = get(dev, kAbOffset, raw, kAbSize, io);
    return r == AbError::Ok ? ab_check(raw) : r;
}

AbError ab_write(const std::string& dev, int slot, AbEdit e, const MiscIo& io)
{
    int fd = locked(dev);
    if (fd < 0)
        return AbError::Io;
    uint8_t was[kAbSize], now[kAbSize];
    AbError r = io_all(io.read(fd, was, kAbSize, kAbOffset), kAbSize) ? AbError::Ok : AbError::Io;
    if (r == AbError::Ok) {
        memcpy(now, was, kAbSize);
        r = ab_edit(now, slot, e);
    }
    if (r == AbError::Ok && memcmp(now, was, kAbSize) != 0)
        r = put(fd, dev, kAbOffset, now, kAbSize, io);
    close(fd);
    return r;
}

AbError bcb_read(const std::string& dev, std::string& out, const MiscIo& io)
{
    char cmd[kBcbCommandSize];
    AbError r = get(dev, 0, (uint8_t*)cmd, sizeof(cmd), io);
    out = r == AbError::Ok ? std::string(cmd, strnlen(cmd, sizeof(cmd))) : std::string();
    return r;
}

AbError bcb_write(const std::string& dev, BcbCommand c, const MiscIo& io)
{
    uint8_t cmd[kBcbCommandSize] = {};
    const char* t = bcb_text(c);
    memcpy(cmd, t, strlen(t));
    int fd = locked(dev);
    if (fd < 0)
        return AbError::Io;
    AbError r = put(fd, dev, 0, cmd, sizeof(cmd), io);
    close(fd);
    return r;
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
