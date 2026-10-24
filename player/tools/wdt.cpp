#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <linux/watchdog.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <string>
#include <unistd.h>

namespace {

bool put(const char* path, const char* text)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0)
        return false;
    size_t n = strlen(text);
    bool ok = write(fd, text, n) == (ssize_t)n;
    return close(fd) == 0 && ok;
}

void warn(const char* what)
{
    fprintf(stderr, "funeos-wdt: %s: %s\n", what, strerror(errno));
}

std::string stamp(const char* path)
{
    char b[64];
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return "";
    ssize_t n = read(fd, b, sizeof b);
    close(fd);
    return n > 0 ? std::string(b, (size_t)n) : "";
}

int64_t now_ms()
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

}

int main(int argc, char** argv)
{
    const char* dev = argc > 1 ? argv[1] : "/dev/watchdog";
    const char* pidfile = argc > 2 ? argv[2] : "/tmp/funeos/funeos-wdt.pid";
    int timeout = argc > 3 ? atoi(argv[3]) : 20;
    int every = argc > 4 ? atoi(argv[4]) : 5000;
    const char* feed = argc > 5 ? argv[5] : nullptr;
    int fresh = argc > 6 ? atoi(argv[6]) : 0;
    char tmp[4096], pid[16];
    if (argc > 7 || argc == 6 || timeout <= 0 || every <= 0 || (feed && fresh <= 0) ||
        snprintf(tmp, sizeof tmp, "%s.tmp", pidfile) >= (int)sizeof tmp) {
        fprintf(stderr, "usage: funeos-wdt [DEV [PIDFILE [TIMEOUT_S [PING_MS [FEED FRESH_S]]]]]\n");
        return 2;
    }
#if !defined(__SANITIZE_ADDRESS__) && !defined(__SANITIZE_THREAD__)
    if (mlockall(MCL_CURRENT | MCL_FUTURE) != 0)
        warn("mlockall");
#endif
    if (setpriority(PRIO_PROCESS, 0, -20) != 0)
        warn("nice -20");
    if (!put("/proc/self/oom_score_adj", "-1000"))
        warn("oom_score_adj");
    sigset_t stop;
    sigemptyset(&stop);
    sigaddset(&stop, SIGTERM);
    sigaddset(&stop, SIGINT);
    sigprocmask(SIG_BLOCK, &stop, nullptr);
    signal(SIGHUP, SIG_IGN);
    signal(SIGPIPE, SIG_IGN);
    int fd = open(dev, O_WRONLY | O_CLOEXEC);
    if (fd < 0) {
        warn(dev);
        return 1;
    }
    if (ioctl(fd, WDIOC_SETTIMEOUT, &timeout) != 0)
        warn("WDIOC_SETTIMEOUT");
    snprintf(pid, sizeof pid, "%d\n", (int)getpid());
    if (!put(tmp, pid) || rename(tmp, pidfile) != 0) {
        warn(pidfile);
        unlink(tmp);
        if (write(fd, "V", 1) != 1)
            warn("magic close");
        close(fd);
        return 1;
    }
    struct timespec ts = {every / 1000, (long)(every % 1000) * 1000000L};
    bool failed = false;
    std::string last;
    int64_t changed = -1;
    for (;;) {
        if (feed) {
            std::string s = stamp(feed);
            if (!s.empty() && s != last) {
                last = s;
                changed = now_ms();
            }
        }
        bool ping = !feed || (changed >= 0 && now_ms() - changed <= (int64_t)fresh * 1000);
        if (ping && write(fd, ".", 1) != 1 && !failed) {
            warn("ping");
            failed = true;
        }
        int sig = sigtimedwait(&stop, nullptr, &ts);
        if (sig == SIGTERM || sig == SIGINT)
            break;
    }
    if (write(fd, "V", 1) != 1)
        warn("magic close");
    close(fd);
    unlink(pidfile);
    return 0;
}
