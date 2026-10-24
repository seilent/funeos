#pragma once

namespace fd::board {

enum class VolumeLaw { Attenuation };
enum class Gadget { AndroidUsb, Configfs };
enum class UpdateKind { Ap80Iso, V1Ota };
enum class KeyMap { Nav, Ap80, Icons };
enum class LedKind { Pattern, Pwm2 };

struct LedPwm {
    int red = 0, blue = 0;
    bool breathe = false;
};

}
