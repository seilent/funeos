#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <sys/types.h>
#include <vector>

namespace fd {

struct SleepPaths {
    std::string state, count, epoch, alarm, log, tty_wake, tty_count, wake_irq, irqs, jack, spm_wake, spm_lines, spm_timer,
        usb_role, usb_set;
    static SleepPaths at(const std::string& root, const std::string& data_dir);
};

class SleepIo {
public:
    virtual ~SleepIo() {}
    virtual int put(const std::string& path, const std::string& data) = 0;
    virtual std::string get(const std::string& path) = 0;
    virtual int64_t boot_ms() = 0;
    virtual int64_t mono_ms() = 0;
    virtual int64_t wall() = 0;
    virtual void sync() = 0;
};

class RealSleepIo : public SleepIo {
public:
    int put(const std::string& path, const std::string& data) override;
    std::string get(const std::string& path) override;
    int64_t boot_ms() override;
    int64_t mono_ms() override;
    int64_t wall() override;
    void sync() override;
};

enum class WakeIrq : uint8_t { None, Rtc, Bt, Other, Key };
enum class SleepLast : uint8_t { None, Lost, Battery };

constexpr size_t kSleepLogCap = 64 * 1024;
constexpr int kSleepBatteryDead = 5;
constexpr int64_t kSleepGuardS = 21600, kSleepGuardAfterS = 60, kSleepLostAgainS = 86400;

bool capped_append(const std::string& path, const std::string& line, size_t cap, mode_t mode);
int in_debugfs(const std::string& mounts, const std::string& dir, const std::function<int(const std::string&)>& f);
std::string kept_awake(const std::string& at, const std::string& own = "");

class Sleeper {
public:
    Sleeper(const SleepPaths& p, SleepIo& io) : p_(p), io_(io) {}
    const SleepPaths& paths() const { return p_; }
    SleepIo& io() { return io_; }
    SleepLast check_last(int battery);
    bool lost() const { return lost_; }
    bool lost_again() const { return lost_ && lost_n_ > 1; }
    void returned();
    int disarm();
    int arm(int64_t at);
    int64_t armed();
    int64_t epoch();
    int64_t jack_wakes();
    int write_count(const std::string& count);
    int enter();
    int guard(int64_t alarm_s);
    void set_guard(int64_t s) { guard_s_ = s; }
    int64_t guard_s() const { return guard_s_; }
    uint32_t spm_wake();
    std::string spm_lines();
    int resume_key();
    void usb_back();
    void mark_rtc();
    WakeIrq wake_irq();
    bool tty_wake();
    std::string tty_count();
    void log(const std::string& line);

private:
    void read_irqs();

    SleepPaths p_;
    SleepIo& io_;
    bool lost_ = false, irqs_ = false;
    std::vector<int> irq_rtc_, irq_bt_, irq_key_, irq_nest_;
    int64_t rtc_n_ = -1, rtc0_ = -1;
    int rtc_cols_ = 0, cols0_ = 0;
    int64_t guard_s_ = 0;
    int lost_n_ = 0;
};

}
