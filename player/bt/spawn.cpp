#include "spawn.h"

#include <cerrno>
#include <csignal>
#if defined(__SANITIZE_THREAD__)
#include <dlfcn.h>
#endif
#include <fcntl.h>
#include <sched.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <system_error>
#include <thread>
#include <unistd.h>

#include "../core/fds.h"

extern char** environ;

namespace fd {

namespace {

struct Child {
    char* const* argv;
    int out_fd, keep_fd;
    bool oom;
    int reset[_NSIG];
    int nreset;
    volatile int err;
};

__attribute__((no_sanitize("address", "thread", "undefined")))
bool null_to(int target, long flags)
{
    long f = syscall(SYS_openat, (long)AT_FDCWD, "/dev/null", flags);
    if (f < 0 || f == target)
        return f == target;
    bool ok = syscall(SYS_dup3, f, (long)target, 0L) == target;
    syscall(SYS_close, f);
    return ok;
}

__attribute__((no_sanitize("address", "thread", "undefined")))
bool move_to(int src, int target)
{
    return src == target ? syscall(SYS_fcntl, (long)target, (long)F_SETFD, 0L) == 0
                         : syscall(SYS_dup3, (long)src, (long)target, 0L) == target;
}

__attribute__((no_sanitize("address", "thread", "undefined")))
void oom_floor()
{
    long f = syscall(SYS_openat, (long)AT_FDCWD, "/proc/self/oom_score_adj", (long)(O_WRONLY | O_CLOEXEC));
    if (f < 0)
        return;
    syscall(SYS_write, f, "-1000\n", 6L);
    syscall(SYS_close, f);
}

__attribute__((no_sanitize("address", "thread", "undefined")))
int child_main(void* p)
{
    Child& c = *(Child*)p;
    unsigned long zero[32] = {};
    for (int k = 0; k < c.nreset; k++)
        syscall(SYS_rt_sigaction, (long)c.reset[k], zero, nullptr, (long)(_NSIG / 8));
    if (c.oom)
        oom_floor();
    if (syscall(SYS_setsid) >= 0 && syscall(SYS_chdir, "/") == 0 && null_to(0, O_RDONLY) &&
        (c.out_fd >= 0 ? move_to(c.out_fd, 1) : null_to(1, O_WRONLY)) && null_to(2, O_WRONLY) &&
        (c.keep_fd < 0 || move_to(c.keep_fd, 3)) && close_from(c.keep_fd >= 0 ? 4 : 3) &&
        syscall(SYS_rt_sigprocmask, (long)SIG_SETMASK, zero, nullptr, (long)(_NSIG / 8)) == 0)
        syscall(SYS_execve, c.argv[0], c.argv, environ);
    c.err = errno ? errno : EIO;
    syscall(SYS_exit, 127L);
    return 127;
}

using CloneFn = int (*)(int (*)(void*), void*, int, void*, ...);

CloneFn libc_clone()
{
#if defined(__SANITIZE_THREAD__)
    static const CloneFn f = [] {
        void* h = dlopen("libc.so.6", RTLD_LAZY | RTLD_NOLOAD);
        return h ? (CloneFn)dlsym(h, "clone") : nullptr;
    }();
    return f;
#else
    return &clone;
#endif
}

}

pid_t spawn(const std::vector<std::string>& argv, int out_fd, int keep_fd, int nice, bool oom)
{
    if (nice > 0) {
        pid_t pid = -1;
        try {
            std::thread t([&] {
                setpriority(PRIO_PROCESS, 0, nice);
                pid = spawn(argv, out_fd, keep_fd, 0, oom);
            });
            t.join();
        } catch (const std::system_error&) {
            return -1;
        }
        return pid;
    }
    CloneFn cl = libc_clone();
    if (!cl) {
        errno = ENOSYS;
        return -1;
    }
    std::vector<char*> args;
    for (auto& a : argv)
        args.push_back(const_cast<char*>(a.c_str()));
    args.push_back(nullptr);
    Child c{args.data(), out_fd, keep_fd, oom, {}, 0, 0};
    for (int sig = 1; sig < _NSIG; sig++) {
        struct sigaction sa {};
        bool listed = false;
        for (int d : {SIGHUP, SIGINT, SIGQUIT, SIGPIPE, SIGALRM, SIGTERM, SIGUSR1, SIGUSR2, SIGCHLD})
            listed = listed || sig == d;
        if (listed || (sig != SIGKILL && sig != SIGSTOP && sigaction(sig, nullptr, &sa) == 0 && sa.sa_handler != SIG_DFL &&
                       sa.sa_handler != SIG_IGN))
            c.reset[c.nreset++] = sig;
    }
    alignas(16) unsigned char stack[16384];
    sigset_t all, was;
    sigfillset(&all);
    pthread_sigmask(SIG_BLOCK, &all, &was);
    pid_t pid = cl(child_main, stack + sizeof stack, CLONE_VM | CLONE_VFORK | SIGCHLD, &c);
    int ce = errno;
    pthread_sigmask(SIG_SETMASK, &was, nullptr);
    if (pid < 0) {
        errno = ce;
        return -1;
    }
    if (c.err) {
        int st = 0;
        while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {
        }
        errno = c.err;
        return -1;
    }
    return pid;
}

int spawn_wait(const std::vector<std::string>& argv, std::string* out)
{
    int p[2] = {-1, -1};
    if (out && pipe2(p, O_CLOEXEC) != 0)
        return -1;
    pid_t pid = spawn(argv, p[1]);
    if (p[1] >= 0)
        close(p[1]);
    if (pid < 0) {
        if (p[0] >= 0)
            close(p[0]);
        return -1;
    }
    if (out) {
        char buf[256];
        ssize_t n;
        while ((n = read(p[0], buf, sizeof buf)) > 0 || (n < 0 && errno == EINTR))
            if (n > 0)
                out->append(buf, (size_t)n);
        close(p[0]);
    }
    int st = 0;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {
    }
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

}
