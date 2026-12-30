#include "helper.h"

#include <atomic>
#include <cerrno>
#include <csignal>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <linux/capability.h>
#include <linux/seccomp.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <unistd.h>

#include "../core/bpf.h"

namespace fd {

namespace {

constexpr int kAskFd = 3, kBookFd = 4, kBlobFd = 5;

#ifdef SYS_getresuid32
constexpr long kSysGetresuid = SYS_getresuid32, kSysGetresgid = SYS_getresgid32;
#else
constexpr long kSysGetresuid = SYS_getresuid, kSysGetresgid = SYS_getresgid;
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

constexpr int thumb_slot()
{
    for (int i = 0; i < kThumbCount; i++)
        if (kThumbSizes[i] == kThumbMax)
            return i;
    return 0;
}

bool filter_on()
{
    sock_filter f[5 + 2 * kAllowedN];
    unsigned short k = 0;
    f[k++] = bpf_op(BPF_LD | BPF_W | BPF_ABS, (uint32_t)offsetof(seccomp_data, arch));
    f[k++] = bpf_op(BPF_JMP | BPF_JEQ | BPF_K, kAuditArch, 1, 0);
    f[k++] = bpf_op(BPF_RET | BPF_K, SECCOMP_RET_KILL);
    f[k++] = bpf_op(BPF_LD | BPF_W | BPF_ABS, (uint32_t)offsetof(seccomp_data, nr));
    for (long n : kAllowed) {
        f[k++] = bpf_op(BPF_JMP | BPF_JEQ | BPF_K, (uint32_t)n, 0, 1);
        f[k++] = bpf_op(BPF_RET | BPF_K, SECCOMP_RET_ALLOW);
    }
    f[k++] = bpf_op(BPF_RET | BPF_K, SECCOMP_RET_KILL);
    sock_fprog p;
    p.len = k;
    p.filter = f;
    return prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &p, 0, 0) == 0;
}

bool env_role(ReadRole& role, bool& full, pid_t& parent)
{
    const char* r = getenv(kReadRoleEnv);
    const char* p = getenv(kReadParentEnv);
    if (!r || !p)
        return false;
    full = !strcmp(r, kReadFullRole);
    if (full || !strcmp(r, "open"))
        role = ReadRole::Open;
    else if (!strcmp(r, "shelf"))
        role = ReadRole::Shelf;
    else
        return false;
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

ShelfCover cover_end(ArtStatus s)
{
    switch (s) {
    case ArtStatus::Ok:
        return ShelfCover::Ok;
    case ArtStatus::Stopped:
        return ShelfCover::Slow;
    case ArtStatus::Capped:
    case ArtStatus::Memory:
    case ArtStatus::Held:
        return ShelfCover::Large;
    case ArtStatus::Failed:
    case ArtStatus::Io:
        return ShelfCover::Broken;
    }
    return ShelfCover::Broken;
}

ReadStatus cover_pixels(ReadJob& j, Thumbs& t, const uint32_t*& pix, ShelfCover& end)
{
    constexpr int slot = thumb_slot();
    j.cpu_end -= kShelfReplyNs;
    ReadCover c;
    ReadStatus st = read_cover(j, c);
    if (st == ReadStatus::Io)
        return st;
    if (st != ReadStatus::Ok) {
        end = st == ReadStatus::Time       ? ShelfCover::Slow
              : j.part == ReadPart::Size ? ShelfCover::Large
                                         : ShelfCover::Broken;
        return ReadStatus::Ok;
    }
    std::atomic<bool> stop{false};
    t.want = 1u << slot;
    t.stop = &stop;
    t.read_anon = false;
    t.on_row = [&] {
        if (j.spent())
            stop.store(true);
    };
    end = cover_end(decode_art_mem(c.mem, c.n, *j.work, t, nullptr));
    t.stop = nullptr;
    t.on_row = nullptr;
    if (end == ShelfCover::Ok && t.mem[slot].size() == (size_t)kThumbMax * kThumbMax)
        pix = t.mem[slot].data();
    else if (end == ShelfCover::Ok)
        end = ShelfCover::Broken;
    return ReadStatus::Ok;
}

ReadStatus shelf(ReadJob& j, const ReadAsk& a, uint32_t& length)
{
    ReadMeta m;
    ReadStatus st = read_meta(j, m);
    if (st != ReadStatus::Ok)
        return st;
    Thumbs t;
    const uint32_t* pix = nullptr;
    ShelfCover end = ShelfCover::None;
    if (m.cover && a.index != kShelfNoCover)
        st = cover_pixels(j, t, pix, end);
    if (st != ReadStatus::Ok)
        return st;
    length = shelf_write(kBlobFd, a.seq, a.cap, m, end, pix);
    return length ? ReadStatus::Ok : j.refuse(ReadPart::Size, ReadWhy::Big);
}

int serve(ReadRole role, bool full, Arena& book, Arena& work)
{
    ReadJob j;
    j.first = role == ReadRole::Open && !full;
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
        ReadStatus st;
        if (k == ReadKind::Shelf) {
            st = shelf(j, a, length);
        } else {
            out.begin(kBlobFd, k, seq, a.cap);
            st = k == ReadKind::Open   ? read_open(j, out)
                 : k == ReadKind::Item ? read_item(j, a.index, out)
                                       : read_image(j, a.index, out);
            if (st == ReadStatus::Ok && !(length = out.end()))
                st = j.refuse(ReadPart::Size, ReadWhy::Big);
        }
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

[[noreturn]] void run(ReadRole role, bool full, pid_t parent)
{
    if (prctl(PR_GET_NO_NEW_PRIVS, 0, 0, 0, 0) != 1 || prctl(PR_SET_DUMPABLE, 0, 0, 0, 0) != 0 ||
        prctl(PR_SET_PDEATHSIG, SIGKILL, 0, 0, 0) != 0 || getppid() != parent || !filter_on())
        _exit(kReadEntryExit);
    Arena book, work;
    ReadReply ready;
    ready.kind = (uint16_t)ReadKind::Ready;
    ready.role = (uint8_t)role;
    if (!book.init(read_book_bytes(role, full)) || !work.init(read_work_bytes(role, full)) || put_reply(ready) != 1)
        _exit(kReadEntryExit);
    _exit(serve(role, full, book, work));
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
    bool full = false;
    pid_t parent = 0;
    if (!env_role(role, full, parent) || prctl(PR_GET_SECUREBITS, 0, 0, 0, 0) != 0)
        _exit(kReadEntryExit);
    long id = (long)read_id(role);
    if (syscall(kSysSetgroups, 0L, nullptr) != 0 || syscall(kSysSetresgid, id, id, id) != 0 ||
        syscall(kSysSetresuid, id, id, id) != 0)
        _exit(kReadEntryExit);
    if (!ids_are((uid_t)id) || syscall(kSysGetgroups, 0L, nullptr) != 0 || !no_root() || !caps_clear() ||
        !caps_none() || !nofile_none())
        _exit(kReadEntryExit);
    run(role, full, parent);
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
    bool full = false;
    pid_t parent = 0;
    if (setrlimit(RLIMIT_NOFILE, &none) != 0 || !env_role(role, full, parent) ||
        prctl(PR_GET_SECUREBITS, 0, 0, 0, 0) != 0 || !no_root() || !caps_clear() || !caps_none() || !nofile_none())
        _exit(kReadEntryExit);
    run(role, full, parent);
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
