#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <grp.h>
#include <linux/fb.h>
#include <linux/ioctl.h>
#include <strings.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#ifndef PR_SET_NO_NEW_PRIVS
#define PR_SET_NO_NEW_PRIVS 38
#endif
#ifndef PR_GET_NO_NEW_PRIVS
#define PR_GET_NO_NEW_PRIVS 39
#endif
#ifndef FBIO_WAITFORVSYNC
#define FBIO_WAITFORVSYNC _IOW('F', 0x20, uint32_t)
#endif

namespace {

const char* g_tag = "";

using EGLint = int32_t;
using EGLBoolean = unsigned;
using EGLenum = unsigned;
using EGLDisplay = void*;
using EGLConfig = void*;
using EGLSurface = void*;
using EGLContext = void*;
using EGLClientBuffer = void*;
using EGLNativeDisplayType = void*;
using EGLNativeWindowType = void*;
using EGLImageKHR = void*;
using EGLSyncKHR = void*;
using EGLTimeKHR = uint64_t;
using GLenum = unsigned;
using GLuint = unsigned;
using GLint = int;
using GLsizei = int;
using GLfloat = float;
using GLbitfield = unsigned;
using GLboolean = unsigned char;

enum : EGLint {
    EGL_FALSE = 0,
    EGL_TRUE = 1,
    EGL_SUCCESS = 0x3000,
    EGL_BAD_ALLOC = 0x3003,
    EGL_BAD_ATTRIBUTE = 0x3004,
    EGL_BAD_MATCH = 0x3009,
    EGL_BAD_PARAMETER = 0x300C,
    EGL_BUFFER_SIZE = 0x3020,
    EGL_ALPHA_SIZE = 0x3021,
    EGL_BLUE_SIZE = 0x3022,
    EGL_GREEN_SIZE = 0x3023,
    EGL_RED_SIZE = 0x3024,
    EGL_DEPTH_SIZE = 0x3025,
    EGL_STENCIL_SIZE = 0x3026,
    EGL_CONFIG_ID = 0x3028,
    EGL_NATIVE_RENDERABLE = 0x302D,
    EGL_NATIVE_VISUAL_ID = 0x302E,
    EGL_SAMPLES = 0x3031,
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
    EGL_WINDOW_BIT = 0x0004,
    EGL_OPENGL_ES2_BIT = 0x0004,
    EGL_NATIVE_PIXMAP_KHR = 0x30B0,
    EGL_IMAGE_PRESERVED_KHR = 0x30D2,
    EGL_SYNC_STATUS_KHR = 0x30F1,
    EGL_SIGNALED_KHR = 0x30F2,
    EGL_TIMEOUT_EXPIRED_KHR = 0x30F5,
    EGL_CONDITION_SATISFIED_KHR = 0x30F6,
    EGL_SYNC_FENCE_KHR = 0x30F9,
    EGL_SYNC_FLUSH_COMMANDS_BIT_KHR = 0x0001,
};

enum : GLenum {
    GL_NO_ERROR = 0,
    GL_TRIANGLE_STRIP = 0x0005,
    GL_UNSIGNED_BYTE = 0x1401,
    GL_FLOAT = 0x1406,
    GL_RGB = 0x1907,
    GL_RGBA = 0x1908,
    GL_VENDOR = 0x1F00,
    GL_RENDERER = 0x1F01,
    GL_VERSION = 0x1F02,
    GL_EXTENSIONS = 0x1F03,
    GL_NEAREST = 0x2600,
    GL_LINEAR = 0x2601,
    GL_TEXTURE_2D = 0x0DE1,
    GL_TEXTURE_MAG_FILTER = 0x2800,
    GL_TEXTURE_MIN_FILTER = 0x2801,
    GL_TEXTURE_WRAP_S = 0x2802,
    GL_TEXTURE_WRAP_T = 0x2803,
    GL_MAX_TEXTURE_SIZE = 0x0D33,
    GL_MAX_VIEWPORT_DIMS = 0x0D3A,
    GL_CLAMP_TO_EDGE = 0x812F,
    GL_BGRA_EXT = 0x80E1,
    GL_MAX_RENDERBUFFER_SIZE = 0x84E8,
    GL_TEXTURE0 = 0x84C0,
    GL_MAX_TEXTURE_IMAGE_UNITS = 0x8872,
    GL_FRAGMENT_SHADER = 0x8B30,
    GL_VERTEX_SHADER = 0x8B31,
    GL_MAX_VERTEX_UNIFORM_VECTORS = 0x8DFB,
    GL_MAX_VARYING_VECTORS = 0x8DFC,
    GL_MAX_FRAGMENT_UNIFORM_VECTORS = 0x8DFD,
    GL_COMPILE_STATUS = 0x8B81,
    GL_LINK_STATUS = 0x8B82,
    GL_INFO_LOG_LENGTH = 0x8B84,
    GL_SHADING_LANGUAGE_VERSION = 0x8B8C,
    GL_LOW_FLOAT = 0x8DF0,
    GL_MEDIUM_FLOAT = 0x8DF1,
    GL_HIGH_FLOAT = 0x8DF2,
    GL_LOW_INT = 0x8DF3,
    GL_MEDIUM_INT = 0x8DF4,
    GL_HIGH_INT = 0x8DF5,
    GL_FRAMEBUFFER_COMPLETE = 0x8CD5,
    GL_COLOR_ATTACHMENT0 = 0x8CE0,
    GL_FRAMEBUFFER = 0x8D40,
};

const GLbitfield GL_COLOR_BUFFER_BIT = 0x00004000;

struct fbdev_window {
    unsigned short width;
    unsigned short height;
};

enum {
    FBDEV_PIXMAP_DEFAULT = 0,
    FBDEV_PIXMAP_SUPPORTS_UMP = 1 << 0,
    FBDEV_PIXMAP_ALPHA_FORMAT_PRE = 1 << 1,
    FBDEV_PIXMAP_COLORSPACE_sRGB = 1 << 2,
    FBDEV_PIXMAP_EGL_MEMORY = 1 << 3,
    FBDEV_PIXMAP_DMA_BUF = 1 << 4,
};

struct fbdev_pixmap {
    unsigned int height;
    unsigned int width;
    unsigned int bytes_per_pixel;
    unsigned char buffer_size;
    unsigned char red_size;
    unsigned char green_size;
    unsigned char blue_size;
    unsigned char alpha_size;
    unsigned char luminance_size;
    unsigned int flags;
    unsigned short* data;
    unsigned int format;
};

struct ion_allocation_data {
    size_t len;
    size_t align;
    unsigned int heap_id_mask;
    unsigned int flags;
    int handle;
};

struct ion_fd_data {
    int handle;
    int fd;
};

struct ion_handle_data {
    int handle;
};

struct ion_custom_data {
    unsigned int cmd;
    unsigned long arg;
};

struct ion_sys_cache_sync_param {
    void* handle;
    unsigned int va;
    unsigned int size;
    int sync_type;
};

struct ion_sys_data_t {
    int sys_cmd;
    union {
        ion_sys_cache_sync_param cache_sync_param;
        unsigned char record[244];
    } u;
};

const unsigned ION_IOC_ALLOC = _IOWR('I', 0, ion_allocation_data);
const unsigned ION_IOC_FREE = _IOWR('I', 1, ion_handle_data);
const unsigned ION_IOC_SHARE = _IOWR('I', 4, ion_fd_data);
const unsigned ION_IOC_CUSTOM = _IOWR('I', 6, ion_custom_data);

#ifdef __arm__
static_assert(sizeof(ion_allocation_data) == 20, "ion_allocation_data size");
static_assert(sizeof(ion_custom_data) == 8, "ion_custom_data size");
static_assert(sizeof(ion_sys_data_t) == 248, "ion_sys_data_t size");
static_assert(sizeof(fbdev_pixmap) == 32, "fbdev_pixmap size");
static_assert(offsetof(fbdev_pixmap, flags) == 20, "fbdev_pixmap flags offset");
static_assert(offsetof(fbdev_pixmap, data) == 24, "fbdev_pixmap data offset");
static_assert(offsetof(fbdev_pixmap, format) == 28, "fbdev_pixmap format offset");
static_assert(ION_IOC_ALLOC == 0xc0144900u, "ION_IOC_ALLOC");
static_assert(ION_IOC_SHARE == 0xc0084904u, "ION_IOC_SHARE");
static_assert(ION_IOC_CUSTOM == 0xc0084906u, "ION_IOC_CUSTOM");
#endif

const unsigned ION_FLAG_CACHED = 1;
const unsigned ION_FLAG_CACHED_NEEDS_SYNC = 2;
const int ION_CMD_SYSTEM = 0;
const int ION_SYS_CACHE_SYNC = 0;
const int ION_CACHE_CLEAN_BY_RANGE = 0;
const int ION_CACHE_INVALID_BY_RANGE = 1;
const int ION_CACHE_FLUSH_BY_RANGE = 2;

const int kScreenW = 480, kScreenH = 800;
const int kBufW = 482, kBufH = 802;

const GLfloat kQuadPos[8] = {-1, -1, 1, -1, -1, 1, 1, 1};
const GLfloat kQuadUv[8] = {0, 0, 1, 0, 0, 1, 1, 1};

struct egl_api {
    EGLDisplay (*GetDisplay)(EGLNativeDisplayType);
    EGLBoolean (*Initialize)(EGLDisplay, EGLint*, EGLint*);
    EGLBoolean (*Terminate)(EGLDisplay);
    EGLBoolean (*GetConfigs)(EGLDisplay, EGLConfig*, EGLint, EGLint*);
    EGLBoolean (*GetConfigAttrib)(EGLDisplay, EGLConfig, EGLint, EGLint*);
    EGLBoolean (*ChooseConfig)(EGLDisplay, const EGLint*, EGLConfig*, EGLint, EGLint*);
    EGLSurface (*CreateWindowSurface)(EGLDisplay, EGLConfig, EGLNativeWindowType, const EGLint*);
    EGLContext (*CreateContext)(EGLDisplay, EGLConfig, EGLContext, const EGLint*);
    EGLBoolean (*DestroyContext)(EGLDisplay, EGLContext);
    EGLBoolean (*DestroySurface)(EGLDisplay, EGLSurface);
    EGLBoolean (*MakeCurrent)(EGLDisplay, EGLSurface, EGLSurface, EGLContext);
    EGLBoolean (*SwapBuffers)(EGLDisplay, EGLSurface);
    EGLBoolean (*SwapInterval)(EGLDisplay, EGLint);
    const char* (*QueryString)(EGLDisplay, EGLint);
    EGLint (*GetError)();
    void* (*GetProcAddress)(const char*);
    EGLImageKHR (*CreateImageKHR)(EGLDisplay, EGLContext, EGLenum, EGLClientBuffer, const EGLint*);
    EGLBoolean (*DestroyImageKHR)(EGLDisplay, EGLImageKHR);
    EGLSyncKHR (*CreateSyncKHR)(EGLDisplay, EGLenum, const EGLint*);
    EGLint (*ClientWaitSyncKHR)(EGLDisplay, EGLSyncKHR, EGLint, EGLTimeKHR);
    EGLBoolean (*DestroySyncKHR)(EGLDisplay, EGLSyncKHR);
};

struct gl_api {
    const unsigned char* (*GetString)(GLenum);
    void (*GetIntegerv)(GLenum, GLint*);
    GLenum (*GetError)();
    void (*GetShaderPrecisionFormat)(GLenum, GLenum, GLint*, GLint*);
    GLuint (*CreateShader)(GLenum);
    void (*ShaderSource)(GLuint, GLsizei, const char* const*, const GLint*);
    void (*CompileShader)(GLuint);
    void (*GetShaderiv)(GLuint, GLenum, GLint*);
    void (*GetShaderInfoLog)(GLuint, GLsizei, GLsizei*, char*);
    GLuint (*CreateProgram)();
    void (*AttachShader)(GLuint, GLuint);
    void (*LinkProgram)(GLuint);
    void (*GetProgramiv)(GLuint, GLenum, GLint*);
    void (*GetProgramInfoLog)(GLuint, GLsizei, GLsizei*, char*);
    void (*UseProgram)(GLuint);
    void (*GenTextures)(GLsizei, GLuint*);
    void (*DeleteTextures)(GLsizei, const GLuint*);
    void (*BindTexture)(GLenum, GLuint);
    void (*TexImage2D)(GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void*);
    void (*TexSubImage2D)(GLenum, GLint, GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, const void*);
    void (*TexParameteri)(GLenum, GLenum, GLint);
    void (*GenFramebuffers)(GLsizei, GLuint*);
    void (*DeleteFramebuffers)(GLsizei, const GLuint*);
    void (*BindFramebuffer)(GLenum, GLuint);
    void (*FramebufferTexture2D)(GLenum, GLenum, GLenum, GLuint, GLint);
    GLenum (*CheckFramebufferStatus)(GLenum);
    void (*Viewport)(GLint, GLint, GLsizei, GLsizei);
    void (*Clear)(GLbitfield);
    void (*ClearColor)(GLfloat, GLfloat, GLfloat, GLfloat);
    void (*DrawArrays)(GLenum, GLint, GLsizei);
    void (*ReadPixels)(GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void*);
    void (*Finish)();
    void (*Flush)();
    GLint (*GetAttribLocation)(GLuint, const char*);
    GLint (*GetUniformLocation)(GLuint, const char*);
    void (*VertexAttribPointer)(GLuint, GLint, GLenum, GLboolean, GLsizei, const void*);
    void (*EnableVertexAttribArray)(GLuint);
    void (*Uniform1i)(GLint, GLint);
    void (*Uniform2f)(GLint, GLfloat, GLfloat);
    void (*Uniform4f)(GLint, GLfloat, GLfloat, GLfloat, GLfloat);
    void (*ActiveTexture)(GLenum);
    void (*EGLImageTargetTexture2DOES)(GLenum, void*);
};

struct gl_state {
    void* lib;
    egl_api egl;
    gl_api gl;
    EGLDisplay dpy;
    EGLConfig cfg;
    EGLContext ctx;
    EGLSurface surf;
    fbdev_window win;
    GLuint quad_prog;
    GLint quad_pos;
    GLint quad_uv;
};

int64_t now_ns()
{
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}

void stat_ms(const char* key, int64_t* a, int n)
{
    if (n <= 0) {
        printf("%s %s no samples\n", g_tag, key);
        return;
    }
    std::sort(a, a + n);
    double p50 = n % 2 ? (double)a[n / 2] : (a[n / 2 - 1] + a[n / 2]) / 2.0;
    int i95 = (n * 95 + 99) / 100 - 1;
    printf("%s %s n %d p50 %.3f ms p95 %.3f ms max %.3f ms\n", g_tag, key, n, p50 / 1e6, a[i95] / 1e6,
           a[n - 1] / 1e6);
}

struct md5_ctx {
    uint32_t h[4];
    uint64_t bytes;
    uint8_t buf[64];
    size_t n;
};

uint32_t md5_rol(uint32_t x, int c) { return (x << c) | (x >> (32 - c)); }

void md5_block(md5_ctx* c, const uint8_t* p)
{
    static const uint32_t K[64] = {
        0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee, 0xf57c0faf, 0x4787c62a, 0xa8304613, 0xfd469501,
        0x698098d8, 0x8b44f7af, 0xffff5bb1, 0x895cd7be, 0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821,
        0xf61e2562, 0xc040b340, 0x265e5a51, 0xe9b6c7aa, 0xd62f105d, 0x02441453, 0xd8a1e681, 0xe7d3fbc8,
        0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed, 0xa9e3e905, 0xfcefa3f8, 0x676f02d9, 0x8d2a4c8a,
        0xfffa3942, 0x8771f681, 0x6d9d6122, 0xfde5380c, 0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70,
        0x289b7ec6, 0xeaa127fa, 0xd4ef3085, 0x04881d05, 0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665,
        0xf4292244, 0x432aff97, 0xab9423a7, 0xfc93a039, 0x655b59c3, 0x8f0ccc92, 0xffeff47d, 0x85845dd1,
        0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1, 0xf7537e82, 0xbd3af235, 0x2ad7d2bb, 0xeb86d391};
    static const int S[64] = {7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22,
                              5, 9,  14, 20, 5, 9,  14, 20, 5, 9,  14, 20, 5, 9,  14, 20,
                              4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23,
                              6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21};
    uint32_t m[16];
    for (int i = 0; i < 16; i++)
        m[i] = (uint32_t)p[i * 4] | (uint32_t)p[i * 4 + 1] << 8 | (uint32_t)p[i * 4 + 2] << 16 |
               (uint32_t)p[i * 4 + 3] << 24;
    uint32_t a = c->h[0], b = c->h[1], cc = c->h[2], d = c->h[3];
    for (int i = 0; i < 64; i++) {
        uint32_t f;
        int g;
        if (i < 16) {
            f = (b & cc) | (~b & d);
            g = i;
        } else if (i < 32) {
            f = (d & b) | (~d & cc);
            g = (5 * i + 1) & 15;
        } else if (i < 48) {
            f = b ^ cc ^ d;
            g = (3 * i + 5) & 15;
        } else {
            f = cc ^ (b | ~d);
            g = (7 * i) & 15;
        }
        uint32_t tmp = d;
        d = cc;
        cc = b;
        b = b + md5_rol(a + f + K[i] + m[g], S[i]);
        a = tmp;
    }
    c->h[0] += a;
    c->h[1] += b;
    c->h[2] += cc;
    c->h[3] += d;
}

void md5_init(md5_ctx* c)
{
    c->h[0] = 0x67452301;
    c->h[1] = 0xefcdab89;
    c->h[2] = 0x98badcfe;
    c->h[3] = 0x10325476;
    c->bytes = 0;
    c->n = 0;
}

void md5_update(md5_ctx* c, const uint8_t* p, size_t len)
{
    c->bytes += len;
    while (len) {
        size_t take = 64 - c->n;
        if (take > len)
            take = len;
        memcpy(c->buf + c->n, p, take);
        c->n += take;
        p += take;
        len -= take;
        if (c->n == 64) {
            md5_block(c, c->buf);
            c->n = 0;
        }
    }
}

void md5_final(md5_ctx* c, uint8_t out[16])
{
    uint64_t bits = c->bytes * 8;
    uint8_t pad = 0x80;
    md5_update(c, &pad, 1);
    uint8_t zero = 0;
    while (c->n != 56)
        md5_update(c, &zero, 1);
    uint8_t len[8];
    for (int i = 0; i < 8; i++)
        len[i] = (uint8_t)(bits >> (8 * i));
    md5_update(c, len, 8);
    for (int i = 0; i < 4; i++) {
        out[i * 4] = (uint8_t)c->h[i];
        out[i * 4 + 1] = (uint8_t)(c->h[i] >> 8);
        out[i * 4 + 2] = (uint8_t)(c->h[i] >> 16);
        out[i * 4 + 3] = (uint8_t)(c->h[i] >> 24);
    }
}

bool md5_fd(int fd, char out[33])
{
    if (lseek(fd, 0, SEEK_SET) != 0)
        return false;
    md5_ctx c;
    md5_init(&c);
    uint8_t buf[65536];
    ssize_t r;
    while ((r = read(fd, buf, sizeof buf)) > 0)
        md5_update(&c, buf, (size_t)r);
    if (r < 0)
        return false;
    uint8_t dig[16];
    md5_final(&c, dig);
    for (int i = 0; i < 16; i++)
        snprintf(out + 2 * i, 3, "%02x", dig[i]);
    out[32] = 0;
    return true;
}

uint16_t f32_to_f16(float f)
{
    uint32_t x;
    memcpy(&x, &f, 4);
    uint32_t sign = (x >> 16) & 0x8000u;
    uint32_t biased = (x >> 23) & 0xFF;
    uint32_t man = x & 0x7FFFFFu;
    if (biased == 0xFF)
        return (uint16_t)(sign | 0x7C00u | (man ? 0x200u : 0));
    int e = (int)biased - 127 + 15;
    if (e >= 0x1F)
        return (uint16_t)(sign | 0x7C00u);
    if (e <= 0) {
        if (e < -10)
            return (uint16_t)sign;
        man |= 0x800000u;
        int shift = 14 - e;
        uint32_t r = man >> shift;
        uint32_t rem = man & ((1u << shift) - 1);
        uint32_t half = 1u << (shift - 1);
        if (rem > half || (rem == half && (r & 1)))
            r++;
        return (uint16_t)(sign | r);
    }
    uint32_t r = man >> 13;
    uint32_t rem = man & 0x1FFFu;
    if (rem > 0x1000u || (rem == 0x1000u && (r & 1))) {
        r++;
        if (r == 0x400u) {
            r = 0;
            e++;
            if (e >= 0x1F)
                return (uint16_t)(sign | 0x7C00u);
        }
    }
    return (uint16_t)(sign | ((uint32_t)e << 10) | r);
}

float f16_to_f32(uint16_t h)
{
    uint32_t sign = (uint32_t)(h & 0x8000u) << 16;
    uint32_t e = (h >> 10) & 0x1F;
    uint32_t m = h & 0x3FFu;
    uint32_t out;
    if (e == 0) {
        if (m == 0) {
            out = sign;
        } else {
            e = 1;
            while (!(m & 0x400u)) {
                m <<= 1;
                e--;
            }
            m &= 0x3FFu;
            out = sign | ((e + 112u) << 23) | (m << 13);
        }
    } else if (e == 0x1F) {
        out = sign | 0x7F800000u | (m << 13);
    } else {
        out = sign | ((e + 112u) << 23) | (m << 13);
    }
    float f;
    memcpy(&f, &out, 4);
    return f;
}

float half_round(float f) { return f16_to_f32(f32_to_f16(f)); }

int iclamp(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

uint32_t encode_texel(int x, int y)
{
    uint32_t r = (uint32_t)(x & 255);
    uint32_t g = (uint32_t)(y & 255);
    uint32_t b = (uint32_t)((x >> 8) | ((y >> 8) << 4));
    uint32_t a = 255;
    return r | g << 8 | b << 16 | a << 24;
}

void decode_texel(uint32_t p, int* x, int* y)
{
    int r = (int)(p & 0xFF);
    int g = (int)(p >> 8 & 0xFF);
    int b = (int)(p >> 16 & 0xFF);
    *x = r | ((b & 0x0F) << 8);
    *y = g | ((b >> 4) << 8);
}

void list_fds(const char* when)
{
    DIR* d = opendir("/proc/self/fd");
    if (!d) {
        printf("%s fd %s opendir fail %s\n", g_tag, when, strerror(errno));
        return;
    }
    dirent* e;
    while ((e = readdir(d))) {
        if (e->d_name[0] < '0' || e->d_name[0] > '9')
            continue;
        char path[288], link[256];
        snprintf(path, sizeof path, "/proc/self/fd/%s", e->d_name);
        ssize_t r = readlink(path, link, sizeof link - 1);
        if (r <= 0)
            continue;
        link[r] = 0;
        printf("%s fd %s %s %s\n", g_tag, when, e->d_name, link);
    }
    closedir(d);
}

template <typename T>
bool need_sym(gl_state& s, T& fp, const char* name)
{
    fp = (T)dlsym(s.lib, name);
    if (!fp)
        printf("%s missing %s\n", g_tag, name);
    return fp != nullptr;
}

void* ext_sym(gl_state& s, const char* name)
{
    void* p = s.egl.GetProcAddress ? (void*)s.egl.GetProcAddress(name) : nullptr;
    if (!p)
        p = dlsym(s.lib, name);
    if (!p)
        printf("%s ext missing %s\n", g_tag, name);
    return p;
}

bool load_api(gl_state& s)
{
    bool ok = true;
    ok &= need_sym(s, s.egl.GetDisplay, "eglGetDisplay");
    ok &= need_sym(s, s.egl.Initialize, "eglInitialize");
    ok &= need_sym(s, s.egl.Terminate, "eglTerminate");
    ok &= need_sym(s, s.egl.GetConfigs, "eglGetConfigs");
    ok &= need_sym(s, s.egl.GetConfigAttrib, "eglGetConfigAttrib");
    ok &= need_sym(s, s.egl.ChooseConfig, "eglChooseConfig");
    ok &= need_sym(s, s.egl.CreateWindowSurface, "eglCreateWindowSurface");
    ok &= need_sym(s, s.egl.CreateContext, "eglCreateContext");
    ok &= need_sym(s, s.egl.DestroyContext, "eglDestroyContext");
    ok &= need_sym(s, s.egl.DestroySurface, "eglDestroySurface");
    ok &= need_sym(s, s.egl.MakeCurrent, "eglMakeCurrent");
    ok &= need_sym(s, s.egl.SwapBuffers, "eglSwapBuffers");
    ok &= need_sym(s, s.egl.SwapInterval, "eglSwapInterval");
    ok &= need_sym(s, s.egl.QueryString, "eglQueryString");
    ok &= need_sym(s, s.egl.GetError, "eglGetError");
    ok &= need_sym(s, s.egl.GetProcAddress, "eglGetProcAddress");
    ok &= need_sym(s, s.gl.GetString, "glGetString");
    ok &= need_sym(s, s.gl.GetIntegerv, "glGetIntegerv");
    ok &= need_sym(s, s.gl.GetError, "glGetError");
    ok &= need_sym(s, s.gl.GetShaderPrecisionFormat, "glGetShaderPrecisionFormat");
    ok &= need_sym(s, s.gl.CreateShader, "glCreateShader");
    ok &= need_sym(s, s.gl.ShaderSource, "glShaderSource");
    ok &= need_sym(s, s.gl.CompileShader, "glCompileShader");
    ok &= need_sym(s, s.gl.GetShaderiv, "glGetShaderiv");
    ok &= need_sym(s, s.gl.GetShaderInfoLog, "glGetShaderInfoLog");
    ok &= need_sym(s, s.gl.CreateProgram, "glCreateProgram");
    ok &= need_sym(s, s.gl.AttachShader, "glAttachShader");
    ok &= need_sym(s, s.gl.LinkProgram, "glLinkProgram");
    ok &= need_sym(s, s.gl.GetProgramiv, "glGetProgramiv");
    ok &= need_sym(s, s.gl.GetProgramInfoLog, "glGetProgramInfoLog");
    ok &= need_sym(s, s.gl.UseProgram, "glUseProgram");
    ok &= need_sym(s, s.gl.GenTextures, "glGenTextures");
    ok &= need_sym(s, s.gl.DeleteTextures, "glDeleteTextures");
    ok &= need_sym(s, s.gl.BindTexture, "glBindTexture");
    ok &= need_sym(s, s.gl.TexImage2D, "glTexImage2D");
    ok &= need_sym(s, s.gl.TexSubImage2D, "glTexSubImage2D");
    ok &= need_sym(s, s.gl.TexParameteri, "glTexParameteri");
    ok &= need_sym(s, s.gl.GenFramebuffers, "glGenFramebuffers");
    ok &= need_sym(s, s.gl.DeleteFramebuffers, "glDeleteFramebuffers");
    ok &= need_sym(s, s.gl.BindFramebuffer, "glBindFramebuffer");
    ok &= need_sym(s, s.gl.FramebufferTexture2D, "glFramebufferTexture2D");
    ok &= need_sym(s, s.gl.CheckFramebufferStatus, "glCheckFramebufferStatus");
    ok &= need_sym(s, s.gl.Viewport, "glViewport");
    ok &= need_sym(s, s.gl.Clear, "glClear");
    ok &= need_sym(s, s.gl.ClearColor, "glClearColor");
    ok &= need_sym(s, s.gl.DrawArrays, "glDrawArrays");
    ok &= need_sym(s, s.gl.ReadPixels, "glReadPixels");
    ok &= need_sym(s, s.gl.Finish, "glFinish");
    ok &= need_sym(s, s.gl.Flush, "glFlush");
    ok &= need_sym(s, s.gl.GetAttribLocation, "glGetAttribLocation");
    ok &= need_sym(s, s.gl.GetUniformLocation, "glGetUniformLocation");
    ok &= need_sym(s, s.gl.VertexAttribPointer, "glVertexAttribPointer");
    ok &= need_sym(s, s.gl.EnableVertexAttribArray, "glEnableVertexAttribArray");
    ok &= need_sym(s, s.gl.Uniform1i, "glUniform1i");
    ok &= need_sym(s, s.gl.Uniform2f, "glUniform2f");
    ok &= need_sym(s, s.gl.Uniform4f, "glUniform4f");
    ok &= need_sym(s, s.gl.ActiveTexture, "glActiveTexture");
    s.egl.CreateImageKHR =
        (EGLImageKHR(*)(EGLDisplay, EGLContext, EGLenum, EGLClientBuffer, const EGLint*))
            ext_sym(s, "eglCreateImageKHR");
    s.egl.DestroyImageKHR = (EGLBoolean(*)(EGLDisplay, EGLImageKHR))ext_sym(s, "eglDestroyImageKHR");
    s.egl.CreateSyncKHR = (EGLSyncKHR(*)(EGLDisplay, EGLenum, const EGLint*))ext_sym(s, "eglCreateSyncKHR");
    s.egl.ClientWaitSyncKHR = (EGLint(*)(EGLDisplay, EGLSyncKHR, EGLint, EGLTimeKHR))ext_sym(s, "eglClientWaitSyncKHR");
    s.egl.DestroySyncKHR = (EGLBoolean(*)(EGLDisplay, EGLSyncKHR))ext_sym(s, "eglDestroySyncKHR");
    s.gl.EGLImageTargetTexture2DOES = (void (*)(GLenum, void*))ext_sym(s, "glEGLImageTargetTexture2DOES");
    return ok;
}

bool choose_config(gl_state& s)
{
    const EGLint attr[] = {EGL_SURFACE_TYPE,  EGL_WINDOW_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
                           EGL_RED_SIZE,       8,              EGL_GREEN_SIZE,      8,
                           EGL_BLUE_SIZE,      8,              EGL_ALPHA_SIZE,      8,
                           EGL_NONE};
    EGLint n = 0;
    if (!s.egl.ChooseConfig(s.dpy, attr, &s.cfg, 1, &n) || n < 1 || !s.cfg) {
        printf("%s choose config fail n %d err 0x%x\n", g_tag, n, s.egl.GetError());
        return false;
    }
    return true;
}

bool bring_up(gl_state& s, bool trace)
{
    if (trace)
        list_fds("before_init");
    s.dpy = s.egl.GetDisplay((EGLNativeDisplayType) nullptr);
    EGLint maj = 0, min = 0;
    if (!s.dpy || !s.egl.Initialize(s.dpy, &maj, &min)) {
        printf("%s egl init fail dpy %p err 0x%x\n", g_tag, s.dpy, s.egl.GetError());
        return false;
    }
    if (trace) {
        printf("%s egl init %d.%d\n", g_tag, maj, min);
        list_fds("after_init");
    }
    if (!choose_config(s))
        return false;
    s.win.width = (unsigned short)kScreenW;
    s.win.height = (unsigned short)kScreenH;
    s.surf = s.egl.CreateWindowSurface(s.dpy, s.cfg, (EGLNativeWindowType)&s.win, nullptr);
    if (!s.surf) {
        printf("%s window surface fail err 0x%x\n", g_tag, s.egl.GetError());
        return false;
    }
    if (trace)
        list_fds("after_window");
    const EGLint ctx_attr[] = {EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE};
    s.ctx = s.egl.CreateContext(s.dpy, s.cfg, (EGLContext) nullptr, ctx_attr);
    if (!s.ctx || !s.egl.MakeCurrent(s.dpy, s.surf, s.surf, s.ctx)) {
        printf("%s context fail ctx %p err 0x%x\n", g_tag, s.ctx, s.egl.GetError());
        return false;
    }
    return true;
}

void tear_down(gl_state& s)
{
    if (s.dpy) {
        s.egl.MakeCurrent(s.dpy, nullptr, nullptr, nullptr);
        if (s.ctx)
            s.egl.DestroyContext(s.dpy, s.ctx);
        if (s.surf)
            s.egl.DestroySurface(s.dpy, s.surf);
        s.egl.Terminate(s.dpy);
    }
}

char* info_log(gl_state& s, GLuint obj, bool program)
{
    GLint len = 0;
    if (program)
        s.gl.GetProgramiv(obj, GL_INFO_LOG_LENGTH, &len);
    else
        s.gl.GetShaderiv(obj, GL_INFO_LOG_LENGTH, &len);
    if (len < 1)
        len = 1;
    char* log = (char*)calloc((size_t)len + 1, 1);
    if (!log)
        return nullptr;
    if (program)
        s.gl.GetProgramInfoLog(obj, len, nullptr, log);
    else
        s.gl.GetShaderInfoLog(obj, len, nullptr, log);
    for (char* c = log; *c; c++)
        if (*c == '\n' || *c == '\r')
            *c = ' ';
    return log;
}

GLuint make_shader(gl_state& s, GLenum type, const char* src, const char* which)
{
    GLuint sh = s.gl.CreateShader(type);
    s.gl.ShaderSource(sh, 1, &src, nullptr);
    s.gl.CompileShader(sh);
    GLint ok = 0;
    s.gl.GetShaderiv(sh, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char* log = info_log(s, sh, false);
        printf("%s shader %s compile fail %s\n", g_tag, which, log ? log : "");
        free(log);
    }
    return ok ? sh : 0;
}

bool make_program(gl_state& s, const char* vs, const char* fs, GLuint* out)
{
    GLuint v = make_shader(s, GL_VERTEX_SHADER, vs, "vertex");
    GLuint f = make_shader(s, GL_FRAGMENT_SHADER, fs, "fragment");
    GLuint p = s.gl.CreateProgram();
    if (v)
        s.gl.AttachShader(p, v);
    if (f)
        s.gl.AttachShader(p, f);
    s.gl.LinkProgram(p);
    GLint ok = 0;
    s.gl.GetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) {
        char* log = info_log(s, p, true);
        printf("%s program link fail %s\n", g_tag, log ? log : "");
        free(log);
    }
    *out = p;
    return ok != 0;
}

void draw_quad(gl_state& s, GLuint prog)
{
    if (prog != s.quad_prog) {
        s.quad_prog = prog;
        s.quad_pos = s.gl.GetAttribLocation(prog, "pos");
        s.quad_uv = s.gl.GetAttribLocation(prog, "uv");
    }
    if (s.quad_pos >= 0) {
        s.gl.VertexAttribPointer((GLuint)s.quad_pos, 2, GL_FLOAT, 0, 0, kQuadPos);
        s.gl.EnableVertexAttribArray((GLuint)s.quad_pos);
    }
    if (s.quad_uv >= 0) {
        s.gl.VertexAttribPointer((GLuint)s.quad_uv, 2, GL_FLOAT, 0, 0, kQuadUv);
        s.gl.EnableVertexAttribArray((GLuint)s.quad_uv);
    }
    s.gl.DrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

GLenum gl_drain(gl_state& s)
{
    GLenum first = GL_NO_ERROR;
    for (int i = 0; i < 32; i++) {
        GLenum e = s.gl.GetError();
        if (e == GL_NO_ERROR)
            break;
        if (first == GL_NO_ERROR)
            first = e;
    }
    return first;
}

GLuint make_tex(gl_state& s, int w, int h, GLenum filter, const void* data, GLenum fmt)
{
    GLuint t;
    s.gl.GenTextures(1, &t);
    s.gl.BindTexture(GL_TEXTURE_2D, t);
    s.gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, (GLint)filter);
    s.gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, (GLint)filter);
    s.gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    s.gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    s.gl.TexImage2D(GL_TEXTURE_2D, 0, (GLint)fmt, w, h, 0, fmt, GL_UNSIGNED_BYTE, data);
    return t;
}

