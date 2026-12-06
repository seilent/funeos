#pragma once
#include <csignal>
#include <cstddef>
#include <string>

#include "abdata.h"

namespace fd {

constexpr size_t kAvbHead = 4096;

struct AvbParts {
    std::string vendor, dtbo, model, slot;
};

AvbParts avb_check(const std::string& vbmeta, const std::string& vbmeta_md5, const std::string& vendor,
                   const std::string& dtbo, const MiscIo& io = {}, volatile sig_atomic_t* stop = nullptr);
AvbParts stock_avb(const StockCopyIo& c, bool dtbo = true);

}
