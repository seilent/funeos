#pragma once
#include <cstdint>
#include <functional>
#include <string>

#include "../sys/battery.h"
#include "../sys/uevent.h"

namespace fd {

struct HostPaths {
    std::string root, data, art, run, dev, fall, mount;
    bool refused = false;
};

using HostEnv = std::function<std::string(const char* name, const std::string& def)>;

HostPaths host_paths(const HostEnv& env, unsigned uid);
bool path_inside(const std::string& path, const std::string& root);
int run_lock(const std::string& run);
int host_exit(bool restart, bool activated, bool lost);

class MountWatch {
public:
    using Probe = std::function<bool(const std::string&)>;
    using Edge = std::function<void(bool out)>;
    void start(const std::string& mount, Probe mounted, Edge edge);
    void poll();
    bool out() const { return out_; }

private:
    std::string mount_;
    Probe mounted_;
    Edge edge_;
    bool out_ = false;
};

class HostPower {
public:
    static constexpr int64_t kRereadMs = 5000;
    explicit HostPower(const BatteryPaths& p) : b_(p) {}
    bool open() { return ev_.open(); }
    int fd() const { return ev_.fd(); }
    bool drain(int64_t now);
    bool read(int64_t now);
    bool uevent(const Uevent& e, int64_t now) { return e.subsystem == "power_supply" && read(now); }
    bool poll(int64_t now) { return now >= due() && read(now); }
    int64_t due() const { return at_ + kRereadMs; }
    bool powered() const { return b_.powered(); }

private:
    Battery b_;
    UeventSocket ev_;
    int64_t at_ = 0;
};

class PlayingMark {
public:
    void open(const std::string& path);
    void set(bool on);
    bool on() const { return on_; }

private:
    std::string path_;
    bool on_ = false;
};

}
