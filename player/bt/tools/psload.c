#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

enum {
    kSlipEnd = 0xc0,
    kSlipEsc = 0xdb,
    kSlipEscEnd = 0xdc,
    kSlipEscEsc = 0xdd,
    kChanAck = 0,
    kChanLink = 1,
    kChanHci = 5,
    kHeader = 4,
    kHciMax = 258,
    kRxMax = 512,
    kResendUs = 32500,
    kStepMs = 6500,
    kWordsMax = 119,
    kKeysMax = 256,
    kFileMax = 65536,
    kBccmdMin = 9,
    kSetReq = 0x0002,
    kGetResp = 0x0001,
    kVarPs = 0x7003,
    kVarWarmReset = 0x4002,
    kStoreRam = 0x0008,
};

enum { kUninit, kInit, kActive };

struct key {
    uint16_t id;
    int n;
    uint16_t w[kWordsMax];
};

static const uint8_t le_sync[4] = {0xda, 0xdc, 0xed, 0xed};
static const uint8_t le_sync_resp[4] = {0xac, 0xaf, 0xef, 0xee};
static const uint8_t le_conf[4] = {0xad, 0xef, 0xac, 0xed};
static const uint8_t le_conf_resp[4] = {0xde, 0xad, 0xd0, 0xd0};

static int fd = -1, link_state = kUninit, conf_early;
static const char *dev, *step = "open";
static int seq, ack, sent_open, ack_due;
static long long deadline, next_send;
static uint8_t tx[kHciMax];
static size_t tx_len;
static uint8_t rx[kRxMax];
static size_t rx_len;
static int rx_esc, rx_bad;
static int bccmd_seq, want_seq = -1, want_var = -1, got_status = -1;
static struct key keys[kKeysMax];
static int nkeys;

static void die(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "funeos-psload: %s: ", step);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
    exit(1);
}

static long long now_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000000LL + ts.tv_nsec / 1000;
}

static int wait_ms(long long until) {
    long long t = now_us();
    return until > t ? (int)((until - t + 999) / 1000) : 0;
}

static uint16_t crc_step(uint16_t c, uint8_t b) {
    static const uint16_t t[16] = {0x0000, 0x1081, 0x2102, 0x3183, 0x4204, 0x5285, 0x6306, 0x7387,
                                   0x8408, 0x9489, 0xa50a, 0xb58b, 0xc60c, 0xd68d, 0xe70e, 0xf78f};
    c = (uint16_t)(c >> 4 ^ t[(c ^ b) & 0xf]);
    return (uint16_t)(c >> 4 ^ t[(c ^ b >> 4) & 0xf]);
}

static uint16_t crc_of(const uint8_t *h, const uint8_t *p, size_t n) {
    uint16_t c = 0xffff, r = 0;
    for (int i = 0; i < kHeader; i++)
        c = crc_step(c, h[i]);
    for (size_t i = 0; i < n; i++)
        c = crc_step(c, p[i]);
    for (int i = 0; i < 16; i++, c >>= 1)
        r = (uint16_t)(r << 1 | (c & 1));
    return r;
}

static void write_all(const uint8_t *b, size_t n) {
    while (n) {
        ssize_t w = write(fd, b, n);
        if (w > 0) {
            b += w;
            n -= (size_t)w;
            continue;
        }
        if (w < 0 && errno == EINTR)
            continue;
        if (w < 0 && errno != EAGAIN)
            die("write to %s: %s", dev, strerror(errno));
        if (now_us() >= deadline)
            die("%s took no bytes in %d ms", dev, kStepMs);
        struct pollfd p = {fd, POLLOUT, 0};
        if (poll(&p, 1, wait_ms(deadline)) < 0 && errno != EINTR)
            die("poll %s: %s", dev, strerror(errno));
    }
}

static size_t put(uint8_t *f, size_t n, uint8_t c) {
    if (c == kSlipEnd || c == kSlipEsc) {
        f[n++] = kSlipEsc;
        f[n++] = c == kSlipEnd ? kSlipEscEnd : kSlipEscEsc;
    } else {
        f[n++] = c;
    }
    return n;
}

