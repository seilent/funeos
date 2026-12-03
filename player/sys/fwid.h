#pragma once
#include <cstdint>
#include <string>
#include <string_view>

#include "fwlist.h"

namespace fd {

constexpr const char* kNoCardfwKey = "fb3096b0c8747260";

constexpr uint32_t fw_tag_seq(uint32_t major, uint32_t minor, uint32_t patch)
{
    return major * 1000000 + minor * 1000 + patch;
}

constexpr uint32_t no_cardfw_seq(std::string_view board)
{
    return board == "v1" || board == "r1" ? fw_tag_seq(0, 4, 1) : 0;
}

struct FwId {
    std::string board, version, build;
    uint32_t seq = 0;
    bool cardfw = false, rescue = false;
};

std::string fw_hex(const uint8_t* p, size_t n);
bool fw_id_read(const std::string& text, FwId& out);
bool fw_old(const std::string& key, uint32_t seq, const char* board, const char* old_key = kNoCardfwKey);
bool fw_changes_again(int fd, FwImage& m);
FwImage fw_identify(const std::string& path, const char* board, uint32_t floor, const char* old_key = kNoCardfwKey);

}
