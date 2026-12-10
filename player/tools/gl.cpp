#include "../board/board.h"
#include "../core/crash.h"
#include "../gfx/glproto.h"
#include "../lib/util.h"
#include "glcommon.h"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <csignal>
#include <cstdarg>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <map>
#include <poll.h>
#include <pthread.h>
#include <set>
#include <string>
#include <sys/eventfd.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

using namespace glc;
namespace gp = fd::glproto;
using fd::GlDraw;
using fd::GlFilter;
using fd::GlOp;

#define FRAG(src) (fd::board::kGlFragHigh ? "precision highp float;\n" src : "precision mediump float;\n" src)

namespace {

constexpr int kSock = 3;
constexpr int kWarmFenceMs = 2000;
constexpr int kUnits = fd::kGlSrcs + 1;
constexpr bool kBgal = fd::board::kGlLoader == fd::board::GlLoader::Bgal;
constexpr bool kNative = fd::board::kGlNeed & gp::kCapFence;
constexpr bool kWin = !(fd::board::kGlNeed & gp::kCapSurfaceless);
constexpr bool kUp = fd::board::kGlUpSpans > 0;
constexpr uint64_t kSpanCap = 2 * (uint64_t)fd::board::kGpuUpTick;
static_assert(!kUp || !kNative, "an upload span board acks its span messages through the frame queue");
constexpr EGLint kWindowBit = 0x0004;
constexpr unsigned kSyncFence = 0x30F9;
constexpr EGLint kSyncFlush = 0x0001;
constexpr EGLint kSatisfied = 0x30F6;
constexpr uint64_t kForever = ~0ull;
constexpr GLenum kBgra = 0x80E1;
constexpr size_t kPackMax = (size_t)(fd::board::kScreenW + 2) / 2 * (fd::board::kScreenH + 2);

const char* kVs = "attribute vec2 p;\n"
                  "uniform mat4 m;\n"
                  "uniform vec4 st0;\n"
                  "uniform vec4 st1;\n"
                  "varying highp vec2 v0;\n"
                  "varying highp vec2 v1;\n"
                  "void main() { gl_Position = m * vec4(p, 0.0, 1.0);\n"
                  "  v0 = st0.xy + p * st0.zw; v1 = st1.xy + p * st1.zw; }\n";

const char* kVsMix = "attribute vec2 p;\n"
                     "uniform mat4 m;\n"
                     "uniform vec4 st0;\n"
                     "uniform vec4 st1;\n"
                     "uniform vec4 st2;\n"
                     "varying highp vec2 v0;\n"
                     "varying highp vec2 v1;\n"
                     "varying highp vec2 v2;\n"
                     "void main() { gl_Position = m * vec4(p, 0.0, 1.0);\n"
                     "  v0 = st0.xy + p * st0.zw; v1 = st1.xy + p * st1.zw; v2 = st2.xy + p * st2.zw; }\n";

const char* kVsBox = "attribute vec2 p;\n"
                     "uniform mat4 m;\n"
                     "uniform vec4 st0;\n"
                     "uniform vec4 st1;\n"
                     "varying highp vec2 v0;\n"
                     "varying highp vec2 v1;\n"
                     "varying highp vec2 v2;\n"
                     "varying highp vec2 v3;\n"
                     "void main() { gl_Position = m * vec4(p, 0.0, 1.0); vec2 c = st0.xy + p * st0.zw;\n"
                     "  v0 = c - st1.xy; v1 = c + vec2(st1.x, -st1.y);\n"
                     "  v2 = c + vec2(-st1.x, st1.y); v3 = c + st1.xy; }\n";

const char* kFsMixHead = FRAG("uniform sampler2D s0;\n"
                              "uniform sampler2D s1;\n"
                              "uniform sampler2D s2;\n"
                              "uniform vec4 c0;\n"
                              "uniform vec4 c1;\n"
                              "uniform vec4 c2;\n"
                              "uniform vec4 col;\n"
                              "uniform vec4 scr;\n"
                              "uniform vec4 wt;\n"
                              "uniform vec4 opq;\n"
                              "uniform float a;\n"
                              "uniform float k;\n"
                              "varying highp vec2 v0;\n"
                              "varying highp vec2 v1;\n"
                              "varying highp vec2 v2;\n"
                              "vec3 over(vec3 d, vec4 s, float w, float o) {\n"
                              "  return d * (1.0 - mix(s.a, 1.0, o) * w) + s.rgb * w; }\n"
                              "void main() { vec3 v = col.rgb;\n");

const char* kFsMixSrc[3] = {"  v = over(v, texture2D(s0, clamp(v0, c0.xy, c0.zw)), wt.x, opq.x);\n",
                            "  v = over(v, texture2D(s1, clamp(v1, c1.xy, c1.zw)), wt.y, opq.y);\n",
                            "  v = over(v, texture2D(s2, clamp(v2, c2.xy, c2.zw)), wt.z, opq.z);\n"};

const char* kFsMixEnd = "  v = mix(v, scr.rgb, scr.a);\n"
                        "  gl_FragColor = vec4(v * a, a * k); }\n";

const char* kFsCopy = "precision mediump float;\n"
                      "uniform sampler2D s0;\n"
                      "uniform float k;\n"
                      "varying mediump vec2 v0;\n"
                      "void main() { gl_FragColor = vec4(texture2D(s0, v0).rgb, k); }\n";

const char* kFsFill = "precision mediump float;\n"
                      "uniform vec4 col;\n"
                      "uniform float k;\n"
                      "void main() { gl_FragColor = vec4(col.rgb, col.a * k); }\n";

const char* kFsTex = FRAG("uniform sampler2D s0;\n"
                          "uniform float a;\n"
                          "uniform float k;\n"
                          "uniform vec4 c0;\n"
                          "varying highp vec2 v0;\n"
                          "void main() { vec4 c = texture2D(s0, clamp(v0, c0.xy, c0.zw)) * a;\n"
                          "  gl_FragColor = vec4(c.rgb, c.a * k); }\n");

const char* kFsExpo = FRAG("uniform sampler2D s0;\n"
                           "uniform float a;\n"
                           "uniform float k;\n"
                           "uniform vec4 c0;\n"
                           "uniform vec4 ex;\n"
                           "varying highp vec2 v0;\n"
                           "void main() { vec3 t = floor(texture2D(s0, clamp(v0, c0.xy, c0.zw)).rgb * 255.0 + 0.5);\n"
                           "  vec3 e = clamp(floor(t * ex.x + 0.5) + ex.y, 0.0, 255.0) / 255.0;\n"
                           "  gl_FragColor = vec4(e * a, a * k); }\n");

const char* kFsStrip = FRAG("uniform sampler2D s0;\n"
                            "uniform float a;\n"
                            "uniform float k;\n"
                            "varying highp vec2 v0;\n"
                            "void main() { vec4 c = texture2D(s0, v0) * a;\n"
                            "  gl_FragColor = vec4(c.rgb, c.a * k); }\n");

const char* kFsCover = FRAG("uniform sampler2D s0;\n"
                            "uniform vec4 col;\n"
                            "uniform float a;\n"
                            "uniform float k;\n"
                            "uniform vec4 c0;\n"
                            "varying highp vec2 v0;\n"
                            "uniform vec4 sel;\n"
                            "void main() { float c = dot(texture2D(s0, clamp(v0, c0.xy, c0.zw)), sel) * a;\n"
                            "  gl_FragColor = vec4(col.rgb * c, c * k); }\n");

const char* kFsGround = FRAG("uniform sampler2D s0;\n"
                             "uniform vec4 col;\n"
                             "uniform float a;\n"
                             "uniform float k;\n"
                             "uniform vec4 c0;\n"
                             "varying highp vec2 v0;\n"
                             "void main() { vec4 t = floor(texture2D(s0, clamp(v0, c0.xy, c0.zw)) * 255.0 + 0.5);\n"
                             "  vec3 g = floor(col.rgb * 255.0 + 0.5);\n"
                             "  vec3 d = floor(g * (255.0 - t.a) / 256.0);\n"
                             "  d = mix(mix(d, vec3(255.0 - t.a), step(254.5, g)), g, step(t.a, 0.5));\n"
                             "  vec3 v = min(t.rgb + d, 255.0);\n"
                             "  gl_FragColor = vec4(v / 255.0, a * k); }\n");

const char* kFsBox = FRAG("uniform sampler2D s0;\n"
                          "uniform float k;\n"
                          "varying highp vec2 v0;\n"
                          "varying highp vec2 v1;\n"
                          "varying highp vec2 v2;\n"
                          "varying highp vec2 v3;\n"
                          "vec4 q(vec4 t) { return floor(t * 255.0 + 0.5); }\n"
                          "void main() { vec4 s = q(texture2D(s0, v0)) + q(texture2D(s0, v1));\n"
                          "  s += q(texture2D(s0, v2)) + q(texture2D(s0, v3));\n"
                          "  vec4 c = floor((s + 2.0) * 0.25) / 255.0;\n"
                          "  gl_FragColor = vec4(c.rgb, c.a * k); }\n");

static_assert(fd::board::kGlFragHigh || std::max(fd::board::kScreenW, fd::board::kScreenH) + 2 <= 1024,
              "a box tap under mediump needs level 0 slots at most 1024 texels a side");

const char* kFsScrim = FRAG("uniform sampler2D s0;\n"
                            "uniform vec4 col;\n"
                            "uniform float a;\n"
                            "uniform float k;\n"
                            "uniform vec4 c0;\n"
                            "varying highp vec2 v0;\n"
                            "void main() { vec4 t = texture2D(s0, clamp(v0, c0.xy, c0.zw));\n"
                            "  vec4 c = vec4(t.rgb * (1.0 - col.a) + col.rgb * col.a * t.a, t.a) * a;\n"
                            "  gl_FragColor = vec4(c.rgb, c.a * k); }\n");

const char* kFsTexX = "precision mediump float;\n"
                      "uniform sampler2D s0;\n"
                      "uniform float a;\n"
                      "uniform float k;\n"
                      "uniform vec4 c0;\n"
                      "uniform vec4 opq;\n"
                      "varying mediump vec2 v0;\n"
                      "void main() { vec4 t = texture2D(s0, clamp(v0, c0.xy, c0.zw)); t.a = max(t.a, opq.x);\n"
                      "  vec4 c = t * a;\n"
                      "  gl_FragColor = vec4(c.rgb, c.a * k); }\n";

const char* kFsStripX = "precision mediump float;\n"
                        "uniform sampler2D s0;\n"
                        "uniform float a;\n"
                        "uniform float k;\n"
                        "uniform vec4 opq;\n"
                        "varying mediump vec2 v0;\n"
                        "void main() { vec4 t = texture2D(s0, v0); t.a = max(t.a, opq.x);\n"
                        "  vec4 c = t * a;\n"
                        "  gl_FragColor = vec4(c.rgb, c.a * k); }\n";

const char* kFsScrimX = "precision mediump float;\n"
                        "uniform sampler2D s0;\n"
                        "uniform vec4 col;\n"
                        "uniform float a;\n"
                        "uniform float k;\n"
                        "uniform vec4 c0;\n"
                        "uniform vec4 opq;\n"
                        "varying mediump vec2 v0;\n"
                        "void main() { vec4 t = texture2D(s0, clamp(v0, c0.xy, c0.zw)); t.a = max(t.a, opq.x);\n"
                        "  vec4 c = vec4(t.rgb * (1.0 - col.a) + col.rgb * col.a * t.a, t.a) * a;\n"
                        "  gl_FragColor = vec4(c.rgb, c.a * k); }\n";

const char* kFsStripMix = FRAG("uniform sampler2D s0;\n"
                               "uniform sampler2D s1;\n"
                               "uniform float a;\n"
                               "uniform float k;\n"
                               "uniform vec4 c0;\n"
                               "uniform vec4 c1;\n"
                               "varying highp vec2 v0;\n"
                               "varying highp vec2 v1;\n"
                               "void main() { vec4 t = texture2D(s0, clamp(v0, c0.xy, c0.zw));\n"
                               "  vec4 u = texture2D(s1, clamp(v1, c1.xy, c1.zw));\n"
                               "  vec4 c = (u + t * (1.0 - u.a)) * a; gl_FragColor = vec4(c.rgb, c.a * k); }\n");

const char* kFsStripMixX = "precision mediump float;\n"
                           "uniform sampler2D s0;\n"
                           "uniform sampler2D s1;\n"
                           "uniform float a;\n"
                           "uniform float k;\n"
                           "uniform vec4 c0;\n"
                           "uniform vec4 c1;\n"
                           "uniform vec4 opq;\n"
                           "varying mediump vec2 v0;\n"
                           "varying mediump vec2 v1;\n"
                           "void main() { vec4 t = texture2D(s0, clamp(v0, c0.xy, c0.zw)); t.a = max(t.a, opq.x);\n"
                           "  vec4 u = texture2D(s1, clamp(v1, c1.xy, c1.zw)); u.a = max(u.a, opq.y);\n"
                           "  vec4 c = (u + t * (1.0 - u.a)) * a; gl_FragColor = vec4(c.rgb, c.a * k); }\n";

const char* kFsMixUni = "uniform sampler2D s0;\n"
                        "uniform sampler2D s1;\n"
                        "uniform sampler2D s2;\n"
                        "uniform float a;\n"
                        "uniform float k;\n"
                        "uniform vec4 c0;\n"
                        "uniform vec4 c1;\n"
                        "uniform vec4 col;\n"
                        "uniform vec4 mx;\n"
                        "varying highp vec2 v0;\n"
                        "varying highp vec2 v1;\n";

const char* kFsMixInt = "vec3 q(vec4 t) { return floor(t.rgb * 255.0 + 0.5); }\n"
                        "vec3 mixq(vec3 d, vec3 s, float w) { return d + floor((s - d) * w / 256.0); }\n"
                        "vec4 outq(vec3 v, float k) { return vec4(v / 255.0, k); }\n";

const char* kFsMixFloat = "vec3 q(vec4 t) { return t.rgb; }\n"
                          "vec3 mixq(vec3 d, vec3 s, float w) { return mix(d, s, w / 256.0); }\n"
                          "vec4 outq(vec3 v, float k) { return vec4(v, k); }\n";

const char* kFsMixMain = "void main() { vec3 v = q(texture2D(s0, clamp(v0, c0.xy, c0.zw)));\n"
                         "  v = mixq(v, q(texture2D(s1, clamp(v1, c1.xy, c1.zw))), mx.x);\n";

const char* kFsMixThird = "  v = mixq(v, q(texture2D(s2, clamp(v1, c1.xy, c1.zw))), mx.y);\n";

const char* kFsMixTail = "  v = mixq(v, q(col), mx.z);\n"
                         "  gl_FragColor = outq(v, a * k); }\n";

const char* kFsMixTwo = "  float w = 1.0 - mx.z / 256.0;\n"
                        "  gl_FragColor = vec4(v * w, w * k); }\n";

const char* kFsMixOne = "void main() { vec3 v = q(texture2D(s2, clamp(v1, c1.xy, c1.zw)));\n"
                        "  v = mixq(v, q(col), mx.z);\n"
                        "  float w = mx.y / 256.0;\n"
                        "  gl_FragColor = vec4(v * w, w * k); }\n";

const char* kVsList = "attribute vec2 p;\n"
                      "attribute vec2 t;\n"
                      "uniform mat4 m;\n"
                      "varying highp vec2 v0;\n"
                      "void main() { gl_Position = m * vec4(p, 0.0, 1.0); v0 = t; }\n";

const char* kFsList = FRAG("uniform sampler2D s0;\n"
                           "uniform vec4 col;\n"
                           "uniform float a;\n"
                           "uniform float k;\n"
                           "uniform vec4 sel;\n"
                           "varying highp vec2 v0;\n"
                           "void main() { float c = dot(texture2D(s0, v0), sel) * a;\n"
                           "  gl_FragColor = vec4(col.rgb * c, c * k); }\n");

const float kQuad[] = {0, 0, 1, 0, 0, 1, 1, 1};
const float kIdent[] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};

