#pragma once

#include "../board/board.h"
#include "../gfx/bgal.h"
#include "glload.h"

#include <cstdint>
#include <cstdio>
#include <drm/drm_fourcc.h>
#include <sys/mman.h>
#include <vector>

namespace glc {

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
    EGL_SYNC_NATIVE_FENCE_ANDROID = 0x3144,
    EGL_SYNC_NATIVE_FENCE_FD_ANDROID = 0x3145,
    EGL_NO_NATIVE_FENCE_FD_ANDROID = -1,
    EGL_PBUFFER_BIT = 0x0001,
    EGL_OPENGL_ES2_BIT = 0x0004,
};

enum : GLenum {
    GL_ZERO = 0,
    GL_NO_ERROR = 0,
    GL_ONE = 1,
    GL_POINTS = 0x0000,
    GL_TRIANGLES = 0x0004,
    GL_TRIANGLE_STRIP = 0x0005,
    GL_TRIANGLE_FAN = 0x0006,
    GL_ONE_MINUS_SRC_ALPHA = 0x0303,
    GL_BLEND = 0x0BE2,
    GL_SCISSOR_TEST = 0x0C11,
    GL_MAX_TEXTURE_SIZE = 0x0D33,
    GL_TEXTURE_2D = 0x0DE1,
    GL_VENDOR = 0x1F00,
    GL_RENDERER = 0x1F01,
    GL_VERSION = 0x1F02,
    GL_EXTENSIONS = 0x1F03,
    GL_UNSIGNED_BYTE = 0x1401,
    GL_UNSIGNED_SHORT = 0x1403,
    GL_FLOAT = 0x1406,
    GL_RGBA = 0x1908,
    GL_NEAREST = 0x2600,
    GL_LINEAR = 0x2601,
    GL_LINEAR_MIPMAP_NEAREST = 0x2701,
    GL_TEXTURE_MAG_FILTER = 0x2800,
    GL_TEXTURE_MIN_FILTER = 0x2801,
    GL_TEXTURE_WRAP_S = 0x2802,
    GL_TEXTURE_WRAP_T = 0x2803,
    GL_CLAMP_TO_EDGE = 0x812F,
    GL_ALIASED_POINT_SIZE_RANGE = 0x846D,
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

const int kW = fd::board::kScreenW, kH = fd::board::kScreenH, kPx = kW * kH;

const uint32_t kCols[6] = {0xFFFF0000, 0xFF00FF00, 0xFF0000FF, 0xFFFFFF00, 0xFF00FFFF, 0xFFFF00FF};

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
    EGLBoolean (*DestroyContext)(EGLDisplay, EGLContext);
    void* (*CreateSyncKHR)(EGLDisplay, unsigned, const EGLint*);
    EGLBoolean (*DestroySyncKHR)(EGLDisplay, void*);
    EGLint (*DupNativeFenceFDANDROID)(EGLDisplay, void*);
};