static void frame(uint8_t flags, int chan, const uint8_t *p, size_t len) {
    uint8_t h[kHeader] = {flags, (uint8_t)(chan | (len & 0xf) << 4), (uint8_t)(len >> 4)};
    uint8_t f[2 + 2 * (kHeader + kHciMax + 2)];
    size_t n = 0;
    h[3] = (uint8_t)~(h[0] + h[1] + h[2]);
    uint16_t c = crc_of(h, p, len);
    f[n++] = kSlipEnd;
    for (int i = 0; i < kHeader; i++)
        n = put(f, n, h[i]);
    for (size_t i = 0; i < len; i++)
        n = put(f, n, p[i]);
    n = put(f, n, (uint8_t)(c >> 8));
    n = put(f, n, (uint8_t)c);
    f[n++] = kSlipEnd;
    write_all(f, n);
}

static void send_link(const uint8_t *le) {
    frame(0x40, kChanLink, le, 4);
}

static void send_ack(void) {
    frame((uint8_t)(0x40 | ack << 3), kChanAck, NULL, 0);
    ack_due = 0;
}

static void send_command(void) {
    frame((uint8_t)(0xc0 | ack << 3 | seq), kChanHci, tx, tx_len);
    ack_due = 0;
}

static void link_packet(const uint8_t *p, size_t n) {
    if (n != 4)
        return;
    if (!memcmp(p, le_sync, 4)) {
        if (link_state == kActive)
            die("the chip restarted the BCSP link");
        send_link(le_sync_resp);
    } else if (!memcmp(p, le_sync_resp, 4)) {
        if (link_state == kUninit) {
            link_state = kInit;
            send_link(le_conf);
            if (conf_early)
                send_link(le_conf_resp);
            next_send = now_us() + kResendUs;
        }
    } else if (!memcmp(p, le_conf, 4)) {
        if (link_state != kUninit)
            send_link(le_conf_resp);
        else
            conf_early = 1;
    } else if (!memcmp(p, le_conf_resp, 4)) {
        if (link_state == kInit)
            link_state = kActive;
    }
}

static void deliver(int chan, const uint8_t *p, size_t n) {
    if (chan != kChanHci || n < 13 || p[0] != 0xff || p[2] != 0xc2)
        return;
    if ((p[3] | p[4] << 8) != kGetResp || (p[7] | p[8] << 8) != want_seq || (p[9] | p[10] << 8) != want_var)
        return;
    got_status = p[11] | p[12] << 8;
}

static void packet(void) {
    const uint8_t *h = rx, *p = rx + kHeader;
    if (rx_len < kHeader)
        return;
    if ((uint8_t)(h[0] + h[1] + h[2] + h[3]) != 0xff) {
        ack_due = 1;
        return;
    }
    size_t len = (size_t)(h[1] >> 4 | h[2] << 4), crc = h[0] >> 6 & 1;
    if (rx_len != kHeader + len + 2 * crc || (crc && crc_of(h, p, len) != (p[len] << 8 | p[len + 1]))) {
        ack_due = 1;
        return;
    }
    int chan = h[1] & 0xf;
    if (chan == kChanLink) {
        link_packet(p, len);
        return;
    }
    if (sent_open && (h[0] >> 3 & 7) == ((seq + 1) & 7)) {
        sent_open = 0;
        seq = (seq + 1) & 7;
    }
    if (!len || link_state != kActive)
        return;
    if (h[0] & 0x80) {
        ack_due = 1;
        if ((h[0] & 7) != ack)
            return;
        ack = (ack + 1) & 7;
    }
    deliver(chan, p, len);
}