GLuint make_target(gl_state& s, int w, int h, GLuint* tex)
{
    GLuint t = make_tex(s, w, h, GL_NEAREST, nullptr, GL_RGBA);
    GLuint fb;
    s.gl.GenFramebuffers(1, &fb);
    s.gl.BindFramebuffer(GL_FRAMEBUFFER, fb);
    s.gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t, 0);
    *tex = t;
    return fb;
}

const char* kVsCopy = "attribute vec2 pos;\n"
                      "attribute vec2 uv;\n"
                      "varying mediump vec2 v;\n"
                      "void main() { v = uv; gl_Position = vec4(pos, 0.0, 1.0); }\n";

const char* kFsCopy = "precision mediump float;\n"
                      "uniform sampler2D s;\n"
                      "varying mediump vec2 v;\n"
                      "void main() { gl_FragColor = texture2D(s, v); }\n";

void print_sysfs(const char* key, const char* path)
{
    char buf[64];
    int fd = open(path, O_RDONLY);
    ssize_t r = fd >= 0 ? read(fd, buf, sizeof buf - 1) : -1;
    int err = errno;
    if (fd >= 0)
        close(fd);
    if (r < 0) {
        printf("%s %s read fail %s\n", g_tag, key, strerror(err));
        return;
    }
    while (r > 0 && (buf[r - 1] == '\n' || buf[r - 1] == '\r'))
        r--;
    buf[r] = 0;
    printf("%s %s %s\n", g_tag, key, buf);
}

