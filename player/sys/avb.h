#pragma once
#include <csignal>
#include <cstddef>
#include <functional>
#include <string>
#include <vector>

#include "abdata.h"

namespace fd {

constexpr size_t kAvbHead = 4096;

struct AvbParts {
    std::string vendor, dtbo, model, slot;
};

struct AvbRelock {
    std::vector<std::string> parts, paths;
    std::string vbmeta, vbmeta_md5, model, slot, why;
    bool kernel = false;
    MiscIo io;
};

using AvbSay = std::function<void(const std::string&)>;
using AvbFeed = std::function<bool(const uint8_t*, size_t)>;

AvbParts avb_check(const std::string& vbmeta, const std::string& vbmeta_md5, const std::string& vendor,
                   const std::string& dtbo, const MiscIo& io = {}, volatile sig_atomic_t* stop = nullptr,
                   uint64_t bytes = 0, const AvbFeed& feed = {});
AvbParts stock_avb(const StockCopyIo& c, bool dtbo = true, uint64_t bytes = 0, const AvbFeed& feed = {});
AvbRelock relock_unit(const StockCopyIo& c, const std::vector<std::string>& parts);
int avb_relock(const AvbRelock& r, const AvbSay& say, volatile sig_atomic_t* stop);

}
