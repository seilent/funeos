#include "accent.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <string_view>

#include "../lib/util.h"
#include "roles.h"
#include "tokens.h"

namespace fd {

namespace {

constexpr int kStep = (int)(tok::accent_hueStep >> 16);
constexpr int kHueDefault = (int)(tok::accent_hueDefault >> 16);

int g_hue = kHueDefault;
bool g_off = kAccentOffDefault;

}

void accent_read(const std::string& text, int& hue, bool& off)
{
    bool has_hue = false, has_off = false;
    hue = kHueDefault;
    off = kAccentOffDefault;
    size_t at = 0;
    while (at < text.size()) {
        size_t nl = text.find('\n', at);
        std::string_view line =
            std::string_view(text).substr(at, nl == std::string::npos ? std::string::npos : nl - at);
        at = nl == std::string::npos ? text.size() : nl + 1;
        size_t eq = line.find('=');
        if (eq == std::string::npos)
            continue;
        std::string k = trim(line.substr(0, eq)), v = trim(line.substr(eq + 1));
        char* end = nullptr;
        long n = v.empty() || v.size() > 9 ? 0 : strtol(v.c_str(), &end, 10);
        if (k == "accentOff" && (v == "on" || v == "off")) {
            off = v == "on";
            has_off = true;
        } else if (k == "accentHue" && end && !*end) {
            hue = hue_on_grid((int)n);
            has_hue = true;
        }
    }
    if (has_hue && !has_off)
        off = false;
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

uint32_t page_row(Scheme s, int y)
{
    uint32_t bg = palette(s).bg;
    int top = g_off ? 0 : alpha256(tok::pageSurface_alphaTop), span = std::max(1, kPortraitH);
    int a = top - top * std::clamp(y, 0, span) / span;
    return a ? LiveF::unpack(pack_row<LiveF>(blend_px(bg, accent(s), a), y)) : bg;
}

Pix page_ground_row(const Canvas& c, Scheme s, int y)
{
    return LiveF::pack(c.keyed() ? c.key_ground() : page_row(s, y));
}

uint32_t flat_ground(const Canvas& c, Scheme s) { return c.keyed() ? c.key_ground() : palette(s).bg; }

void page_fill(Canvas& c, Rect r)
{
    if constexpr (kPageParts)
        if (c.recording()) {
            c.ground(r, flat_ground(c, ui_scheme()));
            return;
        }
    c.fill(r, palette(ui_scheme()).bg);
}

bool accent_bold(TextStyle& s)
{
    if (!g_off || s.weight == Weight::Bold)
        return false;
    s.weight = Weight::Bold;
    return true;
}

}
