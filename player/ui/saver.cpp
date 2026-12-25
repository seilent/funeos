#include "saver.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <list>
#include <numeric>
#include <optional>
#include <tuple>
#include <utility>

#include "../core/fiber.h"
#include "../core/log.h"
#include "../core/prof.h"
#include "../lib/util.h"
#include "luma.h"
#include "nfdbase.h"
#include "nowplaying.h"
#include "roles.h"
#include "size.h"

namespace fd {

namespace {

constexpr int64_t kR = 46341;
constexpr int64_t kRoot2 = 92682;
constexpr int64_t kNever = INT64_MAX / 4;

int to64(fx u) { return (to_px(u) + 512) >> 10; }
constexpr int ms(fx t) { return t >> kFxBits; }
int rnd(int64_t v) { return (int)((v + 32768) >> 16); }

using S = Saver::Src;
constexpr Weight kSemi = Weight::SemiLight, kReg = Weight::Regular, kBold = Weight::Bold;

Saver::Spec named(Saver::Spec s, const char* id)
{
    s.id = id;
    return s;
}

fx full_size(const Saver::Spec& sp) { return sp.full ? sp.full->size : sp.size; }

Saver::Spec stepped(Saver::Spec s, fx high)
{
    s.high = high;
    return s;
}

constexpr fx kMarkedSize = (fx)(0.82 * kOne), kStackedMarks = (fx)(0.95 * kOne);

bool step_down(std::vector<Saver::Spec>& s)
{
    static std::vector<Saver::Spec> low;
    low.reserve(s.size());
    for (Saver::Spec& sp : s)
        if (sp.high >= 0) {
            low.push_back(sp);
            low.back().size = fx_mul(sp.size, kMarkedSize);
            low.back().full = &sp;
            sp.low = &low.back();
        }
    return true;
}

#define FD_LANE(sc, id, ang, s1, s2, w1, w2, size, rep, look)                                                       \
    named(Saver::Spec{Saver::sc, ang, S::s1, S::s2, w1, w2, size, tok::motion_saver##id##Speed,                     \
                      tok::motion_saver##id##In, tok::saver##id##Across, tok::motion_saver##id##Whoosh, rep,        \
                      Saver::Look::look},                                                                           \
          #id)

#define FD_LANX(sc, id, ang, s1, s2, w1, w2, size, rep, look, ...)                                                  \
    named(Saver::Spec{Saver::sc, ang, S::s1, S::s2, w1, w2, size, tok::motion_saver##id##Speed,                     \
                      tok::motion_saver##id##In, tok::saver##id##Across, tok::motion_saver##id##Whoosh, rep,        \
                      Saver::Look::look, __VA_ARGS__},                                                              \
          #id)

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

Saver::Pt pen_dir(const Saver::Spec& sp)
{
    int s = sp.speed >= 0 ? 1 : -1;
    return sp.angle == 0    ? Saver::Pt{s, 0}
           : sp.angle == 90 ? Saver::Pt{0, -s}
           : sp.angle > 0   ? Saver::Pt{s, s}
                            : Saver::Pt{s, -s};
}

int64_t step_len(int angle) { return turned(angle) ? kRoot2 : kOne; }

int along64(int angle, int u, int v)
{
    if (!turned(angle))
        return u * 64;
    int sy = angle > 0 ? 1 : -1, ex = rnd((int64_t)(u - sy * v) * kR), ey = rnd((int64_t)(sy * u + v) * kR);
    return (int)(((int64_t)(ex + sy * ey) * kR * 64 + kHalf) >> kFxBits);
}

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

enum Kind { kP1, kP2, kP3, kP3Tile, kTime };
enum Chain { kChainHold, kChainWhoosh, kChainOther, kChainGap, kChainMove, kChainWalk, kChainSmall };

int pair_kind(int x, int z, bool tile)
{
    if (x == z)
        return tile ? kP3Tile : kP3;
    if ((x == 90) != (z == 90))
        return kP1;
    return turned(x) && x == -z ? kP2 : -1;
}

bool blank_cp(uint32_t c) { return c == ' ' || c == '\t' || c == 0x3000; }

bool comb_cp(uint32_t c)
{
    return mark_cp(c) && c != 0x200D && c != 0x3099 && c != 0x309A && !(c >= 0x20DD && c <= 0x20E4) &&
           !(c >= 0xFE00 && c <= 0xFE0F) && !(c >= 0xE0100 && c <= 0xE01EF);
}

bool greek_cap(uint32_t c)
{
    return (c >= 0x391 && c <= 0x3A9) || c == 0x386 || (c >= 0x388 && c <= 0x38F) ||
           (c >= 0x1F08 && c <= 0x1FFC && (c & 0xF) >= 8 && !(c >= 0x1F70 && c <= 0x1F7F));
}

bool left_cp(uint32_t c) { return c == 0x300 || c == 0x301 || c == 0x313 || c == 0x314 || c == 0x342; }

uint32_t nfd_base(uint32_t c)
{
    auto r = std::lower_bound(std::begin(kNfdBase), std::end(kNfdBase), c,
                              [](const auto& a, uint32_t x) { return a[0] < x; });
    return r != std::end(kNfdBase) && (*r)[0] == c ? (*r)[1] : c;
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

int mv_script(uint32_t c)
{
    if (cjk_cp(c))
        return 2;
    if (!letter_cp(c) || (c >= '0' && c <= '9'))
        return 0;
    return c < 0x250 || (c >= 0x370 && c < 0x530) || (c >= 0x1E00 && c < 0x2000) ? 1 : 3;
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

uint32_t cluster_end(std::string_view s, uint32_t b)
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
    auto wide = [&](size_t i) { return v.compare(i, 3, "\xE3\x80\x80") == 0; };
    size_t a = 0, b = v.size();
    while (a < b && ((unsigned char)v[a] <= ' ' || wide(a)))
        a += (unsigned char)v[a] <= ' ' ? 1 : 3;
    while (b > a && ((unsigned char)v[b - 1] <= ' ' || (b - a >= 3 && wide(b - 3))))
        b -= (unsigned char)v[b - 1] <= ' ' ? 1 : 3;
    return v.substr(a, b - a);
}

bool lead_head(std::string_view t, bool word, std::string_view& h, std::string_view& r)
{
    h = {};
    r = t;
    uint32_t from = UINT32_MAX;
    for (const char *p = t.data(), *e = p + t.size(), *c = p; c < e;) {
        uint32_t b = (uint32_t)(c - p), cp = utf8_next(c, e);
        if (!letter_cp(cp) || (!word && ((cp >= 0x2190 && cp <= 0x2BFF) || (cp >= 0x1F000 && cp <= 0x1FAFF)))) {
            bool mark = word && (opens(cp) || cp == '"' || cp == '\'' || cp == 0xAB || cp == 0xA1 || cp == 0xBF);
            from = mark ? std::min(from, b) : UINT32_MAX;
            continue;
        }
        uint32_t head = std::min(from, b);
        bool wide = cjk_cp(cp) && (word || !(cp >= 0xFF10 && cp <= 0xFF5A));
        size_t end = wide ? cluster_end(t, b) : word ? t.find(' ', b) : std::string_view::npos;
        if (end != std::string_view::npos) {
            h = t.substr(head, end - head);
            r = stripped(t.substr(end));
        }
        break;
    }
    return !h.empty();
}

std::string_view mv_trim(std::string_view v)
{
    const char *p = v.data(), *e = p + v.size(), *a = e, *z = e;
    for (const char* c = p; c < e;) {
        const char* b = c;
        if (!blank_cp(utf8_next(c, e))) {
            a = std::min(a, b);
            z = c;
        }
    }
    return v.substr((size_t)(a - p), (size_t)(z - a));
}

bool stop_cp(uint32_t c)
{
    return c == ',' || c == '.' || c == ';' || c == ':' || c == '?' || c == '!' || c == '"' || c == '\'' ||
           c == 0xAB || c == 0xBB || (c >= 0x2018 && c <= 0x201F) || c == 0x2026;
}

bool pause_cp(uint32_t c)
{
    return c == ',' || c == ';' || c == ':' || c == '.' || c == '?' || c == '!' || c == 0x2026;
}

uint32_t pause_ink(std::string_view s, uint32_t b, uint32_t c, uint32_t ink)
{
    if (blank_cp(c) || (stop_cp(c) && !pause_cp(c)))
        return ink;
    if (c != '.')
        return c;
    constexpr std::string_view titles[] = {"Mr", "Mrs", "Ms", "Dr", "St", "Jr", "Sr", "Mt"};
    auto az = [](char x) { return (x >= 'a' && x <= 'z') || (x >= 'A' && x <= 'Z'); };
    uint32_t k = b;
    while (k > 0 && b - k < 3 && az(s[k - 1]))
        k--;
    bool title = (k == 0 || !az(s[k - 1])) &&
                 std::find(std::begin(titles), std::end(titles), s.substr(k, b - k)) != std::end(titles);
    return title ? 0 : c;
}

bool mv_latin(std::string_view s)
{
    bool on = true;
    for (const char *c = s.data(), *e = c + s.size(); c < e && on;) {
        uint32_t v = utf8_next(c, e);
        on = mv_script(v) < 2 || (v >= 0x2000 && v <= 0x2BFF) || (v >= 0x1F000 && v <= 0x1FAFF);
    }
    return on;
}

bool mv_cjk(std::string_view s)
{
    for (const char *c = s.data(), *e = c + s.size(); c < e;)
        if (cjk_cp(utf8_next(c, e)))
            return true;
    return false;
}

bool cjk_stop(uint32_t c)
{
    return c == 0x3001 || c == 0x3002 || (c >= 0x300C && c <= 0x300F) || c == 0xFF01 || c == 0xFF0C || c == 0xFF0E ||
           c == 0xFF1A || c == 0xFF1B || c == 0xFF1F;
}

bool small_cp(uint32_t c)
{
    return c == ',' || c == '.' || c == ';' || c == ':' || c == '"' || c == '\'' || (c >= 0x2018 && c <= 0x201F) ||
           c == 0x3001 || c == 0x3002 || c == 0xFF0C || c == 0xFF0E || c == 0x30FB;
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

Dir base_dir(std::string_view s)
{
    Dir d = Dir::Auto;
    bidi_first_strong(s, d);
    return d;
}

bool rtl(std::string_view s) { return base_dir(s) == Dir::Rtl; }

bool mv_bidi(std::string_view s) { return rtl(s) || (!mv_cjk(s) && bidi_first_rtl(s)); }

bool mv_levels(std::string_view line, Dir d)
{
    return line.size() <= kBidiParaMax && (d == Dir::Rtl || bidi_first_rtl(line));
}

GlyphRun mv_span(Fonts& f, const TextStyle& st, const TextLayout& l, uint32_t b, uint32_t e)
{
    GlyphRun r = f.run(st, l, b, e);
    for (GlyphRun::G& q : r.g)
        q.byte -= b;
    return r;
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
constexpr int kMvCellDiv = 2, kMvFxDiv = 4, kMvGrainDiv = 2, kMvUnits = 10, kMvPathSteps = 16;
constexpr int64_t kMvPathMs = 100, kMvWideNs = 2000000;
constexpr int kMvLegibleA = alpha256(tok::mvLegibleA);

bool mv_backed(const MvLayout& lay)
{
    MvBoxKind k = lay.box.kind;
    return k == MvBoxKind::Bar || k == MvBoxKind::Under || k == MvBoxKind::Pill || k == MvBoxKind::Disc ||
           k == MvBoxKind::Beads || k == MvBoxKind::Cell;
}

constexpr int32_t kMvPairMs = 10;
constexpr fx kMvApart = mv_fr(0.1), kMvLap = mv_fr(0.15);
constexpr int kMvRubyRun = 16, kMvFewInks = 24;

MvLayout mv_entry(const MvLook& k, const MvLayout& ly, bool bare)
{
    if (!bare || ly.bare < 0)
        return ly;
    const MvLayout& b = k.layouts[ly.bare];
    MvLayout e = ly;
    e.reveal = b.reveal;
    e.stagger_ms = b.stagger_ms;
    e.in_ms = b.in_ms;
    e.move_ms = b.move_ms;
    e.fade = b.fade;
    e.box_fade = b.box_fade;
    return e;
}

int64_t mv_entry_ms(const MvLayout& ly, Saver::MvKind kind)
{
    return ms(kind == Saver::MvKind::Small && !ly.offset_em && !ly.fade && !ly.n_keys ? ly.in_ms : ly.move_ms);
}

int64_t mv_moved(const MvLook& k, const MvLayout& own, const Saver::MvLine& l)
{
    const MvLayout& ly = l.bare && own.bare >= 0 ? k.layouts[own.bare] : own;
    return (ly.reveal ? (int64_t)std::max(0, l.units - 1) * std::max<int64_t>(1, ms(ly.stagger_ms)) : l.last) +
           ms(ly.move_ms);
}

constexpr fx kMvBaseH = fx_int(240);
constexpr fx kMvF = fx_div(tok::canvasH, kMvBaseH);

constexpr fx mv_cap(fx p)
{
    if constexpr (kMvCapped)
        return (fx)((int64_t)p * kMvTextSide / kMvSide);
    else
        return p;
}

constexpr int mv_fit(int p)
{
    if constexpr (kMvCapped)
        return (int)((int64_t)p * kMvTextSide / kMvSide);
    else
        return p;
}

constexpr int kMvFitW = mv_fit(kPortraitW), kMvFitH = mv_fit(kPortraitH);

Rect mv_fit_rect(const Rect& r)
{
    if constexpr (kMvCapped) {
        int dx = (mv_fit(r.x0 + r.x1) - r.x0 - r.x1) / 2, dy = (mv_fit(r.y0 + r.y1) - r.y0 - r.y1) / 2;
        return {r.x0 + dx, r.y0 + dy, r.x1 + dx, r.y1 + dy};
    } else
        return r;
}

int mv_dim(fx u) { return fx_round(mv_cap(to_px(u))); }

int mv_track64(fx u) { return (mv_cap(to_px(u)) + 512) >> 10; }

int mv_px(fx size, fx g)
{
    fx p = mv_cap(to_px(fx_mul(size, g))), lo = mv_cap(fx_mul(tok::minTextPx, g));
    return fx_round(p < lo ? lo : p);
}

int mv_floor(fx g) { return fx_round(mv_cap(fx_mul(tok::minTextPx, g))); }

fx mv_least(const MvLayout& lay, bool latin)
{
    return std::max(latin && lay.latin_min ? lay.latin_min : lay.min_size, tok::mvSub);
}

int mv_roof(const MvLook& look, Saver::MvKind kind, bool latin, bool capped, bool banded, int rows, int rmax, int tall,
            int band, int room)
{
    band = look.engine || kind == Saver::MvKind::Big ? band : room;
    if (!latin)
        return capped ? (rows <= rmax ? band : -1) : banded ? band : room;
    return (!capped || rows <= rmax) && tall <= band ? band : -1;
}

int mv_rows_cap(const MvLook& look, const MvLayout& ly) { return look.engine ? ly.lines : tok::mvBigRows >> kFxBits; }

int mv_disc(double rx, double ry, int em, const MvBox& b)
{
    return std::max(fx_round(fx_mul(b.w, fx_int(em))),
                    (int)std::lround(2 * std::hypot(rx, ry)) + 2 * fx_round(fx_mul(b.lead, fx_int(em))));
}

int mv_mid_gap(const MvLayout& lay)
{
    return lay.part_mid ? fx_round(fx_mul(kMvApart, fx_int(mv_px(lay.size, kOne)))) : 0;
}

int mv_mid_at(const MvLayout& lay, const MvPart& q, int h)
{
    auto mul = [](fx v) { return fx_round(fx_mul(v, fx_int(kPortraitH))); };
    int ay = mul(q.ay), edge = mul(q.stop), gap = mv_mid_gap(lay), mid = mul(lay.part_mid) - gap / 2;
    if (!q.stop || !lay.part_mid)
        return ay;
    return q.anchor / 3 == kMvTop ? std::max(std::min(ay, mid - h), edge)
                                  : std::min(std::max(ay, mid + gap + h), edge);
}

bool mv_duo(const MvLayout& ly) { return ly.box.kind == MvBoxKind::Disc && ly.parts == 2 && !ly.stack; }

fx mv_pop_peak(const MvLayout& ly)
{
    fx z = ly.n_pops ? kOne : std::max(ly.pop, mv_fr(1.1) - ly.pop / 10);
    for (uint8_t k = 0; k < ly.n_pops; k++)
        z = std::max(z, ly.pops[k].z);
    return z;
}

void mv_badge_band(double& top, double& high, fx g, int sh, int sm)
{
    double tall = mv_px(tok::mvCard, g) * (1 + 2 * tok::mvPillPadY / 65536.0);
    high = tall * (1 + tok::mvCardGap / 65536.0) + mv_floor(g);
    top = std::min(tok::mvCardY / 65536.0 * sh - tall / 2, sh - sm - high);
}

bool mv_west(std::string_view s);

std::vector<Saver::MvPhrase> mv_phrases(std::string_view t, const GlyphRun& run)
{
    std::vector<Saver::MvPhrase> out;
    if (!mv_west(t))
        return out;
    auto x = [&](uint32_t b) {
        const GlyphRun::G* at = nullptr;
        for (const GlyphRun::G& q : run.g)
            if (q.byte >= b && (!at || q.byte < at->byte))
                at = &q;
        return at ? at->x64 : run.width64;
    };
    std::string_view s = stripped(t);
    uint32_t b = (uint32_t)(s.data() - t.data()), end = b + (uint32_t)s.size();
    auto put = [&](uint32_t e) { out.push_back(Saver::MvPhrase{b, e, x(b), x(e)}); };
    for (uint32_t k = b; k + 1 < end; k++) {
        if (t[k] != ',' && t[k] != ';')
            continue;
        uint32_t e = k + 1;
        for (const char *q = t.data() + e, *z = t.data() + end; q < z;) {
            uint32_t v = utf8_next(q, z);
            if (!stop_cp(v) || pause_cp(v))
                break;
            e = (uint32_t)(q - t.data());
        }
        if (e < end && (t[e] == ' ' || t[e] == '\t')) {
            put(e);
            for (b = e; b < end && (t[b] == ' ' || t[b] == '\t');)
                b++;
        }
    }
    put(end);
    if (out.size() < 2)
        out.clear();
    return out;
}

int mv_tail(const std::vector<Saver::MvLine>& lines, int i)
{
    while ((size_t)i + 1 < lines.size() && lines[(size_t)i + 1].piece)
        i++;
    return i;
}

int mv_head(const std::vector<Saver::MvLine>& lines, int i)
{
    while (i > 0 && (size_t)i < lines.size() && lines[(size_t)i].piece)
        i--;
    return i;
}

int ruby_px(int p, fx g) { return std::max((int)std::lround(Saver::kMvRuby * p), mv_floor(g)); }

int ruby_band(int p, fx g) { return ruby_off(p, ruby_px(p, g)) + (ruby_px(p, g) + 1) / 2 - p / 2; }

struct RubySyl {
    uint32_t b0 = 0, b1 = 0, m0 = 0, m1 = 0;
    int64_t ms = 0;
    bool joins = false, whole = false;
};

std::vector<RubySyl> ruby_syls(const Saver::MvText& m, const Saver::MvText& r)
{
    std::vector<RubySyl> out;
    uint32_t rn = (uint32_t)r.text.size(), mn = (uint32_t)m.text.size();
    auto same = [&](uint32_t b0, uint32_t b1, uint32_t m0, uint32_t m1) {
        std::string_view a = stripped(r.text.substr(b0, b1 - b0)), b = stripped(m.text.substr(m0, m1 - m0));
        auto low = [](char c) { return c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c; };
        return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [&](char x, char z) {
                   return low(x) == low(z);
               });
    };
    if (!rn || same(0, rn, 0, mn))
        return out;
    if (!r.n) {
        out.push_back({0, rn, 0, mn, 0, false, true});
        return out;
    }
    for (size_t i = 0; i < r.n; i++) {
        const LrcWord& a = r.words[i];
        RubySyl y;
        y.b0 = std::min<uint32_t>(a.byte, rn);
        y.b1 = std::max(y.b0, i + 1 < r.n ? std::min<uint32_t>(r.words[i + 1].byte, rn) : rn);
        y.ms = a.ms;
        y.joins = a.joins;
        int c0 = -1, c1 = -1;
        for (size_t c = 0; c < m.n; c++) {
            const LrcWord& b = m.words[c];
            bool point = a.end == a.ms || b.end == b.ms;
            if ((a.ms >= b.ms - kMvPairMs && a.ms < b.end) || (b.ms >= a.ms - kMvPairMs && b.ms < a.end) ||
                (point && a.ms >= b.ms - kMvPairMs && b.ms >= a.ms - kMvPairMs)) {
                c0 = c0 < 0 ? (int)c : c0;
                c1 = (int)c;
            }
        }
        if (c0 >= 0) {
            y.m0 = std::min<uint32_t>(m.words[(size_t)c0].byte, mn);
            y.m1 = std::max(y.m0, (size_t)c1 + 1 < m.n ? std::min<uint32_t>(m.words[(size_t)c1 + 1].byte, mn) : mn);
            if (same(y.b0, y.b1, y.m0, y.m1))
                continue;
        }
        out.push_back(y);
    }
    return out;
}

fx ratio(int64_t t, int64_t d) { return d > 0 ? (fx)(std::clamp<int64_t>(t, 0, d) * kOne / d) : kOne; }

fx mv_ring(const MvLayout& ly, int64_t t)
{
    int i = 0;
    while (i + 1 < ly.n_pops && ly.pops[i + 1].ms <= t)
        i++;
    const MvPop &k0 = ly.pops[i], &k1 = ly.pops[std::min(i + 1, ly.n_pops - 1)];
    return k0.z + fx_mul(k1.z - k0.z, curve((Curve)k1.curve, ratio(t - k0.ms, k1.ms - k0.ms)));
}

int64_t mv_fall_ms(const MvLayout& ly)
{
    return (int64_t)ms(ly.out_ms) * ly.pops[1].ms / ly.pops[ly.n_pops - 1].ms;
}

double mv_pull_level(const MvEvent& e, int64_t from, int64_t to, int64_t pos)
{
    if (!e.a && !e.b) {
        double t = (double)(pos - from) / (double)std::max<int64_t>(1, to - from);
        return 1 - (1 - std::exp(-3 * t)) / (1 - std::exp(-3.0));
    }
    fx w = curve((Curve)e.curve, ratio(pos - from, to - from));
    return (e.a + fx_mul(e.b - e.a, w)) / 65536.0;
}

std::string mv_norm(std::string_view v, bool fold = false)
{
    std::string o;
    bool space = false;
    std::string_view t = stripped(v);
    for (const char *p = t.data(), *e = p + t.size(); p < e;) {
        const char* b = p;
        uint32_t c = utf8_next(p, e);
        if (c <= ' ') {
            space = true;
            continue;
        }
        bool quote = fold && (c == 0x2018 || c == 0x2019);
        if (fold && c != '\'' && !quote &&
            ((c >= 0x21 && c <= 0x2F) || (c >= 0x3A && c <= 0x40) || (c >= 0x5B && c <= 0x60) ||
             (c >= 0x7B && c <= 0x7E) || c == 0xA1 || c == 0xAB || c == 0xBB || c == 0xBF ||
             (c >= 0x2010 && c <= 0x2027)))
            continue;
        if (space && !o.empty())
            o += ' ';
        space = false;
        if (quote)
            o += '\'';
        else if (c >= 'A' && c <= 'Z')
            o += (char)(c - 'A' + 'a');
        else
            o.append(b, (size_t)(p - b));
    }
    return o;
}

bool latin_cp(uint32_t c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= 0xC0 && c <= 0x24F && c != 0xD7 && c != 0xF7);
}

bool mv_small(uint32_t c)
{
    return sticks(c) && ((c >= 0x3041 && c <= 0x3096) || (c >= 0x30A1 && c <= 0x30FA) || (c >= 0x31F0 && c <= 0x31FF) ||
                         (c >= 0xFF67 && c <= 0xFF6F));
}

bool mv_mark(uint32_t c)
{
    return (sticks(c) && !mv_small(c)) || c == '~' || c == 0x2015 || c == 0x2605 || c == 0x2606 || c == 0x2661 ||
           c == 0x2665 || (c >= 0x2669 && c <= 0x266C) || c == 0x2764;
}

bool mv_shut(uint32_t c)
{
    return sticks(c) && (cjk_stop(c) || (c >= 0x3009 && c <= 0x301B) || c == 0xFF09 || c == 0xFF3D || c == 0xFF5D ||
                         (c >= 0xFF60 && c <= 0xFF64));
}

bool mv_spaced(std::string_view s)
{
    bool on = true, letters = false;
    for (const char *c = s.data(), *e = c + s.size(); c < e && on;) {
        uint32_t v = utf8_next(c, e);
        letters = letters || mv_script(v) == 1 || (v >= '0' && v <= '9');
        on = mv_script(v) < 2 || mv_mark(v) || opens(v) || (v >= 0x2000 && v <= 0x2BFF) ||
             (v >= 0x1F000 && v <= 0x1FAFF);
    }
    return on && letters;
}

bool mv_west(std::string_view s) { return mv_latin(s) || mv_spaced(s); }

uint32_t mv_quote(uint32_t c, uint32_t prev, const char* p, const char* e, bool& open)
{
    if (c != '"')
        return c;
    bool start = !prev || blank_cp(prev), more = std::find(p, e, '"') != e;
    if (p >= e || blank_cp(utf8_next(p, e)) || (open && !start)) {
        open = false;
        return 0x201D;
    }
    if (!start && !opens(prev) && !mv_mark(prev) && !cjk_cp(prev))
        return c;
    open = start || more;
    return open ? 0x201C : 0x201D;
}

bool mv_quoted(std::string_view s, uint32_t to)
{
    bool open = false;
    uint32_t prev = 0;
    for (const char *p = s.data(), *e = p + s.size(); p < s.data() + to;) {
        uint32_t c = utf8_next(p, e);
        if (!mark_cp(c))
            prev = mv_quote(c, prev, p, e, open);
    }
    return open;
}

bool mv_tied(uint32_t prev, uint32_t c)
{
    if (blank_cp(prev))
        return false;
    if (opens(prev))
        return true;
    if (mv_small(c) && c != 0x30F5 && c != 0x30F6)
        return cjk_cp(prev) && !mv_shut(prev);
    return sticks(c) || mv_mark(c);
}

bool mv_long(uint32_t c)
{
    if (c == 0xFF01 || c == 0xFF1F)
        return true;
    return mv_mark(c) && !mv_shut(c) && c != ')' && c != ']' && c != '}' && c != ',' && c != '.' && c != ';' &&
           c != ':' && c != 0x2019 && c != 0x201D && c != 0x301E && c != 0x301F;
}

bool mv_digit(uint32_t c) { return c >= '0' && c <= '9'; }

bool mv_word(uint32_t c) { return mv_script(c) == 1 || mv_digit(c) || c == '\'' || c == 0x2019; }

bool mv_inside(uint32_t prev, uint32_t c) { return mv_word(prev) && mv_word(c); }

bool mv_small_ka(uint32_t c) { return c == 0x30F5 || c == 0x30F6; }

bool mv_ka(uint32_t c) { return c == 0x304B || c == 0x30AB; }

bool mv_han(uint32_t c) { return c >= 0x3400 && c <= 0x9FFF; }

bool mv_counted(uint32_t back, uint32_t prev, uint32_t c)
{
    return (mv_digit(prev) && (mv_han(c) || mv_ka(c) || c == 0x3064)) || (mv_small_ka(prev) && mv_han(c)) ||
           (mv_digit(back) && mv_ka(prev) && c == 0x6708);
}

int mv_inks(std::string_view s)
{
    int n = 0;
    for (const char *p = s.data(), *e = p + s.size(); p < e;) {
        uint32_t c = utf8_next(p, e);
        n += !blank_cp(c) && !mark_cp(c);
    }
    return n;
}

struct MvPast {
    uint32_t back = 0, prev = 0;
    bool name = false, count = false;

    void step(uint32_t c)
    {
        count = mv_counted(back, letter(), c);
        back = mv_ka(prev) && mv_counted(back, prev, c) ? 0x30F6 : prev;
        name = mv_digit(c) && (name || mv_script(prev) == 1);
        prev = c;
    }

    uint32_t letter() const { return name ? 'x' : prev; }
};

constexpr uint32_t kMvMixed = 0x110000;

uint32_t mv_base(uint32_t base, uint32_t c)
{
    if (!base || blank_cp(base) || !mv_mark(c))
        return c;
    return cjk_cp(base) == cjk_cp(c) ? base : kMvMixed;
}

bool mv_span_cp(uint32_t c) { return c == 0x524D || c == 0x5F8C || c == 0x9593 || c == 0x76EE || c == 0x534A; }

bool mv_break(uint32_t back, uint32_t base, uint32_t prev, uint32_t c, bool words, bool split = false,
              bool bidi = false)
{
    bool whole = mv_counted(back, prev, c) && !(split && mv_digit(prev) && mv_han(c));
    if (whole || mv_tied(prev, c) || mv_inside(prev, c))
        return false;
    if (split && mv_small_ka(back) && prev == 0x6708 && !mv_span_cp(c))
        return true;
    if (opens(c) && !(latin_cp(prev) && (c == 0x2018 || c == 0x201C)))
        return true;
    if (prev == 0x2019 && cjk_cp(back) && latin_cp(c))
        return false;
    if (base == kMvMixed || cjk_cp(base) != cjk_cp(c) || (mv_small(c) && mv_shut(prev)))
        return true;
    bool hira = prev >= 0x3041 && prev <= 0x309F, kata = prev >= 0x30A1 && prev <= 0x30FC;
    if (split && !polite_cp(prev) &&
        (((hira || kata) && c >= 0x3400 && c <= 0x9FFF) || (hira && c >= 0x30A1 && c <= 0x30FA)))
        return true;
    if (bidi && stop_cp(prev) && mv_script(c) == 3)
        return false;
    if (!words)
        return blank_cp(prev) || phrase_cp(prev) || cjk_stop(prev) || stop_cp(prev) || cjk_cp(c) != cjk_cp(prev);
    return blank_cp(prev) || cjk_stop(prev) ||
           (stop_cp(prev) && !(latin_cp(c) || (c >= 0x370 && mv_script(c) == 1) || (c >= '0' && c <= '9'))) ||
           cjk_cp(prev) != cjk_cp(c) || ((prev == '-' || prev == 0x2010) && latin_cp(back) && latin_cp(c));
}

bool mv_glyph_cut(uint32_t prev, uint32_t c)
{
    auto hangul = [](uint32_t v) {
        return (v >= 0x1100 && v <= 0x11FF) || (v >= 0x3130 && v <= 0x318F) || (v >= 0xAC00 && v <= 0xD7AF);
    };
    return cjk_cp(prev) && cjk_cp(c) && !hangul(prev) && !hangul(c) && !mark_cp(c) && !sticks(c) && !opens(prev);
}

enum class MvJoint : uint8_t { Word, Stem, Lead, Compound, Inside };

uint32_t mv_after(const char*& p, const char* e)
{
    uint32_t c = 0;
    while (p < e && (!c || mark_cp(c)))
        c = utf8_next(p, e);
    return mark_cp(c) ? 0 : c;
}

bool mv_led(uint32_t c, const char* p, const char* e)
{
    if (c == 0x3092)
        return true;
    uint32_t n = mv_after(p, e);
    if ((c == 0x307E && n == 0x3067) || (c == 0x304B && n == 0x3089) ||
        (c == 0x3088 && n == 0x308A) || (c == 0x306A && n == 0x3069) ||
        (c == 0x3060 && (n == 0x3051 || n == 0x3088 || n == 0x306D || n == 0x3063 || n == 0x304B)))
        return true;
    n = particle_cp(c) && particle_cp(n) ? mv_after(p, e) : n;
    return particle_cp(c) && (!n || blank_cp(n) || script_of(n) != Script::Hira);
}

MvJoint mv_joint(const MvPast& past, uint32_t c, const char* p, const char* e, int inks)
{
    const char* q = p;
    const uint32_t prev = past.prev, next = mv_after(q, e), then = mv_after(q, e);
    const bool drawn = prev == 0x30FC || (past.back != 0x30FC && (prev == 0x301C || prev == 0xFF5E));
    Script a = script_of(past.back), b = drawn ? a : script_of(prev), d = script_of(c);
    bool kana = b == Script::Hira || b == Script::Kata, noun = a == Script::Han || a == Script::Kata,
         verb = c == 0x3055 || c == 0x3057 || c == 0x3059 || c == 0x305B || c == 0x305D;
    if (inks < 2 || !next || blank_cp(next))
        return MvJoint::Inside;
    if (prev == 0x3092 || (b == Script::Other && mv_mark(prev)) ||
        (b != Script::Latin && b != Script::Other && prefix_cp(prev, c) && script_of(next) == Script::Han))
        return MvJoint::Word;
    if (kana && b != d && (d == Script::Han || d == Script::Kata))
        return polite_cp(prev) ? MvJoint::Inside
               : d == Script::Han && a == Script::Han && stem_kana(prev) && !(prev == 0x3044 && adjective_cp(past.back))
                   ? MvJoint::Compound
                   : MvJoint::Word;
    if ((d == Script::Kata && b == Script::Han) ||
        (d == Script::Han && mv_small_ka(past.back) && prev == 0x6708 && !mv_span_cp(c)))
        return MvJoint::Stem;
    if (d != Script::Hira)
        return MvJoint::Inside;
    if (past.count && !particle_cp(c))
        return MvJoint::Stem;
    if (b == Script::Hira)
        return noun && particle_cp(prev) && prev != 0x3084 && !particle_cp(c) && !(c >= 0x3089 && c <= 0x308D) &&
                       !(verb && (prev == 0x3068 || (prev == 0x304C && ga_stem_cp(past.back))))
                   ? MvJoint::Stem
               : helper_cp(past.back, prev, c, next) || noun_cp(past.back, prev, c, next, then)
                   ? MvJoint::Compound
                   : MvJoint::Inside;
    if (c == 0x3060 && (prev == 0x4F55 || prev == 0x8AB0))
        return MvJoint::Inside;
    if (c == 0x306A && noun_cp(past.back, prev, c, next, then))
        return MvJoint::Compound;
    return b == Script::Kata || mv_led(c, p, e) ? MvJoint::Lead : MvJoint::Inside;
}

struct MvWays {
    uint32_t at[(int)MvJoint::Inside] = {}, led = 0;
};

enum class MvSeam : uint8_t { Free, Count, Run, Tail, Word, Tied, Edge };

MvSeam mv_seam(uint32_t back, uint32_t prev, uint32_t c, const char* p, const char* e)
{
    if (!mv_tied(prev, c))
        return mv_inside(prev, c) ? MvSeam::Word : mv_counted(back, prev, c) ? MvSeam::Count : MvSeam::Free;
    if (opens(prev) || !mv_long(c))
        return MvSeam::Tied;
    uint32_t next = 0;
    while (p < e && (!next || mark_cp(next)))
        next = utf8_next(p, e);
    return mv_long(back) && mv_long(prev) && mv_long(next) ? MvSeam::Run : MvSeam::Tail;
}

bool mv_drawn_out(std::string_view s, uint32_t at)
{
    int run = 0;
    bool past = false;
    for (const char *p = s.data(), *e = p + s.size(); p < e;) {
        past = past || p >= s.data() + at;
        uint32_t c = utf8_next(p, e);
        if (mark_cp(c))
            continue;
        bool on = mv_long(c);
        if (past && !on)
            break;
        run = on ? run + 1 : 0;
    }
    return run >= 6;
}

uint32_t mv_cut(std::string_view s, bool words, bool split = false, uint32_t from = 0, uint32_t* comma = nullptr,
                MvSeam* how = nullptr, bool bidi = false, MvWays* ways = nullptr)
{
    uint32_t best = 0, glyph = 0;
    int inks = 0;
    int64_t dist[(int)MvJoint::Inside], led = INT64_MAX;
    std::fill(std::begin(dist), std::end(dist), INT64_MAX);
    int64_t cost = INT64_MAX, nearest = INT64_MAX, pause = INT64_MAX;
    std::pair<int64_t, uint32_t> at[(int)MvSeam::Edge];
    std::fill(std::begin(at), std::end(at), std::pair<int64_t, uint32_t>{INT64_MAX, 0});
    MvPast past;
    const uint32_t &prev = past.prev, &back = past.back;
    uint32_t base = 0, ink = 0;
    bool open = false;
    for (const char *p = s.data(), *e = p + s.size(); p < e;) {
        uint32_t b = (uint32_t)(p - s.data()), c = utf8_next(p, e);
        if (mark_cp(c))
            continue;
        c = mv_quote(c, prev, p, e, open);
        int64_t d = std::abs((int64_t)b * 2 - (int64_t)s.size());
        if (b > 0 && !blank_cp(c)) {
            MvSeam seam = mv_seam(back, past.letter(), c, p, e);
            if (std::pair<int64_t, uint32_t>& q = at[(int)seam]; d < q.first)
                q = {d, b};
            MvJoint j = ways && seam == MvSeam::Free ? mv_joint(past, c, p, e, inks) : MvJoint::Inside;
            if (j != MvJoint::Inside && d < dist[(int)j]) {
                dist[(int)j] = d;
                ways->at[(int)j] = b;
            }
            bool edge = b >= from && mv_break(back, base, past.letter(), c, words, split, bidi);
            if (edge && ways && mv_word(prev) && mv_led(c, p, e)) {
                edge = false;
                if (d < led) {
                    led = d;
                    ways->led = b;
                }
            }
            if (edge) {
                if (d < cost) {
                    cost = d;
                    best = b;
                }
                if (comma && pause_cp(ink) && d < pause) {
                    pause = d;
                    *comma = b;
                }
            }
            if (from && b >= from && mv_glyph_cut(prev, c) && d < nearest) {
                nearest = d;
                glyph = b;
            }
        }
        past.step(c);
        inks += !blank_cp(c);
        base = mv_base(base, c);
        ink = pause_ink(s, b, c, ink);
    }
    const auto* pick = std::find_if(std::begin(at), std::end(at), [](const auto& q) { return q.second > 0; });
    if (how && (best || from || pick == std::end(at)))
        *how = best ? MvSeam::Edge : MvSeam::Free;
    else if (how)
        *how = at[(int)MvSeam::Count].second ? MvSeam::Count : (MvSeam)(pick - std::begin(at));
    return best ? best : from ? glyph : pick == std::end(at) ? 0 : pick->second;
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

double mv_falloff(double x, double y, double w, double h)
{
    double dx = x / w * 2 - 1, dy = y / h * 2 - 1, r = std::sqrt(dx * dx + dy * dy);
    return r < 1 ? (1 - r) * (1 - r) : 0;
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

bool mv_face_frames(double gap, double dy, double rs, double rt, double d)
{
    const double sw = kPortraitW, sh = kPortraitH, z = tok::mvZoom / 65536.0 * (tok::mvReframe / 65536.0),
                 fin = std::max(1.0, d - kMvPathMs), cap = sh * (tok::mvFaceCap / 65536.0) / 1000,
                 q = std::min(1.0, fin / std::max(1.0, (double)ms(tok::motion_mvFacePan))), r = std::max(rs, rt);
    return gap > 0 && sh / z >= std::max(dy + rs + rt, 2 * r) && sw / z >= std::max(gap * (1 - q) + rs + rt, 2 * r) &&
           sw + cap * fin >= (gap + rs + rt) * z;
}

double mv_face_keep(double r, double z)
{
    return r * z <= std::min(kPortraitW, kPortraitH) / 2.0 ? r : (double)Saver::mv_h() / kMvGrid;
}

void mv_aim(const Saver::MvTake& s, double z, double& x, double& y)
{
    const double g = Saver::mv_h(), hw = kPortraitW / (2 * z), hh = kPortraitH / (2 * z),
                 high = kPortraitH * (1 - tok::mvSmallY / 65536.0) / 2 / z, keep = mv_face_keep(s.sr, z),
                 stand = s.chorus ? std::clamp(s.sy + high, s.sy + keep - hh, s.sy - keep + hh)
                                  : s.sy + (s.z > 0 ? 0 : high);
    x = hw * 2 >= g ? g / 2 : std::clamp(s.sx, hw, g - hw);
    y = hh * 2 >= g ? g / 2 : std::clamp(stand, hh, g - hh);
}

double mv_ease(double u, double tau)
{
    if (tau <= 0 || u >= 4 * tau)
        return 0;
    const double floor = std::exp(-4.0);
    return (std::exp(-std::max(0.0, u) / tau) - floor) / (1 - floor);
}

double mv_cover(double deg)
{
    double c = std::abs(std::cos(deg * M_PI / 180)), n = std::abs(std::sin(deg * M_PI / 180));
    return std::max(kPortraitW * c + kPortraitH * n, kPortraitW * n + kPortraitH * c) / Saver::mv_h();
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

double mv_num(int32_t v) { return v / 65536.0; }

MvLabC mv_to_lab(double r, double g, double b)
{
    double x = 0.4124564 * r + 0.3575761 * g + 0.1804375 * b, y = 0.2126729 * r + 0.7151522 * g + 0.0721750 * b,
           z = 0.0193339 * r + 0.1191920 * g + 0.9503041 * b;
    double fx = mv_lab_f(x / 0.95047), fy = mv_lab_f(y), fz = mv_lab_f(z / 1.08883);
    return {116 * fy - 16, 500 * (fx - fy), 200 * (fy - fz)};
}

MvLabC mv_lab_of(uint32_t c) { return mv_to_lab(srgb_lin(c >> 16 & 255), srgb_lin(c >> 8 & 255), srgb_lin(c & 255)); }

uint32_t mv_snap565(uint32_t c)
{
    MvLabC want = mv_lab_of(c);
    uint16_t p = pack565(c);
    int r0 = p >> 11, g0 = p >> 5 & 63, b0 = p & 31;
    uint32_t best = unpack565(p);
    double least = 1e9;
    for (int r = std::max(0, r0 - 1); r <= std::min(31, r0 + 1); r++)
        for (int g = std::max(0, g0 - 1); g <= std::min(63, g0 + 1); g++)
            for (int b = std::max(0, b0 - 1); b <= std::min(31, b0 + 1); b++) {
                uint32_t q = unpack565((uint16_t)(r << 11 | g << 5 | b));
                MvLabC v = mv_lab_of(q);
                double d = std::hypot(std::hypot(v.L - want.L, v.a - want.a), v.b - want.b);
                if (d < least) {
                    least = d;
                    best = q;
                }
            }
    return best;
}

void mv_from_lab(const MvLabC& c, double& r, double& g, double& b)
{
    double fy = (c.L + 16) / 116, fx = fy + c.a / 500, fz = fy - c.b / 200;
    double x = 0.95047 * mv_lab_r(fx), y = mv_lab_r(fy), z = 1.08883 * mv_lab_r(fz);
    r = 3.2404542 * x - 1.5371385 * y - 0.4985314 * z;
    g = -0.9692660 * x + 1.8760108 * y + 0.0415560 * z;
    b = 0.0556434 * x - 0.2040259 * y + 1.0572252 * z;
}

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

bool mv_album(const MvLook& k)
{
    for (uint8_t r = 0; r < k.n_frame; r++)
        if (k.frame[r].field == MvField::Album)
            return true;
    for (uint8_t i = 0; i < k.n_pages; i++)
        for (uint8_t r = 0; r < k.pages[i].n_rows; r++)
            if (k.pages[i].rows[r].field == MvField::Album)
                return true;
    return false;
}

bool mv_field(const MvEvent& e, uint8_t layout)
{
    return e.kind == MvEvKind::Bars && e.group == MvEvGroup::Under && e.layout == layout &&
           fx_round(fx_mul(e.top, fx_int(kPortraitH))) + fx_round(fx_mul(e.bottom, fx_int(kPortraitH))) >= kPortraitH;
}

int mv_window(const MvLook& k, uint8_t layout, const MvPart& at, Rect& win)
{
    for (uint16_t i = 0; i < k.n_events; i++) {
        const MvEvent& e = k.events[i];
        if (e.kind != MvEvKind::Bars || e.group != MvEvGroup::Under || e.layout != layout)
            continue;
        int top = fx_round(fx_mul(e.top, fx_int(kPortraitH))), bot = fx_round(fx_mul(e.bottom, fx_int(kPortraitH))),
            side = fx_round(fx_mul(e.side, fx_int(kPortraitW))), x = fx_round(fx_mul(at.ax, fx_int(kPortraitW))),
            y = fx_round(fx_mul(at.ay, fx_int(kPortraitH)));
        win = {0, 0, kPortraitW, kPortraitH};
        if (top + bot >= kPortraitH)
            return 1;
        if (y < top || y >= kPortraitH - bot) {
            win = y < top ? Rect{0, 0, kPortraitW, top} : Rect{0, kPortraitH - bot, kPortraitW, kPortraitH};
            return 3;
        }
        if (x < side || x >= kPortraitW - side) {
            win = x < side ? Rect{0, top, side, kPortraitH - bot}
                           : Rect{kPortraitW - side, top, kPortraitW, kPortraitH - bot};
            return 4;
        }
        win = {side, top, kPortraitW - side, kPortraitH - bot};
        return 2;
    }
    return 0;
}

Rect mv_inner(const Rect& win, int kind)
{
    int m = px(tok::saverBottomMargin);
    return kind == 4 ? Rect{win.x0, win.y0 + m, win.x1, win.y1 - m}
                     : Rect{win.x0 + m, win.y0 + m, win.x1 - m, win.y1 - m};
}

Rect mv_part_frame(const MvLook& k, uint8_t layout, const MvPart& at, Rect& win, int& wk)
{
    const MvLayout& lay = mv_layout(k, layout);
    int m = px(tok::saverBottomMargin), py = fx_round(fx_mul(at.ay, fx_int(kPortraitH)));
    Rect f;
    wk = mv_window(k, layout, at, win);
    if (wk >= 2 && !lay.win_dy)
        f = mv_inner(win, wk);
    if (wk == 4 && !f.empty()) {
        int bar = 0;
        for (uint16_t i = 0; i < k.n_events; i++)
            if (const MvEvent& e = k.events[i];
                e.kind == MvEvKind::Bars && e.group == MvEvGroup::Over && e.at == MvMark::TrackStart)
                bar = std::max(bar, fx_round(fx_mul(e.side, fx_int(kPortraitW))));
        (win.x0 > 0 ? f.x1 : f.x0) += win.x0 > 0 ? -bar : bar;
    }
    if (!f.empty() && lay.own_y && at.anchor / 3 != kMvBottom) {
        int d = at.anchor / 3 == kMvTop ? f.y1 - py : std::min(py - f.y0, f.y1 - py);
        f.y0 = at.anchor / 3 == kMvTop ? py : py - d;
        f.y1 = py + d;
    }
    if (!wk && lay.box.kind == MvBoxKind::Rules)
        f = {m, py, kPortraitW - m, fx_round(fx_mul(lay.box.bottom, fx_int(kPortraitH)))};
    return f;
}

double mv_on(const Saver::MvPick& p, const Saver::MvPick& on)
{
    double y = luma_of(p.ink);
    if (p.dark)
        return on.dark ? contrast_of(y, mv_lab_r((on.lo + 16) / 116)) : 0;
    return contrast_of(y, srgb_lin(mv_gam(mv_lab_r((on.hi + 16) / 116)) * (1 - p.halo_a / 256.0)));
}

bool mv_light(uint32_t c) { return 116 * mv_lab_f(luma_of(c)) - 16 >= tok::mvDarkL / 65536.0; }

bool mv_legible(const MvLayout& lay, uint32_t ink, int px, fx g)
{
    if (mv_backed(lay) || px > mv_px(tok::mvLegible, g))
        return false;
    return lay.glow && ink == lay.rgb_light ? mv_light(lay.glow) : !lay.halo && !lay.glow;
}

void mv_place(const MvLook& look, uint8_t id, const Rect& ink, int& x, int& y,
              const Saver::MvReach& reach = Saver::MvReach{})
{
    const MvLayout& lay = mv_layout(look, id);
    int m = px(tok::saverBottomMargin);
    uint8_t ax = lay.part[0].anchor % 3, ay = lay.part[0].anchor / 3;
    int cx = fx_round(fx_mul(lay.part[0].ax, fx_int(kPortraitW))),
        cy = fx_round(fx_mul(lay.part[0].ay, fx_int(kPortraitH)));
    auto at = [](uint8_t a, int lo, int hi) { return a == kMvLeft ? lo : a == kMvRight ? hi : (lo + hi) / 2; };
    auto fit = [](int v, int lo, int hi) { return lo > hi ? (lo + hi) / 2 : std::clamp(v, lo, hi); };
    auto bounds = [&](int i0, int i1, int w0, int w1, int full, int& low_end, int& high_end) {
        if (reach.held) {
            low_end = std::max(m - i0, -w0);
            high_end = std::min(full - m - i1, full - w1);
        } else if (w1 - w0 <= full - 2 * m) {
            low_end = m - w0;
            high_end = full - m - w1;
        } else if (w1 - w0 <= full) {
            low_end = -w0;
            high_end = full - w1;
        } else {
            low_end = m - i0;
            high_end = full - m - i1;
        }
    };
    int x0 = 0, x1 = 0, y0 = 0, y1 = 0;
    bounds(ink.x0, ink.x1, ink.x0 - reach.l, ink.x1 + reach.r, kPortraitW, x0, x1);
    bounds(ink.y0, ink.y1, ink.y0 - reach.t, ink.y1 + reach.b, kPortraitH, y0, y1);
    x = fit(cx - at(ax, ink.x0, ink.x1), x0, x1);
    y = fit(cy - at(ay, ink.y0, ink.y1), y0, y1);
    Rect win;
    if (int wk = mv_window(look, id, lay.part[0], win); wk > 0) {
        Rect in = mv_inner(win, wk);
        x = fit((in.x0 + in.x1 - ink.x0 - ink.x1) / 2, in.x0 - ink.x0, in.x1 - ink.x1);
        y = fit(lay.own_y ? cy - at(ay, ink.y0, ink.y1)
                          : (win.y0 + win.y1 - ink.y0 - ink.y1) / 2 + fx_round(fx_mul(lay.win_dy, fx_int(kPortraitH))),
                in.y0 - ink.y0, in.y1 - ink.y1);
    }
}

int64_t mv_count_steps(const MvCount& c, int64_t fixed)
{
    int64_t tick = std::max(1, ms(c.tick_ms));
    return std::max<int64_t>(1, (fixed + tick / 2) / tick);
}

int64_t mv_page_wait(const MvPage& g, int64_t fixed, fx at)
{
    return g.len.fixed_ms > 0 ? ms(at) * fixed / g.len.fixed_ms : ms(at);
}

int64_t mv_page_at(const MvLook& k, const MvPage& g, uint8_t row, uint8_t layout, int64_t fixed)
{
    int64_t at = mv_page_wait(g, fixed, mv_layout(k, layout).at_ms);
    if (const MvLayout& cl = mv_layout(k, row ? g.rows[row - 1].layout : layout);
        row && g.rows[row - 1].field == MvField::Count && cl.count)
        at += mv_page_wait(g, fixed, cl.at_ms) +
              (mv_count_steps(*cl.count, fixed) + 1) * std::max(1, ms(cl.count->tick_ms)) + ms(cl.count->gap_ms);
    return at;
}

void mv_ring(std::vector<uint8_t>& out, const std::vector<uint8_t>& a, int w, int h, double r0, double r1)
{
    constexpr int kQ = 32, kD = 45;
    std::vector<uint16_t> d(a.size());
    for (size_t i = 0; i < a.size(); i++)
        d[i] = a[i] ? (uint16_t)((255 - a[i]) * kQ / 255) : UINT16_MAX;
    auto relax = [&](size_t i, size_t j, int c) {
        int v = d[j] + c;
        if (v < d[i])
            d[i] = (uint16_t)v;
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
    out.resize(a.size());
    for (size_t i = 0; i < out.size(); i++) {
        double t = d[i] / (double)kQ, v = t <= r0 ? 255 : t >= r1 ? 0 : 255 * (r1 - t) / (r1 - r0);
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

bool mv_mono(const MvLook& k)
{
    for (uint16_t e = 0; e < k.n_events; e++)
        if (k.events[e].kind == MvEvKind::Mono)
            return true;
    return false;
}

struct Poly8 {
    std::pair<double, double> p[8];
    size_t n = 0;
    size_t size() const { return n; }
    bool empty() const { return !n; }
    const std::pair<double, double>& operator[](size_t i) const { return p[i]; }
    void push_back(std::pair<double, double> q)
    {
        if (n < 8)
            p[n++] = q;
    }
};

template <class P> void clip_half(P& p, bool y, double lim, bool below)
{
    P out;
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

bool on_screen(const Axes& f, double& u0, double& u1, double& v0, double& v1, bool& cut)
{
    Poly8 p;
    bool in = true;
    for (int k = 0; k < 4; k++) {
        double u = k == 1 || k == 2 ? u1 : u0, v = k >= 2 ? v1 : v0;
        double x = f.ox + u * f.dx + v * f.nx, y = f.oy + u * f.dy + v * f.ny;
        in = in && x >= 0 && x <= kPortraitW && y >= 0 && y <= kPortraitH;
        p.push_back({x, y});
    }
    cut = false;
    if (in)
        return true;
    clip_half(p, false, 0, false);
    clip_half(p, false, kPortraitW, true);
    clip_half(p, true, 0, false);
    clip_half(p, true, kPortraitH, true);
    if (p.empty())
        return false;
    double a0 = 1e18, a1 = -1e18, b0 = 1e18, b1 = -1e18;
    for (size_t i = 0; i < p.size(); i++) {
        double u = f.u(p[i].first, p[i].second), v = f.v(p[i].first, p[i].second);
        a0 = std::min(a0, u);
        a1 = std::max(a1, u);
        b0 = std::min(b0, v);
        b1 = std::max(b1, v);
    }
    cut = a1 - a0 < u1 - u0 || b1 - b0 < v1 - v0;
    u0 = a0;
    u1 = a1;
    v0 = b0;
    v1 = b1;
    return u1 > u0 && v1 > v0;
}

double slot_gap(int angle)
{
    double g = px_of(tok::saverSlotGap), q = 1 / std::sqrt(2.0);
    return turned(angle) ? std::max(3.0, std::round(g * 1.0607 / q)) * q : std::max(2.0, std::round(g));
}

double slot_need(int angle) { return turned(angle) ? slot_gap(angle) : slot_gap(angle) - 1; }

Poly8 normal_poly(int angle)
{
    Axes f = axes_of(angle, 0, 0);
    Poly8 p;
    double w = kPortraitW, h = kPortraitH;
    for (auto [x, y] : {std::pair<double, double>{0, 0}, {w, 0}, {w, h}, {0, h}})
        p.push_back({f.u(x, y), f.v(x, y)});
    return p;
}

bool chord_ends(const Poly8& p, double v, double& a, double& b)
{
    a = 1e18;
    b = -1e18;
    for (size_t i = 0; i < p.size(); i++) {
        std::pair<double, double> s = p[i], e = p[(i + 1) % p.size()];
        if ((s.second - v) * (e.second - v) > 0 || s.second == e.second)
            continue;
        double u = s.first + (e.first - s.first) * (v - s.second) / (e.second - s.second);
        a = std::min(a, u);
        b = std::max(b, u);
    }
    return b >= a;
}

double chord_at(const Poly8& p, double v)
{
    double a = 0, b = 0;
    return chord_ends(p, v, a, b) && b > a ? b - a : 0;
}

}

const Saver::Spec Saver::kNoSpec{};
const std::string Saver::kNoText;

const std::vector<Saver::Spec>& Saver::specs()
{
    static std::vector<Spec> s = {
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
                tok::saverD1Join, 0, 0, 0, 0, 0, 0, false, false, false, 0, 0, false, true),
        FD_LANE(D, D2, 45, Artist, Album, kReg, kReg, tok::saverRow, true, Plain),
        FD_LANX(D, D3, 45, Album, Title, kSemi, kSemi, tok::saverSmall, true, Plain, 0, 0, 0, 0, 0, 0, tok::saverD3Gap,
                0, 0, 0, 0, false, false, false, tok::saverD3Split),
        FD_LANE(D, D4, 45, Title, None, kSemi, kSemi, tok::saverD4Size, false, Plain),
        FD_LANX(D, D5, 45, Art, None, kSemi, kSemi, tok::saverTileD5, false, Plain, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                false, false, false, 0, 0, false, false, false, false, true),
        FD_LANE(D, D6, -45, Art, None, kSemi, kSemi, tok::saverTileD6, false, Plain),
        stepped(FD_LANX(E, E1, 0, Artist, None, kSemi, kSemi, tok::saverGiant, true, Ease, 0, 0, 0, 0, 0, 0, 0,
                        tok::saverE1Shift, tok::motion_saverE1Entry, tok::motion_saverE1Fade),
                kStackedMarks),
        FD_LANX(E, E2, 0, Album, Title, kReg, kBold, tok::saverRowE, true, Plain, 0, 0, 0, 0, 0, tok::saverE2Period,
                0, 0, 0, 0, 0, false, false, true, 0, 0, true),
        FD_LANX(E, E3, 0, Artist, None, kSemi, kSemi, tok::saverSmallE, true, Plain, 0, 0, 0, 2, 0, 0, tok::saverE3Gap),
        named(Spec{E, 0, S::Title, S::Time, role::saverFourth.weight, kBold, tok::type_saverFourth_size,
                   tok::motion_saverE4Speed, tok::motion_saverE4In, tok::saverFourthBaseline,
                   tok::motion_saverE4Whoosh, true, Look::Plain, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, false, false, false,
                   0, 0, false, false, true},
              "E4"),
        named(Spec{E, 0, S::Art, S::None, kSemi, kSemi, tok::saverTileE5, tok::motion_saverE5Speed,
                   tok::motion_saverE5In, tok::saverE5Across, tok::motion_saverE5Whoosh, false, Look::Plain,
                   tok::motion_saverE5On, tok::motion_saverE5Off, tok::saverTileE5Tall},
              "E5"),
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
        FD_LANE(H, H3, 0, Album, Title, kReg, kReg, tok::saverRowE, true, Plain),
        FD_LANX(H, H4, 0, Title, None, kSemi, kSemi, tok::saverGiant, true, Plain, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                true, false, false, 0, 0, false, false, false, true),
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
        stepped(FD_LANX(Q, Q1, 0, Time, Album, kSemi, kBold, tok::saverGiantDigits, true, Slide, 0, 0, 0, 0, 0, 0, 0,
                        tok::saverP1Shift, tok::motion_saverP1Entry),
                0),
        FD_LANE(Q, Q2, 0, Artist, None, kReg, kReg, tok::saverRowE, true, Plain),
        FD_LANE(Q, Q3, 0, Title, None, kSemi, kSemi, tok::saverSmall, false, Plain),
        FD_LANE(Q, Q4, 0, Art, None, kSemi, kSemi, tok::saverTileL, false, Plain),
        FD_LANE(Q, Q5, 90, Title, None, kReg, kReg, tok::saverRowE, false, Plain),
        FD_LANE(Q, Q6, 90, Artist, None, kSemi, kSemi, tok::saverSmall, false, Plain),
        FD_LANE(Q, Q7, 0, Art, None, kSemi, kSemi, tok::saverTileL, false, Plain),
    };
    static const bool linked = step_down(s);
    (void)linked;
    return s;
}

const char* Saver::name(int scene)
{
    static const char* const n[] = {"A", "B", "D", "E", "F", "H", "S1", "K", "P", "R", "J", "L", "M", "N", "Q"};
    static_assert(sizeof(n) / sizeof(n[0]) == (size_t)kTemplates, "a name per scene");
    return scene >= 0 && scene < kTemplates ? n[scene] : "";
}

struct Saver::Search {
    Saver s;
    Fiber turn;
    int64_t at = -1, ready_at = -1, ns = 0, longest = 0, longest_cpu = 0;
    int slices = 0, pin = -1, walk_at = 0;
    size_t deep = 0;
    uint32_t seed = 0, faces = 0;
    uint8_t seams = 0;
    bool walk = false, warm = false, again = false, done = false;
    explicit Search(Fonts& f) : s(f) {}
};

Saver::Saver(Fonts& f) : fonts_(f) {}

Saver::~Saver() = default;

void Saver::look() const
{
    look_at_ = pair_steps_ + kLookSteps;
    if (prof::mono_ns() >= slice_end_)
        turn_->yield();
}

bool Saver::searching() const { return search_ && !search_->done; }

bool Saver::start_moves() const { return search_ && search_->again; }

void Saver::seek(int64_t at, std::function<void(Saver&)> f)
{
    search_ = std::make_unique<Search>(fonts_);
    Search& q = *search_;
    q.at = at;
    q.pin = pin_;
    q.walk = walk_;
    q.walk_at = walk_at_;
    q.seams = seams();
    q.seed = seed_;
    q.faces = fonts_.face_gen();
    Saver& s = q.s;
    s.want_title_ = want_title_;
    s.want_artist_ = want_artist_;
    s.want_album_ = want_album_;
    s.want_bluetooth_ = want_bluetooth_;
    s.want_words_ = want_words_;
    s.pos_ = pos_;
    s.pos_at_ = pos_at_;
    s.run_ = run_;
    s.art_ = art_;
    s.art_gen_ = art_gen_;
    seams_to(s);
    s.pin_ = pin_;
    s.walk_ = walk_;
    s.walk_at_ = walk_at_;
    s.warming_ = true;
    s.ar_ = ar_;
    for (Lane& l : s.ar_.lanes) {
        l.job.reset();
        l.swap.reset();
    }
    s.turn_ = &q.turn;
    q.turn.start([&s, f = std::move(f)] { f(s); });
}

bool Saver::search_holds() const
{
    const Search& q = *search_;
    const Saver& s = q.s;
    return q.seed == seed_ && q.pin == pin_ && q.walk == walk_ && q.walk_at == walk_at_ && q.seams == seams() &&
           q.faces == fonts_.face_gen() && s.want_title_ == want_title_ && s.want_artist_ == want_artist_ &&
           s.want_album_ == want_album_ && s.want_bluetooth_ == want_bluetooth_ && s.want_words_ == want_words_;
}

void Saver::run(Search& q, int64_t ns)
{
    prof::Scope sec(prof::SaverArrange);
    int64_t from = prof::mono_ns();
    q.s.slice_end_ = ns < 0 ? INT64_MAX : from + ns;
    int64_t cpu = log_info_on() ? prof::use_now().cpu : 0;
    bool ui = std::exchange(prof::tl_main, false);
    q.turn.resume();
    prof::tl_main = ui;
    int64_t took = prof::mono_ns() - from;
    q.ns += took;
    if (took > q.longest) {
        q.longest = took;
        q.longest_cpu = log_info_on() ? prof::use_now().cpu - cpu : 0;
    }
    q.slices++;
    q.done = !q.turn.live();
    if (!q.done)
        return;
    q.deep = log_info_on() ? q.turn.depth() : 0;
    q.turn.drop();
    q.s.turn_ = nullptr;
    q.s.look_at_ = INT64_MAX;
}

void Saver::drop_search(const char* why)
{
    if (!search_ || !log_info_on()) {
        search_.reset();
        return;
    }
    int slices = search_->slices;
    int64_t spent = search_->ns, from = prof::mono_ns();
    prof::Use a = prof::use_now();
    search_.reset();
    prof::Use b = prof::use_now();
    log_info("funeos: saver lay dropped by %s after %d slices, %.1f ms, in %.2f ms, faults %ld minor %ld major\n", why,
             slices, spent / 1e6, (prof::mono_ns() - from) / 1e6, b.minflt - a.minflt, b.majflt - a.majflt);
}

void Saver::search(int64_t now, bool moving)
{
    if (!search_)
        return;
    Scope scope(Fit::Kept, "saver");
    if (!search_holds()) {
        bool again = search_->again;
        int64_t at = search_->at;
        drop_search("text");
        if (again)
            seek_words(std::max(at, now));
        return;
    }
    if (search_->done)
        return;
    moving = moving || (visible(now) && (np_shown(now) || ground_moving(now))) ||
             std::any_of(ar_.lanes.begin(), ar_.lanes.end(), [&](const Lane& l) { return lane_in(l, now); });
    run(*search_, moving ? kSliceMovingNs : kSliceStillNs);
    if (!search_->done)
        return;
    search_->ready_at = now;
    if (search_->warm)
        warm_end();
}

void Saver::say_search(const Search& q, int64_t at) const
{
    bool late = q.ready_at > q.at;
    log_info("funeos: saver lay %s%s steps %lld, slices %d, %.1f ms, longest slice %.1f ms cpu %.1f, stack %zu, "
             "%s %lld ms\n",
             name(q.s.ar_.scene), q.warm ? " ahead" : q.again ? " again" : "",
             (long long)(q.s.laid_steps_ + q.s.pair_steps_), q.slices, q.ns / 1e6, q.longest / 1e6, q.longest_cpu / 1e6,
             q.deep, late ? "late" : "ready before", (long long)(late ? at - q.at : at - q.ready_at));
}

void Saver::move_by(int64_t by)
{
    ar_.first_at += ar_.first_at == ar_.scene_at ? by : 0;
    ar_.start_pos += ar_.read_run && ar_.start_pos >= 0 ? by : 0;
    ar_.scene_at += by;
    ar_.read_at += by;
    for (Lane& l : ar_.lanes) {
        l.t0 += by;
        l.out += by;
        l.on_from += l.on_from >= 0 ? by : 0;
    }
}

bool Saver::next_scene(bool other, int64_t at, int64_t now)
{
    if (!sliced_) {
        begin(draw(other), at, false, now);
        return true;
    }
    if (search_ && search_->again)
        drop_search("scene");
    if (search_ && !search_->done)
        return false;
    if (search_ && take(std::max(at, now + kHeldTickMs), now))
        return true;
    at = std::max(at, now);
    seek(at, [other, at](Saver& s) { s.begin(s.draw(other), at, false, at); });
    return false;
}

bool Saver::take(int64_t at, int64_t now)
{
    std::unique_ptr<Search> q = std::move(search_);
    Saver& s = q->s;
    Art a = art_ ? art_() : Art{};
    bool gone = a.cover == Cover::None || a.cover == Cover::Failed, art = !q->again && s.ar_.gone != gone;
    if (art || !time_fits(s.ar_, at)) {
        log_info("funeos: saver lay %s refused by %s\n", name(s.ar_.scene), art ? "art" : "time");
        return false;
    }
    if (collide_)
        collide_flush();
    if (q->again)
        for (size_t i = 0; i < ar_.lanes.size() && i < s.ar_.lanes.size(); i++) {
            s.ar_.lanes[i].job = std::move(ar_.lanes[i].job);
            s.ar_.lanes[i].swap = std::move(ar_.lanes[i].swap);
        }
    say_search(*q, at);
    ar_ = std::move(s.ar_);
    move_by(at - ar_.scene_at);
    ar_.step_at = now;
    pin_ = s.pin_;
    rows_.clear();
    bares_.clear();
    smalls_.clear();
    heads_.clear();
    lane_gen_++;
    skip_end_ = -1;
    keyed_ = false;
    if (!q->again)
        early_tiles(a.id);
    return true;
}

void Saver::drop_lead(const char* why)
{
    if (lead_)
        log_info("funeos: saver lead dropped by %s\n", why);
    lead_.reset();
    drop_search(why);
}

void Saver::show(int64_t now, int64_t at)
{
    Scope scope(Fit::Kept, "saver");
    if (shown_)
        return;
    if (search_ && search_->warm && search_->at == at && !mv_want_ && search_holds()) {
        int64_t ns = search_->ns;
        run(*search_, -1);
        search_->ready_at = now;
        log_info("funeos: saver lead rest %.1f ms in one go\n", (search_->ns - ns) / 1e6);
        warm_end();
    }
    drop_search("start");
    std::unique_ptr<Lead> lead = std::move(lead_);
    say_warm(true);
    shown_ = true;
    warmed_ = false;
    ilude_scene_ = false;
    shown_at_ = now;
    hide_at_ = -1;
    fade_.run(now, fade_.at(now), kOne, ms(tok::motion_saverFade), Curve::Linear);
    ar_.rng.seed(seed_);
    stepped_ = false;
    leg_ = GLeg::None;
    if (mv_want_) {
        mv_begin();
        return;
    }
    mv_on_ = false;
    mv_scratch_.reset();
    {
        prof::Scope ps(prof::SaverLay);
        lay();
    }
    laid_at_ = now;
    full_ = true;
    start_at_ = cut_due_ = key_until_ = skip_end_ = -1;
    keyed_ = after_change_ = false;
    int64_t from = -1;
    auto gone = [this] {
        Art a = art_ ? art_() : Art{};
        return a.cover == Cover::None || a.cover == Cover::Failed;
    };
    const char* off = lead ? lead_off(*lead, now, from) : "none";
    const char* why = lead && lead->at != at            ? "late"
                      : off                             ? off
                      : lead->ar.gone != gone()         ? "art"
                                                        : nullptr;
    if (why) {
        ar_.first_at = at + uniform(ar_.rng, tok::motion_saverWordDelayMin, tok::motion_saverWordDelayMax);
        ar_.word_shapes = 0;
        {
            prof::Scope ps(prof::SaverScene);
            begin(draw(false), ar_.first_at, true, now);
        }
        log_info("funeos: saver lead built %s\n", why);
    } else {
        ar_ = std::move(lead->ar);
        smalls_.clear();
        heads_.clear();
        pin_ = lead->pin;
        if (!ar_.words || start_line(*ar_.words, from) == ar_.start)
            ar_.start_pos = from;
        log_info("funeos: saver lead taken\n");
    }
    ar_.latch_due = false;
    mark_++;
    prof::Scope ps(prof::SaverAsk);
    want_all(now);
}

void Saver::go(int64_t now)
{
    shown_at_ = now;
    if (!mv_on_)
        laid_at_ = now;
    fade_.run(now, fade_.from, kOne, ms(tok::motion_saverFade), Curve::Linear);
}

void Saver::warm(int64_t at)
{
    Scope scope(Fit::Kept, "saver");
    drop_lead();
    warm_keys_.clear();
    warm_ids_.clear();
    warm_open_ = false;
    if (!fonts_.worker() || visible(at) || mv_want_)
        return;
    warm_ns_ = prof::mono_ns();
    drop_window();
    seek(at, [at, seed = seed_](Saver& s) {
        s.ar_.rng.seed(seed);
        s.ar_.first_at = at + uniform(s.ar_.rng, tok::motion_saverWordDelayMin, tok::motion_saverWordDelayMax);
        s.ar_.word_shapes = 0;
        s.begin(s.draw(false), s.ar_.first_at, true, at);
    });
    search_->warm = true;
    if (sliced_)
        return;
    run(*search_, -1);
    search_->ready_at = at;
    warm_end();
}

void Saver::warm_end()
{
    int64_t ns = prof::mono_ns();
    std::unique_ptr<Search> q = std::move(search_);
    Saver& s = q->s;
    int64_t at = q->at;
    say_search(*q, std::max(at, q->ready_at));
    lead_ = std::make_unique<Lead>(Lead{s.ar_, s.pin_, q->pin, q->walk_at, q->walk, q->seams, q->seed, q->faces, at});
    s.mark_++;
    s.want_all(at);
    std::stable_sort(s.warm_.begin(), s.warm_.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    std::unordered_map<uint64_t, bool> asked;
    for (size_t i = 0; i < s.warm_.size() && fonts_.queued() < kWarmQueued; i += kPhases)
        for (size_t j = i; j < i + kPhases && j < s.warm_.size(); j++) {
            const Later& k = s.warm_[j].second;
            s.hold(k, false);
            if (asked.emplace(held_key(k.face, k.gid, k.px, k.angle, k.code), true).second) {
                warm_keys_.push_back(k);
                warm_ids_.push_back(Fonts::direct_id(k.face, k.px, (int)k.gid, k.angle, k.code));
            }
        }
    warm_open_ = !warm_keys_.empty();
    window_ = std::move(s.window_);
    for (Held& h : window_) {
        h.mark = h.asked = h.took = 0;
        h.charge.bind(charge_);
        h.charge.set(h.ready ? h.r.cov.capacity() : 0);
    }
    reindex();
    warmed_ = !window_.empty();
    ns = prof::mono_ns() - ns;
    log_info("funeos: saver warm %.2f ms, %zu keys, %zu B, %zu jobs queued, %.2f ms of it after the search\n",
             (q->ns + ns) / 1e6, window_.size(), lead_bytes(), warm_keys_.size(), ns / 1e6);
}

void Saver::drop_warm(int64_t now)
{
    if (visible(now))
        return;
    drop_window();
    drop_lead();
    warm_open_ = false;
}

bool Saver::grows(int64_t p, int64_t len)
{
    return p >= 0 && ((p < 600000 && p + len >= 600000) || (p < 3600000 && p + len >= 3600000));
}

bool Saver::time_fits(const Arranged& a, int64_t at) const
{
    int64_t p = mv_raw(at), len = secs_ms(length(a.scene));
    size_t n = p < 0 ? 0 : format_time(p).size();
    for (const Lane& l : a.lanes)
        if ((l.spec->src == Src::Time || l.spec->src2 == Src::Time) &&
            (l.time.size() != n || grows(p, len) != grows(a.read_p, len)))
            return false;
    return true;
}

const char* Saver::lead_off(const Lead& d, int64_t at, int64_t& from) const
{
    if (d.seed != seed_ || d.pin_from != pin_ || d.walk != walk_ || d.walk_at != walk_at_ || d.seams != seams() ||
        d.faces != fonts_.face_gen() || d.ar.title != want_title_ || d.ar.artist != want_artist_ ||
        d.ar.album != want_album_ || d.ar.bluetooth != want_bluetooth_ || d.ar.words != want_words_)
        return "key";
    int64_t p = mv_raw(at);
    bool run = run_ && run_();
    from = p >= 0 && run ? std::max<int64_t>(0, p + d.ar.scene_at - at) : p;
    bool near = (p < 0) == (d.ar.read_p < 0) && std::abs(from - d.ar.start_pos) <= kWordSlackMs;
    if (run != d.ar.read_run)
        return "play";
    if (d.ar.words && !near && start_line(*d.ar.words, from) != d.ar.start)
        return "line";
    std::string tm = p < 0 ? std::string() : format_time(p);
    int64_t len = secs_ms(length(d.ar.scene));
    for (const Lane& l : d.ar.lanes)
        if ((l.spec->src == Src::Time || l.spec->src2 == Src::Time) &&
            ((!near && l.time != tm) || grows(p, len) != grows(d.ar.read_p, len)))
            return "time";
    return nullptr;
}

size_t Saver::lead_bytes() const
{
    if (!lead_)
        return 0;
    size_t n = sizeof(Lead) + lead_->ar.lanes.capacity() * sizeof(Lane) + lead_->ar.crosses.capacity() * sizeof(Cross);
    for (const Lane& l : lead_->ar.lanes)
        n += bytes_of(l);
    return n;
}

void Saver::say_warm(bool scene)
{
    if (!warm_open_ || (!scene && fonts_.direct_waiting(warm_ids_)))
        return;
    warm_open_ = false;
    std::map<uint64_t, std::pair<int, int>> of;
    size_t bytes = 0, glyphs = 0, landed = 0;
    for (const Later& k : warm_keys_) {
        std::pair<int, int>& n = of[held_key(k.face, k.gid, k.px, k.angle, 0)];
        bool in = fonts_.direct_landed(k.face, k.px, (int)k.gid, k.angle, k.code, bytes);
        n.first++;
        n.second += in;
        landed += in;
    }
    for (const auto& e : of)
        glyphs += e.second.first == e.second.second;
    log_info("funeos: saver warm landed %.2f ms, %zu glyphs, %zu bytes, %s\n", (prof::mono_ns() - warm_ns_) / 1e6,
             glyphs, bytes, scene ? "scene" : landed == warm_keys_.size() ? "all" : "dropped");
}

void Saver::hide(int64_t now)
{
    Scope scope(Fit::Kept, "saver");
    if (!shown_)
        return;
    for (Lane& l : ar_.lanes)
        if (!lane_in(l, now))
            l.skip = true;
    early_.clear();
    drop_search("hide");
    shown_ = false;
    hide_at_ = now;
    cut_due_ = key_until_ = -1;
    fade_.run(now, fade_.at(now), 0, ms(tok::motion_saver), Curve::Decel);
}

bool Saver::lit(int64_t now) const
{
    for (const Lane& l : ar_.lanes)
        if (lane_in(l, now) && alpha(l, now) > 0 && (l.spec->src != Src::Art || tile_of(l)))
            return true;
    return false;
}

void Saver::land()
{
    Scope scope(Fit::Kept, "saver");
    if (shown_)
        drop_search("hide");
    shown_ = false;
    hide_at_ = -1;
    fade_.set(0);
    release();
}

void Saver::land_lanes(int64_t now)
{
    Scope scope(Fit::Kept, "saver");
    if (shown_)
        drop_search("hide");
    shown_ = false;
    fade_.set(0);
    release_lanes(now);
}

void Saver::release()
{
    bool text = mv_fx_ || mv_plan_ || mv_job_ || mv_wide_ || mv_card_.job || mv_card_old_.job || mv_ahead_.job;
    for (const MvSlot& m : mv_slot_)
        text = text || m.job;
    for (const MvSlot& m : mv_page_)
        text = text || m.job;
    if (!ground_ && !whole_ && !frame_ && !spare_ && !mv_laid_ && !text && window_.empty() && ar_.lanes.empty())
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
    bool held = !ar_.lanes.empty() || (!warmed_ && !window_.empty());
    if (collide_)
        collide_flush();
    ar_.lanes.clear();
    early_.clear();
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
    frame_gen_++;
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
    frame_gen_++;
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
    frame_gen_++;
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

[[gnu::section(".saverstart.ground_a")]]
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

uint32_t Saver::ground_under(int64_t now) const { return ground_a(now) < 256 ? under_ : palette(dark_scheme()).bg; }

int Saver::pair_f(int64_t now) const
{
    int64_t fade = ms(tok::motion_saverFade);
    if ((!paired() && !ramped()) || laid_at_ < 0)
        return 0;
    return fade > 0 ? (int)std::clamp<int64_t>((now - laid_at_) * 256 / fade, 0, 256) : 256;
}

int Saver::first_f(int64_t now) const
{
    int64_t fade = ms(tok::motion_saverFade);
    if (paired() || ramped() || leg_ != GLeg::None || !laid_ground() || fade <= 0 || laid_at_ < shown_at_ + fade)
        return 256;
    return (int)std::clamp<int64_t>((now - laid_at_) * 256 / fade, 0, 256);
}

void Saver::pair_a(int64_t now, int& a1, int& a2, int f) const
{
    int g = ground_a(now);
    if (f < 0 && !paired() && !ramped()) {
        a1 = g * first_f(now) >> 8;
        a2 = 0;
        return;
    }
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
    if (((paired() || ramped()) && pair_f(now) < 256) || first_f(now) < 256)
        return true;
    if (leg_ == GLeg::Landing)
        return now - leg_at_ < ms(tok::motion_backdropFade);
    if (leg_ != GLeg::Content)
        return false;
    int64_t z = leg_at_ >= 0 ? leg_at_ : start_at_ >= 0 && light_at_ >= 0 ? np_zoom() : -1;
    return z >= 0 && now < z + ms(tok::motion_npWakeContentDelay) + ms(tok::motion_npWakeContent);
}

[[gnu::section(".saverstart.grounded")]]
void Saver::grounded(int64_t now)
{
    if (!std::exchange(stepped_, false))
        return;
    Stage st = stage(now);
    bool content = start_at_ >= 0 &&
                   (st == Stage::Cut || (st == Stage::In && now < np_zoom() + ms(tok::motion_npWakeContentDelay)));
    leg_ = content ? GLeg::Content : GLeg::Landing;
    leg_at_ = content ? -1 : now;
    under_ = st == Stage::Scene || st == Stage::Whoosh || st == Stage::Gap ? palette(dark_scheme()).bg : tok::color_black;
}

[[gnu::section(".saverstart.lay_wanted")]]
bool Saver::lay_wanted(int64_t now) const
{
    if (board::kBackdropRows || mv_on_ || by_frame_ || by_whole_ || spare_ || lay_n_ > 0 || !visible(now) ||
        src_.expired())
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
    warmed_ = false;
}

void Saver::set_track(const std::string& title, const std::string& artist, const std::string& album, bool bluetooth)
{
    Scope scope(Fit::Kept, "saver");
    want_title_ = title;
    want_artist_ = artist;
    want_album_ = album;
    want_bluetooth_ = bluetooth;
    if (shown_ && !ar_.lanes.empty() && bluetooth == ar_.bluetooth)
        return;
    if (title == ar_.title && artist == ar_.artist && album == ar_.album && bluetooth == ar_.bluetooth)
        return;
    bool t = title != ar_.title, a = artist != ar_.artist, b = album != ar_.album;
    auto one = [&](Src x) {
        return (t && (x == Src::Title || x == Src::First)) || (a && x == Src::Artist) || (b && x == Src::Album);
    };
    auto uses = [&](const Spec& s) { return one(s.src) || one(s.src2); };
    ar_.title = title;
    ar_.artist = artist;
    ar_.album = album;
    ar_.bluetooth = bluetooth;
    for (Lane& l : ar_.lanes) {
        bool word = l.w[0].line >= 0 || l.w[1].line >= 0;
        if (word && l.t0 <= ar_.step_at)
            continue;
        if (word)
            l.w[0] = l.w[1] = Verse{};
        if (word || uses(*l.spec)) {
            l.span[0] = l.span[1] = Span{};
            lay_name(l);
            l.skip = l.skip || (l.spec->src != Src::Art && l.t.g.empty());
        }
    }
    if (shown_ && !ar_.lanes.empty() && cut_due_ < 0 && start_at_ < 0) {
        arrange(ar_.step_at);
        say_short(ar_.step_at);
    }
    full_ = true;
}

std::string Saver::time_text() const
{
    int64_t p = pos_read();
    return p < 0 ? std::string() : format_time(p);
}

void Saver::lay(Lane& l)
{
    prof::Scope sec(prof::SaverLaneLay);
    lay_gen_++;
    const Spec& sp = *l.spec;
    int copy = l.brk_copy;
    int64_t edge = l.brk_edge, start = l.brk_start;
    l.brk_copy = 0;
    l.brk_edge = l.brk_start = 0;
    l.time.clear();
    l.period = l.count = 0;
    l.half = l.two = false;
    l.ahead.clear();
    l.ahead_time.clear();
    l.ahead_cut = 0;
    if (sp.src == Src::Art) {
        int s = px(sp.size);
        l.t = Text{};
        l.t.ink1 = s;
        l.t.ink1_64 = s * 64;
        l.t.top = -(sp.tall && !turned(sp.angle) ? px(sp.tall) : s);
        return;
    }
    for (int part = 0; part < 2; part++)
        if (l.w[part].laid)
            reshape(l, part);
    bool timed = sp.src == Src::Time || sp.src2 == Src::Time;
    std::string tm = timed ? time_text() : std::string();
    int pen64 = compose(l, tm, l.t);
    read_marks(l);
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
        carry_break(l, copy, edge, start);
        return;
    }
    l.time = tm;
    Text next;
    l.ahead_time = format_time((pos_read() / 1000 + 1) * 1000);
    compose(l, l.ahead_time, next);
    l.ahead_cut = next.cut;
    l.ahead = std::move(next.g);
    carry_break(l, copy, edge, start);
}

void Saver::lay_name(Lane& l)
{
    bool kept = (l.w[0].shaped && !l.w[0].laid) || (l.w[1].shaped && !l.w[1].laid);
    if (l.spec->full && !kept)
        l.spec = l.spec->full;
    lay(l);
    if (kept)
        return;
    if (!l.spec->low || !l.marks || -(int64_t)l.marks * kOne < (int64_t)l.spec->high * l.t.st.px)
        return;
    l.spec = l.spec->low;
    lay(l);
}

void Saver::reshape(Lane& l, int part)
{
    Verse& w = l.w[part];
    TextStyle st = part_style(*l.spec, part, cjk_);
    uint32_t n = (uint32_t)w.s.size(), b0 = std::min(l.span[part].b0, n), b1 = std::min(l.span[part].b1, n);
    w.run = b1 > b0 ? fonts_.run(st, *verse_lay(w, st), b0, b1) : GlyphRun{};
    w.box.assign(w.run.g.size(), Rect{});
    for (size_t k = 0; k < w.run.g.size(); k++)
        if (!fonts_.glyph_box(w.run.g[k].face, st.px, (int)w.run.g[k].gid, w.box[k]))
            w.box[k] = {};
    w.led = !w.run.g.empty();
    w.lead = w.led ? w.box[0] : Rect{};
    w.lead64 = w.led ? w.run.g[0].x64 + w.run.g[0].dx64 : 0;
    w.drop = Drop{};
    w.cell.clear();
    w.cell_w64 = 0;
    if (part && l.spec->cells && st.saver && !w.run.g.empty()) {
        TextStyle ps = st;
        ps.saver = false;
        uint32_t e = b1 < n ? cluster_end(w.s, b1) : n;
        GlyphRun pv = fonts_.run(st, *verse_lay(w, st), b0, e);
        GlyphRun pp = w.paired ? fonts_.run(ps, *verse_lay(w, ps), b0, e) : GlyphRun{};
        pair_cells(pv, pp, w.run, 0, w.cell, w.cell_w64);
    }
}

bool Saver::pair_cells(const GlyphRun& pv, const GlyphRun& pp, const GlyphRun& run, uint32_t base,
                       std::vector<int>& cell, int& w64)
{
    cell.clear();
    w64 = 0;
    uint32_t at = base + (uint32_t)run.g[0].byte;
    size_t j0 = 0;
    while (j0 < pv.g.size() && pv.g[j0].byte != at)
        j0++;
    bool ok = pv.g.size() == pp.g.size() && j0 + run.g.size() <= pv.g.size();
    for (size_t k = 0; ok && k < pv.g.size(); k++)
        ok = pv.g[k].byte == pp.g[k].byte &&
             (k < j0 || k >= j0 + run.g.size() || pv.g[k].byte == base + (uint32_t)run.g[k - j0].byte);
    if (!ok) {
        cell_misses_++;
        fprintf(stderr, "funeos: saver %s album glyphs at byte %u do not pair with their plain cells\n", name(ar_.scene),
                at);
        return false;
    }
    auto adv = [](const GlyphRun& r, size_t k) {
        return (k + 1 < r.g.size() ? r.g[k + 1].x64 : r.width64) - r.g[k].x64;
    };
    cell.resize(run.g.size());
    for (size_t k = 0; k < run.g.size(); k++)
        cell[k] = pp.g[j0 + k].x64 - pp.g[j0].x64 + (adv(pp, j0 + k) - adv(pv, j0 + k)) / 2;
    size_t j1 = j0 + run.g.size();
    w64 = (j1 < pp.g.size() ? pp.g[j1].x64 : pp.width64) - pp.g[j0].x64;
    return true;
}

std::string Saver::src_text(const Lane& l, int part, const std::string& time) const
{
    if (l.w[part].line >= 0)
        return l.w[part].s;
    Src s = part ? l.spec->src2 : l.spec->src;
    return s == Src::Title    ? ar_.title
           : s == Src::Artist ? ar_.artist
           : s == Src::Album  ? ar_.album
           : s == Src::Time   ? time
           : s == Src::First  ? first_char(ar_.title)
                              : std::string();
}

const std::string& Saver::src_ref(const Lane& l, int part) const
{
    if (l.w[part].line >= 0)
        return l.w[part].s;
    Src s = part ? l.spec->src2 : l.spec->src;
    return s == Src::Title || s == Src::First ? ar_.title
           : s == Src::Artist                ? ar_.artist
           : s == Src::Album                 ? ar_.album
           : s == Src::Time                  ? l.time
                                             : kNoText;
}

int Saver::compose(const Lane& l, const std::string& time, Text& t)
{
    prof::Scope sec(prof::SaverCompose);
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
        std::vector<int> own_cell;
        const std::vector<int>* cell = nullptr;
        int cell_w64 = 0;
        if (part && sp.cells && t.st.saver && !run.g.empty()) {
            if (w.shaped) {
                if (w.cell.size() == run.g.size()) {
                    cell = &w.cell;
                    cell_w64 = w.cell_w64;
                }
            } else {
                TextStyle ps = st;
                ps.saver = false;
                std::string full = src_text(l, part, time);
                if (pair_cells(fonts_.run(st, full, Dir::Auto), fonts_.run(ps, full, Dir::Auto), run, b0, own_cell,
                               cell_w64))
                    cell = &own_cell;
            }
        }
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
            int x64 = cell ? (*cell)[k] : rg.x64;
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
        pen64 += time ? at64 : cell ? cell_w64 : run.width64;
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
    int64_t lift = sp.cap ? cap_top(l) : sp.top ? (int64_t)t.top * kOne : 0;
    int64_t oy = angle == 0 ? c - lift : angle == 90 ? H : H / 2 + (c * ny >> 16);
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
    l.dir = pen_dir(sp);
}

void Saver::take_strings()
{
    ar_.title = want_title_;
    ar_.artist = want_artist_;
    ar_.album = want_album_;
    ar_.bluetooth = want_bluetooth_;
}

void Saver::begin(int scene, int64_t at, bool first, int64_t now)
{
    prof::Scope sec(prof::SaverBegin);
    if (collide_)
        collide_flush();
    rows_.clear();
    bares_.clear();
    take_strings();
    ar_.words = want_words_;
    ar_.asked_at = -1;
    ar_.scene = scene;
    ar_.scene_at = at;
    ar_.gap = draw_gap(ar_.rng);
    ar_.latch_due = true;
    ar_.lanes.clear();
    ar_.cross_left = ar_.pack_passes = 0;
    ar_.wdelay = 0;
    skip_end_ = -1;
    keyed_ = false;
    uint64_t id = 0;
    {
        Art a = art_ ? art_() : Art{};
        ar_.gone = a.cover == Cover::None || a.cover == Cover::Failed;
        id = a.id;
    }
    for (const Spec& sp : specs())
        if (sp.scene == scene) {
            Lane l;
            l.spec = &sp;
            l.t0 = at + secs_ms(sp.in);
            l.out = scene_end();
            l.first = first;
            l.across = slot_of(l);
            l.gone = sp.src == Src::Art && ar_.gone;
            ar_.lanes.push_back(std::move(l));
        }
    lay_scene(now);
    if (!warming_)
        early_tiles(id);
}

void Saver::early_tiles(uint64_t id)
{
    int early = 0;
    size_t bytes = 0;
    for (Lane& l : ar_.lanes)
        for (auto& e : early_)
            if (e.first == l.spec && !l.gone && early_id_ == id) {
                l.job = std::move(e.second);
                early++;
                bytes += l.job->bytes;
            }
    early_.clear();
    for (size_t i = 0; i < ar_.lanes.size(); i++) {
        Lane& l = ar_.lanes[i];
        if (l.spec->src != Src::Art || l.skip || l.job || !held_for(i))
            continue;
        Cover c = make_tile(l);
        if (c == Cover::None || c == Cover::Failed)
            drop_tile(l);
        if (l.job) {
            early++;
            bytes += l.job->bytes;
        }
    }
    if (early)
        log_info("funeos: saver tiles early %s %d, %zu bytes\n", name(ar_.scene), early, bytes);
}

void Saver::lay_scene(int64_t now)
{
    ar_.read_p = mv_raw(now);
    ar_.read_at = now;
    ar_.read_run = run_ && run_();
    ar_.read = true;
    assign();
    for (Lane& l : ar_.lanes) {
        lay_name(l);
        l.across = slot_of(l);
        l.skip = l.gone || (l.spec->src != Src::Art && l.t.g.empty());
        if (!l.skip)
            place(l);
        if (turn_)
            look();
    }
    arrange(-kNever);
    fit();
    ar_.read = false;
    say_short(-kNever);
}

void Saver::lay_again(int64_t now)
{
    ar_.words = want_words_;
    for (Lane& l : ar_.lanes) {
        l.t0 = ar_.scene_at + secs_ms(l.spec->in);
        l.across = slot_of(l);
        l.span[0] = l.span[1] = Span{};
    }
    lay_scene(now);
}

void Saver::seek_words(int64_t at)
{
    seek(at, [at](Saver& s) {
        s.move_by(at - s.ar_.scene_at);
        s.lay_again(at);
    });
    search_->again = true;
}

void Saver::reword(int64_t now)
{
    if (sliced_) {
        if (!search_)
            seek_words(ar_.scene_at);
        return;
    }
    lay_again(now);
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

std::shared_ptr<const TextLayout> Saver::verse_lay(const Verse& w, const TextStyle& st)
{
    return fonts_.layout(st, w.s, Dir::Auto, 1);
}

bool Saver::shape_word(Verse& w, const Spec& sp, int part, std::string s, int line)
{
    TextStyle st = part_style(sp, part, cjk_);
    ar_.word_shapes++;
    w = Verse{};
    w.s = std::move(s);
    w.line = line;
    w.shaped = true;
    w.laid = true;
    w.paired = sp.cells && st.saver;
    if (ink_run(fonts_.run(st, *verse_lay(w, st), 0, w.s.size()), st.px))
        return true;
    w = Verse{};
    return false;
}

int Saver::ink_len(const Verse& w, const TextStyle& st, uint32_t b0, uint32_t b1)
{
    GlyphRun r = fonts_.run(st, *verse_lay(w, st), b0, b1);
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
    ar_.worded = false;
    ar_.start = -1;
    for (Lane& l : ar_.lanes) {
        l.w[0] = l.w[1] = Verse{};
        l.pieced = false;
    }
    const Words* w = ar_.words.get();
    ar_.start_pos =
        ar_.read_p >= 0 && ar_.read_run ? std::max<int64_t>(0, ar_.read_p + ar_.scene_at - ar_.read_at) : ar_.read_p;
    ar_.start = w ? start_line(*w, ar_.start_pos) : -1;
    if (ar_.start < 0)
        return;
    struct Slot {
        size_t lane;
        int part;
    };
    std::vector<Slot> slots;
    for (size_t i = 0; i < ar_.lanes.size(); i++)
        for (int k = 0; k < 2; k++) {
            const Spec& sp = *ar_.lanes[i].spec;
            int part = sp.speed >= 0 ? 1 - k : k;
            Src src = part ? sp.src2 : sp.src;
            if (src == Src::Title || src == Src::Artist || src == Src::Album)
                slots.push_back({i, part});
        }
    std::stable_sort(slots.begin(), slots.end(), [&](const Slot& a, const Slot& b) {
        return ar_.lanes[a.lane].spec->in < ar_.lanes[b.lane].spec->in;
    });
    int n = w->lines(), cur = ar_.start;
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
        if (turn_)
            look();
        Lane& l = ar_.lanes[sl.lane];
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
        ar_.worded = true;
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
    for (Lane& l : ar_.lanes) {
        if (l.spec->src != Src::First)
            continue;
        const Verse* echo = nullptr;
        fx near = 0;
        for (const Lane& k : ar_.lanes)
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
        for (Lane& l : ar_.lanes) {
            if (turn_)
                look();
            cut = piece_cut(l) || cut;
        }
        if (!cut)
            break;
        again();
    }
    for (Lane& l : ar_.lanes)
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
    if (l.pieced || l.skip || !w.laid || (sp.pieces < 2 && !alt && !once) || second_at(l) != kNever)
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
    for (Lane& l : ar_.lanes) {
        l.t0 = ar_.scene_at + secs_ms(l.spec->in);
        l.across = slot_of(l);
        l.skip = l.gone || (l.spec->src != Src::Art && l.t.g.empty());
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
            bool cl = !w.cell.empty();
            for (size_t k = 0; k < (size_t)cnt; k++)
                if (keep[k]) {
                    w.run.g[o] = w.run.g[k];
                    if (cl)
                        w.cell[o] = w.cell[k];
                    w.box[o++] = w.box[k];
                }
            w.run.g.resize(o);
            w.box.resize(o);
            if (cl)
                w.cell.resize(o);
            w.run.g.shrink_to_fit();
            w.box.shrink_to_fit();
            w.cell.shrink_to_fit();
            w.laid = false;
        }
        lay(l);
    }
    for (Verse& w : l.w)
        w.laid = false;
}

void Saver::arrange(int64_t from)
{
    prof::Scope sec(prof::SaverArrange);
    verdicts_.clear();
    paths_.clear();
    smalls_.clear();
    heads_.clear();
    clashes_ = ar_.lanes.size() <= Clashes::kLanes ? std::make_unique<Clashes>() : nullptr;
    std::fill(std::begin(chain_), std::end(chain_), 0);
    laid_steps_ += pair_steps_;
    pair_steps_ = 0;
    look_at_ = turn_ ? 0 : INT64_MAX;
    pair_cap_ = kPairSteps;
    int64_t ns = prof::mono_ns(), now = ar_.step_at;
    plog_.clear();
    int passes = 0;
    ar_.step_at = from > -kNever ? ar_.step_at : -kNever;
    int64_t p = pos_read(), len = scene_end() - ar_.scene_at;
    ar_.cross_left = 0;
    uint8_t moving = 0;
    for (size_t i = 0; i < ar_.lanes.size(); i++)
        moving |= (uint8_t)((ar_.lanes[i].t0 > from) << i);
    lane_gen_++;
    for (Lane& l : ar_.lanes) {
        l.arranged = false;
        l.slots &= (uint8_t)~moving;
        l.stuck &= (uint8_t)~moving;
        l.rows &= (uint8_t)~moving;
        l.bare &= (uint8_t)~moving;
        l.small &= (uint8_t)~moving;
        l.spent &= (uint8_t)~moving;
        l.late &= (uint8_t)~moving;
        l.caps &= (uint8_t)~moving;
    }
    for (Lane& l : ar_.lanes) {
        if (l.t0 <= from)
            continue;
        l.slots = l.stuck = l.rows = l.bare = l.small = l.spent = l.late = l.caps = 0;
        l.walk = 0;
        l.out = std::min(l.out, scene_end());
        const Spec& sp = *l.spec;
        if (from > -kNever) {
            l.t0 = std::max(ar_.scene_at + secs_ms(sp.in), from + 1);
            l.span[0] = l.span[1] = Span{};
            lay_name(l);
            l.across = slot_of(l);
            l.skip = l.gone || (sp.src != Src::Art && l.t.g.empty());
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
    auto marks = [&] {
        std::vector<int64_t> s;
        for (const Lane& l : ar_.lanes)
            s.insert(s.end(), {l.slots, l.stuck, l.rows, l.bare, l.small, l.late, l.walk});
        return s;
    };
    std::vector<Lane> whole;
    std::vector<Cross> wcross;
    bool wrewalk = false, ended = false;
    int64_t first = 0;
    for (int pass = 0; pass < 7; pass++) {
        pair_cap_ = pass ? kPairSteps : INT64_MAX;
        settled_ = pass > 0 && !rewalk_;
        closes_ = false;
        for (Lane& l : ar_.lanes)
            l.caps = 0;
        std::vector<int64_t> in = marks();
        int64_t ws = pair_steps_;
        pack(from);
        chain_[kChainWalk] += pair_steps_ - ws;
        for (Lane& l : ar_.lanes)
            if (l.t0 > from && !l.skip)
                place(l);
        schedule(from);
        passes++;
        first = pass ? first : pair_steps_;
        if (pair_steps_ >= pair_cap_) {
            for (size_t i = 0; i < ar_.lanes.size(); i++)
                whole[i].spent |= ar_.lanes[i].caps;
            ar_.lanes = std::move(whole);
            ar_.crosses = std::move(wcross);
            rewalk_ = wrewalk;
            ended = true;
            break;
        }
        int64_t copy = 0;
        for (const Lane& l : ar_.lanes)
            copy += (int64_t)l.t.g.size();
        bool done = (marks() == in && !closes_) || pass == 6;
        ended = !done && pair_steps_ + copy >= kPairSteps;
        if (done || ended)
            break;
        whole = ar_.lanes;
        wcross = ar_.crosses;
        wrewalk = rewalk_;
        pair_steps_ += copy;
        ar_.cross_left = 0;
        for (Lane& l : ar_.lanes) {
            if (l.t0 <= from)
                continue;
            l.t0 = std::max(ar_.scene_at + secs_ms(l.spec->in), from + 1);
            l.out = std::min(l.out, scene_end());
            l.across = slot_of(l);
            l.block = Blocker{};
            l.skip = l.gone || (l.spec->src != Src::Art && l.t.g.empty());
            if (!l.skip)
                place(l);
        }
    }
    ar_.step_at = now;
    if (ended || first >= kPairSteps)
        fprintf(stderr, "funeos: saver arrange cap %s budget at pass %d\n", name(ar_.scene), passes);
    for (const Lane& l : ar_.lanes)
        if (l.cross_cap && l.t0 > from && !l.skip)
            fprintf(stderr, "funeos: saver arrange cap %s cross move\n", l.spec->id);
    pair_cap_ = kPairSteps;
    for (size_t i = 0; i < ar_.lanes.size(); i++) {
        bool c = false;
        if (ar_.lanes[i].t0 > from || ar_.lanes[i].skip || ar_.lanes[i].out <= std::max(scene_end(), from))
            continue;
        if (pair_steps_ >= pair_cap_)
            fprintf(stderr, "funeos: saver arrange cap %s whoosh delay\n", ar_.lanes[i].spec->id);
        else
            out_wait((int)i, c, true);
    }
    pair_cap_ = INT64_MAX;
    nofit_ = 0;
    ar_.wdelay = 0;
    for (size_t i = 0; i < ar_.lanes.size(); i++) {
        Lane& l = ar_.lanes[i];
        l.spent |= rewalk_ ? l.fresh : 0;
        if (l.t0 > from)
            l.nofit = nofit(i, from, l.nofit_by);
        nofit_ += l.nofit;
        ar_.wdelay = l.skip ? ar_.wdelay : std::max(ar_.wdelay, l.out - scene_end());
    }
    clashes_.reset();
    if (!log_info_on())
        return;
    int held = 0, unfit = 0, walked = 0, stuck = 0, caps = 0;
    for (size_t i = 0; i < ar_.lanes.size(); i++) {
        held += !ar_.lanes[i].skip && lane_hold((int)i) > 0;
        unfit += ar_.lanes[i].unfit;
        walked += ar_.lanes[i].walk != 0;
        for (size_t j = i + 1; j < ar_.lanes.size(); j++) {
            stuck += ((ar_.lanes[i].stuck >> j) | (ar_.lanes[j].stuck >> i) | (ar_.lanes[i].rows >> j)) & 1;
            bool both = ar_.lanes[i].t0 <= from && ar_.lanes[j].t0 <= from;
            caps += ((ar_.lanes[i].caps >> j) | (ar_.lanes[j].caps >> i) | (both ? 0 : ar_.lanes[i].spent >> j)) & 1;
        }
    }
    log_info("funeos: saver arrange %s pair steps %lld of %lld (first pass %lld) in %d passes, holds %d, unfit %d, "
             "walked %d, short %d, nofit %d, cap %d, chain hold %lld whoosh %lld other %lld gap %lld move %lld walk "
             "%lld small %lld, %.1f ms\n",
             name(ar_.scene), (long long)pair_steps_, (long long)kPairSteps, (long long)first, passes, held, unfit,
             walked, stuck, nofit_, caps, (long long)chain_[kChainHold], (long long)chain_[kChainWhoosh],
             (long long)chain_[kChainOther], (long long)chain_[kChainGap], (long long)chain_[kChainMove],
             (long long)chain_[kChainWalk], (long long)chain_[kChainSmall], (prof::mono_ns() - ns) / 1e6);
    for (const Lane& l : ar_.lanes) {
        if (l.skip)
            continue;
        double r0 = 0, r1 = 0, at = pen_n(l);
        ink_rel(l, r0, r1);
        int64_t a = 0, b = 0;
        window(l, a, b);
        log_info("funeos: saver lane %s axis %d rep %d time %d band %.1f %.1f walk %.1f window %lld %lld\n", l.spec->id,
                 l.spec->angle, l.spec->repeat ? 1 : 0, time_lane(*l.spec) && !l.spec->repeat ? 1 : 0, at + r0,
                 at + r1, (l.spec->angle == 90 ? -1 : 1) * l.walk / 65536.0, (long long)(a - ar_.scene_at),
                 (long long)(b - ar_.scene_at));
    }
    for (const PairLog& p : plog_) {
        const char *y = ar_.lanes[(size_t)p.y].spec->id, *k = ar_.lanes[(size_t)p.k].spec->id;
        if (p.kind == 'w')
            log_info("funeos: saver pair %s by %s walked %.1f\n", y, k, p.v);
        else if (p.kind == 'h')
            log_info("funeos: saver pair %s by %s held %.0f\n", y, k, p.v);
        else if (p.kind == 'x')
            log_info("funeos: saver pair %s by %s moved %.1f\n", y, k, p.v);
        else if (p.kind == 'g')
            log_info("funeos: saver pair %s by %s gap %.0f\n", y, k, p.v);
        else if (p.kind == 'c') {
            const Lane &A = ar_.lanes[(size_t)p.y], &B = ar_.lanes[(size_t)p.k];
            bool bare = A.bare >> p.k & 1;
            Met m = pair_met(A, *path_at(A, bare, small_of(A, p.k)), *path_at(B, bare, small_of(B, p.y)));
            int ang = A.spec->angle;
            double met = std::max(m.hk, m.kh);
            if (!A.skip && !B.skip && met - slot_need(ang) < (turned(ang) ? std::sqrt(2.0) : 1) - 1e-6)
                log_info("funeos: saver pair %s by %s closed %.2f\n", y, k, met);
        }
        else
            log_info("funeos: saver pair %s by %s row\n", y, k);
    }
}

void Saver::note_pair(int y, int k, char kind, double v)
{
    auto own = [](char c) { return c == 'c' || c == 'x' || c == 'g' ? c : 0; };
    for (PairLog& p : plog_)
        if (((p.y == y && p.k == k) || (p.y == k && p.k == y)) && own(p.kind) == own(kind)) {
            p.kind = kind;
            p.v = kind == 'w' || kind == 'x' ? std::max(p.v, v) : kind == 'c' ? p.v : v;
            return;
        }
    plog_.push_back({y, k, kind, v});
}

void Saver::say_short(int64_t from)
{
    for (size_t i = 0; i < ar_.lanes.size(); i++) {
        Lane& A = ar_.lanes[i];
        for (size_t j = i + 1; j < ar_.lanes.size(); j++) {
            Lane& B = ar_.lanes[j];
            uint8_t ab = (uint8_t)(1u << j), ba = (uint8_t)(1u << i);
            bool cap = (A.caps & ab) || (B.caps & ba), spent = (A.spent & ab) != 0;
            if ((!cap && !spent) || (A.said & ab) || A.skip || B.skip || (A.t0 <= from && B.t0 <= from))
                continue;
            A.said |= ab;
            B.said |= ba;
            fprintf(stderr, "funeos: saver arrange cap %s by %s %s\n", A.spec->id, B.spec->id,
                    cap ? "pairs" : "passes");
        }
        uint8_t me = (uint8_t)(1u << i);
        if (A.nofit && A.t0 > from && !(A.said & me)) {
            A.said |= me;
            fprintf(stderr, "funeos: saver nofit %s by %s\n", A.spec->id,
                    A.nofit_by >= 0 ? ar_.lanes[(size_t)A.nofit_by].spec->id : "-");
        }
    }
}

bool Saver::short_by(size_t i, size_t j, int64_t from) const
{
    const Lane &l = ar_.lanes[i], &o = ar_.lanes[j];
    if (j == i || o.skip || !((l.stuck | l.rows) >> j & 1) || ((l.caps >> j | o.caps >> i) & 1))
        return false;
    int64_t a0, a1, b0, b1;
    window(l, a0, a1);
    window(o, b0, b1);
    if (keeps(i, j, a0, b0, from))
        return false;
    bool bare = l.bare >> j & 1;
    return pair_met(l, *path_at(l, bare, small_of(l, (int)j)), *path_at(o, bare, small_of(o, (int)i))).sym <
           slot_need(l.spec->angle) - 1e-9;
}

bool Saver::nofit(size_t i, int64_t from, int& by) const
{
    const Lane& l = ar_.lanes[i];
    by = l.block.lane;
    if (l.unfit)
        return true;
    for (size_t j = 0; j < ar_.lanes.size(); j++)
        if (!l.skip && short_by(i, j, from)) {
            by = (int)j;
            return true;
        }
    return false;
}

bool Saver::keeps(size_t x, size_t z, int64_t ax, int64_t az, int64_t from) const
{
    bool sx = ar_.lanes[x].t0 <= from, sz = ar_.lanes[z].t0 <= from;
    if (sx != sz)
        return sx;
    if (ax != az)
        return ax < az;
    return ar_.lanes[x].spec->in != ar_.lanes[z].spec->in ? ar_.lanes[x].spec->in < ar_.lanes[z].spec->in : x < z;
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

int64_t Saver::reach(const Lane& l, double target, bool strict, bool whoosh) const
{
    int s = l.spec->speed >= 0 ? 1 : -1;
    auto ok = [&](int64_t t) {
        double p = s * (double)along(l, t) / 65536.0;
        return strict ? p > target : p >= target;
    };
    int64_t lo = l.t0, hi = std::max(l.t0, l.out + (whoosh ? ms(tok::motion_saverWhoosh) : 0));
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
    glyphs_of(l, c, l.t.g, g0, g1);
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

void Saver::occupy(const Lane& l, double r0, double r1, double v0, double v1, double gap, std::vector<Seg>& out) const
{
    out.clear();
    if (l.skip || (l.spec->src != Src::Art && l.t.g.empty()))
        return;
    int n = l.count ? l.count : l.period ? 255 : 1;
    std::vector<std::pair<double, double>> runs;
    std::vector<Seg> segs;
    for (int c = 0; c < n; c++)
        if (!copy_occupy(l, c, r0, r1, v0, v1, gap, runs, segs))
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

bool Saver::copy_occupy(const Lane& l, int c, double r0, double r1, double v0, double v1, double gap,
                        std::vector<std::pair<double, double>>& runs, std::vector<Seg>& out) const
{
    int s = l.spec->speed >= 0 ? 1 : -1;
    occupy_copies_++;
    runs_of(l, c, v0 - gap, v1 + gap, runs);
    bool any = false;
    for (const std::pair<double, double>& e : runs) {
        double lo = s > 0 ? r0 - gap - e.second : e.first - r1 - gap;
        double hi = s > 0 ? r1 + gap - e.first : e.second - r0 + gap;
        int64_t a = reach(l, lo, true, true);
        if (a == kNever)
            continue;
        any = true;
        int64_t b = reach(l, hi, false, true);
        b = b == kNever ? l.out + ms(tok::motion_saverWhoosh) : b;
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

int64_t Saver::hold_cap(const Lane& l, int64_t at) const
{
    int64_t last = latest(l);
    double v = std::abs(px_of(l.spec->speed));
    int n = (int)l.t.g.size(), s = l.spec->speed >= 0 ? 1 : -1;
    bool art = l.spec->src == Src::Art;
    if (v <= 0 || (!art && !n))
        return last - at;
    size_t li = (size_t)(&l - ar_.lanes.data());
    if (li < ar_.lanes.size() && heads_.size() < ar_.lanes.size())
        heads_.resize(ar_.lanes.size());
    Head h{(int64_t)lay_gen_, s > 0 ? 0.0 : (double)l.t.ink1, (double)l.t.top, (double)l.t.bottom};
    if (li < ar_.lanes.size() && heads_[li].gen == h.gen) {
        h = heads_[li];
    } else {
        bool ink = false;
        for (int i = 0; i < n && !art; i++) {
            int k = s > 0 ? n - 1 - i : i, x0 = 0, x1 = 0;
            const G& g = l.t.g[(size_t)k];
            if (!g.box.empty()) {
                glyph_span(l, k, x0, x1);
                h.w = !ink ? (s > 0 ? x0 : x1) : s > 0 ? std::min<double>(h.w, x0) : std::max<double>(h.w, x1);
                h.r0 = !ink ? g.oy + g.box.y0 : std::min<double>(h.r0, g.oy + g.box.y0);
                h.r1 = !ink ? g.oy + g.box.y1 : std::max<double>(h.r1, g.oy + g.box.y1);
                ink = true;
            }
            if (ink && boundary(l, l.t.g, l.t.cut, s > 0 ? k : k + 1, true))
                break;
        }
        if (li < ar_.lanes.size())
            heads_[li] = h;
    }
    double w = h.w, r0 = h.r0, r1 = h.r1;
    Poly8 p = normal_poly(l.spec->angle);
    Axes f = axes_of(l.spec->angle, 0, 0);
    double cu = f.u(l.ox / 65536.0, l.oy / 65536.0), cv = f.v(l.ox / 65536.0, l.oy / 65536.0);
    double pv0 = 1e18, pv1 = -1e18, edge = s > 0 ? -1e18 : 1e18;
    for (size_t i = 0; i < p.size(); i++) {
        pv0 = std::min(pv0, p[i].second);
        pv1 = std::max(pv1, p[i].second);
    }
    if (pv0 > pv1)
        return last - at;
    for (double r : {std::clamp(r0 + cv, pv0, pv1), std::clamp(r1 + cv, pv0, pv1)}) {
        double a0 = 0, a1 = 0;
        if (chord_ends(p, r, a0, a1))
            edge = s > 0 ? std::max(edge, a0) : std::min(edge, a1);
    }
    if (std::abs(edge) >= 1e17)
        return last - at;
    double go = s * (edge - cu - l.u0 / 65536.0 - w);
    int64_t word = scene_end() - (int64_t)std::ceil(std::max(0.0, go) / v * 1000);
    return std::max(last, word) - at;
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

int Saver::anchor() const
{
    bool diag = false;
    for (const Lane& l : ar_.lanes)
        diag = diag || (!l.skip && turned(l.spec->angle));
    int a = -1;
    for (size_t i = 0; i < ar_.lanes.size(); i++) {
        const Spec& sp = *ar_.lanes[i].spec;
        if (ar_.lanes[i].skip || sp.src == Src::Art || sp.angle == 90 || turned(sp.angle) != diag)
            continue;
        if (a < 0) {
            a = (int)i;
            continue;
        }
        const Spec& as = *ar_.lanes[(size_t)a].spec;
        bool g = full_size(sp) >= tok::saverGiantCjk, ag = full_size(as) >= tok::saverGiantCjk;
        if (diag ? !ag && (g || full_size(sp) > full_size(as)) : full_size(sp) > full_size(as))
            a = (int)i;
    }
    return a;
}

void Saver::pack(int64_t from)
{
    size_t n = ar_.lanes.size();
    std::vector<int64_t> tn(n);
    auto text = [&](size_t i) { return ar_.lanes[i].spec->src != Src::Art; };
    auto moves = [&](size_t i) { return !ar_.lanes[i].skip && ar_.lanes[i].t0 > from; };
    for (size_t i = 0; i < n; i++) {
        tn[i] = slot_of(ar_.lanes[i]);
        if (moves(i))
            ar_.lanes[i].across = tn[i] + ar_.lanes[i].walk;
    }
    std::vector<size_t> up;
    for (size_t i = 0; i < n; i++)
        if (!ar_.lanes[i].skip && ar_.lanes[i].spec->angle == 90 && text(i))
            up.push_back(i);
    std::sort(up.begin(), up.end(), [&](size_t x, size_t y) { return tn[x] != tn[y] ? tn[x] < tn[y] : x < y; });
    if (up.size() >= 2 && moves(up[1])) {
        const Lane& I = ar_.lanes[up[0]];
        Lane& O = ar_.lanes[up[1]];
        int64_t gap = O.across - I.across + (int64_t)(I.t.top - O.t.bottom) * kOne;
        if (gap < kOne)
            O.across += kOne - gap;
    }
    walk(from);
    int a = anchor();
    if (a < 0 || !turned(ar_.lanes[(size_t)a].spec->angle))
        return;
    int axis = ar_.lanes[(size_t)a].spec->angle;
    int64_t lim = (int64_t)((kPortraitW + kPortraitH) / (2 * std::sqrt(2.0)) * kOne);
    auto nominal = [&](size_t i, int64_t& t, int64_t& b) {
        const Lane& L = ar_.lanes[i];
        int64_t base = L.across - (L.spec->top ? (int64_t)L.t.top * kOne : 0);
        t = base + cap_top(L);
        b = base;
        if (!text(i) || full_size(*L.spec) < tok::saverGiantCjk || !L.walk)
            return;
        auto past = [&](int64_t x) { return std::max<int64_t>(0, x); };
        b -= past(past(b - lim) - past(b - L.walk - lim));
        t += past(past(-lim - t) - past(-lim - t + L.walk));
    };
    int64_t lo = 0, hi = 0, sh = 0, tlo = 0, thi = 0;
    bool any = false, seen = false, fixed = false;
    for (size_t i = 0; i < n; i++) {
        if (ar_.lanes[i].skip || ar_.lanes[i].spec->angle != axis)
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
    sh = (sh > 0 ? 1 : -1) * (std::abs(sh) / kRoot2) * kRoot2;
    for (size_t i = 0; i < n && sh; i++)
        if (!ar_.lanes[i].skip && ar_.lanes[i].spec->angle == axis)
            ar_.lanes[i].across += sh;
}

int64_t Saver::cap_top(const Lane& l) const
{
    if (l.spec->src == Src::Art)
        return (int64_t)l.t.top * kOne;
    bool digits = full_size(*l.spec) == tok::saverDigits || full_size(*l.spec) == tok::saverGiantDigits;
    TextStyle st = part_style(*l.spec, digits && l.spec->src2 == Src::Time ? 1 : 0, cjk_);
    GlyphRun h = fonts_.run(st, digits || l.spec->src == Src::Time ? "0" : "H", Dir::Auto);
    int y0 = 0, y1 = 0;
    if (!h.g.empty() && fonts_.glyph_vbox(h.g[0].face, st.px, (int)h.g[0].gid, y0, y1))
        return (int64_t)y0 * 1024;
    return (int64_t)l.t.top * kOne;
}

void Saver::ink_rel(const Lane& l, double& r0, double& r1) const
{
    int angle = l.spec->angle, sy = angle > 0 ? 1 : -1;
    Axes f = axes_of(angle, 0, 0);
    r0 = 1e18;
    r1 = -1e18;
    auto put = [&](Pt o, const Rect& b) {
        for (auto [x, y] : {std::pair<int, int>{b.x0, b.y0}, {b.x1, b.y0}, {b.x1, b.y1}, {b.x0, b.y1}}) {
            double px = o.x, py = o.y;
            if (angle == 0) {
                px += x;
                py += y;
            } else if (angle == 90) {
                px += y;
                py -= x;
            } else {
                px += (x - sy * y) * (kR / 65536.0);
                py += (sy * x + y) * (kR / 65536.0);
            }
            double n = f.v(px, py);
            r0 = std::min(r0, n);
            r1 = std::max(r1, n);
        }
    };
    if (l.spec->src == Src::Art) {
        put({0, 0}, Rect{0, l.t.top, l.t.ink1, 0});
        return;
    }
    int64_t span = (travel(l, l.out - l.t0) + l.umax - l.umin) / 65536;
    int copies = !turned(angle) || !l.period ? 1 : l.count ? l.count : (int)std::min<int64_t>(255, span / l.period + 1);
    for (int c = 0; c < copies; c++)
        for (const std::vector<G>* v : {&l.t.g, &l.ahead})
            for (const G& g : *v)
                if (!g.box.empty())
                    put(origin(l, {0, 0}, g, c), g.box);
}

double Saver::pen_n(const Lane& l) const { return axes_of(l.spec->angle, 0, 0).v(l.rest.x, l.rest.y); }

double Saver::guard_room(const Lane& l, double b0, double b1, int dir) const
{
    const Spec& sp = *l.spec;
    Poly8 p = normal_poly(sp.angle);
    double e0 = 1e18, e1 = -1e18;
    for (size_t i = 0; i < p.size(); i++) {
        e0 = std::min(e0, p[i].second);
        e1 = std::max(e1, p[i].second);
    }
    double t = (sp.angle == 90 ? -1 : 1) * l.walk / 65536.0, t0 = b0 - t, t1 = b1 - t;
    bool giant = sp.src != Src::Art && full_size(sp) >= tok::saverGiantCjk;
    auto cut = [&](double a, double b) { return std::max(0.0, e0 - a) + std::max(0.0, b - e1); };
    auto in = [&](double a, double b) { return std::max(0.0, std::min(b, e1) - std::max(a, e0)); };
    auto outer = [&](double a, double b) { return chord_at(p, a + b < e0 + e1 ? a : b); };
    double wide = sp.src == Src::Art ? l.t.ink1 : 0;
    for (const G& g : l.t.g)
        wide = std::max(wide, (double)(g.box.x1 - g.box.x0));
    double most = cut(t0, t1), floor = std::min(wide, outer(t0, t1)), half = in(t0, t1) / 2;
    auto ok = [&](double d) {
        double a = b0 + dir * d, b = b1 + dir * d;
        if (giant)
            return in(a, b) >= half - 1e-6;
        return cut(a, b) <= most + 1e-6 && (!turned(sp.angle) || outer(a, b) >= floor - 1e-6);
    };
    if (!ok(0))
        return 0;
    double lo = 0, hi = e1 - e0;
    if (ok(hi))
        return hi;
    for (int i = 0; i < 24; i++) {
        double m = (lo + hi) / 2;
        (ok(m) ? lo : hi) = m;
    }
    return lo;
}

int64_t Saver::cross_move(int y, int64_t from, const std::function<int64_t()>& at)
{
    Lane& Y = ar_.lanes[(size_t)y];
    const Spec& sp = *Y.spec;
    if (Y.skip || Y.t0 <= from || sp.fixed)
        return kNever;
    int sg = sp.angle == 90 ? -1 : 1;
    double q = turned(sp.angle) ? 1 / std::sqrt(2.0) : 1, r0 = 0, r1 = 0, n = pen_n(Y);
    ink_rel(Y, r0, r1);
    int top[2] = {(int)std::floor(guard_room(Y, n + r0, n + r1, -1) / q + 1e-9),
                  (int)std::floor(guard_room(Y, n + r0, n + r1, 1) / q + 1e-9)};
    int64_t across = Y.across, walked = Y.walk, t0 = Y.t0, lim = std::min(pair_cap_, pair_steps_ + kSkipSteps);
    auto put = [&](int dir, int k) {
        int64_t da = (int64_t)std::llround(sg * dir * k * q * 65536);
        Y.across = across + da;
        Y.walk = walked + da;
        Y.t0 = t0;
        place(Y);
        int64_t d = Y.skip ? kNever : at();
        Y.skip = false;
        return d;
    };
    int bk = 0, bdir = 0, s = (int)std::max(1.0, std::floor((r1 - r0) / q + 1e-9));
    bool left = false, far[2] = {false, false};
    auto least = [&](int dir, int lo, int hi) {
        while (hi - lo > 1 && pair_steps_ < lim) {
            int m = lo + (hi - lo) / 2;
            (put(dir, m) != kNever ? hi : lo) = m;
        }
        left = hi - lo > 1;
        bk = hi;
        bdir = dir;
    };
    for (int dir = -1; dir <= 1 && !left; dir += 2) {
        int hi = bk ? std::min(top[dir > 0], bk - 1) : top[dir > 0];
        if (hi < 1)
            continue;
        left = pair_steps_ >= lim;
        far[dir > 0] = !left && put(dir, hi) == kNever;
        if (!left && !far[dir > 0])
            least(dir, 0, hi);
    }
    for (int k = s; !bk && !left && k <= std::max(top[0], top[1]); k += s)
        for (int dir = -1; dir <= 1 && !left; dir += 2) {
            int i = dir > 0, hi = std::min(top[i], bk ? std::min(k, bk - 1) : k);
            if (hi <= k - s || (far[i] && hi == top[i]))
                continue;
            left = pair_steps_ >= lim;
            if (!left && put(dir, hi) != kNever)
                least(dir, k - s, hi);
        }
    if (bk) {
        int64_t d = put(bdir, bk);
        if (d != kNever)
            return d;
        left = true;
    }
    Y.across = across;
    Y.walk = walked;
    Y.t0 = t0;
    place(Y);
    if (left) {
        Y.capped = Y.cross_cap = true;
        if (has(Y.block.lane)) {
            Y.caps |= (uint8_t)(1u << Y.block.lane);
            ar_.lanes[(size_t)Y.block.lane].caps |= (uint8_t)(1u << y);
        }
    }
    return kNever;
}

void Saver::walk(int64_t from)
{
    size_t n = ar_.lanes.size();
    auto live = [&](size_t i) {
        const Lane& l = ar_.lanes[i];
        return !l.skip && (l.spec->src == Src::Art || !l.t.g.empty());
    };
    auto fixed = [&](size_t i) { return ar_.lanes[i].t0 <= from || ar_.lanes[i].spec->fixed; };
    auto once = [&](size_t i) { return ar_.lanes[i].spec->src == Src::Art || !ar_.lanes[i].spec->repeat; };
    std::vector<int64_t> wa(n), wb(n);
    std::vector<double> r0(n), r1(n), at(n);
    using Mat = std::vector<std::vector<double>>;
    std::vector<std::shared_ptr<const Path>> path(n);
    Mat em(n, std::vector<double>(n, 1e18));
    bool minor = ar_.scene == H || ar_.scene == E || ar_.scene == M || ar_.scene == N;
    for (size_t i = 0; i < n; i++)
        window(ar_.lanes[i], wa[i], wb[i]);
    auto meet = [&](size_t a, size_t b) { return em[a][b] < 1e17 || em[b][a] < 1e17; };
    auto strict = [&](size_t a, size_t b) { return wa[a] < wb[b] && wa[b] < wb[a]; };
    int a = anchor();
    for (int axis : {0, 45, -45, 90}) {
        std::vector<size_t> on;
        bool marked = false;
        for (size_t i = 0; i < n; i++)
            if (live(i) && ar_.lanes[i].spec->angle == axis) {
                on.push_back(i);
                marked = marked || ar_.lanes[i].slots;
            }
        if (on.size() < 2)
            continue;
        double need = slot_need(axis), q = turned(axis) ? 1 / std::sqrt(2.0) : 1, pq = turned(axis) ? 2 * q : q,
               reach = px_of(tok::saverFitReach);
        int sg = axis == 90 ? -1 : 1;
        for (size_t i : on) {
            if (ar_.lanes[i].t0 > from)
                place(ar_.lanes[i]);
            ink_rel(ar_.lanes[i], r0[i], r1[i]);
            at[i] = pen_n(ar_.lanes[i]);
            path[i] = path_at(ar_.lanes[i]);
        }
        auto mets = [&](size_t j, size_t k) {
            bool bare = ar_.lanes[j].bare >> k & 1, view = bare || (ar_.lanes[j].small >> k & 1);
            Met m = view ? pair_met(ar_.lanes[j], *path_at(ar_.lanes[j], bare, small_of(ar_.lanes[j], (int)k)),
                                    *path_at(ar_.lanes[k], bare, small_of(ar_.lanes[k], (int)j)))
                         : pair_met(ar_.lanes[j], *path[j], *path[k]);
            if (m.capped) {
                ar_.lanes[j].caps |= (uint8_t)(1u << k);
                ar_.lanes[k].caps |= (uint8_t)(1u << j);
            }
            em[j][k] = m.hk < 1e17 ? m.hk - at[k] + at[j] : 1e18;
            em[k][j] = m.kh < 1e17 ? m.kh - at[j] + at[k] : 1e18;
        };
        auto solve = [&](size_t j) {
            for (size_t k : on)
                if (k != j)
                    mets(j, k);
        };
        for (size_t i : on)
            for (size_t k : on)
                if (i < k)
                    mets(i, k);
        if (pair_steps_ >= pair_cap_)
            continue;
        auto dd = [&](size_t j, size_t k, const std::vector<double>& p, const Mat& m) {
            return m[j][k] < 1e17 ? p[k] - p[j] + m[j][k] : 1e18;
        };
        auto lo = [&](size_t i) { return at[i] + r0[i]; };
        auto hi = [&](size_t i) { return at[i] + r1[i]; };
        auto mid = [&](size_t i) { return (lo(i) + hi(i)) / 2; };
        auto fits = [&](size_t x, size_t z) {
            double e = std::max(dd(x, z, at, em), dd(z, x, at, em)) - need;
            return strict(x, z) && !ar_.lanes[x].spec->spaced && !ar_.lanes[z].spec->spaced && e >= pq - 1e-9 &&
                   e <= reach + 1e-9;
        };
        bool fit = false;
        for (size_t x : on)
            for (size_t z : on)
                fit = fit || (x < z && fits(x, z));
        closes_ = closes_ || (fit && !settled_);
        if (!marked && !(fit && settled_))
            continue;
        size_t st = on[0];
        if (a >= 0 && ar_.lanes[(size_t)a].spec->angle == axis)
            st = (size_t)a;
        else
            for (size_t i : on)
                if (full_size(*ar_.lanes[i].spec) > full_size(*ar_.lanes[st].spec))
                    st = i;
        std::vector<std::pair<size_t, size_t>> pairs;
        for (size_t x : on)
            for (size_t z : on)
                if (x < z && (ar_.lanes[x].slots >> z & 1))
                    pairs.push_back({x, z});
        auto key = [&](const std::pair<size_t, size_t>& p) {
            double c = mid(st), d = std::min(std::abs(mid(p.first) - c), std::abs(mid(p.second) - c));
            return std::make_pair((mid(p.first) + mid(p.second)) / 2 > c, d);
        };
        std::stable_sort(pairs.begin(), pairs.end(), [&](const auto& x, const auto& y) { return key(x) < key(y); });
        auto shift = [&](size_t j, int dir, double d) {
            int64_t da = (int64_t)std::llround(sg * dir * std::ceil(d / q - 1e-9) * q * 65536);
            Lane& L = ar_.lanes[j];
            L.across += da;
            L.walk += da;
            place(L);
            at[j] = pen_n(L);
            if (turned(axis)) {
                path[j] = path_at(L);
                solve(j);
            }
            return !L.skip;
        };
        auto undo = [&](const std::vector<int64_t>& was, const std::vector<int64_t>& wwas, const Mat& eo,
                        const std::vector<std::shared_ptr<const Path>>& po) {
            for (size_t i : on)
                if (ar_.lanes[i].t0 > from) {
                    ar_.lanes[i].across = was[i];
                    ar_.lanes[i].walk = wwas[i];
                    ar_.lanes[i].skip = false;
                    place(ar_.lanes[i]);
                    at[i] = pen_n(ar_.lanes[i]);
                }
            em = eo;
            path = po;
        };
        auto short_of = [&](size_t h, size_t f) {
            if (minor && !(ar_.lanes[h].bare >> f & 1)) {
                ar_.lanes[h].bare |= (uint8_t)(1u << f);
                ar_.lanes[f].bare |= (uint8_t)(1u << h);
                mets(h, f);
                return true;
            }
            ar_.lanes[h].stuck |= (uint8_t)(1u << f);
            ar_.lanes[f].stuck |= (uint8_t)(1u << h);
            return false;
        };
        bool spent = false;
        for (size_t pi = 0; pi < pairs.size(); pi++) {
            if (spent || pair_steps_ >= pair_cap_)
                break;
            const std::pair<size_t, size_t> pr = pairs[pi];
            size_t h = mid(pr.first) <= mid(pr.second) ? pr.first : pr.second, f = h == pr.first ? pr.second : pr.first;
            double s = need - dd(h, f, at, em);
            if (s <= 1e-9)
                continue;
            double room[2][8];
            for (size_t i : on)
                for (int k = 0; k < 2; k++)
                    room[k][i] = guard_room(ar_.lanes[i], lo(i), hi(i), k ? 1 : -1);
            auto push = [&](size_t p, int dir, double d, std::vector<double>& m, std::vector<size_t>& by) {
                m.assign(n, 0);
                by.assign(n, p);
                m[p] = d;
                for (bool more = d > 0; more;) {
                    more = false;
                    for (size_t j : on)
                        for (size_t k : on) {
                            double slack = (dir < 0 ? dd(k, j, at, em) : dd(j, k, at, em)) - need;
                            if (k == j || m[j] <= 0 || slack < -1e-9 || !meet(j, k) || m[j] - slack <= m[k] + 1e-9)
                                continue;
                            m[k] = m[j] - slack;
                            by[k] = j;
                            more = true;
                        }
                }
                for (size_t j : on)
                    if (m[j] > 1e-9 && (fixed(j) || m[j] > room[dir > 0][j] + 1e-9))
                        return false;
                return true;
            };
            std::vector<double> mh, mf;
            std::vector<size_t> bh, bf;
            int k = (int)std::ceil(s / q - 1e-9);
            auto most = [&](size_t p, int dir) {
                if (push(p, dir, k * q, mh, bh))
                    return k * q;
                double l = 0, u = k * q;
                for (int i = 0; i < 24; i++) {
                    double m = (l + u) / 2;
                    (push(p, dir, m, mh, bh) ? l : u) = m;
                }
                return l;
            };
            int xh = std::min(k, (int)std::floor(most(h, -1) / q + 1e-9));
            int xl = std::max(0, k - (int)std::floor(most(f, 1) / q + 1e-9));
            if (xl > xh) {
                if (short_of(h, f))
                    pi--;
                continue;
            }
            std::vector<int> cand{xl, xh};
            auto joins = [&](size_t p, int dir, double d, bool head) {
                push(p, dir, d, mh, bh);
                for (size_t j : on)
                    if (mh[j] > 1e-9)
                        for (int e : {(int)std::floor((d - mh[j]) / q), (int)std::floor((d - mh[j]) / q) + 1}) {
                            int x = head ? e : k - e;
                            if (x >= xl && x <= xh)
                                cand.push_back(x);
                        }
            };
            joins(h, -1, xh * q, true);
            joins(f, 1, (k - xl) * q, false);
            bool away = mid(st) <= mid(h);
            int best = -1, bo = 0;
            double bm = 0;
            for (int x : cand) {
                push(h, -1, x * q, mh, bh);
                push(f, 1, (k - x) * q, mf, bf);
                int o = 0;
                double t = 0;
                for (size_t j : on) {
                    o += (mh[j] > 1e-9 || mf[j] > 1e-9) && once(j);
                    t += mh[j] + mf[j];
                }
                bool tie = t < bm + 1e-9 && (away ? x < best : x > best);
                if (best < 0 || o < bo || (o == bo && (t < bm - 1e-9 || tie))) {
                    best = x;
                    bo = o;
                    bm = t;
                }
            }
            std::vector<int64_t> was(n), wwas(n);
            Mat eo(em);
            std::vector<std::shared_ptr<const Path>> po(path);
            for (size_t i : on) {
                was[i] = ar_.lanes[i].across;
                wwas[i] = ar_.lanes[i].walk;
            }
            push(h, -1, best * q, mh, bh);
            push(f, 1, (k - best) * q, mf, bf);
            bool ok = true;
            std::vector<std::pair<size_t, size_t>> pushed;
            for (size_t j : on) {
                if (mh[j] > 1e-9)
                    ok = shift(j, -1, mh[j]) && ok;
                if (mf[j] > 1e-9)
                    ok = shift(j, 1, mf[j]) && ok;
                size_t p = mh[j] > 1e-9 ? bh[j] : bf[j];
                if ((mh[j] > 1e-9 || mf[j] > 1e-9) && p != j)
                    pushed.push_back({j, p});
            }
            for (int t = 0; ok && t < 2 && dd(h, f, at, em) < need - 1e-6; t++) {
                for (size_t i : on)
                    for (int e = 0; e < 2; e++)
                        room[e][i] = guard_room(ar_.lanes[i], lo(i), hi(i), e ? 1 : -1);
                bool up = best > 0 ? push(h, -1, q, mh, bh) : !push(f, 1, q, mf, bf) && push(h, -1, q, mh, bh);
                if (!up && !push(f, 1, q, mf, bf)) {
                    ok = false;
                    break;
                }
                for (size_t j : on)
                    if ((up ? mh : mf)[j] > 1e-9) {
                        ok = shift(j, up ? -1 : 1, (up ? mh : mf)[j]) && ok;
                        size_t p = (up ? bh : bf)[j];
                        if (p != j)
                            pushed.push_back({j, p});
                    }
            }
            if (pair_steps_ >= pair_cap_) {
                undo(was, wwas, eo, po);
                spent = true;
                continue;
            }
            if (!ok || dd(h, f, at, em) < need - 1e-6) {
                undo(was, wwas, eo, po);
                if (short_of(h, f))
                    pi--;
                continue;
            }
            for (const std::pair<size_t, size_t>& e : pushed) {
                ar_.lanes[e.first].slots |= (uint8_t)(1u << e.second);
                ar_.lanes[e.second].slots |= (uint8_t)(1u << e.first);
            }
            note_pair((int)h, (int)f, 'w', dd(h, f, at, em) + s - need);
        }
        std::vector<std::pair<size_t, size_t>> tight;
        for (size_t x : on)
            for (size_t z : on)
                if (x < z && strict(x, z))
                    tight.push_back({x, z});
        std::stable_sort(tight.begin(), tight.end(), [&](const auto& x, const auto& y) { return key(x) < key(y); });
        auto gap = [&](size_t x, size_t z, const std::vector<double>& p, const Mat& m) {
            bool below = p[x] + (r0[x] + r1[x]) / 2 <= p[z] + (r0[z] + r1[z]) / 2;
            return below ? dd(x, z, p, m) : dd(z, x, p, m);
        };
        for (const std::pair<size_t, size_t>& pr : tight) {
            if (spent || pair_steps_ >= pair_cap_)
                break;
            size_t h = mid(pr.first) <= mid(pr.second) ? pr.first : pr.second, f = h == pr.first ? pr.second : pr.first;
            double over = dd(h, f, at, em) - need;
            if (over > 1e17)
                continue;
            int c = (int)std::floor(over / pq + 1e-9);
            bool kept = ar_.lanes[h].spec->spaced || ar_.lanes[f].spec->spaced;
            if (c < 1 || kept || (!(ar_.lanes[h].slots >> f & 1) && !fits(h, f)))
                continue;
            if (!settled_) {
                closes_ = true;
                continue;
            }
            double room[2][8];
            for (size_t i : on)
                for (int e = 0; e < 2; e++)
                    room[e][i] = guard_room(ar_.lanes[i], lo(i), hi(i), e ? 1 : -1);
            auto drag = [&](size_t p, int dir, std::vector<double>& m, int& o, double& t) {
                m.assign(n, 0);
                m[p] = c * pq;
                for (bool more = true; more;) {
                    more = false;
                    for (size_t j : on)
                        for (size_t k : on) {
                            if (k == j || m[j] <= 0 || !meet(j, k))
                                continue;
                            double ahead = (dir < 0 ? dd(k, j, at, em) : dd(j, k, at, em)) - need;
                            double behind = (dir < 0 ? dd(j, k, at, em) : dd(k, j, at, em)) - need;
                            bool row = (ar_.lanes[j].rows >> k & 1) && strict(j, k) &&
                                       std::min(hi(j), hi(k)) > std::max(lo(j), lo(k));
                            double w = ahead >= -1e-9 ? std::ceil((m[j] - ahead) / pq - 1e-9) * pq
                                       : (behind >= -1e-9 && behind < pq - 1e-9) || row ? m[j]
                                                                                         : 0;
                            if (w <= m[k] + 1e-9)
                                continue;
                            m[k] = w;
                            more = true;
                        }
                }
                std::vector<double> to(at);
                for (size_t j : on)
                    to[j] += dir * m[j];
                o = 0;
                t = 0;
                for (size_t j : on) {
                    if (m[j] <= 1e-9)
                        continue;
                    if (j == (p == h ? f : h) || fixed(j) || m[j] > room[dir > 0][j] + 1e-9)
                        return false;
                    for (size_t k : on)
                        if (k != j && strict(j, k) && gap(j, k, at, em) < need - 1e-9 &&
                            gap(j, k, to, em) < gap(j, k, at, em) - 1e-9)
                            return false;
                    o += once(j);
                    t += m[j];
                    for (size_t k : on)
                        if (m[k] <= 1e-9 && strict(j, k) && gap(j, k, at, em) >= need - 1e-9 &&
                            gap(j, k, at, em) < 1e17)
                            t += std::max(0.0, gap(j, k, to, em) - gap(j, k, at, em));
                }
                return true;
            };
            std::vector<double> mh, mf;
            int oh = 0, of = 0;
            double th = 0, tf = 0;
            bool okh = drag(h, 1, mh, oh, th), okf = drag(f, -1, mf, of, tf);
            if (!okh && !okf)
                continue;
            bool away = mid(st) <= mid(h);
            bool up = okh && (!okf || oh < of || (oh == of && (th < tf - 1e-9 || (th <= tf + 1e-9 && !away))));
            const std::vector<double>& m = up ? mh : mf;
            std::vector<int64_t> was(n), wwas(n);
            std::vector<double> old(at);
            Mat eo(em);
            std::vector<std::shared_ptr<const Path>> po(path);
            for (size_t i : on) {
                was[i] = ar_.lanes[i].across;
                wwas[i] = ar_.lanes[i].walk;
            }
            bool ok = true;
            for (size_t j : on)
                if (m[j] > 1e-9)
                    ok = shift(j, up ? 1 : -1, m[j]) && ok;
            double g = dd(h, f, at, em);
            ok = ok && g >= need - 1e-6 && g < need + pq - 1e-6;
            for (size_t j : on)
                for (size_t k : on)
                    if (ok && k != j && m[j] > 1e-9 && (meet(j, k) || eo[j][k] < 1e17 || eo[k][j] < 1e17)) {
                        double b = gap(j, k, at, em), w = gap(j, k, old, eo);
                        ok = b >= need - 1e-6 || b >= w - 1e-6 || (!strict(j, k) && w < need - 1e-6);
                    }
            if (!ok || pair_steps_ >= pair_cap_) {
                undo(was, wwas, eo, po);
                spent = pair_steps_ >= pair_cap_;
                continue;
            }
            closes_ = true;
            note_pair((int)h, (int)f, 'c', over);
        }
    }
}

bool Saver::strip(const Lane& y, const Lane& k, double y0, double y1, double k0, double k1, Need& v) const
{
    int angle = y.spec->angle;
    double need = slot_need(angle);
    if (k0 - y1 >= need || y0 - k1 >= need)
        return false;
    Poly8 p = normal_poly(angle);
    clip_half(p, true, std::max(y0, k0) - need, false);
    clip_half(p, true, std::min(y1, k1) + need, true);
    if (p.empty())
        return false;
    double u0 = 1e18, u1 = -1e18;
    for (size_t i = 0; i < p.size(); i++) {
        u0 = std::min(u0, p[i].first);
        u1 = std::max(u1, p[i].first);
    }
    Axes f = axes_of(angle, 0, 0);
    double yu = f.u(y.ox / 65536.0, y.oy / 65536.0), yv = f.v(y.ox / 65536.0, y.oy / 65536.0);
    double ku = f.u(k.ox / 65536.0, k.oy / 65536.0), kv = f.v(k.ox / 65536.0, k.oy / 65536.0);
    v.ry0 = u0 - yu;
    v.ry1 = u1 - yu;
    v.rk0 = u0 - ku;
    v.rk1 = u1 - ku;
    v.ryv0 = k0 - need - yv;
    v.ryv1 = k1 + need - yv;
    v.rkv0 = y0 - need - kv;
    v.rkv1 = y1 + need - kv;
    return u1 > u0;
}

int64_t Saver::near_hold(int y, const std::vector<Need>& v, int64_t cap, bool& capped)
{
    Lane& Y = ar_.lanes[(size_t)y];
    Probe pr;
    int64_t g = settle(y, v, cap, true, &pr, nullptr, true);
    capped = g == kNever && pr.capped;
    Y.capped = Y.capped || capped;
    return g;
}

bool Saver::apart_ok(int y, const Need& nd, Probe* pr) const
{
    const Lane &Y = ar_.lanes[(size_t)y], &K = ar_.lanes[(size_t)nd.k];
    bool bare = Y.bare >> nd.k & 1;
    std::shared_ptr<const Path> py = path_at(Y, bare, small_of(Y, nd.k)), pk = path_at(K, bare, small_of(K, y));
    Met m = pair_met(Y, *py, *pk);
    if (m.capped) {
        if (pr)
            pr->capped = true;
        return false;
    }
    if (pr && m.sym < pr->least) {
        pr->least = m.sym;
        pr->least_at = m.at;
    }
    return m.sym >= slot_need(Y.spec->angle) - 1e-9;
}

std::shared_ptr<const Saver::Path> Saver::path_at(const Lane& l, bool bare, double small) const
{
    int64_t sm;
    std::memcpy(&sm, &small, sizeof sm);
    std::vector<int64_t> k{lay_gen_, (int64_t)(&l - ar_.lanes.data()), l.t0, l.u0, l.umin, l.umax, l.out, l.period,
                           l.count, l.skip, l.across, l.ox, l.oy, l.rest.x, l.rest.y, l.half, l.two, l.ahead_cut,
                           l.brk_copy, l.brk_edge, l.brk_start, l.grow, (int64_t)l.t.g.size(),
                           (int64_t)l.ahead.size(), bare, sm};
    for (size_t i = 0; i < paths_.size(); i++)
        if (paths_[i].first == k) {
            std::shared_ptr<const Path> p = paths_[i].second;
            std::rotate(paths_.begin(), paths_.begin() + (std::ptrdiff_t)i, paths_.begin() + (std::ptrdiff_t)i + 1);
            return p;
        }
    std::shared_ptr<Path> p = std::make_shared<Path>();
    path_of(l, *p, bare, small);
    spend((int64_t)(p->box.size() + p->run.size()));
    if (paths_.size() >= 32)
        paths_.pop_back();
    paths_.insert(paths_.begin(), {std::move(k), p});
    return p;
}

bool Saver::ink_of(const Lane& l, const std::vector<G>& v, size_t k, bool bare, double small, Box& b) const
{
    const G& g = v[k];
    int angle = l.spec->angle, px = l.t.st.px;
    int part = &v == &l.t.g ? (int)k >= l.t.cut : (int)k >= l.ahead_cut;
    auto ink = [&](uint16_t face, uint32_t gid) {
        uint64_t key = held_key(face, gid, px, angle, 0);
        auto it = glyph_inks_.find(key);
        if (it == glyph_inks_.end()) {
            float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
            Box e{0, -1, 0, -1};
            if (fonts_.ink_box(face, px, (int)gid, angle, kPhases, x0, y0, x1, y1))
                e = {x0, x1, y0, y1};
            it = glyph_inks_.emplace(key, e).first;
        }
        return it->second;
    };
    b = ink(g.face, g.gid);
    if (bare && &v == &l.t.g && l.spec->src != Src::Art) {
        const Bare& r = bare_of(l, k);
        if (r.mark)
            return false;
        if (r.face >= 0) {
            Box e = ink((uint16_t)r.face, r.gid);
            b = {std::max(b.u0, e.u0), std::min(b.u1, e.u1), std::max(b.v0, e.v0), std::min(b.v1, e.v1)};
            if (b.u1 <= b.u0 || b.v1 <= b.v0)
                return false;
        }
    }
    if ((part ? l.spec->src2 : l.spec->src) != Src::Time) {
        if (small <= 0 || &v != &l.t.g || l.spec->src == Src::Art || b.u1 <= b.u0)
            return b.u1 > b.u0;
        uint32_t c = cp_at(src_ref(l, part), g.byte);
        double w = b.u1 - b.u0;
        if (small_cp(c))
            return w * (b.v1 - b.v0) > small;
        if (cjk_cp(c) || (!letter_cp(c) && !mark_cp(c)))
            return true;
        TextStyle st = part_style(*l.spec, part, cjk_);
        uint64_t key = held_key(0, (uint32_t)st.weight * 2 + (st.saver ? 1 : 0), px, angle, 0);
        auto it = bodies_.find(key);
        if (it == bodies_.end()) {
            GlyphRun h = fonts_.run(st, "H", Dir::Auto);
            it = bodies_.emplace(key, h.g.empty() ? Box{0, -1, 0, -1} : ink(h.g[0].face, h.g[0].gid)).first;
        }
        const Box& h = it->second;
        if (h.v1 <= h.v0)
            return true;
        if (b.v0 < h.v0 && w * (std::min(b.v1, h.v0) - b.v0) <= small)
            b.v0 = h.v0;
        if (b.v1 > h.v1 && w * (b.v1 - std::max(b.v0, h.v1)) <= small)
            b.v1 = h.v1;
        return b.v1 > b.v0;
    }
    const std::string& s = &v == &l.t.g ? src_ref(l, part) : l.ahead_time;
    char ch = g.byte < s.size() ? s[g.byte] : 0;
    if (ch >= '0' && ch <= '9') {
        TextStyle st = part_style(*l.spec, part, cjk_);
        Cell& c = cells_[held_key(g.face, (uint32_t)st.weight, px, angle, 1)];
        if (!c.ok) {
            c.ok = true;
            c.cell = fonts_.width64(st, "0");
            c.box = {1e18, -1e18, 1e18, -1e18};
            for (int d = 0; d < 10; d++) {
                char t[2] = {(char)('0' + d), 0};
                c.own[d] = fonts_.width64(st, t);
                GlyphRun r = fonts_.run(st, t, Dir::Auto);
                if (r.g.empty())
                    continue;
                Box e = ink(r.g[0].face, r.g[0].gid);
                if (e.u1 <= e.u0)
                    continue;
                double at = (c.cell - c.own[d]) / 128.0;
                c.box = {std::min(c.box.u0, e.u0 + at), std::max(c.box.u1, e.u1 + at), std::min(c.box.v0, e.v0),
                         std::max(c.box.v1, e.v1)};
            }
        }
        if (c.box.u1 > c.box.u0) {
            double at = (c.cell - c.own[ch - '0']) / 128.0;
            b = {c.box.u0 - at - 1, c.box.u1 - at + 1, std::min(b.v0, c.box.v0), std::max(b.v1, c.box.v1)};
        }
    }
    b.u1 += l.grow;
    return b.u1 > b.u0;
}

const Saver::Bare& Saver::bare_of(const Lane& l, size_t k) const
{
    const G& g = l.t.g[k];
    bool shares = k > 0 && (int)k != l.t.cut && l.t.g[k - 1].byte == g.byte;
    int px = l.t.st.px, angle = l.spec->angle, part = (int)k >= l.t.cut ? 1 : 0;
    const std::string& s = src_ref(l, part);
    uint32_t b0 = std::min<uint32_t>(g.byte, (uint32_t)s.size()), b1 = cluster_end(s, b0), c = cp_at(s, b0);
    bool comb = false, left = false;
    for (const char *p = s.data() + b0, *e = s.data() + b1; p < e;) {
        uint32_t x = utf8_next(p, e);
        comb = comb_cp(x) || comb;
        left = left || left_cp(x);
    }
    uint32_t b = nfd_base(c);
    bool marked = comb || b != c, lead = greek_cap(c) && left;
    uint64_t key = held_key(g.face, g.gid, px, angle, (shares ? 1 : 0) | (marked ? 2 : 0) | (lead ? 4 : 0));
    auto it = bares_.find(key);
    if (it != bares_.end())
        return it->second;
    Bare& r = bares_[key];
    r.box = g.box;
    r.mark = shares && marked && !lead;
    if (r.mark) {
        r.box = Rect{};
    } else if (marked && !lead) {
        std::string t;
        utf8_put(t, b);
        GlyphRun run = fonts_.run(part_style(*l.spec, part, cjk_), t, Dir::Auto);
        float a0 = 0, a1 = 0, a2 = 0, a3 = 0, e0 = 0, e1 = 0, e2 = 0, e3 = 0;
        if (!run.g.empty() && run.g[0].face == g.face &&
            fonts_.ink_box(g.face, px, (int)g.gid, angle, kPhases, a0, a1, a2, a3) &&
            fonts_.ink_box(run.g[0].face, px, (int)run.g[0].gid, angle, kPhases, e0, e1, e2, e3)) {
            r.box = Rect{(int)std::floor(std::max(a0, e0)), (int)std::floor(std::max(a1, e1)),
                         (int)std::ceil(std::min(a2, e2)), (int)std::ceil(std::min(a3, e3))};
            r.face = run.g[0].face;
            r.gid = run.g[0].gid;
        }
    }
    return r;
}

bool Saver::over_mark(const Lane& l, size_t k) const
{
    const G& g = l.t.g[k];
    const Bare& r = bare_of(l, k);
    int px = l.t.st.px;
    if (r.mark || (r.box.y0 - g.box.y0) * 10 > px)
        return true;
    int part = (int)k >= l.t.cut ? 1 : 0;
    const std::string& s = src_ref(l, part);
    const char *p = s.data() + std::min<size_t>(g.byte, s.size()), *e = s.data() + s.size();
    if (p == e)
        return false;
    auto over = [](uint32_t c) {
        return (bidi_mark(c) || c == 0xE33 || c == 0xEB3) && c != 0x3099 && c != 0x309A && !(c >= 0x20DD && c <= 0x20E4);
    };
    uint32_t c = utf8_next(p, e), b = nfd_base(c);
    if (over(c))
        return true;
    if (p < e && k > 0 && (int)k != l.t.cut && l.t.g[k - 1].byte == g.byte && over(utf8_next(p, e)))
        return true;
    if (b == c)
        return false;
    uint64_t key = held_key(g.face, g.gid, px, 0, 8);
    auto it = bares_.find(key);
    if (it != bares_.end())
        return it->second.mark;
    std::string t;
    utf8_put(t, b);
    GlyphRun run = fonts_.run(part_style(*l.spec, part, cjk_), t, Dir::Auto);
    float a0 = 0, a1 = 0, a2 = 0, a3 = 0, e0 = 0, e1 = 0, e2 = 0, e3 = 0;
    bool high = !run.g.empty() && run.g[0].face != g.face &&
                fonts_.ink_box(g.face, px, (int)g.gid, 0, kPhases, a0, a1, a2, a3) &&
                fonts_.ink_box(run.g[0].face, px, (int)run.g[0].gid, 0, kPhases, e0, e1, e2, e3) &&
                (e1 - a1) * 10 > (float)px;
    bares_[key].mark = high;
    return high;
}

void Saver::read_marks(Lane& l) const
{
    const Spec& sp = *l.spec;
    l.marks = 0;
    if (sp.angle || sp.top || sp.cap || sp.fixed)
        return;
    int edge = sp.low ? 0 : -rnd(to_px(sp.across));
    if (l.t.top >= edge)
        return;
    for (size_t k = 0; k < l.t.g.size(); k++) {
        const G& g = l.t.g[k];
        if (!g.box.empty() && g.oy + g.box.y0 < std::min(edge, l.marks) && over_mark(l, k))
            l.marks = g.oy + g.box.y0;
    }
}

int64_t Saver::slot_of(const Lane& l) const
{
    int64_t a = to_px(l.spec->across), over = -(a + (int64_t)l.marks * kOne);
    return l.marks < 0 && over > 0 ? a + (over + kOne - 1) / kOne * kOne : a;
}

Rect Saver::bare_box(const Lane& l, const std::vector<G>& v, size_t k) const
{
    const G& g = v[k];
    if (g.box.empty() || l.spec->src == Src::Art || &v != &l.t.g)
        return g.box;
    return bare_of(l, k).box;
}

Rect Saver::small_box(const Lane& l, size_t k, bool bare, double small) const
{
    Rect r = bare ? bare_box(l, l.t.g, k) : l.t.g[k].box;
    Box f, b;
    if (r.empty() || small <= 0 || l.spec->src == Src::Art || !ink_of(l, l.t.g, k, bare, 0, f))
        return r;
    if (!ink_of(l, l.t.g, k, bare, small, b))
        return Rect{};
    return {r.x0, r.y0 + (int)std::lround(b.v0 - f.v0), r.x1, r.y1 - (int)std::lround(f.v1 - b.v1)};
}

double Saver::small_of(const Lane& l, int k) const
{
    if (!has(k) || !(l.small >> k & 1) || l.spec->src == Src::Art || l.spec->src == Src::Time ||
        l.spec->src2 == Src::Time)
        return 0;
    const Lane& K = ar_.lanes[(size_t)k];
    if (K.spec->src == Src::Art || K.spec->src == Src::Time || K.spec->src2 == Src::Time)
        return 0;
    if (smalls_.size() < ar_.lanes.size())
        smalls_.resize(ar_.lanes.size(), {-1, 0});
    std::pair<int64_t, double>& m = smalls_[(size_t)k];
    if (m.first == (int64_t)lay_gen_)
        return m.second;
    double a = 1e18;
    for (size_t i = 0; i < K.t.g.size(); i++) {
        Box b;
        if (!K.t.g[i].box.empty() && !small_cp(cp_at(src_ref(K, (int)i >= K.t.cut ? 1 : 0), K.t.g[i].byte)) &&
            ink_of(K, K.t.g, i, false, 0, b))
            a = std::min(a, (b.u1 - b.u0) * (b.v1 - b.v0));
    }
    m = {(int64_t)lay_gen_, a < 1e17 ? a * kSmallPart : 0};
    return m.second;
}

void Saver::path_of(const Lane& l, Path& p, bool bare, double small, Letter* only) const
{
    p.run.clear();
    p.box.clear();
    p.copy.clear();
    p.live = false;
    const Spec& sp = *l.spec;
    if (l.skip || (sp.src != Src::Art && l.t.g.empty()))
        return;
    int angle = sp.angle, sy = angle > 0 ? 1 : -1, s = sp.speed >= 0 ? 1 : -1;
    int64_t lo = std::max(l.t0, lane_on(l)), hi = l.out + ms(tok::motion_saverWhoosh);
    if (sp.off)
        hi = std::min(hi, lane_off(l));
    if (hi <= lo)
        return;
    Axes f = axes_of(angle, 0, 0);
    double pu = f.u(l.rest.x, l.rest.y), ou = f.u(l.ox / 65536.0, l.oy / 65536.0);
    double c0 = l.umin / 65536.0 + ou, c1 = l.umax / 65536.0 + ou;
    p.v = f.v(l.rest.x, l.rest.y);
    p.out = l.out;
    p.dir = s;
    std::vector<int64_t> ts{lo, hi, l.out};
    fx shift = 0;
    int64_t dur = 0;
    if (entry(l, shift, dur)) {
        for (int64_t t = l.t0 + kGridMs; t < l.t0 + dur; t += kGridMs)
            ts.push_back(t);
        ts.push_back(l.t0 + dur);
    }
    std::sort(ts.begin(), ts.end());
    auto way = [&](int64_t t) {
        int64_t e = t - l.t0;
        bool held = only && only->way && e > 0 && e < dur && e % kGridMs == 0 && t <= l.out;
        size_t i = held ? (size_t)(e / kGridMs) : 0;
        if (held && i < only->way->size() && (*only->way)[i] >= 0)
            return (*only->way)[i];
        int64_t d = travel(l, e);
        if (held) {
            only->way->resize(std::max(only->way->size(), i + 1), -1);
            (*only->way)[i] = d;
        }
        if (only)
            only->fresh++;
        return d;
    };
    for (int64_t t : ts)
        if (t >= lo && t <= hi && (p.run.empty() || t > p.run.back().t))
            p.run.push_back({t, pu + s * way(t) / 65536.0});
    auto when = [&](double x) {
        const std::vector<Knot>& r = p.run;
        if (s * r.front().p >= x)
            return r.front().t;
        if (s * r.back().p < x)
            return r.back().t;
        size_t a = 0, b = r.size() - 1;
        while (b - a > 1) {
            size_t m = (a + b) / 2;
            (s * r[m].p < x ? a : b) = m;
        }
        double qa = s * r[a].p, qb = s * r[b].p;
        return r[a].t + (int64_t)std::ceil((x - qa) / (qb - qa) * (double)(r[b].t - r[a].t));
    };
    double pmin = std::min(p.run.front().p, p.run.back().p), pmax = std::max(p.run.front().p, p.run.back().p);
    p.b0 = 1e18;
    p.b1 = -1e18;
    auto put = [&](Pt o, const Box& b, size_t c, int copy, int g) {
        Ink k{1e18, -1e18, 1e18, -1e18, 0, 0, (int)c, g};
        const double xs[4] = {b.u0, b.u1, b.u1, b.u0}, ys[4] = {b.v0, b.v0, b.v1, b.v1};
        for (int j = 0; j < 4; j++) {
            double x = o.x, y = o.y;
            if (angle == 0) {
                x += xs[j];
                y += ys[j];
            } else if (angle == 90) {
                x += ys[j];
                y -= xs[j];
            } else {
                x += (xs[j] - sy * ys[j]) * (kR / 65536.0);
                y += (sy * xs[j] + ys[j]) * (kR / 65536.0);
            }
            double u = f.u(x, y), v = f.v(x, y);
            k.u0 = std::min(k.u0, u);
            k.u1 = std::max(k.u1, u);
            k.v0 = std::min(k.v0, v);
            k.v1 = std::max(k.v1, v);
        }
        k.on = when(s > 0 ? c0 - k.u1 : k.u0 - c1);
        k.off = when(s > 0 ? c1 - k.u0 : k.u1 - c0);
        if (k.on >= k.off)
            return;
        if (p.copy.size() == c)
            p.copy.push_back({1e18, -1e18, 1e18, -1e18, kNever, -kNever, copy});
        Ink& e = p.copy[c];
        e.u0 = std::min(e.u0, k.u0);
        e.u1 = std::max(e.u1, k.u1);
        e.v0 = std::min(e.v0, k.v0);
        e.v1 = std::max(e.v1, k.v1);
        e.on = std::min(e.on, k.on);
        e.off = std::max(e.off, k.off);
        p.b0 = std::min(p.b0, p.v + k.v0);
        p.b1 = std::max(p.b1, p.v + k.v1);
        p.box.push_back(k);
    };
    if (sp.src == Src::Art) {
        double e = turned(angle) ? std::sqrt(2.0) : 1, w = turned(angle) ? e : 0, du = 0, dv = 0;
        if (turned(angle)) {
            int side = l.t.ink1, hh = rnd((int64_t)side * kR), bw = (int)(((int64_t)side * kRoot2 + 65535) >> 16);
            double o = bw & 1 ? 0.5 : 0, q = side / std::sqrt(2.0), dx = angle > 0 ? hh - q + o : o,
                   dy = angle > 0 ? o : q - hh + o;
            du = (angle > 0 ? dx + dy : dx - dy) * (kR / 65536.0);
            dv = (angle > 0 ? dy - dx : dx + dy) * (kR / 65536.0);
        }
        put({0, 0}, Box{du - e, l.t.ink1 + du + e, l.t.top + dv - w, dv + w}, 0, 0, -1);
    } else {
        int n = l.count ? l.count : l.period ? 255 : 1;
        bool seen = false;
        for (int c = only ? only->copy : 0; c < (only ? std::min(n, only->copy + 1) : n); c++) {
            double e0 = 0, e1 = 0;
            extent(l, c, e0, e1);
            if (!(pmax + e1 + 2 > c0 && pmin + e0 - 2 < c1)) {
                if (seen)
                    break;
                continue;
            }
            seen = true;
            size_t ci = p.copy.size();
            for (const std::vector<G>* v : {&l.t.g, &l.ahead}) {
                size_t g0, g1;
                glyphs_of(l, c, *v, g0, g1);
                int base = v == &l.t.g ? 0 : (int)l.t.g.size();
                if (only) {
                    if (only->g < base + (int)g0 || only->g >= base + (int)g1)
                        continue;
                    g0 = (size_t)(only->g - base);
                    g1 = g0 + 1;
                }
                for (size_t k = g0; k < g1; k++) {
                    Box b;
                    if ((*v)[k].box.empty() || !ink_of(l, *v, k, bare, small, b))
                        continue;
                    if (l.grow) {
                        bool after = sp.src == Src::Time && sp.src2 != Src::None &&
                                     (int)k >= (v == &l.t.g ? l.t.cut : l.ahead_cut);
                        b.u1 += after ? l.grow : 0;
                        (s > 0 ? b.u0 : b.u1) -= s * (double)c * l.grow;
                    }
                    put(origin(l, {0, 0}, (*v)[k], c), b, ci, c, base + (int)k);
                }
            }
        }
    }
    p.live = !p.box.empty();
    order(p);
}

void Saver::order(Path& p)
{
    p.up.resize(p.box.size());
    for (uint32_t i = 0; i < (uint32_t)p.box.size(); i++)
        p.up[i] = i;
    p.down = p.up;
    std::sort(p.up.begin(), p.up.end(), [&](uint32_t a, uint32_t b) { return p.box[a].v0 < p.box[b].v0; });
    std::sort(p.down.begin(), p.down.end(), [&](uint32_t a, uint32_t b) { return p.box[a].v1 > p.box[b].v1; });
}

Saver::Met Saver::pair_met(const Lane& Y, const Path& y, const Path& k, double under) const
{
    Met m;
    if (!y.live || !k.live)
        return m;
    if (pair_steps_ >= pair_cap_) {
        m.capped = true;
        return m;
    }
    int64_t w0 = std::max({y.run.front().t, k.run.front().t, judge_lo_}),
            w1 = std::min({y.run.back().t, k.run.back().t, judge_hi_});
    if (w0 >= w1)
        return m;
    double need = slot_need(Y.spec->angle),
           quant = (y.dir != k.dir ? 2 : 1) * (turned(Y.spec->angle) ? std::sqrt(2.0) : 1) / kPhases;
    std::vector<int64_t> T{w0, w1};
    for (const Path* p : {&y, &k})
        for (const Knot& n : p->run)
            T.push_back(n.t);
    std::sort(T.begin(), T.end());
    T.erase(std::remove_if(T.begin(), T.end(), [&](int64_t t) { return t < w0 || t > w1; }), T.end());
    T.erase(std::unique(T.begin(), T.end()), T.end());
    spend((int64_t)T.size());
    auto at = [](const Path& p, int64_t t, size_t& i) {
        while (i + 2 < p.run.size() && p.run[i + 1].t <= t)
            i++;
        const Knot &a = p.run[i], &b = p.run[i + 1];
        return a.p + (b.p - a.p) * (double)(t - a.t) / (double)(b.t - a.t);
    };
    std::vector<double> R(T.size()), M(T.size(), 0);
    size_t iy = 0, ik = 0;
    for (size_t i = 0; i < T.size(); i++)
        R[i] = at(k, T[i], ik) - at(y, T[i], iy);
    for (size_t i = 0; i + 1 < T.size(); i++)
        M[i] = T[i] >= y.out || T[i] >= k.out
                   ? 1
                   : std::max(quant, std::abs(R[i + 1] - R[i]) / (double)(T[i + 1] - T[i]) * kGridMs);
    auto meet = [&](const Ink& a, const Ink& b) -> int64_t {
        spend(1);
        int64_t t0 = std::max({a.on, b.on, w0}), t1 = std::min({a.off, b.off, w1});
        if (t0 >= t1)
            return -1;
        double lo = a.u0 - b.u1 - need, hi = a.u1 - b.u0 + need;
        size_t i = (size_t)(std::upper_bound(T.begin(), T.end(), t0) - T.begin());
        for (i = i ? i - 1 : 0; i + 1 < T.size() && T[i] < t1; i++) {
            spend(1);
            int64_t ta = std::max(T[i], t0), tb = std::min(T[i + 1], t1);
            if (ta >= tb)
                continue;
            double d = (R[i + 1] - R[i]) / (double)(T[i + 1] - T[i]);
            double ra = R[i] + d * (double)(ta - T[i]), rb = R[i] + d * (double)(tb - T[i]);
            double l = lo - M[i], h = hi + M[i];
            if (std::min(ra, rb) >= h || std::max(ra, rb) <= l)
                continue;
            if (ra > l && ra < h)
                return ta;
            return ta + (int64_t)(((ra <= l ? l : h) - ra) / (rb - ra) * (double)(tb - ta));
        }
        return -1;
    };
    size_t cy = y.copy.size(), ck = k.copy.size();
    std::vector<char> cm(cy * ck);
    bool any = false;
    for (size_t a = 0; a < cy; a++) {
        if (pair_steps_ >= pair_cap_) {
            m.capped = true;
            return m;
        }
        for (size_t b = 0; b < ck; b++) {
            cm[a * ck + b] = meet(y.copy[a], k.copy[b]) >= 0;
            any = any || cm[a * ck + b];
        }
    }
    if (!any)
        return m;
    const std::vector<uint32_t> &ya = y.down, &yb = y.up, &ka = k.up, &kb = k.down;
    auto A = [&](uint32_t i, uint32_t j) { return k.v + k.box[j].v0 - y.v - y.box[i].v1; };
    auto B = [&](uint32_t i, uint32_t j) { return y.v + y.box[i].v0 - k.v - k.box[j].v1; };
    bool below = k.b0 + k.b1 >= y.b0 + y.b1;
    auto pass = [&](bool down) {
        const std::vector<uint32_t>& rows = down ? ya : yb;
        const std::vector<uint32_t>& cols = down ? ka : kb;
        double& best = down ? m.hk : m.kh;
        bool sym = down == below;
        for (uint32_t i : rows)
            for (size_t c = 0; c < cols.size(); c++) {
                uint32_t j = cols[c];
                double g = down ? A(i, j) : B(i, j);
                if (g >= best && (!sym || g >= std::max(m.sym, under))) {
                    if (!c)
                        return;
                    break;
                }
                if (!cm[(size_t)y.box[i].copy * ck + (size_t)k.box[j].copy]) {
                    spend(1);
                    continue;
                }
                if (pair_steps_ >= pair_cap_) {
                    m.capped = true;
                    return;
                }
                int64_t t = meet(y.box[i], k.box[j]);
                if (t < 0)
                    continue;
                best = std::min(best, g);
                if (!sym)
                    break;
                double e = std::max(A(i, j), B(i, j));
                int cp = k.copy[(size_t)k.box[j].copy].copy;
                if (e < under)
                    m.low = m.low < 0 ? cp : std::min(m.low, cp);
                if (e < m.sym) {
                    m.sym = e;
                    m.at = t;
                    clash_ = Clash{kMeet, y.copy[(size_t)y.box[i].copy].copy, y.box[i].g, cp, k.box[j].g, t, Y.t0};
                }
            }
    };
    pass(below);
    if (!m.capped)
        pass(!below);
    return m;
}

void Saver::letter_path(int i, int copy, int g, bool bare, double small, Path& p)
{
    Letter only{copy, g, &clashes_->way[i]};
    path_of(ar_.lanes[(size_t)i], p, bare, small, &only);
    spend(1 + only.fresh);
}

bool Saver::letters_meet(const Lane& Y, const Path& y, const Lane& K, const Path& k, bool along, int64_t a, int64_t b,
                         int64_t lo, int64_t& at)
{
    at = -1;
    if (!y.live || !k.live)
        return false;
    bool meet = false, capped = false;
    int64_t lo0 = judge_lo_, hi0 = judge_hi_;
    judge_lo_ = std::max({lo0, a, y.box[0].on, k.box[0].on});
    judge_hi_ = std::min({hi0, b, y.box[0].off, k.box[0].off});
    if (judge_lo_ < judge_hi_ && along) {
        Met m = pair_met(Y, y, k);
        meet = !m.capped && m.sym < slot_need(Y.spec->angle) - 1e-6;
        at = m.at;
    } else if (judge_lo_ < judge_hi_) {
        double gap = px_of(tok::saverCrossGap);
        meet = cross_least(Y, y, K, k, gap, at, capped, lo) < gap - 1e-6 && !capped;
    }
    judge_lo_ = lo0;
    judge_hi_ = hi0;
    return meet && at >= 0;
}

int Saver::leave_clash(int y)
{
    if (!clashes_)
        return -1;
    const Lane& Y = ar_.lanes[(size_t)y];
    std::vector<std::pair<int, Clash>>& v = clashes_->leave[y];
    for (size_t i = 0; i < v.size(); i++) {
        int o = v[i].first;
        const Clash& c = v[i].second;
        const Lane& O = ar_.lanes[(size_t)o];
        bool along = c.by == kMeet, bare = along && (Y.bare >> o & 1);
        Path a, b;
        int64_t at = -1;
        letter_path(y, c.yc, c.yg, bare, small_of(Y, o), a);
        letter_path(o, c.kc, c.kg, bare, small_of(O, y), b);
        if (letters_meet(Y, a, O, b, along, INT64_MIN, INT64_MAX, INT64_MIN, at)) {
            std::rotate(v.begin(), v.begin() + (std::ptrdiff_t)i, v.begin() + (std::ptrdiff_t)i + 1);
            return o;
        }
    }
    return -1;
}

bool Saver::out_wait(int y, bool& capped, bool say)
{
    Lane& Y = ar_.lanes[(size_t)y];
    capped = false;
    int64_t base = scene_end(), was = Y.out;
    if (Y.skip || was < base)
        return false;
    if (pair_steps_ >= pair_cap_) {
        capped = true;
        return false;
    }
    std::vector<std::pair<size_t, int>> all;
    for (size_t o = 0; o < ar_.lanes.size(); o++) {
        const Lane& O = ar_.lanes[o];
        int kind = pair_kind(Y.spec->angle, O.spec->angle, Y.spec->src == Src::Art || O.spec->src == Src::Art);
        if ((int)o != y && !O.skip && (O.spec->src == Src::Art || !O.t.g.empty()) && kind >= 0)
            all.push_back({o, kind});
    }
    int64_t lo = judge_lo_;
    judge_lo_ = base;
    Path py, pb, ps;
    bool ok = false;
    int hit = -1, by = -1;
    double gap = px_of(tok::saverCrossGap), need = slot_need(Y.spec->angle);
    for (int64_t w = was - base; !ok && !capped && w <= ms(tok::motion_saverWhoosh) + kGridMs; w += kGridMs) {
        Y.out = base + w;
        int again = leave_clash(y);
        if (again >= 0) {
            by = again;
            continue;
        }
        path_of(Y, py);
        spend((int64_t)(py.box.size() + py.run.size()));
        bool hasb = false, hass = false, sbare = false;
        double ssy = 0;
        ok = true;
        for (size_t j = 0; ok && j < all.size(); j++) {
            const Lane& O = ar_.lanes[all[j].first];
            int o = (int)all[j].first;
            bool p3 = all[j].second >= kP3, bare = p3 && (Y.bare >> o & 1), c = false;
            double sy = small_of(Y, o), so = small_of(O, y);
            const Path* own = &py;
            if (sy > 0) {
                if (!hass || sy != ssy || bare != sbare) {
                    path_of(Y, ps, bare, sy);
                    spend((int64_t)(ps.box.size() + ps.run.size()));
                    hass = true;
                    ssy = sy;
                    sbare = bare;
                }
                own = &ps;
            } else if (bare) {
                if (!hasb) {
                    path_of(Y, pb, true);
                    spend((int64_t)(pb.box.size() + pb.run.size()));
                    hasb = true;
                }
                own = &pb;
            }
            clash_ = Clash{};
            if (p3) {
                Met m = pair_met(Y, *own, *path_at(O, bare, so));
                c = m.capped;
                ok = m.sym >= need - 1e-9;
            } else {
                int64_t at = -1;
                ok = cross_least(Y, *own, O, *path_at(O, false, so), gap, at, c) >= gap - 1e-9;
            }
            if (clashes_ && !ok && !c && clash_.set()) {
                std::vector<std::pair<int, Clash>>& v = clashes_->leave[y];
                v.insert(v.begin(), {o, clash_});
                v.resize(std::min<size_t>(v.size(), Clashes::kLeave));
            }
            hit = !capped && (c || pair_steps_ >= pair_cap_) ? (int)all[j].first : hit;
            capped = capped || c || pair_steps_ >= pair_cap_;
            ok = ok && !capped;
            by = ok ? by : o;
        }
    }
    judge_lo_ = lo;
    if (hit >= 0) {
        Y.caps |= (uint8_t)(1u << hit);
        ar_.lanes[(size_t)hit].caps |= (uint8_t)(1u << y);
    }
    if (say)
        log_info("funeos: saver out wait %s %s, delay %lld ms, by %s\n", Y.spec->id,
                 ok ? "clear" : capped ? "cap" : "short", (long long)(ok ? Y.out - base : was - base),
                 !ok && by >= 0 ? ar_.lanes[(size_t)by].spec->id : "-");
    if (!ok)
        Y.out = was;
    return ok;
}

int64_t Saver::whoosh_hold(int y, const std::vector<Need>& v, int64_t cap, bool& capped)
{
    Lane& Y = ar_.lanes[(size_t)y];
    int64_t hi = judge_hi_;
    judge_hi_ = scene_end();
    Probe pr;
    int64_t d = settle(y, v, cap, true, &pr, nullptr, true);
    judge_hi_ = hi;
    capped = pr.capped;
    if (d == kNever || capped)
        return kNever;
    int64_t t0 = Y.t0;
    Y.t0 = t0 + d;
    bool ok = out_wait(y, capped, false);
    Y.t0 = t0;
    return ok ? d : kNever;
}

bool Saver::tile_gap(int y, int k, int64_t from, bool& capped)
{
    const Lane &Y = ar_.lanes[(size_t)y], &K = ar_.lanes[(size_t)k];
    capped = false;
    if (Y.spec->src != Src::Art || K.spec->src == Src::Art || !K.period || K.count || K.brk_copy || K.t0 <= from ||
        K.t.g.empty())
        return false;
    bool bare = Y.bare >> k & 1;
    Met met = pair_met(Y, *path_at(Y, bare), *path_at(K, bare), slot_need(Y.spec->angle));
    capped = met.capped;
    int c = met.low;
    if (capped || c < 1)
        return false;
    Need nd;
    nd.k = k;
    nd.kind = kP3Tile;
    std::vector<Need> keep;
    std::vector<char> full;
    for (size_t o = 0; o < ar_.lanes.size(); o++) {
        const Lane& O = ar_.lanes[o];
        if ((int)o == y || (int)o == k || O.skip || (O.spec->src != Src::Art && O.t.g.empty()))
            continue;
        Need e;
        e.k = (int)o;
        e.kind = pair_kind(K.spec->angle, O.spec->angle, O.spec->src == Src::Art);
        if (e.kind < 0 || (e.kind < kP3 && !region(K, O, e)))
            continue;
        if (touches_ok(k, e)) {
            keep.push_back(e);
            full.push_back(1);
        } else if (e.kind < kP3) {
            e.touch = true;
            if (base_touch(k, e)) {
                keep.push_back(e);
                full.push_back(touches_ok(k, e));
            }
        }
    }
    auto clear = [&](int add) {
        if (!try_break(k, c, add))
            return false;
        Probe pr;
        bool ok = apart_ok(y, nd, &pr);
        for (size_t j = 0; ok && j < keep.size(); j++)
            ok = keep[j].touch && !full[j] ? base_touch(k, keep[j], &pr) : touches_ok(k, keep[j], &pr);
        undo_break(k);
        capped = capped || pr.capped || pair_steps_ >= pair_cap_;
        return ok && !capped;
    };
    if (!clear(K.period))
        return false;
    int lo = 0, hi = K.period;
    while (hi - lo > 1 && !capped) {
        int m = (lo + hi) / 2;
        (clear(m) ? hi : lo) = m;
    }
    if (capped || !try_break(k, c, hi))
        return false;
    ar_.lanes[(size_t)k].brk_by = y;
    note_pair(k, y, 'g', hi);
    return true;
}

bool Saver::self_gap(int y, const std::vector<Need>& v, bool& capped)
{
    const Lane& Y = ar_.lanes[(size_t)y];
    capped = false;
    int n = (int)Y.t.g.size();
    if (Y.skip || Y.spec->src == Src::Art || !Y.period || Y.count || Y.brk_copy || !n)
        return false;
    const Need* f = nullptr;
    for (const Need& nd : v)
        if (!f && nd.kind < kP3 && !touches_ok(y, nd))
            f = &nd;
    if (!f || (ar_.lanes[(size_t)f->k].period && !ar_.lanes[(size_t)f->k].count))
        return false;
    const Lane& K = ar_.lanes[(size_t)f->k];
    double gap = cross_gap(f->touch);
    std::vector<Seg> ks, s;
    std::vector<std::pair<double, double>> runs;
    occupy(K, f->rk0, f->rk1, f->rkv0, f->rkv1, gap, ks);
    int c = -1;
    for (int i = 0; i < 255 && c < 0; i++) {
        s.clear();
        if (!copy_occupy(Y, i, f->ry0, f->ry1, f->ryv0, f->ryv1, gap, runs, s))
            break;
        for (const Seg& a : s)
            for (const Seg& b : ks)
                c = c < 0 && a.a < b.b && b.a < a.b ? i : c;
    }
    if (c < 1)
        return false;
    std::vector<Need> keep;
    for (size_t o = 0; o < ar_.lanes.size(); o++) {
        const Lane& O = ar_.lanes[o];
        Need e;
        e.k = (int)o;
        e.kind = pair_kind(Y.spec->angle, O.spec->angle, O.spec->src == Src::Art);
        if ((int)o == y || O.skip || (O.spec->src != Src::Art && O.t.g.empty()) || e.kind < 0 ||
            std::any_of(v.begin(), v.end(), [&](const Need& w) { return w.k == e.k; }) ||
            (e.kind < kP3 && !region(Y, O, e)))
            continue;
        if (touches_ok(y, e))
            keep.push_back(e);
    }
    auto clear = [&](int add) {
        if (!try_break(y, c, add))
            return false;
        Probe pr;
        bool ok = true;
        for (size_t j = 0; ok && j < v.size(); j++)
            ok = touches_ok(y, v[j], &pr);
        for (size_t j = 0; ok && j < keep.size(); j++)
            ok = touches_ok(y, keep[j], &pr);
        undo_break(y);
        capped = capped || pr.capped || pair_steps_ >= pair_cap_;
        return ok && !capped;
    };
    if (!clear(Y.period))
        return false;
    int lo = 0, hi = Y.period;
    while (hi - lo > 1 && !capped) {
        int m = (lo + hi) / 2;
        (clear(m) ? hi : lo) = m;
    }
    if (capped || !try_break(y, c, hi))
        return false;
    ar_.lanes[(size_t)y].brk_by = y;
    note_pair(y, f->k, 'g', hi);
    return true;
}

double Saver::cross_gap(bool touch) const
{
    return px_of(probe_ || touch ? tok::saverTouch : tok::saverCrossGap);
}

void Saver::spans_of(int y, const Need& nd, std::vector<Seg>& ys, std::vector<Seg>& ks) const
{
    const Lane &Y = ar_.lanes[(size_t)y], &K = ar_.lanes[(size_t)nd.k];
    ys.clear();
    ks.clear();
    if (K.skip || (K.spec->src != Src::Art && K.t.g.empty()))
        return;
    if (nd.kind == kTime) {
        int64_t a = 0, b = 0;
        window(Y, a, b);
        ys.push_back({a, b});
        window(K, a, b);
        ks.push_back({a, b});
        return;
    }
    double gap = nd.kind >= kP3 ? 0 : cross_gap(nd.touch);
    occupy(Y, nd.ry0, nd.ry1, nd.ryv0, nd.ryv1, gap, ys);
    occupy(K, nd.rk0, nd.rk1, nd.rkv0, nd.rkv1, gap, ks);
    if (probe_) {
        clip_out(ys, Y.out);
        clip_out(ks, K.out);
    }
}

void Saver::clip_out(std::vector<Seg>& v, int64_t out)
{
    for (Seg& s : v)
        s.b = std::min(s.b, out);
    v.erase(std::remove_if(v.begin(), v.end(), [](const Seg& s) { return s.b <= s.a; }), v.end());
}

bool Saver::lane_spans(int y, int k, std::vector<std::pair<int64_t, int64_t>>& ys,
                       std::vector<std::pair<int64_t, int64_t>>& ks) const
{
    ys.clear();
    ks.clear();
    Need nd;
    nd.k = k;
    nd.kind = kP2;
    if (!has(y) || !has(k) || !region(ar_.lanes[(size_t)y], ar_.lanes[(size_t)k], nd))
        return false;
    std::vector<Seg> a, b;
    spans_of(y, nd, a, b);
    for (const Seg& s : a)
        ys.push_back({s.a - ar_.scene_at, s.b - ar_.scene_at});
    for (const Seg& s : b)
        ks.push_back({s.a - ar_.scene_at, s.b - ar_.scene_at});
    return true;
}

int64_t Saver::lane_copy_off(const Lane& l, int c) const
{
    return l.brk_copy && c >= l.brk_copy ? l.brk_start + (int64_t)(c - l.brk_copy) * l.period : (int64_t)c * l.period;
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

int64_t Saver::break_edge(const Lane& l, int copy) const
{
    int n = (int)l.t.g.size();
    bool fwd = l.spec->speed >= 0;
    int64_t off = (fwd ? -1 : 1) * lane_copy_off(l, copy - 1), e = fwd ? INT64_MAX : INT64_MIN;
    for (int k = 0; k < n; k++) {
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

int64_t Saver::brk_add(const Lane& l) const { return l.brk_copy ? l.brk_start - (int64_t)l.brk_copy * l.period : 0; }

void Saver::carry_break(Lane& l, int copy, int64_t edge, int64_t start)
{
    int n = (int)l.t.g.size();
    if (copy < 1 || l.skip || l.spec->src == Src::Art || !l.period || l.count || !n)
        return;
    l.brk_copy = copy;
    l.brk_edge = edge;
    l.brk_start = std::max(start, (int64_t)copy * l.period);
}

bool Saver::lane_spans(int y, int k, Spans& out) const
{
    out = Spans{};
    if (!has(y) || !has(k) || y == k)
        return false;
    const Lane& K = ar_.lanes[(size_t)k];
    Need nd;
    nd.k = k;
    nd.kind = kP2;
    if (!region(ar_.lanes[(size_t)y], K, nd))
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
        bool more = copy_occupy(K, c, nd.rk0, nd.rk1, nd.rkv0, nd.rkv1, px_of(tok::saverCrossGap), runs, ks);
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
    const Lane& l = ar_.lanes[(size_t)i];
    return Break{l.brk_copy, (int)brk_add(l)};
}

bool Saver::try_break(int i, int copy, int add)
{
    if (!has(i))
        return false;
    Lane& l = ar_.lanes[(size_t)i];
    if (l.skip || l.spec->src == Src::Art || !l.period || l.count || l.brk_copy || copy < 1 || add < 0 ||
        add > l.period)
        return false;
    if (lane_in(l, ar_.step_at)) {
        int c0, c1;
        lane_copy_range(l, ar_.step_at, c0, c1);
        if (c1 >= copy)
            return false;
    }
    l.brk_copy = copy;
    l.brk_edge = break_edge(l, copy);
    l.brk_start = (int64_t)copy * l.period + add;
    l.brk_by = -1;
    return true;
}

void Saver::undo_break(int i)
{
    if (!has(i))
        return;
    Lane& l = ar_.lanes[(size_t)i];
    l.brk_copy = 0;
    l.brk_edge = l.brk_start = 0;
    l.brk_by = -1;
}

std::vector<int64_t> Saver::verdict_key(int y, const Need& nd, bool window) const
{
    const Lane &Y = ar_.lanes[(size_t)y], &K = ar_.lanes[(size_t)nd.k];
    bool w = window && !(probe_ && nd.kind < kP3);
    std::vector<int64_t> k{lay_gen_, y, nd.k, nd.kind, Y.bare >> nd.k & 1, K.bare >> y & 1, Y.small >> nd.k & 1,
                           K.small >> y & 1, w ? judge_lo_ : INT64_MIN, w ? judge_hi_ : INT64_MIN,
                           probe_ ? 2 : window ? (nd.touch ? 1 : 0) : 3};
    for (double x : {nd.ry0, nd.ry1, nd.rk0, nd.rk1, nd.ryv0, nd.ryv1, nd.rkv0, nd.rkv1}) {
        int64_t b;
        std::memcpy(&b, &x, sizeof b);
        k.push_back(b);
    }
    for (const Lane* l : {&Y, &K})
        k.insert(k.end(), {l->t0, l->u0, l->umin, l->umax, l->out, l->period, l->count, l->skip, l->across, l->ox,
                           l->oy, l->half, l->two, l->ahead_cut, l->brk_copy, l->brk_edge, l->brk_start,
                           (int64_t)l->t.g.size()});
    return k;
}

struct Saver::Touch {
    const Lane &Y, &K;
    int kind;
    bool tile;
    Axes f;
    int sx, sy;
    double gap, most;

    Touch(const Lane& y, const Lane& k, int kd)
        : Y(y), K(k), kind(kd), tile(kd == kP2 && (y.spec->src == Src::Art || k.spec->src == Src::Art)),
          f(axes_of(y.spec->angle, y.ox, y.oy)), gap(px_of(tok::saverTouch)),
          most(tile ? px_of(tok::saverTileTouch) : gap - 1)
    {
        Axes fk = axes_of(k.spec->angle, k.ox, k.oy);
        sx = fk.dx * f.nx + fk.dy * f.ny > 0 ? 1 : -1;
        sy = fk.nx * f.dx + fk.ny * f.dy > 0 ? 1 : -1;
    }
};

bool Saver::touch_at(const Touch& c, const Box& p, const Quad& qp, const Box& q, const Quad& qq, bool& shared) const
{
    double u0 = std::max(p.u0, q.u0), u1 = std::min(p.u1, q.u1), v0 = std::max(p.v0, q.v0), v1 = std::min(p.v1, q.v1);
    if (c.kind == kP1)
        return std::hypot(std::max(0.0, u0 - u1), std::max(0.0, v0 - v1)) < c.gap;
    bool cut = false;
    if (!(u1 > u0 && v1 > v0) || (!c.tile && !on_screen(c.f, u0, u1, v0, v1, cut)))
        return false;
    if (cut && (!inked(c.Y, qp, p, u0, u1, v0, v1, 0, 0) || !inked(c.K, qq, q, u0, u1, v0, v1, c.sx, c.sy)))
        return false;
    shared = true;
    return std::min(u1 - u0, v1 - v0) > c.most;
}

std::vector<Saver::Seg> Saver::touch_times(int y, const Need& nd) const
{
    const Lane &Y = ar_.lanes[(size_t)y], &K = ar_.lanes[(size_t)nd.k];
    std::vector<Seg> ys, ks, on;
    spans_of(y, nd, ys, ks);
    for (const Seg& s : ys)
        for (const Seg& k : ks) {
            int64_t a = std::max(s.a, k.a) - kGridMs, b = std::min({s.b, k.b, Y.out, K.out}) + kGridMs;
            if (a < b)
                on.push_back({a, b});
        }
    std::sort(on.begin(), on.end(), [](const Seg& p, const Seg& q) { return p.a < q.a; });
    return on;
}

bool Saver::base_touch(int y, const Need& nd, Probe* pr) const
{
    std::vector<int64_t> vk = verdict_key(y, nd, false);
    auto memo = verdicts_.find(vk);
    if (memo != verdicts_.end())
        return memo->second;
    const Lane &Y = ar_.lanes[(size_t)y], &K = ar_.lanes[(size_t)nd.k];
    std::vector<Seg> on = touch_times(y, nd);
    Touch c(Y, K, nd.kind);
    int64_t most = c.tile ? secs_ms(tok::motion_saverTileTouch) - kGridMs : (kCrossFrames - 1) * kGridMs;
    int64_t budget = secs_ms(c.tile ? tok::motion_saverTileTouch : tok::motion_saverPairBudget) - kGridMs, run = 0,
            total = 0, last = -kNever;
    std::vector<Box> by, bk;
    std::vector<Quad> qy, qk;
    std::vector<size_t> iy, ik;
    auto hull = [](const std::vector<Box>& b) {
        Box e{1e18, -1e18, 1e18, -1e18};
        for (const Box& x : b)
            e = {std::min(e.u0, x.u0), std::max(e.u1, x.u1), std::min(e.v0, x.v0), std::max(e.v1, x.v1)};
        return e;
    };
    auto within = [&](const std::vector<Box>& b, const Box& e, std::vector<size_t>& out) {
        out.clear();
        for (size_t i = 0; i < b.size(); i++)
            if (std::hypot(std::max(0.0, std::max(b[i].u0, e.u0) - std::min(b[i].u1, e.u1)),
                           std::max(0.0, std::max(b[i].v0, e.v0) - std::min(b[i].v1, e.v1))) < c.gap)
                out.push_back(i);
    };
    int64_t fail = -1;
    auto judge = [&]() {
        for (const Seg& s : on) {
            int64_t t = ar_.scene_at + std::max<int64_t>(0, (s.a - ar_.scene_at + kGridMs - 1) / kGridMs) * kGridMs;
            for (t = std::max(t, last + kGridMs); t <= s.b; t += kGridMs) {
                if (pair_steps_ >= pair_cap_) {
                    if (pr)
                        pr->capped = true;
                    return false;
                }
                if (t > last + kGridMs)
                    run = 0;
                last = t;
                boxes(Y, t, Y.spec->angle, Y.ox, Y.oy, by, qy);
                boxes(K, t, Y.spec->angle, Y.ox, Y.oy, bk, qk);
                within(by, hull(bk), iy);
                within(bk, hull(by), ik);
                spend((int64_t)(by.size() + bk.size() + iy.size() * ik.size()));
                bool shared = false;
                fail = t;
                for (size_t i : iy)
                    for (size_t j : ik)
                        if (touch_at(c, by[i], qy[i], bk[j], qk[j], shared)) {
                            clash_ = Clash{kTouch, qy[i].copy, qy[i].glyph, qk[j].copy, qk[j].glyph, t, Y.t0};
                            return false;
                        }
                run = shared ? run + kGridMs : 0;
                total += shared ? kGridMs : 0;
                if (run > most || total > budget)
                    return false;
            }
        }
        return true;
    };
    bool ok = judge();
    if (pair_steps_ < pair_cap_)
        verdicts_[vk] = ok;
    if (pr && !ok && pr->least_at < 0)
        pr->least_at = fail;
    return ok;
}

bool Saver::inked(const Lane& l, const Quad& q, const Box& b, double u0, double u1, double v0, double v1, int sx,
                  int sy) const
{
    if (q.glyph < 0 || (size_t)q.glyph >= l.t.g.size())
        return true;
    const G& g = l.t.g[(size_t)q.glyph];
    const Rows& r = rows_of(l, g);
    double x0, x1, y0, y1;
    int j0, j1;
    ink_map(g, r, b, u0, u1, v0, v1, sx, sy, x0, x1, y0, y1, j0, j1);
    return j0 < j1 && ink_scan(r, j0, j1, x0, x1);
}

bool Saver::touches_ok(int y, const Need& nd, Probe* pr) const
{
    if (nd.kind == kTime) {
        int64_t ya = 0, yb = 0, ka = 0, kb = 0;
        window(ar_.lanes[(size_t)y], ya, yb);
        window(ar_.lanes[(size_t)nd.k], ka, kb);
        return ar_.lanes[(size_t)nd.k].skip || ya >= kb || ka >= yb;
    }
    if (nd.kind >= kP3)
        return apart_ok(y, nd, pr);
    if (probe_)
        return base_touch(y, nd, pr);
    if (nd.touch && !base_touch(y, nd, pr))
        return false;
    const Lane &Y = ar_.lanes[(size_t)y], &K = ar_.lanes[(size_t)nd.k];
    int64_t at = -1, lo = nd.touch ? std::min(Y.out, K.out) : INT64_MIN;
    bool capped = false;
    double gap = px_of(tok::saverCrossGap),
           least = cross_least(Y, *path_at(Y, false, small_of(Y, nd.k)), K, *path_at(K, false, small_of(K, y)), gap,
                               at, capped, lo);
    if (capped) {
        if (pr)
            pr->capped = true;
        return false;
    }
    if (pr && least < pr->least) {
        pr->least = least;
        pr->least_at = at;
    }
    return least >= gap - 1e-9;
}

double Saver::cross_least(const Lane& Y, const Path& y, const Lane& K, const Path& k, double stop, int64_t& at,
                          bool& capped, int64_t lo) const
{
    at = -1;
    capped = false;
    double best = 1e18;
    if (!y.live || !k.live)
        return best;
    if (pair_steps_ >= pair_cap_) {
        capped = true;
        return best;
    }
    int64_t w0 = std::max({y.run.front().t, k.run.front().t, judge_lo_, lo}),
            w1 = std::min({y.run.back().t, k.run.back().t, judge_hi_});
    if (w0 >= w1)
        return best;
    Axes fy = axes_of(Y.spec->angle, 0, 0), fk = axes_of(K.spec->angle, 0, 0);
    double sg = fk.dx * fy.nx + fk.dy * fy.ny > 0 ? 1 : -1, tg = fk.nx * fy.dx + fk.ny * fy.dy > 0 ? 1 : -1;
    std::vector<int64_t> T{w0, w1};
    for (const Path* p : {&y, &k})
        for (const Knot& n : p->run)
            if (n.t > w0 && n.t < w1)
                T.push_back(n.t);
    std::sort(T.begin(), T.end());
    T.erase(std::unique(T.begin(), T.end()), T.end());
    spend((int64_t)T.size());
    auto pos = [](const Path& p, int64_t t, size_t& i) {
        while (i + 2 < p.run.size() && p.run[i + 1].t <= t)
            i++;
        const Knot &a = p.run[i], &b = p.run[i + 1];
        return a.p + (b.p - a.p) * (double)(t - a.t) / (double)(b.t - a.t);
    };
    size_t m = T.size(), iy = 0, ik = 0;
    std::vector<double> P(m), Q(m), MU(m, 0), MV(m, 0);
    for (size_t i = 0; i < m; i++) {
        P[i] = pos(y, T[i], iy);
        Q[i] = sg * pos(k, T[i], ik);
    }
    for (size_t i = 0; i + 1 < m; i++) {
        bool wh = T[i] >= y.out || T[i] >= k.out;
        double dt = (double)(T[i + 1] - T[i]);
        MU[i] = wh ? 1 : std::abs(P[i + 1] - P[i]) / dt * kGridMs;
        MV[i] = wh ? 1 : std::abs(Q[i + 1] - Q[i]) / dt * kGridMs;
    }
    auto solve = [&](const Ink& a, const Ink& b) {
        spend(1);
        int64_t t0 = std::max({a.on, b.on, w0}), t1 = std::min({a.off, b.off, w1});
        if (t0 >= t1)
            return;
        double ua = tg > 0 ? k.v + b.v0 : -(k.v + b.v1), ub = tg > 0 ? k.v + b.v1 : -(k.v + b.v0);
        double qa = sg > 0 ? b.u0 : -b.u1, qb = sg > 0 ? b.u1 : -b.u0, v0 = y.v + a.v0, v1 = y.v + a.v1;
        bool clip = false;
        if (!on_screen(fy, ua, ub, v0, v1, clip))
            return;
        size_t i = (size_t)(std::upper_bound(T.begin(), T.end(), t0) - T.begin());
        for (i = i ? i - 1 : 0; i + 1 < m && T[i] < t1; i++) {
            spend(1);
            int64_t ta = std::max(T[i], t0), tb = std::min(T[i + 1], t1);
            if (ta >= tb)
                continue;
            double len = (double)(T[i + 1] - T[i]), fa = (double)(ta - T[i]) / len, fb = (double)(tb - T[i]) / len;
            double pa = P[i] + (P[i + 1] - P[i]) * fa, pb = P[i] + (P[i + 1] - P[i]) * fb;
            double ka = Q[i] + (Q[i + 1] - Q[i]) * fa, kb = Q[i] + (Q[i + 1] - Q[i]) * fb;
            double c0[4] = {ua - a.u1 - pa, pa + a.u0 - ub, ka + qa - v1, v0 - ka - qb};
            double c1[4] = {pa - pb, pb - pa, kb - ka, ka - kb};
            double mg[4] = {MU[i], MU[i], MV[i], MV[i]};
            double cut[6] = {0, 1};
            int nc = 2;
            for (int j = 0; j < 4; j++) {
                double z = c1[j] ? (mg[j] - c0[j]) / c1[j] : -1;
                if (z > 0 && z < 1)
                    cut[nc++] = z;
            }
            int64_t span = tb - ta;
            std::sort(cut, cut + nc);
            for (int s = 0; s + 1 < nc; s++) {
                double s0 = cut[s], s1 = cut[s + 1], h = (s0 + s1) / 2, al[2] = {0, 0}, be[2] = {0, 0};
                for (int j = 0; j < 2; j++)
                    if (c0[j] + c1[j] * h - mg[j] > 0) {
                        al[0] = c0[j] - mg[j];
                        al[1] = c1[j];
                    }
                for (int j = 2; j < 4; j++)
                    if (c0[j] + c1[j] * h - mg[j] > 0) {
                        be[0] = c0[j] - mg[j];
                        be[1] = c1[j];
                    }
                double q = al[1] * al[1] + be[1] * be[1];
                double x = q > 0 ? std::clamp(-(al[0] * al[1] + be[0] * be[1]) / q, s0, s1) : s0;
                double d = std::hypot(al[0] + al[1] * x, be[0] + be[1] * x);
                if (d < best) {
                    best = d;
                    at = ta + (int64_t)(x * (double)span);
                }
            }
        }
    };
    auto first = [](const Path& p, std::vector<size_t>& r) {
        r.assign(p.copy.size() + 1, 0);
        for (const Ink& b : p.box)
            r[(size_t)b.copy + 1]++;
        for (size_t c = 0; c < p.copy.size(); c++)
            r[c + 1] += r[c];
    };
    std::vector<size_t> ry, rk;
    first(y, ry);
    first(k, rk);
    for (size_t cy = 0; cy < y.copy.size(); cy++)
        for (size_t ck = 0; ck < k.copy.size(); ck++) {
            double keep = best;
            int64_t was = at;
            solve(y.copy[cy], k.copy[ck]);
            bool near = best < keep;
            best = keep;
            at = was;
            for (size_t i = ry[cy]; near && i < ry[cy + 1]; i++)
                for (size_t j = rk[ck]; j < rk[ck + 1]; j++) {
                    if (pair_steps_ >= pair_cap_) {
                        capped = true;
                        return best;
                    }
                    solve(y.box[i], k.box[j]);
                    if (best < stop) {
                        clash_ = Clash{kCross, y.copy[cy].copy, y.box[i].g, k.copy[ck].copy, k.box[j].g, at, Y.t0};
                        return best;
                    }
                }
        }
    return best;
}

const Saver::Rows& Saver::rows_of(const Lane& l, const G& g) const
{
    uint64_t key = held_key(g.face, g.gid, l.t.st.px, 0, 0);
    auto it = rows_.find(key);
    if (it != rows_.end())
        return it->second;
    GlyphRaster r = fonts_.ink(g.face, l.t.st.px, (int)g.gid);
    Rows o;
    o.xoff = r.xoff;
    o.yoff = r.yoff;
    o.at.assign((size_t)std::max(r.h, 0), {(int16_t)r.w, (int16_t)-1});
    for (int y = 0; y < r.h; y++)
        for (int x = 0; x < r.w; x++)
            if (r.cov[(size_t)y * r.w + x]) {
                std::pair<int16_t, int16_t>& a = o.at[(size_t)y];
                a.first = std::min(a.first, (int16_t)x);
                a.second = std::max(a.second, (int16_t)x);
            }
    return rows_[key] = std::move(o);
}

void Saver::ink_map(const G& g, const Rows& r, const Box& b, double u0, double u1, double v0, double v1, int sx,
                    int sy, double& x0, double& x1, double& y0, double& y1, int& j0, int& j1)
{
    x0 = !sx ? g.box.x0 + u0 - b.u0 : sx > 0 ? g.box.x0 + v0 - b.v0 : g.box.x0 + b.v1 - v1;
    x1 = !sx ? g.box.x0 + u1 - b.u0 : sx > 0 ? g.box.x0 + v1 - b.v0 : g.box.x0 + b.v1 - v0;
    y0 = !sx ? g.box.y0 + v0 - b.v0 : sy > 0 ? g.box.y0 + u0 - b.u0 : g.box.y0 + b.u1 - u1;
    y1 = !sx ? g.box.y0 + v1 - b.v0 : sy > 0 ? g.box.y0 + u1 - b.u0 : g.box.y0 + b.u1 - u0;
    j0 = std::max(0, (int)std::floor(y0 - r.yoff));
    j1 = std::min((int)r.at.size(), (int)std::ceil(y1 - r.yoff));
}

bool Saver::ink_scan(const Rows& r, int j0, int j1, double x0, double x1)
{
    bool hit = false;
    for (int j = j0; j < j1 && !hit; j++) {
        std::pair<int16_t, int16_t> a = r.at[(size_t)j];
        hit = a.first <= a.second && r.xoff + a.first < x1 && r.xoff + a.second + 1 > x0;
    }
    return hit;
}

void Saver::keep_clash(int y, int k, const Clash& c)
{
    Clash(&r)[Clashes::kDeep] = clashes_->last[y][k][c.by];
    int i = 0;
    while (i < Clashes::kDeep - 1 && r[i].set() && !r[i].same(c))
        i++;
    std::rotate(r, r + i, r + i + 1);
    r[0] = c;
}

bool Saver::clash_again(int y, const Need& nd, Still* still, int64_t& at)
{
    at = -1;
    if (nd.kind == kTime || pair_steps_ >= pair_cap_)
        return false;
    if (nd.kind >= kP3 || !probe_)
        at = clash_path(y, nd, still);
    if (at < 0 && nd.kind < kP3 && (probe_ || nd.touch))
        at = clash_touch(y, nd);
    return at >= 0;
}

int64_t Saver::clash_path(int y, const Need& nd, Still* still)
{
    const Lane &Y = ar_.lanes[(size_t)y], &K = ar_.lanes[(size_t)nd.k];
    bool along = nd.kind >= kP3, bare = along && (Y.bare >> nd.k & 1);
    int64_t lo = !along && nd.touch ? std::min(Y.out, K.out) : INT64_MIN, at = -1;
    const Clash(&last)[Clashes::kDeep] = clashes_->last[y][nd.k][along ? kMeet : kCross];
    Path own[Clashes::kDeep];
    auto meet = [&](int i, int64_t a, int64_t b) {
        if (!letters_meet(Y, own[i], K, still[i].path, along, a, b, lo, at))
            return false;
        Clash c = last[i];
        c.at = at;
        c.t0 = Y.t0;
        keep_clash(y, nd.k, c);
        std::rotate(still, still + i, still + i + 1);
        return true;
    };
    for (int i = 0; i < Clashes::kDeep && last[i].set(); i++) {
        const Clash& c = last[i];
        letter_path(y, c.yc, c.yg, bare, small_of(Y, nd.k), own[i]);
        if (still[i].path.run.empty() || !still[i].of.same(c)) {
            letter_path(nd.k, c.kc, c.kg, bare, small_of(K, y), still[i].path);
            still[i].of = c;
        }
        int64_t was = c.at, shift = Y.t0 - c.t0;
        for (int64_t t : {was + shift, was, was + shift / 2})
            if (meet(i, t - 1, t + 1))
                return at;
    }
    for (int i = 0; i < Clashes::kDeep && last[i].set(); i++)
        if (meet(i, INT64_MIN, INT64_MAX))
            return at;
    return -1;
}

int64_t Saver::clash_touch(int y, const Need& nd)
{
    const Lane &Y = ar_.lanes[(size_t)y], &K = ar_.lanes[(size_t)nd.k];
    Touch c(Y, K, nd.kind);
    int64_t from = ar_.scene_at, end = std::min(Y.out, K.out) + kGridMs;
    bool timed = false;
    std::vector<Seg> on;
    std::vector<Box> by, bk;
    std::vector<Quad> qy, qk;
    auto judged = [&](int64_t t) {
        if (!std::exchange(timed, true))
            on = touch_times(y, nd);
        return std::any_of(on.begin(), on.end(), [&](const Seg& s) { return t >= s.a && t <= s.b; });
    };
    for (const Clash& l : clashes_->last[y][nd.k][kTouch]) {
        if (!l.set())
            break;
        Letter ly{l.yc, l.yg}, lk{l.kc, l.kg};
        int64_t shift = Y.t0 - l.t0, was = -1, step = 8 * kGridMs;
        for (int64_t w : {l.at + shift, l.at, l.at + shift / 2, l.at + shift + step, l.at + step}) {
            int64_t t = from + (w - from + kGridMs / 2) / kGridMs * kGridMs;
            if (t == was || t < from || t > end)
                continue;
            was = t;
            boxes(Y, t, Y.spec->angle, Y.ox, Y.oy, by, qy, &ly);
            boxes(K, t, Y.spec->angle, Y.ox, Y.oy, bk, qk, &lk);
            spend(1 + (int64_t)(by.size() + bk.size()));
            bool shared = false;
            if (by.empty() || bk.empty() || !touch_at(c, by[0], qy[0], bk[0], qk[0], shared) || !judged(t))
                continue;
            Clash n = l;
            n.at = t;
            n.t0 = Y.t0;
            keep_clash(y, nd.k, n);
            return t;
        }
    }
    return -1;
}

int64_t Saver::settle(int y, const std::vector<Need>& v, int64_t cap, bool glyphs, Probe* pr,
                      std::unordered_map<uint64_t, bool>* seen, bool least)
{
    Lane& Y = ar_.lanes[(size_t)y];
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
    auto apart = [&](int64_t d) {
        for (size_t j = 0; j < m; j++)
            for (const Seg& s : ys[j]) {
                int64_t a = s.a + d, b = std::min(s.b + d, Y.out + ms(tok::motion_saverWhoosh));
                for (const Seg& k : ks[j])
                    if (a < b && a < k.b && k.a < b)
                        return false;
            }
        return true;
    };
    std::vector<Stills> still(clashes_ && glyphs ? m : 0);
    std::vector<std::vector<int64_t>> vk(m);
    std::vector<char> known(m);
    auto judged = [&](int64_t d) {
        auto key = [&](size_t j) { return (uint64_t)j << 32 | (uint32_t)d; };
        auto told = [&](size_t j, bool clear, int64_t where) {
            if (seen)
                (*seen)[key(j)] = clear;
            if (pr && !clear && (where < 0 || where >= scene_end()))
                pr->whoosh = true;
            return clear;
        };
        std::fill(known.begin(), known.end(), 0);
        for (size_t j = 0; seen && j < m; j++) {
            auto at = seen->find(key(j));
            if (at != seen->end() && !told(j, at->second, -1))
                return false;
            known[j] = at != seen->end();
        }
        for (size_t j = 0; j < m; j++) {
            if (known[j])
                continue;
            vk[j] = verdict_key(y, v[j]);
            auto at = verdicts_.find(vk[j]);
            if (at != verdicts_.end() && !told(j, at->second, -1))
                return false;
            known[j] = at != verdicts_.end();
        }
        for (size_t j = 0; j < still.size(); j++) {
            int64_t where = -1;
            if (known[j] || !clash_again(y, v[j], still[j].data(), where))
                continue;
            verdicts_[vk[j]] = false;
            return told(j, false, where);
        }
        for (size_t j = 0; j < m; j++) {
            if (known[j])
                continue;
            Probe own;
            clash_ = Clash{};
            bool clear = touches_ok(y, v[j], &own), spent = own.capped || pair_steps_ >= pair_cap_;
            if (spent) {
                Y.caps |= (uint8_t)(1u << v[j].k);
                ar_.lanes[(size_t)v[j].k].caps |= (uint8_t)(1u << y);
                if (pr)
                    pr->capped = true;
                if (pr && !clear && (own.least_at < 0 || own.least_at >= scene_end()))
                    pr->whoosh = true;
                if (!clear)
                    return false;
                continue;
            }
            verdicts_[vk[j]] = clear;
            if (clashes_ && !clear && clash_.set())
                keep_clash(y, v[j].k, clash_);
            if (!told(j, clear, own.least_at))
                return false;
        }
        return true;
    };
    auto test = [&](int64_t d) {
        if (!glyphs)
            return apart(d);
        Y.t0 = t0 + d;
        bool ok = judged(d);
        Y.t0 = t0;
        return ok;
    };
    int64_t fail = -1;
    for (int64_t d : cand) {
        if (pair_steps_ >= pair_cap_) {
            if (pr)
                pr->capped = true;
            return kNever;
        }
        if (!test(d)) {
            fail = d;
            continue;
        }
        if (!least || !glyphs || !pr || fail < 0)
            return d;
        int64_t skip = std::max<int64_t>(0, (d - secs_ms(tok::motion_saverPass) - fail - 1) / kGridMs);
        for (int64_t e = fail + (skip + 1) * kGridMs; e < d && !pr->capped; e += kGridMs)
            if (test(e)) {
                d = e;
                break;
            }
        fx shift = 0;
        int64_t dur = 0;
        if (!entry(Y, shift, dur))
            return d;
        bool inside = false;
        Y.t0 = t0 + d;
        for (size_t j = 0; j < m && !inside; j++) {
            Probe q;
            touches_ok(y, v[j], &q);
            pr->capped = pr->capped || q.capped;
            double need = v[j].kind >= kP3 ? slot_need(Y.spec->angle) : px_of(tok::saverCrossGap);
            inside = q.least_at >= t0 + d && q.least_at < t0 + d + dur && q.least - need > 2;
        }
        Y.t0 = t0;
        for (int64_t e = std::max(fail + 1, d - kGridMs + 1); inside && e < d && !pr->capped; e++)
            if (test(e)) {
                d = e;
                break;
            }
        return d;
    }
    return kNever;
}

Saver::Blocker Saver::blame(int y, const std::vector<Need>& v)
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
    if (w)
        r.lane = w->k;
    return r;
}

bool Saver::hold(int y, std::vector<Need>& v, int64_t from, bool probe)
{
    if (ar_.lanes[(size_t)y].skip)
        return false;
    if (v.empty())
        return true;
    Lane& Y = ar_.lanes[(size_t)y];
    bool tile = Y.spec->src == Src::Art;
    size_t m = v.size();
    for (size_t j = 0; tile && j < m; j++) {
        const Lane& K = ar_.lanes[(size_t)v[j].k];
        if (v[j].kind == kP2 && K.brk_copy && K.brk_by == y && K.t0 > from)
            undo_break(v[j].k);
    }
    int64_t cap = std::max<int64_t>(0, hold_cap(Y, Y.t0));
    std::unordered_map<uint64_t, bool> seen;
    bool outmeet = false;
    auto wait_of = [&]() {
        Probe pr;
        int64_t d = settle(y, v, cap, true, &pr, &seen, true);
        Y.capped = pr.capped;
        outmeet = pr.whoosh;
        return d;
    };
    auto spent = [&]() {
        if (pair_steps_ < pair_cap_ && !Y.capped)
            return false;
        Y.capped = true;
        bool any = false;
        for (int pick = 0; pick < 2 && !any; pick++)
            for (const Need& nd : v) {
                auto at = verdicts_.find(verdict_key(y, nd));
                if (pick ? at == verdicts_.end() || at->second : at != verdicts_.end())
                    continue;
                Y.caps |= (uint8_t)(1u << nd.k);
                ar_.lanes[(size_t)nd.k].caps |= (uint8_t)(1u << y);
                any = true;
            }
        return true;
    };
    struct Fix {
        int k = -1, copy = 0, add = 0;
        int64_t dt = 0, hold = 0;
    };
    auto others_ok = [&](const Fix& f, Probe& pr) {
        int kk = f.k;
        Lane& K = ar_.lanes[(size_t)kk];
        for (size_t o = 0; o < ar_.lanes.size(); o++) {
            const Lane& O = ar_.lanes[o];
            int a = O.spec->angle;
            bool cross = a == 90 ? K.spec->angle != 90 : turned(a) && a == -K.spec->angle;
            Need nd;
            nd.k = (int)o;
            nd.kind = a == 90 ? kP1 : kP2;
            if ((int)o == y || (int)o == kk || !cross || O.skip || (O.spec->src != Src::Art && O.t.g.empty()) ||
                !region(K, O, nd) || touches_ok(kk, nd, &pr))
                continue;
            Need t = nd;
            t.touch = true;
            if (f.hold) {
                K.t0 -= f.hold;
                bool was = !pr.capped && touches_ok(kk, nd, &pr);
                bool kt = !was && !pr.capped && base_touch(kk, t, &pr);
                bool kf = kt && !pr.capped && touches_ok(kk, t, &pr);
                K.t0 += f.hold;
                if (was || pr.capped || (kf ? !touches_ok(kk, t, &pr) : kt && !base_touch(kk, t, &pr)))
                    return false;
                continue;
            }
            Break b = lane_break(kk);
            int by = K.brk_by;
            undo_break(kk);
            bool was = !pr.capped && touches_ok(kk, nd, &pr);
            bool kt = !was && !pr.capped && base_touch(kk, t, &pr);
            bool kf = kt && !pr.capped && touches_ok(kk, t, &pr);
            bool back = try_break(kk, b.copy, b.add);
            if (back)
                K.brk_by = by;
            if (!back || was || pr.capped || (kf ? !touches_ok(kk, t, &pr) : kt && !base_touch(kk, t, &pr)))
                return false;
        }
        return true;
    };
    auto way = [&](int64_t wait, bool entry) {
        int64_t t0 = Y.t0;
        std::vector<char> rep(m, 0);
        std::vector<std::vector<Seg>> ys(m), kall(m);
        std::vector<std::vector<std::vector<Seg>>> ks(m);
        std::vector<std::pair<double, double>> runs;
        for (size_t j = 0; j < m; j++) {
            const Lane& K = ar_.lanes[(size_t)v[j].k];
            rep[j] = v[j].kind == kP2 && K.spec->src != Src::Art && K.period && !K.count && !K.brk_copy &&
                     !K.t.g.empty() && px_of(K.spec->speed) != 0;
            spans_of(y, v[j], ys[j], kall[j]);
            for (int c = 0; rep[j] && c < 255; c++) {
                std::vector<Seg> s;
                if (!copy_occupy(K, c, v[j].rk0, v[j].rk1, v[j].rkv0, v[j].rkv1, cross_gap(v[j].touch), runs, s))
                    break;
                if (probe_)
                    clip_out(s, K.out);
                ks[j].push_back(std::move(s));
            }
        }
        Probe pr;
        auto hit = [&](size_t j, int64_t d, const std::vector<Seg>& on, int64_t dt) {
            int64_t w = probe_ ? 0 : ms(tok::motion_saverWhoosh), out = ar_.lanes[(size_t)v[j].k].out + w;
            for (const Seg& s : ys[j]) {
                int64_t a = s.a + d, b = std::min(s.b + d, Y.out + w);
                for (const Seg& k : on) {
                    int64_t ka = k.a + dt, kb = dt || probe_ ? std::min(k.b + dt, out) : k.b;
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
        auto shift_for = [&](size_t j, int64_t d, int copy, Fix& f) {
            const Lane& K = ar_.lanes[(size_t)v[j].k];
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
                Fix g{v[j].k, copy, add, (int64_t)std::ceil(add * 1000 / sp)};
                if (dt && clear(j, d, g) && try_break(g.k, g.copy, g.add)) {
                    undo_break(g.k);
                    f = g;
                    return true;
                }
            }
            return false;
        };
        auto hold_for = [&](size_t j, int64_t d, Fix& f) {
            int k = v[j].k;
            const Lane& K = ar_.lanes[(size_t)k];
            Need nd;
            nd.k = y;
            nd.kind = kP2;
            if (v[j].kind != kP2 || K.spec->src == Src::Art || K.t0 <= from || K.t0 < t0 || !region(K, Y, nd))
                return false;
            Y.t0 = t0 + d;
            Probe q;
            int64_t dr = settle(k, {nd}, std::max<int64_t>(0, hold_cap(K, K.t0)), true, &q);
            pr.capped = pr.capped || q.capped;
            Y.t0 = t0;
            if (dr == kNever || dr <= 0)
                return false;
            f = Fix{k, 0, 0, dr, dr};
            return true;
        };
        auto fix = [&](size_t j, int64_t d, Fix& f) {
            f = Fix{};
            if (clear(j, d, f))
                return true;
            int c = 0;
            while (rep[j] && c < (int)ks[j].size() && !hit(j, d, ks[j][(size_t)c], 0))
                c++;
            if (rep[j] && c < (int)ks[j].size() && c >= 1 && shift_for(j, d, c, f))
                return true;
            return hold_for(j, d, f);
        };
        auto solve = [&](int64_t d, std::vector<Fix>& fs, int64_t& sh) {
            fs.clear();
            sh = d;
            for (size_t j = 0; j < m; j++) {
                Fix f;
                if (!fix(j, d, f))
                    return false;
                if (f.k >= 0) {
                    fs.push_back(f);
                    sh = std::max(sh, f.dt);
                }
            }
            return true;
        };
        auto put = [&](const std::vector<Fix>& fs, bool on) {
            size_t a = 0;
            for (; on && a < fs.size(); a++)
                if (fs[a].hold)
                    ar_.lanes[(size_t)fs[a].k].t0 += fs[a].hold;
                else if (try_break(fs[a].k, fs[a].copy, fs[a].add))
                    ar_.lanes[(size_t)fs[a].k].brk_by = y;
                else
                    break;
            for (size_t i = on ? a : fs.size(); !on && i > 0; i--)
                if (fs[i - 1].hold)
                    ar_.lanes[(size_t)fs[i - 1].k].t0 -= fs[i - 1].hold;
                else
                    undo_break(fs[i - 1].k);
            return a;
        };
        auto apply = [&](const std::vector<Fix>& fs) {
            size_t a = put(fs, true);
            bool ok = a == fs.size();
            for (size_t i = 0; ok && i < fs.size(); i++)
                ok = others_ok(fs[i], pr);
            if (!ok)
                put(std::vector<Fix>(fs.begin(), fs.begin() + (std::ptrdiff_t)a), false);
            for (size_t i = 0; ok && i < fs.size(); i++) {
                if (!fs[i].hold)
                    continue;
                ar_.lanes[(size_t)fs[i].k].block = Blocker{y};
                note_pair(fs[i].k, y, 'h', (double)fs[i].hold);
                for (Cross& r : ar_.crosses) {
                    r.am += r.m == fs[i].k && r.am >= 0 ? fs[i].hold : 0;
                    r.ax += r.x == fs[i].k && r.ax >= 0 ? fs[i].hold : 0;
                }
            }
            return ok;
        };
        auto done = [&](int64_t d) {
            Y.t0 = t0;
            Y.capped = Y.capped || pr.capped;
            return d;
        };
        auto judged = [&](int64_t d, const std::vector<Fix>& fs) {
            size_t a = put(fs, true);
            bool ok = a == fs.size();
            Y.t0 = t0 + d;
            for (size_t j = 0; ok && j < m; j++)
                ok = touches_ok(y, v[j], &pr);
            Y.t0 = t0;
            put(std::vector<Fix>(fs.begin(), fs.begin() + (std::ptrdiff_t)a), false);
            return ok;
        };
        std::vector<int64_t> cand{0};
        auto ends = [&](size_t j, const std::vector<Seg>& on) {
            for (const Seg& k : on)
                for (const Seg& q : ys[j])
                    if (k.b > q.a && k.b - q.a <= cap)
                        cand.push_back(k.b - q.a);
        };
        for (size_t j = 0; j < m; j++) {
            ends(j, kall[j]);
            for (size_t c = 0; entry && c < ks[j].size(); c++)
                ends(j, ks[j][c]);
        }
        std::sort(cand.begin(), cand.end());
        cand.erase(std::unique(cand.begin(), cand.end()), cand.end());
        std::vector<Fix> fs, best;
        int64_t sh = 0, bd = entry ? kNever : wait, bs = bd;
        for (int64_t d : cand) {
            if ((entry && pr.capped) || (bs != kNever && d >= bs))
                break;
            if (solve(d, fs, sh) && (bs == kNever || sh < bs || (!entry && sh == bs && d < bd)) && judged(d, fs)) {
                bd = d;
                bs = sh;
                best = fs;
            }
        }
        if (!best.empty() && !apply(best))
            bd = entry ? kNever : wait;
        return done(bd);
    };
    auto smaller = [&](int64_t d) {
        uint8_t was = Y.small;
        std::vector<uint8_t> kw(m);
        for (size_t j = 0; j < m; j++)
            kw[j] = ar_.lanes[(size_t)v[j].k].small;
        for (size_t j = 0; j < m; j++) {
            const Lane& K = ar_.lanes[(size_t)v[j].k];
            if (v[j].kind != kTime && K.spec->src != Src::Art && K.spec->src != Src::Time &&
                K.spec->src2 != Src::Time && !(Y.small >> v[j].k & 1) && !touches_ok(y, v[j])) {
                Y.small |= (uint8_t)(1u << v[j].k);
                ar_.lanes[(size_t)v[j].k].small |= (uint8_t)(1u << y);
            }
        }
        if (Y.small == was)
            return d;
        bool om = outmeet;
        seen.clear();
        int64_t e = wait_of();
        if (e != kNever && (d == kNever || e < d))
            return e;
        Y.small = was;
        for (size_t j = 0; j < m; j++)
            ar_.lanes[(size_t)v[j].k].small = kw[j];
        seen.clear();
        outmeet = om;
        return d;
    };
    int64_t d = chained(kChainHold, wait_of);
    if (d == kNever && spent())
        return false;
    if (d == kNever && !probe && outmeet) {
        bool wc = false;
        d = chained(kChainWhoosh, [&] { return whoosh_hold(y, v, cap, wc); });
        Y.capped = Y.capped || wc;
    }
    if (d == kNever && spent())
        return false;
    if (tile && d != 0)
        d = chained(kChainGap, [&] { return way(d, false); });
    if (d == kNever && spent())
        return false;
    if (d == kNever && tile)
        d = chained(kChainGap, [&] { return way(kNever, true); });
    if (d == kNever && spent())
        return false;
    auto kept = [&](int64_t start) {
        const Need* f = nullptr;
        for (const Need& nd : v)
            if (!touches_ok(y, nd)) {
                f = &nd;
                break;
            }
        if (spent())
            return -1;
        if (!f)
            return 1;
        int by = f->k;
        Y.block.lane = by;
        auto stay = [&]() {
            int first = -1;
            for (Need& nd : v) {
                bool clear = touches_ok(y, nd);
                first = first < 0 && !clear ? nd.k : first;
                nd.touch = nd.touch || (nd.kind < kP3 && !clear);
            }
            Y.block.lane = first >= 0 ? first : by;
            return first >= 0 ? 2 : 1;
        };
        if (Y.probed && !Y.probe_hit)
            return 3;
        if (Y.probed) {
            Y.t0 = start;
            return stay();
        }
        int64_t at = Y.t0, top = pair_cap_;
        std::vector<uint8_t> caps;
        for (const Lane& l : ar_.lanes)
            caps.push_back(l.caps);
        Y.t0 = start;
        probe_ = true;
        pair_cap_ = top == INT64_MAX ? pair_steps_ + kPairSteps : std::min(top, kPairSteps);
        bool hit = hold(y, v, from, true);
        probe_ = false;
        bool mine = top == INT64_MAX, reached = pair_steps_ >= pair_cap_, own = mine && !hit && reached;
        bool capped = !mine && spent();
        pair_cap_ = top;
        Y.capped = Y.capped && !mine;
        Y.probed = Y.probed || (mine && reached);
        Y.probe_hit = Y.probed && hit;
        if (mine && hit)
            for (size_t i = 0; i < ar_.lanes.size(); i++)
                ar_.lanes[i].caps = caps[i];
        if (own || !hit || capped) {
            Y.t0 = at;
            Y.block.lane = by;
            return own ? 3 : capped ? -1 : 0;
        }
        return stay();
    };
    if (d == kNever) {
        Y.block = blame(y, v);
        int k = Y.block.lane;
        auto at = std::find_if(v.begin(), v.end(), [&](const Need& nd) { return nd.k == k; });
        if (!tile && k >= 0 && at != v.end() && at->kind < kP3 && ar_.lanes[(size_t)k].t0 > from &&
            ar_.lanes[(size_t)k].t0 >= Y.t0 && !ar_.lanes[(size_t)k].skip) {
            Lane& K = ar_.lanes[(size_t)k];
            Need nd;
            nd.k = y;
            nd.kind = at->kind;
            nd.touch = at->touch;
            if (region(K, Y, nd)) {
                bool held = chained(kChainOther, [&] {
                    int64_t kc = std::max<int64_t>(0, hold_cap(K, K.t0));
                    int64_t d2 = probe ? settle(k, {nd}, kc, false) : kNever;
                    if (d2 == kNever)
                        d2 = settle(k, {nd}, kc, true);
                    if (d2 == kNever)
                        return false;
                    Probe q;
                    K.t0 += d2;
                    if (others_ok(Fix{k, 0, 0, d2, d2}, q)) {
                        K.block = Blocker{y};
                        note_pair(k, y, 'h', (double)d2);
                        return true;
                    }
                    K.t0 -= d2;
                    Y.capped = Y.capped || q.capped;
                    return false;
                });
                if (held)
                    return true;
                if (spent())
                    return false;
            }
        }
        if (probe)
            return false;
        bool gc = false;
        if (!tile && chained(kChainGap, [&] { return self_gap(y, v, gc); }))
            return true;
        Y.capped = Y.capped || gc;
        if (spent())
            return false;
        std::vector<double> near(ar_.lanes.size(), -1);
        for (size_t o = 0; o < ar_.lanes.size(); o++) {
            const Lane& O = ar_.lanes[o];
            Need e;
            e.k = (int)o;
            e.kind = kP3;
            Probe q;
            if ((int)o != y && !O.skip && (O.spec->src == Src::Art || !O.t.g.empty()) &&
                O.spec->angle == Y.spec->angle && (apart_ok(y, e, &q) || !q.capped))
                near[o] = q.least;
        }
        int64_t walked = Y.walk;
        std::vector<Need> w;
        int64_t ms0 = pair_steps_;
        int64_t e = cross_move(y, from, [&]() {
            w.clear();
            for (size_t o = 0; o < ar_.lanes.size(); o++) {
                const Lane& O = ar_.lanes[o];
                Need nd;
                nd.k = (int)o;
                nd.kind = pair_kind(Y.spec->angle, O.spec->angle, tile || O.spec->src == Src::Art);
                if ((int)o == y || O.skip || (O.spec->src != Src::Art && O.t.g.empty()) || nd.kind < 0 ||
                    nd.kind >= kP3 || !region(Y, O, nd))
                    continue;
                for (const Need& u : v)
                    nd.touch = nd.touch || (u.k == nd.k && u.kind == nd.kind && u.touch);
                w.push_back(nd);
            }
            for (const Need& u : v)
                if (u.kind == kTime)
                    w.push_back(u);
            Probe pr;
            int64_t c = std::max<int64_t>(0, hold_cap(Y, Y.t0));
            int64_t g = w.empty() ? 0 : settle(y, w, c, true, &pr, nullptr, true);
            Y.capped = Y.capped || pr.capped;
            if (g == kNever || pr.capped)
                return kNever;
            bool ok = true;
            Y.t0 += g;
            for (size_t o = 0; ok && o < ar_.lanes.size(); o++)
                if (near[o] >= 0) {
                    Need nd;
                    nd.k = (int)o;
                    nd.kind = kP3;
                    Probe q;
                    bool a = apart_ok(y, nd, &q);
                    ok = !q.capped && (a || q.least >= near[o] - 1e-6);
                }
            Y.t0 -= g;
            return ok ? g : kNever;
        });
        chain_[kChainMove] += pair_steps_ - ms0;
        if (e != kNever) {
            std::vector<Need> keep;
            double y0 = 0, y1 = 0, yn = pen_n(Y);
            ink_rel(Y, y0, y1);
            for (const Need& u : v)
                if (u.kind == kP3 || u.kind == kP3Tile) {
                    const Lane& S = ar_.lanes[(size_t)u.k];
                    double s0 = 0, s1 = 0, sn = pen_n(S);
                    Need e3 = u;
                    ink_rel(S, s0, s1);
                    if (strip(Y, S, y0 + yn, y1 + yn, s0 + sn, s1 + sn, e3))
                        keep.push_back(e3);
                } else
                    for (const Need& x : w)
                        if (x.k == u.k && x.kind == u.kind) {
                            keep.push_back(x);
                            break;
                        }
            v = std::move(keep);
            Y.t0 += e;
            if (Y.block.lane >= 0)
                note_pair(y, Y.block.lane, 'x', (double)std::abs(Y.walk - walked) / 65536.0);
            return true;
        }
        bool xc = !tile && Y.capped && pair_steps_ < pair_cap_;
        Y.capped = Y.capped && !xc;
        if (spent())
            return false;
        if (!tile && Y.spec->src != Src::Time && Y.spec->src2 != Src::Time) {
            int64_t s = chained(kChainSmall, [&] { return smaller(kNever); });
            if (s != kNever) {
                Blocker b = s > 0 ? blame(y, v) : Blocker{};
                if (b.lane >= 0) {
                    Y.block = b;
                    note_pair(y, b.lane, 'h', (double)s);
                }
                Y.t0 += s;
                return true;
            }
            if (spent())
                return false;
        }
        int64_t t0 = Y.t0;
        if (tile)
            Y.t0 = std::max(ar_.scene_at + secs_ms(Y.spec->in), from + 1);
        int keep = kept(t0);
        if (Y.capped)
            return false;
        if (keep == 1)
            return true;
        Y.unfit = true;
        if (keep == 0 && !tile && Y.period)
            Y.t0 += bound(Y);
        return tile ? keep > 0 : keep == 2;
    }
    if (d > 0) {
        Blocker b = blame(y, v);
        if (b.lane >= 0) {
            Y.block = b;
            note_pair(y, b.lane, 'h', (double)d);
        }
    }
    Y.t0 += d;
    return true;
}

void Saver::schedule(int64_t from)
{
    size_t n = ar_.lanes.size();
    ar_.crosses.clear();
    for (Lane& l : ar_.lanes) {
        l.capped = l.unfit = l.probed = l.probe_hit = l.cross_cap = false;
        if (l.t0 > from) {
            l.brk_copy = 0;
            l.brk_edge = l.brk_start = 0;
            l.brk_by = -1;
        }
    }
    std::vector<std::vector<Need>> need(n);
    rewalk_ = false;
    auto live = [&](size_t i) {
        return !ar_.lanes[i].skip && (ar_.lanes[i].spec->src == Src::Art || !ar_.lanes[i].t.g.empty());
    };
    auto text = [&](size_t i) { return ar_.lanes[i].spec->src != Src::Art; };
    auto started = [&](size_t i) { return ar_.lanes[i].t0 <= from; };
    auto pair = [&](size_t y, size_t k, int kind) {
        Need v;
        v.k = (int)k;
        v.kind = kind;
        if (kind < kP3 && !region(ar_.lanes[y], ar_.lanes[k], v))
            return;
        need[y].push_back(v);
    };
    for (size_t y = 0; y < n; y++)
        if (live(y) && !started(y) && ar_.lanes[y].spec->angle != 90) {
            for (size_t k = 0; k < n; k++)
                if (live(k) && ar_.lanes[k].spec->angle == 90)
                    pair(y, k, kP1);
            hold((int)y, need[y], from);
        }
    int a = anchor();
    int axis = a >= 0 ? ar_.lanes[(size_t)a].spec->angle : 0;
    for (size_t x = 0; x < n && turned(axis); x++) {
        if (!live(x) || ar_.lanes[x].spec->angle != -axis)
            continue;
        std::vector<size_t> mains;
        for (size_t m = 0; m < n; m++) {
            Need v;
            if (live(m) && ar_.lanes[m].spec->angle == axis && !(started(x) && started(m)) &&
                region(ar_.lanes[x], ar_.lanes[m], v))
                mains.push_back(m);
        }
        std::vector<char> first(mains.size(), 0);
        for (size_t round = 0; round <= mains.size() && !ar_.lanes[x].skip; round++) {
            bool more = false;
            for (size_t j = 0; j < mains.size(); j++) {
                Need v;
                if (first[j] || !region(ar_.lanes[x], ar_.lanes[mains[j]], v))
                    continue;
                std::vector<Seg> sx, sm;
                double gap = px_of(tok::saverCrossGap);
                occupy(ar_.lanes[x], v.ry0, v.ry1, v.ryv0, v.ryv1, gap, sx);
                occupy(ar_.lanes[mains[j]], v.rk0, v.rk1, v.rkv0, v.rkv1, gap, sm);
                Cross r{(int)x, (int)mains[j], v.ry0, v.ry1, v.rk0, v.rk1,
                        sx.empty() ? -1 : sx[0].a - ar_.scene_at, sm.empty() ? -1 : sm[0].a - ar_.scene_at, false};
                bool tx = text(x) || started(x), tm = text(mains[j]) || started(mains[j]);
                r.kept = !sx.empty() && !sm.empty() && (tx != tm ? tx : keeps(x, mains[j], sx[0].a, sm[0].a, from));
                auto at = std::find_if(ar_.crosses.begin(), ar_.crosses.end(),
                                       [&](const Cross& c) { return c.x == r.x && c.m == r.m; });
                if (at == ar_.crosses.end())
                    ar_.crosses.push_back(r);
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
            hold((int)x, need[x], from);
        }
        for (size_t j = 0; j < mains.size() && !ar_.lanes[x].skip; j++)
            if (!first[j]) {
                pair(mains[j], x, kP2);
                hold((int)mains[j], need[mains[j]], from);
            }
    }
    for (size_t i = 0; i < n; i++) {
        std::vector<Need> on;
        for (Need e : need[i])
            if (e.kind >= kP3 || region(ar_.lanes[i], ar_.lanes[(size_t)e.k], e))
                on.push_back(e);
        need[i] = std::move(on);
    }
    std::vector<double> b0(n), b1(n), c0(n), c1(n);
    auto bands = [&] {
        for (size_t i = 0; i < n; i++)
            if (live(i)) {
                const Lane& L = ar_.lanes[i];
                ink_rel(L, b0[i], b1[i]);
                double at = pen_n(L);
                b0[i] += at;
                b1[i] += at;
                c1[i] = at - (L.spec->angle == 90 ? -1 : 1) * L.walk / 65536.0;
                c0[i] = c1[i] + cap_top(L) / 65536.0;
            }
    };
    bands();
    int64_t most = secs_ms(tok::motion_saverPass);
    bool minor = ar_.scene == H || ar_.scene == E || ar_.scene == M || ar_.scene == N;
    std::vector<int64_t> held(n, 0);
    std::vector<char> seen(n * n, 0);
    auto rev = [&](size_t q, std::vector<Need> nv) {
        for (size_t o = 0; o < n; o++)
            for (const Need& e : need[o])
                if (e.k == (int)q && e.kind < kP3) {
                    Need r;
                    r.k = (int)o;
                    r.kind = e.kind;
                    r.touch = e.touch;
                    if (region(ar_.lanes[q], ar_.lanes[o], r))
                        nv.push_back(r);
                }
        return nv;
    };
    auto delay = [&] {
        int64_t s = 0;
        for (const Lane& l : ar_.lanes)
            s += l.skip ? 0 : l.t0 - std::max(ar_.scene_at + secs_ms(l.spec->in), from + 1);
        return s;
    };
    std::vector<char> tried(n * n, 0);
    for (Lane& l : ar_.lanes)
        l.fresh = 0;
    ar_.pack_passes = 0;
    for (size_t pass = 0; pass <= n * n; pass++) {
        ar_.pack_passes++;
        bool found = false;
        std::vector<int64_t> ca(n), cb(n);
        for (size_t i = 0; i < n; i++)
            window(ar_.lanes[i], ca[i], cb[i]);
        auto take = [&](size_t h, size_t o, int64_t d, const std::vector<Need>& nv) {
            Lane &H = ar_.lanes[h], &O = ar_.lanes[o];
            H.stuck &= (uint8_t)~(1u << o);
            O.stuck &= (uint8_t)~(1u << h);
            if (!d) {
                note_pair((int)h, (int)o, 'h', 0);
                return;
            }
            Blocker b = blame((int)h, nv);
            if (b.lane >= 0)
                H.block = b;
            H.t0 += d;
            held[h] += d;
            found = true;
            note_pair((int)h, (int)o, 'h', (double)d);
            for (size_t q = 0; q < n; q++)
                if (q != o && q != h)
                    seen[std::min(q, h) * n + std::max(q, h)] = 0;
        };
        for (size_t x = 0; x < n; x++)
            for (size_t z = x + 1; z < n; z++) {
                if (seen[x * n + z] || !live(x) || !live(z) || ar_.lanes[x].spec->angle != ar_.lanes[z].spec->angle ||
                    (started(x) && started(z)) || !(ca[x] < cb[z] && ca[z] < cb[x]))
                    continue;
                bool xk = keeps(x, z, ca[x], ca[z], from);
                size_t y = xk ? z : x, k = xk ? x : z;
                Lane &Y = ar_.lanes[y], &K = ar_.lanes[k];
                Need v;
                v.k = (int)k;
                v.kind = text(x) && text(z) ? kP3 : kP3Tile;
                if (!strip(Y, K, b0[y], b1[y], b0[k], b1[k], v))
                    continue;
                seen[x * n + z] = 1;
                if (Y.rows >> k & 1)
                    continue;
                bool late = (Y.stuck | Y.late) >> k & 1, once = Y.spec->src == Src::Art || !Y.spec->repeat;
                double over = std::min(c1[y], c1[k]) - std::max(c0[y], c0[k]);
                bool row = over > std::min(c1[y] - c0[y], c1[k] - c0[k]) / 2;
                double vy = (Y.spec->speed >= 0 ? 1 : -1) * std::abs(px_of(Y.spec->speed));
                double vk = (K.spec->speed >= 0 ? 1 : -1) * std::abs(px_of(K.spec->speed));
                int period = std::max(Y.period, K.period);
                double drift = std::abs(vy - vk) * (std::min(cb[y], cb[k]) - std::max(ca[y], ca[k])) / 1000.0;
                bool sweep = period > 0 && drift >= period;
                auto& ny = need[y];
                auto same = [&](const Need& e) { return (e.kind == kP3 || e.kind == kP3Tile) && e.k == (int)k; };
                ny.erase(std::remove_if(ny.begin(), ny.end(), same), ny.end());
                ny.push_back(v);
                bool capped = false, tcap = false;
                int64_t hy = std::max<int64_t>(0, hold_cap(Y, Y.t0));
                int64_t cap = late ? hy : sweep ? 0 : std::max<int64_t>(0, std::min(hy, most - held[y]));
                auto own = [&](int c, int64_t at, bool& cut) {
                    return chained(c, [&] { return near_hold((int)y, rev(y, ny), at, cut); });
                };
                auto tgap = [&](size_t p, size_t q) {
                    return chained(kChainGap, [&] { return tile_gap((int)p, (int)q, from, tcap); });
                };
                int64_t d = late && !once ? kNever : own(kChainHold, cap, capped);
                if (d == kNever && !capped && !late && row && minor && !(Y.bare >> k & 1)) {
                    Y.bare |= (uint8_t)(1u << k);
                    K.bare |= (uint8_t)(1u << y);
                    d = own(kChainHold, cap, capped);
                }
                if (d == kNever && !capped && !late && row) {
                    late = true;
                    if (once)
                        d = own(kChainHold, hy, capped);
                }
                if (late) {
                    Y.late |= (uint8_t)(1u << k);
                    K.late |= (uint8_t)(1u << y);
                }
                if (d == kNever && !capped && late && once && text(y) && time_lane(*K.spec)) {
                    bool wc = false;
                    d = chained(kChainWhoosh, [&] { return whoosh_hold((int)y, rev(y, ny), hy, wc); });
                    capped = capped || wc;
                }
                if (d == kNever && !capped && late && tgap(y, k))
                    d = 0;
                capped = capped || tcap;
                if (d == kNever && !capped && late && !started(k) && (K.spec->src == Src::Art || !K.spec->repeat)) {
                    Need w;
                    w.k = (int)y;
                    w.kind = v.kind;
                    if (strip(K, Y, b0[k], b1[k], b0[y], b1[y], w)) {
                        auto& nk = need[k];
                        auto mine = [&](const Need& e) {
                            return (e.kind == kP3 || e.kind == kP3Tile) && e.k == (int)y;
                        };
                        nk.erase(std::remove_if(nk.begin(), nk.end(), mine), nk.end());
                        nk.push_back(w);
                        int64_t hk = std::max<int64_t>(0, hold_cap(K, K.t0));
                        int64_t e = chained(kChainOther, [&] { return near_hold((int)k, rev(k, nk), hk, capped); });
                        if (e != kNever) {
                            ny.pop_back();
                            take(k, y, e, nk);
                            continue;
                        }
                        nk.pop_back();
                    }
                }
                if (d == kNever && !capped && late && tgap(k, y))
                    d = 0;
                capped = capped || tcap;
                if (d == kNever && !capped && late && v.kind == kP3 && !(Y.small >> k & 1) &&
                    Y.spec->src != Src::Time && Y.spec->src2 != Src::Time && K.spec->src != Src::Time &&
                    K.spec->src2 != Src::Time) {
                    uint8_t sy = Y.small, sk = K.small;
                    Y.small |= (uint8_t)(1u << k);
                    K.small |= (uint8_t)(1u << y);
                    bool sc = false;
                    d = own(kChainSmall, once ? hy : 0, sc);
                    capped = capped || sc;
                    if (d == kNever) {
                        Y.small = sy;
                        K.small = sk;
                    }
                }
                if (d != kNever) {
                    take(y, k, d, ny);
                    continue;
                }
                ny.pop_back();
                if (capped) {
                    Y.caps |= (uint8_t)(1u << k);
                    K.caps |= (uint8_t)(1u << y);
                } else if (row) {
                    Y.rows |= (uint8_t)(1u << k);
                    K.rows |= (uint8_t)(1u << y);
                    note_pair((int)y, (int)k, 'r', 0);
                } else if (!late) {
                    note_pair((int)y, (int)k, 'w', 0);
                    Y.slots |= (uint8_t)(1u << k);
                    K.slots |= (uint8_t)(1u << y);
                    Y.fresh |= (uint8_t)(1u << k);
                    K.fresh |= (uint8_t)(1u << y);
                    rewalk_ = true;
                }
            }
        for (size_t x = 0; x < n; x++)
            for (size_t z = x + 1; z < n; z++) {
                int64_t xa = 0, xb = 0, za = 0, zb = 0;
                if (tried[x * n + z] || !live(x) || !live(z) || text(x) || text(z) || (started(x) && started(z)))
                    continue;
                window(ar_.lanes[x], xa, xb);
                window(ar_.lanes[z], za, zb);
                if (xa >= zb || za >= xb)
                    continue;
                size_t y = keeps(x, z, xa, za, from) ? z : x, k = y == x ? z : x;
                Need t, u;
                t.k = (int)k;
                t.kind = kTime;
                u.k = (int)y;
                u.kind = kTime;
                auto& ny = need[y];
                auto timed = [](const std::vector<Need>& v, size_t o) {
                    return std::any_of(v.begin(), v.end(),
                                       [&](const Need& e) { return e.kind == kTime && e.k == (int)o; });
                };
                bool fresh = !timed(ny, k);
                if (fresh)
                    ny.push_back(t);
                bool capped = false;
                int64_t hy = std::max<int64_t>(0, hold_cap(ar_.lanes[y], ar_.lanes[y].t0));
                int64_t d = chained(kChainHold, [&] { return near_hold((int)y, rev(y, ny), hy, capped); });
                int64_t ta = d == kNever ? kNever : delay() + d, tb = kNever;
                std::vector<Lane> was;
                std::vector<Cross> wc;
                std::vector<PairLog> wp;
                if (!started(k) && !capped) {
                    was = ar_.lanes;
                    wc = ar_.crosses;
                    wp = plog_;
                    Lane& K = ar_.lanes[k];
                    K.t0 = std::max(ar_.scene_at + secs_ms(K.spec->in), from + 1);
                    K.unfit = K.capped = false;
                    std::vector<Need> nk = rev(k, need[k]);
                    if (!timed(nk, y))
                        nk.push_back(u);
                    if (hold((int)k, nk, from) && !ar_.lanes[k].unfit && !ar_.lanes[k].capped)
                        tb = delay();
                    std::swap(ar_.lanes, was);
                    std::swap(ar_.crosses, wc);
                    std::swap(plog_, wp);
                }
                if (tb != kNever && (ta == kNever || tb < ta)) {
                    if (fresh)
                        ny.pop_back();
                    ar_.lanes = std::move(was);
                    ar_.crosses = std::move(wc);
                    plog_ = std::move(wp);
                    bands();
                    if (!timed(need[k], y))
                        need[k].push_back(u);
                    int64_t h = ar_.lanes[k].t0 - std::max(ar_.scene_at + secs_ms(ar_.lanes[k].spec->in), from + 1);
                    if (h > 0)
                        note_pair((int)k, (int)y, 'h', (double)h);
                    std::fill(seen.begin(), seen.end(), 0);
                    found = true;
                    continue;
                }
                if (d != kNever) {
                    take(y, k, d, ny);
                    continue;
                }
                if (fresh)
                    ny.pop_back();
                tried[x * n + z] = 1;
                ar_.lanes[y].unfit = true;
                ar_.lanes[y].block = Blocker{(int)k};
            }
        if (!found)
            break;
    }
    for (size_t i = 0; i < n; i++) {
        Lane& L = ar_.lanes[i];
        if (!live(i) || started(i) || L.unfit || L.capped)
            continue;
        for (const Need& nd : need[i]) {
            Need e = nd;
            Lane& K = ar_.lanes[(size_t)e.k];
            if (e.kind >= kP3 || !live((size_t)e.k) || ((L.caps >> e.k | K.caps >> i) & 1) || !region(L, K, e))
                continue;
            std::vector<int64_t> vk = verdict_key((int)i, e);
            auto at = verdicts_.find(vk);
            Probe pr;
            bool ok = at != verdicts_.end() ? at->second : touches_ok((int)i, e, &pr);
            if (!pr.capped && pair_steps_ < pair_cap_ && at == verdicts_.end())
                verdicts_[vk] = ok;
            if (ok)
                continue;
            if (pr.capped) {
                L.caps |= (uint8_t)(1u << e.k);
                K.caps |= (uint8_t)(1u << i);
                continue;
            }
            L.unfit = true;
            L.block = Blocker{e.k};
            break;
        }
    }
}

int Saver::draw(bool other)
{
    if (pin_ >= 0)
        return std::exchange(pin_, -1);
    return draw_on(ar_.rng, other);
}

int Saver::draw_on(std::mt19937& rng, bool other) const
{
    if (walk_)
        return walk_at_;
    if (!other)
        return std::uniform_int_distribution<int>(0, kTemplates - 1)(rng);
    int n = std::uniform_int_distribution<int>(0, kTemplates - 2)(rng);
    return n >= ar_.scene ? n + 1 : n;
}

[[gnu::section(".saverstart.scene_end")]]
int64_t Saver::scene_end() const { return ar_.scene_at + secs_ms(length(ar_.scene)); }

[[gnu::section(".saverstart.whoosh_end")]]
int64_t Saver::whoosh_end() const { return scene_end() + ms(tok::motion_saverWhoosh) + ar_.wdelay; }

[[gnu::section(".saverstart.out_at")]]
int64_t Saver::out_at() const { return hold_at_ < 0 ? kNever : hold_at_ + ms(tok::motion_saverNpHold); }

[[gnu::section(".saverstart.next_at")]]
int64_t Saver::next_at() const
{
    if (start_at_ >= 0)
        return hold_at_ < 0 ? kNever : out_at() + ms(tok::motion_saverFade) + black_;
    return whoosh_end() + ar_.gap;
}

[[gnu::section(".saverstart.lay_waits")]]
bool Saver::lay_waits(int64_t now) const
{
    return start_at_ >= 0 && hold_at_ >= 0 && now < out_at() - kLayLeadMs && ground_moving(now);
}

[[gnu::section(".saverstart.stage")]]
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
    if (now < ar_.scene_at)
        return Stage::Gap;
    if (now < scene_end())
        return Stage::Scene;
    if (now < whoosh_end())
        return Stage::Whoosh;
    return Stage::Gap;
}

[[gnu::section(".saverstart.step")]]
void Saver::step(int64_t now)
{
    Scope scope(Fit::Kept, "saver");
    ar_.step_at = now;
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
        if (hold_at_ >= 0 && !ilude_ && ((now >= ask_from_ + kAskHoldMs && !lay_waits(now)) || now >= next_at())) {
            if (next_scene(false, next_at(), now)) {
                ilude_ = true;
                ilude_scene_ = true;
                after_change_ = false;
                mark_++;
                want_all(now);
            } else if (now >= next_at()) {
                black_ += now + kHeldTickMs - next_at();
            }
        }
        if (ilude_ && now >= next_at()) {
            start_at_ = -1;
            ilude_ = false;
        }
    }
    if (cut_due_ < 0 && mv_want_ &&
        (ilude_scene_ || (start_at_ < 0 && now >= whoosh_end()))) {
        drop_ground();
        mv_begin();
        return;
    }
    if (start_at_ < 0 && cut_due_ < 0) {
        while (now >= whoosh_end()) {
            int64_t at = next_at();
            if (!next_scene(!after_change_, at, now)) {
                ar_.gap += now >= at ? now + kHeldTickMs - at : 0;
                break;
            }
            ilude_scene_ = false;
            after_change_ = false;
        }
        if (sliced_ && !search_ && !mv_want_ && now >= scene_end() - kSearchMs && now < whoosh_end())
            next_scene(!after_change_, next_at(), now);
    }
    if (search_ && search_->again) {
        if (now + kWordSlackMs / 2 >= ar_.scene_at)
            move_by(now + 2 * kWordSlackMs - ar_.scene_at);
        int64_t at = search_->at;
        if (search_->done && take(std::max(at, now + kHeldTickMs), now)) {
            mark_++;
            want_all(now);
        } else if (!search_) {
            seek_words(std::max(at, now));
        }
    }
    if (!ar_.lanes.empty() && now < ar_.scene_at && !lay_waits(now)) {
        int64_t p = pos_at_ ? pos_at_(ar_.scene_at) : -1;
        if (want_words_ != ar_.words ||
            (ar_.words && std::abs(p - ar_.start_pos) > kWordSlackMs && start_line(*ar_.words, p) != ar_.start))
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
    if (!same && (fill || st == Stage::Black || (st == Stage::Scene && ar_.latch_due) ||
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
        ar_.latch_due = false;
    std::string tm;
    bool read = false;
    for (Lane& l : ar_.lanes) {
        bool soon = !l.skip && now < lane_on(l) && now >= lane_on(l) - kLeadMs;
        if (l.time.empty() || !(soon || lane_in(l, now)))
            continue;
        if (!read) {
            tm = time_text();
            read = true;
        }
        if (!tm.empty() && tm != l.time) {
            int period = l.period, count = l.count;
            int copy = l.brk_copy;
            int64_t edge = l.brk_edge, start = l.brk_start;
            lay(l);
            if (period && l.period) {
                lane_gen_ += l.period > period;
                l.period = std::max(l.period, period);
                l.count = count;
                carry_break(l, copy, edge, start);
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
    drop_search("song");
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
    drop_search("key");
    switch (stage(now)) {
    case Stage::Scene:
        for (Lane& l : ar_.lanes)
            l.skip = l.skip || l.t0 >= now || l.art_wait;
        skip_end_ = now + skip_wait(now, window);
        keyed_ = true;
        cut_due_ = skip_end_ + ms(tok::motion_saverWhoosh);
        break;
    case Stage::Whoosh:
        for (Lane& l : ar_.lanes)
            l.skip = l.skip || l.art_wait;
        skip_end_ = scene_end() + ar_.wdelay;
        cut_due_ = whoosh_end();
        break;
    case Stage::Gap:
        cut(now);
        break;
    default:
        break;
    }
}

int64_t Saver::skip_wait(int64_t now, int64_t cap)
{
    int64_t ns = prof::mono_ns(), pairs = pair_steps_, top = pair_cap_;
    pair_cap_ = pair_steps_ + kSkipSteps;
    size_t n = ar_.lanes.size();
    std::vector<int64_t> d(n, 0), most(n, 0);
    std::vector<char> on(n, 0), have(2 * n, 0);
    std::vector<uint8_t> wait(n, 0), now0(n, 0);
    std::vector<Path> p(2 * n), ps;
    std::vector<char> hs;
    for (size_t i = 0; i < n; i++) {
        Lane& l = ar_.lanes[i];
        on[i] = !l.skip && (l.spec->src == Src::Art || !l.t.g.empty());
        most[i] = std::clamp<int64_t>((l.out - now) / kGridMs, 0, cap / kGridMs);
    }
    auto build = [&](size_t i, Path& q, bool bare, double small) -> const Path& {
        path_of(ar_.lanes[i], q, bare, small);
        pair_steps_ += (int64_t)(q.box.size() + q.run.size());
        std::vector<Knot>& r = q.run;
        if (!q.live || r.back().t <= now) {
            q.live = false;
            return q;
        }
        if (r.front().t < now) {
            size_t k = 0;
            while (r[k + 1].t <= now)
                k++;
            double x = r[k].p + (r[k + 1].p - r[k].p) * (double)(now - r[k].t) / (double)(r[k + 1].t - r[k].t);
            r.erase(r.begin(), r.begin() + (std::ptrdiff_t)k + 1);
            r.insert(r.begin(), Knot{now, x});
        }
        q.box.erase(std::remove_if(q.box.begin(), q.box.end(), [&](const Ink& b) { return b.off <= now; }),
                    q.box.end());
        for (Ink& b : q.box)
            b.on = std::max(b.on, now);
        for (Ink& c : q.copy)
            c.on = std::max(c.on, now);
        q.live = !q.box.empty();
        order(q);
        return q;
    };
    auto path = [&](size_t i, bool bare) -> const Path& {
        Path& q = p[2 * i + bare];
        if (have[2 * i + bare])
            return q;
        have[2 * i + bare] = 1;
        return build(i, q, bare, 0);
    };
    auto small = [&](size_t i, size_t j, bool bare) -> const Path& {
        double s = small_of(ar_.lanes[i], (int)j);
        if (s <= 0)
            return path(i, bare);
        if (ps.empty()) {
            ps.resize(n * n);
            hs.assign(n * n, 0);
        }
        Path& q = ps[i * n + j];
        if (hs[i * n + j])
            return q;
        hs[i * n + j] = 1;
        return build(i, q, bare, s);
    };
    auto set = [&](size_t i, int64_t steps) {
        d[i] = steps;
        ar_.lanes[i].out = now + steps * kGridMs;
        have[2 * i] = have[2 * i + 1] = 0;
        if (!hs.empty())
            std::fill(hs.begin() + (std::ptrdiff_t)(i * n), hs.begin() + (std::ptrdiff_t)(i * n + n), 0);
    };
    double gap = px_of(tok::saverCrossGap);
    auto meets = [&](size_t i, size_t j, int64_t& at) {
        const Lane &A = ar_.lanes[i], &B = ar_.lanes[j];
        int kind = pair_kind(A.spec->angle, B.spec->angle, A.spec->src == Src::Art || B.spec->src == Src::Art);
        bool bare = A.bare >> j & 1, capped = false;
        if (kind >= kP3) {
            Met m = pair_met(A, small(i, j, bare), small(j, i, bare));
            at = m.at;
            return !m.capped && m.sym < slot_need(A.spec->angle) - 1e-9;
        }
        return kind >= 0 && cross_least(A, small(i, j, false), B, small(j, i, false), gap, at, capped) < gap - 1e-9 &&
               !capped;
    };
    int64_t hi = judge_hi_;
    judge_hi_ = now + kGridMs;
    for (size_t i = 0; i < n; i++)
        for (size_t j = i + 1; j < n; j++) {
            int64_t at = -1;
            if (on[i] && on[j] && meets(i, j, at)) {
                now0[i] |= (uint8_t)(1u << j);
                now0[j] |= (uint8_t)(1u << i);
            }
        }
    judge_hi_ = hi;
    for (size_t i = 0; i < n; i++)
        ar_.lanes[i].out = std::min(ar_.lanes[i].out, now);
    std::fill(have.begin(), have.end(), 0);
    std::fill(hs.begin(), hs.end(), 0);
    auto block = [&](size_t i, int64_t& at) {
        for (size_t j = 0; j < n; j++)
            if (j != i && on[j] && meets(i, j, at))
                return (int)j;
        return -1;
    };
    for (size_t pass = 0; pass < n && pair_steps_ < pair_cap_; pass++) {
        bool moved = false;
        for (size_t i = 0; i < n && pair_steps_ < pair_cap_; i++) {
            int64_t at = -1;
            int by = on[i] && !wait[i] && !now0[i] ? block(i, at) : -1;
            if (by < 0)
                continue;
            int64_t was = d[i], s = was + 1;
            uint8_t blockers = (uint8_t)(1u << by);
            for (; s <= most[i] && pair_steps_ < pair_cap_; s++) {
                set(i, s);
                by = block(i, at);
                blockers |= by >= 0 ? (uint8_t)(1u << by) : 0;
                if (by < 0 || at < ar_.lanes[i].out)
                    break;
            }
            if (pair_steps_ >= pair_cap_) {
                set(i, was);
                break;
            }
            if (by >= 0) {
                set(i, was);
                wait[i] = blockers;
                continue;
            }
            moved = true;
            for (size_t k = 0; k < n; k++)
                wait[k] = wait[k] >> i & 1 ? 0 : wait[k];
        }
        if (!moved)
            break;
    }
    int lost = 0;
    int64_t far = 0;
    std::vector<char> said(n, 0);
    for (size_t i = 0; i < n; i++)
        far = std::max(far, d[i]);
    for (size_t i = 0; i < n; i++)
        for (size_t j = i + 1; j < n; j++) {
            int64_t at = -1;
            if (!on[i] || !on[j] || !meets(i, j, at))
                continue;
            int64_t a0, a1, b0, b1;
            window(ar_.lanes[i], a0, a1);
            window(ar_.lanes[j], b0, b1);
            size_t y = keeps(i, j, a0, b0, now) ? j : i, k = y == i ? j : i;
            Lane& l = ar_.lanes[y];
            if (said[y])
                continue;
            said[y] = 1;
            lost++;
            if (!l.nofit)
                fprintf(stderr, "funeos: saver nofit %s by %s\n", l.spec->id, ar_.lanes[k].spec->id);
            l.nofit = true;
            l.nofit_by = (int)k;
        }
    bool spent = pair_steps_ >= pair_cap_;
    pair_cap_ = top;
    if (spent)
        fprintf(stderr, "funeos: saver skip cap %s pairs\n", name(ar_.scene));
    log_info("funeos: saver skip %s pair steps %lld, delay %lld ms, nofit %d, %.1f ms\n", name(ar_.scene),
             (long long)(pair_steps_ - pairs), (long long)(far * kGridMs), lost, (prof::mono_ns() - ns) / 1e6);
    return far * kGridMs;
}

void Saver::tile_wait(int y, int64_t now)
{
    int64_t ns = prof::mono_ns(), pairs = pair_steps_, top = pair_cap_;
    Lane& Y = ar_.lanes[(size_t)y];
    int64_t was = std::max(Y.t0, lane_on(Y)), t0 = Y.t0;
    bool due = Y.waited_at < 0 || Y.lane_gen != lane_gen_;
    for (const Lane& K : ar_.lanes) {
        if (&K == &Y || K.skip)
            continue;
        int64_t on = std::max(K.t0, lane_on(K));
        if (!K.art_wait && on > Y.waited_at && on <= now) {
            Y.arranged = false;
            due = true;
        }
        due = due || (K.out > Y.waited_at && K.out <= now);
    }
    Y.waited_at = now;
    if (Y.spec->off && Y.on_from < 0)
        Y.on_from = Y.t0;
    Y.t0 += now + kGridMs - was;
    verdicts_.clear();
    paths_.clear();
    smalls_.clear();
    pair_cap_ = pair_steps_ + kSkipSteps;
    std::vector<Need> cross, same;
    auto needs = [&]() {
        cross.clear();
        same.clear();
        double y0 = 0, y1 = 0, yn = pen_n(Y);
        ink_rel(Y, y0, y1);
        for (size_t k = 0; k < ar_.lanes.size(); k++) {
            const Lane& K = ar_.lanes[k];
            Need v;
            v.k = (int)k;
            v.kind = pair_kind(Y.spec->angle, K.spec->angle, true);
            if ((int)k == y || K.skip || (K.spec->src != Src::Art && K.t.g.empty()))
                continue;
            if (K.spec->src == Src::Art) {
                Need t;
                t.k = (int)k;
                t.kind = kTime;
                cross.push_back(t);
            }
            if (v.kind < 0)
                continue;
            if (v.kind < kP3) {
                if (region(Y, K, v))
                    cross.push_back(v);
                continue;
            }
            double k0 = 0, k1 = 0, kn = pen_n(K);
            ink_rel(K, k0, k1);
            if (strip(Y, K, y0 + yn, y1 + yn, k0 + kn, k1 + kn, v))
                same.push_back(v);
        }
    };
    bool capped = false;
    int64_t start = Y.t0;
    auto search = [&]() {
        for (int turn = 0; !capped && hold_cap(Y, Y.t0) >= 0; turn++) {
            Probe pr;
            int64_t cap = hold_cap(Y, Y.t0), d = 0;
            if (turn & 1)
                d = same.empty() ? 0 : near_hold(y, same, cap, capped);
            else if (!cross.empty())
                d = settle(y, cross, cap, true, &pr, nullptr, true);
            capped = capped || pr.capped;
            if (d == kNever)
                break;
            Y.t0 += d;
            if (turn && !d)
                return Y.t0;
        }
        return kNever;
    };
    needs();
    if (!due) {
        bool had = Y.capped;
        Probe pr;
        int64_t d = cross.empty() ? 0 : settle(y, cross, 0, true, &pr, nullptr, true);
        capped = pr.capped;
        if (!d && !capped && !same.empty())
            d = near_hold(y, same, 0, capped);
        Y.capped = had;
        if (d && !capped) {
            log_info("funeos: saver tile %s probe, pair steps %lld, %.1f ms\n", Y.spec->id,
                     (long long)(pair_steps_ - pairs), (prof::mono_ns() - ns) / 1e6);
            Y.t0 = t0;
            pair_cap_ = top;
            return;
        }
    }
    int64_t found = due ? search() : capped ? kNever : Y.t0;
    if (found == kNever && !capped) {
        Y.t0 = start;
        Y.cross_cap = false;
        int64_t e = cross_move(y, std::min(now, start - 1), [&]() {
            needs();
            int64_t f = search();
            return f == kNever || capped ? kNever : f - start;
        });
        found = e == kNever ? kNever : start + e;
        capped = capped || Y.cross_cap;
    }
    int64_t steps = pair_steps_ - pairs;
    pair_cap_ = top;
    if (capped) {
        Y.t0 = t0;
        Y.lane_gen = lane_gen_;
        if (!Y.cap_told) {
            fprintf(stderr, "funeos: saver tile cap %s\n", Y.spec->id);
            tile_caps_++;
        }
        Y.cap_told = true;
        return;
    }
    bool waits = found == kNever && Y.arranged;
    if (waits)
        Y.t0 = t0;
    else if (found == kNever) {
        uint32_t kept = 0;
        for (size_t k = 0; k < ar_.lanes.size(); k++)
            kept |= (uint32_t)((int)k != y && ar_.lanes[k].arranged) << k;
        Y.t0 = now + 1;
        arrange(now);
        for (size_t k = 0; k < ar_.lanes.size(); k++)
            ar_.lanes[k].arranged = ar_.lanes[k].arranged || (kept >> k & 1);
        say_short(now);
        pair_cap_ = top;
        steps += pair_steps_;
    }
    Lane& L = ar_.lanes[(size_t)y];
    L.art_wait = found == kNever && (waits || L.nofit || L.unfit || L.capped || hold_cap(L, L.t0) < 0);
    L.arranged = L.art_wait;
    if (L.art_wait)
        L.lane_gen = lane_gen_;
    if (found != kNever) {
        lane_gen_++;
        L.unfit = L.nofit = L.capped = false;
        for (size_t k = 0; k < ar_.lanes.size(); k++) {
            Lane& K = ar_.lanes[k];
            if ((int)k != y && K.nofit && K.nofit_by == y)
                K.nofit = nofit(k, now, K.nofit_by);
        }
    }
    int64_t at = std::max(L.t0, lane_on(L));
    log_info("funeos: saver tile %s held %lld ms, start %lld, latest %lld, pair steps %lld, %.1f ms%s%s%s\n",
             L.spec->id, (long long)(at - was), (long long)(at - ar_.scene_at),
             (long long)(L.t0 + hold_cap(L, L.t0) - ar_.scene_at), (long long)steps, (prof::mono_ns() - ns) / 1e6,
             L.behind >= 0 ? ", behind " : "", L.behind >= 0 ? ar_.lanes[(size_t)L.behind].spec->id : "",
             L.art_wait ? ", waits" : "");
}

void Saver::cut(int64_t now)
{
    from_scale_ = from_page_ = 0;
    ilude_ = ilude_scene_ = false;
    start_at_ = ask_from_ = now;
    ready_at_ = light_at_ = hold_at_ = -1;
    black_ = uniform(ar_.rng, tok::motion_saverNpBlackMin, tok::motion_saverNpBlackMax);
    after_change_ = true;
    drop_search("song");
    clear_lanes();
    take_strings();
    drop_window();
    drop_ground();
}

void Saver::clear_lanes()
{
    bool swap = std::any_of(ar_.lanes.begin(), ar_.lanes.end(), [](const Lane& l) { return l.swap != nullptr; });
    if (collide_)
        collide_flush();
    ar_.lanes.clear();
    early_.clear();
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
    auto ramp = [e](int dur) {
        int a = dur > 0 ? 256 - (int)std::clamp<int64_t>(e * 256 / dur, 0, 256) : e > 0 ? 0 : 256;
        return a < kT16Floor ? 0 : a;
    };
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

[[gnu::section(".saverstart.np_zoom")]]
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
    begin(scene, first_ink, false, first_ink);
    full_ = true;
}

[[gnu::section(".saverstart.set_ground")]]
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

[[gnu::section(".saverstart.set_ground_shaded")]]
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

[[gnu::section(".saverstart.set_ground_frame")]]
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

[[gnu::section(".saverstart.lay")]]
void Saver::lay()
{
    lay_n_ = -1;
    if (by_frame_) {
        std::shared_ptr<const Image> f = fsrc_.lock();
        frame_gen_ += f != frame_;
        if (board::kSaverGroundCut || !(ground_ || whole_) || !sharp_ || !f) {
            gen_++;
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
    gen_++;
    frame_gen_++;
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

[[gnu::section(".saverstart.lay_band")]]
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
        frame_gen_++;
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
    if (board::kBackdropRows || !b) {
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
    frame_gen_++;
    ground_ = std::move(spare_);
    latched_ = src_;
    sharp_ = true;
    builds_++;
    laid_at_ = now;
    full_ = true;
    grounded(now);
}

[[gnu::section(".saverstart.shaded")]]
std::unique_ptr<Image> Saver::shaded(const std::shared_ptr<const Backdrop>& b, std::unique_ptr<Image> reuse)
{
    if (board::kBackdropRows || !b)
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

int64_t Saver::lane_on(const Lane& l) const
{
    return l.spec->off ? ar_.scene_at + secs_ms(l.spec->on) + (l.on_from >= 0 ? l.t0 - l.on_from : 0) : l.t0;
}

int64_t Saver::lane_off(const Lane& l) const { return lane_on(l) + secs_ms(l.spec->off) - secs_ms(l.spec->on); }

bool Saver::lane_in(const Lane& l, int64_t now) const
{
    return (l.spec->src != Src::Art || l.took) && on_path(l, now);
}

bool Saver::on_path(const Lane& l, int64_t now) const
{
    if (l.skip || now < ar_.scene_at)
        return false;
    if (now < l.t0 || now < lane_on(l) || now >= l.out + ms(tok::motion_saverWhoosh))
        return false;
    if (l.spec->off && (hiding() ? std::min(now, hide_at_) : now) >= lane_off(l))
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
    return l.spec->src != Src::Art || l.took ? fine_on(l, now) : Pt{kNoPen, kNoPen};
}

Saver::Pt Saver::pen_of(const Lane& l, int64_t now) const
{
    return l.spec->src != Src::Art || l.took ? pen_on(l, now) : Pt{kNoPen, kNoPen};
}

Saver::Pt Saver::fine_on(const Lane& l, int64_t now) const
{
    if (!on_path(l, now))
        return {kNoPen, kNoPen};
    int k = steps_now(l, now);
    return {l.rest.x * kPhases + k * l.dir.x, l.rest.y * kPhases + k * l.dir.y};
}

Saver::Pt Saver::pen_on(const Lane& l, int64_t now) const
{
    Pt f = fine_on(l, now);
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
    if (!has(i) || !lane_in(ar_.lanes[(size_t)i], now))
        return -1;
    return steps_now(ar_.lanes[(size_t)i], now) % kPhases;
}

int Saver::phase_code(int i, int j) const
{
    bool down = false;
    return has(i) ? code_of(ar_.lanes[(size_t)i], wrap(j, kPhases), down) : 0;
}

bool Saver::phases_ready(int i, int64_t at)
{
    if (!has(i))
        return false;
    Lane& l = ar_.lanes[(size_t)i];
    Pt p = pen_of(l, at);
    if (p.x == kNoPen || l.spec->src == Src::Art)
        return true;
    int c0, c1;
    lane_copy_range(l, at, c0, c1);
    for (int c = c0; c <= c1; c++) {
        size_t g0, g1;
        glyphs_of(l, c, l.t.g, g0, g1);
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
    return has(i) ? pen_of(ar_.lanes[(size_t)i], now) : Pt{kNoPen, kNoPen};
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
    const Lane& l = ar_.lanes[(size_t)i];
    return l.t0 - ar_.scene_at - secs_ms(l.spec->in);
}

int Saver::pieces(int i) const
{
    if (!has(i))
        return 0;
    const Lane& l = ar_.lanes[(size_t)i];
    return l.two ? 2 * l.count - l.half : l.count;
}

void Saver::copy_range(int i, int64_t now, int& c0, int& c1) const
{
    c0 = 0;
    c1 = -1;
    if (!lane_live(i, now))
        return;
    const Lane& l = ar_.lanes[(size_t)i];
    lane_copy_range(l, now, c0, c1);
}

int Saver::pieces_drawn(int i) const
{
    if (!has(i))
        return 0;
    const Lane& l = ar_.lanes[(size_t)i];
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

size_t Saver::lane_bytes(int i) const { return has(i) ? bytes_of(ar_.lanes[(size_t)i]) : 0; }

size_t Saver::bytes_of(const Lane& l)
{
    size_t n = (l.t.g.capacity() + l.ahead.capacity()) * sizeof(G);
    for (const Verse& w : l.w)
        n += w.run.g.capacity() * sizeof(GlyphRun::G) + w.box.capacity() * sizeof(Rect) +
             w.cell.capacity() * sizeof(int);
    return n;
}

size_t Saver::words_bytes() const
{
    const Words* w = ar_.words.get();
    return w ? sizeof(Words) + w->text.capacity() + w->at.capacity() * sizeof(uint32_t) +
                   w->ms.capacity() * sizeof(int64_t)
             : 0;
}

int Saver::copy_glyphs(int i, int c, int& g0, int& g1) const
{
    g0 = g1 = 0;
    if (!has(i))
        return 0;
    const Lane& l = ar_.lanes[(size_t)i];
    size_t a = 0, b = 0;
    glyphs_of(l, c, l.t.g, a, b);
    g0 = (int)a;
    g1 = (int)b;
    return g1 - g0;
}

void Saver::quads_of(const Lane& l, int64_t now, std::vector<Quad>& out, const Letter* only) const
{
    out.clear();
    if (!on_path(l, now))
        return;
    Pt p = pen_on(l, now);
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
    for (int c = only ? std::max(c0, only->copy) : c0; c <= (only ? std::min(c1, only->copy) : c1); c++) {
        size_t g0, g1;
        glyphs_of(l, c, l.t.g, g0, g1);
        if (only) {
            if (only->g < (int)g0 || only->g >= (int)g1)
                continue;
            g0 = (size_t)only->g;
            g1 = g0 + 1;
        }
        for (size_t k = g0; k < g1; k++)
            if (!l.t.g[k].box.empty())
                put(origin(l, p, l.t.g[k], c), l.t.g[k].box, (int)k, c, (int)k >= l.t.cut ? 1 : 0);
    }
}

uint32_t Saver::lane_glyph_cp(int i, int g) const
{
    if (g < 0 || g >= lane_glyphs(i))
        return 0;
    const Lane& l = ar_.lanes[(size_t)i];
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
    const G& x = ar_.lanes[(size_t)i].t.g[(size_t)g];
    return x.box.empty() ? Rect{} : Rect{x.ox + x.box.x0, x.oy + x.box.y0, x.ox + x.box.x1, x.oy + x.box.y1};
}

void Saver::glyph_quads(int i, int64_t now, std::vector<Quad>& out) const
{
    out.clear();
    if (has(i))
        quads_of(ar_.lanes[(size_t)i], now, out);
}

void Saver::boxes(const Lane& l, int64_t t, int angle, int64_t ox, int64_t oy, std::vector<Box>& out,
                  std::vector<Quad>& q, const Letter* only) const
{
    out.clear();
    quads_of(l, t, q, only);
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
    Lane& l = ar_.lanes[(size_t)i];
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

const GlyphRaster* Saver::hold(const Later& k, bool sync, bool post, bool paid)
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
    if (!h->ready && h->asked != mark_ && (post || h->posted)) {
        h->asked = h->took = mark_;
        if (warming_) {
            fonts_.ask_direct(k.face, k.px, (int)k.gid, k.angle, fd::Need::Warm, k.code);
            h->posted = fonts_.worker();
        } else {
            Fonts::Fetch f = fonts_.ahead_fetch(k.face, k.px, (int)k.gid, k.angle, k.code, h->r, paid);
            h->ready = f == Fonts::Fetch::Taken;
            h->posted = f == Fonts::Fetch::Asked || (h->posted && f != Fonts::Fetch::Held);
        }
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

void Saver::ask_at(Lane& l, int64_t at)
{
    Pt p = pen_of(l, at);
    if (p.x == kNoPen)
        return;
    int c0, c1;
    lane_copy_range(l, at, c0, c1);
    for (const std::vector<G>* v : {&l.t.g, &l.ahead}) {
        asks_.clear();
        for (size_t k = 0; k < v->size(); k++) {
            const G& g = (*v)[k];
            bool in = false;
            for (int c = c0; c <= c1 && !in; c++) {
                size_t g0, g1;
                glyphs_of(l, c, *v, g0, g1);
                in = k >= g0 && k < g1 && !g.box.empty() && !glyph_rect(l, p, g, c).intersect(kScreen).empty();
            }
            if (in)
                asks_.push_back(&g);
        }
        ask_phases(l, v == &l.t.g ? at : at + 1000);
    }
}

void Saver::ask_phases(const Lane& l, int64_t at)
{
    int angle = turned(l.spec->angle) ? l.spec->angle : 0, kind = angle ? Fonts::kAheadTurned : Fonts::kAheadUpright;
    for (const G* g : asks_) {
        uint32_t n = 0;
        bool fresh[kPhases];
        for (int j = 0; j < kPhases; j++) {
            bool down = false;
            const Held* h = find(l, *g, code_of(l, j, down));
            fresh[j] = !h || !h->posted;
            n += !h || (!h->ready && !h->posted);
        }
        bool room = !warming_ && (!n || fonts_.ahead_take(kind, 0, 0, n));
        for (int j = 0; j < kPhases; j++) {
            bool down = false;
            Later k{g->face, g->gid, l.t.st.px, angle, code_of(l, j, down)};
            hold(k, false, room, room && fresh[j]);
            if (warming_)
                warm_.push_back({at, k});
        }
    }
}

void Saver::want(Lane& l, int64_t now)
{
    if (l.skip)
        return;
    bool tile = l.spec->src == Src::Art;
    if (tile && warming_)
        return;
    if (tile && l.took && l.job && !lane_in(l, now)) {
        drop_tile(l);
        return;
    }
    if (tile && tile_of(l) && l.job->art)
        l.job->art.reset();
    if (tile && swap_room_ && swap_room_ == swap_id(l)) {
        Art a = swap_due(l, now) && art_ ? art_() : Art{};
        if (a.full)
            l.swap = post_tile(*l.spec, *a.full, a.full);
        if (l.swap || !swap_due(l, now)) {
            swaps_ += l.swap != nullptr;
            swap_room_ = 0;
        }
    }
    if (now >= l.out) {
        if (!tile && now < l.out + ms(tok::motion_saverWhoosh))
            ask_whoosh(l, l.out, l.out + ms(tok::motion_saverWhoosh));
        return;
    }
    if (tile) {
        bool due = l.art_wait || now >= lane_on(l) - kLeadMs, early = !due && held_for((size_t)(&l - ar_.lanes.data()));
        bool asked = l.asked_at >= 0 && l.asked_gen == art_gen_ && now < l.asked_at + kAskTickMs;
        if (l.job || !(due || early) || ((l.art_wait || early) && asked))
            return;
        Cover c = make_tile(l);
        l.asked_at = c == Cover::Ready ? -1 : now;
        l.asked_gen = art_gen_;
        if (c == Cover::None || c == Cover::Failed)
            drop_tile(l);
        return;
    }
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
        ask_at(l, at);
    }
    if (!warming_ && !keyed_ && cut_due_ < 0 && now < scene_end() && (soon || lane_in(l, now))) {
        int64_t out = l.out;
        l.out = now;
        ask_whoosh(l, now, now + ms(tok::motion_saverWhoosh));
        l.out = out;
    }
    if (now < l.out - kLeadMs)
        return;
    ask_whoosh(l, l.out, l.out + ms(tok::motion_saverWhoosh));
}

void Saver::ask_whoosh(const Lane& l, int64_t a, int64_t b)
{
    auto raw = [&](int64_t at) {
        int k = steps(l, at - l.t0);
        return Pt{fdiv(l.rest.x * kPhases + k * l.dir.x, kPhases), fdiv(l.rest.y * kPhases + k * l.dir.y, kPhases)};
    };
    Pt pa = raw(a), pb = raw(b);
    int a0, a1, b0, b1;
    lane_copy_range(l, a, a0, a1);
    lane_copy_range(l, b, b0, b1);
    Rect s{kScreen.x0 - 1, kScreen.y0 - 1, kScreen.x1 + 1, kScreen.y1 + 1};
    auto enter = [&](const Rect& ra, const Rect& rb) {
        double lo = 0, hi = 1;
        int d[2] = {rb.x0 - ra.x0, rb.y0 - ra.y0}, v0[2] = {ra.x0, ra.y0}, v1[2] = {ra.x1, ra.y1};
        int s0[2] = {s.x0, s.y0}, s1[2] = {s.x1, s.y1};
        for (int i = 0; i < 2; i++) {
            if (!d[i]) {
                if (v0[i] >= s1[i] || v1[i] <= s0[i])
                    return -1.0;
                continue;
            }
            double p = (double)(s1[i] - v0[i]) / d[i], q = (double)(s0[i] - v1[i]) / d[i];
            lo = std::max(lo, std::min(p, q));
            hi = std::min(hi, std::max(p, q));
        }
        return lo <= hi ? lo : -1.0;
    };
    for (size_t k = 0; k < l.t.g.size(); k++) {
        const G& g = l.t.g[k];
        if (g.box.empty())
            continue;
        double u = -1;
        for (int c = std::min(a0, b0); c <= std::max(a1, b1); c++) {
            size_t g0, g1;
            glyphs_of(l, c, l.t.g, g0, g1);
            if (k < g0 || k >= g1)
                continue;
            double e = enter(glyph_rect(l, pa, g, c), glyph_rect(l, pb, g, c));
            u = e >= 0 && (u < 0 || e < u) ? e : u;
        }
        if (u >= 0)
            whooshes_.push_back({a + (int64_t)(u * (double)(b - a)), &l, &g, (uint32_t)whooshes_.size()});
    }
}

[[gnu::section(".saverstart.ask")]]
void Saver::ask(int64_t now)
{
    Scope scope(Fit::Kept, "saver");
    if (!visible(now) || hiding())
        return;
    ar_.asked_at = now;
    mark_++;
    fonts_.ahead_round();
    want_all(now);
    if (mv_on_)
        mv_want(now);
    prune(now);
}

void Saver::want_all(int64_t now)
{
    whooshes_.clear();
    for (size_t i = 0; i < ar_.lanes.size(); i++) {
        Lane& l = ar_.lanes[i];
        if (!l.art_wait || l.skip)
            continue;
        int by = art_shown(i, now);
        if (hold_cap(l, now + kGridMs - std::max<int64_t>(0, lane_on(l) - l.t0)) < 0) {
            int k = by >= 0 ? by : l.nofit ? l.nofit_by : l.block.lane;
            if (tile_of(l)) {
                fprintf(stderr, "funeos: saver tile %s no form by its latest start, by %s\n", l.spec->id,
                        has(k) ? ar_.lanes[(size_t)k].spec->id : "-");
                tile_nofits_ += by < 0;
                tile_behinds_ += by >= 0 && !l.behind_told;
                l.behind_told = l.behind_told || by >= 0;
            } else {
                fprintf(stderr, "funeos: saver tile %s no art by its latest start\n", l.spec->id);
                tile_noarts_++;
            }
            drop_tile(l);
        } else if (by < 0 && tile_of(l) && !keyed_ && cut_due_ < 0 &&
                   (l.waited_at < 0 || now >= l.waited_at + kAskTickMs)) {
            tile_wait((int)i, now);
        }
    }
    for (Lane& l : ar_.lanes)
        want(l, now);
    std::sort(whooshes_.begin(), whooshes_.end(), [](const Whoosh& a, const Whoosh& b) {
        return a.g != b.g ? std::less<const G*>()(a.g, b.g) : a.at != b.at ? a.at < b.at : a.n < b.n;
    });
    whooshes_.erase(std::unique(whooshes_.begin(), whooshes_.end(),
                                [](const Whoosh& a, const Whoosh& b) { return a.g == b.g; }),
                    whooshes_.end());
    std::sort(whooshes_.begin(), whooshes_.end(),
              [](const Whoosh& a, const Whoosh& b) { return a.at != b.at ? a.at < b.at : a.n < b.n; });
    for (const Whoosh& w : whooshes_) {
        asks_.assign(1, w.g);
        ask_phases(*w.l, w.at);
    }
    if (shown_ && !warming_ && !mv_on_ && !mv_want_ && start_at_ < 0 && cut_due_ < 0 && now >= scene_end() &&
        now < whoosh_end()) {
        if (early_at_ != ar_.scene_at) {
            std::mt19937 r = ar_.rng;
            early_at_ = ar_.scene_at;
            early_scene_ = pin_ >= 0 ? pin_ : draw_on(r, !after_change_);
        }
        for (const Spec& sp : specs()) {
            if (sp.scene != early_scene_ || sp.src != Src::Art || secs_ms(sp.in) >= kLeadMs ||
                std::any_of(early_.begin(), early_.end(), [&](const auto& e) { return e.first == &sp; }))
                continue;
            Art a = art_ ? art_() : Art{};
            if (a.id != early_id_)
                early_.clear();
            early_id_ = a.id;
            const Image* src = a.full ? a.full.get() : a.thumb;
            std::shared_ptr<TileJob> j = src && src->w > 0 && src->h > 0 ? post_tile(sp, *src, a.full) : nullptr;
            if (!j)
                break;
            slot_waits_ += !a.full && a.pending;
            early_.push_back({&sp, std::move(j)});
        }
    }
}

Saver::Cover Saver::make_tile(Lane& l)
{
    Art a = art_ ? art_() : Art{};
    const Image* src = a.full ? a.full.get() : a.thumb;
    if (!src || src->w <= 0 || src->h <= 0)
        return a.cover == Cover::Ready ? Cover::Wait : a.cover;
    l.job = post_tile(*l.spec, *src, a.full);
    if (l.job) {
        l.arranged = false;
        lane_gen_++;
    }
    slot_waits_ += l.job && !a.full && a.pending;
    return Cover::Ready;
}

bool Saver::held_for(size_t i) const
{
    for (size_t o = 0; o < ar_.lanes.size(); o++)
        if (o != i && !ar_.lanes[o].skip && ar_.lanes[o].block.lane == (int)i && lane_hold((int)o) > 0)
            return true;
    return false;
}

int Saver::art_shown(size_t i, int64_t now) const
{
    for (size_t o = 0; o < ar_.lanes.size(); o++)
        if (o != i && ar_.lanes[o].spec->src == Src::Art && lane_in(ar_.lanes[o], now))
            return (int)o;
    return -1;
}

void Saver::drop_tile(Lane& l)
{
    bool swap = l.swap != nullptr;
    l.job.reset();
    l.swap.reset();
    l.skip = l.gone = true;
    l.art_wait = l.arranged = false;
    lane_gen_++;
    if (swap && freed_)
        freed_();
}

std::shared_ptr<Saver::TileJob> Saver::post_tile(const Spec& sp, const Image& src, std::shared_ptr<const Image> full)
{
    int w = px(sp.size), h = sp.tall ? px(sp.tall) : w;
    int angle = turned(sp.angle) ? sp.angle : 0, side = std::min(src.w, src.h);
    Pt dir = pen_dir(sp);
    bool slot = full != nullptr;
    uint32_t n = (uint32_t)w * (uint32_t)(angle ? w : h) * (angle ? 2 : 1);
    uint32_t m = cut_src(side, w, h, angle, slot, kPhases);
    if (!fonts_.ahead_take(Fonts::kAheadTile, n, m))
        return nullptr;
    std::shared_ptr<TileJob> j = std::make_shared<TileJob>();
    j->art = slot ? std::move(full) : std::make_shared<const Image>(src);
    j->slot = slot;
    j->bytes = cut_bytes(side, w, h, angle, dir, slot);
    j->w = w;
    j->h = h;
    j->angle = angle;
    j->dir = dir;
    j->charge.bind(charge_);
    j->charge.set(j->bytes + (slot ? 0 : j->art->mem.size() * sizeof(Pix)));
    if (room_)
        room_();
    tile_sync_ += !fonts_.worker();
    bool held = ar_.step_at < tile_hold_;
    fonts_.post_ahead(
        [j, held] {
            bool built = cut(*j->art, j->w, j->h, j->angle, j->dir, j->slot, j->tile, j->cover,
                             j->angle ? j->span : nullptr, [&j] {
                if (j.use_count() > 1)
                    return true;
                tile_drops_++;
                return false;
            });
            if (built)
                (held ? j->built : j->done).store(true, std::memory_order_release);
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

[[gnu::section(".saverstart.settle_tiles")]]
void Saver::settle_tiles(int64_t now)
{
    bool freed = false;
    auto publish = [&](TileJob* j) {
        if (j && !j->settled && now >= tile_hold_ && j->built.load(std::memory_order_acquire))
            j->done.store(true, std::memory_order_release);
        if (j && !j->settled && j->done.load(std::memory_order_acquire)) {
            j->settled = true;
            j->art.reset();
            size_t n = 0;
            for (int k = 0; k < kPhases; k++)
                n += j->tile[k].mem.size() * sizeof(Pix) + j->cover[k].size() + j->span[k].bytes();
            j->charge.set(n);
        }
    };
    for (const auto& e : early_)
        publish(e.second.get());
    for (Lane& l : ar_.lanes) {
        for (TileJob* j : {l.job.get(), l.swap.get()})
            publish(j);
        if (l.spec->src != Src::Art || l.took)
            continue;
        if (l.swap && l.swap->done.load(std::memory_order_acquire)) {
            l.job = std::move(l.swap);
            l.arranged = false;
            lane_gen_++;
            freed = true;
        }
        if (l.art_wait || now < std::max(l.t0, lane_on(l)))
            continue;
        int by = art_shown((size_t)(&l - ar_.lanes.data()), now);
        if (!tile_of(l) || by >= 0 || l.unfit || l.nofit || l.capped) {
            l.art_wait = !l.skip;
            l.behind = by;
            tile_behinds_ += !l.skip && by >= 0 && !l.behind_told;
            l.behind_told = l.behind_told || (!l.skip && by >= 0);
            continue;
        }
        l.took = true;
        l.behind = -1;
        freed = freed || l.swap != nullptr;
        l.swap.reset();
        thumb_draws_ += !l.job->slot;
    }
    if (freed && freed_)
        freed_();
}

uint64_t Saver::swap_id(const Lane& l) const
{
    return (uint64_t)(ar_.scene_at + 1) << 8 | (uint64_t)(&l - ar_.lanes.data() + 1);
}

bool Saver::swap_due(const Lane& l, int64_t now) const
{
    if (l.skip || l.took || !l.job || l.job->slot || l.swap || (now >= lane_on(l) && !l.art_wait))
        return false;
    for (const Lane& o : ar_.lanes)
        if (o.swap)
            return false;
    return true;
}

uint64_t Saver::swap_want(int64_t now, size_t& bytes) const
{
    bytes = 0;
    for (const Lane& l : ar_.lanes) {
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

bool Saver::slot_wanted(int64_t now) const
{
    int64_t lead = board::kSaverSlotLeadMs;
    if (start_at_ >= 0 || cut_due_ >= 0 || now >= scene_end() + ms(tok::motion_saverWhoosh) - lead)
        return true;
    for (const Lane& l : ar_.lanes) {
        if (l.spec->src != Src::Art)
            continue;
        if ((l.job && l.job->slot && l.job->art) || (l.swap && l.swap->art) || swap_due(l, now))
            return true;
        if (!l.skip && !l.job && now < l.out && (l.first || now >= lane_on(l) - kLeadMs - lead))
            return true;
    }
    return false;
}

const Image* Saver::tile_image(int i, int phase, const uint8_t** cov) const
{
    const TileJob* j = has(i) && phase >= 0 && phase < kPhases ? tile_of(ar_.lanes[(size_t)i]) : nullptr;
    if (j && !j->span[phase].mem.empty())
        j = nullptr;
    if (cov)
        *cov = j && !j->cover[phase].empty() ? j->cover[phase].data() : nullptr;
    return j ? &j->tile[phase] : nullptr;
}

size_t Saver::lane_tile_bytes(int i) const
{
    size_t n = 0;
    const Lane* l = has(i) ? &ar_.lanes[(size_t)i] : nullptr;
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

[[gnu::section(".saverstart.prune")]]
void Saver::prune(int64_t now)
{
    for (const Lane& l : ar_.lanes)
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
    for (size_t i = 0; i < ar_.lanes.size(); i++)
        n += lane_tile_bytes((int)i);
    for (const auto& e : early_) {
        const TileJob& j = *e.second;
        bool done = j.done.load(std::memory_order_acquire);
        n += done ? 0 : j.bytes;
        for (int k = 0; done && k < kPhases; k++)
            n += j.tile[k].mem.size() * sizeof(Pix) + j.cover[k].size() + j.span[k].bytes();
    }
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
    if (mv_blur_ && mv_blur_->done.load(std::memory_order_acquire)) {
        for (int lv = 0; lv < 2; lv++) {
            mem_region(out, "saver.mvblur", mv_blur_->lv[lv]);
            mem_region(out, "saver.mvblur", mv_blur_->glv[lv]);
        }
        mem_region(out, "saver.mvgrey", mv_blur_->grey);
    }
    if (mv_sprites_ && mv_sprites_->done.load(std::memory_order_acquire)) {
        mem_region(out, "saver.mvsprites", mv_sprites_->cov);
        mem_region(out, "saver.mvspot", mv_sprites_->spot);
    }
    auto text = [&](const MvSlot& s) {
        for (const std::shared_ptr<MvAtlas>& a : {s.job, s.wide})
            if (a && a->done.load(std::memory_order_acquire))
                mem_region(out, "saver.mvtext", a->cov);
    };
    for (const MvSlot& s : mv_slot_)
        text(s);
    for (const MvSlot& s : mv_page_) {
        text(s);
        for (const MvSlot& v : s.turned)
            text(v);
    }
    for (const MvSlot* s : {&mv_card_, &mv_card_old_, &mv_ahead_, &mv_word_})
        text(*s);
    if (mv_fx_ && mv_fx_->done.load(std::memory_order_acquire))
        for (const std::vector<uint8_t>* v : {&mv_fx_->edge, &mv_fx_->leak, &mv_fx_->grain})
            mem_region(out, "saver.mvfx", *v);
    for (const Held& h : window_)
        mem_region(out, "saver.window", h.r.cov);
    auto tiles = [&](const TileJob* j) {
        for (int k = 0; j && k < kPhases; k++) {
            mem_region(out, "saver.tiles", j->tile[k].mem);
            mem_region(out, "saver.tiles", j->cover[k]);
            mem_region(out, "saver.tiles", j->span[k].mem);
            mem_region(out, "saver.tiles", j->span[k].cov);
            mem_region(out, "saver.tiles", j->span[k].at);
            mem_region(out, "saver.tiles", j->span[k].x0);
            mem_region(out, "saver.tiles", j->span[k].x1);
        }
    };
    for (const auto& e : early_)
        tiles(e.second->done.load(std::memory_order_acquire) ? e.second.get() : nullptr);
    for (const Lane& l : ar_.lanes) {
        const TileJob* swap = l.swap && l.swap->done.load(std::memory_order_acquire) ? l.swap.get() : nullptr;
        for (const TileJob* j : {tile_of(l), swap})
            tiles(j);
    }
}

Rect Saver::band(int i) const
{
    Scope scope(Fit::Kept, "saver");
    if (!has(i))
        return {};
    const Lane& l = ar_.lanes[(size_t)i];
    if (l.skip)
        return {};
    if (l.spec->angle != 0)
        return kScreen;
    return Rect{0, l.rest.y + l.t.top, kPortraitW, l.rest.y + l.t.bottom}.intersect(kScreen);
}

bool Saver::changed(int64_t now) const
{
    Stage st = stage(now);
    return full_ || st != drawn_stage_ || ar_.scene != drawn_scene_ || ar_.scene_at != drawn_scene_at_ ||
           st == Stage::In || st == Stage::Out || (st == Stage::Whoosh && whooshing(now)) || ground_moving(now);
}

bool Saver::gate(int64_t now) const
{
    return half_ && shown_ && !full_ && !mv_wide_ && !np_shown(now) && !moving(now);
}

bool Saver::whooshing(int64_t now) const
{
    for (const Lane& l : ar_.lanes)
        if (!l.skip && now >= l.out && now < l.out + ms(tok::motion_saverWhoosh))
            return true;
    return false;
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
    for (const Lane& l : ar_.lanes)
        if (moved(l, now))
            return true;
    return false;
}

bool Saver::drifting(int64_t now) const
{
    Scope scope(Fit::Kept, "saver");
    if (mv_on_)
        return mv_moving(now) || mv_pos(now) != mv_drawn_;
    for (const Lane& l : ar_.lanes)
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
    for (size_t i = 0; i < ar_.lanes.size(); i++) {
        if (!moved(ar_.lanes[i], now))
            continue;
        if (ar_.lanes[i].spec->angle != 0)
            return kScreen;
        d = d.unite(band((int)i)).unite(ar_.lanes[i].drawn_r);
    }
    return d.empty() ? Rect{} : collide_ ? kScreen : Rect{0, d.y0, kPortraitW, d.y1};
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
    for (const Lane& l : ar_.lanes) {
        take(step_at(l, now));
        timed = timed || (!l.time.empty() && lane_in(l, now));
        if (l.art_wait && !l.skip) {
            if (!l.job && l.asked_at >= 0)
                take(l.asked_at + kAskTickMs);
            if (l.waited_at >= 0)
                take(l.waited_at + kAskTickMs);
            take(now + hold_cap(l, now + kGridMs - std::max<int64_t>(0, lane_on(l) - l.t0)) + 1);
        }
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
            if (now >= ask_from_ + kAskHoldMs && lay_waits(now))
                take(now + kHeldTickMs);
        }
    } else {
        take(ar_.scene_at);
        if (sliced_)
            take(scene_end() - kSearchMs);
        take(scene_end());
        take(scene_end() + ms(tok::motion_saverWhoosh));
        take(whoosh_end());
    }
    int64_t ahead = 2 * kPhases * (int64_t)ms(tok::saver_aheadMs), lead = board::kSaverSlotLeadMs;
    if (lead && start_at_ < 0)
        take(scene_end() + ms(tok::motion_saverWhoosh) - lead);
    for (const Lane& l : ar_.lanes) {
        if (!l.skip && now < lane_on(l))
            take(lane_on(l) - ahead);
        if (lead && !l.skip && !l.job && l.spec->src == Src::Art)
            take(lane_on(l) - kLeadMs - lead);
        if (!l.skip && l.spec->off) {
            take(lane_on(l));
            take(lane_off(l));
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
    c.fill(r, g ? ground_under(now) : scene ? palette(dark_scheme()).bg : tok::color_black);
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
    bool down = false;
    int code = code_of(l, j, down);
    auto in_r = [&](const G& g, int k) { return !g.box.empty() && !glyph_rect(l, p, g, k).intersect(r).empty(); };
    auto put = [&](const G& g, int k, const GlyphRaster* gr) {
        Pt o = origin(l, p, g, k);
        o.y += down;
        if (gr->spans)
            c.spans(gr->cov.data(), gr->h, o.x + gr->xoff, o.y + gr->yoff, kWhite, a);
        else if (l.spec->angle == 90)
            c.coverage_turn(gr->cov.data(), gr->w, gr->h, o.x + gr->yoff, o.y - gr->xoff - gr->w, kWhite, a);
        else
            c.coverage(gr->cov.data(), gr->w, gr->h, o.x + gr->xoff, o.y + gr->yoff, kWhite, a);
    };
    bool fwd = l.spec->speed >= 0, worker = fonts_.worker();
    uint32_t synced = sync_rasters_;
    if (now >= l.out) {
        for (int k = c0; k <= c1; k++) {
            size_t g0, g1;
            glyphs_of(l, k, l.t.g, g0, g1);
            bool cut = false;
            for (size_t i = g0; i < g1; i++) {
                const G& g = l.t.g[fwd ? g1 - 1 - (i - g0) : i];
                if (!in_r(g, k))
                    continue;
                const GlyphRaster* gr = cut ? nullptr : worker ? held(l, g, code, false) : hold(l, g, true, code);
                cut = !gr;
                if (cut && collide_)
                    collide_->missing++;
                if (gr && gr->w > 0)
                    put(g, k, gr);
            }
        }
    } else {
        for (int k = c0; k <= c1; k++) {
            size_t g0, g1;
            glyphs_of(l, k, l.t.g, g0, g1);
            for (size_t i = g0; i < g1; i++) {
                const G& g = l.t.g[i];
                if (!in_r(g, k))
                    continue;
                const GlyphRaster* gr = hold(l, g, true, code);
                if (gr && gr->w > 0)
                    put(g, k, gr);
            }
        }
    }
    if (collide_)
        collide_->syncs += (int)(sync_rasters_ - synced);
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
        for (MvTakes& e : mv_takes_)
            e.shown = e.shown || mv_takes_due(e);
    }
    drawn_stage_ = stage(now);
    drawn_scene_ = ar_.scene;
    drawn_scene_at_ = ar_.scene_at;
    if (walk_ && drawn_stage_ == Stage::Scene && ar_.scene == walk_at_)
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
    bool fresh = ar_.asked_at != now;
    if (fresh) {
        mark_++;
        fonts_.ahead_round();
        want_all(now);
    }
    for (bool tiles : {false, true})
        for (size_t i = 0; i < ar_.lanes.size(); i++) {
            Lane& l = ar_.lanes[i];
            if ((l.spec->src == Src::Art) != tiles)
                continue;
            Pt p = pen_of(l, now);
            Rect b = band((int)i);
            bool drawn = p.x == kNoPen || b.intersect(r).empty() || draw_lane(c, l, p, r, now);
            if (inside(b) && inside(l.drawn_r)) {
                l.drawn = drawn ? p : Pt{kNoPen, kNoPen};
                l.drawn_f = drawn ? fine_of(l, now) : Pt{kNoPen, kNoPen};
                l.drawn_a = alpha(l, now);
                l.drawn_r = p.x == kNoPen ? Rect{} : b;
            }
        }
    if (collide_) {
        prof::Scope sec(prof::SaverCollide);
        collide_judge(now);
        collide_draw(c, now);
    }
    if (fresh)
        prune(now);
    c.set_clip(keep);
    if (r.y0 == 0 && r.y1 == kPortraitH)
        drew(now);
}

void Saver::set_collide(bool on, std::function<void(const char*, bool)> say, std::function<const char*()> ground)
{
    if (!on && !collide_)
        return;
    if (collide_) {
        if (!on)
            collide_frame();
        collide_flush();
    }
    if (!on)
        collide_.reset();
    else if (!collide_)
        collide_ = std::make_unique<Collide>();
    if (collide_) {
        collide_->say = std::move(say);
        collide_->ground = std::move(ground);
    }
    full_ = true;
}

void Saver::collide_drawn(const Lane& l, int64_t now, std::vector<Box>& b, std::vector<Quad>& q)
{
    if (l.spec->src == Src::Art)
        return;
    Pt p = pen_of(l, now);
    bool fwd = l.spec->speed >= 0, down = false;
    int code = code_of(l, steps_now(l, now) % kPhases, down);
    auto ready = [&](const G& g) {
        const Held* h = find(l, g, code);
        return h && h->ready;
    };
    size_t o = 0;
    int c = INT32_MIN, cut = -1;
    for (size_t i = 0; i < q.size(); i++) {
        if (q[i].copy != c) {
            c = q[i].copy;
            cut = -1;
            size_t g0, g1;
            glyphs_of(l, c, l.t.g, g0, g1);
            for (size_t k = g0; k < g1 && cut < 0; k++) {
                size_t at = fwd ? g1 - 1 - (k - g0) : k;
                const G& g = l.t.g[at];
                if (!g.box.empty() && !glyph_rect(l, p, g, c).intersect(kScreen).empty() && !ready(g))
                    cut = (int)at;
            }
        }
        if (cut >= 0 && (fwd ? q[i].glyph <= cut : q[i].glyph >= cut))
            continue;
        b[o] = b[i];
        q[o++] = q[i];
    }
    b.resize(o);
    q.resize(o);
}

void Saver::collide_words(size_t i, const Quad& q, char* out, size_t n) const
{
    const Lane& l = ar_.lanes[i];
    const Spec& sp = *l.spec;
    const Collide& k = *collide_;
    Box pb{1e18, -1e18, 1e18, -1e18};
    for (size_t j = 0; j < k.quad[i].size(); j++)
        if (k.quad[i][j].copy == q.copy && k.quad[i][j].part == q.part) {
            const Box& e = k.box[i][j];
            pb = {std::min(pb.u0, e.u0), std::max(pb.u1, e.u1), std::min(pb.v0, e.v0), std::max(pb.v1, e.v1)};
        }
    Axes f = axes_of(sp.angle, l.ox, l.oy);
    double u = tok::u / 65536.0, x = f.ox + pb.u0 * f.dx + pb.v0 * f.nx, y = f.oy + pb.u0 * f.dy + pb.v0 * f.ny;
    double w = pb.u1 - pb.u0, h = pb.v1 - pb.v0;
    if (sp.src == Src::Art) {
        int s = px(sp.size);
        snprintf(out, n, "%s art %d deg %d px %.1f u box %.0f,%.0f %.0fx%.0f px %.1fx%.1f u", sp.id, sp.angle, s,
                 s / u, x, y, w, h, w / u, h / u);
        return;
    }
    auto src = [](Src s) {
        return s == Src::Title    ? "title"
               : s == Src::Artist ? "artist"
               : s == Src::Album  ? "album"
               : s == Src::Time   ? "time"
               : s == Src::First  ? "first"
                                  : "none";
    };
    Weight wt = q.part ? sp.w2 : sp.w;
    const char* weight = wt == Weight::SemiLight ? "semilight"
                         : wt == Weight::Bold    ? "bold"
                         : wt == Weight::Light   ? "light"
                                                 : "regular";
    char part[24];
    if (l.w[q.part].line >= 0)
        snprintf(part, sizeof part, "lyric%d", l.w[q.part].line);
    else
        snprintf(part, sizeof part, "%s", src(q.part ? sp.src2 : sp.src));
    bool two = sp.src2 != Src::None;
    const std::string& s = src_ref(l, q.part);
    uint32_t b0 = q.glyph >= 0 && (size_t)q.glyph < l.t.g.size()
                      ? std::min<uint32_t>(l.t.g[(size_t)q.glyph].byte, (uint32_t)s.size())
                      : (uint32_t)s.size();
    uint32_t b1 = cluster_end(s, b0);
    char t[96];
    size_t m = 0;
    for (uint32_t c = b0; c < b1 && m + 2 < sizeof t; c++) {
        if (s[c] == '"' || s[c] == '\\')
            t[m++] = '\\';
        t[m++] = s[c];
    }
    t[m] = 0;
    snprintf(out, n, "%s %s of %s%s%s copy %d %d deg %s %d px %.1f u box %.0f,%.0f %.0fx%.0f px %.1fx%.1f u glyph \"%s\"",
             sp.id, part, src(sp.src), two ? "+" : "", two ? src(sp.src2) : "", q.copy, sp.angle, weight, l.t.st.px,
             l.t.st.px / u, x, y, w, h, w / u, h / u, t);
}

void Saver::collide_judge(int64_t now)
{
    Collide& k = *collide_;
    Stage st = stage(now);
    if (now == k.last || mv_on_ || ar_.lanes.empty() || (st != Stage::Scene && st != Stage::Whoosh))
        return;
    k.last = now;
    bool key = keyed_, whoosh = st == Stage::Whoosh && !key, any = false, drawn = false;
    size_t n = ar_.lanes.size();
    k.box.resize(n);
    k.quad.resize(n);
    if (k.near.size() != n * n)
        k.near.assign(n * n, Collide::Near{});
    for (size_t i = 0; i < n; i++) {
        const Lane& l = ar_.lanes[i];
        k.box[i].clear();
        k.quad[i].clear();
        if (l.skip || !lane_in(l, now) || alpha(l, now) <= 0 || (l.spec->src == Src::Art && !tile_of(l)))
            continue;
        boxes(l, now, l.spec->angle, l.ox, l.oy, k.box[i], k.quad[i]);
        if (now >= l.out)
            collide_drawn(l, now, k.box[i], k.quad[i]);
        drawn = drawn || !k.quad[i].empty();
    }
    k.nmarks = k.lost = 0;
    if (!drawn)
        return;
    if (!k.judged)
        k.laid = k.ground ? k.ground() : "bg";
    k.judged++;
    for (const Lane& l : ar_.lanes)
        k.wait += l.art_wait && !l.skip;
    auto rec = [&](int a, int pa, int b, int pb, int side, bool copies) {
        for (size_t i = 0; i < k.hits.size(); i++) {
            const Hit& h = k.hits[i];
            if (h.a == a && h.pa == pa && h.b == b && h.pb == pb && h.side == side && h.copies == copies)
                return i;
        }
        Hit h;
        h.a = a;
        h.pa = pa;
        h.b = b;
        h.pb = pb;
        h.side = side;
        h.copies = copies;
        h.first = now;
        k.hits.push_back(h);
        return k.hits.size() - 1;
    };
    auto meet = [](const Box& p, const Box& q, Box& s) {
        s = {std::max(p.u0, q.u0), std::min(p.u1, q.u1), std::max(p.v0, q.v0), std::min(p.v1, q.v1)};
        return s.u1 > s.u0 && s.v1 > s.v0;
    };
    auto group = [](const std::vector<Box>& b, const std::vector<Quad>& q, std::vector<Collide::Run>& out) {
        out.clear();
        for (size_t i = 0; i < q.size(); i++) {
            if (out.empty() || q[i].copy != q[out.back().s].copy || q[i].part != q[out.back().s].part)
                out.push_back({i, i, Box{1e18, -1e18, 1e18, -1e18}});
            Collide::Run& r = out.back();
            r.e = i + 1;
            r.bb = {std::min(r.bb.u0, b[i].u0), std::max(r.bb.u1, b[i].u1), std::min(r.bb.v0, b[i].v0),
                    std::max(r.bb.v1, b[i].v1)};
        }
    };
    auto glyph_ink = [&](const Lane& l, const Quad& q, const Box& b, const Box& s, int sx, int sy) {
        if (l.spec->src == Src::Art)
            return true;
        const G& g = l.t.g[(size_t)q.glyph];
        const Rows& r = rows_of(l, g);
        double x0, x1, y0, y1;
        int j0, j1;
        ink_map(g, r, b, s.u0, s.u1, s.v0, s.v1, sx, sy, x0, x1, y0, y1, j0, j1);
        return j0 < j1 && ink_scan(r, j0, j1, x0, x1);
    };
    auto marked = [&](const Lane& l, const Quad& q) {
        if (l.spec->src == Src::Art || l.t.g[(size_t)q.glyph].box.empty())
            return false;
        const Bare& r = bare_of(l, (size_t)q.glyph);
        return r.mark || r.face >= 0;
    };
    auto outside = [&](const Lane& l, const Quad& q, const Box& b, const Box& w, int sx, int sy, const Rect& a) {
        const G& g = l.t.g[(size_t)q.glyph];
        const Rows& r = rows_of(l, g);
        double x0, x1, y0, y1;
        int j0, j1;
        ink_map(g, r, b, w.u0, w.u1, w.v0, w.v1, sx, sy, x0, x1, y0, y1, j0, j1);
        return a.empty() || x1 <= a.x0 || x0 >= a.x1 || y1 <= a.y0 || y0 >= a.y1;
    };
    auto ink_u = [&](const Lane& l, const Quad& q, const Box& b, const Box& w, int sx, int sy, double& u0,
                     double& u1) {
        u0 = 1e18;
        u1 = -1e18;
        if (l.spec->src == Src::Art) {
            u0 = w.u0;
            u1 = w.u1;
            return;
        }
        const G& g = l.t.g[(size_t)q.glyph];
        const Rows& r = rows_of(l, g);
        double x0, x1, y0, y1;
        int j0, j1;
        ink_map(g, r, b, w.u0, w.u1, w.v0, w.v1, sx, sy, x0, x1, y0, y1, j0, j1);
        for (int j = j0; j < j1; j++) {
            std::pair<int16_t, int16_t> a = r.at[(size_t)j];
            double i0 = std::max(x0, (double)(r.xoff + a.first)), i1 = std::min(x1, (double)(r.xoff + a.second + 1));
            if (a.first > a.second || i1 <= i0)
                continue;
            double t0 = std::max(y0, (double)(r.yoff + j)), t1 = std::min(y1, (double)(r.yoff + j + 1));
            u0 = std::min(u0, !sx ? i0 - g.box.x0 + b.u0 : sy > 0 ? t0 - g.box.y0 + b.u0 : g.box.y0 + b.u1 - t1);
            u1 = std::max(u1, !sx ? i1 - g.box.x0 + b.u0 : sy > 0 ? t1 - g.box.y0 + b.u0 : g.box.y0 + b.u1 - t0);
        }
    };
    auto part_of = [&](const Lane& la, const Quad& qa, const Box& ba, const Rect* ra, const Lane& lb, const Quad& qb,
                       const Box& bb, const Rect* rb, const Box& s, int sx, int sy) {
        if (!ra && !rb)
            return false;
        Box m{1e18, -1e18, 1e18, -1e18};
        for (double v = std::floor(s.v0); v < s.v1; v++) {
            Box w{s.u0, s.u1, std::max(v, s.v0), std::min(v + 1, s.v1)};
            double a0, a1, b0, b1;
            ink_u(la, qa, ba, w, 0, 0, a0, a1);
            ink_u(lb, qb, bb, w, sx, sy, b0, b1);
            double u0 = std::max(a0, b0), u1 = std::min(a1, b1);
            if (u1 > u0)
                m = {std::min(m.u0, u0), std::max(m.u1, u1), std::min(m.v0, w.v0), std::max(m.v1, w.v1)};
        }
        if (m.u1 <= m.u0)
            return false;
        return (ra && outside(la, qa, ba, m, 0, 0, *ra)) || (rb && outside(lb, qb, bb, m, sx, sy, *rb));
    };
    auto accent_of = [&](const Lane& la, const Quad& qa, const Box& ba, const Lane& lb, const Quad& qb, const Box& bb,
                         const Box& s, int sx, int sy) {
        bool ma = marked(la, qa), mb = marked(lb, qb);
        Rect ra = ma ? bare_box(la, la.t.g, (size_t)qa.glyph) : Rect{},
             rb = mb ? bare_box(lb, lb.t.g, (size_t)qb.glyph) : Rect{};
        return part_of(la, qa, ba, ma ? &ra : nullptr, lb, qb, bb, mb ? &rb : nullptr, s, sx, sy);
    };
    auto small_in = [&](const Lane& la, const Quad& qa, const Box& ba, double ta, const Lane& lb, const Quad& qb,
                        const Box& bb, double tb, bool bare, const Box& s, int sx, int sy) {
        auto base = [&](const Lane& l, const Quad& q) {
            return bare ? bare_box(l, l.t.g, (size_t)q.glyph) : l.t.g[(size_t)q.glyph].box;
        };
        Rect ra = ta > 0 ? small_box(la, (size_t)qa.glyph, bare, ta) : Rect{},
             rb = tb > 0 ? small_box(lb, (size_t)qb.glyph, bare, tb) : Rect{};
        bool ma = ta > 0 && !same_rect(ra, base(la, qa)), mb = tb > 0 && !same_rect(rb, base(lb, qb));
        return part_of(la, qa, ba, ma ? &ra : nullptr, lb, qb, bb, mb ? &rb : nullptr, s, sx, sy);
    };
    auto apart = [](const Box& p, const Box& q) {
        return std::hypot(std::max({0.0, p.u0 - q.u1, q.u0 - p.u1}), std::max({0.0, p.v0 - q.v1, q.v0 - p.v1}));
    };
    auto ink_near = [&](const Lane& l, const Quad& q, const Box& b, const Box& c, const Box& o, double lim, int sx,
                        int sy, bool bare, double small, std::vector<Box>& out) {
        out.clear();
        auto put = [&](const Box& p) {
            Box s{std::max(p.u0, c.u0), std::min(p.u1, c.u1), std::max(p.v0, c.v0), std::min(p.v1, c.v1)};
            if (s.u1 >= s.u0 && s.v1 >= s.v0 && apart(s, o) < lim)
                out.push_back(s);
        };
        if (l.spec->src == Src::Art) {
            put({b.u0 + 0.5, b.u1 - 0.5, b.v0 + 0.5, b.v1 - 0.5});
            return;
        }
        const G& g = l.t.g[(size_t)q.glyph];
        const Rows& r = rows_of(l, g);
        Rect e = small > 0 ? small_box(l, (size_t)q.glyph, bare, small)
                 : bare    ? bare_box(l, l.t.g, (size_t)q.glyph)
                           : Rect{INT32_MIN, INT32_MIN, INT32_MAX, INT32_MAX};
        for (size_t j = 0; j < r.at.size(); j++) {
            std::pair<int16_t, int16_t> a = r.at[j];
            double gx0 = std::max(r.xoff + a.first + 0.5, e.x0 + 0.5),
                   gx1 = std::min(r.xoff + a.second + 0.5, e.x1 - 0.5), gy = r.yoff + (double)j + 0.5;
            if (a.first > a.second || gx0 > gx1 || gy < e.y0 || gy > e.y1)
                continue;
            double x0 = gx0 - g.box.x0, x1 = gx1 - g.box.x0, y = gy - g.box.y0;
            if (!sx) {
                put({b.u0 + x0, b.u0 + x1, b.v0 + y, b.v0 + y});
                continue;
            }
            double u = sy > 0 ? b.u0 + y : b.u1 - y;
            put({u, u, sx > 0 ? b.v0 + x0 : b.v1 - x1, sx > 0 ? b.v0 + x1 : b.v1 - x0});
        }
    };
    auto take = [&](size_t i, const Axes& f, int fl, const Box& s, const Box& g0, const Box& g1, bool counts,
                    auto&& ink, auto&& accent, auto&& best) {
        Hit& h = k.hits[i];
        if (h.last != now) {
            h.frames++;
            h.last = now;
            h.cur = -1;
        }
        any = any || counts;
        h.design = !counts;
        h.met = h.met || (!whoosh && !key);
        h.key = h.key || key;
        double w = s.u1 - s.u0, d = s.v1 - s.v0, area = w * d;
        bool in = ink(), acc = accent();
        if (k.nmarks < Collide::kMarks)
            k.marks[k.nmarks++] = Collide::Mark{(int)i, fl, s, in, acc};
        else
            k.lost++;
        if (area > h.cur) {
            h.cur = area;
            h.box = s;
            h.ga = g0;
            h.gb = g1;
        }
        if (h.ink && area <= h.area)
            return;
        if (in && !h.ink) {
            h.ink = true;
            h.area = -1;
        }
        if (area <= h.area || (h.ink && !in))
            return;
        h.area = area;
        h.at = now;
        h.w = w;
        h.h = d;
        h.x = f.ox + s.u0 * f.dx + s.v0 * f.nx;
        h.y = f.oy + s.u0 * f.dy + s.v0 * f.ny;
        h.accent = acc;
        best(h);
    };
    for (size_t a = 0; a < n; a++) {
        const std::vector<Box>& ba = k.box[a];
        const std::vector<Quad>& qa = k.quad[a];
        if (qa.empty())
            continue;
        const Lane& A = ar_.lanes[a];
        Axes f = axes_of(A.spec->angle, A.ox, A.oy);
        auto clip = [&](const std::vector<Box>& b, std::vector<Box>& out) {
            out = b;
            for (Box& c : out) {
                bool cut = false;
                if (!on_screen(f, c.u0, c.u1, c.v0, c.v1, cut))
                    c = Box{0, -1, 0, -1};
            }
        };
        clip(ba, k.sa);
        group(ba, qa, k.ga);
        for (size_t x = 0; x < k.ga.size(); x++)
            for (size_t z = x + 1; z < k.ga.size(); z++) {
                const Quad &cx = qa[k.ga[x].s], &cz = qa[k.ga[z].s];
                bool copies = cx.copy != cz.copy;
                Box s;
                if ((copies ? std::abs(cx.copy - cz.copy) != 1 : cx.part == cz.part) ||
                    !meet(k.ga[x].bb, k.ga[z].bb, s))
                    continue;
                for (size_t i = k.ga[x].s; i < k.ga[x].e; i++)
                    for (size_t j = k.ga[z].s; j < k.ga[z].e; j++) {
                        bool cut = false;
                        if (!meet(ba[i], ba[j], s) || !on_screen(f, s.u0, s.u1, s.v0, s.v1, cut))
                            continue;
                        take(
                            rec((int)a, qa[i].part, (int)a, qa[j].part, -1, copies), f, (int)a, s, ba[i], ba[j], true,
                            [&] { return glyph_ink(A, qa[i], ba[i], s, 0, 0) && glyph_ink(A, qa[j], ba[j], s, 0, 0); },
                            [&] {
                                return accent_of(A, qa[i], ba[i], A, qa[j], ba[j], s, 0, 0);
                            },
                            [&](Hit& h) {
                                h.unfit = h.unfit || A.unfit;
                                collide_words(a, qa[i], h.wa, sizeof h.wa);
                                collide_words(a, qa[j], h.wb, sizeof h.wb);
                            });
                    }
            }
        for (size_t b = a + 1; b < n; b++) {
            if (k.quad[b].empty())
                continue;
            const Lane& B = ar_.lanes[b];
            Axes fk = axes_of(B.spec->angle, B.ox, B.oy);
            double ta = small_of(A, (int)b), tb = small_of(B, (int)a);
            int sx = 0, sy = 0;
            if (B.spec->angle != A.spec->angle) {
                sx = fk.dx * f.nx + fk.dy * f.ny > 0 ? 1 : -1;
                sy = fk.nx * f.dx + fk.ny * f.dy > 0 ? 1 : -1;
            }
            boxes(B, now, A.spec->angle, A.ox, A.oy, k.kb, k.kq);
            if (now >= B.out)
                collide_drawn(B, now, k.kb, k.kq);
            group(k.kb, k.kq, k.gb);
            for (const Collide::Run& x : k.ga)
                for (const Collide::Run& z : k.gb) {
                    Box s;
                    if (!meet(x.bb, z.bb, s))
                        continue;
                    for (size_t i = x.s; i < x.e; i++)
                        for (size_t j = z.s; j < z.e; j++) {
                            bool cut = false;
                            if (!meet(ba[i], k.kb[j], s) || !on_screen(f, s.u0, s.u1, s.v0, s.v1, cut))
                                continue;
                            const Quad& qb = k.kq[j];
                            const Box& bb = k.kb[j];
                            take(
                                rec((int)a, qa[i].part, (int)b, qb.part, -1, false), f, (int)a, s, ba[i], bb, true,
                                [&] { return glyph_ink(A, qa[i], ba[i], s, 0, 0) && glyph_ink(B, qb, bb, s, sx, sy); },
                                [&] {
                                    return accent_of(A, qa[i], ba[i], B, qb, bb, s, sx, sy);
                                },
                                [&](Hit& h) {
                                    h.unfit = h.unfit || A.unfit || B.unfit;
                                    h.small = !h.accent && small_in(A, qa[i], ba[i], ta, B, qb, bb, tb,
                                                                    A.bare >> b & 1, s, sx, sy);
                                    collide_words(a, qa[i], h.wa, sizeof h.wa);
                                    collide_words(b, qb, h.wb, sizeof h.wb);
                                });
                        }
                }
            clip(k.kb, k.sb);
            Collide::Near& e = k.near[a * n + b];
            bool bare = A.bare >> b & 1;
            double best = e.least >= 0 && !e.wide ? std::min(e.least, Collide::kNearReach) : Collide::kNearReach,
                   wide = 1e18;
            bool exact = false;
            for (size_t i = 0; i < ba.size() && best > 0; i++) {
                const Box& ca = k.sa[i];
                for (size_t j = 0; j < k.kb.size() && best > 0 && ca.u1 >= ca.u0; j++) {
                    const Box& cb = k.sb[j];
                    if (cb.u1 < cb.u0)
                        continue;
                    double d = apart(ca, cb);
                    wide = std::min(wide, d);
                    if (d >= best)
                        continue;
                    ink_near(A, qa[i], ba[i], ca, cb, best, 0, 0, bare, ta, k.ia);
                    ink_near(B, k.kq[j], k.kb[j], cb, ca, best, sx, sy, bare, tb, k.ib);
                    for (const Box& p : k.ia)
                        for (const Box& o : k.ib) {
                            double g = apart(p, o);
                            if (g < best) {
                                best = g;
                                exact = true;
                            }
                        }
                }
            }
            if (exact || (wide < 1e18 && (e.least < 0 || (e.wide && wide < e.least)))) {
                e.least = exact ? best : wide;
                e.at = now;
                e.wide = !exact;
            }
        }
    }
    static const char* const kSide[] = {"top", "bottom", "left", "right"};
    Axes screen = axes_of(0, 0, 0);
    for (size_t i = 0; i < n; i++) {
        const Lane& l = ar_.lanes[i];
        int ang = l.spec->angle;
        if (turned(ang))
            continue;
        Axes f = axes_of(ang, l.ox, l.oy);
        bool up = ang == 0;
        double t0 = 0, t1 = 0;
        if (!k.quad[i].empty()) {
            ink_rel(l, t0, t1);
            double at = pen_n(l) - (ang == 90 ? -1 : 1) * l.walk / 65536.0;
            t0 += at;
            t1 += at;
        }
        for (size_t j = 0; j < k.quad[i].size(); j++) {
            const Quad& q = k.quad[i][j];
            double x0 = 1e18, x1 = -1e18, y0 = 1e18, y1 = -1e18;
            for (const Pt& c : q.p) {
                x0 = std::min(x0, c.x / 64.0);
                x1 = std::max(x1, c.x / 64.0);
                y0 = std::min(y0, c.y / 64.0);
                y1 = std::max(y1, c.y / 64.0);
            }
            for (int side = 0; side < 2; side++) {
                double a0 = up ? std::max(x0, 0.0) : std::max(y0, 0.0);
                double a1 = up ? std::min(x1, (double)kPortraitW) : std::min(y1, (double)kPortraitH);
                double lim = !side ? 0.0 : up ? (double)kPortraitH : (double)kPortraitW;
                double c0 = up ? y0 : x0, c1 = up ? y1 : x1;
                if (side)
                    c0 = std::max(c0, lim);
                else
                    c1 = std::min(c1, lim);
                if (a1 <= a0 || c1 <= c0)
                    continue;
                Box s = up ? Box{a0, a1, c0, c1} : Box{c0, c1, a0, a1};
                Box o{1e18, -1e18, 1e18, -1e18};
                for (int m = 0; m < 4; m++) {
                    double px = m & 1 ? s.u1 : s.u0, py = m & 2 ? s.v1 : s.v0, u = f.u(px, py), v = f.v(px, py);
                    o = {std::min(o.u0, u), std::max(o.u1, u), std::min(o.v0, v), std::max(o.v1, v)};
                }
                int code = (up ? 0 : 2) + side;
                bool token = side ? t1 > lim + 1e-6 : t0 < lim - 1e-6;
                take(
                    rec((int)i, q.part, -1, 0, code, false), screen, -1, s, k.box[i][j], Box{},
                    !l.spec->top && !l.spec->fixed && !token,
                    [&] { return glyph_ink(l, q, k.box[i][j], o, 0, 0); }, [] { return false; },
                    [&](Hit& h) {
                        collide_words(i, q, h.wa, sizeof h.wa);
                        snprintf(h.wb, sizeof h.wb, "edge %s", kSide[code]);
                        h.x = up ? a0 : lim;
                        h.y = up ? lim : a0;
                        h.w = a1 - a0;
                        h.h = c1 - c0;
                    });
            }
        }
    }
    k.hit += any;
}

void Saver::collide_flush()
{
    Scope scope(Fit::Kept, "saver");
    prof::Scope sec(prof::SaverCollide);
    Collide& k = *collide_;
    if (k.judged && k.say) {
        std::sort(k.hits.begin(), k.hits.end(), [](const Hit& x, const Hit& y) {
            int kx[] = {x.b < 0, x.a, x.pa, x.b, x.pb, x.side, x.copies},
                ky[] = {y.b < 0, y.a, y.pa, y.b, y.pb, y.side, y.copies};
            return std::lexicographical_compare(kx, kx + 7, ky, ky + 7);
        });
        const char* sc = name(ar_.scene);
        bool minor = ar_.scene == H || ar_.scene == E || ar_.scene == M || ar_.scene == N, fail = false, flat = false,
             diag = false;
        int pairs = 0, inks = 0, accents = 0, smalls = 0, edges = 0, designs = 0, live = 0;
        for (const Hit& h : k.hits) {
            bool d = h.design;
            fail = fail || !d;
            pairs += h.b >= 0;
            inks += h.b >= 0 && h.ink;
            accents += h.b >= 0 && h.accent;
            smalls += h.b >= 0 && h.small;
            edges += h.b < 0 && !d;
            designs += d;
        }
        for (const Lane& l : ar_.lanes)
            if (!l.skip) {
                live++;
                flat = flat || l.spec->angle == 90;
                diag = diag || turned(l.spec->angle);
            }
        std::vector<std::pair<size_t, int>> lost;
        for (size_t i = 0; i < ar_.lanes.size(); i++)
            if (ar_.lanes[i].nofit)
                lost.push_back({i, ar_.lanes[i].nofit_by});
        fail = fail || !lost.empty() || k.missing > 0;
        double u = tok::u / 65536.0;
        char line[1024];
        snprintf(line, sizeof line,
                 "funeos: saver collide scene %s %s board %s %dx%d %s u %.1f ground %s lanes %d lyrics %s start %.3f "
                 "s after show\n",
                 sc, diag ? "diagonal" : flat ? "horizontal+vertical" : "horizontal", board::kName, kPortraitW,
                 kPortraitH, kPortraitW < kPortraitH ? "portrait" : "landscape", u, k.laid, live,
                 words() ? "on" : "off", (ar_.scene_at - shown_at_) / 1000.0);
        k.say(line, fail);
        for (const Hit& h : k.hits) {
            char bits[64] = "-";
            if (h.b >= 0) {
                const Lane &A = ar_.lanes[(size_t)h.a], &B = ar_.lanes[(size_t)h.b];
                bool self = h.a == h.b;
                uint8_t ab = (uint8_t)(1u << h.b), ba = (uint8_t)(1u << h.a);
                int later = A.t0 > B.t0 ? h.a : h.b, other = later == h.a ? h.b : h.a;
                const bool on[] = {
                    h.unfit || A.unfit || B.unfit,
                    !self && ((A.caps & ab) || (B.caps & ba) || (A.spent & ab)),
                    !self && ((A.stuck & ab) || (B.stuck & ba) || (A.rows & ab)),
                    !self && ar_.lanes[(size_t)later].block.lane == other && lane_hold(later) > 0,
                    !self && ((A.slots & ab) || (B.slots & ba))};
                static const char* const kBits[] = {"unfit", "cap", "short", "hold", "walk"};
                size_t m = 0;
                for (size_t j = 0; j < sizeof on / sizeof on[0]; j++)
                    if (on[j])
                        m += (size_t)snprintf(bits + m, sizeof bits - m, "%s%s", m ? "+" : "", kBits[j]);
                if (!m)
                    snprintf(bits, sizeof bits, "none");
            }
            bool d = h.design;
            snprintf(line, sizeof line,
                     "funeos: saver collide %s %s / %s over %.0fx%.0f px %.1fx%.1f u at %.0f,%.0f first %.3f s max "
                     "%.3f s frames %d %s judge %s%s%s%s%s%s\n",
                     sc, h.wa, h.wb, h.w, h.h, h.w / u, h.h / u, h.x, h.y, (h.first - ar_.scene_at) / 1000.0,
                     (h.at - ar_.scene_at) / 1000.0, h.frames, h.ink ? "ink" : "box", bits, h.accent ? " accent" : "",
                     h.small ? " small" : "", (h.accent && minor) || h.small ? " minor" : "", d ? " design" : "",
                     h.met ? "" : h.key ? " key" : " whoosh");
            k.say(line, !d);
        }
        for (const std::pair<size_t, int>& e : lost) {
            const Spec& sp = *ar_.lanes[e.first].spec;
            snprintf(line, sizeof line, "funeos: saver collide nofit %s %s by %s class %s\n", sc, sp.id,
                     e.second >= 0 ? ar_.lanes[(size_t)e.second].spec->id : "-",
                     sp.src == Src::Art ? "tile" : sp.repeat ? "row" : "once");
            k.say(line, true);
        }
        snprintf(line, sizeof line,
                 "funeos: saver collide end %s pairs %d ink %d accent %d edge %d design %d frames %d of %d nofit %d "
                 "sync %d missing %d wait %d small %d\n",
                 sc, pairs, inks, accents, edges, designs, k.hit, k.judged, (int)lost.size(), k.syncs, k.missing,
                 k.wait, smalls);
        k.say(line, fail);
        size_t m = ar_.lanes.size();
        int near = 0, gaps = 0, overs = 0, unders = 0;
        for (size_t a = 0; a < m && k.near.size() == m * m; a++)
            for (size_t b = a + 1; b < m; b++) {
                const Collide::Near& e = k.near[a * m + b];
                if (e.least < 0)
                    continue;
                const Spec &A = *ar_.lanes[a].spec, &B = *ar_.lanes[b].spec;
                bool same = A.angle == B.angle;
                double g = same ? slot_gap(A.angle) : px_of(tok::saverCrossGap), o = e.least - g;
                double q = same && turned(A.angle) ? 1 / std::sqrt(2.0) : 1;
                char axis[16];
                if (same)
                    snprintf(axis, sizeof axis, "%d", A.angle);
                else
                    snprintf(axis, sizeof axis, "%d/%d", A.angle, B.angle);
                snprintf(line, sizeof line,
                         "funeos: saver collide near %s %s / %s axis %s least %.2f px %.2f u at %.3f s gap %.2f px "
                         "over %.2f%s\n",
                         sc, A.id, B.id, axis, e.least, e.least / u, (e.at - ar_.scene_at) / 1000.0, g, o,
                         e.wide ? " wide" : "");
                k.say(line, false);
                near++;
                overs += e.wide || o >= q - 1e-6;
                gaps += !e.wide && o >= -1e-6 && o < q - 1e-6;
                unders += !e.wide && o < -1e-6;
            }
        snprintf(line, sizeof line, "funeos: saver collide near end %s pairs %d at gap %d over %d under %d\n", sc, near,
                 gaps, overs, unders);
        k.say(line, false);
    }
    k.hits.clear();
    k.near.clear();
    k.nmarks = k.lost = 0;
    k.judged = k.hit = k.syncs = k.missing = k.wait = 0;
    k.last = -1;
    k.laid = "bg";
}

void Saver::collide_box(Canvas& c, int angle, int64_t ox, int64_t oy, const Box& b, double grow, uint32_t rgb, int a,
                        bool keep)
{
    Axes f = axes_of(angle, ox, oy);
    int s = std::max(1, px(kOne));
    double u0 = b.u0 - grow, u1 = b.u1 + grow, v0 = b.v0 - grow, v1 = b.v1 + grow;
    double xs[4], ys[4], ix[4], iy[4];
    for (int k = 0; k < 4; k++) {
        double u = k == 1 || k == 2 ? u1 : u0, v = k >= 2 ? v1 : v0, iu = u == u0 ? u + s : u - s,
               iv = v == v0 ? v + s : v - s;
        xs[k] = f.ox + u * f.dx + v * f.nx;
        ys[k] = f.oy + u * f.dy + v * f.ny;
        ix[k] = f.ox + iu * f.dx + iv * f.nx;
        iy[k] = f.oy + iu * f.dy + iv * f.ny;
    }
    Rect o{(int)std::floor(*std::min_element(xs, xs + 4)), (int)std::floor(*std::min_element(ys, ys + 4)),
           (int)std::ceil(*std::max_element(xs, xs + 4)), (int)std::ceil(*std::max_element(ys, ys + 4))};
    if (!turned(angle)) {
        if (keep)
            o = o.intersect(kScreen);
        c.blend({o.x0, o.y0, o.x1, o.y0 + s}, rgb, a);
        c.blend({o.x0, o.y1 - s, o.x1, o.y1}, rgb, a);
        c.blend({o.x0, o.y0 + s, o.x0 + s, o.y1 - s}, rgb, a);
        c.blend({o.x1 - s, o.y0 + s, o.x1, o.y1 - s}, rgb, a);
        return;
    }
    bool inner = u1 - u0 > 2 * s && v1 - v0 > 2 * s;
    auto span = [](const double* x, const double* y, double yc, int& p0, int& p1) {
        double lo = 1e18, hi = -1e18;
        for (int e = 0; e < 4; e++) {
            double ya = y[e], yb = y[(e + 1) & 3];
            if ((yc < ya) == (yc < yb))
                continue;
            double xc = x[e] + (x[(e + 1) & 3] - x[e]) * (yc - ya) / (yb - ya);
            lo = std::min(lo, xc);
            hi = std::max(hi, xc);
        }
        p0 = hi > lo ? (int)std::ceil(lo - 0.5) : 1;
        p1 = hi > lo ? (int)std::floor(hi - 0.5) : 0;
    };
    int h = o.y1 - o.y0;
    if (h <= 0)
        return;
    std::vector<uint8_t>& rows = collide_->rows;
    rows.assign((size_t)h * 4, 0);
    for (int r = 0; r < h; r++) {
        double yc = o.y0 + r + 0.5;
        int p0, p1, i0 = 1, i1 = 0;
        span(xs, ys, yc, p0, p1);
        if (p1 < p0)
            continue;
        if (inner)
            span(ix, iy, yc, i0, i1);
        int at = p0 - o.x0, n = p1 - p0 + 1;
        rows[(size_t)r * 4] = (uint8_t)(at & 255);
        rows[(size_t)r * 4 + 1] = (uint8_t)(at >> 8);
        rows[(size_t)r * 4 + 2] = (uint8_t)(n & 255);
        rows[(size_t)r * 4 + 3] = (uint8_t)(n >> 8);
        for (int x = p0; x <= p1; x++)
            rows.push_back(x >= i0 && x <= i1 ? 0 : 255);
    }
    c.spans(rows.data(), h, o.x0, o.y0, rgb, a);
}

Rect Saver::collide_bar(int side, const Box& b) const
{
    int s = std::max(1, px(kOne)), x0 = (int)std::floor(b.u0), x1 = (int)std::ceil(b.u1), y0 = (int)std::floor(b.v0),
        y1 = (int)std::ceil(b.v1);
    return side == 0   ? Rect{x0, 0, x1, s}
           : side == 1 ? Rect{x0, kPortraitH - s, x1, kPortraitH}
           : side == 2 ? Rect{0, y0, s, y1}
                       : Rect{kPortraitW - s, y0, kPortraitW, y1};
}

void Saver::collide_draw(Canvas& c, int64_t now)
{
    Collide& k = *collide_;
    k.drawn = now;
    if (k.last != now)
        return;
    const Palette& pal = palette(dark_scheme());
    int s = std::max(1, px(kOne)), mid = alpha256(tok::alpha_mid), full = alpha256(tok::alpha_full);
    auto bound = [](const Axes& f, const Box& b, double g) {
        double xs[4], ys[4];
        for (int j = 0; j < 4; j++) {
            double u = j == 1 || j == 2 ? b.u1 + g : b.u0 - g, v = j >= 2 ? b.v1 + g : b.v0 - g;
            xs[j] = f.ox + u * f.dx + v * f.nx;
            ys[j] = f.oy + u * f.dy + v * f.ny;
        }
        return Rect{(int)std::floor(*std::min_element(xs, xs + 4)), (int)std::floor(*std::min_element(ys, ys + 4)),
                    (int)std::ceil(*std::max_element(xs, xs + 4)), (int)std::ceil(*std::max_element(ys, ys + 4))};
    };
    auto frame = [&](int lane) {
        const Lane& l = ar_.lanes[(size_t)lane];
        return axes_of(l.spec->angle, l.ox, l.oy);
    };
    for (size_t i = 0; i < k.box.size() && i < ar_.lanes.size(); i++)
        for (const Box& b : k.box[i]) {
            collide_box(c, ar_.lanes[i].spec->angle, ar_.lanes[i].ox, ar_.lanes[i].oy, b, 2 * s, pal.black, mid, false);
            collide_box(c, ar_.lanes[i].spec->angle, ar_.lanes[i].ox, ar_.lanes[i].oy, b, s, pal.ink, mid, false);
        }
    for (int m = 0; m < k.nmarks; m++) {
        Collide::Mark& mk = k.marks[m];
        const Hit& h = k.hits[(size_t)mk.hit];
        mk.r = h.b < 0 ? collide_bar(h.side, mk.box) : bound(frame(mk.lane), mk.box, s);
        if (h.b >= 0 && !turned(ar_.lanes[(size_t)mk.lane].spec->angle))
            mk.r = mk.r.intersect(kScreen);
    }
    k.order.clear();
    for (size_t i = 0; i < k.hits.size(); i++)
        if (k.hits[i].last == now)
            k.order.push_back(i);
    std::sort(k.order.begin(), k.order.end(), [&](size_t x, size_t z) {
        const Hit &p = k.hits[x], &q = k.hits[z];
        return p.design != q.design ? !p.design : p.cur > q.cur;
    });
    auto head = [](const char* w, char* out, size_t n) {
        const char* sp = strchr(w, ' ');
        sp = sp ? strchr(sp + 1, ' ') : nullptr;
        snprintf(out, n, "%.*s", (int)(sp ? sp - w : (long)strlen(w)), w);
    };
    TextStyle st = role::sectionLabel.style();
    int la = alpha256(role::sectionLabel.alpha), ba = alpha256(tok::alpha_high);
    k.nlabels = 0;
    for (size_t o = 0; o < k.order.size() && k.nlabels < Collide::kLabels; o++) {
        const Hit& h = k.hits[k.order[o]];
        Collide::Label& lb = k.labels[k.nlabels++];
        char pa[40], pb[40];
        head(h.wa, pa, sizeof pa);
        Axes f = frame(h.a);
        Rect bb, ra = bound(f, h.ga, 0), rb;
        if (h.b < 0) {
            snprintf(lb.text, sizeof lb.text, "%s %sEDGE %.0f", pa, h.design ? "DESIGN " : "",
                     h.side < 2 ? h.box.v1 - h.box.v0 : h.box.u1 - h.box.u0);
            bb = collide_bar(h.side, h.box);
        } else {
            head(h.wb, pb, sizeof pb);
            snprintf(lb.text, sizeof lb.text, "%s/%s %.0fX%.0f", pa, pb, h.box.u1 - h.box.u0, h.box.v1 - h.box.v0);
            bb = bound(f, h.box, 2 * s);
            rb = bound(f, h.gb, 0);
        }
        int l64 = 0, r64 = 0, top = 0, bottom = 0;
        fonts_.ink64(st, lb.text, l64, r64);
        fonts_.ink_rows(st, lb.text, top, bottom);
        int w = (r64 - l64 + 63) / 64 + 2 * s, hh = bottom - top + 2 * s, mx = std::max(0, kPortraitW - w),
            my = std::max(0, kPortraitH - hh);
        int lx = std::clamp(bb.x0, 0, mx), rx = std::clamp(bb.x1 - w, 0, mx), ty = std::clamp(bb.y0, 0, my),
            by = std::clamp(bb.y1 - hh, 0, my);
        const int xs[] = {bb.x1 + s, bb.x1 + s, bb.x0 - s - w, bb.x0 - s - w, lx, rx, lx, rx},
                  ys[] = {ty, by, ty, by, bb.y0 - s - hh, bb.y0 - s - hh, bb.y1 + s, bb.y1 + s};
        lb.shown = false;
        for (size_t j = 0; j < sizeof xs / sizeof xs[0] && !lb.shown; j++) {
            Rect r{xs[j], ys[j], xs[j] + w, ys[j] + hh};
            bool clear = r.x0 >= 0 && r.y0 >= 0 && r.x1 <= kPortraitW && r.y1 <= kPortraitH &&
                         r.intersect(ra).empty() && r.intersect(rb).empty();
            for (int m = 0; clear && m < k.nmarks; m++)
                clear = r.intersect(k.marks[m].r).empty();
            for (int m = 0; clear && m + 1 < k.nlabels; m++)
                clear = !k.labels[m].shown || r.intersect(k.labels[m].r).empty();
            lb.r = r;
            lb.shown = clear;
        }
        if (!lb.shown)
            continue;
        c.blend(lb.r, pal.black, ba);
        fonts_.draw(c, st, lb.text, (lb.r.x0 + s) * 64 - l64, lb.r.y0 + s - top, pal.ink, la);
    }
    for (int m = 0; m < k.nmarks; m++) {
        const Collide::Mark& mk = k.marks[m];
        const Hit& h = k.hits[(size_t)mk.hit];
        if (h.b < 0) {
            c.blend(mk.r, h.design ? pal.ink : pal.hues[18], h.design || !mk.ink ? mid : full);
            continue;
        }
        const Lane& l = ar_.lanes[(size_t)mk.lane];
        collide_box(c, l.spec->angle, l.ox, l.oy, mk.box, s, mk.accent ? pal.hues[5] : pal.hues[0], mk.ink ? full : mid,
                    true);
    }
}

void Saver::collide_frame()
{
    Scope scope(Fit::Kept, "saver");
    Collide& k = *collide_;
    if (!k.say || k.drawn < 0)
        return;
    static const char* const kSide[] = {"top", "bottom", "left", "right"};
    const char* sc = name(ar_.scene);
    bool on = k.last == k.drawn;
    char line[512];
    snprintf(line, sizeof line, "funeos: saver collide frame %s at %.3f s marks %d lost %d labels %d\n", sc,
             (k.drawn - ar_.scene_at) / 1000.0, on ? k.nmarks : 0, on ? k.lost : 0, on ? k.nlabels : 0);
    k.say(line, false);
    for (int m = 0; on && m < k.nmarks; m++) {
        const Collide::Mark& mk = k.marks[m];
        const Hit& h = k.hits[(size_t)mk.hit];
        const char* sp = strchr(h.wa, ' ');
        sp = sp ? strchr(sp + 1, ' ') : nullptr;
        int na = (int)(sp ? sp - h.wa : (long)strlen(h.wa));
        double w = mk.box.u1 - mk.box.u0, d = mk.box.v1 - mk.box.v0, x = mk.box.u0, y = mk.box.v0;
        if (h.b < 0) {
            bool up = h.side < 2;
            double ex = up ? x : h.side == 2 ? 0.0 : (double)kPortraitW, ey = !up ? y : h.side == 0 ? 0.0 : kPortraitH;
            snprintf(line, sizeof line,
                     "funeos: saver collide frame %s %.*s / edge %s bar %.0fx%.0f px at %.0f,%.0f %s%s\n", sc, na,
                     h.wa, kSide[h.side], up ? w : d, up ? d : w, ex, ey, mk.ink ? "ink" : "box",
                     h.design ? " design" : "");
        } else {
            const Lane& l = ar_.lanes[(size_t)mk.lane];
            Axes f = axes_of(l.spec->angle, l.ox, l.oy);
            const char* sq = strchr(h.wb, ' ');
            sq = sq ? strchr(sq + 1, ' ') : nullptr;
            int nb = (int)(sq ? sq - h.wb : (long)strlen(h.wb));
            snprintf(line, sizeof line,
                     "funeos: saver collide frame %s %.*s / %.*s ring %.0fx%.0f px at %.0f,%.0f %s%s\n", sc, na,
                     h.wa, nb, h.wb, w, d, f.ox + x * f.dx + y * f.nx, f.oy + x * f.dy + y * f.ny,
                     mk.ink ? "ink" : "box", mk.accent ? " accent" : "");
        }
        k.say(line, false);
    }
    for (int m = 0; on && m < k.nlabels; m++) {
        const Collide::Label& lb = k.labels[m];
        if (lb.shown)
            snprintf(line, sizeof line, "funeos: saver collide frame %s label \"%s\" at %d,%d %dx%d px\n", sc,
                     lb.text, lb.r.x0, lb.r.y0, lb.r.x1 - lb.r.x0, lb.r.y1 - lb.r.y0);
        else
            snprintf(line, sizeof line, "funeos: saver collide frame %s label \"%s\" none\n", sc, lb.text);
        k.say(line, false);
    }
}

int Saver::mv_w() { return kPortraitH; }

int Saver::mv_h() { return kPortraitH; }

void Saver::mv_stagger(const MvText& t, const MvLine& l, const std::vector<uint32_t>& bytes, bool dense,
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
    size_t n = t.n;
    if (n > 0) {
        std::vector<size_t> of(order.size());
        std::vector<int64_t> count(n, 0), seen(n, 0);
        for (size_t k : order) {
            size_t c = 0;
            while (c + 1 < n && t.words[c + 1].byte <= bytes[k])
                c++;
            of[k] = c;
            count[c]++;
        }
        int64_t tail = l.gap ? std::min(l.sung, l.hold) : l.hold;
        for (size_t k : order) {
            size_t c = of[k];
            int64_t span = std::max<int64_t>(0, (c + 1 < n ? t.words[c + 1].ms : tail) - t.words[c].ms);
            at[k] = t.words[c].ms + seen[c]++ * std::min(step, span / count[c]);
        }
        return;
    }
    int64_t sung = l.gap ? (median > 0 ? std::min({l.sung, l.hold, median}) : std::min(l.sung, l.hold)) : l.hold;
    int64_t spread = (sung * (dense ? tok::mvDenseSpread : tok::mvSpread) + kHalf) >> kFxBits;
    int64_t gap = order.size() > 1 ? std::min<int64_t>(step, spread / (int64_t)(order.size() - 1)) : 0;
    for (size_t k = 0; k < order.size(); k++)
        at[order[k]] = (int64_t)k * gap;
}

Saver::MvText Saver::mv_text(const Words& w, int line)
{
    MvText t;
    if (line < 0)
        return t;
    t.text = w.line(line);
    if ((size_t)line + 1 < w.wat.size()) {
        size_t a = std::min<size_t>(w.wat[(size_t)line], w.words.size()),
               b = std::min<size_t>(w.wat[(size_t)line + 1], w.words.size());
        t.words = w.words.data() + a;
        t.n = b > a ? b - a : 0;
    }
    return t;
}

Saver::MvText Saver::mv_role_text(const Words& w, int role)
{
    MvText t;
    if (role < 0)
        return t;
    const Words::Role& r = w.roles[(size_t)role];
    size_t a = std::min<size_t>(r.w0, w.rwords.size()), b = std::min<size_t>(r.w1, w.rwords.size());
    t.text = w.role(role);
    t.words = w.rwords.data() + a;
    t.n = b > a ? b - a : 0;
    return t;
}

Saver::MvText Saver::mv_sub(const Words& w, const MvLine& l)
{
    return l.tr >= 0 ? mv_role_text(w, l.tr) : mv_text(w, l.sub);
}

void Saver::mv_group(const Words& w, MvPlan& p, int& extra)
{
    int n = w.lines();
    bool roles = w.rat.size() == (size_t)n + 1;
    p.of.assign((size_t)n, -1);
    for (int i = 0; i < n;) {
        MvLine l;
        l.ms = l.show = w.ms[(size_t)i];
        int j = i + 1;
        while (j < n && w.ms[(size_t)j] == l.ms)
            j++;
        for (int k = i; k < j; k++) {
            if (stripped(w.line(k)).empty())
                continue;
            if (l.main < 0)
                l.main = k;
            else if (l.sub < 0 && !roles)
                l.sub = k;
            else
                extra++;
        }
        l.blank = l.main < 0;
        if (l.blank)
            l.main = i;
        if (!l.blank && roles) {
            int tl = -1, ro = -1;
            for (uint32_t r = w.rat[(size_t)l.main]; r < w.rat[(size_t)l.main + 1]; r++)
                if (w.roles[r].kind == LrcRoleKind::Translation)
                    tl = (int)r;
                else if (w.roles[r].kind == LrcRoleKind::Translit)
                    ro = (int)r;
            bool timed = ro >= 0 && w.roles[(size_t)ro].w1 > w.roles[(size_t)ro].w0;
            l.ruby = timed || tl >= 0 ? ro : -1;
            l.tr = tl >= 0 ? tl : l.ruby < 0 ? ro : -1;
        }
        for (int k = i; k < j; k++)
            p.of[(size_t)k] = (int)p.lines.size();
        p.lines.push_back(l);
        i = j;
    }
}

bool Saver::mv_kana(const Words& w, const std::vector<MvLine>& lines)
{
    for (const MvLine& l : lines)
        if (!l.blank && (kana(w.line(l.main)) || kana(mv_sub(w, l).text)))
            return true;
    return false;
}

Saver::MvKind Saver::mv_kind(MvForm f)
{
    if (f == MvForm::Column)
        return MvKind::Vert;
    if (f == MvForm::Lead || f == MvForm::Edge)
        return MvKind::Lead;
    return f == MvForm::BigRow ? MvKind::Big : MvKind::Small;
}

int64_t Saver::mv_out(const MvPlan& p, int i)
{
    const MvLine& l = p.lines[(size_t)i];
    const MvLayout& lay = mv_layout(*p.look, l.layout);
    if ((size_t)i + 1 < p.lines.size() && p.lines[(size_t)i + 1].piece)
        return std::min<int64_t>(ms(lay.leave_ms ? lay.leave_ms : lay.out_ms), p.lines[(size_t)i + 1].ms - l.ms);
    return ms(mv_glitch(p, i) ? lay.glitch_ms : lay.out_ms);
}

bool Saver::mv_glitch(const MvPlan& p, int i)
{
    const MvLine& l = p.lines[(size_t)i];
    if (!mv_layout(*p.look, l.layout).glitch || l.run <= 0)
        return false;
    for (size_t k = (size_t)i + 1; k < p.lines.size(); k++)
        if (!p.lines[k].blank)
            return p.lines[k].run != l.run;
    return true;
}

Saver::MvPlan Saver::mv_plan(const Words& w, std::vector<int32_t>& wide64, const std::vector<int32_t>& wide0,
                             const std::vector<std::vector<MvPhrase>>& phrases, const std::vector<int>& pitch,
                             const MvLook& look)
{
    MvPlan p;
    p.look = &look;
    p.page_open = ms(tok::motion_mvOpen);
    for (uint16_t e = 0; e < look.n_events; e++)
        if (look.events[e].kind == MvEvKind::Spot)
            p.spot = std::max(p.spot, look.events[e].reach);
    int n = w.lines();
    if (n <= 0 || w.ms.size() != (size_t)n)
        return p;
    int extra = 0;
    mv_group(w, p, extra);
    if (extra)
        log_info("funeos: mv: %d extra lines at one time are not shown\n", extra);
    int64_t gap = mv_gap_ms(look);
    int m = (int)p.lines.size();
    p.twin.assign((size_t)m, -1);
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
    std::vector<int> at;
    for (int i = 0; i < m && look.exact_repeat; i++)
        if (!p.lines[(size_t)i].blank)
            at.push_back(i);
    int u = (int)at.size();
    std::vector<std::string> key((size_t)u);
    for (int i = 0; i < u; i++)
        key[(size_t)i] = mv_norm(w.line(p.lines[(size_t)at[(size_t)i]].main));
    int run = std::max(2, tok::mvChorusRun >> kFxBits);
    std::vector<int> id((size_t)u, -1), by, other((size_t)u, u), mark((size_t)u + 1, 0);
    for (int i = 0; i < u; i++)
        if (!key[(size_t)i].empty())
            by.push_back(i);
    std::sort(by.begin(), by.end(), [&](int x, int y) { return key[(size_t)x] < key[(size_t)y]; });
    for (size_t x = 0; x < by.size(); x++)
        id[(size_t)by[x]] = x && key[(size_t)by[x]] == key[(size_t)by[x - 1]] ? id[(size_t)by[x - 1]] : (int)x;
    for (int i = u - 2; i >= 0; i--)
        other[(size_t)i] = id[(size_t)i + 1] != id[(size_t)i] ? i + 1 : other[(size_t)i + 1];
    for (int d = 1; d < u; d++)
        for (int i = u - 1 - d, same = 0; i >= 0; i--) {
            same = id[(size_t)i] >= 0 && id[(size_t)i] == id[(size_t)(i + d)] ? same + 1 : 0;
            int len = std::min(same, d);
            if (len < run || other[(size_t)i] >= i + len)
                continue;
            mark[(size_t)i]++;
            mark[(size_t)(i + len)]--;
            mark[(size_t)(i + d)]++;
            mark[(size_t)(i + d + len)]--;
        }
    for (int i = 0, on = 0; i < u; i++) {
        on += mark[(size_t)i];
        MvLine& l = p.lines[(size_t)at[(size_t)i]];
        l.chorus = l.chorus || on > 0;
    }
    if (!look.exact_repeat)
        mv_runs(w, p);
    std::vector<int64_t> deltas;
    bool was = false, after = true;
    int prev = -1;
    p.sections.push_back(0);
    p.role_cut.push_back(0);
    for (int i = 0; i < m; i++) {
        MvLine& l = p.lines[(size_t)i];
        if (l.blank) {
            after = after || l.gap;
            continue;
        }
        l.entry = l.chorus && (!was || after);
        if (look.exact_repeat) {
            l.role = l.chorus ? MvRole::Chorus : MvRole::Verse;
            if (l.entry)
                p.runs.emplace_back();
            if (l.chorus) {
                l.run = (int)p.runs.size();
                l.index = (int)p.runs.back().size();
                p.runs.back().push_back(i);
            }
        }
        if (look.exact_repeat && prev >= 0 && (l.chorus != was || after)) {
            p.sections.push_back(l.ms);
            p.role_cut.push_back(0);
        }
        if (prev >= 0 && !after)
            deltas.push_back(l.ms - p.lines[(size_t)prev].ms);
        was = l.chorus;
        after = l.gap;
        prev = i;
    }
    std::vector<std::pair<int64_t, uint8_t>> cuts;
    for (size_t j = 0; j < p.sections.size(); j++)
        cuts.push_back({p.sections[j], p.role_cut[j]});
    std::sort(cuts.begin(), cuts.end());
    cuts.erase(std::unique(cuts.begin(), cuts.end(), [](const auto& x, const auto& y) { return x.first == y.first; }),
               cuts.end());
    p.sections.clear();
    p.role_cut.clear();
    for (const auto& [a, flag] : cuts) {
        p.sections.push_back(a);
        p.role_cut.push_back(flag);
    }
    for (const MvSpan& s : p.gaps) {
        auto it = std::lower_bound(p.lines.begin(), p.lines.end(), s.b,
                                   [](const MvLine& l, int64_t x) { return l.ms < x; });
        if (s.b < p.end && it != p.lines.end() && it->ms == s.b)
            it->cut = !it->entry;
    }
    if (p.first >= 0 && p.lines[(size_t)p.first].ms > ms(tok::motion_mvOpen))
        p.lines[(size_t)p.first].cut = !p.lines[(size_t)p.first].entry;
    for (size_t j = 0; j < p.sections.size(); j++) {
        int64_t a = p.sections[j];
        MvLine* at = nullptr;
        for (MvLine& l : p.lines)
            if (!l.blank && l.ms >= a) {
                at = &l;
                break;
            }
        if (at && a > 0 && !p.role_cut[j])
            at->cut = !at->entry;
        p.chorus.push_back(at && at->chorus);
    }
    for (size_t j = 0; j < p.sections.size() && look.exact_repeat; j++) {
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
        p.role_cut.insert(p.role_cut.begin() + (ptrdiff_t)j + 1, 0);
        j++;
    }
    if (!deltas.empty()) {
        std::nth_element(deltas.begin(), deltas.begin() + (long)(deltas.size() / 2), deltas.end());
        p.median = deltas[deltas.size() / 2];
    }
    p.dense = p.median > 0 && p.median < ms(tok::motion_mvDense);
    p.kana = mv_kana(w, p.lines);
    MvPlan t = p;
    mv_deal(t, w, wide0);
    if (!mv_split(p, t, w, wide64, wide0, phrases, pitch))
        return t;
    mv_deal(p, *p.words, wide0);
    return p;
}

void Saver::mv_deal(MvPlan& p, const Words& w, const std::vector<int32_t>& wide64)
{
    const MvLook& look = *p.look;
    int m = (int)p.lines.size();
    int em = mv_px(tok::mvLyric, kOne), over = 2 * mv_dim(tok::mvRuleOver),
        step = std::max(1, em + fx_round(fx_mul(tok::mvVertTrack, fx_int(em))));
    int cap = (mv_fit(kPortraitH - 2 * px(tok::saverBottomMargin)) - over) / step;
    auto glyphs = [&](int k) {
        int c = 0;
        std::string_view t = w.line(k);
        for (const char *q = t.data(), *e = q + t.size(); q < e;) {
            uint32_t cp = utf8_next(q, e);
            c += !blank_cp(cp) && !mark_cp(cp);
        }
        return c;
    };
    std::vector<char> up((size_t)m, 0);
    for (int i = 0; i < m; i++)
        up[(size_t)i] = !p.lines[(size_t)i].blank && p.kana && vertical_text(w.line(p.lines[(size_t)i].main));
    mv_decks(p, up);
    auto letters = [&](int i) {
        int c = 0;
        for (int k = i, e = mv_tail(p.lines, i); k <= e; k++)
            c += glyphs(p.lines[(size_t)k].main);
        return c;
    };
    for (int i = 0; i < m;) {
        const MvLine& l = p.lines[(size_t)i];
        const MvLayout& ly = mv_layout(look, l.layout);
        if (l.blank || !ly.fill) {
            i = mv_tail(p.lines, i) + 1;
            continue;
        }
        std::vector<int> b{i};
        for (int k = mv_tail(p.lines, i) + 1, sum = letters(i);
             k < m && !p.lines[(size_t)mv_tail(p.lines, b.back())].gap && b.size() < (size_t)kMvSlotMax / 2;
             k = mv_tail(p.lines, k) + 1) {
            const MvLine& o = p.lines[(size_t)k];
            if (o.blank)
                continue;
            if (o.layout != l.layout || o.span != l.span || o.run != l.run || (sum += letters(k)) > ly.fill)
                break;
            b.push_back(k);
        }
        for (size_t x = 0; x < b.size(); x++) {
            MvLine& o = p.lines[(size_t)b[x]];
            o.part = (uint8_t)x;
            o.parts = (uint8_t)b.size();
        }
        i = mv_tail(p.lines, b.back()) + 1;
    }
    for (int i = 1; i < m; i++)
        if (MvLine& l = p.lines[(size_t)i]; l.piece) {
            const MvLine& o = p.lines[(size_t)i - 1];
            l.layout = o.layout;
            l.deck = o.deck;
            l.part = o.part;
            l.parts = o.parts;
        }
    for (MvLine& l : p.lines)
        if (!l.blank)
            l.kind = mv_kind(mv_layout(look, l.layout).form);
    for (int i = 0, prev = -1; i < m; i++) {
        MvLine& l = p.lines[(size_t)i];
        bool on = !l.blank && prev >= 0 && p.lines[(size_t)prev].layout == l.layout &&
                  (l.piece || (l.part > 0 && p.lines[(size_t)prev].part + 1 == l.part));
        l.part_first = on ? p.lines[(size_t)prev].part_first : i;
        prev = l.blank ? prev : i;
    }
    for (int i = m - 1, next = -1; i >= 0; i--) {
        MvLine& l = p.lines[(size_t)i];
        bool on = !l.blank && next >= 0 && p.lines[(size_t)next].part_first == l.part_first;
        l.part_last = on ? p.lines[(size_t)next].part_last : i;
        next = l.blank ? next : i;
    }
    std::vector<int64_t> paces;
    for (int i = 0; i < m && look.gap_read; i = mv_tail(p.lines, i) + 1) {
        int e = mv_tail(p.lines, i), count = 0;
        int64_t hold = 0;
        for (int k = i; k <= e; k++) {
            const MvLine& l = p.lines[(size_t)k];
            count += l.blank || p.lines[(size_t)e].gap ? 0 : mv_units(mv_norm(w.line(l.main)));
            hold += l.hold;
        }
        if (count > 0)
            paces.push_back(hold * 1000 / count);
    }
    int64_t pace = 0;
    if (!paces.empty()) {
        std::nth_element(paces.begin(), paces.begin() + (long)(paces.size() / 2), paces.end());
        pace = paces[paces.size() / 2];
    }
    for (int i = 0; i < m && look.gap_read; i++) {
        MvLine& l = p.lines[(size_t)i];
        if (!l.gap)
            continue;
        for (MvSpan& s : p.gaps)
            if (s.a == l.ms + l.sung) {
                int64_t top = s.b - l.ms - mv_out(p, i),
                        read = (mv_units(mv_norm(w.line(l.main))) * pace + 500) / 1000;
                l.sung = std::min(top, std::max(read, l.sung));
                l.sung = mv_gap_at(p, {l.ms + l.sung, s.b}) < 0 ? top : l.sung;
                s.a = l.ms + l.sung;
                break;
            }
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
    for (int i = 0; i + 1 < m && !look.engine; i++) {
        MvLine &x = p.lines[(size_t)i], &y = p.lines[(size_t)i + 1];
        if (x.blank || y.blank || x.pair >= 0 || x.gap || y.entry || x.kind != y.kind ||
            (x.kind != MvKind::Vert && x.kind != MvKind::Lead) || until(i + 1) - x.ms > most)
            continue;
        if (x.kind == MvKind::Vert && (!mv_sub(w, x).text.empty() || !mv_sub(w, y).text.empty() ||
                                       glyphs(x.main) > cap || glyphs(y.main) > cap))
            continue;
        x.pair = i + 1;
        y.pair = i;
    }
    int64_t row64 = 2 * (int64_t)mv_fit(kPortraitW - 2 * px(tok::saverBottomMargin)) * 64;
    auto wide = [&](int i) {
        const MvLine& l = p.lines[(size_t)i];
        if (l.kind == MvKind::Vert || l.kind == MvKind::Lead)
            return letters(i) > cap;
        if (l.whole64)
            return l.whole64 > row64;
        return l.main >= 0 && (size_t)l.main < wide64.size() && wide64[(size_t)l.main] > row64;
    };
    std::vector<int64_t> timed;
    for (size_t j = 0; j < p.sections.size(); j++)
        if (!p.role_cut[j])
            timed.push_back(p.sections[j]);
    bool own = false;
    auto opens = [&](int i) {
        const std::vector<int64_t>& v = own ? timed : p.sections;
        return i == p.first || std::binary_search(v.begin(), v.end(), p.lines[(size_t)i].ms);
    };
    const MvCam* cam = look.cam;
    auto row_of = [&](int i) -> const fd::MvCamRow* {
        uint8_t r = p.lines[(size_t)i].row;
        return !own && cam && r < cam->n_rows ? &cam->rows[r] : nullptr;
    };
    auto floor_of = [&](int i) {
        const fd::MvCamRow* r = row_of(i);
        return r ? (int64_t)r->least_ms : least;
    };
    auto cap_of = [&](int i) {
        const fd::MvCamRow* r = row_of(i);
        return r ? r->most_ms ? (int64_t)r->most_ms : INT64_MAX : most;
    };
    auto joins = [&](int i) {
        return !own && cam && cam->rows[cam->map[(int)p.lines[(size_t)i].role]].cut == MvCut::Join;
    };
    struct Run {
        int a, b, seg;
    };
    auto deal = [&] {
        std::vector<Run> runs;
        std::vector<int> heads;
        for (int i = next_of(-1), seg = -1; i < m;) {
            seg += opens(i);
            const fd::MvCamRow* r = row_of(i);
            MvCut c = r ? r->cut : MvCut::Pair;
            int e = mv_tail(p.lines, i), j = next_of(e), b = e;
            if (joins(i) && !runs.empty() && !opens(i)) {
                runs.back().b = e;
                i = j;
                continue;
            }
            if (c == MvCut::Block || c == MvCut::Span) {
                heads.assign(1, i);
                for (int k = j; k < m && !opens(k) && p.lines[(size_t)k].row == p.lines[(size_t)i].row &&
                                (c == MvCut::Span || k <= p.lines[(size_t)i].part_last);
                     k = next_of(mv_tail(p.lines, k))) {
                    heads.push_back(k);
                    b = mv_tail(p.lines, k);
                }
                int64_t a0 = p.lines[(size_t)i].ms, len = until(b) - a0, top = cap_of(i);
                size_t n = std::min(heads.size(), (size_t)std::max<int64_t>(1, (len + top - 1) / top)), from = 0;
                for (size_t q = 1; q <= n; q++) {
                    size_t to = heads.size();
                    if (q < n) {
                        int64_t want = a0 + len * (int64_t)q / (int64_t)n;
                        to = from + 1;
                        for (size_t k = from + 2; k + (n - q) <= heads.size(); k++)
                            if (std::abs(p.lines[(size_t)heads[k]].ms - want) <
                                std::abs(p.lines[(size_t)heads[to]].ms - want))
                                to = k;
                    }
                    runs.push_back({heads[from], mv_tail(p.lines, heads[to - 1]), seg});
                    from = to;
                }
                i = next_of(b);
                continue;
            }
            bool two =
                c == MvCut::Pair && !wide(i) && j < m && !opens(j) && p.lines[(size_t)j].pair < j && !wide(j);
            if (p.lines[(size_t)i].pair > i) {
                b = p.lines[(size_t)i].pair;
            } else if (two && until(mv_tail(p.lines, j)) - p.lines[(size_t)i].ms > cap_of(i)) {
                runs.push_back({i, e, seg});
                i = j;
                b = mv_tail(p.lines, j);
            } else if (two) {
                b = mv_tail(p.lines, j);
            }
            runs.push_back({i, b, seg});
            i = next_of(b);
        }
        auto span = [&](size_t a, size_t b) { return until(runs[b].b) - p.lines[(size_t)runs[a].a].ms; };
        std::vector<Run> merged;
        for (size_t q = 0; q < runs.size();) {
            size_t r = q;
            int64_t lo = floor_of(runs[q].a), hi = cap_of(runs[q].a);
            if (span(q, q) < lo) {
                while (r + 1 < runs.size() && runs[r + 1].seg == runs[q].seg && span(q, r + 1) <= hi && span(q, r) < lo)
                    r++;
                if (span(q, r) < lo)
                    r = q;
                if (r == q && !merged.empty() && merged.back().seg == runs[q].seg &&
                    until(runs[q].b) - p.lines[(size_t)merged.back().a].ms <= hi) {
                    merged.back().b = runs[q].b;
                    q++;
                    continue;
                }
            }
            merged.push_back({runs[q].a, runs[r].b, runs[q].seg});
            q = r + 1;
        }
        return merged;
    };
    for (const Run& r : deal()) {
        MvLine& l = p.lines[(size_t)r.a];
        l.shot = true;
        p.blocks.push_back({l.ms, r.a, l.kind, !opens(r.a), l.chorus});
    }
    own = mv_holds(look);
    if (own)
        for (const Run& r : deal())
            p.lines[(size_t)r.a].hard = !opens(r.a);
    std::vector<uint32_t> bytes;
    std::vector<int64_t> at;
    for (MvLine& l : p.lines) {
        if (l.blank)
            continue;
        std::string_view t = w.line(l.main);
        bytes.clear();
        for (const char *c = t.data(), *e = c + t.size(); c < e;) {
            uint32_t b = (uint32_t)(c - t.data()), cp = utf8_next(c, e);
            if (!blank_cp(cp) && !mark_cp(cp))
                bytes.push_back(b);
        }
        mv_stagger(mv_text(w, l.main), l, bytes, p.dense, at, p.median);
        const MvLayout& ly = mv_layout(look, l.layout);
        int64_t last = at.empty() ? 0 : *std::max_element(at.begin(), at.end());
        l.reveal = last + mv_entry_ms(ly, l.kind);
        size_t units = bytes.size();
        MvText sb = mv_sub(w, l);
        if (!sb.text.empty()) {
            bytes.clear();
            for (const char *c = sb.text.data(), *e = c + sb.text.size(); c < e;) {
                uint32_t b = (uint32_t)(c - sb.text.data()), cp = utf8_next(c, e);
                if (!blank_cp(cp) && !mark_cp(cp))
                    bytes.push_back(b);
            }
            mv_stagger(sb, l, bytes, p.dense, at, p.median);
            last = std::max(last, at.empty() ? 0 : *std::max_element(at.begin(), at.end()));
            units += bytes.size();
        }
        l.last = last;
        l.units = (int)units;
    }
    p.titles_end = p.end;
    for (int i = std::max(p.first, 0); p.first >= 0 && i < m; i++)
        if (!p.lines[(size_t)i].blank && p.lines[(size_t)i].role != MvRole::Intro) {
            p.titles_end = p.lines[(size_t)i].ms;
            break;
        }
    for (int i = p.last; i >= 0 && (p.lines[(size_t)i].blank || p.lines[(size_t)i].role == MvRole::Outro); i--)
        if (!p.lines[(size_t)i].blank)
            p.titles_at = p.lines[(size_t)i].ms;
    int64_t lead = mv_card_lift(p, p.page_open, -1);
    for (uint8_t i = 0; lead >= 0 && i < look.n_pages; i++)
        if (look.pages[i].under_card) {
            p.page_open = std::min(p.page_open, lead - look.pages[i].min.hold_ms - ms(tok::motion_mvFlashDown));
            break;
        }
    mv_cues(p);
    for (MvLine& l : p.lines) {
        const MvLayout& ly = mv_layout(look, l.layout);
        l.bare = !l.blank && std::any_of(p.cues.begin(), p.cues.end(), [&](const MvCue& c) {
            return look.events[c.ev].bare && c.from <= l.ms && l.ms < c.to;
        });
        if (l.bare && ly.bare >= 0)
            l.reveal += mv_entry_ms(mv_entry(look, ly, true), l.kind) - mv_entry_ms(ly, l.kind);
    }
}

bool Saver::mv_split(MvPlan& p, const MvPlan& t, const Words& w, std::vector<int32_t>& wide64,
                     const std::vector<int32_t>& wide0, const std::vector<std::vector<MvPhrase>>& phrases,
                     const std::vector<int>& pitch)
{
    const MvLook& look = *p.look;
    for (const MvLine& l : p.lines) {
        if (l.blank)
            continue;
        std::string_view s = w.line(l.main), u = mv_sub(w, l).text;
        if (mv_cjk(s) || mv_cjk(u) || mv_cjk(mv_role_text(w, l.ruby).text) || bidi_first_rtl(s) || bidi_first_rtl(u))
            return false;
    }
    std::vector<std::pair<size_t, MvTry>> due;
    size_t bytes = 0, most = 0, cuts = 1, timed = 0, held = 0;
    for (size_t i = 0; i < p.lines.size(); i++) {
        const MvLine &l = p.lines[i], &d = t.lines[i];
        if (l.blank || l.sub >= 0 || l.tr >= 0 || l.ruby >= 0 || (size_t)l.main >= phrases.size() ||
            phrases[(size_t)l.main].size() < 2 || (d.kind != MvKind::Small && d.kind != MvKind::Big))
            continue;
        const MvLayout& lay = mv_layout(look, d.layout);
        MvTry floor{mv_least(lay, true), kOne, !look.engine || d.kind == MvKind::Big || lay.lines > 1, true};
        MvHome f;
        int low = 0;
        if (mv_tall(look, d, w, wide64[(size_t)l.main], pitch, &low, &f, &floor, true))
            continue;
        size_t n = mv_text(w, l.main).n;
        due.push_back({i, floor});
        bytes += w.line(l.main).size();
        most = std::max(most, w.line(l.main).size());
        cuts += phrases[(size_t)l.main].size();
        timed += n;
        held = std::max(held, n);
    }
    if (due.empty())
        return false;
    auto x = std::make_shared<Words>(w);
    auto grow = [](auto& v, size_t n) {
        if (!v.empty())
            v.reserve(v.size() + n);
    };
    grow(x->text, bytes + most);
    grow(x->at, cuts);
    grow(x->ms, cuts);
    grow(x->end, cuts);
    grow(x->wat, cuts);
    grow(x->rat, cuts);
    grow(x->words, timed + held);
    std::vector<std::vector<MvLine>> made(p.lines.size());
    for (const std::pair<size_t, MvTry>& g : due) {
        size_t i = g.first;
        const MvTry& floor = g.second;
        const MvLine &l = p.lines[i], &d = t.lines[i];
        const std::vector<MvPhrase>& ph = phrases[(size_t)l.main];
        MvHome f;
        int low = 0;
        std::string_view s = w.line(l.main);
        MvText tw = mv_text(w, l.main);
        std::vector<int> before(ph.size(), 0);
        int all = 0;
        size_t q = 0;
        for (const char *c = s.data(), *e = c + s.size(); c < e;) {
            for (uint32_t b = (uint32_t)(c - s.data()); q < ph.size() && ph[q].b <= b; q++)
                before[q] = all;
            uint32_t cp = utf8_next(c, e);
            all += !blank_cp(cp) && !mark_cp(cp);
        }
        auto put = [&](size_t a, size_t b, int64_t from, int32_t hold) {
            uint32_t b0 = ph[a].b, b1 = ph[b].e;
            x->text.append(s.substr(b0, b1 - b0));
            x->at.push_back((uint32_t)x->text.size());
            x->ms.push_back(from);
            x->end.push_back(hold);
            for (size_t j = 0; j < tw.n; j++)
                if (tw.words[j].byte >= b0 && tw.words[j].byte < b1) {
                    LrcWord o = tw.words[j];
                    o.byte = o.byte - b0;
                    o.ms = (int32_t)std::max<int64_t>(0, o.ms - (from - l.ms));
                    o.end = (int32_t)std::max<int64_t>(0, o.end - (from - l.ms));
                    x->words.push_back(o);
                }
            if (!x->wat.empty())
                x->wat.push_back((uint32_t)x->words.size());
            if (!x->rat.empty())
                x->rat.push_back(x->rat.back());
            return x->lines() - 1;
        };
        auto fits = [&](size_t a, size_t b) {
            MvLine o = d;
            o.main = put(a, b, l.ms, -1);
            bool ok = mv_tall(look, o, *x, ph[b].x1 - ph[a].x0, pitch, &low, &f, &floor, true) > 0;
            x->at.pop_back();
            x->text.resize(x->at.back());
            x->ms.pop_back();
            x->end.pop_back();
            if (!x->wat.empty()) {
                x->wat.pop_back();
                x->words.resize(x->wat.back());
            }
            if (!x->rat.empty())
                x->rat.pop_back();
            return ok;
        };
        std::vector<std::pair<size_t, size_t>> runs;
        for (size_t a = 0; a < ph.size();) {
            size_t b = a, top = ph.size() - (a ? 1 : 2);
            while (b < top && (runs.size() + 1 >= UINT8_MAX || fits(a, b + 1)))
                b++;
            runs.push_back({a, b});
            a = b + 1;
        }
        int64_t prev = l.ms, stop = l.ms + std::max<int64_t>(1, l.sung);
        std::vector<int64_t> starts(runs.size(), l.ms);
        for (size_t r = 1; r < runs.size(); r++) {
            size_t a = runs[r].first, j = 0;
            while (j < tw.n && tw.words[j].byte < ph[a].b)
                j++;
            int64_t go = j < tw.n ? l.ms + tw.words[j].ms : l.ms + (stop - l.ms) * before[a] / std::max(1, all);
            starts[r] = prev = std::max(prev + 1, std::min(go, stop - 1));
        }
        for (size_t r = 0; r < runs.size(); r++) {
            auto [a, b] = runs[r];
            bool last = r + 1 == runs.size();
            MvLine o = l;
            o.ms = o.show = starts[r];
            o.hold = std::max<int64_t>(1, (last ? l.ms + l.hold : starts[r + 1]) - starts[r]);
            o.sung = last ? std::max<int64_t>(1, stop - starts[r]) : o.hold;
            o.gap = last && l.gap;
            o.piece = (uint8_t)r;
            o.whole64 = wide0[(size_t)l.main];
            if (r)
                o.cut = o.entry = o.half = false;
            int32_t w64 = ph[b].x1 - ph[a].x0;
            o.main = put(a, b, starts[r], (int32_t)o.hold);
            wide64.push_back(w64);
            made[i].push_back(o);
        }
    }
    auto many = [&](size_t i) { return std::max<size_t>(1, made[i].size()); };
    std::vector<int> base(p.lines.size(), 0);
    std::vector<MvLine> lines;
    for (size_t i = 0; i < p.lines.size(); i++) {
        base[i] = (int)lines.size();
        if (made[i].empty())
            lines.push_back(p.lines[i]);
        else
            lines.insert(lines.end(), made[i].begin(), made[i].end());
    }
    std::vector<int> twin(lines.size(), -1);
    for (size_t i = 0; i < p.lines.size(); i++)
        if (int o = p.twin[i]; o >= 0)
            twin[(size_t)base[i]] = base[(size_t)o];
    for (std::vector<int>& r : p.runs)
        for (int& i : r)
            i = base[(size_t)i];
    p.last = p.last >= 0 ? base[(size_t)p.last] + (int)many((size_t)p.last) - 1 : p.last;
    p.first = p.first >= 0 ? base[(size_t)p.first] : p.first;
    p.lines = std::move(lines);
    p.twin = std::move(twin);
    p.words = std::move(x);
    return true;
}

void Saver::mv_runs(const Words& w, MvPlan& p)
{
    std::vector<MvRoleLine> in;
    std::vector<int> at, of(p.lines.size(), -1);
    for (size_t i = 0; i < p.lines.size(); i++) {
        const MvLine& l = p.lines[i];
        if (l.blank)
            continue;
        MvRoleLine r;
        r.ms = l.ms;
        std::string norm = mv_norm(w.line(l.main));
        r.key = mv_chorus_key(mv_norm(norm, true));
        r.lglyphs = mv_units(norm);
        of[i] = (int)in.size();
        in.push_back(std::move(r));
        at.push_back((int)i);
    }
    std::vector<std::vector<int>> got = mv_roles(in, *p.look);
    const MvCam* cam = p.look->cam;
    uint8_t was = kMvNone;
    for (size_t x = 0; x < in.size(); x++) {
        MvLine& l = p.lines[(size_t)at[x]];
        uint8_t row = cam ? cam->map[(int)in[x].role] : kMvNone;
        if (cam && cam->rows[row].cut == MvCut::Join && x > 0)
            row = was;
        bool timed = x > 0 && in[x].sec != in[x - 1].sec;
        if (timed || (x > 0 && row != was)) {
            p.sections.push_back(l.ms);
            p.role_cut.push_back(!timed);
        }
        was = l.row = row;
        l.role = in[x].role;
        l.run = in[x].run;
        l.span = in[x].span;
        l.chorus = l.role == MvRole::Chorus || l.role == MvRole::Tail;
    }
    for (const std::vector<int>& r : got) {
        p.runs.emplace_back();
        for (int x : r) {
            p.lines[(size_t)at[(size_t)x]].index = (int)p.runs.back().size();
            p.runs.back().push_back(at[(size_t)x]);
        }
    }
    for (size_t r = 1; r < p.runs.size(); r++)
        for (int i : p.runs[r])
            for (size_t e = 0; e < r && p.twin[(size_t)i] < 0; e++)
                for (int j : p.runs[e])
                    if (p.twin[(size_t)i] < 0 && in[(size_t)of[(size_t)j]].key == in[(size_t)of[(size_t)i]].key)
                        p.twin[(size_t)i] = j;
}

namespace {

int mv_lead_run(const Saver::MvPlan& p)
{
    int last = -1;
    for (size_t r = 0; r < p.runs.size(); r++) {
        int j = p.runs[r][0] - 1;
        while (j >= 0 && p.lines[(size_t)j].blank)
            j--;
        if (j >= 0 && p.lines[(size_t)j].role != MvRole::Chorus && p.lines[(size_t)j].role != MvRole::Tail)
            last = (int)r;
    }
    return p.runs.size() > 1 ? last : -1;
}

int64_t mv_hold_to(const Saver::MvPlan& p, const MvEvent& ev, size_t r)
{
    int64_t at = p.lines[(size_t)p.runs[r][0]].ms;
    if (!ev.last_ms || (int)r != mv_lead_run(p))
        return at;
    for (size_t x = r; x < p.runs.size(); x++)
        for (int i : p.runs[x])
            if (p.lines[(size_t)i].part == 0 && p.lines[(size_t)i].ms >= at + ev.last_ms)
                return p.lines[(size_t)i].ms;
    return at;
}

}

void Saver::mv_decks(MvPlan& p, const std::vector<char>& up)
{
    const MvLook& k = *p.look;
    std::vector<int> inst(k.n_decks, INT32_MIN), laid(k.n_decks, 0);
    int last = (int)p.runs.size();
    std::vector<char> tailed(p.runs.size(), 0);
    for (size_t r = 0; r < p.runs.size(); r++)
        tailed[r] = !p.runs[r].empty() && p.lines[(size_t)p.runs[r].back()].role == MvRole::Tail;
    for (size_t i = 0; i < p.lines.size(); i++) {
        MvLine& l = p.lines[i];
        if (l.blank || l.piece)
            continue;
        bool v = up[i];
        l.layout = mv_role_layout(k, l.role, v);
        l.deck = kMvNone;
        bool sung = l.role == MvRole::Chorus || l.role == MvRole::Tail;
        int span = std::max(0, l.span), t = p.twin[i];
        int back = -1;
        if (sung && l.run > 0 && tailed[(size_t)l.run - 1])
            back = (int)p.runs[(size_t)l.run - 1].size() - 2 - l.index;
        const MvDeckSet *d = nullptr, *end = nullptr;
        int rank = 0;
        for (int x = 0; x < k.n_decks; x++) {
            const MvDeckSet& o = k.decks[x];
            if (o.role != l.role || !o.n)
                continue;
            if (o.end) {
                if (back >= 0 && back < o.end && (!o.last_run || l.run == last) && (!end || o.last_run))
                    end = &o;
                continue;
            }
            int r = 0;
            if (sung && o.last_run)
                r = l.run == last ? 3 : 0;
            else if (sung && o.run != kMvAny)
                r = o.run == l.run ? 2 : 0;
            else if (!sung && o.span != kMvAny)
                r = o.span == span ? 2 : 0;
            else if (!o.last_run && o.run == kMvAny && o.span == kMvAny)
                r = 1;
            if (r > rank) {
                rank = r;
                d = &o;
            }
        }
        if (end) {
            int at = std::min(end->end - 1 - back, end->n - 1);
            l.deck = (uint8_t)at;
            l.part = (uint8_t)at;
            l.parts = end->n;
            if (end->deck[v])
                l.layout = end->deck[v][at];
            if (t >= 0) {
                l.layout = p.lines[(size_t)t].layout;
                l.deck = p.lines[(size_t)t].deck;
                l.part = p.lines[(size_t)t].part;
                l.parts = p.lines[(size_t)t].parts;
            }
            continue;
        }
        if (d) {
            int di = (int)(d - k.decks), key = sung ? -1 - l.run : span, at = 0, n = d->n;
            if (inst[(size_t)di] != key) {
                inst[(size_t)di] = key;
                laid[(size_t)di] = 0;
            }
            int left = laid[(size_t)di]++, c = 1;
            if (d->step == MvStep::Line) {
                at = left;
                left = 0;
            } else {
                for (c = std::max(1, d->lines ? (int)d->lines[0] : 1); left >= c && (d->cycle || at < n - 1);
                     c = std::max(1, d->lines ? (int)d->lines[at % n] : 1)) {
                    left -= c;
                    at++;
                }
            }
            at = d->cycle ? at % n : std::min(at, n - 1);
            l.deck = (uint8_t)at;
            l.part = (uint8_t)std::min(left, c - 1);
            l.parts = (uint8_t)c;
            if (d->deck[v])
                l.layout = d->deck[v][at];
        }
        if (t >= 0 && !(sung && rank >= 2)) {
            l.layout = p.lines[(size_t)t].layout;
            l.deck = p.lines[(size_t)t].deck;
            l.part = p.lines[(size_t)t].part;
            l.parts = p.lines[(size_t)t].parts;
        }
    }
    for (uint16_t e = 0; e < k.n_events; e++) {
        const MvEvent& ev = k.events[e];
        int r = ev.held != kMvNone ? mv_lead_run(p) : -1;
        int64_t to = r >= 0 ? mv_hold_to(p, ev, (size_t)r) : 0;
        for (size_t x = r >= 0 ? (size_t)r : p.runs.size(); x < p.runs.size(); x++)
            for (int i : p.runs[x])
                if (p.lines[(size_t)i].ms < to)
                    p.lines[(size_t)i].layout = ev.held;
    }
}

void Saver::mv_cues(MvPlan& p)
{
    const MvLook& k = *p.look;
    p.cues.clear();
    for (uint16_t e = 0; e < k.n_events; e++) {
        const MvEvent& ev = k.events[e];
        auto add = [&](int64_t t, int line, int run) {
            if (ev.run && ev.run != run)
                return;
            MvCue c;
            c.ev = e;
            c.from = t + ev.offset_ms;
            c.to = ev.dur_ms > 0 ? c.from + ev.dur_ms : p.end;
            c.line = line;
            c.run = run;
            for (int x = line - 1; ev.after_ms && x >= 0; x--)
                if (!p.lines[(size_t)x].blank) {
                    c.from = std::max(c.from, p.lines[(size_t)x].ms + p.lines[(size_t)x].reveal + ev.after_ms);
                    break;
                }
            if (c.to - c.from >= std::max<int64_t>(1, ev.min_ms))
                p.cues.push_back(c);
        };
        auto group = [](MvRole r) {
            return r == MvRole::Tail ? MvRole::Chorus : r == MvRole::PreEnd ? MvRole::Pre : r;
        };
        auto shown_end = [&](size_t i) {
            i = (size_t)mv_tail(p.lines, (int)i);
            int64_t to = mv_off_at(p, (int)i) + mv_out(p, (int)i);
            for (size_t n = i + 1; n < p.lines.size(); n++)
                if (!p.lines[n].blank) {
                    to = std::min(to, p.lines[n].ms);
                    break;
                }
            return to + ev.tail_ms;
        };
        bool card = ev.shown && ev.dur_ms > 0;
        auto opens = [&](size_t i) {
            return std::any_of(p.runs.begin(), p.runs.end(), [i](const std::vector<int>& r) { return r[0] == (int)i; });
        };
        auto hold = [&](size_t i, int64_t end) {
            MvCue& c = p.cues.back();
            c.to = std::max(c.to, end);
            for (const std::vector<int>& r : p.runs)
                if (r[0] > (int)i)
                    c.to = std::min(c.to, p.lines[(size_t)r[0]].ms);
            if (MvLine& t = p.lines[(size_t)mv_tail(p.lines, (int)i)]; c.to >= end)
                t.carded = std::max(t.carded, end);
        };
        switch (ev.at) {
        case MvMark::TrackStart:
            add(0, -1, 0);
            if (ev.dur_ms < 0 && !p.cues.empty() && p.cues.back().ev == e) {
                p.cues.back().to = p.end;
                for (const MvLine& l : p.lines)
                    if (!l.blank && (ev.role == MvRole::Count || group(l.role) == group(ev.role))) {
                        p.cues.back().to = l.ms + ev.tail_ms;
                        break;
                    }
                if (p.cues.back().to <= p.cues.back().from)
                    p.cues.pop_back();
            }
            break;
        case MvMark::TrackEnd:
            add(p.end, -1, 0);
            break;
        case MvMark::Entry:
            for (size_t r = 0; r < p.runs.size(); r++) {
                int i = p.runs[r][0], j = i - 1;
                while (ev.lead && j >= 0 && p.lines[(size_t)j].blank)
                    j--;
                if (ev.lead && (j < 0 || group(p.lines[(size_t)j].role) == MvRole::Chorus))
                    continue;
                if (ev.pre_span && p.lines[(size_t)j].gap)
                    continue;
                int from = ev.lead ? p.lines[(size_t)j].part_first : i;
                if (ev.pre_span && group(p.lines[(size_t)j].role) == MvRole::Pre)
                    for (int x = j; x >= 0; x--)
                        if (!p.lines[(size_t)x].blank) {
                            if (group(p.lines[(size_t)x].role) != MvRole::Pre)
                                break;
                            from = x;
                        }
                size_t before = p.cues.size();
                add(p.lines[(size_t)from].ms, i, (int)r + 1);
                if (ev.lead && ev.dur_ms < 0 && p.cues.size() > before)
                    p.cues.back().to = mv_hold_to(p, ev, r) + ev.tail_ms;
            }
            break;
        case MvMark::LineStart:
            for (size_t i = 0; i < p.lines.size(); i++) {
                const MvLine& l = p.lines[i];
                if (l.blank || l.piece || (ev.role != MvRole::Count && l.role != ev.role && group(l.role) != ev.role) ||
                    (ev.layout != kMvNone && l.layout != ev.layout))
                    continue;
                MvCue* last = nullptr;
                for (size_t q = p.cues.size(); ev.dur_ms < 0 && !ev.each && q-- > 0 && !last;)
                    if (p.cues[q].ev == e)
                        last = &p.cues[q];
                const MvLine& t = p.lines[(size_t)mv_tail(p.lines, (int)i)];
                int64_t to = ev.shown ? shown_end(i) : t.ms + (ev.sung ? t.sung : t.hold) + ev.tail_ms;
                if (last && l.ms + ev.offset_ms - last->to < mv_gap_ms(k)) {
                    last->to = to;
                    continue;
                }
                if (card && opens(i))
                    continue;
                size_t before = p.cues.size();
                add(l.ms, (int)i, l.run);
                if (ev.dur_ms < 0 && p.cues.size() > before)
                    p.cues.back().to = to;
                if (card && p.cues.size() > before)
                    hold(i, to);
            }
            break;
        case MvMark::Change:
            for (size_t i = 0, prev = SIZE_MAX; i < p.lines.size(); i++) {
                const MvLine& l = p.lines[i];
                if (l.blank)
                    continue;
                if (prev != SIZE_MAX && group(p.lines[prev].role) != group(l.role) &&
                    (ev.role == MvRole::Count || group(p.lines[prev].role) == group(ev.role)) && !(card && opens(i))) {
                    size_t before = p.cues.size();
                    add(l.ms, (int)i, l.run);
                    if (card && p.cues.size() > before)
                        hold(i, shown_end(i));
                    if (ev.dur_ms < 0 && ev.role != MvRole::Count && p.cues.size() > before) {
                        p.cues.back().to = -1;
                        for (size_t x = i + 1; x < p.lines.size() && p.cues.back().to < 0; x++)
                            if (!p.lines[x].blank && group(p.lines[x].role) == group(ev.role))
                                p.cues.back().to = p.lines[x].ms + ev.tail_ms;
                        if (p.cues.back().to <= p.cues.back().from)
                            p.cues.pop_back();
                    }
                }
                prev = i;
            }
            break;
        case MvMark::GapStart:
        case MvMark::GapEnd:
            for (size_t i = 0; i < p.lines.size(); i++) {
                const MvLine& l = p.lines[i];
                if (l.blank || !l.gap || (ev.role != MvRole::Count && l.role != ev.role && group(l.role) != ev.role))
                    continue;
                int64_t next = p.end;
                for (size_t x = i + 1; x < p.lines.size() && next == p.end; x++)
                    next = p.lines[x].blank ? next : p.lines[x].ms;
                if (ev.at == MvMark::GapStart)
                    add(l.ms + l.sung, (int)i, l.run);
                else if (next < p.end)
                    add(next, (int)i, l.run);
            }
            break;
        case MvMark::Page:
            break;
        }
    }
    for (MvCue& c : p.cues) {
        c.fade = c.to;
        if (c.to == p.end)
            c.to = kNever;
    }
    for (const MvCue& c : p.cues)
        if (k.events[c.ev].still)
            for (MvLine& l : p.lines)
                if (l.chorus && l.show >= c.from && l.show < c.fade)
                    l.still_to = std::max(l.still_to, c.fade);
    std::stable_sort(p.cues.begin(), p.cues.end(), [](const MvCue& a, const MvCue& b) { return a.from < b.from; });
    p.ev_at.assign((size_t)k.n_events + 1, 0);
    for (const MvCue& c : p.cues)
        p.ev_at[(size_t)c.ev + 1]++;
    for (size_t e = 0; e < k.n_events; e++)
        p.ev_at[e + 1] += p.ev_at[e];
    std::vector<uint32_t> at(p.ev_at.begin(), p.ev_at.end() - 1);
    p.ev_cue.resize(p.cues.size());
    for (size_t i = 0; i < p.cues.size(); i++)
        p.ev_cue[at[p.cues[i].ev]++] = (uint32_t)i;
    p.ev_to.resize(p.ev_cue.size());
    for (size_t e = 0; e < k.n_events; e++)
        for (uint32_t x = p.ev_at[e]; x < p.ev_at[e + 1]; x++)
            p.ev_to[x] = x > p.ev_at[e] ? std::max(p.ev_to[x - 1], p.cues[p.ev_cue[x]].to) : p.cues[p.ev_cue[x]].to;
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
static_assert(board::kMvGroundMax >= kPortraitH &&
                  board::kMvGroundMax <= (int)((int64_t)kPortraitH * tok::mvZoom * tok::mvReframe >> 32),
              "the mv ground side lies between the screen height and the face zoom's");

static int64_t mv_cut_lead(const MvLook& k, bool entry)
{
    const int64_t cut = ms(tok::motion_mvCut);
    if (k.cut_at_line)
        return 0;
    return entry ? ms(tok::motion_mvFlashHold) : std::max<int64_t>(1, cut / 3) + (cut - cut / 2);
}

std::pair<int64_t, bool> Saver::mv_shot_at(const MvPlan& p, const MvSpan& s)
{
    auto it = std::lower_bound(p.lines.begin(), p.lines.end(), s.b,
                               [](const MvLine& l, int64_t x) { return l.ms < x; });
    bool entry = it != p.lines.end() && it->ms == s.b && it->entry;
    return std::make_pair(s.b - mv_cut_lead(*p.look, entry), entry);
}

int64_t Saver::mv_gap_at(const MvPlan& p, const MvSpan& s)
{
    if (!p.look->gap_read) {
        int64_t at = s.a + ms(tok::motion_mvFlashUp);
        return at + ms(tok::motion_mvCut) <= (s.b >= p.end ? s.b : mv_shot_at(p, s).first) ? at : -1;
    }
    return s.b >= p.end || mv_shot_at(p, s).first - s.a >= ms(tok::motion_mvShotMin) ? s.a : -1;
}

std::vector<Saver::MvTake> Saver::mv_shots(const MvPlan& p, const MvWalk& w, int64_t card_open,
                                           std::vector<int8_t>& pins)
{
    pins.resize(p.lines.size(), -1);
    const double g = mv_h(), sw = kPortraitW, sh = kPortraitH, step = tok::mvZoom / 65536.0,
                 tight = step * tok::mvReframe / 65536.0, least = std::max(sw, sh) / g,
                 apart = tok::mvShotApart / 65536.0, overlap = tok::mvShotOverlap / 65536.0, lo = sw / (2 * least);
    const int64_t up = ms(tok::motion_mvFlashUp), hold = mv_cut_lead(*p.look, true),
                  swap = mv_cut_lead(*p.look, false), open = ms(tok::motion_mvOpen),
                  lineless = std::max<int64_t>(1, ms(tok::motion_mvLineless)),
                  piece = std::max<int64_t>(1, ms(tok::motion_mvGapShot));
    auto line_of = [&](int64_t a) {
        for (const MvLine& l : p.lines)
            if (!l.blank && l.ms >= a)
                return &l;
        return (const MvLine*)nullptr;
    };
    std::vector<MvTake> shots;
    if (p.look->cam && p.look->cam->track) {
        MvTake t{0, std::max<int64_t>(1, p.end), MvScene::White, false, 0, 0, 0, g / 2, g / 2, 0};
        t.go.z = least;
        t.go.px = t.go.py = g / 2;
        t.ax = sw / 2;
        t.ay = sh / 2;
        t.anchored = true;
        shots.push_back(t);
        return shots;
    }
    const MvLine* lead = p.first >= 0 ? &p.lines[(size_t)p.first] : nullptr;
    bool card = lead && lead->ms >= up + hold;
    int64_t go = !card ? 0 : lead->entry ? lead->ms - hold : lead->ms > open ? lead->ms - swap : lead->ms;
    int64_t fall = card ? std::min(std::max(card_open, w.landed < 0 ? go : w.landed), go) : 0;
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
                auto [at, entry] = mv_shot_at(p, s);
                a = at;
                k = entry ? (l && l->half ? MvScene::Half : MvScene::Entry) : MvScene::White;
            } else if (int64_t start = mv_gap_at(p, s); a < s.a && s.a < b && start >= 0) {
                gap_at = start;
                outro = s.b >= p.end;
            }
        }
        if (!shots.empty()) {
            a = std::max(a, shots.back().at + 1);
            shots.back().end = std::min(shots.back().end, a);
        }
        shots.push_back({a, gap_at >= 0 ? gap_at : b, k, chorus, 0, 0, 0, g / 2, g / 2, (int)j});
        shots.back().row = l ? l->row : kMvNone;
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
        int64_t next = b + 1 < p.blocks.size() && p.blocks[b + 1].hard ? p.blocks[b + 1].ms - swap : t.end;
        bool holds = t.kind == MvScene::Entry || t.kind == MvScene::Half || t.kind == MvScene::Face;
        if (!p.look->cam && t.chorus && holds && next < t.end && next - t.at <= ms(tok::motion_mvShotMax))
            continue;
        shots[k].end = at;
        t.at = at;
        t.kind = t.chorus ? MvScene::Face : MvScene::White;
        t.block = (int)b;
        shots.insert(shots.begin() + (ptrdiff_t)++k, t);
    }
    const MvCam* cam = p.look->cam;
    auto lined = [&](const MvTake& t) {
        return cam && t.row < cam->n_rows && cam->rows[t.row].n_cycles &&
               (t.kind == MvScene::White || t.kind == MvScene::Entry || t.kind == MvScene::Half ||
                t.kind == MvScene::Face);
    };
    for (size_t i = 0; i < shots.size(); i++) {
        int64_t most = lined(shots[i]) ? cam->rows[shots[i].row].reframe_ms : 0, a = shots[i].at,
                len = shots[i].end - a, n = most > 0 ? (len + most - 1) / most : 1;
        if (n <= 1)
            continue;
        shots[i].end = a + len / n;
        for (int64_t k = n - 1; k >= 1; k--) {
            MvTake t = shots[i];
            t.at = a + len * k / n;
            t.end = a + len * (k + 1) / n;
            t.kind = MvScene::White;
            t.block = -1;
            shots.insert(shots.begin() + (ptrdiff_t)i + 1, t);
        }
        i += (size_t)(n - 1);
    }
    std::vector<int> inst(cam ? cam->n_rows : 0, 0);
    uint8_t on_row = kMvNone;
    size_t turn = 0;
    auto raw = [&](MvTake& t) {
        const fd::MvCamMove& v = cam->rows[t.row].moves[t.mv];
        MvGo& m = t.go;
        m = MvGo{};
        if (v.face)
            return;
        m.z = v.base == MvBase::Tight ? tight : v.base == MvBase::Fill ? least : step;
        m.from = v.from > 0 ? v.from / 65536.0 : 1;
        m.tau = v.tau_ms;
        m.rate = std::log1p(v.zoom / 65536.0 / 100) / 1000;
        m.vx = -v.x / 65536.0 / 100 * sw / 1000;
        m.vy = -v.y / 65536.0 / 100 * sh / 1000;
        m.tx = -v.tilt_x / 65536.0 / 100 * sw;
        m.ty = -v.tilt_y / 65536.0 / 100 * sh;
        m.ttau = v.tilt_ms;
        m.roll = -v.roll / 65536.0;
        m.lean = -v.lean / 65536.0;
        m.ltau = v.lean_ms;
        m.main = v.lean_main;
        m.out = v.out_ms;
        m.oz = v.out_zoom > 0 ? v.out_zoom / 65536.0 : 1;
        m.oy = -v.out_y / 65536.0 / 100 * sh;
    };
    auto take_move = [&](MvTake& t) {
        const fd::MvCamRow& r = cam->rows[t.row];
        size_t c = (size_t)std::min(inst[t.row] - 1, r.n_cycles - 1), first = 0, n = r.cycle[c];
        for (size_t x = 0; x < c; x++)
            first += r.cycle[x];
        for (size_t k = 0; k < n; k++, turn++) {
            t.mv = (uint8_t)(first + turn % n);
            if (turn < n || !r.moves[t.mv].once)
                break;
        }
        turn++;
        const fd::MvCamMove& v = r.moves[t.mv];
        t.step = v.step / 65536.0;
        raw(t);
        if (v.face)
            t.kind = t.kind == MvScene::White ? MvScene::Face : t.kind;
        else
            t.kind = t.kind == MvScene::Face ? MvScene::White : t.kind;
    };
    for (size_t i = 0; i < shots.size(); i++) {
        if (!lined(shots[i])) {
            on_row = kMvNone;
            continue;
        }
        if (shots[i].row != on_row || shots[i].kind == MvScene::Entry) {
            on_row = shots[i].row;
            inst[on_row]++;
            turn = 0;
        }
        take_move(shots[i]);
        const fd::MvCamRow& r = cam->rows[on_row];
        int64_t shortest = r.least_ms ? r.least_ms : std::max<int64_t>(swap, kMvPathMs), from = shots[i].at,
                stop = shots[i].end;
        size_t cur = i;
        for (size_t j = 0; j < p.lines.size(); j++) {
            const MvLine& l = p.lines[j];
            if (l.blank || l.piece || l.ms < from || l.ms >= stop)
                continue;
            const fd::MvCamMove& mv = r.moves[shots[cur].mv];
            if (!mv.cuts || (mv.part != kMvAny && l.part != mv.part))
                continue;
            int tail = mv_tail(p.lines, (int)j);
            int64_t end = mv_off_at(p, tail);
            for (size_t x = (size_t)tail + 1; x < p.lines.size(); x++)
                if (!p.lines[x].blank) {
                    end = std::min(end, p.lines[x].ms);
                    break;
                }
            double len = (double)std::max<int64_t>(1, end - l.ms), share = mv.at / 65536.0;
            int64_t first = l.ms + std::llround(share * len) + mv.at_ms,
                    apart = mv.every_ms ? mv.every_ms : std::llround((1 - share) * len / mv.cuts);
            for (int k = 0; k < mv.cuts; k++) {
                int64_t c = first + apart * k;
                MvTake& t = shots[cur];
                if (c >= end || c - t.at < shortest || t.end - c < shortest || (c <= l.ms && l.ms - t.at <= swap))
                    continue;
                MvTake o = t;
                t.end = c;
                o.at = c;
                o.kind = MvScene::White;
                o.block = -1;
                if (mv.cut_step > 0)
                    o.step = mv.cut_step / 65536.0;
                else
                    take_move(o);
                shots.insert(shots.begin() + (ptrdiff_t)++cur, o);
            }
        }
        i = cur;
    }
    if (!shots.empty() && shots[0].kind == MvScene::Intro) {
        int64_t a = shots[0].at, len = shots[0].end - a, n = std::max<int64_t>(1, len / lineless);
        shots[0].end = a + len / n;
        for (int64_t k = n - 1; k >= 1; k--)
            shots.insert(shots.begin() + 1, {a + len * k / n, a + len * (k + 1) / n, MvScene::White, false, 2, 0, 0,
                                             g / 2, g / 2});
    }
    double tau = std::max(1.0, (double)ms(tok::motion_mvPanRamp)),
           lift = p.look->engine ? 0 : tok::mvPanRamp / 65536.0 * tau * 2 * (1 - std::exp(-(double)piece / tau)),
           drift = sw * tok::mvHoldPan / 65536.0 / 1000 / least * (piece + lift);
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
    int last_face = -1, last_close = -1, half_end = -1;
    MvTake closed;
    auto close_of = [&]() -> const MvTake* {
        return last_close >= 0 ? &shots[(size_t)last_close] : last_close == -2 ? &closed : nullptr;
    };
    bool last_third = true;
    std::vector<int> verse_of(p.sections.size(), 0);
    for (size_t j = 0, n = 0; j < p.sections.size(); j++) {
        bool own = j == 0 || !p.role_cut[j];
        verse_of[j] = own ? (int)n : verse_of[j - 1];
        n += own && (j >= p.chorus.size() || !p.chorus[j]);
    }
    std::vector<MvTake> one(1);
    auto pose_at = [&](const MvTake& t, int64_t at) {
        one[0] = t;
        return mv_pose(p, one, at);
    };
    auto fit = [&](MvTake& s) {
        MvGo& m = s.go;
        double d = (double)std::max<int64_t>(1, s.end - s.at), fin = std::max(1.0, d - kMvPathMs),
               run = std::max(1.0, fin - (m.tau > 0 ? std::min(fin, 4 * m.tau) : 0)),
               deg = std::abs(m.roll) + std::abs(m.lean), cover = mv_cover(deg);
        if (m.tau > 0)
            m.from = std::clamp(m.z * m.from, cover, tight) / m.z;
        if (m.out > 0)
            m.oz = std::clamp(m.z * m.oz, cover, tight) / m.z;
        double a = std::max(cover, cover / m.oz), b = std::min(tight, tight / m.oz),
               pre = m.z * std::exp(m.rate * run);
        if (pre > b)
            m.rate = std::log(std::max(b, m.z) / m.z) / run;
        else if (pre < a)
            m.rate = std::log(std::min(a, m.z) / m.z) / run;
        pre = m.z * std::exp(m.rate * run);
        double z = std::max(cover, std::min({m.z, m.z * m.from, pre, pre * m.oz})), none = 0;
        if (!s.anchored)
            mv_aim(s, m.z, m.px, m.py);
        auto axis = [&](double& at, double half, double& v, double& tilt, double& out) {
            if (half * 2 >= g) {
                at = g / 2;
                v = tilt = out = 0;
                return;
            }
            at = std::clamp(at, half, g - half);
            double up = 0, down = 0;
            for (double q : {v * fin, tilt, out})
                (q > 0 ? up : down) += std::abs(q) / m.z;
            double minus = at - half, plus = g - half - at;
            double over = std::max(up - plus, down - minus);
            if (over > 0 && std::max(down - plus, up - minus) < over) {
                v = -v;
                tilt = -tilt;
                out = -out;
                std::swap(up, down);
            }
            double k = std::min({1.0, up > 0 ? plus / up : 1.0, down > 0 ? minus / down : 1.0});
            v *= k;
            tilt *= k;
            out *= k;
        };
        axis(m.px, sw / (2 * z), m.vx, m.tx, none);
        axis(m.py, sh / (2 * z), m.vy, m.ty, m.oy);
        s.ax = sw / 2;
        s.ay = sh / 2;
        s.anchored = true;
        const double times[] = {0, 458, 1000, 2000, 3500, 5000, (double)ms(tok::motion_mvReframeEnd), d};
        for (int round = 0; deg > 0 && round < 8; round++) {
            double dx = 0, dy = 0;
            for (double u : times) {
                if (u > d)
                    continue;
                MvPose ps = pose_at(s, s.at + (int64_t)u);
                for (double qx : {0.0, sw})
                    for (double qy : {0.0, sh}) {
                        double x = 0, y = 0;
                        mv_unview(ps, qx, qy, x, y);
                        dx = x < 0 ? std::min(dx, x) : x > g ? std::max(dx, x - g) : dx;
                        dy = y < 0 ? std::min(dy, y) : y > g ? std::max(dy, y - g) : dy;
                    }
            }
            if (std::abs(dx) < 0.5 && std::abs(dy) < 0.5)
                break;
            m.px -= dx;
            m.py -= dy;
        }
    };
    auto refit = [&](MvTake& t) {
        if (t.go.z <= 0)
            return;
        raw(t);
        t.anchored = false;
        fit(t);
    };
    for (MvTake& t : shots)
        refit(t);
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
    auto reach_at = [&](double x, double y) {
        for (size_t n = 0; n < w.subjects.size() && n < w.reach.size(); n++)
            if (w.subjects[n].first == x && w.subjects[n].second == y)
                return w.reach[n];
        return 2 * g / kMvGrid;
    };
    auto whole = [&](const MvTake& s, std::pair<double, double> q, double r) {
        MvPose ps = pose_at(s, s.end - 1);
        double c = mv_face_keep(r, ps.scale / 65536.0);
        for (double ux : {std::max(0.0, q.first - c), std::min(g, q.first + c)})
            for (double uy : {std::max(0.0, q.second - c), std::min(g, q.second + c)}) {
                double x = 0, y = 0;
                mv_toview(ps, ux, uy, x, y);
                if (x < -1e-2 || x > sw + 1e-2 || y < -1e-2 || y > sh + 1e-2)
                    return false;
            }
        return true;
    };
    auto ends_on = [&](const MvTake& s) {
        double x = 0, y = 0, near = 1e18;
        mv_unview(pose_at(s, s.end - 1), sw / 2, sh * (tok::mvSmallY / 65536.0) / 2, x, y);
        int e = -1;
        for (size_t n : face_q) {
            double ux = pool[n].first, uy = pool[n].second,
                   d = s.kind == MvScene::Face && ux == s.tx && uy == s.ty ? -1 : std::hypot(ux - x, uy - y);
            if (d < near && whole(s, pool[n], reach_at(ux, uy))) {
                near = d;
                e = (int)n;
            }
        }
        return e;
    };
    auto pin = [&](const MvTake& b, double& px, double& py) {
        int e = b.kind == MvScene::Face ? ends_on(b) : -1;
        px = e >= 0 ? pool[(size_t)e].first : b.sx;
        py = e >= 0 ? pool[(size_t)e].second : b.sy;
        return b.kind != MvScene::Face || e >= 0;
    };
    auto dress = [&](size_t i, size_t k) {
        MvTake t = shots[i];
        t.sx = pool[k].first;
        t.sy = pool[k].second;
        t.sr = reach_at(t.sx, t.sy);
        if (t.move == 2)
            t.dir = tilts % 2 ? 1 : -1;
        else if (!t.chorus) {
            t.move = 1;
            t.steady = p.look->engine;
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
            const MvTake* a = close_of();
            bool again = a && a->sx == t.sx && a->sy == t.sy;
            if (a && !again) {
                t.tx = a->sx;
                t.ty = a->sy;
            }
            double len = (double)std::max<int64_t>(1, t.end - t.at);
            auto fits = [&](double x, double y) {
                return x != t.sx && !(again && x == a->tx && y == a->ty) &&
                       mv_face_frames(std::abs(x - t.sx), std::abs(y - t.sy), t.sr, reach_at(x, y), len);
            };
            if (!fits(t.tx, t.ty)) {
                double near = 1e18;
                for (const auto& [x, y] : w.subjects)
                    if (double d = std::hypot(x - t.sx, y - t.sy); d < near && fits(x, y)) {
                        near = d;
                        t.tx = x;
                        t.ty = y;
                    }
                t.drift = near > 1e17;
            }
            t.tr = reach_at(t.tx, t.ty);
            if (!t.drift && i > 0) {
                const MvTake& b = shots[i - 1];
                Box prev = box(pose_at(b, b.end - 1));
                if (b.kind == MvScene::Gap || b.kind == MvScene::Outro)
                    prev.z = least;
                t.drift = apart_of(box(pose_at(t, t.at)), prev) < apart - 1e-9;
            }
            if (t.drift) {
                t.dir = t.sec >= 0 && verse_of[(size_t)t.sec] % 2 ? -1 : 1;
                if (again && (a->tx > t.sx) == (t.dir > 0))
                    t.dir = -t.dir;
            }
        }
        refit(t);
        return t;
    };
    std::vector<int64_t> used(pool.size(), -1);
    int64_t clock = 0;
    auto same = [](const MvPose& a, const MvPose& b) {
        return a.scale == b.scale && a.sx == b.sx && a.sy == b.sy && a.ax == b.ax && a.ay == b.ay && a.roll == b.roll;
    };
    auto onto = [&](const MvTake& b, MvTake h, double px, double py) {
        double hx = sw / (2 * step), hy = sh / (2 * step), cx = hx * 2 >= g ? g / 2 : std::clamp(h.sx, hx, g - hx),
               cy = hy * 2 >= g ? g / 2 : std::clamp(h.sy, hy, g - hy);
        h.tx = h.sx;
        h.ty = h.sy;
        h.sx = std::clamp(px, cx - hx, cx + hx);
        h.sy = std::clamp(py, cy - hy, cy + hy);
        h.ax = sw / 2 + step * (h.sx - cx);
        h.ay = sh / 2 + step * (h.sy - cy);
        if (b.kind == MvScene::Face)
            mv_toview(pose_at(b, b.end - 1), h.sx, h.sy, h.ax, h.ay);
        h.to = true;
        return h;
    };
    auto pivot = [&](const MvTake& b, const MvTake& h) {
        double px = 0, py = 0;
        return pin(b, px, py) ? onto(b, h, px, py) : h;
    };
    auto pivots = [&](size_t i) {
        return i > 0 && shots[i].kind == MvScene::Half && walks(shots[i]) &&
               (shots[i - 1].kind == MvScene::Face || shots[i - 1].kind == MvScene::White);
    };
    auto alive = [&](const MvTake& t, size_t j, bool carried) {
        const MvLine& l = p.lines[j];
        return !l.blank && l.ms < t.end &&
               (carried ? mv_off_at(p, (int)j) + mv_out(p, (int)j) > t.at : l.ms >= t.at);
    };
    auto onward = [&](size_t i) {
        MvScene next = i + 1 < shots.size() ? shots[i + 1].kind : MvScene::Intro;
        return next == MvScene::Entry || next == MvScene::Half || next == MvScene::Gap || next == MvScene::Outro;
    };
    auto span_of = [&](const MvTake& t, size_t i, size_t j) {
        MvScene next = i + 1 < shots.size() ? shots[i + 1].kind : MvScene::Intro;
        int64_t off = mv_off_at(p, (int)j), e = off + mv_out(p, (int)j), a = std::max(p.lines[j].ms, t.at);
        if (p.look->gap_read && (next == MvScene::Gap || next == MvScene::Outro) && shots[i + 1].at == off)
            e = std::max(off, p.lines[j].carded);
        else if (!onward(i))
            e = std::min(e, t.end);
        return std::pair<int64_t, int64_t>{a, std::max(a + 1, e) - 1};
    };
    struct Seen {
        int64_t from = 0, to = 0;
        Rect face, cell;
    };
    auto marks = [&](const MvTake& t, size_t i, bool carried, std::vector<Seen>* seen, std::vector<char>* cropped) {
        bool on = onward(i);
        double cell = sw / kMvBands, band = sh / kMvBands;
        std::vector<char> busy((size_t)(kMvBands * kMvBands), 0);
        std::vector<int64_t> at;
        int64_t stop = t.end;
        for (size_t j = 0; j < p.lines.size(); j++)
            if (alive(t, j, carried)) {
                auto [a0, a1] = span_of(t, i, j);
                stop = std::max(stop, a1 + 1);
                at.push_back(a0);
                at.push_back(a1);
            }
        for (int64_t a = t.at; a < stop; a += kMvPathMs)
            at.push_back(a);
        if (seen)
            at.push_back(t.end - 1);
        std::sort(at.begin(), at.end());
        bool turns = on && pivots(i + 1);
        MvTake then = !on ? t : turns ? pivot(t, shots[i + 1]) : shots[i + 1];
        MvPose was{};
        if (seen && cropped)
            cropped->assign((size_t)std::max(0, w.found), 0);
        size_t mark0 = 0;
        for (size_t n = 0; n < at.size(); n++) {
            MvPose ps = at[n] < t.end ? pose_at(t, at[n]) : pose_at(then, at[n]);
            if (n > 0 && same(ps, was)) {
                for (size_t k = mark0; seen && k < seen->size(); k++)
                    (*seen)[k].to = at[n];
                continue;
            }
            was = ps;
            mark0 = seen ? seen->size() : 0;
            bool own = at[n] < t.end;
            Rect pic;
            if (seen) {
                double x0 = 1e18, y0 = 1e18, x1 = -1e18, y1 = -1e18;
                for (double gx : {0.0, g})
                    for (double gy : {0.0, g}) {
                        double x = 0, y = 0;
                        mv_toview(ps, gx, gy, x, y);
                        x0 = std::min(x0, x);
                        x1 = std::max(x1, x);
                        y0 = std::min(y0, y);
                        y1 = std::max(y1, y);
                    }
                pic = Rect{(int)std::ceil(x0), (int)std::ceil(y0), (int)std::floor(x1), (int)std::floor(y1)};
            }
            for (size_t j = 0; j < w.subjects.size(); j++) {
                if (seen) {
                    double qx = 0, qy = 0;
                    mv_toview(ps, w.subjects[j].first, w.subjects[j].second, qx, qy);
                    Rect fb = mv_face_box(qx, qy), part = fb.intersect(pic), vis = part.intersect(kScreen);
                    int64_t part_area = part.empty() ? 0 : (int64_t)(part.x1 - part.x0) * (part.y1 - part.y0),
                            vis_area = vis.empty() ? 0 : (int64_t)(vis.x1 - vis.x0) * (vis.y1 - vis.y0);
                    if (own && cropped && j < cropped->size() && part_area > 0 && 2 * vis_area <= part_area)
                        (*cropped)[j] = 1;
                    if (fb.intersect(kScreen).empty())
                        continue;
                    seen->push_back({at[n], at[n], fb, mv_subject_cell(qx, qy)});
                    continue;
                }
                double r = j < w.reach.size() ? w.reach[j] : 2 * g / kMvGrid, x0 = 1e18, y0 = 1e18, x1 = -1e18,
                       y1 = -1e18;
                for (double dx : {-r, r})
                    for (double dy : {-r, r}) {
                        double x = 0, y = 0;
                        mv_toview(ps, w.subjects[j].first + dx, w.subjects[j].second + dy, x, y);
                        x0 = std::min(x0, x);
                        x1 = std::max(x1, x);
                        y0 = std::min(y0, y);
                        y1 = std::max(y1, y);
                    }
                if (x1 <= 0 || x0 >= sw || y1 <= 0 || y0 >= sh)
                    continue;
                for (int row = std::clamp((int)std::floor(y0 / band), 0, kMvBands - 1),
                         bottom = std::clamp((int)std::floor(y1 / band), 0, kMvBands - 1);
                     row <= bottom; row++)
                    for (int c = std::clamp((int)std::floor(x0 / cell), 0, kMvBands - 1),
                             right = std::clamp((int)std::floor(x1 / cell), 0, kMvBands - 1);
                         c <= right; c++)
                        busy[(size_t)(row * kMvBands + c)] = 1;
            }
        }
        return busy;
    };
    auto room = [&](size_t i, size_t k) {
        MvTake t = dress(i, k);
        std::vector<char> cells = marks(t, i, false, nullptr, nullptr), busy((size_t)kMvBands, 0);
        for (size_t c = 0; c < cells.size(); c++)
            busy[c / (size_t)kMvBands] = busy[c / (size_t)kMvBands] || cells[c];
        for (const MvLine& l : p.lines) {
            fx y = l.kind == MvKind::Big || l.kind == MvKind::Lead ? tok::mvBigY : tok::mvSmallY;
            if (!l.blank && l.ms >= t.at && l.ms < t.end && l.low > 0 &&
                !mv_reach(busy, l.low, fx_round(fx_mul(y, fx_int(kPortraitH)))))
                return false;
        }
        return true;
    };
    auto fill_room = [&](const MvTake& t, size_t i, const std::vector<Seen>& seen, int64_t crops, int64_t fewest,
                         std::vector<std::pair<int, int8_t>>& got, int64_t* sum) {
        std::vector<char> paired(p.lines.size(), 0);
        std::vector<int64_t> miss(2 * p.lines.size(), 0), face(2 * p.lines.size(), 0);
        std::vector<int> groups;
        std::vector<size_t> on;
        bool faced = false;
        auto key = [](const Rect& r) { return std::make_tuple(r.x0, r.y0, r.x1, r.y1); };
        auto window = [&](size_t j, bool faces) {
            auto [a0, a1] = span_of(t, i, j);
            int64_t own_end = std::min(a1, t.end - 1);
            std::vector<Rect> v;
            for (const Seen& s : seen)
                if (s.to >= a0 && s.from <= own_end)
                    v.push_back(faces ? s.face : s.cell);
            std::sort(v.begin(), v.end(), [&](const Rect& a, const Rect& b) { return key(a) < key(b); });
            v.erase(std::unique(v.begin(), v.end(), [&](const Rect& a, const Rect& b) { return key(a) == key(b); }),
                    v.end());
            return v;
        };
        auto drawn_at = [](const MvLine& l, int side) -> const Rect& {
            return side && !l.mirror.empty() ? l.mirror : l.home;
        };
        auto free_of = [&](size_t j, const std::vector<Rect>& cells, const std::vector<int>& subj, const Rect& r) {
            const MvLine& l = p.lines[j];
            if (r.empty() || (l.kind == MvKind::Vert && !(l.pair >= 0 && (size_t)l.pair < j) &&
                              !mv_apart(subj, r.x0, r.x1)))
                return false;
            return std::all_of(cells.begin(), cells.end(), [&](const Rect& o) { return r.intersect(o).empty(); });
        };
        auto covered = [&](const std::vector<Rect>& faces, const Rect& r) {
            int64_t a = 0;
            for (const Rect& q : faces) {
                Rect hit = r.intersect(q);
                a += hit.empty() ? 0 : (int64_t)(hit.x1 - hit.x0) * (hit.y1 - hit.y0);
            }
            return a;
        };
        for (size_t j = 0; j < p.lines.size(); j++) {
            const MvLine& l = p.lines[j];
            if (!alive(t, j, true) || l.home.empty())
                continue;
            size_t u = 2 * (size_t)l.part_first;
            std::vector<Rect> cells = window(j, false);
            std::vector<int> subj;
            for (const Rect& o : cells)
                if (std::find(subj.begin(), subj.end(), o.x0 / (kPortraitW / kMvBands)) == subj.end())
                    subj.push_back(o.x0 / (kPortraitW / kMvBands));
            miss[u] += !free_of(j, cells, subj, l.home);
            miss[u + 1] += !free_of(j, cells, subj, drawn_at(l, 1));
            if (groups.empty() || groups.back() != l.part_first) {
                groups.push_back(l.part_first);
                paired[(size_t)l.part_first] =
                    mv_layout(*p.look, p.lines[(size_t)l.part_first].layout).mirror.place >= MvPlace::Home;
            }
            on.push_back(j);
        }
        auto face_up = [&] {
            for (size_t j : on) {
                const MvLine& l = p.lines[j];
                size_t u = 2 * (size_t)l.part_first;
                std::vector<Rect> faces = window(j, true);
                face[u] += covered(faces, l.home);
                face[u + 1] += covered(faces, drawn_at(l, 1));
            }
            faced = true;
        };
        bool clear = crops == fewest;
        std::fill(sum, sum + 5, 0);
        sum[0] = crops;
        got.clear();
        for (int g0 : groups) {
            size_t u = 2 * (size_t)g0;
            int8_t kept = pins[(size_t)g0];
            int64_t keys[2][4] = {};
            bool allowed[2] = {}, open_on[2] = {};
            for (int side = 0; side < 2; side++)
                allowed[side] = (kept < 0 || side == kept) && (side == 0 || paired[(size_t)g0]);
            if (!faced && !(allowed[0] && !miss[u]) && !(allowed[1] && !miss[u + 1]))
                face_up();
            for (int side = 0; side < 2; side++)
                if (allowed[side]) {
                    mv_side_rank(miss[u + (size_t)side], face[u + (size_t)side], 0, keys[side]);
                    open_on[side] = !miss[u + (size_t)side];
                }
            int chosen = allowed[0] ? 0 : allowed[1] ? 1 : -1;
            if (chosen == 0 && allowed[1] && std::lexicographical_compare(keys[1], keys[1] + 4, keys[0], keys[0] + 4))
                chosen = 1;
            bool tie = allowed[0] && allowed[1] && std::equal(keys[0], keys[0] + 4, keys[1]);
            for (int k = 0; chosen >= 0 && k < 4; k++)
                sum[k + 1] += keys[chosen][k];
            clear = clear && (chosen < 0 || !keys[chosen][0]);
            if (kept < 0 && paired[(size_t)g0] && !(open_on[0] && open_on[1]) && !tie)
                got.push_back({g0, (int8_t)chosen});
        }
        return clear;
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
                Box last = box(pose_at(t, t.end - 1)), out = settled;
                if (pivots(i + 1)) {
                    double px = 0, py = 0;
                    bool pinned = pin(t, px, py);
                    MvTake h = pinned ? onto(t, shots[i + 1], px, py) : shots[i + 1];
                    if (!pinned || !whole(t, {px, py}, reach_at(px, py)))
                        seen[k] = std::min(seen[k], apart_of(last, box(pose_at(h, h.at))));
                    out = box(pose_at(h, h.end - 1));
                } else {
                    seen[k] = std::min(seen[k], apart_of(last, next));
                }
                calm[k] = apart_of(last, out);
            }
            if (nb > 1)
                two[k] = apart_of(open, before[1]);
            sc[k] = std::min({seen[k], two[k], calm[k]});
        }
        int handed = -1;
        for (size_t n : face_q)
            if (const MvTake* c = close_of(); c && pool[n].first == c->tx && pool[n].second == c->ty)
                handed = (int)n;
        int skip = shots[i].kind != MvScene::Face && handed >= 0 ? handed : last_face, avoid = -1;
        bool entry = !face && fixed && shots[i + 1].kind == MvScene::Entry,
             opens = entry && i + 2 < shots.size() && shots[i + 2].kind == MvScene::Face && handed >= 0;
        if (entry)
            for (size_t n = 0; avoid < 0 && n < face_q.size(); n++)
                if (opens ? (int)face_q[n] == handed : (int)face_q[n] != skip)
                    avoid = (int)face_q[n];
        auto ok = [&](size_t k) { return sc[k] >= apart - 1e-9 && (int)k != avoid; };
        bool real = shots[i].kind == MvScene::Face, lean = face && !real;
        auto fit = [&](size_t n) { return !lean || has_room(i, n); };
        int k = -1;
        bool shown = shots[i].kind == MvScene::White && shots[i].move == 2;
        auto score = [&](size_t n) { return n < w.card.size() ? w.card[n] : 0; };
        for (size_t n = 0; shown && n < pool.size(); n++)
            if (ok(n) && (k < 0 || score(n) < score((size_t)k)))
                k = (int)n;
        size_t after = 0;
        while (!cam && real && i + after + 1 < shots.size() && shots[i + after + 1].kind == MvScene::Face &&
               shots[i + after + 1].sec == shots[i].sec)
            after++;
        bool head = real && i > 0 && shots[i - 1].kind != MvScene::Face, split = !cam && real && (after > 0 || !head);
        auto lands = [&](size_t n) { return ends_on(dress(i, n)); };
        if (split && head) {
            int e = handed >= 0 && ok((size_t)handed) ? handed : -1;
            for (size_t n = 0; e < 0 && n < face_q.size(); n++)
                if ((int)face_q[n] != last_face && ok(face_q[n]))
                    e = (int)face_q[n];
            half_end = e >= 0 ? lands((size_t)e) : -1;
        }
        for (size_t n = 0; split && half_end >= 0 && (!head || after % 2) && k < 0 && n < face_q.size(); n++) {
            size_t q = face_q[n];
            int e = ok(q) ? lands(q) : -1;
            if (e >= 0 && (head || e != last_face) && (after % 2 ? e != half_end : e == half_end)) {
                k = (int)q;
                face_q.erase(face_q.begin() + (ptrdiff_t)n);
                face_q.push_back(q);
            }
        }
        if (real && handed >= 0 && k < 0 && (handed != last_face || shots[i - 1].kind != MvScene::Face) &&
            ok((size_t)handed))
            k = handed;
        if (face) {
            for (size_t n = 0; k < 0 && n < face_q.size(); n++)
                if ((int)face_q[n] != skip && ok(face_q[n]) && fit(face_q[n])) {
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
                if (ok(lru[n]))
                    k = (int)lru[n];
        }
        for (size_t n = 0; !real && k < 0 && n < third_q.size(); n++)
            if (ok(third_q[n]))
                k = (int)third_q[n];
        bool fell = k < 0;
        auto rank = [&](size_t n) {
            return std::make_tuple((int)n != avoid, std::min(seen[n], apart), std::min(two[n], apart), calm[n]);
        };
        auto can = [&](size_t n) { return fit(n) && (!real || (n >= nt && (int)n != last_face)); };
        bool roomy = false;
        for (size_t n = 0; fell && n < pool.size(); n++)
            roomy = roomy || can(n);
        for (size_t n = 0; fell && n < pool.size(); n++)
            if (!roomy || can(n))
                k = k < 0 || rank(n) > rank((size_t)k) ? (int)n : k;
        if (k >= 0 && !face) {
            used[(size_t)k] = clock++;
            last_third = (size_t)k < nt;
        }
        if (face && k >= 0)
            last_face = k;
        shots[i].fell = !fell || k < 0 ? 0 : seen[(size_t)k] >= apart - 1e-9 ? 1 : 2;
        if (shown && k >= 0) {
            shots[i].card = score((size_t)k);
            shots[i].least = fell ? -1 : shots[i].card;
        }
        return k;
    };
    auto stepped = [&](size_t i) {
        MvTake& s = shots[i];
        MvPose e = pose_at(shots[i - 1], shots[i - 1].end - 1);
        MvBase b = cam->rows[s.row].moves[s.mv].base;
        double z = e.scale / 65536.0, by = s.step, run = 1,
               base = b == MvBase::Tight ? tight : b == MvBase::Fill ? least : step;
        if (s.go.z <= 0 || z < base - 1e-9) {
            s.step = 0;
            s.go.z = s.go.z > 0 ? base : 0;
            s.anchored = false;
            return false;
        }
        while (i + (size_t)run < shots.size() && shots[i + (size_t)run].step > 0)
            run++;
        if (z * std::pow(by, run) > tight)
            by = std::pow(tight / z, 1 / run);
        else if (z * std::pow(by, run) < least)
            by = std::pow(least / z, 1 / run);
        mv_unview(e, sw / 2, sh / 2, s.go.px, s.go.py);
        s.sx = s.tx = s.go.px;
        s.sy = s.ty = s.go.py;
        s.z = s.go.z = z * by;
        s.ax = sw / 2;
        s.ay = sh / 2;
        s.anchored = true;
        s.kind = MvScene::White;
        s.move = 0;
        return true;
    };
    auto restep = [&](size_t i) {
        raw(shots[i]);
        if (!stepped(i))
            return false;
        fit(shots[i]);
        return true;
    };
    auto closes = [&](const MvTake& t) {
        return t.kind == MvScene::Face || (t.kind == MvScene::White && t.move == 1 && t.z >= tight);
    };
    auto frame = [&](size_t i) {
        MvTake& s = shots[i];
        int k = walks(s) ? choose(i, s.kind == MvScene::Face) : -1;
        if (k >= 0) {
            s = dress(i, (size_t)k);
        } else {
            s.sx = s.sy = s.tx = s.ty = g / 2;
            refit(s);
        }
        if (s.kind == MvScene::Face && k >= 0)
            last_close = (int)i;
        int e = k >= 0 && s.kind == MvScene::Face ? ends_on(s) : -1;
        if (e >= 0)
            last_face = e;
    };
    const bool shade = cam && cam->hold;
    int was_face = last_face;
    int was_close = last_close;
    bool was_third = last_third;
    std::vector<size_t> was_q = face_q;
    std::vector<int64_t> was_used = used;
    int64_t was_clock = clock;
    auto trade = [&] {
        std::swap(last_face, was_face);
        std::swap(last_close, was_close);
        std::swap(last_third, was_third);
        std::swap(face_q, was_q);
        std::swap(used, was_used);
        std::swap(clock, was_clock);
        room_key = SIZE_MAX;
    };
    auto mains = [&](size_t i, MvScene kind) {
        MvTake& s = shots[i];
        MvTake keep = s;
        bool held = false;
        trade();
        s.kind = kind;
        s.go = MvGo{};
        if (kind == MvScene::Half) {
            choose(i, true);
        } else {
            frame(i);
            held = closes(s);
            if (last_close == (int)i) {
                closed = s;
                last_close = -2;
            }
        }
        trade();
        s = keep;
        return held;
    };
    bool tail = false;
    for (size_t i = 0; i < shots.size(); i++) {
        MvTake& s = shots[i];
        if (s.step > 0 && i > 0 && s.kind != MvScene::Entry && s.kind != MvScene::Half && restep(i))
            continue;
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
            s.steady = p.look->engine;
            if (tail) {
                s.card = w.ends[s.sx * 2 < g ? 0 : 1];
                s.least = std::min(w.ends[0], w.ends[1]);
            }
            continue;
        }
        if (s.kind == MvScene::Entry || s.kind == MvScene::Half) {
            last = s.sign;
            if (s.kind == MvScene::Half && i > 0 && shots[i - 1].kind == MvScene::Entry && walks(s)) {
                if (shade)
                    mains(i, MvScene::Half);
                int k = choose(i, true);
                s.sx = k < 0 ? g / 2 : pool[(size_t)k].first;
                s.sy = k < 0 ? g / 2 : pool[(size_t)k].second;
                refit(s);
            } else if (pivots(i)) {
                s = pivot(shots[i - 1], s);
                refit(s);
            }
            continue;
        }
        const MvLine* opener = s.sec >= 0 && (size_t)s.sec < p.sections.size() && p.role_cut[(size_t)s.sec]
                                 ? line_of(p.sections[(size_t)s.sec])
                                 : nullptr;
        size_t own = s.sec > 0 ? (size_t)s.sec : 0;
        while (own > 0 && p.role_cut[own])
            own--;
        bool hook = opener && opener->role == MvRole::Tail && opener->hard && own < p.chorus.size() &&
                    p.chorus[own] && w.landed >= 0 && s.at >= w.landed && s.at <= opener->ms;
        if (shade)
            s.close = mains(i, s.chorus && (s.block >= 0 || hook) ? MvScene::Face : MvScene::White);
        frame(i);
        if (s.move == 2)
            s.dir = tilts++ % 2 ? 1 : -1;
        else if (!s.chorus) {
            s.move = 1;
            s.steady = p.look->engine;
            s.dir = s.sec >= 0 && verse_of[(size_t)s.sec] % 2 ? -1 : 1;
        }
    }
    auto hold_of = [&](const MvTake& t) -> const MvHold* { return cam && t.close ? cam->hold : nullptr; };
    auto fielded = [&](int64_t a, int64_t b, int64_t& to) {
        int64_t at = b;
        for (uint16_t e = 0; e < p.look->n_events; e++) {
            if (!mv_field(p.look->events[e], p.look->events[e].layout))
                continue;
            for (uint32_t x = p.live_at(e, a); x < p.cue_at(e + 1) && p.cues[p.ev_cue[x]].from < b; x++)
                if (const MvCue& c = p.cues[p.ev_cue[x]]; c.to > a && std::max(c.from, a) < at) {
                    at = std::max(c.from, a);
                    to = c.to;
                }
        }
        return at;
    };
    auto hold_at = [&](const MvTake& t, const MvHold& h) {
        int64_t a = t.at, to = a;
        while (a < t.end) {
            int64_t bare = std::min<int64_t>(t.end, a + h.least_ms);
            if (fielded(a, bare, to) >= bare)
                break;
            a = to;
        }
        return a;
    };
    for (size_t i = 0; i < shots.size(); i++) {
        MvTake& s = shots[i];
        const MvHold* h = hold_of(s);
        if (!h)
            continue;
        const int64_t glimpse = h->fill_ms / 2;
        int64_t from = hold_at(s, *h), to = 0, bare = std::min<int64_t>(s.end, s.at + h->least_ms),
                dark = fielded(s.at, bare, to);
        if (i > 0 && dark > s.at && dark < bare) {
            MvTake& b = shots[i - 1];
            if (b.go.z <= 0)
                b.fit = b.fit > 0 ? b.fit : b.end - b.at;
            b.end = s.at = dark;
        }
        if (from >= s.end)
            continue;
        int64_t len = s.end - from, keep = std::clamp<int64_t>(len - h->fill_ms, h->least_ms, h->ms);
        if (len <= h->least_ms && from > s.at && i + 1 < shots.size()) {
            s.end = shots[i + 1].at = from;
            continue;
        }
        const MvHold* then = i + 1 < shots.size() ? hold_of(shots[i + 1]) : nullptr;
        if (len - keep < h->fill_ms &&
            (len <= h->least_ms || !then || hold_at(shots[i + 1], *then) != shots[i + 1].at ||
             fielded(from + keep, s.end, to) - (from + keep) < glimpse))
            continue;
        MvTake f = s;
        f.at = from + keep;
        f.kind = MvScene::White;
        f.move = 1;
        f.z = least;
        f.steady = p.look->engine;
        f.block = -1;
        f.mv = kMvNone;
        f.go = MvGo{};
        f.step = 0;
        f.anchored = f.close = false;
        const double ox = f.sx, oy = f.sy;
        std::vector<std::pair<MvPose, MvPose>> tried;
        std::vector<MvTake> cands;
        std::vector<std::vector<Seen>> seens;
        std::vector<std::vector<char>> cuts;
        auto offer = [&](bool mid) {
            MvPose a = pose_at(f, f.at), b = pose_at(f, f.end - 1);
            for (const auto& [ta, tb] : tried)
                if (same(a, ta) && same(b, tb))
                    return;
            tried.push_back({a, b});
            if (mid && ((i + 1 < shots.size() &&
                         apart_of(box(b), box(pose_at(shots[i + 1], shots[i + 1].at))) < apart - 1e-9) ||
                        apart_of(box(pose_at(s, f.at - 1)), box(a)) < apart - 1e-9))
                return;
            cands.push_back(f);
            seens.emplace_back();
            cuts.emplace_back();
            marks(f, i, true, &seens.back(), &cuts.back());
        };
        offer(false);
        std::vector<size_t> order(pool.size());
        std::iota(order.begin(), order.end(), (size_t)0);
        std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) {
            return std::abs(pool[a].first - ox) < std::abs(pool[b].first - ox);
        });
        for (size_t n = 0; n < 2 * order.size(); n++) {
            bool mid = n >= order.size();
            const auto& [x, y] = pool[order[n % order.size()]];
            if (!mid && x == ox && y == oy)
                continue;
            f.sx = x;
            f.sy = y;
            f.sr = reach_at(x, y);
            f.z = mid ? 0 : least;
            offer(mid);
        }
        std::vector<char> keepable((size_t)std::max(0, w.found), 0);
        for (const std::vector<char>& c : cuts)
            for (size_t k = 0; k < keepable.size() && k < c.size(); k++)
                keepable[k] = keepable[k] || !c[k];
        auto crops_of = [&](size_t n) {
            int64_t c = 0;
            for (size_t k = 0; k < keepable.size() && k < cuts[n].size(); k++)
                c += keepable[k] && cuts[n][k];
            return c;
        };
        int64_t fewest = INT64_MAX;
        for (size_t n = 0; n < cands.size(); n++)
            fewest = std::min(fewest, crops_of(n));
        std::vector<std::pair<int, int8_t>> got, least_got;
        int64_t keys[5] = {}, least_keys[5] = {};
        size_t pick = 0;
        bool placed = false;
        for (size_t n = 0; !placed && n < cands.size(); n++) {
            placed = fill_room(cands[n], i, seens[n], crops_of(n), fewest, got, keys);
            if (placed || !n || std::lexicographical_compare(keys, keys + 5, least_keys, least_keys + 5)) {
                std::copy(keys, keys + 5, least_keys);
                least_got = got;
                pick = n;
            }
        }
        f = cands[pick];
        log_info("funeos: mv fill at %lld stop %.1f %.1f z %.4f %s crops %lld least %lld rank %lld %lld %lld %lld\n",
                 (long long)f.at, f.sx, f.sy, f.z, placed ? "cleared" : "crossing", (long long)least_keys[0],
                 (long long)fewest, (long long)least_keys[1], (long long)least_keys[2], (long long)least_keys[3],
                 (long long)least_keys[4]);
        for (const auto& [g0, side] : least_got)
            pins[(size_t)g0] = side;
        s.end = f.at;
        shots.insert(shots.begin() + (ptrdiff_t)++i, f);
    }
    for (size_t i = 0; i < shots.size(); i++) {
        if (shots[i].go.z <= 0)
            continue;
        if (i > 0 && shots[i].step > 0 && shots[i].kind != MvScene::Entry && shots[i].kind != MvScene::Half &&
            restep(i))
            continue;
        refit(shots[i]);
    }
    for (MvTake& s : shots)
        if ((s.kind == MvScene::Entry || s.kind == MvScene::Half) && s.go.z <= 0) {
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
                 across = std::max(1.0, (double)ms(tok::motion_mvFacePan)),
                 cap = sh * (tok::mvFaceCap / 65536.0) / 1000,
                 slow = sh * (tok::mvFaceDrift / 65536.0) / 1000,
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
    double t = (double)(pos - s.at), d = (double)std::max<int64_t>(1, s.fit > 0 ? s.fit : s.end - s.at);
    auto ends = [&](double u) {
        double v = std::min(u, d);
        return ramp_tau * (1 - std::exp(-v / ramp_tau) + std::exp((v - d) / ramp_tau) - std::exp(-d / ramp_tau));
    };
    auto lean = [&](double u) {
        double e = std::exp(-u / roll_tau), f = std::exp(-(double)land / roll_tau);
        return u >= land ? 0.0 : (e - f) / (1 - f);
    };
    if (s.go.z > 0) {
        const MvGo& m = s.go;
        double ax = s.ax, ay = s.ay, x = m.px, y = m.py, tilt = 1 - mv_ease(t, m.ttau),
               z = m.z * std::exp(std::log(m.from) * mv_ease(t, m.tau) + m.rate * std::max(0.0, t - 4 * m.tau)),
               r = m.roll + m.lean * (m.main ? lean(t) : mv_ease(t, m.ltau)), dx = m.vx * t + m.tx * tilt,
               dy = m.vy * t + m.ty * tilt;
        if (!s.anchored) {
            mv_aim(s, m.z, x, y);
            ax = sw / 2;
            ay = sh / 2;
        }
        if (m.out > 0 && t > d - m.out) {
            double q = (std::exp(4 * std::min(1.0, (t - (d - m.out)) / m.out)) - 1) / (std::exp(4.0) - 1);
            z *= std::pow(m.oz, q);
            dy += m.oy * q;
        }
        z = std::clamp(z, mv_cover(r), std::max(mv_cover(r), rest * reframe));
        double bx = sw / (2 * z), by = sh / (2 * z);
        x += dx / m.z;
        y += dy / m.z;
        if (s.anchored && r == 0) {
            x = bx * 2 >= g ? g / 2 : std::clamp(x, bx, g - bx);
            y = by * 2 >= g ? g / 2 : std::clamp(y, by, g - by);
        }
        put(x, y, ax, ay, z, r);
        return o;
    }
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
               n = std::abs(std::sin(r * M_PI / 180)), fill = mv_cover(r), e = std::max(1.0, d * pull),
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
        if (!s.anchored && !s.to)
            anchor(s.sx, s.sy, s.sx, s.sy, rest, ax, ay);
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
        double z = rest * reframe, hw = sw / (2 * z), hh = sh / (2 * z), up = high / z, gap = std::abs(s.tx - s.sx),
               down = std::abs(s.ty - s.sy), fin = std::max(1.0, d - kMvPathMs),
               pace = std::min((gap > 0 ? gap : down) / across, cap / z), keep = mv_face_keep(s.sr, z);
        auto at = [&](double v, double h) { return h * 2 >= g ? g / 2 : std::clamp(v, h, g - h); };
        auto rise = [&](double u) {
            double h = sh / (2 * u), k = mv_face_keep(s.sr, u);
            return at(std::clamp(s.sy + high / u, s.sy + k - h, s.sy - k + h), h);
        };
        if (s.drift || !mv_face_frames(gap, down, s.sr, s.tr, d)) {
            double x = at(s.sx, hw), y = rise(z), crawl = std::min(pace, slow / z);
            int way = x <= hw + 0.5 ? 1 : x >= g - hw - 0.5 ? -1 : s.dir, fall = s.sy * 2 < g ? 1 : -1;
            double room = std::max(0.0, std::min(hw - keep - way * (x - s.sx),
                                                 hw * 2 >= g ? 0.0 : way > 0 ? g - hw - x : x - hw)),
                   drop = std::min(fall > 0 ? s.sy - keep + hh - y : y - (s.sy + keep - hh),
                                   fall > 0 ? g - hh - y : y - hh),
                   widen = sw / (2 * rest) - hw;
            if (room > 0.5) {
                centred(at(x + way * std::min(room, std::min(crawl, room / fin) * t), hw), y, z);
            } else if (drop > 0.5) {
                centred(x, y + fall * std::min(drop, std::min(crawl, drop / fin) * t), z);
            } else {
                double wide = hw + std::min(widen, std::min(crawl, widen / fin) * t), back = sw / (2 * wide);
                centred(at(s.sx, wide), rise(back), back);
            }
            break;
        }
        double dir = s.tx < s.sx ? -1 : 1, lo = std::max(s.sy + s.sr, s.ty + s.tr) - hh,
               hi = std::min(s.sy - s.sr, s.ty - s.tr) + hh,
               from = at(s.sx + dir * std::clamp(gap - (hw - s.tr) - pace * fin, 0.0, hw - s.sr), hw),
               run = std::min(std::abs(at(s.tx, hw) - from), pace * t);
        centred(from + dir * run, at(std::min(std::max(s.ty + up, lo), hi), hh), z);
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
        double z = s.z > 0 ? s.z : rest, hw = sw / (2 * z), x = 0, y = 0, v = rate / z, lift = s.steady ? 0 : ramp;
        mv_aim(s, z, x, y);
        auto space = [&](int way) { return std::max(0.0, way > 0 ? g - hw - x : x - hw); };
        auto run = [&](double u) { return v * u + lift * v * ends(u); };
        int dir = x <= hw + 0.5 ? 1 : x >= g - hw - 0.5 ? -1 : s.dir;
        if (space(dir) < run(d) && space(-dir) > space(dir))
            dir = -dir;
        double room = space(dir), fin = std::max(1.0, d - kMvPathMs);
        v = std::min(v, room / (fin + lift * ends(fin)));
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
    ar_.scene_at = now;
    early_.clear();
    mv_drop();
    mv_scratch_.reset();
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
    drop_search("video");
    if (collide_)
        collide_flush();
    ar_.lanes.clear();
    early_.clear();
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
    mv_word_ = MvSlot{};
    mv_word_cue_ = -1;
    mv_lamp_lab_.reset();
    mv_await_ = !mv_laid_;
    mv_restyle_ = false;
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
    for (MvSlot& s : mv_page_)
        s = MvSlot{};
    mv_pages_.reset();
    mv_ahead_ = MvSlot{};
    mv_rules_.clear();
    mv_card_old_ = MvSlot{};
    mv_card_at_ = mv_card_ready_at_ = -1;
    mv_word_ = MvSlot{};
    mv_word_cue_ = -1;
    mv_lamp_lab_.reset();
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
            MvTime t = mv_time(s);
            shown = s.job->done.load(std::memory_order_acquire) && pos >= t.show + s.lag && pos < t.off + t.out;
            s.cut_e = pos - t.show - s.lag;
            s.leave = now;
            if (const MvLayout& ly = mv_layout(*s.plan->look, t.layout); ly.n_pops) {
                s.fall = pos < t.off;
                s.leave_ms = s.fall ? mv_fall_ms(ly) : t.off + t.out - pos;
            }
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
    if (mv_look(mv_card_style_).engine && mv_card_at_ >= 0 && !mv_card_.ready) {
        mv_card_ = MvSlot{};
        mv_card_ready_at_ = -1;
        return;
    }
    mv_card_was_ = mv_card_.ready ? std::min(mv_card_a(pos), mv_card_fade(now)) : 0;
    mv_card_old_ = std::move(mv_card_);
    mv_card_old_style_ = mv_card_style_;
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
    mv_sprites_.reset();
    mv_restyle_ = false;
    mv_turn_at_ = mv_dip_at_ = mv_up_at_ = mv_in_at_ = -1;
    mv_drop_ground();
    if (mv_read_seen_ || mv_art_miss_)
        log_info("funeos: mv art misses %u at drop\n", mv_art_miss_);
    mv_art_miss_ = 0;
    mv_read_ = MvRead{};
    mv_read_seen_ = false;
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

void Saver::mv_blur_start(const MvLook& k)
{
    auto j = std::make_shared<MvBlur>();
    j->g = mv_g_;
    j->look = &k;
    j->key = mv_key_;
    j->gen = ++mv_blur_gen_;
    for (int lv = 0; lv < 2; lv++) {
        double s = k.blur[lv] / 65536.0 * kPortraitW / (2 * tok::mvZoom / 65536.0);
        j->r[lv] = (int)std::lround((std::sqrt(1 + 6 * s * s) - 1) / 2);
    }
    j->mono = mv_mono(k);
    j->levels = k.blur_levels > 0;
    if (mv_blur_)
        mv_blur_->stop.store(true, std::memory_order_release);
    mv_blur_ = j;
    fonts_.post_ahead(
        [j] {
            mv_blur_build(*j);
            j->done.store(true, std::memory_order_release);
            return false;
        },
        0);
}

void Saver::mv_blur_build(MvBlur& j)
{
    std::shared_ptr<const Image> g = j.g.lock();
    if (!g || g->w < 2 || g->h < 2 || g->mem.size() != (size_t)g->w * g->h)
        return;
    if (j.mono) {
        j.grey.resize(g->mem.size());
        for (size_t i = 0; i < j.grey.size(); i++) {
            uint32_t c = LiveF::unpack(g->mem[i]), l = ((c >> 16 & 255) * 2 + (c >> 8 & 255) * 5 + (c & 255)) >> 3;
            j.grey[i] = LiveF::pack(l << 16 | l << 8 | l);
        }
        j.gw = g->w;
        j.gh = g->h;
    }
    if (!j.levels)
        return;
    int sw = g->w, sh = g->h, w = (mv_w() + 1) / 2, h = (mv_h() + 1) / 2;
    std::vector<uint8_t> c[3];
    for (std::vector<uint8_t>& v : c)
        v.assign((size_t)w * h, 0);
    auto taps = [](int s, int d, int o, std::vector<std::pair<int, int>>& t) {
        t.clear();
        for (int i = (int)((int64_t)o * s / d); i < s && (int64_t)i * d < (int64_t)(o + 1) * s; i++)
            t.push_back({i, (int)(std::min<int64_t>((int64_t)(i + 1) * d, (int64_t)(o + 1) * s) -
                                  std::max<int64_t>((int64_t)i * d, (int64_t)o * s))});
    };
    std::vector<std::vector<std::pair<int, int>>> tx((size_t)w);
    for (int x = 0; x < w; x++)
        taps(sw, w, x, tx[(size_t)x]);
    std::vector<std::pair<int, int>> ty;
    uint64_t total = (uint64_t)sw * sh;
    for (int y = 0; y < h; y++) {
        taps(sh, h, y, ty);
        for (int x = 0; x < w; x++) {
            uint64_t sum[3] = {0, 0, 0};
            for (const std::pair<int, int>& b : ty)
                for (const std::pair<int, int>& a : tx[(size_t)x]) {
                    uint32_t rgb = LiveF::unpack(g->mem[(size_t)b.first * sw + a.first]);
                    uint64_t k = (uint64_t)a.second * b.second;
                    for (int ch = 0; ch < 3; ch++)
                        sum[ch] += (rgb >> (16 - 8 * ch) & 255) * k;
                }
            for (int ch = 0; ch < 3; ch++)
                c[ch][(size_t)y * w + x] = (uint8_t)((sum[ch] + total / 2) / total);
        }
    }
    for (int lv = 0; lv < 2; lv++) {
        if (j.stop.load(std::memory_order_acquire))
            return;
        std::vector<uint8_t> o[3];
        for (int ch = 0; ch < 3; ch++) {
            o[ch] = c[ch];
            mv_blur(o[ch], w, h, j.r[lv]);
        }
        j.lv[lv].resize((size_t)w * h);
        for (size_t i = 0; i < j.lv[lv].size(); i++)
            j.lv[lv][i] = LiveF::pack((uint32_t)o[0][i] << 16 | (uint32_t)o[1][i] << 8 | o[2][i]);
        if (j.mono)
            j.glv[lv].resize((size_t)w * h);
        for (size_t i = 0; i < j.glv[lv].size(); i++) {
            uint32_t l = ((uint32_t)o[0][i] * 2 + (uint32_t)o[1][i] * 5 + o[2][i]) >> 3;
            j.glv[lv][i] = LiveF::pack(l << 16 | l << 8 | l);
        }
    }
    j.stride = w;
    j.w = w;
    j.h = h;
}

void Saver::mv_drop_ground()
{
    if (!mv_laid_ && !mv_g_)
        return;
    mv_g_.reset();
    mv_lab_.reset();
    if (mv_blur_)
        mv_blur_->stop.store(true, std::memory_order_release);
    mv_blur_.reset();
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
        mv_walk_ = mv_walk(map, mv_look(mv_style_).badge ? kOne : kMvF);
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
    if (!mv_g_) {
        mv_read_ = MvRead{};
        mv_read_seen_ = false;
    }
    mv_map_ = map;
    mv_walk_ = mv_walk(map, mv_look(mv_style_).badge ? kOne : kMvF);
    mv_walk_.landed = std::max<int64_t>(0, mv_pos(now));
    mv_land_at_ = now;
    mv_turn_at_ = -1;
    mv_gen_++;
    mv_key_ = key;
    mv_laid_ = true;
    mv_await_ = false;
    mv_unlay(mv_pos(now));
    full_ = true;
}

void Saver::mv_end_covered(const MvSlot& m, int64_t pos, uint32_t mask)
{
    int64_t at = mv_time(m).show + m.lag;
    for (int x = 0; x < kMvSlots; x++)
        if (MvSlot& o = mv_slot_[x]; (m.covers & mask) >> x & 1 && o.phrase >= 0 && o.gen < m.gen) {
            MvTime t = mv_time(o);
            int64_t end = std::max({at - mv_out(*o.plan, o.phrase), pos,
                                    t.show + o.lag + o.wait + (m.cuts >> x & 1 ? 0 : o.reveal)});
            if (t.off + t.out > at && end < t.off) {
                o.cover_off = end;
                o.cover_by = m.gen;
            }
        }
}

void Saver::mv_uncover(MvSlot& m, int64_t pos)
{
    uint32_t bare = 0;
    for (int x = 0; x < kMvSlots; x++)
        if (MvSlot& o = mv_slot_[x]; m.gen && o.cover_by == m.gen && pos < o.cover_off) {
            o.cover_off = -1;
            o.cover_by = 0;
            bare |= 1u << x;
        }
    m = MvSlot{};
    for (const MvSlot& q : mv_slot_)
        if (q.covers & bare)
            mv_end_covered(q, pos, bare);
}

void Saver::mv_unlay(int64_t pos)
{
    mv_uncover(mv_ahead_, pos);
    for (MvSlot& s : mv_slot_)
        if (s.plan && s.plan == mv_plan_ && s.leave < 0 && s.phrase >= 0 && pos < mv_time(s).from)
            mv_uncover(s, pos);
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

int64_t Saver::mv_card_open(const MvPlan* p) const
{
    return p && mv_pages_ && mv_pages_->plan.get() == p && mv_pages_->open >= 0 ? mv_pages_->open
                                                                                : ms(tok::motion_mvOpen);
}

int64_t Saver::mv_lift() const
{
    int64_t open = mv_card_open(mv_plan_.get());
    return mv_open_at_ < 0 || mv_land_at_ < 0 ? -1 : std::max(mv_open_at_ + open, mv_land_at_);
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
    for (MvSlot& s : mv_page_)
        if (s.page >= 0 && s.leave < 0 && s.ready && mv_last_pos_ >= s.pages->recs[(size_t)s.page].from) {
            s.cut_e = mv_last_pos_ - s.pages->recs[(size_t)s.page].show - s.lag;
            s.leave = now;
        } else if (s.leave < 0) {
            s = MvSlot{};
        }
    mv_pages_.reset();
    mv_card_swap(now, std::max<int64_t>(0, mv_last_pos_));
    mv_card_key_.clear();
    mv_last_pos_ = mv_last_raw_ = mv_last_now_ = mv_clk_at_ = mv_halt_at_ = -1;
    mv_clk_step_ = 0;
    mv_late_line();
    mv_plan_.reset();
    mv_word_ = MvSlot{};
    mv_word_cue_ = -1;
    mv_cols_.clear();
    mv_words_.reset();
    mv_job_.reset();
    mv_wide_.reset();
    mv_fresh_ = true;
    mv_await_ = true;
    mv_restyle_ = false;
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
        int pop = s.plan && s.phrase >= 0 ? ms(mv_layout(*s.plan->look, s.layout).pop_ms) : 0;
        leaving = leaving || s.leave >= 0;
        entering = entering ||
                   (s.in_at >= 0 && s.in_pos >= 0 &&
                    now - s.in_at < std::max<int64_t>({s.reveal, s.settle, ms(tok::motion_mvSmallIn), pop}));
    }
    for (const MvSlot& s : mv_page_)
        if (s.page >= 0) {
            int64_t e = mv_last_pos_ - s.pages->recs[(size_t)s.page].show - s.lag;
            const MvPage& g = s.pages->look->pages[s.pages->recs[(size_t)s.page].page];
            leaving = leaving || s.leave >= 0;
            entering = entering || (e >= 0 && e < s.reveal) ||
                       (g.n_keys >= 2 && e >= 0 && e < (g.from_reveal ? s.reveal : 0) + g.keys[g.n_keys - 1].ms);
        }
    int64_t lift = mv_lift();
    return mv_dip_at_ >= 0 || mv_up_at_ >= 0 || leaving || entering || (mv_card_at_ >= 0 && mv_card_ready_at_ >= 0) ||
           (mv_turn_at_ >= 0 && now < mv_turn_at_ + ms(tok::motion_backdropFade)) ||
           (mv_halt_at_ >= 0 && (mv_drawn_calm_ > 0 || mv_mixing_)) || (lift >= 0 && now >= lift && mv_drawn_on_ > 0);
}

long Saver::mv_style_kb(int w, int h, MvStyle s) const
{
    if (mv_kb_ >= 0 && mv_kb_style_ == s && mv_kb_w_ == w && mv_kb_h_ == h)
        return mv_kb_;
    const MvLook& k = mv_look(s);
    long q = (long)((mv_w() + 1) / 2) * ((mv_h() + 1) / 2),
         b = k.blur_levels ? k.blur_levels * q * (long)sizeof(Pix) + 6 * q : 0;
    if (mv_mono(k))
        b += (long)w * h * (long)sizeof(Pix) + k.blur_levels * q * (long)sizeof(Pix);
    MvSprites j;
    mv_sprite_cells(k, j);
    b += 2L * j.w * j.h + 2L * j.sw * j.sw;
    mv_kb_style_ = s;
    mv_kb_w_ = w;
    mv_kb_h_ = h;
    return mv_kb_ = (b + 1023) / 1024;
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
        if (g.part == 1)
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
    static const std::vector<MvTake> none;
    for (const MvTakes& e : mv_takes_)
        if (e.plan == p)
            return e.shots;
    return none;
}

bool Saver::mv_takes_due(const MvTakes& e) const
{
    return mv_plan_ && e.plan == mv_plan_ &&
           (e.landed != mv_walk_.landed || e.open != mv_card_open(mv_plan_.get()) || e.gen != mv_gen_ || e.again);
}

std::vector<Saver::MvPose> Saver::mv_path(const MvSlot& s, std::vector<MvExpo>* ex) const
{
    if (!s.plan || (s.page < 0 && (s.phrase < 0 || (size_t)s.phrase >= s.plan->lines.size())) ||
        (s.page >= 0 && !s.pages))
        return {mv_last_};
    MvTime tm = mv_time(s);
    int64_t t0 = tm.show + s.lag, off = tm.off, t2 = std::max(t0, tm.out > 0 ? off : off - 1),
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
    if (mv_blur_ && mv_blur_->done.load(std::memory_order_acquire))
        n += (mv_blur_->lv[0].capacity() + mv_blur_->lv[1].capacity() + mv_blur_->grey.capacity() +
              mv_blur_->glv[0].capacity() + mv_blur_->glv[1].capacity()) *
             sizeof(Pix);
    if (mv_sprites_ && mv_sprites_->done.load(std::memory_order_acquire))
        n += mv_sprites_->cov.capacity() + mv_sprites_->runs.bytes() + mv_sprites_->spot.capacity() +
             mv_sprites_->spot_runs.bytes();
    if (mv_fx_ && mv_fx_->done.load(std::memory_order_acquire))
        n += mv_fx_->edge.capacity() + mv_fx_->leak.capacity() + mv_fx_->grain.capacity() + mv_fx_->edge_runs.bytes() +
             mv_fx_->leak_runs.bytes() + mv_fx_->grain_runs.bytes();
    return n;
}

size_t Saver::mv_text_bytes() const
{
    size_t n = 0;
    auto add = [&](const MvSlot& s) {
        for (const std::shared_ptr<MvAtlas>& a : {s.job, s.wide})
            if (a && a->done.load(std::memory_order_acquire))
                n += a->cov.capacity() + a->runs.bytes();
    };
    for (const MvSlot& s : mv_slot_)
        add(s);
    for (const MvSlot& s : mv_page_) {
        add(s);
        for (const MvSlot& v : s.turned)
            add(v);
    }
    for (const MvSlot* s : {&mv_card_, &mv_card_old_, &mv_ahead_, &mv_word_})
        add(*s);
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
        if (int64_t start = mv_gap_at(p, s); a < s.a && s.a < b && start >= 0)
            cut = std::min(cut, start);
    if (cut == b && j + 1 < p.sections.size() && j + 1 < p.chorus.size() && p.chorus[j + 1] && b >= up + hold)
        cut = b - mv_cut_lead(*p.look, true);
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
        int64_t was = std::max<int64_t>(0, mv_last_pos_);
        if (mv_card_.job && mv_look(mv_card_style_).engine && mv_card_a(was) != mv_card_a(pos)) {
            mv_card_swap(now, was);
            mv_card_key_.clear();
        }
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
    bool restyle = mv_plan_ && mv_plan_->look->style != mv_style_;
    if (restyle && !mv_restyle_) {
        mv_turn_mix_ = mv_mixing_ ? mv_last_mix_ : -1;
        mv_turn_e_ = mv_last_e_;
        mv_turn_k_ = mv_last_k_;
        mv_turn_ = mv_froze_ ? mv_next_pose_ : mv_last_;
        mv_old_closed_ = mv_mixing_ ? mv_old_pivot_ : mv_old_closed_;
        mv_old_lead_ = mv_shown_lead_ = 0;
        mv_turn_at_ = now;
        mv_leave(now);
        mv_seek_ = pos;
        mv_fresh_ = mv_restyle_ = true;
        full_ = true;
        int64_t landed = mv_walk_.landed;
        mv_walk_ = mv_walk(mv_map_, mv_look(mv_style_).badge ? kOne : kMvF);
        mv_walk_.landed = landed;
    }
    const MvLook* look = &mv_look(mv_style_);
    if ((want_words_ != mv_words_ || restyle) && !(mv_job_ && mv_job_->w == want_words_ && mv_job_->look == look)) {
        if (!mv_wide_ || mv_wide_->w != want_words_ || mv_wide_->look != look) {
            mv_job_.reset();
            mv_wide_ = std::make_shared<MvPlanJob>();
            mv_wide_->w = want_words_;
            mv_wide_->look = look;
            if (mv_wide_->w && mv_wide_->w->lines() > 0 && mv_wide_->w->ms.size() == (size_t)mv_wide_->w->lines()) {
                MvPlan q;
                int extra = 0;
                mv_group(*mv_wide_->w, q, extra);
                mv_wide_->kana = mv_kana(*mv_wide_->w, q.lines);
            }
        }
        std::shared_ptr<MvPlanJob> j = mv_wide_;
        int n = j->w ? j->w->lines() : 0;
        TextStyle st{Weight::Light, mv_px(tok::mvLyric, kMvF), 0, Case::Mixed, false, j->kana},
            s0{Weight::Light, mv_px(tok::mvLyric, kOne), 0, Case::Mixed, false, j->kana};
        if (!std::exchange(mv_wide_ran_, true))
            for (int64_t t0 = prof::mono_ns(); (int)j->wide64.size() < n && prof::mono_ns() - t0 < kMvWideNs;) {
                std::string_view t = j->w->line((int)j->wide64.size());
                GlyphRun all = fonts_.run(st, t, base_dir(t));
                int32_t w64 = all.width64;
                j->phrases.push_back(mv_phrases(t, all));
                j->wide64.push_back(w64);
                j->wide0.push_back(fonts_.run(s0, t, Dir::Auto).width64);
            }
        if ((int)j->wide64.size() == n) {
            int most = 0;
            for (fx z : {tok::mvBigMax, tok::mvLyric, tok::mvLead})
                most = std::max({most, mv_px(z, kOne), mv_px(z, kMvF)});
            for (uint8_t i = 0; i < j->look->n_layouts; i++)
                for (fx z : {j->look->layouts[i].size, j->look->layouts[i].lead})
                    most = std::max({most, mv_px(z, kOne), mv_px(z, kMvF)});
            j->pitch.assign((size_t)most + 1, 0);
            for (int p = 1; p <= most; p++)
                j->pitch[(size_t)p] = fonts_.ascent(p) + fonts_.descent(p);
            mv_wide_.reset();
            mv_job_ = j;
            j->walk = mv_walk_;
            j->gen = mv_gen_;
            j->ground = mv_key_;
            fonts_.post_ahead(
                [j] {
                    j->plan.look = j->look;
                    if (j->w) {
                        j->plan = mv_plan(*j->w, j->wide64, j->wide0, j->phrases, j->pitch, *j->look);
                        if (!j->plan.words)
                            j->plan.words = j->w;
                        const Words& v = *j->plan.words;
                        for (MvLine& l : j->plan.lines)
                            if (l.main >= 0 && (size_t)l.main < j->wide64.size())
                                mv_home(*j->look, l, v, j->wide64[(size_t)l.main], j->pitch);
                        if (mv_holds(*j->look))
                            mv_blocks(*j->look, j->plan.lines, v, j->wide64, j->pitch);
                        j->shots = mv_shots(j->plan, j->walk, ms(tok::motion_mvOpen), j->pins);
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
                                          pos >= s.plan->lines[(size_t)s.phrase].show + s.lag);
            if (!begun)
                mv_uncover(s, pos);
        }
        mv_push_from_ = push ? pos : -1;
        mv_late_line();
        MvTakes& e = mv_takes_[mv_takes_[0].stamp < mv_takes_[1].stamp ? 0 : 1];
        auto plan = std::make_shared<const MvPlan>(std::move(mv_job_->plan));
        if (mv_card_.job && mv_look(mv_card_style_).engine && mv_card_of(plan, pos, false) != mv_card_a(pos)) {
            mv_card_swap(now, pos);
            mv_card_key_.clear();
        }
        mv_plan_ = std::move(plan);
        e = MvTakes{mv_plan_, mv_job_->walk.landed, ms(tok::motion_mvOpen), mv_job_->gen, std::move(mv_job_->shots)};
        e.stamp = ++mv_takes_gen_;
        e.ground = mv_job_->ground;
        e.pins = std::move(mv_job_->pins);
        mv_next_at_ = -1;
        mv_plan_gen_++;
        mv_word_ = MvSlot{};
        mv_word_cue_ = -1;
        mv_cols_.clear();
        mv_words_ = mv_job_->w;
        mv_job_.reset();
        mv_fresh_ = mv_restyle_ = false;
        full_ = true;
        mv_page_set(now, std::max<int64_t>(0, pos));
        log_info("funeos: mv cues %s %zu at pos %lld\n", mv_style_word(mv_plan_->look->style), mv_plan_->cues.size(),
                 (long long)pos);
    }
    auto drawn_sides = [&](std::vector<int8_t>& pins, const std::shared_ptr<const MvPlan>& plan,
                           const std::vector<int8_t>& was) {
        pins.resize(plan->lines.size(), -1);
        for (const MvSlot& s : mv_slot_) {
            if (s.plan != plan || s.phrase < 0 || (size_t)s.phrase >= plan->lines.size())
                continue;
            size_t g = (size_t)s.phrase;
            const MvLine& head = plan->lines[g];
            if (head.part_first == s.phrase && (s.leave >= 0 || pos >= head.show + s.lag) &&
                mv_layout(*plan->look, head.layout).mirror.place >= MvPlace::Home)
                pins[g] = g < was.size() && was[g] >= 0 ? was[g] : (int8_t)s.mirror;
        }
    };
    if (mv_takes_job_ && mv_takes_job_->done.load(std::memory_order_acquire)) {
        MvTakesJob& j = *mv_takes_job_;
        MvTakes* e = nullptr;
        for (MvTakes& t : mv_takes_)
            e = t.plan && t.plan == mv_plan_ ? &t : e;
        if (e && j.plan == mv_plan_ && j.walk.landed == mv_walk_.landed && j.open == mv_card_open(mv_plan_.get()) &&
            j.gen == mv_gen_) {
            std::vector<MvTake> shots = std::move(j.shots);
            int64_t from = -1;
            if (mv_up_at_ < 0 && e->shown && e->ground == j.ground) {
                auto by = [](const MvTake& t, int64_t v) { return t.at < v; };
                auto cut = std::lower_bound(shots.begin(), shots.end(), pos, by);
                from = cut == shots.end() ? kNever : cut->at;
                auto keep = std::lower_bound(e->shots.begin(), e->shots.end(), from, by);
                std::vector<MvTake> both(e->shots.begin(), keep);
                both.insert(both.end(), cut, shots.end());
                shots = std::move(both);
            }
            std::vector<int8_t> ran = j.pins;
            drawn_sides(j.pins, j.plan, e->pins);
            log_info("funeos: mv takes %zu in %lld us at pos %lld from %lld\n", shots.size(), (long long)(j.ns / 1000),
                     (long long)pos, (long long)from);
            *e = MvTakes{j.plan, j.walk.landed, j.open, j.gen, std::move(shots)};
            e->stamp = ++mv_takes_gen_;
            e->ground = j.ground;
            e->again = ran != j.pins;
            e->pins = std::move(j.pins);
            mv_next_at_ = -1;
            mv_unlay(pos);
            full_ = true;
        }
        mv_takes_job_.reset();
    }
    for (MvTakes& e : mv_takes_)
        if (!mv_takes_job_ && mv_takes_due(e)) {
            e.again = false;
            auto j = std::make_shared<MvTakesJob>();
            j->plan = e.plan;
            j->walk = mv_walk_;
            j->open = mv_card_open(e.plan.get());
            j->gen = mv_gen_;
            j->ground = mv_key_;
            if (e.ground == mv_key_)
                j->pins = e.pins;
            drawn_sides(j->pins, e.plan, j->pins);
            mv_takes_job_ = j;
            log_info("funeos: mv takes job at pos %lld\n", (long long)pos);
            fonts_.post_ahead(
                [j] {
                    int64_t t0 = prof::mono_ns();
                    j->shots = mv_shots(*j->plan, j->walk, j->open, j->pins);
                    j->ns = prof::mono_ns() - t0;
                    j->done.store(true, std::memory_order_release);
                    return false;
                },
                0);
        }
    const MvLook* pl = mv_plan_ ? mv_plan_->look : nullptr;
    bool sprites = pl && (pl->n_sprites || mv_plan_->spot > 0);
    if (sprites && (!mv_sprites_ || mv_sprites_->look != pl))
        mv_sprites_start(*pl);
    else if (mv_sprites_ && !sprites)
        mv_sprites_.reset();
    bool soft = pl && (pl->blur_levels || mv_mono(*pl));
    if (soft && mv_g_ &&
        (!mv_blur_ || mv_blur_->key != mv_key_ || mv_blur_->look != pl || mv_blur_->g.owner_before(mv_g_) ||
         mv_g_.owner_before(mv_blur_->g))) {
        mv_blur_start(*pl);
    } else if (!soft && mv_blur_) {
        mv_blur_->stop.store(true, std::memory_order_release);
        mv_blur_.reset();
    }
    for (MvSlot& o : mv_slot_) {
        if (o.phrase < 0 || (o.plan == mv_plan_ && o.leave < 0))
            continue;
        int64_t gone = o.plan ? mv_off_in(o.plan, o.phrase, o.lag) + mv_out_in(o.plan, o.phrase, o.lag) : 0,
                last = o.leave_ms >= 0 ? o.leave_ms : o.plan ? mv_out(*o.plan, o.phrase) : 0;
        if (!o.plan || (o.leave >= 0 ? now >= o.leave + last : pos < 0 || pos >= gone)) {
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
    if (l.part + 1 < l.parts && !l.gap)
        for (size_t k = (size_t)i + 1; k < p.lines.size(); k++)
            if (!p.lines[k].blank) {
                if (p.lines[k].part == l.part + 1 && p.lines[k].layout == l.layout)
                    return mv_off_at(p, mv_tail(p.lines, (int)k));
                break;
            }
    if (l.gap || (size_t)i + 1 >= p.lines.size())
        return l.ms + l.sung;
    const MvLine& n = p.lines[(size_t)i + 1];
    const MvLayout& lay = mv_layout(*p.look, l.layout);
    int64_t lead = lay.leave_ms ? ms(lay.leave_ms) : mv_out(p, i),
            over = lay.clear_ms ? -ms(lay.clear_ms) : lay.apart || n.piece ? 0 : ms(tok::motion_mvOverlap);
    return n.blank ? n.ms : std::max(l.ms, n.ms + over - lead);
}

Saver::MvTime Saver::mv_time(const MvSlot& s) const
{
    MvTime t;
    if (s.page >= 0) {
        const MvPageRec& r = s.pages->recs[(size_t)s.page];
        t.from = r.from;
        t.show = t.ms = r.show;
        t.off = r.off;
        t.out = r.to - r.off;
        t.layout = s.pages->look->pages[r.page].rows[r.row].layout;
        return t;
    }
    const MvLine& l = s.plan->lines[(size_t)s.phrase];
    t.show = l.show;
    t.ms = l.ms;
    t.layout = l.layout;
    t.off = mv_off_in(s.plan, s.phrase, s.lag);
    t.out = s.leave >= 0 ? mv_out(*s.plan, s.phrase) : mv_out_in(s.plan, s.phrase, s.lag);
    t.from = (l.pair >= 0 && l.pair < s.phrase ? s.plan->lines[(size_t)l.pair].ms : l.show) + s.lag;
    if (s.cover_off >= 0 && s.cover_off < t.off) {
        t.off = s.cover_off;
        t.out = mv_out(*s.plan, s.phrase);
    }
    if (s.leave_ms >= 0) {
        t.off = t.show + s.lag + s.cut_e;
        t.out = s.leave_ms;
    }
    return t;
}

int64_t Saver::mv_age(const MvSlot& s, const MvTime& tm, int64_t pos, int64_t now)
{
    if (s.leave >= 0)
        pos = tm.show + s.lag + s.cut_e + (now - s.leave);
    int64_t e = pos - tm.show - s.lag - s.wait;
    return s.in_at < 0 ? e : s.in_pos >= 0 ? std::max(e, now - s.in_at) : e + s.lift;
}

std::pair<int64_t, int64_t> Saver::mv_end_in(const std::shared_ptr<const MvPlan>& p, int i, int64_t lag) const
{
    const std::vector<MvLine>& ls = p->lines;
    const MvLine& l = ls[(size_t)i];
    const MvLayout& ly = mv_layout(*p->look, l.layout);
    int64_t off = mv_off_at(*p, i) + lag, out = mv_out(*p, i);
    if (ly.n_pops && !((size_t)i + 1 < ls.size() && ls[(size_t)i + 1].piece)) {
        int last = std::max(i, l.pair) + (ly.fill || ly.kept ? l.part_last - i : 0);
        size_t n = (size_t)last + 1;
        while (n < ls.size() && ls[n].blank)
            n++;
        if (n < ls.size()) {
            const std::vector<MvTake>& t = mv_takes(p);
            int64_t cut = ls[n].ms, from = ls[(size_t)last].ms;
            if (int k = mv_take_of(p, cut); k >= 0 && t[(size_t)k].at > from &&
                                            cut - t[(size_t)k].at <= mv_cut_lead(*p->look, false))
                cut = t[(size_t)k].at;
            off = std::min(off, std::max(l.ms + lag, cut - out));
            return {off, std::clamp<int64_t>(cut - off, 0, out)};
        }
    }
    int64_t cut = mv_cut_in(p, i);
    return cut >= 0 && off + out > cut ? std::pair<int64_t, int64_t>{cut, 0} : std::pair<int64_t, int64_t>{off, out};
}

int64_t Saver::mv_off_in(const std::shared_ptr<const MvPlan>& p, int i, int64_t lag) const
{
    return mv_end_in(p, i, lag).first;
}

int64_t Saver::mv_out_in(const std::shared_ptr<const MvPlan>& p, int i, int64_t lag) const
{
    return mv_end_in(p, i, lag).second;
}

int64_t Saver::mv_cut_in(const std::shared_ptr<const MvPlan>& p, int i) const
{
    const MvPlan& q = *p;
    const MvLine& l = q.lines[(size_t)i];
    if ((size_t)i + 1 < q.lines.size() && q.lines[(size_t)i + 1].piece)
        return q.lines[(size_t)i + 1].ms;
    const MvLayout& ly = mv_layout(*q.look, l.layout);
    auto gap = [&] {
        if (!q.look->gap_read)
            return (int64_t)-1;
        const std::vector<MvTake>& g = mv_takes(p);
        int64_t off = mv_off_at(q, i);
        int k = mv_take_of(p, off);
        bool open = k >= 0 && g[(size_t)k].at == off &&
                    (g[(size_t)k].kind == MvScene::Gap || g[(size_t)k].kind == MvScene::Outro);
        return open ? std::max(off, l.carded) : (int64_t)-1;
    };
    int last = std::max(i, l.pair) + (ly.fill || ly.kept ? l.part_last - i : 0);
    auto b = std::upper_bound(q.blocks.begin(), q.blocks.end(), last,
                              [](int v, const MvBlock& x) { return v < x.line; });
    if (b == q.blocks.end() || !b->hard)
        return gap();
    const std::vector<MvTake>& t = mv_takes(p);
    int k = mv_take_of(p, b->ms);
    return k >= 0 && t[(size_t)k].block == (int)(b - q.blocks.begin()) ? std::max(t[(size_t)k].at, l.carded) : gap();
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
    return hard ? std::min({r.until, t[(size_t)k].end, t[(size_t)k + 1].at}) : r.until;
}

int Saver::mv_card_a(int64_t pos) const { return mv_card_of(mv_plan_, pos, mv_job_ != nullptr); }

int Saver::mv_card_of(const std::shared_ptr<const MvPlan>& plan, int64_t pos, bool job) const
{
    if (!plan || plan->first < 0)
        return job || mv_wide_ || pos <= 0 ? 256 : 0;
    const MvPlan& p = *plan;
    bool badge = mv_look(mv_card_style_).badge;
    int64_t out = ms(tok::motion_mvCardFade), first = badge ? p.titles_end : p.lines[(size_t)p.first].ms,
            tail = badge && p.titles_at >= 0 ? p.titles_at : mv_off_in(plan, p.last) + mv_out_in(plan, p.last);
    if (badge && tail - first < out)
        return 256;
    if (pos < tail)
        return 256 - alpha256(ratio(pos - first, out));
    return alpha256(ratio(pos - tail, out));
}

GlyphRun Saver::mv_run(const TextStyle& st, std::string_view t, Dir d, int west64, std::string_view line)
{
    GlyphRun r = fonts_.run(st, t, d);
    if (!west64)
        return r;
    if (line.empty())
        line = t;
    auto holds_word = [line](const char* at) {
        uint32_t c = 0;
        auto on = [&c] { return !mv_word(c) && (mark_cp(c) || !cjk_cp(c)); };
        for (const char *p = at, *e = line.data() + line.size(); p < e && on();)
            c = utf8_next(p, e);
        for (const char* p = at; !mv_word(c) && p > line.data();) {
            do
                p--;
            while (p > line.data() && ((unsigned char)*p & 0xC0) == 0x80);
            const char* q = p;
            c = utf8_next(q, line.data() + line.size());
            if (!on())
                break;
        }
        return mv_word(c);
    };
    bool text = false, word = false;
    int by = 0;
    auto q = r.g.begin();
    for (const char *p = t.data(), *e = p + t.size(); p < e;) {
        const char* at = p;
        uint32_t b = (uint32_t)(p - t.data()), c = utf8_next(p, e);
        if (!mark_cp(c)) {
            bool was = text;
            text = !cjk_cp(c);
            word = text && (was ? word : holds_word(at));
            by += was && word ? west64 : 0;
        }
        for (; q != r.g.end() && q->byte <= b; ++q)
            q->x64 += by;
    }
    r.width64 += by;
    return r;
}

bool Saver::mv_rows(const TextStyle& st, std::string_view s, int width, std::vector<MvRow>& out, bool words,
                    bool split, const std::function<int(const GlyphRun&, uint32_t)>& less, uint32_t from,
                    std::optional<Dir> base, std::string_view line, bool keep, int west64, bool* rough)
{
    out.clear();
    int64_t wide = (int64_t)width * 64;
    Dir d = base ? *base : base_dir(s);
    std::string_view text = line.empty() ? s : line;
    uint32_t off = (uint32_t)(s.data() - text.data());
    std::shared_ptr<const TextLayout> lv = mv_levels(text, d) ? fonts_.layout(st, text, d) : nullptr;
    west64 = d == Dir::Rtl ? 0 : west64;
    auto span = [&](uint32_t b, uint32_t e) { return mv_span(fonts_, st, *lv, off + b, off + e); };
    auto holds_run = [&](const GlyphRun& r, uint32_t b, int pad = 0) {
        return r.width64 + pad - (less ? 64 * less(r, b) : 0) <= wide;
    };
    auto row = [&](uint32_t b0, uint32_t b1) {
        std::string_view t = s.substr(b0, b1 - b0), k = stripped(t);
        uint32_t b = b0 + (uint32_t)(k.data() - t.data());
        out.push_back({b, lv ? span(b, b + (uint32_t)k.size()) : mv_run(st, k, d, west64, s)});
        return holds_run(out.back().run, out.back().b);
    };
    bool bidi = d == Dir::Rtl || (keep && mv_bidi(s)), spaced = bidi || mv_west(s),
         worded = words && !split && !bidi && spaced, joints = !split && !from && !spaced,
         halved = split && !from && !spaced && !lv, tight = false, whole_word = false;
    if (s.size() <= kBidiParaMax) {
        GlyphRun all = lv ? span(0, (uint32_t)s.size()) : mv_run(st, s, d, west64, s);
        bool whole = holds_run(all, 0);
        MvSeam how = MvSeam::Edge;
        uint32_t comma = 0;
        MvWays ways;
        uint32_t cut = whole && !split ? 0
                                       : mv_cut(s, words, split, from, worded ? &comma : nullptr, &how, bidi,
                                                joints || halved ? &ways : nullptr);
        MvSeam seam = MvSeam::Free;
        MvWays apart;
        const uint32_t own = halved ? mv_cut(s, words, false, 0, nullptr, &seam, bidi, &apart) : 0;
        const bool parted = own && seam == MvSeam::Edge;
        bool one = halved && !parted &&
                   std::none_of(std::begin(ways.at), std::end(ways.at), [](uint32_t b) { return b > 0; });
        if (whole && (!cut || one || (how != MvSeam::Edge && (spaced || how != MvSeam::Free)))) {
            out.push_back({0, std::move(all)});
            return true;
        }
        auto at = std::find_if(all.g.begin(), all.g.end(), [&](const GlyphRun::G& q) { return q.byte >= comma; });
        if (comma && comma != cut && 2 * (int64_t)(at == all.g.end() ? all.width64 : at->x64) >= wide) {
            bool fit = row(0, comma);
            fit = row(comma, (uint32_t)s.size()) && fit;
            if (fit)
                return fit;
            out.clear();
        }
        auto x_of = [&](uint32_t b) {
            auto g = std::find_if(all.g.begin(), all.g.end(), [&](const GlyphRun::G& q) { return q.byte >= b; });
            return (int64_t)(g == all.g.end() ? all.width64 : g->x64);
        };
        const bool ranked = halved || (joints && !lv && how <= MvSeam::Count);
        auto even = [&](uint32_t b, int most) {
            int64_t w = (int64_t)all.width64 + st.track64;
            return b && 100 * std::max(x_of(b), w - x_of(b)) <= most * w;
        };
        auto level = [&](MvJoint j) { return even(ways.at[(int)j], j == MvJoint::Lead ? 63 : 76); };
        const std::pair<MvJoint, int> order[] = {{MvJoint::Word, 63}, {MvJoint::Stem, 63}, {MvJoint::Word, 76},
                                                 {MvJoint::Lead, 63}, {MvJoint::Compound, 63}, {MvJoint::Stem, 76}};
        auto halves = [&](uint32_t b) {
            out.clear();
            bool first = row(0, b);
            return row(b, (uint32_t)s.size()) && first;
        };
        auto turns = [&](uint32_t b) {
            const char *y = s.data() + b, *z = s.data() + s.size();
            uint32_t before = 0, after = utf8_next(y, z);
            bool gap = false;
            for (uint32_t q = b; q > 0 && (!before || blank_cp(before));) {
                do
                    q--;
                while (q > 0 && ((unsigned char)s[q] & 0xC0) == 0x80);
                const char* x = s.data() + q;
                before = utf8_next(x, z);
                gap = gap || blank_cp(before);
            }
            return mv_word(before) && (gap ? mv_word(after) : !opens(after));
        };
        const bool spans = parted && even(own, 76);
        cut = spans ? own : cut;
        how = spans ? seam : how;
        const bool firm = spans || (halved && how == MvSeam::Edge &&
                                    (cut == ways.at[(int)MvJoint::Word] || cut == ways.at[(int)MvJoint::Stem]));
        whole_word = rough && ranked && !firm &&
                     std::any_of(std::begin(order), std::end(order), [&](const auto& q) { return level(q.first); });
        for (auto [j, most] : order)
            if (ranked && !spans && !(firm && j > MvJoint::Stem) && even(ways.at[(int)j], most) &&
                halves(ways.at[(int)j]))
                return true;
        if (ranked && !firm && even(ways.led, 75) && halves(ways.led))
            return true;
        if (ranked && !firm && level(MvJoint::Compound) && halves(ways.at[(int)MvJoint::Compound]))
            return true;
        if (!ranked && ways.led && !lv && turns(cut) && level(MvJoint::Word) && halves(ways.at[(int)MvJoint::Word]))
            return true;
        tight = whole_word && halves(cut);
        if (tight)
            *rough = true;
        if (tight && halved)
            return false;
        out.clear();
        bool fit = !tight && row(0, cut);
        fit = fit && row(cut, (uint32_t)s.size());
        if (fit && rough && *rough && ranked && !firm)
            return false;
        if (fit)
            return how == MvSeam::Edge || (how == MvSeam::Run && spaced && mv_drawn_out(s, cut)) ||
                   (how <= MvSeam::Run && !(worded || bidi || (split && spaced)));
        if (spans && rough) {
            *rough = true;
            return false;
        }
        if (!tight && ways.led && !lv && halves(ways.led))
            return true;
        out.clear();
    }
    std::vector<std::pair<uint32_t, int>> at;
    std::vector<uint32_t> any, edge, kin, run, tail, poor, pause, inner, led;
    std::vector<MvJoint> joint;
    bool loose = false;
    auto greedy = [&](bool ranks) {
        bool fit = true;
        loose = false;
        out.clear();
        for (std::string_view piece : bidi_pieces(s)) {
            uint32_t p0 = (uint32_t)(piece.data() - s.data()), pe = p0 + (uint32_t)piece.size();
            GlyphRun all = lv ? span(p0, pe) : mv_run(st, piece, d, west64, s);
            at.clear();
            for (const GlyphRun::G& q : all.g)
                at.push_back({p0 + q.byte, q.x64});
            std::sort(at.begin(), at.end());
            auto x_at = [&](uint32_t b) {
                auto it = std::lower_bound(at.begin(), at.end(), std::pair<uint32_t, int>{b, INT32_MIN});
                return it == at.end() ? all.width64 : it->second;
            };
            auto holds = [&](uint32_t b0, uint32_t b) {
                std::string_view t = s.substr(b0, b - b0), k = stripped(t);
                uint32_t kb = b0 + (uint32_t)(k.data() - t.data()), kz = kb + (uint32_t)k.size();
                bool fw = d != Dir::Rtl && kz + 3 <= b && s.compare(b - 3, 3, "\xE3\x80\x80") == 0;
                uint32_t e = d == Dir::Rtl || fw ? kz : b;
                int pad = fw ? fonts_.width64(st, " ") : 0;
                if (lv)
                    return less ? holds_run(span(kb, e), kb, pad)
                                : fonts_.span64(st, *lv, off + kb, off + e) + pad <= wide;
                if (!bidi && !less)
                    return x_at(e) - x_at(b0) + pad <= wide;
                if (!bidi) {
                    int x0 = x_at(b0);
                    GlyphRun part;
                    part.width64 = x_at(e) - x0;
                    for (const GlyphRun::G& q : all.g)
                        if (p0 + q.byte >= b0 && p0 + q.byte < e) {
                            part.g.push_back(q);
                            part.g.back().byte = p0 + q.byte - b0;
                            part.g.back().x64 -= x0;
                        }
                    return holds_run(part, b0, pad);
                }
                return fonts_.run(st, s.substr(kb, e - kb), d).width64 + pad <= wide;
            };
            for (uint32_t b0 = p0; b0 < pe;) {
                any.clear();
                edge.clear();
                kin.clear();
                joint.clear();
                led.clear();
                run.clear();
                tail.clear();
                poor.clear();
                pause.clear();
                inner.clear();
                MvPast past;
                const uint32_t &prev = past.prev, &back = past.back;
                uint32_t script = 0, next = 0, ink = 0;
                int inks = 0;
                bool open = mv_quoted(s, b0);
                for (const char *p = s.data() + b0, *e = s.data() + pe; p <= e;) {
                    uint32_t b = (uint32_t)(p - s.data());
                    if (p == e) {
                        any.push_back(b);
                        edge.push_back(b);
                        kin.push_back(b);
                        joint.push_back(MvJoint::Word);
                        break;
                    }
                    uint32_t c = utf8_next(p, e);
                    c = mv_quote(c, prev, p, e, open);
                    if (b > b0 && !blank_cp(c) && !mark_cp(c)) {
                        any.push_back(b);
                        MvSeam t = mv_seam(back, past.letter(), c, p, e);
                        if (t != MvSeam::Count)
                            (t == MvSeam::Free ? kin : t == MvSeam::Run ? run : poor).push_back(b);
                        if (t == MvSeam::Free)
                            joint.push_back(ranks ? mv_joint(past, c, p, e, inks) : MvJoint::Inside);
                        if (t == MvSeam::Tail)
                            tail.push_back(b);
                        if (bidi && !from && mv_glyph_cut(prev, c))
                            inner.push_back(b);
                        bool on = mv_break(back, script, past.letter(), c, words, split, bidi);
                        if (on && ranks && mv_word(prev) && mv_led(c, p, e)) {
                            led.push_back(b);
                            on = false;
                        }
                        if (on || (from && b >= from && mv_glyph_cut(prev, c))) {
                            edge.push_back(b);
                            if (worded && pause_cp(ink))
                                pause.push_back(b);
                        }
                    }
                    if (b == b0)
                        next = (uint32_t)(p - s.data());
                    if (mark_cp(c))
                        continue;
                    past.step(c);
                    inks += !blank_cp(c);
                    script = mv_base(script, c);
                    ink = pause_ink(s, b, c, ink);
                }
                auto in = std::partition_point(any.begin(), any.end(), [&](uint32_t b) { return holds(b0, b); });
                uint32_t b1 = std::max(next, b0 + 1);
                bool edged = false;
                if (in != any.begin()) {
                    b1 = *(in - 1);
                    auto e = std::upper_bound(edge.begin(), edge.end(), b1);
                    auto m = std::upper_bound(pause.begin(), pause.end(), b1);
                    edged = e != edge.begin();
                    if (in != any.end() && m != pause.begin() && 2 * (int64_t)(x_at(*(m - 1)) - x_at(b0)) >= wide)
                        b1 = *(m - 1);
                    else if (edged)
                        b1 = *(e - 1);
                    else if (auto g = std::upper_bound(inner.begin(), inner.end(), b1); g != inner.begin()) {
                        b1 = *(g - 1);
                        edged = true;
                    } else if (auto k = std::upper_bound(kin.begin(), kin.end(), b1); k != kin.begin()) {
                        size_t n = (size_t)(k - kin.begin()), at_k = n - 1;
                        int64_t end = x_at(pe), rest = end - x_at(kin[at_k]),
                                fill = std::max<int64_t>(1, x_at(kin[at_k]) - x_at(b0));
                        bool ends = ranks && !tight && holds(kin[at_k], pe);
                        for (size_t i = ranks ? n - 1 : 0; i-- > 0;) {
                            int64_t x = x_at(kin[i]);
                            bool room = tight  ? 2 * (x - x_at(b0)) >= wide
                                        : ends ? holds(kin[i], pe)
                                               : (end - x + fill - 1) / fill <= (rest + fill - 1) / fill;
                            if (!room || (!tight && 5 * (x - x_at(b0)) < 3 * fill))
                                break;
                            if (joint[i] < joint[at_k])
                                at_k = i;
                        }
                        auto w = std::upper_bound(led.begin(), led.end(), kin[n - 1]);
                        bool word = joint[at_k] != MvJoint::Inside || w != led.begin();
                        b1 = kin[at_k];
                        if (joint[at_k] == MvJoint::Inside && word) {
                            size_t i = (size_t)(std::upper_bound(kin.begin(), kin.end(), *(w - 1)) - kin.begin()),
                                   e = std::min(n, i + 3);
                            while (i < e && joint[i] != MvJoint::Word)
                                i++;
                            b1 = i < e ? kin[i] : *(w - 1);
                        }
                        loose = loose || !word;
                    } else if (auto r = std::upper_bound(run.begin(), run.end(), b1); r != run.begin()) {
                        b1 = *(r - 1);
                        edged = spaced && mv_drawn_out(s, b1);
                    } else if (auto t = std::upper_bound(tail.begin(), tail.end(), b1); t != tail.begin())
                        b1 = *(t - 1);
                }
                bool bad = split || worded || bidi || std::binary_search(poor.begin(), poor.end(), b1);
                fit = row(b0, b1) && (edged || !bad) && fit;
                b0 = b1;
                while (b0 < pe && (unsigned char)s[b0] <= ' ')
                    b0++;
            }
        }
        return fit;
    };
    bool fit = greedy(joints);
    if (joints && !tight && out.size() > 2) {
        std::vector<MvRow> ranked = std::move(out);
        bool held = fit, torn = loose;
        fit = greedy(false);
        if (ranked.size() <= out.size()) {
            out = std::move(ranked);
            fit = held;
            loose = torn;
        }
    }
    bool few = rough && joints && !lv && mv_inks(s) <= kMvFewInks;
    if (!loose || (!few && (!whole_word || (!tight && out.size() != 2))))
        return fit;
    *rough = true;
    return false;
}

GlyphRun Saver::mv_dots(const TextStyle& st, std::string_view t, int width, std::string_view tail, uint32_t* kept,
                        Dir d, int west64)
{
    std::vector<uint32_t> at;
    for (const char *p = t.data(), *e = p + t.size(); p < e;) {
        uint32_t b = (uint32_t)(p - t.data()), c = utf8_next(p, e);
        if (b > 0 && !blank_cp(c) && !mark_cp(c))
            at.push_back(b);
    }
    auto dots = [&](uint32_t b) { return std::string(stripped(t.substr(0, b))) + "…" + std::string(tail); };
    auto in = std::partition_point(at.begin(), at.end(), [&](uint32_t b) {
        return mv_run(st, dots(b), d, west64).width64 <= (int64_t)width * 64;
    });
    uint32_t b = in == at.begin() ? 0 : *(in - 1);
    if (kept)
        *kept = b;
    return mv_run(st, dots(b), d, west64);
}

void Saver::mv_glyph_reach(Weight wt, bool serif, int cls, int p, int& up, int& dn)
{
    up = -fonts_.ascent(p);
    dn = fonts_.descent(p);
    if (cls != 1 && cls != 2)
        return;
    uint32_t key = (uint32_t)p << 8 | (uint32_t)wt << 2 | (uint32_t)serif << 1 | (uint32_t)(cls == 2);
    auto it = mv_reach_.find(key);
    if (it == mv_reach_.end()) {
        TextStyle t{wt, p, 0, Case::Mixed, false, serif};
        std::pair<int, int> r{up, dn};
        auto edge = [&](const char* s, bool top) {
            GlyphRun run = fonts_.run(t, s, Dir::Auto);
            Rect b;
            if (!run.g.empty() && fonts_.glyph_box(run.g[0].face, p, (int)run.g[0].gid, b) && !b.empty())
                (top ? r.first : r.second) = top ? b.y0 : b.y1;
        };
        edge(cls == 2 ? "永" : "d", true);
        edge(cls == 2 ? "永" : "p", false);
        it = mv_reach_.emplace(key, r).first;
    }
    up = it->second.first;
    dn = it->second.second;
}

std::vector<fx> Saver::mv_sizes(bool big, size_t& nbig, size_t& cols, fx g)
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
    for (fx z = tok::mvSub; to_px(fx_mul(z, g)) > fx_mul(tok::minTextPx, g);) {
        z -= tok::mvStep;
        sizes.push_back(z);
    }
    return sizes;
}

std::vector<Saver::MvTry> Saver::mv_ladder(const MvLook& look, const MvLayout& lay, MvKind kind, bool latin, int set,
                                           bool lgc)
{
    std::vector<MvTry> out;
    if (mv_duo(lay)) {
        if (set == 0)
            out.push_back({lay.size, kOne, false, true});
        return out;
    }
    fx g = set == 1 ? kMvF : kOne;
    if (!look.engine) {
        size_t nbig = 0, cols = 0;
        std::vector<fx> sizes = set == 2 ? std::vector<fx>{} : mv_sizes(kind == MvKind::Big, nbig, cols, g);
        for (size_t k = 0; k < sizes.size(); k++)
            out.push_back({sizes[k], g, k < nbig || lgc, k < cols});
        return out;
    }
    bool capped = kind == MvKind::Big || (lay.lines > 1 && lgc);
    fx floor = mv_least(lay, latin);
    for (fx z = lay.size; set != 2 && z > floor; z -= tok::mvStep)
        out.push_back({z, g, capped, true});
    if (set != 2 && floor > tok::mvSub)
        out.push_back({floor, g, capped, true});
    for (fx z = floor - tok::mvStep; set != 0 && z > tok::mvSub; z -= tok::mvStep)
        out.push_back({z, g, capped, true});
    if (set != 2)
        out.push_back({tok::mvSub, g, false, true});
    for (fx z = tok::mvSub - tok::mvStep / 2; set == 1 && 5 * z >= 4 * tok::mvSub; z -= tok::mvStep / 2)
        out.push_back({z, g, false, false, true});
    return out;
}

Saver::MvReach Saver::mv_travel(const MvLayout& lay, int p, int w, int h, int64_t moved, int lp, int lw, int lo,
                                int ox, int oy, int least)
{
    MvReach r;
    auto em = [](fx v, int q) { return std::max(0, fx_round(fx_mul(v, fx_int(q)))); };
    int slide = lay.offset_em > 0 ? em(lay.offset_em, p) : 0;
    uint8_t sides = lay.sides & 15 ? lay.sides : 4;
    int64_t span = std::max<int64_t>(1, ms(lay.drift_ms)),
            at = std::clamp<int64_t>(moved - ms(lay.move_ms), 0, span);
    int dx = lay.drift_ms ? fx_round(fx_mul(lay.drift_em, fx_int(p))) : 0,
        dy = lay.drift_ms ? fx_round(fx_mul(lay.drift_y_em, fx_int(p))) : 0;
    auto side = [&](int d, int s0) {
        int dd = std::max(0, d);
        return dd && s0 ? std::max(dd, s0 + (int)((int64_t)dd * at / span)) : std::max(dd, s0);
    };
    r.dl = std::max(0, -dx);
    r.dr = std::max(0, dx);
    r.dt = std::max(0, -dy);
    r.db = std::max(0, dy);
    r.l = side(-dx, sides & 2 ? slide : 0);
    r.r = side(dx, sides & 1 ? slide : 0);
    r.t = side(-dy, sides & 8 ? slide : 0);
    r.b = side(dy, sides & 4 ? slide : 0);
    if (lay.n_keys && lay.keys) {
        fx x0 = 0, x1 = 0, y0 = 0, y1 = 0;
        for (uint8_t k = 0; k < lay.n_keys; k++) {
            x0 = std::min(x0, lay.keys[k].dx);
            x1 = std::max(x1, lay.keys[k].dx);
            y0 = std::min(y0, lay.keys[k].dy);
            y1 = std::max(y1, lay.keys[k].dy);
        }
        if (lay.key_up) {
            fx up = y0;
            y0 = std::min(y0, -y1);
            y1 = std::max(y1, -up);
        }
        r.l += em(-x0, p);
        r.r += em(x1, p);
        r.t += em(-y0, p);
        r.b += em(y1, p);
    }
    const MvBox& bx = lay.box;
    fx quarter = kOne / 4;
    int lead = em(bx.lead, p), field = mv_fit(kPortraitW - 2 * px(tok::saverBottomMargin)),
        disc = std::max(least, mv_disc(ox >= 0 ? std::max(ox, w - ox) : w / 2.0,
                                       oy >= 0 ? std::max(oy, h - oy) : h / 2.0, p, bx)),
        bar = bx.min_w ? w + em(bx.w, p) - p : em(bx.w, p), cl = 0, ct = 0, cr = 0, cb = 0;
    if (bx.kind == MvBoxKind::Under && bx.pad) {
        r.held = bx.lead >= quarter && bx.tail >= quarter && bx.pad >= quarter;
        cl = lead;
        cr = em(bx.tail, p);
        ct = cb = em(bx.pad, p);
    } else if (bx.kind == MvBoxKind::Cell && bx.pad) {
        r.held = bx.pad >= quarter;
        cl = cr = ct = cb = em(bx.pad, p);
    } else if (bx.kind == MvBoxKind::Pill) {
        r.held = bx.lead >= quarter && em(bx.w, p) - h >= p / 2 && w + 2 * lead <= field;
        cl = cr = lead;
        ct = cb = std::max(0, (em(bx.w, p) - h) / 2);
    } else if (bx.kind == MvBoxKind::Disc) {
        r.held = bx.lead >= quarter && disc <= kMvFitW;
        cl = std::max(0, ox >= 0 ? disc / 2 - ox : (disc - w) / 2);
        cr = std::max(0, ox >= 0 ? disc - disc / 2 - (w - ox) : (disc - w) / 2);
        ct = std::max(0, oy >= 0 ? disc / 2 - oy : (disc - h) / 2);
        cb = std::max(0, oy >= 0 ? disc - disc / 2 - (h - oy) : (disc - h) / 2);
    } else if (bx.kind == MvBoxKind::Bar) {
        r.held = bar >= w + p / 2 && ((bx.lead >= quarter && bx.tail >= quarter) || bx.pad >= quarter);
        cl = cr = std::max(0, (std::max(bar, em(bx.w, p)) - w) / 2);
        ct = bx.pad ? em(bx.pad, p) : lead;
        cb = bx.pad ? em(bx.pad, p) : em(bx.tail, p);
    }
    if (!r.held)
        cl = ct = cr = cb = 0;
    int bw = w + cl + cr, bh = h + ct + cb, ax = 0, ay = 0;
    if (lay.pop_ms) {
        fx z = mv_pop_peak(lay);
        ax = em((z - kOne) / 2, bw);
        ay = em((z - kOne) / 2, bh);
    } else if (lay.pop > kOne) {
        ax = ay = em((lay.pop - kOne) / 2, p);
    }
    if (lay.reveal == 3) {
        ax += em(kOne / 20, p);
        ay += em(kOne / 20, p);
    }
    r.l += ax + cl;
    r.r += ax + cr;
    r.t += ay + ct;
    r.b += ay + cb;
    if (lay.leave_ms && lay.leave_em > 0)
        r.t += em(lay.leave_em, p);
    if (lay.glitch && lay.glitch_em > 0 && lp > p) {
        int gl = em(lay.glitch_em, lp);
        r.l += std::max(0, gl - lo);
        r.r += std::max(0, gl - std::max(0, w - lo - lw));
    }
    return r;
}

int Saver::mv_tall(const MvLook& look, const MvLine& l, const Words& w, int32_t wide64, const std::vector<int>& pitch,
                   int* low, MvHome* f, const MvTry* at, bool r0_walk)
{
    *low = 0;
    if (l.blank || l.main < 0 || l.kind == MvKind::Vert)
        return 0;
    const MvLayout* lay = &mv_layout(look, l.layout);
    int m = px(tok::saverBottomMargin), width = mv_fit(kPortraitW - 2 * m), mf = mv_fit(m);
    auto pitch_of = [&](int p) { return pitch[(size_t)p]; };
    auto span_at = [&](fx g) {
        int span = mv_fit(kPortraitH - 2 * m);
        if (!look.engine || !look.badge)
            return span;
        double top = 0, high = 0;
        mv_badge_band(top, high, kOne, kMvFitH, mf);
        int y0 = (int)top, y1 = (int)(top + high), clear = mv_px(lay->size, g) * 85 / 100;
        return std::min(span, y0 + y1 < kMvFitH ? kMvFitH - mf - y1 - clear : y0 - clear - mf);
    };
    std::string_view t = w.line(l.main);
    if (l.kind == MvKind::Lead) {
        std::string_view lh, rest;
        bool head = lead_head(t, false, lh, rest);
        rest = stripped(rest);
        int units = 0;
        for (uint32_t b = 0; b < rest.size(); b = cluster_end(rest, b))
            units++;
        int es = mv_px(tok::mvSub, kOne), el = mv_px(lay->lead, kOne),
            step = std::max(1, es + fx_round(fx_mul(lay->pitch ? lay->pitch - kOne : tok::mvVertTrack, fx_int(es)))),
            top = head ? el + fx_round(fx_mul(lay->lead_gap, fx_int(el))) : 0;
        if (units < 2 * std::max(0, (span_at(kOne) - top) / step))
            return 0;
    }
    const MvLayout* fl = lay;
    MvKind kind = l.kind;
    if (kind == MvKind::Lead && lay->fallback != kMvNone) {
        fl = &mv_layout(look, lay->fallback);
        kind = mv_kind(fl->form);
    }
    bool lgc = mv_west(t), latin = lgc || !mv_cjk(t), subbed = !mv_sub(w, l).text.empty();
    int rows_max = mv_rows_cap(look, *fl), lyric = mv_px(tok::mvLyric, kMvF);
    fx grow = fl->widen_long && l.hold >= ms(fl->widen_after_ms) ? fl->widen_long : fl->widen;
    int across = kind == MvKind::Small && grow ? (int)((int64_t)width * kOne / (kOne + grow)) : width;
    if (look.engine && kind == MvKind::Big && fl->part[0].place == MvPlace::Edge)
        across = kMvFitW;
    if (look.engine && fl->wrap)
        across = std::min(across, fx_round(fx_mul(fl->wrap, fx_int(mv_px(fl->size, kOne)))));
    struct Est {
        int at = -1, rows = 0, tall = 0, wide = 0, high = 0, em = 0;
        MvTry t;
    };
    const MvPart& pp = lay->part[lay->stack ? l.part % lay->parts : std::min<int>(l.part, lay->parts - 1)];
    Rect win;
    int wk = 0;
    Rect frame = mv_part_frame(look, l.layout, pp, win, wk);
    bool boxed = !frame.empty() && fl->own_y;
    auto walk = [&](const std::vector<MvTry>& list, int wide, bool cand) {
        Est e;
        bool fr = cand && boxed;
        for (size_t k = 0; k < list.size(); k++) {
            fx g = list[k].g;
            int p = mv_px(list[k].z, g), sub = subbed ? pitch_of(mv_px(tok::mvSub, g)) : 0,
                high = fr ? std::min(span_at(g), mv_fit(frame.y1 - frame.y0)) : span_at(g),
                room = high - sub,
                band = look.engine ? room : fx_round(fx_mul(tok::mvBigBand, fx_int(kMvFitH))) - sub,
                rp = pitch_of(p) + (l.ruby >= 0 ? pitch_of(ruby_px(p, g)) : 0);
            if (look.engine && fl->rows_h)
                band = std::min(band, fx_round(fx_mul(fl->rows_h, fx_int(kMvFitH))) - (cand ? sub : 0));
            int64_t w64 = (int64_t)wide64 * p / std::max(1, lyric),
                    row = (int64_t)(fr ? std::min(wide, mv_fit(frame.x1 - frame.x0)) : wide) * 64;
            int64_t n = std::max<int64_t>(1, (w64 + row - 1) / row);
            int rows = (int)(n > 1 && (w64 - (n - 1) * row) * 5 > row * 4 ? n + 1 : n),
                ew = (int)(std::min<int64_t>(std::max<int64_t>(0, w64) / n, row) / 64);
            MvReach tr = mv_travel(*fl, p, ew, rows * rp, mv_moved(look, *fl, l));
            if (look.engine && pp.place == MvPlace::Edge) {
                tr.l = tr.r = 0;
                if (pp.ay == 0 || pp.ay == kOne)
                    tr.t = tr.b = 0;
            }
            int fw = tr.held || (look.engine && fl->balance) ? kMvFitW
                     : look.engine && fl->margin             ? mv_fit(kPortraitW - 2 * px(fl->margin))
                                                             : width,
                fh = tr.held ? kMvFitH : high;
            int ink = (int)(std::min<int64_t>(std::max<int64_t>(0, w64), row) / 64);
            bool clear = !cand || (ew + tr.l + tr.r <= fw && rows * rp + sub + tr.t + tr.b <= fh);
            if (clear && rows * rp <= mv_roof(look, kind, lgc, list[k].capped, cand && fl->rows_h, rows, rows_max,
                                              rows * rp, band, room))
                return Est{(int)k, rows, rows * rp + sub + tr.t + tr.b, ink, rows * rp + sub, p, list[k]};
            if (k + 1 == list.size()) {
                e.rows = std::min(rows, std::max(1, room / std::max(1, rp)));
                e.tall = e.rows * rp + sub + tr.t + tr.b;
                e.wide = ink;
                e.high = e.rows * rp + sub;
                e.em = p;
                e.t = list[k];
            }
        }
        return e;
    };
    if (at) {
        std::vector<MvTry> one{*at};
        Est c = walk(one, across, !r0_walk);
        if (kind == MvKind::Small && c.rows > 2 && across < width)
            c = walk(one, width, !r0_walk);
        if (c.at < 0)
            return 0;
        f->at = f->r0 = c.t;
        f->w = c.wide;
        f->h = c.high;
        f->em = c.em;
        f->rows = c.rows;
        return c.tall;
    }
    std::vector<MvTry> r0 = mv_ladder(look, *lay, l.kind, latin, 0, lgc), up;
    Est e = walk(r0, across, false);
    if (kind == MvKind::Small && e.rows > 2 && across < width)
        e = walk(r0, width, false);
    int p0 = mv_px(r0[e.at >= 0 ? (size_t)e.at : r0.size() - 1].z, kOne);
    bool capped = e.at >= 0 && r0[(size_t)e.at].capped;
    for (int set = kMvF != kOne ? 1 : 2; set <= 2; set++)
        for (const MvTry& c : mv_ladder(look, *fl, fl == lay ? l.kind : kind, latin, fl != lay && set == 2 ? 3 : set,
                                        lgc))
            if (!c.near && mv_px(c.z, c.g) > p0 && (c.capped || !capped))
                up.push_back(c);
    std::stable_sort(up.begin(), up.end(), [](const MvTry& a, const MvTry& b) {
        return a.capped != b.capped ? a.capped : mv_px(a.z, a.g) > mv_px(b.z, b.g);
    });
    Est c = walk(up, across, true);
    if (kind == MvKind::Small && c.rows > 2 && across < width)
        c = walk(up, width, true);
    int tall = c.at >= 0 ? c.tall : e.tall;
    *low = tall;
    if (f) {
        const Est& u = c.at >= 0 ? c : e;
        f->at = u.t;
        f->r0 = e.t;
        f->w = u.wide;
        f->h = u.high;
        f->em = u.em;
        f->rows = u.rows;
    }
    return tall;
}

bool Saver::mv_home_fit(const MvLook& look, const MvLine& l, const Words& w, int32_t wide64,
                        const std::vector<int>& pitch, const MvTry* at, MvHome& f, bool r0_walk)
{
    f = MvHome{};
    if (l.blank || l.main < 0 || !look.engine || l.kind == MvKind::Lead)
        return false;
    const MvLayout* lay = &mv_layout(look, l.layout);
    Rect win;
    int wk = 0, m = px(tok::saverBottomMargin), bw = 0, bh = 0;
    Rect frame = mv_part_frame(look, l.layout,
                               lay->part[lay->stack ? l.part % lay->parts : std::min<int>(l.part, lay->parts - 1)],
                               win, wk);
    if (wk == 1 || wk >= 3)
        return false;
    auto mul = [](fx v, int q) { return fx_round(fx_mul(v, fx_int(q))); };
    MvLine o = l;
    MvReach rb;
    if (o.kind == MvKind::Vert) {
        std::string_view t = w.line(l.main), sub = mv_sub(w, l).text;
        bool latin = mv_west(t) || !mv_cjk(t), open = false;
        int units = 0, subs = 0, gaps = 0;
        for (const char *c = t.data(), *e = c + t.size(); c < e;) {
            uint32_t cp = utf8_next(c, e);
            gaps += open && units && !blank_cp(cp);
            units += !blank_cp(cp);
            open = blank_cp(cp);
        }
        for (const char *c = sub.data(), *e = c + sub.size(); c < e;)
            subs += !blank_cp(utf8_next(c, e));
        const MvBox& bx = lay->box;
        int over = lay->rules ? 2 * mv_dim(tok::mvRuleOver) : 0, cw = 0, ch = 0, cut = 0, ox = 0, sl = 0;
        auto col = [&](const MvTry& c) {
            int p = mv_px(c.z, c.g), adv = p + mul(lay->pitch ? lay->pitch - kOne : tok::mvVertTrack, p),
                colp = mul(lay->line_pitch ? lay->line_pitch : tok::mvBlockX, p),
                cap = mv_fit(kPortraitH - 2 * m) - over,
                pads = bx.kind == MvBoxKind::Bar ? mul(bx.lead, p) + mul(bx.tail, p) : 0, sp = mv_px(tok::mvSub, c.g),
                sadv = sp + mul(lay->pitch ? lay->pitch - kOne : tok::mvVertTrack, sp);
            if (lay->tall)
                cap = std::min(cap, mul(lay->tall, p));
            if (!frame.empty())
                cap = std::min(cap, mv_fit(frame.y1 - frame.y0) - over - pads);
            int cols = lay->cols                        ? std::max((units + 4) / 5, gaps + 1)
                       : units * adv - (adv - p) <= cap ? 1
                                                        : 2,
                slen = subs * sadv - (sadv - sp),
                subw = !subs ? 0 : slen <= mv_fit(kPortraitH - 2 * m) ? sp : sp + pitch[(size_t)sp],
                band = l.ruby >= 0 ? ruby_band(p, c.g) : 0, mw = p + (cols - 1) * colp,
                rule = lay->rules ? mv_dim(tok::mvRuleGap) + std::max(1, fx_round(tok::mvRule)) : 0,
                left = rule + (cols > 1 ? band : 0) + (subw ? subw + pitch[(size_t)p] - p : 0);
            ch = (lay->cols ? std::min(units, 5) : cols == 1 ? units : (units + 1) / 2) * adv - (adv - p);
            sl = !subs ? 0 : slen <= mv_fit(kPortraitH - 2 * m) ? slen : (subs + 1) / 2 * sadv - (sadv - sp);
            cut = cols > 1 && !lay->cols ? std::max(4 * p, std::min(8 * p, units * adv * 26 / 100)) : 0;
            cw = left + mw + band + rule;
            ox = left + mw / 2;
            bool ok = ch <= cap && cw + (l.pair >= 0 ? colp : 0) <= mv_fit(kPortraitW - 2 * m) &&
                      (frame.empty() || cw <= mv_fit(frame.x1 - frame.x0)) &&
                      !(lay->single && cols > 1 && c.z > lay->min_size) && (!lay->cols || cols <= lay->cols);
            if (mv_duo(*lay)) {
                ch = std::max(ch, sl);
                ox = cw / 2;
                ok = ok && mv_disc(cw - ox, ch - ch / 2, p, bx) <= mul(bx.w, p);
            }
            return ok;
        };
        bool found = false;
        if (at) {
            found = col(*at);
            f.at = f.r0 = *at;
        } else {
            std::vector<MvTry> r0 = mv_ladder(look, *lay, MvKind::Vert, latin, 0, false), up;
            for (size_t k = 0; !found && k < r0.size(); k++)
                if (col(r0[k])) {
                    found = true;
                    f.at = f.r0 = r0[k];
                }
            for (int set = kMvF != kOne ? 1 : 2; found && set <= 2; set++)
                for (const MvTry& c : mv_ladder(look, *lay, MvKind::Vert, latin, set, false))
                    if (!c.near && mv_px(c.z, c.g) > mv_px(f.r0.z, f.r0.g))
                        up.push_back(c);
            std::stable_sort(up.begin(), up.end(),
                             [](const MvTry& a, const MvTry& b) { return mv_px(a.z, a.g) > mv_px(b.z, b.g); });
            for (const MvTry& c : up)
                if (col(c)) {
                    f.at = c;
                    break;
                }
        }
        if (found) {
            col(f.at);
            ch += cut;
            int em = mv_px(f.at.z, f.at.g), thick = std::max(1, mul(bx.w, em));
            f.w = bw = cw;
            f.h = bh = ch;
            f.em = em;
            f.ox = ox;
            f.oy = ch / 2;
            if (bx.kind == MvBoxKind::Disc) {
                f.d = mv_disc(std::max(ox, cw - ox), std::max(ch, sl) - ch / 2, em, bx);
                bw = bh = std::min(kPortraitW, f.d);
            } else if (bx.kind == MvBoxKind::Bar && bx.min_w) {
                bw = std::max(thick, cw + thick - em);
                bh = std::max(mul(bx.min_w, kPortraitH), ch + mul(bx.lead, em) + mul(bx.tail, em));
            } else if (bx.kind == MvBoxKind::Bar) {
                bw = std::max(cw, thick);
                bh = ch + (bx.pad ? 2 * mul(bx.pad, em) : mul(bx.lead, em) + mul(bx.tail, em));
            } else if (bx.kind == MvBoxKind::Beads && lay->stars < look.n_sprites) {
                int bead = std::max(3, mv_dim(fx_mul(look.sprites[lay->stars].size, f.at.g))) + 2 - em;
                bw += std::max(0, bead);
                bh += std::max(0, bead);
            }
            MvLayout bare = *lay;
            bare.box = MvBox{};
            rb = mv_travel(bare, em, bw, bh, mv_moved(look, bare, l));
        } else if (at || lay->fallback == kMvNone) {
            return false;
        } else {
            o.layout = lay->fallback;
            lay = &mv_layout(look, o.layout);
            o.kind = mv_kind(lay->form);
        }
    }
    if (o.kind != MvKind::Vert) {
        int low = 0;
        if (!mv_tall(look, o, w, wide64, pitch, &low, &f, at, r0_walk) && at)
            return false;
    }
    if (f.w <= 0 || f.h <= 0 || lay->part[0].place < MvPlace::Home)
        return false;
    const MvBox& box = lay->box;
    int rim = lay->margin ? px(lay->margin) : m;
    f.layout = o.layout;
    f.ex = lay->form == MvForm::Row || lay->form == MvForm::BigRow ? mv_px(f.at.z, kOne) : f.em;
    f.pitch = (lay->line_pitch ? mul(lay->line_pitch, f.em) : pitch[(size_t)f.em]) +
              (o.kind != MvKind::Vert && l.ruby >= 0 ? pitch[(size_t)ruby_px(f.em, f.at.g)] : 0);
    if (o.kind != MvKind::Vert) {
        f.ox = f.w / 2;
        f.oy = mv_duo(*lay) ? f.h / 2 : ((f.rows - 1) * f.pitch + pitch[(size_t)f.em]) / 2;
        if (box.kind == MvBoxKind::Disc)
            f.d = mv_disc(std::max(f.ox, f.w - f.ox), std::max(f.oy, f.h - f.oy), f.em, box);
    }
    bool pill = box.kind == MvBoxKind::Pill && f.rows == 1;
    if (o.kind != MvKind::Vert && l.ruby >= 0 &&
        ((box.kind == MvBoxKind::Under && box.pad) || (box.kind == MvBoxKind::Cell && box.pad) || pill)) {
        int lift = (pill ? mul(box.w, f.em) / 2 : mul(box.pad, f.em)) + pitch[(size_t)ruby_px(f.em, f.at.g)];
        f.h += f.rows * lift;
        f.pitch += lift;
    }
    f.r = mv_travel(*lay, f.em, f.w, f.h, mv_moved(look, *lay, o), 0, 0, 0, f.ox, f.oy);
    const MvPart& own = lay->part[lay->stack ? l.part % lay->parts : std::min<int>(l.part, lay->parts - 1)];
    if (((lay->pop > kOne && !lay->pop_ms) || lay->reveal == 3) && own.place != MvPlace::Edge) {
        fx half = (lay->pop > kOne && !lay->pop_ms ? (lay->pop - kOne) / 2 : 0) + (lay->reveal == 3 ? kOne / 20 : 0);
        int gpop = mul(half, f.em), pop_x = std::max(0, mul(half, f.w) - gpop),
            pop_y = std::max(0, mul(half, f.h) - gpop);
        for (MvReach* q : {&f.r, &rb}) {
            q->l += pop_x;
            q->r += pop_x;
            q->t += pop_y;
            q->b += pop_y;
        }
    }
    f.lim = o.kind == MvKind::Vert && !frame.empty() ? frame : Rect{rim, rim, kPortraitW - rim, kPortraitH - rim};
    if (o.kind != MvKind::Vert) {
        bw = f.w;
        bh = f.h;
        rb = f.r;
        if (box.kind == MvBoxKind::Disc) {
            bw = bh = std::min(kPortraitW, std::max({mul(box.w, f.em), f.w + rb.l + rb.r, f.h + rb.t + rb.b}));
            rb = MvReach{};
        }
    }
    bool disc_box = box.kind == MvBoxKind::Disc;
    int x0 = (disc_box ? f.ox - bw / 2 : (f.w - bw) / 2) - rb.l,
        y0 = (disc_box ? f.oy - bh / 2 : (f.h - bh) / 2) - rb.t;
    f.box = Rect{x0, y0, x0 + rb.l + bw + rb.r, y0 + rb.t + bh + rb.b};
    if (at || o.kind == MvKind::Vert || !disc_box || f.d <= kMvFitW || mv_px(f.at.z, f.at.g) <= mv_px(f.r0.z, f.r0.g))
        return true;
    std::string_view t = w.line(l.main);
    bool lgc = mv_west(t), latin = lgc || !mv_cjk(t);
    std::vector<MvTry> up;
    for (int set = kMvF != kOne ? 1 : 2; set <= 2; set++)
        for (const MvTry& c : mv_ladder(look, *lay, o.kind, latin, set, lgc))
            if (!c.near && mv_px(c.z, c.g) > mv_px(f.r0.z, kOne) && (c.capped || !f.r0.capped))
                up.push_back(c);
    std::stable_sort(up.begin(), up.end(), [](const MvTry& a, const MvTry& b) {
        return a.capped != b.capped ? a.capped : mv_px(a.z, a.g) > mv_px(b.z, b.g);
    });
    MvTry r0 = f.r0;
    MvHome g;
    bool past = false;
    for (const MvTry& c : up) {
        if (past && mv_home_fit(look, o, w, wide64, pitch, &c, g) && g.d <= kMvFitW) {
            f = g;
            f.r0 = r0;
            return true;
        }
        past = past || (c.z == f.at.z && c.g == f.at.g && c.capped == f.at.capped);
    }
    if (mv_home_fit(look, o, w, wide64, pitch, &r0, g, true))
        f = g;
    return true;
}

void Saver::mv_range(const MvReach& r, const Rect& took, const Rect& lim, int* lo, int* hi)
{
    Rect u{took.x0 - r.l, took.y0 - r.t, took.x1 + r.r, took.y1 + r.b};
    auto tier = [&](int i0, int i1, int w0, int w1, int f0, int f1, int full, int& low_end, int& high_end) {
        if (r.held) {
            low_end = std::max(f0 - i0, -w0);
            high_end = std::min(f1 - i1, full - w1);
        } else if (w1 - w0 <= f1 - f0) {
            low_end = f0 - w0;
            high_end = f1 - w1;
        } else if (w1 - w0 <= full) {
            low_end = -w0;
            high_end = full - w1;
        } else {
            low_end = f0 - i0;
            high_end = f1 - i1;
        }
    };
    tier(took.x0, took.x1, u.x0, u.x1, lim.x0, lim.x1, kPortraitW, lo[0], hi[0]);
    tier(took.y0, took.y1, u.y0, u.y1, lim.y0, lim.y1, kPortraitH, lo[1], hi[1]);
}

void Saver::mv_side_rank(int64_t miss, int64_t face, int64_t over, int64_t* rank)
{
    rank[0] = miss > 0;
    rank[1] = miss > 0 ? face : 0;
    rank[2] = over;
    rank[3] = miss;
}

Rect Saver::mv_face_box(double qx, double qy)
{
    int bw = kPortraitW / kMvBands, bh = kPortraitH / kMvBands;
    return Rect{(int)qx - bw / 2, (int)qy - bh, (int)qx + bw / 2, (int)qy + bh / 2};
}

Rect Saver::mv_subject_cell(double qx, double qy)
{
    int bw = kPortraitW / kMvBands, bh = kPortraitH / kMvBands,
        col = std::clamp((int)std::floor(qx / bw), 0, kMvBands - 1),
        row = std::clamp((int)std::floor(qy / bh), 0, kMvBands - 1);
    return Rect{col * bw, std::max(0, row - 1) * bh, (col + 1) * bw, (row + 1) * bh};
}

bool Saver::mv_apart(const std::vector<int>& subj, int x0, int x1)
{
    int far = tok::mvSubject >> kFxBits, c0 = std::clamp(x0 * kMvBands / kPortraitW, 0, kMvBands - 1),
        c1 = std::clamp((x1 - 1) * kMvBands / kPortraitW, 0, kMvBands - 1);
    return std::all_of(subj.begin(), subj.end(), [&](int b) { return c1 <= b - far || c0 >= b + far; });
}

void Saver::mv_spot(const MvLook& look, const MvLine& l, const MvHome& f, bool mirror, int k, int n, int* at, int* lo,
                    int* hi)
{
    const MvLayout& lay = mv_layout(look, f.layout);
    const MvBox& box = lay.box;
    const MvPart& q =
        mirror ? lay.mirror : lay.part[lay.stack ? l.part % lay.parts : std::min<int>(l.part, lay.parts - 1)];
    auto mul = [](fx v, int u) { return fx_round(fx_mul(v, fx_int(u))); };
    int bar = box.kind == MvBoxKind::Bar && box.min_w ? mul(box.min_w, kPortraitH) : 0, kx = q.anchor % 3,
        ky = q.anchor / 3, by = ky == kMvBottom ? k - (n - 1) : k, ay = mv_mid_at(lay, q, f.h);
    bool sized = bar > 0 || box.kind == MvBoxKind::Disc || (box.kind == MvBoxKind::Pill && box.min_w);
    at[0] = mul(q.ax, kPortraitW) + k * mul(lay.step_x, f.ex) + (k % 2) * mul(lay.part_dx, f.ex) -
            (sized ? f.ox : f.w * kx / 2);
    at[1] = ay + by * mul(lay.step_y, f.em) + (k & 1) * mul(lay.part_dy, f.em) -
            (sized ? f.oy - bar / 2 : f.h * ky / 2);
    Rect took{0, 0, f.w, f.h};
    if (bar) {
        int len = std::max(bar, f.h + mul(box.lead, f.em) + mul(box.tail, f.em));
        took.y0 = std::min(0, (f.h - len) / 2);
        took.y1 = std::max(f.h, (f.h - len) / 2 + len);
    }
    mv_range(f.r, took, f.lim, lo, hi);
}

void Saver::mv_even(MvDisc& o, int d, fx z)
{
    double by = z / 65536.0 * std::max(0, d - o.d) / 2;
    int in = (int)std::ceil(by);
    o.d = std::max(o.d, d);
    o.peak += by;
    o.room = {o.room.x0 + in, o.room.y0 + in, o.room.x1 - in, o.room.y1 - in};
}

double Saver::mv_pair(const MvLayout& lay, const MvDisc& d1, const MvDisc& d2, int& x, int& y, int sw, int sh)
{
    auto fit = [](int v, int lo, int hi) { return lo > hi ? (lo + hi) / 2 : std::clamp(v, lo, hi); };
    double z = mv_pop_peak(lay) / 65536.0, gap = fx_round(fx_mul(kMvApart, fx_int(std::max(d1.px, d2.px)))),
           in = d2.peak + gap, out = z * d2.d / 2 + gap, up = (z - 1) * d1.px / 2,
           dist = (d1.d + d2.d) / 2.0 - kMvLap / 65536.0 * std::min(d1.d, d2.d);
    auto far = [](double qx, double qy, double x0, double y0, double x1, double y1) {
        return std::hypot(std::max(0.0, std::max(x0 - qx, qx - x1)), std::max(0.0, std::max(y0 - qy, qy - y1)));
    };
    auto lack = [&](int cx, int cy) {
        double v = dist - 1 - std::hypot(cx - d1.x, cy - d1.y);
        for (int k = 0; k < d1.n; k++) {
            const Rect& g = d1.g[k];
            v = std::max({v, in - far(cx, cy, g.x0, g.y0, g.x1, g.y1),
                          out - far(cx, cy, d1.x + z * (g.x0 - d1.x), d1.cols ? g.y0 - up : d1.y + z * (g.y0 - d1.y),
                                    d1.x + z * (g.x1 - d1.x), d1.cols ? g.y1 + up : d1.y + z * (g.y1 - d1.y))});
        }
        return v;
    };
    int dx = fx_round(fx_mul(lay.part[1].ax, fx_int(sw))) - fx_round(fx_mul(lay.part[0].ax, fx_int(sw))),
        dy = fx_round(fx_mul(lay.part[1].ay, fx_int(sh))) - fx_round(fx_mul(lay.part[0].ay, fx_int(sh)));
    double len = std::hypot(dx, dy), ux = len > 0 ? dx / len : 0, uy = len > 0 ? dy / len : 0;
    const Rect& rm = d2.room;
    int cx = fit((int)std::lround(d1.x + ux * dist), rm.x0, rm.x1),
        cy = fit((int)std::lround(d1.y + uy * dist), rm.y0, rm.y1), sx = 0, sy = 0, s0 = 0, dir = 0;
    bool side = false;
    auto at = [&](int seg, int k, int& wx, int& wy) {
        wx = seg ? (side ? sx : s0 + k * dir) : cx + (int)std::lround(k * ux);
        wy = seg ? (side ? s0 + k * dir : sy) : cy + (int)std::lround(k * uy);
    };
    double least = 0;
    int seg = 0, bs = -1, bk = 0, b0 = 0, b1 = 0;
    auto take = [&](int k, int from) {
        int qx = 0, qy = 0;
        at(seg, k, qx, qy);
        double v = lack(qx, qy);
        if (seg == bs && b1 == bk && k > bk)
            b1 = k;
        if (bs < 0 || v < least) {
            least = v;
            x = qx;
            y = qy;
            bs = seg;
            bk = b1 = k;
            b0 = from;
        }
        return v;
    };
    if (take(0, 0) <= 0 || len <= 0)
        return least;
    int wx = cx, wy = cy;
    for (int k = std::max(1, (int)least - 2), last = 0, cap = INT32_MAX;;) {
        at(0, k, wx, wy);
        if (wx != fit(wx, rm.x0, rm.x1) || wy != fit(wy, rm.y0, rm.y1)) {
            if (k - last > 1) {
                cap = k;
                k = last + (k - last) / 2;
                continue;
            }
            break;
        }
        double v = take(k, last);
        if (v <= 0)
            return least;
        last = k;
        k = std::min(cap, k + std::max(1, (int)v - 2));
    }
    side = wx != fit(wx, rm.x0, rm.x1);
    sx = fit(wx, rm.x0, rm.x1);
    sy = fit(wy, rm.y0, rm.y1);
    s0 = side ? sy : sx;
    dir = side ? (uy > 0) - (uy < 0) : (ux > 0) - (ux < 0);
    int lo = side ? rm.y0 : rm.x0, hi = side ? rm.y1 : rm.x1,
        n = dir ? (fit(dir > 0 ? hi : lo, lo, hi) - s0) * dir : 0;
    seg = 1;
    for (int k = 0, last = 0;;) {
        double v = take(k, last);
        if (v <= 0)
            return least;
        if (k >= n)
            break;
        last = k;
        k = std::min(n, k + std::max(1, (int)v - 2));
    }
    for (int k = b0 + 1; k < b1; k++) {
        int qx = 0, qy = 0;
        at(bs, k, qx, qy);
        if (double v = lack(qx, qy); v < least) {
            least = v;
            x = qx;
            y = qy;
        }
    }
    return least;
}

void Saver::mv_home(const MvLook& look, MvLine& l, const Words& w, int32_t wide64, const std::vector<int>& pitch)
{
    mv_tall(look, l, w, wide64, pitch, &l.low, nullptr, nullptr);
    if (!mv_holds(look))
        return;
    MvHome f;
    if (!mv_home_fit(look, l, w, wide64, pitch, nullptr, f))
        return;
    const MvLayout& lay = mv_layout(look, f.layout);
    int stride = lay.stack ? lay.parts : 1, k = lay.stack ? l.part / stride : lay.parts > 1 ? 0 : l.part,
        n = lay.stack ? (l.parts - l.part % stride + stride - 1) / stride : lay.parts > 1 ? 1 : l.parts;
    auto fit = [](int x, int lo, int hi) { return lo > hi ? (lo + hi) / 2 : std::clamp(x, lo, hi); };
    for (int side = 0; side < (lay.mirror.place >= MvPlace::Home ? 2 : 1); side++) {
        int at[2], lo[2], hi[2];
        mv_spot(look, l, f, side == 1, k, n, at, lo, hi);
        int x = fit(at[0], lo[0], hi[0]), y = fit(at[1], lo[1], hi[1]);
        (side ? l.mirror : l.home) = Rect{f.box.x0 + x, f.box.y0 + y, f.box.x1 + x, f.box.y1 + y};
    }
}

void Saver::mv_blocks(const MvLook& look, std::vector<MvLine>& lines, const Words& w,
                      const std::vector<int32_t>& wide64, const std::vector<int>& pitch)
{
    int m = px(tok::saverBottomMargin), width = mv_fit(kPortraitW - 2 * m), span = mv_fit(kPortraitH - 2 * m);
    auto mul = [](fx v, int q) { return fx_round(fx_mul(v, fx_int(q))); };
    auto fit = [](int x, int lo, int hi) { return lo > hi ? (lo + hi) / 2 : std::clamp(x, lo, hi); };
    auto reached = [](const Rect& b, const MvReach& r, bool all) {
        return all ? Rect{b.x0 - r.l, b.y0 - r.t, b.x1 + r.r, b.y1 + r.b}
                   : Rect{b.x0 - r.dl, b.y0 - r.dt, b.x1 + r.dr, b.y1 + r.db};
    };
    auto fit_at = [&](const MvLine& l, const MvTry* at, MvHome& f) {
        return l.main >= 0 && (size_t)l.main < wide64.size() &&
               mv_home_fit(look, l, w, wide64[(size_t)l.main], pitch, at, f);
    };
    auto measure = [&](const MvLine& l, size_t x, const MvTry* at, MvHome& f) {
        if (!fit_at(l, at, f))
            return false;
        for (size_t k = x + 1; k < lines.size() && lines[k].piece; k++) {
            MvLine q = lines[k];
            MvHome g;
            q.layout = l.layout;
            q.kind = l.kind;
            if (!fit_at(q, at, g))
                return false;
            f.w = std::max(f.w, g.w);
            f.h = std::max(f.h, g.h);
            f.d = std::max(f.d, g.d);
            f.box = f.box.unite(g.box);
            f.r.l = std::max(f.r.l, g.r.l);
            f.r.t = std::max(f.r.t, g.r.t);
            f.r.r = std::max(f.r.r, g.r.r);
            f.r.b = std::max(f.r.b, g.r.b);
            f.r.held = f.r.held || g.r.held;
        }
        return true;
    };
    auto pieces = [&](size_t x) {
        for (size_t k = x + 1; k < lines.size() && lines[k].piece; k++) {
            lines[k].home = lines[x].home;
            lines[k].mirror = lines[x].mirror;
        }
    };
    for (size_t i = 0; i < lines.size(); i++) {
        const MvLine& l = lines[i];
        MvHome h;
        if (l.parts < 2 || l.piece || !measure(l, i, nullptr, h))
            continue;
        const MvLayout& lay = mv_layout(look, h.layout);
        if (mv_duo(lay) && l.part == 0) {
            for (size_t x = i + 1; x < lines.size() && (int)x <= l.part_last; x++) {
                MvLine& o = lines[x];
                MvHome h1;
                if (o.blank || o.piece || o.part_first != l.part_first || o.part != 1)
                    continue;
                if (!measure(o, x, nullptr, h1) || !mv_duo(mv_layout(look, h1.layout)))
                    break;
                const MvLayout& ly1 = mv_layout(look, h1.layout);
                for (int side = 0; side < (ly1.mirror.place >= MvPlace::Home ? 2 : 1); side++) {
                    const Rect& b0 = side && !l.mirror.empty() ? l.mirror : l.home;
                    if (b0.empty())
                        continue;
                    int x0 = b0.x0 - h.box.x0, y0 = b0.y0 - h.box.y0, at[2], lo[2], hi[2], cx = 0, cy = 0;
                    MvDisc d1, d2;
                    d1.x = x0 + h.ox;
                    d1.y = y0 + h.oy;
                    d1.d = std::max(h.d, h1.d);
                    d1.px = h.em;
                    d1.g[d1.n++] = {x0, y0, x0 + h.w, y0 + h.h};
                    d1.cols = mv_kind(lay.form) == MvKind::Vert;
                    mv_spot(look, o, h1, side == 1, 0, 1, at, lo, hi);
                    d2.d = h1.d;
                    d2.px = h1.em;
                    d2.peak = std::max(std::max(h1.ox + h1.r.l, h1.w - h1.ox + h1.r.r),
                                       std::max(h1.oy + h1.r.t, h1.h - h1.oy + h1.r.b));
                    d2.room = {lo[0] + h1.ox, lo[1] + h1.oy, hi[0] + h1.ox, hi[1] + h1.oy};
                    mv_even(d2, d1.d, mv_pop_peak(ly1));
                    mv_pair(ly1, d1, d2, cx, cy, kPortraitW, kPortraitH);
                    cx -= h1.ox;
                    cy -= h1.oy;
                    (side ? o.mirror : o.home) = Rect{h1.box.x0 + cx, h1.box.y0 + cy, h1.box.x1 + cx, h1.box.y1 + cy};
                }
                pieces(x);
                break;
            }
            continue;
        }
        int stride = lay.stack ? lay.parts : 1,
            n = lay.stack ? (l.parts - l.part % stride + stride - 1) / stride : lay.parts > 1 ? 1 : l.parts;
        if ((lay.stack ? l.part / stride : lay.parts > 1 ? 0 : l.part) != 0 || n < 2 || (!lay.step_x && !lay.step_y))
            continue;
        std::vector<size_t> on{i};
        for (size_t x = i + 1; x < lines.size() && (int)x <= l.part_last; x++) {
            const MvLine& o = lines[x];
            if (!o.blank && !o.piece && o.part_first == l.part_first && o.part > l.part &&
                (o.part - l.part) % stride == 0 && (o.part - l.part) / stride < n)
                on.push_back(x);
        }
        auto member = [&](size_t j) {
            MvLine o = lines[on[j]];
            if (h.layout != l.layout) {
                o.layout = h.layout;
                o.kind = mv_kind(lay.form);
            }
            return o;
        };
        const MvPart& q = lay.part[lay.stack ? l.part % stride : std::min<int>(l.part, lay.parts - 1)];
        int kx = q.anchor % 3, ky = q.anchor / 3, rim = lay.margin ? px(lay.margin) : m;
        std::vector<MvHome> fs(on.size());
        auto ink_at = [&](size_t j, int hx, int hy) {
            int a = (lines[on[j]].part - l.part) / stride,
                x = !j ? 0
                       : fs[0].w * hx / 2 + a * mul(lay.step_x, fs[0].ex) + (a % 2) * mul(lay.part_dx, fs[0].ex) -
                             fs[j].w * kx / 2,
                y = !j ? 0
                       : fs[0].h * hy / 2 + a * mul(lay.step_y, fs[0].em) + (a & 1) * mul(lay.part_dy, fs[0].em) -
                             fs[j].h * ky / 2;
            return Rect{x, y, x + fs[j].w, y + fs[j].h};
        };
        auto block = [&](const MvTry& t) {
            for (size_t j = 0; j < on.size(); j++)
                if (!measure(member(j), on[j], &t, fs[j]))
                    return false;
            int gap = mul(kMvApart, fs[0].em);
            Rect bb = ink_at(0, kx, ky);
            for (size_t j = 1; j < on.size(); j++) {
                const MvLine& o = lines[on[j]];
                Rect ob = ink_at(j, kx, ky), u = reached(ob, fs[j].r, true);
                for (size_t e = 0; e < j; e++)
                    if (!Rect{u.x0 - gap, u.y0 - gap, u.x1 + gap, u.y1 + gap}
                             .intersect(reached(ink_at(e, kx, ky), fs[e].r,
                                                o.show < lines[on[e]].show + mv_moved(look, lay, lines[on[e]])))
                             .empty())
                        return false;
                bb = bb.unite(ob);
            }
            return bb.x1 - bb.x0 <= width && bb.y1 - bb.y0 <= span;
        };
        std::string_view text = w.line(l.main);
        bool lgc = mv_west(text), latin = lgc || !mv_cjk(text), placed = false;
        std::vector<MvTry> up;
        for (int set = kMvF != kOne ? 1 : 2; set <= 2; set++)
            for (const MvTry& c : mv_ladder(look, lay, h.layout != l.layout ? mv_kind(lay.form) : l.kind, latin,
                                            h.layout != l.layout && set == 2 ? 3 : set, lgc))
                if (!c.near && mv_px(c.z, c.g) > mv_px(h.r0.z, h.r0.g) && (c.capped || !h.r0.capped))
                    up.push_back(c);
        std::stable_sort(up.begin(), up.end(), [](const MvTry& a, const MvTry& b) {
            return a.capped != b.capped ? a.capped : mv_px(a.z, a.g) > mv_px(b.z, b.g);
        });
        MvTry pick = h.r0;
        for (size_t k = 0; !placed && k < up.size(); k++) {
            placed = block(up[k]);
            pick = placed ? up[k] : pick;
        }
        for (size_t j = 0; !placed && j < on.size(); j++)
            if (!measure(member(j), on[j], &h.r0, fs[j]) && !measure(member(j), on[j], nullptr, fs[j]))
                fs[j] = j ? MvHome{} : h;
        std::vector<MvHome> ds = fs;
        for (size_t j = 1; h.layout != l.layout && j < on.size(); j++) {
            MvLine o = lines[on[j]];
            MvHome own;
            if (!measure(o, on[j], nullptr, own))
                continue;
            if (own.layout != o.layout) {
                o.layout = own.layout;
                o.kind = mv_kind(mv_layout(look, own.layout).form);
            }
            if (!measure(o, on[j], &pick, ds[j]))
                ds[j] = own;
        }
        for (int side = 0; side < (lay.mirror.place >= MvPlace::Home ? 2 : 1); side++) {
            const MvPart& qs = side ? lay.mirror : q;
            int at[2], lo[2], hi[2], blo[2], bhi[2], below = 0;
            Rect bb = ink_at(0, qs.anchor % 3, qs.anchor / 3);
            for (size_t j = 1; j < on.size(); j++)
                if (fs[j].w > 0)
                    bb = bb.unite(ink_at(j, qs.anchor % 3, qs.anchor / 3));
            mv_range(fs[0].r, bb, Rect{rim, rim, kPortraitW - rim, kPortraitH - rim}, blo, bhi);
            mv_spot(look, l, fs[0], side == 1, 0, n, at, lo, hi);
            bool inside = blo[0] <= bhi[0] && blo[1] <= bhi[1];
            int x = inside ? std::clamp(at[0], blo[0], bhi[0]) : fit(at[0], lo[0], hi[0]),
                y = inside ? std::clamp(at[1], blo[1], bhi[1]) : fit(at[1], lo[1], hi[1]),
                dx = inside ? x - at[0] : 0, dy = inside ? y - at[1] : 0;
            for (size_t j = 0; j < on.size(); j++) {
                MvLine& o = lines[on[j]];
                if (ds[j].w <= 0)
                    continue;
                bool flips = mv_layout(look, ds[j].layout).mirror.place >= MvPlace::Home;
                if (j) {
                    mv_spot(look, o, ds[j], side == 1 && flips, lay.stack ? o.part / stride : o.part, n, at, lo, hi);
                    y = at[1] + dy;
                    if (lay.step_y > 0 && lines[on[j - 1]].part == o.part - stride && ds[j - 1].w > 0)
                        y = std::max(y, below + mul(lay.step_y, ds[j].em) - ds[j].pitch);
                    x = fit(at[0] + dx, lo[0], hi[0]);
                    y = fit(y, lo[1], hi[1]);
                }
                below = y + ds[j].h;
                const Rect& b = ds[j].box;
                (side ? o.mirror : o.home) = Rect{b.x0 + x, b.y0 + y, b.x1 + x, b.y1 + y};
            }
        }
        for (size_t x : on)
            pieces(x);
    }
}

bool Saver::mv_lay(MvSlot& s, int phrase, int64_t lag)
{
    std::vector<MvRules> rules = mv_rules_;
    MvSide side = mv_side_;
    MvFit r0, up;
    MvDisc two;
    const MvDisc* next = nullptr;
    const MvLine& l = mv_plan_->lines[(size_t)phrase];
    if (mv_duo(mv_layout(*mv_plan_->look, l.layout)) && l.part == 0)
        for (int x = phrase + 1; x <= l.part_last && x < (int)mv_plan_->lines.size(); x++)
            if (const MvLine& o = mv_plan_->lines[(size_t)x];
                !o.blank && o.part_first == l.part_first && o.part == 1 && o.layout == l.layout) {
                MvSlot c;
                MvFit t;
                MvAsk q;
                q.foot = &two;
                next = mv_lay_at(c, x, lag, q, t) && two.on ? &two : nullptr;
                break;
            }
    auto asked = [&](MvAsk q) {
        q.next = next;
        return q;
    };
    if (!mv_lay_at(s, phrase, lag, asked(MvAsk{}), r0))
        return false;
    auto kept = [&](const MvFit& f) {
        for (int k = 0; k < 4; k++)
            if (r0.text[k] && (f.text[k] < r0.text[k] || f.part_px[k] < r0.part_px[k]))
                return false;
        return true;
    };
    auto from_pre = [&](const MvAsk& ask, MvFit& t) {
        std::vector<MvRules> was = mv_rules_;
        MvSide wside = mv_side_;
        mv_rules_ = rules;
        mv_side_ = side;
        MvSlot c;
        if (mv_lay_at(c, phrase, lag, ask, t) && kept(t)) {
            s = std::move(c);
            return true;
        }
        mv_rules_ = std::move(was);
        mv_side_ = wside;
        return false;
    };
    if (MvFit t; r0.pin >= 0) {
        MvAsk q = asked(MvAsk{});
        q.pin = r0.pin;
        q.pin_rows = r0.pin_rows;
        if (from_pre(q, t))
            r0 = t;
    }
    bool windowed = false;
    if (MvFit t; r0.spill && from_pre(asked(MvAsk{nullptr, 0, false, true, -1, r0.z}), t)) {
        r0 = t;
        windowed = true;
    }
    MvAsk best;
    int scanned = 0;
    for (int set = kMvF != kOne ? 1 : 2; !windowed && set <= 2; set++) {
        MvSlot c;
        MvFit t;
        bool ok = mv_lay_at(c, phrase, lag, asked(MvAsk{&r0, set, true}), t);
        scanned += t.scanned;
        if (ok && !(t.torn && !r0.torn && 5 * r0.px >= 4 * t.px) &&
            (!best.r0 || t.capped > up.capped || (t.capped == up.capped && t.px > up.px))) {
            best = asked(MvAsk{&r0, set, false, t.narrow, t.at});
            up = t;
        }
    }
    const MvFit* d = &r0;
    if (best.r0 && from_pre(best, up))
        d = &up;
    log_info("funeos: mv: lay phrase %d layout %d px %d profile %.3f r0 %d %s %d cut main %d sub %d ruby %d lead %d "
             "reach %d %d %d %d%s tries %d\n",
             phrase, (int)d->layout, d->px, d->g / 65536.0, r0.px, d->vert ? "cols" : "rows", d->rows, (int)d->cut[0],
             (int)d->cut[1], (int)d->cut[2], (int)d->cut[3], s.reach.l, s.reach.t, s.reach.r, s.reach.b,
             s.reach.held ? " held" : "", scanned);
    if (!s.boxes.empty() && mv_layout(*mv_plan_->look, s.layout).box.kind == MvBoxKind::Disc)
        log_info("funeos: mv: disc phrase %d part %d centre %d %d d %d lack %d\n", phrase, l.part,
                 (s.boxes[0].x0 + s.boxes[0].x1) / 2, (s.boxes[0].y0 + s.boxes[0].y1) / 2,
                 s.boxes[0].x1 - s.boxes[0].x0, d->lack);
    return true;
}

bool Saver::mv_lay_at(MvSlot& s, int phrase, int64_t lag, const MvAsk& a, MvFit& f)
{
    f = MvFit{};
    s.phrase = phrase;
    s.plan = mv_plan_;
    s.ground = mv_gen_;
    if (!a.foot)
        s.gen = ++mv_slot_gen_;
    const MvLine& l = mv_plan_->lines[(size_t)phrase];
    const Words& w = *mv_plan_->words;
    int m = px(tok::saverBottomMargin), span = mv_fit(kPortraitH - 2 * m), width = mv_fit(kPortraitW - 2 * m);
    bool ja = mv_plan_->kana;
    MvKind kind = l.kind;
    const MvLook& look = *mv_plan_->look;
    const MvLayout* lay = &mv_layout(look, l.layout);
    const fx zf = a.set == 1 ? kMvF : kOne;
    Rect cf = mv_card_.ink;
    if constexpr (kMvCapped)
        if (look.badge && !cf.empty()) {
            Rect ji{cf.x0 - mv_card_.x, cf.y0 - mv_card_.y, cf.x1 - mv_card_.x, cf.y1 - mv_card_.y};
            const Rect& pill = mv_card_.job->pill;
            int mf = mv_fit(m), p = mv_px(tok::mvCard, kOne), x = kMvFitW / 2, y = 0,
                pad = 2 * fx_round(fx_mul(tok::mvPillPadY, fx_int(p))),
                tall = pill.empty() ? fonts_.ascent(p) + fonts_.descent(p) + pad : pill.y1 - pill.y0;
            auto fit = [](int v, int lo, int hi) { return lo > hi ? (lo + hi) / 2 : std::clamp(v, lo, hi); };
            if (look.header != kMvNone)
                y = fx_round(fx_mul(mv_layout(look, look.header).part[0].ay, fx_int(kMvFitH))) - (ji.y0 + ji.y1) / 2;
            else {
                x = fit(x, mf - ji.x0, kMvFitW - mf - ji.x1);
                y = fit(fx_round(fx_mul(tok::mvCardY, fx_int(kMvFitH))) - tall / 2, mf - ji.y0, kMvFitH - mf - ji.y1);
            }
            cf = {ji.x0 + x, ji.y0 + y, ji.x1 + x, ji.y1 + y};
        }
    if (look.engine && look.badge && !cf.empty()) {
        int clear = mv_px(lay->size, zf) * 85 / 100, mf = mv_fit(m);
        span = std::min(span, cf.y0 + cf.y1 < kMvFitH ? kMvFitH - mf - cf.y1 - clear : cf.y0 - clear - mf);
    }
    Weight wt = lay->weight ? Weight::Regular : Weight::Light;
    TextStyle st{wt, mv_px(lay->size, zf), 0, Case::Mixed, false, ja};
    TextStyle ss{wt, mv_px(tok::mvSub, zf), 0, Case::Mixed, false, ja};
    auto turn = [lay](TextStyle t) {
        t.track64 = fx_round(fx_mul(lay->pitch ? lay->pitch - kOne : tok::mvVertTrack, fx_int(t.px * 64)));
        return t;
    };
    MvText subt = mv_sub(w, l), mainw = mv_text(w, l.main), rubyw = mv_role_text(w, l.ruby);
    std::string_view main = w.line(l.main), sub = subt.text, ruby = rubyw.text;
    TextStyle rs{wt, 0, 0, Case::Mixed, false, ja};
    bool lgc = mv_west(main), words = look.engine || lgc || mv_bidi(main);
    bool latin = lgc || !mv_cjk(main);
    auto flat = [&](int p, bool lat) {
        fx t = lat ? lay->latin_track : lay->pitch - kOne;
        return look.engine && lay->pitch ? fx_round(fx_mul(t, fx_int(p * 64))) : 0;
    };
    auto pitch_of = [&](int p) { return fonts_.ascent(p) + fonts_.descent(p); };
    int strong = 0;
    for (const char *c = main.data(), *e = c + main.size(); c < e && !strong;)
        strong = mv_script(utf8_next(c, e));
    auto reach = [&](const MvGlyph& q, int& up, int& dn) {
        if (q.angle) {
            up = q.box.y0 - q.oy;
            dn = q.box.y1 - q.oy;
            return;
        }
        int k = 0;
        if (q.byte < main.size()) {
            const char* c = main.data() + q.byte;
            k = mv_script(utf8_next(c, main.data() + main.size()));
        }
        mv_glyph_reach(wt, ja, k ? k : strong, q.px, up, dn);
    };
    const MvLayout* own = lay;
    if (uint8_t to = lay->fallback != kMvNone ? lay->fallback : lay->flat; a.r0 && !a.r0->vert && to != kMvNone)
        own = &mv_layout(look, to);
    std::vector<MvTry> tries = mv_ladder(look, *own, own == lay ? kind : mv_kind(own->form), latin,
                                         own != lay && a.set == 2 ? 3 : a.set, lgc);
    const MvSlot* prior = l.pair >= 0 && l.pair < phrase ? mv_find(l.pair) : nullptr;
    prior = prior && prior->vert ? prior : nullptr;
    auto part_line = [&](int part) {
        for (int x = phrase - 1; part >= 0 && x >= l.part_first; x--)
            if (mv_plan_->lines[(size_t)x].part_first == l.part_first && mv_plan_->lines[(size_t)x].part == part)
                return x;
        return -1;
    };
    auto part_slot = [&](int part) -> const MvSlot* {
        int x = part_line(part);
        const MvSlot* o = x >= 0 ? mv_find(x) : nullptr;
        while (!o && x > 0 && mv_plan_->lines[(size_t)x].piece)
            o = mv_find(--x);
        return o;
    };
    auto part_each = [&](int part, auto&& each) {
        int x = part_line(part), e = x;
        while (x > 0 && mv_plan_->lines[(size_t)x].piece)
            x--;
        for (; x >= 0 && x <= e; x++)
            if (const MvSlot* o = mv_find(x))
                each(x, x == e, *o);
    };
    auto part_ink = [&](int part) {
        Rect u;
        part_each(part, [&](int x, bool last, const MvSlot& o) {
            if (last || mv_off(x) + mv_out(*mv_plan_, x) > l.show)
                u = u.unite(o.ink);
        });
        return u;
    };
    auto spread = [&](const MvLayout& ly, int p, int& k, int& n) {
        int stride = ly.stack ? ly.parts : 1;
        k = ly.stack ? p / stride : ly.parts > 1 ? 0 : p;
        n = ly.stack ? (l.parts - p % stride + stride - 1) / stride : ly.parts > 1 ? 1 : l.parts;
    };
    auto chain = [&](const MvLayout& ly, int& k, int& n) {
        spread(ly, l.part, k, n);
        for (int on = 0; ly.restack && on < k; on++)
            if (int u = part_line(l.part - 1 - on); u >= 0 && mv_off(u) <= l.show) {
                n -= k - on;
                k = on;
                break;
            }
        return look.engine && ly.part[0].place >= MvPlace::Home && (ly.step_x || ly.step_y) && n > 1;
    };
    size_t from = 0;
    bool shrinks = true;
    int mate_roof = !prior ? 0 : prior->mate_px ? prior->mate_px : prior->px;
    if (!a.r0 && (l.kind == MvKind::Vert || l.kind == MvKind::Lead) && prior && prior->vert)
        while (from + 1 < tries.size() && tries[from + 1].column && mv_px(tries[from].z, zf) > mate_roof)
            from++;
    if (a.r0) {
        const MvFit& r = *a.r0;
        bool paired = r.vert && (l.kind == MvKind::Vert || l.kind == MvKind::Lead) && prior && prior->vert;
        tries.erase(std::remove_if(tries.begin(), tries.end(),
                                   [&](const MvTry& t) {
                                       int p = mv_px(t.z, t.g);
                                       return p <= r.px || (r.vert && !t.column) || (r.capped && !t.capped) ||
                                              (paired && p > mate_roof);
                                   }),
                    tries.end());
        std::stable_sort(tries.begin(), tries.end(), [](const MvTry& x, const MvTry& y) {
            return x.capped != y.capped ? x.capped : mv_px(x.z, x.g) > mv_px(y.z, y.g);
        });
        if (int bk = 0, bn = 1; chain(*own, bk, bn) && bk > 0) {
            const MvSlot* h = part_slot(l.part - bk * (own->stack ? own->parts : 1));
            tries.erase(std::remove_if(tries.begin(), tries.end(),
                                       [&](const MvTry& t) {
                                           return !h || mv_px(t.z, t.g) != h->px || t.g != h->prof;
                                       }),
                        tries.end());
            s.drawn = h && bk < 32 ? h->drawn >> bk : 0;
            shrinks = s.drawn & 1;
        }
        if (a.only >= 0)
            tries = a.only < (int)tries.size() ? std::vector<MvTry>{tries[(size_t)a.only]} : std::vector<MvTry>{};
        if (tries.empty())
            return false;
    }
    if (a.pin >= 0) {
        tries = a.pin < (int)tries.size() ? std::vector<MvTry>{tries[(size_t)a.pin]} : std::vector<MvTry>{};
        from = 0;
    }
    if (a.wz > 0) {
        uint8_t to = lay->fallback != kMvNone ? lay->fallback : lay->flat;
        if (to == kMvNone)
            return false;
        const MvLayout& tl = mv_layout(look, to);
        bool big = mv_kind(tl.form) == MvKind::Big;
        tries.assign(1, MvTry{a.wz, kOne, (big || (lgc && tl.lines > 1)) && a.wz > tok::mvSub, false});
    }
    std::string_view head, rest = main;
    TextStyle ls = st;
    VerticalLine v, lv, twin;
    int top = 0;
    if (kind == MvKind::Lead && lead_head(main, false, head, rest)) {
        ls.px = mv_px(lay->lead, zf);
        lv = fonts_.vertical(ls, head, 0, pitch_of(ls.px) * 64);
        top = ((lv.height64 + 63) >> 6) + fx_round(fx_mul(lay->lead_gap, fx_int(ls.px)));
    }
    int mate_d = 0;
    auto shared = [&](int d) { return mv_duo(*lay) ? std::max(mate_d, d) : d; };
    auto travel = [&](const MvLayout& ly, int p, int w0, int h0, int64_t mv, int lp, int lw, int lo = 0, int ox = -1,
                      int oy = -1) {
        MvReach r = mv_travel(ly, p, w0, h0, mv, lp, lw, lo, ox, oy, mv_duo(ly) ? mate_d : 0);
        const MvPart& q = ly.part[ly.stack ? l.part % ly.parts : std::min<int>(l.part, ly.parts - 1)];
        if (look.engine && q.place == MvPlace::Edge) {
            r.l = r.r = r.dl = r.dr = 0;
            if (q.ay == 0 || q.ay == kOne)
                r.t = r.b = r.dt = r.db = 0;
        }
        return r;
    };
    auto reached = [](const Rect& b, const MvReach& r, bool all) {
        return all ? Rect{b.x0 - r.l, b.y0 - r.t, b.x1 + r.r, b.y1 + r.b}
                   : Rect{b.x0 - r.dl, b.y0 - r.dt, b.x1 + r.dr, b.y1 + r.db};
    };
    auto kana_at = [&](std::string_view text, int ph, uint32_t b, bool lead) -> fx {
        const char *s0 = text.data(), *e = s0 + text.size(), *q = s0 + std::min<size_t>(b, text.size()), *c = q;
        uint32_t cp = c < e ? utf8_next(c, e) : 0;
        if (!look.engine || !lay->kana || cp < 0x3041 || cp > 0x30FF || cp == 0x30FB)
            return kOne;
        if (!lay->kana_low)
            return lay->kana;
        if (lead)
            return kOne;
        uint32_t back = 0, h = cp >= 0x30A1 ? cp - 0x60 : cp;
        if (q > s0) {
            const char* r = q - 1;
            while (r > s0 && ((unsigned char)*r & 0xC0) == 0x80)
                r--;
            back = utf8_next(r, e);
        }
        bool tiny = h == 0x3041 || h == 0x3043 || h == 0x3045 || h == 0x3047 || h == 0x3049 || h == 0x3063 ||
                    h == 0x3083 || h == 0x3085 || h == 0x3087 || h == 0x308E;
        if (tiny || (back >= 0x3400 && back <= 0x9FFF))
            return lay->kana_low;
        uint32_t x = (uint32_t)ph * 0x9E3779B1u ^ b * 0x85EBCA77u;
        x ^= x >> 15;
        x *= 0x2C1B3C6Du;
        x ^= x >> 12;
        return x % 8 < 2 ? kOne : x % 8 < 6 ? lay->kana : lay->kana_low;
    };
    auto kana_px = [&](int p, fx k) { return std::max(fx_round(fx_mul(k, fx_int(p))), mv_floor(zf)); };
    auto jumbled = [&](const GlyphRun& run, uint32_t b0, int p, std::string_view text, int ph) {
        int less = 0;
        for (size_t gi = 0; gi < run.g.size(); gi++) {
            int64_t next = gi + 1 < run.g.size() ? run.g[gi + 1].x64 : run.width64, adv = (next - run.g[gi].x64) >> 6;
            fx k = kana_at(text, ph, b0 + run.g[gi].byte, gi == 0);
            less += k == kOne ? 0 : (int)(adv - adv * kana_px(p, k) / std::max(1, p));
        }
        return less;
    };
    const MvPart& pp = lay->part[lay->stack ? l.part % lay->parts : std::min<int>(l.part, lay->parts - 1)];
    Rect win;
    int wk = 0;
    Rect frame = mv_part_frame(look, l.layout, pp, win, wk);
    auto clears = [&](const MvLayout& ly, const MvReach& r, int w0, int h0, bool framed) {
        int rm = look.engine && ly.margin ? px(ly.margin) : m,
            fw = framed && !frame.empty()    ? mv_fit(frame.x1 - frame.x0)
                 : look.engine && ly.balance ? kMvFitW
                                             : mv_fit(kPortraitW - 2 * rm),
            fh = framed && !frame.empty() ? mv_fit(frame.y1 - frame.y0) : std::min(span, mv_fit(kPortraitH - 2 * rm));
        return r.held ? w0 + r.l + r.r <= kMvFitW && h0 + r.t + r.b <= kMvFitH
                      : w0 + r.l + r.r <= fw && h0 + r.t + r.b <= fh;
    };
    auto block_box = [&](const MvLayout& ly, int n, int p, int ex, int ey, bool cols, bool capped, int wide, int rmax,
                         bool framed, bool both, Rect& bb) {
        int stride = ly.stack ? ly.parts : 1, sp = pitch_of(ss.px),
            gap = fx_round(fx_mul(kMvApart, fx_int(p)));
        struct Seen {
            Rect box;
            MvReach r;
            int64_t end = 0;
        };
        int64_t moved0 = mv_moved(look, ly, l);
        std::vector<Seen> seen{{bb, travel(ly, p, bb.x1 - bb.x0, bb.y1 - bb.y0, moved0, 0, 0), l.show + moved0}};
        if (!both)
            s.drawn = 0;
        const MvPart& q = ly.part[ly.stack ? l.part % stride : std::min<int>(l.part, ly.parts - 1)];
        int kx = q.anchor % 3, ky = q.anchor / 3;
        bool fits = true;
        TextStyle t = st;
        t.px = p;
        int over = kind == MvKind::Vert && ly.rules ? 2 * mv_dim(tok::mvRuleOver) : 0,
            colp = ly.line_pitch            ? fx_round(fx_mul(ly.line_pitch, fx_int(p)))
                   : kind == MvKind::Vert ? fx_round(fx_mul(tok::mvBlockX, fx_int(p)))
                                          : pitch_of(p),
            high = ly.tall ? std::min(span - over, fx_round(fx_mul(ly.tall, fx_int(p)))) : span - over;
        for (int x = phrase + 1; x <= l.part_last && x < (int)mv_plan_->lines.size(); x++) {
            const MvLine& o = mv_plan_->lines[(size_t)x];
            int j = (o.part - l.part) / stride, w1 = 0, h1 = 0;
            if (o.blank || o.piece || o.part_first != l.part_first || o.part <= l.part || (o.part - l.part) % stride ||
                j >= n)
                continue;
            int dx = j * fx_round(fx_mul(ly.step_x, fx_int(ex))) + (j % 2) * fx_round(fx_mul(ly.part_dx, fx_int(ex))),
                dy = j * fx_round(fx_mul(ly.step_y, fx_int(ey))) + (j & 1) * fx_round(fx_mul(ly.part_dy, fx_int(ey)));
            int64_t omoved = mv_moved(look, ly, o);
            Rect ob;
            MvReach orr;
            auto spaced = [&] {
                ob = Rect{dx - w1 * kx / 2, dy - h1 * ky / 2, dx - w1 * kx / 2 + w1, dy - h1 * ky / 2 + h1};
                orr = travel(ly, p, w1, h1, omoved, 0, 0);
                Rect oun = reached(ob, orr, true);
                return std::none_of(seen.begin(), seen.end(), [&](const Seen& ea) {
                    return !Rect{oun.x0 - gap, oun.y0 - gap, oun.x1 + gap, oun.y1 + gap}
                                .intersect(reached(ea.box, ea.r, o.show < ea.end))
                                .empty();
                });
            };
            bool kept = false;
            if (cols) {
                VerticalLine ov = fonts_.vertical(turn(t), w.line(o.main), high * 64, colp * 64);
                fits = fits && ov.fits;
                w1 = ((ov.width64 + 63) >> 6) + (o.ruby >= 0 ? (ov.cols.size() > 1 ? 2 : 1) * ruby_band(p, zf) : 0);
                h1 = (ov.height64 + 63) >> 6;
            } else {
                std::vector<MvRow> orows, ou;
                std::string_view ot = w.line(o.main);
                bool ol = mv_west(ot), olat = ol || !mv_cjk(ot);
                t.track64 = flat(p, olat);
                int west64 = olat || lay->pitch >= kOne ? 0 : flat(p, true) - flat(p, false);
                std::string_view os = mv_sub(w, o).text;
                if (!os.empty() && look.engine)
                    mv_rows(ss, os, wide, ou, true);
                int sub = os.empty() ? 0 : std::min(2, std::max(1, (int)ou.size())) * sp,
                    room = span - sub,
                    band = look.engine ? room : fx_round(fx_mul(tok::mvBigBand, fx_int(kMvFitH))) - sub,
                    rp = (look.engine && ly.line_pitch ? fx_round(fx_mul(ly.line_pitch, fx_int(p))) : pitch_of(p)) +
                         (o.ruby >= 0 ? pitch_of(ruby_px(p, zf)) : 0);
                if (look.engine && ly.rows_h)
                    band = std::min(band, fx_round(fx_mul(ly.rows_h, fx_int(kMvFitH))) -
                                              std::min(2, (int)ou.size()) * sp);
                size_t on = 0;
                auto in_band = [&] {
                    return (int)on * rp <= mv_roof(look, kind, ol, capped && (ol || !lgc || kind == MvKind::Big), false,
                                                   (int)on, rmax, (int)on * rp, band, room);
                };
                if ((!both || (j < 32 && s.drawn >> j & 1)) && ly.kana && !ly.split && ja && look.engine && kana(ot) &&
                    mv_rows(t, ot, wide, orows, true, false,
                            [&](const GlyphRun& r, uint32_t b) { return jumbled(r, b, p, ot, x); }, 0, std::nullopt, {},
                            true, west64)) {
                    for (const MvRow& r : orows)
                        w1 = std::max(w1, (int)((r.run.width64 + 63) >> 6) - jumbled(r.run, r.b, p, ot, x));
                    on = orows.size();
                    h1 = (int)on * rp + sub;
                    if (!both && j < 32 && in_band() && spaced()) {
                        Rect u = bb.unite(ob);
                        kept = clears(ly, orr, w1, h1, framed) && u.x1 - u.x0 <= width && u.y1 - u.y0 <= span;
                    }
                }
                if (!kept) {
                    fits = mv_rows(t, ot, wide, orows, look.engine, ly.split, {}, 0, std::nullopt, {}, false, west64) &&
                           fits;
                    w1 = both ? w1 : 0;
                    for (const MvRow& r : orows)
                        w1 = std::max(w1, (int)((r.run.width64 + 63) >> 6));
                    on = std::max(both ? on : 0, orows.size());
                    fits = fits && in_band();
                    h1 = (int)on * rp + sub;
                }
                for (int y = x + 1; y < (int)mv_plan_->lines.size() && mv_plan_->lines[(size_t)y].piece; y++) {
                    std::string_view pt = w.line(mv_plan_->lines[(size_t)y].main);
                    size_t was = on;
                    fits = mv_rows(t, pt, wide, orows, look.engine, ly.split, {}, 0, std::nullopt, {}, false, west64) &&
                           fits;
                    for (const MvRow& r : orows)
                        w1 = std::max(w1, (int)((r.run.width64 + 63) >> 6));
                    on = orows.size();
                    fits = fits && in_band();
                    on = std::max(was, on);
                    h1 = (int)on * rp + sub;
                }
            }
            fits = (kept || spaced()) && fits;
            if (kept)
                s.drawn |= 1u << j;
            seen.push_back({ob, orr, o.show + omoved});
            bb = bb.unite(ob);
        }
        return fits;
    };
    auto whole = [&](int p, int ex, int ey, bool cols, bool capped, int wide, int rmax, int w0, int h0, int rx,
                     int ry, bool framed) {
        if (int bk = 0, bn = 1; chain(*lay, bk, bn) && bk == 0) {
            const MvPart& q = lay->part[lay->stack ? l.part % lay->parts : std::min<int>(l.part, lay->parts - 1)];
            int kx = q.anchor % 3, ky = q.anchor / 3;
            Rect bb{-w0 * kx / 2, -h0 * ky / 2, w0 - w0 * kx / 2, h0 - h0 * ky / 2};
            if (!block_box(*lay, bn, p, ex, ey, cols, capped, wide, rmax, framed, false, bb) || bb.x1 - bb.x0 > width ||
                bb.y1 - bb.y0 > span)
                return false;
        }
        return lay->box.kind != MvBoxKind::Disc || mv_disc(rx, ry, p, lay->box) <= kMvFitW;
    };
    bool vert = false;
    size_t used = from;
    VerticalLine subl = sub.empty() || (kind != MvKind::Vert && kind != MvKind::Lead)
                            ? VerticalLine{}
                            : fonts_.vertical(turn(ss), sub, span * 64, pitch_of(ss.px) * 64);
    int subw = (subl.width64 + 63) >> 6;
    uint32_t vsub = (uint32_t)sub.size();
    bool twin_ruby = l.pair > phrase && mv_plan_->lines[(size_t)l.pair].ruby >= 0;
    bool tracked = (lay->pitch ? lay->pitch - kOne : tok::mvVertTrack) >= 0;
    int cjks = 0;
    for (const char *c = rest.data(), *e = c + rest.size(); a.r0 && c < e;) {
        uint32_t cp = utf8_next(c, e);
        cjks += cjk_cp(cp) && !mark_cp(cp);
    }
    bool fitted = false, in_win = wk == 1 || (wk >= 2 && lay->win_dy) || a.wz > 0,
         alone = a.wz > 0 && lay->parts > 1 && !lay->stack;
    for (uint8_t j = 0; alone && j < lay->parts; j++)
        if (Rect wj; &lay->part[j] != &pp && mv_window(look, l.layout, lay->part[j], wj) == wk && same_rect(wj, win))
            alone = false;
    auto fit = [](int x, int lo, int hi) { return lo > hi ? (lo + hi) / 2 : std::clamp(x, lo, hi); };
    MvDisc disc1, disc1f;
    auto ink_on = [](auto& o, const Rect& b, bool same) {
        if (o.n && (same || o.n == (int)std::size(o.g)))
            o.g[o.n - 1] = o.g[o.n - 1].unite(b);
        else
            o.g[o.n++] = b;
    };
    if (const MvSlot* o = !a.foot && l.part == 1 && mv_duo(*lay) ? part_slot(0) : nullptr;
        o && o->phrase >= 0 && !o->ink.empty() && !o->boxes.empty() && mv_duo(mv_layout(look, o->layout))) {
        disc1.x = (o->boxes[0].x0 + o->boxes[0].x1) / 2;
        disc1.y = (o->boxes[0].y0 + o->boxes[0].y1) / 2;
        disc1.d = o->boxes[0].x1 - o->boxes[0].x0;
        disc1.px = o->px;
        int run = -1;
        for (const MvGlyph& q : o->g) {
            ink_on(disc1, {q.box.x0 + o->x, q.box.y0 + o->y, q.box.x1 + o->x, q.box.y1 + o->y}, q.run == run);
            run = q.run;
        }
        disc1.cols = o->vert;
        disc1.on = true;
        disc1f = disc1;
        if constexpr (kMvCapped) {
            int dx = o->fit_x - o->x, dy = o->fit_y - o->y;
            disc1f.x += dx;
            disc1f.y += dy;
            for (Rect& r : disc1f.g)
                r = {r.x0 + dx, r.y0 + dy, r.x1 + dx, r.y1 + dy};
        }
    }
    mate_d = disc1.on ? disc1.d : l.part == 0 && a.next && !a.foot ? a.next->d : 0;
    struct Foot {
        int w = 0, h = 0, rx = 0, ry = 0, x0 = 0, y0 = 0;
        Rect g[8] = {};
        int n = 0;
    };
    Foot colf;
    auto disc_of = [&](const Foot& o) {
        MvReach r = travel(*lay, st.px, o.w, o.h, mv_moved(look, *lay, l), 0, 0, 0, -o.x0, -o.y0);
        int rim = mv_fit(look.engine && lay->margin ? px(lay->margin) : m);
        MvDisc e;
        e.d = shared(mv_disc(o.rx, o.ry, st.px, lay->box));
        e.px = st.px;
        e.peak = std::max(std::max(r.l - o.x0, o.w + o.x0 + r.r), std::max(r.t - o.y0, o.h + o.y0 + r.b));
        e.room = {std::max(rim, r.l) - o.x0, std::max(rim, r.t) - o.y0, kMvFitW - std::max(rim, r.r) - o.x0 - o.w,
                  kMvFitH - std::max(rim, r.b) - o.y0 - o.h};
        e.on = r.held && e.room.x0 <= e.room.x1 && e.room.y0 <= e.room.y1;
        e.over = std::max({0, e.room.x0 - e.room.x1, e.room.y0 - e.room.y1, r.held ? 0 : e.d - kMvFitW});
        return e;
    };
    auto pairs = [&] {
        return !a.foot && a.pin < 0 && mv_duo(*lay) && (l.part == 1 ? disc1.on : l.part == 0 && a.next);
    };
    auto paired = [&](const Foot& o) {
        MvDisc e = disc_of(o);
        int x = 0, y = 0;
        if (l.part == 1)
            return e.on ? mv_pair(*lay, kMvCapped ? disc1f : disc1, e, x, y, kMvFitW, kMvFitH)
                        : (double)kMvFitW + kMvFitH + e.over;
        e.x = fit(fx_round(fx_mul(lay->part[0].ax, fx_int(kMvFitW))), e.room.x0, e.room.x1);
        e.y = fit(fx_round(fx_mul(lay->part[0].ay, fx_int(kMvFitH))), e.room.y0, e.room.y1);
        for (int k = 0; k < o.n; k++)
            e.g[k] = {o.g[k].x0 + e.x, o.g[k].y0 + e.y, o.g[k].x1 + e.x, o.g[k].y1 + e.y};
        e.n = o.n;
        e.cols = kind == MvKind::Vert;
        MvDisc next = *a.next;
        mv_even(next, e.d, mv_pop_peak(*lay));
        return mv_pair(*lay, e, next, x, y, kMvFitW, kMvFitH);
    };
    double short_of = 0;
    int short_at = -1;
    bool short_rows = false;
    auto missed = [&](size_t k, bool rows_try, double v) {
        if (short_at < 0 || v < short_of) {
            short_of = v;
            short_at = (int)k;
            short_rows = rows_try;
        }
    };
    auto mate_step = [](int p1, int p2) { return fx_round(fx_mul(tok::mvBlockX, (fx_int(p1) + fx_int(p2)) / 2)); };
    auto mate_drop = [](int p) { return fx_round(fx_mul(tok::mvBlockY, fx_int(p))); };
    auto crosses = [](const Rect& x, const Rect& y, int p) {
        int gap = fx_round(fx_mul(kMvApart, fx_int(p)));
        return !Rect{x.x0 - gap, x.y0 - gap, x.x1 + gap, x.y1 + gap}.intersect(y).empty();
    };
    struct MvMate {
        int p = 0;
        fx g = kOne;
        bool ok = false;
        VerticalLine v;
        Rect box;
    };
    auto pair_shape = [&](int k, int p, fx g, MvMate& e) {
        const MvLine& o = mv_plan_->lines[(size_t)k];
        const MvLayout& oy = mv_layout(look, o.layout);
        std::string_view oh, orest = w.line(o.main), osub = mv_sub(w, o).text;
        TextStyle t = st, lt = st, os = ss;
        VerticalLine olv;
        t.px = p;
        e.p = p;
        e.g = g;
        int otop = 0, lw = 0, band = o.ruby >= 0 ? ruby_band(p, g) : 0;
        if (o.kind == MvKind::Lead && lead_head(orest, false, oh, orest)) {
            lt.px = mv_px(oy.lead, g);
            olv = fonts_.vertical(lt, oh, 0, pitch_of(lt.px) * 64);
            lw = (olv.width64 + 63) >> 6;
            otop = ((olv.height64 + 63) >> 6) + fx_round(fx_mul(oy.lead_gap, fx_int(lt.px)));
        }
        int over = o.kind == MvKind::Vert && oy.rules ? 2 * mv_dim(tok::mvRuleOver) : 0,
            colp = oy.line_pitch ? fx_round(fx_mul(oy.line_pitch, fx_int(p)))
                   : o.kind == MvKind::Vert ? mate_step(p, p)
                                            : pitch_of(p),
            high = span - otop - over - (o.kind == MvKind::Vert ? mate_drop(p) : 0);
        if (oy.tall)
            high = std::min(high, fx_round(fx_mul(oy.tall, fx_int(p))));
        e.v = orest.empty() ? VerticalLine{} : fonts_.vertical(turn(t), orest, high * 64, colp * 64);
        e.ok = orest.empty() ? !oh.empty() : e.v.fits && (o.kind != MvKind::Vert || e.v.cols.size() <= 1);
        int dx = oh.empty() || e.v.cols.empty() ? 0 : lw / 2 - (e.v.cols[0].x64 >> 6);
        Rect lb, rb;
        for (const VerticalLine::G& q : olv.g)
            if (!q.box.empty())
                lb = lb.empty() ? q.box : lb.unite(q.box);
        for (const VerticalLine::G& q : e.v.g)
            if (Rect b{q.box.x0 + dx, q.box.y0 + otop, q.box.x1 + dx, q.box.y1 + otop}; !q.box.empty())
                rb = rb.empty() ? b : rb.unite(b);
        if (!lb.empty() && band)
            lb.x1 += ruby_band(lt.px, g);
        if (!rb.empty() && band) {
            rb.x0 -= o.kind == MvKind::Vert || e.v.cols.size() > 1 ? band : 0;
            rb.x1 += o.kind == MvKind::Vert ? 0 : band;
        }
        e.box = lb.empty() ? rb : rb.empty() ? lb : lb.unite(rb);
        if (!osub.empty() && !e.box.empty()) {
            os.px = mv_px(tok::mvSub, g);
            VerticalLine u = fonts_.vertical(turn(os), osub, span * 64, pitch_of(os.px) * 64);
            e.box.x0 -= ((u.width64 + 63) >> 6) + pitch_of(p) - p;
            e.box.y1 = std::max(e.box.y1, otop + (int)((u.height64 + 63) >> 6));
        }
    };
    std::list<MvMate> mates;
    auto pair_box = [&](int p, fx g) -> const MvMate& {
        for (const MvMate& e : mates)
            if (e.p == p && e.g == g)
                return e;
        mates.emplace_back();
        pair_shape(l.pair, p, g, mates.back());
        return mates.back();
    };
    auto mate_walk = [&](int k, auto get, auto fits, int& p2, fx& g2) {
        const MvLine& o = mv_plan_->lines[(size_t)k];
        const MvLayout& oy = mv_layout(look, o.layout);
        int bottom = 0;
        for (const MvTry& t : mv_ladder(look, oy, o.kind, latin, 0, lgc))
            if (t.column && get(mv_px(t.z, t.g), t.g).ok) {
                bottom = mv_px(t.z, t.g);
                break;
            }
        for (const MvTry& t : mv_ladder(look, oy, o.kind, latin, 1, lgc)) {
            int p = mv_px(t.z, t.g);
            if (!bottom || p < bottom)
                break;
            if (!t.column)
                continue;
            if (const MvMate& e = get(p, t.g); e.ok && fits(e)) {
                p2 = p;
                g2 = t.g;
                return true;
            }
        }
        if (!bottom || !fits(get(bottom, kOne)))
            return false;
        p2 = bottom;
        g2 = kOne;
        return true;
    };
    auto mate_fits = [&](const MvMate& e, int k, int ruled, bool framed, int room_x) {
        const MvLine& o = mv_plan_->lines[(size_t)k];
        int band = o.ruby >= 0 ? ruby_band(e.p, e.g) : 0, mw = e.box.x1 - e.box.x0, mh = e.box.y1 - e.box.y0;
        return ruled + mate_step(st.px, e.p) + (e.p - st.px) / 2 + band <= width &&
               (!framed || ruled + band <= room_x) &&
               (e.g == kOne ||
                clears(*lay, travel(*lay, e.p, mw, mh, mv_moved(look, *lay, o), 0, 0), mw, mh, framed || in_win));
    };
    int scanned = 0, p2 = 0;
    fx g2 = kOne;
    auto col_fit = [&](size_t k, bool framed) {
        st.px = mv_px(tries[k].z, zf);
        scanned++;
        int over = kind == MvKind::Vert && lay->rules ? 2 * mv_dim(tok::mvRuleOver) : 0;
        int colp = kind == MvKind::Vert ? fx_round(fx_mul(tok::mvBlockX, fx_int(st.px))) : pitch_of(st.px);
        if (lay->line_pitch)
            colp = fx_round(fx_mul(lay->line_pitch, fx_int(st.px)));
        bool walk = a.r0 && kind == MvKind::Vert && l.pair > phrase,
             beside = a.r0 && kind == MvKind::Vert && l.pair >= 0 && l.pair < phrase && prior && prior->vert;
        int high = span - top - over - (beside ? mate_drop(st.px) : 0), room_x = width;
        if (lay->tall)
            high = std::min(high, fx_round(fx_mul(lay->tall, fx_int(st.px))));
        if (framed) {
            int pads = lay->box.kind != MvBoxKind::Bar ? 0
                                                       : fx_round(fx_mul(lay->box.lead, fx_int(st.px))) +
                                                             fx_round(fx_mul(lay->box.tail, fx_int(st.px)));
            high = std::min(high, mv_fit(frame.y1 - frame.y0) - top - over - pads);
            room_x = mv_fit(frame.x1 - frame.x0);
        }
        if (subw)
            vsub = 0;
        for (size_t gi = 0; subw && gi < subl.g.size(); gi++) {
            uint32_t b1 = gi + 1 < subl.g.size() ? subl.g[gi + 1].byte : (uint32_t)sub.size();
            if (subl.g[gi].box.y1 <= high && b1 > subl.g[gi].byte)
                vsub += b1 - subl.g[gi].byte;
        }
        if (a.r0 && tracked && (int64_t)cjks * st.px > 2 * (int64_t)high)
            return false;
        int fill = shared(fx_round(fx_mul(lay->box.w, fx_int(st.px)))),
            rim = fx_round(fx_mul(lay->box.lead, fx_int(st.px)));
        ColumnFit words_fit{lay->cols, 8 * st.px * 64, (fill - 2 * rim) * 64};
        v = rest.empty() ? VerticalLine{}
                         : fonts_.vertical(turn(st), rest, high * 64, colp * 64, lay->cols ? &words_fit : nullptr);
        int rbands = (ruby.empty() ? 0 : v.cols.size() > 1 ? 2 : 1) + (twin_ruby && !walk ? 1 : 0),
            pw = l.pair < 0 || walk ? 0 : beside ? mate_step(prior->px, st.px) + (prior->px - st.px) / 2 : colp;
        int ruled = ((v.width64 + 63) >> 6) + pw + (subw ? subw + pitch_of(st.px) - st.px : 0) +
                    rbands * ruby_band(st.px, zf) +
                    (lay->rules ? 2 * (mv_dim(tok::mvRuleGap) + std::max(1, fx_round(tok::mvRule))) : 0);
        bool ok = rest.empty() ? !head.empty()
                               : v.fits && (kind != MvKind::Vert || ruled <= width) &&
                                     (!framed || ruled - pw <= room_x) && (!beside || v.cols.size() <= 1);
        if (ok && look.engine && lay->single && v.cols.size() > 1 && tries[k].z > lay->min_size)
            ok = false;
        if (ok && kind == MvKind::Vert && l.pair > phrase && !walk) {
            twin = fonts_.vertical(turn(st), w.line(mv_plan_->lines[(size_t)l.pair].main),
                                   (span - top - over - mate_drop(st.px)) * 64, colp * 64);
            ok = twin.fits && twin.cols.size() <= 1;
        }
        if (ok && walk) {
            auto fits = [&](const MvMate& e) { return mate_fits(e, l.pair, ruled, framed, room_x); };
            ok = v.cols.size() <= 1 && mate_walk(l.pair, pair_box, fits, p2, g2);
            if (ok)
                twin = pair_box(p2, g2).v;
        }
        int band = ruby.empty() ? 0 : ruby_band(st.px, zf), lb = v.cols.size() > 1 ? band : 0,
            mw = (v.width64 + 63) >> 6, sx = subw ? subw + pitch_of(st.px) - st.px : 0,
            h0 = ((v.height64 + 63) >> 6) + top, hsub = subw ? ((subl.height64 + 63) >> 6) + top : 0;
        colf = {mw + band + lb + sx, std::max(h0, hsub), mw / 2 + std::max(band, lb + sx), std::max(h0, hsub) - h0 / 2,
                -(mw / 2 + lb + sx), -(h0 / 2)};
        if (mv_duo(*lay)) {
            colf = {colf.w, colf.h, (colf.w + 1) / 2, (colf.h + 1) / 2, -(colf.w / 2), -(colf.h / 2)};
            for (size_t c = 0; c < v.cols.size(); c++) {
                int x = colf.x0 + sx + lb + (int)((v.cols[c].x64 + 32) >> 6) - st.px / 2, y = colf.y0 + top;
                ink_on(colf, {x - (c ? band : 0), y, x + st.px + (c ? 0 : band), y + ((v.cols[c].len64 + 63) >> 6)},
                       false);
            }
            if (subw)
                ink_on(colf, {colf.x0, colf.y0, colf.x0 + subw, colf.y0 + hsub}, false);
            ok = ok && mv_disc(colf.rx, colf.ry, st.px, lay->box) <= fill;
        }
        if (ok && a.r0) {
            int ey = head.empty() ? st.px : ls.px;
            ok = whole(st.px, ey, ey, true, false, 0, 0, colf.w, h0, colf.rx, colf.ry, framed || in_win);
            int lw0 = head.empty() ? 0 : (int)((lv.width64 + 63) >> 6), lead_at = 0;
            for (size_t c = 0; lw0 && c < v.cols.size(); c++)
                lead_at = std::max(lead_at, st.px / 2 - (int)((v.cols[c].x64 + 32) >> 6) - lw0 / 2 +
                                                (int)(v.cols[0].x64 >> 6));
            if (ok)
                ok = clears(*lay,
                            travel(*lay, st.px, colf.w, colf.h, mv_moved(look, *lay, l), head.empty() ? 0 : ls.px, lw0,
                                   lead_at, -colf.x0, -colf.y0),
                            colf.w, colf.h, framed || in_win);
        }
        if (double by = ok && pairs() ? paired(colf) : 0; by > 0) {
            missed(k, false, by);
            ok = false;
        }
        return ok;
    };
    bool framed = !frame.empty() && (kind == MvKind::Vert || kind == MvKind::Lead);
    if ((!a.r0 || a.r0->vert) && a.wz <= 0 && !a.pin_rows && (kind == MvKind::Vert || kind == MvKind::Lead))
        for (size_t k = from; k < tries.size() && !vert; k++)
            if (tries[k].column) {
                used = k;
                vert = col_fit(k, framed && a.r0);
            }
    bool spills = framed && !a.r0 && a.wz <= 0 && wk >= 2 && (lay->fallback != kMvNone || lay->flat != kMvNone);
    if (vert && framed) {
        fitted = a.r0 || col_fit(used, true);
        if (!fitted)
            col_fit(used, false);
        in_win = in_win || fitted;
        f.spill = !fitted && spills;
        f.z = tries[used].z;
    }
    if (a.r0 && a.r0->vert && !vert)
        return false;
    if (!vert) {
        if (uint8_t to = lay->fallback != kMvNone ? lay->fallback : a.r0 || a.wz > 0 ? lay->flat : kMvNone;
            to != kMvNone) {
            lay = &mv_layout(look, to);
            kind = mv_kind(lay->form);
        }
        head = {};
        top = 0;
    }
    int sp = pitch_of(ss.px);
    bool sub_cut = false, ruby_cut = false, lead_cut = false;
    uint32_t main_kept = 0, sub_kept = 0, ruby_text = 0, two_kept = UINT32_MAX;
    std::vector<MvRow> rows, under, two;
    s.grow = lay->widen_long && l.hold >= ms(lay->widen_after_ms) ? lay->widen_long : lay->widen;
    int across = kind == MvKind::Small && s.grow ? (int)((int64_t)width * kOne / (kOne + s.grow)) : width;
    if (look.engine && kind == MvKind::Big && lay->part[0].place == MvPlace::Edge)
        across = kMvFitW;
    bool boxed = !vert && !frame.empty() && (a.wz > 0 || (a.r0 && lay->own_y));
    int roomw = boxed ? std::min(width, mv_fit(frame.x1 - frame.x0)) : width;
    if (boxed)
        across = std::min(across, roomw);
    Dir sub_dir = base_dir(sub);
    auto cut_sub = [&](int wide) {
        sub_cut = false;
        sub_kept = 0;
        two_kept = UINT32_MAX;
        if (!vert && !sub.empty() && look.engine) {
            size_t most = mv_duo(*lay) ? 4 : 2;
            mv_rows(ss, sub, wide, under, true);
            if (under.size() > most) {
                under.resize(most);
                under.back().run = mv_dots(ss, sub.substr(under.back().b), wide, {}, &sub_kept, sub_dir);
                sub_cut = true;
            }
        } else if (!vert && !sub.empty()) {
            under.assign(1, MvRow{0, fonts_.run(ss, sub, sub_dir)});
            if (under.back().run.width64 > (int64_t)wide * 64) {
                under.back().run = mv_dots(ss, sub, wide, {}, &sub_kept, sub_dir);
                sub_cut = true;
            }
            mv_rows(ss, sub, wide, two, true);
            if (two.size() > 2) {
                two.resize(2);
                two.back().run = mv_dots(ss, sub.substr(two.back().b), wide, {}, &two_kept, sub_dir);
            }
        }
    };
    int wrapped = lay->wrap ? std::min(across, fx_round(fx_mul(lay->wrap, fx_int(mv_px(lay->size, kOne))))) : across;
    cut_sub(mv_duo(*lay) ? wrapped : across);
    int room = span - (sub.empty() ? 0 : std::max<int>(1, (int)under.size()) * sp);
    if (boxed)
        room -= std::max(0, span - mv_fit(frame.y1 - frame.y0));
    bool held = vert, cut = false;
    int band = look.engine ? room : fx_round(fx_mul(tok::mvBigBand, fx_int(kMvFitH))) - (span - room), roof = room;
    int rows_max = mv_rows_cap(look, *lay);
    auto row_pitch = [&](int p) {
        return (look.engine && lay->line_pitch ? fx_round(fx_mul(lay->line_pitch, fx_int(p))) : pitch_of(p)) +
               (vert || ruby.empty() ? 0 : pitch_of(ruby_px(p, zf)));
    };
    std::string_view body = main;
    Dir body_dir = base_dir(main);
    TextStyle hs = st;
    GlyphRun hrun;
    int hw = 0;
    size_t head_at = 0, lead_len = 0;
    std::string_view lh;
    if (look.engine && lay->lead && kind == MvKind::Small && lead_head(main, true, lh, body)) {
        const char *c = lh.data(), *le = c + lh.size();
        uint32_t mark = utf8_next(c, le), first = mark;
        while (c < le && !letter_cp(first))
            first = utf8_next(c, le);
        hs.px = mv_px(lay->lead, zf);
        head_at = (size_t)(lh.data() - main.data());
        lead_len = lh.size();
        hrun = fonts_.run(hs, lh, body_dir);
        if (cjk_cp(mark) && opens(mark) && mark != 0xFF62) {
            for (GlyphRun::G& q : hrun.g)
                q.x64 -= hs.px * 32;
            hrun.width64 -= hs.px * 32;
        }
        hw = ((hrun.width64 + 63) >> 6) + fx_round(fx_mul(lay->lead_gap, fx_int(hs.px)));
        if (!cjk_cp(first) && 2 * hw > width) {
            hrun = {};
            hw = 0;
            body = main;
            lead_cut = true;
        }
    }
    int bw = kPortraitW / kMvBands, bh = kPortraitH / kMvBands;
    auto add = [](std::vector<Rect>& v, const Rect& r) {
        if (std::none_of(v.begin(), v.end(), [&](const Rect& o) {
                return o.x0 == r.x0 && o.y0 == r.y0 && o.x1 == r.x1 && o.y1 == r.y1;
            }))
            v.push_back(r);
    };
    bool home = look.engine && lay->part[0].place >= MvPlace::Home, flip = home && lay->mirror.place >= MvPlace::Home;
    const MvSlot* first = home && l.part_first < phrase ? mv_find(l.part_first) : nullptr;
    int side = flip ? -1 : 0, pin = -1;
    for (const MvTakes& e : mv_takes_)
        if (flip && e.plan == mv_plan_) {
            pin = (size_t)l.part_first < e.pins.size() ? e.pins[(size_t)l.part_first] : -1;
            break;
        }
    if (pin >= 0)
        side = pin;
    else if (flip && first)
        side = first->mirror;
    else if (flip && l.part_first < phrase && mv_side_.plan_gen == mv_plan_gen_ && mv_side_.first == l.part_first)
        side = mv_side_.mirror;
    int upto = side < 0 ? l.part_last : phrase;
    int64_t walk0 = (side < 0 ? l.show : l.ms) + lag;
    if (!a.foot &&
        (mv_marks_.plan_gen != mv_plan_gen_ || mv_marks_.phrase != phrase || mv_marks_.upto != upto ||
         mv_marks_.gen != mv_gen_ || mv_marks_.takes != mv_takes_gen_ || mv_marks_.landed != mv_walk_.landed ||
         mv_marks_.lag != lag || mv_marks_.start != walk0)) {
        mv_marks_ = MvMarks{mv_plan_gen_, phrase, upto, mv_gen_, mv_takes_gen_, mv_walk_.landed, lag, walk0, {}, {}};
        if (int take = mv_take_of(mv_plan_, l.ms); take >= 0) {
            auto same = [](const MvPose& a, const MvPose& b) {
                return a.scale == b.scale && a.sx == b.sx && a.sy == b.sy && a.ax == b.ax && a.ay == b.ay &&
                       a.roll == b.roll;
            };
            int64_t at0 = walk0,
                    end = std::max(at0 + 1, mv_off_in(mv_plan_, upto, lag) + mv_out_in(mv_plan_, upto, lag)),
                    grid = mv_takes(mv_plan_)[(size_t)take].at;
            MvPose was{};
            for (int64_t at = at0;; at = std::min(end - 1, grid + ((at - grid) / kMvPathMs + 1) * kMvPathMs)) {
                MvPose ps = mv_pose(*mv_plan_, mv_takes(mv_plan_), at);
                if (at == at0 || !same(ps, was))
                    for (const auto& [px, py] : mv_walk_.subjects) {
                        double qx = 0, qy = 0;
                        mv_toview(ps, px, py, qx, qy);
                        Rect box = mv_face_box(qx, qy);
                        if (box.intersect(kScreen).empty())
                            continue;
                        add(mv_marks_.cells, mv_subject_cell(qx, qy));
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
    size_t chose = 0;
    auto head_x = [&](int p) {
        return hw && !vert && !ruby.empty() ? std::max(0, fonts_.descent(hs.px) - fonts_.descent(p)) : 0;
    };
    const std::function<int(const GlyphRun&, uint32_t)> none;
    std::function<int(const GlyphRun&, uint32_t)> shrink = [&](const GlyphRun& r, uint32_t b) {
        return jumbled(r, b, st.px, body, phrase);
    };
    if (look.engine && lay->rows_h)
        band = std::min(band, fx_round(fx_mul(lay->rows_h, fx_int(kMvFitH))) - (a.r0 ? (int)under.size() * sp : 0));
    bool cuts = a.r0 && !lay->kana && !lay->kana_low && !lay->split && (a.r0->text[3] > 0) == (hw > 0);
    auto miss = [&](size_t k, int wide) {
        int p = mv_px(tries[k].z, zf);
        int64_t w64 = a.r0->wide64 * p / std::max(1, a.r0->px) - 64 * (int64_t)a.r0->rows,
                row = (int64_t)std::max(1, wide - hw) * 64;
        int n = (int)std::max<int64_t>(1, (w64 + row - 1) / row), tall = n * row_pitch(p) + head_x(p);
        if (tall > mv_roof(look, kind, lgc, tries[k].capped, a.r0 && lay->rows_h, n, rows_max, tall, band, room))
            return true;
        int rw = (int)(std::max<int64_t>(0, w64) / n / 64) + hw, h0 = tall + (int)under.size() * sp;
        return !clears(*lay, travel(*lay, p, rw, h0, mv_moved(look, *lay, l), hw ? hs.px : 0, hw), rw, h0,
                       in_win || boxed);
    };
    auto span_of = [&](int& shrunk) {
        int rw = 0;
        for (const MvRow& r : rows) {
            int j = jumbled(r.run, r.b, st.px, body, phrase);
            shrunk += j;
            rw = std::max(rw, (int)((r.run.width64 + 63) >> 6) - j);
        }
        return rw;
    };
    auto rows_foot = [&](int rw) {
        int h0 = (int)rows.size() * row_pitch(st.px) + head_x(st.px) + (int)under.size() * sp,
            hm = ((int)rows.size() - 1) * row_pitch(st.px) + pitch_of(st.px);
        if (mv_duo(*lay)) {
            auto wide = [](const MvRow& r) { return (int)((r.run.width64 + 63) >> 6); };
            for (const MvRow& r : under)
                rw = std::max(rw, wide(r));
            Foot o{rw, h0, (rw + 1) / 2, (h0 + 1) / 2, -(rw / 2), -(h0 / 2)};
            auto row = [&](const MvRow& r, int y, int tall) {
                int half = (wide(r) + 1) / 2;
                ink_on(o, {-half, o.y0 + y, half, o.y0 + y + tall}, false);
            };
            int tall = pitch_of(st.px) + (ruby.empty() ? 0 : pitch_of(ruby_px(st.px, zf)));
            for (size_t r = 0; r < rows.size(); r++)
                row(rows[r], (int)r * row_pitch(st.px), tall);
            for (size_t r = 0; r < under.size(); r++)
                row(under[r], (int)rows.size() * row_pitch(st.px) + (int)r * sp, sp);
            return o;
        }
        return Foot{rw + hw, h0, (rw + hw + 1) / 2, h0 - hm / 2, -((rw + hw) / 2), -(hm / 2)};
    };
    auto indent = [&] { return lay->indent && !hw ? fx_round(fx_mul(lay->indent, fx_int(st.px))) : 0; };
    const bool own_west = !latin && (lay->pitch < kOne || (a.r0 && a.r0->west));
    bool west = own_west;
    auto west_of = [&] { return west ? flat(st.px, true) - flat(st.px, false) : 0; };
    auto parted = [&] {
        return lay->pitch && !latin && std::any_of(rows.begin(), rows.end(), [&](const MvRow& r) {
            uint32_t q = r.b;
            if (!q || q >= body.size())
                return false;
            while (q > 0 && ((unsigned char)body[--q] & 0xC0) == 0x80)
                continue;
            const char *x = body.data() + q, *y = body.data() + r.b, *e = body.data() + body.size();
            uint32_t prev = utf8_next(x, e), c = utf8_next(y, e);
            return mv_word(prev) && (mv_word(c) || mv_tied(prev, c));
        });
    };
    bool rough = false, torn = false, *ask = nullptr;
    auto breaks = [&](int wide, std::vector<MvRow>& out, bool sp,
                      const std::function<int(const GlyphRun&, uint32_t)>& less, uint32_t from = 0) {
        int in = indent(), ends = lay->box.kind == MvBoxKind::Pill && !hw
                                      ? wide - 2 * fx_round(fx_mul(lay->box.lead, fx_int(st.px)))
                                      : wide;
        auto past = [&](const MvRow& r) { return (r.run.width64 + 63) >> 6 > ends; };
        if (!in) {
            bool fits = mv_rows(st, body, wide, out, words, sp, less, from, body_dir, main, true, west_of(), ask);
            if (!fits || ends == wide || std::none_of(out.begin(), out.end(), past))
                return fits;
            bool least = !a.r0 && chose + 1 >= tries.size();
            if (!least && out.size() == 1)
                return false;
            std::vector<MvRow> inner;
            bool held_in =
                ends > 0 &&
                mv_rows(st, body, ends, inner, words, sp, less, from, body_dir, main, true, west_of(), ask) &&
                inner.size() <= out.size() + 1 && inner.back().run.g.size() > 1;
            if (held_in)
                out = std::move(inner);
            return held_in || least;
        }
        std::function<int(const GlyphRun&, uint32_t)> steps = [&](const GlyphRun& r, uint32_t b) {
            int k = (int)std::count_if(out.begin(), out.end(), [&](const MvRow& o) { return o.b < b; });
            return (less ? less(r, b) : 0) - k * in;
        };
        return mv_rows(st, body, wide, out, words, sp, steps, from, body_dir, main, true, west_of(), ask);
    };
    bool bal = false;
    uint32_t brk[3] = {};
    uint8_t brks = 0;
    int8_t split_tier = -1;
    auto lay_rows = [&](int wide, bool last) {
        held = vert;
        cut = false;
        west = own_west;
        torn = false;
        size_t soft = SIZE_MAX;
        int bk = 0, bn = 1;
        bool plain = false, taken = chain(*lay, bk, bn) && bk > 0;
        const fx floor = mv_least(*lay, latin);
        auto spent = [&](size_t k) {
            return k == tries.size() || 5 * mv_px(tries[k].z, zf) < 4 * mv_px(tries[soft].z, zf) ||
                   (!tries[k].near && tries[k].z < floor && tries[soft].z >= floor);
        };
        for (size_t k = 0; !held; k++) {
            if (soft != SIZE_MAX && !taken && spent(k)) {
                k = soft;
                taken = torn = true;
            }
            if (k == tries.size()) {
                if (!last || tries.empty() || west || a.r0 || bal || !parted())
                    break;
                west = true;
                k = 0;
            }
            if (tries[k].near && soft == SIZE_MAX && !taken && tries.size() > 1)
                continue;
            if (cuts && miss(k, wide))
                continue;
            chose = k;
            scanned++;
            rough = soft != SIZE_MAX && !taken;
            ask = plain || taken ? nullptr : &rough;
            st.px = mv_px(tries[k].z, zf);
            st.track64 = flat(st.px, latin);
            int tall = INT32_MAX;
            bool drawn = false;
            const auto& sh = lay->kana && ja && (lay->split || (a.r0 && shrinks)) ? shrink : none;
            if (bal && tries[k].capped) {
                rows.clear();
                tall = (brks + 1) * row_pitch(st.px) + head_x(st.px);
                std::shared_ptr<const TextLayout> mlay =
                    mv_levels(main, body_dir) ? fonts_.layout(st, main, body_dir) : nullptr;
                uint32_t body_at = (uint32_t)(body.data() - main.data());
                for (int r = 0; r <= brks; r++) {
                    uint32_t b0 = r ? brk[r - 1] : 0, b1 = r < brks ? brk[r] : (uint32_t)body.size();
                    std::string_view t = mv_trim(body.substr(b0, b1 - b0));
                    MvRow& o = rows.emplace_back(MvRow{(uint32_t)(t.data() - body.data()), {}});
                    o.run = mlay ? mv_span(fonts_, st, *mlay, body_at + o.b, body_at + o.b + (uint32_t)t.size())
                                 : fonts_.run(st, t, body_dir);
                    if ((o.run.width64 + 63) / 64 - jumbled(o.run, o.b, st.px, body, phrase) > wide - hw)
                        tall = INT32_MAX;
                }
            } else if (bal ? breaks(wide - hw, rows, false, shrink, 1) : breaks(wide - hw, rows, lay->split, sh)) {
                tall = (int)rows.size() * row_pitch(st.px) + head_x(st.px);
                drawn = bal || (sh && !lay->split);
            } else if (!bal && sh && !lay->split && !rough && breaks(wide - hw, rows, false, none)) {
                tall = (int)rows.size() * row_pitch(st.px) + head_x(st.px);
            }
            for (std::vector<MvRow> wider;; drawn = false) {
                held = tall <= mv_roof(look, kind, lgc, tries[k].capped, a.r0 && lay->rows_h, (int)rows.size(),
                                       rows_max, tall, band, room);
                roof = mv_roof(look, kind, lgc, tries[k].capped, false, (int)rows.size(), rows_max, tall, band, room);
                int rw = 0, shrunk = 0;
                bool duo2 = pairs();
                if ((a.r0 || duo2) && (held || drawn))
                    rw = span_of(shrunk);
                if (held && a.r0) {
                    int ey = st.px,
                        ex = lay->form != MvForm::Row && lay->form != MvForm::BigRow ? ey : mv_px(tries[k].z, kOne);
                    Foot o = rows_foot(rw);
                    held = whole(st.px, ex, ey, false, tries[k].capped, wide - hw, rows_max, o.w, o.h, o.rx, o.ry,
                                 in_win || boxed) &&
                           clears(*lay,
                                  travel(*lay, st.px, o.w, o.h, mv_moved(look, *lay, l), hw ? hs.px : 0, hw, 0, -o.x0,
                                         -o.y0),
                                  o.w, o.h, in_win || boxed);
                }
                if (double by = held && duo2 ? paired(rows_foot(rw)) : 0; by > 0) {
                    missed(k, true, by);
                    held = false;
                }
                if (held || !drawn || !shrunk || !breaks(wide - hw, wider, false, none, bal ? 1 : 0) ||
                    std::equal(wider.begin(), wider.end(), rows.begin(), rows.end(),
                               [](const MvRow& x, const MvRow& y) { return x.b == y.b; }))
                    break;
                rows = std::move(wider);
                tall = (int)rows.size() * row_pitch(st.px) + head_x(st.px);
            }
            if (plain) {
                soft = held ? k : soft;
                held = plain = false;
            } else if (!held && rough && soft == SIZE_MAX && !(tries[k].capped && rows_max < 2) &&
                       (rows.size() <= 3 || (int)rows.size() * row_pitch(st.px) + head_x(st.px) <= roof)) {
                plain = true;
                k--;
            }
        }
        int keep = std::max(1, (room - head_x(st.px)) / row_pitch(st.px));
        if (!held && (int)rows.size() > keep) {
            rows.resize((size_t)keep);
            rows.back().run =
                mv_dots(st, body.substr(rows.back().b), wide - hw - (keep - 1) * indent(), {}, &main_kept, body_dir,
                        body_dir == Dir::Rtl ? 0 : west_of());
            cut = true;
        }
    };
    if (look.engine)
        across = wrapped;
    bal = look.engine && lay->balance && !vert && body.size() <= kBidiParaMax && !rtl(body);
    if (look.engine && lay->kana_low && !bal) {
        int phrases = 1;
        bool gap = false;
        for (const char *c = main.data(), *e = c + main.size(); c < e;) {
            bool b = blank_cp(utf8_next(c, e));
            phrases += b && !gap;
            gap = b;
        }
        rows_max = std::min(rows_max, phrases);
    }
    if (bal && a.r0 && a.r0->tier >= 0) {
        std::copy(a.r0->brk, a.r0->brk + 3, brk);
        brks = a.r0->brks;
        split_tier = a.r0->tier;
    } else if (bal) {
        int P = mv_px(lay->size, kMvF), most = rows_max, taller = pitch_of(mv_px(tok::mvSub, kMvF)) - sp,
            bandf = band - (sub.empty() ? 0 : std::max<int>(1, (int)under.size()) * taller);
        TextStyle cs = st;
        cs.px = P;
        cs.track64 = flat(P, latin);
        GlyphRun run = fonts_.run(cs, body, Dir::Auto);
        std::vector<std::pair<uint32_t, size_t>> at;
        for (size_t gi = 0; gi < run.g.size(); gi++)
            at.push_back({run.g[gi].byte, gi});
        std::sort(at.begin(), at.end());
        std::vector<int64_t> sum(at.size() + 1, 0), lead(at.size() + 1, 0);
        for (size_t j = 0; j < at.size(); j++) {
            size_t gi = at[j].second;
            int64_t next = gi + 1 < run.g.size() ? run.g[gi + 1].x64 : run.width64, adv = next - run.g[gi].x64,
                    drawn = adv * kana_at(body, phrase, at[j].first, false) / kOne;
            sum[j + 1] = sum[j] + drawn;
            lead[j] = adv - drawn;
        }
        auto glyph_at = [&](uint32_t b) {
            return (size_t)(std::lower_bound(at.begin(), at.end(), std::pair<uint32_t, size_t>{b, 0}) - at.begin());
        };
        struct Pt {
            uint32_t b;
            int tier, ink;
            bool after;
            size_t start, stop;
        };
        auto kana_cp = [](uint32_t c) { return c >= 0x3041 && c <= 0x30FF && c != 0x30FB; };
        auto width_cut = [&](uint32_t q, uint32_t c) {
            return mv_glyph_cut(q, c) && kana_cp(q) && kana_cp(c) && q != 0x3063 && q != 0x30C3 && q != 0x30FC;
        };
        std::vector<Pt> pts;
        MvPast past;
        const uint32_t &prev = past.prev, &back = past.back;
        uint32_t script = 0, first = (uint32_t)body.size(), last = (uint32_t)body.size();
        int inks = 0;
        bool marked = false, bidi = mv_bidi(body), open = false;
        for (const char *p = body.data(), *e = p + body.size(); p < e;) {
            uint32_t b = (uint32_t)(p - body.data()), c = utf8_next(p, e);
            bool ink = !blank_cp(c) && !mark_cp(c);
            c = mv_quote(c, prev, p, e, open);
            if (b > 0 && ink && !mv_tied(prev, c)) {
                MvJoint j = mv_joint(past, c, p, e, inks);
                int t = mv_break(back, script, past.letter(), c, true, false, bidi)  ? 1
                        : mv_break(back, script, past.letter(), c, true, true, bidi) ? 2 + (j == MvJoint::Compound)
                        : width_cut(prev, c)                                         ? 3 + (j == MvJoint::Inside)
                                                                                     : 0;
                if (t)
                    pts.push_back({b, t, inks, !marked && particle_cp(prev), glyph_at(b), glyph_at(last)});
            }
            inks += ink;
            if (!blank_cp(c)) {
                first = std::min(first, b);
                last = (uint32_t)(p - body.data());
            }
            if (mark_cp(c)) {
                marked = true;
                continue;
            }
            past.step(c);
            script = mv_base(script, c);
            marked = false;
        }
        size_t g_first = glyph_at(first), g_last = glyph_at(last);
        struct Set {
            const Pt* cut[3] = {};
            int n = 0, after = 0;
            int64_t size = 0, wide = 0, thin = 0;
        };
        auto score = [&](Set& s) {
            s.thin = INT64_MAX;
            for (int r = 0; r <= s.n; r++) {
                if (s.n && (r < s.n ? s.cut[r]->ink : inks) - (r ? s.cut[r - 1]->ink : 0) < 2)
                    return false;
                size_t g0 = r ? s.cut[r - 1]->start : g_first, g1 = r < s.n ? s.cut[r]->stop : g_last;
                int64_t em = sum[g1] - sum[g0] + lead[g0];
                s.wide = std::max(s.wide, em);
                s.thin = std::min(s.thin, em);
            }
            s.size = std::min({(int64_t)across * 64 * 64 * P / std::max<int64_t>(1, s.wide),
                               (int64_t)bandf * 64 * kOne / ((s.n + 1) * (int64_t)lay->line_pitch), (int64_t)P * 64});
            return true;
        };
        auto beats = [](const Set& x, const Set& y, bool three) {
            if (x.size != y.size)
                return x.size > y.size;
            if (x.n != y.n)
                return x.n < y.n;
            if (three && x.after != y.after)
                return x.after > y.after;
            return x.wide != y.wide ? x.wide < y.wide : x.thin > y.thin;
        };
        std::vector<const Pt*> t1, pool[5];
        int ink0 = 0;
        for (const Pt& q : pts) {
            if (q.tier == 1 && q.ink - ink0 >= 2) {
                t1.push_back(&q);
                ink0 = q.ink;
            }
            for (int t = std::max(2, q.tier); q.tier >= 2 && t <= 4; t++)
                pool[t].push_back(&q);
        }
        if (!t1.empty() && inks - t1.back()->ink < 2)
            t1.pop_back();
        bool base = (int)t1.size() < most;
        Set best[5];
        bool got[5] = {};
        auto offer = [&](int t, const std::vector<const Pt*>& from, const int* ix, int k) {
            Set s;
            bool ok = t < 3;
            for (size_t i = 0; base && i < t1.size(); i++)
                s.cut[s.n++] = t1[i];
            for (int i = 0; i < k; i++) {
                s.cut[s.n++] = from[(size_t)ix[i]];
                ok = ok || from[(size_t)ix[i]]->tier == t;
            }
            if (!ok)
                return;
            std::sort(s.cut, s.cut + s.n, [](const Pt* x, const Pt* y) { return x->b < y->b; });
            for (int i = 0; i < s.n; i++)
                s.after += s.cut[i]->after;
            if (score(s) && (!got[t] || beats(s, best[t], t >= 3))) {
                best[t] = s;
                got[t] = true;
            }
        };
        auto combos = [](int n, int k, auto&& f) {
            if (k < 1 || k > n)
                return;
            int ix[3] = {};
            for (int i = 0; i < k; i++)
                ix[i] = i;
            for (;;) {
                f(ix);
                int i = k - 1;
                while (i >= 0 && ix[i] == n - k + i)
                    i--;
                if (i < 0)
                    return;
                ix[i]++;
                for (int j = i + 1; j < k; j++)
                    ix[j] = ix[j - 1] + 1;
            }
        };
        if (base && !t1.empty())
            offer(1, t1, nullptr, 0);
        else if (!base)
            combos((int)t1.size(), most - 1, [&](const int* ix) { offer(1, t1, ix, most - 1); });
        for (int k = 1; base && k < most - (int)t1.size(); k++) {
            for (int t = 2; t <= 4; t++)
                combos((int)pool[t].size(), k, [&](const int* ix) { offer(t, pool[t], ix, k); });
        }
        Set pick;
        score(pick);
        int won = 0;
        if (got[1] && best[1].size > pick.size) {
            pick = best[1];
            won = 1;
        }
        for (int t = 2; t <= 4; t++)
            if (got[t] && 4 * best[t].size >= 5 * pick.size) {
                bool word = t == 4 && got[3] && best[3].size > pick.size && 4 * best[4].size < 5 * best[3].size;
                won = word ? 3 : t;
                pick = best[won];
            }
        brks = (uint8_t)pick.n;
        for (int i = 0; i < pick.n; i++)
            brk[i] = pick.cut[i]->b;
        split_tier = (int8_t)won;
    }
    bool narrow = true;
    if (a.only >= 0 && !a.narrow) {
        lay_rows(roomw, true);
        narrow = false;
    } else {
        bool wider = !vert && kind == MvKind::Small && across < roomw;
        lay_rows(across, !wider);
        if (wider && (rows.size() > 2 || torn || (!held && !bal && parted()))) {
            lay_rows(roomw, true);
            narrow = false;
        }
    }
    if ((a.r0 || a.wz > 0) && !held)
        return false;
    if (!narrow)
        cut_sub(roomw);
    uint32_t sub_text = (uint32_t)(vert ? vsub : sub_cut ? under.back().b + sub_kept : sub.size()),
             two_text = two.empty() ? 0 : (uint32_t)(two_kept != UINT32_MAX ? two.back().b + two_kept : sub.size());
    if (a.r0 && std::max(sub_text, two_text) < a.r0->text[1])
        return false;
    if (!a.r0 && a.wz <= 0 && !vert && !held && short_at >= 0) {
        f.pin = short_at;
        f.pin_rows = short_rows;
    }
    if (a.foot) {
        int shrunk = 0;
        *a.foot = disc_of(vert ? colf : rows_foot(span_of(shrunk)));
        return true;
    }
    in_win = in_win || boxed;
    if (!vert && spills) {
        f.spill = true;
        f.z = tries[chose].z;
    }
    if (a.scan) {
        f.vert = vert;
        f.at = (int)(vert ? used : chose);
        f.px = st.px;
        f.torn = torn;
        f.capped = !vert && tries[chose].capped;
        f.narrow = narrow;
        f.scanned = scanned;
        return true;
    }
    if (int more = (int)(two.size() - std::min(two.size(), under.size())) * sp,
        tall = (int)rows.size() * row_pitch(st.px) + head_x(st.px);
        two.size() > 1 && held && tall <= roof - more) {
        under = std::move(two);
        sub_cut = two_kept != UINT32_MAX;
        sub_text = (uint32_t)(sub_cut ? under.back().b + two_kept : sub.size());
    }
    const MvBox& bbx = lay->box;
    int bem = hw ? hs.px : st.px, lift = -1, bpad = fx_round(fx_mul(bbx.pad, fx_int(bem))),
        bwide = fx_round(fx_mul(bbx.w, fx_int(bem)));
    bool pill = bbx.kind == MvBoxKind::Pill && rows.size() == 1;
    if (!vert && !ruby.empty() &&
        ((bbx.kind == MvBoxKind::Under && bbx.pad) || (bbx.kind == MvBoxKind::Cell && bbx.pad) || pill)) {
        bool seen[4] = {};
        for (const char *c = body.data(), *e = c + body.size(); c < e;) {
            int k = mv_script(utf8_next(c, e));
            seen[k ? k : strong] = true;
        }
        int rtop = 0, rlow = 0;
        for (int k = 0, any = 0; k < 4; k++)
            if (seen[k]) {
                int gu = 0, gd = 0;
                mv_glyph_reach(wt, ja, k, st.px, gu, gd);
                rtop = any ? std::min(rtop, gu) : gu;
                rlow = any ? std::max(rlow, gd) : gd;
                any = 1;
            }
        int rp = ruby_px(st.px, zf), bottom = pill ? (rtop + rlow) / 2 + bwide / 2 : rlow + bpad,
            more = std::max(0, bottom + fonts_.descent(rp) - fonts_.descent(st.px)),
            tall = (int)rows.size() * (row_pitch(st.px) + more) + head_x(st.px);
        if (held && tall <= roof)
            lift = more;
    }
    int pitch = row_pitch(st.px) + std::max(0, lift);
    std::vector<MvGlyph>& g = s.g;
    std::vector<Rect> rules;
    auto put = [&](const TextStyle& ts, uint16_t face, int angle, uint32_t gid, uint32_t byte, int ox, int oy,
                   Rect box, int run, uint8_t part) {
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
        q.part = part;
        g.push_back(q);
    };
    struct RubyCol {
        int axis = 0, a0 = 0, a1 = 0, side = 1, px = 0;
    };
    auto col_len = [](const VerticalLine& x) { return x.cols.empty() ? 0 : (x.cols[0].len64 + 63) >> 6; };
    auto ruby_cols = [&](const std::vector<MvGlyph>& src, const MvText& mt, const MvText& rt,
                         const std::vector<RubyCol>& cols, std::vector<MvGlyph>& out, uint32_t* shown, fx rz) {
        auto in_col = [&](const MvGlyph& q) { return q.part == 0 && q.run >= 0 && (size_t)q.run < cols.size(); };
        const MvGlyph* first = nullptr;
        for (const MvGlyph& q : src)
            if (in_col(q) && (!first || q.byte < first->byte))
                first = &q;
        if (!first)
            return;
        std::vector<RubySyl> ys = ruby_syls(mt, rt);
        std::vector<int> rp(cols.size());
        for (size_t r = 0; r < cols.size(); r++)
            rp[r] = ruby_px(cols[r].px, rz);
        int least = mv_floor(rz), step = std::max(1, mv_dim(fx_mul(tok::mvStep, rz)));
        for (bool again = true; again;) {
            out.clear();
            uint32_t got = 0;
            std::vector<int> end(cols.size(), INT32_MIN);
            std::vector<char> full(cols.size(), 0);
            int run = first->run;
            for (const RubySyl& y : ys) {
                const MvGlyph* a = nullptr;
                for (const MvGlyph& q : src)
                    if (in_col(q) && q.byte >= y.m0 && q.byte < y.m1 && (!a || q.byte < a->byte))
                        a = &q;
                if (y.m0 < y.m1 && !a)
                    continue;
                int r = a ? a->run : run;
                const RubyCol& c = cols[(size_t)r];
                std::string_view t = stripped(rt.text.substr(y.b0, y.b1 - y.b0));
                if (full[(size_t)r] || t.empty())
                    continue;
                rs.px = rp[(size_t)r];
                TextStyle ts = turn(rs);
                int p64 = pitch_of(rs.px) * 64, y0 = std::max(c.a0, end[(size_t)r]);
                if (a && !y.whole)
                    y0 = std::max(y0, (a->box.y0 + a->box.y1 - a->px) / 2);
                VerticalLine sv = fonts_.vertical(ts, t, 0, p64);
                uint32_t n = (uint32_t)t.size();
                if (y0 + col_len(sv) > c.a1) {
                    bool cross = !y.whole && std::any_of(src.begin(), src.end(), [&](const MvGlyph& q) {
                        return in_col(q) && q.byte >= y.m0 && q.byte < y.m1 && q.run != r;
                    });
                    full[(size_t)r] = !cross;
                    std::vector<uint32_t> at;
                    for (const char *p = t.data(), *e = p + t.size(); p < e;) {
                        uint32_t b = (uint32_t)(p - t.data()), cp = utf8_next(p, e);
                        if (b > 0 && !blank_cp(cp) && !mark_cp(cp))
                            at.push_back(b);
                    }
                    auto dots = [&](uint32_t b) { return std::string(stripped(t.substr(0, b))) + "…"; };
                    auto in = std::partition_point(at.begin(), at.end(), [&](uint32_t b) {
                        return y0 + col_len(fonts_.vertical(ts, dots(b), 0, p64)) <= c.a1;
                    });
                    if (in == at.begin())
                        continue;
                    sv = fonts_.vertical(ts, dots(*(in - 1)), 0, p64);
                    n = *(in - 1);
                }
                got += n;
                int dx = c.axis + c.side * ruby_off(c.px, rs.px) - rs.px / 2;
                uint32_t b0 = (uint32_t)(t.data() - rt.text.data());
                for (const VerticalLine::G& q : sv.g)
                    if (!q.box.empty()) {
                        MvGlyph o;
                        o.face = q.face;
                        o.angle = (int16_t)q.angle;
                        o.gid = q.gid;
                        o.byte = b0 + q.byte;
                        o.px = rs.px;
                        o.ox = ((q.x64 + 32) >> 6) + dx;
                        o.oy = ((q.y64 + 32) >> 6) + y0;
                        o.box = Rect{q.box.x0 + dx, q.box.y0 + y0, q.box.x1 + dx, q.box.y1 + y0};
                        o.run = kMvRubyRun + r;
                        o.along = o.oy;
                        o.part = 2;
                        o.anchor = a ? (int32_t)a->byte : -1;
                        o.at = y.ms;
                        out.push_back(o);
                    }
                end[(size_t)r] = y0 + col_len(sv) + (b0 + t.size() < y.b1 ? rs.px / 2 : 0);
                run = r;
            }
            again = false;
            for (size_t r = 0; r < cols.size(); r++)
                if (full[r] && rp[r] > least) {
                    rp[r] = std::max(least, rp[r] - step);
                    again = true;
                }
            ruby_cut = ruby_cut || (!again && std::find(full.begin(), full.end(), 1) != full.end());
            if (!again && shown)
                *shown += got;
        }
    };
    int col0 = 0;
    int64_t ruby_ns = 0;
    if (vert) {
        if (a.r0 && kind == MvKind::Vert && l.pair > phrase) {
            s.mate_px = p2;
            s.mate_g = g2;
        }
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
        if (!ruby.empty()) {
            bool beside = kind == MvKind::Vert && l.pair >= 0 && l.pair < phrase && prior && !prior->ink.empty();
            std::vector<RubyCol> rc((size_t)run0 + v.cols.size());
            if (!head.empty())
                rc[0] = {lw / 2, 0, top, 1, ls.px};
            for (size_t c = 0; c < v.cols.size(); c++)
                rc[(size_t)run0 + c] = {((v.cols[c].x64 + 32) >> 6) + dx, top, top + ((v.cols[c].len64 + 63) >> 6),
                                       c > 0 || beside ? -1 : 1, st.px};
            std::vector<MvGlyph> rg;
            int64_t t0 = prof::mono_ns();
            ruby_cols(g, mainw, rubyw, rc, rg, &ruby_text, zf);
            ruby_ns += prof::mono_ns() - t0;
            g.insert(g.end(), rg.begin(), rg.end());
        }
        int left = std::numeric_limits<int>::max();
        for (const MvGlyph& q : g)
            left = std::min(left, q.box.x0);
        VerticalLine u;
        if (!sub.empty() && left != std::numeric_limits<int>::max()) {
            u = std::move(subl);
            int ux = left - ((u.width64 + 63) / 64) - (pitch - st.px);
            for (const VerticalLine::G& q : u.g)
                if (!q.box.empty())
                    put(ss, q.face, q.angle, q.gid, q.byte, ((q.x64 + 32) >> 6) + ux, ((q.y64 + 32) >> 6) + top,
                        Rect{q.box.x0 + ux, q.box.y0 + top, q.box.x1 + ux, q.box.y1 + top}, 8 + q.col, true);
        }
        if (kind == MvKind::Vert && lay->rules && !(l.pair >= 0 && l.pair < phrase && prior && !prior->ink.empty())) {
            int gap = mv_dim(tok::mvRuleGap);
            int over = mv_dim(tok::mvRuleOver), rw = std::max(1, fx_round(tok::mvRule));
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
                int tp = s.mate_px ? s.mate_px : st.px, colp = mate_step(st.px, tp), dy = mate_drop(tp);
                int dx = col0 - colp - (twin.cols.empty() ? 0 : twin.cols[0].x64 >> 6);
                for (const VerticalLine::Col& c : twin.cols)
                    len = std::max(len, dy + (c.len64 >> 6));
                for (const VerticalLine::G& q : twin.g)
                    if (!q.box.empty()) {
                        MvGlyph c;
                        c.face = q.face;
                        c.angle = (int16_t)q.angle;
                        c.gid = q.gid;
                        c.byte = q.byte;
                        c.px = tp;
                        c.ox = ((q.x64 + 32) >> 6) + dx;
                        c.oy = ((q.y64 + 32) >> 6) + dy;
                        c.box = Rect{q.box.x0 + dx, q.box.y0 + dy, q.box.x1 + dx, q.box.y1 + dy};
                        s.mate.push_back(c);
                        x0 = std::min(x0, c.box.x0);
                    }
                if (twin_ruby) {
                    const MvLine& o = mv_plan_->lines[(size_t)l.pair];
                    std::vector<RubyCol> tc{{col0 - colp, dy, dy + col_len(twin), -1, tp}};
                    std::vector<MvGlyph> tw;
                    int64_t t0 = prof::mono_ns();
                    ruby_cols(s.mate, mv_text(w, o.main), mv_role_text(w, o.ruby), tc, tw, nullptr, s.mate_g);
                    ruby_ns += prof::mono_ns() - t0;
                    for (const MvGlyph& q : tw)
                        x0 = std::min(x0, q.box.x0);
                    s.mate.insert(s.mate.end(), tw.begin(), tw.end());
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
                if (sk >= 0 && (size_t)sk + 1 < takes.size())
                    s1 = std::min(s1, takes[(size_t)sk + 1].at);
                for (size_t k = 0; !s.held && k < mv_plan_->lines.size() && mv_plan_->lines[k].ms < s1; k++) {
                    const MvLine& o = mv_plan_->lines[k];
                    if ((int)k == phrase || o.ms < s0 || o.blank || o.kind != MvKind::Vert ||
                        (o.pair >= 0 && o.pair < (int)k))
                        continue;
                    uint64_t key = (uint64_t)(a.r0 != nullptr) << 63 | (uint64_t)k << 40 |
                                   (uint64_t)(uint32_t)zf << 16 | (uint32_t)st.px;
                    auto hit = mv_cols_.find(key);
                    if (hit == mv_cols_.end()) {
                        MvCol c;
                        c.a0 = std::numeric_limits<int>::max();
                        c.a1 = std::numeric_limits<int>::min();
                        VerticalLine ov = fonts_.vertical(turn(st), w.line(o.main), (span - 2 * over) * 64, cp * 64);
                        c.ok = ov.fits && !ov.cols.empty();
                        if (c.ok)
                            box(ov, 0, 0, c.a0, c.a1, c.ol);
                        if (c.ok && o.ruby >= 0 && c.a0 < c.a1) {
                            c.a1 += ruby_band(st.px, zf);
                            c.a0 -= ov.cols.size() > 1 ? ruby_band(st.px, zf) : 0;
                        }
                        if (std::string_view os = mv_sub(w, o).text; c.ok && !os.empty() && c.a0 < c.a1) {
                            VerticalLine ou = fonts_.vertical(turn(ss), os, span * 64, sp * 64);
                            box(ou, c.a0 - ((ou.width64 + 63) / 64) - (pitch - st.px), 0, c.a0, c.a1, c.ol);
                        }
                        if (c.ok && o.pair > (int)k) {
                            MvMate e;
                            int tp = st.px,
                                ruled = ((ov.width64 + 63) >> 6) + 2 * (gap + rw) +
                                        (o.ruby >= 0 ? (ov.cols.size() > 1 ? 2 : 1) * ruby_band(st.px, zf) : 0);
                            fx tg = zf;
                            auto get = [&](int p, fx g) -> const MvMate& {
                                pair_shape(o.pair, p, g, e);
                                return e;
                            };
                            auto fits = [&](const MvMate& q) { return mate_fits(q, o.pair, ruled, false, width); };
                            VerticalLine ot =
                                a.r0 && mate_walk(o.pair, get, fits, tp, tg)
                                    ? std::move(e.v)
                                    : fonts_.vertical(turn(st), w.line(mv_plan_->lines[(size_t)o.pair].main),
                                                      (span - 2 * over - dy) * 64, cp * 64);
                            box(ot,
                                (ov.cols[0].x64 >> 6) - mate_step(st.px, tp) -
                                    (ot.cols.empty() ? 0 : ot.cols[0].x64 >> 6),
                                mate_drop(tp), c.a0, c.a1, c.ol);
                            c.a0 -= mv_plan_->lines[(size_t)o.pair].ruby >= 0 ? ruby_band(tp, tg) : 0;
                        }
                        hit = mv_cols_.emplace(key, c).first;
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
        int first = hw ? 1 : 0, hx = head_x(st.px);
        uint32_t at = (uint32_t)(body.data() - main.data());
        for (size_t r = 0; r < rows.size(); r++)
            laid.push_back({&rows[r], &st, asc + (int)r * pitch + (r ? hx : 0), (int)r + first, false});
        for (size_t r = 0; r < under.size(); r++)
            laid.push_back({&under[r], &ss, (int)rows.size() * pitch + hx + fonts_.ascent(ss.px) + (int)r * sp,
                            (int)(rows.size() + r) + first, true});
        auto kana_of = [&](const Row& r, const GlyphRun::G& q, size_t gi) {
            return r.part ? kOne : kana_at(body, phrase, r.row->b + q.byte, gi == 0);
        };
        auto shrunk = [&](const Row& r, size_t gi) {
            const GlyphRun& run = r.row->run;
            int64_t next = gi + 1 < run.g.size() ? run.g[gi + 1].x64 : run.width64, adv = (next - run.g[gi].x64) >> 6;
            fx k = kana_of(r, run.g[gi], gi);
            return k != kOne ? (int)(adv - adv * kana_px(r.st->px, k) / std::max(1, r.st->px)) : 0;
        };
        std::vector<int> less((size_t)laid.size(), 0);
        int wide = 0;
        for (size_t i = 0; i < laid.size(); i++) {
            for (size_t gi = 0; gi < laid[i].row->run.g.size(); gi++)
                less[i] += shrunk(laid[i], gi);
            wide = std::max(wide, (laid[i].row->run.width64 + 63) / 64 - less[i]);
        }
        const bool back = body_dir == Dir::Rtl, mirror = hw && back;
        for (size_t i = 0; i < laid.size(); i++) {
            const Row& r = laid[i];
            int x0 = hw ? hw : (wide - (r.row->run.width64 + 63) / 64 + less[i]) / 2, shift = 0,
                drop = fx_round(fx_mul(lay->kana_drop, fx_int(r.st->px)));
            const int right = wide - (r.row->run.width64 + 63) / 64 + less[i];
            if (mirror)
                x0 = right;
            if (lay->indent && !hw && !r.part) {
                int in = (r.id - first) * fx_round(fx_mul(lay->indent, fx_int(st.px)));
                x0 = back ? right - in : in;
            }
            if (int kx = lay->part[std::min<int>(l.part, lay->parts - 1)].anchor % 3; lay->flush && !hw && kx != kMvMid)
                x0 = kx == kMvLeft && !back ? 0 : right;
            int zig = r.part ? 0 : fx_round(fx_mul(lay->zig, fx_int(r.st->px))) / 2, zn = 0, zo = 0;
            for (size_t gi = 0; gi < r.row->run.g.size(); gi++) {
                const GlyphRun::G& q = r.row->run.g[gi];
                TextStyle ts = *r.st;
                fx kk = kana_of(r, q, gi);
                bool low = kk != kOne;
                if (low)
                    ts.px = kana_px(ts.px, kk);
                int left = shift;
                shift += shrunk(r, gi);
                Rect b;
                if (!fonts_.glyph_box(q.face, ts.px, (int)q.gid, b) || b.empty())
                    continue;
                int ox = x0 + ((q.x64 + q.dx64 + 32) >> 6) - left, oy = r.base + (q.dy64 >> 6) + (low ? drop : 0);
                if (zig) {
                    const char *z1 = body.data() + body.size(),
                               *z0 = body.data() + std::min<size_t>(r.row->b + q.byte, body.size());
                    if (gi > 0 && q.byte == r.row->run.g[gi - 1].byte)
                        oy += zo;
                    else if (z0 < z1 && cjk_cp(utf8_next(z0, z1)))
                        oy += zo = zn++ & 1 ? zig : -zig;
                    else
                        zo = 0;
                }
                put(ts, q.face, 0, q.gid, (r.part ? 0 : at) + r.row->b + q.byte, ox, oy,
                    Rect{ox + b.x0, oy + b.y0, ox + b.x1, oy + b.y1}, r.id, r.part);
            }
        }
        int hpen = mirror ? wide + hw - ((hrun.width64 + 63) >> 6) : 0;
        for (const GlyphRun::G& q : hrun.g) {
            Rect b;
            if (!fonts_.glyph_box(q.face, hs.px, (int)q.gid, b) || b.empty())
                continue;
            int ox = hpen + ((q.x64 + q.dx64 + 32) >> 6), oy = asc + (q.dy64 >> 6);
            put(hs, q.face, 0, q.gid, (uint32_t)head_at + q.byte, ox, oy,
                Rect{ox + b.x0, oy + b.y0, ox + b.x1, oy + b.y1}, 0, false);
        }
        if (!ruby.empty() && !rows.empty()) {
            int64_t t0 = prof::mono_ns();
            int nr = (int)rows.size(), spare = std::max(0, across - wide) / 2, least = mv_floor(zf),
                step = std::max(1, mv_dim(fx_mul(tok::mvStep, zf)));
            auto row_of = [&](const MvGlyph& q) {
                int r = hw && q.run == 0 ? 0 : q.run - first;
                return q.part == 0 && r >= 0 && r < nr ? r : -1;
            };
            std::vector<RubySyl> ys = ruby_syls(mainw, rubyw);
            std::vector<const MvGlyph*> tie(ys.size(), nullptr);
            std::vector<int> x0s((size_t)nr, INT32_MAX), x1s((size_t)nr, INT32_MIN);
            for (const MvGlyph& q : g)
                if (int r = row_of(q); r >= 0) {
                    x0s[(size_t)r] = std::min(x0s[(size_t)r], q.box.x0);
                    x1s[(size_t)r] = std::max(x1s[(size_t)r], q.box.x1);
                    for (size_t k = 0; k < ys.size(); k++)
                        if (q.byte >= ys[k].m0 && q.byte < ys[k].m1 && (!tie[k] || q.byte < tie[k]->byte))
                            tie[k] = &q;
                }
            std::vector<int> sill((size_t)nr, INT32_MIN);
            int ltop = INT32_MAX, llow = INT32_MIN;
            for (const MvGlyph& q : g)
                if (int r = row_of(q); r >= 0 && lift >= 0) {
                    int up = 0, dn = 0;
                    reach(q, up, dn);
                    sill[(size_t)r] = std::max(sill[(size_t)r], q.oy + dn + bpad);
                    ltop = std::min(ltop, q.oy + up);
                    llow = std::max(llow, q.oy + dn);
                }
            if (pill && lift >= 0 && ltop <= llow)
                sill.assign(sill.size(), (ltop + llow) / 2 + bwide / 2);
            std::vector<MvGlyph> rg;
            rs.px = ruby_px(st.px, zf);
            for (bool again = std::any_of(x0s.begin(), x0s.end(), [](int x) { return x != INT32_MAX; }); again;) {
                rg.clear();
                ruby_text = 0;
                int drop = fonts_.descent(st.px) + fonts_.ascent(rs.px), gap = (fonts_.width64(rs, " ") + 63) >> 6;
                std::vector<int> end((size_t)nr, INT32_MIN);
                std::vector<char> full((size_t)nr, 0);
                for (size_t i = 0, j = 0, row = 0; i < ys.size(); i = j) {
                    j = i + 1;
                    while (j < ys.size() && ys[j - 1].joins)
                        j++;
                    const MvGlyph* a = nullptr;
                    bool paired = false;
                    for (size_t k = i; k < j; k++) {
                        a = a ? a : tie[k];
                        paired = paired || ys[k].m0 < ys[k].m1;
                    }
                    if (paired && !a)
                        continue;
                    int r = a ? row_of(*a) : (int)row, ux0 = INT32_MAX, ux1 = INT32_MIN;
                    for (size_t k = i; k < j && !ys[i].whole; k++)
                        for (const MvGlyph& q : g)
                            if (row_of(q) == r && q.byte >= ys[k].m0 && q.byte < ys[k].m1) {
                                ux0 = std::min(ux0, q.box.x0);
                                ux1 = std::max(ux1, q.box.x1);
                            }
                    std::string_view t = stripped(ruby.substr(ys[i].b0, ys[j - 1].b1 - ys[i].b0));
                    if (t.empty() || full[(size_t)r])
                        continue;
                    GlyphRun run = fonts_.run(rs, t, Dir::Auto);
                    int tw = (run.width64 + 63) >> 6,
                        x = ux0 <= ux1 ? (ux0 + ux1 - tw) / 2 : x0s[(size_t)r] == INT32_MAX ? 0 : x0s[(size_t)r];
                    if (mirror && ux0 > ux1 && x1s[(size_t)r] > INT32_MIN)
                        x = x1s[(size_t)r] - tw;
                    if (end[(size_t)r] > INT32_MIN)
                        x = std::max(x, end[(size_t)r] + gap);
                    x = mirror ? std::min(std::max(x, hw - spare), hw + wide + spare - tw) : std::max(x, -spare);
                    uint32_t n = (uint32_t)t.size();
                    if (mirror && tw > wide + 2 * spare) {
                        full[(size_t)r] = 1;
                        run = mv_dots(rs, t, wide + 2 * spare, {}, &n);
                        tw = (run.width64 + 63) >> 6;
                        if (tw > wide + 2 * spare)
                            continue;
                        x = hw + wide + spare - tw;
                    }
                    if (!mirror && x + tw > wide + spare) {
                        full[(size_t)r] = 1;
                        run = mv_dots(rs, t, wide + spare - x, {}, &n);
                        tw = (run.width64 + 63) >> 6;
                        if (x + tw > wide + spare)
                            continue;
                    }
                    ruby_text += n;
                    uint32_t tb = (uint32_t)(t.data() - ruby.data());
                    int base = sill[(size_t)r] > INT32_MIN
                                   ? sill[(size_t)r] + fonts_.descent(rs.px) + fonts_.ascent(rs.px)
                                   : asc + r * pitch + hx + drop;
                    for (const GlyphRun::G& q : run.g) {
                        Rect b;
                        if (!fonts_.glyph_box(q.face, rs.px, (int)q.gid, b) || b.empty())
                            continue;
                        size_t k = i;
                        while (k + 1 < j && ys[k + 1].b0 <= tb + q.byte)
                            k++;
                        MvGlyph o;
                        o.face = q.face;
                        o.gid = q.gid;
                        o.byte = tb + q.byte;
                        o.px = rs.px;
                        o.ox = x + ((q.x64 + q.dx64 + 32) >> 6);
                        o.oy = base + (q.dy64 >> 6);
                        o.box = Rect{o.ox + b.x0, o.oy + b.y0, o.ox + b.x1, o.oy + b.y1};
                        o.run = kMvRubyRun + r + first;
                        o.along = o.ox;
                        o.part = 2;
                        o.anchor = tie[k] ? (int32_t)tie[k]->byte : -1;
                        o.at = ys[k].ms;
                        rg.push_back(o);
                    }
                    end[(size_t)r] = x + tw;
                    row = (size_t)r;
                }
                again = rs.px > least && std::find(full.begin(), full.end(), 1) != full.end();
                ruby_cut = ruby_cut || (!again && std::find(full.begin(), full.end(), 1) != full.end());
                if (again)
                    rs.px = std::max(least, rs.px - step);
            }
            g.insert(g.end(), rg.begin(), rg.end());
            ruby_ns += prof::mono_ns() - t0;
        }
    }
    s.px = st.px;
    s.least = st.px;
    for (const MvGlyph& q : g)
        s.least = std::min(s.least, q.px);
    s.lead = head.empty() ? 0 : ls.px;
    s.kind = kind;
    s.rows = vert ? (int)v.cols.size() : (int)rows.size();
    s.vert = vert;
    s.cut = cut;
    if (g.empty())
        return false;
    std::stable_sort(g.begin(), g.end(), [](const MvGlyph& a, const MvGlyph& b) {
        return (a.part == 2) != (b.part == 2) ? b.part == 2 : a.run != b.run ? a.run < b.run : a.along < b.along;
    });
    size_t nruby = (size_t)std::count_if(g.begin(), g.end(), [](const MvGlyph& q) { return q.part == 2; });
    if (nruby &&
        std::none_of(g.begin(), g.end() - (std::ptrdiff_t)nruby, [](const MvGlyph& q) { return q.part == 0; })) {
        g.resize(g.size() - nruby);
        nruby = 0;
        if (g.empty())
            return false;
    }
    s.prof = zf;
    f.vert = vert;
    f.capped = !vert && tries[chose].capped;
    f.narrow = narrow;
    f.px = st.px;
    f.at = (int)(vert ? used : chose);
    f.torn = torn;
    f.rows = s.rows;
    f.west = west;
    f.g = zf;
    f.layout = (uint8_t)(lay - look.layouts);
    for (const MvRow& r : rows)
        f.wide64 += r.run.width64;
    f.part_px[0] = st.px;
    f.text[0] = (uint32_t)(vert || !cut ? main.size()
                                        : (size_t)(body.data() - main.data()) + rows.back().b + main_kept);
    f.part_px[1] = sub.empty() ? 0 : ss.px;
    f.text[1] = sub_text;
    for (const MvGlyph& q : g)
        if (q.part == 2)
            f.part_px[2] = f.part_px[2] ? std::min(f.part_px[2], q.px) : q.px;
    f.text[2] = nruby ? ruby_text : 0;
    f.part_px[3] = !head.empty() ? ls.px : hw ? hs.px : 0;
    f.text[3] = (uint32_t)(!head.empty() ? head.size() : hw ? lead_len : 0);
    f.cut[0] = cut;
    f.cut[1] = sub_cut;
    f.cut[2] = ruby_cut;
    f.cut[3] = lead_cut;
    std::copy(brk, brk + 3, f.brk);
    f.brks = brks;
    f.tier = split_tier;
    uint32_t seed = (uint32_t)hash64(ar_.title, hash64(ar_.artist));
    bool after = l.pair >= 0 && l.pair < phrase && prior && !prior->ink.empty();
    bool ruled = kind == MvKind::Vert && (!rules.empty() || s.held || after);
    int64_t mid[32] = {};
    int many[32] = {}, lo = -1, hi = -1;
    for (const MvGlyph& q : g)
        if (q.part != 2 && q.run >= 0 && q.run < 32) {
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
        if (look.engine && lay->sides != 7) {
            size_t opts[4], no = 0;
            for (size_t b = 0; b < 4; b++)
                if (lay->sides >> b & 1)
                    opts[no++] = b;
            side = no ? opts[(h >> 7) % no] : 2;
        }
        prev = side;
        g[k].sx = (int8_t)(side == 0 ? 1 : side == 1 ? -1 : 0);
        g[k].sy = (int8_t)(side == 2 ? 1 : side == 3 ? -1 : 0);
    }
    auto text_of = [&](const MvGlyph& q) { return q.part == 2 ? ruby : q.part ? sub : main; };
    auto cjk_at = [&](const MvGlyph& q) {
        std::string_view t = text_of(q);
        const char* c = t.data() + std::min<size_t>(q.byte, t.size());
        return c < t.data() + t.size() && cjk_cp(utf8_next(c, t.data() + t.size()));
    };
    auto joined = [&](const MvGlyph& a, const MvGlyph& b) {
        if (a.run == b.run && a.part == b.part && a.byte == b.byte)
            return true;
        if (a.run != b.run || a.part != b.part || ((a.part || !lgc) && (cjk_at(a) || cjk_at(b))))
            return false;
        std::string_view t = text_of(a);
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
    Rect bare = ink, twin_box;
    for (const MvGlyph& q : s.mate)
        twin_box = twin_box.empty() ? q.box : twin_box.unite(q.box);
    if (a.r0 && !twin_box.empty() && crosses(twin_box, bare, std::max(st.px, s.mate_px)))
        return false;
    for (const Rect& r : rules)
        ink = ink.unite(r);
    if (!vert)
        col0 = (ink.x0 + ink.x1) / 2;
    auto line_of = [&](auto keep) {
        Rect lr;
        for (const MvGlyph& q : g)
            if (q.part == 0 && keep(q)) {
                int up = 0, dn = 0;
                reach(q, up, dn);
                Rect b{q.box.x0, q.oy + up, q.box.x1, q.oy + dn};
                lr = lr.empty() ? b : lr.unite(b);
            }
        return lr;
    };
    Rect line = mv_duo(*lay) ? bare : line_of([](const MvGlyph&) { return true; });
    if (line.empty())
        line = bare;
    std::vector<int> unit(g.size(), 0);
    std::vector<Rect> ubox;
    std::vector<std::pair<int, uint8_t>> urow;
    auto units = [&](bool join) {
        ubox.clear();
        urow.clear();
        for (size_t k = 0; k < g.size(); k++) {
            if (g[k].part == 2) {
                unit[k] = -1;
                continue;
            }
            if (k > 0 && join && joined(g[k - 1], g[k])) {
                unit[k] = unit[k - 1];
                ubox.back() = ubox.back().unite(g[k].box);
                continue;
            }
            unit[k] = (int)ubox.size();
            ubox.push_back(g[k].box);
            urow.push_back({g[k].run, g[k].part});
        }
    };
    if (look.engine)
        units(true);
    std::vector<uint32_t> bytes[2];
    for (size_t k = 0; k < g.size() - nruby; k++)
        if (look.engine && k > 0 && unit[k] == unit[k - 1])
            bytes[g[k].part].back() = std::min(bytes[g[k].part].back(), g[k].byte);
        else
            bytes[g[k].part].push_back(g[k].byte);
    std::vector<int64_t> at[2];
    MvLine ml = l;
    ml.kind = kind;
    mv_stagger(mainw, ml, bytes[0], mv_plan_->dense, at[0], mv_plan_->median);
    mv_stagger(subt, l, bytes[1], mv_plan_->dense, at[1], mv_plan_->median);
    const MvLayout en = mv_entry(look, *lay, l.bare);
    std::vector<int64_t> starts, heard;
    size_t k[2] = {0, 0};
    if (look.engine) {
        for (const std::pair<int, uint8_t>& r : urow)
            starts.push_back(at[r.second][k[r.second]++]);
        for (size_t q = 0; nruby && q < g.size() - nruby; q++)
            heard.push_back(starts[(size_t)unit[q]]);
        for (size_t u = 0; en.reveal && u < starts.size(); u++)
            starts[u] = (int64_t)u * std::max<int64_t>(1, ms(en.stagger_ms));
        for (size_t q = 0; q < g.size() - nruby; q++)
            g[q].at = starts[(size_t)unit[q]];
    } else {
        for (size_t q = 0; q < g.size() - nruby; q++)
            starts.push_back(g[q].at = at[g[q].part][k[g[q].part]++]);
    }
    int64_t last = 0;
    for (int64_t t : starts)
        last = std::max(last, t);
    s.reveal = last + mv_entry_ms(en, kind);
    int64_t move = s.reveal - last;
    std::sort(starts.begin(), starts.end());
    size_t peak = 0;
    for (size_t a = 0, b = 0; a < starts.size(); a++) {
        while (b < starts.size() && starts[b] < starts[a] + move)
            b++;
        peak = std::max(peak, b - a);
    }
    bool still = kind == MvKind::Small && (s.rows > 2 || !narrow);
    if (kind == MvKind::Small)
        peak = g.size() - nruby;
    bool grouped =
        still || mv_off(phrase) - l.ms < s.reveal + mv_out_in(mv_plan_, phrase) || peak > (size_t)kMvUnits;
    if (!look.engine)
        units(grouped);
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
    std::vector<Rect> rbox;
    if (nruby) {
        if (heard.empty())
            for (size_t q = 0; q < g.size() - nruby; q++)
                heard.push_back(g[q].at);
        std::vector<std::pair<uint32_t, size_t>> by;
        size_t a0 = SIZE_MAX;
        for (size_t q = 0; q < g.size() - nruby; q++)
            if (g[q].part == 0) {
                by.push_back({g[q].byte, q});
                a0 = a0 == SIZE_MAX || heard[q] < heard[a0] ? q : a0;
            }
        std::sort(by.begin(), by.end());
        rbox.assign(ubox.size(), Rect{});
        for (size_t q = g.size() - nruby; q < g.size(); q++) {
            size_t a = a0;
            if (g[q].anchor >= 0) {
                auto it = std::lower_bound(by.begin(), by.end(), std::pair<uint32_t, size_t>{(uint32_t)g[q].anchor, 0});
                a = it != by.end() && it->first == (uint32_t)g[q].anchor ? it->second : a0;
            } else {
                for (const std::pair<uint32_t, size_t>& e : by)
                    if (heard[e.second] <= g[q].at && (heard[a] > g[q].at || heard[e.second] > heard[a]))
                        a = e.second;
            }
            unit[q] = unit[a];
            g[q].at = g[a].at;
            g[q].sx = g[a].sx;
            g[q].sy = g[a].sy;
            Rect& r = rbox[(size_t)unit[q]];
            r = r.empty() ? g[q].box : r.unite(g[q].box);
        }
    }
    if (grouped &&
        (kind != MvKind::Small || lay->n_keys || en.fade || lay->wipe || (look.engine && lay->offset_em > 0))) {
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
    s.widen = kind == MvKind::Small && s.grow > 0 && !still;
    const MvSlot* mate = prior && !prior->ink.empty() ? prior : nullptr;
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
    int em = !head.empty() ? ls.px : hw ? hs.px : st.px, mirror_at = -1,
        em0 = !head.empty() || hw ? mv_px(lay->lead, kOne) : mv_px(tries[vert ? used : chose].z, kOne),
        ey = hw ? st.px : em,
        ex = lay->form != MvForm::Row && lay->form != MvForm::BigRow ? ey : hw ? mv_px(tries[chose].z, kOne) : em0;
    int stride = lay->stack ? lay->parts : 1;
    MvPart part = lay->part[lay->stack ? l.part % stride : std::min<int>(l.part, lay->parts - 1)];
    if (kind == MvKind::Big && part.place == MvPlace::Edge && !part.ax && part.anchor % 3 == kMvLeft && rtl(body)) {
        part.ax = kOne;
        part.anchor = mv_anchor(kMvRight, part.anchor / 3);
    }
    std::vector<std::pair<int, int>> foot[2];
    bool sized = (bbx.kind == MvBoxKind::Bar && bbx.min_w) || bbx.kind == MvBoxKind::Disc ||
                 (bbx.kind == MvBoxKind::Pill && bbx.min_w);
    int bar = bbx.kind == MvBoxKind::Bar && bbx.min_w ? fx_round(fx_mul(bbx.min_w, fx_int(kPortraitH))) : 0;
    if (home) {
        int k = 0, n = 1;
        if (!alone)
            chain(*lay, k, n);
        auto at = [&](const MvPart& q, int k, int n, bool own) {
            int kx = q.anchor % 3, ky = q.anchor / 3, by = ky == kMvBottom ? k - (n - 1) : k,
                hx0 = sized ? (line.x0 + line.x1) / 2 : (ink.x0 * (2 - kx) + ink.x1 * kx) / 2,
                hy0 = sized ? (line.y0 + line.y1) / 2 - bar / 2 : (ink.y0 * (2 - ky) + ink.y1 * ky) / 2;
            int x = fx_round(fx_mul(q.ax, fx_int(kPortraitW))) + k * fx_round(fx_mul(lay->step_x, fx_int(ex))) +
                    (k % 2) * fx_round(fx_mul(lay->part_dx, fx_int(ex))) - hx0;
            int y = mv_mid_at(*lay, q, ink.y1 - ink.y0) + by * fx_round(fx_mul(lay->step_y, fx_int(ey))) +
                    (k & 1) * fx_round(fx_mul(lay->part_dy, fx_int(ey))) - hy0;
            Rect wq = win;
            if (int qk = lay == &mv_layout(look, l.layout) ? mv_window(look, l.layout, q, wq) : wk;
                in_win && !sized && n == 1 && qk > 0) {
                x = (wq.x0 + wq.x1 - line.x0 - line.x1) / 2;
                if (!lay->own_y && !(q.stop && lay->part_mid))
                    y = (wq.y0 + wq.y1 - line.y0 - line.y1) / 2 + fx_round(fx_mul(lay->win_dy, fx_int(kPortraitH)));
            }
            if (const MvSlot* h = own && k > 0 ? part_slot(l.part - k * stride) : nullptr; h && h->block) {
                x += h->bdx;
                y += h->bdy;
            }
            if (Rect up = own && k > 0 && lay->step_y > 0 ? part_ink(l.part - stride) : Rect{}; !up.empty())
                y = std::max(y, up.y1 + fx_round(fx_mul(lay->step_y, fx_int(ey))) - pitch - ink.y0);
            if (Rect up = own && k > 0 && lay->flow && lay->step_x < 0 ? part_ink(l.part - 1) : Rect{}; !up.empty())
                x = std::min(x, up.x0 + fx_round(fx_mul(lay->step_x, fx_int(em))) + em - ink.x1);
            return std::pair<int, int>{x, y};
        };
        if (side <= 0)
            spots.push_back(at(part, k, n, true));
        if (side != 0) {
            mirror_at = (int)spots.size();
            spots.push_back(at(lay->mirror, k, n, true));
        }
        for (int p = 0; side < 0 && p < l.parts; p++) {
            int pk = 0, pn = 1;
            spread(*lay, p, pk, pn);
            const MvPart& q = lay->part[lay->stack ? p % stride : std::min<int>(p, lay->parts - 1)];
            foot[0].push_back(p == l.part ? spots[0] : at(q, pk, pn, false));
            foot[1].push_back(p == l.part ? spots[1] : at(lay->mirror, pk, pn, false));
        }
    } else if (kind == MvKind::Vert && mate) {
        spots.push_back({mate->colx - mate_step(mate->mate_px || (a.r0 && mate->vert) ? mate->px : st.px, st.px) - col0,
                         mate->top + mate_drop(st.px)});
    } else if (vert) {
        bands = mv_bands(view);
        bool low = kind == MvKind::Lead && mate;
        if (low) {
            bool right = (mate->ink.x0 + mate->ink.x1) / 2 > kPortraitW / 2;
            auto side = [&](int b) { return ((2 * b + 1) * kPortraitW / (2 * kMvBands) > kPortraitW / 2) != right; };
            opposite = (size_t)(std::stable_partition(bands.begin(), bands.end(), side) - bands.begin());
        }
        if (low && mate->mate_px) {
            spots.push_back({(mate->mate_at.x0 + mate->mate_at.x1 - ink.x0 - ink.x1) / 2, kPortraitH - m - ink.y1});
            opposite++;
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
        int y0 = row_at(lay->part[0].ay), lo = m - ink.y0, hi = kPortraitH - m - ink.y1,
            take = look.engine ? -1 : mv_take_of(mv_plan_, l.ms);
        MvScene scene = take < 0 ? MvScene::White : mv_takes(mv_plan_)[(size_t)take].kind;
        bool pair = scene == MvScene::Entry || scene == MvScene::Half;
        std::vector<int> rows_at;
        for (int b = 0; !pair && b < kMvBands; b++)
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
    for (int p = phrase - 1, n = 0; p >= 0 && n < 2; p--) {
        if (look.engine && mv_plan_->lines[(size_t)p].blank)
            continue;
        n++;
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
    auto off = [&](int x0, int x1) { return mv_apart(subj, x0, x1); };
    Rect text = bare;
    for (const MvGlyph& q : s.mate)
        text = text.unite(q.box);
    auto apart = [&](int x) { return off(text.x0 + x, text.x1 + x); };
    bool couple = kind == MvKind::Lead && vert && (l.pair > phrase || mate);
    auto corner = [&](int x, int y) {
        Rect self{ink.x0 + x, ink.y0 + y, ink.x1 + x, ink.y1 + y}, seat;
        bool right = self.x0 + self.x1 > kPortraitW, walk = a.r0 && l.pair > phrase;
        auto seat_at = [&](int w, int h, int gp) {
            for (int b : bands) {
                int c = (2 * b + 1) * kPortraitW / (2 * kMvBands);
                if ((c > kPortraitW / 2) == right)
                    continue;
                int x0 = fit(c - w / 2, m, kPortraitW - m - w);
                Rect pal{x0, kPortraitH - m - h, x0 + w, kPortraitH - m};
                bool aside = walk ? std::all_of(cells.begin(), cells.end(),
                                                [&](const Rect& o) { return pal.intersect(o).empty(); })
                                  : off(pal.x0, pal.x1);
                if (aside && !crosses(pal, self, gp)) {
                    seat = pal;
                    return true;
                }
            }
            return false;
        };
        if (!walk)
            return seat_at(ink.x1 - ink.x0, ink.y1 - ink.y0, 0);
        int tp = 0;
        fx tg = kOne;
        auto fits = [&](const MvMate& e) {
            return seat_at(e.box.x1 - e.box.x0, e.box.y1 - e.box.y0, std::max(st.px, e.p));
        };
        if (!mate_walk(l.pair, pair_box, fits, tp, tg))
            return false;
        s.mate_px = tp;
        s.mate_g = tg;
        s.mate_at = seat;
        return true;
    };
    int rim = look.engine && lay->margin ? px(lay->margin) : m;
    Rect lead_box;
    for (const MvGlyph& q : g)
        if (vert && !head.empty() && q.part == 0 && q.run == 0)
            lead_box = lead_box.empty() ? q.box : lead_box.unite(q.box);
    int mx = (line.x0 + line.x1) / 2, my = (line.y0 + line.y1) / 2, drx = std::max(mx - bare.x0, bare.x1 - mx),
        dry = std::max(my - bare.y0, bare.y1 - my);
    s.reach = travel(*lay, st.px, ink.x1 - ink.x0, ink.y1 - ink.y0, s.reveal,
                     !head.empty() ? ls.px : hw ? hs.px : 0,
                     !lead_box.empty() ? lead_box.x1 - lead_box.x0 : hw,
                     !lead_box.empty() ? lead_box.x0 - ink.x0 : 0, std::max(0, mx - ink.x0), std::max(0, my - ink.y0));
    bool popped = false;
    if (((lay->pop > kOne && !lay->pop_ms) || lay->reveal == 3) && part.place != MvPlace::Edge) {
        int uw = 0, uh = 0;
        for (const Rect& u : ubox) {
            uw = std::max(uw, u.x1 - u.x0);
            uh = std::max(uh, u.y1 - u.y0);
        }
        fx half = (lay->pop > kOne && !lay->pop_ms ? (lay->pop - kOne) / 2 : 0) + (lay->reveal == 3 ? kOne / 20 : 0);
        int gpop = fx_round(fx_mul(half, fx_int(st.px))), pop_x = fx_round(fx_mul(half, fx_int(uw))) - gpop,
            pop_y = fx_round(fx_mul(half, fx_int(uh))) - gpop;
        if (pop_x > 0) {
            s.reach.l += pop_x;
            s.reach.r += pop_x;
            popped = true;
        }
        if (pop_y > 0) {
            s.reach.t += pop_y;
            s.reach.b += pop_y;
            popped = true;
        }
    }
    auto tier = [&](int i0, int i1, int w0, int w1, int f0, int f1, int full, int& low_end, int& high_end) {
        if (s.reach.held) {
            low_end = std::max(f0 - i0, -w0);
            high_end = std::min(f1 - i1, full - w1);
        } else if (w1 - w0 <= f1 - f0) {
            low_end = f0 - w0;
            high_end = f1 - w1;
        } else if (w1 - w0 <= full) {
            low_end = -w0;
            high_end = full - w1;
        } else {
            low_end = f0 - i0;
            high_end = f1 - i1;
        }
    };
    Rect uni = reached(ink, s.reach, true);
    int px0 = 0, px1 = 0, py0 = 0, py1 = 0;
    tier(ink.x0, ink.x1, uni.x0, uni.x1, rim, kPortraitW - rim, kPortraitW, px0, px1);
    tier(ink.y0, ink.y1, uni.y0, uni.y1, rim, kPortraitH - rim, kPortraitH, py0, py1);
    auto pick = [&](auto keep) {
        int64_t least = -1;
        for (size_t k = 0; k < spots.size(); k++) {
            int x = fit(spots[k].first, px0, px1);
            int y = fit(spots[k].second, py0, py1);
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
    auto area = [](const Rect& a, const Rect& b) {
        Rect hit = a.intersect(b);
        return hit.empty() ? (int64_t)0 : (int64_t)(hit.x1 - hit.x0) * (hit.y1 - hit.y0);
    };
    int rowbusy = side < 0 && !vert ? mv_busy(view, false) : -1;
    auto row_free = [&](int y) {
        return rowbusy < 0 || ink.y1 + y <= rowbusy * kPortraitH / kMvBands ||
               ink.y0 + y >= (rowbusy + 1) * kPortraitH / kMvBands;
    };
    Rect lim{rim, rim, kPortraitW - rim, kPortraitH - rim}, took = ink;
    if (in_win && !frame.empty())
        lim = frame;
    if (bar) {
        int len = std::max(bar, line.y1 - line.y0 + fx_round(fx_mul(bbx.lead, fx_int(em))) +
                                    fx_round(fx_mul(bbx.tail, fx_int(em))));
        took.y0 = std::min(took.y0, (line.y0 + line.y1 - len) / 2);
        took.y1 = std::max(took.y1, (line.y0 + line.y1 - len) / 2 + len);
    }
    Rect took_u = reached(took, s.reach, true);
    int hx0 = 0, hx1 = 0, hy0 = 0, hy1 = 0;
    tier(took.x0, took.x1, took_u.x0, took_u.x1, lim.x0, lim.x1, kPortraitW, hx0, hx1);
    tier(took.y0, took.y1, took_u.y0, took_u.y1, lim.y0, lim.y1, kPortraitH, hy0, hy1);
    auto hx = [&](int x) { return fit(x, hx0, hx1); };
    auto hy = [&](int y) { return fit(y, hy0, hy1); };
    int fm = mv_fit(rim), lz = look.lamp < look.n_sprites ? px(look.sprites[look.lamp].size) : 0;
    Rect frim{fm, fm, kMvFitW - fm, kMvFitH - fm}, fr{hx0, hy0, hx1, hy1}, fp{px0, py0, px1, py1},
        flim = in_win && !frame.empty() ? Rect{mv_fit(frame.x0), mv_fit(frame.y0), mv_fit(frame.x1), mv_fit(frame.y1)}
                                        : frim;
    if constexpr (kMvCapped) {
        tier(took.x0, took.x1, took_u.x0, took_u.x1, flim.x0, flim.x1, kMvFitW, fr.x0, fr.x1);
        tier(took.y0, took.y1, took_u.y0, took_u.y1, flim.y0, flim.y1, kMvFitH, fr.y0, fr.y1);
        tier(ink.x0, ink.x1, uni.x0, uni.x1, frim.x0, frim.x1, kMvFitW, fp.x0, fp.x1);
        tier(ink.y0, ink.y1, uni.y0, uni.y1, frim.y0, frim.y1, kMvFitH, fp.y0, fp.y1);
    }
    auto clear_of = [&](int x, int& y, const Rect& card, int sw, int sh, int z) {
        int clear = em * 85 / 100, low_end = sh - (sh == kPortraitH ? rim : mv_fit(rim)) - ink.y1;
        bool high = card.y0 + card.y1 < sh;
        if (look.badge && !card.empty() && high && y + uni.y0 < card.y1 + clear)
            y = std::max(y, std::min(card.y1 + clear - uni.y0, low_end));
        else if (look.badge && !card.empty() && !high && y + uni.y1 > card.y0 - clear)
            y = std::min(y, std::max(card.y0 - clear - uni.y1, std::min(-uni.y0, card.y0 - uni.y1)));
        if (look.lamp < look.n_sprites && y + uni.y0 < z && x + uni.x1 > sw / 2 - z / 2 && x + uni.x0 < sw / 2 + z / 2)
            y = std::max(y, std::min(z - uni.y0, low_end));
    };
    Rect fblock;
    int fway = 0, fpx = 0, fpy = 0;
    bool placed = s.held;
    if (!placed && look.engine) {
        size_t c0 = 0;
        int64_t best[4] = {};
        for (size_t c = 0; c < 2 && !foot[c].empty(); c++) {
            int64_t face = 0, over = 0, miss = 0;
            for (const std::pair<int, int>& q : foot[c]) {
                int x = hx(q.first), y = hy(q.second);
                Rect self{ink.x0 + x, ink.y0 + y, ink.x1 + x, ink.y1 + y};
                miss += !(apart(x) && clean(cells, x, y) && (vert || row_free(y)));
                for (const Rect& f : faces)
                    face += area(self, f);
                for (const Rect& o : shown)
                    over += area(self, o);
            }
            int64_t rank[4];
            mv_side_rank(miss, face, over, rank);
            if (c == 0 || std::lexicographical_compare(rank, rank + 4, best, best + 4)) {
                std::copy(rank, rank + 4, best);
                c0 = c;
            }
        }
        s.x = hx(spots[c0].first);
        s.y = hy(spots[c0].second);
        if (disc1.on && mv_duo(*lay)) {
            MvDisc d2;
            d2.d = shared(mv_disc(drx, dry, em, bbx));
            d2.px = st.px;
            d2.peak = std::max(std::max(mx - ink.x0 + s.reach.l, ink.x1 - mx + s.reach.r),
                               std::max(my - ink.y0 + s.reach.t, ink.y1 - my + s.reach.b));
            d2.room = {hx0 + mx, hy0 + my, hx1 + mx, hy1 + my};
            int x = 0, y = 0;
            double lack = mv_pair(*lay, disc1, d2, x, y, kPortraitW, kPortraitH);
            if constexpr (kMvCapped) {
                MvDisc d2f = d2;
                d2f.room = {fr.x0 + mx, fr.y0 + my, fr.x1 + mx, fr.y1 + my};
                int qx = 0, qy = 0;
                lack = mv_pair(*lay, disc1f, d2f, qx, qy, kMvFitW, kMvFitH);
                fway = 1;
                fpx = qx - mx;
                fpy = qy - my;
            }
            if (lack > 0 && (a.r0 || a.wz > 0))
                return false;
            s.x = x - mx;
            s.y = y - my;
            f.lack = lack > 0 ? (int)std::ceil(lack) : 0;
        }
        if (int bk = 0, bn = 1; home && !alone && chain(*lay, bk, bn) && bk == 0) {
            const MvPart& q = (int)c0 == mirror_at ? lay->mirror : part;
            int kx = q.anchor % 3, ky = q.anchor / 3, ax = (ink.x0 * (2 - kx) + ink.x1 * kx) / 2,
                ay = (ink.y0 * (2 - ky) + ink.y1 * ky) / 2;
            Rect bb{ink.x0 - ax, ink.y0 - ay, ink.x1 - ax, ink.y1 - ay};
            block_box(*lay, bn, st.px, ex, ey, vert, !vert && tries[chose].capped, narrow ? across : width, rows_max,
                      in_win, true, bb);
            Rect bu = reached(bb, s.reach, true);
            int x0 = 0, x1 = 0, y0 = 0, y1 = 0;
            tier(bb.x0, bb.x1, bu.x0, bu.x1, rim, kPortraitW - rim, kPortraitW, x0, x1);
            tier(bb.y0, bb.y1, bu.y0, bu.y1, rim, kPortraitH - rim, kPortraitH, y0, y1);
            x0 -= ax;
            x1 -= ax;
            y0 -= ay;
            y1 -= ay;
            auto inside = [&](int& lo, int& hi, int own0, int own1) {
                int a = std::max(lo, own0), b = std::min(hi, own1);
                if (!lay->step_x && lo <= hi && own0 <= own1) {
                    lo = a <= b ? a : std::clamp(lo, own0, own1);
                    hi = a <= b ? b : lo;
                }
            };
            inside(x0, x1, lim.x0 - took.x0, lim.x1 - took.x1);
            if (x0 <= x1 && y0 <= y1) {
                s.x = std::clamp(spots[c0].first, x0, x1);
                s.y = std::clamp(spots[c0].second, y0, y1);
                s.block = true;
                s.bdx = s.x - spots[c0].first;
                s.bdy = s.y - spots[c0].second;
                if constexpr (kMvCapped) {
                    int gx0 = 0, gx1 = 0, gy0 = 0, gy1 = 0;
                    tier(bb.x0, bb.x1, bu.x0, bu.x1, frim.x0, frim.x1, kMvFitW, gx0, gx1);
                    tier(bb.y0, bb.y1, bu.y0, bu.y1, frim.y0, frim.y1, kMvFitH, gy0, gy1);
                    fblock = {gx0 - ax, gy0 - ay, gx1 - ax, gy1 - ay};
                    inside(fblock.x0, fblock.x1, flim.x0 - took.x0, flim.x1 - took.x1);
                    fway = 2;
                }
            }
        }
        if (side < 0)
            mv_side_ = {mv_plan_gen_, l.part_first, (int)c0 == mirror_at};
        placed = true;
    }
    if (!placed && !look.engine)
        placed = pick([&](size_t k, int x, int y, int64_t over) {
            return k < opposite && apart(x) && clean(cells, x, y) && (!couple || (mate ? over == 0 : corner(x, y)));
        });
    if (!placed && couple)
        placed = mate ? pick([&](size_t, int x, int y, int64_t over) {
            return apart(x) && over == 0 && clean(cells, x, y);
        }) || pick([&](size_t k, int x, int y, int64_t over) {
            return k < opposite && over == 0 && clean(cells, x, y);
        }) || pick([&](size_t, int x, int y, int64_t over) { return over == 0 && clean(cells, x, y); })
                      : pick([&](size_t, int x, int y, int64_t) { return apart(x) && clean(cells, x, y); });
    if (!placed && !(couple && mate))
        placed = pick([&](size_t, int x, int y, int64_t) { return clean(cells, x, y); });
    if (!placed && !spots.empty()) {
        bool mate_on = mate && mv_off(l.pair) > l.ms;
        int lr = 4;
        int64_t lo = 0, lv = 0;
        for (size_t k = 0; k < spots.size(); k++) {
            int x = fit(spots[k].first, px0, px1), y = fit(spots[k].second, py0, py1);
            Rect self{ink.x0 + x, ink.y0 + y, ink.x1 + x, ink.y1 + y};
            int64_t on = 0, over = 0;
            for (const Rect& f : faces)
                on += area(self, f);
            for (const Rect& o : shown)
                over += area(self, o);
            int rule = couple && mate
                           ? (over == 0 ? (k < opposite ? 0 : 1) : mate_on && area(self, mate->ink) > 0 ? 3 : 2)
                           : k < opposite && (!couple || corner(x, y)) ? 0 : 1;
            if (rule < lr || (rule == lr && (on < lo || (on == lo && over < lv)))) {
                lr = rule;
                lo = on;
                lv = over;
                s.x = x;
                s.y = y;
            }
        }
    }
    if (a.r0 && couple && l.pair > phrase && !(clean(cells, s.x, s.y) && corner(s.x, s.y)))
        return false;
    int was_x = s.x, was_y = s.y;
    if (look.engine && !spots.empty()) {
        auto fitted = [&](const std::pair<int, int>& q) { return hx(q.first) == s.x && hy(q.second) == s.y; };
        s.mirror = pin >= 0 ? pin > 0 : mirror_at >= 0 && fitted(spots[(size_t)mirror_at]);
        if (part.place == MvPlace::Edge)
            s.x = spots[0].first;
        if (part.place == MvPlace::Edge && (part.ay == 0 || part.ay == kOne))
            s.y = spots[0].second;
        clear_of(s.x, s.y, mv_card_.ink, kPortraitW, kPortraitH, lz);
        if (int bk = 0, bn = 1; home && !alone && chain(*lay, bk, bn) && bk > 0) {
            Rect self{ink.x0 + s.x, ink.y0 + s.y, ink.x1 + s.x, ink.y1 + s.y};
            for (int j = bk; j > 0; j--)
                part_each(l.part - j * stride, [&](int, bool, const MvSlot& o) {
                    if (!self.intersect(o.ink).empty())
                        s.covers |= 1u << (&o - mv_slot_);
                });
            for (const MvSlot& o : mv_slot_)
                if (o.plan && o.plan != mv_plan_ && o.leave < 0 && o.phrase >= 0 && !self.intersect(o.ink).empty())
                    s.covers |= 1u << (&o - mv_slot_);
        }
    }
    Rect us;
    if constexpr (kMvCapped) {
        Rect q = mv_fit_rect(Rect{uni.x0 + was_x, uni.y0 + was_y, uni.x1 + was_x, uni.y1 + was_y});
        const Rect& b = fway == 2 ? fblock : look.engine ? fr : fp;
        int x = fway == 1 ? fpx : fit(q.x0 - uni.x0, b.x0, b.x1),
            y = fway == 1 ? fpy : fit(q.y0 - uni.y0, b.y0, b.y1);
        if (look.engine && !spots.empty()) {
            const MvPart& e = mirror_at == 0 ? lay->mirror : part;
            int kx = e.anchor % 3, ky = e.anchor / 3,
                ex0 = sized ? (line.x0 + line.x1) / 2 : (ink.x0 * (2 - kx) + ink.x1 * kx) / 2,
                ey0 = sized ? (line.y0 + line.y1) / 2 - bar / 2 : (ink.y0 * (2 - ky) + ink.y1 * ky) / 2;
            if (part.place == MvPlace::Edge)
                x = mv_fit(spots[0].first + ex0) - ex0;
            if (part.place == MvPlace::Edge && (part.ay == 0 || part.ay == kOne))
                y = mv_fit(spots[0].second + ey0) - ey0;
            clear_of(x, y, cf, kMvFitW, kMvFitH, mv_fit(lz));
        }
        s.fit_at(x, y);
        us = {uni.x0 + x, uni.y0 + y, uni.x1 + x, uni.y1 + y};
    }
    if (a.r0 && popped) {
        Rect u{uni.x0 + s.x, uni.y0 + s.y, uni.x1 + s.x, uni.y1 + s.y}, box = s.reach.held ? kScreen : lim;
        if constexpr (kMvCapped) {
            u = us;
            box = s.reach.held ? Rect{0, 0, kMvFitW, kMvFitH} : flim;
        }
        if (u.x0 < box.x0 || u.y0 < box.y0 || u.x1 > box.x1 || u.y1 > box.y1)
            return false;
    }
    if (a.r0 && lay->parts > 1 && !lay->stack && !mv_duo(*lay)) {
        Rect u{uni.x0 + s.x, uni.y0 + s.y, uni.x1 + s.x, uni.y1 + s.y};
        if constexpr (kMvCapped)
            u = us;
        for (int q = 0; q < l.part; q++) {
            const MvSlot* o = part_slot(q);
            if (!o || o->ink.empty() || o->phrase < 0)
                continue;
            int gap = fx_round(fx_mul(kMvApart, fx_int(std::max(st.px, o->px))));
            bool moving = l.show + lag < mv_plan_->lines[(size_t)o->phrase].show + o->lag + o->wait + o->reveal;
            Rect oi = o->ink;
            if constexpr (kMvCapped) {
                int dx = o->fit_x - o->x, dy = o->fit_y - o->y;
                oi = {oi.x0 + dx, oi.y0 + dy, oi.x1 + dx, oi.y1 + dy};
            }
            if (!Rect{u.x0 - gap, u.y0 - gap, u.x1 + gap, u.y1 + gap}.intersect(reached(oi, o->reach, moving)).empty())
                return false;
        }
    }
    s.ink = {ink.x0 + s.x, ink.y0 + s.y, ink.x1 + s.x, ink.y1 + s.y};
    s.glyphs = {bare.x0 + s.x, bare.y0 + s.y, bare.x1 + s.x, bare.y1 + s.y};
    if (a.r0 && mate && crosses(s.glyphs, mate->glyphs, std::max(st.px, mate->px)))
        return false;
    s.colx = s.x + col0;
    s.top = s.y;
    s.layout = (uint8_t)(lay - look.layouts);
    s.bare = l.bare ? lay->bare : (int8_t)-1;
    s.on_card = l.bare;
    s.box_rgb = lay->box.rgb;
    s.boxes.clear();
    auto in_em = [&](fx v) { return fx_round(fx_mul(v, fx_int(em))); };
    const MvBox& bx = lay->box;
    const Rect& gl = s.glyphs;
    int hair = std::max(1, mv_dim(kOne));
    if (bx.kind == MvBoxKind::Bar) {
        Rect mg;
        for (const MvGlyph& q : g)
            if (q.part != 2)
                mg = mg.empty() ? q.box : mg.unite(q.box);
        int w = std::max(1, in_em(bx.w)), cx = (mg.x0 + mg.x1 + 2 * s.x - w) / 2, y0 = gl.y0 - in_em(bx.lead),
            y1 = std::max(gl.y1 + in_em(bx.tail), y0 + fx_round(fx_mul(bx.min_w, fx_int(kPortraitH))));
        if (bx.min_w) {
            int ww = std::max(w, mg.x1 - mg.x0 + w - em),
                len = std::max(bar, line.y1 - line.y0 + in_em(bx.lead) + in_em(bx.tail));
            cx = (mg.x0 + mg.x1 + 2 * s.x - ww) / 2;
            w = ww;
            y0 = s.y + (line.y0 + line.y1 - len) / 2;
            y1 = y0 + len;
        } else if (bx.pad) {
            y0 = s.y + line.y0 - in_em(bx.pad);
            y1 = s.y + line.y1 + in_em(bx.pad);
        }
        s.boxes.push_back({cx, y0, cx + w, y1});
    } else if (bx.kind == MvBoxKind::Disc) {
        int lx = s.x + (line.x0 + line.x1) / 2, ly = s.y + (line.y0 + line.y1) / 2,
            rx = std::max(lx - gl.x0, gl.x1 - lx), ry = std::max(ly - gl.y0, gl.y1 - ly),
            d = std::min(kPortraitW, shared(mv_disc(rx, ry, em, bx))), cx = lx - d / 2, cy = ly - d / 2;
        s.boxes.push_back({cx, cy, cx + d, cy + d});
    } else if (bx.kind == MvBoxKind::Under && bx.pad) {
        std::vector<Rect> each;
        for (const MvGlyph& q : g) {
            if (q.part || q.run < 0)
                continue;
            int up = 0, dn = 0;
            reach(q, up, dn);
            if ((size_t)q.run >= each.size())
                each.resize((size_t)q.run + 1);
            Rect b{q.box.x0 + s.x, q.oy + up + s.y, q.box.x1 + s.x, q.oy + dn + s.y};
            each[(size_t)q.run] = each[(size_t)q.run].empty() ? b : each[(size_t)q.run].unite(b);
        }
        for (const Rect& r : each)
            if (!r.empty())
                s.boxes.push_back({r.x0 - in_em(bx.lead), r.y0 - in_em(bx.pad), r.x1 + in_em(bx.tail),
                                   r.y1 + in_em(bx.pad)});
    } else if (bx.kind == MvBoxKind::Under) {
        std::vector<Rect> each;
        std::vector<int> rlow;
        for (const MvGlyph& q : g) {
            if (q.part == 2 && !vert) {
                size_t m = (size_t)(q.run - kMvRubyRun);
                if (m >= rlow.size())
                    rlow.resize(m + 1, INT32_MIN);
                rlow[m] = std::max(rlow[m], q.box.y1 + s.y);
            }
            if (q.part || q.run < 0)
                continue;
            if ((size_t)q.run >= each.size())
                each.resize((size_t)q.run + 1);
            Rect b{q.box.x0 + s.x, q.box.y0 + s.y, q.box.x1 + s.x, q.box.y1 + s.y};
            each[(size_t)q.run] = each[(size_t)q.run].empty() ? b : each[(size_t)q.run].unite(b);
        }
        for (size_t m = 0; m < each.size(); m++) {
            const Rect& r = each[m];
            size_t f = hw && m == 0 ? 1 : m;
            int dy = f < rlow.size() && rlow[f] > r.y1 ? rlow[f] - r.y1 : 0;
            if (!r.empty())
                s.boxes.push_back({r.x0 - in_em(bx.lead), r.y0 + fx_round(fx_mul(bx.top, fx_int(r.y1 - r.y0))) + dy,
                                   r.x1 + in_em(bx.tail),
                                   r.y0 + fx_round(fx_mul(bx.bottom, fx_int(r.y1 - r.y0))) + dy});
        }
    } else if (bx.kind == MvBoxKind::Pill) {
        bool inside = nruby && !vert && lift < 0;
        Rect on = inside ? gl : Rect{line.x0 + s.x, line.y0 + s.y, line.x1 + s.x, line.y1 + s.y};
        int w = std::min(std::max(on.x1 - on.x0 + 2 * in_em(bx.lead), fx_round(fx_mul(bx.min_w, fx_int(kPortraitW)))),
                         kPortraitW - 2 * m),
            h = in_em(bx.w) + (rows.size() > 1 ? (int)(rows.size() - 1) * pitch : 0) +
                (inside ? pitch_of(ruby_px(st.px, zf)) + head_x(st.px) : 0),
            cx = (on.x0 + on.x1 - w) / 2, cy = (on.y0 + on.y1 - h) / 2;
        s.boxes.push_back({cx, cy, cx + w, cy + h});
    } else if (bx.kind == MvBoxKind::Rules) {
        int cx = fx_round(fx_mul(part.ax, fx_int(kPortraitW))), dx = fx_round(fx_mul(bx.lead, fx_int(em0))),
            y0 = fx_round(fx_mul(bx.top, fx_int(kPortraitH))), y1 = fx_round(fx_mul(bx.bottom, fx_int(kPortraitH)));
        s.boxes.push_back({cx - dx, y0, cx - dx + hair, y1});
        s.boxes.push_back({cx + dx - hair, y0, cx + dx, y1});
    } else if (bx.kind == MvBoxKind::Rule) {
        int x = gl.x0 - in_em(bx.lead);
        s.boxes.push_back({x, gl.y0 - in_em(bx.top), x + hair, gl.y1 + in_em(bx.bottom)});
    } else if (bx.kind == MvBoxKind::Side) {
        int x = gl.x0 + gl.x1 < kPortraitW ? gl.x1 + in_em(bx.lead) : gl.x0 - in_em(bx.lead) - hair;
        s.boxes.push_back({x, fx_round(fx_mul(bx.top, fx_int(kPortraitH))), x + hair,
                           fx_round(fx_mul(bx.bottom, fx_int(kPortraitH)))});
    } else if (bx.kind == MvBoxKind::Cell && bx.pad) {
        std::vector<Rect> lu(ubox.size());
        for (size_t k = 0; k < g.size(); k++)
            if (g[k].part == 0 && unit[k] >= 0 && (size_t)unit[k] < lu.size()) {
                int up = 0, dn = 0;
                reach(g[k], up, dn);
                Rect b{g[k].box.x0, g[k].oy + up, g[k].box.x1, g[k].oy + dn};
                Rect& r = lu[(size_t)unit[k]];
                r = r.empty() ? b : r.unite(b);
            }
        int pd = in_em(bx.pad);
        for (size_t u = 0; u < ubox.size(); u++)
            if (!urow[u].second && !lu[u].empty())
                s.boxes.push_back({lu[u].x0 + s.x - pd, lu[u].y0 + s.y - pd, lu[u].x1 + s.x + pd, lu[u].y1 + s.y + pd});
    } else if (bx.kind == MvBoxKind::Cell) {
        for (size_t u = 0; u < ubox.size(); u++) {
            const Rect& c = ubox[u];
            int cy0 = c.y0 + s.y + fx_round(fx_mul(bx.top, fx_int(c.y1 - c.y0))),
                cy1 = c.y0 + s.y + fx_round(fx_mul(bx.bottom, fx_int(c.y1 - c.y0)));
            if (!urow[u].second)
                s.boxes.push_back({c.x0 + s.x - in_em(bx.lead), cy0, c.x1 + s.x + in_em(bx.tail), cy1});
        }
    }
    bool plate = bx.kind == MvBoxKind::Bar || bx.kind == MvBoxKind::Under || bx.kind == MvBoxKind::Pill ||
                 bx.kind == MvBoxKind::Cell || bx.kind == MvBoxKind::Disc;
    Rect over = s.ink;
    for (const Rect& r : s.boxes)
        over = plate ? over.unite(r) : over;
    auto hides = [&](const MvSlot& o, int gap) {
        auto placed_at = [](const MvSlot& p, const Rect& r) {
            return Rect{r.x0 + p.x, r.y0 + p.y, r.x1 + p.x, r.y1 + p.y};
        };
        auto on_plate = [&](const Rect& b, const Rect& r) {
            if (bx.kind != MvBoxKind::Disc)
                return !b.intersect(r).empty();
            int cx = (b.x0 + b.x1) / 2, cy = (b.y0 + b.y1) / 2, dx = std::max({0, r.x0 - cx, cx - r.x1}),
                dy = std::max({0, r.y0 - cy, cy - r.y1}), rad = (b.x1 - b.x0) / 2;
            return dx * dx + dy * dy < rad * rad;
        };
        return std::any_of(o.g.begin(), o.g.end(), [&](const MvGlyph& q) {
            Rect r = placed_at(o, q.box), w{r.x0 - gap, r.y0 - gap, r.x1 + gap, r.y1 + gap};
            return std::any_of(g.begin(), g.end(),
                               [&](const MvGlyph& t) { return !placed_at(s, t.box).intersect(w).empty(); }) ||
                   (plate && std::any_of(s.boxes.begin(), s.boxes.end(),
                                         [&](const Rect& b) { return on_plate(b, r); }));
        });
    };
    const int near = mv_mid_gap(*lay);
    const Rect reach_of{over.x0 - near, over.y0 - near, over.x1 + near, over.y1 + near};
    for (const MvSlot& o : mv_slot_) {
        bool ours = o.plan == mv_plan_;
        uint32_t bit = 1u << (&o - mv_slot_);
        if (!o.plan || o.phrase < 0 || (ours && o.phrase >= phrase) || o.leave >= 0 || s.covers & bit ||
            reach_of.intersect(o.ink).empty() || mv_off_in(o.plan, o.phrase, o.lag) <= l.show + lag)
            continue;
        const MvLine& e = o.plan->lines[(size_t)o.phrase];
        bool pair = o.phrase == l.pair && !(kind == MvKind::Vert && mate),
             part = e.part_first == l.part_first && e.part < l.part;
        if ((!ours || pair || part) && hides(o, part ? near : 0)) {
            s.covers |= bit;
            s.cuts |= ours ? bit : 0;
        }
    }
    Rect grid;
    int cell = 0, gx = 0, gy = 0;
    if (bx.kind == MvBoxKind::Grid && l.part == 0) {
        cell = std::max(2, in_em(bx.w));
        int lengthwise = in_em(bx.lead), crosswise = in_em(bx.tail);
        Rect row0;
        for (const MvGlyph& q : g)
            if (!q.part && q.run == g[0].run)
                row0 = row0.empty() ? q.box : row0.unite(q.box);
        gx = (vert ? row0.x0 + row0.x1 : bare.x0 + bare.x1) / 2 - cell / 2;
        gy = (vert ? g[0].box.y0 + g[0].box.y1 : row0.y0 + row0.y1) / 2 - cell / 2;
        grid = vert ? Rect{bare.x0 - crosswise, bare.y0 - lengthwise, bare.x1 + crosswise, bare.y1 + lengthwise}
                    : Rect{bare.x0 - lengthwise, bare.y0 - crosswise, bare.x1 + lengthwise, bare.y1 + crosswise};
        grid = grid.intersect({-s.x, -s.y, kPortraitW - s.x, kPortraitH - s.y});
    }
    s.stars.clear();
    s.star = lay->stars < look.n_sprites && (l.part == 0 || bx.kind == MvBoxKind::Beads) ? lay->stars : kMvNone;
    if (s.star != kMvNone) {
        int c = std::max(3, mv_dim(fx_mul(look.sprites[s.star].size, zf))) + 2, x = gl.x0 - in_em(lay->star_x) - c / 2;
        if (bx.kind == MvBoxKind::Beads)
            for (const MvGlyph& q : g) {
                int bx0 = s.x + (q.box.x0 + q.box.x1 - c) / 2, by0 = s.y + (q.box.y0 + q.box.y1 - c) / 2;
                if (!q.part)
                    s.stars.push_back({bx0, by0, bx0 + c, by0 + c});
            }
        else
            for (fx y : {lay->star_y0, lay->star_y1})
                s.stars.push_back({x, gl.y0 + in_em(y) - c / 2, x + c, gl.y0 + in_em(y) - c / 2 + c});
    }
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
        if (mv_rules_.size() > mv_plan_->look->slots)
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
    if (((bx.kind == MvBoxKind::Pill && bx.ring) || bx.kind == MvBoxKind::Disc) && !s.boxes.empty()) {
        const Rect& b = s.boxes[0];
        j->deco = {b.x0 - s.x, b.y0 - s.y, b.x1 - s.x, b.y1 - s.y};
        j->ring = bx.kind == MvBoxKind::Disc ? 0 : std::max(1, in_em(bx.ring));
        j->dash = std::max(1, in_em(bx.dash));
        j->gap = bx.gap ? std::max(1, in_em(bx.gap)) : 0;
        j->hollow = bx.hollow;
        j->stroke = bx.line ? std::max(1, in_em(bx.line)) : 1;
        double beside = std::clamp(b.x1 - b.x0 - (line.x1 - line.x0), 0, 2 * in_em(bx.lead)) / 2.0,
               above = std::max(0, in_em(bx.w) - em) / 2.0;
        j->corner = bx.kind == MvBoxKind::Pill ? (int)(beside + above + std::sqrt(2 * beside * above)) : 0;
    }
    if (lay->curve && lay->curve->n > 1 && !g.empty()) {
        const MvCurve& cv = *lay->curve;
        double em = s.px, ox = (g[0].box.x0 + g[0].box.x1) / 2.0, oy = g[0].box.y0, side = s.mirror ? -1 : 1;
        for (uint8_t k = 0; k < cv.n; k++) {
            j->path.push_back(ox + side * cv.pts[k][0] / 65536.0 * em);
            j->path.push_back(oy + cv.pts[k][1] / 65536.0 * em);
        }
        j->path_w = std::max(1.0, cv.width / 65536.0 * em);
        j->path_dash = std::max(1.0, cv.dash / 65536.0 * em);
        j->path_gap = std::max(1.0, cv.gap / 65536.0 * em);
    }
    if (!grid.empty()) {
        j->deco = grid;
        j->grid = cell;
        j->grid_band = std::max(0, in_em(bx.min_w));
        j->grid_dot = std::max(1, in_em(bx.dash));
        j->grid_skip = std::max(1, in_em(bx.gap));
        j->grid_ox = gx;
        j->grid_oy = gy;
        j->grid_peak = alpha256(bx.ring);
        j->grid_cols = vert;
        j->grid_core = bare;
    }
    if (lay->arcs && kind == MvKind::Lead && !head.empty() && !g.empty()) {
        int cx = (g[0].box.x0 + g[0].box.x1) / 2, cy = (g[0].box.y0 + g[0].box.y1) / 2;
        int r = std::max(2, fx_round(fx_mul(lay->arcs, fx_int(g[0].px))));
        j->deco = {cx - r, cy - r, cx + r, cy + r};
        j->star = true;
    }
    if (s.widen) {
        auto w = std::make_shared<MvAtlas>();
        int cx = (ink.x0 + ink.x1) / 2, far = 0;
        w->g = g;
        for (MvGlyph& q : w->g) {
            int dx = fx_round(fx_mul(fx_int(q.mid - cx), s.grow));
            q.ox += dx;
            q.box = {q.box.x0 + dx, q.box.y0, q.box.x1 + dx, q.box.y1};
            far = std::max(far, std::abs(q.mid - cx));
        }
        w->ink = w->g[0].box;
        for (const MvGlyph& q : w->g)
            w->ink = w->ink.unite(q.box);
        double tau = (double)std::max<int64_t>(1, ms(lay->widen_ms)), reach = 2.0 * far * s.grow / kOne;
        s.settle = reach > 1 ? (int64_t)std::ceil(tau * std::log(reach)) : 0;
        s.wide = std::move(w);
    }
    j->unit = std::move(unit);
    j->ubox = std::move(ubox);
    j->rbox = std::move(rbox);
    int r1 = std::max(1, mv_dim(fx_mul(tok::mvBlur, kMvF)));
    for (int lvl = 0; lvl < kMvLevels; lvl++)
        j->rad[lvl] = lvl * r1;
    j->pad = j->rad[kMvLevels - 1] + 2;
    if (lay->glow)
        j->pad = std::max(j->pad, (int)std::ceil(lay->glow_em / 65536.0 * s.px) + 2);
    if (s.wide) {
        for (int lvl = 0; lvl < kMvLevels; lvl++)
            s.wide->rad[lvl] = j->rad[lvl];
        s.wide->pad = j->pad;
    }
    if (nruby)
        log_info("funeos: mv: phrase %d line %d glyphs %zu ruby %zu units %zu peak %zu grouped %d ruby lay %lld us\n",
                 phrase, l.main, g.size() - nruby, nruby, j->ubox.size(), peak, (int)grouped,
                 (long long)(ruby_ns / 1000));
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
    j->w = mv_w() / j->cell;
    j->h = mv_h() / j->cell;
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
        lin[k] = srgb_lin(k);
    int vw = std::min((int)((int64_t)j.w * j.cell * g.w / mv_w()), g.w),
        vh = std::min((int)((int64_t)j.h * j.cell * g.h / mv_h()), g.h), vx = 0, vy = 0;
    size_t n = (size_t)j.w * j.h;
    std::vector<double> sum(3 * n);
    std::vector<int> count(n), cx((size_t)vw);
    for (int x = 0; x < vw; x++)
        cx[(size_t)x] = std::min(j.w - 1, (int)((int64_t)x * mv_w() / g.w) / j.cell);
    for (int y = 0; y < vh; y++) {
        int cy = std::min(j.h - 1, (int)((int64_t)y * mv_h() / g.h) / j.cell);
        for (int x = 0; x < vw; x++) {
            size_t c = (size_t)cy * j.w + (size_t)cx[(size_t)x];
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
    double vote = tok::mvHueC / 65536.0, ramp = tok::mvHueRamp / 65536.0;
    for (size_t at = 0; at < n; at++) {
        double a = j.lab[3 * at + 1] - 128.0, b = j.lab[3 * at + 2] - 128.0, ch = std::hypot(a, b),
               w = std::clamp((ch - vote) / ramp, 0.0, 1.0);
        if (w <= 0)
            continue;
        double h = std::fmod(std::atan2(b, a) + 2 * M_PI, 2 * M_PI);
        double* bin = j.hue[std::min(11, (int)(h / (M_PI / 6)))];
        bin[0] += w;
        bin[1] += w * a;
        bin[2] += w * b;
        bin[3] += w * ch;
        bin[4] += 1;
    }
}

void Saver::mv_art_read(const MvLab& j)
{
    std::vector<uint8_t> c[3];
    for (int y = 0; y < j.h; y++)
        for (int x = 0; x < j.w; x += y == 0 || y == j.h - 1 ? 1 : std::max(1, j.w - 1))
            for (int k = 0; k < 3; k++)
                c[k].push_back(j.lab[3 * ((size_t)y * j.w + x) + k]);
    if (c[0].empty())
        return;
    for (std::vector<uint8_t>& v : c)
        std::nth_element(v.begin(), v.begin() + (ptrdiff_t)(v.size() / 2), v.end());
    MvRead r;
    double ra = c[1][c[1].size() / 2] - 128.0, rb = c[2][c[2].size() / 2] - 128.0, red = 0, green = 0, blue = 0;
    r.rim_l = c[0][c[0].size() / 2] / 2.55;
    r.rim_c = std::hypot(ra, rb);
    r.rim_h = std::atan2(rb, ra);
    mv_from_lab({r.rim_l, ra, rb}, red, green, blue);
    auto q = [](double v) { return (uint32_t)std::lround(mv_gam(v)); };
    r.rim = q(red) << 16 | q(green) << 8 | q(blue);
    double cells = std::max(1, j.w * j.h), full = mv_num(tok::mvHueShare), cap = mv_num(tok::mvPageC),
           rc = r.rim_c >= mv_num(tok::mvRimC) ? r.rim_c : 0;
    auto family = [&](int bin, double& h, double& ch, double& share) {
        double s[5] = {};
        for (int d = 11; d <= 13; d++)
            for (int k = 0; k < 5; k++)
                s[k] += j.hue[(bin + d) % 12][k];
        h = std::atan2(s[2], s[1]);
        ch = s[4] > 0 ? s[3] / s[4] : 0;
        share = s[0] / cells;
    };
    auto blend = [&](double h, double ch, double share, double& to_c, double& to_h) {
        double cf = std::min(cap, ch) * std::min(1.0, share / full), sum = cf + rc;
        double a = sum > 0 ? (cf * cf * std::cos(h) + rc * ra) / sum : 0,
               b = sum > 0 ? (cf * cf * std::sin(h) + rc * rb) / sum : 0;
        to_c = std::min(cap, std::hypot(a, b));
        to_h = std::atan2(b, a);
    };
    auto apart = [](double x, double y) { return std::abs(std::remainder(x - y, 2 * M_PI)); };
    int first = -1;
    for (int b = 0; b < 12; b++)
        if (j.hue[b][3] > 0 && (first < 0 || j.hue[b][3] > j.hue[first][3]))
            first = b;
    r.hue = first >= 0;
    if (r.hue)
        family(first, r.first_h, r.first_c, r.first_share);
    blend(r.first_h, r.first_c, r.first_share, r.panel_c, r.panel_h);
    int accent = first;
    if (r.hue && apart(r.first_h, r.panel_h) <= M_PI / 6) {
        int far = -1;
        for (int b = 0; b < 12; b++) {
            double fh = 0, fc = 0, fs = 0;
            family(b, fh, fc, fs);
            if (j.hue[b][3] > 0 && fs >= mv_num(tok::mvHueShareMin) &&
                apart((b + 0.5) * M_PI / 6, r.panel_h) >= M_PI / 3 && (far < 0 || j.hue[b][3] > j.hue[far][3]))
                far = b;
        }
        accent = far >= 0 ? far : first;
    }
    r.moved = accent != first;
    if (r.hue)
        family(accent, r.accent_h, r.accent_c, r.accent_share);
    blend(r.accent_h, r.accent_c, r.accent_share, r.page_c, r.page_h);
    r.page_l = r.rim_l + (std::clamp(r.rim_l, mv_num(tok::mvPageL), mv_num(tok::mvPageLMax)) - r.rim_l) *
                             std::min(1.0, r.page_c / cap);
    r.page = mv_lch(r.page_l, r.page_c, r.page_h);
    r.page = board::kFbBpp == 16 ? mv_snap565(r.page) : r.page;
    r.ok = true;
    full_ = full_ || !mv_read_.ok || r.page != mv_read_.page || r.rim != mv_read_.rim;
    mv_read_ = r;
    mv_read_seen_ = true;
    if (!log_info_on())
        return;
    auto deg = [](double h) { return std::fmod(h * 180 / M_PI + 360, 360); };
    char fam[2][64] = {"none", "none"};
    for (int i = 0; r.hue && i < 2; i++)
        snprintf(fam[i], sizeof fam[i], "H %.0f C %.1f share %.3f", deg(i ? r.accent_h : r.first_h),
                 i ? r.accent_c : r.first_c, i ? r.accent_share : r.first_share);
    log_info("funeos: mv art first %s accent %s%s rim #%06X L %.1f C %.1f H %.0f panel C %.1f H %.0f "
             "page C %.1f H %.0f L %.1f #%06X\n",
             fam[0], fam[1], r.moved ? " moved" : "", (unsigned)r.rim, r.rim_l, r.rim_c, deg(r.rim_h), r.panel_c,
             deg(r.panel_h), r.page_c, deg(r.page_h), r.page_l, (unsigned)r.page);
    log_info("funeos: mv art misses %u\n", mv_art_miss_);
}

void Saver::mv_art_tones(const MvLook& k)
{
    bool changed = mv_tone_look_ != &k, logs = log_info_on();
    std::string line;
    for (uint8_t i = 0; i < k.n_tones; i++) {
        const MvTone& t = k.tones[i];
        MvLabC own = mv_lab_of(t.rgb);
        double c = 0;
        if (t.panel)
            c = std::min(mv_read_.panel_c, mv_num(tok::mvPanelC));
        else if (mv_read_.hue)
            c = std::min(std::hypot(own.a, own.b),
                         mv_read_.accent_c * std::min(1.0, mv_read_.accent_share / mv_num(tok::mvHueShare)));
        uint32_t rgb = mv_lch(own.L, c, t.panel ? mv_read_.panel_h : mv_read_.accent_h);
        rgb = board::kFbBpp == 16 ? mv_snap565(rgb) : rgb;
        changed = changed || rgb != mv_tone_[i];
        mv_tone_[i] = rgb;
        if (logs) {
            char b[32];
            snprintf(b, sizeof b, " #%06X #%06X", (unsigned)t.rgb, (unsigned)rgb);
            line += b;
        }
    }
    mv_tone_look_ = &k;
    full_ = full_ || changed;
    if (logs)
        log_info("funeos: mv art tones %s%s\n", k.word, line.c_str());
}

uint32_t Saver::mv_art_rgb(uint32_t rgb, bool rim, const MvLook* look) const
{
    bool counted = mv_g_ && mv_read_seen_;
    if (rim) {
        if (mv_read_.ok)
            return mv_read_.page;
        mv_art_miss_ += counted;
        return palette(dark_scheme()).bg;
    }
    for (uint8_t i = 0; look && i < look->n_tones; i++)
        if (look->tones[i].rgb == rgb) {
            if (mv_read_.ok && look == mv_tone_look_)
                return mv_tone_[i];
            mv_art_miss_ += counted;
            return rgb;
        }
    return rgb;
}

Saver::MvPick Saver::mv_pick(const std::vector<Rect>& boxes, int phrase, const std::vector<MvPose>& poses,
                             const std::vector<MvExpo>* ex, const uint32_t* on, bool washed) const
{
    const MvLab* j = mv_lab_ && mv_lab_->done.load(std::memory_order_acquire) ? mv_lab_.get() : nullptr;
    auto med = [](std::vector<double> v) {
        std::nth_element(v.begin(), v.begin() + (ptrdiff_t)(v.size() / 2), v.end());
        return v[v.size() / 2];
    };
    Rect box;
    for (const Rect& b : boxes)
        box = box.empty() ? b : box.unite(b);
    const MvLook& look = mv_plan_ ? *mv_plan_->look : mv_look(mv_style_);
    double gain = on || !(washed || (look.layers & 1)) ? 1.0 : std::clamp(mv_gain(box), 0.0, 1.0);
    auto gained = [gain](const MvLabC& c, const MvExpo& e) {
        double r = 0, g = 0, b = 0;
        mv_from_lab(c, r, g, b);
        auto k = [&](double v) {
            return srgb_lin(std::clamp(mv_gam(v) * (e.gain / 256.0) + e.lift, 0.0, 255.0) * gain);
        };
        return mv_to_lab(k(r), k(g), k(b));
    };
    auto y_of = [](double l) { return mv_lab_r((l + 16) / 116); };
    double lo = 1e9, hi = -1e9;
    MvLabC m{1e9, 0, 0};
    for (size_t i = 0; !on && i < poses.size(); i++) {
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
            take(mv_lab_of(palette(dark_scheme()).bg));
        MvLabC here = gained({med(L), med(A), med(B)}, e);
        m = here.L < m.L ? here : m;
        lo = std::min(lo, gained({*std::min_element(L.begin(), L.end()), 0, 0}, e).L);
        hi = std::max(hi, gained({*std::max_element(L.begin(), L.end()), 0, 0}, e).L);
    }
    if (poses.empty() || on) {
        m = gained(mv_lab_of(on ? *on : palette(dark_scheme()).bg), MvExpo{});
        lo = hi = on ? m.L : gained({m.L, 0, 0}, MvExpo{}).L;
    }
    double yg = y_of(m.L);
    double floor = mv_num(tok::mvContrast);
    MvPick p;
    p.L = m.L;
    p.C = std::hypot(m.a, m.b);
    p.H = std::fmod(std::atan2(m.b, m.a) * 180 / M_PI + 360, 360);
    p.lo = lo;
    p.hi = hi;
    p.halo = kMvShade;
    double ylo = y_of(p.lo), yhi = y_of(p.hi);
    if (p.lo >= mv_num(tok::mvDarkL) && p.hi - p.lo <= mv_num(tok::mvDarkFlat)) {
        double c = std::min(mv_num(tok::mvDarkC), p.C + mv_num(tok::mvDarkCOver)), h = p.H * M_PI / 180;
        double step = std::max(0.5, mv_num(tok::mvDarkStep)), low = mv_num(tok::mvDarkMin);
        for (double l = mv_num(tok::mvDarkL0);; l -= step) {
            p.ink = mv_lch(std::max(l, low), c, h);
            p.contrast = contrast_of(luma_of(p.ink), ylo);
            if (p.contrast >= floor || l - step < low)
                break;
        }
        p.dark = p.contrast >= floor;
        p.ring0 = 0;
        p.ring1 = 1;
    }
    double yw = luma_of(kMvWhite), yf = std::max(0.0, (yw + 0.05) / floor - 0.05), lf = mv_gam(yf), lmed = mv_gam(yg),
           lmax = mv_gam(yhi);
    double a = std::max(mv_num(tok::mvHaloDark) / std::max(1.0, lmed), lmax > lf ? 1 - lf / lmax : 0.0);
    p.white_a = std::min(256, (int)std::ceil(256 * std::clamp(a, 0.0, 1.0)));
    p.white0 = std::max(1.0, mv_cap(std_to_px(fx_mul(tok::mvHalo, kMvF))) / 65536.0);
    p.white1 = std::max(p.white0 + 1, mv_cap(std_to_px(fx_mul(tok::mvHaloFade, kMvF))) / 65536.0);
    if (!p.dark) {
        p.ink = kMvWhite;
        p.halo_a = p.white_a;
        p.contrast = contrast_of(yw, srgb_lin(lmax * (1 - p.halo_a / 256.0)));
        p.ring0 = p.white0;
        p.ring1 = p.white1;
    }
    log_info("funeos: mv: block %d L %.1f H %.0f C %.1f lo %.1f hi %.1f pick %s ink #%06X halo %d contrast %.2f\n",
             phrase, p.L, p.H, p.C, p.lo, p.hi, p.dark ? "dark" : "white", (unsigned)p.ink, p.halo_a, p.contrast);
    return p;
}

bool Saver::mv_take_pick(MvSlot& s)
{
    if (mv_g_ && !(mv_lab_ && mv_lab_ == mv_rim_lab_))
        return false;
    const MvLine* l = s.plan && s.phrase >= 0 && (size_t)s.phrase < s.plan->lines.size()
                          ? &s.plan->lines[(size_t)s.phrase]
                          : nullptr;
    MvRules *own = nullptr, *from = nullptr;
    for (MvRules& r : mv_rules_) {
        if (r.plan != s.plan || s.page >= 0)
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
    bool rim = !card && s.plan && mv_layout(*s.plan->look, s.layout).rim && mv_read_.ok;
    uint32_t drawn = rim ? mv_art_rgb(0, true, s.plan->look) : 0;
    const uint32_t* on = rim ? &drawn : nullptr;
    uint8_t key = l ? l->layout : s.page >= 0 ? mv_time(s).layout : kMvNone;
    for (uint16_t e = 0; !card && key != kMvNone && e < s.plan->look->n_events; e++)
        if (const MvEvent& fe = s.plan->look->events[e]; mv_field(fe, key)) {
            drawn = mv_art_rgb(fe.rgb, fe.rim, s.plan->look);
            on = &drawn;
        }
    bool washed = false;
    for (uint16_t e = 0; !card && s.page < 0 && s.plan && e < s.plan->look->n_events; e++) {
        if (s.plan->look->events[e].kind != MvEvKind::Wash)
            continue;
        for (uint32_t x = s.plan->cue_at(e); x < s.plan->cue_at(e + 1); x++)
            washed = washed || s.plan->cues[s.plan->ev_cue[x]].line == mv_head(s.plan->lines, s.phrase);
    }
    for (size_t x = 0; s.page >= 0 && x < s.pages->cues.size(); x++) {
        const MvEvent& ev = s.plan->look->events[s.pages->cues[x].ev];
        const MvPageRec &cr = s.pages->recs[(size_t)s.pages->cues[x].page], &sr = s.pages->recs[(size_t)s.page];
        if (cr.page == sr.page && cr.from == sr.from &&
            ((ev.kind == MvEvKind::Fill && ev.group != MvEvGroup::Over && std::max(ev.a, ev.b) >= kOne) ||
             mv_field(ev, ev.layout))) {
            drawn = mv_art_rgb(ev.rgb, ev.rim, s.plan->look);
            on = &drawn;
        }
        washed = washed || (cr.page == sr.page && cr.from == sr.from && ev.kind == MvEvKind::Wash);
    }
    s.pick = mv_pick(mv_boxes(s, card ? 0 : -1), s.phrase, poses, &ex, on, washed);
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
    s.lower = card ? mv_pick(mv_boxes(s, 1), s.phrase, poses, &ex, nullptr, washed) : s.pick;
    const MvLook* look = card ? &mv_look(mv_card_style_) : s.plan ? s.plan->look : nullptr;
    uint8_t id = !look ? kMvNone : !card || look->n_frame ? s.layout : look->header;
    const MvLayout* lay = id != kMvNone ? &mv_layout(*look, id) : nullptr;
    uint32_t ink = lay ? mv_ink(*lay, s.pick) : 0;
    s.legible = lay && look->engine &&
                (card || s.page >= 0 ? mv_legible(*lay, ink, s.px, kMvF) : mv_legible(*lay, ink, s.least, s.prof));
    if (lay && !card && lay->glow && !s.legible && ink == lay->rgb_light) {
        s.pick.ring0 = 0;
        s.pick.ring1 = std::max(1.0, lay->glow_em / 65536.0 * s.px);
    }
    if (own) {
        own->pick = s.pick;
        own->picked = true;
    } else if (from && !from->picked) {
        from->pick = s.pick;
        from->picked = true;
    }
    auto settle = [&](MvPick& p) {
        if (s.legible && p.dark && mv_light(lay ? mv_ink(*lay, p) : 0)) {
            p.halo_a = p.white_a;
            p.ring0 = p.white0;
            p.ring1 = p.white1;
        }
    };
    settle(s.pick);
    s.grounds.clear();
    for (uint16_t e = 0; card && look && e < look->n_events; e++) {
        const MvEvent& ev = look->events[e];
        if (ev.at != MvMark::Page || ev.kind != MvEvKind::Fill || ev.group == MvEvGroup::Over ||
            std::max(ev.a, ev.b) < kOne ||
            std::any_of(s.grounds.begin(), s.grounds.end(), [&ev](const MvGround& g) { return g.rgb == ev.rgb; }))
            continue;
        MvGround g;
        g.rgb = ev.rgb;
        g.up = mv_pick(mv_boxes(s, 0), s.phrase, {}, nullptr, &ev.rgb);
        g.low = mv_pick(mv_boxes(s, 1), s.phrase, {}, nullptr, &ev.rgb);
        settle(g.up);
        settle(g.low);
        if (look->lamp < look->n_sprites) {
            int lz = px(look->sprites[look->lamp].size);
            g.lamp = mv_pick({{(kPortraitW - lz) / 2, 0, (kPortraitW + lz) / 2, lz}}, -1, {}, nullptr, &ev.rgb).dark;
        }
        s.grounds.push_back(g);
    }
    s.moves.clear();
    for (uint8_t i = 0; card && look && look->n_frame && s.job && i < look->n_pages; i++) {
        uint8_t to = look->pages[i].frame;
        if (to == kMvNone ||
            std::any_of(s.moves.begin(), s.moves.end(), [to](const MvMove& v) { return v.layout == to; }))
            continue;
        MvMove v;
        v.layout = to;
        mv_place(*look, to, s.job->ink, v.dx, v.dy);
        v.dx -= s.x;
        v.dy -= s.y;
        std::vector<Rect> at = mv_boxes(s, 0);
        for (Rect& b : at)
            b = {b.x0 + v.dx, b.y0 + v.dy, b.x1 + v.dx, b.y1 + v.dy};
        v.pick = mv_pick(at, s.phrase, poses, &ex);
        settle(v.pick);
        s.moves.push_back(v);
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

bool Saver::mv_lay_credits(MvSlot& s)
{
    int m = px(tok::saverBottomMargin), wide = mv_fit(kPortraitW - 2 * m);
    const MvLook& look = mv_look(mv_style_);
    const MvLayout& lay = mv_layout(look, look.credits);
    TextStyle role{lay.plain ? Weight::Light : Weight::Bold, mv_px(lay.size, kMvF), 0,
                   lay.plain ? Case::Mixed : Case::Upper, false, lay.plain};
    const std::pair<const char*, const std::string*> rows[] = {{"Title", &ar_.title}, {"Artist", &ar_.artist},
                                                               {"Album", &ar_.album}};
    int em = role.px, low = mv_px(lay.size, kOne), step = std::max(1, mv_dim(fx_mul(tok::mvStep, kMvF))), gap = 0,
        pitch = 0;
    std::vector<GlyphRun> roles, names;
    std::vector<TextStyle> name_st;
    std::vector<const std::string*> text;
    for (;; em = std::max(low, em - step)) {
        role.px = em;
        gap = fx_round(fx_mul(lay.step_x, fx_int(em)));
        pitch = fx_round(fx_mul(lay.line_pitch, fx_int(em)));
        roles.clear();
        names.clear();
        name_st.clear();
        text.clear();
        int lw = 0, nw = 0;
        for (const auto& r : rows) {
            if (r.second->empty())
                continue;
            TextStyle ns{Weight::Light, em, 0, Case::Mixed, false, kana(*r.second)};
            roles.push_back(fonts_.run(role, r.first, Dir::Auto));
            names.push_back(fonts_.run(ns, *r.second, Dir::Auto));
            name_st.push_back(ns);
            text.push_back(r.second);
            lw = std::max(lw, (int)((roles.back().width64 + 63) >> 6));
            nw = std::max(nw, (int)((names.back().width64 + 63) >> 6));
        }
        if (roles.empty())
            return false;
        gap = std::max(lw + em, std::min(gap, wide - nw));
        if (em <= low || gap + nw <= wide)
            break;
    }
    for (size_t r = 0; r < roles.size(); r++) {
        if (gap + ((names[r].width64 + 63) >> 6) > wide)
            names[r] = mv_dots(name_st[r], *text[r], wide - gap, {}, nullptr, base_dir(*text[r]));
        int base = (int)r * pitch + fonts_.ascent(em);
        for (int k = 0; k < 2; k++) {
            const GlyphRun& run = k ? names[r] : roles[r];
            const TextStyle& st = k ? name_st[r] : role;
            for (const GlyphRun::G& q : run.g) {
                Rect b;
                if (!fonts_.glyph_box(q.face, st.px, (int)q.gid, b) || b.empty())
                    continue;
                int ox = (k ? gap : 0) + ((q.x64 + q.dx64 + 32) >> 6), oy = base + (q.dy64 >> 6);
                MvGlyph g;
                g.face = q.face;
                g.gid = q.gid;
                g.byte = q.byte;
                g.px = st.px;
                g.ox = ox;
                g.oy = oy;
                g.box = {ox + b.x0, oy + b.y0, ox + b.x1, oy + b.y1};
                g.run = (int)(2 * r) + k;
                g.along = ox;
                s.g.push_back(g);
            }
        }
    }
    if (s.g.empty())
        return false;
    auto j = std::make_shared<MvAtlas>();
    j->g = s.g;
    j->ink = s.g[0].box;
    for (const MvGlyph& g : s.g)
        j->ink = j->ink.unite(g.box);
    j->cells = false;
    auto fit = [](int v, int lo, int hi) { return lo > hi ? (lo + hi) / 2 : std::clamp(v, lo, hi); };
    int cx = fx_round(fx_mul(lay.part[0].ax, fx_int(kPortraitW))),
        cy = fx_round(fx_mul(lay.part[0].ay, fx_int(kPortraitH)));
    s.x = fit(cx - (j->ink.x0 + j->ink.x1) / 2, m - j->ink.x0, kPortraitW - m - j->ink.x1);
    s.y = fit(cy - (j->ink.y0 + j->ink.y1) / 2, m - j->ink.y0, kPortraitH - m - j->ink.y1);
    s.ink = {j->ink.x0 + s.x, j->ink.y0 + s.y, j->ink.x1 + s.x, j->ink.y1 + s.y};
    s.px = em;
    if (lay.box.kind == MvBoxKind::Under) {
        std::vector<Rect> each(roles.size());
        for (const MvGlyph& g : s.g) {
            Rect b{g.box.x0 + s.x, g.box.y0 + s.y, g.box.x1 + s.x, g.box.y1 + s.y};
            Rect& e = each[(size_t)g.run / 2];
            e = e.empty() ? b : e.unite(b);
        }
        for (const Rect& r : each)
            if (!r.empty())
                s.boxes.push_back({r.x0 - fx_round(fx_mul(lay.box.lead, fx_int(em))),
                                   r.y0 + fx_round(fx_mul(lay.box.top, fx_int(r.y1 - r.y0))),
                                   r.x1 + fx_round(fx_mul(lay.box.tail, fx_int(em))),
                                   r.y0 + fx_round(fx_mul(lay.box.bottom, fx_int(r.y1 - r.y0)))});
        s.box_rgb = lay.box.rgb;
    }
    j->pad = (int)std::ceil(mv_cap(std_to_px(fx_mul(tok::mvHaloFade, kMvF))) / 65536.0) + 2;
    j->cut = 0;
    s.job = std::move(j);
    return true;
}

uint8_t Saver::mv_card_phase(int64_t pos) const
{
    const MvLook& look = mv_look(mv_style_);
    if (look.n_frame) {
        bool spans = false;
        for (uint8_t r = 0; r < look.n_frame; r++)
            spans = spans || look.frame[r].span != MvPageSpan::Both;
        if (!spans || !mv_plan_ || mv_plan_->first < 0 || mv_plan_->last < 0)
            return 0;
        const MvPlan& p = *mv_plan_;
        return pos >= std::min<int64_t>(p.lines[(size_t)p.first].ms + ms(tok::motion_mvCardFade),
                                        mv_off_in(mv_plan_, p.last) + mv_out_in(mv_plan_, p.last));
    }
    return 0;
}

int64_t Saver::mv_card_ms() const { return ms(tok::motion_mvCardFade); }

bool Saver::mv_lay_header(MvSlot& s, const MvLayout& lay)
{
    std::string t = ar_.artist.empty() || ar_.title.empty() ? ar_.artist + ar_.title : ar_.artist + "-" + ar_.title;
    if (t.empty())
        return false;
    int m = fx_round(fx_mul(lay.box.tail, fx_int(kPortraitW)));
    TextStyle st{lay.weight ? Weight::Regular : Weight::Light, mv_px(lay.size, kOne), 0, Case::Mixed, false, true};
    st.track64 = fx_round(fx_mul(lay.latin_track, fx_int(st.px * 64)));
    int gap = fx_round(fx_mul(lay.box.lead, fx_int(st.px))), width = std::max(1, mv_fit(kPortraitW - 2 * m) - 2 * gap);
    GlyphRun run = fonts_.run(st, t, Dir::Auto);
    s.cut = run.width64 > (int64_t)width * 64;
    bool both = !ar_.artist.empty() && !ar_.title.empty();
    if (s.cut && both && fonts_.run(st, "…-" + ar_.title, Dir::Auto).width64 <= (int64_t)width * 64)
        run = mv_dots(st, ar_.artist, width, "-" + ar_.title, nullptr, base_dir(t));
    else if (s.cut)
        run = mv_dots(st, both ? ar_.title : t, width, {}, nullptr, base_dir(both ? ar_.title : t));
    int x0 = -(int)((run.width64 + 127) / 128), base = fonts_.ascent(st.px);
    for (const GlyphRun::G& q : run.g) {
        Rect b;
        if (!fonts_.glyph_box(q.face, st.px, (int)q.gid, b) || b.empty())
            continue;
        int ox = x0 + ((q.x64 + q.dx64 + 32) >> 6), oy = base + (q.dy64 >> 6);
        MvGlyph g;
        g.face = q.face;
        g.gid = q.gid;
        g.byte = q.byte;
        g.px = st.px;
        g.ox = ox;
        g.oy = oy;
        g.box = {ox + b.x0, oy + b.y0, ox + b.x1, oy + b.y1};
        g.along = ox;
        s.g.push_back(g);
    }
    if (s.g.empty())
        return false;
    auto j = std::make_shared<MvAtlas>();
    j->g = s.g;
    j->ink = s.g[0].box;
    for (const MvGlyph& g : s.g)
        j->ink = j->ink.unite(g.box);
    j->cells = false;
    s.x = kPortraitW / 2;
    s.y = fx_round(fx_mul(lay.part[0].ay, fx_int(kPortraitH))) - (j->ink.y0 + j->ink.y1) / 2;
    s.ink = {j->ink.x0 + s.x, j->ink.y0 + s.y, j->ink.x1 + s.x, j->ink.y1 + s.y};
    s.px = st.px;
    s.track = st.track64;
    bool han = false;
    for (const char *c = t.data(), *e = c + t.size(); c < e && !han;)
        han = mv_script(utf8_next(c, e)) == 2;
    int hair = std::max(1, mv_dim(kOne)), up = 0, dn = 0;
    mv_glyph_reach(st.weight, st.serif, 2, st.px, up, dn);
    int cy = han                ? s.y + base + (up + dn) / 2 - hair / 2
             : lay.box.top > 0 ? s.y + base - fx_round(fx_mul(lay.box.top, fx_int(st.px))) - hair / 2
                               : (s.ink.y0 + s.ink.y1) / 2;
    s.boxes = {{m, cy, s.ink.x0 - gap, cy + hair}, {s.ink.x1 + gap, cy, kPortraitW - m, cy + hair}};
    if (lay.box.bottom > 0) {
        int by = fx_round(fx_mul(lay.box.bottom, fx_int(kPortraitH)));
        s.boxes.push_back({m, by, kPortraitW - m, by + hair});
    }
    s.box_rgb = lay.box.rgb;
    j->pad = (int)std::ceil(mv_cap(std_to_px(fx_mul(tok::mvHaloFade, kMvF))) / 65536.0) + 2;
    auto ramp = [](const fx (*p)[2], uint8_t n, double x) {
        if (!p || !n)
            return 1.0;
        if (x <= p[0][0] / 65536.0)
            return p[0][1] / 65536.0;
        for (uint8_t i = 1; i < n; i++)
            if (x <= p[i][0] / 65536.0) {
                double x0 = p[i - 1][0] / 65536.0, x1 = p[i][0] / 65536.0, a0 = p[i - 1][1] / 65536.0,
                       a1 = p[i][1] / 65536.0;
                return x1 > x0 ? a0 + (a1 - a0) * (x - x0) / (x1 - x0) : a1;
            }
        return p[n - 1][1] / 65536.0;
    };
    for (size_t i = 0; lay.box.ramp && i < s.boxes.size(); i++) {
        const Rect& b = s.boxes[i];
        bool low = i >= 2;
        int y0 = j->ink.y1 + 2 * j->pad + (int)i * (hair + 1);
        j->blocks.push_back({b.x0 - s.x, y0, b.x1 - s.x, y0 + b.y1 - b.y0});
        std::vector<uint8_t> f((size_t)std::max(0, b.x1 - b.x0));
        for (int x = b.x0; x < b.x1; x++)
            f[(size_t)(x - b.x0)] = (uint8_t)std::lround(
                255 * std::clamp(ramp(low ? lay.box.ramp->low : lay.box.ramp->side,
                                      low ? lay.box.ramp->n_low : lay.box.ramp->n_side, (x + 0.5) / kPortraitW),
                                 0.0, 1.0));
        j->fades.push_back(std::move(f));
    }
    for (const Rect& b : j->blocks)
        j->ink = j->ink.unite(b);
    j->cut = 0;
    s.job = std::move(j);
    return true;
}

std::string Saver::mv_row_text(const MvTitleRow& r) const
{
    bool both = !ar_.title.empty() && !ar_.artist.empty();
    return r.field == MvField::Title    ? ar_.title
           : r.field == MvField::Artist ? ar_.artist
           : r.field == MvField::Album  ? ar_.album
           : r.field == MvField::Header ? (both ? ar_.artist + "-" + ar_.title : ar_.artist + ar_.title)
           : r.field == MvField::Song
               ? (both ? ar_.title + (r.joiner ? r.joiner : "") + ar_.artist : ar_.title + ar_.artist)
           : r.field == MvField::Count  ? std::string("0123456789%")
                                        : std::string();
}

bool Saver::mv_lay_rows(MvSlot& s, const MvLook& look, const MvTitleRow* rows, uint8_t n, int apart,
                        const MvPage* pg)
{
    int m = px(tok::saverBottomMargin), wide = mv_fit(kPortraitW - 2 * m);
    struct Laid {
        GlyphRun label, name, tail;
        TextStyle st, lst;
        const MvTitleRow* row = nullptr;
        int lw = 0, nw = 0;
        bool stack = false, upright = false;
        VerticalLine column;
    };
    std::vector<Laid> laid;
    const MvLayout* lay = nullptr;
    auto row_span = [&](const Laid& x, int& w0, int& h0, int sw, int sh) {
        int gap = x.lw && !x.stack ? fx_round(fx_mul(x.row->gap, fx_int(x.st.px))) : 0;
        w0 = x.upright ? x.nw : x.stack ? std::max(x.lw, x.nw) : x.lw + gap + x.nw;
        h0 = x.upright ? (int)((x.column.height64 + 63) >> 6) : fonts_.ascent(x.st.px) + fonts_.descent(x.st.px);
        MvReach r = mv_travel(mv_layout(look, x.row->layout), x.st.px, w0, h0, 0);
        if (pg) {
            fx kx0 = 0, kx1 = 0, ky0 = 0, ky1 = 0, z = std::max(kOne, pg->zoom_to);
            for (uint8_t k = 0; pg->keys && k < pg->n_keys; k++) {
                kx0 = std::min(kx0, pg->keys[k].dx);
                kx1 = std::max(kx1, pg->keys[k].dx);
                ky0 = std::min(ky0, pg->keys[k].dy);
                ky1 = std::max(ky1, pg->keys[k].dy);
                z = std::max(z, pg->keys[k].z);
            }
            int zx = fx_round(fx_mul((z - kOne) / 2, fx_int(w0))), zy = fx_round(fx_mul((z - kOne) / 2, fx_int(h0)));
            r.l += fx_round(fx_mul(-kx0, fx_int(sw))) + zx;
            r.r += fx_round(fx_mul(kx1, fx_int(sw))) + zx;
            r.t += fx_round(fx_mul(-ky0, fx_int(sh))) + zy;
            r.b += fx_round(fx_mul(ky1, fx_int(sh))) + zy;
        }
        return r;
    };
    auto rows_reach = [&](size_t r0, size_t r1) {
        MvReach out;
        for (size_t r = r0; r < r1 && r < laid.size(); r++) {
            int w0 = 0, h0 = 0;
            MvReach q = row_span(laid[r], w0, h0, kPortraitW, kPortraitH);
            out.l = std::max(out.l, q.l);
            out.t = std::max(out.t, q.t);
            out.r = std::max(out.r, q.r);
            out.b = std::max(out.b, q.b);
        }
        return out;
    };
    auto column = [&](const TextStyle& vs, const std::string& t, int high, uint32_t& shown) {
        VerticalLine v = fonts_.vertical(vs, t, 0, vs.px * 64);
        shown = UINT32_MAX;
        if (v.height64 <= (int64_t)high * 64)
            return v;
        std::vector<uint32_t> at;
        for (const char *p = t.data(), *e = p + t.size(); p < e;) {
            uint32_t b = (uint32_t)(p - t.data()), c = utf8_next(p, e);
            if (b > 0 && !blank_cp(c) && !mark_cp(c))
                at.push_back(b);
        }
        auto dots = [&](uint32_t b) {
            return fonts_.vertical(vs, std::string(stripped(std::string_view(t).substr(0, b))) + "…", 0, vs.px * 64);
        };
        auto in = std::partition_point(at.begin(), at.end(),
                                       [&](uint32_t b) { return dots(b).height64 <= (int64_t)high * 64; });
        shown = in == at.begin() ? 0 : *(in - 1);
        return dots(shown);
    };
    for (uint8_t i = 0; i < n; i++) {
        const MvTitleRow& r = rows[i];
        const MvLayout& ly = mv_layout(look, r.layout);
        std::string text = mv_row_text(r);
        if (r.field != MvField::Label && text.empty())
            continue;
        const char* join = r.field == MvField::Song ? nullptr : r.joiner;
        std::string head = r.label ? r.label : "";
        uint32_t from = 0;
        if (join && !head.empty()) {
            text = head + join + text;
            from = (uint32_t)(head.size() + std::string_view(join).size()) + 1;
        }
        Dir text_dir = base_dir(text);
        bool serif = r.face == MvFace::Serif || (r.face == MvFace::Lyric && kana(text));
        const MvLayout* ll = r.label_layout != kMvNone ? &mv_layout(look, r.label_layout) : nullptr;
        bool stack = r.stack && !join && !head.empty();
        auto lay_row = [&](fx gz, std::vector<Laid>& out, uint32_t& shown) {
            TextStyle st{r.weight, mv_px(ly.size, gz), 0, r.tcase, false, serif};
            TextStyle lst = !ll ? st
                                : TextStyle{r.label_weight, mv_px(ll->size, gz), 0, r.tcase, false,
                                            r.label_face == MvFace::Serif ||
                                                (r.label_face == MvFace::Lyric && kana(head))};
            auto runs = [&](Laid& l) {
                l.st.track64 = fx_round(fx_mul(r.track, fx_int(l.st.px * 64)));
                l.lst.track64 = fx_round(fx_mul(ll ? r.label_track : r.track, fx_int(l.lst.px * 64)));
                l.label = join || head.empty() ? GlyphRun{} : fonts_.run(l.lst, head, Dir::Auto);
                l.name = fonts_.run(l.st, join || r.field != MvField::Label ? text : std::string(), text_dir);
                l.lw = (int)((l.label.width64 + 63) >> 6);
                l.nw = (int)((l.name.width64 + 63) >> 6);
            };
            Laid l{{}, {}, {}, st, lst, &r};
            l.stack = stack;
            runs(l);
            auto span = [&](int g) { return stack ? std::max(l.lw, l.nw) : l.lw + g + l.nw; };
            int gap = l.lw && !stack ? fx_round(fx_mul(r.gap, fx_int(l.st.px))) : 0,
                lo = mv_px(ly.min_size ? ly.min_size : ly.size, gz),
                edge = fx_round(fx_mul(ly.box.lead, fx_int(l.st.px))),
                hair = fx_round(fx_mul(ly.box.bottom - ly.box.top, fx_int(kMvFitH))) - 2 * edge,
                far = ly.turn != 90 && ly.turn != -90 ? wide
                      : ly.box.kind == MvBoxKind::Hair ? std::max(1, hair)
                                                       : mv_fit(kPortraitH - 2 * m),
                room = ly.wrap ? std::min(far, fx_round(fx_mul(ly.wrap, fx_int(mv_px(ly.size, kOne))))) : far;
            bool cjk = false;
            for (const char *p = text.data(), *e = p + text.size(); p < e && !cjk && (ly.turn == 90 || ly.turn == -90);)
                cjk = cjk_cp(utf8_next(p, e));
            l.upright = cjk && !l.lw;
            if (!l.upright && span(gap) > room && l.st.px > lo) {
                int was = l.st.px;
                l.st.px = std::max(lo, (int)((int64_t)l.st.px * room / std::max(1, span(gap))));
                l.lst.px = ll ? std::max(1, (int)((int64_t)l.lst.px * l.st.px / was)) : l.st.px;
                runs(l);
            }
            gap = l.lw && !stack ? fx_round(fx_mul(r.gap, fx_int(l.st.px))) : 0;
            int cut = stack ? 0 : l.lw + gap;
            shown = UINT32_MAX;
            if (l.upright) {
                l.column = column(l.st, text, room, shown);
                l.nw = (l.column.width64 + 63) >> 6;
                out.push_back(std::move(l));
                return;
            }
            if (span(gap) > room && !text.empty() && ly.lines > 1 && r.field != MvField::Label) {
                std::vector<MvRow> wr;
                mv_rows(l.st, text, std::max(1, room - cut), wr, true, false, {}, from);
                if (wr.size() >= 2 && wr[1].b >= from) {
                    size_t keep = std::min<size_t>(wr.size(), ly.lines) - 1;
                    std::string_view rest = stripped(std::string_view(text).substr(wr[keep].b));
                    for (size_t q = 0; q < keep; q++) {
                        Laid w{q ? GlyphRun{} : std::move(l.label), std::move(wr[q].run), {}, l.st, l.lst, &r};
                        w.lw = q ? 0 : l.lw;
                        w.stack = !q && stack;
                        w.nw = (int)((w.name.width64 + 63) >> 6);
                        out.push_back(std::move(w));
                    }
                    uint32_t rb = (uint32_t)(rest.data() - text.data());
                    GlyphRun last = mv_levels(text, text_dir)
                                        ? mv_span(fonts_, l.st, *fonts_.layout(l.st, text, text_dir), rb,
                                                  rb + (uint32_t)rest.size())
                                        : fonts_.run(l.st, rest, text_dir);
                    Laid z{{}, std::move(last), {}, l.st, l.lst, &r};
                    if (uint32_t k = 0; z.name.width64 > (int64_t)room * 64) {
                        z.name = mv_dots(z.st, rest, room, {}, &k, text_dir);
                        shown = (uint32_t)(rest.data() - text.data()) + k;
                    }
                    z.nw = (int)((z.name.width64 + 63) >> 6);
                    out.push_back(std::move(z));
                    return;
                }
            }
            if (span(gap) > room && !text.empty())
                l.name = join || r.field != MvField::Label
                             ? mv_dots(l.st, text, std::max(1, room - cut), {}, &shown, text_dir)
                             : mv_dots(l.lst, head, std::max(1, room - cut), {}, &shown);
            l.nw = (int)((l.name.width64 + 63) >> 6);
            out.push_back(std::move(l));
        };
        auto least = [](const std::vector<Laid>& v) {
            int p = INT32_MAX;
            for (const Laid& x : v)
                p = std::min(p, x.st.px);
            return p;
        };
        std::vector<Laid> was, up;
        uint32_t shown = 0, more = 0;
        lay_row(kOne, was, shown);
        if (kMvF != kOne)
            lay_row(kMvF, up, more);
        lay = lay ? lay : &ly;
        bool clear = std::all_of(up.begin(), up.end(), [&](const Laid& x) {
            int w0 = 0, h0 = 0;
            MvReach q = row_span(x, w0, h0, kMvFitW, kMvFitH);
            return q.held ? w0 + q.l + q.r <= kMvFitW && h0 + q.t + q.b <= kMvFitH
                          : w0 + q.l + q.r <= wide && h0 + q.t + q.b <= mv_fit(kPortraitH - 2 * m);
        });
        for (Laid& x : kMvF != kOne && more >= shown && least(up) >= least(was) && clear ? up : was)
            laid.push_back(std::move(x));
    }
    if (laid.empty() || !lay)
        return false;
    if (const MvLayout& zl = mv_layout(look, laid.back().row->layout); zl.typed && zl.cursor) {
        Laid& z = laid.back();
        z.tail = fonts_.run(z.st, zl.cursor, Dir::Auto);
        z.nw += (int)((z.tail.width64 + 63) >> 6);
    }
    int lw = 0, nw = 0, em = laid[0].st.px;
    for (const Laid& l : laid) {
        lw = std::max(lw, l.stack ? 0 : l.lw);
        nw = std::max(nw, l.stack ? std::max(l.lw, l.nw) : l.nw);
    }
    int base = 0, seq = 0;
    std::vector<std::pair<int, int>> pens;
    for (size_t r = 0; r < laid.size(); r++) {
        const Laid& l = laid[r];
        const MvLayout& ly = mv_layout(look, l.row->layout);
        const MvLayout& fl = l.stack && l.row->label_layout != kMvNone ? mv_layout(look, l.row->label_layout) : ly;
        int gap = lw ? fx_round(fx_mul(l.row->gap, fx_int(l.st.px))) : 0, fpx = l.stack ? l.lst.px : l.st.px;
        bool piece = r && laid[r - 1].row == l.row;
        fx lp = piece ? ly.piece_pitch : fl.line_pitch;
        int pitch = lp ? fx_round(fx_mul(lp, fx_int(fpx))) : fonts_.ascent(fpx) + fonts_.descent(fpx);
        base += r ? pitch : fonts_.ascent(fpx);
        int lbase = base;
        if (l.stack)
            base += ly.line_pitch ? fx_round(fx_mul(ly.line_pitch, fx_int(l.st.px)))
                                  : fonts_.descent(l.lst.px) + fonts_.ascent(l.st.px);
        auto place = [](uint8_t align, int w, int col) {
            return align == kMvRight ? col - w : align == kMvMid ? (col - w) / 2 : 0;
        };
        int col = lw ? lw + gap : 0, nx = col + place(l.row->name_align, l.nw, nw);
        for (size_t k = 0; l.upright && k < l.column.g.size(); k++) {
            const VerticalLine::G& q = l.column.g[k];
            if (q.box.empty())
                continue;
            int dy = base - fonts_.ascent(l.st.px);
            MvGlyph g;
            g.face = q.face;
            g.angle = (int16_t)q.angle;
            g.gid = q.gid;
            g.byte = q.byte;
            g.px = l.st.px;
            g.ox = nx + ((q.x64 + 32) >> 6);
            g.oy = dy + ((q.y64 + 32) >> 6);
            g.box = {q.box.x0 + nx, q.box.y0 + dy, q.box.x1 + nx, q.box.y1 + dy};
            g.run = (int)(2 * r) + 1;
            g.along = g.ox;
            g.step = (int16_t)k;
            g.steps = (int16_t)l.column.g.size();
            s.g.push_back(g);
        }
        if (l.upright)
            base += (int)((l.column.height64 + 63) >> 6) - fonts_.ascent(l.st.px) - fonts_.descent(l.st.px);
        for (int k = 0; k < 3 && !l.upright; k++) {
            const GlyphRun& run = k == 2 ? l.tail : k ? l.name : l.label;
            int x0 = k == 2  ? nx + (int)((l.name.width64 + 63) >> 6)
                     : k     ? nx
                     : l.stack ? col + place(l.row->label_align, l.lw, nw)
                               : place(l.row->label_align, l.lw, lw);
            int at = k ? base : lbase, gpx = k ? l.st.px : l.lst.px, step = -1, steps = 0;
            auto moves = [&](size_t i) { return !i || run.g[i].byte != run.g[i - 1].byte; };
            for (size_t i = 0; i < run.g.size(); i++)
                steps += moves(i);
            for (const GlyphRun::G& q : run.g) {
                step += moves((size_t)(&q - run.g.data()));
                if (ly.typed && (k < 2 || pens.size() == (size_t)seq))
                    pens.push_back({x0 + ((q.x64 + 32) >> 6), at});
                Rect b;
                if (!fonts_.glyph_box(q.face, gpx, (int)q.gid, b) || b.empty()) {
                    seq += ly.typed && k < 2;
                    continue;
                }
                if (k == 2 && s.cursor >= 0)
                    continue;
                int ox = x0 + ((q.x64 + q.dx64 + 32) >> 6), oy = at + (q.dy64 >> 6);
                MvGlyph g;
                g.face = q.face;
                g.gid = q.gid;
                g.byte = q.byte;
                g.px = gpx;
                g.ox = ox;
                g.oy = oy;
                g.box = {ox + b.x0, oy + b.y0, ox + b.x1, oy + b.y1};
                g.run = (int)(2 * r) + std::min(k, 1);
                g.along = ox;
                g.step = (int16_t)step;
                g.steps = (int16_t)steps;
                if (k == 2)
                    s.cursor = (int)s.g.size();
                g.at = ly.typed ? seq : 0;
                seq += ly.typed && k < 2;
                s.g.push_back(g);
            }
        }
    }
    if (s.g.empty())
        return false;
    auto spin = [&](size_t r0, size_t r1, int turn) {
        auto ours = [&](const MvGlyph& g) { return (size_t)(g.run / 2) >= r0 && (size_t)(g.run / 2) < r1; };
        Rect u;
        for (const MvGlyph& g : s.g)
            if (turn && ours(g))
                u = u.empty() ? g.box : u.unite(g.box);
        if (u.empty())
            return;
        bool quarter = turn == 90 || turn == -90;
        double th = turn * M_PI / 180, c = quarter ? 0 : std::cos(th), sn = quarter ? turn / 90 : std::sin(th),
               cx = (u.x0 + u.x1) / 2.0, cy = (u.y0 + u.y1) / 2.0;
        for (MvGlyph& g : s.g) {
            if (!ours(g))
                continue;
            double bx[2] = {(double)(g.box.x0 - g.ox), (double)(g.box.x1 - g.ox)},
                   by[2] = {(double)(g.box.y0 - g.oy), (double)(g.box.y1 - g.oy)}, x0 = 1e9, y0 = 1e9, x1 = -1e9,
                   y1 = -1e9;
            for (double x : bx)
                for (double y : by) {
                    x0 = std::min(x0, x * c - y * sn);
                    x1 = std::max(x1, x * c - y * sn);
                    y0 = std::min(y0, x * sn + y * c);
                    y1 = std::max(y1, x * sn + y * c);
                }
            double dx = g.ox - cx, dy = g.oy - cy;
            g.ox = (int)std::lround(cx + dx * c - dy * sn);
            g.oy = (int)std::lround(cy + dx * sn + dy * c);
            g.along = g.ox;
            g.angle = (int16_t)(g.angle + turn);
            g.box = {g.ox + (int)std::floor(x0), g.oy + (int)std::floor(y0), g.ox + (int)std::ceil(x1),
                     g.oy + (int)std::ceil(y1)};
        }
    };
    for (size_t r0 = 0, r1 = 1; r0 < laid.size(); r0 = r1++) {
        while (r1 < laid.size() && laid[r1].row == laid[r0].row)
            r1++;
        spin(r0, r1, laid[r0].upright ? 0 : mv_layout(look, laid[r0].row->layout).turn);
    }
    spin(0, laid.size(), s.turn);
    if (s.cursor >= 0) {
        const MvGlyph& c = s.g[(size_t)s.cursor];
        for (const std::pair<int, int>& p : pens) {
            int dx = p.first - pens.back().first, dy = p.second - pens.back().second;
            s.stops.push_back({c.box.x0 + dx, c.box.y0 + dy, c.box.x1 + dx, c.box.y1 + dy});
        }
    }
    bool groups = false;
    int gx = 0, gy = 0;
    std::vector<MvPack> packs;
    for (size_t r = 1; apart && r < laid.size(); r++)
        groups = groups || laid[r].row->layout != laid[r - 1].row->layout;
    for (size_t r0 = 0; groups && r0 < laid.size();) {
        size_t r1 = r0 + 1;
        while (r1 < laid.size() && laid[r1].row->layout == laid[r0].row->layout)
            r1++;
        auto ours = [&](const MvGlyph& g) { return (size_t)(g.run / 2) >= r0 && (size_t)(g.run / 2) < r1; };
        Rect u;
        for (const MvGlyph& g : s.g)
            if (ours(g))
                u = u.empty() ? g.box : u.unite(g.box);
        int x = 0, y = 0;
        if (!u.empty())
            mv_place(look, laid[r0].row->layout, u, x, y, rows_reach(r0, r1));
        if (!r0) {
            gx = x;
            gy = y;
        }
        for (MvGlyph& g : s.g)
            if (ours(g)) {
                g.ox += x - gx;
                g.oy += y - gy;
                g.along += x - gx;
                g.box = {g.box.x0 + x - gx, g.box.y0 + y - gy, g.box.x1 + x - gx, g.box.y1 + y - gy};
            }
        if (!u.empty())
            packs.push_back({r0, r1, 0, 0, {u.x0 + x - gx, u.y0 + y - gy, u.x1 + x - gx, u.y1 + y - gy}});
        r0 = r1;
    }
    int cursor = 0, apart_px = 2 * apart + 2;
    for (MvPack& k : packs) {
        k.dx = cursor - k.at.x0;
        k.dy = -k.at.y0;
        k.at = {cursor, 0, cursor + k.at.x1 - k.at.x0, k.at.y1 - k.at.y0};
        cursor = k.at.x1 + apart_px;
    }
    Rect screen = s.g[0].box;
    for (const MvGlyph& g : s.g)
        screen = screen.unite(g.box);
    auto j = std::make_shared<MvAtlas>();
    j->g = s.g;
    j->ink = screen;
    if (packs.size() > 1) {
        j->packs = packs;
        j->ink = packs[0].at;
        for (const MvPack& k : packs)
            j->ink = j->ink.unite(k.at);
    }
    const MvCount* cn = laid.size() == 1 && laid[0].row->field == MvField::Count && s.g.size() == 11 ? lay->count
                                                                                                       : nullptr;
    Rect pin = j->ink;
    if (cn) {
        GlyphRun two = fonts_.run(laid[0].st, "00%", Dir::Auto);
        Rect u;
        for (const GlyphRun::G& q : two.g) {
            Rect b;
            if (!fonts_.glyph_box(q.face, laid[0].st.px, (int)q.gid, b) || b.empty())
                continue;
            int ox = s.g[0].ox + ((q.x64 + q.dx64 + 32) >> 6), oy = s.g[0].oy + (q.dy64 >> 6);
            Rect gb{ox + b.x0, oy + b.y0, ox + b.x1, oy + b.y1};
            u = u.empty() ? gb : u.unite(gb);
        }
        pin = u.empty() ? pin : u;
    }
    if (groups) {
        s.x = gx;
        s.y = gy;
    } else {
        mv_place(look, (uint8_t)(lay - look.layouts), pin, s.x, s.y, rows_reach(0, laid.size()));
    }
    s.hairs.clear();
    for (size_t r = 0; r < laid.size(); r++) {
        const MvBox& hb = mv_layout(look, laid[r].row->layout).box;
        Rect u;
        for (const MvGlyph& g : s.g)
            if (hb.kind == MvBoxKind::Hair && (size_t)(g.run / 2) == r)
                u = u.empty() ? g.box : u.unite(g.box);
        if (u.empty())
            continue;
        int w = std::max(1, fx_round(tok::mvRule)), x0 = s.x + (u.x0 + u.x1 - w) / 2,
            gap = fx_round(fx_mul(hb.lead, fx_int(laid[r].st.px))), y0 = fx_round(fx_mul(hb.top, fx_int(kPortraitH))),
            y1 = fx_round(fx_mul(hb.bottom, fx_int(kPortraitH)));
        for (Rect h : {Rect{x0, y0, x0 + w, s.y + u.y0 - gap}, Rect{x0, s.y + u.y1 + gap, x0 + w, y1}})
            if (!h.empty())
                s.hairs.push_back(h);
    }
    if (cn) {
        int sz = std::max(1, fx_round(fx_mul(cn->size, fx_int(em)))), pitch = fx_round(fx_mul(cn->pitch, fx_int(em)));
        int cx = fx_round(fx_mul(lay->part[0].ax, fx_int(kPortraitW))) - s.x,
            cy = (pin.y0 + pin.y1) / 2 + fx_round(fx_mul(cn->drop, fx_int(em))) - sz / 2,
            x0 = cx - ((cn->squares - 1) * pitch + sz) / 2;
        for (int k = 0; k < cn->squares; k++) {
            j->blocks.push_back({x0 + k * pitch, cy, x0 + k * pitch + sz, cy + sz});
            j->ink = j->ink.unite(j->blocks.back());
        }
    }
    const Rect& si = j->packs.empty() ? j->ink : screen;
    s.ink = {si.x0 + s.x, si.y0 + s.y, si.x1 + s.x, si.y1 + s.y};
    s.px = em;
    s.least = em;
    for (const MvGlyph& g : s.g)
        s.least = std::min(s.least, g.px);
    s.rows = (int)laid.size();
    s.layout = laid[0].row->layout;
    s.kind = MvKind::Big;
    bool mixed = false;
    for (const Laid& l : laid)
        mixed = mixed || l.row->layout != s.layout ||
                (l.row->label_layout != kMvNone && l.row->label_layout != s.layout);
    for (size_t r = 0; mixed && r < laid.size(); r++) {
        s.inks.push_back(laid[r].row->label_layout != kMvNone ? laid[r].row->label_layout : laid[r].row->layout);
        s.inks.push_back(laid[r].row->layout);
    }
    if (lay->box.kind == MvBoxKind::Under) {
        bool hug = lay->box.pad && !lay->turn;
        std::vector<Rect> each(laid.size());
        std::vector<std::pair<int, int>> reach(laid.size());
        for (size_t r = 0; hug && r < laid.size(); r++) {
            std::string t = mv_row_text(*laid[r].row) + (laid[r].row->label ? laid[r].row->label : "");
            bool seen[4] = {};
            for (const char *c = t.data(), *e = c + t.size(); c < e;)
                if (int k = mv_script(utf8_next(c, e)); k)
                    seen[k] = true;
            seen[0] = !seen[1] && !seen[2] && !seen[3];
            for (int k = 0, any = 0; k < 4; k++)
                if (seen[k]) {
                    int up = 0, dn = 0;
                    mv_glyph_reach(laid[r].st.weight, laid[r].st.serif, k, laid[r].st.px, up, dn);
                    reach[r] = {any ? std::min(reach[r].first, up) : up, any ? std::max(reach[r].second, dn) : dn};
                    any = 1;
                }
        }
        for (const MvGlyph& g : s.g) {
            const std::pair<int, int>& rr = reach[(size_t)g.run / 2];
            Rect b = hug ? Rect{g.box.x0 + s.x, g.oy + rr.first + s.y, g.box.x1 + s.x, g.oy + rr.second + s.y}
                         : Rect{g.box.x0 + s.x, g.box.y0 + s.y, g.box.x1 + s.x, g.box.y1 + s.y};
            Rect& e = each[(size_t)g.run / 2];
            e = e.empty() ? b : e.unite(b);
        }
        int pad = fx_round(fx_mul(lay->box.pad, fx_int(em)));
        for (const Rect& r : each)
            if (!r.empty())
                s.boxes.push_back({r.x0 - fx_round(fx_mul(lay->box.lead, fx_int(em))),
                                   hug ? r.y0 - pad : r.y0 + fx_round(fx_mul(lay->box.top, fx_int(r.y1 - r.y0))),
                                   r.x1 + fx_round(fx_mul(lay->box.tail, fx_int(em))),
                                   hug ? r.y1 + pad : r.y0 + fx_round(fx_mul(lay->box.bottom, fx_int(r.y1 - r.y0)))});
        s.box_rgb = lay->box.rgb;
    } else if (lay->box.kind == MvBoxKind::Pill && lay->box.ring) {
        const MvBox& bx = lay->box;
        auto in_em = [&](fx v) { return fx_round(fx_mul(v, fx_int(em))); };
        int rise = base - fonts_.ascent(laid[0].stack ? laid[0].lst.px : laid[0].st.px),
            least = fx_round(fx_mul(bx.min_w, fx_int(kPortraitW))),
            w = std::min(std::max(s.ink.x1 - s.ink.x0 + 2 * in_em(bx.lead), least), kPortraitW - 2 * m),
            h = in_em(bx.w) + rise, cx = (s.ink.x0 + s.ink.x1 - w) / 2, cy = (s.ink.y0 + s.ink.y1 - h) / 2;
        s.boxes.push_back({cx, cy, cx + w, cy + h});
        s.box_rgb = bx.rgb;
        j->deco = {cx - s.x, cy - s.y, cx + w - s.x, cy + h - s.y};
        j->ring = std::max(1, in_em(bx.ring));
        j->dash = std::max(1, in_em(bx.dash));
        j->gap = bx.gap ? std::max(1, in_em(bx.gap)) : 0;
        j->hollow = bx.hollow;
        j->stroke = bx.line ? std::max(1, in_em(bx.line)) : 1;
    }
    j->cut = 0;
    s.job = std::move(j);
    return true;
}

bool Saver::mv_lay_page(MvSlot& s, const MvPageRec& r)
{
    const MvLook& look = *s.pages->look;
    const MvPage& pg = look.pages[r.page];
    s.gen = ++mv_slot_gen_;
    if (!mv_lay_rows(s, look, pg.rows + r.row, r.rows, 0, &pg))
        return false;
    MvAtlas& j = *s.job;
    const MvLayout& lay = mv_layout(look, s.layout);
    int64_t base = mv_page_at(look, pg, r.row, s.layout, r.fixed), n = (int64_t)s.g.size() - (s.cursor >= 0),
            last = INT64_MIN;
    std::vector<int64_t> rank(s.g.size());
    for (size_t k = 0; k < s.g.size(); k++)
        rank[k] = (int64_t)k;
    if (lay.shuffle && !lay.typed) {
        uint32_t h = (uint32_t)hash64(ar_.title, hash64(ar_.artist)) ^ (uint32_t)(r.page * 64 + r.row) * 0x9E3779B1u;
        for (size_t k = s.g.size(); k > 1; k--) {
            h ^= h << 13;
            h ^= h >> 17;
            h ^= h << 5;
            std::swap(rank[k - 1], rank[h % k]);
        }
    }
    for (size_t k = 0; k < s.g.size(); k++) {
        s.g[k].at = base + (lay.typed     ? s.g[k].at * r.step
                            : lay.shuffle ? rank[k] * r.fixed / std::max<int64_t>(1, n)
                                          : (int64_t)k * (lay.reveal ? r.step : 0));
        j.g[k].at = s.g[k].at;
        j.unit.push_back((int)k);
        j.ubox.push_back(s.g[k].box);
        last = std::max(last, s.g[k].at);
        s.in0 = k ? std::min(s.in0, s.g[k].at) : s.g[k].at;
    }
    s.type_ms = lay.typed ? r.step : 0;
    s.reveal = lay.count && !j.blocks.empty()
                   ? base + (mv_count_steps(*lay.count, r.fixed) + 1) * std::max(1, ms(lay.count->tick_ms))
                   : last + ms(lay.move_ms);
    int r1 = std::max(1, mv_dim(fx_mul(tok::mvBlur, kMvF)));
    for (int lvl = 0; lvl < kMvLevels; lvl++)
        j.rad[lvl] = lvl * r1;
    j.pad = j.rad[kMvLevels - 1] + 2;
    if (lay.glow)
        j.pad = std::max(j.pad, (int)std::ceil(lay.glow_em / 65536.0 * s.px) + 2);
    return true;
}

std::shared_ptr<const Saver::MvPages> Saver::mv_pages(const std::shared_ptr<const MvPlan>& plan,
                                                      const std::string& key, int64_t pos, int64_t earliest)
{
    auto set = std::make_shared<MvPages>();
    set->plan = plan;
    set->look = plan->look;
    set->key = key;
    const MvPlan& p = *plan;
    const MvLook& k = *p.look;
    if (p.first < 0 || p.last < 0)
        return set;
    auto groups = [&](const MvPage& g, auto&& each) {
        for (uint8_t a0 = 0, a1 = 1; a0 < g.n_rows; a0 = a1++) {
            while (a1 < g.n_rows &&
                   (g.rows[a1].layout == g.rows[a0].layout || mv_layout(k, g.rows[a1].layout).join) &&
                   g.rows[a1].field != MvField::Count && g.rows[a0].field != MvField::Count)
                a1++;
            each(a0, a1);
        }
    };
    std::vector<int64_t> drawn(k.n_pages, -1);
    auto glyphs = [&](const MvPage& g) {
        int64_t& d = drawn[(size_t)(&g - k.pages)];
        if (d >= 0)
            return d;
        d = 0;
        groups(g, [&](uint8_t a0, uint8_t a1) {
            MvSlot scratch;
            if (g.rows[a0].field == MvField::Count || !mv_lay_rows(scratch, k, g.rows + a0, (uint8_t)(a1 - a0)))
                return;
            const MvLayout& sl = mv_layout(k, scratch.layout);
            int64_t n = 0;
            for (size_t q = 0; q < scratch.g.size(); q++)
                if ((int)q != scratch.cursor)
                    n = sl.typed ? std::max<int64_t>(n, scratch.g[q].at + 1) : n + 1;
            d += sl.typed || sl.reveal ? n : 0;
        });
        return d;
    };
    auto empty = [&](const MvPage& g) {
        for (uint8_t r = 0; r < g.n_rows; r++) {
            const MvTitleRow& w = g.rows[r];
            if (w.field == MvField::Label || w.field == MvField::Count || !mv_row_text(w).empty())
                return false;
        }
        return true;
    };
    auto lead_of = [&](const MvPage& g, const MvPageRec& q) {
        for (uint8_t i = q.row; i < q.row + q.rows; i++)
            if (g.rows[i].field == MvField::Label || !mv_row_text(g.rows[i]).empty())
                return g.rows[i].layout;
        return g.rows[q.row].layout;
    };
    auto shown = [&](const MvPageRec& r) -> const MvPageRec* {
        for (const MvSlot& o : mv_page_)
            if (o.page >= 0 && o.leave < 0 && o.pages && o.pages->key == key && o.pages->look == p.look) {
                const MvPageRec& q = o.pages->recs[(size_t)o.page];
                if (q.page == r.page && q.from == r.from && q.to == r.to)
                    return &q;
            }
        return nullptr;
    };
    int64_t floor = ms(tok::motion_mvPageFloor);
    for (MvPageSpan span : {MvPageSpan::Intro, MvPageSpan::Outro}) {
        int64_t a = span == MvPageSpan::Intro ? 0 : mv_off_in(plan, p.last) + mv_out_in(plan, p.last),
                b = span == MvPageSpan::Intro ? p.lines[(size_t)p.first].show : p.end;
        std::vector<uint8_t> on;
        for (uint8_t i = 0; i < k.n_pages; i++)
            if (k.pages[i].span == span && k.pages[i].instead == kMvNone && !empty(k.pages[i]))
                on.push_back(i);
        if (on.empty())
            continue;
        const MvPage& tail = k.pages[on.back()];
        if (b - a - (tail.keep ? tail.lead_ms : 0) < floor)
            continue;
        if (a - pos > kLeadMs + kPageAheadMs) {
            set->due = std::min(set->due, a - kLeadMs - kPageAheadMs);
            continue;
        }
        int64_t lead = k.pages[on.back()].lead_ms, room = 0, cover = 0;
        auto rooms = [&] {
            room = b - lead - a;
            cover = 0;
            for (uint8_t i : on)
                cover = k.pages[i].under_card ? std::clamp<int64_t>(p.page_open - a, 0, std::max<int64_t>(0, room))
                                              : cover;
            room -= cover;
        };
        rooms();
        std::vector<int64_t> len, step, fix;
        auto sums = [&](const MvPage& g, int64_t& full, int64_t& held, int64_t& fast) {
            int64_t n = glyphs(g);
            full += g.len.fixed_ms + g.len.glyph_ms * n + g.len.hold_ms;
            held += g.len.fixed_ms + g.len.glyph_ms * n + g.min.hold_ms;
            fast += g.min.fixed_ms + g.min.glyph_ms * n + g.min.hold_ms;
        };
        auto fit = [&](const MvPage& g, int64_t full, int64_t held, int64_t fast, int64_t space, int64_t& length,
                       int64_t& rate, int64_t& fixed) {
            int64_t n = glyphs(g), reveal = g.len.fixed_ms + g.len.glyph_ms * n, hold = g.len.hold_ms;
            int64_t least = g.min.fixed_ms + g.min.glyph_ms * n;
            rate = g.len.glyph_ms;
            fixed = g.len.fixed_ms;
            if (full > space && held <= space) {
                hold -= (g.len.hold_ms - g.min.hold_ms) * (full - space) / std::max<int64_t>(1, full - held);
            } else if (full > space) {
                int64_t over = std::min(held - fast, held - space), span = std::max<int64_t>(1, held - fast);
                hold = g.min.hold_ms;
                reveal -= (reveal - least) * over / span;
                rate -= (g.len.glyph_ms - g.min.glyph_ms) * over / span;
                fixed -= (g.len.fixed_ms - g.min.fixed_ms) * over / span;
            }
            length = reveal + hold;
        };
        auto solve = [&] {
            int64_t full = 0, held = 0, fast = 0;
            for (uint8_t i : on)
                sums(k.pages[i], full, held, fast);
            len.assign(on.size(), 0);
            step.assign(on.size(), 0);
            fix.assign(on.size(), 0);
            for (size_t x = 0; x < on.size(); x++)
                fit(k.pages[on[x]], full, held, fast, room, len[x], step[x], fix[x]);
            return fast <= room;
        };
        while (!solve()) {
            int drop = -1;
            for (size_t x = 0; x < on.size(); x++)
                if (!k.pages[on[x]].keep && (drop < 0 || k.pages[on[x]].drop < k.pages[on[(size_t)drop]].drop))
                    drop = (int)x;
            if (drop < 0)
                break;
            uint8_t gone = on[(size_t)drop];
            on.erase(on.begin() + drop);
            for (uint8_t i = 0; i < k.n_pages; i++)
                if (k.pages[i].instead == gone && !empty(k.pages[i])) {
                    on.insert(on.begin() + drop, i);
                    break;
                }
            lead = !on.empty() ? k.pages[on.back()].lead_ms : lead;
            rooms();
        }
        if (on.empty())
            continue;
        for (uint8_t i : on)
            set->open = k.pages[i].under_card ? a + cover : set->open;
        int64_t sum = 0;
        for (int64_t v : len)
            sum += v;
        if (sum > room)
            for (size_t x = 0; x < len.size(); x++) {
                len[x] = len[x] * room / std::max<int64_t>(1, sum);
                step[x] = step[x] * room / std::max<int64_t>(1, sum);
                fix[x] = fix[x] * room / std::max<int64_t>(1, sum);
            }
        sum = std::min(sum, room);
        int rest = -1;
        for (size_t x = 0; x < on.size(); x++)
            rest = k.pages[on[x]].rest && rest < 0 ? (int)x : rest;
        for (size_t x = 0; x < on.size(); x++)
            rest = k.pages[on[x]].under_card && rest < 0 ? (int)x : rest;
        int64_t t = a;
        if (rest >= 0)
            len[(size_t)rest] += room - sum;
        else
            t += room - sum;
        for (size_t x = 0; x < on.size(); x++)
            len[x] += k.pages[on[x]].under_card ? cover : 0;
        for (size_t x = 0; x < on.size(); x++) {
            const MvPage& g = k.pages[on[x]];
            MvPageRec r;
            r.page = on[x];
            r.from = r.show = t;
            r.to = t + len[x];
            r.off = std::max(r.show, r.to - (g.out == MvPass::Cut && !g.slide ? 0 : g.out_ms));
            r.step = (int32_t)step[x];
            r.fixed = (int32_t)fix[x];
            r.least = g.min.fixed_ms + g.min.glyph_ms * glyphs(g) + g.min.hold_ms;
            size_t x0 = set->recs.size();
            groups(g, [&](uint8_t a0, uint8_t a1) {
                r.row = a0;
                r.rows = (uint8_t)(a1 - a0);
                set->recs.push_back(r);
            });
            const MvPageRec* was = r.from < pos ? shown(r) : nullptr;
            int64_t first = INT64_MAX;
            for (size_t q = x0; r.from < pos && !was && q < set->recs.size(); q++)
                first = std::min(first, mv_page_at(k, g, set->recs[q].row, lead_of(g, set->recs[q]), r.fixed));
            if (!was && g.late_ms > 0 && x + 1 == on.size() && r.from < pos && first < pos - r.show &&
                r.to - pos < g.late_ms) {
                r.to = std::min(r.to + lead, b);
                r.off = std::max(r.show, r.to - (g.out == MvPass::Cut && !g.slide ? 0 : g.out_ms));
                for (size_t q = x0; q < set->recs.size(); q++) {
                    set->recs[q].to = r.to;
                    set->recs[q].off = r.off;
                }
            }
            if (was) {
                for (size_t q = x0; q < set->recs.size(); q++) {
                    MvPageRec& w = set->recs[q];
                    w.show = was->show;
                    w.off = was->off;
                    w.step = was->step;
                    w.fixed = was->fixed;
                }
            } else if (r.from < pos && first < pos - r.show && r.to - pos < (g.late_ms ? g.late_ms : r.least)) {
                set->recs.resize(x0);
                set->open = g.under_card ? -1 : set->open;
            } else if (r.from < pos && first < pos - r.show) {
                int64_t full = 0, held = 0, fast = 0, length = 0, rate = 0, fixed = 0;
                sums(g, full, held, fast);
                fit(g, full, held, fast, r.to - pos, length, rate, fixed);
                for (size_t q = x0; q < set->recs.size(); q++) {
                    MvPageRec& w = set->recs[q];
                    w.show = pos;
                    w.off = std::max(w.show, w.off);
                    w.step = (int32_t)std::min<int64_t>(w.step, rate);
                    w.fixed = (int32_t)std::min<int64_t>(w.fixed, fixed);
                }
            }
            t = r.to;
        }
    }
    for (uint16_t e = 0; e < k.n_events; e++) {
        const MvEvent& ev = k.events[e];
        if (ev.at != MvMark::Page)
            continue;
        for (size_t x = 0; x < set->recs.size(); x++) {
            const MvPageRec& r = set->recs[x];
            if (r.row != 0 || (ev.layout != kMvNone && k.pages[r.page].rows[0].layout != ev.layout))
                continue;
            MvCue c;
            c.ev = e;
            const MvPage& g = k.pages[r.page];
            uint8_t lead = lead_of(g, r);
            int64_t reveal = r.show + mv_page_at(k, g, r.row, lead, r.fixed) +
                             std::max<int64_t>(0, glyphs(g) - 1) * r.step + ms(mv_layout(k, lead).move_ms);
            c.from = (ev.shown ? r.to : ev.reveal ? reveal : r.show) + ev.offset_ms;
            c.fade = c.to = ev.dur_ms > 0 ? c.from + ev.dur_ms : r.to;
            if (ev.shown)
                c.from = std::max(c.from, r.from);
            c.page = (int)x;
            if (c.to > c.from)
                set->cues.push_back(c);
        }
    }
    if (set->open >= 0 && set->open < earliest)
        set->open = earliest;
    return set;
}

bool Saver::mv_paging(int64_t pos) const
{
    if (!mv_pages_)
        return false;
    for (const MvPageRec& r : mv_pages_->recs)
        if (pos >= r.from && pos < r.to)
            return true;
    return false;
}

bool Saver::mv_page_set(int64_t now, int64_t pos)
{
    if (!mv_plan_ || !mv_words_ || mv_restyle_)
        return false;
    const MvLook* look = mv_plan_->look;
    if (!look->n_pages) {
        if (mv_pages_) {
            for (MvSlot& s : mv_page_)
                s = MvSlot{};
            mv_pages_.reset();
        }
        return false;
    }
    auto keyed = [&](std::string_view k) {
        size_t a = ar_.title.size(), b = ar_.artist.size();
        return k.size() == a + b + ar_.album.size() + 2 && k.substr(0, a) == ar_.title && k[a] == '\n' &&
               k.substr(a + 1, b) == ar_.artist && k[a + 1 + b] == '\n' && k.substr(a + b + 2) == ar_.album;
    };
    if (!mv_pages_ || mv_pages_->plan != mv_plan_ || !keyed(mv_pages_->key) || pos >= mv_pages_->due) {
        std::string key = ar_.title + "\n" + ar_.artist + "\n" + ar_.album;
        std::shared_ptr<const MvPages> was = std::move(mv_pages_);
        int64_t open = was && was->open >= 0 ? was->open : ms(tok::motion_mvOpen);
        mv_pages_ = mv_pages(mv_plan_, key, pos, std::min(open, pos));
        for (MvSlot& s : mv_page_) {
            if (s.page < 0 || s.leave >= 0)
                continue;
            const MvPageRec& o = s.pages->recs[(size_t)s.page];
            int keep = -1;
            for (size_t x = 0; was && was->key == key && was->look == look && x < mv_pages_->recs.size(); x++) {
                const MvPageRec& r = mv_pages_->recs[x];
                keep = r.page == o.page && r.row == o.row && r.from == o.from && r.to == o.to ? (int)x : keep;
            }
            if (keep >= 0) {
                s.page = keep;
                s.pages = mv_pages_;
                s.plan = mv_plan_;
            } else if (s.ready && pos >= o.from && pos < o.to) {
                s.cut_e = pos - o.show - s.lag;
                s.leave = now;
            } else {
                s = MvSlot{};
            }
        }
    }
    return true;
}

void Saver::mv_want_pages(int64_t now, int64_t pos)
{
    for (MvSlot& s : mv_page_) {
        if (s.page < 0)
            continue;
        const MvPageRec& r = s.pages->recs[(size_t)s.page];
        if (s.leave >= 0 ? now - s.leave >= r.to - r.off : pos >= r.to || pos < r.from - kLeadMs)
            s = MvSlot{};
    }
    if (!mv_page_set(now, pos))
        return;
    bool inl = !fonts_.worker();
    uint32_t fresh = 0;
    for (size_t x = 0; x < mv_pages_->recs.size(); x++) {
        const MvPageRec& r = mv_pages_->recs[x];
        if (pos < r.from - kLeadMs || pos >= r.to)
            continue;
        MvSlot* free = nullptr;
        bool held = false;
        for (MvSlot& s : mv_page_) {
            held = held || (s.pages == mv_pages_ && s.page == (int)x && s.leave < 0);
            free = free ? free : s.page < 0 ? &s : nullptr;
        }
        if (held || !free)
            continue;
        MvSlot& s = *free;
        s = MvSlot{};
        s.plan = mv_plan_;
        s.pages = mv_pages_;
        s.page = (int)x;
        s.ground = mv_gen_;
        if (!mv_lay_page(s, r)) {
            s = MvSlot{};
            continue;
        }
        const MvPage& kg = mv_pages_->look->pages[r.page];
        for (uint8_t k = 0; k < kg.n_keys; k++) {
            bool have = !kg.keys[k].turn;
            for (const MvSlot& v : s.turned)
                have = have || v.turn == kg.keys[k].turn;
            if (have)
                continue;
            MvSlot v;
            v.plan = mv_plan_;
            v.pages = mv_pages_;
            v.page = (int)x;
            v.ground = mv_gen_;
            v.turn = kg.keys[k].turn;
            v.base = (int8_t)(free - mv_page_);
            if (mv_lay_page(v, r))
                s.turned.push_back(std::move(v));
        }
        fresh |= 1u << (free - mv_page_);
    }
    for (int i = 0; fresh && i < kMvPages; i++) {
        if (!(fresh >> i & 1))
            continue;
        const MvPageRec& r = mv_pages_->recs[(size_t)mv_page_[i].page];
        int64_t reveal = 0, first = INT64_MAX, lag = -1;
        for (int k = 0; k < kMvPages; k++) {
            const MvSlot& o = mv_page_[k];
            if (o.page < 0 || o.pages != mv_pages_ || o.leave >= 0 || mv_pages_->recs[(size_t)o.page].page != r.page ||
                mv_pages_->recs[(size_t)o.page].from != r.from)
                continue;
            reveal = std::max(reveal, o.reveal);
            first = std::min(first, o.in0);
            lag = fresh >> k & 1 ? lag : o.lag;
        }
        int64_t room = r.off - r.show - reveal - mv_pages_->look->pages[r.page].min.hold_ms;
        bool late = pos - r.show > first && pos < r.show + reveal && room > 0;
        mv_page_[i].lag = lag >= 0 ? lag : late ? std::min(pos - r.show - first, room) : 0;
    }
    for (MvSlot& s : mv_page_) {
        const MvPageRec* r = s.page >= 0 && s.leave < 0 ? &s.pages->recs[(size_t)s.page] : nullptr;
        int64_t lift = r && s.pages->look->pages[r->page].under_card
                           ? mv_card_lift(*mv_plan_, mv_card_open(mv_plan_.get()), mv_walk_.landed)
                           : -1;
        if (lift >= 0 && pos < lift)
            s.lag = std::max<int64_t>(0, lift - r->show - s.in0);
    }
    for (MvSlot& s : mv_page_) {
        if (s.page < 0)
            continue;
        mv_hold(s, inl && pos >= s.pages->recs[(size_t)s.page].from);
        if (s.posted && !s.ready && s.job->done.load(std::memory_order_acquire)) {
            s.ready = true;
            full_ = true;
        }
        for (MvSlot& v : s.turned) {
            v.plan = s.plan;
            v.pages = s.pages;
            v.page = s.page;
            v.lag = s.lag;
            v.wait = s.wait;
            v.leave = s.leave;
            v.cut_e = s.cut_e;
            v.in_at = s.in_at;
            v.in_pos = s.in_pos;
            v.lift = s.lift;
            v.pick = s.pick;
            v.lower = s.lower;
            v.picked = s.picked;
            v.legible = s.legible;
            mv_hold(v, false);
            v.ready = v.ready || (v.posted && v.job->done.load(std::memory_order_acquire));
        }
    }
}

bool Saver::mv_lay_word(MvSlot& s, const MvCue& c)
{
    const MvPlan& p = *mv_plan_;
    const MvEvent& e = p.look->events[c.ev];
    if (c.line < 0 || (size_t)c.line >= p.lines.size() || !p.words)
        return false;
    const MvLayout& lay = mv_layout(*p.look, e.word);
    std::string_view t = stripped(p.words->line(p.lines[(size_t)c.line].main));
    t = t.substr(0, t.find(' '));
    TextStyle st{Weight::Light, mv_px(lay.size, kOne), 0, Case::Mixed, false, p.kana};
    bool cjk = false;
    for (const char *p0 = t.data(), *e0 = p0 + t.size(); p0 < e0 && !cjk;)
        cjk = cjk_cp(utf8_next(p0, e0));
    int64_t type = std::max<int64_t>(1, ms(lay.stagger_ms));
    int most = (int)std::max<int64_t>(1, (c.fade - c.from) / type);
    s.gen = ++mv_slot_gen_;
    auto glyphs = [&](const TextStyle& ts) {
        std::vector<MvGlyph> out;
        int pitch = fx_round(fx_mul(lay.pitch, fx_int(ts.px))), k = 0;
        if (cjk) {
            GlyphRun run = fonts_.run(ts, t, Dir::Auto);
            for (const GlyphRun::G& q : run.g) {
                Rect b;
                if (k >= most || !fonts_.glyph_box(q.face, ts.px, (int)q.gid, b) || b.empty())
                    continue;
                int ox = -(b.x0 + b.x1) / 2, oy = fonts_.ascent(ts.px) + k++ * pitch;
                MvGlyph g;
                g.face = q.face;
                g.gid = q.gid;
                g.byte = q.byte;
                g.px = ts.px;
                g.ox = ox;
                g.oy = oy;
                g.box = {ox + b.x0, oy + b.y0, ox + b.x1, oy + b.y1};
                out.push_back(g);
            }
            return out;
        }
        VerticalLine v = fonts_.vertical(ts, t, kMvFitH * 64, pitch * 64);
        for (const VerticalLine::G& q : v.g)
            if (!q.box.empty()) {
                MvGlyph g;
                g.face = q.face;
                g.angle = (int16_t)q.angle;
                g.gid = q.gid;
                g.byte = q.byte;
                g.px = ts.px;
                g.ox = (q.x64 + 32) >> 6;
                g.oy = (q.y64 + 32) >> 6;
                g.box = q.box;
                out.push_back(g);
            }
        if (!out.empty()) {
            Rect u = out[0].box;
            for (const MvGlyph& g : out)
                u = u.unite(g.box);
            int dx = -(u.x0 + u.x1) / 2, dy = -u.y0;
            for (MvGlyph& g : out) {
                g.ox += dx;
                g.oy += dy;
                g.box = {g.box.x0 + dx, g.box.y0 + dy, g.box.x1 + dx, g.box.y1 + dy};
            }
        }
        return out;
    };
    s.g = glyphs(st);
    TextStyle up = st;
    up.px = mv_px(lay.size, kMvF);
    if (up.px > st.px) {
        std::vector<MvGlyph> big = glyphs(up);
        Rect u;
        for (const MvGlyph& g : big)
            u = u.empty() ? g.box : u.unite(g.box);
        int low = fx_round(fx_mul(lay.part[0].ay, fx_int(kMvFitH))) + u.y1 - u.y0;
        if (big.size() >= s.g.size() && low <= mv_fit(kPortraitH - px(tok::saverBottomMargin))) {
            s.g = std::move(big);
            st = up;
        }
    }
    int64_t step = cjk ? type
                       : std::min<int64_t>(type, std::max<int64_t>(1, (c.fade - c.from - ms(lay.in_ms)) /
                                                                          (int64_t)std::max<size_t>(1, s.g.size())));
    for (size_t q = 0; q < s.g.size(); q++)
        s.g[q].at = ms(lay.in_ms) + (int64_t)q * step;
    if (s.g.empty())
        return false;
    auto j = std::make_shared<MvAtlas>();
    j->g = s.g;
    j->ink = s.g[0].box;
    for (const MvGlyph& g : s.g)
        j->ink = j->ink.unite(g.box);
    j->cells = false;
    s.x = fx_round(fx_mul(lay.part[0].ax, fx_int(kPortraitW)));
    s.y = fx_round(fx_mul(lay.part[0].ay, fx_int(kPortraitH))) - j->ink.y0;
    s.ink = {j->ink.x0 + s.x, j->ink.y0 + s.y, j->ink.x1 + s.x, j->ink.y1 + s.y};
    s.px = st.px;
    s.picked = true;
    s.pick.ink = lay.rgb;
    j->pad = (int)std::ceil(mv_cap(std_to_px(fx_mul(tok::mvHaloFade, kMvF))) / 65536.0) + 2;
    j->cut = 0;
    s.job = std::move(j);
    return true;
}

bool Saver::mv_lay_card(MvSlot& s)
{
    s.gen = ++mv_slot_gen_;
    if (const MvLook& look = mv_look(mv_style_); look.n_frame) {
        MvPageSpan in = mv_card_phase_ ? MvPageSpan::Outro : MvPageSpan::Intro;
        std::vector<MvTitleRow> rows;
        for (uint8_t r = 0; r < look.n_frame; r++)
            if (look.frame[r].span == MvPageSpan::Both || look.frame[r].span == in)
                rows.push_back(look.frame[r]);
        int pad = (int)std::ceil(mv_cap(std_to_px(fx_mul(tok::mvHaloFade, kMvF))) / 65536.0) + 2;
        if (!mv_lay_rows(s, look, rows.data(), (uint8_t)rows.size(), pad))
            return false;
        s.job->cells = false;
        s.job->pad = pad;
        return true;
    }
    if (const MvLook& look = mv_look(mv_style_); look.header != kMvNone)
        return mv_lay_header(s, mv_layout(look, look.header));
    if (mv_look(mv_style_).credits != kMvNone)
        return mv_card_phase_ == 0 && mv_lay_credits(s);
    int m = px(tok::saverBottomMargin), wide = mv_fit(kPortraitW - 2 * m);
    const fx cg = mv_look(mv_style_).badge ? kOne : kMvF;
    int step = std::max(1, mv_dim(fx_mul(tok::mvStep, cg)));
    TextStyle title{Weight::Light, mv_px(tok::mvCard, kOne), mv_track64(tok::mvCardTracking), Case::Mixed, false};
    TextStyle names{Weight::Light, mv_floor(cg), 0, Case::Upper, false};
    names.track64 = fx_round(fx_mul(tok::mvCardNameTracking, fx_int(names.px * 64)));
    auto inside = [&](const TextStyle& t) { return wide - 2 * fx_round(fx_mul(tok::mvPillPadX, fx_int(t.px))); };
    GlyphRun head, who;
    if (!ar_.title.empty()) {
        auto lay_title = [&](fx g, TextStyle& t, GlyphRun& run) {
            t.px = mv_px(tok::mvCard, g);
            for (fx tr = tok::mvCardTracking;; tr -= std::min(tr, kOne)) {
                t.track64 = mv_track64(tr);
                run = fonts_.run(t, ar_.title, Dir::Auto);
                if (run.width64 <= (int64_t)inside(t) * 64 || tr == 0)
                    break;
            }
            for (fx z = tok::mvCard;
                 run.width64 > (int64_t)inside(t) * 64 && to_px(fx_mul(z, g)) > fx_mul(tok::minTextPx, g);) {
                z -= tok::mvStep;
                t.px = mv_px(z, g);
                run = fonts_.run(t, ar_.title, Dir::Auto);
            }
            uint32_t kept = (uint32_t)ar_.title.size();
            if (run.width64 > (int64_t)inside(t) * 64)
                run = mv_dots(t, ar_.title, inside(t), {}, &kept, base_dir(ar_.title));
            return kept;
        };
        uint32_t shown = lay_title(kOne, title, head);
        if (TextStyle big = title; cg != kOne) {
            GlyphRun up;
            if (uint32_t more = lay_title(cg, big, up); big.px >= title.px && more >= shown) {
                title = big;
                head = std::move(up);
                shown = more;
            }
        }
        s.cut = shown < ar_.title.size();
        s.px = title.px;
        s.track = title.track64;
    }
    if (!ar_.artist.empty()) {
        who = fonts_.run(names, ar_.artist, Dir::Auto);
        while (who.width64 > (int64_t)wide * 64 && names.px > mv_floor(kOne)) {
            names.px = std::max(mv_floor(kOne), names.px - step);
            names.track64 = fx_round(fx_mul(tok::mvCardNameTracking, fx_int(names.px * 64)));
            who = fonts_.run(names, ar_.artist, Dir::Auto);
        }
    }
    int padx = fx_round(fx_mul(tok::mvPillPadX, fx_int(title.px)));
    int pady = fx_round(fx_mul(tok::mvPillPadY, fx_int(title.px)));
    int top = -fonts_.ascent(title.px), low = fonts_.descent(title.px);
    bool seen[4] = {};
    for (const char *c = ar_.title.data(), *e = c + ar_.title.size(); c < e;)
        seen[mv_script(utf8_next(c, e))] = true;
    for (int k = 1, any = 0; k < 4; k++)
        if (seen[k]) {
            int a = 0, b = 0;
            mv_glyph_reach(title.weight, title.serif, k, title.px, a, b);
            top = any ? std::min(top, a) : a;
            low = any ? std::max(low, b) : b;
            any = 1;
        }
    int tall = low - top + 2 * pady;
    int gap = std::max(1, fx_floor(fx_mul(tok::mvCardGap, fx_int(tall))));
    int base[2] = {pady - top, tall + gap + fonts_.ascent(names.px)}, half = 0;
    for (int r = 0; r < 2; r++) {
        const std::string& t = r ? ar_.artist : ar_.title;
        const TextStyle& st = r ? names : title;
        if (t.empty())
            continue;
        GlyphRun run = r ? who : head;
        if (r && run.width64 > (int64_t)wide * 64)
            run = mv_dots(st, t, wide, {}, nullptr, base_dir(t));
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
    if (!ar_.title.empty()) {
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
    j->pad = (int)std::ceil(mv_cap(std_to_px(fx_mul(tok::mvHaloFade, kMvF))) / 65536.0) + 2;
    j->cut = ar_.title.empty() || ar_.artist.empty() ? 0 : tall + gap / 2 - j->ink.y0 + j->pad;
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
    size_t tn = ar_.title.size();
    bool same = mv_card_key_.size() == tn + 1 + ar_.artist.size() && !mv_card_key_.compare(0, tn, ar_.title) &&
                mv_card_key_[tn] == '\n' && !mv_card_key_.compare(tn + 1, std::string::npos, ar_.artist) &&
                mv_card_style_ == mv_style_ && mv_card_phase_ == mv_card_phase(pos) &&
                (mv_album(mv_look(mv_style_)) ? mv_card_album_ == ar_.album : mv_card_album_.empty());
    const MvLook& lk = mv_look(mv_style_);
    if (lk.lamp < lk.n_sprites && mv_lab_ && mv_lab_->done.load(std::memory_order_acquire) && mv_lab_ != mv_lamp_lab_) {
        int lz = px(lk.sprites[lk.lamp].size);
        mv_lamp_dark_ = mv_pick({{(kPortraitW - lz) / 2, 0, (kPortraitW + lz) / 2, lz}}, -1, {mv_shown_}).dark;
        mv_lamp_lab_ = mv_lab_;
        full_ = true;
    }
    if (mv_lab_ && mv_lab_->done.load(std::memory_order_acquire) && mv_lab_ != mv_rim_lab_) {
        mv_art_read(*mv_lab_);
        mv_rim_lab_ = mv_lab_;
        if (mv_tone_look_ && mv_read_.ok)
            mv_art_tones(*mv_tone_look_);
    }
    if (lk.n_tones && mv_tone_look_ != &lk && mv_read_.ok)
        mv_art_tones(lk);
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
        mv_card_key_ = ar_.title + "\n" + ar_.artist;
        mv_card_album_ = mv_album(mv_look(mv_style_)) ? ar_.album : std::string();
        mv_card_style_ = mv_style_;
        mv_card_phase_ = mv_card_phase(pos);
        mv_card_ = MvSlot{};
        if (std::any_of(lk.events, lk.events + lk.n_events, [](const MvEvent& e) { return e.kind == MvEvKind::Card; }))
            mv_lay_card(mv_card_);
        else
            mv_card_old_ = MvSlot{};
    }
    mv_card_gen_ = mv_gen_;
    bool inl = !fonts_.worker();
    mv_hold(mv_card_, inl && mv_card_a(pos) > 0);
    auto ready = [&](MvSlot& s) {
        if (s.posted && !s.ready && s.job->done.load(std::memory_order_acquire)) {
            s.ready = true;
            full_ = full_ || &s != &mv_ahead_;
        }
    };
    for (MvSlot& s : mv_slot_)
        ready(s);
    ready(mv_card_);
    ready(mv_ahead_);
    if (mv_card_.ready && mv_card_ready_at_ < 0)
        mv_card_ready_at_ = now;
    if (mv_card_.job && !mv_card_.ready && mv_card_at_ < 0 && mv_card_a(pos) > 0)
        mv_card_at_ = now;
    bool due = (mv_job_ && (!mv_plan_ || mv_restyle_)) || (mv_card_.job && !mv_card_.ready && mv_card_a(pos) > 0);
    auto late = [&](const MvSlot& o) {
        return o.job && !o.ready && o.plan && o.phrase >= 0 &&
               o.plan->lines[(size_t)o.phrase].show + o.lag - pos < kLeadMs;
    };
    for (const MvSlot& o : mv_slot_)
        due = due || late(o);
    due = due || late(mv_ahead_);
    if (due)
        fonts_.boost();
    if (mv_card_at_ >= 0 && mv_card_ready_at_ >= 0 &&
        now >= std::max(mv_card_at_, mv_card_ready_at_) + mv_card_ms()) {
        mv_card_old_ = MvSlot{};
        mv_card_at_ = -1;
        full_ = true;
    }
    if (mv_fx_ && !mv_fx_seen_ && mv_fx_->done.load(std::memory_order_acquire)) {
        mv_fx_seen_ = true;
        full_ = true;
    }
    mv_want_pages(now, pos);
    if (!mv_plan_ || !mv_words_ || mv_restyle_)
        return;
    const MvPlan& p = *mv_plan_;
    size_t word = SIZE_MAX;
    for (uint16_t e = 0; e < p.look->n_events; e++) {
        const MvEvent& ev = p.look->events[e];
        for (uint32_t x = p.live_at(e, pos);
             ev.word != kMvNone && ev.kind == MvEvKind::Fill && x < p.cue_at(e + 1) &&
             pos >= p.cues[p.ev_cue[x]].from - kLeadMs;
             x++)
            if (pos < p.cues[p.ev_cue[x]].to) {
                word = std::min<size_t>(word, p.ev_cue[x]);
                break;
            }
    }
    if (word != SIZE_MAX) {
        if (mv_word_cue_ != (int)word) {
            mv_word_ = MvSlot{};
            mv_word_cue_ = (int)word;
            mv_lay_word(mv_word_, p.cues[word]);
        }
        mv_hold(mv_word_, inl);
        ready(mv_word_);
    }
    int i = mv_line_at(p, pos), n = (int)p.lines.size(), slots = std::min<int>(p.look->slots, kMvSlots);
    int64_t hand = ms(tok::motion_mvOverlap);
    bool face = !p.kana || fonts_.serif_ready();
    bool takes_due = std::any_of(std::begin(mv_takes_), std::end(mv_takes_),
                                 [&](const MvTakes& e) { return mv_takes_due(e); });
    for (MvSlot& s : mv_slot_)
        if (s.plan && s.phrase >= 0 && s.leave < 0 && (s.plan != mv_plan_ || s.phrase < i - 1))
            mv_hold(s, inl);
    int top = i + 1;
    while (top + 1 < n &&
           (p.lines[(size_t)top + 1].piece || p.lines[(size_t)top + 1].show <= p.lines[(size_t)(i + 1)].show))
        top++;
    if (mv_ahead_.phrase >= 0 && (mv_ahead_.plan != mv_plan_ || mv_ahead_.phrase < i - 1 || mv_ahead_.phrase > top))
        mv_ahead_ = MvSlot{};
    auto early = [&](int k) {
        for (int x = mv_tail(p.lines, k) + 1; x < n && x <= p.lines[(size_t)k].part_last; x++)
            if (!p.lines[(size_t)x].blank)
                return p.lines[(size_t)x].show < p.lines[(size_t)k].show;
        return false;
    };
    bool laid = false;
    auto said = [](const MvSlot& o) {
        if (o.plan && o.phrase >= 0 && o.ops_peak > 0)
            log_info("funeos: mv: phrase %d line %d ops peak %d room %d\n", o.phrase,
                     o.plan->lines[(size_t)o.phrase].main, o.ops_peak, o.ops_room);
    };
    for (int k = std::max(0, i - 1); k <= top && k < n; k++) {
        const MvLine& l = p.lines[(size_t)k];
        if (l.blank || (l.piece && k > i + 1 && !early(k)) || (mv_push_from_ >= 0 && l.show <= mv_push_from_) ||
            (mv_seek_ >= 0 && l.ms < mv_seek_ - hand))
            continue;
        MvSlot* s = const_cast<MvSlot*>(mv_find(k));
        if (!s) {
            int64_t lag = mv_seek_ >= 0 && l.ms <= mv_seek_ ? mv_seek_ - l.ms : 0;
            bool gone = pos >= mv_off_in(mv_plan_, k, lag) + mv_out_in(mv_plan_, k, lag);
            if (gone && mv_ahead_.phrase == k)
                mv_ahead_ = MvSlot{};
            if (!face || ((mv_await_ || takes_due) && l.show - pos >= hand) || gone)
                continue;
            auto free = [&](const MvSlot& o) {
                return o.phrase < 0 ||
                       (o.plan == mv_plan_ && o.leave < 0 && o.phrase < k &&
                        pos >= mv_off_in(mv_plan_, o.phrase, o.lag) + mv_out_in(mv_plan_, o.phrase, o.lag));
            };
            s = free(mv_slot_[k % slots]) ? &mv_slot_[k % slots] : nullptr;
            for (int x = 0; x < slots && !s; x++)
                s = free(mv_slot_[x]) ? &mv_slot_[x] : nullptr;
            bool ahead = mv_ahead_.phrase == k;
            if (s && ahead) {
                said(*s);
                *s = std::move(mv_ahead_);
                mv_ahead_ = MvSlot{};
                mv_end_covered(*s, pos, UINT32_MAX);
            } else if (!ahead) {
                if (laid || (!s && mv_ahead_.phrase >= 0))
                    continue;
                s = s ? s : &mv_ahead_;
                laid = true;
                said(*s);
                *s = MvSlot{};
                if (!mv_lay(*s, k, lag))
                    continue;
                s->lag = lag;
                if (s != &mv_ahead_)
                    mv_end_covered(*s, pos, UINT32_MAX);
            } else {
                s = &mv_ahead_;
            }
        }
        mv_hold(*s, inl && (k <= i || l.show <= pos) && s != &mv_ahead_);
    }
    for (MvSlot& s : mv_slot_) {
        if (!s.job || !s.plan || s.phrase < 0 || s.leave >= 0)
            continue;
        int64_t at = s.plan->lines[(size_t)s.phrase].show + s.lag, stop = mv_off_in(s.plan, s.phrase, s.lag);
        bool done = s.job->done.load(std::memory_order_acquire);
        if (!done && pos >= at + s.wait) {
            if (at + s.wait < stop && pos >= stop) {
                mv_lost_++;
                mv_late_ms_ = std::max(mv_late_ms_, pos - at);
            }
            s.wait = pos - at;
            if (s.cover_off >= 0) {
                s.cover_off = -1;
                for (const MvSlot& q : mv_slot_)
                    if (q.gen == s.cover_by)
                        mv_end_covered(q, pos, 1u << (&s - mv_slot_));
            }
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
    for (size_t k = 0; k < j.g.size(); k++) {
        int px0 = 0, py0 = 0;
        for (const MvPack& q : j.packs)
            if ((size_t)(j.g[k].run / 2) >= q.r0 && (size_t)(j.g[k].run / 2) < q.r1) {
                px0 = q.dx;
                py0 = q.dy;
            }
        mv_put(a, lw, lh, j.r[k], j.g[k].ox + j.r[k].xoff + ox + px0, j.g[k].oy + j.r[k].yoff + oy + py0);
    }
    for (size_t k = 0; k < j.blocks.size(); k++) {
        const Rect& q = j.blocks[k];
        const std::vector<uint8_t>* fa = k < j.fades.size() ? &j.fades[k] : nullptr;
        for (int y = std::max(0, q.y0 + oy); y < std::min(lh, q.y1 + oy); y++)
            for (int x = std::max(0, q.x0 + ox); x < std::min(lw, q.x1 + ox); x++) {
                size_t u = (size_t)(x - ox - q.x0);
                a[(size_t)y * lw + x] = fa && u < fa->size() ? (*fa)[u] : 255;
            }
    }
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
            Rect ub = u < j.rbox.size() && !j.rbox[u].empty() ? j.ubox[u].unite(j.rbox[u]) : j.ubox[u];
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
    std::vector<Cell> chunks;
    j.curve_at.clear();
    j.curve_box.clear();
    if (j.path.size() >= 4) {
        std::vector<double> px, py, len{0};
        size_t np = j.path.size() / 2;
        auto at = [&](long k, int c) { return j.path[2 * (size_t)std::clamp<long>(k, 0, (long)np - 1) + (size_t)c]; };
        for (size_t k = 0; k + 1 < np; k++)
            for (int q = 0; q < 8; q++) {
                double u = q / 8.0, u2 = u * u, u3 = u2 * u;
                double w[4] = {-u3 + 2 * u2 - u, 3 * u3 - 5 * u2 + 2, -3 * u3 + 4 * u2 + u, u3 - u2};
                double xx = 0, yy = 0;
                for (int m = 0; m < 4; m++) {
                    xx += w[m] * at((long)k - 1 + m, 0) / 2;
                    yy += w[m] * at((long)k - 1 + m, 1) / 2;
                }
                px.push_back(xx);
                py.push_back(yy);
            }
        px.push_back(at((long)np - 1, 0));
        py.push_back(at((long)np - 1, 1));
        for (size_t k = 1; k < px.size(); k++)
            len.push_back(len.back() + std::hypot(px[k] - px[k - 1], py[k] - py[k - 1]));
        const int parts = 8;
        double hw = j.path_w / 2, total = len.back(), period = j.path_dash + j.path_gap;
        for (int c = 0; c < parts; c++) {
            double a0 = total * c / parts, a1 = total * (c + 1) / parts;
            double x0 = 1e9, y0 = 1e9, x1 = -1e9, y1 = -1e9;
            for (size_t k = 1; k < px.size(); k++)
                if (double m = (len[k] + len[k - 1]) / 2; m >= a0 && m <= a1) {
                    x0 = std::min({x0, px[k - 1], px[k]});
                    y0 = std::min({y0, py[k - 1], py[k]});
                    x1 = std::max({x1, px[k - 1], px[k]});
                    y1 = std::max({y1, py[k - 1], py[k]});
                }
            Rect box{(int)std::floor(x0 - hw) - 1, (int)std::floor(y0 - hw) - 1, (int)std::ceil(x1 + hw) + 1,
                     (int)std::ceil(y1 + hw) + 1};
            Cell cell;
            cell.w = std::max(1, box.x1 - box.x0);
            cell.h = std::max(1, box.y1 - box.y0);
            cell.px.assign((size_t)cell.w * cell.h, 0);
            for (size_t k = 1; k < px.size(); k++) {
                double m = (len[k] + len[k - 1]) / 2;
                if (m < a0 || m > a1 || std::fmod(m, period) >= j.path_dash)
                    continue;
                double ax = px[k - 1] - box.x0, ay = py[k - 1] - box.y0, dx = px[k] - px[k - 1], dy = py[k] - py[k - 1];
                int gx0 = std::max(0, (int)(std::min(ax, ax + dx) - hw) - 1),
                    gx1 = std::min(cell.w, (int)(std::max(ax, ax + dx) + hw) + 2);
                int gy0 = std::max(0, (int)(std::min(ay, ay + dy) - hw) - 1),
                    gy1 = std::min(cell.h, (int)(std::max(ay, ay + dy) + hw) + 2);
                for (int yy = gy0; yy < gy1; yy++)
                    for (int xx = gx0; xx < gx1; xx++) {
                        double sx = xx + 0.5 - ax, sy = yy + 0.5 - ay;
                        double u = std::clamp((sx * dx + sy * dy) / std::max(1e-9, dx * dx + dy * dy), 0.0, 1.0);
                        double d = std::hypot(sx - u * dx, sy - u * dy);
                        int v = (int)std::lround(std::clamp(hw + 0.5 - d, 0.0, 1.0) * 255);
                        uint8_t& o = cell.px[(size_t)yy * cell.w + xx];
                        o = (uint8_t)std::max<int>(o, v);
                    }
            }
            chunks.push_back(std::move(cell));
            j.curve_box.push_back(box);
        }
    }
    int dm = j.ring + 2 + j.stroke / 2, dw = j.deco.empty() ? 0 : j.deco.x1 - j.deco.x0 + 2 * dm,
        dh = j.deco.empty() ? 0 : j.deco.y1 - j.deco.y0 + 2 * dm;
    j.deco_at = dw ? Rect{0, y + row, dw, y + row + dh} : Rect{};
    int cy0 = y + row + dh, cx = 0, ch = 0;
    for (const Cell& c : chunks) {
        j.curve_at.push_back({cx, cy0, cx + c.w, cy0 + c.h});
        cx += c.w;
        ch = std::max(ch, c.h);
    }
    j.lw = lw;
    j.lh = lh;
    j.w = std::max({wide, dw, cx});
    j.h = cy0 + ch;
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
    if (dw && j.star) {
        std::vector<uint8_t> t((size_t)dw * dh);
        double r = (j.deco.x1 - j.deco.x0) / 2.0, c = dm + r, px0 = c + r, py0 = c;
        for (int k = 1; k <= 256; k++) {
            double th = 2 * M_PI * k / 256, px1 = c + r * std::pow(std::cos(th), 3);
            double py1 = c - r * std::pow(std::sin(th), 3);
            int y0 = std::max(0, (int)std::min(py0, py1) - 1), y1 = std::min(dh, (int)std::max(py0, py1) + 2);
            int x0 = std::max(0, (int)std::min(px0, px1) - 1), x1 = std::min(dw, (int)std::max(px0, px1) + 2);
            for (int yy = y0; yy < y1; yy++)
                for (int xx = x0; xx < x1; xx++) {
                    double dx = px1 - px0, dy = py1 - py0, sx = xx + 0.5 - px0, sy = yy + 0.5 - py0;
                    double u = std::clamp((sx * dx + sy * dy) / std::max(1e-9, dx * dx + dy * dy), 0.0, 1.0);
                    int v = (int)std::lround(std::clamp(1 - std::hypot(sx - u * dx, sy - u * dy), 0.0, 1.0) * 255);
                    uint8_t& o = t[(size_t)yy * dw + xx];
                    o = (uint8_t)std::max<int>(o, v);
                }
            px0 = px1;
            py0 = py1;
        }
        copy(j.deco_at.x0, j.deco_at.y0, t, dw, dh);
    } else if (dw && j.grid > 0) {
        std::vector<uint8_t> t((size_t)dw * dh);
        int c = j.grid, period = c + j.grid_band, dots = j.grid_dot + j.grid_skip;
        int gx = j.grid_ox - j.deco.x0 + dm, gy = j.grid_oy - j.deco.y0 + dm;
        double cx = (j.grid_core.x0 + j.grid_core.x1) / 2.0 - j.deco.x0 + dm,
               cy = (j.grid_core.y0 + j.grid_core.y1) / 2.0 - j.deco.y0 + dm;
        double rx = std::max({1.0, cx - dm, dw - dm - cx}), ry = std::max({1.0, cy - dm, dh - dm - cy});
        auto wrap = [](int v, int m) { return (v % m + m) % m; };
        for (int yy = dm; yy < dh - dm; yy++)
            for (int xx = dm; xx < dw - dm; xx++) {
                int u = j.grid_cols ? xx - gx : yy - gy, v = j.grid_cols ? yy - gy : xx - gx, at = wrap(u, period);
                bool edge = (at == 0 || at == c) && wrap(v, dots) < j.grid_dot;
                bool wall = at < c && wrap(v, c) == 0 && wrap(u, dots) < j.grid_dot;
                double dx = (xx + 0.5 - cx) / rx, dy = (yy + 0.5 - cy) / ry, fall = 1.6 * (1 - dx * dx - dy * dy);
                if ((edge || wall) && fall > 0)
                    t[(size_t)yy * dw + xx] = (uint8_t)std::lround(std::min(1.0, fall) * j.grid_peak * 255 / 256);
            }
        copy(j.deco_at.x0, j.deco_at.y0, t, dw, dh);
    } else if (dw) {
        double rad = std::min(j.deco.x1 - j.deco.x0, j.deco.y1 - j.deco.y0) / 2.0;
        rad = j.corner ? std::min<double>(rad, j.corner) : rad;
        double r2 = rad + j.ring, half = M_PI * r2;
        double qa = dm + rad, qb = dw - dm - rad, run = std::max(0.0, qb - qa);
        double ra = dm + rad, rb = std::max(ra, dh - dm - rad), rise = rb - ra;
        std::vector<uint8_t> t((size_t)dw * dh);
        for (int yy = 0; yy < dh; yy++)
            for (int xx = 0; xx < dw; xx++) {
                double sx = xx + 0.5, sy = yy + 0.5, qx = std::clamp(sx, qa, std::max(qa, qb)),
                       qy = std::clamp(sy, ra, rb), d = std::hypot(sx - qx, sy - qy);
                double p = sx < qa              ? 2 * run + half + rise + std::atan2(qx - sx, sy - qy) * r2 + rb - qy
                           : sx > qb            ? run + std::atan2(sx - qx, qy - sy) * r2 + qy - ra
                           : sy < (ra + rb) / 2 ? sx - qa
                                                 : run + half + rise + qb - sx;
                double fill = j.hollow ? 0 : std::clamp(rad + 0.5 - d, 0.0, 1.0);
                double edge = j.ring > 0 && std::fmod(p, j.dash + j.gap) < j.dash
                                  ? std::clamp(j.stroke / 2.0 + 0.5 - std::abs(d - r2), 0.0, 1.0)
                                  : 0;
                t[(size_t)yy * dw + xx] = (uint8_t)std::lround(std::max(fill, edge) * 255);
            }
        copy(j.deco_at.x0, j.deco_at.y0, t, dw, dh);
    }
    for (size_t c = 0; c < chunks.size(); c++)
        copy(j.curve_at[c].x0, j.curve_at[c].y0, chunks[c].px, chunks[c].w, chunks[c].h);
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

Xform Saver::mv_frame(const MvPose& ps, Frame* f, int side)
{
    double s = ps.scale / 65536.0, sx = ps.sx / 65536.0, sy = ps.sy / 65536.0, ax = ps.ax / 65536.0,
           ay = ps.ay / 65536.0, k = (double)mv_h() / side;
    if (ps.roll != 0 && f) {
        double r = -ps.roll / 65536.0 * M_PI / 180, c = std::cos(r) * s, n = std::sin(r) * s;
        const double m[9] = {c * k, -n * k, ax - c * sx + n * sy, n * k, c * k, ay - n * sx - c * sy, 0, 0, 1};
        return Xform::homography(f->homography(m));
    }
    Xform xf = Xform::at((fx)std::lround((ax - s * sx) * kOne), (fx)std::lround((ay - s * sy) * kOne));
    xf.scale = (fx)std::lround(ps.scale * k);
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

Saver::MvWalk Saver::mv_walk(const std::vector<uint32_t>& map, fx cg)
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
            if (!apart)
                continue;
            bool wide = false;
            for (int dy = -1; !wide && dy <= 1; dy++)
                for (int dx = -1; !wide && dx <= 1; dx++) {
                    int u = k % m + dx, v = k / m + dy;
                    wide = (dx || dy) && u >= 0 && v >= 0 && u < m && v < m && sc[(size_t)(v * m + u)] > 0 &&
                           sc[(size_t)(v * m + u)] >= 1.5 * median;
                }
            w.subjects.push_back({(k % m * 2 + 1) * g / (2 * m), (k / m * 2 + 1) * g / (2 * m)});
            w.reach.push_back((wide ? 4.0 : 2.0) * g / kMvGrid);
        }
    }
    w.found = (int)w.subjects.size();
    if (w.subjects.size() == 1)
        w.subjects.push_back({w.subjects[0].first * 2 < g ? g * 5 / 6 : g / 6, g / 2});
    if (w.subjects.size() < 2) {
        w.subjects = {{g / 6, g / 2}, {g * 5 / 6, g / 2}};
        w.reach.clear();
    }
    w.reach.resize(w.subjects.size(), 2.0 * g / kMvGrid);
    w.thirds = {{g / 3, g / 3}, {g * 2 / 3, g * 2 / 3}, {g * 2 / 3, g / 3},
                {g / 3, g * 2 / 3}, {g / 2, g / 3}, {g / 2, g * 2 / 3}};
    const double sw = kPortraitW, sh = kPortraitH, rest = tok::mvZoom / 65536.0, least = std::max(sw, sh) / g,
                 lo = sw / (2 * least);
    double top = 0, high = 0;
    mv_badge_band(top, high, cg, kPortraitH, px(tok::saverBottomMargin));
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
    if (id == kMvMask) {
        const MvSprites* j =
            mv_sprites_ && mv_sprites_->done.load(std::memory_order_acquire) ? mv_sprites_.get() : nullptr;
        if (!j || j->cov.empty() || j->cov.size() != (size_t)j->w * j->h)
            return false;
        r.s = Surface{nullptr, j->w, j->w, j->h};
        r.mask = j->cov.data();
        r.runs = &j->runs;
        r.key = tok::key_layer;
        r.fmt = LayerFmt::Cover;
        r.gen = j->gen;
        return true;
    }
    if (id == kMvSpot) {
        const MvSprites* j =
            mv_sprites_ && mv_sprites_->done.load(std::memory_order_acquire) ? mv_sprites_.get() : nullptr;
        if (!j || j->spot.empty() || j->spot.size() != (size_t)j->sw * j->sw)
            return false;
        r.s = Surface{nullptr, j->sw, j->sw, j->sw};
        r.mask = j->spot.data();
        r.runs = &j->spot_runs;
        r.dither = true;
        r.key = tok::key_layer;
        r.fmt = LayerFmt::Cover;
        r.gen = j->gen;
        return true;
    }
    if (id == kMvBlur || id == kMvBlur + 1 || id == kMvGreyBlur || id == kMvGreyBlur + 1) {
        const MvBlur* j = mv_blur_ && mv_blur_->done.load(std::memory_order_acquire) ? mv_blur_.get() : nullptr;
        const std::vector<Pix>* v = !j ? nullptr : id >= kMvGreyBlur ? &j->glv[id - kMvGreyBlur] : &j->lv[id - kMvBlur];
        if (!v || v->empty() || v->size() != (size_t)j->w * j->h)
            return false;
        r.s = Surface{const_cast<Pix*>(v->data()), j->stride, j->w, j->h};
        r.key = tok::key_layer;
        r.keyed = LiveF::pack(palette(dark_scheme()).bg) == LiveF::pack(tok::key_layer);
        r.fmt = LayerFmt::Opaque;
        r.gen = j->gen;
        r.second = r.blurred = true;
        return true;
    }
    if (id == kMvGrey) {
        const MvBlur* j = mv_blur_ && mv_blur_->done.load(std::memory_order_acquire) ? mv_blur_.get() : nullptr;
        if (!j || j->grey.empty() || j->grey.size() != (size_t)j->gw * j->gh)
            return false;
        Pix* px = const_cast<Pix*>(j->grey.data());
        r.s = Surface{px, j->gw, j->gw, j->gh};
        r.key = tok::key_layer;
        r.keyed = LiveF::pack(palette(dark_scheme()).bg) == LiveF::pack(tok::key_layer);
        r.fmt = LayerFmt::Opaque;
        r.gen = j->gen;
        r.second = true;
        return true;
    }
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
    if ((id >= kMvLine && id < kMvLine + kMvSlots) || (id >= kMvPage && id < kMvPage + kMvPages) || id == kMvCard ||
        id == kMvCardOld || id == kMvWord) {
        const MvSlot& b = id >= kMvPage && id < kMvPage + kMvPages ? mv_page_[id - kMvPage] : mv_word_;
        const MvSlot& s = id >= kMvPage && id < kMvPage + kMvPages
                              ? (b.live >= 0 && (size_t)b.live < b.turned.size() ? b.turned[(size_t)b.live] : b)
                          : id == kMvWord                         ? mv_word_
                          : id == kMvCard                         ? mv_card_
                          : id == kMvCardOld                      ? mv_card_old_
                                                                  : mv_slot_[id - kMvLine];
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
    int tail;
    fx z = kOne;
    int zx = 0, zy = 0;
    const Rect* cut = nullptr;
    int cuts = 0;
    uint32_t ink = 0, on = 0, shade = 0;
    bool split = false, smooth = false;
    fx dx = 0, dy = 0;

    int room() const { return std::min<int>(end - op, Frame::kOps - f.n - tail); }
    void add(Rect src, int x, int y, fx scale, uint32_t rgb, int a)
    {
        if (!cuts || (rgb != ink && rgb != shade) || a <= 0 || src.empty() || scale <= 0) {
            put(src, x, y, scale, rgb, a);
            return;
        }
        double s = scale / 65536.0;
        auto at = [s](int edge, int o) { return (int)std::ceil((edge - o) / s - 0.5); };
        for (int i = 0; i < cuts; i++) {
            const Rect& c = cut[i];
            Rect in{std::max(src.x0, at(c.x0, x)), std::max(src.y0, at(c.y0, y)), std::min(src.x1, at(c.x1, x)),
                    std::min(src.y1, at(c.y1, y))};
            if (in.empty())
                continue;
            if (!split) {
                bool inside = 2 * (in.x1 - in.x0) * (in.y1 - in.y0) >= (src.x1 - src.x0) * (src.y1 - src.y0);
                if (!inside || rgb == ink)
                    put(src, x, y, scale, inside ? on : rgb, a);
                return;
            }
            for (const Rect& o : {Rect{src.x0, src.y0, src.x1, in.y0}, Rect{src.x0, in.y1, src.x1, src.y1},
                                  Rect{src.x0, in.y0, in.x0, in.y1}, Rect{in.x1, in.y0, src.x1, in.y1}})
                put(o, x, y, scale, rgb, a);
            if (rgb == ink)
                put(in, x, y, scale, on, a);
            return;
        }
        put(src, x, y, scale, rgb, a);
    }
    void put(Rect src, int x, int y, fx scale, uint32_t rgb, int a)
    {
        if (a <= 0 || src.empty() || z <= 0)
            return;
        Op* o = room() > 0 ? f.add(OpKind::Quad, op++) : nullptr;
        if (!o) {
            lost++;
            return;
        }
        o->layer = layer;
        o->src = src;
        o->xf = Xform::at(fx_int(zx) + fx_mul(z, fx_int(x - zx)) + dx, fx_int(zy) + fx_mul(z, fx_int(y - zy)) + dy);
        o->xf.scale = fx_mul(scale, z);
        if (smooth)
            o->sample = Sample::Linear;
        o->rgb = rgb;
        o->a = std::min(a, 256);
    }
};

}

template <bool P>
void Saver::mv_line_draw(Frame& f, const MvSlot& s, int64_t pos, int64_t now, int a, uint16_t& op, uint16_t end,
                         int tail) const
{
    const MvAtlas* j = s.job && s.job->done.load(std::memory_order_acquire) ? s.job.get() : nullptr;
    if (!j || j->cov.empty() || !s.plan || a <= 0 ||
        (s.page < 0 && (s.phrase < 0 || (size_t)s.phrase >= s.plan->lines.size())) || (s.page >= 0 && !s.pages))
        return;
    MvTime tm = mv_time(s);
    int64_t off = tm.off, e = mv_age(s, tm, pos, now), out = tm.out, from = tm.from;
    if (s.wait > 0 && tm.show + s.lag + s.wait >= off)
        return;
    if (s.leave >= 0) {
        int64_t at = tm.show + s.lag + s.cut_e;
        off = std::min(off, at);
        pos = at + (now - s.leave);
    }
    if (pos < from || pos >= off + out)
        return;
    const MvLayout& own = mv_layout(*s.plan->look, s.layout);
    std::optional<MvLayout> entry;
    const MvLayout& lay = s.bare >= 0 ? entry.emplace(mv_entry(*s.plan->look, own, true)) : own;
    bool scatter = lay.offset_em > 0 || lay.fade || lay.wipe || lay.n_keys > 0 || (P && lay.sweep),
         small = s.kind == MvKind::Small && !scatter, lead = s.kind == MvKind::Lead,
         calm = !P && tm.show + s.lag + s.wait < s.plan->lines[(size_t)s.phrase].still_to;
    int64_t step = std::max<int64_t>(1, ms(lay.in_ms));
    int64_t move = ms(lay.move_ms), in = std::max<int64_t>(1, ms(lay.in_ms)), left = off - tm.show - s.lag - s.wait;
    left = std::max(left, e - std::max<int64_t>(0, pos - off));
    fx q = pos >= off ? ratio(pos - off, out) : 0, pull = 0;
    bool bare = false, field = false;
    const MvPlan& sp = *s.plan;
    int64_t edge = std::max<int64_t>(1, ms(tok::motion_mvOut));
    auto pull_of = [&](const MvCue& c, const MvEvent& ce) {
        pull = std::max(pull, (fx)std::lround(kOne * mv_pull_level(ce, c.from, c.fade, pos)));
    };
    for (uint16_t ev = 0; ev < sp.look->n_events; ev++) {
        const MvEvent& ce = sp.look->events[ev];
        bool blur = ce.kind == MvEvKind::Blur && !ce.sharp;
        bool bars = s.legible && mv_field(ce, tm.layout);
        for (uint32_t x = sp.live_at(ev, pos);
             ((P && ce.bare) || blur || bars) && x < sp.cue_at(ev + 1) && sp.cues[sp.ev_cue[x]].from <= pos; x++) {
            const MvCue& c = sp.cues[sp.ev_cue[x]];
            if (pos >= c.to)
                continue;
            bare = bare || (P && ce.bare);
            field = field || (bars && (ce.cut || std::min(pos - c.from, c.fade - pos) >= edge));
            if (blur && s.page < 0 && c.line == mv_head(sp.lines, s.phrase))
                pull_of(c, ce);
        }
    }
    for (size_t x = 0; s.page >= 0 && x < s.pages->cues.size(); x++) {
        const MvCue& c = s.pages->cues[x];
        const MvEvent& ce = sp.look->events[c.ev];
        const MvPageRec &cr = s.pages->recs[(size_t)c.page], &sr = s.pages->recs[(size_t)s.page];
        if (cr.page != sr.page || cr.from != sr.from || pos < c.from || pos >= c.to)
            continue;
        bare = bare || ce.bare;
        field = field || (s.legible && ((ce.kind == MvEvKind::Fill && ce.group != MvEvGroup::Over &&
                                         std::max(ce.a, ce.b) >= kOne) ||
                                        mv_field(ce, ce.layout)));
        if (ce.kind == MvEvKind::Blur && !ce.sharp)
            pull_of(c, ce);
    }
    int la = (256 - fx_mul(256, curve(Curve::EaseIn, q))) * a >> 8;
    const MvPage* pg = P ? &s.pages->look->pages[s.pages->recs[(size_t)s.page].page] : nullptr;
    fx sq = pg && pg->slide ? q : 0;
    if (pg && (pg->out == MvPass::Fade || (pg->out == MvPass::Cut && pg->slide)) && q > 0) {
        la = pg->out == MvPass::Fade ? (256 - fx_mul(256, q)) * a >> 8 : a;
        q = 0;
    }
    uint32_t on = mv_art_rgb(mv_ink(lay, s.pick), false, s.plan->look),
             ink = lay.rgb && !s.pick.dark ? lay.rgb_light : on, box_ink = mv_art_rgb(s.box_rgb, false, s.plan->look);
    auto ink_of = [&](int run) {
        if (!P || s.inks.empty() || run < 0 || (size_t)run >= s.inks.size())
            return ink;
        const MvLayout& rl = mv_layout(*s.plan->look, s.inks[(size_t)run]);
        return rl.rgb && !s.pick.dark ? rl.rgb_light : mv_art_rgb(mv_ink(rl, s.pick), false, s.plan->look);
    };
    bool glow = lay.glow && ink == lay.rgb_light && !s.legible;
    int sa = glow ? lay.halo : lay.halo == 256 ? s.pick.halo_a : s.pick.halo_a * lay.halo >> 8;
    if (s.legible)
        sa = field ? 0 : std::min(s.pick.halo_a, kMvLegibleA);
    uint32_t halo = glow ? lay.glow : s.pick.halo;
    int tx = s.x + j->ink.x0 - j->pad, ty = s.y + j->ink.y0 - j->pad;
    int slot = s.base >= 0 ? s.base : (int)(&s - (s.page >= 0 ? mv_page_ : mv_slot_));
    MvQuads qd{f, op, end, (uint16_t)(s.page >= 0 ? kMvPage + slot : kMvLine + slot), mv_drop_, tail};
    auto strip = [&](const Rect& b, int band) {
        return Rect{b.x0 - j->ink.x0 + j->pad, b.y0 - j->ink.y0 + j->pad + band * j->lh,
                    b.x1 - j->ink.x0 + j->pad, b.y1 - j->ink.y0 + j->pad + band * j->lh};
    };
    auto ruby_of = [&](size_t u) { return u < j->rbox.size() ? j->rbox[u] : Rect{}; };
    auto cell_of = [&](size_t u) {
        Rect r = ruby_of(u);
        return r.empty() ? j->ubox[u] : j->ubox[u].unite(r);
    };
    auto key_at = [&](int64_t t, int em, int& kx, int& ky) {
        kx = ky = 0;
        if (!lay.n_keys || calm)
            return;
        int i = 0;
        while (i + 1 < lay.n_keys && lay.keys[i + 1].ms <= t)
            i++;
        const MvKey &k0 = lay.keys[i], &k1 = lay.keys[std::min(i + 1, lay.n_keys - 1)];
        fx fr = ratio(t - k0.ms, k1.ms - k0.ms);
        kx = fx_round(fx_mul(k0.dx + fx_mul(k1.dx - k0.dx, fr), fx_int(em)));
        ky = fx_round(fx_mul(k0.dy + fx_mul(k1.dy - k0.dy, fr), fx_int(em)));
    };
    bool going = q > 0, still = small && !s.widen;
    const MvAtlas* wj = s.wide && s.wide->done.load(std::memory_order_acquire) ? s.wide.get() : nullptr;
    s.use_wide = small && s.widen && wj && !wj->cov.empty() && !pull && (going ? left : e) >= s.settle;
    if (s.use_wide) {
        j = wj;
        still = true;
        tx = s.x + j->ink.x0 - j->pad;
        ty = s.y + j->ink.y0 - j->pad;
    }
    if (small) {
        int64_t fade = std::max<int64_t>(1, ms(lay.in_ms));
        la = (int)(la * std::clamp<int64_t>(e, 0, fade) / fade);
    }
    int64_t span_ms = std::max<int64_t>(1, ms(lay.drift_ms));
    int dft = 0, dfy = 0;
    if (lay.drift_ms) {
        dft = (int)(fx_round(fx_mul(lay.drift_em, fx_int(s.px))) * std::clamp<int64_t>(e, 0, span_ms) / span_ms);
        dfy = (int)(fx_round(fx_mul(lay.drift_y_em, fx_int(s.px))) * std::clamp<int64_t>(e, 0, span_ms) / span_ms);
    }
    if (sq > 0)
        dfy -= fx_round(fx_mul(fx_mul(pg->slide, fx_int(kPortraitH)), curve((Curve)pg->slide_curve, sq)));
    tx += dft;
    ty += dfy;
    if (lay.pop_ms) {
        bool disc = !j->deco_at.empty();
        if (lay.n_pops) {
            int64_t rest = off + out - pos;
            qd.z = mv_ring(lay, e);
            if (s.fall)
                qd.z = fx_mul(qd.z, ratio(rest, out));
            else if (pos >= off)
                qd.z = std::min(mv_pop_peak(lay), fx_mul(qd.z, mv_ring(lay, rest * ms(lay.pop_ms) / ms(lay.out_ms))));
            qd.smooth = qd.z != kOne;
        } else {
            qd.z = going ? curve(Curve::BezierPop, kOne - q)
                         : lay.pop + fx_mul(kOne - lay.pop, curve(Curve::BezierPop, ratio(e, ms(lay.pop_ms))));
        }
        qd.zx = (disc ? 2 * s.x + j->deco.x0 + j->deco.x1 : s.ink.x0 + s.ink.x1) / 2 + dft;
        qd.zy = (disc ? 2 * s.y + j->deco.y0 + j->deco.y1 : s.ink.y0 + s.ink.y1) / 2 + dfy;
        if (lay.n_pops && disc && qd.z > kOne) {
            fx peak = mv_pop_peak(lay), most = fx_div(fx_int(2 * std::min(qd.zx, kPortraitW - qd.zx)),
                                                      fx_int(std::max(1, j->deco.x1 - j->deco.x0)));
            if (most < peak)
                qd.z = kOne + fx_mul(qd.z - kOne, fx_div(std::max(most, kOne) - kOne, peak - kOne));
        }
        if (going)
            la = a;
    }
    fx inb = 0;
    if (pg) {
        if ((pg->in == MvPass::Blur || pg->in == MvPass::BlurFade) && e - s.in0 < pg->in_ms)
            inb = fx_mul(fx_int(kMvLevels - 1), kOne - curve(Curve::EaseIn, ratio(e - s.in0, pg->in_ms)));
        if (pg->zoom_ms > 0 && pg->zoom_to != kOne) {
            qd.z = fx_mul(qd.z, kOne + fx_mul(pg->zoom_to - kOne, curve((Curve)pg->zoom_curve,
                                                                         ratio(pos - tm.show, pg->zoom_ms))));
            qd.smooth = true;
            if (!lay.pop_ms) {
                qd.zx = fx_round(fx_mul(pg->zoom_x, fx_int(kPortraitW)));
                qd.zy = fx_round(fx_mul(pg->zoom_y, fx_int(kPortraitH)));
            }
        }
        if (pg->n_keys >= 2) {
            const MvPageKey* kk = pg->keys;
            int64_t t = e - (pg->from_reveal ? s.reveal : 0);
            int i = 0;
            while (i + 1 < pg->n_keys && kk[i + 1].ms <= t)
                i++;
            const MvPageKey &k0 = kk[i], &k1 = kk[std::min(i + 1, pg->n_keys - 1)];
            fx w = t < k0.ms ? 0 : curve((Curve)k1.curve, ratio(t - k0.ms, k1.ms - k0.ms));
            int kx = fx_round(fx_mul(k0.dx + fx_mul(k1.dx - k0.dx, w), fx_int(kPortraitW))),
                ky = fx_round(fx_mul(k0.dy + fx_mul(k1.dy - k0.dy, w), fx_int(kPortraitH)));
            tx += kx;
            ty += ky;
            dft += kx;
            dfy += ky;
            qd.z = fx_mul(qd.z, k0.z + fx_mul(k1.z - k0.z, w));
            qd.smooth = true;
            if (!lay.pop_ms) {
                qd.zx = kx + (pg->zoom_box ? s.ink.x0 + fx_round(fx_mul(pg->zoom_x, fx_int(s.ink.x1 - s.ink.x0)))
                                           : fx_round(fx_mul(pg->zoom_x, fx_int(kPortraitW))));
                qd.zy = ky + (pg->zoom_box ? s.ink.y0 + fx_round(fx_mul(pg->zoom_y, fx_int(s.ink.y1 - s.ink.y0)))
                                           : fx_round(fx_mul(pg->zoom_y, fx_int(kPortraitH))));
            }
        }
    }
    auto zoom = [&](int v, int c) { return c + fx_round(fx_mul(qd.z, fx_int(v - c))); };
    auto shade = [&](int qa, fx lv) { return P ? fx_mul(qa * sa >> 8, kOne - std::min(lv, kOne)) : qa * sa >> 8; };
    if (P && lay.count && !j->blocks.empty() && s.g.size() == 11) {
        int64_t fixed = s.pages->recs[(size_t)s.page].fixed, t = e - mv_page_wait(*pg, fixed, lay.at_ms),
                tick = std::max(1, ms(lay.count->tick_ms)), steps = mv_count_steps(*lay.count, fixed), i = t / tick;
        if (t < 0 || la <= 0)
            return;
        int v = i < steps ? lay.count->from + (int)((100 - lay.count->from) * i / steps) : 100;
        int n = (int)j->blocks.size(), shown = std::min(n, 1 + n * v / 100), dig = INT32_MIN;
        fx b = std::max(fx_mul(fx_int(kMvLevels - 1), q), inb);
        int l0 = fx_floor(b), l1 = std::min(l0 + 1, kMvLevels - 1);
        fx fr = b - fx_int(l0);
        for (const MvGlyph& g : s.g)
            dig = std::max(dig, g.box.y1);
        Rect u = j->blocks[0].unite(j->blocks[(size_t)shown - 1]);
        int reach = std::min(j->pad, 2 * j->shade), top = dig < u.y0 ? (dig + u.y0) / 2 : u.y0 - j->pad,
            right = shown < n ? (u.x1 + j->blocks[(size_t)shown].x0) / 2 : u.x1 + reach;
        auto lit = [&](int lv, int qa) {
            if (lv <= 0 || j->whole[lv].empty()) {
                qd.add(strip(u, 0), tx, ty, kOne, ink, qa);
                return;
            }
            const Rect& c = j->whole[lv];
            int x0 = (u.x0 - j->pad - j->ink.x0 + j->pad) / kMvCellDiv,
                y0 = (std::max(top, u.y0 - j->pad) - j->ink.y0 + j->pad) / kMvCellDiv,
                x1 = (std::min(right, u.x1 + j->pad) - j->ink.x0 + j->pad + kMvCellDiv - 1) / kMvCellDiv,
                y1 = (u.y1 + j->pad - j->ink.y0 + j->pad + kMvCellDiv - 1) / kMvCellDiv;
            qd.add({c.x0 + x0, c.y0 + y0, std::min(c.x1, c.x0 + x1), std::min(c.y1, c.y0 + y1)}, tx - kMvCellDiv * c.x0,
                   ty - kMvCellDiv * c.y0, fx_int(kMvCellDiv), ink, qa);
        };
        qd.add(strip({u.x0 - reach, std::max(top, u.y0 - reach), std::min(right, u.x1 + reach), u.y1 + reach}, 1), tx,
               ty - j->lh, kOne, halo, shade(la, b));
        lit(l0, la - fx_mul(la, fr));
        if (fr > 0)
            lit(l1, fx_mul(la, fr));
        if (i > steps)
            return;
        std::string txt = std::to_string(v) + "%";
        int pen = s.g[0].ox;
        for (char ch : txt) {
            size_t k = ch == '%' ? 10 : (size_t)(ch - '0');
            const MvGlyph& g = s.g[k];
            int dx = pen - g.ox, sx = s.x + g.box.x0 - j->pad + dx + dft, sy = s.y + g.box.y0 - j->pad + dfy;
            if (k < j->hcell.size() && sa > 0) {
                const Rect& c = j->hcell[k];
                qd.add(c, sx - kMvCellDiv * c.x0, sy - kMvCellDiv * c.y0, fx_int(kMvCellDiv), halo, shade(la, b));
            }
            for (int w = 0; w < 2 && (!w || fr > 0); w++) {
                int lv = w ? l1 : l0, qa = w ? fx_mul(la, fr) : la - fx_mul(la, fr);
                if (lv <= 0 || k >= j->cell[lv].size()) {
                    qd.add(strip(g.box, 0), tx + dx, ty, kOne, ink, qa);
                    continue;
                }
                const Rect& c = j->cell[lv][k];
                qd.add(c, sx - kMvCellDiv * c.x0, sy - kMvCellDiv * c.y0, fx_int(kMvCellDiv), ink, qa);
            }
            pen += k < 10 ? s.g[k + 1].ox - g.ox : 0;
        }
        return;
    }
    if (!j->deco_at.empty() && la > 0 && (going || e >= 0)) {
        int dm = j->ring + 2 + j->stroke / 2;
        bool on = !j->star || (!s.g.empty() && (going || e >= s.g[0].at));
        int da = j->star && going && s.page < 0 && mv_glitch(*s.plan, s.phrase) ? a : la;
        if (j->grid && s.page < 0) {
            const std::vector<MvLine>& ls = s.plan->lines;
            auto block = [&](int step) {
                for (int k = s.phrase + step; k >= 0 && k < (int)ls.size(); k += step)
                    if (!ls[(size_t)k].blank && ls[(size_t)k].part == 0)
                        return k;
                return -1;
            };
            int nb = block(1), pb = block(-1);
            on = on && !(going && nb >= 0 && ls[(size_t)nb].layout == s.layout && pos >= ls[(size_t)nb].ms + s.lag);
            bool took = pb >= 0 && ls[(size_t)pb].layout == s.layout &&
                        mv_off_in(s.plan, pb, s.lag) + mv_out_in(s.plan, pb, s.lag) > tm.ms + s.lag;
            int64_t fade = std::max<int64_t>(1, ms(tok::motion_mvOut));
            if (!took)
                da = (int)(da * std::clamp<int64_t>(e, 0, fade) / fade);
        }
        if (on)
            qd.add(j->deco_at, s.x + j->deco.x0 - dm + dft - j->deco_at.x0,
                   s.y + j->deco.y0 - dm + dfy - j->deco_at.y0, kOne, j->star ? ink : box_ink, da);
    }
    if (lay.curve && !j->curve_at.empty() && la > 0) {
        int64_t t = e - lay.curve->at_ms, half = std::max<int32_t>(1, lay.curve->ms / 2);
        int n = (int)j->curve_at.size();
        int head = (int)std::clamp<int64_t>((t * n + half - 1) / half, 0, n);
        int tail = lay.curve->keep ? 0 : (int)std::clamp<int64_t>((t - half) * n / half, 0, n);
        for (int c = tail; t >= 0 && (lay.curve->keep || t < lay.curve->ms) && c < head; c++)
            qd.add(j->curve_at[(size_t)c], s.x + j->curve_box[(size_t)c].x0 + dft - j->curve_at[(size_t)c].x0,
                   s.y + j->curve_box[(size_t)c].y0 + dfy - j->curve_at[(size_t)c].y0, kOne, lay.curve->rgb, la);
    }
    auto wiped = [&](Rect r) {
        int lo = INT32_MAX, hi = INT32_MIN, fwd = INT32_MIN, rev = INT32_MAX, x_first = 0, x_last = 0;
        int64_t t0 = INT64_MAX, t1 = INT64_MIN;
        for (size_t k = 0; k < s.g.size() && k < j->unit.size(); k++) {
            size_t u = (size_t)j->unit[k];
            if (s.g[k].part == 2 || (k > 0 && j->unit[k - 1] == j->unit[k]) || u >= j->ubox.size())
                continue;
            const Rect& c = j->ubox[u];
            int cx = s.x + dft + (c.x0 + c.x1) / 2, cy = s.y + dfy + (c.y0 + c.y1) / 2;
            if (cx < r.x0 || cx >= r.x1 || cy < r.y0 || cy >= r.y1)
                continue;
            int a0 = s.vert ? s.y + dfy + c.y0 : s.x + dft + c.x0, a1 = s.vert ? s.y + dfy + c.y1 : s.x + dft + c.x1;
            lo = std::min(lo, a0);
            hi = std::max(hi, a1);
            if (s.g[k].at < t0) {
                t0 = s.g[k].at;
                x_first = cx;
            }
            if (s.g[k].at >= t1) {
                t1 = s.g[k].at;
                x_last = cx;
            }
            int64_t t = e - s.g[k].at;
            if (t < 0)
                continue;
            int d = (int)((a1 - a0) * std::min(t, in) / in);
            fwd = std::max(fwd, a0 + d);
            rev = std::min(rev, a1 - d);
        }
        if (fwd == INT32_MIN)
            return Rect{};
        if (s.vert)
            r.y1 = std::min(r.y1, fwd + r.y1 - hi);
        else if (x_first > x_last)
            r.x0 = std::max(r.x0, rev - (lo - r.x0));
        else
            r.x1 = std::min(r.x1, fwd + r.x1 - hi);
        return r;
    };
    bool boxed = !(P ? bare : s.on_card);
    Rect cuts[8];
    int nc = 0;
    for (const Rect& b : s.boxes) {
        Rect r{b.x0 + dft, b.y0 + dfy, b.x1 + dft, b.y1 + dfy};
        if (lay.wipe && !going && e < s.reveal)
            r = wiped(r);
        if (boxed && !r.empty() && (j->deco_at.empty() || j->star) && la > 0 && (going || e >= 0) && op < end &&
            f.n < Frame::kOps - tail)
            if (Op* o = f.add(OpKind::Fill, op++)) {
                o->src = {zoom(r.x0, qd.zx), zoom(r.y0, qd.zy), zoom(r.x1, qd.zx), zoom(r.y1, qd.zy)};
                o->rgb = box_ink;
                o->a = std::min(lay.box_fade ? (int)(la * std::clamp<int64_t>(going ? left : e, 0, in) / in) : la, 256);
                if (nc < (int)std::size(cuts))
                    cuts[nc++] = r;
            }
    }
    int units = 0, hit = 0, rubies = 0;
    if (ink != on && nc) {
        qd.cut = cuts;
        qd.cuts = nc;
        qd.ink = ink;
        qd.on = on;
        qd.shade = halo;
        for (size_t k = 0; k < s.g.size() && k < j->unit.size(); k++) {
            size_t u = (size_t)j->unit[k];
            if (s.g[k].part == 2 || (k > 0 && j->unit[k - 1] == j->unit[k]) || u >= j->ubox.size())
                continue;
            Rect b = cell_of(u);
            Rect r{s.x + dft + b.x0 - j->pad, s.y + dfy + b.y0 - j->pad, s.x + dft + b.x1 + j->pad,
                   s.y + dfy + b.y1 + j->pad};
            units++;
            rubies += !ruby_of(u).empty();
            hit += std::any_of(cuts, cuts + nc, [&r](const Rect& c) { return !r.intersect(c).empty(); });
        }
    }
    auto split = [&](int need, int more) { qd.split = qd.room() >= need + more; };
    const MvSprites* sj =
        mv_sprites_ && mv_sprites_->done.load(std::memory_order_acquire) ? mv_sprites_.get() : nullptr;
    if (sj && s.star != kMvNone && sj->look == s.plan->look && (going || e >= 0)) {
        MvQuads sq{f, op, end, kMvMask, mv_drop_, tail};
        sq.z = qd.z;
        sq.zx = qd.zx;
        sq.zy = qd.zy;
        int at = s.prof != kOne && sj->big[s.star] >= 0 ? sj->big[s.star] : sj->first[s.star];
        if constexpr (kMvCapped)
            at = sj->big[s.star] >= 0 ? sj->big[s.star] + (s.prof == kOne) : sj->first[s.star];
        const Rect& c = sj->cell[(size_t)at];
        uint32_t dot = lay.box.kind == MvBoxKind::Beads ? box_ink : ink;
        for (const Rect& b : s.stars)
            sq.add(c, b.x0 + dft - c.x0, b.y0 + dfy - c.y0, kOne, dot, la);
    }
    if (going && lay.leave_ms) {
        split(2 * units + rubies, 7 * hit);
        int64_t dur = std::max<int64_t>(1, ms(lay.leave_ms)), room = std::max<int64_t>(0, out - dur), last = 0;
        for (const MvGlyph& g : s.g)
            last = std::max(last, g.at);
        int lift = fx_round(fx_mul(lay.leave_em, fx_int(s.px)));
        for (size_t k = 0; k < s.g.size() && k < j->unit.size(); k++) {
            size_t u = (size_t)j->unit[k];
            if (s.g[k].part == 2 || (k > 0 && j->unit[k - 1] == j->unit[k]) || u >= j->ubox.size() ||
                (P && (int)k == s.cursor))
                continue;
            int64_t at = last > room ? s.g[k].at * room / last : s.g[k].at, t = pos - off - at;
            if (t >= dur)
                continue;
            if (P && t < 0) {
                auto held = [&](size_t i) {
                    int64_t ai = last > room ? s.g[i].at * room / last : s.g[i].at;
                    return s.g[i].run == s.g[k].run && (int)i != s.cursor && pos - off - ai < 0;
                };
                Rect r = s.g[k].box;
                size_t b = k + 1;
                for (; b < s.g.size() && held(b); b++)
                    r = r.unite(s.g[b].box);
                int reach = std::min(j->pad, 2 * j->shade),
                    x0 = k > 0 && s.g[k - 1].run == s.g[k].run ? std::max(r.x0 - reach, (s.g[k - 1].box.x1 + r.x0) / 2)
                                                               : r.x0 - reach,
                    x1 = b < s.g.size() && s.g[b].run == s.g[k].run ? std::min(r.x1 + reach, (r.x1 + s.g[b].box.x0) / 2)
                                                                    : r.x1 + reach;
                qd.add(strip({x0, r.y0 - reach, x1, r.y1 + reach}, 1), tx, ty - j->lh, kOne, halo, a * sa >> 8);
                qd.add(strip(r, 0), tx, ty, kOne, ink_of(s.g[k].run), a);
                k = b - 1;
                continue;
            }
            fx f = ratio(t, dur);
            int ga = a - fx_mul(a, curve(Curve::EaseIn, f)),
                oy = -fx_round(fx_mul(fx_int(lift), curve(Curve::EaseOut, f)));
            const Rect& box = j->ubox[u];
            if (u < j->hcell.size() && sa > 0) {
                const Rect& c = j->hcell[u];
                Rect cb = cell_of(u);
                int sx = s.x + cb.x0 - j->pad + dft, sy = s.y + cb.y0 - j->pad + oy + dfy;
                qd.add(c, sx - kMvCellDiv * c.x0, sy - kMvCellDiv * c.y0, fx_int(kMvCellDiv), halo, ga * sa >> 8);
            }
            qd.add(strip(box, 0), tx, ty + oy, kOne, ink_of(s.g[k].run), ga);
            if (Rect rb = ruby_of(u); !rb.empty())
                qd.add(strip(rb, 0), tx, ty + oy, kOne, ink_of(s.g[k].run), ga);
        }
        return;
    }
    if (lay.n_pops && (going || (s.vert && (qd.z != kOne || e < s.reveal)))) {
        if (!s.vert && e >= s.reveal) {
            qd.add({0, 0, j->lw, j->lh}, tx, ty, kOne, ink, la);
            return;
        }
        MvQuads tq{f, op, end, qd.layer, mv_drop_, tail};
        tq.smooth = qd.smooth;
        auto about = [&](const Rect& b) {
            tq.zx = tx + (b.x0 + b.x1) / 2;
            tq.zy = ty + (b.y0 + b.y1) / 2;
            tq.dx = fx_mul(qd.z - kOne, fx_int(tq.zx - qd.zx));
            tq.dy = s.vert ? 0 : fx_mul(qd.z - kOne, fx_int(tq.zy - qd.zy));
        };
        for (size_t k = 0; k < s.g.size() && k < j->unit.size(); k++) {
            const MvGlyph& g = s.g[k];
            size_t u = (size_t)j->unit[k];
            bool first = k == 0 || j->unit[k] != j->unit[k - 1];
            if (g.part == 2 || e < g.at || u >= j->ubox.size() || (!s.vert && !first))
                continue;
            Rect sb = strip(s.vert ? g.box : j->ubox[u], 0), rb = ruby_of(u);
            tq.z = std::min(mv_pop_peak(lay), fx_mul(qd.z, curve(Curve::BezierPop, ratio(e - g.at, move))));
            about(sb);
            double z = qd.z / 65536.0;
            if (going && s.vert && qd.z < kHalf && !j->deco_at.empty() &&
                std::hypot((tq.zx - qd.zx) * z, tq.zy - qd.zy) > (j->deco.x1 - j->deco.x0) * z / 2)
                continue;
            tq.add(sb, tx, ty, kOne, ink, la);
            if (first && !rb.empty()) {
                about(strip(j->ubox[u], 0));
                tq.add(strip(rb, 0), tx, ty, kOne, ink, la);
            }
        }
        return;
    }
    bool spreading = false;
    uint64_t flat = 0;
    if (P && lay.spread_ms > 0 && (lay.spread || lay.spread_gap) && !s.g.empty()) {
        int64_t first = s.g[0].at;
        uint64_t has = 0;
        for (const MvGlyph& g : s.g) {
            first = std::min(first, g.at);
            has |= g.run >= 0 && g.run < 64 ? 1ull << g.run : 0;
        }
        double r = std::exp(-(double)std::max<int64_t>(0, e - first) / (double)ms(lay.spread_ms));
        std::vector<int>& d = mv_spread_;
        d.assign(s.g.size(), 0);
        int first_dx[64] = {};
        uint64_t seen = 0, mixed = 0;
        for (size_t k = 0; k < s.g.size(); k++) {
            const MvGlyph& g = s.g[k];
            bool col = g.run >= 0 && g.run < 64 && (has >> (g.run ^ 1) & 1);
            double gap = col ? (g.run % 2 ? -1 : 1) * lay.spread_gap / 65536.0 * s.px * r : 0,
                   w = lay.spread / 65536.0 * g.px * r;
            d[k] = (int)std::lround(gap - (g.step - (g.steps - 1) / 2.0) * w);
            spreading = spreading || d[k] != 0;
            uint64_t bit = g.run >= 0 && g.run < 64 ? 1ull << g.run : 0;
            if (bit && !(seen & bit))
                first_dx[g.run] = d[k];
            mixed |= bit && (seen & bit) && first_dx[g.run] != d[k] ? bit : 0;
            seen |= bit;
        }
        flat = seen & ~mixed;
    }
    bool whole = !P || (s.cursor < 0 && s.inks.empty());
    if (!going && !pull && inb <= 0 && whole && !spreading && ((!small && e >= s.reveal) || (still && e >= 0))) {
        split(2, hit ? 7 : 0);
        qd.add({0, j->lh, j->lw, 2 * j->lh}, tx, ty - j->lh, kOne, halo, la * sa >> 8);
        qd.add({0, 0, j->lw, j->lh}, tx, ty, kOne, ink, la);
        return;
    }
    if (going && lay.blink) {
        split(2, hit ? 7 : 0);
        if ((pos - off) * lay.blink / std::max<int64_t>(1, out) % 2) {
            qd.add({0, j->lh, j->lw, 2 * j->lh}, tx, ty - j->lh, kOne, halo, a * sa >> 8);
            qd.add({0, 0, j->lw, j->lh}, tx, ty, kOne, ink, a);
        }
        return;
    }
    if (going && s.page < 0 && mv_glitch(*s.plan, s.phrase)) {
        int k = std::min<int>(lay.glitch - 1, (int)((pos - off) * lay.glitch / std::max<int64_t>(1, out)));
        int n = std::max<int>(1, lay.bands), pd = j->pad, ha = a * sa >> 8;
        split(2 * n * units + 2 * rubies, 7 * n * hit);
        uint32_t seed = (uint32_t)hash64(ar_.title, hash64(ar_.artist)) ^ (uint32_t)(s.phrase * 64 + k) * 0x9E3779B1u;
        for (size_t i = 0; i < s.g.size() && i < j->unit.size(); i++) {
            size_t u = (size_t)j->unit[i];
            if (s.g[i].part == 2 || (i > 0 && j->unit[i - 1] == j->unit[i]) || u >= j->ubox.size())
                continue;
            const Rect& box = j->ubox[u];
            if (Rect rb = ruby_of(u); !rb.empty()) {
                qd.add(strip({rb.x0 - pd, rb.y0 - pd, rb.x1 + pd, rb.y1 + pd}, 1), tx, ty - j->lh, kOne, halo, ha);
                qd.add(strip(rb, 0), tx, ty, kOne, ink, a);
            }
            if (s.g[i].px <= s.px) {
                qd.add(strip({box.x0 - pd, box.y0 - pd, box.x1 + pd, box.y1 + pd}, 1), tx, ty - j->lh, kOne, halo, ha);
                qd.add(strip(box, 0), tx, ty, kOne, ink, a);
                continue;
            }
            int bh = std::max(1, (box.y1 - box.y0 + n - 1) / n);
            int span = fx_round(fx_mul(lay.glitch_em, fx_int(s.g[i].px))), x0 = tx + strip(box, 0).x0,
                x1 = tx + strip(box, 0).x1;
            for (int b = 0; b < n; b++) {
                uint32_t h = (seed + (uint32_t)(u * 16 + b)) * 0x2C1B3C6Du;
                h ^= h >> 15;
                int sh = h & 1 ? 0 : (int)((int64_t)((h >> 8) % 2001) - 1000) * span / 1000;
                sh = std::clamp(sh, std::min(0, -x0), std::max(0, kPortraitW - x1));
                Rect r{box.x0, box.y0 + b * bh, box.x1, std::min(box.y1, box.y0 + (b + 1) * bh)};
                if (r.empty())
                    continue;
                Rect hr{r.x0 - pd, b ? r.y0 : r.y0 - pd, r.x1 + pd, b == n - 1 ? r.y1 + pd : r.y1};
                qd.add(strip(hr, 1), tx + sh, ty - j->lh, kOne, halo, ha);
                qd.add(strip(r, 0), tx + sh, ty, kOne, ink, a);
            }
        }
        return;
    }
    bool settled = going && whole && (!small || still) && !spreading;
    for (const MvGlyph& g : s.g)
        settled = settled && (still || left - g.at >= move);
    if (settled) {
        split(3, hit ? 11 : 0);
        fx b = lay.pop_ms ? 0 : fx_mul(fx_int(kMvLevels - 1), q);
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
        qd.add({0, j->lh, j->lw, 2 * j->lh}, tx, ty - j->lh, kOne, halo, shade(la, b));
        whole(l0, la - fx_mul(la, fr));
        if (fr > 0)
            whole(l1, fx_mul(la, fr));
        return;
    }
    if (e < 0)
        return;
    fx grow = 0;
    if (small && s.widen) {
        double t = (double)e / (double)std::max<int64_t>(1, ms(lay.widen_ms));
        grow = (fx)std::lround(s.grow * (1 - std::exp(-t)));
    }
    int cx = (j->ink.x0 + j->ink.x1) / 2;
    auto shift = [&](size_t k) {
        return (small ? fx_round(fx_mul(fx_int(s.g[k].mid - cx), grow)) : 0) + (spreading ? mv_spread_[k] : 0);
    };
    int64_t tick = std::max(1, ms(lay.flicker_ms));
    auto flick = [&](size_t k) {
        if (!P || lay.flicker_ms <= 0 || going || e >= s.g[k].at)
            return false;
        uint32_t h = ((uint32_t)k * 0x9E3779B1u ^ (uint32_t)(e / tick) * 0x85EBCA6Bu ^ (uint32_t)s.page) * 0x2C1B3C6Du;
        return ((h ^ h >> 15) & 1) != 0;
    };
    auto flat_run = [&](size_t k) { return s.g[k].run >= 0 && s.g[k].run < 64 && (flat >> s.g[k].run & 1); };
    auto done = [&](size_t k) {
        return (!P || (int)k != s.cursor) && !small && (!spreading || flat_run(k)) &&
               ((going ? left : e) - s.g[k].at >= move || flick(k));
    };
    auto head = [&](size_t k) { return s.g[k].part != 2 && (k == 0 || j->unit[k] != j->unit[k - 1]); };
    auto live = [&](size_t k) {
        return head(k) && (!P || (int)k != s.cursor) && !done(k) &&
               (going || small || (e >= s.g[k].at && ((spreading && !flat_run(k)) || e - s.g[k].at < move)));
    };
    auto pop = [&](const MvGlyph& g, int64_t t) {
        return t < 0 ? 0 : lead && s.lead > 0 && g.run == 0 && !g.part && t < step ? kHalf : kOne;
    };
    int moving = 0, runs = 0, rubied = 0;
    for (size_t k = 0; k < s.g.size(); k++) {
        moving += live(k);
        rubied += live(k) && k < j->unit.size() && !ruby_of((size_t)j->unit[k]).empty();
        runs += done(k) && (k == 0 || !done(k - 1) || s.g[k - 1].run != s.g[k].run);
    }
    int cost = !going && (scatter || small || lead || spreading) ? 2 : 3, room = qd.room() - rubied;
    int per = going ? 3 : 2, mode = room >= cost * moving + per * runs ? 3 : room >= 2 * moving + per * runs ? 2 : 1;
    qd.split = room >= cost * moving + per * runs + (going ? 11 : 7) * hit;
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
    if constexpr (P) {
        mv_span_runs_.clear();
        mv_span_dx_.clear();
    }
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
        if constexpr (P) {
            mv_span_runs_.push_back(s.g[k].run);
            mv_span_dx_.push_back(spreading ? mv_spread_[k] : 0);
        }
        k = b;
    }
    size_t ns = spans.size();
    if (P && s.cursor >= 0)
        spans.push_back(s.g[(size_t)s.cursor].box);
    auto moved = [&](size_t x) { return !spreading ? 0 : x < ns ? mv_span_dx_[x] : mv_spread_[(size_t)s.cursor]; };
    auto grown = [&](const Rect& u, int reach, int du) {
        Rect r{u.x0 - reach, u.y0 - reach, u.x1 + reach, u.y1 + reach};
        auto clip = [&](const Rect& o) {
            if (o.x1 <= u.x0)
                r.x0 = std::max(r.x0, (o.x1 + u.x0) / 2);
            if (o.x0 >= u.x1)
                r.x1 = std::min(r.x1, (u.x1 + o.x0) / 2);
            if (o.y1 <= u.y0 && o.x1 > u.x0 && o.x0 < u.x1)
                r.y0 = std::max(r.y0, (o.y1 + u.y0) / 2);
            if (o.y0 >= u.y1 && o.x1 > u.x0 && o.x0 < u.x1)
                r.y1 = std::min(r.y1, (u.y1 + o.y0) / 2);
        };
        for (size_t y = 0; y < spans.size(); y++) {
            const Rect& o = spans[y];
            int d = moved(y) - du;
            clip(o);
            if (d)
                clip({o.x0 + d, o.y0, o.x1 + d, o.y1});
        }
        return r;
    };
    fx tb = P ? fx_mul(fx_int(kMvLevels - 1), pull) : 0, walk = std::max({fx_mul(fx_int(kMvLevels - 1), q), inb, tb});
    int w0 = fx_floor(walk), w1 = std::min(w0 + 1, kMvLevels - 1);
    fx wf = walk - fx_int(w0);
    auto part = [&](const Rect& u, int lv, int qa, uint32_t pi, int dx) {
        if (lv <= 0 || j->whole[lv].empty()) {
            qd.add(strip(u, 0), tx + dx, ty, kOne, pi, qa);
            return;
        }
        const Rect& c = j->whole[lv];
        Rect g = grown(u, j->pad, dx);
        int x0 = (g.x0 - j->ink.x0 + j->pad) / kMvCellDiv, y0 = (g.y0 - j->ink.y0 + j->pad) / kMvCellDiv,
            x1 = (g.x1 - j->ink.x0 + j->pad + kMvCellDiv - 1) / kMvCellDiv,
            y1 = (g.y1 - j->ink.y0 + j->pad + kMvCellDiv - 1) / kMvCellDiv;
        qd.add({c.x0 + x0, c.y0 + y0, std::min(c.x1, c.x0 + x1), std::min(c.y1, c.y0 + y1)},
               tx + dx - kMvCellDiv * c.x0, ty - kMvCellDiv * c.y0, fx_int(kMvCellDiv), pi, qa);
    };
    for (int pass = 0; pass < 2; pass++) {
        uint32_t rgb = pass ? ink : halo;
        for (size_t x = 0; x < ns; x++) {
            int sdx = P ? mv_span_dx_[x] : 0;
            if (const Rect& u = spans[x]; !pass)
                qd.add(strip(grown(u, std::min(j->pad, 2 * j->shade), sdx), 1), tx + sdx, ty - j->lh, kOne, rgb,
                       shade(la, walk));
            else if (!going && inb <= 0 && tb <= 0)
                qd.add(strip(u, 0), tx + sdx, ty, kOne, P ? ink_of(mv_span_runs_[x]) : ink, la);
            else {
                part(u, w0, la - fx_mul(la, wf), P ? ink_of(mv_span_runs_[x]) : ink, sdx);
                if (wf > 0)
                    part(u, w1, fx_mul(la, wf), P ? ink_of(mv_span_runs_[x]) : ink, sdx);
            }
        }
        if (!pass && mode < 3)
            continue;
        for (size_t k = 0; k < s.g.size(); k++) {
            const MvGlyph& g = s.g[k];
            if (!live(k))
                continue;
            uint32_t gr = P && pass ? ink_of(g.run) : rgb;
            int64_t t = e - g.at, t0 = (going ? left : e) - g.at;
            int dx = shift(k), u = (size_t)k < j->unit.size() ? j->unit[k] : (int)k;
            const Rect& box = (size_t)u < j->ubox.size() ? j->ubox[(size_t)u] : g.box;
            Rect rb = (size_t)u < j->ubox.size() ? ruby_of((size_t)u) : Rect{}, cb = rb.empty() ? box : box.unite(rb);
            if (!going && !pull && inb <= 0 && (scatter || small || lead || spreading)) {
                int span = scatter ? fx_round(fx_mul(lay.offset_em, fx_int(g.px))) : 0;
                fx rest = scatter ? kOne - curve(Curve::EaseOut, ratio(t, move)) : 0;
                int ia = lay.in_ms ? (int)(la * std::clamp<int64_t>(t, 0, in) / in) : la,
                    ga = scatter && !(P && lay.sweep) ? ia : lead ? fx_mul(la, pop(g, t)) : la;
                auto wipe = [&](Rect r) {
                    if (P && lay.sweep)
                        r.x1 = r.x0 + (int)((int64_t)(r.x1 - r.x0) * std::clamp<int64_t>(t, 0, in) / in);
                    return r;
                };
                int ox = dx + g.sx * fx_round(fx_mul(fx_int(span), rest));
                int oy = g.sy * fx_round(fx_mul(fx_int(span), rest)), kx = 0, ky = 0;
                key_at(t, g.px, kx, ky);
                ox += kx;
                oy += g.run >= 0 && g.run < lay.key_up ? -ky : ky;
                fx zoom = lay.pop > kOne && !lay.pop_ms && !calm ? kOne + fx_mul(lay.pop - kOne, rest) : kOne;
                if (pass) {
                    Rect sb = strip(box, 0);
                    int zx = tx + ox - fx_round(fx_mul(zoom - kOne, fx_int((sb.x0 + sb.x1) / 2))),
                        zy = ty + oy - fx_round(fx_mul(zoom - kOne, fx_int((sb.y0 + sb.y1) / 2)));
                    qd.add(wipe(sb), zx, zy, zoom, gr, ga);
                    if (!rb.empty())
                        qd.add(wipe(strip(rb, 0)), zx, zy, zoom, gr, ga);
                } else if ((size_t)u < j->hcell.size()) {
                    const Rect& c = j->hcell[(size_t)u];
                    Rect sb = strip(box, 0);
                    int sx = s.x + cb.x0 - j->pad + ox + dft, sy = s.y + cb.y0 - j->pad + oy + dfy,
                        hcx = tx + ox + (sb.x0 + sb.x1) / 2, hcy = ty + oy + (sb.y0 + sb.y1) / 2;
                    qd.add(wipe(c), hcx + fx_round(fx_mul(zoom, fx_int(sx - kMvCellDiv * c.x0 - hcx))),
                           hcy + fx_round(fx_mul(zoom, fx_int(sy - kMvCellDiv * c.y0 - hcy))),
                           fx_mul(fx_int(kMvCellDiv), zoom), gr, ga * sa >> 8);
                }
                continue;
            }
            if (lay.reveal == 2 && !going && t >= 0 && t < move && j->ubox.size() > 1) {
                if (!pass)
                    continue;
                size_t n = j->ubox.size(), w = ((size_t)u + 1 + (size_t)(t / in) * 5) % n;
                const Rect& o = j->ubox[w == (size_t)u ? (w + 1) % n : w];
                qd.add(strip(o, 0), tx + dx + box.x0 - o.x0, ty + box.y0 - o.y0, kOne, gr, la);
                continue;
            }
            if (lay.reveal == 3 && !going && !pull) {
                Rect sb = strip(box, 0);
                fx gz = curve(Curve::BezierPop, ratio(t, move));
                int zx = tx + dx + fx_round(fx_mul(kOne - gz, fx_int((sb.x0 + sb.x1) / 2))),
                    zy = ty + fx_round(fx_mul(kOne - gz, fx_int((sb.y0 + sb.y1) / 2)));
                if (pass && gz > 0)
                    qd.add(sb, zx, zy, gz, gr, la);
                if (pass && gz > 0 && !rb.empty())
                    qd.add(strip(rb, 0), zx, zy, gz, gr, la);
                continue;
            }
            fx at0 = ratio(t0, move), pk = going ? fx_mul(at0, kOne - q) : at0, ease = curve(Curve::EaseOut, at0);
            int ox = dx, oy = 0;
            fx bz = kOne;
            if (scatter || small || lead) {
                pk = kOne - std::max(q, pull);
                fx ie = lay.in_ms ? (fx)(kOne * std::clamp<int64_t>(t0, 0, in) / in) : t0 >= 0 ? kOne : 0;
                ease = scatter ? ie : small ? kOne : pop(g, t0);
                int span = scatter ? fx_round(fx_mul(lay.offset_em, fx_int(g.px))) : 0;
                fx rest = scatter ? kOne - curve(Curve::EaseOut, at0) : 0;
                int kx = 0, ky = 0;
                key_at(t0, g.px, kx, ky);
                ox += g.sx * fx_round(fx_mul(fx_int(span), rest)) + kx;
                oy = g.sy * fx_round(fx_mul(fx_int(span), rest)) + (g.run >= 0 && g.run < lay.key_up ? -ky : ky);
                if (scatter && lay.pop > kOne && !lay.pop_ms && !calm)
                    bz = kOne + fx_mul(lay.pop - kOne, rest);
            }
            Rect zb = strip(box, 0);
            int zcx = tx + ox + (zb.x0 + zb.x1) / 2, zcy = ty + oy + (zb.y0 + zb.y1) / 2;
            auto zx = [&](int x) { return zcx + fx_round(fx_mul(bz, fx_int(x - zcx))); };
            auto zy = [&](int y) { return zcy + fx_round(fx_mul(bz, fx_int(y - zcy))); };
            int ga = fx_mul(la, ease);
            fx b = std::max(fx_mul(fx_int(kMvLevels - 1), kOne - pk), inb);
            int l0 = mode == 1 ? fx_round(b) : fx_floor(b), l1 = std::min(l0 + 1, kMvLevels - 1);
            fx fr = mode == 1 ? 0 : b - fx_int(l0);
            auto level = [&](int lv, int qa) {
                if (lv <= 0 || (size_t)u >= j->cell[lv].size()) {
                    qd.add(strip(box, 0), zx(tx + ox), zy(ty + oy), bz, gr, qa);
                    if (!rb.empty())
                        qd.add(strip(rb, 0), zx(tx + ox), zy(ty + oy), bz, gr, qa);
                    return;
                }
                const Rect& c = j->cell[lv][(size_t)u];
                int sx = s.x + cb.x0 - j->pad + ox + dft, sy = s.y + cb.y0 - j->pad + oy + dfy;
                qd.add(c, zx(sx - kMvCellDiv * c.x0), zy(sy - kMvCellDiv * c.y0), fx_mul(fx_int(kMvCellDiv), bz), gr,
                       qa);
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
    if (!P || s.cursor < 0 || s.stops.size() < 2 || la <= 0)
        return;
    const MvGlyph& cg = s.g[(size_t)s.cursor];
    int64_t chars = (int64_t)s.stops.size() - 1, typed0 = cg.at - chars * s.type_ms,
            blink = std::max(1, ms(lay.cursor_ms));
    int64_t typed = e < typed0 ? 0 : std::min<int64_t>(chars, (e - typed0) / std::max<int64_t>(1, s.type_ms) + 1);
    if (typed <= 0 || (typed == chars && (e < cg.at || (lay.cursor_ms > 0 && (e - cg.at) / blink % 2))))
        return;
    const Rect& to = s.stops[(size_t)typed];
    int dx = to.x0 - cg.box.x0, dy = to.y0 - cg.box.y0;
    if ((size_t)s.cursor < j->hcell.size() && sa > 0) {
        const Rect& c = j->hcell[(size_t)s.cursor];
        qd.add(c, s.x + cg.box.x0 - j->pad + dx + dft - kMvCellDiv * c.x0,
               s.y + cg.box.y0 - j->pad + dy + dfy - kMvCellDiv * c.y0, fx_int(kMvCellDiv), halo, la * sa >> 8);
    }
    qd.add(strip(cg.box, 0), tx + dx, ty + dy, kOne, ink_of(cg.run), la);
}

void Saver::mv_line_ops(Frame& f, const MvSlot& s, int64_t pos, int64_t now, int a, uint16_t& op, uint16_t end,
                        int tail) const
{
    if (s.page >= 0) {
        mv_line_draw<true>(f, s, pos, now, a, op, end, tail);
        return;
    }
    int room = std::min<int>(end - op, Frame::kOps - f.n - tail), op0 = op;
    mv_line_draw<false>(f, s, pos, now, a, op, end, tail);
    if (op - op0 > s.ops_peak) {
        s.ops_peak = op - op0;
        s.ops_room = room;
    }
}

void Saver::mv_card_ops(Frame& f, int64_t pos, int64_t now, int a, uint16_t& op, uint16_t end, int tail) const
{
    MvQuads qd{f, op, end, kMvCard, mv_drop_, tail};
    auto ground = [&](const MvSlot& c, const MvLook& look) {
        const MvGround* gd = nullptr;
        for (size_t x = 0; !c.grounds.empty() && mv_pages_ && mv_pages_->look == &look && x < mv_pages_->cues.size();
             x++) {
            const MvCue& q = mv_pages_->cues[x];
            const MvEvent& ev = look.events[q.ev];
            if (pos < q.from || pos >= q.to || ev.kind != MvEvKind::Fill || ev.group == MvEvGroup::Over ||
                std::max(ev.a, ev.b) < kOne)
                continue;
            for (const MvGround& g : c.grounds)
                gd = g.rgb == ev.rgb ? &g : gd;
        }
        return gd;
    };
    auto moved = [&](const MvSlot& c, const MvLook& look) {
        const MvMove* mv = nullptr;
        for (size_t x = 0; !c.moves.empty() && mv_pages_ && mv_pages_->look == &look && x < mv_pages_->recs.size();
             x++) {
            const MvPageRec& r = mv_pages_->recs[x];
            for (const MvMove& v : c.moves)
                mv = pos >= r.from && pos < r.to && v.layout == look.pages[r.page].frame ? &v : mv;
        }
        return mv;
    };
    auto draw = [&](const MvSlot& c, int ca) {
        qd.layer = &c == &mv_card_old_ ? kMvCardOld : kMvCard;
        const MvAtlas* j = c.job && c.job->done.load(std::memory_order_acquire) ? c.job.get() : nullptr;
        if (!j || j->cov.empty() || ca <= 0)
            return;
        const MvLook& look = mv_look(&c == &mv_card_old_ ? mv_card_old_style_ : mv_card_style_);
        const MvGround* gd = ground(c, look);
        const MvMove* mv = moved(c, look);
        const MvPick &up = gd ? gd->up : mv ? mv->pick : c.pick, &low = gd ? gd->low : c.lower;
        const MvLayout& cl = mv_layout(look, look.credits);
        if ((look.n_frame || look.header != kMvNone) && look.frame_off && !mv && mv_paging(pos))
            return;
        if (look.header != kMvNone || look.n_frame) {
            const MvLayout& hl = mv_layout(look, look.n_frame ? c.layout : look.header);
            int dx = mv ? mv->dx : 0, dy = mv ? mv->dy : 0;
            int tx = c.x + j->ink.x0 - j->pad + dx, ty = c.y + j->ink.y0 - j->pad + dy;
            int ha = c.legible ? (gd ? 0 : std::min(up.halo_a, kMvLegibleA) * 256) : up.halo_a * hl.halo;
            int th = j->fades.empty() ? j->lh : j->blocks[0].y0 - j->ink.y0;
            if (j->packs.empty()) {
                qd.add({0, j->lh, j->lw, j->lh + th}, tx, ty - j->lh, kOne, up.halo, ca * ha >> 16);
                qd.add({0, 0, j->lw, th}, tx, ty, kOne, mv_ink(hl, up), ca);
            }
            for (const MvPack& k : j->packs) {
                Rect at{std::max(0, k.at.x0 - j->ink.x0), std::max(0, k.at.y0 - j->ink.y0),
                        std::min(j->lw, k.at.x1 - j->ink.x0 + 2 * j->pad),
                        std::min(j->lh, k.at.y1 - j->ink.y0 + 2 * j->pad)};
                qd.add({at.x0, at.y0 + j->lh, at.x1, at.y1 + j->lh}, tx - k.dx, ty - j->lh - k.dy, kOne, up.halo,
                       ca * ha >> 16);
                qd.add(at, tx - k.dx, ty - k.dy, kOne, mv_ink(hl, up), ca);
            }
            for (size_t i = 0; i < c.boxes.size(); i++) {
                const Rect& b = c.boxes[i];
                if (i < j->fades.size()) {
                    const Rect& q = j->blocks[i];
                    Rect at{q.x0 - j->ink.x0 + j->pad, q.y0 - j->ink.y0 + j->pad, q.x1 - j->ink.x0 + j->pad,
                            q.y1 - j->ink.y0 + j->pad};
                    qd.add(at, b.x0 + dx - at.x0, b.y0 + dy - at.y0, kOne, c.box_rgb, ca);
                    continue;
                }
                if (op < end && f.n < Frame::kOps - tail)
                    if (Op* o = f.add(OpKind::Fill, op++)) {
                        o->src = {b.x0 + dx, b.y0 + dy, b.x1 + dx, b.y1 + dy};
                        o->rgb = c.box_rgb;
                        o->a = std::min(ca, 256);
                    }
            }
            for (const Rect& h : c.hairs)
                if (op < end && f.n < Frame::kOps - tail)
                    if (Op* o = f.add(OpKind::Fill, op++)) {
                        o->src = {h.x0 + dx, h.y0 + dy, h.x1 + dx, h.y1 + dy};
                        o->rgb = mv_ink(hl, up);
                        o->a = std::min(ca * alpha256(tok::mvRuleA) >> 8, 256);
                    }
            return;
        }
        uint32_t ink = look.credits == kMvNone ? up.ink : up.dark ? cl.rgb : cl.rgb_light;
        bool two = look.credits == kMvNone && (up.ink != low.ink || up.halo != low.halo || up.halo_a != low.halo_a);
        for (const Rect& b : c.boxes)
            if (op < end && f.n < Frame::kOps - tail)
                if (Op* o = f.add(OpKind::Fill, op++)) {
                    o->src = b;
                    o->rgb = c.box_rgb;
                    o->a = std::min(ca, 256);
                }
        int tx = c.x + j->ink.x0 - j->pad, ty = c.y + j->ink.y0 - j->pad;
        int cut = two ? std::clamp(j->cut, 0, j->lh) : j->lh;
        qd.add({0, j->lh, j->lw, j->lh + cut}, tx, ty - j->lh, kOne, up.halo, ca * up.halo_a >> 8);
        qd.add({0, 0, j->lw, cut}, tx, ty, kOne, ink, ca);
        qd.add({0, j->lh + cut, j->lw, 2 * j->lh}, tx, ty - j->lh, kOne, low.halo, ca * low.halo_a >> 8);
        qd.add({0, cut, j->lw, j->lh}, tx, ty, kOne, low.ink, ca);
    };
    int in = mv_card_fade(now);
    if (mv_card_at_ >= 0)
        draw(mv_card_old_, a * std::min(mv_card_was_, 256 - in) >> 8);
    draw(mv_card_, a * std::min(mv_card_a(pos), in) >> 8);
    const MvLook& look = mv_look(mv_card_style_);
    const MvSprites* sj =
        mv_sprites_ && mv_sprites_->done.load(std::memory_order_acquire) ? mv_sprites_.get() : nullptr;
    if (look.lamp == kMvNone || !sj || sj->look != &look || look.lamp >= look.n_sprites || !mv_card_.job)
        return;
    const Rect& c = sj->cell[(size_t)sj->first[look.lamp]];
    const MvGround* gd = ground(mv_card_, look);
    qd.layer = kMvMask;
    qd.add(c, (kPortraitW - (c.x1 - c.x0)) / 2 - c.x0, -1 - c.y0, kOne, mv_lamp_ink(gd ? gd->lamp : mv_lamp_dark_),
           a * (look.badge ? 256 : mv_card_a(pos)) >> 8);
}

uint32_t Saver::mv_ink(const MvLayout& lay, const MvPick& p)
{
    return lay.rgb ? (p.dark || mv_backed(lay) ? lay.rgb : lay.rgb_light) : p.ink;
}

uint32_t Saver::mv_lamp_ink(bool dark) const
{
    const MvLook& look = mv_look(mv_card_style_);
    const MvLayout& l = mv_layout(look, look.credits != kMvNone ? look.credits : 0);
    return dark ? l.rgb : l.rgb_light;
}

int Saver::mv_card_fade(int64_t now) const
{
    if (mv_card_at_ < 0)
        return 256;
    return mv_card_ready_at_ < 0 ? 0
                                 : alpha256(ratio(now - std::max(mv_card_at_, mv_card_ready_at_),
                                                  std::max<int64_t>(1, mv_card_ms())));
}

void Saver::mv_fx_build(MvFx& j)
{
    j.edge.assign((size_t)j.ew * j.eh, 0);
    for (int y = 0; y < j.eh; y++)
        for (int x = 0; x < j.ew; x++)
            j.edge[LiveL::index(j.ew, j.eh, x, y)] = (uint8_t)std::lround(mv_edge(x + 0.5, y + 0.5, j.ew, j.eh) * 255);
    j.leak.assign((size_t)j.lw * j.lh, 0);
    for (int y = 0; y < j.lh; y++)
        for (int x = 0; x < j.lw; x++)
            j.leak[LiveL::index(j.lw, j.lh, x, y)] =
                (uint8_t)std::lround(mv_falloff(x + 0.5, y + 0.5, j.lw, j.lh) * 255);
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

void Saver::mv_fx_ops(Frame& f, int64_t pos, int a, uint16_t& op, uint16_t end, uint8_t layers, int tail) const
{
    const MvFx* j = mv_fx_ && mv_fx_->done.load(std::memory_order_acquire) ? mv_fx_.get() : nullptr;
    if (!j || a <= 0 || !layers)
        return;
    MvQuads qd{f, op, end, kMvLeak, mv_drop_, tail};
    int64_t period = std::max<int64_t>(1, ms(tok::motion_mvLeak));
    fx deg = (fx)(pos % period * 360 * kOne / period);
    int lx = fx_round(fx_mul(tok::mvLeakX, fx_int(kPortraitW))) +
             fx_round(fx_mul(fx_mul(tok::mvLeakSwing, fx_int(kPortraitW)), sin_deg(deg))) - j->lw * kMvFxDiv / 2;
    if (layers & 2)
        qd.add({0, 0, j->lw, j->lh}, lx, -fx_floor(fx_mul(tok::mvLeakY, fx_int(j->lh * kMvFxDiv))), fx_int(kMvFxDiv),
               kMvInk, alpha256(tok::mvLeakA) * a >> 8);
    int bx = (fx_round(fx_mul(tok::mvVignetteX, fx_int(kPortraitW))) + kMvFxDiv - 1) / kMvFxDiv,
        by = (fx_round(fx_mul(tok::mvVignetteY, fx_int(kPortraitH))) + kMvFxDiv - 1) / kMvFxDiv;
    qd.layer = kMvEdge;
    for (Rect r : {Rect{0, 0, j->ew, by}, Rect{0, j->eh - by, j->ew, j->eh}, Rect{0, by, bx, j->eh - by},
                   Rect{j->ew - bx, by, j->ew, j->eh - by}})
        if (layers & 1)
            qd.add(r, 0, 0, fx_int(kMvFxDiv), kMvShade, a);
    int band = j->gh / 2, ga = alpha256(tok::mvGrainA) * a >> 8;
    uint32_t step = (uint32_t)(pos / std::max<int64_t>(1, ms(tok::motion_mvGrainStep)));
    int o1 = (int)(step * 7919u % (uint32_t)(band + 1)), o2 = (int)((step * 104729u + 31u) % (uint32_t)(band + 1));
    qd.layer = kMvGrain;
    if (!(layers & 4))
        return;
    qd.add({0, o1, j->gw, o1 + band}, 0, -o1 * kMvGrainDiv, fx_int(kMvGrainDiv), kMvInk, ga);
    qd.add({0, o2, j->gw, o2 + band}, 0, kPortraitH - (band + o2) * kMvGrainDiv, fx_int(kMvGrainDiv), kMvInk, ga);
}

void Saver::mv_sprites_start(const MvLook& k)
{
    auto j = std::make_shared<MvSprites>();
    j->look = &k;
    j->gen = ++mv_blur_gen_;
    mv_sprite_cells(k, *j);
    mv_sprites_ = j;
    fonts_.post_ahead(
        [j] {
            mv_sprites_build(*j);
            j->done.store(true, std::memory_order_release);
            return false;
        },
        0);
}

void Saver::mv_sprite_cells(const MvLook& k, MvSprites& j)
{
    j.first.assign(1, 0);
    for (uint8_t i = 0; i < k.n_sprites; i++) {
        const MvSprite& sp = k.sprites[i];
        int sz = std::max(3, px(sp.size)), tall = sp.tall ? std::max(3, px(sp.tall)) : sz;
        if (sp.shape == MvShape::Arc)
            sz += (int)std::ceil(tall * kMvArcSag);
        for (int b = 0; b < std::max<int>(1, sp.turns); b++)
            j.cell.push_back({0, 0, sz + 2, tall + 2});
        j.first.push_back((int)j.cell.size());
        j.w = std::max(j.w, sz + 2);
    }
    j.big.assign(k.n_sprites, -1);
    for (uint8_t i = 0; i < k.n_layouts; i++)
        if (uint8_t t = k.layouts[i].stars; t < k.n_sprites && j.big[t] < 0) {
            int sz = std::max(3, mv_dim(fx_mul(k.sprites[t].size, kMvF)));
            j.big[t] = (int)j.cell.size();
            j.cell.push_back({0, 0, sz + 2, sz + 2});
            j.w = std::max(j.w, sz + 2);
            if constexpr (kMvCapped) {
                int lo = std::max(3, mv_dim(k.sprites[t].size));
                j.cell.push_back({0, 0, lo + 2, lo + 2});
                j.w = std::max(j.w, lo + 2);
            }
        }
    std::vector<int> by(j.cell.size());
    for (size_t i = 0; i < by.size(); i++)
        by[i] = (int)i;
    std::stable_sort(by.begin(), by.end(), [&j](int a, int b) { return j.cell[(size_t)a].y1 > j.cell[(size_t)b].y1; });
    int x = 0, row = 0;
    for (int i : by) {
        Rect& c = j.cell[(size_t)i];
        if (x + c.x1 > j.w) {
            j.h += row;
            x = row = 0;
        }
        c = {x, j.h, x + c.x1, j.h + c.y1};
        x = c.x1;
        row = std::max(row, c.y1 - c.y0);
    }
    j.h += row;
    fx reach = 0;
    for (uint16_t e = 0; e < k.n_events; e++)
        if (k.events[e].kind == MvEvKind::Spot)
            reach = std::max(reach, k.events[e].reach);
    j.sw = reach > 0 ? (2 * px(reach) + kMvFxDiv - 1) / kMvFxDiv : 0;
}

void Saver::mv_sprites_build(MvSprites& j)
{
    auto seg = [](double x, double y, double x0, double y0, double x1, double y1) {
        double dx = x1 - x0, dy = y1 - y0;
        double t = std::clamp(((x - x0) * dx + (y - y0) * dy) / std::max(1e-9, dx * dx + dy * dy), 0.0, 1.0);
        return std::hypot(x - x0 - t * dx, y - y0 - t * dy);
    };
    auto lamp = [&](double x, double y) {
        static constexpr double segs[][4] = {{0, 11, 0, 73},       {33.5, 23, 16, 66},  {15, 33, 11, 53},
                                             {10, 57, 8, 62},      {8, 61, 7.5, 73},    {36.5, 51, 26.5, 66},
                                             {46.5, 62, 25, 77},   {0, 73, 7, 73},      {7, 73.5, 12, 77.5},
                                             {0, 97.5, 1.8, 97.5}, {0, 95.7, 0, 99.3}};
        static constexpr double diamonds[][2] = {{2.5, 3}, {7, 4.5}, {82.5, 5.5}, {87.5, 5}};
        double ax = std::abs(x), d = std::hypot(ax, y - 103.5) - 0.8, bowl = std::hypot(ax, y - 80.5);
        for (const auto& q : segs)
            d = std::min(d, seg(ax, y, q[0], q[1], q[2], q[3]));
        for (const auto& q : diamonds)
            d = std::min(d, std::abs(ax + std::abs(y - q[0]) - q[1]) / std::sqrt(2.0));
        if (y <= 94.5)
            d = std::min(d, std::abs(bowl - 20.5));
        if (bowl <= 21.2)
            d = std::min(d, std::abs(std::hypot(ax - 35, y - 80) - 23));
        return std::min({d, std::hypot(ax - 16.5, y - 21.5) - 1, std::hypot(ax - 42, y - 40) - 1});
    };
    j.cov.assign((size_t)j.w * j.h, 0);
    for (uint8_t i = 0; i < j.look->n_sprites; i++) {
        const MvSprite& sp = j.look->sprites[i];
        int turns = j.first[(size_t)i + 1] - j.first[i];
        for (int b = 0; b < turns + (1 + kMvCapped) * (j.big[i] >= 0); b++) {
            const Rect& c = j.cell[(size_t)(b < turns ? j.first[i] + b : j.big[i] + (kMvCapped && b > turns))];
            int sz = c.x1 - c.x0 - 2, tall = c.y1 - c.y0 - 2;
            if (sp.shape == MvShape::Glow || sp.shape == MvShape::Arc) {
                double band = std::max(1.0, sz - tall * kMvArcSag), r = 2.0 * tall;
                for (int y = 0; y < tall; y++)
                    for (int x = 0; x < sz; x++) {
                        double v;
                        if (sp.shape == MvShape::Glow) {
                            double d = 2 * std::hypot((x + 0.5) / sz - 0.5, (y + 0.5) / tall - 0.5);
                            v = d < 1 ? (1 - d * d) * (1 - d * d) : 0;
                        } else {
                            double dy = y + 0.5 - tall / 2.0,
                                   d = std::hypot(x + 0.5 + r - band / 2 - tall * kMvArcSag, dy) - r;
                            v = std::exp(-4 * d * d / (band * band)) * std::sin(M_PI * (y + 0.5) / tall);
                        }
                        j.cov[LiveL::index(j.w, j.h, c.x0 + 1 + x, c.y0 + 1 + y)] = (uint8_t)std::lround(255 * v);
                    }
                continue;
            }
            double ang = kMvCapped && b > turns ? 0 : M_PI * (b % turns) / turns;
            double cs = std::cos(ang), sn = std::sin(ang);
            for (int y = 0; y < sz; y++)
                for (int x = 0; x < sz; x++) {
                    if (sp.shape == MvShape::Dot) {
                        double r = std::hypot((x + 0.5) / sz - 0.5, (y + 0.5) / sz - 0.5);
                        j.cov[LiveL::index(j.w, j.h, c.x0 + 1 + x, c.y0 + 1 + y)] =
                            (uint8_t)std::lround(std::clamp((0.5 - r) / 0.1, 0.0, 1.0) * 255);
                        continue;
                    }
                    int in = 0;
                    for (int k = 0; k < 16; k++) {
                        double u0 = (x + (k % 4 + 0.5) / 4) / sz - 0.5, v0 = (y + (k / 4 + 0.5) / 4) / sz - 0.5;
                        double u = u0 * cs + v0 * sn, v = v0 * cs - u0 * sn;
                        if (sp.shape == MvShape::Lamp)
                            in += lamp(u0 * 105, (v0 + 0.5) * 105) <= std::max(0.65, 52.5 / sz);
                        else if (sp.shape == MvShape::Leaf)
                            in += std::abs(u) <= 0.5 && std::abs(v) <= 0.22 * (1 - 4 * u * u);
                        else if (sp.shape == MvShape::Petal)
                            in += 4 * u * u + v * v / 0.09 <= 1;
                        else if (sp.shape == MvShape::Disc)
                            in += u0 * u0 + v0 * v0 <= 0.25;
                        else
                            in += std::sqrt(std::abs(u)) + std::sqrt(std::abs(v)) <= std::sqrt(0.5);
                    }
                    j.cov[LiveL::index(j.w, j.h, c.x0 + 1 + x, c.y0 + 1 + y)] = (uint8_t)(in * 255 / 16);
                }
        }
    }
    j.spot.assign((size_t)j.sw * j.sw, 0);
    for (int y = 0; y < j.sw; y++)
        for (int x = 0; x < j.sw; x++)
            j.spot[LiveL::index(j.sw, j.sw, x, y)] =
                (uint8_t)std::lround(mv_falloff(x + 0.5, y + 0.5, j.sw, j.sw) * 255);
    cover_runs_build(j.runs, j.cov.data(), j.w, j.h, j.w);
    cover_runs_build(j.spot_runs, j.spot.data(), j.sw, j.sw, j.sw);
}

void Saver::mv_sprite_ops(Frame& f, int64_t pos, const MvEvent& e, int a, uint16_t& op, uint16_t end,
                          int tail) const
{
    const MvSprites* j = mv_sprites_ && mv_sprites_->done.load(std::memory_order_acquire) ? mv_sprites_.get() : nullptr;
    if (!j || !mv_plan_ || j->look != mv_plan_->look || e.sprite >= j->look->n_sprites)
        return;
    const MvSprite& sp = j->look->sprites[e.sprite];
    int turns = j->first[(size_t)e.sprite + 1] - j->first[e.sprite];
    uint32_t seed = (uint32_t)hash64(ar_.title, hash64(ar_.artist));
    double t = pos / 1000.0, v = px(sp.speed), fall = px(sp.fall), spin = sp.spin / 65536.0;
    MvQuads qd{f, op, end, kMvMask, mv_fx_drop_, tail};
    for (int i = 0; i < sp.count; i++) {
        uint32_t h = seed ^ ((uint32_t)(i + 1) * 0x9E3779B1u + (uint32_t)e.sprite * 0x85EBCA77u);
        h ^= h >> 15;
        h *= 0x2C1B3C6Du;
        h ^= h >> 12;
        const Rect& c0 = j->cell[(size_t)j->first[e.sprite]];
        int sz = c0.x1 - c0.x0, tall = c0.y1 - c0.y0, span_w = kPortraitW + sz, span_h = kPortraitH + tall;
        double th = (h >> 3) % 360 * M_PI / 180;
        double x = h % (uint32_t)span_w + v * std::cos(th) * t;
        double y = (h >> 11) % (uint32_t)span_h + (v * std::sin(th) + fall) * t;
        int xi = (int)std::fmod(std::fmod(x, span_w) + span_w, span_w) - sz,
            yi = (int)std::fmod(std::fmod(y, span_h) + span_h, span_h) - tall;
        double turn = ((h >> 20) % 64) / 64.0 * turns + 2 * spin * t * turns;
        int b = turns > 1 ? (int)std::fmod(std::floor(turn), turns) : 0;
        const Rect& c = j->cell[(size_t)(j->first[e.sprite] + b)];
        qd.add(c, xi - c.x0, yi - c.y0, kOne, sp.rgb, sp.alpha * a >> 8);
    }
}

void Saver::mv_pin_ops(Frame& f, int64_t pos, const MvCue& c, const MvEvent& e, int a, uint16_t& op, uint16_t end,
                       int tail) const
{
    const MvSprites* j = mv_sprites_ && mv_sprites_->done.load(std::memory_order_acquire) ? mv_sprites_.get() : nullptr;
    if (!j || !mv_plan_ || j->look != mv_plan_->look || e.sprite >= j->look->n_sprites || !mv_pages_ || c.page < 0)
        return;
    const MvPageRec& r = mv_pages_->recs[(size_t)c.page];
    const MvPage& g = j->look->pages[r.page];
    int dy = g.slide && pos >= r.off && r.to > r.off
                 ? fx_round(fx_mul(fx_mul(g.slide, fx_int(kPortraitH)),
                                   curve((Curve)g.slide_curve, ratio(pos - r.off, r.to - r.off))))
                 : 0;
    const Rect& cell = j->cell[(size_t)j->first[e.sprite]];
    int cx = fx_round(fx_mul(e.side, fx_int(kPortraitW))), cy = fx_round(fx_mul(e.top, fx_int(kPortraitH))) - dy;
    int x0 = cx - (cell.x1 - cell.x0) / 2, y0 = cy - (cell.y1 - cell.y0) / 2, lw = e.line ? std::max(1, px(e.line)) : 0;
    if (lw && y0 > 0 && op < end && f.n < Frame::kOps - tail)
        if (Op* o = f.add(OpKind::Fill, op++)) {
            o->src = {cx - lw / 2, 0, cx - lw / 2 + lw, y0};
            o->rgb = e.rgb;
            o->a = std::min(a, 256);
        }
    MvQuads qd{f, op, end, kMvMask, mv_fx_drop_, tail};
    qd.add(cell, x0 - cell.x0, y0 - cell.y0, kOne, j->look->sprites[e.sprite].rgb,
           j->look->sprites[e.sprite].alpha * a >> 8);
}

void Saver::mv_prism_ops(Frame& f, int64_t pos, const MvCue& c, const MvEvent& e, int a, uint16_t& op, uint16_t end,
                         int tail) const
{
    const MvSprites* j = mv_sprites_ && mv_sprites_->done.load(std::memory_order_acquire) ? mv_sprites_.get() : nullptr;
    if (!j || !mv_plan_ || j->look != mv_plan_->look || e.sprite >= j->look->n_sprites || !j->look->n_hues)
        return;
    const MvLook& k = *j->look;
    const Rect& cell = j->cell[(size_t)j->first[e.sprite]];
    int w = cell.x1 - cell.x0, h = cell.y1 - cell.y0, n = k.n_hues;
    int step = std::max(1, (int)std::lround((w - h * kMvArcSag) / 2)), span = w + (n - 1) * step;
    fx t = ratio(pos - c.from, std::max<int64_t>(1, c.fade - c.from));
    int x0 = -span + fx_round(fx_mul(fx_int(kPortraitW + span), t)), y0 = (kPortraitH - h) / 2;
    MvQuads qd{f, op, end, kMvMask, mv_fx_drop_, tail};
    for (int i = 0; i < n; i++)
        qd.add(cell, x0 + i * step - cell.x0, y0 - cell.y0, kOne, k.hues[i], fx_mul(a, e.a));
}

void Saver::mv_cue_ops(Frame& f, int64_t pos, uint16_t ev, int a, uint16_t& op, uint16_t end, int tail) const
{
    if (!mv_plan_ || a <= 0)
        return;
    const MvPlan& p = *mv_plan_;
    const MvEvent& e = p.look->events[ev];
    if (e.hides && mv_pages_)
        for (const MvPageRec& r : mv_pages_->recs)
            if ((e.hides >> r.page & 1) && pos >= r.from && pos < r.to)
                return;
    if (e.at == MvMark::Page) {
        for (size_t x = 0; mv_pages_ && mv_pages_->look == p.look && x < mv_pages_->cues.size(); x++)
            if (const MvCue& c = mv_pages_->cues[x]; c.ev == ev && c.from <= pos && pos < c.to) {
                int64_t fade = std::max<int64_t>(1, ms(tok::motion_mvOut)), edge = std::min(pos - c.from, c.fade - pos);
                int ea = edge < fade && !e.cut ? (int)(a * edge / fade) : a;
                if (e.kind == MvEvKind::Bars)
                    mv_bars_ops(f, pos, c, e, *p.look, ea, op, end, tail);
                else if (e.kind == MvEvKind::Wash)
                    mv_fx_ops(f, pos, ea, op, end, 1, tail);
                else if (e.kind == MvEvKind::Sprite)
                    mv_pin_ops(f, pos, c, e, ea, op, end, tail);
                else if (e.kind == MvEvKind::Fill && (int)x != mv_folded_)
                    mv_fill_ops(f, pos, c, e, *p.look, a, op, end, tail);
                else if (e.kind == MvEvKind::Spot)
                    mv_spot_ops(f, pos, c, e, a, op, end, tail);
            }
        return;
    }
    if (e.kind == MvEvKind::Border) {
        int64_t fade = std::max<int64_t>(1, ms(tok::motion_mvOut));
        int ea = 0, lo = -1;
        for (uint16_t b = 0; b < p.look->n_events; b++)
            for (uint32_t x = p.live_at(b, pos);
                 p.look->events[b].kind == MvEvKind::Border && x < p.cue_at(b + 1) && p.cues[p.ev_cue[x]].from <= pos;
                 x++) {
                const MvCue& c = p.cues[p.ev_cue[x]];
                if (pos >= c.to)
                    continue;
                lo = lo < 0 ? b : lo;
                int64_t edge = std::min(pos - c.from, c.fade - pos);
                ea = std::max(ea, edge < fade ? (int)(a * edge / fade) : a);
            }
        if (lo != ev)
            return;
        int in = px(e.top), w = std::max(1, px(e.line)), dot = std::max(w, px(e.bottom)), d = (dot - w) / 2,
            d2 = dot - w - d, x1 = kPortraitW - in, y1 = kPortraitH - in;
        const Rect rim[] = {{in + w + d2, in, x1 - w - d2, in + w},
                            {in + w + d2, y1 - w, x1 - w - d2, y1},
                            {in, in + w + d2, in + w, y1 - w - d2},
                            {x1 - w, in + w + d2, x1, y1 - w - d2},
                            {in - d, in - d, in + w + d2, in + w + d2},
                            {x1 - w - d2, in - d, x1 + d, in + w + d2},
                            {in - d, y1 - w - d2, in + w + d2, y1 + d},
                            {x1 - w - d2, y1 - w - d2, x1 + d, y1 + d}};
        for (const Rect& r : rim)
            if (ea > 0 && !r.empty() && op < end && f.n < Frame::kOps - tail)
                if (Op* o = f.add(OpKind::Fill, op++)) {
                    o->src = r;
                    o->rgb = e.rgb;
                    o->a = std::min(ea, 256);
                }
        return;
    }
    if (e.kind == MvEvKind::Sprite || e.kind == MvEvKind::Wash || e.kind == MvEvKind::Bars ||
        e.kind == MvEvKind::Prism) {
        int64_t fade = std::max<int64_t>(1, ms(tok::motion_mvOut));
        for (uint32_t x = p.live_at(ev, pos); x < p.cue_at(ev + 1) && p.cues[p.ev_cue[x]].from <= pos; x++)
            if (const MvCue& c = p.cues[p.ev_cue[x]]; pos < c.to && (e.cut || pos < c.fade)) {
                int64_t edge = std::min(pos - c.from, c.fade - pos);
                int ea = edge < fade && !e.cut ? (int)(a * edge / fade) : a;
                if (e.kind == MvEvKind::Sprite)
                    mv_sprite_ops(f, pos, e, ea, op, end, tail);
                else if (e.kind == MvEvKind::Wash)
                    mv_fx_ops(f, pos, ea, op, end, 1, tail);
                else if (e.kind == MvEvKind::Prism)
                    mv_prism_ops(f, pos, c, e, ea, op, end, tail);
                else if (e.kind == MvEvKind::Bars)
                    mv_bars_ops(f, pos, c, e, *p.look, ea, op, end, tail);
                break;
            }
        return;
    }
    for (uint32_t x = p.live_at(ev, pos); x < p.cue_at(ev + 1) && p.cues[p.ev_cue[x]].from <= pos; x++) {
        const MvCue& c = p.cues[p.ev_cue[x]];
        if (pos >= c.to)
            continue;
        if (e.kind == MvEvKind::Spot) {
            mv_spot_ops(f, pos, c, e, a, op, end, tail);
            continue;
        }
        int qa = mv_fill_ops(f, pos, c, e, *p.look, a, op, end, tail);
        if (qa <= 0)
            continue;
        const MvAtlas* j =
            mv_word_.job && mv_word_.job->done.load(std::memory_order_acquire) ? mv_word_.job.get() : nullptr;
        if (e.word == kMvNone || !j || j->cov.empty() || mv_word_cue_ != (int)p.ev_cue[x])
            continue;
        MvQuads qd{f, op, end, kMvWord, mv_drop_, tail};
        int tx = mv_word_.x + j->ink.x0 - j->pad, ty = mv_word_.y + j->ink.y0 - j->pad;
        for (const MvGlyph& g : mv_word_.g)
            if (pos - c.from >= g.at)
                qd.add({g.box.x0 - j->ink.x0 + j->pad, g.box.y0 - j->ink.y0 + j->pad, g.box.x1 - j->ink.x0 + j->pad,
                        g.box.y1 - j->ink.y0 + j->pad},
                       tx, ty, kOne, mv_word_.pick.ink, std::min(qa, 256));
    }
}

void Saver::mv_bars_ops(Frame& f, int64_t pos, const MvCue& c, const MvEvent& e, const MvLook& look, int ea,
                        uint16_t& op, uint16_t end, int tail) const
{
    fx grow = kOne;
    if (e.slide_ms > 0 && e.a > kOne)
        grow += fx_mul(e.a - kOne, kOne - curve(Curve::EaseOut, ratio(pos - c.from, e.slide_ms)));
    int top = fx_round(fx_mul(fx_mul(e.top, grow), fx_int(kPortraitH)));
    int bot = fx_round(fx_mul(fx_mul(e.bottom, grow), fx_int(kPortraitH)));
    int side = fx_round(fx_mul(e.side, fx_int(kPortraitW)));
    for (Rect r : {Rect{0, 0, kPortraitW, top}, Rect{0, kPortraitH - bot, kPortraitW, kPortraitH},
                   Rect{0, top, side, kPortraitH - bot}, Rect{kPortraitW - side, top, kPortraitW, kPortraitH - bot}})
        if (!r.empty() && op < end && f.n < Frame::kOps - tail)
            if (Op* o = f.add(OpKind::Fill, op++)) {
                o->src = r;
                o->rgb = mv_art_rgb(e.rgb, e.rim, &look);
                o->a = std::min(ea, 256);
            }
}

int Saver::mv_fill_ops(Frame& f, int64_t pos, const MvCue& c, const MvEvent& e, const MvLook& look, int a,
                       uint16_t& op, uint16_t end, int tail) const
{
    fx w = curve((Curve)e.curve, ratio(pos - c.from, c.fade - c.from));
    int qa = fx_mul(256, e.a + fx_mul(e.b - e.a, w)) * a >> 8;
    if (qa <= 0 || op >= end || f.n >= Frame::kOps - tail)
        return 0;
    if (Op* o = f.add(OpKind::Fill, op++)) {
        o->src = kScreen;
        o->rgb = mv_art_rgb(e.rgb, e.rim, &look);
        o->a = std::min(qa, 256);
    }
    return qa;
}

void Saver::mv_spot_ops(Frame& f, int64_t pos, const MvCue& c, const MvEvent& e, int a, uint16_t& op, uint16_t end,
                        int tail) const
{
    const MvSprites* j = mv_sprites_ && mv_sprites_->done.load(std::memory_order_acquire) ? mv_sprites_.get() : nullptr;
    if (!j || j->sw <= 0 || !mv_plan_ || j->look != mv_plan_->look || e.reach <= 0)
        return;
    fx t = ratio(pos - c.from, c.fade - c.from), w = curve((Curve)e.curve, t);
    int qa = fx_mul(256, e.a + fx_mul(e.b - e.a, w)) * a >> 8, r = px(e.reach);
    int cx = fx_round(fx_mul(e.side + fx_mul(e.side_to - e.side, t), fx_int(kPortraitW))),
        cy = fx_round(fx_mul(e.top + fx_mul(e.top_to - e.top, t), fx_int(kPortraitH)));
    MvQuads qd{f, op, end, kMvSpot, mv_fx_drop_, tail};
    qd.add({0, 0, j->sw, j->sw}, cx - r, cy - r, (fx)((int64_t)2 * r * kOne / j->sw), e.rgb, qa);
}

bool Saver::mv_card_up(int64_t now, int64_t pos) const
{
    int64_t open = mv_card_open(mv_plan_.get());
    return mv_plan_ && pos >= 0 &&
           mv_open(*mv_plan_, open, pos, mv_walk_.landed, mv_card_in(now), mv_card_on(now)) >= alpha256(tok::mvFlash) &&
           pos < std::max<int64_t>(open, mv_walk_.landed);
}

bool Saver::mv_hidden(int64_t pos, int a) const
{
    if (!mv_plan_ || pos < 0 || a < 256)
        return false;
    const MvPlan& p = *mv_plan_;
    int64_t fade = std::max<int64_t>(1, ms(tok::motion_mvOut));
    auto full = [](const MvEvent& e) {
        return e.kind == MvEvKind::Bars &&
               fx_round(fx_mul(e.top, fx_int(kPortraitH))) + fx_round(fx_mul(e.bottom, fx_int(kPortraitH))) >=
                   kPortraitH;
    };
    auto hid = [&](const MvEvent& e) {
        for (size_t x = 0; mv_pages_ && e.hides && x < mv_pages_->recs.size(); x++)
            if (const MvPageRec& r = mv_pages_->recs[x]; (e.hides >> r.page & 1) && pos >= r.from && pos < r.to)
                return true;
        return false;
    };
    auto covers = [&](const MvEvent& e, const MvCue& c) {
        if (full(e))
            return e.cut || std::min(pos - c.from, c.fade - pos) >= fade;
        return fx_mul(256, e.a + fx_mul(e.b - e.a, curve((Curve)e.curve, ratio(pos - c.from, c.fade - c.from)))) >=
               256;
    };
    for (uint16_t ev = 0; ev < p.look->n_events; ev++) {
        const MvEvent& e = p.look->events[ev];
        bool bars = full(e);
        for (uint32_t x = p.live_at(ev, pos);
             (bars || e.kind == MvEvKind::Fill) && x < p.cue_at(ev + 1) && p.cues[p.ev_cue[x]].from <= pos; x++) {
            const MvCue& c = p.cues[p.ev_cue[x]];
            if (pos >= c.to || hid(e))
                continue;
            if (covers(e, c))
                return true;
            if (bars)
                break;
        }
    }
    for (size_t x = 0; mv_pages_ && mv_pages_->look == p.look && x < mv_pages_->cues.size(); x++) {
        const MvCue& c = mv_pages_->cues[x];
        const MvEvent& e = p.look->events[c.ev];
        if ((full(e) || e.kind == MvEvKind::Fill) && pos >= c.from && pos < c.to && !hid(e) && covers(e, c))
            return true;
    }
    return false;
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

namespace {

Saver::MvPose mv_half(Saver::MvPose ps)
{
    ps.scale = ps.scale * 2;
    ps.sx = ps.sx / 2;
    ps.sy = ps.sy / 2;
    return ps;
}

}

uint16_t Saver::mv_ground_ops(Frame& f, int64_t now, uint16_t op, uint16_t end, int a) const
{
    Scope scope(Fit::Kept, "saver");
    mv_folded_ = -1;
    if (op >= end)
        return op;
    int64_t pos = mv_pos(now);
    bool up = mv_card_up(now, pos), card = up || mv_hidden(pos, a);
    const MvPlan* pp = mv_plan_.get();
    int fold = -1, fa = 0;
    uint32_t frgb = 0;
    for (uint16_t ev = 0; !up && a >= 256 && pp && pp->look->engine && !pp->look->layers && mv_pages_ &&
                          mv_pages_->look == pp->look && ev < pp->look->n_events;
         ev++) {
        const MvEvent& e = pp->look->events[ev];
        int live = 0, at = -1;
        for (uint32_t x = pp->live_at(ev, pos); x < pp->cue_at(ev + 1) && pp->cues[pp->ev_cue[x]].from <= pos; x++)
            live += pos < pp->cues[pp->ev_cue[x]].to;
        for (size_t x = 0; e.at == MvMark::Page && !live && x < mv_pages_->cues.size(); x++)
            if (const MvCue& q = mv_pages_->cues[x]; q.ev == ev && q.from <= pos && pos < q.to) {
                live++;
                at = (int)x;
            }
        if (e.group != MvEvGroup::Under || !live)
            continue;
        if (live == 1 && at >= 0 && e.kind == MvEvKind::Fill && !e.hides) {
            const MvCue& q = mv_pages_->cues[(size_t)at];
            fa = fx_mul(256, e.a + fx_mul(e.b - e.a, curve((Curve)e.curve, ratio(pos - q.from, q.fade - q.from))));
            frgb = mv_art_rgb(e.rgb, e.rim, pp->look);
            fold = fa > 0 ? at : -1;
        }
        break;
    }
    Op* o = f.add(mv_g_ && !card ? OpKind::Quad : OpKind::Fill, op++);
    if (!o)
        return op;
    o->rgb = fold >= 0 && fa >= 256 ? frgb : palette(dark_scheme()).bg;
    if (!mv_g_ || card) {
        o->src = kScreen;
        mv_folded_ = fold >= 0 && fa >= 256 ? fold : -1;
        return op;
    }
    MvPose ps = mv_now(now);
    o->layer = kMvGround;
    o->src = {0, 0, mv_g_->w, mv_g_->h};
    o->xf = mv_frame(ps, &f, mv_g_->w);
    o->a = mv_ground_a(now);
    o->blend = Blend::Copy;
    if constexpr (board::kMvSmooth)
        o->sample = Sample::Linear;
    o->part = true;
    o->area = o->sample == Sample::Linear && mv_g_->w > mv_h();
    MvExpo e = mv_expo_at(now, a);
    o->gain = e.gain;
    o->lift = e.lift;
    const MvBlur* bl = mv_blur_ && mv_blur_->done.load(std::memory_order_acquire) ? mv_blur_.get() : nullptr;
    double b = 0;
    auto pull = [&](const MvCue& c, const MvEvent& ce) { b = std::max(b, 2 * mv_pull_level(ce, c.from, c.fade, pos)); };
    for (uint16_t ev = 0; pp && bl && !bl->lv[1].empty() && ev < pp->look->n_events; ev++)
        for (uint32_t x = pp->live_at(ev, pos);
             pp->look->events[ev].kind == MvEvKind::Blur && x < pp->cue_at(ev + 1) &&
             pp->cues[pp->ev_cue[x]].from <= pos;
             x++)
            if (const MvCue& c = pp->cues[pp->ev_cue[x]]; pos < c.to)
                pull(c, pp->look->events[ev]);
    for (size_t x = 0; pp && bl && !bl->lv[1].empty() && mv_pages_ && mv_pages_->look == pp->look &&
                       x < mv_pages_->cues.size();
         x++)
        if (const MvCue& c = mv_pages_->cues[x];
            pp->look->events[c.ev].kind == MvEvKind::Blur && c.from <= pos && pos < c.to)
            pull(c, pp->look->events[c.ev]);
    int ga = mv_ground_a(now), lq[2] = {0, 0};
    for (int lv = 0; lv < 2 && b > 0; lv++)
        lq[lv] = (int)std::lround(256 * std::clamp(lv ? b - 1 : b, 0.0, 1.0)) * ga >> 8;
    int base = lq[1] >= 256 ? 1 : lq[0] >= 256 ? 0 : -1, mix = mv_last_mix_;
    Op* q = mix > 0 && base < 0 ? f.add(OpKind::Quad, op++) : nullptr;
    if (mix > 0 && base < 0 && !q)
        mix = -1;
    if (q) {
        int on = mix * o->a >> 8;
        q->layer = kMvShot;
        q->src = o->src;
        q->xf = mv_froze_ ? mv_frame(mv_next_pose_, &f, mv_g_->w) : o->xf;
        q->rgb = palette(dark_scheme()).bg;
        q->a = on;
        if constexpr (board::kMvSmooth)
            q->sample = Sample::Linear;
        q->area = o->area;
        if (o->a < 256)
            o->a = o->a * (256 - mix) / std::max(1, 256 - on);
        q->gain = e.gain;
        q->lift = e.lift;
    }
    if (mix >= 0)
        o->xf = mv_frame(mv_old_pose_, &f, mv_g_->w);
    Xform side[2];
    if (b > 0 && mix >= 0)
        side[0] = mv_frame(mv_half(mv_old_pose_), &f, mv_h());
    if (b > 0)
        side[1] = mv_frame(mv_half(mv_froze_ && mix > 0 ? mv_next_pose_ : ps), &f, mv_h());
    if (base >= 0) {
        o->layer = (uint16_t)(kMvBlur + base);
        o->src = {0, 0, bl->w, bl->h};
        o->xf = side[mix >= 0 ? 0 : 1];
        o->sample = Sample::Linear;
        o->area = false;
    }
    int mono = 0;
    bool greys = bl && !bl->glv[1].empty();
    for (uint16_t m = 0; (base < 0 || greys) && pp && bl && !bl->grey.empty() && m < pp->look->n_events; m++)
        for (uint32_t x = pp->live_at(m, pos);
             pp->look->events[m].kind == MvEvKind::Mono && x < pp->cue_at(m + 1) && pp->cues[pp->ev_cue[x]].from <= pos;
             x++) {
            const MvCue& c = pp->cues[pp->ev_cue[x]];
            const MvEvent& ev = pp->look->events[m];
            if (pos >= c.to)
                continue;
            int64_t fade = std::max<int64_t>(1, ms(tok::motion_mvOut)), edge = std::min(pos - c.from, c.fade - pos);
            int ma = fx_mul(256, ev.a);
            mono = std::max(mono, edge < fade ? (int)(ma * edge / fade) : ma);
        }
    auto grey = [&](const Xform& xf, const MvPose& p) { return bl->gw == mv_g_->w ? xf : mv_frame(p, &f, bl->gw); };
    auto grey_blur = [&](Op* v, int lv) {
        if (!greys || mono <= 0)
            return;
        if (mono >= 256) {
            v->layer = (uint16_t)(kMvGreyBlur + lv);
            return;
        }
        if (op >= end)
            return;
        if (Op* g = f.add(OpKind::Quad, op++)) {
            g->layer = (uint16_t)(kMvGreyBlur + lv);
            g->src = v->src;
            g->xf = v->xf;
            g->rgb = v->rgb;
            g->a = mono * v->a >> 8;
            g->sample = Sample::Linear;
            g->gain = v->gain;
            g->lift = v->lift;
        }
    };
    if (base >= 0) {
        grey_blur(o, base);
    } else if (mono >= 256 && mix < 0 && o->a >= 256) {
        o->layer = kMvGrey;
        o->src = {0, 0, bl->gw, bl->gh};
        o->xf = grey(o->xf, ps);
        o->area = o->sample == Sample::Linear && bl->gw > mv_h();
    } else if (mono > 0) {
        Xform g0 = grey(o->xf, mix >= 0 ? mv_old_pose_ : ps);
        Xform gx[2] = {g0, q ? grey(q->xf, mv_froze_ ? mv_next_pose_ : ps) : g0};
        int qa = std::min(mono, 256) * ga >> 8;
        for (int k = 0; k < 2; k++) {
            int on = qa * std::max(mix, 0) >> 8,
                pa = mix < 0 ? (k ? qa : 0) : k ? on : qa * (256 - mix) / std::max(1, 256 - on);
            if (pa <= 0 || op >= end)
                continue;
            if (Op* v = f.add(OpKind::Quad, op++)) {
                v->layer = kMvGrey;
                v->src = {0, 0, bl->gw, bl->gh};
                v->xf = gx[k];
                v->rgb = palette(dark_scheme()).bg;
                v->a = std::min(pa, 256);
                v->gain = e.gain;
                v->lift = e.lift;
                if (board::kMvSmooth && bl->gw > mv_h()) {
                    v->sample = Sample::Linear;
                    v->area = true;
                }
            }
        }
    }
    for (int lv = std::max(base, 0); lv < 2 && b > 0; lv++)
        for (int k = 0; k < 2 && lq[lv] > 0; k++) {
            int on = lq[lv] * std::max(mix, 0) >> 8,
                pa = mix < 0 ? (k ? lq[lv] : 0) : k ? on : lq[lv] * (256 - mix) / std::max(1, 256 - on);
            if (pa <= 0 || op >= end || (lv == base && k == (mix < 0 ? 1 : 0)))
                continue;
            if (Op* v = f.add(OpKind::Quad, op++)) {
                v->layer = (uint16_t)(kMvBlur + lv);
                v->src = {0, 0, bl->w, bl->h};
                v->xf = side[k];
                v->rgb = palette(dark_scheme()).bg;
                v->a = std::min(pa, 256);
                v->sample = Sample::Linear;
                v->gain = e.gain;
                v->lift = e.lift;
                grey_blur(v, lv);
            }
        }
    if (fold >= 0 && fa < 256 && b <= 0 && mix < 0 && mono <= 0 && o->a >= 256 && o->layer == kMvGround) {
        o->rgb = frgb;
        o->a = 256 - fa;
        mv_folded_ = fold;
    }
    return op;
}

uint16_t Saver::mv_open_ops(Frame& f, int64_t now, uint16_t op, uint16_t end) const
{
    int card = mv_plan_ ? mv_open(*mv_plan_, mv_card_open(mv_plan_.get()), mv_pos(now), mv_walk_.landed,
                                  mv_card_in(now), mv_card_on(now))
                        : 0;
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

bool mv_flashes(const MvLook& k)
{
    for (uint16_t e = 0; e < k.n_events; e++)
        if (k.events[e].kind == MvEvKind::Flash)
            return true;
    return false;
}

template <class F> void mv_expo_events(const Saver::MvPlan& p, int64_t from, int64_t to, F visit)
{
    if (!mv_flashes(*p.look))
        return;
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
        if (g.a > 0 && g.a + up >= from - after && g.a + up <= to + before && Saver::mv_gap_at(p, g) >= 0)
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

int64_t Saver::mv_card_lift(const MvPlan& p, int64_t open, int64_t landed, int64_t* lead)
{
    int64_t up = std::max<int64_t>(1, ms(tok::motion_mvFlashUp)), hold = ms(tok::motion_mvFlashHold);
    if (!mv_flashes(*p.look) || p.first < 0 || p.lines[(size_t)p.first].ms < up + hold)
        return -1;
    const MvLine& l = p.lines[(size_t)p.first];
    int64_t last = l.cut ? l.ms - std::max<int64_t>(1, ms(tok::motion_mvCut) / 3) : l.ms;
    if (lead)
        *lead = last;
    return std::min<int64_t>(std::max<int64_t>(open, landed < 0 ? last : landed), last);
}

int Saver::mv_open(const MvPlan& p, int64_t open, int64_t pos, int64_t landed, int in, int on)
{
    int64_t lead = 0, down = std::max<int64_t>(1, ms(tok::motion_mvFlashDown)),
            lift = mv_card_lift(p, open, landed, &lead);
    if (lift < 0 || pos < 0)
        return 0;
    int64_t peak = alpha256(tok::mvFlash);
    bool drop = p.lines[(size_t)p.first].cut && lift == lead;
    int64_t a = pos < lift ? peak : !drop && pos < lift + down ? peak - peak * (pos - lift) / down : 0;
    return (int)(std::min(a, peak * on / 256) * in / 256);
}

void Saver::mv_rule_ops(Frame& f, int64_t pos, int a, uint16_t& op, uint16_t end, int tail) const
{
    const MvRules* on = nullptr;
    for (const MvRules& r : mv_rules_)
        if (r.plan == mv_plan_ && r.picked && r.on && r.from <= pos && pos < mv_rule_end(r) &&
            (!on || r.from > on->from))
            on = &r;
    if (!on || a <= 0 || mv_rule_cov_.empty())
        return;
    MvQuads qd{f, op, end, kMvRule, mv_drop_, tail};
    for (const Rect& r : on->rule) {
        int y0 = std::max(0, r.y0), y1 = std::min(kPortraitH, r.y1);
        for (int x = r.x0; x < r.x1 && y0 < y1; x++)
            qd.add({0, 0, 1, y1 - y0}, x, y0, kOne, on->pick.ink, a);
    }
}

void Saver::mv_ops(Frame& f, int64_t now, int a, uint16_t op, uint16_t end, int tail) const
{
    Scope scope(Fit::Kept, "saver");
    int64_t pos = mv_pos(now);
    if (pos < 0)
        return;
    const MvLook& look = mv_plan_ ? *mv_plan_->look : mv_look(mv_style_);
    uint16_t op0 = op;
    mv_fx_ops(f, pos, a, op, end, look.layers, tail);
    const MvSlot* order[kMvSlots];
    for (int k = 0; k < kMvSlots; k++)
        order[k] = &mv_slot_[k];
    auto old = [this](const MvSlot* x) { return x->leave >= 0 || x->plan != mv_plan_; };
    std::sort(order, order + kMvSlots, [&](const MvSlot* x, const MvSlot* y) {
        return old(x) != old(y) ? old(x) : x->phrase < y->phrase;
    });
    const MvPlan* plan = mv_plan_.get();
    bool paged = mv_pages_ && mv_pages_->look == &look;
    auto live = [&](uint16_t e) {
        int c = 0;
        for (uint32_t x = plan ? plan->live_at(e, pos) : 0;
             plan && x < plan->cue_at(e + 1) && plan->cues[plan->ev_cue[x]].from <= pos; x++)
            c += pos < plan->cues[plan->ev_cue[x]].to;
        const MvEvent& v = look.events[e];
        bool page = paged && v.at == MvMark::Page &&
                    (v.kind == MvEvKind::Fill || v.kind == MvEvKind::Bars || v.kind == MvEvKind::Wash ||
                     v.kind == MvEvKind::Spot);
        for (size_t x = 0; page && x < mv_pages_->cues.size(); x++)
            c += mv_pages_->cues[x].ev == e && mv_pages_->cues[x].from <= pos && pos < mv_pages_->cues[x].to;
        return c;
    };
    bool scratch = look.engine;
    int border = -1;
    for (uint16_t e = 0; scratch && border < 0 && e < look.n_events; e++)
        if (look.events[e].kind == MvEvKind::Border && live(e))
            border = e;
    auto field = [&](uint16_t e) {
        const MvEvent& ev = look.events[e];
        bool on = ev.group != MvEvGroup::Ground &&
                  (ev.kind == MvEvKind::Bars || ev.kind == MvEvKind::Fill || ev.kind == MvEvKind::Wash ||
                   ev.kind == MvEvKind::Spot || (ev.kind == MvEvKind::Border && e == border));
        int c = on ? live(e) : 0;
        bool one = ev.kind == MvEvKind::Fill || ev.kind == MvEvKind::Spot;
        return !c ? 0 : one ? c : ev.kind == MvEvKind::Border ? 8 : 4;
    };
    int64_t open = mv_card_open(mv_plan_.get());
    int on = mv_card_on(now),
        flash = mv_plan_ ? mv_open(*mv_plan_, open, pos, mv_walk_.landed, mv_card_in(now), on) * a >> 8 : 0;
    bool card = mv_plan_ && mv_open(*mv_plan_, open, pos, mv_walk_.landed, 256, on) > 0;
    int room = std::min<int>(end - op, Frame::kOps - f.n - tail), under = 0, over = flash > 0;
    for (uint16_t e = 0; scratch && e < look.n_events; e++)
        (look.events[e].group == MvEvGroup::Under ? under : over) += field(e);
    if (scratch && !mv_scratch_)
        mv_scratch_ = std::make_unique<Frame>();
    Frame& t = scratch ? *mv_scratch_ : f;
    int n0 = t.n = f.n;
    uint16_t lop = op, from = op, cap = scratch ? (uint16_t)(op + std::max(0, room - under - over)) : end;
    for (const MvSlot* s : order)
        mv_line_ops(t, *s, pos, now, a, lop, cap, tail);
    for (const MvSlot& s : mv_page_)
        if (s.page >= 0) {
            const MvPage& g = s.pages->look->pages[s.pages->recs[(size_t)s.page].page];
            int64_t in = pos - s.pages->recs[(size_t)s.page].show - s.lag - s.in0;
            bool fade = g.in == MvPass::Fade || g.in == MvPass::BlurFade;
            s.live = -1;
            if (!s.turned.empty() && g.n_keys >= 2) {
                int64_t kt = mv_age(s, mv_time(s), pos, now) - (g.from_reveal ? s.reveal : 0);
                int i = 0;
                while (i + 1 < g.n_keys && g.keys[i + 1].ms <= kt)
                    i++;
                for (size_t v = 0; v < s.turned.size(); v++)
                    if (s.turned[v].turn == g.keys[i].turn && s.turned[v].ready)
                        s.live = (int8_t)v;
            }
            const MvSlot& d = s.live >= 0 ? s.turned[(size_t)s.live] : s;
            mv_line_ops(t, d, pos, now, fade ? a * alpha256(ratio(in, g.in_ms)) >> 8 : a, lop, cap, tail);
        }
    mv_rule_ops(t, pos, a, lop, cap, tail);
    cap = scratch ? (uint16_t)(op + std::max(0, room - under)) : end;
    auto white = [&] {
        if (flash > 0 && lop < cap && t.n < Frame::kOps - tail)
            if (Op* o = t.add(OpKind::Fill, lop++)) {
                o->src = kScreen;
                o->rgb = kMvInk;
                o->a = flash;
            }
    };
    bool late = false;
    int lift = 0, lat = -1, grey = 0;
    auto lifts = [&](const MvEvent& ev, uint16_t e) {
        if (lat >= 0 || !scratch || a < 256 || !paged || ev.at != MvMark::Page || ev.kind != MvEvKind::Fill)
            return false;
        const MvCue* q = nullptr;
        for (const MvCue& c : mv_pages_->cues)
            if (c.ev == e && c.from <= pos && pos < c.to) {
                if (q)
                    return false;
                q = &c;
            }
        uint32_t rgb = mv_art_rgb(ev.rgb, ev.rim, &look);
        if (!q || (rgb >> 16 & 255) != (rgb & 255) || (rgb >> 8 & 255) != (rgb & 255))
            return false;
        for (size_t x = 0; ev.hides && x < mv_pages_->recs.size(); x++)
            if (const MvPageRec& r = mv_pages_->recs[x]; (ev.hides >> r.page & 1) && pos >= r.from && pos < r.to)
                return false;
        fx w = curve((Curve)ev.curve, ratio(pos - q->from, q->fade - q->from));
        lift = std::min(256, fx_mul(256, ev.a + fx_mul(ev.b - ev.a, w)) * a >> 8);
        grey = (int)(rgb & 255);
        lat = t.n;
        return true;
    };
    for (uint16_t e = 0; e < look.n_events; e++) {
        const MvEvent& ev = look.events[e];
        if (ev.group != MvEvGroup::Over)
            continue;
        if (ev.kind == MvEvKind::Flash) {
            late = card;
            if (!card)
                white();
        } else if (ev.kind == MvEvKind::Card) {
            mv_card_ops(t, pos, now, a, lop, cap, tail);
        } else if (!lifts(ev, e)) {
            mv_cue_ops(t, pos, e, a, lop, cap, tail);
        }
    }
    if (late)
        white();
    int used = t.n - n0;
    for (uint16_t e = 0; scratch && e < look.n_events; e++)
        if (look.events[e].group == MvEvGroup::Under) {
            under -= field(e);
            mv_cue_ops(f, pos, e, a, op, (uint16_t)(from + std::max(0, room - used - under)), tail);
        }
    int u0 = f.n;
    for (int i = n0; scratch && i < t.n; i++) {
        f.ops[f.n] = t.ops[i];
        f.ops[f.n++].id += op - from;
    }
    if (lat >= 0 && lift > 0)
        mv_lift_ops(f, u0 + lat - n0, lift, grey);
    op = (uint16_t)(lop + (op - from));
    mv_ops_peak_ = std::max<int>(mv_ops_peak_, op - op0);
    int left = std::min<int>(end - op, Frame::kOps - f.n - tail);
    mv_ops_least_ = mv_ops_least_ < 0 ? left : std::min(mv_ops_least_, left);
}

void Saver::mv_lift_ops(Frame& f, int n, int w, int grey) const
{
    auto up = [&](uint32_t c) {
        uint32_t o = c & 0xFF000000u;
        for (int s = 0; s < 24; s += 8)
            o |= (uint32_t)tone_post((int)(c >> s & 255), w, grey) << s;
        return o;
    };
    for (int i = 0; i < n && i < f.n; i++) {
        Op& o = f.ops[i];
        if (o.kind == OpKind::Quad && (o.layer == kMvGround || o.layer == kMvShot || o.layer == kMvBlur ||
                                       o.layer == kMvBlur + 1 || o.layer == kMvGrey || o.layer == kMvGreyBlur ||
                                       o.layer == kMvGreyBlur + 1)) {
            o.post_a = w;
            o.post_v = grey;
        }
        o.rgb = up(o.rgb);
    }
    f.ground = up(f.ground);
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
    o->xf = mv_frame(at, &f, mv_g_->w);
    o->a = mv_ground_a(now);
    o->blend = Blend::Copy;
    if constexpr (board::kMvSmooth)
        o->sample = Sample::Linear;
    o->part = true;
    o->area = o->sample == Sample::Linear && mv_g_->w > mv_h();
}

}
