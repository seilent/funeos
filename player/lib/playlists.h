#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "index.h"
#include "m3u.h"

namespace fd {

struct Playlist {
    std::string name, source;
    uint32_t skipped = 0;
    std::vector<uint32_t> tracks;
};

struct PlaylistSet {
    uint64_t stamp = 0;
    std::vector<Playlist> lists;
};

constexpr const char* kPlaylistsFile = "playlists.bin";
constexpr const char* kFavoritesFile = "Playlists/favorites.m3u8";

bool is_playlist(const char* name);
std::string m3u_text(const std::vector<uint8_t>& raw, bool m3u8);
std::vector<std::string> m3u_entries(const std::string& text, const std::string& dir, const std::string& root);
PlaylistSet build_playlists(const Snapshot& s, const std::string& data_dir, const std::string& root,
                            const std::vector<std::string>& files);
std::vector<uint8_t> playlists_bytes(const PlaylistSet& set);
bool parse_playlists(const std::vector<uint8_t>& in, PlaylistSet& out);
bool load_playlists(const std::string& data_dir, uint64_t stamp, PlaylistSet& out);

}
