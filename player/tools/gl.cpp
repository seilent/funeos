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
#include <numeric>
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
#include <utility>

using namespace glc;
namespace gp = fd::glproto;
using fd::GlDraw;
using fd::GlFilter;
using fd::GlOp;

#define FRAG(src) (fd::board::kGlFragHigh ? "precision highp float;\n" src : "precision mediump float;\n" src)
#define GROUND_DG \
    "vec3 dg(vec3 g, float m) {\n" \
    "  float n = 255.0 - m, na = floor(n / 16.0), nb = n - 16.0 * na;\n" \
    "  vec3 ga = floor(g / 16.0), gb = g - 16.0 * ga;\n" \
    "  vec3 d = ga * na + floor((ga * nb + gb * na + floor(gb * nb / 16.0)) / 16.0);\n" \
    "  return mix(mix(d, vec3(255.0 - m), step(254.5, g)), g, step(m, 0.5)); }\n"

namespace {

constexpr int kSock = 3;
constexpr int kWarmFenceMs = 2000;
constexpr int kUnits = fd::kGlSrcs + 1;
constexpr bool kBgal = fd::board::kGlLoader == fd::board::GlLoader::Bgal;
constexpr bool kNative = fd::board::kGlNeed & gp::kCapFence;
constexpr bool kWin = !(fd::board::kGlNeed & gp::kCapSurfaceless);
constexpr bool kUp = fd::board::kGlUpSpans > 0;
constexpr bool kBack = fd::board::kGlReadOut;
constexpr bool kBare = fd::board::kGlFragHigh;
constexpr int kRimPx = 60000;
static_assert(!kUp || !kNative, "an upload span board acks its span messages through the frame queue");
static_assert(kUp == (kWin || kBack) && !(kWin && kBack),
              "an upload span board shows its frames in a window or reads them back into the scanout buffers");
static_assert(fd::board::kGlOwnAhead == 0 || (fd::board::kGlOwnCopy && !kUp && kNative),
              "ahead copies go into owned textures, on a native board with no upload spans");
constexpr EGLint kWindowBit = 0x0004;
constexpr unsigned kSyncFence = 0x30F9;
constexpr EGLint kSyncFlush = 0x0001;
constexpr EGLint kSatisfied = 0x30F6;
constexpr uint64_t kForever = ~0ull;
constexpr GLenum kCommandsDone = 0x9117, kSignaled = 0x911A, kWaitExpired = 0x911B, kConditionDone = 0x911C,
                 kWaitFailed = 0x911D;
constexpr GLenum kPackBuffer = 0x88EB, kStreamRead = 0x88E1;
constexpr GLbitfield kMapRead = 1;
constexpr GLenum kOneMinusDstAlpha = 0x0305;
constexpr GLint kRepeat = 0x2901;
constexpr int kToFrame = 0, kToGroup = 1, kToGround = 2, kToVeil = 3, kToGlass = 4, kToAdd = 5;
constexpr uint64_t kSyncMaxNs = 10000000000ull;
constexpr GLenum kBgra = 0x80E1;
constexpr uint32_t kHalfTexels = 1024;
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

const char* kFsMixHead = FRAG("uniform sampler2D s0;\n"
                              "uniform sampler2D s1;\n"
                              "uniform sampler2D s2;\n"
                              "uniform vec4 c0;\n"
                              "uniform vec4 c1;\n"
                              "uniform vec4 c2;\n"
                              "uniform vec4 col;\n"
                              "uniform vec4 wt;\n"
                              "uniform float k;\n"
                              "varying highp vec2 v0;\n"
                              "varying highp vec2 v1;\n"
                              "varying highp vec2 v2;\n"
                              "void main() { vec3 v = col.rgb;\n");

const char* kFsMixSrc[3] = {"  v += texture2D(s0, clamp(v0, c0.xy, c0.zw)).rgb * wt.x;\n",
                            "  v += texture2D(s1, clamp(v1, c1.xy, c1.zw)).rgb * wt.y;\n",
                            "  v += texture2D(s2, clamp(v2, c2.xy, c2.zw)).rgb * wt.z;\n"};

const char* kFsMixIn[3] = {"  v += texture2D(s0, v0).rgb * wt.x;\n", "  v += texture2D(s1, v1).rgb * wt.y;\n",
                           "  v += texture2D(s2, v2).rgb * wt.z;\n"};

const char* kFsMixEnd = "  gl_FragColor = vec4(v, k); }\n";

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

const char* kFsTone = FRAG("uniform sampler2D s0;\n"
                           "uniform float a;\n"
                           "uniform float k;\n"
                           "uniform vec4 c0;\n"
                           "uniform vec4 ex;\n"
                           "uniform float lum;\n"
                           "varying highp vec2 v0;\n"
                           "void main() { vec3 t = floor(texture2D(s0, clamp(v0, c0.xy, c0.zw)).rgb * 255.0 + 0.5);\n"
                           "  t = mix(t, vec3(floor(dot(t, vec3(0.25, 0.625, 0.125)))), lum);\n"
                           "  vec3 e = clamp(floor(t * ex.x + 0.5) + ex.y, 0.0, 255.0);\n"
                           "  e = floor(e + (ex.w - e) * ex.z + 0.5) / 255.0;\n"
                           "  gl_FragColor = vec4(e * a, a * k); }\n");

const char* kFsExpoLean = FRAG("uniform sampler2D s0;\n"
                               "uniform vec4 c0;\n"
                               "uniform vec4 cp;\n"
                               "uniform vec4 up;\n"
                               "varying highp vec2 v0;\n"
                               "void main() { gl_FragColor = texture2D(s0, clamp(v0, c0.xy, c0.zw)) * cp + up; }\n");

const char* kFsToneLean = FRAG("uniform sampler2D s0;\n"
                               "uniform vec4 c0;\n"
                               "uniform vec4 cp;\n"
                               "uniform vec4 up;\n"
                               "uniform vec4 lim;\n"
                               "varying highp vec2 v0;\n"
                               "void main() { vec4 c = texture2D(s0, clamp(v0, c0.xy, c0.zw)) * cp + up;\n"
                               "  gl_FragColor = vec4(clamp(c.rgb, lim.x, lim.y), c.a); }\n");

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

const char* kFsTexBare = FRAG("uniform sampler2D s0;\n"
                              "uniform vec4 cp;\n"
                              "varying highp vec2 v0;\n"
                              "void main() { gl_FragColor = texture2D(s0, v0) * cp; }\n");

const char* kFsCoverBare[4] = {FRAG("uniform sampler2D s0;\n"
                                    "uniform vec4 cp;\n"
                                    "varying highp vec2 v0;\n"
                                    "void main() { gl_FragColor = texture2D(s0, v0).r * cp; }\n"),
                               FRAG("uniform sampler2D s0;\n"
                                    "uniform vec4 cp;\n"
                                    "varying highp vec2 v0;\n"
                                    "void main() { gl_FragColor = texture2D(s0, v0).g * cp; }\n"),
                               FRAG("uniform sampler2D s0;\n"
                                    "uniform vec4 cp;\n"
                                    "varying highp vec2 v0;\n"
                                    "void main() { gl_FragColor = texture2D(s0, v0).b * cp; }\n"),
                               FRAG("uniform sampler2D s0;\n"
                                    "uniform vec4 cp;\n"
                                    "varying highp vec2 v0;\n"
                                    "void main() { gl_FragColor = texture2D(s0, v0).a * cp; }\n")};

const char* kVsShots = "attribute vec2 p;\n"
                       "uniform mat4 m;\n"
                       "uniform vec4 st0;\n"
                       "uniform vec4 st1;\n"
                       "uniform vec4 st2;\n"
                       "varying highp vec2 v0;\n"
                       "varying highp vec2 v1;\n"
                       "void main() { gl_Position = m * vec4(p, 0.0, 1.0);\n"
                       "  v0 = st0.xy + p.x * st0.zw + p.y * st1.xy; v1 = st1.zw + p.x * st2.xy + p.y * st2.zw; }\n";

const char* kFsShots = FRAG("uniform sampler2D s0;\n"
                            "uniform sampler2D s1;\n"
                            "uniform vec4 cp;\n"
                            "uniform vec4 wt;\n"
                            "uniform vec4 up;\n"
                            "varying highp vec2 v0;\n"
                            "varying highp vec2 v1;\n"
                            "void main() { gl_FragColor = texture2D(s0, v0) * cp + (texture2D(s1, v1) * wt + up); }\n");

const char* kFsShotsLim = FRAG("uniform sampler2D s0;\n"
                               "uniform sampler2D s1;\n"
                               "uniform vec4 cp;\n"
                               "uniform vec4 up;\n"
                               "uniform vec4 lim;\n"
                               "varying highp vec2 v0;\n"
                               "varying highp vec2 v1;\n"
                               "void main() { vec3 a = clamp(texture2D(s0, v0).rgb * cp.x + up.x, lim.x, lim.y);\n"
                               "  vec3 b = clamp(texture2D(s1, v1).rgb * cp.x + up.x, lim.x, lim.y);\n"
                               "  gl_FragColor = vec4(mix(a, b, cp.y), up.w); }\n");

const char* kVsGrain = "attribute vec4 p;\n"
                       "uniform mat4 m;\n"
                       "uniform vec4 st0;\n"
                       "varying highp float v0;\n"
                       "void main() { gl_Position = m * vec4(p.xy + st0.xy, 0.0, 1.0);\n"
                       "  gl_PointSize = st0.z; v0 = p.z / 255.0; }\n";

const char* kFsGrain = FRAG("uniform vec4 cp;\n"
                            "varying highp float v0;\n"
                            "void main() { gl_FragColor = cp * v0; }\n");

const char* kFsGround = FRAG("uniform sampler2D s0;\n"
                             "uniform vec4 col;\n"
                             "uniform float a;\n"
                             "uniform float k;\n"
                             "uniform vec4 c0;\n"
                             "varying highp vec2 v0;\n" GROUND_DG
                             "void main() { vec4 t = floor(texture2D(s0, clamp(v0, c0.xy, c0.zw)) * 255.0 + 0.5);\n"
                             "  vec3 v = min(t.rgb + dg(floor(col.rgb * 255.0 + 0.5), t.a), 255.0);\n"
                             "  gl_FragColor = vec4(v / 255.0, a * k); }\n");

const char* kFsReground = FRAG("uniform sampler2D s0;\n"
                               "uniform vec4 col;\n"
                               "uniform vec4 rec;\n"
                               "uniform float a;\n"
                               "uniform float k;\n"
                               "uniform vec4 c0;\n"
                               "varying highp vec2 v0;\n" GROUND_DG
                               "void main() { vec4 t = floor(texture2D(s0, clamp(v0, c0.xy, c0.zw)) * 255.0 + 0.5);\n"
                               "  vec3 gf = floor(col.rgb * 255.0 + 0.5);\n"
                               "  vec3 gr = floor(rec.rgb * 255.0 + 0.5);\n"
                               "  vec3 v = clamp(t.rgb - dg(gr, t.a) + dg(gf, t.a), 0.0, 255.0);\n"
                               "  gl_FragColor = vec4(v / 255.0, a * k); }\n");

const char* kFsUnground = FRAG("uniform sampler2D s0;\n"
                               "uniform vec4 rec;\n"
                               "uniform float a;\n"
                               "uniform float k;\n"
                               "uniform vec4 c0;\n"
                               "varying highp vec2 v0;\n"
                               "void main() { vec4 t = texture2D(s0, clamp(v0, c0.xy, c0.zw));\n"
                               "  vec3 v = max(t.rgb - rec.rgb * (1.0 - t.a), 0.0);\n"
                               "  gl_FragColor = vec4(v, t.a * k) * a; }\n");

const char* kFsScrim = FRAG("uniform sampler2D s0;\n"
                            "uniform vec4 col;\n"
                            "uniform float a;\n"
                            "uniform float k;\n"
                            "uniform vec4 c0;\n"
                            "varying highp vec2 v0;\n"
                            "void main() { vec4 t = texture2D(s0, clamp(v0, c0.xy, c0.zw));\n"
                            "  vec4 c = vec4(t.rgb * col.a + col.rgb * t.a, t.a) * a;\n"
                            "  gl_FragColor = vec4(c.rgb, c.a * k); }\n");

const char* kVsGlass =
    "attribute vec2 p;\n"
    "uniform mat4 m;\n"
    "uniform vec4 st0;\n"
    "uniform vec4 c0;\n"
    "uniform vec4 c1;\n"
    "uniform vec4 c2;\n"
    "uniform vec4 col;\n"
    "uniform vec4 rec;\n"
    "uniform vec4 ex;\n"
    "uniform vec4 wt;\n"
    "uniform vec4 opq;\n"
    "uniform vec4 sel;\n"
    "uniform float k;\n"
    "uniform float a;\n"
    "varying highp vec2 v0;\n"
    "varying highp vec2 v1;\n"
    "varying highp vec2 v2;\n"
    "varying highp vec4 v3;\n"
    "varying highp vec2 v4;\n"
    "varying highp vec2 v5;\n"
    "float ease(float x) { x = clamp(x, 0.0, 1.0); return x * x * (3.0 - 2.0 * x); }\n"
    "void main() { float y = p.y, mid = abs(y - 0.55), low = y + wt.w;\n"
    "  float go = mix(c2.x, c2.y, ease(c2.z - opq.z * abs(y - c2.w))) * (1.0 - rec.x) + wt.z;\n"
    "  float turn = (wt.y - go) * (1.0 - rec.x);\n"
    "  float from = clamp(turn - opq.w, 0.0, rec.w), to = clamp(turn + opq.w, 0.0, rec.w);\n"
    "  float x = from * min(p.x, 1.0) + (to - from) * clamp(p.x - 1.0, 0.0, 1.0)\n"
    "    + (rec.w - to) * max(p.x - 2.0, 0.0);\n"
    "  float side = x * ex.w, u = 1.0 - abs(mod((x + go) / ex.x, 2.0) - 1.0);\n"
    "  low = low - 2.0 * max(low - 1.0, 0.0) + 2.0 * max(low - 2.0, 0.0);\n"
    "  vec2 at = clamp(vec2(u, low), opq.xy, 1.0 - opq.xy), down = vec2(0.0, rec.x * ex.y);\n"
    "  v0 = c0.xy + at * c0.zw + down;\n"
    "  v1 = c1.xy + at * c1.zw + down;\n"
    "  v2 = vec2(x, y * ex.z) * wt.x;\n"
    "  float open = mix(ease((k * sel.z - 1.0 + side) * sel.x), ease((k * sel.w - mid) * sel.y), rec.x) * rec.z;\n"
    "  v3 = vec4(col.rgb * (rec.x * (1.0 - open)) - 0.5 / 255.0, 1.0);\n"
    "  float song = mix(ease((a * sel.z - mix(1.0 - side, side, rec.y)) * sel.x), ease((a * sel.w - mid) * sel.y),\n"
    "    rec.x);\n"
    "  v4 = vec2(open, song);\n"
    "  v5 = st0.xy + vec2(x / rec.w, y) * st0.zw;\n"
    "  gl_Position = m * vec4(x / rec.w, y, 0.0, 1.0); }\n";

const char* kVsPlate =
    "attribute vec2 p;\n"
    "uniform mat4 m;\n"
    "uniform vec4 st0;\n"
    "uniform vec4 c0;\n"
    "uniform vec4 c1;\n"
    "uniform vec4 c2;\n"
    "uniform vec4 col;\n"
    "uniform vec4 rec;\n"
    "uniform vec4 ex;\n"
    "uniform vec4 wt;\n"
    "uniform vec4 opq;\n"
    "uniform vec4 sel;\n"
    "uniform float k;\n"
    "uniform float a;\n"
    "varying highp vec2 v0;\n"
    "varying highp vec2 v1;\n"
    "varying highp vec2 v2;\n"
    "varying highp vec4 v3;\n"
    "varying highp vec2 v4;\n"
    "float ease(float x) { x = clamp(x, 0.0, 1.0); return x * x * (3.0 - 2.0 * x); }\n"
    "void main() { vec4 to = m * vec4(p, 0.0, 1.0);\n"
    "  vec2 at = to.xy / to.w, s = at * 0.5 + 0.5;\n"
    "  float x = s.x * rec.w, y = s.y, mid = abs(y - 0.55), side = x * ex.w;\n"
    "  float low = min(y, 1.0) + wt.w;\n"
    "  float go = mix(c2.x, c2.y, ease(c2.z - opq.z * abs(y - c2.w))) * (1.0 - rec.x) + wt.z;\n"
    "  float u = 1.0 - abs(mod((x + go) / ex.x, 2.0) - 1.0);\n"
    "  low = low - 2.0 * max(low - 1.0, 0.0) + 2.0 * max(low - 2.0, 0.0);\n"
    "  vec2 in_tile = clamp(vec2(u, low), opq.xy, 1.0 - opq.xy);\n"
    "  v0 = c0.xy + in_tile * c0.zw;\n"
    "  v1 = c1.xy + in_tile * c1.zw;\n"
    "  v2 = vec2(x, y * ex.z) * wt.x;\n"
    "  float open = mix(ease((k * sel.z - 1.0 + side) * sel.x), ease((k * sel.w - mid) * sel.y), rec.x) * rec.z;\n"
    "  float song = mix(ease((a * sel.z - mix(1.0 - side, side, rec.y)) * sel.x), ease((a * sel.w - mid) * sel.y),\n"
    "    rec.x);\n"
    "  v3 = mix(st0, vec4(col.rgb, 1.0) * wt.y, open) - vec4(vec3(0.5 / 255.0), 0.0);\n"
    "  v4 = vec2(open * col.a * wt.y, song);\n"
    "  gl_Position = vec4(at, 0.0, 1.0); }\n";

std::string plate_fs(bool two)
{
    std::string f = FRAG("uniform sampler2D s0;\n"
                         "uniform sampler2D s1;\n"
                         "varying highp vec2 v0;\n"
                         "varying highp vec2 v2;\n"
                         "varying highp vec4 v3;\n"
                         "varying highp vec2 v4;\n");
    f += two ? "varying highp vec2 v1;\n" : "";
    f += "void main() { vec3 n = texture2D(s1, v2).rgb * (1.0 / 255.0) + v3.rgb;\n";
    f += two ? "  vec3 c = mix(texture2D(s0, v1).rgb, texture2D(s0, v0).rgb, v4.y);\n"
             : "  vec3 c = texture2D(s0, v0).rgb;\n";
    f += "  gl_FragColor = vec4(c * v4.x + n, v3.a); }\n";
    return f;
}

std::string glass_fs(bool page, bool two)
{
    std::string f = FRAG("uniform sampler2D s0;\n"
                         "uniform sampler2D s1;\n"
                         "varying highp vec2 v0;\n"
                         "varying highp vec2 v2;\n"
                         "varying highp vec4 v3;\n"
                         "varying highp vec2 v4;\n");
    f += two ? "varying highp vec2 v1;\n" : "";
    f += page ? "uniform sampler2D s2;\nvarying highp vec2 v5;\n" : "";
    f += "void main() { vec4 n = texture2D(s1, v2) * (1.0 / 255.0) + v3;\n";
    f += two ? "  vec4 c = mix(texture2D(s0, v1), texture2D(s0, v0), v4.y);\n" : "  vec4 c = texture2D(s0, v0);\n";
    f += page ? "  gl_FragColor = c * v4.x + n + texture2D(s2, v5); }\n" : "  gl_FragColor = c * v4.x + n; }\n";
    return f;
}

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

const char* kFsTurn = FRAG("uniform sampler2D s0;\n"
                           "uniform float a;\n"
                           "uniform float k;\n"
                           "uniform vec4 c0;\n"
                           "uniform vec4 opq;\n"
                           "varying highp vec2 v0;\n"
                           "varying highp vec2 v1;\n"
                           "void main() { vec4 t = texture2D(s0, clamp(v0, c0.xy, c0.zw)) * 0.5;\n"
                           "  t += texture2D(s0, clamp(v1, c0.xy, c0.zw)) * 0.5; t.a = max(t.a, opq.x);\n"
                           "  vec4 c = t * a; gl_FragColor = vec4(c.rgb, c.a * k); }\n");

const char* kFsTurnCover = FRAG("uniform sampler2D s0;\n"
                                "uniform vec4 col;\n"
                                "uniform float a;\n"
                                "uniform float k;\n"
                                "uniform vec4 c0;\n"
                                "uniform vec4 sel;\n"
                                "varying highp vec2 v0;\n"
                                "varying highp vec2 v1;\n"
                                "void main() { vec4 t = texture2D(s0, clamp(v0, c0.xy, c0.zw)) * 0.5;\n"
                                "  t += texture2D(s0, clamp(v1, c0.xy, c0.zw)) * 0.5; float c = dot(t, sel) * a;\n"
                                "  gl_FragColor = vec4(col.rgb * c, c * k); }\n");

const char* kFsTurnMix = FRAG("uniform sampler2D s0;\n"
                              "uniform sampler2D s1;\n"
                              "uniform float a;\n"
                              "uniform float k;\n"
                              "uniform vec4 c0;\n"
                              "uniform vec4 c1;\n"
                              "uniform vec4 opq;\n"
                              "varying highp vec2 v0;\n"
                              "varying highp vec2 v1;\n"
                              "varying highp vec2 v2;\n"
                              "void main() { vec4 t = texture2D(s0, clamp(v0, c0.xy, c0.zw)); t.a = max(t.a, opq.x);\n"
                              "  vec4 u = texture2D(s1, clamp(v1, c1.xy, c1.zw)) * 0.5;\n"
                              "  u += texture2D(s1, clamp(v2, c1.xy, c1.zw)) * 0.5; u.a = max(u.a, opq.y);\n"
                              "  vec4 c = (u + t * (1.0 - u.a)) * a; gl_FragColor = vec4(c.rgb, c.a * k); }\n");

const char* kFsScrimOver = FRAG("uniform sampler2D s0;\n"
                                "uniform sampler2D s1;\n"
                                "uniform vec4 col;\n"
                                "uniform vec4 wt;\n"
                                "uniform float a;\n"
                                "uniform float k;\n"
                                "uniform vec4 c0;\n"
                                "uniform vec4 c1;\n"
                                "varying highp vec2 v0;\n"
                                "varying highp vec2 v1;\n"
                                "void main() { vec4 t = texture2D(s0, clamp(v0, c0.xy, c0.zw));\n"
                                "  vec4 u = texture2D(s1, clamp(v1, c1.xy, c1.zw)) * wt.x;\n"
                                "  vec4 p = vec4(t.rgb * (1.0 - col.a) + col.rgb * col.a * t.a, t.a);\n"
                                "  vec4 c = (u + p * (1.0 - u.a)) * a; gl_FragColor = vec4(c.rgb, c.a * k); }\n");

const char* kFsScrimOverX = "precision mediump float;\n"
                            "uniform sampler2D s0;\n"
                            "uniform sampler2D s1;\n"
                            "uniform vec4 col;\n"
                            "uniform vec4 wt;\n"
                            "uniform float a;\n"
                            "uniform float k;\n"
                            "uniform vec4 c0;\n"
                            "uniform vec4 c1;\n"
                            "uniform vec4 opq;\n"
                            "varying mediump vec2 v0;\n"
                            "varying mediump vec2 v1;\n"
                            "void main() { vec4 t = texture2D(s0, clamp(v0, c0.xy, c0.zw)); t.a = max(t.a, opq.x);\n"
                            "  vec4 u = texture2D(s1, clamp(v1, c1.xy, c1.zw)); u.a = max(u.a, opq.y); u *= wt.x;\n"
                            "  vec4 p = vec4(t.rgb * (1.0 - col.a) + col.rgb * col.a * t.a, t.a);\n"
                            "  vec4 c = (u + p * (1.0 - u.a)) * a; gl_FragColor = vec4(c.rgb, c.a * k); }\n";

const float kQuad[] = {0, 0, 1, 0, 0, 1, 1, 1};

constexpr size_t kOwnRoom = 28672;
constexpr size_t kSayRoom = 4096;
constexpr size_t kLogFullLen = sizeof "funeos-gl: log full, 4294967295 lines dropped\n" - 1;
constexpr size_t kBulkFullLen = sizeof "funeos-gl: bgal and vendor lines stop, 4294967295 dropped\n" - 1;
static_assert(sizeof "funeos-gl: drawtime us over 1000 frames:" +
                      fd::kGlMaxDraws * (sizeof " d95:255/4294967295 99999999" - 1) +
                      (fd::kGlMaxDraws > 100 ? fd::kGlMaxDraws - 100 : 0) <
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

uint32_t g_making = gp::kLates;

[[noreturn]] void init_fail(uint32_t err, const char* fmt, ...)
{
    gp::Hello h;
    h.err = err;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(h.why, sizeof h.why, fmt, ap);
    va_end(ap);
    if (g_making != gp::kLates) {
        say("program %s not made: %s", gp::kLateNames[g_making], h.why);
        gp::Ack a;
        a.type = gp::kMade;
        a.id = g_making;
        send_msg(&a, sizeof a);
        _exit(1);
    }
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
          sel = -1, st2 = -1, c2 = -1, wt = -1, opq = -1, ex = -1, lum = -1, rec = -1, cp = -1, up = -1,
          lim = -1;
};

struct Buf {
    gp::Role role = gp::Role::Layer;
    uint32_t w = 0, h = 0, fourcc = 0;
    void* img = nullptr;
    GLuint tex = 0, fbo = 0, own = 0, own_fbo = 0;
    GLint filter = GL_NEAREST, own_filter = GL_NEAREST;
    bool owned = false;
    uint64_t failed = 0;
    fd::GlRect lost{};
    GLenum blank = 0;
    bool bare = false;
    uint32_t top = 0, pitch = 0;
    int fd = -1;
    std::vector<Buf> pics;
};

struct Span : gp::Span {
};

struct Strip {
    uint32_t id = 0;
    uint64_t at = 0;
    Buf b;
};

struct OwnSum {
    double at = -1;
    uint32_t frames = 0, rebinds = 0, copied = 0, lines = 0, ahead = 0;
    uint64_t bytes = 0, ahead_bytes = 0;
    std::map<uint32_t, uint32_t> ids;
};

constexpr size_t kGrains = 8;

struct Grain {
    uint32_t mode = 0;
    int w = 0, h = 0, x0 = 0, x1 = 0;
    std::vector<uint16_t> at;
    std::vector<GLint> row;
};

struct Gpu {
    Egl egl{};
    Gl gl{};
    EGLDisplay dpy = nullptr;
    EGLContext ctx = nullptr;
    Prog fill, tex, expo, tone, strip, cover, ground, reground, unground, scrim, over, mix, mixn[3], mixin[3];
    Prog texin, expoin, tonein, coverin, expol, tonel, expolin, tonelin, texb, coverb[4], grain, shots, shotsl;
    Prog turn, turncover, turnmix;
    std::vector<Grain> grains;
    Prog glass[2][2];
    Prog plate[2];
    Buf noise;
    uint32_t last = 0;
    std::vector<Prog> linked;
    std::vector<std::pair<uint32_t, fd::GlRect>> after;
    std::set<uint32_t> bound;
    std::vector<Strip> strips;
    uint32_t after_err = 0;
    bool strip_on = true, snap_on = true, lean_on = true, own_log = false, no_clear = false, slot_read = false;
    int draw_time = 0, timed = 0, frame_time = 0, frame_lines = 0, tail_lines = 0, own_lines = 0, own_made = 0;
    int issue_slow = 0;
    uint64_t msgs = 0;
    GLint max_tex = 0;
    uint32_t made = 0;
    std::vector<double> draw_us;
    std::vector<float> issue_us;
    std::vector<std::string> issue_last;
    float lin_off = fd::kGlLinOff, tie = 0, vw = 0, vh = 0;
    std::map<uint32_t, Buf> bufs;
    std::vector<Buf> spare;
    OwnSum sum;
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
    uint32_t seq = 0, target = 0, err = 0;
    void* sync = nullptr;
    std::vector<PendSrc> src;
    bool back = false;
    bool show = true;
    bool slot = false;
    fd::GlRect rect;
    double recv = 0, issued = 0, end = 0;
    double at = 0;
    int work = 0;
};

constexpr int kTook = 8;
constexpr double kTookLeadUs = 1500, kTookRestUs = 100000;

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
    std::vector<uint32_t> drawn;
    double took[kTook] = {};
    int took_work[kTook] = {};
    int took_n = 0;
    double done_at = 0, shown_at = 0;
    bool slept = false;
};

Win& win()
{
    static Win w;
    return w;
}

struct Out {
    GLuint pbo = 0;
    uint32_t pitch = 0;
    size_t size = 0;
};

struct Back {
    void* (*FenceSync)(GLenum, GLbitfield) = nullptr;
    GLenum (*ClientWaitSync)(void*, GLbitfield, uint64_t) = nullptr;
    void (*DeleteSync)(void*) = nullptr;
    void (*GenBuffers)(GLsizei, GLuint*) = nullptr;
    void (*DeleteBuffers)(GLsizei, const GLuint*) = nullptr;
    void (*BindBuffer)(GLenum, GLuint) = nullptr;
    void (*BufferData)(GLenum, intptr_t, const void*, GLenum) = nullptr;
    void* (*MapBufferRange)(GLenum, intptr_t, intptr_t, GLbitfield) = nullptr;
    GLboolean (*UnmapBuffer)(GLenum) = nullptr;
    std::map<const void*, Out> outs;
};

Back& back()
{
    static Back b;
    return b;
}

void* sync_make(Gpu& g)
{
    if constexpr (kBack)
        return back().FenceSync(kCommandsDone, 0);
    else
        return g.egl.CreateSyncKHR(g.dpy, kSyncFence, nullptr);
}

EGLint sync_wait(Gpu& g, void* sync, EGLint flags, uint64_t ns)
{
    if constexpr (kBack) {
        GLenum r;
        do
            r = back().ClientWaitSync(sync, (GLbitfield)flags, std::min(ns, kSyncMaxNs));
        while (r == kWaitExpired && ns == kForever);
        return r == kSignaled || r == kConditionDone ? kSatisfied : (EGLint)r;
    } else {
        return win().ClientWaitSyncKHR(g.dpy, sync, flags, ns);
    }
}

void sync_free(Gpu& g, void* sync)
{
    if constexpr (kBack)
        back().DeleteSync(sync);
    else
        g.egl.DestroySyncKHR(g.dpy, sync);
}

void* back_open(const gp::Import& m, int fd)
{
    size_t size = (size_t)m.h * m.pitch;
    void* p = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (p == MAP_FAILED) {
        say("import %u scanout map: %s", m.id, strerror(errno));
        return nullptr;
    }
    Back& b = back();
    Out o;
    o.pitch = m.pitch;
    o.size = size;
    b.GenBuffers(1, &o.pbo);
    b.BindBuffer(kPackBuffer, o.pbo);
    b.BufferData(kPackBuffer, (intptr_t)((size_t)m.w * m.h * 4), nullptr, kStreamRead);
    b.BindBuffer(kPackBuffer, 0);
    b.outs[p] = o;
    return p;
}

bool back_close(void* p)
{
    Back& b = back();
    auto it = b.outs.find(p);
    if (it == b.outs.end())
        return false;
    b.DeleteBuffers(1, &it->second.pbo);
    munmap(p, it->second.size);
    b.outs.erase(it);
    return true;
}

void back_read(Gpu& g, const Buf& t, const fd::GlRect& r)
{
    Back& b = back();
    g.gl.BindFramebuffer(GL_FRAMEBUFFER, t.fbo);
    b.BindBuffer(kPackBuffer, b.outs[t.img].pbo);
    g.gl.ReadPixels(r.x0, r.y0, r.x1 - r.x0, r.y1 - r.y0, kBgra, GL_UNSIGNED_BYTE, nullptr);
    b.BindBuffer(kPackBuffer, 0);
}

bool back_copy(const Buf& t, const fd::GlRect& r)
{
    Back& b = back();
    const Out& o = b.outs[t.img];
    size_t row = (size_t)(r.x1 - r.x0) * 4, rows = (size_t)(r.y1 - r.y0);
    b.BindBuffer(kPackBuffer, o.pbo);
    const uint8_t* src = (const uint8_t*)b.MapBufferRange(kPackBuffer, 0, (intptr_t)(row * rows), kMapRead);
    uint8_t* dst = (uint8_t*)t.img + (size_t)r.y0 * o.pitch + (size_t)r.x0 * 4;
    for (size_t y = 0; src && y < rows; y++)
        memcpy(dst + y * o.pitch, src + y * row, row);
    bool ok = src && b.UnmapBuffer(kPackBuffer);
    b.BindBuffer(kPackBuffer, 0);
    return ok;
}

const char* medium(const char* src)
{
    static std::string m;
    m = src;
    for (size_t at = 0; (at = m.find("varying highp ", at)) != std::string::npos; at += 16)
        m.replace(at, 14, "varying mediump ");
    return m.c_str();
}

std::string unclamped(const char* src)
{
    const std::string tap = "clamp(v0, c0.xy, c0.zw)", half = "varying mediump ";
    std::string m = src;
    m.replace(m.find(tap), tap.size(), "v0");
    if (size_t at = m.find(half); at != std::string::npos)
        m.replace(at, half.size(), "varying highp ");
    return m;
}

GLuint compile(Gl& gl, GLenum type, const char* src, bool straight = false)
{
    if constexpr (!fd::board::kGlFragHigh)
        if (type == GL_FRAGMENT_SHADER && !straight)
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

Prog make_prog(Gpu& g, const char* fs, const char* vs = kVs, bool straight = false)
{
    Gl& gl = g.gl;
    Prog p;
    p.id = gl.CreateProgram();
    gl.AttachShader(p.id, compile(gl, GL_VERTEX_SHADER, vs));
    gl.AttachShader(p.id, compile(gl, GL_FRAGMENT_SHADER, fs, straight));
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
    p.wt = gl.GetUniformLocation(p.id, "wt");
    p.opq = gl.GetUniformLocation(p.id, "opq");
    p.sel = gl.GetUniformLocation(p.id, "sel");
    p.ex = gl.GetUniformLocation(p.id, "ex");
    p.lum = gl.GetUniformLocation(p.id, "lum");
    p.rec = gl.GetUniformLocation(p.id, "rec");
    p.cp = gl.GetUniformLocation(p.id, "cp");
    p.up = gl.GetUniformLocation(p.id, "up");
    p.lim = gl.GetUniformLocation(p.id, "lim");
    if (p.p < 0 || p.m < 0 || (p.k < 0 && p.cp < 0) || (!g.linked.empty() && p.p != g.linked[0].p))
        init_fail(gp::kErrGl, "program locations");
    gl.UseProgram(p.id);
    if (p.s0 >= 0)
        gl.Uniform1i(p.s0, 0);
    if (p.s1 >= 0)
        gl.Uniform1i(p.s1, 1);
    if (p.s2 >= 0)
        gl.Uniform1i(p.s2, 2);
    g.linked.push_back(p);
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

void target_kind(Gpu& g, int kind)
{
    if (g.group == kind)
        return;
    g.group = kind;
    if (kind == kToGlass)
        g.gl.BlendFuncSeparate(kOneMinusDstAlpha, GL_ONE, GL_ZERO, GL_ZERO);
    else if (kind == kToAdd)
        g.gl.BlendFuncSeparate(GL_ONE, GL_ONE, GL_ZERO, GL_ONE);
    else if (kind == kToVeil)
        g.gl.BlendFuncSeparate(GL_ONE, GL_ONE_MINUS_SRC_ALPHA, GL_ZERO, GL_ONE);
    else if (kind == kToGround)
        g.gl.BlendFuncSeparate(GL_ONE, GL_ONE_MINUS_SRC_ALPHA, GL_ZERO, GL_ONE_MINUS_SRC_ALPHA);
    else if (kind == kToGroup)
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
    bool o = own && b.owned;
    GLuint tx = o ? b.own : b.tex;
    if (g.unit_tex[unit] != tx) {
        g.unit_tex[unit] = tx;
        g.gl.BindTexture(GL_TEXTURE_2D, tx);
    }
    if (GLint& f = o ? b.own_filter : b.filter; f != filter) {
        f = filter;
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

float half_step(float v)
{
    int e = 0;
    std::frexp(v, &e);
    return fd::board::kGlFragHigh || v <= 0 ? 0.0f : std::ldexp(1.0f, e - 12);
}

void half_span(float& lo, float& hi)
{
    auto near = [](float v) {
        float s = 2 * half_step(v);
        return s > 0 ? std::floor(v / s + 0.5f) * s : v;
    };
    float a = near(lo), b = near(hi);
    if (a <= b) {
        lo = a;
        hi = b;
    }
}

void tap_rect(Gpu& g, GLint loc, const Buf& b, const fd::GlRect& r, bool linear, bool half = false)
{
    float e = linear ? 0.5f : 0.0f;
    if (loc >= 0 && half) {
        float x0 = (r.x0 + e) / (float)b.w, x1 = (r.x1 - e) / (float)b.w;
        float y0 = (r.y0 + e) / (float)b.h, y1 = (r.y1 - e) / (float)b.h;
        half_span(x0, x1);
        half_span(y0, y1);
        g.gl.Uniform4f(loc, x0, y0, x1, y1);
    } else if (loc >= 0)
        g.gl.Uniform4f(loc, (r.x0 + e) / (float)b.w, (r.y0 + e) / (float)b.h, (r.x1 - e) / (float)b.w,
                       (r.y1 - e) / (float)b.h);
}

void turn_taps(const GlDraw& d, const fd::GlRect& s, float vw, float* off)
{
    for (int e = 0; e < 2; e++) {
        float x = d.m[0] * (float)e + d.m[4] / 2 + d.m[12], w = d.m[3] * (float)e + d.m[7] / 2 + d.m[15];
        float px = std::fabs(d.m[0] * w - x * d.m[3]) * vw / 2, texels = (float)(s.x1 - s.x0) * w * w;
        float t = texels < 4 * px ? texels / px : 4.0f;
        off[e] = t <= 1 ? 0.0f : t <= 2 ? (t - 1) / 2 : t / 4;
    }
}

void turn_rect(Gpu& g, GLint loc, const Buf& b, const fd::GlRect& r, float o0, float o1)
{
    float x = (r.x0 + o0) / (float)b.w, y = r.y0 / (float)b.h;
    float w = (r.x1 - r.x0 + o1 - o0) / (float)b.w, h = (r.y1 - r.y0) / (float)b.h;
    float bx = half_step(x), by = half_step(y);
    g.gl.Uniform4f(loc, x + bx, y + by, w + half_step(x + w) - bx, h + half_step(y + h) - by);
}

const Prog* straight_of(const Gpu& g, const GlDraw& d, const Prog& p)
{
    if (&p == &g.cover)
        return &g.coverin;
    if (d.filter != GlFilter::Linear || g.bufs.at(d.src[0]).w <= kHalfTexels)
        return nullptr;
    return &p == &g.tex     ? &g.texin
           : &p == &g.expo  ? &g.expoin
           : &p == &g.tone  ? &g.tonein
           : &p == &g.expol ? &g.expolin
           : &p == &g.tonel ? &g.tonelin
                            : nullptr;
}

const Prog& prog_of(Gpu& g, const GlDraw& d)
{
    switch (d.op) {
    case GlOp::Fill:
        return g.fill;
    case GlOp::ScrimMix:
        return g.scrim;
    case GlOp::StripMix:
        return d.filter == GlFilter::Turn ? g.turnmix : g.mix;
    case GlOp::ScrimOver:
        return g.over;
    case GlOp::Strip:
        if (g.strip_on && d.filter == GlFilter::Nearest && d.fmt == fd::GlFmt::Opaque)
            return g.strip;
        return g.tex;
    default:
        if (d.scrim || d.scrim_k)
            return g.tone;
        if (d.gain != fd::kGlAlphaOne || d.lift)
            return g.expo;
        if (fd::gl_lane(d.fmt) >= 0)
            return d.filter == GlFilter::Turn ? g.turncover : g.cover;
        return d.fmt == fd::GlFmt::Ground     ? g.ground
               : d.fmt == fd::GlFmt::Reground ? g.reground
               : d.fmt == fd::GlFmt::Unground ? g.unground
               : d.filter == GlFilter::Turn   ? g.turn
                                              : g.tex;
    }
}

const Prog& lean_of(const Gpu& g, const GlDraw& d, const Prog& p)
{
    if (!g.lean_on || (&p != &g.expo && &p != &g.tone) || d.scrim & fd::kGlLuma)
        return p;
    const bool fits = d.lift >= 0 && (int)d.gain * 255 + d.lift * 256 <= 255 * 256;
    return fits || (&p == &g.expo && d.alpha == fd::kGlAlphaOne) ? g.expol : g.tonel;
}

const Prog* bare_of(const Gpu& g, const GlDraw& d, const Prog& p)
{
    if (!g.lean_on || (d.op == GlOp::Strip && !g.strip_on))
        return nullptr;
    if (&p == &g.cover)
        return &g.coverb[fd::gl_lane(d.fmt)];
    return &p == &g.tex || &p == &g.strip ? &g.texb : nullptr;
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

bool own_copy(Gpu& g, Buf& b, const fd::GlRect* rect = nullptr, Buf* strip = nullptr)
{
    if (!b.own) {
        if (GLenum e = drain(g.gl))
            say("own copy: gl 0x%x was pending before the copy of a %ux%u layer", e, b.w, b.h);
        if (g.unit != 0) {
            g.unit = 0;
            g.gl.ActiveTexture(GL_TEXTURE0);
        }
        g.gl.GenTextures(1, &b.own);
        g.gl.BindTexture(GL_TEXTURE_2D, b.own);
        g.unit_tex[0] = b.own;
        g.gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, b.own_filter);
        g.gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, b.own_filter);
        g.gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        g.gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        g.gl.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, (GLsizei)b.w, (GLsizei)b.h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        if (GLenum e = g.gl.GetError(); e != GL_NO_ERROR) {
            say("own copy: texture %u for a %ux%u layer failed gl 0x%x, the import fails", b.own, b.w, b.h, e);
            return false;
        }
        g.gl.GenFramebuffers(1, &b.own_fbo);
        g.gl.BindFramebuffer(GL_FRAMEBUFFER, b.own_fbo);
        g.gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, b.own, 0);
        if (g.gl.CheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
            say("own copy: fbo %u for a %ux%u layer incomplete, the import fails", b.own_fbo, b.w, b.h);
            g.gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
            return false;
        }
    }
    fd::GlRect r = rect ? *rect : fd::GlRect{0, 0, (int32_t)b.w, (int32_t)b.h};
    g.gl.BindFramebuffer(GL_FRAMEBUFFER, b.own_fbo);
    g.gl.Viewport(0, 0, (GLsizei)b.w, (GLsizei)b.h);
    g.vw = (float)b.w;
    g.vh = (float)b.h;
    scissor(g, r);
    const Prog& p = g.tex;
    use(g, p);
    Buf& s = strip ? *strip : b;
    const fd::GlRect from{r.x0, r.y0 - (int32_t)s.top, r.x1, r.y1 - (int32_t)s.top};
    bind_unit(g, 0, s, GL_NEAREST, false);
    float m[16];
    fd::gl_rect(m, (float)r.x0, (float)r.y0, (float)(r.x1 - r.x0), (float)(r.y1 - r.y0), (float)b.w, (float)b.h);
    g.gl.UniformMatrix4fv(p.m, 1, 0, m);
    g.gl.Uniform1f(p.k, 1);
    g.gl.Uniform1f(p.a, 1);
    sub_rect(g, p.st0, s, from);
    tap_rect(g, p.c0, s, from, false);
    blend(g, false);
    g.gl.DrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    return true;
}

float* two_corners(float* v, float x0, float y0, float x1, float y1)
{
    const float two[12] = {x0, y0, x1, y0, x0, y1, x1, y0, x1, y1, x0, y1};
    return std::copy(two, two + 12, v);
}

void corners(Gpu& g, const Prog& p, const float* at, GLsizei n)
{
    g.gl.VertexAttribPointer((GLuint)p.p, 2, GL_FLOAT, 0, 0, at);
    g.gl.DrawArrays(GL_TRIANGLES, 0, n);
    g.gl.VertexAttribPointer((GLuint)p.p, 2, GL_FLOAT, 0, 0, kQuad);
}

void draw_cells(Gpu& g, const Prog& p, const GlDraw& d, const fd::GlCell* cells)
{
    static float at[fd::kGlCells * 12];
    const fd::GlRect& s = d.sub[0];
    float w = (float)(s.x1 - s.x0), h = (float)(s.y1 - s.y0), *v = at;
    uint32_t n = fd::gl_cells(d);
    for (const fd::GlCell *c = cells + fd::gl_cell_at(d), *end = c + n; c < end; c++) {
        float x0 = (float)(c->x0 - s.x0) / w, x1 = (float)(c->x1 - s.x0) / w;
        float y0 = (float)(c->y0 - s.y0) / h, y1 = (float)(c->y1 - s.y0) / h;
        v = two_corners(v, x0, y0, x1, y1);
    }
    corners(g, p, at, (GLsizei)(6 * n));
}

void draw_zoomed(Gpu& g, const GlDraw& d, const float* m, const fd::GlCell* cells, const fd::GlRect& r)
{
    const fd::GlRect& s = d.sub[0];
    auto px = [&](int ax, int v, int from, int to) {
        float at = m[ax ? 13 : 12] + m[ax ? 5 : 0] * (float)(v - from) / (float)(to - from);
        return (int32_t)std::ceil((at + 1) * (ax ? g.vh : g.vw) / 2 - 0.5f);
    };
    for (const fd::GlCell *c = cells + fd::gl_cell_at(d), *end = c + fd::gl_cells(d); c < end; c++) {
        fd::GlRect e{c->x0 > s.x0 ? std::max(r.x0, px(0, c->x0, s.x0, s.x1)) : r.x0,
                     c->y0 > s.y0 ? std::max(r.y0, px(1, c->y0, s.y0, s.y1)) : r.y0,
                     c->x1 < s.x1 ? std::min(r.x1, px(0, c->x1, s.x0, s.x1)) : r.x1,
                     c->y1 < s.y1 ? std::min(r.y1, px(1, c->y1, s.y0, s.y1)) : r.y1};
        if (e.x0 >= e.x1 || e.y0 >= e.y1)
            continue;
        scissor(g, e);
        g.gl.DrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    }
}

Buf& pic_at(Buf& b, int y)
{
    Buf* at = &b;
    for (Buf& t : b.pics)
        if (y >= (int)t.top && (at == &b || t.top > at->top))
            at = &t;
    return *at;
}

fd::GlRect lift(fd::GlRect r, uint32_t top) { return {r.x0, r.y0 - (int32_t)top, r.x1, r.y1 - (int32_t)top}; }

bool tap_whole(Gpu& g, const GlDraw& d)
{
    const Buf& b = pic_at(g.bufs[d.src[0]], d.sub[0].y0);
    const fd::GlRect t = lift(fd::gl_tap(d, 0), b.top);
    return t.x0 <= 0 && t.y0 <= 0 && t.x1 >= (int32_t)b.w && t.y1 >= (int32_t)b.h;
}

bool whole_px(const Gpu& g, const GlDraw& d, float* from, float* to)
{
    const fd::GlRect& s = d.sub[0];
    for (int ax = 0; ax < 2; ax++) {
        float size = ax ? g.vh : g.vw, at = (d.m[ax ? 13 : 12] + 1) * size / 2, len = d.m[ax ? 5 : 0] * size / 2;
        float texels = (float)(ax ? s.y1 - s.y0 : s.x1 - s.x0), times = std::round(len / texels);
        if (times < 1 || std::fabs(len - times * texels) > 1.0f / 256)
            return false;
        if (kBare && std::ceil(grid(at) - 0.5f) != std::ceil(at - 0.5f - 1.0f / 256))
            return false;
        from[ax] = std::ceil(grid(at) - 0.5f);
        to[ax] = from[ax] + times * texels;
    }
    return true;
}

const Grain& grain_of(Gpu& g, const GlDraw& d)
{
    const fd::GlRect& p = d.sub[2];
    const int x0 = p.x0, x1 = p.x0 + d.sub[0].x1 - d.sub[0].x0;
    for (const Grain& k : g.grains)
        if (k.mode == d.mode && k.w == p.x1 && k.h == p.y1 && k.x0 == x0 && k.x1 == x1)
            return k;
    if (g.grains.size() == kGrains)
        g.grains.erase(g.grains.begin());
    Grain& k = g.grains.emplace_back(Grain{d.mode, p.x1, p.y1, x0, x1, {}, {}});
    k.row.assign((size_t)k.h + 1, 0);
    fd::grain_each(k.w, k.h, k.mode, [&](int x, int y, uint8_t v) {
        if (x < x0 || x >= x1)
            return;
        k.at.insert(k.at.end(), {(uint16_t)x, (uint16_t)y, v, 0});
        k.row[(size_t)y + 1]++;
    });
    std::partial_sum(k.row.begin(), k.row.end(), k.row.begin());
    return k;
}

void draw_grain(Gpu& g, const GlDraw& d, const float* from, float size)
{
    const fd::GlRect &s = d.sub[0], &at = d.sub[2];
    const Grain& k = grain_of(g, d);
    const GLint first = k.row[(size_t)at.y0], n = k.row[(size_t)(at.y0 + s.y1 - s.y0)] - first;
    if (n == 0)
        return;
    const Prog& p = g.grain;
    use(g, p);
    float m[16], a = d.alpha / (float)fd::kGlAlphaOne;
    fd::gl_rect(m, from[0], from[1], size, size, g.vw, g.vh);
    g.gl.UniformMatrix4fv(p.m, 1, 0, m);
    g.gl.Uniform4f(p.st0, 0.5f - (float)at.x0, 0.5f - (float)at.y0, size, 0);
    g.gl.Uniform4f(p.cp, (float)(d.color >> 16 & 0xFF) / 255.0f * a, (float)(d.color >> 8 & 0xFF) / 255.0f * a,
                   (float)(d.color & 0xFF) / 255.0f * a, a);
    g.gl.VertexAttribPointer((GLuint)p.p, 4, GL_UNSIGNED_SHORT, 0, 0, k.at.data());
    g.gl.DrawArrays(GL_POINTS, first, n);
    g.gl.VertexAttribPointer((GLuint)p.p, 2, GL_FLOAT, 0, 0, kQuad);
}

GLsizei edge_strips(const Gpu& g, const float* m, const fd::GlRect& r, const fd::GlRect& in, float* at)
{
    const fd::GlRect edge[4] = {{r.x0, r.y0, r.x1, in.y0}, {r.x0, in.y1, r.x1, r.y1}, {r.x0, in.y0, in.x0, in.y1},
                                {in.x1, in.y0, r.x1, in.y1}};
    float *v = at, left = (m[12] + 1) * g.vw / 2, top = (m[13] + 1) * g.vh / 2;
    for (const fd::GlRect& e : edge) {
        if (e.x0 >= e.x1 || e.y0 >= e.y1)
            continue;
        auto u = [&](int32_t x) { return std::clamp(((float)x - left) * 2 / (m[0] * g.vw), 0.0f, 1.0f); };
        auto t = [&](int32_t y) { return std::clamp(((float)y - top) * 2 / (m[5] * g.vh), 0.0f, 1.0f); };
        if (u(e.x0) != u(e.x1) && t(e.y0) != t(e.y1))
            v = two_corners(v, u(e.x0), t(e.y0), u(e.x1), t(e.y1));
    }
    return (GLsizei)(v - at) / 2;
}

fd::GlRect inside(const Gpu& g, const GlDraw& d, const float* m, const fd::GlRect& r)
{
    auto side = [&](int ax, int32_t lo, int32_t hi, int32_t& from, int32_t& to) {
        const fd::GlRect& s = d.sub[0];
        float size = ax ? g.vh : g.vw, a = (m[ax ? 13 : 12] + 1) * size / 2, b = a + m[ax ? 5 : 0] * size / 2;
        float half = std::fabs(b - a) / (float)(ax ? s.y1 - s.y0 : s.x1 - s.x0) / 2;
        float in = d.filter != GlFilter::Linear ? -0.375f
                   : kBare                      ? half * (1 + 1.0f / 32) - 0.5f + 1.0f / 32
                                                : half - 0.5f - 1.0f / 64;
        from = std::max(lo, (int32_t)std::ceil(std::min(a, b) + in));
        to = std::max(from, std::min(hi, (int32_t)std::floor(std::max(a, b) - in)));
    };
    fd::GlRect in;
    side(0, r.x0, r.x1, in.x0, in.x1);
    side(1, r.y0, r.y1, in.y0, in.y1);
    return in.x0 < in.x1 && in.y0 < in.y1 ? in : fd::GlRect{r.x0, r.y1, r.x1, r.y1};
}

void draw(Gpu& g, const GlDraw& d, const fd::GlRect& r, const fd::GlCell* cells = nullptr)
{
    const Prog& p = lean_of(g, d, prog_of(g, d));
    bool on = blend_of(d) || d.bare == fd::kGlAdd;
    float a = d.alpha / (float)fd::kGlAlphaOne;
    float m[16];
    std::copy(d.m, d.m + 16, m);
    float lo[2] = {0, 0}, span[2] = {1, 1};
    const bool turn = d.filter == GlFilter::Turn;
    bool snap = g.snap_on && d.op != GlOp::Fill && &p != &g.strip && !turn && fd::gl_upright(d.m) && g.vw > 0 &&
                g.vh > 0;
    float from[2] = {}, to[2] = {};
    if (fd::gl_grain(d) && snap && whole_px(g, d, from, to)) {
        const fd::GlRect& s = d.sub[0];
        const float size = (to[0] - from[0]) / (float)(s.x1 - s.x0);
        if (size == (to[1] - from[1]) / (float)(s.y1 - s.y0)) {
            blend(g, on);
            draw_grain(g, d, from, size);
            return;
        }
    }
    const Prog* bare = kBare ? bare_of(g, d, p) : nullptr;
    const bool all = bare && (&p == &g.strip || tap_whole(g, d));
    const Prog* straight = all || !snap || fd::gl_cells(d) ? nullptr : kBare ? bare : straight_of(g, d, p);
    const bool whole = straight && d.filter == GlFilter::Nearest && whole_px(g, d, from, to);
    if (snap) {
        for (int ax = 0; ax < 2; ax++) {
            float size = ax ? g.vh : g.vw, sc = d.m[ax ? 5 : 0], at = d.m[ax ? 13 : 12];
            float e0 = (at + 1) * size / 2, e1 = (at + sc + 1) * size / 2;
            float s0 = whole ? from[ax] : grid(e0), s1 = whole ? to[ax] : grid(e1);
            if (!whole) {
                lo[ax] = (s0 - e0) / (e1 - e0);
                span[ax] = (s1 - s0) / (e1 - e0);
            }
            m[ax ? 5 : 0] = 2 * (s1 - s0) / size;
            m[ax ? 13 : 12] = 2 * s0 / size - 1;
        }
    }
    GLint f = d.filter == GlFilter::Nearest ? GL_NEAREST : GL_LINEAR;
    auto setup = [&](const Prog& q) {
        g.gl.UniformMatrix4fv(q.m, 1, 0, m);
        g.gl.Uniform1f(q.k, on || g.group == kToGroup ? 1 : 0);
        if (q.a >= 0)
            g.gl.Uniform1f(q.a, a);
        float ca = (d.color >> 24) / 255.0f;
        float r = (d.color >> 16 & 0xFF) / 255.0f, gr = (d.color >> 8 & 0xFF) / 255.0f;
        float bl = (d.color & 0xFF) / 255.0f;
        if (d.op == GlOp::Fill)
            g.gl.Uniform4f(q.col, r * ca * a, gr * ca * a, bl * ca * a, ca * a);
        else if (fd::board::kGlFragHigh && &q == &g.scrim)
            g.gl.Uniform4f(q.col, r * ca, gr * ca, bl * ca, 1.0f - ca);
        else if (q.col >= 0)
            g.gl.Uniform4f(q.col, r, gr, bl, ca);
        if (q.rec >= 0)
            g.gl.Uniform4f(q.rec, (d.rec >> 16 & 0xFF) / 255.0f, (d.rec >> 8 & 0xFF) / 255.0f,
                           (d.rec & 0xFF) / 255.0f, 0);
        if (q.sel >= 0) {
            int lane = fd::gl_lane(d.fmt);
            g.gl.Uniform4f(q.sel, lane == 0, lane == 1, lane == 2, lane == 3);
        }
        for (int k = 0; k < fd::gl_srcs(d.op); k++) {
            Buf& own = g.bufs[d.src[k]];
            Buf& b = pic_at(own, d.sub[k].y0);
            bind_unit(g, k, b, f);
            GLint st = k ? q.st1 : q.st0;
            const fd::GlRect sr = lift(d.sub[k], b.top);
            if (turn && k == fd::gl_srcs(d.op) - 1) {
                float off[2];
                turn_taps(d, sr, g.vw, off);
                turn_rect(g, st, b, sr, -off[0], -off[1]);
                turn_rect(g, k ? q.st2 : q.st1, b, sr, off[0], off[1]);
            } else if (!snap) {
                sub_rect(g, st, b, sr);
            } else if (st >= 0) {
                float bias = g.tie + (d.filter == GlFilter::Linear ? g.lin_off : 0.0f);
                float w = (float)(sr.x1 - sr.x0), h = (float)(sr.y1 - sr.y0);
                g.gl.Uniform4f(st, (sr.x0 + lo[0] * w + bias) / (float)b.w, (sr.y0 + lo[1] * h + bias) / (float)b.h,
                               span[0] * w / (float)b.w, span[1] * h / (float)b.h);
            }
            tap_rect(g, k ? q.c1 : q.c0, b, lift(fd::gl_tap(d, k), b.top),
                     d.filter != GlFilter::Nearest || snap || &b != &own, turn && !fd::board::kGlFragHigh);
        }
        if (q.ex >= 0)
            g.gl.Uniform4f(q.ex, d.gain / (float)fd::kGlAlphaOne, (float)d.lift, d.scrim_k / (float)fd::kGlAlphaOne,
                           (float)(d.scrim & 255));
        if (q.lum >= 0)
            g.gl.Uniform1f(q.lum, d.scrim & fd::kGlLuma ? 1 : 0);
        if (q.cp >= 0 && q.up < 0) {
            const bool tint = &p == &g.cover;
            g.gl.Uniform4f(q.cp, tint ? r * a : a, tint ? gr * a : a, tint ? bl * a : a,
                           on || g.group == kToGroup ? a : 0);
        } else if (q.cp >= 0) {
            const float one = (float)fd::kGlAlphaOne, by = (1 - d.scrim_k / one) * a, gain = d.gain / one * by,
                        low = (d.scrim & 255) / 255.0f * (a - by),
                        off = ((float)d.lift + 1.0f / 512) / 255.0f * by + low;
            g.gl.Uniform4f(q.cp, gain, gain, gain, 0);
            g.gl.Uniform4f(q.up, off, off, off, on || g.group == kToGroup ? a : 0);
            if (q.lim >= 0)
                g.gl.Uniform4f(q.lim, low, low + by, 0, 0);
        }
        if (d.op == GlOp::ScrimOver)
            g.gl.Uniform4f(q.wt, d.sa[1] / (float)fd::kGlAlphaOne, 0, 0, 0);
        if constexpr (!fd::board::kGlFragHigh)
            if (q.opq >= 0) {
                float o[2] = {};
                for (int k = 0; k < std::min(fd::gl_srcs(d.op), 2); k++)
                    o[k] = g.bufs[d.src[k]].fourcc == DRM_FORMAT_XRGB8888;
                g.gl.Uniform4f(q.opq, o[0], o[1], 0, 0);
            }
    };
    blend(g, on);
    const fd::GlRect in = straight && !whole ? inside(g, d, m, r) : r;
    if (straight && (!kBare || whole || (in.x1 - in.x0) * (in.y1 - in.y0) >= kRimPx)) {
        if (whole || in.y0 < in.y1) {
            use(g, *straight);
            setup(*straight);
            if (!whole)
                scissor(g, in);
            g.gl.DrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        }
        if (whole)
            return;
        static float at[4 * 12];
        const GLsizei n = edge_strips(g, m, r, in, at);
        if (n == 0)
            return;
        use(g, p);
        setup(p);
        scissor(g, r);
        corners(g, p, at, n);
        return;
    }
    const Prog& q = all ? *bare : p;
    use(g, q);
    setup(q);
    if (fd::gl_cells(d) && d.filter == GlFilter::Linear)
        draw_zoomed(g, d, m, cells, r);
    else if (fd::gl_cells(d))
        draw_cells(g, q, d, cells);
    else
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

void mix_state(Gpu& g, const GlDraw& d, int n, const Prog& p)
{
    use(g, p);
    bool on = blend_of(d);
    float a = d.alpha / (float)fd::kGlAlphaOne, dim = d.scrim_k / (float)fd::kGlAlphaOne;
    float w[fd::kGlSrcs] = {}, left = a * (1 - dim), col[3];
    for (int k = n - 1; k >= 0; k--) {
        float sa = d.sa[k] / (float)fd::kGlAlphaOne;
        w[k] = left * sa;
        left *= 1 - sa;
    }
    for (int i = 0; i < 3; i++) {
        int sh = 16 - 8 * i;
        col[i] = ((d.color >> sh & 0xFF) * left + (d.scrim >> sh & 0xFF) * dim * a) / 255.0f;
    }
    g.gl.UniformMatrix4fv(p.m, 1, 0, d.m);
    g.gl.Uniform1f(p.k, on || g.group == kToGroup ? a : 0);
    g.gl.Uniform4f(p.col, col[0], col[1], col[2], 0);
    g.gl.Uniform4f(p.wt, w[0], w[1], w[2], 0);
    GLint f = d.filter == GlFilter::Linear ? GL_LINEAR : GL_NEAREST;
    const GLint st[3] = {p.st0, p.st1, p.st2}, cl[3] = {p.c0, p.c1, p.c2};
    for (int k = 0; k < n; k++) {
        Buf& b = g.bufs[d.src[k]];
        bind_unit(g, k, b, f);
        sub_rect(g, st[k], b, d.sub[k]);
        tap_rect(g, cl[k], b, d.sub[k], d.filter == GlFilter::Linear);
    }
    blend(g, on);
}

void draw_mix(Gpu& g, const GlDraw& d, const fd::GlRect& r)
{
    int n = mix_used(d);
    fd::GlRect in = r;
    if (d.filter == GlFilter::Linear) {
        float x = (d.m[12] + 1) * g.vw / 2, y = (d.m[13] + 1) * g.vh / 2, w = d.m[0] * g.vw / 2, h = d.m[5] * g.vh / 2;
        in.x0 = std::max(r.x0, (int32_t)std::lround(std::min(x, x + w)) + 1);
        in.y0 = std::max(r.y0, (int32_t)std::lround(std::min(y, y + h)) + 1);
        in.x1 = std::max(in.x0, std::min(r.x1, (int32_t)std::lround(std::max(x, x + w)) - 1));
        in.y1 = std::max(in.y0, std::min(r.y1, (int32_t)std::lround(std::max(y, y + h)) - 1));
    }
    if (in.x0 < in.x1 && in.y0 < in.y1) {
        scissor(g, in);
        mix_state(g, d, n, g.mixin[n - 1]);
        g.gl.DrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    } else {
        in = fd::GlRect{r.x0, r.y1, r.x1, r.y1};
    }
    static float at[4 * 12];
    const GLsizei strips = edge_strips(g, d.m, r, in, at);
    if (strips == 0)
        return;
    const Prog& p = g.mixn[n - 1];
    mix_state(g, d, n, p);
    scissor(g, r);
    corners(g, p, at, strips);
}

void glass_folds(std::vector<float>& ys, float low, float y0, float tall)
{
    constexpr float end = 0.5f / fd::kGlassTall;
    for (int turn = 0; turn < 4; turn++)
        for (float edge : {-end, 0.0f, end})
            if (const float y = ((float)turn + edge - low - y0) / tall; y > 0 && y < 1)
                ys.push_back(y);
    std::sort(ys.begin(), ys.end());
}

const std::vector<float>& glass_mesh(int cols, int rows, float low)
{
    static std::map<std::pair<int, int>, std::vector<float>> made;
    static std::vector<float> moved;
    std::vector<float>& at = low > 0 ? moved : made[{cols, rows}];
    if (low > 0)
        at.clear();
    if (!at.empty())
        return at;
    const float end = 0.5f / fd::kGlassTall;
    std::vector<float> xs, ys{0, end};
    for (float from : {0.0f, 2.0f})
        for (int i = 0; i <= cols; i++)
            xs.push_back(from + (float)i / (float)cols);
    for (int i = 1; i < rows; i++)
        ys.push_back((float)i / (float)rows);
    ys.insert(ys.end(), {1 - end, 1});
    if (low > 0)
        glass_folds(ys, low, 0, 1);
    for (size_t r = 0; r + 1 < ys.size(); r++) {
        at.insert(at.end(), {xs.front(), ys[r]});
        for (float x : xs)
            at.insert(at.end(), {x, ys[r], x, ys[r + 1]});
        at.insert(at.end(), {xs.back(), ys[r + 1]});
    }
    return at;
}

void draw_glass(Gpu& g, const GlDraw& d, const GlDraw& on, const fd::GlRect& r, bool dry = false)
{
    const fd::GlGlass v = fd::glass_of(d);
    const bool page = on.op == GlOp::Quad;
    const Prog& p = g.glass[page][v.song < 1];
    Buf& b = g.bufs[d.src[0]];
    const float bw = (float)b.w, bh = (float)b.h, h = (float)(d.sub[0].y1 - d.sub[0].y0) - v.lit,
                w = (float)(d.sub[0].x1 - d.sub[0].x0);
    float m[16];
    fd::gl_rect(m, dry ? -2 * g.vw : 0, 0, g.vw, g.vh, g.vw, g.vh);
    use(g, p);
    blend(g, on.op == GlOp::Glass);
    if (page) {
        Buf& own = g.bufs[on.src[0]];
        Buf& o = pic_at(own, on.sub[0].y0);
        const fd::GlRect s = lift(on.sub[0], o.top);
        const float ow = (float)o.w, oh = (float)o.h;
        const bool fine = on.filter == GlFilter::Linear;
        float x0 = (on.m[12] + 1) * g.vw / 2, y0 = (on.m[13] + 1) * g.vh / 2, kx = 1, ky = 1, off = 0;
        if (fine) {
            kx = (float)(s.x1 - s.x0) / (on.m[0] * g.vw / 2);
            ky = (float)(s.y1 - s.y0) / (on.m[5] * g.vh / 2);
            off = g.tie + g.lin_off;
        } else {
            x0 = std::round(x0);
            y0 = std::round(y0);
        }
        bind_unit(g, 2, o, fine ? GL_LINEAR : GL_NEAREST);
        g.gl.Uniform4f(p.st0, ((float)s.x0 + off - x0 * kx) / ow, ((float)s.y0 + off - y0 * ky) / oh, g.vw * kx / ow,
                       g.vh * ky / oh);
    }
    bind_unit(g, 1, g.noise, GL_NEAREST);
    bind_unit(g, 0, b, GL_LINEAR);
    g.gl.UniformMatrix4fv(p.m, 1, 0, m);
    const GLint at[2] = {p.c0, p.c1};
    for (int k = 0; k < 2; k++)
        g.gl.Uniform4f(at[k], (float)d.sub[k].x0 / bw, (float)d.sub[k].y0 / bh, w / bw, h / bh);
    g.gl.Uniform4f(p.c2, v.a, v.b, v.p * (1 + fd::kGlassLag), v.y / g.vh);
    g.gl.Uniform4f(p.col, (float)(d.color >> 16 & 0xFF) / 255.0f, (float)(d.color >> 8 & 0xFF) / 255.0f,
                   (float)(d.color & 0xFF) / 255.0f, 0);
    g.gl.Uniform4f(p.ex, fd::kGlassWide, v.lit / bh, g.vh, 1 / fd::kGlassPage);
    const float turn = fd::kGlassWide * std::round(((v.a + v.b) / 2 + v.dx + g.vw / 2) / fd::kGlassWide),
                low = v.dy / g.vh;
    g.gl.Uniform4f(p.wt, 1.0f / fd::kGlassGrain, turn, v.dx, low);
    g.gl.Uniform4f(p.opq, 0.5f / w, 0.5f / h, fd::kGlassLag, 0.5f / w * fd::kGlassWide);
    g.gl.Uniform4f(p.sel, 1 / fd::kGlassRun, 1 / fd::kGlassRail, 1 + fd::kGlassRun, 1 + fd::kGlassRail);
    g.gl.Uniform1f(p.k, v.level);
    g.gl.Uniform1f(p.a, v.song);
    const int all = (int)g.vw, tall = (int)g.vh, edge = (int)v.edge;
    const bool tab = v.tab_y0 < v.tab_y1;
    const int x = tab ? std::min((int)v.tab_x, edge) : edge, y0 = tab ? (int)v.tab_y0 : 0, y1 = tab ? (int)v.tab_y1 : 0;
    const fd::GlRect wide[] = {{0, 0, edge, y0}, {0, y0, x, y1}, {0, y1, edge, tall}},
                     lit[] = {{edge, 0, all, tall}, {x, y0, edge, y1}};
    const bool waves = v.song < 1 || v.level < 1, shifts = v.a != v.b;
    auto part = [&](const fd::GlRect& q, bool rail) {
        const fd::GlRect o{std::max(q.x0, r.x0), std::max(q.y0, r.y0), std::min(q.x1, r.x1), std::min(q.y1, r.y1)};
        if (o.x0 >= o.x1 || o.y0 >= o.y1)
            return;
        const std::vector<float>& mesh = rail ? glass_mesh(1, waves ? 40 : 1, low)
                                              : glass_mesh(!waves ? 1 : shifts ? 10 : 16, shifts ? 20 : 1, low);
        g.gl.Uniform4f(p.rec, rail, v.back, v.light, g.vw);
        g.gl.VertexAttribPointer((GLuint)p.p, 2, GL_FLOAT, 0, 0, mesh.data());
        scissor(g, o);
        g.gl.DrawArrays(GL_TRIANGLE_STRIP, 0, (GLsizei)(mesh.size() / 2));
    };
    for (const fd::GlRect& q : wide)
        part(q, false);
    for (const fd::GlRect& q : lit)
        part(q, true);
    g.gl.VertexAttribPointer((GLuint)p.p, 2, GL_FLOAT, 0, 0, kQuad);
}

const std::vector<float>& plate_mesh(int rows, const float* m, float low)
{
    constexpr int kCols = 8;
    static std::map<int, std::vector<float>> made;
    static std::vector<float> moved;
    const bool flat = fd::gl_upright(m);
    const float top = (m[13] + 1) / 2, tall = m[5] / 2, foot = flat ? (1 - top) / tall : 1;
    const bool over = foot > 0 && foot < 0.999f, folds = over || (low > 0 && flat);
    std::vector<float>& at = folds ? moved : made[rows];
    if (folds)
        at.clear();
    if (!at.empty())
        return at;
    std::vector<float> ys;
    for (int r = 0; r <= rows; r++)
        ys.push_back((float)r / (float)rows);
    if (folds) {
        if (over)
            ys.push_back(foot);
        glass_folds(ys, low, top, tall);
    }
    for (size_t r = 0; r + 1 < ys.size(); r++) {
        const float y0 = ys[r], y1 = ys[r + 1];
        at.insert(at.end(), {0, y0});
        for (int i = 0; i <= kCols; i++)
            at.insert(at.end(), {(float)i / kCols, y0, (float)i / kCols, y1});
        at.insert(at.end(), {1, y1});
    }
    return at;
}

void draw_plate(Gpu& g, const GlDraw& look, const GlDraw& d)
{
    const fd::GlGlass v = fd::glass_of(look);
    const Prog& p = g.plate[v.song < 1];
    Buf& b = g.bufs[look.src[0]];
    const float bw = (float)b.w, bh = (float)b.h, h = (float)(look.sub[0].y1 - look.sub[0].y0) - v.lit,
                w = (float)(look.sub[0].x1 - look.sub[0].x0), gain = (float)d.gain / fd::kGlAlphaOne,
                own = (float)d.scrim_k / fd::kGlAlphaOne;
    const bool rail = (float)(d.clip.x0 + d.clip.x1) / 2 >= v.edge;
    use(g, p);
    blend(g, std::min(d.alpha, d.scrim_k) < fd::kGlAlphaOne);
    bind_unit(g, 1, g.noise, GL_NEAREST);
    bind_unit(g, 0, b, GL_LINEAR);
    g.gl.UniformMatrix4fv(p.m, 1, 0, d.m);
    const GLint at[2] = {p.c0, p.c1};
    for (int k = 0; k < 2; k++)
        g.gl.Uniform4f(at[k], (float)look.sub[k].x0 / bw, ((float)look.sub[k].y0 + v.lit) / bh, w / bw, h / bh);
    g.gl.Uniform4f(p.c2, v.a, v.b, v.p * (1 + fd::kGlassLag), v.y / g.vh);
    g.gl.Uniform4f(p.col, (float)(d.color >> 16 & 0xFF) / 255.0f, (float)(d.color >> 8 & 0xFF) / 255.0f,
                   (float)(d.color & 0xFF) / 255.0f, gain);
    g.gl.Uniform4f(p.st0, (float)(d.scrim >> 16 & 0xFF) / 255.0f * own, (float)(d.scrim >> 8 & 0xFF) / 255.0f * own,
                   (float)(d.scrim & 0xFF) / 255.0f * own, own);
    g.gl.Uniform4f(p.rec, rail, v.back, v.light, g.vw);
    g.gl.Uniform4f(p.ex, fd::kGlassWide, 0, g.vh, 1 / fd::kGlassPage);
    g.gl.Uniform4f(p.wt, 1.0f / fd::kGlassGrain, (float)d.alpha / fd::kGlAlphaOne, v.dx, v.dy / g.vh);
    g.gl.Uniform4f(p.opq, 0.5f / w, 0.5f / h, fd::kGlassLag, 0);
    g.gl.Uniform4f(p.sel, 1 / fd::kGlassRun, 1 / fd::kGlassRail, 1 + fd::kGlassRun, 1 + fd::kGlassRail);
    g.gl.Uniform1f(p.k, v.level);
    g.gl.Uniform1f(p.a, v.song);
    const bool waves = v.song < 1 || v.level < 1 || v.a != v.b;
    const std::vector<float>& mesh =
        plate_mesh(!waves ? 1 : d.clip.y1 - d.clip.y0 > fd::glass_px(160) ? 40 : 6, d.m, v.dy / g.vh);
    g.gl.VertexAttribPointer((GLuint)p.p, 2, GL_FLOAT, 0, 0, mesh.data());
    g.gl.DrawArrays(GL_TRIANGLE_STRIP, 0, (GLsizei)(mesh.size() / 2));
    g.gl.VertexAttribPointer((GLuint)p.p, 2, GL_FLOAT, 0, 0, kQuad);
}

double mono_us()
{
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1e6 + ts.tv_nsec / 1e3;
}

struct Line {
    double x = 0, y = 0, c = 0;
    double at(double u, double v) const { return x * u + y * v + c; }
};

struct ShotAt {
    const GlDraw* d;
    Line x[2], y[2], seam;
    fd::GlRect r;
};

struct Corner {
    double x, y;
};

bool half_at(const GlDraw& d, Line& x, Line& y)
{
    const double a = d.m[0], b = d.m[4], c = d.m[1], e = d.m[5], det = a * e - b * c;
    if (d.m[3] != 0 || d.m[7] != 0 || d.m[15] != 1 || std::fabs(det) < 1e-6)
        return false;
    const double left = -1 - d.m[12], top = -1 - d.m[13];
    x = {2 * e / det, -2 * b / det, (e * left - b * top) / det};
    y = {-2 * c / det, 2 * a / det, (a * top - c * left) / det};
    return true;
}

bool shot_at(const Gpu& g, const GlDraw* d, int n, const fd::GlRect& damage, ShotAt& s)
{
    s.d = d;
    fd::GlRect r[2];
    for (int k = 0; k < n; k++) {
        if (d[k].op != GlOp::Quad || d[k].fmt != fd::GlFmt::Opaque || d[k].mode || d[k].scrim & fd::kGlLuma ||
            d[k].filter != GlFilter::Linear || !half_at(d[k], s.x[k], s.y[k]))
            return false;
        const fd::GlRect& c = d[k].clip;
        r[k] = {std::max(c.x0, damage.x0), std::max(c.y0, damage.y0), std::min(c.x1, damage.x1),
                std::min(c.y1, damage.y1)};
        if (r[k].x0 >= r[k].x1 || r[k].y0 >= r[k].y1)
            return false;
    }
    const int e = n - 1;
    const fd::GlRect &p = d[0].sub[0], &q = d[e].sub[0], &pt = fd::gl_tap(d[0], 0), &qt = fd::gl_tap(d[e], 0);
    if (r[0].y0 != r[e].y0 || r[0].y1 != r[e].y1 || r[0].x0 > r[e].x0 || r[0].x1 > r[e].x1 || r[0].x1 < r[e].x0 ||
        p.y0 != q.y0 || p.y1 != q.y1 || pt.y0 != qt.y0 || pt.y1 != qt.y1)
        return false;
    s.r = {r[0].x0, r[0].y0, r[e].x1, r[0].y1};
    const Line &a = s.x[0], &b = s.x[e];
    const double w0 = p.x1 - p.x0, w1 = q.x1 - q.x0, h = p.y1 - p.y0, near = 1.0 / 16, in = 0.5 - near;
    s.seam = e ? Line{a.x * w0 + b.x * w1, a.y * w0 + b.y * w1, (a.c - 1) * w0 + b.c * w1} : Line{0, 0, -1};
    for (int k = 0; k < 4; k++) {
        const double u = (k & 1 ? s.r.x1 : s.r.x0) / (double)g.vw, v = (k >> 1 ? s.r.y1 : s.r.y0) / (double)g.vh;
        const double x0 = a.at(u, v) * w0, x1 = b.at(u, v) * w1, y = s.y[0].at(u, v) * h, both = x1 - x0 + w0;
        if (p.x0 + x0 < pt.x0 + in || q.x0 + x1 > qt.x1 - in || p.y0 + y < pt.y0 + in || p.y0 + y > pt.y1 - in)
            return false;
        if (e && (both < -near || both > 2 + near || std::fabs(y - s.y[1].at(u, v) * h) > near ||
                  p.x1 - both / 2 > pt.x1 - in || q.x0 + both / 2 < qt.x0 + in))
            return false;
    }
    return true;
}

int side_of(const Corner* in, int n, const Line& l, bool right, Corner* out)
{
    int to = 0;
    for (int k = 0; k < n; k++) {
        Corner a = in[k], b = in[(k + 1) % n];
        double da = l.at(a.x, a.y), db = l.at(b.x, b.y);
        if (right ? da >= 0 : da <= 0)
            out[to++] = a;
        if ((da < 0 && db > 0) || (da > 0 && db < 0)) {
            if (b.x < a.x || (b.x == a.x && b.y < a.y))
                std::swap(a, b), std::swap(da, db);
            const double t = da / (da - db);
            out[to++] = {a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t};
        }
    }
    return to;
}

int draw_shots(Gpu& g, const GlDraw* d, int count, const fd::GlRect& damage)
{
    const GlDraw& o = d[0];
    if (!g.lean_on || g.vw <= 0 || g.vh <= 0 || count < 2 || o.alpha != fd::kGlAlphaOne || blend_of(o))
        return 0;
    const int from = blend_of(d[1]) ? 1 : 2;
    auto like = [&](int k) {
        return k < count && !d[k].bare && d[k].gain == o.gain && d[k].lift == o.lift && d[k].scrim == o.scrim &&
               d[k].scrim_k == o.scrim_k && blend_of(d[k]) == (k >= from) &&
               d[k].alpha == (k < from ? o.alpha : d[from].alpha);
    };
    ShotAt s[2];
    if (!like(from - 1) || !like(from) || d[from].alpha >= fd::kGlAlphaOne || !shot_at(g, d, from, damage, s[0]))
        return 0;
    int to = like(from + 1) && shot_at(g, d + from, 2, damage, s[1]) ? from + 2 : from + 1;
    if ((to == from + 1 && !shot_at(g, d + from, 1, damage, s[1])) || s[0].r.x0 != s[1].r.x0 ||
        s[0].r.y0 != s[1].r.y0 || s[0].r.x1 != s[1].r.x1 || s[0].r.y1 != s[1].r.y1)
        return 0;
    const fd::GlRect& r = s[0].r;
    const float one = (float)fd::kGlAlphaOne, mix = d[from].alpha / one, by = 1 - o.scrim_k / one,
                gain = o.gain / one * by, low = (o.scrim & 255) / 255.0f * (1 - by),
                off = fd::gl_toned(o) ? ((float)o.lift + 1.0f / 512) / 255.0f * by + low : 0;
    const bool fits = o.lift >= 0 && (int)o.gain * 255 + o.lift * 256 <= 255 * 256;
    const Prog& p = fits ? g.shots : g.shotsl;
    use(g, p);
    blend(g, false);
    scissor(g, r);
    float m[16];
    fd::gl_rect(m, 0, 0, g.vw, g.vh, g.vw, g.vh);
    g.gl.UniformMatrix4fv(p.m, 1, 0, m);
    g.gl.Uniform4f(p.up, off, off, off, g.group == kToGroup ? 1 : 0);
    if (fits) {
        g.gl.Uniform4f(p.cp, gain * (1 - mix), gain * (1 - mix), gain * (1 - mix), 0);
        g.gl.Uniform4f(p.wt, gain * mix, gain * mix, gain * mix, 0);
    } else {
        g.gl.Uniform4f(p.cp, gain, mix, 0, 0);
        g.gl.Uniform4f(p.lim, low, low + by, 0, 0);
    }
    const double x0 = r.x0 / (double)g.vw, y0 = r.y0 / (double)g.vh, x1 = r.x1 / (double)g.vw,
                 y1 = r.y1 / (double)g.vh;
    const Corner all[4] = {{x0, y0}, {x1, y0}, {x1, y1}, {x0, y1}};
    for (int k = 0; k < 4; k++) {
        Corner part[8], cut[8];
        const int n = side_of(part, side_of(all, 4, s[0].seam, k & 1, part), s[1].seam, k >> 1, cut);
        if (n < 3)
            continue;
        float st[12], at[16];
        for (int j = 0; j < 2; j++) {
            const int side = j ? k >> 1 : k & 1;
            const GlDraw& q = s[j].d[side];
            Buf& b = pic_at(g.bufs[q.src[0]], q.sub[0].y0);
            bind_unit(g, j, b, GL_LINEAR);
            const fd::GlRect sr = lift(q.sub[0], b.top);
            const float bias = g.snap_on && fd::gl_upright(q.m) ? g.tie + g.lin_off : 0;
            const double w = (sr.x1 - sr.x0) / (double)b.w, h = (sr.y1 - sr.y0) / (double)b.h;
            const Line &x = s[j].x[side], &y = s[j].y[side];
            const double v[6] = {(sr.x0 + bias) / b.w + x.c * w, (sr.y0 + bias) / b.h + y.c * h, x.x * w, y.x * h,
                                 x.y * w, y.y * h};
            std::copy(v, v + 6, st + 6 * j);
        }
        g.gl.Uniform4f(p.st0, st[0], st[1], st[2], st[3]);
        g.gl.Uniform4f(p.st1, st[4], st[5], st[6], st[7]);
        g.gl.Uniform4f(p.st2, st[8], st[9], st[10], st[11]);
        for (int j = 0; j < n; j++) {
            at[2 * j] = (float)cut[j].x;
            at[2 * j + 1] = (float)cut[j].y;
        }
        g.gl.VertexAttribPointer((GLuint)p.p, 2, GL_FLOAT, 0, 0, at);
        g.gl.DrawArrays(GL_TRIANGLE_FAN, 0, n);
    }
    g.gl.VertexAttribPointer((GLuint)p.p, 2, GL_FLOAT, 0, 0, kQuad);
    return to;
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
        if (i < c.count)
            snprintf(b, sizeof b, " d%zu:%u/%u %.0f", i, (unsigned)c.draws[i].op, c.draws[i].src[0],
                     g.draw_us[i] / g.timed);
        else if (g.draw_us[i] != 0)
            snprintf(b, sizeof b, " ? %.0f", g.draw_us[i] / g.timed);
        else
            continue;
        line += b;
    }
    say_bulk("drawtime us over %d frames:%s", g.timed, line.c_str());
    g.draw_us.assign(g.draw_us.size(), 0.0);
    g.timed = 0;
}

constexpr int kFrameLines = 256, kOwnLines = 4096;
constexpr uint32_t kSumLines = 4096;

void own_sum(Gpu& g, uint32_t seq)
{
    OwnSum& s = g.sum;
    double now = mono_us();
    s.frames++;
    if (s.at < 0)
        s.at = now;
    if (now - s.at < 1000000)
        return;
    std::vector<std::pair<uint32_t, uint32_t>> top(s.ids.begin(), s.ids.end());
    std::sort(top.begin(), top.end(), [](const auto& a, const auto& b) {
        return a.second != b.second ? a.second > b.second : a.first < b.first;
    });
    std::string ids;
    for (size_t i = 0; i < top.size() && i < 8; i++)
        ids += " " + std::to_string(top[i].first) + ":" + std::to_string(top[i].second);
    say("own sum seq %u frames %u rebinds %u copied %u kB %llu ahead %u kB %llu ids%s", seq, s.frames, s.rebinds,
        s.copied, (unsigned long long)(s.bytes / 1024), s.ahead, (unsigned long long)(s.ahead_bytes / 1024),
        ids.c_str());
    uint32_t lines = s.lines + 1;
    s = OwnSum{};
    s.at = now;
    s.lines = lines;
}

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

constexpr int kIssueSlow = 12;
constexpr size_t kIssueLast = 4;
constexpr double kIssueUs = 4000;

void issue_say(Gpu& g, const fd::GlFrameCmd& c, uint32_t seq, double own, double pre, double draws, double end)
{
    char b[128];
    snprintf(b, sizeof b, "seq %u: own %.0f pre %.0f draws %.0f us:", seq, pre - own, draws - pre, end - draws);
    std::string line = b;
    for (uint32_t i = 0; i < c.count && i < g.issue_us.size(); i++) {
        snprintf(b, sizeof b, " d%u op%u/%u %.0f", i, (unsigned)c.draws[i].op, c.draws[i].src[0], g.issue_us[i]);
        line += b;
    }
    if (end - own >= kIssueUs && g.issue_slow < kIssueSlow) {
        g.issue_slow++;
        say("drawissue %s", line.c_str());
        return;
    }
    g.issue_last.push_back(std::move(line));
    if (g.issue_last.size() > kIssueLast)
        g.issue_last.erase(g.issue_last.begin());
}

void issue_flush(Gpu& g)
{
    for (const std::string& l : g.issue_last)
        say("drawissue %s", l.c_str());
    g.issue_last.clear();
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
    scissor(g, fd::GlRect{1, 1, n - 1, n - 3});
    g.gl.Clear(GL_COLOR_BUFFER_BIT);
    scissor(g, fd::GlRect{0, 0, n, n});
    Buf b;
    b.tex = src;
    b.w = b.h = n;
    b.fourcc = DRM_FORMAT_ARGB8888;
    g.bufs[0] = b;
    GlDraw d;
    fd::gl_rect(d.m, 2, 2, 8, 8, n, n);
    d.color = 0x80FF0000;
    d.clip = fd::GlRect{0, 0, n, n};
    draw(g, d, d.clip);
    d.op = GlOp::Strip;
    d.fmt = fd::GlFmt::Opaque;
    d.sub[0] = fd::GlRect{1, 1, 2, n - 1};
    draw(g, d, d.clip);
    d.alpha = 128;
    d.filter = GlFilter::Linear;
    d.sub[0] = d.sub[1] = fd::GlRect{0, 0, n, n};
    for (GlOp op : {GlOp::Quad, GlOp::ScrimMix, GlOp::StripMix})
        for (fd::GlFmt fmt : {fd::GlFmt::Premul, fd::GlFmt::Cover}) {
            d.op = op;
            d.fmt = fmt;
            draw(g, d, d.clip);
        }
    const fd::GlCell two[] = {{0, 0, n, 1}, {0, 2, 1, n}};
    d.fmt = fd::GlFmt::Premul;
    d.filter = GlFilter::Turn;
    for (GlOp op : {GlOp::Quad, GlOp::StripMix}) {
        d.op = op;
        draw(g, d, d.clip);
    }
    d.op = GlOp::Quad;
    d.fmt = fd::GlFmt::Cover;
    draw(g, d, d.clip);
    d.fmt = fd::GlFmt::Premul;
    d.filter = GlFilter::Nearest;
    d.mode = fd::gl_cell_mode(0, 2);
    for (GlOp op : {GlOp::Quad, GlOp::ScrimMix}) {
        d.op = op;
        draw(g, d, d.clip, two);
    }
    d.mode = 0;
    d.filter = GlFilter::Linear;
    d.op = GlOp::ScrimOver;
    d.fmt = fd::GlFmt::Opaque;
    d.sa[1] = 128;
    draw(g, d, d.clip);
    d.sa[1] = 0;
    d.op = GlOp::Quad;
    for (fd::GlFmt fmt : {fd::GlFmt::CoverR, fd::GlFmt::CoverG, fd::GlFmt::CoverB}) {
        d.fmt = fmt;
        draw(g, d, d.clip);
    }
    d.fmt = fd::GlFmt::Cover;
    d.filter = GlFilter::Nearest;
    d.mode = fd::grain_mode(fd::kGrainEveryMin, 64);
    d.sub[2] = fd::GlRect{0, 0, n, n};
    fd::gl_rect(d.m, 0, 0, n, n, n, n);
    draw(g, d, d.clip);
    fd::gl_rect(d.m, 2, 2, 8, 8, n, n);
    d.sub[2] = fd::GlRect{};
    d.mode = 0;
    d.filter = GlFilter::Linear;
    d.sub[0] = fd::GlRect{1, 1, n - 1, n - 1};
    d.sub[1] = fd::GlRect{};
    for (fd::GlFmt fmt : {fd::GlFmt::Premul, fd::GlFmt::Cover}) {
        d.fmt = fmt;
        draw(g, d, d.clip);
    }
    d.sub[0] = fd::GlRect{0, 0, n, n};
    d.filter = GlFilter::Nearest;
    d.blend = fd::GlBlend::Copy;
    d.alpha = fd::kGlAlphaOne;
    d.fmt = fd::GlFmt::Opaque;
    for (uint32_t k : {fd::kGlAlphaOne / 2, 2 * fd::kGlAlphaOne}) {
        d.gain = k;
        d.scrim_k = fd::kGlAlphaOne / 2;
        draw(g, d, d.clip);
    }
    d.gain = fd::kGlAlphaOne;
    d.scrim_k = 0;
    d.fmt = fd::GlFmt::Ground;
    draw(g, d, d.clip);
    d.fmt = fd::GlFmt::Reground;
    draw(g, d, d.clip);
    d.fmt = fd::GlFmt::Unground;
    d.blend = fd::GlBlend::Over;
    draw(g, d, d.clip);
    d.filter = GlFilter::Linear;
    draw(g, d, d.clip);
    for (const Prog& p : g.linked) {
        use(g, p);
        blend(g, p.id != g.shots.id && p.id != g.shotsl.id);
        g.gl.UniformMatrix4fv(p.m, 1, 0, d.m);
        const GLint st[] = {p.st0, p.st1, p.st2}, cl[] = {p.c0, p.c1, p.c2};
        for (int k = 0; k < fd::kGlSrcs; k++) {
            bind_unit(g, k, g.bufs[0], GL_NEAREST);
            sub_rect(g, st[k], g.bufs[0], d.sub[0]);
            tap_rect(g, cl[k], g.bufs[0], d.sub[0], false);
        }
        g.gl.DrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    }
    Buf o;
    o.tex = src;
    o.w = fd::board::kScreenW + 2;
    o.h = fd::board::kScreenH + 2;
    if constexpr (fd::board::kGlOwnCopy) {
        if (!own_copy(g, o))
            init_fail(gp::kErrWarm, "warm up own texture failed");
        o.owned = true;
        g.gl.BindFramebuffer(GL_FRAMEBUFFER, fbo);
        g.gl.Viewport(0, 0, n, n);
        g.vw = g.vh = (float)n;
        scissor(g, fd::GlRect{0, 0, n, n});
    }
    g.bufs[1] = o;
    GlDraw x;
    x.op = GlOp::Mix;
    x.blend = fd::GlBlend::Copy;
    fd::gl_rect(x.m, 2, 2, 8, 8, n, n);
    for (int k = 0; k < fd::kGlSrcs; k++) {
        x.src[k] = 1;
        x.sub[k] = fd::GlRect{0, 0, (int32_t)o.w, (int32_t)o.h};
        x.sf[k] = fd::GlFmt::Opaque;
    }
    for (GlFilter f : {GlFilter::Nearest, GlFilter::Linear}) {
        x.filter = f;
        for (int k = 0; k < fd::kGlSrcs; k++) {
            x.sa[k] = fd::kGlAlphaOne;
            draw_mix(g, x, fd::GlRect{0, 0, n, n});
        }
        std::fill(std::begin(x.sa), std::end(x.sa), 0u);
    }
    x.filter = GlFilter::Nearest;
    x.fmt = fd::GlFmt::Opaque;
    x.color = 0x80FF0000;
    x.sa[1] = 128;
    for (GlOp op : {GlOp::ScrimMix, GlOp::ScrimOver}) {
        x.op = op;
        draw(g, x, fd::GlRect{0, 0, n, n});
    }
    g.bufs.erase(1);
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
        void* sync = sync_make(g);
        if (!sync)
            init_fail(gp::kErrWarm, "warm up fence failed");
        EGLint r = sync_wait(g, sync, kSyncFlush, (uint64_t)kWarmFenceMs * 1000000);
        sync_free(g, sync);
        if (r != kSatisfied)
            init_fail(gp::kErrWarm, "warm up fence not signaled in %d ms", kWarmFenceMs);
    }
    GLenum e = g.gl.GetError();
    if (e)
        init_fail(gp::kErrWarm, "warm up gl error 0x%x", e);
    g.gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
    if (g.gl.DeleteFramebuffers)
        g.gl.DeleteFramebuffers(1, &fbo);
    if (o.own_fbo && g.gl.DeleteFramebuffers)
        g.gl.DeleteFramebuffers(1, &o.own_fbo);
    if (o.own)
        g.gl.DeleteTextures(1, &o.own);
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

void back_load(Gpu& g)
{
    Back& b = back();
    b.FenceSync = (decltype(b.FenceSync))gl_sym("glFenceSync");
    b.ClientWaitSync = (decltype(b.ClientWaitSync))gl_sym("glClientWaitSync");
    b.DeleteSync = (decltype(b.DeleteSync))gl_sym("glDeleteSync");
    b.GenBuffers = (decltype(b.GenBuffers))gl_sym("glGenBuffers");
    b.DeleteBuffers = (decltype(b.DeleteBuffers))gl_sym("glDeleteBuffers");
    b.BindBuffer = (decltype(b.BindBuffer))gl_sym("glBindBuffer");
    b.BufferData = (decltype(b.BufferData))gl_sym("glBufferData");
    b.MapBufferRange = (decltype(b.MapBufferRange))gl_sym("glMapBufferRange");
    b.UnmapBuffer = (decltype(b.UnmapBuffer))gl_sym("glUnmapBuffer");
    if (!b.FenceSync || !b.ClientWaitSync || !b.DeleteSync || !b.GenBuffers || !b.DeleteBuffers || !b.BindBuffer ||
        !b.BufferData || !b.MapBufferRange || !b.UnmapBuffer)
        init_fail(gp::kErrLibs, "missing read back entry points");
    if (!has((const char*)g.gl.GetString(GL_EXTENSIONS), "GL_EXT_read_format_bgra"))
        init_fail(gp::kErrEgl, "no GL_EXT_read_format_bgra");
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
        if constexpr (kBack)
            back_load(g);
    }
}

void up(Gpu& g)
{
    std::string why;
    if (!gl_load(g.egl, g.gl, why))
        init_fail(gp::kErrLibs, "%s", why.c_str());
    if (!g.gl.BlendFuncSeparate || !g.gl.Uniform1f || !g.gl.Uniform4f || !g.gl.Flush || !g.gl.DeleteTextures ||
        !g.gl.Scissor || (!kBack && (!g.egl.CreateSyncKHR || !g.egl.DestroySyncKHR)) ||
        (kNative && !g.egl.DupNativeFenceFDANDROID))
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
    }
    if constexpr (kUp) {
        if (!has((const char*)g.gl.GetString(GL_EXTENSIONS), "GL_EXT_texture_format_BGRA8888"))
            init_fail(gp::kErrEgl, "no GL_EXT_texture_format_BGRA8888");
    }
    g.gl.GetIntegerv(GL_MAX_TEXTURE_SIZE, &g.max_tex);
    GLint point[2] = {};
    g.gl.GetIntegerv(GL_ALIASED_POINT_SIZE_RANGE, point);
    if (point[1] < fd::kGrainScale)
        init_fail(gp::kErrGl, "points of %d px at most", point[1]);
    g.fill = make_prog(g, kFsFill);
    g.tex = make_prog(g, fd::board::kGlFragHigh ? kFsTex : kFsTexX);
    g.expo = make_prog(g, kFsExpo);
    g.tone = make_prog(g, kFsTone);
    g.strip = make_prog(g, fd::board::kGlFragHigh ? kFsStrip : kFsStripX);
    g.cover = make_prog(g, kFsCover);
    if constexpr (!fd::board::kGlFragHigh) {
        g.texin = make_prog(g, unclamped(kFsTexX).c_str(), kVs, true);
        g.expoin = make_prog(g, unclamped(kFsExpo).c_str(), kVs, true);
        g.tonein = make_prog(g, unclamped(kFsTone).c_str(), kVs, true);
        g.coverin = make_prog(g, unclamped(kFsCover).c_str(), kVs, true);
        g.expolin = make_prog(g, unclamped(kFsExpoLean).c_str(), kVs, true);
        g.tonelin = make_prog(g, unclamped(kFsToneLean).c_str(), kVs, true);
    }
    if constexpr (kBare) {
        g.texb = make_prog(g, kFsTexBare);
        for (int k = 0; k < 4; k++)
            g.coverb[k] = make_prog(g, kFsCoverBare[k]);
        g.shots = make_prog(g, kFsShots, kVsShots);
        g.shotsl = make_prog(g, kFsShotsLim, kVsShots);
    }
    g.expol = make_prog(g, kFsExpoLean);
    g.tonel = make_prog(g, kFsToneLean);
    g.grain = make_prog(g, kFsGrain, kVsGrain);
    g.ground = make_prog(g, kFsGround);
    g.reground = make_prog(g, kFsReground);
    g.unground = make_prog(g, kFsUnground);
    g.scrim = make_prog(g, fd::board::kGlFragHigh ? kFsScrim : kFsScrimX);
    g.mix = make_prog(g, fd::board::kGlFragHigh ? kFsStripMix : kFsStripMixX);
    g.over = make_prog(g, fd::board::kGlFragHigh ? kFsScrimOver : kFsScrimOverX);
    g.turn = make_prog(g, kFsTurn);
    g.turncover = make_prog(g, kFsTurnCover);
    g.turnmix = make_prog(g, kFsTurnMix, kVsMix);
    if constexpr (kWin)
        win().copy = make_prog(g, kFsCopy);
    if constexpr (kUp)
        win().pack.reserve(kPackMax);
    for (int n = 0; n < 3; n++) {
        std::string fs = kFsMixHead, in = kFsMixHead;
        for (int k = 0; k <= n; k++) {
            fs += kFsMixSrc[k];
            in += kFsMixIn[k];
        }
        g.mixn[n] = make_prog(g, (fs + kFsMixEnd).c_str(), kVsMix);
        g.mixin[n] = make_prog(g, (in + kFsMixEnd).c_str(), kVsMix);
        for (const Prog* p : {&g.mixn[n], &g.mixin[n]})
            if (p->wt < 0 || p->col < 0 || p->st0 < 0 || (n > 0 && p->st1 < 0) ||
                (n == 2 && (p->st2 < 0 || p->s2 < 0)))
                init_fail(gp::kErrGl, "program locations");
        if (g.mixn[n].c0 < 0 || (n == 2 && g.mixn[n].c2 < 0))
            init_fail(gp::kErrGl, "program locations");
    }
#if FD_DEVCTL
    g.snap_on = !(getenv("FUNEOS_GL_SNAP") && !strcmp(getenv("FUNEOS_GL_SNAP"), "0"));
    if (!g.snap_on)
        say("FUNEOS_GL_SNAP=0 set, quads draw at their own edges with no texel correction");
    if (getenv("FUNEOS_GL_LEAN") && !strcmp(getenv("FUNEOS_GL_LEAN"), "0")) {
        g.lean_on = false;
        say("FUNEOS_GL_LEAN=0 set, every quad draws through the rounding and clamped programs");
    }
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
    g.own_log = fd::board::kGlOwnCopy && getenv("FUNEOS_GL_OWNLOG") != nullptr;
    g.no_clear = getenv("FUNEOS_GL_NOCLEAR") != nullptr;
    if (g.own_log)
        say("FUNEOS_GL_OWNLOG set: own rebind lines, each frame's rebind set, at most %d; own made lines, each "
            "layer's first use, at most %d; own sum lines, a window of 1 s or more each, at most %u",
            kOwnLines, kFrameLines, kSumLines);
    if (g.no_clear)
        say("FUNEOS_GL_NOCLEAR set, frames draw without the ground clear");
    g.strip_on = !getenv("FUNEOS_GL_STRIPCLAMP");
    if (!g.strip_on)
        say("FUNEOS_GL_STRIPCLAMP set, strips draw through the clamped texture program");
#endif
    for (const Prog* p : {&g.tex, &g.expo, &g.tone, &g.strip, &g.cover, &g.ground, &g.reground, &g.unground, &g.scrim,
                          &g.mix})
        if (p->a < 0 || p->s0 < 0 || p->st0 < 0)
            init_fail(gp::kErrGl, "program locations");
    if (g.expo.ex < 0 || g.tone.ex < 0 || g.tone.lum < 0 || g.grain.cp < 0 || g.grain.st0 < 0)
        init_fail(gp::kErrGl, "program locations");
    if constexpr (!fd::board::kGlFragHigh) {
        for (const Prog* p : {&g.texin, &g.expoin, &g.tonein, &g.coverin})
            if (p->a < 0 || p->s0 < 0 || p->st0 < 0)
                init_fail(gp::kErrGl, "program locations");
        if (g.texin.opq < 0 || g.expoin.ex < 0 || g.tonein.ex < 0 || g.tonein.lum < 0 || g.coverin.col < 0 ||
            g.coverin.sel < 0)
            init_fail(gp::kErrGl, "program locations");
        for (const Prog* p : {&g.expolin, &g.tonelin})
            if (p->cp < 0 || p->up < 0 || p->s0 < 0 || p->st0 < 0 || (p == &g.tonelin && p->lim < 0))
                init_fail(gp::kErrGl, "program locations");
    }
    if constexpr (kBare) {
        for (const Prog* p : {&g.texb, &g.coverb[0], &g.coverb[1], &g.coverb[2], &g.coverb[3]})
            if (p->cp < 0 || p->s0 < 0 || p->st0 < 0)
                init_fail(gp::kErrGl, "program locations");
        for (const Prog* p : {&g.shots, &g.shotsl})
            if (p->cp < 0 || p->up < 0 || p->s0 < 0 || p->s1 < 0 || p->st0 < 0 || p->st1 < 0 || p->st2 < 0 ||
                (p == &g.shots ? p->wt : p->lim) < 0)
                init_fail(gp::kErrGl, "program locations");
    }
    for (const Prog* p : {&g.expol, &g.tonel})
        if (p->cp < 0 || p->up < 0 || p->s0 < 0 || p->st0 < 0 || p->c0 < 0 || (p == &g.tonel && p->lim < 0))
            init_fail(gp::kErrGl, "program locations");
    if (g.fill.col < 0 || g.cover.col < 0 || g.cover.sel < 0 || g.ground.col < 0 || g.reground.col < 0 ||
        g.reground.rec < 0 || g.unground.rec < 0 || g.scrim.col < 0 || g.mix.s1 < 0 || g.mix.st1 < 0)
        init_fail(gp::kErrGl, "program locations");
    g.gl.UseProgram(0);
    g.gl.ActiveTexture(GL_TEXTURE0);
    target_kind(g, kToFrame);
    g.gl.Enable(GL_SCISSOR_TEST);
    warm(g);
}

GLuint noise_texture(Gl& gl)
{
    constexpr int n = fd::kGlassGrain;
    std::vector<uint32_t> px;
    for (int y = 0; y < n; y++)
        for (int x = 0; x < n; x++)
            px.push_back(0x01010101u * (uint32_t)fd::glass_grain(x, y));
    const GLuint t = own_texture(gl, px.data(), n);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, kRepeat);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, kRepeat);
    return t;
}