int p1(gl_state& s)
{
    int fb = open("/dev/graphics/fb0", O_RDONLY);
    if (fb >= 0) {
        fb_var_screeninfo var;
        fb_fix_screeninfo fix;
        int rv = ioctl(fb, FBIOGET_VSCREENINFO, &var);
        int rf = ioctl(fb, FBIOGET_FSCREENINFO, &fix);
        if (rv == 0)
            printf("P1 var %ux%u virtual %ux%u offset %u,%u bpp %u grayscale %u r %u/%u/%u g %u/%u/%u b %u/%u/%u "
                   "t %u/%u/%u nonstd %u activate %u height %u width %u accel_flags %u pixclock %u left %u right %u "
                   "upper %u lower %u hsync %u vsync %u sync %u vmode %u rotate %u colorspace %u\n",
                   var.xres, var.yres, var.xres_virtual, var.yres_virtual, var.xoffset, var.yoffset,
                   var.bits_per_pixel, var.grayscale, var.red.offset, var.red.length, var.red.msb_right,
                   var.green.offset, var.green.length, var.green.msb_right, var.blue.offset, var.blue.length,
                   var.blue.msb_right, var.transp.offset, var.transp.length, var.transp.msb_right, var.nonstd,
                   var.activate, var.height, var.width, var.accel_flags, var.pixclock, var.left_margin,
                   var.right_margin, var.upper_margin, var.lower_margin, var.hsync_len, var.vsync_len, var.sync,
                   var.vmode, var.rotate, var.colorspace);
        else
            printf("P1 vscreeninfo fail %s\n", strerror(errno));
        if (rf == 0)
            printf("P1 fix id %.16s smem_len %u line_length %u type %u visual %u xpanstep %u ypanstep %u ywrapstep "
                   "%u accel %u\n",
                   fix.id, fix.smem_len, fix.line_length, fix.type, fix.visual, fix.xpanstep, fix.ypanstep,
                   fix.ywrapstep, fix.accel);
        else
            printf("P1 fscreeninfo fail %s\n", strerror(errno));
        close(fb);
    } else {
        printf("P1 fb open fail %s\n", strerror(errno));
    }

    printf("P1 egl vendor '%s' version '%s' apis '%s'\n", s.egl.QueryString(s.dpy, EGL_VENDOR),
           s.egl.QueryString(s.dpy, EGL_VERSION), s.egl.QueryString(s.dpy, EGL_CLIENT_APIS));
    printf("P1 egl extensions '%s'\n", s.egl.QueryString(s.dpy, EGL_EXTENSIONS));

    EGLint total = 0;
    s.egl.GetConfigs(s.dpy, nullptr, 0, &total);
    printf("P1 configs total %d\n", total);
    if (total > 0) {
        EGLConfig* cfgs = (EGLConfig*)malloc((size_t)total * sizeof(EGLConfig));
        EGLint got = 0;
        if (cfgs && s.egl.GetConfigs(s.dpy, cfgs, total, &got)) {
            const struct {
                const char* name;
                EGLint attr;
            } a[] = {{"id", EGL_CONFIG_ID},         {"buf", EGL_BUFFER_SIZE},   {"r", EGL_RED_SIZE},
                     {"g", EGL_GREEN_SIZE},         {"b", EGL_BLUE_SIZE},       {"a", EGL_ALPHA_SIZE},
                     {"depth", EGL_DEPTH_SIZE},     {"stencil", EGL_STENCIL_SIZE}, {"samples", EGL_SAMPLES},
                     {"surf", EGL_SURFACE_TYPE},    {"rend", EGL_RENDERABLE_TYPE}, {"visid", EGL_NATIVE_VISUAL_ID},
                     {"natrend", EGL_NATIVE_RENDERABLE}};
            for (EGLint i = 0; i < got; i++) {
                char line[256];
                int n = snprintf(line, sizeof line, "P1 config");
                for (unsigned k = 0; k < sizeof a / sizeof a[0] && n < (int)sizeof line; k++) {
                    EGLint v = 0;
                    s.egl.GetConfigAttrib(s.dpy, cfgs[i], a[k].attr, &v);
                    n += snprintf(line + n, sizeof line - n, " %s %d", a[k].name, v);
                }
                printf("%s\n", line);
            }
        }
        free(cfgs);
    }

    EGLint picked = 0;
    s.egl.GetConfigAttrib(s.dpy, s.cfg, EGL_CONFIG_ID, &picked);
    printf("P1 window config id %d for fbdev_window %dx%d es2\n", picked, kScreenW, kScreenH);

    printf("P1 gl vendor '%s' renderer '%s' version '%s' glsl '%s'\n", s.gl.GetString(GL_VENDOR),
           s.gl.GetString(GL_RENDERER), s.gl.GetString(GL_VERSION), s.gl.GetString(GL_SHADING_LANGUAGE_VERSION));
    printf("P1 gl extensions '%s'\n", s.gl.GetString(GL_EXTENSIONS));

    const struct {
        const char* stage;
        GLenum type;
    } stages[] = {{"vertex", GL_VERTEX_SHADER}, {"fragment", GL_FRAGMENT_SHADER}};
    const struct {
        const char* name;
        GLenum type;
    } prec[] = {{"low_float", GL_LOW_FLOAT},   {"medium_float", GL_MEDIUM_FLOAT}, {"high_float", GL_HIGH_FLOAT},
                {"low_int", GL_LOW_INT},       {"medium_int", GL_MEDIUM_INT},     {"high_int", GL_HIGH_INT}};
    for (auto& st : stages)
        for (auto& pr : prec) {
            GLint range[2] = {0, 0}, precision = 0;
            s.gl.GetShaderPrecisionFormat(st.type, pr.type, range, &precision);
            printf("P1 precision %s %s range %d %d precision %d\n", st.stage, pr.name, range[0], range[1], precision);
        }
    {
        GLint range[2] = {0, 0}, precision = 0;
        s.gl.GetShaderPrecisionFormat(GL_FRAGMENT_SHADER, GL_HIGH_FLOAT, range, &precision);
        bool zero = range[0] == 0 && range[1] == 0 && precision == 0;
        printf("P1 fragment high_float zero %s\n", zero ? "yes" : "no");
    }

    const struct {
        const char* name;
        GLenum e;
        int n;
    } maxes[] = {{"max_texture_size", GL_MAX_TEXTURE_SIZE, 1},
                 {"max_varying_vectors", GL_MAX_VARYING_VECTORS, 1},
                 {"max_vertex_uniform_vectors", GL_MAX_VERTEX_UNIFORM_VECTORS, 1},
                 {"max_fragment_uniform_vectors", GL_MAX_FRAGMENT_UNIFORM_VECTORS, 1},
                 {"max_texture_image_units", GL_MAX_TEXTURE_IMAGE_UNITS, 1},
                 {"max_renderbuffer_size", GL_MAX_RENDERBUFFER_SIZE, 1},
                 {"max_viewport_dims", GL_MAX_VIEWPORT_DIMS, 2}};
    for (auto& m : maxes) {
        GLint v[2] = {0, 0};
        s.gl.GetIntegerv(m.e, v);
        if (m.n == 2)
            printf("P1 %s %d %d\n", m.name, v[0], v[1]);
        else
            printf("P1 %s %d\n", m.name, v[0]);
    }
    list_fds("after_strings");
    int nenv = 0;
    for (char** e = environ; e && *e; e++)
        if (strncmp(*e, "MALI_", 5) == 0 || strncmp(*e, "FRAMEBUFFER=", 12) == 0 || strncmp(*e, "LD_", 3) == 0) {
            printf("P1 env %s\n", *e);
            nenv++;
        }
    printf("P1 env matched %d\n", nenv);
    print_sysfs("cpu0 scaling_cur_freq", "/sys/devices/system/cpu/cpu0/cpufreq/scaling_cur_freq");
    print_sysfs("cpu0 scaling_max_freq", "/sys/devices/system/cpu/cpu0/cpufreq/scaling_max_freq");
    printf("P1 gl_err 0x%x egl_err 0x%x\n", s.gl.GetError(), s.egl.GetError());
    return 0;
}

