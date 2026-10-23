#pragma once
#include <atomic>
#include <cstdint>
#include <functional>
#include <string>

#include "../lib/treepass.h"

namespace fd {

constexpr uint64_t kTreeReadCap = 256ull << 20;
constexpr int kTreeDepth = 64;
constexpr size_t kTreeDirBytes = 65536 * 32;

struct FatTreeOpts {
    uint64_t read_cap = kTreeReadCap;
    bool drop_new = true;
    std::function<void()> on_dir;
    std::function<void(const std::string& path, bool dir, const uint8_t* entry)> on_entry;
};

bool fat_tree_fd(int fd, uint64_t size, const std::atomic<bool>* cancel, TreePass& out, const FatTreeOpts& o = {});
bool fat_tree_image(const std::string& path, const std::atomic<bool>* cancel, TreePass& out, const FatTreeOpts& o = {});
bool fat_tree_mounted(const std::string& root, const std::string& src, const std::string& opts,
                      const std::atomic<bool>* cancel, TreePass& out, const FatTreeOpts& o = {});

}
