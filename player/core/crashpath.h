#pragma once
#include <cstddef>

namespace fd::crash {

constexpr size_t kPathCap = 256;

inline thread_local char tl_path[kPathCap] = {};

struct PathScope {
    explicit PathScope(const char* p)
    {
        size_t n = 0;
        for (; p && p[n] && n + 1 < kPathCap; n++)
            tl_path[n] = p[n];
        tl_path[n] = 0;
    }
    ~PathScope() { tl_path[0] = 0; }
    PathScope(const PathScope&) = delete;
    PathScope& operator=(const PathScope&) = delete;
};

}
