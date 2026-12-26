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
    agree(anchor_);
    return true;
}

bool NetClock::confirm(int64_t utc_s)
{
    if (utc_s < floor_ || utc_s > floor_ + kAheadS)
        return false;
    std::lock_guard<std::mutex> l(mu_);
    if (anchor_.on || (seen_.on && sntp_agrees_))
        return false;
    int64_t b = boot(), ms;
    if (pick(b, ms) == ClockSource::Wall)
        date_doubt_ = std::llabs(ms - utc_s * 1000) > kAgreeS * 1000;
    bool was = sntp_agrees_;
    seen_ = {true, utc_s * 1000, b};
    agree(seen_);
    return sntp_agrees_ && !was;
}

bool NetClock::told(int64_t utc_s)
{
    if (utc_s < floor_ || utc_s > floor_ + kAheadS)
        return false;
    std::lock_guard<std::mutex> l(mu_);
    if (anchor_.on || seen_.on || sntp_agrees_ || sntp_s(false) < 0)
        return false;
    agree({true, utc_s * 1000, boot()});
    return sntp_agrees_;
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
    cert_doubt_ = date_doubt_ = false;
    agree(anchor_.on ? anchor_ : seen_);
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
    if (!zone_known_ || distrusted_ || wall_bad_)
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

bool NetClock::wants_sntp() const
{
    std::lock_guard<std::mutex> l(mu_);
    int64_t ms;
    ClockSource s = pick(boot(), ms);
    return s == ClockSource::Floor || (s == ClockSource::Wall && (cert_doubt_ || date_doubt_));
}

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
    if (distrusted_ || anchor_.on || (seen_.on && sntp_agrees_))
        return false;
    int64_t ms;
    ClockSource s = pick(boot(), ms);
    if (s != ClockSource::Sntp && s != ClockSource::Wall && s != ClockSource::Bootstrap)
        return false;
    if (s == ClockSource::Wall) {
        wall_bad_ = true;
        return true;
    }
    distrusted_ = true;
    sntp_ = Mark();
    sntp_agrees_ = false;
    boot_strap_ = Mark();
    return true;
}

bool NetClock::doubt()
{
    std::lock_guard<std::mutex> l(mu_);
    int64_t ms;
    if (pick(boot(), ms) != ClockSource::Wall)
        return false;
    cert_doubt_ = true;
    return true;
}

void NetClock::trust()
{
    std::lock_guard<std::mutex> l(mu_);
    cert_doubt_ = false;
}

int64_t NetClock::sntp_s(bool agreed) const
{
    return sntp_.on && sntp_link_ == link_ && (!agreed || sntp_agrees_) ? at(sntp_, boot()) / 1000 : -1;
}

void NetClock::agree(const Mark& m)
{
    sntp_agrees_ = m.on && sntp_.on && std::llabs(at(sntp_, m.boot_ms) - m.utc_ms) <= kAgreeS * 1000;
    agreed_once_ = agreed_once_ || sntp_agrees_;
    wall_bad_ = wall_bad_ && !sntp_agrees_;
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

int64_t NetClock::local_s(bool timed, bool& guess) const
{
    std::lock_guard<std::mutex> l(mu_);
    int64_t u = sntp_s(true);
    guess = !timed && u < 0;
    if (!zone_known_ || (timed && u < 0))
        return -1;
    return (u >= 0 ? u : floor_ + boot() / 1000) + zone_;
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
