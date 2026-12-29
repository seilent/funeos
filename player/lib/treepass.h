#pragma once
#include <algorithm>
#include <cerrno>
#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

#include "treefs.h"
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

inline uint64_t tree_path_key(const std::string& rel) { return hash64(rel, 0x7472656570617468ull); }

constexpr uint64_t kTreeCaptureCap = 2ull << 20;

struct TreeCapEnt {
    uint32_t name = 0;
    uint16_t len = 0;
    uint8_t kind = 0, res = 0;
    int64_t mtime = 0, size = 0;
};

struct TreeCapture {
    std::string names;
    std::vector<TreeCapEnt> ents;
    std::unordered_map<uint64_t, std::pair<uint32_t, uint32_t>> dirs;
    std::unordered_map<uint64_t, int> faults;
    std::function<bool(const std::string& name, uint8_t kind)> keep;
    uint64_t cap = kTreeCaptureCap, held = 0, stop_bytes = 0;
    bool capped = false;

    uint64_t bytes() const
    {
        uint64_t n = names.capacity() > std::string().capacity() ? names.capacity() : 0;
        return n + ents.capacity() * sizeof(TreeCapEnt) + (dirs.size() + faults.size()) * 32;
    }

    void clear()
    {
        std::string().swap(names);
        std::vector<TreeCapEnt>().swap(ents);
        std::unordered_map<uint64_t, std::pair<uint32_t, uint32_t>>().swap(dirs);
        std::unordered_map<uint64_t, int>().swap(faults);
    }

    void add(const std::string& rel, int fault, const std::vector<TreeEnt>& v)
    {
        if (capped)
            return;
        uint64_t key = tree_path_key(rel);
        if (fault) {
            faults[key] = fault;
        } else {
            uint32_t first = (uint32_t)ents.size();
            for (const TreeEnt& e : v) {
                if (keep && !keep(e.name, e.kind))
                    continue;
                ents.push_back({(uint32_t)names.size(), (uint16_t)e.name.size(), e.kind,
                                (uint8_t)(e.res.cls == TreeErr::Ok ? 0 : 1), e.mtime, e.size});
                names += e.name;
                held++;
            }
            dirs[key] = {first, (uint32_t)ents.size() - first};
        }
        if (bytes() > cap) {
            capped = true;
            stop_bytes = bytes();
            clear();
        }
    }

    int list(const std::string& rel, std::vector<TreeEnt>& out) const
    {
        out.clear();
        uint64_t key = tree_path_key(rel);
        auto f = faults.find(key);
        if (f != faults.end())
            return f->second;
        auto d = dirs.find(key);
        if (d == dirs.end())
            return -1;
        for (uint32_t i = d->second.first; i < d->second.first + d->second.second; i++) {
            const TreeCapEnt& c = ents[i];
            TreeEnt e;
            e.name.assign(names, c.name, c.len);
            e.kind = c.kind;
            e.mtime = c.mtime;
            e.size = c.size;
            if (c.res)
                e.res = {TreeErr::Fail, EIO};
            out.push_back(std::move(e));
        }
        return 0;
    }
};

struct TreePass {
    TreeCapture* capture = nullptr;
    bool covered = false, list_only = false;
    std::string why, env, src, moved, unread;
    std::vector<TreeDir> dirs;
    uint64_t read_bytes = 0, entries = 0, files = 0, after_zero = 0, clusters = 0, faults = 0;
    int64_t ms = 0, sync_ms = 0;
    bool failed = false;
    uint64_t dropped[kDropKinds] = {};
    bool bound = false;
};

using TreeListFn = std::function<void(const std::string& rel, int fault, std::vector<TreeEnt>& ents)>;
using TreeLookFn = std::function<int(const std::string& root, const std::atomic<bool>* cancel,
                                     const std::vector<std::string>& dirs, const TreeListFn& on_list)>;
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

}
