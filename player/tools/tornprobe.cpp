#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <linux/fb.h>
#include <sched.h>
#include <signal.h>
#include <string>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include <vector>

#include "../gfx/canvas.h"

namespace {

constexpr int64_t kSampleUs = 20;
constexpr int64_t kSeedTUs = 16580;
constexpr int64_t kSeedDUs = 8450;
constexpr int kRows = fd::board::kScreenW;
constexpr int kCols = fd::board::kScreenH;
constexpr int kDash = 4;
constexpr int kDirtyX = 100;
constexpr int kDirtyW = 185;
constexpr int kEnvelope = 32;
constexpr int kBand = 16;
constexpr int64_t kGapUs = 500;
constexpr uint32_t kWhite = 0xFFFFFF;
constexpr uint32_t kCpmPhys = 0x10000000;
constexpr uint32_t kClkgr = 0x20;
constexpr uint32_t kGateLcd = 1u << 23;
constexpr uint32_t kLcdcPhys = 0x13050000;
constexpr size_t kPage = 0x1000;
constexpr int kSamples = 400;
constexpr int kSampleStepUs = 100;
constexpr int kCopyFrames = 50;
constexpr int kStrip = 8;
constexpr int kTurnBand = 8;

using RotS = fd::SurfaceT<fd::X888, fd::Rot>;
using RowsS = fd::SurfaceT<fd::X888, fd::Rows>;
using Wide = double __attribute__((may_alias));

struct Reg {
    const char* name;
    uint32_t off;
};

constexpr Reg kRegs[] = {{"DA0", 0x40},  {"SA0", 0x44},     {"FID0", 0x48},     {"CMD0", 0x4c},
                         {"OFFS0", 0x60}, {"PW0", 0x64},     {"CPOS0", 0x68},    {"DESSIZE0", 0x6c},
                         {"CFG", 0x00},  {"CTRL", 0x30},    {"SLCDC_CFG", 0xa0}, {"SLCDC_CTRL", 0xa4},
                         {"SLCDC_STATE", 0xa8}};
constexpr int kNumRegs = sizeof kRegs / sizeof kRegs[0];

int fb = -1;
int irqfd = -1;
fb_var_screeninfo var;
fb_fix_screeninfo fix;
uint32_t* map = nullptr;
std::vector<uint32_t> saved;
FILE* raw = nullptr;
std::vector<int64_t> bands;
volatile sig_atomic_t stop_sig = 0;

int64_t now_us()
{
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000;
}

void sleep_until(int64_t us)
{
    timespec t{(time_t)(us / 1000000), (long)(us % 1000000) * 1000};
    while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &t, nullptr) == EINTR) {
    }
}

void spin_until(int64_t us)
{
    while (now_us() < us) {
    }
}

int64_t wait_done()
{
    int v = 0;
    int64_t a = now_us();
    ioctl(fb, fd::board::kernel().fb_wait, &v);
    return now_us() - a;
}

int pan() { return ioctl(fb, FBIOPAN_DISPLAY, &var); }

uint32_t* row(int r) { return map + (size_t)r * kCols; }

long irq_field(const char* buf, const char* name)
{
    const char* p = strstr(buf, name);
    if (!p)
        return -1;
    while (p > buf && p[-1] != '\n')
        p--;
    p = strchr(p, ':');
    return p ? strtol(p + 1, nullptr, 10) : -1;
}

bool irqs(long& lcdc, long& te)
{
    char buf[4096];
    ssize_t n = pread(irqfd, buf, sizeof buf - 1, 0);
    if (n <= 0)
        return false;
    buf[n] = 0;
    lcdc = irq_field(buf, "lcdc-1");
    te = irq_field(buf, "slcd_vsync");
    return lcdc >= 0 && te >= 0;
}

int64_t pct(std::vector<int64_t> v, int p)
{
    if (v.empty())
        return -1;
    std::sort(v.begin(), v.end());
    return v[std::min(v.size() - 1, v.size() * (size_t)p / 100)];
}

double mean(const std::vector<int64_t>& v)
{
    double s = 0;
    for (int64_t x : v)
        s += (double)x;
    return v.empty() ? 0 : s / (double)v.size();
}

void dist(const char* what, const std::vector<int64_t>& v)
{
    printf("  %-14s n %zu min %lld p5 %lld p50 %lld p95 %lld max %lld mean %.1f us\n", what, v.size(),
           (long long)pct(v, 0), (long long)pct(v, 5), (long long)pct(v, 50), (long long)pct(v, 95),
           (long long)pct(v, 100), mean(v));
}

void write_rows(int x, int w)
{
    int64_t a = now_us();
    for (int r0 = 0; r0 < kRows; r0 += kBand) {
        for (int r = r0; r < std::min(kRows, r0 + kBand); r++)
            fd::copy_px(row(r) + x, saved.data() + (size_t)r * kCols + x, w);
        int64_t b = now_us();
        bands.push_back(b - a);
        a = b;
    }
}

void write_full() { write_rows(0, kCols); }

void write_dirty() { write_rows(kDirtyX, kDirtyW); }

void band_gaps(const char* what)
{
    int64_t p50 = pct(bands, 50);
    long over = std::count_if(bands.begin(), bands.end(), [&](int64_t b) { return b > p50 + kGapUs; });
    printf("  %-14s bands %zu p50 %lld max %lld us, over p50 + %lld us: %ld\n", what, bands.size(), (long long)p50,
           (long long)pct(bands, 100), (long long)kGapUs, over);
    bands.clear();
}

