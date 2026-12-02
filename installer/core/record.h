#pragma once
#include <cstddef>
#include <cstdint>
#include <string>

#include "release.h"

namespace fd::inst {

constexpr size_t kMiscSector = 512, kBcbCommand = 32, kRecordAt = 64;
constexpr const char* kBcbRecovery = "boot-recovery";

std::string install_sector(const A105Release& r, const std::string& model, int target, uint64_t floor);

}
