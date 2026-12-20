#include "helper.h"

#include <cerrno>
#include <csignal>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <linux/audit.h>
#include <linux/capability.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <unistd.h>

namespace fd {

namespace {

constexpr int kAskFd = 3, kBookFd = 4, kBlobFd = 5;

#ifdef SYS_getresuid32
constexpr long kSysGetresuid = SYS_getresuid32, kSysGetresgid = SYS_getresgid32;
#else
constexpr long kSysGetresuid = SYS_getresuid, kSysGetresgid = SYS_getresgid;
#endif

#if defined(__x86_64__)
constexpr uint32_t kArch = AUDIT_ARCH_X86_64;
#elif defined(__aarch64__)
constexpr uint32_t kArch = AUDIT_ARCH_AARCH64;
#elif defined(__arm__)
constexpr uint32_t kArch = AUDIT_ARCH_ARM;
#elif defined(__mips__) && defined(__MIPSEL__) && defined(_ABIO32) && _MIPS_SIM == _ABIO32
constexpr uint32_t kArch = AUDIT_ARCH_MIPSEL;
#else
#error "the read helper filter names no audit arch for this target"
#endif

constexpr long kAllowed[] = {
    SYS_read,
    SYS_write,
    SYS_pread64,
    SYS_pwrite64,
    SYS_recvmsg,
    SYS_sendmsg,
#ifdef SYS_mmap
    SYS_mmap,
#endif
#ifdef SYS_mmap2
    SYS_mmap2,
#endif
    SYS_munmap,
    SYS_mremap,
    SYS_mprotect,
    SYS_madvise,
    SYS_brk,
#ifdef SYS_clock_gettime
    SYS_clock_gettime,
#endif
#ifdef SYS_clock_gettime32
    SYS_clock_gettime32,
#endif
#ifdef SYS_clock_gettime64
    SYS_clock_gettime64,
#endif
    SYS_exit_group,
    SYS_exit,
};

constexpr size_t kAllowedN = sizeof kAllowed / sizeof kAllowed[0];

sock_filter op(uint16_t code, uint32_t k, uint8_t jt = 0, uint8_t jf = 0)
{
    sock_filter f;
    f.code = code;
    f.jt = jt;
    f.jf = jf;
    f.k = k;
    return f;
}

bool filter_on()
{
    sock_filter f[5 + 2 * kAllowedN];
    unsigned short k = 0;
    f[k++] = op(BPF_LD | BPF_W | BPF_ABS, (uint32_t)offsetof(seccomp_data, arch));
    f[k++] = op(BPF_JMP | BPF_JEQ | BPF_K, kArch, 1, 0);
    f[k++] = op(BPF_RET | BPF_K, SECCOMP_RET_KILL);
    f[k++] = op(BPF_LD | BPF_W | BPF_ABS, (uint32_t)offsetof(seccomp_data, nr));
    for (long n : kAllowed) {
        f[k++] = op(BPF_JMP | BPF_JEQ | BPF_K, (uint32_t)n, 0, 1);
        f[k++] = op(BPF_RET | BPF_K, SECCOMP_RET_ALLOW);
    }
    f[k++] = op(BPF_RET | BPF_K, SECCOMP_RET_KILL);
    sock_fprog p;
    p.len = k;
    p.filter = f;
    return prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &p, 0, 0) == 0;
}

bool env_role(ReadRole& role, pid_t& parent)
{
    const char* r = getenv(kReadRoleEnv);
    const char* p = getenv(kReadParentEnv);
    if (!r || !p)
        return false;
    if (strcmp(r, "open"))
        return false;
    role = ReadRole::Open;
    char* end = nullptr;
    long v = strtol(p, &end, 10);
    if (end == p || *end || v <= 1)
        return false;
    parent = (pid_t)v;
    return true;
}

bool no_root()
{
    uid_t r = 0, e = 0, s = 0;
    gid_t gr = 0, ge = 0, gs = 0;
    return syscall(kSysGetresuid, &r, &e, &s) == 0 && syscall(kSysGetresgid, &gr, &ge, &gs) == 0 && r && e && s &&
           gr && ge && gs;
}

bool caps_clear()
{
    __user_cap_header_struct h{};
    h.version = _LINUX_CAPABILITY_VERSION_3;
    h.pid = 0;
    __user_cap_data_struct d[_LINUX_CAPABILITY_U32S_3] = {};
    return syscall(SYS_capset, &h, d) == 0;
}

bool caps_none()
{
    __user_cap_header_struct h{};
    h.version = _LINUX_CAPABILITY_VERSION_3;
    h.pid = 0;
    __user_cap_data_struct d[_LINUX_CAPABILITY_U32S_3] = {};
    if (syscall(SYS_capget, &h, d) != 0)
        return false;
    for (const __user_cap_data_struct& x : d)
        if (x.effective || x.permitted || x.inheritable)
            return false;
    return true;
}

bool nofile_none()
{
    rlimit l{};
    return getrlimit(RLIMIT_NOFILE, &l) == 0 && l.rlim_cur == 0 && l.rlim_max == 0;
}

int take_ask(ReadAsk& a)
{
    for (;;) {
        iovec v{&a, sizeof a};
        msghdr m{};
        m.msg_iov = &v;
        m.msg_iovlen = 1;
        long n = syscall(SYS_recvmsg, (long)kAskFd, &m, 0L);
        if (n < 0 && errno == EINTR)
            continue;
        if (n == 0 || (n < 0 && (errno == ECONNRESET || errno == EPIPE)))
            return 0;
        if (n != (long)sizeof a || (m.msg_flags & (MSG_TRUNC | MSG_CTRUNC)))
            return -1;
        return 1;
    }
}

int put_reply(const ReadReply& r)
{
    for (;;) {
        iovec v{const_cast<ReadReply*>(&r), sizeof r};
        msghdr m{};
        m.msg_iov = &v;
        m.msg_iovlen = 1;
        long n = syscall(SYS_sendmsg, (long)kAskFd, &m, (long)MSG_NOSIGNAL);
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0 && (errno == EPIPE || errno == ECONNRESET))
            return 0;
        return n == (long)sizeof r ? 1 : -1;
    }
}

