#include "../gfx/glproto.h"
#include "glcommon.h"

#include <cerrno>
#include <csignal>
#include <cstdarg>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <map>
#include <poll.h>
#include <set>
#include <sys/eventfd.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

using namespace glc;
namespace gp = fd::glproto;
using fd::GlDraw;
using fd::GlFilter;
using fd::GlOp;

namespace {

constexpr int kSock = 3;
constexpr const char* kVersion = "V6.2.4.p4.190076";
constexpr int kWarmFenceMs = 2000;

const char* kVs = "attribute vec2 p;\n"
                  "uniform mat4 m;\n"
                  "varying highp vec2 v;\n"
                  "void main() { gl_Position = m * vec4(p, 0.0, 1.0); v = p; }\n";

const char* kFsFill = "precision mediump float;\n"
                      "uniform vec4 col;\n"
                      "uniform float k;\n"
                      "void main() { gl_FragColor = vec4(col.rgb, col.a * k); }\n";

const char* kFsTex = "precision highp float;\n"
                     "uniform sampler2D s;\n"
                     "uniform float a;\n"
                     "uniform float k;\n"
                     "varying highp vec2 v;\n"
                     "void main() { vec4 c = texture2D(s, v) * a; gl_FragColor = vec4(c.rgb, c.a * k); }\n";

const float kQuad[] = {0, 0, 1, 0, 0, 1, 1, 1};

void say(const char* fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    fputs("funeos-gl: ", stderr);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
    fflush(stderr);
}

bool send_msg(const void* m, size_t n, int fd = -1)
{
    iovec io{const_cast<void*>(m), n};
    msghdr h{};
    h.msg_iov = &io;
    h.msg_iovlen = 1;
    alignas(cmsghdr) char ctl[CMSG_SPACE(sizeof(int))] = {};
    if (fd >= 0) {
        h.msg_control = ctl;
        h.msg_controllen = sizeof ctl;
        cmsghdr* c = CMSG_FIRSTHDR(&h);
        c->cmsg_level = SOL_SOCKET;
        c->cmsg_type = SCM_RIGHTS;
        c->cmsg_len = CMSG_LEN(sizeof(int));
        memcpy(CMSG_DATA(c), &fd, sizeof fd);
    }
    ssize_t r;
    do
        r = sendmsg(kSock, &h, MSG_NOSIGNAL);
    while (r < 0 && errno == EINTR);
    return r == (ssize_t)n;
}

ssize_t recv_msg(void* m, size_t cap, int* fd)
{
    *fd = -1;
    iovec io{m, cap};
    msghdr h{};
    h.msg_iov = &io;
    h.msg_iovlen = 1;
    alignas(cmsghdr) char ctl[CMSG_SPACE(sizeof(int) * 2)];
    h.msg_control = ctl;
    h.msg_controllen = sizeof ctl;
    ssize_t n;
    do
        n = recvmsg(kSock, &h, MSG_CMSG_CLOEXEC);
    while (n < 0 && errno == EINTR);
    if (n < 0)
        return -1;
    int extra = 0;
    for (cmsghdr* c = CMSG_FIRSTHDR(&h); c; c = CMSG_NXTHDR(&h, c)) {
        if (c->cmsg_level != SOL_SOCKET || c->cmsg_type != SCM_RIGHTS)
            continue;
        size_t k = (c->cmsg_len - CMSG_LEN(0)) / sizeof(int);
        for (size_t i = 0; i < k; i++) {
            int f;
            memcpy(&f, CMSG_DATA(c) + i * sizeof(int), sizeof f);
            if (*fd < 0) {
                *fd = f;
            } else {
                close(f);
                extra++;
            }
        }
    }
    if (extra || (h.msg_flags & (MSG_CTRUNC | MSG_TRUNC)))
        return -2;
    return n;
}

[[noreturn]] void init_fail(uint32_t err, const char* fmt, ...)
{
    gp::Hello h;
    h.err = err;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(h.why, sizeof h.why, fmt, ap);
    va_end(ap);
    say("init failed: %s", h.why);
    send_msg(&h, sizeof h);
    _exit(1);
}

[[noreturn]] void bad(const char* what, uint32_t type, ssize_t n)
{
    say("bad message type %u size %zd: %s", type, n, what);
    _exit(3);
}

struct Prog {
    GLuint id = 0;
    GLint p = -1, m = -1, col = -1, k = -1, a = -1, s = -1;
};

struct Buf {
    gp::Role role = gp::Role::Layer;
    uint32_t w = 0, h = 0, fourcc = 0;
    void* img = nullptr;
    GLuint tex = 0, fbo = 0;
};

struct Gpu {
    Egl egl{};
    Gl gl{};
    EGLDisplay dpy = nullptr;
    EGLContext ctx = nullptr;
    Prog fill, tex;
    bool fence = false;
    std::map<uint32_t, Buf> bufs;
};

GLuint compile(Gl& gl, GLenum type, const char* src)
{
    GLuint s = gl.CreateShader(type);
    gl.ShaderSource(s, 1, &src, nullptr);
    gl.CompileShader(s);
    GLint ok = 0;
    gl.GetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[256] = {};
        gl.GetShaderInfoLog(s, sizeof log, nullptr, log);
        init_fail(gp::kErrGl, "shader: %s", log);
    }
    return s;
}

