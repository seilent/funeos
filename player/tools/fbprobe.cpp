#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <linux/fb.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

namespace {

int64_t now_us()
{
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000;
}

int64_t t0 = 0;
fb_var_screeninfo var;
fb_fix_screeninfo fix;
uint8_t* mem = nullptr;
int fb = -1;
int pans = 0, fails = 0, shown = 0;
int64_t pan_min = -1, pan_max = 0;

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

void fill(int page, int y0, int y1, uint16_t c)
{
    for (int y = y0; y < y1; y++)
        for (unsigned x = 0; x < var.xres; x++)
            row(page, y)[x] = c;
}

bool pan(int page, bool log)
{
    var.yoffset = page * var.yres;
    shown = page;
    int64_t a = now_us();
    int r = ioctl(fb, FBIOPAN_DISPLAY, &var);
    int e = errno;
    int64_t d = now_us() - a;
    pans++;
    if (r)
        fails++;
    if (pan_min < 0 || d < pan_min)
        pan_min = d;
    if (d > pan_max)
        pan_max = d;
    if (log || r)
        printf("%8.3f s FBIOPAN_DISPLAY yoffset %u = %d %s %lld us\n", (now_us() - t0) / 1e6, var.yoffset, r,
               r ? strerror(e) : "", (long long)d);
    return r == 0;
}

void interrupts()
{
    FILE* f = fopen("/proc/interrupts", "r");
    if (!f)
        return;
    char line[256];
    while (fgets(line, sizeof line, f))
        if (strstr(line, "lcd") || strstr(line, "fb") || strstr(line, "dma"))
            printf("irq %s", line);
    fclose(f);
}

}

int main(int argc, char** argv)
{
    if (argc > 1 && argv[1][0] == '-') {
        fprintf(stderr, "usage: funeos-fbprobe [SECONDS_PER_PAGE [FRAMES [DEVICE]]]\n");
        return 2;
    }
    setvbuf(stdout, nullptr, _IOLBF, 0);
    int secs = argc > 1 ? atoi(argv[1]) : 5, frames = argc > 2 ? atoi(argv[2]) : 300;
    secs = secs < 0 ? 0 : secs > 30 ? 30 : secs;
    frames = frames < 0 ? 0 : frames > 10000 ? 10000 : frames;
    const char* path = argc > 3 ? argv[3] : "/dev/fb0";
    t0 = now_us();
    fb = open(path, O_RDWR);
    printf("open %s = %d %s\n", path, fb, fb < 0 ? strerror(errno) : "");
    if (fb < 0)
        return 1;
    int r = ioctl(fb, FBIOGET_VSCREENINFO, &var);
    printf("FBIOGET_VSCREENINFO = %d %s\n", r, r ? strerror(errno) : "");
    if (r)
        return 1;
    r = ioctl(fb, FBIOGET_FSCREENINFO, &fix);
    printf("FBIOGET_FSCREENINFO = %d %s\n", r, r ? strerror(errno) : "");
    if (r)
        return 1;
    printf("var %ux%u virtual %ux%u offset %u,%u bpp %u r %u/%u g %u/%u b %u/%u t %u/%u rotate %u activate %u "
           "pixclock %u vmode %u\n",
           var.xres, var.yres, var.xres_virtual, var.yres_virtual, var.xoffset, var.yoffset, var.bits_per_pixel,
           var.red.offset, var.red.length, var.green.offset, var.green.length, var.blue.offset, var.blue.length,
           var.transp.offset, var.transp.length, var.rotate, var.activate, var.pixclock, var.vmode);
    printf("fix id %.16s smem_start 0x%lx smem_len %u line_length %u type %u visual %u ypanstep %u ywrapstep %u\n",
           fix.id, fix.smem_start, fix.smem_len, fix.line_length, fix.type, fix.visual, fix.ypanstep,
           fix.ywrapstep);
    int pages = var.yres ? (int)(var.yres_virtual / var.yres) : 0;
    if (var.bits_per_pixel != 16 || pages < 2 || fix.line_length < var.xres * 2 ||
        fix.smem_len < (size_t)pages * var.yres * fix.line_length) {
        printf("RESULT fbprobe layout refused: want 16 bpp with two pages\n");
        return 1;
    }
    void* m = mmap(nullptr, fix.smem_len, PROT_READ | PROT_WRITE, MAP_SHARED, fb, 0);
    printf("mmap %u = %s %s\n", fix.smem_len, m == MAP_FAILED ? "failed" : "ok", m == MAP_FAILED ? strerror(errno) : "");
    if (m == MAP_FAILED)
        return 1;
    mem = (uint8_t*)m;
    unsigned start = var.yoffset;
    interrupts();
    fill(0, 0, (int)var.yres, rgb(255, 0, 0));
    pan(0, true);
    printf("%8.3f s phase red: page 0 solid red, for %d s\n", (now_us() - t0) / 1e6, secs);
    sleep(secs);
    interrupts();
    fill(0, 0, (int)var.yres, rgb(0, 0, 255));
    printf("%8.3f s phase blue no pan: page 0 rewritten solid blue, no pan for %d s; blue means continuous scanout, "
           "red means the panel refreshes only on a pan\n",
           (now_us() - t0) / 1e6, secs);
    sleep(secs);
    interrupts();
    fill(1, 0, (int)var.yres, rgb(0, 255, 0));
    pan(1, true);
    printf("%8.3f s phase green: page 1 solid green, panned, for %d s\n", (now_us() - t0) / 1e6, secs);
    sleep(secs);
    interrupts();
    int h = (int)var.yres / 10;
    uint16_t black = rgb(0, 0, 0), white = rgb(255, 255, 255);
    int cur = shown;
    printf("%8.3f s phase moving: expect a white band sliding down on black, %d frames\n", (now_us() - t0) / 1e6,
           frames);
    int64_t a = now_us();
    for (int f = 0; f < frames; f++) {
        int page = (cur + 1 + f) & 1, y = (f * 4) % ((int)var.yres - h);
        fill(page, 0, (int)var.yres, black);
        fill(page, y, y + h, white);
        pan(page, f < 4);
    }
    int64_t d = now_us() - a;
    interrupts();
    var.yoffset = start;
    r = ioctl(fb, FBIOPAN_DISPLAY, &var);
    printf("restore yoffset %u = %d\n", start, r);
    printf("RESULT fbprobe pans %d failed %d pan_us min %lld max %lld moving %d frames %.1f fps\n", pans, fails,
           (long long)pan_min, (long long)pan_max, frames, d > 0 ? frames * 1e6 / d : 0.0);
    munmap(m, fix.smem_len);
    close(fb);
    return fails ? 1 : 0;
}
