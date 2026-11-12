#include "../core/crash.h"
#include "../gfx/glproto.h"
#include "glcommon.h"

#include <algorithm>
#include <cerrno>
#include <cmath>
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
                  "uniform vec4 st0;\n"
                  "uniform vec4 st1;\n"
                  "varying highp vec2 v0;\n"
                  "varying highp vec2 v1;\n"
                  "void main() { gl_Position = m * vec4(p, 0.0, 1.0);\n"
                  "  v0 = st0.xy + p * st0.zw; v1 = st1.xy + p * st1.zw; }\n";

const char* kFsFill = "precision mediump float;\n"
                      "uniform vec4 col;\n"
                      "uniform float k;\n"
                      "void main() { gl_FragColor = vec4(col.rgb, col.a * k); }\n";

const char* kFsTex = "precision highp float;\n"
                     "uniform sampler2D s0;\n"
                     "uniform float a;\n"
                     "uniform float k;\n"
                     "uniform vec4 c0;\n"
                     "varying highp vec2 v0;\n"
                     "void main() { vec4 c = texture2D(s0, clamp(v0, c0.xy, c0.zw)) * a;\n"
                     "  gl_FragColor = vec4(c.rgb, c.a * k); }\n";

const char* kFsStrip = "precision highp float;\n"
                       "uniform sampler2D s0;\n"
                       "uniform float a;\n"
                       "uniform float k;\n"
                       "varying highp vec2 v0;\n"
                       "void main() { vec4 c = texture2D(s0, v0) * a;\n"
                       "  gl_FragColor = vec4(c.rgb, c.a * k); }\n";

const char* kFsCover = "precision highp float;\n"
                       "uniform sampler2D s0;\n"
                       "uniform vec4 col;\n"
                       "uniform float a;\n"
                       "uniform float k;\n"
                       "uniform vec4 c0;\n"
                       "varying highp vec2 v0;\n"
                       "uniform vec4 sel;\n"
                       "void main() { float c = dot(texture2D(s0, clamp(v0, c0.xy, c0.zw)), sel) * a;\n"
                       "  gl_FragColor = vec4(col.rgb * c, c * k); }\n";

const char* kFsScrim = "precision highp float;\n"
                       "uniform sampler2D s0;\n"
                       "uniform vec4 col;\n"
                       "uniform float a;\n"
                       "uniform float k;\n"
                       "uniform vec4 c0;\n"
                       "varying highp vec2 v0;\n"
                       "void main() { vec4 t = texture2D(s0, clamp(v0, c0.xy, c0.zw));\n"
                       "  vec4 c = vec4(t.rgb * (1.0 - col.a) + col.rgb * col.a * t.a, t.a) * a;\n"
                       "  gl_FragColor = vec4(c.rgb, c.a * k); }\n";

const char* kFsStripMix = "precision highp float;\n"
                          "uniform sampler2D s0;\n"
                          "uniform sampler2D s1;\n"
                          "uniform float a;\n"
                          "uniform float k;\n"
                          "uniform vec4 c0;\n"
                          "uniform vec4 c1;\n"
                          "varying highp vec2 v0;\n"
                          "varying highp vec2 v1;\n"
                          "void main() { vec4 t = texture2D(s0, clamp(v0, c0.xy, c0.zw));\n"
                          "  vec4 u = texture2D(s1, clamp(v1, c1.xy, c1.zw));\n"
                          "  vec4 c = (u + t * (1.0 - u.a)) * a; gl_FragColor = vec4(c.rgb, c.a * k); }\n";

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
    GLint p = -1, m = -1, col = -1, k = -1, a = -1, s0 = -1, s1 = -1, st0 = -1, st1 = -1, c0 = -1, c1 = -1, sel = -1;
};

struct Buf {
    gp::Role role = gp::Role::Layer;
    uint32_t w = 0, h = 0, fourcc = 0;
    void* img = nullptr;
    GLuint tex = 0, fbo = 0;
    GLint filter = GL_NEAREST;
};

