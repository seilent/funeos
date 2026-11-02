#pragma once
#include <string>

namespace fd::inst {

constexpr int kPcBatteryLow = 20;

class Awake {
public:
    Awake() = default;
    ~Awake();
    Awake(const Awake&) = delete;
    Awake& operator=(const Awake&) = delete;
    bool start(std::string& why);
    void stop();
    bool on() const { return on_; }

private:
    bool on_ = false;
#ifndef _WIN32
    int pid_ = -1, fd_ = -1;
#endif
};

struct PcPower {
    bool known = false, on_battery = false;
    int percent = -1;
};

PcPower pc_power();
bool pc_battery_low(const PcPower& p);

}
