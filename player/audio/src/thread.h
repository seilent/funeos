#pragma once
#include <cstdint>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

namespace fa {

inline int thread_id()
{
    return int(syscall(SYS_gettid));
}

inline void sleep_us(long us)
{
    timespec ts{us / 1000000, (us % 1000000) * 1000};
    nanosleep(&ts, nullptr);
}

constexpr uint32_t kMaxBlock = 8192;
constexpr uint32_t kHistFrames = kMaxBlock * 4;
constexpr uint32_t kMaxStreams = 256;

}