int64_t settle()
{
    int64_t s = wait_done();
    int64_t l = now_us();
    for (int i = 0; i < 50 && s < kSampleUs; i++) {
        usleep(1000);
        s = wait_done();
        l = now_us();
    }
    return l;
}

int64_t acquire()
{
    pan();
    return settle();
}

int64_t measure_t()
{
    std::vector<int64_t> dl;
    int64_t l = acquire();
    for (int i = 0; i < 40; i++) {
        int64_t n = acquire();
        dl.push_back(n - l);
        l = n;
    }
    std::vector<int64_t> one;
    for (int64_t x : dl)
        if (std::llabs(x - kSeedTUs) < 1000)
            one.push_back(x);
    return one.size() > 10 ? pct(one, 50) : kSeedTUs;
}

int64_t poll_te(long te0, std::vector<int64_t>& gaps)
{
    long l, te;
    int64_t start = now_us(), prev = start;
    for (;;) {
        bool ok = irqs(l, te);
        int64_t t = now_us();
        gaps.push_back(t - prev);
        prev = t;
        if (ok && te != te0)
            return t;
        if (t - start > 40000)
            return -1;
    }
}

long te_now()
{
    long l = -1, te = -1;
    irqs(l, te);
    return te;
}

void phase_poll(int n, std::vector<int64_t>& d_unc, std::vector<int64_t>& gaps)
{
    acquire();
    for (int i = 0; i < n; i++) {
        long te0 = te_now();
        pan();
        int64_t te = poll_te(te0, gaps);
        if (te < 0)
            continue;
        int64_t s = wait_done();
        int64_t l = now_us();
        if (s < kSampleUs)
            continue;
        d_unc.push_back(l - te);
        if (raw)
            fprintf(raw, "poll %d %lld %lld %lld\n", i, (long long)te, (long long)l, (long long)s);
    }
}

void phase_dw(int n, int64_t t_us, int64_t d_us)
{
    const int64_t offs[] = {300, 1000};
    const int rows[] = {180, 300};
    printf("RESULT tornprobe dw: L shift = (L - L_prev) - T, writer rows from te_grid + off, T %lld, d %lld us\n",
           (long long)t_us, (long long)d_us);
    std::vector<int64_t> clean;
    for (int64_t off : offs)
        for (int k : rows) {
            std::vector<int64_t> shift, w;
            int over = 0;
            int64_t l = acquire();
            for (int i = 0; i < n; i++) {
                pan();
                bool writer = i & 1;
                int64_t a = 0, b = 0;
                spin_until(l - d_us + t_us + off);
                if (writer) {
                    a = now_us();
                    for (int r0 = 0; r0 < k; r0 += kBand)
                        for (int r = r0; r < std::min(k, r0 + kBand); r++)
                            fd::copy_px(row(r), saved.data() + (size_t)r * kCols, kCols);
                    b = now_us();
                }
                int64_t s = wait_done();
                int64_t nl = now_us();
                if (s < kSampleUs) {
                    over++;
                    l = acquire();
                    continue;
                }
                (writer ? shift : clean).push_back(nl - l - t_us);
                if (writer)
                    w.push_back(b - a);
                if (raw)
                    fprintf(raw, "dw %lld %d %d %lld %lld %lld\n", (long long)off, k, i, (long long)(nl - l),
                            (long long)(b - a), (long long)s);
                l = nl;
            }
            printf("  off %lld rows %d: no L sample %d of %d\n", (long long)off, k, over, n / 2);
            dist("L shift", shift);
            dist("W rows", w);
        }
    dist("L shift clean", clean);
}

void phase_w(int n, bool full, int64_t t_us, int64_t d_us)
{
    const char* kind = full ? "full" : "dirty";
    std::vector<int64_t> gap, across, inside, none;
    auto put = [&]() {
        int64_t a = now_us();
        if (full)
            write_full();
        else
            write_dirty();
        return now_us() - a;
    };
    for (int i = 0; i < n; i++) {
        usleep(30000);
        none.push_back(put());
    }
    int64_t l = acquire();
    for (int i = 0; i < n; i++) {
        gap.push_back(put());
        l = acquire();
    }
    int64_t w50 = pct(gap, 50);
    for (int i = 0; i < n; i++) {
        pan();
        spin_until(l - d_us + t_us - w50 / 2);
        across.push_back(put());
        l = acquire();
    }
    for (int i = 0; i < n; i++) {
        pan();
        spin_until(l - d_us + t_us + 300);
        inside.push_back(put());
        l = acquire();
    }
    printf("RESULT tornprobe w %s (rows %d, %d px each)\n", kind, kRows, full ? kCols : kDirtyW);
    band_gaps("all phases");
    dist("none", none);
    dist("gap", gap);
    dist("across te", across);
    dist("inside", inside);
}

void phase_a(int n)
{
    std::vector<int64_t> spin;
    long l0, te0, l1, te1;
    irqs(l0, te0);
    int64_t next = now_us();
    for (int i = 0; i < n; i++) {
        next += 16667;
        sleep_until(next);
        spin.push_back(wait_done());
        pan();
    }
    usleep(40000);
    irqs(l1, te1);
    printf("RESULT tornprobe a: 60.000 Hz timer, spin then pan, %d pans, lcdc %ld, te %ld\n", n, l1 - l0, te1 - te0);
    dist("spin", spin);
}

