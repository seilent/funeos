#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <dirent.h>
#include <fcntl.h>
#include <string>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>
#include <vector>

#include "../board/board.h"
#include "../core/ifaces.h"
#include "../lib/cards.h"
#include "../lib/instwords.h"
#include "../lib/util.h"
#include "../sig/sig.h"

using namespace fd::sig;

namespace {

enum Exit {
    kOk = 0,
    kUnsigned = 1,
    kSignature = 2,
    kKey = 3,
    kBoard = 4,
    kSize = 5,
    kOlder = 6,
    kFile = 7,
    kFirmware = 8,
    kPin = 9,
    kTrust = 10,
    kDev = 11,
    kSpace = 12,
    kChanged = 13,
    kBusy = 15,
    kUsage = 64
};

enum PickExit { kRun = 0, kNone = 1, kOffPin = 3, kUnread = 4, kDamaged = 5 };

constexpr size_t kBlock = 128u << 10;
constexpr uint64_t kHoldSpan = 2u << 20;
constexpr int64_t kHoldCapS = 30 * 60;
constexpr int kRmDepth = 64;
constexpr const char* kTrusts[] = {"release", "fwtest", "testkey"};
constexpr bool kGlForm = fd::board::kBackend == fd::board::BackendKind::Gl;
#ifdef FD_GL
constexpr gid_t kGlGid = (gid_t)fd::board::kGlId;
#else
constexpr gid_t kGlGid = 0;
static_assert(!kGlForm, "a GL board names its gl account");
#endif

std::string root, data, slot, etc, run;
bool dev_log = false, held = false;
std::string hold;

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

const char* word(int rc)
{
    static const std::vector<std::string> words = split_words(fd::kPlslotWords);
    size_t at = rc == kBusy ? kChanged + 1 : (size_t)rc;
    return rc >= kOk && (rc <= kChanged || rc == kBusy) && at < words.size() ? words[at].c_str() : "usage";
}

std::string fune(bool quiet) { return (quiet ? std::string(fd::kHandoffQuiet) + " " : std::string()) + "fune "; }

const char* refusal_text(int rc)
{
    switch (rc) {
    case kSpace:
        return "not enough room on the unit";
    case kSignature:
    case kSize:
        return "file damaged";
    case kTrust:
        return "not for this firmware";
    }
    return "the file did not read";
}

int usage()
{
    fprintf(stderr, "usage: funeos-plslot [--data DIR] list FILE...\n"
                    "       funeos-plslot [--data DIR] check FILE [--board BOARD --pin HEX]\n"
                    "       funeos-plslot [--data DIR] check --back FILE\n"
                    "       funeos-plslot [--data DIR] check --running FILE\n"
                    "       funeos-plslot [--data DIR] fit SIZE NEED\n"
                    "       funeos-plslot [--data DIR] pick\n"
                    "       funeos-plslot [--data DIR] install [--quiet | --back] [--card DIR] BOARD PATH VERSION "
                    "SEQ SIZE MTIME NEED\n"
                    "       funeos-plslot [--data DIR] remove WHY\n"
                    "       funeos-plslot [--data DIR] clean\n");
    return kUsage;
}

void note(const std::string& s)
{
    std::string l = "plslot: " + s + "\n";
    int fd = open((run + "/funeos.log").c_str(), O_WRONLY | O_APPEND | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0 || write(fd, l.data(), l.size()) != (ssize_t)l.size())
        fputs(l.c_str(), stderr);
    if (fd >= 0)
        close(fd);
}

void info(const std::string& s)
{
    if (dev_log)
        note(s);
}

int done(int rc, const std::string& line)
{
    printf("%s\n", line.c_str());
    return rc;
}

int refuse(int rc, const std::string& what)
{
    note(what + " refused, " + word(rc));
    return done(rc, word(rc));
}

int64_t now_s()
{
    timespec t{};
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec;
}

bool none(const std::string& p)
{
    struct stat st;
    return lstat(p.c_str(), &st) != 0 && errno == ENOENT;
}

bool owned_dir(const std::string& p, struct stat* out = nullptr)
{
    struct stat st;
    if (lstat(p.c_str(), &st) != 0 || !S_ISDIR(st.st_mode) || st.st_uid != geteuid() || (st.st_mode & 022))
        return false;
    if (out)
        *out = st;
    return true;
}

bool digits(const std::string& s, size_t max, uint64_t& v)
{
    if (s.empty() || s.size() > max || s.find_first_not_of("0123456789") != std::string::npos)
        return false;
    v = strtoull(s.c_str(), nullptr, 10);
    return true;
}

bool seq_of(const std::string& s, uint32_t& v)
{
    uint64_t n = 0;
    if (!digits(s, 10, n) || n > 0xffffffffull)
        return false;
    v = (uint32_t)n;
    return true;
}

bool hex16(const std::string& s, uint8_t* out)
{
    if (s.size() != 2 * kPinLen || s.find_first_not_of("0123456789abcdef") != std::string::npos)
        return false;
    for (size_t i = 0; i < kPinLen; i++)
        out[i] = (uint8_t)strtoul(s.substr(2 * i, 2).c_str(), nullptr, 16);
    return true;
}

bool abs_ok(const std::string& p)
{
    return p.size() > 1 && p[0] == '/' && p.back() != '/' && p.find("//") == p.npos && p.find("/./") == p.npos &&
           p.find("/../") == p.npos && p.compare(p.size() - 2, 2, "/.") != 0 &&
           (p.size() < 3 || p.compare(p.size() - 3, 3, "/..") != 0);
}

bool rel_path(const std::string& p)
{
    return !p.empty() && p[0] != '/' && p.find('\0') == std::string::npos &&
           ("/" + p + "/").find("/../") == std::string::npos;
}

bool free_bytes(uint64_t& n)
{
    struct statvfs v;
    if (statvfs(data.c_str(), &v) != 0)
        return false;
    n = (uint64_t)v.f_bavail * v.f_frsize;
    return true;
}

bool read_at(int fd, void* p, size_t n, uint64_t off)
{
    uint8_t* d = (uint8_t*)p;
    while (n > 0) {
        ssize_t r = pread(fd, d, n, (off_t)off);
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0)
            return false;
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
        if (w <= 0)
            return false;
        s += w;
        off += (uint64_t)w;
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

std::string line_of(const std::string& path)
{
    std::string s;
    read_reg(path, 4096, s);
    return fd::trim(s.substr(0, s.find('\n')));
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

bool dent_ino(int dir, const char* name, ino_t& ino)
{
    int fd = openat(dir, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    DIR* d = fd < 0 ? nullptr : fdopendir(fd);
    if (!d) {
        if (fd >= 0)
            close(fd);
        return false;
    }
    bool found = false;
    while (dirent* e = readdir(d)) {
        if (strcmp(e->d_name, name) == 0) {
            ino = e->d_ino;
            found = true;
            break;
        }
    }
    closedir(d);
    return found;
}

int open_sub(int dir, const char* name, ino_t dent, dev_t dev)
{
    struct stat ps, st, fs, up;
    if (fstat(dir, &ps) != 0 || fstatat(dir, name, &st, AT_SYMLINK_NOFOLLOW) != 0 || !S_ISDIR(st.st_mode) ||
        st.st_dev != dev || st.st_ino != dent)
        return -1;
    int fd = openat(dir, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd >= 0 && (fstat(fd, &fs) != 0 || fs.st_dev != st.st_dev || fs.st_ino != st.st_ino ||
                    fstatat(fd, "..", &up, AT_SYMLINK_NOFOLLOW) != 0 || up.st_dev != ps.st_dev ||
                    up.st_ino != ps.st_ino)) {
        close(fd);
        return -1;
    }
    return fd;
}

bool rm_tree(int top, int dir, const char* name, ino_t dent, dev_t dev, int depth, int& done);

void rm_all(int top, int fd, dev_t dev, int depth, int& done)
{
    DIR* d = fdopendir(fd);
    if (!d) {
        close(fd);
        return;
    }
    for (int was = -1; was != done;) {
        was = done;
        rewinddir(d);
        while (dirent* e = readdir(d)) {
            if (strcmp(e->d_name, ".") && strcmp(e->d_name, ".."))
                rm_tree(top, dirfd(d), e->d_name, e->d_ino, dev, depth, done);
        }
    }
    closedir(d);
}

bool rm_tree(int top, int dir, const char* name, ino_t dent, dev_t dev, int depth, int& done)
{
    struct stat st;
    if (fstatat(dir, name, &st, AT_SYMLINK_NOFOLLOW) != 0)
        return errno == ENOENT;
    bool ok = false;
    if (!S_ISDIR(st.st_mode)) {
        ok = unlinkat(dir, name, 0) == 0;
    } else if (depth >= kRmDepth) {
        std::string up;
        for (int n = 0; up.empty() || fstatat(top, up.c_str(), &st, AT_SYMLINK_NOFOLLOW) == 0; n++)
            up = "up." + std::to_string(n);
        ok = errno == ENOENT && renameat(dir, name, top, up.c_str()) == 0;
    } else {
        int fd = open_sub(dir, name, dent, dev);
        if (fd >= 0)
            rm_all(top < 0 ? fd : top, fd, dev, depth + 1, done);
        ok = fd >= 0 && unlinkat(dir, name, AT_REMOVEDIR) == 0;
    }
    done += ok;
    return ok;
}

bool rm_at(int dir, const char* name, dev_t dev)
{
    struct stat st;
    ino_t ino = 0;
    if (fstatat(dir, name, &st, AT_SYMLINK_NOFOLLOW) != 0)
        return errno == ENOENT;
    if (S_ISDIR(st.st_mode) && !dent_ino(dir, name, ino))
        return false;
    int done = 0;
    return rm_tree(-1, dir, name, ino, dev, 0, done);
}

bool rm_entry(const char* name)
{
    struct stat ds;
    int dir = owned_dir(data, &ds) ? open(data.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC) : -1;
    bool ok = dir >= 0 && rm_at(dir, name, ds.st_dev);
    if (dir >= 0)
        close(dir);
    return ok;
}

bool hold_on()
{
    struct stat st;
    return lstat((data + "/dev/plhold").c_str(), &st) == 0;
}

void idle_hold(const char* point)
{
    if (hold != point)
        return;
    info(std::string("hold ") + point);
    for (int64_t t0 = now_s(); hold_on() && now_s() - t0 < kHoldCapS;)
        usleep(100000);
}

struct Unit {
    std::string board, build;
    uint8_t pin[kPinLen] = {};
    bool has_pin = false, has_seq = false, floors = true, floor_ok = true;
    uint32_t image_seq = 0, floor = 0;
    std::string trust;
};

bool floor_read(std::vector<FloorLine>& out)
{
    std::vector<int> skipped;
    if (floor_load(data + "/player.floor", out, &skipped) < 0)
        return false;
    for (int n : skipped)
        note("player.floor line " + std::to_string(n) + " skipped");
    return true;
}

bool floor_write(const std::vector<FloorLine>& lines)
{
    std::string s = floor_text(lines);
    return rm_entry("player.floor.tmp") &&
           fd::write_atomic(data + "/player.floor", s.data(), s.size(), data + "/player.floor.tmp", 0600);
}

bool floor_of(const std::string& build, uint32_t& v)
{
    std::vector<FloorLine> lines;
    v = 0;
    if (!floor_read(lines))
        return false;
    v = floor_seq(lines, build);
    return true;
}

bool floor_raise(const std::string& build, uint32_t seq)
{
    std::vector<FloorLine> lines;
    if (!floor_read(lines))
        return false;
    floor_put(lines, build, seq);
    return floor_write(lines);
}

bool left_read(std::vector<LeftLine>& out)
{
    std::string s;
    std::vector<int> skipped;
    out.clear();
    if (read_reg(data + "/player.left", kFloorMax, s) < 0) {
        note(std::string("player.left not read, ") + strerror(errno) + ", read as no lines");
        return false;
    }
    out = left_parse(s, &skipped);
    for (int n : skipped)
        note("player.left line " + std::to_string(n) + " skipped");
    return true;
}

bool left_write(const std::vector<LeftLine>& lines)
{
    std::string s = left_text(lines);
    return rm_entry("player.left.tmp") &&
           fd::write_atomic(data + "/player.left", s.data(), s.size(), data + "/player.left.tmp", 0600);
}

bool left_add(const LeftLine& l)
{
    std::vector<LeftLine> lines;
    if (!left_read(lines) && !rm_entry("player.left"))
        return false;
    left_put(lines, l);
    return left_write(lines);
}

bool left_clear(const std::string& build, uint32_t seq)
{
    std::vector<LeftLine> lines;
    if (!left_read(lines))
        return rm_entry("player.left");
    auto it = std::find_if(lines.begin(), lines.end(), [&](const LeftLine& l) { return l.build == build; });
    if (it == lines.end() || it->seq >= seq)
        return true;
    left_drop(lines, build);
    return left_write(lines);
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

bool slot_read(PlStatement& st, std::string& raw)
{
    return read_reg(slot + "/statement", kPlStatementMax, raw) > 0 &&
           parse_pl((const uint8_t*)raw.data(), raw.size(), st) && version_ok(st.version);
}

bool went_put(const std::string& line)
{
    std::string s = line + "\n";
    return rm_entry("player.went.tmp") &&
           fd::write_atomic(data + "/player.went", s.data(), s.size(), data + "/player.went.tmp", 0600);
}

bool drop_sends()
{
    PlStatement st;
    std::string raw, went;
    bool have = slot_read(st, raw);
    uint8_t pin[kPinLen];
    std::string build = have ? hex(st.pin, kPinLen) : line_of(etc + "/build");
    if (!have && !hex16(build, pin))
        build.clear();
    if (!have && !none(slot))
        note(build.empty() ? "slot statement unread, no player.left or player.went line"
                           : "slot statement unread, no player.left line");
    uint32_t top = 0;
    for (const char* r : {"player.armed", "player.go"}) {
        std::vector<std::string> f = split_words(line_of(data + "/" + r).c_str());
        uint32_t seq = 0;
        std::string v = f.size() == 3 && seq_of(f[2], seq) && seq ? pl_store_version(f[0], fd::board::kName) : "";
        if (!build.empty() && !v.empty() && seq >= top) {
            went = went_text({build, v, "back", seq});
            top = seq;
        }
    }
    WentLine was;
    if (!went.empty() && went_parse(line_of(data + "/player.went"), was) && was.build == build && was.word == "back" &&
        was.seq > top)
        went.clear();
    if ((!went.empty() && !went_put(went)) || !rm_entry("player.go") || !rm_entry("player.armed"))
        return false;
    return !have || left_add({hex(st.pin, kPinLen), st.version, st.seq});
}

Unit unit()
{
    Unit u;
    u.board = fd::board::kName;
    u.build = line_of(etc + "/build");
    u.has_pin = hex16(u.build, u.pin);
    u.has_seq = seq_of(line_of(etc + "/seq"), u.image_seq);
    if (u.has_pin)
        u.floor_ok = floor_of(u.build, u.floor);
    u.trust = line_of(etc + "/trust");
    return u;
}

int seq_rc(const Unit& u, uint32_t seq)
{
    if (!u.floors)
        return kOk;
    if (!u.has_seq || !u.floor_ok)
        return kFile;
    return seq > u.image_seq && seq >= u.floor ? kOk : kOlder;
}

int exit_for(PlCheck c)
{
    switch (c) {
    case PlCheck::Ok:
        return kOk;
    case PlCheck::Unsigned:
        return kUnsigned;
    case PlCheck::File:
        return kFile;
    case PlCheck::Firmware:
        return kFirmware;
    case PlCheck::Key:
        return kKey;
    case PlCheck::Board:
        return kBoard;
    case PlCheck::Size:
        return kSize;
    case PlCheck::Layout:
    case PlCheck::Signature:
        break;
    }
    return kSignature;
}

int open_regular(const std::string& path, struct stat& st, int dir = AT_FDCWD)
{
    int fd = openat(dir, path.c_str(), O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
    if (fd >= 0 && (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode))) {
        close(fd);
        return -1;
    }
    return fd;
}

int statement(int fd, uint64_t size, const Unit& u, PlStatement& st)
{
    uint64_t elf = 0;
    int rc = exit_for(pl_read(fd, size, u.board.c_str(), kGlForm, st, elf));
    if (rc == kOk && (!version_ok(st.version) || !version_ok(st.pin_version)))
        rc = kSignature;
    if (rc == kOk && (!u.has_pin || memcmp(st.pin, u.pin, kPinLen) != 0))
        rc = kPin;
    return rc;
}

std::string named(const PlStatement& st)
{
    return st.version + " " + std::to_string(st.seq) + " " + st.pin_version;
}

std::string raw_of(const PlStatement& st) { return st.body + std::string((const char*)st.sig, kSigLen); }

bool allowed(const Unit& u, const PlStatement& st, const PrevLine& a)
{
    uint8_t h[kShaLen];
    std::string raw = raw_of(st);
    sha256(raw.data(), raw.size(), h);
    return u.has_pin && u.has_seq && u.floor_ok && a.build == u.build && a.seq == st.seq &&
           a.sha == hex(h, kShaLen) && st.seq > u.image_seq;
}

bool prev_allows(const Unit& u, const PlStatement& st)
{
    PrevLine p;
    return prev_parse(line_of(data + "/player.prev"), p) && allowed(u, st, p);
}

bool named_allowed(const Unit& u, const PlStatement& st, std::string& line)
{
    PrevLine a;
    if (!allow_parse(line_of(data + "/player.allow"), a) || !allowed(u, st, a))
        return false;
    line = allow_text(a) + "\n";
    return true;
}

bool back_allowed(const Unit& u, const PlStatement& st, std::string& line)
{
    PrevLine a, p;
    if (!allow_parse(line_of(data + "/player.allow"), a) || !prev_parse(line_of(data + "/player.prev"), p) ||
        a.build != p.build || a.seq != p.seq || a.sha != p.sha || !allowed(u, st, a))
        return false;
    line = allow_text(a) + "\n";
    return true;
}

bool runs(const PlStatement& st)
{
    PlStatement now;
    std::string raw;
    return slot_read(now, raw) && raw == raw_of(st);
}

struct Scan {
    uint8_t sha[kShaLen] = {};
    int marks = 0;
    std::string cls;
};

bool scan(int fd, uint64_t size, Scan& s)
{
    Sha256 h;
    std::vector<uint8_t> buf(kBlock);
    char line[24];
    size_t n = 0;
    bool over = false;
    auto end = [&] {
        for (const char* c : kTrusts) {
            std::string m = std::string("funeos-trust ") + c;
            if (!over && n == m.size() && memcmp(line, m.data(), n) == 0) {
                s.marks++;
                s.cls = c;
            }
        }
        n = 0;
        over = false;
    };
    for (uint64_t at = 0; at < size;) {
        size_t k = (size_t)std::min<uint64_t>(kBlock, size - at);
        if (!read_at(fd, buf.data(), k, at))
            return false;
        h.add(buf.data(), k);
        for (size_t i = 0; i < k; i++) {
            if (buf[i] == '\n')
                end();
            else if (n < sizeof line)
                line[n++] = (char)buf[i];
            else
                over = true;
        }
        at += k;
    }
    end();
    h.end(s.sha);
    return true;
}

int elf_check(int fd, const PlStatement& st, const std::string& trust)
{
    Scan s;
    if (!scan(fd, st.size, s))
        return kFile;
    if (memcmp(s.sha, st.sha, kShaLen) != 0)
        return kSignature;
    return s.marks == 1 && s.cls == trust ? kOk : kTrust;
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

int helper_check(int fd, const PlStatement& st, uint64_t from)
{
    uint8_t sha[kShaLen];
    if (!sha_at(fd, from, st.helper_size, sha))
        return kFile;
    return memcmp(sha, st.helper_sha, kShaLen) == 0 ? kOk : kSignature;
}

int notes_check(int fd, const PlStatement& st, std::string& out)
{
    out.assign(st.notes_size, '\0');
    if (!read_at(fd, &out[0], out.size(), st.size))
        return kFile;
    Sha256 h;
    uint8_t sha[kShaLen];
    h.add(out.data(), out.size());
    h.end(sha);
    std::string why = memcmp(sha, st.notes_sha, kShaLen) == 0 ? changes_problem(out.data(), out.size(), st.version)
                                                              : "sha256";
    if (why.empty())
        return kOk;
    note("notes of " + st.version + " refused, " + why);
    return kSize;
}

int list(int argc, char** argv)
{
    if (argc < 3)
        return usage();
    Unit u = unit();
    for (int i = 2; i < argc; i++) {
        struct stat fs;
        PlStatement st;
        int fd = open_regular(argv[i], fs);
        int rc = fd < 0 ? kFile : statement(fd, (uint64_t)fs.st_size, u, st);
        if (fd >= 0)
            close(fd);
        if (rc == kOk)
            rc = seq_rc(u, st.seq);
        if (rc == kOk || rc == kPin || rc == kOlder)
            printf("%s %s\n", word(rc), named(st).c_str());
        else
            printf("%s\n", word(rc));
        fflush(stdout);
    }
    return kOk;
}

int check(int argc, char** argv)
{
    bool back = argc == 4 && !strcmp(argv[2], "--back"), running = argc == 4 && !strcmp(argv[2], "--running");
    if (argc != 3 && argc != 7 && !back && !running)
        return usage();
    const char* file = back || running ? argv[3] : argv[2];
    Unit u;
    if (argc == 7) {
        if (strcmp(argv[3], "--board") || strcmp(argv[5], "--pin") || !*argv[4])
            return usage();
        u.board = argv[4];
        u.build = argv[6];
        u.has_pin = hex16(u.build, u.pin);
        if (!u.has_pin)
            return usage();
        u.floors = false;
        u.trust = "release";
    } else {
        u = unit();
    }
    struct stat fs;
    PlStatement st;
    int fd = open_regular(file, fs);
    if (fd < 0)
        return done(kFile, word(kFile));
    std::string notes;
    int rc = statement(fd, (uint64_t)fs.st_size, u, st);
    if (rc == kOk)
        rc = u.trust.empty() ? kTrust : elf_check(fd, st, u.trust);
    if (rc == kOk)
        rc = notes_check(fd, st, notes);
    if (rc == kOk && kGlForm)
        rc = helper_check(fd, st, st.size + st.notes_size);
    close(fd);
    if (rc == kOk && !(back ? prev_allows(u, st) : running && runs(st)))
        rc = seq_rc(u, st.seq);
    std::string allow;
    if (rc == kOlder && !back && !running && named_allowed(u, st, allow))
        rc = kOk;
    if (rc != kOk)
        return done(rc, word(rc));
    printf("ok %s\n%s", named(st).c_str(), notes.c_str());
    return kOk;
}

int lock()
{
    std::string lk = run + "/plslot.lock", me = std::to_string(getpid());
    for (int i = 0; i < 4; i++) {
        if (mkdir(lk.c_str(), 0700) == 0) {
            if (fd::write_atomic(lk + "/pid", me.data(), me.size(), lk + "/pid." + me, 0600)) {
                held = true;
                return kOk;
            }
            rm_dir(lk);
            note("lock not written");
            return kFile;
        }
        int e = errno;
        if (e == ENOENT && mkdir(run.c_str(), 0755) == 0)
            continue;
        if (e != EEXIST) {
            note(std::string("lock not made, ") + strerror(e));
            return kFile;
        }
        std::string p = fd::trim(fd::read_small(lk + "/pid"));
        struct stat ls;
        if (p.empty() && lstat(lk.c_str(), &ls) == 0) {
            time_t now = time(nullptr);
            if (ls.st_mtime > now) {
                utimensat(AT_FDCWD, lk.c_str(), nullptr, AT_SYMLINK_NOFOLLOW);
                return kBusy;
            }
            if (now - ls.st_mtime < 60)
                return kBusy;
        }
        std::string cmd = p.empty() || p.find_first_not_of("0123456789") != std::string::npos
                              ? ""
                              : fd::read_small("/proc/" + p + "/cmdline");
        for (size_t a = 0, w = 0; w < 2 && a < cmd.size(); w++) {
            size_t b = std::min(cmd.find('\0', a), cmd.size());
            std::string arg = cmd.substr(a, b - a);
            if (arg == "funeos-plslot" || (arg.size() > 14 && arg.compare(arg.size() - 14, 14, "/funeos-plslot") == 0))
                return kBusy;
            a = b + 1;
        }
        std::string s = lk + ".stale." + me;
        if (rename(lk.c_str(), s.c_str()) != 0)
            return kBusy;
        if (fd::trim(fd::read_small(s + "/pid")) != p) {
            if (none(lk))
                rename(s.c_str(), lk.c_str());
            return kBusy;
        }
        rm_dir(s);
        note("stale lock of " + (p.empty() ? std::string("no pid") : p) + " removed");
    }
    return kBusy;
}

void unlock()
{
    std::string lk = run + "/plslot.lock";
    if (held && fd::trim(fd::read_small(lk + "/pid")) == std::to_string(getpid()))
        rm_dir(lk);
    held = false;
}

bool result(const std::string& line)
{
    std::string s = line + "\n";
    return rm_entry("player.result.tmp") &&
           fd::write_atomic(data + "/player.result", s.data(), s.size(), data + "/player.result.tmp", 0600);
}

constexpr const char* kBackRecords[] = {"player.prev", "player.prev.next", "player.allow", "player.back"};

int remove_locked(const std::string& why)
{
    struct stat ds, ss;
    auto sync = [](int f) { return fsync(f) == 0 || errno == EINVAL; };
    if (!owned_dir(data, &ds))
        return kFile;
    int dir = open(data.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    bool ok = dir >= 0 && rm_at(dir, "player.gone", ds.st_dev) && rm_at(dir, "player.new", ds.st_dev);
    bool drop = why == "user" || why == "rescue";
    if (ok && fstatat(dir, "player", &ss, AT_SYMLINK_NOFOLLOW) == 0) {
        if (S_ISDIR(ss.st_mode)) {
            ino_t ino = 0;
            int sd = dent_ino(dir, "player", ino) ? open_sub(dir, "player", ino, ds.st_dev) : -1;
            ok = sd >= 0 && rm_at(sd, "funeos", ds.st_dev) && sync(sd);
            if (sd >= 0)
                close(sd);
            ok = ok && (!drop || drop_sends());
            if (ok)
                idle_hold("remove");
            ok = ok && renameat(dir, "player", dir, "player.gone") == 0 && sync(dir) &&
                 rm_at(dir, "player.gone", ds.st_dev);
        } else {
            ok = (!drop || drop_sends()) && unlinkat(dir, "player", 0) == 0;
        }
    } else if (ok && errno != ENOENT) {
        ok = false;
    } else if (ok && drop) {
        ok = drop_sends();
    }
    ok = ok && sync(dir);
    if (dir >= 0)
        close(dir);
    if (!ok)
        return kFile;
    info("removed, " + why);
    return kOk;
}

int remove_verb(int argc, char** argv)
{
    std::vector<std::string> whys = split_words(fd::kRemoveWhys);
    if (argc != 3 || std::find(whys.begin(), whys.end(), argv[2]) == whys.end())
        return usage();
    bool flash = !strcmp(argv[2], "flash"), empty = none(slot) && none(slot + ".new") && none(slot + ".gone");
    bool recs = false;
    for (const char* n : kBackRecords)
        recs = recs || (flash && !none(data + "/" + n));
    if (empty && !recs)
        return done(kOk, "none");
    int rc = lock();
    std::string left;
    for (const char* n : kBackRecords)
        if (rc == kOk && recs && !rm_entry(n))
            left += (left.empty() ? "" : ", ") + std::string(n);
    if (!left.empty()) {
        note("remove flash: go back records left: " + left);
        rc = kFile;
    }
    if (rc == kOk && !empty)
        rc = remove_locked(argv[2]);
    unlock();
    return rc == kOk ? done(kOk, empty ? "none" : "removed") : refuse(rc, std::string("remove ") + argv[2]);
}

int clean_locked()
{
    std::string job = data + "/player.job";
    bool ok = true;
    for (const char* n : {"player.floor.tmp", "player.job.tmp", "player.result.tmp", "player.left.tmp",
                          "player.prev.next.tmp", "player.new", "player.gone"})
        ok = rm_entry(n) && ok;
    std::string next = data + "/player.prev.next";
    if (!none(next))
        ok = (none(slot) ? rename(next.c_str(), (data + "/player.prev").c_str()) == 0 : rm_entry("player.prev.next")) &&
             ok;
    if (!none(job)) {
        std::string j = line_of(job), v;
        uint32_t seq = 0;
        std::string q = std::string(" ") + fd::kHandoffQuiet;
        bool quiet = j.size() > q.size() && j.compare(j.size() - q.size(), q.size(), q) == 0;
        if (quiet)
            j.resize(j.size() - q.size());
        size_t sp = j.rfind(' ');
        if (j.compare(0, 8, "install ") == 0 && sp != std::string::npos && sp > 8)
            v = j.substr(8, sp - 8);
        bool parsed = version_ok(v) && seq_of(j.substr(sp + 1), seq);
        std::string b;
        PlStatement st;
        bool in = parsed && read_reg(slot + "/statement", kPlStatementMax, b) > 0 &&
                  parse_pl((const uint8_t*)b.data(), b.size(), st) && st.version == v;
        std::string build = line_of(etc + "/build");
        uint8_t pin[kPinLen];
        if (in && !(hex16(build, pin) &&
                    (memcmp(st.pin, pin, kPinLen) != 0 || (floor_raise(build, st.seq) && left_clear(build, st.seq))))) {
            note("floor not raised for " + v);
            return kFile;
        }
        if (!parsed)
            note("player.job unreadable");
        else if (!result(fune(quiet) + v + (in ? " installed" : " install cut off")))
            ok = false;
        ok = rm_entry("player.job") && ok;
    }
    Unit u = unit();
    PrevLine p;
    if (u.has_pin && allow_parse(line_of(data + "/player.allow"), p) && p.build != u.build)
        ok = rm_entry("player.allow") && ok;
    if (u.has_pin && prev_parse(line_of(data + "/player.prev"), p) && p.build != u.build)
        for (const char* n : {"player.prev", "player.prev.next", "player.back"})
            ok = rm_entry(n) && ok;
    return fd::fsync_dir(data) && ok ? kOk : kFile;
}

int clean(int argc)
{
    if (argc != 2)
        return usage();
    int rc = lock();
    if (rc == kOk)
        rc = clean_locked();
    unlock();
    return rc == kOk ? done(kOk, "cleaned") : refuse(rc, "clean");
}

int unread(const char* why) { return done(kUnread, std::string("unread ") + why); }

int damaged(const char* why) { return done(kDamaged, std::string("damaged ") + why); }

int pick(int argc)
{
    if (argc != 2)
        return usage();
    struct stat ds, ss, fs, ns;
    if (none(slot))
        return done(kNone, "none");
    if (!owned_dir(data, &ds))
        return unread("data");
    if (!owned_dir(slot, &ss) || (ss.st_mode & 07777) != 0700)
        return damaged("file");
    if (lstat((slot + "/funeos").c_str(), &fs) != 0 || !S_ISREG(fs.st_mode) || fs.st_uid != geteuid() ||
        (fs.st_mode & (022 | S_ISUID | S_ISGID)) || fs.st_dev != ds.st_dev)
        return damaged("file");
    std::string b;
    PlStatement st;
    if (read_reg(slot + "/statement", kPlStatementMax, b) <= 0 || !parse_pl((const uint8_t*)b.data(), b.size(), st) ||
        !version_ok(st.version) || !version_ok(st.pin_version) || (!kGlForm && st.helper_size > 0))
        return damaged("statement");
    if ((uint64_t)fs.st_size != st.size)
        return damaged("size");
    std::string notes;
    if (lstat((slot + "/notes").c_str(), &ns) != 0 || !S_ISREG(ns.st_mode) || ns.st_uid != geteuid() ||
        (ns.st_mode & 022) || read_reg(slot + "/notes", kPlNotesMax, notes) <= 0 || notes.size() != st.notes_size ||
        !changes_problem(notes.data(), notes.size(), st.version).empty())
        return damaged("notes");
    if (st.board != fd::board::kName)
        return damaged("board");
    Unit u = unit();
    if (!u.has_pin)
        return unread("build");
    if (memcmp(st.pin, u.pin, kPinLen) != 0) {
        std::string again;
        int rc = lock();
        if (rc == kOk && (read_reg(slot + "/statement", kPlStatementMax, again) <= 0 || again != b))
            rc = kBusy;
        if (rc == kOk)
            rc = remove_locked("pin");
        for (const char* n : kBackRecords)
            if (rc == kOk && !rm_entry(n))
                note(std::string("pin removal: go back record left: ") + n);
        if (rc == kOk && !result("fune " + st.version + " removed: for fune " + st.pin_version))
            note("pin removal: no result written");
        unlock();
        if (rc == kBusy)
            return done(kBusy, word(kBusy));
        if (rc != kOk)
            return unread("remove");
        return done(kOffPin, "off pin " + st.pin_version);
    }
    if constexpr (kGlForm) {
        struct stat hs;
        if (st.helper_size == 0)
            return damaged("statement");
        if (lstat((slot + "/funeos-gl").c_str(), &hs) != 0 || !S_ISREG(hs.st_mode) || hs.st_uid != geteuid() ||
            hs.st_gid != kGlGid || (hs.st_mode & 07777) != 0750 || hs.st_dev != ds.st_dev)
            return damaged("file");
        if ((uint64_t)hs.st_size != st.helper_size)
            return damaged("size");
    }
    if (!u.has_seq)
        return unread("seq");
    if (!u.floor_ok)
        return unread("floor");
    PrevLine a;
    if (seq_rc(u, st.seq) != kOk && !(allow_parse(line_of(slot + "/allow"), a) && allowed(u, st, a)))
        return damaged("floor");
    if (u.trust.empty())
        return unread("trust");
    return done(kRun, fd::instwords::kPickRun + named(st));
}

struct Job {
    std::string board, path, version, card;
    uint32_t seq = 0;
    uint64_t size = 0, mtime = 0, need = 0;
    bool quiet = false, back = false, card_arg = false;
};

int failed(int rc, const Job& j, const std::string& step)
{
    if (!rm_entry("player.new"))
        note("install " + step + ": " + slot + ".new not removed");
    if (!result(fune(j.quiet) + j.version + " not installed: " + (j.quiet ? word(rc) : refusal_text(rc))))
        note("install " + step + ": no result written");
    if (!rm_entry("player.job") || !fd::fsync_dir(data))
        note("install " + step + ": player.job not removed");
    return refuse(rc, "install " + j.version + " step " + step);
}

int quit(int rc, const Job& j, const std::string& step)
{
    if (j.quiet && !result(fune(true) + j.version + " not installed: " + word(rc)))
        note("install " + step + ": no result written");
    return refuse(rc, "install " + j.version + " step " + step);
}

bool copy_hold(int in, int out, uint64_t at, uint64_t size, std::vector<uint8_t>& buf)
{
    if (!hold_on())
        return true;
    info("hold loop copy");
    for (int64_t t0 = now_s(); hold_on() && now_s() - t0 < kHoldCapS;) {
        for (uint64_t o = at; o < std::min(size, at + kHoldSpan); o += kBlock) {
            size_t n = (size_t)std::min<uint64_t>(kBlock, size - o);
            if (!read_at(in, buf.data(), n, o) || !write_at(out, buf.data(), n, o) || fsync(out) != 0)
                return false;
        }
    }
    return true;
}

bool floor_hold()
{
    if (hold != "floor" || !hold_on())
        return true;
    info("hold loop floor");
    for (int64_t t0 = now_s(); hold_on() && now_s() - t0 < kHoldCapS;) {
        std::vector<FloorLine> lines;
        if (!floor_read(lines) || !floor_write(lines))
            return false;
    }
    return true;
}

bool drop_caches()
{
    int fd = open("/proc/sys/vm/drop_caches", O_WRONLY | O_CLOEXEC);
    bool ok = fd >= 0 && write(fd, "3", 1) == 1;
    if (fd >= 0)
        ok = close(fd) == 0 && ok;
    return ok;
}

constexpr const char* kFontFiles[] = {"default.otf", "default.otf.src", "default.otf.tmp", "default.otf.src.tmp"};

int fonts_dir()
{
    int dir = open((data + "/fonts").c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    struct stat st;
    if (dir >= 0 && (fstat(dir, &st) != 0 || st.st_uid != geteuid())) {
        close(dir);
        errno = EPERM;
        return -1;
    }
    return dir;
}

uint64_t font_bytes()
{
    int dir = fonts_dir();
    if (dir < 0)
        return 0;
    uint64_t n = 0;
    struct stat st;
    for (const char* p : kFontFiles)
        if (fstatat(dir, p, &st, AT_SYMLINK_NOFOLLOW) == 0 && S_ISREG(st.st_mode))
            n += (uint64_t)st.st_blocks * 512;
    close(dir);
    return n;
}

int drop_fonts()
{
    int dir = fonts_dir();
    if (dir < 0)
        return errno == ENOENT ? 0 : -1;
    int n = 0;
    for (const char* p : kFontFiles)
        n += unlinkat(dir, p, 0) == 0;
    bool ok = n == 0 || fsync(dir) == 0;
    close(dir);
    return ok ? n : -1;
}

int copy_part(int in, int out, uint64_t from, uint64_t size, uint64_t floor, uint64_t& f1, bool& dropped, bool elf)
{
    std::vector<uint8_t> buf(kBlock);
    bool halfway = !elf;
    for (uint64_t at = 0; at < size;) {
        size_t n = (size_t)std::min<uint64_t>(kBlock, size - at);
        uint64_t before = 0, after = 0;
        if (!free_bytes(before))
            return kFile;
        if (before < n + floor) {
            if (dropped)
                return kSpace;
            dropped = true;
            int gone = drop_fonts();
            if (gone < 0)
                return kFile;
            if (gone > 0)
                note("font copy dropped for the player package");
            if (!free_bytes(after))
                return kFile;
            f1 += after > before ? after - before : 0;
            if (after < n + floor)
                return kSpace;
        }
        if (!halfway && at >= size / 2) {
            halfway = true;
            if (hold == "copy" && !copy_hold(in, out, at, size, buf))
                return kFile;
        }
        if (!read_at(in, buf.data(), n, from + at) || !write_at(out, buf.data(), n, at))
            return kFile;
        at += n;
    }
    return kOk;
}

int fit(uint64_t size, uint64_t need)
{
    struct stat ss, os, hs;
    if (lstat(slot.c_str(), &ss) != 0 || !S_ISDIR(ss.st_mode) || lstat((slot + "/funeos").c_str(), &os) != 0 ||
        !S_ISREG(os.st_mode))
        return kOk;
    uint64_t used = 0, f0 = 0, grow = size, have = 0, want = 0, old = (uint64_t)os.st_size;
    if (kGlForm && lstat((slot + "/funeos-gl").c_str(), &hs) == 0 && S_ISREG(hs.st_mode))
        old += (uint64_t)hs.st_size;
    if (!free_bytes(f0))
        return kFile;
    if (digits(line_of(slot + "/used"), 12, used) && used > 0 && old > 0 && used <= 2 * old) {
        if (__builtin_mul_overflow(used, size, &grow))
            return kSpace;
        grow /= old;
    } else {
        used = 0;
    }
    if (__builtin_add_overflow(f0, used, &have) || __builtin_add_overflow(have, font_bytes(), &have) ||
        __builtin_add_overflow(grow, need, &want) ||
        __builtin_add_overflow(want, fd::kPlayerGrowth + fd::kStageReserve, &want))
        return kSpace;
    return have >= want ? kOk : kSpace;
}

int install_locked(const Job& j)
{
    std::string fresh = slot + ".new", gone = slot + ".gone", job = data + "/player.job";
    if (!owned_dir(data))
        return quit(kFile, j, "0");
    int rc = clean_locked();
    if (rc != kOk)
        return quit(rc, j, "0");
    info("install 0");
    if (!none(data + "/dev/funeos") || (kGlForm && !none(data + "/dev/funeos-gl")))
        return quit(kDev, j, "0");
    Unit u = unit();
    if (u.trust.empty())
        return quit(kTrust, j, "0");
    struct stat cs, ps;
    if (j.card_arg) {
        char* card = realpath(j.card.c_str(), nullptr);
        bool card_ok = card && j.card == card;
        free(card);
        if (!card_ok)
            return quit(kFile, j, "0");
    }
    std::string from = !j.back                     ? j.card
                       : fd::board::kPlayerKeepData ? data + "/player.back"
                                                    : j.card + "/" + fd::kCardDir + "/player";
    int dir = open(from.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    int in = dir < 0 ? -1 : open_regular(j.path, cs, dir);
    if (dir >= 0)
        close(dir);
    if (in < 0)
        return quit(kFile, j, "0");
    PlStatement st;
    std::string notes, allow;
    rc = (uint64_t)cs.st_size != j.size || (uint64_t)cs.st_mtime != j.mtime ? kChanged : statement(in, j.size, u, st);
    if (rc == kOk)
        rc = notes_check(in, st, notes);
    if (rc == kOk && !(j.back && back_allowed(u, st, allow)))
        rc = seq_rc(u, st.seq);
    if (rc == kOlder && !j.back && named_allowed(u, st, allow))
        rc = kOk;
    if (rc == kOk && (st.version != j.version || st.seq != j.seq))
        rc = kChanged;
    uint64_t need = std::max<uint64_t>(j.need, fd::kCardFloor + fd::kLauncherMargin);
    if (rc == kOk)
        rc = fit(st.size + st.helper_size, need);
    if (rc != kOk) {
        close(in);
        return quit(rc, j, "0");
    }
    std::string line = "install " + j.version + " " + std::to_string(j.seq) +
                       (j.quiet ? std::string(" ") + fd::kHandoffQuiet : std::string()) + "\n";
    if (!rm_entry("player.job.tmp") || !fd::write_atomic(job, line.data(), line.size(), job + ".tmp", 0600)) {
        close(in);
        return quit(kFile, j, "1");
    }
    if (!allow.empty() && !rm_entry("player.allow")) {
        close(in);
        return failed(kFile, j, "1");
    }
    info("install 1");
    idle_hold("1");
    PlStatement was;
    std::string old, next = data + "/player.prev.next";
    bool had = slot_read(was, old), up = had && was.seq < st.seq, prev = up && (allow.empty() || !j.back);
    bool ok = allow.empty() || !had || (up && !j.back) || left_add({hex(was.pin, kPinLen), was.version, was.seq});
    if (ok && prev) {
        uint8_t h[kShaLen];
        sha256(old.data(), old.size(), h);
        std::string l = prev_text({u.build, was.version, hex(h, kShaLen), was.seq}) + "\n";
        ok = rm_entry("player.prev.next.tmp") && fd::write_atomic(next, l.data(), l.size(), next + ".tmp", 0600);
    } else if (ok && !had && allow.empty()) {
        ok = rm_entry("player.prev");
    }
    if (!ok) {
        close(in);
        return failed(kFile, j, "2");
    }
    if (!none(slot) &&
        (rename(slot.c_str(), gone.c_str()) != 0 || !fd::fsync_dir(data) ||
         (prev && rename(next.c_str(), (data + "/player.prev").c_str()) != 0) || !rm_entry("player.gone") ||
         !fd::fsync_dir(data))) {
        close(in);
        return failed(kFile, j, "2");
    }
    info("install 2");
    idle_hold("2");
    if (mkdir(fresh.c_str(), 0700) != 0) {
        close(in);
        return failed(kFile, j, "3");
    }
    uint64_t f1 = 0;
    if (!free_bytes(f1)) {
        close(in);
        return failed(kFile, j, "3");
    }
    int out = open((fresh + "/funeos.part").c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0755);
    uint64_t keep = need + fd::kPlayerGrowth + fd::kStageReserve;
    bool dropped = false;
    rc = out < 0 || fchmod(out, 0755) != 0 ? kFile : copy_part(in, out, 0, st.size, keep, f1, dropped, true);
    int gl = -1;
    if (rc == kOk && kGlForm) {
        gl = open((fresh + "/funeos-gl.part").c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0700);
        rc = gl < 0 || fchown(gl, geteuid(), kGlGid) != 0 || fchmod(gl, 0750) != 0
                 ? kFile
                 : copy_part(in, gl, st.size + st.notes_size, st.helper_size, keep, f1, dropped, false);
    }
    close(in);
    info("install 3");
    if (rc == kOk && (fsync(out) != 0 || (gl >= 0 && fsync(gl) != 0)))
        rc = kFile;
    if (out >= 0 && close(out) != 0 && rc == kOk)
        rc = kFile;
    if (gl >= 0 && close(gl) != 0 && rc == kOk)
        rc = kFile;
    if (rc != kOk)
        return failed(rc, j, "3");
    sync();
    if (!drop_caches())
        return failed(kFile, j, "4");
    info("install 4");
    int back = open_regular(fresh + "/funeos.part", ps);
    rc = kFile;
    if (back >= 0) {
        if ((uint64_t)ps.st_size != st.size)
            rc = kSize;
        else if (!(ps.st_mode & (S_ISUID | S_ISGID)))
            rc = elf_check(back, st, u.trust);
        close(back);
    }
    if (rc == kOk && kGlForm) {
        int hb = open_regular(fresh + "/funeos-gl.part", ps);
        rc = kFile;
        if (hb >= 0) {
            if (ps.st_uid != geteuid() || ps.st_gid != kGlGid || (ps.st_mode & 07777) != 0750)
                rc = kFile;
            else if ((uint64_t)ps.st_size != st.helper_size)
                rc = kSize;
            else
                rc = helper_check(hb, st, 0);
            close(hb);
        }
    }
    if (rc != kOk)
        return failed(rc, j, "5");
    info("install 5");
    uint64_t now = 0;
    if (!free_bytes(now))
        return failed(kFile, j, "6");
    std::string used = std::to_string(f1 > now ? f1 - now : st.size + st.helper_size) + "\n";
    std::string raw = st.body + std::string((const char*)st.sig, kSigLen);
    if (rename((fresh + "/funeos.part").c_str(), (fresh + "/funeos").c_str()) != 0 ||
        (kGlForm && rename((fresh + "/funeos-gl.part").c_str(), (fresh + "/funeos-gl").c_str()) != 0) ||
        !fd::write_atomic(fresh + "/statement", raw.data(), raw.size(), fresh + "/statement.tmp", 0600) ||
        !fd::write_atomic(fresh + "/notes", notes.data(), notes.size(), fresh + "/notes.tmp", 0600) ||
        !fd::write_atomic(fresh + "/used", used.data(), used.size(), fresh + "/used.tmp", 0600) ||
        (!allow.empty() &&
         !fd::write_atomic(fresh + "/allow", allow.data(), allow.size(), fresh + "/allow.tmp", 0600)) ||
        !fd::fsync_dir(fresh))
        return failed(kFile, j, "6");
    info("install 6");
    idle_hold("6");
    if (rename(fresh.c_str(), slot.c_str()) != 0)
        return failed(kFile, j, "7");
    if (!fd::fsync_dir(data))
        return refuse(kFile, "install " + j.version + " step 7");
    info("install 7");
    if (!floor_hold() || !floor_raise(u.build, st.seq) || !left_clear(u.build, st.seq))
        return refuse(kFile, "install " + j.version + " step 8");
    info("install 8");
    idle_hold("8");
    if (!result(fune(j.quiet) + j.version + " installed") || !rm_entry("player.job") || !fd::fsync_dir(data))
        return refuse(kFile, "install " + j.version + " step 9");
    info("install 9");
    idle_hold("9");
    return done(kOk, word(kOk));
}

int fit_verb(int argc, char** argv)
{
    uint64_t size = 0, need = 0;
    if (argc != 4 || !digits(argv[2], 12, size) || !digits(argv[3], 12, need))
        return usage();
    int rc = fit(size, std::max<uint64_t>(need, fd::kCardFloor + fd::kLauncherMargin));
    return done(rc, word(rc));
}

int install(int argc, char** argv)
{
    Job j;
    uint64_t seq = 0;
    j.card = root + fd::board::kMount;
    int at = 2;
    for (; at < argc && argv[at][0] == '-'; at++) {
        if (!strcmp(argv[at], "--quiet") && !j.quiet && !j.back) {
            j.quiet = true;
        } else if (!strcmp(argv[at], "--back") && !j.back && !j.quiet) {
            j.back = true;
        } else if (!strcmp(argv[at], "--card") && at + 1 < argc && abs_ok(argv[at + 1])) {
            j.card = argv[++at];
            j.card_arg = true;
        } else {
            return usage();
        }
    }
    if (argc - at != 7)
        return usage();
    argv += at - 2;
    j.board = argv[2];
    j.path = argv[3];
    j.version = argv[4];
    if (j.board != fd::board::kName || !rel_path(j.path) || !version_ok(j.version) || !digits(argv[5], 10, seq) ||
        seq > 0xffffffffull || !digits(argv[6], 20, j.size) || !digits(argv[7], 20, j.mtime) ||
        !digits(argv[8], 12, j.need) ||
        (j.back && j.path != pl_back_name(fd::board::kName, 1) && j.path != pl_back_name(fd::board::kName, 2)))
        return usage();
    j.seq = (uint32_t)seq;
    hold = line_of(data + "/dev/plhold");
    int rc = lock();
    rc = rc == kOk ? install_locked(j) : refuse(rc, "install " + j.version);
    if (held && !rm_entry("player.allow"))
        note("install " + j.version + ": player.allow not removed");
    unlock();
    return rc;
}

}

int main(int argc, char** argv)
{
    const char* r = getenv("FUNEOS_ROOT");
    root = r ? r : "";
    data = root + "/data/funeos";
    if (argc > 2 && !strcmp(argv[1], "--data")) {
        if (!abs_ok(argv[2]))
            return usage();
        data = argv[2];
        argc -= 2;
        argv += 2;
    }
    slot = data + "/player";
    etc = root + "/etc/funeos";
    run = root + "/tmp/funeos";
    struct stat st;
    dev_log = lstat((data + "/dev/log").c_str(), &st) == 0;
    std::string mode = argc > 1 ? argv[1] : "";
    bool host = mode == "check" && argc == 7;
    if (!host && (mode == "list" || mode == "check" || mode == "fit" || mode == "install" || mode == "remove" ||
                  mode == "clean") &&
        !owned_dir(data)) {
        for (int i = 3; mode == "list" && i < argc; i++)
            printf("%s\n", word(kFile));
        return done(kFile, word(kFile));
    }
    if (mode == "list")
        return list(argc, argv);
    if (mode == "check")
        return check(argc, argv);
    if (mode == "fit")
        return fit_verb(argc, argv);
    if (mode == "pick")
        return pick(argc);
    if (mode == "install")
        return install(argc, argv);
    if (mode == "remove") {
        hold = line_of(data + "/dev/plhold");
        return remove_verb(argc, argv);
    }
    if (mode == "clean")
        return clean(argc);
    return usage();
}