int serve(ReadRole role, Arena& book, Arena& work)
{
    ReadJob j;
    j.fd = kBookFd;
    j.book = &book;
    j.work = &work;
    BlobOut out;
    uint32_t seq = 0;
    for (;;) {
        ReadAsk a;
        int got = take_ask(a);
        if (got <= 0)
            return got == 0 ? 0 : kReadAskExit;
        ReadKind k = (ReadKind)a.kind;
        if (a.magic != kReadMagic || a.wire != kReadWire || a.seq != seq + 1 || !read_serves(role, k))
            return kReadAskExit;
        seq = a.seq;
        j.size = a.size;
        j.budget((int64_t)a.budget_ms * 1000000);
        work.reset();
        uint32_t length = 0;
        out.begin(kBlobFd, k, seq, a.cap);
        ReadStatus st = k == ReadKind::Open ? read_open(j, out) : read_item(j, a.index, out);
        if (st == ReadStatus::Ok && !(length = out.end()))
            st = j.refuse(ReadPart::Size, ReadWhy::Big);
        ReadReply r;
        r.kind = a.kind;
        r.seq = seq;
        r.status = (uint8_t)st;
        r.role = (uint8_t)role;
        if (st == ReadStatus::Refused) {
            r.part = (uint8_t)j.part;
            r.why = (uint8_t)j.why;
        }
        r.length = st == ReadStatus::Ok ? length : 0;
        int sent = put_reply(r);
        if (sent <= 0)
            return sent == 0 ? 0 : 1;
        if (st == ReadStatus::Time)
            return 0;
    }
}

[[noreturn]] void run(ReadRole role, pid_t parent)
{
    if (prctl(PR_GET_NO_NEW_PRIVS, 0, 0, 0, 0) != 1 || prctl(PR_SET_DUMPABLE, 0, 0, 0, 0) != 0 ||
        prctl(PR_SET_PDEATHSIG, SIGKILL, 0, 0, 0) != 0 || getppid() != parent || !filter_on())
        _exit(kReadEntryExit);
    Arena book, work;
    ReadReply ready;
    ready.kind = (uint16_t)ReadKind::Ready;
    ready.role = (uint8_t)role;
    if (!book.init(kReadBookKb << 10) || !work.init(kReadWorkKb << 10) || put_reply(ready) != 1)
        _exit(kReadEntryExit);
    _exit(serve(role, book, work));
}

#ifdef FD_ALSA
#ifdef SYS_setresuid32
constexpr long kSysSetresuid = SYS_setresuid32, kSysSetresgid = SYS_setresgid32, kSysSetgroups = SYS_setgroups32,
               kSysGetgroups = SYS_getgroups32;
#else
constexpr long kSysSetresuid = SYS_setresuid, kSysSetresgid = SYS_setresgid, kSysSetgroups = SYS_setgroups,
               kSysGetgroups = SYS_getgroups;
#endif

bool ids_are(uid_t id)
{
    uid_t r = 0, e = 0, s = 0;
    gid_t gr = 0, ge = 0, gs = 0;
    return syscall(kSysGetresuid, &r, &e, &s) == 0 && syscall(kSysGetresgid, &gr, &ge, &gs) == 0 && r == id &&
           e == id && s == id && gr == id && ge == id && gs == id;
}

[[noreturn]] void device_entry()
{
    signal(SIGPIPE, SIG_IGN);
    ReadRole role = ReadRole::Open;
    pid_t parent = 0;
    if (!env_role(role, parent) || prctl(PR_GET_SECUREBITS, 0, 0, 0, 0) != 0)
        _exit(kReadEntryExit);
    long id = (long)board::kReadOpenId;
    if (syscall(kSysSetgroups, 0L, nullptr) != 0 || syscall(kSysSetresgid, id, id, id) != 0 ||
        syscall(kSysSetresuid, id, id, id) != 0)
        _exit(kReadEntryExit);
    if (!ids_are((uid_t)id) || syscall(kSysGetgroups, 0L, nullptr) != 0 || !no_root() || !caps_clear() ||
        !caps_none() || !nofile_none())
        _exit(kReadEntryExit);
    run(role, parent);
}
#endif

}

#ifndef FD_ALSA
void read_helper_host()
{
    static const char kLine[] = "funeos-read: host form\n";
    ssize_t w = write(2, kLine, sizeof kLine - 1);
    (void)w;
    signal(SIGPIPE, SIG_IGN);
    rlimit none{0, 0};
    ReadRole role = ReadRole::Open;
    pid_t parent = 0;
    if (setrlimit(RLIMIT_NOFILE, &none) != 0 || !env_role(role, parent) || prctl(PR_GET_SECUREBITS, 0, 0, 0, 0) != 0 ||
        !no_root() || !caps_clear() || !caps_none() || !nofile_none())
        _exit(kReadEntryExit);
    run(role, parent);
}
#endif

void read_helper_main()
{
#ifdef FD_ALSA
    device_entry();
#else
    read_helper_host();
#endif
}

}
