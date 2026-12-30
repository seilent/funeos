#include "shape.h"

#include <algorithm>
#include <cerrno>
#include <climits>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <memory>
#include <new>
#include <hb.h>
#include <sys/mman.h>

#include "stb_truetype.h"

#include "../board/board.h"
#include "../core/fx.h"
#include "../core/log.h"
#include "../core/prof.h"
#include "../lib/util.h"
#include "../ui/tokens.h"
#include "fontkey.h"
#include "rscratch.h"

namespace fd {

using namespace fontkey;

namespace {

struct Taken {
    void *para = nullptr, *g = nullptr, *grown = nullptr;
    ~Taken()
    {
        raster_free(grown);
        raster_free(g);
        raster_free(para);
    }
};

constexpr size_t kSaverLive = 30;
constexpr size_t kGridRows = (size_t)((tok::canvasH + tok::tileRowPitch - 1) / tok::tileRowPitch) + 1;
constexpr size_t kGridLive = 2 * (size_t)(std::max(tok::gridCols, tok::gridColsLand) >> kFxBits) * kGridRows;
constexpr size_t kLayoutLive = std::max(kGridLive, kSaverLive);

static_assert(kLayoutEntries >= 2 * kLayoutLive, "the index holds this board's live layouts twice");
static_assert(board::kRasterRange >= kLayoutStack, "a layout build at the cut fits the raster range");
static_assert(kLayoutHeads < 32768, "slot links are int16_t");
static_assert(kArabicScript == (uint32_t)HB_SCRIPT_ARABIC, "the Arabic tag is HarfBuzz's");
static_assert(kLayoutPool - page_round(kLayoutHeads * kHeadSlot) >= kLayoutBytes + (kLayoutHolds + 1) * kLayoutCut &&
                  kLayoutPool - page_round(kLayoutHeads * kHeadSlot) >= (2 * kLayoutHolds + 1) * kLayoutCut,
              "the pool's region holds a full index, the holder and a build, and a cut build after a full drop");

int floor_px(int v64) { return v64 >= 0 ? v64 >> 6 : -((-v64 + 63) >> 6); }

int ceil_px(int v64) { return v64 >= 0 ? (v64 + 63) >> 6 : -((-v64) >> 6); }

size_t first_at(const TextLayout& l, size_t byte)
{
    return (size_t)(std::lower_bound(l.g.begin(), l.g.end(), byte,
                                     [](const TextLayout::G& g, size_t b) { return g.byte < b; }) -
                    l.g.begin());
}

enum Orient : uint8_t { kTurn, kUp, kUpOrTurn };

struct OrientRange {
    uint32_t lo, hi;
    Orient o;
};

constexpr OrientRange kOrient[] = {
    {0x00A7, 0x00A7, kUp},       {0x00A9, 0x00A9, kUp},       {0x00AE, 0x00AE, kUp},       {0x00B1, 0x00B1, kUp},
    {0x00BC, 0x00BE, kUp},       {0x00D7, 0x00D7, kUp},       {0x00F7, 0x00F7, kUp},       {0x1100, 0x11FF, kUp},
    {0x2014, 0x2015, kUpOrTurn}, {0x2016, 0x2016, kUp},       {0x2020, 0x2021, kUp},       {0x2025, 0x2026, kUpOrTurn},
    {0x2030, 0x2031, kUp},       {0x203B, 0x203C, kUp},       {0x2042, 0x2042, kUp},       {0x2047, 0x2049, kUp},
    {0x2051, 0x2051, kUp},       {0x221E, 0x221E, kUp},       {0x2460, 0x24FF, kUp},       {0x25A0, 0x2767, kUp},
    {0x2776, 0x2793, kUp},       {0x2B50, 0x2B59, kUp},       {0x2E80, 0x3007, kUp},       {0x3008, 0x3011, kUpOrTurn},
    {0x3012, 0x3013, kUp},       {0x3014, 0x301F, kUpOrTurn}, {0x3020, 0x302F, kUp},       {0x3030, 0x3030, kUpOrTurn},
    {0x3031, 0x309F, kUp},       {0x30A0, 0x30A0, kUpOrTurn}, {0x30A1, 0x30FB, kUp},       {0x30FC, 0x30FC, kUpOrTurn},
    {0x30FD, 0x9FFF, kUp},       {0xA000, 0xA4CF, kUp},       {0xA960, 0xA97F, kUp},       {0xAC00, 0xD7FF, kUp},
    {0xE000, 0xFAFF, kUp},       {0xFE10, 0xFE1F, kUp},       {0xFE30, 0xFE48, kUp},       {0xFE50, 0xFE57, kUp},
    {0xFE59, 0xFE5E, kUpOrTurn}, {0xFE5F, 0xFE6F, kUp},       {0xFF01, 0xFF07, kUp},       {0xFF08, 0xFF09, kUpOrTurn},
    {0xFF0A, 0xFF0C, kUp},       {0xFF0D, 0xFF0D, kUpOrTurn}, {0xFF0E, 0xFF19, kUp},       {0xFF1A, 0xFF1E, kUpOrTurn},
    {0xFF1F, 0xFF3A, kUp},       {0xFF3B, 0xFF3B, kUpOrTurn}, {0xFF3C, 0xFF3C, kUp},       {0xFF3D, 0xFF3D, kUpOrTurn},
    {0xFF3E, 0xFF3E, kUp},       {0xFF3F, 0xFF3F, kUpOrTurn}, {0xFF40, 0xFF5A, kUp},       {0xFF5B, 0xFF60, kUpOrTurn},
    {0xFFE0, 0xFFE2, kUp},       {0xFFE3, 0xFFE3, kUpOrTurn}, {0xFFE4, 0xFFE7, kUp},       {0x1F000, 0x1FAFF, kUp},
    {0x20000, 0x3FFFD, kUp}};

const hb_feature_t kVertFeatures[] = {{HB_TAG('v', 'r', 't', '2'), 1, HB_FEATURE_GLOBAL_START, HB_FEATURE_GLOBAL_END},
                                      {HB_TAG('v', 'k', 'n', 'a'), 1, HB_FEATURE_GLOBAL_START, HB_FEATURE_GLOBAL_END}};
const hb_feature_t kTabularFeatures[] = {
    {HB_TAG('t', 'n', 'u', 'm'), 1, HB_FEATURE_GLOBAL_START, HB_FEATURE_GLOBAL_END},
    {HB_TAG('k', 'e', 'r', 'n'), 0, HB_FEATURE_GLOBAL_START, HB_FEATURE_GLOBAL_END}};

Orient orient(uint32_t c)
{
    const OrientRange* r = std::upper_bound(std::begin(kOrient), std::end(kOrient), c,
                                            [](uint32_t v, const OrientRange& o) { return v < o.lo; });
    return r != std::begin(kOrient) && c <= r[-1].hi ? r[-1].o : kTurn;
}

bool blank(uint32_t c)
{
    return c == ' ' || c == 0xA0 || (c >= 0x2000 && c <= 0x200A) || c == 0x202F || c == 0x205F || c == 0x3000;
}

bool closes(uint32_t c)
{
    switch (c) {
    case ')':
    case ']':
    case '}':
    case ',':
    case '.':
    case '!':
    case '?':
    case ';':
    case ':':
    case 0x2019:
    case 0x201D:
    case 0x2025:
    case 0x2026:
    case 0x22EF:
    case 0x3001:
    case 0x3002:
    case 0x3009:
    case 0x300B:
    case 0x300D:
    case 0x300F:
    case 0x3011:
    case 0x3015:
    case 0x3017:
    case 0x3019:
    case 0x301B:
    case 0x301E:
    case 0x301F:
    case 0xFF01:
    case 0xFF09:
    case 0xFF0C:
    case 0xFF0E:
    case 0xFF1A:
    case 0xFF1B:
    case 0xFF1F:
    case 0xFF3D:
    case 0xFF5D:
    case 0xFF60:
    case 0xFF61:
    case 0xFF63:
    case 0xFF64:
        return true;
    default:
        return false;
    }
}

bool small_kana(uint32_t c)
{
    static constexpr uint32_t k[] = {0x3041, 0x3043, 0x3045, 0x3047, 0x3049, 0x3063, 0x3083, 0x3085,
                                     0x3087, 0x308E, 0x3095, 0x3096, 0x30A1, 0x30A3, 0x30A5, 0x30A7,
                                     0x30A9, 0x30C3, 0x30E3, 0x30E5, 0x30E7, 0x30EE, 0x30F5, 0x30F6};
    return (c >= 0x31F0 && c <= 0x31FF) || (c >= 0xFF67 && c <= 0xFF6F) ||
           std::binary_search(std::begin(k), std::end(k), c);
}

}

bool opens(uint32_t c)
{
    switch (c) {
    case '(':
    case '[':
    case '{':
    case 0x2018:
    case 0x201C:
    case 0x3008:
    case 0x300A:
    case 0x300C:
    case 0x300E:
    case 0x3010:
    case 0x3014:
    case 0x3016:
    case 0x3018:
    case 0x301A:
    case 0x301D:
    case 0xFF08:
    case 0xFF3B:
    case 0xFF5B:
    case 0xFF5F:
    case 0xFF62:
        return true;
    default:
        return false;
    }
}

bool sticks(uint32_t c)
{
    return closes(c) || small_kana(c) || c == 0x30FB || c == 0x30FC || c == 0x3005 || c == 0x303B || c == 0x309D ||
           c == 0x309E || c == 0x30FD || c == 0x30FE || (c >= 0x3099 && c <= 0x309C) || c == 0xFF65 || c == 0xFF70 ||
           c == 0x301C || c == 0xFF5E || c == 0x303C || c == 0x30A0 || c == 0xFF9E || c == 0xFF9F || c == 0x203C ||
           c == 0x203D || (c >= 0x2047 && c <= 0x2049);
}

bool particle_cp(uint32_t c)
{
    return c == 0x304C || c == 0x3067 || c == 0x3068 || c == 0x306B || c == 0x306E || c == 0x306F || c == 0x3078 ||
           c == 0x3082 || c == 0x3084 || c == 0x3092;
}

bool stem_kana(uint32_t c)
{
    return c == 0x3044 || c == 0x304D || c == 0x304E || c == 0x3057 || c == 0x3061 || c == 0x3073 || c == 0x307F ||
           c == 0x308A;
}

bool adjective_cp(uint32_t c)
{
    static constexpr uint32_t k[] = {
        0x4E38, 0x4F4E, 0x539A, 0x53E4, 0x56FA, 0x592A, 0x5BD2, 0x5E7C, 0x5E83, 0x5F31, 0x5F37, 0x6016, 0x60AA,
        0x618E, 0x65E9, 0x6691, 0x6697, 0x6D45, 0x6DE1, 0x6DF1, 0x7121, 0x71B1, 0x72ED, 0x7518, 0x75DB, 0x767D,
        0x77ED, 0x786C, 0x7D30, 0x826F, 0x82E5, 0x82E6, 0x84BC, 0x8584, 0x8CE2, 0x8D64, 0x8EFD, 0x8F9B, 0x8FD1,
        0x901F, 0x9045, 0x9060, 0x9177, 0x91CD, 0x92ED, 0x9577, 0x9752, 0x9AD8, 0x9ED2};
    return std::binary_search(std::begin(k), std::end(k), c);
}

bool helper_cp(uint32_t back, uint32_t prev, uint32_t c, uint32_t next)
{
    if (back == 0x3067 && prev == 0x3082)
        return script_of(c) == Script::Hira && !particle_cp(c) && !(c >= 0x3089 && c <= 0x308D) && c != 0x306D &&
               c != 0x3088 && c != 0x3055;
    if (prev == 0x3066 ? (back == 0x3059 && c == 0x304D) || (c == 0x3044 && next == 0x306D)
                       : prev != 0x3067 || (back != 0x3093 && back != 0x3044))
        return false;
    return c == 0x3042 || c == 0x3044 || c == 0x304A || c == 0x304D || c == 0x304F || c == 0x307B || c == 0x307F ||
           c == 0x3086 || (c == 0x3057 && next == 0x307E);
}

bool noun_cp(uint32_t back, uint32_t prev, uint32_t c, uint32_t next, uint32_t then)
{
    const bool ends = prev == 0x3044 || prev == 0x305F || prev == 0x308B, na = prev == 0x306A;
    if (c == 0x306A && next == 0x306E)
        return prev != 0x3044 && prev != 0x306F && prev != 0x3093 && !na && (then == 0x306B || then == 0x3067);
    if (c == 0x306E)
        return ends && ((next == 0x306B && then != 0x304A) || (next == 0x3067 && then != 0x304D));
    if (c == 0x307E && next == 0x307E)
        return prev == 0x3060 || na ||
               (ends && !(prev == 0x3044 && (script_of(back) == Script::Other || particle_cp(back))));
    if (!ends && !na)
        return false;
    return (c == 0x3053 && next == 0x3068) || (c == 0x3082 && next == 0x306E) ||
           (c == 0x3068 && next == 0x304D &&
            (script_of(then) != Script::Hira || particle_cp(then) || then == 0x304B || then == 0x3055 ||
             then == 0x3060 || then == 0x307E));
}

bool ga_stem_cp(uint32_t c)
{
    return c == 0x6CF3 || c == 0x7126 || c == 0x8EE2 || c == 0x9003 || c == 0x9A12;
}

bool polite_cp(uint32_t c) { return c == 0x304A || c == 0x3054; }

bool prefix_cp(uint32_t before, uint32_t c)
{
    return c == 0x304A || (c == 0x3054 && before != 0x3093 && before != 0x304B && before != 0x307E);
}

uint32_t same_shape(uint32_t c) { return c == 0x2764 ? 0x2665 : 0; }

bool word_cp(uint32_t c) { return !blank(c) && orient(c) == kTurn; }

Script script_of(uint32_t c)
{
    if ((c >= 0x3400 && c <= 0x4DBF) || (c >= 0x4E00 && c <= 0x9FFF) || (c >= 0xF900 && c <= 0xFAFF) ||
        (c >= 0x20000 && c <= 0x3FFFF) || (c >= 0x3005 && c <= 0x3007))
        return Script::Han;
    if (c >= 0x3041 && c <= 0x309F)
        return Script::Hira;
    if ((c >= 0x30A1 && c <= 0x30FF) || (c >= 0x31F0 && c <= 0x31FF) || (c >= 0xFF66 && c <= 0xFF9F))
        return Script::Kata;
    if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
        (c >= 0xC0 && c <= 0x24F && c != 0xD7 && c != 0xF7))
        return Script::Latin;
    return Script::Other;
}

