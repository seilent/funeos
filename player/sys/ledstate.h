#pragma once
#include <cstdint>
#include <string>

namespace fd {

enum class LedLevel : uint8_t { Off, Low, Mid, High };

struct LedState {
    LedLevel level = LedLevel::High;
    bool charging = false, playing = false, dsd = false, phone = false, usb_live = false;
    uint32_t rate = 0, phone_rate = 0, usb_rate = 0;
    std::string bt_codec;
};

constexpr int kLedLamp = 31;

int led_id(const LedState& s);

}
