#include "fetchnames.h"

#include <algorithm>
#include <iterator>
#include <set>
#include <string_view>

#include "../lib/util.h"
#include "jahan.h"
#include "unitab.h"

namespace fd {

namespace {

using U = std::u32string;
using V = std::u32string_view;

constexpr size_t kNo = U::npos;
constexpr char32_t kSBase = 0xAC00, kLBase = 0x1100, kVBase = 0x1161, kTBase = 0x11A7;
constexpr uint32_t kLCount = 19, kVCount = 21, kTCount = 28, kNCount = kVCount * kTCount, kSCount = kLCount * kNCount;
constexpr size_t kMinLines = 5;
constexpr int kGateLines = 3, kGatePct = 30, kTransLines = 4, kTransPct = 10, kFuriGroups = 6, kFuriPct = 25;
constexpr int64_t kDigitsMax = 1000000000000000LL;

constexpr V kMarks[] = {U"cover", U"covered", U"カバー", U"歌ってみた", U"うたってみた", U"弾き語り", U"short", U"shorts",
                        U"mv", U"m/v", U"music video", U"full", U"フル", U"vtuber", U"歌枠", U"新人vtuber"};
constexpr V kLabels[] = {U"作词", U"作詞", U"作曲", U"编曲", U"編曲", U"词", U"詞", U"曲", U"词曲",
                         U"制作人", U"混音", U"母带", U"和声", U"吉他", U"贝斯", U"鼓", U"弦乐", U"录音",
                         U"监制", U"出品", U"发行", U"原唱", U"歌唱", U"演唱", U"演唱者", U"唄", U"翻译",
                         U"打击乐", U"音乐总监", U"op", U"sp", U"lyrics", U"composer", U"arranger"};
constexpr V kMixLabels[] = {U"翻唱", U"时轴", U"時軸", U"校对", U"校對", U"编", U"編", U"by", U"翻譯", U"歌词",
                            U"歌詞", U"后期", U"混缩", U"制作", U"製作", U"策划", U"统筹", U"文案", U"美工",
                            U"曲绘", U"调教", U"调校", U"pv", U"视频", U"封面", U"演奏", U"键盘", U"原曲",
                            U"vocal", U"vocals", U"mix", U"mixing", U"master", U"mastering", U"illust", U"movie",
                            U"music", U"lyric", U"arrange", U"arrangement", U"编写", U"人声", U"配唱", U"填词",
                            U"填詞", U"改词", U"词作", U"曲作", U"出品人", U"版权"};
constexpr V kBareLabels[] = {U"作词", U"作詞", U"作曲", U"编曲", U"編曲", U"词", U"曲", U"词曲",
                             U"翻译", U"翻唱", U"混音", U"和声", U"演唱", U"原唱", U"填词"};
constexpr V kChannel[] = {U"official", U"Official", U"OFFICIAL", U"channel", U"Channel", U"公式", U"チャンネル"};
constexpr std::pair<char32_t, char32_t> kQuotes[] = {
    {0x2018, 0x2019}, {0x201C, 0x201D}, {0x300C, 0x300D}, {0x300E, 0x300F}, {'"', '"'}, {'\'', '\''}};

template <size_t N> size_t run_of(const uint32_t (&at)[N], char32_t c)
{
    return (size_t)(std::upper_bound(at, at + N, (uint32_t)c) - at) - 1;
}

uint8_t prop(char32_t c) { return kUniPropVal[run_of(kUniPropAt, c)]; }

uint8_t ccc(char32_t c) { return kUniCccVal[run_of(kUniCccAt, c)]; }

uint8_t cls(char32_t c) { return prop(c) & kUniClass; }

bool cased(char32_t c) { return prop(c) & kUniCased; }

bool ignorable(char32_t c) { return prop(c) & kUniIgnorable; }

bool punct_sym(char32_t c)
{
    uint8_t k = cls(c);
    return k == kUniPc || k == kUniP || k == kUniS;
}

bool word_char(char32_t c)
{
    uint8_t k = cls(c);
    return k == kUniL || k == kUniM || k == kUniNd || k == kUniN || k == kUniPc;
}

bool white(char32_t c)
{
    return (c >= 0x09 && c <= 0x0D) || c == 0x20 || c == 0x85 || c == 0xA0 || c == 0x1680 ||
           (c >= 0x2000 && c <= 0x200A) || c == 0x2028 || c == 0x2029 || c == 0x202F || c == 0x205F || c == 0x3000;
}

bool kws(char32_t c) { return (c >= 0x09 && c <= 0x0D) || (c >= 0x1C && c <= 0x1F) || (prop(c) & kUniSpace); }

bool term(char32_t c) { return (c >= 0x0A && c <= 0x0D) || c == 0x85 || c == 0x2028 || c == 0x2029; }

bool latin(char32_t c)
{
    return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= 0xC0 && c <= 0x24F);
}

bool latin_ci(char32_t c)
{
    return latin(c) || std::binary_search(std::begin(kUniLatinCi), std::end(kUniLatinCi), (uint32_t)c);
}

bool edge(char32_t c) { return c == ' ' || c == '-' || c == '/' || c == 0xFF0F; }

bool ci(char32_t c, char p)
{
    if (c == (unsigned char)p)
        return true;
    if (p < 'a' || p > 'z')
        return false;
    if (c == (char32_t)(p - 32))
        return true;
    for (size_t i = 0; i < std::size(kUniCiCp); i++)
        if (c == kUniCiCp[i] && kUniCiTo[i] == (uint8_t)p)
            return true;
    return false;
}

size_t word(const U& s, size_t i, const char* w)
{
    if (i == kNo)
        return kNo;
    for (; *w; w++, i++)
        if (i >= s.size() || !ci(s[i], *w))
            return kNo;
    return i;
}

size_t lit(const U& s, size_t i, V w)
{
    if (i == kNo || i > s.size() || s.size() - i < w.size())
        return kNo;
    return std::equal(w.begin(), w.end(), s.begin() + (std::ptrdiff_t)i) ? i + w.size() : kNo;
}

size_t skip_white(const U& s, size_t i)
{
    while (i < s.size() && white(s[i]))
        i++;
    return i;
}

bool at_end(const U& s, size_t i)
{
    size_t n = s.size();
    if (i == n)
        return true;
    if (i + 1 == n)
        return term(s[i]) && !(s[i] == '\n' && i > 0 && s[i - 1] == '\r');
    return i + 2 == n && s[i] == '\r' && s[i + 1] == '\n';
}

bool after(const U& s, size_t i)
{
    if (at_end(s, i))
        return true;
    char32_t c = s[i];
    return white(c) || c == '.' || c == 0x3002 || c == ':' || c == 0xFF1A;
}

template <class F> U trim_if(const U& s, F f)
{
    size_t a = 0, b = s.size();
    while (a < b && f(s[a]))
        a++;
    while (b > a && f(s[b - 1]))
        b--;
    return s.substr(a, b - a);
}

U ktrim(const U& s) { return trim_if(s, kws); }

U wtrim(const U& s) { return trim_if(s, white); }

U collapse(const U& s)
{
    U out;
    for (size_t i = 0; i < s.size();) {
        if (white(s[i])) {
            out += U' ';
            i = skip_white(s, i);
        } else {
            out += s[i++];
        }
    }
    return out;
}

U no_space(const U& s)
{
    U out;
    for (char32_t c : s)
        if (c != ' ')
            out += c;
    return out;
}

template <class F> size_t seek(const U& s, F m, size_t& end)
{
    for (size_t i = 0; i < s.size(); i++)
        if ((end = m(s, i)) != kNo)
            return i;
    return kNo;
}

template <class F> U rewrite(const U& s, F m, V with)
{
    U out;
    size_t i = 0, from = 0;
    while (i < s.size()) {
        size_t e = m(s, i);
        if (e == kNo) {
            i++;
            continue;
        }
        out.append(s, from, i - from);
        out.append(with.begin(), with.end());
        from = i = e;
    }
    out.append(s, from, kNo);
    return out;
}

template <class F> std::vector<U> pieces(const U& s, F m, size_t limit)
{
    std::vector<U> out;
    size_t i = 0, from = 0;
    while (i < s.size() && !(limit && out.size() + 1 == limit)) {
        size_t e = m(s, i);
        if (e == kNo) {
            i++;
            continue;
        }
        out.push_back(s.substr(from, i - from));
        from = i = e;
    }
    out.push_back(s.substr(from));
    return out;
}

void decompose(char32_t c, bool compat, U& out)
{
    if (c >= kSBase && c < kSBase + kSCount) {
        uint32_t s = c - kSBase;
        out += (char32_t)(kLBase + s / kNCount);
        out += (char32_t)(kVBase + s % kNCount / kTCount);
        if (s % kTCount)
            out += (char32_t)(kTBase + s % kTCount);
        return;
    }
    const uint32_t* cps = compat ? kUniKdCp : kUniCdCp;
    size_t n = compat ? std::size(kUniKdCp) : std::size(kUniCdCp);
    const uint32_t* f = std::lower_bound(cps, cps + n, (uint32_t)c);
    if (f == cps + n || *f != c) {
        out += c;
        return;
    }
    size_t i = (size_t)(f - cps);
    uint32_t at = compat ? (uint32_t)kUniKdAt[i] : (uint32_t)kUniCdAt[i];
    uint32_t len = compat ? kUniKdLen[i] : kUniCdLen[i];
    const char* p = (const char*)kUniPool + at;
    const char* end = p + len;
    while (p < end)
        out += (char32_t)utf8_next(p, end);
}

char32_t composite(char32_t a, char32_t b)
{
    if (a >= kLBase && a < kLBase + kLCount && b >= kVBase && b < kVBase + kVCount)
        return kSBase + ((a - kLBase) * kVCount + (b - kVBase)) * kTCount;
    if (a >= kSBase && a < kSBase + kSCount && (a - kSBase) % kTCount == 0 && b > kTBase && b < kTBase + kTCount)
        return a + (b - kTBase);
    size_t lo = 0, hi = std::size(kUniCompA);
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        if (kUniCompA[mid] < a || (kUniCompA[mid] == a && kUniCompB[mid] < b))
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo < std::size(kUniCompA) && kUniCompA[lo] == a && kUniCompB[lo] == b ? (char32_t)kUniCompC[lo] : 0;
}

U normalize(const U& s, bool compat)
{
    U d;
    d.reserve(s.size());
    for (char32_t c : s)
        decompose(c, compat, d);
    for (size_t i = 0; i < d.size();) {
        if (!ccc(d[i])) {
            i++;
            continue;
        }
        size_t j = i;
        while (j < d.size() && ccc(d[j]))
            j++;
        std::stable_sort(d.begin() + (std::ptrdiff_t)i, d.begin() + (std::ptrdiff_t)j,
                         [](char32_t a, char32_t b) { return ccc(a) < ccc(b); });
        i = j;
    }
    if (d.empty())
        return d;
    size_t st = 0, at = 1;
    char32_t sc = d[0];
    int last = ccc(sc) ? 256 : 0;
    for (size_t i = 1; i < d.size(); i++) {
        char32_t c = d[i];
        int k = ccc(c);
        char32_t m = composite(sc, c);
        if (m && (last < k || last == 0)) {
            d[st] = sc = m;
        } else {
            if (!k) {
                st = at;
                sc = c;
            }
            last = k;
            d[at++] = c;
        }
    }
    d.resize(at);
    return d;
}

char32_t low1(char32_t c)
{
    const uint32_t* f = std::upper_bound(std::begin(kUniLowFirst), std::end(kUniLowFirst), (uint32_t)c);
    if (f == std::begin(kUniLowFirst))
        return c;
    size_t i = (size_t)(f - std::begin(kUniLowFirst)) - 1;
    if (c > kUniLowLast[i] || (c - kUniLowFirst[i]) % kUniLowStep[i])
        return c;
    return (char32_t)((int64_t)c + kUniLowDelta[i]);
}

bool final_sigma(const U& s, size_t i, bool spec)
{
    if (!spec) {
        if (i == 0 || !cased(s[i - 1]))
            return false;
        return i + 1 >= s.size() || !cased(s[i + 1]);
    }
    size_t j = i;
    while (j > 0 && ignorable(s[j - 1]))
        j--;
    if (j == 0 || !cased(s[j - 1]))
        return false;
    j = i + 1;
    while (j < s.size() && ignorable(s[j]))
        j++;
    return j == s.size() || !cased(s[j]);
}

U fold_u(const U& s)
{
    U a;
    for (char32_t c : uni_lower(s))
        if (c != '\'')
            a += punct_sym(c) ? U' ' : c;
    return ktrim(collapse(a));
}

U nfold(const U& s) { return uni_lower(collapse(ktrim(uni_nfkc(s)))); }

U key_u(const U& s) { return no_space(fold_u(nfold(s))); }

size_t m_covered(const U& s, size_t i)
{
    size_t p = skip_white(s, i);
    while (p < s.size() && (s[p] == '-' || s[p] == '(' || s[p] == 0xFF08 || s[p] == 0xFD3E || s[p] == '/'))
        p++;
    p = word(s, skip_white(s, p), "covered");
    if (p == kNo)
        return kNo;
    size_t q = skip_white(s, p);
    if (q == p || (q = word(s, q, "by")) == kNo || (q < s.size() && word_char(s[q])))
        return kNo;
    while (q < s.size() && !term(s[q]))
        q++;
    return at_end(s, q) ? q : kNo;
}

size_t m_cover_paren(const U& s, size_t i)
{
    size_t p = skip_white(s, i);
    if (p >= s.size() || (s[p] != '(' && s[p] != 0xFF08))
        return kNo;
    p = word(s, skip_white(s, p + 1), "cover");
    if (p == kNo)
        return kNo;
    p = skip_white(s, p);
    return p < s.size() && (s[p] == ')' || s[p] == 0xFF09) ? p + 1 : kNo;
}

size_t m_feat(const U& s, size_t i)
{
    size_t p = skip_white(s, i);
    if (p < s.size() && (s[p] == '(' || s[p] == 0xFF08))
        p = skip_white(s, p + 1);
    size_t q = word(s, p, "feat");
    if (q != kNo && q < s.size() && s[q] == '.')
        q++;
    if (q == kNo)
        q = word(s, p, "ft.");
    if (q == kNo)
        return kNo;
    q = skip_white(s, q);
    while (q < s.size() && s[q] != ')' && s[q] != 0xFF09)
        q++;
    if (q < s.size())
        q++;
    q = skip_white(s, q);
    return at_end(s, q) ? q : kNo;
}

size_t m_sep(const U& s, size_t i)
{
    if (s[i] == 0xFF0F)
        return i + 1;
    size_t p = skip_white(s, i);
    if (p == i || p >= s.size() || (s[p] != '/' && s[p] != '-'))
        return kNo;
    size_t q = skip_white(s, p + 1);
    return q > p + 1 ? q : kNo;
}

bool hash_char(char32_t c)
{
    return !white(c) && c != '#' && c != 0xFF03 && c != 0x300C && c != 0x300D && c != 0x300E && c != 0x300F &&
           c != '(' && c != ')' && c != 0xFF08 && c != 0xFF09;
}

size_t m_hash_run(const U& s, size_t i)
{
    size_t p = i;
    bool one = false;
    for (;;) {
        size_t q = skip_white(s, p);
        if (q == p || q >= s.size() || (s[q] != '#' && s[q] != 0xFF03))
            break;
        size_t r = q + 1;
        while (r < s.size() && hash_char(s[r]))
            r++;
        if (r == q + 1)
            break;
        p = r;
        one = true;
    }
    if (!one)
        return kNo;
    size_t e = skip_white(s, p);
    return at_end(s, e) ? e : kNo;
}

size_t m_bar(const U& s, size_t i) { return s[i] == 0xFF5C || s[i] == '|' || s[i] == 0x2502 ? i + 1 : kNo; }

size_t m_full_covered(const U& s, size_t i)
{
    size_t p = skip_white(s, i);
    if (p == i)
        return kNo;
    size_t q = word(s, p, "full");
    if (q == kNo)
        q = lit(s, p, U"フル");
    if (q == kNo)
        return kNo;
    size_t r = word(s, skip_white(s, q), "covered");
    if (r == kNo)
        return kNo;
    size_t t = skip_white(s, r);
    return t > r && word(s, t, "by") != kNo ? q : kNo;
}

size_t m_version(const U& s, size_t i)
{
    size_t p = skip_white(s, i);
    if (p < s.size() && (s[p] == '(' || s[p] == 0xFF08 || s[p] == '[' || s[p] == 0x3010))
        p = skip_white(s, p + 1);
    if (p > 0 && latin_ci(s[p - 1]))
        return kNo;
    size_t q = word(s, p, "full");
    if (q == kNo)
        q = lit(s, p, U"フル");
    if (q == kNo)
        q = word(s, p, "short");
    if (q == kNo)
        q = lit(s, p, U"ショート");
    if (q == kNo)
        q = word(s, p, "tv");
    if (q == kNo)
        return kNo;
    q = skip_white(s, q);
    size_t r = word(s, q, "ver");
    if (r != kNo) {
        size_t t = word(s, r, "sion");
        if (t != kNo)
            r = t;
        if (r < s.size() && s[r] == '.')
            r++;
    }
    if (r == kNo)
        r = word(s, q, "size");
    if (r == kNo)
        r = lit(s, q, U"サイズ");
    if (r == kNo)
        r = lit(s, q, U"バージョン");
    if (r == kNo)
        return kNo;
    r = skip_white(s, r);
    if (r < s.size() && (s[r] == ')' || s[r] == 0xFF09 || s[r] == ']' || s[r] == 0x3011))
        r++;
    return r;
}

size_t m_mv_tail(const U& s, size_t i)
{
    size_t p = skip_white(s, i);
    if (p == i)
        return kNo;
    for (const char* w : {"mv", "m/v"}) {
        size_t q = word(s, p, w);
        if (q != kNo && at_end(s, q = skip_white(s, q)))
            return q;
    }
    size_t q = word(s, p, "music");
    if (q == kNo)
        return kNo;
    size_t r = skip_white(s, q);
    if (r == q || (r = word(s, r, "video")) == kNo)
        return kNo;
    r = skip_white(s, r);
    return at_end(s, r) ? r : kNo;
}

bool cover_open(char32_t c) { return c == '(' || c == 0xFF08 || c == '[' || c == 0x3010 || c == 0x3016; }

bool cover_close(char32_t c) { return c == ')' || c == 0xFF09 || c == ']' || c == 0x3011 || c == 0x3017; }

size_t m_cover_bracket(const U& s, size_t i)
{
    if (!cover_open(s[i]))
        return kNo;
    size_t c = i + 1;
    while (c < s.size() && !cover_close(s[c]))
        c++;
    if (c >= s.size())
        return kNo;
    bool hit = false;
    for (size_t k = i + 1; k < c && !hit; k++)
        hit = lit(s, k, U"カバー") != kNo || word(s, k, "cover") != kNo || lit(s, k, U"歌ってみた") != kNo;
    if (!hit)
        return kNo;
    size_t e = c + 1, p = skip_white(s, e), q;
    if (p > e && (q = word(s, p, "by")) != kNo && q < s.size() && white(s[q])) {
        size_t r = q + 1;
        while (r < s.size() && !term(s[r]))
            r++;
        if (at_end(s, r))
            return r;
    }
    return e;
}

bool bracket_open(char32_t c)
{
    return c == '(' || c == 0xFF08 || c == '[' || c == 0x3010 || c == 0x300A || c == 0x3008 || c == '<' || c == 0x3016;
}

bool bracket_close(char32_t c)
{
    return c == ')' || c == 0xFF09 || c == ']' || c == 0x3011 || c == 0x300B || c == 0x3009 || c == '>' || c == 0x3017;
}

size_t m_brackets(const U& s, size_t i)
{
    if (!bracket_open(s[i]))
        return kNo;
    size_t c = i + 1;
    while (c < s.size() && !bracket_close(s[c]))
        c++;
    return c < s.size() ? c + 1 : kNo;
}

size_t m_kana_word(const U& s, size_t i)
{
    size_t e;
    if ((i == 0 || s[i - 1] < 0x30A0 || s[i - 1] > 0x30FF) && (e = lit(s, i, U"カバー")) != kNo && after(s, e))
        return e;
    if ((e = lit(s, i, U"を歌ってみた")) != kNo && after(s, e))
        return e;
    if ((e = lit(s, i, U"歌ってみた")) != kNo && after(s, e))
        return e;
    return kNo;
}

size_t m_cover_word(const U& s, size_t i)
{
    if (i > 0 && latin_ci(s[i - 1]))
        return kNo;
    size_t e = word(s, i, "cover");
    return e != kNo && after(s, e) ? e : kNo;
}

size_t m_tag_tail(const U& s, size_t i)
{
    size_t p = skip_white(s, i);
    char32_t open = p < s.size() ? s[p] : 0;
    char32_t close = open == 0x3010 ? 0x3011 : open == '[' ? ']' : 0;
    if (!close)
        return kNo;
    size_t q = p + 1;
    while (q < s.size() && s[q] != open && s[q] != close)
        q++;
    if (q >= s.size() || s[q] != close)
        return kNo;
    q = skip_white(s, q + 1);
    return at_end(s, q) ? q : kNo;
}

bool marked(const U& s)
{
    U t = uni_lower(trim_if(collapse(uni_nfkc(s)), [](char32_t c) { return c == ' '; }));
    return std::any_of(std::begin(kMarks), std::end(kMarks), [&t](V m) { return t == m; });
}

bool bare_u(const U& s0, U& out)
{
    U s = ktrim(s0);
    size_t n = s.size(), first_term = 0;
    while (first_term < n && !term(s[first_term]))
        first_term++;
    for (size_t e = n; e >= 1; e--) {
        if (white(s[e - 1]) || e - 1 > first_term)
            continue;
        size_t q = e;
        while (q < n && white(s[q]))
            q++;
        bool ok = false;
        if (q > e)
            for (V w : kChannel) {
                size_t r = lit(s, q, w);
                ok = ok || (r != kNo && at_end(s, r));
            }
        size_t r = lit(s, e, U"/公式");
        if (ok || (r != kNo && at_end(s, r))) {
            out = ktrim(s.substr(0, e));
            return true;
        }
    }
    return false;
}

U tails_u(const U& s)
{
    U t = s;
    for (size_t (*m)(const U&, size_t) : {m_covered, m_cover_paren, m_feat}) {
        U r = trim_if(ktrim(rewrite(t, m, U" ")), edge);
        if (!r.empty())
            t = r;
    }
    return trim_if(t, edge);
}

bool split_u(const U& title, const U& artist, U& left, U& right)
{
    std::vector<U> parts = pieces(tails_u(title), m_sep, 0);
    if (parts.size() < 2)
        return false;
    U l = trim_if(parts[0], edge), r = tails_u(trim_if(parts[1], edge));
    if (l.empty() || r.empty())
        return false;
    if (no_space(nfold(l)) == no_space(nfold(artist)))
        return false;
    U f = nfold(r);
    size_t p = word(f, 0, "cover");
    if (p == kNo)
        p = lit(f, 0, U"カバー");
    if (p == kNo)
        p = lit(f, 0, U"歌ってみた");
    bool bare = p != kNo && (p == f.size() || white(f[p]));
    if (bare && (p == f.size() || std::none_of(f.begin() + (std::ptrdiff_t)p + 1, f.end(), term)))
        return false;
    left = std::move(l);
    right = std::move(r);
    return true;
}

bool title_cover(const U& s, size_t i, size_t e)
{
    auto pad = [](char32_t c) { return c == ' ' || c == '\t' || c == 0x3000; };
    size_t b = i;
    while (b > 0 && pad(s[b - 1]))
        b--;
    if (b == 0 || !latin(s[b - 1]))
        return true;
    if (e < s.size() && (s[e] == '.' || s[e] == 0x3002 || s[e] == ':' || s[e] == 0xFF1A))
        return true;
    size_t r = e;
    while (r < s.size() && pad(s[r]))
        r++;
    if (r == s.size())
        return false;
    if (s.size() - r >= 2 && (s[r] == 'b' || s[r] == 'B') && (s[r + 1] == 'y' || s[r + 1] == 'Y') &&
        (s.size() - r == 2 || !latin(s[r + 2])))
        return true;
    return !latin(s[r]);
}

U cover_tail(const U& s, bool title)
{
    size_t e, cut = seek(s, m_kana_word, e);
    for (size_t i = 0; i < s.size();) {
        e = m_cover_word(s, i);
        if (e == kNo) {
            i++;
            continue;
        }
        if (!title || title_cover(s, i, e)) {
            cut = std::min(cut, i);
            break;
        }
        i = e;
    }
    if (cut == kNo)
        return s;
    U t = trim_if(s.substr(0, cut), [](char32_t c) {
        return c == ' ' || c == '\t' || c == 0x3000 || c == '-' || c == '/' || c == 0xFF0F;
    });
    return t.empty() ? s : t;
}

bool skip_part(const U& p, const U& artist)
{
    if (p.empty() || marked(p))
        return true;
    U cut = cover_tail(p, true);
    if (cut != p && marked(cut))
        return true;
    U k = key_u(rewrite(p, m_brackets, U" "));
    if (k.empty())
        return false;
    if (k == key_u(artist))
        return true;
    U b;
    return bare_u(artist, b) && k == key_u(b);
}

U unquote(const U& s)
{
    for (const auto& q : kQuotes) {
        if (s.size() <= 2 || s.front() != q.first || s.back() != q.second)
            continue;
        U inner = s.substr(1, s.size() - 2);
        if (inner.find(q.first) == kNo && inner.find(q.second) == kNo)
            return ktrim(inner);
    }
    return s;
}

U math(const U& s)
{
    U out;
    for (char32_t c : s)
        out += c >= 0x1D400 && c <= 0x1D7FF ? uni_nfkc(U(1, c)) : U(1, c);
    return out;
}

U base_u(const U& name)
{
    U b = ktrim(name);
    for (;;) {
        size_t e, at = seek(b, m_tag_tail, e);
        if (at == kNo)
            break;
        U rest = ktrim(b.substr(0, at));
        if (rest.empty())
            break;
        b = std::move(rest);
    }
    return b;
}

size_t neighbor(const U& s, size_t from, int step)
{
    for (size_t i = from; i < s.size(); i += (size_t)step)
        if (!kws(s[i]))
            return i;
    return kNo;
}

bool joint(const U& s, size_t i)
{
    char32_t c = s[i];
    if (c == '/') {
        if (i == 0 || i + 1 >= s.size())
            return false;
        char32_t a = s[i - 1], b = s[i + 1];
        return !kws(a) && !kws(b) && !(latin(a) && latin(b));
    }
    if (c != 0xD7 && c != 'x' && c != 'X')
        return false;
    size_t a = i > 0 ? neighbor(s, i - 1, -1) : kNo, b = neighbor(s, i + 1, 1);
    auto ok = [&s](size_t k) {
        char32_t x = s[k];
        return !latin(x) && x != 0xD7 && x != 'x' && x != 'X' && x != '/';
    };
    return a != kNo && b != kNo && ok(a) && ok(b);
}

std::vector<U> names_split(const U& s)
{
    std::vector<U> parts, out;
    size_t start = 0;
    for (size_t i = 0; i < s.size(); i++)
        if (joint(s, i)) {
            parts.push_back(s.substr(start, i - start));
            start = i + 1;
        }
    if (parts.empty())
        return out;
    parts.push_back(s.substr(start));
    for (const U& p : parts) {
        U t = ktrim(p);
        if (!t.empty())
            out.push_back(std::move(t));
    }
    return out;
}

size_t stamp(const U& s, size_t from)
{
    auto digits = [&s](size_t i) {
        while (i < s.size() && s[i] >= '0' && s[i] <= '9')
            i++;
        return i;
    };
    if (from >= s.size() || s[from] != '[')
        return kNo;
    size_t m = from + 1, i = digits(m);
    if (i == m || i >= s.size() || s[i] != ':')
        return kNo;
    size_t sec = ++i;
    i = digits(sec);
    if (i == sec || i >= s.size())
        return kNo;
    if (s[i] == '.' || s[i] == ':') {
        size_t f = ++i;
        i = digits(f);
        if (i == f || i >= s.size())
            return kNo;
    }
    return s[i] == ']' ? i + 1 : kNo;
}

size_t stamps_end(const U& s)
{
    size_t i = 0, n;
    while ((n = stamp(s, i)) != kNo)
        i = n;
    return i;
}

U body(const U& line) { return line.substr(stamps_end(line)); }

int64_t number(const U& s, size_t a, size_t b)
{
    int64_t v = 0;
    for (; a < b; a++)
        v = std::min<int64_t>(v * 10 + (int64_t)(s[a] - '0'), kDigitsMax);
    return v;
}

size_t colon_stamp(const U& s, size_t i, U& out)
{
    auto digits = [&s](size_t k) {
        while (k < s.size() && s[k] >= '0' && s[k] <= '9')
            k++;
        return k;
    };
    if (s[i] != '[')
        return kNo;
    size_t a = digits(i + 1);
    if (a == i + 1 || a >= s.size() || s[a] != ':')
        return kNo;
    size_t b = digits(a + 1);
    if (b - a - 1 < 1 || b - a - 1 > 2 || b >= s.size() || s[b] != ':')
        return kNo;
    size_t c = digits(b + 1);
    if (c - b - 1 < 1 || c - b - 1 > 3 || c >= s.size() || s[c] != ']')
        return kNo;
    out = U(1, '[') + s.substr(i + 1, a - i - 1) + U(1, ':') + s.substr(a + 1, b - a - 1) + U(1, '.') +
          s.substr(b + 1, c - b - 1) + U(1, ']');
    return c + 1;
}

U colon_fix(const U& s)
{
    U out, with;
    size_t i = 0, from = 0;
    while (i < s.size()) {
        size_t e = colon_stamp(s, i, with);
        if (e == kNo) {
            i++;
            continue;
        }
        out.append(s, from, i - from);
        out += with;
        from = i = e;
    }
    out.append(s, from, kNo);
    return out;
}

bool label(const U& t, const V* set, size_t n)
{
    return std::any_of(set, set + n, [&t](V w) { return t == w; });
}

bool ne_credit(const U& text)
{
    U t = wtrim(text);
    size_t i = std::min(t.find(U':'), t.find(U'：'));
    if (i == kNo || i == 0)
        return false;
    U lab = t.substr(0, i);
    if (wtrim(lab).empty())
        return false;
    for (const U& p : pieces(lab, [](const U& s, size_t k) { return s[k] == '/' ? k + 1 : kNo; }, 0))
        if (!label(uni_lower(wtrim(p)), kLabels, std::size(kLabels)))
            return false;
    return true;
}

bool mix_kana(char32_t c)
{
    return (c >= 0x3041 && c <= 0x3096) || (c >= 0x309D && c <= 0x309F) || (c >= 0x30A1 && c <= 0x30FA) ||
           (c >= 0x30FD && c <= 0x30FF) || (c >= 0x31F0 && c <= 0x31FF) || (c >= 0xFF66 && c <= 0xFF6F) ||
           (c >= 0xFF71 && c <= 0xFF9F);
}

bool mix_han(char32_t c)
{
    return (c >= 0x3400 && c <= 0x4DBF) || (c >= 0x4E00 && c <= 0x9FFF) || (c >= 0xF900 && c <= 0xFAFF) ||
           (c >= 0x20000 && c <= 0x3FFFF);
}

bool hiragana(char32_t c) { return (c >= 0x3041 && c <= 0x3096) || c == 0x309D || c == 0x309E; }

bool mix_latin(char32_t c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= 0xFF21 && c <= 0xFF3A) ||
           (c >= 0xFF41 && c <= 0xFF5A);
}

