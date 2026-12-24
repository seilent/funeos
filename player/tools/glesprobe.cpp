#include "glcommon.h"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <dirent.h>
#include <drm/drm.h>
#include <drm/drm_fourcc.h>
#include <drm/drm_mode.h>
#include <fcntl.h>
#include <functional>
#include <linux/dma-buf.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <ucontext.h>
#include <unistd.h>
#include <vector>

namespace {

using namespace glc;

struct g2d_buf {
    void* handle;
    void* vaddr;
    int paddr;
    int size;
};

uint32_t seed = 0x12345678;
const char* g_item = "";

uint32_t rnd()
{
    seed ^= seed << 13;
    seed ^= seed >> 17;
    seed ^= seed << 5;
    return seed;
}

inline uint32_t mul_un8(uint32_t a, uint32_t b)
{
    uint32_t t = a * b + 0x80;
    return (t + (t >> 8)) >> 8;
}

void perspective(float* m, float deg)
{
    float a = deg * (float)M_PI / 180, c = cosf(a), s = sinf(a);
    float n = 0.1f, f = 10, d = 2.4f;
    float model[16] = {c, 0, -s, 0, 0, 1, 0, 0, s, 0, c, 0, 0, 0, -d, 1};
    float proj[16] = {d, 0, 0, 0, 0, d, 0, 0, 0, 0, (f + n) / (n - f), -1, 0, 0, 2 * f * n / (n - f), 0};
    for (int col = 0; col < 4; col++)
        for (int row = 0; row < 4; row++) {
            float v = 0;
            for (int k = 0; k < 4; k++)
                v += proj[k * 4 + row] * model[col * 4 + k];
            m[col * 4 + row] = v;
        }
}

void stats(const char* name, std::vector<int64_t>& t)
{
    std::sort(t.begin(), t.end());
    size_t n = t.size();
    printf("RESULT time %s p50 %.3f ms p95 %.3f ms min %.3f ms max %.3f ms\n", name, t[n / 2] / 1e6,
           t[n * 95 / 100] / 1e6, t[0] / 1e6, t[n - 1] / 1e6);
}

void on_fault(int sig, siginfo_t* si, void* uc)
{
    unsigned long long pc = 0, lr = 0;
#if defined(__aarch64__)
    const mcontext_t& mc = ((ucontext_t*)uc)->uc_mcontext;
    pc = mc.pc;
    lr = mc.regs[30];
#else
    (void)uc;
#endif
    fprintf(stdout, "RESULT fault sig %d addr %p pc 0x%llx lr 0x%llx item %s\n", sig, si->si_addr, pc, lr, g_item);
    fflush(stdout);
    _exit(3);
}

int compare(const char* name, const uint32_t* got, const uint32_t* want, uint32_t mask, const char* tag = "match",
            int n = kPx)
{
    int diff = 0, worst = 0, first = -1;
    for (int i = 0; i < n; i++) {
        uint32_t x = got[i] & mask, y = want[i] & mask;
        if (x == y)
            continue;
        if (first < 0)
            first = i;
        diff++;
        for (int k = 0; k < 32; k += 8)
            worst = std::max(worst, std::abs((int)(x >> k & 0xFF) - (int)(y >> k & 0xFF)));
    }
    printf("RESULT %s %s diff_px %d max_channel_diff %d", tag, name, diff, worst);
    if (first >= 0)
        printf(" first %d got 0x%08x want 0x%08x", first, got[first], want[first]);
    printf("\n");
    return worst;
}

uint32_t to_argb(uint32_t rgba)
{
    return (rgba & 0xFF00FF00) | (rgba >> 16 & 0xFF) | (rgba & 0xFF) << 16;
}

void draw_copy(Ctx& c, GLuint tex)
{
    float m[16];
    identity(m);
    c.gl.UniformMatrix4fv(c.um, 1, 0, m);
    c.gl.BindTexture(GL_TEXTURE_2D, tex);
    c.gl.DrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    c.gl.Finish();
}

int check_mem(const char* name, const uint32_t* mem, const std::vector<uint32_t>& want)
{
    std::vector<uint32_t> got(mem, mem + kPx), flip(kPx);
    for (int y = 0; y < kH; y++)
        memcpy(&flip[(size_t)y * kW], &want[(size_t)(kH - 1 - y) * kW], kW * 4);
    char n2[64];
    snprintf(n2, sizeof n2, "%s flipped", name);
    int a = compare(name, got.data(), want.data(), 0xFFFFFFFF);
    int b = compare(n2, got.data(), flip.data(), 0xFFFFFFFF);
    return std::min(a, b);
}

int dmabuf_tests(Ctx& c, GLuint tsrc, const std::vector<uint32_t>& src)
{
    const char* ext = (const char*)c.gl.GetString(GL_EXTENSIONS);
    printf("RESULT gl GL_OES_EGL_image %s\n", ext && strstr(ext, "GL_OES_EGL_image") ? "yes" : "no");
    auto alloc = (g2d_buf * (*)(int, int)) bgal::sym("g2d_alloc");
    auto release = (int (*)(g2d_buf*))bgal::sym("g2d_free");
    auto export_fd = (int (*)(g2d_buf*))bgal::sym("g2d_buf_export_fd");
    if (!alloc || !release || !export_fd) {
        printf("RESULT g2d symbols missing\n");
        return 1;
    }
    int bad = 0;
    std::vector<uint32_t> want(kPx);
    for (int i = 0; i < kPx; i++)
        want[i] = to_argb(src[i]);
    c.gl.BindTexture(GL_TEXTURE_2D, tsrc);
    c.gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    c.gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);

    g2d_buf* tb = alloc(kPx * 4, 0);
    g2d_buf* sb = alloc(kPx * 4, 0);
    int tfd = tb ? export_fd(tb) : -1, sfd = sb ? export_fd(sb) : -1;
    printf("RESULT g2d export target %d source %d\n", tfd, sfd);
    if (!is_dmabuf(tfd))
        tfd = -1;
    if (!is_dmabuf(sfd))
        sfd = -1;
    void *timg = nullptr, *simg = nullptr;
    GLuint ttex = tfd >= 0 ? image_texture(c, tfd, kW * 4, &timg) : 0;
    if (ttex && attach(c, ttex)) {
        memset(tb->vaddr, 0, kPx * 4);
        draw_copy(c, tsrc);
        bad |= check_mem("dmabuf target", (const uint32_t*)tb->vaddr, want) > 0;
        std::vector<int64_t> t;
        for (int i = 0; i < 30; i++) {
            float m[16];
            perspective(m, 5.0f + i);
            c.gl.UniformMatrix4fv(c.um, 1, 0, m);
            int64_t a = now_ns();
            c.gl.Clear(GL_COLOR_BUFFER_BIT);
            c.gl.DrawArrays(GL_TRIANGLE_STRIP, 0, 4);
            c.gl.Finish();
            t.push_back(now_ns() - a);
        }
        stats("dmabuf clear+perspective", t);
        GLuint stex = sfd >= 0 ? image_texture(c, sfd, kW * 4, &simg) : 0;
        if (stex) {
            std::vector<uint32_t> pat(kPx);
            for (auto& p : pat)
                p = rnd() | 0xFF000000;
            memcpy(sb->vaddr, pat.data(), kPx * 4);
            c.gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
            attach(c, ttex);
            draw_copy(c, stex);
            bad |= check_mem("dmabuf source", (const uint32_t*)tb->vaddr, pat) > 0;
            t.clear();
            for (int i = 0; i < 30; i++) {
                int64_t a = now_ns();
                draw_copy(c, stex);
                t.push_back(now_ns() - a);
            }
            stats("dmabuf to dmabuf copy", t);
        }
    }
    if (timg)
        c.egl.DestroyImageKHR(c.dpy, timg);
    if (simg)
        c.egl.DestroyImageKHR(c.dpy, simg);
    if (tfd >= 0)
        close(tfd);
    if (sfd >= 0)
        close(sfd);
    printf("RESULT g2d dmabuf %s\n", tfd >= 0 ? "tested" : "no export");
    if (tb)
        release(tb);
    if (sb)
        release(sb);

    int dfd = open("/dev/dri/card0", O_RDWR | O_CLOEXEC);
    if (dfd < 0) {
        printf("RESULT dumb open fail %s\n", strerror(errno));
        return bad;
    }
    Dumb dt, ds;
    if (dumb_make(dfd, dt) && dumb_make(dfd, ds)) {
        void *dimg = nullptr, *simg2 = nullptr;
        GLuint dtex = image_texture(c, dt.fd, (int)dt.pitch, &dimg);
        if (dtex && attach(c, dtex)) {
            memset(dt.map, 0, dt.size);
            draw_copy(c, tsrc);
            bad |= check_mem("dumb target", (const uint32_t*)dt.map, want) > 0;
            std::vector<int64_t> t;
            for (int i = 0; i < 30; i++) {
                float m[16];
                perspective(m, 5.0f + i);
                c.gl.UniformMatrix4fv(c.um, 1, 0, m);
                int64_t a0 = now_ns();
                c.gl.Clear(GL_COLOR_BUFFER_BIT);
                c.gl.DrawArrays(GL_TRIANGLE_STRIP, 0, 4);
                c.gl.Finish();
                t.push_back(now_ns() - a0);
            }
            stats("dumb clear+perspective", t);
            GLuint stex = image_texture(c, ds.fd, (int)ds.pitch, &simg2);
            if (stex) {
                std::vector<uint32_t> pat(kPx);
                for (auto& p : pat)
                    p = rnd() | 0xFF000000;
                memcpy(ds.map, pat.data(), kPx * 4);
                c.gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
                attach(c, dtex);
                draw_copy(c, stex);
                bad |= check_mem("dumb source", (const uint32_t*)dt.map, pat) > 0;
                t.clear();
                for (int i = 0; i < 30; i++) {
                    int64_t a0 = now_ns();
                    draw_copy(c, stex);
                    t.push_back(now_ns() - a0);
                }
                stats("dumb to dumb copy", t);
            }
        }
        if (dimg)
            c.egl.DestroyImageKHR(c.dpy, dimg);
        if (simg2)
            c.egl.DestroyImageKHR(c.dpy, simg2);
    }
    dumb_free(dfd, dt);
    dumb_free(dfd, ds);
    close(dfd);
    return bad;
}

const char* g_items = "all";

bool picked(const char* item, bool all = true)
{
    size_t n = strlen(item);
    for (const char* p = g_items; *p;) {
        const char* e = strchr(p, ',');
        size_t len = e ? (size_t)(e - p) : strlen(p);
        if ((len == n && strncmp(p, item, n) == 0) || (all && len == 3 && strncmp(p, "all", 3) == 0))
            return true;
        if (!e)
            break;
        p = e + 1;
    }
    return false;
}

bool has_ext(const char* list, const char* name)
{
    if (!list)
        return false;
    size_t n = strlen(name);
    for (const char* p = list; (p = strstr(p, name)); p += n)
        if ((p == list || p[-1] == ' ') && (p[n] == ' ' || p[n] == 0))
            return true;
    return false;
}

void reset(Ctx& c)
{
    drain(c.gl);
    c.gl.Disable(GL_BLEND);
    if (c.gl.ColorMask)
        c.gl.ColorMask(1, 1, 1, 1);
    c.gl.BindFramebuffer(GL_FRAMEBUFFER, c.fbo);
    c.gl.Viewport(0, 0, kW, kH);
    c.gl.ClearColor(0, 0, 0, 1);
    c.gl.UseProgram(c.prog);
    float m[16];
    identity(m);
    c.gl.UniformMatrix4fv(c.um, 1, 0, m);
}

bool has_fence(Ctx& c)
{
    return c.egl.CreateSyncKHR && c.egl.DestroySyncKHR && c.egl.DupNativeFenceFDANDROID && c.gl.Flush;
}

int fence_fd(Ctx& c)
{
    const EGLint attr[] = {EGL_SYNC_NATIVE_FENCE_FD_ANDROID, EGL_NO_NATIVE_FENCE_FD_ANDROID, EGL_NONE};
    void* sync = c.egl.CreateSyncKHR(c.dpy, EGL_SYNC_NATIVE_FENCE_ANDROID, attr);
    if (!sync) {
        c.gl.Flush();
        printf("RESULT %s fence create fail err 0x%x\n", g_item, c.egl.GetError());
        return -1;
    }
    c.gl.Flush();
    int fd = c.egl.DupNativeFenceFDANDROID(c.dpy, sync);
    if (fd < 0)
        printf("RESULT %s fence dup fail fd %d err 0x%x\n", g_item, fd, c.egl.GetError());
    c.egl.DestroySyncKHR(c.dpy, sync);
    return fd;
}

