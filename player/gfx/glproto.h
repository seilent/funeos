#pragma once
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <drm/drm_fourcc.h>

#include "glcmd.h"

namespace fd::glproto {

constexpr uint32_t kProto = 1;

constexpr uint32_t kCapFence = 1;
constexpr uint32_t kCapSurfaceless = 2;
constexpr uint32_t kCapNeed = kCapSurfaceless;

enum class Role : uint32_t { Target = 1, Layer = 2 };

enum Type : uint32_t {
    kHello = 1,
    kImport = 2,
    kImported = 3,
    kForget = 4,
    kForgotten = 5,
    kFrame = 6,
    kDone = 7,
    kQuit = 8,
};

enum Err : uint32_t {
    kErrNone = 0,
    kErrSetup = 1,
    kErrGalcore = 2,
    kErrLibs = 3,
    kErrEgl = 4,
    kErrGl = 5,
    kErrWarm = 6,
    kErrFence = 7,
};

constexpr uint32_t kDoneFence = 1;

constexpr size_t kWhy = 64;

struct Hello {
    uint32_t type = kHello;
    uint32_t proto = kProto;
    uint32_t caps = 0;
    uint32_t err = 0;
    char why[kWhy] = {};
};

struct Import {
    uint32_t type = kImport;
    uint32_t id = 0;
    uint32_t w = 0, h = 0, pitch = 0, fourcc = 0;
    Role role = Role::Layer;
};

struct Ack {
    uint32_t type = 0;
    uint32_t id = 0;
    uint32_t ok = 0;
};

struct Forget {
    uint32_t type = kForget;
    uint32_t id = 0;
};

struct Frame {
    uint32_t type = kFrame;
    uint32_t seq = 0;
    GlFrameCmd cmd;
};

struct Done {
    uint32_t type = kDone;
    uint32_t seq = 0;
    uint32_t flags = 0;
    uint32_t err = 0;
};

struct Quit {
    uint32_t type = kQuit;
};

inline uint32_t egl_fourcc(Role role, uint32_t fourcc)
{
    return role == Role::Target && fourcc == DRM_FORMAT_XRGB8888 ? DRM_FORMAT_ARGB8888 : fourcc;
}

constexpr size_t kFrameHead = offsetof(Frame, cmd) + offsetof(GlFrameCmd, draws);
constexpr size_t kMsgMax = sizeof(Frame);

inline size_t frame_bytes(uint32_t count) { return kFrameHead + count * sizeof(GlDraw); }

template <class RoleOf>
bool frame_ok(const Frame& f, size_t bytes, RoleOf role_of)
{
    const GlFrameCmd& c = f.cmd;
    if (c.count > kGlMaxDraws || bytes != frame_bytes(c.count) || role_of(c.target) != Role::Target)
        return false;
    for (uint32_t i = 0; i < c.count; i++) {
        const GlDraw& d = c.draws[i];
        if ((d.op != GlOp::Fill && d.op != GlOp::Quad) || d.alpha > kGlAlphaOne ||
            (d.filter != GlFilter::Nearest && d.filter != GlFilter::Linear))
            return false;
        if (d.op == GlOp::Quad && role_of(d.src) != Role::Layer)
            return false;
        for (float v : d.m)
            if (!std::isfinite(v))
                return false;
    }
    return true;
}

static_assert(kProto == 1 && sizeof(GlDraw) == 88 && sizeof(Hello) == 16 + kWhy && sizeof(Import) == 28 &&
                  sizeof(Ack) == 12 && sizeof(Forget) == 8 && sizeof(Done) == 16 && sizeof(Quit) == 4 &&
                  kFrameHead == 24,
              "the proto 1 wire layout: a layout change needs a kProto bump");

}
