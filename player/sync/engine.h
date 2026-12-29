#pragma once
#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "consent.h"
#include "first.h"
#include "group.h"
#include "link.h"
#include "move.h"
#include "plan.h"
#include "pump.h"
#include "table.h"
#include "view.h"

namespace fd {

class ChgLog;
class Ident;

constexpr int64_t kSyncQuietMs = 30000, kSyncTickMs = 1000, kSyncTurnMs = 60000, kSyncOwnMs = 5000,
                  kSyncRecordMs = 2000;
constexpr int64_t kSyncSaveMs = 30000, kSyncWallMs = 60000;
constexpr size_t kSyncKeepStep = 4096, kSyncDifferNames = 200, kSyncConfirmBytes = 12000;

class Snapshot;

struct SyncEngineOptions {
    const SyncConsent* consent = nullptr;
    std::function<bool(uint64_t storage)> swapping;
    std::string dir, data;
    Ident* ident = nullptr;
    ChgLog* log = nullptr;
    std::function<uint32_t()> songs;
    std::function<std::shared_ptr<const Snapshot>()> library;
    std::function<void()> wake;
    SyncDesk* desk = nullptr;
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
    void nudge() { pump_->nudge(); }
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
        std::shared_ptr<SyncLocal> local;
        SyncSums sums{};
        std::vector<bool> differ;
        std::vector<Mark> marks;
        uint64_t seen = 0;
        uint32_t id = 0, asked = 0;
        uint16_t kinds = 0, want = 0;
        bool waiting = false;
        size_t got = 0;
    };

    struct Had {
        uint64_t list = 0;
        SyncAt at = SyncAt::Own;
        RowHad row;
    };

    struct Kept {
        std::vector<LogKeep> items;
        std::shared_ptr<const std::atomic<int>> job;
        size_t at = 0;
    };

    struct Peer {
        WebKey key{};
        uint64_t link = 0;
        uint16_t seq = 0;
        bool heard = false, stranger = false, newer = false, older = false, told = false, counted = false, stuck = false;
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
        const char* fault = "";
        int64_t last = 0, went = 0;
        size_t asks = 0;
        bool going = false;
        std::vector<SyncWork> work;
        uint64_t under = 0;
        uint64_t need[2] = {}, lacks = 0;
        uint32_t files[2] = {}, rooms[2] = {}, songs = 0, landed = 0, missed = 0;
        std::vector<SyncNot> nots;
        std::unordered_set<uint64_t> unfit;
        std::unordered_map<uint64_t, uint64_t> lists, lists_no;
        std::unique_ptr<SyncGet> get;
        std::unique_ptr<SyncAsks> sums;
        std::vector<SyncRename> names;
        std::vector<SyncAsk> questions;
        SyncAnswers answers;
        std::set<SyncAsk> unasked;
        std::unordered_set<uint64_t> unnamed;
        std::unordered_map<uint64_t, std::pair<uint64_t, uint64_t>> gone;
        std::unordered_map<uint64_t, RowHad> judged;
        std::unordered_map<uint64_t, uint64_t> acts;
        uint32_t naming = 0;
        bool limited = false, again = false, known = false, whole = false, unsaid = false, calm = false;
        std::vector<SyncLoss> offered, taken, differ;
        SyncOffer offer;
        uint32_t offer_gen = 0;
        SyncDiffer differs;
        Kept kept;
        std::vector<std::pair<LogKind, uint64_t>> confirm, asked;
        std::unordered_set<uint64_t> stays;
        size_t names_n = 0;
        uint16_t names_seq = 0;
        uint64_t gone_of = 0;
        size_t name_at = 0, name_from = 0, name_to = 0;
        int64_t name_wait = 0;
        bool name_card = false;
        int name_in = 0;
        std::unique_ptr<SyncGive> give;
    };

