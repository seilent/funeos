#include "engine.h"

#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <linux/netlink.h>
#include <sstream>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/sysmacros.h>
#include <sys/wait.h>
#include <unistd.h>

#include "files.h"
#include "state.h"

namespace fd::rec {

namespace {

bool digits(const std::string& s)
{
    return !s.empty() && s.size() <= 20 && std::all_of(s.begin(), s.end(), [](char c) { return c >= '0' && c <= '9'; });
}

bool number(const std::string& s, uint64_t& v)
{
    if (!digits(s))
        return false;
    errno = 0;
    char* end = nullptr;
    unsigned long long x = strtoull(s.c_str(), &end, 10);
    if (errno || *end)
        return false;
    v = x;
    return true;
}

}

std::string EngineState::what() const
{
    size_t sp = end.find(' ');
    return sp == std::string::npos ? "" : end.substr(sp + 1);
}

EngineState parse_engine_state(const std::string& s)
{
    EngineState e;
    std::vector<std::string> ls;
    std::istringstream in(s);
    std::string l;
    while (std::getline(in, l))
        ls.push_back(l);
    uint64_t start = 0;
    if (ls.size() < 2 || ls[0].compare(0, 4, "row ") || ls[1].compare(0, 6, "start ") ||
        !number(ls[1].substr(6), start) || ls[0].size() == 4)
        return e;
    e.row = printable(ls[0].substr(4), 64);
    e.start = (int64_t)start;
    for (size_t i = 2; i < ls.size(); i++) {
        const std::string& x = ls[i];
        size_t sp = x.find(' ');
        std::string k = x.substr(0, sp), v = sp == std::string::npos ? "" : x.substr(sp + 1);
        uint64_t n = 0;
        if (k == "step")
            e.step = printable(v, 64);
        else if (k == "done" && number(v, n))
            e.done = n;
        else if (k == "total" && number(v, n))
            e.total = n;
        else if (k == "io" && number(v, n))
            e.io = n;
        else if (k == "paused")
            e.paused = v == "1";
        else if (k == "ok" || k == "fail")
            e.end = printable(x, 96);
    }
    e.valid = true;
    return e;
}

bool lock_held(const std::string& locks, const std::string& path)
{
    struct stat st;
    if (stat(path.c_str(), &st))
        return false;
    std::istringstream in(slurp(locks, 1 << 20));
    std::string l;
    while (std::getline(in, l)) {
        std::istringstream ls(l);
        std::string n, kind, adv, mode, pid, id;
        ls >> n >> kind;
        if (kind != "FLOCK")
            continue;
        ls >> adv >> mode >> pid >> id;
        unsigned maj = 0, min = 0;
        unsigned long long ino = 0;
        if (sscanf(id.c_str(), "%x:%x:%llu", &maj, &min, &ino) == 3 && maj == major(st.st_dev) &&
            min == minor(st.st_dev) && ino == (unsigned long long)st.st_ino)
            return true;
    }
    return false;
}

int open_lock(const std::string& path, std::string& why)
{
    int fd = ::open(path.c_str(), O_RDONLY | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) {
        why = strerror(errno);
        return -1;
    }
    int hi = fcntl(fd, F_DUPFD_CLOEXEC, kLockFdMin);
    int e = errno;
    ::close(fd);
    if (hi < 0)
        why = strerror(e);
    return hi;
}

int64_t uptime_cs(const std::string& path)
{
    std::string s = slurp(path, 64);
    unsigned long long whole = 0;
    unsigned frac = 0;
    int got = 0;
    if (sscanf(s.c_str(), "%llu.%n", &whole, &got) != 1 || !got)
        return -1;
    for (int i = 0; i < 2; i++) {
        size_t at = (size_t)got + (size_t)i;
        char c = at < s.size() ? s[at] : '0';
        frac = frac * 10 + (c >= '0' && c <= '9' ? (unsigned)(c - '0') : 0);
    }
    return (int64_t)(whole * 100 + frac);
}

bool uevent_card(const char* buf, size_t n)
{
    bool action = false, name = false, disk = false;
    for (size_t i = 0; i < n;) {
        size_t len = strnlen(buf + i, n - i);
        std::string kv(buf + i, len);
        if (kv == "ACTION=add" || kv == "ACTION=remove")
            action = true;
        else if (kv == "DEVNAME=mmcblk1")
            name = true;
        else if (kv == "DEVTYPE=disk")
            disk = true;
        i += len + 1;
    }
    return action && name && disk;
}

int uevent_open()
{
    int fd = socket(AF_NETLINK, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, NETLINK_KOBJECT_UEVENT);
    if (fd < 0)
        return -1;
    sockaddr_nl a{};
    a.nl_family = AF_NETLINK;
    a.nl_groups = 1;
    if (bind(fd, (sockaddr*)&a, sizeof a)) {
        ::close(fd);
        return -1;
    }
    return fd;
}

pid_t spawn(const Spawn& s, std::string& why)
{
    if (s.argv.empty()) {
        why = "no argv";
        return -1;
    }
    std::vector<char*> av, ev;
    for (const std::string& a : s.argv)
        av.push_back(const_cast<char*>(a.c_str()));
    av.push_back(nullptr);
    for (const std::string& e : s.envp)
        ev.push_back(const_cast<char*>(e.c_str()));
    ev.push_back(nullptr);
    int null = ::open("/dev/null", O_RDONLY | O_CLOEXEC);
    if (null < 0) {
        why = strerror(errno);
        return -1;
    }
    rlimit rl{};
    int top = getrlimit(RLIMIT_NOFILE, &rl) == 0 && rl.rlim_cur != RLIM_INFINITY
                  ? (int)std::min<rlim_t>(rl.rlim_cur, 65536)
                  : 65536;
    int from = s.lock >= 0 ? 4 : 3;
    pid_t pid = fork();
    if (pid == 0) {
        setsid();
        if (s.nice)
            setpriority(PRIO_PROCESS, 0, s.nice);
        struct sigaction dfl {};
        dfl.sa_handler = SIG_DFL;
        for (int sig = 1; sig < NSIG; sig++)
            sigaction(sig, &dfl, nullptr);
        if (s.ignore_pipe) {
            struct sigaction ign {};
            ign.sa_handler = SIG_IGN;
            sigaction(SIGPIPE, &ign, nullptr);
        }
        sigset_t none;
        sigemptyset(&none);
        sigprocmask(SIG_SETMASK, &none, nullptr);
        if (dup2(null, 0) < 0)
            _exit(127);
        if (s.out >= 0 && (dup2(s.out, 1) < 0 || dup2(s.out, 2) < 0))
            _exit(127);
        if (s.lock >= 0 && (s.lock == 3 ? fcntl(3, F_SETFD, 0) : dup2(s.lock, 3)) < 0)
            _exit(127);
#ifdef SYS_close_range
        if (syscall(SYS_close_range, (unsigned)from, ~0u, 0u) != 0)
#endif
            for (int fd = from; fd < top; fd++)
                ::close(fd);
        child_cpus();
        execve(av[0], av.data(), ev.data());
        _exit(127);
    }
    int fe = errno;
    ::close(null);
    if (pid < 0)
        why = strerror(fe);
    return pid;
}

bool reaped(pid_t pid, int& rc)
{
    if (pid <= 0)
        return false;
    int st = 0;
    pid_t r;
    do
        r = waitpid(pid, &st, WNOHANG);
    while (r < 0 && errno == EINTR);
    if (r < 0 && errno == ECHILD) {
        rc = 255;
        return true;
    }
    if (r != pid)
        return false;
    rc = WIFEXITED(st) ? WEXITSTATUS(st) : WIFSIGNALED(st) ? 128 + WTERMSIG(st) : 255;
    return true;
}

}
