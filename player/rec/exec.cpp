#include "exec.h"

#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#include "files.h"

namespace fd::rec {

namespace {

constexpr size_t kCap = 65536;

void shut(int& fd)
{
    if (fd >= 0)
        ::close(fd);
    fd = -1;
}

}

ForkRunner::~ForkRunner()
{
    if (pid_ > 0 && !exited_)
        ::kill(pid_, SIGKILL);
    shut(out_);
    shut(err_);
}

bool ForkRunner::start(const std::vector<std::string>& argv, std::string& why)
{
    if (pid_ > 0 || argv.empty()) {
        why = pid_ > 0 ? "busy" : "no argv";
        return false;
    }
    std::vector<char*> av;
    for (const std::string& a : argv)
        av.push_back(const_cast<char*>(a.c_str()));
    av.push_back(nullptr);
    char* envp[] = {nullptr};
    int o[2] = {-1, -1}, e[2] = {-1, -1};
    int null = ::open("/dev/null", O_RDONLY | O_CLOEXEC);
    if (null < 0 || pipe2(o, O_CLOEXEC) || pipe2(e, O_CLOEXEC)) {
        why = strerror(errno);
        for (int fd : {null, o[0], o[1], e[0], e[1]})
            if (fd >= 0)
                ::close(fd);
        return false;
    }
    rlimit rl{};
    int top = getrlimit(RLIMIT_NOFILE, &rl) == 0 && rl.rlim_cur != RLIM_INFINITY
                  ? (int)std::min<rlim_t>(rl.rlim_cur, 65536)
                  : 65536;
    pid_t parent = getpid();
    fork_tid_ = (pid_t)syscall(SYS_gettid);
    pid_t pid = fork();
    if (pid == 0) {
        struct sigaction dfl {};
        dfl.sa_handler = SIG_DFL;
        for (int s = 1; s < NSIG; s++)
            sigaction(s, &dfl, nullptr);
        sigset_t none;
        sigemptyset(&none);
        sigprocmask(SIG_SETMASK, &none, nullptr);
        if (prctl(PR_SET_PDEATHSIG, SIGKILL) != 0 || getppid() != parent)
            _exit(127);
        if (dup2(null, 0) < 0 || dup2(o[1], 1) < 0 || dup2(e[1], 2) < 0)
            _exit(127);
#ifdef SYS_close_range
        if (syscall(SYS_close_range, 3u, ~0u, 0u) != 0)
#endif
            for (int fd = 3; fd < top; fd++)
                ::close(fd);
        child_cpus();
        execve(av[0], av.data(), envp);
        _exit(127);
    }
    int fe = errno;
    ::close(null);
    ::close(o[1]);
    ::close(e[1]);
    if (pid < 0) {
        ::close(o[0]);
        ::close(e[0]);
        why = strerror(fe);
        return false;
    }
    fcntl(o[0], F_SETFL, O_NONBLOCK);
    fcntl(e[0], F_SETFL, O_NONBLOCK);
    pid_ = pid;
    out_ = o[0];
    err_ = e[0];
    status_ = 0;
    exited_ = false;
    obuf_.clear();
    ebuf_.clear();
    return true;
}

void ForkRunner::kill()
{
    if (pid_ > 0 && !exited_)
        ::kill(pid_, SIGKILL);
}

void ForkRunner::reap()
{
    if (pid_ <= 0 || exited_)
        return;
    int st = 0;
    pid_t r;
    do
        r = waitpid(pid_, &st, WNOHANG);
    while (r < 0 && errno == EINTR);
    if (r == pid_) {
        exited_ = true;
        status_ = st;
    }
}

void ForkRunner::drain(int& fd, std::string& buf)
{
    if (fd < 0)
        return;
    char b[4096];
    for (;;) {
        ssize_t n = ::read(fd, b, sizeof b);
        if (n > 0) {
            buf.append(b, (size_t)std::min<size_t>((size_t)n, kCap - std::min(kCap, buf.size())));
            continue;
        }
        if (n < 0 && errno == EINTR)
            continue;
        if (n == 0 || (errno != EAGAIN && errno != EWOULDBLOCK))
            shut(fd);
        return;
    }
}

void ForkRunner::on_fd(int fd)
{
    if (fd == out_)
        drain(out_, obuf_);
    else if (fd == err_)
        drain(err_, ebuf_);
}

bool ForkRunner::take(Done& d)
{
    if (pid_ <= 0 || !exited_)
        return false;
    drain(out_, obuf_);
    drain(err_, ebuf_);
    shut(out_);
    shut(err_);
    d.rc = WIFEXITED(status_) ? WEXITSTATUS(status_) : WIFSIGNALED(status_) ? 128 + WTERMSIG(status_) : 255;
    d.out = obuf_;
    d.err = ebuf_;
    pid_ = -1;
    exited_ = false;
    return true;
}

void ForkRunner::fds(std::vector<int>& out) const
{
    for (int fd : {out_, err_})
        if (fd >= 0)
            out.push_back(fd);
}

}
