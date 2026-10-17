#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <linux/ioctl.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

namespace {

struct Band {
    uint32_t y;
    uint32_t h;
};

constexpr unsigned long kBand = _IOW('F', 0x40, Band);
constexpr unsigned long kUnknown = _IOW('F', 0x41, Band);

fb_var_screeninfo var;
fb_fix_screeninfo fix;
uint8_t* mem = nullptr;
int fb = -1;

int64_t now_us()
{
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000;
}

uint16_t rgb(int r, int g, int b)
{
    return (uint16_t)(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
}

void fill(unsigned y0, unsigned y1, uint16_t c)
{
    for (unsigned y = y0; y < y1; y++) {
        auto* row = (uint16_t*)(mem + (size_t)y * fix.line_length);
        for (unsigned x = 0; x < var.xres; x++)
            row[x] = c;
    }
}

struct Stats {
    int n = 0, fails = 0;
    int64_t min = -1, max = 0, sum = 0;

    void add(int64_t d, bool ok)
    {
        n++;
        if (!ok)
            fails++;
        if (min < 0 || d < min)
            min = d;
        if (d > max)
            max = d;
        sum += d;
    }

    void print(const char* what) const
    {
        printf("RESULT fbband %s n %d failed %d us min %lld avg %lld max %lld\n", what, n, fails, (long long)min,
               (long long)(n ? sum / n : 0), (long long)max);
    }
};

bool pan(Stats& s)
{
    var.yoffset = 0;
    int64_t a = now_us();
    int r = ioctl(fb, FBIOPAN_DISPLAY, &var);
    int e = errno;
    s.add(now_us() - a, r == 0);
    if (r)
        printf("FBIOPAN_DISPLAY = %d %s\n", r, strerror(e));
    return r == 0;
}

bool band(Stats& s, uint32_t y, uint32_t h)
{
    Band b{y, h};
    int64_t a = now_us();
    int r = ioctl(fb, kBand, &b);
    int e = errno;
    s.add(now_us() - a, r == 0);
    if (r)
        printf("FUNEOS_FB_BAND y %u h %u = %d %s\n", y, h, r, strerror(e));
    return r == 0;
}

int capability()
{
    FILE* f = fopen("/sys/module/soc_fb/parameters/band", "r");
    if (!f)
        return 0;
    int v = 0;
    if (fscanf(f, "%d", &v) != 1)
        v = 0;
    fclose(f);
    return v;
}

bool player_running()
{
    DIR* d = opendir("/proc");
    if (!d)
        return false;
    bool found = false;
    while (dirent* e = readdir(d)) {
        if (e->d_name[0] < '0' || e->d_name[0] > '9')
            continue;
        char path[280], comm[32] = {};
        snprintf(path, sizeof path, "/proc/%s/comm", e->d_name);
        FILE* f = fopen(path, "r");
        if (!f)
            continue;
        if (fgets(comm, sizeof comm, f) && strcmp(comm, "funeos\n") == 0)
            found = true;
        fclose(f);
    }
    closedir(d);
    return found;
}

const char* refused(int r) { return r ? "refused" : "WRONG"; }

}

int main(int argc, char** argv)
{
    if (argc > 1 && argv[1][0] == '-') {
        fprintf(stderr, "usage: funeos-fbband [COUNT [DEVICE]] (COUNT 0: one 40 row band only)\n");
        return 2;
    }
    setvbuf(stdout, nullptr, _IOLBF, 0);
    int count = argc > 1 ? atoi(argv[1]) : 120;
    count = count < 0 ? 0 : count > 10000 ? 10000 : count;
    bool first_only = count == 0;
    const char* path = argc > 2 ? argv[2] : "/dev/fb0";
    int cap = capability();
    printf("band capability %d\n", cap);
    if (cap != 1) {
        printf("RESULT fbband refused: soc_fb has no band parameter (vendor module)\n");
        return 1;
    }
    if (player_running()) {
        printf("RESULT fbband refused: funeos is running, stop it first\n");
        return 1;
    }
    fb = open(path, O_RDWR);
    if (fb < 0) {
        printf("open %s: %s\n", path, strerror(errno));
        return 1;
    }
    if (ioctl(fb, FBIOGET_VSCREENINFO, &var) || ioctl(fb, FBIOGET_FSCREENINFO, &fix)) {
        printf("screeninfo: %s\n", strerror(errno));
        return 1;
    }
    printf("var %ux%u bpp %u line_length %u smem_len %u\n", var.xres, var.yres, var.bits_per_pixel, fix.line_length,
           fix.smem_len);
    if (var.bits_per_pixel != 16 || fix.smem_len < var.yres * fix.line_length || var.yres < 160) {
        printf("RESULT fbband layout refused: want 16 bpp and at least 160 rows\n");
        return 1;
    }
    void* m = mmap(nullptr, fix.smem_len, PROT_READ | PROT_WRITE, MAP_SHARED, fb, 0);
    if (m == MAP_FAILED) {
        printf("mmap: %s\n", strerror(errno));
        return 1;
    }
    mem = (uint8_t*)m;

    Band probe{0, 1};
    int r = ioctl(fb, kUnknown, &probe);
    int unknown = r ? errno : 0;
    printf("unknown ioctl = %d %s\n", r, r ? strerror(unknown) : "");
    Band zero{0, 0}, over{var.yres - 1, 2}, past{var.yres, 1}, wrap{1, 0xffffffffu};
    int z = ioctl(fb, kBand, &zero), o = ioctl(fb, kBand, &over), p = ioctl(fb, kBand, &past),
        w = ioctl(fb, kBand, &wrap);
    printf("band h 0 = %d, past the end = %d, y at yres = %d, wrapping h = %d\n", z, o, p, w);

    Stats full;
    uint16_t grey = rgb(64, 64, 64);
    for (int i = 0; i < (first_only ? 1 : count); i++) {
        fill(0, var.yres, i & 1 ? grey : rgb(0, 0, 0));
        if (!pan(full))
            break;
    }
    full.print("full");

    Stats first;
    bool bands_ok = false;
    if (!full.fails) {
        fill(0, var.yres, grey);
        fill(0, 40, rgb(255, 255, 255));
        bands_ok = band(first, 0, 40);
        first.print("first");
    }

    const uint32_t sizes[] = {40, 80, 160};
    const uint16_t colors[] = {rgb(255, 0, 0), rgb(0, 255, 0), rgb(0, 0, 255)};
    int band_fails = first.fails;
    for (int k = 0; k < 3 && bands_ok && !first_only; k++) {
        uint32_t h = sizes[k];
        fill(0, var.yres, grey);
        Stats s;
        for (int i = 0; i < count && bands_ok; i++) {
            uint32_t y = (uint32_t)(i * 8) % (var.yres - h + 1);
            fill(y, y + h, i & 1 ? colors[k] : rgb(255, 255, 255));
            bands_ok = band(s, y, h);
            fill(y, y + h, grey);
        }
        band_fails += s.fails;
        char what[16];
        snprintf(what, sizeof what, "band%u", h);
        s.print(what);
    }

    fill(0, var.yres, rgb(0, 0, 0));
    Stats last;
    pan(last);
    printf("RESULT fbband unknown %s zero %s over %s past %s wrap %s bands %s restore %s\n",
           unknown == ENOTTY ? "ENOTTY" : "WRONG", refused(z), refused(o), refused(p), refused(w),
           band_fails ? "failed" : bands_ok ? "ok" : "skipped", last.fails ? "failed" : "ok");
    munmap(m, fix.smem_len);
    close(fb);
    return full.fails || band_fails || !bands_ok || last.fails ? 1 : 0;
}
