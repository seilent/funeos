#include "conctl.h"

#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#include "../con/proto.h"

namespace fd {

#ifdef FD_CON
__attribute__((used)) static const char fd_con_player_tag[] = "FUNECON_FD_CON_PLAYER";
const char* con_build_tag() { return fd_con_player_tag; }
#else
const char* con_build_tag() { return nullptr; }
#endif

namespace {
constexpr int kAfBluetooth = 31;
constexpr int kBtprotoRfcomm = 3;
struct SaRc {
    unsigned short rc_family;
    uint8_t rc_bdaddr[6];
    uint8_t rc_channel;
};
}

int con_probe_bind(const std::string& addr, int channel)
{
    if (addr.size() != 17)
        return EINVAL;
    SaRc sa{};
    sa.rc_family = kAfBluetooth;
    for (int i = 0; i < 6; i++) {
        auto h = [](char c) -> int {
            if (c >= '0' && c <= '9')
                return c - '0';
            if (c >= 'a' && c <= 'f')
                return c - 'a' + 10;
            if (c >= 'A' && c <= 'F')
                return c - 'A' + 10;
            return -1;
        };
        int hi = h(addr[i * 3]), lo = h(addr[i * 3 + 1]);
        if (hi < 0 || lo < 0)
            return EINVAL;
        sa.rc_bdaddr[5 - i] = (uint8_t)(hi << 4 | lo);
    }
    sa.rc_channel = (uint8_t)channel;
    int s = socket(kAfBluetooth, SOCK_STREAM | SOCK_CLOEXEC, kBtprotoRfcomm);
    if (s < 0)
        return errno;
    int r = bind(s, (struct sockaddr*)&sa, sizeof sa);
    int e = r == 0 ? 0 : errno;
    ::close(s);
    return e;
}

namespace {

struct Dirent64 {
    uint64_t d_ino;
    int64_t d_off;
    unsigned short d_reclen;
    unsigned char d_type;
    char d_name[1];
};

}

bool con_close_fds(const char* dir, int lowest, int keep)
{
    int pd = ::open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (pd < 0)
        return false;
    for (bool more = true; more;) {
        more = false;
        lseek(pd, 0, SEEK_SET);
        alignas(8) char buf[1024];
        long n;
        while ((n = syscall(SYS_getdents64, pd, buf, sizeof buf)) > 0)
            for (long off = 0; off < n;) {
                Dirent64* e = (Dirent64*)(buf + off);
                off += e->d_reclen;
                int f = 0;
                const char* c = e->d_name;
                for (; *c >= '0' && *c <= '9'; c++)
                    f = f * 10 + (*c - '0');
                if (!*c && c != e->d_name && f >= lowest && f != keep && f != pd && ::close(f) == 0)
                    more = true;
            }
    }
    ::close(pd);
    return true;
}

namespace {

pid_t default_spawn(const ConSpawn& s)
{
    pid_t pid = fork();
    if (pid != 0)
        return pid;
    sigset_t none;
    sigemptyset(&none);
    sigprocmask(SIG_SETMASK, &none, nullptr);
    struct sigaction dfl {};
    dfl.sa_handler = SIG_DFL;
    for (int sig = 1; sig < NSIG; sig++)
        if (sig != SIGKILL && sig != SIGSTOP)
            sigaction(sig, &dfl, nullptr);
    setsid();
    int exe = fcntl(s.helper, F_DUPFD_CLOEXEC, 10);
    int sock = fcntl(s.sock, F_DUPFD, 10), log = fcntl(s.status_w, F_DUPFD, 10);
    if (exe < 0 || sock < 0 || log < 0)
        _exit(110);
    int null = ::open("/dev/null", O_RDWR | O_CLOEXEC);
    if (null < 0 || dup2(null, 0) != 0 || dup2(null, 1) != 1 || dup2(null, 2) != 2 || dup2(sock, 3) != 3 ||
        dup2(log, 4) != 4)
        _exit(111);
    if (!con_close_fds("/proc/self/fd", 5, exe))
        _exit(113);
    if (chdir("/") != 0)
        _exit(112);
    char name[] = "funeos-con";
    char* argv[] = {name, nullptr};
    char* envp[] = {nullptr};
    fexecve(exe, argv, envp);
    _exit(127);
}

int default_reap(pid_t pid, int* status) { return (int)waitpid(pid, status, WNOHANG); }

}

ConCtl::ConCtl(const ConCfg& cfg) : cfg_(cfg)
{
    if (!cfg_.spawn)
        cfg_.spawn = default_spawn;
    if (!cfg_.reap)
        cfg_.reap = default_reap;
    con_build_tag();
}

ConCtl::~ConCtl() { stop(); }

con::Paths ConCtl::paths() const
{
    con::Paths p;
    p.root = cfg_.root;
    p.uid = cfg_.uid;
    return p;
}

void ConCtl::read_arm(int64_t now)
{
    arm_at_ = now;
    if (!cfg_.build) {
        arm_ = con::Arm();
        return;
    }
    arm_ = con::read_arm(paths(), cfg_.build, cfg_.seq);
}

void ConCtl::start(int64_t now) { read_arm(now); }

bool ConCtl::locked(const std::string& addr, int64_t now) const
{
    auto it = lock_.find(addr);
    return it != lock_.end() && it->second.second > now;
}

void ConCtl::note_mac(int64_t now)
{
    if (addr_.empty())
        return;
    auto& e = lock_[addr_];
    e.first++;
    if (e.first >= con::kLockoutTries)
        e.second = now + con::kLockoutMs;
}

void ConCtl::refuse(int sock, const std::string& addr, const char* reason)
{
    printf("funeos: console connect from %s refused, %s\n", addr.empty() ? "?" : addr.c_str(), reason);
    con::Frame f;
    f.type = con::Err;
    f.body = reason;
    std::string s = con::encode(f);
    ssize_t n = ::write(sock, s.data(), s.size());
    (void)n;
    ::shutdown(sock, SHUT_RDWR);
    ::close(sock);
}

void ConCtl::denied(const std::string& addr, const char* reason, int64_t now)
{
    const char* who = addr.empty() ? "?" : addr.c_str();
    auto it = deny_.find(addr);
    if (it == deny_.end()) {
        printf("funeos: console connect from %s refused, %s\n", who, reason);
        deny_[addr] = {0, now};
    } else if (now - it->second.second < kConRateMs) {
        it->second.first++;
    } else {
        if (it->second.first > 0)
            printf("funeos: console connect from %s refused, %s (%d suppressed)\n", who, reason, it->second.first);
        else
            printf("funeos: console connect from %s refused, %s\n", who, reason);
        it->second = {0, now};
    }
    for (auto p = deny_.begin(); p != deny_.end();) {
        if (p->first != addr && now - p->second.second >= kConRateMs)
            p = deny_.erase(p);
        else
            ++p;
    }
}

void ConCtl::accept(int sock, const std::string& addr, int64_t now)
{
    read_arm(now);
    if (!armed()) {
        refuse(sock, addr, "disarmed");
        return;
    }
    rate_.push_back(now);
    while (!rate_.empty() && now - rate_.front() >= kConRateMs)
        rate_.pop_front();
    if ((int)rate_.size() > kConRate) {
        refuse(sock, addr, "rate");
        return;
    }
    if (locked(addr, now)) {
        refuse(sock, addr, "locked");
        return;
    }
    if (pid_ > 0) {
        refuse(sock, addr, "busy");
        return;
    }
    bool dev = false;
    int hfd = con::open_helper(paths(), dev);
    if (hfd < 0) {
        refuse(sock, addr, "no helper");
        return;
    }
    int p[2];
    if (pipe2(p, O_CLOEXEC) != 0) {
        ::close(hfd);
        refuse(sock, addr, "pipe");
        return;
    }
    fcntl(p[0], F_SETFL, O_NONBLOCK);
    ConSpawn cs;
    cs.helper = hfd;
    cs.sock = sock;
    cs.status_w = p[1];
    cs.dev = dev;
    pid_t pid = cfg_.spawn(cs);
    ::close(hfd);
    ::close(p[1]);
    if (pid <= 0) {
        ::close(p[0]);
        refuse(sock, addr, "spawn");
        return;
    }
    ::close(sock);
    pid_ = pid;
    status_ = p[0];
    addr_ = addr;
    dev_ = dev;
    byte_ = running_ = done_ = false;
    spawn_at_ = now;
    run_at_ = exit_at_ = -1;
    printf("funeos: console connect from %s\n", addr.c_str());
}

void ConCtl::on_status(int64_t now)
{
    if (status_ < 0)
        return;
    uint8_t b[64];
    for (;;) {
        ssize_t n = read(status_, b, sizeof b);
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0)
            return;
        if (n == 0) {
            ::close(status_);
            status_ = -1;
            reap_child(now);
            return;
        }
        for (ssize_t i = 0; i < n; i++) {
            byte_ = true;
            switch (b[i]) {
            case con::kStBusy:
                running_ = true;
                run_at_ = now;
                break;
            case con::kStIdle:
                running_ = false;
                break;
            case con::kStDone:
                running_ = false;
                done_ = true;
                if (!addr_.empty())
                    lock_.erase(addr_);
                break;
            case con::kStMac:
                note_mac(now);
                break;
            }
        }
    }
}