struct Gpu {
    Egl egl{};
    Gl gl{};
    EGLDisplay dpy = nullptr;
    EGLContext ctx = nullptr;
    Prog fill, tex, strip, cover, scrim, mix;
    bool fence = false, strip_on = true, snap_on = true;
    float lin_off = fd::kGlLinOff, tie = 0, vw = 0, vh = 0;
    std::map<uint32_t, Buf> bufs;
    GLuint prog = 0, unit_tex[fd::kGlSrcs] = {};
    int blend_on = -1, unit = -1, group = -1;
    fd::GlRect scissor{-1, -1, -1, -1};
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
    p.s0 = gl.GetUniformLocation(p.id, "s0");
    p.s1 = gl.GetUniformLocation(p.id, "s1");
    p.st0 = gl.GetUniformLocation(p.id, "st0");
    p.st1 = gl.GetUniformLocation(p.id, "st1");
    p.c0 = gl.GetUniformLocation(p.id, "c0");
    p.c1 = gl.GetUniformLocation(p.id, "c1");
    p.sel = gl.GetUniformLocation(p.id, "sel");
    if (p.p < 0 || p.m < 0 || p.k < 0)
        init_fail(gp::kErrGl, "program locations");
    gl.UseProgram(p.id);
    if (p.s0 >= 0)
        gl.Uniform1i(p.s0, 0);
    if (p.s1 >= 0)
        gl.Uniform1i(p.s1, 1);
    return p;
}

void use(Gpu& g, const Prog& p)
{
    if (g.prog == p.id)
        return;
    g.prog = p.id;
    g.gl.UseProgram(p.id);
    g.gl.VertexAttribPointer((GLuint)p.p, 2, GL_FLOAT, 0, 0, kQuad);
    g.gl.EnableVertexAttribArray((GLuint)p.p);
}

void blend(Gpu& g, bool on)
{
    if (g.blend_on == (int)on)
        return;
    g.blend_on = on;
    if (on)
        g.gl.Enable(GL_BLEND);
    else
        g.gl.Disable(GL_BLEND);
}