bool p2_compile(gl_state& s, const char* key, const char* src, bool* no_high)
{
    GLuint sh = s.gl.CreateShader(GL_FRAGMENT_SHADER);
    s.gl.ShaderSource(sh, 1, &src, nullptr);
    s.gl.CompileShader(sh);
    GLint ok = 0;
    s.gl.GetShaderiv(sh, GL_COMPILE_STATUS, &ok);
    char* log = info_log(s, sh, false);
    printf("P2 %s compile %s log '%s'\n", key, ok ? "ok" : "fail", log ? log : "");
    if (no_high)
        *no_high = log && strstr(log, "no_high");
    free(log);
    return ok != 0;
}

int p2(gl_state& s)
{
    const char* fs_plain = "precision highp float;\n"
                           "void main() { gl_FragColor = vec4(1.0); }\n";
    p2_compile(s, "highp_float", fs_plain, nullptr);

    const char* fs_guard = "#ifdef GL_FRAGMENT_PRECISION_HIGH\n"
                           "precision highp float;\n"
                           "#else\n"
                           "precision mediump float;\n"
                           "#endif\n"
                           "void main() {\n"
                           "#ifdef GL_FRAGMENT_PRECISION_HIGH\n"
                           "  gl_FragColor = vec4(1.0);\n"
                           "#else\n"
                           "  gl_FragColor = vec4(0.5);\n"
                           "#endif\n"
                           "}\n";
    p2_compile(s, "guarded", fs_guard, nullptr);

    const char* fs_macro = "#ifndef GL_FRAGMENT_PRECISION_HIGH\n"
                           "#error no_high\n"
                           "#endif\n"
                           "precision mediump float;\n"
                           "void main() { gl_FragColor = vec4(1.0); }\n";
    bool no_high = false;
    bool has_macro = p2_compile(s, "macro", fs_macro, &no_high);
    printf("P2 macro defined %s\n", has_macro ? "yes" : no_high ? "no" : "unknown");
    printf("P2 gl_err 0x%x\n", s.gl.GetError());
    return 0;
}