struct Wait {
    int pr = -2;
    short revents = 0;
    int64_t submit = 0, signal = 0;
};

const char* mode(const Wait& w) { return w.pr == -2 ? "finish" : "fence"; }

Wait gpu_wait(Ctx& c, int64_t t0)
{
    Wait w;
    int fd = has_fence(c) ? fence_fd(c) : -1;
    w.submit = now_ns() - t0;
    if (fd < 0) {
        c.gl.Finish();
        w.signal = now_ns() - t0;
        return w;
    }
    pollfd p = {fd, POLLIN, 0};
    w.pr = poll(&p, 1, 1000);
    w.signal = now_ns() - t0;
    w.revents = p.revents;
    close(fd);
    return w;
}

void print_wait(const char* name, const Wait& w)
{
    printf("RESULT %s %s %s poll %d revents 0x%x submit %.3f ms signal %.3f ms\n", g_item, name, mode(w), w.pr,
           (unsigned)w.revents, w.submit / 1e6, w.signal / 1e6);
}

bool wait_ok(const Wait& w) { return w.pr == 1 || w.pr == -2; }

const char* kFsX0 = "precision highp float;\n"
                    "uniform sampler2D s;\n"
                    "varying highp vec2 v;\n"
                    "void main() { gl_FragColor = vec4(texture2D(s, v).rgb, 0.0); }\n";

void tex_params(Gl& gl, GLenum min, GLenum mag)
{
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, (GLint)min);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, (GLint)mag);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
}

struct Img {
    Dumb d;
    void* img = nullptr;
    GLuint tex = 0, fbo = 0;
};

bool img_make(Ctx& c, Img& m, uint32_t fourcc = DRM_FORMAT_ARGB8888)
{
    if (!dumb_make(c.dfd, m.d))
        return false;
    m.tex = image_texture(c, m.d.fd, (int)m.d.pitch, &m.img, fourcc);
    return m.tex != 0;
}

bool img_target(Ctx& c, Img& m)
{
    m.fbo = attach(c, m.tex);
    return m.fbo != 0;
}

void img_free(Ctx& c, Img& m)
{
    c.gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
    if (m.fbo && c.gl.DeleteFramebuffers)
        c.gl.DeleteFramebuffers(1, &m.fbo);
    if (m.tex && c.gl.DeleteTextures)
        c.gl.DeleteTextures(1, &m.tex);
    if (m.img)
        c.egl.DestroyImageKHR(c.dpy, m.img);
    dumb_free(c.dfd, m.d);
    m = Img{};
}

void pattern(std::vector<uint32_t>& v, uint32_t x = 0xFF000000)
{
    for (auto& p : v)
        p = (rnd() & 0xFFFFFF) | x;
}

const uint32_t* px(const Img& m) { return (const uint32_t*)m.d.map; }

int item_a(Ctx& c)
{
    Gl& gl = c.gl;
    const char* ext = (const char*)gl.GetString(GL_EXTENSIONS);
    printf("RESULT a extensions '%s'\n", ext ? ext : "");
    printf("RESULT a npot GL_OES_texture_npot %s GL_ARB_texture_non_power_of_two %s\n",
           has_ext(ext, "GL_OES_texture_npot") ? "yes" : "no",
           has_ext(ext, "GL_ARB_texture_non_power_of_two") ? "yes" : "no");
    if (!gl.GenerateMipmap) {
        printf("RESULT a mipmap missing glGenerateMipmap\n");
        return 1;
    }
    const std::vector<uint32_t>& src = *c.src;
    GLuint t;
    gl.GenTextures(1, &t);
    gl.BindTexture(GL_TEXTURE_2D, t);
    tex_params(gl, GL_LINEAR_MIPMAP_NEAREST, GL_LINEAR);
    gl.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, kW, kH, 0, GL_RGBA, GL_UNSIGNED_BYTE, src.data());
    gl.Finish();
    drain(gl);
    int64_t a0 = now_ns();
    gl.GenerateMipmap(GL_TEXTURE_2D);
    gl.Finish();
    double ms = (now_ns() - a0) / 1e6;
    GLenum e = gl.GetError();
    printf("RESULT a mipmap gl_err 0x%x ms %.3f\n", e, ms);
    std::vector<uint32_t> zero(kPx, 0);
    gl.TexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, kW, kH, GL_RGBA, GL_UNSIGNED_BYTE, zero.data());
    const int w = kW / 2, h = kH / 2;
    gl.Viewport(0, 0, w, h);
    gl.ClearColor(0, 0, 0, 0);
    gl.Clear(GL_COLOR_BUFFER_BIT);
    gl.DrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    gl.Finish();
    std::vector<uint32_t> got((size_t)w * h), box((size_t)w * h);
    gl.ReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, got.data());
    int lit = 0;
    for (uint32_t p : got)
        lit += (p & 0xFFFFFF) != 0;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            const uint32_t* r0 = &src[(size_t)(2 * y) * kW + 2 * x];
            const uint32_t* r1 = r0 + kW;
            uint32_t o = 0;
            for (int k = 0; k < 32; k += 8)
                o |= (((r0[0] >> k & 0xFF) + (r0[1] >> k & 0xFF) + (r1[0] >> k & 0xFF) + (r1[1] >> k & 0xFF) + 2) / 4)
                    << k;
            box[(size_t)y * w + x] = o;
        }
    printf("RESULT a level1 nonzero_px %d of %d gl_err 0x%x\n", lit, w * h, gl.GetError());
    compare("level1 box", got.data(), box.data(), 0xFFFFFFFF, "a match", w * h);
    gl.Viewport(0, 0, kW, kH);
    if (gl.DeleteTextures)
        gl.DeleteTextures(1, &t);
    return lit == 0 || e != 0;
}

int item_b(Ctx& c)
{
    Img t, s;
    int bad = 1;
    if (img_make(c, t) && img_make(c, s) && img_target(c, t)) {
        std::vector<uint32_t> p1(kPx), p2(kPx);
        pattern(p1);
        pattern(p2);
        memcpy(s.d.map, p1.data(), kPx * 4);
        memset(t.d.map, 0, kPx * 4);
        draw_copy(c, s.tex);
        int a = compare("first", px(t), p1.data(), 0xFFFFFFFF, "b match");
        memcpy(s.d.map, p2.data(), kPx * 4);
        draw_copy(c, s.tex);
        int b = compare("second", px(t), p2.data(), 0xFFFFFFFF, "b match");
        compare("second against first", px(t), p1.data(), 0xFFFFFFFF, "b match");
        printf("RESULT b new content %s\n", b == 0 ? "seen" : "not seen");
        bad = a > 0 || b > 0;
    }
    img_free(c, s);
    img_free(c, t);
    return bad;
}

int item_c(Ctx& c)
{
    if (!has_fence(c)) {
        printf("RESULT c fence entry points missing\n");
        return 1;
    }
    Img t, s;
    int bad = 1;
    if (img_make(c, t) && img_make(c, s) && img_target(c, t)) {
        std::vector<uint32_t> pat(kPx);
        pattern(pat);
        memcpy(s.d.map, pat.data(), kPx * 4);
        memset(t.d.map, 0, kPx * 4);
        c.gl.BindTexture(GL_TEXTURE_2D, s.tex);
        c.gl.Finish();
        int64_t t0 = now_ns();
        c.gl.Clear(GL_COLOR_BUFFER_BIT);
        c.gl.DrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        Wait w1 = gpu_wait(c, t0);
        print_wait("draw", w1);
        int a = compare("draw", px(t), pat.data(), 0xFFFFFFFF, "c match");
        c.gl.Finish();
        compare("draw after finish", px(t), pat.data(), 0xFFFFFFFF, "c match");
        std::vector<uint32_t> solid(kPx, 0xFF204060);
        c.gl.ClearColor(0x20 / 255.0f, 0x40 / 255.0f, 0x60 / 255.0f, 1);
        t0 = now_ns();
        c.gl.Clear(GL_COLOR_BUFFER_BIT);
        Wait w2 = gpu_wait(c, t0);
        print_wait("clear", w2);
        int b = compare("clear", px(t), solid.data(), 0xFFFFFFFF, "c match");
        c.gl.Finish();
        compare("clear after finish", px(t), solid.data(), 0xFFFFFFFF, "c match");
        bad = a > 0 || b > 0 || w1.pr != 1 || w2.pr != 1;
    }
    img_free(c, s);
    img_free(c, t);
    return bad;
}

int item_d(Ctx& c)
{
    const EGLint ctx_attr[] = {EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE};
    EGLContext c2 = c.egl.CreateContext(c.dpy, c.cfg, nullptr, ctx_attr);
    if (!c2) {
        printf("RESULT d context fail err 0x%x\n", c.egl.GetError());
        return 1;
    }
    int bad = 1;
    if (!c.egl.MakeCurrent(c.dpy, nullptr, nullptr, c2)) {
        printf("RESULT d surfaceless make current fail err 0x%x\n", c.egl.GetError());
    } else {
        printf("RESULT d surfaceless make current ok\n");
        Ctx d = c;
        d.ctx = c2;
        d.fbo = 0;
        Img t, s;
        if (program(d.gl, &d.um) && img_make(d, t) && img_make(d, s) && img_target(d, t)) {
            std::vector<uint32_t> pat(kPx);
            pattern(pat);
            memcpy(s.d.map, pat.data(), kPx * 4);
            memset(t.d.map, 0, kPx * 4);
            float m[16];
            identity(m);
            d.gl.UniformMatrix4fv(d.um, 1, 0, m);
            d.gl.BindTexture(GL_TEXTURE_2D, s.tex);
            int64_t t0 = now_ns();
            d.gl.DrawArrays(GL_TRIANGLE_STRIP, 0, 4);
            Wait w = gpu_wait(d, t0);
            print_wait("draw", w);
            int r = compare("draw", px(t), pat.data(), 0xFFFFFFFF, "d match");
            printf("RESULT d egl_err 0x%x gl_err 0x%x\n", d.egl.GetError(), d.gl.GetError());
            bad = r > 0 || !wait_ok(w);
        }
        img_free(d, s);
        img_free(d, t);
    }
    if (!c.egl.MakeCurrent(c.dpy, c.surf, c.surf, c.ctx))
        printf("RESULT d restore context fail err 0x%x\n", c.egl.GetError());
    if (c.egl.DestroyContext)
        c.egl.DestroyContext(c.dpy, c2);
    printf("RESULT d %s\n", bad ? "fail" : "ok");
    return bad;
}

inline uint32_t blend_px(uint32_t d, uint32_t s, int a)
{
    uint32_t rb = d & 0xFF00FF, g = d & 0xFF00;
    rb = (rb + ((((s & 0xFF00FF) - rb) * a) >> 8)) & 0xFF00FF;
    g = (g + ((((s & 0xFF00) - g) * a) >> 8)) & 0xFF00;
    return rb | g;
}

void clobber(void* p) { asm volatile("" : : "r"(p) : "memory"); }

int item_f(Ctx& c)
{
    Dumb a, b;
    const size_t n = (size_t)kPx * 4;
    uint32_t* ra = (uint32_t*)malloc(n);
    uint32_t* rb = (uint32_t*)malloc(n);
    uint32_t* pat = (uint32_t*)malloc(n);
    uint32_t* out = (uint32_t*)malloc(n);
    int bad = 1;
    if (ra && rb && pat && out && dumb_make(c.dfd, a) && dumb_make(c.dfd, b)) {
        uint32_t* ma = (uint32_t*)a.map;
        uint32_t* mb = (uint32_t*)b.map;
        for (int i = 0; i < kPx; i++)
            pat[i] = rnd();
        memset(ra, 0, n);
        memset(rb, 0, n);
        memset(out, 0, n);
        memset(ma, 0, n);
        memset(mb, 0, n);
        auto run = [&](const char* name, auto op) {
            std::vector<int64_t> tm, tr;
            for (int i = 0; i < 20; i++) {
                int64_t t0 = now_ns();
                clobber(op(true));
                tm.push_back(now_ns() - t0);
                t0 = now_ns();
                clobber(op(false));
                tr.push_back(now_ns() - t0);
            }
            std::sort(tm.begin(), tm.end());
            std::sort(tr.begin(), tr.end());
            printf("RESULT f %s map p50 %.3f p95 %.3f ram p50 %.3f p95 %.3f ms\n", name, pct(tm, 50), pct(tm, 95),
                   pct(tr, 50), pct(tr, 95));
        };
        run("fill", [&](bool m) { return memset(m ? ma : ra, 0x40, n); });
        run("blend", [&](bool m) {
            uint32_t* d = m ? ma : ra;
            for (int i = 0; i < kPx; i++)
                d[i] = blend_px(d[i], pat[i], 160);
            return (void*)d;
        });
        run("copy in", [&](bool m) { return memcpy(m ? ma : ra, pat, n); });
        run("copy out", [&](bool m) { return memcpy(out, m ? ma : ra, n); });
        run("page to page", [&](bool m) { return memcpy(m ? mb : rb, m ? ma : ra, n); });
        bad = 0;
    }
    dumb_free(c.dfd, a);
    dumb_free(c.dfd, b);
    free(ra);
    free(rb);
    free(pat);
    free(out);
    return bad;
}

