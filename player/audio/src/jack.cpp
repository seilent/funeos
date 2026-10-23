#include "jack.h"
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <linux/netlink.h>
#include <sys/socket.h>
#include <unistd.h>

namespace fa {

Headset::~Headset()
{
    if (fd_ >= 0)
        close(fd_);
}

bool Headset::open(const std::string& state_path, int event_fd)
{
    path_ = state_path;
    if (path_.empty()) {
        if (event_fd >= 0)
            close(event_fd);
        return false;
    }
    if (event_fd == -2) {
        fd_ = socket(AF_NETLINK, SOCK_DGRAM | SOCK_CLOEXEC, NETLINK_KOBJECT_UEVENT);
        if (fd_ >= 0) {
            sockaddr_nl a{};
            a.nl_family = AF_NETLINK;
            a.nl_groups = 1;
            if (bind(fd_, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0) {
                close(fd_);
                fd_ = -1;
            }
        }
    } else {
        fd_ = event_fd;
    }
    if (fd_ >= 0)
        fcntl(fd_, F_SETFL, fcntl(fd_, F_GETFL) | O_NONBLOCK);
    reread();
    return state_ >= 0;
}

bool Headset::reread()
{
    if (path_.empty())
        return false;
    int f = ::open(path_.c_str(), O_RDONLY | O_CLOEXEC);
    if (f < 0)
        return false;
    char buf[16] = {};
    ssize_t n = read(f, buf, sizeof buf - 1);
    close(f);
    if (n <= 0)
        return false;
    int v = atoi(buf);
    bool changed = v != state_;
    state_ = v;
    return changed;
}

bool Headset::handle()
{
    if (path_.empty())
        return false;
    bool ours = false;
    char buf[2048];
    for (;;) {
        ssize_t n = read(fd_, buf, sizeof buf - 1);
        if (n <= 0)
            break;
        buf[n] = 0;
        for (ssize_t i = 0; i < n; i += ssize_t(strlen(buf + i)) + 1)
            if (!strcmp(buf + i, "SWITCH_NAME=headset") || strstr(buf + i, "/switch/headset"))
                ours = true;
    }
    return ours && reread();
}

}