bool japanese(char32_t c)
{
    for (size_t b = 0; b < std::size(kJaHanLo); b++)
        if (c >= kJaHanLo[b] && c <= kJaHanHi[b]) {
            uint32_t bit = kJaHanAt[b] + (uint32_t)(c - kJaHanLo[b]);
            return (kJaHanBits[bit >> 3] >> (bit & 7)) & 1;
        }
    const uint32_t* f = std::upper_bound(std::begin(kJaHanUpFirst), std::end(kJaHanUpFirst), (uint32_t)c);
    if (f == std::begin(kJaHanUpFirst))
        return false;
    return c <= kJaHanUpLast[f - std::begin(kJaHanUpFirst) - 1];
}

bool mix_sep(char32_t c)
{
    return c == '/' || c == 0xFF0F || c == 0x3001 || c == ',' || c == 0xFF0C || c == '&' || c == 0xFF06 || c == 0x30FB;
}

bool label_words(const U& part)
{
    std::vector<bool> ok(part.size() + 1, false);
    ok[0] = true;
    for (size_t i = 0; i < part.size(); i++) {
        if (!ok[i])
            continue;
        for (V w : kLabels)
            if (lit(part, i, w) != kNo)
                ok[i + w.size()] = true;
        for (V w : kMixLabels)
            if (lit(part, i, w) != kNo)
                ok[i + w.size()] = true;
    }
    return ok[part.size()];
}