int item_g(Ctx& c)
{
    printf("RESULT g mode %s\n", has_fence(c) ? "fence" : "finish");
    const EGLint ctx_attr[] = {EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE};
    int64_t c0 = now_ns();
    EGLContext gc = c.egl.CreateContext(c.dpy, c.cfg, nullptr, ctx_attr);
    if (!gc || !c.egl.MakeCurrent(c.dpy, c.surf, c.surf, gc)) {
        printf("RESULT g context fail ctx %p err 0x%x\n", gc, c.egl.GetError());
        if (gc && c.egl.DestroyContext)
            c.egl.DestroyContext(c.dpy, gc);
        c.egl.MakeCurrent(c.dpy, c.surf, c.surf, c.ctx);
        return 1;
    }
    printf("RESULT g context create ms %.3f\n", (now_ns() - c0) / 1e6);
    Ctx d = c;
    d.ctx = gc;
    d.fbo = 0;
    Gl& gl = d.gl;
    Img t, s;
    GLuint mt = 0, mfbo = 0;
    int bad = 1;
    if (program(gl, &d.um) && img_make(d, t) && img_make(d, s) && img_target(d, t)) {
        std::vector<uint32_t> pat(kPx);
        pattern(pat);
        memcpy(s.d.map, pat.data(), kPx * 4);
        float m[16];
        identity(m);
        gl.UniformMatrix4fv(d.um, 1, 0, m);
        gl.BindTexture(GL_TEXTURE_2D, s.tex);
        auto frame = [&]() {
            int64_t t0 = now_ns();
            gl.Clear(GL_COLOR_BUFFER_BIT);
            gl.DrawArrays(GL_TRIANGLE_STRIP, 0, 4);
            return gpu_wait(d, t0);
        };
        print_wait("cold", frame());
        std::vector<int64_t> sig, sub;
        int miss = 0;
        for (int i = 0; i < 1000; i++) {
            Wait w = frame();
            sig.push_back(w.signal);
            sub.push_back(w.submit);
            miss += !wait_ok(w);
        }
        dist("g", "frames signal", sig);
        dist("g", "frames submit", sub);
        printf("RESULT g frames timeouts %d\n", miss);
        sleep(10);
        print_wait("idle10s", frame());
        if (gl.GenerateMipmap) {
            gl.GenTextures(1, &mt);
            gl.BindTexture(GL_TEXTURE_2D, mt);
            tex_params(gl, GL_LINEAR_MIPMAP_NEAREST, GL_LINEAR);
            gl.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, kW, kH, 0, GL_RGBA, GL_UNSIGNED_BYTE, c.src->data());
            mfbo = attach(d, mt);
            std::vector<int64_t> pm;
            for (int i = 0; mfbo && i < 20; i++) {
                gl.BindTexture(GL_TEXTURE_2D, s.tex);
                gl.DrawArrays(GL_TRIANGLE_STRIP, 0, 4);
                gpu_wait(d, now_ns());
                gl.BindTexture(GL_TEXTURE_2D, mt);
                int64_t t0 = now_ns();
                gl.GenerateMipmap(GL_TEXTURE_2D);
                pm.push_back(gpu_wait(d, t0).signal);
            }
            dist("g", "mipmap prepass", pm);
        } else {
            printf("RESULT g mipmap missing glGenerateMipmap\n");
        }
        printf("RESULT g gl_err 0x%x\n", gl.GetError());
        bad = miss > 0;
    }
    gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
    if (mfbo && gl.DeleteFramebuffers)
        gl.DeleteFramebuffers(1, &mfbo);
    if (mt && gl.DeleteTextures)
        gl.DeleteTextures(1, &mt);
    img_free(d, s);
    img_free(d, t);
    if (!c.egl.MakeCurrent(c.dpy, c.surf, c.surf, c.ctx))
        printf("RESULT g restore context fail err 0x%x\n", c.egl.GetError());
    if (c.egl.DestroyContext)
        c.egl.DestroyContext(c.dpy, gc);
    return bad;
}

int item_j(Ctx& c)
{
    long off = 0;
    bool tls = bgal::tls_guard_ok(&off);
    printf("RESULT j tls guard %s offset %ld\n", tls ? "ok" : "fail", off);
    int bad = !tls;
    const std::vector<uint32_t>& src = *c.src;
    std::vector<uint32_t> want(kPx);
    for (int i = 0; i < kPx; i++)
        want[i] = to_argb(src[i]);
    c.gl.BindTexture(GL_TEXTURE_2D, c.tsrc);
    tex_params(c.gl, GL_NEAREST, GL_NEAREST);
    Img t;
    if (img_make(c, t, DRM_FORMAT_XRGB8888) && img_target(c, t)) {
        memset(t.d.map, 0, kPx * 4);
        draw_copy(c, c.tsrc);
        bad |= compare("xrgb target", px(t), want.data(), 0x00FFFFFF, "j match") > 0;
        int ff = 0, zero = 0;
        for (int i = 0; i < kPx; i++) {
            uint32_t x = px(t)[i] >> 24;
            ff += x == 0xFF;
            zero += x == 0;
        }
        printf("RESULT j xrgb target x_ff %d x_00 %d x_other %d\n", ff, zero, kPx - ff - zero);
    } else {
        bad = 1;
    }
    img_free(c, t);
    Img a, s;
    if (img_make(c, a) && img_make(c, s, DRM_FORMAT_XRGB8888) && img_target(c, a)) {
        std::vector<uint32_t> pat(kPx);
        pattern(pat, 0x37000000);
        memcpy(s.d.map, pat.data(), kPx * 4);
        memset(a.d.map, 0, kPx * 4);
        draw_copy(c, s.tex);
        bad |= compare("xrgb source", px(a), pat.data(), 0x00FFFFFF, "j match") > 0;
        int ff = 0, x37 = 0;
        for (int i = 0; i < kPx; i++) {
            uint32_t x = px(a)[i] >> 24;
            ff += x == 0xFF;
            x37 += x == 0x37;
        }
        printf("RESULT j xrgb source alpha_ff %d alpha_37 %d alpha_other %d\n", ff, x37, kPx - ff - x37);
    } else {
        bad = 1;
    }
    img_free(c, s);
    img_free(c, a);
    return bad;
}

void reattach(Ctx& c, Img& m)
{
    c.gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
    if (m.fbo && c.gl.DeleteFramebuffers)
        c.gl.DeleteFramebuffers(1, &m.fbo);
    m.fbo = attach(c, m.tex);
}

GLuint gl_texture(Ctx& c, const std::vector<uint32_t>& v)
{
    GLuint t;
    c.gl.GenTextures(1, &t);
    c.gl.BindTexture(GL_TEXTURE_2D, t);
    tex_params(c.gl, GL_NEAREST, GL_NEAREST);
    c.gl.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, kW, kH, 0, GL_RGBA, GL_UNSIGNED_BYTE, v.data());
    return t;
}

int item_r(Ctx& c)
{
    Img t, s;
    int bad = 1;
    if (img_make(c, t) && img_make(c, s) && img_target(c, t)) {
        std::vector<uint32_t> ra(kPx), rb(kPx), wa(kPx), wb(kPx);
        pattern(ra);
        pattern(rb);
        for (int i = 0; i < kPx; i++) {
            wa[i] = to_argb(ra[i]);
            wb[i] = to_argb(rb[i]);
        }
        GLuint ta = gl_texture(c, ra), tb = gl_texture(c, rb);
        memset(t.d.map, 0, kPx * 4);
        draw_copy(c, ta);
        int r1 = compare("first draw", px(t), wa.data(), 0xFFFFFFFF, "r match");
        draw_copy(c, tb);
        int r2 = compare("second draw same fbo", px(t), wb.data(), 0xFFFFFFFF, "r match");
        c.gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
        c.gl.BindFramebuffer(GL_FRAMEBUFFER, t.fbo);
        int r3 = compare("after rebind", px(t), wb.data(), 0xFFFFFFFF, "r match");
        reattach(c, t);
        int r4 = compare("after reattach", px(t), wb.data(), 0xFFFFFFFF, "r match");
        draw_copy(c, ta);
        int r5 = compare("draw after reattach", px(t), wa.data(), 0xFFFFFFFF, "r match");
        float m[16];
        identity(m);
        c.gl.UniformMatrix4fv(c.um, 1, 0, m);
        c.gl.BindTexture(GL_TEXTURE_2D, tb);
        int64_t t0 = now_ns();
        c.gl.DrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        print_wait("fence draw", gpu_wait(c, t0));
        int r6 = compare("draw with fence", px(t), wb.data(), 0xFFFFFFFF, "r match");
        int64_t t1 = now_ns();
        reattach(c, t);
        double ra_ms = (now_ns() - t1) / 1e6;
        int r7 = compare("fence draw then reattach", px(t), wb.data(), 0xFFFFFFFF, "r match");
        printf("RESULT r reattach ms %.3f\n", ra_ms);
        printf("RESULT r target first %d second %d rebind %d reattach %d draw_after_reattach %d fence %d "
               "fence_reattach %d\n",
               r1 == 0, r2 == 0, r3 == 0, r4 == 0, r5 == 0, r6 == 0, r7 == 0);

        std::vector<uint32_t> p1(kPx), p2(kPx);
        pattern(p1);
        pattern(p2);
        memcpy(s.d.map, p1.data(), kPx * 4);
        reattach(c, t);
        draw_copy(c, s.tex);
        reattach(c, t);
        int s1 = compare("source first", px(t), p1.data(), 0xFFFFFFFF, "r match");
        memcpy(s.d.map, p2.data(), kPx * 4);
        draw_copy(c, s.tex);
        reattach(c, t);
        int s2 = compare("source cpu update", px(t), p2.data(), 0xFFFFFFFF, "r match");
        int s3 = 1;
        double rs_ms = 0;
        if (s2) {
            c.gl.BindTexture(GL_TEXTURE_2D, s.tex);
            int64_t t2 = now_ns();
            c.gl.EGLImageTargetTexture2DOES(GL_TEXTURE_2D, s.img);
            rs_ms = (now_ns() - t2) / 1e6;
            draw_copy(c, s.tex);
            reattach(c, t);
            s3 = compare("source after respecify", px(t), p2.data(), 0xFFFFFFFF, "r match");
        }
        printf("RESULT r source first %d cpu_update %d respecify %d respecify_ms %.3f\n", s1 == 0, s2 == 0,
               s3 == 0, rs_ms);
        if (c.gl.DeleteTextures) {
            c.gl.DeleteTextures(1, &ta);
            c.gl.DeleteTextures(1, &tb);
        }
        bad = 0;
    }
    img_free(c, s);
    img_free(c, t);
    return bad;
}

