#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <grp.h>
#include <string>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

#include "../board/board.h"
#include "../svc/admit.h"

namespace {

constexpr uid_t kUid = 1020;

void say(const char* name, int rc, int err)
{
    if (rc >= 0)
        printf("svcprobe %s ok\n", name);
    else
        printf("svcprobe %s %s\n", name, strerror(err));
    fflush(stdout);
}

int open_exe() { return open("/proc/self/exe", O_RDONLY | O_CLOEXEC); }

int run_child(const char* name, int (*body)(int), int arg)
{
    fflush(stdout);
    pid_t p = fork();
    if (p == 0)
        _exit(body(arg));
    int st = 0;
    if (p < 0 || waitpid(p, &st, 0) != p) {
        say(name, -1, errno);
        return -1;
    }
    int code = WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
    printf("svcprobe %s exit %d\n", name, code);
    fflush(stdout);
    return code;
}

char* const* child_argv(const char* mode)
{
    static char a0[] = "funeos-svcprobe";
    static char m[16];
    snprintf(m, sizeof m, "%s", mode);
    static char* argv[] = {a0, m, nullptr};
    return argv;
}

char* const kEnv[] = {nullptr};

int exec_at(int fd, const char* mode)
{
    syscall(SYS_execveat, fd, "", child_argv(mode), kEnv, AT_EMPTY_PATH);
    printf("svcprobe execveat-in-child %s\n", strerror(errno));
    return 127;
}

int child_execveat_file(int) { return exec_at(open_exe(), "exe"); }

int child_fexecve_file(int)
{
    int fd = open_exe();
    fexecve(fd, child_argv("exe"), kEnv);
    printf("svcprobe fexecve-in-child %s\n", strerror(errno));
    return 127;
}

int child_execveat_memfd(int fd) { return exec_at(fd, "exe"); }

int child_drop(int)
{
    int fd = open_exe();
    if (setgroups(0, nullptr) != 0 || setresgid(kUid, kUid, kUid) != 0 || setresuid(kUid, kUid, kUid) != 0)
        return 120;
    uid_t r, e, s;
    if (getresuid(&r, &e, &s) != 0 || r != kUid || e != kUid || s != kUid)
        return 121;
    if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0)
        return 122;
    return exec_at(fd, "view");
}

int child_limits(int)
{
    struct L {
        int what;
        rlim_t v;
        const char* name;
    } ls[] = {{RLIMIT_AS, 24u << 20, "rlimit-as"},         {RLIMIT_FSIZE, 1024u << 20, "rlimit-fsize"},
              {RLIMIT_NOFILE, 64, "rlimit-nofile"},        {RLIMIT_NPROC, 8, "rlimit-nproc"},
              {RLIMIT_MEMLOCK, 0, "rlimit-memlock"},       {RLIMIT_MSGQUEUE, 0, "rlimit-msgqueue"},
              {RLIMIT_CORE, 0, "rlimit-core"}};
    for (const L& l : ls) {
        rlimit v{l.v, l.v};
        say(l.name, setrlimit(l.what, &v), errno);
    }
    void* big = mmap(nullptr, 32u << 20, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    printf("svcprobe rlimit-as-32mib-map %s\n", big == MAP_FAILED ? "refused" : "allowed");
    int fd = open("/proc/self/oom_score_adj", O_WRONLY | O_CLOEXEC);
    say("oom-score-adj-500", fd >= 0 && write(fd, "500", 3) == 3 ? 0 : -1, errno);
    say("set-dumpable-0", prctl(PR_SET_DUMPABLE, 0, 0, 0, 0), errno);
    say("set-name", prctl(PR_SET_NAME, "funeos-svcdemo", 0, 0, 0), errno);
    fflush(stdout);
    return 0;
}

void seqpacket()
{
    int sv[2];
    int rc = socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_NONBLOCK | SOCK_CLOEXEC, 0, sv);
    say("seqpacket-nonblock-cloexec", rc, errno);
    if (rc != 0)
        return;
    int pfd[2];
    if (pipe(pfd) != 0)
        return;
    char b = 'x';
    iovec io{&b, 1};
    msghdr m{};
    m.msg_iov = &io;
    m.msg_iovlen = 1;
    alignas(cmsghdr) char ctl[CMSG_SPACE(sizeof(int))] = {};
    m.msg_control = ctl;
    m.msg_controllen = sizeof ctl;
    cmsghdr* h = CMSG_FIRSTHDR(&m);
    h->cmsg_level = SOL_SOCKET;
    h->cmsg_type = SCM_RIGHTS;
    h->cmsg_len = CMSG_LEN(sizeof(int));
    memcpy(CMSG_DATA(h), &pfd[1], sizeof(int));
    say("seqpacket-scm-rights-send", sendmsg(sv[0], &m, MSG_DONTWAIT | MSG_NOSIGNAL) == 1 ? 0 : -1, errno);
    close(pfd[1]);
    msghdr r{};
    char got = 0;
    iovec ri{&got, 1};
    r.msg_iov = &ri;
    r.msg_iovlen = 1;
    ssize_t n = recvmsg(sv[1], &r, MSG_DONTWAIT);
    char e = 0;
    ssize_t eof = read(pfd[0], &e, 1);
    printf("svcprobe seqpacket-recv-no-control bytes %zd ctrunc %d pipe-writer-closed %d\n", n,
           (r.msg_flags & MSG_CTRUNC) ? 1 : 0, eof == 0 ? 1 : 0);
    char big[70000] = {};
    ssize_t s = send(sv[0], big, 61440, MSG_DONTWAIT | MSG_NOSIGNAL);
    printf("svcprobe seqpacket-61440-send %zd\n", s);
    int qlen = 0;
    while (send(sv[0], "y", 1, MSG_DONTWAIT | MSG_NOSIGNAL) == 1 && qlen < 1000)
        qlen++;
    printf("svcprobe seqpacket-queue-small-packets %d %s\n", qlen, strerror(errno));
    fflush(stdout);
    close(sv[0]);
    close(sv[1]);
    close(pfd[0]);
}

