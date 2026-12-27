#pragma once
#include <atomic>
#include <cstdint>
#include <functional>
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
    bool thumbs = true, kept = false;
    std::string key;
    uint64_t cid = 0, photo = 0;
};

struct AlbumKeys {
    std::string art, first;
    bool art_none = false, first_none = false;
};

struct IdsPass {
    std::vector<AlbumCids> cids;
    uint32_t albums = 0, ids = 0, read = 0, carried = 0, failed = 0, pending = 0, io = 0;
    uint64_t bytes = 0;
    long long ms = 0;
    bool stopped = false;
};

std::string art_rel(const std::string& rel);
std::string art_key(const std::string& rel, uint32_t off, uint32_t len, int64_t mtime, int64_t size);
bool album_source(const Snapshot& s, uint32_t album, const std::string& root, ArtSource& out,
                  const std::string& area = {});
std::vector<ArtSource> art_sources(const Snapshot& s, uint32_t track, const std::string& root,
                                   const std::string& area = {});
AlbumKeys album_keys(const Snapshot& s, uint32_t album);
Cid art_cid(const ArtSource& a, std::vector<uint8_t>& buf, const std::atomic<bool>* stop, uint64_t& id,
            uint64_t& bytes, int& err);
bool album_art_id(const LibAlbum& a, uint64_t& id);
bool ids_due(const LibAlbum& a);
bool ids_due(const Snapshot& s);
IdsPass ids_pass(const Snapshot& s, const std::string& root, const std::atomic<bool>& cancel,
                 const std::function<bool()>& wish);

}
