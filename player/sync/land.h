#pragma once
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "../lib/took.h"
#include "../web/cardfs.h"
#include "consent.h"
#include "desk.h"

namespace fd {

struct WebPart;

constexpr int64_t kSyncJobMs = 20;
constexpr size_t kSyncLandBatch = 200, kSyncGoneBatch = 32;
constexpr int64_t kSyncLandMs = 5000;

struct SyncLandOptions {
    const SyncConsent* consent = nullptr;
    ChgLog* log = nullptr;
    std::function<uint64_t()> song;
    std::function<std::string(bool area)> root;
    std::function<std::vector<std::string>()> lists;
    std::function<WebCards*(bool area)> store;
    std::function<std::vector<std::string>()> busy;
    std::function<uint64_t()> booked;
    std::function<uint64_t(bool area)> storage;
    std::function<LogPut(uint64_t storage, const LogEntry& e)> apply;
    std::function<void(const std::vector<std::string>& paths)> landed;
    std::function<std::shared_ptr<Took>(const SyncPass& p, std::string& why, bool& held)> own, take, art;
    std::function<void()> rested;
    std::function<bool(const std::string& source)> list_busy;
    std::function<void(const std::string& source)> list_gone;
    std::function<std::shared_ptr<const Snapshot>()> snap;
    std::function<std::vector<uint32_t>()> queue;
    std::function<void(const std::vector<uint32_t>& tracks, const std::vector<std::string>& paths)> lost;
};

class SyncLand {
public:
    SyncLand(SyncDesk& desk, SyncLandOptions o) : desk_(desk), o_(std::move(o)) {}
    ~SyncLand() { stop(); }
    SyncLand(const SyncLand&) = delete;
    SyncLand& operator=(const SyncLand&) = delete;

    void tick(bool still);
    bool waits() const
    {
        return !jobs_.empty() || !owns_.empty() || (file_ && file_->copy) || (naming_ && !still_) ||
               (!still_ && (!todo_.empty() || !later_.empty()));
    }
    void stop();

private:
    enum class Step : uint8_t { Prep, Room, Check, Dir, Open, Data, Mark, End, Close, Gone, Look, Drain, Time };

    struct File {
        uint32_t id = 0;
        bool area = false, open = false, ended = false, dirs = false, copy = false;
        uint64_t storage = 0;
        LogEntry entry;
        WebPutReq put;
        std::string why;
        std::shared_ptr<WebPart> part;
        uint32_t page = 0;
        bool own = false;
        RowHad mine;
    };
    struct Naming {
        uint32_t id = 0;
        bool area = false, gone = false, told = false;
        std::vector<SwapItem> items;
        std::shared_ptr<WebCardJob> job;
    };
    struct Job {
        Step step = Step::Check;
        uint32_t id = 0, holds = 0;
        bool area = false, shut = false;
        std::string rel;
        std::vector<std::string> more;
        std::shared_ptr<WebCardJob> job;
        std::shared_ptr<WebPart> part;
    };
    struct Seen {
        bool area = false, told = false;
        int fd = -1;
        uint32_t holds = 0;
        std::string rel;
    };

    WebCards* store(bool area) const { return o_.store(area); }
    void pass(SyncPass p);
    void room(const SyncPass& p);
    void offer(SyncPass p);
    void look(const SyncPass& p);
    void look(uint32_t id, bool area, std::vector<std::string> rels);
    bool give(const SyncPass& p);
    bool copied(const SyncPass& p, std::string& why);
    void owned();
    void shut(uint32_t id);
    Job& add(Step s, uint32_t id, bool area, std::shared_ptr<WebCardJob> job);
    void ready(Job& j);
    void looked(Job& j);
    void ended(Job& j);
    void checked(Job& j);
    void opened(Job& j);
    void open();
    void no(uint32_t id, uint8_t code, const std::string& text, bool again = false, bool in_use = false);
    void take(SyncPass p);
    void back(SyncTell what, uint32_t id, uint64_t offset);
    void end(const std::string& sha);
    WebKeep keep(const LogEntry& e, bool area, bool replace, bool own, const RowHad& mine, uint32_t page) const;
    void names(SyncPass p);
    void gone(SyncPass p);
    void named();
    void told(const WebCardJob& job);
    void lists();
    void time(const SyncPass& p);
    void drop(bool discard = false);
    void clean();
    void land();

    SyncDesk& desk_;
    SyncLandOptions o_;
    std::unique_ptr<File> file_;
    std::unique_ptr<Naming> naming_;
    std::deque<Job> jobs_;
    std::deque<SyncPass> todo_, later_;
    std::map<uint32_t, Seen> seen_;
    std::vector<std::string> paths_;
    int64_t landed_at_ = 0;
    std::vector<std::pair<bool, std::string>> lists_;
    std::map<std::string, std::shared_ptr<WebCardJob>> copies_;
    uint32_t copy_run_ = 0;
    struct Own {
        SyncPass pass;
        std::shared_ptr<Took> took;
    };
    std::deque<Own> owns_;
    size_t gone_[2] = {};
    bool draining_[2] = {};
    bool rest_ = false, still_ = false, owned_ = false, ended_ = false;
};

}