constexpr size_t kOwnRoom = 28672;
constexpr size_t kSayRoom = 4096;
constexpr size_t kLogFullLen = sizeof "funeos-gl: log full, 4294967295 lines dropped\n" - 1;
constexpr size_t kBulkFullLen = sizeof "funeos-gl: bgal and vendor lines stop, 4294967295 dropped\n" - 1;
static_assert(sizeof "funeos-gl: drawtime us over 1000 frames:" + (sizeof " half 99999999" - 1) +
                      fd::kGlMaxDraws * (sizeof " d95:255/4294967295 99999999" - 1) <
                  bgal::kLineMax,
              "a drawtime line fits a log line");

struct LogTier {
    bool full = false;
    off_t at = -1;
    uint32_t dropped = 0;
};

pthread_mutex_t g_log_mu = PTHREAD_MUTEX_INITIALIZER;
uint64_t g_log_cap = 0;
size_t g_bulk_keep = kOwnRoom;
LogTier g_own, g_bulk;

void log_line(LogTier& t, const char* s, size_t n, size_t keep)
{
    pthread_mutex_lock(&g_log_mu);
    off_t at = g_log_cap ? lseek(2, 0, SEEK_CUR) : -1;
    if (!t.full &&
        (at < 0 || (uint64_t)at + n + kLogFullLen + kBulkFullLen + fd::crash::kHelperCopy + keep <= g_log_cap)) {
        fd::crash::write_all(2, s, n);
    } else {
        t.full = true;
        t.dropped++;
        char m[kBulkFullLen + 1];
        bool bulk = &t == &g_bulk;
        size_t len = bulk ? kBulkFullLen : kLogFullLen;
        if (bulk)
            snprintf(m, sizeof m, "funeos-gl: bgal and vendor lines stop, %10u dropped\n", t.dropped);
        else
            snprintf(m, sizeof m, "funeos-gl: log full, %10u lines dropped\n", t.dropped);
        if (t.at >= 0) {
            ssize_t w = fd::pwrite_at(2, m, len, t.at);
            (void)w;
        } else if (at >= 0 && (uint64_t)at + len <= g_log_cap) {
            t.at = at;
            fd::crash::write_all(2, m, len);
        }
    }
    pthread_mutex_unlock(&g_log_mu);
}

void log_put(const char* s, size_t n) { log_line(g_own, s, n, 0); }

void log_bulk(const char* s, size_t n) { log_line(g_bulk, s, n, g_bulk_keep); }

void vsay(void (*put)(const char* s, size_t n), const char* fmt, va_list ap)
{
    char s[bgal::kLineMax];
    const size_t p = sizeof "funeos-gl: " - 1;
    memcpy(s, "funeos-gl: ", p);
    int n = vsnprintf(s + p, sizeof s - p - 1, fmt, ap);
    if (n < 0)
        return;
    size_t len = std::min(p + (size_t)n, sizeof s - 2);
    std::replace(s + p, s + len, '\n', ' ');
    s[len] = '\n';
    put(s, len + 1);
}

void say(const char* fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsay(log_put, fmt, ap);
    va_end(ap);
}

void say_bulk(const char* fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsay(log_bulk, fmt, ap);
    va_end(ap);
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
    GLint p = -1, m = -1, col = -1, k = -1, a = -1, s0 = -1, s1 = -1, s2 = -1, st0 = -1, st1 = -1, c0 = -1, c1 = -1,
          sel = -1, mx = -1, t = -1, st2 = -1, c2 = -1, scr = -1, wt = -1, opq = -1, ex = -1;
};

