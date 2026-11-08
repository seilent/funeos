#include "hostvolume.h"

#include <algorithm>

namespace fa {

bool HostVolume::open()
{
    close();
    if (ops_->open(&ctl_, name_) != 0 || !ctl_) {
        ctl_ = nullptr;
        error_ = "no named ctl";
        return false;
    }
    if (!ops_->ext(ctl_)) {
        close();
        error_ = "the named ctl is no ext ctl";
        return false;
    }
    if (ops_->range(ctl_, &lo_, &hi_) != 0 || hi_ <= lo_) {
        close();
        error_ = "no master range";
        return false;
    }
    fd_ = ops_->fd(ctl_);
    opens_++;
    error_ = "";
    return read();
}

void HostVolume::close()
{
    if (ctl_) {
        ops_->close(ctl_);
        ctl_ = nullptr;
    }
}

int HostVolume::to_percent(long v) const
{
    long n = ((std::clamp(v, lo_, hi_) - lo_) * 100 + (hi_ - lo_) / 2) / (hi_ - lo_);
    return int(n);
}

bool HostVolume::read()
{
    long v = 0;
    bool on = true;
    if (!ctl_ || ops_->get(ctl_, &v, &on) != 0)
        return false;
    value_ = v;
    on_ = on;
    percent_ = to_percent(v);
    return true;
}

bool HostVolume::pump()
{
    if (!ctl_)
        return false;
    int e = ops_->events(ctl_);
    if (e < 0) {
        close();
        error_ = "the named ctl failed";
        return false;
    }
    if (e == 0)
        return false;
    int was = percent_;
    bool on = on_;
    return read() && (percent_ != was || on_ != on);
}

bool HostVolume::set_percent(int n)
{
    if (!ctl_)
        return false;
    n = std::clamp(n, 0, 100);
    long v = lo_ + ((hi_ - lo_) * n + 50) / 100;
    if (ops_->set(ctl_, v) != 0)
        return false;
    value_ = v;
    percent_ = n;
    return true;
}

HostStep HostVolume::step(int n)
{
    if (set_percent(n))
        return HostStep::Written;
    int was = percent_;
    if (!open())
        return HostStep::Failed;
    if (percent_ != was)
        return HostStep::Moved;
    return set_percent(n) ? HostStep::Written : HostStep::Failed;
}

}
