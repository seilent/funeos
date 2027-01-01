#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

#include "upt.h"

namespace fd {

class UptData {
public:
    using Read = std::function<bool(uint64_t off, uint8_t* p, size_t n)>;
    bool open(const UptEntry& e, Read read);
    bool get(uint64_t at, uint8_t* p, size_t n);

private:
    bool piece(size_t k, uint8_t* p);

    Read read_;
    uint64_t off_ = 0, full_ = 0, from_ = 0, part_ = 0;
    std::vector<uint64_t> ends_;
    std::vector<uint8_t> in_, held_;
    size_t held_k_ = SIZE_MAX;
};

}
