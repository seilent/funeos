#pragma once
#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "playlog.h"

namespace fd {

class Persist;

constexpr const char* kCardLogFile = "cardlog.bin";
constexpr const char* kScrobblerLog = ".scrobbler.log";
constexpr uint32_t kCardLogMissMounts = 20;
constexpr int64_t kCardHoldMs = 60000;
constexpr int64_t kCardReaderDays = 30;
constexpr size_t kCardClearMax = 1000;
constexpr uint8_t kPlaceMtp = 1, kPlaceLost = 2;
constexpr size_t kScrobDone = 500;
constexpr size_t kScrobDoneLogs = 16;

struct CardMark {
    uint64_t size = 0;
};

struct CardLine {
    uint64_t off = 0;
    uint32_t len = 0;
    uint64_t hash = 0;
};

enum class CardPattern : uint8_t { None, Missing, Header };

struct ScrobDoneItem {
    uint32_t seq = 0;
    int64_t start_s = 0;
    std::string artist, title;
    uint8_t sent_to = 0;
};

struct CardDone {
    bool ok = false, missing = false, held = false;
    int err = 0;
    CardMark mark;
    std::vector<uint64_t> at;
};

struct CardFound {
    bool ok = false, streamed = false;
    int err = 0;
    CardPattern pattern = CardPattern::None;
    uint64_t size = 0;
    std::vector<int64_t> at;
};

struct CardCut {
    bool ok = false, missing = false;
    int err = 0;
    uint64_t size = 0;
    std::vector<bool> cut;
};

std::string scrobbler_header(const std::string& client);
std::string scrobbler_line(const PlayEntry& e);
CardLine card_line(const std::string& text, uint64_t off);
CardDone card_append(const std::string& path, const std::string& header, const std::string& lines, const CardMark* rec,
                     bool hold = false);
CardFound card_find(const std::string& path, const std::vector<CardLine>& want);
CardCut card_clear(const std::string& path, const std::vector<CardLine>& ranges, const std::vector<CardLine>& placed);
bool card_root(const std::string& root, uint64_t dev, bool mount);
std::vector<uint8_t> card_marks_bytes(const std::map<std::string, CardMark>& m);
std::map<std::string, CardMark> card_marks(const std::vector<uint8_t>& b);

using CardAppend = std::function<CardDone(const std::string&, const std::string&, const std::string&, const CardMark*)>;
using CardFind = std::function<CardFound(const std::string&, const std::vector<CardLine>&)>;
using CardClear =
    std::function<CardCut(const std::string&, const std::vector<CardLine>&, const std::vector<CardLine>&)>;

struct CardState {
    bool ready = false, keyed = false, mount = false, reader = false, mtp = false;
    bool timed = false, phone = false;
    std::string key;
    uint32_t mounts = 0, mtp_edges = 0, mtp_logs = 0;
    uint64_t dev = 0;
    int64_t wall = 0;
};

class CardLog {
public:
    CardLog();
    void attach(Persist* p, const std::string& data_path, const std::string& root, const std::string& client);
    void load();
    void set_append(CardAppend f) { append_ = std::move(f); }
    void set_find(CardFind f) { find_ = std::move(f); }
    void set_clear(CardClear f) { clear_ = std::move(f); }
    PlayLog& store() { return store_; }
    const PlayLog& store() const { return store_; }
    void add(PlayEntry e);
    void tick(int64_t now, const CardState& st);
    int64_t due(int64_t now) const;
    const std::map<std::string, CardMark>& marks() const { return marks_; }
    bool writing() const { return job_ != 0; }