struct GroundProg {
    bool page = false, part = false, two = false;
};

GroundProg ground_prog(gp::Late k)
{
    return {k == gp::Late::GroundPage || k == gp::Late::GroundPageTwo,
            k == gp::Late::GroundPart || k == gp::Late::GroundPartTwo, k >= gp::Late::GroundFillTwo};
}

void warm_ground(Gpu& g, GroundProg k)
{
    const int n = 16;
    const uint32_t px[n * n] = {};
    uint32_t page = 0, tile = 0, onto = 0;
    for (const auto& [id, b] : g.bufs) {
        if (fd::board::kGlOwnCopy && b.role == gp::Role::Target && b.fbo && id != g.last)
            onto = id;
        if (b.role != gp::Role::Layer || !(b.owned ? b.own : b.tex) || b.w < (uint32_t)n || b.h < (uint32_t)n)
            continue;
        uint32_t& to = b.fourcc == DRM_FORMAT_XRGB8888 ? page : tile;
        if (!to && (b.fourcc == DRM_FORMAT_XRGB8888 || b.fourcc == DRM_FORMAT_ARGB8888))
            to = id;
    }
    GLuint plain = 0, dst = 0, fbo = 0;
    if (!tile) {
        Buf b;
        b.tex = plain = own_texture(g.gl, px, n);
        b.w = b.h = n;
        b.fourcc = DRM_FORMAT_ARGB8888;
        g.bufs[0] = b;
    }
    if (!g.noise.tex)
        g.noise.tex = noise_texture(g.gl);
    if (!onto) {
        dst = own_texture(g.gl, px, n);
        g.gl.GenFramebuffers(1, &fbo);
    }
    std::fill(std::begin(g.unit_tex), std::end(g.unit_tex), 0u);
    g.gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
    g.gl.BindFramebuffer(GL_FRAMEBUFFER, onto ? g.bufs[onto].fbo : fbo);
    if (!onto)
        g.gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, dst, 0);
    if (!onto && g.gl.CheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
        init_fail(gp::kErrWarm, "warm up fbo incomplete");
    const int w = onto ? (int)g.bufs[onto].w : n, h = onto ? (int)g.bufs[onto].h : n;
    g.gl.Viewport(0, 0, w, h);
    g.vw = (float)w;
    g.vh = (float)h;
    GlDraw look, on;
    look.op = GlOp::Glass;
    look.src[0] = look.src[1] = tile;
    look.sub[0] = look.sub[1] = fd::GlRect{0, 0, n / 2, n};
    fd::GlGlass v;
    v.edge = g.vw;
    v.lit = (float)n / 2;
    v.song = k.two ? 0.5f : 1.0f;
    fd::glass_put(look, v);
    const fd::GlRect px1{0, 0, 1, 1};
    target_kind(g, k.part ? kToGroup : kToFrame);
    if (k.part) {
        on.bare = fd::kGlPlate;
        on.clip = px1;
        fd::gl_rect(on.m, onto ? -2 * g.vw : 0, 0, g.vw, g.vh, g.vw, g.vh);
        scissor(g, px1);
        for (uint32_t own : {fd::kGlAlphaOne, 0u}) {
            on.scrim_k = own;
            draw_plate(g, look, on);
        }
    } else {
        on.op = k.page ? GlOp::Quad : GlOp::Fill;
        on.src[0] = page ? page : tile;
        on.sub[0] = fd::GlRect{0, 0, n, n};
        fd::gl_rect(on.m, 0, 0, n, n, g.vw, g.vh);
        draw_glass(g, look, on, px1, onto != 0);
    }
    g.gl.Flush();
    if (GLenum e = g.gl.GetError())
        init_fail(gp::kErrWarm, "warm up gl error 0x%x", e);
    g.gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
    if (fbo && g.gl.DeleteFramebuffers)
        g.gl.DeleteFramebuffers(1, &fbo);
    if (!tile)
        g.bufs.erase(0);
    if (plain || dst) {
        const GLuint ts[] = {plain, dst};
        g.gl.DeleteTextures(2, ts);
        std::fill(std::begin(g.unit_tex), std::end(g.unit_tex), 0u);
    }
}

