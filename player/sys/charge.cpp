#include "charge.h"

#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <unistd.h>

#include "../board/board.h"
#include "../core/clock.h"
#include "../core/log.h"
#include "../core/logevent.h"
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
    if (r < 100 || r > board::kChargeTopMa) {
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
        write(pref_);
}

void ChargeSpeed::set(int ma)
{
    int v = ma == board::kChargeSlowMa ? board::kChargeSlowMa : board::kChargeFastMa;
    if (v == pref_)
        return;
    pref_ = v;
    if (started_ && avail_)
        write(pref_);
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

void ChargeStop::leave()
{
    if (!avail_)
        return;
    put(true, 0);
    avail_ = false;
}

void ChargeStop::hold(bool full)
{
    full_ = full;
    if (!(full ? charge_mark_write(mark_, "held") : charge_mark_clear(mark_)))
        fprintf(stderr, "funeos: charge marker not %s\n", full ? "written" : "removed");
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

}