namespace {

bool phrase(Script a, Script b) { return a != Script::Other && b != Script::Other && a != b && b != Script::Hira; }

bool counted(const std::vector<VerticalUnit>& units, size_t k)
{
    auto digit = [](uint32_t c) { return c >= '0' && c <= '9'; };
    auto number = [&](const VerticalUnit& u) {
        return !u.blank && digit(u.c1) && (digit(u.c0) || u.s0 != Script::Latin);
    };
    const VerticalUnit &a = units[k - 1], &b = units[k];
    bool han = b.s0 == Script::Han, ka = b.c0 == 0x304B || b.c0 == 0x30AB || b.c0 == 0x3064;
    return (number(a) && (han || ka)) || ((a.c1 == 0x30F5 || a.c1 == 0x30F6) && han) ||
           (k > 1 && number(units[k - 2]) && (a.c1 == 0x304B || a.c1 == 0x30AB) && b.c0 == 0x6708);
}

int column_break(const std::vector<VerticalUnit>& units, size_t k, int inked)
{
    const VerticalUnit &a = units[k - 1], &b = units[k];
    if ((!b.blank && (sticks(b.c0) || b.c0 == 0x3092 || b.c0 == 0x3093 || b.c0 == 0x30F3)) ||
        (!a.blank && opens(a.c1)))
        return -1;
    if (a.blank || b.blank || closes(a.c1) || opens(b.c0))
        return 0;
    Script back = k > 1 && !units[k - 2].blank ? units[k - 2].s1 : Script::Other;
    if (counted(units, k))
        return 9;
    if (polite_cp(a.c1) && (b.s0 == Script::Han || b.s0 == Script::Kata))
        return 8;
    const uint32_t before = k > 1 && !units[k - 2].blank ? units[k - 2].c1 : 0;
    auto letter = [&](size_t i) { return i < units.size() && !units[i].blank ? units[i].c0 : 0; };
    if (phrase(a.s1, b.s0))
        return b.s0 == Script::Han && back == Script::Han && stem_kana(a.c1) &&
                       !(a.c1 == 0x3044 && adjective_cp(before))
                   ? 5
                   : 2;
    bool kana = a.s1 == Script::Hira;
    if (kana && b.c0 >= 0x3089 && b.c0 <= 0x308D)
        return 8;
    if (a.c1 == 0x3092)
        return 2;
    if ((kana || b.c0 == 0x306A) && noun_cp(before, a.c1, b.c0, letter(k + 1), letter(k + 2)))
        return 5;
    if (kana && particle_cp(b.c0))
        return 10;
    if (b.s0 != Script::Hira)
        return 8;
    if (particle_cp(a.c1) && a.c1 != 0x3084 && back != Script::Hira && back != Script::Other) {
        bool verb = b.c0 == 0x3055 || b.c0 == 0x3057 || b.c0 == 0x3059 || b.c0 == 0x305B || b.c0 == 0x305D;
        return verb && (a.c1 == 0x3068 || (a.c1 == 0x304C && ga_stem_cp(before))) ? 8 : 2;
    }
    if ((a.c1 == 0x3066 && inked >= 3 && b.c0 != 0x304F && b.c0 != 0x305F && b.c0 != 0x306A &&
         !(before == 0x3059 && b.c0 == 0x304D) && !(b.c0 == 0x3044 && letter(k + 1) == 0x306D)) ||
        (inked >= 2 && helper_cp(before, a.c1, b.c0, letter(k + 1))))
        return 3;
    return 8;
}

bool starts(std::u32string_view pairs, uint32_t c, uint32_t next)
{
    for (size_t i = 0; i < pairs.size(); i += 2)
        if (c == pairs[i] && next == pairs[i + 1])
            return true;
    return false;
}

bool splits_word(const std::vector<VerticalUnit>& units, size_t k, int kind)
{
    constexpr std::u32string_view kWord =
        U"\u3082\u3046\u3082\u3063\u3082\u3057\u306F\u3084\u306F\u306A"
        U"\u306F\u3058\u3068\u3066\u3067\u3082";
    const VerticalUnit &a = units[k - 1], &b = units[k];
    auto letter = [&](size_t i) { return i < units.size() && !units[i].blank ? units[i].c0 : 0; };
    auto after = [&](std::u32string_view kana) { return kana.find((char32_t)a.c1) != kana.npos; };
    const uint32_t next = letter(k + 1), before = k > 1 ? letter(k - 2) : 0;
    if ((kind == 8 && a.c1 == 0x3063) || (kind == 5 && b.s0 == Script::Han))
        return true;
    if ((b.c0 == 0x3066 && next != 0x306E && next != 0x304C && next != 0x3093 &&
         after(U"\u3057\u3063\u3044\u304D\u3051\u3052\u3048\u305B\u3058\u306D\u3079\u3081\u308C")) ||
        (b.c0 == 0x305B && after(U"\u3055")) ||
        (b.c0 == 0x304B && next == 0x3063 && letter(k + 2) == 0x305F && after(U"\u305F\u306A\u3057")))
        return true;
    if (kind == 8 && a.c1 == 0x304A && before == 0x306A && b.s0 != Script::Hira && k > 2 &&
        (letter(k - 3) == 0x3082 || letter(k - 3) == 0x4ECA))
        return false;
    if (kind == 8 && a.c1 == 0x3054 && b.s0 != Script::Hira && !prefix_cp(before, a.c1))
        return false;
    if (kind == 8 && a.s1 == Script::Latin && b.s0 == Script::Hira)
        return particle_cp(b.c0) && b.c0 != 0x3084 && !starts(kWord, b.c0, next);
    if (kind != 8 || a.s1 != Script::Hira || b.s0 != Script::Hira)
        return kind > 8 || (kind == 8 && a.s1 != Script::Other);
    return (b.c0 >= 0x3089 && b.c0 <= 0x308D) || (b.c0 == 0x305A && next != 0x3063) ||
           ((b.c0 == 0x3044 || b.c0 == 0x305F) && next != 0x30FC && script_of(next) != Script::Hira) ||
           (a.c1 == 0x3057 && script_of(before) == Script::Han && b.c0 == 0x307F && next != 0x3093 && next != 0x3064);
}

bool noun_end(const std::vector<VerticalUnit>& units, size_t k, int kind)
{
    const VerticalUnit &a = units[k - 1], &b = units[k];
    if (b.s0 == Script::Han && kind == 5)
        return true;
    if (a.s1 != Script::Han || k < 2 || units[k - 2].blank)
        return false;
    const uint32_t next = k + 1 < units.size() && !units[k + 1].blank ? units[k + 1].c0 : 0;
    const bool two = units[k - 2].s1 == Script::Han, polite = polite_cp(units[k - 2].c1);
    if (b.s0 == Script::Han)
        return polite || (b.c0 == 0x898B && script_of(next) == Script::Han) ||
               (two && a.c1 != 0x898B && script_of(next) == Script::Hira && !particle_cp(next) &&
                next != 0x3060 && next != 0x306A && next != 0x3055 && next != 0x3093);
    constexpr std::u32string_view kAfter =
        U"\u3055\u3048\u3055\u305B\u3055\u308C\u3057\u304B\u3057\u305F"
        U"\u3057\u3066\u3057\u306A\u3057\u307E\u3057\u3088\u3059\u308B"
        U"\u3059\u308C\u307E\u3067\u304B\u3089\u304B\u306A\u304B\u3082"
        U"\u3089\u3057\u307F\u305F\u3070\u304B\u304F\u3089\u3058\u3083"
        U"\u307B\u3069\u3044\u3064\u3053\u3053\u305D\u3070\u3072\u3068"
        U"\u3075\u305F\u304D\u307F\u305F\u3060\u3088\u308A";
    return (two || polite) && (b.c0 == 0x3060 || b.c0 == 0x306A || starts(kAfter, b.c0, next));
}

std::vector<size_t> column_ends(const std::vector<VerticalUnit>& units, int track64, int em, int max64, int pitch64,
                                const ColumnFit& fit)
{
    struct Step {
        int64_t cost = -1, len = 0;
        size_t to = 0;
    };
    size_t n = units.size();
    std::vector<size_t> best;
    std::vector<int64_t> best_len;
    int64_t least = -1;
    const int64_t tall[3] = {(int64_t)em * 28 / 5, (int64_t)em * 27 / 4, (int64_t)em * 79 / 10},
                  cap[3] = {max64, (int64_t)em * 34 / 5, fit.long64};
    for (int cols = 1; cols <= fit.most; cols++) {
        int64_t wide = em + (int64_t)(cols - 1) * pitch64, high = 0;
        for (int c = 0; c < 3; c++)
            if (tall[c] * tall[c] + wide * wide <= (int64_t)fit.across64 * fit.across64)
                high = cap[c];
        if (high <= 0)
            continue;
        std::vector<Step> at((size_t)(cols + 1) * (n + 1));
        at[n].cost = 0;
        for (size_t left = 1; left <= (size_t)cols; left++)
            for (size_t a = 0; a < n; a++) {
                Step& s = at[left * (n + 1) + a];
                int64_t len = 0, gap = 0;
                int inked = 0, holes = 0, open = 0;
                for (size_t k = a; k < n; k++) {
                    const VerticalUnit& u = units[k];
                    if (u.blank && inked) {
                        gap += u.len + track64;
                        open++;
                    } else if (!u.blank) {
                        len += gap + u.len + (inked ? track64 : 0);
                        holes += open;
                        gap = open = 0;
                        inked++;
                    }
                    if (len > high)
                        break;
                    const Step& next = at[(left - 1) * (n + 1) + k + 1];
                    int cut = k + 1 < n ? column_break(units, k + 1, inked) : 0;
                    if (!inked || next.cost < 0 || cut < 0)
                        continue;
                    bool lone = inked == 1 && cut > 0 && u.s1 == Script::Hira;
                    int64_t cost = next.cost + em + len * len * 10 / ((int64_t)em * 57) +
                                   (int64_t)em * (cut + 4 * holes + (len > max64 ? 2 : 0) + (lone ? 2 : 0));
                    if (s.cost < 0 || cost < s.cost || (cost == s.cost && len > s.len))
                        s = {cost, len, k + 1};
                }
            }
        std::vector<size_t> ends;
        std::vector<int64_t> lens;
        int64_t cost = at[(size_t)cols * (n + 1)].cost;
        for (size_t left = (size_t)cols, a = 0; cost >= 0 && left > 0; left--) {
            const Step& s = at[left * (n + 1) + a];
            ends.push_back(a = s.to);
            lens.push_back(s.len);
        }
        if (cost >= 0 && (least < 0 || cost < least || (cost == least && lens > best_len))) {
            least = cost;
            best = std::move(ends);
            best_len = std::move(lens);
        }
    }
    return best;
}

}

