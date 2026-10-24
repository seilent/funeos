#pragma once
#include <cstdint>
#include <set>
#include <string>
#include <vector>

namespace fd {

constexpr size_t kSvcEventsRam = 16u << 10;

struct SvcEvent {
    uint32_t seq = 0;
    uint64_t key = 0;
    uint8_t kind = 0;
    uint32_t position_ms = 0, played_ms = 0;
    int64_t unix_s = 0;
};

class SvcEvents {
public:
    bool load(const std::string& path);
    uint32_t add(const std::string& id, SvcEvent e);
    std::vector<SvcEvent> pending(const std::string& id) const;
    bool ack(const std::string& id, uint32_t upto);
    void drop(const std::string& id);
    size_t count(const std::string& id) const;
    std::set<std::string> ids() const;
    size_t ram() const { return recs_.capacity() * sizeof(Rec); }
    uint32_t dropped() const { return dropped_; }
    bool dirty() const { return dirty_; }
    std::vector<uint8_t> encode() const;
    void written() { dirty_ = false; }
    void unwritten() { dirty_ = true; }
    const std::string& path() const { return path_; }
    bool save();

private:
    struct Rec {
        char id[13] = {};
        SvcEvent e;
    };

public:
    static constexpr size_t kMax = (kSvcEventsRam - 2048) / sizeof(Rec);

private:
    std::string path_;
    std::vector<Rec> recs_;
    uint32_t seq_ = 0, dropped_ = 0;
    bool dirty_ = false;
};

}
