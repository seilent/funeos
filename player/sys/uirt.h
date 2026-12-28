#pragma once
#include <atomic>
#include <csignal>
#include <cstdint>
#include <functional>
#include <string>
#include <thread>
#include <time.h>

namespace fd {

constexpr int kUiRtLevel = 1;
constexpr int kPresentRtLevel = 2;
constexpr int64_t kUiPassNs = 100000000;
constexpr int64_t kUiChainNs = 500000000;
constexpr int64_t kUiRaiseNs = 200000;
constexpr int64_t kUiResMaxNs = 1000;
constexpr int64_t kUiShareOnNs = 780000000;
constexpr int64_t kUiShareOffNs = 630000000;
constexpr int64_t kUiRtSoftUs = 990000;
constexpr int64_t kUiRtHardUs = 1000000;
constexpr int64_t kUiPassLineNs = 30000000;
constexpr int64_t kUiTripAgainNs = 5000000000;
constexpr int64_t kUiTripHoldNs = 1000000000;
constexpr uint64_t kUiTripPasses = 3;
constexpr int64_t kUiStartOpenNs = 1000000000;
constexpr int64_t kUiStartHeldNs = 5000000000;
constexpr int64_t kUiRestoreNs = 10000000000;
constexpr int64_t kUiRtLineNs = 10000000000;
constexpr int64_t kUiSpinNs = 300000000;
constexpr int kUiTimerTag = 0x55495254;

constexpr int kUiWho = 0;
constexpr int kPresentWho = 1;
constexpr int kTimerMake = 0;
constexpr int kTimerArm = 1;
constexpr int kTimerArmed = 2;
constexpr uint8_t kUiStartQueued = 1;
constexpr uint8_t kUiStartTaken = 2;

struct UiRtSeam {
    int (*set)(void* ctx, int who, int policy, int level) = nullptr;
    int (*get)(void* ctx, int who) = nullptr;
    int64_t (*cpu)(void* ctx, int who) = nullptr;
    long (*switches)(void* ctx) = nullptr;
    int (*sleep)(void* ctx, int64_t ns) = nullptr;
    int64_t (*res)(void* ctx) = nullptr;
    int (*handler)(void* ctx) = nullptr;
    int (*timer)(void* ctx, int op, int64_t ns) = nullptr;
    int (*limit)(void* ctx, int64_t soft_us, int64_t hard_us) = nullptr;
    int (*limits)(void* ctx, int64_t* soft_us, int64_t* hard_us) = nullptr;
    void* ctx = nullptr;
};

struct UiRtPresent {
    int (*set)(void* p, int policy, int level) = nullptr;
    int (*get)(void* p) = nullptr;
    bool (*clock)(void* p, clockid_t* c) = nullptr;
    void* p = nullptr;
};

struct UiRtOpen {
    std::string run;
    const char* off = nullptr;
    UiRtPresent present;
    const UiRtSeam* seam = nullptr;
    std::function<std::string()> phase;
};

struct UiRtIn {
    int64_t now = 0;
    bool started = false, screen = false, output_rt = true, live = false, a2dp = false, floor = false;
    bool restart = false, restore = false, starting = false, heavy = false, slides = false;
    uint8_t start = 0;
    uint32_t building = 0, starts = 0, ring_ms = 0, frames = 0;
    int32_t full_ms = -1;
    int64_t engine_cpu = 0;
};

class UiRt {
public:
    struct Real {
        int tid = 0;
        UiRtPresent present;
        timer_t timer{};
        bool made = false;
    };

    UiRt() = default;
    UiRt(const UiRt&) = delete;
    UiRt& operator=(const UiRt&) = delete;
    ~UiRt();

    void open(const UiRtOpen& o);
    bool on() const { return on_ && !dead_; }
    bool fifo() const { return fifo_; }
    int64_t share_ms() const { return on() && !share_err_ ? share_ns_ / 1000000 : -1; }
    const std::atomic<bool>* ui_flag() const { return &ui_live_; }
    void decide(const UiRtIn& in);
    void wait_in(int64_t now);
    void wait_out();
    void hup(bool spin) { spin_ = on() && spin; }
    void give();
    void beat(int64_t now);
    void stop();
    static void on_xcpu(int sig, siginfo_t* si, void* uc);
    static UiRtSeam real_seam(Real* r);

private:
    static constexpr int kPts = 17;
    static constexpr int64_t kPtNs = 64000000;
    static constexpr int kHoldNone = 0, kHoldOther = 1, kHoldFloor = 2, kHoldShare = 3, kHoldRebuild = 4;
    struct Pt {
        int64_t t, acc;
    };

