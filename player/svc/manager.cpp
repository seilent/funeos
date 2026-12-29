#include "manager.h"

#include <algorithm>
#include <chrono>
#include <cerrno>
#include <climits>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/vfs.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#include "../board/board.h"
#include "../core/clock.h"
#include "../core/jpeg.h"
#include "../core/log.h"
#include "../core/logevent.h"
#include "../core/memledger.h"
#include "../lib/util.h"
#include "admit.h"
#include "keystxt.h"
#include "proto.h"

namespace fd {

namespace sp = svcproto;

namespace {

constexpr int64_t kReapMs = 10000;
constexpr int64_t kHupGraceMs = 300;
constexpr int64_t kLowMemStepMs = 1000;
constexpr int kCanvasUi = 1, kCanvasHold = 2;
static_assert(kSvcBundleMax <= UINT32_MAX, "install progress counts a package in 32 bits");
static_assert(kSvcArtMaxBytes <= board::kMem.art_source && kSvcArtMaxBytes <= sp::artMaxBytes,
              "svc art stays under the art source cap and the protocol cap");
constexpr int64_t kSlotWaitMs = 100;
constexpr int kClassKeep = 0, kClassUser = 1, kClassWork = 2;
constexpr uint64_t kTmpFloor = 8ull << 20;

bool keys_read(const std::string& path, std::string& buf, struct stat& st)
{
    int f = ::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (f < 0)
        return false;
    bool ok = fstat(f, &st) == 0 && S_ISREG(st.st_mode);
    buf.resize(kSvcKeysTxtMax + 1);
    size_t got = 0;
    while (ok && got < buf.size()) {
        ssize_t n = ::read(f, &buf[got], buf.size() - got);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            break;
        got += (size_t)n;
    }
    ::close(f);
    buf.resize(got);
    return ok;
}

void keys_wipe(std::string& buf)
{
    buf.resize(kSvcKeysTxtMax + 1);
    explicit_bzero(&buf[0], buf.size());
    buf.clear();
}
constexpr uint64_t kFloorStop = 64ull << 20;
constexpr uint64_t kAsSlack = 16ull << 20;
constexpr off_t kLogCap = 65536;
constexpr int kLogLines = 50;
constexpr size_t kLogLine = 512;
constexpr int kNofile = kSvcHelperFds, kNproc = 8;
constexpr int64_t kHeldRetryMs = 500;
constexpr long kTmpfsMagic = 0x01021994;
constexpr int kDirFlags = O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC;
constexpr size_t kPrefsMax = 4096, kPrefsCount = 8, kPrefValueMax = 16;
constexpr size_t kFaultLine = 17, kFaultKeys = 64;

std::string slurp(const std::string& path, size_t cap = 65536)
{
    std::string out;
    int f = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (f < 0)
        return out;
    char buf[4096];
    while (out.size() < cap) {
        ssize_t n = read(f, buf, sizeof buf);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            break;
        out.append(buf, (size_t)n);
    }
    ::close(f);
    return out;
}

bool read_format(const std::string& path, uint32_t& v)
{
    v = 0;
    int f = ::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (f < 0)
        return errno == ENOENT;
    struct stat st;
    char buf[16] = {};
    bool ok = fstat(f, &st) == 0 && S_ISREG(st.st_mode) && st.st_uid == geteuid() && st.st_size > 1 &&
              st.st_size < (off_t)sizeof buf && read(f, buf, (size_t)st.st_size) == st.st_size;
    ::close(f);
    char* end = nullptr;
    unsigned long n = ok ? strtoul(buf, &end, 10) : 0;
    if (!ok || end == buf || *end != '\n' || end[1] || n > UINT32_MAX)
        return false;
    v = (uint32_t)n;
    return true;
}

bool write_format(const std::string& path, uint32_t v)
{
    std::string text = std::to_string(v) + "\n";
    return write_atomic(path, text.data(), text.size(), "", 0600) && fsync_dir(dir_of(path));
}

SvcFileRead read_owned(const std::string& path, size_t cap, std::string& text, std::string& why)
{
    text.clear();
    why.clear();
    int f = ::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (f < 0) {
        int e = errno;
        why = strerror(e);
        return e == ENOENT ? SvcFileRead::Absent : SvcFileRead::Unreadable;
    }
    struct stat st;
    if (fstat(f, &st) != 0)
        why = strerror(errno);
    else if (!S_ISREG(st.st_mode))
        why = "not a regular file";
    else if (st.st_uid != geteuid())
        why = "owned by uid " + std::to_string(st.st_uid);
    else if (st.st_size > (off_t)cap)
        why = "over " + std::to_string(cap) + " bytes";
    text.resize(why.empty() ? (size_t)st.st_size : 0);
    size_t got = 0;
    while (got < text.size()) {
        ssize_t n = ::read(f, &text[got], text.size() - got);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0) {
            why = n < 0 ? strerror(errno) : "shorter than its size";
            break;
        }
        got += (size_t)n;
    }
    ::close(f);
    if (!why.empty())
        text.clear();
    return why.empty() ? SvcFileRead::Ok : SvcFileRead::Unreadable;
}

const char* prefs_rule(const std::vector<std::pair<std::string, std::string>>& have, const std::string& k,
                       const std::string& v)
{
    if (!svc_setting_key_ok(k))
        return "bad key";
    if (v.size() > kPrefValueMax)
        return "value too long";
    if (!svc_text_ok(v))
        return "value not text";
    if (std::any_of(have.begin(), have.end(), [&](const auto& p) { return p.first == k; }))
        return "key twice";
    if (have.size() == kPrefsCount)
        return "too many lines";
    return nullptr;
}

bool prefs_ok(const std::vector<std::pair<std::string, std::string>>& prefs)
{
    std::vector<std::pair<std::string, std::string>> have;
    for (const auto& p : prefs) {
        if (prefs_rule(have, p.first, p.second))
            return false;
        have.push_back(p);
    }
    return true;
}

SvcFileRead read_prefs(const std::string& path, std::vector<std::pair<std::string, std::string>>& out,
                       std::string& why)
{
    out.clear();
    std::string text;
    SvcFileRead r = read_owned(path, kPrefsMax, text, why);
    if (r != SvcFileRead::Ok)
        return r;
    int line = 0;
    for (size_t a = 0; a < text.size();) {
        line++;
        size_t b = text.find('\n', a), eq = text.find('=', a);
        const char* rule = b == std::string::npos ? "no newline at the end" : eq > b ? "no =" : nullptr;
        std::string k = rule ? "" : text.substr(a, eq - a), v = rule ? "" : text.substr(eq + 1, b - eq - 1);
        if (!rule)
            rule = prefs_rule(out, k, v);
        if (rule) {
            out.clear();
            why = "line " + std::to_string(line) + ": " + rule;
            return SvcFileRead::Bad;
        }
        out.push_back({k, v});
        a = b + 1;
    }
    return SvcFileRead::Ok;
}

SvcFileRead read_fault(const std::string& path, std::set<uint64_t>& out, std::string& why)
{
    out.clear();
    std::string text;
    SvcFileRead r = read_owned(path, kFaultKeys * kFaultLine, text, why);
    if (r != SvcFileRead::Ok)
        return r;
    for (size_t a = 0; a < text.size(); a += kFaultLine) {
        const char* p = text.c_str() + a;
        if (text.size() - a < kFaultLine || strspn(p, "0123456789abcdef") != kFaultLine - 1 ||
            p[kFaultLine - 1] != '\n') {
            out.clear();
            why = "line " + std::to_string(a / kFaultLine + 1) + ": not a card key";
            return SvcFileRead::Bad;
        }
        out.insert(strtoull(p, nullptr, 16));
    }
    return SvcFileRead::Ok;
}

bool own_dir(const std::string& path, mode_t mode)
{
    if (::mkdir(path.c_str(), mode) != 0 && errno != EEXIST)
        return false;
    int d = ::open(path.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (d < 0)
        return false;
    struct stat st;
    bool ok = fstat(d, &st) == 0 && st.st_uid == geteuid() && ((st.st_mode & 07777) == mode || fchmod(d, mode) == 0);
    ::close(d);
    return ok;
}

void drain(int fd)
{
    uint64_t x;
    while (fd >= 0 && read(fd, &x, sizeof x) > 0) {
    }
}

void epoll_set(int ep, int op, int fd)
{
    if (ep < 0 || fd < 0)
        return;
    epoll_event ev{};
    ev.events = EPOLLIN;
    ev.data.fd = fd;
    epoll_ctl(ep, op, fd, &ev);
}

std::string hex_of(const std::string& b)
{
    static const char hex[] = "0123456789abcdef";
    std::string out;
    for (unsigned char c : b) {
        out += hex[c >> 4];
        out += hex[c & 15];
    }
    return out;
}

int need_class(uint32_t needs)
{
    return needs & kSvcNeedKeep ? kClassKeep : needs & ~kSvcNeedWork ? kClassUser : kClassWork;
}

bool proc_cpu(const std::string& stat, uint64_t* ticks)
{
    size_t r = stat.rfind(')');
    if (r == std::string::npos)
        return false;
    const char* p = stat.c_str() + r + 1;
    unsigned long long ut = 0, st = 0;
    char state;
    int n = sscanf(p, " %c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %llu %llu", &state, &ut, &st);
    if (n != 3)
        return false;
    *ticks = ut + st;
    return true;
}

}

const char* svc_phase_name(SvcPhase p)
{
    switch (p) {
    case SvcPhase::Off:
        return "off";
    case SvcPhase::Hello:
        return "hello";
    case SvcPhase::Ready:
        return "ready";
    case SvcPhase::Quit:
        return "quit";
    case SvcPhase::Kill:
        return "kill";
    }
    return "?";
}

const char* svc_exit_name(SvcExitWhy w)
{
    switch (w) {
    case SvcExitWhy::Crash:
        return "crash";
    case SvcExitWhy::Exited:
        return "exited";
    case SvcExitWhy::Limits:
        return "limits";
    case SvcExitWhy::Fault:
        return "fault";
    case SvcExitWhy::Lowmem:
        return "lowmem";
    case SvcExitWhy::Timeout:
        return "timeout";
    case SvcExitWhy::Closed:
        return "closed";
    }
    return "?";
}

bool SvcOps::reap(pid_t pid, int* status)
{
    int st = 0;
    pid_t r;
    while ((r = waitpid(pid, &st, WNOHANG)) < 0 && errno == EINTR) {
    }
    if (r == 0)
        return false;
    *status = r == pid ? st : -1;
    return true;
}

void SvcOps::kill(pid_t pid)
{
    if (pid > 0)
        ::kill(pid, SIGKILL);
}

void SvcOps::term(pid_t pid)
{
    if (pid > 0)
        ::kill(pid, SIGTERM);
}

void SvcOps::kill_uid(uid_t uid) { uid_kill(proc, uid); }

std::vector<pid_t> SvcOps::pids(uid_t uid) { return uid_pids(proc, uid); }

std::vector<SvcIpcObj> SvcOps::ipc(uid_t uid) { return uid_ipc(sysvipc, uid); }

void SvcOps::ipc_remove(const SvcIpcObj& o) { ipc_drop(o); }

int SvcOps::free_bytes(const std::string& path, uint64_t& free)
{
    struct statvfs v;
    if (statvfs(path.c_str(), &v) != 0)
        return errno;
    free = (uint64_t)v.f_bavail * (uint64_t)v.f_frsize;
    return 0;
}

uid_t SvcOps::owner(const struct stat& st, const char*) { return st.st_uid; }

dev_t SvcOps::device(const struct stat& st, const char*) { return st.st_dev; }

void SvcOps::stop(pid_t pid)
{
    if (pid > 0)
        ::kill(pid, SIGSTOP);
}

void SvcOps::cont(pid_t pid)
{
    if (pid > 0)
        ::kill(pid, SIGCONT);
}

int64_t SvcOps::fd_size(int fd)
{
    struct stat st;
    return fstat(fd, &st) == 0 ? (int64_t)st.st_size : -1;
}

bool SvcOps::read_only(const std::string& path)
{
    struct statvfs v;
    return statvfs(path.c_str(), &v) == 0 && (v.f_flag & ST_RDONLY);
}

bool SvcOps::rename_path(const std::string& from, const std::string& to)
{
    return rename_sync(from.c_str(), to.c_str()) == 0;
}

SvcFileRead SvcUids::load(const std::string& path, int base, int count, int base2, int count2)
{
    path_ = path;
    base_ = base;
    count_ = count;
    base2_ = base2;
    count2_ = count2;
    map_.clear();
    std::string text, why;
    SvcFileRead r = read_owned(path, 4096, text, why);
    if (r == SvcFileRead::Unreadable)
        fprintf(stderr, "funeos: svc: %s not read, %s\n", path.c_str(), why.c_str());
    int lines = 0, bad = 0, first = 0;
    size_t a = 0;
    while (a < text.size()) {
        size_t b = text.find('\n', a);
        if (b == std::string::npos)
            b = text.size();
        std::string line = text.substr(a, b - a);
        a = b + 1;
        lines++;
        char id[16];
        int uid;
        char extra;
        bool used = false;
        bool ok = sscanf(line.c_str(), "%d %15s %c", &uid, id, &extra) == 2 && owns(uid) && svc_id_ok(id) &&
                  get(id) < 0;
        for (const auto& e : map_)
            used = used || (ok && e.first == uid);
        if (ok && !used) {
            map_.push_back({uid, id});
            continue;
        }
        bad++;
        first = first ? first : lines;
    }
    if (bad)
        fprintf(stderr, "funeos: svc: %s: %d lines not read, the first line %d\n", path.c_str(), bad, first);
    return bad ? SvcFileRead::Bad : r;
}

bool SvcUids::owns(int uid) const
{
    return (uid >= base_ && uid < base_ + count_) || (uid >= base2_ && uid < base2_ + count2_);
}

int SvcUids::get(const std::string& id) const
{
    for (const auto& e : map_)
        if (e.second == id)
            return e.first;
    return -1;
}

int SvcUids::take(const std::string& id)
{
    int have = get(id);
    if (have >= 0)
        return have;
    for (const auto& [b, n] : {std::pair<int, int>{base_, count_}, {base2_, count2_}})
        for (int u = b; u < b + n; u++) {
            bool used = false;
            for (const auto& e : map_)
                used = used || e.first == u;
            if (used)
                continue;
            map_.push_back({u, id});
            if (!save()) {
                map_.pop_back();
                return -1;
            }
            return u;
        }
    return -1;
}

bool SvcUids::drop(const std::string& id)
{
    for (size_t i = 0; i < map_.size(); i++)
        if (map_[i].second == id) {
            auto keep = map_[i];
            map_.erase(map_.begin() + (long)i);
            if (save())
                return true;
            map_.insert(map_.begin() + (long)i, keep);
            return false;
        }
    return false;
}

bool SvcUids::save() const
{
    std::string text;
    for (const auto& e : map_)
        text += std::to_string(e.first) + " " + e.second + "\n";
    return write_atomic(path_, text.data(), text.size(), "", 0600) && fsync_dir(dir_of(path_));
}

uint64_t svc_fd_bytes(const std::string& fd_dir, std::set<std::pair<uint64_t, uint64_t>>& seen)
{
    uint64_t sum = 0;
    DIR* d = opendir(fd_dir.c_str());
    if (!d)
        return 0;
    while (dirent* e = readdir(d)) {
        if (e->d_name[0] == '.')
            continue;
        std::string path = fd_dir + "/" + e->d_name;
        struct stat st;
        struct statfs fs;
        if (stat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode) || statfs(path.c_str(), &fs) != 0 ||
            (long)fs.f_type != kTmpfsMagic || !seen.insert({(uint64_t)st.st_dev, (uint64_t)st.st_ino}).second)
            continue;
        sum += (uint64_t)st.st_blocks * 512;
    }
    closedir(d);
    return sum;
}

namespace {

using Miss = std::pair<uint64_t, int64_t>;

std::vector<Miss>::iterator miss_at(std::vector<Miss>& v, uint64_t key)
{
    return std::lower_bound(v.begin(), v.end(), Miss(key, INT64_MIN));
}

uint64_t tree_bytes(int at, uid_t uid, int depth, std::set<std::pair<uint64_t, uint64_t>>& seen)
{
    uint64_t sum = 0;
    DIR* d = fdopendir(at);
    if (!d) {
        ::close(at);
        return 0;
    }
    while (dirent* e = readdir(d)) {
        struct stat st;
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..") ||
            fstatat(dirfd(d), e->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0 || st.st_uid != uid)
            continue;
        if (seen.insert({(uint64_t)st.st_dev, (uint64_t)st.st_ino}).second)
            sum += (uint64_t)st.st_blocks * 512;
        if (S_ISDIR(st.st_mode) && depth < 4) {
            int sub = openat(dirfd(d), e->d_name, kDirFlags);
            if (sub >= 0)
                sum += tree_bytes(sub, uid, depth + 1, seen);
        }
    }
    closedir(d);
    return sum;
}

uint64_t dir_bytes(const std::string& dir, uid_t uid, std::set<std::pair<uint64_t, uint64_t>>& seen)
{
    int d = ::open(dir.c_str(), kDirFlags);
    return d < 0 ? 0 : tree_bytes(d, uid, 0, seen);
}

void sweep_at(SvcOps& ops, int d, uid_t uid, int depth, dev_t dev)
{
    DIR* dp = fdopendir(d);
    if (!dp) {
        ::close(d);
        return;
    }
    std::vector<std::string> names, dirs;
    while (dirent* e = readdir(dp)) {
        struct stat st;
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..") ||
            fstatat(dirfd(dp), e->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0 || ops.device(st, e->d_name) != dev)
            continue;
        if (ops.owner(st, e->d_name) == uid)
            names.push_back(e->d_name);
        else if (S_ISDIR(st.st_mode) && depth < 4)
            dirs.push_back(e->d_name);
    }
    for (const std::string& n : names)
        svc_remove_tree(dirfd(dp), n.c_str(),
                        [&ops](const struct stat& st, const char* x) { return ops.device(st, x); });
    for (const std::string& n : dirs) {
        int sub = openat(dirfd(dp), n.c_str(), kDirFlags);
        if (sub >= 0)
            sweep_at(ops, sub, uid, depth + 1, dev);
    }
    closedir(dp);
}

void sweep_dir(SvcOps& ops, const std::string& dir, uid_t uid)
{
    int d = ::open(dir.c_str(), kDirFlags);
    struct stat top;
    if (d >= 0 && fstat(d, &top) == 0)
        sweep_at(ops, d, uid, 0, top.st_dev);
    else if (d >= 0)
        ::close(d);
}

}

struct SvcManager::Run {
    std::string id;
    SvcManifest m;
    uid_t uid = 0;
    pid_t pid = 0;
    uint32_t gen = 0;
    int io = 0;
    bool lowmem = false, termed = false, sampled = false, evicted = false;
    uint64_t kb = 0;
    std::shared_ptr<Pipes> pipes;
    int log = -1, log_file = -1;
    std::string log_part;
    int64_t log_window = 0;
    int log_count = 0, log_dropped = 0;
    SvcPhase phase = SvcPhase::Hello;
    int64_t hello_by = 0, ping_at = 0, pong_by = 0, quit_by = 0, reap_by = 0, hup_by = 0;
    uint16_t seq = 0, ping_seq = 0;
    bool ping_out = false, touched = false, exited = false, counted = false, net_hold = false, stuck = false;
    uint32_t net_reasons = 0;
    int64_t net_dl_at = -1;
    bool hup = false;
    int status = 0;
    std::string why;
    int mem_over = 0;
    std::deque<std::pair<int64_t, uint64_t>> cpu;
    int64_t quiet_since = 0, sample_at = 0, ready_at = 0;
    bool sample_out = false;
    std::string notice_title, notice_text;
    int sent_link = -1, sent_card = -1, sent_bulk = -1, sent_debug = -1;
    uint32_t sent_gen = 0;
    uint64_t sent_key = 0;
    int sent_src = -1;
    int64_t sent_anchor = 0;
    struct Ask {
        int64_t at = 0;
        int tries = 0;
        bool done = false;
    };
    std::map<uint64_t, Ask> track_asks;
    std::deque<uint64_t> lyric_asks;
    std::map<uint16_t, PageAsk> page_asks;
    std::map<uint16_t, FavAsk> fav_sets;
    uint16_t get_seq = 0, act_seq = 0;
    ActAsk act;
    std::set<uint16_t> secret_asks;
    uint64_t feats = 0;
    int64_t asks_by = INT64_MAX;
    int faults = 0;
    struct ArtOut {
        bool on = false;
        ArtWant want;
        uint32_t gen = 0, total = 0;
        uint16_t seq = 0;
        std::vector<uint8_t> buf;
        int64_t by = 0;
    } art;
    uint32_t art_gen = 0;
    bool art_refused = false, art_room = false, job = false;
    uint32_t stop_opens = 0;
    bool stop_seen = false;
    struct Canvas {
        int fd[2] = {-1, -1};
        const uint8_t* map[2] = {nullptr, nullptr};
        uint64_t dev[2] = {0, 0}, ino[2] = {0, 0};
        size_t size = 0;
        uint16_t width = 0, height = 0, x0 = 0, y0 = 0, x1 = 0, y1 = 0;
        uint32_t stride = 0;
        uint8_t format = 0;
        int held = -1, last = -1, reasons = 0;
        bool first = false, paused = false, sigstopped = false, cancel = false;
        int64_t held_at = 0, frame_by = 0, paused_at = 0;
        void drop()
        {
            for (int i = 0; i < 2; i++) {
                if (map[i])
                    munmap(const_cast<uint8_t*>(map[i]), size);
                if (fd[i] >= 0)
                    ::close(fd[i]);
                map[i] = nullptr;
                fd[i] = -1;
            }
        }
        ~Canvas() { drop(); }
    } cv;
};

SvcManager::SvcManager(const SvcOptions& o)
    : o_(o), ops_(o.ops ? o.ops : &default_ops_), enabled_(o.enabled), apps_(o.apps)
{
    if (!svc_boot_hash(boot_hash_, o_.boot_id)) {
        int e = errno;
        fprintf(stderr, "funeos: svc: boot id unreadable: %s, play events before the clock are not saved\n",
                e ? strerror(e) : "empty");
    }
    events_.set_times(o_.play_wait_ms, o_.play_sent_ms);
    events_.load(o_.paths.dir + "/events.bin", boot_hash_);
    prune_events();
}

SvcManager::~SvcManager() { shutdown(1000); }

SvcManager::Slot& SvcManager::slot(const std::string& id) { return slots_[id]; }

SvcManager::Run* SvcManager::run_of(const std::string& id) const
{
    for (const auto& r : runs_)
        if (r->id == id)
            return r.get();
    return nullptr;
}

SvcManager::Run* SvcManager::run_gen(uint32_t gen) const
{
    for (const auto& r : runs_)
        if (r->gen == gen)
            return r.get();
    return nullptr;
}

bool SvcManager::quitting() const
{
    for (const auto& r : runs_)
        if (r->phase == SvcPhase::Quit || (r->phase == SvcPhase::Kill && !r->stuck))
            return true;
    return false;
}

SvcManager::Run* SvcManager::victim(int cls) const
{
    Run* best = nullptr;
    int rank = 0;
    for (const auto& p : runs_) {
        if (p->phase != SvcPhase::Hello && p->phase != SvcPhase::Ready)
            continue;
        auto it = slots_.find(p->id);
        uint32_t n = it == slots_.end() ? 0 : it->second.needs;
        int k = 0;
        if (!n)
            k = 1;
        else if (!(n & ~kSvcNeedWork) && cls != kClassWork)
            k = 2;
        else if (cls == kClassUser && !(n & kSvcNeedKeep))
            k = 3;
        else if (cls == kClassUser && (n & kSvcNeedKeep) == kNeedDownload)
            k = 4;
        if (k && (!best || k < rank)) {
            best = p.get();
            rank = k;
        }
    }
    return best;
}

const SvcManager::Run* SvcManager::blocker() const
{
    for (const auto& p : runs_) {
        auto it = slots_.find(p->id);
        if (it != slots_.end() && (it->second.needs & kNeedItem))
            return p.get();
    }
    return runs_.empty() ? nullptr : runs_.front().get();
}

long SvcManager::mem_avail(const std::string& id, Slot& s)
{
    long avail = mem::available_kb((ops_->proc + "/meminfo").c_str());
    if (avail >= 0)
        return avail;
    s.refused = true;
    rev_++;
    s.why = "memory";
    app_refused(id, s.why);
    fprintf(stderr, "funeos: svc: %s not started, MemAvailable not read from %s/meminfo\n", id.c_str(),
            ops_->proc.c_str());
    return avail;
}

bool SvcManager::admit(long avail, const std::string& id, const SvcManifest& m, const Run* gone, bool back) const
{
    const SvcFloors& f = *svc_floors(o_.board);
    long frames = (long)svc_frames_kb(f);
    auto held = [&](const Run& r) { return r.m.kind == sp::val::KIND::canvas && r.cv.map[0] ? frames : 0l; };
    if (gone && gone->sampled)
        avail += (long)gone->kb;
    if (gone)
        avail += held(*gone);
    if (back)
        for (const auto& p : runs_)
            if (p.get() != gone && (p->phase == SvcPhase::Quit || (p->phase == SvcPhase::Kill && !p->stuck)))
                avail += (p->sampled ? (long)p->kb : 0l) + held(*p);
    int64_t need = (int64_t)m.mem_kb + (m.kind == sp::val::KIND::canvas ? (int64_t)frames : 0);
    int64_t reserve = 0;
    bool lone = true;
    for (const auto& p : runs_) {
        const Run& r = *p;
        if (r.id == id || &r == gone || (r.phase != SvcPhase::Hello && r.phase != SvcPhase::Ready))
            continue;
        lone = false;
        reserve += r.sampled ? (r.m.mem_kb > r.kb ? (int64_t)(r.m.mem_kb - r.kb) : 0) : (int64_t)r.m.mem_kb;
        if (r.m.kind == sp::val::KIND::canvas && !r.cv.map[0])
            reserve += frames;
    }
    return (int64_t)avail - reserve - need >= (int64_t)(lone ? f.stop_kb : f.start_kb);
}

void SvcManager::evict(Run& r, int64_t now)
{
    Slot& s = slot(r.id);
    if (!(s.needs & ~kSvcNeedWork)) {
        stop(r, "idle", sp::val::QUIT_REASON::idle, false, now);
        return;
    }
    r.evicted = true;
    drop_user(r.id, s, "busy", now);
    stop(r, "slot", sp::val::QUIT_REASON::user, false, now);
}

