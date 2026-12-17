#pragma once
#include <cstdint>
#include <string>

namespace fd::inst {

class Clock {
public:
    virtual ~Clock() = default;
    virtual uint64_t now_ms() = 0;
    virtual void sleep_ms(uint64_t ms) = 0;
    virtual int64_t unix_s() = 0;
};

Clock& system_clock();
std::string utc_text(int64_t unix_s);
std::string utc_date(int64_t unix_s);
std::string local_date(int64_t unix_s);
std::string utc_stamp(int64_t unix_s);

}