struct Fit {
    double a = 0, b = 0;
};

Fit fit(const std::vector<int64_t>& n, const std::vector<int64_t>& l)
{
    double sn = 0, sl = 0, snn = 0, snl = 0, m = (double)n.size();
    for (size_t i = 0; i < n.size(); i++) {
        double x = (double)(n[i] - n[0]), y = (double)(l[i] - l[0]);
        sn += x;
        sl += y;
        snn += x * x;
        snl += x * y;
    }
    Fit f;
    f.b = (m * snl - sn * sl) / (m * snn - sn * sn);
    f.a = (sl - f.b * sn) / m + (double)l[0];
    return f;
}

void phase_b(int n, int64_t t_us, int64_t lead_us)
{
    std::vector<int64_t> spin, wake, ls, ns;
    long l0, te0, l1, te1;
    irqs(l0, te0);
    int64_t l = acquire();
    int64_t base = l;
    double t = (double)t_us;
    std::vector<int64_t> ivals;
    int misses = 0, late = 0;
    int64_t pn = 0;
    pan();
    for (int i = 0; i < n; i++) {
        int64_t n_next = pn + 1;
        int64_t pred;
        if ((int)ls.size() >= kEnvelope) {
            double env = 1e18;
            for (size_t k = ls.size() - kEnvelope; k < ls.size(); k++)
                env = std::min(env, (double)ls[k] - (double)ns[k] * t);
            pred = base + (int64_t)(env + (double)n_next * t);
        } else {
            pred = l + t_us - 1600;
        }
        int64_t target = pred - lead_us;
        if (target <= now_us()) {
            late++;
            target = now_us();
        }
        sleep_until(target);
        int64_t w = now_us();
        wake.push_back(w - target);
        int64_t s = wait_done();
        int64_t nl = now_us();
        if (s < kSampleUs) {
            misses++;
            nl = acquire();
            pn += (int64_t)std::llround((double)(nl - l) / t);
            l = nl;
            pan();
            continue;
        }
        spin.push_back(s);
        int64_t k = std::llround((double)(nl - l) / t);
        if (k >= 1) {
            ivals.push_back((nl - l) / k);
            pn += k;
        }
        l = nl;
        ls.push_back(l - base);
        ns.push_back(pn);
        if (ivals.size() >= 16) {
            std::vector<int64_t> last(ivals.end() - 16, ivals.end());
            t = (double)pct(last, 50);
        }
        if (raw)
            fprintf(raw, "b %d %lld %lld %lld %lld\n", i, (long long)pn, (long long)(l - base), (long long)s,
                    (long long)(w - target));
        pan();
    }
    usleep(40000);
    irqs(l1, te1);
    printf("RESULT tornprobe b: tick %lld us before L_pred, %d periods, lcdc %ld, te %ld, missed %d, late %d, T %.1f us\n",
           (long long)lead_us, n, l1 - l0, te1 - te0, misses, late, t);
    dist("spin", spin);
    dist("wake late", wake);
    if (ls.size() < (size_t)kEnvelope * 2)
        return;
    Fit f = fit(ns, ls);
    std::vector<int64_t> res, abs_res;
    double rmin = 1e18;
    for (size_t i = 0; i < ls.size(); i++) {
        double r = (double)ls[i] - f.a - f.b * (double)(ns[i] - ns[0]);
        res.push_back((int64_t)std::llround(r));
        rmin = std::min(rmin, r);
    }
    int64_t m50 = pct(res, 50);
    for (int64_t r : res)
        abs_res.push_back(std::llabs(r - m50));
    std::vector<int64_t> ete;
    for (size_t k = kEnvelope; k < ls.size(); k++) {
        std::vector<int64_t> iv;
        for (size_t j = k - kEnvelope + 1; j < k; j++)
            if (ns[j] > ns[j - 1])
                iv.push_back((ls[j] - ls[j - 1]) / (ns[j] - ns[j - 1]));
        double tc = iv.empty() ? f.b : (double)pct(iv, 50);
        double env = 1e18;
        for (size_t j = k - kEnvelope; j < k; j++)
            env = std::min(env, (double)ls[j] + (double)(ns[k] - ns[j]) * tc);
        double global = f.a + f.b * (double)(ns[k] - ns[0]) + rmin;
        ete.push_back((int64_t)std::llround(std::fabs(env - global)));
    }
    printf("  T fit %.2f us (%.3f Hz) over %zu samples, L residual around the grid:\n", f.b, 1e6 / f.b, ls.size());
    dist("|L - grid|", abs_res);
    dist("L - grid", res);
    dist("|te_est - env|", ete);
}

void ruler()
{
    for (int r = 0; r < kRows; r++) {
        uint32_t* p = row(r);
        for (int c = 0; c < kCols; c++)
            p[c] = kWhite;
        int len = r % 50 == 0 ? 16 : r % 10 == 0 ? 8 : 0;
        for (int c = 0; c < len; c++) {
            p[c] = 0;
            p[kCols - 1 - c] = 0;
        }
    }
}

