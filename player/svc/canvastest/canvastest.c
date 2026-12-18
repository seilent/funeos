#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "wire.h"

enum { kCtl = 3, kPayload = 5, kMax = 65536, kFrameGapMs = 20, kNoteGapMs = 6000, kLateQuitMs = 200 };

struct Buf {
    int fd;
    uint8_t* p;
    uint32_t w, h, stride, format;
    size_t size;
};

static struct Buf bufs[2] = {{-1, NULL, 0, 0, 0, 0, 0}, {-1, NULL, 0, 0, 0, 0, 0}};
static uint16_t seq;
static int last = -1, inflight, paused, frames;
static char mode[17];
static int64_t quit_at = -1;

struct Out {
    uint8_t b[512];
    size_t n;
};

static void put(struct Out* o, uint8_t tag, const void* v, size_t n)
{
    if (o->n + 3 + n > sizeof o->b)
        return;
    o->b[o->n++] = tag;
    o->b[o->n++] = (uint8_t)n;
    o->b[o->n++] = (uint8_t)(n >> 8);
    memcpy(o->b + o->n, v, n);
    o->n += n;
}

static void put_u(struct Out* o, uint8_t tag, uint64_t v, size_t n)
{
    uint8_t b[8];
    for (size_t k = 0; k < n; k++)
        b[k] = (uint8_t)(v >> (8 * k));
    put(o, tag, b, n);
}

static void send_msg(uint8_t type, uint8_t flags, uint16_t s, const struct Out* body)
{
    uint8_t pkt[CT_HEADER + sizeof body->b];
    size_t n = body ? body->n : 0;
    pkt[0] = (uint8_t)n;
    pkt[1] = (uint8_t)(n >> 8);
    pkt[2] = type;
    pkt[3] = flags;
    pkt[4] = (uint8_t)s;
    pkt[5] = (uint8_t)(s >> 8);
    if (n)
        memcpy(pkt + CT_HEADER, body->b, n);
    if (send(kCtl, pkt, CT_HEADER + n, MSG_NOSIGNAL) < 0 && errno == EPIPE)
        _exit(0);
}

struct Field {
    uint8_t tag;
    const uint8_t* v;
    size_t n;
};

static int fields(const uint8_t* p, size_t n, struct Field* f, int max)
{
    int k = 0;
    size_t at = 0;
    while (at + 3 <= n && k < max) {
        size_t len = (size_t)p[at + 1] | (size_t)p[at + 2] << 8;
        if (at + 3 + len > n)
            break;
        f[k].tag = p[at];
        f[k].v = p + at + 3;
        f[k].n = len;
        k++;
        at += 3 + len;
    }
    return k;
}

static uint64_t num(const struct Field* f, int n, uint8_t tag)
{
    for (int k = 0; k < n; k++)
        if (f[k].tag == tag) {
            uint64_t v = 0;
            for (size_t b = 0; b < f[k].n && b < 8; b++)
                v |= (uint64_t)f[k].v[b] << (8 * b);
            return v;
        }
    return 0;
}

static int64_t now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static void prefs(const uint8_t* p, size_t n)
{
    struct Field f[16], r[4];
    int k = fields(p, n, f, 16);
    for (int i = 0; i < k; i++) {
        if (f[i].tag != CT_PREFS_PREF)
            continue;
        int m = fields(f[i].v, f[i].n, r, 4);
        char key[17] = "", val[17] = "";
        for (int j = 0; j < m; j++) {
            char* d = r[j].tag == CT_PREF_KEY ? key : r[j].tag == CT_PREF_VALUE ? val : NULL;
            if (d && r[j].n < 17) {
                memcpy(d, r[j].v, r[j].n);
                d[r[j].n] = 0;
            }
        }
        if (strcmp(key, "mode") != 0)
            continue;
        memcpy(mode, val, sizeof mode);
        fprintf(stderr, "mode %s\n", mode);
        if (!strcmp(mode, "exit"))
            _exit(3);
    }
}