Prog make_prog(Gl& gl, const char* fs)
{
    Prog p;
    p.id = gl.CreateProgram();
    gl.AttachShader(p.id, compile(gl, GL_VERTEX_SHADER, kVs));
    gl.AttachShader(p.id, compile(gl, GL_FRAGMENT_SHADER, fs));
    gl.LinkProgram(p.id);
    GLint ok = 0;
    gl.GetProgramiv(p.id, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[256] = {};
        gl.GetProgramInfoLog(p.id, sizeof log, nullptr, log);
        init_fail(gp::kErrGl, "link: %s", log);
    }
    p.p = gl.GetAttribLocation(p.id, "p");
    p.m = gl.GetUniformLocation(p.id, "m");
    p.col = gl.GetUniformLocation(p.id, "col");
    p.k = gl.GetUniformLocation(p.id, "k");
    p.a = gl.GetUniformLocation(p.id, "a");
    p.s = gl.GetUniformLocation(p.id, "s");
    if (p.p < 0 || p.m < 0 || p.k < 0)
        init_fail(gp::kErrGl, "program locations");
    return p;
}

void use(Gpu& g, const Prog& p)
{
    g.gl.UseProgram(p.id);
    g.gl.VertexAttribPointer((GLuint)p.p, 2, GL_FLOAT, 0, 0, kQuad);
    g.gl.EnableVertexAttribArray((GLuint)p.p);
}

void blend(Gpu& g, bool on)
{
    if (on)
        g.gl.Enable(GL_BLEND);
    else
        g.gl.Disable(GL_BLEND);
}

void draw_fill(Gpu& g, const GlDraw& d)
{
    float s = d.alpha / (float)fd::kGlAlphaOne;
    float a = (d.color >> 24) / 255.0f * s;
    bool on = a < 1;
    use(g, g.fill);
    g.gl.UniformMatrix4fv(g.fill.m, 1, 0, d.m);
    g.gl.Uniform4f(g.fill.col, (d.color >> 16 & 0xFF) / 255.0f * s, (d.color >> 8 & 0xFF) / 255.0f * s,
                   (d.color & 0xFF) / 255.0f * s, a);
    g.gl.Uniform1f(g.fill.k, on ? 1 : 0);
    blend(g, on);
    g.gl.DrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

void draw_quad(Gpu& g, const GlDraw& d)
{
    const Buf& b = g.bufs[d.src];
    bool on = d.alpha < fd::kGlAlphaOne || b.fourcc != DRM_FORMAT_XRGB8888;
    GLint f = d.filter == GlFilter::Linear ? GL_LINEAR : GL_NEAREST;
    use(g, g.tex);
    g.gl.BindTexture(GL_TEXTURE_2D, b.tex);
    g.gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, f);
    g.gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, f);
    g.gl.UniformMatrix4fv(g.tex.m, 1, 0, d.m);
    g.gl.Uniform1f(g.tex.a, d.alpha / (float)fd::kGlAlphaOne);
    g.gl.Uniform1f(g.tex.k, on ? 1 : 0);
    blend(g, on);
    g.gl.DrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

