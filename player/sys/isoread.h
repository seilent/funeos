#pragma once
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "../lib/md5.h"

namespace fd::iso {

constexpr uint32_t kSector = 2048;

struct Extent {
    uint32_t lba = 0, size = 0;
    bool dir = false;
};

using Dir = std::map<std::string, Extent>;

uint32_t le32(const uint8_t* p);
bool read_at(int fd, uint64_t off, void* dst, size_t n);
bool extent_md5(int fd, const Extent& e, std::string& out, const std::atomic<bool>* cancel, Md5* whole = nullptr);
bool read_dir(int fd, const Extent& at, bool joliet, Dir& out);
bool read_text(int fd, const Dir& files, const std::string& name, std::string& out, uint32_t cap = 4096);
bool joliet_root(int fd, Extent& root);
bool plain_root(int fd, Extent& root);
std::vector<std::string> lines(const std::string& t);

}