int ion_open()
{
    int fd = open("/dev/ion", O_RDWR);
    if (fd < 0)
        printf("%s ion open fail %s\n", g_tag, strerror(errno));
    return fd;
}

int ion_alloc(int ion, size_t len, unsigned mask, unsigned flags, int* handle)
{
    ion_allocation_data a = {};
    a.len = len;
    a.align = 4096;
    a.heap_id_mask = mask;
    a.flags = flags;
    a.handle = 0;
    if (ioctl(ion, ION_IOC_ALLOC, &a) != 0)
        return -1;
    *handle = a.handle;
    return 0;
}

int ion_share(int ion, int handle)
{
    ion_fd_data f = {};
    f.handle = handle;
    f.fd = -1;
    if (ioctl(ion, ION_IOC_SHARE, &f) != 0)
        return -1;
    return f.fd;
}

void ion_free(int ion, int handle)
{
    ion_handle_data h = {};
    h.handle = handle;
    ioctl(ion, ION_IOC_FREE, &h);
}

int ion_cache_sync(int ion, int handle, void* va, unsigned size, int type)
{
    ion_sys_data_t d = {};
    d.sys_cmd = ION_SYS_CACHE_SYNC;
    d.u.cache_sync_param.handle = (void*)(intptr_t)handle;
    d.u.cache_sync_param.va = (unsigned)(uintptr_t)va;
    d.u.cache_sync_param.size = size;
    d.u.cache_sync_param.sync_type = type;
    ion_custom_data c = {};
    c.cmd = ION_CMD_SYSTEM;
    c.arg = (unsigned long)(uintptr_t)&d;
    return ioctl(ion, ION_IOC_CUSTOM, &c);
}

int64_t raster_rmw(uint32_t* p, int px)
{
    int64_t t0 = now_ns();
    for (int i = 0; i < px; i++)
        p[i] = (p[i] + 0x01010101u) ^ 0x80u;
    return now_ns() - t0;
}

