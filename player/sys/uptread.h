#pragma once
#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

namespace fd {

enum class UptCheck { Ok, Missing, Bad, Cancelled, Other };

struct UptChunk {
    uint32_t lba = 0, size = 0;
    uint64_t at = 0;
    std::string md5;
};

struct UptImage {
    bool kernel = false;
    uint32_t size = 0;
    std::string md5;
    std::vector<UptChunk> chunks;
};

UptCheck v1_images(int fd, std::vector<UptImage>& out);
UptCheck check_v1(int fd, const std::atomic<bool>* cancel);

}