struct Gl {
    void (*ActiveTexture)(GLenum);
    void (*AttachShader)(GLuint, GLuint);
    void (*BindFramebuffer)(GLenum, GLuint);
    void (*BindTexture)(GLenum, GLuint);
    void (*BlendFunc)(GLenum, GLenum);
    void (*BlendFuncSeparate)(GLenum, GLenum, GLenum, GLenum);
    GLenum (*CheckFramebufferStatus)(GLenum);
    void (*Clear)(GLbitfield);
    void (*ClearColor)(GLfloat, GLfloat, GLfloat, GLfloat);
    void (*ColorMask)(GLboolean, GLboolean, GLboolean, GLboolean);
    void (*CompileShader)(GLuint);
    GLuint (*CreateProgram)();
    GLuint (*CreateShader)(GLenum);
    void (*DeleteFramebuffers)(GLsizei, const GLuint*);
    void (*DeleteProgram)(GLuint);
    void (*DeleteTextures)(GLsizei, const GLuint*);
    void (*Disable)(GLenum);
    void (*DrawArrays)(GLenum, GLint, GLsizei);
    void (*Enable)(GLenum);
    void (*EnableVertexAttribArray)(GLuint);
    void (*Finish)();
    void (*Flush)();
    void (*FramebufferTexture2D)(GLenum, GLenum, GLenum, GLuint, GLint);
    void (*GenerateMipmap)(GLenum);
    void (*GenFramebuffers)(GLsizei, GLuint*);
    void (*GenTextures)(GLsizei, GLuint*);
    GLint (*GetAttribLocation)(GLuint, const char*);
    GLenum (*GetError)();
    void (*GetIntegerv)(GLenum, GLint*);
    void (*GetProgramInfoLog)(GLuint, GLsizei, GLsizei*, char*);
    void (*GetProgramiv)(GLuint, GLenum, GLint*);
    void (*GetShaderInfoLog)(GLuint, GLsizei, GLsizei*, char*);
    void (*GetShaderiv)(GLuint, GLenum, GLint*);
    const unsigned char* (*GetString)(GLenum);
    GLint (*GetUniformLocation)(GLuint, const char*);
    void (*LinkProgram)(GLuint);
    void (*ReadPixels)(GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void*);
    void (*Scissor)(GLint, GLint, GLsizei, GLsizei);
    void (*ShaderSource)(GLuint, GLsizei, const char* const*, const GLint*);
    void (*TexImage2D)(GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void*);
    void (*TexParameteri)(GLenum, GLenum, GLint);
    void (*TexSubImage2D)(GLenum, GLint, GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, const void*);
    void (*Uniform1f)(GLint, GLfloat);
    void (*Uniform1i)(GLint, GLint);
    void (*Uniform4f)(GLint, GLfloat, GLfloat, GLfloat, GLfloat);
    void (*UniformMatrix4fv)(GLint, GLsizei, GLboolean, const GLfloat*);
    void (*UseProgram)(GLuint);
    void (*VertexAttribPointer)(GLuint, GLint, GLenum, GLboolean, GLsizei, const void*);
    void (*EGLImageTargetTexture2DOES)(GLenum, void*);
    void (*Viewport)(GLint, GLint, GLsizei, GLsizei);
};

template <typename T>
bool bind(T& fp, const char* name)
{
    fp = (T)gl_sym(name);
    if (!fp)
        printf("RESULT missing %s\n", name);
    return fp != nullptr;
}

template <typename T>
bool bind_proc(T& fp, const char* name)
{
    auto get = (void* (*)(const char*))gl_sym("eglGetProcAddress");
    fp = get ? (T)get(name) : nullptr;
    if (!fp)
        printf("RESULT missing %s\n", name);
    return fp != nullptr;
}

struct Ctx {
    Egl& egl;
    Gl& gl;
    EGLDisplay dpy;
    GLint um;
    GLuint prog = 0;
    EGLConfig cfg = nullptr;
    EGLSurface surf = nullptr;
    EGLContext ctx = nullptr;
    GLuint fbo = 0;
    GLuint tsrc = 0;
    const std::vector<uint32_t>* src = nullptr;
    int dfd = -1;
};

struct Dumb {
    uint32_t handle = 0, pitch = 0;
    uint64_t size = 0;
    int fd = -1;
    void* map = MAP_FAILED;
};

extern const char* kVs;
extern const char* kFs;
extern const char* kFsCol;

int64_t now_ns();
void identity(float* m);
GLuint shader(Gl& gl, GLenum type, const char* src);
GLenum drain(Gl& gl);
bool program(Gl& gl, GLint* um, const char* fsrc = kFs, GLuint* out = nullptr);
bool is_dmabuf(int fd);
GLuint image_texture(Ctx& c, int fd, int pitch, void** img, uint32_t fourcc = DRM_FORMAT_ARGB8888);
GLuint attach(Ctx& c, GLuint tex);
bool dumb_make(int dfd, Dumb& d, bool any_pitch = false);
void dumb_free(int dfd, Dumb& d);
double pct(const std::vector<int64_t>& t, int p);
void dist(const char* item, const char* name, std::vector<int64_t>& t);
char seen(const uint32_t* mem, uint32_t want);
bool load_libs(const char* dir, Egl& egl, Gl& gl);
bool bind_api(Egl& egl, Gl& gl);
bool egl_init(Egl& egl, EGLDisplay* dpy, EGLConfig* cfg);

}
