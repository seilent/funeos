#pragma once
#include <cstddef>
#include <cstdint>
#include <string>

#include "release.h"

namespace fd::inst {

constexpr size_t kMiscSector = 512, kBcbCommand = 32, kRecordAt = 64;
constexpr const char* kBcbRecovery = "boot-recovery";

struct SectorView {
    bool record = false;
    std::string bcb, kind, state, target, sha;
};

std::string install_sector(const Release& r, const std::string& model, int target, uint64_t floor);
SectorView sector_view(const std::string& sector);

}
