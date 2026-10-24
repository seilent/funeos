#include "../gfx/bgal.h"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <csignal>
#include <drm/drm.h>
#include <drm/drm_fourcc.h>
#include <drm/drm_mode.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <cstring>
#include <ctime>
#include <ucontext.h>
#include <unistd.h>
#include <vector>

namespace {

using EGLint = int32_t;
using EGLBoolean = unsigned;
using EGLDisplay = void*;
using EGLConfig = void*;
using EGLSurface = void*;
using EGLContext = void*;
using GLenum = unsigned;
using GLuint = unsigned;
using GLint = int;
using GLsizei = int;
using GLfloat = float;
using GLbitfield = unsigned;
using GLboolean = unsigned char;

enum : EGLint {
    EGL_ALPHA_SIZE = 0x3021,
    EGL_BLUE_SIZE = 0x3022,
    EGL_GREEN_SIZE = 0x3023,
    EGL_RED_SIZE = 0x3024,
    EGL_SURFACE_TYPE = 0x3033,
    EGL_NONE = 0x3038,
    EGL_RENDERABLE_TYPE = 0x3040,
    EGL_VENDOR = 0x3053,
    EGL_VERSION = 0x3054,
    EGL_EXTENSIONS = 0x3055,
    EGL_HEIGHT = 0x3056,
    EGL_WIDTH = 0x3057,
    EGL_CLIENT_APIS = 0x308D,
    EGL_CONTEXT_CLIENT_VERSION = 0x3098,
    EGL_LINUX_DMA_BUF_EXT = 0x3270,
    EGL_LINUX_DRM_FOURCC_EXT = 0x3271,
    EGL_DMA_BUF_PLANE0_FD_EXT = 0x3272,
    EGL_DMA_BUF_PLANE0_OFFSET_EXT = 0x3273,
    EGL_DMA_BUF_PLANE0_PITCH_EXT = 0x3274,
    EGL_PBUFFER_BIT = 0x0001,
    EGL_OPENGL_ES2_BIT = 0x0004,
};

enum : GLenum {
    GL_ONE = 1,
    GL_TRIANGLE_STRIP = 0x0005,
    GL_ONE_MINUS_SRC_ALPHA = 0x0303,
    GL_BLEND = 0x0BE2,
    GL_TEXTURE_2D = 0x0DE1,
    GL_VENDOR = 0x1F00,
    GL_RENDERER = 0x1F01,
    GL_VERSION = 0x1F02,
    GL_EXTENSIONS = 0x1F03,
    GL_UNSIGNED_BYTE = 0x1401,
    GL_FLOAT = 0x1406,
    GL_RGBA = 0x1908,
    GL_NEAREST = 0x2600,
    GL_LINEAR = 0x2601,
    GL_TEXTURE_MAG_FILTER = 0x2800,
    GL_TEXTURE_MIN_FILTER = 0x2801,
    GL_TEXTURE_WRAP_S = 0x2802,
    GL_TEXTURE_WRAP_T = 0x2803,
    GL_CLAMP_TO_EDGE = 0x812F,
    GL_TEXTURE0 = 0x84C0,
    GL_FRAGMENT_SHADER = 0x8B30,
    GL_VERTEX_SHADER = 0x8B31,
    GL_COMPILE_STATUS = 0x8B81,
    GL_LINK_STATUS = 0x8B82,
    GL_SHADING_LANGUAGE_VERSION = 0x8B8C,
    GL_FRAMEBUFFER_COMPLETE = 0x8CD5,
    GL_COLOR_ATTACHMENT0 = 0x8CE0,
    GL_FRAMEBUFFER = 0x8D40,
};

constexpr GLbitfield GL_COLOR_BUFFER_BIT = 0x00004000;

const int kW = 720, kH = 1280, kPx = kW * kH;

struct g2d_buf {
    void* handle;
    void* vaddr;
    int paddr;
    int size;
};

struct Egl {
    EGLDisplay (*GetDisplay)(void*);
    EGLBoolean (*Initialize)(EGLDisplay, EGLint*, EGLint*);
    const char* (*QueryString)(EGLDisplay, EGLint);
    EGLBoolean (*ChooseConfig)(EGLDisplay, const EGLint*, EGLConfig*, EGLint, EGLint*);
    EGLSurface (*CreatePbufferSurface)(EGLDisplay, EGLConfig, const EGLint*);
    EGLContext (*CreateContext)(EGLDisplay, EGLConfig, EGLContext, const EGLint*);
    EGLBoolean (*MakeCurrent)(EGLDisplay, EGLSurface, EGLSurface, EGLContext);
    EGLint (*GetError)();
    EGLBoolean (*Terminate)(EGLDisplay);
    void* (*CreateImageKHR)(EGLDisplay, EGLContext, EGLint, void*, const EGLint*);
    EGLBoolean (*DestroyImageKHR)(EGLDisplay, void*);
};

struct Gl {
    void (*ActiveTexture)(GLenum);
    void (*AttachShader)(GLuint, GLuint);
    void (*BindFramebuffer)(GLenum, GLuint);
    void (*BindTexture)(GLenum, GLuint);
    void (*BlendFunc)(GLenum, GLenum);
    GLenum (*CheckFramebufferStatus)(GLenum);
    void (*Clear)(GLbitfield);
    void (*ClearColor)(GLfloat, GLfloat, GLfloat, GLfloat);
    void (*CompileShader)(GLuint);
    GLuint (*CreateProgram)();
    GLuint (*CreateShader)(GLenum);
    void (*Disable)(GLenum);
    void (*DrawArrays)(GLenum, GLint, GLsizei);
    void (*Enable)(GLenum);
    void (*EnableVertexAttribArray)(GLuint);
    void (*Finish)();
    void (*FramebufferTexture2D)(GLenum, GLenum, GLenum, GLuint, GLint);
    void (*GenFramebuffers)(GLsizei, GLuint*);
    void (*GenTextures)(GLsizei, GLuint*);
    GLint (*GetAttribLocation)(GLuint, const char*);
    GLenum (*GetError)();
    void (*GetProgramInfoLog)(GLuint, GLsizei, GLsizei*, char*);
    void (*GetProgramiv)(GLuint, GLenum, GLint*);
    void (*GetShaderInfoLog)(GLuint, GLsizei, GLsizei*, char*);
    void (*GetShaderiv)(GLuint, GLenum, GLint*);
    const unsigned char* (*GetString)(GLenum);
    GLint (*GetUniformLocation)(GLuint, const char*);
    void (*LinkProgram)(GLuint);
    void (*ReadPixels)(GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void*);
    void (*ShaderSource)(GLuint, GLsizei, const char* const*, const GLint*);
    void (*TexImage2D)(GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void*);
    void (*TexParameteri)(GLenum, GLenum, GLint);
    void (*TexSubImage2D)(GLenum, GLint, GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, const void*);
    void (*Uniform1i)(GLint, GLint);
    void (*UniformMatrix4fv)(GLint, GLsizei, GLboolean, const GLfloat*);
    void (*UseProgram)(GLuint);
    void (*VertexAttribPointer)(GLuint, GLint, GLenum, GLboolean, GLsizei, const void*);
    void (*EGLImageTargetTexture2DOES)(GLenum, void*);
    void (*Viewport)(GLint, GLint, GLsizei, GLsizei);
};

template <typename T>
bool bind(T& fp, const char* name)
{
    fp = (T)bgal::sym(name);
    if (!fp)
        printf("RESULT missing %s\n", name);
    return fp != nullptr;
}

#define B(api, pre, n) ok &= bind(api.n, pre #n)

int64_t now_ns()
{
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}

uint32_t seed = 0x12345678;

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

const char* kVs = "attribute vec4 p;\n"
                  "attribute vec2 t;\n"
                  "uniform mat4 m;\n"
                  "varying highp vec2 v;\n"
                  "void main() { gl_Position = m * p; v = t; }\n";

const char* kFs = "precision highp float;\n"
                  "uniform sampler2D s;\n"
                  "varying highp vec2 v;\n"
                  "void main() { gl_FragColor = texture2D(s, v); }\n";

GLuint shader(Gl& gl, GLenum type, const char* src)
{
    GLuint s = gl.CreateShader(type);
    gl.ShaderSource(s, 1, &src, nullptr);
    gl.CompileShader(s);
    GLint ok = 0;
    gl.GetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[512] = {};
        gl.GetShaderInfoLog(s, sizeof log, nullptr, log);
        printf("RESULT shader fail %s\n", log);
        return 0;
    }
    return s;
}

