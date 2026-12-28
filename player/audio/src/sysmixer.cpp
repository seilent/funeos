#include "alsa.h"
#include "engine.h"
#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <unistd.h>

namespace fa {

namespace {

constexpr int kPowerTries = 10, kPowerStepUs = 100000;

int read_attr(int fd)
{
    char b[16] = {};
    return fd >= 0 && pread(fd, b, sizeof b - 1, 0) > 0 ? atoi(b) : -1;
}

bool mode_bridged()
{
    int f = ::open((std::string(fd::board::kCodecSys) + "/" + fd::board::kBridgeNode).c_str(), O_RDONLY | O_CLOEXEC);
    int v = read_attr(f);
    if (f >= 0)
        close(f);
    return v == atoi(fd::board::kBridgeOn);
}

int write_attr(int fd, int value)
{
    char b[16];
    int n = snprintf(b, sizeof b, "%d\n", value);
    if (fd < 0)
        return EBADF;
    ssize_t w = write(fd, b, size_t(n));
    return w == n ? 0 : w < 0 ? errno : EIO;
}

}

SysMixer::SysMixer(unsigned) { open(); }

SysMixer::~SysMixer()
{
    for (int f : fd_)
        if (f >= 0)
            close(f);
}

bool SysMixer::open()
{
    if (ok_ || !fd::board::kPcmCleared)
        return ok_;
    std::string dir = fd::board::kCodecSys;
    if (access(dir.c_str(), F_OK) != 0)
        return false;
    bool all = true;
    for (int a = 0; a < AttrCount; a++) {
        if (*kAttrNames[a])
            fd_[a] = ::open((dir + "/" + kAttrNames[a]).c_str(), O_RDWR | O_CLOEXEC);
        all = all && (fd_[a] >= 0 || !*kAttrNames[a]);
    }
    if (fd::board::kMixerStrict && !all) {
        fprintf(stderr, "funeos: mixer controls missing on %s\n", fd::board::kName);
        for (int& f : fd_) {
            if (f >= 0)
                close(f);
            f = -1;
        }
        return false;
    }
    port_found_ = read_attr(fd_[AttrPort]);
    if (fd::board::kDacBridge)
        bridged_ = mode_bridged();
    ok_ = true;
    return true;
}

bool SysMixer::send(Attr a, int value)
{
    if (set_[a] == value)
        return true;
    int e = write_attr(fd_[a], value);
    if (e && e != err_[a])
        fprintf(stderr, "funeos: codec %s/%s write %d failed: %s\n", fd::board::kCodecSys, kAttrNames[a], value,
                strerror(e));
    err_[a] = e;
    set_[a] = e ? -1 : value;
    return !e;
}

bool SysMixer::put(Attr a, int value)
{
    want_[a] = value;
    bool codec = a == AttrVolume || a == AttrBalance || a == AttrMute || a == AttrFilter || a == AttrGain;
    if (codec && has_power() && !powered())
        return true;
    return send(a, value);
}

bool SysMixer::powered()
{
    if (read_attr(fd_[AttrPower]) != 1) {
        on_ = false;
        return false;
    }
    if (on_)
        return true;
    set_[AttrMute] = set_[AttrHardMute] = -1;
    bool ok = true;
    for (Attr a : {AttrGain, AttrBalance, AttrVolume, AttrFilter}) {
        set_[a] = -1;
        if (want_[a] >= 0)
            ok = send(a, want_[a]) && ok;
    }
    on_ = ok;
    return ok;
}

bool SysMixer::power_on()
{
    if (!ok_ || (*fd::board::kCodecGain && !put(AttrGain, 1)))
        return false;
    int p = read_attr(fd_[AttrPower]);
    for (int n = 0; p == 0 && n <= kPowerTries; n++) {
        if (n)
            usleep(kPowerStepUs);
        on_ = false;
        set_[AttrPower] = -1;
        if (!put(AttrPower, 1))
            return false;
        p = read_attr(fd_[AttrPower]);
    }
    if (p != 1)
        fprintf(stderr, "funeos: codec %s/%s reads %d, not powered on after %d ms\n", fd::board::kCodecSys,
                fd::board::kCodecPower, p, p ? 0 : kPowerTries * kPowerStepUs / 1000);
    return p == 1 && powered();
}

bool SysMixer::rest()
{
    if (!ok_)
        return false;
    if (!has_power())
        return fd::board::kOutputRestPort >= 0 && put(AttrPort, fd::board::kOutputRestPort);
    on_ = false;
    set_[AttrPower] = -1;
    return put(AttrPower, 0);
}

bool SysMixer::bridge(bool on)
{
    if (!fd::board::kDacBridge || (on && !power_on()))
        return false;
    const char* mode = on ? fd::board::kBridgeOn : fd::board::kBridgeOff;
    int f = ::open((std::string(fd::board::kCodecSys) + "/" + fd::board::kBridgeNode).c_str(), O_RDWR | O_CLOEXEC);
    ssize_t n = ssize_t(strlen(mode)), w = f < 0 ? -1 : write(f, mode, size_t(n));
    int e = w == n ? 0 : w < 0 ? errno : EIO, got = read_attr(f);
    if (f >= 0)
        close(f);
    bridged_ = got < 0 ? bridged_ || on : got == atoi(fd::board::kBridgeOn);
    if (e || got != atoi(mode)) {
        fprintf(stderr, "funeos: codec %s/%s %s not taken, it reads %d%s%s\n", fd::board::kCodecSys,
                fd::board::kBridgeNode, mode, got, e ? ": " : "", e ? strerror(e) : "");
        return false;
    }
    int p = read_attr(fd_[AttrPower]);
    if (on && p != 1) {
        fprintf(stderr, "funeos: codec %s/%s reads %d in its usb mode\n", fd::board::kCodecSys, fd::board::kCodecPower,
                p);
        return false;
    }
    on_ = on_ && on;
    if (!on && ok_) {
        set_[AttrMute] = set_[AttrHardMute] = -1;
        set_mute(true);
    }
    return true;
}

bool SysMixer::get_volume(int& left, int& right)
{
    int v = fd::board::kMixerReadback ? read_attr(fd_[AttrVolume]) : -1;
    if (v < 0)
        return false;
    left = right = v;
    return true;
}

bool SysMixer::set_volume(int value)
{
    return ok_ && put(AttrVolume, std::clamp(value, 0, kMaxVolume));
}

bool SysMixer::get_mute(bool& on)
{
    int v = fd::board::kMixerReadback ? read_attr(fd_[AttrMute]) : -1;
    if (v < 0)
        return false;
    on = v > 0;
    return true;
}

bool SysMixer::set_mute(bool on)
{
    if (!ok_)
        return false;
    if (bridged_) {
        if (mode_bridged())
            return true;
        bridged_ = false;
        set_[AttrMute] = set_[AttrHardMute] = -1;
    }
    if (on) {
        bool a = put(AttrMute, 1);
        bool b = !*fd::board::kCodecHardMute || put(AttrHardMute, 1);
        return a && b;
    }
    bool b = !*fd::board::kCodecHardMute || put(AttrHardMute, 0);
    bool a = put(AttrMute, 0);
    return a && b;
}

bool SysMixer::set_port(int value)
{
    if (!ok_)
        return false;
    if (value == fd::board::kOutputPortCoax && value != set_[AttrPort] && has_power())
        rest();
    return put(AttrPort, value);
}

bool SysMixer::set_filter(int value)
{
    filter_ = value;
    return ok_ && put(AttrFilter, nos_ ? fd::board::kNosFilter : value);
}

bool SysMixer::set_nos(bool on)
{
    if (!ok_ || !has_nos())
        return false;
    nos_ = on;
    return put(AttrFilter, on ? fd::board::kNosFilter : std::max(filter_, 0));
}

void SysMixer::set_balance(int half_db)
{
    if (ok_)
        put(AttrBalance, std::clamp(half_db, 0, 99) * 100 + std::clamp(-half_db, 0, 99));
}

}