int photo(int argc, char** argv)
{
    struct Line {
        int64_t t;
        bool desc;
        int y;
        int64_t a = 0, b = 0;
    };
    std::vector<Line> lines;
    for (int i = 0; i < argc; i++) {
        int64_t t = atoll(argv[i]);
        bool d = strchr(argv[i], 'd') != nullptr;
        if (t <= 0 || t > 9000) {
            fprintf(stderr, "tornprobe: line %s: want 1 to 9000 us after TE, d for descending\n", argv[i]);
            return 2;
        }
        lines.push_back({t, d, 0});
    }
    for (size_t i = 0; i < lines.size(); i++)
        lines[i].y = lines.size() == 1 ? kCols / 2 : (int)(60 + (kCols - 120) * i / (lines.size() - 1));
    sched_param sp{};
    sp.sched_priority = 20;
    if (sched_setscheduler(0, SCHED_FIFO, &sp))
        fprintf(stderr, "tornprobe: SCHED_FIFO: %s\n", strerror(errno));
    ruler();
    int64_t t = measure_t();
    int64_t l0 = acquire();
    pan();
    int64_t te = l0 - kSeedDUs + t;
    std::vector<size_t> order(lines.size());
    for (size_t i = 0; i < order.size(); i++)
        order[i] = i;
    std::sort(order.begin(), order.end(), [&](size_t a, size_t b) { return lines[a].t < lines[b].t; });
    for (size_t i : order) {
        Line& ln = lines[i];
        spin_until(te + ln.t);
        ln.a = now_us();
        for (int k = 0; k < kRows; k++) {
            int r = ln.desc ? kRows - 1 - k : k;
            volatile uint32_t* p = row(r) + ln.y;
            for (int c = 0; c < kDash; c++)
                p[c] = 0;
        }
        ln.b = now_us();
    }
    int64_t s = wait_done();
    int64_t l1 = now_us();
    printf("RESULT tornprobe photo: T %lld us, from the white L: te_pred %+lld, dashed L %+lld (spin %lld us), rows %d, "
           "memory row r is portrait x %d-r\n",
           (long long)t, (long long)(te - l0), (long long)(l1 - l0), (long long)s, kRows, kRows - 1);
    for (size_t i = 0; i < lines.size(); i++) {
        const Line& ln = lines[i];
        double u = (double)(l1 - ln.a) / 1000.0;
        int k = (int)std::lround(kRows * (1.0 - u * 1000.0 / (double)kSeedDUs));
        printf("  line %zu portrait y %d..%d %s: write at te_pred %+.2f ms, %.3f ms long, L1 - write %.2f ms, edge at "
               "d 8.8 expected near memory row %d\n",
               i, ln.y, ln.y + kDash - 1, ln.desc ? "descending" : "ascending", (ln.a - te) / 1000.0,
               (ln.b - ln.a) / 1000.0, u, std::max(0, std::min(kRows, k)));
    }
    return 0;
}

void* map_phys(int fd, uint32_t phys)
{
    void* m = mmap(nullptr, kPage, PROT_READ, MAP_SHARED, fd, phys);
    return m == MAP_FAILED ? nullptr : m;
}

uint32_t peek(const void* base, uint32_t off) { return *(const volatile uint32_t*)((const uint8_t*)base + off); }

int regs(int argc, char** argv)
{
    int rounds = argc > 0 ? atoi(argv[0]) : 20;
    int mem = open("/dev/mem", O_RDONLY | O_SYNC | O_CLOEXEC);
    if (mem < 0) {
        perror("tornprobe: /dev/mem");
        return 1;
    }
    void* cpm = map_phys(mem, kCpmPhys);
    void* lcdc = map_phys(mem, kLcdcPhys);
    if (!cpm || !lcdc) {
        perror("tornprobe: mmap /dev/mem");
        return 1;
    }
    uint32_t gr = peek(cpm, kClkgr);
    printf("RESULT tornprobe regs: CLKGR 0x%08x, LCD gate bit 23 %s, fb smem_start 0x%08lx len %u, frame end 0x%08lx\n",
           gr, gr & kGateLcd ? "set (clock off)" : "clear", fix.smem_start, fix.smem_len,
           fix.smem_start + (unsigned long)kRows * kCols * 4);
    if (gr & kGateLcd) {
        printf("RESULT tornprobe regs refused: LCDC clock gated\n");
        return 1;
    }
    printf("  idle:");
    for (const Reg& r : kRegs)
        printf(" %s 0x%08x", r.name, peek(lcdc, r.off));
    printf("\n");
    struct Sample {
        int64_t t;
        uint32_t v[kNumRegs];
    };
    std::vector<Sample> sm(kSamples);
    std::vector<int> changes(kNumRegs, 0), busy_changes(kNumRegs, 0);
    for (int k = 0; k < rounds; k++) {
        int64_t l = acquire();
        if (peek(cpm, kClkgr) & kGateLcd) {
            printf("RESULT tornprobe regs stopped: LCDC clock gated at round %d\n", k);
            return 1;
        }
        pan();
        int64_t p = now_us();
        for (int i = 0; i < kSamples; i++) {
            spin_until(p + (int64_t)i * kSampleStepUs);
            sm[i].t = now_us() - p;
            for (int j = 0; j < kNumRegs; j++)
                sm[i].v[j] = peek(lcdc, kRegs[j].off);
        }
        int64_t s = wait_done();
        int busy_at = -1, idle_at = -1;
        for (int i = 0; i < kSamples; i++) {
            bool b = sm[i].v[kNumRegs - 1] & 1;
            if (b && busy_at < 0)
                busy_at = i;
            if (!b && busy_at >= 0 && idle_at < 0)
                idle_at = i;
            if (i > 0)
                for (int j = 0; j < kNumRegs; j++)
                    if (sm[i].v[j] != sm[i - 1].v[j]) {
                        changes[j]++;
                        if (b)
                            busy_changes[j]++;
                    }
        }
        printf("  round %d: pan %lld us after L, busy from %lld to %lld us after the pan, spin after %lld us\n", k,
               (long long)(p - l), busy_at < 0 ? -1LL : (long long)sm[busy_at].t,
               idle_at < 0 ? -1LL : (long long)sm[idle_at].t, (long long)s);
        if (k < 2)
            for (int i = 0; i < kSamples; i++) {
                bool show = i == 0;
                for (int j = 0; j < kNumRegs && !show; j++)
                    show = sm[i].v[j] != sm[i - 1].v[j];
                if (!show)
                    continue;
                printf("    %6lld", (long long)sm[i].t);
                for (int j = 0; j < kNumRegs; j++)
                    printf(" %s %08x", kRegs[j].name, sm[i].v[j]);
                printf("\n");
            }
    }
    printf("  changes between 0.1 ms samples over %d rounds (while busy):", rounds);
    for (int j = 0; j < kNumRegs; j++)
        printf(" %s %d (%d)", kRegs[j].name, changes[j], busy_changes[j]);
    printf("\n");
    munmap(cpm, kPage);
    munmap(lcdc, kPage);
    close(mem);
    return 0;
}

