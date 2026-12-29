#pragma once
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <sys/types.h>
#include <thread>
#include <vector>

#include "cards.h"
#include "chglog.h"
#include "util.h"

namespace fd {

class Library;
class NetClock;
class Persist;

constexpr const char* kIdentDir = "ident";
constexpr const char* kUnitFile = "unit";
constexpr const char* kUnitLog = "unit.";
constexpr const char* kCardIdName = "cardid";
constexpr const char* kCardIdBad = "cardid.bad";
constexpr uint64_t kHlcMaxMs = 1ull << 47;
constexpr uint64_t kHlcMax = kHlcMaxMs << 16 | 0xffff;
constexpr uint64_t kCeilingMs = 60000, kAheadDayMs = 86400000;
constexpr uint8_t kClockStep = 254;
constexpr size_t kEpochs = 4;

struct Stamp {
    uint64_t hlc = 0, origin = 0;
};

struct StampIn {
    int64_t ms = -1;
    uint8_t clock = kClockStep;
};

struct CardPlan {
    CardPin pin;
    bool write = false, aside = false;
    std::vector<uint8_t> bytes;
};

std::string cid_form(const std::string& cid);
uint64_t volume_id(const CardId& c);
uint64_t birth_cid(const std::string& form);

class Ident {
public:
    ~Ident();
    void wire(Library& lib, Persist& p, const std::string& data_dir, const NetClock* clock);
    void area(const std::string& root, const std::string& dir);
    uint64_t area_id() const;
    bool load(const std::string& path);
    bool make();
    uint64_t unit() const;
    uint64_t ceiling() const;
    uint64_t hlc() const;
    bool stamp(Stamp& out, uint8_t* clock = nullptr);
    bool see(const Stamp& s);
    bool start_over();
    bool plausible(uint64_t hlc) const;
    int64_t now_ms() const;
    StampIn reading() const { return read_input(); }
    bool epoch(uint64_t& v);
    void clash();
    ChgLog& log() { return log_; }
    CardPlan plan(const std::string& root, const CardId& c) const;
    uint64_t pin(Persist& p, const std::string& root, const CardPlan& plan, std::function<void(CardIdState)> done);

    std::function<StampIn()> input;
    std::function<bool(uint64_t&)> random;
    std::function<bool(const std::string&, const std::vector<uint8_t>&, mode_t, WriteForm)> write;

private:
    StampIn read_input() const;
    bool put(const std::string& path, const std::vector<uint8_t>& b, mode_t mode,
             WriteForm form = WriteForm::Replace) const;
    bool raise(uint64_t hlc);
    CardIdState put_card(const std::string& dir, const CardPlan& plan) const;
    void run(bool had);
    void area_open();

    mutable std::mutex mu_;
    std::condition_variable cv_;
    std::thread th_;
    Persist* persist_ = nullptr;
    int stop_ = -1;
    std::atomic<bool> stopping_{false};
    std::string path_, area_root_, area_dir_;
    uint64_t id_ = 0, hi_ = 0, ceiling_ = 0, old_ = 0;
    int64_t made_ = 0;
    bool said_ = false, renew_ = false;
    std::vector<uint64_t> epochs_;
    ChgLog log_{*this};
};

}