void SvcManager::start_next(int64_t now)
{
    std::vector<std::pair<int, std::string>> want;
    for (const auto& e : slots_) {
        const Slot& s = e.second;
        if (!s.needs || s.stopped || s.refused || s.forgetting || s.clearing || now < s.retry_at || run_of(e.first) ||
            update_holds(e.first))
            continue;
        want.push_back({need_class(s.needs), e.first});
    }
    std::stable_sort(want.begin(), want.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    if (!slot_for_.empty()) {
        auto f = slots_.find(slot_for_);
        auto at = std::find_if(want.begin(), want.end(), [&](const auto& w) { return w.second == slot_for_; });
        if (at != want.end())
            std::rotate(want.begin(), at, at + 1);
        else if (f != slots_.end() && f->second.needs && !f->second.stopped && !f->second.refused &&
                 !f->second.forgetting && !f->second.clearing && !run_of(slot_for_) && !update_holds(slot_for_))
            return;
        else
            slot_for_.clear();
    }
    for (const auto& w : want) {
        Slot& s = slot(w.second);
        if (runs_.size() < kSvcRunsMax) {
            begin(w.second, s, now);
            if (!verify_id_.empty() || w.second == slot_for_)
                return;
            continue;
        }
        s.waiting = true;
        memory_asked(s);
        if (quitting())
            return;
        if (Run* v = victim(w.first)) {
            slot_for_ = w.second;
            evict(*v, now);
            return;
        }
        if (w.first == kClassUser)
            refuse_user(w.second, s, SvcAppEventKind::RefusedBusy, now);
    }
}

void SvcManager::refuse_user(const std::string& id, Slot& s, SvcAppEventKind k, int64_t now)
{
    SvcAppEvent e;
    e.id = id;
    e.kind = k;
    const Run* b = k == SvcAppEventKind::RefusedBusy ? blocker() : nullptr;
    if (b) {
        e.busy_id = b->id;
        e.busy_ends = (slot(b->id).needs & kSvcNeedKeep) == kNeedItem;
    }
    push_event(std::move(e));
    bool mem = k == SvcAppEventKind::RefusedMemory;
    drop_user(id, s, mem ? "memory" : "busy", now);
    log_event("funeos: svc: %s not started, %s\n", id.c_str(), mem ? "not enough memory" : "apps busy");
}

void SvcManager::drop_user(const std::string& id, Slot& s, const char* why, int64_t now)
{
    for (const PageAsk& a : s.page_out)
        page_answer(id, a, SvcPageErr::Refused);
    s.page_out.clear();
    for (const ActAsk& a : s.act_out)
        act_answer(id, a, SvcActErr::Refused);
    s.act_out.clear();
    fav_drop(id, s, SvcFavErr::Refused);
    login_wipe(s);
    s.login_out.clear();
    if (s.login.status == SvcLoginStatus::Starting || s.login.status == SvcLoginStatus::Pending) {
        uint32_t q = s.login.seq;
        s.login = SvcLogin();
        s.login.status = SvcLoginStatus::Failed;
        s.login.reason = why;
        s.login.seq = q;
    }
    if (s.logging_out && !s.logout_sent) {
        notes_.push_back(SvcNote{id, SvcLogout::Failed});
        logout_done(s, SvcLogoutEnd::Failed, why);
    }
    if (s.keys.on && s.keys.result == SvcKeysResult::Wait)
        keys_end(id, s, SvcKeysResult::Refused, now);
    s.waiting = false;
    need(id, ~(kSvcNeedKeep | kSvcNeedWork), false, now);
    rev_++;
}

void SvcManager::app_refused(const std::string& id, const std::string& why)
{
    SvcAppEvent e;
    e.id = id;
    e.kind = SvcAppEventKind::Refused;
    e.reason = why;
    push_event(std::move(e));
}

void SvcManager::push_event(SvcAppEvent&& e)
{
    if (app_events_.size() >= kSvcAppEventsMax)
        app_events_.erase(app_events_.begin());
    app_events_.push_back(std::move(e));
}

void SvcManager::app_event(const Run& r, SvcAppEventKind k)
{
    SvcAppEvent e;
    e.id = r.id;
    e.gen = r.gen;
    e.kind = k;
    push_event(std::move(e));
}

std::vector<SvcAppEvent> SvcManager::take_app_events()
{
    std::vector<SvcAppEvent> out;
    out.swap(app_events_);
    return out;
}

void SvcManager::mem_poll(int64_t now)
{
    if (runs_.empty()) {
        low_reads_ = hard_reads_ = 0;
        return;
    }
    if (now < mem_at_)
        return;
    mem_at_ = now + o_.sample_ms;
    long avail = mem::available_kb((ops_->proc + "/meminfo").c_str());
    if (avail < 0) {
        for (auto& p : runs_) {
            Run& r = *p;
            if (r.phase != SvcPhase::Hello && r.phase != SvcPhase::Ready)
                continue;
            Slot& s = slot(r.id);
            s.refused = true;
            rev_++;
            s.why = "memory";
            app_refused(r.id, s.why);
            fprintf(stderr, "funeos: svc: %s stopped, MemAvailable not read from %s/meminfo\n", r.id.c_str(),
                    ops_->proc.c_str());
            stop(r, "meminfo", sp::val::QUIT_REASON::fault, false, now);
        }
        return;
    }
    const SvcFloors& f = *svc_floors(o_.board);
    low_reads_ = avail < (long)f.stop_kb ? low_reads_ + 1 : 0;
    hard_reads_ = avail < (long)f.hard_kb ? hard_reads_ + 1 : 0;
    Run* fg = nullptr;
    Run* bg = nullptr;
    for (auto& p : runs_) {
        Run& r = *p;
        if (r.phase != SvcPhase::Hello && r.phase != SvcPhase::Ready)
            continue;
        Run*& pick = slot(r.id).needs & kSvcNeedKeep ? bg : fg;
        if (!pick || r.gen > pick->gen)
            pick = &r;
    }
    Run* v = low_reads_ >= 2 && fg ? fg : hard_reads_ >= 2 && !fg ? bg : nullptr;
    if (!v)
        return;
    low_reads_ = hard_reads_ = 0;
    v->lowmem = true;
    fprintf(stderr, "funeos: svc: %s stopped, %ld kB available\n", v->id.c_str(), avail);
    stop(*v, "lowmem", sp::val::QUIT_REASON::lowMemory, false, now);
}

bool SvcManager::download_hold(int64_t now)
{
    bool held = false;
    for (auto& p : runs_) {
        Run& r = *p;
        if (r.exited || !r.net_hold || r.id != o_.download_id || !(r.net_reasons >> sp::val::HOLD_REASON::dlmove & 1))
            continue;
        if (r.net_dl_at >= 0 && now - r.net_dl_at > o_.download_ms) {
            fprintf(stderr, "funeos: svc: %s download hold dropped, no set for %lld s\n", r.id.c_str(),
                    (long long)((now - r.net_dl_at) / 1000));
            r.net_reasons &= ~(uint32_t(1) << sp::val::HOLD_REASON::dlmove);
            continue;
        }
        held = true;
    }
    return held;
}

void SvcManager::net_drop(Run& r)
{
    r.net_reasons = 0;
    r.net_dl_at = -1;
    if (!r.net_hold)
        return;
    r.net_hold = false;
    if (--net_holds_ == 0 && o_.net_hold)
        o_.net_hold(false);
}

void SvcManager::canvas_open(const std::string& id, int64_t now)
{
    const char* no = !started_ || down_ ? "down" : !enabled_ ? "off" : !svc_id_ok(id) ? "id" : nullptr;
    if (!no && !svc_floors(o_.board))
        no = "board";
    if (no) {
        app_refused(id, no);
        return;
    }
    Slot& s = slot(id);
    no = s.stopped ? "stopped" : s.refused ? "broken" : s.clearing ? "clearing" : s.forgetting ? "forgetting" : nullptr;
    if (!no && update_holds(id))
        no = "update";
    if (no) {
        app_refused(id, no);
        return;
    }
    if (!run_of(id)) {
        const SvcManifest* m = manifest(id);
        bool full = runs_.size() >= kSvcRunsMax;
        const Run* v = victim(kClassUser);
        if (full && !v && !quitting()) {
            refuse_user(id, s, SvcAppEventKind::RefusedBusy, now);
            return;
        }
        if (m) {
            long avail = mem_avail(id, s);
            if (avail < 0)
                return;
            if (!admit(avail, id, *m, nullptr, true) && (!v || !admit(avail, id, *m, v, true))) {
                refuse_user(id, s, SvcAppEventKind::RefusedMemory, now);
                return;
            }
        }
    }
    s.canvas_opens++;
    need(id, kNeedCanvas, true, now);
    if (Run* r = run_of(id); r && r->phase == SvcPhase::Ready && r->m.kind == sp::val::KIND::canvas && !r->cv.map[0])
        canvas_buffers(*r, now);
}

void SvcManager::canvas_close(const std::string& id, int64_t now)
{
    if (!svc_id_ok(id))
        return;
    need(id, kNeedCanvas, false, now);
    slot(id).canvas_ui = false;
    if (Run* r = run_of(id); r && r->m.kind == sp::val::KIND::canvas)
        stop(*r, "closed", sp::val::QUIT_REASON::user, false, now);
}

constexpr unsigned long kAshmemSetName = _IOW(0x77, 1, char[256]);
constexpr unsigned long kAshmemSetSize = _IOW(0x77, 3, size_t);
constexpr unsigned long kAshmemGetSize = _IO(0x77, 4);
constexpr unsigned long kAshmemSetProtMask = _IOW(0x77, 5, unsigned long);

bool SvcManager::canvas_buffers(Run& r, int64_t now)
{
    const SvcFloors& f = *svc_floors(o_.board);
    Run::Canvas& c = r.cv;
    c.width = f.width;
    c.height = f.height;
    c.format = f.format;
    c.stride = (uint32_t)f.width * (f.format == sp::val::PIXEL::xrgb8888 ? 4 : 2);
    c.size = (size_t)c.stride * f.height;
    const int seals = F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_SEAL;
    for (int i = 0; i < 2; i++) {
        int fd;
        struct stat st = {};
        void* m = MAP_FAILED;
        std::string why;
        auto fail = [&](const char* step) {
            int e = errno;
            why = std::string("buffer ") + step + " errno " + std::to_string(e);
        };
        if (f.ashmem) {
            char name[256] = "funeos-canvas";
            fd = ::open("/dev/ashmem", O_RDWR | O_CLOEXEC);
            int got = 0;
            if (fd < 0)
                fail("open");
            else if (ioctl(fd, kAshmemSetName, name) != 0)
                fail("set name");
            else if (ioctl(fd, kAshmemSetSize, c.size) != 0)
                fail("set size");
            else if (ioctl(fd, kAshmemSetProtMask, (unsigned long)(PROT_READ | PROT_WRITE)) != 0)
                fail("set prot");
            else if ((m = mmap(nullptr, c.size, PROT_READ, MAP_SHARED, fd, 0)) == MAP_FAILED)
                fail("map");
            else if ((size_t)(got = ioctl(fd, kAshmemGetSize)) != c.size) {
                why = "buffer size " + std::to_string(got) + " of " + std::to_string(c.size);
                munmap(m, c.size);
                m = MAP_FAILED;
            }
            if (m != MAP_FAILED) {
                const size_t page = (size_t)sysconf(_SC_PAGESIZE);
                const volatile uint8_t* p = (const volatile uint8_t*)m;
                for (size_t o = 0; o < c.size; o += page)
                    (void)p[o];
            }
        } else {
            fd = (int)syscall(SYS_memfd_create, "funeos-canvas", MFD_CLOEXEC | MFD_ALLOW_SEALING);
            int got = 0;
            int64_t sz = 0;
            if (fd < 0)
                fail("memfd");
            else if (ftruncate(fd, (off_t)c.size) != 0)
                fail("truncate");
            else if (fallocate(fd, 0, 0, (off_t)c.size) != 0)
                fail("fallocate");
            else if (fcntl(fd, F_ADD_SEALS, seals) != 0)
                fail("seal");
            else if ((got = fcntl(fd, F_GET_SEALS)) != seals)
                why = "buffer seals " + std::to_string(got) + " of " + std::to_string(seals);
            else if ((sz = ops_->fd_size(fd)) != (int64_t)c.size)
                why = "buffer fd size " + std::to_string(sz) + " of " + std::to_string(c.size);
            else if (fstat(fd, &st) != 0)
                fail("stat");
            else if ((m = mmap(nullptr, c.size, PROT_READ, MAP_SHARED, fd, 0)) == MAP_FAILED)
                fail("map");
        }
        if (m == MAP_FAILED) {
            if (fd >= 0)
                ::close(fd);
            c.drop();
            canvas_fault(r, why.c_str(), now);
            return false;
        }
        c.fd[i] = fd;
        c.map[i] = (const uint8_t*)m;
        c.dev[i] = (uint64_t)st.st_dev;
        c.ino[i] = (uint64_t)st.st_ino;
    }
    for (int i = 0; i < 2; i++) {
        int pass = fcntl(c.fd[i], F_DUPFD_CLOEXEC, 0);
        if (pass < 0) {
            std::string why = "buffer dup errno " + std::to_string(errno);
            c.drop();
            canvas_fault(r, why.c_str(), now);
            return false;
        }
        LinkWriter w;
        w.u8(sp::tag::BUFFER::index, (uint8_t)i)
            .u16(sp::tag::BUFFER::width, c.width)
            .u16(sp::tag::BUFFER::height, c.height)
            .u32(sp::tag::BUFFER::stride, c.stride)
            .u8(sp::tag::BUFFER::format, c.format);
        send(r, sp::msg::BUFFER, 0, 0, w, pass);
        if (r.phase != SvcPhase::Ready)
            return false;
    }
    c.frame_by = r.hello_by > now ? r.hello_by : now + sp::helloTimeoutMs;
    if (slot(r.id).canvas_ui)
        canvas_reason(r, kCanvasUi, true, now);
    return true;
}

void SvcManager::canvas_fault(Run& r, const char* what, int64_t now)
{
    if (r.phase == SvcPhase::Kill)
        return;
    log_line(r, std::string("svc: canvas ") + what + " fault");
    fprintf(stderr, "funeos: svc: %s canvas %s fault\n", r.id.c_str(), what);
    kill_run(r, "fault", true, now);
}

void SvcManager::canvas_frame_in(Run& r, const LinkBody& b, bool dropped, int64_t now)
{
    Run::Canvas& c = r.cv;
    uint64_t i = b.u("index", 9), x0 = b.u("x0"), y0 = b.u("y0"), x1 = b.u("x1"), y1 = b.u("y1");
    const char* bad = nullptr;
    if (i > 1 || !c.map[i])
        bad = "index";
    else if (x0 >= x1 || y0 >= y1 || x1 > c.width || y1 > c.height)
        bad = "rect";
    else if (c.held >= 0)
        bad = "flight";
    else if ((int)i == c.last)
        bad = "held";
    if (bad) {
        canvas_fault(r, bad, now);
        return;
    }
    if (dropped) {
        c.last = (int)i;
        LinkWriter w;
        w.u8(sp::tag::DONE::index, (uint8_t)i);
        send(r, sp::msg::DONE, 0, 0, w);
        return;
    }
    if (r.phase == SvcPhase::Ready && c.paused && !c.sigstopped && now - c.paused_at >= kSvcCanvasStopMs) {
        ops_->stop(r.pid);
        c.sigstopped = true;
        log_event("funeos: svc: %s stopped, frames while paused\n", r.id.c_str());
    }
    c.held = (int)i;
    c.last = (int)i;
    c.x0 = (uint16_t)x0;
    c.y0 = (uint16_t)y0;
    c.x1 = (uint16_t)x1;
    c.y1 = (uint16_t)y1;
    c.held_at = now;
    if (!c.first) {
        c.first = true;
        app_event(r, SvcAppEventKind::FirstFrame);
    }
}

void SvcManager::canvas_reason(Run& r, int bit, bool on, int64_t now)
{
    Run::Canvas& c = r.cv;
    if (r.phase != SvcPhase::Ready || !c.map[0])
        return;
    int was = c.reasons;
    c.reasons = on ? c.reasons | bit : c.reasons & ~bit;
    if (!was && c.reasons) {
        c.paused = true;
        c.paused_at = now;
        send(r, sp::msg::PAUSE, 0, 0, LinkWriter());
    } else if (was && !c.reasons) {
        if (c.sigstopped) {
            ops_->cont(r.pid);
            c.sigstopped = false;
            r.ping_out = false;
            r.ping_at = now + sp::pingMs;
        }
        if (c.cancel) {
            c.cancel = false;
            send(r, sp::msg::CANCEL, 0, 0, LinkWriter());
        }
        if (!c.first)
            c.frame_by += now - c.paused_at;
        c.paused = false;
        send(r, sp::msg::RESUME, 0, 0, LinkWriter());
    }
}

bool SvcManager::canvas_frame(const std::string& id, SvcCanvasFrame& out) const
{
    const Run* r = run_of(id);
    if (!r || r->phase != SvcPhase::Ready || r->cv.held < 0)
        return false;
    const Run::Canvas& c = r->cv;
    out.pixels = c.map[c.held];
    out.stride = c.stride;
    out.gen = r->gen;
    out.width = c.width;
    out.height = c.height;
    out.x0 = c.x0;
    out.y0 = c.y0;
    out.x1 = c.x1;
    out.y1 = c.y1;
    out.index = (uint8_t)c.held;
    out.format = c.format;
    return true;
}

void SvcManager::canvas_done(const std::string& id, uint8_t index, int64_t now)
{
    Run* r = run_of(id);
    if (!r || r->phase != SvcPhase::Ready || r->cv.held != (int)index)
        return;
    r->cv.held = -1;
    LinkWriter w;
    w.u8(sp::tag::DONE::index, index);
    send(*r, sp::msg::DONE, 0, 0, w);
    canvas_reason(*r, kCanvasHold, false, now);
}

void SvcManager::canvas_input(const std::string& id, const SvcCanvasInput& in, int64_t)
{
    Run* r = run_of(id);
    if (!r || r->phase != SvcPhase::Ready || !r->cv.map[0] || r->cv.sigstopped)
        return;
    LinkWriter w;
    w.u8(sp::tag::INPUT::kind, in.kind)
        .u16(sp::tag::INPUT::x, in.x)
        .u16(sp::tag::INPUT::y, in.y)
        .u8(sp::tag::INPUT::pointer, in.pointer)
        .u32(sp::tag::INPUT::ms, in.ms)
        .u8(sp::tag::INPUT::key, in.key)
        .i32(sp::tag::INPUT::steps, in.steps);
    send(*r, sp::msg::INPUT, 0, 0, w);
}

void SvcManager::canvas_cancel(const std::string& id, int64_t)
{
    Run* r = run_of(id);
    if (!r || r->phase != SvcPhase::Ready || !r->cv.map[0])
        return;
    if (r->cv.sigstopped)
        r->cv.cancel = true;
    else
        send(*r, sp::msg::CANCEL, 0, 0, LinkWriter());
}

void SvcManager::canvas_pause(const std::string& id, bool on, int64_t now)
{
    if (!svc_id_ok(id))
        return;
    slot(id).canvas_ui = on;
    if (Run* r = run_of(id))
        canvas_reason(*r, kCanvasUi, on, now);
}

bool SvcManager::start(int64_t now)
{
    if (started_ || down_)
        return started_;
    now_ = now;
    if (!own_dir(o_.paths.dir, 0700)) {
        fprintf(stderr, "funeos: svc: %s not usable\n", o_.paths.dir.c_str());
        down_ = true;
        drop_early(true);
        return false;
    }
    uids_.load(o_.paths.dir + "/uids.bin", o_.uid_base, o_.uid_count, o_.uid_base2, o_.uid_count2);
    if (DIR* d = opendir(o_.paths.dir.c_str())) {
        std::vector<std::string> orphans, aside, kept, faults;
        while (dirent* e = readdir(d)) {
            std::string n = e->d_name;
            if (n.size() > 6 && n.compare(n.size() - 6, 6, ".prefs") == 0 && svc_id_ok(n.substr(0, n.size() - 6)))
                kept.push_back(n.substr(0, n.size() - 6));
            if (n.size() > 6 && n.compare(n.size() - 6, 6, ".fault") == 0 && svc_id_ok(n.substr(0, n.size() - 6)))
                faults.push_back(n.substr(0, n.size() - 6));
            if (n.size() > 6 && n.compare(n.size() - 6, 6, ".store") == 0 && svc_id_ok(n.substr(0, n.size() - 6)) &&
                uids_.get(n.substr(0, n.size() - 6)) < 0)
                orphans.push_back(n.substr(0, n.size() - 6));
            if (n.size() > 10 && n.compare(n.size() - 10, 10, ".store.clr") == 0 &&
                svc_id_ok(n.substr(0, n.size() - 10)))
                aside.push_back(n);
        }
        for (const std::string& n : aside)
            if (!svc_remove_tree(dirfd(d), n.c_str()))
                fprintf(stderr, "funeos: svc: %s not removed\n", n.c_str());
        if (!aside.empty())
            fsync(dirfd(d));
        closedir(d);
        for (const std::string& id : orphans) {
            int u = uids_.take(id);
            fprintf(stderr, "funeos: svc: %s.store has no uid in the map, %s %d\n", id.c_str(),
                    u < 0 ? "none free, not" : "reserved", u);
        }
        for (const std::string& id : kept) {
            Slot& s = slot(id);
            if (s.prefs_file)
                continue;
            s.prefs_file = true;
            std::string why;
            SvcFileRead r = read_prefs(o_.paths.dir + "/" + id + ".prefs", s.prefs, why);
            s.prefs_bad = s.keep_plays = r == SvcFileRead::Unreadable || r == SvcFileRead::Bad;
            if (!s.prefs_bad)
                continue;
            s.refused = true;
            s.why = "prefs";
            fprintf(stderr, "funeos: svc: %s.prefs not read, %s\n", id.c_str(), why.c_str());
        }
        for (const std::string& id : faults) {
            Slot& s = slot(id);
            std::string why;
            SvcFileRead r = read_fault(o_.paths.dir + "/" + id + ".fault", s.fault_keys, why);
            if (r == SvcFileRead::Ok || r == SvcFileRead::Absent)
                continue;
            s.fault_bad = s.refused = true;
            if (!s.prefs_bad)
                s.why = "fault";
            fprintf(stderr, "funeos: svc: %s.fault not read, %s\n", id.c_str(), why.c_str());
        }
    }
    for (const auto& e : uids_.all())
        SvcStore::clean(o_.paths.dir + "/" + e.second + ".store");
    wake_ = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    io_fd_ = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (wake_ < 0 || io_fd_ < 0) {
        down_ = true;
        drop_early(true);
        return false;
    }
    epoll_set(ep_, EPOLL_CTL_ADD, io_fd_);
    if (o_.verifier) {
        post_list();
        Job j;
        j.kind = Job::Clean;
        post(std::move(j));
    }
    writer_ = std::thread([this] { writer_loop(); });
    io_ = std::thread([this] { io_loop(); });
    hash_ = std::thread([this] { hash_loop(); });
    stage_thread_ = std::thread([this] { stage_loop(); });
    started_ = true;
    for (const auto& [b, n] : {std::pair<int, int>{o_.uid_base, o_.uid_count}, {o_.uid_base2, o_.uid_count2}})
        for (int u = b; u < b + n; u++)
            sweep(u);
    return true;
}

void SvcManager::shutdown(int bound_ms)
{
    if (!started_ || down_) {
        drop_early(false);
        return;
    }
    int64_t t0 = now_;
    auto wait_reap = [&](int ms) {
        for (int waited = 0; waited < ms; waited += 20) {
            bool all = true;
            for (auto& r : runs_) {
                int st;
                if (!r->exited && ops_->reap(r->pid, &st)) {
                    r->exited = true;
                    r->status = st;
                }
                all = all && r->exited;
            }
            if (all)
                break;
            usleep(20000);
        }
    };
    for (auto& r : runs_)
        if (!r->exited && (r->phase == SvcPhase::Hello || r->phase == SvcPhase::Ready))
            stop(*r, "shutdown", sp::val::QUIT_REASON::shutdown, false, t0);
    wait_reap((int)sp::quitMs);
    bool killed = false;
    for (auto& r : runs_)
        if (!r->exited) {
            kill_run(*r, r->why.c_str(), r->counted, t0);
            killed = true;
        }
    if (killed)
        wait_reap(bound_ms);
    for (size_t i = 0; i < runs_.size();)
        if (runs_[i]->exited)
            finish(*runs_[i], t0);
        else
            i++;
    while (!hubs_.empty()) {
        std::string id = hubs_.begin()->first;
        drop_hub(id);
    }
    {
        std::lock_guard<std::mutex> l(jmu_);
        quit_ = true;
    }
    jcv_.notify_all();
    hcv_.notify_all();
    scv_.notify_all();
    wake_writer();
    if (io_.joinable())
        io_.join();
    if (hash_.joinable())
        hash_.join();
    if (stage_thread_.joinable())
        stage_thread_.join();
    stager_.close();
    if (writer_.joinable())
        writer_.join();
    for (Done& d : done_) {
        for (int f : {d.fd, d.reply.fd, d.payload})
            if (f >= 0)
                ::close(f);
        svc_wipe(d.reply.body);
        for (auto& f : d.kv)
            svc_wipe(f.second);
    }
    done_.clear();
    {
        std::lock_guard<std::mutex> l(wmu_);
        live_.clear();
    }
    retired_.clear();
    epoll_set(ep_, EPOLL_CTL_DEL, io_fd_);
    ::close(wake_);
    ::close(io_fd_);
    wake_ = io_fd_ = -1;
    down_ = true;
}

bool SvcManager::owns(int fd) const
{
    if (fd < 0)
        return false;
    if (fd == io_fd_)
        return true;
    for (const auto& r : runs_)
        if (fd == r->log || (r->pipes && (fd == r->pipes->ctl->fd() || fd == r->pipes->data->fd())))
            return true;
    return false;
}

bool SvcManager::card_ok() const { return card_mounted_ && card_masked_ && !holding_ && !card_dir_.empty(); }

void SvcManager::card_io()
{
    bool ok = card_ok();
    if (ok != io_card_.load())
        rev_++;
    io_card_ = ok;
}

void SvcManager::memory_asked(Slot& s)
{
    if (s.why == "memory")
        s.why.clear();
}

void SvcManager::need(const std::string& id, uint32_t why, bool on, int64_t now)
{
    if (!svc_id_ok(id))
        return;
    Slot& s = slot(id);
    if (on && (!enabled_ || s.clearing))
        return;
    uint32_t old = s.needs;
    s.needs = on ? s.needs | why : s.needs & ~why;
    if (s.waiting && (s.needs & ~old & kNeedItem)) {
        memory_asked(s);
        s.retry_at = now;
    }
    if (old && !s.needs) {
        s.need_end = now;
    } else if (!old && s.needs) {
        s.need_end = -1;
    }
}

void SvcManager::set_enabled(bool on, int64_t now)
{
    if (on == enabled_)
        return;
    enabled_ = on;
    for (auto& e : hubs_)
        e.second->set_off(!on);
    if (on)
        return;
    for (auto& e : slots_) {
        Slot& s = e.second;
        s.needs = 0;
        s.need_end = -1;
        for (const PageAsk& a : s.page_out)
            page_answer(e.first, a, SvcPageErr::Refused);
        s.page_out.clear();
        for (const ActAsk& a : s.act_out)
            act_answer(e.first, a, SvcActErr::Refused);
        s.act_out.clear();
        fav_drop(e.first, s, SvcFavErr::Refused);
        login_wipe(s);
        bool keyed = logout_gated(e.first) && s.logout_key != card_key_;
        if (keyed)
            logout_drop(e.first, s, true);
        s.login_out.erase(std::remove_if(s.login_out.begin(), s.login_out.end(),
                                         [](uint8_t t) { return t != kLoginOut; }),
                          s.login_out.end());
        if (s.login.status == SvcLoginStatus::Starting || s.login.status == SvcLoginStatus::Pending) {
            uint32_t q = s.login.seq;
            s.login = SvcLogin();
            s.login.status = SvcLoginStatus::Cancelled;
            s.login.seq = q;
        }
        if (s.keys.on && s.keys.result == SvcKeysResult::Wait)
            keys_end(e.first, s, SvcKeysResult::Off, now);
    }
    rev_++;
    for (auto& r : runs_)
        stop(*r, "off", sp::val::QUIT_REASON::user, false, now);
    log_event("funeos: svc: streaming off\n");
}

void SvcManager::set_apps(bool on)
{
    if (on == apps_)
        return;
    apps_ = on;
    if (on) {
        if (apps_edge_)
            scan_apps(0);
        return;
    }
    if (stage_.open && stage_.fault == SvcStageErr::Ok)
        stage_.fault = SvcStageErr::Busy;
    bool staged = !asks_.empty();
    for (const SvcAsk& a : asks_)
        stage_result(a.id, a.version, SvcStageEnd::Refused, kSvcAppsOff, a.stage);
    asks_.clear();
    stage_.asked = false;
    for (auto it = pends_.begin(); it != pends_.end();) {
        if (it->first == installing_) {
            ++it;
            continue;
        }
        SvcInstallResult res;
        res.id = it->first;
        res.word = kSvcAppsOff;
        if (it->second.staged) {
            staged = true;
            stage_result(it->first, it->second.claim.version, SvcStageEnd::Refused, kSvcAppsOff, it->second.stage);
        } else {
            res.file = it->second.file;
        }
        installs_out_.push_back(std::move(res));
        std::string id = (it++)->first;
        pend_erase(id);
    }
    if (staged)
        stage_unlink();
    rev_++;
}

bool SvcManager::clear(const std::string& id)
{
    if (!started_ || down_ || !enabled_ || !svc_id_ok(id))
        return false;
    Slot& s = slot(id);
    if (s.clearing)
        return true;
    s.clearing = true;
    s.wiped = false;
    s.forgotten = false;
    rev_++;
    apps_wiped(id);
    s.clear_uid = uids_.get(id);
    s.needs = 0;
    s.need_end = -1;
    for (const PageAsk& a : s.page_out)
        page_answer(id, a, SvcPageErr::Refused);
    s.page_out.clear();
    for (const ActAsk& a : s.act_out)
        act_answer(id, a, SvcActErr::Refused);
    s.act_out.clear();
    fav_drop(id, s, SvcFavErr::Refused);
    login_wipe(s);
    s.login = SvcLogin();
    s.login_out.clear();
    s.login_cancels = 0;
    dl_forget(s);
    s.fault_keys.clear();
    if (s.keys.on && s.keys.result == SvcKeysResult::Wait)
        keys_end(id, s, SvcKeysResult::Refused, now_);
    s.keys_held.clear();
    s.keys_known = false;
    s.txt.last = 0;
    s.txt.held.clear();
    if (verify_id_ == id)
        verify_gen_++;
    events_.drop(id);
    flush_events();
    art_drop(s);
    s.want_lyrics.clear();
    s.lyric_miss.clear();
    if (Run* r = run_of(id)) {
        r->art = Run::ArtOut();
        stop(*r, "clear", sp::val::QUIT_REASON::user, false, now_);
    }
    clear_step(now_);
    return true;
}

void SvcManager::clear_step(int64_t now)
{
    std::vector<std::string> done;
    for (auto& e : slots_) {
        Slot& s = e.second;
        if (!s.clearing)
            continue;
        if (!s.wiped) {
            if (!run_of(e.first) && forget(e.first))
                s.wiped = true;
            continue;
        }
        if (s.forgetting)
            continue;
        if (s.clear_uid >= 0 && live_uids_.count(s.clear_uid)) {
            if (now >= held_check_at_) {
                held_check_at_ = now + kHeldRetryMs;
                if (!sweeps_out_)
                    sweep(s.clear_uid);
            }
            continue;
        }
        done.push_back(e.first);
    }
    for (const std::string& id : done)
        end_clear(id, slot(id));
}

void SvcManager::end_clear(const std::string& id, Slot& s)
{
    s.clearing = s.wiped = false;
    s.clear_uid = -1;
    dl_forget(s);
    s.signed_in = 0;
    s.account.clear();
    s.prefs.clear();
    s.prefs_new = s.prefs_due = false;
    s.prefs_bad = s.prefs_bad && s.prefs_file;
    if (s.forgotten && uids_.get(id) >= 0)
        uids_.drop(id);
    reset(id);
    for (const SvcListed& l : builtin_) {
        if (l.id != id)
            continue;
        if (l.why.empty()) {
            streams(id);
        } else {
            s.refused = s.list_refused = true;
            s.why = l.why;
        }
    }
    log_info("funeos: svc: %s cleared%s\n", id.c_str(), s.forgotten ? "" : ", files left");
}

void SvcManager::set_prefs(const std::string& id, const std::vector<std::pair<std::string, std::string>>& prefs)
{
    if (!svc_id_ok(id))
        return;
    if (!started_ || down_)
        return;
    Slot& s = slot(id);
    if (s.clearing || s.prefs_bad || s.prefs == prefs)
        return;
    s.prefs = prefs;
    s.prefs_new = true;
    s.prefs_file = true;
    s.prefs_due = !prefs_ok(prefs);
    if (!s.prefs_due)
        post_prefs(id, prefs, false);
    auto h = hubs_.find(id);
    Run* r = run_of(id);
    if (h != hubs_.end() && r && r->phase == SvcPhase::Ready)
        h->second->exempt_all(clock_ms(CLOCK_MONOTONIC));
    if (r)
        push_env(*r, false);
}

void SvcManager::post_prefs(const std::string& id, const std::vector<std::pair<std::string, std::string>>& prefs,
                            bool reset)
{
    Job j;
    j.kind = Job::Prefs;
    j.text = o_.paths.dir + "/" + id + ".prefs";
    if (reset)
        j.id = id;
    for (const auto& p : prefs) {
        std::string line = p.first + "=" + p.second + "\n";
        j.blob.insert(j.blob.end(), line.begin(), line.end());
    }
    post(std::move(j));
}

void SvcManager::post_fault(const std::string& id, const Slot& s)
{
    Job j;
    j.kind = Job::Fault;
    j.text = o_.paths.dir + "/" + id + ".fault";
    char line[kFaultLine + 1];
    for (uint64_t k : s.fault_keys) {
        snprintf(line, sizeof line, "%016llx\n", (unsigned long long)k);
        j.blob.insert(j.blob.end(), line, line + kFaultLine);
    }
    post(std::move(j));
}

bool SvcManager::reset_prefs(const std::string& id)
{
    auto it = slots_.find(id);
    if (!started_ || down_ || it == slots_.end() || !it->second.prefs_bad || it->second.clearing ||
        it->second.forgetting)
        return false;
    post_prefs(id, {}, true);
    return true;
}

std::vector<std::pair<std::string, std::string>> SvcManager::prefs(const std::string& id) const
{
    auto it = slots_.find(id);
    return it == slots_.end() ? std::vector<std::pair<std::string, std::string>>() : it->second.prefs;
}

std::vector<std::string> SvcManager::prefs_ids() const
{
    std::vector<std::string> out;
    for (const auto& e : slots_)
        if (e.second.prefs_file)
            out.push_back(e.first);
    return out;
}

void SvcManager::reset(const std::string& id)
{
    Slot& s = slot(id);
    s.stopped = s.list_refused = false;
    hub_failed(id, false);
    s.refused = s.prefs_bad || s.fault_bad;
    rev_++;
    s.retry_at = 0;
    s.why = s.prefs_bad ? "prefs" : s.fault_bad ? "fault" : "";
    if (verify_id_ == id)
        verify_gen_++;
}

bool svc_restartable(const SvcRestartFacts& f)
{
    return f.stopped && !f.refused && !f.list_refused && !f.clearing && !f.forgetting && !f.held && !f.running &&
           !f.removing;
}

SvcRestartFacts SvcManager::restart_facts(const std::string& id) const
{
    SvcRestartFacts f;
    auto it = slots_.find(id);
    if (it == slots_.end())
        return f;
    const Slot& s = it->second;
    f.stopped = s.stopped;
    f.refused = s.refused;
    f.list_refused = s.list_refused;
    f.clearing = s.clearing;
    f.forgetting = s.forgetting;
    f.held = update_holds(id);
    f.running = run_of(id) != nullptr;
    f.removing = removing_.count(id) > 0;
    return f;
}

bool SvcManager::restart(const std::string& id)
{
    if (!svc_restartable(restart_facts(id)))
        return false;
    reset(id);
    return true;
}

bool SvcManager::forget(const std::string& id)
{
    if (!started_ || down_ || !svc_id_ok(id) || run_of(id))
        return false;
    Slot& s = slot(id);
    if (s.forgetting)
        return true;
    s.forgetting = true;
    s.forgotten = false;
    if (verify_id_ == id)
        verify_gen_++;
    if (std::shared_ptr<RemoteHub> hub = drop_hub(id))
        hub->set_failed(true);
    Job j;
    j.kind = Job::Forget;
    j.uid = uids_.get(id);
    j.id = id;
    j.store_dir = o_.paths.dir;
    j.card_dir = card_ok() ? card_dir_ : "";
    j.key = card_key_;
    j.holds = holds_.load();
    post(std::move(j));
    return true;
}

void SvcManager::forget_end(const std::string& id, bool ok, int64_t now)
{
    Slot& s = slot(id);
    s.forgetting = false;
    s.forgotten = ok;
    if (ok && !s.forget_live)
        uids_.drop(id);
    rev_++;
    log_info("funeos: svc: %s forgotten%s\n", id.c_str(), ok ? "" : ", files left");
    clear_step(now);
}

bool SvcManager::forgotten(const std::string& id) const
{
    auto it = slots_.find(id);
    return it != slots_.end() && it->second.forgotten;
}

SvcInfo SvcManager::info(const std::string& id) const
{
    SvcInfo i;
    i.app = installed_ids_.count(id) != 0;
    auto ord = orders_.find(id);
    i.order = ord != orders_.end() ? ord->second : 0;
    auto pd = pends_.find(id);
    i.update_pending = pd != pends_.end() && pd->second.due && installing_ != id;
    i.installing = installing_ == id || (pd != pends_.end() && pd->second.posted) || listing_.count(id);
    i.removing_app = removing_.count(id) != 0;
    if (installing_ == id) {
        i.progress_done = progress_done_.load();
        i.progress_total = progress_total_.load();
    } else if (listing_.count(id)) {
        i.progress_done = i.progress_total = 1;
    }
    auto it = slots_.find(id);
    if (it != slots_.end()) {
        i.stopped = it->second.stopped;
        i.refused = it->second.refused;
        i.seen = it->second.seen_on;
        if (it->second.seen_on)
            i.name = it->second.seen.name;
        i.signed_in = it->second.signed_in;
        i.account = it->second.account;
        i.starts = it->second.starts;
        i.why = it->second.why;
        i.clearing = it->second.clearing;
        i.locked = it->second.dl_locked;
        i.removing = it->second.dl_removing;
        i.downloads = it->second.dl_downloads;
        i.queued = it->second.dl_queued;
        i.logging_out = it->second.logging_out;
        i.counted = it->second.dl_known && card_ok();
        i.forgetting = it->second.forgetting;
        i.logout_gen = it->second.logout_gen;
        i.logout_end = it->second.logout_end;
        i.logout_why = it->second.logout_why;
    }
    i.up = started_ && !down_;
    i.on = enabled_;
    i.other_run = !run_of(id) && runs_.size() >= kSvcRunsMax && !victim(kClassUser);
    for (const auto& e : slots_)
        i.other_login |= e.first != id && (e.second.login.status == SvcLoginStatus::Starting ||
                                           e.second.login.status == SvcLoginStatus::Pending);
    for (const SvcListed& l : builtin_)
        if (l.id == id) {
            i.builtin = true;
            if (i.name.empty())
                i.name = l.manifest.name;
        }
    i.uid = uids_.get(id);
    i.card = card_ok();
    i.unfinished = card_unfinished_;
    if (const Run* r = run_of(id)) {
        i.phase = r->phase;
        i.pid = r->pid;
        i.net_hold = r->net_hold;
        i.touched = r->touched;
        i.notice_title = r->notice_title;
        i.notice_text = r->notice_text;
        if (!r->why.empty())
            i.why = r->why;
    }
    return i;
}

void SvcManager::set_link(bool up, uint32_t gen)
{
    bool edge = up && !link_up_;
    if (up != link_up_)
        rev_++;
    link_up_ = up;
    link_gen_ = gen;
    if (edge)
        for (const std::string& id : events_.ids())
            events_.release(id, SvcPlayHold::Offline);
    if (edge)
        for (auto& e : slots_) {
            dl_stat(e.first, e.second);
            e.second.art_parked.clear();
        }
    push_envs();
    if (!edge)
        return;
    for (auto& p : runs_) {
        Run& r = *p;
        if (r.phase != SvcPhase::Ready)
            continue;
        Slot& s = slot(r.id);
        if (s.get == FavGet::Soft && s.fav_get.resends == 0) {
            s.fav_get.resends++;
            s.get = FavGet::Wait;
            push_wants(r);
        }
        push_plays(r);
        art_ask(r, now_);
    }
}

int64_t SvcManager::boot_now() const { return o_.boot_ms ? o_.boot_ms() : clock_ms(CLOCK_BOOTTIME); }

void SvcManager::set_clock(int64_t unix_ms, uint8_t source, int64_t anchor_s)
{
    clock_ms_ = unix_ms;
    clock_src_ = source;
    anchor_s_ = anchor_s;
    clock_set_ = true;
    clock_boot_ = boot_now();
    if (source != sp::val::CLOCK_SOURCE::floor) {
        if (events_.stamp(boot_hash_, clock_ms_ - clock_boot_))
            for (auto& e : slots_)
                e.second.clock_told = false;
        prune_events();
        flush_events();
    }
    push_envs();
    for (auto& r : runs_)
        push_plays(*r);
}

void SvcManager::set_bulk(bool paused)
{
    bulk_ = paused;
    bulk_set_ = true;
    push_envs();
}

bool SvcManager::starved(bool bulk) const
{
    for (const auto& e : hubs_)
        if (e.second->starved(bulk))
            return true;
    return false;
}

void SvcManager::set_debug(bool on)
{
    debug_ = on;
    push_envs();
}

void SvcManager::card_ready(bool mounted, bool unfinished)
{
    if (unfinished != card_unfinished_) {
        card_unfinished_ = unfinished;
        rev_++;
    }
    if (mounted == card_mounted_)
        return;
    card_mounted_ = mounted;
    card_io();
    if (!mounted)
        stage_lost();
    push_envs();
}

void SvcManager::stage_lost()
{
    if (!stage_.open && !stage_.ending && !stage_jobs_)
        return;
    if (stage_.open && stage_.fault == SvcStageErr::Ok)
        stage_.fault = SvcStageErr::NoCard;
    if (stage_.checking)
        stage_lost_ = true;
    if (stage_.ending || stage_.opening) {
        stage_.ending = stage_.opening = false;
        stage_.err = SvcStageErr::NoCard;
        stage_.word = svc_stage_error_name(SvcStageErr::NoCard);
    }
    Job j;
    j.kind = Job::StageDrop;
    if (post(std::move(j)))
        stage_jobs_++;
}

void SvcManager::card_hold()
{
    holding_ = true;
    io_card_ = false;
    holds_++;
    stage_lost();
    for (auto& e : slots_) {
        logout_drop(e.first, e.second, false);
        e.second.dl_known = false;
        e.second.dl_stale = true;
    }
    rev_++;
    close_posted_++;
    Job j;
    j.kind = Job::CardClose;
    post(std::move(j));
    hclose_posted_++;
    Job h;
    h.kind = Job::HashClose;
    post(std::move(h));
    for (auto& r : runs_)
        stop(*r, "hold", sp::val::QUIT_REASON::hold, false, now_);
    push_envs();
}

bool SvcManager::card_held()
{
    if (!started_ || !holding_ || down_)
        return true;
    if (!runs_.empty() || sweeps_out_ > 0 || !live_uids_.empty() || stage_jobs_)
        return false;
    return retired_.empty() && close_done_ >= close_posted_ && hclose_done_ >= hclose_posted_;
}

pid_t SvcManager::card_holder()
{
    if (!runs_.empty())
        return runs_.front()->pid;
    return live_uids_.empty() ? 0 : live_uids_.begin()->second;
}

void SvcManager::card_resume()
{
    holding_ = false;
    card_io();
    for (auto& e : slots_)
        if (e.second.needs)
            e.second.retry_at = std::min(e.second.retry_at, now_);
    push_envs();
}

void SvcManager::card_dir(const std::string& path)
{
    card_dir_ = path;
    card_io();
}

void SvcManager::card_writable(bool on) { card_writable_ = on; }

void SvcManager::card_masked(bool on)
{
    if (on != card_masked_ && !on)
        fprintf(stderr, "funeos: svc: card mount not masked, broker held\n");
    card_masked_ = on;
    card_io();
    push_envs();
}

void SvcManager::card_key(uint64_t key)
{
    if (key != card_key_) {
        for (auto& e : slots_) {
            e.second.dl_pending = e.second.dl_rdonly = e.second.dl_known = false;
            e.second.dl_stale = true;
        }
        card_shown_ = false;
        rev_++;
    }
    card_key_ = key;
    card_known_ = true;
    {
        std::lock_guard<std::mutex> l(key_mu_);
        io_key_ = key;
    }
    push_envs();
}

void SvcManager::sweep(int uid)
{
    if (uid < 0)
        return;
    sweeps_out_++;
    sweep_uids_.insert(uid);
    Job j;
    j.kind = Job::Sweep;
    j.uid = uid;
    post(std::move(j));
}

void SvcManager::io_sweep(int uid, Done& d)
{
    d.uid = uid;
    ops_->kill_uid((uid_t)uid);
    for (const SvcIpcObj& o : ops_->ipc((uid_t)uid))
        ops_->ipc_remove(o);
    sweep_dir(*ops_, o_.paths.tmp, (uid_t)uid);
    sweep_dir(*ops_, o_.paths.shm, (uid_t)uid);
    std::vector<pid_t> left = ops_->pids((uid_t)uid);
    d.live = (int)left.size();
    d.first = left.empty() ? 0 : left.front();
}

void SvcManager::io_sample(int uid, Done& d, const std::vector<std::pair<uint64_t, uint64_t>>& seed)
{
    long page_kb = sysconf(_SC_PAGESIZE) / 1024;
    std::set<std::pair<uint64_t, uint64_t>> seen(seed.begin(), seed.end());
    uint64_t bytes = dir_bytes(o_.paths.tmp, (uid_t)uid, seen) + dir_bytes(o_.paths.shm, (uid_t)uid, seen);
    for (pid_t p : ops_->pids((uid_t)uid)) {
        std::string base = ops_->proc + "/" + std::to_string(p);
        long size, res, shr;
        std::string statm = slurp(base + "/statm", 256);
        if (sscanf(statm.c_str(), "%ld %ld %ld", &size, &res, &shr) == 3 && res >= shr)
            d.kb += (uint64_t)((res - shr) * page_kb);
        std::string status = slurp(base + "/status", 4096);
        size_t at = status.find("\nVmSwap:");
        if (at != std::string::npos)
            d.kb += strtoull(status.c_str() + at + 8, nullptr, 10);
        uint64_t t = 0;
        if (proc_cpu(slurp(base + "/stat", 1024), &t))
            d.ticks += t;
        bytes += svc_fd_bytes(base + "/fd", seen);
    }
    for (const SvcIpcObj& o : ops_->ipc((uid_t)uid))
        if (o.kind == 'm')
            bytes += o.bytes;
    d.kb += bytes / 1024;
}

bool SvcManager::ready(const std::string& id, Slot& s, const SvcManifest& m, int64_t now)
{
    auto release = [&] {
        if (slot_for_ == id)
            slot_for_.clear();
    };
    if (m.needs_card && !card_ok()) {
        release();
        s.retry_at = now + 1000;
        return false;
    }
    uint64_t tmp_free = 0;
    if (int e = ops_->free_bytes(o_.paths.tmp, tmp_free)) {
        release();
        s.refused = true;
        rev_++;
        s.why = "tmp";
        app_refused(id, s.why);
        fprintf(stderr, "funeos: svc: %s not started, statvfs %s: %s\n", id.c_str(), o_.paths.tmp.c_str(),
                strerror(e));
        return false;
    }
    if (tmp_free < kTmpFloor) {
        if (s.why != "tmp")
            fprintf(stderr, "funeos: svc: %s not started, %s under 8 MiB free\n", id.c_str(), o_.paths.tmp.c_str());
        release();
        s.why = "tmp";
        s.retry_at = now + o_.sample_ms;
        return false;
    }
    long avail = mem_avail(id, s);
    if (avail < 0) {
        release();
        return false;
    }
    if (admit(avail, id, m))
        return true;
    int cls = need_class(s.needs);
    if (quitting()) {
        memory_asked(s);
        s.retry_at = now + kSlotWaitMs;
        return false;
    }
    if (Run* v = victim(cls)) {
        memory_asked(s);
        slot_for_ = id;
        evict(*v, now);
        s.retry_at = now + kSlotWaitMs;
        return false;
    }
    release();
    if (cls == kClassUser) {
        refuse_user(id, s, SvcAppEventKind::RefusedMemory, now);
        return false;
    }
    if (s.why != "memory")
        fprintf(stderr, "funeos: svc: %s waits, not enough memory\n", id.c_str());
    s.why = "memory";
    s.waiting = true;
    s.retry_at = now + o_.sample_ms;
    return false;
}

void SvcManager::begin(const std::string& id, Slot& s, int64_t now)
{
    if (!o_.verifier) {
        if (!s.refused)
            fprintf(stderr, "funeos: svc: %s not started, no helper check\n", id.c_str());
        s.refused = true;
        s.why = "check";
        return;
    }
    if (!svc_floors(o_.board)) {
        if (!s.refused)
            fprintf(stderr, "funeos: svc: %s not started, no floors for board %u\n", id.c_str(), (unsigned)o_.board);
        s.refused = true;
        s.why = "board";
        return;
    }
    if (s.seen_on && !ready(id, s, s.seen, now))
        return;
    verify_id_ = id;
    Job j;
    j.kind = Job::Verify;
    j.gen = ++verify_gen_;
    j.id = id;
    post(std::move(j));
}

void SvcManager::verified(Done& d, int64_t now)
{
    bool current = !verify_id_.empty() && verify_id_ == d.id && d.gen == verify_gen_;
    if (verify_id_ == d.id)
        verify_id_.clear();
    auto it = slots_.find(d.id);
    int uid = uids_.get(d.id);
    bool stale = o_.installs && d.epoch != o_.installs->epoch();
    if (!current || stale || update_holds(d.id) || it == slots_.end() || runs_.size() >= kSvcRunsMax ||
        run_of(d.id) || holding_ ||
        (uid < 0 ? sweeps_out_ > 0 : sweep_uids_.count(uid) > 0) ||
        down_ || !enabled_ || !it->second.needs || it->second.stopped || it->second.refused || it->second.forgetting ||
        it->second.clearing) {
        if (d.fd >= 0)
            ::close(d.fd);
        d.fd = -1;
        if (d.payload >= 0)
            ::close(d.payload);
        d.payload = -1;
        return;
    }
    launch(d.id, it->second, d, now);
}

void SvcManager::launch(const std::string& id, Slot& s, Done& d, int64_t now)
{
    SvcVerified v;
    v.fd = d.fd;
    v.manifest = std::move(d.manifest);
    d.fd = -1;
    int payload = d.payload;
    d.payload = -1;
    if (!d.ok || v.fd < 0 || v.manifest.id != id) {
        if (v.fd >= 0)
            ::close(v.fd);
        if (payload >= 0)
            ::close(payload);
        s.refused = true;
        rev_++;
        s.why = d.why.empty() ? "refused" : d.why;
        app_refused(id, s.why);
        fprintf(stderr, "funeos: svc: %s not started, %s\n", id.c_str(), s.why.c_str());
        return;
    }
    s.seen = v.manifest;
    s.seen_on = true;
    rev_++;
    const SvcManifest& m = v.manifest;
    if (!ready(id, s, m, now)) {
        ::close(v.fd);
        if (payload >= 0)
            ::close(payload);
        return;
    }
    int uid = uids_.take(id);
    if (uid < 0) {
        ::close(v.fd);
        if (payload >= 0)
            ::close(payload);
        s.refused = true;
        rev_++;
        s.why = "no slot";
        app_refused(id, s.why);
        fprintf(stderr, "funeos: svc: %s refused, no slot\n", id.c_str());
        return;
    }
    int cs[2] = {-1, -1}, ds[2] = {-1, -1}, lp[2] = {-1, -1};
    if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, cs) != 0 ||
        socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, ds) != 0 || pipe2(lp, O_CLOEXEC) != 0) {
        for (int f : {cs[0], cs[1], ds[0], ds[1], lp[0], lp[1], v.fd, payload})
            if (f >= 0)
                ::close(f);
        s.retry_at = now + 1000;
        return;
    }
    for (int f : {cs[0], ds[0], lp[0]})
        fcntl(f, F_SETFL, fcntl(f, F_GETFL) | O_NONBLOCK);
    struct stat st;
    uint64_t exe_size = fstat(v.fd, &st) == 0 ? (uint64_t)st.st_size : 0;
    SvcSpawn spn;
    spn.exe = v.fd;
    spn.ctl = cs[1];
    spn.data = ds[1];
    spn.log = lp[1];
    spn.funeos_ctl = cs[0];
    spn.payload = payload;
    spn.uid = (uid_t)uid;
    spn.gid = (gid_t)uid;
    spn.name = "funeos-" + id;
    uint64_t frames = m.kind == sp::val::KIND::canvas ? 2ull * svc_floors(o_.board)->frame_bytes : 0;
    spn.limits = {{RLIMIT_AS, (uint64_t)m.mem_kb * 1024 + exe_size + frames + kAsSlack},
                 {RLIMIT_FSIZE, (uint64_t)m.max_file_mb << 20},
                 {RLIMIT_NOFILE, (uint64_t)kNofile},
                 {RLIMIT_NPROC, (uint64_t)kNproc},
                 {RLIMIT_MEMLOCK, 0},
                 {RLIMIT_MSGQUEUE, 0},
                 {RLIMIT_CORE, 0}};
    pid_t pid = ops_->spawn(spn);
    for (int f : {cs[1], ds[1], lp[1], v.fd, payload})
        if (f >= 0)
            ::close(f);
    int io = 0;
    while (io + 1 < (int)kSvcRunsMax && live_gen_[io].load())
        io++;
    if (pid > 0) {
        live_gen_[io] = gen_ + 1;
        live_pid_[io] = pid;
    }
    if (pid < 0) {
        for (int f : {cs[0], ds[0], lp[0]})
            ::close(f);
        fprintf(stderr, "funeos: svc: %s spawn failed: %s\n", id.c_str(), strerror(errno));
        s.retry_at = now + 1000;
        return;
    }
    auto pipes = std::make_shared<Pipes>();
    pipes->shared = std::make_shared<SvcShared>();
    pipes->ctl = std::make_unique<SvcChannel>(cs[0], SvcSocket::Control, *pipes->shared);
    pipes->data = std::make_unique<SvcChannel>(ds[0], SvcSocket::Data, *pipes->shared);
    runs_.push_back(std::make_unique<Run>());
    Run& r = *runs_.back();
    r.id = id;
    r.m = m;
    r.uid = (uid_t)uid;
    r.pid = pid;
    r.gen = ++gen_;
    r.io = io;
    r.pipes = pipes;
    r.log = lp[0];
    r.hello_by = now + sp::helloTimeoutMs;
    s.dl_stale = false;
    r.quiet_since = now;
    r.sample_at = now + o_.sample_ms;
    epoll_set(ep_, EPOLL_CTL_ADD, cs[0]);
    epoll_set(ep_, EPOLL_CTL_ADD, lp[0]);
    {
        std::lock_guard<std::mutex> l(wmu_);
        live_.push_back(pipes);
    }
    Job j;
    j.kind = Job::Begin;
    j.gen = r.gen;
    j.id = id;
    j.store_dir = o_.paths.dir + "/" + id + ".store";
    j.store_cap = (uint64_t)m.store_kb * 1024;
    j.floor = (uint64_t)m.card_floor_mb << 20;
    j.format = m.store_format;
    post(std::move(j));
    s.starts++;
    s.dl_pending = false;
    s.waiting = false;
    if (slot_for_ == id)
        slot_for_.clear();
    if (s.why == "tmp" || s.why == "memory")
        s.why.clear();
    app_event(r, SvcAppEventKind::Admitted);
    log_event("funeos: svc: %s started, pid %d uid %d\n", id.c_str(), (int)pid, uid);
}

