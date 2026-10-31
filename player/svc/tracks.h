#pragma once
#include <cstdint>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "../lib/remote.h"

namespace fd {

struct LinkField;

constexpr size_t kSvcTracksRam = 48u << 10;
constexpr size_t kSvcTracksRows = 2048;
constexpr size_t kSvcTracksLru = 32;
constexpr size_t kSvcTracksLruBytes = 6u << 10;
constexpr size_t kSvcTracksPending = 4u << 10;
constexpr size_t kSvcTracksPendingRows = 64;
constexpr size_t kSvcTracksFile = 1u << 20;
constexpr size_t kSvcTracksIds = 16;

bool svc_track_view(const std::string& id, const LinkField& rec, TrackView& out);

class SvcTracks {
public:
    bool load(const std::string& path, uint64_t key = 0);
    bool put(const TrackView& v);
    bool get(const std::string& path, TrackView& out, bool cache = true);
    void keep(const std::set<std::string>& paths, const std::vector<uint64_t>& history = {});
    std::vector<TrackView> history(const std::vector<uint64_t>& want);
    bool save();
    bool dirty() const { return !pending_.empty() || evicted_dirty_; }
    bool full() const { return pending_bytes_ >= kSvcTracksPending; }
    uint32_t unwritten() const { return (uint32_t)pending_.size(); }
    uint32_t dropped() const { return dropped_; }
    size_t size() const;
    size_t ram() const;
    size_t file_bytes() const { return file_bytes_; }
    uint32_t evicted() const { return evicted_; }
    uint32_t kept_evicted() const { return kept_evicted_; }
    uint32_t skipped() const { return skipped_; }
    uint32_t reads() const { return reads_; }
    const std::string& path() const { return path_; }
    uint64_t key() const { return key_; }
    uint32_t version() const { return version_; }

private:
    struct Entry {
        uint64_t key = 0;
        uint32_t off = 0;
        uint16_t len = 0;
        uint8_t kept = 0, svc = 0;
    };
    struct Pending {
        uint64_t key = 0;
        uint8_t svc = 0;
        std::string rec;
        bool kept = false, stored = false;
    };
    struct Cached {
        uint64_t key = 0;
        uint8_t svc = 0;
        std::string rec;
    };

    bool slot_of(const std::string& path, uint8_t& svc, uint64_t& key, bool add);
    uint64_t history_id(uint8_t svc, uint64_t key) const;
    Entry* find(uint8_t svc, uint64_t key);
    Pending* find_pending(uint8_t svc, uint64_t key);
    Cached* find_cached(uint8_t svc, uint64_t key);
    bool stored(const Entry& e, std::string& rec);
    void lru_put(uint8_t svc, uint64_t key, std::string rec);
    void lru_drop(uint8_t svc, uint64_t key);
    void trim();
    void drop_pending();

    std::string path_;
    std::vector<std::string> ids_;
    std::vector<Entry> index_;
    std::vector<Pending> pending_;
    std::vector<Cached> lru_;
    uint64_t key_ = 0;
    size_t pending_bytes_ = 0, file_bytes_ = 0, live_bytes_ = 0, lru_bytes_ = 0;
    uint32_t evicted_ = 0, kept_evicted_ = 0, skipped_ = 0, reads_ = 0, dropped_ = 0, version_ = 4;
    bool evicted_dirty_ = false;
};

}