int item_r2(Ctx& c)
{
    Img t;
    int bad = 1;
    if (img_make(c, t) && img_target(c, t)) {
        std::vector<uint32_t> ra(kPx), rb(kPx), wa(kPx), wb(kPx);
        pattern(ra);
        pattern(rb);
        for (int i = 0; i < kPx; i++) {
            wa[i] = to_argb(ra[i]);
            wb[i] = to_argb(rb[i]);
        }
        GLuint ta = gl_texture(c, ra), tb = gl_texture(c, rb);
        float m[16];
        identity(m);
        auto draw = [&](GLuint tex) {
            c.gl.UniformMatrix4fv(c.um, 1, 0, m);
            c.gl.BindTexture(GL_TEXTURE_2D, tex);
            c.gl.DrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        };
        int fence_only = 0, fence_finish = 0, finish_only = 0;
        std::vector<int64_t> tf, tff, tfo;
        for (int i = 0; i < 20; i++) {
            GLuint tex = i & 1 ? tb : ta;
            const uint32_t* want = i & 1 ? wb.data() : wa.data();
            int64_t t0 = now_ns();
            draw(tex);
            Wait w = gpu_wait(c, t0);
            tf.push_back(w.signal);
            fence_only += compare("fence only", px(t), want, 0xFFFFFFFF, "r2 quiet") == 0;
            int64_t t1 = now_ns();
            c.gl.Finish();
            tff.push_back(now_ns() - t1);
            fence_finish += compare("fence then finish", px(t), want, 0xFFFFFFFF, "r2 quiet") == 0;
        }
        for (int i = 0; i < 20; i++) {
            GLuint tex = i & 1 ? tb : ta;
            const uint32_t* want = i & 1 ? wb.data() : wa.data();
            int64_t t0 = now_ns();
            draw(tex);
            c.gl.Finish();
            tfo.push_back(now_ns() - t0);
            finish_only += compare("finish only", px(t), want, 0xFFFFFFFF, "r2 quiet") == 0;
        }
        printf("RESULT r2 landed of 20: fence_only %d fence_then_finish %d finish_only %d\n", fence_only, fence_finish,
               finish_only);
        stats("r2 fence signal", tf);
        stats("r2 finish after fence", tff);
        stats("r2 draw plus finish", tfo);

        c.gl.ClearColor(0x20 / 255.0f, 0x40 / 255.0f, 0x60 / 255.0f, 1);
        draw(ta);
        c.gl.Finish();
        c.gl.Clear(GL_COLOR_BUFFER_BIT);
        c.gl.Finish();
        std::vector<uint32_t> solid(kPx, 0xFF204060);
        int k1 = compare("clear alone finish", px(t), solid.data(), 0xFFFFFFFF, "r2 match");
        c.gl.Clear(GL_COLOR_BUFFER_BIT);
        draw(tb);
        c.gl.Finish();
        int k2 = compare("clear then draw finish", px(t), wb.data(), 0xFFFFFFFF, "r2 match");

        GLuint px0 = 0;
        GLint um0 = c.um, umx = -1;
        bool restored = true;
        if (program(c.gl, &umx, kFsX0, &px0)) {
            c.um = umx;
            draw(ta);
            c.gl.Finish();
            int xz = 0, rgb = 0;
            for (int i = 0; i < kPx; i++) {
                xz += px(t)[i] >> 24 == 0;
                rgb += (px(t)[i] & 0xFFFFFF) == (wa[i] & 0xFFFFFF);
            }
            printf("RESULT r2 alpha0 shader x_zero %d rgb_ok %d of %d\n", xz, rgb, kPx);
            c.um = um0;
            restored = program(c.gl, &c.um, kFs, &c.prog);
        } else {
            printf("RESULT r2 alpha0 shader build fail\n");
        }
        printf("RESULT r2 clear_alone %d clear_then_draw %d\n", k1 == 0, k2 == 0);
        if (c.gl.DeleteTextures) {
            c.gl.DeleteTextures(1, &ta);
            c.gl.DeleteTextures(1, &tb);
        }
        bad = !restored;
    }
    img_free(c, t);
    return bad;
}

int alternate(Ctx& c, Img& t, const char* name, const std::vector<uint32_t>& wa, const std::vector<uint32_t>& wb,
              const std::function<void(int)>& draw)
{
    int ok = 0;
    char tag[64];
    snprintf(tag, sizeof tag, "r3 %s", name);
    for (int i = 0; i < 10; i++) {
        draw(i);
        c.gl.Finish();
        ok += compare(name, px(t), i & 1 ? wb.data() : wa.data(), 0xFFFFFFFF, tag) == 0;
    }
    printf("RESULT r3 %s landed %d of 10\n", name, ok);
    return ok;
}

int item_r3(Ctx& c)
{
    Img t;
    int bad = 1;
    auto uniform4f = (void (*)(GLint, float, float, float, float))bgal::sym("glUniform4f");
    GLuint prog = 0;
    if (uniform4f && img_make(c, t) && img_target(c, t) && program(c.gl, &c.um, kFs, &prog)) {
        std::vector<uint32_t> ra(kPx), rb(kPx), wa(kPx), wb(kPx);
        pattern(ra);
        pattern(rb);
        for (int i = 0; i < kPx; i++) {
            wa[i] = to_argb(ra[i]);
            wb[i] = to_argb(rb[i]);
        }
        GLuint ta = gl_texture(c, ra), tb = gl_texture(c, rb);
        GLint us = c.gl.GetUniformLocation(prog, "s");
        float m[16];
        identity(m);
        alternate(c, t, "rebind only", wa, wb, [&](int i) {
            c.gl.UniformMatrix4fv(c.um, 1, 0, m);
            c.gl.BindTexture(GL_TEXTURE_2D, i & 1 ? tb : ta);
            c.gl.DrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        });
        alternate(c, t, "unbind between", wa, wb, [&](int i) {
            c.gl.BindTexture(GL_TEXTURE_2D, 0);
            c.gl.BindTexture(GL_TEXTURE_2D, i & 1 ? tb : ta);
            c.gl.DrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        });
        c.gl.ActiveTexture(GL_TEXTURE0);
        c.gl.BindTexture(GL_TEXTURE_2D, ta);
        c.gl.ActiveTexture(GL_TEXTURE0 + 1);
        c.gl.BindTexture(GL_TEXTURE_2D, tb);
        c.gl.ActiveTexture(GL_TEXTURE0);
        alternate(c, t, "two units", wa, wb, [&](int i) {
            c.gl.Uniform1i(us, i & 1);
            c.gl.DrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        });
        c.gl.Uniform1i(us, 0);
        alternate(c, t, "useprogram per draw", wa, wb, [&](int i) {
            c.gl.UseProgram(0);
            c.gl.UseProgram(prog);
            c.gl.UniformMatrix4fv(c.um, 1, 0, m);
            c.gl.BindTexture(GL_TEXTURE_2D, i & 1 ? tb : ta);
            c.gl.DrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        });
        GLuint pcol = 0;
        GLint umc = -1;
        if (program(c.gl, &umc, kFsCol, &pcol)) {
            GLint ucol = c.gl.GetUniformLocation(pcol, "col");
            c.gl.UniformMatrix4fv(umc, 1, 0, m);
            std::vector<uint32_t> red(kPx, 0xFFFF0000), blue(kPx, 0xFF0000FF);
            alternate(c, t, "solid color", red, blue, [&](int i) {
                if (i & 1)
                    uniform4f(ucol, 0, 0, 1, 1);
                else
                    uniform4f(ucol, 1, 0, 0, 1);
                c.gl.DrawArrays(GL_TRIANGLE_STRIP, 0, 4);
            });
        }
        bool restored = program(c.gl, &c.um, kFs, &c.prog);
        if (c.gl.DeleteTextures) {
            c.gl.DeleteTextures(1, &ta);
            c.gl.DeleteTextures(1, &tb);
        }
        bad = !restored;
    } else if (!uniform4f) {
        printf("RESULT r3 missing glUniform4f\n");
    }
    img_free(c, t);
    return bad;
}

struct R4 {
    Ctx& c;
    GLint ucol;
    void (*uniform4f)(GLint, float, float, float, float);
    void color(int k)
    {
        uint32_t v = kCols[k];
        uniform4f(ucol, (v >> 16 & 0xFF) / 255.0f, (v >> 8 & 0xFF) / 255.0f, (v & 0xFF) / 255.0f, 1);
    }
};

uint32_t dmabuf_px(int fd, size_t size, size_t i)
{
    void* p = mmap(nullptr, size, PROT_READ, MAP_SHARED, fd, 0);
    if (p == MAP_FAILED)
        return 0xDEADBEEF;
    dma_buf_sync sy{};
    sy.flags = DMA_BUF_SYNC_START | DMA_BUF_SYNC_READ;
    ioctl(fd, DMA_BUF_IOCTL_SYNC, &sy);
    uint32_t v = ((const uint32_t*)p)[i];
    sy.flags = DMA_BUF_SYNC_END | DMA_BUF_SYNC_READ;
    ioctl(fd, DMA_BUF_IOCTL_SYNC, &sy);
    munmap(p, size);
    return v;
}

int item_r4(Ctx& c)
{
    auto uniform4f = (void (*)(GLint, float, float, float, float))bgal::sym("glUniform4f");
    auto client_wait = (EGLint (*)(EGLDisplay, void*, EGLint, uint64_t))bgal::sym("eglClientWaitSyncKHR");
    GLuint pcol = 0, ptex = 0;
    GLint umc = -1;
    if (!uniform4f || !client_wait || !program(c.gl, &umc, kFsCol, &pcol)) {
        printf("RESULT r4 setup fail\n");
        return 1;
    }
    float mi[16];
    identity(mi);
    c.gl.UniformMatrix4fv(umc, 1, 0, mi);
    drain(c.gl);
    R4 r{c, c.gl.GetUniformLocation(pcol, "col"), uniform4f};
    auto run = [&](const char* name, auto&& per_draw) {
        Img t;
        if (!img_make(c, t) || !img_target(c, t)) {
            printf("RESULT r4 %s target fail\n", name);
            img_free(c, t);
            return;
        }
        char map[7] = {}, dma[7] = {};
        for (int k = 0; k < 6; k++) {
            per_draw(t, k);
            map[k] = seen(px(t), kCols[k]);
            dma[k] = dmabuf_px(t.d.fd, t.d.size, 0) == kCols[k] ? 'L' : 'x';
        }
        printf("RESULT r4 %s map %s dmabuf %s\n", name, map, dma);
        img_free(c, t);
    };
    run("same fbo finish", [&](Img&, int k) {
        r.color(k);
        c.gl.DrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        c.gl.Finish();
    });
    run("reattach each finish", [&](Img& t, int k) {
        reattach(c, t);
        r.color(k);
        c.gl.DrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        c.gl.Finish();
    });
    run("reimport each finish", [&](Img& t, int k) {
        c.gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
        if (t.fbo && c.gl.DeleteFramebuffers)
            c.gl.DeleteFramebuffers(1, &t.fbo);
        if (t.tex && c.gl.DeleteTextures)
            c.gl.DeleteTextures(1, &t.tex);
        if (t.img)
            c.egl.DestroyImageKHR(c.dpy, t.img);
        t.tex = image_texture(c, t.d.fd, (int)t.d.pitch, &t.img);
        t.fbo = attach(c, t.tex);
        c.gl.UseProgram(pcol);
        r.color(k);
        c.gl.DrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        c.gl.Finish();
    });
    run("same fbo flush clientwait", [&](Img&, int k) {
        r.color(k);
        c.gl.DrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        const EGLint attr[] = {EGL_NONE};
        void* sy = c.egl.CreateSyncKHR(c.dpy, 0x30F9, attr);
        c.gl.Flush();
        EGLint w = sy ? client_wait(c.dpy, sy, 0x0001, 1000000000ull) : 0;
        if (sy)
            c.egl.DestroySyncKHR(c.dpy, sy);
        if (w != 0x30F6)
            printf("RESULT r4 clientwait 0x%x\n", w);
    });
    GLuint gt;
    c.gl.GenTextures(1, &gt);
    c.gl.BindTexture(GL_TEXTURE_2D, gt);
    tex_params(c.gl, GL_NEAREST, GL_NEAREST);
    c.gl.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, kW, kH, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    GLuint gfbo = attach(c, gt);
    GLint umt = -1;
    if (program(c.gl, &umt, kFs, &ptex)) {
        c.gl.UniformMatrix4fv(umt, 1, 0, mi);
        run("gl fbo then copy", [&](Img& t, int k) {
            c.gl.BindFramebuffer(GL_FRAMEBUFFER, gfbo);
            c.gl.UseProgram(pcol);
            r.color(k);
            c.gl.DrawArrays(GL_TRIANGLE_STRIP, 0, 4);
            reattach(c, t);
            c.gl.UseProgram(ptex);
            c.gl.BindTexture(GL_TEXTURE_2D, gt);
            c.gl.DrawArrays(GL_TRIANGLE_STRIP, 0, 4);
            c.gl.Finish();
        });
    } else {
        printf("RESULT r4 copy program fail\n");
    }
    c.gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
    if (c.gl.DeleteFramebuffers)
        c.gl.DeleteFramebuffers(1, &gfbo);
    if (c.gl.DeleteTextures)
        c.gl.DeleteTextures(1, &gt);
    bool restored = program(c.gl, &c.um, kFs, &c.prog);
    if (c.gl.DeleteProgram) {
        c.gl.DeleteProgram(pcol);
        if (ptex)
            c.gl.DeleteProgram(ptex);
    }
    return !restored;
}

