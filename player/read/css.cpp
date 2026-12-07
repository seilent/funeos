#include "css.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <initializer_list>

#include "text.h"

namespace fd {

namespace {

constexpr int kShortMargin = 100;
constexpr int kShortPadding = 101;
constexpr int kOldCombine = 102;
constexpr int kValsMax = 8;

enum : uint8_t { kValIdent, kValNum, kValDim, kValPct, kValStr, kValComma };

struct CssVal {
    uint8_t k = kValIdent;
    double n = 0;
    std::string_view t;
};

struct CssPropName {
    const char* n;
    int p;
};

const CssPropName kProps[] = {{"writing-mode", (int)CssProp::WritingMode},
                           {"text-orientation", (int)CssProp::TextOrientation},
                           {"text-combine-upright", (int)CssProp::TextCombine},
                           {"text-combine", kOldCombine},
                           {"text-emphasis", (int)CssProp::Emphasis},
                           {"text-emphasis-style", (int)CssProp::Emphasis},
                           {"text-indent", (int)CssProp::TextIndent},
                           {"margin", kShortMargin},
                           {"margin-top", (int)CssProp::MarginTop},
                           {"margin-right", (int)CssProp::MarginRight},
                           {"margin-bottom", (int)CssProp::MarginBottom},
                           {"margin-left", (int)CssProp::MarginLeft},
                           {"padding", kShortPadding},
                           {"padding-top", (int)CssProp::PaddingTop},
                           {"padding-right", (int)CssProp::PaddingRight},
                           {"padding-bottom", (int)CssProp::PaddingBottom},
                           {"padding-left", (int)CssProp::PaddingLeft},
                           {"line-height", (int)CssProp::LineHeight},
                           {"letter-spacing", (int)CssProp::LetterSpacing},
                           {"font-family", (int)CssProp::FontFamily},
                           {"font-size", (int)CssProp::FontSize},
                           {"font-weight", (int)CssProp::FontWeight},
                           {"text-align", (int)CssProp::TextAlign},
                           {"display", (int)CssProp::Display},
                           {"page-break-before", (int)CssProp::BreakBefore},
                           {"page-break-after", (int)CssProp::BreakAfter},
                           {"break-before", (int)CssProp::BreakBefore},
                           {"break-after", (int)CssProp::BreakAfter},
                           {"width", (int)CssProp::Width},
                           {"height", (int)CssProp::Height},
                           {"max-width", (int)CssProp::MaxWidth},
                           {"max-height", (int)CssProp::MaxHeight}};

struct CssWord {
    const char* n;
    int v;
};

const CssWord kSizes[] = {{"xx-small", 38}, {"x-small", 48}, {"small", 57},    {"medium", 64},
                       {"large", 77},    {"x-large", 96}, {"xx-large", 128}, {"xxx-large", 192}};

bool ident_start(uint8_t c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c == '-' || c >= 0x80;
}

bool ident_char(uint8_t c) { return ident_start(c) || (c >= '0' && c <= '9'); }

bool is_digit(uint8_t c) { return c >= '0' && c <= '9'; }

void strip_comments(char* s, uint32_t n)
{
    char q = 0;
    for (uint32_t i = 0; i < n; i++) {
        char c = s[i];
        if (q) {
            if (c == '\\')
                i++;
            else if (c == q)
                q = 0;
            continue;
        }
        if (c == '"' || c == '\'') {
            q = c;
            continue;
        }
        if (c == '/' && i + 1 < n && s[i + 1] == '*') {
            uint32_t k = i + 2;
            while (k + 1 < n && !(s[k] == '*' && s[k + 1] == '/'))
                k++;
            uint32_t end = k + 1 < n ? k + 2 : n;
            memset(s + i, ' ', end - i);
            i = end - 1;
        }
    }
}

uint32_t scan(const char* s, uint32_t n, uint32_t i, const char* stop)
{
    char q = 0;
    uint32_t depth = 0;
    for (; i < n; i++) {
        char c = s[i];
        if (q) {
            if (c == '\\')
                i++;
            else if (c == q)
                q = 0;
            continue;
        }
        if (c == '"' || c == '\'') {
            q = c;
            continue;
        }
        if (c == '(' || c == '[') {
            depth++;
            continue;
        }
        if ((c == ')' || c == ']') && depth) {
            depth--;
            continue;
        }
        if (!depth && c && strchr(stop, c))
            return i;
    }
    return n;
}

bool block_end(const char* s, uint32_t n, uint32_t i, uint32_t outer, uint32_t& end)
{
    char q = 0;
    uint32_t d = 1;
    for (; i < n; i++) {
        char c = s[i];
        if (q) {
            if (c == '\\')
                i++;
            else if (c == q)
                q = 0;
            continue;
        }
        if (c == '"' || c == '\'') {
            q = c;
            continue;
        }
        if (c == '{') {
            if (outer + ++d > kCssBraceDepth)
                return false;
            continue;
        }
        if (c == '}' && --d == 0) {
            end = i;
            return true;
        }
    }
    end = n;
    return true;
}

bool media_ok(std::string_view p)
{
    p = trim_space(p);
    if (p.empty())
        return true;
    size_t i = 0;
    while (i <= p.size()) {
        size_t c = p.find(',', i);
        if (c == std::string_view::npos)
            c = p.size();
        std::string_view q = trim_space(p.substr(i, c - i));
        if (ascii_ieq(q, "all") || ascii_ieq(q, "screen") || ascii_ieq(q, "only screen") || ascii_ieq(q, "only all"))
            return true;
        i = c + 1;
    }
    return false;
}

bool num_at(std::string_view v, size_t& i, double& out)
{
    size_t k = i;
    double sign = 1;
    if (k < v.size() && (v[k] == '+' || v[k] == '-')) {
        if (v[k] == '-')
            sign = -1;
        k++;
    }
    double m = 0;
    bool digits = false;
    while (k < v.size() && is_digit((uint8_t)v[k])) {
        m = m * 10 + (v[k] - '0');
        k++;
        digits = true;
    }
    if (k + 1 < v.size() && v[k] == '.' && is_digit((uint8_t)v[k + 1])) {
        k++;
        double f = 0.1;
        while (k < v.size() && is_digit((uint8_t)v[k])) {
            m += (v[k] - '0') * f;
            f *= 0.1;
            k++;
        }
        digits = true;
    }
    if (!digits)
        return false;
    if (k + 1 < v.size() && (v[k] == 'e' || v[k] == 'E') &&
        (is_digit((uint8_t)v[k + 1]) ||
         ((v[k + 1] == '+' || v[k + 1] == '-') && k + 2 < v.size() && is_digit((uint8_t)v[k + 2])))) {
        k++;
        bool down = false;
        if (v[k] == '+' || v[k] == '-') {
            down = v[k] == '-';
            k++;
        }
        int e = 0;
        while (k < v.size() && is_digit((uint8_t)v[k])) {
            if (e < 1000)
                e = e * 10 + (v[k] - '0');
            k++;
        }
        for (int x = 0; x < e && x < 400; x++)
            m = down ? m / 10 : m * 10;
    }
    out = sign * m;
    i = k;
    return true;
}

int lex(std::string_view v, CssVal* out)
{
    int n = 0;
    size_t i = 0;
    while (i < v.size()) {
        uint8_t c = (uint8_t)v[i];
        if (ascii_space(c)) {
            i++;
            continue;
        }
        if (n == kValsMax)
            return -1;
        CssVal& x = out[n];
        x = CssVal{};
        bool num = is_digit(c) || (c == '.' && i + 1 < v.size() && is_digit((uint8_t)v[i + 1])) ||
                   ((c == '+' || c == '-') && i + 1 < v.size() &&
                    (is_digit((uint8_t)v[i + 1]) ||
                     (v[i + 1] == '.' && i + 2 < v.size() && is_digit((uint8_t)v[i + 2]))));
        if (c == ',') {
            x.k = kValComma;
            i++;
        } else if (c == '"' || c == '\'') {
            size_t a = ++i;
            while (i < v.size() && (uint8_t)v[i] != c)
                i += v[i] == '\\' ? 2 : 1;
            if (i > v.size())
                i = v.size();
            x.k = kValStr;
            x.t = v.substr(a, i - a);
            i++;
        } else if (num) {
            if (!num_at(v, i, x.n) || !std::isfinite(x.n))
                return -1;
            x.k = kValNum;
            if (i < v.size() && v[i] == '%') {
                x.k = kValPct;
                i++;
            } else if (i < v.size() && ident_start((uint8_t)v[i])) {
                size_t a = i;
                while (i < v.size() && ident_char((uint8_t)v[i]))
                    i++;
                x.k = kValDim;
                x.t = v.substr(a, i - a);
            }
        } else if (ident_start(c)) {
            size_t a = i;
            while (i < v.size() && ident_char((uint8_t)v[i]))
                i++;
            if (i < v.size() && v[i] == '(')
                return -1;
            x.k = kValIdent;
            x.t = v.substr(a, i - a);
        } else {
            return -1;
        }
        n++;
    }
    return n;
}

int16_t clampq(double q, int lo, int hi)
{
    if (q <= lo)
        return (int16_t)lo;
    if (q >= hi)
        return (int16_t)hi;
    return (int16_t)std::lround(q);
}

bool len_val(const CssVal& x, bool pct, uint8_t& unit, double& q)
{
    if (x.k == kValNum && x.n == 0) {
        unit = kUnitEm;
        q = 0;
        return true;
    }
    if (x.k == kValDim) {
        unit = kUnitEm;
        if (ascii_ieq(x.t, "em")) {
            q = x.n * kEmQ;
            return true;
        }
        if (ascii_ieq(x.t, "px")) {
            q = x.n * kEmQ / 16;
            return true;
        }
        return false;
    }
    if (x.k == kValPct && pct) {
        unit = kUnitPct;
        q = x.n * kPctQ;
        return true;
    }
    return false;
}

bool len_decl(const CssVal& x, CssProp p, bool pct, int emlo, int emhi, int pctlo, int pcthi, CssDecl& d)
{
    uint8_t unit;
    double q;
    if (!len_val(x, pct, unit, q))
        return false;
    d.prop = p;
    d.unit = unit;
    d.v = unit == kUnitEm ? clampq(q, emlo, emhi) : clampq(q, pctlo, pcthi);
    return true;
}

bool box_decl(const CssVal& x, CssProp p, CssDecl& d)
{
    if (x.k == kValIdent && (ascii_ieq(x.t, "auto") || ascii_ieq(x.t, "none"))) {
        d = CssDecl{p, kUnitEm, 0};
        return true;
    }
    return len_decl(x, p, true, kBoxMin, kBoxMax, kBoxPctMin, kPctMax, d);
}

bool side_decl(const CssVal& x, CssProp p, bool margin, CssDecl& d)
{
    if (margin && x.k == kValIdent && ascii_ieq(x.t, "auto")) {
        d = CssDecl{p, kUnitEm, 0};
        return true;
    }
    return margin ? len_decl(x, p, true, kMarginMin, kMarginMax, kPctMin, kPctMax, d)
                  : len_decl(x, p, true, kPaddingMin, kPaddingMax, 0, kPctMax, d);
}

int word(std::string_view t, std::initializer_list<const char*> words)
{
    int i = 0;
    for (const char* w : words) {
        if (ascii_ieq(t, w))
            return i;
        i++;
    }
    return -1;
}

int prop_code(std::string_view name)
{
    if (name.size() > 6 && ascii_ieq(name.substr(0, 6), "-epub-"))
        name = name.substr(6);
    else if (name.size() > 8 && ascii_ieq(name.substr(0, 8), "-webkit-"))
        name = name.substr(8);
    for (const CssPropName& p : kProps)
        if (ascii_ieq(name, p.n))
            return p.p;
    return -1;
}

int16_t family_sans(std::string_view v)
{
    return ascii_has(v, "gothic") || ascii_has(v, "sans") ||
                   v.find("\xE3\x82\xB4\xE3\x82\xB7\xE3\x83\x83\xE3\x82\xAF") != std::string_view::npos ||
                   v.find("\xE8\xA7\x92\xE3\x82\xB4") != std::string_view::npos
               ? 1
               : 0;
}

CssDecl key_decl(CssProp p, int v) { return CssDecl{p, kUnitKey, (int16_t)v}; }

uint32_t decl_parse(std::string_view name, std::string_view value, CssDecl* out)
{
    int p = prop_code(name);
    if (p < 0)
        return 0;
    value = trim_space(value);
    size_t bang = value.rfind('!');
    if (bang != std::string_view::npos && ascii_ieq(trim_space(value.substr(bang + 1)), "important"))
        value = trim_space(value.substr(0, bang));
    if (value.empty())
        return 0;
    bool inherit = ascii_ieq(value, "inherit"), initial = ascii_ieq(value, "initial");
    if (inherit || initial) {
        uint8_t u = inherit ? kUnitInherit : kUnitInitial;
        if (p == kShortMargin || p == kShortPadding) {
            int first = p == kShortMargin ? (int)CssProp::MarginTop : (int)CssProp::PaddingTop;
            for (int i = 0; i < 4; i++)
                out[i] = CssDecl{(CssProp)(first + i), u, 0};
            return 4;
        }
        out[0] = CssDecl{p == kOldCombine ? CssProp::TextCombine : (CssProp)p, u, 0};
        return 1;
    }
    if (p == (int)CssProp::FontFamily) {
        out[0] = key_decl(CssProp::FontFamily, family_sans(value));
        return 1;
    }
    CssVal vals[kValsMax];
    int nv = lex(value, vals);
    if (nv <= 0)
        return 0;
    const CssVal& x = vals[0];
    bool one = nv == 1, id = x.k == kValIdent;
    int w;
    switch (p) {
    case (int)CssProp::WritingMode:
        w = one && id ? word(x.t, {"horizontal-tb", "vertical-rl", "vertical-lr"}) : -1;
        if (w < 0)
            return 0;
        out[0] = key_decl(CssProp::WritingMode, (int)(w ? ReadMode::Vertical : ReadMode::Horizontal));
        return 1;
    case (int)CssProp::TextOrientation:
        w = one && id ? word(x.t, {"mixed", "upright", "sideways"}) : -1;
        if (w < 0)
            return 0;
        out[0] = key_decl(CssProp::TextOrientation, w);
        return 1;
    case (int)CssProp::TextCombine:
        w = one && id ? word(x.t, {"none", "all"}) : -1;
        if (w < 0)
            return 0;
        out[0] = key_decl(CssProp::TextCombine, w);
        return 1;
    case kOldCombine:
        w = one && id ? word(x.t, {"none", "horizontal"}) : -1;
        if (w < 0)
            return 0;
        out[0] = key_decl(CssProp::TextCombine, w);
        return 1;
    case (int)CssProp::Emphasis: {
        bool none = false, open = false, dot = false, any = false;
        for (int i = 0; i < nv; i++) {
            if (vals[i].k == kValStr) {
                any = true;
                continue;
            }
            if (vals[i].k != kValIdent)
                continue;
            int t = word(vals[i].t, {"none", "filled", "open", "sesame", "dot"});
            if (t == 0)
                none = true;
            if (t == 2)
                open = true;
            if (t == 4)
                dot = true;
            if (t > 0)
                any = true;
        }
        if (!none && !any)
            return 0;
        ReadEmph e = none ? ReadEmph::None
                     : dot ? (open ? ReadEmph::OpenDot : ReadEmph::FilledDot)
                           : (open ? ReadEmph::OpenSesame : ReadEmph::FilledSesame);
        out[0] = key_decl(CssProp::Emphasis, (int)e);
        return 1;
    }
    case (int)CssProp::TextIndent:
        return one && len_decl(x, CssProp::TextIndent, true, kIndentMin, kIndentMax, kPctMin, kPctMax, out[0]) ? 1 : 0;
    case (int)CssProp::MarginTop:
    case (int)CssProp::MarginRight:
    case (int)CssProp::MarginBottom:
    case (int)CssProp::MarginLeft:
        return one && side_decl(x, (CssProp)p, true, out[0]) ? 1 : 0;
    case (int)CssProp::PaddingTop:
    case (int)CssProp::PaddingRight:
    case (int)CssProp::PaddingBottom:
    case (int)CssProp::PaddingLeft:
        return one && side_decl(x, (CssProp)p, false, out[0]) ? 1 : 0;
    case kShortMargin:
    case kShortPadding: {
        if (nv > 4)
            return 0;
        bool margin = p == kShortMargin;
        int first = margin ? (int)CssProp::MarginTop : (int)CssProp::PaddingTop;
        static const int kPick[4][4] = {{0, 0, 0, 0}, {0, 1, 0, 1}, {0, 1, 2, 1}, {0, 1, 2, 3}};
        CssDecl side[4];
        for (int i = 0; i < nv; i++)
            if (!side_decl(vals[i], (CssProp)(first + i), margin, side[i]))
                return 0;
        for (int i = 0; i < 4; i++) {
            out[i] = side[kPick[nv - 1][i]];
            out[i].prop = (CssProp)(first + i);
        }
        return 4;
    }
    case (int)CssProp::LineHeight: {
        if (!one)
            return 0;
        double q;
        if (id && ascii_ieq(x.t, "normal")) {
            out[0] = CssDecl{CssProp::LineHeight, kUnitNum, 0};
            return 1;
        }
        if (x.k == kValNum || (x.k == kValDim && ascii_ieq(x.t, "em")))
            q = x.n * kEmQ;
        else if (x.k == kValPct)
            q = x.n * kEmQ / 100;
        else
            return 0;
        out[0] = CssDecl{CssProp::LineHeight, kUnitNum, clampq(q, kLineMin, kLineMax)};
        return 1;
    }
    case (int)CssProp::LetterSpacing:
        if (one && id && ascii_ieq(x.t, "normal")) {
            out[0] = CssDecl{CssProp::LetterSpacing, kUnitEm, 0};
            return 1;
        }
        return one && len_decl(x, CssProp::LetterSpacing, false, kSpacingMin, kSpacingMax, 0, 0, out[0]) ? 1 : 0;
    case (int)CssProp::FontSize: {
        if (!one)
            return 0;
        double q;
        uint8_t u = kUnitRel;
        if (id) {
            int k = word(x.t, {"smaller", "larger"});
            if (k >= 0) {
                q = k ? kEmQ * 1.2 : kEmQ / 1.2;
            } else {
                q = -1;
                for (const CssWord& s : kSizes)
                    if (ascii_ieq(x.t, s.n))
                        q = s.v;
                if (q < 0)
                    return 0;
                u = kUnitAbs;
            }
        } else if (x.k == kValDim && ascii_ieq(x.t, "em")) {
            q = x.n * kEmQ;
        } else if (x.k == kValDim && ascii_ieq(x.t, "px")) {
            q = x.n * kEmQ / 16;
            u = kUnitAbs;
        } else if (x.k == kValPct) {
            q = x.n * kEmQ / 100;
        } else {
            return 0;
        }
        out[0] = CssDecl{CssProp::FontSize, u, clampq(q, kFontMin, kFontMax)};
        return 1;
    }
    case (int)CssProp::FontWeight:
        if (!one)
            return 0;
        if (id) {
            w = word(x.t, {"normal", "lighter", "bold", "bolder"});
            if (w < 0)
                return 0;
            out[0] = key_decl(CssProp::FontWeight, w >= 2 ? 1 : 0);
            return 1;
        }
        if (x.k != kValNum)
            return 0;
        out[0] = key_decl(CssProp::FontWeight, x.n >= 600 ? 1 : 0);
        return 1;
    case (int)CssProp::TextAlign:
        w = one && id ? word(x.t, {"start", "end", "left", "right", "center", "justify"}) : -1;
        if (w < 0)
            return 0;
        out[0] = key_decl(CssProp::TextAlign, w == 5 ? (int)ReadAlign::Start : w);
        return 1;
    case (int)CssProp::Display: {
        w = one && id ? word(x.t, {"inline", "block", "list-item", "none"}) : -1;
        if (w < 0)
            return 0;
        out[0] = key_decl(CssProp::Display, w);
        return 1;
    }
    case (int)CssProp::BreakBefore:
    case (int)CssProp::BreakAfter: {
        w = one && id ? word(x.t, {"auto", "avoid", "avoid-page", "always", "page", "left", "right"}) : -1;
        if (w < 0)
            return 0;
        out[0] = key_decl((CssProp)p, (int)(w <= 2 ? ReadBreak::None : ReadBreak::Page));
        return 1;
    }
    case (int)CssProp::Width:
    case (int)CssProp::Height:
    case (int)CssProp::MaxWidth:
    case (int)CssProp::MaxHeight:
        return one && box_decl(x, (CssProp)p, out[0]) ? 1 : 0;
    }
    return 0;
}

struct CssKept {
    CssPart parts[kCssParts];
    uint32_t cls[kCssParts * kCssCompoundClasses];
    uint32_t np = 0, nc = 0, key = 0;
    uint16_t spec = 0;
};

enum class CssPick { Keep, Drop, Refuse };

CssPick sel_parse(std::string_view t, CssKept& k, ReadWhy& why)
{
    k.np = k.nc = 0;
    for (char ch : t) {
        uint8_t c = (uint8_t)ch;
        if (!ascii_space(c) && c != '*' && c != '.' && !ident_char(c))
            return CssPick::Drop;
    }
    uint32_t types = 0;
    bool open = false;
    size_t i = 0;
    while (i < t.size()) {
        uint8_t c = (uint8_t)t[i];
        if (ascii_space(c)) {
            open = false;
            i++;
            continue;
        }
        if (c != '*' && c != '.' && !ident_start(c))
            return CssPick::Drop;
        if (!open) {
            if (k.np == kCssParts) {
                why = ReadWhy::Parts;
                return CssPick::Refuse;
            }
            k.parts[k.np] = CssPart{};
            k.parts[k.np].cls = k.nc;
            k.np++;
            open = true;
        }
        CssPart& p = k.parts[k.np - 1];
        if (c == '*') {
            if (p.type || p.ncls)
                return CssPick::Drop;
            i++;
            continue;
        }
        if (c == '.') {
            size_t a = ++i;
            while (i < t.size() && ident_char((uint8_t)t[i]))
                i++;
            if (i == a)
                return CssPick::Drop;
            if (p.ncls == kCssCompoundClasses) {
                why = ReadWhy::Classes;
                return CssPick::Refuse;
            }
            k.cls[k.nc++] = class_key(t.substr(a, i - a));
            p.ncls++;
            continue;
        }
        if (p.type || p.ncls)
            return CssPick::Drop;
        size_t a = i;
        while (i < t.size() && ident_char((uint8_t)t[i]))
            i++;
        p.type = type_key(t.substr(a, i - a));
        types++;
    }
    if (!k.np)
        return CssPick::Drop;
    k.spec = (uint16_t)(k.nc * 256 + types);
    const CssPart& r = k.parts[k.np - 1];
    k.key = r.ncls ? k.cls[r.cls] : r.type;
    return CssPick::Keep;
}

ReadStatus decls_parse(ReadJob& j, std::string_view body, CssDecl* out, uint32_t& nd)
{
    nd = 0;
    uint32_t src = 0, i = 0;
    while (i < body.size()) {
        uint32_t stop = scan(body.data(), (uint32_t)body.size(), i, ";");
        std::string_view d = trim_space(body.substr(i, stop - i));
        i = stop + 1;
        if (d.empty())
            continue;
        if (++src > kCssRuleDecls)
            return j.refuse(ReadPart::Css, ReadWhy::Decls);
        size_t colon = d.find(':');
        if (colon == std::string_view::npos)
            continue;
        nd += decl_parse(trim_space(d.substr(0, colon)), d.substr(colon + 1), out + nd);
    }
    return ReadStatus::Ok;
}

ReadStatus rule_add(ReadJob& j, Arena& a, CssSet& set, CssCount& c, std::string_view prelude, std::string_view body,
                    uint16_t sheet)
{
    CssDecl tmp[kCssDeclsMax];
    uint32_t nd = 0;
    ReadStatus st = decls_parse(j, body, tmp, nd);
    if (st != ReadStatus::Ok)
        return st;
    CssKept kept[kCssRuleSelectors];
    uint32_t nk = 0, nsel = 0, i = 0;
    while (i <= prelude.size()) {
        uint32_t stop = scan(prelude.data(), (uint32_t)prelude.size(), i, ",");
        std::string_view t = trim_space(prelude.substr(i, stop - i));
        i = stop + 1;
        if (++nsel > kCssRuleSelectors)
            return j.refuse(ReadPart::Css, ReadWhy::Selectors);
        ReadWhy why = ReadWhy::None;
        CssPick r = sel_parse(t, kept[nk], why);
        if (r == CssPick::Refuse)
            return j.refuse(ReadPart::Css, why);
        if (r == CssPick::Keep)
            nk++;
    }
    if (!nd || !nk)
        return ReadStatus::Ok;
    if (c.rules + 1 > kCssRulesMax)
        return j.refuse(ReadPart::Css, ReadWhy::Rules);
    if (c.sels + nk > kCssSelectorsMax)
        return j.refuse(ReadPart::Css, ReadWhy::Selectors);
    c.rules++;
    c.sels += nk;
    if (set.count_only) {
        set.need.decls += nd;
        set.need.rules++;
        set.need.sels += nk;
        for (uint32_t s = 0; s < nk; s++) {
            set.need.parts += kept[s].np;
            set.need.cls += kept[s].nc;
        }
        return ReadStatus::Ok;
    }
    uint32_t ri = set.rules.n;
    CssRule rule{set.decls.n, (uint16_t)nd, sheet};
    if (!set.decls.append(a, tmp, nd) || !set.rules.push(a, rule))
        return j.no_room();
    for (uint32_t s = 0; s < nk; s++) {
        CssKept& k = kept[s];
        uint32_t part0 = set.parts.n, cls0 = set.cls.n;
        for (uint32_t p = 0; p < k.np; p++)
            k.parts[p].cls += cls0;
        CssSel sel{ri, part0, k.spec, (uint8_t)k.np, 0};
        CssKey key{k.key, set.sels.n};
        if (!set.parts.append(a, k.parts, k.np) || !set.cls.append(a, k.cls, k.nc) || !set.sels.push(a, sel) ||
            !set.keys.push(a, key))
            return j.no_room();
    }
    return ReadStatus::Ok;
}

bool part_match(const CssSet& s, const CssPart& p, const CssElem& e)
{
    if (p.type && p.type != e.type)
        return false;
    for (uint16_t i = 0; i < p.ncls; i++) {
        uint32_t want = s.cls[p.cls + i];
        bool hit = false;
        for (uint8_t k = 0; k < e.ncls && !hit; k++)
            hit = e.cls[k] == want;
        if (!hit)
            return false;
    }
    return true;
}

bool sel_match(const CssSet& s, const CssSel& sel, const CssElem* stack, uint32_t at, uint32_t& steps)
{
    const CssPart* p = &s.parts[sel.part];
    int k = (int)sel.nparts - 1;
    if (!part_match(s, p[k], stack[at]))
        return false;
    int up = (int)at - 1;
    for (k = k - 1; k >= 0; k--) {
        while (up >= 0 && !part_match(s, p[k], stack[up])) {
            up--;
            steps++;
        }
        if (up < 0)
            return false;
        up--;
    }
    return true;
}

struct CssCascaded {
    CssDecl d[(int)CssProp::Count];
    uint32_t set = 0;