static void receive(void) {
    uint8_t b[256];
    ssize_t n = read(fd, b, sizeof b);
    if (n < 0) {
        if (errno == EAGAIN || errno == EINTR)
            return;
        die("read from %s: %s", dev, strerror(errno));
    }
    for (ssize_t i = 0; i < n; i++) {
        uint8_t c = b[i];
        if (c == kSlipEnd) {
            if (rx_bad)
                ack_due = 1;
            else
                packet();
            rx_len = 0;
            rx_esc = rx_bad = 0;
            continue;
        }
        if (rx_esc) {
            rx_esc = 0;
            if (c != kSlipEscEnd && c != kSlipEscEsc) {
                rx_bad = 1;
                continue;
            }
            c = c == kSlipEscEnd ? kSlipEnd : kSlipEsc;
        } else if (c == kSlipEsc) {
            rx_esc = 1;
            continue;
        }
        if (rx_len == sizeof rx)
            rx_bad = 1;
        else
            rx[rx_len++] = c;
    }
}

static void pump(long long until) {
    struct pollfd p = {fd, POLLIN, 0};
    int r = poll(&p, 1, wait_ms(until));
    if (r < 0 && errno != EINTR)
        die("poll %s: %s", dev, strerror(errno));
    if (r > 0 && p.revents & (POLLERR | POLLHUP | POLLNVAL))
        die("%s hung up", dev);
    if (r > 0 && p.revents & POLLIN)
        receive();
}

static void open_tty(void) {
    struct termios ti;
    fd = open(dev, O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0)
        die("%s: %s", dev, strerror(errno));
    tcflush(fd, TCIOFLUSH);
    if (tcgetattr(fd, &ti) < 0)
        die("tcgetattr %s: %s", dev, strerror(errno));
    cfmakeraw(&ti);
    ti.c_cflag |= CLOCAL | PARENB;
    ti.c_cflag &= ~(CRTSCTS | PARODD | CSIZE | CSTOPB);
    ti.c_cflag |= CS8;
    ti.c_cc[VMIN] = 1;
    ti.c_cc[VTIME] = 0;
    if (cfsetospeed(&ti, B115200) < 0 || cfsetispeed(&ti, B115200) < 0 || tcsetattr(fd, TCSANOW, &ti) < 0)
        die("%s at 115200 8E1: %s", dev, strerror(errno));
    tcflush(fd, TCIOFLUSH);
}

static void link_up(void) {
    step = "link";
    deadline = now_us() + kStepMs * 1000LL;
    while (link_state != kActive) {
        long long t = now_us();
        if (t >= deadline)
            die("no BCSP link on %s at 115200 in %d ms", dev, kStepMs);
        if (t >= next_send) {
            send_link(link_state == kUninit ? le_sync : le_conf);
            next_send = t + kResendUs;
        }
        pump(next_send < deadline ? next_send : deadline);
    }
}

static void command(int var, const uint8_t *v, size_t n, int answer) {
    size_t size = 5 + (n + 1) / 2;
    if (size < kBccmdMin)
        size = kBccmdMin;
    memset(tx, 0, sizeof tx);
    uint8_t h[14] = {0x00, 0xfc, (uint8_t)(size * 2 + 1), 0xc2, kSetReq & 0xff, kSetReq >> 8, (uint8_t)size,
                     (uint8_t)(size >> 8), (uint8_t)bccmd_seq, (uint8_t)(bccmd_seq >> 8), (uint8_t)var,
                     (uint8_t)(var >> 8)};
    memcpy(tx, h, sizeof h);
    if (n)
        memcpy(tx + sizeof h, v, n);
    tx_len = size * 2 + 4;
    want_seq = bccmd_seq;
    want_var = var;
    got_status = -1;
    bccmd_seq = (bccmd_seq + 1) & 0xffff;
    sent_open = 1;
    deadline = now_us() + kStepMs * 1000LL;
    long long next = 0;
    while (sent_open) {
        long long t = now_us();
        if (t >= deadline)
            die("no BCSP ack in %d ms", kStepMs);
        if (t >= next || ack_due) {
            send_command();
            next = t + kResendUs;
        }
        pump(next < deadline ? next : deadline);
    }
    if (!answer)
        return;
    deadline = now_us() + kStepMs * 1000LL;
    while (got_status < 0) {
        if (now_us() >= deadline)
            die("no answer in %d ms", kStepMs);
        pump(deadline);
        if (ack_due && got_status < 0)
            send_ack();
    }
    if (got_status)
        die("answered status %#06x", got_status);
}