static void buffer(const uint8_t* p, size_t n, int fd)
{
    struct Field f[8];
    int k = fields(p, n, f, 8);
    uint32_t i = (uint32_t)num(f, k, CT_BUFFER_INDEX);
    struct stat st;
    int seals = fd >= 0 ? fcntl(fd, F_GET_SEALS) : -1;
    int got = fd >= 0 && fstat(fd, &st) == 0;
    long long size = got ? (long long)st.st_size : -1, alloc = got ? (long long)st.st_blocks * 512 : -1;
    fprintf(stderr, "buffer %u %ux%u stride %u format %u size %lld alloc %lld seals %d\n", i,
            (unsigned)num(f, k, CT_BUFFER_WIDTH), (unsigned)num(f, k, CT_BUFFER_HEIGHT),
            (unsigned)num(f, k, CT_BUFFER_STRIDE), (unsigned)num(f, k, CT_BUFFER_FORMAT), size, alloc, seals);
    size_t len = (size_t)num(f, k, CT_BUFFER_STRIDE) * (size_t)num(f, k, CT_BUFFER_HEIGHT);
    if (i > 1 || fd < 0 || len == 0) {
        if (fd >= 0)
            close(fd);
        return;
    }
    void* m = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (m == MAP_FAILED) {
        fprintf(stderr, "buffer %u map failed\n", i);
        close(fd);
        return;
    }
    bufs[i].fd = fd;
    bufs[i].p = m;
    bufs[i].size = len;
    bufs[i].w = (uint32_t)num(f, k, CT_BUFFER_WIDTH);
    bufs[i].h = (uint32_t)num(f, k, CT_BUFFER_HEIGHT);
    bufs[i].stride = (uint32_t)num(f, k, CT_BUFFER_STRIDE);
    bufs[i].format = (uint32_t)num(f, k, CT_BUFFER_FORMAT);
}

static void frame(int index, uint32_t x1, uint32_t y1)
{
    struct Out o = {.n = 0};
    put_u(&o, CT_FRAME_INDEX, (uint64_t)index, 1);
    put_u(&o, CT_FRAME_X0, 0, 2);
    put_u(&o, CT_FRAME_Y0, 0, 2);
    put_u(&o, CT_FRAME_X1, x1, 2);
    put_u(&o, CT_FRAME_Y1, y1, 2);
    send_msg(CT_MSG_FRAME, 0, ++seq, &o);
}

static void spin(int notes)
{
    int64_t at = now_ms();
    for (volatile unsigned long x = 0;; x++) {
        if (!notes || (x & 0xffff) || now_ms() - at < kNoteGapMs)
            continue;
        at = now_ms();
        struct Out o = {.n = 0};
        put(&o, CT_NOTICE_TITLE, "spin", 4);
        put(&o, CT_NOTICE_TEXT, "on", 2);
        send_msg(CT_MSG_NOTICE, 0, ++seq, &o);
    }
}

static void draw(void)
{
    if (!strcmp(mode, "index2")) {
        frame(2, 1, 1);
        return;
    }
    if (!bufs[0].p || !bufs[1].p || !strcmp(mode, "idle"))
        return;
    int i = last == 0 ? 1 : 0;
    if (!strcmp(mode, "same") && last >= 0)
        i = last;
    struct Buf* b = &bufs[i];
    uint8_t fill = (uint8_t)(1 + frames % 250);
    for (uint32_t y = 0; y < b->h; y++)
        memset(b->p + (size_t)y * b->stride, fill, b->stride);
    frames++;
    last = i;
    inflight = 1;
    frame(i, !strcmp(mode, "badrect") ? b->w + 1 : b->w, b->h);
    if (!strcmp(mode, "flight"))
        frame(i == 0 ? 1 : 0, b->w, b->h);
}

static void payload(void)
{
    struct stat st;
    if (fstat(kPayload, &st) != 0)
        return;
    uint8_t head[32];
    ssize_t n = pread(kPayload, head, sizeof head - 1, 0);
    head[n > 0 ? n : 0] = 0;
    for (ssize_t k = 0; k < n; k++)
        if (head[k] < 0x20 || head[k] > 0x7e)
            head[k] = '.';
    fprintf(stderr, "payload %lld bytes uid %u head %s\n", (long long)st.st_size, (unsigned)getuid(), head);
}

