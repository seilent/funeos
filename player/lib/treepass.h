#pragma once
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "util.h"

namespace fd {

constexpr int kTreeDepth = 64;

struct TreeDir {
    uint64_t key = 0, digest = 0, names = 0;
    uint32_t parent = ~0u;
    int fault = 0;
    std::string name;
};

enum TreeDrop { kDropSet, kDropLength, kDropHash, kDropSurrogate, kDropDots, kDropSlash, kDropTwin, kDropKinds };

inline constexpr const char* kTreeDropWhy[kDropKinds] = {"set", "length", "hash", "surrogate", "dots", "slash", "twin"};

struct TreePass {
    std::string why, env;
    std::vector<TreeDir> dirs;
    uint64_t read_bytes = 0, entries = 0, files = 0, after_zero = 0, clusters = 0, faults = 0;
    int64_t ms = 0, sync_ms = 0;
    bool failed = false;
    uint64_t dropped[kDropKinds] = {};
    bool bound = false;
};

using TreePassFn = std::function<bool(const std::string& root, const std::atomic<bool>* cancel, TreePass& out)>;

inline uint64_t tree_names_hash(std::vector<std::string> names)
{
    std::sort(names.begin(), names.end());
    std::string all;
    for (const std::string& n : names) {
        uint32_t len = (uint32_t)n.size();
        all.append((const char*)&len, sizeof len);
        all += n;
    }
    return hash64(all);
}

inline uint64_t tree_path_key(const std::string& rel) { return hash64(rel, 0x7472656570617468ull); }

}