int idle(int argc, char** argv)
{
    int n = argc > 0 ? atoi(argv[0]) : 20;
    const int64_t gaps[] = {50000, 100000, 300000, 600000, 1000000, 3000000};
    int64_t t = measure_t();
    printf("RESULT tornprobe idle: T %lld us; pan after an idle gap, poll every 0.2 ms to the transfer end\n",
           (long long)t);
    for (int64_t g : gaps) {
        std::vector<int64_t> lat;
        int over = 0;
        for (int i = 0; i < n; i++) {
            acquire();
            usleep((useconds_t)(g + (int64_t)i * 997 % 16000));
            pan();
            int64_t p0 = now_us(), got = -1;
            while (now_us() - p0 < 80000) {
                if (wait_done() >= kSampleUs) {
                    got = now_us() - p0;
                    break;
                }
                usleep(200);
            }
            if (got < 0)
                over++;
            else
                lat.push_back(got);
        }
        printf("  gap %lld ms: no end in 80 ms %d of %d, over T + 8.9 ms %ld\n", (long long)(g / 1000), over, n,
               std::count_if(lat.begin(), lat.end(), [&](int64_t x) { return x > t + 8900; }));
        dist("pan to L", lat);
    }
    return 0;
}

int timing(int argc, char** argv)
{
    int n = argc > 0 ? atoi(argv[0]) : 300;
    if (argc > 1) {
        raw = fopen(argv[1], "w");
        if (!raw) {
            perror("tornprobe: raw");
            return 1;
        }
    }
    saved.assign(map, map + (size_t)kRows * kCols);
    long l, te;
    if (!irqs(l, te)) {
        fprintf(stderr, "tornprobe: no lcdc-1 or slcd_vsync in /proc/interrupts\n");
        return 1;
    }
    int64_t t = measure_t();
    printf("RESULT tornprobe T %lld us from 40 back to back L intervals\n", (long long)t);
    std::vector<int64_t> d_unc, gaps;
    phase_poll(n, d_unc, gaps);
    printf("RESULT tornprobe d: te by busy poll of /proc/interrupts, L by the ioctl return\n");
    dist("poll interval", gaps);
    dist("d no writer", d_unc);
    int64_t d50 = pct(d_unc, 50) > 0 ? pct(d_unc, 50) + pct(gaps, 50) / 2 : kSeedDUs;
    phase_dw(n / 3, t, d50);
    phase_w(n / 3, true, t, d50);
    phase_w(n / 3, false, t, d50);
    phase_a(n * 2);
    phase_b(n * 3, t, 300);
    if (raw)
        fclose(raw);
    return 0;
}

void on_stop(int s) { stop_sig = s; }

uint32_t pattern(int x, int y)
{
    return (uint32_t)(x & 0xFF) << 16 | (uint32_t)(y & 0xFF) << 8 | (uint32_t)(x >> 8 & 1) << 7 |
           (uint32_t)(y >> 8 & 1) << 6 | 0x15;
}

int64_t straight(const RotS& src)
{
    int64_t a = now_us();
    for (int b0 = 0; b0 < kRows; b0 += kBand)
        for (int r = b0; r < std::min(kRows, b0 + kBand); r++)
            fd::copy_px(row(r), src.mem_row(r), kCols);
    return now_us() - a;
}

int64_t tiles(const RowsS& src, int tr, int tc)
{
    int64_t a = now_us();
    for (int b0 = 0; b0 < kRows; b0 += kBand) {
        int b1 = std::min(kRows, b0 + kBand);
        for (int r0 = b0; r0 < b1; r0 += tr) {
            int r1 = std::min(b1, r0 + tr);
            for (int c0 = 0; c0 < kCols; c0 += tc) {
                int n = std::min(tc, kCols - c0);
                for (int r = r0; r < r1; r++)
                    fd::copy_turn(row(r) + c0, src.row(c0) + (kRows - 1 - r), src.stride, n);
            }
        }
    }
    return now_us() - a;
}