void SvcManager::send(Run& r, uint8_t type, uint8_t flags, uint16_t seq, const LinkWriter& w, int fd)
{
    if (r.phase == SvcPhase::Kill) {
        if (fd >= 0)
            ::close(fd);
        return;
    }
    SvcChannel& c = svc_data_msg(type) ? *r.pipes->data : *r.pipes->ctl;
    if (!c.enqueue(svc_packet(type, flags, seq, w), fd)) {
        kill_run(r, "queue", true, now_);
        return;
    }
    if (type != sp::msg::PING)
        r.quiet_since = now_;
    wake_writer();
}

void SvcManager::reply_error(Run& r, uint8_t type, uint16_t seq, uint8_t code)
{
    LinkWriter w;
    w.u8(sp::tag::error::code, code);
    send(r, type, (uint8_t)(sp::flagReply | sp::flagError), seq, w);
}

void SvcManager::stop(Run& r, const char* why, uint8_t reason, bool counted, int64_t now)
{
    if (r.phase == SvcPhase::Quit || r.phase == SvcPhase::Kill)
        return;
    r.stop_opens = slot(r.id).canvas_opens;
    r.stop_seen = true;
    if (r.cv.sigstopped) {
        ops_->cont(r.pid);
        r.cv.sigstopped = false;
    }
    r.why = why;
    r.counted = counted;
    r.phase = SvcPhase::Quit;
    r.quit_by = now + (r.lowmem ? kLowMemStepMs : sp::quitMs);
    LinkWriter w;
    w.u8(sp::tag::QUIT::reason, reason);
    send(r, sp::msg::QUIT, 0, 0, w);
    if (r.phase == SvcPhase::Kill)
        return;
    log_event("funeos: svc: %s quit, %s\n", r.id.c_str(), why);
}

void SvcManager::kill_run(Run& r, const char* why, bool counted, int64_t now)
{
    if (r.phase == SvcPhase::Kill)
        return;
    if (!r.stop_seen) {
        r.stop_opens = slot(r.id).canvas_opens;
        r.stop_seen = true;
    }
    if (r.phase != SvcPhase::Quit || r.why.empty()) {
        r.why = why;
        r.counted = counted;
    }
    ops_->kill(r.pid);
    detach_streams(r);
    if (live_gen_[r.io].load() == r.gen) {
        live_gen_[r.io] = 0;
        live_pid_[r.io] = 0;
    }
    sweep((int)r.uid);
    r.phase = SvcPhase::Kill;
    r.reap_by = now + kReapMs;
    fprintf(stderr, "funeos: svc: %s killed, %s\n", r.id.c_str(), r.why.c_str());
}

void SvcManager::finish(Run& r, int64_t now)
{
    read_log(r, true);
    detach_streams(r);
    epoll_set(ep_, EPOLL_CTL_DEL, r.pipes->ctl->fd());
    {
        std::lock_guard<std::mutex> l(wmu_);
        live_.erase(std::remove(live_.begin(), live_.end(), r.pipes), live_.end());
    }
    retired_.push_back(r.pipes);
    r.pipes.reset();
    wake_writer();
    Job j;
    j.kind = Job::End;
    j.gen = r.gen;
    post(std::move(j));
    net_drop(r);
    if (live_gen_[r.io].load() == r.gen) {
        live_gen_[r.io] = 0;
        live_pid_[r.io] = 0;
    }
    sweep((int)r.uid);
    if (r.why == "hup" && r.status >= 0 &&
        (WIFEXITED(r.status) || (WIFSIGNALED(r.status) && WTERMSIG(r.status) != SIGKILL)))
        r.why.clear();
    bool counted = r.counted || r.why.empty();
    bool updated = r.why == "update";
    events_.exited(r.id, r.gen, counted);
    if (r.ready_at)
        slot(r.id).keep_plays = false;
    prune_events();
    flush_events();
    char st[32];
    if (r.status >= 0 && WIFEXITED(r.status))
        snprintf(st, sizeof st, "exit %d", WEXITSTATUS(r.status));
    else if (r.status >= 0 && WIFSIGNALED(r.status))
        snprintf(st, sizeof st, "signal %d", WTERMSIG(r.status));
    else
        snprintf(st, sizeof st, "gone");
    Slot& s = slot(r.id);
    s.login_cancels = 0;
    if (s.login.status == SvcLoginStatus::Pending) {
        uint32_t q = s.login.seq;
        login_wipe(s);
        s.login = SvcLogin();
        s.login.status = SvcLoginStatus::Failed;
        s.login.reason = "exit";
        s.login.seq = q;
        need(r.id, kNeedLogin, !s.login_out.empty(), now);
        rev_++;
    }
    if (s.login.status == SvcLoginStatus::Starting &&
        std::find(s.login_out.begin(), s.login_out.end(), (uint8_t)kLoginStart) == s.login_out.end())
        s.login_out.push_back(kLoginStart);
    bool restat = !counted && (s.dl_queued || s.dl_removing);
    if (counted) {
        s.why = r.why.empty() ? std::string(st) : r.why;
        s.stopped = true;
        rev_++;
        fprintf(stderr, "funeos: svc: %s %s, %s\n", r.id.c_str(), st, s.why.c_str());
        gone_mark(r.id, s);
        hub_failed(r.id, true);
        if (!s.clearing && card_ok() && card_known_) {
            if (s.fault_keys.size() < kFaultKeys || s.fault_keys.count(card_key_)) {
                s.fault_keys.insert(card_key_);
                post_fault(r.id, s);
            } else {
                fprintf(stderr, "funeos: svc: %s.fault full, %zu cards, this card not added\n", r.id.c_str(),
                        kFaultKeys);
            }
        }
    } else {
        s.retry_at = updated ? now + o_.update_deadline_ms : now;
        log_info("funeos: svc: %s %s, %s\n", r.id.c_str(), st, r.why.c_str());
    }
    apps_exit(r.id, counted, s.stopped, now);
    bool exited = r.status >= 0 && WIFEXITED(r.status) && WEXITSTATUS(r.status) == 0;
    SvcAppEvent ev;
    ev.id = r.id;
    ev.gen = r.gen;
    ev.kind = SvcAppEventKind::Exit;
    if (r.why == "lowmem")
        ev.why = SvcExitWhy::Lowmem;
    else if (r.why == "memory" || r.why == "cpu" || r.why == "floor")
        ev.why = SvcExitWhy::Limits;
    else if (r.why == "no hello" || r.why == "no frame")
        ev.why = SvcExitWhy::Timeout;
    else if (r.why.empty())
        ev.why = exited ? SvcExitWhy::Exited : SvcExitWhy::Crash;
    else if (r.why == "hup" || r.why == "hang")
        ev.why = SvcExitWhy::Crash;
    else
        ev.why = counted ? SvcExitWhy::Fault : SvcExitWhy::Closed;
    push_event(std::move(ev));
    r.cv.drop();
    if (r.m.kind == sp::val::KIND::canvas && (!r.stop_seen || s.canvas_opens == r.stop_opens))
        need(r.id, kNeedCanvas, false, now);
    for (auto& e : slots_)
        if (e.second.waiting)
            e.second.retry_at = std::min(e.second.retry_at, now);
    SvcPageErr gone = r.m.needs_card && (holding_ || !card_ok())                     ? SvcPageErr::NoCard
                      : !enabled_ || s.clearing || s.stopped || s.refused || r.evicted ? SvcPageErr::Refused
                                                                                       : SvcPageErr::None;
    std::vector<PageAsk> back;
    for (const auto& a : r.page_asks) {
        if (gone != SvcPageErr::None)
            page_answer(r.id, a.second, gone);
        else
            back.push_back(a.second);
    }
    std::sort(back.begin(), back.end(), [](const PageAsk& x, const PageAsk& y) { return x.ask < y.ask; });
    s.page_out.insert(s.page_out.begin(), back.begin(), back.end());
    r.page_asks.clear();
    if (gone != SvcPageErr::None)
        page_done(r.id, now);
    std::vector<FavAsk> sets;
    for (const auto& a : r.fav_sets) {
        if (gone != SvcPageErr::None)
            fav_answer(r.id, a.second, gone == SvcPageErr::NoCard ? SvcFavErr::NoCard : SvcFavErr::Refused);
        else
            sets.push_back(a.second);
    }
    std::sort(sets.begin(), sets.end(), [](const FavAsk& x, const FavAsk& y) { return x.ask < y.ask; });
    s.fav_out.insert(s.fav_out.begin(), sets.begin(), sets.end());
    r.fav_sets.clear();
    if (r.act_seq && gone != SvcPageErr::None)
        act_answer(r.id, r.act, gone == SvcPageErr::NoCard ? SvcActErr::NoCard : SvcActErr::Refused);
    else if (r.act_seq)
        s.act_out.push_front(r.act);
    if (s.act_out.size() > kSvcActsQueued) {
        act_answer(r.id, s.act_out.back(), SvcActErr::Refused);
        s.act_out.pop_back();
    }
    r.act_seq = 0;
    if (r.art.on && !s.clearing)
        art_want(s, r.art.want);
    r.art = Run::ArtOut();
    if (s.get == FavGet::Flight)
        s.get = FavGet::Wait;
    std::string id = r.id;
    auto me = std::find_if(runs_.begin(), runs_.end(), [&](const std::unique_ptr<Run>& p) { return p.get() == &r; });
    runs_.erase(me);
    if (s.logging_out && s.logout_sent)
        logout_done(s, SvcLogoutEnd::Cleared);
    if (restat)
        dl_stat(id, s);
    fav_done(id, now);
    page_done(id, now);
}

void SvcManager::retire(int64_t now)
{
    (void)now;
    retired_.erase(std::remove_if(retired_.begin(), retired_.end(),
                                  [](const std::shared_ptr<Pipes>& p) { return p.use_count() == 1; }),
                   retired_.end());
}

void SvcManager::read_run(Run& r, int64_t now)
{
    if (r.phase == SvcPhase::Kill)
        return;
    SvcBudget b;
    std::vector<SvcMessage> msgs;
    SvcRead cr = r.pipes->ctl->read(now, b, msgs);
    SvcRead dr;
    dr.hup = r.pipes->data_hup.load();
    int stop_why = r.pipes->data_stop.load();
    dr.stop = stop_why > 0;
    dr.why = dr.stop ? (SvcFault)(stop_why - 1) : SvcFault::None;
    if (r.pipes->stream_faults.load() >= sp::faultStop) {
        dr.stop = true;
        dr.why = SvcFault::Value;
    }
    for (SvcMessage& m : msgs) {
        if (r.phase != SvcPhase::Kill)
            handle(r, m, now);
        svc_wipe(m.frame.body);
        svc_wipe(m.body);
    }
    std::deque<SvcMessage> art;
    {
        std::lock_guard<std::mutex> l(r.pipes->art_mu);
        art.swap(r.pipes->art_in);
    }
    for (SvcMessage& m : art)
        if (r.phase == SvcPhase::Ready)
            art_data(r, m, now);
    if (r.phase == SvcPhase::Kill)
        return;
    if (cr.stop || dr.stop) {
        kill_run(r, svc_fault_name(cr.stop ? cr.why : dr.why), true, now);
        return;
    }
    if ((cr.hup || dr.hup) && !r.hup) {
        r.hup = true;
        detach_streams(r);
        int st;
        if (ops_->reap(r.pid, &st)) {
            r.exited = true;
            r.status = st;
        } else {
            r.hup_by = now + kHupGraceMs;
        }
    }
}

void SvcManager::handle(Run& r, SvcMessage& m, int64_t now)
{
    uint8_t type = m.frame.type;
    bool reply = m.frame.flags & (sp::flagReply | sp::flagError);
    uint16_t seq = m.frame.seq;
    if (type != sp::msg::PING && r.m.kind != sp::val::KIND::canvas)
        r.quiet_since = now;
    if (r.phase == SvcPhase::Hello && type != sp::msg::HELLO) {
        kill_run(r, "before hello", true, now);
        return;
    }
    switch (type) {
    case sp::msg::HELLO: {
        if (r.phase != SvcPhase::Hello)
            return;
        SvcHelloInfo hi;
        SvcFault f = svc_hello_check(m.body, r.m, hi);
        if (f != SvcFault::None) {
            kill_run(r, svc_fault_name(f), true, now);
            return;
        }
        Slot& hs = slot(r.id);
        bool fault = card_ok() && card_known_ && hs.fault_keys.count(card_key_);
        send(r, sp::msg::HELLO, (uint8_t)sp::flagReply, seq,
             svc_hello_reply(o_.image, o_.image_seq, o_.board, o_.features, fault));
        if (r.phase == SvcPhase::Kill)
            return;
        if (fault) {
            hs.fault_keys.erase(card_key_);
            post_fault(r.id, hs);
        }
        r.phase = SvcPhase::Ready;
        r.ping_at = now + sp::pingMs;
        r.ready_at = now;
        r.feats = hi.features & o_.features;
        if (!hs.feats_known || hs.feats != r.feats)
            rev_++;
        hs.feats = r.feats;
        hs.feats_known = true;
        hs.keys_known = false;
        app_event(r, SvcAppEventKind::Started);
        push_env(r, true);
        if (r.phase != SvcPhase::Ready)
            return;
        attach_streams(r);
        push_wants(r);
        log_event("funeos: svc: %s hello, version %u\n", r.id.c_str(), hi.version);
        if (r.m.kind == sp::val::KIND::canvas && r.phase == SvcPhase::Ready && (slot(r.id).needs & kNeedCanvas))
            canvas_buffers(r, now);
        return;
    }
    case sp::msg::FRAME:
        if (r.m.kind != sp::val::KIND::canvas)
            run_fault(r, SvcFault::Unasked, now);
        else
            canvas_frame_in(r, m.body, m.busy, now);
        return;
    case sp::msg::PING:
        if (!reply)
            send(r, sp::msg::PING, (uint8_t)sp::flagReply, seq, LinkWriter());
        else if (r.ping_out && seq == r.ping_seq)
            r.ping_out = false;
        return;
    case sp::msg::NET_HOLD: {
        bool on = m.body.u("hold") != 0;
        uint64_t bit = m.body.has("reason") ? m.body.u("reason") : 32;
        uint32_t reasons = m.body.has("reasons") ? (uint32_t)m.body.u("reasons") : bit < 32 ? uint32_t(1) << bit : 0;
        if (on != r.net_hold) {
            const char* why = "none";
            for (const proto::EnumValue& e : sp::kEnums)
                if (!strcmp(e.kind, "HOLD_REASON") && m.body.has("reason") && (uint64_t)e.value == m.body.u("reason"))
                    why = e.name;
            log_info("funeos: svc: %s net hold %d %s\n", r.id.c_str(), on ? 1 : 0, why);
            if (!on) {
                net_drop(r);
            } else {
                r.net_hold = true;
                if (net_holds_++ == 0 && o_.net_hold)
                    o_.net_hold(true);
            }
        }
        if (on && r.net_hold) {
            r.net_reasons = reasons;
            r.net_dl_at = reasons >> sp::val::HOLD_REASON::dlmove & 1 ? now : -1;
        }
        if (link_up_ && o_.net_date && m.body.has("dateUnixS"))
            o_.net_date(r.id, m.body.i("dateUnixS"));
        return;
    }
    case sp::msg::TRACKS: {
        std::vector<TrackView> views;
        std::set<uint64_t> got;
        for (const LinkField* t : m.body.all("track")) {
            TrackView v;
            std::string id;
            uint64_t key = 0;
            if (!svc_track_view(r.id, *t, v) || !svc_track_key(v.path, id, key)) {
                run_fault(r, SvcFault::Value, now);
                return;
            }
            auto a = r.track_asks.find(key);
            if (a != r.track_asks.end() && a->second.done && a->second.tries > 1)
                continue;
            if (a == r.track_asks.end() || a->second.done || !got.insert(key).second) {
                run_fault(r, SvcFault::Unasked, now);
                return;
            }
            views.push_back(std::move(v));
        }
        for (uint64_t k : got) {
            auto a = r.track_asks.find(k);
            if (a->second.tries > 1)
                a->second.done = true;
            else
                r.track_asks.erase(a);
        }
        if (views.empty())
            return;
        for (const TrackView& v : views)
            if (std::find(hist_ids_.begin(), hist_ids_.end(), svc_history_id(v.path)) != hist_ids_.end()) {
                hist_[svc_history_id(v.path)] = v;
                hist_rev_++;
            }
        Job j;
        j.kind = Job::TracksPut;
        j.key = tracks_key_;
        j.views = views;
        post(std::move(j));
        if (o_.on_tracks)
            o_.on_tracks(r.id, views);
        push_wants(r);
        return;
    }
    case sp::msg::LYRICS: {
        uint64_t key = m.body.u("key");
        auto asked = std::find(r.lyric_asks.begin(), r.lyric_asks.end(), key);
        if (asked == r.lyric_asks.end()) {
            log_line(r, "svc: lyrics for a key not asked dropped");
            return;
        }
        r.lyric_asks.erase(asked);
        if (m.body.u("none")) {
            Slot& s = slot(r.id);
            if (!s.clearing)
                lyric_miss(s, key, now);
            return;
        }
        if (!card_ok())
            return;
        Job j;
        j.kind = Job::Lyrics;
        j.gen = r.gen;
        j.id = r.id;
        j.key = key;
        j.text = m.body.str("text");
        j.card_dir = card_dir_;
        if (!post(std::move(j)))
            log_line(r, "svc: lyrics dropped, the card queue is full");
        return;
    }
    case sp::msg::EVENT_ACK: {
        uint32_t retry = (uint32_t)m.body.u("retryMs");
        bool any = false;
        for (const LinkField* a : m.body.all("answer")) {
            LinkBody b;
            b.fields = a->rec;
            uint8_t res = (uint8_t)b.u("result", 255);
            if (events_.answer(r.id, b.str("play"), r.gen, res, retry, now))
                any = true;
            else if (res > sp::val::PLAY_RESULT::offline)
                log_line(r, "svc: play answer with no result ignored");
            else
                log_line(r, "svc: play answer for a play not sent to this run ignored");
        }
        if (any)
            slot(r.id).play_force = 0;
        prune_events();
        flush_events();
        return;
    }
    case sp::msg::ART_GET:
        if (reply && (m.frame.flags & sp::flagError) && r.art.on && seq == r.art.seq)
            art_error(r, (uint8_t)m.body.u("code"), now);
        return;
    case sp::msg::PAGE_GET:
    case sp::msg::SEARCH:
    case sp::msg::PAGE:
        page_reply(r, m, now);
        return;
    case sp::msg::ACTION:
        if (reply && r.act_seq && seq == r.act_seq)
            act_reply(r, m, now);
        else
            fav_reply(r, m, now);
        return;
    case sp::msg::FAVORITE_GET:
        fav_reply(r, m, now);
        return;
    case sp::msg::REFRESH: {
        SvcRefresh f;
        f.id = r.id;
        for (const LinkField* n : m.body.all("node"))
            f.nodes.push_back(n->s);
        if (f.nodes.empty())
            return;
        if (refresh_.size() >= kSvcRefreshQueued)
            refresh_.erase(refresh_.begin());
        refresh_.push_back(std::move(f));
        return;
    }
    case sp::msg::LOGIN_STATE: {
        Slot& s = slot(r.id);
        SvcLogin l;
        if (!svc_login_parse(m.body, r.m, now, l)) {
            run_fault(r, SvcFault::Value, now);
            return;
        }
        bool open = s.login.status == SvcLoginStatus::Starting || s.login.status == SvcLoginStatus::Pending;
        if (l.status == SvcLoginStatus::Cancelled && s.login_cancels > 0) {
            s.login_cancels--;
            return;
        }
        if (l.status == SvcLoginStatus::Pending && (!open || s.login_cancels > 0)) {
            log_line(r, "svc: login state not asked dropped");
            return;
        }
        if (l.status != SvcLoginStatus::Pending)
            need(r.id, kNeedLogin, !s.login_out.empty(), now);
        if (l.status == SvcLoginStatus::Failed && s.logging_out && s.logout_sent) {
            notes_.push_back(SvcNote{r.id, SvcLogout::Failed});
            logout_done(s, SvcLogoutEnd::Failed, l.reason);
        }
        if (l.status == SvcLoginStatus::SignedOut && l.reason.empty() && s.logging_out && s.logout_sent)
            logout_done(s, SvcLogoutEnd::Ok);
        if (l.status == SvcLoginStatus::SignedOut && !l.reason.empty() && s.logging_out && s.logout_sent)
            s.logout_early = true;
        l.seq = s.login.seq;
        if (l != s.login) {
            if (l.status == SvcLoginStatus::Pending)
                l.seq = ++s.login_seq;
            s.login = l;
            rev_++;
        }
        return;
    }
    case sp::msg::STATUS: {
        r.job = m.body.u("job") != 0;
        Slot& s = slot(r.id);
        if (m.body.has("signedIn") || r.m.can(sp::val::CAP::loginPkce) || r.m.can(sp::val::CAP::loginDeviceCode))
            s.signed_in = m.body.u("signedIn") ? 1 : 0;
        else
            s.signed_in = -1;
        s.account = s.signed_in ? m.body.str("account") : std::string();
        if (s.signed_in && events_.release(r.id, SvcPlayHold::Parked))
            push_plays(r);
        if (r.feats >> sp::feature::heldKeys & 1) {
            s.keys_held.clear();
            for (const LinkField* f : m.body.all("secret"))
                s.keys_held.insert(f->s);
            s.keys_known = true;
        }
        s.dl_queued = (uint32_t)m.body.u("queued");
        s.dl_downloads = (uint32_t)m.body.u("downloads");
        if (!m.body.has("downloads"))
            s.dl_stale = false;
        s.dl_known = !s.dl_stale && m.body.has("downloads");
        s.dl_locked = m.body.u("locked") != 0;
        s.dl_removing = m.body.u("removing") != 0;
        if (m.body.has("dlKey"))
            s.dl_key = m.body.str("dlKey");
        if (s.logging_out && s.signed_in == 0 && (!s.logout_sent || (s.dl_removing && !s.logout_early)))
            logout_done(s, SvcLogoutEnd::Ok);
        rev_++;
        return;
    }
    case sp::msg::SET_SECRET: {
        if (!reply || !r.secret_asks.erase(seq))
            return;
        Slot& s = slot(r.id);
        if (!s.keys.on || s.keys.result != SvcKeysResult::Wait)
            return;
        if (m.frame.flags & sp::flagError) {
            keys_end(r.id, s, SvcKeysResult::BadValue, now);
            return;
        }
        if (++s.keys.acks < (int)s.keys.kv.size())
            return;
        for (const auto& f : s.keys.kv)
            s.keys_held.insert(f.first);
        keys_end(r.id, s, SvcKeysResult::Ok, now);
        return;
    }
    case sp::msg::NOTICE:
        r.notice_title = m.body.str("title");
        r.notice_text = m.body.str("text");
        log_line(r, "svc: notice " + r.notice_title);
        return;
    case sp::msg::FILE_OPEN:
    case sp::msg::FILE_RENAME:
    case sp::msg::FILE_UNLINK:
    case sp::msg::FILE_MKDIR:
    case sp::msg::FILE_SYNC:
    case sp::msg::FILE_LIST:
    case sp::msg::FILE_STAT: {
        if (reply)
            return;
        if (!card_ok()) {
            reply_error(r, type, seq, holding_ ? sp::err::held : sp::err::noCard);
            return;
        }
        r.touched = true;
        Job j;
        j.kind = Job::File;
        j.gen = r.gen;
        j.type = type;
        j.seq = seq;
        j.body = std::move(m.body);
        j.card_dir = card_dir_;
        if (!post(std::move(j)))
            reply_error(r, type, seq, sp::err::busy);
        return;
    }
    case sp::msg::STORE_PUT:
    case sp::msg::STORE_GET:
    case sp::msg::STORE_DEL:
    case sp::msg::STORE_CLEAR: {
        if (reply)
            return;
        if (type == sp::msg::STORE_CLEAR && !(r.feats >> sp::feature::storeClear & 1)) {
            reply_error(r, type, seq, sp::err::refused);
            return;
        }
        if (m.busy) {
            reply_error(r, type, seq, sp::err::busy);
            return;
        }
        if (type == sp::msg::STORE_CLEAR)
            apps_wiped(r.id);
        Job j;
        j.kind = Job::Store;
        j.gen = r.gen;
        j.type = type;
        j.seq = seq;
        j.body = std::move(m.body);
        if (!post(std::move(j)))
            reply_error(r, type, seq, sp::err::busy);
        return;
    }
    default:
        return;
    }
}