int finish(Gpu& g)
{
    if (!g.fence) {
        g.gl.Finish();
        return -1;
    }
    const EGLint attr[] = {EGL_SYNC_NATIVE_FENCE_FD_ANDROID, EGL_NO_NATIVE_FENCE_FD_ANDROID, EGL_NONE};
    void* sync = g.egl.CreateSyncKHR(g.dpy, EGL_SYNC_NATIVE_FENCE_ANDROID, attr);
    g.gl.Flush();
    if (!sync)
        return -1;
    int f = g.egl.DupNativeFenceFDANDROID(g.dpy, sync);
    g.egl.DestroySyncKHR(g.dpy, sync);
    return f;
}

GLuint own_texture(Gl& gl, const uint32_t* px, int n)
{
    GLuint t;
    gl.GenTextures(1, &t);
    gl.BindTexture(GL_TEXTURE_2D, t);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    gl.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, n, n, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
    return t;
}

void warm(Gpu& g)
{
    const int n = 16;
    uint32_t px[n * n];
    for (int i = 0; i < n * n; i++)
        px[i] = 0x80402010u + (uint32_t)i;
    GLuint src = own_texture(g.gl, px, n), dst = own_texture(g.gl, px, n), fbo;
    g.gl.GenFramebuffers(1, &fbo);
    g.gl.BindFramebuffer(GL_FRAMEBUFFER, fbo);
    g.gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, dst, 0);
    if (g.gl.CheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
        init_fail(gp::kErrWarm, "warm up fbo incomplete");
    g.gl.Viewport(0, 0, n, n);
    g.gl.ClearColor(0, 0, 0, 0);
    g.gl.Clear(GL_COLOR_BUFFER_BIT);
    GlDraw d;
    fd::gl_rect(d.m, 2, 2, 8, 8, n, n);
    d.color = 0x80FF0000;
    draw_fill(g, d);
    Buf b;
    b.tex = src;
    b.fourcc = DRM_FORMAT_ARGB8888;
    g.bufs[0] = b;
    d.op = GlOp::Quad;
    d.alpha = 128;
    d.filter = GlFilter::Linear;
    draw_quad(g, d);
    g.bufs.erase(0);
    int f = finish(g);
    if (g.fence && f < 0) {
        say("native fence failed in warm up, frames end in glFinish");
        g.fence = false;
        g.gl.Finish();
    } else if (f >= 0) {
        pollfd p = {f, POLLIN, 0};
        int r = poll(&p, 1, kWarmFenceMs);
        close(f);
        if (r != 1)
            init_fail(gp::kErrWarm, "warm up fence not signaled in %d ms", kWarmFenceMs);
    }
    GLenum e = g.gl.GetError();
    if (e)
        init_fail(gp::kErrWarm, "warm up gl error 0x%x", e);
    g.gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
    if (g.gl.DeleteFramebuffers)
        g.gl.DeleteFramebuffers(1, &fbo);
    GLuint ts[] = {src, dst};
    g.gl.DeleteTextures(2, ts);
}

bool has(const char* list, const char* name)
{
    size_t n = strlen(name);
    for (const char* p = list ? strstr(list, name) : nullptr; p; p = strstr(p + 1, name))
        if ((p == list || p[-1] == ' ') && (p[n] == ' ' || p[n] == 0))
            return true;
    return false;
}

