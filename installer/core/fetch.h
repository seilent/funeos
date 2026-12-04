#pragma once
#include <functional>
#include <string>

#include "log.h"
#include "release.h"

namespace fd::inst {

constexpr const char* kFeedUrl = "https://funeos.com/player/index.json";

struct ReleaseIn {
    std::string dir, feed = kFeedUrl, version = "dev", rerun, retry;
    std::function<bool()> cancelled;
    std::function<void(const std::string&)> say;
};

std::string a105_fetch(const std::string& data, const ReleaseIn& in, A105Set& out, Log& log);
std::string a105_folder(const std::string& data, const ReleaseIn& in, A105Set& out, Log& log);

}