void SvcManager::push_envs()
{
    for (auto& r : runs_)
        push_env(*r, false);
}

void SvcManager::push_env(Run& r, bool all)
{
    if (r.phase != SvcPhase::Ready)
        return;
    if (all || r.sent_link != (int)link_up_ || r.sent_gen != link_gen_) {
        LinkWriter w;
        w.flag(sp::tag::SET_LINK::up, link_up_).u32(sp::tag::SET_LINK::generation, link_gen_);
        send(r, sp::msg::SET_LINK, 0, 0, w);
        if (r.phase != SvcPhase::Ready)
            return;
        r.sent_link = link_up_;
        r.sent_gen = link_gen_;
    }
    if (clock_set_ && (all || r.sent_src != clock_src_ || r.sent_anchor != anchor_s_)) {
        LinkWriter w;
        w.i64(sp::tag::SET_CLOCK::unixMs, clock_ms_).u8(sp::tag::SET_CLOCK::source, clock_src_);
        if (anchor_s_ > 0)
            w.i64(sp::tag::SET_CLOCK::anchorUnixS, anchor_s_);
        send(r, sp::msg::SET_CLOCK, 0, 0, w);
        if (r.phase != SvcPhase::Ready)
            return;
        r.sent_src = clock_src_;
        r.sent_anchor = anchor_s_;
    }
    int card = (card_ok() ? 1 : 0) | (holding_ ? 2 : 0);
    if (all || r.sent_card != card || r.sent_key != card_key_) {
        LinkWriter w;
        w.u64(sp::tag::SET_CARD::key, card_key_)
            .flag(sp::tag::SET_CARD::mounted, card & 1)
            .flag(sp::tag::SET_CARD::hold, holding_);
        send(r, sp::msg::SET_CARD, 0, 0, w);
        if (r.phase != SvcPhase::Ready)
            return;
        r.sent_card = card;
        r.sent_key = card_key_;
    }
    if (bulk_set_ && (all || r.sent_bulk != (int)bulk_)) {
        LinkWriter w;
        w.flag(sp::tag::SET_BULK::paused, bulk_);
        send(r, sp::msg::SET_BULK, 0, 0, w);
        if (r.phase != SvcPhase::Ready)
            return;
        r.sent_bulk = bulk_;
    }
    Slot& s = slot(r.id);
    if (all || s.prefs_new || r.sent_debug != (int)debug_) {
        LinkWriter w;
        for (const auto& p : s.prefs) {
            LinkWriter e;
            e.str(sp::tag::Pref::key, p.first).str(sp::tag::Pref::value, p.second);
            w.rec(sp::tag::SET_PREFS::pref, e);
        }
        w.flag(sp::tag::SET_PREFS::debug, debug_);
        send(r, sp::msg::SET_PREFS, 0, 0, w);
        if (r.phase != SvcPhase::Ready)
            return;
        r.sent_debug = debug_;
    }
    s.prefs_new = false;
}

void SvcManager::wake_main()
{
    uint64_t one = 1;
    if (io_fd_ >= 0) {
        ssize_t w = write(io_fd_, &one, sizeof one);
        (void)w;
    }
}

std::shared_ptr<RemoteHub> SvcManager::make_hub(const std::string& id)
{
    auto hub = std::make_shared<RemoteHub>(id);
    hub->set_notify([this] { wake_main(); });
    hub->set_wake([this] { wake_writer(); });
    hub->set_report([this, id](uint32_t stream, const std::string& report) {
        std::lock_guard<std::mutex> l(report_mu_);
        if (reports_.size() >= kSvcReportsQueued)
            reports_.erase(reports_.begin());
        reports_.push_back({id, report, stream});
    });
    std::weak_ptr<RemoteHub> w = hub;
    fa::register_stream(hub->prefix(),
                        [w](const std::string& path, fa::StreamSource* replaces) -> std::shared_ptr<fa::StreamSource> {
                            std::shared_ptr<RemoteHub> h = w.lock();
                            return h ? h->open(path, replaces) : nullptr;
                        });
    hub->set_off(!enabled_);
    hub->rest(resting_);
    hubs_[id] = hub;
    gone_.erase(id);
    return hub;
}

std::shared_ptr<RemoteHub> SvcManager::drop_hub(const std::string& id)
{
    auto h = hubs_.find(id);
    if (h == hubs_.end())
        return nullptr;
    std::shared_ptr<RemoteHub> hub = h->second;
    fa::unregister_stream(hub->prefix());
    hub->detach();
    hub->set_notify(nullptr);
    hub->set_wake(nullptr);
    hub->set_report(nullptr);
    hubs_.erase(h);
    early_.erase(id);
    return hub;
}

void SvcManager::drop_early(bool failed)
{
    std::vector<std::shared_ptr<RemoteHub>> gone;
    while (!early_.empty()) {
        std::string id = *early_.begin();
        gone.push_back(drop_hub(id));
        if (failed)
            fprintf(stderr, "funeos: svc: %s has songs in the queue and does not stream here\n", id.c_str());
    }
    for (const auto& hub : gone)
        if (failed)
            hub->set_failed(true);
}

void SvcManager::stream_want(std::string_view path)
{
    if (settled_ || down_ || !o_.verifier)
        return;
    std::string id;
    uint64_t key = 0;
    if (!svc_track_key(std::string(path), id, key) || hubs_.count(id))
        return;
    early_.insert(id);
    make_hub(id);
}

bool SvcManager::memory_waits(const std::string& path) const
{
    std::string id;
    uint64_t key = 0;
    if (!svc_track_key(path, id, key) || run_of(id))
        return false;
    auto it = slots_.find(id);
    return it != slots_.end() && it->second.waiting && it->second.why == "memory";
}

void SvcManager::stream_rest(bool on)
{
    if (on == resting_)
        return;
    resting_ = on;
    for (auto& e : hubs_)
        e.second->rest(on);
}

std::shared_ptr<RemoteHub> SvcManager::streams(const std::string& id)
{
    if (!svc_id_ok(id) || !started_ || down_ || removing_.count(id))
        return nullptr;
    auto it = hubs_.find(id);
    if (it != hubs_.end() && !early_.count(id))
        return it->second;
    const SvcManifest* m = manifest(id);
    if (!m || !m->can(sp::val::CAP::stream))
        return nullptr;
    std::shared_ptr<RemoteHub> hub = it != hubs_.end() ? it->second : make_hub(id);
    early_.erase(id);
    hub->set_timed(m->can(sp::val::CAP::streamTimed));
    auto pd = pends_.find(id);
    if (pd != pends_.end() && pd->second.due)
        hub->hold(true);
    rev_++;
    if (Run* r = run_of(id); r && r->phase == SvcPhase::Ready)
        attach_streams(*r);
    return hub;
}

void SvcManager::attach_streams(Run& r)
{
    auto it = hubs_.find(r.id);
    if (it == hubs_.end() || early_.count(r.id))
        return;
    std::shared_ptr<Pipes> pipes = r.pipes;
    {
        std::lock_guard<std::mutex> l(wmu_);
        pipes->hub = it->second;
    }
    std::weak_ptr<Pipes> wp = pipes;
    it->second->attach([this, wp](std::vector<uint8_t> pkt) {
        std::shared_ptr<Pipes> p = wp.lock();
        if (!p)
            return false;
        if (!p->data->enqueue(std::move(pkt))) {
            p->broken = true;
            wake_main();
            return false;
        }
        wake_writer();
        return true;
    }, pipes.get(), r.feats);
}

void SvcManager::detach_streams(Run& r)
{
    if (!r.pipes)
        return;
    std::shared_ptr<RemoteHub> hub;
    {
        std::lock_guard<std::mutex> l(wmu_);
        hub = std::move(r.pipes->hub);
        r.pipes->hub.reset();
    }
    if (hub)
        hub->detach();
}

void SvcManager::push_wants(Run& r)
{
    if (r.phase != SvcPhase::Ready)
        return;
    push_pages(r);
    if (r.phase != SvcPhase::Ready)
        return;
    push_favs(r);
    if (r.phase != SvcPhase::Ready)
        return;
    push_acts(r);
    if (r.phase != SvcPhase::Ready)
        return;
    Slot& s = slot(r.id);
    while (!s.want_tracks.empty() && r.pipes->ctl->queued() < (size_t)sp::queueBytes / 2) {
        LinkWriter w;
        int n = 0;
        for (auto it = s.want_tracks.begin(); it != s.want_tracks.end() && n < sp::pageMax;) {
            auto a = r.track_asks.find(*it);
            if (a == r.track_asks.end() ||
                (!a->second.done && a->second.tries < kSvcAskTries && now_ >= a->second.at + o_.ask_ms)) {
                Run::Ask& k = r.track_asks[*it];
                k.at = now_;
                k.tries++;
                if (k.tries < kSvcAskTries)
                    r.asks_by = std::min(r.asks_by, now_ + o_.ask_ms);
                w.u64(sp::tag::TRACK_INFO::key, *it);
                n++;
            }
            it = s.want_tracks.erase(it);
        }
        if (!n)
            break;
        send(r, sp::msg::TRACK_INFO, (uint8_t)sp::flagWant, ++r.seq, w);
        if (r.phase != SvcPhase::Ready)
            return;
    }
    if (!r.m.can(sp::val::CAP::lyrics))
        s.want_lyrics.clear();
    while (!s.want_lyrics.empty()) {
        uint64_t key = s.want_lyrics.front();
        s.want_lyrics.pop_front();
        LinkWriter w;
        w.u64(sp::tag::LYRICS_GET::key, key);
        if (std::find(r.lyric_asks.begin(), r.lyric_asks.end(), key) == r.lyric_asks.end())
            r.lyric_asks.push_back(key);
        while (r.lyric_asks.size() > o_.lyric_asks)
            r.lyric_asks.pop_front();
        send(r, sp::msg::LYRICS_GET, (uint8_t)sp::flagWant, ++r.seq, w);
        if (r.phase != SvcPhase::Ready)
            return;
    }
    push_plays(r);
    if (r.phase != SvcPhase::Ready)
        return;
    art_ask(r, now_);
}

void SvcManager::push_plays(Run& r)
{
    if (r.phase != SvcPhase::Ready || !r.m.can(sp::val::CAP::playEvents) || slot(r.id).signed_in == 0)
        return;
    size_t flight = events_.flight(r.id, r.gen);
    for (const std::string& p : events_.due(r.id, r.gen, now_)) {
        const SvcEvent* e = events_.find(r.id, p);
        if (!e)
            continue;
        namespace t = sp::tag::PLAY_EVENT;
        LinkWriter w;
        w.u64(t::key, e->key)
            .i64(t::startUnixMs, e->start_at)
            .u32(t::startMs, e->start_ms)
            .i64(t::endUnixMs, e->end_at)
            .u32(t::endMs, e->end_ms);
        for (const SvcPlayAction& a : e->actions) {
            LinkWriter x;
            x.i64(sp::tag::PlayAction::unixMs, a.at)
                .u32(sp::tag::PlayAction::ms, a.ms)
                .u8(sp::tag::PlayAction::kind, a.start ? sp::val::PLAY_ACTION::start : sp::val::PLAY_ACTION::stop);
            w.rec(t::action, x);
        }
        if (!e->context.empty())
            w.str(t::context, e->context);
        if (!e->report.empty())
            w.bytes(t::report, e->report.data(), e->report.size());
        w.bytes(t::play, e->play.data(), e->play.size());
        size_t frame = (size_t)sp::headerBytes + w.size();
        if (flight && flight + frame > kSvcPlayWindow)
            return;
        send(r, sp::msg::PLAY_EVENT, 0, ++r.seq, w);
        if (r.phase != SvcPhase::Ready)
            return;
        events_.sent(r.id, p, r.gen, now_, frame);
        flight += frame;
    }
}

size_t SvcManager::play_flight(const std::string& id) const
{
    const Run* r = run_of(id);
    return r ? events_.flight(id, r->gen) : 0;
}

void SvcManager::track_want(const std::string& path)
{
    std::string id;
    uint64_t key = 0;
    if (svc_track_key(path, id, key))
        want_paths_.insert(path);
}

void SvcManager::keep_tracks(const std::set<std::string>& paths, const std::vector<uint64_t>& history)
{
    keep_paths_.assign(paths.begin(), paths.end());
    if (history != hist_ids_) {
        hist_ids_ = history;
        size_t n = hist_.size();
        for (auto it = hist_.begin(); it != hist_.end();)
            it = std::find(hist_ids_.begin(), hist_ids_.end(), it->first) == hist_ids_.end() ? hist_.erase(it)
                                                                                         : std::next(it);
        if (hist_.size() != n)
            hist_rev_++;
    }
    post_keep();
}

void SvcManager::post_keep()
{
    Job j;
    j.kind = Job::TracksKeep;
    j.key = tracks_key_;
    j.paths = keep_paths_;
    j.ids = hist_ids_;
    for (uint64_t id : hist_ids_)
        if (!hist_.count(id))
            j.want.push_back(id);
    post(std::move(j));
}

const TrackView* SvcManager::history_view(uint64_t id) const
{
    auto it = hist_.find(id);
    return it == hist_.end() ? nullptr : &it->second;
}

void SvcManager::track_info(const std::string& id, const std::vector<uint64_t>& keys)
{
    if (!svc_id_ok(id))
        return;
    Slot& s = slot(id);
    for (uint64_t k : keys)
        s.want_tracks.insert(k);
    if (Run* r = run_of(id))
        push_wants(*r);
}

void SvcManager::lyrics_get(const std::string& id, uint64_t key)
{
    const SvcManifest* m = svc_id_ok(id) ? manifest(id) : nullptr;
    if (!m || !m->can(sp::val::CAP::lyrics))
        return;
    Slot& s = slot(id);
    if (s.clearing || lyric_missed(s, key, now_))
        return;
    auto at = std::find(s.want_lyrics.begin(), s.want_lyrics.end(), key);
    if (at != s.want_lyrics.end())
        s.want_lyrics.erase(at);
    s.want_lyrics.push_back(key);
    while (s.want_lyrics.size() > o_.lyric_asks)
        s.want_lyrics.pop_front();
    if (Run* r = run_of(id))
        push_wants(*r);
}

uint32_t SvcManager::play_event(const std::string& id, const SvcEvent& in, bool quit)
{
    auto it = slots_.find(id);
    const SvcManifest* m = svc_id_ok(id) ? manifest(id) : nullptr;
    if (!m || (it != slots_.end() && it->second.clearing) || !m->can(sp::val::CAP::playEvents))
        return 0;
    SvcEvent e = in;
    bool stamped = clock_set_ && clock_src_ != sp::val::CLOCK_SOURCE::floor;
    if (stamped) {
        svc_event_stamp(e, clock_ms_ - clock_boot_);
    } else {
        e.stamped = false;
        e.boot = boot_hash_;
    }
    uint32_t seq = events_.add(id, std::move(e));
    Slot& s = slot(id);
    if (!stamped && !s.clock_told) {
        s.clock_told = true;
        log_info("funeos: svc: %s play events wait for the clock, %zu\n", id.c_str(), events_.unstamped(id));
    }
    if (quit) {
        flush_events(true);
        return seq;
    }
    s.play_force = now_ + o_.play_sent_ms;
    flush_events();
    if (Run* r = run_of(id))
        push_plays(*r);
    return seq;
}

bool SvcManager::events_want(const std::string& id, int64_t now)
{
    const SvcManifest* m = manifest(id);
    Slot& s = slot(id);
    if (!m || !m->can(sp::val::CAP::playEvents) || s.signed_in == 0)
        return false;
    const Run* r = run_of(id);
    uint32_t run = r ? r->gen : 0;
    if (events_.waiting(id, run, now))
        return true;
    return !events_.due(id, run, now).empty() && (link_up_ || now < s.play_force);
}

void SvcManager::prune_events()
{
    bool clock = started_ && clock_set_ && clock_src_ != sp::val::CLOCK_SOURCE::floor;
    int64_t unix_now = clock ? clock_ms_ + (boot_now() - clock_boot_) : 0;
    std::set<std::string> held;
    for (const auto& e : slots_)
        if (e.second.keep_plays)
            held.insert(e.first);
    for (const auto& d : events_.prune(unix_now, clock, held)) {
        if (d.second.tries)
            fprintf(stderr, "funeos: svc: %s play events dropped, %zu, too many tries\n", d.first.c_str(),
                    d.second.tries);
        if (d.second.old)
            fprintf(stderr, "funeos: svc: %s play events dropped, %zu, too old\n", d.first.c_str(), d.second.old);
    }
}

void SvcManager::read_log(Run& r, bool flush)
{
    char buf[4096];
    for (int i = 0; r.log >= 0 && i < 4; i++) {
        ssize_t n = read(r.log, buf, sizeof buf);
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK) && !flush)
            break;
        if (n <= 0) {
            epoll_set(ep_, EPOLL_CTL_DEL, r.log);
            ::close(r.log);
            r.log = -1;
            break;
        }
        for (ssize_t k = 0; k < n; k++) {
            unsigned char c = (unsigned char)buf[k];
            if (c == '\n') {
                log_line(r, r.log_part);
                r.log_part.clear();
            } else if (r.log_part.size() < kLogLine) {
                r.log_part += c == '\t' ? ' ' : (c < 0x20 || c == 0x7f) ? '?' : (char)c;
            }
        }
    }
    if (flush) {
        if (!r.log_part.empty())
            log_line(r, r.log_part);
        r.log_part.clear();
        if (r.log_dropped)
            log_line(r, "svc: " + std::to_string(r.log_dropped) + " lines dropped", true);
        if (r.log_file >= 0)
            ::close(r.log_file);
        r.log_file = -1;
    }
}

void SvcManager::log_line(Run& r, const std::string& line, bool force)
{
    int64_t sec = now_ / 1000;
    if (!force && sec != r.log_window) {
        int dropped = r.log_dropped;
        r.log_window = sec;
        r.log_count = 0;
        r.log_dropped = 0;
        if (dropped)
            log_line(r, "svc: " + std::to_string(dropped) + " lines dropped", true);
    }
    if (!force && r.log_count >= kLogLines) {
        r.log_dropped++;
        return;
    }
    if (!force)
        r.log_count++;
    std::string path = o_.paths.run + "/svc-" + r.id + ".log";
    struct stat st;
    if (r.log_file >= 0 && fstat(r.log_file, &st) == 0 && st.st_size + (off_t)line.size() + 1 > kLogCap) {
        ::close(r.log_file);
        r.log_file = -1;
        ::rename(path.c_str(), (path + ".1").c_str());
    }
    if (r.log_file < 0) {
        r.log_file = ::open(path.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_NOFOLLOW | O_CLOEXEC, 0600);
        if (r.log_file >= 0 && fstat(r.log_file, &st) == 0 && (st.st_mode & 07777) != 0600)
            fchmod(r.log_file, 0600);
    }
    if (r.log_file < 0)
        return;
    std::string out = line + "\n";
    ssize_t w = write(r.log_file, out.data(), out.size());
    (void)w;
}

void SvcManager::sample(Run& r, int64_t now)
{
    if (r.phase == SvcPhase::Kill || r.sample_out || now < r.sample_at)
        return;
    r.sample_out = true;
    r.sample_at = now + o_.sample_ms;
    Job j;
    j.kind = Job::Sample;
    j.gen = r.gen;
    j.uid = (int)r.uid;
    for (int i = 0; i < 2; i++)
        if (r.cv.fd[i] >= 0 && !svc_floors(o_.board)->ashmem)
            j.seed.push_back({r.cv.dev[i], r.cv.ino[i]});
    post(std::move(j));
}

void SvcManager::judge(Run& r, const Done& d, int64_t now)
{
    r.sample_out = false;
    r.kb = d.kb;
    r.sampled = true;
    if (d.kb > r.m.mem_kb) {
        if (++r.mem_over >= 2) {
            stop(r, "memory", sp::val::QUIT_REASON::memory, true, now);
            return;
        }
    } else {
        r.mem_over = 0;
    }
    r.cpu.push_back({now, d.ticks});
    while (r.cpu.size() >= 2 && r.cpu[1].first <= now - o_.spin_ms)
        r.cpu.pop_front();
    if (r.phase == SvcPhase::Ready && now - r.quiet_since >= o_.spin_ms && r.cpu.front().first <= now - o_.spin_ms) {
        long hz = sysconf(_SC_CLK_TCK);
        int64_t span = now - r.cpu.front().first;
        int64_t used =
            (int64_t)((d.ticks - std::min(d.ticks, r.cpu.front().second)) * 1000 / (uint64_t)(hz > 0 ? hz : 100));
        if (span > 0 && used * 100 >= span * o_.spin_pct)
            stop(r, "cpu", sp::val::QUIT_REASON::fault, true, now);
    }
}

void SvcManager::poll(int64_t now)
{
    if (!started_ || down_)
        return;
    now_ = now;
    take_done(now);
    apps_poll(now);
    if (card_ok() != card_shown_) {
        card_shown_ = card_ok();
        rev_++;
        if (card_shown_)
            for (auto& e : slots_)
                dl_stat(e.first, e.second);
    }
    for (auto& p : runs_) {
        int st;
        if (!p->exited && ops_->reap(p->pid, &st)) {
            p->exited = true;
            p->status = st;
        }
    }
    child_ = false;
    for (auto& p : runs_)
        if (!p->exited) {
            read_run(*p, now);
            if (p->log >= 0)
                read_log(*p, false);
        }
    for (auto& p : runs_) {
        Run& r = *p;
        if (r.exited)
            continue;
        Slot& s = slot(r.id);
        if (r.phase != SvcPhase::Kill && r.hup && now >= r.hup_by && r.phase != SvcPhase::Quit) {
            kill_run(r, "hup", true, now);
        } else if (r.phase != SvcPhase::Kill && !r.hup && r.pipes->broken.load()) {
            kill_run(r, "socket", true, now);
        } else if (r.phase == SvcPhase::Hello && now >= r.hello_by) {
            kill_run(r, "no hello", true, now);
        } else if (r.phase == SvcPhase::Ready && r.cv.map[0] && !r.cv.first && !r.cv.paused && now >= r.cv.frame_by) {
            kill_run(r, "no frame", true, now);
        } else if (r.phase == SvcPhase::Quit && now >= r.quit_by && r.lowmem && !r.termed) {
            ops_->term(r.pid);
            r.termed = true;
            r.quit_by = now + kLowMemStepMs;
        } else if (r.phase == SvcPhase::Quit && now >= r.quit_by) {
            kill_run(r, r.why.c_str(), r.counted, now);
        } else if (r.phase == SvcPhase::Ready && r.ping_out && !r.cv.sigstopped && now >= r.pong_by) {
            kill_run(r, "hang", true, now);
        }
        if (r.phase == SvcPhase::Ready && r.cv.held >= 0 && !(r.cv.reasons & kCanvasHold) &&
            now - r.cv.held_at >= kSvcCanvasHoldMs)
            canvas_reason(r, kCanvasHold, true, now);
        if (r.phase == SvcPhase::Kill && !r.stuck && now >= r.reap_by) {
            r.stuck = true;
            s.stopped = true;
            hub_failed(r.id, true);
            rev_++;
            s.why = "stuck";
            net_drop(r);
            fprintf(stderr, "funeos: svc: %s not reaped in 10 s, stopped\n", r.id.c_str());
        }
        if (r.phase == SvcPhase::Ready && !r.cv.sigstopped) {
            if (!r.ping_out && now >= r.ping_at) {
                r.ping_seq = ++r.seq;
                r.ping_out = true;
                r.pong_by = now + sp::pongTimeoutMs;
                r.ping_at = now + sp::pingMs;
                send(r, sp::msg::PING, (uint8_t)sp::flagWant, r.ping_seq, LinkWriter());
            } else if (r.ping_out && now >= r.ping_at) {
                r.ping_at = now + sp::pingMs;
            }
        }
        if ((r.phase == SvcPhase::Ready || r.phase == SvcPhase::Hello) && !s.needs &&
            (s.need_end < 0 || now - s.need_end >= o_.idle_ms))
            stop(r, "idle", sp::val::QUIT_REASON::idle, false, now);
        sample(r, now);
    }
    for (size_t i = 0; i < runs_.size();)
        if (runs_[i]->exited)
            finish(*runs_[i], now);
        else
            i++;
    for (const auto& e : hubs_)
        if (!early_.count(e.first))
            need(e.first, kNeedItem, e.second->wanting() > 0, now);
    for (auto& e : slots_)
        if (dl_on(e.first) || (e.second.needs & kNeedDownload))
            need(e.first, kNeedDownload, dl_want(e.first, e.second), now);
    mem_poll(now);
    std::string tp = card_ok() ? card_dir_ + "/svctracks.bin" : std::string();
    if (tp != tracks_path_ || (!tp.empty() && card_key_ != tracks_key_)) {
        tracks_path_ = tp;
        tracks_key_ = card_key_;
        Job j;
        j.kind = Job::TracksLoad;
        j.key = card_key_;
        j.text = tp;
        post(std::move(j));
        if (!hist_.empty())
            hist_rev_++;
        hist_.clear();
        if (!hist_ids_.empty() || !keep_paths_.empty())
            post_keep();
    }
    if (!want_paths_.empty() && !tracks_path_.empty()) {
        Job j;
        j.kind = Job::TracksGet;
        j.key = tracks_key_;
        j.paths.assign(want_paths_.begin(), want_paths_.end());
        want_paths_.clear();
        track_asks_ += (uint32_t)j.paths.size();
        post(std::move(j));
    }
    for (const std::string& id : events_.ids())
        need(id, kNeedEvents, events_want(id, now), now);
    for (auto& e : slots_)
        if ((e.second.needs & kNeedEvents) && !events_.count(e.first))
            need(e.first, kNeedEvents, false, now);
    for (auto& p : runs_)
        push_plays(*p);
    for (auto& p : runs_) {
        Run& r = *p;
        if (r.phase != SvcPhase::Ready || now < r.asks_by)
            continue;
        r.asks_by = INT64_MAX;
        for (const auto& a : r.track_asks)
            if (!a.second.done && a.second.tries < kSvcAskTries) {
                if (now >= a.second.at + o_.ask_ms)
                    slot(r.id).want_tracks.insert(a.first);
                else
                    r.asks_by = std::min(r.asks_by, a.second.at + o_.ask_ms);
            }
    }
    for (auto& p : runs_)
        if (p->phase == SvcPhase::Ready && !slot(p->id).want_tracks.empty())
            push_wants(*p);
    flush_events();
    retire(now);
    if (holding_ && !live_uids_.empty() && runs_.empty() && !sweeps_out_ && now >= held_check_at_) {
        held_check_at_ = now + kHeldRetryMs;
        for (const auto& e : live_uids_)
            sweep(e.first);
    }
    clear_step(now);
    page_poll(now);
    act_poll(now);
    fav_poll(now);
    login_poll(now);
    keys_poll(now);
    keys_txt_poll();
    art_poll(now);
    for (auto& p : runs_) {
        Run& r = *p;
        if (r.phase != SvcPhase::Ready)
            continue;
        Slot& rs = slot(r.id);
        if (!rs.page_out.empty() || !rs.login_out.empty() || !rs.fav_out.empty() ||
            (!rs.act_out.empty() && !r.act_seq) || rs.get == FavGet::Wait ||
            (rs.get == FavGet::Soft && r.gen > rs.fav_get.soft_run))
            push_wants(r);
    }
    if (!holding_ && !sweeps_out_ && verify_id_.empty() && enabled_ && (cleaned_ || !o_.verifier))
        start_next(now);
}

int64_t SvcManager::next_at(int64_t now) const
{
    if (!started_ || down_)
        return INT64_MAX;
    int64_t t = INT64_MAX;
    auto at = [&](int64_t x) { t = std::min(t, std::max(x, now)); };
    for (const auto& p : runs_) {
        const Run& r = *p;
        switch (r.phase) {
        case SvcPhase::Hello:
            at(r.hello_by);
            break;
        case SvcPhase::Ready:
            if (!r.cv.sigstopped)
                at(r.ping_out ? std::min(r.pong_by, r.ping_at) : r.ping_at);
            if (r.cv.map[0] && !r.cv.first && !r.cv.paused)
                at(r.cv.frame_by);
            if (r.cv.held >= 0 && !(r.cv.reasons & kCanvasHold))
                at(r.cv.held_at + kSvcCanvasHoldMs);
            if (r.asks_by != INT64_MAX)
                at(r.asks_by);
            for (const auto& a : r.page_asks)
                at(a.second.at + o_.page_ms);
            for (const auto& a : r.fav_sets)
                at(a.second.sent + o_.page_ms);
            if (r.act_seq)
                at(r.act.sent + o_.act_ms);
            if (r.get_seq)
                at(slots_.at(r.id).fav_get.sent + o_.page_ms);
            if (r.art.on)
                at(r.art.by);
            else if (!r.art_refused && slots_.count(r.id) && slots_.at(r.id).art_waiting)
                at(slots_.at(r.id).art_wait_by);
            else if (!r.art_refused && slots_.count(r.id)) {
                const Slot& s = slots_.at(r.id);
                for (const ArtWant& w : s.art_wants)
                    if (w.after > now)
                        at(w.after);
                if (r.art_room)
                    at(art_room_at_);
            }
            break;
        case SvcPhase::Quit:
            at(std::min(r.quit_by, now + 50));
            break;
        case SvcPhase::Kill:
            at(now + 50);
            break;
        default:
            break;
        }
        if (!r.sample_out && r.phase != SvcPhase::Kill)
            at(r.sample_at);
        if (r.hup && r.phase != SvcPhase::Kill && r.phase != SvcPhase::Quit)
            at(r.hup_by);
        auto it = slots_.find(r.id);
        if (it != slots_.end() && (r.phase == SvcPhase::Ready || r.phase == SvcPhase::Hello) && !it->second.needs &&
            it->second.need_end >= 0)
            at(it->second.need_end + o_.idle_ms);
        if (it != slots_.end() && r.phase == SvcPhase::Ready && !it->second.want_tracks.empty())
            at(now + 50);
    }
    if (!runs_.empty())
        at(mem_at_);
    if (!holding_ && !sweeps_out_ && verify_id_.empty() && enabled_ && (cleaned_ || !o_.verifier)) {
        bool full = runs_.size() >= kSvcRunsMax, wait = quitting();
        auto held = slots_.find(slot_for_);
        bool reserved = !slot_for_.empty() && held != slots_.end() && held->second.needs && !held->second.stopped &&
                        !held->second.refused && !held->second.forgetting && !held->second.clearing &&
                        !run_of(slot_for_) && !update_holds(slot_for_);
        for (const auto& e : slots_)
            if (e.second.needs && !e.second.stopped && !e.second.refused && !e.second.forgetting &&
                !e.second.clearing && !run_of(e.first) && !update_holds(e.first) &&
                (!reserved || e.first == slot_for_) && (!full || (!wait && victim(need_class(e.second.needs)))))
                at(e.second.retry_at);
    }
    for (const auto& e : pends_) {
        const Run* pr = run_of(e.first);
        if (e.second.due && !e.second.posted && pr && pr->m.kind != sp::val::KIND::canvas &&
            e.second.quit_gen != pr->gen)
            at(e.second.due_at + o_.update_deadline_ms);
    }
    for (const auto& e : slots_) {
        const Slot& s = e.second;
        if (s.clearing && s.wiped && !s.forgetting && s.clear_uid >= 0 && live_uids_.count(s.clear_uid))
            at(held_check_at_);
        for (const PageAsk& a : s.page_out) {
            at(a.at + o_.page_ms);
            if (!link_up_ && !a.local && radio_)
                at(a.at + o_.link_ms);
        }
        for (const FavAsk& a : s.fav_out)
            at(a.at + o_.page_ms);
        for (const ActAsk& a : s.act_out)
            at(a.at + o_.act_ms);
        if (s.login.status == SvcLoginStatus::Pending)
            at(s.login.expires_at);
        if (s.login.status == SvcLoginStatus::Starting)
            at(s.login_at + o_.ask_ms);
        if (s.keys.on && s.keys.result == SvcKeysResult::Wait) {
            const Run* kr = run_of(e.first);
            bool mine = kr && kr->phase == SvcPhase::Ready;
            if (s.keys.asked && !s.keys.confirmed) {
                if (s.keys.ask_by)
                    at(s.keys.ask_by);
            } else if (!mine) {
                at(s.keys.by);
            } else if (!s.keys.checked) {
                bool wait = !s.keys.card && !s.keys_known && (kr->feats >> sp::feature::heldKeys & 1);
                at(wait ? kr->ready_at + o_.ask_ms : now);
            }
            if (s.keys.until)
                at(s.keys.until);
        }
    }
    if (!retired_.empty())
        at(now + 50);
    if (holding_ && !live_uids_.empty() && runs_.empty() && !sweeps_out_)
        at(held_check_at_);
    if (events_.dirty())
        at(events_retry_at_);
    for (const std::string& id : events_.ids()) {
        const Run* er = run_of(id);
        int64_t e = events_.next_at(id, er ? er->gen : 0, now);
        if (e != INT64_MAX)
            at(e);
        auto sl = slots_.find(id);
        if (sl != slots_.end() && sl->second.play_force > now)
            at(sl->second.play_force);
    }
    return t;
}

