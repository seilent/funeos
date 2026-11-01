#include "charge.h"

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <unistd.h>

#include "../core/log.h"
#include "../lib/util.h"
#include "sd.h"

namespace fd {

namespace {

const char* const kStrings[] = {"00\n", "01\n", "64\n", "6401\n", "6402\n", "6403\n", "6404\n", "6405\n"};
const char* const kSpeeds[] = {"780\n", "500\n", "300\n"};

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

AxpOps::AxpOps(const std::string& reg, const std::string& param, WriteFn w)
    : reg_(reg), param_(param), write_(w ? w : ::write)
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
    const char* sel = reg == 0x00 ? "00\n" : reg == 0x01 ? "01\n" : reg == 0x64 ? "64\n" : nullptr;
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

void Charge::start(bool cable)
{
    started_ = true;
    if (!ops_.exists()) {
        log_info("funeos: charge limit unavailable, no axp_reg\n");
        return;
    }
    stock_ = charge_param_code(ops_.param());
    avail_ = stock_ >= 1 && stock_ <= 5;
    if (!avail_) {
        fprintf(stderr, "funeos: charge limit unavailable, charge_voltage_limit gives code %d\n", stock_);
        return;
    }
    target_ = stock_ < 3 ? stock_ : 3;
    if (on_)
        check(cable);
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
    if (!started_ || !avail_)
        return;
    reset();
    last_ = -1;
    if (on)
        check(cable);
    else
        restore();
}

void Charge::cable(bool cable)
{
    done_ = false;
    if (!avail_)
        return;
    reset();
    if (on_)
        check(cable);
}

void Charge::poll(bool cable)
{
    if (avail_ && on_ && cable)
        check(cable);
}

int Charge::read_target()
{
    int r = ops_.select_read(0x64);
    if (r < 0 || (r & ~7)) {
        if (!bad_logged_)
            fprintf(stderr, "funeos: charge target unreadable\n");
        bad_logged_ = true;
        return -1;
    }
    bad_logged_ = false;
    return r;
}

void Charge::check(bool cable)
{
    int r = read_target();
    if (r >= 0)
        enforce(r);
    int s = cable ? ops_.select_read(0x01) : -1;
    done_ = s >= 0 && (s & 7) == 4;
}

void Charge::enforce(int r)
{
    if (r == 0 && !zero_logged_)
        fprintf(stderr, "funeos: charge target reads code 0 (5.0 V)\n");
    zero_logged_ = r == 0;
    if (r >= 1 && r <= target_) {
        last_ = r;
        return;
    }
    if (last_ == target_ && r != 0)
        fprintf(stderr, "funeos: charge target reverted to code %d\n", r);
    last_ = r;
    write(target_);
}

void Charge::restore()
{
    int r = read_target();
    if (r == 3 && stock_ != 3)
        write(stock_);
}

void Charge::write(int code)
{
    const char* s = charge_code_string(code);
    if (stopped_ || !s)
        return;
    log_info("funeos: charge write %.4s\n", s);
    const char* why = nullptr;
    if (!ops_.put(s)) {
        why = "short write";
    } else {
        int r = ops_.select_read(0x64);
        if (r < 0 || (r & ~7))
            why = "readback unreadable";
        else if (r != code)
            why = "readback differs";
        else
            last_ = r;
    }
    if (!why) {
        fails_ = 0;
        return;
    }
    fprintf(stderr, "funeos: charge write %.4s failed, %s\n", s, why);
    if (++fails_ < 3)
        return;
    stopped_ = true;
    fprintf(stderr, "funeos: charge writes stopped after 3 failures\n");
}

const char* speed_string(int ma)
{
    for (const char* k : kSpeeds)
        if (atoi(k) == ma)
            return k;
    return nullptr;
}

int speed_parse(const std::string& s)
{
    std::string t = trim(s);
    if (t.empty() || t.size() > 5 || t.find_first_not_of("0123456789") != std::string::npos)
        return -1;
    return atoi(t.c_str());
}

FileSpeedOps::FileSpeedOps(const std::string& path, WriteFn w) : path_(path), write_(w ? w : ::write) {}

bool FileSpeedOps::exists() { return access(path_.c_str(), F_OK) == 0; }

int FileSpeedOps::read() { return speed_parse(read_small(path_)); }

bool FileSpeedOps::put(const char* s)
{
    const char* k = nullptr;
    for (const char* x : kSpeeds)
        if (s && strcmp(s, x) == 0)
            k = x;
    if (!k)
        return false;
    int fd = ::open(path_.c_str(), O_WRONLY | O_TRUNC | O_CLOEXEC);
    if (fd < 0)
        return false;
    size_t n = strlen(k);
    bool ok = write_(fd, k, n) == (ssize_t)n;
    ::close(fd);
    return ok;
}

void ChargeSpeed::start()
{
    started_ = true;
    if (!ops_.exists()) {
        log_info("funeos: charge speed unavailable, no constant_charge_current_max\n");
        return;
    }
    int r = ops_.read();
    if (r < 100 || r > 2000) {
        fprintf(stderr, "funeos: charge speed unavailable, constant_charge_current_max reads %d\n", r);
        return;
    }
    avail_ = true;
    if (pref_ ? r != pref_ : r == 500 || r == 300)
        write(pref_ ? pref_ : normal_);
}

void ChargeSpeed::set(int ma)
{
    int v = ma == 500 || ma == 300 ? ma : 0;
    if (v == pref_)
        return;
    pref_ = v;
    if (started_ && avail_)
        write(pref_ ? pref_ : normal_);
}

void ChargeSpeed::write(int ma)
{
    const char* s = speed_string(ma);
    if (!s)
        return;
    log_info("funeos: charge speed write %d\n", ma);
    const char* why = nullptr;
    if (!ops_.put(s)) {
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

}