void ConCtl::reap_child(int64_t now)
{
    if (pid_ <= 0)
        return;
    int st = 0;
    int r = cfg_.reap(pid_, &st);
    if (r == 0)
        return;
    bool sig = WIFSIGNALED(st);
    int code = sig ? WTERMSIG(st) : WIFEXITED(st) ? WEXITSTATUS(st) : 0;
    if (!byte_ && (sig || code))
        printf("funeos: console helper for %s ended before it started, %s %d\n", addr_.c_str(),
               sig ? "signal" : "exit", code);
    if (dev_ && !done_)
        printf("funeos: console dev helper for %s ended without D, %s %d\n", addr_.c_str(), sig ? "signal" : "exit",
               code);
    pid_ = -1;
    exit_at_ = now;
    running_ = false;
    addr_.clear();
    if (status_ >= 0) {
        ::close(status_);
        status_ = -1;
    }
}

void ConCtl::tick(int64_t now)
{
    if (cfg_.build && now - arm_at_ >= kConArmMs)
        read_arm(now);
    if (pid_ > 0 && status_ < 0)
        reap_child(now);
}

bool ConCtl::working(int64_t now, bool connecting) const
{
    if (connecting)
        return true;
    if (pid_ > 0) {
        if (running_)
            return run_at_ >= 0 && now - run_at_ < (int64_t)con::kRunMaxMs;
        return !byte_ && spawn_at_ >= 0 && now - spawn_at_ < kConConnectMs;
    }
    return exit_at_ >= 0 && now - exit_at_ < kConLingerMs;
}