bool label_part(const U& part)
{
    if (label_words(uni_lower(part)))
        return true;
    char32_t last = part.back();
    return part.size() <= 4 && (last == 0x8BCD || last == 0x8A5E || last == 0x66F2);
}

bool mix_credit(const U& line)
{
    size_t at = kNo;
    for (char32_t c : {U':', U'\uFF1A', U'\u2236', U'\uFE30'})
        at = std::min(at, line.find(c));
    if (at != kNo) {
        U lab = line.substr(0, at);
        if (std::none_of(lab.begin(), lab.end(), mix_kana)) {
            std::vector<U> parts(1);
            for (char32_t c : lab) {
                if (white(c) || mix_sep(c))
                    parts.emplace_back();
                else
                    parts.back() += c;
            }
            bool any = false, all = true;
            for (const U& p : parts)
                if (!p.empty()) {
                    any = true;
                    all = all && label_part(p);
                }
            if (any && all)
                return true;
        }
    }
    if (std::any_of(line.begin(), line.end(), mix_kana))
        return false;
    for (V w : kBareLabels)
        if (line.size() > w.size() && lit(line, 0, w) != kNo && white(line[w.size()]))
            return true;
    return false;
}

std::vector<U> mix_lines(const U& text)
{
    std::vector<U> out;
    for (U raw : pieces(text, [](const U& s, size_t k) { return s[k] == '\n' ? k + 1 : kNo; }, 0)) {
        if (!raw.empty() && raw.back() == '\r')
            raw.pop_back();
        U b = wtrim(body(raw));
        if (b.empty())
            continue;
        if (b[0] == 0x3010) {
            size_t shut = b.find(U'】');
            if (shut != kNo) {
                b = wtrim(b.substr(shut + 1));
                if (b.empty())
                    continue;
            }
        }
        if (!mix_credit(b))
            out.push_back(std::move(b));
    }
    return out;
}