static void handle(const uint8_t* pkt, size_t n, int fd)
{
    if (n < CT_HEADER) {
        if (fd >= 0)
            close(fd);
        return;
    }
    size_t len = (size_t)pkt[0] | (size_t)pkt[1] << 8;
    uint8_t type = pkt[2], flags = pkt[3];
    uint16_t s = (uint16_t)(pkt[4] | pkt[5] << 8);
    const uint8_t* body = pkt + CT_HEADER;
    if (len > n - CT_HEADER)
        len = n - CT_HEADER;
    struct Field f[8];
    int k = fields(body, len, f, 8);
    if (type == CT_MSG_BUFFER) {
        buffer(body, len, fd);
        return;
    }
    if (fd >= 0)
        close(fd);
    switch (type) {
    case CT_MSG_PING:
        if (!(flags & CT_FLAG_REPLY))
            send_msg(CT_MSG_PING, CT_FLAG_REPLY, s, NULL);
        break;
    case CT_MSG_QUIT:
        fprintf(stderr, "quit reason %u\n", (unsigned)num(f, k, CT_QUIT_REASON));
        if (!strcmp(mode, "late"))
            quit_at = now_ms() + kLateQuitMs;
        else if (strcmp(mode, "noquit") != 0)
            _exit(0);
        break;
    case CT_MSG_SET_PREFS:
        prefs(body, len);
        break;
    case CT_MSG_DONE:
        fprintf(stderr, "done %u\n", (unsigned)num(f, k, CT_DONE_INDEX));
        inflight = 0;
        if (!strcmp(mode, "eager") || !strcmp(mode, "late"))
            draw();
        break;
    case CT_MSG_INPUT:
        fprintf(stderr, "input kind %u x %u y %u pointer %u ms %u key %u steps %d\n",
                (unsigned)num(f, k, CT_INPUT_KIND), (unsigned)num(f, k, CT_INPUT_X), (unsigned)num(f, k, CT_INPUT_Y),
                (unsigned)num(f, k, CT_INPUT_POINTER), (unsigned)num(f, k, CT_INPUT_MS),
                (unsigned)num(f, k, CT_INPUT_KEY), (int)(int32_t)num(f, k, CT_INPUT_STEPS));
        break;
    case CT_MSG_CANCEL:
        fprintf(stderr, "cancel\n");
        break;
    case CT_MSG_PAUSE:
        fprintf(stderr, "pause\n");
        if (!strcmp(mode, "spin") || !strcmp(mode, "spinnote"))
            spin(!strcmp(mode, "spinnote"));
        if (strcmp(mode, "nopause") != 0 && strcmp(mode, "eager") != 0 && strcmp(mode, "late") != 0)
            paused = 1;
        break;
    case CT_MSG_RESUME:
        fprintf(stderr, "resume\n");
        paused = 0;
        break;
    default:
        break;
    }
}

static int take(uint8_t* pkt, int* fd, int wait)
{
    *fd = -1;
    struct iovec io = {pkt, kMax};
    union {
        struct cmsghdr h;
        char b[CMSG_SPACE(sizeof(int))];
    } ctl;
    struct msghdr m;
    memset(&m, 0, sizeof m);
    m.msg_iov = &io;
    m.msg_iovlen = 1;
    m.msg_control = ctl.b;
    m.msg_controllen = sizeof ctl.b;
    ssize_t n = recvmsg(kCtl, &m, MSG_CMSG_CLOEXEC | (wait ? 0 : MSG_DONTWAIT));
    if (n == 0)
        _exit(0);
    if (n < 0) {
        if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)
            return -1;
        _exit(0);
    }
    struct cmsghdr* c = CMSG_FIRSTHDR(&m);
    if (c && c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_RIGHTS)
        memcpy(fd, CMSG_DATA(c), sizeof(int));
    return (int)n;
}

int main(int argc, char** argv)
{
    static uint8_t pkt[kMax];
    signal(SIGPIPE, SIG_IGN);
    const char* id = "canvastest";
    if (argc > 0 && !strncmp(argv[0], "funeos-", 7) && argv[0][7])
        id = argv[0] + 7;
    int fd;
    int n = take(pkt, &fd, 0);
    if (n > 0)
        handle(pkt, (size_t)n, fd);
    payload();
    if (!strcmp(mode, "nohello"))
        for (;;)
            pause();
    struct Out h = {.n = 0};
    put_u(&h, CT_HELLO_MAGIC, CT_MAGIC, 4);
    put_u(&h, CT_HELLO_MAJOR, CT_MAJOR, 1);
    put_u(&h, CT_HELLO_MINOR, CT_MINOR, 1);
    put_u(&h, CT_HELLO_FEATURES, 0, 8);
    put(&h, CT_HELLO_ID, id, strlen(id));
    put_u(&h, CT_HELLO_VERSION, CT_VERSION, 4);
    send_msg(CT_MSG_HELLO, CT_FLAG_WANT, ++seq, &h);
    int64_t next = now_ms();
    for (;;) {
        if (quit_at >= 0 && now_ms() >= quit_at)
            _exit(0);
        int ready = bufs[0].p && bufs[1].p && !inflight && !paused;
        int timeout = -1;
        if (ready || !strcmp(mode, "index2"))
            timeout = (int)(next > now_ms() ? next - now_ms() : 0);
        if (quit_at >= 0) {
            int q = (int)(quit_at > now_ms() ? quit_at - now_ms() : 0);
            timeout = timeout < 0 || q < timeout ? q : timeout;
        }
        struct pollfd p = {kCtl, POLLIN, 0};
        int r = poll(&p, 1, timeout);
        if (r > 0) {
            while ((n = take(pkt, &fd, 0)) > 0)
                handle(pkt, (size_t)n, fd);
            continue;
        }
        if (r < 0 && errno != EINTR)
            return 0;
        if (now_ms() >= next) {
            next = now_ms() + kFrameGapMs;
            if (!strcmp(mode, "index2")) {
                draw();
                mode[0] = 0;
            } else if (ready) {
                draw();
            }
        }
    }
}
