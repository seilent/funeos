#include "spawn.h"

#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <fcntl.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace fd {

namespace {

struct Dirent64 {
    uint64_t d_ino;
    int64_t d_off;
    unsigned short d_reclen;
    unsigned char d_type;
    char d_name[1];
};

void put_text(char* b, size_t& n, size_t cap, const char* s)
{
    while (*s && n < cap)
        b[n++] = *s++;
}

void put_num(char* b, size_t& n, size_t cap, int v)
{
    char d[12];
    int k = 0;
    unsigned u = v < 0 ? 0u - (unsigned)v : (unsigned)v;
    do
        d[k++] = (char)('0' + u % 10);
    while ((u /= 10) && k < 12);
    if (v < 0 && n < cap)
        b[n++] = '-';
    while (k && n < cap)
        b[n++] = d[--k];
}

[[noreturn]] void child_exit(int code, const char* step)
{
    int e = errno;
    char b[96];
    size_t n = 0, cap = sizeof b - 1;
    put_text(b, n, cap, "funeos: spawn ");
    put_text(b, n, cap, step);
    put_text(b, n, cap, " failed, errno ");
    put_num(b, n, cap, e);
    put_text(b, n, cap, ", exit ");
    put_num(b, n, cap, code);
    b[n++] = '\n';
    ssize_t w = write(2, b, n);
    (void)w;
    _exit(code);
}

}

pid_t svc_spawn(const SvcSpawn& s)
{
    std::vector<char*> argv{const_cast<char*>(s.name.c_str()), nullptr};
    std::vector<char*> envp;
    for (const std::string& e : s.env)
        envp.push_back(const_cast<char*>(e.c_str()));
    envp.push_back(nullptr);
    char oom[16];
    int oom_n = snprintf(oom, sizeof oom, "%d", s.oom);
    struct Lim {
        int res;
        uint64_t v[2];
    };
    std::vector<Lim> lims;
    for (const SvcLimit& l : s.limits)
        lims.push_back({l.res, {l.value, l.value}});
    rlimit nf;
    int top = getrlimit(RLIMIT_NOFILE, &nf) == 0 && nf.rlim_cur != RLIM_INFINITY ? (int)std::min<rlim_t>(nf.rlim_cur, 65536)
                                                                                 : 4096;
    uid_t uid = s.uid;
    gid_t gid = s.gid;
    pid_t parent = getpid();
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
    int exe = fcntl(s.exe, F_DUPFD_CLOEXEC, 10), ctl = fcntl(s.ctl, F_DUPFD, 10);
    int data = s.data < 0 ? -1 : fcntl(s.data, F_DUPFD, 10), log = fcntl(s.log, F_DUPFD, 10);
    int payload = s.payload < 0 ? -1 : fcntl(s.payload, F_DUPFD, 10);
    if (exe < 0 || ctl < 0 || (s.data >= 0 && data < 0) || log < 0 || (s.payload >= 0 && payload < 0))
        _exit(110);
    int null = ::open("/dev/null", O_RDWR | O_CLOEXEC);
    if (null < 0 || dup2(null, 0) != 0 || dup2(log, 1) != 1 || dup2(log, 2) != 2 || dup2(ctl, 3) != 3 ||
        (data >= 0 && dup2(data, 4) != 4) || (payload >= 0 && dup2(payload, 5) != 5))
        _exit(111);
    if (data < 0 && payload >= 0)
        ::close(4);
    int low = payload >= 0 ? 6 : data >= 0 ? 5 : 4;
    int pd = ::open("/proc/self/fd", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (pd >= 0) {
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
                    if (!*c && c != e->d_name && f >= low && f != exe && f != pd && ::close(f) == 0)
                        more = true;
                }
        }
        ::close(pd);
    } else {
        for (int f = low; f < top; f++)
            if (f != exe)
                ::close(f);
    }
    int adj = ::open("/proc/self/oom_score_adj", O_WRONLY | O_CLOEXEC);
    if (adj < 0 || write(adj, oom, (size_t)oom_n) != oom_n)
        child_exit(112, "oom_score_adj");
    ::close(adj);
    errno = 0;
    int cur = getpriority(PRIO_PROCESS, 0);
    if ((errno || cur < s.nice) && setpriority(PRIO_PROCESS, 0, s.nice) != 0)
        child_exit(113, "setpriority");
    for (const Lim& l : lims)
        if (syscall(SYS_prlimit64, 0, l.res, l.v, nullptr) != 0)
            child_exit(114, "prlimit");
    if (!s.root.empty() && chroot(s.root.c_str()) != 0)
        child_exit(118, "chroot");
    if (!s.root.empty() && chdir("/") != 0)
        child_exit(118, "chdir root");
    if (s.drop) {
        if (syscall(SYS_setgroups, 0, nullptr) != 0)
            child_exit(115, "setgroups");
        if (syscall(SYS_setresgid, gid, gid, gid) != 0)
            child_exit(115, "setresgid");
        if (syscall(SYS_setresuid, uid, uid, uid) != 0)
            child_exit(115, "setresuid");
        uid_t r = 0, e = 0, sv = 0;
        gid_t gr = 0, ge = 0, gs = 0;
        errno = 0;
        if (syscall(SYS_getresuid, &r, &e, &sv) != 0 || r != uid || e != uid || sv != uid ||
            syscall(SYS_getresgid, &gr, &ge, &gs) != 0 || gr != gid || ge != gid || gs != gid)
            child_exit(116, "id check");
    }
    errno = 0;
    if (s.pdeath && (prctl(PR_SET_PDEATHSIG, SIGKILL) != 0 || getppid() != parent))
        child_exit(119, "pdeath");
    if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0)
        child_exit(117, "no_new_privs");
    if (chdir("/") != 0)
        child_exit(120, "chdir");
    if (s.root.empty())
        fexecve(exe, argv.data(), envp.data());
    else
        syscall(SYS_execveat, exe, "", argv.data(), envp.data(), AT_EMPTY_PATH);
    child_exit(127, s.root.empty() ? "fexecve" : "execveat");
}

}
