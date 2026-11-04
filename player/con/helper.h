#pragma once
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <functional>
#include <string>
#include <sys/statvfs.h>

namespace fd::con {

struct Env {
    std::string root, shell = "/bin/sh";
    std::function<int64_t(clockid_t)> clock;
    std::function<int(const char*, struct statvfs*)> fs;
    std::function<ssize_t(void*, size_t)> random;
    std::function<ssize_t(int, void*, size_t)> readf;
    std::function<int(int)> queued;
    int64_t cap_ms = -1;
    int term_fd = -1;
};

int64_t clock_ms(clockid_t c);
int sock_queued(int family, int tiocoutq, int sndbuf);
Env real_env();
int serve(int sock, int status, const Env& e);

}
