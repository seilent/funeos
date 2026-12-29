#include <cerrno>
#include <csignal>
#include <cstddef>
#include <cstdio>
#include <linux/seccomp.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <unistd.h>

#include "../core/bpf.h"
#include "lib.h"

namespace fd {

namespace {

enum Exit { kEnd = 0, kEntry = 100, kLibrary = 101, kAskForm = 102 };

constexpr long kAllowed[] = {
    SYS_recvmsg, SYS_sendmsg, SYS_write, SYS_writev, SYS_exit_group, SYS_exit, SYS_rt_sigreturn,
};

bool filter_on()
{
    constexpr size_t n = sizeof kAllowed / sizeof kAllowed[0];
    sock_filter f[5 + 2 * n];
    unsigned short k = 0;
    f[k++] = bpf_op(BPF_LD | BPF_W | BPF_ABS, (uint32_t)offsetof(seccomp_data, arch));
    f[k++] = bpf_op(BPF_JMP | BPF_JEQ | BPF_K, kAuditArch, 1, 0);
    f[k++] = bpf_op(BPF_RET | BPF_K, SECCOMP_RET_KILL);
    f[k++] = bpf_op(BPF_LD | BPF_W | BPF_ABS, (uint32_t)offsetof(seccomp_data, nr));
    for (long a : kAllowed) {
        f[k++] = bpf_op(BPF_JMP | BPF_JEQ | BPF_K, (uint32_t)a, 0, 1);
        f[k++] = bpf_op(BPF_RET | BPF_K, SECCOMP_RET_ALLOW);
    }
    f[k++] = bpf_op(BPF_RET | BPF_K, SECCOMP_RET_KILL);
    sock_fprog p;
    p.len = k;
    p.filter = f;
    return prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &p, 0, 0) == 0;
}

int take(FxAsk& a)
{
    iovec v{&a, sizeof a};
    msghdr m{};
    m.msg_iov = &v;
    m.msg_iovlen = 1;
    long n;
    do
        n = syscall(SYS_recvmsg, (long)kFxCtlFd, &m, 0L);
    while (n < 0 && errno == EINTR);
    if (n == 0 || (n < 0 && errno == ECONNRESET))
        return 0;
    return n == (long)sizeof a && !(m.msg_flags & (MSG_TRUNC | MSG_CTRUNC)) ? 1 : -1;
}

bool give(const FxReply& r)
{
    iovec v{const_cast<FxReply*>(&r), sizeof r};
    msghdr m{};
    m.msg_iov = &v;
    m.msg_iovlen = 1;
    long n;
    do
        n = syscall(SYS_sendmsg, (long)kFxCtlFd, &m, (long)MSG_NOSIGNAL);
    while (n < 0 && errno == EINTR);
    return n == (long)sizeof r;
}

bool fits(const FxAsk& a)
{
    bool low = a.rate == 44100 || a.rate == 48000;
    if (!low && a.rate != 88200 && a.rate != 96000 && a.rate != 176400 && a.rate != 192000)
        return false;
    return a.dc <= kFxDcTypes && a.vinyl <= kFxVinylTypes && (a.dsee ? low : a.dc || a.vinyl);
}

int serve(FxArea& area)
{
    uint32_t seq = 0, rate = 0;
    for (;;) {
        FxAsk a;
        int got = take(a);
        if (got == 0)
            return kEnd;
        if (got < 0 || a.magic != kFxMagic || a.seq != seq + 1)
            return kAskForm;
        FxReply r;
        r.seq = seq = a.seq;
        r.op = a.op;
        if (a.op == FxOp::Set && fits(a)) {
            rate = 0;
            r.status = fx_set(area, a, r.delay);
            if (!r.status)
                rate = a.rate;
        } else if (a.op == FxOp::Run && rate && a.frames && a.frames <= kFxFrames && a.frames % kFxBlock == 0) {
            for (uint32_t at = 0; at < a.frames && !r.status; at += kFxBlock) {
                if (__atomic_load_n(&area.cut, __ATOMIC_RELAXED) == a.seq)
                    break;
                r.status = fx_run(area.in + at * 2, area.out + at * 2, rate);
            }
            r.frames = r.status ? 0 : a.frames;
        } else {
            return kAskForm;
        }
        if (!give(r))
            return kEnd;
    }
}

}

}

int main()
{
    using namespace fd;
    struct stat st;
    rlimit none{0, 0};
    if (geteuid() == 0 || getegid() == 0 || prctl(PR_GET_NO_NEW_PRIVS, 0, 0, 0, 0) != 1 ||
        prctl(PR_SET_DUMPABLE, 0, 0, 0, 0) != 0 || signal(SIGPIPE, SIG_IGN) == SIG_ERR ||
        setrlimit(RLIMIT_CORE, &none) != 0 || fstat(kFxAreaFd, &st) != 0 || st.st_size != (off_t)sizeof(FxArea)) {
        fprintf(stderr, "funeos-fx: not started by the player\n");
        return kEntry;
    }
    void* m = mmap(nullptr, sizeof(FxArea), PROT_READ | PROT_WRITE, MAP_SHARED, kFxAreaFd, 0);
    if (m == MAP_FAILED || !fx_lib_open(kFxLibFd))
        return kLibrary;
    close(kFxLibFd);
    close(kFxAreaFd);
    if (setrlimit(RLIMIT_NOFILE, &none) != 0 || !filter_on()) {
        fprintf(stderr, "funeos-fx: its call filter did not go on, errno %d\n", errno);
        return kEntry;
    }
    if (!give(FxReply{}))
        return kEnd;
    _exit(serve(*static_cast<FxArea*>(m)));
}
