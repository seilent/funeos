#include "uevent.h"

#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <linux/netlink.h>
#include <sys/socket.h>
#include <unistd.h>
#include <utility>

namespace fd {

bool parse_uevent(const char* buf, size_t n, Uevent& out)
{
    out = Uevent{};
    size_t i = 0;
    while (i < n) {
        size_t len = strnlen(buf + i, n - i);
        std::string kv(buf + i, len);
        i += len + 1;
        size_t eq = kv.find('=');
        if (eq == std::string::npos)
            continue;
        std::string k = kv.substr(0, eq), v = kv.substr(eq + 1);
        if (k == "ACTION")
            out.action = v;
        else if (k == "SUBSYSTEM")
            out.subsystem = v;
        else if (k == "DEVNAME")
            out.devname = v.compare(0, 5, "/dev/") == 0 ? v.substr(5) : v;
        else if (k == "DEVTYPE")
            out.devtype = v;
        else if (k == "POWER_SUPPLY_NAME")
            out.supply = v;
        else if (k == "USB_STATE")
            out.usb_state = v;
        else if (k == "HOLD_STATE")
            out.hold = v;
    }
    return !out.action.empty() && !out.subsystem.empty();
}

UeventSocket::~UeventSocket()
{
    if (fd_ >= 0)
        ::close(fd_);
}

bool UeventSocket::open()
{
    fd_ = socket(AF_NETLINK, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, NETLINK_KOBJECT_UEVENT);
    if (fd_ < 0)
        return false;
    sockaddr_nl a{};
    a.nl_family = AF_NETLINK;
    a.nl_groups = 1;
    if (bind(fd_, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0) {
        ::close(fd_);
        fd_ = -1;
        return false;
    }
    return true;
}

bool UeventSocket::next(Uevent& e)
{
    if (fd_ < 0)
        return false;
    char buf[4096];
    for (;;) {
        ssize_t n = read(fd_, buf, sizeof buf);
        if (n < 0 && errno == ENOBUFS) {
            lost_ = true;
            continue;
        }
        if (n <= 0)
            return false;
        if (parse_uevent(buf, (size_t)n, e))
            return true;
    }
}

bool UeventSocket::lost() { return std::exchange(lost_, false); }

}
