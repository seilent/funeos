#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <dirent.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <linux/input.h>
#include <poll.h>
#include <string>
#include <sys/inotify.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <vector>

#include "../board/board.h"
#ifdef FD_DRM
#include <drm/drm.h>
#include <drm/drm_fourcc.h>
#include <drm/drm_mode.h>

#include "../gfx/drmpick.h"
#endif
#include "../gfx/fblayout.h"
#include "../gfx/rscratch.h"
#ifndef FD_ALSA
#include "../gfx/png.h"
#endif
#include "stb_truetype.h"

namespace {

fb_var_screeninfo var;
fb_fix_screeninfo fix;
uint8_t* mem = nullptr;
stbtt_fontinfo font;
int pages = 0;
int screen_w = 0, screen_h = 0;
int above = 1;
bool rotated = fd::board::kFbRotated;

constexpr int kChordKeys[] = {fd::board::kKeyPlay, fd::board::kKeyVolDown};
static_assert(fd::board::kKeyPlay <= KEY_MAX && fd::board::kKeyVolDown <= KEY_MAX, "the chord keys fit the key bitmap");

unsigned channel(int v, const fb_bitfield& f)
{
    unsigned u = (unsigned)v;
    return (f.length > 8 ? u << (f.length - 8) : u >> (8 - f.length)) << f.offset;
}

void put(int page, int x, int y, int v)
{
    if (x < 0 || y < 0 || x >= screen_w || y >= screen_h)
        return;
    size_t bpp = var.bits_per_pixel / 8;
    uint8_t* p = mem + (size_t)page * var.yres * fix.line_length;
    if (rotated)
        p += ((size_t)(screen_w - 1 - x) * screen_h + y) * bpp;
    else
        p += (size_t)y * fix.line_length + (size_t)x * bpp;
    unsigned c = channel(v, var.red) | channel(v, var.green) | channel(v, var.blue);
#if defined(FD_BOARD_A30) || defined(FD_BOARD_A40) || defined(FD_BOARD_A50)
    if (var.transp.length)
        c |= channel(255, var.transp);
#endif
    if (var.bits_per_pixel == 16)
        *(uint16_t*)p = (uint16_t)c;
    else
        *(uint32_t*)p = c;
}

int show(int fb, int lines, char** text)
{
    int margin = screen_w / 16, px = screen_h / 18, step = px * 3 / 2;
    int top = (screen_h - lines * step) / 2;
    float room = (float)screen_w - 2 * margin, full = stbtt_ScaleForPixelHeight(&font, (float)px), body = full;
    std::vector<int> width(lines, 0);
    for (int l = 0; l < lines; l++) {
        int adv, lsb;
        for (const char* c = text[l]; *c; c++) {
            stbtt_GetCodepointHMetrics(&font, (unsigned char)*c, &adv, &lsb);
            width[l] += adv;
        }
        if (l > 0 && width[l] * body > room)
            body = room / (float)width[l];
    }
    constexpr bool kRk = fd::board::kUpdateKind == fd::board::UpdateKind::RkRec;
    constexpr bool kHiddenFirst = kRk || fd::board::kUpdateKind == fd::board::UpdateKind::NwRec;
    uint8_t* const seen = mem;
    std::vector<uint8_t> ahead;
    if (kRk && pages == 1) {
        ahead.resize((size_t)var.yres * fix.line_length);
        mem = ahead.data();
    }
    for (int n = 0; n < pages && n < 2; n++) {
        const int page = kHiddenFirst && pages > 1 ? 1 - n : n;
        memset(mem + (size_t)page * var.yres * fix.line_length, 0, (size_t)var.yres * fix.line_length);
#if defined(FD_BOARD_A30) || defined(FD_BOARD_A40) || defined(FD_BOARD_A50)
        if (var.transp.length)
            for (int y = 0; y < (int)var.yres; y++)
                for (int x = 0; x < (int)var.xres; x++)
                    put(page, x, y, 0);
#endif
        for (int l = 0; l < lines; l++) {
            const char* s = text[l];
            int w = width[l], adv, lsb;
            float scale = l == 0 ? full : body;
            if (w * scale > room)
                scale = room / (float)w;
            int asc, desc, gap;
            stbtt_GetFontVMetrics(&font, &asc, &desc, &gap);
            float x = ((float)screen_w - w * scale) / 2;
            int base = top + l * step + (int)(asc * scale);
            for (const char* c = s; *c; c++) {
                int cp = (unsigned char)*c, gw, gh, ox, oy;
                fd::RasterScope scope;
                unsigned char* g = stbtt_GetCodepointBitmap(&font, scale, scale, cp, &gw, &gh, &ox, &oy);
                for (int y = 0; g && y < gh; y++)
                    for (int i = 0; i < gw; i++)
                        if (g[y * gw + i])
                            put(page, (int)x + ox + i, base + oy + y, g[y * gw + i]);
                stbtt_FreeBitmap(g, nullptr);
                stbtt_GetCodepointHMetrics(&font, cp, &adv, &lsb);
                x += adv * scale;
            }
        }
        if (kHiddenFirst && page == 1 && fb >= 0) {
            var.yoffset = var.yres;
            if (ioctl(fb, FBIOPAN_DISPLAY, &var))
                fprintf(stderr, "fbmsg: pan: %s\n", strerror(errno));
        }
    }
    if (mem != seen) {
        memcpy(seen, mem, ahead.size());
        mem = seen;
    }
    if (fd::board::kFbRotated && fb >= 0) {
        int v = 0;
        if (ioctl(fb, fd::board::kernel().fb_wait, &v))
            fprintf(stderr, "fbmsg: transfer wait: %s\n", strerror(errno));
    }
    var.yoffset = 0;
    return fb < 0 ? 0 : ioctl(fb, FBIOPAN_DISPLAY, &var);
}

#ifdef FD_DRM
void push(int y, int h)
{
#ifdef __aarch64__
    h = std::min(h, screen_h - y);
    const uint8_t* line = mem + (size_t)y * fix.line_length;
    for (const uint8_t* end = line + (size_t)std::max(h, 0) * fix.line_length; line < end; line += 64)
        asm volatile("dc cvac, %0" ::"r"(line) : "memory");
    asm volatile("dsb sy" ::: "memory");
#else
    (void)y;
    (void)h;
#endif
}

void dots(int lines, int lit)
{
    int px = screen_h / 18, step = px * 3 / 2, top = (screen_h - lines * step) / 2;
    int adv, lsb, asc, desc, gap, w, h, ox, oy;
    float scale = stbtt_ScaleForPixelHeight(&font, (float)px);
    stbtt_GetCodepointHMetrics(&font, '.', &adv, &lsb);
    stbtt_GetFontVMetrics(&font, &asc, &desc, &gap);
    fd::RasterScope scope;
    unsigned char* g = stbtt_GetCodepointBitmap(&font, scale, scale, '.', &w, &h, &ox, &oy);
    if (!g)
        return;
    float pitch = adv * scale * 2, x = ((float)screen_w - pitch * 3) / 2 + pitch / 4;
    int base = top + (lines - 1) * step + (int)(asc * scale);
    for (int n = 0; n < 3; n++)
        for (int y = 0; y < h; y++)
            for (int i = 0; i < w; i++)
                put(0, (int)(x + n * pitch) + ox + i, base + oy + y, n < lit ? g[y * w + i] : 0);
    stbtt_FreeBitmap(g, nullptr);
    push(base + oy, h);
}
#endif

int64_t now_ms()
{
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

bool gone(long pid)
{
    char path[64], b[256] = "";
    snprintf(path, sizeof path, "/proc/%ld/stat", pid);
    FILE* f = fopen(path, "r");
    if (!f)
        return true;
    size_t n = fread(b, 1, sizeof b - 1, f);
    fclose(f);
    b[n] = 0;
    const char* e = strrchr(b, ')');
    return !e || e[1] != ' ' || e[2] == 'Z';
}

void under_line(int fb, const std::string& s)
{
    int px = screen_h / 18, step = px * 3 / 2, top = (screen_h - above * step) / 2 + above * step;
    float scale = stbtt_ScaleForPixelHeight(&font, (float)px);
    int w = 0, adv, lsb, asc, desc, gap;
    for (char c : s) {
        stbtt_GetCodepointHMetrics(&font, (unsigned char)c, &adv, &lsb);
        w += adv;
    }
    stbtt_GetFontVMetrics(&font, &asc, &desc, &gap);
    float x = ((float)screen_w - w * scale) / 2;
    std::vector<uint8_t> band((size_t)screen_w * step, 0);
    for (char c : s) {
        int cp = (unsigned char)c, gw, gh, ox, oy;
        fd::RasterScope scope;
        unsigned char* g = stbtt_GetCodepointBitmap(&font, scale, scale, cp, &gw, &gh, &ox, &oy);
        for (int y = 0; g && y < gh; y++)
            for (int i = 0; i < gw; i++) {
                int bx = (int)x + ox + i, by = (int)(asc * scale) + oy + y;
                if (g[y * gw + i] && bx >= 0 && bx < screen_w && by >= 0 && by < step)
                    band[(size_t)by * screen_w + bx] = g[y * gw + i];
            }
        stbtt_FreeBitmap(g, nullptr);
        stbtt_GetCodepointHMetrics(&font, cp, &adv, &lsb);
        x += adv * scale;
    }
    for (int page = 0; page < pages && page < 2; page++)
        for (int y = 0; y < step; y++)
            for (int i = 0; i < screen_w; i++)
                put(page, i, top + y, band[(size_t)y * screen_w + i]);
#ifdef FD_DRM
    if (fb < 0)
        push(top, step);
#endif
    if (fb < 0)
        return;
    int v = 0;
    if (fd::board::kFbRotated && ioctl(fb, fd::board::kernel().fb_wait, &v))
        fprintf(stderr, "fbmsg: transfer wait: %s\n", strerror(errno));
    var.yoffset = 0;
    if (ioctl(fb, FBIOPAN_DISPLAY, &var))
        fprintf(stderr, "fbmsg: pan: %s\n", strerror(errno));
}

void count(int fb, long pid, int64_t from)
{
    for (int64_t shown = 0; !gone(pid); usleep(100000)) {
        int64_t s = (now_ms() - from) / 1000;
        if (s <= shown)
            continue;
        shown = s;
        under_line(fb, std::to_string(s) + " s");
    }
}

#ifndef FD_ALSA
int shoot(const char* path, int lines, char** text, int lit)
{
    namespace b = fd::board;
    fd::Buffer buf;
    unsigned rb = b::kFbBpp == 16 ? 5 : 8, gb = b::kFbBpp == 16 ? 6 : 8;
    var = {};
    fix = {};
    var.xres = var.xres_virtual = b::kScreenW;
    var.yres = var.yres_virtual = b::kScreenH;
    var.bits_per_pixel = b::kFbBpp;
    var.red = {(unsigned)b::kFbRed, rb, 0};
    var.green = {(unsigned)b::kFbGreen, gb, 0};
    var.blue = {(unsigned)b::kFbBlue, rb, 0};
    fix.line_length = b::kScreenW * sizeof(fd::Pix);
    mem = (uint8_t*)buf.pix.data();
    pages = 1;
    screen_w = b::kScreenW;
    screen_h = b::kScreenH;
    rotated = false;
    show(-1, lines, text);
#ifdef FD_DRM
    if (lit)
        dots(lines, lit);
#else
    (void)lit;
#endif
    if (!fd::write_png(path, buf.surface())) {
        fprintf(stderr, "fbmsg: %s: %s\n", path, strerror(errno));
        return 1;
    }
    return 0;
}
#endif

#ifdef FD_DRM
constexpr char kDrmCard[] = "/dev/dri/card0";

struct DrmOut {
    int fd = -1;
    uint32_t fb = 0;
    fd::DrmPick pick;
    int io(unsigned long req, void* arg) const { return ioctl(fd, req, arg); }
};

bool drm_prepare(DrmOut& o)
{
    namespace b = fd::board;
    if constexpr (b::kDrmDisableFirst)
        fd::drm_holder_stop();
    o.fd = open(kDrmCard, O_RDWR | O_CLOEXEC);
    if (o.fd < 0) {
        fprintf(stderr, "fbmsg: %s: %s\n", kDrmCard, strerror(errno));
        return false;
    }
    if (ioctl(o.fd, DRM_IOCTL_SET_MASTER, nullptr)) {
        perror("fbmsg: drm master");
        return false;
    }
    if (!fd::drm_pick([&o](unsigned long r, void* a) { return o.io(r, a); }, "fbmsg", o.pick))
        return false;
    drm_mode_create_dumb c{};
    c.width = (uint32_t)b::kOutputW;
    c.height = (uint32_t)b::kOutputH;
    c.bpp = 32;
    if (ioctl(o.fd, DRM_IOCTL_MODE_CREATE_DUMB, &c)) {
        perror("fbmsg: drm dumb buffer");
        return false;
    }
    if (c.pitch < c.width * 4 || c.size < (uint64_t)c.pitch * c.height) {
        fprintf(stderr, "fbmsg: drm dumb buffer pitch %u size %llu is not an XRGB8888 buffer\n", c.pitch,
                (unsigned long long)c.size);
        return false;
    }
    drm_mode_fb_cmd2 f{};
    f.width = c.width;
    f.height = c.height;
    f.pixel_format = DRM_FORMAT_XRGB8888;
    f.handles[0] = c.handle;
    f.pitches[0] = c.pitch;
    if (ioctl(o.fd, DRM_IOCTL_MODE_ADDFB2, &f)) {
        perror("fbmsg: drm addfb");
        return false;
    }
    o.fb = f.fb_id;
    drm_mode_map_dumb m{};
    m.handle = c.handle;
    if (ioctl(o.fd, DRM_IOCTL_MODE_MAP_DUMB, &m)) {
        perror("fbmsg: drm map");
        return false;
    }
    void* p = mmap(nullptr, c.size, PROT_READ | PROT_WRITE, MAP_SHARED, o.fd, (off_t)m.offset);
    if (p == MAP_FAILED) {
        perror("fbmsg: drm mmap");
        return false;
    }
    var = {};
    fix = {};
    var.xres = var.xres_virtual = c.width;
    var.yres = var.yres_virtual = c.height;
    var.bits_per_pixel = 32;
    var.red = {(unsigned)b::kFbRed, 8, 0};
    var.green = {(unsigned)b::kFbGreen, 8, 0};
    var.blue = {(unsigned)b::kFbBlue, 8, 0};
    fix.line_length = c.pitch;
    mem = (uint8_t*)p;
    pages = 1;
    screen_w = b::kScreenW;
    screen_h = b::kScreenH;
    return true;
}

bool drm_commit(const DrmOut& o)
{
    if (!fd::drm_first_off([&o](unsigned long r, void* a) { return o.io(r, a); }, o.pick.crtc, "fbmsg"))
        return false;
    if (o.pick.dpms) {
        drm_mode_obj_set_property s{};
        s.value = DRM_MODE_DPMS_ON;
        s.prop_id = o.pick.dpms;
        s.obj_id = o.pick.conn;
        s.obj_type = DRM_MODE_OBJECT_CONNECTOR;
        if (ioctl(o.fd, DRM_IOCTL_MODE_OBJ_SETPROPERTY, &s))
            perror("fbmsg: drm dpms");
    }
    uint32_t conn = o.pick.conn;
    drm_mode_crtc c{};
    c.set_connectors_ptr = fd::drm_ptr(&conn);
    c.count_connectors = 1;
    c.crtc_id = o.pick.crtc;
    c.fb_id = o.fb;
    c.mode_valid = 1;
    c.mode = o.pick.mode;
    if (ioctl(o.fd, DRM_IOCTL_MODE_SETCRTC, &c)) {
        perror("fbmsg: drm setcrtc");
        return false;
    }
    if constexpr (!fd::board::kDrmDisableFirst)
        fd::drm_holder_stop();
    return true;
}

int drm_hold(const DrmOut& o, int lines)
{
    int64_t from = now_ms();
    int ready[2];
    if (pipe2(ready, O_CLOEXEC)) {
        perror("fbmsg: pipe");
        return 1;
    }
    pid_t p = fork();
    if (p < 0) {
        perror("fbmsg: fork");
        close(ready[0]);
        close(ready[1]);
        return 1;
    }
    if (p > 0) {
        close(ready[1]);
        char b = 0;
        ssize_t n;
        do
            n = read(ready[0], &b, 1);
        while (n < 0 && errno == EINTR);
        close(ready[0]);
        if (n == 1)
            return 0;
        fprintf(stderr, "fbmsg: the holder did not start\n");
        return 1;
    }
    close(ready[0]);
    setsid();
    if (ioctl(o.fd, DRM_IOCTL_DROP_MASTER, nullptr))
        perror("fbmsg: drm drop master");
    int nul = open("/dev/null", O_RDWR | O_CLOEXEC);
    if (nul >= 0) {
        dup2(nul, 0);
        dup2(nul, 1);
        dup2(nul, 2);
    }
    for (int i = 3; i < 256; i++)
        if (i != o.fd && i != nul && i != ready[1])
            close(i);
    sigset_t usr;
    sigemptyset(&usr);
    sigaddset(&usr, SIGUSR1);
    sigprocmask(SIG_BLOCK, &usr, nullptr);
    int pf = open(fd::kDrmHolderPid, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (pf >= 0) {
        dprintf(pf, "%d\n", (int)getpid());
        close(pf);
    }
    if (write(ready[1], "1", 1) != 1)
        _exit(1);
    close(ready[1]);
    for (int lit = 1;; lit = lit % 3 + 1) {
        siginfo_t si;
        timespec half{0, 500000000};
        if (lines)
            dots(lines, lit);
        if ((lines ? sigtimedwait(&usr, &si, &half) : sigwaitinfo(&usr, &si)) == SIGUSR1 && si.si_code == SI_QUEUE &&
            si.si_value.sival_int > 1)
            count(-1, si.si_value.sival_int, from);
    }
}
#endif

std::vector<int> key_devs()
{
    std::vector<int> devs;
    DIR* dir = opendir("/dev/input");
    if (!dir)
        return devs;
    while (dirent* e = readdir(dir)) {
        if (strncmp(e->d_name, "event", 5))
            continue;
        std::string p = std::string("/dev/input/") + e->d_name;
        int k = open(p.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (k < 0)
            continue;
        char name[128] = "";
        ioctl(k, EVIOCGNAME(sizeof name - 1), name);
        bool keys = false;
        for (const char* n : fd::board::kInputKeyDevs)
            keys = keys || !strcmp(name, n);
        if (keys)
            devs.push_back(k);
        else
            close(k);
    }
    closedir(dir);
    return devs;
}

bool chord_down(const std::vector<int>& devs)
{
    uint8_t all[KEY_MAX / 8 + 1] = {};
    for (int dev : devs) {
        uint8_t bits[sizeof all] = {};
        if (ioctl(dev, EVIOCGKEY(sizeof bits), bits) < 0)
            continue;
        for (size_t i = 0; i < sizeof all; i++)
            all[i] |= bits[i];
    }
    for (int k : kChordKeys)
        if (k < 0 || !((all[k / 8] >> (k % 8)) & 1))
            return false;
    return true;
}

void drain(int k)
{
    char b[4096];
    while (read(k, b, sizeof b) > 0) {
    }
}

int chord_wait(int ms)
{
    int ino = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (ino >= 0 && inotify_add_watch(ino, "/dev/input", IN_CREATE | IN_ATTRIB) < 0) {
        close(ino);
        ino = -1;
    }
    std::vector<int> devs = key_devs();
    if (devs.empty() && ino < 0) {
        fprintf(stderr, "fbmsg: no key device in /dev/input\n");
        return 1;
    }
    if (devs.empty())
        fprintf(stderr, "fbmsg: no key device in /dev/input yet\n");
    int rc = 0;
    int64_t since = -1;
    bool up = false;
    for (;;) {
        int64_t now = now_ms();
        if (!chord_down(devs)) {
            since = -1;
            up = up || !devs.empty();
        } else if (up && since < 0) {
            since = now;
        }
        if (since >= 0 && now - since >= ms)
            break;
        std::vector<pollfd> pfd;
        if (ino >= 0)
            pfd.push_back({ino, POLLIN, 0});
        for (int dev : devs)
            pfd.push_back({dev, POLLIN, 0});
        if (poll(pfd.data(), pfd.size(), since < 0 ? -1 : (int)(ms - (now - since))) < 0 && errno != EINTR) {
            fprintf(stderr, "fbmsg: poll: %s\n", strerror(errno));
            rc = 1;
            break;
        }
        bool rescan = false;
        for (const pollfd& q : pfd) {
            if (q.fd == ino && q.revents)
                rescan = true;
            else if (q.revents & (POLLERR | POLLHUP | POLLNVAL))
                rescan = true;
            if (q.revents & POLLIN)
                drain(q.fd);
        }
        if (rescan) {
            for (int dev : devs)
                close(dev);
            devs = key_devs();
            if (devs.empty() && ino < 0) {
                fprintf(stderr, "fbmsg: no key device in /dev/input\n");
                rc = 1;
                break;
            }
        }
    }
    for (int dev : devs)
        close(dev);
    if (ino >= 0)
        close(ino);
    return rc;
}

}

int main(int argc, char** argv)
{
#ifndef FD_ALSA
    const char* shot = nullptr;
    if (argc > 2 && !strcmp(argv[1], "--shot")) {
        shot = argv[2];
        argv[2] = argv[0];
        argv += 2;
        argc -= 2;
    }
#endif
    bool moves = false;
#ifdef FD_DRM
    moves = argc > 2 && !strcmp(argv[1], "--dots");
    if (moves) {
        argv[1] = argv[0];
        argv++;
        argc--;
    }
#endif
    int at = 1, chord = 0;
    long watch = 0, late = 0;
    if ((argc == 5 || argc == 6) && !strcmp(argv[1], "--count")) {
        above = argc == 6 ? (int)strtol(argv[5], nullptr, 10) : 1;
        watch = strtol(argv[2], nullptr, 10);
        late = strtol(argv[3], nullptr, 10);
        if (watch < 2 || late < 0 || late > 60 || above < 1 || above > 8) {
            fputs("usage: funeos-fbmsg --count PID SECONDS FONT [LINES ABOVE]\n", stderr);
            return 2;
        }
#ifdef FD_DRM
        if constexpr (fd::board::kMsgDrm) {
            long h = fd::drm_holder();
            sigval v{};
            v.sival_int = (int)watch;
            if (h && !sigqueue((pid_t)h, SIGUSR1, v))
                return 0;
            fprintf(stderr, "fbmsg: no message to count under\n");
            return 1;
        }
#endif
        at = 4;
    }
    if (argc > 2 && !strcmp(argv[1], "--chord")) {
        char* e = nullptr;
        long v = strtol(argv[2], &e, 10);
        chord = *e || v < 1 || v > 60000 ? -1 : (int)v;
        at = 4;
    }
    if ((!watch && argc < at + 2) || chord < 0) {
        fputs(at == 1 ? "usage: funeos-fbmsg FONT LINE...\n" : "usage: funeos-fbmsg --chord MS DONE FONT LINE...\n",
              stderr);
        return 2;
    }
    if (chord && (fd::board::kKeyPlay < 0 || fd::board::kKeyVolDown < 0)) {
        fprintf(stderr, "fbmsg: no Play and Volume Down keys on this board\n");
        return 2;
    }
    FILE* f = fopen(argv[at], "rb");
    if (!f) {
        fprintf(stderr, "fbmsg: %s: %s\n", argv[at], strerror(errno));
        return 1;
    }
    std::vector<uint8_t> ttf;
    uint8_t buf[65536];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0)
        ttf.insert(ttf.end(), buf, buf + n);
    fclose(f);
    int off = ttf.empty() ? -1 : stbtt_GetFontOffsetForIndex(ttf.data(), 0);
    if (off < 0 || !stbtt_InitFont(&font, ttf.data(), off)) {
        fprintf(stderr, "fbmsg: %s: not a font\n", argv[at]);
        return 1;
    }
    std::vector<char*> text(argv + at + 1, argv + argc);
    char none[] = "";
    if (moves)
        text.push_back(none);
#ifndef FD_ALSA
    if (shot)
        return shoot(shot, (int)text.size(), text.data(), moves ? 3 : 0);
#endif
#ifdef FD_DRM
    if constexpr (fd::board::kMsgDrm) {
        if (chord) {
            fprintf(stderr, "fbmsg: no chord wait on a drm board\n");
            return 2;
        }
        DrmOut o;
        if (!drm_prepare(o))
            return 1;
        show(-1, (int)text.size(), text.data());
        if (!drm_commit(o))
            return 1;
        above = (int)text.size();
        return drm_hold(o, moves ? (int)text.size() : 0);
    }
#else
    static_assert(!fd::board::kMsgDrm, "a drm message board builds with FD_DRM");
#endif
    int fb = open("/dev/fb0", O_RDWR);
    if (fb < 0 || ioctl(fb, FBIOGET_VSCREENINFO, &var) || ioctl(fb, FBIOGET_FSCREENINFO, &fix)) {
        fprintf(stderr, "fbmsg: /dev/fb0: %s\n", strerror(errno));
        return 1;
    }
    pages = fd::fb_pages(var, fix);
    screen_w = fd::board::kFbRotated ? fd::board::kScreenW : (int)var.xres;
    screen_h = fd::board::kFbRotated ? fd::board::kScreenH : (int)var.yres;
    if (!pages || (fd::board::kFbRotated &&
                   (size_t)var.yres * fix.line_length < (size_t)screen_w * screen_h * (var.bits_per_pixel / 8))) {
        fprintf(stderr, "fbmsg: fb layout refused\n");
        return 1;
    }
    void* m = mmap(nullptr, fix.smem_len, PROT_READ | PROT_WRITE, MAP_SHARED, fb, 0);
    if (m == MAP_FAILED) {
        fprintf(stderr, "fbmsg: mmap: %s\n", strerror(errno));
        return 1;
    }
    mem = (uint8_t*)m;
    if (watch) {
        count(fb, watch, now_ms() - late * 1000);
        return 0;
    }
    fd::fb_blank(fb, FB_BLANK_UNBLANK);
    int r = show(fb, argc - at - 1, argv + at + 1);
    if (chord) {
        if (r)
            fprintf(stderr, "fbmsg: pan: %s\n", strerror(errno));
        r = chord_wait(chord);
        if (!r && show(fb, 1, argv + 3))
            fprintf(stderr, "fbmsg: pan: %s\n", strerror(errno));
    }
    munmap(m, fix.smem_len);
    close(fb);
    return r ? 1 : 0;
}
