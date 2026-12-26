#include "style.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace fd::style {

namespace {

constexpr int kSide = 48, kBins = 24;
constexpr double kMinC = 0.05, kMinL = 0.25, kMaxL = 0.92, kShare = 0.02, kMinPick = 0.06, kLow = 0.66,
                 kHigh = 0.86, kStep = 0.01, kRatio = 3, kNear = 40, kRail = kRailMix / 100.0,
                 kFill = tok::rail_fillA / (double)kOne, kToast = kToastMix / 100.0, kGroove = 0.3,
                 kDim = kDimMix / 100.0, kRaFill = tok::rail_fillMix / (double)kOne;

struct Rgb {
    double r = 0, g = 0, b = 0;
};

enum class Fit : uint8_t { Rail, Ra, Black };

double lin(double c) { return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4); }

double gam(double c) { return c <= 0.0031308 ? 12.92 * c : 1.055 * std::pow(c, 1 / 2.4) - 0.055; }

const std::array<double, 256>& lin8()
{
    static const std::array<double, 256> t = [] {
        std::array<double, 256> a{};
        for (int i = 0; i < 256; i++)
            a[(size_t)i] = lin(i / 255.0);
        return a;
    }();
    return t;
}

KeyLab lab_lin(double r, double g, double b)
{
    double l = std::cbrt(0.4122214708 * r + 0.5363325363 * g + 0.0514459929 * b);
    double m = std::cbrt(0.2119034982 * r + 0.6806995451 * g + 0.1073969566 * b);
    double s = std::cbrt(0.0883024619 * r + 0.2817188376 * g + 0.6299787005 * b);
    return {0.2104542553 * l + 0.793617785 * m - 0.0040720468 * s,
            1.9779984951 * l - 2.428592205 * m + 0.4505937099 * s,
            0.0259040371 * l + 0.7827717662 * m - 0.808675766 * s};
}

KeyLab lab_of(const Rgb& c) { return lab_lin(lin(c.r), lin(c.g), lin(c.b)); }

Rgb rgb_of(const KeyLab& p)
{
    double l = p.l + 0.3963377774 * p.a + 0.2158037573 * p.b, m = p.l - 0.1055613458 * p.a - 0.0638541728 * p.b,
           s = p.l - 0.0894841775 * p.a - 1.291485548 * p.b;
    l = l * l * l;
    m = m * m * m;
    s = s * s * s;
    return {gam(4.0767416621 * l - 3.3077115913 * m + 0.2309699292 * s),
            gam(-1.2684380046 * l + 2.6097574011 * m - 0.3413193965 * s),
            gam(-0.0041960863 * l - 0.7034186147 * m + 1.707614701 * s)};
}

KeyLab lch(double l, double c, double h) { return {l, c * std::cos(h * M_PI / 180), c * std::sin(h * M_PI / 180)}; }

double hue(const KeyLab& p) { return std::fmod(std::atan2(p.b, p.a) * 180 / M_PI + 360, 360); }

double chroma(const KeyLab& p) { return std::hypot(p.a, p.b); }

bool in_gamut(const Rgb& c)
{
    auto in = [](double v) { return v >= -1e-6 && v <= 1 + 1e-6; };
    return in(c.r) && in(c.g) && in(c.b);
}

double round8(double c) { return std::floor(std::clamp(c, 0.0, 1.0) * 255 + 0.5); }

uint32_t hex(const Rgb& c)
{
    return (uint32_t)round8(c.r) << 16 | (uint32_t)round8(c.g) << 8 | (uint32_t)round8(c.b);
}

Rgb of_hex(uint32_t v) { return {(v >> 16 & 255) / 255.0, (v >> 8 & 255) / 255.0, (v & 255) / 255.0}; }

double lum(const Rgb& c) { return 0.2126 * lin(c.r) + 0.7152 * lin(c.g) + 0.0722 * lin(c.b); }

double contrast(const Rgb& x, const Rgb& y)
{
    double a = lum(x), b = lum(y);
    return (std::max(a, b) + 0.05) / (std::min(a, b) + 0.05);
}

bool low(const Rgb& f, const Rgb& b) { return contrast(f, b) < kRatio; }

Rgb mix_rgb(const Rgb& x, const Rgb& y, double p)
{
    return {x.r * p + y.r * (1 - p), x.g * p + y.g * (1 - p), x.b * p + y.b * (1 - p)};
}

Rgb mix8(const Rgb& x, const Rgb& y, double p)
{
    Rgb m = mix_rgb(x, y, p);
    return {round8(m.r) / 255, round8(m.g) / 255, round8(m.b) / 255};
}

double up(double l) { return std::floor((l + kStep) * 100 + 0.5) / 100; }

double down(double l) { return std::floor((l - kStep) * 100 + 0.5) / 100; }

Rgb at(double l, double c, double h)
{
    Rgb v = rgb_of(lch(l, c, h));
    if (in_gamut(v))
        return v;
    double lo = 0, hi = c;
    for (int i = 0; i < 32; i++) {
        double mid = (lo + hi) / 2;
        (in_gamut(rgb_of(lch(l, mid, h))) ? lo : hi) = mid;
    }
    return rgb_of(lch(l, lo, h));
}

bool short_of(Fit f, const Rgb& k)
{
    const Roles& g = roles(ColorScheme::Teal, false);
    Rgb ground = of_hex(g.dark), black = of_hex(base_black()), white = of_hex(base_white());
    if (f == Fit::Rail)
        return low(k, ground) || low(k, mix_rgb(k, ground, kRail)) || low(k, mix8(black, ground, kGroove));
    Rgb rail = mix8(k, black, kRail);
    return low(k, black) || low(k, rail) || low(k, mix8(white, black, kDim)) ||
           low(black, f == Fit::Ra ? mix8(k, black, kRaFill) : mix8(k, rail, kFill));
}

}

