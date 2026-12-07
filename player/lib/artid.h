#pragma once
#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

#include "index.h"
#include "tags.h"

namespace fd {

constexpr size_t kArtIdCap = 16u << 20;

struct ArtSource {
    uint64_t id = 0;
    std::string path;
    uint32_t off = 0, len = 0;
    ArtKind kind = ArtKind::None;
    int64_t mtime = 0, size = 0;
    uint32_t want = ~0u;
    bool thumbs = true;
    std::string key;
};

std::string art_rel(const std::string& rel);
std::string art_key(const std::string& rel, uint32_t off, uint32_t len, int64_t mtime, int64_t size);
bool album_source(const Snapshot& s, uint32_t album, const std::string& root, ArtSource& out);
std::vector<ArtSource> art_sources(const Snapshot& s, uint32_t track, const std::string& root);
Cid art_cid(const ArtSource& a, std::vector<uint8_t>& buf, const std::atomic<bool>* stop, uint64_t& id,
            uint64_t& bytes, int& err);

}
