#include "saver.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <tuple>
#include <utility>

#include "../core/log.h"
#include "../core/prof.h"
#include "../lib/util.h"
#include "nowplaying.h"
#include "roles.h"
#include "size.h"

namespace fd {

namespace {

constexpr int64_t kR = 46341;
constexpr int64_t kRoot2 = 92682;
constexpr int64_t kNever = INT64_MAX / 4;
constexpr int64_t kRefW = 272, kRefH = 480;

int to64(fx u) { return (to_px(u) + 512) >> 10; }
constexpr int ms(fx t) { return t >> kFxBits; }
int rnd(int64_t v) { return (int)((v + 32768) >> 16); }

using S = Saver::Src;
constexpr Weight kSemi = Weight::SemiLight, kReg = Weight::Regular, kBold = Weight::Bold;

#define FD_LANE(sc, id, ang, s1, s2, w1, w2, size, rep, look)                                                       \
    Saver::Spec                                                                                                      \
    {                                                                                                                \
        Saver::sc, ang, S::s1, S::s2, w1, w2, size, tok::motion_saver##id##Speed, tok::motion_saver##id##In,        \
            tok::saver##id##Across, tok::motion_saver##id##Whoosh, rep, Saver::Look::look                             \
    }

#define FD_LANX(sc, id, ang, s1, s2, w1, w2, size, rep, look, ...)                                                  \
    Saver::Spec                                                                                                      \
    {                                                                                                                \
        Saver::sc, ang, S::s1, S::s2, w1, w2, size, tok::motion_saver##id##Speed, tok::motion_saver##id##In,        \
            tok::saver##id##Across, tok::motion_saver##id##Whoosh, rep, Saver::Look::look, __VA_ARGS__                \
    }

fx length(int scene)
{
    switch (scene) {
    case Saver::A:
        return tok::motion_saverALength;
    case Saver::B:
        return tok::motion_saverBLength;
    case Saver::D:
        return tok::motion_saverDLength;
    case Saver::E:
        return tok::motion_saverELength;
    case Saver::F:
        return tok::motion_saverFLength;
    case Saver::H:
        return tok::motion_saverHLength;
    case Saver::S1:
        return tok::motion_saverSLength;
    case Saver::K:
        return tok::motion_saverKLength;
    case Saver::P:
        return tok::motion_saverPLength;
    case Saver::R:
        return tok::motion_saverRLength;
    case Saver::J:
        return tok::motion_saverJLength;
    case Saver::L:
        return tok::motion_saverLLength;
    case Saver::M:
        return tok::motion_saverMLength;
    case Saver::N:
        return tok::motion_saverNLength;
    case Saver::Q:
        return tok::motion_saverQLength;
    default:
        return 0;
    }
}

bool turned(int angle) { return angle == 45 || angle == -45; }

void dir_of(int angle, int64_t& dx, int64_t& dy)
{
    dx = angle == 90 ? 0 : angle ? kR : kOne;
    dy = angle == 90 ? -kOne : angle > 0 ? kR : angle < 0 ? -kR : 0;
}

int64_t step_len(int angle) { return turned(angle) ? kRoot2 : kOne; }

int along64(int angle, int u, int v)
{
    if (!turned(angle))
        return u * 64;
    int sy = angle > 0 ? 1 : -1, ex = rnd((int64_t)(u - sy * v) * kR), ey = rnd((int64_t)(sy * u + v) * kR);
    return (int)(((int64_t)(ex + sy * ey) * kR * 64 + kHalf) >> kFxBits);
}

int fdiv(int a, int b) { return a >= 0 ? a / b : -((-a + b - 1) / b); }

int wrap(int a, int b) { return (a % b + b) % b; }

int64_t uniform(std::mt19937& rng, fx lo, fx hi)
{
    return std::uniform_int_distribution<int64_t>(ms(lo), ms(hi))(rng);
}

int64_t triangular(std::mt19937& rng, fx lo, fx mode, fx hi)
{
    double a = ms(lo), c = ms(mode), b = ms(hi);
    if (b <= a)
        return ms(lo);
    double u = (double)std::uniform_int_distribution<int64_t>(0, (1 << 30) - 1)(rng) / (double)(1 << 30);
    double f = (c - a) / (b - a);
    double x = u < f ? a + std::sqrt(u * (b - a) * (c - a)) : b - std::sqrt((1 - u) * (b - a) * (b - c));
    return (int64_t)std::lround(x);
}

enum Kind { kP1, kP2, kP3, kP3Tile };

bool blank_cp(uint32_t c) { return c == ' ' || c == '\t' || c == 0x3000; }

bool mark_cp(uint32_t c)
{
    return (c >= 0x300 && c <= 0x36F) || (c >= 0x1AB0 && c <= 0x1AFF) || (c >= 0x1DC0 && c <= 0x1DFF) ||
           (c >= 0x20D0 && c <= 0x20FF) || (c >= 0xFE00 && c <= 0xFE0F) || (c >= 0xFE20 && c <= 0xFE2F) ||
           c == 0x200D || c == 0x3099 || c == 0x309A || (c >= 0xE0100 && c <= 0xE01EF);
}

bool letter_cp(uint32_t c)
{
    bool latin1 = c >= 0xA1 && c <= 0xBF && c != 0xAA && c != 0xB5 && c != 0xBA && c != 0xB9 && c != 0xB2 &&
                  c != 0xB3 && c != 0xBC && c != 0xBD && c != 0xBE;
    return c && !blank_cp(c) && !mark_cp(c) && !(c >= 0x21 && c <= 0x2F) && !(c >= 0x3A && c <= 0x40) &&
           !(c >= 0x5B && c <= 0x60) && !(c >= 0x7B && c <= 0x7E) && !latin1 && c != 0xD7 && c != 0xF7 &&
           !(c >= 0x2000 && c <= 0x206F) && !(c >= 0x3000 && c <= 0x303F) && c != 0x30FB &&
           !(c >= 0xFE10 && c <= 0xFE19) && !(c >= 0xFE30 && c <= 0xFE6F) && !(c >= 0xFF01 && c <= 0xFF0F) &&
           !(c >= 0xFF1A && c <= 0xFF20) && !(c >= 0xFF3B && c <= 0xFF40) && !(c >= 0xFF5B && c <= 0xFF65);
}

uint32_t cp_at(const std::string& s, uint32_t b)
{
    if (b >= s.size())
        return 0;
    const char* p = s.data() + b;
    return utf8_next(p, s.data() + s.size());
}

bool phrase_cp(uint32_t c)
{
    return c == ',' || c == ';' || c == 0x3001 || c == 0x3002 || c == 0xFF0C || c == 0xFF01 || c == 0xFF1F;
}

bool lead_cp(uint32_t c)
{
    return blank_cp(c) || c == 0xA0 || (c >= 0x21 && c <= 0x2F) || (c >= 0x3A && c <= 0x40) ||
           (c >= 0x5B && c <= 0x60) || (c >= 0x7B && c <= 0x7E) || (c >= 0x2018 && c <= 0x201F) ||
           (c >= 0x3008 && c <= 0x3011) || c == 0xFF08 || c == 0xFF09 || c == 0x266A;
}

uint32_t cluster_end(const std::string& s, uint32_t b)
{
    const char *p = s.data() + b, *e = s.data() + s.size();
    if (p >= e)
        return (uint32_t)s.size();
    uint32_t c = utf8_next(p, e);
    if (c >= 0x1F1E6 && c <= 0x1F1FF && p < e) {
        const char* q = p;
        uint32_t d = utf8_next(q, e);
        if (d >= 0x1F1E6 && d <= 0x1F1FF)
            p = q;
    }
    bool zwj = false;
    while (p < e) {
        const char* q = p;
        uint32_t d = utf8_next(q, e);
        if (!zwj && !mark_cp(d) && !(d >= 0x1F3FB && d <= 0x1F3FF))
            break;
        zwj = d == 0x200D;
        p = q;
    }
    return (uint32_t)(p - s.data());
}

std::string first_char(const std::string& s) { return s.substr(0, cluster_end(s, 0)); }

constexpr int kOpenerMin = 4;

int clusters(const std::string& s, uint32_t b, uint32_t e)
{
    int n = 0;
    for (; b < e && b < s.size(); b = cluster_end(s, b))
        n += !blank_cp(cp_at(s, b));
    return n;
}

std::string_view stripped(std::string_view v)
{
    size_t a = 0, b = v.size();
    while (a < b && (unsigned char)v[a] <= ' ')
        a++;
    while (b > a && (unsigned char)v[b - 1] <= ' ')
        b--;
    return v.substr(a, b - a);
}

bool stop_cp(uint32_t c)
{
    return c == ',' || c == '.' || c == ';' || c == ':' || c == '?' || c == '!' || c == '"' || c == '\'' ||
           c == 0xAB || c == 0xBB || (c >= 0x2018 && c <= 0x201F) || c == 0x2026;
}

bool cjk_stop(uint32_t c)
{
    return c == 0x3001 || c == 0x3002 || (c >= 0x300C && c <= 0x300F) || c == 0xFF01 || c == 0xFF0C || c == 0xFF0E ||
           c == 0xFF1A || c == 0xFF1B || c == 0xFF1F;
}

std::string plain(std::string_view v)
{
    struct Cp {
        uint32_t c;
        size_t b, e;
    };
    std::vector<Cp> cps;
    for (const char *p = v.data(), *e = v.data() + v.size(); p < e;) {
        size_t b = (size_t)(p - v.data());
        uint32_t c = utf8_next(p, e);
        cps.push_back({c, b, (size_t)(p - v.data())});
    }
    auto edge = [&](size_t i) { return i >= cps.size() || blank_cp(cps[i].c) || cps[i].c == 0xA0 || cjk_cp(cps[i].c); };
    std::string out;
    for (size_t i = 0; i < cps.size(); i++) {
        uint32_t c = cps[i].c;
        if (cjk_stop(c))
            continue;
        if (stop_cp(c)) {
            size_t a = i, z = i;
            while (a > 0 && stop_cp(cps[a - 1].c))
                a--;
            while (z + 1 < cps.size() && stop_cp(cps[z + 1].c))
                z++;
            if (a == 0 || edge(a - 1) || edge(z + 1))
                continue;
        }
        if (c == ' ' && (out.empty() || out.back() == ' '))
            continue;
        out.append(v.data() + cps[i].b, cps[i].e - cps[i].b);
    }
    while (!out.empty() && out.back() == ' ')
        out.pop_back();
    return out;
}

bool bare(std::string_view v)
{
    std::string_view t = stripped(v);
    return t.empty() || (t.size() >= 2 && t.front() == '[' && t.find(']') == t.size() - 1);
}

bool rtl(std::string_view s)
{
    Dir d = Dir::Auto;
    bidi_first_strong(s, d);
    return d == Dir::Rtl;
}

bool kana(std::string_view s)
{
    for (const char *p = s.data(), *e = p + s.size(); p < e;) {
        uint32_t c = utf8_next(p, e);
        if ((c >= 0x3041 && c <= 0x309F) || (c >= 0x30A1 && c <= 0x30FF) || (c >= 0x31F0 && c <= 0x31FF) ||
            (c >= 0xFF66 && c <= 0xFF9F))
            return true;
    }
    return false;
}

std::string bounded(std::string_view v, bool head)
{
    if (v.size() <= kBidiParaMax)
        return std::string(v);
    size_t b = head ? kBidiParaMax : v.size() - kBidiParaMax;
    if (head) {
        while (b > 0 && ((unsigned char)v[b] & 0xC0) == 0x80)
            b--;
        return std::string(v.substr(0, b));
    }
    while (b < v.size() && ((unsigned char)v[b] & 0xC0) == 0x80)
        b++;
    return std::string(v.substr(b));
}

bool saver_cjk(const Saver::Spec& sp) { return sp.src != Saver::Src::First && !sp.top; }

TextStyle part_style(const Saver::Spec& sp, int part, bool cjk)
{
    TextStyle st = Role{sp.size, sp.w, Case::Upper, kOne, tok::tracking}.style();
    st.weight = part ? sp.w2 : sp.w;
    st.saver = cjk && saver_cjk(sp);
    return st;
}

double px_of(fx u) { return to_px(u) / 65536.0; }

struct Axes {
    double dx = 1, dy = 0, nx = 0, ny = 1, ox = 0, oy = 0;
    double u(double x, double y) const { return (x - ox) * dx + (y - oy) * dy; }
    double v(double x, double y) const { return (x - ox) * nx + (y - oy) * ny; }
};

Axes axes_of(int angle, int64_t ox, int64_t oy)
{
    int64_t dx, dy;
    dir_of(angle, dx, dy);
    Axes a;
    a.dx = dx / 65536.0;
    a.dy = dy / 65536.0;
    a.nx = -a.dy;
    a.ny = a.dx;
    a.ox = ox / 65536.0;
    a.oy = oy / 65536.0;
    return a;
}

using Poly = std::vector<std::pair<double, double>>;

constexpr int kMvBands = tok::mvBands >> kFxBits;
constexpr uint32_t kMvInk = kWhite;
constexpr uint32_t kMvWhite = tok::color_mvWhite;
constexpr uint32_t kMvShade = tok::color_black;
constexpr int kMvCellDiv = 2, kMvTail = 3, kMvFxDiv = 4, kMvGrainDiv = 2, kMvUnits = 10, kMvPathSteps = 16;
constexpr int64_t kMvPathMs = 100, kMvWideNs = 2000000;

fx ratio(int64_t t, int64_t d) { return d > 0 ? (fx)(std::clamp<int64_t>(t, 0, d) * kOne / d) : kOne; }

std::string mv_norm(std::string_view v)
{
    std::string o;
    bool space = false;
    for (char c : stripped(v)) {
        if ((unsigned char)c <= ' ') {
            space = true;
            continue;
        }
        if (space && !o.empty())
            o += ' ';
        space = false;
        o += c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c;
    }
    return o;
}

uint32_t mv_cut(std::string_view s)
{
    uint32_t best = 0, mid = 0;
    int64_t cost = INT64_MAX, near = INT64_MAX;
    uint32_t prev = 0;
    bool prev_cjk = false;
    for (const char *p = s.data(), *e = p + s.size(); p < e;) {
        uint32_t b = (uint32_t)(p - s.data()), c = utf8_next(p, e);
        bool cjk = cjk_cp(c);
        int64_t d = std::abs((int64_t)b * 2 - (int64_t)s.size());
        if (b > 0 && !blank_cp(c)) {
            if (d < near) {
                near = d;
                mid = b;
            }
            bool edge = blank_cp(prev) || phrase_cp(prev) || cjk_stop(prev) || stop_cp(prev) || cjk != prev_cjk;
            if (edge && d < cost) {
                cost = d;
                best = b;
            }
        }
        prev = c;
        prev_cjk = cjk;
    }
    return best ? best : mid;
}

int mv_busy(const std::vector<uint32_t>& map, bool cols, std::vector<uint64_t>* sums = nullptr)
{
    int n = kMvBands;
    auto span = std::minmax_element(map.begin(), map.end());
    if (map.size() != (size_t)n * n || *span.first == *span.second)
        return -1;
    std::vector<uint64_t> sum((size_t)n, 0);
    for (int k = 0; k < n; k++)
        for (int o = 0; o < n; o++)
            sum[(size_t)k] += map[cols ? (size_t)o * n + k : (size_t)k * n + o];
    int subject = (int)(std::max_element(sum.begin(), sum.end()) - sum.begin());
    std::vector<uint64_t> sorted = sum;
    std::nth_element(sorted.begin(), sorted.begin() + n / 2, sorted.end());
    if (sum[(size_t)subject] < 1.5 * sorted[(size_t)n / 2])
        subject = -1;
    if (sums)
        *sums = std::move(sum);
    return subject;
}

std::vector<int> mv_bands(const std::vector<uint32_t>& map)
{
    int n = kMvBands;
    int rest = n - (tok::mvBandCol >> kFxBits);
    std::vector<uint64_t> sum;
    int subject = mv_busy(map, true, &sum);
    if (subject < 0)
        return sum.size() == (size_t)n && sum[(size_t)rest] > sum[(size_t)(n - 1 - rest)]
                   ? std::vector<int>{n - 1 - rest, rest}
                   : std::vector<int>{rest, n - 1 - rest};
    std::vector<int> out;
    for (int k = 0; k < n; k++)
        if (std::abs(k - subject) >= tok::mvSubject >> kFxBits)
            out.push_back(k);
    std::stable_sort(out.begin(), out.end(), [&](int a, int b) {
        return sum[(size_t)a] != sum[(size_t)b] ? sum[(size_t)a] < sum[(size_t)b] : a > b;
    });
    if (out.empty())
        out.push_back(rest);
    auto other = std::find_if(out.begin() + 1, out.end(), [&](int k) { return (k < subject) != (out[0] < subject); });
    if (other != out.end())
        std::rotate(out.begin() + 1, other, other + 1);
    return out;
}

double mv_ramp(double d, double band)
{
    double t = std::clamp(1.0 - d / std::max(band, 1.0), 0.0, 1.0);
    return t * t * (3 - 2 * t);
}

double mv_edge(double x, double y, double w, double h)
{
    double ex = alpha256(tok::mvVignetteXA) / 256.0 * mv_ramp(std::min(x, w - x), w * tok::mvVignetteX / 65536.0),
           ey = alpha256(tok::mvVignetteYA) / 256.0 * mv_ramp(std::min(y, h - y), h * tok::mvVignetteY / 65536.0);
    return 1 - (1 - ex) * (1 - ey);
}

fx mv_settle(int64_t t)
{
    double tau = (double)std::max<int64_t>(1, tok::motion_mvReframe >> kFxBits),
           end = (double)std::max<int64_t>(1, tok::motion_mvReframeEnd >> kFxBits);
    if (t < 0 || (double)t >= end)
        return 0;
    double floor = std::exp(-end / tau);
    return (fx)std::lround((std::exp(-(double)t / tau) - floor) / (1 - floor) * kOne);
}

void mv_put(std::vector<uint8_t>& p, int w, int h, const GlyphRaster& g, int x0, int y0)
{
    auto set = [&](int x, int y, uint8_t v) {
        if (v && x >= 0 && y >= 0 && x < w && y < h) {
            uint8_t& d = p[(size_t)y * w + x];
            d = std::max(d, v);
        }
    };
    if (g.w <= 0 || g.h <= 0)
        return;
    if (g.spans) {
        if (g.cov.size() < (size_t)g.h * 4)
            return;
        size_t run = (size_t)g.h * 4;
        for (int r = 0; r < g.h; r++) {
            const uint8_t* hd = g.cov.data() + (size_t)r * 4;
            int c0 = hd[0] | hd[1] << 8, n = hd[2] | hd[3] << 8;
            for (int k = 0; k < n && run + (size_t)k < g.cov.size(); k++)
                set(x0 + c0 + k, y0 + r, g.cov[run + (size_t)k]);
            run += (size_t)n;
        }
        return;
    }
    if (g.cov.size() < (size_t)g.w * g.h)
        return;
    for (int y = 0; y < g.h; y++)
        for (int x = 0; x < g.w; x++)
            set(x0 + x, y0 + y, g.cov[LiveL::index(g.w, g.h, x, y)]);
}

double mv_lin(double c)
{
    c /= 255;
    return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
}

double mv_gam(double l)
{
    l = std::clamp(l, 0.0, 1.0);
    return 255 * (l <= 0.0031308 ? 12.92 * l : 1.055 * std::pow(l, 1 / 2.4) - 0.055);
}

struct MvLabC {
    double L = 0, a = 0, b = 0;
};

double mv_lab_f(double t) { return t > 216.0 / 24389 ? std::cbrt(t) : (24389.0 / 27 * t + 16) / 116; }

double mv_lab_r(double f) { return f * f * f > 216.0 / 24389 ? f * f * f : (116 * f - 16) * 27 / 24389; }

MvLabC mv_to_lab(double r, double g, double b)
{
    double x = 0.4124564 * r + 0.3575761 * g + 0.1804375 * b, y = 0.2126729 * r + 0.7151522 * g + 0.0721750 * b,
           z = 0.0193339 * r + 0.1191920 * g + 0.9503041 * b;
    double fx = mv_lab_f(x / 0.95047), fy = mv_lab_f(y), fz = mv_lab_f(z / 1.08883);
    return {116 * fy - 16, 500 * (fx - fy), 200 * (fy - fz)};
}

void mv_from_lab(const MvLabC& c, double& r, double& g, double& b)
{
    double fy = (c.L + 16) / 116, fx = fy + c.a / 500, fz = fy - c.b / 200;
    double x = 0.95047 * mv_lab_r(fx), y = mv_lab_r(fy), z = 1.08883 * mv_lab_r(fz);
    r = 3.2404542 * x - 1.5371385 * y - 0.4985314 * z;
    g = -0.9692660 * x + 1.8760108 * y + 0.0415560 * z;
    b = 0.0556434 * x - 0.2040259 * y + 1.0572252 * z;
}

double mv_y_of(uint32_t c)
{
    return 0.2126729 * mv_lin(c >> 16 & 255) + 0.7151522 * mv_lin(c >> 8 & 255) + 0.0721750 * mv_lin(c & 255);
}

double mv_contrast(double y1, double y2) { return (std::max(y1, y2) + 0.05) / (std::min(y1, y2) + 0.05); }

uint32_t mv_lch(double l, double c, double h)
{
    double r = 0, g = 0, b = 0;
    for (int k = 0; k < 40; k++, c *= 0.9) {
        mv_from_lab({l, c * std::cos(h), c * std::sin(h)}, r, g, b);
        if (std::min({r, g, b}) >= -1e-6 && std::max({r, g, b}) <= 1 + 1e-6)
            break;
    }
    auto q = [](double v) { return (uint32_t)std::lround(mv_gam(v)); };
    return q(r) << 16 | q(g) << 8 | q(b);
}

double mv_on(const Saver::MvPick& p, const Saver::MvPick& on)
{
    double y = mv_y_of(p.ink);
    if (p.dark)
        return on.dark ? mv_contrast(y, mv_lab_r((on.lo + 16) / 116)) : 0;
    return mv_contrast(y, mv_lin(mv_gam(mv_lab_r((on.hi + 16) / 116)) * (1 - p.halo_a / 256.0)));
}

void mv_ring(std::vector<uint8_t>& out, const std::vector<uint8_t>& a, int w, int h, double r0, double r1)
{
    constexpr int kQ = 32, kD = 45;
    out.resize(a.size());
    for (size_t i = 0; i < a.size(); i++)
        out[i] = a[i] ? (uint8_t)((255 - a[i]) * kQ / 255) : 255;
    auto relax = [&](size_t i, size_t j, int c) {
        int v = out[j] + c;
        if (v < out[i])
            out[i] = (uint8_t)v;
    };
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            size_t i = (size_t)y * w + x;
            if (x > 0)
                relax(i, i - 1, kQ);
            if (y > 0) {
                relax(i, i - w, kQ);
                if (x > 0)
                    relax(i, i - w - 1, kD);
                if (x + 1 < w)
                    relax(i, i - w + 1, kD);
            }
        }
    for (int y = h - 1; y >= 0; y--)
        for (int x = w - 1; x >= 0; x--) {
            size_t i = (size_t)y * w + x;
            if (x + 1 < w)
                relax(i, i + 1, kQ);
            if (y + 1 < h) {
                relax(i, i + w, kQ);
                if (x + 1 < w)
                    relax(i, i + w + 1, kD);
                if (x > 0)
                    relax(i, i + w - 1, kD);
            }
        }
    for (size_t i = 0; i < out.size(); i++) {
        double d = out[i] / (double)kQ, v = d <= r0 ? 255 : d >= r1 ? 0 : 255 * (r1 - d) / (r1 - r0);
        out[i] = (uint8_t)std::max<long>(a[i], std::lround(v));
    }
}

void mv_blur(std::vector<uint8_t>& p, int w, int h, int r)
{
    if (r <= 0 || w <= 0 || h <= 0)
        return;
    std::vector<uint8_t> t(p.size());
    std::vector<uint32_t> col((size_t)w);
    uint32_t inv = (1u << 24) / (uint32_t)(2 * r + 1) + 1;
    auto div = [inv](uint32_t sum) { return (uint8_t)((uint64_t)sum * inv >> 24); };
    for (int pass = 0; pass < 2; pass++) {
        for (int y = 0; y < h; y++) {
            const uint8_t* in = p.data() + (size_t)y * w;
            uint8_t* out = t.data() + (size_t)y * w;
            uint32_t sum = 0;
            for (int i = 0; i < r && i < w; i++)
                sum += in[i];
            for (int i = 0; i < w; i++) {
                if (i + r < w)
                    sum += in[i + r];
                if (i - r - 1 >= 0)
                    sum -= in[i - r - 1];
                out[i] = div(sum);
            }
        }
        std::fill(col.begin(), col.end(), 0u);
        for (int i = 0; i < r && i < h; i++)
            for (int x = 0; x < w; x++)
                col[(size_t)x] += t[(size_t)i * w + x];
        for (int y = 0; y < h; y++) {
            if (y + r < h)
                for (int x = 0; x < w; x++)
                    col[(size_t)x] += t[(size_t)(y + r) * w + x];
            if (y - r - 1 >= 0)
                for (int x = 0; x < w; x++)
                    col[(size_t)x] -= t[(size_t)(y - r - 1) * w + x];
            uint8_t* out = p.data() + (size_t)y * w;
            for (int x = 0; x < w; x++)
                out[x] = div(col[(size_t)x]);
        }
    }
}

void clip_half(Poly& p, bool y, double lim, bool below)
{
    Poly out;
    for (size_t i = 0; i < p.size(); i++) {
        std::pair<double, double> a = p[i], b = p[(i + 1) % p.size()];
        double av = y ? a.second : a.first, bv = y ? b.second : b.first;
        bool ia = below ? av <= lim : av >= lim, ib = below ? bv <= lim : bv >= lim;
        if (ia)
            out.push_back(a);
        if (ia != ib) {
            double k = (lim - av) / (bv - av);
            out.push_back({a.first + (b.first - a.first) * k, a.second + (b.second - a.second) * k});
        }
    }
    p = std::move(out);
}

}

const Saver::Spec Saver::kNoSpec{};
const std::string Saver::kNoText;

const std::vector<Saver::Spec>& Saver::specs()
{
    static const std::vector<Spec> s = {
        FD_LANX(A, A1, -45, Artist, None, kSemi, kSemi, tok::saverGiant, false, Ease, 0, 0, 0, 0, 0, 0, 0,
                tok::saverA1Shift, tok::motion_saverA1Entry),
        FD_LANX(A, A2, -45, Album, Artist, kReg, kReg, tok::saverRow, true, Plain, 0, 0, 0, 0, 0, 0, tok::saverA2Gap),
        FD_LANX(A, A3, -45, Album, Time, kSemi, kSemi, tok::saverSmall, true, Plain, 0, 0, 0, 5, 0, 0, tok::saverA3Gap,
                0, 0, 0, 0, false, false, false, tok::saverA3Split),
        FD_LANE(A, A4, -45, Title, None, kSemi, kSemi, tok::saverSmall, false, Plain),
        FD_LANE(A, A5, -45, Art, None, kSemi, kSemi, tok::saverTileA5, false, Plain),
        FD_LANE(A, A6, 45, Time, None, kSemi, kSemi, tok::saverDigits, false, Plain),
        FD_LANE(A, A7, 45, Title, None, kBold, kBold, tok::saverRow, false, Plain),
        FD_LANE(A, A8, 45, Time, None, kSemi, kSemi, tok::saverDigits, false, Plain),
        FD_LANE(B, B1, 45, Title, None, kSemi, kSemi, tok::saverB1Size, false, Plain),
        FD_LANE(B, B2, 45, Artist, Album, kReg, kReg, tok::saverRow, true, Plain),
        FD_LANX(B, B3, 45, Title, Time, kSemi, kSemi, tok::saverSmall, true, Plain, 0, 0, 0, 4, 0, 0, tok::saverB3Gap,
                0, 0, 0, 0, false, false, false, tok::saverB3Split),
        FD_LANX(B, B4, 45, Album, Time, kReg, kSemi, tok::saverLargeCjk, true, Plain, 0, 0, 0, 0, 0,
                tok::saverB4Period),
        FD_LANE(B, B5, 45, Art, None, kSemi, kSemi, tok::saverTileB5, false, Plain),
        FD_LANE(B, B6, -45, Time, None, kSemi, kSemi, tok::saverDigits, false, Plain),
        FD_LANE(B, B7, -45, Art, None, kSemi, kSemi, tok::saverTileB7, false, Plain),
        FD_LANX(D, D1, 45, Time, Album, kSemi, kBold, tok::saverGiantDigits, false, Plain, 0, 0, 0, 0,
                tok::saverD1Join),
        FD_LANE(D, D2, 45, Artist, Album, kReg, kReg, tok::saverRow, true, Plain),
        FD_LANX(D, D3, 45, Album, Title, kSemi, kSemi, tok::saverSmall, true, Plain, 0, 0, 0, 0, 0, 0, tok::saverD3Gap,
                0, 0, 0, 0, false, false, false, tok::saverD3Split),
        FD_LANE(D, D4, 45, Title, None, kSemi, kSemi, tok::saverD4Size, false, Plain),
        FD_LANE(D, D5, 45, Art, None, kSemi, kSemi, tok::saverTileD5, false, Plain),
        FD_LANE(D, D6, -45, Art, None, kSemi, kSemi, tok::saverTileD6, false, Plain),
        FD_LANX(E, E1, 0, Artist, None, kSemi, kSemi, tok::saverGiant, true, Ease, 0, 0, 0, 0, 0, 0, 0,
                tok::saverE1Shift, tok::motion_saverE1Entry, tok::motion_saverE1Fade),
        FD_LANX(E, E2, 0, Album, Title, kReg, kBold, tok::saverRowE, true, Plain, 0, 0, 0, 0, 0, tok::saverE2Period,
                0, 0, 0, 0, 0, false, false, true, 0, 0, 0, true),
        FD_LANX(E, E3, 0, Artist, None, kSemi, kSemi, tok::saverSmallE, true, Plain, 0, 0, 0, 2, 0, 0, tok::saverE3Gap),
        {E, 0, S::Title, S::Time, weight_of(tok::type_saverFourth_style), kBold, tok::type_saverFourth_size,
         tok::motion_saverE4Speed, tok::motion_saverE4In, tok::saverFourthBaseline, tok::motion_saverE4Whoosh, true,
         Look::Plain, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, false, false, false, 0, 0, tok::saverE4Touch},
        {E, 0, S::Art, S::None, kSemi, kSemi, tok::saverTileE5, tok::motion_saverE5Speed, tok::motion_saverE5In,
         tok::saverE5Across, tok::motion_saverE5Whoosh, false, Look::Plain, tok::motion_saverE5On,
         tok::motion_saverE5Off, tok::saverTileE5Tall},
        FD_LANX(F, F1, 45, Artist, None, kSemi, kSemi, tok::saverLarge, true, Slide, 0, 0, 0, 0, 0, 0, tok::saverF1Gap,
                tok::saverF1Shift, tok::motion_saverF1Entry, tok::motion_saverFFade, tok::saverF1Trail, false, true),
        FD_LANX(F, F2, 45, Album, None, kBold, kBold, tok::saverF2Size, true, Slide, 0, 0, 0, 0, 0, 0, tok::saverF2Gap,
                tok::saverF2Shift, tok::motion_saverF2Entry, tok::motion_saverFFade, tok::saverF2Trail, false, true),
        FD_LANE(F, F3, 45, First, None, kBold, kBold, tok::saverGiantCjk, false, Plain),
        FD_LANE(F, F4, -45, Art, None, kSemi, kSemi, tok::saverTileF4, false, Plain),
        FD_LANX(F, F5, 45, Album, Title, kSemi, kSemi, tok::saverSmall, true, Plain, 0, 0, 0, 0, 0, 0, tok::saverF5Gap,
                0, 0, 0, 0, false, false, false, tok::saverF5Split),
        FD_LANX(H, H1, 0, Art, None, kSemi, kSemi, tok::saverTileH1, false, Slide, 0, 0, 0, 0, 0, 0, 0,
                tok::saverH1Shift, tok::motion_saverH1Entry, tok::motion_saverH1Fade, 0, false, false, false, 0,
                tok::saverH1Roll),
        FD_LANX(H, H2, 0, First, None, kSemi, kSemi, tok::saverGiant, false, Plain, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                true),
        FD_LANE(H, H3, 0, Album, Title, kReg, kReg, tok::saverRowE, true, Plain),
        FD_LANX(H, H4, 0, Title, None, kSemi, kSemi, tok::saverGiant, true, Plain, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                true),
        FD_LANE(H, H5, 0, Artist, None, kBold, kBold, tok::saverLargeBlack, true, Plain),
        FD_LANX(H, H6, 0, Album, Title, kReg, kReg, tok::saverRowE, true, Plain, 0, 0, 0, 0, 0, 0, tok::saverH6Gap,
                0, 0, 0, 0, false, false, false, tok::saverH6Split),
        FD_LANE(H, H7, 0, Art, None, kSemi, kSemi, tok::saverTileH7, false, Plain),
        FD_LANX(H, H8, 0, Title, Time, kSemi, kSemi, tok::saverSmall, true, Plain, 0, 0, 0, 5),
        FD_LANE(S1, S1, 90, Title, None, kBold, kBold, tok::saverS1Size, false, Plain),
        FD_LANE(S1, S2, 90, Artist, None, kSemi, kSemi, tok::saverSmall, false, Plain),
        FD_LANE(S1, S3, 0, Art, None, kSemi, kSemi, tok::saverTileS3, false, Plain),
        FD_LANX(S1, S4, 0, Title, Album, kSemi, kBold, tok::saverS4Size, true, Plain, 0, 0, 0, 0, 0,
                tok::saverS4Period),
        FD_LANX(S1, S5, 0, Title, Time, kBold, kBold, tok::saverS5Size, true, Plain, 0, 0, 0, 4),
        FD_LANE(S1, S6, 0, Art, None, kSemi, kSemi, tok::saverTileS6, false, Plain),
        FD_LANE(S1, S7, 0, Artist, None, kReg, kReg, tok::saverRowE, false, Plain),
        FD_LANX(K, K1, 0, Album, None, kSemi, kSemi, tok::saverGiant, true, Ease, 0, 0, 0, 0, 0, 0, 0,
                tok::saverK1Shift, tok::motion_saverK1Entry, tok::motion_saverK1Fade, 0, true),
        FD_LANX(K, K2, 0, Album, Artist, kBold, kSemi, tok::saverRowE, true, Plain, 0, 0, 0, 0, 0, 0,
                tok::saverK2Gap, 0, 0, 0, 0, false, false, false, tok::saverK2Split, tok::saverK2Roll),
        FD_LANE(K, K3, 0, Art, None, kSemi, kSemi, tok::saverTileK3, false, Plain),
        FD_LANX(K, K4, 0, Title, Time, kSemi, kSemi, tok::saverSmall, true, Plain, 0, 0, 0, 5),
        FD_LANE(K, K5, 0, Album, Title, kSemi, kSemi, tok::saverLarge, true, Plain),
        FD_LANE(K, K6, 0, Art, None, kSemi, kSemi, tok::saverTileK6, false, Plain),
        FD_LANX(P, P1, 0, Artist, None, kSemi, kSemi, tok::saverGiant, true, Slide, 0, 0, 0, 0, 0, 0, 0,
                tok::saverP1Shift, tok::motion_saverP1Entry, tok::motion_saverP1Fade, 0, true),
        FD_LANX(P, P2, 0, Album, Title, kSemi, kSemi, tok::saverSmall, true, Plain, 0, 0, 0, 3, 0, 0, tok::saverP2Gap,
                0, 0, 0, 0, false, false, false, tok::saverP2Split),
        FD_LANE(P, P3, 0, Title, None, kSemi, kSemi, tok::saverLargeCjk, true, Plain),
        FD_LANE(P, P4, 0, Art, None, kSemi, kSemi, tok::saverTileP4, false, Plain),
        FD_LANE(P, P5, 0, Artist, None, kBold, kBold, tok::saverS5Size, false, Plain),
        FD_LANX(R, R1, 0, Album, None, kSemi, kSemi, tok::saverR1Size, true, Slide, 0, 0, 0, 0, 0, 0, 0,
                tok::saverR1Shift, tok::motion_saverR1Entry),
        FD_LANX(R, R2, 0, Title, Time, kSemi, kSemi, tok::saverLargeCjk, true, Plain, 0, 0, 0, 6),
        FD_LANX(R, R3, 0, Artist, None, kSemi, kSemi, tok::saverR3Size, true, Plain, 0, 0, 0, 3),
        FD_LANE(R, R4, 0, Art, None, kSemi, kSemi, tok::saverTileR4, false, Plain),
        FD_LANX(J, J1, -45, Title, None, kSemi, kSemi, tok::saverB1Size, true, Ease, 0, 0, 0, 0, 0, 0, tok::saverF1Gap,
                tok::saverA1Shift, tok::motion_saverA1Entry),
        FD_LANX(J, J2, -45, Artist, Album, kReg, kReg, tok::saverRow, true, Plain, 0, 0, 0, 0, 0, 0, tok::saverF2Gap),
        FD_LANX(J, J3, -45, Artist, None, kSemi, kSemi, tok::saverLarge, true, Plain, 0, 0, 0, 0, 0, 0,
                tok::saverF1Gap),
        FD_LANE(J, J4, -45, Art, None, kSemi, kSemi, tok::saverTileM, false, Plain),
        FD_LANE(J, J5, -45, Title, Time, kSemi, kSemi, tok::saverSmall, false, Plain),
        FD_LANE(J, J6, 45, Art, None, kSemi, kSemi, tok::saverTileM, false, Plain),
        FD_LANX(L, L1, -45, Album, Time, kBold, kSemi, tok::saverGiantDigits, true, Ease, 0, 0, 0, 0, 0, 0,
                tok::saverF1Gap, tok::saverA1Shift, tok::motion_saverA1Entry),
        FD_LANE(L, L2, -45, Artist, Title, kReg, kReg, tok::saverRow, true, Plain),
        FD_LANE(L, L3, -45, Album, None, kSemi, kSemi, tok::saverSmall, false, Plain),
        FD_LANE(L, L4, -45, Title, None, kSemi, kSemi, tok::saverLarge, true, Plain),
        FD_LANE(L, L5, 45, Art, None, kSemi, kSemi, tok::saverTileS, false, Plain),
        FD_LANX(M, M1, 0, Time, Album, kSemi, kBold, tok::saverGiantDigits, true, Ease, 0, 0, 0, 0, 0, 0, 0,
                tok::saverE1Shift, tok::motion_saverE1Entry),
        FD_LANE(M, M2, 0, Title, None, kBold, kBold, tok::saverRowE, true, Plain),
        FD_LANE(M, M3, 0, Artist, None, kBold, kBold, tok::saverLargeBlack, true, Plain),
        FD_LANE(M, M4, 0, Album, None, kSemi, kSemi, tok::saverSmall, false, Plain),
        FD_LANE(M, M5, 0, Art, None, kSemi, kSemi, tok::saverTileM, false, Plain),
        FD_LANE(M, M6, 0, Art, None, kSemi, kSemi, tok::saverTileM, false, Plain),
        FD_LANX(N, N1, 0, Artist, None, kSemi, kSemi, tok::saverGiant, true, Ease, 0, 0, 0, 0, 0, 0, 0,
                tok::saverE1Shift, tok::motion_saverE1Entry),
        FD_LANE(N, N2, 0, Album, None, kReg, kReg, tok::saverRowE, true, Plain),
        FD_LANE(N, N3, 0, Title, Time, kSemi, kSemi, tok::saverSmall, false, Plain),
        FD_LANE(N, N4, 0, Art, None, kSemi, kSemi, tok::saverTileM, false, Plain),
        FD_LANE(N, N5, 90, Title, None, kBold, kBold, tok::saverRowE, false, Plain),
        FD_LANE(N, N6, 90, Artist, None, kSemi, kSemi, tok::saverSmall, false, Plain),
        FD_LANX(Q, Q1, 0, Time, Album, kSemi, kBold, tok::saverGiantDigits, true, Slide, 0, 0, 0, 0, 0, 0, 0,
                tok::saverP1Shift, tok::motion_saverP1Entry),
        FD_LANE(Q, Q2, 0, Artist, None, kReg, kReg, tok::saverRowE, true, Plain),
        FD_LANE(Q, Q3, 0, Title, None, kSemi, kSemi, tok::saverSmall, false, Plain),
        FD_LANE(Q, Q4, 0, Art, None, kSemi, kSemi, tok::saverTileL, false, Plain),
        FD_LANE(Q, Q5, 90, Title, None, kReg, kReg, tok::saverRowE, false, Plain),
        FD_LANE(Q, Q6, 90, Artist, None, kSemi, kSemi, tok::saverSmall, false, Plain),
        FD_LANE(Q, Q7, 0, Art, None, kSemi, kSemi, tok::saverTileL, false, Plain),
    };
    return s;
}

const char* Saver::name(int scene)
{
    static const char* const n[] = {"A", "B", "D", "E", "F", "H", "S1", "K", "P", "R", "J", "L", "M", "N", "Q"};
    static_assert(sizeof(n) / sizeof(n[0]) == (size_t)kTemplates, "a name per scene");
    return scene >= 0 && scene < kTemplates ? n[scene] : "";
}

void Saver::show(int64_t now)
{
    Scope scope(Fit::Kept, "saver");
    if (shown_)
        return;
    shown_ = true;
    warmed_ = false;
    ilude_scene_ = false;
    shown_at_ = now;
    hide_at_ = -1;
    fade_.run(now, fade_.at(now), kOne, ms(tok::motion_saverFade), Curve::Linear);
    rng_.seed(seed_);
    stepped_ = false;
    leg_ = GLeg::None;
    if (mv_want_) {
        mv_begin();
        return;
    }
    mv_on_ = false;
    lay();
    laid_at_ = now;
    full_ = true;
    start_at_ = cut_due_ = key_until_ = -1;
    after_change_ = false;
    first_at_ = now + uniform(rng_, tok::motion_saverWordDelayMin, tok::motion_saverWordDelayMax);
    word_shapes_ = 0;
    begin(draw(false), first_at_, true);
    latch_due_ = false;
    mark_++;
    want_all(now);
}

size_t Saver::warm(int64_t at)
{
    Scope scope(Fit::Kept, "saver");
    if (!fonts_.worker() || visible(at) || mv_want_)
        return 0;
    drop_window();
    Saver s(fonts_);
    s.want_title_ = want_title_;
    s.want_artist_ = want_artist_;
    s.want_album_ = want_album_;
    s.want_bluetooth_ = want_bluetooth_;
    s.want_words_ = want_words_;
    s.pos_ = pos_;
    s.pos_at_ = pos_at_;
    s.trim_ = trim_;
    s.pin_ = pin_;
    s.walk_ = walk_;
    s.walk_at_ = walk_at_;
    s.warming_ = true;
    s.rng_.seed(seed_);
    s.first_at_ = at + uniform(s.rng_, tok::motion_saverWordDelayMin, tok::motion_saverWordDelayMax);
    s.begin(s.draw(false), s.first_at_, true);
    s.mark_++;
    s.want_all(at);
    window_ = std::move(s.window_);
    for (Held& h : window_) {
        h.mark = h.asked = h.took = 0;
        h.charge.bind(charge_);
        h.charge.set(h.ready ? h.r.cov.capacity() : 0);
    }
    reindex();
    warmed_ = !window_.empty();
    return window_.size();
}

void Saver::drop_warm(int64_t now)
{
    if (!visible(now))
        drop_window();
}

void Saver::hide(int64_t now)
{
    Scope scope(Fit::Kept, "saver");
    if (!shown_)
        return;
    for (Lane& l : lanes_)
        if (!lane_in(l, now))
            l.skip = true;
    shown_ = false;
    hide_at_ = now;
    cut_due_ = key_until_ = -1;
    fade_.run(now, fade_.at(now), 0, ms(tok::motion_saver), Curve::Decel);
}

bool Saver::lit(int64_t now) const
{
    for (const Lane& l : lanes_)
        if (lane_in(l, now) && alpha(l, now) > 0 && (l.spec->src != Src::Art || tile_of(l)))
            return true;
    return false;
}

void Saver::land()
{
    Scope scope(Fit::Kept, "saver");
    shown_ = false;
    hide_at_ = -1;
    fade_.set(0);
    release();
}

void Saver::land_lanes(int64_t now)
{
    Scope scope(Fit::Kept, "saver");
    shown_ = false;
    fade_.set(0);
    release_lanes(now);
}

void Saver::release()
{
    bool text = mv_fx_ || mv_plan_ || mv_job_ || mv_wide_ || mv_card_.job || mv_card_old_.job || mv_ahead_.job;
    for (const MvSlot& m : mv_slot_)
        text = text || m.job;
    if (!ground_ && !whole_ && !frame_ && !spare_ && !mv_laid_ && !text && window_.empty() && lanes_.empty())
        return;
    release_lanes(-1);
    release_ground();
}

void Saver::release_lanes(int64_t now)
{
    if (now >= 0 && leg_ == GLeg::Content && leg_at_ < 0) {
        if (start_at_ < 0)
            leg_ = GLeg::None;
        else
            leg_at_ = light_at_ >= 0 && stage(now) != Stage::Cut ? np_zoom() : now;
    }
    bool held = !lanes_.empty() || (!warmed_ && !window_.empty());
    lanes_.clear();
    mv_text_drop();
    mv_card_ = MvSlot{};
    mv_card_key_.clear();
    if (!warmed_)
        drop_window();
    start_at_ = cut_due_ = key_until_ = hide_at_ = -1;
    full_ = full_ || held;
}

void Saver::release_ground()
{
    bool held = ground_ || whole_ || frame_ || spare_;
    gen_++;
    ground_.reset();
    whole_.reset();
    frame_.reset();
    ramp_from_.reset();
    spare_.reset();
    latched_.reset();
    src_.reset();
    fsrc_.reset();
    wsrc_.reset();
    lay_of_.reset();
    src_set_ = stepped_ = sharp_ = false;
    lay_n_ = -1;
    leg_ = GLeg::None;
    leg_at_ = laid_at_ = -1;
    full_ = full_ || held;
    mv_drop();
}

void Saver::drop_ground()
{
    gen_++;
    if constexpr (board::kSaverGroundCut)
        spare_.reset();
    else if (ground_)
        spare_ = std::move(ground_);
    ground_.reset();
    whole_.reset();
    frame_.reset();
    ramp_from_.reset();
    latched_.reset();
    src_.reset();
    fsrc_.reset();
    wsrc_.reset();
    lay_of_.reset();
    src_set_ = sharp_ = false;
    lay_n_ = -1;
    leg_ = GLeg::None;
    leg_at_ = -1;
    stepped_ = full_ = true;
    mv_drop();
}

std::shared_ptr<const Image> Saver::take_ground()
{
    std::shared_ptr<const Image> g = whole_ ? whole_ : frame_;
    if (ground_)
        g = std::shared_ptr<const Image>(std::move(ground_));
    release_ground();
    return g;
}

std::shared_ptr<const Image> Saver::take_own()
{
    if (ground_ || whole_)
        full_ = true;
    gen_++;
    if (ground_)
        return std::shared_ptr<const Image>(std::move(ground_));
    return std::move(whole_);
}

void Saver::own_ground(std::unique_ptr<Image> g)
{
    if (!g)
        return;
    gen_++;
    builds_++;
    ground_ = std::move(g);
    whole_.reset();
    frame_.reset();
    ramp_from_.reset();
    fsrc_.reset();
    wsrc_.reset();
    src_.reset();
    latched_.reset();
    lay_of_.reset();
    by_frame_ = by_whole_ = sharp_ = false;
    src_set_ = true;
    lay_n_ = -1;
    full_ = true;
}

int Saver::ground_a(int64_t now) const
{
    if (leg_ == GLeg::Landing) {
        int64_t d = ms(tok::motion_backdropFade);
        return alpha256((fx)std::clamp<int64_t>(d > 0 ? (now - leg_at_) * kOne / d : kOne, 0, kOne));
    }
    if (leg_ != GLeg::Content)
        return 256;
    int64_t z = leg_at_;
    if (z < 0) {
        if (start_at_ < 0)
            return 256;
        if (stage(now) == Stage::Cut)
            return 0;
        z = np_zoom();
    }
    return leg(Leg::Content, now - z);
}

int Saver::pair_f(int64_t now) const
{
    int64_t fade = ms(tok::motion_saverFade);
    if ((!paired() && !ramped()) || laid_at_ < 0)
        return 0;
    return fade > 0 ? (int)std::clamp<int64_t>((now - laid_at_) * 256 / fade, 0, 256) : 256;
}

void Saver::pair_a(int64_t now, int& a1, int& a2, int f) const
{
    int g = ground_a(now);
    if (f < 0)
        f = pair_f(now);
    int fg = f * g;
    a1 = fg >= 65536 ? 0 : (int)((int64_t)g * (256 - f) * 256 / (65536 - fg));
    a2 = fg >> 8;
}

int64_t Saver::leg_from(int64_t now) const
{
    return leg_ == GLeg::Landing && now - leg_at_ < ms(tok::motion_backdropFade) ? leg_at_ : -1;
}

bool Saver::ground_moving(int64_t now) const
{
    if ((paired() || ramped()) && pair_f(now) < 256)
        return true;
    if (leg_ == GLeg::Landing)
        return now - leg_at_ < ms(tok::motion_backdropFade);
    if (leg_ != GLeg::Content)
        return false;
    int64_t z = leg_at_ >= 0 ? leg_at_ : start_at_ >= 0 && light_at_ >= 0 ? np_zoom() : -1;
    return z >= 0 && now < z + ms(tok::motion_npWakeContentDelay) + ms(tok::motion_npWakeContent);
}

void Saver::grounded(int64_t now)
{
    if (!std::exchange(stepped_, false))
        return;
    Stage st = stage(now);
    bool content = start_at_ >= 0 &&
                   (st == Stage::Cut || (st == Stage::In && now < np_zoom() + ms(tok::motion_npWakeContentDelay)));
    leg_ = content ? GLeg::Content : GLeg::Landing;
    leg_at_ = content ? -1 : now;
}

bool Saver::lay_wanted(int64_t now) const
{
    if (mv_on_ || by_frame_ || by_whole_ || spare_ || lay_n_ > 0 || !visible(now) || src_.expired())
        return false;
    Stage st = stage(now);
    if (st != Stage::Cut && st != Stage::In && st != Stage::Hold && st != Stage::Out)
        return false;
    return latched_.owner_before(src_) || src_.owner_before(latched_);
}

void Saver::drop_window()
{
    for (const Held& h : window_)
        if (!h.ready)
            fonts_.drop_direct(h.face, h.px, (int)h.gid, h.angle, h.phase);
    std::vector<Held>().swap(window_);
    index_.clear();
    later_.clear();
    warmed_ = false;
}

void Saver::set_track(const std::string& title, const std::string& artist, const std::string& album, bool bluetooth)
{
    Scope scope(Fit::Kept, "saver");
    want_title_ = title;
    want_artist_ = artist;
    want_album_ = album;
    want_bluetooth_ = bluetooth;
    if (shown_ && !lanes_.empty() && bluetooth == bluetooth_)
        return;
    if (title == title_ && artist == artist_ && album == album_ && bluetooth == bluetooth_)
        return;
    bool t = title != title_, a = artist != artist_, b = album != album_;
    auto one = [&](Src x) {
        return (t && (x == Src::Title || x == Src::First)) || (a && x == Src::Artist) || (b && x == Src::Album);
    };
    auto uses = [&](const Spec& s) { return one(s.src) || one(s.src2); };
    title_ = title;
    artist_ = artist;
    album_ = album;
    bluetooth_ = bluetooth;
    for (Lane& l : lanes_) {
        bool word = l.w[0].line >= 0 || l.w[1].line >= 0;
        if (word && l.t0 <= step_at_)
            continue;
        if (word)
            l.w[0] = l.w[1] = Verse{};
        if (word || uses(*l.spec)) {
            l.span[0] = l.span[1] = Span{};
            l.kept = -1;
            l.cut_by = -1;
            l.cut_fell = false;
            lay(l);
            l.skip = l.skip || (l.spec->src != Src::Art && l.t.g.empty());
        }
    }
    if (shown_ && !lanes_.empty() && cut_due_ < 0 && start_at_ < 0)
        arrange(step_at_);
    full_ = true;
}

std::string Saver::time_text() const
{
    int64_t p = pos_ ? pos_() : -1;
    return p < 0 ? std::string() : format_time(p);
}

void Saver::lay(Lane& l)
{
    const Spec& sp = *l.spec;
    int copy = l.brk_copy, keep = l.brk_keep, n0 = (int)l.t.g.size();
    int64_t edge = l.brk_edge, start = l.brk_start;
    l.brk_copy = l.brk_keep = 0;
    l.brk_edge = l.brk_start = 0;
    l.time.clear();
    l.period = l.count = 0;
    l.half = l.two = false;
    l.ahead.clear();
    l.ahead_cut = 0;
    if (sp.src == Src::Art) {
        int s = px(sp.size);
        l.t = Text{};
        l.t.ink1 = s;
        l.t.ink1_64 = s * 64;
        l.t.top = -(sp.tall ? px(sp.tall) : s);
        return;
    }
    for (int part = 0; part < 2; part++)
        if (l.w[part].lay)
            reshape(l, part);
    bool timed = sp.src == Src::Time || sp.src2 == Src::Time;
    std::string tm = timed ? time_text() : std::string();
    int pen64 = compose(l, tm, l.t);
    l.two = l.t.two;
    if (!l.t.g.empty() && sp.repeat) {
        int adv64 = sp.gap ? (l.t.ink1 - l.t.ink0) * 64 + to64(sp.gap) : pen64 + fonts_.width64(l.t.st, " ");
        l.period = std::max({1, (adv64 + 32) >> 6, sp.period ? px(sp.period) : 0});
        if (sp.pieces > 0) {
            l.count = l.two ? (sp.pieces + 1) / 2 : sp.pieces;
            l.half = l.two && sp.pieces % 2;
        }
    }
    if (tm.empty()) {
        carry_break(l, copy, keep, n0, edge, start);
        return;
    }
    l.time = tm;
    Text next;
    compose(l, format_time((pos_() / 1000 + 1) * 1000), next);
    l.ahead_cut = next.cut;
    l.ahead = std::move(next.g);
    carry_break(l, copy, keep, n0, edge, start);
}

void Saver::reshape(Lane& l, int part)
{
    Verse& w = l.w[part];
    TextStyle st = part_style(*l.spec, part, cjk_);
    uint32_t n = (uint32_t)w.s.size(), b0 = std::min(l.span[part].b0, n), b1 = std::min(l.span[part].b1, n);
    w.run = b1 > b0 ? fonts_.run(st, *w.lay, b0, b1) : GlyphRun{};
    w.box.assign(w.run.g.size(), Rect{});
    for (size_t k = 0; k < w.run.g.size(); k++)
        if (!fonts_.glyph_box(w.run.g[k].face, st.px, (int)w.run.g[k].gid, w.box[k]))
            w.box[k] = {};
    w.led = !w.run.g.empty();
    w.lead = w.led ? w.box[0] : Rect{};
    w.lead64 = w.led ? w.run.g[0].x64 + w.run.g[0].dx64 : 0;
    w.drop = Drop{};
}

std::string Saver::src_text(const Lane& l, int part, const std::string& time) const
{
    if (l.w[part].line >= 0)
        return l.w[part].s;
    Src s = part ? l.spec->src2 : l.spec->src;
    return s == Src::Title    ? title_
           : s == Src::Artist ? artist_
           : s == Src::Album  ? album_
           : s == Src::Time   ? time
           : s == Src::First  ? first_char(title_)
                              : std::string();
}

int Saver::compose(const Lane& l, const std::string& time, Text& t)
{
    const Spec& sp = *l.spec;
    t = Text{};
    t.st = Role{sp.size, sp.w, Case::Upper, kOne, tok::tracking}.style();
    t.st.saver = cjk_ && saver_cjk(sp);
    int pen64 = 0, cut = -1, laid[2] = {0, 0};
    bool any = false, any0 = false, any1 = false;
    auto add = [&](int x0, int x1, int y0, int y1, int part) {
        t.ink0 = any ? std::min(t.ink0, x0) : x0;
        t.ink1 = any ? std::max(t.ink1, x1) : x1;
        t.top = any ? std::min(t.top, y0) : y0;
        t.bottom = any ? std::max(t.bottom, y1) : y1;
        any = true;
        if (part) {
            t.ink0b = any1 ? std::min(t.ink0b, x0) : x0;
            any1 = true;
        } else {
            t.ink1a = any0 ? std::max(t.ink1a, x1) : x1;
            any0 = true;
        }
    };
    bool inked = false;
    auto edge = [&](int x0, int x1) {
        t.ink0_64 = inked ? std::min(t.ink0_64, x0) : x0;
        t.ink1_64 = inked ? std::max(t.ink1_64, x1) : x1;
        inked = true;
    };
    bool banded = false;
    auto band = [&](int y0, int y1, int c1) {
        t.top64 = banded ? std::min(t.top64, y0) : y0;
        t.bottom64 = banded ? std::max(t.bottom64, y1) : y1;
        t.cap64 = banded ? std::max(t.cap64, c1) : c1;
        banded = true;
    };
    for (int part = 0; part < 2; part++) {
        Src src = part ? sp.src2 : sp.src;
        const Verse& w = l.w[part];
        std::string s = src_text(l, part, time);
        uint32_t b0 = 0;
        if (src != Src::Time || l.span[part].b1 == 0) {
            b0 = std::min<uint32_t>(l.span[part].b0, (uint32_t)s.size());
            uint32_t b1 = std::min<uint32_t>(l.span[part].b1, (uint32_t)s.size());
            s = b1 > b0 ? s.substr(b0, b1 - b0) : std::string();
        }
        if (s.empty())
            continue;
        if (part)
            cut = (int)t.g.size();
        TextStyle st = t.st;
        st.weight = part ? sp.w2 : sp.w;
        if (w.shaped) {
            GlyphRun o = fonts_.run(st, "O", Dir::Auto);
            Rect ob;
            int o0 = 0, o1 = 0;
            if (!o.g.empty() && fonts_.glyph_box(o.g[0].face, t.st.px, (int)o.g[0].gid, ob) && !ob.empty() &&
                fonts_.glyph_vbox(o.g[0].face, t.st.px, (int)o.g[0].gid, o0, o1)) {
                t.foot[part] = ob.y1;
                t.foot64[part] = o1;
            }
        }
        GlyphRun own;
        if (!w.shaped)
            own = fonts_.run(st, s, Dir::Auto);
        const GlyphRun& run = w.shaped ? w.run : own;
        if (part && sp.join) {
            pen64 = to64(sp.join);
        } else if (!t.s.empty()) {
            int space64 = fonts_.width64(st, " ");
            Rect lead = w.lead;
            int lead64 = w.lead64;
            bool led = sp.split && any && (w.shaped ? w.led : !run.g.empty());
            if (led && !w.shaped) {
                led = fonts_.glyph_box(run.g[0].face, t.st.px, (int)run.g[0].gid, lead);
                lead64 = run.g[0].x64 + run.g[0].dx64;
            }
            if (led && !lead.empty())
                pen64 = (t.ink1 + px(sp.split) - lead.x0) * 64 - lead64;
            else
                pen64 += sp.split ? to64(sp.split)
                         : sp.even ? std::max(space64, (to64(sp.period) - pen64 - run.width64) / 2)
                                   : space64;
        }
        if (!t.s.empty())
            t.s += " ";
        t.s += s;
        bool time = src == Src::Time;
        int cell64 = time ? fonts_.width64(st, "0") : 0, at64 = 0;
        for (size_t k = 0; k < run.g.size(); k++) {
            const GlyphRun::G& rg = run.g[k];
            int x64 = rg.x64;
            if (time) {
                char ch[2] = {s[std::min<size_t>(rg.byte, s.size() - 1)], 0};
                bool digit = ch[0] >= '0' && ch[0] <= '9';
                int own64 = fonts_.width64(st, ch);
                x64 = at64 + (digit ? (cell64 - own64) / 2 : 0);
                at64 += digit ? cell64 : own64;
            }
            G g{rg.face, rg.gid, (pen64 + x64 + rg.dx64 + 32) >> 6, rg.dy64 >> 6, {},
                (w.shaped ? 0 : b0) + (uint32_t)rg.byte};
            if (w.shaped)
                g.box = w.box[k];
            else if (!fonts_.glyph_box(g.face, t.st.px, (int)g.gid, g.box))
                g.box = {};
            if (!g.box.empty()) {
                add(g.ox + g.box.x0, g.ox + g.box.x1, g.oy + g.box.y0, g.oy + g.box.y1, part);
                int x0 = g.box.x0 * 64, x1 = g.box.x1 * 64, at = along64(sp.angle, g.ox, g.oy);
                fonts_.glyph_hbox(g.face, t.st.px, (int)g.gid, x0, x1);
                edge(at + x0, at + x1);
                int y0 = g.box.y0 * 64, y1 = g.box.y1 * 64, f = t.foot64[part];
                fonts_.glyph_vbox(g.face, t.st.px, (int)g.gid, y0, y1);
                y0 += g.oy * 64;
                y1 += g.oy * 64;
                band(y0, y1, f != INT32_MAX && y1 > f && !cjk_cp(cp_at(w.s, rg.byte)) ? std::max(y0, f) : y1);
            }
            t.g.push_back(g);
        }
        if (w.drop.ink) {
            add((pen64 + w.drop.lo) >> 6, (pen64 + w.drop.hi) >> 6, w.drop.y0, w.drop.y1, part);
            edge(((pen64 + w.drop.lo) >> 6) * 64, ((pen64 + w.drop.hi) >> 6) * 64);
            band(w.drop.f0, w.drop.f1, w.drop.c1);
        }
        laid[part] = (int)run.g.size() + w.drop.n;
        if (time) {
            t.timed = true;
            t.tm0 = (pen64 + 32) >> 6;
            t.tm1 = (pen64 + at64 + 32) >> 6;
        }
        pen64 += time ? at64 : run.width64;
    }
    t.cut = cut < 0 ? (int)t.g.size() : cut;
    t.two = any && laid[0] > 0 && laid[1] > 0;
    if (!any0)
        t.ink1a = t.ink1;
    if (!any1)
        t.ink0b = t.ink0;
    if (!any) {
        t.g.clear();
        t.cut = 0;
    }
    return pen64;
}

void Saver::place(Lane& l)
{
    const Text& t = l.t;
    const Spec& sp = *l.spec;
    int angle = sp.angle;
    int64_t dx, dy;
    dir_of(angle, dx, dy);
    int64_t nx = -dy, ny = dx, c = l.across, W = (int64_t)kPortraitW << 16, H = (int64_t)kPortraitH << 16;
    int64_t ox = angle == 0 ? 0 : angle == 90 ? W - c : W / 2 + (c * nx >> 16);
    int64_t oy = angle == 0 ? c - (sp.top ? (int64_t)t.top * kOne : 0) : angle == 90 ? H : H / 2 + (c * ny >> 16);
    l.ox = ox;
    l.oy = oy;
    struct UV {
        int64_t u, v;
    };
    std::vector<UV> poly;
    for (auto [x, y] : {std::pair<int64_t, int64_t>{0, 0}, {W, 0}, {W, H}, {0, H}})
        poly.push_back({((x - ox) * dx + (y - oy) * dy) >> 16, ((x - ox) * nx + (y - oy) * ny) >> 16});
    auto clip = [&](int64_t lim, bool below) {
        std::vector<UV> out;
        for (size_t i = 0; i < poly.size(); i++) {
            UV a = poly[i], b = poly[(i + 1) % poly.size()];
            bool ia = below ? a.v <= lim : a.v >= lim, ib = below ? b.v <= lim : b.v >= lim;
            if (ia)
                out.push_back(a);
            if (ia != ib)
                out.push_back({a.u + (b.u - a.u) * (lim - a.v) / (b.v - a.v), lim});
        }
        poly = std::move(out);
    };
    clip((int64_t)t.top * kOne, false);
    clip((int64_t)t.bottom * kOne, true);
    if (poly.empty()) {
        l.skip = true;
        return;
    }
    l.umin = l.umax = poly[0].u;
    for (const UV& p : poly) {
        l.umin = std::min(l.umin, p.u);
        l.umax = std::max(l.umax, p.u);
    }
    int s = sp.speed >= 0 ? 1 : -1;
    int64_t e0 = (int64_t)t.ink0_64 * 1024, e1 = (int64_t)t.ink1_64 * 1024;
    int64_t lead0 = sp.join ? std::min<int64_t>(e0, 0) : e0;
    int64_t u = sp.roll   ? to_px(sp.roll) - (s > 0 ? e1 : e0)
                : sp.tail ? to_px(sp.trail) - (s > 0 ? e0 : e1) - s * (int64_t)to_px(sp.shift)
                : s > 0   ? l.umin - e1
                          : l.umax - lead0;
    int64_t rx = ox + (u * dx >> 16), ry = oy + (u * dy >> 16);
    auto off = [&](Pt p, bool along) {
        int64_t ex = (int64_t)p.x * kOne - rx, ey = (int64_t)p.y * kOne - ry;
        return std::abs(along ? (ex * dx + ey * dy) >> 16 : (ex * nx + ey * ny) >> 16);
    };
    l.rest = {rnd(rx), rnd(ry)};
    for (int k = 0; k < 4; k++) {
        Pt p{(int)(rx >> 16) + (k & 1), (int)(ry >> 16) + (k >> 1)};
        int64_t a = off(p, true), b = off(l.rest, true);
        if (a < b || (a == b && off(p, false) < off(l.rest, false)))
            l.rest = p;
    }
    l.u0 = ((((int64_t)l.rest.x * kOne) - ox) * dx + (((int64_t)l.rest.y * kOne) - oy) * dy) >> 16;
    l.dir = angle == 0 ? Pt{s, 0} : angle == 90 ? Pt{0, -s} : angle > 0 ? Pt{s, s} : Pt{s, -s};
}

void Saver::take_strings()
{
    title_ = want_title_;
    artist_ = want_artist_;
    album_ = want_album_;
    bluetooth_ = want_bluetooth_;
}

void Saver::begin(int scene, int64_t at, bool first)
{
    take_strings();
    words_ = want_words_;
    asked_at_ = -1;
    scene_ = scene;
    scene_at_ = at;
    gap_ = draw_gap(rng_);
    latch_due_ = true;
    lanes_.clear();
    cross_left_ = pack_passes_ = 0;
    for (const Spec& sp : specs())
        if (sp.scene == scene) {
            Lane l;
            l.spec = &sp;
            l.t0 = at + secs_ms(sp.in);
            l.out = scene_end();
            l.first = first;
            l.across = to_px(sp.across);
            lanes_.push_back(std::move(l));
        }
    lay_scene();
}

void Saver::lay_scene()
{
    assign();
    for (Lane& l : lanes_) {
        lay(l);
        l.skip = l.spec->src != Src::Art && l.t.g.empty();
        if (!l.skip)
            place(l);
    }
    arrange(-kNever);
    fit();
}

void Saver::reword(int64_t now)
{
    words_ = want_words_;
    for (Lane& l : lanes_) {
        l.t0 = scene_at_ + secs_ms(l.spec->in);
        l.across = to_px(l.spec->across);
        l.span[0] = l.span[1] = Span{};
        l.kept = -1;
        l.cut_by = -1;
        l.cut_fell = false;
    }
    lay_scene();
    mark_++;
    want_all(now);
}

int Saver::start_line(const Words& w, int64_t p) const
{
    int n = w.lines();
    if (n <= 0)
        return -1;
    int i = 0;
    if (p >= 0 && !w.ms.empty())
        i = std::max(0, (int)(std::upper_bound(w.ms.begin(), w.ms.end(), p) - w.ms.begin()) - 1);
    else if (p >= 0 && w.dur > 0)
        i = (int)std::clamp<int64_t>(p * n / w.dur, 0, n - 1);
    i = std::min(i, n - 1);
    for (int k = 0; k < n; k++)
        if (!bare(w.line((i + k) % n)))
            return (i + k) % n;
    return -1;
}

bool Saver::ink_run(const GlyphRun& r, int px)
{
    for (const GlyphRun::G& g : r.g) {
        Rect box;
        if (fonts_.glyph_box(g.face, px, (int)g.gid, box) && !box.empty())
            return true;
    }
    return false;
}

bool Saver::shape_word(Verse& w, const Spec& sp, int part, std::string s, int line)
{
    TextStyle st = part_style(sp, part, cjk_);
    word_shapes_++;
    w = Verse{};
    w.lay = fonts_.layout(st, s, Dir::Auto, 0);
    w.s = std::move(s);
    w.line = line;
    w.shaped = true;
    if (ink_run(fonts_.run(st, *w.lay, 0, w.s.size()), st.px))
        return true;
    w = Verse{};
    return false;
}

int Saver::ink_len(const Verse& w, const TextStyle& st, uint32_t b0, uint32_t b1)
{
    GlyphRun r = fonts_.run(st, *w.lay, b0, b1);
    int x0 = INT32_MAX, x1 = INT32_MIN;
    for (const GlyphRun::G& g : r.g) {
        Rect box;
        if (!fonts_.glyph_box(g.face, st.px, (int)g.gid, box) || box.empty())
            continue;
        int x = (g.x64 + g.dx64 + 32) >> 6;
        x0 = std::min(x0, x + box.x0);
        x1 = std::max(x1, x + box.x1);
    }
    return x1 > x0 ? x1 - x0 : 0;
}

std::string Saver::initial(const std::string& s, const TextStyle& st)
{
    for (int pass = 0; pass < 2; pass++)
        for (uint32_t b = 0, tries = 0; b < s.size() && tries < 4; b = cluster_end(s, b)) {
            if (!pass && lead_cp(cp_at(s, b)))
                continue;
            tries++;
            std::string c = s.substr(b, cluster_end(s, b) - b);
            if (ink_run(fonts_.run(st, c, Dir::Auto), st.px))
                return c;
        }
    return std::string();
}

uint32_t Saver::break_at(const Verse& w, const TextStyle& st, uint32_t b0, uint32_t b1, bool head,
                         const std::function<bool(uint32_t)>& fits)
{
    const std::string& s = w.s;
    std::vector<uint32_t> at;
    for (uint32_t b = cluster_end(s, b0); b < b1; b = cluster_end(s, b))
        at.push_back(b);
    int lo = -1, hi = (int)at.size();
    while (hi - lo > 1) {
        int mid = (lo + hi) / 2;
        (fits(at[(size_t)mid]) == head ? lo : hi) = mid;
    }
    int k = head ? lo : hi;
    if (k < 0 || k >= (int)at.size())
        return head ? b0 : b1;
    auto before = [&](int i) { return i > 0 ? at[(size_t)i - 1] : b0; };
    auto len = [&](int i) { return ink_len(w, st, head ? b0 : at[(size_t)i], head ? at[(size_t)i] : b1); };
    int full = len(k), way = head ? -1 : 1, pick = -1;
    for (int i = k; i >= 0 && i < (int)at.size() && pick < 0; i += way)
        if (phrase_cp(cp_at(s, before(i)))) {
            if (len(i) * 2 < full)
                break;
            pick = i;
        }
    for (int i = k; i >= 0 && i < (int)at.size() && pick < 0; i += way)
        if (blank_cp(cp_at(s, head ? at[(size_t)i] : before(i))))
            pick = i;
    uint32_t x = at[(size_t)(pick < 0 ? k : pick)];
    if (head)
        while (x > b0 && (s[x - 1] == ' ' || s[x - 1] == '\t'))
            x--;
    else
        while (x < b1 && blank_cp(cp_at(s, x)))
            x = cluster_end(s, x);
    return (head ? x > b0 : x < b1) ? x : at[(size_t)k];
}

void Saver::assign()
{
    worded_ = false;
    start_ = -1;
    for (Lane& l : lanes_) {
        l.w[0] = l.w[1] = Verse{};
        l.pieced = false;
    }
    const Words* w = words_.get();
    start_pos_ = pos_at_ ? pos_at_(scene_at_) : -1;
    start_ = w ? start_line(*w, start_pos_) : -1;
    if (start_ < 0)
        return;
    struct Slot {
        size_t lane;
        int part;
    };
    std::vector<Slot> slots;
    for (size_t i = 0; i < lanes_.size(); i++)
        for (int k = 0; k < 2; k++) {
            const Spec& sp = *lanes_[i].spec;
            int part = sp.speed >= 0 ? 1 - k : k;
            Src src = part ? sp.src2 : sp.src;
            if (src == Src::Title || src == Src::Artist || src == Src::Album)
                slots.push_back({i, part});
        }
    std::stable_sort(slots.begin(), slots.end(),
                     [&](const Slot& a, const Slot& b) { return lanes_[a.lane].spec->in < lanes_[b.lane].spec->in; });
    int n = w->lines(), cur = start_;
    std::vector<std::string_view> taken;
    auto next = [&](std::string_view& text) {
        for (int pass = 0; pass < 2; pass++)
            for (int k = 0; k < n; k++) {
                int i = (cur + k) % n;
                std::string_view t = stripped(w->line(i));
                if (bare(t) || (!pass && std::find(taken.begin(), taken.end(), t) != taken.end()))
                    continue;
                cur = (i + 1) % n;
                text = t;
                return i;
            }
        return -1;
    };
    std::string rest;
    int rest_line = -1;
    for (const Slot& sl : slots) {
        Lane& l = lanes_[sl.lane];
        const Spec& sp = *l.spec;
        Verse& wd = l.w[sl.part];
        auto take = [&](std::string_view text, int line) {
            return shape_word(wd, sp, sl.part, plain(bounded(text, (sp.speed < 0) != rtl(text))), line);
        };
        bool got = !rest.empty() && take(rest, rest_line);
        rest.clear();
        for (int tries = 0; !got && tries < 4; tries++) {
            std::string_view text;
            int i = next(text);
            if (i < 0)
                break;
            got = take(text, i);
            if (got)
                taken.push_back(text);
        }
        if (!got)
            continue;
        worded_ = true;
        TextStyle st = part_style(sp, sl.part, cjk_);
        uint32_t len = (uint32_t)wd.s.size();
        if (sp.angle != 90 || ink_len(wd, st, 0, len) <= kPortraitH)
            continue;
        uint32_t x = break_at(wd, st, 0, len, true, [&](uint32_t c) { return ink_len(wd, st, 0, c) <= kPortraitH; });
        if (x == 0 || x >= len)
            continue;
        uint32_t y = break_at(wd, st, 0, len, true, [&](uint32_t c) {
            return ink_len(wd, st, 0, c) <= kPortraitH && clusters(wd.s, c, len) >= kOpenerMin;
        });
        bool moved = y > 0 && y < len && clusters(wd.s, 0, y) >= kOpenerMin;
        l.span[sl.part] = Span{0, moved ? y : x};
        if (moved)
            rest = std::string(stripped(std::string_view(wd.s).substr(y)));
        rest_line = wd.line;
    }
    for (Lane& l : lanes_) {
        if (l.spec->src != Src::First)
            continue;
        const Verse* echo = nullptr;
        fx near = 0;
        for (const Lane& k : lanes_)
            for (int part = 0; part < 2; part++) {
                fx d = std::abs(k.spec->in - l.spec->in);
                if ((part ? k.spec->src2 : k.spec->src) == Src::Title && (!echo || d < near)) {
                    echo = &k.w[part];
                    near = d;
                }
            }
        std::string c = echo && echo->line >= 0 ? initial(echo->s, part_style(*l.spec, 0, cjk_)) : std::string();
        if (c.empty())
            continue;
        l.w[0].line = echo->line;
        l.w[0].s = std::move(c);
    }
}

void Saver::fit()
{
    for (int pass = 0; pass < 7; pass++) {
        bool cut = false;
        for (Lane& l : lanes_)
            cut = piece_cut(l) || cut;
        if (!cut)
            break;
        again();
    }
    for (Lane& l : lanes_)
        cull(l);
}

int64_t Saver::second_at(const Lane& l) const
{
    int s = l.spec->speed >= 0 ? 1 : -1;
    double lead = l.two  ? (s > 0 ? l.t.ink1a : l.t.ink0b)
                  : s > 0 ? l.t.ink1 - (double)lane_copy_off(l, 1)
                          : l.t.ink0 + (double)lane_copy_off(l, 1);
    return reach(l, s > 0 ? l.umin / 65536.0 - lead : lead - l.umax / 65536.0, true);
}

bool Saver::piece_cut(Lane& l)
{
    const Spec& sp = *l.spec;
    int s = sp.speed >= 0 ? 1 : -1, part = l.two && s > 0 ? 1 : 0;
    Verse& w = l.w[part];
    bool alt = l.period && l.two && (sp.split || sp.even), once = !sp.repeat && l.two && s < 0 && sp.src2 == Src::Time;
    if (l.pieced || l.skip || !w.lay || (sp.pieces < 2 && !alt && !once) || second_at(l) != kNever)
        return false;
    l.pieced = true;
    TextStyle st = part_style(sp, part, cjk_);
    uint32_t n = (uint32_t)w.s.size(), b0 = std::min(l.span[part].b0, n), b1 = std::min(l.span[part].b1, n);
    bool head = (s < 0) != rtl(w.s);
    auto keep = [&](uint32_t b, uint32_t e) {
        l.span[part] = Span{b, e};
        lay(l);
        l.skip = l.t.g.empty();
        if (!l.skip)
            place(l);
    };
    uint32_t x = break_at(w, st, b0, b1, head, [&](uint32_t c) {
        keep(head ? b0 : c, head ? c : b1);
        return !l.skip && second_at(l) != kNever;
    });
    bool cut = head ? x > b0 : x < b1;
    keep(head || !cut ? b0 : x, head && cut ? x : b1);
    return cut;
}

void Saver::again()
{
    for (Lane& l : lanes_) {
        l.t0 = scene_at_ + secs_ms(l.spec->in);
        l.across = to_px(l.spec->across);
        l.skip = l.spec->src != Src::Art && l.t.g.empty();
        if (!l.skip)
            place(l);
    }
    arrange(-kNever);
}

void Saver::cull(Lane& l)
{
    if (!l.w[0].shaped && !l.w[1].shaped)
        return;
    if (trim_ && !l.skip && !l.t.g.empty()) {
        int s = l.spec->speed >= 0 ? 1 : -1;
        double ua = along(l, l.t0) / 65536.0, ub = along(l, l.out + ms(tok::motion_saverWhoosh)) / 65536.0;
        double lo = std::min(ua, ub), hi = std::max(ua, ub), u0 = l.umin / 65536.0, u1 = l.umax / 65536.0;
        double m = u1 - u0 + l.t.st.px, per = l.period, top = l.count ? l.count - 1.0 : l.period ? 1e18 : 0.0;
        auto seen = [&](const G& g) {
            double x0 = g.ox + g.box.x0 + lo, x1 = g.ox + g.box.x1 + hi;
            if (per <= 0)
                return x0 < u1 + m && x1 > u0 - m;
            double a = s > 0 ? (x0 - u1 - m) / per : (u0 - m - x1) / per;
            double b = s > 0 ? (x1 - u0 + m) / per : (u1 + m - x0) / per;
            auto any = [&](double d, double c0, double c1) {
                return std::max(c0, std::floor(a - d) + 1) <= std::min(c1, std::ceil(b - d) - 1);
            };
            if (!l.brk_copy)
                return any(0, 0, top);
            double d = (lane_copy_off(l, l.brk_copy) - lane_copy_off(l, l.brk_copy - 1)) / per - 1;
            return any(0, 0, std::min(top, l.brk_copy - 1.0)) || any(d, l.brk_copy, top);
        };
        for (int p = 0; p < 2; p++) {
            Verse& w = l.w[p];
            if (!w.shaped)
                continue;
            int base = p ? l.t.cut : 0, cnt = (int)w.run.g.size(), last = -1;
            std::vector<char> keep((size_t)cnt, 0);
            for (int k = 0; k < cnt && base + k < (int)l.t.g.size(); k++) {
                if (w.box[(size_t)k].empty())
                    continue;
                bool in = seen(l.t.g[(size_t)(base + k)]);
                if (in && last >= 0 && keep[(size_t)last])
                    std::fill(keep.begin() + last + 1, keep.begin() + k, 1);
                keep[(size_t)k] = in;
                last = k;
            }
            Drop& dr = w.drop;
            for (int k = 0; k < cnt; k++) {
                if (keep[(size_t)k])
                    continue;
                dr.n++;
                const Rect& b = w.box[(size_t)k];
                if (b.empty())
                    continue;
                const GlyphRun::G& g = w.run.g[(size_t)k];
                int a = g.x64 + g.dx64 + 32, y = g.dy64 >> 6;
                int v0 = b.y0 * 64, v1 = b.y1 * 64, f = l.t.foot64[p];
                fonts_.glyph_vbox(g.face, l.t.st.px, (int)g.gid, v0, v1);
                v0 += y * 64;
                v1 += y * 64;
                int c1 = f != INT32_MAX && v1 > f && !cjk_cp(cp_at(w.s, g.byte)) ? std::max(v0, f) : v1;
                dr.lo = dr.ink ? std::min(dr.lo, a + 64 * b.x0) : a + 64 * b.x0;
                dr.hi = dr.ink ? std::max(dr.hi, a + 64 * b.x1) : a + 64 * b.x1;
                dr.y0 = dr.ink ? std::min(dr.y0, y + b.y0) : y + b.y0;
                dr.y1 = dr.ink ? std::max(dr.y1, y + b.y1) : y + b.y1;
                dr.f0 = dr.ink ? std::min(dr.f0, v0) : v0;
                dr.f1 = dr.ink ? std::max(dr.f1, v1) : v1;
                dr.c1 = dr.ink ? std::max(dr.c1, c1) : c1;
                dr.ink = true;
            }
            size_t o = 0;
            for (size_t k = 0; k < (size_t)cnt; k++)
                if (keep[k]) {
                    w.run.g[o] = w.run.g[k];
                    w.box[o++] = w.box[k];
                }
            w.run.g.resize(o);
            w.box.resize(o);
            w.run.g.shrink_to_fit();
            w.box.shrink_to_fit();
            w.lay.reset();
        }
        lay(l);
    }
    for (Verse& w : l.w)
        w.lay.reset();
}

void Saver::arrange(int64_t from)
{
    int64_t ns = prof::mono_ns(), steps = 0, most = 0, now = step_at_;
    int passes = 0;
    step_at_ = from > -kNever ? step_at_ : -kNever;
    int64_t p = pos_ ? pos_() : -1, len = scene_end() - scene_at_;
    cross_left_ = 0;
    for (Lane& l : lanes_) {
        l.redone = false;
        l.redo_cut = -1;
    }
    for (Lane& l : lanes_) {
        if (l.t0 <= from)
            continue;
        const Spec& sp = *l.spec;
        if (l.gave) {
            l.gave = false;
            l.skip = sp.src != Src::Art && l.t.g.empty();
        }
        if (from > -kNever) {
            l.t0 = std::max(scene_at_ + secs_ms(sp.in), from + 1);
            l.across = to_px(sp.across);
            l.span[0] = l.span[1] = Span{};
            l.kept = -1;
            l.cut_by = -1;
            l.cut_fell = false;
            lay(l);
            l.skip = sp.src != Src::Art && l.t.g.empty();
            if (!l.skip)
                place(l);
        }
        l.block = Blocker{};
        l.grow = 0;
        if (l.t.timed && p >= 0) {
            TextStyle st = l.t.st;
            st.weight = sp.src == Src::Time ? sp.w : sp.w2;
            int cell64 = fonts_.width64(st, "0"), colon64 = fonts_.width64(st, ":");
            int64_t q = p + len;
            int grow64 = p < 600000 && q >= 600000 ? cell64 : 0;
            grow64 += p < 3600000 && q >= 3600000 ? cell64 + colon64 : 0;
            l.grow = (grow64 + 63) >> 6;
        }
    }
    auto gaves = [&] {
        int g = 0;
        for (const Lane& l : lanes_)
            g += l.gave;
        return g;
    };
    for (int pass = 0; pass < 7; pass++) {
        std::vector<int> kept;
        for (const Lane& l : lanes_)
            kept.push_back(l.kept);
        int gave = gaves();
        pack(from);
        for (Lane& l : lanes_)
            if (l.t0 > from && !l.skip)
                place(l);
        open_cut(from);
        schedule(from);
        steps += glyph_steps_ + redo_steps_;
        most = std::max<int64_t>(most, glyph_steps_ + redo_steps_);
        passes++;
        bool cut = false;
        for (size_t i = 0; i < lanes_.size(); i++)
            cut = cut || lanes_[i].kept != kept[i];
        if ((!cut && gaves() == gave) || pass == 6)
            break;
        cross_left_ = 0;
        for (Lane& l : lanes_) {
            if (l.t0 <= from)
                continue;
            l.t0 = std::max(scene_at_ + secs_ms(l.spec->in), from + 1);
            l.across = to_px(l.spec->across);
            l.block = l.gave ? l.block : Blocker{};
            l.skip = (l.spec->src != Src::Art && l.t.g.empty()) || l.gave;
            if (!l.skip)
                place(l);
        }
    }
    most_ = (int)most;
    step_at_ = now;
    if (!log_info_on())
        return;
    int held = 0, unfit = 0;
    for (size_t i = 0; i < lanes_.size(); i++) {
        held += !lanes_[i].skip && lane_hold((int)i) > 0;
        unfit += lanes_[i].unfit;
    }
    log_info("funeos: saver arrange %s glyph steps %lld in %d passes, cap %d per pass, max pass %lld, holds %d, "
             "unfit %d, gave %d, %.1f ms\n",
             name(scene_), (long long)steps, passes, kGlyphSteps, (long long)most, held, unfit, gaves(),
             (prof::mono_ns() - ns) / 1e6);
}

void Saver::extent(const Lane& l, int c, double& e0, double& e1) const
{
    int s = l.spec->speed >= 0 ? 1 : -1;
    bool last = l.half && l.count && c == l.count - 1;
    int a = last && s > 0 ? l.t.ink0b : l.t.ink0, b = last && s < 0 ? l.t.ink1a : l.t.ink1;
    if (l.t.timed && !last) {
        a = std::min(a, l.t.tm0);
        b = std::max(b, l.t.tm1) + l.grow;
    }
    double off = -s * (double)lane_copy_off(l, c);
    e0 = a + off;
    e1 = b + off;
}

int64_t Saver::reach(const Lane& l, double target, bool strict) const
{
    int s = l.spec->speed >= 0 ? 1 : -1;
    auto ok = [&](int64_t t) {
        double p = s * (double)along(l, t) / 65536.0;
        return strict ? p > target : p >= target;
    };
    int64_t lo = l.t0, hi = std::max(l.t0, l.out);
    if (ok(lo))
        return lo;
    if (!ok(hi))
        return kNever;
    while (hi - lo > 1) {
        int64_t mid = lo + (hi - lo) / 2;
        (ok(mid) ? hi : lo) = mid;
    }
    return hi;
}

void Saver::window(const Lane& l, int64_t& a, int64_t& b) const
{
    a = l.t0;
    b = l.out;
    if (l.skip || (l.period && !l.count))
        return;
    int s = l.spec->speed >= 0 ? 1 : -1;
    double e0, e1;
    extent(l, std::max(l.count - 1, 0), e0, e1);
    int64_t t = reach(l, s > 0 ? l.umax / 65536.0 - e0 : e1 - l.umin / 65536.0, false);
    if (t != kNever)
        b = std::min(b, t);
}

void Saver::ref_window(const Lane& l, int64_t& a, int64_t& b) const
{
    window(l, a, b);
    int64_t cut = ((int64_t)kPortraitW << 16) - ((int64_t)kPortraitH << 16) * kRefW / kRefH;
    if (l.skip || l.spec->angle || (l.period && !l.count) || cut <= 0)
        return;
    int s = l.spec->speed >= 0 ? 1 : -1;
    double e0, e1, d = cut / 65536.0;
    extent(l, std::max(l.count - 1, 0), e0, e1);
    int64_t t = reach(l, s > 0 ? l.umax / 65536.0 - d - e0 : e1 - l.umin / 65536.0 - d, false);
    if (t != kNever)
        b = std::min(b, t);
}

int Saver::band_foot(const Lane& u, const Lane& d) const
{
    const Text& t = u.t;
    if (t.cap64 >= t.bottom64)
        return t.bottom64;
    std::vector<size_t> tails;
    for (size_t k = 0; k < t.g.size(); k++) {
        const G& g = t.g[k];
        int y0 = 0, y1 = 0;
        if (!g.box.empty() && fonts_.glyph_vbox(g.face, t.st.px, (int)g.gid, y0, y1) && g.oy * 64 + y1 > t.cap64)
            tails.push_back(k);
    }
    int64_t a = 0, b = 0;
    window(d, a, b);
    int s = u.spec->speed >= 0 ? 1 : -1, n = u.count ? u.count : u.period ? 255 : 1;
    double lo = u.umin / 65536.0, hi = u.umax / 65536.0;
    std::vector<Seg> on;
    for (int c = 0; c < n && !tails.empty(); c++) {
        size_t g0 = 0, g1 = 0;
        lane_copy_glyphs(u, c, t.g, g0, g1);
        bool seen = false;
        for (size_t k : tails) {
            if (k < g0 || k >= g1)
                continue;
            const G& g = t.g[k];
            double off = -s * (double)lane_copy_off(u, c), e0 = g.ox + g.box.x0 + off, e1 = g.ox + g.box.x1 + off;
            int64_t x = reach(u, s > 0 ? lo - e1 : e0 - hi, true);
            if (x == kNever)
                continue;
            seen = true;
            int64_t y = reach(u, s > 0 ? hi - e0 : e1 - lo, false);
            x = std::max(x, a);
            y = std::min(y == kNever ? u.out : y, b);
            if (y > x)
                on.push_back({x, y});
        }
        if (!seen && c != u.brk_copy - 1)
            break;
    }
    std::sort(on.begin(), on.end(), [](const Seg& p, const Seg& q) { return p.a < q.a; });
    int64_t sum = 0, end = -kNever;
    for (const Seg& g : on) {
        sum += std::max<int64_t>(0, g.b - std::max(g.a, end));
        end = std::max(end, g.b);
    }
    return sum <= secs_ms(tok::motion_saverPairBudget) ? t.cap64 : t.bottom64;
}

void Saver::runs_of(const Lane& l, int c, double v0, double v1, std::vector<std::pair<double, double>>& out) const
{
    out.clear();
    double off = -(l.spec->speed >= 0 ? 1 : -1) * (double)lane_copy_off(l, c);
    if (l.spec->src == Src::Art) {
        if (l.t.bottom > v0 && l.t.top < v1)
            out.push_back({off, l.t.ink1 + off});
        return;
    }
    size_t g0, g1;
    lane_copy_glyphs(l, c, l.t.g, g0, g1);
    bool open = false;
    double a = 0, b = 0;
    for (size_t k = g0; k < g1; k++) {
        const G& g = l.t.g[k];
        if (g.box.empty() || g.oy + g.box.y1 <= v0 || g.oy + g.box.y0 >= v1) {
            if (open)
                out.push_back({a + off, b + off});
            open = false;
            continue;
        }
        double x0 = g.ox + g.box.x0, x1 = g.ox + g.box.x1;
        if ((k >= (size_t)l.t.cut ? l.spec->src2 : l.spec->src) == Src::Time) {
            x0 = std::min(x0, (double)l.t.tm0);
            x1 = std::max(x1, (double)(l.t.tm1 + l.grow));
        }
        a = open ? std::min(a, x0) : x0;
        b = open ? std::max(b, x1) : x1;
        open = true;
    }
    if (open)
        out.push_back({a + off, b + off});
}

void Saver::occupy(const Lane& l, double r0, double r1, double v0, double v1, std::vector<Seg>& out) const
{
    out.clear();
    if (l.skip || (l.spec->src != Src::Art && l.t.g.empty()))
        return;
    int n = l.count ? l.count : l.period ? 255 : 1;
    std::vector<std::pair<double, double>> runs;
    std::vector<Seg> segs;
    for (int c = 0; c < n; c++)
        if (!copy_occupy(l, c, r0, r1, v0, v1, runs, segs))
            break;
    std::sort(segs.begin(), segs.end(), [](const Seg& p, const Seg& q) { return p.a < q.a; });
    for (const Seg& g : segs) {
        if (!out.empty() && g.a <= out.back().b)
            out.back().b = std::max(out.back().b, g.b);
        else
            out.push_back(g);
    }
    occupy_calls_++;
}

bool Saver::copy_occupy(const Lane& l, int c, double r0, double r1, double v0, double v1,
                        std::vector<std::pair<double, double>>& runs, std::vector<Seg>& out) const
{
    int s = l.spec->speed >= 0 ? 1 : -1;
    double gap = px_of(tok::saverCrossGap);
    occupy_copies_++;
    runs_of(l, c, v0 - gap, v1 + gap, runs);
    bool any = false;
    for (const std::pair<double, double>& e : runs) {
        double lo = s > 0 ? r0 - gap - e.second : e.first - r1 - gap;
        double hi = s > 0 ? r1 + gap - e.first : e.second - r0 + gap;
        int64_t a = reach(l, lo, true);
        if (a == kNever)
            continue;
        any = true;
        int64_t b = reach(l, hi, false);
        b = b == kNever ? l.out : b;
        if (b > a)
            out.push_back({a, b});
    }
    return any || (runs.empty() && c == l.brk_copy - 1);
}

bool Saver::region(const Lane& a, const Lane& b, Need& v) const
{
    Axes fa = axes_of(a.spec->angle, a.ox, a.oy), fb = axes_of(b.spec->angle, b.ox, b.oy);
    double ca = fa.ox * fa.nx + fa.oy * fa.ny, cb = fb.ox * fb.nx + fb.oy * fb.ny;
    double va[2] = {ca + a.t.top, ca + a.t.bottom}, vb[2] = {cb + b.t.top, cb + b.t.bottom};
    Poly p;
    for (int k = 0; k < 4; k++) {
        double s = va[k == 1 || k == 2], q = vb[k >= 2];
        p.push_back({s * fa.nx + q * fb.nx, s * fa.ny + q * fb.ny});
    }
    clip_half(p, false, 0, false);
    clip_half(p, false, kPortraitW, true);
    clip_half(p, true, 0, false);
    clip_half(p, true, kPortraitH, true);
    if (p.empty())
        return false;
    v.ry0 = v.rk0 = v.ryv0 = v.rkv0 = 1e18;
    v.ry1 = v.rk1 = v.ryv1 = v.rkv1 = -1e18;
    for (const std::pair<double, double>& q : p) {
        double ua = fa.u(q.first, q.second), ub = fb.u(q.first, q.second);
        double wa = fa.v(q.first, q.second), wb = fb.v(q.first, q.second);
        v.ry0 = std::min(v.ry0, ua);
        v.ry1 = std::max(v.ry1, ua);
        v.rk0 = std::min(v.rk0, ub);
        v.rk1 = std::max(v.rk1, ub);
        v.ryv0 = std::min(v.ryv0, wa);
        v.ryv1 = std::max(v.ryv1, wa);
        v.rkv0 = std::min(v.rkv0, wb);
        v.rkv1 = std::max(v.rkv1, wb);
    }
    return v.ry1 > v.ry0 && v.rk1 > v.rk0;
}

int64_t Saver::latest(const Lane& l) const
{
    double v = std::abs(px_of(l.spec->speed));
    int64_t chord = v > 0 ? (int64_t)std::ceil((l.umax - l.umin) / 65536.0 / v * 1000) : 0;
    return scene_end() - chord;
}

int64_t Saver::bound(const Lane& l) const { return std::max<int64_t>(0, latest(l) - l.t0); }

bool Saver::fast(const Lane& a, const Lane& b) const
{
    if ((a.spec->speed >= 0) == (b.spec->speed >= 0))
        return false;
    auto len = [this](const Lane& l, double v) {
        double w = l.t.ink1 - l.t.ink0;
        return l.count ? w + (double)lane_copy_off(l, l.count - 1) : l.period ? w + v * (l.out - l.t0) / 1000.0 : w;
    };
    double va = std::abs(px_of(a.spec->speed)), vb = std::abs(px_of(b.spec->speed));
    double chord = (a.umax - a.umin) / 65536.0;
    return va + vb > 0 && (len(a, va) + len(b, vb) + chord) * 1000 / (va + vb) <= secs_ms(tok::motion_saverPass);
}

int Saver::clears(const Lane& k, double r0, double r1, double v0, double v1, int64_t by, int64_t& len64) const
{
    len64 = 0;
    if (k.spec->src == Src::Art || (k.period && !k.count))
        return 0;
    int s = k.spec->speed >= 0 ? 1 : -1, n = (int)k.t.g.size(), keep = 0, x0 = INT32_MAX, x1 = INT32_MIN;
    double gap = px_of(tok::saverCrossGap), off = -s * (double)lane_copy_off(k, std::max(k.count - 1, 0));
    for (int i = 0; i < n; i++) {
        const G& g = k.t.g[(size_t)(s > 0 ? n - 1 - i : i)];
        if (!g.box.empty()) {
            double target = s > 0 ? r1 + gap - (g.ox + g.box.x0 + off) : g.ox + g.box.x1 + off - r0 + gap;
            if (g.oy + g.box.y1 > v0 - gap && g.oy + g.box.y0 < v1 + gap && reach(k, target, false) > by)
                break;
            x0 = std::min(x0, g.ox + g.box.x0);
            x1 = std::max(x1, g.ox + g.box.x1);
        }
        keep++;
    }
    len64 = x1 > x0 ? (int64_t)(x1 - x0) * 64 : 0;
    return keep;
}

bool Saver::boundary(const Lane& l, const std::vector<G>& g, int cut, int at, bool word) const
{
    if (at <= 0 || at >= (int)g.size())
        return false;
    if (at == cut)
        return true;
    Src src = at > cut ? l.spec->src2 : l.spec->src;
    if (src == Src::Time)
        return false;
    std::string s = src_text(l, at > cut ? 1 : 0, std::string());
    const G &a = g[(size_t)at - 1], &b = g[(size_t)at];
    if (a.byte == b.byte)
        return false;
    uint32_t ca = cp_at(s, a.byte), cb = cp_at(s, b.byte);
    if (word)
        return blank_cp(ca) || blank_cp(cb) || (cjk_cp(ca) && cjk_cp(cb));
    return !mark_cp(cb) && ca != 0x200D;
}

void Saver::keep_glyphs(Lane& l, const std::vector<G>& g, int cut, const Span* base, int k0, int k1)
{
    int n = (int)g.size();
    for (int p = 0; p < 2; p++) {
        int pa = p ? cut : 0, pb = p ? n : cut, a = std::max(k0, pa), b = std::min(k1, pb);
        if (a >= b) {
            l.span[p] = Span{0, 0};
            continue;
        }
        l.span[p].b0 = a > pa ? g[(size_t)a].byte : base[p].b0;
        l.span[p].b1 = b < pb ? g[(size_t)b].byte : base[p].b1;
    }
    lay(l);
    l.skip = l.spec->src != Src::Art && l.t.g.empty();
    if (!l.skip)
        place(l);
}

int Saver::anchor() const
{
    bool diag = false;
    for (const Lane& l : lanes_)
        diag = diag || (!l.skip && turned(l.spec->angle));
    int a = -1;
    for (size_t i = 0; i < lanes_.size(); i++) {
        const Spec& sp = *lanes_[i].spec;
        if (lanes_[i].skip || sp.src == Src::Art || sp.angle == 90 || turned(sp.angle) != diag)
            continue;
        if (a < 0) {
            a = (int)i;
            continue;
        }
        const Spec& as = *lanes_[(size_t)a].spec;
        bool g = sp.size >= tok::saverGiantCjk, ag = as.size >= tok::saverGiantCjk;
        if (diag ? !ag && (g || sp.size > as.size) : sp.size > as.size)
            a = (int)i;
    }
    return a;
}

void Saver::open_cut(int64_t from)
{
    int f = -1;
    for (size_t i = 0; i < lanes_.size(); i++) {
        const Lane& l = lanes_[i];
        if (!l.skip && l.spec->angle != 90 && (f < 0 || l.spec->in < lanes_[(size_t)f].spec->in))
            f = (int)i;
    }
    if (f < 0 || lanes_[(size_t)f].t0 <= from)
        return;
    int64_t lim = secs_ms(tok::motion_saverOpenHold);
    auto held = [&](int only) {
        std::vector<Need> v;
        for (size_t k = 0; k < lanes_.size(); k++) {
            Need nd;
            nd.k = (int)k;
            nd.kind = kP1;
            if ((only < 0 || (size_t)only == k) && !lanes_[k].skip && lanes_[k].spec->angle == 90 &&
                region(lanes_[(size_t)f], lanes_[k], nd))
                v.push_back(nd);
        }
        return v.empty() ? (int64_t)0 : settle(f, v, kNever, false);
    };
    if (held(-1) <= lim)
        return;
    std::vector<std::pair<int64_t, size_t>> order;
    for (size_t v = 0; v < lanes_.size(); v++) {
        const Lane& V = lanes_[v];
        if (!V.skip && V.spec->angle == 90 && V.spec->src != Src::Art && V.t0 > from)
            order.push_back({-held((int)v), v});
    }
    std::sort(order.begin(), order.end());
    for (const std::pair<int64_t, size_t>& o : order) {
        if (held(-1) <= lim)
            break;
        Lane& V = lanes_[o.second];
        std::vector<G> full = V.t.g;
        int fcut = V.t.cut, n = (int)full.size();
        Span base[2] = {V.span[0], V.span[1]};
        std::vector<int> at;
        int i0 = 0;
        while (i0 < n && !kept_letter(V, i0, i0 + 1))
            i0++;
        for (int k = i0 + 1; k < n; k++)
            if (boundary(V, full, fcut, k, true) && time_kept(V, 0, k, n, fcut))
                at.push_back(k);
        int lo = -1, hi = (int)at.size();
        while (hi - lo > 1) {
            int mid = (lo + hi) / 2;
            keep_glyphs(V, full, fcut, base, 0, at[(size_t)mid]);
            (held(-1) <= lim ? lo : hi) = mid;
        }
        int k = lo >= 0 ? at[(size_t)lo] : at.empty() ? n : at[0];
        while (k > 1 && full[(size_t)k - 1].box.empty())
            k--;
        keep_glyphs(V, full, fcut, base, 0, k);
        V.kept = k < n ? k : V.kept;
    }
}

void Saver::pack(int64_t from)
{
    size_t n = lanes_.size();
    std::vector<int64_t> tn(n);
    auto text = [&](size_t i) { return lanes_[i].spec->src != Src::Art; };
    auto moves = [&](size_t i) { return !lanes_[i].skip && lanes_[i].t0 > from; };
    for (size_t i = 0; i < n; i++)
        tn[i] = to_px(lanes_[i].spec->across);
    std::vector<size_t> up;
    for (size_t i = 0; i < n; i++)
        if (!lanes_[i].skip && lanes_[i].spec->angle == 90 && text(i))
            up.push_back(i);
    std::sort(up.begin(), up.end(), [&](size_t x, size_t y) { return tn[x] != tn[y] ? tn[x] < tn[y] : x < y; });
    if (up.size() >= 2 && moves(up[1])) {
        const Lane& I = lanes_[up[0]];
        Lane& O = lanes_[up[1]];
        int64_t gap = O.across - I.across + (int64_t)(I.t.top - O.t.bottom) * kOne;
        if (gap < kOne)
            O.across += kOne - gap;
    }
    int a = anchor();
    if (a < 0 || !turned(lanes_[(size_t)a].spec->angle))
        return;
    int axis = lanes_[(size_t)a].spec->angle;
    auto nominal = [&](size_t i, int64_t& t, int64_t& b) {
        const Lane& L = lanes_[i];
        int64_t base = L.across - (L.spec->top ? (int64_t)L.t.top * kOne : 0);
        t = base + (int64_t)L.t.top * kOne;
        b = base + (int64_t)L.t.bottom * kOne;
        if (!text(i))
            return;
        bool digits = L.spec->size == tok::saverDigits || L.spec->size == tok::saverGiantDigits;
        TextStyle st = part_style(*L.spec, digits && L.spec->src2 == Src::Time ? 1 : 0, cjk_);
        GlyphRun h = fonts_.run(st, digits || L.spec->src == Src::Time ? "0" : "H", Dir::Auto);
        int y0 = 0, y1 = 0;
        if (!h.g.empty() && fonts_.glyph_vbox(h.g[0].face, st.px, (int)h.g[0].gid, y0, y1))
            t = base + (int64_t)y0 * 1024;
        b = base;
    };
    int64_t lim = (int64_t)((kPortraitW + kPortraitH) / (2 * std::sqrt(2.0)) * kOne), lo = 0, hi = 0, sh = 0;
    int64_t tlo = 0, thi = 0;
    bool any = false, seen = false, fixed = false;
    for (size_t i = 0; i < n; i++) {
        if (lanes_[i].skip || lanes_[i].spec->angle != axis)
            continue;
        fixed = fixed || !moves(i);
        int64_t t = 0, b = 0;
        nominal(i, t, b);
        lo = any ? std::min(lo, t) : t;
        hi = any ? std::max(hi, b) : b;
        any = true;
        if (!text(i))
            continue;
        tlo = seen ? std::min(tlo, t) : t;
        thi = seen ? std::max(thi, b) : b;
        seen = true;
    }
    if (seen && !fixed && thi > lim)
        sh = -std::min(thi - lim, std::max<int64_t>(0, lo + lim));
    else if (seen && !fixed && tlo < -lim)
        sh = std::min(-lim - tlo, std::max<int64_t>(0, lim - hi));
    for (size_t i = 0; i < n && sh; i++)
        if (!lanes_[i].skip && lanes_[i].spec->angle == axis)
            lanes_[i].across += sh;
}

void Saver::spans_of(int y, const Need& nd, std::vector<Seg>& ys, std::vector<Seg>& ks) const
{
    const Lane &Y = lanes_[(size_t)y], &K = lanes_[(size_t)nd.k];
    ys.clear();
    ks.clear();
    if (K.skip || (K.spec->src != Src::Art && K.t.g.empty()))
        return;
    if (nd.kind >= kP3) {
        int64_t a, b;
        window(Y, a, b);
        ys.push_back({a, b});
        window(K, a, b);
        ks.push_back({a, b});
        return;
    }
    occupy(Y, nd.ry0, nd.ry1, nd.ryv0, nd.ryv1, ys);
    occupy(K, nd.rk0, nd.rk1, nd.rkv0, nd.rkv1, ks);
}

bool Saver::lane_spans(int y, int k, std::vector<std::pair<int64_t, int64_t>>& ys,
                       std::vector<std::pair<int64_t, int64_t>>& ks) const
{
    ys.clear();
    ks.clear();
    Need nd;
    nd.k = k;
    nd.kind = kP2;
    if (!has(y) || !has(k) || !region(lanes_[(size_t)y], lanes_[(size_t)k], nd))
        return false;
    std::vector<Seg> a, b;
    spans_of(y, nd, a, b);
    for (const Seg& s : a)
        ys.push_back({s.a - scene_at_, s.b - scene_at_});
    for (const Seg& s : b)
        ks.push_back({s.a - scene_at_, s.b - scene_at_});
    return true;
}

int64_t Saver::lane_copy_off(const Lane& l, int c) const
{
    return l.brk_copy && c >= l.brk_copy ? l.brk_start + (int64_t)(c - l.brk_copy) * l.period : (int64_t)c * l.period;
}

void Saver::lane_copy_glyphs(const Lane& l, int c, const std::vector<G>& v, size_t& g0, size_t& g1) const
{
    glyphs_of(l, c, v, g0, g1);
    if (!l.brk_copy || c != l.brk_copy - 1 || &v != &l.t.g)
        return;
    size_t keep = std::min(v.size(), (size_t)std::max(l.brk_keep, 0));
    if (l.spec->speed >= 0)
        g0 = std::max(g0, v.size() - keep);
    else
        g1 = std::min(g1, keep);
    g1 = std::max(g0, g1);
}

void Saver::lane_copy_range(const Lane& l, int64_t t, int& c0, int& c1) const
{
    c0 = c1 = 0;
    if (!l.period)
        return;
    int64_t pu = along(l, t), per = (int64_t)l.period * kOne;
    bool fwd = l.spec->speed >= 0;
    int64_t lo = fwd ? pu + ((int64_t)l.t.ink0 * kOne) - l.umax : l.umin - pu - ((int64_t)l.t.ink1 * kOne);
    int64_t hi = fwd ? pu + ((int64_t)l.t.ink1 * kOne) - l.umin : l.umax - pu - ((int64_t)l.t.ink0 * kOne);
    auto span = [&](int64_t d, int& a, int& b) {
        a = (int)std::max<int64_t>(0, (lo - d) / per);
        b = (int)std::max<int64_t>(a, std::min<int64_t>((hi - d) / per + 1, a + 255));
    };
    span(0, c0, c1);
    int k = l.brk_copy;
    int64_t add = brk_add(l);
    if (k && add && (c1 >= k || add < 0)) {
        int s0, s1;
        span(add * kOne, s0, s1);
        s0 = std::max(s0, k);
        c1 = std::min(c1, k - 1);
        if (c0 > c1 && s0 > s1) {
            c0 = k - 1;
            c1 = k;
        } else if (s0 <= s1) {
            c0 = c0 <= c1 ? c0 : s0;
            c1 = s1;
        }
    }
    if (l.count)
        c1 = std::min(c1, l.count - 1);
}

bool Saver::kept_letter(const Lane& l, int g0, int g1) const
{
    g0 = std::max(g0, 0);
    g1 = std::min(g1, (int)l.t.g.size());
    std::string s[2];
    for (int p = 0; p < 2; p++)
        if (g0 < g1 && (p ? g1 > l.t.cut : g0 < l.t.cut))
            s[p] = src_text(l, p, l.time);
    for (int k = g0; k < g1; k++)
        if (letter_cp(cp_at(s[k >= l.t.cut], l.t.g[(size_t)k].byte)))
            return true;
    return false;
}

int64_t Saver::break_edge(const Lane& l, int copy, int keep) const
{
    int n = (int)l.t.g.size();
    bool fwd = l.spec->speed >= 0;
    int64_t off = (fwd ? -1 : 1) * lane_copy_off(l, copy - 1), e = fwd ? INT64_MAX : INT64_MIN;
    for (int k = fwd ? n - keep : 0; k < (fwd ? n : keep); k++) {
        int x0 = 0, x1 = 0;
        glyph_span(l, k, x0, x1);
        if (!l.t.g[(size_t)k].box.empty())
            e = fwd ? std::min<int64_t>(e, x0 + off) : std::max<int64_t>(e, x1 + off);
    }
    return e;
}

void Saver::glyph_span(const Lane& l, int k, int& x0, int& x1) const
{
    const G& g = l.t.g[(size_t)k];
    x0 = g.ox + g.box.x0;
    x1 = g.ox + g.box.x1;
    if ((k >= l.t.cut ? l.spec->src2 : l.spec->src) == Src::Time) {
        x0 = std::min(x0, l.t.tm0);
        x1 = std::max(x1, l.t.tm1 + l.grow);
    }
}

bool Saver::time_kept(const Lane& l, int k0, int k1, int n, int cut) const
{
    n = n < 0 ? (int)l.t.g.size() : n;
    cut = cut < 0 ? l.t.cut : cut;
    bool t0 = l.spec->src == Src::Time, t1 = l.spec->src2 == Src::Time;
    int a = t0 ? 0 : cut, b = t0 ? cut : n;
    return !time_keep_ || (!t0 && !t1) || a >= b || (k0 <= a && b <= k1);
}

bool Saver::kept_cp(uint32_t c) { return letter_cp(c); }

int64_t Saver::brk_add(const Lane& l) const { return l.brk_copy ? l.brk_start - (int64_t)l.brk_copy * l.period : 0; }

void Saver::carry_break(Lane& l, int copy, int keep, int n0, int64_t edge, int64_t start)
{
    int n = (int)l.t.g.size();
    if (copy < 1 || l.skip || l.spec->src == Src::Art || !l.period || l.count || !n)
        return;
    bool fwd = l.spec->speed >= 0, t0 = l.spec->src == Src::Time, timed = t0 || l.spec->src2 == Src::Time;
    int a = t0 ? 0 : l.t.cut, b = t0 ? l.t.cut : n, least = !time_keep_ || !timed || a >= b ? 0 : fwd ? n - a : b;
    int64_t gap = std::max(0, l.period - (l.t.ink1 - l.t.ink0));
    start = std::max(start, (int64_t)(keep >= n0 ? copy : copy - 1) * l.period);
    if (keep >= n0) {
        keep = n;
    } else {
        int64_t lead = fwd ? l.t.ink1 - start : l.t.ink0 + start;
        edge = fwd ? std::max(edge, lead + gap) : std::min(edge, lead - gap);
        std::string s[2] = {src_text(l, 0, l.time), src_text(l, 1, l.time)};
        int64_t off = (fwd ? -1 : 1) * lane_copy_off(l, copy - 1), e = fwd ? INT64_MAX : INT64_MIN;
        bool letter = false;
        keep = 0;
        for (int k = 1; k <= n; k++) {
            int at = fwd ? n - k : k - 1, x0 = 0, x1 = 0;
            const G& g = l.t.g[(size_t)at];
            glyph_span(l, at, x0, x1);
            if (!g.box.empty())
                e = fwd ? std::min<int64_t>(e, x0 + off) : std::max<int64_t>(e, x1 + off);
            if (fwd ? e < edge : e > edge)
                break;
            letter = letter || letter_cp(cp_at(s[at >= l.t.cut], g.byte));
            if (k >= least &&
                (k == n || (letter && !g.box.empty() && boundary(l, l.t.g, l.t.cut, fwd ? n - k : k, true))))
                keep = k;
        }
        if (keep < least) {
            keep = least;
            int64_t kept = break_edge(l, copy, keep);
            start = std::max(start, fwd ? l.t.ink1 + gap - kept : kept + gap - l.t.ink0);
            if (start - (int64_t)copy * l.period > l.period)
                return;
        }
    }
    l.brk_copy = copy;
    l.brk_keep = keep;
    l.brk_edge = edge;
    l.brk_start = start;
}

bool Saver::lane_spans(int y, int k, Spans& out) const
{
    out = Spans{};
    if (!has(y) || !has(k) || y == k)
        return false;
    const Lane& K = lanes_[(size_t)k];
    Need nd;
    nd.k = k;
    nd.kind = kP2;
    if (!region(lanes_[(size_t)y], K, nd))
        return false;
    out.u0 = nd.rk0;
    out.u1 = nd.rk1;
    out.v0 = nd.rkv0;
    out.v1 = nd.rkv1;
    out.ox = K.ox / 65536.0;
    out.oy = K.oy / 65536.0;
    std::vector<Seg> ys, ks;
    spans_of(y, nd, ys, ks);
    for (const Seg& g : ks)
        out.all.push_back({-1, g.a, g.b});
    if (K.skip || (K.spec->src != Src::Art && K.t.g.empty()))
        return true;
    int n = K.count ? K.count : K.period ? 255 : 1;
    std::vector<std::pair<double, double>> runs;
    for (int c = 0; c < n; c++) {
        ks.clear();
        bool more = copy_occupy(K, c, nd.rk0, nd.rk1, nd.rkv0, nd.rkv1, runs, ks);
        for (const Seg& g : ks)
            out.each.push_back({c, g.a, g.b});
        if (!more)
            break;
    }
    return true;
}

Saver::Break Saver::lane_break(int i) const
{
    if (!has(i))
        return Break{};
    const Lane& l = lanes_[(size_t)i];
    return Break{l.brk_copy, l.brk_keep, (int)brk_add(l)};
}

bool Saver::try_break(int i, int copy, int keep, int add)
{
    if (!has(i))
        return false;
    Lane& l = lanes_[(size_t)i];
    int n = (int)l.t.g.size();
    bool fwd = l.spec->speed >= 0;
    if (l.skip || l.spec->src == Src::Art || !l.period || l.count || l.brk_copy || copy < 1 || keep < 1 ||
        keep > n || add < 0 || add > l.period)
        return false;
    if (keep < n && (fwd ? l.t.g[(size_t)(n - keep)] : l.t.g[(size_t)keep - 1]).box.empty())
        return false;
    if (keep < n && (!kept_letter(l, fwd ? n - keep : 0, fwd ? n : keep) ||
                     !time_kept(l, fwd ? n - keep : 0, fwd ? n : keep) ||
                     !boundary(l, l.t.g, l.t.cut, fwd ? n - keep : keep, true)))
        return false;
    if (lane_in(l, step_at_)) {
        int c0, c1;
        lane_copy_range(l, step_at_, c0, c1);
        if (c1 >= (keep < n ? copy - 1 : copy))
            return false;
    }
    l.brk_copy = copy;
    l.brk_keep = keep;
    l.brk_edge = break_edge(l, copy, keep);
    l.brk_start = (int64_t)copy * l.period + add;
    return true;
}

void Saver::undo_break(int i)
{
    if (!has(i))
        return;
    Lane& l = lanes_[(size_t)i];
    l.brk_copy = l.brk_keep = 0;
    l.brk_edge = l.brk_start = 0;
}

bool Saver::touches_ok(int y, const Need& nd, Probe* pr) const
{
    const Lane &Y = lanes_[(size_t)y], &K = lanes_[(size_t)nd.k];
    std::vector<Seg> ys, ks, on;
    spans_of(y, nd, ys, ks);
    for (const Seg& s : ys)
        for (const Seg& k : ks) {
            int64_t a = std::max(s.a, k.a) - kGridMs, b = std::min({s.b, k.b, Y.out, K.out}) + kGridMs;
            if (a < b)
                on.push_back({a, b});
        }
    std::sort(on.begin(), on.end(), [](const Seg& p, const Seg& q) { return p.a < q.a; });
    bool tile = nd.kind == kP2 && (Y.spec->src == Src::Art || K.spec->src == Src::Art);
    double gap = px_of(tok::saverCrossGap), touch = px_of(tile ? tok::saverTileTouch : tok::saverTouch);
    int64_t most = tile           ? secs_ms(tok::motion_saverTileTouch) - kGridMs
                   : nd.kind == kP2 ? (kCrossFrames - 1) * kGridMs
                                    : secs_ms(tok::motion_saverPass) - kGridMs;
    int64_t budget = secs_ms(tile ? tok::motion_saverTileTouch : tok::motion_saverPairBudget) - kGridMs, run = 0,
            total = 0, last = -kNever;
    std::vector<Box> by, bk;
    std::vector<Quad> q;
    for (const Seg& s : on) {
        int64_t t = scene_at_ + std::max<int64_t>(0, (s.a - scene_at_ + kGridMs - 1) / kGridMs) * kGridMs;
        for (t = std::max(t, last + kGridMs); t <= s.b; t += kGridMs) {
            if (pr && pr->steps >= pr->left) {
                pr->capped = true;
                return false;
            }
            if (pr)
                pr->steps++;
            if (t > last + kGridMs)
                run = 0;
            last = t;
            boxes(Y, t, Y.spec->angle, Y.ox, Y.oy, by, q);
            boxes(K, t, Y.spec->angle, Y.ox, Y.oy, bk, q);
            bool shared = false;
            double thick = 0, dist = 1e18;
            for (const Box& p : by)
                for (const Box& q : bk) {
                    double w = std::min(p.u1, q.u1) - std::max(p.u0, q.u0);
                    double h = std::min(p.v1, q.v1) - std::max(p.v0, q.v0);
                    if (w > 0 && h > 0) {
                        shared = true;
                        thick = std::max(thick, nd.kind == kP2 ? std::min(w, h) : h);
                    }
                    dist = std::min(dist, std::hypot(std::max(0.0, -w), std::max(0.0, -h)));
                }
            if (shared && pr && pr->at0 && (pr->contact < 0 || t - scene_at_ < pr->contact))
                pr->contact = t - scene_at_;
            if (shared && pr && pr->at0 && nd.kind == kP2)
                pr->thick = std::max(pr->thick, thick);
            if (nd.kind == kP1 && (shared || dist < gap))
                return false;
            if (nd.kind == kP3Tile && shared)
                return false;
            if (nd.kind == kP1 || nd.kind == kP3Tile)
                continue;
            if (shared && thick > (tile ? touch : touch - 1))
                return false;
            run = shared ? run + kGridMs : 0;
            total += shared ? kGridMs : 0;
            if (pr && pr->at0 && nd.kind == kP2) {
                pr->run = std::max(pr->run, run);
                pr->total = std::max(pr->total, total);
            }
            if (run > most || total > budget)
                return false;
        }
    }
    return true;
}

int64_t Saver::settle(int y, const std::vector<Need>& v, int64_t cap, bool glyphs, Probe* pr,
                      std::unordered_map<uint64_t, bool>* seen)
{
    Lane& Y = lanes_[(size_t)y];
    size_t m = v.size();
    std::vector<std::vector<Seg>> ys(m), ks(m);
    for (size_t j = 0; j < m; j++)
        spans_of(y, v[j], ys[j], ks[j]);
    std::vector<int64_t> cand{0};
    for (size_t j = 0; j < m; j++)
        for (const Seg& k : ks[j])
            for (const Seg& s : ys[j])
                if (k.b > s.a && k.b - s.a <= cap)
                    cand.push_back(k.b - s.a);
    std::sort(cand.begin(), cand.end());
    cand.erase(std::unique(cand.begin(), cand.end()), cand.end());
    int64_t t0 = Y.t0;
    for (int64_t d : cand) {
        bool ok = true;
        for (size_t j = 0; j < m && ok; j++) {
            bool clear = true;
            for (const Seg& s : ys[j]) {
                int64_t a = s.a + d, b = std::min(s.b + d, Y.out);
                for (const Seg& k : ks[j])
                    clear = clear && !(a < b && a < k.b && k.a < b);
            }
            if (!clear && glyphs) {
                uint64_t key = (uint64_t)j << 32 | (uint32_t)d;
                auto at = seen ? seen->find(key) : std::unordered_map<uint64_t, bool>::iterator{};
                if (seen && at != seen->end()) {
                    clear = at->second;
                } else {
                    Y.t0 = t0 + d;
                    if (pr)
                        pr->at0 = d == 0;
                    clear = touches_ok(y, v[j], pr);
                    Y.t0 = t0;
                    if (seen && !(pr && pr->capped))
                        (*seen)[key] = clear;
                }
            }
            ok = clear;
        }
        if (ok)
            return d;
    }
    return kNever;
}

Saver::Blocker Saver::blame(int y, const std::vector<Need>& v, int64_t by)
{
    Blocker r;
    int64_t worst = 0;
    const Need* w = nullptr;
    for (const Need& nd : v) {
        int64_t d = settle(y, {nd}, kNever, false);
        if (d > worst) {
            worst = d;
            w = &nd;
        }
    }
    if (!w)
        return r;
    const Lane& K = lanes_[(size_t)w->k];
    bool p3 = w->kind >= kP3;
    r.lane = w->k;
    r.keep = p3 ? clears(K, K.umin / 65536.0, K.umax / 65536.0, -1e18, 1e18, by, r.len64)
                : clears(K, w->rk0, w->rk1, w->rkv0, w->rkv1, by, r.len64);
    return r;
}

int Saver::pick_cut(const Lane& K, const std::vector<G>& full, int fcut, int most, int least) const
{
    int n = (int)full.size();
    bool fwd = K.spec->speed >= 0;
    int pick = 0;
    for (int word = 1; word >= least && !pick; word--)
        for (int k = std::min(most, n - 1); k >= 1 && !pick; k--)
            if (boundary(K, full, fcut, fwd ? n - k : k, word) && kept_letter(K, fwd ? n - k : 0, fwd ? n : k) &&
                time_kept(K, fwd ? n - k : 0, fwd ? n : k, n, fcut))
                pick = k;
    while (pick > 0 && full[(size_t)(fwd ? n - pick : pick - 1)].box.empty())
        pick--;
    if (pick && (!kept_letter(K, fwd ? n - pick : 0, fwd ? n : pick) ||
                 !time_kept(K, fwd ? n - pick : 0, fwd ? n : pick, n, fcut)))
        pick = 0;
    return pick;
}

int Saver::lane_pick_cut(int i, int most, int least) const
{
    return has(i) ? pick_cut(lanes_[(size_t)i], lanes_[(size_t)i].t.g, lanes_[(size_t)i].t.cut, most, least) : 0;
}

int64_t Saver::cut_blocker(int y, const std::vector<Need>& v, int64_t cap, int64_t from, int least, bool search)
{
    if (!cut_)
        return kNever;
    Lane& Y = lanes_[(size_t)y];
    Y.block = blame(y, v, scene_at_ + secs_ms(Y.spec->in));
    if (Y.block.lane < 0)
        return kNever;
    Lane& K = lanes_[(size_t)Y.block.lane];
    if (K.spec->src == Src::Art || K.t0 <= from || (K.period && !K.count) || K.t.g.size() < 2)
        return kNever;
    std::vector<G> full = K.t.g;
    int fcut = K.t.cut, n = (int)full.size();
    Span base[2] = {K.span[0], K.span[1]};
    bool fwd = K.spec->speed >= 0;
    auto keep = [&](int k) { keep_glyphs(K, full, fcut, base, fwd ? n - k : 0, fwd ? n : k); };
    auto choose = [&](int most, int least) { return pick_cut(K, full, fcut, most, least); };
    search = search && cap > 0;
    int pick = search ? 0 : choose(Y.block.keep, least);
    int64_t chose = -1;
    bool fell = false;
    if (!pick && cap > 0) {
        int lane = Y.block.lane;
        auto keep_by = [&](int64_t by) {
            Blocker b = blame(y, v, by);
            return b.lane == lane ? b.keep : 0;
        };
        auto works = [&](int p, bool lead) {
            keep(p);
            int64_t d = settle(y, v, cap, false);
            bool ok = d != kNever;
            if (ok && lead) {
                Y.t0 += d;
                ok = leads(y, lane);
                Y.t0 -= d;
            }
            keep(n);
            return ok;
        };
        int64_t by = Y.t0 + cap;
        int kk = keep_by(by);
        while (kk >= 1 && !pick) {
            int p = choose(kk, 1);
            if (p && works(p, true)) {
                pick = p;
                chose = by;
                break;
            }
            if (keep_by(Y.t0) >= kk)
                break;
            int64_t lo = Y.t0, hi = by;
            while (hi - lo > kGridMs) {
                int64_t mid = lo + (hi - lo) / 2;
                (keep_by(mid) < kk ? lo : hi) = mid;
            }
            by = lo;
            kk = keep_by(by);
        }
        if (!pick && search)
            pick = choose(Y.block.keep, least);
        for (int p = 1; !pick && p < n; p++)
            if (choose(p, 1) == p && works(p, false)) {
                pick = p;
                fell = true;
            }
    }
    if (!pick)
        return kNever;
    keep(pick);
    int64_t d = settle(y, v, cap, false);
    if (d == kNever) {
        keep(n);
        return kNever;
    }
    int x0 = INT32_MAX, x1 = INT32_MIN;
    for (int i = fwd ? n - pick : 0; i < (fwd ? n : pick); i++)
        if (!full[(size_t)i].box.empty()) {
            x0 = std::min(x0, full[(size_t)i].ox + full[(size_t)i].box.x0);
            x1 = std::max(x1, full[(size_t)i].ox + full[(size_t)i].box.x1);
        }
    K.kept = pick;
    K.cut_by = chose < 0 ? -1 : chose - scene_at_;
    K.cut_fell = fell;
    Y.block.keep = pick;
    Y.block.len64 = x1 > x0 ? (int64_t)(x1 - x0) * 64 : 0;
    return d;
}

bool Saver::leads(int y, int skip) const
{
    const Lane& Y = lanes_[(size_t)y];
    int a = anchor();
    if (a < 0 || !turned(Y.spec->angle) || Y.spec->angle != -lanes_[(size_t)a].spec->angle)
        return true;
    for (size_t m = 0; m < lanes_.size(); m++) {
        const Lane& M = lanes_[m];
        Need nd;
        if ((int)m == skip || M.skip || M.spec->src == Src::Art || M.t.g.empty() || M.spec->angle != -Y.spec->angle ||
            !region(Y, M, nd))
            continue;
        std::vector<Seg> sy, sm;
        occupy(Y, nd.ry0, nd.ry1, nd.ryv0, nd.ryv1, sy);
        occupy(M, nd.rk0, nd.rk1, nd.rkv0, nd.rkv1, sm);
        if (!sy.empty() && !sm.empty() && sm[0].a <= sy[0].a)
            return false;
    }
    return true;
}

void Saver::hold(int y, const std::vector<Need>& v, int64_t from)
{
    if (lanes_[(size_t)y].skip || v.empty())
        return;
    Lane& Y = lanes_[(size_t)y];
    bool cut = false, tile = Y.spec->src == Src::Art;
    size_t m = v.size();
    for (size_t j = 0; tile && j < m; j++)
        if (v[j].kind == kP2 && lanes_[(size_t)v[j].k].brk_copy && lanes_[(size_t)v[j].k].t0 > from)
            undo_break(v[j].k);
    int64_t cap = bound(Y);
    std::unordered_map<uint64_t, bool> seen;
    auto wait_of = [&]() {
        int64_t d = settle(y, v, cap, false);
        if (d > 0 && d != kNever) {
            Probe pr;
            pr.left = kGlyphSteps - glyph_steps_;
            int64_t g = pr.left > 0 ? settle(y, v, d - 1, true, &pr, &seen) : kNever;
            glyph_steps_ += pr.steps;
            Y.capped = pr.left <= 0 || pr.capped;
            Y.hold_region = d;
            d = g == kNever ? d : g;
            Y.hold_glyph = d;
            Y.contact = pr.contact;
            Y.p2thick = pr.thick;
            Y.p2run = pr.run;
            Y.p2total = pr.total;
        }
        if (d == kNever)
            d = settle(y, v, cap, true, nullptr, &seen);
        return d;
    };
    struct Fix {
        int k = -1, copy = 0, keep = 0, add = 0;
        int64_t dt = 0, hold = 0;
    };
    auto way = [&](int64_t wait, bool entry) {
        int64_t t0 = Y.t0;
        std::vector<char> rep(m, 0);
        std::vector<std::vector<Seg>> ys(m), kall(m);
        std::vector<std::vector<std::vector<Seg>>> ks(m);
        std::vector<std::pair<double, double>> runs;
        for (size_t j = 0; j < m; j++) {
            const Lane& K = lanes_[(size_t)v[j].k];
            rep[j] = v[j].kind == kP2 && K.spec->src != Src::Art && K.period && !K.count && !K.brk_copy &&
                     !K.t.g.empty() && px_of(K.spec->speed) != 0;
            spans_of(y, v[j], ys[j], kall[j]);
            for (int c = 0; rep[j] && c < 255; c++) {
                std::vector<Seg> s;
                if (!copy_occupy(K, c, v[j].rk0, v[j].rk1, v[j].rkv0, v[j].rkv1, runs, s))
                    break;
                ks[j].push_back(std::move(s));
            }
        }
        Probe pr;
        pr.left = kGlyphSteps - glyph_steps_;
        auto hit = [&](size_t j, int64_t d, const std::vector<Seg>& on, int64_t dt) {
            int64_t out = lanes_[(size_t)v[j].k].out;
            for (const Seg& s : ys[j]) {
                int64_t a = s.a + d, b = std::min(s.b + d, Y.out);
                for (const Seg& k : on) {
                    int64_t ka = k.a + dt, kb = dt ? std::min(k.b + dt, out) : k.b;
                    if (a < b && a < kb && ka < b)
                        return true;
                }
            }
            return false;
        };
        auto clear = [&](size_t j, int64_t d, const Fix& f) {
            if (f.k >= 0 && f.hold)
                return true;
            bool ok = true;
            if (!rep[j])
                ok = !hit(j, d, kall[j], 0);
            for (size_t c = 0; rep[j] && ok && c < ks[j].size(); c++)
                if (f.k < 0 || (int)c != f.copy - 1 || f.keep >= (int)lanes_[(size_t)f.k].t.g.size())
                    ok = !hit(j, d, ks[j][c], f.k >= 0 && (int)c >= f.copy ? f.dt : 0);
            if (ok || f.k >= 0 || entry)
                return ok;
            uint64_t key = (uint64_t)j << 32 | (uint32_t)d;
            auto at = seen.find(key);
            if (at != seen.end())
                return at->second;
            Y.t0 = t0 + d;
            ok = touches_ok(y, v[j], &pr);
            Y.t0 = t0;
            if (!pr.capped)
                seen[key] = ok;
            return ok;
        };
        auto shift_for = [&](size_t j, int64_t d, int copy, int keep, Fix& f) {
            const Lane& K = lanes_[(size_t)v[j].k];
            double sp = std::abs(px_of(K.spec->speed));
            std::vector<int64_t> dts{0};
            for (size_t c = (size_t)copy; c < ks[j].size(); c++)
                for (const Seg& k : ks[j][c])
                    for (const Seg& s : ys[j])
                        if (s.b + d > k.a)
                            dts.push_back(s.b + d - k.a);
            std::sort(dts.begin(), dts.end());
            dts.erase(std::unique(dts.begin(), dts.end()), dts.end());
            for (int64_t dt : dts) {
                int add = (int)std::ceil(dt * sp / 1000);
                if (add > K.period)
                    break;
                Fix g{v[j].k, copy, keep, add, (int64_t)std::ceil(add * 1000 / sp)};
                if ((dt || keep < (int)K.t.g.size()) && clear(j, d, g) && try_break(g.k, g.copy, g.keep, g.add)) {
                    undo_break(g.k);
                    f = g;
                    return true;
                }
            }
            return false;
        };
        auto kept_by = [&](size_t j, int c, int64_t by) {
            const Lane& K = lanes_[(size_t)v[j].k];
            const Need& nd = v[j];
            int s = K.spec->speed >= 0 ? 1 : -1, n = (int)K.t.g.size(), keep = 0;
            double gap = px_of(tok::saverCrossGap), off = -s * (double)lane_copy_off(K, c);
            for (int i = 0; i < n; i++) {
                const G& g = K.t.g[(size_t)(s > 0 ? n - 1 - i : i)];
                double at = s > 0 ? nd.rk1 + gap - (g.ox + g.box.x0 + off) : g.ox + g.box.x1 + off - nd.rk0 + gap;
                if (!g.box.empty() && g.oy + g.box.y1 > nd.rkv0 - gap && g.oy + g.box.y0 < nd.rkv1 + gap &&
                    reach(K, at, false) > by)
                    break;
                keep++;
            }
            return keep;
        };
        auto hold_for = [&](size_t j, int64_t d, Fix& f) {
            int k = v[j].k;
            const Lane& K = lanes_[(size_t)k];
            Need nd;
            nd.k = y;
            nd.kind = kP2;
            if (v[j].kind != kP2 || K.spec->src == Src::Art || K.t0 <= from || K.t0 < t0 || !region(K, Y, nd))
                return false;
            Y.t0 = t0 + d;
            int64_t c2 = bound(K), dr = settle(k, {nd}, c2, false);
            if (dr > 0 && dr != kNever) {
                Probe q;
                q.left = pr.left - pr.steps;
                int64_t g = q.left > 0 ? settle(k, {nd}, dr - 1, true, &q) : kNever;
                pr.steps += q.steps;
                pr.capped = pr.capped || q.capped;
                dr = g == kNever ? dr : g;
            } else if (dr == kNever) {
                Probe q;
                q.left = pr.left - pr.steps;
                dr = q.left > 0 ? settle(k, {nd}, c2, true, &q) : kNever;
                pr.steps += q.steps;
                pr.capped = pr.capped || q.capped;
            }
            Y.t0 = t0;
            if (dr == kNever || dr <= 0)
                return false;
            f = Fix{k, 0, 0, 0, dr, dr};
            return true;
        };
        auto fix = [&](size_t j, int64_t d, bool brk, Fix& f) {
            f = Fix{};
            if (clear(j, d, f))
                return true;
            int c = 0, n = (int)lanes_[(size_t)v[j].k].t.g.size();
            while (rep[j] && c < (int)ks[j].size() && !hit(j, d, ks[j][(size_t)c], 0))
                c++;
            bool at = rep[j] && c < (int)ks[j].size();
            if (at && c >= 1 && shift_for(j, d, c, n, f))
                return true;
            if (entry && hold_for(j, d, f))
                return true;
            if (!at || !brk)
                return false;
            int64_t by = kNever;
            for (const Seg& s : ys[j])
                by = std::min(by, s.a + d);
            const Lane& K = lanes_[(size_t)v[j].k];
            bool fwd = K.spec->speed >= 0, letter = false;
            std::string txt[2] = {src_text(K, 0, K.time), src_text(K, 1, K.time)};
            int most = std::min(kept_by(j, c, by), n - 1), pick = 0;
            for (int k = 1; k <= most; k++) {
                int at = fwd ? n - k : k - 1, p = fwd ? n - k : k;
                const G& g = K.t.g[(size_t)at];
                letter = letter || letter_cp(cp_at(txt[at >= K.t.cut], g.byte));
                uint32_t ca = cp_at(txt[p - 1 >= K.t.cut], K.t.g[(size_t)p - 1].byte),
                         cb = cp_at(txt[p >= K.t.cut], K.t.g[(size_t)p].byte);
                if (letter && !g.box.empty() &&
                    (p == K.t.cut || blank_cp(ca) || blank_cp(cb) || (cjk_cp(ca) && cjk_cp(cb))) &&
                    time_kept(K, fwd ? n - k : 0, fwd ? n : k) && boundary(K, K.t.g, K.t.cut, p, true))
                    pick = k;
            }
            if (!pick || !try_break(v[j].k, c + 1, pick, 0))
                return false;
            undo_break(v[j].k);
            return shift_for(j, d, c + 1, pick, f);
        };
        auto solve = [&](int64_t d, bool brk, std::vector<Fix>& fs, int64_t& sh) {
            fs.clear();
            sh = d;
            for (size_t j = 0; j < m; j++) {
                Fix f;
                if (!fix(j, d, brk, f))
                    return false;
                if (f.k >= 0) {
                    fs.push_back(f);
                    sh = std::max(sh, f.dt);
                }
            }
            return true;
        };
        auto others_ok = [&](const Fix& f) {
            int kk = f.k;
            Lane& K = lanes_[(size_t)kk];
            for (size_t o = 0; o < lanes_.size(); o++) {
                const Lane& O = lanes_[o];
                int a = O.spec->angle;
                bool cross = a == 90 ? K.spec->angle != 90 : turned(a) && a == -K.spec->angle;
                Need nd;
                nd.k = (int)o;
                nd.kind = a == 90 ? kP1 : kP2;
                if ((int)o == y || (int)o == kk || !cross || O.skip || (O.spec->src != Src::Art && O.t.g.empty()) ||
                    !region(K, O, nd) || touches_ok(kk, nd, &pr))
                    continue;
                if (f.hold) {
                    K.t0 -= f.hold;
                    bool was = !pr.capped && touches_ok(kk, nd, &pr);
                    K.t0 += f.hold;
                    if (was || pr.capped)
                        return false;
                    continue;
                }
                Break b = lane_break(kk);
                undo_break(kk);
                bool was = !pr.capped && touches_ok(kk, nd, &pr);
                if (!try_break(kk, b.copy, b.keep, b.add) || was || pr.capped)
                    return false;
            }
            return true;
        };
        auto put = [&](const std::vector<Fix>& fs, bool on) {
            size_t a = 0;
            for (; on && a < fs.size(); a++)
                if (fs[a].hold)
                    lanes_[(size_t)fs[a].k].t0 += fs[a].hold;
                else if (!try_break(fs[a].k, fs[a].copy, fs[a].keep, fs[a].add))
                    break;
            for (size_t i = on ? a : fs.size(); !on && i > 0; i--)
                if (fs[i - 1].hold)
                    lanes_[(size_t)fs[i - 1].k].t0 -= fs[i - 1].hold;
                else
                    undo_break(fs[i - 1].k);
            return a;
        };
        auto apply = [&](const std::vector<Fix>& fs) {
            size_t a = put(fs, true);
            bool ok = a == fs.size();
            for (size_t i = 0; ok && i < fs.size(); i++)
                ok = others_ok(fs[i]);
            if (!ok)
                put(std::vector<Fix>(fs.begin(), fs.begin() + (std::ptrdiff_t)a), false);
            for (size_t i = 0; ok && i < fs.size(); i++) {
                if (!fs[i].hold)
                    continue;
                lanes_[(size_t)fs[i].k].block = Blocker{y, 0, 0};
                for (Cross& r : crosses_) {
                    r.am += r.m == fs[i].k && r.am >= 0 ? fs[i].hold : 0;
                    r.ax += r.x == fs[i].k && r.ax >= 0 ? fs[i].hold : 0;
                }
            }
            return ok;
        };
        auto done = [&](int64_t d) {
            Y.t0 = t0;
            glyph_steps_ += pr.steps;
            Y.capped = Y.capped || pr.capped;
            return d;
        };
        if (entry) {
            std::vector<int64_t> cand{0};
            auto ends = [&](size_t j, const std::vector<Seg>& on) {
                for (const Seg& k : on)
                    for (const Seg& q : ys[j])
                        if (k.b > q.a && k.b - q.a <= cap)
                            cand.push_back(k.b - q.a);
            };
            for (size_t j = 0; j < m; j++) {
                ends(j, kall[j]);
                for (const std::vector<Seg>& c : ks[j])
                    ends(j, c);
                if (!rep[j])
                    continue;
                const Lane& K = lanes_[(size_t)v[j].k];
                const Need& nd = v[j];
                int s = K.spec->speed >= 0 ? 1 : -1, n = (int)K.t.g.size();
                double gap = px_of(tok::saverCrossGap);
                int64_t ya = kNever;
                for (const Seg& q : ys[j])
                    ya = std::min(ya, q.a);
                for (size_t c = 0; c < ks[j].size(); c++) {
                    double off = -s * (double)lane_copy_off(K, (int)c);
                    int64_t gone = INT64_MIN;
                    for (int k = 1; k < n; k++) {
                        int at = s > 0 ? n - k : k - 1, x0 = 0, x1 = 0;
                        const G& g = K.t.g[(size_t)at];
                        glyph_span(K, at, x0, x1);
                        if (!g.box.empty() && g.oy + g.box.y1 > nd.rkv0 - gap && g.oy + g.box.y0 < nd.rkv1 + gap) {
                            int64_t r = reach(K, s > 0 ? nd.rk1 + gap - (x0 + off) : x1 + off - nd.rk0 + gap, false);
                            if (r == kNever)
                                break;
                            gone = std::max(gone, r);
                        }
                        if (gone != INT64_MIN && gone > ya && gone - ya <= cap &&
                            time_kept(K, s > 0 ? n - k : 0, s > 0 ? n : k) &&
                            boundary(K, K.t.g, K.t.cut, s > 0 ? n - k : k, true))
                            cand.push_back(gone - ya);
                    }
                }
            }
            std::sort(cand.begin(), cand.end());
            cand.erase(std::unique(cand.begin(), cand.end()), cand.end());
            std::vector<Fix> fs, best;
            int64_t sh = 0, bd = kNever, bs = kNever;
            for (int64_t d : cand) {
                if (pr.left <= 0 || pr.capped) {
                    pr.capped = true;
                    break;
                }
                if (bs != kNever && d >= bs)
                    break;
                if (!solve(d, true, fs, sh) || (bs != kNever && sh >= bs))
                    continue;
                size_t a = put(fs, true);
                bool ok = a == fs.size();
                Y.t0 = t0 + d;
                for (size_t j = 0; ok && j < m; j++)
                    ok = touches_ok(y, v[j], &pr);
                Y.t0 = t0;
                put(std::vector<Fix>(fs.begin(), fs.begin() + (std::ptrdiff_t)a), false);
                if (ok) {
                    bd = d;
                    bs = sh;
                    best = fs;
                }
            }
            if (bd != kNever && !apply(best))
                bd = kNever;
            return done(bd);
        }
        bool first = false, late = wait == kNever;
        if (!late) {
            Y.t0 = t0 + wait;
            late = lane_in(Y, scene_end());
            Y.t0 = t0;
        }
        for (size_t j = 0; j < m && !first; j++) {
            Fix none;
            if (!rep[j] || ks[j].empty() || !hit(j, 0, ks[j][0], 0) || clear(j, 0, none))
                continue;
            const Lane& K = lanes_[(size_t)v[j].k];
            first = late || wait > K.period * 1000 / std::abs(px_of(K.spec->speed));
        }
        std::vector<Fix> fs, best;
        int64_t sh = 0;
        if (first && solve(0, true, fs, sh) && apply(fs))
            return done(0);
        std::vector<int64_t> cand{0};
        for (size_t j = 0; j < m; j++)
            for (const Seg& k : kall[j])
                for (const Seg& s : ys[j])
                    if (k.b > s.a && k.b - s.a <= cap)
                        cand.push_back(k.b - s.a);
        std::sort(cand.begin(), cand.end());
        cand.erase(std::unique(cand.begin(), cand.end()), cand.end());
        for (bool brk : {false, true}) {
            int64_t bd = brk ? kNever : wait, bs = bd;
            best.clear();
            for (int64_t d : cand) {
                if (bs != kNever && d >= bs)
                    break;
                if (solve(d, brk, fs, sh) && (bs == kNever || sh < bs || (sh == bs && d < bd))) {
                    bd = d;
                    bs = sh;
                    best = fs;
                }
            }
            if (!best.empty() && !apply(best))
                bd = brk ? kNever : wait;
            if (bd != kNever)
                return done(bd);
        }
        return done(kNever);
    };
    int64_t d = wait_of();
    if (tile && d != 0) {
        Y.hold_glyph = d == kNever ? Y.hold_glyph : d;
        d = way(d, false);
    }
    if (d == kNever && tile) {
        std::vector<Need> once;
        for (const Need& nd : v) {
            const Lane& K = lanes_[(size_t)nd.k];
            if (nd.kind == kP2 && K.spec->src != Src::Art && !(K.period && !K.count))
                once.push_back(nd);
        }
        struct Was {
            std::vector<G> g;
            int cut = 0, kept = -1;
            Span span[2];
            int64_t by = -1;
            bool fell = false;
        };
        std::vector<Was> was;
        for (const Need& nd : once) {
            const Lane& K = lanes_[(size_t)nd.k];
            was.push_back(Was{K.t.g, K.t.cut, K.kept, {K.span[0], K.span[1]}, K.cut_by, K.cut_fell});
        }
        if (!once.empty() && cut_blocker(y, once, cap, from, 1) != kNever) {
            seen.clear();
            d = wait_of();
            if (d != 0)
                d = way(d, false);
            cut = d != kNever;
            for (size_t j = 0; !cut && j < once.size(); j++) {
                Lane& K = lanes_[(size_t)once[j].k];
                if (K.kept == was[j].kept)
                    continue;
                keep_glyphs(K, was[j].g, was[j].cut, was[j].span, 0, (int)was[j].g.size());
                K.kept = was[j].kept;
                K.cut_by = was[j].by;
                K.cut_fell = was[j].fell;
            }
        }
    }
    if (d == kNever && tile && entry_ && derived(scene_))
        d = way(kNever, true);
    if (d == kNever && !tile) {
        d = cut_blocker(y, v, cap, from, 0);
        cut = d != kNever;
    }
    if (d == kNever && tile) {
        Y.block = blame(y, v, scene_at_ + secs_ms(Y.spec->in));
        Y.unfit = !give_;
        Y.gave = give_;
        Y.skip = Y.skip || give_;
        Y.t0 = std::max(scene_at_ + secs_ms(Y.spec->in), from + 1);
        return;
    }
    if (d == kNever) {
        Y.block = blame(y, v, scene_at_ + secs_ms(Y.spec->in));
        int k = Y.block.lane;
        auto at = std::find_if(v.begin(), v.end(), [&](const Need& nd) { return nd.k == k; });
        if (k >= 0 && at != v.end() && lanes_[(size_t)k].t0 > from && lanes_[(size_t)k].t0 >= Y.t0 &&
            !lanes_[(size_t)k].skip) {
            Lane& K = lanes_[(size_t)k];
            Need nd;
            nd.k = y;
            nd.kind = at->kind;
            if (nd.kind >= kP3 || region(K, Y, nd)) {
                int64_t c2 = bound(K), d2 = settle(k, {nd}, c2, false);
                if (d2 == kNever)
                    d2 = settle(k, {nd}, c2, true);
                if (d2 != kNever) {
                    K.t0 += d2;
                    K.block = Blocker{y, 0, 0};
                    return;
                }
            }
        }
        if (give_ && !Y.period) {
            Y.gave = true;
            Y.skip = true;
            Y.t0 = std::max(scene_at_ + secs_ms(Y.spec->in), from + 1);
            return;
        }
        Y.unfit = true;
        Y.t0 += cap;
        return;
    }
    if (d > 0 && !cut) {
        Blocker b = blame(y, v, scene_at_ + secs_ms(lanes_[(size_t)y].spec->in));
        if (b.lane >= 0)
            Y.block = b;
    }
    Y.t0 += d;
}

void Saver::schedule(int64_t from)
{
    size_t n = lanes_.size();
    crosses_.clear();
    glyph_steps_ = redo_steps_ = 0;
    for (Lane& l : lanes_) {
        l.hold_region = l.hold_glyph = l.contact = -1;
        l.p2thick = 0;
        l.p2run = l.p2total = 0;
        l.capped = l.gave && l.capped;
        l.unfit = false;
        if (l.t0 > from) {
            l.brk_copy = l.brk_keep = 0;
            l.brk_edge = l.brk_start = 0;
        }
    }
    std::vector<std::vector<Need>> need(n);
    std::vector<int64_t> wa(n), wb(n);
    for (size_t i = 0; i < n; i++)
        ref_window(lanes_[i], wa[i], wb[i]);
    auto live = [&](size_t i) {
        return !lanes_[i].skip && (lanes_[i].spec->src == Src::Art || !lanes_[i].t.g.empty());
    };
    auto text = [&](size_t i) { return lanes_[i].spec->src != Src::Art; };
    auto started = [&](size_t i) { return lanes_[i].t0 <= from; };
    auto pair = [&](size_t y, size_t k, int kind) {
        Need v;
        v.k = (int)k;
        v.kind = kind;
        if (kind < kP3 && !region(lanes_[y], lanes_[k], v))
            return;
        need[y].push_back(v);
    };
    auto keeps = [&](size_t x, size_t z, int64_t ax, int64_t az) {
        if (started(x) != started(z))
            return started(x);
        if (ax != az)
            return ax < az;
        return lanes_[x].spec->in != lanes_[z].spec->in ? lanes_[x].spec->in < lanes_[z].spec->in : x < z;
    };
    for (size_t y = 0; y < n; y++)
        if (live(y) && !started(y) && lanes_[y].spec->angle != 90) {
            for (size_t k = 0; k < n; k++)
                if (live(k) && lanes_[k].spec->angle == 90)
                    pair(y, k, kP1);
            hold((int)y, need[y], from);
        }
    int a = anchor();
    int axis = a >= 0 ? lanes_[(size_t)a].spec->angle : 0;
    for (size_t x = 0; x < n && turned(axis); x++) {
        if (!live(x) || lanes_[x].spec->angle != -axis)
            continue;
        std::vector<size_t> mains;
        for (size_t m = 0; m < n; m++) {
            Need v;
            if (live(m) && lanes_[m].spec->angle == axis && !(started(x) && started(m)) &&
                region(lanes_[x], lanes_[m], v))
                mains.push_back(m);
        }
        std::vector<char> first(mains.size(), 0);
        bool redo = redo_ && text(x) && !lanes_[x].redone;
        std::vector<Lane> pre;
        std::vector<Cross> pc;
        int64_t t0 = lanes_[x].t0;
        int g0 = glyph_steps_;
        size_t nv = need[x].size();
        Blocker held;
        auto rounds = [&] {
            for (size_t round = 0; round <= mains.size() && !lanes_[x].skip; round++) {
                bool more = false;
                for (size_t j = 0; j < mains.size(); j++) {
                    Need v;
                    if (first[j] || !region(lanes_[x], lanes_[mains[j]], v))
                        continue;
                    std::vector<Seg> sx, sm;
                    occupy(lanes_[x], v.ry0, v.ry1, v.ryv0, v.ryv1, sx);
                    occupy(lanes_[mains[j]], v.rk0, v.rk1, v.rkv0, v.rkv1, sm);
                    Cross r{(int)x, (int)mains[j], v.ry0, v.ry1, v.rk0, v.rk1,
                            sx.empty() ? -1 : sx[0].a - scene_at_, sm.empty() ? -1 : sm[0].a - scene_at_, false};
                    bool tx = text(x) || started(x), tm = text(mains[j]) || started(mains[j]);
                    r.kept = !sx.empty() && !sm.empty() && (tx != tm ? tx : keeps(x, mains[j], sx[0].a, sm[0].a));
                    auto at = std::find_if(crosses_.begin(), crosses_.end(),
                                           [&](const Cross& c) { return c.x == r.x && c.m == r.m; });
                    if (at == crosses_.end())
                        crosses_.push_back(r);
                    else
                        *at = r;
                    if (sx.empty() || sm.empty() || r.kept)
                        continue;
                    first[j] = 1;
                    more = true;
                    pair(x, mains[j], kP2);
                }
                if (!more)
                    break;
                if (redo && pre.empty()) {
                    pre = lanes_;
                    pc = crosses_;
                }
                hold((int)x, need[x], from);
                if (held.lane < 0 && !lanes_[x].unfit && !lanes_[x].gave && lanes_[x].t0 > t0)
                    held = lanes_[x].block;
            }
        };
        rounds();
        if (redo && !pre.empty() && (lanes_[x].unfit || lanes_[x].gave) && held.lane >= 0) {
            std::vector<Lane> snap = lanes_;
            std::vector<Cross> cs = crosses_;
            std::vector<Need> nx = need[x], v;
            std::vector<char> fs = first;
            int g1 = glyph_steps_;
            lanes_ = pre;
            crosses_ = pc;
            glyph_steps_ = g0;
            need[x].resize(nv);
            std::fill(first.begin(), first.end(), 0);
            for (const Need& nd : nx)
                if (nd.k == held.lane)
                    v.push_back(nd);
            Lane& X = lanes_[x];
            int64_t cap = std::min<int64_t>(bound(X), secs_ms(tok::motion_saverPass));
            bool cut = !v.empty() && cut_blocker((int)x, v, cap, from, 1, true) != kNever;
            X.block = pre[x].block;
            if (cut)
                rounds();
            if (!cut || lanes_[x].unfit || lanes_[x].gave || !redo_keep_) {
                redo_steps_ += glyph_steps_ - g0;
                lanes_ = snap;
                crosses_ = cs;
                need[x] = nx;
                first = fs;
                glyph_steps_ = g1;
            } else {
                redo_steps_ += g1 - g0;
                lanes_[x].redo_cut = held.lane;
            }
            lanes_[x].redone = true;
        }
        for (size_t j = 0; j < mains.size() && !lanes_[x].skip; j++)
            if (!first[j]) {
                pair(mains[j], x, kP2);
                hold((int)mains[j], need[mains[j]], from);
            }
    }
    std::vector<char> seen(n * n, 0);
    pack_passes_ = 0;
    for (size_t pass = 0; pass <= n * n; pass++) {
        pack_passes_++;
        bool found = false;
        std::vector<int64_t> ca(n), cb(n);
        for (size_t i = 0; i < n; i++)
            window(lanes_[i], ca[i], cb[i]);
        for (size_t x = 0; x < n; x++)
            for (size_t z = x + 1; z < n; z++) {
                const Lane &X = lanes_[x], &Z = lanes_[z];
                int ang = X.spec->angle;
                if (seen[x * n + z] || !live(x) || !live(z) || text(x) != text(z) || ang != Z.spec->angle ||
                    ang == 90 || (started(x) && started(z)) || !(ca[x] < cb[z] && ca[z] < cb[x]) ||
                    (text(x) && std::min(wb[x], wb[z]) - std::max(wa[x], wa[z]) >= secs_ms(tok::motion_saverPass)))
                    continue;
                Axes f = axes_of(ang, 0, 0);
                double nx = (X.ox * f.nx + X.oy * f.ny) / 65536.0, nz = (Z.ox * f.nx + Z.oy * f.ny) / 65536.0;
                double over = std::min(nx + X.t.bottom, nz + Z.t.bottom) - std::max(nx + X.t.top, nz + Z.t.top);
                double floor = !text(x) ? 0 : fast(X, Z) ? px_of(tok::saverTouch) : -1;
                if (over <= floor)
                    continue;
                seen[x * n + z] = 1;
                bool xk = keeps(x, z, ca[x], ca[z]);
                size_t y = xk ? z : x;
                pair(y, xk ? x : z, text(x) ? kP3 : kP3Tile);
                hold((int)y, need[y], from);
                found = true;
            }
        if (!found)
            break;
    }
}

int Saver::draw(bool other)
{
    if (pin_ >= 0)
        return std::exchange(pin_, -1);
    if (walk_)
        return walk_at_;
    if (!other)
        return std::uniform_int_distribution<int>(0, kTemplates - 1)(rng_);
    int n = std::uniform_int_distribution<int>(0, kTemplates - 2)(rng_);
    return n >= scene_ ? n + 1 : n;
}

int64_t Saver::scene_end() const { return scene_at_ + secs_ms(length(scene_)); }

int64_t Saver::out_at() const { return hold_at_ < 0 ? kNever : hold_at_ + ms(tok::motion_saverNpHold); }

int64_t Saver::next_at() const
{
    if (start_at_ >= 0)
        return hold_at_ < 0 ? kNever : out_at() + ms(tok::motion_saverFade) + black_;
    return scene_end() + ms(tok::motion_saverWhoosh) + gap_;
}

Saver::Stage Saver::stage(int64_t now) const
{
    if (start_at_ >= 0) {
        if (light_at_ < 0 || now < light_at_)
            return Stage::Cut;
        if (now < np_zoom() + legs_ms())
            return Stage::In;
        if (now < out_at())
            return Stage::Hold;
        if (now < out_at() + ms(tok::motion_saverFade))
            return Stage::Out;
        if (now < next_at())
            return Stage::Black;
    }
    if (cut_due_ >= 0)
        return now < cut_due_ ? Stage::Whoosh : Stage::Cut;
    if (now < scene_at_)
        return Stage::Gap;
    if (now < scene_end())
        return Stage::Scene;
    if (now < scene_end() + ms(tok::motion_saverWhoosh))
        return Stage::Whoosh;
    return Stage::Gap;
}

void Saver::step(int64_t now)
{
    Scope scope(Fit::Kept, "saver");
    step_at_ = now;
    settle_tiles(now);
    if (!visible(now) || hiding())
        return;
    if (key_until_ >= 0 && now >= key_until_)
        key_until_ = -1;
    if (mv_on_) {
        mv_step(now);
        return;
    }
    if (cut_due_ >= 0 && now >= cut_due_)
        cut(std::exchange(cut_due_, -1));
    if (start_at_ >= 0) {
        if (hold_at_ >= 0 && !ilude_ && (now >= ask_from_ + kAskHoldMs || now >= next_at()) && mv_want_) {
            drop_ground();
            mv_begin();
            return;
        }
        if (hold_at_ >= 0 && !ilude_ && (now >= ask_from_ + kAskHoldMs || now >= next_at())) {
            ilude_ = true;
            ilude_scene_ = true;
            after_change_ = false;
            begin(draw(false), next_at(), false);
            mark_++;
            want_all(now);
        }
        if (ilude_ && now >= next_at()) {
            start_at_ = -1;
            ilude_ = false;
        }
    }
    if (cut_due_ < 0 && mv_want_ &&
        (ilude_scene_ || (start_at_ < 0 && now >= scene_end() + ms(tok::motion_saverWhoosh)))) {
        drop_ground();
        mv_begin();
        return;
    }
    if (start_at_ < 0 && cut_due_ < 0)
        while (now >= scene_end() + ms(tok::motion_saverWhoosh)) {
            int64_t at = scene_end() + ms(tok::motion_saverWhoosh) + gap_;
            ilude_scene_ = false;
            begin(draw(!std::exchange(after_change_, false)), at, false);
        }
    if (!lanes_.empty() && now < scene_at_) {
        int64_t p = pos_at_ ? pos_at_(scene_at_) : -1;
        if (want_words_ != words_ ||
            (words_ && std::abs(p - start_pos_) > kWordSlackMs && start_line(*words_, p) != start_))
            reword(now);
    }
    Stage st = stage(now);
    bool same;
    if (by_frame_)
        same = ((!ground_ && !whole_) || frame_) && !fsrc_.owner_before(frame_) && !frame_.owner_before(fsrc_);
    else if (by_whole_)
        same = !frame_ && !wsrc_.owner_before(latched_) && !latched_.owner_before(wsrc_);
    else
        same = !frame_ && !src_.owner_before(latched_) && !latched_.owner_before(src_);
    bool fill = (!(ground_ || whole_) || (by_frame_ && sharp_)) && !frame_ &&
                (st == Stage::Gap || st == Stage::Scene || st == Stage::Whoosh);
    bool ilude = st == Stage::Cut || st == Stage::In || st == Stage::Hold || st == Stage::Out;
    if (!same && (fill || st == Stage::Black || (st == Stage::Scene && latch_due_) ||
                  (ilude && (!by_frame_ || board::kSaverGroundCut)))) {
        if (!by_frame_ && (ilude || st == Stage::Black)) {
            lay_band(now);
        } else {
            bool ramp = board::kSaverGroundCut && by_frame_ && sharp_ && !ilude;
            std::shared_ptr<const Image> was = ramp ? frame_ : nullptr;
            lay();
            if (laid_ground()) {
                laid_at_ = now;
                grounded(now);
            }
            if constexpr (board::kSaverGroundCut) {
                ramp_from_ = was && frame_ && frame_ != was ? std::move(was) : nullptr;
                ramp_gen_ += !!ramp_from_;
                sharp_ = by_frame_ && frame_ && ilude;
            }
            full_ = true;
        }
    }
    if (ramp_from_ && (!frame_ || pair_f(now) >= 256)) {
        ramp_from_.reset();
        full_ = true;
    }
    if (paired() && pair_f(now) >= 256) {
        gen_++;
        if (!board::kSaverGroundCut && !spare_)
            spare_ = std::move(ground_);
        ground_.reset();
        whole_.reset();
        latched_.reset();
        sharp_ = false;
        full_ = true;
    }
    if (st == Stage::Scene)
        latch_due_ = false;
    std::string tm;
    bool read = false;
    for (Lane& l : lanes_) {
        bool soon = !l.skip && now < lane_on(l) && now >= lane_on(l) - kLeadMs;
        if (l.time.empty() || !(soon || lane_in(l, now)))
            continue;
        if (!read) {
            tm = time_text();
            read = true;
        }
        if (!tm.empty() && tm != l.time) {
            int period = l.period, count = l.count;
            int copy = l.brk_copy, keep = l.brk_keep, n0 = (int)l.t.g.size();
            int64_t edge = l.brk_edge, start = l.brk_start;
            lay(l);
            if (period && l.period) {
                l.period = std::max(l.period, period);
                l.count = count;
                carry_break(l, copy, keep, n0, edge, start);
            }
            time_lays_++;
        }
    }
}

void Saver::track_start(int64_t now, bool local)
{
    Scope scope(Fit::Kept, "saver");
    if (!shown_)
        return;
    step(now);
    key_until_ = -1;
    if (mv_on_) {
        mv_track(now);
        return;
    }
    if (cut_due_ >= 0) {
        full_ = true;
        return;
    }
    Stage st = stage(now);
    switch (st) {
    case Stage::Scene:
    case Stage::Whoosh:
    case Stage::Gap:
        cut(now);
        break;
    case Stage::Cut:
        ready_at_ = light_at_ = hold_at_ = -1;
        ask_from_ = now;
        break;
    case Stage::In:
        ask_from_ = now;
        break;
    case Stage::Hold:
        hold_at_ = now;
        ask_from_ = now;
        clear_lanes();
        ilude_ = false;
        drop_window();
        break;
    case Stage::Out:
    case Stage::Black:
        if (leg_ == GLeg::Content && leg_at_ < 0)
            leg_at_ = np_zoom();
        from_scale_ = stage(now) == Stage::Out ? t16_scale(now - out_at()) : 0;
        from_page_ = stage(now) == Stage::Out ? t16_page(now - out_at()) : 0;
        from_at_ = now;
        light_at_ = hold_at_ = now - lit_for(np_parts(now).content) + ms(tok::motion_npWakeLight);
        ask_from_ = now;
        clear_lanes();
        ilude_ = false;
        drop_window();
        break;
    }
    if constexpr (board::kSaverGroundCut) {
        ramp_from_.reset();
        if (st != Stage::Scene && st != Stage::Whoosh && st != Stage::Gap && !local)
            drop_ground();
    }
    full_ = true;
}

void Saver::skip(int64_t now, int64_t window)
{
    Scope scope(Fit::Kept, "saver");
    if (!shown_)
        return;
    step(now);
    key_until_ = now + window;
    full_ = true;
    if (mv_on_ || cut_due_ >= 0)
        return;
    switch (stage(now)) {
    case Stage::Scene:
        for (Lane& l : lanes_) {
            l.skip = l.skip || l.t0 >= now;
            l.out = std::min(l.out, now);
        }
        cut_due_ = now + ms(tok::motion_saverWhoosh);
        break;
    case Stage::Whoosh:
        cut_due_ = scene_end() + ms(tok::motion_saverWhoosh);
        break;
    case Stage::Gap:
        cut(now);
        break;
    default:
        break;
    }
}

void Saver::cut(int64_t now)
{
    from_scale_ = from_page_ = 0;
    ilude_ = ilude_scene_ = false;
    start_at_ = ask_from_ = now;
    ready_at_ = light_at_ = hold_at_ = -1;
    black_ = uniform(rng_, tok::motion_saverNpBlackMin, tok::motion_saverNpBlackMax);
    after_change_ = true;
    clear_lanes();
    take_strings();
    drop_window();
    drop_ground();
}

void Saver::clear_lanes()
{
    bool swap = std::any_of(lanes_.begin(), lanes_.end(), [](const Lane& l) { return l.swap != nullptr; });
    lanes_.clear();
    if (swap && freed_)
        freed_();
}

void Saver::np_ready(int64_t now)
{
    if (start_at_ < 0 || ready_at_ >= 0 || (key_until_ >= 0 && now < key_until_))
        return;
    ready_at_ = now;
    light_at_ = hold_at_ = now;
}

bool Saver::np_shown(int64_t now) const
{
    Stage s = stage(now);
    return s == Stage::In || s == Stage::Hold || s == Stage::Out;
}

NpParts Saver::t16_parts(int64_t e)
{
    auto ramp = [e](int dur) { return dur > 0 ? 256 - (int)std::clamp<int64_t>(e * 256 / dur, 0, 256) : e > 0 ? 0 : 256; };
    NpParts p;
    p.title = p.status = 0;
    p.content = p.back = ramp(ms(tok::motion_saverFade));
    p.rings = ramp(ms(tok::motion_saverFadeRings));
    return p;
}

fx Saver::t16_scale(int64_t e)
{
    int d = ms(tok::motion_saverFade);
    fx k = d > 0 ? (fx)(std::clamp<int64_t>(e, 0, d) * kOne / d) : kOne;
    return kOne + fx_mul(tok::motion_saverZoom - kOne, k);
}

fx Saver::t16_page(int64_t e)
{
    int d = ms(tok::motion_saverFade);
    int64_t p = e + ms(tok::motion_npT16PageLead);
    fx k = d > 0 ? (fx)(std::clamp<int64_t>(p, 0, d) * kOne / d) : kOne;
    return kOne + fx_mul(tok::motion_npT16PageZoom - kOne, k);
}

int Saver::leg(Leg g, int64_t e)
{
    fx delay = g == Leg::Back    ? tok::motion_npWakeBackDelay
               : g == Leg::Rings ? tok::motion_npWakeRingsDelay
               : g == Leg::Next  ? tok::motion_npWakeNextDelay
               : g == Leg::Lines ? tok::motion_npWakeLinesDelay
                                 : tok::motion_npWakeContentDelay;
    fx dur = g == Leg::Back    ? tok::motion_npWakeBack
             : g == Leg::Rings ? tok::motion_npWakeRings
             : g == Leg::Next  ? tok::motion_npWakeNext
                               : tok::motion_npWakeContent;
    int64_t t = e - ms(delay), d = ms(dur);
    fx k = t <= 0 ? 0 : d <= 0 || t >= d ? kOne : (fx)(t * kOne / d);
    Curve c = g == Leg::Back    ? Curve::EaseOut
              : g == Leg::Rings ? Curve::SmoothStep
              : g == Leg::Next  ? Curve::CubicOut
                                : Curve::Sine;
    return alpha256(curve(c, k));
}

int64_t Saver::legs_ms()
{
    return std::max({ms(tok::motion_npWakeContentDelay) + ms(tok::motion_npWakeContent),
                     ms(tok::motion_npWakeLinesDelay) + ms(tok::motion_npWakeContent),
                     ms(tok::motion_npWakeBackDelay) + ms(tok::motion_npWakeBack),
                     ms(tok::motion_npWakeRingsDelay) + ms(tok::motion_npWakeRings),
                     ms(tok::motion_npWakeNextDelay) + ms(tok::motion_npWakeNext)});
}

int64_t Saver::legs_first()
{
    return std::min({ms(tok::motion_npWakeContentDelay), ms(tok::motion_npWakeLinesDelay),
                     ms(tok::motion_npWakeBackDelay), ms(tok::motion_npWakeRingsDelay),
                     ms(tok::motion_npWakeNextDelay)});
}

int64_t Saver::lit_for(int content)
{
    if (content <= 0)
        return 0;
    double y = std::min(content, 256) / 256.0;
    return ms(tok::motion_npWakeContentDelay) +
           (int64_t)std::lround(ms(tok::motion_npWakeContent) * std::asin(y) / std::asin(1.0));
}

int64_t Saver::draw_gap(std::mt19937& rng)
{
    return triangular(rng, tok::motion_saverGapMin, tok::motion_saverGapMode, tok::motion_saverGapMax);
}

NpParts Saver::wake_parts(int64_t e)
{
    NpParts p;
    p.content = leg(Leg::Content, e);
    p.back = leg(Leg::Back, e);
    p.rings = leg(Leg::Rings, e);
    p.status = e >= ms(tok::motion_npWake) ? 256 : 0;
    return p;
}

NpParts Saver::np_parts(int64_t now) const
{
    Stage s = stage(now);
    if (s != Stage::In && s != Stage::Hold && s != Stage::Out)
        return {0, 0, 0, 0};
    return s == Stage::Out ? t16_parts(now - out_at()) : wake_parts(now - np_zoom());
}

int64_t Saver::np_zoom() const
{
    if (start_at_ < 0)
        return -1;
    int64_t lead = ms(tok::motion_npWakeLight);
    return light_at_ >= 0 && light_at_ - lead > start_at_ ? light_at_ - lead : start_at_;
}

void Saver::shot_scene(int scene, int64_t first_ink)
{
    Scope scope(Fit::Kept, "saver");
    start_at_ = cut_due_ = key_until_ = -1;
    after_change_ = false;
    drop_window();
    begin(scene, first_ink, false);
    full_ = true;
}

void Saver::set_ground(const std::shared_ptr<const Backdrop>& b)
{
    Scope scope(Fit::Kept, "saver");
    if (src_set_ && !by_frame_ && !by_whole_ && !src_.owner_before(b) && !b.owner_before(src_))
        return;
    src_ = b;
    fsrc_.reset();
    wsrc_.reset();
    src_set_ = true;
    by_frame_ = by_whole_ = false;
}

void Saver::set_ground_shaded(const std::shared_ptr<const Image>& f)
{
    Scope scope(Fit::Kept, "saver");
    if (src_set_ && by_whole_ && !wsrc_.owner_before(f) && !f.owner_before(wsrc_))
        return;
    wsrc_ = f;
    src_.reset();
    fsrc_.reset();
    src_set_ = by_whole_ = true;
    by_frame_ = false;
}

void Saver::set_ground_frame(const std::shared_ptr<const Image>& f)
{
    Scope scope(Fit::Kept, "saver");
    if (src_set_ && by_frame_ && !fsrc_.owner_before(f) && !f.owner_before(fsrc_))
        return;
    fsrc_ = f;
    src_.reset();
    wsrc_.reset();
    src_set_ = by_frame_ = true;
    by_whole_ = false;
}

void Saver::lay()
{
    lay_n_ = -1;
    gen_++;
    if (by_frame_) {
        std::shared_ptr<const Image> f = fsrc_.lock();
        if (board::kSaverGroundCut || !(ground_ || whole_) || !sharp_ || !f) {
            ground_.reset();
            whole_.reset();
            spare_.reset();
            latched_.reset();
            sharp_ = false;
        }
        frame_ = std::move(f);
        if (!frame_) {
            fsrc_.reset();
            ramp_from_.reset();
        }
        return;
    }
    frame_.reset();
    if (by_whole_) {
        ground_.reset();
        whole_ = wsrc_.lock();
        latched_ = wsrc_;
        sharp_ = false;
        builds_ += !!whole_;
        return;
    }
    ground_ = shaded(src_.lock(), ground_ ? std::move(ground_) : std::move(spare_));
    latched_ = src_;
    sharp_ = false;
}

void Saver::lay_band(int64_t now)
{
    if (by_whole_) {
        std::shared_ptr<const Image> f = wsrc_.lock();
        if (f && now == start_at_)
            return;
        lay_n_ = -1;
        latched_ = wsrc_;
        if (!f)
            return;
        frame_.reset();
        ramp_from_.reset();
        gen_++;
        ground_.reset();
        whole_ = std::move(f);
        sharp_ = true;
        builds_++;
        laid_at_ = now;
        full_ = true;
        grounded(now);
        return;
    }
    std::shared_ptr<const Backdrop> b = src_.lock();
    if (!b) {
        if (board::kSaverGroundCut && lay_n_ >= 0)
            spare_.reset();
        lay_n_ = -1;
        latched_ = src_;
        return;
    }
    if (now == lay_at_)
        return;
    if (lay_n_ < 0 || lay_of_.owner_before(src_) || src_.owner_before(lay_of_)) {
        if (!spare_) {
            if (board::kSaverGroundCut && !lay_room_ && stage(now) != Stage::Black)
                return;
            spare_ = screen_frame();
            lay_room_ = false;
        }
        lay_n_ = 0;
        lay_of_ = src_;
    }
    lay_at_ = now;
    int n = std::max(1, tok::motion_npSlices >> kFxBits);
    int k = std::min(n, lay_n_ + std::max(1, tok::motion_npPace >> kFxBits));
    Canvas gc(Surface{spare_->mem.data()});
    {
        prof::Scope pl(prof::LayBand);
        for (; lay_n_ < k; lay_n_++) {
            Rect band{0, kPortraitH * lay_n_ / n, kPortraitW, kPortraitH * (lay_n_ + 1) / n};
            gc.fill(band, palette(dark_scheme()).bg);
            NowPlaying::shade(gc, *b, band);
        }
    }
    if (lay_n_ < n)
        return;
    lay_n_ = -1;
    frame_.reset();
    ramp_from_.reset();
    gen_++;
    ground_ = std::move(spare_);
    latched_ = src_;
    sharp_ = true;
    builds_++;
    laid_at_ = now;
    full_ = true;
    grounded(now);
}

std::unique_ptr<Image> Saver::shaded(const std::shared_ptr<const Backdrop>& b, std::unique_ptr<Image> reuse)
{
    if (!b)
        return nullptr;
    std::unique_ptr<Image> img = reuse ? std::move(reuse) : screen_frame();
    Canvas gc(Surface{img->mem.data()});
    gc.fill(kScreen, palette(dark_scheme()).bg);
    NowPlaying::shade(gc, *b);
    builds_++;
    return img;
}

bool Saver::entry(const Lane& l, fx& shift, int64_t& dur) const
{
    const Spec& sp = *l.spec;
    if (l.first && sp.scene == E && sp.look == Look::Ease) {
        shift = tok::motion_saverWordEntryShift;
        dur = ms(tok::motion_saverWordEntry);
        return true;
    }
    shift = sp.shift;
    dur = ms(sp.shift_t);
    return (sp.look == Look::Ease || sp.look == Look::Slide) && shift && dur > 0;
}

int64_t Saver::travel(const Lane& l, int64_t e) const
{
    if (e <= 0)
        return 0;
    int64_t eo = std::max<int64_t>(l.out - l.t0, 0);
    if (e > eo)
        return travel(l, eo) + (e - eo) * to_px(l.spec->whoosh) / 1000;
    int64_t d = e * std::abs(to_px(l.spec->speed)) / 1000;
    fx shift = 0;
    int64_t dur = 0;
    if (entry(l, shift, dur)) {
        fx u = (fx)std::min<int64_t>(e * kOne / dur, kOne);
        d += (int64_t)to_px(shift) * (l.spec->look == Look::Slide ? u : curve(Curve::PowOut17, u)) >> kFxBits;
    }
    return d;
}

int Saver::steps(const Lane& l, int64_t e) const
{
    return (int)(travel(l, e) * kPhases / step_len(l.spec->angle));
}

int Saver::steps_now(const Lane& l, int64_t now) const
{
    return steps(l, now - l.t0);
}

int64_t Saver::along(const Lane& l, int64_t at) const
{
    return l.u0 + (l.spec->speed >= 0 ? 1 : -1) * (int64_t)steps(l, at - l.t0) * step_len(l.spec->angle) / kPhases;
}

int64_t Saver::lane_on(const Lane& l) const { return l.spec->off ? scene_at_ + secs_ms(l.spec->on) : l.t0; }

bool Saver::lane_in(const Lane& l, int64_t now) const
{
    if (l.skip || now < scene_at_)
        return false;
    if (now < l.t0 || now < lane_on(l) || now >= l.out + ms(tok::motion_saverWhoosh))
        return false;
    if (l.spec->off && (hiding() ? std::min(now, hide_at_) : now) >= scene_at_ + secs_ms(l.spec->off))
        return false;
    if (l.period && !l.count)
        return true;
    int s = l.spec->speed >= 0 ? 1 : -1;
    int64_t u = along(l, now) - s * lane_copy_off(l, std::max(l.count - 1, 0)) * kOne;
    int e0 = l.half && s > 0 ? l.t.ink0b : l.t.ink0, e1 = l.half && s < 0 ? l.t.ink1a : l.t.ink1;
    return s > 0 ? u + ((int64_t)e0 * kOne) < l.umax : u + ((int64_t)e1 * kOne) > l.umin;
}

Saver::Pt Saver::fine_of(const Lane& l, int64_t now) const
{
    if (!lane_in(l, now))
        return {kNoPen, kNoPen};
    int k = steps_now(l, now);
    return {l.rest.x * kPhases + k * l.dir.x, l.rest.y * kPhases + k * l.dir.y};
}

Saver::Pt Saver::pen_of(const Lane& l, int64_t now) const
{
    Pt f = fine_of(l, now);
    return f.x == kNoPen ? f : Pt{fdiv(f.x, kPhases), fdiv(f.y, kPhases)};
}

int Saver::code_of(const Lane& l, int j, bool& down) const
{
    constexpr int q = Fonts::kPhaseSteps / kPhases;
    int qx = wrap(j * l.dir.x, kPhases), qy = wrap(j * l.dir.y, kPhases);
    down = false;
    if (l.spec->angle == 90) {
        down = qy > 0;
        return down ? (kPhases - qy) * q * Fonts::kPhaseSteps : 0;
    }
    return qx * q * Fonts::kPhaseSteps + qy * q;
}

int Saver::phase(int i, int64_t now) const
{
    if (!has(i) || !lane_in(lanes_[(size_t)i], now))
        return -1;
    return steps_now(lanes_[(size_t)i], now) % kPhases;
}

int Saver::phase_code(int i, int j) const
{
    bool down = false;
    return has(i) ? code_of(lanes_[(size_t)i], wrap(j, kPhases), down) : 0;
}

bool Saver::phases_ready(int i, int64_t at)
{
    if (!has(i))
        return false;
    Lane& l = lanes_[(size_t)i];
    Pt p = pen_of(l, at);
    if (p.x == kNoPen || l.spec->src == Src::Art)
        return true;
    int c0, c1;
    lane_copy_range(l, at, c0, c1);
    for (int c = c0; c <= c1; c++) {
        size_t g0, g1;
        lane_copy_glyphs(l, c, l.t.g, g0, g1);
        for (size_t k = g0; k < g1; k++) {
            const G& g = l.t.g[k];
            if (!g.box.empty() && !glyph_rect(l, p, g, c).intersect(kScreen).empty())
                for (int j = 0; j < kPhases; j++) {
                    bool down = false;
                    if (!held(l, g, code_of(l, j, down), true))
                        return false;
                }
        }
    }
    return true;
}

Saver::Pt Saver::pen(int i, int64_t now) const
{
    Scope scope(Fit::Kept, "saver");
    return has(i) ? pen_of(lanes_[(size_t)i], now) : Pt{kNoPen, kNoPen};
}

int64_t Saver::step_at(const Lane& l, int64_t now) const
{
    if (l.skip)
        return -1;
    if (now < l.t0)
        return l.t0;
    if (!lane_in(l, now))
        return -1;
    int64_t v = std::abs(to_px(l.spec->speed)), len = step_len(l.spec->angle);
    if (v <= 0)
        return -1;
    int64_t e = now - l.t0, eo = std::max<int64_t>(l.out - l.t0, 0), end = eo + ms(tok::motion_saverWhoosh);
    int k = steps_now(l, now);
    auto first_after = [&](int64_t lo, int64_t hi) -> int64_t {
        if (lo >= hi || steps(l, hi) <= k)
            return -1;
        while (hi - lo > 1) {
            int64_t mid = (lo + hi) / 2;
            (steps(l, mid) > k ? hi : lo) = mid;
        }
        return l.t0 + hi;
    };
    if (e >= eo)
        return first_after(e, end);
    fx shift = 0;
    int64_t dur = 0;
    bool in = entry(l, shift, dur);
    if (in && e < dur) {
        int64_t at = first_after(e, std::min(dur, eo));
        if (at >= 0)
            return at;
        if (dur >= eo)
            return first_after(eo, end);
    }
    int64_t settled = in ? travel(l, dur) - dur * v / 1000 : 0, next = ((int64_t)(k + 1) * len + kPhases - 1) / kPhases;
    int64_t at = std::max(e + 1, (1000 * (next - settled) + v - 1) / v);
    return at <= eo ? l.t0 + at : first_after(eo, end);
}

int Saver::alpha(const Lane& l, int64_t now) const
{
    fx a = kOne;
    int64_t e = std::max<int64_t>(now - l.t0, 0);
    const Spec& sp = *l.spec;
    if (l.first && sp.scene == E && sp.look == Look::Ease && e < ms(tok::motion_saverWordFadeIn))
        a = (fx)(e * kOne / ms(tok::motion_saverWordFadeIn));
    if (sp.fade_t && e < ms(sp.fade_t))
        a = (fx)(e * kOne / ms(sp.fade_t));
    int64_t w = now - l.out;
    if (w >= 0)
        a = fx_mul(a, (fx)std::max<int64_t>(0, kOne - w * kOne / ms(tok::motion_saverWhoosh)));
    return alpha256(a);
}

Saver::Pt Saver::origin(const Lane& l, Pt p, const G& g, int copy) const
{
    int u = g.ox - (l.spec->speed >= 0 ? 1 : -1) * (int)lane_copy_off(l, copy), v = g.oy;
    switch (l.spec->angle) {
    case 0:
        return {p.x + u, p.y + v};
    case 90:
        return {p.x + v, p.y - u};
    case 45:
        return {p.x + rnd((int64_t)(u - v) * kR), p.y + rnd((int64_t)(u + v) * kR)};
    default:
        return {p.x + rnd((int64_t)(u + v) * kR), p.y + rnd((int64_t)(v - u) * kR)};
    }
}

Rect Saver::glyph_rect(const Lane& l, Pt p, const G& g, int copy) const
{
    Pt o = origin(l, p, g, copy);
    const Rect& b = g.box;
    if (l.spec->angle == 0)
        return {o.x + b.x0, o.y + b.y0, o.x + b.x1, o.y + b.y1};
    if (l.spec->angle == 90)
        return {o.x + b.y0, o.y - b.x1, o.x + b.y1, o.y - b.x0};
    int sy = l.spec->angle > 0 ? 1 : -1;
    Rect r{INT32_MAX, INT32_MAX, INT32_MIN, INT32_MIN};
    for (auto [bx, by] : {std::pair<int, int>{b.x0, b.y0}, {b.x1, b.y0}, {b.x1, b.y1}, {b.x0, b.y1}}) {
        int x = rnd((int64_t)(bx - sy * by) * kR), y = rnd((int64_t)(sy * bx + by) * kR);
        r = {std::min(r.x0, x), std::min(r.y0, y), std::max(r.x1, x), std::max(r.y1, y)};
    }
    return {o.x + r.x0 - 1, o.y + r.y0 - 1, o.x + r.x1 + 1, o.y + r.y1 + 1};
}

void Saver::glyphs_of(const Lane& l, int c, const std::vector<G>& v, size_t& g0, size_t& g1) const
{
    g0 = 0;
    g1 = v.size();
    if (!l.half || !l.count || c != l.count - 1)
        return;
    size_t cut = std::min<size_t>((size_t)(&v == &l.ahead ? l.ahead_cut : l.t.cut), v.size());
    (l.spec->speed >= 0 ? g0 : g1) = cut;
}

int64_t Saver::lane_hold(int i) const
{
    if (!has(i))
        return 0;
    const Lane& l = lanes_[(size_t)i];
    return l.t0 - scene_at_ - secs_ms(l.spec->in);
}

int Saver::pieces(int i) const
{
    if (!has(i))
        return 0;
    const Lane& l = lanes_[(size_t)i];
    return l.two ? 2 * l.count - l.half : l.count;
}

void Saver::copy_range(int i, int64_t now, int& c0, int& c1) const
{
    c0 = 0;
    c1 = -1;
    if (!lane_live(i, now))
        return;
    const Lane& l = lanes_[(size_t)i];
    lane_copy_range(l, now, c0, c1);
}

int Saver::pieces_drawn(int i) const
{
    if (!has(i))
        return 0;
    const Lane& l = lanes_[(size_t)i];
    if (l.skip || l.spec->src == Src::Art || l.t.g.empty())
        return 0;
    int s = l.spec->speed >= 0 ? 1 : -1, n = 0, copies = l.count ? l.count : l.period ? 255 : 1;
    for (int c = 0; c < copies; c++)
        for (int k = 0; k < (l.two ? 2 : 1); k++) {
            if (l.half && c == l.count - 1 && k == 1)
                return n;
            int part = l.two && s > 0 ? 1 - k : k;
            double lead = s > 0 ? (part || !l.two ? l.t.ink1 : l.t.ink1a) : (part ? l.t.ink0b : l.t.ink0);
            lead -= s * (double)lane_copy_off(l, c);
            if (reach(l, s > 0 ? l.umin / 65536.0 - lead : lead - l.umax / 65536.0, true) == kNever)
                return n;
            n++;
        }
    return n;
}

size_t Saver::lane_bytes(int i) const
{
    if (!has(i))
        return 0;
    const Lane& l = lanes_[(size_t)i];
    size_t n = (l.t.g.capacity() + l.ahead.capacity()) * sizeof(G);
    for (const Verse& w : l.w)
        n += w.run.g.capacity() * sizeof(GlyphRun::G) + w.box.capacity() * sizeof(Rect);
    return n;
}

size_t Saver::words_bytes() const
{
    const Words* w = words_.get();
    return w ? sizeof(Words) + w->text.capacity() + w->at.capacity() * sizeof(uint32_t) +
                   w->ms.capacity() * sizeof(int64_t)
             : 0;
}

int Saver::copy_glyphs(int i, int c, int& g0, int& g1) const
{
    g0 = g1 = 0;
    if (!has(i))
        return 0;
    const Lane& l = lanes_[(size_t)i];
    size_t a = 0, b = 0;
    lane_copy_glyphs(l, c, l.t.g, a, b);
    g0 = (int)a;
    g1 = (int)b;
    return g1 - g0;
}

void Saver::quads_of(const Lane& l, int64_t now, std::vector<Quad>& out) const
{
    out.clear();
    if (!lane_in(l, now))
        return;
    Pt p = pen_of(l, now);
    int angle = l.spec->angle, sy = angle > 0 ? 1 : -1;
    auto put = [&](Pt o, const Rect& b, int g, int c, int part) {
        Quad q;
        const int xs[4] = {b.x0, b.x1, b.x1, b.x0}, ys[4] = {b.y0, b.y0, b.y1, b.y1};
        for (int k = 0; k < 4; k++) {
            int x = xs[k], y = ys[k];
            if (angle == 0)
                q.p[k] = {(o.x + x) * 64, (o.y + y) * 64};
            else if (angle == 90)
                q.p[k] = {(o.x + y) * 64, (o.y - x) * 64};
            else
                q.p[k] = {o.x * 64 + (int)(((int64_t)(x - sy * y) * kR * 64 + kHalf) >> kFxBits),
                          o.y * 64 + (int)(((int64_t)(sy * x + y) * kR * 64 + kHalf) >> kFxBits)};
        }
        q.glyph = g;
        q.copy = c;
        q.part = part;
        out.push_back(q);
    };
    if (l.spec->src == Src::Art) {
        put(p, Rect{0, l.t.top, l.t.ink1, 0}, -1, 0, 0);
        return;
    }
    int c0, c1;
    lane_copy_range(l, now, c0, c1);
    for (int c = c0; c <= c1; c++) {
        size_t g0, g1;
        lane_copy_glyphs(l, c, l.t.g, g0, g1);
        for (size_t k = g0; k < g1; k++)
            if (!l.t.g[k].box.empty())
                put(origin(l, p, l.t.g[k], c), l.t.g[k].box, (int)k, c, (int)k >= l.t.cut ? 1 : 0);
    }
}

uint32_t Saver::lane_glyph_cp(int i, int g) const
{
    if (g < 0 || g >= lane_glyphs(i))
        return 0;
    const Lane& l = lanes_[(size_t)i];
    return cp_at(src_text(l, g >= l.t.cut ? 1 : 0, l.time), l.t.g[(size_t)g].byte);
}

bool Saver::lane_cjk(int i) const
{
    for (int g = 0; g < lane_glyphs(i); g++)
        if (cjk_cp(lane_glyph_cp(i, g)))
            return true;
    return false;
}

Rect Saver::lane_glyph_box(int i, int g) const
{
    if (g < 0 || g >= lane_glyphs(i))
        return {};
    const G& x = lanes_[(size_t)i].t.g[(size_t)g];
    return x.box.empty() ? Rect{} : Rect{x.ox + x.box.x0, x.oy + x.box.y0, x.ox + x.box.x1, x.oy + x.box.y1};
}

void Saver::glyph_quads(int i, int64_t now, std::vector<Quad>& out) const
{
    out.clear();
    if (has(i))
        quads_of(lanes_[(size_t)i], now, out);
}

void Saver::boxes(const Lane& l, int64_t t, int angle, int64_t ox, int64_t oy, std::vector<Box>& out,
                  std::vector<Quad>& q) const
{
    out.clear();
    quads_of(l, t, q);
    Axes f = axes_of(angle, ox, oy);
    for (const Quad& k : q) {
        Box b{1e18, -1e18, 1e18, -1e18};
        for (const Pt& c : k.p) {
            double x = c.x / 64.0, y = c.y / 64.0, u = f.u(x, y), v = f.v(x, y);
            b.u0 = std::min(b.u0, u);
            b.u1 = std::max(b.u1, u);
            b.v0 = std::min(b.v0, v);
            b.v1 = std::max(b.v1, v);
        }
        out.push_back(b);
    }
}

void Saver::render_lane(Canvas& c, int i, int64_t now, Rect r)
{
    Scope scope(Fit::Kept, "saver");
    r = r.intersect(kScreen);
    if (!lane_live(i, now) || r.empty())
        return;
    Lane& l = lanes_[(size_t)i];
    Rect keep = c.clip();
    c.set_clip(r);
    draw_lane(c, l, pen_of(l, now), r, now);
    c.set_clip(keep);
}

bool Saver::moved(const Lane& l, int64_t now) const
{
    return drifted(l, now) || (!l.time.empty() && lane_in(l, now) && !time_text().empty() && time_text() != l.time);
}

bool Saver::drifted(const Lane& l, int64_t now) const
{
    return fine_of(l, now) != l.drawn_f || (l.drawn.x != kNoPen && alpha(l, now) != l.drawn_a);
}

uint64_t Saver::held_key(uint16_t face, uint32_t gid, int px, int angle, int code)
{
    return (uint64_t)face << 48 | (uint64_t)(gid & 0xFFFFFF) << 24 | (uint64_t)(px & 0xFFFF) << 8 |
           (uint64_t)(angle == 90 ? 3 : angle > 0 ? 1 : angle < 0 ? 2 : 0) << 4 | (uint64_t)(code & 15);
}

void Saver::reindex()
{
    index_.clear();
    for (size_t i = 0; i < window_.size(); i++) {
        const Held& h = window_[i];
        index_[held_key(h.face, h.gid, h.px, h.angle, h.phase)] = (uint32_t)i;
    }
}

Saver::Held* Saver::find(const Lane& l, const G& g, int code)
{
    int angle = turned(l.spec->angle) ? l.spec->angle : 0, px = l.t.st.px;
    auto it = index_.find(held_key(g.face, g.gid, px, angle, code));
    return it == index_.end() ? nullptr : &window_[it->second];
}

const GlyphRaster* Saver::hold(const Lane& l, const G& g, bool sync, int code)
{
    return hold(Later{g.face, g.gid, l.t.st.px, turned(l.spec->angle) ? l.spec->angle : 0, code}, sync);
}

const GlyphRaster* Saver::hold(const Later& k, bool sync)
{
    auto it = index_.find(held_key(k.face, k.gid, k.px, k.angle, k.code));
    Held* h = it == index_.end() ? nullptr : &window_[it->second];
    if (!h) {
        Held n;
        n.face = k.face;
        n.gid = k.gid;
        n.px = k.px;
        n.angle = k.angle;
        n.mark = mark_;
        n.phase = k.code;
        n.charge.bind(charge_);
        index_[held_key(k.face, k.gid, k.px, k.angle, k.code)] = (uint32_t)window_.size();
        window_.push_back(std::move(n));
        h = &window_.back();
    }
    h->mark = mark_;
    if (!h->ready && h->asked != mark_ && (!warming_ || fonts_.queued() < kWarmQueued)) {
        h->asked = h->took = mark_;
        if (warming_)
            fonts_.ask_direct(k.face, k.px, (int)k.gid, k.angle, fd::Need::Warm, k.code);
        else
            h->ready = fonts_.ahead_fetch(k.face, k.px, (int)k.gid, k.angle, k.code, h->r) == Fonts::Fetch::Taken;
    }
    if (!h->ready && sync) {
        if (!fonts_.take_direct(k.face, k.px, (int)k.gid, h->r, k.angle, k.code)) {
            fonts_.drop_direct(k.face, k.px, (int)k.gid, k.angle, k.code);
            h->r = fonts_.direct(k.face, k.px, (int)k.gid, k.angle, k.code);
            sync_rasters_++;
        }
        h->ready = true;
    }
    if (h->ready)
        h->charge.set(h->r.cov.capacity());
    return h->ready ? &h->r : nullptr;
}

void Saver::fetch(Held& h, bool again)
{
    if (h.ready || (!again && h.took == mark_))
        return;
    h.took = mark_;
    h.ready = fonts_.take_direct(h.face, h.px, (int)h.gid, h.r, h.angle, h.phase);
    if (h.ready)
        h.charge.set(h.r.cov.capacity());
}

const GlyphRaster* Saver::held(const Lane& l, const G& g, int code, bool again)
{
    Held* h = find(l, g, code);
    if (h)
        fetch(*h, again);
    return h && h->ready ? &h->r : nullptr;
}

const GlyphRaster* Saver::nearest(const Lane& l, const G& g, int j, bool sync, bool& down)
{
    for (int pass = 0; pass < (sync ? 2 : 1); pass++)
        for (int d = 0; d < kPhases; d++)
            for (int side = 0; side < (d ? 2 : 1); side++) {
                bool dn = false;
                int code = code_of(l, wrap(j + (side ? -d : d), kPhases), dn);
                if (const GlyphRaster* r = held(l, g, code, pass > 0)) {
                    down = dn;
                    return r;
                }
            }
    return sync ? hold(l, g, true, code_of(l, j, down)) : nullptr;
}

void Saver::ask_at(Lane& l, int64_t at)
{
    Pt p = pen_of(l, at);
    if (p.x == kNoPen)
        return;
    int c0, c1;
    lane_copy_range(l, at, c0, c1);
    asks_.clear();
    for (const std::vector<G>* v : {&l.t.g, &l.ahead})
        for (size_t k = 0; k < v->size(); k++) {
            const G& g = (*v)[k];
            bool in = false;
            for (int c = c0; c <= c1 && !in; c++) {
                size_t g0, g1;
                lane_copy_glyphs(l, c, *v, g0, g1);
                in = k >= g0 && k < g1 && !g.box.empty() && !glyph_rect(l, p, g, c).intersect(kScreen).empty();
            }
            if (in)
                asks_.push_back(&g);
        }
    ask_phases(l);
}

void Saver::ask_phases(const Lane& l)
{
    for (const G* g : asks_) {
        bool down = false;
        hold(l, *g, false, code_of(l, 0, down));
    }
    int angle = turned(l.spec->angle) ? l.spec->angle : 0;
    for (int j = 1; j < kPhases; j++)
        for (const G* g : asks_) {
            bool down = false;
            later_.push_back({g->face, g->gid, l.t.st.px, angle, code_of(l, j, down)});
        }
}

void Saver::want(Lane& l, int64_t now)
{
    if (l.skip)
        return;
    bool tile = l.spec->src == Src::Art;
    if (tile && warming_)
        return;
    if (tile && l.job && now >= lane_on(l) && !lane_in(l, now)) {
        bool swap = l.swap != nullptr;
        l.job.reset();
        l.swap.reset();
        l.skip = true;
        if (swap && freed_)
            freed_();
        return;
    }
    if (tile && tile_of(l) && l.job->art)
        l.job->art.reset();
    if (tile && swap_room_ && swap_room_ == swap_id(l)) {
        Art a = swap_due(l, now) && art_ ? art_() : Art{};
        if (a.full)
            l.swap = post_tile(l, *a.full, a.full);
        if (l.swap || !swap_due(l, now)) {
            swaps_ += l.swap != nullptr;
            swap_room_ = 0;
        }
    }
    if (now >= l.out)
        return;
    int64_t ahead = 2 * kPhases * (int64_t)ms(tok::saver_aheadMs), next = step_at(l, now);
    if (next < now || next > now + kAskTickMs + ahead)
        next = now;
    fx shift = 0;
    int64_t dur = 0;
    bool late = entry(l, shift, dur) && now >= lane_on(l) - ahead && now < l.t0 + dur;
    bool soon = now < lane_on(l) && now >= lane_on(l) - kLeadMs;
    int64_t on = lane_on(l);
    const int64_t times[] = {now, now + ahead, next, next + ahead, l.t0 + dur, on, on + ahead};
    for (int k = 0; k < 7; k++) {
        if ((k == 2 || k == 3) && next == now)
            continue;
        if (k == 4 && !late)
            continue;
        if (k >= 5 && !soon)
            continue;
        int64_t at = times[k];
        if (at >= l.out || !lane_in(l, at))
            continue;
        if (tile) {
            if (!l.job && !make_tile(l) && at == now)
                l.skip = true;
            if (!l.job)
                break;
            continue;
        }
        ask_at(l, at);
    }
    if (tile || now < l.out - kLeadMs)
        return;
    int64_t a = l.out, b = l.out + ms(tok::motion_saverWhoosh);
    auto raw = [&](int64_t at) {
        int k = steps(l, at - l.t0);
        return Pt{fdiv(l.rest.x * kPhases + k * l.dir.x, kPhases), fdiv(l.rest.y * kPhases + k * l.dir.y, kPhases)};
    };
    Pt pa = raw(a), pb = raw(b);
    int a0, a1, b0, b1;
    lane_copy_range(l, a, a0, a1);
    lane_copy_range(l, b, b0, b1);
    asks_.clear();
    for (size_t k = 0; k < l.t.g.size(); k++) {
        const G& g = l.t.g[k];
        bool seen = false;
        for (int c = std::min(a0, b0); c <= std::max(a1, b1) && !seen; c++) {
            size_t g0, g1;
            lane_copy_glyphs(l, c, l.t.g, g0, g1);
            seen = k >= g0 && k < g1 && !g.box.empty() &&
                   !glyph_rect(l, pa, g, c).unite(glyph_rect(l, pb, g, c)).intersect(kScreen).empty();
        }
        if (seen)
            asks_.push_back(&g);
    }
    ask_phases(l);
}

void Saver::ask(int64_t now)
{
    Scope scope(Fit::Kept, "saver");
    if (!visible(now) || hiding())
        return;
    asked_at_ = now;
    mark_++;
    fonts_.ahead_round();
    want_all(now);
    if (mv_on_)
        mv_want(now);
    prune(now);
}

void Saver::want_all(int64_t now)
{
    for (Lane& l : lanes_)
        want(l, now);
    for (const Later& a : later_)
        hold(a, false);
    later_.clear();
}

bool Saver::make_tile(Lane& l)
{
    Art a = art_ ? art_() : Art{};
    const Image* src = a.full ? a.full.get() : a.thumb;
    if (!src || src->w <= 0 || src->h <= 0)
        return false;
    l.job = post_tile(l, *src, a.full);
    slot_waits_ += l.job && !a.full && a.pending;
    return true;
}

std::shared_ptr<Saver::TileJob> Saver::post_tile(const Lane& l, const Image& src, std::shared_ptr<const Image> full)
{
    int w = px(l.spec->size), h = l.spec->tall ? px(l.spec->tall) : w;
    int angle = turned(l.spec->angle) ? l.spec->angle : 0, side = std::min(src.w, src.h);
    bool slot = full != nullptr;
    uint32_t n = (uint32_t)w * (uint32_t)(angle ? w : h) * (angle ? 2 : 1);
    uint32_t m = cut_src(side, w, h, angle, slot, kPhases);
    if (!fonts_.ahead_take(Fonts::kAheadTile, n, m))
        return nullptr;
    std::shared_ptr<TileJob> j = std::make_shared<TileJob>();
    j->art = slot ? std::move(full) : std::make_shared<const Image>(src);
    j->slot = slot;
    j->bytes = cut_bytes(side, w, h, angle, l.dir, slot);
    j->w = w;
    j->h = h;
    j->angle = angle;
    j->dir = l.dir;
    j->charge.bind(charge_);
    j->charge.set(j->bytes + (slot ? 0 : j->art->mem.size() * sizeof(Pix)));
    if (room_)
        room_();
    tile_sync_ += !fonts_.worker();
    fonts_.post_ahead(
        [j] {
            bool built = cut(*j->art, j->w, j->h, j->angle, j->dir, j->slot, j->tile, j->cover,
                             j->angle ? j->span : nullptr, [&j] {
                if (j.use_count() > 1)
                    return true;
                tile_drops_++;
                return false;
            });
            if (built)
                j->done.store(true, std::memory_order_release);
            return built;
        },
        n, m);
    if (j->done.load(std::memory_order_acquire))
        j->art.reset();
    return j;
}

size_t Saver::cut_bytes(int side, int w, int h, int angle, Pt dir, bool slot)
{
    size_t p = sizeof(Pix), n;
    if (angle) {
        size_t box = (size_t)(((int64_t)w * 92682 + 65535) >> 16) + 1;
        n = box * box * (p + 1) + kPhases * (((size_t)w * w + 4 * box) * (p + 1) + 8 * box);
    } else if (dir.x) {
        n = (size_t)w * h * p + (kPhases - 1) * ((size_t)(w + 1) * h * p + 2 * (size_t)h);
    } else {
        n = (size_t)w * h * p + (kPhases - 1) * ((size_t)w * (h + 1) * p + 2 * (size_t)w);
    }
    switch (cut_form(side, w, h, angle, slot)) {
    case kCutBoxArea:
        return n + (size_t)((5 * w + 2) / 4) * ((5 * h + 2) / 4) * p;
    case kCutBoxUp:
        return n + (size_t)((4 * w + 2) / 5) * ((4 * h + 2) / 5) * p;
    case kCutBoxTurn:
        return n + (size_t)((5 * w + 2) / 4) * ((5 * w + 2) / 4) * p;
    default:
        return n;
    }
}

bool Saver::cut(const Image& src, int w, int h, int angle, Pt dir, bool slot, Image* tile, std::vector<uint8_t>* cover,
                SpanTile* span, const std::function<bool()>& go)
{
    int form = cut_form(std::min(src.w, src.h), w, h, angle, slot);
    Image box;
    const Image& from = cut_box(src, form, w, h, box);
    for (int k = 0; k < kPhases; k++) {
        if (!go())
            return false;
        fx sx = (fx)(wrap(k * dir.x, kPhases) * kOne / kPhases), sy = (fx)(wrap(k * dir.y, kPhases) * kOne / kPhases);
        cut_phase(from, form, w, h, angle, sx, sy, tile[k], cover[k]);
        if (span) {
            pack_spans(tile[k], cover[k], span[k]);
            decltype(tile[k].mem)().swap(tile[k].mem);
            std::vector<uint8_t>().swap(cover[k]);
        }
    }
    return true;
}

void Saver::settle_tiles(int64_t now)
{
    bool freed = false;
    for (Lane& l : lanes_) {
        for (TileJob* j : {l.job.get(), l.swap.get()})
            if (j && !j->settled && j->done.load(std::memory_order_acquire)) {
                j->settled = true;
                j->art.reset();
                size_t n = 0;
                for (int k = 0; k < kPhases; k++)
                    n += j->tile[k].mem.size() * sizeof(Pix) + j->cover[k].size() + j->span[k].bytes();
                j->charge.set(n);
            }
        if (l.spec->src != Src::Art || l.took)
            continue;
        if (l.swap && l.swap->done.load(std::memory_order_acquire)) {
            l.job = std::move(l.swap);
            freed = true;
        }
        if (now < lane_on(l) || !tile_of(l))
            continue;
        l.took = true;
        freed = freed || l.swap != nullptr;
        l.swap.reset();
        thumb_draws_ += !l.job->slot;
    }
    if (freed && freed_)
        freed_();
}

uint64_t Saver::swap_id(const Lane& l) const
{
    return (uint64_t)(scene_at_ + 1) << 8 | (uint64_t)(&l - lanes_.data() + 1);
}

bool Saver::swap_due(const Lane& l, int64_t now) const
{
    if (l.skip || l.took || !l.job || l.job->slot || l.swap || now >= lane_on(l))
        return false;
    for (const Lane& o : lanes_)
        if (o.swap)
            return false;
    return true;
}

uint64_t Saver::swap_want(int64_t now, size_t& bytes) const
{
    bytes = 0;
    for (const Lane& l : lanes_) {
        if (l.spec->src != Src::Art || !swap_due(l, now))
            continue;
        Art a = art_ ? art_() : Art{};
        if (!a.full)
            return 0;
        Scope scope(Fit::Kept, "saver");
        int w = px(l.spec->size), h = l.spec->tall ? px(l.spec->tall) : w;
        bytes = cut_bytes(std::min(a.full->w, a.full->h), w, h, turned(l.spec->angle) ? l.spec->angle : 0, l.dir, true);
        return swap_id(l);
    }
    return 0;
}

const Image* Saver::tile_image(int i, int phase, const uint8_t** cov) const
{
    const TileJob* j = has(i) && phase >= 0 && phase < kPhases ? tile_of(lanes_[(size_t)i]) : nullptr;
    if (j && !j->span[phase].mem.empty())
        j = nullptr;
    if (cov)
        *cov = j && !j->cover[phase].empty() ? j->cover[phase].data() : nullptr;
    return j ? &j->tile[phase] : nullptr;
}

size_t Saver::lane_tile_bytes(int i) const
{
    size_t n = 0;
    const Lane* l = has(i) ? &lanes_[(size_t)i] : nullptr;
    if (!l || !l->job)
        return 0;
    if (tile_of(*l))
        for (int k = 0; k < kPhases; k++)
            n += l->job->tile[k].mem.size() * sizeof(Pix) + l->job->cover[k].size() + l->job->span[k].bytes();
    else if (l->job->art && !l->job->slot)
        n += l->job->art->mem.size() * sizeof(Pix);
    if (l->swap && l->swap->done.load(std::memory_order_acquire))
        for (int k = 0; k < kPhases; k++)
            n += l->swap->tile[k].mem.size() * sizeof(Pix) + l->swap->cover[k].size() + l->swap->span[k].bytes();
    else if (l->swap)
        n += l->swap->bytes;
    return n;
}

void Saver::raster_views(std::vector<RasterView>& out) const
{
    out.clear();
    for (const Held& h : window_)
        if (h.ready)
            out.push_back({held_key(h.face, h.gid, h.px, h.angle, h.phase), &h.r});
}

const Saver::TileJob* Saver::tile_of(const Lane& l)
{
    return l.job && l.job->done.load(std::memory_order_acquire) ? l.job.get() : nullptr;
}

void Saver::prune(int64_t now)
{
    for (const Lane& l : lanes_)
        if (!l.skip && now >= l.out && now < l.out + ms(tok::motion_saverWhoosh)) {
            if (room_)
                room_();
            return;
        }
    size_t n = window_.size();
    window_.erase(std::remove_if(window_.begin(), window_.end(),
                                 [&](const Held& h) {
                                     if (h.mark == mark_)
                                         return false;
                                     if (!h.ready)
                                         fonts_.drop_direct(h.face, h.px, (int)h.gid, h.angle, h.phase);
                                     return true;
                                 }),
                  window_.end());
    if (window_.size() != n)
        reindex();
    if (room_)
        room_();
}

size_t Saver::window_bytes() const
{
    size_t n = 0;
    for (const Held& h : window_)
        n += h.r.cov.capacity();
    return n;
}

size_t Saver::tile_bytes() const
{
    size_t n = 0;
    for (size_t i = 0; i < lanes_.size(); i++)
        n += lane_tile_bytes((int)i);
    return n;
}

void Saver::mem_regions(std::vector<MemRegion>& out) const
{
    if (spare_)
        mem_region(out, "saver.spare", spare_->mem);
    if (ground_)
        mem_region(out, "saver.ground", ground_->mem);
    if (mv_g_)
        mem_region(out, "saver.mv", mv_g_->mem);
    for (const MvSlot* s : {&mv_slot_[0], &mv_slot_[1], &mv_slot_[2], &mv_card_, &mv_card_old_, &mv_ahead_})
        for (const std::shared_ptr<MvAtlas>& a : {s->job, s->wide})
            if (a && a->done.load(std::memory_order_acquire))
                mem_region(out, "saver.mvtext", a->cov);
    if (mv_fx_ && mv_fx_->done.load(std::memory_order_acquire))
        for (const std::vector<uint8_t>* v : {&mv_fx_->edge, &mv_fx_->leak, &mv_fx_->grain})
            mem_region(out, "saver.mvfx", *v);
    for (const Held& h : window_)
        mem_region(out, "saver.window", h.r.cov);
    for (const Lane& l : lanes_) {
        const TileJob* swap = l.swap && l.swap->done.load(std::memory_order_acquire) ? l.swap.get() : nullptr;
        for (const TileJob* j : {tile_of(l), swap})
            for (int k = 0; j && k < kPhases; k++) {
                mem_region(out, "saver.tiles", j->tile[k].mem);
                mem_region(out, "saver.tiles", j->cover[k]);
                mem_region(out, "saver.tiles", j->span[k].mem);
                mem_region(out, "saver.tiles", j->span[k].cov);
                mem_region(out, "saver.tiles", j->span[k].at);
                mem_region(out, "saver.tiles", j->span[k].x0);
                mem_region(out, "saver.tiles", j->span[k].x1);
            }
    }
}

Rect Saver::band(int i) const
{
    Scope scope(Fit::Kept, "saver");
    if (!has(i))
        return {};
    const Lane& l = lanes_[(size_t)i];
    if (l.skip)
        return {};
    if (l.spec->angle != 0)
        return kScreen;
    return Rect{0, l.rest.y + l.t.top, kPortraitW, l.rest.y + l.t.bottom}.intersect(kScreen);
}

bool Saver::changed(int64_t now) const
{
    Stage st = stage(now);
    return full_ || st != drawn_stage_ || scene_ != drawn_scene_ || scene_at_ != drawn_scene_at_ || st == Stage::In ||
           st == Stage::Out || st == Stage::Whoosh || ground_moving(now);
}

bool Saver::stale(int64_t now, bool pan) const
{
    Scope scope(Fit::Kept, "saver");
    if (mv_on_)
        return full_ || mv_wide_ || mv_moving(now) || mv_pos(now) != mv_drawn_ ||
               (mv_clk_run_ && !mv_card_up(now, mv_pos(now)));
    if (changed(now))
        return true;
    if (!pan)
        return false;
    for (const Lane& l : lanes_)
        if (moved(l, now))
            return true;
    return false;
}

bool Saver::drifting(int64_t now) const
{
    Scope scope(Fit::Kept, "saver");
    if (mv_on_)
        return mv_moving(now) || mv_pos(now) != mv_drawn_;
    for (const Lane& l : lanes_)
        if (drifted(l, now))
            return true;
    return false;
}

Rect Saver::damage(int64_t now) const
{
    Scope scope(Fit::Kept, "saver");
    if (changed(now))
        return kScreen;
    Rect d;
    for (size_t i = 0; i < lanes_.size(); i++) {
        if (!moved(lanes_[i], now))
            continue;
        if (lanes_[i].spec->angle != 0)
            return kScreen;
        d = d.unite(band((int)i));
    }
    return d.empty() ? Rect{} : Rect{0, d.y0, kPortraitW, d.y1};
}

int64_t Saver::wake_at(int64_t now) const
{
    Scope scope(Fit::Kept, "saver");
    int64_t w = event_at(now);
    auto take = [&](int64_t t) {
        if (t > now && (w < 0 || t < w))
            w = t;
    };
    bool timed = false;
    for (const Lane& l : lanes_) {
        take(step_at(l, now));
        timed = timed || (!l.time.empty() && lane_in(l, now));
    }
    if (fonts_.round_held())
        take(now + kHeldTickMs);
    int64_t p = timed && pos_ ? pos_() : -1;
    if (p >= 0)
        take(now + 1000 - p % 1000);
    return w;
}

int64_t Saver::event_at(int64_t now) const
{
    int64_t w = -1;
    auto take = [&](int64_t t) {
        if (t > now && (w < 0 || t < w))
            w = t;
    };
    take(cut_due_);
    take(key_until_);
    if (lay_n_ >= 0 || (by_whole_ && now == start_at_ && !wsrc_.expired()))
        take(now + kHeldTickMs);
    if (start_at_ >= 0) {
        take(light_at_);
        if (light_at_ >= 0)
            take(np_zoom() + legs_ms());
        if (hold_at_ >= 0) {
            take(out_at());
            take(out_at() + ms(tok::motion_saverFade));
            take(next_at());
            take(ask_from_ + kAskHoldMs);
        }
    } else {
        take(scene_at_);
        take(scene_end());
        take(scene_end() + ms(tok::motion_saverWhoosh));
    }
    int64_t ahead = 2 * kPhases * (int64_t)ms(tok::saver_aheadMs);
    for (const Lane& l : lanes_) {
        if (!l.skip && now < lane_on(l))
            take(lane_on(l) - ahead);
        if (!l.skip && l.spec->off) {
            take(lane_on(l));
            take(scene_at_ + secs_ms(l.spec->off));
        }
    }
    if (mv_on_)
        take(mv_lift());
    return w;
}

void Saver::draw_ground(Canvas& c, Rect r, int64_t now)
{
    Stage st = stage(now);
    bool scene = st == Stage::Scene || st == Stage::Whoosh || st == Stage::Gap;
    const Image* g = ramped() ? ramp_from_.get() : laid_ground();
    int a1 = 0, a2 = 0;
    pair_a(now, a1, a2);
    if (g && a1 >= 256 && a2 <= 0) {
        c.blit(*g, 0, 0);
        return;
    }
    c.fill(r, scene || g ? palette(dark_scheme()).bg : tok::color_black);
    if (g && a1 > 0)
        c.blit(*g, 0, 0, a1);
    if ((paired() || ramped()) && a2 > 0)
        c.blit(*frame_, 0, 0, a2);
}

bool Saver::draw_lane(Canvas& c, Lane& l, Pt p, Rect r, int64_t now)
{
    int a = alpha(l, now), j = steps_now(l, now) % kPhases;
    if (l.spec->src == Src::Art) {
        const TileJob* tj = tile_of(l);
        if (!tj) {
            tile_late_++;
            return true;
        }
        const Image &base = tj->tile[0], &img = tj->tile[j];
        const uint8_t* cov = tj->cover[j].empty() ? nullptr : tj->cover[j].data();
        int s = px(l.spec->size), h = rnd((int64_t)s * kR);
        if (l.spec->angle == 0 && !cov)
            c.blit(img, p.x, p.y - base.h, a);
        else if (l.spec->angle == 0)
            c.blit_edges(img, cov, wrap(j * l.dir.y, kPhases) != 0, p.x, p.y - base.h, a);
        else
            c.blit_spans(tj->span[j], p.x + (l.spec->angle > 0 ? h : 0) - base.w / 2,
                         p.y - (l.spec->angle > 0 ? 0 : h) - base.h / 2, a);
        return true;
    }
    int c0, c1;
    lane_copy_range(l, now, c0, c1);
    auto in_r = [&](const G& g, int k) { return !g.box.empty() && !glyph_rect(l, p, g, k).intersect(r).empty(); };
    auto put = [&](const G& g, int k, const GlyphRaster* gr, bool down) {
        Pt o = origin(l, p, g, k);
        o.y += down;
        if (gr->spans)
            c.spans(gr->cov.data(), gr->h, o.x + gr->xoff, o.y + gr->yoff, kWhite, a);
        else if (l.spec->angle == 90)
            c.coverage_turn(gr->cov.data(), gr->w, gr->h, o.x + gr->yoff, o.y - gr->xoff - gr->w, kWhite, a);
        else
            c.coverage(gr->cov.data(), gr->w, gr->h, o.x + gr->xoff, o.y + gr->yoff, kWhite, a);
    };
    bool fwd = l.spec->speed >= 0;
    if (now >= l.out) {
        for (int k = c0; k <= c1; k++) {
            size_t g0, g1;
            lane_copy_glyphs(l, k, l.t.g, g0, g1);
            for (size_t i = g0; i < g1; i++) {
                const G& g = l.t.g[fwd ? g1 - 1 - (i - g0) : i];
                if (!in_r(g, k))
                    continue;
                bool down = false;
                const GlyphRaster* gr = nearest(l, g, j, false, down);
                if (!gr)
                    break;
                if (gr->w > 0)
                    put(g, k, gr, down);
            }
        }
        return true;
    }
    for (int k = c0; k <= c1; k++) {
        size_t g0, g1;
        lane_copy_glyphs(l, k, l.t.g, g0, g1);
        for (size_t i = g0; i < g1; i++) {
            const G& g = l.t.g[i];
            if (!in_r(g, k))
                continue;
            bool down = false;
            const GlyphRaster* gr = nearest(l, g, j, true, down);
            if (gr && gr->w > 0)
                put(g, k, gr, down);
        }
    }
    return true;
}

void Saver::drew(int64_t now)
{
    full_ = false;
    mv_wide_ran_ = false;
    if (mv_on_) {
        mv_drawn_ = mv_pos(now);
        mv_drawn_calm_ = mv_calm(now);
        mv_drawn_on_ = mv_card_on(now);
        mv_last_ = mv_now(now);
        mv_shown_ = mv_mixing_ && mv_last_mix_ < 128 ? mv_old_pose_ : mv_froze_ ? mv_next_pose_ : mv_last_;
    }
    drawn_stage_ = stage(now);
    drawn_scene_ = scene_;
    drawn_scene_at_ = scene_at_;
    if (walk_ && drawn_stage_ == Stage::Scene && scene_ == walk_at_)
        walk_at_ = (walk_at_ + 1) % kTemplates;
}

void Saver::render(Canvas& c, int64_t now, Rect r)
{
    Scope scope(Fit::Kept, "saver");
    r = r.intersect(kScreen);
    if (r.empty())
        return;
    step(now);
    auto inside = [&](Rect b) { return b.empty() || (b.y0 >= r.y0 && b.y1 <= r.y1); };
    Rect keep = c.clip();
    c.set_clip(r);
    draw_ground(c, r, now);
    bool fresh = asked_at_ != now;
    if (fresh) {
        mark_++;
        fonts_.ahead_round();
        want_all(now);
    }
    for (bool tiles : {false, true})
        for (size_t i = 0; i < lanes_.size(); i++) {
            Lane& l = lanes_[i];
            if ((l.spec->src == Src::Art) != tiles)
                continue;
            Pt p = pen_of(l, now);
            Rect b = band((int)i);
            bool drawn = p.x == kNoPen || b.intersect(r).empty() || draw_lane(c, l, p, r, now);
            if (inside(b)) {
                l.drawn = drawn ? p : Pt{kNoPen, kNoPen};
                l.drawn_f = drawn ? fine_of(l, now) : Pt{kNoPen, kNoPen};
                l.drawn_a = alpha(l, now);
            }
        }
    if (fresh)
        prune(now);
    c.set_clip(keep);
    if (r.y0 == 0 && r.y1 == kPortraitH)
        drew(now);
}

int Saver::mv_w() { return kPortraitH; }

int Saver::mv_h() { return kPortraitH; }

void Saver::mv_stagger(const Words& w, const MvLine& l, const std::vector<uint32_t>& bytes, bool dense,
                       std::vector<int64_t>& at, int64_t median)
{
    at.assign(bytes.size(), 0);
    if (bytes.empty())
        return;
    std::vector<size_t> order(bytes.size());
    for (size_t k = 0; k < order.size(); k++)
        order[k] = k;
    std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) { return bytes[a] < bytes[b]; });
    int64_t step = ms(l.kind == MvKind::Lead ? tok::motion_mvLeadType : tok::motion_mvStagger);
    size_t w0 = 0, w1 = 0;
    if (l.main >= 0 && (size_t)l.main + 1 < w.wat.size()) {
        w0 = std::min<size_t>(w.wat[(size_t)l.main], w.words.size());
        w1 = std::min<size_t>(w.wat[(size_t)l.main + 1], w.words.size());
    }
    if (w1 > w0) {
        std::vector<size_t> of(order.size());
        std::vector<int64_t> count(w1 - w0, 0), seen(w1 - w0, 0);
        for (size_t k : order) {
            size_t c = w0;
            while (c + 1 < w1 && w.words[c + 1].byte <= bytes[k])
                c++;
            of[k] = c;
            count[c - w0]++;
        }
        int64_t tail = l.gap ? l.sung : l.hold;
        for (size_t k : order) {
            size_t c = of[k];
            int64_t span = std::max<int64_t>(0, (c + 1 < w1 ? w.words[c + 1].ms : tail) - w.words[c].ms);
            at[k] = w.words[c].ms + seen[c - w0]++ * std::min(step, span / count[c - w0]);
        }
        return;
    }
    int64_t sung = l.gap ? (median > 0 ? std::min(l.sung, median) : l.sung) : l.hold;
    int64_t spread = (sung * (dense ? tok::mvDenseSpread : tok::mvSpread) + kHalf) >> kFxBits;
    int64_t gap = order.size() > 1 ? std::min<int64_t>(step, spread / (int64_t)(order.size() - 1)) : 0;
    for (size_t k = 0; k < order.size(); k++)
        at[order[k]] = (int64_t)k * gap;
}

void Saver::mv_group(const Words& w, MvPlan& p, int& extra)
{
    int n = w.lines();
    p.of.assign((size_t)n, -1);
    for (int i = 0; i < n;) {
        MvLine l;
        l.ms = w.ms[(size_t)i];
        int j = i + 1;
        while (j < n && w.ms[(size_t)j] == l.ms)
            j++;
        for (int k = i; k < j; k++) {
            if (stripped(w.line(k)).empty())
                continue;
            if (l.main < 0)
                l.main = k;
            else if (l.sub < 0)
                l.sub = k;
            else
                extra++;
        }
        l.blank = l.main < 0;
        if (l.blank)
            l.main = i;
        for (int k = i; k < j; k++)
            p.of[(size_t)k] = (int)p.lines.size();
        p.lines.push_back(l);
        i = j;
    }
}

bool Saver::mv_kana(const Words& w, const std::vector<MvLine>& lines)
{
    for (const MvLine& l : lines)
        for (int k : {l.main, l.sub})
            if (!l.blank && k >= 0 && kana(w.line(k)))
                return true;
    return false;
}

Saver::MvPlan Saver::mv_plan(const Words& w, const std::vector<int32_t>& wide64)
{
    MvPlan p;
    int n = w.lines();
    if (n <= 0 || w.ms.size() != (size_t)n)
        return p;
    int extra = 0;
    mv_group(w, p, extra);
    if (extra)
        log_info("funeos: mv: %d lines past a main and a sub line at one time are not shown\n", extra);
    int64_t gap = ms(tok::motion_mvGap), fade = ms(tok::motion_saverWordFadeIn);
    int m = (int)p.lines.size();
    p.end = std::max(w.dur, p.lines.back().ms + gap);
    if (p.lines[0].ms > gap)
        p.gaps.push_back({0, p.lines[0].ms});
    for (int i = 0; i < m; i++) {
        MvLine& l = p.lines[(size_t)i];
        int64_t stamp = std::max<int64_t>(1, (i + 1 < m ? p.lines[(size_t)i + 1].ms : p.end) - l.ms), next = p.end;
        for (int k = i + 1; k < m && next == p.end; k++)
            next = p.lines[(size_t)k].blank ? next : p.lines[(size_t)k].ms;
        int32_t end = l.blank || (size_t)l.main >= w.end.size() ? -1 : w.end[(size_t)l.main];
        l.gap = !l.blank && next - l.ms > gap;
        l.hold = end >= 0 ? std::clamp<int64_t>(end, 1, stamp) : stamp;
        l.sung = l.blank ? 0 : l.gap && end < 0 ? std::min(stamp, gap / 2) : l.hold;
        if (l.gap)
            p.gaps.push_back({l.ms + l.sung, next});
        if (!l.blank) {
            if (p.first < 0)
                p.first = i;
            p.last = i;
        }
    }
    std::vector<MvSpan> spans;
    for (const MvSpan& s : p.gaps) {
        if (p.first < 0 || s.a <= p.lines[(size_t)p.first].ms)
            continue;
        if (!spans.empty() && s.a <= spans.back().b)
            spans.back().b = std::max(spans.back().b, s.b);
        else
            spans.push_back(s);
    }
    p.gaps = std::move(spans);
    std::vector<std::string> key((size_t)m);
    for (int i = 0; i < m; i++)
        if (!p.lines[(size_t)i].blank)
            key[(size_t)i] = mv_norm(w.line(p.lines[(size_t)i].main));
    int run = std::max(2, tok::mvChorusRun >> kFxBits);
    std::vector<int> id((size_t)m, -1), by, other((size_t)m, m), mark((size_t)m + 1, 0);
    for (int i = 0; i < m; i++)
        if (!key[(size_t)i].empty())
            by.push_back(i);
    std::sort(by.begin(), by.end(), [&](int x, int y) { return key[(size_t)x] < key[(size_t)y]; });
    for (size_t x = 0; x < by.size(); x++)
        id[(size_t)by[x]] = x && key[(size_t)by[x]] == key[(size_t)by[x - 1]] ? id[(size_t)by[x - 1]] : (int)x;
    for (int i = m - 2; i >= 0; i--)
        other[(size_t)i] = id[(size_t)i + 1] != id[(size_t)i] ? i + 1 : other[(size_t)i + 1];
    for (int d = 1; d < m; d++)
        for (int i = m - 1 - d, same = 0; i >= 0; i--) {
            same = id[(size_t)i] >= 0 && id[(size_t)i] == id[(size_t)(i + d)] ? same + 1 : 0;
            int len = std::min(same, d);
            if (len < run || other[(size_t)i] >= i + len)
                continue;
            mark[(size_t)i]++;
            mark[(size_t)(i + len)]--;
            mark[(size_t)(i + d)]++;
            mark[(size_t)(i + d + len)]--;
        }
    for (int i = 0, on = 0; i < m; i++) {
        on += mark[(size_t)i];
        p.lines[(size_t)i].chorus = p.lines[(size_t)i].chorus || on > 0;
    }
    std::vector<int64_t> deltas;
    bool was = false, after = true;
    int prev = -1;
    p.sections.push_back(0);
    for (int i = 0; i < m; i++) {
        MvLine& l = p.lines[(size_t)i];
        if (l.blank) {
            after = after || l.gap;
            continue;
        }
        l.entry = l.chorus && (!was || after);
        if (prev >= 0 && (l.chorus != was || after))
            p.sections.push_back(l.ms);
        if (prev >= 0 && !after)
            deltas.push_back(l.ms - p.lines[(size_t)prev].ms);
        was = l.chorus;
        after = l.gap;
        prev = i;
    }
    std::sort(p.sections.begin(), p.sections.end());
    p.sections.erase(std::unique(p.sections.begin(), p.sections.end()), p.sections.end());
    for (const MvSpan& s : p.gaps) {
        auto it = std::lower_bound(p.lines.begin(), p.lines.end(), s.b,
                                   [](const MvLine& l, int64_t x) { return l.ms < x; });
        if (s.b < p.end && it != p.lines.end() && it->ms == s.b)
            it->cut = !it->entry;
    }
    if (p.first >= 0 && p.lines[(size_t)p.first].ms > ms(tok::motion_mvOpen))
        p.lines[(size_t)p.first].cut = !p.lines[(size_t)p.first].entry;
    for (int64_t a : p.sections) {
        MvLine* at = nullptr;
        for (MvLine& l : p.lines)
            if (!l.blank && l.ms >= a) {
                at = &l;
                break;
            }
        if (at && a > 0)
            at->cut = !at->entry;
        p.chorus.push_back(at && at->chorus);
    }
    for (size_t j = 0; j < p.sections.size(); j++) {
        if (!p.chorus[j])
            continue;
        int64_t to = j + 1 < p.sections.size() ? p.sections[j + 1] : INT64_MAX;
        std::vector<int> seq;
        for (int i = 0; i < m; i++)
            if (!p.lines[(size_t)i].blank && p.lines[(size_t)i].ms >= p.sections[j] && p.lines[(size_t)i].ms < to)
                seq.push_back(i);
        if (seq.size() < 4)
            continue;
        MvLine& l = p.lines[(size_t)seq[seq.size() / 2]];
        l.entry = l.half = true;
        p.sections.insert(p.sections.begin() + (ptrdiff_t)j + 1, l.ms);
        p.chorus.insert(p.chorus.begin() + (ptrdiff_t)j + 1, 1);
        j++;
    }
    if (!deltas.empty()) {
        std::nth_element(deltas.begin(), deltas.begin() + (long)(deltas.size() / 2), deltas.end());
        p.median = deltas[deltas.size() / 2];
    }
    p.dense = p.median > 0 && p.median < ms(tok::motion_mvDense);
    p.kana = mv_kana(w, p.lines);
    int em = text_px(tok::mvLyric), over = 2 * px(tok::mvRuleOver),
        step = std::max(1, em + fx_round(fx_mul(tok::mvVertTrack, fx_int(em))));
    int cap = (kPortraitH - 2 * px(tok::saverBottomMargin) - over) / step;
    auto glyphs = [&](int k) {
        int c = 0;
        std::string_view t = w.line(k);
        for (const char *q = t.data(), *e = q + t.size(); q < e;)
            c += !blank_cp(utf8_next(q, e));
        return c;
    };
    for (MvLine& l : p.lines)
        if (!l.blank) {
            bool up = p.kana && vertical_text(w.line(l.main));
            l.kind = l.chorus ? (up ? MvKind::Lead : MvKind::Big) : up ? MvKind::Vert : MvKind::Small;
        }
    int64_t least = ms(tok::motion_mvShotMin), most = ms(tok::motion_mvShotMax);
    auto next_of = [&](int i) {
        int k = i + 1;
        while (k < m && p.lines[(size_t)k].blank)
            k++;
        return k;
    };
    auto until = [&](int i) {
        const MvLine& l = p.lines[(size_t)i];
        int k = next_of(i);
        return l.gap ? l.ms + l.sung : k < m ? p.lines[(size_t)k].ms : p.end;
    };
    for (int i = 0; i + 1 < m; i++) {
        MvLine &x = p.lines[(size_t)i], &y = p.lines[(size_t)i + 1];
        if (x.blank || y.blank || x.pair >= 0 || x.gap || y.entry || x.kind != y.kind ||
            (x.kind != MvKind::Vert && x.kind != MvKind::Lead) || until(i + 1) - x.ms > most)
            continue;
        if (x.kind == MvKind::Vert && (x.sub >= 0 || y.sub >= 0 || glyphs(x.main) > cap || glyphs(y.main) > cap))
            continue;
        x.pair = i + 1;
        y.pair = i;
    }
    int64_t row64 = 2 * (int64_t)(kPortraitW - 2 * px(tok::saverBottomMargin)) * 64;
    auto wide = [&](int i) {
        const MvLine& l = p.lines[(size_t)i];
        if (l.kind == MvKind::Vert || l.kind == MvKind::Lead)
            return glyphs(l.main) > cap;
        return l.main >= 0 && (size_t)l.main < wide64.size() && wide64[(size_t)l.main] > row64;
    };
    auto opens = [&](int i) {
        return i == p.first || std::binary_search(p.sections.begin(), p.sections.end(), p.lines[(size_t)i].ms);
    };
    struct Run {
        int a, b, seg;
    };
    std::vector<Run> runs;
    for (int i = next_of(-1), seg = -1; i < m;) {
        seg += opens(i);
        int j = next_of(i), b = i;
        bool two = !wide(i) && j < m && !opens(j) && p.lines[(size_t)j].pair < j && !wide(j);
        if (p.lines[(size_t)i].pair > i) {
            b = p.lines[(size_t)i].pair;
        } else if (two && until(j) - p.lines[(size_t)i].ms > most) {
            runs.push_back({i, i, seg});
            i = b = j;
        } else if (two) {
            b = j;
        }
        runs.push_back({i, b, seg});
        i = next_of(b);
    }
    auto span = [&](size_t a, size_t b) { return until(runs[b].b) - p.lines[(size_t)runs[a].a].ms; };
    std::vector<Run> merged;
    for (size_t q = 0; q < runs.size();) {
        size_t r = q;
        if (span(q, q) < least) {
            while (r + 1 < runs.size() && runs[r + 1].seg == runs[q].seg && span(q, r + 1) <= most &&
                   span(q, r) < least)
                r++;
            if (span(q, r) < least)
                r = q;
            if (r == q && !merged.empty() && merged.back().seg == runs[q].seg &&
                until(runs[q].b) - p.lines[(size_t)merged.back().a].ms <= most) {
                merged.back().b = runs[q].b;
                q++;
                continue;
            }
        }
        merged.push_back({runs[q].a, runs[r].b, runs[q].seg});
        q = r + 1;
    }
    for (const Run& r : merged) {
        MvLine& l = p.lines[(size_t)r.a];
        l.shot = true;
        p.blocks.push_back({l.ms, r.a, l.kind, !opens(r.a), l.chorus});
    }
    std::vector<uint32_t> bytes;
    std::vector<int64_t> at;
    for (MvLine& l : p.lines) {
        if (l.blank)
            continue;
        std::string_view t = w.line(l.main);
        bytes.clear();
        for (const char *c = t.data(), *e = c + t.size(); c < e;) {
            uint32_t b = (uint32_t)(c - t.data());
            if (!blank_cp(utf8_next(c, e)))
                bytes.push_back(b);
        }
        mv_stagger(w, l, bytes, p.dense, at, p.median);
        l.reveal = (at.empty() ? 0 : *std::max_element(at.begin(), at.end())) +
                   (l.kind == MvKind::Vert    ? ms(tok::motion_mvScatterMove)
                    : l.kind == MvKind::Lead  ? 2 * ms(tok::motion_mvLeadStep)
                    : l.kind == MvKind::Small ? ms(tok::motion_mvSmallIn)
                                              : fade);
    }
    return p;
}

int Saver::mv_line_at(const MvPlan& p, int64_t pos)
{
    auto it = std::upper_bound(p.lines.begin(), p.lines.end(), pos,
                               [](int64_t v, const MvLine& l) { return v < l.ms; });
    return (int)(it - p.lines.begin()) - 1;
}

constexpr double kMvRollRad = tok::mvRoll / 65536.0 * M_PI / 180;
static_assert(!board::kMvSmooth ||
              1 - kMvRollRad * kMvRollRad / 2 >= kSmoothMin * (tok::mvZoom / 65536.0) * (tok::mvReframe / 65536.0));
static_assert(!board::kMvSmooth || kMvRollRad / (1 - kMvRollRad * kMvRollRad / 2) <= kSmoothShear);

std::vector<Saver::MvTake> Saver::mv_shots(const MvPlan& p, const MvWalk& w)
{
    const double g = mv_h(), sw = kPortraitW, sh = kPortraitH, step = tok::mvZoom / 65536.0,
                 tight = step * tok::mvReframe / 65536.0, least = std::max(sw, sh) / g,
                 apart = tok::mvShotApart / 65536.0, overlap = tok::mvShotOverlap / 65536.0, lo = sw / (2 * least);
    const int64_t up = ms(tok::motion_mvFlashUp), hold = ms(tok::motion_mvFlashHold), cut = ms(tok::motion_mvCut),
                  swap = std::max<int64_t>(1, cut / 3) + (cut - cut / 2), open = ms(tok::motion_mvOpen),
                  lineless = std::max<int64_t>(1, ms(tok::motion_mvLineless)),
                  piece = std::max<int64_t>(1, ms(tok::motion_mvGapShot));
    auto shot_at = [&](const MvSpan& s) {
        auto it = std::lower_bound(p.lines.begin(), p.lines.end(), s.b,
                                   [](const MvLine& l, int64_t x) { return l.ms < x; });
        bool entry = it != p.lines.end() && it->ms == s.b && it->entry;
        return std::make_pair(entry ? s.b - hold : s.b - swap, entry);
    };
    auto line_of = [&](int64_t a) {
        for (const MvLine& l : p.lines)
            if (!l.blank && l.ms >= a)
                return &l;
        return (const MvLine*)nullptr;
    };
    std::vector<MvTake> shots;
    const MvLine* lead = p.first >= 0 ? &p.lines[(size_t)p.first] : nullptr;
    bool card = lead && lead->ms >= up + hold;
    int64_t go = !card ? 0 : lead->entry ? lead->ms - hold : lead->ms > open ? lead->ms - swap : lead->ms;
    int64_t fall = card ? std::min(std::max(open, w.landed < 0 ? go : w.landed), go) : 0;
    if (card && go > fall)
        shots.push_back({fall, go, MvScene::Intro, false, 2, 0, -1, g / 2, g / 2});
    for (size_t j = 0; j < p.sections.size(); j++) {
        int64_t a = p.sections[j], b = j + 1 < p.sections.size() ? p.sections[j + 1] : std::max(p.end, a + 1);
        const MvLine* l = line_of(a);
        bool chorus = j < p.chorus.size() && p.chorus[j];
        MvScene k = l && l->entry ? (l->half ? MvScene::Half : MvScene::Entry) : MvScene::White;
        if (j == 0 && card)
            a = go;
        else if (l && l->entry && l->ms >= up + hold)
            a = l->ms - hold;
        else if (j > 0 && l)
            a = l->ms - swap;
        int64_t gap_at = -1;
        bool outro = false;
        for (const MvSpan& s : p.gaps) {
            if (s.a <= a && a <= s.b && s.b < p.end && j > 0) {
                auto [at, entry] = shot_at(s);
                a = at;
                k = entry ? (l && l->half ? MvScene::Half : MvScene::Entry) : MvScene::White;
            } else if (a < s.a && s.a < b) {
                gap_at = s.a + up;
                outro = s.b >= p.end;
            }
        }
        if (!shots.empty())
            shots.back().end = std::min(shots.back().end, a);
        shots.push_back({a, gap_at >= 0 ? gap_at : b, k, chorus, 0, 0, 0, g / 2, g / 2, (int)j});
        if (gap_at >= 0)
            shots.push_back({gap_at, b, outro ? MvScene::Outro : MvScene::Gap, false, 0, 0, 0, g / 2, g / 2, (int)j});
    }
    for (size_t i = 0; i + 1 < shots.size(); i++)
        shots[i].end = std::min(shots[i].end, shots[i + 1].at);
    for (size_t k = 0, b = 0; w.landed >= 0 && !shots.empty() && b < p.blocks.size(); b++) {
        int64_t at = p.blocks[b].ms - swap;
        if (!p.blocks[b].hard || at < w.landed)
            continue;
        while (k + 1 < shots.size() && shots[k + 1].at <= at)
            k++;
        MvTake t = shots[k];
        bool lined = t.kind == MvScene::White || t.kind == MvScene::Entry || t.kind == MvScene::Half ||
                     t.kind == MvScene::Face;
        if (at <= t.at || at >= t.end || !lined)
            continue;
        shots[k].end = at;
        t.at = at;
        t.kind = t.chorus ? MvScene::Face : MvScene::White;
        t.block = (int)b;
        shots.insert(shots.begin() + (ptrdiff_t)++k, t);
    }
    if (!shots.empty() && shots[0].kind == MvScene::Intro) {
        int64_t a = shots[0].at, len = shots[0].end - a, n = std::max<int64_t>(1, len / lineless);
        shots[0].end = a + len / n;
        for (int64_t k = n - 1; k >= 1; k--)
            shots.insert(shots.begin() + 1, {a + len * k / n, a + len * (k + 1) / n, MvScene::White, false, 2, 0, 0,
                                             g / 2, g / 2});
    }
    double tau = std::max(1.0, (double)ms(tok::motion_mvPanRamp)),
           drift = sw * tok::mvHoldPan / 65536.0 / 1000 / least *
                   (piece + tok::mvPanRamp / 65536.0 * tau * 2 * (1 - std::exp(-(double)piece / tau)));
    bool roomy = (g - 2 * lo - drift) * least / sw >= apart - 1e-9;
    for (size_t i = 0; i < shots.size(); i++) {
        if (shots[i].kind != MvScene::Gap && shots[i].kind != MvScene::Outro)
            continue;
        int64_t a = shots[i].at, len = shots[i].end - a, n = roomy ? (len + piece - 1) / piece : 1;
        for (int64_t k = n - 1; k >= 1; k--)
            shots.insert(shots.begin() + (ptrdiff_t)i + 1,
                         {a + len * k / n, a + len * (k + 1) / n, MvScene::Floor, false, 0, 0, 0, g / 2, g / 2,
                          shots[i].sec});
        if (n > 1) {
            shots[i].end = a + len / n;
            shots[i].dir = shots[i].kind == MvScene::Outro && w.ends[0] < w.ends[1] ? 1 : -1;
        }
        i += (size_t)std::max<int64_t>(0, n - 1);
    }
    int last = 0, entry_sign = 0, tilts = card && go > fall ? 1 : 0;
    for (MvTake& s : shots)
        if (s.kind == MvScene::Entry || s.kind == MvScene::Half) {
            entry_sign = s.kind == MvScene::Entry ? (entry_sign ? -entry_sign : 1) : entry_sign;
            s.sign = s.kind == MvScene::Entry ? entry_sign : -entry_sign;
        }
    auto walks = [&](const MvTake& s) {
        return w.landed >= 0 && s.at >= w.landed && (!w.subjects.empty() || !w.thirds.empty());
    };
    std::vector<std::pair<int, int>> pool = w.thirds;
    pool.insert(pool.end(), w.subjects.begin(), w.subjects.end());
    const size_t nt = w.thirds.size();
    std::vector<size_t> third_q, face_q;
    for (size_t k = 0; k < pool.size(); k++)
        (k < nt ? third_q : face_q).push_back(k);
    int last_face = -1, last_pan = -1;
    bool last_third = true;
    std::vector<int> verse_of(p.sections.size(), 0);
    for (size_t j = 0, n = 0; j < p.sections.size(); j++) {
        verse_of[j] = (int)n;
        n += j >= p.chorus.size() || !p.chorus[j];
    }
    std::vector<MvTake> one(1);
    auto pose_at = [&](const MvTake& t, int64_t at) {
        one[0] = t;
        return mv_pose(p, one, at);
    };
    struct Box {
        double x0, y0, x1, y1, z;
    };
    auto box = [&](const MvPose& ps) {
        Box b{1e9, 1e9, -1e9, -1e9, ps.scale / 65536.0};
        for (double qx : {0.0, sw})
            for (double qy : {0.0, sh}) {
                double x = 0, y = 0;
                mv_unview(ps, qx, qy, x, y);
                b.x0 = std::min(b.x0, x);
                b.y0 = std::min(b.y0, y);
                b.x1 = std::max(b.x1, x);
                b.y1 = std::max(b.y1, y);
            }
        return b;
    };
    auto apart_of = [&](const Box& a, const Box& b) {
        double hi = std::max(a.z, b.z), z = std::min(a.z, b.z);
        if (hi >= z * step - 1e-9)
            return 1e9;
        double w = std::max(a.x1 - a.x0, b.x1 - b.x0), h = std::max(a.y1 - a.y0, b.y1 - b.y0),
               ix = std::max(0.0, std::min(a.x1, b.x1) - std::max(a.x0, b.x0)),
               iy = std::max(0.0, std::min(a.y1, b.y1) - std::max(a.y0, b.y0)),
               un = (a.x1 - a.x0) * (a.y1 - a.y0) + (b.x1 - b.x0) * (b.y1 - b.y0) - ix * iy,
               d = std::hypot((a.x0 + a.x1 - b.x0 - b.x1) / (2 * w), (a.y0 + a.y1 - b.y0 - b.y1) / (2 * h));
        return ix * iy > overlap * un + 1e-9 ? std::min(d, apart - 1e-6) : d;
    };
    auto dress = [&](size_t i, size_t k) {
        MvTake t = shots[i];
        t.sx = pool[k].first;
        t.sy = pool[k].second;
        if (t.move == 2)
            t.dir = tilts % 2 ? 1 : -1;
        else if (!t.chorus) {
            t.move = 1;
            t.dir = t.sec >= 0 && verse_of[(size_t)t.sec] % 2 ? -1 : 1;
            t.z = k < nt ? tight : 0;
        }
        if (t.kind == MvScene::Face) {
            double far = -1;
            for (const auto& [x, y] : w.subjects)
                if (double d = std::hypot(x - t.sx, y - t.sy); d > far) {
                    far = d;
                    t.tx = x;
                    t.ty = y;
                }
            if (last_pan >= 0 && (shots[(size_t)last_pan].sx != t.sx || shots[(size_t)last_pan].sy != t.sy)) {
                t.tx = shots[(size_t)last_pan].sx;
                t.ty = shots[(size_t)last_pan].sy;
            }
        }
        return t;
    };
    std::vector<int64_t> used(pool.size(), -1);
    int64_t clock = 0;
    auto tallest = [&](size_t i) {
        int h = 0;
        for (const MvLine& l : p.lines)
            if (!l.blank && l.ms >= shots[i].at && l.ms < shots[i].end)
                h = std::max(h, l.tall);
        return h;
    };
    auto same = [](const MvPose& a, const MvPose& b) {
        return a.scale == b.scale && a.sx == b.sx && a.sy == b.sy && a.ax == b.ax && a.ay == b.ay && a.roll == b.roll;
    };
    auto room = [&](size_t i, size_t k) {
        MvTake t = dress(i, k);
        MvScene next = i + 1 < shots.size() ? shots[i + 1].kind : MvScene::Intro;
        bool on = next == MvScene::Entry || next == MvScene::Half || next == MvScene::Gap || next == MvScene::Outro;
        double band = sh / kMvBands, bwid = sw / kMvBands;
        std::vector<char> busy((size_t)kMvBands, 0);
        std::vector<int64_t> at;
        int64_t stop = t.end;
        for (size_t j = 0; j < p.lines.size(); j++)
            if (!p.lines[j].blank && p.lines[j].ms >= t.at && p.lines[j].ms < t.end) {
                int64_t e = mv_off_at(p, (int)j) + mv_out();
                e = on ? e : std::min(e, t.end);
                stop = std::max(stop, e);
                at.push_back(p.lines[j].ms);
                at.push_back(std::max(p.lines[j].ms + 1, e) - 1);
            }
        for (int64_t a = t.at; a < stop; a += kMvPathMs)
            at.push_back(a);
        std::sort(at.begin(), at.end());
        MvPose was{};
        for (size_t n = 0; n < at.size(); n++) {
            MvPose ps = at[n] < t.end ? pose_at(t, at[n]) : pose_at(shots[i + 1], at[n]);
            if (n > 0 && same(ps, was))
                continue;
            was = ps;
            for (const auto& [ux, uy] : w.subjects) {
                double x = 0, y = 0;
                mv_toview(ps, ux, uy, x, y);
                if (x + bwid / 2 <= 0 || x - bwid / 2 >= sw || y + band / 2 <= 0 || y - band >= sh)
                    continue;
                int row = std::clamp((int)std::floor(y / band), 0, kMvBands - 1);
                busy[(size_t)row] = busy[(size_t)std::max(0, row - 1)] = 1;
            }
        }
        for (const MvLine& l : p.lines) {
            fx y = l.kind == MvKind::Big || l.kind == MvKind::Lead ? tok::mvBigY : tok::mvSmallY;
            if (!l.blank && l.ms >= t.at && l.ms < t.end && l.low > 0 &&
                !mv_reach(busy, l.low, fx_round(fx_mul(y, fx_int(kPortraitH)))))
                return false;
        }
        return true;
    };
    std::vector<int8_t> roomed;
    size_t room_key = SIZE_MAX;
    auto has_room = [&](size_t i, size_t k) {
        size_t key = i * 16 + (size_t)shots[i].kind;
        if (room_key != key) {
            roomed.assign(pool.size(), -1);
            room_key = key;
        }
        if (roomed[k] < 0)
            roomed[k] = room(i, k) ? 1 : 0;
        return roomed[k] == 1;
    };
    auto pivot = [&](const MvTake& b, MvTake h) {
        bool pan = b.kind == MvScene::Face;
        double hx = sw / (2 * step), hy = sh / (2 * step), cx = hx * 2 >= g ? g / 2 : std::clamp(h.sx, hx, g - hx),
               cy = hy * 2 >= g ? g / 2 : std::clamp(h.sy, hy, g - hy);
        h.tx = h.sx;
        h.ty = h.sy;
        h.sx = std::clamp(pan ? b.tx : b.sx, cx - hx, cx + hx);
        h.sy = std::clamp(pan ? b.ty : b.sy, cy - hy, cy + hy);
        h.to = true;
        return h;
    };
    auto pivots = [&](size_t i) {
        return i > 0 && shots[i].kind == MvScene::Half && walks(shots[i]) &&
               (shots[i - 1].kind == MvScene::Face || shots[i - 1].kind == MvScene::White);
    };
    auto choose = [&](size_t i, bool face) {
        bool fixed =
            i + 1 < shots.size() && (shots[i + 1].kind == MvScene::Entry || shots[i + 1].kind == MvScene::Half);
        Box before[2], next = fixed ? box(pose_at(shots[i + 1], shots[i + 1].at)) : Box{},
                       settled = fixed ? box(pose_at(shots[i + 1], shots[i + 1].end - 1)) : Box{};
        int nb = 0;
        for (size_t back = 1; back <= (face ? 1u : 2u) && back <= i; back++, nb++) {
            const MvTake& b = shots[i - back];
            before[nb] = box(pose_at(b, b.end - 1));
            if (b.kind == MvScene::Gap || b.kind == MvScene::Outro)
                before[nb].z = least;
        }
        std::vector<double> sc(pool.size(), 1e9), seen(pool.size(), 1e9), two(pool.size(), 1e9),
            calm(pool.size(), 1e9);
        for (size_t k = 0; k < pool.size(); k++) {
            MvTake t = dress(i, k);
            Box open = box(pose_at(t, t.at));
            if (nb > 0)
                seen[k] = apart_of(open, before[0]);
            if (fixed) {
                Box last = box(pose_at(t, t.end - 1)), in = next, out = settled;
                if (pivots(i + 1)) {
                    MvTake h = pivot(t, shots[i + 1]);
                    in = box(pose_at(h, h.at));
                    out = box(pose_at(h, h.end - 1));
                }
                seen[k] = std::min(seen[k], apart_of(last, in));
                calm[k] = apart_of(last, out);
            }
            if (nb > 1)
                two[k] = apart_of(open, before[1]);
            sc[k] = std::min({seen[k], two[k], calm[k]});
        }
        int avoid = -1;
        if (!face && fixed && shots[i + 1].kind == MvScene::Entry)
            for (size_t n = 0; avoid < 0 && n < face_q.size(); n++)
                if ((int)face_q[n] != last_face)
                    avoid = (int)face_q[n];
        auto ok = [&](size_t k) { return sc[k] >= apart - 1e-9 && (int)k != avoid; };
        bool lean = face || shots[i].tall > 0, real = shots[i].kind == MvScene::Face, high = shots[i].tall > 0;
        auto fit = [&](size_t n) { return !lean || has_room(i, n); };
        auto fresh = [&](size_t n) { return !high || (fit(n) && (int)n != last_face); };
        int k = -1;
        bool shown = shots[i].kind == MvScene::White && shots[i].move == 2;
        auto score = [&](size_t n) { return n < w.card.size() ? w.card[n] : 0; };
        for (size_t n = 0; shown && n < pool.size(); n++)
            if (ok(n) && (k < 0 || score(n) < score((size_t)k)))
                k = (int)n;
        for (size_t n = 0; real && last_pan >= 0 && k < 0 && n < face_q.size(); n++)
            if (pool[face_q[n]].first == shots[(size_t)last_pan].tx &&
                pool[face_q[n]].second == shots[(size_t)last_pan].ty &&
                ((int)face_q[n] != last_face || shots[i - 1].kind != MvScene::Face) && ok(face_q[n]) &&
                has_room(i, face_q[n]))
                k = (int)face_q[n];
        if (face) {
            for (size_t n = 0; k < 0 && n < face_q.size(); n++)
                if ((int)face_q[n] != last_face && ok(face_q[n]) && has_room(i, face_q[n])) {
                    k = (int)face_q[n];
                    face_q.erase(face_q.begin() + (ptrdiff_t)n);
                    face_q.push_back((size_t)k);
                }
        } else {
            std::vector<size_t> lru;
            for (size_t n = 0; n < pool.size(); n++)
                lru.push_back(n);
            std::stable_sort(lru.begin(), lru.end(), [&](size_t a, size_t b) {
                bool ta = (a < nt) == last_third, tb = (b < nt) == last_third;
                return ta != tb ? tb : used[a] < used[b];
            });
            for (size_t n = 0; k < 0 && n < lru.size(); n++)
                if (ok(lru[n]) && fresh(lru[n]))
                    k = (int)lru[n];
        }
        for (size_t n = 0; !real && k < 0 && n < third_q.size(); n++)
            if (ok(third_q[n]) && fresh(third_q[n]))
                k = (int)third_q[n];
        bool fell = k < 0;
        auto rank = [&](size_t n) {
            return std::make_tuple((int)n != avoid, std::min(seen[n], apart), std::min(two[n], apart), calm[n]);
        };
        auto can = [&](size_t n) {
            return fit(n) && (!real || n >= nt) && (!(real || high) || (int)n != last_face);
        };
        bool roomy = false;
        for (size_t n = 0; fell && n < pool.size(); n++)
            roomy = roomy || can(n);
        for (size_t n = 0; fell && n < pool.size(); n++)
            if ((!roomy || can(n)) && (!high || (int)n != last_face))
                k = k < 0 || rank(n) > rank((size_t)k) ? (int)n : k;
        if (k >= 0 && !face) {
            used[(size_t)k] = clock++;
            last_third = (size_t)k < nt;
        }
        if ((face || high) && k >= 0)
            last_face = k;
        bool met = high && k >= 0 && ok((size_t)k) && fit((size_t)k);
        shots[i].fell = !fell || k < 0 || met ? 0 : seen[(size_t)k] >= apart - 1e-9 ? 1 : 2;
        if (shown && k >= 0) {
            shots[i].card = score((size_t)k);
            shots[i].least = fell ? -1 : shots[i].card;
        }
        return k;
    };
    bool tail = false;
    for (size_t i = 0; i < shots.size(); i++) {
        MvTake& s = shots[i];
        if (s.kind == MvScene::Intro || s.kind == MvScene::Gap || s.kind == MvScene::Outro) {
            tail = s.kind == MvScene::Outro;
            if (s.kind == MvScene::Outro)
                s.sign = last ? -last : 1;
            if (s.kind == MvScene::Outro)
                last = s.sign;
            continue;
        }
        if (s.kind == MvScene::Floor) {
            const MvTake& b = shots[i - 1];
            double x = b.kind == MvScene::Floor ? b.sx : b.dir < 0 ? lo : b.dir > 0 ? g - lo : g / 2;
            s.sx = x * 2 <= g ? g - lo : lo;
            s.z = least;
            if (tail) {
                s.card = w.ends[s.sx * 2 < g ? 0 : 1];
                s.least = std::min(w.ends[0], w.ends[1]);
            }
            continue;
        }
        if (s.kind == MvScene::Entry || s.kind == MvScene::Half) {
            last = s.sign;
            if (s.kind == MvScene::Half && i > 0 && shots[i - 1].kind == MvScene::Entry && walks(s)) {
                int k = choose(i, true);
                s.sx = k < 0 ? g / 2 : pool[(size_t)k].first;
                s.sy = k < 0 ? g / 2 : pool[(size_t)k].second;
            } else if (pivots(i)) {
                s = pivot(shots[i - 1], s);
            }
            continue;
        }
        if (s.kind == MvScene::Face && walks(s) && !face_q.empty() &&
            std::none_of(face_q.begin(), face_q.end(),
                         [&](size_t k) { return (int)k != last_face && has_room(i, k); })) {
            s.kind = MvScene::White;
            s.move = 1;
            s.dir = s.sec >= 0 && verse_of[(size_t)s.sec] % 2 ? -1 : 1;
            s.tall = std::max(1, tallest(i));
        }
        int k = walks(s) ? choose(i, s.kind == MvScene::Face) : -1;
        if (k >= 0)
            s = dress(i, (size_t)k);
        else
            s.sx = s.sy = s.tx = s.ty = g / 2;
        if (s.kind == MvScene::Face) {
            last_pan = (int)i;
            for (size_t n : face_q)
                if (pool[n].first == s.tx && pool[n].second == s.ty)
                    last_face = (int)n;
        }
        if (s.move == 2)
            s.dir = tilts++ % 2 ? 1 : -1;
        else if (!s.chorus) {
            s.move = 1;
            s.dir = s.sec >= 0 && verse_of[(size_t)s.sec] % 2 ? -1 : 1;
        }
    }
    for (MvTake& s : shots)
        if (s.kind == MvScene::Entry || s.kind == MvScene::Half) {
            MvPose a = pose_at(s, s.at);
            s.ax = a.ax / 65536.0;
            s.ay = a.ay / 65536.0;
            s.anchored = true;
        }
    return shots;
}

Saver::MvPose Saver::mv_pose(const MvPlan& p, const std::vector<MvTake>& shots, int64_t pos)
{
    const double g = mv_h(), sw = kPortraitW, sh = kPortraitH, rest = tok::mvZoom / 65536.0;
    const double reframe = tok::mvReframe / 65536.0, roll = tok::mvRoll / 65536.0, least = std::max(sw, sh) / g;
    const int64_t land = std::max<int64_t>(1, ms(tok::motion_mvReframeEnd));
    const double tilt_tau = std::max(1.0, (double)ms(tok::motion_mvTilt)),
                 pull = tok::mvGapPull / 65536.0,
                 roll_tau = std::max(1.0, (double)ms(tok::motion_mvRoll)),
                 rate = sw * (tok::mvHoldPan / 65536.0) / 1000, travel = sh * (tok::mvTilt / 65536.0),
                 ramp = tok::mvPanRamp / 65536.0, ramp_tau = std::max(1.0, (double)ms(tok::motion_mvPanRamp)),
                 high = sh * (1 - tok::mvSmallY / 65536.0) / 2;
    MvPose o;
    auto put = [&](double sx, double sy, double ax, double ay, double s, double r) {
        o.sx = (fx)std::lround(sx * kOne);
        o.sy = (fx)std::lround(sy * kOne);
        o.ax = (fx)std::lround(ax * kOne);
        o.ay = (fx)std::lround(ay * kOne);
        o.scale = (fx)std::lround(s * kOne);
        o.roll = (fx)std::lround(r * kOne);
    };
    auto anchor = [&](double sx, double sy, double tx, double ty, double s, double& ax, double& ay) {
        double hx = sw / (2 * s), hy = sh / (2 * s);
        double cx = hx * 2 >= g ? g / 2 : std::clamp(tx, hx, g - hx),
               cy = hy * 2 >= g ? g / 2 : std::clamp(ty, hy, g - hy);
        ax = sw / 2 + s * (sx - cx);
        ay = sh / 2 + s * (sy - cy);
    };
    put(g / 2, g / 2, sw / 2, sh / 2, rest, 0);
    if (p.sections.empty() || pos < 0 || shots.empty() || pos < shots[0].at)
        return o;
    auto it = std::upper_bound(shots.begin(), shots.end(), pos, [](int64_t v, const MvTake& x) { return v < x.at; });
    size_t i = (size_t)(it - shots.begin()) - 1;
    const MvTake& s = shots[i];
    double t = (double)(pos - s.at), d = (double)std::max<int64_t>(1, s.end - s.at);
    auto ends = [&](double u) {
        double v = std::min(u, d);
        return ramp_tau * (1 - std::exp(-v / ramp_tau) + std::exp((v - d) / ramp_tau) - std::exp(-d / ramp_tau));
    };
    auto lean = [&](double u) {
        double e = std::exp(-u / roll_tau), f = std::exp(-(double)land / roll_tau);
        return u >= land ? 0.0 : (e - f) / (1 - f);
    };
    struct Rest {
        double sx = 0, sy = 0, ax = 0, ay = 0, z = 0, r = 0;
    };
    double hx = sw / (2 * rest), hy = sh / (2 * rest);
    double cx = std::clamp(s.sx, hx, g - hx);
    MvShot kind = s.kind == MvScene::Gap     ? MvShot::Gap
                  : s.kind == MvScene::Floor ? MvShot::Floor
                  : s.kind == MvScene::Face  ? MvShot::Face
                  : s.kind == MvScene::Outro ? MvShot::Outro
                  : s.kind == MvScene::Entry ? MvShot::Entry
                  : s.kind == MvScene::Half  ? MvShot::Half
                  : s.kind == MvScene::Intro ? MvShot::Intro
                  : s.move == 2              ? MvShot::Tilt
                  : s.move == 1              ? MvShot::Pan
                                             : MvShot::Hold;
    Rest k;
    auto centred = [&](double x, double y, double z) {
        k.sx = x;
        k.sy = y;
        k.ax = sw / 2;
        k.ay = sh / 2;
        k.z = z;
    };
    switch (kind) {
    case MvShot::Gap:
    case MvShot::Outro: {
        double r = s.kind == MvScene::Outro ? s.sign * roll * lean(t) : 0, c = std::abs(std::cos(r * M_PI / 180)),
               n = std::abs(std::sin(r * M_PI / 180)), fill = std::max(sw * c + sh * n, sw * n + sh * c) / g,
               e = std::max(1.0, d * pull),
               q = d < ms(tok::motion_mvShotMin) ? 0 : std::min(1.0, (1 - std::exp(-t / e)) / (1 - std::exp(-d / e))),
               sc = std::exp(std::log(rest) + (std::log(fill) - std::log(rest)) * q);
        double z = std::max(fill, sc), hb = (sw * c + sh * n) / (2 * z),
               x = g / 2 + s.dir * (g / 2 - sw / (2 * least)) * q;
        centred(hb * 2 >= g ? g / 2 : std::clamp(x, hb, g - hb), g / 2, z);
        k.r = r;
        break;
    }
    case MvShot::Entry:
    case MvShot::Half: {
        auto scale_at = [&](double u) { return rest * (1 + (reframe - 1) * mv_settle((int64_t)u) / 65536.0); };
        double ax = s.ax, ay = s.ay;
        if (!s.anchored)
            anchor(s.sx, s.sy, s.to ? s.tx : s.sx, s.to ? s.ty : s.sy, rest, ax, ay);
        const double times[] = {0, 458, 1000, 2000, 3500, 5000, (double)land, d};
        for (int round = 0; round < 8 && !s.anchored; round++) {
            double dx = 0, dy = 0;
            for (double u : times) {
                double sc = scale_at(u), r = s.sign * roll * lean(u) * M_PI / 180, c = std::cos(r), n = std::sin(r);
                for (double qx : {0.0, sw})
                    for (double qy : {0.0, sh}) {
                        double vx = (qx - ax) / sc, vy = (qy - ay) / sc;
                        double px = s.sx + c * vx - n * vy, py = s.sy + n * vx + c * vy;
                        dx = px < 0 ? std::min(dx, px) : px > g ? std::max(dx, px - g) : dx;
                        dy = py < 0 ? std::min(dy, py) : py > g ? std::max(dy, py - g) : dy;
                    }
            }
            if (std::abs(dx) < 0.5 && std::abs(dy) < 0.5)
                break;
            ax += dx * rest;
            ay += dy * rest;
        }
        k.sx = s.sx;
        k.sy = s.sy;
        k.ax = ax;
        k.ay = ay;
        k.z = scale_at(t);
        k.r = s.sign * roll * lean(t);
        break;
    }
    case MvShot::Face: {
        double z = rest * reframe, hw = sw / (2 * z), hh = sh / (2 * z), up = high / z;
        auto at = [&](double v, double h) { return h * 2 >= g ? g / 2 : std::clamp(v, h, g - h); };
        double x0 = at(s.sx, hw), y0 = at(s.sy + up, hh), x1 = at(s.tx, hw), y1 = at(s.ty + up, hh),
               dist = std::hypot(x1 - x0, y1 - y0), lift = ramp * rate / z, bump = lift * ends(d),
               share = bump > dist ? dist / bump : 1, run = (dist - share * bump) * t / d + share * lift * ends(t),
               q = dist > 0 ? std::min(1.0, run / dist) : 0;
        centred(x0 + (x1 - x0) * q, y0 + (y1 - y0) * q, z);
        break;
    }
    case MvShot::Intro:
    case MvShot::Tilt: {
        double room = std::max(0.0, g - sh / rest), dist = std::min(travel / rest, room);
        double run = dist * (1 - std::exp(-t / tilt_tau));
        int dir = s.sy * 2 < g ? 1 : s.sy * 2 > g ? -1 : s.dir;
        centred(cx, (dir < 0 ? g - hy : hy) + dir * std::min(room, run), rest);
        break;
    }
    case MvShot::Floor:
    case MvShot::Pan: {
        double z = s.z > 0 ? s.z : rest, hw = sw / (2 * z), hh = sh / (2 * z),
               x = hw * 2 >= g ? g / 2 : std::clamp(s.sx, hw, g - hw),
               y = hh * 2 >= g ? g / 2 : std::clamp(s.sy + (s.z > 0 ? 0 : high / z), hh, g - hh), v = rate / z;
        auto run = [&](double u) { return v * u + ramp * v * ends(u); };
        int dir = x <= hw + 0.5 ? 1 : x >= g - hw - 0.5 ? -1 : s.dir;
        double room = std::max(0.0, dir > 0 ? g - hw - x : x - hw);
        centred(x + dir * std::min(room, run(t)), y, z);
        break;
    }
    case MvShot::Hold: {
        k.z = rest;
        k.sx = s.sx;
        k.sy = s.sy;
        anchor(s.sx, s.sy, s.sx, s.sy, k.z, k.ax, k.ay);
        break;
    }
    case MvShot::Count:
        break;
    }
    put(k.sx, k.sy, k.ax, k.ay, k.z, k.r);
    return o;
}

void Saver::set_mv(bool on, bool known, int64_t now)
{
    mv_want_ = on;
    if (!shown_ || !mv_on_ || on || !known)
        return;
    mv_on_ = false;
    scene_at_ = now;
    mv_drop();
    mv_text_drop();
    std::vector<uint8_t>().swap(mv_rule_cov_);
    mv_rule_runs_ = CoverRuns{};
    mv_card_ = MvSlot{};
    mv_card_key_.clear();
    full_ = true;
}

void Saver::mv_begin()
{
    mv_on_ = true;
    ilude_scene_ = false;
    start_at_ = cut_due_ = key_until_ = -1;
    after_change_ = false;
    lanes_.clear();
    drop_window();
    mv_late_line();
    mv_plan_.reset();
    mv_cols_.clear();
    mv_words_.reset();
    mv_job_.reset();
    mv_wide_.reset();
    mv_text_drop();
    mv_card_ = MvSlot{};
    mv_card_key_.clear();
    if (mv_rule_cov_.empty()) {
        mv_rule_cov_.assign((size_t)kPortraitH, (uint8_t)fx_round(fx_clamp(tok::mvRuleA, 0, kOne) * 255));
        cover_runs_build(mv_rule_runs_, mv_rule_cov_.data(), 1, kPortraitH, 1);
    }
    mv_fresh_ = !mv_plan_;
    mv_push_from_ = mv_seek_ = mv_last_pos_ = mv_last_raw_ = mv_last_now_ = mv_clk_at_ = mv_halt_at_ = -1;
    mv_old_lead_ = mv_shown_lead_ = 0;
    mv_clk_step_ = 0;
    mv_card_old_ = MvSlot{};
    mv_card_at_ = mv_card_ready_at_ = -1;
    mv_await_ = !mv_laid_;
    mv_turn_at_ = mv_in_at_ = mv_open_at_ = -1;
    mv_land_at_ = mv_laid_ ? 0 : -1;
    if (!mv_fx_) {
        auto j = std::make_shared<MvFx>();
        int band = fx_round(fx_mul(tok::mvVignetteY, fx_int(kPortraitH)));
        j->ew = (kPortraitW + kMvFxDiv - 1) / kMvFxDiv;
        j->eh = (kPortraitH + kMvFxDiv - 1) / kMvFxDiv;
        j->lw = (fx_round(fx_mul(tok::mvLeakW, fx_int(kPortraitW))) + kMvFxDiv - 1) / kMvFxDiv;
        j->lh = (fx_round(fx_mul(tok::mvLeakH, fx_int(kPortraitH))) + kMvFxDiv - 1) / kMvFxDiv;
        j->gw = (kPortraitW + kMvGrainDiv - 1) / kMvGrainDiv;
        j->gh = 2 * ((band + kMvGrainDiv - 1) / kMvGrainDiv);
        mv_fx_ = j;
        mv_fx_seen_ = false;
        fonts_.post_ahead(
            [j] {
                mv_fx_build(*j);
                j->done.store(true, std::memory_order_release);
                return false;
            },
            0);
    }
    full_ = true;
}

void Saver::mv_text_drop()
{
    for (MvSlot& s : mv_slot_)
        s = MvSlot{};
    mv_ahead_ = MvSlot{};
    mv_rules_.clear();
    mv_card_old_ = MvSlot{};
    mv_card_at_ = mv_card_ready_at_ = -1;
}

void Saver::mv_leave(int64_t now)
{
    int64_t pos = mv_last_pos_;
    mv_ahead_ = MvSlot{};
    for (MvSlot& s : mv_slot_) {
        if (s.leave >= 0)
            continue;
        bool shown = false;
        if (s.plan && s.phrase >= 0 && s.job && pos >= 0) {
            const MvLine& l = s.plan->lines[(size_t)s.phrase];
            shown = s.job->done.load(std::memory_order_acquire) && pos >= l.ms + s.lag &&
                    pos < mv_off_in(s.plan, s.phrase, s.lag) + mv_out_in(s.plan, s.phrase, s.lag);
            s.cut_e = pos - l.ms - s.lag;
            s.leave = now;
        }
        if (!shown)
            s = MvSlot{};
    }
    mv_rules_.clear();
    mv_seek_ = mv_push_from_ = -1;
}

const Saver::MvSlot* Saver::mv_find(int phrase) const
{
    for (const MvSlot& s : mv_slot_)
        if (s.phrase == phrase && s.plan && s.plan == mv_plan_ && s.leave < 0)
            return &s;
    return nullptr;
}

void Saver::mv_card_swap(int64_t now, int64_t pos)
{
    mv_card_was_ = mv_card_.ready ? std::min(mv_card_a(pos), mv_card_fade(now)) : 0;
    mv_card_old_ = std::move(mv_card_);
    mv_card_ = MvSlot{};
    mv_card_at_ = now;
    mv_card_ready_at_ = -1;
}

void Saver::mv_late_line()
{
    if (mv_late_ + mv_lost_ > 0)
        fprintf(stderr, "funeos: mv: %u lines entered late and %u not shown, their atlas up to %lld ms late\n",
                mv_late_, mv_lost_, (long long)mv_late_ms_);
    mv_late_ = mv_lost_ = 0;
    mv_late_ms_ = 0;
}

void Saver::mv_drop()
{
    mv_late_line();
    mv_plan_.reset();
    mv_cols_.clear();
    mv_words_.reset();
    mv_job_.reset();
    mv_wide_.reset();
    mv_fx_.reset();
    mv_turn_at_ = mv_dip_at_ = mv_up_at_ = mv_in_at_ = -1;
    mv_drop_ground();
}

void Saver::mv_dip(int64_t now)
{
    if (mv_on_ && visible(now) && now != shown_at_) {
        if (mv_dip_at_ < 0)
            mv_dip_at_ = now - (256 - mv_ground_a(now)) * (ms(tok::motion_backdropFade) / 2) / 256;
        mv_up_at_ = mv_walk_.landed = mv_land_at_ = -1;
        full_ = true;
        return;
    }
    mv_drop_ground();
}

void Saver::mv_drop_ground()
{
    if (!mv_laid_ && !mv_g_)
        return;
    mv_g_.reset();
    mv_lab_.reset();
    mv_map_.clear();
    mv_laid_ = false;
    mv_key_ = 0;
    mv_gen_++;
    full_ = true;
}

void Saver::mv_ground(std::shared_ptr<const Image> g, uint64_t key, const std::vector<uint32_t>& map, int64_t now)
{
    if (mv_laid_ && key == mv_key_ && g == mv_g_) {
        mv_await_ = mv_await_ && mv_dip_at_ >= 0;
        return;
    }
    if (mv_laid_ && key == mv_key_ && mv_g_ && g) {
        mv_await_ = mv_await_ && mv_dip_at_ >= 0;
        mv_g_ = std::move(g);
        mv_lab_start();
        mv_map_ = map;
        int64_t landed = mv_walk_.landed;
        mv_walk_ = mv_walk(map);
        mv_walk_.landed = landed;
        mv_gen_++;
        full_ = true;
        return;
    }
    int64_t half = ms(tok::motion_backdropFade) / 2;
    bool up = mv_on_ && visible(now) && now != shown_at_;
    mv_up_at_ = !up ? -1 : mv_dip_at_ >= 0 ? std::max(now, mv_dip_at_ + half) : now;
    mv_dip_at_ = -1;
    mv_g_ = std::move(g);
    mv_lab_start();
    mv_map_ = map;
    mv_walk_ = mv_walk(map);
    mv_walk_.landed = std::max<int64_t>(0, mv_pos(now));
    mv_land_at_ = now;
    mv_turn_at_ = -1;
    mv_gen_++;
    mv_key_ = key;
    mv_laid_ = true;
    mv_await_ = false;
    int64_t pos = mv_pos(now);
    mv_ahead_ = MvSlot{};
    for (MvSlot& s : mv_slot_)
        if (s.plan && s.plan == mv_plan_ && s.leave < 0 && s.phrase >= 0) {
            const MvLine& l = s.plan->lines[(size_t)s.phrase];
            int64_t from = l.pair >= 0 && l.pair < s.phrase ? s.plan->lines[(size_t)l.pair].ms : l.ms;
            if (pos < from + s.lag)
                s = MvSlot{};
        }
    full_ = true;
}

int Saver::mv_card_in(int64_t now) const
{
    int64_t half = std::max<int64_t>(1, ms(tok::motion_backdropFade) / 2);
    return mv_in_at_ < 0 ? 256 : (int)(std::clamp<int64_t>(now - mv_in_at_ - half, 0, half) * 256 / half);
}

int Saver::mv_calm(int64_t now) const
{
    int64_t down = std::max<int64_t>(1, ms(tok::motion_mvFlashDown));
    return mv_halt_at_ < 0 ? 256 : (int)(256 - 256 * std::clamp<int64_t>(now - mv_halt_at_, 0, down) / down);
}

int64_t Saver::mv_lift() const
{
    return mv_open_at_ < 0 || mv_land_at_ < 0 ? -1 : std::max(mv_open_at_ + ms(tok::motion_mvOpen), mv_land_at_);
}

int Saver::mv_card_on(int64_t now) const
{
    int64_t lift = mv_lift(), down = std::max<int64_t>(1, ms(tok::motion_mvFlashDown));
    return lift < 0 || now < lift ? 256 : (int)(256 - 256 * std::min<int64_t>(now - lift, down) / down);
}

void Saver::mv_track(int64_t now)
{
    mv_turn_mix_ = mv_mixing_ ? mv_last_mix_ : -1;
    mv_turn_e_ = mv_last_e_;
    mv_turn_k_ = mv_last_k_;
    mv_turn_ = mv_froze_ ? mv_next_pose_ : mv_last_;
    mv_old_closed_ = mv_mixing_ ? mv_old_pivot_ : mv_old_closed_;
    mv_old_lead_ = mv_shown_lead_ = 0;
    mv_turn_at_ = mv_in_at_ = mv_open_at_ = now;
    mv_walk_.landed = mv_laid_ && mv_dip_at_ < 0 ? 0 : -1;
    mv_land_at_ = mv_walk_.landed < 0 ? -1 : now;
    mv_leave(now);
    mv_card_swap(now, std::max<int64_t>(0, mv_last_pos_));
    mv_card_key_.clear();
    mv_last_pos_ = mv_last_raw_ = mv_last_now_ = mv_clk_at_ = mv_halt_at_ = -1;
    mv_clk_step_ = 0;
    mv_late_line();
    mv_plan_.reset();
    mv_cols_.clear();
    mv_words_.reset();
    mv_job_.reset();
    mv_wide_.reset();
    mv_fresh_ = true;
    mv_await_ = true;
    full_ = true;
}

int64_t Saver::mv_pos(int64_t now) const
{
    if (mv_clk_at_ < 0)
        return mv_raw(now);
    int64_t ahead = mv_clk_run_ ? std::min((now - mv_clk_at_) * mv_clk_rate_ / 1024, mv_clk_top_ - mv_clk_pos_) : 0;
    return mv_clk_pos_ + std::max<int64_t>(0, ahead);
}

int64_t Saver::mv_raw(int64_t now) const { return pos_at_ ? pos_at_(now) : pos_ ? pos_() : -1; }

int Saver::mv_ground_a(int64_t now) const
{
    int64_t half = ms(tok::motion_backdropFade) / 2;
    if (mv_up_at_ >= 0)
        return half > 0 ? (int)std::clamp<int64_t>((now - mv_up_at_) * 256 / half, 0, 256) : 256;
    if (mv_dip_at_ >= 0)
        return half > 0 ? 256 - (int)std::clamp<int64_t>((now - mv_dip_at_) * 256 / half, 0, 256) : 0;
    return 256;
}

bool Saver::mv_moving(int64_t now) const
{
    bool leaving = false, entering = false;
    for (const MvSlot& s : mv_slot_) {
        leaving = leaving || s.leave >= 0;
        entering = entering || (s.in_at >= 0 && s.in_pos >= 0 &&
                                now - s.in_at < std::max<int64_t>({s.reveal, s.settle, ms(tok::motion_mvSmallIn)}));
    }
    int64_t lift = mv_lift();
    return mv_dip_at_ >= 0 || mv_up_at_ >= 0 || leaving || entering || (mv_card_at_ >= 0 && mv_card_ready_at_ >= 0) ||
           (mv_turn_at_ >= 0 && now < mv_turn_at_ + ms(tok::motion_backdropFade)) ||
           (mv_halt_at_ >= 0 && (mv_drawn_calm_ > 0 || mv_mixing_)) || (lift >= 0 && now >= lift && mv_drawn_on_ > 0);
}

Saver::MvLaid Saver::mv_laid(int slot) const
{
    if (slot < 0 || slot >= kMvSlots)
        return {};
    const MvSlot& s = mv_slot_[slot];
    MvLaid l{s.phrase, s.px, s.rows, s.vert, s.cut, s.ink, s.kind, s.lead, s.pick, {}, {}, s.track, 0};
    l.units = s.job ? (int)s.job->ubox.size() : 0;
    l.grouped = s.grouped;
    l.glyphs = s.glyphs;
    l.widen = s.widen;
    l.leave = s.leave;
    l.lag = s.lag;
    l.ground = s.ground;
    if (s.job)
        for (const Rect& r : s.job->rules)
            l.rules.push_back({r.x0 + s.x, r.y0 + s.y, r.x1 + s.x, r.y1 + s.y});
    for (const MvRules& r : mv_rules_)
        if (s.held && r.plan == s.plan && r.phrase < s.phrase && mv_same_shot(s.plan, r.phrase, s.phrase))
            l.rules.assign(std::begin(r.rule), std::end(r.rule));
    for (const MvGlyph& g : s.g) {
        l.sides.push_back({g.sx, g.sy});
        l.turned += g.angle != 0;
        if (g.sub)
            l.subs.push_back({g.box.x0 + s.x, g.box.y0 + s.y, g.box.x1 + s.x, g.box.y1 + s.y});
        else
            l.main = l.main.empty() ? g.box : l.main.unite(g.box);
    }
    l.main = l.main.empty() ? l.main : Rect{l.main.x0 + s.x, l.main.y0 + s.y, l.main.x1 + s.x, l.main.y1 + s.y};
    l.ink0 = s.ink0 + s.x;
    l.ink1 = s.ink1 + s.x;
    return l;
}

void Saver::mv_box(std::vector<uint8_t>& p, int w, int h, int r) { mv_blur(p, w, h, r); }

Saver::MvLaid Saver::mv_card_laid() const
{
    const MvSlot& s = mv_card_;
    return {s.phrase, s.px, s.rows, s.vert, s.cut, s.ink, s.kind, s.lead, s.pick, {}, {}, s.track, 0};
}

std::vector<Rect> Saver::mv_boxes(const MvSlot& s, int run)
{
    std::vector<Rect> v;
    for (size_t k = 0; k < s.g.size(); k++) {
        if (run >= 0 && s.g[k].run != run)
            continue;
        Rect b = s.wide && k < s.wide->g.size() ? s.g[k].box.unite(s.wide->g[k].box) : s.g[k].box;
        v.push_back({b.x0 + s.x, b.y0 + s.y, b.x1 + s.x, b.y1 + s.y});
    }
    if (v.empty())
        v.push_back(s.ink);
    return v;
}

const std::vector<Saver::MvTake>& Saver::mv_takes(const std::shared_ptr<const MvPlan>& p) const
{
    for (MvTakes& e : mv_takes_)
        if (e.plan == p && e.landed == mv_walk_.landed && e.gen == mv_gen_)
            return e.shots;
    size_t k = mv_takes_[0].plan == p ? 0 : mv_takes_[1].plan == p || mv_takes_[0].plan == mv_plan_ ? 1 : 0;
    MvTakes& e = mv_takes_[k];
    e.plan = p;
    e.landed = mv_walk_.landed;
    e.gen = mv_gen_;
    e.shots = p ? mv_shots(*p, mv_walk_) : std::vector<MvTake>();
    return e.shots;
}

std::vector<Saver::MvPose> Saver::mv_path(const MvSlot& s, std::vector<MvExpo>* ex) const
{
    if (!s.plan || s.phrase < 0 || (size_t)s.phrase >= s.plan->lines.size())
        return {mv_last_};
    int64_t t0 = s.plan->lines[(size_t)s.phrase].ms + s.lag, off = mv_off_in(s.plan, s.phrase, s.lag),
            t2 = std::max(t0, mv_out_in(s.plan, s.phrase, s.lag) > 0 ? off : off - 1),
            n = std::clamp<int64_t>((t2 - t0) / kMvPathMs, 1, kMvPathSteps);
    std::vector<int64_t> at;
    for (int64_t k = 0; k <= n; k++)
        at.push_back(t0 + (t2 - t0) * k / n);
    if (ex) {
        mv_expo_peaks(*s.plan, t0, t2, at);
        std::sort(at.begin(), at.end());
    }
    std::vector<MvPose> v;
    for (int64_t x : at) {
        v.push_back(mv_pose(*s.plan, mv_takes(s.plan), x));
        if (ex)
            ex->push_back(mv_expo(*s.plan, x));
    }
    return v;
}

size_t Saver::mv_bytes() const
{
    size_t n = (mv_g_ ? mv_g_->mem.size() * sizeof(Pix) : 0) + mv_text_bytes();
    if (mv_fx_ && mv_fx_->done.load(std::memory_order_acquire))
        n += mv_fx_->edge.capacity() + mv_fx_->leak.capacity() + mv_fx_->grain.capacity() + mv_fx_->edge_runs.bytes() +
             mv_fx_->leak_runs.bytes() + mv_fx_->grain_runs.bytes();
    return n;
}

size_t Saver::mv_text_bytes() const
{
    size_t n = 0;
    for (const MvSlot* s : {&mv_slot_[0], &mv_slot_[1], &mv_slot_[2], &mv_card_, &mv_card_old_, &mv_ahead_})
        for (const std::shared_ptr<MvAtlas>& a : {s->job, s->wide})
            if (a && a->done.load(std::memory_order_acquire))
                n += a->cov.capacity() + a->runs.bytes();
    return n + mv_rule_cov_.capacity() + mv_rule_runs_.bytes();
}

size_t Saver::mv_section_of(const MvPlan& p, int64_t ms)
{
    auto it = std::upper_bound(p.sections.begin(), p.sections.end(), ms);
    return it == p.sections.begin() ? 0 : (size_t)(it - p.sections.begin() - 1);
}

int64_t Saver::mv_section_end(const MvPlan& p, size_t j)
{
    if (j >= p.sections.size())
        return p.end;
    int64_t a = p.sections[j], b = j + 1 < p.sections.size() ? p.sections[j + 1] : std::max(p.end, a + 1);
    int64_t up = ms(tok::motion_mvFlashUp), hold = ms(tok::motion_mvFlashHold), cut = b;
    for (const MvSpan& s : p.gaps)
        if (a < s.a && s.a < b)
            cut = std::min(cut, s.a + up);
    if (cut == b && j + 1 < p.sections.size() && j + 1 < p.chorus.size() && p.chorus[j + 1] && b >= up + hold)
        cut = b - hold;
    return std::max(a, cut);
}

void Saver::mv_step(int64_t now)
{
    if (mv_open_at_ < 0)
        mv_open_at_ = now;
    int64_t raw = mv_raw(now), est = mv_pos(now);
    if (raw < 0 || !pos_at_) {
        mv_clk_at_ = -1;
        mv_clk_step_ = 0;
        mv_clk_run_ = false;
    } else {
        bool run = pos_at_(now + 1) > raw;
        int64_t d = mv_last_raw_ >= 0 ? raw - mv_last_raw_ : 0;
        if (!run)
            mv_clk_step_ = 0;
        else if (d > 0 && d <= kWordSlackMs)
            mv_clk_step_ = d;
        int64_t err = raw + mv_clk_step_ / 2 - est;
        bool snap = mv_clk_at_ < 0 || err > kWordSlackMs || err < -kWordSlackMs || (!run && est < raw);
        mv_clk_pos_ = snap ? raw : est;
        mv_clk_at_ = now;
        mv_clk_top_ = raw + kWordSlackMs;
        mv_clk_rate_ = snap || !run ? 1024 : 1024 + (int)std::clamp<int64_t>(err * 4, -256, 256);
        mv_clk_run_ = run;
    }
    int64_t half = ms(tok::motion_backdropFade) / 2;
    if (mv_dip_at_ >= 0 && now >= mv_dip_at_ + half) {
        bool held = mv_g_ != nullptr;
        mv_drop_ground();
        if (held && freed_)
            freed_();
    }
    if (mv_up_at_ >= 0 && now >= mv_up_at_ + half)
        mv_up_at_ = -1;
    if (mv_turn_at_ >= 0 && now >= mv_turn_at_ + ms(tok::motion_backdropFade))
        mv_turn_at_ = -1;
    bool seek = raw >= 0 && mv_last_raw_ >= 0 && mv_last_now_ >= 0 &&
                (raw < mv_last_raw_ - kWordSlackMs || raw > mv_last_raw_ + (now - mv_last_now_) + kWordSlackMs);
    if (seek)
        mv_clk_pos_ = raw;
    int64_t pos = mv_pos(now);
    if (seek) {
        mv_leave(now);
        mv_seek_ = pos;
        mv_seeks_++;
        mv_old_lead_ = mv_shown_lead_ = 0;
        full_ = true;
    }
    mv_last_pos_ = pos;
    bool stopped = raw >= 0 && run_ && !run_();
    if (!stopped && !seek && mv_turn_at_ < 0 && mv_halt_at_ >= 0 && mv_mixing_)
        mv_old_lead_ = mv_shown_lead_;
    mv_halt_at_ = !stopped ? -1 : mv_halt_at_ < 0 ? now : mv_halt_at_;
    mv_last_raw_ = raw;
    mv_last_now_ = now;
    if (want_words_ != mv_words_ && !(mv_job_ && mv_job_->w == want_words_)) {
        if (!mv_wide_ || mv_wide_->w != want_words_) {
            mv_job_.reset();
            mv_wide_ = std::make_shared<MvPlanJob>();
            mv_wide_->w = want_words_;
            if (mv_wide_->w && mv_wide_->w->lines() > 0 && mv_wide_->w->ms.size() == (size_t)mv_wide_->w->lines()) {
                MvPlan q;
                int extra = 0;
                mv_group(*mv_wide_->w, q, extra);
                mv_wide_->kana = mv_kana(*mv_wide_->w, q.lines);
            }
        }
        std::shared_ptr<MvPlanJob> j = mv_wide_;
        int n = j->w ? j->w->lines() : 0;
        TextStyle st{Weight::Light, text_px(tok::mvLyric), 0, Case::Mixed, false, j->kana};
        int width = kPortraitW - 2 * px(tok::saverBottomMargin);
        if (!std::exchange(mv_wide_ran_, true))
            for (int64_t t0 = prof::mono_ns(); (int)j->wide64.size() < n && prof::mono_ns() - t0 < kMvWideNs;) {
                std::string_view t = j->w->line((int)j->wide64.size());
                std::vector<MvRow> rows;
                int32_t w64 = fonts_.run(st, t, Dir::Auto).width64;
                j->wide64.push_back(w64);
                j->rows.push_back(w64 <= width * 64 ? 1 : mv_rows(st, t, width, rows) ? (int)rows.size() : -1);
            }
        if ((int)j->wide64.size() == n) {
            size_t nbig = 0, cols = 0;
            for (fx z : mv_sizes(true, nbig, cols))
                j->pitch.push_back(fonts_.ascent(text_px(z)) + fonts_.descent(text_px(z)));
            int sp = text_px(tok::mvSub);
            j->sub_pitch = fonts_.ascent(sp) + fonts_.descent(sp);
            mv_wide_.reset();
            mv_job_ = j;
            j->walk = mv_walk_;
            j->gen = mv_gen_;
            fonts_.post_ahead(
                [j] {
                    if (j->w) {
                        j->plan = mv_plan(*j->w, j->wide64);
                        for (MvLine& l : j->plan.lines)
                            if (l.main >= 0 && (size_t)l.main < j->wide64.size())
                                l.tall = mv_tall(l, *j->w, j->wide64[(size_t)l.main], j->rows[(size_t)l.main],
                                                 j->pitch, j->sub_pitch, &l.low);
                        j->shots = mv_shots(j->plan, j->walk);
                    }
                    j->done.store(true, std::memory_order_release);
                    return false;
                },
                0);
        }
    } else {
        mv_wide_.reset();
    }
    if (mv_job_ && mv_job_->done.load(std::memory_order_acquire)) {
        bool push = !mv_fresh_ && mv_plan_;
        for (MvSlot& s : mv_slot_) {
            bool begun = s.leave >= 0 || (push && s.plan && s.phrase >= 0 && s.job && pos >= 0 &&
                                          pos >= s.plan->lines[(size_t)s.phrase].ms + s.lag);
            if (!begun)
                s = MvSlot{};
        }
        mv_push_from_ = push ? pos : -1;
        mv_late_line();
        MvTakes& e = mv_takes_[mv_takes_[0].plan == mv_plan_ ? 1 : 0];
        mv_plan_ = std::make_shared<const MvPlan>(std::move(mv_job_->plan));
        if (mv_job_->gen == mv_gen_ && mv_job_->walk.landed == mv_walk_.landed)
            e = MvTakes{mv_plan_, mv_walk_.landed, mv_gen_, std::move(mv_job_->shots)};
        mv_plan_gen_++;
        mv_cols_.clear();
        mv_words_ = mv_job_->w;
        mv_job_.reset();
        mv_fresh_ = false;
        full_ = true;
    }
    for (MvSlot& o : mv_slot_) {
        if (o.phrase < 0 || (o.plan == mv_plan_ && o.leave < 0))
            continue;
        int64_t gone = o.plan ? mv_off_in(o.plan, o.phrase, o.lag) + mv_out_in(o.plan, o.phrase, o.lag) : 0;
        if (!o.plan || (o.leave >= 0 ? now >= o.leave + mv_out() : pos < 0 || pos >= gone)) {
            o = MvSlot{};
            full_ = true;
        }
    }
}

int64_t Saver::mv_off(int i) const { return mv_off_in(mv_plan_, i); }

int64_t Saver::mv_off_at(const MvPlan& p, int i)
{
    const MvLine& l = p.lines[(size_t)i];
    if (l.pair > i)
        return mv_off_at(p, l.pair);
    if (l.gap || (size_t)i + 1 >= p.lines.size())
        return l.ms + l.sung;
    const MvLine& n = p.lines[(size_t)i + 1];
    return n.blank ? n.ms : std::max(l.ms, n.ms + ms(tok::motion_mvOverlap) - mv_out());
}

int64_t Saver::mv_off_in(const std::shared_ptr<const MvPlan>& p, int i, int64_t lag) const
{
    int64_t off = mv_off_at(*p, i) + lag, cut = mv_cut_in(p, i);
    return cut >= 0 && off + mv_out() > cut ? cut : off;
}

int64_t Saver::mv_out_in(const std::shared_ptr<const MvPlan>& p, int i, int64_t lag) const
{
    int64_t cut = mv_cut_in(p, i);
    return cut >= 0 && mv_off_at(*p, i) + lag + mv_out() > cut ? 0 : mv_out();
}

int64_t Saver::mv_cut_in(const std::shared_ptr<const MvPlan>& p, int i) const
{
    const MvPlan& q = *p;
    int last = std::max(i, q.lines[(size_t)i].pair);
    auto b = std::upper_bound(q.blocks.begin(), q.blocks.end(), last,
                              [](int v, const MvBlock& x) { return v < x.line; });
    if (b == q.blocks.end() || !b->hard)
        return -1;
    const std::vector<MvTake>& t = mv_takes(p);
    int k = mv_take_of(p, b->ms);
    return k >= 0 && t[(size_t)k].block == (int)(b - q.blocks.begin()) ? t[(size_t)k].at : -1;
}

int Saver::mv_take_of(const std::shared_ptr<const MvPlan>& p, int64_t ms) const
{
    const std::vector<MvTake>& t = mv_takes(p);
    auto it = std::upper_bound(t.begin(), t.end(), ms, [](int64_t v, const MvTake& x) { return v < x.at; });
    return (int)(it - t.begin()) - 1;
}

bool Saver::mv_same_shot(const std::shared_ptr<const MvPlan>& p, int a, int b) const
{
    return mv_take_of(p, p->lines[(size_t)a].ms) == mv_take_of(p, p->lines[(size_t)b].ms);
}

int64_t Saver::mv_rule_end(const MvRules& r) const
{
    if (!r.plan || r.phrase < 0)
        return r.until;
    const std::vector<MvTake>& t = mv_takes(r.plan);
    int k = mv_take_of(r.plan, r.plan->lines[(size_t)r.phrase].ms);
    bool hard = k >= 0 && (size_t)k + 1 < t.size() && t[(size_t)k + 1].block >= 0;
    return hard ? std::min(r.until, t[(size_t)k].end) : r.until;
}

int64_t Saver::mv_out()
{
    return ms(tok::motion_mvOut);
}

int Saver::mv_card_a(int64_t pos) const
{
    if (!mv_plan_ || mv_plan_->first < 0)
        return mv_job_ || mv_wide_ || pos <= 0 ? 256 : 0;
    const MvPlan& p = *mv_plan_;
    int64_t out = ms(tok::motion_mvCardFade), first = p.lines[(size_t)p.first].ms,
            tail = mv_off(p.last) + mv_out_in(mv_plan_, p.last);
    if (pos < tail)
        return 256 - alpha256(ratio(pos - first, out));
    return alpha256(ratio(pos - tail, out));
}

bool Saver::mv_rows(const TextStyle& st, std::string_view s, int width, std::vector<MvRow>& out)
{
    out.clear();
    int64_t wide = (int64_t)width * 64;
    auto row = [&](uint32_t b0, uint32_t b1) {
        std::string_view t = s.substr(b0, b1 - b0), k = stripped(t);
        out.push_back({b0 + (uint32_t)(k.data() - t.data()), fonts_.run(st, k, Dir::Auto)});
        return out.back().run.width64 <= wide;
    };
    if (s.size() <= kBidiParaMax) {
        GlyphRun all = fonts_.run(st, s, Dir::Auto);
        if (all.width64 <= wide) {
            out.push_back({0, std::move(all)});
            return true;
        }
        uint32_t cut = mv_cut(s);
        bool fit = row(0, cut);
        fit = row(cut, (uint32_t)s.size()) && fit;
        if (fit)
            return fit;
        out.clear();
    }
    bool bidi = rtl(s), fit = true;
    std::vector<std::pair<uint32_t, int>> at;
    std::vector<uint32_t> any, edge;
    for (std::string_view piece : bidi_pieces(s)) {
        uint32_t p0 = (uint32_t)(piece.data() - s.data()), pe = p0 + (uint32_t)piece.size();
        GlyphRun all = fonts_.run(st, piece, Dir::Auto);
        at.clear();
        for (const GlyphRun::G& q : all.g)
            at.push_back({p0 + q.byte, q.x64});
        std::sort(at.begin(), at.end());
        auto x_at = [&](uint32_t b) {
            auto it = std::lower_bound(at.begin(), at.end(), std::pair<uint32_t, int>{b, INT32_MIN});
            return it == at.end() ? all.width64 : it->second;
        };
        auto holds = [&](uint32_t b0, uint32_t b) {
            if (!bidi)
                return x_at(b) - x_at(b0) <= wide;
            std::string_view t = s.substr(b0, b - b0);
            return fonts_.run(st, stripped(t), Dir::Auto).width64 <= wide;
        };
        for (uint32_t b0 = p0; b0 < pe;) {
            any.clear();
            edge.clear();
            uint32_t prev = 0, next = 0;
            bool prev_cjk = false;
            for (const char *p = s.data() + b0, *e = s.data() + pe; p <= e;) {
                uint32_t b = (uint32_t)(p - s.data());
                if (p == e) {
                    any.push_back(b);
                    edge.push_back(b);
                    break;
                }
                uint32_t c = utf8_next(p, e);
                bool cjk = cjk_cp(c);
                if (b > b0 && !blank_cp(c) && !mark_cp(c)) {
                    any.push_back(b);
                    if (blank_cp(prev) || phrase_cp(prev) || cjk_stop(prev) || stop_cp(prev) || cjk != prev_cjk)
                        edge.push_back(b);
                }
                if (b == b0)
                    next = (uint32_t)(p - s.data());
                prev = c;
                prev_cjk = cjk;
            }
            auto in = std::partition_point(any.begin(), any.end(), [&](uint32_t b) { return holds(b0, b); });
            uint32_t b1 = std::max(next, b0 + 1);
            if (in != any.begin()) {
                b1 = *(in - 1);
                auto e = std::upper_bound(edge.begin(), edge.end(), b1);
                if (e != edge.begin())
                    b1 = *(e - 1);
            }
            fit = row(b0, b1) && fit;
            b0 = b1;
            while (b0 < pe && (unsigned char)s[b0] <= ' ')
                b0++;
        }
    }
    return fit;
}

GlyphRun Saver::mv_dots(const TextStyle& st, std::string_view t, int width)
{
    std::vector<uint32_t> at;
    for (const char *p = t.data(), *e = p + t.size(); p < e;) {
        uint32_t b = (uint32_t)(p - t.data()), c = utf8_next(p, e);
        if (b > 0 && !blank_cp(c) && !mark_cp(c))
            at.push_back(b);
    }
    auto dots = [&](uint32_t b) { return std::string(stripped(t.substr(0, b))) + "…"; };
    auto in = std::partition_point(at.begin(), at.end(), [&](uint32_t b) {
        return fonts_.run(st, dots(b), Dir::Auto).width64 <= (int64_t)width * 64;
    });
    return fonts_.run(st, dots(in == at.begin() ? 0 : *(in - 1)), Dir::Auto);
}

std::vector<fx> Saver::mv_sizes(bool big, size_t& nbig, size_t& cols)
{
    std::vector<fx> sizes;
    if (big)
        for (fx z = tok::mvBigMax; z >= tok::mvChorus; z -= tok::mvStep)
            sizes.push_back(z);
    nbig = sizes.size();
    for (fx z = tok::mvLyric; z > tok::mvSub; z -= tok::mvStep)
        sizes.push_back(z);
    sizes.push_back(tok::mvSub);
    cols = sizes.size();
    for (fx z = tok::mvSub; to_px(z) > tok::minTextPx;) {
        z -= tok::mvStep;
        sizes.push_back(z);
    }
    return sizes;
}

int Saver::mv_tall(const MvLine& l, const Words& w, int32_t wide64, int shaped, const std::vector<int>& pitch,
                   int sub_pitch, int* low)
{
    *low = 0;
    if (l.blank || l.main < 0 || l.kind == MvKind::Vert)
        return 0;
    int m = px(tok::saverBottomMargin), span = kPortraitH - 2 * m, width = kPortraitW - 2 * m;
    if (l.kind == MvKind::Lead) {
        std::string_view t = w.line(l.main), rest = stripped(t);
        bool head = false;
        for (const char *q = t.data(), *e = q + t.size(), *c = q; c < e;) {
            uint32_t cp = utf8_next(c, e);
            if (!letter_cp(cp) || (cp >= 0x2190 && cp <= 0x2BFF) || (cp >= 0x1F000 && cp <= 0x1FAFF))
                continue;
            if (cjk_cp(cp) && !(cp >= 0xFF10 && cp <= 0xFF5A)) {
                head = true;
                rest = stripped(t.substr((size_t)(c - q)));
            }
            break;
        }
        int units = 0;
        for (const char *q = rest.data(), *e = q + rest.size(); q < e; units++)
            utf8_next(q, e);
        int es = text_px(tok::mvSub), el = text_px(tok::mvLead),
            step = std::max(1, es + fx_round(fx_mul(tok::mvVertTrack, fx_int(es)))),
            top = head ? el + fx_round(fx_mul(tok::mvLeadGap, fx_int(el))) : 0;
        if (units < 2 * std::max(0, (span - top) / step))
            return 0;
    }
    bool big = l.kind == MvKind::Big;
    size_t nbig = 0, cols = 0;
    std::vector<fx> sizes = mv_sizes(true, nbig, cols);
    int sub = l.sub >= 0 ? sub_pitch : 0, room = span - sub,
        band = fx_round(fx_mul(tok::mvBigBand, fx_int(kPortraitH))) - sub, lyric = text_px(tok::mvLyric);
    auto lay = [&](int wide, int& rows) {
        int tall = 0;
        for (size_t k = big ? 0 : nbig; k < sizes.size() && k < pitch.size(); k++) {
            int64_t w64 = (int64_t)wide64 * text_px(sizes[k]) / std::max(1, lyric), row = (int64_t)wide * 64;
            int64_t n = std::max<int64_t>(1, (w64 + row - 1) / row);
            rows = (int)(n > 1 && (w64 - (n - 1) * row) * 5 > row * 4 ? n + 1 : n);
            tall = rows * pitch[k];
            if (big && k < nbig ? rows <= (tok::mvBigRows >> kFxBits) && tall <= band : tall <= room)
                return tall;
            if (k + 1 == sizes.size() || k + 1 == pitch.size()) {
                rows = std::min(rows, std::max(1, room / std::max(1, pitch[k])));
                tall = rows * pitch[k];
            }
        }
        return tall;
    };
    int rows = 0, across = l.kind == MvKind::Small ? (int)((int64_t)width * kOne / (kOne + tok::mvWiden)) : width,
        tall = lay(across, rows);
    if (l.kind == MvKind::Small && rows > 2 && across < width)
        tall = lay(width, rows);
    if (nbig < pitch.size())
        *low = shaped >= 0 ? shaped * pitch[nbig] + sub : span + 1;
    return tall + sub;
}

bool Saver::mv_lay(MvSlot& s, int phrase, size_t from, int64_t lag)
{
    s.phrase = phrase;
    s.plan = mv_plan_;
    s.ground = mv_gen_;
    s.gen = ++mv_slot_gen_;
    const MvLine& l = mv_plan_->lines[(size_t)phrase];
    const Words& w = *mv_words_;
    int m = px(tok::saverBottomMargin), span = kPortraitH - 2 * m, width = kPortraitW - 2 * m;
    bool ja = mv_plan_->kana;
    MvKind kind = l.kind;
    TextStyle st{Weight::Light, text_px(kind == MvKind::Big ? tok::mvChorus : tok::mvLyric), 0, Case::Mixed, false, ja};
    TextStyle ss{Weight::Light, text_px(tok::mvSub), 0, Case::Mixed, false, ja};
    auto turn = [](TextStyle t) {
        t.track64 = fx_round(fx_mul(tok::mvVertTrack, fx_int(t.px * 64)));
        return t;
    };
    std::string_view main = w.line(l.main), sub = l.sub >= 0 ? w.line(l.sub) : std::string_view();
    auto pitch_of = [&](int p) { return fonts_.ascent(p) + fonts_.descent(p); };
    size_t big = 0, cols = 0;
    std::vector<fx> sizes = mv_sizes(kind == MvKind::Big, big, cols);
    const MvSlot* prior = l.pair >= 0 && l.pair < phrase ? mv_find(l.pair) : nullptr;
    if (from == 0 && (l.kind == MvKind::Vert || l.kind == MvKind::Lead) && prior && prior->vert)
        while (from + 1 < cols && text_px(sizes[from]) > prior->px)
            from++;
    std::string_view head, rest = main;
    TextStyle ls = st;
    VerticalLine v, lv, twin;
    int top = 0;
    if (kind == MvKind::Lead)
        for (const char *p0 = main.data(), *e0 = p0 + main.size(), *c = p0; c < e0;) {
            const char* b = c;
            uint32_t cp = utf8_next(c, e0);
            if (!letter_cp(cp) || (cp >= 0x2190 && cp <= 0x2BFF) || (cp >= 0x1F000 && cp <= 0x1FAFF))
                continue;
            if (cjk_cp(cp) && !(cp >= 0xFF10 && cp <= 0xFF5A)) {
                head = main.substr((size_t)(b - p0), (size_t)(c - b));
                rest = stripped(main.substr((size_t)(c - p0)));
                ls.px = text_px(tok::mvLead);
                lv = fonts_.vertical(ls, head, 0, pitch_of(ls.px) * 64);
                top = ((lv.height64 + 63) >> 6) + fx_round(fx_mul(tok::mvLeadGap, fx_int(ls.px)));
            }
            break;
        }
    bool vert = false;
    size_t used = from;
    VerticalLine subl = sub.empty() || kind != MvKind::Vert
                            ? VerticalLine{}
                            : fonts_.vertical(turn(ss), sub, span * 64, pitch_of(ss.px) * 64);
    int subw = (subl.width64 + 63) >> 6;
    if (kind == MvKind::Vert || kind == MvKind::Lead)
        for (size_t k = from; k < cols && !vert; k++) {
            used = k;
            st.px = text_px(sizes[k]);
            int over = kind == MvKind::Vert ? 2 * px(tok::mvRuleOver) : 0;
            int colp = kind == MvKind::Vert ? fx_round(fx_mul(tok::mvBlockX, fx_int(st.px))) : pitch_of(st.px);
            v = rest.empty() ? VerticalLine{} : fonts_.vertical(turn(st), rest, (span - top - over) * 64, colp * 64);
            int ruled = ((v.width64 + 63) >> 6) + (l.pair >= 0 ? colp : 0) +
                        (subw ? subw + pitch_of(st.px) - st.px : 0) +
                        2 * (px(tok::mvRuleGap) + std::max(1, fx_round(tok::mvRule)));
            vert = rest.empty() ? !head.empty() : v.fits && (kind != MvKind::Vert || ruled <= width);
            if (vert && kind == MvKind::Vert && l.pair > phrase) {
                int drop = fx_round(fx_mul(tok::mvBlockY, fx_int(st.px)));
                twin = fonts_.vertical(turn(st), w.line(mv_plan_->lines[(size_t)l.pair].main),
                                       (span - top - over - drop) * 64, colp * 64);
                vert = twin.fits && twin.cols.size() <= 1;
            }
        }
    if (!vert) {
        kind = kind == MvKind::Lead ? MvKind::Big : kind == MvKind::Vert ? MvKind::Small : kind;
        head = {};
        top = 0;
    }
    int sp = pitch_of(ss.px), room = span - (sub.empty() ? 0 : sp);
    std::vector<MvRow> rows;
    bool held = vert, cut = false;
    int band = fx_round(fx_mul(tok::mvBigBand, fx_int(kPortraitH))) - (span - room);
    int across = kind == MvKind::Small ? (int)((int64_t)width * kOne / (kOne + tok::mvWiden)) : width;
    int bw = kPortraitW / kMvBands, bh = kPortraitH / kMvBands;
    auto add = [](std::vector<Rect>& v, const Rect& r) {
        if (std::none_of(v.begin(), v.end(), [&](const Rect& o) {
                return o.x0 == r.x0 && o.y0 == r.y0 && o.x1 == r.x1 && o.y1 == r.y1;
            }))
            v.push_back(r);
    };
    if (mv_marks_.plan_gen != mv_plan_gen_ || mv_marks_.phrase != phrase || mv_marks_.gen != mv_gen_ ||
        mv_marks_.landed != mv_walk_.landed || mv_marks_.lag != lag) {
        mv_marks_ = MvMarks{mv_plan_gen_, phrase, mv_gen_, mv_walk_.landed, lag, {}, {}};
        if (int take = mv_take_of(mv_plan_, l.ms); take >= 0) {
            auto same = [](const MvPose& a, const MvPose& b) {
                return a.scale == b.scale && a.sx == b.sx && a.sy == b.sy && a.ax == b.ax && a.ay == b.ay &&
                       a.roll == b.roll;
            };
            int64_t at0 = l.ms + lag,
                    end = std::max(at0 + 1, mv_off_in(mv_plan_, phrase, lag) + mv_out_in(mv_plan_, phrase, lag)),
                    grid = mv_takes(mv_plan_)[(size_t)take].at;
            MvPose was{};
            for (int64_t at = at0;; at = std::min(end - 1, grid + ((at - grid) / kMvPathMs + 1) * kMvPathMs)) {
                MvPose ps = mv_pose(*mv_plan_, mv_takes(mv_plan_), at);
                if (at == at0 || !same(ps, was))
                    for (const auto& [px, py] : mv_walk_.subjects) {
                        double qx = 0, qy = 0;
                        mv_toview(ps, px, py, qx, qy);
                        Rect box{(int)qx - bw / 2, (int)qy - bh, (int)qx + bw / 2, (int)qy + bh / 2};
                        if (box.intersect(kScreen).empty())
                            continue;
                        int col = std::clamp((int)std::floor(qx / bw), 0, kMvBands - 1),
                            row = std::clamp((int)std::floor(qy / bh), 0, kMvBands - 1);
                        add(mv_marks_.cells, {col * bw, std::max(0, row - 1) * bh, (col + 1) * bw, (row + 1) * bh});
                        add(mv_marks_.faces, box);
                    }
                was = ps;
                if (at >= end - 1)
                    break;
            }
        }
    }
    std::vector<Rect> cells = mv_marks_.cells;
    const std::vector<Rect>& faces = mv_marks_.faces;
    std::vector<char> busy((size_t)kMvBands, 0);
    for (const Rect& o : cells)
        for (int r = o.y0 / bh; r < o.y1 / bh && r < kMvBands; r++)
            busy[(size_t)r] = 1;
    int kind_y = fx_round(fx_mul(kind == MvKind::Big ? tok::mvBigY : tok::mvSmallY, fx_int(kPortraitH))),
        below = sub.empty() ? 0 : sp;
    size_t chose = 0;
    auto lay_rows = [&](int wide) {
        held = vert;
        cut = false;
        for (size_t k = 0; !held && k < sizes.size(); k++) {
            chose = k;
            st.px = text_px(sizes[k]);
            int tall = mv_rows(st, main, wide, rows) ? (int)rows.size() * pitch_of(st.px) : INT32_MAX;
            held = k < big ? (int)rows.size() <= (tok::mvBigRows >> kFxBits) && tall <= band : tall <= room;
        }
        if (held && !vert && !cells.empty() && !mv_reach(busy, (int)rows.size() * pitch_of(st.px) + below, kind_y))
            for (size_t k = chose + 1; k <= big && k < sizes.size(); k++) {
                TextStyle at = st;
                at.px = text_px(sizes[k]);
                std::vector<MvRow> next;
                int tall = mv_rows(at, main, wide, next) ? (int)next.size() * pitch_of(at.px) : INT32_MAX;
                if ((k < big ? (int)next.size() <= (tok::mvBigRows >> kFxBits) && tall <= band : tall <= room) &&
                    mv_reach(busy, tall + below, kind_y)) {
                    st = at;
                    rows = std::move(next);
                    chose = k;
                    break;
                }
            }
        int keep = std::max(1, room / pitch_of(st.px));
        if (!held && (int)rows.size() > keep) {
            rows.resize((size_t)keep);
            rows.back().run = mv_dots(st, main.substr(rows.back().b), wide);
            cut = true;
        }
    };
    lay_rows(across);
    bool narrow = true;
    if (!vert && kind == MvKind::Small && rows.size() > 2 && across < width) {
        lay_rows(width);
        narrow = false;
    }
    int pitch = pitch_of(st.px);
    std::vector<MvGlyph>& g = s.g;
    std::vector<Rect> rules;
    auto put = [&](const TextStyle& ts, uint16_t face, int angle, uint32_t gid, uint32_t byte, int ox, int oy,
                   Rect box, int run, bool part) {
        MvGlyph q;
        q.face = face;
        q.angle = (int16_t)angle;
        q.gid = gid;
        q.byte = byte;
        q.px = ts.px;
        q.ox = ox;
        q.oy = oy;
        q.box = box;
        q.run = run;
        q.along = vert ? oy : ox;
        q.sub = part;
        g.push_back(q);
    };
    int col0 = 0;
    if (vert) {
        int lw = (lv.width64 + 63) >> 6, dx = 0;
        if (!head.empty()) {
            for (const VerticalLine::G& q : lv.g)
                if (!q.box.empty())
                    put(ls, q.face, q.angle, q.gid, (uint32_t)(head.data() - main.data()) + q.byte, (q.x64 + 32) >> 6,
                        (q.y64 + 32) >> 6, q.box, 0, false);
            dx = lw / 2 - (v.cols.empty() ? lw / 2 : v.cols[0].x64 >> 6);
            col0 = lw / 2;
        } else {
            col0 = v.cols.empty() ? 0 : v.cols[0].x64 >> 6;
        }
        uint32_t at = (uint32_t)(rest.data() - main.data());
        int run0 = head.empty() ? 0 : 1;
        for (const VerticalLine::G& q : v.g)
            if (!q.box.empty())
                put(st, q.face, q.angle, q.gid, at + q.byte, ((q.x64 + 32) >> 6) + dx, ((q.y64 + 32) >> 6) + top,
                    Rect{q.box.x0 + dx, q.box.y0 + top, q.box.x1 + dx, q.box.y1 + top}, run0 + q.col, false);
        int left = std::numeric_limits<int>::max();
        for (const MvGlyph& q : g)
            left = std::min(left, q.box.x0);
        VerticalLine u;
        if (!sub.empty() && left != std::numeric_limits<int>::max()) {
            u = kind == MvKind::Vert ? std::move(subl) : fonts_.vertical(turn(ss), sub, span * 64, sp * 64);
            int ux = left - ((u.width64 + 63) / 64) - (pitch - st.px);
            for (const VerticalLine::G& q : u.g)
                if (!q.box.empty())
                    put(ss, q.face, q.angle, q.gid, q.byte, ((q.x64 + 32) >> 6) + ux, ((q.y64 + 32) >> 6) + top,
                        Rect{q.box.x0 + ux, q.box.y0 + top, q.box.x1 + ux, q.box.y1 + top}, 8 + q.col, true);
        }
        if (kind == MvKind::Vert && !(l.pair >= 0 && l.pair < phrase && prior && !prior->ink.empty())) {
            int gap = px(tok::mvRuleGap);
            int over = px(tok::mvRuleOver), rw = std::max(1, fx_round(tok::mvRule));
            int len = 0, x0 = std::numeric_limits<int>::max(), x1 = std::numeric_limits<int>::min();
            for (const VerticalLine::Col& c : v.cols)
                len = std::max(len, c.len64 >> 6);
            for (const VerticalLine::Col& c : u.cols)
                len = std::max(len, c.len64 >> 6);
            for (const MvGlyph& q : g) {
                x0 = std::min(x0, q.box.x0);
                x1 = std::max(x1, q.box.x1);
            }
            if (l.pair > phrase) {
                int colp = fx_round(fx_mul(tok::mvBlockX, fx_int(st.px))),
                    dy = fx_round(fx_mul(tok::mvBlockY, fx_int(st.px)));
                int dx = col0 - colp - (twin.cols.empty() ? 0 : twin.cols[0].x64 >> 6);
                for (const VerticalLine::Col& c : twin.cols)
                    len = std::max(len, dy + (c.len64 >> 6));
                for (const VerticalLine::G& q : twin.g)
                    if (!q.box.empty()) {
                        MvGlyph c;
                        c.face = q.face;
                        c.angle = (int16_t)q.angle;
                        c.gid = q.gid;
                        c.px = st.px;
                        c.ox = ((q.x64 + 32) >> 6) + dx;
                        c.oy = ((q.y64 + 32) >> 6) + dy;
                        c.box = Rect{q.box.x0 + dx, q.box.y0 + dy, q.box.x1 + dx, q.box.y1 + dy};
                        s.mate.push_back(c);
                        x0 = std::min(x0, c.box.x0);
                    }
            }
            if (x0 < x1) {
                for (const MvRules& r : mv_rules_)
                    if (r.plan == mv_plan_ && r.phrase != phrase && mv_same_shot(mv_plan_, r.phrase, phrase) &&
                        mv_rule_end(r) > l.ms && x1 - x0 + 2 * gap <= r.rule[1].x0 - r.rule[0].x1 &&
                        len + 2 * over <= r.rule[0].y1 - r.rule[0].y0) {
                        s.held = true;
                        s.x = (r.rule[0].x1 + r.rule[1].x0 - x0 - x1) / 2;
                        s.y = r.top - top;
                    }
                int wide = x1 - x0, most = len, cp = fx_round(fx_mul(tok::mvBlockX, fx_int(st.px))),
                    dy = fx_round(fx_mul(tok::mvBlockY, fx_int(st.px)));
                auto box = [](const VerticalLine& t, int dx, int dl, int& a, int& b, int& n) {
                    for (const VerticalLine::G& q : t.g)
                        if (!q.box.empty()) {
                            a = std::min(a, q.box.x0 + dx);
                            b = std::max(b, q.box.x1 + dx);
                        }
                    for (const VerticalLine::Col& c : t.cols)
                        n = std::max(n, dl + (c.len64 >> 6));
                };
                const std::vector<MvTake>& takes = mv_takes(mv_plan_);
                int sk = mv_take_of(mv_plan_, l.ms);
                int64_t s0 = sk >= 0 ? takes[(size_t)sk].at : l.ms, s1 = sk >= 0 ? takes[(size_t)sk].end : l.ms;
                for (size_t k = 0; !s.held && k < mv_plan_->lines.size() && mv_plan_->lines[k].ms < s1; k++) {
                    const MvLine& o = mv_plan_->lines[k];
                    if ((int)k == phrase || o.ms < s0 || o.blank || o.kind != MvKind::Vert ||
                        (o.pair >= 0 && o.pair < (int)k))
                        continue;
                    auto hit = mv_cols_.find((uint64_t)k << 16 | (uint32_t)st.px);
                    if (hit == mv_cols_.end()) {
                        MvCol c;
                        c.a0 = std::numeric_limits<int>::max();
                        c.a1 = std::numeric_limits<int>::min();
                        VerticalLine ov = fonts_.vertical(turn(st), w.line(o.main), (span - 2 * over) * 64, cp * 64);
                        c.ok = ov.fits && !ov.cols.empty();
                        if (c.ok)
                            box(ov, 0, 0, c.a0, c.a1, c.ol);
                        if (c.ok && o.sub >= 0 && c.a0 < c.a1) {
                            VerticalLine ou = fonts_.vertical(turn(ss), w.line(o.sub), span * 64, sp * 64);
                            box(ou, c.a0 - ((ou.width64 + 63) / 64) - (pitch - st.px), 0, c.a0, c.a1, c.ol);
                        }
                        if (c.ok && o.pair > (int)k) {
                            VerticalLine ot = fonts_.vertical(turn(st), w.line(mv_plan_->lines[(size_t)o.pair].main),
                                                              (span - 2 * over - dy) * 64, cp * 64);
                            box(ot, (ov.cols[0].x64 >> 6) - cp - (ot.cols.empty() ? 0 : ot.cols[0].x64 >> 6), dy,
                                c.a0, c.a1, c.ol);
                        }
                        hit = mv_cols_.emplace((uint64_t)k << 16 | (uint32_t)st.px, c).first;
                    }
                    const MvCol& c = hit->second;
                    if (c.ok && c.a0 < c.a1 && c.a1 - c.a0 + 2 * (gap + rw) <= width) {
                        wide = std::max(wide, c.a1 - c.a0);
                        most = std::max(most, c.ol);
                    }
                }
                int c0 = (x0 + x1 - wide) / 2;
                if (!s.held) {
                    rules.push_back({c0 - gap - rw, top - over, c0 - gap, top + most + over});
                    rules.push_back({c0 + wide + gap, top - over, c0 + wide + gap + rw, top + most + over});
                }
            }
        }
    } else {
        struct Row {
            const MvRow* row = nullptr;
            const TextStyle* st = nullptr;
            int base = 0, id = 0;
            bool part = false;
        };
        std::vector<Row> laid;
        int asc = fonts_.ascent(st.px);
        for (size_t r = 0; r < rows.size(); r++)
            laid.push_back({&rows[r], &st, asc + (int)r * pitch, (int)r, false});
        std::vector<MvRow> under;
        if (!sub.empty()) {
            under.push_back({0, fonts_.run(ss, sub, Dir::Auto)});
            laid.push_back({&under[0], &ss, (int)rows.size() * pitch + fonts_.ascent(ss.px), (int)rows.size(), true});
        }
        int wide = 0;
        for (const Row& r : laid)
            wide = std::max(wide, (r.row->run.width64 + 63) / 64);
        for (const Row& r : laid) {
            int x0 = (wide - (r.row->run.width64 + 63) / 64) / 2;
            for (const GlyphRun::G& q : r.row->run.g) {
                Rect b;
                if (!fonts_.glyph_box(q.face, r.st->px, (int)q.gid, b) || b.empty())
                    continue;
                int ox = x0 + ((q.x64 + q.dx64 + 32) >> 6), oy = r.base + (q.dy64 >> 6);
                put(*r.st, q.face, 0, q.gid, r.row->b + q.byte, ox, oy,
                    Rect{ox + b.x0, oy + b.y0, ox + b.x1, oy + b.y1}, r.id, r.part);
            }
        }
    }
    s.px = st.px;
    s.lead = head.empty() ? 0 : ls.px;
    s.kind = kind;
    s.rows = vert ? (int)v.cols.size() : (int)rows.size();
    s.vert = vert;
    s.cut = cut;
    if (g.empty())
        return false;
    std::stable_sort(g.begin(), g.end(), [](const MvGlyph& a, const MvGlyph& b) {
        return a.run != b.run ? a.run < b.run : a.along < b.along;
    });
    uint32_t seed = (uint32_t)hash64(title_, hash64(artist_));
    bool after = l.pair >= 0 && l.pair < phrase && prior && !prior->ink.empty();
    bool ruled = kind == MvKind::Vert && (!rules.empty() || s.held || after);
    int64_t mid[32] = {};
    int many[32] = {}, lo = -1, hi = -1;
    for (const MvGlyph& q : g)
        if (q.run >= 0 && q.run < 32) {
            mid[q.run] += q.box.x0 + q.box.x1;
            many[q.run]++;
        }
    for (int r = 0; r < 32; r++)
        if (many[r]) {
            lo = lo < 0 || mid[r] / many[r] < mid[lo] / many[lo] ? r : lo;
            hi = hi < 0 || mid[r] / many[r] > mid[hi] / many[hi] ? r : hi;
        }
    for (size_t k = 0, prev = 0; k < g.size(); k++) {
        uint32_t h = seed ^ ((uint32_t)phrase * 0x9E3779B1u + (uint32_t)k * 0x85EBCA77u);
        h ^= h >> 15;
        h *= 0x2C1B3C6Du;
        h ^= h >> 12;
        size_t side = k ? (prev + 1 + (h >> 7 & 1)) % 3 : (h >> 7) % 3;
        if (ruled) {
            bool left = g[k].run == lo && s.mate.empty(), right = g[k].run == hi && !after;
            size_t allow[2] = {left ? 0u : 1u, 2}, n = left != right ? 2 : 1, can[2], m = 0;
            if (n == 1)
                allow[0] = 2;
            for (size_t i = 0; i < n; i++)
                if (!k || allow[i] != prev)
                    can[m++] = allow[i];
            side = m ? can[(h >> 7) % m] : allow[0];
        }
        prev = side;
        g[k].sx = (int8_t)(side == 0 ? 1 : side == 1 ? -1 : 0);
        g[k].sy = (int8_t)(side == 2 ? 1 : 0);
    }
    auto cjk_at = [&](const MvGlyph& q) {
        std::string_view t = q.sub ? sub : main;
        const char* c = t.data() + std::min<size_t>(q.byte, t.size());
        return c < t.data() + t.size() && cjk_cp(utf8_next(c, t.data() + t.size()));
    };
    auto joined = [&](const MvGlyph& a, const MvGlyph& b) {
        if (a.run != b.run || a.sub != b.sub || cjk_at(a) || cjk_at(b))
            return false;
        std::string_view t = a.sub ? sub : main;
        size_t lo = std::min<size_t>(std::min(a.byte, b.byte), t.size()),
               hi = std::min<size_t>(std::max(a.byte, b.byte), t.size());
        for (const char *c = t.data() + lo, *e = t.data() + hi; c < e;)
            if (blank_cp(utf8_next(c, e)))
                return false;
        return true;
    };
    Rect ink = g[0].box;
    for (const MvGlyph& q : g)
        ink = ink.unite(q.box);
    Rect bare = ink;
    for (const Rect& r : rules)
        ink = ink.unite(r);
    if (!vert)
        col0 = (ink.x0 + ink.x1) / 2;
    std::vector<uint32_t> bytes[2];
    std::vector<int64_t> at[2];
    for (const MvGlyph& q : g)
        bytes[q.sub].push_back(q.byte);
    MvLine ml = l, sl = l;
    ml.kind = kind;
    sl.main = l.sub;
    mv_stagger(w, ml, bytes[0], mv_plan_->dense, at[0], mv_plan_->median);
    mv_stagger(w, sl, bytes[1], mv_plan_->dense, at[1], mv_plan_->median);
    size_t k[2] = {0, 0};
    int64_t last = 0;
    for (MvGlyph& q : g) {
        q.at = at[q.sub][k[q.sub]++];
        last = std::max(last, q.at);
    }
    s.reveal = last + (kind == MvKind::Vert    ? ms(tok::motion_mvScatterMove)
                       : kind == MvKind::Lead  ? 2 * ms(tok::motion_mvLeadStep)
                       : kind == MvKind::Small ? ms(tok::motion_mvSmallIn)
                                               : ms(tok::motion_saverWordFadeIn));
    int64_t move = s.reveal - last;
    std::vector<int64_t> starts;
    for (const MvGlyph& q : g)
        starts.push_back(q.at);
    std::sort(starts.begin(), starts.end());
    size_t peak = 0;
    for (size_t a = 0, b = 0; a < starts.size(); a++) {
        while (b < starts.size() && starts[b] < starts[a] + move)
            b++;
        peak = std::max(peak, b - a);
    }
    bool still = kind == MvKind::Small && (s.rows > 2 || !narrow);
    if (kind == MvKind::Small)
        peak = g.size();
    bool grouped =
        still || mv_off(phrase) - l.ms < s.reveal + mv_out_in(mv_plan_, phrase) || peak > (size_t)kMvUnits;
    std::vector<int> unit(g.size(), 0);
    std::vector<Rect> ubox;
    std::vector<std::pair<int, bool>> urow;
    for (size_t k = 0; k < g.size(); k++) {
        if (k > 0 && grouped && joined(g[k - 1], g[k])) {
            unit[k] = unit[k - 1];
            ubox.back() = ubox.back().unite(g[k].box);
            continue;
        }
        unit[k] = (int)ubox.size();
        ubox.push_back(g[k].box);
        urow.push_back({g[k].run, g[k].sub});
    }
    size_t cap = still ? 0 : (size_t)kMvUnits;
    while (grouped && ubox.size() > cap) {
        size_t best = SIZE_MAX;
        int span = INT32_MAX;
        for (size_t u = 0; u + 1 < ubox.size(); u++) {
            Rect b = ubox[u].unite(ubox[u + 1]);
            int w = vert ? b.y1 - b.y0 : b.x1 - b.x0;
            if (urow[u] == urow[u + 1] && w < span) {
                span = w;
                best = u;
            }
        }
        if (best == SIZE_MAX)
            break;
        ubox[best] = ubox[best].unite(ubox[best + 1]);
        ubox.erase(ubox.begin() + (std::ptrdiff_t)best + 1);
        urow.erase(urow.begin() + (std::ptrdiff_t)best + 1);
        for (int& u : unit)
            u -= u > (int)best;
    }
    if (grouped && kind != MvKind::Small) {
        std::vector<int64_t> first(ubox.size(), INT64_MAX);
        for (size_t k = 0; k < g.size(); k++)
            first[(size_t)unit[k]] = std::min(first[(size_t)unit[k]], g[k].at);
        last = 0;
        for (size_t k = 0; k < g.size(); k++) {
            g[k].at = first[(size_t)unit[k]];
            last = std::max(last, g[k].at);
        }
        s.reveal = last + move;
    }
    for (size_t k = 0; k < g.size(); k++)
        g[k].mid = (ubox[(size_t)unit[k]].x0 + ubox[(size_t)unit[k]].x1) / 2;
    s.grouped = grouped;
    s.widen = kind == MvKind::Small && !still;
    auto fit = [](int x, int lo, int hi) { return lo > hi ? (lo + hi) / 2 : std::clamp(x, lo, hi); };
    const MvSlot* mate = nullptr;
    if (const MvSlot* o = l.pair >= 0 && l.pair < phrase ? mv_find(l.pair) : nullptr; o && !o->ink.empty())
        mate = o;
    MvPose here = mv_pose(*mv_plan_, mv_takes(mv_plan_), l.ms);
    std::vector<uint32_t> view = mv_view(mv_map_, here);
    std::vector<int> subj;
    for (const Rect& o : cells)
        if (std::find(subj.begin(), subj.end(), o.x0 / bw) == subj.end())
            subj.push_back(o.x0 / bw);
    std::vector<int> bands;
    std::vector<std::pair<int, int>> spots;
    size_t opposite = SIZE_MAX;
    auto row_at = [&](fx f) { return fx_round(fx_mul(f, fx_int(kPortraitH))) - (ink.y0 + ink.y1) / 2; };
    if (kind == MvKind::Vert && mate) {
        spots.push_back({mate->colx - fx_round(fx_mul(tok::mvBlockX, fx_int(st.px))) - col0,
                         mate->top + fx_round(fx_mul(tok::mvBlockY, fx_int(st.px)))});
    } else if (vert) {
        bands = mv_bands(view);
        bool low = kind == MvKind::Lead && mate;
        if (low) {
            bool right = (mate->ink.x0 + mate->ink.x1) / 2 > kPortraitW / 2;
            auto side = [&](int b) { return ((2 * b + 1) * kPortraitW / (2 * kMvBands) > kPortraitW / 2) != right; };
            opposite = (size_t)(std::stable_partition(bands.begin(), bands.end(), side) - bands.begin());
        }
        for (int b : bands)
            spots.push_back(
                {(2 * b + 1) * kPortraitW / (2 * kMvBands) - col0, low ? kPortraitH - m - ink.y1 : m - ink.y0});
        for (int b = 0; b < kMvBands; b++)
            if (std::find(bands.begin(), bands.end(), b) == bands.end())
                spots.push_back(
                    {(2 * b + 1) * kPortraitW / (2 * kMvBands) - col0, low ? kPortraitH - m - ink.y1 : m - ink.y0});
    } else {
        if (int b = mv_busy(view, false); cells.empty() && b >= 0)
            add(cells, {0, b * bh, kPortraitW, (b + 1) * bh});
        int cx = (kPortraitW - ink.x0 - ink.x1) / 2;
        int y0 = row_at(kind == MvKind::Big ? tok::mvBigY : tok::mvSmallY), lo = m - ink.y0,
            hi = kPortraitH - m - ink.y1;
        std::vector<int> rows_at;
        for (int b = 0; b < kMvBands; b++)
            rows_at.push_back((2 * b + 1) * kPortraitH / (2 * kMvBands) - (ink.y0 + ink.y1) / 2);
        std::stable_sort(rows_at.begin(), rows_at.end(),
                         [&](int a, int b) { return std::abs(fit(a, lo, hi) - y0) < std::abs(fit(b, lo, hi) - y0); });
        spots.push_back({cx, fit(y0, lo, hi)});
        for (int y : rows_at)
            spots.push_back({cx, y});
    }
    auto clean = [&](const std::vector<Rect>& on, int x, int y) {
        Rect self{ink.x0 + x, ink.y0 + y, ink.x1 + x, ink.y1 + y};
        return std::all_of(on.begin(), on.end(), [&](const Rect& o) { return self.intersect(o).empty(); });
    };
    std::vector<Rect> shown;
    for (int p = std::max(0, phrase - 2); p < phrase; p++) {
        const MvSlot* o = mv_find(p);
        if (o && !(kind == MvKind::Vert && p == l.pair) && !o->ink.empty() && mv_off(p) > l.ms)
            shown.push_back(o->ink);
    }
    for (const MvSlot& o : mv_slot_)
        if (o.plan && o.plan != mv_plan_ && o.phrase >= 0 && o.leave < 0 && !o.ink.empty() &&
            mv_off_in(o.plan, o.phrase, o.lag) > l.ms)
            shown.push_back(o.ink);
    if (!vert || (kind == MvKind::Vert && mate))
        subj.clear();
    else if (int b = mv_busy(view, true); subj.empty() && b >= 0)
        subj.push_back(b);
    int far = tok::mvSubject >> kFxBits;
    auto off = [&](int x0, int x1) {
        int c0 = std::clamp(x0 * kMvBands / kPortraitW, 0, kMvBands - 1),
            c1 = std::clamp((x1 - 1) * kMvBands / kPortraitW, 0, kMvBands - 1);
        return std::all_of(subj.begin(), subj.end(), [&](int b) { return c1 <= b - far || c0 >= b + far; });
    };
    Rect text = bare;
    for (const MvGlyph& q : s.mate)
        text = text.unite(q.box);
    auto apart = [&](int x) { return off(text.x0 + x, text.x1 + x); };
    bool couple = kind == MvKind::Lead && vert && l.pair >= 0;
    auto corner = [&](int x, int y) {
        Rect self{ink.x0 + x, ink.y0 + y, ink.x1 + x, ink.y1 + y};
        int w = ink.x1 - ink.x0, h = ink.y1 - ink.y0;
        bool right = self.x0 + self.x1 > kPortraitW;
        for (int b : bands) {
            int c = (2 * b + 1) * kPortraitW / (2 * kMvBands);
            if ((c > kPortraitW / 2) == right)
                continue;
            int x0 = fit(c - w / 2, m, kPortraitW - m - w);
            Rect pal{x0, kPortraitH - m - h, x0 + w, kPortraitH - m};
            if (off(pal.x0, pal.x1) && pal.intersect(self).empty())
                return true;
        }
        return false;
    };
    auto pick = [&](auto keep) {
        int64_t least = -1;
        for (size_t k = 0; k < spots.size(); k++) {
            int x = fit(spots[k].first, m - ink.x0, kPortraitW - m - ink.x1);
            int y = fit(spots[k].second, m - ink.y0, kPortraitH - m - ink.y1);
            int64_t over = 0;
            for (const Rect& o : shown) {
                Rect hit = Rect{ink.x0 + x, ink.y0 + y, ink.x1 + x, ink.y1 + y}.intersect(o);
                over += hit.empty() ? 0 : (int64_t)(hit.x1 - hit.x0) * (hit.y1 - hit.y0);
            }
            if (!keep(k, x, y, over))
                continue;
            if (least < 0 || over < least) {
                least = over;
                s.x = x;
                s.y = y;
            }
            if (least == 0)
                break;
        }
        return least >= 0;
    };
    bool placed = s.held || pick([&](size_t k, int x, int y, int64_t over) {
        return k < opposite && apart(x) && clean(cells, x, y) && (!couple || (mate ? over == 0 : corner(x, y)));
    });
    if (!placed && couple)
        placed = mate ? pick([&](size_t, int x, int y, int64_t over) {
            return apart(x) && over == 0 && clean(cells, x, y);
        }) || pick([&](size_t k, int x, int y, int64_t over) {
            return k < opposite && over == 0 && clean(cells, x, y);
        }) || pick([&](size_t, int x, int y, int64_t over) { return over == 0 && clean(cells, x, y); })
                      : pick([&](size_t, int x, int y, int64_t) { return apart(x) && clean(cells, x, y); });
    auto main1 = [&] {
        for (size_t k = 0; k < spots.size() && k < opposite; k++)
            if (apart(fit(spots[k].first, m - ink.x0, kPortraitW - m - ink.x1)))
                return true;
        return false;
    };
    if (!placed && vert && !couple && used + 1 < cols && !main1()) {
        s = MvSlot{};
        return mv_lay(s, phrase, used + 1, lag);
    }
    placed = placed || pick([&](size_t, int x, int y, int64_t) { return clean(cells, x, y); });
    if (!placed && !spots.empty()) {
        auto area = [&](const Rect& a, const Rect& b) {
            Rect hit = a.intersect(b);
            return hit.empty() ? (int64_t)0 : (int64_t)(hit.x1 - hit.x0) * (hit.y1 - hit.y0);
        };
        int lr = 2;
        int64_t lo = 0, lv = 0;
        for (size_t k = 0; k < spots.size(); k++) {
            int x = fit(spots[k].first, m - ink.x0, kPortraitW - m - ink.x1),
                y = fit(spots[k].second, m - ink.y0, kPortraitH - m - ink.y1);
            Rect self{ink.x0 + x, ink.y0 + y, ink.x1 + x, ink.y1 + y};
            int64_t on = 0, over = 0;
            for (const Rect& f : faces)
                on += area(self, f);
            for (const Rect& o : shown)
                over += area(self, o);
            int rule = k < opposite && (!couple || (mate ? over == 0 : corner(x, y))) ? 0 : 1;
            if (rule < lr || (rule == lr && (on < lo || (on == lo && over < lv)))) {
                lr = rule;
                lo = on;
                lv = over;
                s.x = x;
                s.y = y;
                s.over = on;
            }
        }
    }
    s.ink = {ink.x0 + s.x, ink.y0 + s.y, ink.x1 + s.x, ink.y1 + s.y};
    s.glyphs = {bare.x0 + s.x, bare.y0 + s.y, bare.x1 + s.x, bare.y1 + s.y};
    s.colx = s.x + col0;
    s.top = s.y;
    if (!rules.empty()) {
        auto first = std::find_if(g.begin(), g.end(), [](const MvGlyph& q) { return q.run == 0; });
        MvRules r{mv_plan_, phrase, s.y + top, {}, 0, mv_section_end(*mv_plan_, mv_section_of(*mv_plan_, l.ms)),
                  first == g.end() ? 0 : first->at};
        for (int k = 0; k < 2; k++)
            r.rule[k] = {rules[k].x0 + s.x, rules[k].y0 + s.y, rules[k].x1 + s.x, rules[k].y1 + s.y};
        r.from = l.ms + r.at;
        mv_rules_.erase(std::remove_if(mv_rules_.begin(), mv_rules_.end(),
                                       [&](const MvRules& o) { return o.plan != mv_plan_ || o.phrase == phrase; }),
                        mv_rules_.end());
        if (mv_rules_.size() > kMvSlots)
            mv_rules_.erase(mv_rules_.begin());
        mv_rules_.push_back(r);
    } else if (kind == MvKind::Small || kind == MvKind::Big) {
        for (MvRules& r : mv_rules_)
            if (r.plan == mv_plan_ && mv_same_shot(mv_plan_, r.phrase, phrase))
                r.until = std::min(r.until, l.ms);
    }
    auto j = std::make_shared<MvAtlas>();
    j->g = g;
    j->ink = bare;
    j->rules = rules;
    if (s.widen) {
        auto w = std::make_shared<MvAtlas>();
        int cx = (ink.x0 + ink.x1) / 2, far = 0;
        w->g = g;
        for (MvGlyph& q : w->g) {
            int dx = fx_round(fx_mul(fx_int(q.mid - cx), tok::mvWiden));
            q.ox += dx;
            q.box = {q.box.x0 + dx, q.box.y0, q.box.x1 + dx, q.box.y1};
            far = std::max(far, std::abs(q.mid - cx));
        }
        w->ink = w->g[0].box;
        for (const MvGlyph& q : w->g)
            w->ink = w->ink.unite(q.box);
        double tau = (double)std::max<int64_t>(1, ms(tok::motion_mvWiden)),
               reach = 2.0 * far * tok::mvWiden / kOne;
        s.settle = reach > 1 ? (int64_t)std::ceil(tau * std::log(reach)) : 0;
        s.wide = std::move(w);
    }
    j->unit = std::move(unit);
    j->ubox = std::move(ubox);
    int r1 = std::max(1, px(tok::mvBlur));
    for (int lvl = 0; lvl < kMvLevels; lvl++)
        j->rad[lvl] = lvl * r1;
    j->pad = j->rad[kMvLevels - 1] + 2;
    if (s.wide) {
        for (int lvl = 0; lvl < kMvLevels; lvl++)
            s.wide->rad[lvl] = j->rad[lvl];
        s.wide->pad = j->pad;
    }
    s.job = std::move(j);
    return true;
}

double Saver::mv_gain(const Rect& r) const
{
    if (r.empty())
        return 1;
    double gx = 0, gy = 0;
    for (int x = r.x0; x < r.x1; x++)
        gx += 1 - mv_edge(x + 0.5, kPortraitH / 2.0, kPortraitW, kPortraitH);
    for (int y = r.y0; y < r.y1; y++)
        gy += 1 - mv_edge(kPortraitW / 2.0, y + 0.5, kPortraitW, kPortraitH);
    return gx / (r.x1 - r.x0) * gy / (r.y1 - r.y0);
}

void Saver::mv_lab_start()
{
    mv_lab_.reset();
    if (!mv_g_ || mv_g_->w <= 0 || mv_g_->h <= 0)
        return;
    auto j = std::make_shared<MvLab>();
    j->cell = std::max(2, kPortraitW / 60);
    j->w = mv_g_->w / j->cell;
    j->h = mv_g_->h / j->cell;
    std::weak_ptr<const Image> w = mv_g_;
    mv_lab_ = j;
    fonts_.post_ahead(
        [j, w] {
            int64_t t0 = log_info_on() ? prof::mono_ns() : 0;
            if (std::shared_ptr<const Image> g = w.lock())
                mv_lab_build(*j, *g);
            if (t0)
                log_info("funeos: mv lab %dx%d cells built in %.1f ms\n", j->w, j->h, (prof::mono_ns() - t0) / 1e6);
            j->done.store(true, std::memory_order_release);
            return false;
        },
        0);
}

void Saver::mv_lab_build(MvLab& j, const Image& g)
{
    double lin[256];
    for (int k = 0; k < 256; k++)
        lin[k] = mv_lin(k);
    int vw = std::min(j.w * j.cell, g.w), vh = std::min(j.h * j.cell, g.h), vx = 0, vy = 0;
    size_t n = (size_t)j.w * j.h;
    std::vector<double> sum(3 * n);
    std::vector<int> count(n);
    for (int y = 0; y < vh; y++) {
        int cy = std::min(j.h - 1, y / j.cell);
        for (int x = 0; x < vw; x++) {
            size_t c = (size_t)cy * j.w + (size_t)std::min(j.w - 1, x / j.cell);
            uint32_t p = LiveF::unpack(g.mem[g.index(vx + x, vy + y)]);
            sum[3 * c] += lin[p >> 16 & 255];
            sum[3 * c + 1] += lin[p >> 8 & 255];
            sum[3 * c + 2] += lin[p & 255];
            count[c]++;
        }
    }
    j.lab.assign(3 * n, 0);
    for (size_t c = 0; c < n; c++) {
        double k = count[c] ? 1.0 / count[c] : 0;
        MvLabC v = mv_to_lab(sum[3 * c] * k, sum[3 * c + 1] * k, sum[3 * c + 2] * k);
        j.lab[3 * c] = (uint8_t)std::lround(std::clamp(v.L, 0.0, 100.0) * 2.55);
        j.lab[3 * c + 1] = (uint8_t)std::lround(std::clamp(v.a + 128, 0.0, 255.0));
        j.lab[3 * c + 2] = (uint8_t)std::lround(std::clamp(v.b + 128, 0.0, 255.0));
    }
}

Saver::MvPick Saver::mv_pick(const std::vector<Rect>& boxes, int phrase, const std::vector<MvPose>& poses,
                             const std::vector<MvExpo>* ex) const
{
    const MvLab* j = mv_lab_ && mv_lab_->done.load(std::memory_order_acquire) ? mv_lab_.get() : nullptr;
    auto lab_of = [](uint32_t c) { return mv_to_lab(mv_lin(c >> 16 & 255), mv_lin(c >> 8 & 255), mv_lin(c & 255)); };
    auto med = [](std::vector<double> v) {
        std::nth_element(v.begin(), v.begin() + (ptrdiff_t)(v.size() / 2), v.end());
        return v[v.size() / 2];
    };
    Rect box;
    for (const Rect& b : boxes)
        box = box.empty() ? b : box.unite(b);
    double gain = std::clamp(mv_gain(box), 0.0, 1.0);
    auto gained = [gain](const MvLabC& c, const MvExpo& e) {
        double r = 0, g = 0, b = 0;
        mv_from_lab(c, r, g, b);
        auto k = [&](double v) {
            return mv_lin(std::clamp(mv_gam(v) * (e.gain / 256.0) + e.lift, 0.0, 255.0) * gain);
        };
        return mv_to_lab(k(r), k(g), k(b));
    };
    auto y_of = [](double l) { return mv_lab_r((l + 16) / 116); };
    double lo = 1e9, hi = -1e9;
    MvLabC m{1e9, 0, 0};
    for (size_t i = 0; i < poses.size(); i++) {
        const MvPose& ps = poses[i];
        MvExpo e = ex && i < ex->size() ? (*ex)[i] : MvExpo{};
        std::vector<double> L, A, B;
        auto take = [&](const MvLabC& v) {
            L.push_back(v.L);
            A.push_back(v.a);
            B.push_back(v.b);
        };
        int full = j ? std::max(1, (int)std::lround(j->cell * ps.scale / 65536.0)) : 1, step = std::max(1, full / 2);
        std::vector<uint8_t> hit(j ? (size_t)j->w * j->h : 0, 0);
        for (const Rect& b : boxes)
            for (int y = b.y0; j && y < b.y1; y += step)
                for (int x = b.x0; x < b.x1; x += step) {
                    double px = 0, py = 0;
                    mv_unview(ps, x + 0.5, y + 0.5, px, py);
                    int cx = std::clamp((int)(px / j->cell), 0, j->w - 1),
                        cy = std::clamp((int)(py / j->cell), 0, j->h - 1);
                    size_t at = (size_t)cy * j->w + cx;
                    if (hit[at])
                        continue;
                    hit[at] = 1;
                    const uint8_t* c = &j->lab[3 * at];
                    take({c[0] / 2.55, c[1] - 128.0, c[2] - 128.0});
                }
        if (L.empty())
            take(lab_of(palette(dark_scheme()).bg));
        MvLabC here = gained({med(L), med(A), med(B)}, e);
        m = here.L < m.L ? here : m;
        lo = std::min(lo, gained({*std::min_element(L.begin(), L.end()), 0, 0}, e).L);
        hi = std::max(hi, gained({*std::max_element(L.begin(), L.end()), 0, 0}, e).L);
    }
    if (poses.empty()) {
        m = gained(lab_of(palette(dark_scheme()).bg), MvExpo{});
        lo = hi = gained({m.L, 0, 0}, MvExpo{}).L;
    }
    double yg = y_of(m.L);
    auto num = [](int32_t v) { return v / 65536.0; };
    double floor = num(tok::mvContrast);
    MvPick p;
    p.L = m.L;
    p.C = std::hypot(m.a, m.b);
    p.H = std::fmod(std::atan2(m.b, m.a) * 180 / M_PI + 360, 360);
    p.lo = lo;
    p.hi = hi;
    p.halo = kMvShade;
    double ylo = y_of(p.lo), yhi = y_of(p.hi);
    if (p.lo >= num(tok::mvDarkL) && p.hi - p.lo <= num(tok::mvDarkFlat)) {
        double c = std::min(num(tok::mvDarkC), p.C + num(tok::mvDarkCOver)), h = p.H * M_PI / 180;
        double step = std::max(0.5, num(tok::mvDarkStep)), low = num(tok::mvDarkMin);
        for (double l = num(tok::mvDarkL0);; l -= step) {
            p.ink = mv_lch(std::max(l, low), c, h);
            p.contrast = mv_contrast(mv_y_of(p.ink), ylo);
            if (p.contrast >= floor || l - step < low)
                break;
        }
        p.dark = p.contrast >= floor;
        p.ring0 = 0;
        p.ring1 = 1;
    }
    if (!p.dark) {
        p.ink = kMvWhite;
        double yw = mv_y_of(p.ink), yf = std::max(0.0, (yw + 0.05) / floor - 0.05), lf = mv_gam(yf),
               lmed = mv_gam(yg), lmax = mv_gam(yhi);
        double a = std::max(num(tok::mvHaloDark) / std::max(1.0, lmed), lmax > lf ? 1 - lf / lmax : 0.0);
        a = std::clamp(a, 0.0, 1.0);
        p.halo_a = std::min(256, (int)std::ceil(256 * a));
        p.contrast = mv_contrast(yw, mv_lin(lmax * (1 - p.halo_a / 256.0)));
        p.ring0 = std::max(1.0, std_to_px(tok::mvHalo) / 65536.0);
        p.ring1 = std::max(p.ring0 + 1, std_to_px(tok::mvHaloFade) / 65536.0);
    }
    log_info("funeos: mv: block %d L %.1f H %.0f C %.1f lo %.1f hi %.1f pick %s ink #%06X halo %d contrast %.2f\n",
             phrase, p.L, p.H, p.C, p.lo, p.hi, p.dark ? "dark" : "white", (unsigned)p.ink, p.halo_a, p.contrast);
    return p;
}

bool Saver::mv_take_pick(MvSlot& s)
{
    if (mv_g_ && !(mv_lab_ && mv_lab_->done.load(std::memory_order_acquire)))
        return false;
    const MvLine* l = s.plan && s.phrase >= 0 && (size_t)s.phrase < s.plan->lines.size()
                          ? &s.plan->lines[(size_t)s.phrase]
                          : nullptr;
    MvRules *own = nullptr, *from = nullptr;
    for (MvRules& r : mv_rules_) {
        if (r.plan != s.plan)
            continue;
        if (r.phrase == s.phrase)
            own = &r;
        else if (s.held && r.phrase < s.phrase && mv_same_shot(s.plan, r.phrase, s.phrase))
            from = &r;
        else if (l && s.kind == MvKind::Vert && l->pair >= 0 && l->pair < s.phrase && r.phrase == l->pair)
            from = &r;
    }
    if (from && !own && !from->picked && mv_find(from->phrase))
        return false;
    bool card = &s == &mv_card_;
    std::vector<MvExpo> ex;
    std::vector<MvPose> poses = mv_path(s, &ex);
    s.pick = mv_pick(mv_boxes(s, card ? 0 : -1), s.phrase, poses, &ex);
    double kept = from && !own ? mv_on(from->pick, s.pick) : 0;
    if (kept >= tok::mvContrast / 65536.0) {
        s.pick.ink = from->pick.ink;
        s.pick.halo = from->pick.halo;
        s.pick.halo_a = from->pick.halo_a;
        s.pick.dark = from->pick.dark;
        s.pick.ring0 = from->pick.ring0;
        s.pick.ring1 = from->pick.ring1;
        s.pick.contrast = kept;
    }
    s.lower = card ? mv_pick(mv_boxes(s, 1), s.phrase, poses, &ex) : s.pick;
    if (own) {
        own->pick = s.pick;
        own->picked = true;
    } else if (from && !from->picked) {
        from->pick = s.pick;
        from->picked = true;
    }
    s.picked = true;
    if (&s == &mv_card_) {
        mv_card_lab_ = mv_lab_;
    }
    for (MvAtlas* j : {s.job.get(), s.wide.get()})
        if (j) {
            j->ring0 = s.pick.ring0;
            j->ring1 = s.pick.ring1;
            j->low0 = s.lower.ring0;
            j->low1 = s.lower.ring1;
            j->shade = std::max(1, (int)std::ceil(s.pick.ring1));
        }
    return true;
}

bool Saver::mv_lay_card(MvSlot& s)
{
    s.gen = ++mv_slot_gen_;
    int m = px(tok::saverBottomMargin), wide = kPortraitW - 2 * m;
    TextStyle title{Weight::Light, text_px(tok::mvCard), to64(tok::mvCardTracking), Case::Mixed, false};
    TextStyle names{Weight::Light, fx_round(tok::minTextPx), 0, Case::Upper, false};
    names.track64 = fx_round(fx_mul(tok::mvCardNameTracking, fx_int(names.px * 64)));
    auto inside = [&](const TextStyle& t) { return wide - 2 * fx_round(fx_mul(tok::mvPillPadX, fx_int(t.px))); };
    GlyphRun head;
    if (!title_.empty()) {
        for (fx tr = tok::mvCardTracking;; tr -= std::min(tr, kOne)) {
            title.track64 = to64(tr);
            head = fonts_.run(title, title_, Dir::Auto);
            if (head.width64 <= (int64_t)inside(title) * 64 || tr == 0)
                break;
        }
        for (fx z = tok::mvCard; head.width64 > (int64_t)inside(title) * 64 && to_px(z) > tok::minTextPx;) {
            z -= tok::mvStep;
            title.px = text_px(z);
            head = fonts_.run(title, title_, Dir::Auto);
        }
        s.cut = head.width64 > (int64_t)inside(title) * 64;
        if (s.cut)
            head = mv_dots(title, title_, inside(title));
        s.px = title.px;
        s.track = title.track64;
    }
    int padx = fx_round(fx_mul(tok::mvPillPadX, fx_int(title.px)));
    int pady = fx_round(fx_mul(tok::mvPillPadY, fx_int(title.px)));
    int tall = fonts_.ascent(title.px) + fonts_.descent(title.px) + 2 * pady;
    int gap = std::max(1, fx_floor(fx_mul(tok::mvCardGap, fx_int(tall))));
    int base[2] = {pady + fonts_.ascent(title.px), tall + gap + fonts_.ascent(names.px)}, half = 0;
    for (int r = 0; r < 2; r++) {
        const std::string& t = r ? artist_ : title_;
        const TextStyle& st = r ? names : title;
        if (t.empty())
            continue;
        GlyphRun run = r ? fonts_.run(st, t, Dir::Auto) : head;
        if (r && run.width64 > (int64_t)wide * 64)
            run = mv_dots(st, t, wide);
        int x0 = -(int)((run.width64 + 127) / 128);
        if (!r)
            half = -x0;
        for (const GlyphRun::G& q : run.g) {
            Rect b;
            if (!fonts_.glyph_box(q.face, st.px, (int)q.gid, b) || b.empty())
                continue;
            int ox = x0 + ((q.x64 + q.dx64 + 32) >> 6), oy = base[r] + (q.dy64 >> 6);
            MvGlyph g;
            g.face = q.face;
            g.gid = q.gid;
            g.byte = q.byte;
            g.px = st.px;
            g.ox = ox;
            g.oy = oy;
            g.box = {ox + b.x0, oy + b.y0, ox + b.x1, oy + b.y1};
            g.run = r;
            g.along = ox;
            s.g.push_back(g);
        }
    }
    if (s.g.empty())
        return false;
    auto j = std::make_shared<MvAtlas>();
    j->g = s.g;
    if (!title_.empty()) {
        j->pill = {-half - padx, 0, half + padx, tall};
        j->line = std::max(1, fx_round(tok::mvCardRule));
    }
    j->ink = s.g[0].box;
    for (const MvGlyph& g : s.g)
        j->ink = j->ink.unite(g.box);
    if (!j->pill.empty())
        j->ink = j->ink.unite(j->pill);
    j->cells = false;
    auto fit = [](int v, int lo, int hi) { return lo > hi ? (lo + hi) / 2 : std::clamp(v, lo, hi); };
    s.x = fit(kPortraitW / 2, m - j->ink.x0, kPortraitW - m - j->ink.x1);
    s.y = fit(fx_round(fx_mul(tok::mvCardY, fx_int(kPortraitH))) - tall / 2, m - j->ink.y0, kPortraitH - m - j->ink.y1);
    s.ink = {j->ink.x0 + s.x, j->ink.y0 + s.y, j->ink.x1 + s.x, j->ink.y1 + s.y};
    j->pad = (int)std::ceil(std_to_px(tok::mvHaloFade) / 65536.0) + 2;
    j->cut = title_.empty() || artist_.empty() ? 0 : tall + gap / 2 - j->ink.y0 + j->pad;
    s.job = std::move(j);
    return true;
}

void Saver::mv_hold(MvSlot& s, bool sync)
{
    if (s.posted || !s.job || (!s.picked && !mv_take_pick(s)))
        return;
    bool all = true;
    for (const MvGlyph& g : s.g)
        all = hold(Later{g.face, g.gid, g.px, g.angle, 0}, sync) != nullptr && all;
    for (const MvGlyph& g : s.mate)
        all = hold(Later{g.face, g.gid, g.px, g.angle, 0}, sync) != nullptr && all;
    if (!all)
        return;
    std::shared_ptr<MvAtlas> j = s.job;
    j->r.clear();
    j->r.reserve(s.g.size());
    for (const MvGlyph& g : s.g)
        j->r.push_back(*hold(Later{g.face, g.gid, g.px, g.angle, 0}, false));
    if (s.kind == MvKind::Vert && (!j->rules.empty() || s.held)) {
        int x0 = std::numeric_limits<int>::max(), x1 = std::numeric_limits<int>::min(), b0 = x0, b1 = x1;
        auto ink = [&](const MvGlyph& q, const GlyphRaster& r) {
            b0 = std::min(b0, q.box.x0);
            b1 = std::max(b1, q.box.x1);
            if (r.cov.size() != (size_t)r.w * r.h)
                return;
            for (int y = 0; y < r.h; y++)
                for (int x = 0; x < r.w; x++)
                    if (r.cov[(size_t)y * r.w + x] >= 128) {
                        x0 = std::min(x0, q.ox + r.xoff + x);
                        x1 = std::max(x1, q.ox + r.xoff + x + 1);
                    }
        };
        for (size_t k = 0; k < s.g.size() && k < j->r.size(); k++)
            ink(s.g[k], j->r[k]);
        for (const MvGlyph& g : s.mate)
            if (const GlyphRaster* r = hold(Later{g.face, g.gid, g.px, g.angle, 0}, false))
                ink(g, *r);
        if (x0 < x1) {
            s.ink0 = x0;
            s.ink1 = x1;
        }
        for (Rect& r : j->rules) {
            int d = x0 >= x1 || b0 >= b1 ? 0 : r.x1 <= (x0 + x1) / 2 ? x0 - b0 : x1 - b1;
            r = {r.x0 + d, r.y0, r.x1 + d, r.y1};
        }
        for (MvRules& p : mv_rules_)
            if (p.plan == s.plan && p.phrase == s.phrase && j->rules.size() == 2)
                for (int k = 0; k < 2; k++)
                    p.rule[k] = {j->rules[k].x0 + s.x, j->rules[k].y0 + s.y, j->rules[k].x1 + s.x, j->rules[k].y1 + s.y};
    }
    s.posted = true;
    std::shared_ptr<MvAtlas> w = s.wide;
    if (w)
        w->r = j->r;
    fonts_.post_ahead(
        [j, w] {
            mv_build(*j);
            j->done.store(true, std::memory_order_release);
            if (w) {
                mv_build(*w);
                w->done.store(true, std::memory_order_release);
            }
            return false;
        },
        0);
}

void Saver::mv_want(int64_t now)
{
    int64_t pos = std::max<int64_t>(0, mv_pos(now));
    size_t tn = title_.size();
    bool same = mv_card_key_.size() == tn + 1 + artist_.size() && !mv_card_key_.compare(0, tn, title_) &&
                mv_card_key_[tn] == '\n' && !mv_card_key_.compare(tn + 1, std::string::npos, artist_);
    bool flip = false;
    if (mv_card_.picked && mv_lab_ && mv_lab_->done.load(std::memory_order_acquire) &&
        mv_lab_ != mv_card_lab_) {
        mv_card_lab_ = mv_lab_;
        flip = mv_pick(mv_boxes(mv_card_, 0), -1, {mv_shown_}).dark != mv_card_.pick.dark ||
               mv_pick(mv_boxes(mv_card_, 1), -1, {mv_shown_}).dark != mv_card_.lower.dark;
    }
    if (!same || (mv_card_.job && flip)) {
        if (mv_card_.job)
            mv_card_swap(now, pos);
        mv_card_key_ = title_ + "\n" + artist_;
        mv_card_ = MvSlot{};
        mv_lay_card(mv_card_);
    }
    mv_card_gen_ = mv_gen_;
    bool inl = !fonts_.worker();
    mv_hold(mv_card_, inl && mv_card_a(pos) > 0);
    for (MvSlot* s : {&mv_slot_[0], &mv_slot_[1], &mv_slot_[2], &mv_card_, &mv_ahead_})
        if (s->posted && !s->ready && s->job->done.load(std::memory_order_acquire)) {
            s->ready = true;
            full_ = full_ || s != &mv_ahead_;
        }
    if (mv_card_.ready && mv_card_ready_at_ < 0)
        mv_card_ready_at_ = now;
    if (mv_card_.job && !mv_card_.ready && mv_card_at_ < 0 && mv_card_a(pos) > 0)
        mv_card_at_ = now;
    bool due = (mv_job_ && !mv_plan_) || (mv_card_.job && !mv_card_.ready && mv_card_a(pos) > 0);
    for (const MvSlot* o : {&mv_slot_[0], &mv_slot_[1], &mv_slot_[2], &mv_ahead_})
        due = due || (o->job && !o->ready && o->plan && o->phrase >= 0 &&
                      o->plan->lines[(size_t)o->phrase].ms + o->lag - pos < kLeadMs);
    if (due)
        fonts_.boost();
    if (mv_card_at_ >= 0 && mv_card_ready_at_ >= 0 &&
        now >= std::max(mv_card_at_, mv_card_ready_at_) + ms(tok::motion_mvCardFade)) {
        mv_card_old_ = MvSlot{};
        mv_card_at_ = -1;
        full_ = true;
    }
    if (mv_fx_ && !mv_fx_seen_ && mv_fx_->done.load(std::memory_order_acquire)) {
        mv_fx_seen_ = true;
        full_ = true;
    }
    if (!mv_plan_ || !mv_words_)
        return;
    const MvPlan& p = *mv_plan_;
    int i = mv_line_at(p, pos), n = (int)p.lines.size();
    int64_t hand = ms(tok::motion_mvOverlap);
    bool face = !p.kana || fonts_.serif_ready();
    for (MvSlot& s : mv_slot_)
        if (s.plan && s.phrase >= 0 && s.leave < 0 && (s.plan != mv_plan_ || s.phrase < i - 1))
            mv_hold(s, inl);
    if (mv_ahead_.phrase >= 0 && (mv_ahead_.plan != mv_plan_ || mv_ahead_.phrase < i - 1 || mv_ahead_.phrase > i + 1))
        mv_ahead_ = MvSlot{};
    bool laid = false;
    for (int k = std::max(0, i - 1); k <= i + 1 && k < n; k++) {
        const MvLine& l = p.lines[(size_t)k];
        if (l.blank || (mv_push_from_ >= 0 && l.ms <= mv_push_from_) || (mv_seek_ >= 0 && l.ms < mv_seek_ - hand))
            continue;
        MvSlot* s = const_cast<MvSlot*>(mv_find(k));
        if (!s) {
            int64_t lag = mv_seek_ >= 0 && l.ms <= mv_seek_ ? mv_seek_ - l.ms : 0;
            bool gone = pos >= mv_off_in(mv_plan_, k, lag) + mv_out_in(mv_plan_, k, lag);
            if (gone && mv_ahead_.phrase == k)
                mv_ahead_ = MvSlot{};
            if (!face || (mv_await_ && l.ms - pos >= hand) || gone)
                continue;
            auto free = [&](const MvSlot& o) {
                return o.phrase < 0 ||
                       (o.plan == mv_plan_ && o.leave < 0 && o.phrase < k &&
                        pos >= mv_off_in(mv_plan_, o.phrase, o.lag) + mv_out_in(mv_plan_, o.phrase, o.lag));
            };
            s = free(mv_slot_[k % kMvSlots]) ? &mv_slot_[k % kMvSlots] : nullptr;
            for (MvSlot& o : mv_slot_)
                s = s ? s : free(o) ? &o : nullptr;
            bool ahead = mv_ahead_.phrase == k;
            if (s && ahead) {
                *s = std::move(mv_ahead_);
                mv_ahead_ = MvSlot{};
            } else if (!ahead) {
                if (laid || (!s && mv_ahead_.phrase >= 0))
                    continue;
                s = s ? s : &mv_ahead_;
                laid = true;
                *s = MvSlot{};
                if (!mv_lay(*s, k, 0, lag))
                    continue;
                s->lag = lag;
            } else {
                s = &mv_ahead_;
            }
        }
        mv_hold(*s, inl && k <= i && s != &mv_ahead_);
    }
    for (MvSlot& s : mv_slot_) {
        if (!s.job || !s.plan || s.phrase < 0 || s.leave >= 0)
            continue;
        int64_t at = s.plan->lines[(size_t)s.phrase].ms + s.lag, stop = mv_off_in(s.plan, s.phrase, s.lag);
        bool done = s.job->done.load(std::memory_order_acquire);
        if (!done && pos >= at + s.wait) {
            if (at + s.wait < stop && pos >= stop) {
                mv_lost_++;
                mv_late_ms_ = std::max(mv_late_ms_, pos - at);
            }
            s.wait = pos - at;
        }
        if (s.ready && s.in_at < 0 && pos >= at + s.wait) {
            if (s.wait > 0 && at + s.wait < stop) {
                mv_late_++;
                mv_late_ms_ = std::max(mv_late_ms_, s.wait);
            }
            s.in_at = now;
            s.in_pos = pos;
        } else if (s.in_pos >= 0 && pos != s.in_pos) {
            s.lift = std::max<int64_t>(0, now - s.in_at - (pos - at - s.wait));
            s.in_pos = -1;
        }
        for (MvRules& r : mv_rules_)
            if (r.plan == s.plan && r.phrase == s.phrase) {
                r.from = at + s.wait + r.at - s.lift;
                if (s.in_pos >= 0 && now - s.in_at >= r.at)
                    r.from = std::min(r.from, pos);
                r.job = r.on ? nullptr : s.job;
            } else if (s.held && s.ready && !r.on && r.plan == s.plan && r.phrase < s.phrase &&
                       mv_same_shot(s.plan, r.phrase, s.phrase) && !mv_find(r.phrase)) {
                r.on = true;
                r.job.reset();
            }
    }
    for (MvRules& r : mv_rules_)
        if (!r.on && r.job && r.job->done.load(std::memory_order_acquire)) {
            r.on = true;
            r.job.reset();
        }
}

void Saver::mv_build(MvAtlas& j)
{
    int pad = j.pad, lw = j.ink.x1 - j.ink.x0 + 2 * pad, lh = j.ink.y1 - j.ink.y0 + 2 * pad;
    if (lw <= 0 || lh <= 0 || j.r.size() != j.g.size()) {
        std::vector<GlyphRaster>().swap(j.r);
        return;
    }
    int ox = pad - j.ink.x0, oy = pad - j.ink.y0;
    std::vector<uint8_t> a((size_t)lw * lh);
    for (size_t k = 0; k < j.g.size(); k++)
        mv_put(a, lw, lh, j.r[k], j.g[k].ox + j.r[k].xoff + ox, j.g[k].oy + j.r[k].yoff + oy);
    if (!j.pill.empty()) {
        double x0 = j.pill.x0 + ox, x1 = j.pill.x1 + ox, cy = (j.pill.y0 + j.pill.y1) / 2.0 + oy;
        double rad = (j.pill.y1 - j.pill.y0) / 2.0, half = j.line / 2.0;
        for (int y = std::max(0, j.pill.y0 + oy); y < std::min(lh, j.pill.y1 + oy); y++)
            for (int x = std::max(0, j.pill.x0 + ox); x < std::min(lw, j.pill.x1 + ox); x++) {
                double sx = x + 0.5, sy = y + 0.5, qx = std::clamp(sx, x0 + rad, x1 - rad);
                double d = std::hypot(sx - qx, sy - cy) - (rad - half);
                int v = (int)std::lround(std::clamp(half + 0.5 - std::abs(d), 0.0, 1.0) * 255);
                uint8_t& c = a[(size_t)y * lw + x];
                c = (uint8_t)std::max<int>(c, v);
            }
    }
    std::vector<uint8_t> b;
    mv_ring(b, a, lw, lh, j.ring0, j.ring1);
    if (j.cut > 0 && j.cut < lh && (j.low0 != j.ring0 || j.low1 != j.ring1)) {
        std::vector<uint8_t> o;
        mv_ring(o, a, lw, lh, j.low0, j.low1);
        std::copy(o.begin() + (ptrdiff_t)j.cut * lw, o.end(), b.begin() + (ptrdiff_t)j.cut * lw);
    }
    struct Cell {
        std::vector<uint8_t> px;
        int w = 0, h = 0;
    };
    auto half = [](const std::vector<uint8_t>& t, int cw, int ch, int r) {
        Cell c;
        c.w = (cw + kMvCellDiv - 1) / kMvCellDiv;
        c.h = (ch + kMvCellDiv - 1) / kMvCellDiv;
        c.px.assign((size_t)c.w * c.h, 0);
        for (int y = 0; y < c.h; y++)
            for (int x = 0; x < c.w; x++) {
                int sum = 0;
                for (int dy = 0; dy < kMvCellDiv; dy++)
                    for (int dx = 0; dx < kMvCellDiv; dx++) {
                        int u = x * kMvCellDiv + dx, v = y * kMvCellDiv + dy;
                        sum += u < cw && v < ch ? t[(size_t)v * cw + u] : 0;
                    }
                c.px[(size_t)y * c.w + x] = (uint8_t)(sum / (kMvCellDiv * kMvCellDiv));
            }
        if (r > 0)
            mv_blur(c.px, c.w, c.h, std::max(1, r / kMvCellDiv));
        return c;
    };
    std::vector<Cell> cells;
    size_t n = j.cells ? j.ubox.size() : 0, lead = j.cells ? (size_t)kMvLevels - 1 : 0;
    std::vector<std::vector<size_t>> of(n);
    for (size_t k = 0; k < j.g.size() && k < j.unit.size(); k++)
        if ((size_t)j.unit[k] < n)
            of[(size_t)j.unit[k]].push_back(k);
    for (int lv = 1; j.cells && lv < kMvLevels; lv++)
        cells.push_back(half(a, lw, lh, j.rad[lv]));
    for (int lv = 1; lv <= kMvLevels; lv++)
        for (size_t u = 0; u < n; u++) {
            const Rect& ub = j.ubox[u];
            int cw = ub.x1 - ub.x0 + 2 * pad, ch = ub.y1 - ub.y0 + 2 * pad;
            std::vector<uint8_t> t((size_t)cw * ch);
            for (size_t k : of[u])
                mv_put(t, cw, ch, j.r[k], j.g[k].ox + j.r[k].xoff - ub.x0 + pad, j.g[k].oy + j.r[k].yoff - ub.y0 + pad);
            if (lv == kMvLevels) {
                std::vector<uint8_t> o;
                mv_ring(o, t, cw, ch, j.ring0, j.ring1);
                t = std::move(o);
            }
            cells.push_back(half(t, cw, ch, lv < kMvLevels ? j.rad[lv] : 0));
        }
    int cap = std::max(lw, 64), x = 0, y = 2 * lh, row = 0, wide = lw;
    std::vector<Rect> at(cells.size());
    for (size_t k = 0; k < cells.size(); k++) {
        if (x > 0 && x + cells[k].w > cap) {
            x = 0;
            y += row;
            row = 0;
        }
        at[k] = {x, y, x + cells[k].w, y + cells[k].h};
        x += cells[k].w;
        row = std::max(row, cells[k].h);
        wide = std::max(wide, x);
    }
    j.lw = lw;
    j.lh = lh;
    j.w = wide;
    j.h = y + row;
    j.cov.assign((size_t)j.w * j.h, 0);
    auto copy = [&](int x0, int y0, const std::vector<uint8_t>& p, int pw, int ph) {
        for (int yy = 0; yy < ph; yy++)
            for (int xx = 0; xx < pw; xx++)
                j.cov[LiveL::index(j.w, j.h, x0 + xx, y0 + yy)] = p[(size_t)yy * pw + xx];
    };
    copy(0, 0, a, lw, lh);
    copy(0, lh, b, lw, lh);
    for (int lv = 1; lv < kMvLevels; lv++)
        j.cell[lv].assign(n, Rect{});
    j.hcell.assign(n, Rect{});
    for (size_t k = 0; k < cells.size(); k++) {
        copy(at[k].x0, at[k].y0, cells[k].px, cells[k].w, cells[k].h);
        size_t lv = k < lead ? 0 : 1 + (k - lead) / n;
        if (k < lead)
            j.whole[1 + k] = at[k];
        else if (lv < (size_t)kMvLevels)
            j.cell[lv][(k - lead) % n] = at[k];
        else
            j.hcell[(k - lead) % n] = at[k];
    }
    cover_runs_build(j.runs, j.cov.data(), j.w, j.h, j.w);
    std::vector<GlyphRaster>().swap(j.r);
}

Saver::MvPose Saver::mv_now(int64_t now) const
{
    if (mv_turn_at_ >= 0)
        return mv_turn_;
    int64_t pos = mv_pos(now);
    return mv_plan_ && pos >= 0 ? mv_pose(*mv_plan_, mv_takes(mv_plan_), pos) : mv_pose(MvPlan{}, {}, 0);
}

Xform Saver::mv_frame(const MvPose& ps, Frame* f)
{
    double s = ps.scale / 65536.0, sx = ps.sx / 65536.0, sy = ps.sy / 65536.0, ax = ps.ax / 65536.0,
           ay = ps.ay / 65536.0;
    if (ps.roll != 0 && f) {
        double r = -ps.roll / 65536.0 * M_PI / 180, c = std::cos(r) * s, n = std::sin(r) * s;
        const double m[9] = {c, -n, ax - c * sx + n * sy, n, c, ay - n * sx - c * sy, 0, 0, 1};
        return Xform::homography(f->homography(m));
    }
    Xform xf = Xform::at((fx)std::lround((ax - s * sx) * kOne), (fx)std::lround((ay - s * sy) * kOne));
    xf.scale = ps.scale;
    return xf;
}

void Saver::mv_unview(const MvPose& ps, double qx, double qy, double& px, double& py)
{
    double s = std::max(1e-6, ps.scale / 65536.0), r = ps.roll / 65536.0 * M_PI / 180, c = std::cos(r),
           n = std::sin(r), vx = (qx - ps.ax / 65536.0) / s, vy = (qy - ps.ay / 65536.0) / s;
    px = ps.sx / 65536.0 + c * vx - n * vy;
    py = ps.sy / 65536.0 + n * vx + c * vy;
}

void Saver::mv_toview(const MvPose& ps, double px, double py, double& qx, double& qy)
{
    double z = ps.scale / 65536.0, r = ps.roll / 65536.0 * M_PI / 180, c = std::cos(r), n = std::sin(r),
           dx = px - ps.sx / 65536.0, dy = py - ps.sy / 65536.0;
    qx = ps.ax / 65536.0 + z * (c * dx + n * dy);
    qy = ps.ay / 65536.0 + z * (c * dy - n * dx);
}

bool Saver::mv_reach(const std::vector<char>& busy, int h, int mid)
{
    int m = px(tok::saverBottomMargin), bh = kPortraitH / kMvBands;
    if (h > kPortraitH - 2 * m)
        return false;
    for (int b = -1; b < kMvBands; b++) {
        int c = b < 0 ? mid : (2 * b + 1) * kPortraitH / (2 * kMvBands);
        int top = std::clamp(c - h / 2, m, kPortraitH - m - h);
        bool clear = true;
        for (int r = top / bh; clear && r < kMvBands && r * bh < top + h; r++)
            clear = !busy[(size_t)r];
        if (clear)
            return true;
    }
    return false;
}

std::vector<uint32_t> Saver::mv_score(const std::vector<uint32_t>& map)
{
    int n = kMvGrid, m = n / 2;
    if (map.size() != (size_t)n * n)
        return {};
    std::vector<uint32_t> out((size_t)m * m, 0);
    for (int y = 0; y < n; y++)
        for (int x = 0; x < n; x++)
            out[(size_t)(y / 2) * m + x / 2] += map[(size_t)y * n + x];
    return out;
}

std::vector<uint32_t> Saver::mv_view(const std::vector<uint32_t>& map, const MvPose& ps)
{
    int n = kMvGrid, b = kMvBands, g = mv_h();
    if (map.size() != (size_t)n * n)
        return {};
    std::vector<uint32_t> out((size_t)b * b, 0);
    for (int y = 0; y < b * 4; y++)
        for (int x = 0; x < b * 4; x++) {
            double px = 0, py = 0;
            mv_unview(ps, (x + 0.5) * kPortraitW / (b * 4), (y + 0.5) * kPortraitH / (b * 4), px, py);
            if (px < 0 || py < 0 || px >= g || py >= g)
                continue;
            out[(size_t)(y / 4) * b + x / 4] += map[(size_t)(py * n / g) * n + (size_t)(px * n / g)] / 16;
        }
    return out;
}

Saver::MvWalk Saver::mv_walk(const std::vector<uint32_t>& map)
{
    MvWalk w;
    const int g = mv_h(), m = kMvGrid / 2;
    std::vector<uint32_t> sc = mv_score(map);
    if (sc.size() == (size_t)m * m) {
        std::vector<uint32_t> sorted = sc;
        std::nth_element(sorted.begin(), sorted.begin() + (ptrdiff_t)(sorted.size() / 2), sorted.end());
        double median = sorted[sorted.size() / 2];
        std::vector<int> peaks;
        for (int k = 0; k < m * m; k++) {
            int x = k % m, y = k / m;
            bool top = sc[(size_t)k] > 0 && sc[(size_t)k] >= 1.5 * median;
            for (int dy = -1; top && dy <= 1; dy++)
                for (int dx = -1; top && dx <= 1; dx++) {
                    int u = x + dx, v = y + dy;
                    top = u < 0 || v < 0 || u >= m || v >= m || sc[(size_t)(v * m + u)] <= sc[(size_t)k];
                }
            if (top)
                peaks.push_back(k);
        }
        std::stable_sort(peaks.begin(), peaks.end(), [&](int a, int b) { return sc[(size_t)a] > sc[(size_t)b]; });
        for (int k : peaks) {
            bool apart = w.subjects.size() < 4;
            for (const auto& s : w.subjects) {
                int u = s.first * m / g, v = s.second * m / g;
                apart = apart && std::max(std::abs(u - k % m), std::abs(v - k / m)) >= 3;
            }
            if (apart)
                w.subjects.push_back({(k % m * 2 + 1) * g / (2 * m), (k / m * 2 + 1) * g / (2 * m)});
        }
    }
    if (w.subjects.size() == 1)
        w.subjects.push_back({w.subjects[0].first * 2 < g ? g * 5 / 6 : g / 6, g / 2});
    if (w.subjects.size() < 2)
        w.subjects = {{g / 6, g / 2}, {g * 5 / 6, g / 2}};
    w.thirds = {{g / 3, g / 3}, {g * 2 / 3, g * 2 / 3}, {g * 2 / 3, g / 3},
                {g / 3, g * 2 / 3}, {g / 2, g / 3}, {g / 2, g * 2 / 3}};
    const double sw = kPortraitW, sh = kPortraitH, rest = tok::mvZoom / 65536.0, least = std::max(sw, sh) / g,
                 lo = sw / (2 * least), tall = text_px(tok::mvCard) * (1 + 2 * tok::mvPillPadY / 65536.0),
                 high = tall * (1 + tok::mvCardGap / 65536.0) + fx_round(tok::minTextPx),
                 top = std::min(tok::mvCardY / 65536.0 * sh - tall / 2, sh - px(tok::saverBottomMargin) - high);
    int r0 = std::clamp((int)(top * kMvBands / sh), 0, kMvBands - 1),
        r1 = std::clamp((int)((top + high - 1) * kMvBands / sh), r0, kMvBands - 1);
    auto under = [&](double x, double y, double z) {
        double hx = sw / (2 * z), hy = sh / (2 * z);
        MvPose ps;
        ps.scale = (fx)std::lround(z * kOne);
        ps.sx = (fx)std::lround((hx * 2 >= g ? g / 2.0 : std::clamp(x, hx, g - hx)) * kOne);
        ps.sy = (fx)std::lround((hy * 2 >= g ? g / 2.0 : std::clamp(y, hy, g - hy)) * kOne);
        ps.ax = (fx)std::lround(sw / 2 * kOne);
        ps.ay = (fx)std::lround(sh / 2 * kOne);
        std::vector<uint32_t> v = mv_view(map, ps);
        int64_t sum = 0;
        for (int r = r0; !v.empty() && r <= r1; r++)
            for (int c = 0; c < kMvBands; c++)
                sum += v[(size_t)r * kMvBands + c];
        return sum;
    };
    for (const auto& [x, y] : w.thirds)
        w.card.push_back(under(x, y, rest));
    for (const auto& [x, y] : w.subjects)
        w.card.push_back(under(x, y, rest));
    w.centre = under(g / 2.0, g / 2.0, rest);
    w.fill = under(g / 2.0, g / 2.0, least);
    w.ends[0] = under(lo, g / 2.0, least);
    w.ends[1] = under(g - lo, g / 2.0, least);
    return w;
}

Xform Saver::mv_rest() const
{
    fx s = std::max(fx_div(fx_int(kPortraitW), fx_int(mv_w())), fx_div(fx_int(kPortraitH), fx_int(mv_h())));
    Xform xf = Xform::at((fx_int(kPortraitW) - fx_mul(s, fx_int(mv_w()))) / 2,
                         (fx_int(kPortraitH) - fx_mul(s, fx_int(mv_h()))) / 2);
    xf.scale = s;
    return xf;
}

bool Saver::mv_layer(uint16_t id, LayerRef& r) const
{
    if (id == kMvEdge || id == kMvLeak || id == kMvGrain) {
        const MvFx* j = mv_fx_ && mv_fx_->done.load(std::memory_order_acquire) ? mv_fx_.get() : nullptr;
        if (!j)
            return false;
        int w = id == kMvEdge ? j->ew : id == kMvLeak ? j->lw : j->gw;
        int h = id == kMvEdge ? j->eh : id == kMvLeak ? j->lh : j->gh;
        const std::vector<uint8_t>& m = id == kMvEdge ? j->edge : id == kMvLeak ? j->leak : j->grain;
        if (m.size() != (size_t)w * h || m.empty())
            return false;
        r.s = Surface{nullptr, w, w, h};
        r.mask = m.data();
        r.runs = id == kMvEdge ? &j->edge_runs : id == kMvLeak ? &j->leak_runs : &j->grain_runs;
        r.dither = id == kMvEdge || id == kMvLeak;
        r.key = tok::key_layer;
        r.fmt = LayerFmt::Cover;
        r.gen = mv_gen_;
        return true;
    }
    if (id == kMvRule) {
        if (mv_rule_cov_.empty())
            return false;
        r.s = Surface{nullptr, 1, 1, kPortraitH};
        r.mask = mv_rule_cov_.data();
        r.runs = &mv_rule_runs_;
        r.key = tok::key_layer;
        r.fmt = LayerFmt::Cover;
        r.gen = 1;
        return true;
    }
    if ((id >= kMvLine && id < kMvLine + kMvSlots) || id == kMvCard || id == kMvCardOld) {
        const MvSlot& s = id == kMvCard ? mv_card_ : id == kMvCardOld ? mv_card_old_ : mv_slot_[id - kMvLine];
        const std::shared_ptr<MvAtlas>& a = s.use_wide && s.wide ? s.wide : s.job;
        const MvAtlas* j = a && a->done.load(std::memory_order_acquire) ? a.get() : nullptr;
        if (!j || j->cov.empty())
            return false;
        r.s = Surface{nullptr, j->w, j->w, j->h};
        r.mask = j->cov.data();
        r.runs = &j->runs;
        r.key = tok::key_layer;
        r.fmt = LayerFmt::Cover;
        r.gen = s.use_wide && s.wide ? s.gen | 0x80000000u : s.gen;
        return true;
    }
    const Image* g = id == kMvGround || id == kMvShot ? mv_g_.get() : nullptr;
    if (!g || g->w <= 0 || g->h <= 0 || g->mem.size() != (size_t)g->w * g->h)
        return false;
    Pix* px = const_cast<Pix*>(g->mem.data());
    r.s = Surface{px, g->w, g->w, g->h};
    r.key = tok::key_layer;
    r.keyed = LiveF::pack(palette(dark_scheme()).bg) == LiveF::pack(tok::key_layer);
    r.fmt = LayerFmt::Opaque;
    r.gen = mv_gen_;
    r.second = id == kMvShot;
    return true;
}

namespace {

struct MvQuads {
    Frame& f;
    uint16_t& op;
    uint16_t end, layer = 0;
    uint32_t& lost;

    int room() const { return std::min<int>(end - op, Frame::kOps - f.n - kMvTail); }
    void add(Rect src, int x, int y, fx scale, uint32_t rgb, int a)
    {
        if (a <= 0 || src.empty())
            return;
        Op* o = room() > 0 ? f.add(OpKind::Quad, op++) : nullptr;
        if (!o) {
            lost++;
            return;
        }
        o->layer = layer;
        o->src = src;
        o->xf = Xform::at(fx_int(x), fx_int(y));
        o->xf.scale = scale;
        o->rgb = rgb;
        o->a = std::min(a, 256);
    }
};

}

void Saver::mv_line_ops(Frame& f, const MvSlot& s, int64_t pos, int64_t now, int a, uint16_t& op,
                        uint16_t end) const
{
    const MvAtlas* j = s.job && s.job->done.load(std::memory_order_acquire) ? s.job.get() : nullptr;
    if (!j || j->cov.empty() || !s.plan || s.phrase < 0 || (size_t)s.phrase >= s.plan->lines.size() || a <= 0)
        return;
    const MvLine& l = s.plan->lines[(size_t)s.phrase];
    int64_t off = mv_off_in(s.plan, s.phrase, s.lag), e = pos - l.ms - s.lag - s.wait,
            out = s.leave >= 0 ? mv_out() : mv_out_in(s.plan, s.phrase, s.lag);
    int64_t from = (l.pair >= 0 && l.pair < s.phrase ? s.plan->lines[(size_t)l.pair].ms : l.ms) + s.lag;
    if (s.wait > 0 && l.ms + s.lag + s.wait >= off)
        return;
    if (s.leave >= 0) {
        int64_t at = l.ms + s.lag + s.cut_e;
        off = std::min(off, at);
        pos = at + (now - s.leave);
        e = pos - l.ms - s.lag - s.wait;
    }
    if (s.in_at >= 0)
        e = s.in_pos >= 0 ? std::max(e, now - s.in_at) : e + s.lift;
    if (pos < from || pos >= off + out)
        return;
    bool scatter = s.kind == MvKind::Vert, small = s.kind == MvKind::Small, lead = s.kind == MvKind::Lead;
    int64_t step = std::max<int64_t>(1, ms(tok::motion_mvLeadStep));
    int64_t move = scatter ? ms(tok::motion_mvScatterMove) : lead ? 2 * step : ms(tok::motion_saverWordFadeIn),
            in = std::max<int64_t>(1, ms(tok::motion_mvScatterIn)), left = off - l.ms - s.lag - s.wait;
    left = std::max(left, e - std::max<int64_t>(0, pos - off));
    fx q = pos >= off ? ratio(pos - off, out) : 0;
    int la = (256 - fx_mul(256, curve(Curve::EaseIn, q))) * a >> 8;
    int sa = s.pick.halo_a;
    uint32_t ink = s.pick.ink, halo = s.pick.halo;
    int tx = s.x + j->ink.x0 - j->pad, ty = s.y + j->ink.y0 - j->pad;
    MvQuads qd{f, op, end, (uint16_t)(kMvLine + (&s - mv_slot_)), mv_drop_};
    auto strip = [&](const Rect& b, int band) {
        return Rect{b.x0 - j->ink.x0 + j->pad, b.y0 - j->ink.y0 + j->pad + band * j->lh,
                    b.x1 - j->ink.x0 + j->pad, b.y1 - j->ink.y0 + j->pad + band * j->lh};
    };
    bool going = q > 0, still = small && !s.widen;
    const MvAtlas* wj = s.wide && s.wide->done.load(std::memory_order_acquire) ? s.wide.get() : nullptr;
    s.use_wide = small && s.widen && wj && !wj->cov.empty() && (going ? left : e) >= s.settle;
    if (s.use_wide) {
        j = wj;
        still = true;
        tx = s.x + j->ink.x0 - j->pad;
        ty = s.y + j->ink.y0 - j->pad;
    }
    if (small) {
        int64_t fade = std::max<int64_t>(1, ms(tok::motion_mvSmallIn));
        la = (int)(la * std::clamp<int64_t>(e, 0, fade) / fade);
    }
    if (!going && ((!small && e >= s.reveal) || (still && e >= 0))) {
        qd.add({0, j->lh, j->lw, 2 * j->lh}, tx, ty - j->lh, kOne, halo, la * sa >> 8);
        qd.add({0, 0, j->lw, j->lh}, tx, ty, kOne, ink, la);
        return;
    }
    bool settled = going && (!small || still);
    for (const MvGlyph& g : s.g)
        settled = settled && (still || left - g.at >= move);
    if (settled) {
        fx b = fx_mul(fx_int(kMvLevels - 1), q);
        int l0 = fx_floor(b), l1 = std::min(l0 + 1, kMvLevels - 1);
        fx fr = b - fx_int(l0);
        auto whole = [&](int lv, int qa) {
            if (lv <= 0 || j->whole[lv].empty()) {
                qd.add({0, 0, j->lw, j->lh}, tx, ty, kOne, ink, qa);
                return;
            }
            const Rect& c = j->whole[lv];
            qd.add(c, tx - kMvCellDiv * c.x0, ty - kMvCellDiv * c.y0, fx_int(kMvCellDiv), ink, qa);
        };
        qd.add({0, j->lh, j->lw, 2 * j->lh}, tx, ty - j->lh, kOne, halo, la * sa >> 8);
        whole(l0, la - fx_mul(la, fr));
        if (fr > 0)
            whole(l1, fx_mul(la, fr));
        return;
    }
    if (e < 0)
        return;
    fx grow = 0;
    if (small && s.widen) {
        double t = (double)e / (double)std::max<int64_t>(1, ms(tok::motion_mvWiden));
        grow = (fx)std::lround(tok::mvWiden * (1 - std::exp(-t)));
    }
    int cx = (j->ink.x0 + j->ink.x1) / 2;
    auto shift = [&](const MvGlyph& g) { return small ? fx_round(fx_mul(fx_int(g.mid - cx), grow)) : 0; };
    auto done = [&](size_t k) { return !small && (going ? left : e) - s.g[k].at >= move; };
    auto head = [&](size_t k) { return !s.grouped || k == 0 || j->unit[k] != j->unit[k - 1]; };
    auto live = [&](size_t k) {
        return head(k) && !done(k) && (going || small || (e >= s.g[k].at && e - s.g[k].at < move));
    };
    auto pop = [&](const MvGlyph& g, int64_t t) {
        return t < 0 ? 0 : lead && s.lead > 0 && g.run == 0 && !g.sub && t < step ? kHalf : kOne;
    };
    int moving = 0, runs = 0;
    for (size_t k = 0; k < s.g.size(); k++) {
        moving += live(k);
        runs += done(k) && (k == 0 || !done(k - 1) || s.g[k - 1].run != s.g[k].run);
    }
    int cost = !going && (scatter || small || lead) ? 2 : 3, room = qd.room();
    int per = going ? 3 : 2, mode = room >= cost * moving + per * runs ? 3 : room >= 2 * moving + per * runs ? 2 : 1;
    mv_drop_ += mode < 3 && moving > 0;
    if (small && !going && room < 2 * moving) {
        mv_drop_++;
        if (!mv_whole_said_) {
            mv_whole_said_ = true;
            fprintf(stderr, "funeos: mv: %d ops for %d moving glyphs, a line drawn whole with no glyph motion\n", room,
                    moving);
        }
        qd.add({0, j->lh, j->lw, 2 * j->lh}, tx, ty - j->lh, kOne, halo, la * sa >> 8);
        qd.add({0, 0, j->lw, j->lh}, tx, ty, kOne, ink, la);
        return;
    }
    if (moving > 0 && mode < mv_cut_said_) {
        mv_cut_said_ = mode;
        fprintf(stderr, "funeos: mv: %d ops for %d moving glyphs, %s dropped\n", room, moving,
                mode == 1 ? "glyph halos and blur crossfades" : "glyph halos");
    }
    std::vector<Rect>& spans = mv_spans_;
    spans.clear();
    for (size_t k = 0; k < s.g.size();) {
        if (!done(k)) {
            k++;
            continue;
        }
        Rect u = s.g[k].box;
        size_t b = k + 1;
        for (; b < s.g.size() && s.g[b].run == s.g[k].run && done(b); b++)
            u = u.unite(s.g[b].box);
        spans.push_back(u);
        k = b;
    }
    auto grown = [&](const Rect& u, int reach) {
        Rect r{u.x0 - reach, u.y0 - reach, u.x1 + reach, u.y1 + reach};
        for (const Rect& o : spans) {
            if (o.x1 <= u.x0)
                r.x0 = std::max(r.x0, (o.x1 + u.x0) / 2);
            if (o.x0 >= u.x1)
                r.x1 = std::min(r.x1, (u.x1 + o.x0) / 2);
            if (o.y1 <= u.y0 && o.x1 > u.x0 && o.x0 < u.x1)
                r.y0 = std::max(r.y0, (o.y1 + u.y0) / 2);
            if (o.y0 >= u.y1 && o.x1 > u.x0 && o.x0 < u.x1)
                r.y1 = std::min(r.y1, (u.y1 + o.y0) / 2);
        }
        return r;
    };
    fx walk = fx_mul(fx_int(kMvLevels - 1), q);
    int w0 = fx_floor(walk), w1 = std::min(w0 + 1, kMvLevels - 1);
    fx wf = walk - fx_int(w0);
    auto part = [&](const Rect& u, int lv, int qa) {
        if (lv <= 0 || j->whole[lv].empty()) {
            qd.add(strip(u, 0), tx, ty, kOne, ink, qa);
            return;
        }
        const Rect& c = j->whole[lv];
        Rect g = grown(u, j->pad);
        int x0 = (g.x0 - j->ink.x0 + j->pad) / kMvCellDiv, y0 = (g.y0 - j->ink.y0 + j->pad) / kMvCellDiv,
            x1 = (g.x1 - j->ink.x0 + j->pad + kMvCellDiv - 1) / kMvCellDiv,
            y1 = (g.y1 - j->ink.y0 + j->pad + kMvCellDiv - 1) / kMvCellDiv;
        qd.add({c.x0 + x0, c.y0 + y0, std::min(c.x1, c.x0 + x1), std::min(c.y1, c.y0 + y1)}, tx - kMvCellDiv * c.x0,
               ty - kMvCellDiv * c.y0, fx_int(kMvCellDiv), ink, qa);
    };
    for (int pass = 0; pass < 2; pass++) {
        uint32_t rgb = pass ? ink : halo;
        for (const Rect& u : spans)
            if (!pass)
                qd.add(strip(grown(u, std::min(j->pad, 2 * j->shade)), 1), tx, ty - j->lh, kOne, rgb, la * sa >> 8);
            else if (!going)
                qd.add(strip(u, 0), tx, ty, kOne, rgb, la);
            else {
                part(u, w0, la - fx_mul(la, wf));
                if (wf > 0)
                    part(u, w1, fx_mul(la, wf));
            }
        if (!pass && mode < 3)
            continue;
        for (size_t k = 0; k < s.g.size(); k++) {
            const MvGlyph& g = s.g[k];
            if (!live(k))
                continue;
            int64_t t = e - g.at, t0 = (going ? left : e) - g.at;
            int dx = shift(g), u = (size_t)k < j->unit.size() ? j->unit[k] : (int)k;
            const Rect& box = (size_t)u < j->ubox.size() ? j->ubox[(size_t)u] : g.box;
            if (!going && (scatter || small || lead)) {
                int span = scatter ? fx_round(fx_mul(tok::mvScatter, fx_int(g.px))) : 0;
                fx rest = scatter ? kOne - curve(Curve::EaseOut, ratio(t, move)) : 0;
                int ga = scatter ? (int)(la * std::clamp<int64_t>(t, 0, in) / in) : lead ? fx_mul(la, pop(g, t)) : la;
                int ox = dx + g.sx * fx_round(fx_mul(fx_int(span), rest));
                int oy = g.sy * fx_round(fx_mul(fx_int(span), rest));
                if (pass) {
                    qd.add(strip(box, 0), tx + ox, ty + oy, kOne, rgb, ga);
                } else if ((size_t)u < j->hcell.size()) {
                    const Rect& c = j->hcell[(size_t)u];
                    int sx = s.x + box.x0 - j->pad + ox, sy = s.y + box.y0 - j->pad + oy;
                    qd.add(c, sx - kMvCellDiv * c.x0, sy - kMvCellDiv * c.y0, fx_int(kMvCellDiv), rgb, ga * sa >> 8);
                }
                continue;
            }
            fx at0 = ratio(t0, move), pk = going ? fx_mul(at0, kOne - q) : at0, ease = curve(Curve::EaseOut, at0);
            int ox = dx, oy = 0;
            if (scatter || small || lead) {
                pk = kOne - q;
                ease = scatter ? (fx)(kOne * std::clamp<int64_t>(t0, 0, in) / in) : small ? kOne : pop(g, t0);
                int span = scatter ? fx_round(fx_mul(tok::mvScatter, fx_int(g.px))) : 0;
                fx rest = scatter ? kOne - curve(Curve::EaseOut, at0) : 0;
                ox += g.sx * fx_round(fx_mul(fx_int(span), rest));
                oy = g.sy * fx_round(fx_mul(fx_int(span), rest));
            }
            int ga = fx_mul(la, ease);
            fx b = fx_mul(fx_int(kMvLevels - 1), kOne - pk);
            int l0 = mode == 1 ? fx_round(b) : fx_floor(b), l1 = std::min(l0 + 1, kMvLevels - 1);
            fx fr = mode == 1 ? 0 : b - fx_int(l0);
            auto level = [&](int lv, int qa) {
                if (lv <= 0 || (size_t)u >= j->cell[lv].size()) {
                    qd.add(strip(box, 0), tx + ox, ty + oy, kOne, rgb, qa);
                    return;
                }
                const Rect& c = j->cell[lv][(size_t)u];
                int sx = s.x + box.x0 - j->pad + ox, sy = s.y + box.y0 - j->pad + oy;
                qd.add(c, sx - kMvCellDiv * c.x0, sy - kMvCellDiv * c.y0, fx_int(kMvCellDiv), rgb, qa);
            };
            if (!pass) {
                level(kMvLevels - 1, ga * sa >> 8);
                continue;
            }
            level(l0, ga - fx_mul(ga, fr));
            if (fr > 0)
                level(l1, fx_mul(ga, fr));
        }
    }
}

void Saver::mv_card_ops(Frame& f, int64_t pos, int64_t now, int a, uint16_t& op, uint16_t end) const
{
    MvQuads qd{f, op, end, kMvCard, mv_drop_};
    auto draw = [&](const MvSlot& c, int ca) {
        qd.layer = &c == &mv_card_old_ ? kMvCardOld : kMvCard;
        const MvAtlas* j = c.job && c.job->done.load(std::memory_order_acquire) ? c.job.get() : nullptr;
        if (!j || j->cov.empty() || ca <= 0)
            return;
        const MvPick &up = c.pick, &low = c.lower;
        bool two = up.ink != low.ink || up.halo != low.halo || up.halo_a != low.halo_a;
        int tx = c.x + j->ink.x0 - j->pad, ty = c.y + j->ink.y0 - j->pad;
        int cut = two ? std::clamp(j->cut, 0, j->lh) : j->lh;
        qd.add({0, j->lh, j->lw, j->lh + cut}, tx, ty - j->lh, kOne, up.halo, ca * up.halo_a >> 8);
        qd.add({0, 0, j->lw, cut}, tx, ty, kOne, up.ink, ca);
        qd.add({0, j->lh + cut, j->lw, 2 * j->lh}, tx, ty - j->lh, kOne, low.halo, ca * low.halo_a >> 8);
        qd.add({0, cut, j->lw, j->lh}, tx, ty, kOne, low.ink, ca);
    };
    int in = mv_card_fade(now);
    if (mv_card_at_ >= 0)
        draw(mv_card_old_, a * std::min(mv_card_was_, 256 - in) >> 8);
    draw(mv_card_, a * std::min(mv_card_a(pos), in) >> 8);
}

int Saver::mv_card_fade(int64_t now) const
{
    if (mv_card_at_ < 0)
        return 256;
    return mv_card_ready_at_ < 0 ? 0
                                 : alpha256(ratio(now - std::max(mv_card_at_, mv_card_ready_at_),
                                                  std::max<int64_t>(1, ms(tok::motion_mvCardFade))));
}

void Saver::mv_fx_build(MvFx& j)
{
    j.edge.assign((size_t)j.ew * j.eh, 0);
    for (int y = 0; y < j.eh; y++)
        for (int x = 0; x < j.ew; x++)
            j.edge[LiveL::index(j.ew, j.eh, x, y)] = (uint8_t)std::lround(mv_edge(x + 0.5, y + 0.5, j.ew, j.eh) * 255);
    j.leak.assign((size_t)j.lw * j.lh, 0);
    for (int y = 0; y < j.lh; y++)
        for (int x = 0; x < j.lw; x++) {
            double dx = (x + 0.5) / j.lw * 2 - 1, dy = (y + 0.5) / j.lh * 2 - 1, r = std::sqrt(dx * dx + dy * dy);
            j.leak[LiveL::index(j.lw, j.lh, x, y)] = (uint8_t)std::lround(r < 1 ? (1 - r) * (1 - r) * 255 : 0);
        }
    std::mt19937 rng(0x6d76u);
    uint32_t every = (uint32_t)std::max(1, tok::mvGrainEvery >> kFxBits),
             lo = (uint32_t)std::min(255, alpha256(tok::mvGrainLo));
    j.grain.assign((size_t)j.gw * j.gh, 0);
    for (int y = 0; y < j.gh; y++)
        for (int x = 0; x < j.gw; x++)
            if (rng() % every == 0)
                j.grain[LiveL::index(j.gw, j.gh, x, y)] = (uint8_t)(lo + rng() % (256 - lo));
    cover_runs_build(j.edge_runs, j.edge.data(), j.ew, j.eh, j.ew);
    cover_runs_build(j.leak_runs, j.leak.data(), j.lw, j.lh, j.lw);
    cover_runs_build(j.grain_runs, j.grain.data(), j.gw, j.gh, j.gw);
}

void Saver::mv_fx_ops(Frame& f, int64_t pos, int a, uint16_t& op, uint16_t end) const
{
    const MvFx* j = mv_fx_ && mv_fx_->done.load(std::memory_order_acquire) ? mv_fx_.get() : nullptr;
    if (!j || a <= 0)
        return;
    MvQuads qd{f, op, end, kMvLeak, mv_drop_};
    int64_t period = std::max<int64_t>(1, ms(tok::motion_mvLeak));
    fx deg = (fx)(pos % period * 360 * kOne / period);
    int lx = fx_round(fx_mul(tok::mvLeakX, fx_int(kPortraitW))) +
             fx_round(fx_mul(fx_mul(tok::mvLeakSwing, fx_int(kPortraitW)), sin_deg(deg))) - j->lw * kMvFxDiv / 2;
    qd.add({0, 0, j->lw, j->lh}, lx, -fx_floor(fx_mul(tok::mvLeakY, fx_int(j->lh * kMvFxDiv))), fx_int(kMvFxDiv),
           kMvInk, alpha256(tok::mvLeakA) * a >> 8);
    int bx = (fx_round(fx_mul(tok::mvVignetteX, fx_int(kPortraitW))) + kMvFxDiv - 1) / kMvFxDiv,
        by = (fx_round(fx_mul(tok::mvVignetteY, fx_int(kPortraitH))) + kMvFxDiv - 1) / kMvFxDiv;
    qd.layer = kMvEdge;
    for (Rect r : {Rect{0, 0, j->ew, by}, Rect{0, j->eh - by, j->ew, j->eh}, Rect{0, by, bx, j->eh - by},
                   Rect{j->ew - bx, by, j->ew, j->eh - by}})
        qd.add(r, 0, 0, fx_int(kMvFxDiv), kMvShade, a);
    int band = j->gh / 2, ga = alpha256(tok::mvGrainA) * a >> 8;
    uint32_t step = (uint32_t)(pos / std::max<int64_t>(1, ms(tok::motion_mvGrainStep)));
    int o1 = (int)(step * 7919u % (uint32_t)(band + 1)), o2 = (int)((step * 104729u + 31u) % (uint32_t)(band + 1));
    qd.layer = kMvGrain;
    qd.add({0, o1, j->gw, o1 + band}, 0, -o1 * kMvGrainDiv, fx_int(kMvGrainDiv), kMvInk, ga);
    qd.add({0, o2, j->gw, o2 + band}, 0, kPortraitH - (band + o2) * kMvGrainDiv, fx_int(kMvGrainDiv), kMvInk, ga);
}

bool Saver::mv_card_up(int64_t now, int64_t pos) const
{
    return mv_plan_ && pos >= 0 &&
           mv_open(*mv_plan_, pos, mv_walk_.landed, mv_card_in(now), mv_card_on(now)) >= alpha256(tok::mvFlash) &&
           pos < std::max<int64_t>(ms(tok::motion_mvOpen), mv_walk_.landed);
}

void Saver::mv_mix_step(int64_t now, int a)
{
    bool was_mixing = mv_mixing_;
    mv_mixing_ = mv_froze_ = false;
    mv_last_mix_ = -1;
    mv_last_k_ = 256;
    mv_last_e_ = MvExpo{};
    mv_shown_lead_ = 0;
    int64_t pos = mv_pos(now);
    if (!mv_g_ || mv_card_up(now, pos)) {
        if constexpr (board::kMvSmooth)
            mv_drew_gen_ = 0;
        return;
    }
    mv_last_e_ = mv_expo_at(now, a);
    mv_last_k_ = mv_calm(now) * a >> 8;
    int64_t pivot = -1, next = -1, until = -1,
            lead = mv_old_lead_ + (mv_halt_at_ >= 0 && was_mixing
                                       ? std::max<int64_t>(0, now - std::max(mv_halt_at_, mv_old_open_))
                                       : 0);
    int mix = mv_plan_ && mv_turn_at_ < 0 ? mv_shot_mix(*mv_plan_, pos + lead, pivot, &next, &until) : -1;
    bool carry = false;
    if (lead > 0 && mv_turn_at_ < 0 && pivot != mv_old_pivot_) {
        carry = mix >= 0 && mv_old_pivot_ >= 0 && pivot > mv_old_pivot_ && pivot < mv_old_end_;
        mv_old_closed_ = mv_old_pivot_;
        mix = carry ? mix : -1;
    }
    if (mv_turn_at_ >= 0 && mv_turn_mix_ >= 0) {
        int64_t fade = std::max<int64_t>(1, ms(tok::motion_backdropFade));
        mix = mv_turn_mix_ + (int)((256 - mv_turn_mix_) * std::clamp<int64_t>(now - mv_turn_at_, 0, fade) / fade);
        pivot = mv_old_pivot_;
    }
    if (mix >= 0 && mv_turn_at_ < 0 && mv_plan_ &&
        (pivot != mv_old_pivot_ || mv_walk_.landed != mv_old_landed_ || mv_plan_gen_ != mv_old_gen_ ||
         mv_seeks_ != mv_old_seeks_)) {
        int64_t period = (kFrameNs + 999999) / 1000000,
                reach = std::clamp<int64_t>(std::max(mv_drew_gap_, now - mv_drew_at_), period, 3 * period);
        bool drew = board::kMvSmooth && pivot != mv_old_pivot_ && lead == 0 && mv_walk_.landed == mv_old_landed_ &&
                    mv_plan_gen_ == mv_old_gen_ && mv_seeks_ == mv_old_seeks_ && mv_drew_gen_ == mv_gen_ &&
                    mv_drew_pos_ < pivot && pivot - mv_drew_pos_ <= reach;
        if (mv_plan_gen_ != mv_old_gen_ || mv_seeks_ != mv_old_seeks_)
            mv_old_closed_ = -1;
        mv_old_pivot_ = pivot;
        mv_old_open_ = now;
        mv_old_lead_ = carry ? lead : 0;
        mv_old_landed_ = mv_walk_.landed;
        mv_old_seeks_ = mv_seeks_;
        mv_old_gen_ = mv_plan_gen_;
        mv_old_ok_ = mv_ground_a(now) >= 256;
        mv_old_pose_ = drew ? mv_drew_pose_ : mv_pose(*mv_plan_, mv_takes(mv_plan_), pivot - 1);
        mv_next_at_ = -1;
    }
    if (mix >= 0 && mv_turn_at_ < 0 && (!mv_old_ok_ || pivot == mv_old_closed_))
        mix = -1;
    if (mix >= 0 && mv_turn_at_ < 0)
        mv_old_end_ = until;
    bool froze = mix > 0 && next >= 0 && mv_turn_at_ < 0 && mv_plan_;
    if (froze && next != mv_next_at_) {
        mv_next_at_ = next;
        mv_next_pose_ = mv_pose(*mv_plan_, mv_takes(mv_plan_), next - 1);
    }
    if (mix < 0)
        mv_old_lead_ = 0;
    mv_mixing_ = mix >= 0;
    mv_froze_ = froze;
    mv_last_mix_ = mix;
    mv_shown_lead_ = mix >= 0 && mv_turn_at_ < 0 ? lead : 0;
    if constexpr (board::kMvSmooth) {
        uint32_t gen = mv_turn_at_ < 0 && mv_plan_ && pos >= 0 ? mv_gen_ : 0;
        mv_drew_gap_ = gen && gen == mv_drew_gen_ ? now - mv_drew_at_ : 0;
        mv_drew_pose_ = mv_now(now);
        mv_drew_pos_ = pos;
        mv_drew_at_ = now;
        mv_drew_gen_ = gen;
    }
}

uint16_t Saver::mv_ground_ops(Frame& f, int64_t now, uint16_t op, uint16_t end, int a) const
{
    Scope scope(Fit::Kept, "saver");
    if (op >= end)
        return op;
    int64_t pos = mv_pos(now);
    bool card = mv_card_up(now, pos);
    Op* o = f.add(mv_g_ && !card ? OpKind::Quad : OpKind::Fill, op++);
    if (!o)
        return op;
    o->rgb = palette(dark_scheme()).bg;
    if (!mv_g_ || card) {
        o->src = kScreen;
        return op;
    }
    MvPose ps = mv_now(now);
    o->layer = kMvGround;
    o->src = {0, 0, mv_g_->w, mv_g_->h};
    o->xf = mv_frame(ps, &f);
    o->a = mv_ground_a(now);
    o->blend = Blend::Copy;
    if constexpr (board::kMvSmooth)
        o->sample = Sample::Linear;
    o->part = true;
    MvExpo e = mv_expo_at(now, a);
    o->gain = e.gain;
    o->lift = e.lift;
    int mix = mv_last_mix_;
    Op* q = mix > 0 ? f.add(OpKind::Quad, op++) : nullptr;
    if (mix > 0 && !q)
        mix = -1;
    if (q) {
        int on = mix * o->a >> 8;
        q->layer = kMvShot;
        q->src = o->src;
        q->xf = mv_froze_ ? mv_frame(mv_next_pose_, &f) : o->xf;
        q->rgb = palette(dark_scheme()).bg;
        q->a = on;
        if constexpr (board::kMvSmooth)
            q->sample = Sample::Linear;
        if (o->a < 256)
            o->a = o->a * (256 - mix) / std::max(1, 256 - on);
        q->gain = e.gain;
        q->lift = e.lift;
    }
    if (mix >= 0)
        o->xf = mv_frame(mv_old_pose_, &f);
    return op;
}

uint16_t Saver::mv_open_ops(Frame& f, int64_t now, uint16_t op, uint16_t end) const
{
    int card = mv_plan_ ? mv_open(*mv_plan_, mv_pos(now), mv_walk_.landed, mv_card_in(now), mv_card_on(now)) : 0;
    if (card <= 0 || op >= end)
        return op;
    if (Op* o = f.add(OpKind::Fill, op++)) {
        o->src = kScreen;
        o->rgb = kMvInk;
        o->a = card;
    }
    return op;
}

namespace {

struct MvExpoKey {
    int32_t at, gain, lift;
};
const MvExpoKey kExpoE[] = {
    {tok::motion_mvExpoE1, tok::mvExpoE1G, tok::mvExpoE1L},
    {tok::motion_mvExpoE2, tok::mvExpoE2G, tok::mvExpoE2L},
    {tok::motion_mvExpoE3, tok::mvExpoE3G, tok::mvExpoE3L},
    {tok::motion_mvExpoE4, tok::mvExpoE4G, tok::mvExpoE4L},
    {tok::motion_mvExpoE5, tok::mvExpoE5G, tok::mvExpoE5L},
    {tok::motion_mvExpoE6, tok::mvExpoE6G, tok::mvExpoE6L},
    {tok::motion_mvExpoE7, tok::mvExpoE7G, tok::mvExpoE7L},
    {tok::motion_mvExpoE8, tok::mvExpoE8G, tok::mvExpoE8L},
    {tok::motion_mvExpoE9, tok::mvExpoE9G, tok::mvExpoE9L},
};
const MvExpoKey kExpoS[] = {
    {tok::motion_mvExpoS1, tok::mvExpoS1G, tok::mvExpoS1L},
    {tok::motion_mvExpoS2, tok::mvExpoS2G, tok::mvExpoS2L},
    {tok::motion_mvExpoS3, tok::mvExpoS3G, tok::mvExpoS3L},
    {tok::motion_mvExpoS4, tok::mvExpoS4G, tok::mvExpoS4L},
    {tok::motion_mvExpoS5, tok::mvExpoS5G, tok::mvExpoS5L},
    {tok::motion_mvExpoS6, tok::mvExpoS6G, tok::mvExpoS6L},
    {tok::motion_mvExpoS7, tok::mvExpoS7G, tok::mvExpoS7L},
    {tok::motion_mvExpoS8, tok::mvExpoS8G, tok::mvExpoS8L},
    {tok::motion_mvExpoS9, tok::mvExpoS9G, tok::mvExpoS9L},
    {tok::motion_mvExpoS10, tok::mvExpoS10G, tok::mvExpoS10L},
};
const MvExpoKey kExpoC[] = {
    {tok::motion_mvExpoC1, tok::mvExpoC1G, tok::mvExpoC1L},
    {tok::motion_mvExpoC2, tok::mvExpoC2G, tok::mvExpoC2L},
    {tok::motion_mvExpoC3, tok::mvExpoC3G, tok::mvExpoC3L},
    {tok::motion_mvExpoC4, tok::mvExpoC4G, tok::mvExpoC4L},
    {tok::motion_mvExpoC5, tok::mvExpoC5G, tok::mvExpoC5L},
    {tok::motion_mvExpoC6, tok::mvExpoC6G, tok::mvExpoC6L},
    {tok::motion_mvExpoC7, tok::mvExpoC7G, tok::mvExpoC7L},
    {tok::motion_mvExpoC8, tok::mvExpoC8G, tok::mvExpoC8L},
    {tok::motion_mvExpoC9, tok::mvExpoC9G, tok::mvExpoC9L},
};
const MvExpoKey kExpoG[] = {
    {tok::motion_mvExpoG1, tok::mvExpoG1G, tok::mvExpoG1L},
    {tok::motion_mvExpoG2, tok::mvExpoG2G, tok::mvExpoG2L},
    {tok::motion_mvExpoG3, tok::mvExpoG3G, tok::mvExpoG3L},
    {tok::motion_mvExpoG4, tok::mvExpoG4G, tok::mvExpoG4L},
    {tok::motion_mvExpoG5, tok::mvExpoG5G, tok::mvExpoG5L},
    {tok::motion_mvExpoG6, tok::mvExpoG6G, tok::mvExpoG6L},
    {tok::motion_mvExpoG7, tok::mvExpoG7G, tok::mvExpoG7L},
};
struct MvExpoKind {
    const MvExpoKey* k;
    size_t n;
};
const MvExpoKind kExpo[] = {{kExpoE, std::size(kExpoE)}, {kExpoS, std::size(kExpoS)}, {kExpoC, std::size(kExpoC)},
                        {kExpoG, std::size(kExpoG)}};

int64_t mv_expo_lead(const MvExpoKind& d) { return 2 * (int64_t)ms(d.k[0].at) - ms(d.k[1].at); }

template <class F> void mv_expo_events(const Saver::MvPlan& p, int64_t from, int64_t to, F visit)
{
    int64_t up = ms(tok::motion_mvFlashUp), hold = ms(tok::motion_mvFlashHold), cut = ms(tok::motion_mvCut),
            swap = std::max<int64_t>(1, cut / 3) + (cut - cut / 2), before = 0, after = 0;
    for (const MvExpoKind& d : kExpo) {
        before = std::max<int64_t>(before, -mv_expo_lead(d));
        after = std::max<int64_t>(after, ms(d.k[d.n - 1].at));
    }
    auto it = std::lower_bound(p.lines.begin(), p.lines.end(), from - after,
                               [](const Saver::MvLine& l, int64_t x) { return l.ms < x; });
    for (; it != p.lines.end() && it->ms - std::max(hold, swap) <= to + before; ++it) {
        if (it->entry && it->ms >= up + hold)
            visit(kExpo[0], it->ms - hold);
        if (it->cut) {
            bool end = false;
            for (const Saver::MvSpan& g : p.gaps)
                end = end || (g.b == it->ms && g.b < p.end);
            visit(kExpo[end ? 3 : 2], it->ms - swap);
        }
    }
    for (const Saver::MvSpan& g : p.gaps)
        if (g.a > 0 && g.a + up >= from - after && g.a + up <= to + before)
            visit(kExpo[1], g.a + up);
}

}

std::vector<std::pair<char, int64_t>> Saver::mv_events(const MvPlan& p)
{
    std::vector<std::pair<char, int64_t>> v;
    mv_expo_events(p, -kNever, kNever, [&](const MvExpoKind& d, int64_t at) { v.push_back({"ESCG"[&d - kExpo], at}); });
    std::stable_sort(v.begin(), v.end(), [](const auto& x, const auto& y) { return x.second < y.second; });
    return v;
}

Saver::MvExpo Saver::mv_expo(const MvPlan& p, int64_t pos, int calm)
{
    auto gain = [](const MvExpoKey& k) { return (int)std::lround(k.gain / 256.0); };
    auto lift = [](const MvExpoKey& k) { return fx_round(k.lift); };
    int dg = 0, dl = 0, glo = 256, ghi = 256, llo = 0, lhi = 0;
    for (const MvExpoKind& d : kExpo)
        for (size_t i = 0; i < d.n; i++) {
            glo = std::min(glo, gain(d.k[i]));
            ghi = std::max(ghi, gain(d.k[i]));
            llo = std::min(llo, lift(d.k[i]));
            lhi = std::max(lhi, lift(d.k[i]));
        }
    mv_expo_events(p, pos, pos, [&](const MvExpoKind& d, int64_t at) {
        int64_t t = pos - at, x0 = mv_expo_lead(d);
        if (t < x0 || t >= ms(d.k[d.n - 1].at))
            return;
        int g0 = 256, l0 = 0;
        size_t i = 0;
        for (; i < d.n && ms(d.k[i].at) <= t; i++) {
            x0 = ms(d.k[i].at);
            g0 = gain(d.k[i]);
            l0 = lift(d.k[i]);
        }
        MvExpo x;
        if (i < d.n) {
            int64_t x1 = ms(d.k[i].at), span = std::max<int64_t>(1, x1 - x0);
            x.gain = g0 + (int)((gain(d.k[i]) - g0) * (t - x0) / span);
            x.lift = l0 + (int)((lift(d.k[i]) - l0) * (t - x0) / span);
        }
        dg += x.gain - 256;
        dl += x.lift;
    });
    MvExpo e;
    e.gain = std::clamp(256 + dg, glo, ghi);
    e.lift = std::clamp(dl, llo, lhi);
    e.gain = 256 + (e.gain - 256) * calm / 256;
    e.lift = e.lift * calm / 256;
    return e;
}

int Saver::mv_shot_mix(const MvPlan& p, int64_t pos, int64_t& pivot, int64_t* next, int64_t* until)
{
    int64_t mix = std::max<int64_t>(1, ms(tok::motion_mvShotMix)), end = INT64_MIN;
    std::pair<int64_t, int64_t> w[8];
    size_t n = 0;
    mv_expo_events(p, pos, pos, [&](const MvExpoKind& d, int64_t at) {
        int64_t from = at + (&d == &kExpo[0]   ? ms(tok::motion_mvShotInE)
                             : &d == &kExpo[1] ? ms(tok::motion_mvShotInS)
                                               : 0);
        if (at > pos)
            return;
        if (n < std::size(w)) {
            w[n++] = {at, from};
            return;
        }
        auto* old = std::min_element(w, w + n);
        if (at > old->first)
            *old = {at, from};
    });
    std::sort(w, w + n);
    for (size_t i = 0; i < n; i++) {
        if (i > 0 && w[i].first == w[i - 1].first)
            continue;
        int64_t from = std::max(w[i].second, end);
        end = from + mix;
        if (pos < end) {
            size_t k = i + 1;
            while (k < n && w[k].first == w[i].first)
                k++;
            pivot = w[i].first;
            if (next)
                *next = k < n ? w[k].first : -1;
            if (until)
                *until = end;
            return (int)(std::clamp<int64_t>(pos - from, 0, mix) * 256 / mix);
        }
    }
    return -1;
}

void Saver::mv_expo_peaks(const MvPlan& p, int64_t from, int64_t to, std::vector<int64_t>& out)
{
    mv_expo_events(p, from, to, [&](const MvExpoKind& d, int64_t at) {
        size_t hi = 0, lo = 0;
        for (size_t i = 1; i < d.n; i++) {
            hi = d.k[i].lift > d.k[hi].lift ? i : hi;
            lo = d.k[i].lift < d.k[lo].lift ? i : lo;
        }
        for (size_t i : {hi, lo}) {
            int64_t x = at + ms(d.k[i].at);
            if (x > from && x < to && (i == hi || d.k[i].lift < 0))
                out.push_back(x);
        }
    });
}

Saver::MvExpo Saver::mv_expo_at(int64_t now, int a) const
{
    int64_t pos = mv_pos(now), half = std::max<int64_t>(1, ms(tok::motion_backdropFade) / 2);
    int k = mv_calm(now) * a >> 8;
    if (mv_turn_at_ >= 0) {
        int d = (int)std::clamp<int64_t>(256 - (now - mv_turn_at_) * 256 / half, 0, 256) *
                (mv_turn_k_ > 0 ? std::min(256, k * 256 / mv_turn_k_) : 0) >> 8;
        return {256 + (mv_turn_e_.gain - 256) * d / 256, mv_turn_e_.lift * d / 256};
    }
    if (!mv_plan_ || pos < 0)
        return {};
    return mv_expo(*mv_plan_, pos, k);
}

int Saver::mv_open(const MvPlan& p, int64_t pos, int64_t landed, int in, int on)
{
    int64_t up = std::max<int64_t>(1, ms(tok::motion_mvFlashUp)), hold = ms(tok::motion_mvFlashHold),
            down = std::max<int64_t>(1, ms(tok::motion_mvFlashDown));
    if (p.first < 0 || p.lines[(size_t)p.first].ms < up + hold || pos < 0)
        return 0;
    const MvLine& l = p.lines[(size_t)p.first];
    int64_t peak = alpha256(tok::mvFlash), lead = l.cut ? l.ms - std::max<int64_t>(1, ms(tok::motion_mvCut) / 3) : l.ms,
            lift = std::min<int64_t>(std::max<int64_t>(ms(tok::motion_mvOpen), landed < 0 ? lead : landed), lead);
    bool drop = l.cut && lift == lead;
    int64_t a = pos < lift ? peak : !drop && pos < lift + down ? peak - peak * (pos - lift) / down : 0;
    return (int)(std::min(a, peak * on / 256) * in / 256);
}

void Saver::mv_rule_ops(Frame& f, int64_t pos, int a, uint16_t& op, uint16_t end) const
{
    const MvRules* on = nullptr;
    for (const MvRules& r : mv_rules_)
        if (r.plan == mv_plan_ && r.picked && r.on && r.from <= pos && pos < mv_rule_end(r) &&
            (!on || r.from > on->from))
            on = &r;
    if (!on || a <= 0 || mv_rule_cov_.empty())
        return;
    MvQuads qd{f, op, end, kMvRule, mv_drop_};
    for (const Rect& r : on->rule) {
        int y0 = std::max(0, r.y0), y1 = std::min(kPortraitH, r.y1);
        for (int x = r.x0; x < r.x1 && y0 < y1; x++)
            qd.add({0, 0, 1, y1 - y0}, x, y0, kOne, on->pick.ink, a);
    }
}

void Saver::mv_ops(Frame& f, int64_t now, int a, uint16_t op, uint16_t end) const
{
    Scope scope(Fit::Kept, "saver");
    int64_t pos = mv_pos(now);
    if (pos < 0)
        return;
    mv_fx_ops(f, pos, a, op, end);
    const MvSlot* order[kMvSlots] = {&mv_slot_[0], &mv_slot_[1], &mv_slot_[2]};
    auto old = [this](const MvSlot* x) { return x->leave >= 0 || x->plan != mv_plan_; };
    std::sort(order, order + kMvSlots, [&](const MvSlot* x, const MvSlot* y) {
        return old(x) != old(y) ? old(x) : x->phrase < y->phrase;
    });
    for (const MvSlot* s : order)
        mv_line_ops(f, *s, pos, now, a, op, end);
    mv_rule_ops(f, pos, a, op, end);
    int on = mv_card_on(now),
        flash = mv_plan_ ? mv_open(*mv_plan_, pos, mv_walk_.landed, mv_card_in(now), on) * a >> 8 : 0;
    bool card = mv_plan_ && mv_open(*mv_plan_, pos, mv_walk_.landed, 256, on) > 0;
    auto white = [&] {
        if (flash > 0 && op < end && f.n < Frame::kOps - kMvTail)
            if (Op* o = f.add(OpKind::Fill, op++)) {
                o->src = kScreen;
                o->rgb = kMvInk;
                o->a = flash;
            }
    };
    if (!card)
        white();
    mv_card_ops(f, pos, now, a, op, end);
    if (card)
        white();
}

void Saver::mv_rest_ops(Frame& f, int64_t now, int64_t t0, uint16_t op) const
{
    Op* o = f.add(mv_g_ ? OpKind::Quad : OpKind::Fill, op);
    if (!o)
        return;
    o->rgb = palette(dark_scheme()).bg;
    if (!mv_g_) {
        o->src = kScreen;
        return;
    }
    int64_t d = ms(tok::motion_npWake);
    fx k = d > 0 ? curve(Curve::EaseOut, (fx)(std::clamp<int64_t>(now - t0, 0, d) * kOne / d)) : kOne;
    MvPose ps = mv_now(t0);
    Xform to = mv_rest();
    double q = k / 65536.0, s = ps.scale / 65536.0, r = -ps.roll / 65536.0 * M_PI / 180, c = std::cos(r) * s,
           n = std::sin(r) * s, sx = ps.sx / 65536.0, sy = ps.sy / 65536.0, x = ps.ax / 65536.0 - c * sx + n * sy,
           y = ps.ay / 65536.0 - n * sx - c * sy;
    c += (to.scale / 65536.0 - c) * q;
    n -= n * q;
    MvPose at;
    at.scale = (fx)std::lround(std::hypot(c, n) * kOne);
    at.roll = (fx)std::lround(-std::atan2(n, c) * 180 / M_PI * kOne);
    at.ax = (fx)std::lround((x + (to.x / 65536.0 - x) * q) * kOne);
    at.ay = (fx)std::lround((y + (to.y / 65536.0 - y) * q) * kOne);
    o->layer = kMvGround;
    o->src = {0, 0, mv_g_->w, mv_g_->h};
    o->xf = mv_frame(at, &f);
    o->a = mv_ground_a(now);
    o->blend = Blend::Copy;
    if constexpr (board::kMvSmooth)
        o->sample = Sample::Linear;
    o->part = true;
}

}
