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
enum class SleepBlock : uint8_t;

constexpr int64_t kSleepTtyReadMs = 1000, kSleepGateLogMs = 10000, kSleepKeyWaitMs = 100,
                  kSleepLightMs = 300, kSleepLookMs = 5000;

class SleepLoop {
public:
    SleepLoop(App& app, SleepRun& run, Sleeper& sleeper, Input& in, LinkServer* link, std::function<int64_t()> clock,
              std::function<bool()> cable, std::function<int64_t()> look);

    bool busy() const;
    SleepWake step(int64_t now, const SleepFacts& facts, bool playing);

private:
    SleepWake turn(int64_t now, const SleepFacts& facts, bool playing);
    bool start(int64_t now, bool menu, bool playing);
    void menu_entry(int64_t now, bool playing);
    void pend(const SleepWake& w);
    bool ride(int64_t now);
    void held(int64_t now, SleepBlock b);
    void reset_held();

    App& app_;
    SleepRun& run_;
    Sleeper& sleeper_;
    Input& in_;
    LinkServer* link_;
    std::function<int64_t()> clock_;
    std::function<bool()> cable_;
    std::function<int64_t()> look_;
    bool menu_ = false, menu_wait_ = false, pending_ = false, linked_ = false, timer_ = false, tty_ = false,
         looks_ = false;
    int others_ = 0;
    int64_t light_at_ = -1, tty_at_ = -1, held_from_ = -1, held_at_ = INT64_MIN / 2;
    uint32_t held_ = 0, keys_ = 0;
};

}
