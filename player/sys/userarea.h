#pragma once
#include <cstdint>
#include <functional>
#include <string>

namespace fd {

uint64_t area_floor(const std::string& data_dir);

struct Recovered {
    int songs = 0, others = 0, left = 0;
    bool done = true;
};

Recovered recover_lost(const std::string& lost, const std::string& area, const std::function<bool()>& stop);

}
