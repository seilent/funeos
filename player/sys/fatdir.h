#pragma once
#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "../lib/treefs.h"
#include "../lib/treepass.h"

namespace fd {

constexpr uint64_t kTreeReadCap = 256ull << 20;
constexpr size_t kTreeDirBytes = 65536 * 32;
constexpr uint64_t kMusicPassBytes = 16ull << 20;
constexpr int64_t kMusicPassMs = 6000;

struct FatTreeOpts {
    uint64_t read_cap = kTreeReadCap;
    bool drop_new = true;
    bool utf8 = false;
    bool any_hash = false;
    std::string fs;
    std::string* why_at = nullptr;
    std::vector<std::string> subs;
    std::function<bool(const std::string& name, bool dir, int depth, bool& enter, bool& untimed)> rule;
    std::function<void()> on_dir;
    std::function<void(const std::string& path, bool dir, uint64_t size, uint32_t stamp)> on_entry;
    std::function<void(uint64_t bytes, int64_t ms, uint64_t used)> on_bitmap;
    std::function<int(int fd, uint64_t off, size_t len, std::vector<unsigned char>& pages)> resident;
    std::function<void(const std::string& rel, int fault, std::vector<TreeEnt>& ents)> on_list;
};

struct ExfatGeom {
    uint32_t shift = 0, fat_off = 0, fat_len = 0, heap_off = 0, clusters = 0, root_cluster = 0;
    uint64_t volume = 0;
    uint64_t csize() const { return 512ull << shift; }
    uint64_t cluster_off(uint32_t c) const { return ((uint64_t)heap_off << 9) + ((uint64_t)(c - 2) << (9 + shift)); }
    bool in_heap(uint64_t c) const { return c >= 2 && c <= (uint64_t)clusters + 1; }
};

bool exfat_geom(const uint8_t* sector, uint64_t size, ExfatGeom* g, std::string* why);
int exfat_roots_set(int fd, uint64_t size, std::string* why);
bool fat_tree_fd(int fd, uint64_t size, const std::atomic<bool>* cancel, TreePass& out, const FatTreeOpts& o = {});
bool fat_tree_music(int fd, uint64_t* left_bytes, int64_t* left_ms);
bool fat_tree_image(const std::string& path, const std::atomic<bool>* cancel, TreePass& out, const FatTreeOpts& o = {});
bool fat_tree_mounted(const std::string& root, const std::string& src, const std::string& opts,
                      const std::atomic<bool>* cancel, TreePass& out, const FatTreeOpts& o = {});
bool fat_flush_mounted(const std::string& root, const std::string& src, int64_t* dev_ms, int64_t* sync_ms,
                       std::string* why);

}
