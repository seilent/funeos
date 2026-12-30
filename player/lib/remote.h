#pragma once
#include <climits>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace fd {

constexpr uint32_t kRemoteBase = 0x80000000u;
constexpr uint32_t kRemoteLast = 0xFFFFFFFDu;
constexpr int32_t kNoViewGain = INT32_MIN;
constexpr uint32_t kViewPeakOne = 1000000;
constexpr size_t kRemotePhoneBytes = 1u << 20;
constexpr size_t kRemoteServiceBytes = 128u << 10;
constexpr int64_t kPhoneTagWaitMs = 5000;

inline bool remote_track(uint32_t t) { return t >= kRemoteBase && t <= kRemoteLast; }

enum class RemoteKind : uint8_t { Phone, Service, Station };
constexpr const char* kStationPath = "radio:";

inline bool station_path(std::string_view p) { return p.compare(0, 6, kStationPath) == 0; }

struct TrackView {
    bool valid = false;
    bool remote = false;
    RemoteKind kind = RemoteKind::Phone;
    uint64_t id = 0;
    std::string path, title, artist, album, album_artist, art, lyrics, service, artist_art;
    std::vector<std::string> artists, mbids;
    uint32_t track_no = 0, disc_no = 0, dur_ms = 0, rate = 0;
    bool dsd = false, tagged = false;
    int32_t track_gain = kNoViewGain, album_gain = kNoViewGain;
    uint32_t track_peak = 0, album_peak = 0;
};

struct RemoteHeld {
    std::unordered_set<uint64_t> keys;
    std::unordered_set<uint32_t> rows;
};

size_t remote_budget(RemoteKind kind);

class RemoteRows {
public:
    uint32_t add(RemoteKind kind, TrackView view);
    std::vector<uint32_t> add_batch(RemoteKind kind, const std::vector<TrackView>& views);
    uint32_t find(uint64_t key) const;
    const TrackView* get(uint32_t index) const;
    void evict(uint32_t index);
    void set_held(std::function<void(RemoteHeld&)> fn) { held_ = std::move(fn); }
    size_t trim(RemoteKind kind) { return trim(kind, {}); }
    size_t bytes(RemoteKind kind) const { return use_[(size_t)kind].bytes; }
    bool over(RemoteKind kind) const { return use_[(size_t)kind].over; }
    size_t live() const { return rows_.size(); }
    uint32_t next() const { return next_; }

private:
    struct Row {
        uint64_t key;
        size_t bytes;
        uint64_t age;
        TrackView view;
    };
    struct Use {
        size_t bytes = 0, mark = 0;
        bool over = false;
    };
    static size_t row_bytes(const TrackView& v);
    uint32_t put(RemoteKind kind, TrackView view);
    size_t trim(RemoteKind kind, const std::vector<uint32_t>& keep);
    std::unordered_map<uint32_t, Row> rows_;
    std::unordered_map<uint64_t, uint32_t> by_key_;
    uint32_t next_ = kRemoteBase;
    uint64_t age_ = 0;
    Use use_[3];
    std::function<void(RemoteHeld&)> held_;
};

}