    void xcpu(const siginfo_t* si);
    void mark() const;
    void unmark();
    bool setup();
    bool read_back();
    void raise();
    void drop(const char* why);
    void ui_set(bool up)
    {
        ui_up_ = up;
        ui_live_.store(up, std::memory_order_relaxed);
    }
    void off(const char* what, int err);
    void take(int64_t now);
    void terms(const UiRtIn& in);
    void restores(const UiRtIn& in);
    void spans(const UiRtIn& in);
    void account(const UiRtIn& in);
    void fold();
    int64_t share(int64_t now) const;
    int hold(const UiRtIn& in, char* b, size_t n) const;
    int64_t cpu(int who) const;
    int set(int who, int policy, int level);
    void top_source();

    UiRtSeam seam_;
    Real real_;
    std::function<std::string()> phase_;
    std::string run_;
    bool on_ = false, dead_ = false, present_ = false, ready_ = false, checked_ = false, timer_ = false;
    bool fifo_ = false, in_fifo_ = false, ui_up_ = false, present_up_ = false, need_sleep_ = false, spin_ = false;
    int tid_ = 0;
    volatile sig_atomic_t flag_ = 0, stuck_ = 0;
    std::atomic<uint32_t> trips_{0}, softs_{0}, fails_{0}, drop_us_{0};
    std::atomic<int> fail_err_{0};
    std::atomic<bool> marked_{false}, ui_live_{false};
    static_assert(std::atomic<bool>::is_always_lock_free);
    uint32_t trips_seen_ = 0, softs_seen_ = 0, fails_seen_ = 0;
    char path_[256] = {}, tmp_[256] = {};
    const char* src_ = "none";
    int64_t mirror_ = 0, mark_ = 0, pass0_ = 0;
    long sw_ = 0;
    uint64_t pass_no_ = 0, skip_pass_ = 0;
    int64_t hold_until_ = 0, last_trip_ = 0, now_ = 0, prev_ = 0;
    bool tripped_ = false, framing_ = false, gave_ = false, rebuilt_ = false;
    int64_t acc_ = 0, eng_last_ = 0, ui_last_ = 0, p_last_ = 0, share_ns_ = 0;
    bool eng_seen_ = false, share_hold_ = false;
    int share_err_ = 0;
    Pt pts_[kPts] = {};
    int npts_ = 0, at_ = 0;
    bool term_ = false, start_on_ = false;
    int64_t drain_at_ = -1;
    int term_said_ = 0;
    int64_t term_from_ = 0, term_ms_ = -1;
    int64_t push_from_ = -1, gate_ms_[3] = {-1, -1, -1};
    int restore_ = 0;
    int64_t restore_from_ = 0, restart_from_ = 0;
    bool restart_on_ = false, restart_said_ = false;
    int32_t term_full_ = -1;
    uint32_t build_seen_ = 0, starts_seen_ = 0;
    bool floor_on_ = false;
    int64_t floor_from_ = 0, floor_ms_ = -1;
    uint32_t floor_low_ = 0, floor_low_ms_ = 0;
    int64_t line_at_ = 0, fifo_win_ = 0, floor_win_ = 0, sum_max_ = 0;
    uint32_t raises_ = 0, failed_ = 0, trips_win_ = 0, floors_ = 0, shares_ = 0, rebuilds_ = 0, starts_ = 0;
};

struct NoUiRt {
    void open(const UiRtOpen&) {}
    bool on() const { return false; }
    bool fifo() const { return false; }
    int64_t share_ms() const { return -1; }
    const std::atomic<bool>* ui_flag() const { return nullptr; }
    void decide(const UiRtIn&) {}
    void wait_in(int64_t) {}
    void wait_out() {}
    void hup(bool) {}
    void give() {}
    void beat(int64_t) {}
    void stop() {}
};

class CfsCanary {
public:
    static constexpr int kBuckets = 256;
    static constexpr int kSlots = 16;

    CfsCanary() = default;
    CfsCanary(const CfsCanary&) = delete;
    CfsCanary& operator=(const CfsCanary&) = delete;
    ~CfsCanary() { stop(); }

    bool start();
    void stop();
    void late(int64_t ns);
    uint32_t wakes() const;
    std::string line(int slot) const;
    static void window(void* self, int slot, int edge);

private:
    struct Win {
        uint32_t n = 0, p95 = 0, max = 0;
    };

    void run();

    std::atomic<uint32_t> b_[kBuckets] = {};
    uint32_t snap_[kBuckets] = {};
    Win win_[kSlots];
    int tfd_ = -1, efd_ = -1;
    std::thread th_;
};

}