void target_kind(Gpu& g, bool group)
{
    if (g.group == (int)group)
        return;
    g.group = group;
    if (group)
        g.gl.BlendFuncSeparate(GL_ONE, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    else
        g.gl.BlendFuncSeparate(GL_ONE, GL_ONE_MINUS_SRC_ALPHA, GL_ZERO, GL_ZERO);
}

void scissor(Gpu& g, const fd::GlRect& r)
{
    if (g.scissor.x0 == r.x0 && g.scissor.y0 == r.y0 && g.scissor.x1 == r.x1 && g.scissor.y1 == r.y1)
        return;
    g.scissor = r;
    g.gl.Scissor(r.x0, r.y0, r.x1 - r.x0, r.y1 - r.y0);
}

void bind_unit(Gpu& g, int unit, Buf& b, GLint filter)
{
    if (g.unit != unit) {
        g.unit = unit;
        g.gl.ActiveTexture(GL_TEXTURE0 + unit);
    }
    if (g.unit_tex[unit] != b.tex) {
        g.unit_tex[unit] = b.tex;
        g.gl.BindTexture(GL_TEXTURE_2D, b.tex);
    }
    if (b.filter != filter) {
        b.filter = filter;
        g.gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
        g.gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
    }
}

void sub_rect(Gpu& g, GLint loc, const Buf& b, const fd::GlRect& r)
{
    if (loc >= 0)
        g.gl.Uniform4f(loc, r.x0 / (float)b.w, r.y0 / (float)b.h, (r.x1 - r.x0) / (float)b.w,
                       (r.y1 - r.y0) / (float)b.h);
}

void tap_rect(Gpu& g, GLint loc, const Buf& b, const fd::GlRect& r, bool linear)
{
    float e = linear ? 0.5f : 0.0f;
    if (loc >= 0)
        g.gl.Uniform4f(loc, (r.x0 + e) / (float)b.w, (r.y0 + e) / (float)b.h, (r.x1 - e) / (float)b.w,
                       (r.y1 - e) / (float)b.h);
}

const Prog& prog_of(Gpu& g, const GlDraw& d)
{
    switch (d.op) {
    case GlOp::Fill:
        return g.fill;
    case GlOp::ScrimMix:
        return g.scrim;
    case GlOp::StripMix:
        return g.mix;
    case GlOp::Strip:
        if (g.strip_on && d.filter == GlFilter::Nearest && d.fmt == fd::GlFmt::Opaque)
            return g.strip;
        return g.tex;
    default:
        return fd::gl_lane(d.fmt) >= 0 ? g.cover : g.tex;
    }
}

bool blend_of(const GlDraw& d)
{
    if (d.blend == fd::GlBlend::Copy)
        return false;
    if (d.op == GlOp::Fill)
        return (d.color >> 24) * d.alpha < 255 * fd::kGlAlphaOne;
    return d.alpha < fd::kGlAlphaOne || d.fmt != fd::GlFmt::Opaque || d.op == GlOp::StripMix;
}

float grid(float v) { return std::ceil(v * 16.0f - 0.5f) / 16.0f; }

bool aligned(const float* m)
{
    return m[1] == 0 && m[4] == 0 && m[3] == 0 && m[7] == 0 && m[15] == 1 && m[0] != 0 && m[5] != 0;
}

void draw(Gpu& g, const GlDraw& d)
{
    const Prog& p = prog_of(g, d);
    bool on = blend_of(d);
    float a = d.alpha / (float)fd::kGlAlphaOne;
    use(g, p);
    float m[16];
    std::copy(d.m, d.m + 16, m);
    float lo[2] = {0, 0}, span[2] = {1, 1};
    bool snap = g.snap_on && d.op != GlOp::Fill && &p != &g.strip && aligned(d.m) && g.vw > 0 && g.vh > 0;
    if (snap) {
        for (int ax = 0; ax < 2; ax++) {
            float size = ax ? g.vh : g.vw, sc = d.m[ax ? 5 : 0], at = d.m[ax ? 13 : 12];
            float e0 = (at + 1) * size / 2, e1 = (at + sc + 1) * size / 2;
            float s0 = grid(e0), s1 = grid(e1);
            lo[ax] = (s0 - e0) / (e1 - e0);
            span[ax] = (s1 - s0) / (e1 - e0);
            m[ax ? 5 : 0] = 2 * (s1 - s0) / size;
            m[ax ? 13 : 12] = 2 * s0 / size - 1;
        }
    }
    g.gl.UniformMatrix4fv(p.m, 1, 0, m);
    g.gl.Uniform1f(p.k, on || g.group == 1 ? 1 : 0);
    if (p.a >= 0)
        g.gl.Uniform1f(p.a, a);
    float ca = (d.color >> 24) / 255.0f;
    float r = (d.color >> 16 & 0xFF) / 255.0f, gr = (d.color >> 8 & 0xFF) / 255.0f, bl = (d.color & 0xFF) / 255.0f;
    if (d.op == GlOp::Fill)
        g.gl.Uniform4f(p.col, r * ca * a, gr * ca * a, bl * ca * a, ca * a);
    else if (p.col >= 0)
        g.gl.Uniform4f(p.col, r, gr, bl, ca);
    if (p.sel >= 0) {
        int lane = fd::gl_lane(d.fmt);
        g.gl.Uniform4f(p.sel, lane == 0, lane == 1, lane == 2, lane == 3);
    }
    GLint f = d.filter == GlFilter::Linear ? GL_LINEAR : GL_NEAREST;
    for (int k = 0; k < fd::gl_srcs(d.op); k++) {
        Buf& b = g.bufs[d.src[k]];
        bind_unit(g, k, b, f);
        GLint st = k ? p.st1 : p.st0;
        const fd::GlRect& sr = d.sub[k];
        if (!snap) {
            sub_rect(g, st, b, sr);
        } else if (st >= 0) {
            float bias = g.tie + (d.filter == GlFilter::Linear ? g.lin_off : 0.0f);
            float w = (float)(sr.x1 - sr.x0), h = (float)(sr.y1 - sr.y0);
            g.gl.Uniform4f(st, (sr.x0 + lo[0] * w + bias) / (float)b.w, (sr.y0 + lo[1] * h + bias) / (float)b.h,
                           span[0] * w / (float)b.w, span[1] * h / (float)b.h);
        }
        tap_rect(g, k ? p.c1 : p.c0, b, fd::gl_tap(d, k), d.filter == GlFilter::Linear || snap);
    }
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
    g.unit_tex[0] = src;
    g.unit = 0;
    g.gl.GenFramebuffers(1, &fbo);
    g.gl.BindFramebuffer(GL_FRAMEBUFFER, fbo);
    g.gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, dst, 0);
    if (g.gl.CheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
        init_fail(gp::kErrWarm, "warm up fbo incomplete");
    g.gl.Viewport(0, 0, n, n);
    g.vw = g.vh = (float)n;
    scissor(g, fd::GlRect{0, 0, n, n});
    g.gl.ClearColor(0, 0, 0, 0);
    g.gl.Clear(GL_COLOR_BUFFER_BIT);
    Buf b;
    b.tex = src;
    b.w = b.h = n;
    b.fourcc = DRM_FORMAT_ARGB8888;
    g.bufs[0] = b;
    GlDraw d;
    fd::gl_rect(d.m, 2, 2, 8, 8, n, n);
    d.color = 0x80FF0000;
    d.clip = fd::GlRect{0, 0, n, n};
    draw(g, d);
    d.op = GlOp::Strip;
    d.fmt = fd::GlFmt::Opaque;
    d.sub[0] = fd::GlRect{1, 1, 2, n - 1};
    draw(g, d);
    d.alpha = 128;
    d.filter = GlFilter::Linear;
    d.sub[0] = d.sub[1] = fd::GlRect{0, 0, n, n};
    for (GlOp op : {GlOp::Quad, GlOp::ScrimMix, GlOp::StripMix})
        for (fd::GlFmt fmt : {fd::GlFmt::Premul, fd::GlFmt::Cover}) {
            d.op = op;
            d.fmt = fmt;
            draw(g, d);
        }
    d.op = GlOp::Quad;
    for (fd::GlFmt fmt : {fd::GlFmt::CoverR, fd::GlFmt::CoverG, fd::GlFmt::CoverB}) {
        d.fmt = fmt;
        draw(g, d);
    }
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
    for (int k = 0; k < fd::kGlSrcs; k++)
        g.unit_tex[k] = 0;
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
        !g.gl.DeleteTextures || !g.gl.Scissor)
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
    g.strip = make_prog(g.gl, kFsStrip);
    g.cover = make_prog(g.gl, kFsCover);
    g.scrim = make_prog(g.gl, kFsScrim);
    g.mix = make_prog(g.gl, kFsStripMix);
    g.snap_on = !(getenv("FUNEOS_GL_SNAP") && !strcmp(getenv("FUNEOS_GL_SNAP"), "0"));
    if (!g.snap_on)
        say("FUNEOS_GL_SNAP=0 set, quads draw at their own edges with no texel correction");
    if (const char* lo = getenv("FUNEOS_GL_LINOFF")) {
        g.lin_off = (float)atoi(lo) / 4096.0f;
        say("FUNEOS_GL_LINOFF %d/4096 texel", atoi(lo));
    }
    if (const char* t = getenv("FUNEOS_GL_TIE")) {
        g.tie = (float)atoi(t) / 4096.0f;
        say("FUNEOS_GL_TIE %d/4096 texel", atoi(t));
    }
    g.strip_on = !getenv("FUNEOS_GL_STRIPCLAMP");
    if (!g.strip_on)
        say("FUNEOS_GL_STRIPCLAMP set, strips draw through the clamped texture program");
    for (const Prog* p : {&g.tex, &g.strip, &g.cover, &g.scrim, &g.mix})
        if (p->a < 0 || p->s0 < 0 || p->st0 < 0)
            init_fail(gp::kErrGl, "program locations");
    if (g.fill.col < 0 || g.cover.col < 0 || g.cover.sel < 0 || g.scrim.col < 0 || g.mix.s1 < 0 || g.mix.st1 < 0)
        init_fail(gp::kErrGl, "program locations");
    g.gl.UseProgram(0);
    g.gl.ActiveTexture(GL_TEXTURE0);
    target_kind(g, false);
    g.gl.Enable(GL_SCISSOR_TEST);
    warm(g);
}