int item_r5(Ctx& c)
{
    auto uniform4f = (void (*)(GLint, float, float, float, float))bgal::sym("glUniform4f");
    GLuint pcol = 0;
    GLint umc = -1;
    if (!uniform4f || !program(c.gl, &umc, kFsCol, &pcol)) {
        printf("RESULT r5 setup fail\n");
        return 1;
    }
    float mi[16];
    identity(mi);
    c.gl.UniformMatrix4fv(umc, 1, 0, mi);
    drain(c.gl);
    R4 r{c, c.gl.GetUniformLocation(pcol, "col"), uniform4f};
    auto run = [&](const char* name, int n, auto&& per_draw) {
        Img t;
        if (!img_make(c, t) || !img_target(c, t)) {
            printf("RESULT r5 %s target fail\n", name);
            img_free(c, t);
            return;
        }
        GLuint extra = 0;
        int landed = 0;
        std::vector<int64_t> tt;
        for (int k = 0; k < n; k++) {
            int64_t t0 = now_ns();
            per_draw(t, extra, k % 6);
            tt.push_back(now_ns() - t0);
            landed += seen(px(t), kCols[k % 6]) == 'L';
        }
        printf("RESULT r5 %s landed %d of %d\n", name, landed, n);
        char nm[96];
        snprintf(nm, sizeof nm, "r5 %s frame", name);
        stats(nm, tt);
        if (extra && c.gl.DeleteFramebuffers)
            c.gl.DeleteFramebuffers(1, &extra);
        img_free(c, t);
    };
    auto draw = [&](int k) {
        r.color(k);
        c.gl.DrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    };
    run("rebind same fbo finish", 12, [&](Img& t, GLuint&, int k) {
        c.gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
        c.gl.BindFramebuffer(GL_FRAMEBUFFER, t.fbo);
        draw(k);
        c.gl.Finish();
    });
    run("reattach texture same fbo finish", 12, [&](Img& t, GLuint&, int k) {
        c.gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
        c.gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t.tex, 0);
        draw(k);
        c.gl.Finish();
    });
    int flip = 0;
    run("two fbos alternating finish", 12, [&](Img& t, GLuint& extra, int k) {
        if (!extra) {
            extra = attach(c, t.tex);
            c.gl.BindFramebuffer(GL_FRAMEBUFFER, t.fbo);
        }
        flip ^= 1;
        c.gl.BindFramebuffer(GL_FRAMEBUFFER, flip ? extra : t.fbo);
        draw(k);
        c.gl.Finish();
    });
    run("new fbo finish", 60, [&](Img& t, GLuint&, int k) {
        reattach(c, t);
        draw(k);
        c.gl.Finish();
    });
    if (has_fence(c))
        run("new fbo native fence", 60, [&](Img& t, GLuint&, int k) {
            reattach(c, t);
            int64_t t0 = now_ns();
            draw(k);
            Wait w = gpu_wait(c, t0);
            if (w.pr != 1)
                printf("RESULT r5 fence poll %d\n", w.pr);
        });
    std::vector<int64_t> ta;
    Img t;
    if (img_make(c, t) && img_target(c, t)) {
        for (int i = 0; i < 100; i++) {
            int64_t t0 = now_ns();
            reattach(c, t);
            ta.push_back(now_ns() - t0);
            draw(i % 6);
            c.gl.Finish();
        }
        stats("r5 reattach only", ta);
    }
    img_free(c, t);
    return !program(c.gl, &c.um, kFs, &c.prog);
}

const char* kFsTap2 = "precision highp float;\n"
                      "uniform sampler2D s;\n"
                      "uniform vec2 st;\n"
                      "varying highp vec2 v;\n"
                      "void main() {\n"
                      "  vec4 a = vec4(0.0);\n"
                      "  for (int i = 0; i < 2; i++)\n"
                      "    for (int j = 0; j < 2; j++)\n"
                      "      a += texture2D(s, v + vec2(float(i), float(j)) * st);\n"
                      "  gl_FragColor = vec4(a.rgb * 0.25, 0.0);\n"
                      "}\n";

const char* kFsTap4 = "precision highp float;\n"
                      "uniform sampler2D s;\n"
                      "uniform vec2 st;\n"
                      "varying highp vec2 v;\n"
                      "void main() {\n"
                      "  vec4 a = vec4(0.0);\n"
                      "  for (int i = 0; i < 4; i++)\n"
                      "    for (int j = 0; j < 4; j++)\n"
                      "      a += texture2D(s, v + vec2(float(i), float(j)) * st);\n"
                      "  gl_FragColor = vec4(a.rgb * 0.0625, 0.0);\n"
                      "}\n";

const char* kFsLin0 = "precision highp float;\n"
                      "uniform sampler2D s;\n"
                      "varying highp vec2 v;\n"
                      "void main() { gl_FragColor = vec4(texture2D(s, v).rgb, 0.0); }\n";

GLuint sized_texture(Ctx& c, int w, int h, GLenum filter)
{
    std::vector<uint32_t> v((size_t)w * h);
    for (auto& p : v)
        p = rnd() | 0xFF000000;
    GLuint t;
    c.gl.GenTextures(1, &t);
    c.gl.BindTexture(GL_TEXTURE_2D, t);
    tex_params(c.gl, filter, filter);
    c.gl.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, v.data());
    return t;
}

int item_m(Ctx& c)
{
    auto uniform2f = (void (*)(GLint, float, float))bgal::sym("glUniform2f");
    Img t;
    if (!uniform2f || !img_make(c, t) || !img_target(c, t)) {
        printf("RESULT m setup fail\n");
        img_free(c, t);
        return 1;
    }
    GLuint l0 = sized_texture(c, kW, kH, GL_LINEAR), l1 = sized_texture(c, kW / 2, kH / 2, GL_LINEAR);
    GLuint n0 = sized_texture(c, kW, kH, GL_NEAREST);
    struct Case {
        const char* name;
        const char* fs;
        GLuint tex;
        float step;
    } cases[] = {{"C bilinear level0", kFsLin0, l0, 0}, {"C bilinear level1", kFsLin0, l1, 0},
                 {"B 2x2 nearest", kFsTap2, n0, 0.5f}, {"B 4x4 nearest", kFsTap4, n0, 0.25f}};
    int bad = 0;
    for (const Case& k : cases) {
        GLuint prog = 0;
        GLint um = -1;
        if (!program(c.gl, &um, k.fs, &prog)) {
            printf("RESULT m %s program fail\n", k.name);
            bad = 1;
            continue;
        }
        GLint ust = c.gl.GetUniformLocation(prog, "st");
        if (ust >= 0)
            uniform2f(ust, k.step / kW, k.step / kH);
        std::vector<int64_t> tt;
        int late = 0;
        for (int i = 0; i < 30; i++) {
            float m[16];
            perspective(m, 5.0f + i);
            c.gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
            c.gl.BindFramebuffer(GL_FRAMEBUFFER, t.fbo);
            c.gl.UniformMatrix4fv(um, 1, 0, m);
            c.gl.BindTexture(GL_TEXTURE_2D, k.tex);
            int64_t t0 = now_ns();
            c.gl.Clear(GL_COLOR_BUFFER_BIT);
            c.gl.DrawArrays(GL_TRIANGLE_STRIP, 0, 4);
            Wait w = gpu_wait(c, t0);
            late += !wait_ok(w);
            tt.push_back(w.signal);
        }
        char nm[64];
        snprintf(nm, sizeof nm, "m %s", k.name);
        stats(nm, tt);
        if (late)
            printf("RESULT m %s late %d\n", k.name, late);
        if (c.gl.DeleteProgram)
            c.gl.DeleteProgram(prog);
    }
    if (c.gl.DeleteTextures) {
        GLuint ts[3] = {l0, l1, n0};
        c.gl.DeleteTextures(3, ts);
    }
    if (!program(c.gl, &c.um, kFs, &c.prog))
        bad = 1;
    img_free(c, t);
    return bad;
}

const char* kFsRamp = "precision highp float;\n"
                      "uniform sampler2D s;\n"
                      "uniform vec4 at;\n"
                      "void main() { gl_FragColor = texture2D(s, vec2(at.x + (gl_FragCoord.x - 0.5) * at.y, at.z)); }\n";

int item_ramp(Ctx& c)
{
    Gl& gl = c.gl;
    auto uniform4f = (void (*)(GLint, float, float, float, float))bgal::sym("glUniform4f");
    GLuint prog = 0;
    GLint um = -1;
    if (!uniform4f || !program(gl, &um, kFsRamp, &prog)) {
        printf("RESULT ramp setup fail\n");
        program(gl, &c.um, kFs, &c.prog);
        return 1;
    }
    float m[16];
    identity(m);
    gl.UniformMatrix4fv(um, 1, 0, m);
    GLint uat = gl.GetUniformLocation(prog, "at");
    constexpr int kSteps = 256;
    int bad = 0;
    for (int w : {2, 1440}) {
        std::vector<uint32_t> tx((size_t)w, 0);
        tx[(size_t)w - 1] = 0xFFFFFFFF;
        GLuint t;
        gl.GenTextures(1, &t);
        gl.BindTexture(GL_TEXTURE_2D, t);
        tex_params(gl, GL_LINEAR, GL_LINEAR);
        gl.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, tx.data());
        uniform4f(uat, (w - 1.5f) / w, 1.0f / ((float)kSteps * w), 0.5f, 0);
        gl.Clear(GL_COLOR_BUFFER_BIT);
        gl.DrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        gl.Finish();
        std::vector<uint32_t> got(kSteps + 1);
        gl.ReadPixels(0, 0, kSteps + 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, got.data());
        GLenum e = gl.GetError();
        bool seen_a[256] = {}, seen_r[256] = {};
        int la = 0, lr = 0, back = 0;
        char list[2 * (kSteps + 1) + 1] = {};
        for (int i = 0; i <= kSteps; i++) {
            int a = (int)(got[(size_t)i] >> 24), r = (int)(got[(size_t)i] & 0xFF);
            la += !seen_a[a];
            lr += !seen_r[r];
            seen_a[a] = seen_r[r] = true;
            back += i > 0 && a < (int)(got[(size_t)i - 1] >> 24);
            snprintf(list + 2 * i, 3, "%02x", a);
        }
        int bits = la >= 256 ? 8 : -1;
        for (int k = 0; k < 8; k++)
            if (la == (1 << k) + 1)
                bits = k;
        printf("RESULT ramp width %d: %d offsets, alpha levels %d, red levels %d, steps back %d, weight bits %d%s, "
               "ends %u %u, gl_err 0x%x, alpha %s\n",
               w, kSteps + 1, la, lr, back, bits, bits == 8 ? " or more" : "", got[0] >> 24,
               got[(size_t)kSteps] >> 24, e, list);
        bad |= e != 0 || back != 0 || bits < 0;
        if (gl.DeleteTextures)
            gl.DeleteTextures(1, &t);
    }
    if (gl.DeleteProgram)
        gl.DeleteProgram(prog);
    if (!program(gl, &c.um, kFs, &c.prog))
        bad = 1;
    return bad;
}

