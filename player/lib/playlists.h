#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "index.h"
#include "m3u.h"

namespace fd {

class TreeFs;
struct KeyTable;

struct Playlist {
    std::string name, source;
    uint32_t skipped = 0;
    std::vector<uint32_t> tracks;
    uint32_t place = kNone;
};

struct UnreadList {
    std::string name, source;
    int err = 0;
    uint32_t place = kNone;
};

struct PlaylistSet {
    uint64_t stamp = 0;
    bool scanned = false, counted = true;
    std::vector<Playlist> lists;
    std::vector<UnreadList> unread;
    std::vector<std::string> order;
    std::vector<std::string> not_read;
};

constexpr const char* kPlaylistsFile = "playlists.bin";
constexpr const char* kFavoritesFile = "Playlists/favorites.m3u8";
constexpr const char* kDislikedFile = ".funeos/disliked.m3u8";
constexpr const char* kListOrderFile = ".funeos/listorder";
constexpr size_t kListReadMax = 1048576;
constexpr long kListFull = -2;
constexpr const char* kLibraryOrigin = ":library";
constexpr const char* kBookOrigin = ":book:";

std::string book_origin(uint64_t key);
bool is_book_origin(const std::string& origin);

struct M3uEntry {
    std::string rel, line;
    int cue = 0;
};

std::vector<std::string> lost_set(const std::vector<std::string>& set);
bool is_playlist(const char* name);
std::string m3u_text(const std::vector<uint8_t>& raw, bool m3u8);
std::vector<M3uEntry> m3u_entries(const std::string& text, const std::string& dir, const std::string& root);
PlaylistSet build_playlists(const Snapshot& s, const std::string& data_dir, const std::string& root,
                            const std::vector<std::string>& files, const TreeFs* fs = nullptr,
                            const std::vector<std::string>& not_read = {});
bool resolve_area(Playlist& pl, const Snapshot& s, const std::string& data_dir, const std::string& root,
                  const TreeFs* fs, const std::vector<std::string>& not_read);
bool list_before(const std::string& name, const std::string& source, const std::string& other_name,
                 const std::string& other_source);
template <class A, class B> bool list_before(const A& x, const B& y)
{
    return x.place != y.place ? x.place < y.place : list_before(x.name, x.source, y.name, y.source);
}
void sort_lists(PlaylistSet& set);
void place_lists(PlaylistSet& set, std::vector<std::string> order);
void area_sources(PlaylistSet& set, const std::string& prefix);
bool list_twin(const PlaylistSet& set, const std::string& source, const std::string& name);
std::vector<std::string> read_list_order(const std::string& root, const TreeFs* fs = nullptr, int* got = nullptr);
std::vector<uint8_t> list_order_bytes(const std::vector<std::string>& order);
std::vector<uint8_t> playlists_bytes(const PlaylistSet& set);
bool parse_playlists(const std::vector<uint8_t>& in, PlaylistSet& out);
bool load_playlists(const std::string& data_dir, uint64_t stamp, PlaylistSet& out);
bool writable_list(const std::string& source);
std::string list_tail(const Playlist& p, bool counted);

class ListDoc {
public:
    M3u doc;
    Playlist list;
    std::string dir;
    bool expand = false;
    void resolve(const Snapshot* s, const std::string& data_dir, const std::vector<std::string>& not_read = {},
                 const KeyTable* keys = nullptr, std::vector<M3uItem>* owed = nullptr);
    void land(const ListDoc& d);
    void index();
    uint32_t fold_passes() const { return fold_passes_; }
    int add(const Snapshot& s, const std::vector<uint32_t>& tracks, bool top, bool unique);
    long remove_row(size_t row, uint32_t track);
    long move_row(size_t row, uint32_t track, int d);
    long move_to(size_t row, uint32_t track, size_t to);
    void set_gap(const M3uMoves* m) { gap_ = m; }
    std::string place(const PathRec& rec);
    size_t row_bytes(const PathRec& rec) const;
    uint32_t since(const PathRec& rec) const;
    void take(M3u next);
    bool claim(const std::string& rel, int cue, uint32_t track);

private:
    long entry_of(size_t row, uint32_t track) const;
    std::vector<int> cues_of(long i) const;
    long unfold(long i, uint32_t track);
    long cut_at(size_t row, uint32_t track, bool below, size_t& from);
    size_t split_grow(long i) const;
    template <class F> long capped(long i, long to, F edit);
    size_t row_of(size_t i) const;
    bool there(const PathRec& rec) const;

    const Snapshot* snap_ = nullptr;
    const M3uMoves* gap_ = nullptr;

    std::unordered_map<std::string, std::string> alias_, tail_, was_;
    std::unordered_map<std::string, uint32_t> first_;
    std::unordered_set<std::string> tried_;
    uint64_t fold_stamp_ = 0;
    uint32_t fold_passes_ = 0;
};

}
