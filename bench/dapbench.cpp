#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cmath>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <string>
#include <vector>
#include <dirent.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <linux/input.h>
#include <poll.h>
#include <pthread.h>
#include <sched.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#define STB_TRUETYPE_IMPLEMENTATION
#include "stb_truetype.h"
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#include "stb_image.h"
#define DR_FLAC_IMPLEMENTATION
#include "dr_flac.h"

static double now()
{
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec * 1e-9;
}

static double cpu_clock(clockid_t id)
{
    timespec t;
    clock_gettime(id, &t);
    return t.tv_sec + t.tv_nsec * 1e-9;
}

static void print_file(const char* path, std::vector<const char*> keys)
{
    FILE* f = fopen(path, "r");
    if (!f) {
        printf("%s: unreadable\n", path);
        return;
    }
    char line[512];
    while (fgets(line, sizeof line, f)) {
        bool show = keys.empty();
        for (const char* k : keys)
            if (strstr(line, k))
                show = true;
        if (show)
            printf("  %s", line);
    }
    fclose(f);
}

static std::string read_line(const char* path)
{
    FILE* f = fopen(path, "r");
    if (!f)
        return "-";
    char line[256] = {0};
    if (!fgets(line, sizeof line, f))
        line[0] = 0;
    fclose(f);
    line[strcspn(line, "\n")] = 0;
    return line;
}

static long rss_kb()
{
    FILE* f = fopen("/proc/self/status", "r");
    if (!f)
        return -1;
    char line[256];
    long kb = -1;
    while (fgets(line, sizeof line, f))
        if (sscanf(line, "VmRSS: %ld", &kb) == 1)
            break;
    fclose(f);
    return kb;
}

static std::vector<uint8_t> read_file(const char* path)
{
    std::vector<uint8_t> d;
    FILE* f = fopen(path, "rb");
    if (!f)
        return d;
    fseek(f, 0, SEEK_END);
    d.resize(ftell(f));
    fseek(f, 0, SEEK_SET);
    if (fread(d.data(), 1, d.size(), f) != d.size())
        d.clear();
    fclose(f);
    return d;
}

struct Stats {
    std::vector<float> v;
    void add(double ms) { v.push_back((float)ms); }
    void print(const char* name)
    {
        if (v.empty()) {
            printf("  %-10s n=0\n", name);
            return;
        }
        std::vector<float> s = v;
        std::sort(s.begin(), s.end());
        double sum = 0;
        for (float x : s)
            sum += x;
        printf("  %-10s avg %6.2f  p50 %6.2f  p95 %6.2f  p99 %6.2f  max %6.2f ms\n", name, sum / s.size(),
               s[s.size() / 2], s[s.size() * 95 / 100], s[s.size() * 99 / 100], s.back());
    }
};

static_assert(sizeof(input_event) == 16, "input_event must match the 32-bit kernel layout");

struct Fb;
static Fb* g_fb = nullptr;

struct Fb {
    int fd = -1;
    fb_var_screeninfo var{}, orig{};
    fb_fix_screeninfo fix{};
    uint8_t* mem = nullptr;
    size_t len = 0;
    int w = 0, h = 0, bpp = 0, stride = 0, page = 0;
    bool pan = false, vsync = false, pan_blocks = false, direct = false, rotate = false, kick = false;
    std::vector<uint8_t> heap;

    bool open_mem(const char* spec)
    {
        if (sscanf(spec, "mem:%dx%dx%d", &w, &h, &bpp) != 3 || w <= 0 || h <= 0 || (bpp != 16 && bpp != 32)) {
            printf("bad DB_FB %s, want mem:WxHx16 or mem:WxHx32\n", spec);
            return false;
        }
        var.xres = var.xres_virtual = w;
        var.yres = var.yres_virtual = h;
        var.bits_per_pixel = bpp;
        if (bpp == 16) {
            var.red = {11, 5, 0};
            var.green = {5, 6, 0};
            var.blue = {0, 5, 0};
        } else {
            var.red = {16, 8, 0};
            var.green = {8, 8, 0};
            var.blue = {0, 8, 0};
        }
        stride = w * bpp / 8;
        fix.line_length = stride;
        fix.smem_len = stride * h;
        heap.assign(fix.smem_len, 0);
        mem = heap.data();
        len = heap.size();
        orig = var;
        printf("fb in memory %dx%d bpp %d, present is a memcpy\n", w, h, bpp);
        return true;
    }

