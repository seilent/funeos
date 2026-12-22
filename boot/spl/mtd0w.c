#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <dirent.h>
#include <mtd/mtd-user.h>

static const char MARKER[] = "funeos-mtd0-writer";
static const char RMARK[] = "funeos.spl=repair";
static const char INTACT[] = "block 0 is intact, nothing to repair";

#define DEV "/dev/mtd0"
#define EB 0x20000u
#define WR 2048u
#define MTDSZ 0x80000u
#define IMGLEN 0x5958u
#define SENDLEN 0x6000u
#define TBL_OFF 0x5800u

typedef struct {
    uint32_t a, b, c, d;
    uint64_t bits;
    uint8_t buf[64];
    uint32_t n;
} md5_t;

static uint32_t md5_rol(uint32_t x, int c) {
    return (x << c) | (x >> (32 - c));
}

static void md5_block(md5_t *m, const uint8_t *p) {
    static const uint32_t K[64] = {
        0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee, 0xf57c0faf, 0x4787c62a, 0xa8304613, 0xfd469501,
        0x698098d8, 0x8b44f7af, 0xffff5bb1, 0x895cd7be, 0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821,
        0xf61e2562, 0xc040b340, 0x265e5a51, 0xe9b6c7aa, 0xd62f105d, 0x02441453, 0xd8a1e681, 0xe7d3fbc8,
        0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed, 0xa9e3e905, 0xfcefa3f8, 0x676f02d9, 0x8d2a4c8a,
        0xfffa3942, 0x8771f681, 0x6d9d6122, 0xfde5380c, 0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70,
        0x289b7ec6, 0xeaa127fa, 0xd4ef3085, 0x04881d05, 0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665,
        0xf4292244, 0x432aff97, 0xab9423a7, 0xfc93a039, 0x655b59c3, 0x8f0ccc92, 0xffeff47d, 0x85845dd1,
        0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1, 0xf7537e82, 0xbd3af235, 0x2ad7d2bb, 0xeb86d391};
    static const int S[64] = {
        7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22,
        5, 9, 14, 20, 5, 9, 14, 20, 5, 9, 14, 20, 5, 9, 14, 20,
        4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23,
        6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21};
    uint32_t w[16];
    int i;
    for (i = 0; i < 16; i++)
        w[i] = (uint32_t) p[i * 4] | ((uint32_t) p[i * 4 + 1] << 8) | ((uint32_t) p[i * 4 + 2] << 16) |
               ((uint32_t) p[i * 4 + 3] << 24);
    uint32_t a = m->a, b = m->b, c = m->c, d = m->d;
    for (i = 0; i < 64; i++) {
        uint32_t f;
        int g;
        if (i < 16) {
            f = (b & c) | (~b & d);
            g = i;
        } else if (i < 32) {
            f = (d & b) | (~d & c);
            g = (5 * i + 1) & 15;
        } else if (i < 48) {
            f = b ^ c ^ d;
            g = (3 * i + 5) & 15;
        } else {
            f = c ^ (b | ~d);
            g = (7 * i) & 15;
        }
        uint32_t t = d;
        d = c;
        c = b;
        b = b + md5_rol(a + f + K[i] + w[g], S[i]);
        a = t;
    }
    m->a += a;
    m->b += b;
    m->c += c;
    m->d += d;
}

static void md5_init(md5_t *m) {
    m->a = 0x67452301;
    m->b = 0xefcdab89;
    m->c = 0x98badcfe;
    m->d = 0x10325476;
    m->bits = 0;
    m->n = 0;
}

static void md5_update(md5_t *m, const uint8_t *p, size_t len) {
    m->bits += (uint64_t) len * 8;
    while (len) {
        uint32_t take = 64 - m->n;
        if (take > len)
            take = (uint32_t) len;
        memcpy(m->buf + m->n, p, take);
        m->n += take;
        p += take;
        len -= take;
        if (m->n == 64) {
            md5_block(m, m->buf);
            m->n = 0;
        }
    }
}

static void md5_hex(md5_t *m, char *out) {
    static const uint8_t pad[64] = {0x80};
    uint64_t bits = m->bits;
    uint8_t tail[8];
    int i;
    for (i = 0; i < 8; i++)
        tail[i] = (uint8_t) (bits >> (8 * i));
    md5_update(m, pad, m->n < 56 ? 56 - m->n : 120 - m->n);
    md5_update(m, tail, 8);
    uint32_t v[4] = {m->a, m->b, m->c, m->d};
    for (i = 0; i < 16; i++)
        sprintf(out + i * 2, "%02x", (uint8_t) (v[i / 4] >> (8 * (i & 3))));
    out[32] = 0;
}

