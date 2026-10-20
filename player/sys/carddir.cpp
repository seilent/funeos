#include "carddir.h"

#include <cstdio>
#include <ctime>
#include <fcntl.h>
#include <unistd.h>

namespace fd {

int card_dirs_shared(const std::string& dir, const std::string& old)
{
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    char rel[64];
    snprintf(rel, sizeof rel, "/.funeos-probe-%d-%lld", (int)getpid(),
             (long long)ts.tv_sec * 1000000000ll + ts.tv_nsec);
    std::string p = dir + rel;
    int f = ::open(p.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
    if (f < 0)
        return -1;
    ::close(f);
    int shared = access((old + rel).c_str(), F_OK) == 0 ? 1 : 0;
    ::unlink(p.c_str());
    return shared;
}

}