    bool open(bool verbose)
    {
        const char* path = getenv("DB_FB") ? getenv("DB_FB") : "/dev/fb0";
        if (!strncmp(path, "mem:", 4))
            return open_mem(path);
        fd = ::open(path, O_RDWR);
        if (fd < 0) {
            perror(path);
            return false;
        }
        ioctl(fd, FBIOGET_VSCREENINFO, &var);
        ioctl(fd, FBIOGET_FSCREENINFO, &fix);
        orig = var;
        w = var.xres;
        h = var.yres;
        bpp = var.bits_per_pixel;
        stride = fix.line_length;
        if (verbose) {
            printf("fb id '%s' %dx%d virtual %dx%d bpp %d stride %d smem %u\n", fix.id, var.xres, var.yres,
                   var.xres_virtual, var.yres_virtual, bpp, stride, fix.smem_len);
            printf("fb rgba offsets r%u/%u g%u/%u b%u/%u a%u/%u\n", var.red.offset, var.red.length, var.green.offset,
                   var.green.length, var.blue.offset, var.blue.length, var.transp.offset, var.transp.length);
            double total = (double)(var.xres + var.left_margin + var.right_margin + var.hsync_len) *
                           (var.yres + var.upper_margin + var.lower_margin + var.vsync_len);
            if (var.pixclock && total > 0)
                printf("fb pixclock %u ps, timing refresh %.2f Hz\n", var.pixclock, 1e12 / (var.pixclock * total));
            else
                printf("fb pixclock %u ps, refresh unknown from timings\n", var.pixclock);
            printf("fb size %d mm x %d mm\n", var.width, var.height);
        }
        g_fb = this;
        if (var.yres_virtual < (unsigned)(2 * h) && fix.smem_len >= (unsigned)(stride * 2 * h)) {
            fb_var_screeninfo v = var;
            v.yres_virtual = 2 * h;
            if (ioctl(fd, FBIOPUT_VSCREENINFO, &v) == 0) {
                ioctl(fd, FBIOGET_VSCREENINFO, &var);
                ioctl(fd, FBIOGET_FSCREENINFO, &fix);
                stride = fix.line_length;
            }
        }
        if (var.yres_virtual >= (unsigned)(2 * h) && fix.smem_len >= (unsigned)(stride * 2 * h)) {
            fb_var_screeninfo v = var;
            v.yoffset = h;
            if (ioctl(fd, FBIOPAN_DISPLAY, &v) == 0) {
                v.yoffset = 0;
                ioctl(fd, FBIOPAN_DISPLAY, &v);
                var.yoffset = 0;
                pan = true;
            }
        }
        uint32_t z = 0;
        vsync = ioctl(fd, FBIO_WAITFORVSYNC, &z) == 0;
        len = fix.smem_len;
        mem = (uint8_t*)mmap(nullptr, len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        if (mem == MAP_FAILED) {
            perror("mmap fb");
            mem = nullptr;
            close();
            return false;
        }
        if (verbose)
            printf("fb double buffer pan %s, FBIO_WAITFORVSYNC %s\n", pan ? "yes" : "no", vsync ? "yes" : "no");
        return true;
    }

    void present_cw(uint8_t* dst, const void* buf)
    {
        int mw = h, mh = w, bypp = bpp / 8;
        const int T = 16;
        for (int my0 = 0; my0 < mh; my0 += T)
            for (int mx0 = 0; mx0 < mw; mx0 += T) {
                int my1 = std::min(my0 + T, mh), mx1 = std::min(mx0 + T, mw);
                for (int my = my0; my < my1; my++) {
                    int px = w - 1 - my;
                    if (bypp == 4) {
                        uint32_t* d = (uint32_t*)(dst + (size_t)my * mw * 4);
                        const uint32_t* sp = (const uint32_t*)buf + px;
                        for (int mx = mx0; mx < mx1; mx++)
                            d[mx] = sp[(size_t)mx * w];
                    } else {
                        uint16_t* d = (uint16_t*)(dst + (size_t)my * mw * 2);
                        const uint16_t* sp = (const uint16_t*)buf + px;
                        for (int mx = mx0; mx < mx1; mx++)
                            d[mx] = sp[(size_t)mx * w];
                    }
                }
            }
    }

    void present(const void* buf, bool wait)
    {
        int target = pan ? (page ^ 1) : 0;
        uint8_t* dst = mem + (size_t)target * h * stride;
        size_t row = (size_t)w * bpp / 8;
        if (direct)
            ;
        else if (rotate)
            present_cw(dst, buf);
        else if ((int)row == stride)
            memcpy(dst, buf, row * h);
        else
            for (int y = 0; y < h; y++)
                memcpy(dst + (size_t)y * stride, (const uint8_t*)buf + y * row, row);
        if (pan) {
            var.yoffset = target * h;
            ioctl(fd, FBIOPAN_DISPLAY, &var);
            page = target;
        } else if (kick) {
            var.yoffset = 0;
            ioctl(fd, FBIOPAN_DISPLAY, &var);
        }
        if (vsync && wait && !pan_blocks) {
            uint32_t z = 0;
            ioctl(fd, FBIO_WAITFORVSYNC, &z);
        }
    }

    void restore()
    {
        if (fd < 0)
            return;
        fb_var_screeninfo v = orig;
        ioctl(fd, FBIOPUT_VSCREENINFO, &v);
        v = orig;
        ioctl(fd, FBIOPAN_DISPLAY, &v);
    }

    void close()
    {
        if (fd < 0) {
            heap.clear();
            mem = nullptr;
            return;
        }
        restore();
        if (mem)
            munmap(mem, len);
        ::close(fd);
        fd = -1;
        g_fb = nullptr;
    }
};

static void on_signal(int sig)
{
    if (g_fb)
        g_fb->restore();
    _exit(128 + sig);
}

struct Fmt {
    int ro, go, bo, rl, gl, bl;
};
static Fmt g_fmt;

template <typename P> static P pack(int r, int g, int b)
{
    return (P)(((uint32_t)(r >> (8 - g_fmt.rl)) << g_fmt.ro) | ((uint32_t)(g >> (8 - g_fmt.gl)) << g_fmt.go) |
               ((uint32_t)(b >> (8 - g_fmt.bl)) << g_fmt.bo));
}

template <typename P> static inline P blend(P d, P s, int a);

template <> inline uint16_t blend(uint16_t d, uint16_t s, int a)
{
    a >>= 3;
    uint32_t x = (d | ((uint32_t)d << 16)) & 0x07E0F81F;
    uint32_t y = (s | ((uint32_t)s << 16)) & 0x07E0F81F;
    x = ((((y - x) * a) >> 5) + x) & 0x07E0F81F;
    return (uint16_t)(x | (x >> 16));
}

template <> inline uint32_t blend(uint32_t d, uint32_t s, int a)
{
    uint32_t rb = d & 0xFF00FF, g = d & 0xFF00;
    rb = (rb + ((((s & 0xFF00FF) - rb) * a) >> 8)) & 0xFF00FF;
    g = (g + ((((s & 0xFF00) - g) * a) >> 8)) & 0xFF00;
    return rb | g | (d & 0xFF000000);
}

template <typename P> struct Canvas {
    int w, h;
    std::vector<P> own;
    P* base;
    Canvas(int w_, int h_) : w(w_), h(h_), own((size_t)w_ * h_), base(own.data()) {}
    Canvas(int w_, int h_, P* ext) : w(w_), h(h_), base(ext) {}
    Canvas(const Canvas&) = delete;
    Canvas& operator=(const Canvas&) = delete;
    P* data() { return base; }
    const P* data() const { return base; }
    size_t size() const { return (size_t)w * h; }
    P* row(int y) { return base + (size_t)y * w; }
    void fill(P c) { std::fill(base, base + size(), c); }
    void rect(int x, int y, int rw, int rh, P c)
    {
        int x0 = std::max(x, 0), y0 = std::max(y, 0), x1 = std::min(x + rw, w), y1 = std::min(y + rh, h);
        for (int j = y0; j < y1; j++)
            std::fill(row(j) + x0, row(j) + x1, c);
    }
    void blit(const P* src, int sw, int sh, int x, int y)
    {
        int x0 = std::max(x, 0), y0 = std::max(y, 0), x1 = std::min(x + sw, w), y1 = std::min(y + sh, h);
        if (x0 >= x1)
            return;
        for (int j = y0; j < y1; j++)
            memcpy(row(j) + x0, src + (size_t)(j - y) * sw + (x0 - x), (x1 - x0) * sizeof(P));
    }
};

struct Glyph {
    int w = 0, h = 0, xoff = 0, yoff = 0, adv = 0;
    std::vector<uint8_t> a;
};

struct Font {
    Glyph g[95];
    int ascent = 0;
};

static bool load_font(Font& f, const std::vector<uint8_t>& ttf, float px)
{
    stbtt_fontinfo info;
    int off = ttf.empty() ? -1 : stbtt_GetFontOffsetForIndex(ttf.data(), 0);
    if (off < 0 || !stbtt_InitFont(&info, ttf.data(), off))
        return false;
    float sc = stbtt_ScaleForPixelHeight(&info, px);
    int asc, desc, gap;
    stbtt_GetFontVMetrics(&info, &asc, &desc, &gap);
    f.ascent = (int)lroundf(asc * sc);
    for (int c = 32; c < 127; c++) {
        int adv, lsb, x0, y0, x1, y1;
        stbtt_GetCodepointHMetrics(&info, c, &adv, &lsb);
        stbtt_GetCodepointBitmapBox(&info, c, sc, sc, &x0, &y0, &x1, &y1);
        Glyph& g = f.g[c - 32];
        g.w = x1 - x0;
        g.h = y1 - y0;
        g.xoff = x0;
        g.yoff = y0;
        g.adv = (int)lroundf(adv * sc);
        g.a.assign((size_t)std::max(g.w, 0) * std::max(g.h, 0), 0);
        if (g.w > 0 && g.h > 0)
            stbtt_MakeCodepointBitmap(&info, g.a.data(), g.w, g.h, g.w, sc, sc, c);
    }
    return true;
}

template <typename P> static int draw_text(Canvas<P>& c, int x, int base, const char* s, const Font& f, P col)
{
    for (; *s && x < c.w; s++) {
        int ch = (unsigned char)*s;
        if (ch < 32 || ch > 126)
            ch = '?';
        const Glyph& g = f.g[ch - 32];
        int gx = x + g.xoff, gy = base + g.yoff;
        if (g.w <= 0 || g.h <= 0) {
            x += g.adv;
            continue;
        }
        for (int j = 0; j < g.h; j++) {
            int y = gy + j;
            if (y < 0 || y >= c.h)
                continue;
            P* r = c.row(y);
            const uint8_t* a = &g.a[(size_t)j * g.w];
            int i0 = std::max(0, -gx), i1 = std::min(g.w, c.w - gx);
            for (int i = i0; i < i1; i++) {
                int v = a[i];
                if (!v)
                    continue;
                r[gx + i] = v >= 250 ? col : blend<P>(r[gx + i], col, v + 1);
            }
        }
        x += g.adv;
    }
    return x;
}

template <typename P> static std::vector<P> make_thumb(const uint8_t* rgb, int w, int h, int size, int tint)
{
    std::vector<P> t((size_t)size * size);
    for (int y = 0; y < size; y++)
        for (int x = 0; x < size; x++) {
            if (rgb) {
                const uint8_t* p = rgb + ((size_t)(y * h / size) * w + (x * w / size)) * 3;
                t[(size_t)y * size + x] = pack<P>((p[0] + tint) & 255, p[1], (p[2] + 255 - tint) & 255);
            } else {
                t[(size_t)y * size + x] = pack<P>((x * 255 / size + tint) & 255, y * 255 / size, tint);
            }
        }
    return t;
}

static const char* kTitles[] = {"Kid A", "In Rainbows", "Homogenic", "Vespertine", "Selected Ambient Works",
                                "Music Has The Right", "Geogaddi", "Untrue", "Dummy", "Mezzanine",
                                "Since I Left You", "Discovery", "Moon Safari", "Lateralus", "Blackwater Park",
                                "The Velvet Underground", "Remain In Light", "Loveless", "Souvlaki", "Disintegration"};
static const char* kArtists[] = {"Radiohead", "Radiohead", "Bjork", "Bjork", "Aphex Twin", "Boards of Canada",
                                 "Boards of Canada", "Burial", "Portishead", "Massive Attack", "The Avalanches",
                                 "Daft Punk", "Air", "Tool", "Opeth", "The Velvet Underground", "Talking Heads",
                                 "My Bloody Valentine", "Slowdive", "The Cure"};

template <typename P> struct Scene {
    Font big, title, sub;
    std::vector<P> thumb[4];
    int tsz = 0, rowh = 0, top = 0, pad = 0;
    float u = 1;
    P bg, fg, dim;
    double font_ms = 0, art_ms = 0;
    bool fonts_ok = false;

    void init(int w, int h, const char* fontdir, const char* art)
    {
        u = h >= w ? std::min(w / 272.f, h / 480.f) : std::min(w / 480.f, h / 272.f);
        tsz = (int)(48 * u);
        rowh = (int)(64 * u);
        top = (int)(78 * u);
        pad = (int)(12 * u);
        bg = pack<P>(0, 0, 0);
        fg = pack<P>(255, 255, 255);
        dim = pack<P>(150, 150, 150);
        double t0 = now();
        std::string d = fontdir;
        std::vector<uint8_t> sl = read_file((d + "/selawksl.ttf").c_str());
        std::vector<uint8_t> rg = read_file((d + "/selawk.ttf").c_str());
        fonts_ok = load_font(big, sl, 46 * u) && load_font(title, sl, 22 * u) && load_font(sub, rg, 14 * u);
        font_ms = (now() - t0) * 1000;
        t0 = now();
        int iw = 0, ih = 0, n = 0;
        uint8_t* img = art ? stbi_load(art, &iw, &ih, &n, 3) : nullptr;
        for (int i = 0; i < 4; i++)
            thumb[i] = make_thumb<P>(img, iw, ih, tsz, i * 60);
        art_ms = (now() - t0) * 1000;
        if (img)
            stbi_image_free(img);
        printf("scene u %.3f, fonts %s in %.1f ms, art %s in %.1f ms (decode + 4 thumbs %dpx)\n", u,
               fonts_ok ? "ok" : "MISSING", font_ms, img ? "ok" : "generated", art_ms, tsz);
    }

    void list(Canvas<P>& c, int scroll, int variant)
    {
        c.fill(bg);
        int n = sizeof kTitles / sizeof *kTitles;
        int first = std::max(0, (scroll - top) / rowh - 1);
        for (int i = first;; i++) {
            int y = top + i * rowh - scroll;
            if (y >= c.h)
                break;
            if (y + rowh < 0)
                continue;
            int k = (i + variant * 7) % n;
            c.blit(thumb[k & 3].data(), tsz, tsz, pad, y);
            int tx = pad + tsz + (int)(10 * u);
            draw_text(c, tx, y + (int)(22 * u), kTitles[k], title, fg);
            draw_text(c, tx, y + (int)(42 * u), kArtists[k], sub, dim);
        }
        c.rect(0, 0, c.w, top - (int)(4 * u), bg);
        draw_text(c, pad - (int)(2 * u), (int)(52 * u), variant ? "artists" : "albums", big, fg);
    }
};

template <typename P> struct Turnstile {
    std::vector<int> ucol, base, kfp;
    void draw(Canvas<P>& dst, const Canvas<P>& src, double theta, P bg)
    {
        int W = dst.w, H = dst.h;
        ucol.resize(W);
        base.resize(W);
        kfp.resize(W);
        dst.fill(bg);
        double d = 2.3 * W, cx = W / 2.0, cy = H / 2.0, s = sin(theta), co = cos(theta);
        int x0 = W, x1 = 0;
        for (int x = 0; x < W; x++) {
            double den = d * co - (x - cx) * s;
            double u = den > 1e-6 ? x * d / den : -1;
            if (u < 0 || u >= W) {
                ucol[x] = -1;
                continue;
            }
            double invk = (d + u * s) / d;
            ucol[x] = (int)u;
            kfp[x] = (int)(invk * 65536);
            base[x] = (int)((cy - cy * invk) * 65536);
            x0 = std::min(x0, x);
            x1 = std::max(x1, x + 1);
        }
        for (int y = 0; y < H; y++) {
            P* dr = dst.row(y);
            for (int x = x0; x < x1; x++) {
                int u = ucol[x];
                if (u < 0)
                    continue;
                int sy = (base[x] + y * kfp[x]) >> 16;
                if ((unsigned)sy < (unsigned)H)
                    dr[x] = src.data()[(size_t)sy * W + u];
            }
        }
    }
};

struct Audio {
    const char* fifo = nullptr;
    const char* flac = nullptr;
    std::atomic<bool> stop{false};
    double cpu = 0;
    uint64_t frames = 0;
    unsigned rate = 0, bits = 0, ch = 0;
    int err = 0;
};

static void* audio_main(void* p)
{
    Audio* a = (Audio*)p;
    if (getenv("DB_AUDIO_RT")) {
        sched_param sp{};
        sp.sched_priority = 10;
        if (pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp))
            printf("audio: SCHED_FIFO failed\n");
    }
    int fd = -1;
    double deadline = now() + 5;
    while ((fd = open(a->fifo, O_WRONLY | O_NONBLOCK)) < 0 && errno == ENXIO && now() < deadline && !a->stop)
        usleep(10000);
    if (fd < 0) {
        a->err = errno ? errno : -2;
        return nullptr;
    }
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) & ~O_NONBLOCK);
    drflac* f = drflac_open_file(a->flac, nullptr);
    if (!f) {
        a->err = -1;
        close(fd);
        return nullptr;
    }
    a->rate = f->sampleRate;
    a->bits = f->bitsPerSample;
    a->ch = f->channels;
    bool s16 = a->bits <= 16;
    std::vector<int16_t> b16(4096 * a->ch);
    std::vector<int32_t> b32(4096 * a->ch);
    double c0 = cpu_clock(CLOCK_THREAD_CPUTIME_ID);
    while (!a->stop) {
        drflac_uint64 n = s16 ? drflac_read_pcm_frames_s16(f, 4096, b16.data())
                              : drflac_read_pcm_frames_s32(f, 4096, b32.data());
        if (n == 0) {
            if (!drflac_seek_to_pcm_frame(f, 0)) {
                a->err = -3;
                break;
            }
            continue;
        }
        a->frames += n;
        const char* buf = s16 ? (const char*)b16.data() : (const char*)b32.data();
        size_t len = n * a->ch * (s16 ? 2 : 4);
        while (len) {
            ssize_t w = write(fd, buf, len);
            if (w < 0) {
                if (errno == EINTR)
                    continue;
                a->err = errno;
                a->stop = true;
                break;
            }
            buf += w;
            len -= w;
        }
    }
    a->cpu = cpu_clock(CLOCK_THREAD_CPUTIME_ID) - c0;
    drflac_close(f);
    close(fd);
    return nullptr;
}

