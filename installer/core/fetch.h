#pragma once
#include <functional>
#include <string>
#include <vector>

#include "log.h"
#include "release.h"

namespace fd::inst {

constexpr const char* kFeedUrl = "https://funeos.com/player/index.json";

struct ReleaseIn {
    std::string dir, feed = kFeedUrl, version = "dev", rerun, retry;
    std::function<bool()> cancelled;
    std::function<void(const std::string&)> say;
};

constexpr const char* kNotListed = "the release list does not name it";

struct FeedImage {
    std::string board, version, sha, sig_sha, base;
    uint64_t size = 0, sig_size = 0;
    uint32_t seq = 0;
    bool image = true;
    std::string pin, pin_version;
    std::vector<std::string> notes;
};

struct FeedNewest {
    FeedImage any, image;
};

constexpr size_t kFeedCount = kSonyCount + 1;

struct SonyFeed {
    FeedImage latest[kFeedCount];
    std::vector<FeedImage> all;
};

std::string a105_fetch(const std::string& data, const ReleaseIn& in, bool pair, A105Set& out, SonyFeed& sony,
                       Log& log);
std::string feed_newest(const std::string& data, const ReleaseIn& in, const std::string& board, FeedNewest& out,
                        Log& log);
std::string a105_folder(const std::string& data, const ReleaseIn& in, A105Set& out, Log& log);
std::string sony_fetch(const std::string& data, const ReleaseIn& in, const SonyFeed& feed, const UptBoard& b,
                       const std::string& sha, A30Release& out, Log& log);
std::string m500_fetch(const std::string& data, const ReleaseIn& in, const SonyFeed& feed, M500Release& out, Log& log);
bool sony_kept(const std::string& data, const std::string& sha, const UptBoard& b);
std::string sony_check(const std::string& data, const std::string& sha, const UptBoard& b, A30Release& out);

}