static void md5_buf(const uint8_t *p, size_t len, char *out) {
    md5_t m;
    md5_init(&m);
    md5_update(&m, p, len);
    md5_hex(&m, out);
}

static char rundir[512];
static char verb[16];
static char nonce[64];
static int g_bad;
static int g_torn;
static int g_refused;
static size_t g_at;
static char g_why[160];
static uint8_t g_blk[EB];
static uint8_t g_old[EB];
static uint8_t g_back[EB];
static uint8_t g_fin[EB];
static uint8_t g_send[SENDLEN];

static void status(int outcome, const char *block0, const char *was, const char *image, const char *note) {
    char tmp[600], fin[600];
    const char *name = strcmp(verb, "check") == 0 ? "mtd0w.check" : (g_refused ? "mtd0w.refused" : "mtd0w.status");
    snprintf(tmp, sizeof tmp, "%s/%s.tmp", rundir, name);
    snprintf(fin, sizeof fin, "%s/%s", rundir, name);
    int sfd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, 0600);
    if (sfd < 0)
        return;
    FILE *f = fdopen(sfd, "w");
    if (!f) {
        close(sfd);
        return;
    }
    char bid[64] = "-";
    FILE *b = fopen("/proc/sys/kernel/random/boot_id", "r");
    if (b) {
        if (fgets(bid, sizeof bid, b)) {
            size_t l = strlen(bid);
            if (l && bid[l - 1] == '\n')
                bid[l - 1] = 0;
        }
        fclose(b);
    }
    fprintf(f,
            "status %d\nverb %s\nboot_id %s\nnonce %s\nbadblock %d\nblock0 %s\nwas %s\nimage %s\nmarker %s\nnote %s\n",
            outcome, verb, bid, nonce, g_bad, block0 ? block0 : "-", was ? was : "-", image ? image : "-", MARKER,
            note ? note : "-");
    int ok = fflush(f) == 0 && !ferror(f) && fsync(sfd) == 0;
    if (fclose(f) != 0 || !ok) {
        unlink(tmp);
        return;
    }
    rename(tmp, fin);
    int dfd = open(rundir, O_RDONLY | O_DIRECTORY);
    if (dfd >= 0) {
        fsync(dfd);
        close(dfd);
    }
}

static void done(int outcome, const char *block0, const char *was, const char *image, const char *note) {
    if (outcome == 1 && g_torn) {
        g_refused = 1;
        if (strcmp(verb, "retry") == 0 && strncmp(note, INTACT, sizeof INTACT - 1) != 0)
            outcome = 3;
    }
    status(outcome, block0, was, image, note);
    exit(outcome);
}

static int read_all(int fd, off_t off, uint8_t *buf, size_t len) {
    size_t got = 0;
    while (got < len) {
        ssize_t r = pread(fd, buf + got, len - got, off + (off_t) got);
        if (r < 0) {
            if (errno == EINTR)
                continue;
            g_at = (size_t) off + got;
            return -1;
        }
        if (r == 0) {
            errno = 0;
            g_at = (size_t) off + got;
            return -1;
        }
        got += (size_t) r;
    }
    return 0;
}

static int write_all(int fd, off_t off, const uint8_t *buf, size_t len) {
    size_t put = 0;
    while (put < len) {
        ssize_t w = pwrite(fd, buf + put, len - put, off + (off_t) put);
        if (w < 0) {
            if (errno == EINTR)
                continue;
            g_at = (size_t) off + put;
            return -1;
        }
        if (w == 0) {
            errno = 0;
            g_at = (size_t) off + put;
            return -1;
        }
        put += (size_t) w;
    }
    return 0;
}

static int ecc_read(int fd, uint8_t *buf, size_t len, int *ecc_changed) {
    struct mtd_ecc_stats a, c;
    *ecc_changed = 0;
    if (ioctl(fd, ECCGETSTATS, &a) != 0)
        return -1;
    if (read_all(fd, 0, buf, len) != 0)
        return -1;
    if (ioctl(fd, ECCGETSTATS, &c) != 0)
        return -1;
    if (c.corrected != a.corrected || c.failed != a.failed)
        *ecc_changed = 1;
    return 0;
}