void identity(float* m)
{
    memset(m, 0, 16 * sizeof(float));
    m[0] = m[5] = m[10] = m[15] = 1;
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
    fprintf(stdout, "RESULT fault sig %d addr %p pc 0x%llx lr 0x%llx\n", sig, si->si_addr, pc, lr);
    fflush(stdout);
    _exit(3);
}

int compare(const char* name, const std::vector<uint32_t>& got, const std::vector<uint32_t>& want, uint32_t mask)
{
    int diff = 0, worst = 0, first = -1;
    for (int i = 0; i < kPx; i++) {
        uint32_t x = got[i] & mask, y = want[i] & mask;
        if (x == y)
            continue;
        if (first < 0)
            first = i;
        diff++;
        for (int k = 0; k < 32; k += 8)
            worst = std::max(worst, std::abs((int)(x >> k & 0xFF) - (int)(y >> k & 0xFF)));
    }
    printf("RESULT match %s diff_px %d max_channel_diff %d", name, diff, worst);
    if (first >= 0)
        printf(" first %d got 0x%08x want 0x%08x", first, got[first], want[first]);
    printf("\n");
    return worst;
}

struct Ctx {
    Egl& egl;
    Gl& gl;
    EGLDisplay dpy;
    GLint um;
};

bool is_dmabuf(int fd)
{
    if (fd < 3)
        return false;
    char path[64], link[128] = {};
    snprintf(path, sizeof path, "/proc/self/fd/%d", fd);
    ssize_t n = readlink(path, link, sizeof link - 1);
    return n > 0 && strstr(link, "dmabuf");
}

