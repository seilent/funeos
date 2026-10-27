#include "jackext.h"
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <linux/netlink.h>
#include <sys/socket.h>
#include <unistd.h>

namespace fa {

namespace {

constexpr const char* kCable = "HEADPHONE=";

std::string read_small(const std::string& path)
{
    int f = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (f < 0)
        return "";
    char buf[256];
    ssize_t n = read(f, buf, sizeof buf);
    close(f);
    return n > 0 ? std::string(buf, size_t(n)) : "";
}

bool ends_with(const char* s, const std::string& tail)
{
    size_t n = strlen(s);
    return n >= tail.size() && !memcmp(s + n - tail.size(), tail.data(), tail.size());
}

}

ExtconJack::~ExtconJack()
{
    if (fd_ >= 0)
        close(fd_);
}

bool ExtconJack::open(const std::string& spec, int event_fd)
{
    size_t s = spec.rfind('/');
    if (s == std::string::npos || s == 0 || s + 1 == spec.size()) {
        if (event_fd >= 0)
            close(event_fd);
        return false;
    }
    dir_ = spec.substr(0, s);
    name_ = spec.substr(s + 1);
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
    return true;
}

bool ExtconJack::find()
{
    DIR* d = opendir(dir_.c_str());
    if (!d)
        return false;
    long best = -1;
    while (dirent* e = readdir(d)) {
        if (strncmp(e->d_name, "extcon", 6))
            continue;
        char* end = nullptr;
        long n = strtol(e->d_name + 6, &end, 10);
        if (end == e->d_name + 6 || *end || n < 0 || (best >= 0 && n >= best))
            continue;
        std::string p = dir_ + "/" + e->d_name;
        if (read_small(p + "/name") != name_ + "\n" || read_small(p + "/state").find(kCable) == std::string::npos)
            continue;
        best = n;
    }
    closedir(d);
    if (best < 0)
        return false;
    node_ = "extcon" + std::to_string(best);
    return true;
}

bool ExtconJack::reread()
{
    if (name_.empty() || (node_.empty() && !find()))
        return false;
    std::string s = read_small(dir_ + "/" + node_ + "/state");
    size_t at = s.find(kCable);
    if (at == std::string::npos) {
        node_.clear();
        bool changed = state_ != -1;
        state_ = -1;
        return changed;
    }
    char c = s.c_str()[at + strlen(kCable)];
    int v = c == '1' ? 1 : c == '0' ? 0 : -1;
    bool changed = v != state_;
    state_ = v;
    return changed;
}

bool ExtconJack::handle()
{
    if (name_.empty() || fd_ < 0)
        return false;
    bool ours = false;
    std::string devpath = "/" + node_, named = "NAME=" + name_;
    char buf[2048];
    for (;;) {
        ssize_t n = read(fd_, buf, sizeof buf - 1);
        if (n <= 0)
            break;
        buf[n] = 0;
        for (ssize_t i = 0; i < n; i += ssize_t(strlen(buf + i)) + 1) {
            const char* l = buf + i;
            if (node_.empty() ? named == l : !strncmp(l, "DEVPATH=", 8) && ends_with(l, devpath))
                ours = true;
        }
    }
    return ours && reread();
}

}
