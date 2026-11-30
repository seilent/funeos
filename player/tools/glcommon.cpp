#include "glcommon.h"

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <drm/drm.h>
#include <drm/drm_mode.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <unistd.h>

#define B(api, pre, n) ok &= glc::bind(api.n, pre #n)
#define O(api, pre, n) glc::bind(api.n, pre #n)

namespace glc {

const char* kVs = "attribute vec4 p;\n"
                  "attribute vec2 t;\n"
                  "uniform mat4 m;\n"
                  "varying highp vec2 v;\n"
                  "void main() { gl_Position = m * p; v = t; }\n";

const char* kFs = "precision highp float;\n"
                  "uniform sampler2D s;\n"
                  "varying highp vec2 v;\n"
                  "void main() { gl_FragColor = texture2D(s, v); }\n";

const char* kFsCol = "precision highp float;\n"
                     "uniform vec4 col;\n"
                     "void main() { gl_FragColor = col; }\n";

int64_t now_ns()
{
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}

void identity(float* m)
{
    memset(m, 0, 16 * sizeof(float));
    m[0] = m[5] = m[10] = m[15] = 1;
}

void drain(Gl& gl)
{
    for (int i = 0; i < 16 && gl.GetError(); i++) {
    }
}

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

bool program(Gl& gl, GLint* um, const char* fsrc, GLuint* out)
{
    GLuint vs = shader(gl, GL_VERTEX_SHADER, kVs), fs = shader(gl, GL_FRAGMENT_SHADER, fsrc);
    if (!vs || !fs)
        return false;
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
        return false;
    }
    gl.UseProgram(prog);
    if (out)
        *out = prog;
    GLint ap = gl.GetAttribLocation(prog, "p"), at = gl.GetAttribLocation(prog, "t");
    GLint us = gl.GetUniformLocation(prog, "s");
    *um = gl.GetUniformLocation(prog, "m");
    static const float pos[] = {-1, -1, 1, -1, -1, 1, 1, 1};
    static const float tex[] = {0, 0, 1, 0, 0, 1, 1, 1};
    if (ap >= 0) {
        gl.VertexAttribPointer((GLuint)ap, 2, GL_FLOAT, 0, 0, pos);
        gl.EnableVertexAttribArray((GLuint)ap);
    }
    if (at >= 0) {
        gl.VertexAttribPointer((GLuint)at, 2, GL_FLOAT, 0, 0, tex);
        gl.EnableVertexAttribArray((GLuint)at);
    }
    gl.Uniform1i(us, 0);
    return true;
}

bool is_dmabuf(int fd)
{
    if (fd < 3)
        return false;
    char path[64], link[128] = {};
    snprintf(path, sizeof path, "/proc/self/fd/%d", fd);
    ssize_t n = readlink(path, link, sizeof link - 1);
    return n > 0 && strstr(link, "dmabuf");
}

