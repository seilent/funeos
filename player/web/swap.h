#pragma once
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "../lib/chglog.h"

namespace fd {

constexpr size_t kSwapPairs = 64, kSwapBytes = 65536;

enum class SwapKind : uint8_t { Song = 1, Names, Gone };
enum class SwapState : uint8_t { Unknown, None, Running, Settling, Open, Placed };

struct SwapItem {
    LogPair pair;
    std::string mid, with;
    uint32_t seq = 0;
    uint64_t size = 0, hlc = 0, origin = 0;
    int64_t mtime = 0;
    bool own = false, there = false;
};

struct SwapRecord {
    SwapKind kind = SwapKind::Song;
    uint64_t storage = 0;
    std::vector<SwapItem> items;
};

std::vector<uint8_t> swap_bytes(const SwapRecord& r);
bool swap_parse(const std::vector<uint8_t>& b, SwapRecord& r);
bool swap_same_time(int64_t a, int64_t b, bool vfat);

class CardSwap {
public:
    explicit CardSwap(ChgLog& log) : log_(log) {}
    CardSwap(const CardSwap&) = delete;
    CardSwap& operator=(const CardSwap&) = delete;

    SwapState state() const { return state_.load(); }
    bool open() const { return state() != SwapState::None; }
    void mounted();
    void set(SwapState s);
    bool settling();
    bool ready() const;
    void rest(const std::string& top, const std::function<bool()>& stop);

    int look(const std::string& top, SwapRecord& r);
    std::string write(const std::string& top, SwapRecord r);
    bool clear(const std::string& top, bool relist);
    void bad(const std::string& top);

    bool enter(const SwapItem& i, int64_t mtime) { return stored(i, mtime) && log_.put_now(storage()); }
    int entries();
    void placed(SwapRecord r, bool relist);
    bool take_dropped() { return dropped_.exchange(false); }
    const SwapRecord& record() const { return rec_; }
    bool relist() const { return relist_; }
    void moved(const std::vector<std::string>& paths);
    std::vector<std::string> take_moved();
    ChgLog& log() const { return log_; }
    void set_storage(std::function<uint64_t()> f) { storage_ = std::move(f); }
    uint64_t storage() const { return storage_ ? storage_() : 0; }

    void note(const std::string& name, const std::string& error);
    std::pair<std::string, std::string> stuck() const;

private:
    bool stored(const SwapItem& i, int64_t mtime);

    ChgLog& log_;
    std::function<uint64_t()> storage_;
    std::atomic<SwapState> state_{SwapState::Unknown};
    std::atomic<uint32_t> turn_{0};
    std::atomic<bool> dropped_{false};
    uint32_t rec_turn_ = 0;
    uint64_t rec_storage_ = 0;
    mutable std::mutex mu_;
    std::condition_variable cv_;
    SwapRecord rec_;
    LogWalk walk_;
    bool relist_ = false;
    std::string stuck_name_, stuck_error_;
    std::vector<std::string> moved_;
};

}
