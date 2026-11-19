#include <cstdio>
#include <cstdlib>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/resource.h>

#include "wdt.h"

namespace {

int sys_ioctl(int fd, unsigned long req, void* arg) { return ioctl(fd, req, arg); }

}

int main(int argc, char** argv)
{
    const char* dev = argc > 1 ? argv[1] : "/dev/watchdog";
    const char* pidfile = argc > 2 ? argv[2] : "/tmp/funeos/funeos-wdt.pid";
    int timeout = argc > 3 ? atoi(argv[3]) : 20;
    int every = argc > 4 ? atoi(argv[4]) : 5000;
    const char* feed = argc > 5 ? argv[5] : nullptr;
    int fresh = argc > 6 ? atoi(argv[6]) : 0;
    char tmp[4096];
    if (argc > 7 || argc == 6 || timeout <= 0 || every <= 0 || (feed && fresh <= 0) ||
        snprintf(tmp, sizeof tmp, "%s.tmp", pidfile) >= (int)sizeof tmp) {
        fprintf(stderr, "usage: funeos-wdt [DEV [PIDFILE [TIMEOUT_S [PING_MS [FEED FRESH_S]]]]]\n");
        return 2;
    }
#if !defined(__SANITIZE_ADDRESS__) && !defined(__SANITIZE_THREAD__)
    if (mlockall(MCL_CURRENT | MCL_FUTURE) != 0)
        fd::wdt_warn("mlockall");
#endif
    if (setpriority(PRIO_PROCESS, 0, -20) != 0)
        fd::wdt_warn("nice -20");
    if (!fd::wdt_put("/proc/self/oom_score_adj", "-1000"))
        fd::wdt_warn("oom_score_adj");
    return fd::wdt_run(dev, pidfile, tmp, timeout, every, feed, fresh, sys_ioctl);
}