bool vertical_text(std::string_view s)
{
    bool cjk = false;
    for (const char *p = s.data(), *e = p + s.size(); p < e;) {
        uint32_t c = utf8_next(p, e);
        if ((c >= 0x1100 && c <= 0x11FF) || (c >= 0x3130 && c <= 0x318F) || (c >= 0xAC00 && c <= 0xD7AF))
            return false;
        Script k = script_of(c);
        cjk = cjk || k == Script::Han || k == Script::Hira || k == Script::Kata;
    }
    return cjk && !bidi_first_rtl(s);
}

FitPool::FitPool(size_t slots, size_t slot_bytes, size_t bytes)
{
    size_t slab = page_round(slots * slot_bytes);
    void* p = mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (p == MAP_FAILED) {
        fprintf(stderr, "funeos: layout pool: %s\n", strerror(errno));
        return;
    }
    base_ = (unsigned char*)p;
    arr_ = base_ + slab;
    map_ = bytes;
    slots_ = (uint32_t)slots;
    slot_ = (uint32_t)slot_bytes;
    cap_ = (uint32_t)(bytes - slab);
    low_ = cap_;
    high_ = kHead;
    free_ = 0;
    asan_hide(base_, map_);
    put(0, {cap_, kNone});
}

FitPool::~FitPool()
{
    if (!base_)
        return;
    asan_show(base_, map_);
    munmap(base_, map_);
}

FitPool::Head FitPool::get(uint32_t o) const
{
    Head h;
    asan_show(arr_ + o, kHead);
    memcpy(&h, arr_ + o, kHead);
    asan_hide(arr_ + o, kHead);
    return h;
}

void FitPool::put(uint32_t o, Head h)
{
    asan_show(arr_ + o, kHead);
    memcpy(arr_ + o, &h, kHead);
    asan_hide(arr_ + o, kHead);
}

void FitPool::link(uint32_t prev, uint32_t next)
{
    if (prev == kNone)
        free_ = next;
    else
        put(prev, {get(prev).size, next});
}

void* FitPool::head()
{
    uint32_t i;
    if (free_slot_ != kNone) {
        i = free_slot_;
        asan_show(base_ + (size_t)i * slot_, slot_);
        memcpy(&free_slot_, base_ + (size_t)i * slot_, sizeof free_slot_);
    } else if (fresh_ < slots_) {
        i = fresh_++;
        asan_show(base_ + (size_t)i * slot_, slot_);
    } else {
        return nullptr;
    }
    heads_++;
    return base_ + (size_t)i * slot_;
}

void FitPool::give_head(void* p)
{
    memcpy(p, &free_slot_, sizeof free_slot_);
    asan_hide(p, slot_);
    free_slot_ = (uint32_t)(((unsigned char*)p - base_) / slot_);
    heads_--;
}

void* FitPool::fit(uint32_t w)
{
    bool big = w > kBig;
    uint32_t prev = kNone, pick = kNone, pick_prev = kNone, steps = 0;
    for (uint32_t o = free_; o != kNone;) {
        Head h = get(o);
        steps++;
        if (h.size >= w) {
            pick = o;
            pick_prev = prev;
            if (!big)
                break;
        }
        prev = o;
        o = h.tag;
    }
    walk_ = std::max(walk_, steps);
    if (pick == kNone)
        return nullptr;
    Head h = get(pick);
    uint32_t o = pick;
    if (h.size - w >= kMin && big) {
        put(pick, {h.size - w, h.tag});
        o = pick + h.size - w;
    } else if (h.size - w >= kMin) {
        put(pick + w, {h.size - w, h.tag});
        link(pick_prev, pick + w);
        high_ = std::max(high_, pick + w + kHead);
    } else {
        link(pick_prev, h.tag);
        w = h.size;
    }
    put(o, {w, kNoOwner});
    used_ += w;
    if (big)
        low_ = std::min(low_, o);
    else
        high_ = std::max(high_, o + w);
    asan_show(arr_ + o + kHead, w - kHead);
    return arr_ + o + kHead;
}

void FitPool::release(uint32_t o)
{
    uint32_t size = get(o).size, prev = kNone, next = free_, steps = 0;
    used_ -= size;
    asan_hide(arr_ + o + kHead, size - kHead);
    while (next != kNone && next < o) {
        steps++;
        prev = next;
        next = get(next).tag;
    }
    walk_ = std::max(walk_, steps);
    if (next != kNone && o + size == next) {
        Head n = get(next);
        size += n.size;
        next = n.tag;
    }
    if (prev != kNone) {
        Head p = get(prev);
        if (prev + p.size == o) {
            put(prev, {p.size + size, next});
            return;
        }
    }
    put(o, {size, next});
    link(prev, o);
}

uint32_t FitPool::neighbor() const
{
    uint32_t best = kNone, best_size = 0, best_from = 0, from = 0;
    for (uint32_t o = free_; o != kNone;) {
        Head h = get(o);
        if (best == kNone || h.size > best_size) {
            best = o;
            best_size = h.size;
            best_from = from;
        }
        from = o + h.size;
        o = h.tag;
    }
    if (best == kNone)
        return kNoOwner;
    uint32_t end = best + best_size, before = kNone;
    if (end < cap_) {
        uint32_t tag = get(end).tag;
        if (tag != kNoOwner)
            return tag;
    }
    for (uint32_t o = best_from; o < best; o += get(o).size)
        before = o;
    return before == kNone ? kNoOwner : get(before).tag;
}

void* FitPool::take(size_t n)
{
    uint32_t w = need(n);
    while (arr_ && w <= cap_) {
        if (void* p = fit(w))
            return p;
        if (!drop_ || !drop_(ctx_, neighbor()))
            break;
        drops_++;
    }
    over_++;
    return nullptr;
}

void FitPool::give(void* p) { release(off(p)); }

void FitPool::own(void* p, uint32_t owner)
{
    uint32_t o = off(p);
    put(o, {get(o).size, owner});
}

size_t FitPool::size_of(const void* p) const { return get(off(p)).size; }

TextLayout::~TextLayout()
{
    if (block_)
        pool_->give(block_);
}

size_t TextLayout::bytes() const { return kHeadSlot + bytes_; }

std::vector<RangedFace> ranged_faces(const std::string& dir)
{
    return {
        {dir + "/NotoSansArabic-Light.ttf",
         {{0x0600, 0x06FF}, {0x0750, 0x077F}, {0x0870, 0x08FF}, {0xFB50, 0xFDFF}, {0xFE70, 0xFEFF}, {0x10EFD, 0x10EFF}},
         (uint32_t)HB_SCRIPT_ARABIC,
         true},
        {dir + "/NotoSansHebrew-Light.ttf", {{0x0590, 0x05FF}, {0xFB1D, 0xFB4F}}, (uint32_t)HB_SCRIPT_HEBREW, false},
        {dir + "/NotoSansThai-Light.ttf", {kThaiRange}, (uint32_t)HB_SCRIPT_THAI, false, weight_bit(Weight::Light)},
        {dir + "/NotoSansThai-Regular.ttf",
         {kThaiRange},
         (uint32_t)HB_SCRIPT_THAI,
         false,
         (uint16_t)(kAllWeights & ~weight_bit(Weight::Light))},
        {dir + "/NotoSansDevanagari-Regular.ttf", {kDevaRange}, (uint32_t)HB_SCRIPT_DEVANAGARI, true},
        {dir + "/NotoSansLao-Regular.ttf", {kLaoRange}, (uint32_t)HB_SCRIPT_LAO, false},
    };
}