static double ease_in(double x) { return x * x * x; }
static double ease_out(double x) { return 1 - (1 - x) * (1 - x) * (1 - x); }

template <typename P>
static int run_render(Fb& fb, const std::string& test, double secs, bool capped, const char* fifo, const char* flac)
{
    const char* fontdir = getenv("DB_FONTS") ? getenv("DB_FONTS") : "./fonts";
    const char* art = getenv("DB_ART") ? getenv("DB_ART") : "./art600.jpg";
    static const char* kTests[] = {"fill", "list", "turnstile", "fade"};
    if (std::find_if(std::begin(kTests), std::end(kTests), [&](const char* t) { return test == t; }) == std::end(kTests)) {
        printf("unknown test %s\n", test.c_str());
        return 1;
    }
    double budget = 1.0 / 60;
    if (fb.vsync) {
        uint32_t z = 0;
        ioctl(fb.fd, FBIO_WAITFORVSYNC, &z);
        double t0 = now();
        for (int i = 0; i < 10; i++)
            ioctl(fb.fd, FBIO_WAITFORVSYNC, &z);
        double measured = (now() - t0) / 10;
        if (measured >= 0.005)
            budget = measured;
        else {
            printf("vsync interval %.3f ms is implausible, using 16.67 ms\n", measured * 1000);
            fb.vsync = false;
        }
    }
    if (fb.pan) {
        double t0 = now();
        for (int i = 0; i < 6; i++) {
            fb.var.yoffset = (i & 1) * fb.h;
            ioctl(fb.fd, FBIOPAN_DISPLAY, &fb.var);
        }
        fb.var.yoffset = 0;
        ioctl(fb.fd, FBIOPAN_DISPLAY, &fb.var);
        fb.page = 0;
        fb.pan_blocks = (now() - t0) / 7 >= budget * 0.7;
    }
    fb.rotate = getenv("DB_ROTATE") && fb.fd >= 0 && !fb.pan;
    fb.kick = getenv("DB_KICK") && fb.fd >= 0 && !fb.pan;
    if (fb.kick) {
        fb.var.yoffset = 0;
        double t0 = now();
        int rc = ioctl(fb.fd, FBIOPAN_DISPLAY, &fb.var);
        int err = rc ? errno : 0;
        double t1 = now();
        for (int i = 0; i < 10; i++)
            ioctl(fb.fd, FBIOPAN_DISPLAY, &fb.var);
        printf("pan kick: rc %d errno %d, first %.3f ms, next 10 avg %.3f ms\n", rc, err, (t1 - t0) * 1000,
               (now() - t1) * 100);
    }
    fb.direct = !fb.rotate && getenv("DB_DIRECT") && !fb.pan && fb.stride == fb.w * (int)sizeof(P);
    Canvas<P> back = fb.direct ? Canvas<P>(fb.w, fb.h, (P*)fb.mem) : Canvas<P>(fb.w, fb.h);
    Canvas<P> pageA(fb.w, fb.h), pageB(fb.w, fb.h);
    Scene<P> sc;
    sc.init(fb.w, fb.h, fontdir, art);
    sc.list(pageA, 0, 0);
    sc.list(pageB, 0, 1);
    Turnstile<P> ts;

    Audio au;
    pthread_t at{};
    bool audio = fifo && flac;
    if (audio) {
        au.fifo = fifo;
        au.flac = flac;
        if (pthread_create(&at, nullptr, audio_main, &au)) {
            printf("audio: pthread_create failed\n");
            audio = false;
        }
    }

    Stats render, present, frame;
    int missed = 0, frames = 0;
    double start = now(), prev = start, next = start, cpu0 = cpu_clock(CLOCK_PROCESS_CPUTIME_ID);
    int maxscroll = 20 * sc.rowh;
    while (true) {
        double t = now() - start;
        if (t >= secs)
            break;
        double t0 = now();
        if (test == "fill") {
            back.fill(pack<P>((frames * 3) & 255, (frames * 5) & 255, (frames * 7) & 255));
        } else if (test == "list") {
            int s = (int)fmod(t * 600 * sc.u, maxscroll);
            sc.list(back, s, 0);
        } else if (test == "turnstile") {
            double ph = fmod(t * 1000, 600);
            if (ph < 250)
                ts.draw(back, pageA, 80 * M_PI / 180 * ease_in(ph / 250), sc.bg);
            else
                ts.draw(back, pageB, 80 * M_PI / 180 * (1 - ease_out((ph - 250) / 350)), sc.bg);
        } else if (test == "fade") {
            double ph = fmod(t * 1000, 300) / 300;
            int a = (int)(ph * 256);
            P* d = back.data();
            const P* x = pageA.data();
            const P* y = pageB.data();
            size_t n = back.size();
            for (size_t i = 0; i < n; i++)
                d[i] = blend<P>(x[i], y[i], a);
        }
        double t1 = now();
        fb.present(back.data(), capped);
        double t2 = now();
        render.add((t1 - t0) * 1000);
        present.add((t2 - t1) * 1000);
        if (frames)
            frame.add((t2 - prev) * 1000);
        if (frames && t2 - prev > budget * 1.25)
            missed++;
        prev = t2;
        frames++;
        if (capped && !fb.vsync) {
            next += budget;
            if (next < now())
                next = now();
            timespec ts2;
            ts2.tv_sec = (time_t)next;
            ts2.tv_nsec = (long)((next - ts2.tv_sec) * 1e9);
            clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts2, nullptr);
        }
    }
    double wall = now() - start, cpu = cpu_clock(CLOCK_PROCESS_CPUTIME_ID) - cpu0;
    if (audio) {
        au.stop = true;
        pthread_join(at, nullptr);
    }
    bool audio_ok = audio && au.err == 0 && au.frames > 0;
    printf("RESULT %s %s%s: %d frames in %.2f s = %.1f fps, frame budget %.2f ms, frames over budget x1.25: %d, "
           "process cpu %.0f%%, rss %ld kB, pan %s, vsync ioctl %s%s%s\n",
           test.c_str(), capped ? "capped" : "uncapped", audio ? (audio_ok ? " +audio" : " +audio FAILED") : "", frames,
           wall, frames / wall, budget * 1000, missed, 100 * cpu / wall, rss_kb(),
           fb.pan ? (fb.pan_blocks ? "blocks" : "async") : "none", fb.vsync ? "yes" : "no",
           fb.direct ? ", drawn in place" : fb.rotate ? ", rotated copy" : "", fb.kick ? ", pan kick" : "");
    render.print("render");
    present.print("present");
    frame.print("frame");
    if (audio)
        printf("  audio %u Hz %u bit %u ch, decoded %.2f s of audio in %.2f s wall, decode cpu %.1f%%, err %d\n",
               au.rate, au.bits, au.ch, au.rate ? (double)au.frames / au.rate : 0, wall, 100 * au.cpu / wall,
               au.err);
    return 0;
}

