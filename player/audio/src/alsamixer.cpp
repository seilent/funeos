#include "alsa.h"
#include "engine.h"
#include <algorithm>
#include <cstdio>
#include <tinyalsa/asoundlib.h>

namespace fa {

static_assert(fd::board::kVolumeLaw == fd::board::VolumeLaw::Attenuation || !fd::board::kPcmCleared,
              "the mixer writes raw = 255 - N");

namespace {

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

AlsaMixer::AlsaMixer(unsigned card) : card_(card) { open(); }

bool AlsaMixer::open()
{
    if (mixer_ || !fd::board::kPcmCleared)
        return mixer_ != nullptr;
    mixer_ = mixer_open(card_);
    if (!mixer_)
        return false;
    left_ = find_ctl(mixer_, fd::board::kCtlLeft, 0);
    right_ = find_ctl(mixer_, fd::board::kCtlRight, 0);
    mute_ = *fd::board::kCtlMute ? find_ctl(mixer_, fd::board::kCtlMute, fd::board::kNumidMute) : nullptr;
    port_ = find_ctl(mixer_, fd::board::kCtlPort, fd::board::kNumidPort);
    filter_ = find_ctl(mixer_, fd::board::kCtlFilter, fd::board::kNumidFilter);
    dop_ = *fd::board::kCtlDop ? find_ctl(mixer_, fd::board::kCtlDop, 0) : nullptr;
    dre_ = fd::board::kHasDre ? find_ctl(mixer_, fd::board::kCtlDre, 0) : nullptr;
    nos_ = *fd::board::kCtlNos ? find_ctl(mixer_, fd::board::kCtlNos, 0) : nullptr;
    fs_ = fd::board::kHasFullScale ? find_ctl(mixer_, fd::board::kCtlFullScale, 0) : nullptr;
    bool open_codec = *fd::board::kOpenCodecCtl && find_ctl(mixer_, fd::board::kOpenCodecCtl, 0);
    hard_mute_ = fd::board::kMuteByVolume && mute_ && open_codec;
    bool dre_needed = fd::board::kHasDre && (!*fd::board::kOpenCodecCtl || open_codec);
    if (fd::board::kMixerStrict && !(left_ && right_ && (mute_ || fd::board::kMuteByVolume) && port_ && filter_ &&
                                     (dop_ || !*fd::board::kCtlDop) && (dre_ || !dre_needed))) {
        fprintf(stderr, "funeos: mixer controls missing on %s\n", fd::board::kName);
        mixer_close(mixer_);
        mixer_ = nullptr;
    }
    return mixer_ != nullptr;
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
        bool hard = !hard_mute_ || mixer_ctl_set_value(mute_, 0, on ? 1 : 0) == 0;
        muted_ = on;
        return write_volume(on ? 0 : volume_) && hard;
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
