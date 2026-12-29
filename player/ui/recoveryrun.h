#pragma once
#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "../sys/a105update.h"
#include "../sys/boottarget.h"
#include "recoverypage.h"

namespace fd {

void crash_toast(RecoveryPage& page, bool player, int64_t now);
void package_toast(RecoveryPage& page, int64_t now);

class RecoveryRun {
public:
    struct Io {
        std::function<UpdData(std::string& line)> builtin;
        std::function<std::string(bool older, std::string& version)> install;
        std::function<std::string(const std::function<void(const char*)>& step)> logs;
        std::function<std::string(bool on)> safe;
        std::function<void()> wake;
    };

    RecoveryRun(RecoveryPage& page, std::function<std::string(BootTarget)> write, std::string run_dir, Io io = {})
        : page_(page), write_(std::move(write)), run_(std::move(run_dir)), io_(std::move(io))
    {
    }
    ~RecoveryRun();
    RecoveryRun(const RecoveryRun&) = delete;
    RecoveryRun& operator=(const RecoveryRun&) = delete;
    void top(const std::string& line, const std::string& confirm, bool player, bool own, const std::string& focus);
    void left(const std::string& focus, bool player);
    void act(RecoveryPage::Act a, int64_t now);
    void power_hold(int64_t now);
    void power_off() { done_ = "funeos.poweroff"; }
    void tick(int64_t now);
    bool finish(int64_t now, bool lost);
    bool busy() const { return done_ != nullptr || worker_.joinable(); }
    int64_t wake_at() const { return worker_.joinable() && from_ >= 0 ? from_ + (secs_ + 1) * 1000 : -1; }

private:
    enum class Job : uint8_t { None, BuiltIn, Install, Logs, Safe };

    void booted(BootTarget t, const std::string& why, int64_t now);
    void start(Job j, const char* line, std::function<void()> fn);
    void menu_back(int64_t now, const std::string& line, const std::string& sub);

    RecoveryPage& page_;
    std::function<std::string(BootTarget)> write_;
    std::string run_;
    Io io_;
    const char* done_ = nullptr;
    bool hold_toast_ = false;
    Job job_ = Job::None;
    std::thread worker_;
    std::atomic<bool> finished_{false};
    std::atomic<const char*> step_{nullptr};
    UpdData result_ = UpdData::Failed;
    std::string line_, menu_line_, why_, older_v_, top_line_, top_confirm_, work_;
    int64_t from_ = -1, secs_ = 0;
    bool top_player_ = false, top_own_ = false;
    int menu_focus_ = 0, older_row_ = -1;
    std::vector<RecoveryPage::Row> menu_rows_;
};

struct HoldRead {
    bool end = false, skip = false;
    std::string value = "waiting";
};

HoldRead hold_read(const std::string& text);

constexpr int64_t kHoldPollMs = 2000, kInstallCardMs = 5000, kBatteryPollMs = 30000;

class InstallRun {
public:
    struct Io {
        std::function<std::string()> backup, hold_end, seen, check, slot;
        std::function<void()> skipped, wake;
        std::function<std::string(RecoveryPage::Act)> write;
        std::function<UpdEnd(std::string& why)> pick;
        std::function<int()> capacity;
        std::function<bool()> charger;
        std::function<void(const std::string&)> say;
        std::function<void(bool)> sleep;
        std::function<void(const UpdShow&)> status;
    };

    InstallRun(RecoveryPage& page, Io io, std::string run_dir, int64_t idle_ms);
    ~InstallRun();
    InstallRun(const InstallRun&) = delete;
    InstallRun& operator=(const InstallRun&) = delete;
    void start(const UpdRecord& r, const std::string& why, int64_t now);
    bool key(const Event& e, int64_t now);
    void act(RecoveryPage::Act a, int64_t now);
    void tick(int64_t now);
    bool finish(int64_t now, bool lost);
    bool busy() const { return done_ != nullptr || stop_ || job_ == Job::Pick || want_pick_; }
    bool stopped() const { return stop_; }
    bool cancelled() const { return cancel_.load(); }
    bool dark() const { return dark_; }
    bool picking() const { return job_ == Job::Pick; }
    const std::string& card() const { return card_; }
    int64_t wake_at(int64_t now) const;
    void show(const UpdShow& s);
    void screen_off();
    bool power();

private:
    enum class Form : uint8_t { Hold, Install, Status };
    enum class Job : uint8_t { None, Seen, Check, Pick };

    void hold_form();
    void install_form();
    void end_hold();
    std::vector<std::string> asks() const;
    void run_job(Job j, std::function<void()> fn);
    void done_job(int64_t now);
    void pick();
    void target(RecoveryPage::Act a, int64_t now);
    void sleep(bool on);

    RecoveryPage& page_;
    Io io_;
    std::string run_;
    int64_t idle_ms_;
    Form form_ = Form::Hold;
    Job job_ = Job::None;
    std::thread worker_;
    std::atomic<bool> finished_{false}, power_{false}, cancel_{false};
    std::mutex m_;
    UpdShow shown_;
    bool fresh_ = false, on_ = false, off_ = false;
    UpdScreen screen_;
    std::string seen_, card_, result_, why_;
    UpdEnd end_ = UpdEnd::Install;
    bool dark_ = false, seen_once_ = false, want_pick_ = false, stop_ = false;
    int64_t held_at_ = 0, seen_at_ = 0, battery_at_ = 0, key_at_ = 0;
    const char* done_ = nullptr;
};

class ChargeWait {
public:
    enum class End : uint8_t { None, Reboot, PowerOff };

    explicit ChargeWait(int floor) : floor_(floor) {}
    End read(int64_t now, int capacity, int64_t microvolts, bool usb);
    End key(int64_t now, bool power);
    bool showing(int64_t now) const { return shown_at_ >= 0 && now - shown_at_ < kShowMs; }
    int64_t wake_at() const { return shown_at_ >= 0 ? shown_at_ + kShowMs : -1; }
    int capacity() const { return cap_; }

    static constexpr int64_t kReadMs = 10000, kShowMs = 10000, kMinMs = 600000, kStuckMs = 1800000;
    static constexpr int64_t kVoltMin = 3600000;
    static constexpr int kKeyFloor = 15;

private:
    int floor_;
    int cap_ = -1;
    int64_t t0_ = -1, same_at_ = -1, unread_at_ = -1, shown_at_ = -1;
    int unplugged_ = 0;
};

void show_update(RecoveryPage& page, const UpdShow& s, const char* title = "updating");
void show_charge_wait(RecoveryPage& page, int capacity, int floor);

}
