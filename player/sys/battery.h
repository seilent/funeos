#pragma once
#include <algorithm>
#include <array>
#include <climits>
#include <cstdint>
#include <deque>
#include <memory>
#include <pthread.h>
#include <string>
#include <type_traits>

#include "../board/board.h"

namespace fd {

constexpr int kBatteryQuietChecks = 30, kDrainLevel = 5;
constexpr bool kHeat = *board::kHeatFile != '\0';
constexpr int kNoHeat = INT_MIN, kHeatLimit = 600, kHeatCool = 550;
constexpr int kHeatKinds = board::kHeatScale.empty() ? 1 : 3;
constexpr int64_t kHeatMs = board::kHeatScale.empty() ? 40000 : 130000;

inline bool status_charging(const std::string& status) { return status == "Charging" || status == "Full"; }

inline bool ext_power(int ac, int usb, bool onbatt, const std::string& status)
{
    return (ac == 1 || usb == 1) && !onbatt && (!board::kExtNeedsCharging || status_charging(status));
}

class DrainWatch {
public:
    void reset() { *this = DrainWatch{}; }
    bool add(int mv, bool flows, int64_t now);
    int mv() const { return mean_.back(); }
    bool falls() const;
    bool charged() const { return charged_ >= 2; }

private:
    static constexpr int64_t kStepMs = 60000, kGapMs = 180000;
    static constexpr int kFallMv = 3;
    std::array<int, 10> mean_{};
    int64_t from_ = -1, at_ = 0;
    int full_ = 0, sum_ = 0, reads_ = 0, flows_ = 0, charged_ = 0;
};

struct BatteryPaths {
    std::string capacity, voltage, status, ac, usb, heat, dev_capacity, dev_onbatt, dev_lowbatt, dev_heat;
    std::string charger, flow, dev_mv, dev_flow, dev_status;
    static BatteryPaths at(const std::string& root, const std::string& dev_dir);
};

struct BatteryEvent {
    enum Type { Low, PowerOff } type;
    int capacity = 0;
};

class Battery {
public:
    explicit Battery(const BatteryPaths& p) : p_(p) {}
    ~Battery();
    Battery(const Battery&) = delete;
    Battery& operator=(const Battery&) = delete;
    void read();
    void start(int64_t now_ms);
    void check(bool poll);
    void changed();
    void drain(bool on);
    bool land(int64_t now_ms);
    bool waiting() const { return hurry_; }
    bool at_rest() const { return quiet_ == 0 && !warm() && (ext_ || cap_ > std::max(15, lowbatt_)); }
    int capacity() const { return drain_told_ ? std::min(cap_, kDrainLevel) : cap_; }
    int level() const { return cap_; }
    int raw() const { return raw_; }
    bool charging() const { return status_charging(status_); }
    bool charging_shown() const { return status_charging(shown_) && !no_flow_; }
    bool charging_now() const { return shown_ == "Charging" && !no_flow_; }
    bool external() const { return ext_; }
    bool powered() const { return powered_; }
    bool on_cable() const { return ac_ >= 0 || usb_ >= 0 ? ac_ == 1 || usb_ == 1 : charging(); }
    int usb() const { return usb_; }
    bool full() const { return status_ == "Full"; }
    int cell_mv() const { return mv_; }
    bool cable() const { return cable_in(ac_, usb_); }
    bool cable_now() const;
    bool onbatt() const { return onbatt_; }
    int heat() const { return heat_; }
    bool hot() const { return hot_; }
    bool heat_held() const { return heat_held_; }
    void heat_hold() { heat_held_ = true; }
    bool warm() const { return hot_ || heat_from_ >= 0 || (heat_ask_ && hurry_); }
    bool woke();
    bool take(BatteryEvent& e);

private:
    struct Facts {
        int cap = -1, ac = -1, usb = -1, lowbatt = 0, mv = 0, heat = kNoHeat, flow = -1;
        bool onbatt = false, ended = false;
        char status[32] = {};
    };
    struct Shared;
    struct Unplug {
        bool cable = false;
        int from = -1, raw = -1, rest = -1;
        int64_t at = 0;
    };
    struct NoUnplug {};
    static void read_cable(const BatteryPaths& p, Facts& f);
    static void read_level(const BatteryPaths& p, Facts& f);
    static void read_heat(const BatteryPaths& p, Facts& f);
    static bool cable_in(int ac, int usb) { return ac > 0 || usb > 0 || (ac < 0 && usb < 0); }
    static void* entry(void* arg);
    static void run(Shared& s);
    void ask(bool all);
    void set(const Facts& f, bool polled = false);
    void show_status();
    void follow_flow(const Facts& f, bool polled);
    int paced(int raw);
    void count(int64_t now);
    void count_cable();
    void heat_poll(int v, int64_t now);

    BatteryPaths p_;
    std::shared_ptr<Shared> s_;
    pthread_t th_{};
    std::deque<BatteryEvent> ev_;
    std::string status_, shown_;
    int64_t start_ = 0, paced_at_ = 0, level_at_ = 0, shown_at_ = 0, fell_at_ = -1;
    int64_t heat_from_ = -1, heat_at_ = 0, heat_asked_ = 0, heat_slept_ = 0;
    uint32_t want_ = 0, seen_ = 0, poll_at_ = 0;
    int cap_ = -1, raw_ = -1, ac_ = -1, usb_ = -1, lowbatt_ = 0, flags_ = 0, low_n_ = 0, quiet_ = 0, mv_ = 0;
    int heat_ = kNoHeat, heat_n_ = 0, heat_kinds_ = 0, flow_n_ = 0, flow_ = -1;
    DrainWatch drains_;
    [[no_unique_address]] std::conditional_t<board::kBatteryGauge, NoUnplug, Unplug> unplug_;
    std::array<int, kHeatKinds> heat_raw_{};
    bool ext_ = false, powered_ = false, fired_ = false, poll_ = false, hurry_ = false, drain_ = false;
    bool drain_told_ = false;
    bool onbatt_ = false, no_flow_ = false, hot_ = false, heat_ask_ = false, heat_said_ = false, heat_held_ = false;
};

}