const Prog& late_prog(Gpu& g, gp::Late k)
{
    const GroundProg of = ground_prog(k);
    if (of.part)
        return g.plate[of.two] = make_prog(g, plate_fs(of.two).c_str(), kVsPlate);
    return g.glass[of.page][of.two] = make_prog(g, glass_fs(of.page, of.two).c_str(), kVsGlass);
}

bool late_whole(const Prog& p, gp::Late k)
{
    const GroundProg of = ground_prog(k);
    return p.s0 >= 0 && p.s1 >= 0 && p.c0 >= 0 && p.c2 >= 0 && p.col >= 0 && p.rec >= 0 && p.ex >= 0 && p.wt >= 0 &&
           p.opq >= 0 && p.sel >= 0 && (p.s2 >= 0 || !of.page) && (p.c1 >= 0 || !of.two) &&
           (p.st0 >= 0 || !(of.page || of.part));
}

void on_make(Gpu& g, const gp::Make& m)
{
    if (m.id >= gp::kLates || !gp::late_ground(m.id) || g.made >> m.id & 1)
        bad("make", m.type, sizeof m);
    const gp::Late k = (gp::Late)m.id;
    const double t = mono_us();
    if constexpr (kBgal)
        bgal::set_at("make", m.id);
    if (uint32_t e = drain(g.gl))
        say("gl error 0x%x stood before program %s", e, gp::kLateNames[m.id]);
    g_making = m.id;
    const Prog& p = late_prog(g, k);
    if (!late_whole(p, k))
        init_fail(gp::kErrGl, "program locations");
    warm_ground(g, ground_prog(k));
    g_making = gp::kLates;
    g.made |= 1u << m.id;
    say("program %s made in %.1f ms", gp::kLateNames[m.id], (mono_us() - t) / 1000);
    gp::Ack a;
    a.type = gp::kMade;
    a.id = m.id;
    a.ok = 1;
    if (!send_msg(&a, sizeof a))
        _exit(4);
}

