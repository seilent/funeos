#pragma once
#include <cstdint>
#include <ctime>
#include <linux/rtc.h>
#include <string>

namespace fd {

using RtcIo = int (*)(int fd, unsigned long req, rtc_time* t);
using ClockSet = int (*)(clockid_t id, const timespec* ts);

bool time_fits(int64_t s, int bits);
rtc_time rtc_of(int64_t s);
int rtc_ioctl(int fd, unsigned long req, rtc_time* t);
bool write_rtc(const char* dev, int64_t s, RtcIo io);
bool keep_wall(int64_t s, const char* since, const std::string& keep);
bool set_wall(int64_t s, const char* dev, const char* since, const std::string& keep, ClockSet set, RtcIo io);
int32_t host_zone_s(int64_t s);

}