int64_t strips(const RowsS& src, std::vector<uint32_t>& strip, bool filled)
{
    int64_t w = 0;
    for (int m0 = 0; m0 < kRows; m0 += kStrip) {
        int n = std::min(kStrip, kRows - m0);
        int x0 = kRows - m0 - n;
        int64_t a = now_us();
        for (int y = 0; y < kCols; y++)
            std::copy_n(src.row(y) + x0, n, strip.data() + (size_t)y * kStrip);
        if (!filled)
            a = now_us();
        for (int j = 0; j < n; j++)
            fd::copy_turn(row(m0 + j), strip.data() + (n - 1 - j), kStrip, kCols);
        w += now_us() - a;
    }
    return w;
}

void copy_wide(uint32_t* dst, const uint32_t* s, int n)
{
    volatile Wide* d = (volatile Wide*)dst;
    const volatile Wide* p = (const volatile Wide*)s;
    int i = 0;
    for (; 2 * i + 1 < n; i++)
        d[i] = p[i];
    if (n & 1)
        *(volatile uint32_t*)(dst + n - 1) = s[n - 1];
}

int64_t straight_wide(const RotS& src)
{
    int64_t a = now_us();
    for (int b0 = 0; b0 < kRows; b0 += kBand)
        for (int r = b0; r < std::min(kRows, b0 + kBand); r++)
            copy_wide(row(r), src.mem_row(r), kCols);
    return now_us() - a;
}

int64_t turn_band(const RowsS& src, std::vector<uint32_t>& band)
{
    int64_t a = now_us();
    for (int c0 = 0; c0 < kCols; c0 += kTurnBand) {
        int c1 = std::min(kCols, c0 + kTurnBand);
        for (int y = c0; y < c1; y++) {
            const uint32_t* s = src.row(y);
            uint32_t* d = band.data() + (y - c0);
            for (int i = 0; i < kRows; i++)
                d[(size_t)(kRows - 1 - i) * kTurnBand] = s[i];
        }
        for (int r = 0; r < kRows; r++)
            fd::copy_px(row(r) + c0, band.data() + (size_t)r * kTurnBand, c1 - c0);
    }
    return now_us() - a;
}

int64_t turn_band_wide(const RowsS& src, std::vector<uint32_t>& band)
{
    int64_t a = now_us();
    for (int c0 = 0; c0 < kCols; c0 += kTurnBand) {
        int c1 = std::min(kCols, c0 + kTurnBand);
        for (int y = c0; y < c1; y++) {
            const uint32_t* s = src.row(y);
            for (int x = 0; x < kRows; x++)
                band[(size_t)(kRows - 1 - x) * kTurnBand + (size_t)(y - c0)] = s[x];
        }
        for (int r = 0; r < kRows; r++)
            copy_wide(row(r) + c0, band.data() + (size_t)r * kTurnBand, c1 - c0);
    }
    return now_us() - a;
}

int64_t turn_band_pref(const RowsS& src, std::vector<uint32_t>& band)
{
    int64_t a = now_us();
    for (int c0 = 0; c0 < kCols; c0 += kTurnBand) {
        int c1 = std::min(kCols, c0 + kTurnBand);
        for (int y = c0; y < c1; y++) {
            const uint32_t* s = src.row(y);
            uint32_t* d = band.data() + (y - c0);
            for (int i = 0; i < kRows; i++)
                d[(size_t)(kRows - 1 - i) * kTurnBand] = s[i];
        }
        int ahead = (std::min(kCols, c1 + kTurnBand) - c1) * kRows;
        for (int r = 0; r < kRows; r++) {
            int p = r * kTurnBand;
            if (p < ahead)
                __builtin_prefetch(src.row(c1 + p / kRows) + p % kRows, 0, 1);
            fd::copy_px(row(r) + c0, band.data() + (size_t)r * kTurnBand, c1 - c0);
        }
    }
    return now_us() - a;
}

long mismatches()
{
    long bad = 0;
    for (int x = 0; x < kRows; x++)
        for (int y = 0; y < kCols; y++)
            bad += row(kRows - 1 - x)[y] != pattern(x, y);
    return bad;
}

template <class Fn> bool copy_row(const char* name, int n, Fn&& frame)
{
    for (bool paced : {false, true}) {
        for (int r = 0; r < kRows; r++)
            fd::fill_px(row(r), 0, kCols);
        std::vector<int64_t> w;
        long l0 = -1, te0 = -1, l1 = -1, te1 = -1;
        bool counted = !paced || irqs(l0, te0);
        int pans = 0;
        int64_t t1 = now_us();
        auto step = [&]() {
            if (pan()) {
                perror("tornprobe: pan");
                return false;
            }
            pans++;
            t1 = settle();
            return true;
        };
        if (paced && !step())
            return false;
        int64_t t0 = t1;
        for (int i = 0; i < n && !stop_sig; i++) {
            if (!paced)
                usleep(30000);
            w.push_back(frame());
            if (paced && !step())
                return false;
        }
        if (stop_sig)
            return false;
        long bad = mismatches();
        printf("  %-12s %-7s frames %zu p50 %lld p95 %lld max %lld us", name, paced ? "paced" : "no pans", w.size(),
               (long long)pct(w, 50), (long long)pct(w, 95), (long long)pct(w, 100));
        if (paced) {
            usleep(40000);
            counted = irqs(l1, te1) && counted;
            long panel = counted ? l1 - l0 : -1;
            printf(", panel frames %ld of %d pans, lost %ld, %.1f ms", panel, pans, counted ? pans - panel : -1L,
                   (double)(t1 - t0) / 1000.0);
        }
        printf(", bad px %ld\n", bad);
    }
    return true;
}

