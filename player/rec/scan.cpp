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
    for (const Dev& d : devs_)
        if (d.spy >= 0)
            ::close(d.spy);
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
        bool touch = *board::kInputTouch && strstr(name, board::kInputTouch);
        if (!touch && !key_device(name)) {
            ::close(fd);
            continue;
        }
        int clk = CLOCK_MONOTONIC;
        if (io(fd, EVIOCSCLOCKID, &clk) != 0)
            printf("pbrec: input %s '%s' keeps its own clock: %s\n", node.c_str(), printable(name, 64).c_str(),
                   strerror(errno));
        if (touch) {
            input_absinfo ax{}, ay{};
            bool mt = io(fd, EVIOCGABS(ABS_MT_POSITION_X), &ax) == 0 && ax.maximum > 0;
            if (mt) {
                io(fd, EVIOCGABS(ABS_MT_POSITION_Y), &ay);
            } else {
                io(fd, EVIOCGABS(ABS_X), &ax);
                io(fd, EVIOCGABS(ABS_Y), &ay);
            }
            int raw[2] = {ax.value, ay.value};
            for (int i = 0; mt && i < 2; i++) {
                struct {
                    uint32_t code;
                    int32_t v[kTouchSlots];
                } r{};
                r.code = i ? ABS_MT_POSITION_Y : ABS_MT_POSITION_X;
                if (io(fd, EVIOCGMTSLOTS(sizeof r), &r) == 0)
                    raw[i] = r.v[0];
            }
            input_absinfo as{};
            bool ms = mt && io(fd, EVIOCGABS(ABS_MT_SLOT), &as) == 0;
            int slot = ms ? as.value : 0;
            in_.set_touch_ioctl(p_.input_io);
            in_.add_touch(fd, touch_cal(ax.minimum, ax.maximum, ay.minimum, ay.maximum), raw[0], raw[1], slot,
                          ms ? as.maximum + 1 : 1);
            touch_++;
        } else {
            in_.add_keys(fd, name);
            keys_++;
        }
        int spy = ::open(node.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        devs_.push_back({node, name, fd, spy, touch});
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
                if (ev[i].type == EV_SYN)
                    continue;
                printf("pbrec: first event %s type %d code %d\n", printable(d.name, 64).c_str(), ev[i].type,
                       ev[i].code);
                ::close(d.spy);
                d.spy = -1;
                return;
            }
        return;
    }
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
