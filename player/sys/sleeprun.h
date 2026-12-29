#pragma once
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <thread>

#include "../board/board.h"
#include "sleep.h"

namespace fd {

class SleepPorts {
public:
    virtual ~SleepPorts() {}
    virtual void save() = 0;
    virtual void hold(bool on) = 0;
    virtual bool sink_open() = 0;
    virtual bool rest_going() { return false; }
    virtual bool bt() = 0;
    virtual void bt_post(bool suspend, bool rest) = 0;
    virtual void heartbeat() = 0;
    virtual void rest() {}
    virtual void resumed() {}
    virtual bool input_pending() = 0;
    virtual bool woke_key() { return input_pending(); }
    virtual bool link_pending() { return false; }
    virtual int battery() = 0;
    virtual bool woke() { return false; }
    virtual bool lpa_ready() { return false; }
    virtual int64_t lpa_remaining_ms() { return -1; }
    virtual int64_t lpa_bound_ms() { return -1; }
    virtual std::string lpa_note() { return ""; }
    virtual bool dirty() { return true; }
    virtual void wifi_park(bool) {}
    virtual bool wifi_gone() { return true; }
    virtual bool settled() { return true; }
    virtual int park() { return -1; }
    virtual int let_go() { return -1; }
    virtual void take_back() {}
    virtual std::string holders() { return ""; }
#ifdef FD_PREFETCH
    virtual bool prefetching() { return false; }
#endif
};

using CountRead = std::function<bool(const std::string& path, std::string& out)>;
bool read_count(const std::string& path, std::string& out);

enum class SleepBlock : uint8_t {
    None,
    Board,
    Flag,
    PowerOff,
    Disabled,
    Start,
    ScreenOn,
    Wait,
    Playing,
    Phone,
    BtScope,
    LinkHold,
    Bluetooth,
    Link,
    Storage,
    Copy,
    Format,
    UsbAudio,
    Update,
    Cable,
    Wifi,
    Scan,
    Fade,
    Keyboard,
    Alarm,
    Check,
    Refill,
    Route,
    Loud,
    Display,
    Hot,
    Input
};

enum class SleepStage : uint8_t { Idle, Winding, Counting, Falling };
enum class SleepEnd : uint8_t { None, Aborted, Rtc, Other, Retry, Key, Jack, Refill, Bt, Bound };
enum class SleepMode : uint8_t { Idle, Play };

struct SleepWake {
    SleepEnd end = SleepEnd::None;
    int64_t slept_ms = 0;
    bool play = false, bt = false, key = false, ask = false, unread = false;
    int code = -1;
};

constexpr int64_t kSleepWindMs = 5000;
constexpr int64_t kSleepCountMs = 3000, kSleepCountIdleMs = 20000;
constexpr int64_t kSleepWindAutoMs = 30000, kSleepSettleMs = 20000, kSleepFallMs = 45000, kSleepGainMs = 2000;
constexpr int64_t kSleepBoundMarginS = 1, kSleepBackS = 15, kSleepRelockMs = 20000;
constexpr int kSleepFails = 3;
constexpr int64_t kSleepInputWaitMs = 2000;
constexpr int64_t kSleepRetryMs = 60000;
constexpr int64_t kSleepShortMs = 5000;
constexpr bool kSleepKeysPass = !board::kWakeIrqKey.empty() || board::kSleepAuto;
constexpr bool sleep_key_passes(SleepEnd end)
{
    return kSleepKeysPass && (end == SleepEnd::Other || (board::kSleepAuto && end == SleepEnd::Key));
}
#ifdef FD_PREFETCH
constexpr int64_t kSleepPrefetchMs = 10000;
#endif

class SleepRun {
public:
    SleepRun(Sleeper& s, SleepPorts& p, CountRead read = read_count);
    ~SleepRun();
    SleepRun(const SleepRun&) = delete;
    SleepRun& operator=(const SleepRun&) = delete;

    int event_fd() const { return efd_; }
    SleepStage stage() const { return stage_; }
    bool active() const { return stage_ != SleepStage::Idle; }
    bool disabled() const { return off_boot_ || off_screen_; }
    bool counting() const { return job_ && !job_->done.load(); }
    bool ready(int64_t now) const
    {
        return !(active() || disabled() || counting() || rest_out_ || now < retry_at_);
    }
    int fails() const { return fails_; }
    int64_t alarm() const { return alarm_; }
    int64_t refill() const { return refill_; }
    SleepMode mode() const { return mode_; }
    int64_t retry_at() const { return retry_at_; }
    void screen_on();
    void let_up();
    void rest(bool down, bool keep);
    bool woken() { return stage_ == SleepStage::Falling && gain() >= kSleepGainMs; }
    bool start(int64_t now, int64_t alarm_at, bool flag, SleepMode mode = SleepMode::Idle, bool ride = false);
    void bt_suspended(bool ok);
    SleepWake tick(int64_t now, SleepBlock gate);
    void stop();

private:
    struct Job {
        std::atomic<bool> done{false}, abort{false};
        bool ok = false;
        std::string value;
    };
    SleepWake abort(const char* stage, int err, bool fail);
    const char* moved(const char* stage);
    const char* mem_why(int err);
    SleepEnd woke_end(bool jack, int64_t j0);
    int set_alarm(int64_t now);
    SleepWake enter(int64_t now, const std::string& count);
    SleepWake fall(int64_t now, bool settled);
    SleepWake falling(int64_t now, SleepBlock gate);
    SleepWake risen(int64_t slept, int code = -1);
    int64_t gain() { return (s_.io().boot_ms() - s_.io().mono_ms()) - gain0_; }
    SleepWake prime(int64_t now);
    SleepWake enter_play(const std::string& count);
    bool jack_woke(int64_t before) { return before >= 0 && s_.jack_wakes() > before; }
    void count_job(int64_t now);
    void finish();
    void reap();
#ifdef FD_PREFETCH
    bool wait_prefetch(int64_t now);
    int64_t pf_from_ = -1;
    bool pf_done_ = false;
#endif

    Sleeper& s_;
    SleepPorts& p_;
    CountRead read_;
    int efd_ = -1;
    SleepStage stage_ = SleepStage::Idle;
    int64_t at_ = 0, alarm_at_ = -1, alarm_ = 0, user_ = 0, refill_ = 0, bound_ = 0, window_ = 0;
    int64_t back_ = 0, rose_at_ = -1;
    SleepMode mode_ = SleepMode::Idle;
    bool play_primed_ = false, bt_held_ = false, sync_due_ = false, ride_ = false;
    bool rest_ = false, rest_out_ = false, rest_no_ = false;
    int stage_n_ = 0, bt_n_ = 0, input_n_ = 0;
    std::string tty_seen_;
    int64_t now_ = 0, retry_at_ = 0;
    void bt_release();
    void wifi_release();
    void rise();
    bool wifi_held_ = false, parked_ = false, again_ = false;
    int64_t gain0_ = 0;
    bool flag_ = false, posted_ = false, detached_ = false, count_said_ = false;
    int reply_ = -1, fails_ = 0;
    bool off_boot_ = false, off_screen_ = false;
    std::shared_ptr<Job> job_;
    std::thread th_;
};

}