template <class F> int groups(const U& cps, F inside)
{
    int n = 0;
    for (size_t i = 0; i + 1 < cps.size();) {
        char32_t c = cps[i];
        if ((mix_han(c) || c == 0x3005) && (cps[i + 1] == '(' || cps[i + 1] == 0xFF08)) {
            size_t j = i + 2;
            while (j < cps.size() && inside(cps[j]))
                j++;
            if (j > i + 2 && (j == cps.size() || cps[j] == ')' || cps[j] == 0xFF09)) {
                n++;
                i = j + 1;
                continue;
            }
        }
        i++;
    }
    return n;
}

}

std::u32string uni_cps(const std::string& s)
{
    U out;
    const char* p = s.data();
    const char* end = p + s.size();
    while (p < end)
        out += (char32_t)utf8_next(p, end);
    return out;
}

std::string uni_utf8(const std::u32string& s)
{
    std::string out;
    for (char32_t c : s)
        utf8_put(out, c);
    return out;
}

std::u32string uni_nfkc(const std::u32string& s) { return normalize(s, true); }

std::u32string uni_nfc(const std::u32string& s) { return normalize(s, false); }

std::u32string uni_lower(const std::u32string& s)
{
    bool spec = std::any_of(s.begin(), s.end(), [](char32_t c) { return c == kUniLowSpecial || c > 0xFFFF; });
    U out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); i++) {
        char32_t c = s[i];
        if (c == kUniLowSpecial)
            out.append(std::begin(kUniLowSpecialTo), std::end(kUniLowSpecialTo));
        else if (c == 0x3A3)
            out += final_sigma(s, i, spec) ? U'\u03C2' : U'\u03C3';
        else
            out += low1(c);
    }
    return out;
}