struct Buf {
    gp::Role role = gp::Role::Layer;
    uint32_t w = 0, h = 0, fourcc = 0;
    void* img = nullptr;
    GLuint tex = 0, fbo = 0, own = 0, own_fbo = 0;
    GLint filter = GL_NEAREST;
};

struct Span : gp::Span {
};

struct Gpu {
    Egl egl{};
    Gl gl{};
    EGLDisplay dpy = nullptr;
    EGLContext ctx = nullptr;
    Prog fill, tex, expo, strip, cover, ground, box, scrim, mix, mix2, mix3, mix1, list, mixn[3];
    bool strip_on = true, snap_on = true, mix_probe = false, own_tex = false, no_clear = false, slot_read = false;
    int draw_time = 0, timed = 0, frame_time = 0, frame_lines = 0, tail_lines = 0;
    GLint max_tex = 0;
    std::vector<double> draw_us;
    int mix_form = 0;
    Buf mixh;
    int list_tile = 0;
    std::vector<float> list_v;
    float lin_off = fd::kGlLinOff, tie = 0, vw = 0, vh = 0;
    std::map<uint32_t, Buf> bufs;
    GLuint prog = 0, unit_tex[kUnits] = {};
    int blend_on = -1, unit = -1, group = -1;
    fd::GlRect scissor{-1, -1, -1, -1};
};

struct PendSrc {
    uint32_t id = 0;
    fd::GlRect r;
    uint32_t lanes = 0xF;
};

struct Pend {
    uint32_t seq = 0, target = 0;
    void* sync = nullptr;
    std::vector<PendSrc> src;
    bool back = false;
    bool show = true;
    bool slot = false;
    fd::GlRect rect;
    double recv = 0, issued = 0, end = 0;
};

struct Win {
    EGLSurface (*CreateWindowSurface)(EGLDisplay, EGLConfig, void*, const EGLint*) = nullptr;
    EGLBoolean (*SwapBuffers)(EGLDisplay, EGLSurface) = nullptr;
    EGLBoolean (*SwapInterval)(EGLDisplay, EGLint) = nullptr;
    EGLint (*ClientWaitSyncKHR)(EGLDisplay, void*, EGLint, uint64_t) = nullptr;
    struct {
        unsigned short w, h;
    } native{};
    EGLSurface surf = nullptr;
    Prog copy;
    std::vector<Pend> pend;
    std::vector<std::vector<PendSrc>> src_free;
    std::vector<Span> spans;
    std::vector<uint32_t> pack;
};

Win& win()
{
    static Win w;
    return w;
}

const char* medium(const char* src)
{
    static std::string m;
    m = src;
    for (size_t at = 0; (at = m.find("varying highp ", at)) != std::string::npos; at += 16)
        m.replace(at, 14, "varying mediump ");
    return m.c_str();
}