static int cmd_info()
{
    printf("== /proc/version\n");
    print_file("/proc/version", {});
    printf("== /proc/cpuinfo\n");
    print_file("/proc/cpuinfo", {"system type", "cpu model", "BogoMIPS", "isa", "ASEs", "processor", "Features"});
    printf("== /proc/meminfo\n");
    print_file("/proc/meminfo", {"MemTotal", "MemFree", "MemAvailable", "Buffers", "Cached:", "SwapTotal"});
    printf("== cpufreq\n");
    const char* cf[] = {"scaling_governor", "scaling_cur_freq", "scaling_min_freq", "scaling_max_freq",
                        "cpuinfo_max_freq", "scaling_available_frequencies"};
    for (const char* n : cf) {
        std::string p = std::string("/sys/devices/system/cpu/cpu0/cpufreq/") + n;
        printf("  %s: %s\n", n, read_line(p.c_str()).c_str());
    }
    printf("== fb\n");
    Fb fb;
    if (!fb.open(true))
        return 1;
    if (fb.vsync) {
        uint32_t z = 0;
        ioctl(fb.fd, FBIO_WAITFORVSYNC, &z);
        double t0 = now();
        for (int i = 0; i < 60; i++)
            ioctl(fb.fd, FBIO_WAITFORVSYNC, &z);
        printf("fb vsync interval %.3f ms\n", (now() - t0) * 1000 / 60);
    }
    if (fb.pan) {
        double t0 = now();
        for (int i = 0; i < 60; i++) {
            fb.var.yoffset = (i & 1) * fb.h;
            ioctl(fb.fd, FBIOPAN_DISPLAY, &fb.var);
        }
        printf("fb pan ioctl avg %.3f ms (blocking pan waits for vsync if near 16 ms)\n", (now() - t0) * 1000 / 60);
    }
    fb.close();
    return 0;
}

