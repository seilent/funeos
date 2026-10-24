#pragma once

namespace fd::board {

enum class VolumeLaw { Attenuation };
enum class Gadget { AndroidUsb, Configfs };
enum class UpdateKind { Ap80Iso, V1Ota };
enum class KeyMap { Nav, Icons };
enum class LedKind { Pattern, Pwm2 };

struct EqCost {
    double band, pcm, dsd[4], out[5], pipe[5], ldac, budget;
};

struct LedPwm {
    int red = 0, blue = 0;
    bool breathe = false;
};

}