hb_font_t* Fonts::hb(Face& f)
{
    if (!f.hfont) {
        f.blob = hb_blob_create((const char*)f.map, (unsigned)f.len, HB_MEMORY_MODE_READONLY, nullptr, nullptr);
        f.hface = hb_face_create(f.blob, 0);
        f.hfont = hb_font_create(f.hface);
        hb_made_++;
    }
    if (!hb_buf_) {
        hb_buf_ = hb_buffer_create();
        if (!hb_buffer_allocation_successful(hb_buf_)) {
            hb_buffer_destroy(hb_buf_);
            hb_buf_ = nullptr;
        }
    }
    return f.hfont;
}

void Fonts::drop_hb()
{
    for (Face& f : fall_) {
        if (f.hfont)
            hb_font_destroy(f.hfont);
        if (f.hface)
            hb_face_destroy(f.hface);
        if (f.blob)
            hb_blob_destroy(f.blob);
        f.hfont = nullptr;
        f.hface = nullptr;
        f.blob = nullptr;
    }
    if (hb_buf_)
        hb_buffer_destroy(hb_buf_);
    hb_buf_ = nullptr;
}

std::shared_ptr<const TextLayout> Fonts::lay(const TextStyle& st, std::string_view s, Dir d, bool ready)
{
    layouts_++;
    uint32_t tails = raster_own_tails();
    std::shared_ptr<const TextLayout> l = lay_build(st, s, d, ready);
    lay_tails_ += raster_own_tails() - tails;
    return l;
}

std::shared_ptr<const TextLayout> Fonts::lay_build(const TextStyle& st, std::string_view s, Dir d, bool ready)
{
    size_t n = bidi_count(s), len = s.size();
    LayoutCut cut = layout_cut(n, len);
    RasterScope scope;
    Taken t;
    auto scratch = [](size_t bytes) {
        if (!raster_failed())
            fprintf(stderr, "funeos: layout scratch %zu B: %s\n", bytes, strerror(errno));
    };
    auto* para = (unsigned char*)(t.para = raster_alloc(cut.g));
    if (!para) {
        scratch(cut.g);
        return none_;
    }
    char* text = (char*)para + cut.text;
    std::copy(s.begin(), s.end(), text);
    text[len] = 0;
    auto* cp = (uint32_t*)para;
    auto* at = (uint32_t*)(para + cut.at);
    auto* level = (int8_t*)(para + cut.level);
    uint8_t base = 0;
    if (!bidi_para(std::string_view(text, len), d, cp, at, (uint32_t*)(para + cut.type), level, base))
        return none_;
    size_t room = n, ng = 0;
    auto* g = (TextLayout::G*)(t.g = raster_alloc(room * sizeof(TextLayout::G)));
    if (room && !g) {
        scratch(room * sizeof(TextLayout::G));
        return none_;
    }
    auto fits = [&](size_t k) {
        if (ng + k > room && room < len) {
            t.grown = raster_alloc(len * sizeof(TextLayout::G));
            if (!t.grown) {
                scratch(len * sizeof(TextLayout::G));
                return false;
            }
            std::uninitialized_copy(g, g + ng, (TextLayout::G*)t.grown);
            g = (TextLayout::G*)t.grown;
            room = len;
        }
        if (ng + k <= room)
            return true;
        fprintf(stderr, "funeos: layout %zu glyphs over %zu\n", ng + k, len);
        return false;
    };
    bool complete = true;
    auto pick = [&](size_t i, int& fi, int& gid) {
        uint32_t c = apply_case(cp[i], st.tcase);
        bool ok = ready ? resolve_ready(st.weight, c, fi, gid, true, st.saver, st.serif)
                        : resolve(st.weight, c, fi, gid, true, st.saver, st.serif);
        if (!ok && (ready || band_))
            complete = false;
        return ok || (!ready && !band_);
    };
    size_t i = 0;
    int prev_face = -1;
    uint32_t prev_cp = 0;
    while (i < n) {
        int fi, gid;
        if (bidi_ignorable(cp[i]) || !pick(i, fi, gid) || fi < 0) {
            i++;
            continue;
        }
        Face& f = face(fi);
        if (!f.ranged && !st.tabular) {
            uint32_t c = apply_case(cp[i], st.tcase);
            const char* next = text + at[i + 1];
            const char* r = next;
            bool over = voiced(fi, prev_face, prev_cp, c, r, gid);
            int adv, lsb;
            stbtt_GetGlyphHMetrics(f.info, gid, &adv, &lsb);
            if (!fits(1))
                return none_;
            new (g + ng) TextLayout::G{(uint16_t)fi, (uint8_t)level[i], (uint32_t)gid, over ? g[ng - 1].byte : at[i],
                                       over ? 0 : adv, 0, 0};
            ng++;
            prev_face = fi;
            prev_cp = c;
            i += r == next ? 1 : 2;
            continue;
        }
        prev_face = -1;
        size_t j = i + 1;
        while (j < n) {
            int fj, gj;
            if (!bidi_ignorable(cp[j]) &&
                (level[j] != level[i] || (f.ranged && !in_ranges(f, cp[j])) || !pick(j, fj, gj) || fj != fi))
                break;
            j++;
        }
        uint8_t lv = (uint8_t)level[i];
        size_t b = at[i], e = at[j];
        hb_font_t* font = hb(f);
        if (!hb_buf_) {
            complete = false;
            i = j;
            continue;
        }
        hb_buffer_clear_contents(hb_buf_);
        hb_buffer_set_direction(hb_buf_, lv & 1 ? HB_DIRECTION_RTL : HB_DIRECTION_LTR);
        hb_buffer_set_script(hb_buf_, (hb_script_t)f.script);
        unsigned flags = HB_BUFFER_FLAG_REMOVE_DEFAULT_IGNORABLES;
        if (b == 0)
            flags |= HB_BUFFER_FLAG_BOT;
        if (e == len)
            flags |= HB_BUFFER_FLAG_EOT;
        hb_buffer_set_flags(hb_buf_, (hb_buffer_flags_t)flags);
        hb_buffer_add_utf8(hb_buf_, text, (int)len, (unsigned)b, (int)(e - b));
        if (st.tabular)
            hb_shape(font, hb_buf_, kTabularFeatures, (unsigned)std::size(kTabularFeatures));
        else
            hb_shape(font, hb_buf_, nullptr, 0);
        if (!hb_buffer_allocation_successful(hb_buf_)) {
            complete = false;
            i = j;
            continue;
        }
        unsigned gn = 0;
        hb_glyph_info_t* gi = hb_buffer_get_glyph_infos(hb_buf_, &gn);
        hb_glyph_position_t* gp = hb_buffer_get_glyph_positions(hb_buf_, &gn);
        if (!fits(gn))
            return none_;
        size_t at0 = ng;
        for (unsigned k = 0; k < gn; k++, ng++)
            new (g + ng) TextLayout::G{(uint16_t)fi, lv, gi[k].codepoint, gi[k].cluster, gp[k].x_advance,
                                       gp[k].x_offset, gp[k].y_offset};
        if (lv & 1)
            std::reverse(g + at0, g + ng);
        i = j;
    }
    if (!pool_.head_free()) {
        fprintf(stderr, "funeos: layout heads %zu in use\n", kLayoutHeads);
        return none_;
    }
    size_t w = cut.g + ng * sizeof(TextLayout::G);
    auto* block = (unsigned char*)pool_.take(w);
    if (!block) {
        fprintf(stderr, "funeos: layout pool %zu B over %u B\n", w, pool_.use().cap);
        return none_;
    }
    memcpy(block, para, cut.text + len + 1);
    std::uninitialized_copy(g, g + ng, (TextLayout::G*)(block + cut.g));
    std::shared_ptr<TextLayout> l = std::allocate_shared<TextLayout>(FitAlloc<TextLayout>(&pool_), &pool_);
    l->text = std::string_view((const char*)block + cut.text, len);
    l->para.cp = {(const uint32_t*)block, n};
    l->para.at = {(const uint32_t*)(block + cut.at), n + 1};
    l->para.type = {(const uint32_t*)(block + cut.type), n};
    l->para.level = {(const int8_t*)(block + cut.level), n};
    l->para.base = base;
    l->g = {(const TextLayout::G*)(block + cut.g), ng};
    l->complete = complete;
    l->block_ = block;
    l->bytes_ = pool_.size_of(block);
    return l;
}

std::shared_ptr<const TextLayout> Fonts::find_layout(const TextStyle& st, std::string_view s, Dir d, bool ready, int keep)
{
    s = bidi_head(s);
    uint64_t h = hash64(s, (uint64_t)st.weight | (uint64_t)st.tcase << 8 | (uint64_t)d << 16 |
                               (uint64_t)st.saver << 24 | (uint64_t)st.serif << 25 | (uint64_t)st.tabular << 26);
    for (int16_t i = lay_head_[h % kLayoutBuckets]; i >= 0; i = lay_[i].chain) {
        const Layout& e = lay_[i];
        if (e.h == h && e.weight == st.weight && e.tcase == st.tcase && e.dir == d && e.saver == st.saver &&
            e.serif == st.serif && e.tabular == st.tabular && e.l->text == s) {
            if (keep == 1) {
                lru_unlink(i);
                lru_link(i, true);
            }
            return e.l;
        }
    }
    std::shared_ptr<const TextLayout> l = lay(st, s, d, ready);
    FitPool::Use u = pool_.use();
    if (u.high > pool_high_ || u.low < pool_low_) {
        pool_high_ = u.high;
        pool_low_ = u.low;
        log_info("text: pool high %u B low %u B of %u B, used %u B, heads %u of %zu, walk %u, drops %u, over %u, lay "
                 "tails %u\n",
                 u.high, u.low, u.cap, u.used, u.heads, kLayoutHeads, u.walk, u.drops, u.over, lay_tails_);
    }
    if (keep == 0 || !l->complete)
        return l;
    if (lay_free_ < 0)
        lru_drop(lru_last_);
    int16_t i = lay_free_;
    Layout& e = lay_[i];
    lay_free_ = e.next;
    e.l = l;
    e.h = h;
    e.bytes = l->bytes();
    e.weight = st.weight;
    e.tcase = st.tcase;
    e.dir = d;
    e.saver = st.saver;
    e.serif = st.serif;
    e.tabular = st.tabular;
    lru_link(i, keep == 1);
    e.chain = lay_head_[h % kLayoutBuckets];
    lay_head_[h % kLayoutBuckets] = i;
    pool_.own(l->block_, (uint32_t)i);
    lru_bytes_ += e.bytes;
    lru_n_++;
    while (lru_bytes_ > kLayoutBytes && lru_n_ > 1)
        lru_drop(lru_last_ != i ? lru_last_ : lay_[lru_last_].prev);
    if (lru_bytes_ > lru_high_) {
        lru_high_ = lru_bytes_;
        log_info("text: lru %zu entries, %zu bytes\n", lru_n_, lru_bytes_);
    }
    return l;
}

