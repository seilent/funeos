#pragma once
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "../core/ifaces.h"
#include "util.h"

namespace fd {

constexpr uint32_t kNone = 0xFFFFFFFFu;
constexpr bool kBooksDefault = true;
constexpr size_t kLibCap = 64u << 20;

constexpr const char* kUnknownAlbum = "unknown album";
constexpr const char* kUnknownArtist = "unknown artist";
constexpr const char* kVariousArtists = "various artists";

constexpr uint8_t kAlbumFixed = 1;
constexpr uint8_t kCompilation = 2;
constexpr uint8_t kStik2 = 4;
constexpr uint8_t kChaptered = 8;
constexpr uint8_t kChapterSplit = 16;
constexpr uint8_t kNoAlbumTag = 32;

constexpr const char* kAreaPrefix = ":internal/";
constexpr size_t kAreaPrefixLen = 10;
constexpr char kRecoveredDir[] = "recovered";
constexpr const char* kFetchArea = ":internal";
constexpr const char* kAreaDir = "internal/media";
constexpr const char* kJoinDir = "internal/join";
constexpr const char* kUnitMarksDir = "internal/marks";
constexpr const char* kQueueSrcFile = "queue.src";

bool area_rel(std::string_view rel);
bool in_dir(const std::string& dir, std::string_view path);
std::string media_path(const std::string& root, const std::string& area, std::string_view rel);
bool media_rel(const std::string& root, const std::string& area, std::string_view path, std::string& rel);

enum class Cid : uint8_t { Pending, Computed, Failed, None };

struct LibTrack {
    uint64_t id;
    uint32_t title, artist, genre, mbid;
    uint32_t album;
    uint32_t path;
    uint32_t dur_ms, rate;
    uint32_t art_off, art_len;
    uint32_t begin_ms, end_ms;
    uint16_t track_no, disc_no, year;
    int16_t track_gain, album_gain;
    uint16_t track_peak, album_peak;
    uint8_t depth, section, art_kind, codec, sub, flags;
    uint32_t artist_first;
    uint8_t channels;
    uint8_t kind, sub_hi, reread;
    uint8_t pad[4];
};

inline uint16_t track_sub(const LibTrack& t) { return (uint16_t)(t.sub | t.sub_hi << 8); }

inline void set_track_sub(LibTrack& t, uint16_t n)
{
    t.sub = (uint8_t)n;
    t.sub_hi = (uint8_t)(n >> 8);
}

bool books_on();
void set_books_on(bool on);

struct LibAlbum {
    uint32_t title, artist;
    uint32_t first, count;
    uint32_t art_track, art_name;
    uint32_t art_off, art_len;
    int64_t art_mtime, art_size;
    uint16_t year;
    uint8_t art_kind, section;
    uint32_t scope;
    uint64_t art_cid, first_cid;
    uint8_t cid_state;
    uint8_t pad[7];
};

inline Cid cid_art(const LibAlbum& a) { return (Cid)(a.cid_state & 3); }
inline Cid cid_first(const LibAlbum& a) { return (Cid)(a.cid_state >> 2 & 3); }
inline uint8_t cid_states(Cid art, Cid first) { return (uint8_t)((uint8_t)art | (uint8_t)first << 2); }

struct AlbumCids {
    uint32_t album;
    uint8_t state;
    uint64_t art, first;
};

struct LibArtist {
    uint32_t name, first, count, albums;
    uint8_t section;
    uint8_t pad[3];
};

struct LibHeader {
    char magic[8];
    uint32_t version, header_bytes;
    uint64_t paths_stamp;
    uint32_t crc, body_bytes;
    uint32_t n_tracks, n_albums, n_artists, n_links, n_pool;
    uint32_t off_pool, off_tracks, off_albums, off_artists;
    uint32_t off_album_tracks, off_artist_tracks;
    uint32_t off_song_order, off_album_order, off_artist_order;
    uint32_t off_track_artists;
    uint32_t n_artist_links;
};

struct LibParts {
    std::vector<char> pool;
    std::vector<LibTrack> tracks;
    std::vector<LibAlbum> albums;
    std::vector<LibArtist> artists;
    std::vector<uint32_t> album_tracks, artist_tracks, songs, album_order, artist_order, track_artists;
};

struct PathRec {
    uint64_t id;
    int64_t mtime, size;
    std::string path;
    int64_t cue_mtime = 0, cue_size = 0;
};

class Snapshot {
public:
    ~Snapshot();
    Snapshot(const Snapshot&) = delete;
    Snapshot& operator=(const Snapshot&) = delete;

    static std::shared_ptr<const Snapshot> from(std::vector<uint8_t> bytes, int paths_fd, std::string* err);
    static std::shared_ptr<const Snapshot> build(LibParts parts, uint64_t paths_stamp, int paths_fd,
                                                 const Snapshot* carry = nullptr, const std::string& prefix = {});
    static std::shared_ptr<const Snapshot> with_album_cids(const Snapshot& s, std::vector<AlbumCids> cids);
    static std::shared_ptr<const Snapshot> load(const std::string& dir, std::string* err,
                                                const std::string& prefix = {});
    static std::shared_ptr<const Snapshot> mapped(const Snapshot& built, const std::string& dir, std::string* err);
    bool write_ids(const std::string& dir, mode_t mode) const;
    static bool probe(const std::string& dir, std::string* err);
    static std::shared_ptr<const Snapshot> empty();
    static uint32_t paths_reads();