void own_free(Gpu& g, Buf& b)
{
    if (b.own_fbo && g.gl.DeleteFramebuffers)
        g.gl.DeleteFramebuffers(1, &b.own_fbo);
    if (b.own) {
        for (GLuint& t : g.unit_tex)
            if (t == b.own)
                t = 0;
        g.gl.DeleteTextures(1, &b.own);
    }
    b.own = b.own_fbo = 0;
}

void gl_drop(Gpu& g, Buf& b)
{
    for (Buf& t : b.pics)
        gl_drop(g, t);
    if constexpr (kBack)
        if (back_close(b.img))
            b.img = nullptr;
    if constexpr (kUp)
        if (b.img) {
            munmap(b.img, (size_t)b.w * b.h * 4);
            b.img = nullptr;
        }
    own_free(g, b);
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
    if (b.fd >= 0)
        close(b.fd);
    b = Buf{};
}

void strips_drop(Gpu& g, uint32_t id)
{
    for (size_t i = 0; i < g.strips.size();) {
        if (g.strips[i].id != id) {
            i++;
            continue;
        }
        gl_drop(g, g.strips[i].b);
        g.strips.erase(g.strips.begin() + (std::ptrdiff_t)i);
    }
}

constexpr size_t kSpares = 8;
constexpr struct {
    int across, down;
} kReady[] = {{1, 1}, {1, 2}, {2, 2}, {2, 3}, {3, 3}, {4, 3}};