void up(Gpu& g)
{
    const char* dir = getenv("FUNEOS_GL_LIBS");
    if (!dir || !*dir)
        dir = "/vendor/lib64";
    const char* libs[] = {"libGAL.so", "libVSC.so", "libGLSLC.so", "egl/libGLESv2_VIVANTE.so", "libdrm_vivante.so",
                          "egl/libEGL_VIVANTE.so"};
    for (const char* l : libs) {
        char path[256];
        snprintf(path, sizeof path, "%s/%s", dir, l);
        if (!bgal::open_lib(path))
            init_fail(gp::kErrLibs, "%s: %s", l, bgal::last_error());
    }
    bgal::thread_init();
    if (!bind_api(g.egl, g.gl) || !g.gl.BlendFuncSeparate || !g.gl.Uniform1f || !g.gl.Uniform4f || !g.gl.Flush ||
        !g.gl.DeleteTextures)
        init_fail(gp::kErrLibs, "missing entry points");
    g.dpy = g.egl.GetDisplay(nullptr);
    EGLint major = 0, minor = 0;
    if (!g.dpy || !g.egl.Initialize(g.dpy, &major, &minor))
        init_fail(gp::kErrEgl, "eglInitialize 0x%x %s", g.egl.GetError(), bgal::last_error());
    const char* ext = g.egl.QueryString(g.dpy, EGL_EXTENSIONS);
    if (!has(ext, "EGL_EXT_image_dma_buf_import") || !has(ext, "EGL_KHR_surfaceless_context"))
        init_fail(gp::kErrEgl, "no dma_buf_import or surfaceless_context");
    g.fence = has(ext, "EGL_ANDROID_native_fence_sync") && has(ext, "EGL_KHR_fence_sync") && g.egl.CreateSyncKHR &&
              g.egl.DestroySyncKHR && g.egl.DupNativeFenceFDANDROID;
    const EGLint cfg_attr[] = {EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
                               EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_NONE};
    EGLConfig cfg = nullptr;
    EGLint ncfg = 0;
    if (!g.egl.ChooseConfig(g.dpy, cfg_attr, &cfg, 1, &ncfg) || ncfg < 1)
        init_fail(gp::kErrEgl, "eglChooseConfig 0x%x", g.egl.GetError());
    const EGLint ctx_attr[] = {EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE};
    g.ctx = g.egl.CreateContext(g.dpy, cfg, nullptr, ctx_attr);
    if (!g.ctx || !g.egl.MakeCurrent(g.dpy, nullptr, nullptr, g.ctx))
        init_fail(gp::kErrEgl, "surfaceless context 0x%x", g.egl.GetError());
    const char* ver = (const char*)g.gl.GetString(GL_VERSION);
    if (!ver || !strstr(ver, kVersion))
        init_fail(gp::kErrEgl, "GL_VERSION %s", ver ? ver : "(null)");
    g.fill = make_prog(g.gl, kFsFill);
    g.tex = make_prog(g.gl, kFsTex);
    if (g.fill.col < 0 || g.tex.a < 0 || g.tex.s < 0)
        init_fail(gp::kErrGl, "program locations");
    g.gl.UseProgram(g.tex.id);
    g.gl.Uniform1i(g.tex.s, 0);
    g.gl.ActiveTexture(GL_TEXTURE0);
    g.gl.BlendFuncSeparate(GL_ONE, GL_ONE_MINUS_SRC_ALPHA, GL_ZERO, GL_ZERO);
    warm(g);
}

void drop(Gpu& g, Buf& b)
{
    if (b.fbo && g.gl.DeleteFramebuffers)
        g.gl.DeleteFramebuffers(1, &b.fbo);
    if (b.tex)
        g.gl.DeleteTextures(1, &b.tex);
    if (b.img)
        g.egl.DestroyImageKHR(g.dpy, b.img);
    b = Buf{};
}

