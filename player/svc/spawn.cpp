#include "spawn.h"

#include <cerrno>
#include <climits>
#include <csignal>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <linux/capability.h>
#include <linux/seccomp.h>
#include <sched.h>
#include <string_view>
#include <sys/mount.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/xattr.h>
#include <unistd.h>

#include "../board/board.h"
#include "../core/bpf.h"
#include "../core/fds.h"

namespace fd {

namespace {

void put_text(char* b, size_t& n, size_t cap, const char* s)
{
    while (*s && n < cap)
        b[n++] = *s++;
}

void put_num(char* b, size_t& n, size_t cap, int v)
{
    char d[12];
    int k = 0;
    unsigned u = v < 0 ? 0u - (unsigned)v : (unsigned)v;
    do
        d[k++] = (char)('0' + u % 10);
    while ((u /= 10) && k < 12);
    if (v < 0 && n < cap)
        b[n++] = '-';
    while (k && n < cap)
        b[n++] = d[--k];
}

bool caps_none()
{
    __user_cap_header_struct h{_LINUX_CAPABILITY_VERSION_3, 0};
    __user_cap_data_struct d[2] = {};
    if (syscall(SYS_capget, &h, d) != 0)
        return false;
    for (const __user_cap_data_struct& x : d)
        if (x.effective || x.permitted || x.inheritable)
            return false;
    return true;
}

#ifdef __arm__
constexpr uint32_t kSocketCall = 102, kAnyCall = 113;
#elif defined(SYS_socketcall) && defined(SYS_syscall)
constexpr uint32_t kSocketCall = SYS_socketcall, kAnyCall = SYS_syscall;
#else
constexpr uint32_t kSocketCall = 0xffffffff, kAnyCall = 0xffffffff;
#endif

bool unix_sockets_only()
{
    sock_filter f[] = {
        bpf_op(BPF_LD | BPF_W | BPF_ABS, (uint32_t)offsetof(seccomp_data, arch)),
        bpf_op(BPF_JMP | BPF_JEQ | BPF_K, kAuditArch, 1, 0),
        bpf_op(BPF_RET | BPF_K, SECCOMP_RET_KILL),
        bpf_op(BPF_LD | BPF_W | BPF_ABS, (uint32_t)offsetof(seccomp_data, nr)),
        bpf_op(BPF_JMP | BPF_JEQ | BPF_K, kSocketCall, 7, 0),
        bpf_op(BPF_JMP | BPF_JEQ | BPF_K, kAnyCall, 6, 0),
        bpf_op(BPF_JMP | BPF_JEQ | BPF_K, SYS_ptrace, 5, 0),
        bpf_op(BPF_JMP | BPF_JEQ | BPF_K, SYS_socket, 2, 0),
        bpf_op(BPF_JMP | BPF_JEQ | BPF_K, SYS_socketpair, 1, 0),
        bpf_op(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
        bpf_op(BPF_LD | BPF_W | BPF_ABS, (uint32_t)offsetof(seccomp_data, args)),
        bpf_op(BPF_JMP | BPF_JEQ | BPF_K, AF_UNIX, 1, 0),
        bpf_op(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EACCES),
        bpf_op(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
    };
    sock_fprog p;
    p.len = sizeof f / sizeof f[0];
    p.filter = f;
    return prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &p, 0, 0) == 0;
}

[[noreturn]] void child_exit(int code, const char* step)
{
    int e = errno;
    char b[96];
    size_t n = 0, cap = sizeof b - 1;
    put_text(b, n, cap, "funeos: spawn ");
    put_text(b, n, cap, step);
    put_text(b, n, cap, " failed, errno ");
    put_num(b, n, cap, e);
    put_text(b, n, cap, ", exit ");
    put_num(b, n, cap, code);
    b[n++] = '\n';
    ssize_t w = write(2, b, n);
    (void)w;
    _exit(code);
}

struct OwnJail {
    char elf[PATH_MAX];
    char at[NAME_MAX + 6];
    struct stat root;
    struct stat prog;
    char bin_opts[48];
    char var_opts[80];
};

bool plain_name(const std::string& n)
{
    return !n.empty() && n != "." && n != ".." && n.find('/') == std::string::npos && n.size() <= NAME_MAX;
}

bool own_jail_names(const SvcSpawn& s, OwnJail& j)
{
    constexpr std::string_view kGone = " (deleted)";
    auto refuse = [&](const char* why) {
        fprintf(stderr, "funeos: spawn %s: %s\n", s.name.c_str(), why);
        errno = ENOEXEC;
        return false;
    };
    if (!plain_name(s.name))
        return refuse("no name for its program in the jail");
    snprintf(j.at, sizeof j.at, "/%s", s.name.c_str());
    char fd[32];
    snprintf(fd, sizeof fd, "/proc/self/fd/%d", s.exe);
    ssize_t n = readlink(fd, j.elf, sizeof j.elf);
    if (n < 0)
        return refuse((std::string("the path of its program is not read, ") + strerror(errno)).c_str());
    if ((size_t)n >= sizeof j.elf)
        return refuse("the path of its program is too long");
    std::string_view elf(j.elf, (size_t)n);
    if (elf.size() >= kGone.size() && elf.substr(elf.size() - kGone.size()) == kGone)
        return refuse("the player file was replaced, so this helper starts only after the next player start");
    j.elf[n] = '\0';
    return true;
}

void old_root_out()
{
    int old = ::open("/", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (old < 0 || syscall(SYS_pivot_root, ".", ".") != 0 || fchdir(old) != 0 || umount2(".", MNT_DETACH) != 0 ||
        chdir("/") != 0 || ::close(old) != 0)
        child_exit(147, "jail old root");
}

void own_jail_enter(const SvcSpawn& s, OwnJail& j)
{
    const char* at = j.at + 1;
    if (unshare(CLONE_NEWNS) != 0)
        child_exit(128, "jail unshare");
    if (mount(nullptr, "/", nullptr, MS_REC | MS_PRIVATE, nullptr) != 0)
        child_exit(129, "jail private");
    if (mount("tmpfs", s.root.c_str(), "tmpfs", MS_NOSUID | MS_NODEV | MS_NOEXEC, "size=16k,mode=0111") != 0)
        child_exit(130, "jail tmpfs");
    if (chdir(s.root.c_str()) != 0)
        child_exit(131, "jail chdir");
    if (stat(".", &j.root) != 0)
        child_exit(132, "jail stat");
    if (mknod(at, S_IFREG | 0444, 0) != 0)
        child_exit(133, "jail mknod");
    if (mount(j.elf, at, nullptr, MS_BIND, nullptr) != 0)
        child_exit(134, "jail bind");
    if (mount(nullptr, at, nullptr, MS_REMOUNT | MS_BIND | MS_RDONLY | MS_NOSUID | MS_NODEV, nullptr) != 0)
        child_exit(135, "jail bind read only");
    if (mount(nullptr, ".", nullptr, MS_REMOUNT | MS_RDONLY | MS_NOSUID | MS_NODEV | MS_NOEXEC, nullptr) != 0)
        child_exit(136, "jail tmpfs read only");
    old_root_out();
}

bool copy_jail_names(const SvcSpawn& s, OwnJail& j)
{
    struct stat st;
    if (fstat(s.exe, &st) != 0)
        return false;
    if (!plain_name(s.name) || !plain_name(s.conf_name) || !S_ISREG(st.st_mode) || st.st_size <= 0 ||
        s.ambient.empty() || !s.drop || !s.uid || !s.gid) {
        errno = EINVAL;
        return false;
    }
    snprintf(j.at, sizeof j.at, "/bin/%s", s.name.c_str());
    snprintf(j.bin_opts, sizeof j.bin_opts, "size=%lldk,mode=0111", (long long)(st.st_size / 1024 + 8));
    snprintf(j.var_opts, sizeof j.var_opts, "size=64k,nr_inodes=16,mode=0700,uid=%u,gid=%u", (unsigned)s.uid,
             (unsigned)s.gid);
    return true;
}

bool copy_all(int from, int to)
{
    static char b[16384];
    for (off_t at = 0;;) {
        ssize_t n = pread(from, b, sizeof b, at);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            return n == 0;
        for (ssize_t w = 0, k; w < n; w += k)
            if ((k = write(to, b + w, (size_t)(n - w))) <= 0)
                return false;
        at += n;
    }
}

void copy_jail_enter(const SvcSpawn& s, OwnJail& j, int exe, uint32_t caps)
{
    constexpr unsigned long kFixed = MS_NODEV | MS_NOSUID | MS_NOEXEC;
    const char* prog = j.at + 1;
    if (unshare(CLONE_NEWNS) != 0)
        child_exit(128, "jail unshare");
    if (mount(nullptr, "/", nullptr, MS_REC | MS_PRIVATE, nullptr) != 0)
        child_exit(129, "jail private");
    if (mount("tmpfs", s.root.c_str(), "tmpfs", kFixed, "size=16k,mode=0555") != 0)
        child_exit(130, "jail tmpfs");
    if (chdir(s.root.c_str()) != 0)
        child_exit(131, "jail chdir");
    if (stat(".", &j.root) != 0)
        child_exit(132, "jail stat");
    int f = ::open(s.conf_name.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0400);
    if (f < 0 || write(f, s.conf.data(), s.conf.size()) != (ssize_t)s.conf.size() || fchmod(f, 0444) != 0 ||
        ::close(f) != 0)
        child_exit(139, "jail conf");
    if (mkdir("bin", 0111) != 0 || mkdir("var", 0111) != 0)
        child_exit(140, "jail dirs");
    if (mount("tmpfs", "bin", "tmpfs", MS_NODEV, j.bin_opts) != 0)
        child_exit(141, "jail program tmpfs");
    f = ::open(prog, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0500);
    if (f < 0 || !copy_all(exe, f) || fchmod(f, 0555) != 0)
        child_exit(142, "jail program copy");
    vfs_cap_data v = {};
    v.magic_etc = VFS_CAP_REVISION_2 | VFS_CAP_FLAGS_EFFECTIVE;
    v.data[0].inheritable = caps;
    if (fsetxattr(f, "security.capability", &v, sizeof v, 0) != 0)
        child_exit(143, "jail program capabilities");
    if (fstat(f, &j.prog) != 0 || ::close(f) != 0)
        child_exit(144, "jail program stat");
    if (mount(nullptr, "bin", nullptr, MS_REMOUNT | MS_BIND | MS_RDONLY | MS_NODEV, nullptr) != 0)
        child_exit(145, "jail program read only");
    if (mount("tmpfs", "var", "tmpfs", kFixed, j.var_opts) != 0)
        child_exit(146, "jail var");
    if (mount(nullptr, ".", nullptr, MS_REMOUNT | MS_BIND | MS_RDONLY | kFixed, nullptr) != 0)
        child_exit(136, "jail tmpfs read only");
    old_root_out();
}

}

pid_t svc_spawn(const SvcSpawn& s)
{
    std::vector<char*> argv;
    for (const std::string& a : s.argv)
        argv.push_back(const_cast<char*>(a.c_str()));
    if (argv.empty())
        argv.push_back(const_cast<char*>(s.name.c_str()));
    argv.push_back(nullptr);
    __user_cap_header_struct cap_h{_LINUX_CAPABILITY_VERSION_3, 0};
    __user_cap_data_struct cap_d[2] = {};
    for (int c : s.ambient) {
        if (c < 0 || c > CAP_LAST_CAP) {
            errno = EINVAL;
            return -1;
        }
        uint32_t b = 1u << (c % 32);
        cap_d[c / 32].effective |= b;
        cap_d[c / 32].permitted |= b;
        cap_d[c / 32].inheritable |= b;
    }
    bool caps = !s.ambient.empty();
    std::vector<char*> envp;
    for (const std::string& e : s.env)
        envp.push_back(const_cast<char*>(e.c_str()));
    envp.push_back(nullptr);
    char oom[16];
    int oom_n = snprintf(oom, sizeof oom, "%d", s.oom);
    struct Lim {
        int res;
        uint64_t v[2];
    };
    std::vector<Lim> lims;
    for (const SvcLimit& l : s.limits)
        lims.push_back({l.res, {l.value, l.value}});
    uid_t uid = s.uid;
    gid_t gid = s.gid;
    OwnJail jail{};
    bool own_jail = !board::kExecveat && !s.root.empty() && s.path.empty();
    bool copy = own_jail && s.copy;
    if (s.copy && !copy) {
        errno = EINVAL;
        return -1;
    }
    if constexpr (!board::kExecveat)
        if (own_jail && !(copy ? copy_jail_names(s, jail) : own_jail_names(s, jail)))
            return -1;
    pid_t parent = getpid();
    pid_t pid = fork();
    if (pid != 0)
        return pid;
    struct sigaction dfl {};
    dfl.sa_handler = SIG_DFL;
    for (int sig = 1; sig < NSIG; sig++)
        if (sig != SIGKILL && sig != SIGSTOP)
            sigaction(sig, &dfl, nullptr);
    sigset_t none;
    sigemptyset(&none);
    sigprocmask(SIG_SETMASK, &none, nullptr);
    setsid();
    int exe = fcntl(s.exe, F_DUPFD_CLOEXEC, 10), ctl = s.ctl < 0 ? -1 : fcntl(s.ctl, F_DUPFD, 10);
    int data = s.data < 0 ? -1 : fcntl(s.data, F_DUPFD, 10), log = s.log < 0 ? -1 : fcntl(s.log, F_DUPFD, 10);
    int payload = s.payload < 0 ? -1 : fcntl(s.payload, F_DUPFD, 10), err = s.err < 0 ? -1 : fcntl(s.err, F_DUPFD, 10);
    if (exe < 0 || (s.ctl >= 0 && ctl < 0) || (s.data >= 0 && data < 0) || (s.log >= 0 && log < 0) ||
        (s.payload >= 0 && payload < 0) || (s.err >= 0 && err < 0))
        _exit(110);
    int null = ::open("/dev/null", O_RDWR | O_CLOEXEC), out = log >= 0 ? log : null, out2 = err >= 0 ? err : out;
    if (null < 0 || dup2(null, 0) != 0 || dup2(out, 1) != 1 || dup2(out2, 2) != 2 ||
        (ctl >= 0 && dup2(ctl, 3) != 3) || (data >= 0 && dup2(data, 4) != 4) ||
        (payload >= 0 && dup2(payload, 5) != 5))
        _exit(111);
    if (ctl < 0)
        ::close(3);
    if (data < 0 && payload >= 0)
        ::close(4);
    if (!close_from(payload >= 0 ? 6 : data >= 0 ? 5 : 4, exe))
        child_exit(121, "close_from");
    int adj = ::open("/proc/self/oom_score_adj", O_WRONLY | O_CLOEXEC);
    if (adj < 0 || write(adj, oom, (size_t)oom_n) != oom_n)
        child_exit(112, "oom_score_adj");
    ::close(adj);
    errno = 0;
    int cur = getpriority(PRIO_PROCESS, 0);
    if ((errno || cur < s.nice) && setpriority(PRIO_PROCESS, 0, s.nice) != 0)
        child_exit(113, "setpriority");
    if constexpr (!board::kExecveat) {
        if (copy)
            copy_jail_enter(s, jail, exe, cap_d[0].inheritable);
        else if (own_jail)
            own_jail_enter(s, jail);
    }
    for (const Lim& l : lims)
        if (syscall(SYS_prlimit64, 0, l.res, l.v, nullptr) != 0)
            child_exit(114, "prlimit");
    if (!s.root.empty() && chroot(own_jail ? "." : s.root.c_str()) != 0)
        child_exit(118, "chroot");
    if (!s.root.empty() && chdir("/") != 0)
        child_exit(118, "chdir root");
    if (s.strict) {
        errno = 0;
        if (geteuid() != 0)
            child_exit(109, "strict start euid");
        if (prctl(PR_GET_SECUREBITS, 0, 0, 0, 0) != 0)
            child_exit(109, "strict start securebits");
        if (!uid || !gid)
            child_exit(109, "strict start target id");
        if (caps)
            child_exit(109, "strict start caps asked");
    }
    if (caps && prctl(PR_SET_KEEPCAPS, 1, 0, 0, 0) != 0)
        child_exit(124, "keepcaps");
    if (s.drop) {
        if (syscall(SYS_setgroups, 0, nullptr) != 0)
            child_exit(115, "setgroups");
        if (syscall(SYS_setresgid, gid, gid, gid) != 0)
            child_exit(115, "setresgid");
        if (syscall(SYS_setresuid, uid, uid, uid) != 0)
            child_exit(115, "setresuid");
        uid_t r = 0, e = 0, sv = 0;
        gid_t gr = 0, ge = 0, gs = 0;
        errno = 0;
        if (syscall(SYS_getresuid, &r, &e, &sv) != 0 || r != uid || e != uid || sv != uid ||
            syscall(SYS_getresgid, &gr, &ge, &gs) != 0 || gr != gid || ge != gid || gs != gid)
            child_exit(116, "id check");
    }
    if (s.strict) {
        errno = 0;
        if (!s.drop)
            child_exit(108, "strict drop not asked");
        if (syscall(SYS_getgroups, 0, nullptr) != 0)
            child_exit(108, "strict drop groups");
        if (!caps_none())
            child_exit(108, "strict drop caps");
    }
    if (caps && syscall(SYS_capset, &cap_h, cap_d) != 0)
        child_exit(125, "capset");
    for (int k : s.ambient)
        if (!copy && prctl(PR_CAP_AMBIENT, PR_CAP_AMBIENT_RAISE, (unsigned long)k, 0, 0) != 0)
            child_exit(126, "ambient");
    errno = 0;
    if (s.pdeath && (prctl(PR_SET_PDEATHSIG, SIGKILL) != 0 || getppid() != parent))
        child_exit(119, "pdeath");
    if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0)
        child_exit(117, "no_new_privs");
    if (chdir("/") != 0)
        child_exit(120, "chdir");
    if (s.no_net && !unix_sockets_only())
        child_exit(138, "socket filter");
    if (s.root.empty()) {
        fexecve(exe, argv.data(), envp.data());
        child_exit(127, "fexecve");
    }
    if constexpr (board::kExecveat) {
        syscall(SYS_execveat, exe, "", argv.data(), envp.data(), AT_EMPTY_PATH);
        child_exit(127, "execveat");
    } else {
        struct stat r, p, f = jail.prog;
        const char* path = own_jail ? jail.at : s.path.c_str();
        errno = 0;
        if (lstat("/", &r) != 0 || r.st_uid != 0 || (r.st_mode & (S_IWGRP | S_IWOTH)))
            child_exit(123, "jail root");
        if (own_jail && (r.st_dev != jail.root.st_dev || r.st_ino != jail.root.st_ino))
            child_exit(137, "jail own root");
        if (lstat(path, &p) != 0 || (!copy && fstat(exe, &f) != 0) || !S_ISREG(p.st_mode) || p.st_dev != f.st_dev ||
            p.st_ino != f.st_ino)
            child_exit(122, "exe identity");
        execve(path, argv.data(), envp.data());
        child_exit(127, "execve");
    }
}

}