static int attempt(int fd, const uint8_t *send) {
    struct erase_info_user e;
    e.start = 0;
    e.length = EB;
    if (ioctl(fd, MEMERASE, &e) != 0) {
        snprintf(g_why, sizeof g_why, "erase at 0x0 errno %d", errno);
        return -1;
    }
    if (write_all(fd, 0, send, SENDLEN) != 0) {
        snprintf(g_why, sizeof g_why, "write at %#zx errno %d", g_at, errno);
        return -1;
    }
    if (read_all(fd, 0, g_back, EB) != 0) {
        snprintf(g_why, sizeof g_why, "readback at %#zx errno %d", g_at, errno);
        return -1;
    }
    size_t i;
    for (i = 0; i < EB; i++)
        if (g_back[i] != (i < SENDLEN ? send[i] : 0xff)) {
            snprintf(g_why, sizeof g_why, "readback differs at %#zx", i);
            return 1;
        }
    return 0;
}

static int first_line(const char *path, char *out, size_t n) {
    FILE *f = fopen(path, "r");
    if (!f)
        return -1;
    char *r = fgets(out, (int) n, f);
    fclose(f);
    if (!r)
        return -1;
    size_t l = strlen(out);
    while (l && (out[l - 1] == '\n' || out[l - 1] == '\r'))
        out[--l] = 0;
    return 0;
}

static int urec(const char *unit, const char *key, char *out, size_t n) {
    FILE *f = fopen(unit, "r");
    if (!f)
        return -1;
    char lin[512];
    size_t kl = strlen(key);
    int found = -1;
    while (fgets(lin, sizeof lin, f)) {
        size_t l = strlen(lin);
        while (l && (lin[l - 1] == '\n' || lin[l - 1] == '\r'))
            lin[--l] = 0;
        if (strncmp(lin, key, kl) == 0 && lin[kl] == ' ') {
            if (found == 0) {
                found = -1;
                break;
            }
            snprintf(out, n, "%s", lin + kl + 1);
            found = 0;
        }
    }
    fclose(f);
    return found;
}

static int file_has(const char *path, const char *needle) {
    FILE *f = fopen(path, "r");
    if (!f)
        return 0;
    char lin[1024];
    int hit = 0;
    while (fgets(lin, sizeof lin, f))
        if (strstr(lin, needle)) {
            hit = 1;
            break;
        }
    fclose(f);
    return hit;
}

static int dir_locked(const char *path) {
    struct stat st;
    if (lstat(path, &st) != 0)
        return 0;
    return S_ISDIR(st.st_mode) && st.st_uid == 0 && !(st.st_mode & (S_IWGRP | S_IWOTH));
}

static int only_digits(const char *s) {
    if (!*s)
        return 0;
    for (; *s; s++)
        if (*s < '0' || *s > '9')
            return 0;
    return 1;
}

static int nameis(const char *b, size_t bl, const char *t) {
    return bl == strlen(t) && memcmp(b, t, bl) == 0;
}

static int token_in(const char *list, const char *tok) {
    size_t tl = strlen(tok);
    const char *p = list;
    int hit = 0;
    while (*p) {
        while (*p == ' ')
            p++;
        const char *e = p;
        while (*e && *e != ' ')
            e++;
        if (e == p)
            break;
        if (e - p != 32)
            return -1;
        const char *q;
        for (q = p; q < e; q++)
            if (!((*q >= '0' && *q <= '9') || (*q >= 'a' && *q <= 'f')))
                return -1;
        if ((size_t) (e - p) == tl && strncmp(p, tok, tl) == 0)
            hit = 1;
        p = e;
    }
    return hit;
}