static int cmd_decode(const char* path)
{
    drflac* f = drflac_open_file(path, nullptr);
    if (!f) {
        printf("decode: cannot open %s\n", path);
        return 1;
    }
    std::vector<int32_t> b(4096 * f->channels);
    uint64_t total = 0;
    double t0 = now(), c0 = cpu_clock(CLOCK_PROCESS_CPUTIME_ID);
    while (drflac_uint64 n = drflac_read_pcm_frames_s32(f, 4096, b.data()))
        total += n;
    double wall = now() - t0, cpu = cpu_clock(CLOCK_PROCESS_CPUTIME_ID) - c0;
    double dur = (double)total / f->sampleRate;
    printf("RESULT decode %s: %u Hz %u bit %u ch, %.1f s audio in %.2f s wall (%.1fx realtime, %.1f%% of one core)\n",
           path, f->sampleRate, f->bitsPerSample, f->channels, dur, wall, dur / wall, 100 * cpu / dur);
    drflac_close(f);
    return 0;
}

static int cmd_jpeg(const char* path)
{
    std::vector<uint8_t> d = read_file(path);
    if (d.empty()) {
        printf("jpeg: cannot read %s\n", path);
        return 1;
    }
    Stats s;
    int w = 0, h = 0, n = 0;
    for (int i = 0; i < 5; i++) {
        double t0 = now();
        uint8_t* img = stbi_load_from_memory(d.data(), (int)d.size(), &w, &h, &n, 3);
        s.add((now() - t0) * 1000);
        if (!img) {
            printf("jpeg: decode failed\n");
            return 1;
        }
        stbi_image_free(img);
    }
    printf("RESULT jpeg %s %dx%d %zu bytes:\n", path, w, h, d.size());
    s.print("decode");
    return 0;
}

