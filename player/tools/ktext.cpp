#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <sched.h>
#include <sys/file.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

namespace {

constexpr uint32_t kPage = 4096;
constexpr uint32_t kMaxPages = 4096;
constexpr uint32_t kMaxHoles = 16;
constexpr uint32_t kSave = 4;
constexpr uint32_t kListed = 32;
constexpr uint32_t kRow = 32;
constexpr uint32_t kNamed = 8;
constexpr char kMagic[8] = {'K', 'T', 'E', 'X', 'T', '1', '\n', 0};
constexpr size_t kNoteId = 16;
constexpr int kLockTries = 40;
constexpr long kLockWaitNs = 50000000;

struct Hole {
    uint32_t at, len;
};

struct Head {
    char magic[8];
    uint8_t id[20];
    uint32_t text, text_len, rodata, rodata_len, holes;
};

struct Bad {
    uint32_t at, want, got;
};

struct Line {
    char s[2048];
    size_t n = 0;

    Line& str(const char* p)
    {
        while (*p && n < sizeof s)
            s[n++] = *p++;
        return *this;
    }
    Line& add(const Line& o)
    {
        size_t c = o.n < sizeof s - n ? o.n : sizeof s - n;
        memcpy(s + n, o.s, c);
        n += c;
        return *this;
    }
    Line& num(uint32_t v)
    {
        char b[11];
        char* p = b + sizeof b;
        *--p = 0;
        do
            *--p = char('0' + v % 10);
        while (v /= 10);
        return str(p);
    }
    Line& hex(uint32_t v, int digits = 8)
    {
        for (int i = digits - 1; i >= 0 && n < sizeof s; i--)
            s[n++] = "0123456789abcdef"[(v >> (4 * i)) & 15];
        return *this;
    }
};

uint32_t g_crc[256];
uint32_t g_want[kMaxPages];
Hole g_holes[kMaxHoles];
Bad g_bad[kListed];
uint8_t g_page[kPage], g_masked[kPage], g_save[kSave][kPage];

uint32_t crc(const uint8_t* p, size_t n)
{
    uint32_t c = ~0u;
    while (n--)
        c = g_crc[(c ^ *p++) & 255] ^ (c >> 8);
    return ~c;
}

bool take(int fd, void* to, size_t n, off_t at)
{
    uint8_t* p = (uint8_t*)to;
    while (n) {
        ssize_t r = pread(fd, p, n, at);
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0) {
            if (r == 0)
                errno = EIO;
            return false;
        }
        p += r;
        n -= (size_t)r;
        at += r;
    }
    return true;
}

bool give(int fd, const void* from, size_t n)
{
    const uint8_t* p = (const uint8_t*)from;
    while (n) {
        ssize_t r = write(fd, p, n);
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0)
            return false;
        p += r;
        n -= (size_t)r;
    }
    return true;
}

size_t slurp(const char* path, char* to, size_t cap)
{
    to[0] = 0;
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0)
        return 0;
    ssize_t r = read(fd, to, cap - 1);
    close(fd);
    if (r < 0)
        r = 0;
    to[r] = 0;
    return (size_t)r;
}

void cut(char* s, const char* at)
{
    s[strcspn(s, at)] = 0;
}

void stamp(char* s, size_t n)
{
    slurp("/proc/uptime", s, n);
    cut(s, " \n");
}

void idle(bool on)
{
    sched_param sp = {};
    syscall(SYS_sched_setscheduler, 0, on ? SCHED_IDLE : SCHED_OTHER, &sp);
}

bool locked(int fd, bool wait)
{
    for (int i = 0; flock(fd, LOCK_EX | LOCK_NB) != 0; i++) {
        if (!wait || i == kLockTries)
            return false;
        timespec t = {0, kLockWaitNs};
        nanosleep(&t, nullptr);
    }
    return true;
}

void tell(const char* event, const Line& what, const char* up, bool log)
{
    Line k;
    k.str("funeos-ktext: ").str(event).str(" ");
    k.add(what).str("\n");
    int fd = open("/dev/kmsg", O_WRONLY | O_CLOEXEC);
    if (fd >= 0) {
        give(fd, k.s, k.n);
        close(fd);
    }
    if (log) {
        Line o;
        o.str(up).str(" ").add(k);
        give(1, o.s, o.n);
    }
}