    const LibHeader& head() const { return head_; }
    uint32_t tracks() const { return head().n_tracks; }
    uint32_t albums() const { return head().n_albums; }
    uint32_t artists() const { return head().n_artists; }
    const LibTrack& track(uint32_t i) const { return tracks_[i]; }
    const LibAlbum& album(uint32_t i) const { return albums_[i]; }
    const LibArtist& artist(uint32_t i) const { return artists_[i]; }
    std::string_view pool() const { return {pool_, head().n_pool}; }
    const char* str(uint32_t off) const { return off < head().n_pool ? pool_ + off : ""; }
    uint32_t song_order(uint32_t i) const { return songs_[i]; }
    uint32_t album_order(uint32_t i) const { return album_ord_[i]; }
    uint32_t artist_order(uint32_t i) const { return artist_ord_[i]; }
    uint32_t album_track(uint32_t i) const { return album_tracks_[i]; }
    uint32_t artist_track(uint32_t i) const { return artist_tracks_[i]; }
    uint32_t track_artist(uint32_t i) const { return track_artists_[i]; }
    uint32_t track_artists_end(uint32_t track) const
    {
        return track + 1 < tracks() ? tracks_[track + 1].artist_first : head().n_links;
    }
    uint32_t music_tracks() const { return music_[0]; }
    uint32_t music_albums() const { return music_[1]; }
    uint32_t music_artists() const { return music_[2]; }
    uint32_t artist_music(uint32_t artist) const;
    bool book_album(uint32_t album) const;
    std::vector<Segment> segments() const;
    std::vector<uint8_t> serialize() const;

    bool path(uint32_t track, PathRec& out) const;
    bool rel(uint32_t track, PathRec& out) const;
    const std::string& prefix() const { return prefix_; }
    bool paths(const std::vector<uint32_t>& tracks, const std::function<void(const std::vector<uint32_t>& lens)>& room,
               const std::function<char*(uint32_t i, size_t len)>& at, std::vector<uint8_t>& ok,
               const std::atomic<bool>* cancel, const std::string& prefix, const std::string& area) const;
    bool paths(const std::vector<uint32_t>& tracks, std::vector<std::string>& out, std::vector<uint8_t>& ok,
               const std::atomic<bool>* cancel = nullptr, const std::string& prefix = {},
               const std::string& area = {}) const;
    int paths_fd() const { return paths_fd_; }
    uint32_t gen() const { return gen_; }

private:
    Snapshot();
    static std::shared_ptr<Snapshot> make(std::shared_ptr<Snapshot> s, int paths_fd, std::string* err);
    const char* map(const std::string& path);
    void point();
    void music();
    void states(LibAlbum* rows, const Snapshot* carry);
    void read_ids(const std::string& dir);

    uint32_t gen_;
    uint32_t music_[3] = {};
    LibHeader head_{};
    std::vector<uint8_t> bytes_;
    std::shared_ptr<void> map_;
    const uint8_t* base_ = nullptr;
    size_t size_ = 0;
    std::unique_ptr<LibParts> parts_;
    std::vector<LibTrack> wide_;
    std::vector<LibAlbum> wide_albums_;
    std::vector<uint8_t> packed_albums_;
    int paths_fd_ = -1;
    std::string prefix_;
    const char* pool_ = nullptr;
    const LibTrack* tracks_ = nullptr;
    const LibAlbum* albums_ = nullptr;
    const LibArtist* artists_ = nullptr;
    const uint32_t* album_tracks_ = nullptr;
    const uint32_t* artist_tracks_ = nullptr;
    const uint32_t* songs_ = nullptr;
    const uint32_t* album_ord_ = nullptr;
    const uint32_t* artist_ord_ = nullptr;
    const uint32_t* track_artists_ = nullptr;
};

class PathsWriter {
public:
    ~PathsWriter();
    bool open(const std::string& path, uint64_t stamp, mode_t mode);
    bool add(const PathRec& r, uint32_t& off);
    bool seal();
    void landed() { sealed_ = false; }
    void abort();
    bool full() const { return full_; }

private:
    bool flush();

    std::string path_;
    int fd_ = -1;
    std::vector<uint8_t> buf_;
    uint64_t pos_ = 0;
    uint32_t crc_ = 0, count_ = 0;
    bool ok_ = true, sealed_ = false, full_ = false;
};

class PathsReader {
public:
    ~PathsReader();
    bool open(const std::string& path, uint64_t stamp);
    bool open(int fd, uint64_t stamp);
    bool next(PathRec& r, uint32_t& off);
    bool verified() const { return done_ && ok_; }

private:
    bool fill(size_t n);

    int fd_ = -1;
    std::vector<uint8_t> buf_;
    size_t head_ = 0;
    uint64_t file_pos_ = 0, size_ = 0;
    uint32_t crc_ = 0, want_crc_ = 0, count_ = 0, want_ = 0;
    bool ok_ = true, done_ = false;
};

bool read_path_rec(int fd, uint32_t off, PathRec& out);
std::string track_key(const std::string& rel, uint16_t sub);
std::string finish_pair(const std::string& dir, bool* unread = nullptr);
constexpr const char* kLibFile = "library.bin";
constexpr const char* kPathsFile = "paths.bin";
constexpr const char* kAlbumIdsFile = "albumids.bin";

}