void drop(Gpu& g, Buf& b)
{
    if (b.fbo && g.gl.DeleteFramebuffers)
        g.gl.DeleteFramebuffers(1, &b.fbo);
    if (b.tex) {
        for (GLuint& t : g.unit_tex)
            if (t == b.tex)
                t = 0;
        g.gl.DeleteTextures(1, &b.tex);
    }
    if (b.img)
        g.egl.DestroyImageKHR(g.dpy, b.img);
    b = Buf{};
}

void on_import(Gpu& g, const gp::Import& m, int fd)
{
    if (fd < 0 || m.id == 0 || g.bufs.count(m.id) ||
        (m.role != gp::Role::Target && m.role != gp::Role::Layer && m.role != gp::Role::Group) || !m.w || !m.h ||
        !m.pitch)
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
        if (g.unit >= 0 && g.unit < fd::kGlSrcs)
            g.unit_tex[g.unit] = b.tex;
        g.gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        g.gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        g.gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        g.gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        drain(g.gl);
        g.gl.EGLImageTargetTexture2DOES(GL_TEXTURE_2D, b.img);
        ok = g.gl.GetError() == 0;
    }
    if (ok && b.role != gp::Role::Layer) {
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
    auto info_of = [&](uint32_t id) {
        auto it = g.bufs.find(id);
        return it == g.bufs.end() ? gp::BufInfo{} : gp::BufInfo{it->second.role, it->second.w, it->second.h};
    };
    if (!gp::frame_ok(f, n, info_of))
        bad("frame", f.type, (ssize_t)n);
    const fd::GlFrameCmd& c = f.cmd;
    std::set<uint32_t> fresh;
    gp::rebinds(c, [&](uint32_t id) { fresh.insert(id); });
    for (uint32_t id : fresh) {
        Buf& b = g.bufs[id];
        bind_unit(g, 0, b, b.filter);
        g.gl.EGLImageTargetTexture2DOES(GL_TEXTURE_2D, b.img);
    }
    const Buf& t = g.bufs[c.target];
    target_kind(g, t.role == gp::Role::Group);
    g.gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
    g.gl.BindFramebuffer(GL_FRAMEBUFFER, t.fbo);
    g.gl.Viewport(0, 0, (GLsizei)t.w, (GLsizei)t.h);
    g.vw = (float)t.w;
    g.vh = (float)t.h;
    scissor(g, c.damage);
    g.gl.ClearColor((c.ground >> 16 & 0xFF) / 255.0f, (c.ground >> 8 & 0xFF) / 255.0f, (c.ground & 0xFF) / 255.0f, 0);
    g.gl.Clear(GL_COLOR_BUFFER_BIT);
    for (uint32_t i = 0; i < c.count; i++) {
        const GlDraw& d = c.draws[i];
        fd::GlRect r{std::max(d.clip.x0, c.damage.x0), std::max(d.clip.y0, c.damage.y0),
                     std::min(d.clip.x1, c.damage.x1), std::min(d.clip.y1, c.damage.y1)};
        if (r.x0 >= r.x1 || r.y0 >= r.y1)
            continue;
        scissor(g, r);
        draw(g, d);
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
    fd::crash::fault_mask(&all);
    sigprocmask(SIG_SETMASK, &all, nullptr);
    fd::crash::install("funeos-gl", 2, getenv("FUNEOS_GL_VERSION"));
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
    if (const char* m = getenv("FUNEOS_GL_SIM_LATE")) {
        int f = open(m, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
        if (f >= 0) {
            close(f);
            say("gpusim: late start, no HELLO");
            for (;;)
                poll(nullptr, 0, -1);
        }
    }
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
