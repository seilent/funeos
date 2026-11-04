#include "exec.h"

#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

namespace fd::con {

namespace {

int fd_top()
{
    rlimit rl;
    if (getrlimit(RLIMIT_NOFILE, &rl) == 0 && rl.rlim_cur != RLIM_INFINITY && rl.rlim_cur < 65536)
        return (int)rl.rlim_cur;
    return 4096;
}

[[noreturn]] void child(const std::string& shell, const std::string& cmd, int in, int out, int err, bool pdeath)
{
    sigset_t none;
    sigemptyset(&none);
    sigprocmask(SIG_SETMASK, &none, nullptr);
    struct sigaction dfl {};
    dfl.sa_handler = SIG_DFL;
    for (int s = 1; s < NSIG; s++)
        if (s != SIGKILL && s != SIGSTOP)
            sigaction(s, &dfl, nullptr);
    if (setsid() < 0)
        _exit(120);
    if (dup2(in, 0) != 0 || dup2(out, 1) != 1 || dup2(err, 2) != 2)
        _exit(121);
    int top = fd_top();
    for (int f = 3; f < top; f++)
        ::close(f);
    int adj = ::open("/proc/self/oom_score_adj", O_WRONLY | O_CLOEXEC);
    if (adj >= 0) {
        ssize_t wr = write(adj, "1000\n", 5);
        (void)wr;
        ::close(adj);
    }
    setpriority(PRIO_PROCESS, 0, 10);
    if (pdeath)
        prctl(PR_SET_PDEATHSIG, SIGKILL);
    umask(022);
    if (chdir("/") != 0)
        _exit(122);
    const char* sh = shell.empty() ? "/bin/sh" : shell.c_str();
    char* env[] = {(char*)"PATH=/usr/sbin:/usr/bin:/sbin:/bin", (char*)"HOME=/", nullptr};
    execle(sh, sh, "-c", cmd.c_str(), (char*)nullptr, env);
    _exit(127);
}

}

pid_t start_run(const std::string& shell, const std::string& cmd, int& out, int& err)
{
    out = err = -1;
    int op[2] = {-1, -1}, ep[2] = {-1, -1};
    int nul = ::open("/dev/null", O_RDONLY | O_CLOEXEC);
    if (nul < 0)
        return -1;
    if (pipe2(op, O_CLOEXEC) != 0 || pipe2(ep, O_CLOEXEC) != 0) {
        ::close(nul);
        for (int f : {op[0], op[1], ep[0], ep[1]})
            if (f >= 0)
                ::close(f);
        return -1;
    }
    pid_t pid = fork();
    if (pid < 0) {
        ::close(nul);
        for (int f : {op[0], op[1], ep[0], ep[1]})
            ::close(f);
        return -1;
    }
    if (pid == 0)
        child(shell, cmd, nul, op[1], ep[1], true);
    ::close(nul);
    ::close(op[1]);
    ::close(ep[1]);
    fcntl(op[0], F_SETFL, O_NONBLOCK);
    fcntl(ep[0], F_SETFL, O_NONBLOCK);
    out = op[0];
    err = ep[0];
    return pid;
}

pid_t spawn_bg(const std::string& shell, const std::string& cmd, int logfd)
{
    int nul = ::open("/dev/null", O_RDONLY | O_CLOEXEC);
    if (nul < 0)
        return -1;
    pid_t pid = fork();
    if (pid < 0) {
        ::close(nul);
        return -1;
    }
    if (pid == 0)
        child(shell, cmd, nul, logfd, logfd, false);
    ::close(nul);
    return pid;
}

void stop_group(pid_t pgid, int sig, bool reaped)
{
    if (pgid > 1 && kill(-pgid, sig) != 0 && errno == ESRCH && !reaped)
        kill(pgid, sig);
}

int reap(pid_t pid, int& code, int& sig)
{
    int st = 0;
    pid_t r;
    while ((r = waitpid(pid, &st, WNOHANG)) < 0 && errno == EINTR) {
    }
    if (r < 0 && errno == ECHILD) {
        code = 0;
        sig = 0;
        return 1;
    }
    if (r != pid)
        return 0;
    code = WIFEXITED(st) ? WEXITSTATUS(st) : 0;
    sig = WIFSIGNALED(st) ? WTERMSIG(st) : 0;
    return 1;
}

}
