#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <iterator>
#include <linux/fs.h>
#include <memory>
#include <new>
#include <string>
#include <string_view>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

#include "../board/board.h"
#include "../lib/upt.h"
#include "../lib/util.h"
#include "../sig/sig.h"
#include "m500fit.h"

using namespace fd::sig;

namespace {

enum Exit {
    kOk = 0,
    kUsage = 2,
    kFile = 3,
    kStatement = 4,
    kSlot = 5,
    kNode = 6,
    kWrite = 7,
    kUnpack = 8,
    kSpace = 9,
    kBusy = 10,
    kRecord = 11,
    kTries = 12,
    kPartBad = 13
};

constexpr size_t kBlock = 64u << 10;
constexpr uint64_t kSpaceLeft = 128ull << 20;
constexpr size_t kProcMax = 1u << 20;
constexpr size_t kHeld = 96u << 20;
constexpr uint32_t kTryMax = 3;
constexpr size_t kBoot = 0, kInitboot = 1, kRootfs = 2;
constexpr const char* kSlotTool = "/usr/libexec/funeos-m500slot";
constexpr const char* kSums = "/m500w/ksums";
constexpr const char* kMods = "/m500w/mods";
constexpr size_t kSumsMax = 1u << 20, kModMax = 8u << 20;
constexpr const fd::UptBoard& kPack = fd::kM500Board;
constexpr const char* kTree[] = {"vendor_boot", "dtbo"};
constexpr size_t kVendor = 0;
constexpr const char* kSteps[] = {"unpack", "boot", "initboot", "swap"};
constexpr const char* kFaults[] = {"ok",      "magic", "version", "crc",    "count", "release",
                                   "changes", "total", "name",    "offset", "size",  "end"};
static_assert(kPack.entries == 3 && std::string_view(kPack.names[kBoot]) == "boot" &&
              std::string_view(kPack.names[kInitboot]) == "initboot" &&
              std::string_view(kPack.names[kRootfs]) == "rootfs" &&
              std::string_view(kPack.board) == fd::board::kName);
static_assert(std::size(kFaults) == (size_t)fd::UptFault::End + 1);
static_assert(kPack.caps[kBoot] <= kHeld && kPack.caps[kInitboot] <= kHeld);

std::string data = "/mnt/ud", upd, boot, lock_id;
bool held = false;

struct Pack {
    uint64_t size = 0;
    fd::UptHeader head;
    FwStatement st;
    uint8_t sha[kShaLen] = {};
};

struct Record {
    uint32_t seq = 0;
    uint8_t sha[kShaLen] = {};
    bool older = false;
};

int usage()
{
    fprintf(stderr, "usage: funeos-m500-flash install [--older] FILE\n"
                    "       funeos-m500-flash apply DATADIR\n"
                    "       funeos-m500-flash follow a|b\n"
                    "       funeos-m500-flash fits a|b\n"
                    "follow: vendor_boot and dtbo of slot a or b copied to the running slot, 'same' when equal,\n"
                    "        'copied' when a restart is needed, 'kept: WHY' when nothing was written because the\n"
                    "        modules in that vendor_boot do not fit this kernel\n"
                    "fits:   the check alone, 'fits' or 'kept: WHY'\n");
    return kUsage;
}

void say(const std::string& s) { fprintf(stderr, "funeos-m500-flash: %s\n", s.c_str()); }

int fail(int rc, const std::string& why)
{
    say(why);
    return rc;
}

std::string err(const std::string& what) { return what + ": " + strerror(errno); }

const char* word(int rc)
{
    switch (rc) {
    case kOk:
        return "ok";
    case kStatement:
        return "statement";
    case kSlot:
        return "slot";
    case kNode:
        return "node";
    case kWrite:
        return "write";
    case kUnpack:
        return "unpack";
    case kSpace:
        return "space";
    case kBusy:
        return "busy";
    case kRecord:
        return "record";
    case kTries:
        return "tries";
    case kPartBad:
        return "part";
    }
    return "file";
}

int finish(int rc)
{
    if (rc == kOk)
        printf("ok\n");
    else
        printf("fail %s\n", word(rc));
    return rc == kRecord || rc == kTries ? kFile : rc == kPartBad ? kWrite : rc;
}

void step(size_t i)
{
    printf("step %s %zu/%zu\n", kSteps[i], i + 1, std::size(kSteps));
    fflush(stdout);
}

std::vector<std::string> split_words(const char* s)
{
    std::vector<std::string> out;
    for (const char* p = s; *p;) {
        const char* e = strchr(p, ' ');
        out.emplace_back(p, e ? (size_t)(e - p) : strlen(p));
        p = e ? e + 1 : p + strlen(p);
    }
    return out;
}

bool seq_of(const std::string& s, uint32_t& v)
{
    if (s.empty() || s.size() > 10 || s.find_first_not_of("0123456789") != std::string::npos)
        return false;
    uint64_t n = strtoull(s.c_str(), nullptr, 10);
    if (n > 0xffffffffull)
        return false;
    v = (uint32_t)n;
    return true;
}

bool unhex(const std::string& s, uint8_t* out)
{
    if (s.size() != 2 * kShaLen || s.find_first_not_of("0123456789abcdef") != std::string::npos)
        return false;
    for (size_t i = 0; i < kShaLen; i++)
        out[i] = (uint8_t)strtoul(s.substr(2 * i, 2).c_str(), nullptr, 16);
    return true;
}

std::string hex(const uint8_t* p, size_t n)
{
    static const char* d = "0123456789abcdef";
    std::string s;
    for (size_t i = 0; i < n; i++) {
        s += d[p[i] >> 4];
        s += d[p[i] & 15];
    }
    return s;
}

bool abs_ok(const std::string& p)
{
    return p.size() > 1 && p[0] == '/' && p.back() != '/' && p.find("//") == p.npos && p.find("/./") == p.npos &&
           p.find("/../") == p.npos && p.compare(p.size() - 2, 2, "/.") != 0 &&
           (p.size() < 3 || p.compare(p.size() - 3, 3, "/..") != 0);
}

bool none(const std::string& p)
{
    struct stat st;
    return lstat(p.c_str(), &st) != 0 && errno == ENOENT;
}

bool read_at(int fd, void* p, size_t n, uint64_t off)
{
    uint8_t* d = (uint8_t*)p;
    while (n > 0) {
        ssize_t r = pread(fd, d, n, (off_t)off);
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0) {
            if (r == 0)
                errno = EIO;
            return false;
        }
        d += r;
        off += (uint64_t)r;
        n -= (size_t)r;
    }
    return true;
}