static const char *proc_scan(void) {
    DIR *pr = opendir("/proc");
    if (!pr)
        return "cannot open /proc";
    pid_t me = getpid();
    struct dirent *de;
    const char *why = NULL;
    while ((de = readdir(pr))) {
        if (!only_digits(de->d_name) || (pid_t) atoi(de->d_name) == me)
            continue;
        char cl[600];
        snprintf(cl, sizeof cl, "/proc/%s/cmdline", de->d_name);
        FILE *cf = fopen(cl, "r");
        if (cf) {
            char a[1024];
            size_t got = fread(a, 1, sizeof a, cf);
            fclose(cf);
            size_t i = 0;
            while (i < got && !why) {
                char *arg = a + i;
                size_t al = strnlen(arg, got - i);
                if (al == 0)
                    break;
                const char *base = arg;
                size_t q;
                for (q = 0; q < al; q++)
                    if (arg[q] == '/')
                        base = arg + q + 1;
                size_t bl = al - (size_t) (base - arg);
                if (nameis(base, bl, "flash_erase") || nameis(base, bl, "nandwrite") ||
                    nameis(base, bl, "bootmode.sh"))
                    why = "flash_erase, nandwrite or bootmode.sh is running";
                for (q = 0; q + 9 <= al && !why; q++)
                    if (memcmp(arg + q, "/ota_bin/", 9) == 0)
                        why = "the stock updater is running";
                i += al + 1;
            }
        }
        if (why)
            break;
        char cwp[600], cwd[1024];
        snprintf(cwp, sizeof cwp, "/proc/%s/cwd", de->d_name);
        ssize_t cn = readlink(cwp, cwd, sizeof cwd - 1);
        if (cn >= 0) {
            cwd[cn] = 0;
            if (strcmp(cwd, "/etc/ota_bin") == 0 || strncmp(cwd, "/etc/ota_bin/", 13) == 0) {
                why = "the stock updater runs in /etc/ota_bin";
                break;
            }
        }
        char fdd[600];
        snprintf(fdd, sizeof fdd, "/proc/%s/fd", de->d_name);
        DIR *fd = opendir(fdd);
        if (fd) {
            struct dirent *fe;
            while ((fe = readdir(fd))) {
                if (fe->d_name[0] == '.')
                    continue;
                char fp[900], tgt[1024];
                snprintf(fp, sizeof fp, "/proc/%s/fd/%s", de->d_name, fe->d_name);
                ssize_t k = readlink(fp, tgt, sizeof tgt - 1);
                if (k < 0)
                    continue;
                tgt[k] = 0;
                if (strcmp(tgt, DEV) == 0 || strcmp(tgt, "/dev/mtdblock0") == 0) {
                    why = "mtd0 is open by another process";
                    break;
                }
            }
            closedir(fd);
        }
        if (why)
            break;
    }
    closedir(pr);
    return why;
}

static const char *image_table_ok(const char *unit) {
    FILE *f = fopen(unit, "r");
    if (!f)
        return "cannot read unit record for the image table check";
    char lin[512], rn[16][40];
    unsigned ro[16], rs[16];
    int nr = 0;
    while (fgets(lin, sizeof lin, f) && nr < 16) {
        char nm[40];
        unsigned off, sz;
        if (sscanf(lin, "raw %39s %x %x", nm, &off, &sz) == 3) {
            snprintf(rn[nr], sizeof rn[nr], "%s", nm);
            ro[nr] = off;
            rs[nr] = sz;
            nr++;
        }
    }
    fclose(f);
    if (nr < 1)
        return "unit record has no raw table lines";
    if (memcmp(g_send + TBL_OFF, "nand", 4) != 0)
        return "image table head is not nand";
    unsigned count = (unsigned) g_send[TBL_OFF + 4] | ((unsigned) g_send[TBL_OFF + 5] << 8) |
                     ((unsigned) g_send[TBL_OFF + 6] << 16) | ((unsigned) g_send[TBL_OFF + 7] << 24);
    if (count != (unsigned) nr || 8 + count * 48 > IMGLEN - TBL_OFF)
        return "image table count does not equal the unit record raw lines";
    unsigned i;
    for (i = 0; i < count; i++) {
        const uint8_t *rec = g_send + TBL_OFF + 8 + i * 48;
        char nm[33];
        memcpy(nm, rec, 32);
        nm[32] = 0;
        unsigned sz = (unsigned) rec[32] | ((unsigned) rec[33] << 8) | ((unsigned) rec[34] << 16) |
                      ((unsigned) rec[35] << 24);
        unsigned off = (unsigned) rec[36] | ((unsigned) rec[37] << 8) | ((unsigned) rec[38] << 16) |
                       ((unsigned) rec[39] << 24);
        if (strcmp(nm, rn[i]) != 0 || off != ro[i] || sz != rs[i])
            return "image table does not equal the unit record raw table";
    }
    return NULL;
}

