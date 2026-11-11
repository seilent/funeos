#pragma once
#include <cstdint>
#include <vector>

namespace fd {

struct ArtistKeys {
    std::vector<uint64_t> keep, old, left;
};

}
