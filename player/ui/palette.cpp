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

constexpr bool gray(uint32_t c) { return (c & 0xFF) == (c >> 8 & 0xFF) && (c & 0xFF) == (c >> 16 & 0xFF); }
static_assert(gray(tok::color_bg) && gray(tok::color_black), "a known part's tone adds one gray of the page ground");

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

constexpr style::Roles make_roles(style::ColorScheme s, bool black, uint32_t key)
{
    using style::mix;
    bool teal = s == style::ColorScheme::Teal, gray = teal && !black;
    style::Roles r{};
    r.dark = gray ? tok::style_charcoal : tok::style_black;
    r.light = tok::style_white;
    r.text2 = gray ? tok::style_grey : mix(r.light, 60, r.dark);
    r.line = gray ? mix(r.text2, 24, r.dark) : mix(r.light, style::kDimMix, r.dark);
    r.track = r.line;
    r.key = key;
    r.rail = mix(r.key, style::kRailMix, r.dark);
    r.card = mix(r.key, 14, r.dark);
    r.toast = mix(r.key, style::kToastMix, r.dark);
    r.accent = teal ? tok::style_magenta : tok::style_white;
    r.on_accent = teal ? tok::style_white : tok::style_black;
    r.on_key = r.dark;
    r.toast_sub = r.text2;
    r.fill = teal ? r.key : mix(r.key, (int)((100 * (int64_t)tok::rail_fillMix + 32768) >> 16), tok::style_black);
    r.seek_fill = teal ? r.on_accent : r.key;
    r.fill_a = teal ? (int)((256 * (int64_t)tok::rail_fillA + 32768) >> 16) : 256;
    return r;
}

constexpr uint32_t scheme_key(style::ColorScheme s)
{
    return s == style::ColorScheme::Teal ? tok::style_teal : tok::style_red;
}

constexpr style::Roles kRoles[2][2] = {
    {make_roles(style::ColorScheme::Teal, false, scheme_key(style::ColorScheme::Teal)),
     make_roles(style::ColorScheme::Teal, true, scheme_key(style::ColorScheme::Teal))},
    {make_roles(style::ColorScheme::Red, false, scheme_key(style::ColorScheme::Red)),
     make_roles(style::ColorScheme::Red, true, scheme_key(style::ColorScheme::Red))}};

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

const style::Roles& style::roles(style::ColorScheme c, bool black) { return kRoles[(int)c][black]; }

style::Roles style::key_roles(style::ColorScheme c, bool black, uint32_t key) { return make_roles(c, black, key); }

uint32_t style::base_black() { return tok::style_black; }

uint32_t style::base_white() { return tok::style_white; }

uint32_t style::base_magenta() { return tok::style_magenta; }

}
