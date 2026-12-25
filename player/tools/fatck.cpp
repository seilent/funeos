#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <linux/fs.h>
#include <poll.h>
#include <string>
#include <sys/ioctl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

#include "../board/board.h"
#include "../core/clock.h"
#include "../lib/util.h"
#include "../sys/cardlayout.h"
#include "../sys/fat.h"
#include "../sys/fatdir.h"
#include "../svc/spawn.h"

namespace {

#ifdef FD_FATCK_SIZE
constexpr char kSizeMark[] = "FUNEOS_FATCK_SIZE 1";
uint64_t size_seam = 0;
#endif

int usage()
{
    fprintf(stderr, "usage: funeos-fatck [--claim PATH] [--out FILE] [--progress FILE] [--bound MS]\n"
                    "       funeos-fatck --repair --vol SERIAL:TOTAL [--start SECTOR] --log FILE --pend FILE\n"
                    "                    --side DIR [--claim PATH] [--out FILE] [--progress FILE] [--bound MS] [--fs exfat]\n"
                    "       funeos-fatck --probe PATH --record FILE [--pend FILE]\n"
                    "       funeos-fatck --close PATH --record FILE\n"
                    "       funeos-fatck --key PATH\n"
                    "       funeos-fatck --fmtpend FILE --dev PATH --cid CID\n"
                    "       funeos-fatck --repairable FILE [--record FILE]\n"
                    "       funeos-fatck --layout DISK [--fmtpend FILE --cid CID]\n");
    return 64;
}

int size_of(int fd, uint64_t* size, bool need_blk)
{
    struct stat st;
    if (fstat(fd, &st) != 0)
        return fd::kFatIo;
    if (S_ISREG(st.st_mode) && !need_blk) {
        *size = (uint64_t)st.st_size;
#ifdef FD_FATCK_SIZE
        if (size_seam) {
            fprintf(stderr, "funeos-fatck: %s, size %llu for a %llu byte file\n", kSizeMark,
                    (unsigned long long)size_seam, (unsigned long long)st.st_size);
            *size = size_seam;
        }
#endif
        return 0;
    }
    if (!S_ISBLK(st.st_mode))
        return fd::kFatNotChecked;
    int ss = 0;
    if (ioctl(fd, BLKSSZGET, &ss) != 0)
        return fd::kFatIo;
    if (ss != 512)
        return fd::kFatNotChecked;
    return ioctl(fd, BLKGETSIZE64, size) == 0 ? 0 : fd::kFatIo;
}

[[noreturn]] void finish(const std::string& out, const fd::FatCheck& c, const std::string& more = "")
{
    std::string text = fd::fat_results(c) + more;
    if (out.empty())
        fputs(text.c_str(), stdout);
    else
        fd::write_atomic(out, text.data(), text.size(), "", fd::board::kDataMode);
    fflush(stdout);
    _exit(c.exit);
}

[[noreturn]] void stop(const std::string& out, int code, const char* why)
{
    fd::FatCheck c;
    c.exit = code;
    c.why = why;
    finish(out, c);
}

int pend_text(const std::string& path, std::string* text)
{
    if (path.empty())
        return 0;
    fd::FatFileStore s;
    int e = s.get(path, text);
    return e == ENOENT ? 0 : e;
}

struct ExfatRun {
    int code = -1;
    bool late = false;
    uint32_t keep = 0, one = 0, fix = 0, cut = 0, drop = 0, name = 0, yes = 0, err = 0;
    std::string prev, other;
    std::vector<std::string> said;
};

volatile sig_atomic_t exfat_pid = 0, exfat_term = 0;

void exfat_stop(int)
{
    int e = errno;
    exfat_term = 1;
    if (exfat_pid > 0)
        kill(exfat_pid, SIGTERM);
    errno = e;
}

void exfat_take(ExfatRun& x, bool out, const std::string& l, bool over)
{
    if (!out) {
        if (!x.err++ && x.other.empty())
            x.other = l;
        if (x.said.size() < 3)
            x.said.push_back(l);
        return;
    }
    uint32_t* n = over                                                ? &x.fix
                  : l.find(". Fix keep (y/N)? ") != std::string::npos ? &x.keep
                  : l.size() > 13 && l.compare(l.size() - 13, 12, " one (y/N)? ") == 0 ? &x.one
                  : l.compare(0, 21, "Select one (Number : ") == 0                      ? &x.one
                  : l.find(". Fix (y/N)? ") != std::string::npos      ? &x.fix
                  : l.find(". Truncate (y/N)? ") != std::string::npos ? &x.cut
                  : l.find(". Delete (y/N)? ") != std::string::npos   ? &x.drop
                  : l.find("Select (Number : ") != std::string::npos  ? &x.name
                                                                       : nullptr;
    if (!n) {
        x.prev = l;
        return;
    }
    (*n)++;
    if (l.size() >= 3 && l.compare(l.size() - 3, 3, "? y") == 0)
        x.yes++;
    std::string said = l.compare(0, 2, ". ") == 0 || l.compare(0, 6, "Select") == 0 ? x.prev + " " + l : l;
    if (n != &x.keep && n != &x.one && x.other.empty())
        x.other = said;
    if (x.said.size() < 3)
        x.said.push_back(said);
}

size_t exfat_need(uint32_t clusters) { return (size_t)(3 * ((uint64_t)clusters / 8 + 1) + (16u << 20)); }

pid_t fsck_spawn(const fd::SvcSpawn& s)
{
    if constexpr (*fd::board::kFsckExfat != 0)
        return fd::svc_spawn(s);
    else
        return -1;
}

ExfatRun exfat_run(const char* mode, int claim, size_t need, int64_t bound_ms, const std::string& budget)
{
    ExfatRun x;
    std::string exe = fd::board::kFsckExfat, jail = exe.substr(0, exe.rfind('/'));
    fd::SvcSpawn s;
    s.name = "fsck.exfat";
    s.argv = {s.name, mode};
    if (!budget.empty()) {
        s.argv.push_back("-t");
        s.argv.push_back(budget);
    }
    s.argv.push_back("/proc/self/fd/3");
    s.uid = (uid_t)fd::board::kFsckId;
    s.gid = (gid_t)fd::board::kFsckId;
    s.pdeath = true;
    s.strict = true;
    s.nice = 0;
    s.oom = -1000;
    s.root = jail;
    s.path = exe.substr(jail.size());
    s.ctl = claim;
    s.limits = {{RLIMIT_NOFILE, 0}, {RLIMIT_NPROC, 1}, {RLIMIT_CORE, 0}};
    if (fd::kFatRlimits) {
        uint64_t as = 0, data = 0;
        if (fd::fat_limits(need, &as, &data) != 0)
            return x;
        constexpr uint64_t cap = (uint64_t)fd::board::kFsckMemKb << 10;
        if (cap) {
            as = std::min(as, cap);
            data = std::min(data, cap);
        }
        s.limits.push_back({RLIMIT_DATA, data});
        s.limits.push_back({RLIMIT_AS, as});
    }
    int out[2], err[2];
    s.exe = open(exe.c_str(), O_RDONLY | O_CLOEXEC);
    if (s.exe < 0)
        return x;
    if (pipe2(out, O_CLOEXEC) != 0) {
        close(s.exe);
        return x;
    }
    if (pipe2(err, O_CLOEXEC) != 0) {
        close(s.exe);
        close(out[0]);
        close(out[1]);
        return x;
    }
    s.log = out[1];
    s.err = err[1];
    sigset_t term, was;
    sigemptyset(&term);
    sigaddset(&term, SIGTERM);
    sigprocmask(SIG_BLOCK, &term, &was);
    pid_t pid = fsck_spawn(s);
    if (pid > 0)
        exfat_pid = pid;
    bool asked = exfat_term;
    sigprocmask(SIG_SETMASK, &was, nullptr);
    if (asked && pid > 0)
        kill(pid, SIGTERM);
    close(s.exe);
    close(out[1]);
    close(err[1]);
    if (pid < 0) {
        close(out[0]);
        close(err[0]);
        return x;
    }
    int64_t until = bound_ms > 0 ? fd::clock_ms(CLOCK_MONOTONIC) + bound_ms : 0;
    pollfd p[2] = {{out[0], POLLIN, 0}, {err[0], POLLIN, 0}};
    std::string line[2];
    bool over[2] = {false, false};
    int live = 2;
    while (live) {
        int wait = -1;
        if (until) {
            int64_t left = until - fd::clock_ms(CLOCK_MONOTONIC);
            if (left <= 0) {
                x.late = true;
                break;
            }
            wait = (int)std::min<int64_t>(left, 1000);
        }
        int r = poll(p, 2, wait);
        if (r < 0 && errno == EINTR)
            continue;
        if (r < 0)
            break;
        for (int i = 0; i < 2; i++) {
            if (p[i].fd < 0 || !(p[i].revents & (POLLIN | POLLHUP | POLLERR)))
                continue;
            char b[4096];
            ssize_t k = read(p[i].fd, b, sizeof b);
            if (k < 0 && errno == EINTR)
                continue;
            if (k <= 0) {
                close(p[i].fd);
                p[i].fd = -1;
                live--;
                continue;
            }
            for (ssize_t j = 0; j < k; j++) {
                if (b[j] == '\n') {
                    exfat_take(x, i == 0, line[i], over[i]);
                    line[i].clear();
                    over[i] = false;
                } else if (line[i].size() < 1024) {
                    line[i] += b[j];
                } else {
                    over[i] = true;
                }
            }
        }
    }
    exfat_pid = 0;
    if (x.late)
        kill(pid, SIGKILL);
    for (pollfd& q : p)
        if (q.fd >= 0)
            close(q.fd);
    int st = 0;
    pid_t w;
    while ((w = waitpid(pid, &st, 0)) < 0 && errno == EINTR) {
    }
    x.code = w == pid && WIFEXITED(st) && !x.late ? WEXITSTATUS(st) : -1;
    return x;
}

[[noreturn]] void exfat_end(const std::string& out, const fd::FatVolume& v, const ExfatRun& x, bool repair)
{
    bool cut = repair && x.code == 32;
    bool rw = x.code == 4 && x.one && x.keep == x.yes && !x.fix && !x.cut && !x.drop && !x.name && !x.err;
    int cls = x.code == 0          ? fd::kFatClean
              : x.code == 1        ? (repair ? fd::kFatRepaired : fd::kFatNotChecked)
              : rw                 ? fd::kFatReport
              : x.code == 4 || cut ? fd::kFatBlocking
              : x.code == 8        ? fd::kFatIo
                                   : fd::kFatNotChecked;
    if (x.code != 0 && x.code != 1 && !cut)
        for (const std::string& l : x.said)
            fprintf(stderr, "funeos-fatck: fsck.exfat: %s\n", l.c_str());
    fd::FatCheck c;
    c.exit = cls;
    c.why = x.late || cut                ? "time"
            : x.code == 0 || x.code == 1 ? ""
            : rw                         ? ""
            : x.code == 4 || x.code == 8 ? "exfat"
            : x.code == 64               ? "memory"
            : x.code < 0                 ? "exfat signal"
                                         : "exfat " + std::to_string(x.code);
    c.dirty_state = v.dirty;
    c.vol = fd::fat_vol(v.serial, v.total);
    if (repair)
        c.writes = x.yes;
    std::string more = "fs exfat\nexfat " + std::to_string(x.code) + "\n";
    const std::pair<const char*, uint32_t> counts[] = {{"exfat_keep", x.keep}, {"exfat_one", x.one},
                                                       {"exfat_fix", x.fix},   {"exfat_cut", x.cut},
                                                       {"exfat_drop", x.drop}, {"exfat_name", x.name}};
    for (const auto& [k, n] : counts)
        if (n)
            more += std::string(k) + " " + std::to_string(n) + "\n";
    if (x.code == 4)
        for (const std::string& l : x.said)
            more += "exfat_line " + l.substr(0, 300) + "\n";
    if (cls == fd::kFatBlocking && !x.other.empty())
        more += "exfat_stop " + x.other.substr(0, 300) + "\n";
    finish(out, c, more);
}

[[noreturn]] void exfat_check(int f, uint64_t size, const std::string& out, int64_t bound_ms)
{
    fd::FatFdReader r(f);
    fd::FatVolume v;
    int rc = fd::fat_volume(r, size, &v);
    if (rc != fd::kFatClean)
        stop(out, rc, rc == fd::kFatIo ? "io" : "exfat");
    exfat_end(out, v, exfat_run("-n", f, exfat_need(v.total), bound_ms, ""), false);
}

[[noreturn]] void exfat_repair(int f, uint64_t size, const std::string& out, const fd::FatRepairOpts& o)
{
    fd::FatFdReader r(f);
    fd::FatVolume v;
    int rc = fd::fat_volume(r, size, &v);
    if (rc != fd::kFatClean)
        stop(out, rc, rc == fd::kFatIo ? "io" : "exfat");
    if (v.serial != o.serial || v.total != o.total)
        stop(out, fd::kFatNotChecked, "volume");
    std::string text;
    fd::FatFileStore store;
    if (pend_text(o.pend, &text) || !store.put(o.pend, fd::fat_pend_add(text, v)))
        stop(out, fd::kFatIo, "store");
    if (o.progress) {
        o.progress->need(1);
        o.progress->begin("exfat", 1);
    }
    struct sigaction sa {};
    sa.sa_handler = exfat_stop;
    sa.sa_flags = SA_RESTART;
    sigaction(SIGTERM, &sa, nullptr);
    ExfatRun x = exfat_run("-f", f, exfat_need(v.total), 0, o.bound ? std::to_string(o.bound) : "");
    if (o.progress)
        o.progress->end(1);
    std::vector<uint64_t> runs;
    if (x.code != 8 &&
        (pend_text(o.pend, &text) || !store.put(o.pend, fd::fat_pend_drop(text, v, &runs))))
        fprintf(stderr, "funeos-fatck: %s: the line of %s not dropped\n", o.pend.c_str(),
                fd::fat_vol(v.serial, v.total).c_str());
    exfat_end(out, v, x, true);
}

int probe(const std::string& path, const std::string& record, const std::string& pend)
{
    int f = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (f < 0)
        return fd::kFatIo;
    uint64_t size = 0;
    int rc = size_of(f, &size, false);
    if (rc) {
        close(f);
        return rc == fd::kFatNotChecked ? fd::kFatClean : rc;
    }
    fd::FatFdReader r(f);
    fd::FatVolume v;
    rc = fd::fat_volume(r, size, &v);
    close(f);
    if (rc == fd::kFatIo)
        return fd::kFatIo;
    if (rc == fd::kFatNotChecked)
        return fd::kFatClean;
    if (rc != fd::kFatClean)
        return fd::kFatProbeCheck;
    std::vector<uint8_t> text;
    fd::read_file(record, text, 64 << 10);
    std::string p;
    if (pend_text(pend, &p))
        return fd::kFatProbeCheck;
    return fd::fat_probe(v, std::string(text.begin(), text.end()), p);
}

int close_record(const std::string& path, const std::string& record)
{
    int f = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (f < 0)
        return fd::kFatIo;
    uint64_t size = 0;
    int rc = size_of(f, &size, false);
    if (rc) {
        close(f);
        return rc;
    }
    fd::FatFdReader r(f);
    fd::FatVolume v;
    rc = fd::fat_volume(r, size, &v);
    close(f);
    if (rc == fd::kFatIo)
        return fd::kFatIo;
    if (rc != fd::kFatClean || v.dirty)
        return fd::kFatProbeCheck;
    std::vector<uint8_t> text;
    fd::read_file(record, text, 64 << 10);
    std::string old(text.begin(), text.end());
    fd::FatRecord rec = fd::fat_record(fd::fat_line(old, v));
    if ((rec.cls != "checked" && rec.cls != "reported" && rec.cls != "partial") || rec.fix)
        return fd::kFatProbeCheck;
    rec.closed = v.fp;
    std::string put = fd::fat_put(old, v, fd::fat_record_text(rec));
    if (put != old && !fd::write_atomic(record, put.data(), put.size(), "", fd::board::kDataMode))
        return fd::kFatIo;
    return fd::kFatClean;
}

int key(const std::string& path)
{
    int f = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (f < 0)
        return fd::kFatIo;
    uint64_t size = 0;
    int rc = size_of(f, &size, false);
    fd::FatVolume v;
    if (!rc) {
        fd::FatFdReader r(f);
        rc = fd::fat_volume(r, size, &v);
    }
    close(f);
    if (rc != fd::kFatClean)
        return rc;
    std::string line = fd::fat_vol(v.serial, v.total);
    if (v.scale >= 2)
        line += " " + std::to_string(v.scale);
    printf("%s\n", line.c_str());
    return 0;
}

int repairable(const std::string& path, const std::string& record)
{
    std::vector<uint8_t> b;
    if (!fd::read_file(path, b, 64 << 10))
        return 1;
    std::string res(b.begin(), b.end()), crc;
    if (!fd::fat_repairable(res))
        return 1;
    if (record.empty())
        return 0;
    fd::FatVolume v;
    unsigned long long total = 0;
    char tail = 0;
    bool vol = false;
    for (size_t a = 0; a < res.size();) {
        size_t e = res.find('\n', a);
        std::string l = res.substr(a, (e == std::string::npos ? res.size() : e) - a);
        a = e == std::string::npos ? res.size() : e + 1;
        if (l.compare(0, 4, "vol ") == 0)
            vol = sscanf(l.c_str() + 4, "%8x:%llu%c", &v.serial, &total, &tail) == 2 && total <= 0xFFFFFFFFull;
        else if (l.compare(0, 7, "fatcrc ") == 0)
            crc = l.substr(7);
    }
    if (!vol)
        return 1;
    v.total = (uint32_t)total;
    std::vector<uint8_t> t;
    fd::read_file(record, t, 64 << 10);
    fd::FatRecord r = fd::fat_record(fd::fat_line(std::string(t.begin(), t.end()), v));
    bool exfat = res.find("\nfs exfat\n") != std::string::npos;
    return !r.torn && (r.fixfail < 2 || exfat) && (r.veto.empty() || r.veto_crc != crc) ? 0 : 1;
}

int fmtpend(const std::string& path, const std::string& dev, const std::string& cid)
{
    int f = open(dev.c_str(), O_RDONLY | O_CLOEXEC);
    if (f < 0)
        return fd::kFatIo;
    uint8_t s[512];
    fd::FatFdReader r(f);
    int e = r.read(0, s, sizeof s);
    close(f);
    if (e)
        return fd::kFatIo;
    fd::FatFmtLine line;
    int err = 0;
    switch (fd::fat_fmt_gate(path, cid, fd::fat_fmt_hash(s), &line, &err)) {
    case fd::FatFmtGate::None:
    case fd::FatFmtGate::Dropped:
        return 0;
    case fd::FatFmtGate::DropFailed:
        fprintf(stderr, "funeos-fatck: %s: the line of %s not dropped: %s\n", path.c_str(), cid.c_str(), strerror(err));
        return 0;
    case fd::FatFmtGate::Held:
        return fd::kFatUnfinished;
    case fd::FatFmtGate::Unread:
        fprintf(stderr, "funeos-fatck: %s not read: %s\n", path.c_str(), strerror(err));
        return fd::kFatIo;
    }
    return fd::kFatIo;
}

int layout(const std::string& path, const std::string& pend, const std::string& cid)
{
    size_t slash = path.rfind('/'), dev = path.rfind("/dev/");
    std::string name = path.substr(slash == std::string::npos ? 0 : slash + 1);
    std::string block = (dev == std::string::npos ? "" : path.substr(0, dev)) + "/sys/block";
    int64_t prefer = -1;
    if (!pend.empty()) {
        std::vector<fd::FatFmtLine> lines;
        int err = 0;
        if (!fd::fat_fmt_read(pend, &lines, &err)) {
            fprintf(stderr, "funeos-fatck: layout: %s not read: %s\n", pend.c_str(), strerror(err));
            return 1;
        }
        prefer = fd::fat_fmt_start(lines, cid);
    }
    int f = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (f < 0) {
        fprintf(stderr, "funeos-fatck: layout: open %s: %s\n", path.c_str(), strerror(errno));
        return 1;
    }
    fd::FatFdReader r(f);
    fd::CardLayout l;
    std::string why, dir = path.substr(0, slash == std::string::npos ? 0 : slash + 1);
    int64_t left = fd::kMusicPassMs;
    uint64_t bytes = fd::kMusicPassBytes;
    std::function<bool(const std::string&)> music;
    if (fd::board::kRecoveryCard)
        music = [&](const std::string& n) {
            int v = open((dir + n).c_str(), O_RDONLY | O_CLOEXEC);
            bool m = v < 0 || fd::fat_tree_music(v, &bytes, &left);
            if (v >= 0)
                close(v);
            return m;
        };
    int e = fd::card_layout(r, block, name, &l, &why, prefer, music);
    bool covered = false;
    bool rec = !e && fd::board::kRecoveryCard && fd::card_recovery_reads(r, block, name, l, &covered);
    close(f);
    if (e) {
        fprintf(stderr, "funeos-fatck: layout: %s %s: %s\n", path.c_str(), why.c_str(), strerror(e));
        return 1;
    }
    printf("%s %s\n", fd::card_layout_line(l).c_str(), rec ? "k" : covered ? "c" : "-");
    return 0;
}

bool read_only(int f)
{
    int ro = 0;
    if (ioctl(f, BLKROGET, &ro) != 0 || ro)
        return true;
    struct stat st;
    if (fstat(f, &st) != 0)
        return true;
    char path[96];
    snprintf(path, sizeof path, "/sys/dev/block/%u:%u/ro", major(st.st_rdev), minor(st.st_rdev));
    std::vector<uint8_t> b;
    return fd::read_file(path, b, 64) && !b.empty() && b[0] == '1';
}

[[noreturn]] void repair(int f, const std::string& claim, const std::string& out, const std::string& vol,
                         const std::string& start, const std::string& fs, fd::FatRepairOpts o)
{
    bool own = !claim.empty();
    unsigned long long total = 0;
    char tail = 0;
    if (sscanf(vol.c_str(), "%8x:%llu%c", &o.serial, &total, &tail) != 2 || total > 0xFFFFFFFFull)
        stop(out, fd::kFatNotChecked, "volume");
    o.total = (uint32_t)total;
    struct stat st;
    if (fstat(f, &st) != 0)
        stop(out, fd::kFatIo, "io");
    bool blk = S_ISBLK(st.st_mode);
    if (!blk && !S_ISREG(st.st_mode))
        stop(out, fd::kFatNotChecked, "device");
    if (blk && start.empty())
        stop(out, fd::kFatNotChecked, "start");
    if (!start.empty() && (start.size() > 19 || start.find_first_not_of("0123456789") != std::string::npos))
        stop(out, fd::kFatNotChecked, "start");
    o.start = start.empty() ? 0 : strtoull(start.c_str(), nullptr, 10);
    int mode = fcntl(f, F_GETFL);
    if (mode < 0 || (mode & O_ACCMODE) != O_RDWR)
        stop(out, fd::kFatNotChecked, "mode");
    uint64_t size = 0;
    int rc = size_of(f, &size, blk || !own);
    if (rc)
        stop(out, rc, rc == fd::kFatIo ? "io" : "device");
    if (blk && read_only(f))
        stop(out, fd::kFatNotChecked, "ro");
    int fl = fcntl(f, F_GETFL);
    if (blk && (fl < 0 || fcntl(f, F_SETFL, fl | O_DIRECT) != 0 || fcntl(f, F_SETFL, fl) != 0))
        stop(out, fd::kFatIo, "direct");
    uint8_t s[512];
    fd::FatFdReader r(f);
    if (r.read(0, s, sizeof s))
        stop(out, fd::kFatIo, "io");
    std::string got = fd::fat_fs(s);
    if (!fs.empty() && got != fs) {
        fprintf(stderr, "funeos-fatck: --fs %s, the boot sector reads %s, not repaired\n", fs.c_str(),
                got.empty() ? "no fs" : got.c_str());
        stop(out, fd::kFatNotChecked, "fs");
    }
    if (*fd::board::kFsckExfat && got == "exfat")
        exfat_repair(f, size, out, o);
    fd::FatGeom g;
    std::string why;
    bool fits = fd::fat_geom(s, size, &g, &why) == fd::kFatClean && !fd::fat_over_cap(g);
    size_t need = fits ? g.repair_need() : fd::fat_repair_bound(size);
    if (fd::fat_limit(need))
        stop(out, fd::kFatIo, "limit");
    if (FILE* adj = fopen("/proc/self/oom_score_adj", "we")) {
        fputs("-1000\n", adj);
        fclose(adj);
    }
    fd::FatFdWriter w(f, blk);
    if (blk && !w.bounce)
        stop(out, fd::kFatIo, "nomem");
    fd::FatFileStore store;
    fd::FatAlloc a;
    finish(out, fd::fat_repair(r, w, store, size, a, o));
}

}