uint32_t to_argb(uint32_t rgba)
{
    return (rgba & 0xFF00FF00) | (rgba >> 16 & 0xFF) | (rgba & 0xFF) << 16;
}

GLuint image_texture(Ctx& c, int fd, int pitch, void** img)
{
    const EGLint attr[] = {EGL_WIDTH, kW, EGL_HEIGHT, kH, EGL_LINUX_DRM_FOURCC_EXT, (EGLint)DRM_FORMAT_ARGB8888,
                           EGL_DMA_BUF_PLANE0_FD_EXT, fd, EGL_DMA_BUF_PLANE0_OFFSET_EXT, 0,
                           EGL_DMA_BUF_PLANE0_PITCH_EXT, pitch, EGL_NONE};
    *img = c.egl.CreateImageKHR(c.dpy, nullptr, EGL_LINUX_DMA_BUF_EXT, nullptr, attr);
    if (!*img) {
        printf("RESULT image fail fd %d err 0x%x\n", fd, c.egl.GetError());
        return 0;
    }
    GLuint t;
    c.gl.GenTextures(1, &t);
    c.gl.BindTexture(GL_TEXTURE_2D, t);
    c.gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    c.gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    c.gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    c.gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    c.gl.EGLImageTargetTexture2DOES(GL_TEXTURE_2D, *img);
    GLenum e = c.gl.GetError();
    if (e) {
        printf("RESULT image texture gl_err 0x%x\n", e);
        return 0;
    }
    return t;
}

bool attach(Ctx& c, GLuint tex)
{
    GLuint fbo;
    c.gl.GenFramebuffers(1, &fbo);
    c.gl.BindFramebuffer(GL_FRAMEBUFFER, fbo);
    c.gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
    GLenum st = c.gl.CheckFramebufferStatus(GL_FRAMEBUFFER);
    if (st != GL_FRAMEBUFFER_COMPLETE)
        printf("RESULT image fbo incomplete 0x%x\n", st);
    c.gl.Viewport(0, 0, kW, kH);
    return st == GL_FRAMEBUFFER_COMPLETE;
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
    int a = compare(name, got, want, 0xFFFFFFFF);
    int b = compare(n2, got, flip, 0xFFFFFFFF);
    return std::min(a, b);
}

struct Dumb {
    uint32_t handle = 0, pitch = 0;
    uint64_t size = 0;
    int fd = -1;
    void* map = MAP_FAILED;
};

