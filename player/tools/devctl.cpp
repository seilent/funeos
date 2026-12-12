#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <poll.h>
#include <string>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include "../app/ctl.h"

namespace {

int usage()
{
    fprintf(stderr, "usage: funeos-devctl get state|label|seq|playing|hold\n"
                    "       funeos-devctl wait KIND [after EPOCH:SEQ] MS\n"
                    "       funeos-devctl events after EPOCH:SEQ\n"
                    "       funeos-devctl quiet on MS | quiet off\n");
    return 2;
}

int gone(const std::string& sock)
{
    fprintf(stderr, "funeos-devctl: gone, no player listens on %s\n", sock.c_str());
    return 2;
}

bool starts(const char* p, size_t n, const char* w)
{
    size_t k = strlen(w);
    return n >= k && !memcmp(p, w, k);
}

}

int main(int argc, char** argv)
{
    if (argc < 2)
        return usage();
    std::string line;
    for (int i = 1; i < argc; i++)
        line += std::string(i > 1 ? " " : "") + argv[i];
    if (line.size() > fd::kCtlLineMax)
        return usage();
    long wait_ms = 0;
    if (!strcmp(argv[1], "wait")) {
        char* end = nullptr;
        errno = 0;
        wait_ms = strtol(argv[argc - 1], &end, 10);
        if (argc < 4 || *end || errno || wait_ms < 1 || wait_ms > fd::kDevWaitMaxMs)
            return usage();
    }
    const char* run = getenv("FUNEOS_RUN_DIR");
    std::string dir = std::string(run && *run ? run : "/tmp/funeos") + "/devctl";
    std::string sock = dir + "/" + fd::kDevSock;
    struct stat st;
    if (lstat(dir.c_str(), &st) != 0) {
        if (errno == ENOENT)
            return gone(sock);
        fprintf(stderr, "funeos-devctl: %s: %s\n", dir.c_str(), strerror(errno));
        return 2;
    }
    if (geteuid() != 0 && geteuid() != st.st_uid) {
        fprintf(stderr, "funeos-devctl: %s belongs to uid %u, run as root or that uid\n", dir.c_str(),
                (unsigned)st.st_uid);
        return 2;
    }
    sockaddr_un a{};
    if (sock.size() >= sizeof a.sun_path) {
        fprintf(stderr, "funeos-devctl: %s is over %zu bytes\n", sock.c_str(), sizeof a.sun_path - 1);
        return 2;
    }
    a.sun_family = AF_UNIX;
    memcpy(a.sun_path, sock.c_str(), sock.size() + 1);
    int s = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    if (s < 0) {
        fprintf(stderr, "funeos-devctl: socket: %s\n", strerror(errno));
        return 2;
    }
    if (connect(s, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0) {
        int e = errno;
        close(s);
        if (e == ENOENT || e == ECONNREFUSED)
            return gone(sock);
        fprintf(stderr, "funeos-devctl: %s: %s\n", sock.c_str(), strerror(e));
        return 2;
    }
    if (send(s, line.data(), line.size(), MSG_NOSIGNAL) != (ssize_t)line.size()) {
        fprintf(stderr, "funeos-devctl: %s: %s\n", sock.c_str(), strerror(errno));
        close(s);
        return 2;
    }
    std::unique_ptr<char[]> buf(new char[fd::kDevReserve + 1]);
    pollfd p{s, POLLIN, 0};
    int pr = poll(&p, 1, (int)wait_ms + 2000);
    ssize_t n = pr == 1 ? recv(s, buf.get(), fd::kDevReserve + 1, MSG_TRUNC) : -1;
    close(s);
    if (n <= 0) {
        fprintf(stderr, "funeos-devctl: no reply from %s\n", sock.c_str());
        return 2;
    }
    if ((size_t)n > fd::kDevReserve) {
        fprintf(stderr, "funeos-devctl: a reply of %zd bytes, over %zu\n", n, fd::kDevReserve);
        return 2;
    }
    fwrite(buf.get(), 1, (size_t)n, stdout);
    const char* body = buf.get();
    size_t left = (size_t)n;
    const char* sp = static_cast<const char*>(memchr(body, ' ', left));
    const char* nl = static_cast<const char*>(memchr(body, '\n', left));
    const char* colon = static_cast<const char*>(memchr(body, ':', left));
    if (colon && (!sp || colon < sp) && (!nl || colon < nl)) {
        const char* end = sp && (!nl || sp < nl) ? sp + 1 : nl ? nl : body + left;
        left -= (size_t)(end - body);
        body = end;
    }
    if (starts(body, left, "err usage") || starts(body, left, "err busy"))
        return 2;
    if (starts(body, left, "err ") || starts(body, left, "timeout") || starts(body, left, "lost "))
        return 1;
    return 0;
}