int item_r6(Ctx& c)
{
    if (!c.gl.ColorMask) {
        printf("RESULT r6 missing glColorMask\n");
        return 1;
    }
    Img t;
    if (!img_make(c, t) || !img_target(c, t)) {
        img_free(c, t);
        return 1;
    }
    auto rebind = [&]() {
        c.gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
        c.gl.BindFramebuffer(GL_FRAMEBUFFER, t.fbo);
    };
    auto count = [&](const char* name, uint32_t want_rgb, int want_x) {
        int xok = 0, rgbok = 0;
        for (int i = 0; i < kPx; i++) {
            uint32_t p = px(t)[i];
            xok += want_x < 0 || (int)(p >> 24) == want_x;
            rgbok += (p & 0xFFFFFF) == want_rgb;
        }
        printf("RESULT r6 %s x_ok %d rgb_ok %d of %d first 0x%08x\n", name, xok, rgbok, kPx, px(t)[0]);
    };
    std::vector<uint32_t> pre(kPx);
    for (auto& p : pre)
        p = 0x5A112233;
    memcpy(t.d.map, pre.data(), kPx * 4);
    rebind();
    c.gl.ClearColor(0x20 / 255.0f, 0x40 / 255.0f, 0x60 / 255.0f, 1);
    c.gl.Clear(GL_COLOR_BUFFER_BIT);
    c.gl.Finish();
    count("clear only", 0x204060, 0xFF);
    rebind();
    c.gl.ClearColor(0x70 / 255.0f, 0x80 / 255.0f, 0x90 / 255.0f, 1);
    c.gl.Clear(GL_COLOR_BUFFER_BIT);
    c.gl.Finish();
    count("second clear only", 0x708090, 0xFF);
    memcpy(t.d.map, pre.data(), kPx * 4);
    rebind();
    c.gl.ColorMask(1, 1, 1, 0);
    c.gl.ClearColor(0x30 / 255.0f, 0x90 / 255.0f, 0xC0 / 255.0f, 1);
    c.gl.Clear(GL_COLOR_BUFFER_BIT);
    c.gl.Finish();
    count("masked clear keeps x", 0x3090C0, 0x5A);
    auto uniform4f = (void (*)(GLint, float, float, float, float))bgal::sym("glUniform4f");
    GLuint pcol = 0, px0 = 0;
    GLint umc = -1, umx = -1;
    float mi[16];
    identity(mi);
    if (uniform4f && program(c.gl, &umc, kFsCol, &pcol)) {
        c.gl.UniformMatrix4fv(umc, 1, 0, mi);
        uniform4f(c.gl.GetUniformLocation(pcol, "col"), 0xA0 / 255.0f, 0xB0 / 255.0f, 0xC0 / 255.0f, 1);
        memcpy(t.d.map, pre.data(), kPx * 4);
        rebind();
        c.gl.DrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        c.gl.Finish();
        count("masked draw keeps x", 0xA0B0C0, 0x5A);
    }
    c.gl.ColorMask(1, 1, 1, 1);
    if (program(c.gl, &umx, kFsX0, &px0)) {
        c.gl.UniformMatrix4fv(umx, 1, 0, mi);
        std::vector<uint32_t> ra(kPx);
        pattern(ra);
        GLuint ta = gl_texture(c, ra);
        rebind();
        c.gl.BindTexture(GL_TEXTURE_2D, ta);
        c.gl.DrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        c.gl.Finish();
        int xz = 0, rgb = 0;
        for (int i = 0; i < kPx; i++) {
            xz += px(t)[i] >> 24 == 0;
            rgb += (px(t)[i] & 0xFFFFFF) == (to_argb(ra[i]) & 0xFFFFFF);
        }
        printf("RESULT r6 alpha0 shader x_zero %d rgb_ok %d of %d\n", xz, rgb, kPx);
        if (c.gl.DeleteTextures)
            c.gl.DeleteTextures(1, &ta);
    }
    int bad = !program(c.gl, &c.um, kFs, &c.prog);
    img_free(c, t);
    return bad;
}

int item_n(Ctx& c)
{
    if (!c.gl.ColorMask) {
        printf("RESULT n missing glColorMask\n");
        return 1;
    }
    Img t;
    int bad = 1;
    if (img_make(c, t) && img_target(c, t)) {
        std::vector<uint32_t> pre(kPx);
        pattern(pre, 0x5A000000);
        memcpy(t.d.map, pre.data(), kPx * 4);
        auto check = [&](const char* name, auto rgb) {
            int xbad = 0, cbad = 0, first = -1;
            for (int i = 0; i < kPx; i++) {
                uint32_t p = px(t)[i];
                bool xb = p >> 24 != 0x5A, cb = (p & 0xFFFFFF) != rgb(i);
                xbad += xb;
                cbad += cb;
                if ((xb || cb) && first < 0)
                    first = i;
            }
            printf("RESULT n %s x_bad %d rgb_bad %d", name, xbad, cbad);
            if (first >= 0)
                printf(" first %d got 0x%08x want_rgb 0x%06x", first, px(t)[first], rgb(first));
            printf("\n");
            return xbad || cbad;
        };
        c.gl.ColorMask(1, 1, 1, 0);
        c.gl.ClearColor(0x30 / 255.0f, 0x90 / 255.0f, 0xC0 / 255.0f, 1);
        int64_t t0 = now_ns();
        c.gl.Clear(GL_COLOR_BUFFER_BIT);
        print_wait("clear", gpu_wait(c, t0));
        auto solid = [](int) { return 0x3090C0u; };
        int r = check("masked clear", solid);
        c.gl.Finish();
        r |= check("masked clear after finish", solid);
        const std::vector<uint32_t>& src = *c.src;
        c.gl.BindTexture(GL_TEXTURE_2D, c.tsrc);
        tex_params(c.gl, GL_NEAREST, GL_NEAREST);
        draw_copy(c, c.tsrc);
        r |= check("masked draw", [&](int i) { return to_argb(src[i]) & 0xFFFFFF; });
        c.gl.ColorMask(1, 1, 1, 1);
        bad = r;
    }
    img_free(c, t);
    return bad;
}

int drm_ioc(int fd, unsigned long req, void* arg)
{
    int r;
    int tries = 0;
    do
        r = ioctl(fd, req, arg);
    while (r == -1 && (errno == EINTR || errno == EAGAIN) && ++tries < 16);
    return r;
}

int master_fd(int dfd, bool* own)
{
    *own = false;
    if (dfd >= 0 && !ioctl(dfd, DRM_IOCTL_SET_MASTER, nullptr)) {
        printf("RESULT i master probe fd %d\n", dfd);
        return dfd;
    }
    int err = errno;
    int fd = open("/dev/dri/card0", O_RDWR | O_CLOEXEC);
    if (fd >= 0 && !ioctl(fd, DRM_IOCTL_SET_MASTER, nullptr)) {
        *own = true;
        printf("RESULT i master fresh fd %d\n", fd);
        return fd;
    }
    if (fd >= 0)
        close(fd);
    if (DIR* d = opendir("/proc/self/fd")) {
        while (dirent* e = readdir(d)) {
            int n = atoi(e->d_name);
            char path[64], link[128] = {};
            snprintf(path, sizeof path, "/proc/self/fd/%d", n);
            if (n < 3 || n == dfd || n == dirfd(d) || readlink(path, link, sizeof link - 1) <= 0 ||
                strcmp(link, "/dev/dri/card0") != 0)
                continue;
            if (!ioctl(n, DRM_IOCTL_SET_MASTER, nullptr)) {
                closedir(d);
                printf("RESULT i master inherited fd %d\n", n);
                return n;
            }
        }
        closedir(d);
    }
    printf("RESULT i not master\n");
    printf("RESULT i master errno %s\n", strerror(err));
    return -1;
}

struct Scan {
    uint32_t conn = 0, crtc = 0;
    drm_mode_modeinfo mode{};
};

bool scan_find(int fd, Scan& sc)
{
    drm_mode_card_res res{};
    if (drm_ioc(fd, DRM_IOCTL_MODE_GETRESOURCES, &res))
        return false;
    std::vector<uint32_t> crtcs(res.count_crtcs), conns(res.count_connectors);
    drm_mode_card_res got{};
    got.count_crtcs = res.count_crtcs;
    got.crtc_id_ptr = (uint64_t)(uintptr_t)crtcs.data();
    got.count_connectors = res.count_connectors;
    got.connector_id_ptr = (uint64_t)(uintptr_t)conns.data();
    if (drm_ioc(fd, DRM_IOCTL_MODE_GETRESOURCES, &got))
        return false;
    crtcs.resize(std::min<size_t>(crtcs.size(), got.count_crtcs));
    conns.resize(std::min<size_t>(conns.size(), got.count_connectors));
    std::vector<uint32_t> encs;
    uint32_t enc = 0;
    for (uint32_t id : conns) {
        drm_mode_get_connector c{};
        c.connector_id = id;
        if (drm_ioc(fd, DRM_IOCTL_MODE_GETCONNECTOR, &c) || c.connection != 1 || !c.count_modes)
            continue;
        std::vector<drm_mode_modeinfo> modes(c.count_modes);
        encs.assign(c.count_encoders, 0);
        drm_mode_get_connector full{};
        full.connector_id = id;
        full.count_modes = c.count_modes;
        full.modes_ptr = (uint64_t)(uintptr_t)modes.data();
        full.count_encoders = c.count_encoders;
        full.encoders_ptr = (uint64_t)(uintptr_t)encs.data();
        if (drm_ioc(fd, DRM_IOCTL_MODE_GETCONNECTOR, &full) || full.connection != 1 || !full.count_modes)
            continue;
        modes.resize(std::min<size_t>(modes.size(), full.count_modes));
        encs.resize(std::min<size_t>(encs.size(), full.count_encoders));
        sc.mode = modes[0];
        for (const drm_mode_modeinfo& m : modes)
            if (m.type & DRM_MODE_TYPE_PREFERRED) {
                sc.mode = m;
                break;
            }
        sc.conn = id;
        enc = full.encoder_id;
        break;
    }
    if (!sc.conn)
        return false;
    if (enc)
        encs.insert(encs.begin(), enc);
    for (uint32_t e : encs) {
        drm_mode_get_encoder g{};
        g.encoder_id = e;
        if (drm_ioc(fd, DRM_IOCTL_MODE_GETENCODER, &g))
            continue;
        sc.crtc = g.crtc_id;
        for (size_t i = 0; !sc.crtc && i < crtcs.size() && i < 32; i++)
            if (g.possible_crtcs >> i & 1)
                sc.crtc = crtcs[i];
        if (sc.crtc)
            break;
    }
    return sc.crtc != 0;
}

struct Flip {
    int rc = -1, err = 0, fence_before = 0, order = 0;
    int64_t ioctl_ns = 0, event = -1, fence = -1;
};

bool fence_done(int fd)
{
    pollfd p = {fd, POLLIN, 0};
    return fd >= 0 && poll(&p, 1, 0) == 1;
}

Flip flip_wait(int mfd, uint32_t crtc, uint32_t fb, int ffd)
{
    Flip f;
    f.fence_before = fence_done(ffd);
    drm_mode_crtc_page_flip pf{};
    pf.crtc_id = crtc;
    pf.fb_id = fb;
    pf.flags = DRM_MODE_PAGE_FLIP_EVENT;
    pf.user_data = fb;
    int64_t a = now_ns();
    f.rc = drm_ioc(mfd, DRM_IOCTL_MODE_PAGE_FLIP, &pf);
    f.err = f.rc ? errno : 0;
    int64_t ret = now_ns();
    f.ioctl_ns = ret - a;
    bool want_ev = f.rc == 0, want_fe = ffd >= 0;
    int round = 0, ev_round = -1, fe_round = -1;
    while (want_ev || want_fe) {
        int64_t left = ret + 1000000000ll - now_ns();
        if (left <= 0)
            break;
        pollfd p[2] = {{want_ev ? mfd : -1, POLLIN, 0}, {want_fe ? ffd : -1, POLLIN, 0}};
        int pr = poll(p, 2, (int)(left / 1000000) + 1);
        if (pr < 0 && errno == EINTR)
            continue;
        if (pr <= 0)
            break;
        int64_t t = now_ns();
        round++;
        if (want_fe && p[1].revents) {
            f.fence = t - ret;
            fe_round = round;
            want_fe = false;
        }
        if (want_ev && (p[0].revents & POLLIN)) {
            alignas(8) char b[1024];
            ssize_t n = read(mfd, b, sizeof b);
            for (size_t at = 0; n > 0 && at + sizeof(drm_event) <= (size_t)n;) {
                drm_event h;
                memcpy(&h, b + at, sizeof h);
                if (h.length < sizeof h || at + h.length > (size_t)n)
                    break;
                if (h.type == DRM_EVENT_FLIP_COMPLETE && h.length >= sizeof(drm_event_vblank)) {
                    drm_event_vblank v;
                    memcpy(&v, b + at, sizeof v);
                    if (v.user_data == fb) {
                        f.event = t - ret;
                        ev_round = round;
                        want_ev = false;
                    }
                }
                at += h.length;
            }
        }
    }
    f.order = ev_round < 0 || fe_round < 0 ? 0 : ev_round < fe_round ? 1 : ev_round > fe_round ? -1 : 2;
    return f;
}

const char* order_name(const Flip& f)
{
    if (f.fence_before)
        return "fence_done_before_flip";
    if (f.event < 0)
        return "no_event";
    if (f.fence < 0)
        return "event_without_fence";
    return f.order == 1 ? "event_first" : f.order == -1 ? "fence_first" : "same_poll";
}