bool dumb_make(int dfd, Dumb& d)
{
    drm_mode_create_dumb cd{};
    cd.width = kW;
    cd.height = kH;
    cd.bpp = 32;
    if (ioctl(dfd, DRM_IOCTL_MODE_CREATE_DUMB, &cd)) {
        printf("RESULT dumb create fail %s\n", strerror(errno));
        return false;
    }
    d.handle = cd.handle;
    d.pitch = cd.pitch;
    d.size = cd.size;
    drm_prime_handle ph{};
    ph.handle = cd.handle;
    ph.flags = DRM_CLOEXEC | DRM_RDWR;
    ph.fd = -1;
    int pr = ioctl(dfd, DRM_IOCTL_PRIME_HANDLE_TO_FD, &ph);
    printf("RESULT dumb pitch %u size %llu prime %s fd %d\n", cd.pitch, (unsigned long long)cd.size,
           pr ? strerror(errno) : "ok", ph.fd);
    if (pr || !is_dmabuf(ph.fd)) {
        printf("RESULT dumb prime fd %d is not a dmabuf\n", ph.fd);
        return false;
    }
    d.fd = ph.fd;
    drm_mode_map_dumb md{};
    md.handle = cd.handle;
    if (!ioctl(dfd, DRM_IOCTL_MODE_MAP_DUMB, &md))
        d.map = mmap(nullptr, cd.size, PROT_READ | PROT_WRITE, MAP_SHARED, dfd, (off_t)md.offset);
    if (d.map == MAP_FAILED || d.pitch != kW * 4) {
        printf("RESULT dumb map fail or pitch %u\n", d.pitch);
        return false;
    }
    return true;
}

void dumb_free(int dfd, Dumb& d)
{
    if (d.map != MAP_FAILED)
        munmap(d.map, d.size);
    if (d.fd >= 0)
        close(d.fd);
    if (d.handle) {
        drm_mode_destroy_dumb dd{};
        dd.handle = d.handle;
        ioctl(dfd, DRM_IOCTL_MODE_DESTROY_DUMB, &dd);
    }
    d = Dumb{};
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

}