void Fonts::lru_link(int16_t i, bool front)
{
    Layout& e = lay_[i];
    if (front) {
        e.prev = -1;
        e.next = lru_first_;
        (lru_first_ >= 0 ? lay_[lru_first_].prev : lru_last_) = i;
        lru_first_ = i;
    } else {
        e.next = -1;
        e.prev = lru_last_;
        (lru_last_ >= 0 ? lay_[lru_last_].next : lru_first_) = i;
        lru_last_ = i;
    }
}

void Fonts::lru_unlink(int16_t i)
{
    Layout& e = lay_[i];
    (e.prev >= 0 ? lay_[e.prev].next : lru_first_) = e.next;
    (e.next >= 0 ? lay_[e.next].prev : lru_last_) = e.prev;
}

void Fonts::lru_drop(int16_t i)
{
    Layout& e = lay_[i];
    lru_unlink(i);
    int16_t* c = &lay_head_[e.h % kLayoutBuckets];
    while (*c != i)
        c = &lay_[*c].chain;
    *c = e.chain;
    pool_.own(e.l->block_, FitPool::kNoOwner);
    lru_bytes_ -= e.bytes;
    lru_n_--;
    e.l.reset();
    e.next = lay_free_;
    lay_free_ = i;
}

bool Fonts::pool_drop(void* f, uint32_t owner)
{
    Fonts& t = *static_cast<Fonts*>(f);
    if (!t.lru_n_)
        return false;
    bool alone = owner < kLayoutEntries && t.lay_[owner].l && t.lay_[owner].l.use_count() == 1;
    t.lru_drop(alone ? (int16_t)owner : t.lru_last_);
    return true;
}

std::shared_ptr<const TextLayout> Fonts::layout(const TextStyle& st, std::string_view s, Dir d, int keep)
{
    return find_layout(st, s, d, false, keep);
}

void Fonts::visual_order(const TextLayout& l, size_t b, size_t e)
{
    order_.clear();
    bidi_runs(l.para, b, e, bidi_out_, bidi_lv_, bidi_map_);
    for (const BidiRun& br : bidi_out_) {
        size_t lo = first_at(l, br.b), hi = first_at(l, br.e);
        if (br.level & 1)
            for (size_t k = hi; k > lo; k--)
                order_.push_back((int)k - 1);
        else
            for (size_t k = lo; k < hi; k++)
                order_.push_back((int)k);
    }
}

int Fonts::line_adv(Face& f, int px, int gid, int adv)
{
    int bx[4], u = upem_at(f, px);
    if (!headline(f) || adv <= 0 || !table_box(f, gid, bx) || bx[2] <= adv ||
        rpx64(adv, px, u) <= scale64(bx[2], px, u))
        return adv;
    return (scale64(bx[2], px, u) >> 6) * u / px;
}

int Fonts::place(const TextStyle& st, const TextLayout& l, const std::vector<int>& order,
                 std::vector<std::pair<int, int>>& at, std::vector<std::pair<int, int>>* starts)
{
    at.resize(order.size());
    if (starts)
        starts->resize(order.size());
    if (order.empty())
        return 0;
    auto span = std::minmax_element(order.begin(), order.end());
    size_t lo = (size_t)*span.first, hi = (size_t)*span.second;
    unit_.assign(hi - lo + 1, 0);
    for (size_t i = lo + 1; i <= hi; i++)
        unit_[i - lo] = l.g[i].byte == l.g[i - 1].byte || l.g[i].adv == 0 ? unit_[i - 1 - lo] : unit_[i - 1 - lo] + 1;
    int pen = 0, track = 0, kern_gid = 0;
    bool caps = st.tcase == Case::Upper;
    Caps c = caps_of(st);
    for (size_t k = 0; k < order.size(); k++) {
        const TextLayout::G& g = l.g[(size_t)order[k]];
        Face& f = face(g.face);
        int u = upem_at(f, st.px);
        bool over = false;
        if (k > 0) {
            const TextLayout::G& q = l.g[(size_t)order[k - 1]];
            over = !f.ranged && !st.tabular && g.adv == 0 && g.byte == q.byte && g.face == q.face &&
                   order[k] == order[k - 1] + 1;
            if (unit_[(size_t)order[k] - lo] != unit_[(size_t)order[k - 1] - lo] && !(f.joined && q.face == g.face))
                track += st.track64;
            if (!over && !f.ranged && owner_of(q.face) == owner_of(g.face) && !(g.level & 1) &&
                order[k] == order[k - 1] + 1)
                pen += scale64(stbtt_GetGlyphKernAdvance(f.info, kern_gid, (int)g.gid), st.px, u);
        }
        if (caps && !over) {
            bool step = true;
            int kern = 0;
            if (k > 0) {
                const TextLayout::G& q = l.g[(size_t)order[k - 1]];
                step = unit_[(size_t)order[k] - lo] != unit_[(size_t)order[k - 1] - lo] &&
                       !(f.joined && q.face == g.face);
                if (!f.ranged && !(g.level & 1) && order[k] == order[k - 1] + 1)
                    kern = caps_kern(c, g.face, (int)g.gid);
            }
            int x = caps_at(st, c, g.face, (int)g.gid, line_adv(f, c.lay, (int)g.gid, g.adv), kern, step);
            if (starts)
                (*starts)[k] = {x, 0};
            at[k] = {x, g.adv ? caps_x64(st, c, (c.adv + 32) >> 6) - x : 0};
            continue;
        }
        int adv = scale64(g.adv, st.px, u), x = pen + track;
        if (starts)
            (*starts)[k] = {pen, track};
        if (over) {
            int a, lsb;
            stbtt_GetGlyphHMetrics(f.info, (int)g.gid, &a, &lsb);
            adv = u != f.upem_raw ? rpx64(a, st.px, u) : scale64(a, st.px, u);
            x = at[k - 1].first + at[k - 1].second - adv;
        } else if (f.ranged) {
            pen = round64(pen);
            adv = rpx64(line_adv(f, st.px, (int)g.gid, g.adv), st.px, u);
            x = pen + round64(track);
        } else if (u != f.upem_raw) {
            pen = round64(pen + track) - track;
            adv = rpx64(g.adv, st.px, u);
            x = pen + track;
        }
        if (!over && f.ranged) {
            c.face = -1;
        } else if (!over) {
            int to = mark_at(st, c, g.face, (int)g.gid, g.adv, x);
            pen += to - x;
            x = to;
            if (starts)
                (*starts)[k].first = pen;
        }
        at[k] = {x, adv};
        if (!over) {
            pen += adv;
            kern_gid = (int)g.gid;
        }
    }
    return at.back().first + at.back().second;
}

int Fonts::span64(const TextStyle& st, const TextLayout& l, size_t b, size_t e)
{
    if (st.ink_cap)
        return span64(capped(st, l.text), l, b, e);
    visual_order(l, b, e);
    return place(st, l, order_, at_);
}

bool Fonts::prefix64(const TextStyle& st, const TextLayout& l, TextPrefix& p)
{
    if (st.ink_cap)
        return prefix64(capped(st, l.text), l, p);
    p.g.clear();
    if (l.g.empty() || st.tcase == Case::Upper)
        return false;
    for (int v : l.para.level)
        if (v != (int)l.para.base)
            return false;
    visual_order(l, 0, l.text.size());
    place(st, l, order_, at_, &starts_);
    p.g.resize(l.g.size());
    for (size_t k = 0; k < order_.size(); k++) {
        size_t i = (size_t)order_[k];
        const Face& f = face(l.g[i].face);
        p.g[i] = {at_[k].first, at_[k].first + at_[k].second, starts_[k].first, starts_[k].second,
                  f.ranged || upem_at(f, st.px) != f.upem_raw};
    }
    p.rtl = l.para.base & 1;
    return true;
}

bool TextPrefix::span64(const TextLayout& l, size_t b, size_t e, int& w) const
{
    if (g.empty())
        return false;
    size_t i = first_at(l, b), j = first_at(l, e);
    if (j <= i) {
        w = 0;
        return true;
    }
    const G& s = g[rtl ? j - 1 : i];
    if (s.track % 64 != 0 || (!s.ranged && s.pen % 64 != 0))
        return false;
    w = g[rtl ? i : j - 1].end - s.x;
    return true;
}

void Fonts::run_into(GlyphRun& r, const TextStyle& st, const TextLayout& l, size_t b, size_t e)
{
    if (st.ink_cap)
        return run_into(r, capped(st, l.text), l, b, e);
    r.st = st;
    r.plain.clear();
    r.is_plain = false;
    r.g.clear();
    r.up = r.down = r.ink_top64 = r.ink_bottom64 = r.ink_right64 = 0;
    r.ranged = false;
    r.complete = l.complete;
    visual_order(l, b, e);
    r.width64 = place(st, l, order_, at_);
    r.g.reserve(order_.size());
    for (size_t k = 0; k < order_.size(); k++) {
        const TextLayout::G& g = l.g[(size_t)order_[k]];
        Face& f = face(g.face);
        GlyphRun::G o{g.face, g.gid, at_[k].first, 0, 0, g.byte};
        int u = upem_at(f, st.px);
        if (f.ranged) {
            o.dx64 = rpx64(g.dx, st.px, u);
            o.dy64 = -rpx64(g.dy, st.px, u);
            r.ranged = true;
            if (int bx[4]; table_box(f, (int)g.gid, bx)) {
                r.ink_top64 = std::max(r.ink_top64, scale64(bx[3], st.px, u) - o.dy64);
                r.ink_bottom64 = std::max(r.ink_bottom64, o.dy64 - scale64(bx[1], st.px, u));
                r.ink_right64 = std::max(r.ink_right64, o.x64 + o.dx64 + scale64(bx[2], st.px, u) - r.width64);
            }
        }
        int lift = (std::max(0, -o.dy64) >> 6) + ceil_px(rise_at(f, st.px)), drop = std::max(0, o.dy64) >> 6;
        r.up = std::max(r.up, (f.top * st.px + u - 1) / u + 1 + lift);
        r.down = std::max(r.down, (f.bottom * st.px + u - 1) / u + 1 + drop);
        r.g.push_back(o);
    }
}

