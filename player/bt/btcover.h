#pragma once
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "../lib/art.h"
#include "core.h"

namespace fd {

constexpr uint16_t kBtCoverPsm = 0x1021;
constexpr size_t kBtCoverChunk = 2048;
constexpr size_t kBtCoverMax = 64 * 1024;
constexpr int kBtCoverPx = 200;
constexpr size_t kBtCoverKept = 3;
constexpr int64_t kBtCoverRetryMs = 1000;
constexpr int64_t kBtCoverSoonMs = 5000;
constexpr int kBtCoverTries = 5;

struct BtCoverEntry {
    uint64_t key = 0;
    std::string handle;
    std::shared_ptr<const std::vector<uint8_t>> jpg;
    int side = 0;
};

struct BtCoverRow {
    uint64_t key = 0;
    bool ready = false;
    GetJob job;
};

class BtCover {
public:
    BtCover();
    ~BtCover() { stop(); }
    bool start();
    void stop();
    int event_fd() const;
    void set_model(const BtModel& m, ArtService& art);
    void set_sink(const std::string& address);
    void events();
    void art_event() { due_ = true; }
    bool due(uint32_t track, uint32_t next, int64_t now);
    void ask(const BtCoverRow& cur, const BtCoverRow* next, ArtService& art, int64_t now);
    void got(GetDone& d, int64_t now);
    const std::string& shown() const { return shown_; }
    int64_t next_at(int64_t now) const { return !session_ ? -1 : due_ ? now : retry_at_ > now ? retry_at_ : -1; }

    struct State;

private:
    struct Want {
        uint64_t key = 0;
        uint32_t id = 0;
        int tries = 0;
        int64_t retry_at = 0;
        bool none = false, missed = false;
    };
    std::string handle(uint64_t key) const;
    void publish();

    std::shared_ptr<State> s_;
    std::thread th_;
    bool on_ = false, session_ = false, due_ = true;
    std::string sink_, shown_;
    std::vector<std::string> bonds_, avrcp_;
    std::deque<BtCoverEntry> kept_;
    std::deque<Want> wants_;
    uint32_t seq_ = 0, ids_ = 0, track_ = UINT32_MAX, next_track_ = UINT32_MAX;
    uint64_t cur_ = 0, next_ = 0;
    int64_t retry_at_ = -1;
};

}