Buf pic_make(Gpu& g, uint32_t w, uint32_t h)
{
    Buf t;
    t.w = w;
    t.h = h;
    g.gl.GenTextures(1, &t.tex);
    bind_unit(g, 0, t, t.filter, false);
    g.gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    g.gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    g.gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    g.gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    g.gl.TexImage2D(GL_TEXTURE_2D, 0, (GLint)kBgra, (GLsizei)w, (GLsizei)h, 0, kBgra, GL_UNSIGNED_BYTE, nullptr);
    return t;
}

constexpr int kMissedLines = 16;

void miss(const gp::Span& s, GLenum e)
{
    gp::Missed m;
    m.err = e;
    m.s = s;
    if (!send_msg(&m, sizeof m))
        _exit(4);
}

void pic_miss(const Buf& b, const Buf& t, const Span& e)
{
    gp::Span s = e;
    s.y0 = e.top;
    s.y1 = (uint16_t)std::min(e.top + t.h, b.h);
    s.x0 = 0;
    s.x1 = (uint16_t)std::min(t.w, b.w);
    s.lanes = 0xF;
    miss(s, t.blank);
}

void pic_blank(Gpu& g, Buf& t, GLenum e)
{
    static const uint32_t none = 0;
    static int said = 0;
    if (said < kMissedLines && ++said)
        say("word texture %ux%u gl 0x%x, the word is left out", t.w, t.h, e);
    bind_unit(g, 0, t, t.filter, false);
    g.gl.TexImage2D(GL_TEXTURE_2D, 0, (GLint)kBgra, 1, 1, 0, kBgra, GL_UNSIGNED_BYTE, &none);
    drain(g.gl);
    t.blank = e;
}

