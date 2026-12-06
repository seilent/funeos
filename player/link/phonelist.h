#pragma once
#include <algorithm>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "session.h"

namespace fd {

constexpr int kStreamWindow = 8;
constexpr uint32_t kPhoneMaxRate = 48000;
constexpr uint8_t kPhoneMaxBits = 16;
constexpr uint64_t kPhoneFileMax = 1ull << 40;
constexpr const char* kPhoneMime[] = {"audio/flac", "audio/mpeg", "audio/mp4", "audio/ogg", "audio/opus", "audio/wav"};

struct PhoneItem {
    uint64_t file = 0, rev = 0, size = 0;
    std::string mime, title, album, album_artist, art;
    std::vector<std::string> artists;
    uint32_t duration_ms = 0, rate = 0;
    uint16_t track_no = 0, disc_no = 0;
    uint8_t bits = 0;
};

class PhoneStage {
public:
    uint8_t page(const LinkBody& b, int64_t now);
    bool complete() const { return total_ > 0 && items_.size() == total_; }
    uint32_t list() const { return list_; }
    const std::vector<PhoneItem>& items() const { return items_; }
    int64_t until() const { return total_ ? last_ + proto::phoneListMs : -1; }
    void expire(int64_t now);
    void clear();

private:
    uint32_t list_ = 0, total_ = 0;
    int64_t last_ = 0;
    std::vector<PhoneItem> items_;
};

class LinkPull {
public:
    using Sink = std::function<void(uint64_t, const std::string&)>;

    void set_sink(Sink s) { sink_ = std::move(s); }
    void start(LinkSession& s, const PhoneItem& item, int window, int64_t now);
    void stop(LinkSession* s, int64_t now);
    void reply(LinkSession& s, const LinkRead& r, int64_t now);
    void fill(LinkSession& s, int64_t now);
    void tick(int64_t now);
    void loop_us(int64_t us)
    {
        loop_us_ += us;
        loop_max_ = std::max(loop_max_, us);
    }
    int64_t next_at() const;
    bool running() const { return on_; }
    bool done() const { return done_; }
    uint64_t file() const { return item_.file; }
    size_t peak_open() const { return peak_; }
    size_t short_fills() const { return short_; }
    uint64_t landed() const { return landed_; }
    uint64_t late() const { return late_; }
    uint64_t cancelled() const { return cancelled_; }
    int window() const { return window_; }
    int64_t cancel_ms() const { return cancel_ms_; }
    int64_t drain_ms() const { return drain_ms_; }
    uint32_t timeouts() const { return timeouts_; }

private:
    struct Want {
        uint64_t offset;
        uint32_t len;
        int64_t at;
        int tries;
    };

    void land(uint64_t n, int64_t now);
    void report(int64_t now);
    void finish(LinkSession* s, const char* why, int64_t now);

    PhoneItem item_;
    Sink sink_;
    bool on_ = false, done_ = false;
    int window_ = kStreamWindow;
    uint64_t next_ = 0, got_ = 0, landed_ = 0, late_ = 0, cancelled_ = 0, sec_bytes_ = 0, ten_bytes_ = 0;
    std::vector<std::pair<uint16_t, Want>> open_;
    std::vector<Want> retry_;
    std::vector<int64_t> lat_;
    size_t peak_ = 0, short_ = 0;
    int64_t start_ = 0, sec_at_ = 0, ten_at_ = 0, cancel_at_ = -1, cancel_ms_ = -1, drain_ms_ = -1, head_ms_ = -1,
            loop_us_ = 0, loop_max_ = 0;
    size_t cancel_left_ = 0;
    uint32_t replies_ = 0, timeouts_ = 0;
};

}