bool key_pick(const Image& img, KeyLab& out)
{
    if (img.w <= 0 || img.h <= 0)
        return false;
    struct Cand {
        KeyLab lab;
        double c;
        int bin;
    };
    std::vector<Cand> cand;
    cand.reserve((size_t)kSide * kSide);
    const std::array<double, 256>& t = lin8();
    for (int sy = 0; sy < kSide; sy++)
        for (int sx = 0; sx < kSide; sx++) {
            int x0 = sx * img.w / kSide, x1 = std::max(x0 + 1, (sx + 1) * img.w / kSide);
            int y0 = sy * img.h / kSide, y1 = std::max(y0 + 1, (sy + 1) * img.h / kSide);
            uint32_t sum[3] = {};
            for (int y = y0; y < y1; y++)
                for (int x = x0; x < x1; x++) {
                    uint32_t v = LiveF::unpack(img.at(x, y));
                    sum[0] += v >> 16 & 255;
                    sum[1] += v >> 8 & 255;
                    sum[2] += v & 255;
                }
            uint32_t n = (uint32_t)((x1 - x0) * (y1 - y0));
            KeyLab lab = lab_lin(t[(sum[0] + n / 2) / n], t[(sum[1] + n / 2) / n], t[(sum[2] + n / 2) / n]);
            double c = chroma(lab);
            if (c < kMinC || lab.l < kMinL || lab.l > kMaxL)
                continue;
            cand.push_back({lab, c, (int)std::floor(hue(lab) / (360.0 / kBins)) % kBins});
        }
    if ((double)cand.size() < kSide * kSide * kShare)
        return false;
    double sum[kBins] = {};
    int cnt[kBins] = {};
    for (const Cand& p : cand) {
        sum[p.bin] += p.c;
        cnt[p.bin]++;
    }
    auto win = [&sum](int k) { return sum[(k + kBins - 1) % kBins] + sum[k] + sum[(k + 1) % kBins]; };
    int best = 0;
    for (int k = 1; k < kBins; k++) {
        double s = win(k), b = win(best);
        if (s > b || (s == b && (sum[k] > sum[best] || (sum[k] == sum[best] && cnt[k] > cnt[best]))))
            best = k;
    }
    int top = best;
    for (int k : {(best + kBins - 1) % kBins, (best + 1) % kBins})
        if (sum[k] > sum[top] || (sum[k] == sum[top] && (cnt[k] > cnt[top] || (cnt[k] == cnt[top] && k < top))))
            top = k;
    double w = 0;
    KeyLab acc;
    for (const Cand& p : cand) {
        if (p.bin != top)
            continue;
        w += p.c;
        acc.l += p.c * p.lab.l;
        acc.a += p.c * p.lab.a;
        acc.b += p.c * p.lab.b;
    }
    KeyLab pick{acc.l / w, acc.a / w, acc.b / w};
    if (chroma(pick) < kMinPick)
        return false;
    out = pick;
    return true;
}

Roles key_fit(const KeyLab& p, ColorScheme s, bool black)
{
    bool teal = s == ColorScheme::Teal;
    const Roles& g = roles(ColorScheme::Teal, false);
    Fit f = !teal ? Fit::Ra : black ? Fit::Black : Fit::Rail;
    double c = chroma(p), h = hue(p), l = std::clamp(p.l, kLow, kHigh);
    while (short_of(f, at(l, c, h)) && l < 1)
        l = up(l);
    Rgb k = at(l, c, h), white = of_hex(g.light);
    double d = l;
    while (low(white, at(d, c, h)) && d > 0)
        d = down(d);
    uint32_t dark = hex(at(d, c, h));
    Roles r = key_roles(s, black, hex(k));
    r.seek_fill = dark;
    if (!teal)
        return r;
    double dh = std::abs(hue(lab_of(k)) - hue(lab_of(of_hex(base_magenta()))));
    bool near = std::min(dh, 360 - dh) <= kNear;
    r.accent = near ? g.light : g.accent;
    r.on_accent = near ? r.dark : g.light;
    r.seek_fill = near ? dark : r.on_accent;
    if (black)
        return r;
    Rgb ground = of_hex(r.dark);
    r.on_key = contrast(mix_rgb(k, mix_rgb(k, ground, kRail), kFill), ground) >= kRatio ? r.dark : g.light;
    r.toast_sub = contrast(of_hex(g.text2), mix8(k, ground, kToast)) >= kRatio ? g.text2 : g.light;
    r.track = mix(base_black(), (int)std::lround(kGroove * 100), r.dark);
    return r;
}

uint32_t key_mix(uint32_t from, uint32_t to, fx t)
{
    KeyLab a = lab_of(of_hex(from)), b = lab_of(of_hex(to));
    double p = t / (double)kOne;
    return hex(rgb_of({a.l + (b.l - a.l) * p, a.a + (b.a - a.a) * p, a.b + (b.b - a.b) * p}));
}

uint32_t key_hex(const KeyLab& p) { return hex(rgb_of(p)); }

double key_contrast(uint32_t a, uint32_t b) { return contrast(of_hex(a), of_hex(b)); }

uint32_t key_ink(uint32_t from, uint32_t to, fx t, uint32_t ground)
{
    if (t <= 0 || from == to)
        return from;
    double a = key_contrast(from, ground), b = key_contrast(to, ground);
    bool across = key_contrast(from, to) >= std::max(a, b);
    return !across ? key_mix(from, to, t) : a > b ? from : to;
}

}
