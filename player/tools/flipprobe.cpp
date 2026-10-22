#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <linux/fb.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

namespace {

constexpr uint32_t kLcdcPhys = 0x13050000;
constexpr size_t kLcdcLen = 0x4000;
constexpr uint32_t kChainAddr = 0x1000;
constexpr uint32_t kDcSt = 0x2004;
constexpr uint32_t kIntFlag = 0x2010;
constexpr uint32_t kChainSite = 0x2204;
constexpr uint32_t kRdmaSite = 0x3110;
constexpr uint32_t kDramEnd = 0x10000000;
constexpr int kMaxPans = 1200;
constexpr int kPatch = 32;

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

int64_t t0 = 0;
fb_var_screeninfo var;
fb_fix_screeninfo fix;
uint8_t* mem = nullptr;
size_t frame_bytes = 0;
int fb = -1;
int devmem = -1;
volatile uint32_t* lcdc = nullptr;

struct Pan {
    int64_t at = 0, us = 0;
    int page = 0, err = 0;
};

Pan pans[kMaxPans];
int npans = 0;

unsigned channel(int v, const fb_bitfield& f)
{
    unsigned u = (unsigned)v;
    return (f.length > 8 ? u << (f.length - 8) : u >> (8 - f.length)) << f.offset;
}

uint16_t rgb(int r, int g, int b)
{
    return (uint16_t)(channel(r, var.red) | channel(g, var.green) | channel(b, var.blue));
}

uint16_t* row(int page, int y) { return (uint16_t*)(mem + (size_t)(page * var.yres + y) * fix.line_length); }

void rect(int page, int x0, int y0, int w, int h, uint16_t c)
{
    for (int y = y0; y < y0 + h; y++) {
        uint16_t* p = row(page, y);
        for (int x = x0; x < x0 + w; x++)
            p[x] = c;
    }
}

void fill(int page, uint16_t c)
{
    uint32_t v = (uint32_t)c << 16 | c;
    for (unsigned y = 0; y < var.yres; y++) {
        uint32_t* p = (uint32_t*)row(page, (int)y);
        for (unsigned x = 0; x < var.xres / 2; x++)
            p[x] = v;
    }
}

uint32_t page_addr(int page) { return (uint32_t)fix.smem_start + (uint32_t)(page * frame_bytes); }

Pan& pan(int page)
{
    Pan& p = pans[npans < kMaxPans ? npans++ : kMaxPans - 1];
    var.yoffset = page * var.yres;
    p.page = page;
    p.at = now_us();
    int r = ioctl(fb, FBIOPAN_DISPLAY, &var);
    p.err = r ? errno : 0;
    p.us = now_us() - p.at;
    return p;
}

void summary(const char* name, int from, int to, int64_t slow_us)
{
    int n = 0, failed = 0, slow = 0;
    int64_t lo = -1, hi = 0, sum = 0, gap_lo = -1, gap_hi = 0;
    for (int i = from; i < to; i++) {
        const Pan& p = pans[i];
        n++;
        if (p.err)
            failed++;
        if (p.us > slow_us)
            slow++;
        lo = lo < 0 || p.us < lo ? p.us : lo;
        hi = p.us > hi ? p.us : hi;
        sum += p.us;
        if (i > from) {
            int64_t g = p.at - pans[i - 1].at;
            gap_lo = gap_lo < 0 || g < gap_lo ? g : gap_lo;
            gap_hi = g > gap_hi ? g : gap_hi;
        }
    }
    printf("%s: pans %d failed %d over %lld us %d pan_us min %lld avg %lld max %lld interval_us min %lld max %lld\n",
           name, n, failed, (long long)slow_us, slow, (long long)lo, (long long)(n ? sum / n : 0), (long long)hi,
           (long long)gap_lo, (long long)gap_hi);
}

void list(int from, int to)
{
    for (int i = from; i < to; i++) {
        const Pan& p = pans[i];
        printf("%8.3f s pan page %d = %d %s %lld us\n", (p.at - t0) / 1e6, p.page, p.err ? -1 : 0,
               p.err ? strerror(p.err) : "", (long long)p.us);
    }
}

void patch(int page, unsigned count)
{
    int x0 = ((int)var.xres - kPatch) / 2, y0 = ((int)var.yres - kPatch) / 2, cell = kPatch / 4;
    uint16_t on = rgb(255, 255, 255), off = rgb(0, 0, 0);
    for (int b = 0; b < 16; b++)
        rect(page, x0 + b % 4 * cell, y0 + b / 4 * cell, cell, cell, count >> b & 1 ? on : off);
}

int mode_a()
{
    fill(0, rgb(255, 0, 0));
    fill(1, rgb(0, 255, 0));
    printf("%8.3f s mode A: page 0 red, page 1 green, written once\n", (now_us() - t0) / 1e6);
    printf("%8.3f s phase slow: 20 pans alternating 0 and 1 every 500 ms, nothing else written, 10 s\n",
           (now_us() - t0) / 1e6);
    int64_t start = now_us() + 100000;
    for (int i = 0; i < 20; i++) {
        sleep_until(start + (int64_t)i * 500000);
        pan(i & 1);
    }
    int slow_end = npans;
    sleep_until(start + 20 * 500000);
    printf("%8.3f s phase fast: pans back to back alternating, a %dx%d counter patch in the page before each pan, "
           "5 s\n",
           (now_us() - t0) / 1e6, kPatch, kPatch);
    int64_t end = now_us() + 5000000;
    for (unsigned f = 0; now_us() < end && npans < kMaxPans - 1; f++) {
        patch((int)(f & 1), f);
        pan((int)(f & 1));
    }
    int fast_end = npans;
    list(0, slow_end);
    summary("slow", 0, slow_end, 20000);
    summary("fast", slow_end, fast_end, 20000);
    printf("QUESTION A: does it alternate red and green evenly at 2 Hz for 10 s, and are the last 5 s a steady "
           "flicker of both colors?\n");
    int failed = 0;
    for (int i = 0; i < fast_end; i++)
        failed += pans[i].err != 0;
    printf("RESULT flipprobe A pans %d failed %d\n", fast_end, failed);
    return failed ? 1 : 0;
}

int mode_b()
{
    uint16_t black = rgb(0, 0, 0), white = rgb(255, 255, 255), magenta = rgb(255, 0, 255);
    int h = 16, step = 6, span = (int)var.yres - h;
    int held[2];
    fill(0, black);
    fill(1, black);
    held[0] = held[1] = 0;
    rect(0, 0, 0, (int)var.xres, h, white);
    rect(1, 0, 0, (int)var.xres, h, white);
    printf("%8.3f s mode B: a white band moving down on black, drawn incrementally into the hidden page; after "
           "each pan the page just hidden is filled magenta, held 2 ms, then restored, 10 s\n",
           (now_us() - t0) / 1e6);
    int64_t end = now_us() + 10000000, fill_lo = -1, fill_hi = 0, cycle_hi = 0;
    int frames = 0;
    for (unsigned f = 1; now_us() < end && npans < kMaxPans - 1; f++) {
        int t = (int)(f & 1), o = t ^ 1, y = (int)(f * step) % span;
        rect(t, 0, held[t], (int)var.xres, h, black);
        rect(t, 0, y, (int)var.xres, h, white);
        held[t] = y;
        Pan& p = pan(t);
        if (p.err)
            continue;
        int64_t a = now_us();
        fill(o, magenta);
        int64_t b = now_us();
        sleep_until(b + 2000);
        fill(o, black);
        rect(o, 0, held[o], (int)var.xres, h, white);
        int64_t c = now_us();
        fill_lo = fill_lo < 0 || b - a < fill_lo ? b - a : fill_lo;
        fill_hi = b - a > fill_hi ? b - a : fill_hi;
        cycle_hi = c - a > cycle_hi ? c - a : cycle_hi;
        frames++;
    }
    summary("magenta", 0, npans, 20000);
    printf("magenta fill_us min %lld max %lld fill hold restore max %lld us frames %d\n", (long long)fill_lo,
           (long long)fill_hi, (long long)cycle_hi, frames);
    printf("QUESTION B: any magenta flash while the band moves?\n");
    int failed = 0;
    for (int i = 0; i < npans; i++)
        failed += pans[i].err != 0;
    printf("RESULT flipprobe B pans %d failed %d\n", npans, failed);
    return failed ? 1 : 0;
}

uint32_t reg(uint32_t off) { return lcdc[off / 4]; }

struct Map {
    uint32_t base = 0;
    volatile uint32_t* p = nullptr;
};

Map maps[4];

const char* dram(uint32_t phys, uint32_t& v)
{
    uint32_t base = phys & ~0xFFFu;
    for (Map& m : maps) {
        if (m.p && m.base == base) {
            v = m.p[(phys - base) / 4];
            return nullptr;
        }
        if (!m.p) {
            void* q = mmap(nullptr, 4096, PROT_READ, MAP_SHARED, devmem, base);
            if (q == MAP_FAILED) {
                printf("mmap /dev/mem 0x%08x failed %s\n", base, strerror(errno));
                return "map failed";
            }
            m.base = base;
            m.p = (volatile uint32_t*)q;
            v = m.p[(phys - base) / 4];
            return nullptr;
        }
    }
    return "map full";
}

const char* where(uint32_t a)
{
    if (a >= page_addr(0) && a < page_addr(0) + frame_bytes)
        return "page0";
    if (a >= page_addr(1) && a < page_addr(1) + frame_bytes)
        return "page1";
    return "other";
}

struct Probe {
    int64_t us = 0;
    uint32_t chain = 0, site = 0, rdma = 0, next = 0, buf = 0;
    const char* bad = nullptr;
};

Probe sample()
{
    Probe s;
    s.us = now_us();
    s.chain = reg(kChainAddr);
    s.site = reg(kChainSite);
    s.rdma = reg(kRdmaSite);
    if (s.chain == 0 || s.chain >= kDramEnd - 8)
        s.bad = "chain skip";
    else if (!(s.bad = dram(s.chain, s.next)))
        s.bad = dram(s.chain + 4, s.buf);
    return s;
}

bool desc_ok(const Probe& s, int page) { return !s.bad && s.buf == page_addr(page); }

void show(const char* tag, const Probe& s, int page)
{
    printf("  %s +%lld us chain 0x%08x site 0x%08x rdma 0x%08x %s desc next 0x%08x buf 0x%08x %s %s\n", tag,
           (long long)(s.us - pans[npans - 1].at - pans[npans - 1].us), s.chain, s.site, s.rdma, where(s.rdma),
           s.next, s.buf, where(s.buf), s.bad ? s.bad : desc_ok(s, page) ? "desc ok" : "desc STALE");
}

void watched(int page, int64_t window_us)
{
    Probe before = sample();
    Pan& p = pan(page);
    Probe at = sample();
    printf("%8.3f s pan page %d = %d %s %lld us want 0x%08x\n", (p.at - t0) / 1e6, page, p.err ? -1 : 0,
           p.err ? strerror(p.err) : "", (long long)p.us, page_addr(page));
    printf("  before rdma 0x%08x %s\n", before.rdma, where(before.rdma));
    show("return", at, page);
    int64_t end = now_us() + window_us, desc_at = -1, rdma_at = -1;
    while (now_us() < end && (desc_at < 0 || rdma_at < 0)) {
        Probe s = sample();
        int64_t d = s.us - p.at - p.us;
        if (desc_at < 0 && desc_ok(s, page))
            desc_at = d;
        if (rdma_at < 0 && s.rdma >= page_addr(page) && s.rdma < page_addr(page) + frame_bytes)
            rdma_at = d;
        sleep_until(now_us() + 200);
    }
    printf("  desc ok after %lld us, rdma in page after %lld us (-1: not within %lld ms)\n", (long long)desc_at,
           (long long)rdma_at, (long long)(window_us / 1000));
}

int mode_c()
{
    devmem = open("/dev/mem", O_RDONLY | O_SYNC);
    printf("open /dev/mem = %d %s\n", devmem, devmem < 0 ? strerror(errno) : "");
    if (devmem < 0)
        return 1;
    void* r = mmap(nullptr, kLcdcLen, PROT_READ, MAP_SHARED, devmem, kLcdcPhys);
    printf("mmap lcdc 0x%08x = %s %s\n", kLcdcPhys, r == MAP_FAILED ? "failed" : "ok",
           r == MAP_FAILED ? strerror(errno) : "");
    if (r == MAP_FAILED)
        return 1;
    lcdc = (volatile uint32_t*)r;
    printf("reg chain_addr 0x%08x\n", reg(kChainAddr));
    printf("reg dc_st 0x%08x int_flag 0x%08x\n", reg(kDcSt), reg(kIntFlag));
    printf("reg chain_site 0x%08x\n", reg(kChainSite));
    printf("reg rdma_site 0x%08x\n", reg(kRdmaSite));
    printf("page0 0x%08x page1 0x%08x frame %zu bytes\n", page_addr(0), page_addr(1), frame_bytes);
    uint16_t black = rgb(0, 0, 0);
    fill(0, black);
    fill(1, black);
    printf("%8.3f s phase quiet: 20 pans alternating every 250 ms, each watched for 200 ms\n", (now_us() - t0) / 1e6);
    int64_t start = now_us() + 100000;
    for (int i = 0; i < 20; i++) {
        sleep_until(start + (int64_t)i * 250000);
        watched(i & 1, 200000);
    }
    printf("%8.3f s phase busy: 300 pans back to back alternating, one sample at each return\n",
           (now_us() - t0) / 1e6);
    int from = npans, descs = 0, rdma_ok = 0, n = 0, skipped = 0, full = 0;
    for (int i = 0; i < 300; i++) {
        int page = i & 1;
        Pan& p = pan(page);
        Probe s = sample();
        if (p.err)
            continue;
        n++;
        if (s.bad && !strcmp(s.bad, "chain skip") && !skipped++)
            printf("busy: chain 0x%08x is 0 or outside DRAM, skipped\n", s.chain);
        if (s.bad && !strcmp(s.bad, "map full") && !full++)
            printf("busy: map full at chain 0x%08x\n", s.chain);
        descs += desc_ok(s, page);
        rdma_ok += s.rdma >= page_addr(page) && s.rdma < page_addr(page) + frame_bytes;
    }
    summary("busy", from, npans, 20000);
    printf("busy: desc ok %d of %d, chain skipped %d, map full %d, rdma in the new page at return %d of %d\n", descs,
           n, skipped, full, rdma_ok, n);
    printf("%8.3f s phase repeat: page 0 twice, then 20 pans alternating every 100 ms, each watched for 80 ms\n",
           (now_us() - t0) / 1e6);
    watched(0, 80000);
    watched(0, 80000);
    start = now_us() + 100000;
    for (int i = 0; i < 20; i++) {
        sleep_until(start + (int64_t)i * 100000);
        watched((i + 1) & 1, 80000);
    }
    int failed = 0;
    for (int i = 0; i < npans; i++)
        failed += pans[i].err != 0;
    printf("RESULT flipprobe C pans %d failed %d busy desc ok %d skipped %d map full %d rdma ok %d of %d\n", npans,
           failed, descs, skipped, full, rdma_ok, n);
    return failed ? 1 : 0;
}

}

