#pragma once
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "playlog.h"

namespace fd {

class Persist;

constexpr const char* kCardLogFile = "cardlog.bin";
constexpr const char* kCardNone = "none";
constexpr uint32_t kCardLogMissMounts = 20;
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

struct ScrobDoneItem {
    uint32_t seq = 0;
    int64_t start_s = 0;
    std::string artist, title;
    uint8_t sent_to = 0;
};

std::vector<uint8_t> card_marks_bytes(const std::map<std::string, CardMark>& m);
std::map<std::string, CardMark> card_marks(const std::vector<uint8_t>& b);

struct CardState {
    bool timed = false, phone = false;
    std::string key;
    uint32_t mounts = 0;
    int64_t wall = 0;
};

class CardLog {
public:
    CardLog();
    void attach(Persist* p, const std::string& data_path);
    void load();
    PlayLog& store() { return store_; }
    const PlayLog& store() const { return store_; }
    void add(PlayEntry e);
    void tick(int64_t now, const CardState& st);
    int64_t due(int64_t now) const { return store_.due(now); }

    bool exposed(const PlayEntry& e) const { return e.placed; }
    uint64_t sub_id(const std::string& key) const;
    bool sub_key(uint64_t id, const std::string& adopted, std::string& key) const;
    uint32_t newest(const std::string& key) const;
    uint32_t held(const std::string& key) const;
    void serve(const std::string& key, uint32_t after, const std::function<bool(const PlayEntry&)>& fn) const;
    void bind(const std::string& key);
    bool bound() const { return store_.landed() >= bind_gen_; }
    bool none_first() const { return (window_open() && win_key_ == kCardNone) || newest(kCardNone); }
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
    struct Range {
        CardLine line;
        uint32_t n = 0;
    };
    struct Card {
        std::vector<Range> clear;
    };
    struct DoneLog {
        uint64_t id = 0;
        std::string key;
        std::deque<ScrobDoneItem> items;
        bool lost = false;
    };
    void edge(const CardState& st);
    void mode(const CardState& st);
    void save();
    void clear_add(const std::string& key, const CardLine& l);
    void trim_clears();
    DoneLog* done_log(const std::string& key);
    void done_prune();
    void lose(const std::string& key);

    PlayLog store_;
    std::vector<uint8_t> marks_;
    std::map<std::string, Card> cards_;
    bool fresh_ = false;
    uint32_t mounts_ = 0, order_ = 0, bind_gen_ = 0, bind_from_ = 0;
    uint8_t comp_ = 0;
    int64_t reader_s_ = 0;
    std::map<std::string, uint32_t> missed_;
    std::set<std::string> told_;
    std::string win_key_;
    std::vector<uint32_t> win_;
    std::vector<DoneLog> done_;
};

}
