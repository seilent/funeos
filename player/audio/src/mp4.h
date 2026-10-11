#pragma once
#include <cstdint>
#include <string>
#include <vector>
#include "source.h"

namespace fa {

struct Mp4Info {
    uint32_t codec = 0;
    uint32_t movie_timescale = 0;
    uint32_t timescale = 0;
    std::vector<uint8_t> config;
    std::vector<uint64_t> offsets;
    std::vector<uint32_t> sizes;
    std::vector<std::pair<uint32_t, uint32_t>> stts;
    uint64_t total = 0;
    bool has_elst = false;
    int64_t elst_media_time = -1;
    uint64_t elst_duration = 0;
    bool has_smpb = false;
    uint32_t smpb_priming = 0;
    uint32_t smpb_padding = 0;
    uint64_t smpb_length = 0;
};

constexpr uint32_t fourcc(const char* s)
{
    return uint32_t(uint8_t(s[0])) << 24 | uint32_t(uint8_t(s[1])) << 16 | uint32_t(uint8_t(s[2])) << 8 |
           uint8_t(s[3]);
}

bool mp4_parse(Source* src, Mp4Info& info, std::string& err);
void mp4_trim(const Mp4Info& info, uint64_t& skip, uint64_t& length);

}