int p3_ion(gl_state&)
{
    int ion = ion_open();
    if (ion < 0)
        return 1;
    const struct {
        const char* name;
        unsigned mask;
    } heaps[] = {{"system_contig_id1", 1u << 1}, {"carveout_id2", 1u << 2}, {"mm_id10", 1u << 10},
                 {"mm_carveout_id11", 1u << 11}};
    for (auto& h : heaps) {
        int handle = 0;
        int r = ion_alloc(ion, 4096, h.mask, 0, &handle);
        printf("P3a heap %s mask 0x%x alloc %s %s\n", h.name, h.mask, r == 0 ? "ok" : "fail",
               r == 0 ? "" : strerror(errno));
        if (r == 0)
            ion_free(ion, handle);
    }

    const size_t len = (size_t)kBufW * kBufH * 4;
    const int px = kBufW * kBufH;
    const unsigned mm = 1u << 10;
    const struct {
        const char* name;
        unsigned flags;
    } modes[] = {{"uncached", 0}, {"cached_needs_sync", ION_FLAG_CACHED | ION_FLAG_CACHED_NEEDS_SYNC}};
    for (auto& m : modes) {
        int handle = 0;
        if (ion_alloc(ion, len, mm, m.flags, &handle) != 0) {
            printf("P3a %s alloc fail %s\n", m.name, strerror(errno));
            continue;
        }
        int fd = ion_share(ion, handle);
        if (fd < 0) {
            printf("P3a %s share fail %s\n", m.name, strerror(errno));
            ion_free(ion, handle);
            continue;
        }
        void* map = mmap(nullptr, len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        if (map == MAP_FAILED) {
            printf("P3a %s mmap fail %s\n", m.name, strerror(errno));
            close(fd);
            ion_free(ion, handle);
            continue;
        }
        printf("P3a %s alloc ok handle %d fd %d map ok\n", m.name, handle, fd);
        uint32_t* p = (uint32_t*)map;
        for (int i = 0; i < px; i++)
            p[i] = 0xFF000000u | (unsigned)i;
        bool cached = m.flags != 0;
        if (cached) {
            int cs = ion_cache_sync(ion, handle, map, (unsigned)len, ION_CACHE_FLUSH_BY_RANGE);
            printf("P3a %s flush_by_range rc %d %s\n", m.name, cs, cs ? strerror(errno) : "");
            cs = ion_cache_sync(ion, handle, map, (unsigned)len, ION_CACHE_CLEAN_BY_RANGE);
            printf("P3a %s clean_by_range rc %d %s\n", m.name, cs, cs ? strerror(errno) : "");
            cs = ion_cache_sync(ion, handle, map, (unsigned)len, ION_CACHE_INVALID_BY_RANGE);
            printf("P3a %s invalid_by_range rc %d %s\n", m.name, cs, cs ? strerror(errno) : "");
        }
        int64_t t[20];
        for (int i = 0; i < 20; i++) {
            if (cached)
                ion_cache_sync(ion, handle, map, (unsigned)len, ION_CACHE_INVALID_BY_RANGE);
            t[i] = raster_rmw(p, px);
        }
        char key[48];
        snprintf(key, sizeof key, "raster %s", m.name);
        stat_ms(key, t, 20);
        munmap(map, len);
        close(fd);
        ion_free(ion, handle);
    }
    close(ion);
    return 0;
}

void fill_pixmap(fbdev_pixmap* pm, unsigned short* data, unsigned flags)
{
    pm->height = (unsigned)kBufH;
    pm->width = (unsigned)kBufW;
    pm->bytes_per_pixel = 4;
    pm->buffer_size = 32;
    pm->red_size = 8;
    pm->green_size = 8;
    pm->blue_size = 8;
    pm->alpha_size = 8;
    pm->luminance_size = 0;
    pm->flags = flags;
    pm->data = data;
    pm->format = 0;
}

int p3_bad(gl_state& s, unsigned flags, const char* form, const char* want, EGLint want_err)
{
    if (!s.egl.CreateImageKHR) {
        printf("%s no eglCreateImageKHR\n", g_tag);
        return 1;
    }
    const EGLint attr[] = {EGL_IMAGE_PRESERVED_KHR, EGL_TRUE, EGL_NONE};
    int ion = ion_open();
    int handle = 0, fd = -1;
    const size_t len = (size_t)kBufW * kBufH * 4;
    if (ion >= 0 && ion_alloc(ion, len, 1u << 10, 0, &handle) == 0)
        fd = ion_share(ion, handle);

    int fdbox = fd;
    fbdev_pixmap pm;
    fill_pixmap(&pm, (unsigned short*)&fdbox, flags);
    EGLImageKHR img =
        s.egl.CreateImageKHR(s.dpy, (EGLContext) nullptr, EGL_NATIVE_PIXMAP_KHR, (EGLClientBuffer)&pm, attr);
    printf("%s %s pixmap fd %d image %p err 0x%x %s 0x%x\n", g_tag, form, fd, img, s.egl.GetError(), want, want_err);
    if (img && s.egl.DestroyImageKHR)
        s.egl.DestroyImageKHR(s.dpy, img);

    if (fd >= 0)
        close(fd);
    if (ion >= 0 && handle)
        ion_free(ion, handle);
    if (ion >= 0)
        close(ion);
    return 0;
}

int p3b_dmabuf(gl_state& s)
{
    return p3_bad(s, FBDEV_PIXMAP_DMA_BUF, "dma_buf", "expected_bad_parameter", EGL_BAD_PARAMETER);
}

int p3b_ump(gl_state& s) { return p3_bad(s, FBDEV_PIXMAP_SUPPORTS_UMP, "ump", "expected_bad_alloc", EGL_BAD_ALLOC); }

int p3_plain(gl_state& s)
{
    if (!s.egl.CreateImageKHR || !s.gl.EGLImageTargetTexture2DOES) {
        printf("P3c missing image entry points\n");
        return 1;
    }
    int ion = ion_open();
    if (ion < 0)
        return 1;
    const size_t len = (size_t)kBufW * kBufH * 4;
    const int px = kBufW * kBufH;
    int handle = 0;
    if (ion_alloc(ion, len, 1u << 10, 0, &handle) != 0) {
        printf("P3c alloc fail %s\n", strerror(errno));
        close(ion);
        return 1;
    }
    int fd = ion_share(ion, handle);
    void* map = fd >= 0 ? mmap(nullptr, len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0) : MAP_FAILED;
    if (map == MAP_FAILED) {
        printf("P3c share or mmap fail %s\n", strerror(errno));
        if (fd >= 0)
            close(fd);
        ion_free(ion, handle);
        close(ion);
        return 1;
    }
    uint32_t* p = (uint32_t*)map;
    for (int i = 0; i < px; i++)
        p[i] = 0xFF555555u;

    const EGLint attr[] = {EGL_IMAGE_PRESERVED_KHR, EGL_TRUE, EGL_NONE};
    fbdev_pixmap pm;
    fill_pixmap(&pm, (unsigned short*)map, FBDEV_PIXMAP_DEFAULT);
    EGLImageKHR img =
        s.egl.CreateImageKHR(s.dpy, (EGLContext) nullptr, EGL_NATIVE_PIXMAP_KHR, (EGLClientBuffer)&pm, attr);
    printf("P3c plain pixmap image %p err 0x%x\n", img, s.egl.GetError());
    if (!img) {
        munmap(map, len);
        close(fd);
        ion_free(ion, handle);
        close(ion);
        return 0;
    }
    GLenum tpre = gl_drain(s);
    GLuint tex;
    s.gl.GenTextures(1, &tex);
    s.gl.BindTexture(GL_TEXTURE_2D, tex);
    s.gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    s.gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    s.gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    s.gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    s.gl.EGLImageTargetTexture2DOES(GL_TEXTURE_2D, img);
    printf("P3c image_target_texture pre_err 0x%x gl_err 0x%x\n", tpre, s.gl.GetError());
    GLuint ifbo;
    s.gl.GenFramebuffers(1, &ifbo);
    s.gl.BindFramebuffer(GL_FRAMEBUFFER, ifbo);
    s.gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
    GLenum ist = s.gl.CheckFramebufferStatus(GL_FRAMEBUFFER);
    printf("P3c image fbo status 0x%x complete %s\n", ist, ist == GL_FRAMEBUFFER_COMPLETE ? "yes" : "no");
    GLuint fbtex;
    GLuint fbo = make_target(s, kBufW, kBufH, &fbtex);
    GLenum st = s.gl.CheckFramebufferStatus(GL_FRAMEBUFFER);
    printf("P3c readback fbo status 0x%x complete %s\n", st, st == GL_FRAMEBUFFER_COMPLETE ? "yes" : "no");

    GLuint prog;
    if (make_program(s, kVsCopy, kFsCopy, &prog)) {
        s.gl.UseProgram(prog);
        s.gl.Viewport(0, 0, kBufW, kBufH);
        s.gl.BindFramebuffer(GL_FRAMEBUFFER, fbo);
        s.gl.ActiveTexture(GL_TEXTURE0);
        s.gl.BindTexture(GL_TEXTURE_2D, tex);
        s.gl.Uniform1i(s.gl.GetUniformLocation(prog, "s"), 0);
        s.gl.Clear(GL_COLOR_BUFFER_BIT);
        draw_quad(s, prog);
        s.gl.Finish();
        uint32_t* back = (uint32_t*)malloc(len);
        if (back) {
            s.gl.ReadPixels(0, 0, kBufW, kBufH, GL_RGBA, GL_UNSIGNED_BYTE, back);
            int match = 0;
            for (int i = 0; i < px; i++)
                match += (back[i] & 0xFFFFFF) == 0x555555;
            printf("P3c sample at creation matched_px %d of %d first 0x%08x\n", match, px, back[0]);
            for (int i = 0; i < px; i++)
                p[i] = 0xFFAAAAAAu;
            s.gl.Clear(GL_COLOR_BUFFER_BIT);
            draw_quad(s, prog);
            s.gl.Finish();
            s.gl.ReadPixels(0, 0, kBufW, kBufH, GL_RGBA, GL_UNSIGNED_BYTE, back);
            int newmatch = 0;
            for (int i = 0; i < px; i++)
                newmatch += (back[i] & 0xFFFFFF) == 0xAAAAAA;
            printf("P3c cpu write after creation shown_in_gpu_sample %s matched_px %d of %d first 0x%08x\n",
                   newmatch > px / 2 ? "yes" : "no", newmatch, px, back[0]);
            free(back);
        }
    }
    GLenum cpre = gl_drain(s);
    s.gl.BindFramebuffer(GL_FRAMEBUFFER, ifbo);
    s.gl.Viewport(0, 0, kBufW, kBufH);
    s.gl.ClearColor(0.2f, 0.2f, 0.2f, 1.0f);
    s.gl.Clear(GL_COLOR_BUFFER_BIT);
    s.gl.Finish();
    printf("P3c image fbo clear pre_err 0x%x gl_err 0x%x\n", cpre, s.gl.GetError());
    int shown = 0;
    for (int i = 0; i < px; i++)
        shown += p[i] == 0xFF333333u;
    printf("P3c gpu render into image fbo shown_in_cpu_read %s matched_words %d of %d first 0x%08x\n",
           shown > px / 2 ? "yes" : "no", shown, px, p[0]);
    s.gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
    s.gl.DeleteFramebuffers(1, &ifbo);
    s.gl.DeleteFramebuffers(1, &fbo);
    s.gl.DeleteTextures(1, &fbtex);
    s.gl.DeleteTextures(1, &tex);
    if (s.egl.DestroyImageKHR)
        s.egl.DestroyImageKHR(s.dpy, img);
    munmap(map, len);
    close(fd);
    ion_free(ion, handle);
    close(ion);
    printf("P3c gl_err 0x%x\n", s.gl.GetError());
    return 0;
}

const char* kVsP4 = "attribute vec2 pos;\n"
                    "attribute vec2 uv;\n"
                    "uniform highp vec2 uoff;\n"
                    "varying mediump vec2 v;\n"
                    "varying mediump vec2 vq;\n"
                    "void main() { v = uv + uoff; vq = uv; gl_Position = vec4(pos, 0.0, 1.0); }\n";

const char* kFsP4a = "precision mediump float;\n"
                     "uniform sampler2D s;\n"
                     "varying mediump vec2 v;\n"
                     "void main() { gl_FragColor = texture2D(s, v); }\n";

const char* kFsP4b = "precision mediump float;\n"
                     "uniform sampler2D s;\n"
                     "uniform mediump vec4 bounds;\n"
                     "varying mediump vec2 v;\n"
                     "void main() { gl_FragColor = texture2D(s, clamp(v, bounds.xy, bounds.zw)); }\n";

const char* kFsP4c = "precision mediump float;\n"
                     "uniform sampler2D s;\n"
                     "uniform mediump vec2 fscale;\n"
                     "uniform mediump vec2 foff;\n"
                     "varying mediump vec2 vq;\n"
                     "void main() { gl_FragColor = texture2D(s, vq * fscale + foff); }\n";

float absf(float x) { return x < 0 ? -x : x; }

int ffloor(float x)
{
    int i = (int)x;
    return x < (float)i ? i - 1 : i;
}

unsigned sample_channel(const uint32_t* tex, int x, int y, int ch)
{
    x = iclamp(x, 0, kBufW - 1);
    y = iclamp(y, 0, kBufH - 1);
    return tex[(size_t)y * kBufW + x] >> (ch * 8) & 0xFF;
}

void p4_nearest(gl_state& s, GLuint prog, GLuint fbo, uint32_t* back, const char* vname)
{
    s.gl.UseProgram(prog);
    GLint uo = s.gl.GetUniformLocation(prog, "uoff");
    if (uo >= 0)
        s.gl.Uniform2f(uo, 0, 0);
    GLint fo = s.gl.GetUniformLocation(prog, "foff");
    if (fo >= 0)
        s.gl.Uniform2f(fo, 0, 0);
    GLint ub = s.gl.GetUniformLocation(prog, "bounds");
    if (ub >= 0)
        s.gl.Uniform4f(ub, 0.5f / kBufW, 0.5f / kBufH, (kBufW - 0.5f) / kBufW, (kBufH - 0.5f) / kBufH);
    s.gl.BindFramebuffer(GL_FRAMEBUFFER, fbo);
    s.gl.Viewport(0, 0, kBufW, kBufH);
    s.gl.Clear(GL_COLOR_BUFFER_BIT);
    draw_quad(s, prog);
    s.gl.Finish();
    s.gl.ReadPixels(0, 0, kBufW, kBufH, GL_RGBA, GL_UNSIGNED_BYTE, back);
    int diff = 0, worst_row = -1, worst_col = -1, rowmax = 0, colmax = 0;
    int* rowc = (int*)calloc((size_t)kBufH, sizeof(int));
    int* colc = (int*)calloc((size_t)kBufW, sizeof(int));
    for (int y = 0; y < kBufH; y++)
        for (int x = 0; x < kBufW; x++) {
            int tx, ty;
            decode_texel(back[(size_t)y * kBufW + x], &tx, &ty);
            if (tx != x || ty != y) {
                diff++;
                if (rowc)
                    rowc[y]++;
                if (colc)
                    colc[x]++;
            }
        }
    if (rowc)
        for (int y = 0; y < kBufH; y++)
            if (rowc[y] > rowmax) {
                rowmax = rowc[y];
                worst_row = y;
            }
    if (colc)
        for (int x = 0; x < kBufW; x++)
            if (colc[x] > colmax) {
                colmax = colc[x];
                worst_col = x;
            }
    printf("%s nearest %s mismatch_px %d worst_row %d count %d worst_col %d count %d\n", g_tag, vname, diff,
           worst_row, rowmax, worst_col, colmax);
    free(rowc);
    free(colc);
}

void p4_linear_axis(gl_state& s, GLuint prog, GLuint fbo, uint32_t* tex_data, uint32_t* back, const char* vname,
                    bool axis_x)
{
    s.gl.UseProgram(prog);
    GLint uo = s.gl.GetUniformLocation(prog, "uoff");
    GLint fo = s.gl.GetUniformLocation(prog, "foff");
    GLint ub = s.gl.GetUniformLocation(prog, "bounds");
    if (ub >= 0)
        s.gl.Uniform4f(ub, -1.0f, -1.0f, 2.0f, 2.0f);
    float worst_fp32 = 0, worst_h = 0;
    int over1_fp32 = 0, over1_h = 0;
    for (int k = 0; k < 16; k++) {
        float o = (float)k / 16.0f;
        float ox = axis_x ? o / kBufW : 0.0f, oy = axis_x ? 0.0f : o / kBufH;
        if (fo >= 0) {
            s.gl.Uniform2f(fo, ox, oy);
            if (uo >= 0)
                s.gl.Uniform2f(uo, 0, 0);
        } else if (uo >= 0) {
            s.gl.Uniform2f(uo, ox, oy);
        }
        s.gl.BindFramebuffer(GL_FRAMEBUFFER, fbo);
        s.gl.Viewport(0, 0, kBufW, kBufH);
        s.gl.Clear(GL_COLOR_BUFFER_BIT);
        draw_quad(s, prog);
        s.gl.Finish();
        s.gl.ReadPixels(0, 0, kBufW, kBufH, GL_RGBA, GL_UNSIGNED_BYTE, back);
        for (int y = 0; y < kBufH; y++)
            for (int x = 0; x < kBufW; x++) {
                float un = axis_x ? (x + 0.5f + o) / kBufW : (x + 0.5f) / kBufW;
                float vn = axis_x ? (y + 0.5f) / kBufH : (y + 0.5f + o) / kBufH;
                float txf = un * kBufW - 0.5f;
                float tyf = vn * kBufH - 0.5f;
                int fx = ffloor(txf), fy = ffloor(tyf);
                float wx = txf - fx, wy = tyf - fy;
                float uh = half_round(un), vh = half_round(vn);
                float txh = uh * kBufW - 0.5f, tyh = vh * kBufH - 0.5f;
                int hx = ffloor(txh), hy = ffloor(tyh);
                float whx = txh - hx, why = tyh - hy;
                for (int ch = 0; ch < 3; ch++) {
                    int c00 = (int)(sample_channel(tex_data, fx, fy, ch));
                    int c10 = (int)(sample_channel(tex_data, fx + 1, fy, ch));
                    int c01 = (int)(sample_channel(tex_data, fx, fy + 1, ch));
                    int c11 = (int)(sample_channel(tex_data, fx + 1, fy + 1, ch));
                    float top = c00 * (1 - wx) + c10 * wx;
                    float bot = c01 * (1 - wx) + c11 * wx;
                    float exact = top * (1 - wy) + bot * wy;
                    int h00 = (int)(sample_channel(tex_data, hx, hy, ch));
                    int h10 = (int)(sample_channel(tex_data, hx + 1, hy, ch));
                    int h01 = (int)(sample_channel(tex_data, hx, hy + 1, ch));
                    int h11 = (int)(sample_channel(tex_data, hx + 1, hy + 1, ch));
                    float htop = h00 * (1 - whx) + h10 * whx;
                    float hbot = h01 * (1 - whx) + h11 * whx;
                    float model = htop * (1 - why) + hbot * why;
                    int got = (int)(back[(size_t)y * kBufW + x] >> (ch * 8) & 0xFF);
                    float ef = absf((float)got - exact);
                    float eh = absf((float)got - model);
                    if (ef > worst_fp32)
                        worst_fp32 = ef;
                    if (eh > worst_h)
                        worst_h = eh;
                    if (ef > 1.0f)
                        over1_fp32++;
                    if (eh > 1.0f)
                        over1_h++;
                }
            }
    }
    printf("%s linear %s axis %s max_err_fp32 %.2f over1_fp32 %d max_err_binary16 %.2f over1_binary16 %d\n", g_tag,
           vname, axis_x ? "x" : "y", worst_fp32, over1_fp32, worst_h, over1_h);
}

int p4_variant(gl_state& s, const char* vname, const char* fs)
{
    const int px = kBufW * kBufH;
    uint32_t* tex = (uint32_t*)malloc((size_t)px * 4);
    uint32_t* back = (uint32_t*)malloc((size_t)px * 4);
    if (!tex || !back) {
        printf("%s alloc fail\n", g_tag);
        free(tex);
        free(back);
        return 1;
    }
    for (int y = 0; y < kBufH; y++)
        for (int x = 0; x < kBufW; x++)
            tex[(size_t)y * kBufW + x] = encode_texel(x, y);

    GLuint tn = make_tex(s, kBufW, kBufH, GL_NEAREST, tex, GL_RGBA);
    GLuint tl = make_tex(s, kBufW, kBufH, GL_LINEAR, tex, GL_RGBA);
    GLuint fbtex;
    GLuint fbo = make_target(s, kBufW, kBufH, &fbtex);

    GLuint prog;
    if (make_program(s, kVsP4, fs, &prog)) {
        s.gl.UseProgram(prog);
        s.gl.ActiveTexture(GL_TEXTURE0);
        s.gl.BindTexture(GL_TEXTURE_2D, tn);
        s.gl.Uniform1i(s.gl.GetUniformLocation(prog, "s"), 0);
        GLint us = s.gl.GetUniformLocation(prog, "fscale");
        if (us >= 0)
            s.gl.Uniform2f(us, 1.0f, 1.0f);
        p4_nearest(s, prog, fbo, back, vname);
        s.gl.BindTexture(GL_TEXTURE_2D, tl);
        p4_linear_axis(s, prog, fbo, tex, back, vname, true);
        p4_linear_axis(s, prog, fbo, tex, back, vname, false);
    } else {
        printf("%s %s program fail\n", g_tag, vname);
    }
    s.gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
    s.gl.DeleteFramebuffers(1, &fbo);
    s.gl.DeleteTextures(1, &fbtex);
    s.gl.DeleteTextures(1, &tn);
    s.gl.DeleteTextures(1, &tl);
    free(tex);
    free(back);
    printf("%s gl_err 0x%x\n", g_tag, s.gl.GetError());
    return 0;
}

int p4a(gl_state& s) { return p4_variant(s, "straight", kFsP4a); }

int p4b(gl_state& s) { return p4_variant(s, "clamp", kFsP4b); }

int p4c(gl_state& s) { return p4_variant(s, "computed", kFsP4c); }

int p5(gl_state& s)
{
    const int px = kBufW * kBufH;
    uint32_t* slot = (uint32_t*)malloc((size_t)px * 4);
    if (!slot) {
        printf("P5 alloc fail\n");
        return 1;
    }
    for (int i = 0; i < px; i++)
        slot[i] = 0xFF000000u | (unsigned)(i * 2654435761u >> 8);
    GLuint tex = make_tex(s, kBufW, kBufH, GL_LINEAR, slot, GL_RGBA);

    int64_t up[200];
    for (int i = 0; i < 200; i++) {
        s.gl.BindTexture(GL_TEXTURE_2D, tex);
        int64_t t0 = now_ns();
        s.gl.TexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, kBufW, kBufH, GL_RGBA, GL_UNSIGNED_BYTE, slot);
        s.gl.Finish();
        up[i] = now_ns() - t0;
    }
    stat_ms("texsubimage rgba", up, 200);

    const char* ext = (const char*)s.gl.GetString(GL_EXTENSIONS);
    bool bgra = ext && strstr(ext, "GL_EXT_texture_format_BGRA8888");
    printf("P5 bgra_supported %s\n", bgra ? "yes" : "no");
    if (bgra) {
        GLenum pre = gl_drain(s);
        GLuint tb = make_tex(s, kBufW, kBufH, GL_LINEAR, slot, GL_BGRA_EXT);
        GLenum te = s.gl.GetError();
        printf("P5 bgra tex pre_err 0x%x err 0x%x\n", pre, te);
        if (te == GL_NO_ERROR) {
            int64_t ub[200];
            for (int i = 0; i < 200; i++) {
                s.gl.BindTexture(GL_TEXTURE_2D, tb);
                int64_t t0 = now_ns();
                s.gl.TexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, kBufW, kBufH, GL_BGRA_EXT, GL_UNSIGNED_BYTE, slot);
                s.gl.Finish();
                ub[i] = now_ns() - t0;
            }
            stat_ms("texsubimage bgra", ub, 200);
        }
        s.gl.DeleteTextures(1, &tb);
    }

    GLuint prog;
    int late = 0;
    if (make_program(s, kVsCopy, kFsCopy, &prog)) {
        s.gl.UseProgram(prog);
        s.gl.Uniform1i(s.gl.GetUniformLocation(prog, "s"), 0);
        s.gl.ActiveTexture(GL_TEXTURE0);
        s.gl.BindTexture(GL_TEXTURE_2D, tex);
        s.gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
        s.gl.Viewport(0, 0, kScreenW, kScreenH);
        s.egl.SwapInterval(s.dpy, 1);
        int64_t frame[200];
        for (int i = 0; i < 200; i++) {
            int64_t t0 = now_ns();
            s.gl.TexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, kBufW, kBufH, GL_RGBA, GL_UNSIGNED_BYTE, slot);
            draw_quad(s, prog);
            s.egl.SwapBuffers(s.dpy, s.surf);
            frame[i] = now_ns() - t0;
            if (frame[i] > 16670000LL)
                late++;
        }
        stat_ms("frame upload+quad+swap", frame, 200);
        printf("P5 frames_past_16_67ms %d of 200\n", late);
    }
    s.gl.DeleteTextures(1, &tex);
    free(slot);
    printf("P5 gl_err 0x%x\n", s.gl.GetError());
    return 0;
}

