#include "../gfx/glclient.h"
#include "../gfx/glscene.h"
#include "../sig/sig.h"

#include <algorithm>
#include <cerrno>
#include <climits>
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
#include <map>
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

bool dumb(int dfd, Dumb& d, uint32_t w, uint32_t h, uint32_t bpp = 32)
{
    drm_mode_create_dumb c{};
    c.width = w;
    c.height = h;
    c.bpp = bpp;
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
    if (v == MAP_FAILED || d.pitch != w * (bpp / 8))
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

bool put_raw(const std::string& path, const uint32_t* px, int stride)
{
    int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0644);
    if (fd < 0)
        return false;
    bool ok = true;
    for (int y = 0; y < kGlsH && ok; y++)
        ok = write(fd, px + (size_t)y * stride, (size_t)kGlsW * 4) == (ssize_t)kGlsW * 4;
    return close(fd) == 0 && ok;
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

void reap(GlClient& g, int64_t ns)
{
    int64_t t0 = now_ns();
    while (g.pid() > 0 && !g.reaped() && now_ns() - t0 < ns)
        g.pump(10);
}

int proto1_case(const GlConfig& c)
{
    GlClient g(c);
    int64_t t0 = now_ns();
    bool up = g.start() && g.wait_up();
    double ms = (now_ns() - t0) / 1e6;
    reap(g, 5000000000);
    unsigned old = 0;
    bool refused = !up && g.fault() == GlFault::Init && g.terminal() && g.reaped() &&
                   sscanf(g.why().c_str(), "proto %u", &old) == 1 && old < gp::kProto;
    printf("RESULT gltest proto%u %s: up %d fault %d '%s' after %.3f ms, reaped %d\n", old,
           refused ? "refused" : "fail", up, (int)g.fault(), g.why().c_str(), ms, g.reaped());
    return refused ? 0 : 2;
}

int rgb565_case(const GlConfig& c, int dfd)
{
    constexpr uint32_t kSw = 722, kSh = 1282, kDw = 736;
    constexpr int kFrames = 60;
    auto ref = [](uint32_t x, uint32_t y) {
        return (uint32_t)((x * 7 & 0xFF) << 16 | (y * 3 & 0xFF) << 8 | ((x + y) & 0xFF));
    };
    int bad = 0;
    for (bool half : {false, true}) {
        const char* name = half ? "RG16" : "XR24";
        Dumb t, l;
        if (dfd < 0 || !dumb(dfd, t, kW, kH) || !dumb(dfd, l, kDw, kSh, half ? 16 : 32)) {
            printf("RESULT gltest rgb565 %s dumb %ux%u fail %s\n", name, kDw, kSh, strerror(errno));
            dumb_free(dfd, t);
            dumb_free(dfd, l);
            return 2;
        }
        std::vector<uint32_t> want((size_t)kW * kH);
        for (uint32_t y = 0; y < kSh; y++)
            for (uint32_t x = 0; x < kSw; x++) {
                uint32_t v = ref(x, y);
                if (half) {
                    uint16_t q = (uint16_t)((v >> 19 & 31) << 11 | (v >> 10 & 63) << 5 | (v >> 3 & 31));
                    ((uint16_t*)l.px)[(size_t)y * (l.pitch / 2) + x] = q;
                    uint32_t r = q >> 11, g = q >> 5 & 63, b = q & 31;
                    v = (r << 3 | r >> 2) << 16 | (g << 2 | g >> 4) << 8 | (b << 3 | b >> 2);
                } else {
                    l.px[(size_t)y * (l.pitch / 4) + x] = v;
                }
                if (x >= 1 && y >= 1 && x - 1 < (uint32_t)kW && y - 1 < (uint32_t)kH)
                    want[(size_t)(y - 1) * kW + (x - 1)] = v;
            }
        unlink((c.data_dir + "/funeos-gl.log").c_str());
        std::vector<int64_t> post;
        int64_t imp = -1;
        int off = 0, worst = 0;
        bool up = false, ok = false;
        std::string why;
        {
            GlClient g(c);
            up = g.start() && g.wait_up() &&
                 g.import(1, t.fd, kW, kH, t.pitch, DRM_FORMAT_XRGB8888, gp::Role::Target) && g.wait_acks() &&
                 g.imported(1);
            int64_t i0 = now_ns();
            ok = up &&
                 g.import(2, l.fd, kSw, kSh, l.pitch, half ? DRM_FORMAT_RGB565 : DRM_FORMAT_XRGB8888,
                          gp::Role::Layer) &&
                 g.wait_acks() && g.imported(2);
            imp = now_ns() - i0;
            for (int i = 0; ok && i < kFrames; i++) {
                GlFrameCmd f;
                f.target = 1;
                f.damage = GlRect{0, 0, kW, kH};
                f.count = 1;
                GlDraw& d = f.draws[0];
                d.op = GlOp::Quad;
                d.src[0] = 2;
                d.sub[0] = GlRect{1, 1, (int32_t)kSw - 1, (int32_t)kSh - 1};
                d.dirty = 1;
                d.fmt = GlFmt::Opaque;
                d.blend = GlBlend::Copy;
                d.clip = f.damage;
                gl_rect(d.m, 0, 0, kW, kH, kW, kH);
                uint32_t seq = (uint32_t)i + 1;
                int64_t a = now_ns();
                if (!g.frame(seq, f)) {
                    ok = false;
                    break;
                }
                while (g.state() == GlState::Up && !g.complete(seq))
                    g.pump(1000);
                if (!g.complete(seq)) {
                    ok = false;
                    break;
                }
                post.push_back(now_ns() - a);
                g.release(seq);
            }
            why = g.why();
        }
        std::string log = read_text(c.data_dir + "/funeos-gl.log");
        size_t e = log.rfind("import 2");
        std::string tail = e == std::string::npos ? "" : log.substr(e, log.find('\n', e) - e);
        for (size_t i = 0; ok && i < want.size(); i++) {
            uint32_t got = t.px[i];
            int w = 0;
            for (int k = 0; k < 24; k += 8)
                w = std::max(w, std::abs((int)(got >> k & 0xFF) - (int)(want[i] >> k & 0xFF)));
            off += w > 1;
            worst = std::max(worst, w);
        }
        if (!up)
            printf("RESULT gltest rgb565 %s helper not up: %s\n", name, why.c_str());
        else if (!ok && post.empty())
            printf("RESULT gltest rgb565 %s import %ux%u pitch %u refused after %.3f ms: %s %s\n", name, kSw, kSh,
                   l.pitch, imp / 1e6, why.c_str(), tail.c_str());
        else
            printf("RESULT gltest rgb565 %s import %ux%u pitch %u in %.3f ms, %zu of %d frames drawn, %d px off by "
                   "more than 1, max %d\n",
                   name, kSw, kSh, l.pitch, imp / 1e6, post.size(), kFrames, off, worst);
        dist((std::string("rgb565 ") + name + " sample post to done").c_str(), post);
        bad |= !up || (!half && (!ok || off));
        dumb_free(dfd, t);
        dumb_free(dfd, l);
        for (const char* f : {"/gpu.pend", "/gpufail", "/gpuhung"})
            unlink((c.data_dir + f).c_str());
    }
    printf("RESULT gltest rgb565 %s\n", bad ? "fail" : "done");
    return bad ? 2 : 0;
}

int rebind_case(const GlConfig& c, int dfd)
{
    constexpr int kRounds = 30, kBand = kH / 2;
    auto pat = [](int v, int x, int y) {
        return (uint32_t)(((x * 7 + v * 31) & 0xFF) << 16 | ((y * 3 + v * 17) & 0xFF) << 8 | ((x + y + v * 53) & 0xFF));
    };
    Dumb t[3], l;
    bool made = dfd >= 0 && dumb(dfd, l, kW, kH);
    for (Dumb& d : t)
        made = made && dumb(dfd, d, kW, kH);
    if (!made) {
        printf("RESULT gltest rebind dumb buffers fail %s\n", strerror(errno));
        for (Dumb& d : t)
            dumb_free(dfd, d);
        dumb_free(dfd, l);
        return 2;
    }
    int ver[2] = {0, 0};
    auto fill = [&](int band, int v) {
        for (int y = band * kBand; y < (band + 1) * kBand; y++)
            for (int x = 0; x < kW; x++)
                l.px[(size_t)y * kW + x] = pat(v, x, y);
        ver[band] = v;
    };
    fill(0, 0);
    fill(1, 0);
    auto draw = [&](uint32_t target, int y0, int y1, bool dirty) {
        GlFrameCmd f;
        f.target = target;
        f.damage = GlRect{0, 0, kW, kH};
        f.count = 1;
        GlDraw& d = f.draws[0];
        d.op = GlOp::Quad;
        d.src[0] = 4;
        d.sub[0] = GlRect{0, y0, kW, y1};
        d.dirty = dirty;
        d.fmt = GlFmt::Opaque;
        d.blend = GlBlend::Copy;
        d.clip = GlRect{0, y0, kW, y1};
        gl_rect(d.m, 0, (float)y0, kW, (float)(y1 - y0), kW, kH);
        return f;
    };
    auto check = [&](const Dumb& d, int y0, int y1, const int* v) {
        int off = 0;
        for (int y = y0; y < y1; y++)
            for (int x = 0; x < kW; x++)
                off += (d.px[(size_t)y * kW + x] & 0xFFFFFF) != pat(v[y / kBand], x, y);
        return off;
    };
    std::vector<int64_t> d2d;
    int raced = 0, old_off = 0, new_off = 0, lost = 0;
    uint32_t seq = 0;
    std::string why;
    {
        GlClient g(c);
        bool up = g.start() && g.wait_up();
        for (int k = 0; up && k < 3; k++)
            up = g.import((uint32_t)k + 1, t[k].fd, kW, kH, t[k].pitch, DRM_FORMAT_XRGB8888, gp::Role::Target);
        up = up && g.import(4, l.fd, kW, kH, l.pitch, DRM_FORMAT_XRGB8888, gp::Role::Layer) && g.wait_acks() &&
             g.imported(1) && g.imported(2) && g.imported(3) && g.imported(4);
        if (!up) {
            printf("RESULT gltest rebind helper not up: %s\n", g.why().c_str());
            printf("RESULT gltest helper log: %s\n", read_text(c.data_dir + "/funeos-gl.log").c_str());
        }
        int64_t last = -1;
        for (int r = 0; up && r < kRounds && !lost; r++) {
            int sb = r & 1, wb = sb ^ 1;
            int seen[2] = {ver[0], ver[1]};
            uint32_t s[3] = {seq + 1, seq + 2, seq + 3};
            bool sent = g.frame(s[0], draw(1, sb * kBand, (sb + 1) * kBand, r == 0)) &&
                        g.frame(s[1], draw(2, sb * kBand, (sb + 1) * kBand, false));
            g.pump(0);
            raced += sent && !g.complete(s[0]) && !g.complete(s[1]);
            fill(wb, r + 1);
            sent = sent && g.frame(s[2], draw(3, 0, kH, true));
            seq += 3;
            if (!sent) {
                lost = 1;
                break;
            }
            for (uint32_t q : s) {
                while (g.state() == GlState::Up && !g.complete(q))
                    g.pump(1000);
                if (!g.complete(q)) {
                    lost = 1;
                    break;
                }
                int64_t e = now_ns();
                if (last >= 0)
                    d2d.push_back(e - last);
                last = e;
                g.release(q);
            }
            if (lost)
                break;
            int y0 = sb * kBand, y1 = y0 + kBand;
            old_off += check(t[0], y0, y1, seen) + check(t[1], y0, y1, seen);
            new_off += check(t[2], 0, kH, ver);
        }
        why = g.why();
        g.stop();
    }
    printf("RESULT gltest rebind %d rounds, %d with both sampling frames in flight at the band write, in flight frames "
           "%d px off, the frame after the rebind %d px off%s%s\n",
           kRounds, raced, old_off, new_off, lost ? ", a frame lost: " : "", lost ? why.c_str() : "");
    dist("rebind done to done", d2d);
    for (Dumb& d : t)
        dumb_free(dfd, d);
    dumb_free(dfd, l);
    bool ok = !lost && raced > 0 && old_off == 0 && new_off == 0 && !d2d.empty();
    printf("RESULT gltest rebind %s\n", ok ? "pass" : "fail");
    return ok ? 0 : 2;
}

int retry_case(GlConfig c)
{
    std::string mark = "/tmp/funeos-gltest-late-" + std::to_string(getpid());
    unlink(mark.c_str());
    c.writer = true;
    c.env.push_back("FUNEOS_GL_SIM_LATE=" + mark);
    GlClient g(c);
    int64_t t0 = now_ns();
    bool first = g.start() && g.wait_up();
    GlFault f0 = g.fault();
    printf("RESULT gltest retry first start up %d fault %d '%s' after %.3f ms\n", first, (int)f0, g.why().c_str(),
           (now_ns() - t0) / 1e6);
    reap(g, 35000000000);
    bool prep = g.retry_prep();
    int64_t a = now_ns();
    g.flush_files();
    int64_t b = now_ns();
    while (prep && !g.retry_ready() && now_ns() - b < 5000000000)
        usleep(1000);
    int64_t s0 = now_ns();
    bool again = prep && g.retry() && g.wait_up();
    int64_t s1 = now_ns();
    printf("RESULT gltest retry prep %d, flush_files %.3f ms with the retry's writes queued, retry to hello %.3f ms, "
           "up %d fault %d '%s'\n",
           prep, (b - a) / 1e6, (s1 - s0) / 1e6, again, (int)g.fault(), g.why().c_str());
    g.stop();
    unlink(mark.c_str());
    bool ok = !first && f0 == GlFault::Init && prep && again;
    printf("RESULT gltest retry %s\n", ok ? "refused once, then accepted" : "fail");
    return ok ? 0 : 2;
}

void gl_tasks(const char* when)
{
    DIR* d = opendir("/proc");
    if (!d)
        return;
    int procs = 0, tasks = 0;
    std::string each;
    while (dirent* e = readdir(d)) {
        if (e->d_name[0] < '1' || e->d_name[0] > '9')
            continue;
        std::string dir = std::string("/proc/") + e->d_name, st = read_text(dir + "/status");
        size_t u = st.find("\nUid:");
        if (u == std::string::npos || strtoul(st.c_str() + u + 5, nullptr, 10) != board::kGlId)
            continue;
        int n = 0;
        if (DIR* td = opendir((dir + "/task").c_str())) {
            while (dirent* t = readdir(td))
                n += t->d_name[0] != '.';
            closedir(td);
        }
        size_t a = st.find("Name:\t"), b = st.find('\n', a);
        each += " pid " + std::string(e->d_name) + " " +
                (a == std::string::npos ? std::string("?") : st.substr(a + 6, b - a - 6)) + " " + std::to_string(n) +
                " tasks;";
        procs++;
        tasks += n;
    }
    closedir(d);
    printf("RESULT gltest uid %u tasks %s: %d processes, %d tasks;%s\n", (unsigned)board::kGlId, when, procs, tasks,
           each.c_str());
}

std::string copy_set(const std::string& from, const std::string& to, const std::string& scratch, std::string& sha)
{
    constexpr off_t kSetMax = 100ll << 20;
    char real[PATH_MAX], home[PATH_MAX];
    if (!realpath(from.c_str(), real))
        return "realpath of " + from + ": " + strerror(errno);
    std::string rp = real, sp = realpath(scratch.c_str(), home) ? home : scratch;
    if (rp.compare(0, sp.size() + 1, sp + "/") == 0)
        return from + " is inside " + sp;
    int in = open(real, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (in < 0)
        return "open " + from + ": " + strerror(errno);
    struct stat st;
    if (fstat(in, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size > kSetMax) {
        close(in);
        return from + " is not a regular file of at most 100 MiB";
    }
    int out = open(to.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (out < 0) {
        close(in);
        return "open " + to + ": " + strerror(errno);
    }
    sig::Sha256 h;
    std::string err;
    char b[65536];
    off_t total = 0;
    for (;;) {
        ssize_t n = read(in, b, sizeof b);
        if (n < 0)
            err = "read " + from + ": " + strerror(errno);
        if (n <= 0)
            break;
        h.add(b, (size_t)n);
        for (ssize_t done = 0; done < n && err.empty();) {
            ssize_t w = write(out, b + done, (size_t)(n - done));
            if (w <= 0)
                err = "write " + to + ": " + (w < 0 ? strerror(errno) : "no bytes written");
            else
                done += w;
        }
        total += n;
        if (err.empty() && total > kSetMax)
            err = from + " grew past 100 MiB during the copy";
        if (!err.empty())
            break;
    }
    close(in);
    if (close(out) != 0 && err.empty())
        err = "close " + to + ": " + strerror(errno);
    uint8_t d[sig::kShaLen];
    h.end(d);
    char x[2 * sig::kShaLen + 1];
    for (size_t k = 0; k < sig::kShaLen; k++)
        snprintf(x + 2 * k, 3, "%02x", d[k]);
    sha = x;
    return err;
}

std::string set_need(const std::string& set, int targets, GlConfig& c)
{
    GlsReader rd;
    if (!rd.open(set))
        return set + ": " + rd.why();
    std::map<uint32_t, uint64_t> live;
    uint64_t sum = 0, peak = 0;
    for (GlsRec k = rd.next(); k != GlsRec::End; k = rd.next()) {
        if (k == GlsRec::Bad)
            return set + ": " + rd.why();
        if (k != GlsRec::Tex)
            continue;
        uint64_t b = (uint64_t)(((uint32_t)rd.tex.w + 15) & ~15u) * (uint64_t)rd.tex.h * 4;
        sum = sum - live[rd.tex.id] + b;
        live[rd.tex.id] = b;
        peak = std::max(peak, sum);
    }
    uint64_t kb = (peak + (uint64_t)targets * kGlsW * kGlsH * 4 + 1023) >> 10;
    std::string mi = read_text("/proc/meminfo");
    size_t a = mi.find("CmaFree:");
    long long cma = a == std::string::npos ? -1 : strtoll(mi.c_str() + a + 8, nullptr, 10);
    c.as_bytes = gl_as_bytes(kb);
    printf("RESULT gltest scene set buffers %llu kB (%zu textures, at most %llu kB live, %d targets), CmaFree %lld kB, "
           "RLIMIT_AS %llu kB\n",
           (unsigned long long)kb, live.size(), (unsigned long long)(peak >> 10), targets, cma,
           (unsigned long long)(c.as_bytes >> 10));
    if (cma < 0)
        return "CmaFree unreadable";
    if (kb > (uint64_t)cma)
        return "the set's buffers need " + std::to_string(kb) + " kB, CmaFree " + std::to_string(cma) + " kB";
    return "";
}

int probe_case(const GlConfig& c, int dfd, bool linear, const int (&len)[2])
{
    constexpr int kPer = 60;
    const char* name = linear ? "linear" : "nearest";
    printf("RESULT gltest probe %s layers x %d y %d\n", name, len[0], len[1]);
    const double scales[] = {0.5, 0.75, 0.953125, 1.0, 1.1875};
    const double ds[] = {1.0 / 4096, 1.0 / 1024, 1.0 / 256, 1.0 / 128, 1.0 / 64,
                         3.0 / 128,  1.0 / 32,   3.0 / 64,  1.0 / 16};
    struct Place {
        int axis;
        double scale, x0;
        int k, n;
    };
    std::vector<Place> places;
    for (int axis : {0, 1})
        for (double sc : scales)
            for (int k : {1, 600}) {
                int span = axis ? kH : kW, n = std::min(len[axis] - 1 - k, (int)std::ceil(span / sc) + 2);
                if (k > 1 && n < (int)std::ceil(span / sc))
                    continue;
                std::vector<double> xs = {0.0, 0.25, 0.5};
                for (double d : ds) {
                    xs.push_back(0.5 - d);
                    xs.push_back(0.5 + d);
                }
                for (double x0 : xs)
                    places.push_back({axis, sc, x0, k, n});
            }
    auto texel = [&](int x) {
        return linear ? (uint32_t)((x & 1) ? 0xFF0000u : 0u) | (uint32_t)(x & 0xFF) << 8 | 0x55u
                      : (uint32_t)(x & 0xFF) << 16 | (uint32_t)(x >> 8 & 0xFF) << 8 | 0x55u;
    };
    Dumb t, l[2];
    bool made = dfd >= 0 && dumb(dfd, t, kW, kH) && dumb(dfd, l[0], (len[0] + 15) & ~15, 3) &&
                dumb(dfd, l[1], 16, len[1]);
    if (!made) {
        printf("RESULT gltest probe %s dumb fail %s\n", name, strerror(errno));
        dumb_free(dfd, t);
        dumb_free(dfd, l[0]);
        dumb_free(dfd, l[1]);
        return 2;
    }
    for (int y = 0; y < 3; y++)
        for (int x = 0; x < len[0]; x++)
            l[0].px[(size_t)y * (l[0].pitch / 4) + x] = texel(x);
    for (int y = 0; y < len[1]; y++)
        for (int x = 0; x < 3; x++)
            l[1].px[(size_t)y * (l[1].pitch / 4) + x] = texel(y);
    for (size_t i = 0; i < (size_t)(t.pitch / 4) * kH; i++)
        t.px[i] = 0;
    bool ok = false;
    std::string why;
    uint64_t all = 0, all_off = 0, beyond = 0;
    auto judge = [&](const Place& pl, int line) {
        int stride = (int)(t.pitch / 4), span = pl.axis ? kH : kW;
        auto at = [&](int v) { return pl.axis ? t.px[(size_t)v * stride + line] : t.px[(size_t)line * stride + v]; };
        uint64_t n = 0, off = 0, bins[7] = {}, up = 0, down = 0, edge_out = 0;
        int worst = 0, werr = 0;
        for (int v = 0; !linear && v < span; v++) {
            uint32_t got = at(v);
            int pick = (int)(got >> 16 & 0xFF) | (int)(got >> 8 & 0xFF) << 8;
            bool drawn = (got & 0xFF) == 0x55;
            bool first = drawn && (v == 0 || (at(v - 1) & 0xFF) != 0x55);
            bool last = drawn && (v == span - 1 || (at(v + 1) & 0xFF) != 0x55);
            if ((first || last) && (pick < pl.k || pick >= pl.k + pl.n))
                edge_out++;
        }
        std::vector<bool> seen(256, false);
        int v0 = (int)std::ceil(pl.x0) + 2, v1 = std::min(span, (int)std::floor(pl.x0 + pl.n * pl.scale)) - 3;
        for (int v = v0; v < v1; v++) {
            double x = pl.k + (v + 0.5 - pl.x0) / pl.scale;
            uint32_t got = at(v);
            int diff = 0;
            double grid = x;
            if (linear) {
                int64_t q = (int64_t)std::floor(32.0 * x), pp = q - 16, ti = pp >> 5, fw = pp & 31;
                int ri = (int)(texel((int)ti) >> 16 & 0xFF), rj = (int)(texel((int)ti + 1) >> 16 & 0xFF);
                int cpu = ((ri << 5) + (rj - ri) * (int)fw + 16) >> 5;
                double wf = (x - 0.5) - std::floor(x - 0.5);
                int fi = (int)std::floor(x - 0.5);
                double exact = (texel(fi) >> 16 & 0xFF) * (1 - wf) + (texel(fi + 1) >> 16 & 0xFF) * wf;
                int g8 = (int)(got >> 16 & 0xFF);
                diff = g8 - cpu;
                werr = std::max(werr, (int)std::lround(std::fabs(g8 - exact) * 16));
                seen[(size_t)g8] = true;
                grid = 32.0 * x;
            } else {
                int want = (int)std::floor(x), pick = (int)(got >> 16 & 0xFF) | (int)(got >> 8 & 0xFF) << 8;
                diff = pick - want;
            }
            n++;
            int w = std::abs(diff);
            worst = std::max(worst, w);
            if (w > (linear ? 1 : 0)) {
                off++;
                up += diff > 0;
                down += diff < 0;
                double fr = grid - std::floor(grid), dist = std::min(fr, 1 - fr);
                const double edge[] = {1e-12, 1.0 / 4096, 1.0 / 1024, 1.0 / 256, 1.0 / 128, 1.0 / 64};
                int b = 0;
                while (b < 6 && dist >= edge[b])
                    b++;
                bins[b]++;
                beyond += (linear ? dist / 32 : dist) >= 1.0 / 1024;
            }
        }
        all += n;
        all_off += off;
        int distinct = (int)std::count(seen.begin(), seen.end(), true);
        printf("RESULT gltest probe %s %s scale %.6f k %d x0 %.6f: %llu px, %llu off (%llu up, %llu down), worst %d; "
               "off by grid distance (%s): exact %llu, <1/4096 %llu, <1/1024 %llu, <1/256 %llu, <1/128 %llu, "
               "<1/64 %llu, more %llu; edge texel outside the sub rect %llu%s\n",
               name, pl.axis ? "y" : "x", pl.scale, pl.k, pl.x0, (unsigned long long)n, (unsigned long long)off,
               (unsigned long long)up, (unsigned long long)down, worst, linear ? "weight steps" : "texels",
               (unsigned long long)bins[0], (unsigned long long)bins[1], (unsigned long long)bins[2],
               (unsigned long long)bins[3], (unsigned long long)bins[4], (unsigned long long)bins[5],
               (unsigned long long)bins[6], (unsigned long long)edge_out,
               linear ? (", " + std::to_string(distinct) + " distinct values, max off the float weight " +
                         std::to_string(werr / 16.0) + " levels")
                            .c_str()
                      : "");
    };
    {
        GlClient g(c);
        ok = g.start() && g.wait_up() &&
             g.import(1, t.fd, kW, kH, t.pitch, DRM_FORMAT_XRGB8888, gp::Role::Target) &&
             g.import(2, l[0].fd, len[0], 3, l[0].pitch, DRM_FORMAT_XRGB8888, gp::Role::Layer) &&
             g.import(3, l[1].fd, 3, len[1], l[1].pitch, DRM_FORMAT_XRGB8888, gp::Role::Layer) && g.wait_acks() &&
             g.imported(1) && g.imported(2) && g.imported(3);
        uint32_t seq = 0;
        for (size_t at = 0; ok && at < places.size(); seq++) {
            size_t end = at;
            while (end < places.size() && end - at < (size_t)kPer && places[end].axis == places[at].axis)
                end++;
            GlFrameCmd f;
            f.target = 1;
            f.damage = GlRect{0, 0, kW, kH};
            for (size_t i = at; i < end; i++) {
                const Place& pl = places[i];
                GlDraw& d = f.draws[f.count++];
                int line = (int)(i - at);
                d.op = GlOp::Quad;
                d.src[0] = pl.axis ? 3 : 2;
                d.dirty = 1;
                d.fmt = GlFmt::Opaque;
                d.blend = GlBlend::Copy;
                d.filter = linear ? GlFilter::Linear : GlFilter::Nearest;
                float len = (float)(pl.n * pl.scale);
                if (pl.axis) {
                    d.sub[0] = GlRect{1, pl.k, 2, pl.k + pl.n};
                    d.clip = GlRect{line, 0, line + 1, kH};
                    gl_rect(d.m, (float)line, (float)pl.x0, 1.0f, len, kW, kH);
                } else {
                    d.sub[0] = GlRect{pl.k, 1, pl.k + pl.n, 2};
                    d.clip = GlRect{0, line, kW, line + 1};
                    gl_rect(d.m, (float)pl.x0, (float)line, len, 1.0f, kW, kH);
                }
            }
            uint32_t q = seq + 1;
            if (!g.frame(q, f)) {
                ok = false;
                break;
            }
            while (g.state() == GlState::Up && !g.complete(q))
                g.pump(1000);
            ok = g.complete(q);
            if (!ok)
                break;
            for (size_t i = at; i < end; i++)
                judge(places[i], (int)(i - at));
            g.release(q);
            at = end;
        }
        why = g.why();
    }
    int bad = !ok;
    printf("RESULT gltest probe %s: %zu placements, %llu px, %llu off%s%s\n", name, places.size(),
           (unsigned long long)all, (unsigned long long)all_off, ok ? "" : ", helper: ", ok ? "" : why.c_str());
    if (ok)
        printf("RESULT gltest probe %s bound 1/1024 texel: %llu px beyond\n", name, (unsigned long long)beyond);
    dumb_free(dfd, t);
    dumb_free(dfd, l[0]);
    dumb_free(dfd, l[1]);
    return bad ? 2 : 0;
}

int blend_case(const GlConfig& c, int dfd, const std::string& scratch)
{
    constexpr int kN = 256, kGroundY = 300;
    Dumb t, d, l;
    bool made = dfd >= 0 && dumb(dfd, t, kW, kH) && dumb(dfd, d, kN, kN) && dumb(dfd, l, kN, 1);
    if (!made) {
        printf("RESULT gltest probe blend dumb fail %s\n", strerror(errno));
        dumb_free(dfd, t);
        dumb_free(dfd, d);
        dumb_free(dfd, l);
        return 2;
    }
    for (size_t i = 0; i < (size_t)(t.pitch / 4) * kH; i++)
        t.px[i] = 0;
    for (int y = 0; y < kN; y++)
        for (int x = 0; x < kN; x++)
            d.px[(size_t)y * (d.pitch / 4) + x] = 0xFF000000u | (uint32_t)y * 0x010101u;
    for (int x = 0; x < kN; x++)
        l.px[x] = (uint32_t)x << 24;
    GlFrameCmd f;
    f.target = 1;
    f.damage = GlRect{0, 0, kW, kH};
    auto quad = [&](uint32_t src, GlFmt fmt, GlBlend blend, GlRect sub, GlRect clip) {
        GlDraw& g = f.draws[f.count++];
        g.op = GlOp::Quad;
        g.src[0] = src;
        g.dirty = 1;
        g.fmt = fmt;
        g.blend = blend;
        g.filter = GlFilter::Nearest;
        g.sub[0] = sub;
        g.clip = clip;
        gl_rect(g.m, (float)clip.x0, (float)clip.y0, (float)(clip.x1 - clip.x0), (float)(clip.y1 - clip.y0), kW, kH);
        return &g;
    };
    quad(2, GlFmt::Opaque, GlBlend::Copy, GlRect{0, 0, kN, kN}, GlRect{0, 0, kN, kN});
    quad(3, GlFmt::Premul, GlBlend::Over, GlRect{0, 0, kN, 1}, GlRect{0, 0, kN, kN});
    quad(3, GlFmt::Ground, GlBlend::Copy, GlRect{0, 0, kN, 1}, GlRect{0, kGroundY, kN, kGroundY + 1})->color =
        0xFF111111u;
    bool ok = false;
    std::string why;
    {
        GlClient g(c);
        ok = g.start() && g.wait_up() &&
             g.import(1, t.fd, kW, kH, t.pitch, DRM_FORMAT_XRGB8888, gp::Role::Target) &&
             g.import(2, d.fd, kN, kN, d.pitch, DRM_FORMAT_XRGB8888, gp::Role::Layer) &&
             g.import(3, l.fd, kN, 1, l.pitch, DRM_FORMAT_ARGB8888, gp::Role::Layer) && g.wait_acks() &&
             g.imported(1) && g.imported(2) && g.imported(3) && g.frame(1, f);
        while (ok && g.state() == GlState::Up && !g.complete(1))
            g.pump(1000);
        ok = ok && g.complete(1);
        why = g.why();
        if (ok)
            g.release(1);
    }
    if (!ok) {
        printf("RESULT gltest probe blend: helper: %s\n", why.c_str());
        dumb_free(dfd, t);
        dumb_free(dfd, d);
        dumb_free(dfd, l);
        return 2;
    }
    auto at = [&](int x, int y) { return t.px[(size_t)y * (t.pitch / 4) + x]; };
    struct Form {
        const char* name;
        int (*f)(int, int);
        uint64_t hit;
    };
    Form forms[] = {
        {"round", [](int g, int m) { return (g * (255 - m) + 127) / 255; }, 0},
        {"floor", [](int g, int m) { return g * (255 - m) / 255; }, 0},
        {"shift8", [](int g, int m) { return (g * (255 - m)) >> 8; }, 0},
        {"shift8 round", [](int g, int m) { return (g * (255 - m) + 128) >> 8; }, 0},
        {"shift8 of 256", [](int g, int m) { return (g * (256 - m)) >> 8; }, 0},
        {"mul255 round", [](int g, int m) { return (g * (255 - m) + 128 + ((g * (255 - m) + 128) >> 8)) >> 8; }, 0},
    };
    uint64_t lanes = 0;
    std::string path = scratch + "/blend.tab";
    FILE* out = fopen(path.c_str(), "w");
    for (int y = 0; y < kN; y++) {
        for (int x = 0; x < kN; x++) {
            uint32_t v = at(x, y);
            int r = (int)(v >> 16 & 255), gr = (int)(v >> 8 & 255), b = (int)(v & 255);
            lanes += r != gr || r != b;
            for (Form& fm : forms)
                fm.hit += fm.f(y, x) == r;
            if (out)
                fprintf(out, "%d%c", r, x + 1 < kN ? ' ' : '\n');
        }
    }
    if (out)
        fclose(out);
    for (const Form& fm : forms)
        printf("RESULT gltest probe blend over: %s matches %llu of %d (ground, alpha) pairs\n", fm.name,
               (unsigned long long)fm.hit, kN * kN);
    std::string row;
    for (int x = 0; x < kN; x++)
        row += std::to_string((int)(at(x, 17) >> 16 & 255)) + (x + 1 < kN ? "," : "");
    printf("RESULT gltest probe blend over ground 17, alpha 0 to 255: %s\n", row.c_str());
    int gmiss = 0, gfirst = -1;
    for (int x = 0; x < kN; x++) {
        uint32_t v = at(x, kGroundY);
        int want = (17 * (255 - x) + 127) / 255;
        bool hit = (int)(v >> 16 & 255) == want && (int)(v >> 8 & 255) == want && (int)(v & 255) == want;
        if (!hit && gfirst < 0)
            gfirst = x;
        gmiss += !hit;
    }
    printf("RESULT gltest probe blend: lanes differing %llu; ground format on 17: %d of %d alphas off the store's "
           "rounding, first at alpha %d; table %s%s\n",
           (unsigned long long)lanes, gmiss, kN, gfirst, path.c_str(), out ? "" : " (not written)");
    dumb_free(dfd, t);
    dumb_free(dfd, d);
    dumb_free(dfd, l);
    return gmiss ? 1 : 0;
}

int scene_case(const GlConfig& c, int dfd, const std::string& from, const std::string& scratch,
               const std::string& dump_fam, const std::string& dump_dir)
{
    struct Lay {
        Dumb d;
        int w = 0, h = 0;
    };
    GlsRun run;
    GlsReader rd;
    std::string set = scratch + "/scene.gls", sha;
    run.err = copy_set(from, set, scratch, sha);
    if (run.err.empty() && !rd.open(set))
        run.err = set + ": " + rd.why();
    if (run.err.empty()) {
        struct stat st;
        printf("RESULT gltest scene set %s: %lld bytes, sha256 %s, %s\n", from.c_str(),
               stat(set.c_str(), &st) == 0 ? (long long)st.st_size : -1LL, sha.c_str(), gls_head_line(rd.head).c_str());
        if (std::string(FUNEOS_VERSION) == "dev")
            run.err = "this gltest is a dev build, build it with FUNEOS_VERSION set";
        else if (rd.head.version == "dev")
            run.err = "the set comes from a dev build";
        else
            run.err = gls_mismatch(rd.head, gls_head(rd.head.tex_w, rd.head.tex_h, FUNEOS_VERSION));
    }
    GlConfig cc = c;
    if (run.err.empty())
        run.err = set_need(set, 1, cc);
    Dumb t;
    if (run.err.empty() && (dfd < 0 || !dumb(dfd, t, kGlsW, kGlsH)))
        run.err = std::string("target dumb buffer: ") + strerror(errno);
    std::map<uint32_t, Lay> lay;
    struct stat dd;
    if (run.err.empty() && !dump_fam.empty() && (lstat(dump_dir.c_str(), &dd) != 0 || !S_ISDIR(dd.st_mode)))
        run.err = "dump dir " + dump_dir + " is not a directory";
    std::string at_fam;
    int at_frame = 0, dumped = 0;
    if (run.err.empty()) {
        gl_tasks("at the start");
        GlClient g(cc);
        if (!g.start() || !g.wait_up() ||
            !g.import(kGlsTarget, t.fd, kGlsW, kGlsH, t.pitch, DRM_FORMAT_XRGB8888, gp::Role::Target) ||
            !g.wait_acks() || !g.imported(kGlsTarget)) {
            run.err = "helper not up: " + g.why();
            printf("RESULT gltest helper log: %s\n", read_text(c.data_dir + "/funeos-gl.log").c_str());
        } else {
            uint32_t seq = 0;
            run = gls_replay(
                rd,
                [&](const GlsTex& x) {
                    Lay& l = lay[x.id];
                    if (l.w != x.w || l.h != x.h) {
                        if (l.d.px && (!g.forget(x.id) || !g.wait_acks()))
                            return false;
                        dumb_free(dfd, l.d);
                        l.w = l.h = 0;
                        if (!dumb(dfd, l.d, (uint32_t)(x.w + 15) & ~15u, (uint32_t)x.h) ||
                            !g.import(x.id, l.d.fd, (uint32_t)x.w, (uint32_t)x.h, l.d.pitch, DRM_FORMAT_ARGB8888,
                                      gp::Role::Layer) ||
                            !g.wait_acks() || !g.imported(x.id))
                            return false;
                        l.w = x.w;
                        l.h = x.h;
                    }
                    for (int y = 0; y < x.h; y++)
                        memcpy(l.d.px + (size_t)y * (l.d.pitch / 4), x.px.data() + (size_t)y * x.w, (size_t)x.w * 4);
                    return true;
                },
                [&](const GlsFrame& f, int* stride) -> const uint32_t* {
                    GlFrameCmd cmd = f.cmd;
                    cmd.target = kGlsTarget;
                    for (uint32_t k = 0; k < cmd.count; k++)
                        cmd.draws[k].dirty = (1u << gl_srcs(cmd.draws[k].op)) - 1;
                    uint32_t s = ++seq;
                    if (!g.frame(s, cmd))
                        return nullptr;
                    while (g.state() == GlState::Up && !g.complete(s))
                        g.pump(1000);
                    if (!g.complete(s))
                        return nullptr;
                    g.release(s);
                    *stride = (int)(t.pitch / 4);
                    at_frame = rd.name == at_fam ? at_frame + 1 : 0;
                    at_fam = rd.name;
                    if (!dump_fam.empty() && rd.name == dump_fam) {
                        std::string base = dump_fam;
                        std::replace(base.begin(), base.end(), ' ', '_');
                        base = dump_dir + "/" + base + "-f" + std::to_string(at_frame);
                        bool ok = put_raw(base + "-got.raw", t.px, *stride) &&
                                  put_raw(base + "-cpu.raw", f.cpu.data(), kGlsW);
                        printf("RESULT gltest scene dump %s-{got,cpu}.raw: %s\n", base.c_str(),
                               ok ? "written" : strerror(errno));
                        dumped += ok;
                    }
                    return t.px;
                });
            if (run.err.empty() && !dump_fam.empty() && !dumped)
                run.err = "no frame of family " + dump_fam + " dumped";
            if (!run.err.empty() && g.state() != GlState::Up)
                run.err += ", helper " + g.why();
            gl_tasks("at the end");
        }
        g.stop();
    }
    for (auto& l : lay)
        dumb_free(dfd, l.second.d);
    dumb_free(dfd, t);
    printf("%s\n", run.line().c_str());
    return run.pass() ? 0 : 2;
}

int scene_time(const GlConfig& c, int dfd, const std::string& from, const std::string& scratch, int depth, bool kept,
               int repeat)
{
    struct Lay {
        Dumb d;
        int w = 0, h = 0;
    };
    struct Fam {
        std::string name;
        std::vector<int64_t> render, interval;
    };
    GlsReader rd;
    std::string set = scratch + "/scene.gls", sha, err = copy_set(from, set, scratch, sha);
    if (err.empty() && !rd.open(set))
        err = set + ": " + rd.why();
    if (err.empty())
        err = gls_mismatch(rd.head, gls_head(rd.head.tex_w, rd.head.tex_h, rd.head.version));
    if (err.empty() && kept && !(rd.head.flags & kGlsDirtyKept))
        err = "the set has no recorded dirty bits, time it with --dirty all";
    GlConfig cc = c;
    if (err.empty())
        err = set_need(set, 2, cc);
    Dumb t[2];
    if (err.empty() && (dfd < 0 || !dumb(dfd, t[0], kGlsW, kGlsH) || !dumb(dfd, t[1], kGlsW, kGlsH)))
        err = std::string("target dumb buffers: ") + strerror(errno);
    std::map<uint32_t, Lay> lay;
    std::vector<Fam> fams;
    if (err.empty()) {
        printf("RESULT gltest scene time set %s, sha256 %s, %s, depth %d, dirty %s, %d per frame\n", from.c_str(),
               sha.c_str(), gls_head_line(rd.head).c_str(), depth, kept ? "kept" : "all", repeat);
        GlClient g(cc);
        if (!g.start() || !g.wait_up() ||
            !g.import(kGlsTarget, t[0].fd, kGlsW, kGlsH, t[0].pitch, DRM_FORMAT_XRGB8888, gp::Role::Target) ||
            !g.import(kGlsTarget + 1, t[1].fd, kGlsW, kGlsH, t[1].pitch, DRM_FORMAT_XRGB8888, gp::Role::Target) ||
            !g.wait_acks() || !g.imported(kGlsTarget) || !g.imported(kGlsTarget + 1)) {
            err = "helper not up: " + g.why();
            printf("RESULT gltest helper log: %s\n", read_text(c.data_dir + "/funeos-gl.log").c_str());
        } else {
            std::vector<std::pair<uint32_t, int64_t>> flight;
            int64_t last = -1;
            uint32_t seq = 0;
            auto drain = [&](size_t keep) {
                while (flight.size() > keep) {
                    uint32_t q = flight.front().first;
                    while (g.state() == GlState::Up && !g.complete(q))
                        g.pump(1000);
                    if (!g.complete(q))
                        return false;
                    int64_t e = now_ns();
                    if (!fams.empty()) {
                        fams.back().render.push_back(e - flight.front().second);
                        if (last >= 0)
                            fams.back().interval.push_back(e - last);
                    }
                    last = e;
                    g.release(q);
                    flight.erase(flight.begin());
                }
                return true;
            };
            for (GlsRec k = rd.next(); err.empty() && k != GlsRec::End; k = rd.next()) {
                if (k == GlsRec::Bad) {
                    err = set + ": " + rd.why();
                } else if (k == GlsRec::Family) {
                    if (!drain(0))
                        err = "frame lost: " + g.why();
                    fams.push_back({rd.name, {}, {}});
                    last = -1;
                } else if (k == GlsRec::Tex) {
                    const GlsTex& x = rd.tex;
                    Lay& l = lay[x.id];
                    if (!drain(0)) {
                        err = "frame lost: " + g.why();
                        continue;
                    }
                    if (l.w != x.w || l.h != x.h) {
                        if (l.d.px && (!g.forget(x.id) || !g.wait_acks()))
                            err = "forget " + std::to_string(x.id) + ": " + g.why();
                        dumb_free(dfd, l.d);
                        l.w = l.h = 0;
                        if (err.empty() &&
                            (!dumb(dfd, l.d, (uint32_t)(x.w + 15) & ~15u, (uint32_t)x.h) ||
                             !g.import(x.id, l.d.fd, (uint32_t)x.w, (uint32_t)x.h, l.d.pitch, DRM_FORMAT_ARGB8888,
                                       gp::Role::Layer) ||
                             !g.wait_acks() || !g.imported(x.id)))
                            err = "import " + std::to_string(x.id) + ": " + g.why();
                        l.w = x.w;
                        l.h = x.h;
                    }
                    for (int y = 0; err.empty() && y < x.h; y++)
                        memcpy(l.d.px + (size_t)y * (l.d.pitch / 4), x.px.data() + (size_t)y * x.w, (size_t)x.w * 4);
                } else if (k == GlsRec::Frame) {
                    if (!drain((size_t)depth - 1)) {
                        err = "frame lost: " + g.why();
                        continue;
                    }
                    for (int rep = 0; err.empty() && rep < repeat; rep++) {
                        if (rep && !drain((size_t)depth - 1)) {
                            err = "frame lost: " + g.why();
                            break;
                        }
                        GlFrameCmd cmd = rd.frame.cmd;
                        cmd.target = kGlsTarget + (seq & 1);
                        for (uint32_t d = 0; d < cmd.count; d++)
                            cmd.draws[d].dirty = !kept ? (1u << gl_srcs(cmd.draws[d].op)) - 1
                                                 : rep ? 0
                                                       : cmd.draws[d].dirty;
                        uint32_t q = ++seq;
                        int64_t a = now_ns();
                        if (!g.frame(q, cmd))
                            err = "frame " + std::to_string(q) + " not sent: " + g.why();
                        else
                            flight.push_back({q, a});
                    }
                }
            }
            if (err.empty() && !drain(0))
                err = "frame lost: " + g.why();
        }
        g.stop();
    }
    for (const Fam& f : fams) {
        dist(("scene " + f.name + " depth " + std::to_string(depth) + " post to done").c_str(), f.render);
        dist(("scene " + f.name + " depth " + std::to_string(depth) + " done to done").c_str(), f.interval);
    }
    for (auto& l : lay)
        dumb_free(dfd, l.second.d);
    for (Dumb& d : t)
        dumb_free(dfd, d);
    printf("RESULT gltest scene time %s\n", err.empty() ? "pass" : ("fail: " + err).c_str());
    return err.empty() ? 0 : 2;
}

}

int main(int argc, char** argv)
{
    setvbuf(stdout, nullptr, _IOLBF, 0);
    std::string exe = "/usr/bin/funeos-gl";
    int frames = 500, depth = 0, dirty = 0, repeat = 1, probe = 0, plen[2] = {1442, 2562};
    std::vector<std::string> env;
    bool root = false, imports = false, proto1 = false, retry = false, scene = false, rgb565 = false, rebind = false,
         usage = false;
    std::string from, dump_fam, dump_dir;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--exe") && i + 1 < argc)
            exe = argv[++i];
        else if (!strcmp(argv[i], "--frames") && i + 1 < argc)
            frames = std::max(10, atoi(argv[++i]));
        else if (!strcmp(argv[i], "--root"))
            root = true;
        else if (!strcmp(argv[i], "--imports"))
            imports = true;
        else if (!strcmp(argv[i], "--proto1"))
            proto1 = true;
        else if (!strcmp(argv[i], "--retry"))
            retry = true;
        else if (!strcmp(argv[i], "--rgb565"))
            rgb565 = true;
        else if (!strcmp(argv[i], "--rebind"))
            rebind = true;
        else if (!strcmp(argv[i], "--scene"))
            scene = true;
        else if (!strcmp(argv[i], "--set") && i + 1 < argc)
            from = argv[++i];
        else if (!strcmp(argv[i], "--repeat") && i + 1 < argc && atoi(argv[i + 1]) >= 1)
            repeat = std::min(1000, atoi(argv[++i]));
        else if (!strcmp(argv[i], "--env") && i + 1 < argc && strchr(argv[i + 1], '=') &&
                 !strncmp(argv[i + 1], "FUNEOS_GL_", 10))
            env.push_back(argv[++i]);
        else if (!strcmp(argv[i], "--probe") && i + 1 < argc &&
                 (!strcmp(argv[i + 1], "nearest") || !strcmp(argv[i + 1], "linear") ||
                  !strcmp(argv[i + 1], "blend"))) {
            i++;
            probe = !strcmp(argv[i], "blend") ? 3 : !strcmp(argv[i], "linear") ? 2 : 1;
        }
        else if (!strcmp(argv[i], "--long") && i + 1 < argc &&
                 sscanf(argv[i + 1], "%d,%d", &plen[0], &plen[1]) == 2 && plen[0] >= 64 && plen[0] <= 8192 &&
                 plen[1] >= 64 && plen[1] <= 8192)
            i++;
        else if (!strcmp(argv[i], "--dump") && i + 2 < argc) {
            dump_fam = argv[++i];
            dump_dir = argv[++i];
        } else if (!strcmp(argv[i], "--depth") && i + 1 < argc &&
                 (!strcmp(argv[i + 1], "1") || !strcmp(argv[i + 1], "2")))
            depth = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--dirty") && i + 1 < argc &&
                 (!strcmp(argv[i + 1], "kept") || !strcmp(argv[i + 1], "all")))
            dirty = !strcmp(argv[++i], "kept") ? 1 : 2;
        else
            usage = true;
    }
    if (usage || scene != !from.empty() || (depth && !scene) || (dirty && !depth) ||
        (!dump_fam.empty() && (!scene || depth)) || (repeat > 1 && !depth) || (probe && scene) ||
        (!probe && (plen[0] != 1442 || plen[1] != 2562))) {
        fprintf(stderr,
                "usage: %s [--exe PATH] [--frames N] [--root] [--imports | --proto1 | --retry | --rgb565 | --rebind "
                "| --probe nearest|linear [--long X,Y] | --probe blend | --scene --set PATH [--depth 1|2 "
                "[--dirty kept|all] "
                "[--repeat N] | --dump FAMILY DIR]] [--env FUNEOS_GL_K=V]...\n",
                argv[0]);
        return 2;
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
    c.env = env;
    if (root)
        c.uid = c.gid = 0;
    if (imports)
        return dfd < 0 ? 2 : import_probe(c, dfd);
    if (proto1 || retry || rgb565 || rebind || scene || probe) {
        int rc = probe == 3 ? blend_case(c, dfd, scratch)
                 : probe    ? probe_case(c, dfd, probe == 2, plen)
                 : proto1 ? proto1_case(c)
                 : retry  ? retry_case(c)
                 : rgb565 ? rgb565_case(c, dfd)
                 : rebind ? rebind_case(c, dfd)
                 : depth  ? scene_time(c, dfd, from, scratch, depth, dirty != 2, repeat)
                          : scene_case(c, dfd, from, scratch, dump_fam, dump_dir);
        if (dfd >= 0)
            close(dfd);
        for (const char* f : {"/gpu.pend", "/gpufail", "/gpuhung", "/gpu.hang", "/funeos-gl.log", "/funeos-gl.log.1",
                              "/scene.gls"})
            unlink((scratch + f).c_str());
        rmdir(scratch.c_str());
        return rc;
    }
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
            f.damage = GlRect{0, 0, kW, kH};
            bool clear = i % 10 == 9;
            if (!clear) {
                f.count = 4;
                for (uint32_t k = 0; k < f.count; k++)
                    f.draws[k].clip = f.damage;
                f.draws[0].op = GlOp::Quad;
                f.draws[0].src[0] = 3;
                f.draws[0].sub[0] = GlRect{0, 0, kW, kH};
                f.draws[0].dirty = 1;
                gl_rect(f.draws[0].m, 0, 0, kW, kH, kW, kH);
                f.draws[1].op = GlOp::Fill;
                f.draws[1].color = col;
                gl_rect(f.draws[1].m, 0, 640, 360, 320, kW, kH);
                f.draws[2].op = GlOp::Quad;
                f.draws[2].src[0] = 4;
                f.draws[2].sub[0] = GlRect{0, 0, kLw, kLh};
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
        f.damage = GlRect{0, 0, kW, kH};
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
