#pragma once
#include <cstdint>
#include <fcntl.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace fd {

__attribute__((no_sanitize("address", "thread", "undefined")))
inline bool close_from(int from, int keep = -1)
{
    struct Dirent64 {
        uint64_t d_ino;
        int64_t d_off;
        unsigned short d_reclen;
        unsigned char d_type;
        char d_name[1];
    };
    long pd = syscall(SYS_openat, (long)AT_FDCWD, "/proc/self/fd", (long)(O_RDONLY | O_DIRECTORY | O_CLOEXEC));
    if (pd < 0)
        return false;
    for (bool more = true; more;) {
        more = false;
        if (syscall(SYS_lseek, pd, 0L, (long)SEEK_SET) != 0) {
            syscall(SYS_close, pd);
            return false;
        }
        alignas(8) char buf[1024];
        long n;
        while ((n = syscall(SYS_getdents64, pd, buf, (long)sizeof buf)) > 0)
            for (long off = 0; off < n;) {
                const Dirent64* e = (const Dirent64*)(buf + off);
                off += e->d_reclen;
                long f = 0;
                const char* c = e->d_name;
                for (; *c >= '0' && *c <= '9'; c++)
                    f = f * 10 + (*c - '0');
                if (!*c && c != e->d_name && f >= from && f != keep && f != pd && syscall(SYS_close, f) == 0)
                    more = true;
            }
        if (n < 0) {
            syscall(SYS_close, pd);
            return false;
        }
    }
    syscall(SYS_close, pd);
    return true;
}

}