GlyphRun Fonts::run(const TextStyle& st, const TextLayout& l, size_t b, size_t e)
{
    GlyphRun r;
    run_into(r, st, l, b, e);
    return r;
}

void Fonts::run_into(GlyphRun& r, const TextStyle& st, std::string_view s, Dir d)
{
    if (st.ink_cap)
        return run_into(r, capped(st, s), s, d);
    std::shared_ptr<const TextLayout> l = find_layout(st, s, d, band_, 1);
    run_into(r, st, *l, 0, l->text.size());
}

void Fonts::run_into(GlyphRun& r, const TextStyle& st, std::string_view s, size_t b, size_t e, Dir d)
{
    if (st.ink_cap)
        return run_into(r, capped(st, s), s, b, e, d);
    std::shared_ptr<const TextLayout> l = find_layout(st, s, d, band_, 1);
    run_into(r, st, *l, b, std::min(e, l->text.size()));
}

GlyphRun Fonts::run(const TextStyle& st, std::string_view s, Dir d)
{
    GlyphRun r;
    run_into(r, st, s, d);
    return r;
}

bool Fonts::first_ink64(const TextStyle& st, const char* s, int up, int down, int& left64, int& right64)
{
    left64 = right64 = 0;
    GlyphRun r = run(st, s, Dir::Auto);
    for (const GlyphRun::G& g : r.g) {
        int got = rows_ink64(g.face, r.st.px, (int)g.gid, up * 64 + g.dy64, down * 64 - g.dy64, left64, right64);
        if (got < 0)
            continue;
        left64 += g.x64 + g.dx64;
        right64 += g.x64 + g.dx64;
        return got > 0;
    }
    return false;
}

bool Fonts::ink_rows(const GlyphRun& r, int& top, int& bottom)
{
    return ink_rows(r, 0, INT_MIN, INT_MAX, top, bottom);
}

bool Fonts::ink_row(int face, int px, int gid, InkRow& out)
{
    uint64_t key = key_of(0, face, px, gid);
    InkRow& at = ink_rows_[(size_t)((key * 0x9E3779B97F4A7C15ull) >> 54)];
    if (at.key != key) {
        Rect b;
        if (!glyph_box(face, px, gid, b))
            return false;
        at = b.empty() ? InkRow{key} : InkRow{key, (int16_t)b.x0, (int16_t)b.x1, (int16_t)b.y0, (int16_t)b.y1};
    }
    out = at;
    return true;
}

bool Fonts::ink_rows(const GlyphRun& r, int x64, int x0, int x1, int& top, int& bottom)
{
    top = bottom = 0;
    bool any = false;
    x64 = round64(x64);
    for (const GlyphRun::G& g : r.g) {
        InkRow at;
        if (!ink_row(g.face, r.st.px, (int)g.gid, at))
            return false;
        int sx = (x64 + g.x64 + g.dx64 + 32) >> 6;
        if (at.y0 == at.y1 || sx + at.x1 <= x0 || sx + at.x0 >= x1)
            continue;
        int dy = g.dy64 >> 6;
        top = any ? std::min(top, at.y0 + dy) : at.y0 + dy;
        bottom = any ? std::max(bottom, at.y1 + dy) : at.y1 + dy;
        any = true;
    }
    return r.complete;
}

bool Fonts::ink_gap(const GlyphRun& up, int up64, int up_base, const GlyphRun& lo, int lo64, int lo_base, int x0,
                    int x1, int& gap)
{
    up64 = round64(up64);
    lo64 = round64(lo64);
    for (const GlyphRun::G& u : up.g) {
        InkRow a;
        if (!ink_row(u.face, up.st.px, (int)u.gid, a))
            return false;
        int ux = (up64 + u.x64 + u.dx64 + 32) >> 6;
        int u0 = std::max(x0, ux + a.x0), u1 = std::min(x1, ux + a.x1);
        if (a.y0 == a.y1 || u0 >= u1)
            continue;
        int bottom = up_base + a.y1 + (u.dy64 >> 6);
        for (const GlyphRun::G& l : lo.g) {
            InkRow b;
            if (!ink_row(l.face, lo.st.px, (int)l.gid, b))
                return false;
            int lx = (lo64 + l.x64 + l.dx64 + 32) >> 6;
            if (b.y0 != b.y1 && lx + b.x1 > u0 && lx + b.x0 < u1)
                gap = std::min(gap, lo_base + b.y0 + (l.dy64 >> 6) - bottom);
        }
    }
    return up.complete && lo.complete;
}

bool Fonts::ho_band(const TextStyle& st, int& top, int& bottom)
{
    uint64_t key = ((uint64_t)st.px << 8) | ((uint64_t)st.weight << 4) | ((uint64_t)st.tcase << 2) |
                   ((uint64_t)st.saver << 1) | (uint64_t)st.serif;
    InkRow& at = ho_rows_[(size_t)((key * 0x9E3779B97F4A7C15ull) >> 59)];
    if (at.key != key) {
        int t = 0, b = 0;
        if (!ink_rows(run(st, "HO", Dir::Ltr), t, b))
            return false;
        at = InkRow{key, 0, 0, (int16_t)t, (int16_t)b};
    }
    top = at.y0;
    bottom = at.y1;
    return true;
}

