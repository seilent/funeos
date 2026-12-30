#pragma once
#include <cstdint>
#include <fcntl.h>
#include <pthread.h>
#include <sys/eventfd.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <sys/vfs.h>
#include <time.h>
#include <unistd.h>

#define FD_PROCFS 1

namespace fd {

constexpr long kMsdosMagic = 0x4d44;
constexpr long kExfatMagic = 0x2011BAB0;
constexpr long kExt4Magic = 0xEF53;

}

namespace fd::plat {

using WakeFd = int;
constexpr WakeFd kNoWake = -1;

inline WakeFd wake_open() { return ::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC); }
inline bool wake_ok(WakeFd w) { return w >= 0; }
inline int wake_fd(WakeFd w) { return w; }
inline void wake_close(WakeFd w) { ::close(w); }

inline void wake_signal(WakeFd w)
{
    uint64_t one = 1;
    ssize_t n = ::write(w, &one, sizeof one);
    (void)n;
}

inline void wake_drain(int fd)
{
    uint64_t v;
    ssize_t n = ::read(fd, &v, sizeof v);
    (void)n;
}

inline void name_thread(pthread_t th, const char* name) { pthread_setname_np(th, name); }
inline void enter_thread(const char*, Role) {}

inline int cpu_clock(pthread_t th, clockid_t* id) { return pthread_getcpuclockid(th, id); }

inline pid_t self_tid() { return (pid_t)::syscall(SYS_gettid); }
inline int set_nice(pid_t tid, int nice) { return ::setpriority(PRIO_PROCESS, (id_t)tid, nice); }
inline int get_nice() { return ::getpriority(PRIO_PROCESS, (id_t)self_tid()); }
inline void set_io_idle(pid_t tid) { ::syscall(SYS_ioprio_set, 1, (int)tid, 3 << 13); }

inline bool on_fat(int dir, const char* name)
{
    struct statfs s;
    int r = dir == AT_FDCWD ? ::statfs(name, &s) : ::fstatfs(dir, &s);
    return r == 0 && ((long)s.f_type == kMsdosMagic || (long)s.f_type == kExfatMagic);
}

inline bool on_fat32(int fd)
{
    struct statfs s;
    return ::fstatfs(fd, &s) == 0 && (long)s.f_type == kMsdosMagic;
}

inline bool on_ext4(const char* dir)
{
    struct statfs s;
    return ::statfs(dir, &s) == 0 && (long)s.f_type == kExt4Magic;
}

inline int write_out(int fd)
{
    return ::sync_file_range(fd, 0, 0,
                             SYNC_FILE_RANGE_WAIT_BEFORE | SYNC_FILE_RANGE_WRITE | SYNC_FILE_RANGE_WAIT_AFTER);
}

inline void read_ahead(int fd, int64_t at, size_t n) { ::readahead(fd, at, n); }

constexpr unsigned kRenameNoReplace = 1;

inline long rename_noreplace(int from_dir, const char* from, int to_dir, const char* to)
{
    return ::syscall(SYS_renameat2, from_dir, from, to_dir, to, kRenameNoReplace);
}

inline ssize_t pwrite_at(int fd, const void* p, size_t n, off_t at)
{
#if defined(__aarch64__)
    return ::syscall(SYS_pwrite64, (long)fd, p, n, (long)at);
#elif defined(__mips__) || defined(__arm__)
    static_assert(__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__);
    int64_t off = at;
    return ::syscall(SYS_pwrite64, (long)fd, p, n, 0L, (long)(uint32_t)off, (long)(off >> 32));
#else
    return ::pwrite(fd, p, n, at);
#endif
}

}
