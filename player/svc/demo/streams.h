#pragma once
#include <atomic>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "../ipc.h"
#include "demo.h"

namespace fd {

constexpr uint32_t kDemoRate = 44100;
constexpr uint32_t kDemoBlock = 4096;
constexpr uint32_t kDemoAdtsDelay = 2048;
constexpr uint32_t kDemoAu = 1024;
constexpr uint32_t kDemoMark = 64u << 10;
constexpr uint64_t kDemoHold = 176u << 10;
constexpr int64_t kDemoHoldMs = 12000;

enum class DemoFormat : uint8_t { Flac, Wav, Adts };

struct DemoTrack {
    DemoFormat format = DemoFormat::Flac;
    uint32_t seconds = 0;
    uint8_t track = 0;
    uint32_t rate = kDemoRate;
    uint8_t bits = 16;
    bool full = false;
    uint64_t frames() const { return (uint64_t)seconds * rate; }
};

uint8_t demo_format(DemoFormat f);
uint64_t demo_key(DemoFormat f, uint32_t seconds, uint8_t track = 0, uint32_t rate = kDemoRate, uint8_t bits = 16);
bool demo_track(uint64_t key, DemoTrack& out);
int16_t demo_sample(uint64_t frame, int ch, uint8_t track);
int32_t demo_value(const DemoTrack& t, uint64_t frame, int ch);

class DemoBytes {
public:
    DemoBytes(const DemoTrack& t, uint64_t start, bool total = true);
    uint64_t start() const { return start_; }
    uint64_t size() const { return size_; }
    size_t read(uint64_t off, uint8_t* dst, size_t n);

private:
    size_t frame_bytes(uint64_t block) const;
    void build(uint64_t block);

    DemoTrack t_;
    uint64_t start_ = 0, size_ = 0, blocks_ = 0;
    std::vector<uint8_t> head_;
    uint64_t at_block_ = 0, at_off_ = 0;
    std::vector<uint8_t> frame_;
    uint64_t frame_block_ = UINT64_MAX;
};

enum class DemoFault : uint8_t { None, OffHi, PastLimit, OldGen, Change, SeekFail, BadTail };

struct DemoCredit {
    uint32_t stream = 0, gen = 0;
    uint64_t limit = 0;
    std::string path;
};

struct DemoSeek {
    uint32_t stream = 0, gen = 0, ms = 0;
    std::string path;
};

struct DemoAsk {
    uint32_t stream = 0;
    bool open = false;
    int role = -1;
    uint64_t resume = 0;
    int64_t segment = -1;
    uint64_t segment_at = 0;
    std::string path, report;
};

class DemoServer {
public:
    explicit DemoServer(int fd) : fd_(fd) {}
    void set_identity(const std::string& v) { ident_ = v; }
    void set_id(const std::string& v) { id_ = v; }
    void set_drip(bool on) { drip_ = on; }
    void set_hold(bool on) { hold_ = on; }
    void set_sized(bool on) { sized_ = on; }
    void set_lengths(bool on) { lengths_ = on; }
    void set_fault(DemoFault f) { fault_ = f; }
    void set_changes(bool on) { changes_ = on; }
    void set_cross(bool on) { cross_ = on; }
    void set_timed(bool on) { timed_ = on; }
    void set_starve(bool on) { starve_ = on; }
    void set_marks(bool on) { marks_ = on; }
    void set_reports(bool on) { reports_ = on; }
    void set_lost(uint64_t key, uint64_t frames)
    {
        lost_key_ = key;
        lost_ = frames;
    }
    void set_log(bool on) { log_ = on; }
    void set_change(uint64_t key, const DemoTrack& to, uint64_t after = UINT64_MAX)
    {
        fault_ = DemoFault::Change;
        change_key_ = key;
        change_to_ = to;
        change_after_ = after;
    }
    void serve(uint64_t key, const DemoTrack& to) { served_[key] = to; }
    void change_now() { kick_ = true; }
    uint32_t fired() const { return fired_.load(); }
    void handle(const SvcMessage& m);
    bool pump(int64_t now_ms);
    bool pending() const { return !out_.empty(); }
    bool flush();
    uint64_t sent() const { return sent_total_; }
    size_t streams() const { return streams_.size(); }
    const std::vector<DemoCredit>& credits() const { return credits_; }
    const std::vector<DemoSeek>& seeks() const { return seeks_; }
    const std::vector<DemoAsk>& asks() const { return asks_; }

private:
    struct Stream {
        uint32_t gen = 0;
        uint64_t key = 0;
        DemoTrack t;
        std::unique_ptr<DemoBytes> bytes;
        uint64_t sent = 0, limit = 0;
        int64_t held = 0;
        bool done = false, old_sent = false, changed = false;
    };

    void put(uint8_t type, const LinkWriter& w);
    void end(uint32_t stream, uint32_t gen, uint8_t status, const char* reason = nullptr);
    void note(const SvcMessage& m, bool open);
    std::string identity(uint64_t key) const;

    int fd_;
    std::string ident_ = "1";
    std::string id_ = kSvcDemoId;
    bool drip_ = false, sized_ = true, changes_ = false, cross_ = false, timed_ = true, starve_ = false, lengths_ = true;
    bool marks_ = false, log_ = false, reports_ = false, hold_ = false;
    uint32_t report_seq_ = 0;
    uint64_t lost_key_ = 0, lost_ = 0;
    DemoFault fault_ = DemoFault::None;
    uint64_t change_key_ = 0, change_after_ = UINT64_MAX;
    DemoTrack change_to_;
    std::atomic<bool> kick_{false};
    std::atomic<uint32_t> fired_{0};
    std::map<uint64_t, DemoTrack> served_;
    uint32_t gens_ = 0;
    std::map<uint32_t, Stream> streams_;
    std::map<uint32_t, std::string> paths_;
    std::vector<DemoCredit> credits_;
    std::vector<DemoSeek> seeks_;
    std::vector<DemoAsk> asks_;
    std::vector<std::vector<uint8_t>> out_;
    int64_t drip_at_ = 0;
    uint64_t sent_total_ = 0;
};

}
