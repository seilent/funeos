#pragma once
#include <cstdint>
#include <deque>
#include <string>
#include <utility>
#include <vector>

#include "playlog.h"

namespace fd {

constexpr const char* kSvcBootId = "/proc/sys/kernel/random/boot_id";
constexpr size_t kSvcPlayTokens = 8;
constexpr size_t kSvcPlayMarks = 64;
constexpr int64_t kSvcPlayEndMs = 2000;

uint64_t svc_boot_hash(const std::string& path = kSvcBootId);
std::string svc_play_id(uint64_t boot, uint32_t seq);

struct SvcPlayRow {
    std::string id, context;
    uint64_t key = 0;
};

struct SvcPlayMark {
    int64_t boot_ms = 0;
    uint32_t ms = 0;
    bool start = false;
};

struct SvcPlay {
    std::string id, play, context, report;
    uint64_t key = 0;
    int64_t start_boot = 0, end_boot = 0;
    uint32_t start_ms = 0, end_ms = 0;
    std::vector<SvcPlayMark> marks;
};

class SvcPlays {
public:
    explicit SvcPlays(uint64_t boot = 0) : boot_(boot) {}

    void report(const std::string& id, uint32_t stream, const std::string& report);
    void edge(const PlayEdge& e, const SvcPlayRow* row);
    void sample(const PlaySample& s);
    void close(int64_t boot_ms);
    bool open() const { return open_; }
    uint32_t key() const { return key_; }
    std::vector<SvcPlay> take() { return std::exchange(done_, {}); }

private:
    struct Token {
        std::string id, report;
        uint32_t stream = 0;
    };
    std::string token(const std::string& id, uint32_t stream) const;
    void start(const PlayEdge& e, const SvcPlayRow& row);
    void finish(int64_t boot_ms, bool ended);
    void stop(int64_t boot_ms, int64_t pos_ms);

    uint64_t boot_;
    std::deque<Token> tokens_;
    bool open_ = false, playing_ = false, last_playing_ = false;
    uint32_t key_ = 0, stream_ = 0, seq_ = 0;
    int64_t pos_ = 0, dur_ = 0;
    SvcPlay cur_;
    std::vector<SvcPlay> done_;
};

}