static const char *gate(const char *unit, const char *md5) {
    char bootid[80];
    if (first_line("/proc/sys/kernel/random/boot_id", bootid, sizeof bootid) != 0)
        return "boot id unread";

    if (!dir_locked(rundir))
        return "the run dir is not a dir of uid 0 without group or other write";

    if (!file_has("/usr/bin/funeos.sh", "holdreboot"))
        return "the running launcher has no holdreboot hold";

    if (!dir_locked("/data/funeos"))
        return "/data/funeos not a dir of uid 0 without group or other write";
    if (!dir_locked("/data/funeos/dev"))
        return "/data/funeos/dev not a dir of uid 0 without group or other write";

    struct stat hs;
    if (lstat("/data/funeos/dev/holdreboot", &hs) != 0 || !S_ISREG(hs.st_mode) || hs.st_uid != 0)
        return "dev/holdreboot not a regular file owned by uid 0";
    char hid[80];
    if (first_line("/data/funeos/dev/holdreboot", hid, sizeof hid) != 0)
        return "dev/holdreboot unread";
    if (strcmp(hid, bootid) != 0)
        return "dev/holdreboot first line not this boot's id";

    const char *stamps[2] = {"/data/funeos/dreboot", "/data/funeos/taintreboot"};
    int s;
    for (s = 0; s < 2; s++) {
        char lin[256], f1[80], f2[80], f3[80];
        if (first_line(stamps[s], lin, sizeof lin) != 0)
            continue;
        f1[0] = f2[0] = f3[0] = 0;
        sscanf(lin, "%79s %79s %79s", f1, f2, f3);
        if (strcmp(f2, bootid) == 0 && strcmp(f3, "held") != 0)
            return "a reboot stamp names this boot with no held field";
    }

    const char *why = proc_scan();
    if (why)
        return why;

    unsigned char m5[256], exp[256];
    int mf = open("/dev/mtd5", O_RDONLY);
    if (mf < 0)
        return "cannot open mtd5";
    int mr = read_all(mf, 0, m5, sizeof m5);
    close(mf);
    if (mr != 0)
        return "cannot read mtd5";
    memset(exp, ' ', sizeof exp);
    memcpy(exp, "ota:kernel", 10);
    if (memcmp(m5, exp, sizeof m5) != 0)
        return "mtd5 boot select is not ota:kernel to 256 bytes";

    char ub[64], board[64];
    if (urec(unit, "board", ub, sizeof ub) != 0)
        return "unit record has no board";
    if (strcmp(ub, "r1") != 0 && strcmp(ub, "v1") != 0)
        return "unit record board is not r1 or v1";
    if (first_line("/etc/funeos/board", board, sizeof board) != 0 || strcmp(board, ub) != 0)
        return "/etc/funeos/board is not the unit record board";
    if (strcmp(ub, "v1") == 0) {
        char wp[32], wc[64], wcomm[64];
        if (first_line("/tmp/funeos/funeos-wdt.pid", wp, sizeof wp) != 0 || !only_digits(wp))
            return "V1 petter pid file unread";
        snprintf(wc, sizeof wc, "/proc/%s/comm", wp);
        if (first_line(wc, wcomm, sizeof wcomm) != 0 || strcmp(wcomm, "funeos-wdt") != 0)
            return "V1 petter pid is not a live funeos-wdt";
    }

    char user[128], ser[128];
    if (urec(unit, "serial", user, sizeof user) != 0)
        return "unit record has no serial";
    DIR *g = opendir("/sys/kernel/config/usb_gadget");
    if (!g)
        return "cannot open the usb gadget configfs";
    struct dirent *ge;
    int nser = 0;
    ser[0] = 0;
    while ((ge = readdir(g))) {
        if (ge->d_name[0] == '.')
            continue;
        char sp[700], val[128];
        snprintf(sp, sizeof sp, "/sys/kernel/config/usb_gadget/%s/strings/0x409/serialnumber", ge->d_name);
        if (first_line(sp, val, sizeof val) == 0) {
            nser++;
            snprintf(ser, sizeof ser, "%s", val);
        }
    }
    closedir(g);
    if (nser != 1)
        return "not exactly one usb gadget serial";
    if (strcmp(ser, user) != 0)
        return "usb gadget serial is not the unit record serial";

    char usoc[64], unand[64];
    if (urec(unit, "socid", usoc, sizeof usoc) != 0)
        return "unit record has no socid";
    if (urec(unit, "nandid", unand, sizeof unand) != 0)
        return "unit record has no nandid";
    struct stat bs;
    int bold = 0;
    FILE *bf = fopen("/tmp/funeos/funeos-boot", "r");
    if (!bf && errno == ENOENT && lstat("/tmp/funeos-boot", &bs) == 0 && S_ISREG(bs.st_mode) && bs.st_uid == 0) {
        bold = 1;
        bf = fopen("/tmp/funeos-boot", "r");
    }
    if (!bf)
        return bold ? "cannot read /tmp/funeos-boot" : "cannot read /tmp/funeos/funeos-boot";
    char blin[512], lastsoc[64], nandval[64];
    int nnand = 0, mtdbad = 0;
    lastsoc[0] = nandval[0] = 0;
    while (fgets(blin, sizeof blin, bf)) {
        char f1[64], f2[64], f3[64], f4[64];
        f1[0] = f2[0] = f3[0] = f4[0] = 0;
        int nf = sscanf(blin, "%63s %63s %63s %63s", f1, f2, f3, f4);
        if (nf >= 3 && strcmp(f2, "socid") == 0)
            snprintf(lastsoc, sizeof lastsoc, "%s", f3);
        else if (nf >= 4 && strcmp(f2, "nandid") == 0) {
            nnand++;
            snprintf(nandval, sizeof nandval, "%s %s", f3, f4);
        } else if (nf >= 3 && strcmp(f2, "mtdpart") == 0 &&
                   (strcmp(f3, "short") == 0 || strcmp(f3, "unread") == 0))
            mtdbad = 1;
    }
    fclose(bf);
    if (strcmp(lastsoc, usoc) != 0)
        return "boot record socid is not the unit record socid";
    if (nnand != 1 || strcmp(nandval, unand) != 0)
        return "boot record nandid is not the unit record nandid";
    if (mtdbad)
        return "boot record has a mtdpart short or unread row";

    char frozen[1024];
    if (urec(unit, "frozen", frozen, sizeof frozen) != 0 || !frozen[0])
        return "unit record frozen row missing, empty or repeated (frozen none before the freeze)";
    int fz = strcmp(frozen, "none") == 0 ? 1 : token_in(frozen, md5);
    if (fz < 0)
        return "frozen: a token is not 32 lowercase hex";
    if (fz == 0)
        return "frozen: this md5 is not a block 0 the unit ran";

    const char *itw = image_table_ok(unit);
    if (itw)
        return itw;

    size_t k;
    for (k = 0; k + sizeof RMARK - 1 <= IMGLEN; k++)
        if (memcmp(g_send + k, RMARK, sizeof RMARK - 1) == 0)
            return "image carries funeos.spl=repair";

    int rboot = file_has("/proc/cmdline", RMARK);
    char cparts[16];
    int cpok = first_line("/sys/module/ingenic_sfc_nand/parameters/cmdline_parts", cparts, sizeof cparts) == 0;
    if (strcmp(verb, "write") == 0) {
        if (!cpok)
            return "no cmdline_parts (kernel without the patch)";
        if (rboot)
            return "funeos.spl=repair in /proc/cmdline";
    } else if (strcmp(verb, "repair") == 0) {
        if (!cpok || strcmp(cparts, "1") != 0)
            return "cmdline_parts is not 1";
        if (!rboot)
            return "no funeos.spl=repair in /proc/cmdline";
    }

    char sp[600], st[16], sb[80], si[40];
    snprintf(sp, sizeof sp, "%s/mtd0w.status", rundir);
    g_torn = urec(sp, "status", st, sizeof st) == 0 && strcmp(st, "3") == 0 &&
             urec(sp, "boot_id", sb, sizeof sb) == 0 && strcmp(sb, bootid) == 0;
    int retry = strcmp(verb, "retry") == 0;
    if (retry) {
        if (!g_torn)
            return "retry needs a status 3 from this boot_id";
        if (urec(sp, "image", si, sizeof si) != 0 || strcmp(si, md5) != 0)
            return "retry image is not the failed status image";
    } else if (g_torn && strcmp(verb, "write") == 0)
        return "a status 3 of this boot_id: only retry may follow it";

    int of = open("/proc/self/oom_score_adj", O_WRONLY);
    if (of < 0)
        return "cannot open oom_score_adj";
    int ow = write(of, "-1000", 5) == 5;
    close(of);
    if (!ow)
        return "cannot set oom_score_adj -1000";

    if (retry) {
        char mk[700];
        snprintf(mk, sizeof mk, "%s/mtd0w.retried.%s", rundir, bootid);
        int mkf = open(mk, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
        if (mkf < 0)
            return "retry already done this boot";
        close(mkf);
    }

    return NULL;
}

static int do_table(const char *path) {
    if (!path) {
        fprintf(stderr, "%s: table needs a path\n", MARKER);
        return 1;
    }
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        fprintf(stderr, "%s: cannot open %s\n", MARKER, path);
        return 1;
    }
    uint8_t t[IMGLEN - TBL_OFF];
    int r = read_all(fd, TBL_OFF, t, sizeof t);
    close(fd);
    if (r != 0) {
        fprintf(stderr, "%s: cannot read the table at %#x of %s\n", MARKER, TBL_OFF, path);
        return 1;
    }
    if (memcmp(t, "nand", 4) != 0) {
        fprintf(stderr, "%s: no nand table magic at %#x\n", MARKER, TBL_OFF);
        return 1;
    }
    unsigned int count = (unsigned int) t[4] | ((unsigned int) t[5] << 8) | ((unsigned int) t[6] << 16) |
                         ((unsigned int) t[7] << 24);
    unsigned int maxrec = (unsigned int) ((sizeof t - 8) / 48);
    if (count < 1 || count > maxrec) {
        fprintf(stderr, "%s: table count %u outside 1 to %u\n", MARKER, count, maxrec);
        return 1;
    }
    unsigned int i;
    for (i = 0; i < count; i++) {
        const uint8_t *rec = t + 8 + i * 48;
        char name[33];
        memcpy(name, rec, 32);
        name[32] = 0;
        unsigned int size = (unsigned int) rec[32] | ((unsigned int) rec[33] << 8) |
                            ((unsigned int) rec[34] << 16) | ((unsigned int) rec[35] << 24);
        unsigned int off = (unsigned int) rec[36] | ((unsigned int) rec[37] << 8) |
                           ((unsigned int) rec[38] << 16) | ((unsigned int) rec[39] << 24);
        printf("part %s 0x%x 0x%x\n", name, off, size);
    }
    return 0;
}

