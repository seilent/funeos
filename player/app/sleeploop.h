#pragma once
#include <cstdint>
#include <functional>

namespace fd {

class App;
class Input;
class LinkServer;
class Sleeper;
class SleepRun;
struct SleepFacts;
struct SleepWake;

constexpr int64_t kSleepTtyReadMs = 1000;

class SleepLoop {
public:
    SleepLoop(App& app, SleepRun& run, Sleeper& sleeper, Input& in, LinkServer* link, std::function<int64_t()> clock,
              std::function<bool()> cable);

    bool busy() const;
    SleepWake step(int64_t now, const SleepFacts& facts, bool playing);

private:
    bool start(int64_t now, bool menu, bool playing);
    void menu_entry(int64_t now, bool playing);
    void pend(const SleepWake& w);
    bool ride(int64_t now);

    App& app_;
    SleepRun& run_;
    Sleeper& sleeper_;
    Input& in_;
    LinkServer* link_;
    std::function<int64_t()> clock_;
    std::function<bool()> cable_;
    bool menu_ = false, menu_wait_ = false, pending_ = false, linked_ = false, timer_ = false, tty_ = false;
    int others_ = 0;
    int64_t tty_at_ = -1;
};

}
