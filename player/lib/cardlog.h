#pragma once
#include <atomic>
#include <cstdint>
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

struct CardMark {
    uint64_t size = 0;
};

struct CardDone {
    bool ok = false;
    int err = 0;
    CardMark mark;
};

std::string scrobbler_header(const std::string& client);
std::string scrobbler_line(const PlayEntry& e);
CardDone card_append(const std::string& path, const std::string& header, const std::string& lines, const CardMark* rec);
std::vector<uint8_t> card_marks_bytes(const std::map<std::string, CardMark>& m);
std::map<std::string, CardMark> card_marks(const std::vector<uint8_t>& b);

using CardAppend = std::function<CardDone(const std::string&, const std::string&, const std::string&, const CardMark*)>;

struct CardState {
    bool ready = false;
    std::string key;
    uint32_t mounts = 0;
};

class CardLog {
public:
    CardLog();
    void attach(Persist* p, const std::string& data_path, const std::string& root, const std::string& client);
    void load();
    void set_append(CardAppend f) { append_ = std::move(f); }
    PlayLog& store() { return store_; }
    const PlayLog& store() const { return store_; }
    void add(PlayEntry e);
    void tick(int64_t now, const CardState& st);
    int64_t due(int64_t now) const;
    const std::map<std::string, CardMark>& marks() const { return marks_; }
    bool writing() const { return job_ != 0; }

private:
    struct Result {
        std::atomic<int> state{0};
        CardDone done;
    };
    void finish(int64_t now, const CardState& st);
    void edge(const CardState& st);

    Persist* persist_ = nullptr;
    PlayLog store_;
    std::string root_, client_;
    std::map<std::string, CardMark> marks_;
    CardAppend append_;
    std::shared_ptr<Result> res_;
    std::vector<uint32_t> batch_;
    std::string batch_key_;
    uint64_t job_ = 0;
    int64_t retry_at_ = -1, retry_ms_ = kPlayLogRetryMs;
    bool failing_ = false, ro_ = false, ready_ = false, waiting_ = false;
    uint32_t ro_mount_ = 0, mounts_ = 0;
    std::map<std::string, uint32_t> missed_;
    std::set<std::string> told_;
};

}
