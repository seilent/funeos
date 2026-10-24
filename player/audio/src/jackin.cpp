#include "jackin.h"
#include <cerrno>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <linux/input.h>
#include <sys/ioctl.h>
#include <unistd.h>

namespace fa {

InputJack::~InputJack()
{
    if (fd_ >= 0)
        close(fd_);
}

bool InputJack::open(const std::string& name, int event_fd)
{
    name_ = name;
    if (name_.empty()) {
        if (event_fd >= 0)
            close(event_fd);
        return false;
    }
    scan_ = event_fd == -2;
    if (scan_)
        find();
    else
        fd_ = event_fd;
    if (fd_ >= 0) {
        fcntl(fd_, F_SETFL, fcntl(fd_, F_GETFL) | O_NONBLOCK);
        read_switch();
    }
    return true;
}

bool InputJack::find()
{
    DIR* dir = opendir("/dev/input");
    while (dir && fd_ < 0) {
        dirent* e = readdir(dir);
        if (!e)
            break;
        if (strncmp(e->d_name, "event", 5))
            continue;
        std::string p = std::string("/dev/input/") + e->d_name;
        int f = ::open(p.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (f < 0)
            continue;
        char n[128] = "";
        ioctl(f, EVIOCGNAME(sizeof n - 1), n);
        if (name_ == n)
            fd_ = f;
        else
            close(f);
    }
    if (dir)
        closedir(dir);
    return fd_ >= 0;
}

bool InputJack::read_switch()
{
    constexpr size_t kBits = 8 * sizeof(unsigned long);
    unsigned long sw[SW_MAX / kBits + 1] = {};
    if (fd_ < 0 || ioctl(fd_, EVIOCGSW(sizeof sw), sw) < 0)
        return false;
    int v = (int)((sw[SW_HEADPHONE_INSERT / kBits] >> (SW_HEADPHONE_INSERT % kBits)) & 1);
    bool changed = v != state_;
    state_ = v;
    return changed;
}

bool InputJack::reread()
{
    if (fd_ < 0 && (!scan_ || !find()))
        return false;
    return read_switch();
}

bool InputJack::handle()
{
    if (fd_ < 0)
        return false;
    int was = state_;
    input_event ev[16];
    ssize_t n;
    while ((n = read(fd_, ev, sizeof ev)) > 0)
        for (ssize_t i = 0; i < n / (ssize_t)sizeof *ev; i++)
            if (ev[i].type == EV_SW && ev[i].code == SW_HEADPHONE_INSERT)
                state_ = ev[i].value != 0;
            else if (ev[i].type == EV_SYN && ev[i].code == SYN_DROPPED)
                read_switch();
    if (n == 0 || (n < 0 && errno != EAGAIN && errno != EINTR)) {
        close(fd_);
        fd_ = -1;
    }
    return state_ != was;
}

}