bool ConCtl::holds_idle(int64_t now) const
{
    return pid_ > 0 && running_ && run_at_ >= 0 && now - run_at_ < (int64_t)con::kRunMaxMs;
}

int64_t ConCtl::next_at() const
{
    int64_t at = -1;
    auto soon = [&](int64_t t) {
        if (t >= 0 && (at < 0 || t < at))
            at = t;
    };
    if (cfg_.build)
        soon(arm_at_ + kConArmMs);
    if (pid_ > 0 && !byte_ && spawn_at_ >= 0)
        soon(spawn_at_ + kConConnectMs);
    if (pid_ > 0 && running_ && run_at_ >= 0)
        soon(run_at_ + (int64_t)con::kRunMaxMs);
    if (pid_ <= 0 && exit_at_ >= 0)
        soon(exit_at_ + kConLingerMs);
    for (auto& e : lock_)
        soon(e.second.second);
    return at;
}

void ConCtl::stop()
{
    if (pid_ > 0) {
        kill(pid_, SIGTERM);
        int st = 0;
        bool reaped = false;
        for (int i = 0; i < (int)(kConStopMs / 10) && !reaped; i++) {
            if (cfg_.reap(pid_, &st) != 0)
                reaped = true;
            else
                usleep(10000);
        }
        if (!reaped) {
            kill(pid_, SIGKILL);
            for (int i = 0; i < 100; i++) {
                if (cfg_.reap(pid_, &st) != 0)
                    break;
                usleep(1000);
            }
        }
        pid_ = -1;
    }
    if (status_ >= 0) {
        ::close(status_);
        status_ = -1;
    }
}

}
