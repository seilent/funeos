#pragma once
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "index.h"
#include "treefs.h"
#include "treepass.h"

namespace fd {

class Persist;

constexpr size_t kEqFilesMax = 512;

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
    std::function<bool()> card_busy;
    bool raw_partial = true;
    size_t raw_touched_max = 4096;
    std::string writer_mark;
    std::string mount_root;
    const TreeFs* fs = nullptr;
    size_t eq_param_max = kEqFilesMax, eq_graphic_max = kEqFilesMax;
};

enum class ScanStatus { Done, CardOut, Failed };

bool is_mount(const std::string& root);
bool disc_dir(const std::string& rel, uint16_t& disc);
int art_rank(const char* n);
int eq_file_kind(const char* name);

using AlbumMoves = std::vector<std::pair<uint64_t, uint64_t>>;
using IdMoves = std::vector<std::pair<uint64_t, uint64_t>>;

struct ScanStats {
    ScanStatus status = ScanStatus::Failed;
    uint32_t tracks = 0, parsed = 0, reused = 0, removed = 0, skipped = 0, dirs = 0;
    uint32_t kept_paths = 0, kept_tracks = 0, dropped = 0;
    bool unchanged = false, partial = false, confirmed = false, sum_written = false;
    uint32_t changed_dirs = 0, reparse = 0, walks = 0;
    int64_t walk_ms = 0;
    int64_t raw_ms = 0, raw_sync_ms = 0;
    std::string raw_why, sum_why;
    int64_t ms = 0;
    long peak_anon_kb = 0;
    std::string error;
    std::vector<std::string> playlists, eq_files;
    AlbumMoves moves;
    IdMoves ids;
};

constexpr const char* kTreeFile = "tree.sum";
constexpr const char* kReparseFile = "scan.reparse";
constexpr const char* kEqFilesFile = "eqfiles.bin";

const char* scan_rules();

std::shared_ptr<const Snapshot> scan_library(const ScanOptions& o, const std::shared_ptr<const Snapshot>& old,
                                             Persist* persist, std::atomic<int>* found, ScanStats& st);

}
