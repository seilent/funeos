#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

static const char* ctrl;
static const char* dir;
static char local[108];
static int seq;
static volatile sig_atomic_t stop;

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_BOOTTIME, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

static void drop(int fd)
{
    if (fd >= 0)
        close(fd);
    if (local[0])
        unlink(local);
    local[0] = 0;
}

static int open_sock(void)
{
    struct sockaddr_un a;
    int fd = socket(AF_UNIX, SOCK_DGRAM, 0);
    if (fd < 0)
        return -1;
    memset(&a, 0, sizeof a);
    a.sun_family = AF_UNIX;
    snprintf(local, sizeof local, "%s/funeos-%d-%d", dir, (int)getpid(), seq++);
    unlink(local);
    snprintf(a.sun_path, sizeof a.sun_path, "%s", local);
    if (bind(fd, (struct sockaddr*)&a, sizeof a) < 0) {
        drop(fd);
        return -1;
    }
    memset(&a, 0, sizeof a);
    a.sun_family = AF_UNIX;
    snprintf(a.sun_path, sizeof a.sun_path, "%s", ctrl);
    if (connect(fd, (struct sockaddr*)&a, sizeof a) < 0) {
        int e = errno;
        drop(fd);
        errno = e;
        return -1;
    }
    return fd;
}

static int request(int fd, const char* cmd, char* buf, size_t cap, int ms)
{
    char junk[4096];
    while (recv(fd, junk, sizeof junk, MSG_DONTWAIT) > 0) {
    }
    if (send(fd, cmd, strlen(cmd), 0) < 0)
        return -errno;
    double end = now() + ms / 1000.0;
    for (;;) {
        int left = (int)((end - now()) * 1000);
        if (left <= 0)
            return -ETIMEDOUT;
        struct pollfd p = {fd, POLLIN, 0};
        if (poll(&p, 1, left) <= 0)
            continue;
        ssize_t n = recv(fd, buf, cap - 1, 0);
        if (n < 0)
            return -errno;
        buf[n] = 0;
        if (buf[0] == '<')
            continue;
        return (int)n;
    }
}

static int cmd_one(const char* cmd, int ms)
{
    static char buf[65536];
    int fd = open_sock();
    if (fd < 0) {
        printf("ERROR connect %s\n", strerror(errno));
        return 2;
    }
    int n = request(fd, cmd, buf, sizeof buf, ms);
    drop(fd);
    if (n < 0) {
        printf("ERROR %s\n", strerror(-n));
        return n == -ETIMEDOUT ? 1 : 2;
    }
    fputs(buf, stdout);
    if (n && buf[n - 1] != '\n')
        putchar('\n');
    return 0;
}

static const char* field(const char* r, const char* key, char* out, size_t cap)
{
    size_t k = strlen(key);
    const char* p = r;
    out[0] = 0;
    while (p && *p) {
        if (!strncmp(p, key, k) && p[k] == '=') {
            const char* e = strchr(p + k + 1, '\n');
            size_t n = e ? (size_t)(e - p - k - 1) : strlen(p + k + 1);
            if (n >= cap)
                n = cap - 1;
            memcpy(out, p + k + 1, n);
            out[n] = 0;
            return out;
        }
        p = strchr(p, '\n');
        if (p)
            p++;
    }
    return NULL;
}

static int walk(void)
{
    static char buf[65536];
    char id[32], last[32], c[160];
    int fd = open_sock(), restarts = 0, count = 0, lines = 0;
    if (fd < 0) {
        printf("ERROR connect %s\n", strerror(errno));
        return 2;
    }
    int n = request(fd, "SCAN_RESULTS", buf, sizeof buf, 2000);
    if (n >= 0) {
        for (int i = 0; i < n; i++)
            lines += buf[i] == '\n';
        printf("scan_results bytes %d lines %d\n", n, lines);
    }
    double t0 = now();
    snprintf(c, sizeof c, "BSS FIRST MASK=0x1887");
    last[0] = 0;
    for (;;) {
        n = request(fd, c, buf, sizeof buf, 2000);
        if (n < 0) {
            printf("ERROR %s\n", strerror(-n));
            break;
        }
        if (n == 0 || !field(buf, "id", id, sizeof id)) {
            char lid[32];
            n = request(fd, "BSS LAST MASK=0x1", buf, sizeof buf, 2000);
            if (n > 0 && field(buf, "id", lid, sizeof lid) && strcmp(lid, last) && restarts < 2) {
                printf("walk restart: last read %s, table last %s\n", last, lid);
                restarts++;
                count = 0;
                snprintf(c, sizeof c, "BSS FIRST MASK=0x1887");
                continue;
            }
            break;
        }
        count++;
        for (char* p = buf; *p; p++)
            if (*p == '\n')
                *p = '\t';
        printf("bss %s\n", buf);
        snprintf(last, sizeof last, "%s", id);
        snprintf(c, sizeof c, "BSS NEXT-%s MASK=0x1887", id);
    }
    printf("walk %d entries %d restarts %.0f ms\n", count, restarts, (now() - t0) * 1000);
    drop(fd);
    return 0;
}