volatile sig_atomic_t g_blank_fd = -1;
volatile sig_atomic_t* g_blanked = nullptr;

void blank_alarm(int)
{
    static const char ok[] = "P6 alarm unblank after 5 s rc 0\n";
    static const char bad[] = "P6 alarm unblank after 5 s fail\n";
    bool done = ioctl(g_blank_fd, FBIOBLANK, (void*)(intptr_t)FB_BLANK_UNBLANK) == 0;
    if (done)
        *g_blanked = 0;
    ssize_t w = done ? write(1, ok, sizeof ok - 1) : write(1, bad, sizeof bad - 1);
    (void)w;
    _exit(3);
}

int p6(gl_state& s)
{
    const int px = kScreenW * kScreenH;
    uint32_t* img = (uint32_t*)malloc((size_t)px * 4);
    if (!img) {
        printf("P6 alloc fail\n");
        return 1;
    }
    for (int i = 0; i < px; i++)
        img[i] = 0xFF204060u;
    GLuint tex = make_tex(s, kScreenW, kScreenH, GL_NEAREST, img, GL_RGBA);
    GLuint prog;
    if (!make_program(s, kVsCopy, kFsCopy, &prog)) {
        s.gl.DeleteTextures(1, &tex);
        free(img);
        return 1;
    }
    int fb = open("/dev/graphics/fb0", O_RDWR);
    int gfx_err = fb < 0 ? errno : 0;

    EGLBoolean si = s.egl.SwapInterval(s.dpy, 1);
    printf("P6 swap_interval_1 rc %u err 0x%x\n", si, s.egl.GetError());
    s.gl.UseProgram(prog);
    s.gl.Uniform1i(s.gl.GetUniformLocation(prog, "s"), 0);
    s.gl.ActiveTexture(GL_TEXTURE0);
    s.gl.BindTexture(GL_TEXTURE_2D, tex);
    s.gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
    s.gl.Viewport(0, 0, kScreenW, kScreenH);

    int64_t copy[600], swap[600], latch_ret[600], latch_call[600];
    int nf = 0, nlatch = 0, nmiss = 0;
    unsigned seen_off[16];
    int nseen = 0;
    int64_t loop0 = now_ns();
    for (int f = 0; f < 600 && now_ns() - loop0 < 45000000000LL; f++) {
        int64_t t0 = now_ns();
        s.gl.Clear(GL_COLOR_BUFFER_BIT);
        draw_quad(s, prog);
        s.gl.Finish();
        copy[f] = now_ns() - t0;
        unsigned before = 0;
        if (fb >= 0) {
            fb_var_screeninfo v;
            if (ioctl(fb, FBIOGET_VSCREENINFO, &v) == 0)
                before = v.yoffset;
        }
        int64_t t1 = now_ns();
        s.egl.SwapBuffers(s.dpy, s.surf);
        int64_t ts = now_ns();
        swap[f] = ts - t1;
        nf = f + 1;
        if (fb >= 0) {
            bool hit = false;
            int64_t found = 0;
            unsigned cur = before;
            for (int j = 0; j < 100; j++) {
                fb_var_screeninfo v;
                if (ioctl(fb, FBIOGET_VSCREENINFO, &v) == 0 && v.yoffset != before) {
                    found = now_ns();
                    cur = v.yoffset;
                    hit = true;
                    break;
                }
                timespec w = {0, 500000};
                nanosleep(&w, nullptr);
                if ((now_ns() - ts) > 50000000LL)
                    break;
            }
            if (hit) {
                latch_ret[nlatch] = found - ts;
                latch_call[nlatch] = found - t1;
                nlatch++;
                bool known = false;
                for (int k = 0; k < nseen; k++)
                    if (seen_off[k] == cur)
                        known = true;
                if (!known && nseen < 16)
                    seen_off[nseen++] = cur;
            } else {
                nmiss++;
            }
        }
    }
    stat_ms("copy to finish", copy, nf);
    stat_ms("swap return", swap, nf);
    stat_ms("swap return to latch", latch_ret, nlatch);
    stat_ms("swap call to latch", latch_call, nlatch);
    printf("P6 frames %d latch found %d missed %d\n", nf, nlatch, nmiss);
    char buf[256];
    int n = snprintf(buf, sizeof buf, "P6 yoffsets_seen %d:", nseen);
    for (int k = 0; k < nseen && n < (int)sizeof buf; k++)
        n += snprintf(buf + n, sizeof buf - n, " %u", seen_off[k]);
    printf("%s\n", buf);

    int ur = 0;
    if (fb >= 0) {
        g_blank_fd = fb;
        signal(SIGALRM, blank_alarm);
        *g_blanked = 1;
        alarm(5);
        int br = ioctl(fb, FBIOBLANK, (void*)(intptr_t)FB_BLANK_POWERDOWN);
        int berr = errno;
        printf("P6 blank powerdown rc %d %s\n", br, br ? strerror(berr) : "");
        int64_t bt0 = now_ns();
        EGLBoolean bs = s.egl.SwapBuffers(s.dpy, s.surf);
        alarm(0);
        printf("P6 swap while blanked rc %u err 0x%x %.3f ms\n", bs, s.egl.GetError(), (now_ns() - bt0) / 1e6);
        ur = ioctl(fb, FBIOBLANK, (void*)(intptr_t)FB_BLANK_UNBLANK);
        int uerr = errno;
        if (ur == 0)
            *g_blanked = 0;
        printf("P6 unblank rc %d %s\n", ur, ur ? strerror(uerr) : "");
        int64_t ut0 = now_ns();
        EGLBoolean us = s.egl.SwapBuffers(s.dpy, s.surf);
        printf("P6 swap after unblank rc %u err 0x%x %.3f ms\n", us, s.egl.GetError(), (now_ns() - ut0) / 1e6);

        uint32_t arg = 0;
        int wv = ioctl(fb, FBIO_WAITFORVSYNC, &arg);
        printf("P6 waitforvsync present %s rc %d errno %s\n", wv == 0 ? "yes" : "no", wv, wv ? strerror(errno) : "");
        if (wv == 0) {
            int64_t vs[120];
            int nv = 0, nvfail = 0;
            int64_t prev = now_ns(), vs0 = prev;
            for (int i = 0; i < 120 && now_ns() - vs0 < 4000000000LL; i++) {
                if (ioctl(fb, FBIO_WAITFORVSYNC, &arg) == 0) {
                    int64_t now = now_ns();
                    vs[nv++] = now - prev;
                    prev = now;
                } else {
                    nvfail++;
                    prev = now_ns();
                }
            }
            printf("P6 vsync waits ok %d fail %d\n", nv, nvfail);
            if (nv > 1)
                stat_ms("vsync period", vs + 1, nv - 1);
        }
        close(fb);
    } else {
        printf("P6 fb open fail, blank not tested graphics_fb0 %s\n", strerror(gfx_err));
    }
    s.gl.DeleteTextures(1, &tex);
    free(img);
    printf("P6 gl_err 0x%x\n", s.gl.GetError());
    return ur != 0;
}

