#pragma once
#include <cstdint>
#include <string>
#include <vector>
#include "source.h"

namespace fa {

struct CafInfo {
    uint32_t format = 0;
    uint32_t flags = 0;
    uint32_t bytes_per_packet = 0;
    uint32_t frames_per_packet = 0;
    uint32_t channels = 0;
    uint32_t bits = 0;
    uint32_t rate = 0;
    std::vector<uint8_t> cookie;
    uint64_t data_offset = 0;
    uint64_t data_size = 0;
    bool pakt = false;
    uint64_t valid_frames = 0;
    uint32_t priming = 0;
    uint32_t remainder = 0;
    std::vector<uint32_t> sizes;
    std::vector<uint64_t> index;
};

constexpr uint32_t kCafIndexStep = 64;
constexpr uint32_t kCafMaxPackets = 1u << 20;
constexpr uint32_t kCafMaxPacket = 8u << 20;

bool caf_parse(Source* src, CafInfo& info, std::string& err);
uint64_t caf_packet_offset(const CafInfo& info, uint32_t packet);

}