bool write_at(int fd, const void* p, size_t n, uint64_t off)
{
    const uint8_t* s = (const uint8_t*)p;
    while (n > 0) {
        ssize_t w = fd::pwrite_at(fd, s, n, (off_t)off);
        if (w < 0 && errno == EINTR)
            continue;
        if (w <= 0) {
            if (w == 0)
                errno = EIO;
            return false;
        }
        s += w;
        off += (uint64_t)w;
        n -= (size_t)w;
    }
    return true;
}

bool write_all(int fd, const uint8_t* p, size_t n)
{
    while (n > 0) {
        ssize_t w = write(fd, p, n);
        if (w < 0 && errno == EINTR)
            continue;
        if (w <= 0)
            return false;
        p += w;
        n -= (size_t)w;
    }
    return true;
}

int read_reg(const std::string& p, size_t cap, std::string& out)
{
    struct stat st;
    out.clear();
    int fd = open(p.c_str(), O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0)
        return errno == ENOENT ? 0 : -1;
    bool ok = fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && (uint64_t)st.st_size <= cap;
    if (ok) {
        out.resize((size_t)st.st_size);
        ok = read_at(fd, &out[0], out.size(), 0);
    }
    close(fd);
    if (!ok)
        out.clear();
    return ok ? 1 : -1;
}