    void expose();
    bool exposed(const PlayEntry& e, bool hosted) const;
    bool verified(const std::string& key) const;
    bool record() const { return record_; }
    uint32_t epoch() const { return epoch_; }
    uint64_t sub_id(const std::string& key) const;
    bool sub_key(uint64_t id, const std::string& adopted, std::string& key) const;
    uint32_t newest(const std::string& key, bool get = false);
    uint32_t held(const std::string& key) const;
    void serve(const std::string& key, uint32_t after, const std::function<bool(const PlayEntry&)>& fn,
               bool get = false);
    void served(const std::string& key, const std::vector<uint32_t>& seqs);
    void ack(const std::string& key, uint32_t up_to);
    void window(const std::string& key, std::vector<uint32_t> seqs);
    bool window_open() const { return !win_.empty(); }
    void done_add(const std::string& key, const std::vector<ScrobDoneItem>& items);
    const std::deque<ScrobDoneItem>* done(const std::string& key);
    bool done_lost(const std::string& key);
    void done_ack(const std::string& key, uint32_t up_to, bool lost_said);
    void done_wipe();
    void reader(int64_t wall, bool timed);
    void set_comp(uint8_t c);
    uint8_t comp() const { return comp_; }
    int64_t reader_s() const { return reader_s_; }
    size_t clear_count(const std::string& key) const;

private:
    enum class Kind : uint8_t { None, Append, Find, Clear };
    struct Range {
        CardLine line;
        uint32_t n = 0;
    };
    struct Card {
        std::vector<Range> clear;
        bool owed = false, wait = false, hint = false, shrunk = false, below = false, touched = false, cut = false;
        bool found = false;
        uint32_t found_epoch = 0;
    };
    struct Backoff {
        int64_t at = -1, ms = kPlayLogRetryMs;
    };
    struct DoneLog {
        uint64_t id = 0;
        std::string key;
        std::deque<ScrobDoneItem> items;
        bool lost = false;
    };
    struct Result {
        std::atomic<int> state{0};
        CardDone done;
        CardFound found;
        CardCut cut;
    };
    void finish(int64_t now, const CardState& st);
    void finish_append(int64_t now, const CardState& st, bool ok);
    void finish_find(int64_t now, bool ok);
    void finish_cut(int64_t now, const CardState& st, bool ok);
    void edge(const CardState& st);
    void mode(const CardState& st);
    void owe(const std::string& key);
    void save();
    void launch(int64_t now, const CardState& st, Kind k, std::function<void()> fn);
    bool start_find(int64_t now, const CardState& st);
    bool start_cut(int64_t now, const CardState& st);
    void start_append(int64_t now, const CardState& st);
    void fail(Backoff& b, int64_t now, const char* what);
    bool waits(const std::string& key) const;
    void clear_add(const std::string& key, const CardLine& l);
    void trim_clears();
    DoneLog* done_log(const std::string& key);
    void done_prune();
    void lose(const std::string& key);

    Persist* persist_ = nullptr;
    PlayLog store_;
    std::string root_, client_, key_;
    std::map<std::string, CardMark> marks_;
    std::map<std::string, Card> cards_;
    CardAppend append_;
    CardFind find_;
    CardClear clear_;
    std::shared_ptr<Result> res_;
    std::vector<uint32_t> batch_, batch_acked_, want_, want_cut_;
    std::string batch_key_;
    Kind kind_ = Kind::None;
    uint64_t job_ = 0;
    int64_t retry_at_ = -1, retry_ms_ = kPlayLogRetryMs;
    Backoff find_back_, cut_back_;
    bool failing_ = false, ro_ = false, ready_ = false, waiting_ = false, mtp_ = false, fresh_ = false;
    bool record_ = false, moded_ = false, kick_ = false, job_mtp_ = false, job_hint_ = false, job_touched_ = false;
    uint32_t ro_mount_ = 0, mounts_ = 0, epoch_ = 1, job_epoch_ = 0, mtp_edges_ = 0, mtp_logs_ = 0, order_ = 0;
    uint8_t comp_ = 0;
    int64_t reader_s_ = 0, hold_at_ = -1;
    std::map<std::string, uint32_t> missed_;
    std::set<std::string> told_;
    std::string win_key_;
    std::vector<uint32_t> win_;
    std::vector<DoneLog> done_;
};

}