int main(int argc, char** argv)
{
    std::string claim, out, probe_path, record, vol, start, pend, log, side, progress, key_path, fmt_path, dev, cid;
    std::string bound, rep_path, layout_path, fs, close_path;
    bool fix = false;
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        if (a == "--repair") {
            fix = true;
            continue;
        }
        if (i + 1 >= argc)
            return usage();
        std::string v = argv[++i];
        if (a == "--claim")
            claim = v;
        else if (a == "--out")
            out = v;
        else if (a == "--probe")
            probe_path = v;
        else if (a == "--record")
            record = v;
        else if (a == "--vol")
            vol = v;
        else if (a == "--start")
            start = v;
        else if (a == "--pend")
            pend = v;
        else if (a == "--log")
            log = v;
        else if (a == "--side")
            side = v;
        else if (a == "--progress")
            progress = v;
        else if (a == "--key")
            key_path = v;
        else if (a == "--fmtpend")
            fmt_path = v;
        else if (a == "--dev")
            dev = v;
        else if (a == "--cid")
            cid = v;
        else if (a == "--repairable")
            rep_path = v;
        else if (a == "--layout")
            layout_path = v;
        else if (a == "--fs" && v == "exfat")
            fs = v;
        else if (a == "--close" && !v.empty())
            close_path = v;
        else if (a == "--bound" && !v.empty() && v.size() < 20 &&
                 v.find_first_not_of("0123456789") == std::string::npos)
            bound = v;
#ifdef FD_FATCK_SIZE
        else if (a == "--size" && !v.empty() && v.size() < 20 && v.find_first_not_of("0123456789") == std::string::npos)
            size_seam = strtoull(v.c_str(), nullptr, 10);
#endif
        else
            return usage();
    }
    if (!fs.empty() && !fix)
        return usage();
    if (!close_path.empty()) {
        if (fix || record.empty() || !claim.empty() || !out.empty() || !probe_path.empty() || !vol.empty() ||
            !start.empty() || !pend.empty() || !log.empty() || !side.empty() || !progress.empty() ||
            !key_path.empty() || !fmt_path.empty() || !dev.empty() || !cid.empty() || !bound.empty() ||
            !rep_path.empty() || !layout_path.empty() || !fs.empty())
            return usage();
        return close_record(close_path, record);
    }
    if (!layout_path.empty()) {
        if (fix || !rep_path.empty() || !record.empty() || !claim.empty() || !out.empty() || !probe_path.empty() ||
            !vol.empty() || !start.empty() || !pend.empty() || !log.empty() || !side.empty() || !progress.empty() ||
            !key_path.empty() || fmt_path.empty() != cid.empty() || !dev.empty() || !bound.empty())
            return usage();
        return layout(layout_path, fmt_path, cid);
    }
    if (!rep_path.empty()) {
        if (fix || !claim.empty() || !out.empty() || !probe_path.empty() || !vol.empty() || !start.empty() ||
            !pend.empty() || !log.empty() || !side.empty() || !progress.empty() || !key_path.empty() ||
            !fmt_path.empty() || !dev.empty() || !cid.empty() || !bound.empty())
            return usage();
        return repairable(rep_path, record);
    }
    if (!fmt_path.empty()) {
        if (dev.empty() || cid.empty() || fix || !key_path.empty() || !probe_path.empty() || !record.empty() ||
            !claim.empty() || !out.empty() || !vol.empty() || !start.empty() || !pend.empty() || !log.empty() ||
            !side.empty() || !progress.empty() || !bound.empty())
            return usage();
        return fmtpend(fmt_path, dev, cid);
    }
    if (!dev.empty() || !cid.empty())
        return usage();
    if (!key_path.empty()) {
        if (fix || !probe_path.empty() || !record.empty() || !claim.empty() || !out.empty() || !vol.empty() ||
            !start.empty() || !pend.empty() || !log.empty() || !side.empty() || !progress.empty() || !bound.empty())
            return usage();
        return key(key_path);
    }
    if (!probe_path.empty()) {
        if (fix || record.empty() || !claim.empty() || !out.empty() || !vol.empty() || !log.empty() || !side.empty() ||
            !progress.empty() || !bound.empty())
            return usage();
        return probe(probe_path, record, pend);
    }
    if (!record.empty())
        return usage();
    if (fix != !vol.empty() || (fix && (log.empty() || pend.empty() || side.empty())) ||
        (!fix && (!start.empty() || !pend.empty() || !log.empty() || !side.empty() ||
                  (!bound.empty() && (int64_t)strtoull(bound.c_str(), nullptr, 10) < 0))))
        return usage();
    int f = 3;
    if (!claim.empty()) {
        f = open(claim.c_str(), (fix ? O_RDWR : O_RDONLY) | O_EXCL | O_CLOEXEC);
        if (f < 0)
            stop(out, fd::kFatIo, errno == EBUSY ? "busy" : "open");
    }
    fd::FatProgress prog(progress);
    if (fix) {
        fd::FatRepairOpts o;
        if (!progress.empty())
            o.progress = &prog;
        o.log = log;
        o.pend = pend;
        o.side = side;
        o.bound = bound.empty() ? 0 : strtoull(bound.c_str(), nullptr, 10);
        repair(f, claim, out, vol, start, fs, o);
    }
    uint64_t size = 0;
    int rc = size_of(f, &size, claim.empty());
    if (rc)
        stop(out, rc, rc == fd::kFatIo ? "io" : "device");
    uint8_t s[512];
    fd::FatFdReader r(f);
    if (r.read(0, s, sizeof s))
        stop(out, fd::kFatIo, "io");
    if (*fd::board::kFsckExfat && fd::fat_fs(s) == "exfat")
        exfat_check(f, size, out, bound.empty() ? 0 : (int64_t)strtoull(bound.c_str(), nullptr, 10));
    fd::FatGeom g;
    std::string why;
    if (fd::fat_geom(s, size, &g, &why) == fd::kFatClean && fd::fat_limit(fd::fat_check_need(g)))
        stop(out, fd::kFatIo, "limit");
    fd::FatAlloc a;
    finish(out, fd::fat_check(r, size, a, progress.empty() ? nullptr : &prog,
                              bound.empty() ? 0 : (int64_t)strtoull(bound.c_str(), nullptr, 10)));
}
