#include "scan.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <linux/input.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

namespace fd::rec {

Scanner::~Scanner()
{
    for (const Dev& d : devs_) {
        if (d.spy >= 0)
            ::close(d.spy);
        if (d.home && d.fd >= 0)
            ::close(d.fd);
    }
}

int Scanner::io(int fd, unsigned long req, void* arg) const
{
    return p_.input_io ? p_.input_io(fd, req, arg) : ::ioctl(fd, req, arg);
}

int Scanner::scan()
{
    DIR* dir = opendir(p_.input.c_str());
    if (!dir)
        return 0;
    std::vector<std::string> nodes;
    while (dirent* e = readdir(dir))
        if (!strncmp(e->d_name, "event", 5))
            nodes.push_back(p_.input + "/" + e->d_name);
    closedir(dir);
    std::sort(nodes.begin(), nodes.end());
    int n = 0;
    for (const std::string& node : nodes) {
        bool held = false;
        for (const Dev& d : devs_)
            held = held || d.node == node;
        if (held)
            continue;
        int fd = ::open(node.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0)
            continue;
        char name[128] = "";
        io(fd, EVIOCGNAME(sizeof name - 1), name);
        bool touch = *board::kInputTouch && strstr(name, board::kInputTouch), home = !strcmp(name, kHomeDev);
        if (!touch && !home && !key_device(name)) {
            ::close(fd);
            continue;
        }
        int clk = CLOCK_MONOTONIC;
        if (io(fd, EVIOCSCLOCKID, &clk) != 0)
            printf("pbrec: input %s '%s' keeps its own clock: %s\n", node.c_str(), printable(name, 64).c_str(),
                   strerror(errno));
        Dev d{node, name, fd, -1, touch};
        if (touch) {
            input_absinfo ax{}, ay{};
            if (const char* why = touch_absinfo(p_.input_io, fd, ax, ay)) {
                printf("pbrec: touch %s '%s' refused: mt absinfo x %d..%d y %d..%d, %s\n", node.c_str(),
                       printable(name, 64).c_str(), ax.minimum, ax.maximum, ay.minimum, ay.maximum, why);
                ::close(fd);
                continue;
            }
            int raw[2];
            if (const char* why = touch_seed(p_.input_io, fd, raw[0], raw[1])) {
                printf("pbrec: touch %s '%s' refused: mt slots, %s\n", node.c_str(), printable(name, 64).c_str(), why);
                ::close(fd);
                continue;
            }
            input_absinfo as{};
            if (io(fd, EVIOCGABS(ABS_MT_SLOT), &as) != 0) {
                printf("pbrec: touch %s '%s' refused: mt slots, %s\n", node.c_str(), printable(name, 64).c_str(),
                       strerror(errno));
                ::close(fd);
                continue;
            }
            int slot = as.value;
            in_.set_touch_ioctl(p_.input_io);
            in_.add_touch(fd, touch_cal(ax.minimum, ax.maximum, ay.minimum, ay.maximum), raw[0], raw[1], slot,
                          as.maximum + 1);
            if (log_touch_) {
                printf("pbrec: touch absinfo x %d..%d y %d..%d slot %d slots %d\n", ax.minimum, ax.maximum,
                       ay.minimum, ay.maximum, slot, as.maximum + 1);
                d.frames = 32;
                d.slot = slot;
                d.x = raw[0];
                d.y = raw[1];
            }
            touch_++;
        } else if (home) {
            Dev h{node, name, fd};
            h.home = true;
            devs_.push_back(h);
            printf("pbrec: input %s '%s' home\n", node.c_str(), printable(name, 64).c_str());
            n++;
            continue;
        } else {
            in_.add_keys(fd, name);
            keys_++;
        }
        d.spy = ::open(node.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        devs_.push_back(d);
        printf("pbrec: input %s '%s' %s\n", node.c_str(), printable(name, 64).c_str(), touch ? "touch" : "keys");
        n++;
    }
    return n;
}

void Scanner::spies(std::vector<int>& out) const
{
    for (const Dev& d : devs_)
        if (d.spy >= 0)
            out.push_back(d.spy);
}

void Scanner::on_spy(int fd)
{
    for (Dev& d : devs_) {
        if (d.spy != fd)
            continue;
        input_event ev[16];
        ssize_t n;
        while ((n = ::read(fd, ev, sizeof ev)) > 0)
            for (int i = 0; i < (int)(n / (ssize_t)sizeof *ev); i++) {
                const input_event& e = ev[i];
                if (e.type == EV_ABS && e.code == ABS_MT_SLOT)
                    d.slot = e.value;
                else if (e.type == EV_ABS && e.code == ABS_MT_TRACKING_ID)
                    d.id = e.value;
                else if (e.type == EV_ABS && e.code == ABS_MT_POSITION_X)
                    d.x = e.value;
                else if (e.type == EV_ABS && e.code == ABS_MT_POSITION_Y)
                    d.y = e.value;
                else if (e.type == EV_KEY && e.code == BTN_TOUCH)
                    d.btn = e.value;
                else if (e.type == EV_SYN && e.code == SYN_REPORT && d.frames > 0) {
                    printf("pbrec: touch raw slot %d id %d x %d y %d btn %d\n", d.slot, d.id, d.x, d.y, d.btn);
                    d.frames--;
                }
                if (e.type != EV_SYN && !d.seen) {
                    printf("pbrec: first event %s type %d code %d\n", printable(d.name, 64).c_str(), e.type, e.code);
                    d.seen = true;
                }
                if (d.seen && d.frames == 0) {
                    ::close(d.spy);
                    d.spy = -1;
                    return;
                }
            }
        return;
    }
}

void Scanner::homes(std::vector<int>& out) const
{
    for (const Dev& d : devs_)
        if (d.home && d.fd >= 0)
            out.push_back(d.fd);
}

bool Scanner::on_home(int fd, std::vector<int64_t>& taps)
{
    for (size_t k = 0; k < devs_.size(); k++) {
        Dev& d = devs_[k];
        if (!d.home || d.fd != fd)
            continue;
        input_event ev[16];
        ssize_t n;
        while ((n = ::read(fd, ev, sizeof ev)) > 0)
            for (int i = 0; i < (int)(n / (ssize_t)sizeof *ev); i++) {
                if (ev[i].type != EV_KEY || ev[i].code != kHomeCode)
                    continue;
                int64_t ms = (int64_t)ev[i].input_event_sec * 1000 + ev[i].input_event_usec / 1000;
                if (ev[i].value == 1) {
                    d.down = true;
                    d.at = ms;
                } else if (ev[i].value == 0 && d.down) {
                    d.down = false;
                    taps.push_back(d.at);
                }
            }
        if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
            printf("pbrec: input %s '%s' lost\n", d.node.c_str(), printable(d.name, 64).c_str());
            ::close(d.fd);
            devs_.erase(devs_.begin() + (long)k);
            return false;
        }
        return true;
    }
    return false;
}

void Scanner::forget(int fd)
{
    for (size_t i = 0; i < devs_.size(); i++)
        if (devs_[i].fd == fd) {
            printf("pbrec: input %s '%s' lost\n", devs_[i].node.c_str(), printable(devs_[i].name, 64).c_str());
            if (devs_[i].spy >= 0)
                ::close(devs_[i].spy);
            (devs_[i].touch ? touch_ : keys_)--;
            devs_.erase(devs_.begin() + (long)i);
            return;
        }
}

}