void print_flip(const char* name, const Flip& f)
{
    printf("RESULT i %s flip rc %d err %s ioctl %.3f ms event %.3f ms fence %.3f ms order %s\n", name, f.rc,
           f.rc ? strerror(f.err) : "none", f.ioctl_ns / 1e6, f.event < 0 ? -1.0 : f.event / 1e6,
           f.fence < 0 ? -1.0 : f.fence / 1e6, order_name(f));
}

void late_fence(const char* part, int fd, const Flip& f)
{
    if (fd < 0)
        return;
    if (f.fence < 0) {
        pollfd p = {fd, POLLIN, 0};
        printf("RESULT i %s late fence poll %d\n", part, poll(&p, 1, 1000));
    }
    close(fd);
}

int item_i(Ctx& c)
{
    int64_t t0 = now_ns();
    bool own = false;
    int mfd = master_fd(c.dfd, &own);
    if (mfd < 0)
        return 1;
    int bad = 1;
    Scan sc;
    drm_mode_crtc saved{};
    Dumb a, b;
    uint32_t fba = 0, fbb = 0;
    void* img = nullptr;
    GLuint tex = 0, fbo = 0;
    bool set = false;
    auto addfb = [&](Dumb& d, uint32_t& id) {
        drm_mode_fb_cmd2 f{};
        f.width = kW;
        f.height = kH;
        f.pixel_format = DRM_FORMAT_XRGB8888;
        f.handles[0] = d.handle;
        f.pitches[0] = d.pitch;
        if (drm_ioc(mfd, DRM_IOCTL_MODE_ADDFB2, &f)) {
            printf("RESULT i addfb fail %s\n", strerror(errno));
            return false;
        }
        id = f.fb_id;
        return true;
    };
    if (!scan_find(mfd, sc)) {
        printf("RESULT i no connector or crtc\n");
    } else {
        printf("RESULT i connector %u crtc %u mode %ux%u clock %u\n", sc.conn, sc.crtc, sc.mode.hdisplay,
               sc.mode.vdisplay, sc.mode.clock);
        saved.crtc_id = sc.crtc;
        int gr = drm_ioc(mfd, DRM_IOCTL_MODE_GETCRTC, &saved);
        printf("RESULT i saved crtc rc %d fb %u mode_valid %u\n", gr, saved.fb_id, saved.mode_valid);
        if (sc.mode.hdisplay != kW || sc.mode.vdisplay != kH) {
            printf("RESULT i mode %ux%u is not %dx%d\n", sc.mode.hdisplay, sc.mode.vdisplay, kW, kH);
        } else if (dumb_make(mfd, a) && dumb_make(mfd, b) && addfb(a, fba) && addfb(b, fbb)) {
            uint32_t* pb = (uint32_t*)b.map;
            for (int i = 0; i < kPx; i++)
                pb[i] = 0xFF305070;
            memset(a.map, 0, a.size);
            drm_mode_crtc s{};
            s.set_connectors_ptr = (uint64_t)(uintptr_t)&sc.conn;
            s.count_connectors = 1;
            s.crtc_id = sc.crtc;
            s.fb_id = fbb;
            s.mode_valid = 1;
            s.mode = sc.mode;
            int sr = drm_ioc(mfd, DRM_IOCTL_MODE_SETCRTC, &s);
            set = sr == 0;
            printf("RESULT i setcrtc b rc %d %s\n", sr, sr ? strerror(errno) : "ok");
            tex = set ? image_texture(c, a.fd, (int)a.pitch, &img, DRM_FORMAT_XRGB8888) : 0;
            fbo = tex ? attach(c, tex) : 0;
        }
    }
    if (fbo && has_fence(c)) {
        auto job = [&](const char* part) {
            int64_t j0 = now_ns();
            c.gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
            c.gl.BindFramebuffer(GL_FRAMEBUFFER, fbo);
            c.gl.BindTexture(GL_TEXTURE_2D, c.tsrc);
            for (int k = 0; k < 20; k++)
                c.gl.DrawArrays(GL_TRIANGLE_STRIP, 0, 4);
            int fd = fence_fd(c);
            printf("RESULT i %s submit %.3f ms fence fd %d\n", part, (now_ns() - j0) / 1e6, fd);
            return fd;
        };
        int f1 = job("part1");
        Flip p1 = flip_wait(mfd, sc.crtc, fba, f1);
        print_flip("part1 imported a", p1);
        late_fence("part1", f1, p1);
        int f2 = job("part2");
        Flip p2 = flip_wait(mfd, sc.crtc, fbb, f2);
        print_flip("part2 cpu b during gl on a", p2);
        late_fence("part2", f2, p2);
        const char* imp = "unknown";
        if (!p1.fence_before && p1.event >= 0 && p1.fence >= 0 && p1.order != 2)
            imp = p1.order == 1 ? "no" : "likely";
        printf("RESULT i implicit fence on flip %s\n", imp);
        bad = p1.rc != 0 || p2.rc != 0 || p1.event < 0 || p2.event < 0;
    } else if (fbo) {
        printf("RESULT i fence entry points missing\n");
    }
    if (set) {
        drm_mode_crtc r{};
        r.crtc_id = sc.crtc;
        if (saved.fb_id && saved.mode_valid) {
            r.set_connectors_ptr = (uint64_t)(uintptr_t)&sc.conn;
            r.count_connectors = 1;
            r.fb_id = saved.fb_id;
            r.mode_valid = 1;
            r.mode = saved.mode;
        }
        int rr = drm_ioc(mfd, DRM_IOCTL_MODE_SETCRTC, &r);
        printf("RESULT i restore fb %u rc %d %s\n", r.fb_id, rr, rr ? strerror(errno) : "ok");
    }
    c.gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
    if (fbo && c.gl.DeleteFramebuffers)
        c.gl.DeleteFramebuffers(1, &fbo);
    if (tex && c.gl.DeleteTextures)
        c.gl.DeleteTextures(1, &tex);
    if (img)
        c.egl.DestroyImageKHR(c.dpy, img);
    for (uint32_t id : {fba, fbb})
        if (id)
            drm_ioc(mfd, DRM_IOCTL_MODE_RMFB, &id);
    dumb_free(mfd, a);
    dumb_free(mfd, b);
    int dr = ioctl(mfd, DRM_IOCTL_DROP_MASTER, nullptr);
    printf("RESULT i drop master rc %d\n", dr);
    if (own)
        close(mfd);
    printf("RESULT i total %.3f ms\n", (now_ns() - t0) / 1e6);
    return bad;
}

void item_e()
{
    if (!getenv("BGAL_DEBUG")) {
        printf("RESULT e trace off, run with BGAL_DEBUG=1\n");
        return;
    }
    int n = 0;
    for (const char* p = bgal::trace(); *p;) {
        const char* e = strchr(p, '\n');
        int len = e ? (int)(e - p) : (int)strlen(p);
        printf("RESULT e %.*s\n", len, p);
        n++;
        if (!e)
            break;
        p = e + 1;
    }
    printf("RESULT e lines %d\n", n);
}

void item_k(const char* stage)
{
    char buf[512];
    int len = snprintf(buf, sizeof buf, "RESULT k %s", stage);
    const struct {
        const char* path;
        const char* keys[3];
    } files[] = {{"/proc/self/status", {"VmPeak", "VmHWM", "VmRSS"}},
                 {"/proc/meminfo", {"MemAvailable", "CmaTotal", "CmaFree"}}};
    for (const auto& f : files) {
        FILE* fp = fopen(f.path, "r");
        if (!fp) {
            len += snprintf(buf + len, sizeof buf - len, " %s unreadable", f.path);
            continue;
        }
        char line[256];
        while (fgets(line, sizeof line, fp)) {
            char key[64];
            unsigned long long v;
            if (sscanf(line, "%63[^:]: %llu", key, &v) != 2)
                continue;
            for (const char* k : f.keys)
                if (strcmp(key, k) == 0 && len < (int)sizeof buf)
                    len += snprintf(buf + len, sizeof buf - len, " %s %llu", k, v);
        }
        fclose(fp);
    }
    printf("%s kB\n", buf);
    bool mounted = false;
    if (FILE* fp = fopen("/proc/mounts", "r")) {
        char line[512];
        while (fgets(line, sizeof line, fp))
            if (strstr(line, " /sys/kernel/debug debugfs "))
                mounted = true;
        fclose(fp);
    }
    if (!mounted) {
        printf("RESULT k %s gc debugfs not mounted\n", stage);
        return;
    }
    FILE* fp = fopen("/sys/kernel/debug/gc/meminfo", "r");
    if (!fp) {
        printf("RESULT k %s gc meminfo unreadable %s\n", stage, strerror(errno));
        return;
    }
    char line[256];
    while (fgets(line, sizeof line, fp)) {
        line[strcspn(line, "\n")] = 0;
        if (line[0])
            printf("RESULT k %s gc %s\n", stage, line);
    }
    fclose(fp);
}