void on_import(Gpu& g, const gp::Import& m, int fd)
{
    if (fd < 0 || m.id == 0 || g.bufs.count(m.id) || (m.role != gp::Role::Target && m.role != gp::Role::Layer) ||
        !m.w || !m.h || !m.pitch)
        bad("import", m.type, sizeof m);
    Buf b;
    b.role = m.role;
    b.w = m.w;
    b.h = m.h;
    b.fourcc = m.fourcc;
    const EGLint attr[] = {EGL_WIDTH, (EGLint)m.w, EGL_HEIGHT, (EGLint)m.h, EGL_LINUX_DRM_FOURCC_EXT,
                           (EGLint)gp::egl_fourcc(m.role, m.fourcc),
                           EGL_DMA_BUF_PLANE0_FD_EXT, fd, EGL_DMA_BUF_PLANE0_OFFSET_EXT, 0,
                           EGL_DMA_BUF_PLANE0_PITCH_EXT, (EGLint)m.pitch, EGL_NONE};
    b.img = g.egl.CreateImageKHR(g.dpy, nullptr, EGL_LINUX_DMA_BUF_EXT, nullptr, attr);
    close(fd);
    bool ok = b.img != nullptr;
    if (ok) {
        g.gl.GenTextures(1, &b.tex);
        g.gl.BindTexture(GL_TEXTURE_2D, b.tex);
        g.gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        g.gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        g.gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        g.gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        drain(g.gl);
        g.gl.EGLImageTargetTexture2DOES(GL_TEXTURE_2D, b.img);
        ok = g.gl.GetError() == 0;
    }
    if (ok && b.role == gp::Role::Target) {
        g.gl.GenFramebuffers(1, &b.fbo);
        g.gl.BindFramebuffer(GL_FRAMEBUFFER, b.fbo);
        g.gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, b.tex, 0);
        ok = g.gl.CheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
        g.gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
    }
    if (!ok) {
        say("import %u %ux%u pitch %u fourcc 0x%x failed egl 0x%x", m.id, m.w, m.h, m.pitch, m.fourcc,
            g.egl.GetError());
        drop(g, b);
    } else {
        g.bufs[m.id] = b;
    }
    gp::Ack a;
    a.type = gp::kImported;
    a.id = m.id;
    a.ok = ok;
    if (!send_msg(&a, sizeof a))
        _exit(4);
}

void on_forget(Gpu& g, const gp::Forget& m)
{
    auto it = g.bufs.find(m.id);
    if (it == g.bufs.end())
        bad("forget of an unknown id", m.type, sizeof m);
    drop(g, it->second);
    g.bufs.erase(it);
    gp::Ack a;
    a.type = gp::kForgotten;
    a.id = m.id;
    a.ok = 1;
    if (!send_msg(&a, sizeof a))
        _exit(4);
}

using CreateSignal = int (*)(void*, int, void**);
using WaitSignal = int (*)(void*, void*, uint32_t);

[[noreturn]] void sim_hang()
{
    auto create = (CreateSignal)bgal::sym("gcoOS_CreateSignal");
    auto wait = (WaitSignal)bgal::sym("gcoOS_WaitSignal");
    void* sig = nullptr;
    if (create && wait && create(nullptr, 0, &sig) == 0 && sig) {
        say("gpusim: waiting in galcore on a signal nobody sets");
        int r = wait(nullptr, sig, 0xFFFFFFFFu);
        say("gpusim: gcoOS_WaitSignal returned %d, waiting in poll", r);
    } else {
        say("gpusim: no gcoOS signal exports, waiting in poll");
    }
    for (;;)
        poll(nullptr, 0, -1);
}

