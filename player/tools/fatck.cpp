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
#include <sys/socket.h>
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
                    "       funeos-fatck --close PATH --record FILE [--vol SERIAL:TOTAL]\n"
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

void put_result(const std::string& out, const std::string& text)
{
    if (out.empty())
        fputs(text.c_str(), stdout);
    else
        fd::write_atomic(out, text.data(), text.size(), "", fd::board::kDataMode);
    fflush(stdout);
}

[[noreturn]] void finish(const std::string& out, const fd::FatCheck& c, const std::string& more = "")
{
    put_result(out, fd::fat_results(c) + more);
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
    uint32_t keep = 0, one = 0, under = 0, fix = 0, cut = 0, drop = 0, name = 0, yes = 0, err = 0;
    std::string prev, other, hash;
    std::vector<std::string> said;
};

volatile sig_atomic_t kid_pid = 0, kid_stop = 0, kid_sig = SIGTERM;

void stop_kid(int)
{
    int e = errno;
    if (kid_pid > 0)
        kill(kid_pid, kid_stop ? SIGKILL : kid_sig);
    kid_stop = 1;
    errno = e;
}

std::string exfat_place(const std::string& l, const char* said)
{
    size_t a = l.find(said), b = l.rfind(" at 0x");
    if (a == std::string::npos || b == std::string::npos || b < a)
        return "";
    return l.substr(0, a) + l.substr(b, l.find('.', b) - b);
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
    if (n == &x.keep) {
        std::string at = exfat_place(l, ": the name hash of a file is wrong");
        if (!at.empty())
            x.hash = l.compare(l.size() - 3, 3, "? n") == 0 ? at : "";
    } else if (n == &x.drop && !x.hash.empty() &&
               exfat_place(l, ": what is under this entry was not checked") == x.hash) {
        n = &x.under;
        x.hash.clear();
    }
    (*n)++;
    if (l.size() >= 3 && l.compare(l.size() - 3, 3, "? y") == 0)
        x.yes++;
    std::string said = l.compare(0, 2, ". ") == 0 || l.compare(0, 6, "Select") == 0 ? x.prev + " " + l : l;
    if (n != &x.keep && n != &x.one && n != &x.under && x.other.empty())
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

pid_t kid_spawn(const fd::SvcSpawn& s)
{
    sigset_t term, was;
    sigemptyset(&term);
    sigaddset(&term, SIGTERM);
    sigprocmask(SIG_BLOCK, &term, &was);
    pid_t pid = fsck_spawn(s);
    if (pid > 0)
        kid_pid = pid;
    bool asked = kid_stop;
    sigprocmask(SIG_SETMASK, &was, nullptr);
    if (asked && pid > 0)
        kill(pid, kid_sig);
    return pid;
}

void take_stop(int sig)
{
    kid_sig = sig;
    struct sigaction sa {};
    sa.sa_handler = stop_kid;
    sa.sa_flags = SA_RESTART;
    sigaction(SIGTERM, &sa, nullptr);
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
    pid_t pid = kid_spawn(s);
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
    kid_pid = 0;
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
    bool rw = x.code == 4 && x.one && x.keep == x.yes && !x.under && !x.fix && !x.cut && !x.drop && !x.name && !x.err;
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
                                                       {"exfat_drop", x.drop}, {"exfat_name", x.name},
                                                       {"exfat_under", x.under}};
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
    take_stop(SIGTERM);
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

constexpr char kWorkName[] = "funeos-fatwork";
constexpr int kWorkCard = 3, kWorkLink = 4, kWorkLost = 70;
constexpr uint32_t kWorkChunk = 64 << 10, kWorkPend = 64 << 10, kWorkEnd = 64 << 10;
constexpr uint32_t kWorkWindow = fd::kFatWindow * 512 + 4;
constexpr uint32_t kWorkProgress = 96, kWorkRuns = 2, kWorkWrites = 4096;
constexpr uint32_t kWorkAppend = 128 << 10, kWorkGrown = 1280 << 10, kWorkLines = 2048;
constexpr int64_t kWorkSlackMs = 10000;
constexpr uint64_t kWorkBudget = 8 * (uint64_t)fd::kFatLogCap;

enum WorkOp : uint32_t { kPutProgress = 1, kPutEnd, kSizeOf, kReadAt, kPutFile, kAppend, kRemove, kRename, kList };
enum WorkSlot : uint32_t { kLog, kLogOld, kLogNew, kPend, kSideTab, kSideWindow, kSlots };

struct WorkAsk {
    uint32_t op, slot, to, len;
    uint64_t run, at, off;
    uint32_t flag, spare;
};

struct WorkAnswer {
    int32_t err;
    uint32_t len;
    int64_t size;
};

bool link_send(int s, const void* data, size_t n)
{
    for (size_t at = 0; at < n;) {
        ssize_t k = send(s, (const char*)data + at, n - at, MSG_NOSIGNAL);
        if (k < 0 && errno == EINTR)
            continue;
        if (k <= 0)
            return false;
        at += (size_t)k;
    }
    return true;
}

bool link_take(int s, void* data, size_t n)
{
    for (size_t at = 0; at < n;) {
        ssize_t k = recv(s, (char*)data + at, n - at, 0);
        if (k < 0 && errno == EINTR)
            continue;
        if (k <= 0)
            return false;
        at += (size_t)k;
    }
    return true;
}

std::string side_name(const std::string& pre, const WorkAsk& a)
{
    return pre + std::to_string(a.run) + (a.slot == kSideTab ? ".fp" : ".w" + std::to_string(a.at)) +
           (a.flag ? ".tmp" : "");
}

bool side_parse(const std::string& name, const std::string& pre, WorkAsk* a)
{
    if (name.size() > 128 || name.compare(0, pre.size(), pre) != 0)
        return false;
    size_t dot = name.find('.', pre.size());
    if (dot == std::string::npos)
        return false;
    a->run = strtoull(name.c_str() + pre.size(), nullptr, 10);
    a->slot = name.compare(dot, 3, ".fp") == 0 ? kSideTab : kSideWindow;
    a->at = a->slot == kSideTab || dot + 2 > name.size() ? 0 : strtoull(name.c_str() + dot + 2, nullptr, 10);
    a->flag = name.size() > 4 && name.compare(name.size() - 4, 4, ".tmp") == 0;
    return side_name(pre, *a) == name;
}

std::string side_prefix(uint32_t serial)
{
    char b[24];
    snprintf(b, sizeof b, "fatfix.%08x.", serial);
    return b;
}

struct WorkStore : fd::FatStore {
    WorkStore(int link, uint32_t serial) : link(link), pre(side_prefix(serial)) {}
    int link;
    std::string pre;

    bool slot_of(const std::string& path, WorkAsk* a) const
    {
        static const char* const names[] = {"log", "log.1", "log.new", "pend"};
        for (uint32_t i = 0; i < 4; i++)
            if (path == names[i]) {
                a->slot = i;
                return true;
            }
        return path.compare(0, 5, "side/") == 0 && side_parse(path.substr(5), pre, a);
    }
    WorkAnswer ask(WorkAsk a, const void* data, std::string* back) const
    {
        WorkAnswer r{};
        if (!link_send(link, &a, sizeof a) || (a.len && data && !link_send(link, data, a.len)) ||
            !link_take(link, &r, sizeof r) || r.len > kWorkEnd)
            _exit(kWorkLost);
        std::string b(r.len, '\0');
        if (r.len && !link_take(link, &b[0], r.len))
            _exit(kWorkLost);
        if (back)
            back->swap(b);
        return r;
    }
    int read_at(WorkAsk a, uint64_t off, size_t n, std::string* out) const
    {
        a.op = kReadAt;
        a.off = off;
        a.len = (uint32_t)n;
        return ask(a, nullptr, out).err;
    }
    int get(const std::string& path, std::string* out) override
    {
        out->clear();
        WorkAsk a{};
        if (!slot_of(path, &a))
            return EINVAL;
        for (;;) {
            std::string b;
            if (int e = read_at(a, out->size(), kWorkChunk, &b))
                return e;
            *out += b;
            if (out->size() > fd::kFatLogCap)
                return EFBIG;
            if (b.size() < kWorkChunk)
                return 0;
        }
    }
    int read(const std::string& path, char* buf, size_t cap, size_t* n) override
    {
        *n = 0;
        WorkAsk a{};
        if (!slot_of(path, &a))
            return EINVAL;
        for (;;) {
            size_t want = std::min<size_t>(cap - *n, kWorkChunk);
            std::string b;
            if (int e = read_at(a, *n, want ? want : 1, &b))
                return e;
            if (!want)
                return b.empty() ? 0 : EFBIG;
            memcpy(buf + *n, b.data(), std::min(b.size(), want));
            *n += b.size();
            if (b.size() < want)
                return 0;
        }
    }
    long long size(const std::string& path) override
    {
        WorkAsk a{};
        a.op = kSizeOf;
        return slot_of(path, &a) ? ask(a, nullptr, nullptr).size : -1;
    }
    bool put(const std::string& path, const std::string& data) override
    {
        WorkAsk a{};
        a.op = kPutFile;
        a.len = (uint32_t)data.size();
        return data.size() <= fd::kFatLogCap && slot_of(path, &a) && !ask(a, data.data(), nullptr).err;
    }
    bool append(const std::string& path, const std::string& data, bool sync) override
    {
        WorkAsk a{};
        if (data.size() > kWorkAppend || !slot_of(path, &a))
            return false;
        a.op = kAppend;
        a.len = (uint32_t)data.size();
        a.flag = sync;
        return !ask(a, data.data(), nullptr).err;
    }
    bool remove(const std::string& path) override
    {
        WorkAsk a{};
        a.op = kRemove;
        return slot_of(path, &a) && !ask(a, nullptr, nullptr).err;
    }
    bool rename(const std::string& from, const std::string& to) override
    {
        WorkAsk a{}, b{};
        a.op = kRename;
        if (!slot_of(from, &a) || !slot_of(to, &b))
            return false;
        a.to = b.slot;
        return !ask(a, nullptr, nullptr).err;
    }
    std::vector<std::string> list(const std::string& dir) override
    {
        std::vector<std::string> v;
        if (dir != "side")
            return v;
        WorkAsk a{};
        a.op = kList;
        std::string b;
        ask(a, nullptr, &b);
        for (size_t at = 0, e; (e = b.find('\n', at)) != std::string::npos; at = e + 1)
            v.push_back(b.substr(at, e - at));
        return v;
    }
};

class WorkDesk {
public:
    WorkDesk(int link, const fd::FatRepairOpts* o, const std::string& vol, const std::string& progress, int64_t bound)
        : link_(link), o_(o), vol_(vol), progress_(progress), pre_(o ? side_prefix(o->serial) : ""),
          from_(fd::clock_ms(CLOCK_BOOTTIME)),
          until_(bound > 0 ? fd::clock_ms(CLOCK_MONOTONIC) + bound + kWorkSlackMs : 0)
    {
        if (!o_)
            return;
        int e = store_.get(o_->pend, &pend_);
        pend_read_ = !e || e == ENOENT;
        mine_ = fd::fat_pend_runs(pend_, vol_, true);
        others_ = fd::fat_pend_runs(pend_, vol_, false);
        full_ = others_.size() >= fd::kFatPendLines;
        auto none = [](const Pending& p) { return !p.first; };
        others_.erase(std::remove_if(others_.begin(), others_.end(), none), others_.end());
    }

    bool serve(int* exit, std::string* text)
    {
        for (;;) {
            WorkAsk a;
            if (!take(&a, sizeof a))
                return false;
            if (const char* why = refused(a))
                return refuse(a, why);
            std::string data(a.op == kReadAt ? 0 : a.len, '\0');
            if (!data.empty() && !take(&data[0], data.size()))
                return false;
            if (const char* why = refused_data(a, data))
                return refuse(a, why);
            if (a.op == kPutEnd) {
                tidy(data);
                *exit = (int)a.slot;
                text->swap(data);
                return true;
            }
            if (a.op == kPutProgress) {
                tidy(data);
                fd::write_atomic(progress_, data.data(), data.size());
                continue;
            }
            if (!answer(a, data))
                return false;
        }
    }

    void clear_sides()
    {
        std::string now;
        int e = runs_ ? store_.get(o_->pend, &now) : EINVAL;
        if (e && e != ENOENT)
            return;
        std::vector<Pending> live = fd::fat_pend_runs(now, vol_, true);
        for (const std::string& n : store_.list(o_->side)) {
            WorkAsk x{};
            if (side_parse(n, pre_, &x) && std::find(run_, run_ + runs_, x.run) != run_ + runs_ && !has(live, x.run))
                store_.remove(o_->side + "/" + n);
        }
    }

private:
    using Pending = std::pair<uint64_t, uint64_t>;

    static bool has(const std::vector<Pending>& v, uint64_t run)
    {
        return std::any_of(v.begin(), v.end(), [run](const Pending& p) { return p.first == run; });
    }

    static void tidy(std::string& s)
    {
        for (char& c : s)
            if (c != '\n' && ((uint8_t)c < 0x20 || c == 0x7f))
                c = '?';
    }

    bool refuse(const WorkAsk& a, const char* why) const
    {
        fprintf(stderr, "funeos-fatck: worker request %u refused: %s\n", a.op, why);
        return false;
    }

    bool ready(short what)
    {
        for (;;) {
            int64_t left = until_ ? until_ - fd::clock_ms(CLOCK_MONOTONIC) : 1000;
            if (left <= 0) {
                fprintf(stderr, "funeos-fatck: worker past its bound, stopped\n");
                return false;
            }
            pollfd p = {link_, what, 0};
            int r = poll(&p, 1, (int)std::min<int64_t>(left, 1000));
            if (r > 0)
                return true;
            if (r < 0 && errno != EINTR)
                return false;
        }
    }

    bool take(void* data, size_t n)
    {
        for (size_t at = 0; at < n;) {
            if (!ready(POLLIN))
                return false;
            ssize_t k = recv(link_, (char*)data + at, n - at, MSG_DONTWAIT);
            if (k < 0 && (errno == EINTR || errno == EAGAIN))
                continue;
            if (k <= 0)
                return false;
            at += (size_t)k;
        }
        return true;
    }

    bool give(const void* data, size_t n)
    {
        for (size_t at = 0; at < n;) {
            if (!ready(POLLOUT))
                return false;
            ssize_t k = send(link_, (const char*)data + at, n - at, MSG_NOSIGNAL | MSG_DONTWAIT);
            if (k < 0 && (errno == EINTR || errno == EAGAIN))
                continue;
            if (k <= 0)
                return false;
            at += (size_t)k;
        }
        return true;
    }

    bool known(uint64_t run) const
    {
        return has(mine_, run) || std::find(run_, run_ + runs_, run) != run_ + runs_;
    }

    const char* refused_end(const WorkAsk& a, const std::string& data) const
    {
        if (a.slot > (uint32_t)fd::kFatUnfinished || data.compare(0, 2, std::to_string(a.slot) + "\n") != 0)
            return "exit";
        int vols = 0, crcs = 0;
        for (size_t at = 0; at < data.size();) {
            size_t e = std::min(data.find('\n', at), data.size());
            std::string l = data.substr(at, e - at);
            at = e + 1;
            if (l.compare(0, 4, "vol ") == 0 && (vols++ || l.compare(4, l.npos, vol_) != 0))
                return "volume";
            if (l.compare(0, 7, "fatcrc ") == 0 &&
                (crcs++ || l.size() != 15 || l.find_first_not_of("0123456789abcdef", 7) != l.npos))
                return "fatcrc";
        }
        return o_ && !vols ? "volume" : nullptr;
    }

    const char* refused_data(const WorkAsk& a, const std::string& data) const
    {
        if (a.op == kPutEnd)
            return refused_end(a, data);
        if (a.op == kPutFile && a.slot == kPend) {
            if (!pend_read_ || !fd::fat_pend_keeps(pend_, data, vol_))
                return "another card's pending repair";
            std::vector<Pending> own = fd::fat_pend_runs(data, vol_, true);
            bool all = std::all_of(own.begin(), own.end(), [this](const Pending& p) {
                return has(mine_, p.first) || (!full_ && known(p.first));
            });
            if (!all || own.size() > std::max<size_t>(mine_.size(), 1))
                return "pending run";
        }
        if (a.op == kAppend) {
            bool fresh = a.slot == kLogNew;
            auto fits = [&](uint64_t r) { return has(others_, r) ? fresh : known(r); };
            if (!fd::fat_log_whole(data, fits))
                return "log line";
        }
        return nullptr;
    }

    const char* refused_run(const WorkAsk& a)
    {
        int64_t late = fd::clock_ms(CLOCK_BOOTTIME) + (int64_t)(mine_.size() + others_.size()) + 1;
        if ((int64_t)a.run < from_ || (int64_t)a.run > late || has(others_, a.run))
            return "run number";
        uint32_t i = 0;
        while (i < runs_ && run_[i] != a.run)
            i++;
        if (i == kWorkRuns)
            return "run count";
        if (a.slot == kSideWindow &&
            (a.at >= o_->total || (i < runs_ && windows_[i] >= fd::kFatWindows + fd::kFatDirWindows)))
            return "window";
        if (i == runs_)
            run_[runs_++] = a.run;
        windows_[i] += a.slot == kSideWindow;
        return nullptr;
    }

    const char* refused(const WorkAsk& a)
    {
        if (a.op == kPutProgress)
            return progress_.empty() ? "slot" : a.len && a.len <= kWorkProgress ? nullptr : "length";
        if (a.op == kPutEnd)
            return a.len && a.len <= kWorkEnd ? nullptr : "length";
        if (!o_)
            return "check";
        if (a.op == kList)
            return a.len ? "length" : nullptr;
        if (a.slot >= kSlots)
            return "slot";
        bool side = a.slot == kSideTab || a.slot == kSideWindow;
        if (side && a.op != kRemove && a.flag)
            return "slot";
        if ((a.op == kPutFile || a.op == kAppend || a.op == kRemove || a.op == kRename) && ++writes_ > kWorkWrites)
            return "count";
        switch (a.op) {
        case kSizeOf:
            return a.slot != kLog && a.slot != kLogOld ? "slot" : a.len ? "length" : nullptr;
        case kReadAt:
            return a.slot == kLogNew                               ? "slot"
                   : !a.len || a.len > kWorkChunk                  ? "length"
                   : a.off > (uint64_t)fd::kFatLogCap + kWorkChunk ? "offset"
                                                                   : nullptr;
        case kPutFile: {
            if (a.slot == kLog || a.slot == kLogOld)
                return "slot";
            uint32_t most = a.slot == kLogNew       ? 0
                            : a.slot == kPend       ? kWorkPend
                            : a.slot == kSideWindow ? kWorkWindow
                                                    : (uint32_t)fd::kFatLogCap;
            if (a.len > most || !spend(a.len))
                return "length";
            return side ? refused_run(a) : nullptr;
        }
        case kAppend:
            return a.slot != kLog && a.slot != kLogNew                  ? "slot"
                   : a.len > kWorkAppend || a.flag > 1 || !spend(a.len) ? "length"
                                                                        : nullptr;
        case kRemove:
            return a.slot != kLogNew && !side     ? "slot"
                   : a.len || a.flag > 1          ? "length"
                   : side && has(others_, a.run) ? "run number"
                                                  : nullptr;
        case kRename:
            return a.len                                                                              ? "length"
                   : (a.slot == kLog && a.to == kLogOld) || (a.slot == kLogNew && a.to == kLog) ? nullptr
                                                                                                      : "slot";
        default:
            return "request";
        }
    }

    bool spend(uint32_t n)
    {
        spent_ += n;
        return spent_ <= kWorkBudget;
    }

    bool grows(const WorkAsk& a, const std::string& data)
    {
        if (a.slot != kLog)
            return true;
        grown_ += data.size();
        lines_ += (uint32_t)std::count(data.begin(), data.end(), '\n');
        return grown_ <= kWorkGrown && lines_ <= kWorkLines;
    }

    std::string path(const WorkAsk& a, uint32_t slot) const
    {
        return slot == kLog      ? o_->log
               : slot == kLogOld ? o_->log + ".1"
               : slot == kLogNew ? o_->log + ".new"
               : slot == kPend   ? o_->pend
                                 : o_->side + "/" + side_name(pre_, a);
    }

    int other_lines(const std::string& at, std::vector<std::string>* lines, std::vector<bool>* found)
    {
        std::string text;
        int e = store_.get(at, &text);
        for (size_t i = 0; i < others_.size(); i++)
            if (!(*found)[i])
                (*found)[i] = fd::fat_log_part(text, others_[i].first, others_[i].second,
                                               [&](const std::string& l) { (*lines)[i] += l; }) != ENOENT;
        return e == ENOENT ? 0 : e;
    }

    bool keeps_others(uint32_t slot)
    {
        std::vector<std::string> want(others_.size());
        std::vector<bool> now(others_.size()), found;
        int e = others_.empty() ? 0 : other_lines(o_->log, &want, &now);
        found = now;
        if (!e && std::find(now.begin(), now.end(), false) != now.end())
            e = other_lines(o_->log + ".1", &want, &found);
        if (e)
            return false;
        if (slot == kLog)
            return now == found;
        std::string text;
        if (store_.get(o_->log + ".new", &text))
            return false;
        size_t theirs = 0;
        for (size_t i = 0; i < want.size(); i++) {
            if (fd::fat_log_run(text, others_[i].first) != want[i])
                return false;
            theirs += want[i].size();
        }
        return text.size() - theirs <= fd::kFatRunMost;
    }

    int read_at(const std::string& path, uint64_t off, size_t n, std::string* out) const
    {
        int f = open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
        if (f < 0)
            return errno ? errno : EIO;
        out->resize(n);
        size_t got = 0;
        int e = 0;
        while (got < n) {
            ssize_t k = pread(f, &(*out)[got], n - got, (off_t)(off + got));
            if (k < 0 && errno == EINTR)
                continue;
            if (k < 0)
                e = errno ? errno : EIO;
            if (k <= 0)
                break;
            got += (size_t)k;
        }
        close(f);
        out->resize(e ? 0 : got);
        return e;
    }

    bool answer(const WorkAsk& a, const std::string& data)
    {
        WorkAnswer r{};
        std::string back;
        if (a.op == kList) {
            for (const std::string& n : store_.list(o_->side)) {
                WorkAsk x{};
                if (side_parse(n, pre_, &x) && !has(others_, x.run) && back.size() + n.size() < kWorkEnd)
                    back += n + "\n";
            }
        } else {
            std::string p = path(a, a.slot);
            switch (a.op) {
            case kSizeOf:
                r.size = store_.size(p);
                break;
            case kReadAt:
                r.err = read_at(p, a.off, a.len, &back);
                break;
            case kPutFile:
                r.err = store_.put(p, data) ? 0 : EIO;
                break;
            case kAppend:
                r.err = store_.size(p) + (long long)data.size() > (long long)fd::kFatLogCap || !grows(a, data) ? EFBIG
                        : store_.append(p, data, a.flag)                                                       ? 0
                                                                                                               : EIO;
                break;
            case kRemove:
                r.err = store_.remove(p) ? 0 : EIO;
                break;
            case kRename:
                if (!keeps_others(a.slot))
                    return refuse(a, "another card's log");
                r.err = store_.rename(p, path(a, a.to)) ? 0 : EIO;
                break;
            default:
                return false;
            }
        }
        r.len = (uint32_t)back.size();
        return give(&r, sizeof r) && (back.empty() || give(back.data(), back.size()));
    }

    int link_;
    const fd::FatRepairOpts* o_;
    std::string vol_, progress_, pre_, pend_;
    int64_t from_, until_;
    bool pend_read_ = false, full_ = false;
    fd::FatFileStore store_;
    std::vector<Pending> mine_, others_;
    uint64_t run_[kWorkRuns] = {}, spent_ = 0, grown_ = 0;
    uint32_t windows_[kWorkRuns] = {}, runs_ = 0, writes_ = 0, lines_ = 0;
};

[[noreturn]] void work_end(const fd::FatCheck& c)
{
    std::string text = fd::fat_results(c);
    WorkAsk a{};
    a.op = kPutEnd;
    a.slot = (uint32_t)c.exit;
    a.len = (uint32_t)text.size();
    bool ok = text.size() <= kWorkEnd && link_send(kWorkLink, &a, sizeof a) &&
              link_send(kWorkLink, text.data(), text.size());
    _exit(ok ? 0 : kWorkLost);
}

int work(int argc, char** argv)
{
    if (argc != 9 || geteuid() == 0 || getegid() == 0)
        return usage();
    uint64_t v[7];
    for (int i = 0; i < 7; i++)
        v[i] = strtoull(argv[i + 2], nullptr, 10);
    uint64_t size = v[0], bound = v[1];
    bool fix = !strcmp(argv[1], "repair"), blk = v[6];
    fd::FatProgress prog;
    prog.sink = [](const std::string& line) {
        WorkAsk a{};
        a.op = kPutProgress;
        a.len = (uint32_t)line.size();
        if (!link_send(kWorkLink, &a, sizeof a) || !link_send(kWorkLink, line.data(), line.size()))
            _exit(kWorkLost);
    };
    fd::FatFdReader r(kWorkCard);
    fd::FatAlloc a;
    if (!fix)
        work_end(fd::fat_check(r, size, a, v[2] ? &prog : nullptr, (int64_t)bound));
    fd::FatRepairOpts o;
    if (v[2])
        o.progress = &prog;
    o.bound = bound;
    o.serial = (uint32_t)v[3];
    o.total = (uint32_t)v[4];
    o.start = v[5];
    o.log = "log";
    o.pend = "pend";
    o.side = "side";
    fd::FatFdWriter w(kWorkCard, blk);
    if (blk && !w.bounce) {
        fd::FatCheck c;
        c.exit = fd::kFatIo;
        c.why = "nomem";
        c.vol = fd::fat_vol(o.serial, o.total);
        work_end(c);
    }
    WorkStore store(kWorkLink, o.serial);
    work_end(fd::fat_repair(r, w, store, size, a, o));
}

[[noreturn]] void work_lost(const char* step)
{
    fprintf(stderr, "funeos-fatck: worker %s, no result\n", step);
    _exit(kWorkLost);
}

[[noreturn]] void work_run(int f, uint64_t size, size_t need, int64_t bound, const std::string& vol,
                           const std::string& out, const std::string& progress, const fd::FatRepairOpts* o, bool blk)
{
    std::string exe = fd::board::kFsckExfat;
    fd::SvcSpawn s;
    s.name = kWorkName;
    s.argv = {s.name, o ? "repair" : "check"};
    for (uint64_t v : {size, (uint64_t)bound, (uint64_t)!progress.empty(), (uint64_t)(o ? o->serial : 0),
                       (uint64_t)(o ? o->total : 0), o ? o->start : 0, (uint64_t)blk})
        s.argv.push_back(std::to_string(v));
    s.uid = (uid_t)fd::board::kFsckId;
    s.gid = (gid_t)fd::board::kFsckId;
    s.pdeath = true;
    s.strict = true;
    s.nice = 0;
    s.oom = -1000;
    s.root = exe.substr(0, exe.rfind('/'));
    s.ctl = f;
    s.limits = {{RLIMIT_NOFILE, 0}, {RLIMIT_NPROC, 1}, {RLIMIT_CORE, 0}};
    if (fd::kFatRlimits) {
        uint64_t as = 0, data = 0;
        if (fd::fat_limits(need, &as, &data) != 0)
            stop(out, fd::kFatIo, "limit");
        s.limits.push_back({RLIMIT_DATA, data});
        s.limits.push_back({RLIMIT_AS, as});
    }
    int link[2], said[2];
    s.exe = open("/proc/self/exe", O_RDONLY | O_CLOEXEC);
    if (s.exe < 0 || socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, link) != 0 ||
        pipe2(said, O_CLOEXEC | O_NONBLOCK) != 0)
        work_lost("not started");
    s.data = link[1];
    s.log = said[1];
    take_stop(SIGKILL);
    pid_t pid = kid_spawn(s);
    if (pid <= 0)
        work_lost("not started");
    close(s.exe);
    close(link[1]);
    close(said[1]);
    int code = 0;
    std::string text;
    WorkDesk desk(link[0], o, vol, progress, bound);
    bool ok = desk.serve(&code, &text);
    kill(pid, SIGKILL);
    kid_pid = 0;
    int st = 0;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {
    }
    desk.clear_sides();
    if (!ok) {
        char b[256];
        ssize_t n = read(said[0], b, sizeof b);
        for (ssize_t i = 0; i < n; i++)
            if (b[i] != '\n' && (b[i] < ' ' || b[i] == 0x7f))
                b[i] = '?';
        if (n > 0)
            fprintf(stderr, "funeos-fatck: worker: %.*s%s", (int)n, b, b[n - 1] == '\n' ? "" : "\n");
        work_lost(WIFEXITED(st) ? ("exit " + std::to_string(WEXITSTATUS(st))).c_str()
                                : ("signal " + std::to_string(WTERMSIG(st))).c_str());
    }
    put_result(out, text);
    _exit(code);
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

int close_record(const std::string& path, const std::string& record, const std::string& vol)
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
    if (rc != fd::kFatClean || (vol.empty() ? v.dirty : vol != fd::fat_vol(v.serial, v.total)))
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
                         const std::string& start, const std::string& fs, const std::string& progress,
                         fd::FatRepairOpts o)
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
    if (FILE* adj = fopen("/proc/self/oom_score_adj", "we")) {
        fputs("-1000\n", adj);
        fclose(adj);
    }
    if constexpr (*fd::board::kFsckExfat != 0)
        work_run(f, size, need, (int64_t)o.bound, fd::fat_vol(o.serial, o.total), out, progress, &o, blk);
    if (fd::fat_limit(need))
        stop(out, fd::kFatIo, "limit");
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
    if constexpr (*fd::board::kFsckExfat != 0)
        if (argc > 0 && !strcmp(argv[0], kWorkName))
            return work(argc, argv);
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
        if (fix || record.empty() || !claim.empty() || !out.empty() || !probe_path.empty() || !start.empty() ||
            !pend.empty() || !log.empty() || !side.empty() || !progress.empty() ||
            !key_path.empty() || !fmt_path.empty() || !dev.empty() || !cid.empty() || !bound.empty() ||
            !rep_path.empty() || !layout_path.empty() || !fs.empty())
            return usage();
        return close_record(close_path, record, vol);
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
        repair(f, claim, out, vol, start, fs, progress, o);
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
    bool fits = fd::fat_geom(s, size, &g, &why) == fd::kFatClean;
    int64_t ms = bound.empty() ? 0 : (int64_t)strtoull(bound.c_str(), nullptr, 10);
    if constexpr (*fd::board::kFsckExfat != 0)
        work_run(f, size, fits ? fd::fat_check_need(g) : fd::fat_repair_bound(size), ms,
                 fits ? fd::fat_vol(g.serial, g.total) : "", out, progress, nullptr, false);
    if (fits && fd::fat_limit(fd::fat_check_need(g)))
        stop(out, fd::kFatIo, "limit");
    fd::FatAlloc a;
    finish(out, fd::fat_check(r, size, a, progress.empty() ? nullptr : &prog, ms));
}
