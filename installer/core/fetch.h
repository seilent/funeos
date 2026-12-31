#pragma once
#include <functional>
#include <string>
#include <vector>

#include "../../player/lib/feedlist.h"
#include "log.h"
#include "release.h"

namespace fd::inst {

constexpr const char* kFeedUrl = "https://funeos.com/player/index.json";
constexpr const char* kDownloadUrl = "https://funeos.com/download";

struct ReleaseIn {
    std::string dir, feed = kFeedUrl, version = "dev", want, rerun, retry;
    std::function<bool()> cancelled;
    std::function<void(const std::string&)> say;
    uint64_t stall_ms = 30000;
    bool again = false;
};

constexpr uint32_t kOldestSeq = 6002001;

constexpr const char* kNotListed = "the release list does not name it";

struct FeedImage : FeedRow {
    std::string base;
};

struct FeedNewest {
    FeedImage any, image;
};

inline constexpr const UptBoard* kFeedBoards[] = {&kA30Board, &kA40Board, &kA50Board, &kDX160Board, &kM500Board};
inline constexpr size_t kFeedCount = std::size(kFeedBoards);
static_assert(kFeedCount == kSonyCount + 2);

inline size_t feed_index(const std::string& board)
{
    for (size_t i = 0; i < kFeedCount; i++)
        if (board == kFeedBoards[i]->board)
            return i;
    return kFeedCount;
}

struct SonyFeed {
    FeedImage latest[kFeedCount];
    std::vector<FeedImage> all;
    std::string outdated;

    const FeedImage* of(const UptBoard& b) const
    {
        size_t i = feed_index(b.board);
        return i < kFeedCount && !latest[i].sha.empty() ? &latest[i] : nullptr;
    }
};

std::string installer_outdated(const ReleaseIn& in, Log& log);
std::string a105_fetch(const std::string& data, const ReleaseIn& in, bool pair, A105Set& out, SonyFeed& sony,
                       Log& log);
std::string feed_newest(const std::string& data, const ReleaseIn& in, const std::string& board, FeedNewest& out,
                        Log& log);
std::string feed_images(const std::string& data, const ReleaseIn& in, const std::string& board,
                        std::vector<FeedImage>& out, Log& log);
std::string a105_folder(const std::string& data, const ReleaseIn& in, A105Set& out, Log& log);
std::string sony_fetch(const std::string& data, const ReleaseIn& in, const SonyFeed& feed, const UptBoard& b,
                       const std::string& sha, A30Release& out, Log& log);
std::string dx160_fetch(const std::string& data, const ReleaseIn& in, const SonyFeed& feed,
                        const std::string& sha, DX160Release& out, Log& log);
std::string m500_fetch(const std::string& data, const ReleaseIn& in, const SonyFeed& feed, M500Release& out, Log& log);
bool sony_kept(const std::string& data, const std::string& sha, const UptBoard& b);
std::string sony_check(const std::string& data, const std::string& sha, const UptBoard& b, A30Release& out);

}
