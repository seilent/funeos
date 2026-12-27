#include "held.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <unistd.h>
#include <vector>

#include "../core/keybits.h"
#include "../lib/util.h"

namespace fd {

namespace {

constexpr const char* kLogoEnds[] = {"funeos-bootlogo: shown", "funeos-bootlogo: no fb0 after",
                                     "funeos-bootlogo: dev/nobootlogo", "funeos-bootlogo: funeos runs"};

int open_adc(const std::string& root)
{
    std::string dir = root + "/sys/class/input";
    DIR* d = opendir(dir.c_str());
    if (!d)
        return -1;
    int fd = -1;
    while (dirent* e = readdir(d)) {
        if (strncmp(e->d_name, "event", 5) != 0)
            continue;
        if (trim(read_small(dir + "/" + e->d_name + "/device/name")) != board::kRescueKeyDev)
            continue;
        fd = ::open((root + "/dev/input/" + e->d_name).c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd >= 0)
            break;
    }
    closedir(d);
    return fd;
}

int64_t logo_ended(int fd)
{
    char b[1024];
    int64_t at = -1;
    for (;;) {
        ssize_t n = read(fd, b, sizeof b - 1);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            break;
        b[n] = 0;
        for (char* p = b; p;) {
            char* nl = strchr(p, '\n');
            std::string l = nl ? std::string(p, (size_t)(nl - p)) : std::string(p);
            p = nl ? nl + 1 : nullptr;
            bool end = false;
            for (const char* e : kLogoEnds)
                end = end || l.find(e) != std::string::npos;
            if (!end || at != -1)
                continue;
            unsigned prio = 0;
            unsigned long long seq = 0, us = 0;
            at = sscanf(l.c_str(), "%u,%llu,%llu", &prio, &seq, &us) == 3 ? (int64_t)(us / 1000) : -2;
        }
    }
    return at;
}

}

HeldRead held_read(const HeldEnv& e)
{
    HeldRead r;
    int64_t t0 = e.now(), window = -1, logo_end = -1;
    int fd = -1, km = -1;
    if (e.logo)
        km = ::open((e.root + "/dev/kmsg").c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    for (;;) {
        int64_t t = e.now();
        if (fd < 0) {
            fd = open_adc(e.root);
            if (fd >= 0 && !r.opened) {
                r.opened = true;
                window = t + e.window_ms;
            }
        }
        std::vector<int> codes;
        if (fd >= 0 && !key_bits(e.io, fd, codes)) {
            ::close(fd);
            fd = -1;
        } else if (fd >= 0 && e.key >= 0 && std::find(codes.begin(), codes.end(), e.key) != codes.end()) {
            r.held = true;
            r.at = t - t0;
            break;
        }
        if (e.logo) {
            int64_t at = km >= 0 && !r.logo_seen ? logo_ended(km) : -1;
            if (at != -1) {
                r.logo_seen = true;
                logo_end = (at == -2 ? t : at) + e.after_ms;
            }
            if (t - t0 >= e.cap_ms || (r.logo_seen && t >= logo_end))
                break;
        } else if (r.opened ? t >= window : t - t0 >= e.open_ms) {
            break;
        }
        e.sleep_ms(e.step_ms);
    }
    r.end = e.now() - t0;
    if (fd >= 0)
        ::close(fd);
    if (km >= 0)
        ::close(km);
    return r;
}

}
