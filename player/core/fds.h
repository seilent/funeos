#pragma once
#include <sys/resource.h>
#include <unistd.h>

namespace fd {

inline int fd_top()
{
    rlimit rl;
    return getrlimit(RLIMIT_NOFILE, &rl) == 0 && rl.rlim_cur != RLIM_INFINITY && rl.rlim_cur < 65536
               ? (int)rl.rlim_cur
               : 65536;
}

inline void close_from(int from, int top)
{
    for (int f = from; f < top; f++)
        ::close(f);
}

}
