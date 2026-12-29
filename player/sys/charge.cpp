#include "charge.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <iterator>
#include <mutex>
#include <poll.h>
#include <unistd.h>
#include <utility>

#include "../board/board.h"
#include "../core/clock.h"
#include "../core/log.h"
#include "../core/logevent.h"
#include "../core/plat.h"
#include "../lib/util.h"
#include "sd.h"

namespace fd {

namespace {

const char* const kStrings[] = {"00\n", "01\n", "64\n", "6401\n", "6402\n", "6403\n", "6404\n", "6405\n",
                                "18\n", "1808\n", "180a\n"};
const char* const kSides[] = {"none", "held", "restart"};
constexpr int kMarginMv = 4180, kReleaseMv = 4100, kLoweredMv = 4230, kCellMinMv = 2500, kCellMaxMv = 4600;
constexpr int kRestPolls = 3, kUnread = -9, kBlindReads = 3;
constexpr int kAxp192Charge = 0x33, kAxp192Volt = 0x60, kAxp192Volt420 = 0x40, kAxp192Charging = 0x40;
constexpr int kAxp192DoneUv = 4050000;
constexpr int kAxp192Ma[16] = {100, 190, 280, 360, 450, 550, 630, 700, 780, 880, 960, 1000, 1080, 1160, 1240, 1320};

struct RegWrite {
    const char* text;
    int reg, value, mask = 0xff;
};
constexpr RegWrite kRegLimitOn{"0x06-0x42", 6, 0x42}, kRegLimitOff{"0x06-0x7e", 6, 0x7e};
constexpr RegWrite kRegSlow{"0x04-0x10", 4, 0x10}, kRegFast{"0x04-0x27", 4, 0x27};
constexpr RegWrite kRegInput{"0x00-0x48", 0, 0x48}, kRegCharge{"0x03-0x1a", 3, 0x1a};
constexpr RegWrite kRegTestOff{"0x02-0x7c", 2, 0x7c, 0x7f};
constexpr RegWrite kRegTestOnce{"0x02-0x7e", 2, 0x7c, 0x7d};
constexpr int kRegTestOn = 0x7d, kRegPort = 0x0b, kRegPortShift = 5, kRegTestMost = 3;
constexpr int kRegInputs[] = {kRegInput.value, 0x58, 0x66, 0x7f};
constexpr int kRegCount = 0x15, kRegTemp = 0x10, kRegTempMask = 0x7f, kRegWarm = 0x33;
constexpr int kRegTries = 2, kRegReads = 2, kRegOverMa = 1150, kRegSlowMax = 3, kRegBackMax = 12;
constexpr int kVerdictUsb = 1, kVerdictWall = 2, kVerdictCdp = 3;
constexpr int64_t kVerdictMs = 10000, kVerdictEndMs = 60000;
constexpr int64_t kRegTestMs = 900, kRegTestGapMs = 60000, kRegTestQuietMs = 600000;
constexpr int64_t kHoldLookMs = 2000, kHoldStepMs = 50, kHoldConnectMs = 300, kHoldMs = 5000, kHoldStopMs = 500;
constexpr int64_t kRegSeenMs = 300, kRegSlowGapMs = 60000, kRegWarmMs = 300000;

bool node_write(const std::string& path, const std::string& s)
{
    int fd = ::open(path.c_str(), O_WRONLY | O_CLOEXEC);
    if (fd < 0)
        return false;
    bool ok = ::write(fd, s.data(), s.size()) == (ssize_t)s.size();
    ::close(fd);
    return ok;
}

std::string shown(int v, const char* f)
{
    char b[16];
    if (v < 0)
        return "-";
    snprintf(b, sizeof b, f, v);
    return b;
}

bool hex2(const std::string& s, size_t& at, int& v)
{
    size_t from = at;
    v = 0;
    while (at < s.size() && at - from < 2 && isxdigit((unsigned char)s[at])) {
        char c = (char)tolower((unsigned char)s[at++]);
        v = v * 16 + (c <= '9' ? c - '0' : c - 'a' + 10);
    }
    return at > from;
}

}

const char* charge_string(const char* s)
{
    if (!s)
        return nullptr;
    for (const char* k : kStrings)
        if (strcmp(s, k) == 0)
            return k;
    return nullptr;
}

const char* charge_code_string(int code) { return code >= 1 && code <= 5 ? kStrings[2 + code] : nullptr; }

int charge_param_code(int mv)
{
    if (mv < 1)
        return -1;
    if (mv < 4100)
        return 1;
    if (mv < 4200)
        return 2;
    if (mv < 4350)
        return 3;
    if (mv < 4400)
        return 4;
    if (mv < 4600)
        return 5;
    return 0;
}

bool axp_parse(const std::string& line, int reg, int* v)
{
    std::string s = line;
    if (!s.empty() && s.back() == '\n')
        s.pop_back();
    if (s.compare(0, 6, "REG[0x") != 0)
        return false;
    size_t at = 6;
    int a, b;
    if (!hex2(s, at, a) || s.compare(at, 4, "]=0x") != 0)
        return false;
    at += 4;
    if (!hex2(s, at, b) || at != s.size() || a != reg || (reg == 0x64 && (b & ~7)))
        return false;
    *v = b;
    return true;
}

bool axp192_parse(const std::string& line, int reg, int* v)
{
    std::string s = line;
    if (!s.empty() && s.back() == '\n')
        s.pop_back();
    size_t at = 4;
    int a, b;
    if (s.compare(0, 4, "REG[") != 0 || !hex2(s, at, a) || s.compare(at, 2, "]=") != 0)
        return false;
    at += 2;
    if (!hex2(s, at, b) || at != s.size() || a != reg)
        return false;
    *v = b;
    return true;
}

int axp192_read(const std::string& path, int reg)
{
    char sel[8];
    snprintf(sel, sizeof sel, "%x\n", reg & 0xff);
    int v = -1;
    bool ok = node_write(path, sel) && axp192_parse(read_small(path), reg, &v);
    node_write(path, "0\n");
    return ok ? v : -1;
}

bool axp192_limit(const std::string& path, bool on)
{
    int r = axp192_read(path, kAxp192Charge);
    if (r < 0)
        return false;
    int v = (r & ~kAxp192Volt) | (on ? 0 : kAxp192Volt420);
    if ((v & kAxp192Volt) != 0 && (v & kAxp192Volt) != kAxp192Volt420)
        return false;
    char w[8];
    snprintf(w, sizeof w, "%02x%02x\n", kAxp192Charge, v & 0xff);
    bool ok = node_write(path, w);
    node_write(path, "0\n");
    return ok;
}

bool charge_mark_read(const std::string& path, std::string* side)
{
    if (access(path.c_str(), F_OK) != 0)
        return false;
    *side = trim(read_small(path));
    return true;
}

bool charge_mark_write(const std::string& path, const char* side)
{
    return write_atomic(path, side, strlen(side), "", board::kDataMode);
}

bool charge_mark_clear(const std::string& path)
{
    return (::unlink(path.c_str()) == 0 || errno == ENOENT) && fsync_dir(dir_of(path));
}

AxpOps::AxpOps(const std::string& reg, const std::string& param, const std::string& mark, const std::string& cell,
               WriteFn w)
    : reg_(reg), param_(param), mark_(mark), cell_(cell), write_(w ? w : ::write)
{
}

bool AxpOps::exists() { return access(reg_.c_str(), F_OK) == 0; }

bool AxpOps::put(const char* s)
{
    const char* k = charge_string(s);
    if (!k)
        return false;
    int fd = ::open(reg_.c_str(), O_WRONLY | O_TRUNC | O_CLOEXEC);
    if (fd < 0)
        return false;
    size_t n = strlen(k);
    bool ok = write_(fd, k, n) == (ssize_t)n;
    ::close(fd);
    return ok;
}

int AxpOps::select_read(int reg)
{
    const char* sel = reg == 0x00   ? "00\n"
                      : reg == 0x01 ? "01\n"
                      : reg == 0x18 ? "18\n"
                      : reg == 0x64 ? "64\n"
                                    : nullptr;
    if (!sel || !put(sel))
        return -1;
    int fd = ::open(reg_.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return -1;
    char b[64];
    ssize_t n = ::pread(fd, b, sizeof b - 1, 0);
    ::close(fd);
    int v;
    if (n <= 0 || !axp_parse(std::string(b, (size_t)n), reg, &v))
        return -1;
    return v;
}

int AxpOps::param()
{
    std::string s = trim(read_small(param_));
    if (s.empty() || s.size() > 6 || s.find_first_not_of("0123456789") != std::string::npos)
        return -1;
    return atoi(s.c_str());
}

int AxpOps::cell_mv()
{
    std::string s = trim(read_small(cell_));
    if (s.empty() || s.size() > 8 || s.find_first_not_of("0123456789") != std::string::npos)
        return -1;
    return atoi(s.c_str()) / 1000;
}

bool AxpOps::mark_read(std::string* side) { return charge_mark_read(mark_, side); }

bool AxpOps::mark_write(const char* side) { return charge_mark_write(mark_, side); }

bool AxpOps::mark_clear() { return charge_mark_clear(mark_); }

void Charge::probe()
{
    if (!ops_.exists()) {
        log_event("funeos: charge limit unavailable, no axp_reg\n");
        return;
    }
    stock_ = charge_param_code(ops_.param());
    avail_ = stock_ >= 1 && stock_ <= 5;
    if (!avail_) {
        fprintf(stderr, "funeos: charge limit unavailable, charge_voltage_limit gives code %d\n", stock_);
        return;
    }
    target_ = stock_ < 3 ? stock_ : 3;
}

void Charge::find()
{
    std::string m;
    if (ops_.mark_read(&m))
        side_ = m == "restart" ? Side::restart : Side::held;
}

void Charge::start(bool cable)
{
    started_ = true;
    if (!avail_)
        return;
    begin();
    find();
    int r = r18();
    if (side_ != Side::none)
        resume(r, cable);
    else if (on_)
        check(cable, true);
    else
        restore();
    logcheck();
}

void Charge::reset()
{
    fails_ = 0;
    stopped_ = false;
}

void Charge::set(bool on, bool cable)
{
    if (on == on_)
        return;
    on_ = on;
    done_ = false;
    owed_ = false;
    if (!started_ || !avail_)
        return;
    reset();
    last_ = -1;
    begin();
    if (on)
        check(cable, false);
    else if (side_ != Side::none)
        off(r18());
    else
        restore();
    logcheck();
}

void Charge::cable(bool cable)
{
    done_ = false;
    if (!started_ || !avail_)
        return;
    reset();
    begin();
    if (on_)
        check(cable, false);
    else if (side_ != Side::none)
        off(r18());
    logcheck();
}

void Charge::poll(bool cable)
{
    if (!started_ || !avail_)
        return;
    if (clear_ && side_ == Side::none)
        unmark();
    if (side_ == Side::none && !owed_ && !(on_ && cable))
        return;
    begin();
    if (!on_)
        off(r18());
    else if (wait_ > 0 && --wait_ == 0)
        decide();
    else if (wait_ > 0)
        watch();
    else
        check(cable, false);
    logcheck();
}

bool Charge::rest()
{
    if (!started_ || !avail_ || !on_ || side_ == Side::none)
        return false;
    begin();
    wait_ = 0;
    if (!stopped_ && side_ == Side::held && r18() == 0x08) {
        int c = cell();
        if (c >= 0 && c <= kMarginMv)
            release();
    }
    logcheck();
    return side_ != Side::none;
}

void Charge::leave(bool pmu_on)
{
    if (!avail_ || !pmu_on)
        return;
    if (!started_)
        find();
    if (side_ == Side::none)
        return;
    begin();
    off(r18());
    logcheck();
}

void Charge::begin() { seen64_ = seen01_ = seen18_ = seencell_ = kUnread; }

void Charge::logcheck()
{
    if (!log_info_on())
        return;
    if (seen64_ == kUnread)
        sel(0x64);
    if (seen01_ == kUnread)
        sel(0x01);
    if (seen18_ == kUnread)
        sel(0x18);
    if (seencell_ == kUnread) {
        int mv = ops_.cell_mv();
        seencell_ = mv >= kCellMinMv && mv <= kCellMaxMv ? mv : -1;
    }
    std::string m;
    bool has = ops_.mark_read(&m);
    log_info("funeos: charge check 64 %s 01 %s 18 %s cell %s side %s mark %s\n", shown(seen64_, "%d").c_str(),
             shown(seen01_, "0x%02x").c_str(), shown(seen18_, "0x%02x").c_str(), shown(seencell_, "%d").c_str(),
             kSides[(int)side_], has ? (m.empty() ? "empty" : m.c_str()) : "none");
}

int Charge::sel(int reg)
{
    int r = ops_.select_read(reg);
    int& seen = reg == 0x64 ? seen64_ : reg == 0x01 ? seen01_ : seen18_;
    seen = r;
    return r;
}

int Charge::read_target()
{
    int r = sel(0x64);
    if (r < 0 || (r & ~7)) {
        if (!bad_logged_)
            fprintf(stderr, "funeos: charge target unreadable\n");
        bad_logged_ = true;
        return -1;
    }
    bad_logged_ = false;
    return r;
}

int Charge::cell()
{
    int mv = ops_.cell_mv();
    if (mv >= kCellMinMv && mv <= kCellMaxMv) {
        said_cell_ = false;
        blind_ = 0;
        return seencell_ = cell_ = mv;
    }
    if (!said_cell_)
        fprintf(stderr, "funeos: charge cell voltage unreadable\n");
    said_cell_ = true;
    blind_++;
    return seencell_ = -1;
}

int Charge::r18()
{
    int r = sel(0x18);
    if (r == 0x0a || (r == 0x08 && side_ != Side::none)) {
        said18_ = -2;
    } else if (r != said18_) {
        said18_ = r;
        if (r < 0)
            fprintf(stderr, "funeos: charge REG18h unreadable\n");
        else
            fprintf(stderr, "funeos: charge REG18h reads 0x%02x%s\n", r, r == 0x08 ? ", not ours" : "");
    }
    return r;
}

void Charge::check(bool cable, bool start)
{
    if (side_ != Side::none) {
        follow(cable);
        return;
    }
    int r = read_target();
    bool row = start || owed_;
    bool ask = r >= 0 && stock_ > target_ && (row || r == 0 || r > target_);
    int s = cable || ask ? sel(0x01) : -1;
    if (r >= 0)
        enforce(r, s, row);
    else
        owed_ = row;
    done_ = side_ == Side::none && cable && s >= 0 && (s & 7) == 4;
}

void Charge::enforce(int r, int s, bool start)
{
    if (r == 0 && !zero_logged_)
        fprintf(stderr, "funeos: charge target reads code 0 (5.0 V)\n");
    zero_logged_ = r == 0;
    owed_ = false;
    bool under = r >= 1 && r <= target_;
    if (!under && last_ == target_ && r != 0)
        fprintf(stderr, "funeos: charge target reverted to code %d\n", r);
    last_ = r;
    if (stock_ <= target_) {
        if (!under && !stopped_)
            write(target_);
        return;
    }
    if (under) {
        bool row = start && r == target_;
        int st = s < 0 ? -1 : s & 7, c = row ? cell() : -1;
        bool want = ((st == 4 || st == 5) && c > kMarginMv) || ((st == 2 || st == 3) && c > kLoweredMv);
        owed_ = row && (st < 0 || st > 5 || c < 0 || (want && !hold(r)));
        return;
    }
    int st = s < 0 ? -1 : s & 7;
    if (st < 0 || st > 5) {
        if (s != said01_ && s < 0)
            fprintf(stderr, "funeos: charge REG01h unreadable\n");
        else if (s != said01_)
            fprintf(stderr, "funeos: charge REG01h reads 0x%02x\n", s);
        said01_ = s;
        return;
    }
    said01_ = -2;
    if (st >= 2 && (cell() >= 0 || blind_ < kBlindReads))
        hold(r);
}

bool Charge::hold(int t)
{
    if (stopped_ || r18() != 0x0a || !mark("held"))
        return false;
    side_ = Side::held;
    if (!stop18())
        return false;
    wait_ = kRestPolls;
    if (t >= 1 && t <= target_)
        write(stock_);
    return true;
}

bool Charge::stop18()
{
    if (w18(false) == 0x08)
        return true;
    close();
    return false;
}

void Charge::giveup()
{
    fprintf(stderr, "funeos: charge gauge unreadable %d times, charging at the stock code\n", kBlindReads);
    off(0x08);
}

void Charge::follow(bool cable)
{
    if (wait_ > 0)
        return;
    int r = r18();
    if (found_) {
        resume(r, cable);
        return;
    }
    if (r < 0)
        return;
    if (r != 0x08 && r != 0x0a) {
        unmark();
        return;
    }
    if (side_ == Side::restart) {
        if (r == 0x08)
            restart(read_target());
        else
            unmark();
        return;
    }
    if (r == 0x0a) {
        if (stopped_)
            unmark();
        else
            stop18();
        return;
    }
    held();
}

void Charge::held()
{
    int c = cell();
    if (c < 0 && blind_ >= kBlindReads) {
        giveup();
        return;
    }
    if (c < 0)
        return;
    if (c <= kReleaseMv) {
        release();
        return;
    }
    int t = read_target();
    if (t >= 1 && t < stock_ && !stopped_)
        write(stock_);
}

void Charge::watch()
{
    int r = r18();
    if (r == 0x0a)
        stop18();
    else if (r >= 0 && r != 0x08)
        unmark();
}

void Charge::decide()
{
    int r = r18();
    if (r == 0x0a) {
        if (stop18())
            wait_ = 1;
        return;
    }
    if (r >= 0 && r != 0x08) {
        unmark();
        return;
    }
    int c = r < 0 ? -1 : cell();
    if (r >= 0 && c < 0 && blind_ >= kBlindReads) {
        giveup();
        return;
    }
    int t = c < 0 ? -1 : read_target();
    if (t < 0) {
        wait_ = 1;
        return;
    }
    if (c > kMarginMv) {
        if (t >= 1 && t < stock_ && !stopped_ && !write(stock_))
            wait_ = 1;
    } else if (!stopped_) {
        restart(t);
    } else if (c <= kReleaseMv) {
        release();
    } else {
        wait_ = 1;
    }
}

void Charge::release()
{
    if (!write(target_) && !stopped_)
        return;
    close();
}

void Charge::restart(int t)
{
    if (side_ != Side::restart) {
        mark("restart");
        side_ = Side::restart;
    }
    if (t != target_ && !write(target_) && !stopped_)
        return;
    int r = r18();
    if (r == 0x0a) {
        w18(false);
    } else if (r >= 0 && r != 0x08) {
        unmark();
        return;
    }
    close();
}

void Charge::resume(int r, bool cable)
{
    found_ = r < 0;
    if (found_)
        return;
    if (r == 0x0a) {
        unmark();
        if (on_)
            check(cable, true);
        return;
    }
    if (r != 0x08) {
        unmark();
        return;
    }
    if (!on_) {
        off(r);
        return;
    }
    if (side_ == Side::restart)
        restart(read_target());
    else
        held();
}

void Charge::off(int r)
{
    found_ = r < 0;
    if (found_)
        return;
    if (r != 0x08) {
        unmark();
        restore();
        return;
    }
    if (read_target() != stock_ && !write(stock_)) {
        int t = read_target();
        bool above = t == 0 || t > target_;
        int c = above ? -1 : cell();
        if (!above && (c < 0 || c > kMarginMv))
            return;
    }
    close();
}

bool Charge::close()
{
    if (w18(true) != 0x0a)
        return false;
    unmark();
    return true;
}

void Charge::unmark()
{
    bool ok = ops_.mark_clear();
    if (!ok && !clear_)
        fprintf(stderr, "funeos: charge marker not removed\n");
    clear_ = !ok;
    side_ = Side::none;
    wait_ = 0;
    found_ = false;
}

bool Charge::mark(const char* side)
{
    bool ok = ops_.mark_write(side);
    if (!ok && !said_mark_)
        fprintf(stderr, "funeos: charge marker %s not written\n", side);
    said_mark_ = !ok;
    clear_ = clear_ && !ok;
    return ok;
}

void Charge::restore()
{
    int r = read_target();
    if (r == 3 && stock_ != 3)
        write(stock_);
}

bool Charge::write(int code)
{
    const char* s = charge_code_string(code);
    if (!s)
        return false;
    log_event("funeos: charge %.4s side %s cell %d\n", s, kSides[(int)side_], cell_);
    const char* why = nullptr;
    if (!ops_.put(s)) {
        why = "short write";
    } else {
        int r = sel(0x64);
        if (r < 0 || (r & ~7))
            why = "readback unreadable";
        else if (r != code)
            why = "readback differs";
        else
            last_ = r;
    }
    if (!why) {
        fails_ = 0;
        return true;
    }
    failed(s, why);
    return false;
}

int Charge::w18(bool on)
{
    const char* s = on ? "180a\n" : "1808\n";
    log_event("funeos: charge %.4s side %s cell %d\n", s, kSides[(int)side_], cell_);
    const char* why = nullptr;
    int r = -1;
    if (!ops_.put(s))
        why = "short write";
    else if ((r = sel(0x18)) < 0)
        why = "readback unreadable";
    else if (r != (on ? 0x0a : 0x08))
        why = "readback differs";
    if (why)
        failed(s, why);
    else if (!on)
        fails_ = 0;
    return r;
}

void Charge::failed(const char* s, const char* why)
{
    if (stopped_)
        return;
    fprintf(stderr, "funeos: charge write %.4s failed, %s\n", s, why);
    if (++fails_ < 3)
        return;
    stopped_ = true;
    fprintf(stderr, "funeos: charge writes stopped after 3 failures\n");
}

std::string speed_string(int ma)
{
    if (ma != board::kChargeFastMa && ma != board::kChargeSlowMa)
        return "";
    return std::to_string(ma * board::kChargeUnit) + "\n";
}

int speed_parse(const std::string& s)
{
    std::string t = trim(s);
    if (t.empty() || t.size() > 7 || t.find_first_not_of("0123456789") != std::string::npos)
        return -1;
    return atoi(t.c_str()) / board::kChargeUnit;
}

FileSpeedOps::FileSpeedOps(const std::string& path, WriteFn w) : path_(path), write_(w ? w : ::write) {}

bool FileSpeedOps::exists() { return access(path_.c_str(), F_OK) == 0; }

int FileSpeedOps::read() { return speed_parse(read_small(path_)); }

bool FileSpeedOps::put(const char* s)
{
    if (!s || (speed_string(board::kChargeFastMa) != s && speed_string(board::kChargeSlowMa) != s))
        return false;
    int fd = ::open(path_.c_str(), O_WRONLY | O_TRUNC | O_CLOEXEC);
    if (fd < 0)
        return false;
    size_t n = strlen(s);
    bool ok = write_(fd, s, n) == (ssize_t)n;
    ::close(fd);
    return ok;
}

int BoardSpeedOps::read()
{
    if constexpr (!*board::kAxp192Reg)
        return FileSpeedOps::read();
    int r = axp192_read(reg_, kAxp192Charge);
    return r < 0 ? -1 : kAxp192Ma[r & 15];
}

void ChargeSpeed::probe()
{
    if (!ops_.exists()) {
        log_event("funeos: charge speed unavailable, no %s\n", board::kChargeCurrent);
        return;
    }
    int r = ops_.read();
    bool known = !board::kChargeBack || r == board::kChargeFastMa || r == board::kChargeSlowMa;
    if (r < 100 || r > board::kChargeTopMa || !known) {
        fprintf(stderr, "funeos: charge speed unavailable, %s reads %d\n",
                *board::kAxp192Reg ? board::kAxp192Reg : board::kChargeCurrent, r);
        return;
    }
    avail_ = true;
}

void ChargeSpeed::start()
{
    started_ = true;
    if (avail_ && ops_.read() != pref_)
        apply();
}

void ChargeSpeed::set(int ma)
{
    int v = ma == board::kChargeSlowMa ? board::kChargeSlowMa : board::kChargeFastMa;
    if (v == pref_)
        return;
    pref_ = v;
    if (started_ && avail_)
        apply();
}

void ChargeSpeed::apply()
{
    write(pref_);
    if (!board::kChargeBack)
        return;
    again_ = clock_ms(CLOCK_BOOTTIME) + kAgainMs;
    rest_ = again_ + kChargeRestMs;
}

void ChargeSpeed::poll()
{
    if (!again_ || !avail_ || clock_ms(CLOCK_BOOTTIME) < again_)
        return;
    again_ = 0;
    write(pref_);
    rest_ = clock_ms(CLOCK_BOOTTIME) + kChargeRestMs;
}

bool ChargeSpeed::due()
{
    if (!board::kChargeBack || !avail_)
        return false;
    return clock_ms(CLOCK_BOOTTIME) < rest_ || ops_.read() != board::kChargeFastMa;
}

void ChargeSpeed::leave()
{
    if (!board::kChargeBack || !avail_)
        return;
    if (ops_.read() != board::kChargeFastMa)
        write(board::kChargeFastMa);
    avail_ = false;
}

void ChargeSpeed::write(int ma)
{
    std::string s = speed_string(ma);
    if (s.empty())
        return;
    log_event("funeos: charge speed write %d\n", ma);
    const char* why = nullptr;
    if (!ops_.put(s.c_str())) {
        why = "short write";
    } else {
        int r = ops_.read();
        if (r < 0)
            why = "readback unreadable";
        else if (r != ma)
            why = "readback differs";
    }
    if (why)
        fprintf(stderr, "funeos: charge speed write %d failed, %s\n", ma, why);
}

void ChargeCare::start()
{
    started_ = true;
    std::string v = word();
    avail_ = v == board::kChargeCareStock || v == board::kChargeCareOn || (*board::kAxp192Reg && !v.empty());
    if (!avail_) {
        fprintf(stderr, "funeos: charge limit unavailable, %s reads '%s'\n", board::kChargeCare, v.c_str());
        return;
    }
    if (v != (on_ ? board::kChargeCareOn : board::kChargeCareStock))
        apply();
}

void ChargeCare::set(bool on)
{
    if (on == on_)
        return;
    on_ = on;
    low_at_ = 0;
    if (started_ && avail_)
        apply();
}

void ChargeCare::poll(bool cable)
{
    if constexpr (*board::kAxp192Reg != 0) {
        std::string s = avail_ && on_ && cable ? read_small(status_) : "";
        size_t at = s.find("REG[0x1]=0x");
        int v = 0;
        full_ = at != std::string::npos && hex2(s, at += 11, v) && !(v & kAxp192Charging) &&
                atoi(read_small(cell_).c_str()) >= kAxp192DoneUv;
    } else {
        full_ = avail_ && on_ && trim(read_small(status_)) == "Full";
    }
}

std::string ChargeCare::word()
{
    if constexpr (*board::kAxp192Reg != 0) {
        int r = axp192_read(path_, kAxp192Charge);
        if (r < 0)
            return "";
        int v = r & kAxp192Volt;
        return v == 0 ? board::kChargeCareOn : v == kAxp192Volt420 ? board::kChargeCareStock : shown(r, "0x%02x");
    }
    return trim(read_small(path_));
}

void ChargeCare::follow(int64_t now, bool full, int mv)
{
    std::string first, last;
    if (owed_ && put(on_, last)) {
        owed_ = false;
        log_event("funeos: charge limit %s, the charger reads %s\n", on_ ? board::kChargeLimitWord : "off",
                  last.c_str());
    }
    if (!avail_ || !full || mv <= 0 || mv >= (on_ ? board::kRechargeCareMv : board::kRechargeMv)) {
        low_at_ = 0;
        return;
    }
    if (!low_at_)
        low_at_ = now;
    if (now - low_at_ < kLowMs) {
        low_mv_ = mv;
        return;
    }
    if (mv >= low_mv_ || (again_at_ && now - again_at_ < kAgainMs))
        return;
    low_at_ = 0;
    again_at_ = now;
    bool ok = put(!on_, first);
    owed_ = !put(on_, last);
    if (ok && !owed_)
        log_event("funeos: charge starts again, full at %d mv\n", mv);
    else
        fprintf(stderr, "funeos: charge not started again at %d mv, the charger reads '%s' then '%s'\n", mv,
                first.c_str(), last.c_str());
}

bool ChargeCare::put(bool on, std::string& got)
{
    bool ok;
    if constexpr (*board::kAxp192Reg != 0)
        ok = axp192_limit(path_, on);
    else
        ok = node_write(path_, on ? board::kChargeCareOn : board::kChargeCareOff);
    got = word();
    return ok && got == (on ? board::kChargeCareOn : board::kChargeCareStock);
}

void ChargeCare::apply()
{
    std::string v;
    const char* want = on_ ? board::kChargeLimitWord : "off";
    owed_ = !put(on_, v);
    if (!owed_)
        log_event("funeos: charge limit %s, the charger reads %s\n", want, v.c_str());
    else
        fprintf(stderr, "funeos: charge limit %s not set, the charger reads '%s'\n", want, v.c_str());
}

void ChargeStop::open()
{
    avail_ = access(path_.c_str(), F_OK) == 0;
    if (!avail_) {
        fprintf(stderr, "funeos: charge limit unavailable, no %s\n", board::kChargeStop);
        return;
    }
    stopped_ = true;
    put(true, 0);
}

void ChargeStop::start(bool cable, int mv)
{
    started_ = true;
    std::string side;
    full_ = charge_mark_read(mark_, &side);
    poll(cable, mv);
}

void ChargeStop::set(bool on, bool cable, int mv)
{
    if (on == on_)
        return;
    on_ = on;
    poll(cable, mv);
}

void ChargeStop::poll(bool cable, int mv)
{
    if (!started_ || !avail_)
        return;
    int64_t now = clock_ms(CLOCK_BOOTTIME);
    bool seen = mv >= kCellMinMv && mv <= kCellMaxMv;
    blind_ = seen ? 0 : blind_ + 1;
    if (full_ && on_ && blind_ == kBlindReads)
        fprintf(stderr, "funeos: charge limit off until the cell voltage reads, %d reads failed\n", kBlindReads);
    high_ = seen && mv >= board::kChargeStopMv ? high_ + 1 : 0;
    bool low = seen && mv < board::kChargeStartMv && now - held_at_ >= kHoldMs;
    if (full_ && (!on_ || blind_ >= kBlindReads || low))
        hold(false);
    else if (!full_ && on_ && cable && high_ >= kHighReads) {
        hold(true);
        held_at_ = now;
    }
    bool stop = full_ && cable;
    if (stop && !stopped_ && seen)
        put(false, mv);
    else if (!stop && (stopped_ || owed_))
        put(true, mv);
    follow(now, cable, mv);
}

bool ChargeStop::due() const
{
    return avail_ && (stopped_ || owed_ || clock_ms(CLOCK_BOOTTIME) < rest_);
}

void ChargeStop::leave()
{
    if (!avail_)
        return;
    if (stopped_ || owed_)
        put(true, 0);
    avail_ = false;
}

void ChargeStop::hold(bool full)
{
    bool ok = full ? charge_mark_write(mark_, "held") : charge_mark_clear(mark_);
    full_ = full && ok;
    if (!ok && !said_mark_)
        fprintf(stderr, "funeos: charge marker not %s\n", full ? "written" : "removed");
    said_mark_ = !ok;
}

void ChargeStop::put(bool on, int mv)
{
    if (!node_write(path_, on ? "1\n" : "0\n")) {
        if (!said_)
            fprintf(stderr, "funeos: charge enable %d not written: %s\n", on, strerror(errno));
        said_ = true;
        return;
    }
    said_ = false;
    again_ = on && owed_;
    owed_ = false;
    stopped_ = !on;
    put_mv_ = mv;
    follow_at_ = clock_ms(CLOCK_BOOTTIME) + kFollowMs;
    rest_ = clock_ms(CLOCK_BOOTTIME) + kChargeRestMs;
    log_event("funeos: charge enable %d written, cell %s mv\n", on, shown(mv > 0 ? mv : -1, "%d").c_str());
}

void ChargeStop::follow(int64_t now, bool cable, int mv)
{
    if (!cable)
        follow_at_ = 0;
    if (!follow_at_ || now < follow_at_)
        return;
    follow_at_ = 0;
    std::string v = trim(read_small(status_));
    if (v == "Discharging")
        return;
    if (stopped_ ? v == "Not charging" && mv <= put_mv_ : v == "Charging" || v == "Full") {
        log_event("funeos: charge enable %d, the charger reads %s, cell %d mv\n", !stopped_, v.c_str(), mv);
        return;
    }
    fprintf(stderr, "funeos: charge enable %d not followed, the charger reads '%s', cell %d then %d mv\n", !stopped_,
            v.c_str(), put_mv_, mv);
    owed_ = !stopped_ && !again_;
}

namespace {

using RegValues = std::array<int, kRegCount>;

RegValues reg_none()
{
    RegValues r;
    r.fill(-1);
    return r;
}

void reg_line(const char* s, RegValues& got)
{
    static constexpr char kHead[] = "value  i=";
    const char* at = strstr(s, kHead);
    if (!at)
        return;
    at += sizeof kHead - 1;
    char* end;
    long r = strtol(at, &end, 16);
    if (end == at || r < 0 || r >= kRegCount)
        return;
    at = end + strspn(end, " =");
    long v = strtol(at, &end, 16);
    if (end != at && v >= 0 && v <= 0xff)
        got[(size_t)r] = (int)v;
}

int kmsg_end(const std::string& path)
{
    int fd = ::open(path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd >= 0 && ::lseek(fd, 0, SEEK_END) < 0) {
        ::close(fd);
        return -1;
    }
    return fd;
}

RegValues reg_seen(int kmsg, int wait)
{
    char b[8192];
    RegValues got = reg_none();
    int64_t until = clock_ms(CLOCK_MONOTONIC) + kRegSeenMs;
    for (int64_t left = kRegSeenMs; left > 0; left = until - clock_ms(CLOCK_MONOTONIC)) {
        ssize_t n = ::read(kmsg, b, sizeof b - 1);
        if (n > 0) {
            b[n] = 0;
            reg_line(b, got);
            continue;
        }
        if (n < 0 && (errno == EINTR || errno == EPIPE))
            continue;
        if (n == 0 || errno != EAGAIN || got[(size_t)wait] >= 0)
            break;
        pollfd p{kmsg, POLLIN, 0};
        ::poll(&p, 1, (int)left);
    }
    return got;
}

RegValues reg_dump(const ChargeRegs::Paths& p)
{
    RegValues got = reg_none();
    int kmsg = kmsg_end(p.kmsg);
    if (kmsg < 0)
        return got;
    int fd = ::open(p.regs.c_str(), O_RDONLY | O_CLOEXEC);
    char b[64];
    if (fd >= 0 && ::read(fd, b, sizeof b) >= 0)
        got = reg_seen(kmsg, kRegTemp);
    if (fd >= 0)
        ::close(fd);
    ::close(kmsg);
    return got;
}

bool reg_write(const ChargeRegs::Paths& p, const RegWrite& w, const std::string& what, bool& went, bool quiet = false,
               int tries = kRegTries)
{
    went = false;
    for (int n = 1; n <= tries; n++) {
        int kmsg = kmsg_end(p.kmsg);
        errno = 0;
        bool ok = node_write(p.regs, w.text);
        int err = errno;
        int got = ok && kmsg >= 0 ? reg_seen(kmsg, w.reg)[(size_t)w.reg] : -1;
        if (kmsg >= 0)
            ::close(kmsg);
        went = went || ok;
        if (got >= 0 && (got & w.mask) == w.value) {
            log_event("funeos: charge %s, the charger reads %02x\n", what.c_str(), got);
            return true;
        }
        if (!ok) {
            if (!quiet)
                fprintf(stderr, "funeos: charge %s not written, %s\n", what.c_str(),
                        err ? strerror(err) : "short write");
            return false;
        }
        if (got >= 0) {
            if (!quiet)
                fprintf(stderr, "funeos: charge %s not taken, the charger reads %02x\n", what.c_str(), got);
            return false;
        }
        if (!quiet)
            fprintf(stderr, "funeos: charge %s written, not seen in the kernel log, try %d of %d\n", what.c_str(), n,
                    tries);
    }
    return false;
}

int node_number(const std::string& path)
{
    std::string v = trim(read_small(path));
    return v.empty() || !isdigit((unsigned char)v[0]) ? -1 : atoi(v.c_str());
}

struct UsbPlug {
    bool found = false, reset = false, gap = false;
    int connects = 0;
};

UsbPlug usb_plug(const std::string& path)
{
    UsbPlug u;
    int fd = ::open(path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0)
        return u;
    char b[8192];
    for (bool end = false; !end;) {
        ssize_t n = ::read(fd, b, sizeof b - 1);
        if (n > 0) {
            b[n] = 0;
            if (strstr(b, "*vbus detect*")) {
                u = UsbPlug{};
                u.found = true;
            } else if (strstr(b, ";USB RESET")) {
                u.reset = true;
            } else if (strstr(b, "*soft connect!!!*")) {
                u.connects++;
            }
        } else if (n < 0 && errno == EPIPE) {
            u.gap = true;
        } else if (n == 0 || errno != EINTR) {
            end = true;
            u.gap = u.gap || n == 0 || errno != EAGAIN;
        }
    }
    ::close(fd);
    return u;
}

bool reg_input_known(int value)
{
    return std::find(std::begin(kRegInputs), std::end(kRegInputs), value) != std::end(kRegInputs);
}

int reg_input_ma(int value) { return 100 + (value & 0x3f) * 50; }

std::string boot_id() { return trim(read_small("/proc/sys/kernel/random/boot_id")); }

bool back_marked(const std::string& path)
{
    std::string id = boot_id();
    return !id.empty() && trim(read_small(path)) == id;
}

void reg_mark(bool& v, const std::string& path, bool on)
{
    if (v == on)
        return;
    v = on;
    if (!(on ? charge_mark_write(path, "on") : charge_mark_clear(path)))
        fprintf(stderr, "funeos: %s not %s\n", path.c_str(), on ? "written" : "removed");
}

}

bool bridge_reads(const std::string& path, const char* mode) { return atoi(read_small(path).c_str()) == atoi(mode); }

class ChargeRegs::Work {
public:
    explicit Work(const Paths& p)
        : p_(p), limited_(access(p.limit_mark.c_str(), F_OK) == 0), slowed_(access(p.slow_mark.c_str(), F_OK) == 0),
          off_(access(p.off_mark.c_str(), F_OK) == 0)
    {
        if (access(p.bridge_mark.c_str(), F_OK) != 0)
            return;
        back_ = back_marked(p.bridge_mark);
        if (!back_)
            back_clear();
    }
    void step(const Ask& a);
    bool full() const { return on_ && rest_ >= kRegReads; }
    bool owed() const { return slowed_ && (off_ || !slow_); }
    bool back_owed() const { return back_ && !bridge_; }
    bool back_due() const { return back_; }
    bool judging() const { return judge_; }
    BridgeCharge bridge() const
    {
        return !bridge_ ? BridgeCharge::Off
               : held_  ? BridgeCharge::Ready
               : away_  ? BridgeCharge::NoHost
                        : BridgeCharge::Failed;
    }

private:
    void test_off();
    void test_once();
    void judge();
    void put_limit();
    void put_fast();
    void put_slow(int ma);
    void give_up();
    void bridge_in();
    void put_back();
    void back_clear();

    const Paths& p_;
    bool first_ = true, on_ = false, slow_ = false, bridge_ = false, cable_ = true, again_ = false, limited_, slowed_,
         off_, back_ = false, held_ = false, away_ = false, judge_ = false;
    int slow_n_ = 0, over_ = 0, rest_ = 0, back_n_ = 0, test_left_ = kUnread, tests_ = 0;
    int64_t slow_at_ = 0, fast_at_ = 0, plug_at_ = 0, quiet_to_ = 0;
};

void ChargeRegs::Work::step(const Ask& a)
{
    bool first = std::exchange(first_, false), limit = first || a.on != on_, speed = first || a.slow != slow_;
    bool out = a.out || !a.cable || !cable_, back = bridge_ && !a.bridge;
    bool plug = a.cable && (a.out || !cable_);
    on_ = a.on;
    slow_ = a.slow;
    cable_ = a.cable;
    if (first || plug) {
        int64_t now = clock_ms(CLOCK_BOOTTIME);
        tests_ = now - plug_at_ < kRegTestGapMs ? tests_ : 0;
        plug_at_ = now;
        test_off();
    }
    judge_ = cable_ && (judge_ || first || plug);
    if (out) {
        again_ = again_ || off_;
        reg_mark(slowed_, p_.slow_mark, false);
        reg_mark(off_, p_.off_mark, false);
    }
    bool in = a.bridge && !bridge_;
    bridge_ = a.bridge;
    if (a.out || back)
        back_n_ = 0;
    if (a.mode_off && !bridge_ && !node_write(p_.bridge_mode, board::kBridgeOff))
        fprintf(stderr, "funeos: %s not written\n", p_.bridge_mode.c_str());
    if (back_owed() && (back || first || a.poll) && bridge_reads(p_.bridge_mode, board::kBridgeOff))
        put_back();
    if (in)
        bridge_in();
    if (out || speed) {
        over_ = slow_n_ = 0;
        slow_at_ = fast_at_ = 0;
    }
    if (out || limit || bridge_)
        rest_ = 0;
    if (!off_ && (limit || (again_ && cable_))) {
        again_ = false;
        if (on_ || limited_)
            put_limit();
    }
    if (owed())
        put_fast();
    if (a.poll && judge_)
        judge();
    if (!a.poll || !cable_ || bridge_ || (!on_ && !slow_))
        return;
    int ma = speed_parse(read_small(p_.now));
    if (slow_ && !off_)
        put_slow(ma);
    if (!on_)
        return;
    std::string v = trim(read_small(p_.status));
    rest_ = (v == "Full" && ma <= 0) || (v == "Not charging" && ma == 0) ? rest_ + 1 : 0;
}

void ChargeRegs::Work::test_off()
{
    int got = reg_dump(p_)[(size_t)kRegTestOff.reg], set = got < 0 ? got : got & kRegTestOff.mask;
    if (set != kRegTestOff.value && set != kRegTestOn) {
        if (std::exchange(test_left_, set) != set)
            fprintf(stderr, "funeos: charge line test left as it is, the charger reads 02 %s\n",
                    shown(got, "%02x").c_str());
        return;
    }
    test_left_ = kUnread;
    bool went;
    if (set == kRegTestOn)
        reg_write(p_, kRegTestOff, "line test off", went);
}

void ChargeRegs::Work::judge()
{
    int64_t ms = clock_ms(CLOCK_BOOTTIME) - plug_at_;
    if (ms < kVerdictMs)
        return;
    int verdict = node_number(p_.verdict);
    bool rest = !bridge_ && !back_;
    if (verdict == kVerdictUsb || verdict == kVerdictCdp) {
        judge_ = false;
    } else if (verdict == kVerdictWall && rest) {
        judge_ = false;
        test_once();
    } else if (ms >= kVerdictEndMs) {
        judge_ = false;
        log_event("funeos: charge line test not done, %s, the usb driver reads %s\n",
                  rest ? "no verdict on the cable" : "usb audio is on", shown(verdict, "%d").c_str());
    }
}

void ChargeRegs::Work::test_once()
{
    RegValues r = reg_dump(p_);
    int got = r[(size_t)kRegTestOff.reg], port = r[(size_t)kRegPort];
    int64_t now = clock_ms(CLOCK_BOOTTIME);
    if ((port >= 0 && port >> kRegPortShift) || now < quiet_to_)
        return;
    UsbPlug u = usb_plug(p_.kmsg);
    const char* doubt = got < 0 || (got & kRegTestOff.mask) != kRegTestOff.value ? "the test is not off"
                        : port < 0                                               ? "the port type is not read"
                        : !u.found                                               ? "no plug in the kernel log"
                        : u.reset                                                ? "a usb reset since the plug"
                        : u.gap                                                  ? "the kernel log has a gap"
                                                                                 : nullptr;
    if (!doubt && tests_ >= kRegTestMost) {
        doubt = "3 tests at plugs less than a minute apart, none for 10 minutes";
        quiet_to_ = now + kRegTestQuietMs;
        tests_ = 0;
    }
    if (doubt) {
        log_event("funeos: charge line test not done, %s, the charger reads 02 %s\n", doubt,
                  shown(got, "%02x").c_str());
        return;
    }
    tests_++;
    bool went;
    reg_write(p_, kRegTestOnce, "line test once, wall charger", went, false, 1);
    usleep((useconds_t)kRegTestMs * 1000);
    got = reg_dump(p_)[(size_t)kRegTestOff.reg];
    if (got >= 0 && (got & kRegTestOff.mask) == kRegTestOff.value)
        return;
    fprintf(stderr, "funeos: charge line test not over after %d ms, the charger reads 02 %s\n", (int)kRegTestMs,
            shown(got, "%02x").c_str());
    reg_write(p_, kRegTestOff, "line test off", went);
}

void ChargeRegs::Work::put_limit()
{
    if (on_)
        reg_mark(limited_, p_.limit_mark, true);
    bool went;
    if (!reg_write(p_, on_ ? kRegLimitOn : kRegLimitOff,
                   std::string("limit ") + (on_ ? board::kChargeLimitWord : "off"), went))
        give_up();
    else if (!on_)
        reg_mark(limited_, p_.limit_mark, false);
}

void ChargeRegs::Work::put_fast()
{
    int64_t now = clock_ms(CLOCK_BOOTTIME);
    if (fast_at_ && now - fast_at_ < kRegWarmMs)
        return;
    fast_at_ = now;
    RegValues r = reg_dump(p_);
    int set = r[(size_t)kRegFast.reg], temp = r[kRegTemp] < 0 ? -1 : r[kRegTemp] & kRegTempMask;
    if (set >= 0 && set != kRegSlow.value) {
        log_event("funeos: charge speed %d ma not needed, the charger reads %02x\n", board::kChargeFastMa, set);
        reg_mark(slowed_, p_.slow_mark, false);
        return;
    }
    if (set < 0 || temp <= kRegWarm) {
        log_event("funeos: charge speed %d ma waits, the charger's temperature reads %s\n", board::kChargeFastMa,
                  shown(temp, "%02x").c_str());
        return;
    }
    bool went;
    bool ok = reg_write(p_, kRegFast, "speed " + std::to_string(board::kChargeFastMa) + " ma", went);
    if (ok || off_)
        reg_mark(slowed_, p_.slow_mark, false);
    else
        give_up();
}

void ChargeRegs::Work::put_slow(int ma)
{
    if (ma <= kRegOverMa) {
        over_ = 0;
        slow_n_ = ma < 0 || slow_n_ > kRegSlowMax ? slow_n_ : 0;
        return;
    }
    int64_t now = clock_ms(CLOCK_BOOTTIME);
    if (++over_ < kRegReads || slow_n_ > kRegSlowMax || (slow_at_ && now - slow_at_ < kRegSlowGapMs))
        return;
    if (++slow_n_ > kRegSlowMax) {
        fprintf(stderr, "funeos: charge speed %d ma has no effect, still %d ma, not written again until a new plug\n",
                board::kChargeSlowMa, ma);
        return;
    }
    bool had = slowed_, went;
    reg_mark(slowed_, p_.slow_mark, true);
    over_ = 0;
    slow_at_ = now;
    if (reg_write(p_, kRegSlow,
                  "speed " + std::to_string(board::kChargeSlowMa) + " ma at " + std::to_string(ma) + " ma", went))
        return;
    if (!went && !had)
        reg_mark(slowed_, p_.slow_mark, false);
    give_up();
}

void ChargeRegs::Work::give_up()
{
    fprintf(stderr, "funeos: charge limit and speed are off until a new plug\n");
    bool went;
    if (reg_write(p_, kRegLimitOff, "limit off", went))
        reg_mark(limited_, p_.limit_mark, false);
    reg_mark(off_, p_.off_mark, true);
    fast_at_ = 0;
    if (slowed_)
        put_fast();
}

void ChargeRegs::Work::back_clear()
{
    back_ = false;
    if (!charge_mark_clear(p_.bridge_mark))
        fprintf(stderr, "funeos: %s not removed\n", p_.bridge_mark.c_str());
}

void ChargeRegs::Work::bridge_in()
{
    held_ = away_ = false;
    if (back_) {
        fprintf(stderr, "funeos: usb audio not started, the charger is not back from the last time\n");
        return;
    }
    int verdict = node_number(p_.verdict);
    if (verdict >= 0 && verdict != kVerdictUsb && verdict != kVerdictCdp) {
        away_ = true;
        log_event("funeos: usb audio waits, no usb host on this cable, the usb driver reads %d\n", verdict);
        return;
    }
    if (verdict >= 0 && clock_ms(CLOCK_BOOTTIME) - plug_at_ < kVerdictMs) {
        UsbPlug u = usb_plug(p_.kmsg);
        if (!u.found || (!u.reset && (u.connects || u.gap))) {
            away_ = true;
            log_event("funeos: usb audio waits, no usb reset since the plug, the usb driver reads %d\n", verdict);
            return;
        }
    }
    RegValues r = reg_dump(p_);
    int input = r[(size_t)kRegInput.reg], charge = r[(size_t)kRegCharge.reg];
    if (verdict < 0 || !reg_input_known(input) || charge != kRegCharge.value) {
        fprintf(stderr, "funeos: usb audio not started, the charger reads 00 %s, 03 %s, the usb driver %s\n",
                shown(input, "%02x").c_str(), shown(charge, "%02x").c_str(), shown(verdict, "%d").c_str());
        return;
    }
    if (!charge_mark_write(p_.bridge_mark, boot_id().c_str()) || !back_marked(p_.bridge_mark)) {
        fprintf(stderr, "funeos: usb audio not started, %s not written\n", p_.bridge_mark.c_str());
        back_clear();
        return;
    }
    back_ = held_ = true;
    judge_ = false;
    back_n_ = 0;
    log_event("funeos: charger before usb audio, input %d ma, 00 %02x, 03 %02x, the usb driver %d\n",
              reg_input_ma(input), input, charge, verdict);
}

void ChargeRegs::Work::put_back()
{
    held_ = false;
    if (++back_n_ > kRegBackMax && back_n_ % kRegBackMax)
        return;
    bool quiet = back_n_ > kRegBackMax;
    RegValues r = reg_dump(p_);
    int now = r[(size_t)kRegInput.reg], on = r[(size_t)kRegCharge.reg];
    bool went, whole = now >= 0 && on >= 0;
    bool charge = whole && (on == kRegCharge.value || reg_write(p_, kRegCharge, "enable 1", went, quiet));
    bool input = whole && (reg_input_known(now) || reg_write(p_, kRegInput, "input 500 ma", went, quiet));
    if (input && charge) {
        log_event("funeos: charger back after usb audio\n");
        back_clear();
        return;
    }
    if (!quiet)
        fprintf(stderr, "funeos: charger not back after usb audio, try %d%s\n", back_n_,
                back_n_ < kRegBackMax ? "" : ", the next tries are slower and not logged");
}

struct ChargeRegs::Shared {
    Paths p;
    std::mutex mu;
    std::condition_variable cv;
    Ask ask;
    bool asked = false, busy = false, quit = false;
    std::atomic<bool> full{false}, owed{false}, back{false};
    std::atomic<BridgeCharge> bridge{BridgeCharge::Off};
};

ChargeRegs::~ChargeRegs()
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
        th_.detach();
    else
        th_.join();
}

void ChargeRegs::start(bool cable)
{
    if (s_)
        return;
    if (access(p_.regs.c_str(), W_OK) != 0) {
        fprintf(stderr, "funeos: charge limit and speed unavailable, %s: %s\n", p_.regs.c_str(), strerror(errno));
        return;
    }
    s_ = std::make_shared<Shared>();
    s_->p = p_;
    ask_.cable = cable;
    th_ = std::thread(run, s_);
    post();
}

void ChargeRegs::limit(bool on)
{
    if (on == ask_.on)
        return;
    ask_.on = on;
    post();
}

void ChargeRegs::speed(int ma)
{
    bool slow = ma == board::kChargeSlowMa;
    if (slow == ask_.slow)
        return;
    ask_.slow = slow;
    post();
}

bool ChargeRegs::bridge(bool on)
{
    if (!s_)
        return false;
    if (on != ask_.bridge) {
        ask_.bridge = on;
        s_->bridge.store(BridgeCharge::Going);
        post();
    }
    return true;
}

void ChargeRegs::bridge_off()
{
    ask_.mode_off = true;
    post();
}

BridgeCharge ChargeRegs::bridge_state() const { return s_ ? s_->bridge.load() : BridgeCharge::Failed; }

bool ChargeRegs::back_due() const { return s_ && s_->back.load(); }

void ChargeRegs::tick(bool cable, bool poll)
{
    if (!s_)
        return;
    bool turned = cable != ask_.cable;
    ask_.cable = cable;
    ask_.out = turned && !cable;
    ask_.poll = poll && (s_->owed.load() || (cable && (ask_.on || ask_.slow)));
    if (turned || ask_.poll)
        post();
}

bool ChargeRegs::full() const { return s_ && ask_.on && s_->full.load(); }

void ChargeRegs::post()
{
    if (!s_)
        return;
    std::lock_guard<std::mutex> l(s_->mu);
    ask_.out = ask_.out || s_->ask.out;
    ask_.poll = ask_.poll || s_->ask.poll;
    ask_.mode_off = ask_.mode_off || s_->ask.mode_off;
    s_->ask = ask_;
    ask_.out = ask_.poll = ask_.mode_off = false;
    s_->asked = true;
    s_->cv.notify_all();
}

void ChargeRegs::run(std::shared_ptr<Shared> s)
{
    Work w(s->p);
    std::unique_lock<std::mutex> l(s->mu);
    for (;;) {
        s->cv.wait(l, [&s] { return s->quit || s->asked; });
        if (s->quit)
            return;
        Ask a = s->ask;
        s->ask.out = s->ask.poll = s->ask.mode_off = s->asked = false;
        s->busy = true;
        l.unlock();
        w.step(a);
        s->full.store(w.full());
        s->owed.store(w.owed() || w.back_owed() || w.judging());
        s->back.store(w.back_due());
        s->bridge.store(w.bridge());
        l.lock();
        s->busy = false;
    }
}

struct UsbHold::Shared {
    Paths p;
    plat::WakeFd wake = plat::kNoWake;
    std::atomic<bool> quit{false};
    std::mutex mu;
    std::condition_variable cv;
    bool done = false;

