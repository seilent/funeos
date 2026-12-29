#pragma once
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "../lib/artstore.h"
#include "../lib/lrc.h"
#include "../lib/lrcstore.h"
#include "../link/frame.h"
#include "../link/webauth.h"
#include "desk.h"
#include "judge.h"
#include "link.h"
#include "plan.h"

namespace fd {

constexpr size_t kSyncAsksMax = 16, kSyncEntriesAhead = 4, kSyncNotMax = 200;
constexpr int kSyncTriesMax = 3, kSyncBackMax = 2;
constexpr int64_t kSyncHeldMs = 2000, kSyncInUseMs = 60000;
constexpr uint64_t kSyncSlowBytesMs = 4096;
constexpr uint64_t kSyncAhead = 131072, kSyncHashStep = 262144;
constexpr int64_t kSyncFileIdleMs = 10000;
constexpr size_t kSyncSumsMax = 1024, kSyncNamesBytes = kSwapBytes - 1024, kSyncNameMost = 10240;
constexpr size_t kSyncOwnMax = 8192;
constexpr size_t kSyncMarksAhead = 12, kSyncGroupsAhead = 3, kSyncGoneMost = 16, kSyncMarksBytes = 262144;

constexpr bool sync_text_kind(LogKind k) { return k == LogKind::Preset || k == LogKind::EqFile; }
constexpr bool sync_own_kind(LogKind k) { return sync_text_kind(k) || k == LogKind::Setting; }
constexpr bool sync_list_kind(LogKind k) { return k == LogKind::Playlist || k == LogKind::PlRow; }
constexpr bool sync_mark_kind(LogKind k)
{
    return sync_list_kind(k) || k == LogKind::Pin || k == LogKind::Offset || k == LogKind::Book ||
           k == LogKind::History;
}
constexpr bool sync_store_kind(LogKind k) { return sync_fetched_kind(k) || k == LogKind::ArtBlock; }
constexpr uint64_t sync_store_max(LogKind k)
{
    return k == LogKind::Lyric    ? kLrcCap
           : k == LogKind::Cover  ? kCoverMaxBytes
           : k == LogKind::Artist ? (uint64_t)proto::imgMaxBytes
                                  : kSrcMaxBytes;
}
constexpr size_t sync_marks_max(LogKind k) { return k == LogKind::History ? 1024 : 128; }

enum class SyncWants : uint8_t { Entry, Data };
enum class SyncWhy : uint8_t { None, Gone, Newer, Refused, Broken };

struct SyncAskOf {
    SyncWants what = SyncWants::Entry;
    LogKind kind = LogKind::File;
    uint64_t key = 0, stamp = 0, offset = 0;
};

struct SyncGave {
    SyncWhy no = SyncWhy::None;
    LogEntry entry;
    bool has_entry = false, end = false;
    uint64_t size = 0, offset = 0;
    std::string data, sha;
};

std::vector<uint8_t> sync_get_frame(const SyncAskOf& a, uint16_t seq);
[[nodiscard]] bool sync_get_parse(const LinkFrame& f, SyncAskOf& out);
std::vector<uint8_t> sync_gave_frame(const SyncGave& g, uint16_t seq);
[[nodiscard]] bool sync_gave_parse(const LinkFrame& f, SyncGave& out);

struct SyncFound {
    bool area = false;
    LogEntry entry;
};

struct SyncGiveOptions {
    SyncDesk* desk = nullptr;
    std::function<uint32_t()> id;
    std::function<bool(const SyncAskOf&, SyncFound&)> find;
    std::function<bool(const LogEntry&, std::string&)> text;
    std::function<bool(const std::vector<uint8_t>&)> send;
};

class SyncGive {
public:
    explicit SyncGive(SyncGiveOptions o) : o_(std::move(o)) {}
    ~SyncGive() { shut(); }
    SyncGive(const SyncGive&) = delete;
    SyncGive& operator=(const SyncGive&) = delete;

    [[nodiscard]] bool ask(const LinkFrame& f);
    void told(const SyncBack& b, int64_t now);
    bool step(int64_t now, bool read);
    bool broken() const { return cut_; }
    void shut();

private:
    struct Wait {
        SyncAskOf ask;
        uint16_t seq = 0;
    };

    struct Spot {
        uint64_t at = 0;
        WebHash hash;
    };