bool SvcManager::post(Job j)
{
    if (down_)
        return false;
    if (j.kind == Job::StageBegin || j.kind == Job::StageData || j.kind == Job::StageEnd ||
        j.kind == Job::StageDrop) {
        {
            std::lock_guard<std::mutex> l(jmu_);
            sjobs_.push_back(std::move(j));
        }
        scv_.notify_one();
        return true;
    }
    if (j.kind == Job::Verify || j.kind == Job::HashClose || j.kind == Job::Scan || j.kind == Job::Install ||
        j.kind == Job::Remove || j.kind == Job::Check) {
        {
            std::lock_guard<std::mutex> l(jmu_);
            hjobs_.push_back(std::move(j));
        }
        hcv_.notify_one();
        return true;
    }
    {
        std::lock_guard<std::mutex> l(jmu_);
        if (j.kind == Job::TracksPut || j.kind == Job::TracksGet)
            for (auto it = jobs_.rbegin(); it != jobs_.rend() && it->kind != Job::TracksLoad &&
                                           it->kind != Job::CardClose;
                 ++it)
                if (it->kind == j.kind && it->key == j.key) {
                    it->views.insert(it->views.end(), std::make_move_iterator(j.views.begin()),
                                     std::make_move_iterator(j.views.end()));
                    it->paths.insert(it->paths.end(), j.paths.begin(), j.paths.end());
                    return true;
                }
        if (j.kind == Job::TracksKeep)
            for (auto it = jobs_.rbegin(); it != jobs_.rend() && it->kind != Job::TracksLoad &&
                                           it->kind != Job::CardClose;
                 ++it)
                if (it->kind == Job::TracksKeep) {
                    jobs_.erase(std::next(it).base());
                    break;
                }
        auto helper = [](Job::Kind k) {
            return k == Job::File || k == Job::Store || k == Job::Lyrics || k == Job::TracksPut;
        };
        size_t n = 0;
        for (const Job& q : jobs_)
            n += helper(q.kind);
        if (helper(j.kind) && j.kind != Job::TracksPut && n >= kSvcJobsMax)
            return false;
        n += helper(j.kind);
        jobs_.push_back(std::move(j));
        if (n > io_peak_) {
            static const char* const names[] = {"begin", "file",     "store",     "stat",     "cardclose", "end",
                                                "forget", "sweep",   "sample",    "verify",   "clean",     "list",
                                                "lyrics", "tracksload", "tracksget", "tracksput", "trackskeep",
                                                "events", "prefs",   "art",       "artload",  "artdrop",
                                                "artroom", "pending", "forgetstep", "keystxt", "keysdel", "hashclose",
                                                "scan", "install", "remove", "check", "storecopy", "storedrop",
                                                "storerestore", "stagebegin", "stagedata", "stageend", "stagedrop",
                                                "fault"};
            static_assert(sizeof names / sizeof names[0] == Job::Count, "a name for every job kind");
            io_peak_ = n;
            io_peak_kinds_.clear();
            for (const Job& q : jobs_)
                io_peak_kinds_ += std::string(io_peak_kinds_.empty() ? "" : " ") + names[q.kind];
        }
    }
    jcv_.notify_one();
    return true;
}

void SvcManager::flush_events(bool quit)
{
    if (!events_.dirty() || events_.path().empty() || (!quit && now_ < events_retry_at_))
        return;
    std::vector<uint8_t> b = events_.encode();
    events_.written();
    Job j;
    j.kind = Job::Events;
    j.text = events_.path();
    j.blob = std::move(b);
    post(std::move(j));
}

void SvcManager::run_fault(Run& r, SvcFault f, int64_t now)
{
    if (r.phase == SvcPhase::Kill)
        return;
    log_line(r, std::string("svc: ") + svc_fault_name(f) + " fault");
    if (++r.faults >= sp::faultStop)
        kill_run(r, svc_fault_name(f), true, now);
}

void SvcManager::take_done(int64_t now)
{
    drain(io_fd_);
    std::deque<Done> got;
    {
        std::lock_guard<std::mutex> l(jmu_);
        got.swap(done_);
    }
    for (Done& d : got) {
        Run* lr = d.gen ? run_gen(d.gen) : nullptr;
        bool live = lr && lr->phase != SvcPhase::Kill;
        switch (d.kind) {
        case Job::File:
        case Job::Store:
            if (!live) {
                if (d.reply.fd >= 0)
                    ::close(d.reply.fd);
                break;
            }
            if (d.reply.code)
                reply_error(*lr, d.type, d.seq, d.reply.code);
            else
                send(*lr, d.type, (uint8_t)sp::flagReply, d.seq, d.reply.body, d.reply.fd);
            break;
        case Job::Sample:
            if (live)
                judge(*lr, d, now);
            else if (lr)
                lr->sample_out = false;
            break;
        case Job::Sweep:
            sweeps_out_--;
            if (sweep_uids_.count(d.uid))
                sweep_uids_.erase(sweep_uids_.find(d.uid));
            if (d.live > 0)
                live_uids_[d.uid] = d.first;
            else
                live_uids_.erase(d.uid);
            if (d.live > 0)
                fprintf(stderr, "funeos: svc: uid %d still has %d processes after the sweep, first %d\n", d.uid, d.live,
                        (int)d.first);
            break;
        case Job::Stat:
            if (d.err || d.card) {
                art_free_ = d.free;
                art_free_err_ = d.err;
            }
            if (!live)
                break;
            if (d.written && lr->m.kind != sp::val::KIND::canvas)
                lr->quiet_since = now;
            if (d.err) {
                if (lr->phase != SvcPhase::Quit)
                    fprintf(stderr, "funeos: svc: %s stopped, card floor not checked, statvfs %s: %s\n",
                            lr->id.c_str(), d.text.c_str(), strerror(d.err));
                stop(*lr, "statvfs", sp::val::QUIT_REASON::fault, true, now);
            } else if (d.card && d.written && d.free + kFloorStop < ((uint64_t)lr->m.card_floor_mb << 20)) {
                stop(*lr, "floor", sp::val::QUIT_REASON::fault, true, now);
            }
            break;
        case Job::CardClose:
            close_done_++;
            break;
        case Job::HashClose:
            hclose_done_++;
            break;
        case Job::TracksGet: {
            if (!d.ok) {
                want_paths_.insert(d.paths.begin(), d.paths.end());
                break;
            }
            std::map<std::string, std::vector<TrackView>> by;
            for (TrackView& v : d.views)
                by[v.service].push_back(std::move(v));
            for (auto& e : by)
                if (o_.on_tracks)
                    o_.on_tracks(e.first, e.second);
            if (!by.empty())
                wake_main();
            std::map<std::string, std::vector<uint64_t>> ask;
            for (const std::string& p : d.paths) {
                std::string id;
                uint64_t key = 0;
                if (svc_track_key(p, id, key))
                    ask[id].push_back(key);
            }
            for (const auto& e : ask)
                track_info(e.first, e.second);
            break;
        }
        case Job::TracksKeep:
            if (!d.ok || d.key != tracks_key_)
                break;
            for (TrackView& v : d.views) {
                uint64_t id = svc_history_id(v.path);
                if (!hist_.count(id) && std::find(hist_ids_.begin(), hist_ids_.end(), id) != hist_ids_.end()) {
                    hist_[id] = std::move(v);
                    hist_rev_++;
                }
            }
            break;
        case Job::Lyrics:
            if (d.ok && o_.on_lyrics)
                o_.on_lyrics(d.id, d.key);
            break;
        case Job::Art: {
            Slot& s = slot(d.id);
            if (s.art_waiting && !s.art_wait.picture && s.art_wait.key() == d.ref)
                s.art_waiting = false;
            if (d.card) {
                art_free_ = d.free;
                art_free_err_ = d.err;
            }
            for (const std::string& n : d.paths) {
                auto f = s.art_dir == d.text ? s.art_files.find(n) : s.art_files.end();
                if (f == s.art_files.end())
                    continue;
                s.art_bytes -= std::min(s.art_bytes, f->second.size);
                s.art_files.erase(f);
            }
            if (d.ok && s.art_dir == d.text && !s.clearing) {
                ArtFile& f = s.art_files[d.name];
                s.art_bytes -= std::min(s.art_bytes, f.size);
                f.size = d.written;
                f.mtime = d.mtime;
                f.use = ++s.art_use;
                s.art_bytes += f.size;
                art_trim(d.id, s, d.name);
                if (o_.on_art)
                    o_.on_art(d.id, d.ref);
            } else {
                if (!d.why.empty() && s.art_dir == d.text && !s.clearing) {
                    s.art_failed[d.ref] = art_frame_ + 1;
                    if (d.ref.back() == '@')
                        art_miss(s, d.ref, now, kSvcLargeMissMs);
                }
                if (o_.on_art_end)
                    o_.on_art_end();
            }
            if (Run* ar = run_of(d.id))
                art_ask(*ar, now);
            break;
        }
        case Job::ArtLoad: {
            Slot& s = slot(d.id);
            if (d.card) {
                art_free_ = d.free;
                art_free_err_ = d.err;
            }
            if (d.gen != s.art_load || s.art_dir != d.text)
                break;
            s.art_files.clear();
            s.art_bytes = 0;
            for (const SvcArtListed& a : d.art) {
                ArtFile& f = s.art_files[a.name];
                f.size = a.size;
                f.mtime = a.mtime;
                f.use = (uint64_t)std::max<int64_t>(0, a.mtime);
                s.art_bytes += a.size;
            }
            s.art_use = 0;
            for (const auto& f : s.art_files)
                s.art_use = std::max(s.art_use, f.second.use);
            s.art_loaded = true;
            art_trim(d.id, s, "");
            std::vector<std::string> here;
            for (auto w = s.art_wants.begin(); w != s.art_wants.end();) {
                if (w->picture || !s.art_files.count(svc_art_name(w->ref, art_px(*w)))) {
                    ++w;
                    continue;
                }
                here.push_back(w->key());
                w = s.art_wants.erase(w);
            }
            for (const std::string& ref : here)
                if (o_.on_art)
                    o_.on_art(d.id, ref);
            if (!here.empty())
                wake_main();
            if (o_.on_art_end)
                o_.on_art_end();
            if (Run* ar = run_of(d.id))
                art_ask(*ar, now);
            break;
        }
        case Job::ArtRoom:
            art_room_at_ = now + o_.sample_ms;
            if (d.card) {
                art_free_ = d.free;
                art_free_err_ = d.err;
            }
            art_asks(now);
            break;
        case Job::Forget: {
            Slot& s = slot(d.id);
            if (d.prefs_gone)
                s.prefs_file = false;
            s.fault_bad = s.fault_bad && !d.fault_gone;
            if (d.live > 0)
                live_uids_[d.uid] = d.first;
            s.forget_ok = d.ok;
            s.forget_live = d.live > 0;
            if (d.text.empty()) {
                forget_end(d.id, false, now);
                break;
            }
            Job j;
            j.kind = Job::ForgetStep;
            j.id = d.id;
            j.card_dir = j.text = d.text;
            j.key = d.key;
            j.holds = d.holds;
            post(std::move(j));
            break;
        }
        case Job::ForgetStep: {
            Slot& s = slot(d.id);
            if (!s.forgetting)
                break;
            if (d.stopped) {
                forget_end(d.id, false, now);
                break;
            }
            s.forget_ok = s.forget_ok && d.ok;
            if (!d.more && d.step) {
                forget_end(d.id, s.forget_ok, now);
                break;
            }
            Job j;
            j.kind = Job::ForgetStep;
            j.id = d.id;
            j.card_dir = j.text = d.text;
            j.key = d.key;
            j.holds = d.holds;
            j.step = d.more ? d.step : 1;
            post(std::move(j));
            break;
        }
        case Job::KeysTxt: {
            Slot& s = slot(d.id);
            Slot::Txt& t = s.txt;
            t.busy = false;
            t.key = d.key;
            t.hash = d.hash;
            t.size = d.size;
            t.mtime = d.mtime;
            t.n = (int)d.kv.size();
            t.names.clear();
            for (const auto& f : d.kv)
                t.names.push_back(f.first);
            if (d.key != card_key_ || !card_ok() || d.why.empty()) {
                for (auto& f : d.kv)
                    svc_wipe(f.second);
                break;
            }
            if (d.why == "same") {
                keys_txt_del(d.id, s);
            } else if (d.why == "bad") {
                fprintf(stderr, "funeos: svc: %s.txt line %d not read\n", d.id.c_str(), d.line);
                keys_note(d.id, SvcKeysImport::Bad, d.line);
            } else {
                log_info("funeos: svc: %s.txt read, %d keys\n", d.id.c_str(), t.n);
                SvcKeysResult r = keys_set(d.id, kSvcCardSession, std::move(d.kv), now, now + o_.keys_card_ms);
                if (r == SvcKeysResult::Wait)
                    t.set = t.busy = true;
                else if (r == SvcKeysResult::Busy)
                    t.due = true;
                else if (r == SvcKeysResult::BadValue)
                    keys_txt_end(d.id, s, r);
            }
            break;
        }
        case Job::KeysDel: {
            slot(d.id).txt.busy = false;
            if (d.ok)
                log_info("funeos: svc: %s.txt removed\n", d.id.c_str());
            else
                fprintf(stderr, "funeos: svc: %s.txt not removed\n", d.id.c_str());
            break;
        }
        case Job::Pending: {
            Slot& s = slot(d.id);
            if (d.key != card_key_ || d.text != hex_of(s.dl_key) || d.gen != (uint32_t)s.starts || run_of(d.id))
                break;
            s.dl_pending = d.ok;
            s.dl_rdonly = d.rdonly;
            break;
        }
        case Job::List:
            if (o_.installs && d.epoch != o_.installs->epoch()) {
                post_list();
                break;
            }
            builtin_ = std::move(d.listed);
            listed_ = true;
            listing_.clear();
            floors_ = std::move(d.floors);
            offer_rels();
            rev_++;
            installed_ids_.clear();
            orders_.clear();
            if (o_.installs)
                for (const std::string& id : o_.installs->installed()) {
                    installed_ids_.insert(id);
                    orders_[id] = o_.installs->order(id);
                }
            for (const SvcListed& l : builtin_) {
                Slot& s = slot(l.id);
                std::vector<std::pair<std::string, std::string>>& p = s.prefs;
                auto known = [&](const std::pair<std::string, std::string>& e) {
                    for (const SvcSetting& st : l.manifest.settings)
                        if (st.key == e.first)
                            return std::find(st.choices.begin(), st.choices.end(), e.second) != st.choices.end();
                    return false;
                };
                if (l.why.empty() && (cleaned_ || !o_.installs)) {
                    p.erase(std::remove_if(p.begin(), p.end(), [&](const auto& e) { return !known(e); }), p.end());
                    if (s.prefs_due && prefs_ok(p)) {
                        s.prefs_due = false;
                        post_prefs(l.id, p, false);
                    }
                }
                std::string why = !l.why.empty() ? l.why : s.prefs_bad ? "prefs" : s.fault_bad ? "fault" : "";
                if (why.empty()) {
                    if (s.list_refused) {
                        s.refused = s.list_refused = false;
                        s.why.clear();
                    }
                    streams(l.id);
                    continue;
                }
                s.refused = s.list_refused = true;
                s.why = why;
                fprintf(stderr, "funeos: svc: %s not started, %s\n", l.id.c_str(), why.c_str());
            }
            if (cleaned_ || !o_.installs) {
                settled_ = true;
                drop_early(true);
            }
            break;
        case Job::Verify:
            verified(d, now);
            break;
        case Job::Clean:
            cleaned_ = true;
            if (o_.installs) {
                post_list();
            }
            if (o_.installs)
                for (const std::string& id : o_.installs->installed()) {
                    std::string base = o_.paths.dir + "/" + id;
                    struct stat st;
                    bool prev = lstat((base + ".store.prev").c_str(), &st) == 0;
                    bool store = lstat((base + ".store").c_str(), &st) == 0;
                    bool window = !o_.installs->previous(id).empty();
                    bool old = lstat((base + ".store.old").c_str(), &st) == 0 ||
                               lstat((base + ".format.old").c_str(), &st) == 0;
                    if (window)
                        windows_.insert(id);
                    Job x;
                    x.id = id;
                    if (old) {
                        x.kind = Job::StoreRestore;
                        x.all = true;
                        x.update = !window;
                        windows_.erase(id);
                        restoring_.insert(id);
                        post(std::move(x));
                    } else if (prev && store && window) {
                        copies_.insert(id);
                    } else if (prev) {
                        x.kind = Job::StoreDrop;
                        post(std::move(x));
                    }
                }
            break;
        case Job::Scan:
        case Job::Install:
        case Job::Remove:
        case Job::Check:
        case Job::StoreCopy:
        case Job::StoreDrop:
        case Job::StoreRestore:
        case Job::StageBegin:
        case Job::StageData:
        case Job::StageEnd:
        case Job::StageDrop:
            apps_done(d, now);
            break;
        case Job::Events:
            if (!d.ok) {
                events_.unwritten();
                events_retry_at_ = now + kSvcTracksSaveMs;
            }
            break;
        case Job::Prefs: {
            if (d.id.empty() || !d.ok)
                break;
            Slot& s = slot(d.id);
            if (!s.prefs_bad)
                break;
            s.prefs_bad = false;
            rev_++;
            log_info("funeos: svc: %s.prefs reset\n", d.id.c_str());
            if (s.why != "prefs")
                break;
            s.refused = s.list_refused = s.fault_bad;
            s.why = s.fault_bad ? "fault" : "";
            for (const SvcListed& l : builtin_)
                if (l.id == d.id && l.why.empty() && !s.fault_bad)
                    streams(d.id);
            break;
        }
        default:
            break;
        }
        svc_wipe(d.reply.body);
    }
}

void SvcManager::io_loop()
{
    prctl(PR_SET_NAME, "fd-svcio", 0, 0, 0);
    lower_priority(10, false);
    struct Sess {
        uint32_t gen = 0;
        std::string id, fpath, wcard;
        SvcBroker broker;
        SvcStore store;
        uint64_t floor = 0;
        uint32_t fwant = 0, fhave = 0;
        bool fok = true, wrote = false;
    } sess[kSvcRunsMax];
    sess[0].broker.set_other(&sess[1].broker);
    sess[1].broker.set_other(&sess[0].broker);
    auto live = [&](uint32_t g) {
        for (const auto& l : live_gen_)
            if (g && l.load() == g)
                return true;
        return false;
    };
    auto pid_of = [&](uint32_t g) {
        for (size_t i = 0; i < kSvcRunsMax; i++)
            if (g && live_gen_[i].load() == g)
                return live_pid_[i].load();
        return (pid_t)0;
    };
    auto find = [&](uint32_t g) -> Sess* {
        for (Sess& x : sess)
            if (g && x.gen == g)
                return &x;
        return nullptr;
    };
    auto writing = [&] {
        for (Sess& x : sess)
            if (x.wrote && live(x.gen))
                return true;
        return false;
    };
    auto publish = [&] {
        uint64_t b = 0;
        for (Sess& x : sess)
            b += x.broker.booked();
        booked_ = (uint32_t)std::min<uint64_t>((b + 0xffff) >> 16, UINT32_MAX);
    };
    SvcTracks tracks;
    auto tsave = std::chrono::steady_clock::now();
    auto saved = std::chrono::steady_clock::time_point();
    const auto gap = std::chrono::milliseconds(kSvcTracksSaveMs);
    auto ours = [&] { return io_card_.load() && io_key() == tracks.key() && !tracks.path().empty(); };
    auto save_tracks = [&] {
        if (tracks.dirty() && !tracks.save())
            fprintf(stderr, "funeos: svc: %s not written\n", tracks.path().c_str());
        saved = std::chrono::steady_clock::now();
        tsave = saved + gap;
        track_ram_ = tracks.ram();
        track_unwritten_ = tracks.unwritten();
        track_dirty_ = tracks.dirty();
    };
    auto next = std::chrono::steady_clock::now();
    while (true) {
        Job j;
        bool tick = false;
        {
            std::unique_lock<std::mutex> l(jmu_);
            auto ready = [&] { return quit_.load() || !jobs_.empty(); };
            bool stat = writing();
            if (stat || tracks.dirty())
                tick = !jcv_.wait_until(l, !stat ? tsave : tracks.dirty() ? std::min(next, tsave) : next, ready);
            else
                jcv_.wait(l, ready);
            if (!tick) {
                if (jobs_.empty())
                    break;
                j = std::move(jobs_.front());
                jobs_.pop_front();
            }
        }
        if (tick || std::chrono::steady_clock::now() >= next) {
            next = std::chrono::steady_clock::now() + std::chrono::milliseconds(o_.stat_ms);
            for (Sess& x : sess) {
                if (!x.wrote || !live(x.gen))
                    continue;
                Done s;
                s.kind = Job::Stat;
                s.gen = x.gen;
                pid_t p = pid_of(x.gen);
                std::string fds = p > 0 ? ops_->proc + "/" + std::to_string(p) + "/fd" : "";
                int e = 0;
                s.card = x.broker.stat(&s.written, &s.free, &e, fds);
                if (!s.card && io_card_.load()) {
                    e = ops_->free_bytes(x.wcard, s.free);
                    s.card = true;
                }
                if (e) {
                    s.card = false;
                    s.err = e;
                    s.text = x.wcard;
                }
                deliver(std::move(s));
            }
            publish();
            if (tick && tracks.dirty() && std::chrono::steady_clock::now() >= tsave) {
                if (ours())
                    save_tracks();
                else
                    tsave = std::chrono::steady_clock::now() + gap;
            }
            if (tick)
                continue;
        }
        Done d;
        d.kind = j.kind;
        d.gen = j.gen;
        d.type = j.type;
        d.seq = j.seq;
        d.id = j.id;
        d.key = j.key;
        d.text = j.text;
        d.holds = j.holds;
        bool dead = quit_.load() || !live(j.gen);
        for (Sess& c : sess)
            if (c.gen && !live(c.gen) && j.kind != Job::End) {
                c.broker.end();
                c.store.end();
                c.gen = 0;
            }
        Sess* x = find(j.gen);
        switch (j.kind) {
        case Job::Begin:
            x = nullptr;
            for (Sess& c : sess)
                if (!x && !live(c.gen))
                    x = &c;
            if (!x)
                break;
            x->broker.end();
            x->store.end();
            x->gen = j.gen;
            x->id = j.id;
            x->floor = j.floor;
            x->wrote = false;
            x->wcard.clear();
            x->fpath = o_.paths.dir + "/" + x->id + ".format";
            x->fwant = j.format;
            x->fok = read_format(x->fpath, x->fhave);
            next = std::chrono::steady_clock::now() + std::chrono::milliseconds(o_.stat_ms);
            if (!x->store.begin(j.store_dir, j.store_cap))
                fprintf(stderr, "funeos: svc: %s store %s not usable\n", x->id.c_str(), j.store_dir.c_str());
            break;
        case Job::File:
            if (dead || !x) {
                d.reply.code = sp::err::refused;
                break;
            }
            if (!io_card_.load()) {
                x->broker.end();
                d.reply.code = sp::err::held;
                break;
            }
            if (!x->broker.active())
                x->broker.begin(j.card_dir, x->id, x->floor, *ops_, o_.broker_ops);
            d.reply = x->broker.handle(j.type, j.body);
            if (x->broker.wrote()) {
                x->wrote = true;
                x->wcard = j.card_dir;
            }
            break;
        case Job::Store:
            if (dead || !x) {
                d.reply.code = sp::err::refused;
                break;
            }
            if (j.type == sp::msg::STORE_PUT && (!x->fok || x->fhave < x->fwant)) {
                if (!x->fok || !write_format(x->fpath, x->fwant)) {
                    fprintf(stderr, "funeos: svc: %s not written\n", x->fpath.c_str());
                    d.reply.code = sp::err::refused;
                    break;
                }
                x->fhave = x->fwant;
                x->fok = true;
            }
            d.reply = j.type == sp::msg::STORE_PUT   ? x->store.put(j.body)
                      : j.type == sp::msg::STORE_GET ? x->store.get(j.body)
                      : j.type == sp::msg::STORE_DEL ? x->store.del(j.body)
                                                     : x->store.clear();
            break;
        case Job::Sample:
            if (!dead)
                io_sample(j.uid, d, j.seed);
            break;
        case Job::Sweep:
            io_sweep(j.uid, d);
            break;
        case Job::CardClose:
            for (Sess& c : sess)
                c.broker.end();
            if (io_key() == tracks.key())
                save_tracks();
            break;
        case Job::TracksLoad:
            tracks.load(j.text, j.key);
            if (tracks.skipped())
                fprintf(stderr, "funeos: svc: %s: %u records not read\n", j.text.c_str(), tracks.skipped());
            track_ram_ = tracks.ram();
            track_dirty_ = tracks.dirty();
            break;
        case Job::TracksGet:
            d.ok = ours() && j.key == tracks.key();
            for (const std::string& p : j.paths) {
                TrackView v;
                if (d.ok && tracks.get(p, v))
                    d.views.push_back(std::move(v));
                else
                    d.paths.push_back(p);
            }
            track_reads_ = tracks.reads();
            track_ram_ = tracks.ram();
            break;
        case Job::TracksPut: {
            if (j.key != tracks.key())
                break;
            bool was = tracks.dirty();
            for (const TrackView& v : j.views)
                tracks.put(v);
            auto now = std::chrono::steady_clock::now();
            if (!was && tracks.dirty())
                tsave = now + gap;
            if (tracks.full() && ours()) {
                if (now - saved >= gap)
                    save_tracks();
                else
                    tsave = std::min(tsave, saved + gap);
            }
            track_ram_ = tracks.ram();
            track_unwritten_ = tracks.unwritten();
            track_dirty_ = tracks.dirty();
            track_puts_ += (uint32_t)j.views.size();
            break;
        }
        case Job::TracksKeep: {
            if (j.key != tracks.key())
                break;
            std::set<std::string> keep(j.paths.begin(), j.paths.end());
            tracks.keep(keep, j.ids);
            d.ok = ours();
            if (d.ok)
                d.views = tracks.history(j.want);
            track_reads_ = tracks.reads();
            break;
        }
        case Job::Lyrics:
            d.ok = !dead && io_card_.load() &&
                   svc_lyrics_put(j.card_dir, j.id, j.key, j.text, (int64_t)time(nullptr)) == LrcCode::Ok;
            d.text.clear();
            break;
        case Job::Art: {
            d.ref = j.ref;
            d.name = j.paths.empty() ? std::string() : j.paths[0];
            d.card = io_card_.load() && !quit_.load();
            d.err = d.card ? ops_->free_bytes(j.card_dir, d.free) : 0;
            uint64_t need = j.blob.size() + j.floor, room = d.free;
            for (const auto& o : j.art_old)
                room += o.second;
            bool trim = d.card && !d.name.empty() && room >= need;
            for (size_t i = 0; trim && !d.err && d.free < need && i < j.art_old.size() && io_card_.load(); i++) {
                const std::string& n = j.art_old[i].first;
                if (unlink(svc_art_path(j.card_dir, j.id, n).c_str()) != 0 && errno != ENOENT) {
                    int e = errno;
                    d.why = "write";
                    fprintf(stderr, "funeos: svc: %s art %s not removed: %s\n", j.id.c_str(), n.c_str(), strerror(e));
                    break;
                }
                d.paths.push_back(n);
                d.err = ops_->free_bytes(j.card_dir, d.free);
            }
            if (d.why.empty() && d.err) {
                d.why = "statvfs";
                fprintf(stderr, "funeos: svc: %s art %s not written, statvfs %s: %s\n", j.id.c_str(), d.name.c_str(),
                        j.card_dir.c_str(), strerror(d.err));
            } else if (d.why.empty() && d.card && !d.name.empty() && io_card_.load() && !quit_.load()) {
                if (d.free < need) {
                    d.why = "floor";
                    fprintf(stderr, "funeos: svc: %s art %s not written, %llu MiB free under the %llu MiB floor\n",
                            j.id.c_str(), d.name.c_str(), (unsigned long long)(d.free >> 20),
                            (unsigned long long)(j.floor >> 20));
                } else {
                    d.ok = svc_art_put(svc_art_path(j.card_dir, j.id, d.name), j.blob,
                                       o_.art_wall ? o_.art_wall() : (int64_t)time(nullptr), d.mtime);
                    int err = errno;
                    if (!d.ok) {
                        d.why = "write";
                        fprintf(stderr, "funeos: svc: %s art %s not written: %s\n", j.id.c_str(), d.name.c_str(),
                                strerror(err));
                    }
                }
            }
            d.written = j.blob.size();
            std::vector<uint8_t>().swap(j.blob);
            break;
        }
        case Job::ArtLoad:
        case Job::ArtRoom:
            if (io_card_.load() && !quit_.load()) {
                if (j.kind == Job::ArtLoad)
                    d.art = svc_art_list(j.card_dir, j.id);
                d.card = true;
                d.err = ops_->free_bytes(j.card_dir, d.free);
                if (d.err)
                    fprintf(stderr, "funeos: svc: %s covers not asked, statvfs %s: %s\n", j.id.c_str(),
                            j.card_dir.c_str(), strerror(d.err));
            }
            break;
        case Job::ArtDrop:
            if (io_card_.load() && !quit_.load())
                for (const std::string& n : j.paths)
                    unlink(svc_art_path(j.card_dir, j.id, n).c_str());
            break;
        case Job::Events:
            d.ok = write_atomic(j.text, j.blob.data(), j.blob.size(), j.text + ".tmp", 0600);
            if (!d.ok)
                fprintf(stderr, "funeos: svc: %s not written\n", j.text.c_str());
            break;
        case Job::Prefs:
            d.ok = write_atomic(j.text, j.blob.data(), j.blob.size(), "", 0600) && fsync_dir(dir_of(j.text));
            if (!d.ok)
                fprintf(stderr, "funeos: svc: %s not written\n", j.text.c_str());
            break;
        case Job::Fault:
            if (j.blob.empty())
                d.ok = (::unlink(j.text.c_str()) == 0 || errno == ENOENT) && fsync_dir(dir_of(j.text));
            else
                d.ok = write_atomic(j.text, j.blob.data(), j.blob.size(), "", 0600) && fsync_dir(dir_of(j.text));
            if (!d.ok)
                fprintf(stderr, "funeos: svc: %s not %s\n", j.text.c_str(), j.blob.empty() ? "removed" : "written");
            break;
        case Job::End:
            if (x) {
                x->broker.end();
                x->store.end();
                x->gen = 0;
            }
            break;
        case Job::Clean:
            if (!quit_.load())
                o_.verifier->clean();
            if (!quit_.load())
                apps_io(j, d);
            break;
        case Job::StoreCopy:
        case Job::StoreDrop:
        case Job::StoreRestore:
            apps_io(j, d);
            break;
        case Job::List:
            d.epoch = o_.installs ? o_.installs->epoch() : 0;
            if (!quit_.load())
                d.listed = o_.verifier->list();
            if (o_.installs && !quit_.load())
                d.floors = o_.installs->floor_versions(j.floor_keys);
            break;
        case Job::Forget: {
            if (j.uid >= 0) {
                Done sw;
                io_sweep(j.uid, sw);
                d.uid = j.uid;
                d.live = sw.live;
                d.first = sw.first;
            }
            bool store_gone = false;
            int dd = ::open(j.store_dir.c_str(), kDirFlags);
            if (dd >= 0) {
                store_gone = svc_remove_tree(dd, (j.id + ".store").c_str());
                store_gone = svc_remove_tree(dd, (j.id + ".store.clr").c_str()) && store_gone;
                store_gone = svc_remove_tree(dd, (j.id + ".format").c_str()) && store_gone;
                for (const char* x : {".store.prev", ".store.prev.part", ".store.old", ".format.prev", ".format.old"})
                    svc_remove_tree(dd, (j.id + x).c_str());
                d.prefs_gone = svc_remove_tree(dd, (j.id + ".prefs").c_str());
                d.fault_gone = svc_remove_tree(dd, (j.id + ".fault").c_str());
                store_gone = d.prefs_gone && d.fault_gone && store_gone;
                fsync(dd);
                ::close(dd);
            }
            d.ok = store_gone;
            d.text = j.card_dir;
            break;
        }
        case Job::ForgetStep: {
            d.step = j.step;
            if (quit_.load() || !io_card_.load() || io_key() != j.key || holds_.load() != j.holds) {
                d.stopped = true;
                break;
            }
            int cd = ::open((j.card_dir + (j.step ? "/svcsink" : "/svc")).c_str(), kDirFlags);
            if (cd < 0) {
                d.ok = errno == ENOENT;
                break;
            }
            SvcTreeStep st = svc_remove_step(o_.broker_ops ? *o_.broker_ops : svc_broker_ops(), cd, j.id, !j.step);
            ::close(cd);
            d.ok = st.ok;
            d.more = !st.done;
            break;
        }
        case Job::KeysTxt: {
            d.id = j.id;
            d.key = j.key;
            std::string buf;
            buf.reserve(kSvcKeysTxtMax + 1);
            struct stat st;
            if (!io_card_.load() || io_key() != j.key || !keys_read(j.card_dir + "/" + j.id + ".txt", buf, st)) {
                keys_wipe(buf);
                break;
            }
            d.hash = hash64(buf);
            d.size = (uint64_t)st.st_size;
            d.mtime = (int64_t)st.st_mtime;
            if (j.hash && d.hash == j.hash)
                d.why = "same";
            else
                d.why = svc_keys_txt(buf, j.paths, d.kv, d.line) ? "read" : "bad";
            keys_wipe(buf);
            break;
        }
        case Job::KeysDel: {
            d.id = j.id;
            std::string path = j.card_dir + "/" + j.id + ".txt", buf;
            buf.reserve(kSvcKeysTxtMax + 1);
            struct stat st;
            if (io_card_.load() && io_key() == j.key && keys_read(path, buf, st))
                d.ok = (uint64_t)st.st_size == j.size && (int64_t)st.st_mtime == j.mtime && hash64(buf) == j.hash &&
                       ::unlink(path.c_str()) == 0 && fsync_dir(j.card_dir);
            keys_wipe(buf);
            break;
        }
        case Job::Pending: {
            std::string path = j.card_dir + "/svc/" + j.id + "/k/" + j.text + "/pending";
            struct stat st;
            d.ok = io_card_.load() && io_key() == j.key && ::stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode);
            d.rdonly = io_card_.load() && ops_->read_only(j.card_dir);
            break;
        }
        default:
            break;
        }
        svc_wipe(j.body);
        publish();
        deliver(std::move(d));
    }
    if (ours())
        save_tracks();
    for (Sess& c : sess) {
        c.broker.end();
        c.store.end();
    }
    booked_ = 0;
}

void SvcManager::deliver(Done&& d)
{
    {
        std::lock_guard<std::mutex> l(jmu_);
        done_.push_back(std::move(d));
    }
    uint64_t one = 1;
    ssize_t w = write(io_fd_, &one, sizeof one);
    (void)w;
}

void SvcManager::hash_loop()
{
    prctl(PR_SET_NAME, "fd-svchash", 0, 0, 0);
    lower_priority(10, false);
    while (true) {
        Job j;
        {
            std::unique_lock<std::mutex> l(jmu_);
            hcv_.wait(l, [&] { return quit_.load() || !hjobs_.empty(); });
            if (hjobs_.empty())
                break;
            j = std::move(hjobs_.front());
            hjobs_.pop_front();
        }
        Done d;
        d.kind = j.kind;
        d.gen = j.gen;
        d.id = j.id;
        if (j.kind == Job::Verify) {
            SvcVerified v;
            d.epoch = o_.installs ? o_.installs->epoch() : 0;
            if (!quit_.load())
                d.ok = o_.verifier->open(j.id, v, d.why);
            if (d.ok && v.package && v.manifest.kind == sp::val::KIND::canvas) {
                SvcVerified h;
                std::string hw;
                if (o_.canvas_host.empty() || !o_.verifier->open(o_.canvas_host, h, hw) || h.package ||
                    h.manifest.kind != sp::val::KIND::canvas) {
                    if (h.fd >= 0)
                        ::close(h.fd);
                    ::close(v.fd);
                    v.fd = -1;
                    d.ok = false;
                    d.why = "host";
                } else {
                    d.payload = v.fd;
                    v.fd = h.fd;
                }
            }
            uint32_t have = 0;
            if (d.ok && (!read_format(o_.paths.dir + "/" + j.id + ".format", have) || have > v.manifest.store_format)) {
                ::close(v.fd);
                v.fd = -1;
                if (d.payload >= 0)
                    ::close(d.payload);
                d.payload = -1;
                d.ok = false;
                d.why = "store";
            }
            d.fd = v.fd;
            d.manifest = std::move(v.manifest);
        } else if (j.kind != Job::HashClose) {
            apps_hash(j, d);
        }
        deliver(std::move(d));
    }
}

