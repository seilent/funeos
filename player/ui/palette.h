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

const Roles& roles(ColorScheme c);

}

}
