#include "../gfx/glclient.h"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <dirent.h>
#include <drm/drm.h>
#include <drm/drm_fourcc.h>
#include <drm/drm_mode.h>
#include <fcntl.h>
#include <string>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

using namespace fd;
namespace gp = fd::glproto;

namespace {

constexpr int kW = 720, kH = 1280, kLw = 360, kLh = 640;

int64_t now_ns()
{
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}

struct Dumb {
    uint32_t handle = 0, pitch = 0, w = 0, h = 0;
    uint64_t size = 0;
    int fd = -1;
    uint32_t* px = nullptr;
};

bool dumb(int dfd, Dumb& d, uint32_t w, uint32_t h)
{
    drm_mode_create_dumb c{};
    c.width = w;
    c.height = h;
    c.bpp = 32;
    if (ioctl(dfd, DRM_IOCTL_MODE_CREATE_DUMB, &c))
        return false;
    d.handle = c.handle;
    d.pitch = c.pitch;
    d.size = c.size;
    d.w = w;
    d.h = h;
    drm_prime_handle p{};
    p.handle = c.handle;
    p.flags = DRM_CLOEXEC | DRM_RDWR;
    p.fd = -1;
    drm_mode_map_dumb m{};
    m.handle = c.handle;
    if (ioctl(dfd, DRM_IOCTL_PRIME_HANDLE_TO_FD, &p) || ioctl(dfd, DRM_IOCTL_MODE_MAP_DUMB, &m))
        return false;
    d.fd = p.fd;
    void* v = mmap(nullptr, c.size, PROT_READ | PROT_WRITE, MAP_SHARED, dfd, (off_t)m.offset);
    if (v == MAP_FAILED || d.pitch != w * 4)
        return false;
    d.px = (uint32_t*)v;
    return true;
}

void dumb_free(int dfd, Dumb& d)
{
    if (d.px)
        munmap(d.px, d.size);
    if (d.fd >= 0)
        close(d.fd);
    if (d.handle) {
        drm_mode_destroy_dumb x{};
        x.handle = d.handle;
        ioctl(dfd, DRM_IOCTL_MODE_DESTROY_DUMB, &x);
    }
    d = Dumb{};
}

void dist(const char* name, std::vector<int64_t> t)
{
    if (t.empty())
        return;
    std::sort(t.begin(), t.end());
    auto at = [&](int p) { return t[std::min(t.size() - 1, t.size() * p / 100)] / 1e6; };
    printf("RESULT gltest %s n %zu p50 %.3f p95 %.3f p99 %.3f max %.3f ms\n", name, t.size(), at(50), at(95), at(99),
           t.back() / 1e6);
}

int channel(uint32_t v, int s) { return (int)(v >> s & 0xFF); }

bool near(uint32_t got, const int* want, int tol)
{
    if (got >> 24)
        return false;
    for (int c = 0; c < 3; c++)
        if (std::abs(channel(got, 16 - 8 * c) - want[c]) > tol)
            return false;
    return true;
}

void over(uint32_t src, uint32_t dst, int* out)
{
    int a = channel(src, 24);
    for (int c = 0; c < 3; c++) {
        int s = 16 - 8 * c;
        out[c] = (int)std::lround(channel(src, s) + channel(dst, s) * (255 - a) / 255.0);
    }
}

std::string read_text(const std::string& p)
{
    FILE* f = fopen(p.c_str(), "re");
    if (!f)
        return "";
    char b[4096];
    size_t n = fread(b, 1, sizeof b - 1, f);
    fclose(f);
    b[n] = 0;
    return b;
}

std::string status_line(pid_t pid, const char* key)
{
    std::string s = read_text("/proc/" + std::to_string(pid) + "/status");
    size_t a = s.find(key);
    if (a == std::string::npos)
        return "?";
    size_t b = s.find('\n', a);
    return s.substr(a, b - a);
}

int list_fds(const std::string& dir, const char* tag, int* galcore)
{
    DIR* d = opendir(dir.c_str());
    if (!d)
        return -1;
    int n = 0, self = dirfd(d);
    while (dirent* e = readdir(d)) {
        if (e->d_name[0] == '.' || atoi(e->d_name) == self)
            continue;
        char link[256] = {};
        if (readlink((dir + "/" + e->d_name).c_str(), link, sizeof link - 1) < 0)
            snprintf(link, sizeof link, "?");
        if (galcore && strstr(link, "galcore"))
            (*galcore)++;
        if (tag)
            printf("RESULT gltest %s fd %s %s\n", tag, e->d_name, link);
        n++;
    }
    closedir(d);
    return n;
}

int import_probe(const GlConfig& c, int dfd)
{
    struct Case {
        uint32_t w, h, dw;
    };
    const Case cases[] = {{720, 1280, 720}, {720, 1282, 720}, {650, 1280, 650}, {650, 1282, 650}, {650, 1282, 656},
                          {650, 1282, 672}, {656, 1282, 656}, {722, 1282, 722}, {722, 1282, 736}, {736, 1282, 736},
                          {326, 642, 326}, {326, 642, 336}, {336, 642, 336}, {362, 642, 362}, {362, 642, 368},
                          {368, 642, 368}, {384, 642, 384}, {640, 1280, 640}};
    int fails = 0;
    for (const Case& k : cases) {
        Dumb t, l;
        if (!dumb(dfd, t, kW, kH) || !dumb(dfd, l, k.dw, k.h)) {
            printf("RESULT gltest imports %ux%u dumb %u fail %s\n", k.w, k.h, k.dw, strerror(errno));
            dumb_free(dfd, t);
            dumb_free(dfd, l);
            return 2;
        }
        unlink((c.data_dir + "/funeos-gl.log").c_str());
        bool ok = false;
        std::string why;
        {
            GlClient g(c);
            ok = g.start() && g.wait_up() &&
                 g.import(1, t.fd, kW, kH, t.pitch, DRM_FORMAT_XRGB8888, gp::Role::Target) &&
                 g.import(2, l.fd, k.w, k.h, l.pitch, DRM_FORMAT_ARGB8888, gp::Role::Layer) && g.wait_acks();
            why = g.why();
        }
        std::string log = read_text(c.data_dir + "/funeos-gl.log");
        size_t e = log.rfind("egl");
        std::string tail = e == std::string::npos ? "" : log.substr(e, log.find('\n', e) - e);
        printf("RESULT gltest imports AR24 %ux%u pitch %u (%u px) %s %s %s\n", k.w, k.h, l.pitch, k.dw,
               ok ? "ok" : "refused", why.c_str(), tail.c_str());
        fails += !ok;
        dumb_free(dfd, t);
        dumb_free(dfd, l);
        for (const char* f : {"/gpu.pend", "/gpufail", "/gpuhung"})
            unlink((c.data_dir + f).c_str());
    }
    printf("RESULT gltest imports %d refused of %zu\n", fails, sizeof cases / sizeof cases[0]);
    return 0;
}

}