static int cmd_touch(double secs)
{
    std::vector<int> fds;
    DIR* dir = opendir("/dev/input");
    if (!dir) {
        perror("/dev/input");
        return 1;
    }
    while (dirent* e = readdir(dir)) {
        if (strncmp(e->d_name, "event", 5))
            continue;
        std::string p = std::string("/dev/input/") + e->d_name;
        int fd = open(p.c_str(), O_RDONLY | O_NONBLOCK);
        if (fd < 0)
            continue;
        char name[128] = "?";
        ioctl(fd, EVIOCGNAME(sizeof name), name);
        int clk = CLOCK_MONOTONIC;
        int clk_ok = ioctl(fd, EVIOCSCLOCKID, &clk) == 0;
        printf("input %s '%s' monotonic clock %s\n", p.c_str(), name, clk_ok ? "yes" : "no");
        fds.push_back(fd);
    }
    closedir(dir);
    std::vector<pollfd> pf;
    for (int fd : fds)
        pf.push_back({fd, POLLIN, 0});
    Stats lat;
    int events = 0;
    double end = now() + secs;
    while (now() < end) {
        int r = poll(pf.data(), pf.size(), 100);
        if (r <= 0)
            continue;
        double t = now();
        for (auto& p : pf) {
            if (!(p.revents & POLLIN))
                continue;
            input_event ev;
            while (read(p.fd, &ev, sizeof ev) == sizeof ev) {
                if (ev.type == EV_SYN)
                    continue;
                double et = ev.input_event_sec + ev.input_event_usec * 1e-6;
                if (ev.type == EV_KEY || (ev.type == EV_ABS && (ev.code == ABS_MT_POSITION_X || ev.code == ABS_X))) {
                    lat.add((t - et) * 1000);
                    events++;
                }
                if (ev.type == EV_KEY)
                    printf("  key code %d value %d\n", ev.code, ev.value);
            }
        }
    }
    printf("RESULT touch: %d events\n", events);
    lat.print("evt->read");
    return 0;
}