void SvcManager::stage_loop()
{
    prctl(PR_SET_NAME, "fd-svcstage", 0, 0, 0);
    lower_priority(10, false);
    while (true) {
        Job j;
        {
            std::unique_lock<std::mutex> l(jmu_);
            scv_.wait(l, [&] { return quit_.load() || !sjobs_.empty(); });
            if (sjobs_.empty())
                break;
            j = std::move(sjobs_.front());
            sjobs_.pop_front();
        }
        Done d;
        d.kind = j.kind;
        d.gen = j.gen;
        d.id = j.id;
        stage_io(j, d);
        deliver(std::move(d));
    }
}

void SvcManager::stage_io(Job& j, Done& d)
{
    if (j.kind == Job::StageBegin) {
        uint64_t have = 0, free = 0;
        if (!io_card_.load() || io_key() != j.key) {
            d.stage = SvcStageErr::NoCard;
        } else if (int e = ops_->free_bytes(j.card_dir, free)) {
            fprintf(stderr, "funeos: svc: %s stage not opened, statvfs %s: %s\n", j.claim.id.c_str(),
                    j.card_dir.c_str(), strerror(e));
            d.stage = SvcStageErr::Io;
        } else {
            d.stage = stager_.begin(j.card_dir, SvcStage::Link, j.claim, free, kSvcBundleMax, have);
        }
        d.written = have;
        return;
    }
    if (j.kind == Job::StageData) {
        d.size = j.blob.size();
        d.stage = !io_card_.load() || io_key() != j.key ? SvcStageErr::NoCard
                                                        : stager_.write(j.size, j.blob.data(), j.blob.size());
        d.written = stager_.have();
        return;
    }
    if (j.kind == Job::StageEnd) {
        d.stage = stager_.end();
        d.written = stager_.have();
        stager_.close();
        return;
    }
    stager_.close();
    if (j.all && !j.card_dir.empty() && io_card_.load() && io_key() == j.key)
        SvcStager::drop(j.card_dir, SvcStage::Link);
}

void SvcManager::wake_writer()
{
    uint64_t one = 1;
    if (wake_ >= 0) {
        ssize_t w = write(wake_, &one, sizeof one);
        (void)w;
    }
}

void SvcManager::writer_loop()
{
    prctl(PR_SET_NAME, "fd-svc", 0, 0, 0);
    bool more = false;
    while (!quit_.load()) {
        std::vector<std::pair<std::shared_ptr<Pipes>, std::shared_ptr<RemoteHub>>> live;
        {
            std::lock_guard<std::mutex> l(wmu_);
            for (const auto& p : live_)
                live.push_back({p, p->hub});
        }
        std::vector<pollfd> pf{{wake_, POLLIN, 0}};
        for (const auto& p : live) {
            short ev = p.first->data_hup.load() || p.first->data_stop.load() ? 0 : POLLIN;
            if (p.first->data->want_write())
                ev |= POLLOUT;
            pf.push_back({ev ? p.first->data->fd() : -1, ev, 0});
            pf.push_back({p.first->ctl->want_write() ? p.first->ctl->fd() : -1, POLLOUT, 0});
        }
        int n = ::poll(pf.data(), (nfds_t)pf.size(), more ? 0 : live.empty() ? -1 : 1000);
        if (n < 0 && errno != EINTR)
            usleep(10000);
        drain(wake_);
        more = false;
        int64_t now = clock_ms(CLOCK_MONOTONIC);
        for (size_t i = 0; i < live.size(); i++) {
            Pipes& p = *live[i].first;
            RemoteHub* hub = live[i].second.get();
            short re = pf[1 + 2 * i].revents;
            if ((re & (POLLIN | POLLHUP | POLLERR)) && !p.data_hup.load() && !p.data_stop.load()) {
                SvcBudget b;
                std::vector<SvcMessage> msgs;
                SvcRead r = p.data->read(now, b, msgs);
                bool art = false;
                for (SvcMessage& m : msgs) {
                    if (m.frame.type == sp::msg::ART_DATA) {
                        std::lock_guard<std::mutex> l(p.art_mu);
                        p.art_in.push_back(std::move(m));
                        art = true;
                        continue;
                    }
                    if (!svc_stream_msg(m.frame.type) || !hub || hub->handle(m, now, &p) != SvcFault::None)
                        p.stream_faults++;
                    svc_wipe(m.frame.body);
                    svc_wipe(m.body);
                }
                if (art)
                    wake_main();
                more = more || b.packets <= 0 || b.bytes == 0;
                if (r.hup)
                    p.data_hup = true;
                if (r.stop)
                    p.data_stop = (int)r.why + 1;
                if (r.hup || r.stop || p.stream_faults.load() >= sp::faultStop)
                    wake_main();
            }
            if (hub)
                hub->tick();
            for (SvcChannel* c : {p.ctl.get(), p.data.get()})
                if (c->want_write() && !c->flush()) {
                    p.broken = true;
                    wake_main();
                }
        }
    }
}

void SvcManager::post_list()
{
    Job l;
    l.kind = Job::List;
    for (const SvcOffer& o : offers_) {
        std::pair<std::string, uint8_t> k{o.id, o.major};
        if (std::find(l.floor_keys.begin(), l.floor_keys.end(), k) == l.floor_keys.end())
            l.floor_keys.push_back(std::move(k));
    }
    post(std::move(l));
}

void SvcManager::offer_rels()
{
    for (SvcOffer& o : offers_) {
        const SvcManifest* m = manifest(o.id);
        auto f = floors_.find({o.id, o.major});
        bool low = o.floor || (f != floors_.end() && o.version < f->second);
        o.rel = low                     ? SvcOfferRel::NotNewer
                : !m                    ? SvcOfferRel::New
                : o.version > m->version ? SvcOfferRel::Newer
                                         : SvcOfferRel::NotNewer;
    }
}

const SvcManifest* SvcManager::manifest(const std::string& id) const
{
    auto it = slots_.find(id);
    if (it != slots_.end() && it->second.seen_on)
        return &it->second.seen;
    for (const SvcListed& l : builtin_)
        if (l.id == id && !l.manifest.id.empty())
            return &l.manifest;
    return nullptr;
}

uint32_t SvcManager::page_get(const std::string& id, const std::string& node, uint32_t offset, uint16_t count,
                              int64_t now, bool local)
{
    return node.size() > 128 ? 0 : page_ask(id, false, node, offset, count, now, local);
}

uint32_t SvcManager::search(const std::string& id, const std::string& query, uint32_t offset, uint16_t count,
                            int64_t now)
{
    return query.empty() || query.size() > 256 ? 0 : page_ask(id, true, query, offset, count, now);
}

uint32_t SvcManager::page_ask(const std::string& id, bool search, const std::string& text, uint32_t offset,
                              uint16_t count, int64_t now, bool local)
{
    if (!started_ || down_ || !svc_id_ok(id))
        return 0;
    PageAsk a;
    a.ask = ++page_seq_ ? page_seq_ : ++page_seq_;
    a.search = search;
    a.local = local;
    a.text = text;
    a.offset = offset;
    a.count = (uint16_t)std::clamp<int>(count, 1, (int)sp::pageMax);
    a.at = now;
    Slot& s = slot(id);
    const SvcManifest* m = manifest(id);
    SvcPageErr e = SvcPageErr::None;
    if (!enabled_ || s.clearing || s.stopped || s.refused)
        e = SvcPageErr::Refused;
    else if (m && m->needs_card && !card_ok())
        e = SvcPageErr::NoCard;
    else if (!link_up_ && !local && !radio_)
        e = SvcPageErr::NoNetwork;
    if (e != SvcPageErr::None) {
        page_answer(id, a, e);
        return a.ask;
    }
    s.page_out.push_back(a);
    need(id, kNeedBrowse, true, now);
    if (Run* r = run_of(id))
        push_wants(*r);
    return a.ask;
}

void SvcManager::page_answer(const std::string& id, const PageAsk& a, SvcPageErr e)
{
    SvcPageReply r;
    r.id = id;
    r.ask = a.ask;
    r.offset = a.offset;
    r.err = e;
    pages_.push_back(std::move(r));
}

std::vector<SvcPageReply> SvcManager::take_pages()
{
    std::vector<SvcPageReply> out;
    out.swap(pages_);
    return out;
}

void SvcManager::pages_gone(const std::string& id, int64_t now)
{
    auto it = slots_.find(id);
    if (it == slots_.end())
        return;
    std::deque<PageAsk>& q = it->second.page_out;
    q.erase(std::remove_if(q.begin(), q.end(), [](const PageAsk& a) { return !a.local; }), q.end());
    page_done(id, now);
}

void SvcManager::page_done(const std::string& id, int64_t now)
{
    Slot& s = slot(id);
    const Run* r = run_of(id);
    if (s.page_out.empty() && s.act_out.empty() && (!r || (r->page_asks.empty() && !r->act_seq)))
        need(id, kNeedBrowse, false, now);
}

void SvcManager::page_poll(int64_t now)
{
    for (auto& p : runs_) {
        Run& r = *p;
        if (r.phase != SvcPhase::Ready)
            continue;
        bool late = false;
        for (auto it = r.page_asks.begin(); it != r.page_asks.end();) {
            if (now >= it->second.at + o_.page_ms) {
                page_answer(r.id, it->second, SvcPageErr::Refused);
                it = r.page_asks.erase(it);
                late = true;
            } else {
                ++it;
            }
        }
        if (late)
            page_done(r.id, now);
    }
    for (auto& e : slots_) {
        Slot& s = e.second;
        if (s.page_out.empty())
            continue;
        const SvcManifest* m = manifest(e.first);
        SvcPageErr held = !enabled_ || s.clearing || s.stopped || s.refused ? SvcPageErr::Refused
                          : m && m->needs_card && !card_ok()                ? SvcPageErr::NoCard
                          : !link_up_                                       ? SvcPageErr::NoNetwork
                                                                            : SvcPageErr::None;
        bool done = false;
        for (auto it = s.page_out.begin(); it != s.page_out.end();) {
            bool wait = it->local || (radio_ && now < it->at + o_.link_ms);
            SvcPageErr x = held == SvcPageErr::NoNetwork && wait ? SvcPageErr::None : held;
            if (x == SvcPageErr::None && now >= it->at + o_.page_ms)
                x = SvcPageErr::Refused;
            if (x == SvcPageErr::None) {
                ++it;
                continue;
            }
            page_answer(e.first, *it, x);
            it = s.page_out.erase(it);
            done = true;
        }
        if (done)
            page_done(e.first, now);
    }
}

void SvcManager::push_pages(Run& r)
{
    if (r.phase != SvcPhase::Ready)
        return;
    std::string id = r.id;
    Slot& s = slot(id);
    for (size_t i = 0; i < s.page_out.size() && r.pipes->ctl->queued() < (size_t)sp::queueBytes / 2;) {
        if (!link_up_ && !s.page_out[i].local) {
            i++;
            continue;
        }
        PageAsk a = s.page_out[i];
        s.page_out.erase(s.page_out.begin() + (std::ptrdiff_t)i);
        LinkWriter w;
        if (a.search)
            w.str(sp::tag::SEARCH::query, a.text).u32(sp::tag::SEARCH::offset, a.offset).u16(sp::tag::SEARCH::count, a.count);
        else
            w.str(sp::tag::PAGE_GET::node, a.text)
                .u32(sp::tag::PAGE_GET::offset, a.offset)
                .u16(sp::tag::PAGE_GET::count, a.count);
        uint16_t q = ++r.seq;
        r.page_asks[q] = a;
        send(r, a.search ? sp::msg::SEARCH : sp::msg::PAGE_GET, (uint8_t)sp::flagWant, q, w);
        if (r.phase != SvcPhase::Ready)
            return;
    }
    while (!s.login_out.empty()) {
        uint8_t t = s.login_out.front();
        s.login_out.pop_front();
        if (t == kLoginStart && s.login_phone && !(r.feats >> sp::feature::loginRedirect & 1)) {
            s.login = SvcLogin();
            s.login.status = SvcLoginStatus::Failed;
            rev_++;
        } else if (t == kLoginStart && s.signed_in == 1) {
            s.login = SvcLogin();
            s.login.status = SvcLoginStatus::Failed;
            s.login.reason = "signed in";
            rev_++;
        } else if (t == kLoginStart) {
            LinkWriter w;
            w.u8(sp::tag::LOGIN_START::kind, s.login_phone ? sp::val::LOGIN_KIND::pkce : sp::val::LOGIN_KIND::deviceCode);
            send(r, sp::msg::LOGIN_START, 0, ++r.seq, w);
        } else if (t == kLoginRedirect) {
            if (r.feats >> sp::feature::loginRedirect & 1) {
                LinkWriter w;
                w.str(sp::tag::LOGIN_REDIRECT::url, s.login_url);
                send(r, sp::msg::LOGIN_REDIRECT, 0, ++r.seq, w);
                svc_wipe(w);
            }
            svc_wipe(s.login_url);
        } else if (t == kLoginOut && logout_gated(id) && (s.logout_key != card_key_ || !card_ok())) {
            bool swap = s.logout_key != card_key_;
            notes_.push_back(SvcNote{id, SvcLogout::Dropped, swap});
            log_info("funeos: svc: %s sign out dropped, %s\n", id.c_str(), swap ? "the card changed" : "no card");
            logout_done(s, SvcLogoutEnd::Dropped);
        } else {
            send(r, t == kLoginCancel ? sp::msg::LOGIN_CANCEL : sp::msg::LOGOUT, 0, ++r.seq, LinkWriter());
            if (t == kLoginCancel) {
                s.login_cancels++;
            } else {
                s.logout_sent = true;
                s.logout_early = false;
                if (!s.logging_out) {
                    s.logging_out = true;
                    s.logout_gen++;
                    s.logout_end = SvcLogoutEnd::Wait;
                }
                rev_++;
            }
        }
        if (r.phase != SvcPhase::Ready)
            return;
    }
    if (s.login.status != SvcLoginStatus::Starting && s.login.status != SvcLoginStatus::Pending)
        need(id, kNeedLogin, false, now_);
}

bool SvcManager::page_reply(Run& r, const SvcMessage& m, int64_t now)
{
    bool err = m.frame.flags & sp::flagError;
    if (m.frame.type != sp::msg::PAGE && !err)
        return false;
    auto a = r.page_asks.find(m.frame.seq);
    if (a == r.page_asks.end() || (m.frame.type != sp::msg::PAGE && a->second.search != (m.frame.type == sp::msg::SEARCH)))
        return false;
    PageAsk k = a->second;
    std::string id = r.id;
    if (err) {
        uint64_t code = m.body.u("code");
        r.page_asks.erase(a);
        page_answer(id, k,
                    code == sp::err::noCard || code == sp::err::held ? SvcPageErr::NoCard
                    : code == sp::err::noNetwork                     ? SvcPageErr::NoNetwork
                                                                     : SvcPageErr::Refused);
        page_done(id, now);
        return true;
    }
    SvcPageReply out;
    out.id = id;
    out.ask = k.ask;
    if (!svc_page_parse(m.body, k.search, k.text, k.offset, k.count, out)) {
        run_fault(r, SvcFault::Value, now);
        return false;
    }
    r.page_asks.erase(a);
    pages_.push_back(std::move(out));
    page_done(id, now);
    return true;
}

SvcFavErr SvcManager::fav_refusal(const std::string& id, const Slot& s) const
{
    const SvcManifest* m = manifest(id);
    if (!enabled_ || s.clearing || s.stopped || s.refused || !m || !m->can(sp::val::CAP::favorites) ||
        helper_lacks(id, sp::feature::favoriteKeys))
        return SvcFavErr::Refused;
    return SvcFavErr::None;
}

uint32_t SvcManager::favorite_get(const std::string& id, const std::vector<uint64_t>& keys, int64_t now)
{
    if (!started_ || down_ || !svc_id_ok(id) || keys.empty() || keys.size() > (size_t)sp::pageMax)
        return 0;
    FavAsk a;
    a.ask = ++fav_seq_ ? fav_seq_ : ++fav_seq_;
    a.keys = keys;
    a.at = now;
    Slot& s = slot(id);
    SvcFavErr e = fav_refusal(id, s);
    if (e != SvcFavErr::None) {
        fav_answer(id, a, e);
        return a.ask;
    }
    if (s.get != FavGet::None)
        fav_answer(id, s.fav_get, SvcFavErr::Replaced);
    Run* r = run_of(id);
    if (r)
        r->get_seq = 0;
    s.fav_get = a;
    s.get = FavGet::Wait;
    if (r)
        push_wants(*r);
    return a.ask;
}

uint32_t SvcManager::favorite_set(const std::string& id, uint64_t key, bool on, int64_t now)
{
    if (!started_ || down_ || !svc_id_ok(id))
        return 0;
    FavAsk a;
    a.ask = ++fav_seq_ ? fav_seq_ : ++fav_seq_;
    a.set = true;
    a.on = on;
    a.keys = {key};
    a.at = now;
    Slot& s = slot(id);
    const SvcManifest* m = manifest(id);
    SvcFavErr e = fav_refusal(id, s);
    if (e == SvcFavErr::None && m->needs_card && !card_ok())
        e = SvcFavErr::NoCard;
    else if (e == SvcFavErr::None && !link_up_)
        e = SvcFavErr::NoNetwork;
    if (e != SvcFavErr::None) {
        fav_answer(id, a, e);
        return a.ask;
    }
    s.fav_out.push_back(a);
    need(id, kNeedFavorite, true, now);
    if (Run* r = run_of(id))
        push_wants(*r);
    return a.ask;
}

std::vector<SvcReport> SvcManager::take_reports()
{
    std::vector<SvcReport> out;
    std::lock_guard<std::mutex> l(report_mu_);
    out.swap(reports_);
    return out;
}

std::vector<SvcFavReply> SvcManager::take_favs()
{
    std::vector<SvcFavReply> out;
    out.swap(favs_);
    return out;
}

void SvcManager::fav_answer(const std::string& id, const FavAsk& a, SvcFavErr e)
{
    SvcFavReply r;
    r.id = id;
    r.ask = a.ask;
    r.get = !a.set;
    r.err = e;
    favs_.push_back(std::move(r));
}

void SvcManager::fav_done(const std::string& id, int64_t now)
{
    Slot& s = slot(id);
    const Run* r = run_of(id);
    need(id, kNeedFavorite, !s.fav_out.empty() || (r && !r->fav_sets.empty()), now);
}

void SvcManager::fav_soft(const std::string& id, Slot& s, SvcFavErr e, uint32_t run)
{
    if (s.fav_get.resends >= 2) {
        s.get = FavGet::None;
        fav_answer(id, s.fav_get, e);
        return;
    }
    s.get = FavGet::Soft;
    s.fav_get.soft_run = run;
}

void SvcManager::fav_drop(const std::string& id, Slot& s, SvcFavErr e)
{
    for (const FavAsk& a : s.fav_out)
        fav_answer(id, a, e);
    s.fav_out.clear();
    if (s.get == FavGet::Wait || s.get == FavGet::Soft) {
        s.get = FavGet::None;
        fav_answer(id, s.fav_get, e);
    }
}

void SvcManager::fav_poll(int64_t now)
{
    for (auto& p : runs_) {
        Run& r = *p;
        if (r.phase != SvcPhase::Ready)
            continue;
        Slot& s = slot(r.id);
        bool late = false;
        for (auto it = r.fav_sets.begin(); it != r.fav_sets.end();) {
            if (now >= it->second.sent + o_.page_ms) {
                fav_answer(r.id, it->second, SvcFavErr::Timeout);
                it = r.fav_sets.erase(it);
                late = true;
            } else {
                ++it;
            }
        }
        if (late)
            fav_done(r.id, now);
        if (r.get_seq && s.get == FavGet::Flight && now >= s.fav_get.sent + o_.page_ms) {
            r.get_seq = 0;
            fav_soft(r.id, s, SvcFavErr::Timeout, r.gen);
        }
    }
    for (auto& e : slots_) {
        Slot& s = e.second;
        if (s.fav_out.empty() && s.get != FavGet::Wait && s.get != FavGet::Soft)
            continue;
        const SvcManifest* m = manifest(e.first);
        bool refused = !enabled_ || s.clearing || s.stopped || s.refused;
        SvcFavErr held = refused                         ? SvcFavErr::Refused
                         : m && m->needs_card && !card_ok() ? SvcFavErr::NoCard
                         : !link_up_                        ? SvcFavErr::NoNetwork
                                                            : SvcFavErr::None;
        bool done = false;
        for (auto it = s.fav_out.begin(); it != s.fav_out.end();) {
            SvcFavErr x = held;
            if (x == SvcFavErr::None && now >= it->at + o_.page_ms)
                x = SvcFavErr::Timeout;
            if (x == SvcFavErr::None) {
                ++it;
                continue;
            }
            fav_answer(e.first, *it, x);
            it = s.fav_out.erase(it);
            done = true;
        }
        if (refused && (s.get == FavGet::Wait || s.get == FavGet::Soft)) {
            s.get = FavGet::None;
            fav_answer(e.first, s.fav_get, SvcFavErr::Refused);
        }
        if (done)
            fav_done(e.first, now);
    }
}

void SvcManager::push_favs(Run& r)
{
    if (r.phase != SvcPhase::Ready)
        return;
    std::string id = r.id;
    Slot& s = slot(id);
    bool keyed = r.feats >> sp::feature::favoriteKeys & 1;
    if (s.get == FavGet::Soft && r.gen > s.fav_get.soft_run) {
        s.fav_get.resends++;
        s.get = FavGet::Wait;
    }
    if (s.get == FavGet::Wait && !keyed) {
        s.get = FavGet::None;
        fav_answer(id, s.fav_get, SvcFavErr::Refused);
    } else if (s.get == FavGet::Wait) {
        LinkWriter w;
        for (uint64_t k : s.fav_get.keys)
            w.u64(sp::tag::FAVORITE_GET::key, k);
        uint16_t q = ++r.seq;
        r.get_seq = q;
        s.fav_get.sent = now_;
        s.get = FavGet::Flight;
        send(r, sp::msg::FAVORITE_GET, (uint8_t)sp::flagWant, q, w);
        if (r.phase != SvcPhase::Ready)
            return;
    }
    bool sent = false;
    while (!s.fav_out.empty() && r.pipes->ctl->queued() < (size_t)sp::queueBytes / 2) {
        FavAsk a = s.fav_out.front();
        s.fav_out.pop_front();
        sent = true;
        if (!keyed) {
            fav_answer(id, a, SvcFavErr::Refused);
            continue;
        }
        LinkWriter w;
        w.u64(sp::tag::ACTION::key, a.keys[0])
            .u8(sp::tag::ACTION::verb, a.on ? sp::val::VERB::favorite : sp::val::VERB::unfavorite);
        uint16_t q = ++r.seq;
        a.sent = now_;
        r.fav_sets[q] = a;
        send(r, sp::msg::ACTION, (uint8_t)sp::flagWant, q, w);
        if (r.phase != SvcPhase::Ready)
            return;
    }
    if (sent)
        fav_done(id, now_);
}

void SvcManager::fav_reply(Run& r, const SvcMessage& m, int64_t now)
{
    if (!(m.frame.flags & (sp::flagReply | sp::flagError)))
        return;
    bool err = m.frame.flags & sp::flagError;
    uint64_t code = m.body.u("code");
    SvcFavErr e = code == sp::err::noCard || code == sp::err::held ? SvcFavErr::NoCard
                  : code == sp::err::noNetwork                     ? SvcFavErr::NoNetwork
                  : code == sp::err::signedOut                     ? SvcFavErr::SignedOut
                                                                   : SvcFavErr::Refused;
    std::string id = r.id;
    Slot& s = slot(id);
    SvcFavReply out;
    out.id = id;
    if (m.frame.type == sp::msg::FAVORITE_GET) {
        if (!r.get_seq || m.frame.seq != r.get_seq || s.get != FavGet::Flight)
            return;
        r.get_seq = 0;
        if (err && (code == sp::err::noNetwork || code == sp::err::busy)) {
            fav_soft(id, s, e, r.gen);
            return;
        }
        s.get = FavGet::None;
        out.ask = s.fav_get.ask;
        out.get = true;
        out.err = err ? e : SvcFavErr::None;
        const std::vector<uint64_t>& keys = s.fav_get.keys;
        auto asked = [&](uint64_t k) { return std::find(keys.begin(), keys.end(), k) != keys.end(); };
        for (const LinkField* f : m.body.all("on"))
            if (!err && asked(f->u))
                out.on.push_back(f->u);
        for (const LinkField* f : m.body.all("off"))
            if (!err && asked(f->u))
                out.off.push_back(f->u);
        favs_.push_back(std::move(out));
        return;
    }
    auto a = r.fav_sets.find(m.frame.seq);
    if (a == r.fav_sets.end())
        return;
    out.ask = a->second.ask;
    r.fav_sets.erase(a);
    out.err = err ? e : SvcFavErr::None;
    for (const LinkField* f : m.body.all("changed"))
        if (!err)
            out.changed.push_back(f->s);
    favs_.push_back(std::move(out));
    fav_done(id, now);
}

uint32_t SvcManager::action(const std::string& id, const std::string& node, uint64_t key, uint8_t verb, int64_t now)
{
    if (!started_ || down_ || !svc_id_ok(id) || node.size() > 128 ||
        (verb != sp::val::VERB::download && verb != sp::val::VERB::remove))
        return 0;
    ActAsk a;
    a.ask = ++act_seq_ ? act_seq_ : ++act_seq_;
    a.node = node;
    a.key = key;
    a.verb = verb;
    a.at = now;
    Slot& s = slot(id);
    const SvcManifest* m = manifest(id);
    SvcActErr e = SvcActErr::None;
    if (!enabled_ || s.clearing || s.stopped || s.refused || !m || !m->can(sp::val::CAP::download) ||
        s.act_out.size() >= kSvcActsQueued)
        e = SvcActErr::Refused;
    else if (m->needs_card && !card_ok())
        e = SvcActErr::NoCard;
    if (e != SvcActErr::None) {
        act_answer(id, a, e);
        return a.ask;
    }
    uint32_t ask = a.ask;
    s.act_out.push_back(std::move(a));
    need(id, kNeedBrowse, true, now);
    if (Run* r = run_of(id))
        push_wants(*r);
    return ask;
}

void SvcManager::act_answer(const std::string& id, const ActAsk& a, SvcActErr e)
{
    SvcActReply r;
    r.id = id;
    r.ask = a.ask;
    r.verb = a.verb;
    r.err = e;
    acts_.push_back(std::move(r));
}

std::vector<SvcActReply> SvcManager::take_acts()
{
    std::vector<SvcActReply> out;
    out.swap(acts_);
    return out;
}

std::vector<SvcRefresh> SvcManager::take_refresh()
{
    std::vector<SvcRefresh> out;
    out.swap(refresh_);
    return out;
}

std::vector<SvcNote> SvcManager::take_notes()
{
    std::vector<SvcNote> out;
    out.swap(notes_);
    return out;
}

void SvcManager::act_poll(int64_t now)
{
    for (auto& p : runs_) {
        Run& r = *p;
        if (r.phase == SvcPhase::Ready && r.act_seq && now >= r.act.sent + o_.act_ms) {
            act_answer(r.id, r.act, SvcActErr::Refused);
            r.act_seq = 0;
            page_done(r.id, now);
        }
    }
    for (auto& e : slots_) {
        Slot& s = e.second;
        if (s.act_out.empty())
            continue;
        const SvcManifest* m = manifest(e.first);
        SvcActErr held = !enabled_ || s.clearing || s.stopped || s.refused || !m ? SvcActErr::Refused
                         : m->needs_card && !card_ok()                         ? SvcActErr::NoCard
                                                                               : SvcActErr::None;
        bool done = false;
        for (auto it = s.act_out.begin(); it != s.act_out.end();) {
            SvcActErr x = held;
            if (x == SvcActErr::None && now >= it->at + o_.act_ms)
                x = SvcActErr::Refused;
            if (x == SvcActErr::None) {
                ++it;
                continue;
            }
            act_answer(e.first, *it, x);
            it = s.act_out.erase(it);
            done = true;
        }
        if (done)
            page_done(e.first, now);
    }
}

void SvcManager::push_acts(Run& r)
{
    if (r.phase != SvcPhase::Ready)
        return;
    Slot& s = slot(r.id);
    if (r.act_seq || s.act_out.empty())
        return;
    ActAsk a = s.act_out.front();
    s.act_out.pop_front();
    LinkWriter w;
    if (!a.node.empty())
        w.str(sp::tag::ACTION::node, a.node);
    w.u64(sp::tag::ACTION::key, a.key).u8(sp::tag::ACTION::verb, a.verb);
    if (!++r.seq)
        ++r.seq;
    uint16_t q = r.seq;
    a.sent = now_;
    r.act = a;
    r.act_seq = q;
    send(r, sp::msg::ACTION, (uint8_t)sp::flagWant, q, w);
}

void SvcManager::act_reply(Run& r, const SvcMessage& m, int64_t now)
{
    bool err = m.frame.flags & sp::flagError;
    uint64_t code = m.body.u("code");
    SvcActReply out;
    out.id = r.id;
    out.ask = r.act.ask;
    out.verb = r.act.verb;
    out.err = !err                                           ? SvcActErr::None
              : code == sp::err::signedOut                   ? SvcActErr::SignedOut
              : code == sp::err::noCard || code == sp::err::held ? SvcActErr::NoCard
              : code == sp::err::noSpace                     ? SvcActErr::NoSpace
              : code == sp::err::full                        ? SvcActErr::Full
                                                             : SvcActErr::Refused;
    for (const LinkField* f : m.body.all("changed"))
        if (!err)
            out.changed.push_back(f->s);
    r.act_seq = 0;
    acts_.push_back(std::move(out));
    page_done(r.id, now);
}

const std::string& SvcManager::dl_key(const std::string& id) const
{
    static const std::string none;
    auto it = slots_.find(id);
    return it == slots_.end() ? none : it->second.dl_key;
}

bool SvcManager::dl_on(const std::string& id) const
{
    const SvcManifest* m = manifest(id);
    return m && m->can(sp::val::CAP::download);
}

bool SvcManager::dl_want(const std::string& id, const Slot& s) const
{
    if (!enabled_ || !dl_on(id) || !card_ok() || s.dl_rdonly || s.clearing)
        return false;
    const Run* r = run_of(id);
    bool mine = r != nullptr;
    bool live = mine && r->phase == SvcPhase::Ready;
    if (mine && r->phase == SvcPhase::Hello)
        return (s.needs & kNeedDownload) != 0;
    if (live && s.dl_removing)
        return true;
    if (!mine && s.dl_removing && s.dl_pending && !s.dl_key.empty())
        return true;
    if (!link_up_)
        return false;
    if (live)
        return s.dl_queued > 0;
    return !mine && s.dl_pending && !s.dl_key.empty();
}

void SvcManager::dl_stat(const std::string& id, Slot& s)
{
    if (!dl_on(id) || s.dl_key.empty() || !card_ok() || s.clearing || run_of(id))
        return;
    Job j;
    j.kind = Job::Pending;
    j.gen = (uint32_t)s.starts;
    j.id = id;
    j.card_dir = card_dir_;
    j.key = card_key_;
    j.text = hex_of(s.dl_key);
    post(std::move(j));
}

void SvcManager::dl_forget(Slot& s)
{
    s.dl_key.clear();
    s.dl_queued = s.dl_downloads = 0;
    s.dl_locked = s.dl_removing = s.dl_pending = s.dl_rdonly = s.dl_known = false;
    if (s.logging_out)
        logout_done(s, SvcLogoutEnd::Cleared);
}

void SvcManager::logout_done(Slot& s, SvcLogoutEnd e, const std::string& why)
{
    if (!s.logging_out)
        return;
    s.logging_out = s.logout_sent = s.logout_early = false;
    s.logout_end = e;
    s.logout_why = why;
    rev_++;
}

bool SvcManager::logout_gated(const std::string& id) const
{
    const SvcManifest* m = manifest(id);
    return m && m->needs_card && m->can(sp::val::CAP::download);
}

void SvcManager::logout_drop(const std::string& id, Slot& s, bool swap)
{
    auto out = std::find(s.login_out.begin(), s.login_out.end(), (uint8_t)kLoginOut);
    if (out == s.login_out.end() || !logout_gated(id))
        return;
    s.login_out.erase(std::remove(s.login_out.begin(), s.login_out.end(), (uint8_t)kLoginOut), s.login_out.end());
    notes_.push_back(SvcNote{id, SvcLogout::Dropped, swap});
    log_info("funeos: svc: %s sign out dropped, %s\n", id.c_str(), swap ? "the card changed" : "no card");
    logout_done(s, SvcLogoutEnd::Dropped);
    need(id, kNeedLogin,
         !s.login_out.empty() || s.login.status == SvcLoginStatus::Starting || s.login.status == SvcLoginStatus::Pending,
         now_);
}

void SvcManager::login_wipe(Slot& s)
{
    s.login_out.erase(std::remove(s.login_out.begin(), s.login_out.end(), (uint8_t)kLoginRedirect), s.login_out.end());
    svc_wipe(s.login_url);
}

void SvcManager::login_start(const std::string& id, int64_t now, bool phone)
{
    if (!started_ || down_ || !svc_id_ok(id))
        return;
    Slot& s = slot(id);
    const SvcManifest* m = manifest(id);
    bool open = s.login.status == SvcLoginStatus::Starting || s.login.status == SvcLoginStatus::Pending;
    login_wipe(s);
    if (!s.login_out.empty() && s.login_out.back() == kLoginStart)
        s.login_out.pop_back();
    else if (open)
        s.login_out.push_back(kLoginCancel);
    s.login = SvcLogin();
    s.login_phone = phone;
    rev_++;
    bool no_redirect = phone && s.feats_known && !(s.feats >> sp::feature::loginRedirect & 1);
    if (!enabled_ || s.clearing || s.stopped || s.refused || no_redirect ||
        (m && !m->can(phone ? sp::val::CAP::loginPkce : sp::val::CAP::loginDeviceCode))) {
        s.login.status = SvcLoginStatus::Failed;
        need(id, kNeedLogin, !s.login_out.empty(), now);
    } else {
        s.login.status = SvcLoginStatus::Starting;
        s.login_at = now;
        s.login_out.push_back(kLoginStart);
        need(id, kNeedLogin, true, now);
    }
    if (Run* r = run_of(id))
        push_wants(*r);
}