bool dump(int fd, uint32_t at, const uint8_t* p)
{
    for (uint32_t o = 0; o < kPage; o += kRow) {
        Line l;
        l.hex(at + o).str(" ");
        for (uint32_t i = 0; i < kRow; i++)
            l.hex(p[o + i], 2);
        l.str("\n");
        if (!give(fd, l.s, l.n))
            return false;
    }
    return true;
}

bool ours(const char* rec, const Line& id)
{
    char was[64];
    return slurp(rec, was, sizeof was) >= id.n && !memcmp(was, id.s, id.n);
}

const char* keep(const char* rec, const char* ext, const char* event, const char* up, const char* seen, const char* last,
                 const Head& h, uint32_t bad, uint32_t pages, uint32_t saved)
{
    char boot[40], path[256], old[256], dir[256];
    size_t n = strlen(rec);
    if (n + 5 > sizeof path || rec[0] != '/')
        return "record path refused";
    slurp("/proc/sys/kernel/random/boot_id", boot, sizeof boot);
    cut(boot, "\n");
    Line id;
    id.str("ktext 1\nboot ").str(boot).str("\n");
    if (ours(rec, id))
        return "this boot's record kept";
    Line b = id;
    b.str("event ").str(event).str("\nuptime ").str(up).str("\nseen ").str(seen);
    b.str("\nlast equal ").str(*last ? last : "none").str("\nbuild ");
    for (uint8_t x : h.id)
        b.hex(x, 2);
    b.str("\nbad ").num(bad).str(" of ").num(pages).str("\n");
    for (uint32_t i = 0; i < bad && i < kListed; i++)
        b.str("page ").hex(g_bad[i].at).str(" ").hex(g_bad[i].want).str(" ").hex(g_bad[i].got).str("\n");
    b.str("data ").num(saved).str("\n");
    memcpy(path, rec, n);
    memcpy(path + n, ext, 5);
    memcpy(old, rec, n);
    memcpy(old + n, ".1", 3);
    memcpy(dir, rec, n + 1);
    *strrchr(dir, '/') = 0;
    unlink(path);
    int fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0)
        return "record not made";
    bool ok = give(fd, b.s, b.n);
    for (uint32_t i = 0; ok && i < saved; i++)
        ok = dump(fd, g_bad[i].at, g_save[i]);
    ok = ok && fsync(fd) == 0;
    close(fd);
    if (ok) {
        if (ours(rec, id)) {
            unlink(path);
            return "this boot's record kept";
        }
        bool moved = rename(rec, old) == 0;
        if (rename(path, rec) != 0) {
            if (moved)
                rename(old, rec);
            return "record kept beside the old one";
        }
    }
    if (!ok) {
        unlink(path);
        return "record not written";
    }
    fd = open(dir[0] ? dir : "/", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    ok = fd >= 0 && fsync(fd) == 0;
    if (fd >= 0)
        close(fd);
    return ok ? "record written" : "record written, dir not synced";
}

}

