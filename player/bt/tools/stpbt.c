#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <poll.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <time.h>
#include <unistd.h>

enum {
    kCmd = 0x01,
    kAcl = 0x02,
    kSco = 0x03,
    kEvt = 0x04,
    kStpMax = 16384,
    kVhciMax = 1028,
    kOpenMs = 30000,
    kOpenStepMs = 200,
    kCmdMs = 2000,
    kFullMs = 1000,
    kFullStepMs = 5,
    kResetStart = 88,
    kResetEnd = 99,
    kReadBufferSize = 0x1005,
    kSetAddr = 0xfc1a,
    kSetRadio = 0xfc79,
    kSetTxPower = 0xfc93,
    kSetSleep = 0xfc7a,
    kReset = 0x0c03,
    kRecMin = 36,
    kRecMax = 64,
};

struct out {
    uint8_t b[4096];
    size_t len, off;
    long full_since;
};

static int stp = -1, vh = -1;
static uint8_t rx[kStpMax + 2048];
static size_t rx_len;
static struct out tx;
static int acl_mtu, sco_mtu;
static int want_op = -1, got_status = -1;

static void die(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    fputs("funeos-stpbt: ", stderr);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
    exit(1);
}

static long now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
}

static void sleep_ms(long ms) {
    struct timespec ts = {ms / 1000, ms % 1000 * 1000000L};
    while (nanosleep(&ts, &ts) < 0 && errno == EINTR) {
    }
}

static long frame_len(const uint8_t *p, size_t n) {
    switch (p[0]) {
    case kCmd:
        return n < 4 ? 0 : 4 + p[3];
    case kAcl:
        return n < 5 ? 0 : 5 + (p[3] | p[4] << 8);
    case kSco:
        return n < 4 ? 0 : 4 + p[3];
    case kEvt:
        return n < 3 ? 0 : 3 + p[2];
    }
    return -1;
}

static void stp_error(const char *what, int e) {
    if (e == kResetStart || e == kResetEnd)
        die("%s /dev/stpbt: chip reset (%d), closing both ends", what, e);
    die("%s /dev/stpbt: %s", what, strerror(e));
}

static void deliver(const uint8_t *p, long n) {
    if (p[0] == kEvt && p[1] == 0x0e && n >= 10 && (p[4] | p[5] << 8) == kReadBufferSize && p[6] == 0) {
        acl_mtu = p[7] | p[8] << 8;
        sco_mtu = p[9];
    }
    if (vh < 0) {
        if (p[0] == kEvt && p[1] == 0x0e && n >= 7 && (p[4] | p[5] << 8) == want_op)
            got_status = p[6];
        else if (p[0] == kEvt && p[1] == 0x0f && n >= 7 && (p[5] | p[6] << 8) == want_op)
            got_status = p[3];
        return;
    }
    ssize_t w = write(vh, p, n);
    if (w != n)
        die("write of a %ld byte packet to /dev/vhci: %s", n, w < 0 ? strerror(errno) : "short");
}

static void stp_read(void) {
    ssize_t n = read(stp, rx + rx_len, kStpMax);
    if (n < 0) {
        if (errno == EAGAIN || errno == EINTR)
            return;
        stp_error("read from", errno);
    }
    if (n == 0)
        die("read from /dev/stpbt returned 0");
    rx_len += n;
    size_t at = 0;
    while (at < rx_len) {
        const uint8_t *p = rx + at;
        long l = frame_len(p, rx_len - at);
        if (l < 0 || p[0] == kCmd)
            die("byte %#04x from /dev/stpbt starts no controller packet", p[0]);
        if (l == 0)
            break;
        if (l > kVhciMax)
            die("a %ld byte packet of type %d from /dev/stpbt is over the %d bytes /dev/vhci takes", l, p[0],
                kVhciMax);
        if ((size_t)l > rx_len - at)
            break;
        deliver(p, l);
        at += l;
    }
    memmove(rx, rx + at, rx_len - at);
    rx_len -= at;
}

static void stp_write(void) {
    while (tx.len) {
        size_t n = tx.len - tx.off;
        ssize_t w = write(stp, tx.b + tx.off, n < kStpMax ? n : kStpMax);
        if (w < 0) {
            if (errno == EINTR)
                continue;
            if (errno != ENOSPC)
                stp_error("write to", errno);
            long t = now_ms();
            if (!tx.full_since)
                tx.full_since = t;
            else if (t - tx.full_since >= kFullMs)
                die("the STP window stayed full for %d ms", kFullMs);
            return;
        }
        if (w == 0)
            die("write to /dev/stpbt took 0 of %zu bytes", n);
        tx.full_since = 0;
        tx.off += w;
        if (tx.off == tx.len)
            tx.len = tx.off = 0;
    }
}

static void queue(const uint8_t *p, size_t n) {
    if (n > sizeof tx.b)
        die("a %zu byte packet is over the bridge's %zu", n, sizeof tx.b);
    memcpy(tx.b, p, n);
    tx.len = n;
    tx.off = 0;
    tx.full_since = 0;
}