bool restore()
{
    for (int r = 0; r < kRows; r++)
        fd::copy_px(row(r), saved.data() + (size_t)r * kCols, kCols);
    long off = 0;
    for (size_t i = 0; i < saved.size(); i++)
        off += map[i] != saved[i];
    wait_done();
    int p = pan();
    if (p)
        perror("tornprobe: restore pan");
    else
        settle();
    printf("RESULT tornprobe copy restore: %zu px written back, %ld differ, pan %s\n", saved.size(), off,
           p ? "failed" : "ok");
    return off == 0 && !p;
}

int copying(int argc, char** argv)
{
    int n = argc > 0 ? atoi(argv[0]) : kCopyFrames;
    if (n < 1) {
        fprintf(stderr, "tornprobe: copy %s: want 1 or more frames\n", argv[0]);
        return 2;
    }
    long l, te;
    if (!irqs(l, te)) {
        fprintf(stderr, "tornprobe: no lcdc-1 or slcd_vsync in /proc/interrupts\n");
        return 1;
    }
    fd::BufferT<fd::X888, fd::Rot> rot;
    fd::BufferT<fd::X888, fd::Rows> rows;
    RotS rs = rot.surface();
    RowsS ws = rows.surface();
    for (int y = 0; y < kCols; y++)
        for (int x = 0; x < kRows; x++) {
            rs.at(x, y) = pattern(x, y);
            ws.at(x, y) = pattern(x, y);
        }
    std::vector<uint32_t> strip((size_t)kStrip * kCols), band((size_t)kTurnBand * kRows);
    struct sigaction sa{};
    sa.sa_handler = on_stop;
    for (int s : {SIGINT, SIGTERM, SIGHUP, SIGPIPE})
        if (sigaction(s, &sa, nullptr)) {
            perror("tornprobe: sigaction");
            return 1;
        }
    saved.assign(map, map + (size_t)kRows * kCols);
    printf("RESULT tornprobe copy: %d frames each, %d memory row bands, tile MxP is M memory rows by P portrait rows, "
           "strip of %d portrait columns from a %zu B scratch; memory row r column c is portrait x %d-r y c\n",
           n, kBand, kStrip, strip.size() * sizeof strip[0], kRows - 1);
    bool wide = (((uintptr_t)map | (uintptr_t)rot.pix.data() | (uintptr_t)band.data()) & 7) == 0 && kCols % 2 == 0;
    printf("RESULT tornprobe copy forms: r3f is r3 with its strip fill timed, r4 the presenter's turn in bands of %d "
           "portrait rows through a %zu B scratch with its fill timed, r4p r4 with the next band's rows prefetched, "
           "one %d px prefetch a memory row write, r1d and r4d r1 and r4 with 8 B double stores%s; "
           "each form's panel memory against r2's\n",
           kTurnBand, band.size() * sizeof band[0], kTurnBand, wide ? "" : " (skipped, a buffer is not 8 B aligned)");
    std::vector<uint32_t> first, want;
    auto take = [&](std::vector<uint32_t>& v) { v.assign(map, map + (size_t)kRows * kCols); };
    auto equal = [&](const char* name, const std::vector<uint32_t>& v) {
        printf("  %-12s equal to r2 %s\n", name, v == want ? "yes" : "NO");
        return true;
    };
    auto after = [&](const char* name) {
        std::vector<uint32_t> v;
        take(v);
        return equal(name, v);
    };
    bool ok = copy_row("r1 straight", n, [&] { return straight(rs); });
    if (ok)
        take(first);
    ok = ok && copy_row("r2 tile 8x16", n, [&] { return tiles(ws, 8, 16); });
    if (ok) {
        take(want);
        equal("r1 straight", first);
    }
    ok = ok && copy_row("r2b tile 8x8", n, [&] { return tiles(ws, 8, 8); }) && after("r2b tile 8x8") &&
         copy_row("r3 strip 8", n, [&] { return strips(ws, strip, false); }) && after("r3 strip 8") &&
         copy_row("r3f strip 8", n, [&] { return strips(ws, strip, true); }) && after("r3f strip 8") &&
         copy_row("r4 band 8", n, [&] { return turn_band(ws, band); }) && after("r4 band 8") &&
         copy_row("r4p band 8", n, [&] { return turn_band_pref(ws, band); }) && after("r4p band 8");
    if (wide)
        ok = ok && copy_row("r1d straight", n, [&] { return straight_wide(rs); }) && after("r1d straight") &&
             copy_row("r4d band 8", n, [&] { return turn_band_wide(ws, band); }) && after("r4d band 8");
    if (stop_sig)
        printf("RESULT tornprobe copy stopped: signal %d\n", (int)stop_sig);
    bool back = restore();
    return stop_sig ? 128 + stop_sig : ok && back ? 0 : 1;
}