void Fonts::vertical_units(const TextStyle& st, std::string_view s, VertTurn turn, VerticalLine& v,
                           std::vector<VerticalUnit>& units)
{
    if (st.ink_cap)
        return vertical_units(capped(st, s), s, turn, v, units);
    bool all = turn == VertTurn::All;
    v.g.clear();
    v.complete = true;
    units.clear();
    v.st = st;
    std::string text(s);
    std::vector<uint32_t> cp, at;
    for (const char *p = text.data(), *e = p + text.size(); p < e;) {
        at.push_back((uint32_t)(p - text.data()));
        cp.push_back(apply_case(utf8_next(p, e), st.tcase));
    }
    at.push_back((uint32_t)text.size());
    size_t n = cp.size();
    int px = st.px, em = px * 64;
    auto unit = [&](size_t g0, size_t i, size_t j, int len, bool space) {
        size_t last = j - 1;
        while (last > i && bidi_mark(cp[last]))
            last--;
        units.push_back(
            {g0, v.g.size(), at[i], at[j], cp[i], cp[last], len, script_of(cp[i]), script_of(cp[last]), space});
    };
    auto upright = [&](int fi, uint32_t gid, uint32_t byte) {
        Face& f = face(fi);
        int u = upem_at(f, px), adv = 0, lsb = 0, a = 0, d = 0, gap = 0;
        stbtt_GetGlyphHMetrics(f.info, (int)gid, &adv, &lsb);
        if (!stbtt_GetFontVMetricsOS2(f.info, &a, &d, &gap) || a <= d)
            stbtt_GetFontVMetrics(f.info, &a, &d, &gap);
        int top = a > d ? (int)((int64_t)a * f.upem_raw / (a - d)) : a;
        v.g.push_back({(uint16_t)fi, 0, 0, gid, byte, -scale64(adv, px, u) / 2,
                       (em - scale64(f.upem_raw, px, u)) / 2 + scale64(top, px, u) + rise_at(f, px), {}});
        return em;
    };
    int step = em * 4 / 5;
    size_t roman = SIZE_MAX;
    auto letter = [&](int fi, uint32_t gid, uint32_t byte, int y) {
        Face& f = face(fi);
        int u = upem_at(f, px), adv = 0, lsb = 0, x0 = 0, y0 = 0, x1 = 0, y1 = 0;
        stbtt_GetGlyphHMetrics(f.info, (int)gid, &adv, &lsb);
        bool ink = bounds(f, (int)gid, x0, y0, x1, y1);
        int cx = ink ? scale64(x0 + x1, px, u) / 2 : scale64(adv, px, u) / 2;
        int cy = ink ? scale64(y0 + y1, px, u) / 2 : 0;
        v.g.push_back({(uint16_t)fi, 0, 0, gid, byte, -cx, y + step / 2 + cy + rise_at(f, px), {}});
    };
    auto midway = [&](int fi, uint32_t gid) {
        Face& f = face(fi);
        int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
        int mid = bounds(f, (int)gid, x0, y0, x1, y1) ? scale64(y0 + y1, px, upem_at(f, px)) / 2 : 0;
        return -mid - rise_at(f, px);
    };
    auto mark = [&](int fi, uint32_t gid, uint32_t byte) {
        Face& f = face(fi);
        int adv = 0, lsb = 0;
        stbtt_GetGlyphHMetrics(f.info, (int)gid, &adv, &lsb);
        v.g.push_back({(uint16_t)fi, 90, 0, gid, byte, midway(fi, gid), 0, {}});
        return scale64(adv, px, upem_at(f, px));
    };
    for (size_t i = 0; i < n;) {
        if (bidi_ignorable(cp[i])) {
            i++;
            continue;
        }
        size_t g0 = v.g.size(), j = i + 1;
        if (blank(cp[i]) || all || orient(cp[i]) == kTurn) {
            bool space = blank(cp[i]);
            while (j < n && blank(cp[j]) == space && (space || all || orient(cp[j]) == kTurn))
                j++;
            auto only = [&](auto&& of) { return std::all_of(cp.begin() + (long)i, cp.begin() + (long)j, of); };
            bool calls = !all && !space && only([](uint32_t c) { return c == '!' || c == '?'; }),
                 dots = !all && !space && only([](uint32_t c) { return c == '.'; });
            j = calls ? std::min(j, i + 2) : j;
            bool tcy = !all && !space && j - i <= 2 &&
                       (calls || only([](uint32_t c) { return c >= '0' && c <= '9'; }));
            if (space && roman == units.size() && j < n && script_of(cp[j]) == Script::Latin) {
                unit(g0, i, j, em / 2, true);
                i = j;
                continue;
            }
            if (turn == VertTurn::None && !space && !tcy &&
                std::any_of(cp.begin() + (long)i, cp.begin() + (long)j,
                            [](uint32_t c) { return script_of(c) == Script::Latin; })) {
                int len = 0;
                for (size_t k = i; k < j; k++) {
                    int fi = -1, gid = 0;
                    if (bidi_ignorable(cp[k]))
                        continue;
                    if (!resolve(st.weight, cp[k], fi, gid, true, st.saver, st.serif) && band_) {
                        v.complete = false;
                        continue;
                    }
                    if (fi < 0)
                        continue;
                    letter(fi, (uint32_t)gid, at[k], len);
                    len += step;
                }
                unit(g0, i, j, len, false);
                roman = units.size();
                i = j;
                continue;
            }
            TextStyle close = st;
            close.track64 = tcy ? 0 : st.track64;
            std::shared_ptr<const TextLayout> l =
                find_layout(close, std::string_view(text).substr(at[i], at[j] - at[i]), Dir::Ltr, false, 0);
            GlyphRun r = run(close, *l, 0, l->text.size());
            v.complete = v.complete && r.complete;
            int asc = 0, desc = 0;
            if (!r.g.empty()) {
                Face& f = face(r.g[0].face);
                int a = 0, d = 0, gap = 0, u = upem_at(f, px);
                stbtt_GetFontVMetrics(f.info, &a, &d, &gap);
                asc = scale64(a, px, u);
                desc = scale64(-d, px, u);
            }
            if (!space)
                for (const GlyphRun::G& g : r.g) {
                    uint32_t byte = at[i] + g.byte;
                    if (tcy)
                        v.g.push_back({g.face, 0, 0, g.gid, byte, g.x64 + g.dx64 - r.width64 / 2,
                                       (em - asc - desc) / 2 + asc + g.dy64, {}});
                    else
                        v.g.push_back({g.face, 90, 0, g.gid, byte,
                                       dots ? midway(g.face, g.gid) : (desc - asc) / 2 - g.dy64, g.x64 + g.dx64, {}});
                }
            unit(g0, i, j, tcy ? em : r.width64, space);
            i = j;
            continue;
        }
        while (j < n && !blank(cp[j]) && (orient(cp[j]) != kTurn || bidi_ignorable(cp[j])))
            j++;
        std::vector<int> fis(j - i, -1), gids(j - i, 0);
        for (size_t k = i; k < j; k++) {
            int fi = -1, gid = 0;
            if (bidi_ignorable(cp[k]))
                continue;
            if (!resolve(st.weight, cp[k], fi, gid, true, st.saver, st.serif) && band_) {
                v.complete = false;
                continue;
            }
            fis[k - i] = fi;
            gids[k - i] = gid;
            uint32_t alike = same_shape(cp[k]);
            if (alike && fi >= 0 && !stbtt_FindGlyphIndex(face(fi).info, (int)cp[k]))
                cp[k] = alike;
        }
        for (size_t k = i; k < j;) {
            int fi = fis[k - i];
            if (fi < 0) {
                k++;
                continue;
            }
            int own = owner_of(fi);
            Face& of = face(own);
            if (!of.map) {
                size_t g = v.g.size();
                uint32_t gid = (uint32_t)gids[k - i];
                unit(g, k, k + 1, orient(cp[k]) == kUpOrTurn ? mark(fi, gid, at[k]) : upright(fi, gid, at[k]), false);
                k++;
                continue;
            }
            size_t m = k + 1;
            while (m < j && (bidi_ignorable(cp[m]) || (fis[m - i] >= 0 && owner_of(fis[m - i]) == own)))
                m++;
            hb_font_t* font = hb(of);
            if (!hb_buf_) {
                v.complete = false;
                k = m;
                continue;
            }
            hb_buffer_clear_contents(hb_buf_);
            hb_buffer_set_direction(hb_buf_, HB_DIRECTION_TTB);
            hb_buffer_set_script(hb_buf_, HB_SCRIPT_HAN);
            unsigned flags = HB_BUFFER_FLAG_REMOVE_DEFAULT_IGNORABLES;
            if (at[k] == 0)
                flags |= HB_BUFFER_FLAG_BOT;
            if (at[m] == text.size())
                flags |= HB_BUFFER_FLAG_EOT;
            hb_buffer_set_flags(hb_buf_, (hb_buffer_flags_t)flags);
            hb_buffer_add_utf32(hb_buf_, cp.data(), (int)n, (unsigned)k, (int)(m - k));
            hb_shape(font, hb_buf_, kVertFeatures, (unsigned)std::size(kVertFeatures));
            if (!hb_buffer_allocation_successful(hb_buf_)) {
                v.complete = false;
                k = m;
                continue;
            }
            unsigned gn = 0;
            hb_glyph_info_t* gi = hb_buffer_get_glyph_infos(hb_buf_, &gn);
            for (unsigned q = 0; q < gn;) {
                uint32_t cl = gi[q].cluster;
                unsigned r = q + 1;
                while (r < gn && gi[r].cluster == cl)
                    r++;
                size_t c = cl;
                size_t ce = r < gn ? gi[r].cluster : m;
                ce = std::max(ce, c + 1);
                int f = fis[c - i] >= 0 ? fis[c - i] : own, len = 0;
                size_t g = v.g.size();
                uint32_t b = at[c];
                for (unsigned t = q; t < r; t++) {
                    uint32_t gid = gi[t].codepoint;
                    bool alt = gid != (uint32_t)gids[c - i];
                    len = std::max(len, orient(cp[c]) == kUpOrTurn && !alt ? mark(f, gid, b) : upright(f, gid, b));
                    if (t > q && v.g[g].angle == 0 && v.g.back().angle == 0) {
                        Face& ff = face(f);
                        int fu = upem_at(ff, px), ba = 0, ma = 0, lsb = 0;
                        stbtt_GetGlyphHMetrics(ff.info, (int)v.g[g].gid, &ba, &lsb);
                        stbtt_GetGlyphHMetrics(ff.info, (int)gid, &ma, &lsb);
                        v.g.back().x64 = v.g[g].x64 + scale64(ba, px, fu) - scale64(ma, px, fu);
                    }
                }
                unit(g, c, ce, len, false);
                q = r;
            }
            k = m;
        }
        i = j;
    }
}

VerticalLine Fonts::vertical(const TextStyle& st, std::string_view s, int max64, int pitch64, const ColumnFit* fit)
{
    if (st.ink_cap)
        return vertical(capped(st, s), s, max64, pitch64, fit);
    VerticalLine v;
    std::vector<VerticalUnit> units;
    vertical_units(st, s, VertTurn::None, v, units);
    int px = st.px, em = px * 64;
    auto span = [&](size_t a, size_t b) {
        while (a < b && units[a].blank)
            a++;
        while (b > a && units[b - 1].blank)
            b--;
        int64_t t = 0;
        for (size_t k = a; k < b; k++)
            t += units[k].len + (k > a ? st.track64 : 0);
        return t;
    };
    size_t cut = units.size();
    std::vector<size_t> ends;
    if (fit)
        ends = column_ends(units, st.track64, em, max64, pitch64, *fit);
    bool found = !ends.empty();
    if (!fit && max64 > 0 && span(0, units.size()) > max64) {
        int64_t best = INT64_MAX;
        const int64_t whole = span(0, units.size());
        int inked = 0;
        for (size_t k = 1; k < units.size(); k++) {
            const VerticalUnit &a = units[k - 1], &b = units[k];
            inked += !a.blank;
            if ((!b.blank && sticks(b.c0)) || (!a.blank && opens(a.c1)))
                continue;
            int64_t l1 = span(0, k), l2 = span(k, units.size()), most = std::max(l1, l2);
            if (!l1 || !l2)
                continue;
            int kind = column_break(units, k, inked);
            kind = kind < 0 ? 12 : kind == 8 && a.s1 == Script::Kata && b.s0 == Script::Hira ? 7 : kind;
            const bool torn = splits_word(units, k, kind) && !noun_end(units, k, kind);
            int64_t cost = most + (int64_t)(kind + (torn ? 4 : 0) + (100 * most > 76 * whole ? 6 : 0)) * em +
                           (most > max64 ? (int64_t)1 << 40 : 0);
            if (cost < best) {
                best = cost;
                cut = k;
                v.torn = torn;
            }
        }
    }
    if (!found && cut < units.size())
        ends.push_back(cut);
    if (!found && !units.empty())
        ends.push_back(units.size());
    int ncol = (int)ends.size();
    v.width64 = ncol ? em + (ncol - 1) * pitch64 : 0;
    for (int c = 0; c < ncol; c++) {
        size_t a = c ? ends[(size_t)c - 1] : 0, b = ends[(size_t)c];
        while (a < b && units[a].blank)
            a++;
        while (b > a && units[b - 1].blank)
            b--;
        VerticalLine::Col col;
        col.x64 = v.width64 - em / 2 - c * pitch64;
        if (a < b) {
            col.b = units[a].b;
            col.e = units[b - 1].e;
        }
        int pen = 0;
        for (size_t k = a; k < b; k++) {
            if (k > a)
                pen += st.track64;
            for (size_t q = units[k].g0; q < units[k].g1; q++) {
                VerticalLine::G& o = v.g[q];
                o.col = (uint8_t)c;
                o.x64 += col.x64;
                o.y64 += pen;
            }
            pen += units[k].len;
        }
        col.len64 = pen;
        v.height64 = std::max(v.height64, pen);
        v.cols.push_back(col);
    }
    for (VerticalLine::G& o : v.g) {
        Rect b;
        if (!glyph_box(o.face, px, (int)o.gid, b) || b.empty())
            continue;
        int x = floor_px(o.x64 + 32), y = floor_px(o.y64 + 32);
        o.box = o.angle ? Rect{x - b.y1, y + b.x0, x - b.y0, y + b.x1} : Rect{x + b.x0, y + b.y0, x + b.x1, y + b.y1};
    }
    v.fits = fit ? found : max64 <= 0 || v.height64 <= max64;
    return v;
}

bool Fonts::draw(Canvas& c, const GlyphRun& r, int x64, int baseline, uint32_t rgb, int a)
{
#ifndef FD_ALSA
    if (draws_ && !r.is_plain)
        draws_->push_back({x64, baseline, r.width64, r.st.px, c.clip(), r.st.name, a, c.rec_state()});
#endif
    return lay_run({&c, nullptr, c.clip()}, r, x64, baseline, rgb, a, nullptr);
}

bool Fonts::draw(Canvas& c, const GlyphRun& r, int x64, int baseline, uint32_t rgb, int a, const Zoom& z)
{
#ifndef FD_ALSA
    if (draws_ && !r.is_plain)
        draws_->push_back({x64, baseline, r.width64, r.st.px, c.clip(), r.st.name, a, c.rec_state()});
#endif
    return lay_run({&c, nullptr, c.clip()}, r, x64, baseline, rgb, a, z.on() ? &z : nullptr);
}

bool Fonts::cover(AlphaRows& o, const GlyphRun& r, int x64, int baseline)
{
    return lay_run({nullptr, &o, o.clip}, r, x64, baseline, 0, 256, nullptr);
}

bool Fonts::sink_puts(const Sink& k, uint32_t rgb, int a) { return k.c ? blend_puts(*k.c, rgb, a) : cover_puts(*k.o); }

