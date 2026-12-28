#pragma once
#include <atomic>
#include <cstdint>
#include <string>

#include "a105upt.h"
#include "update.h"
#include "upttext.h"

namespace fd {

constexpr const char* kInitApply = "apply";
constexpr const char* kInitResult = "result";
constexpr const char* kInitResultSeen = "result.seen";
constexpr const char* kInitTries = "tries";

UptCheck init_check_upt(const std::string& path, const std::atomic<bool>* cancel, UptStamp* stamp, UptInfo* info,
                        uint32_t floor);
std::string init_arm(const std::string& dir, const std::string& path, const UptInfo& info,
                     const UptKeepIo& io = {});
bool init_result(const std::string& dir, std::string& line, UptInfo& info);

}