void spares_drop(Gpu& g)
{
    for (Buf& t : g.spare)
        gl_drop(g, t);
    g.spare.clear();
}

void pics_ready(Gpu& g)
{
    for (const auto& r : kReady)
        g.spare.push_back(pic_make(g, (uint32_t)(r.across * gp::kPicW), (uint32_t)(r.down * gp::kPicH)));
    if (GLenum e = drain(g.gl)) {
        say("word textures gl 0x%x, none is kept ready", e);
        spares_drop(g);
    }
}

Buf& pic_for(Gpu& g, Buf& b, const Span& e)
{
    uint32_t w = (uint32_t)(e.steps & 15) * gp::kPicW, h = (uint32_t)(e.steps >> 4) * gp::kPicH;
    if (!b.bare) {
        bind_unit(g, 0, b, b.filter, false);
        g.gl.TexImage2D(GL_TEXTURE_2D, 0, (GLint)kBgra, 1, 1, 0, kBgra, GL_UNSIGNED_BYTE, nullptr);
        drain(g.gl);
        b.bare = true;
    }
    auto at = std::find_if(b.pics.begin(), b.pics.end(), [&](const Buf& t) { return t.top == e.top; });
    if (at != b.pics.end() && at->w == w && at->h == h && !(at->blank && e.y0 == (int)e.top))
        return *at;
    if (at == b.pics.end() && b.pics.size() >= 2)
        bad("a third picture on one buffer", gp::kFrame, 0);
    auto ready = std::find_if(g.spare.begin(), g.spare.end(), [&](const Buf& t) { return t.w == w && t.h == h; });
    Buf t;
    if (ready != g.spare.end()) {
        t = std::move(*ready);
        g.spare.erase(ready);
    } else {
        if (GLenum was = drain(g.gl))
            say("word texture: gl 0x%x was pending before it", was);
        t = pic_make(g, w, h);
        if (drain(g.gl)) {
            gl_drop(g, t);
            spares_drop(g);
            t = pic_make(g, w, h);
            if (GLenum err = drain(g.gl))
                pic_blank(g, t, err);
        }
    }
    t.top = e.top;
    if (at == b.pics.end()) {
        b.pics.push_back(std::move(t));
        return b.pics.back();
    }
    std::swap(*at, t);
    if (t.blank) {
        gl_drop(g, t);
        return *at;
    }
    if (g.spare.size() == kSpares) {
        gl_drop(g, g.spare.front());
        g.spare.erase(g.spare.begin());
    }
    g.spare.push_back(std::move(t));
    return *at;
}