static void on_term(int s)
{
    (void)s;
    stop = 1;
}

static int attach(int* fd)
{
    char buf[256];
    drop(*fd);
    *fd = open_sock();
    if (*fd < 0)
        return -errno;
    int n = request(*fd, "ATTACH", buf, sizeof buf, 2000);
    if (n < 0)
        return n;
    return strncmp(buf, "OK", 2) ? -EPROTO : 0;
}

static int mon(const char* stall)
{
    static char buf[8192];
    int fd = -1, stalled = 0, waiting = 0;
    double next = 0, sent = 0;
    struct stat st;
    signal(SIGTERM, on_term);
    signal(SIGINT, on_term);
    setvbuf(stdout, NULL, _IOLBF, 0);
    int r = attach(&fd);
    printf("%.3f attach %s %s\n", now(), r ? strerror(-r) : "ok", local);
    next = now() + 5;
    while (!stop) {
        int s = stat(stall, &st) == 0;
        if (s != stalled) {
            stalled = s;
            printf("%.3f stall %s\n", now(), s ? "start" : "end");
            next = now() + 5;
        }
        if (stalled) {
            usleep(100000);
            continue;
        }
        if (fd < 0) {
            r = attach(&fd);
            printf("%.3f reattach %s\n", now(), r ? strerror(-r) : "ok");
            if (r)
                usleep(1000000);
            next = now() + 5;
            continue;
        }
        if (waiting && now() - sent > 2) {
            printf("%.3f no PONG\n", now());
            waiting = 0;
            r = attach(&fd);
            printf("%.3f reattach %s\n", now(), r ? strerror(-r) : "ok");
        }
        if (now() >= next) {
            if (send(fd, "PING", 4, 0) < 0) {
                printf("%.3f PING send %s\n", now(), strerror(errno));
                r = attach(&fd);
                printf("%.3f reattach %s\n", now(), r ? strerror(-r) : "ok");
            } else {
                waiting = 1;
                sent = now();
            }
            next = now() + 5;
        }
        struct pollfd p = {fd, POLLIN, 0};
        if (poll(&p, 1, 100) <= 0)
            continue;
        ssize_t n = recv(fd, buf, sizeof buf - 1, 0);
        if (n < 0) {
            printf("%.3f recv %s\n", now(), strerror(errno));
            drop(fd);
            fd = -1;
            continue;
        }
        buf[n] = 0;
        if (n && buf[n - 1] == '\n')
            buf[n - 1] = 0;
        if (!strcmp(buf, "PONG")) {
            waiting = 0;
            continue;
        }
        printf("%.3f %s\n", now(), buf);
    }
    if (fd >= 0) {
        request(fd, "DETACH", buf, sizeof buf, 500);
        drop(fd);
    }
    printf("%.3f mon end\n", now());
    return 0;
}

int main(int argc, char** argv)
{
    if (argc < 4) {
        fprintf(stderr, "usage: wpaprobe CTRL DIR cmd MS COMMAND | walk | mon STALLFILE\n");
        return 2;
    }
    ctrl = argv[1];
    dir = argv[2];
    if (!strcmp(argv[3], "cmd") && argc >= 6)
        return cmd_one(argv[5], atoi(argv[4]));
    if (!strcmp(argv[3], "walk"))
        return walk();
    if (!strcmp(argv[3], "mon") && argc >= 5)
        return mon(argv[4]);
    fprintf(stderr, "wpaprobe: bad arguments\n");
    return 2;
}