int main(int argc, char **argv) {
    if (argc < 3) {
        fprintf(stderr, "%s: usage: mtd0w <rundir> check|write|repair|retry <image> <md5> <was> <unit> <nonce>\n",
                MARKER);
        return 1;
    }
    snprintf(rundir, sizeof rundir, "%s", argv[1]);
    snprintf(verb, sizeof verb, "%s", argv[2]);
    snprintf(nonce, sizeof nonce, "%s", argc > 7 ? argv[7] : "-");

    if (strcmp(verb, "table") == 0)
        return do_table(argc > 3 ? argv[3] : NULL);

    char sp[600], st[16], sb[80], bid[80];
    snprintf(sp, sizeof sp, "%s/mtd0w.status", rundir);
    g_torn = first_line("/proc/sys/kernel/random/boot_id", bid, sizeof bid) == 0 &&
             urec(sp, "status", st, sizeof st) == 0 && strcmp(st, "3") == 0 &&
             urec(sp, "boot_id", sb, sizeof sb) == 0 && strcmp(sb, bid) == 0;

    const char *image = argc > 3 ? argv[3] : NULL;
    const char *md5 = argc > 4 ? argv[4] : NULL;
    const char *was = argc > 5 ? argv[5] : NULL;
    const char *unit = argc > 6 ? argv[6] : NULL;

    int fd = open(DEV, strcmp(verb, "check") == 0 ? O_RDONLY : O_RDWR);
    if (fd < 0)
        done(1, NULL, was, md5, "cannot open " DEV);

    mtd_info_t mi;
    if (ioctl(fd, MEMGETINFO, &mi) != 0)
        done(1, NULL, was, md5, "MEMGETINFO failed");
    if (mi.type != MTD_NANDFLASH || mi.erasesize != EB || mi.writesize != WR || mi.size != MTDSZ)
        done(1, NULL, was, md5, "mtd0 geometry is not nand 0x80000 eb 0x20000 wr 2048");

    long long z = 0;
    if (ioctl(fd, MEMGETBADBLOCK, &z) != 0)
        g_bad = 1;

    if (strcmp(verb, "check") == 0) {
        int ecc;
        if (ecc_read(fd, g_blk, EB, &ecc) != 0)
            done(1, NULL, was, md5, "read failed");
        char cur[33];
        md5_buf(g_blk, IMGLEN, cur);
        if (g_bad)
            done(1, cur, was, md5, "block0 bad block marker set");
        if (ecc)
            done(1, cur, was, md5, "ecc event during read");
        if (!was || strcmp(cur, was) != 0)
            done(1, cur, was, md5, "block0 is not <was>");
        done(0, cur, was, md5, "read ok");
    }

    int writing = strcmp(verb, "write") == 0;
    int repair = strcmp(verb, "repair") == 0;
    int retry = strcmp(verb, "retry") == 0;
    if (!writing && !repair && !retry)
        done(1, NULL, was, md5, "unknown verb");
    if (!image || !md5)
        done(1, NULL, was, md5, "missing image or md5");
    if (!unit)
        done(1, NULL, was, md5, "missing unit record path");

    if (setsid() < 0)
        done(1, NULL, was, md5, "setsid failed");
    int nul = open("/dev/null", O_RDONLY);
    if (nul >= 0) {
        dup2(nul, 0);
        if (nul > 2)
            close(nul);
    }
    char logp[600];
    snprintf(logp, sizeof logp, "%s/mtd0w.log", rundir);
    int lf = open(logp, O_WRONLY | O_CREAT | O_APPEND | O_NOFOLLOW, 0600);
    if (lf >= 0) {
        dup2(lf, 1);
        dup2(lf, 2);
        if (lf > 2)
            close(lf);
    }

    memset(g_send, 0xff, SENDLEN);
    int imf = open(image, O_RDONLY);
    if (imf < 0)
        done(1, NULL, was, md5, "cannot open image");
    off_t isz = lseek(imf, 0, SEEK_END);
    lseek(imf, 0, SEEK_SET);
    if (isz != (off_t) IMGLEN) {
        close(imf);
        done(1, NULL, was, md5, "image is not 0x5958 bytes");
    }
    if (read_all(imf, 0, g_send, IMGLEN) != 0) {
        close(imf);
        done(1, NULL, was, md5, "cannot read image");
    }
    close(imf);
    char icur[33];
    md5_buf(g_send, IMGLEN, icur);
    if (strcmp(icur, md5) != 0)
        done(1, NULL, was, md5, "image md5 does not match");

    int have_old = 0;
    if (writing) {
        if (g_bad)
            done(1, NULL, was, md5, "block0 bad block marker set");
        int ecc;
        if (ecc_read(fd, g_old, EB, &ecc) != 0)
            done(1, NULL, was, md5, "read failed");
        if (ecc)
            done(1, NULL, was, md5, "ecc event during the block0 read");
        char cur[33];
        md5_buf(g_old, IMGLEN, cur);
        if (!was || strcmp(cur, was) != 0)
            done(1, cur, was, md5, "block0 is not <was>");
        size_t i;
        for (i = IMGLEN; i < EB; i++)
            if (g_old[i] != 0xff)
                done(1, cur, was, md5, "block0 tail after 0x5958 is not 0xff");
        if (memcmp(g_send + TBL_OFF, g_old + TBL_OFF, IMGLEN - TBL_OFF) != 0)
            done(1, cur, was, md5, "image table does not equal the flash table");
        have_old = 1;
    } else {
        int ecc;
        char frozen[1024], cur[33];
        if (ecc_read(fd, g_blk, EB, &ecc) == 0 && !ecc && urec(unit, "frozen", frozen, sizeof frozen) == 0) {
            size_t i = IMGLEN;
            while (i < EB && g_blk[i] == 0xff)
                i++;
            md5_buf(g_blk, IMGLEN, cur);
            if (i == EB && token_in(frozen, cur) == 1) {
                char in[96];
                snprintf(in, sizeof in, "%s%s", INTACT, g_bad ? ", bad block marker set" : "");
                done(1, cur, was, md5, in);
            }
        }
    }

    sigset_t full;
    sigfillset(&full);
    sigprocmask(SIG_BLOCK, &full, NULL);

    const char *why = gate(unit, md5);
    if (why)
        done(1, NULL, was, md5, why);

    char back_md5[33] = "-", first[sizeof g_why], note[400];
    int ok = attempt(fd, g_send);
    if (ok == 0) {
        char after[33] = "-";
        if (read_all(fd, 0, g_fin, EB) == 0)
            md5_buf(g_fin, IMGLEN, after);
        done(0, after, was, md5, "written and equal");
    }
    snprintf(first, sizeof first, "%s", g_why);

    if (writing && have_old) {
        int back = attempt(fd, g_old);
        if (back == 0) {
            snprintf(note, sizeof note, "write failed (%s), old block back and equal", first);
            done(2, was, was, md5, note);
        }
        if (back > 0)
            md5_buf(g_back, IMGLEN, back_md5);
        snprintf(note, sizeof note, "write failed (%s) and the old block did not read back (%s)", first, g_why);
        done(3, back_md5, was, md5, note);
    }

    int again = attempt(fd, g_send);
    if (again == 0) {
        char after[33] = "-";
        if (read_all(fd, 0, g_fin, EB) == 0)
            md5_buf(g_fin, IMGLEN, after);
        snprintf(note, sizeof note, "written and equal on the second write, the first failed (%s)", first);
        done(0, after, was, md5, note);
    }
    if (again > 0)
        md5_buf(g_back, IMGLEN, back_md5);
    snprintf(note, sizeof note, "failed (%s) and the last write did not read back (%s)", first, g_why);
    done(3, back_md5, was, md5, note);
    return 3;
}