int p7(gl_state& s)
{
    if (!s.egl.CreateSyncKHR || !s.egl.ClientWaitSyncKHR || !s.egl.DestroySyncKHR) {
        printf("P7 missing fence sync entry points\n");
        return 1;
    }
    const int px = kScreenW * kScreenH;
    uint32_t* img = (uint32_t*)malloc((size_t)px * 4);
    if (!img) {
        printf("P7 alloc fail\n");
        return 1;
    }
    for (int i = 0; i < px; i++)
        img[i] = 0xFF3080A0u;
    GLuint tex = make_tex(s, kScreenW, kScreenH, GL_NEAREST, img, GL_RGBA);
    GLuint prog;
    if (!make_program(s, kVsCopy, kFsCopy, &prog)) {
        s.gl.DeleteTextures(1, &tex);
        free(img);
        return 1;
    }
    s.gl.UseProgram(prog);
    s.gl.Uniform1i(s.gl.GetUniformLocation(prog, "s"), 0);
    s.gl.ActiveTexture(GL_TEXTURE0);
    s.gl.BindTexture(GL_TEXTURE_2D, tex);
    s.gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
    s.gl.Viewport(0, 0, kScreenW, kScreenH);

    int64_t sig[200];
    int n = 0, tries = 0, timeout = 0, wait_false = 0, other = 0, create_fail = 0;
    EGLint create_err = EGL_SUCCESS, false_err = EGL_SUCCESS, other_val = 0;
    int64_t p0 = now_ns();
    for (; tries < 200 && timeout < 3 && now_ns() - p0 < 20000000000LL; tries++) {
        s.gl.Clear(GL_COLOR_BUFFER_BIT);
        draw_quad(s, prog);
        int64_t t0 = now_ns();
        EGLSyncKHR sy = s.egl.CreateSyncKHR(s.dpy, EGL_SYNC_FENCE_KHR, nullptr);
        s.gl.Flush();
        if (!sy) {
            EGLint e = s.egl.GetError();
            if (create_fail++ == 0)
                create_err = e;
            continue;
        }
        EGLint r = s.egl.ClientWaitSyncKHR(s.dpy, sy, EGL_SYNC_FLUSH_COMMANDS_BIT_KHR, 1000000000ull);
        int64_t dt = now_ns() - t0;
        if (r == EGL_CONDITION_SATISFIED_KHR) {
            sig[n++] = dt;
        } else if (r == EGL_TIMEOUT_EXPIRED_KHR) {
            timeout++;
        } else if (r == EGL_FALSE) {
            EGLint e = s.egl.GetError();
            if (wait_false++ == 0)
                false_err = e;
        } else if (other++ == 0) {
            other_val = r;
        }
        s.egl.DestroySyncKHR(s.dpy, sy);
    }
    const char* stop = timeout >= 3 ? "timeouts" : tries < 200 ? "wall_20s" : "none";
    stat_ms("fence create to signalled", sig, n);
    printf("P7 wait satisfied %d timeout %d false %d other %d create_fail %d of %d stop %s\n", n, timeout, wait_false,
           other, create_fail, tries, stop);
    printf("P7 create_fail first_err 0x%x wait_false first_err 0x%x other first 0x%x\n", create_err, false_err,
           other_val);
    s.gl.DeleteTextures(1, &tex);
    free(img);
    printf("P7 gl_err 0x%x egl_err 0x%x\n", s.gl.GetError(), s.egl.GetError());
    return 0;
}

struct work_item {
    const char* name;
    int probe;
    int (*fn)(gl_state&);
    int limit;
    bool gl;
};

const work_item kItems[] = {
    {"P1", 1, p1, 30, true},           {"P2", 2, p2, 30, true},        {"P3a", 3, p3_ion, 30, false},
    {"P3b1", 3, p3b_dmabuf, 30, true}, {"P3b2", 3, p3b_ump, 30, true}, {"P3c", 3, p3_plain, 30, true},
    {"P4a", 4, p4a, 30, true},         {"P4b", 4, p4b, 30, true},      {"P4c", 4, p4c, 30, true},
    {"P5", 5, p5, 30, true},           {"P6", 6, p6, 90, true},        {"P7", 7, p7, 30, true}};

const char* g_only = nullptr;

bool probe_selected(int probe)
{
    if (!g_only)
        return true;
    char key[8];
    snprintf(key, sizeof key, "P%d", probe);
    size_t kl = strlen(key);
    for (const char* p = g_only; *p;) {
        const char* e = strchr(p, ',');
        size_t len = e ? (size_t)(e - p) : strlen(p);
        if (len == kl && strncasecmp(p, key, kl) == 0)
            return true;
        if (!e)
            break;
        p = e + 1;
    }
    return false;
}

int run_child(const char* libpath, const work_item& it)
{
    void* h = dlopen(libpath, RTLD_NOW | RTLD_GLOBAL);
    if (!h) {
        printf("%s dlopen fail %s\n", g_tag, dlerror());
        return 10;
    }
    gl_state s = {};
    s.lib = h;
    if (!load_api(s))
        return 11;
    if (it.gl) {
        bool trace = strcmp(it.name, "P1") == 0;
        if (!bring_up(s, trace)) {
            tear_down(s);
            return 12;
        }
    }
    int rc = it.fn(s);
    if (it.gl)
        tear_down(s);
    return rc;
}

void parent_unblank()
{
    int fb = open("/dev/graphics/fb0", O_RDWR);
    if (fb < 0) {
        printf("P6 parent unblank open fail graphics_fb0 %s\n", strerror(errno));
        return;
    }
    int r = ioctl(fb, FBIOBLANK, (void*)(intptr_t)FB_BLANK_UNBLANK);
    printf("P6 parent unblank rc %d %s\n", r, r ? strerror(errno) : "");
    close(fb);
}

int run_all(int lib_fd)
{
    signal(SIGCHLD, SIG_DFL);
    void* page = mmap(nullptr, 4096, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (page == MAP_FAILED) {
        printf("setup fail blank flag page %s\n", strerror(errno));
        return 1;
    }
    g_blanked = (volatile sig_atomic_t*)page;
    *g_blanked = 0;
    char libpath[64];
    snprintf(libpath, sizeof libpath, "/proc/self/fd/%d", lib_fd);
    int nit = (int)(sizeof kItems / sizeof kItems[0]);
    for (int i = 0; i < nit; i++) {
        if (!probe_selected(kItems[i].probe))
            continue;
        g_tag = kItems[i].name;
        fflush(stdout);
        pid_t pid = fork();
        if (pid < 0) {
            printf("%s fork fail %s\n", kItems[i].name, strerror(errno));
            continue;
        }
        if (pid == 0) {
            int rc = run_child(libpath, kItems[i]);
            fflush(stdout);
            _exit(rc & 0xFF);
        }
        int64_t t0 = now_ns();
        int status = 0, werr = 0;
        bool killed = false, lost = false;
        for (;;) {
            pid_t w = waitpid(pid, &status, WNOHANG);
            if (w == pid)
                break;
            if (w < 0) {
                werr = errno;
                lost = true;
                break;
            }
            if ((now_ns() - t0) > (int64_t)kItems[i].limit * 1000000000LL) {
                kill(pid, SIGKILL);
                waitpid(pid, &status, 0);
                killed = true;
                break;
            }
            timespec ts = {0, 10000000};
            nanosleep(&ts, nullptr);
        }
        double ms = (now_ns() - t0) / 1e6;
        if (lost)
            printf("%s end unknown waitpid %s %.3f ms\n", kItems[i].name, strerror(werr), ms);
        else if (killed)
            printf("%s end signal 9 %.3f ms\n", kItems[i].name, ms);
        else if (WIFSIGNALED(status))
            printf("%s end signal %d %.3f ms\n", kItems[i].name, WTERMSIG(status), ms);
        else
            printf("%s end rc %d %.3f ms\n", kItems[i].name, WEXITSTATUS(status), ms);
        if (kItems[i].probe == 6 && *g_blanked)
            parent_unblank();
    }
    munmap(page, 4096);
    return 0;
}

int do_drop(int argc, char** argv, long uid, long gid)
{
    if (geteuid() != 0) {
        printf("setup fail not root euid %d\n", (int)geteuid());
        return 1;
    }
    if (setgroups(0, nullptr) != 0) {
        printf("setup fail setgroups %s\n", strerror(errno));
        return 1;
    }
    if (setgid((gid_t)gid) != 0) {
        printf("setup fail setgid %s\n", strerror(errno));
        return 1;
    }
    if (setuid((uid_t)uid) != 0) {
        printf("setup fail setuid %s\n", strerror(errno));
        return 1;
    }
    if ((long)getuid() != uid || (long)geteuid() != uid || (long)getgid() != gid || (long)getegid() != gid) {
        printf("setup fail ids uid %d euid %d gid %d egid %d\n", (int)getuid(), (int)geteuid(), (int)getgid(),
               (int)getegid());
        return 1;
    }
    if (setuid(0) == 0) {
        printf("setup fail setuid(0) succeeded after drop\n");
        return 1;
    }
    if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0) {
        printf("setup fail prctl no_new_privs %s\n", strerror(errno));
        return 1;
    }
    rlimit nocore = {0, 0};
    if (setrlimit(RLIMIT_CORE, &nocore) != 0) {
        printf("setup fail rlimit core %s\n", strerror(errno));
        return 1;
    }
    char* nv[64];
    int k = 0;
    for (int i = 0; i < argc && k < 62; i++)
        nv[k++] = argv[i];
    nv[k++] = (char*)"--dropped";
    nv[k] = nullptr;
    execv("/proc/self/exe", nv);
    printf("setup fail execv self %s\n", strerror(errno));
    return 1;
}

int verify_dropped(long uid, long gid)
{
    if ((long)getuid() != uid || (long)geteuid() != uid || (long)getgid() != gid || (long)getegid() != gid) {
        printf("setup fail dropped ids uid %d euid %d gid %d egid %d\n", (int)getuid(), (int)geteuid(), (int)getgid(),
               (int)getegid());
        return 1;
    }
    if (setuid(0) == 0) {
        printf("setup fail dropped regained root\n");
        return 1;
    }
    int nnp = prctl(PR_GET_NO_NEW_PRIVS, 0, 0, 0, 0);
    int ng = getgroups(0, nullptr);
    if (nnp != 1) {
        printf("setup fail nnp %d\n", nnp);
        return 1;
    }
    if (ng != 0) {
        printf("setup fail groups %d\n", ng);
        return 1;
    }
    printf("drop uid %ld gid %ld nnp 1 groups 0\n", uid, gid);
    return 0;
}

int open_lib()
{
    const char* path = "/system/lib/libMali_linux.so";
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        printf("setup fail lib open %s %s\n", path, strerror(errno));
        return -1;
    }
    char hex[33];
    if (!md5_fd(fd, hex)) {
        printf("setup fail lib md5 read %s\n", strerror(errno));
        close(fd);
        return -1;
    }
    const char* want = "32eea36260c279ba405a3a53934a9d99";
    if (strcmp(hex, want) != 0) {
        printf("setup fail lib md5 %s want %s\n", hex, want);
        close(fd);
        return -1;
    }
    printf("lib md5 ok %s\n", hex);
    return fd;
}

long parse_id(const char* a)
{
    if (a[0] < '0' || a[0] > '9')
        return -1;
    char* end = nullptr;
    errno = 0;
    long v = strtol(a, &end, 10);
    if (errno || *end || v <= 0)
        return -1;
    if (v == 1010 || (v >= 1020 && v <= 1027) || (v >= 1040 && v <= 1059) || v == 1061)
        return -1;
    return v;
}

int usage()
{
    fprintf(stderr, "usage: funeos-glprobe --uid U --gid G [--only P1,P3,...]\n");
    return 2;
}

}

int main(int argc, char** argv)
{
    setvbuf(stdout, nullptr, _IOLBF, 0);
    long uid = -1, gid = -1;
    bool dropped = false;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--uid") == 0 && i + 1 < argc)
            uid = parse_id(argv[++i]);
        else if (strcmp(argv[i], "--gid") == 0 && i + 1 < argc)
            gid = parse_id(argv[++i]);
        else if (strcmp(argv[i], "--only") == 0 && i + 1 < argc)
            g_only = argv[++i];
        else if (strcmp(argv[i], "--dropped") == 0)
            dropped = true;
        else
            return usage();
    }
    if (uid < 0 || gid < 0)
        return usage();
    if (g_only) {
        bool any = false;
        for (auto& it : kItems)
            if (probe_selected(it.probe))
                any = true;
        if (!any)
            return usage();
    }
    if (!dropped)
        return do_drop(argc, argv, uid, gid);
    if (verify_dropped(uid, gid) != 0)
        return 1;
    int lib_fd = open_lib();
    if (lib_fd < 0)
        return 1;
    int rc = run_all(lib_fd);
    close(lib_fd);
    return rc;
}
