#include "bidi.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fribidi.h>
#include <type_traits>

#include "../board/board.h"
#include "../lib/util.h"

namespace fd {

static_assert(std::is_same_v<FriBidiChar, uint32_t> && std::is_same_v<FriBidiCharType, uint32_t> &&
              std::is_same_v<FriBidiLevel, int8_t> && std::is_same_v<FriBidiStrIndex, int>);
static_assert(FRIBIDI_MAJOR_VERSION == 1 && FRIBIDI_MINOR_VERSION == 0 && FRIBIDI_MICRO_VERSION == 16,
              "kBidiStack's run count and run size are FriBidi 1.0.16's");
static_assert(board::kRasterRange >= kBidiStack, "a bidi paragraph at the cut fits the raster range");

uint32_t cp_before(std::string_view s, size_t b)
{
    if (b == 0)
        return 0;
    const char *p = s.data() + b, *e = p;
    do
        p--;
    while (p > s.data() && ((unsigned char)*p & 0xC0) == 0x80);
    return utf8_next(p, e);
}

namespace {

bool thai_letter(uint32_t c) { return thai_of(c) >= 0x0E01 && thai_of(c) <= 0x0E2E; }

size_t thai_base(std::string_view s, size_t p)
{
    uint32_t b = thai_of(cp_before(s, p));
    return b >= 0x0E48 && b <= 0x0E4B ? p - 3 : p;
}

bool thai_led(std::string_view s, size_t p, int letters)
{
    for (int n = 0; n < letters && thai_letter(cp_before(s, p)); n++) {
        p -= 3;
        if (thai_of(cp_before(s, p)) == 0x0E40)
            return true;
    }
    return false;
}

bool thai_open(std::string_view s, size_t p)
{
    p = thai_base(s, p);
    uint32_t b = cp_before(s, p);
    if (b != 0x0E47)
        return thai_of(b) == 0x0E31 || b == 0x0EBB || b == 0x0E37;
    p -= 3;
    return cp_before(s, p) != 0x0E01 || thai_lead(cp_before(s, p - 3));
}

} // namespace

bool thai_held(std::string_view s, size_t p, uint32_t c)
{
    if (!in_range(c, kThaiRange) && !in_range(c, kLaoRange))
        return false;
    uint32_t b = cp_before(s, p);
    if (thai_lead(b) || (thai_tail(c) && b > ' ' && b != 0x3000 && c != b))
        return true;
    size_t q = thai_base(s, p);
    b = cp_before(s, q);
    if (thai_of(c) == 0x0E27)
        return thai_of(b) == 0x0E31 || b == 0x0EBB;
    if (c == 0x0E2D)
        return b == 0x0E37 || thai_led(s, q, 1);
    return ((c == 0x0E22 && b == 0x0E35) || (c == 0x0EAD && b == 0x0EB7)) && thai_led(s, q - 3, 2);
}

bool thai_tied(std::string_view s, size_t p, uint32_t c)
{
    uint32_t t = thai_of(c), b = cp_before(s, p);
    bool sonorant = t == 0x0E07 || t == 0x0E0D || t == 0x0E19 || t == 0x0E21 || t == 0x0E22 || t == 0x0E23 ||
                    t == 0x0E25 || t == 0x0E27;
    return thai_held(s, p, c) || (sonorant && thai_of(b) == 0x0E2B) || (thai_letter(c) && thai_open(s, p)) ||
           (t == 0x0E46 && b > ' ' && b != c);
}

uint32_t bidi_first_strong(std::string_view s, Dir& d)
{
    const char* p = s.data();
    const char* e = p + s.size();
    int iso = 0;
    while (p < e) {
        uint32_t cp = utf8_next(p, e);
        FriBidiCharType t = fribidi_get_bidi_type(cp);
        if (t == FRIBIDI_TYPE_PDI) {
            if (iso > 0)
                iso--;
        } else if (FRIBIDI_IS_ISOLATE(t)) {
            iso++;
        } else if (iso == 0 && FRIBIDI_IS_LETTER(t)) {
            d = FRIBIDI_IS_RTL(t) ? Dir::Rtl : Dir::Ltr;
            return cp;
        }
    }
    d = Dir::Auto;
    return 0;
}

uint32_t bidi_first_rtl(std::string_view s)
{
    const char* p = s.data();
    const char* e = p + s.size();
    while (p < e) {
        uint32_t cp = utf8_next(p, e);
        FriBidiCharType t = fribidi_get_bidi_type(cp);
        if (FRIBIDI_IS_RTL(t) && !bidi_ignorable(cp))
            return cp;
    }
    return 0;
}

bool bidi_ignorable(uint32_t cp)
{
    return cp == 0x061C || cp == 0x034F || cp == 0xFEFF || (cp >= 0x200B && cp <= 0x200F) ||
           (cp >= 0x202A && cp <= 0x202E) || (cp >= 0x2060 && cp <= 0x2064) || (cp >= 0x2066 && cp <= 0x2069) ||
           (cp >= 0xFE00 && cp <= 0xFE0F) || (cp >= 0xE0100 && cp <= 0xE01EF);
}

bool bidi_mark(uint32_t cp) { return fribidi_get_bidi_type(cp) == FRIBIDI_TYPE_NSM; }

bool bidi_plain(std::string_view s, Dir base)
{
    if (base == Dir::Rtl)
        return false;
    const char* p = s.data();
    const char* e = p + s.size();
    while (p < e) {
        if ((unsigned char)*p < 0x80) {
            p++;
            continue;
        }
        uint32_t cp = utf8_next(p, e);
        if (shaped_cp(cp))
            return false;
        FriBidiCharType t = fribidi_get_bidi_type(cp);
        if (FRIBIDI_IS_RTL(t) || t == FRIBIDI_TYPE_AN || bidi_ignorable(cp))
            return false;
    }
    return true;
}

size_t bidi_count(std::string_view s)
{
    size_t n = 0;
    for (const char *p = s.data(), *e = p + s.size(); p < e; n++)
        utf8_next(p, e);
    return n;
}

std::string_view bidi_head(std::string_view s)
{
    if (s.size() <= kBidiParaMax)
        return s;
    const char* p = s.data();
    const char* e = p + s.size();
    size_t at = 0, edge = 0, space = 0;
    while (at <= kBidiParaMax) {
        if (at > 0)
            edge = at;
        if (at > 0 && *p == ' ')
            space = at;
        utf8_next(p, e);
        at = p - s.data();
    }
    return s.substr(0, space ? space : edge);
}

std::vector<std::string_view> bidi_pieces(std::string_view s)
{
    std::vector<std::string_view> out;
    while (s.size() > kBidiParaMax) {
        std::string_view h = bidi_head(s);
        out.push_back(h);
        s.remove_prefix(s[h.size()] == ' ' ? h.size() + 1 : h.size());
    }
    if (out.empty() || !s.empty())
        out.push_back(s);
    return out;
}

bool bidi_para(std::string_view s, Dir base, uint32_t* cp, uint32_t* at, uint32_t* type, int8_t* level, uint8_t& par)
{
    const char* q = s.data();
    const char* e = q + s.size();
    FriBidiStrIndex n = 0;
    while (q < e) {
        at[n] = (uint32_t)(q - s.data());
        cp[n++] = utf8_next(q, e);
    }
    at[n] = (uint32_t)s.size();
    RasterScope scope;
    size_t bn = (size_t)n * sizeof(FriBidiBracketType);
    auto* br = (FriBidiBracketType*)raster_alloc(bn);
    if (n && !br) {
        if (!raster_failed())
            fprintf(stderr, "funeos: bidi scratch %zu B: %s\n", bn, strerror(errno));
        return false;
    }
    fribidi_get_bidi_types(cp, n, type);
    fribidi_get_bracket_types(cp, n, type, br);
    FriBidiParType dir = base == Dir::Rtl ? FRIBIDI_PAR_RTL : base == Dir::Ltr ? FRIBIDI_PAR_LTR : FRIBIDI_PAR_ON;
    bool ok = fribidi_get_par_embedding_levels_ex(type, br, n, &dir, level) != 0;
    raster_free(br);
    if (!ok) {
        if (!raster_failed())
            fprintf(stderr, "funeos: bidi levels: %s\n", strerror(errno));
        return false;
    }
    par = (uint8_t)FRIBIDI_DIR_TO_LEVEL(dir);
    fribidi_shape_mirroring(level, n, cp);
    return true;
}

void bidi_runs(const BidiPara& p, size_t b, size_t e, std::vector<BidiRun>& out, std::vector<int8_t>& lv,
               std::vector<int>& map)
{
    out.clear();
    if (p.cp.empty())
        return;
    auto last = p.at.end() - 1;
    size_t i0 = std::lower_bound(p.at.begin(), last, b) - p.at.begin();
    size_t i1 = std::lower_bound(p.at.begin(), last, e) - p.at.begin();
    if (i1 <= i0)
        return;
    FriBidiStrIndex n = (FriBidiStrIndex)(i1 - i0);
    lv.assign(p.level.begin() + i0, p.level.begin() + i1);
    map.resize((size_t)n);
    for (FriBidiStrIndex i = 0; i < n; i++)
        map[i] = i;
    FriBidiParType dir = p.base & 1 ? FRIBIDI_PAR_RTL : FRIBIDI_PAR_LTR;
    if (!fribidi_reorder_line(0, p.type.data() + i0, n, 0, dir, lv.data(), nullptr, map.data())) {
        out.push_back({p.at[i0], p.at[i1], p.base});
        return;
    }
    for (FriBidiStrIndex v = 0; v < n;) {
        FriBidiLevel l = lv[map[v]];
        int step = l & 1 ? -1 : 1;
        FriBidiStrIndex w = v + 1;
        while (w < n && lv[map[w]] == l && map[w] == map[w - 1] + step)
            w++;
        size_t lo = i0 + std::min(map[v], map[w - 1]), hi = i0 + std::max(map[v], map[w - 1]) + 1;
        out.push_back({p.at[lo], p.at[hi], (uint8_t)l});
        v = w;
    }
}

}
