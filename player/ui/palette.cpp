#include "palette.h"

namespace fd {

namespace {

constexpr int token_index(const char* name)
{
    for (int i = 0; i < tok::kTokenCount; i++) {
        const char* a = tok::kTokens[i].name;
        int k = 0;
        while (a[k] && a[k] == name[k])
            k++;
        if (!a[k] && !name[k])
            return i;
    }
    return -1;
}

constexpr int kDarkHue = token_index("accent.h0"), kLightHue = token_index("accent.light.h0");
static_assert(kDarkHue >= 0 && kDarkHue + kHueCount <= tok::kTokenCount, "accent hue tokens");
static_assert(kLightHue >= 0 && kLightHue + kHueCount <= tok::kTokenCount, "light accent hue tokens");

constexpr Palette make(Scheme s)
{
    bool light = s == Scheme::Light;
    Palette p{};
    p.bg = light ? tok::light_bg : s == Scheme::Black ? tok::color_black : tok::color_bg;
    p.elevated = light ? tok::light_bgElevated : tok::color_bgElevated;
    p.tile = light ? tok::light_tile : tok::color_tile;
    p.tile_pressed = light ? tok::light_tilePressed : tok::color_tilePressed;
    p.border = light ? tok::light_border : tok::color_border;
    p.page_header = light ? tok::light_pageHeader : tok::color_pageHeader;
    p.pivot_inactive = light ? tok::light_pivotInactive : tok::color_pivotInactive;
    p.ink = light ? tok::light_ink : tok::color_ink;
    p.black = tok::color_black;
    p.accent_default = light ? tok::accent_light_default : tok::accent_default;
    p.accent_bright_default = light ? tok::accent_light_brightDefault : tok::accent_brightDefault;
    int first = light ? kLightHue : kDarkHue;
    for (int i = 0; i < kHueCount; i++)
        p.hues[i] = (uint32_t)tok::kTokens[first + i].num;
    return p;
}

constexpr Palette kDark = make(Scheme::Dark), kLight = make(Scheme::Light), kBlack = make(Scheme::Black);

const Palette* g_pal[3] = {&kDark, &kLight, &kBlack};
Scheme g_scheme = Scheme::Dark;
uint32_t g_gen = 0;

}

const Palette& palette(Scheme s) { return *g_pal[(int)s]; }

Scheme ui_scheme() { return g_scheme; }

Scheme dark_scheme() { return g_scheme == Scheme::Black ? Scheme::Black : Scheme::Dark; }

void set_ui_scheme(Scheme s)
{
    if (s == g_scheme)
        return;
    g_scheme = s;
    g_gen++;
}

uint32_t scheme_gen() { return g_gen; }

void set_test_palette(Scheme s, const Palette* p)
{
    g_pal[(int)s] = p ? p : s == Scheme::Light ? &kLight : s == Scheme::Black ? &kBlack : &kDark;
    g_gen++;
}

}
