#include <csignal>
#include <fcntl.h>
#include <unistd.h>

#include "helper.h"

#ifdef FUNEOS_CON_TEST_SERVE
#include <cstring>
#include <string>
#include <sys/socket.h>
#include <sys/un.h>
#endif

#ifndef FD_CON
#error "funeos-con built without FD_CON"
#endif

extern const char kFdConHelperTag[];
const char kFdConHelperTag[] = "FUNECON_FD_CON_HELPER";

static int g_term_pipe = -1;
static void on_term(int)
{
    if (g_term_pipe >= 0) {
        char c = 1;
        ssize_t r = write(g_term_pipe, &c, 1);
        (void)r;
    }
}

#ifdef FUNEOS_CON_TEST_SERVE
static int test_serve(const std::string& root, const std::string& sock)
{
    unlink(sock.c_str());
    int ls = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (ls < 0)
        return 3;
    sockaddr_un a {};
    a.sun_family = AF_UNIX;
    if (sock.size() >= sizeof a.sun_path) {
        ::close(ls);
        return 3;
    }
    memcpy(a.sun_path, sock.c_str(), sock.size());
    if (bind(ls, (sockaddr*)&a, sizeof a) != 0 || listen(ls, 1) != 0) {
        ::close(ls);
        return 3;
    }
    int c = accept(ls, nullptr, nullptr);
    ::close(ls);
    if (c < 0)
        return 3;
    std::string stp = sock + ".status";
    unlink(stp.c_str());
    int st = ::open(stp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    fd::con::Env e = fd::con::real_env();
    e.root = root;
    int rc = fd::con::serve(c, st, e);
    ::close(c);
    if (st >= 0)
        ::close(st);
    return rc;
}
#endif

int main(int argc, char** argv)
{
    const char* volatile tag = kFdConHelperTag;
    if (tag[0] != 'F')
        return 9;
    signal(SIGPIPE, SIG_IGN);
#ifdef FUNEOS_CON_TEST_SERVE
    if (argc == 4 && std::string(argv[1]) == "--test-serve")
        return test_serve(argv[2], argv[3]);
#else
    (void)argc;
    (void)argv;
#endif
    for (int f = 0; f <= 2; f++)
        if (fcntl(f, F_GETFD) < 0) {
            int n = ::open("/dev/null", O_RDWR);
            if (n != f && n >= 0)
                dup2(n, f);
        }
    if (fcntl(3, F_GETFD) < 0 || fcntl(4, F_GETFD) < 0)
        return 2;
    fd::con::Env e = fd::con::real_env();
    int tp[2] = {-1, -1};
    if (pipe2(tp, O_CLOEXEC | O_NONBLOCK) == 0) {
        g_term_pipe = tp[1];
        struct sigaction sa {};
        sa.sa_handler = on_term;
        sigaction(SIGTERM, &sa, nullptr);
        e.term_fd = tp[0];
    }
    return fd::con::serve(3, 4, e);
}
