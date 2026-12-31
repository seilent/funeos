#include "battery.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <mutex>
#include <unistd.h>
#include <utility>

#include "../board/board.h"
#include "../core/clock.h"
#include "../core/log.h"
#include "../core/logevent.h"

namespace fd {

namespace {

constexpr size_t kBatteryStack = 65536;
constexpr int64_t kLevelStepMs = 60000, kLevelGapMs = 300000, kShownHoldMs = 8000;
constexpr int kLowLevel = 16, kHeatPolls = 4, kFlowPolls = 4;
constexpr int64_t kSettleMs = 30000, kHeatGapMs = board::kHeatScale.empty() ? 60000 : 90000, kHeatSleptMs = 1000;

size_t text(const std::string& path, char* b, size_t n)
{
    b[0] = 0;
    int fd = path.empty() ? -1 : ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return 0;
    ssize_t r;
    do
        r = ::read(fd, b, n - 1);
    while (r < 0 && errno == EINTR);
    ::close(fd);
    size_t e = r > 0 ? (size_t)r : 0;
    while (e && (unsigned char)b[e - 1] <= ' ')
        e--;
    b[e] = 0;
    return e;
}

int number(const std::string& path, int def)
{
    char b[16];
    size_t n = text(path, b, sizeof b);
    if (!n || n > 6 || strspn(b, "0123456789") != n)
        return def;
    return atoi(b);
}

int flow_of(const std::string& path)
{
    char b[16];
    size_t n = text(path, b, sizeof b);
    return !n || n > 9 || strspn(b, "0123456789") != n ? -1 : atoi(b);
}

int heat_tenths(int raw)
{
    if constexpr (board::kHeatScale.size() > 1) {
        const auto& t = board::kHeatScale;
        size_t i = 1;
        while (i + 1 < t.size() && raw < t[i][0])
            i++;
        return t[i][1] + (int)((int64_t)(t[i][0] - raw) * (t[i][1] - t[i - 1][1]) / (t[i - 1][0] - t[i][0]));
    }
    return raw;
}

}

struct Battery::Shared {
    BatteryPaths p;
    std::mutex mu;
    std::condition_variable cv;
    std::atomic<uint32_t> done{0};
    uint32_t want = 0;
    bool all = false, out_all = false, busy = false, quit = false;
    Facts out;
};

BatteryPaths BatteryPaths::at(const std::string& root, const std::string& dev_dir)
{
    BatteryPaths p;
    p.capacity = root + board::kBatterySupply + "/capacity";
    if (board::kLpaSleep || board::kRechargeMv || *board::kChargeStop)
        p.voltage = root + board::kBatterySupply + "/voltage_now";
    p.status = root + board::kBatterySupply + "/status";
    if (*board::kAcOnline)
        p.ac = root + board::kAcOnline;
    p.usb = root + board::kUsbOnline;
    if (kHeat)
        p.heat = root + board::kHeatFile;
    if (*board::kChargeNow) {
        p.charger = root + board::kChargerStatus;
        p.flow = root + board::kChargeNow;
    }
#if FD_DEVCTL
    p.dev_capacity = dev_dir + "/capacity";
    p.dev_onbatt = dev_dir + "/onbatt";
    p.dev_lowbatt = dev_dir + "/lowbatt";
    p.dev_heat = dev_dir + "/batttemp";
#else
    (void)dev_dir;
#endif
    return p;
}

Battery::~Battery()
{
    if (!s_)
        return;
    bool busy;
    {
        std::lock_guard<std::mutex> l(s_->mu);
        busy = s_->busy;
        s_->quit = true;
        s_->cv.notify_all();
    }
    if (busy)
        pthread_detach(th_);
    else
        pthread_join(th_, nullptr);
}

void Battery::read_cable(const BatteryPaths& p, Facts& f)
{
    f.ac = number(p.ac, -1);
    f.usb = number(p.usb, -1);
}

void Battery::read_level(const BatteryPaths& p, Facts& f)
{
    char b[16];
    text(p.voltage, b, sizeof b);
    f.mv = atoi(b) / 1000;
    int c = number(access(p.dev_capacity.c_str(), F_OK) == 0 ? p.dev_capacity : p.capacity, -1);
    f.cap = c <= 100 ? c : -1;
    text(p.status, f.status, sizeof f.status);
    f.onbatt = access(p.dev_onbatt.c_str(), F_OK) == 0;
    if (!p.flow.empty() && !strcmp(f.status, "Charging")) {
        char end[32];
        text(p.charger, end, sizeof end);
        f.ended = !strcmp(end, "Full");
        f.flow = flow_of(p.flow);
    }
    f.lowbatt = number(p.dev_lowbatt, 0);
}

void Battery::read_heat(const BatteryPaths& p, Facts& f)
{
    char b[16], *end = b;
    size_t n = text(access(p.dev_heat.c_str(), F_OK) == 0 ? p.dev_heat : p.heat, b, sizeof b);
    long v = strtol(b, &end, 10);
    if (n && n <= 6 && end == b + n)
        f.heat = (int)v;
}

int Battery::paced(int raw)
{
    int64_t now = clock_ms(CLOCK_BOOTTIME);
    bool up = charging(), gap = now - std::exchange(level_at_, now) >= kLevelGapMs;
    bool as_read = raw < 0 || cap_ < 0 || gap || status_ == "Full" || (!up && std::min(raw, cap_) < kLowLevel);
    if (as_read || (up ? raw <= cap_ : raw >= cap_)) {
        paced_at_ = now;
        return as_read ? raw : cap_;
    }
    int64_t n = (now - paced_at_) / kLevelStepMs;
    paced_at_ += n * kLevelStepMs;
    return up ? (int)std::min<int64_t>(raw, cap_ + n) : (int)std::max<int64_t>(raw, cap_ - n);
}

void Battery::show_status()
{
    int64_t now = clock_ms(CLOCK_BOOTTIME);
    bool gap = now - std::exchange(shown_at_, now) >= kShownHoldMs;
    bool falls = fell_at_ >= 0 ? !charging() : status_ == "Discharging";
    if (gap || shown_.empty() || !falls || (ac_ != 1 && usb_ != 1)) {
        fell_at_ = -1;
        shown_ = status_;
        return;
    }
    if (fell_at_ < 0)
        fell_at_ = now;
    if (now - fell_at_ >= kShownHoldMs)
        shown_ = status_;
}

void Battery::follow_flow(const Facts& f, bool polled)
{
    if (status_ != "Charging" || f.ended || drain_ || !on_cable()) {
        no_flow_ = false;
        flow_n_ = 0;
        return;
    }
    if (!polled || f.flow < 0)
        return;
    flow_n_ = (f.flow == 0) == no_flow_ ? 0 : flow_n_ + 1;
    if (flow_n_ < kFlowPolls)
        return;
    no_flow_ = !no_flow_;
    flow_n_ = 0;
    log_event("funeos: battery %s\n", no_flow_ ? "on the cable with no charge current" : "charges again");
}

void Battery::set(const Facts& f, bool polled)
{
    raw_ = f.cap;
    ac_ = f.ac;
    usb_ = f.usb;
    lowbatt_ = f.lowbatt;
    mv_ = f.mv;
    onbatt_ = f.onbatt;
    status_ = f.status;
    follow_flow(f, polled);
    show_status();
    cap_ = board::kBatteryGauge ? raw_ : paced(raw_);
    ext_ = !drain_ && ext_power(ac_, usb_, f.onbatt, status_);
    powered_ = !f.onbatt && (ac_ >= 0 || usb_ >= 0 ? ac_ == 1 || usb_ == 1 : status_ == "Charging") &&
               (!board::kExtNeedsCharging || charging());
}

void Battery::read()
{
    Facts f;
    read_level(p_, f);
    read_cable(p_, f);
    set(f);
}

bool Battery::cable_now() const
{
    Facts f;
    read_cable(p_, f);
    return cable_in(f.ac, f.usb);
}

void Battery::start(int64_t now)
{
    start_ = now;
    read();
    if (s_)
        return;
    auto s = std::make_shared<Shared>();
    s->p = p_;
    auto* arg = new std::shared_ptr<Shared>(s);
    pthread_attr_t a;
    int e = pthread_attr_init(&a);
    if (!e) {
        e = pthread_attr_setstacksize(&a, kBatteryStack);
        if (!e)
            e = pthread_create(&th_, &a, entry, arg);
        pthread_attr_destroy(&a);
    }
    if (e) {
        delete arg;
        fprintf(stderr, "funeos: battery reader not started: %s\n", strerror(e));
        return;
    }
    pthread_setname_np(th_, "fd-batt");
    s_ = std::move(s);
}

void* Battery::entry(void* arg)
{
    auto* p = static_cast<std::shared_ptr<Shared>*>(arg);
    std::shared_ptr<Shared> s = std::move(*p);
    delete p;
    run(*s);
    return nullptr;
}

void Battery::run(Shared& s)
{
    std::unique_lock<std::mutex> l(s.mu);
    for (;;) {
        s.cv.wait(l, [&s] { return s.quit || s.want != s.done.load(std::memory_order_relaxed); });
        if (s.quit)
            return;
        uint32_t want = s.want;
        bool all = s.all;
        s.all = false;
        s.busy = true;
        l.unlock();
        Facts f;
        if (all)
            read_level(s.p, f);
        read_cable(s.p, f);
        if (kHeat && all)
            read_heat(s.p, f);
        l.lock();
        s.busy = false;
        if (all) {
            s.out = f;
            s.out_all = true;
        } else {
            s.out.ac = f.ac;
            s.out.usb = f.usb;
        }
        s.done.store(want, std::memory_order_release);
    }
}

void Battery::ask(bool all)
{
    want_++;
    if (!s_)
        return;
    std::lock_guard<std::mutex> l(s_->mu);
    s_->want = want_;
    s_->all = s_->all || all;
    s_->cv.notify_all();
}

void Battery::check(bool poll)
{
    if (want_ != seen_) {
        hurry_ = false;
        if (++quiet_ == kBatteryQuietChecks) {
            set(Facts{});
            low_n_ = 0;
            heat_from_ = -1;
            heat_ask_ = false;
            fprintf(stderr, "funeos: battery gave no reading for %d s, its level is unknown\n", quiet_);
        }
    }
    ask(poll);
    if (poll && !poll_) {
        poll_ = true;
        poll_at_ = want_;
    }
}

void Battery::changed()
{
    ask(true);
    hurry_ = true;
}

bool Battery::woke()
{
    int64_t boot = clock_ms(CLOCK_BOOTTIME);
    if (!kHeat || !s_ || boot - std::max(heat_at_, heat_asked_) < kHeatGapMs)
        return false;
    heat_asked_ = boot;
    heat_ask_ = true;
    changed();
    return true;
}

void Battery::drain(bool on)
{
    if (on == drain_)
        return;
    drain_ = on;
    changed();
}

bool Battery::land(int64_t now)
{
    if (!s_ || s_->done.load(std::memory_order_acquire) == seen_)
        return false;
    Facts f;
    bool all;
    {
        std::lock_guard<std::mutex> l(s_->mu);
        f = s_->out;
        all = s_->out_all;
        s_->out_all = false;
        seen_ = s_->done.load(std::memory_order_relaxed);
    }
    if (quiet_ >= kBatteryQuietChecks)
        log_event("funeos: battery reads again after %d s\n", quiet_);
    quiet_ = 0;
    if (seen_ == want_)
        hurry_ = false;
    if (!all) {
        bool turned = ac_ != f.ac || usb_ != f.usb;
        ac_ = f.ac;
        usb_ = f.usb;
        show_status();
        if (turned)
            changed();
        return true;
    }
    bool polled = poll_ && (int32_t)(seen_ - poll_at_) >= 0;
    set(f, polled);
    if constexpr (kHeat)
        if (std::exchange(heat_ask_, false) || polled)
            heat_poll(f.heat, now);
    if (polled) {
        poll_ = false;
        count(now);
    }
    return true;
}

void Battery::heat_poll(int raw, int64_t now)
{
    if constexpr (!kHeat)
        return;
    int64_t boot = clock_ms(CLOCK_BOOTTIME), slept = boot - clock_ms(CLOCK_MONOTONIC);
    bool late = boot - heat_at_ > kHeatGapMs, gap = late || slept - heat_slept_ >= kHeatSleptMs;
    const auto& no = board::kHeatVoid;
    if (raw == kNoHeat || std::find(no.begin(), no.end(), raw) != no.end()) {
        if (!std::exchange(heat_said_, true))
            fprintf(stderr, "funeos: battery heat no reading, %s\n",
                    raw == kNoHeat ? "none" : std::to_string(raw).c_str());
        if (late)
            heat_from_ = -1;
        return;
    }
    int v = heat_tenths(raw);
    heat_at_ = boot;
    heat_slept_ = slept;
    heat_ = hot_ || (heat_from_ >= 0 && !gap) ? std::max(heat_, v) : v;
    heat_held_ = heat_held_ && v >= kHeatLimit;
    if (heat_held_ || now - start_ < kSettleMs || (hot_ ? v > kHeatCool : v < kHeatLimit)) {
        heat_from_ = -1;
        return;
    }
    if (gap || heat_from_ < 0) {
        heat_from_ = now;
        heat_n_ = heat_kinds_ = 0;
    }
    if (heat_kinds_ < kHeatKinds && std::count(heat_raw_.begin(), heat_raw_.begin() + heat_kinds_, raw) == 0)
        heat_raw_[(size_t)heat_kinds_++] = raw;
    if (++heat_n_ < kHeatPolls || heat_kinds_ < kHeatKinds || now - heat_from_ < kHeatMs)
        return;
    hot_ = !hot_;
    heat_from_ = -1;
    heat_ = hot_ ? heat_ : v;
}

void Battery::count(int64_t now)
{
    if (now - start_ < kSettleMs)
        return;
    if (ext_ || cap_ < 0) {
        low_n_ = 0;
        return;
    }
    if (cap_ >= 16)
        flags_ = 0;
    int band = cap_ >= 11 && cap_ <= 15 ? 4 : cap_ >= 6 && cap_ <= 10 ? 2 : cap_ >= 1 && cap_ <= 5 ? 1 : 0;
    if (band && !(flags_ & band)) {
        flags_ |= band;
        ev_.push_back({BatteryEvent::Low, cap_});
        log_event("funeos: battery low %d %%\n", cap_);
    }
    if (cap_ > lowbatt_) {
        low_n_ = 0;
        return;
    }
    if (++low_n_ >= 4 && !fired_) {
        fired_ = true;
        ev_.push_back({BatteryEvent::PowerOff, cap_});
        fprintf(stderr, "funeos: battery %d %% for %d polls, power off\n", cap_, low_n_);
    }
}

bool Battery::take(BatteryEvent& e)
{
    if (ev_.empty())
        return false;
    e = ev_.front();
    ev_.pop_front();
    return true;
}

}