    void send(const SyncGave& g, uint16_t seq);
    bool seek(uint64_t offset);
    void no(const Wait& w, SyncWhy why);
    bool data(const Wait& w, int64_t now);

    SyncGiveOptions o_;
    std::deque<Wait> asks_;
    uint32_t id_ = 0;
    int fd_ = -1;
    LogKind kind_ = LogKind::File;
    uint64_t key_ = 0, stamp_ = 0, size_ = 0, hashed_ = 0;
    int64_t mtime_ = 0, used_ = 0, until_ = 0;
    bool opening_ = false, broken_ = false, cut_ = false;
    int backs_ = 0;
    WebHash hash_;
    Spot spots_[2];
};

struct SyncGetOptions {
    SyncDesk* desk = nullptr;
    std::function<uint32_t()> id;
    std::function<uint16_t()> seq;
    std::function<bool()> room;
    std::function<uint64_t(SyncAt)> storage;
    std::function<bool(const std::vector<uint8_t>&)> send;
    std::function<bool(const SyncWork&, const LogEntry&)> good;
    std::function<bool(const SyncWork&, LogEntry)> stamp;
    std::function<bool(const SyncWork&, LogEntry&)> lost;
    std::function<bool(const SyncWork&, const LogEntry&, bool& here)> area;
    std::function<std::vector<RowHad>(const SyncWork&)> had;
    uint64_t under = 0, seen = 0;
    uint32_t run = 0, page = 0;
    std::function<bool(const SyncWork&, const LogEntry&)> newer;
    std::function<bool(const SyncWork&, RowHad&)> mine;
    std::function<bool(const SyncWork&, SwapItem&)> old;
    std::function<const char*(const std::vector<SyncWork>&)> let;
    std::function<bool(const SyncWork&, SwapItem&)> drop;
    std::function<void(SyncNames)> confirm;
};

struct SyncAsksOptions {
    SyncDesk* desk = nullptr;
    std::function<uint32_t()> id;
    std::function<uint16_t()> seq;
    std::function<bool()> page;
    std::function<bool(const std::vector<uint8_t>&)> send;
    std::function<bool(const SyncAsk&, SyncFound&)> find;
};

class SyncAsks {
public:
    SyncAsks(SyncAsksOptions o, std::vector<SyncAsk> asks) : o_(std::move(o)), asks_(std::move(asks)) {}
    ~SyncAsks() { shut(); }
    SyncAsks(const SyncAsks&) = delete;
    SyncAsks& operator=(const SyncAsks&) = delete;

    [[nodiscard]] bool gave(const LinkFrame& f);
    void told(const SyncBack& b);
    void step(bool go, bool read);
    bool done() const { return done_; }
    bool broken() const { return cut_; }
    bool moved() { return std::exchange(moved_, false); }
    bool reads() const { return id_ && fd_ >= 0 && mine_.empty(); }
    int64_t slack() const { return id_ ? (int64_t)(size_ / kSyncSlowBytesMs) : 0; }
    const std::map<SyncAsk, bool>& same() const { return same_; }
    const std::vector<SyncAsk>& failed() const { return failed_; }

private:
    void start();
    void next(bool answered);
    void shut();
    void read_some();

    SyncAsksOptions o_;
    std::vector<SyncAsk> asks_, failed_;
    std::map<SyncAsk, bool> same_;
    size_t at_ = 0;
    uint32_t id_ = 0;
    uint16_t seq_ = 0;
    int fd_ = -1;
    uint64_t size_ = 0, hashed_ = 0;
    int64_t mtime_ = 0;
    WebHash hash_;
    std::string mine_, theirs_;
    bool done_ = false, cut_ = false, moved_ = false;
};

class SyncGet {
public:
    SyncGet(SyncGetOptions o, std::vector<SyncWork> work);
    ~SyncGet() { stop(); }
    SyncGet(const SyncGet&) = delete;
    SyncGet& operator=(const SyncGet&) = delete;

