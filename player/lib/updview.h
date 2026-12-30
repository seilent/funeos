#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace fd {

enum class UpdPhase : uint8_t { Idle, Looking, Newer, Downloading, Waiting, Checking, Done, Failed };
enum class UpdWhy : uint8_t {
    None,
    UpToDate,
    Stopped,
    Closed,
    NoWifi,
    NoNetwork,
    Server,
    List,
    Signature,
    Older,
    Battery,
    NoSpace,
    NoCard,
    Storage,
    Taken,
    Held,
    Other,
    Memory,
    Write,
    Mismatch,
};

struct UpdView {
    UpdPhase phase = UpdPhase::Idle;
    UpdWhy why = UpdWhy::None;
    std::string version;
    std::vector<std::string> notes, player;
    uint64_t size = 0, done = 0, need = 0;
    int percent = 0, waited_s = 0, retry_s = 0, still_s = 0;
};

struct UpdCalls {
    const UpdView* view = nullptr;
    std::function<bool(int64_t)> look, start, stop;
};

}