    ~Shared()
    {
        if (plat::wake_ok(wake))
            plat::wake_close(wake);
    }
    void wait(int ms, int log = -1) const
    {
        pollfd p[2] = {{plat::wake_fd(wake), POLLIN, 0}, {log, POLLIN, 0}};
        if (::poll(p, 2, ms) > 0 && p[0].revents)
            plat::wake_drain(plat::wake_fd(wake));
    }
    bool pass(int64_t ms) const
    {
        int64_t until = clock_ms(CLOCK_MONOTONIC) + ms;
        for (int64_t left = ms; left > 0 && !quit; left = until - clock_ms(CLOCK_MONOTONIC))
            wait((int)left);
        return !quit;
    }
};

namespace {

const char* hold_end(int kmsg)
{
    char b[8192];
    for (;;) {
        ssize_t n = ::read(kmsg, b, sizeof b - 1);
        if (n > 0) {
            b[n] = 0;
            if (strstr(b, ";USB RESET"))
                return "a usb reset";
            if (strstr(b, "*vbus detect*"))
                return "a new plug";
        } else if (n == 0 || (errno != EINTR && errno != EPIPE)) {
            return nullptr;
        }
    }
}

}

bool UsbHold::hold(Shared& s)
{
    int64_t until = clock_ms(CLOCK_MONOTONIC) + kHoldLookMs;
    while (node_number(s.p.verdict) <= 0)
        if (clock_ms(CLOCK_MONOTONIC) >= until || !s.pass(kHoldStepMs))
            return false;
    if (!s.pass(kHoldConnectMs))
        return false;
    int kmsg = kmsg_end(s.p.kmsg);
    if (kmsg < 0)
        return false;
    UsbPlug u = usb_plug(s.p.kmsg);
    int64_t from = clock_ms(CLOCK_MONOTONIC);
    if (!u.found || u.gap || u.reset || u.connects != 1 || node_number(s.p.connect) != 1 ||
        !node_write(s.p.connect, "0")) {
        ::close(kmsg);
        return false;
    }
    const char* why = nullptr;
    bool out = false;
    while (!why) {
        int64_t left = from + kHoldMs - clock_ms(CLOCK_MONOTONIC);
        out = node_number(s.p.verdict) == 0;
        why = s.quit                          ? "the player's end"
              : out                           ? "the cable's end"
              : node_number(s.p.connect) == 1 ? "a new bind"
              : left <= 0                     ? "the time, no usb reset"
                                              : hold_end(kmsg);
        if (!why)
            s.wait((int)std::min(left, kHoldStepMs), kmsg);
    }
    ::close(kmsg);
    std::string udc = read_small(s.p.udc);
    bool held = node_number(s.p.connect) != 1 && (udc.empty() || !trim(udc).empty());
    int ms = (int)(clock_ms(CLOCK_MONOTONIC) - from);
    if (held && !node_write(s.p.connect, "1"))
        fprintf(stderr, "funeos: usb first connect not let go after %d ms, %s\n", ms, strerror(errno));
    else
        log_event("funeos: usb first connect held %d ms, ended by %s\n", ms, why);
    return out;
}

void UsbHold::run(std::shared_ptr<Shared> s)
{
    for (int last = node_number(s->p.online); !s->quit;) {
        int on = node_number(s->p.online);
        bool in = on == 1 && (last != 1 || node_number(s->p.verdict) == 0);
        last = on;
        if (in && hold(*s)) {
            last = 0;
            continue;
        }
        if (in)
            last = node_number(s->p.online);
        if (!s->quit)
            s->wait(-1);
    }
    std::lock_guard<std::mutex> l(s->mu);
    s->done = true;
    s->cv.notify_all();
}

void UsbHold::start()
{
    if (s_)
        return;
    auto s = std::make_shared<Shared>();
    s->p = p_;
    s->wake = plat::wake_open();
    if (!plat::wake_ok(s->wake)) {
        fprintf(stderr, "funeos: usb first connect not held, no wake: %s\n", strerror(errno));
        return;
    }
    s_ = s;
    th_ = std::thread(run, s);
}

void UsbHold::stir()
{
    if (s_)
        plat::wake_signal(s_->wake);
}

void UsbHold::stop()
{
    if (!s_)
        return;
    s_->quit = true;
    stir();
    bool done;
    {
        std::unique_lock<std::mutex> l(s_->mu);
        done = s_->cv.wait_for(l, std::chrono::milliseconds(kHoldStopMs), [this] { return s_->done; });
    }
    if (done)
        th_.join();
    else
        th_.detach();
    s_.reset();
}

}