static void load(const struct key *k) {
    uint8_t v[6 + 2 * kWordsMax] = {(uint8_t)k->id, (uint8_t)(k->id >> 8), (uint8_t)k->n, (uint8_t)(k->n >> 8),
                                    kStoreRam & 0xff, kStoreRam >> 8};
    for (int i = 0; i < k->n; i++) {
        v[6 + 2 * i] = (uint8_t)k->w[i];
        v[7 + 2 * i] = (uint8_t)(k->w[i] >> 8);
    }
    command(kVarPs, v, 6 + 2 * (size_t)k->n, 1);
}

static int hexval(char c) {
    if (c >= '0' && c <= '9')
        return c - '0';
    c |= 0x20;
    return c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

static const char *word(const char *s, unsigned *v) {
    int n = 0, d;
    *v = 0;
    while (n < 5 && (d = hexval(*s)) >= 0) {
        *v = *v << 4 | (unsigned)d;
        s++;
        n++;
    }
    return n >= 1 && n <= 4 ? s : NULL;
}

static void parse(const char *s, int line) {
    if (nkeys == kKeysMax)
        die("line %d: more than %d keys", line, kKeysMax);
    struct key *k = &keys[nkeys];
    unsigned v;
    const char *p = word(s + 1, &v);
    if (!p)
        die("line %d: no key of 1 to 4 hex digits after &", line);
    k->id = (uint16_t)v;
    while (*p == ' ' || *p == '\t')
        p++;
    if (*p++ != '=')
        die("line %d: no = after &%04x", line, k->id);
    k->n = 0;
    for (;;) {
        const char *q = p;
        while (*q == ' ' || *q == '\t' || *q == '\r')
            q++;
        if (!*q)
            break;
        if (q == p)
            die("line %d: &%04x has no space before word %d", line, k->id, k->n + 1);
        if (k->n == kWordsMax)
            die("line %d: &%04x has more than %d words", line, k->id, kWordsMax);
        p = word(q, &v);
        if (!p)
            die("line %d: &%04x word %d is not 1 to 4 hex digits", line, k->id, k->n + 1);
        k->w[k->n++] = (uint16_t)v;
    }
    if (!k->n)
        die("line %d: &%04x has no words", line, k->id);
    nkeys++;
}

static void read_psr(const char *path) {
    static char b[kFileMax + 2];
    size_t n = 0;
    ssize_t r;
    int f = open(path, O_RDONLY | O_CLOEXEC);
    if (f < 0)
        die("%s", strerror(errno));
    while (n <= kFileMax && (r = read(f, b + n, kFileMax + 1 - n)) != 0) {
        if (r < 0 && errno == EINTR)
            continue;
        if (r < 0)
            die("%s", strerror(errno));
        n += (size_t)r;
    }
    close(f);
    if (n > kFileMax)
        die("over %d bytes", kFileMax);
    b[n] = 0;
    int line = 1;
    for (char *s = b;; line++) {
        char *e = strchr(s, '\n');
        if (e)
            *e = 0;
        if (*s == '&')
            parse(s, line);
        if (!e)
            break;
        s = e + 1;
    }
    if (!nkeys)
        die("no PS key line");
}

int main(int argc, char **argv) {
    static char name[8];
    if (argc != 3) {
        fputs("usage: funeos-psload TTY PSR\n", stderr);
        return 2;
    }
    dev = argv[1];
    step = argv[2];
    read_psr(argv[2]);
    step = "open";
    open_tty();
    link_up();
    for (int i = 0; i < nkeys; i++) {
        snprintf(name, sizeof name, "&%04x", keys[i].id);
        step = name;
        load(&keys[i]);
    }
    step = "warm reset";
    command(kVarWarmReset, NULL, 0, 0);
    close(fd);
    printf("funeos-psload: %d keys of %s in the RAM store, warm reset sent\n", nkeys, argv[2]);
    return 0;
}
