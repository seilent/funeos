#pragma once
#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "index.h"
#include "treefs.h"
#include "treepass.h"

namespace fd {

class Persist;

constexpr size_t kEqFilesMax = 512;

struct ScanStats;

using BadFiles = std::map<std::string, std::pair<int64_t, int64_t>>;
constexpr size_t kBadMax = 4096;

struct ScanOptions {
    std::string root;
    std::string data_dir;
    std::string run_dir;
    bool require_mount = false;
    uint64_t id_mask = ~0ull;
    const std::atomic<bool>* cancel = nullptr;
    std::function<void(const std::atomic<bool>& cancel)> on_file;
    bool partial = false;
    bool confirm = false;
    bool reparse = false;
    std::vector<std::string> touched;
    TreePassFn tree_pass;
    std::function<uint64_t()> card_gen;
    std::function<uint64_t()> card_mtp;
    std::function<bool()> card_busy;
    bool raw_partial = true;
    size_t raw_touched_max = 4096;
    uint32_t raw_fails = 0;
    std::string writer_mark;
    std::string mount_root;
    std::string rel_prefix;
    const TreeFs* fs = nullptr;
    size_t eq_param_max = kEqFilesMax, eq_graphic_max = kEqFilesMax;
    bool pkg = false;
    bool books = kBooksDefault;
    uint64_t drop_seq = 0;
    bool art_ids = false;
    const BadFiles* bad = nullptr;
    std::function<bool(ScanStats& st)> on_epubs;
    bool epubs_kept = false;
};

enum class ScanStatus { Done, CardOut, Failed };
enum class ScanFault : uint8_t { None, Failed, Room };

bool is_mount(const std::string& root);
bool disc_dir(const std::string& rel, uint16_t& disc);
int art_rank(const char* n);
int eq_file_kind(const char* name);
std::string lib_room(const std::string& dir, uint64_t need, bool* full = nullptr);

struct AlbumMove {
    uint64_t first = 0, second = 0;
    bool books = false, own = false, artist = false;
};

using AlbumMoves = std::vector<AlbumMove>;
using IdMoves = std::vector<std::pair<uint64_t, uint64_t>>;

void join_moves(IdMoves& all, const IdMoves& next);

constexpr uint8_t kTagLyric = 1, kTagArtist = 2;

struct TagArtist {
    uint64_t key = 0;
    std::string was, now;
};

struct TagMove {
    uint8_t kind = 0;
    uint32_t track = 0;
    uint64_t id = 0, key = 0, old_key = 0;
    std::vector<TagArtist> artists;
};

using TagMoves = std::vector<TagMove>;

constexpr uint64_t kTagsArea = UINT64_MAX;

struct SideFile {
    std::string path;
    int64_t size = 0, mtime = 0;
};

struct ScanStats {
    ScanStatus status = ScanStatus::Failed;
    uint32_t tracks = 0, parsed = 0, reused = 0, removed = 0, dirs = 0, unplayable = 0;
    bool unchanged = false, partial = false, confirmed = false, sum_written = false, raw_defect = false;
    bool side_lrc = false, lrc_all = false, no_room = false;
    std::vector<std::string> lrc_dirs;
    uint32_t raw_faults = 0;
    uint32_t changed_dirs = 0, reparse = 0, walks = 0;
    int64_t walk_ms = 0;
    int64_t raw_ms = 0, raw_sync_ms = 0;
    std::string raw_why, sum_why;
    bool raw_failed = false;
    uint32_t raw_fails = 0;
    int64_t ms = 0;
    long peak_anon_kb = 0;
    std::string error, not_read_first, unplayable_first;
    std::vector<std::string> not_read, playlists, eq_files;
    BadFiles bad;
    std::vector<uint32_t> not_read_held;
    AlbumMoves moves;
    IdMoves ids, moved;
    TagMoves tags;
    std::vector<SideFile> side, epubs;
    std::vector<std::string> walked;
};

constexpr const char* kTreeFile = "tree.sum";
constexpr const char* kReparseFile = "scan.reparse";
constexpr const char* kRulesFile = "scan.rules";
constexpr const char* kEqFilesFile = "eqfiles.bin";

const char* scan_rules();

bool not_read_has(const std::vector<std::string>& set, const std::string& rel);
bool not_read_tracks(const Snapshot& s, const std::vector<uint32_t>& tracks, const std::vector<std::string>& set);
bool not_read_scope(const std::vector<std::string>& set, const std::string& dir);
uint32_t not_read_count(const std::vector<std::string>& set, const std::vector<uint32_t>& held);

std::shared_ptr<const Snapshot> scan_library(const ScanOptions& o, const std::shared_ptr<const Snapshot>& old,
                                             Persist* persist, std::atomic<int>* found, ScanStats& st);

constexpr const char* kJoinSrcFile = "join.src";

struct JoinStats {
    uint32_t tracks = 0, albums = 0, artists = 0;
    bool no_room = false;
    int64_t ms = 0;
    long peak_anon_kb = 0;
    std::string error;
};

std::string join_sources(const Snapshot& card, const Snapshot& area);
std::shared_ptr<const Snapshot> join_library(const Snapshot& card, const Snapshot& area, const std::string& dir,
                                             const std::atomic<bool>* cancel, JoinStats& st);

}
