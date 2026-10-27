#pragma once
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "../ipc.h"

namespace fd {

constexpr uint32_t kDemoRate = 44100;
constexpr uint32_t kDemoBlock = 4096;
constexpr uint32_t kDemoAdtsDelay = 2048;
constexpr uint32_t kDemoAu = 1024;

enum class DemoFormat : uint8_t { Flac, Wav, Adts };

struct DemoTrack {
    DemoFormat format = DemoFormat::Flac;
    uint32_t seconds = 0;
    uint8_t track = 0;
    uint32_t rate = kDemoRate;
    uint64_t frames() const { return (uint64_t)seconds * rate; }
};

uint8_t demo_format(DemoFormat f);
uint64_t demo_key(DemoFormat f, uint32_t seconds, uint8_t track = 0);
bool demo_track(uint64_t key, DemoTrack& out);
int16_t demo_sample(uint64_t frame, int ch, uint8_t track);

class DemoBytes {
public:
    DemoBytes(const DemoTrack& t, uint64_t start);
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

enum class DemoFault : uint8_t { None, OffHi, PastLimit, OldGen };

struct DemoCredit {
    uint32_t stream = 0, gen = 0;
    uint64_t limit = 0;
    std::string path;
};

class DemoServer {
public:
    explicit DemoServer(int fd) : fd_(fd) {}
    void set_identity(const std::string& v) { ident_ = v; }
    void set_drip(bool on) { drip_ = on; }
    void set_sized(bool on) { sized_ = on; }
    void set_fault(DemoFault f) { fault_ = f; }
    void handle(const SvcMessage& m);
    bool pump(int64_t now_ms);
    bool pending() const { return !out_.empty(); }
    bool flush();
    uint64_t sent() const { return sent_total_; }
    size_t streams() const { return streams_.size(); }
    const std::vector<DemoCredit>& credits() const { return credits_; }

private:
    struct Stream {
        uint32_t gen = 0;
        uint64_t key = 0;
        DemoTrack t;
        std::unique_ptr<DemoBytes> bytes;
        uint64_t sent = 0, limit = 0;
        bool done = false, old_sent = false;
    };

    void put(uint8_t type, const LinkWriter& w);
    std::string identity(uint64_t key) const;

    int fd_;
    std::string ident_ = "1";
    bool drip_ = false, sized_ = true;
    DemoFault fault_ = DemoFault::None;
    uint32_t gens_ = 0;
    std::map<uint32_t, Stream> streams_;
    std::map<uint32_t, std::string> paths_;
    std::vector<DemoCredit> credits_;
    std::vector<std::vector<uint8_t>> out_;
    int64_t drip_at_ = 0;
    uint64_t sent_total_ = 0;
};

}
