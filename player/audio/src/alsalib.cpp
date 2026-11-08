#include "alsalib.h"

#ifdef FD_ALSALIB
#include <algorithm>
#include <cerrno>

#include <alsa/asoundlib.h>

namespace fa {

namespace {

snd_pcm_t* P(void* p) { return static_cast<snd_pcm_t*>(p); }

int pcm_open(void** pcm, const char* name)
{
    snd_pcm_t* p = nullptr;
    int r = snd_pcm_open(&p, name, SND_PCM_STREAM_PLAYBACK, SND_PCM_NONBLOCK);
    *pcm = r == 0 ? p : nullptr;
    return r;
}

void pcm_close(void* pcm) { snd_pcm_close(P(pcm)); }

bool pcm_ioplug(void* pcm) { return snd_pcm_type(P(pcm)) == SND_PCM_TYPE_IOPLUG; }

int pcm_setup(void* pcm, bool s32, uint32_t channels, uint32_t* rate, uint32_t* period, uint32_t* periods)
{
    snd_pcm_t* p = P(pcm);
    snd_pcm_hw_params_t* hw;
    snd_pcm_hw_params_alloca(&hw);
    int r = snd_pcm_hw_params_any(p, hw);
    unsigned int rt = *rate, n = *periods;
    snd_pcm_uframes_t ps = *period;
    int dir = 0;
    if (r >= 0)
        r = snd_pcm_hw_params_set_access(p, hw, SND_PCM_ACCESS_RW_INTERLEAVED);
    if (r >= 0)
        r = snd_pcm_hw_params_set_format(p, hw, s32 ? SND_PCM_FORMAT_S32_LE : SND_PCM_FORMAT_S16_LE);
    if (r >= 0)
        r = snd_pcm_hw_params_set_channels(p, hw, channels);
    if (r >= 0)
        r = snd_pcm_hw_params_set_rate_near(p, hw, &rt, &dir);
    dir = 0;
    if (r >= 0)
        r = snd_pcm_hw_params_set_period_size_near(p, hw, &ps, &dir);
    dir = 0;
    if (r >= 0)
        r = snd_pcm_hw_params_set_periods_near(p, hw, &n, &dir);
    if (r >= 0)
        r = snd_pcm_hw_params(p, hw);
    if (r < 0)
        return r;
    snd_pcm_sw_params_t* sw;
    snd_pcm_sw_params_alloca(&sw);
    r = snd_pcm_sw_params_current(p, sw);
    if (r >= 0)
        r = snd_pcm_sw_params_set_tstamp_mode(p, sw, SND_PCM_TSTAMP_ENABLE);
    if (r >= 0)
        r = snd_pcm_sw_params_set_tstamp_type(p, sw, SND_PCM_TSTAMP_TYPE_MONOTONIC);
    if (r >= 0)
        r = snd_pcm_sw_params_set_start_threshold(p, sw, ps);
    if (r >= 0)
        r = snd_pcm_sw_params(p, sw);
    if (r < 0)
        return r;
    *rate = rt;
    *period = uint32_t(ps);
    *periods = n;
    return 0;
}

long pcm_writei(void* pcm, const void* data, uint32_t frames) { return snd_pcm_writei(P(pcm), data, frames); }

int pcm_wait(void* pcm, int ms) { return snd_pcm_wait(P(pcm), ms); }

int pcm_delay(void* pcm, long* frames)
{
    snd_pcm_sframes_t d = 0;
    int r = snd_pcm_delay(P(pcm), &d);
    *frames = d;
    return r;
}

int pcm_stamp(void* pcm, timespec* ts)
{
    snd_pcm_uframes_t avail = 0;
    snd_htimestamp_t t{};
    int r = snd_pcm_htimestamp(P(pcm), &avail, &t);
    ts->tv_sec = t.tv_sec;
    ts->tv_nsec = t.tv_nsec;
    return r;
}

int pcm_recover(void* pcm, int err) { return snd_pcm_recover(P(pcm), err, 1); }

int pcm_prepare(void* pcm) { return snd_pcm_prepare(P(pcm)); }

int pcm_drop(void* pcm) { return snd_pcm_drop(P(pcm)); }

int pcm_start(void* pcm) { return snd_pcm_start(P(pcm)); }

struct Ctl {
    snd_ctl_t* ctl = nullptr;
    snd_ctl_elem_id_t* vol = nullptr;
    snd_ctl_elem_id_t* sw = nullptr;
};

Ctl* C(void* c) { return static_cast<Ctl*>(c); }

int ctl_open(void** out, const char* name)
{
    Ctl* c = new Ctl;
    int r = snd_ctl_open(&c->ctl, name, SND_CTL_NONBLOCK);
    if (r < 0) {
        delete c;
        *out = nullptr;
        return r;
    }
    snd_ctl_elem_id_malloc(&c->vol);
    snd_ctl_elem_id_malloc(&c->sw);
    for (snd_ctl_elem_id_t* id : {c->vol, c->sw}) {
        snd_ctl_elem_id_set_interface(id, SND_CTL_ELEM_IFACE_MIXER);
        snd_ctl_elem_id_set_name(id, id == c->vol ? "Master Playback Volume" : "Master Playback Switch");
    }
    snd_ctl_subscribe_events(c->ctl, 1);
    *out = c;
    return 0;
}

void ctl_close(void* p)
{
    Ctl* c = C(p);
    snd_ctl_close(c->ctl);
    snd_ctl_elem_id_free(c->vol);
    snd_ctl_elem_id_free(c->sw);
    delete c;
}

bool ctl_ext(void* p) { return snd_ctl_type(C(p)->ctl) == SND_CTL_TYPE_EXT; }

int ctl_range(void* p, long* lo, long* hi)
{
    snd_ctl_elem_info_t* info;
    snd_ctl_elem_info_alloca(&info);
    snd_ctl_elem_info_set_id(info, C(p)->vol);
    int r = snd_ctl_elem_info(C(p)->ctl, info);
    if (r < 0)
        return r;
    *lo = snd_ctl_elem_info_get_min(info);
    *hi = snd_ctl_elem_info_get_max(info);
    return 0;
}

int ctl_get(void* p, long* value, bool* on)
{
    snd_ctl_elem_value_t* v;
    snd_ctl_elem_value_alloca(&v);
    snd_ctl_elem_value_set_id(v, C(p)->vol);
    int r = snd_ctl_elem_read(C(p)->ctl, v);
    if (r < 0)
        return r;
    *value = std::max(snd_ctl_elem_value_get_integer(v, 0), snd_ctl_elem_value_get_integer(v, 1));
    snd_ctl_elem_value_set_id(v, C(p)->sw);
    *on = snd_ctl_elem_read(C(p)->ctl, v) < 0 || snd_ctl_elem_value_get_boolean(v, 0);
    return 0;
}

int ctl_set(void* p, long value)
{
    snd_ctl_elem_value_t* v;
    snd_ctl_elem_value_alloca(&v);
    snd_ctl_elem_value_set_id(v, C(p)->vol);
    int r = snd_ctl_elem_read(C(p)->ctl, v);
    if (r < 0)
        return r;
    snd_ctl_elem_value_set_integer(v, 0, value);
    snd_ctl_elem_value_set_integer(v, 1, value);
    return snd_ctl_elem_write(C(p)->ctl, v) < 0 ? -1 : 0;
}

int ctl_fd(void* p)
{
    pollfd f{};
    return snd_ctl_poll_descriptors(C(p)->ctl, &f, 1) == 1 ? f.fd : -1;
}

int ctl_events(void* p)
{
    snd_ctl_event_t* e;
    snd_ctl_event_alloca(&e);
    int n = 0, r;
    while ((r = snd_ctl_read(C(p)->ctl, e)) > 0)
        n += snd_ctl_event_get_type(e) == SND_CTL_EVENT_ELEM;
    return r < 0 && r != -EAGAIN ? r : n;
}

}

const PcmOps kAlsaLibPcm = {pcm_open,   pcm_close,   pcm_ioplug,  pcm_setup, pcm_writei, pcm_wait,
                            pcm_delay,  pcm_stamp,   pcm_recover, pcm_prepare, pcm_drop, pcm_start};
const CtlOps kAlsaLibCtl = {ctl_open, ctl_close, ctl_ext, ctl_range, ctl_get, ctl_set, ctl_fd, ctl_events};

}
#endif
