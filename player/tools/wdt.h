#pragma once
#include <cerrno>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <linux/watchdog.h>
#include <string>
#include <unistd.h>

namespace fd {

using WdtIoctl = int (*)(int fd, unsigned long req, void* arg);

inline bool wdt_put(const char* path, const char* text)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0)
        return false;
    size_t n = strlen(text);
    bool ok = write(fd, text, n) == (ssize_t)n;
    return close(fd) == 0 && ok;
}

inline void wdt_warn(const char* what)
{
    fprintf(stderr, "funeos-wdt: %s: %s\n", what, strerror(errno));
}

inline std::string wdt_stamp(const char* path)
{
    char b[64];
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return "";
    ssize_t n = read(fd, b, sizeof b);
    close(fd);
    return n > 0 ? std::string(b, (size_t)n) : "";
}

inline int64_t wdt_now_ms()
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

inline int wdt_run(const char* dev, const char* pidfile, const char* tmp, int timeout, int every, const char* feed,
                   int fresh, WdtIoctl io)
{
    char pid[16];
    sigset_t stop;
    sigemptyset(&stop);
    sigaddset(&stop, SIGTERM);
    sigaddset(&stop, SIGINT);
    sigprocmask(SIG_BLOCK, &stop, nullptr);
    signal(SIGHUP, SIG_IGN);
    signal(SIGPIPE, SIG_IGN);
    int fd = open(dev, O_WRONLY | O_CLOEXEC);
    if (fd < 0) {
        wdt_warn(dev);
        return 1;
    }
    int set = timeout, got = 0;
    bool ok = false;
    if (io(fd, WDIOC_SETTIMEOUT, &set) != 0)
        wdt_warn("WDIOC_SETTIMEOUT");
    else if (io(fd, WDIOC_GETTIMEOUT, &got) != 0)
        wdt_warn("WDIOC_GETTIMEOUT");
    else if (got != timeout)
        fprintf(stderr, "funeos-wdt: WDIOC_GETTIMEOUT: %d s, not %d s\n", got, timeout);
    else
        ok = true;
    snprintf(pid, sizeof pid, "%d\n", (int)getpid());
    if (ok && (!wdt_put(tmp, pid) || rename(tmp, pidfile) != 0)) {
        wdt_warn(pidfile);
        unlink(tmp);
        ok = false;
    }
    if (!ok) {
        if (write(fd, "V", 1) != 1)
            wdt_warn("magic close");
        close(fd);
        return 1;
    }
    struct timespec ts = {every / 1000, (long)(every % 1000) * 1000000L};
    bool failed = false;
    std::string last;
    int64_t changed = -1;
    for (;;) {
        if (feed) {
            std::string s = wdt_stamp(feed);
            if (!s.empty() && s != last) {
                last = s;
                changed = wdt_now_ms();
            }
        }
        bool ping = !feed || (changed >= 0 && wdt_now_ms() - changed <= (int64_t)fresh * 1000);
        if (ping && write(fd, ".", 1) != 1 && !failed) {
            wdt_warn("ping");
            failed = true;
        }
        int sig = sigtimedwait(&stop, nullptr, &ts);
        if (sig == SIGTERM || sig == SIGINT)
            break;
    }
    if (write(fd, "V", 1) != 1)
        wdt_warn("magic close");
    close(fd);
    unlink(pidfile);
    return 0;
}

}
