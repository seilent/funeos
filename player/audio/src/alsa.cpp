#include "alsa.h"
#include "engine.h"
#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <time.h>
#include <tinyalsa/asoundlib.h>

namespace fa {

static_assert(fd::board::kVolumeLaw == fd::board::VolumeLaw::Attenuation, "the mixer writes raw = 255 - N");

namespace {

uint32_t pick(uint32_t want, uint32_t lo, uint32_t hi)
{
    if (hi && want > hi)
        want = hi;
    if (want < lo)
        want = lo;
    return want;
}

uint32_t pow2_near(uint32_t v)
{
    uint32_t p = 1;
    while (p * 2 <= v)
        p *= 2;
    return (v - p > p * 2 - v) ? p * 2 : p;
}

struct mixer_ctl* find_ctl(struct mixer* m, const char* name, unsigned numid)
{
    struct mixer_ctl* c = mixer_get_ctl_by_name(m, name);
    if (!c && numid) {
        c = mixer_get_ctl(m, numid - 1);
        if (c && mixer_ctl_get_id(c) != numid - 1)
            c = nullptr;
    }
    return c;
}

}

void AlsaSink::set_error(const char* e)
{
    snprintf(error_, sizeof error_, "%s", e ? e : "");
}

bool AlsaSink::open(const PcmFormat& in, SinkInfo& info)
{
    close();
    error_[0] = 0;
    if (!fd::board::kPcmCleared) {
        set_error("no pcm on this board before its silent checks");
        return false;
    }
    struct pcm_params* pp = pcm_params_get(card_, device_, PCM_OUT);
    uint32_t pmin = 0, pmax = 0, cmin = 2, cmax = 0, chmin = 1, chmax = 2;
    if (pp) {
        pmin = pcm_params_get_min(pp, PCM_PARAM_PERIOD_SIZE);
        pmax = pcm_params_get_max(pp, PCM_PARAM_PERIOD_SIZE);
        cmin = pcm_params_get_min(pp, PCM_PARAM_PERIODS);
        cmax = pcm_params_get_max(pp, PCM_PARAM_PERIODS);
        chmin = pcm_params_get_min(pp, PCM_PARAM_CHANNELS);
        chmax = pcm_params_get_max(pp, PCM_PARAM_CHANNELS);
    }
    uint32_t channels = in.channels;
    if (channels < std::max(chmin, 2u))
        channels = 2;
    if (chmax && channels > chmax) {
        if (pp)
            pcm_params_free(pp);
        set_error("channels not supported");
        return false;
    }
    const enum pcm_format pcm_formats[] = {PCM_FORMAT_S16_LE, PCM_FORMAT_S24_LE, PCM_FORMAT_S32_LE};
    OutFormat cands[3];
    int ncand = out_candidates(in, cands);
    uint32_t period = pick(pow2_near(std::max(256u, in.rate / 43)), pmin, pmax);
    uint32_t count = pick(4, cmin, cmax);
    for (int i = 0; i < ncand && !pcm_; i++) {
        enum pcm_format pf = pcm_formats[int(cands[i])];
        if (pp && !pcm_params_format_test(pp, pf))
            continue;
        struct pcm_config cfg{};
        cfg.channels = channels;
        cfg.rate = in.rate;
        cfg.period_size = period;
        cfg.period_count = count;
        cfg.format = pf;
        struct pcm* p = pcm_open(card_, device_, PCM_OUT | PCM_MONOTONIC | PCM_NORESTART, &cfg);
        if (p && pcm_is_ready(p)) {
            if (pcm_get_rate(p) != in.rate) {
                set_error("rate refined away");
                pcm_close(p);
                continue;
            }
            pcm_ = p;
            info_.format = cands[i];
            info_.channels = channels;
            info_.period = pcm_get_config(p)->period_size;
            info_.buffer = pcm_get_buffer_size(p);
        } else {
            set_error(p ? pcm_get_error(p) : "pcm_open failed");
            if (p)
                pcm_close(p);
        }
    }
    if (pp)
        pcm_params_free(pp);
    if (!pcm_)
        return false;
    rate_ = in.rate;
    info = info_;
    return true;
}

bool AlsaSink::prepare()
{
    return pcm_ && pcm_prepare(pcm_) == 0;
}

int AlsaSink::write(const void* data, uint32_t frames)
{
    if (!pcm_)
        return -1;
    for (int attempt = 0; attempt < 3; attempt++) {
        int r = pcm_writei(pcm_, data, frames);
        if (r >= 0)
            return r;
        if (errno == EPIPE || errno == ESTRPIPE) {
            xruns_++;
            pcm_prepare(pcm_);
            continue;
        }
        set_error(pcm_get_error(pcm_));
        return -1;
    }
    return -1;
}

bool AlsaSink::position(uint32_t& delay, timespec& ts)
{
    if (!pcm_)
        return false;
    unsigned int avail = 0;
    if (pcm_get_htimestamp(pcm_, &avail, &ts) != 0)
        return false;
    delay = avail >= info_.buffer ? 0 : info_.buffer - avail;
    return true;
}

void AlsaSink::flush()
{
    if (!pcm_)
        return;
    pcm_stop(pcm_);
    pcm_prepare(pcm_);
}

void AlsaSink::drain()
{
    if (!pcm_)
        return;
    uint32_t delay = 0;
    timespec ts{};
    if (position(delay, ts) && delay > 0)
        pcm_start(pcm_);
    long period_us = long(1000000.0 * info_.period / rate_);
    long limit_us = long(2000000.0 * info_.buffer / rate_) + 200000;
    for (long waited = 0; waited < limit_us; waited += period_us / 2 + 1) {
        if (!position(delay, ts) || delay == 0)
            break;
        timespec s{0, (period_us / 2 + 1) * 1000};
        nanosleep(&s, nullptr);
    }
    pcm_stop(pcm_);
}

void AlsaSink::close()
{
    if (pcm_) {
        pcm_close(pcm_);
        pcm_ = nullptr;
    }
}

std::string AlsaSink::params() const
{
    if (!fd::board::kPcmCleared)
        return "no pcm on this board before its silent checks";
    struct pcm_params* pp = pcm_params_get(card_, device_, PCM_OUT);
    if (!pp)
        return "pcm_params_get failed";
    char buf[4096];
    pcm_params_to_string(pp, buf, sizeof buf);
    pcm_params_free(pp);
    return buf;
}

AlsaMixer::AlsaMixer(unsigned card)
{
    if (!fd::board::kPcmCleared)
        return;
    mixer_ = mixer_open(card);
    if (!mixer_)
        return;
    left_ = find_ctl(mixer_, fd::board::kCtlLeft, 0);
    right_ = find_ctl(mixer_, fd::board::kCtlRight, 0);
    mute_ = *fd::board::kCtlMute ? find_ctl(mixer_, fd::board::kCtlMute, fd::board::kNumidMute) : nullptr;
    port_ = find_ctl(mixer_, fd::board::kCtlPort, fd::board::kNumidPort);
    filter_ = find_ctl(mixer_, fd::board::kCtlFilter, fd::board::kNumidFilter);
    dop_ = *fd::board::kCtlDop ? find_ctl(mixer_, fd::board::kCtlDop, 0) : nullptr;
    dre_ = fd::board::kHasDre ? find_ctl(mixer_, fd::board::kCtlDre, 0) : nullptr;
    nos_ = *fd::board::kCtlNos ? find_ctl(mixer_, fd::board::kCtlNos, 0) : nullptr;
    fs_ = fd::board::kHasFullScale ? find_ctl(mixer_, fd::board::kCtlFullScale, 0) : nullptr;
    if (fd::board::kMixerStrict && !(left_ && right_ && (mute_ || fd::board::kMuteByVolume) && port_ && filter_ &&
                                     (dop_ || !*fd::board::kCtlDop) && (dre_ || !fd::board::kHasDre))) {
        fprintf(stderr, "funeos: mixer controls missing on %s\n", fd::board::kName);
        mixer_close(mixer_);
        mixer_ = nullptr;
    }
}

AlsaMixer::~AlsaMixer()
{
    if (mixer_)
        mixer_close(mixer_);
}

bool AlsaMixer::get_volume(int& left, int& right)
{
    if (!fd::board::kMixerReadback || !left_ || !right_)
        return false;
    int l = mixer_ctl_get_value(left_, 0);
    int r = mixer_ctl_get_value(right_, 0);
    if (l < 0 || r < 0)
        return false;
    left = kMaxVolume - l;
    right = kMaxVolume - r;
    return true;
}

bool AlsaMixer::set_volume(int value)
{
    if (!fd::board::kPcmCleared || !left_ || !right_)
        return false;
    volume_ = value;
    if (fd::board::kMuteByVolume && muted_)
        return true;
    return write_volume(value);
}

bool AlsaMixer::write_volume(int value)
{
    int raw = kMaxVolume - std::clamp(value, 0, kMaxVolume);
    int l = 0, r = 0;
    balance_raw(raw, balance_, l, r);
    bool a = mixer_ctl_set_value(left_, 0, l) == 0;
    bool b = mixer_ctl_set_value(right_, 0, r) == 0;
    return a && b;
}

bool AlsaMixer::get_mute(bool& on)
{
    if (!fd::board::kMixerReadback || !mute_)
        return false;
    int v = mixer_ctl_get_value(mute_, 0);
    on = v > 0;
    return v >= 0;
}

bool AlsaMixer::set_mute(bool on)
{
    if (!fd::board::kPcmCleared)
        return false;
    if (fd::board::kMuteByVolume) {
        if (!left_ || !right_)
            return false;
        muted_ = on;
        return write_volume(on ? 0 : volume_);
    }
    return mute_ && mixer_ctl_set_value(mute_, 0, on ? 1 : 0) == 0;
}

bool AlsaMixer::set_port(int value)
{
    if (!fd::board::kPcmCleared)
        return false;
    return port_ && mixer_ctl_set_value(port_, 0, value) == 0;
}

bool AlsaMixer::set_filter(int value)
{
    if (!fd::board::kPcmCleared)
        return false;
    return filter_ && mixer_ctl_set_value(filter_, 0, value) == 0;
}

bool AlsaMixer::set_dop(bool on)
{
    if (!fd::board::kPcmCleared)
        return false;
    if (!*fd::board::kCtlDop)
        return true;
    return dop_ && mixer_ctl_set_value(dop_, 0, on ? 1 : 0) == 0;
}

bool AlsaMixer::set_dre(bool on)
{
    if (!fd::board::kPcmCleared)
        return false;
    return dre_ && mixer_ctl_set_value(dre_, 0, on ? 1 : 0) == 0;
}

bool AlsaMixer::set_nos(bool on)
{
    if (!fd::board::kPcmCleared)
        return false;
    return nos_ && mixer_ctl_set_value(nos_, 0, on ? 1 : 0) == 0;
}

bool AlsaMixer::set_full_scale(int value)
{
    if (!fd::board::kPcmCleared)
        return false;
    return fs_ && mixer_ctl_set_value(fs_, 0, value) == 0;
}

}
