#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace fd {

constexpr size_t kListMax = 64 * 1024;

struct FeedRow {
    std::string board, version, published, sha, sig_sha, sig, pin, pin_version;
    uint64_t size = 0, sig_size = 0;
    uint32_t seq = 0;
    bool image = true;
    std::vector<std::string> notes;
};

struct FeedList {
    std::string built, min_installer;
    bool min_listed = false;
    std::vector<FeedRow> release, all;
};

using FeedShown = std::string (*)(const std::string&);

bool hex_form(const std::string& s, size_t n);
bool build_name(const std::string& v);
int64_t stamp_s(const std::string& v);
std::string feed_shown(const std::string& text);
std::string feed_parse(const std::string& raw, bool dev, FeedList& out, FeedShown shown = feed_shown);
const FeedRow* feed_pick(const FeedList& list, const std::string& board, uint32_t above, uint32_t left);

}