void on_frame(Gpu& g, const gp::Frame& f, size_t n)
{
    static uint64_t frames = 0;
    static const uint64_t sim = getenv("FUNEOS_GL_SIM") ? strtoull(getenv("FUNEOS_GL_SIM"), nullptr, 10) : 0;
    static const bool sim_fence = getenv("FUNEOS_GL_SIM_FENCE") != nullptr;
    if (sim && ++frames == sim) {
        if (sim_fence) {
            gp::Done d;
            d.seq = f.seq;
            d.flags = gp::kDoneFence;
            int never = eventfd(0, EFD_CLOEXEC);
            say("gpusim: DONE for frame %u with a fence that never signals", f.seq);
            send_msg(&d, sizeof d, never);
        }
        sim_hang();
    }
    auto role_of = [&](uint32_t id) {
        auto it = g.bufs.find(id);
        return it == g.bufs.end() ? gp::Role{} : it->second.role;
    };
    if (!gp::frame_ok(f, n, role_of))
        bad("frame", f.type, (ssize_t)n);
    const fd::GlFrameCmd& c = f.cmd;
    std::set<uint32_t> fresh;
    for (uint32_t i = 0; i < c.count; i++)
        if (c.draws[i].op == GlOp::Quad && fresh.insert(c.draws[i].src).second) {
            const Buf& b = g.bufs[c.draws[i].src];
            g.gl.BindTexture(GL_TEXTURE_2D, b.tex);
            g.gl.EGLImageTargetTexture2DOES(GL_TEXTURE_2D, b.img);
        }
    const Buf& t = g.bufs[c.target];
    g.gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
    g.gl.BindFramebuffer(GL_FRAMEBUFFER, t.fbo);
    g.gl.Viewport(0, 0, (GLsizei)t.w, (GLsizei)t.h);
    g.gl.ClearColor((c.ground >> 16 & 0xFF) / 255.0f, (c.ground >> 8 & 0xFF) / 255.0f, (c.ground & 0xFF) / 255.0f, 0);
    g.gl.Clear(GL_COLOR_BUFFER_BIT);
    for (uint32_t i = 0; i < c.count; i++) {
        if (c.draws[i].op == GlOp::Fill)
            draw_fill(g, c.draws[i]);
        else
            draw_quad(g, c.draws[i]);
    }
    int fence = finish(g);
    gp::Done d;
    d.seq = f.seq;
    d.err = g.gl.GetError();
    if (g.fence && fence < 0 && !d.err)
        d.err = gp::kErrFence;
    d.flags = fence >= 0 ? gp::kDoneFence : 0;
    bool sent = send_msg(&d, sizeof d, fence);
    if (fence >= 0)
        close(fence);
    if (!sent)
        _exit(4);
}

}

int main()
{
    sigset_t all;
    sigfillset(&all);
    sigprocmask(SIG_BLOCK, &all, nullptr);
    prctl(PR_SET_PDEATHSIG, SIGKILL);
    const char* pp = getenv("FUNEOS_GL_PPID");
    if (!pp || getppid() != (pid_t)atoi(pp)) {
        say("parent %d gone", pp ? atoi(pp) : -1);
        _exit(2);
    }
    struct stat st;
    if (fstat(kSock, &st) != 0 || !S_ISSOCK(st.st_mode)) {
        say("fd %d is not the socket", kSock);
        _exit(2);
    }
    const char* root = getenv("FUNEOS_GL_ROOT");
    if ((getuid() == 0 || geteuid() == 0) && !(root && strcmp(root, "1") == 0))
        init_fail(gp::kErrSetup, "running as root");
    long off = 0;
    if (!bgal::tls_guard_ok(&off))
        init_fail(gp::kErrSetup, "tls guard offset %ld", off);
    if (access("/dev/galcore", R_OK | W_OK) != 0)
        init_fail(gp::kErrGalcore, "/dev/galcore: %s", strerror(errno));
    static Gpu g;
    up(g);
    gp::Hello h;
    h.caps = gp::kCapSurfaceless | (g.fence ? gp::kCapFence : 0);
    if (!send_msg(&h, sizeof h))
        _exit(4);
    alignas(8) static unsigned char buf[gp::kMsgMax];
    for (;;) {
        int fd = -1;
        ssize_t n = recv_msg(buf, sizeof buf, &fd);
        if (n == 0)
            _exit(0);
        uint32_t type = 0;
        if (n >= (ssize_t)sizeof type)
            memcpy(&type, buf, sizeof type);
        if (n < 0) {
            if (fd >= 0)
                close(fd);
            bad(n == -2 ? "extra or truncated fds" : strerror(errno), type, n);
        }
        if (type == gp::kImport && n == (ssize_t)sizeof(gp::Import)) {
            on_import(g, *(const gp::Import*)buf, fd);
            continue;
        }
        if (fd >= 0) {
            close(fd);
            bad("fd on a message that takes none", type, n);
        }
        if (type == gp::kForget && n == (ssize_t)sizeof(gp::Forget))
            on_forget(g, *(const gp::Forget*)buf);
        else if (type == gp::kFrame && n >= (ssize_t)gp::kFrameHead)
            on_frame(g, *(const gp::Frame*)buf, (size_t)n);
        else if (type == gp::kQuit && n == (ssize_t)sizeof(gp::Quit))
            _exit(0);
        else
            bad("unknown", type, n);
    }
}
