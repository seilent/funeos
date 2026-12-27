#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "../lib/lrcstore.h"

namespace fd {

constexpr uint64_t kSvcLyricsCap = 2u << 20;
constexpr uint64_t kSvcArtCap = 64u << 20;
constexpr uint32_t kSvcArtMaxBytes = 1u << 20;
constexpr int kSvcArtMaxSide = 2048;

struct SvcArtListed {
    std::string name;
    uint64_t size = 0;
    int64_t mtime = 0;
};

std::string svc_sink_dir(const std::string& card_dir, const std::string& id);
std::string svc_lyrics_path(const std::string& card_dir, const std::string& id, uint64_t key);
LrcCode svc_lyrics_put(const std::string& card_dir, const std::string& id, uint64_t key, const std::string& text,
                       int64_t now_s);

std::string svc_art_name(const std::string& ref, int px);
constexpr int svc_art_side(int px)
{
    int side = 80;
    while (side < px)
        side *= 2;
    return side;
}
std::string svc_art_path(const std::string& card_dir, const std::string& id, const std::string& name);
bool svc_art_put(const std::string& path, const std::vector<uint8_t>& b, int64_t now_s, int64_t& mtime);
std::vector<SvcArtListed> svc_art_list(const std::string& card_dir, const std::string& id);

}