void quad(Ctx& c, GLuint tex)
{
    c.gl.BindTexture(GL_TEXTURE_2D, tex);
    c.gl.DrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

constexpr int kRtN = 60;
constexpr int64_t kRtFrameNs = 16666667;

struct Pbo {
    void (*Gen)(GLsizei, GLuint*);
    void (*Delete)(GLsizei, const GLuint*);
    void (*Bind)(GLenum, GLuint);
    void (*Data)(GLenum, intptr_t, const void*, GLenum);
    void* (*Map)(GLenum, intptr_t, intptr_t, GLbitfield);
    GLboolean (*Unmap)(GLenum);
    void (*Store)(GLenum, GLint);
};

void rows_out(const Dumb& d, const void* from)
{
    for (int y = 0; y < kH; y++)
        memcpy((uint8_t*)d.map + (size_t)y * d.pitch, (const uint32_t*)from + (size_t)y * kW, (size_t)kW * 4);
}

bool rt_right(const Dumb& d, const std::vector<uint32_t>& want, const char* name)
{
    int y = 0;
    while (y < kH && memcmp((const uint8_t*)d.map + (size_t)y * d.pitch, &want[(size_t)y * kW], (size_t)kW * 4) == 0)
        y++;
    printf("RESULT rt %s content %s\n", name, y == kH ? "right" : "wrong");
    return y == kH;
}

int item_rt(Ctx& c)
{
    constexpr GLenum kPack = 0x88EB, kStreamRead = 0x88E1, kRowLength = 0x0D02;
    constexpr GLbitfield kMapRead = 1;
    Pbo b{};
    b.Gen = (decltype(b.Gen))gl_sym("glGenBuffers");
    b.Delete = (decltype(b.Delete))gl_sym("glDeleteBuffers");
    b.Bind = (decltype(b.Bind))gl_sym("glBindBuffer");
    b.Data = (decltype(b.Data))gl_sym("glBufferData");
    b.Map = (decltype(b.Map))gl_sym("glMapBufferRange");
    b.Unmap = (decltype(b.Unmap))gl_sym("glUnmapBuffer");
    b.Store = (decltype(b.Store))gl_sym("glPixelStorei");
    if (!b.Gen || !b.Delete || !b.Bind || !b.Data || !b.Map || !b.Unmap || !b.Store) {
        printf("RESULT rt entry points missing\n");
        return 1;
    }
    Dumb d;
    if (c.dfd < 0 || !dumb_make(c.dfd, d, true)) {
        dumb_free(c.dfd, d);
        return 1;
    }
    const std::vector<uint32_t>& src = *c.src;
    std::vector<int64_t> issue, wait, copy, cpu, direct, plain;
    bool ok = true;

    GLuint pbo[2] = {};
    b.Gen(2, pbo);
    for (GLuint p : pbo) {
        b.Bind(kPack, p);
        b.Data(kPack, (intptr_t)kPx * 4, nullptr, kStreamRead);
    }
    memset(d.map, 0, d.size);
    int64_t t0 = now_ns();
    for (int i = 0; i <= kRtN; i++) {
        int64_t left = t0 + i * kRtFrameNs - now_ns();
        if (left > 0) {
            timespec ts{0, (long)left};
            nanosleep(&ts, nullptr);
        }
        int64_t spent = 0;
        if (i) {
            b.Bind(kPack, pbo[(i - 1) & 1]);
            int64_t t1 = now_ns();
            const void* m = b.Map(kPack, 0, (intptr_t)kPx * 4, kMapRead);
            int64_t t2 = now_ns();
            if (!m) {
                printf("RESULT rt map fail gl_err 0x%x\n", c.gl.GetError());
                ok = false;
                break;
            }
            rows_out(d, m);
            int64_t t3 = now_ns();
            b.Unmap(kPack);
            wait.push_back(t2 - t1);
            copy.push_back(t3 - t2);
            spent = t3 - t1;
        }
        if (i == kRtN) {
            cpu.push_back(spent);
            break;
        }
        quad(c, c.tsrc);
        b.Bind(kPack, pbo[i & 1]);
        int64_t t4 = now_ns();
        c.gl.ReadPixels(0, 0, kW, kH, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        c.gl.Flush();
        int64_t t5 = now_ns();
        issue.push_back(t5 - t4);
        if (i)
            cpu.push_back(spent + t5 - t4);
    }
    b.Bind(kPack, 0);
    b.Delete(2, pbo);
    if (ok) {
        stats("rt frame behind issue", issue);
        stats("rt frame behind map wait", wait);
        stats("rt frame behind copy to scanout", copy);
        stats("rt frame behind cpu a frame", cpu);
        ok = rt_right(d, src, "frame behind");
    }

    memset(d.map, 0, d.size);
    b.Store(kRowLength, (GLint)(d.pitch / 4));
    for (int i = 0; i < kRtN; i++) {
        quad(c, c.tsrc);
        c.gl.Finish();
        int64_t a = now_ns();
        c.gl.ReadPixels(0, 0, kW, kH, GL_RGBA, GL_UNSIGNED_BYTE, d.map);
        direct.push_back(now_ns() - a);
    }
    b.Store(kRowLength, 0);
    stats("rt read into scanout", direct);
    ok &= rt_right(d, src, "read into scanout");

    memset(d.map, 0, d.size);
    for (int i = 0; i < kRtN; i++) {
        int64_t a = now_ns();
        rows_out(d, src.data());
        plain.push_back(now_ns() - a);
    }
    stats("rt plain copy to scanout", plain);
    ok &= rt_right(d, src, "plain copy");
    dumb_free(c.dfd, d);
    return !ok;
}

int item_sl(Ctx& c)
{
    int bad = 1;
    if (!c.egl.MakeCurrent(c.dpy, nullptr, nullptr, c.ctx)) {
        printf("RESULT sl surfaceless make current fail err 0x%x\n", c.egl.GetError());
    } else {
        printf("RESULT sl surfaceless make current ok\n");
        std::vector<uint32_t> got(kPx);
        c.gl.BindTexture(GL_TEXTURE_2D, c.tsrc);
        tex_params(c.gl, GL_NEAREST, GL_NEAREST);
        draw_copy(c, c.tsrc);
        c.gl.ReadPixels(0, 0, kW, kH, GL_RGBA, GL_UNSIGNED_BYTE, got.data());
        bad = compare("draw", got.data(), c.src->data(), 0xFFFFFFFF, "sl match") > 0;
    }
    if (!c.egl.MakeCurrent(c.dpy, c.surf, c.surf, c.ctx)) {
        printf("RESULT sl restore context fail err 0x%x\n", c.egl.GetError());
        bad = 1;
    }
    return bad;
}

}

int main(int argc, char** argv)
{
    const char* dir = argc > 1 ? argv[1] : "/vendor/lib64";
    if (argc > 2)
        g_items = argv[2];
    setvbuf(stdout, nullptr, _IOLBF, 0);
    struct sigaction sa{};
    sa.sa_sigaction = on_fault;
    sa.sa_flags = SA_SIGINFO;
    sigaction(SIGSEGV, &sa, nullptr);
    sigaction(SIGBUS, &sa, nullptr);
    sigaction(SIGILL, &sa, nullptr);
    printf("RESULT items %s\n", g_items);
    if (picked("k"))
        item_k("before load");
    Egl egl{};
    Gl gl{};
    if (!load_libs(dir, egl, gl))
        return 1;

    EGLDisplay dpy = nullptr;
    EGLConfig cfg = nullptr;
    if (!egl_init(egl, &dpy, &cfg))
        return 1;
    const EGLint pb_attr[] = {EGL_WIDTH, 16, EGL_HEIGHT, 16, EGL_NONE};
    EGLSurface surf = egl.CreatePbufferSurface(dpy, cfg, pb_attr);
    const EGLint ctx_attr[] = {EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE};
    EGLContext ctx = egl.CreateContext(dpy, cfg, nullptr, ctx_attr);
    if (!surf || !ctx || !egl.MakeCurrent(dpy, surf, surf, ctx)) {
        printf("RESULT egl context fail surf=%p ctx=%p err=0x%x\n", surf, ctx, egl.GetError());
        return 1;
    }
    printf("RESULT gl vendor '%s' renderer '%s' version '%s' glsl '%s'\n", gl.GetString(GL_VENDOR),
           gl.GetString(GL_RENDERER), gl.GetString(GL_VERSION), gl.GetString(GL_SHADING_LANGUAGE_VERSION));
    if (picked("k"))
        item_k("after egl init");

    GLint um = 0;
    GLuint prog = 0;
    if (!program(gl, &um, kFs, &prog))
        return 1;
    printf("RESULT program ok\n");

    std::vector<uint32_t> src(kPx), base(kPx), over(kPx), want(kPx), got(kPx);
    for (auto& p : src)
        p = rnd() | 0xFF000000;
    for (auto& p : base)
        p = rnd() | 0xFF000000;
    for (auto& p : over) {
        uint32_t v = rnd(), a = v >> 24;
        p = a << 24 | mul_un8(v >> 16 & 0xFF, a) << 16 | mul_un8(v >> 8 & 0xFF, a) << 8 | mul_un8(v & 0xFF, a);
    }

    GLuint texs[4];
    gl.GenTextures(4, texs);
    for (GLuint t : texs) {
        gl.BindTexture(GL_TEXTURE_2D, t);
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    }
    GLuint tsrc = texs[0], tbase = texs[1], tover = texs[2], ttarget = texs[3];
    gl.ActiveTexture(GL_TEXTURE0);
    gl.BindTexture(GL_TEXTURE_2D, tsrc);
    gl.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, kW, kH, 0, GL_RGBA, GL_UNSIGNED_BYTE, src.data());
    gl.BindTexture(GL_TEXTURE_2D, tbase);
    gl.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, kW, kH, 0, GL_RGBA, GL_UNSIGNED_BYTE, base.data());
    gl.BindTexture(GL_TEXTURE_2D, tover);
    gl.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, kW, kH, 0, GL_RGBA, GL_UNSIGNED_BYTE, over.data());
    gl.BindTexture(GL_TEXTURE_2D, ttarget);
    gl.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, kW, kH, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    GLuint fbo;
    gl.GenFramebuffers(1, &fbo);
    gl.BindFramebuffer(GL_FRAMEBUFFER, fbo);
    gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, ttarget, 0);
    GLenum st = gl.CheckFramebufferStatus(GL_FRAMEBUFFER);
    if (st != GL_FRAMEBUFFER_COMPLETE) {
        printf("RESULT fbo incomplete 0x%x\n", st);
        return 1;
    }
    gl.Viewport(0, 0, kW, kH);
    printf("RESULT fbo ok gl_err 0x%x\n", gl.GetError());

    Ctx c{egl, gl, dpy, um};
    c.prog = prog;
    c.cfg = cfg;
    c.surf = surf;
    c.ctx = ctx;
    c.fbo = fbo;
    c.tsrc = tsrc;
    c.src = &src;
    int bad = 0;
    if (picked("base")) {
        float m[16];
        identity(m);
        gl.UniformMatrix4fv(um, 1, 0, m);
        gl.BindTexture(GL_TEXTURE_2D, tsrc);
        gl.DrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        gl.Finish();
        gl.ReadPixels(0, 0, kW, kH, GL_RGBA, GL_UNSIGNED_BYTE, got.data());
        bad |= compare("copy", got.data(), src.data(), 0xFFFFFFFF) > 0;

        gl.BindTexture(GL_TEXTURE_2D, tbase);
        gl.DrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        gl.Enable(GL_BLEND);
        gl.BlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
        gl.BindTexture(GL_TEXTURE_2D, tover);
        gl.DrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        gl.Finish();
        gl.Disable(GL_BLEND);
        gl.ReadPixels(0, 0, kW, kH, GL_RGBA, GL_UNSIGNED_BYTE, got.data());
        for (int i = 0; i < kPx; i++) {
            uint32_t sp = over[i], dp = base[i], ia = 255 - (sp >> 24), o = 0;
            for (int k = 0; k < 32; k += 8)
                o |= std::min(mul_un8(dp >> k & 0xFF, ia) + (sp >> k & 0xFF), 255u) << k;
            want[i] = o;
        }
        bad |= compare("over", got.data(), want.data(), 0xFFFFFF) > 2;

        std::vector<int64_t> t;
        for (int i = 0; i < 30; i++) {
            int64_t a = now_ns();
            gl.BindTexture(GL_TEXTURE_2D, tbase);
            gl.DrawArrays(GL_TRIANGLE_STRIP, 0, 4);
            gl.Enable(GL_BLEND);
            gl.BindTexture(GL_TEXTURE_2D, tover);
            gl.DrawArrays(GL_TRIANGLE_STRIP, 0, 4);
            gl.Disable(GL_BLEND);
            gl.Finish();
            t.push_back(now_ns() - a);
        }
        stats("copy+over", t);

        gl.BindTexture(GL_TEXTURE_2D, tsrc);
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        t.clear();
        for (int i = 0; i < 30; i++) {
            perspective(m, 5.0f + i);
            gl.UniformMatrix4fv(um, 1, 0, m);
            int64_t a = now_ns();
            gl.ClearColor(0, 0, 0, 1);
            gl.Clear(GL_COLOR_BUFFER_BIT);
            gl.DrawArrays(GL_TRIANGLE_STRIP, 0, 4);
            gl.Finish();
            t.push_back(now_ns() - a);
        }
        stats("clear+perspective", t);
        gl.ReadPixels(0, 0, kW, kH, GL_RGBA, GL_UNSIGNED_BYTE, got.data());
        int lit = 0;
        for (uint32_t p : got)
            lit += (p & 0xFFFFFF) != 0;
        printf("RESULT perspective covered_px %d of %d\n", lit, kPx);

        t.clear();
        for (int i = 0; i < 10; i++) {
            int64_t a = now_ns();
            gl.BindTexture(GL_TEXTURE_2D, tsrc);
            gl.TexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, kW, kH, GL_RGBA, GL_UNSIGNED_BYTE, src.data());
            gl.Finish();
            t.push_back(now_ns() - a);
        }
        stats("upload", t);
        t.clear();
        for (int i = 0; i < 10; i++) {
            int64_t a = now_ns();
            gl.ReadPixels(0, 0, kW, kH, GL_RGBA, GL_UNSIGNED_BYTE, got.data());
            t.push_back(now_ns() - a);
        }
        stats("readback", t);
        printf("RESULT gl_err 0x%x\n", gl.GetError());
        bad |= dmabuf_tests(c, tsrc, src);
        printf("RESULT gl_err 0x%x\n", gl.GetError());
    }

    c.dfd = open("/dev/dri/card0", O_RDWR | O_CLOEXEC);
    if (c.dfd < 0)
        printf("RESULT dumb open fail %s\n", strerror(errno));
    const struct {
        const char* name;
        int (*fn)(Ctx&);
    } items[] = {{"a", item_a},   {"b", item_b},   {"c", item_c},   {"d", item_d},   {"f", item_f},
                 {"g", item_g},   {"i", item_i},   {"j", item_j},   {"n", item_n},   {"r", item_r},
                 {"r2", item_r2}, {"r3", item_r3}, {"r4", item_r4}, {"r5", item_r5}, {"r6", item_r6},
                 {"m", item_m},   {"ramp", item_ramp}, {"sl", item_sl},   {"rt", item_rt}};
    for (const auto& it : items) {
        if (!picked(it.name, strcmp(it.name, "i") != 0 && strcmp(it.name, "sl") != 0 && strcmp(it.name, "rt") != 0))
            continue;
        reset(c);
        g_item = it.name;
        printf("RESULT %s start\n", it.name);
        int r = it.fn(c);
        printf("RESULT %s %s gl_err 0x%x\n", it.name, r ? "fail" : "pass", gl.GetError());
        bad |= r;
    }
    g_item = "";
    if (c.dfd >= 0)
        close(c.dfd);
    if (picked("e"))
        item_e();
    if (picked("k"))
        item_k("after items");
    egl.MakeCurrent(dpy, nullptr, nullptr, nullptr);
    egl.Terminate(dpy);
    printf("RESULT done\n");
    return bad ? 2 : 0;
}
