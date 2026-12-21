#pragma once
#include <cstdio>
#include <fcntl.h>
#include <unistd.h>

namespace fd {

static inline int sound_open(const char* sound_dir, unsigned card, const char* leaf, int flags)
{
    char path[192];
    snprintf(path, sizeof path, "%s/card%u/%s", sound_dir, card, leaf);
    return ::open(path, flags | O_CLOEXEC);
}

template <class Pred>
static inline int sound_card(Pred pred)
{
    constexpr unsigned kCards = 32;
    for (unsigned c = 0; c < kCards; c++)
        if (pred(c))
            return int(c);
    return -1;
}

static inline bool usb_playback_card(const char* sound_dir, unsigned card)
{
    int h = sound_open(sound_dir, card, "device/bInterfaceClass", O_RDONLY);
    if (h < 0)
        return false;
    ::close(h);
    char pcm[24];
    snprintf(pcm, sizeof pcm, "pcmC%uD0p", card);
    h = sound_open(sound_dir, card, pcm, O_RDONLY | O_DIRECTORY);
    if (h < 0)
        return false;
    ::close(h);
    return true;
}

static inline int usb_sound_card(const char* sound_dir)
{
    return sound_card([sound_dir](unsigned c) { return usb_playback_card(sound_dir, c); });
}

}
