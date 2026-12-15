#pragma once
#include <cstdint>
#include <deque>
#include <string>

#include "../board/board.h"

namespace fd {

inline bool status_charging(const std::string& status) { return status == "Charging" || status == "Full"; }

inline bool ext_power(int ac, int usb, bool onbatt, const std::string& status)
{
    return (ac == 1 || usb == 1) && !onbatt && (!board::kExtNeedsCharging || status_charging(status));
}

struct BatteryPaths {
    std::string capacity, voltage, status, ac, usb, dev_capacity, dev_onbatt, dev_lowbatt;
    static BatteryPaths at(const std::string& root, const std::string& dev_dir);
};

struct BatteryEvent {
    enum Type { Low, PowerOff } type;
    int capacity = 0;
};

class Battery {
public:
    explicit Battery(const BatteryPaths& p) : p_(p) {}
    void start(int64_t now_ms) { start_ = now_ms; }
    void read();
    void poll(int64_t now_ms);
    int capacity() const { return cap_; }
    bool charging() const { return status_charging(status_); }
    bool charging_now() const { return status_ == "Charging"; }
    bool external() const { return ext_; }
    bool powered() const { return powered_; }
    bool cable() const;
    bool take(BatteryEvent& e);

private:
    BatteryPaths p_;
    std::deque<BatteryEvent> ev_;
    std::string status_;
    int64_t start_ = 0;
    int cap_ = -1, flags_ = 0, low_n_ = 0;
    bool ext_ = false, powered_ = false, fired_ = false;
};

}
