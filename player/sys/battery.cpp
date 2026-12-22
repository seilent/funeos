#include "battery.h"

#include <cstdio>
#include <cstdlib>
#include <unistd.h>

#include "../board/board.h"
#include "../core/log.h"
#include "../core/logevent.h"
#include "../lib/util.h"
#include "sd.h"

namespace fd {

namespace {

int number(const std::string& path, int def)
{
    std::string s = trim(read_small(path));
    if (s.empty() || s.find_first_not_of("0123456789") != std::string::npos || s.size() > 6)
        return def;
    return atoi(s.c_str());
}

}

BatteryPaths BatteryPaths::at(const std::string& root, const std::string& dev_dir)
{
    BatteryPaths p;
    p.capacity = root + board::kBatterySupply + "/capacity";
    if (board::kLpaSleep)
        p.voltage = root + board::kBatterySupply + "/voltage_now";
    p.status = root + board::kBatterySupply + "/status";
    if (*board::kAcOnline)
        p.ac = root + board::kAcOnline;
    p.usb = root + board::kUsbOnline;
#if FD_DEVCTL
    p.dev_capacity = dev_dir + "/capacity";
    p.dev_onbatt = dev_dir + "/onbatt";
    p.dev_lowbatt = dev_dir + "/lowbatt";
#else
    (void)dev_dir;
#endif
    return p;
}

void Battery::read()
{
    if (!p_.voltage.empty())
        read_small(p_.voltage);
    int c = number(access(p_.dev_capacity.c_str(), F_OK) == 0 ? p_.dev_capacity : p_.capacity, -1);
    cap_ = c <= 100 ? c : -1;
    status_ = trim(read_small(p_.status));
    int ac = number(p_.ac, -1), usb = number(p_.usb, -1);
    bool onbatt = access(p_.dev_onbatt.c_str(), F_OK) == 0;
    ext_ = ext_power(ac, usb, onbatt, status_);
    powered_ = !onbatt && (ac >= 0 || usb >= 0 ? ac == 1 || usb == 1 : status_ == "Charging") &&
               (!board::kExtNeedsCharging || charging());
}

bool Battery::cable() const
{
    return (!p_.ac.empty() && number(p_.ac, -1) != 0) || number(p_.usb, -1) != 0;
}

void Battery::poll(int64_t now)
{
    read();
    if (now - start_ < 30000)
        return;
    if (ext_ || cap_ < 0) {
        low_n_ = 0;
        return;
    }
    if (cap_ >= 16)
        flags_ = 0;
    int band = cap_ >= 11 && cap_ <= 15 ? 4 : cap_ >= 6 && cap_ <= 10 ? 2 : cap_ >= 1 && cap_ <= 5 ? 1 : 0;
    if (band && !(flags_ & band)) {
        flags_ |= band;
        ev_.push_back({BatteryEvent::Low, cap_});
        log_event("funeos: battery low %d %%\n", cap_);
    }
    if (cap_ > number(p_.dev_lowbatt, 0)) {
        low_n_ = 0;
        return;
    }
    if (++low_n_ >= 4 && !fired_) {
        fired_ = true;
        ev_.push_back({BatteryEvent::PowerOff, cap_});
        fprintf(stderr, "funeos: battery %d %% for %d polls, power off\n", cap_, low_n_);
    }
}

bool Battery::take(BatteryEvent& e)
{
    if (ev_.empty())
        return false;
    e = ev_.front();
    ev_.pop_front();
    return true;
}

}
