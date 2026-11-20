#include "saver.h"

#include <algorithm>
#include <cmath>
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
    shown_at_ = now;
    hide_at_ = -1;
    fade_.run(now, fade_.at(now), kOne, ms(tok::motion_saverFade), Curve::Linear);
    rng_.seed(seed_);
    stepped_ = false;
    leg_ = GLeg::None;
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
    if (!fonts_.worker() || visible(at))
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
    for (Held& h : window_)
        h.mark = h.asked = h.took = 0;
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
    if (!ground_ && !whole_ && !frame_ && !spare_ && window_.empty() && lanes_.empty())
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
    if (by_frame_ || by_whole_ || spare_ || lay_n_ > 0 || !visible(now) || src_.expired())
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
    if (!visible(now) || hiding())
        return;
    if (key_until_ >= 0 && now >= key_until_)
        key_until_ = -1;
    if (cut_due_ >= 0 && now >= cut_due_)
        cut(std::exchange(cut_due_, -1));
    if (start_at_ >= 0) {
        if (hold_at_ >= 0 && !ilude_ && (now >= ask_from_ + kAskHoldMs || now >= next_at())) {
            ilude_ = true;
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
    if (start_at_ < 0 && cut_due_ < 0)
        while (now >= scene_end() + ms(tok::motion_saverWhoosh)) {
            int64_t at = scene_end() + ms(tok::motion_saverWhoosh) + gap_;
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
        lanes_.clear();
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
        lanes_.clear();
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
    if (cut_due_ >= 0)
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
    ilude_ = false;
    start_at_ = ask_from_ = now;
    ready_at_ = light_at_ = hold_at_ = -1;
    black_ = uniform(rng_, tok::motion_saverNpBlackMin, tok::motion_saverNpBlackMax);
    after_change_ = true;
    lanes_.clear();
    take_strings();
    drop_window();
    drop_ground();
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
            gc.fill(band, tok::color_bg);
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
    gc.fill(kScreen, tok::color_bg);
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
    return fine_of(l, now) != l.drawn_f || (l.drawn.x != kNoPen && alpha(l, now) != l.drawn_a) ||
           (!l.time.empty() && lane_in(l, now) && !time_text().empty() && time_text() != l.time);
}

uint64_t Saver::held_key(uint16_t face, uint32_t gid, int px, int angle, int code)
{
    return (uint64_t)face << 48 | (uint64_t)(gid & 0xFFFFFF) << 24 | (uint64_t)(px & 0xFFFF) << 8 |
           (uint64_t)(angle > 0 ? 1 : angle < 0 ? 2 : 0) << 4 | (uint64_t)(code & 15);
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
    return h->ready ? &h->r : nullptr;
}

void Saver::fetch(Held& h, bool again)
{
    if (h.ready || (!again && h.took == mark_))
        return;
    h.took = mark_;
    h.ready = fonts_.take_direct(h.face, h.px, (int)h.gid, h.r, h.angle, h.phase);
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
        l.job.reset();
        l.skip = true;
        return;
    }
    if (tile && tile_of(l) && l.job->art)
        l.job->art.reset();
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
    const Image* a = art_ ? art_() : nullptr;
    if (!a || a->w <= 0 || a->h <= 0)
        return false;
    int w = px(l.spec->size), h = l.spec->tall ? px(l.spec->tall) : w;
    int angle = turned(l.spec->angle) ? l.spec->angle : 0;
    uint32_t n = (uint32_t)w * (uint32_t)(angle ? w : h) * (angle ? 2 : 1);
    if (!fonts_.ahead_take(Fonts::kAheadTile, n))
        return true;
    std::shared_ptr<TileJob> j = std::make_shared<TileJob>();
    j->art = std::make_shared<const Image>(*a);
    j->w = w;
    j->h = h;
    j->angle = angle;
    j->dir = l.dir;
    l.job = j;
    tile_sync_ += !fonts_.worker();
    fonts_.post_ahead(
        [j] {
            for (int k = 0; k < kPhases; k++) {
                if (j.use_count() == 1) {
                    tile_drops_++;
                    return false;
                }
                tile_into(*j->art, j->w, j->h, j->angle, j->tile[k], j->cover[k],
                          (fx)(wrap(k * j->dir.x, kPhases) * kOne / kPhases),
                          (fx)(wrap(k * j->dir.y, kPhases) * kOne / kPhases), !j->angle);
            }
            j->done.store(true, std::memory_order_release);
            return true;
        },
        n);
    if (j->done.load(std::memory_order_acquire))
        j->art.reset();
    return true;
}

const Image* Saver::tile_image(int i, int phase, const uint8_t** cov) const
{
    const TileJob* j = has(i) && phase >= 0 && phase < kPhases ? tile_of(lanes_[(size_t)i]) : nullptr;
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
            n += l->job->tile[k].mem.size() * sizeof(Pix) + l->job->cover[k].size();
    else if (l->job->art)
        n += l->job->art->mem.size() * sizeof(Pix);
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
        if (!l.skip && now >= l.out && now < l.out + ms(tok::motion_saverWhoosh))
            return;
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
    for (const Held& h : window_)
        mem_region(out, "saver.window", h.r.cov);
    for (const Lane& l : lanes_)
        if (l.job && tile_of(l))
            for (int k = 0; k < kPhases; k++) {
                mem_region(out, "saver.tiles", l.job->tile[k].mem);
                mem_region(out, "saver.tiles", l.job->cover[k]);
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
    if (changed(now))
        return true;
    if (!pan)
        return false;
    for (const Lane& l : lanes_)
        if (moved(l, now))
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
    c.fill(r, scene || g ? tok::color_bg : tok::color_black);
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
            c.blit_cov(img, cov, p.x + (l.spec->angle > 0 ? h : 0) - base.w / 2,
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

}
