#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace fd {

enum class FindState : uint8_t { Off, Loading, Found, Nothing, NoNetwork, CardFull, AreaFull, Failed, Saving, Saved };

struct FindRow {
    std::string title, artist;
    int64_t ms = 0;
};

struct FindView {
    FindState state = FindState::Off;
    bool can = false;
    uint32_t seq = 0;
    std::vector<FindRow> rows;
};

struct FindCalls {
    std::function<void(uint32_t track, const std::string& title, const std::string& artist)> search;
    std::function<void(size_t row)> pick;
    std::function<void()> stop;
};

}