void canvas()
{
    int cfd = (int)syscall(SYS_memfd_create, "svcprobe-canvas", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    say("canvas-memfd", cfd, errno);
    if (cfd < 0)
        return;
    const off_t size = 240 * 320 * 2;
    say("canvas-ftruncate", ftruncate(cfd, size), errno);
    say("canvas-fallocate", fallocate(cfd, 0, 0, size), errno);
    say("canvas-seal", fcntl(cfd, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_SEAL), errno);
    printf("svcprobe canvas-seals 0x%x\n", fcntl(cfd, F_GET_SEALS));
    struct stat st;
    if (fstat(cfd, &st) == 0)
        printf("svcprobe canvas-size %lld blocks %lld\n", (long long)st.st_size, (long long)st.st_blocks);
    void* m = mmap(nullptr, (size_t)size, PROT_READ, MAP_SHARED, cfd, 0);
    say("canvas-map", m == MAP_FAILED ? -1 : 0, errno);
    if (m != MAP_FAILED)
        munmap(m, (size_t)size);
    fflush(stdout);
    close(cfd);
}

constexpr uid_t kAshmemUid = 65534;
constexpr unsigned long kAshmemSetName = _IOW(0x77, 1, char[256]);
constexpr unsigned long kAshmemSetSize = _IOW(0x77, 3, size_t);
constexpr unsigned long kAshmemGetSize = _IO(0x77, 4);
constexpr unsigned long kAshmemSetProtMask = _IOW(0x77, 5, unsigned long);
constexpr const fd::SvcFloors* kFloors = fd::svc_floors(fd::board::kSvcBoard);
constexpr bool kAshmem = kFloors && kFloors->ashmem;
constexpr size_t kAshmemSize = kAshmem ? kFloors->frame_bytes : 0;

long shmem_kb()
{
    FILE* f = fopen("/proc/meminfo", "re");
    if (!f)
        return -1;
    char line[128];
    long kb = -1;
    while (kb < 0 && fgets(line, sizeof line, f))
        sscanf(line, "Shmem: %ld kB", &kb);
    fclose(f);
    return kb;
}

int child_ashmem(int fd)
{
    if (setgroups(0, nullptr) != 0 || setresgid(kAshmemUid, kAshmemUid, kAshmemUid) != 0 ||
        setresuid(kAshmemUid, kAshmemUid, kAshmemUid) != 0)
        return 120;
    uid_t r, e, s;
    if (getresuid(&r, &e, &s) != 0 || r != kAshmemUid || e != kAshmemUid || s != kAshmemUid)
        return 121;
    if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0)
        return 122;
    say("ashmem-child-ftruncate", ftruncate(fd, 0), errno);
    say("ashmem-child-write", (int)write(fd, "x", 1), errno);
    say("ashmem-child-fallocate", fallocate(fd, 0, 0, (off_t)kAshmemSize * 2), errno);
    say("ashmem-child-set-size", ioctl(fd, kAshmemSetSize, kAshmemSize * 2), errno);
    void* w = mmap(nullptr, kAshmemSize, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    say("ashmem-child-map-rw", w == MAP_FAILED ? -1 : 0, errno);
    if (w != MAP_FAILED) {
        ((unsigned char*)w)[0] = 0x5a;
        ((unsigned char*)w)[kAshmemSize - 1] = 0xa5;
        munmap(w, kAshmemSize);
    }
    void* x = mmap(nullptr, kAshmemSize, PROT_READ | PROT_EXEC, MAP_SHARED, fd, 0);
    say("ashmem-child-map-exec", x == MAP_FAILED ? -1 : 0, errno);
    if (x != MAP_FAILED)
        munmap(x, kAshmemSize);
    int o = open("/dev/ashmem", O_RDWR | O_CLOEXEC);
    say("ashmem-child-open", o, errno);
    if (o >= 0)
        close(o);
    fflush(stdout);
    return 0;
}

void ashmem()
{
    int fd = open("/dev/ashmem", O_RDWR | O_CLOEXEC);
    say("ashmem-open", fd, errno);
    if (fd < 0)
        return;
    char name[256] = "svcprobe-canvas";
    say("ashmem-set-name", ioctl(fd, kAshmemSetName, name), errno);
    say("ashmem-set-size", ioctl(fd, kAshmemSetSize, kAshmemSize), errno);
    say("ashmem-set-prot-mask", ioctl(fd, kAshmemSetProtMask, (unsigned long)(PROT_READ | PROT_WRITE)), errno);
    long before = shmem_kb();
    void* m = mmap(nullptr, kAshmemSize, PROT_READ, MAP_SHARED, fd, 0);
    say("ashmem-map", m == MAP_FAILED ? -1 : 0, errno);
    if (m == MAP_FAILED) {
        close(fd);
        return;
    }
    const volatile unsigned char* p = (const volatile unsigned char*)m;
    for (size_t o = 0; o < kAshmemSize; o += (size_t)sysconf(_SC_PAGESIZE))
        (void)p[o];
    printf("svcprobe ashmem-shmem-kb before %ld after %ld\n", before, shmem_kb());
    printf("svcprobe ashmem-get-size %d\n", ioctl(fd, kAshmemGetSize));
    say("ashmem-set-size-after-map", ioctl(fd, kAshmemSetSize, kAshmemSize * 2), errno);
    struct stat st;
    if (fstat(fd, &st) == 0)
        printf("svcprobe ashmem-fstat-size %lld\n", (long long)st.st_size);
    run_child("ashmem-drop-65534", child_ashmem, fd);
    printf("svcprobe ashmem-child-bytes %s\n", p[0] == 0x5a && p[kAshmemSize - 1] == 0xa5 ? "ok" : "missing");
    munmap(m, kAshmemSize);
    fflush(stdout);
    close(fd);
}

void probe()
{
    printf("svcprobe uid %d pid %d\n", (int)getuid(), (int)getpid());
#ifdef SYS_close_range
    say("close-range", (int)syscall(SYS_close_range, 1000, 1001, 0), errno);
#else
    printf("svcprobe close-range not in the headers\n");
#endif
    run_child("execveat-file", child_execveat_file, 0);
    run_child("fexecve-file", child_fexecve_file, 0);
    int mfd = (int)syscall(SYS_memfd_create, "svcprobe", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    say("memfd-create", mfd, errno);
    if (mfd >= 0) {
        int src = open_exe();
        char buf[65536];
        ssize_t n;
        size_t total = 0;
        while (src >= 0 && (n = read(src, buf, sizeof buf)) > 0)
            total += (size_t)write(mfd, buf, (size_t)n);
        if (src >= 0)
            close(src);
        printf("svcprobe memfd-copied %zu\n", total);
        say("memfd-seal", fcntl(mfd, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_WRITE | F_SEAL_SEAL), errno);
        printf("svcprobe memfd-seals 0x%x\n", fcntl(mfd, F_GET_SEALS));
        fflush(stdout);
        run_child("execveat-memfd", child_execveat_memfd, mfd);
        close(mfd);
    }
    if (kAshmem)
        ashmem();
    else
        canvas();
    run_child("drop-1020-execveat", child_drop, 0);
    run_child("limits", child_limits, 0);
    seqpacket();
}

void access_line(const char* path, const char* what)
{
    bool r = access(path, R_OK) == 0, w = access(path, W_OK) == 0, x = access(path, X_OK) == 0;
    if (r || w)
        printf("svcprobe view %s %s%s%s %s\n", what, r ? "r" : "-", w ? "w" : "-", x ? "x" : "-", path);
}

void walk_dev(const std::string& dir, int depth)
{
    DIR* d = opendir(dir.c_str());
    if (!d)
        return;
    while (dirent* e = readdir(d)) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
            continue;
        std::string p = dir + "/" + e->d_name;
        struct stat st;
        if (lstat(p.c_str(), &st) != 0)
            continue;
        if (S_ISDIR(st.st_mode) && depth < 3)
            walk_dev(p, depth + 1);
        else if (S_ISCHR(st.st_mode) || S_ISBLK(st.st_mode))
            access_line(p.c_str(), "node");
    }
    closedir(d);
}

void sockets()
{
    FILE* f = fopen("/proc/net/unix", "re");
    if (!f) {
        printf("svcprobe view /proc/net/unix %s\n", strerror(errno));
        return;
    }
    char line[512];
    std::vector<std::string> seen;
    while (fgets(line, sizeof line, f)) {
        char path[256] = "";
        unsigned type = 0, flags = 0;
        if (sscanf(line, "%*s %*s %*s %x %x %*s %*s %255s", &flags, &type, path) < 3 || !path[0])
            continue;
        std::string p = path;
        bool dup = false;
        for (const std::string& s : seen)
            dup |= s == p;
        if (dup)
            continue;
        seen.push_back(p);
        if (p[0] == '@') {
            printf("svcprobe view socket abstract type %u %s\n", type, p.c_str());
            continue;
        }
        bool w = access(p.c_str(), W_OK) == 0;
        printf("svcprobe view socket %s type %u %s\n", p.c_str(), type, w ? "writable" : strerror(errno));
    }
    fclose(f);
}

void view()
{
    uid_t r, e, s;
    getresuid(&r, &e, &s);
    gid_t gr, ge, gs;
    getresgid(&gr, &ge, &gs);
    printf("svcprobe view uid %d %d %d gid %d %d %d groups %d nnp %d\n", (int)r, (int)e, (int)s, (int)gr, (int)ge,
           (int)gs, getgroups(0, nullptr), prctl(PR_GET_NO_NEW_PRIVS, 0, 0, 0, 0));
    walk_dev("/dev", 0);
    for (const char* p : {"/usr/data/mnt/sd_0", "/usr/data/mnt/sd_0/.funeos", "/usr/data", "/usr/data/funeos",
                          "/usr/data/funeos/state.json", "/usr/data/funeos/settings.ini", "/usr/data/funeos/wifi",
                          "/usr/data/bluetooth", "/usr/data/wpa_supplicant.conf", "/usr/data/wifi_network.txt",
                          "/usr/data/user.ini", "/tmp", "/tmp/funeos", "/tmp/funeos/funeos.log", "/dev/shm", "/run",
                          "/proc/1/environ", "/proc/1/maps", "/proc/1/cmdline", "/proc/kcore", "/proc/sysvipc/shm",
                          "/sys/class/leds", "/sys/class/backlight", "/etc/shadow", "/etc/passwd"})
        access_line(p, "path");
    sockets();
    fflush(stdout);
}

}

int main(int argc, char** argv)
{
    if (argc > 1 && !strcmp(argv[1], "exe")) {
        struct stat st;
        int rc = stat("/proc/self/exe", &st);
        printf("svcprobe child exe ino %llu rc %d uid %d\n", (unsigned long long)st.st_ino, rc, (int)getuid());
        return 0;
    }
    if (argc > 1 && !strcmp(argv[1], "view")) {
        view();
        return 0;
    }
    if (argc > 1 && !strcmp(argv[1], "canvas")) {
        if (kAshmem)
            ashmem();
        else
            canvas();
        return 0;
    }
    if (argc > 1) {
        fprintf(stderr, "usage: funeos-svcprobe [canvas]\n");
        return 2;
    }
    probe();
    return 0;
}