int main(int argc, char** argv)
{
    const char* dir = argc > 1 ? argv[1] : "/vendor/lib64";
    setvbuf(stdout, nullptr, _IOLBF, 0);
    struct sigaction sa{};
    sa.sa_sigaction = on_fault;
    sa.sa_flags = SA_SIGINFO;
    sigaction(SIGSEGV, &sa, nullptr);
    sigaction(SIGBUS, &sa, nullptr);
    sigaction(SIGILL, &sa, nullptr);
    const char* libs[] = {"libGAL.so", "libg2d.so", "libVSC.so", "libGLSLC.so", "egl/libGLESv2_VIVANTE.so", "libdrm_vivante.so",
                          "egl/libEGL_VIVANTE.so"};
    for (const char* l : libs) {
        char path[256];
        snprintf(path, sizeof path, "%s/%s", dir, l);
        if (!bgal::open_lib(path)) {
            printf("RESULT load fail %s %s\n", l, bgal::last_error());
            return 1;
        }
        printf("RESULT load ok %s\n", l);
    }
    bgal::thread_init();

    Egl egl{};
    Gl gl{};
    bool ok = true;
    B(egl, "egl", GetDisplay);
    B(egl, "egl", Initialize);
    B(egl, "egl", QueryString);
    B(egl, "egl", ChooseConfig);
    B(egl, "egl", CreatePbufferSurface);
    B(egl, "egl", CreateContext);
    B(egl, "egl", MakeCurrent);
    B(egl, "egl", GetError);
    B(egl, "egl", Terminate);
    B(egl, "egl", CreateImageKHR);
    B(egl, "egl", DestroyImageKHR);
    B(gl, "gl", EGLImageTargetTexture2DOES);
    B(gl, "gl", ActiveTexture);
    B(gl, "gl", AttachShader);
    B(gl, "gl", BindFramebuffer);
    B(gl, "gl", BindTexture);
    B(gl, "gl", BlendFunc);
    B(gl, "gl", CheckFramebufferStatus);
    B(gl, "gl", Clear);
    B(gl, "gl", ClearColor);
    B(gl, "gl", CompileShader);
    B(gl, "gl", CreateProgram);
    B(gl, "gl", CreateShader);
    B(gl, "gl", Disable);
    B(gl, "gl", DrawArrays);
    B(gl, "gl", Enable);
    B(gl, "gl", EnableVertexAttribArray);
    B(gl, "gl", Finish);
    B(gl, "gl", FramebufferTexture2D);
    B(gl, "gl", GenFramebuffers);
    B(gl, "gl", GenTextures);
    B(gl, "gl", GetAttribLocation);
    B(gl, "gl", GetError);
    B(gl, "gl", GetProgramInfoLog);
    B(gl, "gl", GetProgramiv);
    B(gl, "gl", GetShaderInfoLog);
    B(gl, "gl", GetShaderiv);
    B(gl, "gl", GetString);
    B(gl, "gl", GetUniformLocation);
    B(gl, "gl", LinkProgram);
    B(gl, "gl", ReadPixels);
    B(gl, "gl", ShaderSource);
    B(gl, "gl", TexImage2D);
    B(gl, "gl", TexParameteri);
    B(gl, "gl", TexSubImage2D);
    B(gl, "gl", Uniform1i);
    B(gl, "gl", UniformMatrix4fv);
    B(gl, "gl", UseProgram);
    B(gl, "gl", VertexAttribPointer);
    B(gl, "gl", Viewport);
    if (!ok)
        return 1;

    EGLDisplay dpy = egl.GetDisplay(nullptr);
    EGLint major = 0, minor = 0;
    if (!dpy || !egl.Initialize(dpy, &major, &minor)) {
        printf("RESULT egl init fail dpy=%p err=0x%x %s\n", dpy, egl.GetError(), bgal::last_error());
        return 1;
    }
    printf("RESULT egl init ok %d.%d vendor '%s' version '%s' apis '%s'\n", major, minor,
           egl.QueryString(dpy, EGL_VENDOR), egl.QueryString(dpy, EGL_VERSION), egl.QueryString(dpy, EGL_CLIENT_APIS));
    printf("RESULT egl extensions '%s'\n", egl.QueryString(dpy, EGL_EXTENSIONS));

    const EGLint cfg_attr[] = {EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
                               EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_NONE};
    EGLConfig cfg = nullptr;
    EGLint ncfg = 0;
    if (!egl.ChooseConfig(dpy, cfg_attr, &cfg, 1, &ncfg) || ncfg < 1) {
        printf("RESULT egl config fail err=0x%x\n", egl.GetError());
        return 1;
    }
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

    GLuint vs = shader(gl, GL_VERTEX_SHADER, kVs), fs = shader(gl, GL_FRAGMENT_SHADER, kFs);
    if (!vs || !fs)
        return 1;
    GLuint prog = gl.CreateProgram();
    gl.AttachShader(prog, vs);
    gl.AttachShader(prog, fs);
    gl.LinkProgram(prog);
    GLint linked = 0;
    gl.GetProgramiv(prog, GL_LINK_STATUS, &linked);
    if (!linked) {
        char log[512] = {};
        gl.GetProgramInfoLog(prog, sizeof log, nullptr, log);
        printf("RESULT link fail %s\n", log);
        return 1;
    }
    gl.UseProgram(prog);
    GLint ap = gl.GetAttribLocation(prog, "p"), at = gl.GetAttribLocation(prog, "t");
    GLint um = gl.GetUniformLocation(prog, "m"), us = gl.GetUniformLocation(prog, "s");
    static const float pos[] = {-1, -1, 1, -1, -1, 1, 1, 1};
    static const float tex[] = {0, 0, 1, 0, 0, 1, 1, 1};
    gl.VertexAttribPointer((GLuint)ap, 2, GL_FLOAT, 0, 0, pos);
    gl.VertexAttribPointer((GLuint)at, 2, GL_FLOAT, 0, 0, tex);
    gl.EnableVertexAttribArray((GLuint)ap);
    gl.EnableVertexAttribArray((GLuint)at);
    gl.Uniform1i(us, 0);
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

    float m[16];
    identity(m);
    gl.UniformMatrix4fv(um, 1, 0, m);
    gl.BindTexture(GL_TEXTURE_2D, tsrc);
    gl.DrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    gl.Finish();
    gl.ReadPixels(0, 0, kW, kH, GL_RGBA, GL_UNSIGNED_BYTE, got.data());
    int bad = compare("copy", got, src, 0xFFFFFFFF) > 0;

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
    bad |= compare("over", got, want, 0xFFFFFF) > 2;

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
    Ctx c{egl, gl, dpy, um};
    bad |= dmabuf_tests(c, tsrc, src);
    printf("RESULT gl_err 0x%x\n", gl.GetError());
    egl.MakeCurrent(dpy, nullptr, nullptr, nullptr);
    egl.Terminate(dpy);
    printf("RESULT done\n");
    return bad ? 2 : 0;
}