bool SvcManager::login_redirect(const std::string& id, uint32_t seq, const std::string& url, int64_t now)
{
    auto it = slots_.find(id);
    const SvcManifest* m = svc_id_ok(id) ? manifest(id) : nullptr;
    if (!enabled_ || it == slots_.end() || !m)
        return false;
    Slot& s = it->second;
    if (s.clearing || !s.feats_known || !(s.feats >> sp::feature::loginRedirect & 1) ||
        s.login.status != SvcLoginStatus::Pending || !s.login.phone || s.login.seq != seq || s.redirected == seq ||
        url.size() > 2048 || !svc_redirect_ok(*m, url))
        return false;
    s.redirected = seq;
    s.login_url = url;
    s.login_out.push_back(kLoginRedirect);
    need(id, kNeedLogin, true, now);
    if (Run* r = run_of(id))
        push_wants(*r);
    return true;
}

void SvcManager::login_cancel(const std::string& id, int64_t now)
{
    if (!svc_id_ok(id))
        return;
    Slot& s = slot(id);
    if (s.login.status != SvcLoginStatus::Starting && s.login.status != SvcLoginStatus::Pending)
        return;
    login_wipe(s);
    if (!s.login_out.empty() && s.login_out.back() == kLoginStart)
        s.login_out.pop_back();
    else
        s.login_out.push_back(kLoginCancel);
    uint32_t q = s.login.seq;
    s.login = SvcLogin();
    s.login.status = SvcLoginStatus::Cancelled;
    s.login.seq = q;
    rev_++;
    need(id, kNeedLogin, !s.login_out.empty(), now);
    if (Run* r = run_of(id))
        push_wants(*r);
}

SvcLogout SvcManager::logout(const std::string& id, int64_t now)
{
    if (!started_ || down_ || !enabled_ || !svc_id_ok(id))
        return SvcLogout::Off;
    Slot& s = slot(id);
    if (s.clearing)
        return SvcLogout::Clearing;
    if (s.logging_out)
        return SvcLogout::Busy;
    bool gated = logout_gated(id);
    if (gated) {
        if (s.refused)
            return SvcLogout::Refused;
        if (s.stopped)
            return SvcLogout::Stopped;
        if (!card_ok())
            return SvcLogout::NoCard;
    }
    login_wipe(s);
    if (!s.login_out.empty() && s.login_out.back() == kLoginStart)
        s.login_out.pop_back();
    s.login = SvcLogin();
    s.login_out.push_back(kLoginOut);
    s.logout_key = card_key_;
    s.logout_sent = false;
    if (gated || (!s.stopped && !s.refused)) {
        s.logging_out = true;
        s.logout_gen++;
        s.logout_end = SvcLogoutEnd::Wait;
    }
    need(id, kNeedLogin, true, now);
    rev_++;
    apps_wiped(id);
    if (Run* r = run_of(id))
        push_wants(*r);
    return SvcLogout::Queued;
}

void SvcManager::phone_login(const std::string& id, bool start, bool pkce, int64_t now)
{
    if (!svc_id_ok(id))
        return;
    if (start)
        login_start(id, now, pkce);
    Slot& s = slot(id);
    SvcNote n;
    n.id = id;
    n.kind = SvcNoteKind::PhoneLogin;
    n.phone = s.login_phone;
    notes_.push_back(n);
    rev_++;
}

void SvcManager::login_poll(int64_t now)
{
    for (auto& e : slots_) {
        Slot& s = e.second;
        if (s.logging_out && !s.logout_sent && (s.stopped || s.refused))
            logout_done(s, SvcLogoutEnd::Cleared);
        bool late = (s.login.status == SvcLoginStatus::Pending && now >= s.login.expires_at) ||
                    (s.login.status == SvcLoginStatus::Starting && now >= s.login_at + o_.ask_ms);
        if (!late)
            continue;
        bool pending = s.login.status == SvcLoginStatus::Pending;
        login_wipe(s);
        if (!s.login_out.empty() && s.login_out.back() == kLoginStart)
            s.login_out.pop_back();
        else if (run_of(e.first))
            s.login_out.push_back(kLoginCancel);
        uint32_t q = s.login.seq;
        s.login = SvcLogin();
        s.login.status = SvcLoginStatus::Failed;
        s.login.reason = pending ? "expired" : "timeout";
        s.login.seq = q;
        rev_++;
        need(e.first, kNeedLogin, !s.login_out.empty(), now);
    }
}

bool SvcManager::helper_lacks(const std::string& id, int bit) const
{
    auto it = slots_.find(id);
    return it != slots_.end() && it->second.feats_known && !(it->second.feats >> bit & 1);
}

SvcKeysResult SvcManager::keys_set(const std::string& id, uint32_t session,
                                   std::vector<std::pair<std::string, std::string>>&& kv, int64_t now, int64_t until)
{
    auto refuse = [&kv](SvcKeysResult r) {
        for (auto& f : kv)
            svc_wipe(f.second);
        return r;
    };
    const SvcManifest* m = svc_id_ok(id) ? manifest(id) : nullptr;
    if (started_ && !down_ && !enabled_)
        return refuse(SvcKeysResult::Off);
    if (started_ && !down_ && !m && svc_id_ok(id))
        return refuse(SvcKeysResult::Absent);
    if (!started_ || down_ || !m || !m->can(sp::val::CAP::secrets) || kv.empty())
        return refuse(SvcKeysResult::BadValue);
    std::set<std::string> names;
    for (const auto& f : kv)
        if (std::find(m->secrets.begin(), m->secrets.end(), f.first) == m->secrets.end() || !names.insert(f.first).second ||
            f.second.empty() || f.second.size() > (size_t)sp::secretMaxBytes)
            return refuse(SvcKeysResult::BadValue);
    Slot& s = slot(id);
    if (s.keys.on || s.clearing || s.forgetting)
        return refuse(SvcKeysResult::Busy);
    s.keys = Slot::Keys();
    s.keys.on = true;
    s.keys.session = session;
    s.keys.card = session == kSvcCardSession;
    s.keys.kv = std::move(kv);
    s.keys.by = now + (s.keys.card ? o_.keys_card_ms : o_.ask_ms);
    s.keys.until = until;
    need(id, kNeedSecrets, true, now);
    return SvcKeysResult::Wait;
}

void SvcManager::keys_end(const std::string& id, Slot& s, SvcKeysResult r, int64_t now)
{
    size_t n = s.keys.kv.size();
    for (auto& f : s.keys.kv)
        svc_wipe(f.second);
    s.keys.result = r;
    s.keys.asked = false;
    if (Run* r = run_of(id))
        r->secret_asks.clear();
    need(id, kNeedSecrets, false, now);
    rev_++;
    log_info("funeos: svc: %s keys %s, %zu fields\n", id.c_str(),
             r == SvcKeysResult::Ok         ? "set"
             : r == SvcKeysResult::BadValue ? "refused by the helper"
             : r == SvcKeysResult::Off      ? "not set, streaming off"
                                            : "not set",
             n);
}

void SvcManager::keys_poll(int64_t now)
{
    for (auto& e : slots_) {
        Slot& s = e.second;
        Slot::Keys& k = s.keys;
        if (!k.on || k.result != SvcKeysResult::Wait)
            continue;
        if (k.until && now >= k.until) {
            keys_end(e.first, s, SvcKeysResult::Refused, now);
            continue;
        }
        if (k.asked && !k.confirmed) {
            if (k.ask_by && now >= k.ask_by)
                keys_end(e.first, s, SvcKeysResult::Refused, now);
            continue;
        }
        Run* kr = run_of(e.first);
        bool mine = kr && kr->phase == SvcPhase::Ready;
        if (!mine) {
            if (k.sent || now >= k.by)
                keys_end(e.first, s, SvcKeysResult::Refused, now);
            continue;
        }
        if (k.sent)
            continue;
        if (!k.checked) {
            bool held = kr->feats >> sp::feature::heldKeys & 1;
            if (held && !s.keys_known && !k.card && now < kr->ready_at + o_.ask_ms)
                continue;
            if (held && !s.keys_known && !k.card) {
                fprintf(stderr, "funeos: svc: %s sent no STATUS, keys not sent\n", e.first.c_str());
                keys_end(e.first, s, SvcKeysResult::NoStatus, now);
                continue;
            }
            k.checked = true;
            for (const auto& f : k.kv)
                if (!held || !s.keys_known || s.keys_held.count(f.first))
                    k.fields.push_back(f.first);
            if (!k.fields.empty() && !k.card) {
                k.asked = true;
                rev_++;
                continue;
            }
        }
        Run& r = *kr;
        k.sent = true;
        for (auto& f : k.kv) {
            LinkWriter w;
            w.str(sp::tag::SET_SECRET::name, f.first).bytes(sp::tag::SET_SECRET::value, f.second.data(), f.second.size());
            svc_wipe(f.second);
            uint16_t q = ++r.seq;
            r.secret_asks.insert(q);
            send(r, sp::msg::SET_SECRET, (uint8_t)sp::flagWant, q, w);
            svc_wipe(w);
            if (r.phase != SvcPhase::Ready)
                break;
        }
    }
}

SvcKeysResult SvcManager::keys_result(const std::string& id)
{
    auto it = slots_.find(id);
    if (it == slots_.end() || !it->second.keys.on)
        return SvcKeysResult::Refused;
    SvcKeysResult r = it->second.keys.result;
    if (r != SvcKeysResult::Wait)
        it->second.keys = Slot::Keys();
    return r;
}

void SvcManager::keys_txt_poll()
{
    bool want = listed_ && card_ok() && card_writable_ && enabled_ && started_;
    bool edge = want && (!txt_edge_ || txt_key_ != card_key_);
    txt_edge_ = want;
    txt_key_ = card_key_;
    for (const SvcListed& l : builtin_) {
        const SvcManifest* m = manifest(l.id);
        if (!m || !m->can(sp::val::CAP::secrets) || !svc_id_ok(l.id))
            continue;
        Slot& s = slot(l.id);
        Slot::Txt& t = s.txt;
        if (edge)
            t.due = true;
        if (t.set) {
            if (!s.keys.on || !s.keys.card) {
                t.set = t.busy = false;
            } else if (s.keys.result != SvcKeysResult::Wait) {
                t.set = false;
                keys_txt_end(l.id, s, keys_result(l.id));
            }
            continue;
        }
        if (!t.due || t.busy || !want || s.keys.on || s.clearing || s.forgetting)
            continue;
        t.due = false;
        t.busy = true;
        t.holds = holds_.load();
        Job j;
        j.kind = Job::KeysTxt;
        j.id = l.id;
        j.card_dir = dir_of(card_dir_);
        j.key = card_key_;
        bool held = std::all_of(t.held.begin(), t.held.end(),
                                [&](const std::string& f) { return s.keys_held.count(f) > 0; });
        j.hash = held ? t.last : 0;
        j.paths = m->secrets;
        if (!post(std::move(j))) {
            t.busy = false;
            t.due = true;
        }
    }
}

void SvcManager::keys_txt_end(const std::string& id, Slot& s, SvcKeysResult r)
{
    Slot::Txt& t = s.txt;
    if (r == SvcKeysResult::Ok) {
        t.last = t.hash;
        t.held = t.names;
        keys_note(id, SvcKeysImport::Saved, t.n);
        keys_txt_del(id, s);
        return;
    }
    t.busy = false;
    if (r == SvcKeysResult::Off || !card_ok() || card_key_ != t.key || holds_.load() != t.holds)
        return;
    fprintf(stderr, "funeos: svc: %s.txt keys not saved\n", id.c_str());
    keys_note(id, SvcKeysImport::Failed, 0);
}

void SvcManager::keys_txt_del(const std::string& id, Slot& s)
{
    Slot::Txt& t = s.txt;
    t.busy = true;
    Job j;
    j.kind = Job::KeysDel;
    j.id = id;
    j.card_dir = dir_of(card_dir_);
    j.key = t.key;
    j.hash = t.hash;
    j.size = t.size;
    j.mtime = t.mtime;
    if (!post(std::move(j)))
        t.busy = false;
}

void SvcManager::keys_note(const std::string& id, SvcKeysImport k, int n)
{
    SvcNote note;
    note.id = id;
    note.kind = SvcNoteKind::Keys;
    note.keys = k;
    note.n = n;
    notes_.push_back(note);
}

void SvcManager::keys_drop(const std::string& id, int64_t now)
{
    auto it = slots_.find(id);
    if (it == slots_.end() || !it->second.keys.on)
        return;
    if (it->second.keys.result == SvcKeysResult::Wait)
        keys_end(id, it->second, SvcKeysResult::Refused, now);
    it->second.keys = Slot::Keys();
}

SvcKeysAsk SvcManager::keys_asking() const
{
    SvcKeysAsk a;
    for (const auto& e : slots_) {
        const Slot::Keys& k = e.second.keys;
        if (!k.on || !k.asked || k.confirmed || k.result != SvcKeysResult::Wait)
            continue;
        a.id = e.first;
        const SvcManifest* m = manifest(e.first);
        a.name = e.second.seen_on ? e.second.seen.name : m ? m->name : "";
        a.fields = k.fields;
        a.session = k.session;
        break;
    }
    return a;
}

bool SvcManager::keys_shown(const std::string& id)
{
    auto it = slots_.find(id);
    if (it == slots_.end())
        return false;
    Slot::Keys& k = it->second.keys;
    if (!k.on || !k.asked || k.confirmed || k.result != SvcKeysResult::Wait)
        return false;
    if (!k.ask_by)
        k.ask_by = now_ + o_.confirm_ms;
    return true;
}

bool SvcManager::keys_confirm(const std::string& id, bool yes, int64_t now)
{
    auto it = slots_.find(id);
    if (it == slots_.end())
        return false;
    Slot::Keys& k = it->second.keys;
    if (!k.on || !k.asked || k.confirmed || k.result != SvcKeysResult::Wait)
        return false;
    if (!yes || (k.until && now >= k.until)) {
        keys_end(id, it->second, SvcKeysResult::Refused, now);
        return true;
    }
    k.confirmed = true;
    rev_++;
    return true;
}

bool SvcManager::redirected(const std::string& id) const
{
    auto it = slots_.find(id);
    return it != slots_.end() && it->second.redirected && it->second.redirected == it->second.login.seq;
}

SvcLogin SvcManager::login(const std::string& id) const
{
    auto it = slots_.find(id);
    return it == slots_.end() ? SvcLogin() : it->second.login;
}

bool SvcManager::art_on(const std::string& id) const
{
    const SvcManifest* m = started_ && !down_ && svc_id_ok(id) ? manifest(id) : nullptr;
    return m && m->can(sp::val::CAP::art);
}

bool SvcManager::art_missed(Slot& s, const std::string& ref, int64_t now)
{
    auto it = s.art_miss.find(ref);
    if (it == s.art_miss.end())
        return false;
    if (now < it->second)
        return true;
    s.art_miss.erase(it);
    return false;
}

void SvcManager::art_miss(Slot& s, const std::string& ref, int64_t now, int64_t for_ms)
{
    while (s.art_miss_order.size() >= kSvcArtMisses) {
        auto it = s.art_miss.find(s.art_miss_order.front().first);
        if (it != s.art_miss.end() && it->second == s.art_miss_order.front().second)
            s.art_miss.erase(it);
        s.art_miss_order.pop_front();
    }
    int64_t until = now + for_ms;
    s.art_miss[ref] = until;
    s.art_miss_order.push_back({ref, until});
}

bool SvcManager::lyric_missed(Slot& s, uint64_t key, int64_t now)
{
    auto it = miss_at(s.lyric_miss, key);
    if (it == s.lyric_miss.end() || it->first != key)
        return false;
    if (now < it->second)
        return true;
    s.lyric_miss.erase(it);
    return false;
}

void SvcManager::lyric_miss(Slot& s, uint64_t key, int64_t now)
{
    if (!o_.lyric_misses)
        return;
    auto it = miss_at(s.lyric_miss, key);
    if (it == s.lyric_miss.end() || it->first != key) {
        if (s.lyric_miss.size() >= o_.lyric_misses) {
            auto old = std::min_element(s.lyric_miss.begin(), s.lyric_miss.end(),
                                        [](const Miss& a, const Miss& b) { return a.second < b.second; });
            s.lyric_miss.erase(old);
            it = miss_at(s.lyric_miss, key);
        }
        it = s.lyric_miss.insert(it, {key, 0});
    }
    it->second = now + o_.lyric_miss_ms;
}

bool SvcManager::art_want(Slot& s, ArtWant w)
{
    for (ArtWant& o : s.art_wants)
        if (o.same(w)) {
            o.prio = std::min(o.prio, w.prio);
            o.frame = std::max(o.frame, w.frame);
            o.after = std::max(o.after, w.after);
            o.misses = std::max(o.misses, w.misses);
            return true;
        }
    if (s.art_wants.size() >= kSvcArtWants) {
        auto old = s.art_wants.end();
        for (auto it = s.art_wants.begin(); it != s.art_wants.end(); ++it)
            if (it->prio == SvcArtPrio::Tile &&
                (old == s.art_wants.end() || it->frame < old->frame ||
                 (it->frame == old->frame && it->order < old->order)))
                old = it;
        if (old == s.art_wants.end())
            return false;
        s.art_wants.erase(old);
    }
    w.order = ++s.art_order;
    s.art_wants.push_back(std::move(w));
    return true;
}

bool SvcManager::art_out(Slot& s, const std::string& id, const ArtWant& w)
{
    if (s.art_waiting && s.art_wait.same(w))
        return true;
    Run* r = run_of(id);
    if (!r || !r->art.on || !r->art.want.same(w))
        return false;
    ArtWant& o = r->art.want;
    o.prio = std::min(o.prio, w.prio);
    o.frame = std::max(o.frame, w.frame);
    return true;
}

void SvcManager::art_park(Slot& s, const std::string& ref)
{
    uint64_t h = hash64(ref);
    if (std::find(s.art_parked.begin(), s.art_parked.end(), h) != s.art_parked.end())
        return;
    if (s.art_parked.size() >= kSvcArtParked)
        s.art_parked.pop_front();
    s.art_parked.push_back(h);
}

bool SvcManager::art_parked(const Slot& s, const std::string& ref) const
{
    uint64_t h = hash64(ref);
    return std::find(s.art_parked.begin(), s.art_parked.end(), h) != s.art_parked.end();
}

void SvcManager::art_asks(int64_t now)
{
    for (auto& p : runs_)
        art_ask(*p, now);
}

void SvcManager::art_ask(Run& r, int64_t now)
{
    r.art_room = false;
    if (r.phase != SvcPhase::Ready || r.art.on || r.art_refused || !r.m.can(sp::val::CAP::art) ||
        (!link_up_ && !r.m.can(sp::val::CAP::download)))
        return;
    bool offline = !link_up_;
    Slot& s = slot(r.id);
    if (s.art_waiting || s.clearing)
        return;
    bool covers = s.art_loaded && card_ok() && card_writable_ && o_.cover_px > 0;
    uint64_t room = ((uint64_t)r.m.card_floor_mb << 20) + kSvcArtMaxBytes;
    bool held = false;
    auto best = s.art_wants.end();
    for (auto it = s.art_wants.begin(); it != s.art_wants.end(); ++it) {
        if (it->after > now || (it->picture ? o_.picture_px <= 0 : !covers))
            continue;
        if (offline && (it->picture || it->large || art_parked(s, it->ref)))
            continue;
        if (!it->picture) {
            auto f = s.art_files.find(svc_art_name(it->ref, art_px(*it)));
            uint64_t own = f != s.art_files.end() ? std::min(s.art_bytes, f->second.size) : 0;
            if (art_free_err_ != 0 || art_free_ + s.art_bytes - own < room) {
                held = true;
                continue;
            }
        }
        bool better = best == s.art_wants.end() || it->prio < best->prio ||
                      (it->prio == best->prio && it->misses < best->misses);
        if (!better && it->prio == best->prio && it->misses == best->misses)
            better = it->prio == SvcArtPrio::Tile
                         ? it->frame > best->frame || (it->frame == best->frame && it->order > best->order)
                         : it->order < best->order;
        if (better)
            best = it;
    }
    r.art_room = held && art_free_err_ <= 0;
    if (r.art_room && now >= art_room_at_) {
        Job j;
        j.kind = Job::ArtRoom;
        j.id = r.id;
        j.card_dir = s.art_dir;
        art_room_at_ = INT64_MAX;
        post(std::move(j));
    }
    if (best == s.art_wants.end())
        return;
    r.art = Run::ArtOut();
    r.art.on = true;
    r.art.want = std::move(*best);
    s.art_wants.erase(best);
    r.art.gen = ++r.art_gen;
    art_send(r, 0, now);
}

void SvcManager::art_send(Run& r, uint32_t offset, int64_t now)
{
    namespace t = sp::tag::ART_GET;
    LinkWriter w;
    w.str(t::art, r.art.want.ref)
        .u16(t::px, (uint16_t)art_px(r.art.want))
        .u32(t::offset, offset)
        .u32(t::gen, r.art.gen);
    r.art.seq = ++r.seq;
    r.art.by = now + (offset ? o_.art_next_ms : o_.art_first_ms);
    send(r, sp::msg::ART_GET, (uint8_t)sp::flagWant, r.art.seq, w);
}

void SvcManager::art_data(Run& r, SvcMessage& m, int64_t now)
{
    Run::ArtOut& a = r.art;
    const LinkField* d = m.body.get("data");
    uint64_t n = d ? d->s.size() : 0, total = m.body.u("total"), offset = m.body.u("offset");
    if (!a.on || m.body.u("gen") != a.gen || m.body.str("art") != a.want.ref || offset != a.buf.size())
        return;
    bool last = m.body.u("last") != 0;
    if (total == 0 || total > kSvcArtMaxBytes || total > (uint64_t)sp::artMaxBytes || (offset && total != a.total) ||
        offset + n > total || last != (offset + n == total) || (!last && n == 0)) {
        run_fault(r, SvcFault::Value, now);
        if (r.art.on)
            art_end(r, false, false, now);
        return;
    }
    if (!offset) {
        a.total = (uint32_t)total;
        if (o_.art_reserve)
            o_.art_reserve((size_t)total);
        a.buf.reserve((size_t)total);
    }
    a.buf.insert(a.buf.end(), d->s.begin(), d->s.end());
    if (last)
        art_complete(r, now);
    else
        art_send(r, (uint32_t)a.buf.size(), now);
}

void SvcManager::art_error(Run& r, uint8_t code, int64_t now)
{
    Slot& s = slot(r.id);
    Run::ArtOut& a = r.art;
    switch (code) {
    case sp::err::notFound:
    case sp::err::tooBig:
    case sp::err::badValue:
        art_miss(s, a.want.key(), now);
        art_end(r, false, false, now);
        return;
    case sp::err::noNetwork:
        if (!link_up_)
            art_park(s, a.want.key());
        art_end(r, true, link_up_, now);
        return;
    case sp::err::busy:
        if (a.buf.empty()) {
            a.want.after = now + o_.art_busy_ms;
            art_end(r, true, false, now);
        } else if (a.want.restarts < 1) {
            a.want.restarts++;
            a.buf.clear();
            a.total = 0;
            a.gen = ++r.art_gen;
            art_send(r, 0, now);
        } else {
            art_end(r, false, false, now);
        }
        return;
    case sp::err::refused:
        r.art_refused = true;
        s.art_wants.clear();
        art_end(r, false, false, now);
        return;
    default:
        art_end(r, false, false, now);
        return;
    }
}

void SvcManager::art_end(Run& r, bool keep, bool count, int64_t now)
{
    Slot& s = slot(r.id);
    ArtWant w = std::move(r.art.want);
    r.art = Run::ArtOut();
    if (keep && !s.clearing && !(count && ++w.misses >= 2))
        art_want(s, std::move(w));
    else if (w.large && !s.clearing && !art_missed(s, w.key(), now))
        art_miss(s, w.key(), now, kSvcLargeMissMs);
    if (o_.on_art_end)
        o_.on_art_end();
    art_ask(r, now);
}

void SvcManager::art_complete(Run& r, int64_t now)
{
    Slot& s = slot(r.id);
    ArtWant w = std::move(r.art.want);
    std::vector<uint8_t> b = std::move(r.art.buf);
    r.art = Run::ArtOut();
    if (w.picture) {
        if (o_.on_artist) {
            s.art_wait = w;
            s.art_waiting = true;
            s.art_wait_by = now + o_.art_first_ms;
            o_.on_artist(r.id, w.ref, w.name, std::move(b));
        }
        art_ask(r, now);
        return;
    }
    int iw = 0, ih = 0;
    bool progressive = false;
    bool ok = jpeg_info(b.data(), b.size(), iw, ih, progressive) && iw >= 1 && ih >= 1 && iw <= kSvcArtMaxSide &&
              ih <= kSvcArtMaxSide;
    if (!ok && !s.art_dir.empty())
        art_miss(s, w.key(), now);
    if (!ok || s.art_dir.empty()) {
        art_ask(r, now);
        return;
    }
    Job j;
    j.kind = Job::Art;
    j.id = r.id;
    j.ref = w.key();
    j.text = j.card_dir = s.art_dir;
    j.paths = {svc_art_name(w.ref, art_px(w))};
    j.blob = std::move(b);
    j.floor = (uint64_t)r.m.card_floor_mb << 20;
    std::vector<std::pair<uint64_t, std::string>> by_use;
    for (const auto& f : s.art_files)
        if (f.first != j.paths[0])
            by_use.push_back({f.second.use, f.first});
    std::sort(by_use.begin(), by_use.end());
    for (const auto& u : by_use)
        j.art_old.push_back({u.second, s.art_files[u.second].size});
    s.art_wait = w;
    s.art_waiting = post(std::move(j));
    s.art_wait_by = now + o_.art_first_ms;
    art_ask(r, now);
}

void SvcManager::art_trim(const std::string& id, Slot& s, const std::string& keep)
{
    Job j;
    j.kind = Job::ArtDrop;
    j.id = id;
    j.card_dir = s.art_dir;
    while (s.art_bytes > o_.art_cap) {
        auto old = s.art_files.end();
        for (auto it = s.art_files.begin(); it != s.art_files.end(); ++it)
            if (it->first != keep && (old == s.art_files.end() || it->second.use < old->second.use))
                old = it;
        if (old == s.art_files.end())
            break;
        s.art_bytes -= std::min(s.art_bytes, old->second.size);
        j.paths.push_back(old->first);
        s.art_files.erase(old);
    }
    if (!j.paths.empty())
        post(std::move(j));
}

void SvcManager::art_drop(Slot& s)
{
    if (o_.on_art_end && !s.art_wants.empty())
        o_.on_art_end();
    s.art_wants.clear();
    s.art_parked.clear();
    s.art_files.clear();
    s.art_miss.clear();
    s.art_miss_order.clear();
    s.art_fails.clear();
    s.art_failed.clear();
    s.art_dir.clear();
    s.art_card = 0;
    s.art_bytes = 0;
    s.art_loaded = s.art_waiting = false;
}

void SvcManager::art_poll(int64_t now)
{
    std::string dir = card_ok() ? card_dir_ : std::string();
    std::set<std::string> ids;
    for (const SvcListed& l : builtin_)
        ids.insert(l.id);
    for (const auto& e : slots_)
        ids.insert(e.first);
    for (const std::string& id : ids) {
        if (!art_on(id))
            continue;
        Slot& s = slot(id);
        if (s.clearing || (s.art_dir == dir && s.art_card == card_key_))
            continue;
        s.art_dir = dir;
        s.art_card = card_key_;
        art_free_err_ = -1;
        s.art_files.clear();
        s.art_failed.clear();
        s.art_parked.clear();
        s.art_bytes = 0;
        s.art_loaded = false;
        if (dir.empty())
            continue;
        Job j;
        j.kind = Job::ArtLoad;
        j.gen = s.art_load = ++art_loads_;
        j.id = id;
        j.text = j.card_dir = dir;
        post(std::move(j));
    }
    for (auto& e : slots_)
        if (e.second.art_waiting && now >= e.second.art_wait_by)
            e.second.art_waiting = false;
    for (auto& p : runs_)
        if (p->phase == SvcPhase::Ready && p->art.on && now >= p->art.by)
            art_end(*p, true, true, now);
    art_asks(now);
}

SvcArtState SvcManager::art_cover(const std::string& id, const std::string& ref, SvcArtPrio prio, uint64_t frame,
                                  SvcArtFile& out, bool large)
{
    const int px = large ? o_.large_px : o_.cover_px;
    if (ref.empty() || ref.size() > 64 || !svc_art_ref_ok(ref) || px <= 0 || !enabled_ || !art_on(id))
        return SvcArtState::Missed;
    Slot& s = slot(id);
    if (s.clearing)
        return SvcArtState::Missed;
    std::string name = svc_art_name(ref, px);
    auto f = s.art_files.find(name);
    if (f != s.art_files.end() && !s.art_dir.empty()) {
        out.path = svc_art_path(s.art_dir, id, name);
        out.size = (int64_t)f->second.size;
        out.mtime = f->second.mtime;
        out.px = px;
        if (large || prio != SvcArtPrio::Queue)
            f->second.use = ++s.art_use;
        return SvcArtState::Ready;
    }
    ArtWant w;
    w.ref = ref;
    w.large = large;
    if (auto fail = s.art_failed.find(w.key()); fail != s.art_failed.end()) {
        fail->second = std::max(fail->second, frame);
        return SvcArtState::Missed;
    }
    if (art_missed(s, w.key(), now_) || (large && !link_up_))
        return SvcArtState::Missed;
    w.prio = prio;
    w.frame = frame;
    if (large)
        s.art_wants.erase(std::remove_if(s.art_wants.begin(), s.art_wants.end(),
                                         [&](const ArtWant& o) { return o.large && o.ref != ref; }),
                          s.art_wants.end());
    if (art_out(s, id, w))
        return SvcArtState::Wanted;
    if (!art_want(s, std::move(w)))
        return SvcArtState::Missed;
    if (Run* r = run_of(id))
        art_ask(*r, now_);
    return SvcArtState::Wanted;
}

SvcArtState SvcManager::art_peek(const std::string& id, const std::string& ref, SvcArtFile& out, bool large) const
{
    const int px = large ? o_.large_px : o_.cover_px;
    if (ref.empty() || ref.size() > 64 || !svc_art_ref_ok(ref) || px <= 0 || !enabled_ || !art_on(id))
        return SvcArtState::Missed;
    auto it = slots_.find(id);
    if (it == slots_.end() || it->second.clearing)
        return SvcArtState::Missed;
    const Slot& s = it->second;
    auto f = s.art_files.find(svc_art_name(ref, px));
    if (f != s.art_files.end() && !s.art_dir.empty()) {
        out.path = svc_art_path(s.art_dir, id, f->first);
        out.size = (int64_t)f->second.size;
        out.mtime = f->second.mtime;
        out.px = px;
        return SvcArtState::Ready;
    }
    ArtWant w;
    w.ref = ref;
    w.large = large;
    if (s.art_failed.count(w.key()) || (large && !link_up_))
        return SvcArtState::Missed;
    auto m = s.art_miss.find(w.key());
    return m != s.art_miss.end() && now_ < m->second ? SvcArtState::Missed : SvcArtState::Wanted;
}

bool SvcManager::art_artist(const std::string& id, const std::string& ref, const std::string& name)
{
    if (ref.empty() || ref.size() > 64 || !svc_art_ref_ok(ref) || trim(name).empty() || o_.picture_px <= 0 ||
        !enabled_ || !art_on(id))
        return false;
    Slot& s = slot(id);
    if (s.clearing || art_missed(s, ref, now_))
        return false;
    ArtWant w;
    w.ref = ref;
    w.name = name;
    w.picture = true;
    w.prio = SvcArtPrio::Artist;
    if (art_out(s, id, w))
        return true;
    if (!art_want(s, std::move(w)))
        return false;
    if (Run* r = run_of(id))
        art_ask(*r, now_);
    return true;
}

void SvcManager::art_bad(const std::string& id, const std::string& ref)
{
    if (!art_on(id) || o_.cover_px <= 0)
        return;
    Slot& s = slot(id);
    auto f = s.art_files.find(svc_art_name(ref, o_.cover_px));
    if (f != s.art_files.end()) {
        Job j;
        j.kind = Job::ArtDrop;
        j.id = id;
        j.card_dir = s.art_dir;
        j.paths = {f->first};
        s.art_bytes -= std::min(s.art_bytes, f->second.size);
        s.art_files.erase(f);
        post(std::move(j));
    }
    if (s.art_fails.size() >= kSvcArtMisses)
        s.art_fails.clear();
    if (++s.art_fails[ref] >= 2) {
        s.art_fails.erase(ref);
        art_miss(s, ref, now_);
    }
}

void SvcManager::art_unwant(const std::string& id, const std::string& ref)
{
    auto it = slots_.find(id);
    if (it == slots_.end())
        return;
    std::vector<ArtWant>& v = it->second.art_wants;
    v.erase(std::remove_if(v.begin(), v.end(),
                           [&](const ArtWant& w) { return !w.picture && w.ref == ref && w.prio == SvcArtPrio::Now; }),
            v.end());
}

void SvcManager::art_good(const std::string& id, const std::string& ref)
{
    auto it = slots_.find(id);
    if (it != slots_.end())
        it->second.art_fails.erase(ref);
}

void SvcManager::art_shown(uint64_t frame)
{
    art_frame_ = frame;
    for (auto& e : slots_) {
        std::vector<ArtWant>& v = e.second.art_wants;
        v.erase(std::remove_if(v.begin(), v.end(),
                               [&](const ArtWant& w) { return w.prio == SvcArtPrio::Tile && w.frame < frame; }),
                v.end());
        std::map<std::string, uint64_t>& f = e.second.art_failed;
        for (auto it = f.begin(); it != f.end();) {
            if (it->second < frame)
                it = f.erase(it);
            else
                ++it;
        }
    }
}

void SvcManager::art_imported(const std::string& id, const std::string& ref, PushCode code)
{
    if (!svc_id_ok(id))
        return;
    Slot& s = slot(id);
    if (!s.art_waiting || !s.art_wait.picture || s.art_wait.ref != ref)
        return;
    ArtWant w = s.art_wait;
    s.art_waiting = false;
    if (!s.clearing) {
        if (code == PushCode::Refused || code == PushCode::BadValue) {
            art_miss(s, ref, now_);
        } else if (code == PushCode::Busy) {
            w.after = now_ + o_.art_busy_ms;
            art_want(s, std::move(w));
        }
    }
    if (Run* r = run_of(id))
        art_ask(*r, now_);
}

size_t SvcManager::art_wants(const std::string& id) const
{
    auto it = slots_.find(id);
    return it == slots_.end() ? 0 : it->second.art_wants.size();
}

bool SvcManager::art_loaded(const std::string& id) const
{
    auto it = slots_.find(id);
    return it != slots_.end() && it->second.art_loaded;
}

uint64_t SvcManager::art_bytes(const std::string& id) const
{
    auto it = slots_.find(id);
    return it == slots_.end() ? 0 : it->second.art_bytes;
}

bool SvcManager::ping_out(const std::string& id) const
{
    const Run* r = run_of(id);
    return r && r->ping_out;
}

namespace {

bool path_exists(const std::string& p)
{
    struct stat st;
    return lstat(p.c_str(), &st) == 0;
}

bool file_sha(int fd, uint64_t size, uint8_t* out)
{
    sig::Sha256 sh;
    std::vector<uint8_t> buf(1 << 16);
    for (uint64_t at = 0; at < size;) {
        size_t k = (size_t)std::min<uint64_t>(buf.size(), size - at);
        ssize_t r = pread(fd, buf.data(), k, (off_t)at);
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0)
            return false;
        sh.add(buf.data(), (size_t)r);
        at += (uint64_t)r;
    }
    sh.end(out);
    return true;
}