GLuint compile(Gl& gl, GLenum type, const char* src)
{
    if constexpr (!fd::board::kGlFragHigh)
        if (type == GL_FRAGMENT_SHADER)
            src = medium(src);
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

Prog make_prog(Gl& gl, const char* fs, const char* vs = kVs)
{
    Prog p;
    p.id = gl.CreateProgram();
    gl.AttachShader(p.id, compile(gl, GL_VERTEX_SHADER, vs));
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
    p.s2 = gl.GetUniformLocation(p.id, "s2");
    p.st0 = gl.GetUniformLocation(p.id, "st0");
    p.st1 = gl.GetUniformLocation(p.id, "st1");
    p.st2 = gl.GetUniformLocation(p.id, "st2");
    p.c0 = gl.GetUniformLocation(p.id, "c0");
    p.c1 = gl.GetUniformLocation(p.id, "c1");
    p.c2 = gl.GetUniformLocation(p.id, "c2");
    p.scr = gl.GetUniformLocation(p.id, "scr");
    p.wt = gl.GetUniformLocation(p.id, "wt");
    p.opq = gl.GetUniformLocation(p.id, "opq");
    p.sel = gl.GetUniformLocation(p.id, "sel");
    p.mx = gl.GetUniformLocation(p.id, "mx");
    p.ex = gl.GetUniformLocation(p.id, "ex");
    p.t = gl.GetAttribLocation(p.id, "t");
    if (p.p < 0 || p.m < 0 || p.k < 0)
        init_fail(gp::kErrGl, "program locations");
    gl.UseProgram(p.id);
    if (p.s0 >= 0)
        gl.Uniform1i(p.s0, 0);
    if (p.s1 >= 0)
        gl.Uniform1i(p.s1, 1);
    if (p.s2 >= 0)
        gl.Uniform1i(p.s2, 2);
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

void bind_unit(Gpu& g, int unit, Buf& b, GLint filter, bool own = true)
{
    if (g.unit != unit) {
        g.unit = unit;
        g.gl.ActiveTexture(GL_TEXTURE0 + unit);
    }
    GLuint tx = own && g.own_tex && b.own ? b.own : b.tex;
    if (g.unit_tex[unit] != tx) {
        g.unit_tex[unit] = tx;
        g.gl.BindTexture(GL_TEXTURE_2D, tx);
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
        return !g.mix_probe ? g.mix : d.m[8] > 0 && g.mix_form != 5 ? g.mix3 : g.mix2;
    case GlOp::Strip:
        if (g.strip_on && d.filter == GlFilter::Nearest && d.fmt == fd::GlFmt::Opaque)
            return g.strip;
        return g.tex;
    default:
        if (d.gain != fd::kGlAlphaOne || d.lift)
            return g.expo;
        return fd::gl_lane(d.fmt) >= 0 ? g.cover : d.fmt == fd::GlFmt::Ground ? g.ground : g.tex;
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

void own_copy(Gpu& g, Buf& b)
{
    if (!b.own) {
        g.gl.GenTextures(1, &b.own);
        g.gl.BindTexture(GL_TEXTURE_2D, b.own);
        g.unit_tex[g.unit] = b.own;
        g.gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, b.filter);
        g.gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, b.filter);
        g.gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        g.gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        g.gl.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, (GLsizei)b.w, (GLsizei)b.h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        g.gl.GenFramebuffers(1, &b.own_fbo);
        g.gl.BindFramebuffer(GL_FRAMEBUFFER, b.own_fbo);
        g.gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, b.own, 0);
        if (g.gl.CheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
            say_bulk("own texture probe: fbo incomplete for a %ux%u layer", b.w, b.h);
    }
    g.gl.BindFramebuffer(GL_FRAMEBUFFER, b.own_fbo);
    g.gl.Viewport(0, 0, (GLsizei)b.w, (GLsizei)b.h);
    g.vw = (float)b.w;
    g.vh = (float)b.h;
    scissor(g, fd::GlRect{0, 0, (int32_t)b.w, (int32_t)b.h});
    const Prog& p = g.tex;
    use(g, p);
    bind_unit(g, 0, b, GL_NEAREST, false);
    float m[16];
    fd::gl_rect(m, 0, 0, (float)b.w, (float)b.h, (float)b.w, (float)b.h);
    g.gl.UniformMatrix4fv(p.m, 1, 0, m);
    g.gl.Uniform1f(p.k, 1);
    g.gl.Uniform1f(p.a, 1);
    fd::GlRect all{0, 0, (int32_t)b.w, (int32_t)b.h};
    sub_rect(g, p.st0, b, all);
    tap_rect(g, p.c0, b, all, false);
    blend(g, false);
    g.gl.DrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

void draw_list(Gpu& g, const GlDraw& d)
{
    const Prog& p = g.list;
    use(g, p);
    Buf& b = g.bufs[d.src[0]];
    bind_unit(g, 0, b, GL_NEAREST);
    float x0 = (d.m[12] + 1) * g.vw / 2, y0 = (d.m[13] + 1) * g.vh / 2, w = d.m[0] * g.vw / 2, h = d.m[5] * g.vh / 2;
    const fd::GlRect& s = d.sub[0];
    int t = g.list_tile;
    g.list_v.clear();
    for (int ty = 0; ty < (int)h; ty += t)
        for (int tx = 0; tx < (int)w; tx += t) {
            float ax = x0 + tx, ay = y0 + ty, bx = std::min(x0 + w, ax + t), by = std::min(y0 + h, ay + t);
            float u0 = (s.x0 + tx) / (float)b.w, v0 = (s.y0 + ty) / (float)b.h;
            float u1 = (s.x0 + tx + (bx - ax)) / (float)b.w, v1 = (s.y0 + ty + (by - ay)) / (float)b.h;
            const float c[6][4] = {{ax, ay, u0, v0}, {bx, ay, u1, v0}, {ax, by, u0, v1},
                                   {bx, ay, u1, v0}, {bx, by, u1, v1}, {ax, by, u0, v1}};
            for (const auto& q : c) {
                g.list_v.push_back(2 * q[0] / g.vw - 1);
                g.list_v.push_back(2 * q[1] / g.vh - 1);
                g.list_v.push_back(q[2]);
                g.list_v.push_back(q[3]);
            }
        }
    if (g.list_v.empty())
        return;
    g.gl.UniformMatrix4fv(p.m, 1, 0, kIdent);
    g.gl.Uniform1f(p.k, 1);
    g.gl.Uniform1f(p.a, d.alpha / (float)fd::kGlAlphaOne);
    g.gl.Uniform4f(p.col, (d.color >> 16 & 0xFF) / 255.0f, (d.color >> 8 & 0xFF) / 255.0f, (d.color & 0xFF) / 255.0f,
                   (d.color >> 24) / 255.0f);
    int lane = fd::gl_lane(d.fmt);
    g.gl.Uniform4f(p.sel, lane == 0, lane == 1, lane == 2, lane == 3);
    g.gl.VertexAttribPointer((GLuint)p.p, 2, GL_FLOAT, 0, 16, g.list_v.data());
    g.gl.VertexAttribPointer((GLuint)p.t, 2, GL_FLOAT, 0, 16, g.list_v.data() + 2);
    g.gl.EnableVertexAttribArray((GLuint)p.t);
    blend(g, true);
    g.gl.DrawArrays(GL_TRIANGLES, 0, (GLsizei)(g.list_v.size() / 4));
    g.prog = 0;
}

void draw_box(Gpu& g, const GlDraw& d)
{
    const Prog& p = g.box;
    use(g, p);
    Buf& b = g.bufs[d.src[0]];
    bind_unit(g, 0, b, GL_NEAREST);
    g.gl.UniformMatrix4fv(p.m, 1, 0, d.m);
    g.gl.Uniform1f(p.k, g.group == 1 ? 1 : 0);
    sub_rect(g, p.st0, b, d.sub[0]);
    g.gl.Uniform4f(p.st1, 0.5f / (float)b.w, 0.5f / (float)b.h, 0, 0);
    blend(g, false);
    g.gl.DrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

void draw(Gpu& g, const GlDraw& d)
{
    if (d.op == GlOp::Box) {
        draw_box(g, d);
        return;
    }
    if (g.list_tile > 0 && d.op == GlOp::Quad && fd::gl_lane(d.fmt) >= 0 && aligned(d.m) && g.vw > 0 &&
        d.m[0] > 0 && d.m[5] > 0) {
        draw_list(g, d);
        return;
    }
    const Prog& p = prog_of(g, d);
    bool two = g.mix_form == 5 && d.op == GlOp::StripMix;
    bool on = blend_of(d) || two;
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
    GLint f = d.filter == GlFilter::Linear ? GL_LINEAR : GL_NEAREST;
    auto setup = [&](const Prog& q) {
        g.gl.UniformMatrix4fv(q.m, 1, 0, m);
        g.gl.Uniform1f(q.k, on || g.group == 1 ? 1 : 0);
        if (q.a >= 0)
            g.gl.Uniform1f(q.a, a);
        float ca = (d.color >> 24) / 255.0f;
        float r = (d.color >> 16 & 0xFF) / 255.0f, gr = (d.color >> 8 & 0xFF) / 255.0f;
        float bl = (d.color & 0xFF) / 255.0f;
        if (d.op == GlOp::Fill)
            g.gl.Uniform4f(q.col, r * ca * a, gr * ca * a, bl * ca * a, ca * a);
        else if (q.col >= 0)
            g.gl.Uniform4f(q.col, r, gr, bl, ca);
        if (q.sel >= 0) {
            int lane = fd::gl_lane(d.fmt);
            g.gl.Uniform4f(q.sel, lane == 0, lane == 1, lane == 2, lane == 3);
        }
        for (int k = 0; k < fd::gl_srcs(d.op); k++) {
            Buf& b = g.bufs[d.src[k]];
            bind_unit(g, k, b, f);
            GLint st = k ? q.st1 : q.st0;
            const fd::GlRect& sr = d.sub[k];
            if (!snap) {
                sub_rect(g, st, b, sr);
            } else if (st >= 0) {
                float bias = g.tie + (d.filter == GlFilter::Linear ? g.lin_off : 0.0f);
                float w = (float)(sr.x1 - sr.x0), h = (float)(sr.y1 - sr.y0);
                g.gl.Uniform4f(st, (sr.x0 + lo[0] * w + bias) / (float)b.w, (sr.y0 + lo[1] * h + bias) / (float)b.h,
                               span[0] * w / (float)b.w, span[1] * h / (float)b.h);
            }
            tap_rect(g, k ? q.c1 : q.c0, b, fd::gl_tap(d, k), d.filter == GlFilter::Linear || snap);
        }
        if (&q == &g.mix3)
            bind_unit(g, 2, g.bufs[(uint32_t)d.m[8]], f);
        if (q.mx >= 0)
            g.gl.Uniform4f(q.mx, d.m[9], d.m[11], (float)d.alpha, 0);
        if (q.ex >= 0)
            g.gl.Uniform4f(q.ex, d.gain / (float)fd::kGlAlphaOne, (float)d.lift, 0, 0);
        if constexpr (!fd::board::kGlFragHigh)
            if (q.opq >= 0) {
                float o[2] = {};
                for (int k = 0; k < std::min(fd::gl_srcs(d.op), 2); k++)
                    o[k] = g.bufs[d.src[k]].fourcc == DRM_FORMAT_XRGB8888;
                g.gl.Uniform4f(q.opq, o[0], o[1], 0, 0);
            }
    };
    setup(p);
    blend(g, on);
    g.gl.DrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    if (!two || d.m[8] <= 0)
        return;
    use(g, g.mix1);
    setup(g.mix1);
    bind_unit(g, 2, g.bufs[(uint32_t)d.m[8]], f);
    g.gl.DrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

int mix_used(const GlDraw& d)
{
    int n = 0;
    for (int k = 0; k < fd::kGlSrcs; k++)
        if (d.sa[k])
            n = k + 1;
    return std::max(n, 1);
}

void draw_mix(Gpu& g, const GlDraw& d, bool half)
{
    int n = mix_used(d);
    const Prog& p = g.mixn[n - 1];
    use(g, p);
    bool on = !half && blend_of(d);
    g.gl.UniformMatrix4fv(p.m, 1, 0, d.m);
    g.gl.Uniform1f(p.k, half || on || g.group == 1 ? 1 : 0);
    g.gl.Uniform1f(p.a, half ? 1.0f : d.alpha / (float)fd::kGlAlphaOne);
    g.gl.Uniform4f(p.col, (d.color >> 16 & 0xFF) / 255.0f, (d.color >> 8 & 0xFF) / 255.0f, (d.color & 0xFF) / 255.0f,
                   1);
    g.gl.Uniform4f(p.scr, (d.scrim >> 16 & 0xFF) / 255.0f, (d.scrim >> 8 & 0xFF) / 255.0f, (d.scrim & 0xFF) / 255.0f,
                   d.scrim_k / (float)fd::kGlAlphaOne);
    g.gl.Uniform4f(p.wt, d.sa[0] / (float)fd::kGlAlphaOne, d.sa[1] / (float)fd::kGlAlphaOne,
                   d.sa[2] / (float)fd::kGlAlphaOne, 0);
    g.gl.Uniform4f(p.opq, d.sf[0] == fd::GlFmt::Opaque, d.sf[1] == fd::GlFmt::Opaque, d.sf[2] == fd::GlFmt::Opaque, 0);
    GLint f = d.filter == GlFilter::Linear ? GL_LINEAR : GL_NEAREST;
    const GLint st[3] = {p.st0, p.st1, p.st2}, cl[3] = {p.c0, p.c1, p.c2};
    for (int k = 0; k < n; k++) {
        Buf& b = g.bufs[d.src[k]];
        bind_unit(g, k, b, f);
        sub_rect(g, st[k], b, d.sub[k]);
        tap_rect(g, cl[k], b, d.sub[k], d.filter == GlFilter::Linear);
    }
    blend(g, on);
    g.gl.DrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

void mix_target(Gpu& g, const Buf& t)
{
    Buf& h = g.mixh;
    uint32_t w = (t.w + 1) / 2 + 2, hh = (t.h + 1) / 2 + 2;
    if (h.w != w || h.h != hh) {
        if (!h.tex)
            g.gl.GenTextures(1, &h.tex);
        bind_unit(g, 0, h, GL_LINEAR, false);
        g.gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        g.gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        g.gl.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, (GLsizei)w, (GLsizei)hh, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        if (!h.fbo)
            g.gl.GenFramebuffers(1, &h.fbo);
        g.gl.BindFramebuffer(GL_FRAMEBUFFER, h.fbo);
        g.gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, h.tex, 0);
        if (g.gl.CheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
            init_fail(gp::kErrGl, "mix target fbo incomplete");
        h.w = w;
        h.h = hh;
    }
    target_kind(g, false);
    g.gl.BindFramebuffer(GL_FRAMEBUFFER, h.fbo);
    g.gl.Viewport(1, 1, (GLsizei)(t.w + 1) / 2, (GLsizei)(t.h + 1) / 2);
}

fd::GlRect mix_region(const Gpu& g, const fd::GlRect& r)
{
    int iw = (int)g.mixh.w - 1, ih = (int)g.mixh.h - 1;
    return fd::GlRect{std::max(1, r.x0 / 2 + 1), std::max(1, r.y0 / 2 + 1), std::min(iw, (r.x1 + 1) / 2 + 1),
                      std::min(ih, (r.y1 + 1) / 2 + 1)};
}

fd::GlRect quad_rect(const GlDraw& d, float w, float h)
{
    float x0 = (d.m[12] + 1) * w / 2, x1 = (d.m[12] + d.m[0] + 1) * w / 2;
    float y0 = (d.m[13] + 1) * h / 2, y1 = (d.m[13] + d.m[5] + 1) * h / 2;
    return fd::GlRect{(int)std::floor(std::min(x0, x1)), (int)std::floor(std::min(y0, y1)),
                      (int)std::ceil(std::max(x0, x1)), (int)std::ceil(std::max(y0, y1))};
}

void mix_upscale(Gpu& g, const GlDraw& d)
{
    const Prog& p = g.tex;
    use(g, p);
    bool on = blend_of(d);
    g.gl.UniformMatrix4fv(p.m, 1, 0, d.m);
    g.gl.Uniform1f(p.k, on || g.group == 1 ? 1 : 0);
    g.gl.Uniform1f(p.a, d.alpha / (float)fd::kGlAlphaOne);
    if constexpr (!fd::board::kGlFragHigh)
        g.gl.Uniform4f(p.opq, 0, 0, 0, 0);
    Buf& h = g.mixh;
    bind_unit(g, 0, h, GL_LINEAR, false);
    float e[2][2];
    for (int ax = 0; ax < 2; ax++) {
        float size = ax ? g.vh : g.vw, sc = d.m[ax ? 5 : 0], at = d.m[ax ? 13 : 12];
        e[ax][0] = (at + 1) * size / 4 + 1;
        e[ax][1] = (at + sc + 1) * size / 4 + 1;
    }
    float w = (float)h.w, hh = (float)h.h;
    fd::GlRect c = mix_region(g, quad_rect(d, g.vw, g.vh));
    g.gl.Uniform4f(p.st0, e[0][0] / w, e[1][0] / hh, (e[0][1] - e[0][0]) / w, (e[1][1] - e[1][0]) / hh);
    g.gl.Uniform4f(p.c0, (c.x0 + 0.5f) / w, (c.y0 + 0.5f) / hh, (c.x1 - 0.5f) / w, (c.y1 - 0.5f) / hh);
    blend(g, on);
    g.gl.DrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

double mono_us()
{
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1e6 + ts.tv_nsec / 1e3;
}

void draw_timed(Gpu& g, size_t slot, double& at)
{
    if (!g.draw_time)
        return;
    g.gl.Finish();
    double now = mono_us();
    if (g.draw_us.size() <= slot)
        g.draw_us.resize(slot + 1, 0.0);
    g.draw_us[slot] += now - at;
    at = now;
}

void draw_times_say(Gpu& g, const fd::GlFrameCmd& c)
{
    if (!g.draw_time || ++g.timed < g.draw_time)
        return;
    std::string line;
    char b[64];
    for (size_t i = 0; i < g.draw_us.size(); i++) {
        const char* what = i == 0 ? "half" : i - 1 < c.count ? nullptr : "?";
        if (what)
            snprintf(b, sizeof b, " %s %.0f", what, g.draw_us[i] / g.timed);
        else
            snprintf(b, sizeof b, " d%zu:%u/%u %.0f", i - 1, (unsigned)c.draws[i - 1].op, c.draws[i - 1].src[0],
                     g.draw_us[i] / g.timed);
        line += b;
    }
    say_bulk("drawtime us over %d frames:%s", g.timed, line.c_str());
    g.draw_us.assign(g.draw_us.size(), 0.0);
    g.timed = 0;
}

constexpr int kFrameLines = 256;

void frame_say(Gpu& g, uint32_t seq, double recv, double issued, double end)
{
    if (!g.frame_time || g.frame_lines >= kFrameLines)
        return;
    double sent = mono_us();
    if (sent - recv < g.frame_time * 1000.0)
        return;
    say("frametime seq %u recv %.0f issued %.0f end %.0f sent %.0f", seq, recv, issued - recv, end - recv, sent - recv);
    if (++g.frame_lines == kFrameLines)
        say("frametime: %d frames logged, no more", kFrameLines);
}

int gl_end(Gpu& g, const Buf&)
{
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
    d.fmt = fd::GlFmt::Ground;
    d.filter = GlFilter::Nearest;
    d.blend = fd::GlBlend::Copy;
    d.alpha = fd::kGlAlphaOne;
    draw(g, d);
    d.op = GlOp::Box;
    d.fmt = fd::GlFmt::Premul;
    draw(g, d);
    g.bufs.erase(0);
    if constexpr (kNative) {
        int f = gl_end(g, Buf{});
        if (f < 0)
            init_fail(gp::kErrWarm, "warm up native fence failed");
        pollfd p = {f, POLLIN, 0};
        int r = poll(&p, 1, kWarmFenceMs);
        close(f);
        if (r != 1)
            init_fail(gp::kErrWarm, "warm up fence not signaled in %d ms", kWarmFenceMs);
    } else {
        void* sync = g.egl.CreateSyncKHR(g.dpy, kSyncFence, nullptr);
        if (!sync)
            init_fail(gp::kErrWarm, "warm up fence failed");
        EGLint r = win().ClientWaitSyncKHR(g.dpy, sync, kSyncFlush, (uint64_t)kWarmFenceMs * 1000000);
        g.egl.DestroySyncKHR(g.dpy, sync);
        if (r != kSatisfied)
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
    for (int k = 0; k < kUnits; k++)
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

void gl_surface(Gpu& g)
{
    if constexpr (kWin) {
        Win& w = win();
        w.CreateWindowSurface = (decltype(w.CreateWindowSurface))gl_sym("eglCreateWindowSurface");
        w.SwapBuffers = (decltype(w.SwapBuffers))gl_sym("eglSwapBuffers");
        w.SwapInterval = (decltype(w.SwapInterval))gl_sym("eglSwapInterval");
        w.ClientWaitSyncKHR = (decltype(w.ClientWaitSyncKHR))gl_sym("eglClientWaitSyncKHR");
        if (!w.CreateWindowSurface || !w.SwapBuffers || !w.SwapInterval || !w.ClientWaitSyncKHR)
            init_fail(gp::kErrLibs, "missing window entry points");
        const EGLint cfg_attr[] = {EGL_SURFACE_TYPE, kWindowBit, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
                                   EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_NONE};
        EGLConfig cfg = nullptr;
        EGLint ncfg = 0;
        if (!g.egl.ChooseConfig(g.dpy, cfg_attr, &cfg, 1, &ncfg) || ncfg < 1)
            init_fail(gp::kErrEgl, "eglChooseConfig 0x%x", g.egl.GetError());
        w.native.w = (unsigned short)kW;
        w.native.h = (unsigned short)kH;
        w.surf = w.CreateWindowSurface(g.dpy, cfg, &w.native, nullptr);
        if (!w.surf)
            init_fail(gp::kErrEgl, "window surface 0x%x", g.egl.GetError());
        const EGLint ctx_attr[] = {EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE};
        g.ctx = g.egl.CreateContext(g.dpy, cfg, nullptr, ctx_attr);
        if (!g.ctx || !g.egl.MakeCurrent(g.dpy, w.surf, w.surf, g.ctx))
            init_fail(gp::kErrEgl, "window context 0x%x", g.egl.GetError());
        if (!w.SwapInterval(g.dpy, 1))
            init_fail(gp::kErrEgl, "swap interval 1 0x%x", g.egl.GetError());
    } else {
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
    }
}

void up(Gpu& g)
{
    std::string why;
    if (!gl_load(g.egl, g.gl, why))
        init_fail(gp::kErrLibs, "%s", why.c_str());
    if (!g.gl.BlendFuncSeparate || !g.gl.Uniform1f || !g.gl.Uniform4f || !g.gl.Flush || !g.gl.DeleteTextures ||
        !g.gl.Scissor || !g.egl.CreateSyncKHR || !g.egl.DestroySyncKHR || (kNative && !g.egl.DupNativeFenceFDANDROID))
        init_fail(gp::kErrLibs, "missing entry points");
    g.dpy = g.egl.GetDisplay(nullptr);
    EGLint major = 0, minor = 0;
    if (!g.dpy || !g.egl.Initialize(g.dpy, &major, &minor)) {
        if constexpr (kBgal)
            init_fail(gp::kErrEgl, "eglInitialize 0x%x %s", g.egl.GetError(), bgal::last_error());
        else
            init_fail(gp::kErrEgl, "eglInitialize 0x%x", g.egl.GetError());
    }
    const char* ext = g.egl.QueryString(g.dpy, EGL_EXTENSIONS);
    for (const char* e : fd::board::kGlExts)
        if (!has(ext, e))
            init_fail(gp::kErrEgl, "no %s", e);
    gl_surface(g);
    if constexpr (kBgal) {
        const char* ver = (const char*)g.gl.GetString(GL_VERSION);
        if (!ver || !strstr(ver, fd::board::kGlVersion))
            init_fail(gp::kErrEgl, "GL_VERSION %s", ver ? ver : "(null)");
    } else {
        if (!has((const char*)g.gl.GetString(GL_EXTENSIONS), "GL_EXT_texture_format_BGRA8888"))
            init_fail(gp::kErrEgl, "no GL_EXT_texture_format_BGRA8888");
    }
    g.gl.GetIntegerv(GL_MAX_TEXTURE_SIZE, &g.max_tex);
    g.fill = make_prog(g.gl, kFsFill);
    g.tex = make_prog(g.gl, fd::board::kGlFragHigh ? kFsTex : kFsTexX);
    g.expo = make_prog(g.gl, kFsExpo);
    g.strip = make_prog(g.gl, fd::board::kGlFragHigh ? kFsStrip : kFsStripX);
    g.cover = make_prog(g.gl, kFsCover);
    g.ground = make_prog(g.gl, kFsGround);
    g.box = make_prog(g.gl, kFsBox, kVsBox);
    g.scrim = make_prog(g.gl, fd::board::kGlFragHigh ? kFsScrim : kFsScrimX);
    g.mix = make_prog(g.gl, fd::board::kGlFragHigh ? kFsStripMix : kFsStripMixX);
    if constexpr (kWin) {
        win().copy = make_prog(g.gl, kFsCopy);
        win().pack.reserve(kPackMax);
    }
    for (int n = 0; n < 3; n++) {
        std::string fs = kFsMixHead;
        for (int k = 0; k <= n; k++)
            fs += kFsMixSrc[k];
        fs += kFsMixEnd;
        g.mixn[n] = make_prog(g.gl, fs.c_str(), kVsMix);
        if (g.mixn[n].wt < 0 || g.mixn[n].scr < 0 || g.mixn[n].st0 < 0 || g.mixn[n].c0 < 0 ||
            (n == 2 && (g.mixn[n].st2 < 0 || g.mixn[n].c2 < 0 || g.mixn[n].s2 < 0)))
            init_fail(gp::kErrGl, "program locations");
    }
    g.snap_on = !(getenv("FUNEOS_GL_SNAP") && !strcmp(getenv("FUNEOS_GL_SNAP"), "0"));
    if (!g.snap_on)
        say("FUNEOS_GL_SNAP=0 set, quads draw at their own edges with no texel correction");
    g.slot_read = gp::kReadback && getenv("FUNEOS_GL_SLOTREAD") != nullptr;
    if (g.slot_read)
        say("FUNEOS_GL_SLOTREAD set, a kGlCmdSlotRead frame reads its group target back into a dump buffer");
    if (const char* lo = getenv("FUNEOS_GL_LINOFF")) {
        g.lin_off = (float)atoi(lo) / 4096.0f;
        say("FUNEOS_GL_LINOFF %d/4096 texel", atoi(lo));
    }
    if (const char* t = getenv("FUNEOS_GL_TIE")) {
        g.tie = (float)atoi(t) / 4096.0f;
        say("FUNEOS_GL_TIE %d/4096 texel", atoi(t));
    }
    g.mix_probe = getenv("FUNEOS_GL_MIXPROBE") != nullptr;
    if (g.mix_probe) {
        int form = atoi(getenv("FUNEOS_GL_MIXPROBE"));
        g.mix_form = form;
        bool medium = form == 3 || form == 4, flt = form == 2 || form == 4 || form == 5;
        if constexpr (!fd::board::kGlFragHigh)
            if (!flt)
                init_fail(gp::kErrSetup, "FUNEOS_GL_MIXPROBE %d mixes integers past binary16, not a mediump form",
                          form);
        std::string prec = medium ? "precision mediump float;\n" : FRAG("");
        std::string head = prec + kFsMixUni + (flt ? kFsMixFloat : kFsMixInt) + kFsMixMain;
        std::string two = head + (form == 5 ? kFsMixTwo : kFsMixTail);
        std::string three = head + kFsMixThird + kFsMixTail;
        std::string one = prec + kFsMixUni + kFsMixFloat + kFsMixOne;
        g.mix2 = make_prog(g.gl, two.c_str());
        g.mix3 = make_prog(g.gl, three.c_str());
        g.mix1 = make_prog(g.gl, one.c_str());
        if (g.mix2.mx < 0 || g.mix3.mx < 0 || g.mix3.s2 < 0 || g.mix2.st1 < 0 || g.mix3.st1 < 0 || g.mix1.s2 < 0 ||
            g.mix1.st1 < 0 || g.mix1.mx < 0)
            init_fail(gp::kErrGl, "program locations");
        if (form == 5)
            say("FUNEOS_GL_MIXPROBE 5, StripMix draws run the two fetch float mix probe, the dim through the blend "
                "against the ground clear, m[8] the third source in a one fetch pass blended at m[11]");
        else
            say("FUNEOS_GL_MIXPROBE %d, StripMix draws run the %s %s mix probe, m[8] the third source, m[9] and m[11] "
                "the alphas, alpha the dim", form, flt ? "float" : "integer", medium ? "mediump" : "highp");
    }
    if (const char* lt = getenv("FUNEOS_GL_QUADLIST")) {
        g.list_tile = std::clamp(atoi(lt), 0, 1024);
        g.list = make_prog(g.gl, kFsList, kVsList);
        if (g.list.t < 0 || g.list.sel < 0 || g.list.col < 0 || g.list.a < 0 || g.list.s0 < 0)
            init_fail(gp::kErrGl, "program locations");
        say("FUNEOS_GL_QUADLIST %d, lane Quad draws run as one triangle list of %d px tiles", g.list_tile,
            g.list_tile);
    }
    if (const char* dt = getenv("FUNEOS_GL_DRAWTIME")) {
        g.draw_time = std::clamp(atoi(dt), 1, 1000);
        say("FUNEOS_GL_DRAWTIME %d, each draw ends with a glFinish and its time is logged as the mean over %d frames",
            g.draw_time, g.draw_time);
    }
    if (const char* ft = getenv("FUNEOS_GL_FRAMETIME")) {
        g.frame_time = std::clamp(atoi(ft), 1, 1000);
        say("FUNEOS_GL_FRAMETIME %d, a frame from receive to DONE of %d ms or more logs its times in us, at most %d "
            "frames", g.frame_time, g.frame_time, kFrameLines);
    }
    g.own_tex = getenv("FUNEOS_GL_OWNTEX") != nullptr;
    g.no_clear = getenv("FUNEOS_GL_NOCLEAR") != nullptr;
    if (g.own_tex)
        say("FUNEOS_GL_OWNTEX set, layers are sampled from a GPU owned copy made at each rebind");
    if (g.no_clear)
        say("FUNEOS_GL_NOCLEAR set, frames draw without the ground clear");
    g.strip_on = !getenv("FUNEOS_GL_STRIPCLAMP");
    if (!g.strip_on)
        say("FUNEOS_GL_STRIPCLAMP set, strips draw through the clamped texture program");
    for (const Prog* p : {&g.tex, &g.expo, &g.strip, &g.cover, &g.ground, &g.scrim, &g.mix})
        if (p->a < 0 || p->s0 < 0 || p->st0 < 0)
            init_fail(gp::kErrGl, "program locations");
    if (g.expo.ex < 0)
        init_fail(gp::kErrGl, "program locations");
    if (g.fill.col < 0 || g.cover.col < 0 || g.cover.sel < 0 || g.ground.col < 0 || g.scrim.col < 0 || g.mix.s1 < 0 ||
        g.mix.st1 < 0)
        init_fail(gp::kErrGl, "program locations");
    g.gl.UseProgram(0);
    g.gl.ActiveTexture(GL_TEXTURE0);
    target_kind(g, false);
    g.gl.Enable(GL_SCISSOR_TEST);
    warm(g);
}

void gl_drop(Gpu& g, Buf& b)
{
    if constexpr (kUp)
        if (b.img) {
            munmap(b.img, (size_t)b.w * b.h * 4);
            b.img = nullptr;
        }
    if (b.own_fbo && g.gl.DeleteFramebuffers)
        g.gl.DeleteFramebuffers(1, &b.own_fbo);
    if (b.own) {
        for (GLuint& t : g.unit_tex)
            if (t == b.own)
                t = 0;
        g.gl.DeleteTextures(1, &b.own);
    }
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

bool fd_covers(int fd, const gp::Import& m)
{
    uint64_t need = (uint64_t)m.h * m.pitch;
    struct stat st = {};
    if (fstat(fd, &st) != 0) {
        say("import %u %ux%u pitch %u fstat: %s", m.id, m.w, m.h, m.pitch, strerror(errno));
        return false;
    }
    if (st.st_size >= 0 && (uint64_t)st.st_size >= need && static_cast<size_t>(need) == need)
        return true;
    say("import %u %ux%u pitch %u needs %llu bytes, fd holds %lld", m.id, m.w, m.h, m.pitch,
        (unsigned long long)need, (long long)st.st_size);
    return false;
}

bool gl_import(Gpu& g, Buf& b, const gp::Import& m, int fd)
{
    if constexpr (kUp) {
        if (m.role == gp::Role::Dump) {
            size_t size = (size_t)m.h * m.pitch;
            void* p = fd_covers(fd, m) ? mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0) : MAP_FAILED;
            close(fd);
            if (p == MAP_FAILED)
                return false;
            b.img = p;
            return true;
        }
        bool cpu = m.role == gp::Role::Layer;
        if (cpu) {
            size_t size = (size_t)m.h * m.pitch;
            void* p = m.pitch == (uint64_t)m.w * 4 && fd_covers(fd, m)
                          ? mmap(nullptr, size, PROT_READ, MAP_SHARED, fd, 0)
                          : MAP_FAILED;
            close(fd);
            if (p == MAP_FAILED)
                return false;
            b.img = p;
        }
        g.gl.GenTextures(1, &b.tex);
        g.gl.BindTexture(GL_TEXTURE_2D, b.tex);
        if (g.unit >= 0 && g.unit < kUnits)
            g.unit_tex[g.unit] = b.tex;
        g.gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        g.gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        g.gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        g.gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        drain(g.gl);
        GLenum f = cpu ? kBgra : GL_RGBA;
        g.gl.TexImage2D(GL_TEXTURE_2D, 0, (GLint)f, (GLsizei)m.w, (GLsizei)m.h, 0, f, GL_UNSIGNED_BYTE, b.img);
        bool ok = g.gl.GetError() == 0;
        if (ok && !cpu) {
            g.gl.GenFramebuffers(1, &b.fbo);
            g.gl.BindFramebuffer(GL_FRAMEBUFFER, b.fbo);
            g.gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, b.tex, 0);
            ok = g.gl.CheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
            if (ok) {
                g.gl.Viewport(0, 0, (GLsizei)m.w, (GLsizei)m.h);
                scissor(g, fd::GlRect{0, 0, (int32_t)m.w, (int32_t)m.h});
                g.gl.ClearColor(0, 0, 0, 0);
                g.gl.Clear(GL_COLOR_BUFFER_BIT);
                ok = g.gl.GetError() == 0;
            }
            g.gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
        }
        return ok;
    }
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
        if (g.unit >= 0 && g.unit < kUnits)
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
    return ok;
}

void on_import(Gpu& g, const gp::Import& m, int fd)
{
    bool dump = gp::kReadback && m.role == gp::Role::Dump;
    if ((kUp ? (fd >= 0) != (m.role == gp::Role::Layer || dump) : fd < 0) || m.id == 0 || g.bufs.count(m.id) ||
        (m.role != gp::Role::Target && m.role != gp::Role::Layer && m.role != gp::Role::Group && !dump) || !m.w ||
        !m.h || !m.pitch || (dump && (m.w != (uint32_t)kW || m.h != (uint32_t)kH || m.pitch != m.w * 4)) ||
        (gp::kReadback && m.role == gp::Role::Target && (m.w != (uint32_t)kW || m.h != (uint32_t)kH)))
        bad("import", m.type, sizeof m);
    Buf b;
    b.role = m.role;
    b.w = m.w;
    b.h = m.h;
    b.fourcc = m.fourcc;
    bool ok = gl_import(g, b, m, fd);
    if (!ok) {
        say("import %u %ux%u pitch %u fourcc 0x%x failed egl 0x%x", m.id, m.w, m.h, m.pitch, m.fourcc,
            g.egl.GetError());
        gl_drop(g, b);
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
    gl_drop(g, it->second);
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
    auto create = (CreateSignal)gl_sym("gcoOS_CreateSignal");
    auto wait = (WaitSignal)gl_sym("gcoOS_WaitSignal");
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

void gl_rebind(Gpu& g, Buf& b, const Span* s, int n)
{
    if constexpr (kUp) {
        if (!b.img)
            return;
        bind_unit(g, 0, b, b.filter, false);
        std::vector<uint32_t>& pack = win().pack;
        for (int i = 0; i < n; i++) {
            const Span& e = s[i];
            int rows = e.y1 - e.y0, cols = e.x1 - e.x0;
            const uint32_t* src = (const uint32_t*)b.img + (size_t)e.y0 * b.w + e.x0;
            if (cols == (int)b.w) {
                g.gl.TexSubImage2D(GL_TEXTURE_2D, 0, 0, e.y0, cols, rows, kBgra, GL_UNSIGNED_BYTE, src);
                continue;
            }
            pack.resize((size_t)cols * rows);
            for (int y = 0; y < rows; y++)
                memcpy(pack.data() + (size_t)y * cols, src + (size_t)y * b.w, (size_t)cols * 4);
            g.gl.TexSubImage2D(GL_TEXTURE_2D, 0, e.x0, e.y0, cols, rows, kBgra, GL_UNSIGNED_BYTE, pack.data());
        }
        return;
    }
    bind_unit(g, 0, b, b.filter, false);
    g.gl.EGLImageTargetTexture2DOES(GL_TEXTURE_2D, b.img);
    if (g.own_tex && b.role == gp::Role::Layer)
        own_copy(g, b);
}

void show(Gpu& g, const Pend& p)
{
    Win& w = win();
    auto it = g.bufs.find(p.target);
    if (it != g.bufs.end() && (p.back || p.slot)) {
        Buf& t = it->second;
        Buf* d[2] = {};
        int n = 0;
        for (auto& e : g.bufs)
            if (e.second.role == gp::Role::Dump && n < 2)
                d[n++] = &e.second;
        if (n < 2)
            bad("readback with no dump buffers", gp::kFrame, 0);
        uint32_t* px = (uint32_t*)d[p.seq & 1]->img;
        fd::GlRect r = p.slot ? p.rect : fd::GlRect{0, 0, (int32_t)t.w, (int32_t)t.h};
        g.gl.BindFramebuffer(GL_FRAMEBUFFER, t.fbo);
        g.gl.ReadPixels(r.x0, r.y0, r.x1 - r.x0, r.y1 - r.y0, GL_RGBA, GL_UNSIGNED_BYTE, px);
        for (size_t i = 0, e = (size_t)(r.x1 - r.x0) * (size_t)(r.y1 - r.y0); i < e; i++) {
            uint32_t v = px[i];
            px[i] = (v & 0xFF00FF00u) | (v >> 16 & 0xFF) | (v & 0xFF) << 16;
        }
    }
    bool swapped = true;
    if (it != g.bufs.end() && p.show) {
        Buf& t = it->second;
        g.gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
        g.gl.Viewport(0, 0, kW, kH);
        g.vw = (float)kW;
        g.vh = (float)kH;
        scissor(g, fd::GlRect{0, 0, kW, kH});
        use(g, w.copy);
        bind_unit(g, 0, t, GL_NEAREST, false);
        float m[16];
        fd::gl_rect(m, 0, (float)kH, (float)kW, -(float)kH, (float)kW, (float)kH);
        g.gl.UniformMatrix4fv(w.copy.m, 1, 0, m);
        g.gl.Uniform1f(w.copy.k, 1);
        sub_rect(g, w.copy.st0, t, fd::GlRect{0, 0, (int32_t)t.w, (int32_t)t.h});
        blend(g, false);
        g.gl.DrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        swapped = w.SwapBuffers(g.dpy, w.surf);
    }
    g.egl.DestroySyncKHR(g.dpy, p.sync);
    gp::Done d;
    d.seq = p.seq;
    d.err = g.gl.GetError();
    if (!swapped && !d.err)
        d.err = gp::kErrEgl;
    if (!send_msg(&d, sizeof d))
        _exit(4);
    frame_say(g, p.seq, p.recv, p.issued, p.end);
}

void finish(Gpu& g, size_t wait)
{
    Win& w = win();
    while (!w.pend.empty()) {
        Pend& p = w.pend.front();
        EGLint r = w.ClientWaitSyncKHR(g.dpy, p.sync, 0, wait ? kForever : 0);
        if (r != kSatisfied && wait) {
            say("frame %u fence wait 0x%x egl 0x%x", p.seq, r, g.egl.GetError());
            _exit(5);
        }
        if (r != kSatisfied)
            return;
        show(g, p);
        p.src.clear();
        w.src_free.push_back(std::move(p.src));
        w.pend.erase(w.pend.begin());
        wait -= wait > 0;
    }
}

void settle(Gpu& g, const Span* s, int n)
{
    const std::vector<Pend>& pend = win().pend;
    size_t last = 0;
    for (size_t i = 0; i < pend.size(); i++)
        for (const PendSrc& q : pend[i].src)
            for (int k = 0; k < n; k++)
                if (q.id == s[k].id && (q.lanes & s[k].lanes) && q.r.x0 < s[k].x1 && s[k].x0 < q.r.x1 &&
                    q.r.y0 < s[k].y1 && s[k].y0 < q.r.y1)
                    last = i + 1;
    if (last)
        finish(g, last);
}

void queue(Gpu& g, uint32_t seq, const fd::GlFrameCmd& c, double recv, double issued)
{
    gp::Done d;
    d.seq = seq;
    d.err = g.gl.GetError();
    void* sync = d.err ? nullptr : g.egl.CreateSyncKHR(g.dpy, kSyncFence, nullptr);
    g.gl.Flush();
    if (!sync) {
        d.err = d.err ? d.err : gp::kErrFence;
        if (!send_msg(&d, sizeof d))
            _exit(4);
        return;
    }
    Pend p;
    if (!win().src_free.empty()) {
        p.src = std::move(win().src_free.back());
        win().src_free.pop_back();
    }
    p.seq = seq;
    p.target = c.target;
    p.sync = sync;
    p.recv = recv;
    p.issued = issued;
    p.end = g.frame_time ? mono_us() : 0;
    p.back = c.flags & fd::kGlCmdReadback;
    p.slot = c.flags & fd::kGlCmdSlotRead;
    p.rect = c.damage;
    auto it = g.bufs.find(c.target);
    p.show = it != g.bufs.end() && it->second.role == gp::Role::Target;
    for (uint32_t i = 0; i < c.count; i++) {
        const GlDraw& d = c.draws[i];
        int n = fd::gl_srcs(d.op), lane = n == 1 ? fd::gl_lane(d.fmt) : -1, e = d.filter == GlFilter::Linear;
        for (int k = 0; k < n; k++) {
            const fd::GlRect& r = fd::gl_tap(d, k);
            p.src.push_back(PendSrc{d.src[k], fd::GlRect{r.x0 - e, r.y0 - e, r.x1 + e, r.y1 + e},
                                    lane >= 0 ? 1u << lane : 0xFu});
        }
    }
    win().pend.push_back(std::move(p));
}

void upload(Gpu& g, const unsigned char* t)
{
    Win& w = win();
    uint32_t n = 0;
    memcpy(&n, t, sizeof n);
    w.spans.resize(n);
    if (n)
        memcpy((void*)w.spans.data(), t + sizeof n, n * sizeof(Span));
    for (uint32_t i = 0; i < n;) {
        uint32_t id = w.spans[i].id, j = i;
        while (j < n && w.spans[j].id == id)
            j++;
        settle(g, w.spans.data() + i, (int)(j - i));
        gl_rebind(g, g.bufs[id], w.spans.data() + i, (int)(j - i));
        finish(g, 0);
        i = j;
    }
}

void await_msg(Gpu& g)
{
    for (;;) {
        finish(g, 0);
        if (win().pend.empty())
            return;
        pollfd p = {kSock, POLLIN, 0};
        int r = poll(&p, 1, 1);
        if (r > 0)
            return;
        if (r < 0 && errno != EINTR) {
            say("poll: %s", strerror(errno));
            _exit(3);
        }
    }
}

size_t frame_head(const gp::Frame& f, size_t n)
{
    return f.cmd.count <= fd::kGlMaxDraws ? std::min(n, gp::frame_bytes(f.cmd.count)) : n;
}

uint64_t undrawn_bytes(const unsigned char* t, const fd::GlFrameCmd* c)
{
    uint32_t n = 0;
    memcpy(&n, t, sizeof n);
    uint64_t bytes = 0;
    for (uint32_t i = 0; i < n; i++) {
        gp::Span s;
        memcpy(&s, t + sizeof n + i * sizeof s, sizeof s);
        bool drawn = false;
        for (uint32_t d = 0; c && d < c->count && !drawn; d++)
            for (int k = 0; k < fd::gl_srcs(c->draws[d].op); k++)
                drawn = drawn || c->draws[d].src[k] == s.id;
        bytes += drawn ? 0 : (uint64_t)(s.y1 - s.y0) * (uint64_t)(s.x1 - s.x0) * 4;
    }
    return bytes;
}

template <class F> void frame_tail(const gp::Frame& f, size_t n, F info_of)
{
    size_t head = frame_head(f, n);
    const unsigned char* t = (const unsigned char*)&f + head;
    if (!gp::spans_ok(t, n - head, info_of) || undrawn_bytes(t, &f.cmd) > kSpanCap)
        bad("frame spans", f.type, (ssize_t)n);
}

void tail_say(Gpu& g, const gp::Frame& f, size_t n, double recv, double issued)
{
    if (!kUp || !g.frame_time || g.tail_lines >= kFrameLines)
        return;
    uint64_t u = undrawn_bytes((const unsigned char*)&f + frame_head(f, n), &f.cmd);
    if (!u)
        return;
    say("tail seq %u: %llu bytes, issued %.2f ms", f.seq, (unsigned long long)u, (issued - recv) / 1000.0);
    if (++g.tail_lines == kFrameLines)
        say("tail: %d frames logged, no more", kFrameLines);
}

void on_frame(Gpu& g, const gp::Frame& f, size_t n)
{
    double recv = g.frame_time ? mono_us() : 0;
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
    if (!gp::frame_ok(f, kUp ? frame_head(f, n) : n, info_of))
        bad("frame", f.type, (ssize_t)n);
    if constexpr (kUp)
        frame_tail(f, n, info_of);
    const fd::GlFrameCmd& c = f.cmd;
    if ((c.flags & fd::kGlCmdSlotRead) &&
        (!g.slot_read || (int64_t)(c.damage.x1 - c.damage.x0) * (c.damage.y1 - c.damage.y0) > (int64_t)kPx))
        bad("slot read", f.type, (ssize_t)n);
    std::set<uint32_t> fresh;
    gp::rebinds(c, [&](uint32_t id) { fresh.insert(id); });
    for (uint32_t i = 0; g.mix_probe && i < c.count; i++) {
        const GlDraw& d = c.draws[i];
        if (d.op != GlOp::StripMix)
            continue;
        if (!(d.m[9] >= 0 && d.m[9] <= 256 && d.m[11] >= 0 && d.m[11] <= 256 && d.m[8] >= 0))
            bad("mix probe alphas", f.type, (ssize_t)n);
        if (d.m[8] == 0)
            continue;
        auto s = g.bufs.find((uint32_t)d.m[8]);
        const Buf& b1 = g.bufs[d.src[1]];
        if (d.m[8] != std::floor(d.m[8]) || d.m[8] > 1e6f || s == g.bufs.end() || s->first == c.target ||
            (s->second.role != gp::Role::Layer && s->second.role != gp::Role::Group) || s->second.w != b1.w ||
            s->second.h != b1.h)
            bad("mix probe source", f.type, (ssize_t)n);
        if (d.dirty >> 1 & 1)
            fresh.insert(s->first);
    }
    if constexpr (kUp)
        upload(g, (const unsigned char*)&f + gp::frame_bytes(f.cmd.count));
    else
        for (uint32_t id : fresh)
            gl_rebind(g, g.bufs[id], nullptr, 0);
    const Buf& t = g.bufs[c.target];
    double at = 0;
    if (g.draw_time) {
        g.gl.Finish();
        at = mono_us();
    }
    bool mixed = false;
    for (uint32_t i = 0; i < c.count; i++) {
        const GlDraw& d = c.draws[i];
        fd::GlRect r{std::max(d.clip.x0, c.damage.x0), std::max(d.clip.y0, c.damage.y0),
                     std::min(d.clip.x1, c.damage.x1), std::min(d.clip.y1, c.damage.y1)};
        if (d.op != GlOp::Mix || !(d.mode & fd::kGlMixHalf) || r.x0 >= r.x1 || r.y0 >= r.y1)
            continue;
        if (!mixed)
            mix_target(g, t);
        mixed = true;
        fd::GlRect m = mix_region(g, r), q = mix_region(g, quad_rect(d, (float)t.w, (float)t.h));
        scissor(g, fd::GlRect{std::max(m.x0 - 1, q.x0), std::max(m.y0 - 1, q.y0), std::min(m.x1 + 1, q.x1),
                              std::min(m.y1 + 1, q.y1)});
        draw_mix(g, d, true);
    }
    draw_timed(g, 0, at);
    target_kind(g, t.role == gp::Role::Group);
    g.gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
    g.gl.BindFramebuffer(GL_FRAMEBUFFER, t.fbo);
    g.gl.Viewport(0, 0, (GLsizei)t.w, (GLsizei)t.h);
    g.vw = (float)t.w;
    g.vh = (float)t.h;
    scissor(g, c.damage);
    g.gl.ClearColor((c.ground >> 16 & 0xFF) / 255.0f, (c.ground >> 8 & 0xFF) / 255.0f, (c.ground & 0xFF) / 255.0f, 0);
    if (!g.no_clear && !(c.flags & fd::kGlCmdNoClear))
        g.gl.Clear(GL_COLOR_BUFFER_BIT);
    for (uint32_t i = 0; i < c.count; i++) {
        const GlDraw& d = c.draws[i];
        fd::GlRect r{std::max(d.clip.x0, c.damage.x0), std::max(d.clip.y0, c.damage.y0),
                     std::min(d.clip.x1, c.damage.x1), std::min(d.clip.y1, c.damage.y1)};
        if (r.x0 >= r.x1 || r.y0 >= r.y1)
            continue;
        scissor(g, r);
        if (d.op == GlOp::Mix && (d.mode & fd::kGlMixHalf))
            mix_upscale(g, d);
        else if (d.op == GlOp::Mix)
            draw_mix(g, d, false);
        else
            draw(g, d);
        draw_timed(g, i + 1, at);
    }
    draw_times_say(g, c);
    double issued = g.frame_time ? mono_us() : 0;
    tail_say(g, f, n, recv, issued);
    if constexpr (!kNative) {
        queue(g, f.seq, c, recv, issued);
        return;
    }
    int fence = gl_end(g, t);
    double end = g.frame_time ? mono_us() : 0;
    gp::Done d;
    d.seq = f.seq;
    d.err = g.gl.GetError();
    if (fence < 0 && !d.err)
        d.err = gp::kErrFence;
    d.flags = fence >= 0 ? gp::kDoneFence : 0;
    bool sent = send_msg(&d, sizeof d, fence);
    if (fence >= 0)
        close(fence);
    if (!sent)
        _exit(4);
    frame_say(g, f.seq, recv, issued, end);
}

void on_spans(Gpu& g, const unsigned char* m, size_t n)
{
    static const fd::GlFrameCmd none{};
    gp::SpanMsg h;
    memcpy(&h, m, sizeof h);
    const unsigned char* t = m + sizeof h;
    auto info_of = [&](uint32_t id) {
        auto it = g.bufs.find(id);
        return it == g.bufs.end() ? gp::BufInfo{} : gp::BufInfo{it->second.role, it->second.w, it->second.h};
    };
    if (!gp::spans_ok(t, n - sizeof h, info_of) || undrawn_bytes(t, nullptr) > kSpanCap)
        bad("span message", h.type, (ssize_t)n);
    upload(g, t);
    queue(g, h.seq, none, 0, 0);
}

void gl_preflight()
{
    long off = 0;
    if constexpr (kBgal)
        if (!bgal::tls_guard_ok(&off))
            init_fail(gp::kErrSetup, "tls guard offset %ld", off);
    for (const char* n : fd::board::kGlHelperNodes)
        if (access(n, R_OK | W_OK) != 0)
            init_fail(gp::kErrNode, "%s: %s", n, strerror(errno));
}

}

int main()
{
    prctl(PR_SET_NAME, "funeos-gl", 0, 0, 0);
    sigset_t all;
    sigfillset(&all);
    fd::crash::fault_mask(&all);
    sigprocmask(SIG_SETMASK, &all, nullptr);
    signal(SIGXFSZ, SIG_IGN);
    rlimit fl{};
    if (getrlimit(RLIMIT_FSIZE, &fl) == 0 && fl.rlim_cur != RLIM_INFINITY)
        g_log_cap = fl.rlim_cur;
    g_bulk_keep = getenv("FUNEOS_GL_FRAMETIME") ? kOwnRoom : kSayRoom;
    if constexpr (kBgal)
        bgal::log_to(log_bulk);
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
    const char* bd = getenv("FUNEOS_GL_BOARD");
    if (!bd || std::to_string(fd::board::kGlBoard) != bd)
        init_fail(gp::kErrSetup, "FUNEOS_GL_BOARD %s, want %u", bd ? bd : "unset", fd::board::kGlBoard);
    gl_preflight();
    static Gpu g;
    up(g);
    gp::Hello h;
    h.caps = gp::kCapNeed;
    h.max_tex = g.max_tex > 0 ? (uint32_t)g.max_tex : 0;
    if (!send_msg(&h, sizeof h))
        _exit(4);
    alignas(8) static unsigned char buf[gp::kMsgMax];
    for (;;) {
        if constexpr (kWin)
            await_msg(g);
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
        else if (kUp && type == gp::kSpans && n >= (ssize_t)sizeof(gp::SpanMsg))
            on_spans(g, buf, (size_t)n);
        else if (type == gp::kQuit && n == (ssize_t)sizeof(gp::Quit))
            _exit(0);
        else
            bad("unknown", type, n);
    }
}