bool Fonts::cover_puts(AlphaRows& o)
{
    bool all = true;
    for (const Put& p : run_puts_) {
        Cache& cache = key_bucket(p.key) ? scaled_ : plain_;
        auto it = cache.map.find(p.key);
        const Glyph* g = it == cache.map.end() || it->second.w <= 0 ? nullptr : &it->second;
        all = all && g;
        if (!g)
            continue;
        Rect s = Rect{p.x, p.y, p.x + g->w, p.y + g->h}.intersect(o.clip);
        for (int y = s.y0; y < s.y1; y++)
            for (int x = s.x0; x < s.x1; x++) {
                uint8_t& m = o.rows[(size_t)y * (size_t)o.stride + (size_t)x];
                m = union8(m, g->rot[LiveL::index(g->w, g->h, x - p.x, y - p.y)]);
            }
    }
    return all;
}

bool Fonts::blend_puts(Canvas& c, uint32_t rgb, int a)
{
    bool all = true;
    Rect u{INT_MAX, INT_MAX, INT_MIN, INT_MIN};
    run_glyphs_.clear();
    for (const Put& p : run_puts_) {
        Cache& cache = key_bucket(p.key) ? scaled_ : plain_;
        auto it = cache.map.find(p.key);
        const Glyph* g = it == cache.map.end() || it->second.w <= 0 ? nullptr : &it->second;
        run_glyphs_.push_back(g);
        all = all && g;
        if (g)
            u = {std::min(u.x0, p.x), std::min(u.y0, p.y), std::max(u.x1, p.x + g->w), std::max(u.y1, p.y + g->h)};
    }
    Rect clip = c.clip();
    u = u.intersect(clip);
    if (u.empty())
        return all;
#ifndef FD_ALSA
    if (puts_)
        for (size_t k = 0; k < run_puts_.size(); k++)
            if (const Glyph* g = run_glyphs_[k])
                puts_->push_back({run_puts_[k].x, run_puts_[k].y, g->w, g->h, g->rot.data()});
#endif
    auto add = [&](const Put& p, const Glyph& g, Rect s) {
        int mw = s.x1 - s.x0, mh = s.y1 - s.y0;
        for (int y = std::max(p.y, s.y0); y < std::min(p.y + g.h, s.y1); y++)
            for (int x = std::max(p.x, s.x0); x < std::min(p.x + g.w, s.x1); x++) {
                uint8_t& m = mask_[LiveL::index(mw, mh, x - s.x0, y - s.y0)];
                m = union8(m, g.rot[LiveL::index(g.w, g.h, x - p.x, y - p.y)]);
            }
    };
    size_t n = run_puts_.size();
    if (!sets_) {
        prof::Scope pu(prof::GlyphUnion);
        mask_.assign((size_t)(u.x1 - u.x0) * (u.y1 - u.y0), 0);
        for (size_t k = 0; k < n; k++)
            if (run_glyphs_[k])
                add(run_puts_[k], *run_glyphs_[k], u);
        prof::Scope pb(prof::GlyphBlend);
        c.coverage(mask_.data(), u.x1 - u.x0, u.y1 - u.y0, u.x0, u.y0, rgb, a);
        return all;
    }
    uint32_t aa_of[256];
    const uint32_t* tab = nullptr;
    if (std::is_same_v<LiveF, R565> && !c.mask()) {
        int k = even_alpha<LiveF>(LiveF::pack(rgb), a);
        for (int v = 0; v < 256; v++)
            aa_of[v] = (uint32_t)((v + 1) * k >> 8);
        tab = aa_of;
    }
    auto box = [&](size_t k) {
        const Put& p = run_puts_[k];
        const Glyph* g = run_glyphs_[k];
        return g ? Rect{p.x, p.y, p.x + g->w, p.y + g->h}.intersect(clip) : Rect{};
    };
    run_sets_.resize(2 * n);
    int* up = run_sets_.data();
    int* ord = up + n;
    size_t shown = 0;
    for (size_t k = 0; k < n; k++) {
        up[k] = (int)k;
        if (!box(k).empty())
            ord[shown++] = (int)k;
    }
    std::sort(ord, ord + shown, [&](int i, int j) { return box((size_t)i).x0 < box((size_t)j).x0; });
    auto find = [&](int k) {
        while (up[k] != k)
            k = up[k] = up[up[k]];
        return k;
    };
    for (size_t i = 0; i < shown; i++) {
        Rect bi = box((size_t)ord[i]);
        for (size_t j = i + 1; j < shown; j++) {
            Rect bj = box((size_t)ord[j]);
            if (bj.x0 >= bi.x1)
                break;
            if (bj.y0 < bi.y1 && bi.y0 < bj.y1) {
                int ri = find(ord[i]), rj = find(ord[j]);
                if (ri != rj)
                    up[std::max(ri, rj)] = std::min(ri, rj);
            }
        }
    }
    int* joined = ord;
    std::fill_n(joined, n, 0);
    for (size_t k = 0; k < n; k++)
        if (up[k] != (int)k)
            joined[find((int)k)] = 1;
    for (size_t k = 0; k < n; k++) {
        const Glyph* g = run_glyphs_[k];
        Rect s = box(k);
        if (up[k] != (int)k || s.empty())
            continue;
        if (!joined[k]) {
            straight_++;
            prof::Scope pb(prof::GlyphBlend);
            c.coverage(g->rot.data(), g->w, g->h, run_puts_[k].x, run_puts_[k].y, rgb, a, tab);
            continue;
        }
        prof::Scope pu(prof::GlyphUnion);
        for (size_t j = k + 1; j < n; j++)
            if (find((int)j) == (int)k)
                s = s.unite(box(j));
        int mw = s.x1 - s.x0;
        mask_.assign((size_t)mw * (s.y1 - s.y0), 0);
        for (size_t j = k; j < n; j++) {
            if (find((int)j) != (int)k)
                continue;
            set_glyphs_++;
            const Put& p = run_puts_[j];
            const Glyph& q = *run_glyphs_[j];
            int x0 = std::max(p.x, s.x0), nx = std::min(p.x + q.w, s.x1) - x0;
            for (int y = std::max(p.y, s.y0); y < std::min(p.y + q.h, s.y1); y++) {
                uint8_t* m = mask_.data() + (size_t)(y - s.y0) * mw + (x0 - s.x0);
                const uint8_t* v = q.rot.data() + (size_t)(y - p.y) * q.w + (x0 - p.x);
                for (int i = 0; i < nx; i++)
                    m[i] = union8(m[i], v[i]);
            }
        }
        prof::Scope pb(prof::GlyphBlend);
        c.coverage(mask_.data(), mw, s.y1 - s.y0, s.x0, s.y0, rgb, a, tab);
    }
    return all;
}

bool Fonts::lay_run(const Sink& k, const GlyphRun& r, int x64, int baseline, uint32_t rgb, int a, const Zoom* z)
{
    if (r.is_plain)
        return z ? draw(*k.c, r.st, r.plain.c_str(), x64, baseline, rgb, a, *z)
                 : lay(k, r.st, r.plain.c_str(), x64, baseline, rgb, a);
    prof::Scope ps(prof::Glyph);
    x64 = round64(x64);
    Rect clip = k.clip;
    int px = r.st.px;
    int bucket = z ? press_bucket(px, z->s) : 0;
    int base = z ? (z->y(baseline * 64) + 32) >> 6 : baseline;
    if (r.g.empty() || ((!z || z->s <= kOne) && (base + r.down <= clip.y0 || base - r.up >= clip.y1)))
        return true;
    bool hold = th_.joinable() && (budget_ >= 0 || band_) && a > 0;
    bool merge = a > 0;
    bool complete = r.complete || !band_, miss = false, subst = false, gap = false;
    int ay = inside(base - px / 2, clip.y0, clip.y1), x0 = INT_MAX, x1 = INT_MIN;
    run_puts_.clear();
    for (const GlyphRun::G& g : r.g) {
        int at64 = x64 + g.x64 + g.dx64;
        int sx = ((z ? z->x(at64) : at64) + 32) >> 6;
        Face& f = face(g.face);
        int lo = -px, hi = 2 * px;
        if (int bx[4]; table_box(f, (int)g.gid, bx)) {
            lo = floor_px(scale64(bx[0], px, upem_at(f, px))) - 1;
            hi = ceil_px(scale64(bx[2], px, upem_at(f, px))) + 1;
        }
        if (sx + hi <= clip.x0 || sx + lo >= clip.x1)
            continue;
        x0 = std::min(x0, sx);
        x1 = std::max(x1, sx + hi);
        if (a <= 0)
            continue;
        bool pending = false;
        int ax = inside(sx, clip.x0, clip.x1);
        uint64_t got = key_of(0, g.face, px, (int)g.gid);
        Glyph* gl = bucket ? scaled(g.face, px, (int)g.gid, bucket, ax, ay, pending, miss, subst, got)
                           : glyph(g.face, px, (int)g.gid, ax, ay, pending, miss);
        if (pending) {
            complete = false;
            gap = gap || !gl;
        }
        if (!gl || gl->w <= 0)
            continue;
        int gy = (z ? (z->y(baseline * 64 + g.dy64) + 32) >> 6 : baseline + (g.dy64 >> 6)) + gl->yoff;
        run_puts_.push_back({got, sx + gl->xoff, gy});
    }
    if (band_ && !complete)
        gap = true;
    bool show = !hold || (!miss && (z ? !gap : complete));
    if (show && merge)
        complete = sink_puts(k, rgb, a) && complete;
    if ((miss && need_ == Need::Visible) || (subst && (budget_ < 0 || need_ == Need::Visible)))
        owed_epoch_++;
    if (a > 0 && x0 <= x1)
        note(clip, x0, x1, base, px);
    return complete;
}

bool Fonts::warm(const TextStyle& st, std::string_view s, Dir d, Need n, int bucket)
{
    if (st.ink_cap)
        return warm(capped(st, s), s, d, n, bucket);
    if (!th_.joinable())
        return false;
    std::shared_ptr<const TextLayout> l = find_layout(st, s, d, true, 2);
    for (const TextLayout::G& g : l->g) {
        uint64_t k = key_of(bucket, g.face, st.px, (int)g.gid);
        if (!ready(bucket ? scaled_ : plain_, k)) {
            note_src(k, src_);
            ask(k, n, false, false, -1, -1);
        }
    }
    return l->complete;
}

bool Fonts::cached(const TextStyle& st, std::string_view s, Dir d, int bucket)
{
    if (st.ink_cap)
        return cached(capped(st, s), s, d, bucket);
    if (!th_.joinable())
        return true;
    std::shared_ptr<const TextLayout> l = find_layout(st, s, d, true, 1);
    if (!l->complete)
        return false;
    for (const TextLayout::G& g : l->g)
        if (!(bucket ? scaled_ : plain_).map.count(key_of(bucket, g.face, st.px, (int)g.gid)))
            return false;
    return true;
}

}
