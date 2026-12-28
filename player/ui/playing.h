#pragma once
#include <cstdint>
#include <memory>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "../lib/folders.h"
#include "../lib/index.h"

namespace fd {

class Player;
struct AlbumArtistList;

class Playing {
public:
    explicit Playing(bool artists = true) : artist_rows_(artists) {}
    bool update(const Player* p, const std::shared_ptr<const Snapshot>& s, const std::shared_ptr<const Folders>& f,
                const AlbumArtistList* artists = nullptr);
    uint32_t track() const { return track_; }
    bool album(uint32_t a) const { return track_ != kNone && a == album_; }
    bool artist(uint32_t a) const;
    bool genre(std::string_view name) const;
    bool folder(uint32_t d) const;
    uint32_t reads() const { return reads_; }
    uint32_t updates() const { return updates_; }

private:
    uint32_t key_ = 0, snap_ = 0, from_ = 0;
    uint64_t stamp_ = 0;
    const AlbumArtistList* list_ = nullptr;
    bool artist_rows_, folders_ = false, done_ = false;
    uint32_t track_ = kNone, album_ = kNone, rows_gen_ = 0;
    uint64_t genre_ = 0;
    std::vector<uint32_t> artists_, folders_in_;
    std::unordered_map<uint64_t, uint32_t> rows_;
    uint32_t reads_ = 0, updates_ = 0;
};

}
