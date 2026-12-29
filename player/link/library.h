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
constexpr size_t kLinkKeyMax = 4096;

struct LinkLib {
    std::shared_ptr<const Snapshot> snap;
    std::shared_ptr<const Folders> folders;
    std::shared_ptr<const PlaylistSet> lists;
    std::vector<uint32_t> favorites, dislikes;
    std::function<std::shared_ptr<const SearchHits>(const std::string&)> search;
    std::shared_ptr<const GenreList> genres;
    std::shared_ptr<const AlbumArtistList> artists;
    std::function<void(const std::vector<uint32_t>&)> album_span;
    std::function<bool(uint32_t)> album_deletable;
    std::shared_ptr<const KeyTable> keys;
    std::function<bool(uint32_t)> favorite;
    std::function<uint8_t(uint32_t, const std::string&, bool, std::vector<uint32_t>&)> through;
    std::function<bool(uint32_t, uint32_t&, uint32_t&)> book_spot;
};

struct LinkRow {
    std::string name, key, mbid, artist, track_artist, album, album_key, album_artist;
    uint32_t count = 0, dur_ms = 0, track = kNone, spot_ms = 0;
    uint64_t first = 0, art = 0;
    uint16_t year = 0;
    bool has_first = false, has_album = false, has_spot = false, has_art = false;
};

struct LinkSection {
    int letter = 0;
    uint32_t rows = 0;
};

class LinkView {
public:
    uint8_t open(const LinkLib& lib, uint8_t view, const std::string& parent, bool keyed = false,
                 const std::vector<uint32_t>* order = nullptr);
    uint32_t total() const { return total_; }
    void row(uint32_t i, LinkRow& out) const;
    uint32_t album_at(uint32_t i) const;
    uint32_t book() const;
    std::vector<uint32_t> tracks() const;
    bool sections(std::vector<LinkSection>& out) const;

private:
    void group_row(const std::string& name, const std::string& key, const std::vector<uint32_t>& tracks,
                   LinkRow& out) const;

    const KeyTable* keys() const { return keyed_ ? lib_->keys.get() : nullptr; }

    const LinkLib* lib_ = nullptr;
    const Snapshot* s_ = nullptr;
    bool keyed_ = false;
    uint8_t view_ = 0;
    uint32_t total_ = 0, item_ = kNone, spot_ = kNone, spot_ms_ = 0;
    const Playlist* list_ = nullptr;
    std::vector<uint32_t> albums_, tracks_;
    std::shared_ptr<const SearchHits> hits_;
    std::shared_ptr<const GenreList> genres_;
    std::vector<uint64_t> genre_first_;
};

class LinkIndex {
public:
    enum Step : uint8_t { Running, Found, Missing, Stale };

    uint8_t start(LinkLib lib, uint8_t view, const std::string& parent, const std::string& key);
    bool cold() const;
    void warm(std::shared_ptr<const GenreList> g) { genres_ = std::move(g); }
    Step step(uint32_t& budget);
    uint32_t offset() const { return offset_; }
    uint32_t total() const { return total_; }
    const LinkLib& lib() const { return lib_; }

private:
    enum Phase : uint8_t { Parent, Target, Walk, Count };
    Step album_target(uint32_t& budget);
    Step track_target();
    Step walk(uint32_t& budget);

    LinkLib lib_;
    std::shared_ptr<const SearchHits> hits_;
    std::shared_ptr<const GenreList> genres_;
    std::string parent_, key_;
    uint8_t view_ = 0;
    Phase phase_ = Parent;
    uint32_t i_ = 0, item_ = kNone, target_ = kNone, offset_ = kNone, total_ = 0, pos_ = 0, last_ = kNone;
    uint32_t cut_ = kNone, cuts_ = 0;
    std::vector<uint32_t> songs_;
};

std::string link_id(uint64_t id);
bool link_parse_id(const std::string& key, uint64_t& id);
std::vector<uint32_t> link_tracks(const Snapshot& s, const std::vector<uint64_t>& ids);
uint32_t link_album_of(const Snapshot& s, uint64_t first);
std::string link_album_key(const Snapshot& s, const KeyTable& keys, uint32_t a);
uint32_t link_album_from(const Snapshot& s, const KeyTable* keys, const std::string& key, bool keyed);
uint32_t link_artist_of(const Snapshot& s, const std::string& name);
uint32_t link_artist_in(const Snapshot& s, const AlbumArtistList* l, const std::string& name);
void link_track_row(const Snapshot& s, uint32_t t, LinkRow& out, const KeyTable* keys = nullptr);
void link_album_row(const Snapshot& s, uint32_t a, LinkRow& out, const KeyTable* keys = nullptr);
void link_artist_row(const Snapshot& s, const AlbumArtistList* l, uint32_t a, LinkRow& out);
void link_artists(const Snapshot& s, uint32_t track, std::vector<std::string>& names, std::vector<std::string>& mbids);
void link_item_names(const std::vector<std::string>& names, const std::vector<std::string>& ids,
                     std::vector<std::string>& artists, std::vector<std::string>& mbids);
void link_item_artists(const Snapshot& s, uint32_t track, std::vector<std::string>& artists,
                       std::vector<std::string>& mbids);
bool link_play_entry(const Snapshot& s, uint32_t track, PlayEntry& e);
bool link_play_text(const TrackView& v, PlayEntry& e);
PlaySong link_play_song(const Snapshot& s, uint32_t track);
bool link_play_song(const TrackView& v, PlaySong& out);

}