static double time_ms(int iters, const std::function<void()>& fn)
{
    fn();
    double t0 = now();
    for (int i = 0; i < iters; i++)
        fn();
    return (now() - t0) * 1000 / iters;
}

static void fb_copy_tests(int fd, const char* label)
{
    fb_var_screeninfo var{};
    fb_fix_screeninfo fix{};
    ioctl(fd, FBIOGET_VSCREENINFO, &var);
    ioctl(fd, FBIOGET_FSCREENINFO, &fix);
    size_t frame = (size_t)fix.line_length * var.yres;
    uint8_t* mem = (uint8_t*)mmap(nullptr, fix.smem_len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (mem == MAP_FAILED) {
        printf("  %s: mmap failed errno %d\n", label, errno);
        return;
    }
    std::vector<uint32_t> srcw(frame / 4), dstw(frame / 4);
    for (size_t i = 0; i < srcw.size(); i++)
        srcw[i] = (uint32_t)(i * 2654435761u);
    uint8_t* src = (uint8_t*)srcw.data();
    uint8_t* dst = (uint8_t*)dstw.data();
    uint8_t* fbp = mem + (size_t)var.yoffset * fix.line_length;
    size_t band = (size_t)fix.line_length * 64;
    printf("  %s: %ux%u bpp %u stride %u frame %zu bytes\n", label, var.xres, var.yres, var.bits_per_pixel,
           fix.line_length, frame);
    printf("    ram to ram memcpy    %6.2f ms\n", time_ms(20, [&] { memcpy(dst, src, frame); }));
    printf("    ram to fb memcpy     %6.2f ms\n", time_ms(20, [&] { memcpy(fbp, src, frame); }));
    printf("    ram to fb words      %6.2f ms\n", time_ms(20, [&] {
               volatile uint32_t* d = (volatile uint32_t*)fbp;
               const uint32_t* s = srcw.data();
               for (size_t i = 0; i < frame / 4; i++)
                   d[i] = s[i];
           }));
    printf("    fb memset            %6.2f ms\n", time_ms(20, [&] { memset(fbp, 0, frame); }));
    printf("    fb to ram memcpy     %6.2f ms\n", time_ms(5, [&] { memcpy(dst, fbp, frame); }));
    printf("    64 rows ram to fb    %6.2f ms\n", time_ms(50, [&] { memcpy(fbp, src, band); }));
    munmap(mem, fix.smem_len);
}

static int cmd_fbtest()
{
    Fb fb;
    fb.fd = ::open("/dev/fb0", O_RDWR);
    if (fb.fd < 0) {
        perror("/dev/fb0");
        return 1;
    }
    ioctl(fb.fd, FBIOGET_VSCREENINFO, &fb.orig);
    g_fb = &fb;
    fb_copy_tests(fb.fd, "native");

    fb_var_screeninfo v = fb.orig;
    unsigned want = v.yres * 2;
    v.yres_virtual = want;
    int rc = ioctl(fb.fd, FBIOPUT_VSCREENINFO, &v);
    int err = rc ? errno : 0;
    fb_var_screeninfo got{};
    ioctl(fb.fd, FBIOGET_VSCREENINFO, &got);
    printf("  yres_virtual %u: put rc %d errno %d, now virtual %ux%u\n", want, rc, err, got.xres_virtual,
           got.yres_virtual);
    if (got.yres_virtual >= got.yres * 2) {
        got.yoffset = got.yres;
        double t0 = now();
        rc = ioctl(fb.fd, FBIOPAN_DISPLAY, &got);
        err = rc ? errno : 0;
        printf("  pan to %u: rc %d errno %d in %.3f ms\n", got.yoffset, rc, err, (now() - t0) * 1000);
        got.yoffset = 0;
        ioctl(fb.fd, FBIOPAN_DISPLAY, &got);
    }
    fb.restore();

    v = fb.orig;
    v.bits_per_pixel = 16;
    v.red = {11, 5, 0};
    v.green = {5, 6, 0};
    v.blue = {0, 5, 0};
    v.transp = {0, 0, 0};
    rc = ioctl(fb.fd, FBIOPUT_VSCREENINFO, &v);
    err = rc ? errno : 0;
    ioctl(fb.fd, FBIOGET_VSCREENINFO, &got);
    printf("  bpp 16: put rc %d errno %d, now bpp %u r%u/%u g%u/%u b%u/%u\n", rc, err, got.bits_per_pixel,
           got.red.offset, got.red.length, got.green.offset, got.green.length, got.blue.offset, got.blue.length);
    if (rc == 0 && got.bits_per_pixel == 16)
        fb_copy_tests(fb.fd, "16 bpp");
    fb.restore();
    ioctl(fb.fd, FBIOGET_VSCREENINFO, &got);
    printf("  restored: bpp %u virtual %ux%u yoffset %u\n", got.bits_per_pixel, got.xres_virtual, got.yres_virtual,
           got.yoffset);
    ::close(fb.fd);
    g_fb = nullptr;
    return 0;
}

int main(int argc, char** argv)
{
    signal(SIGPIPE, SIG_IGN);
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    signal(SIGHUP, on_signal);
    setvbuf(stdout, nullptr, _IOLBF, 0);
    if (argc < 2) {
        printf("usage: dapbench info | fbtest | decode F.flac | jpeg F.jpg | touch SECS |"
               " render fill|list|turnstile|fade SECS CAPPED [FIFO F.flac]\n");
        return 2;
    }
    std::string cmd = argv[1];
    if (cmd == "info")
        return cmd_info();
    if (cmd == "fbtest")
        return cmd_fbtest();
    if (cmd == "decode" && argc > 2)
        return cmd_decode(argv[2]);
    if (cmd == "jpeg" && argc > 2)
        return cmd_jpeg(argv[2]);
    if (cmd == "touch" && argc > 2)
        return cmd_touch(atof(argv[2]));
    if (cmd == "render" && argc > 4) {
        Fb fb;
        if (!fb.open(false))
            return 1;
        g_fmt = {(int)fb.var.red.offset,   (int)fb.var.green.offset, (int)fb.var.blue.offset,
                 (int)fb.var.red.length,   (int)fb.var.green.length, (int)fb.var.blue.length};
        const char* fifo = argc > 6 ? argv[5] : nullptr;
        const char* flac = argc > 6 ? argv[6] : nullptr;
        int rc;
        const fb_var_screeninfo& v = fb.var;
        bool ok16 = fb.bpp == 16 && v.red.length == 5 && v.green.length == 6 && v.blue.length == 5 && v.green.offset == 5;
        bool ok32 = fb.bpp == 32 && v.red.length == 8 && v.green.length == 8 && v.blue.length == 8 && v.green.offset == 8 &&
                    (v.red.offset == 0 || v.red.offset == 16) && (v.blue.offset == 0 || v.blue.offset == 16);
        if (!ok16 && !ok32) {
            printf("unsupported pixel format: %d bpp r%u/%u g%u/%u b%u/%u\n", fb.bpp, v.red.offset, v.red.length,
                   v.green.offset, v.green.length, v.blue.offset, v.blue.length);
            fb.close();
            return 1;
        }
        if (ok16)
            rc = run_render<uint16_t>(fb, argv[2], atof(argv[3]), atoi(argv[4]), fifo, flac);
        else
            rc = run_render<uint32_t>(fb, argv[2], atof(argv[3]), atoi(argv[4]), fifo, flac);
        fb.close();
        return rc;
    }
    printf("bad args\n");
    return 2;
}
