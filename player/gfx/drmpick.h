#pragma once
#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <drm/drm.h>
#include <drm/drm_mode.h>
#include <fcntl.h>
#include <unistd.h>
#include <vector>

#include "../board/board.h"

namespace fd {

struct DrmPick {
    uint32_t conn = 0, crtc = 0, dpms = 0;
    drm_mode_modeinfo mode{};
};

#ifdef FD_BOARD_PBREC
constexpr bool kDrmDsiOnly = true;
#else
constexpr bool kDrmDsiOnly = false;
#endif

inline uint64_t drm_ptr(const void* p) { return (uint64_t)(uintptr_t)p; }

constexpr char kDrmHolderPid[] = "/tmp/funeos-fbmsg.pid";

inline bool drm_gone(const char* stat)
{
    char b[256] = "";
    FILE* f = fopen(stat, "r");
    if (!f)
        return true;
    size_t n = fread(b, 1, sizeof b - 1, f);
    fclose(f);
    b[n] = 0;
    const char* e = strrchr(b, ')');
    return !e || e[1] != ' ' || e[2] == 'Z';
}

inline long drm_holder()
{
    int pfd = open(kDrmHolderPid, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (pfd < 0)
        return 0;
    FILE* f = fdopen(pfd, "r");
    if (!f) {
        close(pfd);
        return 0;
    }
    long pid = 0;
    int got = fscanf(f, "%ld", &pid);
    fclose(f);
    if (got != 1 || pid <= 1)
        return 0;
    char path[64], comm[32] = "";
    snprintf(path, sizeof path, "/proc/%ld/comm", pid);
    FILE* c = fopen(path, "r");
    if (!c)
        return 0;
    if (!fgets(comm, sizeof comm, c))
        comm[0] = 0;
    fclose(c);
    comm[strcspn(comm, "\n")] = 0;
    return strcmp(comm, "funeos-fbmsg") ? 0 : pid;
}

inline void drm_holder_stop(bool wait = true)
{
    long pid = drm_holder();
    unlink(kDrmHolderPid);
    if (!pid)
        return;
    kill((pid_t)pid, SIGTERM);
    char path[64];
    snprintf(path, sizeof path, "/proc/%ld/stat", pid);
    for (int i = 0; wait && i < 20 && kill((pid_t)pid, 0) == 0 && !drm_gone(path); i++)
        usleep(50000);
}

template <class Io>
bool drm_pick(Io io, const char* who, DrmPick& p)
{
    drm_mode_card_res res{};
    if (io(DRM_IOCTL_MODE_GETRESOURCES, &res)) {
        fprintf(stderr, "%s: drm resources: %s\n", who, strerror(errno));
        return false;
    }
    std::vector<uint32_t> crtcs(res.count_crtcs), conns(res.count_connectors);
    drm_mode_card_res got{};
    got.count_crtcs = res.count_crtcs;
    got.crtc_id_ptr = drm_ptr(crtcs.data());
    got.count_connectors = res.count_connectors;
    got.connector_id_ptr = drm_ptr(conns.data());
    if (io(DRM_IOCTL_MODE_GETRESOURCES, &got)) {
        fprintf(stderr, "%s: drm resources: %s\n", who, strerror(errno));
        return false;
    }
    crtcs.resize(std::min<size_t>(crtcs.size(), got.count_crtcs));
    conns.resize(std::min<size_t>(conns.size(), got.count_connectors));
    std::vector<uint32_t> encs, props;
    uint32_t enc = 0;
    p = DrmPick{};
    for (uint32_t id : conns) {
        drm_mode_get_connector c{};
        c.connector_id = id;
        if (io(DRM_IOCTL_MODE_GETCONNECTOR, &c) || c.connection != 1 || !c.count_modes)
            continue;
        if (kDrmDsiOnly && c.connector_type != DRM_MODE_CONNECTOR_DSI)
            continue;
        std::vector<drm_mode_modeinfo> modes(c.count_modes);
        encs.assign(c.count_encoders, 0);
        props.assign(c.count_props, 0);
        std::vector<uint64_t> vals(c.count_props);
        drm_mode_get_connector full{};
        full.connector_id = id;
        full.count_modes = c.count_modes;
        full.modes_ptr = drm_ptr(modes.data());
        full.count_encoders = c.count_encoders;
        full.encoders_ptr = drm_ptr(encs.data());
        full.count_props = c.count_props;
        full.props_ptr = drm_ptr(props.data());
        full.prop_values_ptr = drm_ptr(vals.data());
        if (io(DRM_IOCTL_MODE_GETCONNECTOR, &full) || full.connection != 1 || !full.count_modes)
            continue;
        modes.resize(std::min<size_t>(modes.size(), full.count_modes));
        encs.resize(std::min<size_t>(encs.size(), full.count_encoders));
        props.resize(std::min<size_t>(props.size(), full.count_props));
        p.mode = modes[0];
        for (const drm_mode_modeinfo& m : modes)
            if (m.type & DRM_MODE_TYPE_PREFERRED) {
                p.mode = m;
                break;
            }
        p.conn = id;
        enc = full.encoder_id;
        break;
    }
    if (!p.conn) {
        fprintf(stderr, "%s: drm has no connected connector with a mode\n", who);
        return false;
    }
    if (p.mode.hdisplay != board::kOutputW || p.mode.vdisplay != board::kOutputH) {
        fprintf(stderr, "%s: drm mode %ux%u is not the %s layout\n", who, p.mode.hdisplay, p.mode.vdisplay,
                board::kName);
        return false;
    }
    if (enc)
        encs.insert(encs.begin(), enc);
    for (uint32_t e : encs) {
        drm_mode_get_encoder g{};
        g.encoder_id = e;
        if (io(DRM_IOCTL_MODE_GETENCODER, &g))
            continue;
        p.crtc = g.crtc_id;
        for (size_t i = 0; !p.crtc && i < crtcs.size() && i < 32; i++)
            if (g.possible_crtcs >> i & 1)
                p.crtc = crtcs[i];
        if (p.crtc)
            break;
    }
    if (!p.crtc) {
        fprintf(stderr, "%s: drm connector %u has no crtc\n", who, p.conn);
        return false;
    }
    for (uint32_t id : props) {
        drm_mode_get_property g{};
        g.prop_id = id;
        if (!io(DRM_IOCTL_MODE_GETPROPERTY, &g) && strncmp(g.name, "DPMS", sizeof g.name) == 0) {
            p.dpms = id;
            break;
        }
    }
    return true;
}

template <class Io>
bool drm_first_off(Io io, uint32_t crtc, const char* who)
{
    if constexpr (board::kDrmDisableFirst) {
        drm_mode_crtc off{};
        off.crtc_id = crtc;
        if (io(DRM_IOCTL_MODE_SETCRTC, &off)) {
            fprintf(stderr, "%s: drm crtc disable: %s\n", who, strerror(errno));
            return false;
        }
    }
    return true;
}

}
