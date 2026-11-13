#include "rescuerun.h"

#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#include "../lib/util.h"

namespace fd {

namespace {

constexpr size_t kOutTail = 1u << 16;

std::string read_tail(const std::string& path)
{
    int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return "";
    struct stat st {};
    if (fstat(fd, &st) == 0 && (size_t)st.st_size > kOutTail)
        lseek(fd, st.st_size - (off_t)kOutTail, SEEK_SET);
    std::string s;
    char buf[4096];
    for (;;) {
        ssize_t n = read(fd, buf, sizeof buf);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            break;
        s.append(buf, (size_t)n);
    }
    ::close(fd);
    return s.size() > kOutTail ? s.substr(s.size() - kOutTail) : s;
}

}

std::string last_line(const std::string& s)
{
    size_t end = s.find_last_not_of("\r\n ");
    if (end == std::string::npos)
        return "";
    size_t from = s.rfind('\n', end);
    from = from == std::string::npos ? 0 : from + 1;
    return s.substr(from, end + 1 - from);
}

RescueRun::~RescueRun()
{
    stop();
    if (out_ >= 0)
        ::close(out_);
}

bool RescueRun::start(const std::string& verb, const std::vector<std::string>& argv, VerbKind kind, int bound_s,
                      int64_t now, std::string& why)
{
    if (live()) {
        why = "busy";
        return false;
    }
    if (argv.empty() || argv[0].empty() || argv[0][0] != '/') {
        why = "not absolute";
        return false;
    }
    std::vector<char*> av;
    for (const std::string& a : argv)
        av.push_back(const_cast<char*>(a.c_str()));
    av.push_back(nullptr);
    char* envp[] = {nullptr};
    std::string outp = out_file();
    int p[2] = {-1, -1};
    if (kind == VerbKind::Read && pipe2(p, O_CLOEXEC) != 0) {
        why = strerror(errno);
        return false;
    }
    int null = ::open("/dev/null", O_RDONLY | O_CLOEXEC), ready[2] = {-1, -1};
    if (null < 0 || pipe2(ready, O_CLOEXEC) != 0) {
        why = strerror(errno);
        for (int fd : {p[0], p[1], null, ready[0], ready[1]})
            if (fd >= 0)
                ::close(fd);
        return false;
    }
    rlimit rl{};
    int top = getrlimit(RLIMIT_NOFILE, &rl) == 0 && rl.rlim_cur != RLIM_INFINITY && rl.rlim_cur < 65536
                  ? (int)rl.rlim_cur
                  : 65536;
    pid_t parent = getpid();
    pid_t pid = fork();
    if (pid == 0) {
        setsid();
        if (write(ready[1], "s", 1) != 1)
            _exit(127);
        struct sigaction dfl {};
        dfl.sa_handler = SIG_DFL;
        for (int s = 1; s < NSIG; s++)
            sigaction(s, &dfl, nullptr);
        sigset_t none;
        sigemptyset(&none);
        sigprocmask(SIG_SETMASK, &none, nullptr);
        int o = p[1];
        if (kind == VerbKind::Read) {
            if (prctl(PR_SET_PDEATHSIG, SIGTERM) != 0 || getppid() != parent)
                _exit(127);
        } else {
            o = ::open(outp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
        }
        if (o < 0 || dup2(null, 0) < 0 || dup2(o, 1) < 0 || dup2(o, 2) < 0)
            _exit(127);
#ifdef SYS_close_range
        if (syscall(SYS_close_range, 3u, ~0u, 0u) != 0)
#endif
            for (int fd = 3; fd < top; fd++)
                ::close(fd);
        execve(av[0], av.data(), envp);
        _exit(127);
    }
    int fe = errno;
    ::close(null);
    ::close(ready[1]);
    char got;
    ssize_t rn;
    do
        rn = pid > 0 ? read(ready[0], &got, 1) : 0;
    while (rn < 0 && errno == EINTR);
    ::close(ready[0]);
    if (p[1] >= 0)
        ::close(p[1]);
    if (pid < 0) {
        if (p[0] >= 0)
            ::close(p[0]);
        why = strerror(fe);
        return false;
    }
    if (p[0] >= 0)
        fcntl(p[0], F_SETFL, O_NONBLOCK);
    out_ = p[0];
    pid_ = pid;
    pgid_ = pid;
    kind_ = kind;
    verb_ = verb;
    bound_ms_ = bound_s * 1000;
    start_ = now;
    term_at_ = -1;
    status_ = -1;
    reaped_ = adopted_ = cut_ = false;
    buf_.clear();
    char line[160];
    int n = snprintf(line, sizeof line, "%d %d %s %d %lld %s\n", (int)pid, (int)pid,
                     kind == VerbKind::Read ? "read" : "write", bound_s, (long long)now, verb.c_str());
    if (n <= 0 || !write_atomic(record(), line, (size_t)std::min<int>(n, (int)sizeof line - 1))) {
        fprintf(stderr, "funeos-rescue: %s not written, %s stopped\n", record().c_str(), verb.c_str());
        ::kill(-pid, SIGKILL);
        int st = 0;
        pid_t got;
        do
            got = waitpid(pid, &st, 0);
        while (got < 0 && errno == EINTR);
        if (out_ >= 0)
            ::close(out_);
        out_ = -1;
        pid_ = pgid_ = -1;
        why = "verb record not written";
        return false;
    }
    return true;
}

bool RescueRun::adopt(int64_t now)
{
    if (live())
        return true;
    std::string t = read_small(record());
    int pid = 0, pgid = 0, bound = 0;
    long long at = 0;
    char kind[8] = {}, verb[64] = {};
    bool ok = sscanf(t.c_str(), "%d %d %7s %d %lld %63s", &pid, &pgid, kind, &bound, &at, verb) == 6 && pid > 0 &&
              pgid > 0 && (!strcmp(kind, "read") || !strcmp(kind, "write"));
    if (ok && (::kill(-pgid, 0) == 0 || errno == EPERM)) {
        pid_ = pid;
        pgid_ = pgid;
        kind_ = strcmp(kind, "read") == 0 ? VerbKind::Read : VerbKind::Write;
        verb_ = verb;
        bound_ms_ = bound * 1000;
        start_ = at <= now ? at : now;
        term_at_ = -1;
        status_ = -1;
        reaped_ = cut_ = false;
        adopted_ = true;
        buf_.clear();
        return true;
    }
    unlink(record().c_str());
    return false;
}

void RescueRun::drain()
{
    if (out_ < 0)
        return;
    char b[1024];
    for (;;) {
        ssize_t n = read(out_, b, sizeof b);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            break;
        buf_.append(b, (size_t)n);
        if (buf_.size() > kOutTail)
            buf_.erase(0, buf_.size() - kOutTail);
    }
}

bool RescueRun::group_live() { return ::kill(-pgid_, 0) == 0 || errno == EPERM; }

void RescueRun::poll(int64_t now)
{
    if (!live())
        return;
    drain();
    if (!reaped_) {
        int st = 0;
        pid_t r = waitpid(pid_, &st, WNOHANG);
        if (r == pid_) {
            reaped_ = true;
            status_ = WIFEXITED(st) ? WEXITSTATUS(st) : -1;
        } else if (r < 0 && errno == ECHILD) {
            reaped_ = true;
            adopted_ = true;
        }
    }
    if (kind_ == VerbKind::Read && bound_ms_ > 0 && now - start_ >= bound_ms_ && term_at_ < 0 && group_live()) {
        ::kill(-pgid_, SIGTERM);
        term_at_ = now;
        cut_ = true;
    }
    if (term_at_ >= 0 && now - term_at_ >= 2000 && group_live())
        ::kill(-pgid_, SIGKILL);
    if (reaped_ && !group_live())
        finish();
}

void RescueRun::finish()
{
    drain();
    done_ = {};
    done_.verb = verb_;
    done_.kind = kind_;
    done_.rc = status_;
    done_.known = !adopted_;
    done_.bound = cut_;
    done_.out = kind_ == VerbKind::Read ? buf_ : read_tail(out_file());
    if (out_ >= 0)
        ::close(out_);
    out_ = -1;
    pid_ = pgid_ = -1;
    unlink(record().c_str());
    have_ = true;
}

bool RescueRun::take(VerbDone& d)
{
    if (!have_)
        return false;
    d = done_;
    have_ = false;
    return true;
}

std::string RescueRun::progress() const
{
    if (!live())
        return "";
    return last_line(kind_ == VerbKind::Read ? buf_ : read_tail(out_file()));
}

void RescueRun::stop()
{
    if (!live() || kind_ == VerbKind::Write)
        return;
    ::kill(-pgid_, SIGTERM);
    for (int i = 0; i < 40 && group_live(); i++) {
        poll(start_);
        if (!live())
            return;
        usleep(50000);
    }
    if (group_live())
        ::kill(-pgid_, SIGKILL);
    if (!reaped_) {
        int st = 0;
        if (waitpid(pid_, &st, 0) == pid_)
            status_ = WIFEXITED(st) ? WEXITSTATUS(st) : -1;
        reaped_ = true;
    }
    for (int i = 0; i < 40 && group_live(); i++)
        usleep(50000);
    cut_ = true;
    finish();
}

}
