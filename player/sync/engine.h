#pragma once
#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "group.h"
#include "link.h"
#include "plan.h"
#include "pump.h"
#include "table.h"
#include "view.h"

namespace fd {

class ChgLog;
class Ident;

constexpr int64_t kSyncQuietMs = 30000, kSyncTickMs = 1000, kSyncTurnMs = 60000;
constexpr int64_t kSyncSaveMs = 30000, kSyncWallMs = 60000;

struct SyncEngineOptions {
    std::string dir;
    Ident* ident = nullptr;
    ChgLog* log = nullptr;
    std::function<uint32_t()> songs;
    std::function<void()> wake;
    SyncPumpOptions pump;
};

class SyncEngine : public SyncSend {
public:
    explicit SyncEngine(SyncEngineOptions o);
    ~SyncEngine() override;
    SyncEngine(const SyncEngine&) = delete;
    SyncEngine& operator=(const SyncEngine&) = delete;

    bool start(std::string& err);
    void stop();
    void order(SyncOrder c) override;
    SyncView view() const;
    uint32_t view_gen() const;

private:
    struct Mark {
        uint64_t epoch = 0, pos = 0, pend = 0;
        bool operator==(const Mark& o) const { return epoch == o.epoch && pos == o.pos && pend == o.pend; }
    };

    struct Run {
        SyncGroup group;
        SyncMember me, peer;
        std::unique_ptr<SyncTable> mine, theirs;
        SyncSums sums{};
        std::vector<bool> differ;
        std::vector<Mark> marks;
        uint32_t id = 0, asked = 0;
        uint16_t kinds = 0, want = 0;
        bool waiting = false;
        size_t got = 0;
    };

    struct Peer {
        WebKey key{};
        uint64_t link = 0;
        uint16_t seq = 0;
        bool heard = false, stranger = false, newer = false, told = false, counted = false, stuck = false;
        bool wanted = false, timed = false;
        LinkFrame want;
        std::string record;
        int64_t off = 0, turn = 0, skip = 0, rest = 0, time_at = 0;
        SyncSay say;
        SyncClash clash = SyncClash::None;
        SyncPhase phase = SyncPhase::Away, result = SyncPhase::Same;
        uint32_t group_sent = 0;
        uint64_t said = 0;
        std::unique_ptr<Run> run;
        SyncCounts mine, theirs;
        SyncTime time;
        std::string waits;
        int64_t last = 0;
    };

    void pass(int64_t now);
    void on_event(const SyncEvent& e, int64_t now);
    void on_order(const SyncOrder& c, int64_t now);
    void on_frame(Peer& p, const LinkFrame& f, int64_t now);
    void on_say(Peer& p, const SyncSay& s, int64_t now);
    void judge(Peer& p, int64_t now);
    void on_record(Peer& p, const std::string& record, int64_t now);
    void on_want(Peer& p, const LinkFrame& f, int64_t now);
    bool runs(const Peer& p) const;
    bool pairs(const Peer& p) const;
    static bool done(const Peer& p) { return p.counted && p.told; }
    static void reset(Peer& p);
    Peer* turn(int64_t now);
    bool serve_one(int64_t now);
    void joined(const std::string& name, bool here);
    void on_list(Peer& p, const LinkFrame& f, int64_t now);
    void paired(const SyncEvent& e);
    void step(Peer& p, const Peer* turn, bool heavy, int64_t now);
    void say(Peer& p);
    void send_group(Peer& p);
    void ask(Peer& p, const SyncCursor& from);
    bool make_run(Peer& p);
    void plan(Peer& p, int64_t now);
    void fail(Peer& p, const char* why);
    void refuse(SyncNo no);
    void start_over();
    bool stamp(uint64_t& out);
    bool save();
    void changed();
    void own_changed();
    void out();
    void first_set(uint64_t at);
    void refresh(int64_t now);
    void put_members();
    void serve();
    std::vector<uint64_t> storages() const;
    std::vector<SyncSource> sources(const SyncSet& s) const;
    std::vector<Mark> marks() const;
    std::string name_of(uint64_t key) const;
    Peer* peer(const WebKey& key);
    Peer& peer_made(const WebKey& key);
    void publish();
    bool sent(Peer& p, const std::vector<uint8_t>& frame);

    SyncEngineOptions o_;
    std::unique_ptr<SyncPump> pump_;
    std::unique_ptr<SyncRecord> record_;
    std::string path_;
    bool bad_ = false, dirty_ = true, whole_ = false, full_ = false, unsaved_ = false, ahead_ = false, wipe_ = false, joined_here_ = false;
    SyncNo no_ = SyncNo::None;
    uint32_t no_gen_ = 0;
    std::string why_, waits_, main_waits_;
    uint32_t crc_ = 0, runs_ = 0, joined_ = 0, mode_gen_ = 0, scans_ = 0;
    std::string joined_name_;
    std::vector<Peer> peers_;
    std::vector<Mark> marks_;
    std::vector<uint64_t> marked_;
    SyncServe serve_;
    bool out_ = false;
    SyncPairView pair_;
    int64_t tick_ = 0, quiet_ = 0, save_at_ = 0;
    uint64_t card_in_ = 0;
    size_t served_ = 0;
    bool heavy_ = false;
    std::atomic<bool> stopping_{false};

    mutable std::mutex mu_;
    std::deque<SyncOrder> orders_;
    SyncView view_;
    uint32_t view_gen_ = 0;
};

}