int main(int argc, char** argv)
{
    char mode = argc > 1 ? argv[1][0] : 0;
    if (argc < 2 || argv[1][1] || (mode != 'a' && mode != 'b' && mode != 'c')) {
        fprintf(stderr, "usage: funeos-flipprobe a|b|c [DEVICE]\n");
        return 2;
    }
    setvbuf(stdout, nullptr, _IOLBF, 0);
    const char* path = argc > 2 ? argv[2] : "/dev/fb0";
    t0 = now_us();
    fb = open(path, O_RDWR);
    printf("open %s = %d %s\n", path, fb, fb < 0 ? strerror(errno) : "");
    if (fb < 0)
        return 1;
    if (ioctl(fb, FBIOGET_VSCREENINFO, &var) || ioctl(fb, FBIOGET_FSCREENINFO, &fix)) {
        printf("fb info failed %s\n", strerror(errno));
        return 1;
    }
    printf("var %ux%u virtual %ux%u offset %u,%u bpp %u fix smem_start 0x%lx smem_len %u line_length %u\n", var.xres,
           var.yres, var.xres_virtual, var.yres_virtual, var.xoffset, var.yoffset, var.bits_per_pixel,
           fix.smem_start, fix.smem_len, fix.line_length);
    frame_bytes = (size_t)var.yres * fix.line_length;
    if (var.bits_per_pixel != 16 || var.yres_virtual < var.yres * 2 || fix.line_length < var.xres * 2 ||
        var.xres % 2 || fix.smem_len < frame_bytes * 2) {
        printf("RESULT flipprobe layout refused: want 16 bpp with two pages\n");
        return 1;
    }
    void* m = mmap(nullptr, fix.smem_len, PROT_READ | PROT_WRITE, MAP_SHARED, fb, 0);
    if (m == MAP_FAILED) {
        printf("mmap fb failed %s\n", strerror(errno));
        return 1;
    }
    mem = (uint8_t*)m;
    int rc = mode == 'a' ? mode_a() : mode == 'b' ? mode_b() : mode_c();
    var.yoffset = 0;
    int r = ioctl(fb, FBIOPAN_DISPLAY, &var);
    printf("restore yoffset 0 = %d\n", r);
    munmap(m, fix.smem_len);
    close(fb);
    return rc;
}