    void put(const CssDecl& x)
    {
        if (x.prop >= CssProp::Count)
            return;
        d[(int)x.prop] = x;
        set |= 1u << (int)x.prop;
    }
    bool has(CssProp p) const { return set >> (int)p & 1; }
};

void pick(const CssCascaded& c, CssProp p, uint8_t& field, uint8_t parent, uint8_t initial, uint8_t count)
{
    if (!c.has(p))
        return;
    const CssDecl& d = c.d[(int)p];
    uint8_t v = d.unit == kUnitInherit ? parent : d.unit == kUnitInitial ? initial : (uint8_t)d.v;
    field = v < count ? v : initial;
}

void pick_num(const CssCascaded& c, CssProp p, int16_t& field, int16_t parent)
{
    if (!c.has(p))
        return;
    const CssDecl& d = c.d[(int)p];
    field = d.unit == kUnitInherit ? parent : d.unit == kUnitInitial ? 0 : d.v;
}

void set_pct(BlobStyle& s, int bit, bool on)
{
    s.pct = (uint16_t)((s.pct & ~(1u << bit)) | (on ? 1u << bit : 0u));
}

void pick_len(const CssCascaded& c, CssProp p, BlobStyle& s, int16_t& field, int bit, const BlobStyle& par,
              int16_t parent, int pbit)
{
    if (!c.has(p))
        return;
    const CssDecl& d = c.d[(int)p];
    if (d.unit == kUnitInherit) {
        field = parent;
        set_pct(s, bit, par.pct >> pbit & 1);
    } else if (d.unit == kUnitInitial) {
        field = 0;
        set_pct(s, bit, false);
    } else {
        field = d.v;
        set_pct(s, bit, d.unit == kUnitPct);
    }
}

int physical(uint8_t mode, int side)
{
    static const int kH[4] = {0, 2, 3, 1};
    static const int kV[4] = {1, 3, 0, 2};
    return mode == (uint8_t)ReadMode::Vertical ? kV[side] : kH[side];
}

void compute(const CssCascaded& c, const BlobStyle& par, BlobStyle& s, bool& hidden)
{
    s = BlobStyle{};
    hidden = false;
    s.mode = par.mode;
    s.orient = par.orient;
    s.combine = par.combine;
    s.emph = par.emph;
    s.family = par.family;
    s.weight = par.weight;
    s.align = par.align;
    s.size = par.size;
    s.line = par.line;
    s.spacing = par.spacing;
    s.indent = par.indent;
    set_pct(s, kLenIndent, par.pct >> kLenIndent & 1);
    pick(c, CssProp::WritingMode, s.mode, par.mode, (uint8_t)ReadMode::Unset, (uint8_t)ReadMode::Count);
    pick(c, CssProp::TextOrientation, s.orient, par.orient, 0, (uint8_t)ReadOrient::Count);
    pick(c, CssProp::TextCombine, s.combine, par.combine, 0, (uint8_t)ReadCombine::Count);
    pick(c, CssProp::Emphasis, s.emph, par.emph, 0, (uint8_t)ReadEmph::Count);
    pick(c, CssProp::FontFamily, s.family, par.family, 0, (uint8_t)ReadFamily::Count);
    pick(c, CssProp::FontWeight, s.weight, par.weight, 0, (uint8_t)ReadWeight::Count);
    pick(c, CssProp::TextAlign, s.align, par.align, 0, (uint8_t)ReadAlign::Count);
    pick(c, CssProp::BreakBefore, s.before, par.before, 0, (uint8_t)ReadBreak::Count);
    pick(c, CssProp::BreakAfter, s.after, par.after, 0, (uint8_t)ReadBreak::Count);
    if (c.has(CssProp::Display)) {
        const CssDecl& d = c.d[(int)CssProp::Display];
        if (d.unit == kUnitInherit)
            s.display = par.display;
        else if (d.unit != kUnitInitial && d.v == kDisplayNone)
            hidden = true;
        else if (d.unit != kUnitInitial && d.v >= 0 && d.v < (int16_t)ReadDisplay::Count)
            s.display = (uint8_t)d.v;
    }
    if (c.has(CssProp::FontSize)) {
        const CssDecl& d = c.d[(int)CssProp::FontSize];
        int v = d.unit == kUnitInherit   ? par.size
                : d.unit == kUnitInitial ? kEmQ
                : d.unit == kUnitAbs     ? d.v
                                         : par.size * d.v / kEmQ;
        s.size = (int16_t)std::min(std::max(v, kFontMin), kFontMax);
    }
    pick_num(c, CssProp::LineHeight, s.line, par.line);
    pick_num(c, CssProp::LetterSpacing, s.spacing, par.spacing);
    pick_len(c, CssProp::TextIndent, s, s.indent, kLenIndent, par, par.indent, kLenIndent);
    for (int side = 0; side < 4; side++) {
        int ph = physical(s.mode, side);
        pick_len(c, (CssProp)((int)CssProp::MarginTop + ph), s, s.margin[side], kLenMargin0 + side, par,
                 par.margin[side], kLenMargin0 + side);
        pick_len(c, (CssProp)((int)CssProp::PaddingTop + ph), s, s.padding[side], kLenPadding0 + side, par,
                 par.padding[side], kLenPadding0 + side);
    }
    for (int k = 0; k < 4; k++)
        pick_len(c, (CssProp)((int)CssProp::Width + k), s, s.box[k], kLenBox0 + k, par, par.box[k], kLenBox0 + k);
}

}

ReadStatus CssSet::add(ReadJob& j, Arena& a, CssCount& c, char* s, uint32_t n, uint16_t sheet)
{
    strip_comments(s, n);
    if (sheet + 1u > sheets)
        sheets = sheet + 1u;
    uint32_t i = n >= 3 && memcmp(s, "\xEF\xBB\xBF", 3) == 0 ? 3 : 0, media = 0;
    while (i < n) {
        while (i < n && ascii_space((uint8_t)s[i]))
            i++;
        if (i >= n)
            break;
        if (j.step())
            return ReadStatus::Time;
        if (n - i >= 4 && memcmp(s + i, "<!--", 4) == 0) {
            i += 4;
            continue;
        }
        if (n - i >= 3 && memcmp(s + i, "-->", 3) == 0) {
            i += 3;
            continue;
        }
        char ch = s[i];
        if (ch == '}') {
            if (media)
                media--;
            i++;
            continue;
        }
        if (ch == ';') {
            i++;
            continue;
        }
        if (ch == '@') {
            uint32_t k0 = ++i;
            while (i < n && ident_char((uint8_t)s[i]))
                i++;
            std::string_view kw(s + k0, i - k0);
            uint32_t stop = scan(s, n, i, "{;}");
            if (stop >= n)
                break;
            if (s[stop] == ';') {
                i = stop + 1;
                continue;
            }
            if (s[stop] == '}') {
                i = stop;
                continue;
            }
            if (media + 1 > kCssAtDepth)
                return j.refuse(ReadPart::Css, ReadWhy::Nesting);
            if (ascii_ieq(kw, "media") && media_ok(std::string_view(s + i, stop - i))) {
                media++;
                i = stop + 1;
                continue;
            }
            uint32_t end = n;
            if (!block_end(s, n, stop + 1, media, end))
                return j.refuse(ReadPart::Css, ReadWhy::Nesting);
            i = end + 1;
            continue;
        }
        uint32_t stop = scan(s, n, i, "{}");
        if (stop >= n)
            break;
        if (s[stop] == '}') {
            i = stop;
            continue;
        }
        uint32_t end = n;
        if (!block_end(s, n, stop + 1, media, end))
            return j.refuse(ReadPart::Css, ReadWhy::Nesting);
        ReadStatus st = rule_add(j, a, *this, c, std::string_view(s + i, stop - i),
                                 std::string_view(s + stop + 1, end - stop - 1), sheet);
        if (st != ReadStatus::Ok)
            return st;
        i = end + 1;
    }
    return ReadStatus::Ok;
}

bool CssSet::reserve(Arena& a)
{
    return decls.exact(a, need.decls) && rules.exact(a, need.rules) && sels.exact(a, need.sels) &&
           parts.exact(a, need.parts) && cls.exact(a, need.cls) && keys.exact(a, need.sels);
}

void CssSet::seal()
{
    std::sort(keys.p, keys.p + keys.n,
              [](const CssKey& x, const CssKey& y) { return x.key != y.key ? x.key < y.key : x.sel < y.sel; });
}

ReadStatus css_inline(ReadJob& j, char* s, uint32_t n, CssDecl* out, uint32_t& k)
{
    strip_comments(s, n);
    return decls_parse(j, std::string_view(s, n), out, k);
}

bool css_media_ok(std::string_view media) { return media_ok(media); }

bool css_number(std::string_view v, size_t& i, double& out) { return num_at(v, i, out) && std::isfinite(out); }

bool Cascade::init(Arena& a, const CssSet* book, const int16_t* book_pos, const CssSet* doc, const int16_t* doc_pos)
{
    set_[0] = book;
    set_[1] = doc;
    pos_[0] = book_pos;
    pos_[1] = doc_pos;
    cap_ = (book ? book->sels.n : 0) + (doc ? doc->sels.n : 0);
    hits_ = cap_ ? (Hit*)a.alloc((size_t)cap_ * sizeof(Hit)) : nullptr;
    return !cap_ || hits_;
}

ReadStatus Cascade::style(ReadJob& j, const CssElem* stack, uint32_t at, const CssDecl* ua, uint32_t nua,
                          const CssDecl* inl, uint32_t ninl, const BlobStyle& parent, BlobStyle& out, bool& hidden)
{
    const CssElem& e = stack[at];
    uint32_t nh = 0;
    uint32_t want[kClassAttrMax + 2];
    uint32_t nw = 0;
    want[nw++] = 0;
    want[nw++] = e.type;
    for (uint8_t c = 0; c < e.ncls; c++)
        want[nw++] = e.cls[c];
    for (uint8_t si = 0; si < 2; si++) {
        const CssSet* s = set_[si];
        if (!s || !s->keys.n || !pos_[si])
            continue;
        const CssKey* first = s->keys.p;
        const CssKey* end = first + s->keys.n;
        for (uint32_t w = 0; w < nw; w++) {
            const CssKey* q =
                std::lower_bound(first, end, want[w], [](const CssKey& k, uint32_t v) { return k.key < v; });
            for (; q < end && q->key == want[w]; q++) {
                const CssSel& sel = s->sels[q->sel];
                int16_t p = pos_[si][s->rules[sel.rule].sheet];
                uint32_t walk = 1;
                if (p >= 0 && sel_match(*s, sel, stack, at, walk) && nh < cap_)
                    hits_[nh++] = Hit{(uint64_t)(uint16_t)p << 32 | sel.rule, sel.rule, sel.spec, si, 0};
                if (j.step(walk))
                    return ReadStatus::Time;
            }
        }
    }
    std::sort(hits_, hits_ + nh,
              [](const Hit& x, const Hit& y) { return x.spec != y.spec ? x.spec < y.spec : x.order < y.order; });
    CssCascaded cv;
    for (uint32_t i = 0; i < nua; i++)
        cv.put(ua[i]);
    for (uint32_t h = 0; h < nh; h++) {
        const CssSet* s = set_[hits_[h].set];
        const CssRule& r = s->rules[hits_[h].rule];
        for (uint32_t d = 0; d < r.ndecl; d++)
            cv.put(s->decls[r.decl + d]);
    }
    for (uint32_t i = 0; i < ninl; i++)
        cv.put(inl[i]);
    compute(cv, parent, out, hidden);
    return ReadStatus::Ok;
}

}
