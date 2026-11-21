#pragma once
#include <array>
#include <cstdint>
#include <string>

namespace fd {

enum class LedLevel : uint8_t { Off, Low, Mid, High };
enum class LedSlot : uint8_t { Idle, UpTo48k, UpTo192k, Higher, Dsd, Sbc, Aac, Ldac, Phone, Usb, Charging, Count };

constexpr int kLedSlots = (int)LedSlot::Count;
using LedMap = std::array<int8_t, kLedSlots>;
constexpr LedMap kLedDefaultMap{{-1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1}};
using LedLevels = std::array<LedLevel, kLedSlots>;
constexpr LedLevels kLedFullLevels{{LedLevel::High, LedLevel::High, LedLevel::High, LedLevel::High, LedLevel::High,
                                    LedLevel::High, LedLevel::High, LedLevel::High, LedLevel::High, LedLevel::High,
                                    LedLevel::High}};

struct LedState {
    LedLevel level = LedLevel::High;
    bool charging = false, playing = false, dsd = false, phone = false, usb_live = false;
    uint32_t rate = 0, phone_rate = 0, usb_rate = 0;
    std::string bt_codec;
    LedMap pick = kLedDefaultMap;
    LedLevels levels = kLedFullLevels;
    int8_t show = -1;
};

constexpr int kLedLamp = 31;
constexpr int kLedPulse = 6;

LedSlot led_slot(const LedState& s);
int led_color(LedSlot slot, int8_t pick);
bool led_dims(LedSlot slot, int8_t pick);
int led_id(const LedState& s);

}
