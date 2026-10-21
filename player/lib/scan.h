#pragma once
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "index.h"

namespace fd {

class Persist;

struct ScanOptions {
    std::string root;
    std::string data_dir;
    std::string run_dir;
    bool require_mount = false;
    uint64_t id_mask = ~0ull;
    const std::atomic<bool>* cancel = nullptr;
    std::function<void(const std::atomic<bool>& cancel)> on_file;
    bool partial = false;
    std::vector<std::string> touched;
};

enum class ScanStatus { Done, CardOut, Failed };

using AlbumMoves = std::vector<std::pair<uint64_t, uint64_t>>;

struct ScanStats {
    ScanStatus status = ScanStatus::Failed;
    uint32_t tracks = 0, parsed = 0, reused = 0, removed = 0, skipped = 0, dirs = 0;
    bool unchanged = false, partial = false;
    int64_t ms = 0;
    long peak_anon_kb = 0;
    std::string error;
    std::vector<std::string> playlists;
    AlbumMoves moves;
};

std::shared_ptr<const Snapshot> scan_library(const ScanOptions& o, const std::shared_ptr<const Snapshot>& old,
                                             Persist* persist, std::atomic<int>* found, ScanStats& st);

}
