#include "glclient.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <climits>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <set>
#include <dirent.h>
#include <fcntl.h>
#include <linux/sync_file.h>
#include <sys/ioctl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#include "../core/crash.h"
#include "../core/log.h"
#include "../core/logevent.h"
#include "../core/memledger.h"
#include "../lib/util.h"
#include "../svc/spawn.h"

namespace fd {

namespace gp = glproto;

namespace {

constexpr int kFenceLines = 1024;

int64_t mono_ns()
{
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}

pid_t reap_nohang(pid_t pid, int* st) { return waitpid(pid, st, WNOHANG); }

bool exists(const std::string& p)
{
    struct stat st;
    return lstat(p.c_str(), &st) == 0;
}

const char* node_open()
{
    DIR* d = opendir("/proc/self/fd");
    if (!d)
        return nullptr;
    const char* found = nullptr;
    while (dirent* e = readdir(d)) {
        if (e->d_name[0] == '.')
            continue;
        char path[320], link[128] = {};
        snprintf(path, sizeof path, "/proc/self/fd/%s", e->d_name);
        if (readlink(path, link, sizeof link - 1) > 0)
            for (const char* n : board::kGlPlayerRefuse)
                if (!strcmp(link, n))
                    found = n;
    }
    closedir(d);
    return found;
}

[[maybe_unused]] bool fd_writes(const char* fd_dir, const char* fd)
{
    std::string s = read_small(std::string(fd_dir) + "info/" + fd);
    size_t at = s.find("flags:");
    unsigned flags = 0;
    return at == std::string::npos || sscanf(s.c_str() + at, "flags: %o", &flags) != 1 ||
           (flags & O_ACCMODE) != O_RDONLY;
}

[[maybe_unused]] std::string node_held()
{
    DIR* d = opendir("/proc");
    if (!d)
        return std::string("/proc not read: ") + strerror(errno);
    std::string found;
    long self = (long)getpid();
    while (dirent* e = readdir(d)) {
        if (!found.empty())
            break;
        if (e->d_name[0] < '1' || e->d_name[0] > '9' || atol(e->d_name) == self)
            continue;
        char dir[64];
        snprintf(dir, sizeof dir, "/proc/%s/fd", e->d_name);
        DIR* f = opendir(dir);
        if (!f)
            continue;
        while (dirent* x = readdir(f)) {
            if (x->d_name[0] == '.')
                continue;
            char path[320], link[128] = {};
            snprintf(path, sizeof path, "%s/%s", dir, x->d_name);
            if (readlink(path, link, sizeof link - 1) > 0)
                for (const char* n : board::kGlHelperNodes)
                    if (!strcmp(link, n) && fd_writes(dir, x->d_name))
                        found = std::string(n) + " is open for writing in pid " + e->d_name + " (" +
                                trim(read_small(std::string("/proc/") + e->d_name + "/comm")) + ")";
        }
        closedir(f);
    }
    closedir(d);
    return found;
}

std::string sock_sizes(const int* sv, int want)
{
    for (int k = 0; k < 2; k++)
        for (auto [force, opt] : {std::pair{SO_SNDBUFFORCE, SO_SNDBUF}, std::pair{SO_RCVBUFFORCE, SO_RCVBUF}}) {
            int got = 0;
            socklen_t n = sizeof got;
            if (setsockopt(sv[k], SOL_SOCKET, force, &want, sizeof want) != 0 ||
                getsockopt(sv[k], SOL_SOCKET, opt, &got, &n) != 0)
                return std::string("socket buffers: ") + strerror(errno);
            if (got < 0 || (size_t)got < kGlSockNeed)
                return std::string(opt == SO_SNDBUF ? "SO_SNDBUF " : "SO_RCVBUF ") + std::to_string(got) + " under " +
                       std::to_string(kGlSockNeed);
        }
    return "";
}

}

const char* gl_fault_name(GlFault f)
{
    switch (f) {
    case GlFault::None:
        return "none";
    case GlFault::Refused:
        return "off";
    case GlFault::Init:
        return "init failed";
    case GlFault::Exit:
        return "helper exit";
    case GlFault::Hung:
        return "hung";
    case GlFault::Bad:
        return "bad reply";
    }
    return "?";
}

const char* gl_refuse_name(GlRefuse r)
{
    switch (r) {
    case GlRefuse::None:
        return "taken";
    case GlRefuse::NotUp:
        return "not up";
    case GlRefuse::Full:
        return "in flight full";
    case GlRefuse::Known:
        return "a known seq";
    case GlRefuse::Bad:
        return "frame refused";
    case GlRefuse::Spans:
        return "spans refused";
    case GlRefuse::NoTail:
        return "no tail";
    case GlRefuse::Pend:
        return "pend not on flash";
    case GlRefuse::Again:
        return "send EAGAIN";
    case GlRefuse::Send:
        return "send error";
    }
    return "?";
}

bool gl_execs(mode_t mode, uid_t fu, gid_t fg, uid_t uid, gid_t gid)
{
    if (fu == uid)
        return mode & S_IXUSR;
    if (fg == gid)
        return mode & S_IXGRP;
    return mode & S_IXOTH;
}

int gl_read_count(const std::string& path)
{
    std::vector<uint8_t> b;
    if (!read_file(path, b, 64))
        return 0;
    std::string s(b.begin(), b.end());
    char* end = nullptr;
    long v = strtol(s.c_str(), &end, 10);
    return end != s.c_str() && v > 0 && v < INT_MAX ? (int)v : 0;
}

bool gl_write_down(const std::string& data_dir, const std::string& boot_id)
{
    std::vector<uint8_t> b;
    if (!read_file(boot_id, b, 64))
        return false;
    std::string id(b.begin(), b.end());
    id = id.substr(0, id.find('\n')) + "\n";
    return id.size() > 1 && write_atomic(data_dir + "/shutdown.id", id.data(), id.size(), "", board::kDataMode);
}

static_assert((board::kGlOwnCopy && board::kGlUpSpans == 0) == (board::kGlOwnCopyPermille > 0),
              "a board with owned copies counts them in the helper's address space, and only such a board does");
static_assert(!board::kGlOwnCopy || board::kDisplay != board::Display::Fbdev,
              "the scan copy window's layers are not in the owned copy count, so an fbdev board has no owned copies");

uint64_t gl_as_bytes(uint64_t pool_kb, uint64_t owned_kb)
{
    uint64_t own_kb = owned_kb * board::kGlOwnCopyPermille / 1000;
    return std::max(kGlAsBytes, (board::kGlAsBaseKb + pool_kb + own_kb + 32768) << 10);
}

bool gl_write_count(const std::string& path, int v)
{
    std::string s = std::to_string(v) + "\n";
    return write_atomic(path, s.data(), s.size());
}

namespace {

std::string first_line(const std::string& path)
{
    FILE* f = fopen(path.c_str(), "re");
    if (!f)
        return "";
    char b[256] = {};
    bool got = fgets(b, sizeof b, f) != nullptr;
    fclose(f);
    std::string s = got ? b : "";
    return s.substr(0, s.find('\n'));
}

std::string spawn_step(const std::string& log)
{
    std::string s = first_line(log);
    if (s.compare(0, 14, "funeos: spawn ") != 0)
        return "";
    for (char& c : s)
        if ((unsigned char)c < 0x20 || (unsigned char)c > 0x7e)
            c = '?';
    return ", " + s.substr(8);
}

std::vector<std::string> lines_of(const std::string& path)
{
    std::vector<uint8_t> b;
    std::vector<std::string> out;
    if (!read_file(path, b, 1 << 20))
        return out;
    std::string s(b.begin(), b.end());
    for (size_t at = 0; at < s.size();) {
        size_t e = s.find('\n', at);
        out.push_back(s.substr(at, e == std::string::npos ? std::string::npos : e - at));
        at = e == std::string::npos ? s.size() : e + 1;
    }
    return out;
}

constexpr int kReapStepMs = 5, kReapSteps = 20;

const char* exit_word(int code)
{
    switch (code) {
    case 0:
        return "a clean end";
    case 1:
        return "its start failed";
    case 2:
        return "not started by the player";
    case 3:
        return "a message it did not take";
    case 4:
        return "its answer was not sent";
    case 5:
        return "a fence wait failed";
    case 6:
        return "a copy of a picture failed";
    }
    return code >= 108 && code <= 138 ? "a step of its spawn" : "no known code";
}

const char* done_word(uint32_t err)
{
    return err == gp::kLost       ? " (context lost)"
           : err == gp::kErrFence ? " (no fence)"
           : err == gp::kErrEgl   ? " (swap failed)"
                                  : "";
}

const char* role_name(gp::Role r)
{
    return r == gp::Role::Target ? "target" : r == gp::Role::Group ? "group" : r == gp::Role::Dump ? "dump" : "layer";
}

std::string log_word(const std::string& w)
{
    size_t s = w.find('/');
    bool ratio = s != std::string::npos && s > 0 && s == w.rfind('/') && isdigit((unsigned char)w[s - 1]);
    if (s != std::string::npos && !ratio)
        return "(path)";
    size_t run = 0;
    bool alpha = false, zero_x = false;
    for (size_t i = 0; i <= w.size(); i++) {
        if (i < w.size() && isxdigit((unsigned char)w[i])) {
            zero_x = run ? zero_x : i >= 2 && (w[i - 1] == 'x' || w[i - 1] == 'X') && w[i - 2] == '0';
            alpha = alpha || !isdigit((unsigned char)w[i]);
            run++;
            continue;
        }
        if (run > 4 && (zero_x || (run > 6 && alpha)))
            return "(hex)";
        run = 0;
        alpha = false;
    }
    return w;
}

std::string log_words(const std::string& l)
{
    std::string s;
    for (size_t at = 0; at < l.size();) {
        size_t e = std::min(l.find(' ', at), l.size());
        s += (s.empty() ? "" : " ") + log_word(l.substr(at, e - at));
        at = e + 1;
    }
    return s;
}

std::vector<std::string> log_end(const std::string& path)
{
    constexpr size_t kLines = 6, kWide = 160;
    std::vector<std::string> out;
    for (std::string l : lines_of(path)) {
        if (l.compare(0, 8, "crash 1 ") == 0)
            break;
        if (l.compare(0, 11, "funeos-gl: ") == 0)
            l = l.substr(11);
        std::string s = log_words(l);
        for (char& c : s)
            c = (unsigned char)c < 0x20 || (unsigned char)c > 0x7e ? '_' : c;
        if (s.empty())
            continue;
        out.push_back(s.substr(0, kWide));
        if (out.size() > kLines)
            out.erase(out.begin());
    }
    return out;
}

bool galcore_name(const std::string& s)
{
    return s.find("gck") != std::string::npos || s.find("gcv") != std::string::npos ||
           s.find("galcore") != std::string::npos;
}

bool galcore_wait(const std::string& hang_log)
{
    std::vector<std::string> ls = lines_of(hang_log);
    if (ls.empty())
        return true;
    std::set<std::string> d;
    bool dump = false;
    for (const std::string& l : ls) {
        char tid[32] = {}, name[64] = {}, st[8] = {}, wchan[128] = {};
        if (sscanf(l.c_str(), "hang task %31s %63s %7s %127s", tid, name, st, wchan) == 4) {
            dump = true;
            if (!strcmp(st, "D")) {
                d.insert(tid);
                if (galcore_name(wchan))
                    return true;
            }
            continue;
        }
        if (sscanf(l.c_str(), "hang stack %31s", tid) == 1 && d.count(tid) && galcore_name(l))
            return true;
    }
    return !dump;
}

bool fence_kind_ok(int fd, std::string& kind)
{
    char path[64], link[128] = {};
    snprintf(path, sizeof path, "/proc/self/fd/%d", fd);
    ssize_t n = readlink(path, link, sizeof link - 1);
    kind = n > 0 ? link : "";
    return kind.compare(0, 11, "anon_inode:") == 0;
}

std::string hung_tasks(pid_t pid)
{
    const std::string dir = "/proc/" + std::to_string((int)pid) + "/task", cut_line = "gl hung cut\n";
    DIR* d = opendir(dir.c_str());
    if (!d)
        return std::string("gl hung tasks unread: ") + strerror(errno) + "\n";
    std::string out;
    bool cut = false;
    auto put = [&](const std::string& l) {
        if (cut || out.size() + l.size() + 1 + cut_line.size() > crash::kHungCap) {
            cut = true;
            return;
        }
        for (char c : l)
            out += (unsigned char)c < 0x20 || c == 0x7f ? '_' : c;
        out += '\n';
    };
    while (dirent* e = readdir(d)) {
        if (e->d_name[0] < '1' || e->d_name[0] > '9')
            continue;
        std::string tid = e->d_name, t = dir + "/" + tid, s = read_small(t + "/stat");
        size_t b = s.rfind(") ");
        std::string w = trim(read_small(t + "/wchan"));
        std::string st = b != std::string::npos && b + 2 < s.size() ? s.substr(b + 2, 1) : "?";
        put("gl hung task " + tid + " " + st + " " + (w.empty() ? "?" : w));
        std::string k = read_small(t + "/stack");
        if (k.empty())
            put("gl hung stack " + tid + " unread");
        for (size_t i = 0; i < k.size();) {
            size_t n = k.find('\n', i);
            std::string l = trim(k.substr(i, n == std::string::npos ? std::string::npos : n - i));
            if (!l.empty())
                put("gl hung stack " + tid + " " + l);
            i = n == std::string::npos ? k.size() : n + 1;
        }
    }
    closedir(d);
    if (cut)
        out += cut_line;
    return out;
}

}

GlClient::GlClient(GlConfig c) : cfg_(std::move(c))
{
    frames_.reserve(kGlInFlight);
    if (!cfg_.clock)
        cfg_.clock = mono_ns;
    if (!cfg_.reap)
        cfg_.reap = reap_nohang;
    if (!cfg_.sock_send)
        cfg_.sock_send = ::sendmsg;
    pend_id_ = first_line(cfg_.boot_id);
    if constexpr (board::kGlLoss != board::GlLoss::End)
        fail_n_ = fails();
}

GlClient::~GlClient()
{
    stop();
    files();
    {
        std::lock_guard<std::mutex> l(wmu_);
        wquit_ = true;
    }
    wcv_.notify_all();
    if (wr_.joinable())
        wr_.join();
    close_fences();
    if (sock_ >= 0)
        ::close(sock_);
}

int64_t GlClient::now() const { return cfg_.clock(); }

bool GlClient::refuse(const std::string& why, const char* mark)
{
    state_ = GlState::Gone;
    fault_ = GlFault::Refused;
    why_ = why;
    mark_ = mark;
    fprintf(stderr, "funeos: gl off: %s\n", why.c_str());
    return false;
}

int GlClient::fails() const
{
    std::string s = first_line(fail_path());
    size_t sp = s.find(' ');
    if (!cfg_.version.empty() && (sp == std::string::npos || s.substr(sp + 1) != cfg_.version))
        return 0;
    return gl_read_count(fail_path());
}

std::string GlClient::count_line(int n) const
{
    return std::to_string(n) + (cfg_.version.empty() ? "" : " " + cfg_.version) + "\n";
}

std::string GlClient::exempt(const std::string& id) const
{
    if constexpr (board::kGlLoss == board::GlLoss::End) {
        return "";
    } else {
        if (first_line(down_path()) == id)
            return "a clean shutdown";
        std::string dr = first_line(cfg_.data_dir + "/dreboot");
        size_t sp = dr.find(' ');
        if (sp != std::string::npos && dr.substr(sp + 1) == id && !galcore_wait(cfg_.data_dir + "/hang.log"))
            return "a launcher reboot with no galcore wait";
        return "";
    }
}

bool GlClient::write_pend()
{
    well_ = false;
    std::string s = pend_line();
    if (!write_atomic(pend_path(), s.data(), s.size(), "", board::kDataMode))
        return false;
    pend_on_ = true;
    return true;
}

void GlClient::files()
{
    if constexpr (board::kGlLoss != board::GlLoss::End) {
        int64_t t = now();
        std::unique_lock<std::mutex> l(wmu_);
        int pend = -1;
        std::string fail;
        if (pend_drop_.exchange(false) && pend_on_) {
            pend = 0;
            pend_on_ = false;
        }
        if (live_) {
            if (pend_on_ && inflight_ == 0 && t - busy_at_ >= cfg_.quiet_ns) {
                pend = 0;
                pend_on_ = false;
            }
            int64_t f = first_done_;
            if (!well_ && f >= 0 && t - f >= cfg_.well_ns && clean_ >= cfg_.well_frames) {
                well_ = true;
                if (pend_on_)
                    pend = 1;
                if (fail_n_ > 0)
                    fail = count_line(fail_n_ = 0);
            }
        }
        if (pend >= 0 || !fail.empty())
            want_locked(pend, std::move(fail));
    }
}

void GlClient::want_locked(int pend, std::string fail)
{
    if (!cfg_.writer) {
        apply(pend, fail);
        return;
    }
    if (pend >= 0)
        want_pend_ = pend;
    if (!fail.empty())
        want_fail_ = std::move(fail);
    if (!wr_.joinable())
        wr_ = std::thread([this] { writer(); });
    wcv_.notify_all();
}

void GlClient::apply(int pend, const std::string& fail)
{
    if (cfg_.write_hook)
        cfg_.write_hook();
    if (!fail.empty() && !write_atomic(fail_path(), fail.data(), fail.size(), "", board::kDataMode))
        fprintf(stderr, "funeos: gl %s not written: %s\n", fail_path().c_str(), strerror(errno));
    if (pend == 1) {
        std::string s = pend_line();
        if (!write_atomic(pend_path(), s.data(), s.size(), "", board::kDataMode))
            fprintf(stderr, "funeos: gl %s not written: %s\n", pend_path().c_str(), strerror(errno));
    }
    if (pend == 0) {
        unlink(pend_path().c_str());
        fsync_dir(cfg_.data_dir);
    }
}

void GlClient::writer()
{
    crash::ThreadStack ts;
    std::unique_lock<std::mutex> l(wmu_);
    for (;;) {
        wcv_.wait(l, [this] { return wquit_ || want_pend_ >= 0 || !want_fail_.empty(); });
        if (want_pend_ < 0 && want_fail_.empty())
            return;
        int pend = want_pend_;
        std::string fail = std::move(want_fail_);
        want_pend_ = -1;
        want_fail_.clear();
        wbusy_ = true;
        l.unlock();
        apply(pend, fail);
        l.lock();
        wbusy_ = false;
        wcv_.notify_all();
    }
}

void GlClient::flush_files()
{
    std::unique_lock<std::mutex> l(wmu_);
    wcv_.wait(l, [this] { return want_pend_ < 0 && want_fail_.empty() && !wbusy_; });
}

bool GlClient::start()
{
    if (state_ != GlState::Off)
        return false;
    if (exists(hung_path()))
        return refuse(hung_path() + " is set", nullptr);
    if (!cfg_.nogpu.empty() && exists(cfg_.nogpu))
        return refuse(cfg_.nogpu + " is set", nullptr);
    if (!cfg_.no_helper.empty())
        return refuse(cfg_.no_helper);
    if (syscall(SYS_gettid) != getpid())
        return refuse("start off the main thread");
    if constexpr (board::kGlLoss != board::GlLoss::End) {
        flush_files();
        int fails = this->fails();
        const std::string& boot = pend_id_;
        bool touched = false;
        if (exists(hang_path())) {
            unlink(hang_path().c_str());
            touched = true;
        }
        if (exists(pend_path())) {
            std::string id = first_line(pend_path());
            std::string why = id == boot ? "" : exempt(id);
            if (id != boot && why.empty() && read_small(pend_path()) == id + "\ndrawn\n")
                why = "a reset or a power off, well after its first frames";
            if (id != boot && why.empty()) {
                fails++;
                std::string s = count_line(fails);
                if (!write_atomic(fail_path(), s.data(), s.size(), "", board::kDataMode))
                    return refuse(fail_path() + " not written: " + strerror(errno));
                fprintf(stderr, "funeos: gl %s left by an earlier boot, gpufail %d\n", pend_path().c_str(), fails);
            } else if (id != boot) {
                fprintf(stderr, "funeos: gl %s left by an earlier boot that ended in %s, not counted\n",
                        pend_path().c_str(), why.c_str());
            } else {
                log_info("funeos: gl %s left by a player of this boot, not counted\n", pend_path().c_str());
            }
            unlink(pend_path().c_str());
            touched = true;
        }
        if (first_line(down_path()) == boot) {
            unlink(down_path().c_str());
            touched = true;
        }
        if (touched)
            fsync_dir(cfg_.data_dir);
        fail_n_ = fails;
        if (fails >= 2)
            return refuse("gpufail " + std::to_string(fails) + ", echo 0 > " + fail_path() + " turns it on", "gpufail");
    }
    if (const char* n = node_open())
        return refuse(std::string(n) + " is open in the player", nullptr);
    if constexpr (board::kDisplay == board::Display::Fbdev)
        if (std::string h = node_held(); !h.empty())
            return refuse(h, nullptr);
    int exe = ::open(cfg_.exe.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    struct stat st;
    if (exe < 0 || fstat(exe, &st) != 0 || !S_ISREG(st.st_mode) || (st.st_mode & (S_ISUID | S_ISGID)) ||
        (cfg_.root_owned && (st.st_uid != 0 || (st.st_mode & 022)))) {
        if (exe >= 0)
            ::close(exe);
        return refuse(cfg_.exe + " missing, a link, setuid or not a root owned file closed to others");
    }
    if (cfg_.drop && !gl_execs(st.st_mode, st.st_uid, st.st_gid, cfg_.uid, cfg_.gid)) {
        ::close(exe);
        return refuse(cfg_.exe + " not executable by gl " + std::to_string(cfg_.uid));
    }
    std::string logp = cfg_.run_dir + "/funeos-gl.log";
    rename(logp.c_str(), (logp + ".1").c_str());
    int log = ::open(logp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0600);
    int sv[2] = {-1, -1};
    if (log < 0 || socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sv) != 0) {
        std::string e = strerror(errno);
        ::close(exe);
        if (log >= 0)
            ::close(log);
        return refuse("spawn setup: " + e);
    }
    std::string sz = sock_sizes(sv, cfg_.sock_buf);
    if (!sz.empty()) {
        ::close(exe);
        ::close(log);
        ::close(sv[0]);
        ::close(sv[1]);
        return refuse(sz);
    }
    if constexpr (board::kGlLoss != board::GlLoss::End) {
        if (!write_pend()) {
            std::string e = strerror(errno);
            ::close(exe);
            ::close(log);
            ::close(sv[0]);
            ::close(sv[1]);
            return refuse(pend_path() + " not written: " + e);
        }
    }
    SvcSpawn s;
    s.exe = exe;
    s.ctl = sv[1];
    s.log = log;
    s.uid = cfg_.uid;
    s.gid = cfg_.gid;
    s.drop = cfg_.drop;
    s.no_net = true;
    s.name = "funeos-gl";
    s.limits = {{RLIMIT_AS, cfg_.as_bytes}, {RLIMIT_NOFILE, cfg_.nofile}, {RLIMIT_CORE, 0}, {RLIMIT_FSIZE, kGlLogCap},
                {RLIMIT_NPROC, kGlNproc}};
    s.nice = 0;
    s.oom = board::kGlOom;
    s.env = {"FUNEOS_GL_PPID=" + std::to_string(getpid()), "FUNEOS_GL_LIBS=" + cfg_.libs,
             "FUNEOS_GL_BOARD=" + std::to_string(board::kGlBoard)};
    if constexpr (board::kGlLoader == board::GlLoader::Dl)
        s.env.push_back(std::string("LD_LIBRARY_PATH=") + board::kGlLibDir);
    if (!cfg_.drop)
        s.env.push_back("FUNEOS_GL_ROOT=1");
    if (cfg_.debug)
        s.env.push_back("BGAL_DEBUG=1");
    if (cfg_.slot_read)
        s.env.push_back("FUNEOS_GL_SLOTREAD=1");
    if (!cfg_.version.empty())
        s.env.push_back("FUNEOS_GL_VERSION=" + cfg_.version);
    s.env.insert(s.env.end(), cfg_.env.begin(), cfg_.env.end());
    int64_t t = now();
    pid_t pid = svc_spawn(s);
    int e = errno;
    ::close(exe);
    ::close(log);
    ::close(sv[1]);
    if (pid < 0) {
        ::close(sv[0]);
        unlink(pend_path().c_str());
        pend_on_ = false;
        return refuse(std::string("fork: ") + strerror(e));
    }
    sock_ = sv[0];
    pid_ = pid;
    reaped_ = false;
    if constexpr (board::kGlLoss == board::GlLoss::End) {
        std::string st = first_line("/proc/" + std::to_string(pid) + "/stat"), mark = cfg_.run_dir + "/funeos-gl.pid";
        size_t at = st.rfind(')');
        unsigned long long since = 0;
        if (at == std::string::npos ||
            sscanf(st.c_str() + at + 1,
                   " %*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %*u %*u %*d %*d %*d %*d %*d %*d %llu", &since) != 1) {
            fprintf(stderr, "funeos: gl helper %d start time not read, %s not written\n", (int)pid, mark.c_str());
        } else {
            std::string m = std::to_string(pid) + " " + std::to_string(since) + " " + std::to_string(cfg_.uid) + " " +
                            std::to_string(cfg_.reap_ns / 1000000) + "\n";
            if (!write_atomic(mark, m.data(), m.size()))
                fprintf(stderr, "funeos: gl %s not written: %s\n", mark.c_str(), strerror(errno));
        }
    }
    hung_written_ = closed_ = stopping_ = gone_open_ = false;
    sent_ = done_ = Pend{};
    first_done_ = -1;
    clean_ = 0;
    busy_at_ = t;
    inflight_ = 0;
    done_base_ = stats_.done;
    caps_ = made_ = 0;
    making_ = gp::kLates;
    send_errno_ = 0;
    fault_ = GlFault::None;
    why_.clear();
    started_at_ = t;
    init_at_ = t + cfg_.init_ns;
    state_ = GlState::Starting;
    return true;
}

GlRefuse GlClient::send(const void* m, size_t n, int fd)
{
    iovec io{const_cast<void*>(m), n};
    msghdr h{};
    h.msg_iov = &io;
    h.msg_iovlen = 1;
    alignas(cmsghdr) char ctl[CMSG_SPACE(sizeof(int))] = {};
    if (fd >= 0) {
        h.msg_control = ctl;
        h.msg_controllen = sizeof ctl;
        cmsghdr* c = CMSG_FIRSTHDR(&h);
        c->cmsg_level = SOL_SOCKET;
        c->cmsg_type = SCM_RIGHTS;
        c->cmsg_len = CMSG_LEN(sizeof(int));
        memcpy(CMSG_DATA(c), &fd, sizeof fd);
    }
    ssize_t r;
    do
        r = cfg_.sock_send(sock_, &h, MSG_DONTWAIT | MSG_NOSIGNAL);
    while (r < 0 && errno == EINTR);
    if (r == (ssize_t)n)
        return GlRefuse::None;
    return sent_why();
}

GlRefuse GlClient::sent_why()
{
    send_errno_ = errno;
    if (errno == EAGAIN || errno == EWOULDBLOCK)
        return GlRefuse::Again;
    closed_ = errno == EPIPE || errno == ECONNRESET;
    fail(GlFault::Exit, std::string("send: ") + strerror(errno));
    return GlRefuse::Send;
}

void GlClient::fail(GlFault f, const std::string& why)
{
    if (state_ == GlState::Gone)
        return;
    bool init = state_ == GlState::Starting;
    state_ = GlState::Gone;
    fault_ = f;
    why_ = why;
    fprintf(stderr, "funeos: gl %s%s: %s\n", gl_fault_name(f), init ? " at start" : "", why.c_str());
    if (f == GlFault::Hung) {
        stats_.hung++;
        hung_written_ = true;
        int rec = crash::record_fd();
        if (rec >= 0 && pid_ > 0 && !reaped_) {
            std::string s = hung_tasks(pid_);
            crash::write_all(rec, s.data(), s.size());
            if (rec != 2)
                fdatasync(rec);
        }
    } else if (f == GlFault::Exit) {
        stats_.exits++;
    } else if (f == GlFault::Bad) {
        stats_.bad++;
    }
    if ((f == GlFault::Hung && !(cfg_.kEnds && stopping_)) ||
        (board::kGlLoss != board::GlLoss::End && f != GlFault::Refused))
        mark_hung();
    const std::string books = cfg_.kEnds ? gone_work() + gone_memory() : "";
    sever(f == GlFault::Init ? cfg_.init_reap_ns : cfg_.reap_ns);
    if constexpr (board::kGlLoss == board::GlLoss::End) {
        gone_at_ = now();
        for (int i = 0; i < kReapSteps && !reap_try(); i++)
            usleep(kReapStepMs * 1000);
        gone_say(books);
    }
}

std::string GlClient::imp_words(uint32_t id, const Imp& i)
{
    return std::to_string(id) + " " + role_name(i.role) + " " + std::to_string(i.w) + "x" + std::to_string(i.h);
}

std::string GlClient::gone_work() const
{
    const int64_t t = now();
    auto one = [&](const char* what, const Pend& p) {
        char b[160];
        snprintf(b, sizeof b, "%s %u %.24s, %u draws, target %u, %lld ms ago", what, p.seq,
                 *p.name ? p.name : "frame", p.draws, p.target, (long long)((t - p.at) / 1000000));
        return p.seq ? std::string(b) : std::string(what) + " none";
    };
    std::string s = "gl gone work: " + one("sent", sent_) + "; " + one("done", done_);
    auto open = std::find_if(frames_.begin(), frames_.end(), [](const Pend& p) { return !(p.done && p.signaled); });
    if (open != frames_.end())
        s += std::string("; ") + one(open->done ? "fence owed" : "owed", *open);
    s += "; " + std::to_string(frames_.size()) + " in flight, " + std::to_string(stats_.frames) + " sent, up " +
         std::to_string((t - started_at_) / 1000000000) + " s\n";
    size_t acked = 0;
    const std::pair<const uint32_t, Imp>* next = nullptr;
    for (const auto& kv : imps_) {
        acked += kv.second.acked;
        next = !next && !kv.second.acked ? &kv : next;
    }
    if (next)
        s += "gl gone imports: " + std::to_string(acked) + " of " + std::to_string(imps_.size()) + " answered, next " +
             imp_words(next->first, next->second) + "\n";
    return s;
}

std::string GlClient::gone_memory() const
{
    static const char* const keys[] = {"VmSize:", "VmRSS:", "VmSwap:"};
    auto size = [&](const std::string& proc) {
        long kb[3];
        if (!mem::meminfo_kbs((proc + "/status").c_str(), keys, kb, 3))
            return std::string("no longer there");
        return std::to_string(kb[1]) + " kB, swap " + std::to_string(kb[2]) + ", mapped " + std::to_string(kb[0]);
    };
    return "gl gone memory: " + std::to_string(mem::available_kb("/proc/meminfo")) + " kB available; player " +
           size("/proc/self") + "; helper " + size("/proc/" + std::to_string((int)pid_)) + ", limit " +
           std::to_string(cfg_.as_bytes >> 10) + "\n";
}

std::string GlClient::gone_exit() const
{
    if (!reaped_)
        return "not reaped yet";
    if (WIFSIGNALED(exit_))
        return "signal " + std::to_string(WTERMSIG(exit_)) + (closed_ ? ", not" : ",") + " sent by the player";
    int code = WIFEXITED(exit_) ? WEXITSTATUS(exit_) : -1;
    return "exit " + std::to_string(code) + ", " + exit_word(code);
}

void GlClient::gone_say(const std::string& books)
{
    std::string s = std::string("gl gone: ") + gl_fault_name(fault_) + (was_up_ ? "" : " at start") + ": " +
                    log_words(why_).substr(0, 200) + "; helper " + std::to_string((int)pid_) + " " + gone_exit() +
                    "\n" + books;
    std::vector<std::string> tail = log_end(cfg_.run_dir + "/funeos-gl.log");
    size_t n = s.size();
    for (const std::string& l : tail)
        n += l.size() + 14;
    size_t from = 0;
    for (; from < tail.size() && n > crash::kGoneCap; from++)
        n -= tail[from].size() + 14;
    for (; from < tail.size(); from++)
        s += "gl gone log: " + tail[from] + "\n";
    gone_open_ = !reaped_;
    gone_keep_ = !stopping_;
    crash::lines(s, gone_keep_);
}

bool GlClient::reap_try()
{
    if (reaped_ || pid_ <= 0)
        return true;
    int st = 0;
    if (cfg_.reap(pid_, &st) != pid_)
        return false;
    reaped_ = true;
    exit_ = st;
    if (state_ == GlState::Gone)
        pend_drop_ = true;
    if constexpr (board::kGlLoss == board::GlLoss::End)
        unlink((cfg_.run_dir + "/funeos-gl.pid").c_str());
    log_info("funeos: gl helper %d reaped, exit %d signal %d\n", (int)pid_, WIFEXITED(st) ? WEXITSTATUS(st) : -1,
             WIFSIGNALED(st) ? WTERMSIG(st) : 0);
    if (WIFSIGNALED(st)) {
        fprintf(stderr, "funeos: gl helper %d died on signal %d\n", (int)pid_, WTERMSIG(st));
        crash::copy_helper(cfg_.run_dir + "/funeos-gl.log", crash::record_fd());
    }
    if (std::exchange(gone_open_, false))
        crash::lines("gl gone late: helper " + std::to_string((int)pid_) + " " + gone_exit() + ", " +
                         std::to_string((now() - gone_at_) / 1000000) + " ms after\n",
                     gone_keep_);
    return true;
}

void GlClient::sever(int64_t reap)
{
    live_ = false;
    close_fences();
    frames_.clear();
    inflight_ = 0;
    imps_.clear();
    if (sock_ >= 0) {
        ::close(sock_);
        sock_ = -1;
    }
    if (pid_ > 0 && !reaped_)
        ::kill(pid_, SIGKILL);
    reap_win_ = reap;
    reap_until_ = now() + reap_win_;
}

void GlClient::mark_hung()
{
    std::string one = "1\n";
    if (!write_atomic(hung_path(), one.data(), one.size()))
        fprintf(stderr, "funeos: gl: %s not written, the next start takes the gpu\n", hung_path().c_str());
}

void GlClient::close_fences()
{
    for (Pend& p : frames_)
        if (p.fence >= 0) {
            ::close(p.fence);
            p.fence = -1;
            stats_.fences--;
        }
}

void GlClient::on_msg(const unsigned char* m, ssize_t n, int fd)
{
    uint32_t type = 0;
    if (n >= (ssize_t)sizeof type)
        memcpy(&type, m, sizeof type);
    auto bad = [&](const char* what) {
        fail(GlFault::Bad, std::string(what) + " type " + std::to_string(type) + " size " + std::to_string(n));
        if (fd >= 0)
            ::close(fd);
    };
    if (state_ == GlState::Starting) {
        uint32_t proto = 0;
        if (type != gp::kHello || n < (ssize_t)(offsetof(gp::Hello, proto) + sizeof proto) || fd >= 0)
            return bad("no HELLO first");
        memcpy(&proto, m + offsetof(gp::Hello, proto), sizeof proto);
        if (proto != gp::kProto)
            return fail(GlFault::Init, "proto " + std::to_string(proto) + ", want " + std::to_string(gp::kProto));
        if (n != (ssize_t)sizeof(gp::Hello))
            return bad("HELLO size");
        gp::Hello h;
        memcpy(&h, m, sizeof h);
        h.why[sizeof h.why - 1] = 0;
        for (char* c = h.why; *c; c++)
            if ((unsigned char)*c < 0x20 || (unsigned char)*c > 0x7e)
                *c = '?';
        if (h.board != board::kGlBoard)
            return fail(GlFault::Init,
                        "board " + std::to_string(h.board) + ", want " + std::to_string(board::kGlBoard));
        if (h.err)
            return fail(GlFault::Init, "helper " + std::to_string(h.err) + ": " + h.why);
        if ((h.caps & gp::kCapNeed) != gp::kCapNeed)
            return fail(GlFault::Init, "caps " + std::to_string(h.caps));
        caps_ = h.caps;
        state_ = GlState::Up;
        was_up_ = true;
        live_ = true;
        log_info("funeos: gl up pid %d caps %u textures up to %u in %.1f ms\n", (int)pid_, caps_, h.max_tex,
                 (now() - started_at_) / 1e6);
        if (board::kGlUpSpans > 0 && !(caps_ & gp::kCapUnpic))
            fprintf(stderr, "funeos: gl helper is older than the player: rows on a buffer that held a word end it\n");
        return;
    }
    if ((type == gp::kImported || type == gp::kForgotten) && n == (ssize_t)sizeof(gp::Ack) && fd < 0) {
        gp::Ack a;
        memcpy(&a, m, sizeof a);
        auto it = imps_.find(a.id);
        bool forget = type == gp::kForgotten;
        if (it == imps_.end() || it->second.acked != forget || it->second.forgetting != forget)
            return bad("ack for no pending id");
        int64_t next = now() + cfg_.ack_ns;
        for (auto& p : imps_)
            if ((!p.second.acked || p.second.forgetting) && p.second.deadline < next)
                p.second.deadline = next;
        if (forget) {
            imps_.erase(it);
            return;
        }
        if (!a.ok)
            return fail(GlFault::Init, "import refused, " + imp_words(a.id, it->second));
        it->second.acked = true;
        return;
    }
    if (type == gp::kMade && n == (ssize_t)sizeof(gp::Ack) && fd < 0) {
        gp::Ack a;
        memcpy(&a, m, sizeof a);
        if (making_ == gp::kLates || a.id != making_)
            return bad("no such program asked for,");
        const char* name = gp::kLateNames[a.id];
        if (!a.ok)
            return fail(GlFault::Init, std::string("program ") + name + " not made");
        log_event("funeos: gl made %s at %lld ms, in %.1f ms\n", name, (long long)(now() / 1000000),
                  (now() - make_at_) / 1e6);
        made_ |= 1u << a.id;
        making_ = gp::kLates;
        return;
    }
    if constexpr (board::kGlUpSpans > 0)
        if (type == gp::kMissed && n == (ssize_t)sizeof(gp::Missed) && fd < 0) {
            gp::Missed a;
            memcpy(&a, m, sizeof a);
            if (!missed(a))
                bad("missed rows of no layer,");
            return;
        }
    if (type == gp::kDone && n == (ssize_t)sizeof(gp::Done)) {
        gp::Done d;
        memcpy(&d, m, sizeof d);
        auto it = std::find_if(frames_.begin(), frames_.end(), [&](const Pend& p) { return !p.done; });
        if (it == frames_.end() || it->seq != d.seq)
            return bad("DONE out of order");
        constexpr bool want = board::kGlNeed & gp::kCapFence;
        if (want && (!(d.flags & gp::kDoneFence) || fd < 0))
            return bad("DONE without its fence");
        if (!want && fd >= 0) {
            ::close(fd);
            fd = -1;
            stats_.extra_fds++;
        }
        std::string kind;
        if (fd >= 0 && !fence_kind_ok(fd, kind))
            return bad(("fence fd " + kind + " is not an anon inode, DONE").c_str());
        if (fd >= 0 && !fence_named_) {
            fence_named_ = true;
            log_info("funeos: gl fence fd %s\n", kind.c_str());
        }
        if (d.err && !(board::kGlLoss == board::GlLoss::End && gp::err_again(d.err))) {
            if (fd >= 0)
                ::close(fd);
            return fail(GlFault::Bad,
                        "frame " + std::to_string(d.seq) + " error " + std::to_string(d.err) + done_word(d.err));
        }
        if constexpr (board::kGlUpSpans > 0)
            if (!d.err)
                missed_done(d.seq);
        it->err = d.err;
        it->done = true;
        it->done_at = now();
        done_ = *it;
        done_.at = it->done_at;
        if (!it->late && now() >= it->late_at) {
            it->late = true;
            stats_.late++;
        }
        it->fence = fd;
        if (fd >= 0)
            stats_.fences++;
        it->signaled = fd < 0;
        stats_.done++;
        clean_++;
        return;
    }
    bad("unexpected");
}

void GlClient::read_all()
{
    unsigned char* buf = in_;
    while (sock_ >= 0) {
        iovec io{buf, sizeof in_};
        msghdr h{};
        h.msg_iov = &io;
        h.msg_iovlen = 1;
        alignas(cmsghdr) char ctl[CMSG_SPACE(sizeof(int) * 4)];
        h.msg_control = ctl;
        h.msg_controllen = sizeof ctl;
        ssize_t n = recvmsg(sock_, &h, MSG_DONTWAIT | MSG_CMSG_CLOEXEC);
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
            return;
        if (n <= 0) {
            closed_ = n == 0 || errno == ECONNRESET;
            std::string why = n == 0 ? "socket closed" : std::string("recv: ") + strerror(errno);
            if (state_ == GlState::Starting)
                why += spawn_step(cfg_.run_dir + "/funeos-gl.log");
            fail(GlFault::Exit, why);
            return;
        }
        int fd = -1;
        for (cmsghdr* c = CMSG_FIRSTHDR(&h); c; c = CMSG_NXTHDR(&h, c)) {
            if (c->cmsg_level != SOL_SOCKET || c->cmsg_type != SCM_RIGHTS)
                continue;
            size_t k = (c->cmsg_len - CMSG_LEN(0)) / sizeof(int);
            for (size_t i = 0; i < k; i++) {
                int f;
                memcpy(&f, CMSG_DATA(c) + i * sizeof(int), sizeof f);
                if (fd < 0) {
                    fd = f;
                } else {
                    ::close(f);
                    stats_.extra_fds++;
                }
            }
        }
        if (h.msg_flags & (MSG_CTRUNC | MSG_TRUNC)) {
            fail(GlFault::Bad, "truncated message");
            if (fd >= 0)
                ::close(fd);
            return;
        }
        on_msg(buf, n, fd);
    }
}

void GlClient::service()
{
    if (sock_ >= 0)
        read_all();
    int64_t t = now();
    for (Pend& p : frames_)
        if (p.done && !p.signaled) {
            pollfd q = {p.fence, POLLIN, 0};
            p.signaled = ::poll(&q, 1, 0) == 1 && (q.revents & POLLIN);
            if (p.signaled && log_frames_on())
                fence_say(p, t);
        }
    if (state_ == GlState::Starting && t >= init_at_)
        fail(GlFault::Init, "no HELLO in " + std::to_string(cfg_.init_ns / 1000000) + " ms");
    if (state_ == GlState::Up) {
        for (auto& [id, imp] : imps_)
            if ((!imp.acked || imp.forgetting) && t >= imp.deadline) {
                size_t acked = 0;
                for (const auto& q : imps_)
                    acked += q.second.acked;
                fail(GlFault::Hung, std::string(imp.forgetting ? "FORGET " : "IMPORT ") + std::to_string(id) +
                                        ": no ack in " + std::to_string(cfg_.ack_ns / 1000000) + " ms, " +
                                        std::to_string(acked) + " of " + std::to_string(imps_.size()) + " acked");
                break;
            }
    }
    if (state_ == GlState::Up && making_ != gp::kLates && t >= make_until_)
        fail(GlFault::Hung, std::string("program ") + gp::kLateNames[making_] + ": no answer in " +
                                std::to_string(cfg_.hung_ns / 1000000) + " ms");
    if (state_ == GlState::Up) {
        for (Pend& p : frames_) {
            if (p.done && p.signaled)
                continue;
            if (!p.late && t >= p.late_at) {
                p.late = true;
                stats_.late++;
            }
            if (t >= p.hung_at) {
                fail(GlFault::Hung, "frame " + std::to_string(p.seq) + " not done in " +
                                        std::to_string(cfg_.hung_ns / 1000000) + " ms");
                break;
            }
        }
    }
    if (state_ == GlState::Up && first_done_ < 0 && stats_.done > done_base_)
        first_done_ = t;
    if (sock_ < 0 && pid_ > 0 && !reap_try() && t >= reap_until_ && !hung_written_) {
        hung_written_ = true;
        ::kill(pid_, SIGKILL);
        stats_.hung++;
        mark_hung();
        fprintf(stderr, "funeos: gl helper %d not reaped in %lld ms, GPU off for the boot\n", (int)pid_,
                (long long)(reap_win_ / 1000000));
    }
}

int64_t GlClient::next_deadline() const
{
    int64_t d = INT64_MAX;
    if (state_ == GlState::Starting)
        d = std::min(d, init_at_);
    if (state_ == GlState::Up) {
        for (const auto& kv : imps_)
            if (!kv.second.acked || kv.second.forgetting)
                d = std::min(d, kv.second.deadline);
        if (making_ != gp::kLates)
            d = std::min(d, make_until_);
        for (const Pend& p : frames_)
            if (!(p.done && p.signaled))
                d = std::min(d, p.late ? p.hung_at : p.late_at);
    }
    if (sock_ < 0 && pid_ > 0 && !reaped_ && !hung_written_)
        d = std::min(d, reap_until_);
    return d;
}

void GlClient::poll_fds(std::vector<pollfd>& out) const
{
    if (sock_ >= 0)
        out.push_back({sock_, POLLIN, 0});
    for (const Pend& p : frames_)
        if (p.done && !p.signaled && p.fence >= 0)
            out.push_back({p.fence, POLLIN, 0});
}

void GlClient::pump(int max_ms)
{
    std::vector<pollfd> fds;
    poll_fds(fds);
    int64_t d = next_deadline(), t = now();
    int ms = max_ms;
    if (d != INT64_MAX)
        ms = (int)std::max<int64_t>(0, std::min<int64_t>(max_ms, (d - t + 999999) / 1000000));
    if (sock_ < 0 && (reaped_ || pid_ <= 0) && fds.empty())
        ms = 0;
    if (pid_ > 0 && !reaped_ && sock_ < 0)
        ms = std::min(ms, 2);
    int r;
    do
        r = ::poll(fds.data(), fds.size(), ms);
    while (r < 0 && errno == EINTR);
    service();
}

bool GlClient::wait_up()
{
    while (state_ == GlState::Starting)
        pump(1000);
    return state_ == GlState::Up;
}

bool GlClient::wait_acks()
{
    auto pending = [&] {
        for (const auto& kv : imps_)
            if (!kv.second.acked || kv.second.forgetting)
                return true;
        return false;
    };
    while (state_ == GlState::Up && pending())
        pump(1000);
    return state_ == GlState::Up;
}

bool GlClient::wait_frame(uint32_t seq)
{
    while (state_ == GlState::Up && find(seq) && !complete(seq))
        pump(1000);
    uint32_t target = 0, draws = 0;
    return state_ == GlState::Up && complete(seq) && !failed(seq, target, draws);
}

bool GlClient::import(uint32_t id, int dmabuf, uint32_t w, uint32_t h, uint32_t pitch, uint32_t fourcc, gp::Role role)
{
    if (state_ != GlState::Up || id == 0 ||
        (dmabuf < 0 && (board::kGlUpSpans == 0 || role == gp::Role::Layer || role == gp::Role::Dump)) ||
        imps_.count(id))
        return false;
    gp::Import m;
    m.id = id;
    m.w = w;
    m.h = h;
    m.pitch = pitch;
    m.fourcc = fourcc;
    m.role = role;
    if (send(&m, sizeof m, dmabuf) != GlRefuse::None)
        return false;
    Imp& i = imps_[id];
    i.role = role;
    i.w = w;
    i.h = h;
    i.deadline = now() + cfg_.ack_ns;
    return true;
}

bool GlClient::imported(uint32_t id) const
{
    auto it = imps_.find(id);
    return it != imps_.end() && it->second.acked && !it->second.forgetting;
}

bool GlClient::forget(uint32_t id)
{
    auto it = imps_.find(id);
    if (state_ != GlState::Up || it == imps_.end() || !it->second.acked || it->second.forgetting)
        return false;
    gp::Forget m;
    m.id = id;
    if (send(&m, sizeof m) != GlRefuse::None)
        return false;
    it->second.forgetting = true;
    it->second.deadline = now() + cfg_.ack_ns;
    return true;
}

bool GlClient::make(uint32_t late)
{
    if (state_ != GlState::Up || making_ != gp::kLates || late >= gp::kLates || !(gp::kLateGround >> late & 1) ||
        made_ >> late & 1)
        return false;
    gp::Make m;
    m.id = late;
    if (send(&m, sizeof m) != GlRefuse::None)
        return false;
    making_ = late;
    make_at_ = now();
    make_until_ = make_at_ + cfg_.hung_ns;
    return true;
}

GlRefuse GlClient::frame(uint32_t seq, const GlFrameCmd& cmd)
{
    if (state_ != GlState::Up)
        return GlRefuse::NotUp;
    if (frames_.size() >= kGlInFlight)
        return GlRefuse::Full;
    if (find(seq))
        return GlRefuse::Known;
    auto info_of = [&](uint32_t id) {
        if (!imported(id))
            return gp::BufInfo{};
        const Imp& i = imps_.at(id);
        return gp::BufInfo{i.role, i.w, i.h};
    };
    gp::Frame& f = out_;
    f.seq = seq;
    gl_copy(f.cmd, cmd);
    uint32_t cells = gl_cells_end(cmd);
    size_t n = gp::frame_bytes(cmd.count, cells);
    if (cmd.count > kGlMaxDraws || cells > kGlCells || !gp::frame_ok(f, n, info_of, cmd.cells))
        return GlRefuse::Bad;
    memcpy((unsigned char*)&f + gp::frame_bytes(cmd.count), cmd.cells, cells * sizeof(GlCell));
    int64_t t = now();
    {
        std::lock_guard<std::mutex> l(wmu_);
        busy_at_ = t;
        if constexpr (board::kGlLoss != board::GlLoss::End) {
            if (!pend_on_ || (pend_flush_ && (want_pend_ >= 0 || wbusy_)))
                return GlRefuse::Pend;
            pend_flush_ = false;
        }
    }
    GlRefuse r = GlRefuse::None;
    if constexpr (board::kGlUpSpans > 0)
        r = send_spans(&f, n);
    else
        r = send(&f, n);
    if (r != GlRefuse::None)
        return r;
    track(seq, t);
    frames_.back().target = sent_.target = cmd.target;
    frames_.back().draws = sent_.draws = cmd.count;
    return GlRefuse::None;
}

bool GlClient::pend_ready()
{
    if constexpr (board::kGlLoss == board::GlLoss::End) {
        return true;
    } else {
        std::lock_guard<std::mutex> l(wmu_);
        busy_at_ = now();
        if (!pend_on_) {
            pend_on_ = true;
            pend_flush_ = true;
            want_locked(1, "");
        }
        if (pend_flush_ && (want_pend_ >= 0 || wbusy_))
            return false;
        pend_flush_ = false;
        return true;
    }
}

void GlClient::track(uint32_t seq, int64_t t)
{
    Pend p;
    p.seq = seq;
    p.late_at = t + cfg_.late_ns;
    p.hung_at = t + cfg_.hung_ns;
    p.sent_at = log_info_on() ? now() : -1;
    p.name = std::exchange(next_name_, "");
    p.at = t;
    sent_ = p;
    frames_.push_back(p);
    if constexpr (board::kGlUpSpans > 0)
        missed_sent(seq);
    stats_.frames++;
    inflight_++;
    busy_at_ = t;
}

void GlClient::fence_say(const Pend& p, int64_t t)
{
    if (fence_lines_ >= kFenceLines)
        return;
    sync_fence_info f{};
    sync_file_info s{};
    s.num_fences = 1;
    s.sync_fence_info = (uint64_t)(uintptr_t)&f;
    int64_t sig = ::ioctl(p.fence, SYNC_IOC_FILE_INFO, &s) == 0 && f.status > 0 ? (int64_t)f.timestamp_ns : -1;
    auto ms = [&](int64_t at) { return at >= 0 && p.sent_at >= 0 ? (double)(at - p.sent_at) / 1e6 : -1.0; };
    log_info("funeos: gl seq %u fence: sent at %lld us, done %.1f, signal %.1f, seen %.1f ms\n", p.seq,
             (long long)(p.sent_at / 1000), ms(p.done_at), ms(sig), ms(t));
    if (++fence_lines_ == kFenceLines)
        log_info("funeos: gl seq fence: %d lines logged, no more\n", kFenceLines);
}

const GlClient::Pend* GlClient::find(uint32_t seq) const
{
    for (const Pend& p : frames_)
        if (p.seq == seq)
            return &p;
    return nullptr;
}

bool GlClient::complete(uint32_t seq) const
{
    const Pend* p = find(seq);
    return p && p->done && p->signaled;
}

uint32_t GlClient::failed(uint32_t seq, uint32_t& target, uint32_t& draws) const
{
    const Pend* p = find(seq);
    target = p ? p->target : 0;
    draws = p ? p->draws : 0;
    return p ? p->err : 0;
}

int GlClient::fence(uint32_t seq) const
{
    const Pend* p = find(seq);
    return p ? p->fence : -1;
}

int64_t GlClient::done_at(uint32_t seq) const
{
    const Pend* p = find(seq);
    return p ? p->done_at : -1;
}

int64_t GlClient::sent_at(uint32_t seq) const
{
    const Pend* p = find(seq);
    return p ? p->sent_at : -1;
}

void GlClient::release(uint32_t seq)
{
    for (auto it = frames_.begin(); it != frames_.end(); ++it)
        if (it->seq == seq && it->done) {
            if (it->fence >= 0) {
                ::close(it->fence);
                stats_.fences--;
            }
            frames_.erase(it);
            inflight_--;
            busy_at_ = now();
            return;
        }
}

void GlClient::stop_end()
{
    constexpr int64_t kSettleNs = 2000000000, kQuitNs = 1000000000, kKillNs = 500000000;
    if (std::exchange(stopping_, true)) {
        reap_try();
        return;
    }
    auto reap = [&](int64_t ns) {
        const int64_t until = now() + ns;
        while (!reap_try() && now() < until)
            usleep(2000);
        return reaped_;
    };
    if (state_ == GlState::Starting) {
        state_ = GlState::Gone;
        sever(cfg_.init_reap_ns);
    }
    const int64_t end = now() + kSettleNs;
    auto owed = [&] {
        return std::any_of(frames_.begin(), frames_.end(), [](const Pend& p) { return !(p.done && p.signaled); }) ||
               std::any_of(imps_.begin(), imps_.end(),
                           [](const auto& kv) { return !kv.second.acked || kv.second.forgetting; });
    };
    auto settle = [&] {
        while (state_ == GlState::Up && owed() && now() < end)
            pump(20);
        return state_ == GlState::Up && !owed();
    };
    if (settle()) {
        std::vector<uint32_t> ids;
        for (const auto& kv : imps_)
            ids.push_back(kv.first);
        for (uint32_t id : ids)
            forget(id);
        settle();
    }
    if (state_ == GlState::Up && owed()) {
        fault_ = GlFault::Hung;
        why_ = "at the quit, frames or answers owed after " + std::to_string(kSettleNs / 1000000) + " ms";
        state_ = GlState::Gone;
        stats_.hung++;
        const std::string books = gone_work() + gone_memory();
        sever(cfg_.reap_ns);
        gone_at_ = now();
        reap(kKillNs);
        gone_say(books);
        return;
    }
    if (state_ == GlState::Up) {
        gp::Quit q;
        send(&q, sizeof q);
    }
    if (state_ == GlState::Up) {
        close_fences();
        frames_.clear();
        ::close(sock_);
        sock_ = -1;
        state_ = GlState::Off;
        live_ = false;
        inflight_ = 0;
    }
    if (pid_ <= 0 || reap(kQuitNs))
        return;
    ::kill(pid_, SIGKILL);
    if (!reap(kKillNs))
        fprintf(stderr, "funeos: gl helper %d still there at the quit, left to the launcher\n", (int)pid_);
}

void GlClient::stop()
{
    if constexpr (board::kGlLoss == board::GlLoss::End) {
        stop_end();
        return;
    }
    stopping_ = true;
    if (state_ == GlState::Starting) {
        state_ = GlState::Gone;
        sever(cfg_.init_reap_ns);
    }
    if (state_ == GlState::Up) {
        while (state_ == GlState::Up &&
               std::any_of(frames_.begin(), frames_.end(), [](const Pend& p) { return !(p.done && p.signaled); }))
            pump(1000);
        std::vector<uint32_t> ids;
        for (const auto& kv : imps_)
            ids.push_back(kv.first);
        for (uint32_t id : ids)
            forget(id);
        wait_acks();
    }
    if (state_ == GlState::Up) {
        gp::Quit q;
        send(&q, sizeof q);
        close_fences();
        frames_.clear();
        ::close(sock_);
        sock_ = -1;
        state_ = GlState::Off;
        live_ = false;
        inflight_ = 0;
        reap_win_ = cfg_.reap_ns;
        reap_until_ = now() + reap_win_;
        while (!reaped_ && !hung_written_)
            pump(2);
        if (reaped_)
            pend_drop_ = true;
        return;
    }
    int64_t end = now() + cfg_.reap_ns;
    if (reap_until_ > end) {
        while (pid_ > 0 && !reaped_ && now() < end)
            pump(2);
        return;
    }
    while (pid_ > 0 && !reaped_ && !hung_written_)
        pump(2);
}

}
