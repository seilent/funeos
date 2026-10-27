#pragma once
#include <cstddef>

namespace fd::board {

enum class VolumeLaw { Attenuation, Index };
enum class Gadget { AndroidUsb, Configfs };
enum class UpdateKind { Ap80Iso, V1Ota, A105Ab };
enum class KeyMap { Nav, Icons };
enum class JackKind { None, Switch, Extcon };
enum class Display { Fbdev, Drm };
enum class LedKind { Pattern, Pwm2 };

struct EqCost {
    double band, pcm, dsd[4], out[5], pipe[5], ldac, budget;
};

struct LedPwm {
    int red = 0, blue = 0;
    bool breathe = false;
};

struct CodecTable {
    const char* file;
    const char* port;
    size_t bytes;
};

}
