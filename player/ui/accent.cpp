#include "accent.h"

#include <algorithm>
#include <cstring>

#include "roles.h"
#include "tokens.h"

namespace fd {

namespace {

constexpr int kStep = (int)(tok::accent_hueStep >> 16);

int g_hue = (int)(tok::accent_hueDefault >> 16);
bool g_off = kAccentOffDefault;

}

int hue_on_grid(int hue)
{
    int v = hue + kStep / 2;
    int n = (v >= 0 ? v / kStep : -((-v + kStep - 1) / kStep)) % kHueCount;
    return (n + kHueCount) % kHueCount * kStep;
}

uint32_t accent_for(int hue, Scheme s) { return palette(s).hues[hue_on_grid(hue) / kStep]; }

uint32_t accent(Scheme s) { return g_off ? palette(s).ink : accent_for(g_hue, s); }

int accent_hue() { return g_hue; }

void set_accent_hue(int hue) { g_hue = hue_on_grid(hue); }

bool accent_off() { return g_off; }

void set_accent_off(bool off) { g_off = off; }

void page_ground(Canvas& c, Rect r, Scheme s, int oy)
{
    if (c.bare() && s == ui_scheme())
        return;
    c.vgradient(r, palette(s).bg, accent(s), g_off ? 0 : alpha256(tok::pageSurface_alphaTop), 0, oy, kPortraitH + oy);
}

Pix page_ground_row(const Canvas& c, Scheme s, int y)
{
    uint32_t bg = palette(s).bg;
    if (c.keyed())
        return LiveF::pack(c.key_ground());
    int a = g_off ? 0 : alpha256(tok::pageSurface_alphaTop), span = std::max(1, kPortraitH);
    return LiveF::pack(blend_px(bg, accent(s), a - a * std::clamp(y, 0, span) / span));
}

uint32_t flat_ground(const Canvas& c, Scheme s) { return c.keyed() ? c.key_ground() : palette(s).bg; }

bool accent_bold(TextStyle& s)
{
    if (!g_off || s.weight == Weight::Bold)
        return false;
    s.weight = Weight::Bold;
    return true;
}

}
