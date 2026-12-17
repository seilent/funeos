#include "clock.h"

#include <chrono>
#include <cstdio>
#include <ctime>

#ifdef _WIN32
#include <windows.h>
#else
#include <time.h>
#endif

namespace fd::inst {

namespace {

class SystemClock : public Clock {
public:
    uint64_t now_ms() override
    {
        using namespace std::chrono;
        return (uint64_t)duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
    }

    void sleep_ms(uint64_t ms) override
    {
#ifdef _WIN32
        Sleep((DWORD)ms);
#else
        timespec t{(time_t)(ms / 1000), (long)(ms % 1000) * 1000000};
        while (nanosleep(&t, &t) != 0) {
        }
#endif
    }

    int64_t unix_s() override { return (int64_t)time(nullptr); }
};

bool utc_parts(int64_t unix_s, tm& out)
{
    time_t t = (time_t)unix_s;
#ifdef _WIN32
    return gmtime_s(&out, &t) == 0;
#else
    return gmtime_r(&t, &out) != nullptr;
#endif
}

}

Clock& system_clock()
{
    static SystemClock c;
    return c;
}

std::string utc_text(int64_t unix_s)
{
    tm t{};
    if (!utc_parts(unix_s, t))
        return "?";
    char b[80];
    snprintf(b, sizeof b, "%04d-%02d-%02dT%02d:%02d:%02dZ", t.tm_year + 1900, t.tm_mon + 1, t.tm_mday, t.tm_hour, t.tm_min,
             t.tm_sec);
    return b;
}

std::string utc_date(int64_t unix_s)
{
    tm t{};
    if (!utc_parts(unix_s, t))
        return "0000-00-00";
    char b[48];
    snprintf(b, sizeof b, "%04d-%02d-%02d", t.tm_year + 1900, t.tm_mon + 1, t.tm_mday);
    return b;
}

std::string local_date(int64_t unix_s)
{
    tm t{};
    time_t s = (time_t)unix_s;
#ifdef _WIN32
    if (localtime_s(&t, &s) != 0)
        return "0000-00-00";
#else
    if (!localtime_r(&s, &t))
        return "0000-00-00";
#endif
    char b[48];
    snprintf(b, sizeof b, "%04d-%02d-%02d", t.tm_year + 1900, t.tm_mon + 1, t.tm_mday);
    return b;
}

std::string utc_stamp(int64_t unix_s)
{
    std::string u = utc_text(unix_s), s;
    for (char c : u)
        if (c != '-' && c != ':' && c != 'Z')
            s += c == 'T' ? '-' : c;
    return s;
}

}