    void pass(int64_t now);
    void on_event(const SyncEvent& e, int64_t now);
    void on_order(const SyncOrder& c, int64_t now);
    void on_frame(Peer& p, const LinkFrame& f, int64_t now);
    void on_say(Peer& p, const SyncSay& s, int64_t now);
    void judge(Peer& p, int64_t now);
    void on_record(Peer& p, const std::string& record, int64_t now);
    void on_want(Peer& p, const LinkFrame& f, int64_t now);
    void on_names(Peer& p, uint32_t run, const SyncNames& names, uint16_t seq, int64_t now);
    bool runs(const Peer& p) const;
    bool pairs(const Peer& p) const;
    static bool done(const Peer& p) { return p.counted && p.told; }
    static bool takes(const Peer& p)
    {
        return p.get || p.sums || p.naming || p.names_n ||
               (done(p) && (!p.work.empty() || !p.names.empty() || !p.questions.empty() || !p.confirm.empty()));
    }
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
    void take(Peer& p, bool go, int64_t now);
    bool settles(Peer& p, bool go, int64_t now);
    void decide(Peer& p, const SyncPlan& plan, bool full);
    void differs(Peer& p, const SyncPlan& plan);
    const char* let(Peer& p, uint32_t page, const std::vector<SyncWork>& works);
    void answer(const SyncOrder& c);
    void keep(Peer& p, const std::vector<SyncLoss>& items);
    void keeps(Peer& p, int64_t now);
    bool confirms(Peer& p, bool go);
    void send_names(Peer& p, const SyncNames& names);
    void on_absent(Peer& p, const LinkFrame& f, int64_t now);
    bool drops(const Peer& p, const SyncWork& w, SwapItem& i) const;
    uint16_t kinds() const;
    void drop_first();
    static void drop_offer(Peer& p);
    uint64_t same_number() const;
    static uint16_t every(const Run& r);
    bool save_first();
    void answered(uint64_t number, bool all, bool clear);
    void answered_same();
    static uint64_t under_of(const SyncGroup& g);
    void answered_under(const Peer& p);
    static void clear_unfit(Peer& p);
    void begin(Peer& p);
    void give(Peer& p, const LinkFrame& f);
    bool gives(int64_t now, bool read);
    bool pairing() const { return pair_.open || pair_.out; }
    void on_back(const SyncBack& b, int64_t now);
    bool held(const Peer& p, const SyncAskOf& a, SyncFound& out) const;
    bool good(const Peer& p, const SyncWork& w, const LogEntry& e) const;
    bool stamped(const Peer& p, const SyncWork& w, LogEntry e);
    bool mine(const Peer& p, SyncAt at, LogKind kind, uint64_t key, const uint64_t* stamp, SyncEntry& shared,
              LogEntry& local) const;
    bool lost(const Peer& p, const SyncWork& w, LogEntry& e) const;
    bool in_area(const SyncWork& w, const LogEntry& e, bool& here) const;
    void lands(const Run& r, SyncWork& w) const;
    std::vector<Had> had(const Peer& p) const;
    bool text_of(const LogEntry& e, std::string& out) const;
    uint64_t storage(SyncAt at) const;
    void fail(Peer& p, const char* why);
    void refuse(SyncNo no);
    void start_over();
    bool stamp(uint64_t& out);
    bool save(bool write = true);
    void changed(int64_t theirs = -1);
    void own_changed(int64_t theirs = -1);
    void out();
    void first_set(uint64_t at);
    void refresh(int64_t now);
    void put_members();
    void serve();
    std::vector<uint64_t> storages() const;
    std::shared_ptr<const SyncBare> bare();
    std::vector<SyncSource> sources(const SyncSet& s) const;
    std::vector<Mark> marks() const;
    std::string name_of(uint64_t key, LogKind kind = LogKind::File) const;
    Peer* peer(const WebKey& key);
    Peer& peer_made(const WebKey& key);
    void publish();
    bool sent(Peer& p, const std::vector<uint8_t>& frame);

    SyncEngineOptions o_;
    std::unique_ptr<SyncPump> pump_;
    std::unique_ptr<SyncRecord> record_;
    std::string path_;
    bool bad_ = false, dirty_ = true, whole_ = false, full_ = false, unsaved_ = false, owes_ = false, ahead_ = false, wipe_ = false, joined_here_ = false;
    SyncNo no_ = SyncNo::None;
    uint32_t no_gen_ = 0;
    std::string why_, waits_, main_waits_;
    std::weak_ptr<const Snapshot> library_;
    std::shared_ptr<const SyncBare> bare_;
    uint32_t crc_ = 0, ids_ = 0, runs_ = 0, takes_ = 0, joined_ = 0, mode_gen_ = 0, scans_ = 0, songs_ = 0;
    std::string joined_name_;
    std::vector<Peer> peers_;
    std::vector<Mark> marks_;
    std::vector<uint64_t> marked_;
    SyncServe serve_;
    bool out_ = false;
    SyncPairView pair_;
    int64_t tick_ = 0, quiet_ = 0, save_at_ = 0, own_till_ = 0, wrote_ = -kSyncRecordMs;
    uint64_t card_in_ = 0;
    size_t served_ = 0;
    uint32_t visit_ = 0, page_ = 0;
    uint64_t said_ = 0;
    std::unordered_set<uint64_t> visited_[3];
    SyncFirst first_;
    uint32_t offers_ = 0;
    uint16_t kinds_ = 0;
    bool heavy_ = false;
    std::atomic<bool> stopping_{false};

    mutable std::mutex mu_;
    std::deque<SyncOrder> orders_;
    SyncView view_;
    uint32_t view_gen_ = 0;
};

}