int main(int argc, char** argv)
{
    setvbuf(stdout, nullptr, _IOLBF, 0);
    std::string exe = "/usr/bin/funeos-gl";
    int frames = 500;
    bool root = false, imports = false;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--exe") && i + 1 < argc)
            exe = argv[++i];
        else if (!strcmp(argv[i], "--frames") && i + 1 < argc)
            frames = std::max(10, atoi(argv[++i]));
        else if (!strcmp(argv[i], "--root"))
            root = true;
        else if (!strcmp(argv[i], "--imports"))
            imports = true;
        else {
            fprintf(stderr, "usage: %s [--exe PATH] [--frames N] [--root] [--imports]\n", argv[0]);
            return 2;
        }
    }
    std::string scratch = "/tmp/funeos/gltest";
    mkdir(scratch.c_str(), 0700);
    struct stat sd;
    if (lstat(scratch.c_str(), &sd) != 0 || !S_ISDIR(sd.st_mode) || sd.st_uid != geteuid() || (sd.st_mode & 077)) {
        printf("RESULT gltest %s is not our own 0700 dir\n", scratch.c_str());
        return 2;
    }
    for (const char* f : {"/gpu.pend", "/gpufail", "/gpuhung", "/funeos-gl.log"})
        unlink((scratch + f).c_str());
    int dfd = open("/dev/dri/card0", O_RDWR | O_CLOEXEC);
    GlConfig c;
    c.exe = exe;
    c.data_dir = scratch;
    c.run_dir = scratch;
    c.drop = !root;
    if (root)
        c.uid = c.gid = 0;
    if (imports)
        return dfd < 0 ? 2 : import_probe(c, dfd);
    Dumb t[2], l3, l4;
    if (dfd < 0 || !dumb(dfd, t[0], kW, kH) || !dumb(dfd, t[1], kW, kH) || !dumb(dfd, l3, kW, kH) ||
        !dumb(dfd, l4, kLw, kLh)) {
        printf("RESULT gltest dumb buffers fail %s\n", strerror(errno));
        return 2;
    }
    for (int y = 0; y < kH; y++)
        for (int x = 0; x < kW; x++)
            l3.px[y * kW + x] = (uint32_t)((x * 7 & 0xFF) << 16 | (y * 3 & 0xFF) << 8 | ((x + y) & 0xFF));
    for (int y = 0; y < kLh; y++)
        for (int x = 0; x < kLw; x++) {
            uint32_t a = (uint32_t)((x + y) % 256), c = a * (uint32_t)(y % 256) / 255;
            l4.px[y * kLw + x] = a << 24 | c << 16 | (a / 2) << 8 | (a / 3);
        }
    std::vector<uint32_t> l3ref(l3.px, l3.px + kW * kH), l4ref(l4.px, l4.px + kLw * kLh);

    int bad = 0;
    {
        GlClient g(c);
        int64_t t0 = now_ns();
        bool up = g.start() && g.wait_up();
        printf("RESULT gltest spawn to hello %.3f ms up %d caps %u why '%s'\n", (now_ns() - t0) / 1e6, up, g.caps(),
               g.why().c_str());
        if (!up) {
            printf("RESULT gltest helper log: %s\n", read_text(scratch + "/funeos-gl.log").c_str());
            printf("RESULT gltest fail\n");
            return 2;
        }
        pid_t pid = g.pid();
        printf("RESULT gltest helper pid %d %s oom_score_adj %s", (int)pid, status_line(pid, "Uid:").c_str(),
               read_text("/proc/" + std::to_string(pid) + "/oom_score_adj").c_str());
        printf("RESULT gltest helper %s\n", status_line(pid, "NoNewPrivs:").c_str());
        int64_t i0 = now_ns();
        bool ok = g.import(1, t[0].fd, kW, kH, t[0].pitch, DRM_FORMAT_XRGB8888, gp::Role::Target) &&
                  g.import(2, t[1].fd, kW, kH, t[1].pitch, DRM_FORMAT_XRGB8888, gp::Role::Target) &&
                  g.import(3, l3.fd, kW, kH, l3.pitch, DRM_FORMAT_XRGB8888, gp::Role::Layer) &&
                  g.import(4, l4.fd, kLw, kLh, l4.pitch, DRM_FORMAT_ARGB8888, gp::Role::Layer) && g.wait_acks();
        printf("RESULT gltest import 4 %s %.3f ms\n", ok ? "ok" : "fail", (now_ns() - i0) / 1e6);
        int player_galcore = 0, helper_galcore = 0;
        list_fds("/proc/self/fd", nullptr, &player_galcore);
        int hn = list_fds("/proc/" + std::to_string(pid) + "/fd", "helper", &helper_galcore);
        printf("RESULT gltest helper fds %d galcore %d, player galcore fds %d\n", hn, helper_galcore, player_galcore);
        bad |= !ok || player_galcore != 0;
        std::vector<int64_t> tdone, tsig, ttot;
        int landed = 0, clears = 0, clears_ok = 0, fails_logged = 0;
        const uint32_t ground = 0x00204060;
        for (int i = 0; ok && i < frames; i++) {
            Dumb& d = t[i & 1];
            uint32_t col = 0xFF000000u | (uint32_t)(i * 37 & 0xFF) << 16 | (uint32_t)(i * 11 & 0xFF) << 8 | 0x80;
            uint32_t mark = (uint32_t)(i * 5 & 0xFF) << 16 | (uint32_t)(255 - (i & 0xFF)) << 8 | 0x33;
            int mx = i % kW;
            l3.px[100 * kW + mx] = mark;
            l3ref[100 * kW + mx] = mark;
            GlFrameCmd f;
            f.target = (uint32_t)(1 + (i & 1));
            f.ground = ground;
            bool clear = i % 10 == 9;
            if (!clear) {
                f.count = 4;
                f.draws[0].op = GlOp::Quad;
                f.draws[0].src = 3;
                gl_rect(f.draws[0].m, 0, 0, kW, kH, kW, kH);
                f.draws[1].op = GlOp::Fill;
                f.draws[1].color = col;
                gl_rect(f.draws[1].m, 0, 640, 360, 320, kW, kH);
                f.draws[2].op = GlOp::Quad;
                f.draws[2].src = 4;
                gl_rect(f.draws[2].m, 360, 640, kLw, kLh, kW, kH);
                f.draws[3].op = GlOp::Fill;
                f.draws[3].color = 0x80404040;
                gl_rect(f.draws[3].m, 0, 960, 360, 320, kW, kH);
            }
            uint32_t seq = (uint32_t)i + 1;
            int64_t a = now_ns();
            if (!g.frame(seq, f)) {
                printf("RESULT gltest frame %d not sent state %d\n", i, (int)g.state());
                bad = 1;
                break;
            }
            int64_t b = 0;
            while (g.state() == GlState::Up && !g.complete(seq)) {
                g.pump(1000);
                if (!b && g.fence(seq) >= 0)
                    b = now_ns();
            }
            int64_t e = now_ns();
            if (!g.complete(seq)) {
                printf("RESULT gltest frame %d lost: %s\n", i, g.why().c_str());
                bad = 1;
                break;
            }
            if (!b)
                b = e;
            tdone.push_back(b - a);
            tsig.push_back(e - b);
            ttot.push_back(e - a);
            g.release(seq);
            const uint32_t* p = d.px;
            if (clear) {
                clears++;
                clears_ok += p[5 * kW + 5] == ground && p[kW * kH - 1] == ground && p[640 * kW + 360] == ground;
                continue;
            }
            int w4[3], w5[3], fillc[3] = {channel(col, 16), channel(col, 8), channel(col, 0)};
            over(l4ref[(700 - 640) * kLw + (400 - 360)], l3ref[700 * kW + 400], w4);
            over(0x80404040, l3ref[1000 * kW + 100], w5);
            bool hit = p[100 * kW + mx] == mark && p[10 * kW + 10] == l3ref[10 * kW + 10] &&
                       near(p[700 * kW + 100], fillc, 0) && near(p[700 * kW + 400], w4, 2) &&
                       near(p[1000 * kW + 100], w5, 2);
            landed += hit;
            if (!hit && fails_logged++ < 5)
                printf("RESULT gltest frame %d miss mark %08x/%08x l3 %08x/%08x fill %08x blend %08x half %08x\n", i,
                       p[100 * kW + mx], mark, p[10 * kW + 10], l3ref[10 * kW + 10], p[700 * kW + 100],
                       p[700 * kW + 400], p[1000 * kW + 100]);
        }
        dist("post to done", tdone);
        dist("done to signal", tsig);
        dist("post to signal", ttot);
        printf("RESULT gltest helper %s %s RLIMIT_AS %llu kB\n", status_line(pid, "VmPeak:").c_str(),
               status_line(pid, "VmHWM:").c_str(), (unsigned long long)(kGlAsBytes >> 10));
        const GlStats& s = g.stats();
        printf("RESULT gltest landed %d of %d, clears %d of %d, late %llu, fences open %d\n", landed,
               frames - clears, clears_ok, clears, (unsigned long long)s.late, s.fences);
        bad |= landed != frames - clears || clears_ok != clears || s.fences != 0;
        uint64_t xbad = 0;
        for (Dumb& d : t)
            for (int i = 0; i < kW * kH; i++)
                xbad += d.px[i] >> 24 != 0;
        uint64_t l3bad = 0, l4bad = 0;
        for (int i = 0; i < kW * kH; i++)
            l3bad += l3.px[i] != l3ref[i];
        for (int i = 0; i < kLw * kLh; i++)
            l4bad += l4.px[i] != l4ref[i];
        printf("RESULT gltest X byte nonzero in scanouts %llu of %d, layer changes %llu and %llu\n",
               (unsigned long long)xbad, 2 * kW * kH, (unsigned long long)l3bad, (unsigned long long)l4bad);
        bad |= xbad || l3bad || l4bad;
        GlFrameCmd f;
        f.target = 1;
        f.ground = ground;
        g.frame(100000, f);
        int64_t k0 = now_ns();
        kill(pid, SIGKILL);
        while (g.state() != GlState::Gone && now_ns() - k0 < 2000000000)
            g.pump(10);
        while (!g.reaped() && now_ns() - k0 < 3000000000)
            g.pump(10);
        g.files();
        struct stat st;
        bool hung = stat((scratch + "/gpuhung").c_str(), &st) == 0;
        int fails = gl_read_count(scratch + "/gpufail");
        printf("RESULT gltest kill: state %d fault %d '%s' reaped %d after %.3f ms gpufail %d gpuhung %d\n",
               (int)g.state(), (int)g.fault(), g.why().c_str(), g.reaped(), (now_ns() - k0) / 1e6, fails, hung);
        bad |= g.fault() != GlFault::Exit || !g.reaped() || fails != 1 || hung;
        bool again = g.start();
        printf("RESULT gltest no respawn after the exit: %s\n", again ? "fail" : "ok");
        bad |= again;
    }
    for (Dumb* d : {&t[0], &t[1], &l3, &l4})
        dumb_free(dfd, *d);
    close(dfd);
    for (const char* f : {"/gpu.pend", "/gpufail", "/gpuhung", "/funeos-gl.log"})
        unlink((scratch + f).c_str());
    rmdir(scratch.c_str());
    printf("RESULT gltest %s\n", bad ? "fail" : "pass");
    return bad ? 2 : 0;
}
