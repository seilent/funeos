#pragma once
#include <climits>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace fd {

constexpr uint32_t kRemoteBase = 0x80000000u;
constexpr uint32_t kRemoteLast = 0xFFFFFFFDu;
constexpr int32_t kNoViewGain = INT32_MIN;
constexpr uint32_t kViewPeakOne = 1000000;

inline bool remote_track(uint32_t t) { return t >= kRemoteBase && t <= kRemoteLast; }

enum class RemoteKind : uint8_t { Phone, Service };

struct TrackView {
    bool valid = false;
    bool remote = false;
    RemoteKind kind = RemoteKind::Phone;
    uint64_t id = 0;
    std::string path, title, artist, album, album_artist, art, lyrics, service;
    std::vector<std::string> artists, mbids;
    uint32_t track_no = 0, disc_no = 0, dur_ms = 0, rate = 0;
    bool dsd = false;
    int32_t track_gain = kNoViewGain, album_gain = kNoViewGain;
    uint32_t track_peak = 0, album_peak = 0;
};

class RemoteRows {
public:
    uint32_t add(RemoteKind kind, TrackView view);
    uint32_t find(uint64_t key) const;
    const TrackView* get(uint32_t index) const;
    void evict(uint32_t index);
    size_t live() const { return rows_.size(); }
    uint32_t next() const { return next_; }

private:
    struct Row {
        uint64_t key;
        TrackView view;
    };
    std::unordered_map<uint32_t, Row> rows_;
    std::unordered_map<uint64_t, uint32_t> by_key_;
    uint32_t next_ = kRemoteBase;
};

}