bool uni_blank(const std::string& s)
{
    U u = uni_cps(s);
    return std::all_of(u.begin(), u.end(), kws);
}

bool lyric_split(const std::string& title, const std::string& artist, std::string& left, std::string& right)
{
    U l, r;
    if (!split_u(uni_cps(title), uni_cps(artist), l, r))
        return false;
    left = uni_utf8(l);
    right = uni_utf8(r);
    return true;
}

LyricClean lyric_clean(const std::string& title, const std::string& artist)
{
    U a = uni_cps(artist), t = math(uni_cps(title));
    std::vector<U> found;
    size_t e, at = seek(t, m_hash_run, e);
    if (at != kNo) {
        for (size_t i = at; i < e; i++) {
            if (t[i] != '#' && t[i] != 0xFF03)
                continue;
            size_t k = i + 1;
            while (k < e && hash_char(t[k]))
                k++;
            if (k > i + 1)
                found.push_back(t.substr(i + 1, k - i - 1));
            i = k - 1;
        }
        t = t.substr(0, at);
    }
    std::vector<U> parts = pieces(t, m_bar, 0);
    for (U& p : parts)
        p = ktrim(p);
    if (parts.size() > 1) {
        auto keep = std::find_if(parts.begin(), parts.end(), [&a](const U& p) { return !skip_part(p, a); });
        t = keep != parts.end() ? *keep : parts[0];
    }
    t = tails_u(rewrite(t, m_full_covered, U""));
    t = ktrim(rewrite(t, m_version, U" "));
    U r = ktrim(rewrite(t, m_mv_tail, U""));
    if (!r.empty())
        t = r;
    r = ktrim(rewrite(t, m_cover_bracket, U" "));
    if (!r.empty())
        t = r;
    U pl, pr;
    bool pair = split_u(t, a, pl, pr);
    U left = unquote(trim_if(collapse(cover_tail(pair ? pl : t, true)), edge)), right;
    if (pair)
        right = trim_if(collapse(cover_tail(pr, false)), edge);
    LyricClean c;
    c.title = uni_utf8(left);
    c.has_artist = !right.empty();
    c.artist = uni_utf8(right);
    std::set<U> skip = {key_u(a), key_u(left)};
    if (c.has_artist)
        skip.insert(key_u(right));
    std::vector<U> tags;
    for (const U& h : found) {
        bool digits = std::all_of(h.begin(), h.end(), [](char32_t x) { return cls(x) == kUniNd; });
        if (digits || marked(h) || skip.count(key_u(h)) || std::find(tags.begin(), tags.end(), h) != tags.end())
            continue;
        tags.push_back(h);
    }
    for (size_t i = 0; i < tags.size() && i < 3; i++)
        c.tags.push_back(uni_utf8(tags[i]));
    return c;
}