bool copy_flat(const std::string& from, const std::string& to)
{
    if (mkdir(to.c_str(), 0700) != 0)
        return false;
    DIR* d = opendir(from.c_str());
    if (!d)
        return errno == ENOENT;
    bool ok = true;
    while (dirent* e = readdir(d)) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
            continue;
        std::string a = from + "/" + e->d_name, b = to + "/" + e->d_name;
        int in = ::open(a.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
        struct stat st;
        if (in < 0 || fstat(in, &st) != 0 || !S_ISREG(st.st_mode)) {
            if (in >= 0)
                ::close(in);
            continue;
        }
        int out = ::open(b.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
        char buf[16384];
        ssize_t r = 0;
        while (out >= 0 && ok && (r = read(in, buf, sizeof buf)) > 0)
            ok = write(out, buf, (size_t)r) == r;
        ok = ok && out >= 0 && r == 0 && fsync(out) == 0;
        if (out >= 0)
            ::close(out);
        ::close(in);
        if (!ok)
            break;
    }
    closedir(d);
    int dfd = ::open(to.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dfd >= 0) {
        fsync(dfd);
        ::close(dfd);
    }
    return ok;
}

bool copy_file(const std::string& from, const std::string& to)
{
    int in = ::open(from.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (in < 0)
        return errno == ENOENT;
    char buf[64];
    ssize_t r = read(in, buf, sizeof buf);
    ::close(in);
    return r >= 0 && write_atomic(to, buf, (size_t)r, "", 0600);
}

void drop_path(const std::string& p)
{
    struct stat st;
    if (lstat(p.c_str(), &st) != 0)
        return;
    std::string dir = dir_of(p), name = p.substr(dir.size() + 1);
    int dfd = ::open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dfd < 0)
        return;
    if (S_ISDIR(st.st_mode))
        svc_remove_tree(dfd, name.c_str());
    else
        unlinkat(dfd, name.c_str(), 0);
    fsync(dfd);
    ::close(dfd);
}

std::string install_word(SvcSig s)
{
    switch (s) {
    case SvcSig::Ok:
        return "installed";
    case SvcSig::Key:
    case SvcSig::Signature:
        return "signature";
    case SvcSig::Floor:
    case SvcSig::Minimum:
        return "older";
    case SvcSig::Room:
        return "no room";
    case SvcSig::Board:
        return "board";
    case SvcSig::Layout:
        return "layout";
    case SvcSig::Proto:
    case SvcSig::Band:
    case SvcSig::Fit:
        return "fit";
    default:
        return svc_sig_name(s);
    }
}

}

void SvcManager::scan_apps(int64_t)
{
    if (!o_.installs || !card_ok() || card_dir_.empty() || down_)
        return;
    Job j;
    j.kind = Job::Scan;
    j.card_dir = dir_of(card_dir_) + "/" + o_.card_apps;
    j.key = card_key_;
    post(std::move(j));
}

void SvcManager::apps_hash(Job& j, Done& d)
{
    d.text = j.text;
    d.key = j.key;
    if (!o_.installs || quit_.load())
        return;
    if (j.kind == Job::Scan) {
        std::vector<SvcOffer> out;
        DIR* dir = io_card_.load() && io_key() == j.key ? opendir(j.card_dir.c_str()) : nullptr;
        while (dir) {
            dirent* e = readdir(dir);
            if (!e)
                break;
            std::string n = e->d_name;
            if (n.size() < 7 || n.compare(n.size() - 6, 6, ".fnapp") != 0)
                continue;
            std::string path = j.card_dir + "/" + n;
            struct stat st;
            if (stat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode))
                continue;
            auto c = std::find_if(hash_offers_.begin(), hash_offers_.end(), [&](const SvcOffer& o) {
                return o.file == path && o.size == (uint64_t)st.st_size && o.mtime == (int64_t)st.st_mtime;
            });
            if (c != hash_offers_.end()) {
                out.push_back(*c);
                continue;
            }
            auto same = [&](const SvcOffer& o) {
                return o.file == path && o.size == (uint64_t)st.st_size && o.mtime == (int64_t)st.st_mtime;
            };
            if (std::any_of(hash_refused_.begin(), hash_refused_.end(), same))
                continue;
            int fd = ::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
            if (fd < 0)
                continue;
            SvcHeader h;
            SvcManifestError why = SvcManifestError::None;
            SvcSig s = o_.installs->peek(fd, h, &why);
            bool offer = s == SvcSig::Ok || s == SvcSig::Proto || s == SvcSig::Band || s == SvcSig::Fit ||
                         s == SvcSig::Floor || s == SvcSig::Minimum;
            SvcOffer o;
            if (offer && file_sha(fd, (uint64_t)st.st_size, o.sha)) {
                o.file = path;
                o.id = h.st.app;
                o.name = h.manifest.name;
                o.version = h.st.version;
                o.major = h.st.major;
                o.size = (uint64_t)st.st_size;
                o.mtime = (int64_t)st.st_mtime;
                o.kind = h.st.kind;
                o.min_image = h.manifest.min_image;
                o.max_image = h.manifest.max_image;
                o.store_format = h.manifest.store_format;
                const char* w = svc_fit_word(h.manifest, why);
                if (s == SvcSig::Proto || s == SvcSig::Band || s == SvcSig::Fit)
                    o.misfit = w ? w : "update needed";
                if (o.misfit.empty() && o.kind == sp::val::KIND::canvas && o_.canvas_host.empty())
                    o.misfit = "firmware update needed";
                o.floor = s == SvcSig::Floor || s == SvcSig::Minimum;
                if (o.floor)
                    o.rel = SvcOfferRel::NotNewer;
                out.push_back(o);
            } else if (!offer && s != SvcSig::Io) {
                SvcOffer r;
                r.file = path;
                r.size = (uint64_t)st.st_size;
                r.mtime = (int64_t)st.st_mtime;
                hash_refused_.erase(std::remove_if(hash_refused_.begin(), hash_refused_.end(),
                                                   [&](const SvcOffer& x) { return x.file == path; }),
                                    hash_refused_.end());
                if (hash_refused_.size() < 256)
                    hash_refused_.push_back(r);
            }
            ::close(fd);
        }
        if (dir)
            closedir(dir);
        std::sort(out.begin(), out.end(), [](const SvcOffer& a, const SvcOffer& b) { return a.file < b.file; });
        hash_offers_ = out;
        d.offers = std::move(out);
        d.ok = true;
        return;
    }
    if (j.kind == Job::Install) {
        d.hold = j.hold;
        d.update = j.update;
        int fd = io_card_.load() && io_key() == j.key ? ::open(j.text.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC) : -1;
        if (fd < 0) {
            d.sig = SvcSig::File;
            return;
        }
        SvcRoom room;
        if (int e = ops_->free_bytes(o_.paths.dir, room.free)) {
            fprintf(stderr, "funeos: svc: %s not installed, statvfs %s: %s\n", j.claim.id.c_str(),
                    o_.paths.dir.c_str(), strerror(e));
            ::close(fd);
            d.sig = SvcSig::Io;
            return;
        }
        room.floor = j.floor;
        SvcHeader h;
        progress_done_ = 0;
        progress_total_ = (uint32_t)std::min(j.claim.size, kSvcBundleMax);
        d.sig = o_.installs->apply(fd, j.claim, h, &room, j.hold, &d.fit, [this](uint64_t a, uint64_t b) {
            progress_done_ = (uint32_t)a;
            progress_total_ = (uint32_t)b;
        });
        ::close(fd);
        d.need = room.need;
        d.room_floor = room.floor;
        d.free = room.free;
        d.version = h.st.version;
        d.name = h.manifest.name;
        d.epoch = o_.installs->epoch();
        return;
    }
    if (j.kind == Job::Remove) {
        d.sig = o_.installs->remove(j.id);
        d.update = j.all;
        d.epoch = o_.installs->epoch();
        return;
    }
    if (j.kind == Job::Check) {
        int fd = io_card_.load() && io_key() == j.key ? ::open(j.text.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC) : -1;
        if (fd < 0) {
            d.sig = SvcSig::File;
            return;
        }
        SvcHeader h;
        d.sig = o_.installs->peek(fd, h, &d.fit);
        struct stat st;
        uint8_t sum[sig::kShaLen];
        if (d.sig == SvcSig::Ok && (fstat(fd, &st) != 0 || (uint64_t)st.st_size != j.claim.size ||
                                    !file_sha(fd, (uint64_t)st.st_size, sum) ||
                                    memcmp(sum, j.claim.sha, sig::kShaLen) != 0 || h.st.app != j.claim.id ||
                                    h.st.version != j.claim.version))
            d.sig = SvcSig::Transport;
        ::close(fd);
        if (d.sig == SvcSig::Ok) {
            d.id = h.st.app;
            d.name = h.manifest.name;
            d.version = h.st.version;
            d.size = j.claim.size;
            memcpy(d.sha, j.claim.sha, sig::kShaLen);
            memcpy(d.key_id, h.st.id, sig::kIdLen);
            d.store_format = h.manifest.store_format;
        } else {
            d.manifest = h.manifest;
        }
    }
}

void SvcManager::apps_io(Job& j, Done& d)
{
    if (j.kind == Job::Clean) {
        DIR* dir = o_.installs ? opendir(o_.paths.dir.c_str()) : nullptr;
        if (!dir)
            return;
        std::vector<std::string> ids = o_.installs->installed(), drop;
        while (dirent* e = readdir(dir)) {
            std::string n = e->d_name;
            for (const char* x : {".store.prev.part", ".store.prev", ".format.prev", ".store.old", ".format.old"}) {
                size_t k = strlen(x);
                if (n.size() <= k || n.compare(n.size() - k, k, x) != 0)
                    continue;
                std::string id = n.substr(0, n.size() - k);
                if (!strcmp(x, ".store.prev.part") || std::find(ids.begin(), ids.end(), id) == ids.end())
                    drop.push_back(o_.paths.dir + "/" + n);
                break;
            }
        }
        closedir(dir);
        for (const std::string& p : drop)
            drop_path(p);
        return;
    }
    std::string base = o_.paths.dir + "/" + j.id;
    if (j.kind == Job::StoreCopy) {
        drop_path(base + ".store.prev.part");
        drop_path(base + ".store.prev");
        drop_path(base + ".format.prev");
        d.ok = copy_flat(base + ".store", base + ".store.prev.part") &&
               rename((base + ".store.prev.part").c_str(), (base + ".store.prev").c_str()) == 0 &&
               copy_file(base + ".format", base + ".format.prev") && fsync_dir(o_.paths.dir);
        if (!d.ok)
            drop_path(base + ".store.prev.part");
        return;
    }
    if (j.kind == Job::StoreDrop) {
        if (j.update && o_.installs && !o_.installs->release(j.id)) {
            fprintf(stderr, "funeos: svc: %s window not released, the store copy kept\n", j.id.c_str());
            return;
        }
        drop_path(base + ".store.prev.part");
        drop_path(base + ".store.prev");
        drop_path(base + ".format.prev");
        d.ok = true;
        return;
    }
    if (j.kind == Job::StoreRestore) {
        auto mv = [this](const std::string& a, const std::string& b) { return ops_->rename_path(a, b); };
        std::string store = base + ".store", old = base + ".store.old", prev = base + ".store.prev";
        std::string fmt = base + ".format", fold = base + ".format.old", fprev = base + ".format.prev";
        bool fresh = !path_exists(old) && !path_exists(fold);
        bool promote = !j.update && o_.installs && !o_.installs->previous(j.id).empty();
        if (!j.update && fresh && !(o_.installs && o_.installs->previous_ok(j.id))) {
            fprintf(stderr, "funeos: svc: %s has no previous pair that checks, its store stays\n", j.id.c_str());
            return;
        }
        if (j.all && path_exists(prev)) {
            if (path_exists(store) && path_exists(old))
                drop_path(store);
            else if (path_exists(store) && !mv(store, old))
                return;
            fsync_dir(o_.paths.dir);
            if (!mv(prev, store)) {
                if (!path_exists(store))
                    mv(old, store);
                fsync_dir(o_.paths.dir);
                return;
            }
            fsync_dir(o_.paths.dir);
        } else if (!path_exists(store) && path_exists(old)) {
            mv(old, store);
        }
        auto store_back = [&] {
            if (j.all && !path_exists(prev) && mv(store, prev) && path_exists(old))
                mv(old, store);
            fsync_dir(o_.paths.dir);
        };
        if (j.all && path_exists(fprev)) {
            if (path_exists(fmt) && !path_exists(fold) && !mv(fmt, fold)) {
                store_back();
                return;
            }
            if (!mv(fprev, fmt)) {
                mv(fold, fmt);
                store_back();
                return;
            }
        }
        fsync_dir(o_.paths.dir);
        if (promote && !j.all) {
            drop_path(store);
            drop_path(fmt);
        }
        if (promote && !o_.installs->promote_previous(j.id)) {
            if (j.all && !path_exists(fprev) && mv(fmt, fprev) && path_exists(fold))
                mv(fold, fmt);
            store_back();
            fprintf(stderr, "funeos: svc: %s previous pair not promoted, the store put back\n", j.id.c_str());
            return;
        }
        drop_path(old);
        drop_path(fold);
        d.ok = true;
    }
}

bool SvcManager::update_holds(const std::string& id) const
{
    auto p = pends_.find(id);
    return installing_ == id || restoring_.count(id) || (p != pends_.end() && (p->second.due || p->second.posted));
}

void SvcManager::pend_erase(const std::string& id)
{
    pends_.erase(id);
    auto h = hubs_.find(id);
    if (h != hubs_.end() && h->second->holding())
        h->second->hold(false);
}

void SvcManager::post_install(const std::string& id, Pend& p, int64_t now)
{
    (void)now;
    if (p.posted || !installing_.empty() || !cleaned_ || !card_ok() || restoring_.count(id))
        return;
    if (p.hold && !p.copied) {
        p.posted = true;
        Job c;
        c.kind = Job::StoreCopy;
        c.id = id;
        post(std::move(c));
        return;
    }
    p.posted = true;
    installing_ = id;
    progress_done_ = 0;
    progress_total_ = (uint32_t)std::min(p.claim.size, kSvcBundleMax);
    progress_shown_ = 0;
    progress_at_ = -1;
    Job j;
    j.kind = Job::Install;
    j.id = id;
    j.text = p.file;
    j.claim = p.claim;
    j.hold = p.hold;
    j.update = p.due;
    j.key = card_key_;
    j.floor = o_.data_floor ? o_.data_floor() : 0;
    post(std::move(j));
    rev_++;
}

void SvcManager::apps_done(Done& d, int64_t now)
{
    switch (d.kind) {
    case Job::Scan: {
        if (!d.ok || d.key != card_key_)
            break;
        offers_ = std::move(d.offers);
        offer_rels();
        rev_++;
        if (o_.dev_auto)
            for (const SvcOffer& o : offers_)
                if (o.rel != SvcOfferRel::NotNewer && o.misfit.empty() && !pends_.count(o.id))
                    install_card(o.file, now);
        break;
    }
    case Job::Install: {
        auto it = pends_.find(d.id);
        bool update = d.update, hold_now = it != pends_.end() && it->second.hold;
        installing_.clear();
        SvcInstallResult res;
        res.id = d.id;
        res.file = d.text;
        res.ok = d.sig == SvcSig::Ok;
        res.update = update;
        res.word = install_word(d.sig);
        if (d.sig == SvcSig::Room) {
            uint64_t have = d.free > d.room_floor ? d.free - d.room_floor : 0;
            res.short_by = d.need > have ? d.need - have : 0;
            res.prune_floor = d.room_floor;
        }
        if (it != pends_.end() && it->second.staged) {
            stage_unlink();
            stage_result(d.id, it->second.claim.version, res.ok ? SvcStageEnd::Installed : SvcStageEnd::Refused,
                         res.word, it->second.stage);
        }
        pend_erase(d.id);
        slot(d.id).retry_at = now;
        if (!res.ok && d.hold) {
            copies_.erase(d.id);
            Job x;
            x.kind = Job::StoreDrop;
            x.id = d.id;
            post(std::move(x));
        }
        if (res.ok) {
            Slot& s = slot(d.id);
            s.seen_on = s.stopped = s.list_refused = false;
            hub_failed(d.id, false);
            s.refused = s.prefs_bad || s.fault_bad;
            s.why = s.prefs_bad ? "prefs" : s.fault_bad ? "fault" : "";
            s.retry_at = now;
            if (d.hold && hold_now) {
                windows_.insert(d.id);
                copies_.insert(d.id);
            } else if (d.hold || windows_.count(d.id) || copies_.count(d.id)) {
                windows_.erase(d.id);
                copies_.erase(d.id);
                Job x;
                x.kind = Job::StoreDrop;
                x.id = d.id;
                x.update = d.hold;
                post(std::move(x));
            }
            SvcAppEvent ev;
            ev.id = d.id;
            ev.kind = SvcAppEventKind::Installed;
            ev.reason = d.name;
            push_event(std::move(ev));
            listing_.insert(d.id);
            post_list();
            fprintf(stderr, "funeos: svc: %s %u installed\n", d.id.c_str(), d.version);
        } else {
            fprintf(stderr, "funeos: svc: %s not installed, %s\n", d.id.c_str(), res.word.c_str());
        }
        installs_out_.push_back(std::move(res));
        rev_++;
        break;
    }
    case Job::Remove: {
        removing_.erase(d.id);
        slot(d.id).retry_at = now;
        slot(d.id).seen_on = false;
        if (std::shared_ptr<RemoteHub> hub = drop_hub(d.id))
            hub->set_failed(true);
        windows_.erase(d.id);
        if (copies_.erase(d.id) || path_exists(o_.paths.dir + "/" + d.id + ".store.prev")) {
            Job x;
            x.kind = Job::StoreDrop;
            x.id = d.id;
            post(std::move(x));
        }
        post_list();
        if (d.update)
            clear(d.id);
        rev_++;
        break;
    }
    case Job::StageBegin:
        stage_jobs_--;
        if (!stage_.opening)
            break;
        stage_.opening = false;
        if (d.stage != SvcStageErr::Ok) {
            stage_.err = d.stage;
            stage_.word = svc_stage_error_name(d.stage);
            log_info("funeos: svc: %s stage %u not opened, %s\n", stage_claim_.id.c_str(), stage_.seq,
                     stage_.word.c_str());
        } else {
            stage_.open = true;
            if (!apps_)
                stage_.fault = SvcStageErr::Busy;
            stage_.have = d.written;
            stage_next_ = d.written;
            log_info("funeos: svc: %s stage %u open at %llu\n", stage_claim_.id.c_str(), stage_.seq,
                     (unsigned long long)d.written);
        }
        rev_++;
        break;
    case Job::StageData:
        stage_jobs_--;
        stage_.queued -= (uint32_t)std::min<uint64_t>(d.size, stage_.queued);
        if (stage_.open)
            stage_.have = d.written;
        if (d.stage != SvcStageErr::Ok && stage_.open && stage_.fault == SvcStageErr::Ok)
            stage_.fault = d.stage;
        rev_++;
        break;
    case Job::StageEnd: {
        stage_jobs_--;
        if (!stage_.ending)
            break;
        stage_.have = d.written;
        if (d.stage != SvcStageErr::Ok) {
            stage_.ending = false;
            stage_.err = d.stage;
            stage_.word = svc_stage_error_name(d.stage);
            log_info("funeos: svc: %s stage %u not ended, %s\n", stage_claim_.id.c_str(), stage_.seq,
                     stage_.word.c_str());
            rev_++;
            break;
        }
        stage_.checking = true;
        Job j;
        j.kind = Job::Check;
        j.id = stage_claim_.id;
        j.key = card_key_;
        j.claim = stage_claim_;
        j.text = SvcStager::path(dir_of(card_dir_), SvcStage::Link);
        post(std::move(j));
        break;
    }
    case Job::StageDrop:
        stage_jobs_--;
        break;
    case Job::Check: {
        stage_.ending = stage_.checking = false;
        if (holding_ || !card_ok() || stage_lost_ || d.key != card_key_) {
            stage_.err = SvcStageErr::NoCard;
            stage_.word = svc_stage_error_name(SvcStageErr::NoCard);
            log_info("funeos: svc: %s stage %u not checked, %s\n", stage_claim_.id.c_str(), stage_.seq,
                     stage_.word.c_str());
            rev_++;
            break;
        }
        if (d.sig != SvcSig::Ok) {
            stage_unlink();
            SvcInstallResult res;
            res.id = d.id;
            res.word = install_word(d.sig);
            if (const char* w = svc_fit_word(d.manifest, d.fit))
                res.fit_word = w;
            stage_.word = res.word;
            stage_.sig = d.sig;
            log_info("funeos: svc: %s stage %u refused, %s\n", d.id.c_str(), stage_.seq, res.word.c_str());
            stage_result(d.id, stage_claim_.version, SvcStageEnd::Refused, res.word, stage_.seq);
            installs_out_.push_back(std::move(res));
            rev_++;
            break;
        }
        if (!apps_) {
            stage_unlink();
            stage_.err = SvcStageErr::Off;
            stage_.word = kSvcAppsOff;
            stage_result(d.id, stage_claim_.version, SvcStageEnd::Refused, kSvcAppsOff, stage_.seq);
            rev_++;
            break;
        }
        stage_.asked = true;
        SvcAsk a;
        a.id = d.id;
        a.name = d.name;
        a.version = d.version;
        a.size = d.size;
        memcpy(a.sha, d.sha, sig::kShaLen);
        memcpy(a.key, d.key_id, sig::kIdLen);
        a.until = now + o_.confirm_ms;
        a.store_format = d.store_format;
        a.stage = stage_.seq;
        asks_.push_back(a);
        log_info("funeos: svc: %s stage %u version %u checked, asks\n", a.id.c_str(), a.stage, a.version);
        rev_++;
        break;
    }
    case Job::StoreCopy: {
        auto it = pends_.find(d.id);
        if (it == pends_.end()) {
            Job x;
            x.kind = Job::StoreDrop;
            x.id = d.id;
            post(std::move(x));
            break;
        }
        if (!d.ok) {
            SvcInstallResult res;
            res.id = d.id;
            res.file = it->second.file;
            res.word = "io";
            if (it->second.staged)
                stage_result(d.id, it->second.claim.version, SvcStageEnd::Refused, res.word, it->second.stage);
            installs_out_.push_back(std::move(res));
            pend_erase(d.id);
            slot(d.id).retry_at = now;
            rev_++;
            break;
        }
        it->second.copied = true;
        it->second.posted = false;
        post_install(d.id, it->second, now);
        break;
    }
    case Job::StoreRestore:
    case Job::StoreDrop: {
        if (d.kind == Job::StoreRestore && restoring_.erase(d.id))
            slot(d.id).retry_at = now;
        post_list();
        rev_++;
        break;
    }
    default:
        break;
    }
}

void SvcManager::gone_mark(const std::string& id, const Slot& s)
{
    bool g = hubs_.count(id) && !early_.count(id) && (s.stopped || s.refused) && !pends_.count(id);
    bool was = gone_.count(id) != 0;
    if (g == was)
        return;
    fa::gone_stream(id + ":", g);
    if (g)
        gone_.insert(id);
    else
        gone_.erase(id);
    hub_failed(id, g);
}

void SvcManager::hub_failed(const std::string& id, bool on)
{
    auto h = hubs_.find(id);
    if (h != hubs_.end())
        h->second->set_failed(on);
}

void SvcManager::apps_poll(int64_t now)
{
    for (const auto& e : slots_)
        gone_mark(e.first, e.second);
    uint32_t vg = o_.verifier ? o_.verifier->gen() : 0;
    if (listed_ && vg != verifier_gen_) {
        verifier_gen_ = vg;
        post_list();
    }
    if (!o_.installs)
        return;
    bool want = listed_ && cleaned_ && card_ok() && started_;
    bool edge = want && (!apps_edge_ || apps_key_ != card_key_);
    apps_edge_ = want;
    apps_key_ = card_key_;
    if (edge)
        scan_apps(now);
    if (!card_ok() && !offers_.empty()) {
        offers_.clear();
        rev_++;
    }
    if (!installing_.empty()) {
        uint64_t p = progress_done_.load();
        if (p != progress_shown_ && (progress_at_ < 0 || now - progress_at_ >= o_.progress_ms)) {
            progress_shown_ = p;
            progress_at_ = now;
            rev_++;
        }
    }
    size_t n = asks_.size();
    for (auto it = asks_.begin(); it != asks_.end();)
        if (now >= it->until) {
            stage_unlink();
            stage_.asked = false;
            stage_result(it->id, it->version, SvcStageEnd::Declined, "expired", it->stage);
            it = asks_.erase(it);
        } else {
            ++it;
        }
    if (asks_.size() != n)
        rev_++;
    for (auto& e : pends_) {
        const std::string& id = e.first;
        Pend& p = e.second;
        if (p.posted)
            continue;
        Run* r = run_of(id);
        Slot& s = slot(id);
        bool keep = (s.needs & kSvcNeedKeep) != 0;
        auto h = hubs_.find(id);
        if (!r && !keep && !p.due) {
            post_install(id, p, now);
            continue;
        }
        if (!p.due) {
            p.due = true;
            p.due_at = now;
            if (h != hubs_.end())
                h->second->hold(true);
            if (p.staged && r)
                stage_result(id, p.claim.version, SvcStageEnd::UpdatePending, "update pending", p.stage);
            rev_++;
        }
        bool open = h != hubs_.end() && h->second->wanting() > 0;
        bool late = now - p.due_at >= o_.update_deadline_ms;
        if (r) {
            if (r->m.kind == sp::val::KIND::canvas)
                continue;
            if (!p.asked && (r->feats >> sp::feature::updateWait & 1) && r->phase == SvcPhase::Ready) {
                LinkWriter w;
                w.flag(sp::tag::SET_UPDATE::due, true);
                send(*r, sp::msg::SET_UPDATE, 0, 0, w);
                p.asked = true;
            }
            bool waits = r->job && (r->feats >> sp::feature::updateWait & 1);
            if (p.quit_gen != r->gen && ((!open && !waits) || late)) {
                stop(*r, "update", sp::val::QUIT_REASON::update, false, now);
                p.quit = true;
                p.quit_gen = r->gen;
            }
            continue;
        }
        post_install(id, p, now);
    }
}

void SvcManager::apps_exit(const std::string& id, bool counted, bool stopped, int64_t now)
{
    (void)now;
    if (!windows_.count(id) || counted || stopped)
        return;
    windows_.erase(id);
    copies_.erase(id);
    Job j;
    j.kind = Job::StoreDrop;
    j.id = id;
    j.update = true;
    post(std::move(j));
}

void SvcManager::apps_wiped(const std::string& id)
{
    auto p = pends_.find(id);
    bool copying = p != pends_.end() && p->second.hold && p->second.posted && !p->second.copied;
    if (p != pends_.end())
        p->second.hold = false;
    if (!copying && !copies_.count(id) && !path_exists(o_.paths.dir + "/" + id + ".store.prev"))
        return;
    copies_.erase(id);
    Job j;
    j.kind = Job::StoreDrop;
    j.id = id;
    post(std::move(j));
}

std::vector<SvcOffer> SvcManager::offers() const { return offers_; }

uint32_t SvcManager::install_card(const std::string& file, int64_t now, std::string* why)
{
    (void)now;
    auto o = std::find_if(offers_.begin(), offers_.end(), [&](const SvcOffer& x) { return x.file == file; });
    const char* no = !o_.installs ? "no installs"
                     : !apps_ ? "off"
                     : o == offers_.end() ? "no offer"
                     : removing_.count(o->id) ? "removing"
                     : pends_.count(o->id) || listing_.count(o->id) ? "pending"
                     : !o->misfit.empty() ? "misfit"
                                          : nullptr;
    if (no && why)
        *why = no;
    if (no && strcmp(no, "misfit"))
        return 0;
    if (!o->misfit.empty()) {
        SvcInstallResult res;
        res.id = o->id;
        res.file = file;
        res.word = "fit";
        res.fit_word = o->misfit;
        installs_out_.push_back(std::move(res));
        rev_++;
        return 0;
    }
    Pend p;
    p.file = file;
    p.claim.id = o->id;
    p.claim.version = o->version;
    p.claim.size = o->size;
    p.claim.has_sha = true;
    memcpy(p.claim.sha, o->sha, sig::kShaLen);
    uint32_t have = 0;
    p.hold = installed_ids_.count(o->id) && read_format(o_.paths.dir + "/" + o->id + ".format", have) && have &&
             o->store_format > have;
    pends_[o->id] = p;
    rev_++;
    return 1;
}

bool SvcManager::remove_app(const std::string& id, bool all, int64_t now)
{
    if (!o_.installs || !installed_ids_.count(id) || removing_.count(id))
        return false;
    removing_.insert(id);
    pend_erase(id);
    if (Run* r = run_of(id))
        stop(*r, "remove", sp::val::QUIT_REASON::user, false, now);
    Job j;
    j.kind = Job::Remove;
    j.id = id;
    j.all = all;
    post(std::move(j));
    rev_++;
    return true;
}

std::vector<SvcInstallResult> SvcManager::take_installs()
{
    std::vector<SvcInstallResult> v;
    v.swap(installs_out_);
    return v;
}

bool SvcManager::app_icon(const std::string& id, std::string& png) const
{
    return o_.installs && installed_ids_.count(id) && o_.installs->icon(id, png);
}

SvcStageErr SvcManager::stage_begin(const SvcClaim& c)
{
    if (!apps_)
        return SvcStageErr::Off;
    if (!o_.installs || !card_ok() || card_dir_.empty())
        return SvcStageErr::NoCard;
    bool pend = std::any_of(pends_.begin(), pends_.end(), [](const auto& e) { return e.second.staged; });
    if (stage_.opening || stage_.open || stage_.ending || stage_.checking || stage_jobs_ || !asks_.empty() || pend)
        return SvcStageErr::Busy;
    Job j;
    j.kind = Job::StageBegin;
    j.claim = c;
    j.key = card_key_;
    j.card_dir = dir_of(card_dir_);
    if (!post(std::move(j)))
        return SvcStageErr::Io;
    stage_jobs_++;
    stage_ = SvcStageView();
    stage_lost_ = false;
    stage_.opening = true;
    stage_.seq = ++stage_seq_;
    stage_claim_ = c;
    return SvcStageErr::Ok;
}

SvcStageErr SvcManager::stage_data(uint64_t off, const uint8_t* p, size_t n)
{
    if (!stage_.open)
        return SvcStageErr::Claim;
    if (stage_.fault != SvcStageErr::Ok)
        return stage_.fault;
    if (off != stage_next_ || n > stage_claim_.size - off)
        return SvcStageErr::Offset;
    if ((uint64_t)stage_.queued + n > kSvcStageQueueMax)
        return SvcStageErr::Queue;
    Job j;
    j.kind = Job::StageData;
    j.size = off;
    j.key = card_key_;
    j.blob.assign(p, p + n);
    if (!post(std::move(j)))
        return SvcStageErr::Io;
    stage_jobs_++;
    stage_.queued += (uint32_t)n;
    stage_next_ = off + n;
    return SvcStageErr::Ok;
}

SvcStageErr SvcManager::stage_end(int64_t)
{
    if (!stage_.open)
        return SvcStageErr::Claim;
    if (stage_.fault != SvcStageErr::Ok)
        return stage_.fault;
    if (stage_next_ != stage_claim_.size)
        return SvcStageErr::Offset;
    Job j;
    j.kind = Job::StageEnd;
    if (!post(std::move(j)))
        return SvcStageErr::Io;
    stage_jobs_++;
    stage_.open = false;
    stage_.ending = true;
    return SvcStageErr::Ok;
}

void SvcManager::stage_drop(bool all)
{
    bool live = stage_.opening || stage_.open || stage_.ending || stage_jobs_, checking = stage_.checking;
    uint32_t seq = stage_.seq;
    stage_ = SvcStageView();
    stage_.checking = checking;
    if (checking)
        stage_.seq = seq;
    if (!live) {
        if (all)
            stage_unlink();
        return;
    }
    Job j;
    j.kind = Job::StageDrop;
    j.all = all && card_ok();
    j.key = card_key_;
    j.card_dir = card_dir_.empty() ? std::string() : dir_of(card_dir_);
    if (post(std::move(j)))
        stage_jobs_++;
}

void SvcManager::stage_unlink()
{
    if (!card_ok() || card_dir_.empty())
        return;
    Job j;
    j.kind = Job::StageDrop;
    j.all = true;
    j.key = card_key_;
    j.card_dir = dir_of(card_dir_);
    if (post(std::move(j)))
        stage_jobs_++;
}

void SvcManager::stage_close() { stage_drop(!apps_); }

SvcStageView SvcManager::stage_view() const
{
    SvcStageView v = stage_;
    v.jobs = stage_jobs_;
    return v;
}

std::vector<SvcStageResult> SvcManager::take_stage_results()
{
    std::vector<SvcStageResult> out;
    out.swap(stage_out_);
    return out;
}

void SvcManager::stage_result(const std::string& id, uint32_t version, SvcStageEnd end, const std::string& word,
                              uint32_t stage)
{
    stage_out_.erase(std::remove_if(stage_out_.begin(), stage_out_.end(),
                                    [&](const SvcStageResult& x) { return x.id == id; }),
                     stage_out_.end());
    if (stage_out_.size() >= kSvcStageResultsMax)
        stage_out_.erase(stage_out_.begin());
    SvcStageResult r;
    r.id = id;
    r.version = version;
    r.end = end;
    r.word = word;
    r.stage = stage;
    stage_out_.push_back(std::move(r));
    rev_++;
}

std::vector<SvcAsk> SvcManager::asks() const { return asks_; }

bool SvcManager::confirm(const std::string& id, const uint8_t* sha, bool yes, int64_t now)
{
    auto a = std::find_if(asks_.begin(), asks_.end(),
                          [&](const SvcAsk& x) { return x.id == id && !memcmp(x.sha, sha, sig::kShaLen); });
    if (a == asks_.end() || now >= a->until)
        return false;
    SvcAsk ask = *a;
    asks_.erase(a);
    stage_.asked = false;
    rev_++;
    if (!yes) {
        stage_unlink();
        stage_result(ask.id, ask.version, SvcStageEnd::Declined, "declined", ask.stage);
        return true;
    }
    if (pends_.count(ask.id) || removing_.count(ask.id)) {
        stage_unlink();
        SvcInstallResult res;
        res.id = ask.id;
        res.word = "busy";
        stage_result(ask.id, ask.version, SvcStageEnd::Refused, res.word, ask.stage);
        installs_out_.push_back(std::move(res));
        return false;
    }
    Pend p;
    p.file = SvcStager::path(dir_of(card_dir_), SvcStage::Link);
    p.staged = true;
    p.claim.id = ask.id;
    p.claim.version = ask.version;
    p.claim.size = ask.size;
    p.claim.has_sha = true;
    memcpy(p.claim.sha, ask.sha, sig::kShaLen);
    p.stage = ask.stage;
    uint32_t have = 0;
    p.hold = installed_ids_.count(ask.id) && read_format(o_.paths.dir + "/" + ask.id + ".format", have) && have &&
             ask.store_format > have;
    pends_[ask.id] = p;
    return true;
}

}
