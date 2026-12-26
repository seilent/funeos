#pragma once
#include <cstdint>

#include "schemes.h"
#include "tokens.h"

namespace fd {

inline constexpr bool kAccentOffDefault = true;

enum class Scheme : uint8_t { Dark, Light, Black };

inline constexpr int kHueCount = (int)(tok::accent_hueCount >> 16);

struct Palette {
    uint32_t bg, elevated, tile, tile_pressed, border, page_header, pivot_inactive, ink, black;
    uint32_t accent_default, accent_bright_default;
    uint32_t hues[kHueCount];
};

const Palette& palette(Scheme s);
Scheme ui_scheme();
Scheme dark_scheme();
void set_ui_scheme(Scheme s);
uint32_t scheme_gen();
void set_test_palette(Scheme s, const Palette* p);

namespace style {

constexpr int kRailMix = 18, kToastMix = 28, kDimMix = 16;

constexpr uint32_t mix(uint32_t a, int p, uint32_t b)
{
    uint32_t c = 0;
    for (int sh = 0; sh < 24; sh += 8)
        c |= (uint32_t)(((int)(a >> sh & 255) * p + (int)(b >> sh & 255) * (100 - p) + 50) / 100) << sh;
    return c;
}

const Roles& roles(ColorScheme c, bool black);
Roles key_roles(ColorScheme c, bool black, uint32_t key);
uint32_t base_black();
uint32_t base_white();
uint32_t base_magenta();

}

}