GLuint image_texture(Ctx& c, int fd, int pitch, void** img, uint32_t fourcc)
{
    const EGLint attr[] = {EGL_WIDTH, kW, EGL_HEIGHT, kH, EGL_LINUX_DRM_FOURCC_EXT, (EGLint)fourcc,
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
    drain(c.gl);
    c.gl.EGLImageTargetTexture2DOES(GL_TEXTURE_2D, *img);
    GLenum e = c.gl.GetError();
    if (e) {
        printf("RESULT image texture gl_err 0x%x\n", e);
        return 0;
    }
    return t;
}

GLuint attach(Ctx& c, GLuint tex)
{
    GLuint fbo;
    c.gl.GenFramebuffers(1, &fbo);
    c.gl.BindFramebuffer(GL_FRAMEBUFFER, fbo);
    c.gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
    GLenum st = c.gl.CheckFramebufferStatus(GL_FRAMEBUFFER);
    if (st != GL_FRAMEBUFFER_COMPLETE)
        printf("RESULT image fbo incomplete 0x%x\n", st);
    c.gl.Viewport(0, 0, kW, kH);
    return st == GL_FRAMEBUFFER_COMPLETE ? fbo : 0;
}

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

double pct(const std::vector<int64_t>& t, int p)
{
    size_t i = std::min(t.size() - 1, t.size() * p / 100);
    return t[i] / 1e6;
}

void dist(const char* item, const char* name, std::vector<int64_t>& t)
{
    if (t.empty())
        return;
    std::sort(t.begin(), t.end());
    printf("RESULT %s %s n %zu p50 %.3f p95 %.3f p99 %.3f max %.3f ms\n", item, name, t.size(), pct(t, 50), pct(t, 95),
           pct(t, 99), t.back() / 1e6);
}

char seen(const uint32_t* mem, uint32_t want)
{
    return mem[0] == want && mem[kPx / 2] == want && mem[kPx - 1] == want ? 'L' : 'x';
}

bool load_libs(const char* dir, Egl& egl, Gl& gl)
{
    std::string why;
    for (const char* l : {"libGAL.so", "libg2d.so"}) {
        char path[256];
        snprintf(path, sizeof path, "%s/%s", dir, l);
        if (!gl_open(path, why)) {
            printf("RESULT load fail %s %s\n", l, why.c_str());
            return false;
        }
        printf("RESULT load ok %s\n", l);
    }
    setenv("FUNEOS_GL_LIBS", dir, 1);
    if (!gl_load(egl, gl, why)) {
        printf("RESULT load fail %s\n", why.c_str());
        return false;
    }
    return true;
}

bool gl_load(Egl& egl, Gl& gl, std::string& why)
{
    const char* dir = getenv("FUNEOS_GL_LIBS");
    if (!dir || !*dir)
        dir = fd::board::kGlLibDir;
    for (const char* l : fd::board::kGlLibs) {
        char path[256];
        snprintf(path, sizeof path, "%s/%s", dir, l);
        if (!gl_open(path, why)) {
            why = std::string(l) + ": " + why;
            return false;
        }
    }
    gl_ready();
    if (!bind_api(egl, gl)) {
        why = "missing entry points";
        return false;
    }
    return true;
}

bool bind_api(Egl& egl, Gl& gl)
{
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
        return false;
    O(egl, "egl", DestroyContext);
    O(egl, "egl", CreateSyncKHR);
    O(egl, "egl", DestroySyncKHR);
    O(egl, "egl", DupNativeFenceFDANDROID);
    O(gl, "gl", ColorMask);
    O(gl, "gl", DeleteFramebuffers);
    O(gl, "gl", DeleteProgram);
    O(gl, "gl", DeleteTextures);
    O(gl, "gl", Flush);
    O(gl, "gl", GenerateMipmap);
    O(gl, "gl", BlendFuncSeparate);
    O(gl, "gl", Uniform1f);
    O(gl, "gl", Uniform4f);
    O(gl, "gl", Scissor);
    return true;
}

bool egl_init(Egl& egl, EGLDisplay* out, EGLConfig* cfg)
{
    EGLDisplay dpy = egl.GetDisplay(nullptr);
    EGLint major = 0, minor = 0;
    if (!dpy || !egl.Initialize(dpy, &major, &minor)) {
        printf("RESULT egl init fail dpy=%p err=0x%x %s\n", dpy, egl.GetError(), bgal::last_error());
        return false;
    }
    printf("RESULT egl init ok %d.%d vendor '%s' version '%s' apis '%s'\n", major, minor,
           egl.QueryString(dpy, EGL_VENDOR), egl.QueryString(dpy, EGL_VERSION), egl.QueryString(dpy, EGL_CLIENT_APIS));
    printf("RESULT egl extensions '%s'\n", egl.QueryString(dpy, EGL_EXTENSIONS));
    *out = dpy;
    const EGLint cfg_attr[] = {EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
                               EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_NONE};
    EGLint ncfg = 0;
    if (!egl.ChooseConfig(dpy, cfg_attr, cfg, 1, &ncfg) || ncfg < 1) {
        printf("RESULT egl config fail err=0x%x\n", egl.GetError());
        return false;
    }
    return true;
}

}
