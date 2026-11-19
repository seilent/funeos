#pragma once
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace fd {

constexpr size_t kSvcEventsRam = 64u << 10;
constexpr size_t kSvcPlayWindow = 16u << 10;
constexpr size_t kSvcEventsRead = 256u << 10;
constexpr size_t kSvcPlayIdBytes = 16;
constexpr size_t kSvcPlayActions = 64;
constexpr size_t kSvcPlayContext = 128;
constexpr size_t kSvcPlayReport = 64;
constexpr uint32_t kSvcPlayTries = 10;
constexpr int64_t kSvcPlayAgeMs = 14ll * 24 * 3600 * 1000;
constexpr int64_t kSvcPlayWaitMs = 30000;
constexpr int64_t kSvcPlayWaitMaxMs = 30 * 60 * 1000;
constexpr int64_t kSvcPlayRetryMaxMs = 6ll * 3600 * 1000;
constexpr int64_t kSvcPlaySentMs = 10 * 60 * 1000;

struct SvcPlayAction {
    int64_t at = 0;
    uint32_t ms = 0;
    bool start = false;
};

struct SvcEvent {
    std::string play;
    uint32_t seq = 0;
    uint64_t key = 0;
    bool stamped = false;
    uint64_t boot = 0;
    int64_t start_at = 0, end_at = 0;
    uint32_t start_ms = 0, end_ms = 0;
    std::vector<SvcPlayAction> actions;
    std::string context, report;
    uint32_t tries = 0;
};

void svc_event_stamp(SvcEvent& e, int64_t offset_ms);

enum class SvcPlayHold : uint8_t { None, Parked, Offline };

struct SvcPlayDrops {
    size_t tries = 0, old = 0;
};

class SvcEvents {
public:
    bool load(const std::string& path, uint64_t boot = 0);
    uint32_t add(const std::string& id, SvcEvent e);
    std::vector<SvcEvent> pending(const std::string& id) const;
    std::vector<std::string> due(const std::string& id, uint32_t run, int64_t now) const;
    const SvcEvent* find(const std::string& id, const std::string& play) const;
    void sent(const std::string& id, const std::string& play, uint32_t run, int64_t now, size_t frame = 0);
    size_t flight(const std::string& id, uint32_t run) const;
    bool answer(const std::string& id, const std::string& play, uint32_t run, uint8_t result, uint32_t retry_ms,
                int64_t now);
    void exited(const std::string& id, uint32_t run, bool counted);
    size_t release(const std::string& id, SvcPlayHold h);
    size_t stamp(uint64_t boot, int64_t offset_ms);
    size_t unstamped(const std::string& id) const;
    std::map<std::string, SvcPlayDrops> prune(int64_t unix_ms, bool clock, const std::set<std::string>& held = {});
    bool waiting(const std::string& id, uint32_t run, int64_t now) const;
    int64_t next_at(const std::string& id, uint32_t run, int64_t now) const;
    void drop(const std::string& id);
    void set_times(int64_t wait_ms, int64_t sent_ms)
    {
        wait_ms_ = wait_ms;
        sent_ms_ = sent_ms;
    }
    size_t count(const std::string& id) const;
    std::set<std::string> ids() const;
    size_t ram() const { return bytes_; }
    uint32_t dropped() const { return dropped_; }
    bool dirty() const { return dirty_; }
    std::vector<uint8_t> encode() const;
    void written() { dirty_ = false; }
    void unwritten() { dirty_ = true; }
    const std::string& path() const { return path_; }
    bool save();

private:
    struct Rec {
        std::string id;
        SvcEvent e;
        size_t bytes = 0, frame = 0;
        uint32_t waits = 0, run = 0;
        int64_t due = 0, sent_at = 0;
        SvcPlayHold hold = SvcPlayHold::None;
    };
    Rec* rec(const std::string& id, const std::string& play);
    void fit();

    std::string path_;
    std::vector<Rec> recs_;
    size_t bytes_ = 0;
    uint32_t seq_ = 0, dropped_ = 0;
    int64_t wait_ms_ = kSvcPlayWaitMs, sent_ms_ = kSvcPlaySentMs;
    bool dirty_ = false;
};

}