int screen(bool on, unsigned y)
{
    unsigned long req = fd::board::kernel().fb_sleep;
    int v = on ? 1 : 0;
    int64_t a = now_us();
    int r = ioctl(fb, req, &v);
    int e = errno;
    int64_t b = now_us();
    printf("RESULT tornprobe %s: ioctl 0x%lx with %d rc %d%s%s, %lld us\n", on ? "sleep" : "wake", req, v, r,
           r ? " " : "", r ? strerror(e) : "", (long long)(b - a));
    if (on)
        return r ? 1 : 0;
    var.yoffset = y;
    int p = pan();
    e = errno;
    printf("RESULT tornprobe wake pan: page %u rc %d%s%s, %lld us\n", y / var.yres, p, p ? " " : "",
           p ? strerror(e) : "", (long long)(now_us() - b));
    return r || p ? 1 : 0;
}

int cycle(int argc, char** argv, unsigned y)
{
    int n = argc > 0 ? atoi(argv[0]) : 20;
    if (n < 1) {
        fprintf(stderr, "tornprobe: cycle N wants N of 1 or more\n");
        return 2;
    }
    unsigned long req = fd::board::kernel().fb_sleep;
    int failed = 0;
    for (int i = 1; i <= n; i++) {
        int v = 1;
        int64_t a = now_us();
        int rs = ioctl(fb, req, &v);
        int es = errno;
        int64_t ts = now_us() - a;
        long l0 = -1, t0 = -1, l1 = -1, t1 = -1, l2 = -1, t2 = -1;
        bool read = irqs(l0, t0);
        sleep_until(now_us() + 1000000);
        read = irqs(l1, t1) && read;
        v = 0;
        a = now_us();
        int rw = ioctl(fb, req, &v);
        int ew = errno;
        int64_t tw = now_us() - a;
        var.yoffset = y;
        a = now_us();
        int rp = pan();
        int ep = errno;
        int64_t tp = now_us() - a;
        sleep_until(now_us() + 1000000);
        read = irqs(l2, t2) && read;
        bool ok = !rs && !rw && !rp && read && l1 == l0 && t1 == t0 && l2 - l1 >= 1 && t2 > t1;
        failed += !ok;
        printf("RESULT tornprobe cycle %d: sleep rc %d%s%s, %lld us; asleep 1 s: lcdc %+ld, te %+ld; wake rc %d%s%s, "
               "%lld us; pan page %u rc %d%s%s, %lld us; awake 1 s: lcdc %+ld, te %+ld; %s\n",
               i, rs, rs ? " " : "", rs ? strerror(es) : "", (long long)ts, l1 - l0, t1 - t0, rw, rw ? " " : "",
               rw ? strerror(ew) : "", (long long)tw, y / var.yres, rp, rp ? " " : "", rp ? strerror(ep) : "",
               (long long)tp, l2 - l1, t2 - t1, ok ? "ok" : read ? "FAIL" : "FAIL (no counts)");
    }
    printf("RESULT tornprobe cycle: %d cycles, %d failed\n", n, failed);
    return failed ? 1 : 0;
}

}

int main(int argc, char** argv)
{
    if (argc < 2 || (strcmp(argv[1], "photo") && strcmp(argv[1], "time") && strcmp(argv[1], "regs") &&
                     strcmp(argv[1], "idle") && strcmp(argv[1], "copy") && strcmp(argv[1], "sleep") &&
                     strcmp(argv[1], "wake") && strcmp(argv[1], "cycle"))) {
        fprintf(stderr, "usage: funeos-tornprobe photo T_US[d]... | time [PERIODS] [RAW] | regs [ROUNDS] | idle [N] | "
                        "copy [FRAMES] | sleep | wake | cycle [N]\n");
        return 2;
    }
    setvbuf(stdout, nullptr, _IOLBF, 0);
    fb = open("/dev/fb0", O_RDWR | O_CLOEXEC);
    irqfd = open("/proc/interrupts", O_RDONLY | O_CLOEXEC);
    if (fb < 0 || irqfd < 0) {
        perror("tornprobe: open");
        return 1;
    }
    if (ioctl(fb, FBIOGET_VSCREENINFO, &var) || ioctl(fb, FBIOGET_FSCREENINFO, &fix)) {
        perror("tornprobe: fb info");
        return 1;
    }
    if (var.bits_per_pixel != 32 || (size_t)var.yres * fix.line_length != (size_t)kRows * kCols * 4) {
        printf("RESULT tornprobe layout refused: want 32 bpp, %d by %d memory\n", kCols, kRows);
        return 1;
    }
    void* m = mmap(nullptr, fix.smem_len, PROT_READ | PROT_WRITE, MAP_SHARED, fb, 0);
    if (m == MAP_FAILED) {
        perror("tornprobe: mmap");
        return 1;
    }
    map = (uint32_t*)m;
    unsigned shown = var.yoffset;
    var.yoffset = 0;
    int rc = !strcmp(argv[1], "photo") ? photo(argc - 2, argv + 2)
             : !strcmp(argv[1], "regs")  ? regs(argc - 2, argv + 2)
             : !strcmp(argv[1], "idle")  ? idle(argc - 2, argv + 2)
             : !strcmp(argv[1], "copy")  ? copying(argc - 2, argv + 2)
             : !strcmp(argv[1], "sleep") ? screen(true, shown)
             : !strcmp(argv[1], "wake")  ? screen(false, shown)
             : !strcmp(argv[1], "cycle") ? cycle(argc - 2, argv + 2, shown)
                                         : timing(argc - 2, argv + 2);
    munmap(m, fix.smem_len);
    close(fb);
    return rc;
}
