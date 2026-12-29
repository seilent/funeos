#pragma once
#include <cstddef>
#include <cstdint>
#include <string>

#include "../../player/lib/updrec.h"
#include "release.h"

namespace fd::inst {

std::string install_sector(const A105Release& r, const std::string& model, int target, uint64_t floor);

}