std::string lyric_artist_key(const std::string& s) { return uni_utf8(key_u(uni_cps(s))); }

std::string lyric_fold(const std::string& s) { return uni_utf8(fold_u(uni_cps(s))); }

std::string lyric_tails(const std::string& s) { return uni_utf8(tails_u(uni_cps(s))); }

std::string names_fold(const std::string& s) { return uni_utf8(nfold(uni_cps(s))); }

std::string names_kana(const std::string& s)
{
    U f = nfold(uni_cps(s));
    for (char32_t& c : f)
        if (hiragana(c))
            c += 0x60;
    return uni_utf8(uni_nfc(f));
}

std::vector<std::string> names_variants(const std::string& name)
{
    U plain = ktrim(uni_cps(name)), base = base_u(plain), bare;
    bool has = bare_u(base, bare);
    std::vector<U> all = {base};
    if (has)
        all.push_back(bare);
    for (U& p : names_split(has ? bare : base))
        all.push_back(std::move(p));
    std::vector<std::string> out;
    for (const U& v : all) {
        U t = ktrim(v);
        std::string s = uni_utf8(t);
        if (!t.empty() && t != plain && std::find(out.begin(), out.end(), s) == out.end())
            out.push_back(std::move(s));
    }
    return out;
}

bool names_bare(const std::string& s, std::string& out)
{
    U b;
    if (!bare_u(uni_cps(s), b))
        return false;
    out = uni_utf8(b);
    return true;
}