void pics_end(Gpu& g, Buf& b, uint32_t id)
{
    static const uint32_t none = 0;
    const void* rows = b.bare || gp::kPackWords ? nullptr : b.img;
    for (Buf& t : b.pics)
        gl_drop(g, t);
    b.pics.clear();
    if (GLenum was = drain(g.gl))
        say("layer %u: gl 0x%x was pending before its one texture", id, was);
    bind_unit(g, 0, b, b.filter, false);
    auto make = [&] {
        g.gl.TexImage2D(GL_TEXTURE_2D, 0, (GLint)kBgra, (GLsizei)b.w, (GLsizei)b.h, 0, kBgra, GL_UNSIGNED_BYTE, rows);
        return drain(g.gl);
    };
    GLenum err = make();
    if (err) {
        spares_drop(g);
        bind_unit(g, 0, b, b.filter, false);
        err = make();
    }
    if (err) {
        if (!b.blank)
            say("layer %u texture %ux%u gl 0x%x, what it holds is left out", id, b.w, b.h, err);
        g.gl.TexImage2D(GL_TEXTURE_2D, 0, (GLint)kBgra, 1, 1, 0, kBgra, GL_UNSIGNED_BYTE, &none);
        drain(g.gl);
    }
    b.blank = err;
    b.bare = false;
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

bool image_open(Gpu& g, Buf& b, uint32_t id, int fd)
{
    const EGLint attr[] = {EGL_WIDTH, (EGLint)b.w, EGL_HEIGHT, (EGLint)b.h, EGL_LINUX_DRM_FOURCC_EXT,
                           (EGLint)gp::egl_fourcc(b.role, b.fourcc), EGL_DMA_BUF_PLANE0_FD_EXT, fd,
                           EGL_DMA_BUF_PLANE0_OFFSET_EXT, (EGLint)(b.top * b.pitch), EGL_DMA_BUF_PLANE0_PITCH_EXT,
                           (EGLint)b.pitch, EGL_NONE};
    b.img = g.egl.CreateImageKHR(g.dpy, nullptr, EGL_LINUX_DMA_BUF_EXT, nullptr, attr);
    if (!b.img)
        return false;
    if (g.unit != 0) {
        g.unit = 0;
        g.gl.ActiveTexture(GL_TEXTURE0);
    }
    g.gl.GenTextures(1, &b.tex);
    g.gl.BindTexture(GL_TEXTURE_2D, b.tex);
    g.unit_tex[0] = b.tex;
    g.gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    g.gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    g.gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    g.gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    if (GLenum e = drain(g.gl))
        say("import %u: gl 0x%x was pending before its image", id, e);
    g.gl.EGLImageTargetTexture2DOES(GL_TEXTURE_2D, b.img);
    return g.gl.GetError() == 0;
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
        static const uint32_t clear = 0;
        bool cpu = m.role == gp::Role::Layer, holes = false;
        if (cpu) {
            size_t size = (size_t)m.h * m.pitch;
            void* p = m.pitch == (uint64_t)m.w * 4 && fd_covers(fd, m)
                          ? mmap(nullptr, size, PROT_READ, MAP_SHARED, fd, 0)
                          : MAP_FAILED;
            struct stat st = {};
            holes = gp::kPackWords && fstat(fd, &st) == 0 && (uint64_t)st.st_blocks * 512 < size;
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
        if (GLenum e = drain(g.gl))
            say("import %u: gl 0x%x was pending before its texture", m.id, e);
        GLenum f = cpu ? kBgra : GL_RGBA;
        g.gl.TexImage2D(GL_TEXTURE_2D, 0, (GLint)f, holes ? 1 : (GLsizei)m.w, holes ? 1 : (GLsizei)m.h, 0, f,
                        GL_UNSIGNED_BYTE, holes ? &clear : b.img);
        b.bare = holes;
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
        if constexpr (kBack)
            if (m.role == gp::Role::Target) {
                if (ok && fd_covers(fd, m))
                    b.img = back_open(m, fd);
                close(fd);
                ok = b.img && g.gl.GetError() == 0;
            }
        return ok;
    }
    bool ok = image_open(g, b, m.id, fd);
    if (ok && b.role == gp::Role::Layer && gp::strips((uint64_t)b.w * b.h))
        b.fd = fd;
    else
        close(fd);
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
    if constexpr (kBgal)
        bgal::set_at("import", m.id);
    bool dump = gp::kReadback && m.role == gp::Role::Dump;
    bool mapped = m.role == gp::Role::Layer || dump || (kBack && m.role == gp::Role::Target);
    if ((kUp ? (fd >= 0) != mapped : fd < 0) || m.id == 0 || g.bufs.count(m.id) ||
        (m.role != gp::Role::Target && m.role != gp::Role::Layer && m.role != gp::Role::Group && !dump) || !m.w ||
        !m.h || !m.pitch || (dump && (m.w != (uint32_t)kW || m.h != (uint32_t)kH || m.pitch != m.w * 4)) ||
        ((gp::kReadback || kBack) && m.role == gp::Role::Target && (m.w != (uint32_t)kW || m.h != (uint32_t)kH)) ||
        (kBack && m.role == gp::Role::Target && m.pitch < m.w * 4))
        bad("import", m.type, sizeof m);
    Buf b;
    b.role = m.role;
    b.w = m.w;
    b.h = m.h;
    b.fourcc = m.fourcc;
    b.pitch = m.pitch;
    bool ok = gl_import(g, b, m, fd);
    if (!ok)
        say("import %u %ux%u pitch %u fourcc 0x%x failed egl 0x%x", m.id, m.w, m.h, m.pitch, m.fourcc,
            g.egl.GetError());
    if (ok && fd::board::kGlOwnCopy && !kUp && (b.role == gp::Role::Layer || b.role == gp::Role::Group))
        b.owned = true;
    if (ok)
        g.bufs[m.id] = std::move(b);
    else
        gl_drop(g, b);
    gp::Ack a;
    a.type = gp::kImported;
    a.id = m.id;
    a.ok = ok;
    if (!send_msg(&a, sizeof a))
        _exit(4);
}

void on_forget(Gpu& g, const gp::Forget& m)
{
    if constexpr (kBgal)
        bgal::set_at("forget", m.id);
    auto it = g.bufs.find(m.id);
    if (it == g.bufs.end())
        bad("forget of an unknown id", m.type, sizeof m);
    strips_drop(g, m.id);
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

constexpr int kForcedFails = 12;
int g_up_fails = 0, g_draw_fails = 0;

GLenum taken(Gpu& g, int& fails)
{
    GLenum e = drain(g.gl);
    if (!e && fails > 0) {
        fails--;
        e = gp::kNoMemory;
    }
    return e;
}

void rows_check(Gpu& g, Buf& b, const Span* s, int n)
{
    static int said = 0;
    GLenum e = b.blank ? b.blank : taken(g, g_up_fails);
    if (!e)
        return;
    if (!b.blank) {
        spares_drop(g);
        if (said < kMissedLines && ++said)
            say("layer %u rows gl 0x%x, they are asked for again", s->id, e);
    }
    gp::Span all = s[0];
    for (int i = 1; i < n; i++) {
        all.y0 = std::min(all.y0, s[i].y0);
        all.y1 = std::max(all.y1, s[i].y1);
        all.x0 = std::min(all.x0, s[i].x0);
        all.x1 = std::max(all.x1, s[i].x1);
        all.lanes |= s[i].lanes;
    }
    miss(all, e);
}

void gl_rebind(Gpu& g, Buf& b, const Span* s, int n, bool dirty = false)
{
    if constexpr (kUp) {
        if (!b.img)
            return;
        std::vector<uint32_t>& pack = win().pack;
        int from = 0, told = -1;
        for (int i = 0; i < n; i++) {
            const Span& e = s[i];
            if (e.steps) {
                if (from < i)
                    rows_check(g, b, s + from, i - from);
                from = i + 1;
            } else if (b.bare || (b.blank && i == 0)) {
                pics_end(g, b, e.id);
            }
            Buf& t = e.steps ? pic_for(g, b, e) : b;
            if (t.blank) {
                if (e.steps && std::exchange(told, (int)e.top) != (int)e.top)
                    pic_miss(b, t, e);
                continue;
            }
            bind_unit(g, 0, t, t.filter, false);
            int rows = e.y1 - e.y0, cols = e.x1 - e.x0, at = e.y0 - (int)t.top;
            int pitch = e.steps ? gp::pic_pitch(e.steps, (int)b.w) : (int)b.w;
            const uint32_t* src = (const uint32_t*)b.img + (size_t)t.top * b.w + (size_t)at * pitch + e.x0;
            if (cols == pitch) {
                g.gl.TexSubImage2D(GL_TEXTURE_2D, 0, 0, at, cols, rows, kBgra, GL_UNSIGNED_BYTE, src);
            } else {
                pack.resize((size_t)cols * rows);
                for (int y = 0; y < rows; y++)
                    memcpy(pack.data() + (size_t)y * cols, src + (size_t)y * pitch, (size_t)cols * 4);
                g.gl.TexSubImage2D(GL_TEXTURE_2D, 0, e.x0, at, cols, rows, kBgra, GL_UNSIGNED_BYTE, pack.data());
                std::memset(pack.data(), 0, pack.size() * sizeof(uint32_t));
                __asm__ volatile("" : : "r"(pack.data()) : "memory");
            }
            if (GLenum err = e.steps ? taken(g, g_up_fails) : 0) {
                spares_drop(g);
                pic_blank(g, t, err);
                told = (int)e.top;
                pic_miss(b, t, e);
            }
        }
        if (from < n)
            rows_check(g, b, s + from, n - from);
        return;
    }
    bind_unit(g, 0, b, b.filter, false);
    g.gl.EGLImageTargetTexture2DOES(GL_TEXTURE_2D, b.img);
    if (b.owned && dirty)
        own_copy(g, b);
}

void bind_once(Gpu& g, uint32_t id, Buf& b)
{
    if (g.bound.insert(id).second)
        gl_rebind(g, b, nullptr, 0, false);
}

using OwnList = std::vector<std::pair<uint32_t, fd::GlRect>>;

void own_told(Gpu& g, const char* how, uint32_t seq, uint32_t id, const fd::GlRect& r)
{
    if (g.own_log && g.own_lines < kFrameLines && ++g.own_lines)
        say("own %s seq %u id %u rect %d %d %d %d", how, seq, id, r.x0, r.y0, r.x1, r.y1);
    if (g.own_log && g.sum.lines < kSumLines) {
        g.sum.ahead++;
        g.sum.ahead_bytes += (uint64_t)(r.x1 - r.x0) * (r.y1 - r.y0) * 4;
    }
}

Buf* strip_for(Gpu& g, uint32_t id, const Buf& b, const fd::GlRect& r, const OwnList& all)
{
    constexpr int kGrid = 128, kOver = 256, kLive = 2, kJoin = 512;
    if (b.fd < 0 || !b.own || g.bound.count(id))
        return nullptr;
    auto holds = [&](const Strip& s, int top, int end) {
        return s.id == id && (int)s.b.top <= top && (int)(s.b.top + s.b.h) >= end;
    };
    int live = 0;
    for (Strip& s : g.strips)
        if (s.at == g.msgs) {
            if (holds(s, r.y0, r.y1))
                return &s.b;
            live += s.id == id;
        }
    int y0 = r.y0, y1 = r.y1;
    for (const auto& [i, o] : all)
        if (i == id) {
            y0 = std::min(y0, o.y0);
            y1 = std::max(y1, o.y1);
        }
    if (y1 - y0 > kJoin) {
        y0 = r.y0;
        y1 = r.y1;
    }
    if (live >= kLive || (y1 - y0) * 2 > (int)b.h)
        return nullptr;
    Strip* kept = nullptr;
    for (Strip& s : g.strips)
        if (s.at != g.msgs && holds(s, y0, y1) && (int)s.b.h <= y1 - y0 + kOver && (!kept || s.b.h < kept->b.h))
            kept = &s;
    if (kept) {
        kept->at = g.msgs;
        bind_unit(g, 0, kept->b, GL_NEAREST, false);
        g.gl.EGLImageTargetTexture2DOES(GL_TEXTURE_2D, kept->b.img);
        return &kept->b;
    }
    y0 -= y0 % kGrid;
    y1 = std::min((y1 + kGrid - 1) / kGrid * kGrid, (int)b.h);
    if (g.strips.size() >= (size_t)gp::kStrips) {
        auto old = std::min_element(g.strips.begin(), g.strips.end(),
                                    [](const Strip& p, const Strip& q) { return p.at < q.at; });
        if (old->at + 1 >= g.msgs)
            return nullptr;
        gl_drop(g, old->b);
        g.strips.erase(old);
    }
    if (GLenum e = drain(g.gl))
        g.after_err = e;
    Strip& s = g.strips.emplace_back();
    s.id = id;
    s.at = g.msgs;
    s.b.role = b.role;
    s.b.fourcc = b.fourcc;
    s.b.w = b.w;
    s.b.h = (uint32_t)(y1 - y0);
    s.b.top = (uint32_t)y0;
    s.b.pitch = b.pitch;
    if (!image_open(g, s.b, id, b.fd)) {
        say("rows %d to %d of layer %u have no image, egl 0x%x, the helper ends", y0, y1, id, g.egl.GetError());
        _exit(6);
    }
    return &s.b;
}

void rows_copy(Gpu& g, const OwnList& all, const char* how, uint32_t seq)
{
    for (const auto& [id, r] : all) {
        auto at = g.bufs.find(id);
        if (at == g.bufs.end() || !at->second.owned)
            continue;
        Buf& b = at->second;
        Buf* s = strip_for(g, id, b, r, all);
        if (!s)
            bind_once(g, id, b);
        if (!own_copy(g, b, b.own ? &r : nullptr, s)) {
            say("own copy of layer %u %s frame %u failed, the helper ends", id, how, seq);
            _exit(6);
        }
        own_told(g, how, seq, id, r);
    }
}

uint32_t frame_err(Gpu& g, const fd::GlFrameCmd& c, uint32_t err)
{
    for (uint32_t i = 0; i < c.count && !err; i++)
        for (int k = 0; k < fd::gl_srcs(c.draws[i].op); k++)
            if (uint64_t at = g.bufs[c.draws[i].src[k]].failed; at && g.msgs - at < fd::kGlInFlight)
                err = gp::kErrBase;
    if (auto it = g.bufs.find(c.target); c.target && it != g.bufs.end()) {
        Buf& t = it->second;
        const fd::GlRect &r = c.damage, l = t.lost;
        if (err) {
            bool old = !t.failed || g.msgs - t.failed >= fd::kGlInFlight;
            t.lost = old ? r : fd::GlRect{std::min(l.x0, r.x0), std::min(l.y0, r.y0), std::max(l.x1, r.x1),
                                          std::max(l.y1, r.y1)};
            t.failed = g.msgs;
        } else if (c.count && r.x0 <= l.x0 && r.y0 <= l.y0 && r.x1 >= l.x1 && r.y1 >= l.y1) {
            t.failed = 0;
        }
    }
    if (err)
        spares_drop(g);
    return err;
}

void show(Gpu& g, const Pend& p)
{
    Win& w = win();
    uint32_t err = p.err;
    auto it = g.bufs.find(p.target);
    if (it != g.bufs.end() && (p.back || p.slot) && !err) {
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
    if (it != g.bufs.end() && p.show && !err) {
        Buf& t = it->second;
        if constexpr (kBack) {
            swapped = p.rect.x1 <= (int32_t)t.w && p.rect.y1 <= (int32_t)t.h && back_copy(t, p.rect);
        } else {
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
            err = drain(g.gl);
            swapped = err || w.SwapBuffers(g.dpy, w.surf);
        }
    }
    sync_free(g, p.sync);
    gp::Done d;
    d.seq = p.seq;
    d.err = err ? err : g.gl.GetError();
    if (!swapped && !d.err)
        d.err = kBack ? gp::kErrCopy : gp::kErrEgl;
    if (!send_msg(&d, sizeof d))
        _exit(4);
    frame_say(g, p.seq, p.recv, p.issued, p.end);
}

void took(Win& w, const Pend& p, double now)
{
    if (std::exchange(w.slept, false)) {
        w.took_n = 0;
    } else if (p.show) {
        int i = w.took_n++ % kTook;
        w.took[i] = now - std::max(p.at, w.done_at);
        w.took_work[i] = p.work;
    }
    w.done_at = now;
    w.shown_at = p.show ? now : w.shown_at;
}

int look_ms(const Win& w)
{
    const Pend& p = w.pend.front();
    if (!p.show || w.took_n < kTook || p.work < *std::min_element(w.took_work, w.took_work + kTook) / 4 * 3)
        return 1;
    double least = *std::min_element(w.took, w.took + kTook);
    return std::max(1, (int)((std::max(p.at, w.done_at) + least - kTookLeadUs - mono_us()) / 1000));
}

void finish(Gpu& g, size_t wait, size_t keep)
{
    Win& w = win();
    while (w.pend.size() > keep) {
        Pend& p = w.pend.front();
        EGLint r = sync_wait(g, p.sync, 0, wait ? kForever : 0);
        if (r != kSatisfied && (wait || (kBack && r == (EGLint)kWaitFailed))) {
            say("frame %u fence wait 0x%x egl 0x%x", p.seq, r, g.egl.GetError());
            _exit(5);
        }
        if (r != kSatisfied)
            return;
        took(w, p, mono_us());
        show(g, p);
        p.src.clear();
        w.src_free.push_back(std::move(p.src));
        w.pend.erase(w.pend.begin());
        wait -= wait > 0;
    }
}

void settle(Gpu& g, const Span* s, int n, size_t keep)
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
        finish(g, last, keep);
}

void queue(Gpu& g, uint32_t seq, const fd::GlFrameCmd& c, double recv, double issued)
{
    uint32_t err = c.target ? taken(g, g_draw_fails) : drain(g.gl);
    if constexpr (kBack) {
        auto t = g.bufs.find(c.target);
        if (!err && t != g.bufs.end() && t->second.role == gp::Role::Target) {
            back_read(g, t->second, c.damage);
            err = drain(g.gl);
        }
    }
    gp::Done d;
    d.seq = seq;
    d.err = frame_err(g, c, err);
    void* sync = d.err && !gp::err_again(d.err) ? nullptr : sync_make(g);
    g.gl.Flush();
    if (!sync) {
        d.err = d.err && !gp::err_again(d.err) ? d.err : gp::kErrFence;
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
    p.err = d.err;
    p.sync = sync;
    p.recv = recv;
    p.issued = issued;
    p.at = mono_us();
    p.end = g.frame_time ? p.at : 0;
    p.work = kBack ? 0 : kW * kH;
    p.back = c.flags & fd::kGlCmdReadback;
    p.slot = c.flags & fd::kGlCmdSlotRead;
    p.rect = c.damage;
    auto it = g.bufs.find(c.target);
    p.show = it != g.bufs.end() && it->second.role == gp::Role::Target;
    if (p.show && p.at - win().shown_at > kTookRestUs)
        win().took_n = 0;
    for (uint32_t i = 0; i < c.count; i++) {
        const GlDraw& d = c.draws[i];
        p.work += std::max(0, std::min(d.clip.x1, c.damage.x1) - std::max(d.clip.x0, c.damage.x0)) *
                  std::max(0, std::min(d.clip.y1, c.damage.y1) - std::max(d.clip.y0, c.damage.y0));
        int n = fd::gl_srcs(d.op), lane = n == 1 ? fd::gl_lane(d.fmt) : -1, e = d.filter != GlFilter::Nearest;
        for (int k = 0; k < n; k++) {
            const fd::GlRect& r = fd::gl_tap(d, k);
            p.src.push_back(PendSrc{d.src[k], fd::GlRect{r.x0 - e, r.y0 - e, r.x1 + e, r.y1 + e},
                                    lane >= 0 ? 1u << lane : 0xFu});
        }
    }
    win().pend.push_back(std::move(p));
}

bool draws(const fd::GlFrameCmd& c, uint32_t id)
{
    for (uint32_t d = 0; d < c.count; d++)
        for (int k = 0; k < fd::gl_srcs(c.draws[d].op); k++)
            if (c.draws[d].src[k] == id)
                return true;
    return false;
}

void drawn_ids(const fd::GlFrameCmd& c, std::vector<uint32_t>& ids)
{
    ids.clear();
    for (uint32_t d = 0; d < c.count; d++)
        for (int k = 0; k < fd::gl_srcs(c.draws[d].op); k++)
            ids.push_back(c.draws[d].src[k]);
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
}

void upload(Gpu& g, const unsigned char* t, const std::vector<uint32_t>* ids, bool drawn)
{
    Win& w = win();
    size_t keep = ids && !drawn;
    uint32_t n = 0;
    memcpy(&n, t, sizeof n);
    w.spans.resize(n);
    if (n)
        memcpy((void*)w.spans.data(), t + sizeof n, n * sizeof(Span));
    for (uint32_t i = 0; i < n;) {
        uint32_t id = w.spans[i].id, j = i;
        while (j < n && w.spans[j].id == id)
            j++;
        if (!ids || std::binary_search(ids->begin(), ids->end(), id) == drawn) {
            settle(g, w.spans.data() + i, (int)(j - i), keep);
            gl_rebind(g, g.bufs[id], w.spans.data() + i, (int)(j - i));
            finish(g, 0, keep);
        }
        i = j;
    }
    finish(g, 0, 0);
}

void await_msg(Gpu& g)
{
    for (;;) {
        finish(g, 0, 0);
        win().slept = false;
        if (win().pend.empty())
            return;
        pollfd p = {kSock, POLLIN, 0};
        int ms = look_ms(win());
        int r = poll(&p, 1, ms);
        win().slept = r == 0 && ms > 1;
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
    return f.cmd.count <= fd::kGlMaxDraws && n >= gp::frame_bytes(f.cmd.count)
               ? std::min(n, gp::frame_bytes(f.cmd.count, fd::gl_cells_end(f.cmd)))
               : n;
}

uint64_t undrawn_bytes(const unsigned char* t, const fd::GlFrameCmd* c)
{
    uint32_t n = 0;
    memcpy(&n, t, sizeof n);
    uint64_t bytes = 0;
    for (uint32_t i = 0; i < n; i++) {
        gp::Span s;
        memcpy(&s, t + sizeof n + i * sizeof s, sizeof s);
        bytes += c && draws(*c, s.id) ? 0 : (uint64_t)(s.y1 - s.y0) * (uint64_t)(s.x1 - s.x0) * 4;
    }
    return bytes;
}

template <class F> void frame_tail(const gp::Frame& f, size_t n, F info_of)
{
    size_t head = frame_head(f, n);
    const unsigned char* t = (const unsigned char*)&f + head;
    if (!gp::spans_ok(t, n - head, info_of) || undrawn_bytes(t, &f.cmd) > gp::kSpanCap)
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

void own_after(Gpu& g, uint32_t seq)
{
    if (g.after.empty())
        return;
    rows_copy(g, g.after, "after", seq);
    g.after.clear();
    g.gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
    g.gl.Flush();
    if (GLenum e = drain(g.gl))
        g.after_err = e;
    if (g.after_err)
        say("own copy after frame %u: gl 0x%x", seq, g.after_err);
}

void on_frame(Gpu& g, const gp::Frame& f, size_t n)
{
    double recv = g.frame_time ? mono_us() : 0;
    static uint64_t frames = 0;
#if FD_DEVCTL
    static const uint64_t sim = getenv("FUNEOS_GL_SIM") ? strtoull(getenv("FUNEOS_GL_SIM"), nullptr, 10) : 0;
    static const bool sim_fence = getenv("FUNEOS_GL_SIM_FENCE") != nullptr;
    static const bool sim_upload = getenv("FUNEOS_GL_SIM_UPLOAD") != nullptr;
    static const bool sim_draw = getenv("FUNEOS_GL_SIM_DRAW") != nullptr;
    if ((sim_upload || sim_draw) && frames + 1 == sim) {
        frames++;
        g_up_fails = sim_upload ? kForcedFails : 0;
        g_draw_fails = sim_draw ? kForcedFails : 0;
        say("gpusim: the next %d writes of rows and the next %d frames fail, from frame %u", g_up_fails, g_draw_fails,
            f.seq);
    }
#else
    constexpr uint64_t sim = 0;
    constexpr bool sim_fence = false;
#endif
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
    if constexpr (kBgal)
        bgal::set_at("frame", f.seq);
    if constexpr (kUp)
        frame_tail(f, n, info_of);
    g.msgs++;
    const fd::GlFrameCmd& c = f.cmd;
    if ((c.flags & fd::kGlCmdSlotRead) &&
        (!g.slot_read || (int64_t)(c.damage.x1 - c.damage.x0) * (c.damage.y1 - c.damage.y0) > (int64_t)kPx))
        bad("slot read", f.type, (ssize_t)n);
    bool issue = g.own_log && (c.flags & fd::kGlCmdIssue);
    if (g.own_log && !issue && !g.issue_last.empty())
        issue_flush(g);
    double i_own = issue ? mono_us() : 0;
    std::set<uint32_t> fresh;
    bool dirty = gp::rebinds(c, [&](uint32_t id) { fresh.insert(id); });
    if constexpr (kUp) {
        drawn_ids(c, win().drawn);
        upload(g, (const unsigned char*)&f + frame_head(f, n), &win().drawn, true);
    } else {
        bool sum = g.own_log && g.sum.lines < kSumLines;
        std::set<uint32_t> made;
        g.bound.clear();
        for (uint32_t i = 0; i < c.count; i++)
            for (int k = 0; k < fd::gl_srcs(c.draws[i].op); k++) {
                uint32_t id = c.draws[i].src[k];
                Buf& b = g.bufs[id];
                if (!b.owned || b.own || (c.draws[i].op == GlOp::Own && c.draws[i].mode))
                    continue;
                bind_once(g, id, b);
                if (!own_copy(g, b)) {
                    say("own copy of layer %u at frame %u failed, the helper ends", id, f.seq);
                    _exit(6);
                }
                made.insert(id);
                if (g.own_log && g.own_made < kFrameLines && ++g.own_made)
                    say("own made seq %u id %u %ux%u texture %u fbo %u", f.seq, id, b.w, b.h, b.own, b.own_fbo);
            }
        if constexpr (fd::board::kGlOwnAhead > 0) {
            OwnList ahead;
            uint32_t freed = 0;
            double from = mono_us();
            for (uint32_t i = 0; i < c.count; i++) {
                const GlDraw& d = c.draws[i];
                if (d.op != GlOp::Own || !g.bufs[d.src[0]].owned || made.count(d.src[0]))
                    continue;
                if (d.mode == fd::kGlOwnDrop) {
                    own_free(g, g.bufs[d.src[0]]);
                    freed++;
                    continue;
                }
                (d.mode ? g.after : ahead).push_back({d.src[0], d.sub[0]});
            }
            if (freed)
                say("own drop seq %u: %u in %.0f us", f.seq, freed, mono_us() - from);
            rows_copy(g, ahead, "ahead", f.seq);
        }
        for (uint32_t id : fresh) {
            Buf& b = g.bufs[id];
            bool copy = dirty && !made.count(id);
            if (!b.owned || copy)
                bind_once(g, id, b);
            if (b.owned && copy)
                own_copy(g, b);
            if (g.own_log && g.own_lines < kOwnLines && ++g.own_lines)
                say("own rebind seq %u id %u %s %s", f.seq, id, dirty ? "dirty" : "first",
                    b.owned && copy ? "copied" : made.count(id) ? "made" : "kept");
            if (sum) {
                g.sum.rebinds++;
                if (b.owned && (copy || made.count(id))) {
                    g.sum.copied++;
                    g.sum.bytes += (uint64_t)b.w * b.h * 4;
                    g.sum.ids[id]++;
                }
            }
        }
        if (sum)
            own_sum(g, f.seq);
    }
    Buf& t = g.bufs[c.target];
    double i_pre = issue ? mono_us() : 0;
    double at = 0;
    if (g.draw_time) {
        g.gl.Finish();
        at = mono_us();
    }
    target_kind(g, t.role == gp::Role::Group ? kToGroup : kToFrame);
    const GlDraw* const look = !fd::board::kStyleUi ? c.draws + c.count
                                                    : std::find_if(c.draws, c.draws + c.count, [](const GlDraw& d) {
                                                          return d.op == GlOp::Glass;
                                                      });
    const bool glass = look != c.draws + c.count;
    if (const uint32_t need = glass && fd::glass_of(*look).song < 1 ? gp::kLateGroundTwo : gp::kLateGroundOne;
        glass && (g.made & need) != need)
        bad("frame", f.type, (ssize_t)n);
    if (t.role == gp::Role::Target)
        g.last = c.target;
    g.gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
    g.gl.BindFramebuffer(GL_FRAMEBUFFER, t.fbo);
    g.gl.Viewport(0, 0, (GLsizei)t.w, (GLsizei)t.h);
    g.vw = (float)t.w;
    g.vh = (float)t.h;
    scissor(g, c.damage);
    g.gl.ClearColor((c.ground >> 16 & 0xFF) / 255.0f, (c.ground >> 8 & 0xFF) / 255.0f, (c.ground & 0xFF) / 255.0f, 0);
    if (!g.no_clear && !(c.flags & fd::kGlCmdNoClear))
        g.gl.Clear(GL_COLOR_BUFFER_BIT);
    double i_draws = issue ? mono_us() : 0;
    if (issue)
        g.issue_us.assign(c.count, 0.0f);
    for (uint32_t i = 0; i < c.count; i++) {
        const GlDraw& d = c.draws[i];
        if (glass)
            target_kind(g, d.op == GlOp::Glass     ? kToGlass
                           : d.bare == fd::kGlVeil ? kToVeil
                           : d.bare == fd::kGlAdd  ? kToAdd
                           : d.bare == fd::kGlPlate ? kToGroup
                           : d.bare                ? kToGround
                                                   : kToGroup);
        if constexpr (kBare) {
            const double from = issue ? mono_us() : 0;
            if (const int n = d.bare ? 0 : draw_shots(g, &d, (int)(c.count - i), c.damage)) {
#if FD_DEVCTL
                static bool said = false;
                if (!std::exchange(said, true))
                    say("two pictures drawn in one pass, first in frame %u, from %d draws", f.seq, n);
#endif
                draw_timed(g, i, at);
                if (issue)
                    g.issue_us[i] = (float)(mono_us() - from);
                i += (uint32_t)n - 1;
                continue;
            }
        }
        fd::GlRect r{std::max(d.clip.x0, c.damage.x0), std::max(d.clip.y0, c.damage.y0),
                     std::min(d.clip.x1, c.damage.x1), std::min(d.clip.y1, c.damage.y1)};
        if (r.x0 >= r.x1 || r.y0 >= r.y1)
            continue;
        double i_at = issue ? mono_us() : 0;
        scissor(g, r);
        if (glass && (d.op == GlOp::Glass || d.bare == fd::kGlLit))
            draw_glass(g, *look, d, r);
        else if (glass && d.bare == fd::kGlPlate)
            draw_plate(g, *look, d);
        else if (d.op == GlOp::Mix)
            draw_mix(g, d, r);
        else
            draw(g, d, r, gp::frame_cells(f));
        draw_timed(g, i, at);
        if (issue)
            g.issue_us[i] = (float)(mono_us() - i_at);
    }
    if (t.owned && !own_copy(g, t, t.own ? &c.damage : nullptr)) {
        say("own copy of group %u at frame %u failed, the helper ends", c.target, f.seq);
        _exit(6);
    }
    if (issue)
        issue_say(g, c, f.seq, i_own, i_pre, i_draws, mono_us());
    draw_times_say(g, c);
    double issued = g.frame_time ? mono_us() : 0;
    tail_say(g, f, n, recv, issued);
    if constexpr (!kNative) {
        queue(g, f.seq, c, recv, issued);
        if constexpr (kUp)
            upload(g, (const unsigned char*)&f + frame_head(f, n), &win().drawn, false);
        return;
    }
    int fence = gl_end(g, t);
    double end = g.frame_time ? mono_us() : 0;
    gp::Done d;
    d.seq = f.seq;
    uint32_t err = taken(g, g_draw_fails), after = std::exchange(g.after_err, 0u);
    d.err = frame_err(g, c, err ? err : after);
    if (fence < 0 && !d.err)
        d.err = gp::kErrFence;
    d.flags = fence >= 0 ? gp::kDoneFence : 0;
    bool sent = send_msg(&d, sizeof d, fence);
    if (fence >= 0)
        close(fence);
    if (!sent)
        _exit(4);
    frame_say(g, f.seq, recv, issued, end);
    if constexpr (fd::board::kGlOwnAhead > 0)
        own_after(g, f.seq);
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
    if (!gp::spans_ok(t, n - sizeof h, info_of) || undrawn_bytes(t, nullptr) > gp::kSpanCap)
        bad("span message", h.type, (ssize_t)n);
    g.msgs++;
    upload(g, t, nullptr, false);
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
#if FD_DEVCTL
    g_bulk_keep = getenv("FUNEOS_GL_FRAMETIME") ? kOwnRoom : kSayRoom;
#else
    g_bulk_keep = kSayRoom;
#endif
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
    if constexpr (kUp)
        pics_ready(g);
    gp::Hello h;
    h.caps = gp::kCapNeed | (kUp ? gp::kCapUnpic : 0);
    h.max_tex = g.max_tex > 0 ? (uint32_t)g.max_tex : 0;
    if (!send_msg(&h, sizeof h))
        _exit(4);
    alignas(8) static unsigned char buf[gp::kMsgMax];
    for (;;) {
        if constexpr (kWin || kBack)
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
        else if (type == gp::kMake && n == (ssize_t)sizeof(gp::Make))
            on_make(g, *(const gp::Make*)buf);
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