static void command(const uint8_t *c, size_t n) {
    if (frame_len(c, n) != (long)n || c[0] != kCmd)
        die("a vendor command of %zu bytes is no HCI command", n);
    want_op = c[1] | c[2] << 8;
    got_status = -1;
    queue(c, n);
    long t0 = now_ms();
    while (tx.len || got_status < 0) {
        long left = kCmdMs - (now_ms() - t0);
        if (left <= 0)
            die("no answer to command %#06x in %d ms", want_op, kCmdMs);
        if (tx.len) {
            stp_write();
            if (!tx.len)
                continue;
            left = kFullStepMs;
        }
        struct pollfd p = {stp, POLLIN, 0};
        int r = poll(&p, 1, (int)left);
        if (r < 0 && errno != EINTR)
            die("poll: %s", strerror(errno));
        if (r > 0 && p.revents & (POLLERR | POLLHUP | POLLNVAL))
            die("/dev/stpbt hung up");
        if (r > 0 && p.revents & POLLIN)
            stp_read();
    }
    if (got_status != 0)
        die("command %#06x answered status %#04x", want_op, got_status);
}

static void host_read(void) {
    ssize_t n = read(vh, tx.b, sizeof tx.b);
    if (n < 0) {
        if (errno == EAGAIN || errno == EINTR)
            return;
        die("read from /dev/vhci: %s", strerror(errno));
    }
    if (n == 0)
        die("read from /dev/vhci returned 0");
    long l = frame_len(tx.b, n);
    if (l != n || tx.b[0] == kEvt)
        die("a %zd byte host packet of type %d does not match its header", n, tx.b[0]);
    if (tx.b[0] == kAcl && acl_mtu && l - 5 > acl_mtu)
        die("a %ld byte ACL packet from the host is over the controller's %d", l - 5, acl_mtu);
    if (tx.b[0] == kSco && sco_mtu && l - 4 > sco_mtu)
        die("a %ld byte SCO packet from the host is over the controller's %d", l - 4, sco_mtu);
    tx.len = n;
    tx.off = 0;
    tx.full_since = 0;
}

static void vendor(int op, const uint8_t *p, int n) {
    uint8_t c[4 + 16] = {kCmd, (uint8_t)(op & 0xff), (uint8_t)(op >> 8), (uint8_t)n};
    if (n)
        memcpy(c + 4, p, n);
    command(c, 4 + n);
}

static void record(const char *path, uint8_t r[kRecMax]) {
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0)
        die("%s: %s", path, strerror(errno));
    ssize_t n = read(fd, r, kRecMax);
    int e = errno;
    close(fd);
    if (n < 0)
        die("%s: %s", path, strerror(e));
    if (n < kRecMin)
        die("%s holds %zd bytes, a Bluetooth record holds at least %d", path, n, kRecMin);
    static const uint8_t zero[6];
    if (!memcmp(r, zero, sizeof zero))
        die("%s holds no BD address", path);
}

static void usage(void) {
    fputs("usage: funeos-stpbt -u UID -r RECORD STPBT VHCI\n", stderr);
    exit(2);
}

int main(int argc, char **argv) {
    int uid = 0, o;
    const char *rec_path = NULL;
    while ((o = getopt(argc, argv, "u:r:")) != -1) {
        switch (o) {
        case 'u': {
            char *end;
            long v = strtol(optarg, &end, 10);
            if (end == optarg || *end || v <= 0 || v > 65535)
                usage();
            uid = (int)v;
            break;
        }
        case 'r':
            rec_path = optarg;
            break;
        default:
            usage();
        }
    }
    if (uid <= 0 || !rec_path || argc - optind != 2)
        usage();
    const char *stp_path = argv[optind], *vh_path = argv[optind + 1];
    uint8_t rec[kRecMax];
    record(rec_path, rec);

    if (setgroups(0, NULL) < 0 || setgid((gid_t)uid) < 0 || setuid((uid_t)uid) < 0 || getuid() != (uid_t)uid ||
        prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) < 0)
        die("dropping to uid %d: %s", uid, strerror(errno));

    long t0 = now_ms();
    while ((stp = open(stp_path, O_RDWR | O_NONBLOCK | O_CLOEXEC)) < 0) {
        int e = errno;
        if ((e != ENODEV && e != ENOENT) || now_ms() - t0 >= kOpenMs)
            die("open %s: %s after %ld ms", stp_path, strerror(e), now_ms() - t0);
        sleep_ms(kOpenStepMs);
    }
    for (;;) {
        ssize_t n = read(stp, rx, kStpMax);
        if (n > 0)
            continue;
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0 && errno != EAGAIN)
            stp_error("read from", errno);
        break;
    }

    static const uint8_t chip_addr[6] = {0x00, 0x00, 0x46, 0x85, 0x90, 0x01};
    if (memcmp(rec, chip_addr, sizeof chip_addr)) {
        uint8_t a[6] = {rec[5], rec[4], rec[3], rec[2], rec[1], rec[0]};
        vendor(kSetAddr, a, sizeof a);
    }
    vendor(kSetRadio, rec + 12, 6);
    vendor(kSetTxPower, rec + 27, 3);
    vendor(kSetSleep, rec + 18, 7);
    vendor(kReset, NULL, 0);

    vh = open(vh_path, O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (vh < 0)
        die("open %s: %s", vh_path, strerror(errno));
    for (;;) {
        struct pollfd p[2] = {{stp, POLLIN, 0}, {vh, tx.len ? 0 : POLLIN, 0}};
        int r = poll(p, 2, tx.len ? kFullStepMs : -1);
        if (r < 0) {
            if (errno == EINTR)
                continue;
            die("poll: %s", strerror(errno));
        }
        if (p[0].revents & (POLLERR | POLLHUP | POLLNVAL))
            die("/dev/stpbt hung up");
        if (p[1].revents & (POLLERR | POLLHUP | POLLNVAL))
            die("/dev/vhci hung up");
        if (p[0].revents & POLLIN)
            stp_read();
        if (!tx.len && p[1].revents & POLLIN)
            host_read();
        stp_write();
    }
}
