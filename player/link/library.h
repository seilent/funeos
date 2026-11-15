#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "../lib/folders.h"
#include "../lib/library.h"
#include "../lib/playlists.h"
#include "../lib/playlog.h"
#include "../lib/remote.h"
#include "../lib/search.h"

namespace fd {

constexpr size_t kLinkQueueArtists = 8;
constexpr size_t kLinkNameMax = 255;

struct LinkLib {
    std::shared_ptr<const Snapshot> snap;
    std::shared_ptr<const Folders> folders;
    std::shared_ptr<const PlaylistSet> lists;
    std::vector<uint32_t> favorites;
    std::function<std::shared_ptr<const SearchHits>(const std::string&)> search;
    std::shared_ptr<const GenreList> genres;
    std::function<void(const std::vector<uint32_t>&)> album_span;
    std::function<bool(uint32_t)> album_deletable;
};

struct LinkRow {
    std::string name, key, mbid, artist, track_artist, album, album_key, album_artist;
    uint32_t count = 0;
    uint64_t first = 0;
    bool has_first = false, has_album = false;
};

struct LinkSection {
    int letter = 0;
    uint32_t rows = 0;
};

class LinkView {
public:
    uint8_t open(const LinkLib& lib, uint8_t view, const std::string& parent);
    uint32_t total() const { return total_; }
    void row(uint32_t i, LinkRow& out) const;
    uint32_t album_at(uint32_t i) const;
    uint32_t book() const;
    std::vector<uint32_t> tracks() const;
    bool sections(std::vector<LinkSection>& out) const;

private:
    void group_row(const std::string& name, const std::string& key, const std::vector<uint32_t>& tracks,
                   LinkRow& out) const;

    const LinkLib* lib_ = nullptr;
    const Snapshot* s_ = nullptr;
    uint8_t view_ = 0;
    uint32_t total_ = 0, item_ = kNone;
    const Playlist* list_ = nullptr;
    std::vector<uint32_t> albums_, tracks_;
    std::shared_ptr<const SearchHits> hits_;
    std::shared_ptr<const GenreList> genres_;
    std::vector<uint64_t> genre_first_;
};

std::string link_id(uint64_t id);
bool link_parse_id(const std::string& key, uint64_t& id);
std::vector<uint32_t> link_tracks(const Snapshot& s, const std::vector<uint64_t>& ids);
uint32_t link_album_of(const Snapshot& s, uint64_t first);
uint32_t link_artist_of(const Snapshot& s, const std::string& name);
void link_track_row(const Snapshot& s, uint32_t t, LinkRow& out);
void link_album_row(const Snapshot& s, uint32_t a, LinkRow& out);
void link_artist_row(const Snapshot& s, uint32_t a, LinkRow& out);
std::vector<std::string> link_mbids(const std::string& joined, size_t artists);
void link_artists(const Snapshot& s, uint32_t track, std::vector<std::string>& names, std::vector<std::string>& mbids);
void link_item_artists(const Snapshot& s, uint32_t track, std::vector<std::string>& artists,
                       std::vector<std::string>& mbids);
bool link_play_entry(const Snapshot& s, uint32_t track, PlayEntry& e);
bool link_play_text(const TrackView& v, PlayEntry& e);

}