std::string netease_core(const std::string& s)
{
    U n = uni_nfkc(uni_cps(s)), b;
    std::vector<size_t> shut(n.size() + 1, n.size()), halt(n.size() + 1, n.size());
    for (size_t i = n.size(); i-- > 0;) {
        shut[i] = bracket_close(n[i]) && n[i] != 0x3017 ? i : shut[i + 1];
        halt[i] = term(n[i]) ? i : halt[i + 1];
    }
    for (size_t i = 0; i < n.size();) {
        if (bracket_open(n[i]) && n[i] != 0x3016 && shut[i + 1] < n.size() && shut[i + 1] < halt[i + 1]) {
            b += U' ';
            i = shut[i + 1] + 1;
        } else {
            b += n[i++];
        }
    }
    size_t cut = b.size();
    for (size_t i = 0; i < b.size() && cut == b.size(); i++) {
        char32_t c = b[i];
        if (c == 0xFF0F || c == 0xFF5C || c == '|') {
            cut = i;
        } else if (white(c) && (i == 0 || !white(b[i - 1]))) {
            size_t q = skip_white(b, i);
            if (q < b.size() && (b[q] == '-' || b[q] == '/') && q + 1 < b.size() && white(b[q + 1]))
                cut = i;
        }
    }
    U t = ktrim(b.substr(0, cut));
    std::vector<size_t> ends = {t.size()};
    if (t.size() >= 1 && at_end(t, t.size() - 1))
        ends.push_back(t.size() - 1);
    if (t.size() >= 2 && at_end(t, t.size() - 2))
        ends.push_back(t.size() - 2);
    size_t from = kNo, to = kNo;
    auto take = [&](size_t i, size_t e) {
        if (i < from) {
            from = i;
            to = e;
        }
    };
    for (size_t e : ends) {
        for (V w : {V(U"を歌ってみた"), V(U"歌ってみた"), V(U"歌いました")})
            if (e >= w.size() && lit(t, e - w.size(), w) == e)
                take(e - w.size(), e);
        for (const char* w : {"self cover", "cover", "mv"}) {
            size_t len = std::char_traits<char>::length(w);
            if (e >= len && word(t, e - len, w) == e)
                take(e - len, e);
        }
        size_t k = e;
        while (k > 0 && !white(t[k - 1]))
            k--;
        for (size_t i = k; i + 4 <= e; i++)
            if (word(t, i, "ver.") != kNo) {
                take(i, e);
                break;
            }
    }
    if (from != kNo)
        t = t.substr(0, from) + t.substr(to);
    return uni_utf8(no_space(fold_u(t)));
}

