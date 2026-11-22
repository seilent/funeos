#pragma once
#include <cstdint>
#include <string>
#include <sys/types.h>

#include "../../board/board.h"

#ifdef FD_PREFETCH
#include <functional>
#endif

namespace fa::prefetch {

#ifdef FD_PREFETCH
constexpr size_t kChunk = 512 << 10;
constexpr int64_t kStartMs = 2000;
constexpr int64_t kPaceMs = 50;

struct Options {
    std::string meminfo = "/proc/meminfo";
    int64_t start_ms = kStartMs, pace_ms = kPaceMs;
    std::function<ssize_t(int fd, void* buf, size_t n, off_t off)> pread;
};

void set_options(const Options& o);
void opened(const void* ra, int slot, const std::string& path);
void stop();
void closed(const void* ra, int slot);
void rotated(const void* ra);
void reading(const void* ra, int slot, int64_t pos);
void screen_off(bool off);
bool busy();
int open_fds();
pid_t tid();
uint64_t bursts();
uint64_t bytes();
#else
inline void opened(const void*, int, const std::string&) {}
inline void closed(const void*, int) {}
inline void rotated(const void*) {}
inline void reading(const void*, int, int64_t) {}
inline void screen_off(bool) {}
inline bool busy() { return false; }
inline int open_fds() { return 0; }
inline pid_t tid() { return 0; }
#endif

}
