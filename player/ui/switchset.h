#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "../sys/cpuboost.h"
#include "prefs.h"

namespace fd {

constexpr uint8_t kSwLock = 1, kSwWireless = 2, kSwLowPower = 4;
constexpr size_t kSwSavedMax = 8;

struct SwPos {
    uint8_t acts = 0;
    std::string saved;
};

struct SwLow {
    int screen_off_s = 10;
    int brightness = 20;
    int cpu = 0;
    bool saver_off = true;
    bool fetch_off = true;
};

struct SwSaved {
    std::string name;
    Overlay ov;
};

struct SwitchCfg {
    SwPos held = {kSwLock, std::string()};
    SwPos free;
    uint8_t lock = 0;
    SwLow low;
    std::vector<SwSaved> saved;
};

struct SwitchPlan {
    Overlay ov;
    int cpu = 0;
};

SwitchCfg parse_switch(const std::string& text);
SwitchPlan switch_plan(const SwitchCfg& c, bool held, const Prefs& base);

class SwitchStore {
public:
    void attach(const std::string& dir) { dir_ = dir; }
    void load();
    const SwitchCfg& get() const { return c_; }
    std::string path() const { return dir_ + "/switch.ini"; }

private:
    std::string dir_;
    SwitchCfg c_;
};

}