int main(int argc, char** argv)
{
    if (argc != 5 && argc != 7) {
        const char u[] = "usage: funeos-ktext SUMS RECORD STATE EVENT [MEM NOTES]\n";
        give(2, u, sizeof u - 1);
        return 2;
    }
    const char* event = argv[4];
    char up[32], seen[32], last[128], notes[64];
    stamp(up, sizeof up);
    bool fault = !strcmp(event, "fault");
    if (!fault)
        idle(true);
    int st = open(argv[3], O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (st < 0) {
        Line b;
        b.str("not read, no state file, errno ").num((uint32_t)errno);
        tell(event, b, up, false);
        return 2;
    }
    bool sole = locked(st, fault);
    if (!sole && !fault) {
        Line b;
        b.str("not read, a check still runs");
        tell(event, b, up, false);
        return 0;
    }
    ssize_t r = read(st, last, sizeof last - 1);
    last[r > 0 ? r : 0] = 0;
    cut(last, "\n");
    bool first = !*last;
    Line w;
    auto fail = [&](const char* what) {
        w.str(what).str(" errno ").num((uint32_t)errno);
        tell(event, w, up, first);
        if (first)
            give(st, "none\n", 5);
        return 2;
    };

    for (uint32_t i = 0; i < 256; i++) {
        uint32_t c = i;
        for (int k = 0; k < 8; k++)
            c = (c & 1) ? 0xedb88320u ^ (c >> 1) : c >> 1;
        g_crc[i] = c;
    }
    int fd = open(argv[1], O_RDONLY | O_CLOEXEC);
    Head h;
    if (fd < 0 || !take(fd, &h, sizeof h, 0))
        return fail("sums not read,");
    uint32_t pages = h.text_len / kPage + (h.text_len % kPage != 0);
    errno = EINVAL;
    if (memcmp(h.magic, kMagic, sizeof kMagic) || h.text % kPage || h.rodata % kPage || !pages || pages > kMaxPages ||
        h.holes > kMaxHoles)
        return fail("sums refused,");
    off_t at = sizeof h;
    if (!take(fd, g_holes, h.holes * sizeof(Hole), at) ||
        !take(fd, g_want, pages * sizeof(uint32_t), at + (off_t)(h.holes * sizeof(Hole))))
        return fail("sums not read,");
    close(fd);

    size_t nn = slurp(argc == 7 ? argv[6] : "/sys/kernel/notes", notes, sizeof notes);
    if (nn < kNoteId + sizeof h.id || memcmp(notes + kNoteId, h.id, sizeof h.id)) {
        w.str("no sums for this kernel");
        tell(event, w, up, first);
        if (first)
            give(st, "none\n", 5);
        return 2;
    }

    int mem = open(argc == 7 ? argv[5] : "/dev/mem", O_RDONLY | O_CLOEXEC);
    if (mem < 0)
        return fail("memory not opened,");
    for (uint32_t o = 0; o < h.rodata_len; o += kPage)
        if (!take(mem, g_page, h.rodata_len - o < kPage ? h.rodata_len - o : kPage, (off_t)h.rodata + o))
            return fail("rodata not read,");
    uint32_t bad = 0, saved = 0;
    for (uint32_t i = 0; i < pages; i++) {
        uint32_t o = i * kPage, n = h.text_len - o < kPage ? h.text_len - o : kPage;
        if (!take(mem, g_page, n, (off_t)h.text + o))
            return fail("code not read,");
        memset(g_page + n, 0, kPage - n);
        const uint8_t* p = g_page;
        for (uint32_t k = 0; k < h.holes; k++) {
            uint32_t a = g_holes[k].at > o ? g_holes[k].at : o;
            uint32_t z = g_holes[k].at + g_holes[k].len < o + n ? g_holes[k].at + g_holes[k].len : o + n;
            if (a >= z)
                continue;
            if (p == g_page) {
                memcpy(g_masked, g_page, n);
                p = g_masked;
            }
            memset(g_masked + (a - o), 0, z - a);
        }
        uint32_t c = crc(p, n);
        if (c == g_want[i])
            continue;
        if (!bad) {
            idle(false);
            stamp(seen, sizeof seen);
        }
        if (bad < kListed)
            g_bad[bad] = {h.text + o, g_want[i], c};
        if (saved < kSave)
            memcpy(g_save[saved++], g_page, kPage);
        bad++;
    }
    close(mem);
    if (!bad) {
        stamp(seen, sizeof seen);
        w.str("equal, ").num(pages).str(" pages, done ").str(seen);
        tell(event, w, up, first);
        Line s;
        s.str(up).str(" ").str(event).str("\n");
        if (ftruncate(st, 0) != 0 || lseek(st, 0, SEEK_SET) != 0 || !give(st, s.s, s.n))
            return 2;
        return 0;
    }
    const char* k = keep(argv[2], sole ? ".tmp" : ".tm2", event, up, seen, last, h, bad, pages, saved);
    w.str("CHANGED, ").num(bad).str(" of ").num(pages).str(" pages:");
    for (uint32_t i = 0; i < bad && i < kNamed; i++)
        w.str(" ").hex(g_bad[i].at);
    w.str(", seen ").str(seen).str(", last equal ").str(*last ? last : "none").str(", ").str(k);
    tell(event, w, up, true);
    return 1;
}
