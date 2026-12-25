#include "clock.h"

#include <algorithm>
#include <cstdlib>
#include <time.h>

#ifndef FUNEOS_BUILD_UTC
#define FUNEOS_BUILD_UTC 1792713600
#endif

namespace fd {

namespace {

int64_t clock_ms(clockid_t id)
{
    timespec t;
    clock_gettime(id, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

}

int64_t build_utc() { return FUNEOS_BUILD_UTC; }

NetClock::NetClock(int64_t floor_s, ClockSeam seam) : floor_(floor_s), seam_(std::move(seam)) {}

int64_t NetClock::boot() const { return seam_.boot_ms ? seam_.boot_ms() : clock_ms(CLOCK_BOOTTIME); }

int64_t NetClock::real() const { return seam_.real_ms ? seam_.real_ms() : clock_ms(CLOCK_REALTIME); }

void NetClock::set_zone(bool known, int32_t zone_s)
{
    std::lock_guard<std::mutex> l(mu_);
    zone_known_ = known;
    zone_ = zone_s;
}

bool NetClock::anchor(int64_t utc_s)
{
    if (utc_s < floor_ || utc_s > floor_ + kAheadS)
        return false;
    std::lock_guard<std::mutex> l(mu_);
    anchor_ = {true, utc_s * 1000, boot()};
    sntp_agrees_ = sntp_.on && std::llabs(at(sntp_, anchor_.boot_ms) - anchor_.utc_ms) <= kAgreeS * 1000;
    agreed_once_ = agreed_once_ || sntp_agrees_;
    return true;
}

bool NetClock::sntp(int64_t utc_ms)
{
    if (utc_ms < floor_ * 1000 || utc_ms > (floor_ + kAheadS) * 1000)
        return false;
    std::lock_guard<std::mutex> l(mu_);
    if (distrusted_)
        return false;
    sntp_ = {true, utc_ms, boot()};
    sntp_link_ = link_;
    sntp_agrees_ = anchor_.on && std::llabs(at(anchor_, sntp_.boot_ms) - utc_ms) <= kAgreeS * 1000;
    agreed_once_ = agreed_once_ || sntp_agrees_;
    return true;
}

void NetClock::new_link()
{
    std::lock_guard<std::mutex> l(mu_);
    link_++;
}

bool NetClock::bootstrap(int64_t utc_s)
{
    if (utc_s < floor_ || utc_s > floor_ + kAheadS)
        return false;
    std::lock_guard<std::mutex> l(mu_);
    boot_strap_ = {true, utc_s * 1000, boot()};
    return true;
}

ClockSource NetClock::pick(int64_t boot_now, int64_t& ms) const
{
    if (anchor_.on) {
        ms = at(anchor_, boot_now);
        return ClockSource::Anchor;
    }
    if (sntp_.on) {
        ms = at(sntp_, boot_now);
        return ClockSource::Sntp;
    }
    if (wall(ms))
        return ClockSource::Wall;
    if (boot_strap_.on) {
        ms = at(boot_strap_, boot_now);
        return ClockSource::Bootstrap;
    }
    ms = floor_ * 1000;
    return ClockSource::Floor;
}

int64_t NetClock::tls_now() const
{
    std::lock_guard<std::mutex> l(mu_);
    int64_t ms;
    pick(boot(), ms);
    return std::max(ms / 1000, floor_);
}

bool NetClock::wall(int64_t& ms) const
{
    if (!zone_known_ || distrusted_)
        return false;
    ms = real() - (int64_t)zone_ * 1000;
    return ms >= floor_ * 1000;
}

int64_t NetClock::utc_ms(ClockSource& src) const
{
    std::lock_guard<std::mutex> l(mu_);
    int64_t b = boot(), ms, w;
    if (anchor_.on && sntp_agrees_ && sntp_.boot_ms > anchor_.boot_ms) {
        src = ClockSource::Sntp;
        return at(sntp_, b);
    }
    src = pick(b, ms);
    if (src == ClockSource::Anchor || src == ClockSource::Wall)
        return ms;
    if (src == ClockSource::Floor)
        return -1;
    return wall(w) && ms <= w + kClockAheadMs ? ms : -1;
}

ClockSource NetClock::source() const
{
    std::lock_guard<std::mutex> l(mu_);
    int64_t ms;
    return pick(boot(), ms);
}

bool NetClock::tls_known() const { return source() != ClockSource::Floor; }

bool NetClock::agreed_once() const
{
    std::lock_guard<std::mutex> l(mu_);
    return agreed_once_;
}

int64_t NetClock::anchor_s() const
{
    std::lock_guard<std::mutex> l(mu_);
    return anchor_.on ? anchor_.utc_ms / 1000 : 0;
}

bool NetClock::sntp_agrees() const
{
    std::lock_guard<std::mutex> l(mu_);
    return sntp_agrees_;
}

bool NetClock::distrust()
{
    std::lock_guard<std::mutex> l(mu_);
    if (distrusted_ || anchor_.on)
        return false;
    int64_t ms;
    ClockSource s = pick(boot(), ms);
    if (s != ClockSource::Sntp && s != ClockSource::Wall && s != ClockSource::Bootstrap)
        return false;
    distrusted_ = true;
    sntp_ = Mark();
    sntp_agrees_ = false;
    boot_strap_ = Mark();
    return true;
}

int64_t NetClock::sntp_s(bool agreed) const
{
    return sntp_.on && sntp_link_ == link_ && (!agreed || sntp_agrees_) ? at(sntp_, boot()) / 1000 : -1;
}

int64_t NetClock::agreed_s() const
{
    std::lock_guard<std::mutex> l(mu_);
    return sntp_s(true);
}

int64_t NetClock::alone_s() const
{
    std::lock_guard<std::mutex> l(mu_);
    return anchor_.on ? -1 : sntp_s(false);
}

int64_t NetClock::wall_target(int64_t wall_s) const
{
    std::lock_guard<std::mutex> l(mu_);
    int64_t u = sntp_s(true);
    if (!zone_known_ || u < 0)
        return -1;
    int64_t s = u + zone_;
    return std::llabs(s - wall_s) < 2 ? -1 : s;
}

bool NetClock::sntp_off(int64_t wall_s) const
{
    std::lock_guard<std::mutex> l(mu_);
    int64_t u = sntp_s(false);
    return zone_known_ && !anchor_.on && u >= 0 && std::llabs(u + zone_ - wall_s) >= 2;
}

}