bool netease_text(const std::string& raw, std::string& out, bool& synced)
{
    if (raw.empty())
        return false;
    std::vector<U> lines = pieces(uni_cps(raw), [](const U& s, size_t k) { return s[k] == '\n' ? k + 1 : kNo; }, 0);
    for (U& l : lines) {
        if (!l.empty() && l.back() == '\r')
            l.pop_back();
        if (l.find(U"纯音乐") != kNo)
            return false;
    }
    size_t i = 0;
    while (i < lines.size() && (wtrim(body(lines[i])).empty() || ne_credit(body(lines[i]))))
        i++;
    std::vector<U> kept;
    for (size_t k = i; k < lines.size(); k++)
        kept.push_back(colon_fix(lines[k]));
    size_t stamped = 0, text = 0;
    std::set<int64_t> secs;
    for (const U& l : kept) {
        size_t g = stamps_end(l);
        if (wtrim(g ? l.substr(g) : l).empty())
            continue;
        text++;
        if (!g)
            continue;
        stamped++;
        size_t a = 1, b = a;
        while (l[b] >= '0' && l[b] <= '9')
            b++;
        size_t c = b + 1, d = c;
        while (l[d] >= '0' && l[d] <= '9')
            d++;
        if (secs.size() < kMinLines)
            secs.insert(std::min(number(l, a, b), kDigitsMax) * 60 + number(l, c, d));
    }
    U o;
    synced = stamped >= kMinLines && secs.size() >= kMinLines;
    if (!synced && !text)
        return false;
    for (size_t k = 0; k < kept.size(); k++) {
        if (k)
            o += U'\n';
        o += synced ? kept[k] : wtrim(body(kept[k]));
    }
    out = uni_utf8(o);
    return true;
}

NeMixWhy nemix_check(const std::string& text, bool japan)
{
    int cjk = 0, kana = 0, chinese = 0, han = 0, groups_n = 0, group_lines = 0, outside = 0;
    for (const U& l : mix_lines(uni_cps(text))) {
        bool has_kana = std::any_of(l.begin(), l.end(), mix_kana);
        int hans = 0, out = 0;
        for (char32_t c : l)
            if (mix_han(c)) {
                hans++;
                out += !japanese(c);
            }
        if (has_kana || hans)
            cjk++;
        if (has_kana)
            kana++;
        if (hans)
            han++;
        if (!has_kana && hans >= 2 && out > 0 && std::none_of(l.begin(), l.end(), mix_latin))
            chinese++;
        int g = groups(l, hiragana);
        groups_n += g;
        if (g > 0)
            group_lines++;
        outside += out;
    }
    if (cjk < kGateLines || kana * 100 < kGatePct * cjk)
        return japan ? NeMixWhy::Lang : NeMixWhy::Ok;
    if (chinese >= kTransLines && chinese * 100 >= kTransPct * cjk)
        return NeMixWhy::Translation;
    if (groups_n >= kFuriGroups && group_lines * 100 >= kFuriPct * han)
        return NeMixWhy::Furigana;
    if (outside > 0)
        return NeMixWhy::Han;
    return NeMixWhy::Ok;
}

}