    [[nodiscard]] bool gave(const LinkFrame& f);
    void told(const SyncBack& b);
    void confirmed(const std::vector<bool>& absent);
    void step(bool go, int64_t now);
    bool moved() { return std::exchange(moved_, false); }
    int64_t slack() const;
    void stop();
    bool done() const { return done_; }
    bool broken() const { return cut_; }
    size_t songs() const { return songs_; }
    size_t landed() const { return landed_; }
    size_t taken() const { return taken_; }
    size_t failed() const { return failed_; }
    const std::vector<SyncNot>& nots() const { return nots_; }
    const std::vector<SyncWork>& unfit() const { return unfit_; }
    const std::vector<SyncWork>& lists() const { return lists_; }

private:
    enum class St : uint8_t { None, Offered, Pulling, Marked, Sealed, Asking };

    struct Head {
        SyncWork work;
        LogEntry entry;
        std::string data;
        int tries = 0;
        size_t no = 0;
        bool fresh = false;
        uint64_t missed = UINT64_MAX;
        std::shared_ptr<ListIn> list;
        std::shared_ptr<MarksIn> marks;
        std::vector<SyncWork> works;
        bool cut = false, big = false;
        size_t weight = 0;
        int64_t at = 0;
        std::shared_ptr<ArtIn> art;
        std::shared_ptr<std::string> bytes;
        std::vector<SwapItem> names;
        size_t room = kSyncNamesBytes;
        std::vector<SwapItem> gone;
        bool sure = false;

        bool many() const { return list || marks || !names.empty(); }
        bool fits() const { return marks->marks.size() < sync_marks_max(marks->kind) && weight < kSyncMarksBytes; }
    };

    struct Folder {
        size_t songs = 0;
        bool left = false;
    };

    static uint64_t folder(const SyncWork& w) { return w.from ^ (uint64_t)w.at; }
    bool ask(const SyncAskOf& a, uint16_t seq);
    void miss(const std::string& name, uint8_t code, const std::string& text);
    void take(const SyncWork& w, SyncGave g);
    Head& group(const SyncWork& w);
    void put(const SyncWork& w, LogEntry e);
    void put_name(const SyncWork& w, LogEntry e);
    void drop_store(const SyncWork& w, LogEntry e, size_t i);
    void drop_own(const SyncWork& w, LogEntry e);
    void drop_files();
    void leave(Head& h, std::vector<bool> out, const char* text);
    void sides(Head& h, int64_t now);
    void went_away(const SyncBack& b);
    void fail_gone(uint8_t code, const std::string& text);
    bool let(SyncPass& p);
    bool hand_gone(SyncPass& p);
    void left_out(const SyncWork& w, const std::string& name, const std::string& text);
    bool whole(const Head& h) const;
    bool ahead(const SyncWork& w) const;
    bool full() const;
    bool stores_left() const { return !back_.empty() || store_next_ < store_end_; }
    bool rest() const { return (next_ == work_.size() || full()) && (stuck_ || !stores_left()); }
    bool last() const { return rest() && heads_.empty() && ready_.empty(); }
    bool pick(size_t& i, int64_t now);
    size_t store() const;
    void went(size_t i);
    void park(size_t i);
    void give_up();
    void start(Head h, int64_t now);
    void hand();
    void hand_store(SyncPass& p);
    bool hand_file(SyncPass& p);
    void store_chunk(SyncGave g);
    void chunk(SyncGave g);
    void pull();
    void finish();
    void again();
    void drop(bool discard);

    SyncGetOptions o_;
    std::vector<SyncWork> work_;
    size_t next_ = 0, store_next_ = 0, store_end_ = 0, asked_no_ = 0, songs_ = 0, landed_ = 0, taken_ = 0, failed_ = 0;
    std::map<uint16_t, size_t> heads_;
    std::set<size_t> back_;
    std::map<uint16_t, uint64_t> chunks_;
    std::deque<Head> ready_, in_use_;
    Head cur_;
    St st_ = St::None;
    uint32_t id_ = 0;
    uint64_t asked_ = 0, got_ = 0, wrote_ = 0, from_ = 0;
    int64_t until_ = 0, alone_ = 0, stuck_at_ = 0;
    std::string sha_;
    WebHash hash_;
    bool full_[2] = {}, done_ = false, cut_ = false, moved_ = false, held_ = false, paused_ = false, behind_ = false;
    bool stuck_ = false, probe_ = false, waits_ = false;
    std::vector<SyncNot> nots_;
    std::vector<SyncWork> unfit_, lists_;
    std::map<uint64_t, Folder> folders_;
};

}