bool read_proc(const std::string& p, std::string& out)
{
    out.clear();
    int fd = open(p.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return false;
    char buf[4096];
    ssize_t r = 0;
    while (out.size() <= kProcMax && (r = read(fd, buf, sizeof buf)) != 0) {
        if (r < 0 && errno == EINTR)
            continue;
        if (r < 0)
            break;
        out.append(buf, (size_t)r);
    }
    int e = errno;
    close(fd);
    errno = e;
    return r == 0 && out.size() <= kProcMax;
}

bool sha_at(int fd, uint64_t from, uint64_t size, uint8_t* out)
{
    Sha256 h;
    std::vector<uint8_t> buf(kBlock);
    for (uint64_t at = 0; at < size;) {
        size_t k = (size_t)std::min<uint64_t>(kBlock, size - at);
        if (!read_at(fd, buf.data(), k, from + at))
            return false;
        h.add(buf.data(), k);
        at += k;
    }
    h.end(out);
    return true;
}

bool rm_dir(const std::string& p)
{
    if (none(p))
        return true;
    int fd = open(p.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    DIR* d = fd < 0 ? nullptr : fdopendir(fd);
    if (!d) {
        if (fd >= 0)
            close(fd);
        return false;
    }
    bool ok = true;
    while (dirent* e = readdir(d)) {
        if (strcmp(e->d_name, ".") && strcmp(e->d_name, ".."))
            ok = unlinkat(dirfd(d), e->d_name, 0) == 0 && ok;
    }
    closedir(d);
    return ok && rmdir(p.c_str()) == 0;
}

bool rm_tree(int dir, const char* name, dev_t dev)
{
    struct stat st, fs;
    if (fstatat(dir, name, &st, AT_SYMLINK_NOFOLLOW) != 0)
        return errno == ENOENT;
    if (!S_ISDIR(st.st_mode))
        return unlinkat(dir, name, 0) == 0;
    int fd = st.st_dev == dev ? openat(dir, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC) : -1;
    DIR* d = fd >= 0 && fstat(fd, &fs) == 0 && fs.st_dev == dev && fs.st_ino == st.st_ino ? fdopendir(fd) : nullptr;
    if (!d) {
        if (fd >= 0)
            close(fd);
        return false;
    }
    std::vector<std::string> names;
    while (dirent* e = readdir(d)) {
        if (strcmp(e->d_name, ".") && strcmp(e->d_name, ".."))
            names.emplace_back(e->d_name);
    }
    bool ok = true;
    for (const std::string& n : names)
        ok = rm_tree(dirfd(d), n.c_str(), dev) && ok;
    closedir(d);
    return ok && unlinkat(dir, name, AT_REMOVEDIR) == 0;
}

bool rm_in_data(const char* name)
{
    struct stat st;
    int dir = open(data.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    bool ok = dir >= 0 && fstat(dir, &st) == 0 && rm_tree(dir, name, st.st_dev);
    if (dir >= 0)
        close(dir);
    return ok;
}

bool stale(const std::string& was)
{
    size_t sp = was.find(' ');
    std::string pid = was.substr(0, sp), cmd;
    std::string their = sp == std::string::npos ? "" : was.substr(sp + 1);
    if (pid.empty() || pid.size() > 10 || pid.find_first_not_of("0123456789") != std::string::npos ||
        pid == std::to_string(getpid()) || their != boot)
        return true;
    if (!read_proc("/proc/" + pid + "/cmdline", cmd))
        return errno == ENOENT || errno == ESRCH;
    std::string arg = cmd.substr(0, cmd.find('\0'));
    return arg.substr(arg.rfind('/') + 1) != "funeos-m500-flash";
}

int lock()
{
    std::string lk = upd + "/flash.lock", me = std::to_string(getpid()), mine = lk + "." + me;
    if (!read_proc("/proc/sys/kernel/random/boot_id", boot))
        boot.clear();
    boot = fd::trim(boot);
    lock_id = me + " " + boot;
    if ((mkdir((data + "/funeos").c_str(), 0755) != 0 && errno != EEXIST) ||
        (mkdir(upd.c_str(), 0700) != 0 && errno != EEXIST))
        return fail(kFile, err("mkdir " + upd));
    for (int i = 0; i < 4; i++) {
        if (!rm_dir(mine) || mkdir(mine.c_str(), 0700) != 0 ||
            !fd::write_atomic(mine + "/pid", lock_id.data(), lock_id.size(), mine + "/pid.tmp", 0600)) {
            int e = errno;
            rm_dir(mine);
            errno = e;
            return fail(kFile, err("lock " + mine));
        }
        if (rename(mine.c_str(), lk.c_str()) == 0) {
            held = true;
            return kOk;
        }
        int e = errno;
        rm_dir(mine);
        if (e != EEXIST && e != ENOTEMPTY) {
            errno = e;
            return fail(kFile, err("lock " + lk));
        }
        std::string was, now, gone = lk + ".stale." + me;
        if (read_reg(lk + "/pid", 128, was) < 0 || !stale(was))
            return fail(kBusy, lk + " held by " + (was.empty() ? std::string("no pid") : was));
        if (!rm_dir(gone))
            return fail(kFile, err("remove " + gone));
        if (rename(lk.c_str(), gone.c_str()) != 0) {
            if (errno == ENOENT)
                continue;
            return fail(kBusy, err("rename " + lk));
        }
        if (read_reg(gone + "/pid", 128, now) < 0 || now != was) {
            if (none(lk))
                rename(gone.c_str(), lk.c_str());
            return fail(kBusy, lk + " changed while it was read");
        }
        rm_dir(gone);
    }
    return fail(kBusy, lk + " not taken");
}

void unlock()
{
    std::string lk = upd + "/flash.lock", was;
    if (held && read_reg(lk + "/pid", 128, was) > 0 && was == lock_id)
        rm_dir(lk);
    held = false;
}

int open_pack(const std::string& file)
{
    int in = open(file.c_str(), O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
    if (in < 0)
        fail(kFile, err(file));
    return in;
}

int floor_of(uint32_t& floor)
{
    floor = 0;
    for (const std::string& p : {data + "/rootfs/etc/funeos/seq", upd + "/floor"}) {
        std::string s;
        uint32_t v = 0;
        int r = read_reg(p, 64, s);
        if (r == 0)
            continue;
        if (r < 0 || !seq_of(fd::trim(s.substr(0, s.find('\n'))), v))
            return fail(kStatement, "seq floor " + p + " not read");
        floor = std::max(floor, v);
    }
    return kOk;
}

int check_pack(int in, const std::string& file, Pack& k, bool older)
{
    struct stat fs;
    if (fstat(in, &fs) != 0 || !S_ISREG(fs.st_mode))
        return fail(kFile, file + " is not a file");
    k.size = (uint64_t)fs.st_size;
    if (k.size < fd::kUptHead)
        return fail(kFile, file + " is shorter than its header");
    std::vector<uint8_t> head(fd::kUptHead);
    if (!read_at(in, head.data(), head.size(), 0))
        return fail(kFile, err("read " + file));
    size_t at = 0;
    fd::UptFault f = fd::upt_parse(head.data(), k.size, kPack, fd::crc32(head.data(), fd::kUptCrcAt), k.head, at);
    if (f != fd::UptFault::Ok)
        return fail(kFile, file + ": container " + kFaults[(size_t)f] + " at entry " + std::to_string(at));
    if (!fd::upt_inside(k.head, head.data(),
                        [in](uint8_t* p, size_t n, uint64_t off) { return read_at(in, p, n, off); }))
        return fail(kFile, err("read " + file));
    if (!k.head.marked) {
        uint64_t body = 0;
        FwForm form = FwForm::None;
        std::string sig = file + ".sig";
        FwCheck c = fw_read(in, k.size, sig.c_str(), fd::board::kName, k.st, body, form, false);
        if (c != FwCheck::Ok)
            return fail(kStatement, form == FwForm::None ? sig + " not read" : std::string("statement ") + fw_reason(c));
    }
    Sha256 whole;
    Sha256 part[kPack.entries];
    std::vector<uint8_t> buf(kBlock);
    for (uint64_t off = 0; off < k.size;) {
        size_t n = (size_t)std::min<uint64_t>(kBlock, k.size - off);
        if (!read_at(in, buf.data(), n, off))
            return fail(kFile, err("read " + file));
        if (off == 0 && memcmp(buf.data(), head.data(), head.size()) != 0)
            return fail(kFile, file + " changed while it was read");
        whole.add(buf.data(), n);
        fd::upt_fill(k.head, buf.data(), n, off);
        for (size_t i = 0; i < kPack.entries; i++) {
            const fd::UptEntry& e = k.head.e[i];
            uint64_t a = std::max(off, e.off), b = std::min(off + n, e.off + e.size);
            if (a < b)
                part[i].add(buf.data() + (a - off), (size_t)(b - a));
        }
        off += n;
    }
    whole.end(k.sha);
    for (size_t i = 0; i < kPack.entries; i++) {
        uint8_t got[kShaLen];
        part[i].end(got);
        if (memcmp(got, k.head.e[i].sha, kShaLen) != 0)
            return fail(kFile, "entry " + k.head.e[i].name + " sha256 differs");
    }
    if (k.head.marked) {
        std::string why = fd::upt_inside_why(k.head, fd::board::kName, k.size, k.st);
        if (!why.empty())
            return fail(kStatement, why);
    } else if (memcmp(k.sha, k.st.sha, kShaLen) != 0) {
        return fail(kStatement, "statement for other bytes");
    }
    if ((uint64_t)k.st.seq != k.head.seq)
        return fail(kStatement, "statement seq " + std::to_string(k.st.seq) + ", container seq " +
                                    std::to_string(k.head.seq));
    uint32_t floor = 0;
    int rc = older ? kOk : floor_of(floor);
    if (rc == kOk && check_seq(k.st, floor) != FwCheck::Ok)
        rc = fail(kStatement,
                  "seq " + std::to_string(k.st.seq) + " is below the installed seq " + std::to_string(floor));
    return rc;
}

int slot_of(std::string& slot)
{
    const std::string key = "androidboot.slot_suffix", path = "/proc/bootconfig";
    std::string c;
    if (!read_proc(path, c))
        return fail(kSlot, err(path));
    slot.clear();
    for (size_t at = 0; at < c.size();) {
        size_t end = std::min(c.find('\n', at), c.size());
        if (c.compare(at, key.size(), key) == 0) {
            size_t q = c.find('"', at + key.size());
            size_t e = q < end ? c.find('"', q + 1) : std::string::npos;
            if (e < end)
                slot = c.substr(q + 1, e - q - 1);
        }
        at = end + 1;
    }
    if (slot.size() != 2 || slot[0] != '_' || slot[1] < 'a' || slot[1] > 'z')
        return fail(kSlot, slot.empty() ? "no androidboot.slot_suffix in " + path : "slot suffix " + slot);
    return kOk;
}

int part_fits(const std::string& path, const fd::UptEntry& e)
{
    int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return fail(kNode, err(path));
    struct stat st;
    uint64_t size = 0;
    std::string why;
    if (fstat(fd, &st) != 0)
        why = err("fstat " + path);
    else if (!S_ISBLK(st.st_mode))
        why = path + " is not a block device";
    else if (ioctl(fd, BLKGETSIZE64, &size) != 0)
        why = err("size of " + path);
    close(fd);
    if (why.empty() && size < e.size)
        why = path + " holds " + std::to_string(size) + " bytes, " + e.name + " is " + std::to_string(e.size);
    return why.empty() ? kOk : fail(kNode, why);
}

int mounts_ok()
{
    char* r = realpath(data.c_str(), nullptr);
    if (!r)
        return fail(kFile, err("realpath " + data));
    std::string real = strcmp(r, "/") ? r : "", s;
    free(r);
    if (!read_proc("/proc/self/mountinfo", s))
        return fail(kFile, err("/proc/self/mountinfo"));
    for (size_t at = 0; at < s.size();) {
        size_t end = std::min(s.find('\n', at), s.size());
        std::string l = s.substr(at, end - at), mp;
        at = end + 1;
        size_t p = 0;
        for (int f = 0; f < 4 && p != std::string::npos; f++) {
            p = l.find(' ', p);
            if (p != std::string::npos)
                p++;
        }
        for (size_t i = p; p != std::string::npos && i < l.size() && l[i] != ' '; i++) {
            if (l[i] == '\\' && i + 3 < l.size()) {
                mp += (char)((l[i + 1] - '0') * 64 + (l[i + 2] - '0') * 8 + (l[i + 3] - '0'));
                i += 3;
            } else {
                mp += l[i];
            }
        }
        for (const char* n : {"/rootfs/", "/rootfs.new/", "/rootfs.old/"}) {
            std::string b = real + n;
            if (!mp.empty() && (mp + "/").compare(0, b.size(), b) == 0)
                return fail(kBusy, mp + " is mounted");
        }
    }
    return kOk;
}

int unpack(int in, const std::string& file, const fd::UptEntry& e, const std::string& to)
{
    std::string bb = "/bin/busybox";
    const char* argv[] = {"busybox", "tar", "xzf", "-", "-C", to.c_str(), nullptr};
    int t = open(data.c_str(), O_TMPFILE | O_EXCL | O_RDWR | O_CLOEXEC, 0600);
    if (t < 0)
        return fail(kUnpack, err("tmpfile in " + data));
    Sha256 h;
    std::vector<uint8_t> buf(kBlock);
    for (uint64_t at = 0; at < e.size; at += kBlock) {
        size_t n = (size_t)std::min<uint64_t>(kBlock, e.size - at);
        if (!read_at(in, buf.data(), n, e.off + at)) {
            int er = errno;
            close(t);
            errno = er;
            return fail(kFile, err("read " + file));
        }
        h.add(buf.data(), n);
        if (!write_all(t, buf.data(), n)) {
            int er = errno;
            close(t);
            errno = er;
            return fail(er == ENOSPC ? kSpace : kUnpack, err("copy the rootfs into " + data));
        }
    }
    uint8_t sha[kShaLen];
    h.end(sha);
    if (memcmp(sha, e.sha, kShaLen) != 0) {
        close(t);
        return fail(kFile, file + " changed after its check");
    }
    if (lseek(t, 0, SEEK_SET) != 0) {
        int er = errno;
        close(t);
        errno = er;
        return fail(kUnpack, err("seek the rootfs copy"));
    }
    if (mkdir(to.c_str(), 0755) != 0) {
        int er = errno;
        close(t);
        errno = er;
        return fail(kUnpack, err("mkdir " + to));
    }
    fflush(stdout);
    fflush(stderr);
    pid_t pid = fork();
    if (pid == 0) {
        signal(SIGPIPE, SIG_DFL);
        umask(0);
        if (dup2(t, 0) == 0 && dup2(2, 1) == 1)
            execv(bb.c_str(), (char* const*)argv);
        _exit(127);
    }
    int er = errno;
    close(t);
    if (pid < 0) {
        errno = er;
        return fail(kUnpack, err("fork"));
    }
    int status = 0;
    pid_t w = waitpid(pid, &status, 0);
    while (w < 0 && errno == EINTR)
        w = waitpid(pid, &status, 0);
    if (w != pid)
        return fail(kUnpack, err("waitpid"));
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        std::string why = bb + " tar " +
                          (WIFEXITED(status) ? "exit " + std::to_string(WEXITSTATUS(status))
                                             : "signal " + std::to_string(WTERMSIG(status)));
        struct statvfs v;
        if (statvfs(data.c_str(), &v) == 0 && (uint64_t)v.f_bavail * v.f_frsize < kSpaceLeft)
            return fail(kSpace, why + ", " + data + " full");
        return fail(kUnpack, why);
    }
    return kOk;
}

int clear_slot(const std::string& s)
{
    const char* argv[] = {kSlotTool, "clear", s.c_str(), nullptr};
    fflush(stdout);
    fflush(stderr);
    pid_t pid = fork();
    if (pid == 0) {
        if (dup2(2, 1) == 1)
            execv(kSlotTool, (char* const*)argv);
        _exit(127);
    }
    if (pid < 0)
        return fail(kSlot, err("fork"));
    int status = 0;
    pid_t w = waitpid(pid, &status, 0);
    while (w < 0 && errno == EINTR)
        w = waitpid(pid, &status, 0);
    if (w != pid)
        return fail(kSlot, err("waitpid"));
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
        return fail(kSlot, std::string(kSlotTool) + " clear " + s +
                               (WIFEXITED(status) ? " exit " + std::to_string(WEXITSTATUS(status))
                                                  : " signal " + std::to_string(WTERMSIG(status))));
    return kOk;
}

int write_image(const uint8_t* p, size_t n, const uint8_t* want, const std::string& path, const std::string& name,
                int miss)
{
    int fd = open(path.c_str(), O_WRONLY | O_CLOEXEC);
    if (fd < 0)
        return fail(kNode, err(path));
    int rc = kOk;
    std::string why;
    if (!write_at(fd, p, n, 0)) {
        rc = miss;
        why = err("write " + path);
    }
    if (rc == kOk && fsync(fd) != 0) {
        rc = miss;
        why = err("fsync " + path);
    }
    int adv = rc == kOk ? posix_fadvise(fd, 0, 0, POSIX_FADV_DONTNEED) : 0;
    if (adv != 0) {
        rc = miss;
        why = "fadvise " + path + ": " + strerror(adv);
    }
    if (close(fd) != 0 && rc == kOk) {
        rc = miss;
        why = err("close " + path);
    }
    if (rc != kOk)
        return fail(rc, why);
    uint8_t sha[kShaLen];
    fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    bool ok = fd >= 0 && sha_at(fd, 0, n, sha);
    int er = errno;
    if (fd >= 0)
        close(fd);
    errno = er;
    if (!ok)
        return fail(miss, err("read back " + path));
    return memcmp(sha, want, kShaLen) == 0 ? kOk : fail(miss, "read back of " + path + " differs from " + name);
}

int write_entry(int in, const std::string& file, const fd::UptEntry& e, const std::string& path, int miss)
{
    uint8_t sha[kShaLen];
    std::unique_ptr<uint8_t[]> img(new (std::nothrow) uint8_t[(size_t)e.size]);
    if (!img)
        return fail(kWrite, "no memory for " + e.name);
    if (!read_at(in, img.get(), (size_t)e.size, e.off))
        return fail(kFile, err("read " + file));
    sha256(img.get(), (size_t)e.size, sha);
    if (memcmp(sha, e.sha, kShaLen) != 0)
        return fail(kFile, file + " changed while " + e.name + " was read");
    return write_image(img.get(), (size_t)e.size, e.sha, path, e.name, miss);
}

struct Image {
    std::unique_ptr<uint8_t[]> data;
    size_t size = 0;
    uint8_t sha[kShaLen] = {};
};

int read_part(const std::string& path, Image& out)
{
    int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return fail(kNode, err(path));
    struct stat st;
    uint64_t size = 0;
    int rc = kOk;
    std::string why;
    if (fstat(fd, &st) != 0 || !S_ISBLK(st.st_mode) || ioctl(fd, BLKGETSIZE64, &size) != 0 || !size || size > kHeld) {
        rc = kNode;
        why = path + " is no partition of up to " + std::to_string(kHeld) + " bytes";
    } else {
        out.size = (size_t)size;
        out.data.reset(new (std::nothrow) uint8_t[out.size]);
        if (!out.data || !read_at(fd, out.data.get(), out.size, 0)) {
            rc = kWrite;
            why = out.data ? err("read " + path) : "no memory for " + path;
        }
    }
    close(fd);
    if (rc != kOk)
        return fail(rc, why);
    sha256(out.data.get(), out.size, out.sha);
    return kOk;
}

int fit(const Image& m, const std::string& name, bool& fits)
{
    std::string sums;
    if (read_reg(kSums, kSumsMax, sums) <= 0)
        return fail(kFile, std::string(kSums) + " not read");
    DIR* d = opendir(kMods);
    if (!d)
        return fail(kFile, err(kMods));
    std::vector<fd::FitFile> own;
    bool ok = true;
    while (dirent* e = readdir(d)) {
        std::string n = e->d_name;
        if (n.size() <= 3 || n.compare(n.size() - 3, 3, ".ko") != 0)
            continue;
        own.push_back({n, ""});
        ok = read_reg(std::string(kMods) + "/" + n, kModMax, own.back().data) > 0 && ok;
    }
    closedir(d);
    if (!ok || own.empty())
        return fail(kFile, std::string("modules in ") + kMods + " not read");
    fd::FitResult r = fd::vendor_fits(m.data.get(), m.size, sums, own);
    if (r.fit == fd::Fit::Fault)
        return fail(kFile, r.why);
    fits = r.fit == fd::Fit::Yes;
    for (const std::string& note : r.notes)
        say(name + ": " + note);
    if (fits)
        say(name + " fits, " + std::to_string(r.mods) + " modules, " + std::to_string(r.sums) + " sums, " +
            std::to_string(r.own) + " modules of ours");
    else
        printf("kept: %s\n", r.why.c_str());
    return kOk;
}

int fits_verb(const std::string& from)
{
    Image m;
    bool fits = false;
    std::string src = std::string("/dev/block/by-name/") + kTree[kVendor] + "_" + from;
    int rc = read_part(src, m);
    if (rc == kOk)
        rc = fit(m, src, fits);
    if (rc != kOk)
        return finish(rc);
    if (fits)
        printf("fits\n");
    return kOk;
}

int follow(const std::string& from)
{
    constexpr size_t kn = std::size(kTree);
    std::string slot, src[kn], dst[kn];
    Image want[kn], was[kn];
    int rc = slot_of(slot);
    if (rc != kOk || slot == "_" + from) {
        if (rc == kOk)
            printf("same\n");
        return rc == kOk ? kOk : finish(rc);
    }
    for (size_t i = 0; i < kn; i++) {
        src[i] = std::string("/dev/block/by-name/") + kTree[i] + "_" + from;
        dst[i] = std::string("/dev/block/by-name/") + kTree[i] + slot;
        if ((rc = read_part(src[i], want[i])) != kOk || (rc = read_part(dst[i], was[i])) != kOk)
            return finish(rc);
        if (want[i].size != was[i].size)
            return finish(fail(kNode, src[i] + " and " + dst[i] + " differ in size"));
    }
    bool fits = memcmp(want[kVendor].sha, was[kVendor].sha, kShaLen) == 0;
    if (!fits && (rc = fit(want[kVendor], src[kVendor], fits)) != kOk)
        return finish(rc);
    if (!fits)
        return kOk;
    auto put = [&](const Image& m, size_t i, const std::string& name) {
        int r = write_image(m.data.get(), m.size, m.sha, dst[i], name, kPartBad);
        return r == kPartBad ? write_image(m.data.get(), m.size, m.sha, dst[i], name, kPartBad) : r;
    };
    bool diff[kn] = {}, copied = false;
    for (size_t i = 0; i < kn && rc == kOk; i++) {
        diff[i] = memcmp(want[i].sha, was[i].sha, kShaLen) != 0;
        if (!diff[i])
            continue;
        copied = true;
        rc = put(want[i], i, src[i]);
        if (rc == kOk)
            say(dst[i] + " now holds " + src[i] + ", sha256 " + hex(want[i].sha, kShaLen));
    }
    for (size_t i = 0; i < kn && rc != kOk; i++) {
        if (diff[i])
            say(dst[i] + (put(was[i], i, "its bytes before") == kOk ? " holds" : " does not hold") +
                " its bytes from before");
    }
    if (rc != kOk)
        return finish(rc);
    printf(copied ? "copied\n" : "same\n");
    return kOk;
}

int flash(int in, const std::string& file, const fd::UptEntry& e, const std::string& path, int miss)
{
    uint8_t sha[kShaLen];
    int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return fail(kNode, err(path));
    bool ok = sha_at(fd, 0, e.size, sha);
    int er = errno;
    close(fd);
    errno = er;
    if (!ok)
        return fail(kWrite, err("read " + path));
    return memcmp(sha, e.sha, kShaLen) == 0 ? kOk : write_entry(in, file, e, path, miss);
}

int swap()
{
    std::string cur = data + "/rootfs", old = data + "/rootfs.old", fresh = data + "/rootfs.new";
    bool have = !none(cur);
    int rc = have ? mounts_ok() : kOk;
    if (rc != kOk)
        return rc;
    if (have && !rm_in_data("rootfs.old"))
        return fail(kWrite, err("remove " + old));
    if (have && rename(cur.c_str(), old.c_str()) != 0)
        return fail(kWrite, err("rename " + cur));
    if (rename(fresh.c_str(), cur.c_str()) != 0) {
        int e = errno;
        if (have)
            rename(old.c_str(), cur.c_str());
        errno = e;
        return fail(kWrite, err("rename " + fresh));
    }
    if (!fd::fsync_dir(data))
        return fail(kWrite, err("fsync " + data));
    if (mounts_ok() != kOk)
        say(old + " not removed");
    else if (!rm_in_data("rootfs.old") || !fd::fsync_dir(data))
        say(err("remove " + old));
    return kOk;
}

int install_fd(int in, const std::string& file, const Record* rec, bool older)
{
    Pack k;
    int rc = check_pack(in, file, k, older);
    if (rc != kOk)
        return rc;
    uint32_t left = 0;
    std::string lf = data + "/funeos/fw.left", ls;
    if (older && floor_of(left) == kOk && left > k.st.seq) {
        ls = std::to_string(left) + "\n";
        if (!fd::write_atomic(lf, ls.data(), ls.size(), lf + ".tmp", 0600))
            say(err("write " + lf));
    }
    if (rec && (memcmp(rec->sha, k.sha, kShaLen) != 0 || rec->seq != k.st.seq))
        return fail(kRecord, upd + "/apply names other bytes than " + file);
    std::string slot;
    if ((rc = slot_of(slot)) != kOk)
        return rc;
    const fd::UptEntry& bootimg = k.head.e[kBoot];
    const fd::UptEntry& initimg = k.head.e[kInitboot];
    const fd::UptEntry& tree = k.head.e[kRootfs];
    std::string by = "/dev/block/by-name/", ib = by + "init_boot" + slot, bt = by + "boot" + slot;
    if ((rc = part_fits(ib, initimg)) != kOk || (rc = part_fits(bt, bootimg)) != kOk || (rc = mounts_ok()) != kOk)
        return rc;
    std::string fresh = data + "/rootfs.new", mark = fresh + "/.complete", sum = hex(tree.sha, kShaLen) + "\n", have;
    bool reuse = read_reg(mark, 128, have) > 0 && have == sum;
    if (!reuse) {
        bool unmarked = unlink(mark.c_str()) == 0 ? fd::fsync_dir(fresh) : errno == ENOENT || errno == ENOTDIR;
        if (!unmarked || !rm_in_data("rootfs.new"))
            return fail(kUnpack, err("remove " + fresh));
    }
    step(0);
    if (!reuse) {
        struct statvfs v;
        if (statvfs(data.c_str(), &v) != 0)
            return fail(kSpace, err("statvfs " + data));
        uint64_t room = (uint64_t)v.f_bavail * v.f_frsize, need = tree.size * fd::kM500UnpackFactor;
        if (room < need)
            return fail(kSpace, data + " has " + std::to_string(room) + " bytes free, the rootfs needs " +
                                    std::to_string(need));
        if ((rc = unpack(in, file, tree, fresh)) != kOk) {
            if (!rm_in_data("rootfs.new"))
                say(err("remove " + fresh));
            return rc;
        }
        sync();
        if (!fd::write_atomic(mark, sum.data(), sum.size(), mark + ".tmp", 0644))
            return fail(kUnpack, err("write " + mark));
    }
    if ((rc = clear_slot(slot.substr(1))) != kOk)
        return rc;
    step(1);
    if ((rc = flash(in, file, bootimg, bt, kPartBad)) == kPartBad)
        rc = write_entry(in, file, bootimg, bt, kPartBad);
    if (rc != kOk)
        return kPartBad;
    step(2);
    if ((rc = flash(in, file, initimg, ib, kPartBad)) == kPartBad)
        rc = write_entry(in, file, initimg, ib, kPartBad);
    if (rc != kOk)
        return kPartBad;
    step(3);
    if ((rc = swap()) != kOk)
        return rc;
    std::string fl = upd + "/floor", seq = std::to_string(k.st.seq) + "\n";
    if (!fd::write_atomic(fl, seq.data(), seq.size(), fl + ".tmp", 0600))
        say(err("write " + fl));
    return kOk;
}

int install_locked(const std::string& file, const Record* rec, bool older)
{
    int in = open_pack(file);
    if (in < 0)
        return kFile;
    int rc = install_fd(in, file, rec, older);
    close(in);
    return rc;
}

int next_try(const std::string& tries)
{
    std::string s;
    uint32_t n = 0;
    int r = read_reg(tries, 64, s);
    if (r < 0 || (r > 0 && !seq_of(fd::trim(s), n)))
        return fail(kRecord, tries + " not read as a count");
    if (n >= kTryMax)
        return fail(kTries, "apply ran " + std::to_string(n) + " times with no result");
    s = std::to_string(n + 1) + "\n";
    if (!fd::write_atomic(tries, s.data(), s.size(), tries + ".tmp", 0600))
        return fail(kFile, err("write " + tries));
    return kOk;
}

int apply_locked(const std::string& rec)
{
    std::string line, tries = upd + "/tries";
    Record want;
    bool parsed = false;
    if (read_reg(rec, 4096, line) > 0) {
        std::vector<std::string> f = split_words(fd::trim(line.substr(0, line.find('\n'))).c_str());
        bool seq = f.size() >= 2 && seq_of(f[1], want.seq);
        want.older = f.size() == 4 && f[3] == "older";
        parsed = seq && (f.size() == 3 || want.older) && f[0] == "apply" && unhex(f[2], want.sha);
    }
    int rc = parsed ? next_try(tries) : fail(kRecord, rec + " not read as apply SEQ SHA256 [older]");
    if (rc == kOk)
        rc = install_locked(upd + "/" + kPack.file, &want, want.older);
    std::string out = (rc == kOk ? std::string("ok ") : std::string("fail ") + word(rc) + " ") +
                      std::to_string(want.seq) + "\n";
    if (!fd::write_atomic(upd + "/result", out.data(), out.size(), upd + "/result.tmp", 0600))
        say(err("write " + upd + "/result"));
    for (const std::string& p : {rec, tries})
        if (rc != kPartBad && unlink(p.c_str()) != 0 && errno != ENOENT)
            say(err("remove " + p));
    if (!fd::fsync_dir(upd))
        say(err("fsync " + upd));
    return rc;
}

int apply_verb()
{
    std::string rec = upd + "/apply";
    int rc = none(rec) ? kOk : lock();
    bool left = rc == kOk && !none(rec);
    if (left)
        rc = apply_locked(rec);
    unlock();
    if (rc == kOk && !left) {
        printf("none\n");
        return kOk;
    }
    return finish(rc);
}

}

int main(int argc, char** argv)
{
    bool older = argc == 4 && !strcmp(argv[2], "--older");
    if (argc != 3 && !older)
        return usage();
    std::string verb = argv[1], arg = argv[argc - 1];
    if (older && verb != "install")
        return usage();
    if (verb == "apply") {
        if (!abs_ok(arg))
            return usage();
        data = arg;
    } else if (verb == "follow" || verb == "fits") {
        if (arg != "a" && arg != "b")
            return usage();
        return verb == "fits" ? fits_verb(arg) : follow(arg);
    } else if (verb != "install") {
        return usage();
    }
    upd = data + "/funeos/update";
    signal(SIGPIPE, SIG_IGN);
    umask(022);
    struct stat ds;
    if (lstat(data.c_str(), &ds) != 0 || !S_ISDIR(ds.st_mode))
        return finish(fail(kFile, data + " is not a dir"));
    if (verb == "apply")
        return apply_verb();
    int rc = lock();
    if (rc == kOk) {
        rc = install_locked(arg, nullptr, older);
        unlock();
    }
    return finish(rc);
}
