#include "rtc.h"

#include <cstdio>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include "../board/board.h"
#include "../lib/util.h"
#include "wall.h"

namespace fd {

bool time_fits(int64_t s, int bits)
{
    return bits >= 64 || (s >= -(INT64_C(1) << (bits - 1)) && s < (INT64_C(1) << (bits - 1)));
}

rtc_time rtc_of(int64_t s)
{
    std::tm u{};
    time_t t = (time_t)s;
    gmtime_r(&t, &u);
    rtc_time r{};
    r.tm_sec = u.tm_sec;
    r.tm_min = u.tm_min;
    r.tm_hour = u.tm_hour;
    r.tm_mday = u.tm_mday;
    r.tm_mon = u.tm_mon;
    r.tm_year = u.tm_year;
    r.tm_wday = u.tm_wday;
    r.tm_yday = u.tm_yday;
    return r;
}

int rtc_ioctl(int fd, unsigned long req, rtc_time* t) { return ioctl(fd, req, t); }

bool write_rtc(const char* dev, int64_t s, RtcIo io)
{
    int fd = open(dev, O_RDWR | O_CLOEXEC);
    if (fd < 0)
        return false;
    rtc_time r = rtc_of(s);
    bool ok = io(fd, RTC_SET_TIME, &r) == 0;
    close(fd);
    return ok;
}

bool keep_wall(int64_t s, const char* since, const std::string& keep)
{
    FILE* f = fopen(since, "re");
    if (!f)
        return false;
    long long up = -1;
    bool ok = fscanf(f, "%lld", &up) == 1 && up >= 0 && s >= up;
    fclose(f);
    std::string t = std::to_string(s - up) + "\n";
    return ok && write_atomic(keep, t.data(), t.size(), "", 0600);
}

bool set_wall(int64_t s, const char* dev, const char* since, const std::string& keep, ClockSet set, RtcIo io)
{
    if (!time_fits(s, (int)sizeof(time_t) * 8))
        return false;
    timespec ts{(time_t)s, 0};
    if (set(CLOCK_REALTIME, &ts) != 0)
        return false;
    if (write_rtc(dev, s, io)) {
        unlink(keep.c_str());
        return true;
    }
    fprintf(stderr, "funeos: rtc write to %s failed, its offset %s\n", dev,
            keep_wall(s, since, keep) ? "kept" : "not kept");
    return true;
}

int32_t host_zone_s(int64_t s)
{
    tzset();
    std::tm l{};
    time_t t = (time_t)s;
    if (!localtime_r(&t, &l))
        return 0;
    return (int32_t)l.tm_gmtoff;
}

std::tm wall_tm(int64_t s)
{
    std::tm t{};
    time_t v = (time_t)s;
    if constexpr (board::kHosted)
        localtime_r(&v, &t);
    else
        gmtime_r(&v, &t);
    return t;
}

int64_t wall_secs(std::tm t)
{
    if constexpr (board::kHosted)
        return (int64_t)mktime(&t);
    else
        return (int64_t)timegm(&t);
}

int days_in(int year, int mon)
{
    static const int kDays[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    bool leap = (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
    return mon == 1 && leap ? 29 : kDays[mon];
}

}
