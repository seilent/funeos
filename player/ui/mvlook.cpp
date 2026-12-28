#include "mvlook.h"

#include <algorithm>
#include <iterator>
#include <set>
#include <unordered_map>

#include "../gfx/bidi.h"
#include "../lib/util.h"
#include "tokens.h"

namespace fd {

namespace {

constexpr uint8_t kClassicRow = 0, kClassicBig = 1, kClassicColumn = 2, kClassicLead = 3, kClassicSteps = 4,
                  kClassicWord = 5;

constexpr MvLayout classic_row()
{
    MvLayout k;
    k.form = MvForm::Row;
    k.part[0] = {MvPlace::Row, kHalf, tok::mvSmallY, 0};
    k.size = tok::mvLyric;
    k.in_ms = tok::motion_mvSmallIn;
    k.move_ms = tok::motion_saverWordFadeIn;
    k.out_ms = tok::motion_mvOut;
    k.widen = tok::mvWiden;
    k.widen_ms = tok::motion_mvWiden;
    k.west = kClassicSteps;
    return k;
}

constexpr MvLayout classic_big()
{
    MvLayout k;
    k.form = MvForm::BigRow;
    k.part[0] = {MvPlace::Row, kHalf, tok::mvBigY, 0};
    k.size = tok::mvChorus;
    k.move_ms = tok::motion_saverWordFadeIn;
    k.out_ms = tok::motion_mvOut;
    k.west = kClassicWord;
    return k;
}

constexpr MvLayout classic_column()
{
    MvLayout k;
    k.form = MvForm::Column;
    k.size = tok::mvLyric;
    k.fallback = kClassicRow;
    k.in_ms = tok::motion_mvScatterIn;
    k.move_ms = tok::motion_mvScatterMove;
    k.out_ms = tok::motion_mvOut;
    k.offset_em = tok::mvScatter;
    k.rules = true;
    return k;
}

constexpr MvLayout classic_lead()
{
    MvLayout k;
    k.form = MvForm::Lead;
    k.size = tok::mvLyric;
    k.lead = tok::mvLead;
    k.lead_gap = tok::mvLeadGap;
    k.fallback = kClassicBig;
    k.in_ms = tok::motion_mvLeadStep;
    k.move_ms = 2 * tok::motion_mvLeadStep;
    k.out_ms = tok::motion_mvOut;
    return k;
}

constexpr MvLayout classic_steps()
{
    MvLayout k = classic_column();
    k.form = MvForm::Row;
    k.turned = MvTurned::Steps;
    k.fallback = kMvNone;
    k.min_size = fx_int(18);
    k.lines = 3;
    return k;
}

constexpr MvLayout classic_word()
{
    MvLayout k;
    k.form = MvForm::Row;
    k.turned = MvTurned::Word;
    k.alone = kClassicBig;
    k.size = tok::mvLyric;
    k.min_size = fx_int(18);
    k.lead = tok::mvLead;
    k.lead_gap = tok::mvLeadGap;
    k.lines = 3;
    k.fade = true;
    k.in_ms = 2 * tok::motion_mvLeadStep;
    k.move_ms = k.in_ms;
    k.out_ms = tok::motion_mvOut;
    return k;
}

constexpr MvLayout kClassicLayouts[] = {classic_row(),
                                        classic_big(),
                                        classic_column(),
                                        classic_lead(),
                                        classic_steps(),
                                        classic_word()};

constexpr MvEvent mv_over(MvEvKind kind)
{
    MvEvent e;
    e.kind = kind;
    return e;
}

constexpr MvEvent kClassicEvents[] = {mv_over(MvEvKind::Flash), mv_over(MvEvKind::Card)};

constexpr MvLook classic_look()
{
    MvLook k;
    k.style = MvStyle::Classic;
    k.word = "classic";
    k.shown = "classic";
    k.layouts = kClassicLayouts;
    k.n_layouts = (uint8_t)std::size(kClassicLayouts);
    for (auto& r : k.role)
        r[0] = r[1] = kMvNone;
    k.role[(int)MvRole::Verse][0] = kClassicRow;
    k.role[(int)MvRole::Verse][1] = kClassicColumn;
    k.role[(int)MvRole::Chorus][0] = kClassicBig;
    k.role[(int)MvRole::Chorus][1] = kClassicLead;
    k.events = kClassicEvents;
    k.n_events = (uint16_t)std::size(kClassicEvents);
    k.exact_repeat = true;
    k.layers = 7;
    return k;
}

constexpr MvLook kClassic = classic_look();
static_assert(mv_valid(kClassic), "every id in the look is in range");

constexpr const MvLook* kLooks[] = {&kClassic, &kMvSoftFocus, &kMvHeadline, &kMvPillars, &kMvLetterbox, &kMvManuscript,
                                    &kMvGrayscale, &kMvStage, &kMvTape, &kMvPoster, &kMvHud};
static_assert(std::size(kLooks) == (size_t)MvStyle::Count, "every mv style has its look entry");

bool particle(uint32_t c)
{
    return c == 0x306F || c == 0x304C || c == 0x3092 || c == 0x306B || c == 0x3078 || c == 0x3068 || c == 0x3067 ||
           c == 0x3082 || c == 0x306E || c == 0x3088 || c == 0x306D;
}

double median_of(std::vector<int64_t> v)
{
    if (v.empty())
        return 0;
    std::sort(v.begin(), v.end());
    size_t n = v.size();
    return n % 2 ? (double)v[n / 2] : (v[n / 2 - 1] + v[n / 2]) / 2.0;
}

}

const MvLook& mv_look(MvStyle s) { return (size_t)s < std::size(kLooks) ? *kLooks[(size_t)s] : kClassic; }

const char* mv_style_word(MvStyle s) { return mv_look(s).word; }

const char* mv_style_shown(MvStyle s) { return mv_look(s).shown; }

bool mv_style_of(std::string_view word, MvStyle& s)
{
    for (size_t i = 0; i < std::size(kLooks); i++)
        if (word == kLooks[i]->word) {
            s = (MvStyle)i;
            return true;
        }
    return false;
}

const MvLayout& mv_layout(const MvLook& k, uint8_t id) { return k.layouts[id < k.n_layouts ? id : 0]; }

uint8_t mv_role_layout(const MvLook& k, MvRole r, bool kana)
{
    uint8_t id = r < MvRole::Count ? k.role[(int)r][kana] : kMvNone;
    return id != kMvNone ? id : k.role[(int)MvRole::Verse][kana];
}

int32_t mv_gap_ms(const MvLook& k) { return k.gap_ms > 0 ? k.gap_ms : tok::motion_mvGap >> kFxBits; }

std::string mv_chorus_key(std::string_view norm)
{
    std::string k(norm);
    const char *c = k.data(), *e = c + k.size(), *last = c;
    size_t n = 0;
    uint32_t cp = 0;
    while (c < e) {
        last = c;
        cp = utf8_next(c, e);
        n++;
    }
    if (n >= 2 && particle(cp))
        k.resize((size_t)(last - k.data()));
    return k;
}

bool mark_cp(uint32_t c)
{
    return (c >= 0x300 && c <= 0x36F) || (c >= 0x1AB0 && c <= 0x1AFF) || (c >= 0x1DC0 && c <= 0x1DFF) ||
           (c >= 0x20D0 && c <= 0x20FF) || (c >= 0xFE00 && c <= 0xFE0F) || (c >= 0xFE20 && c <= 0xFE2F) ||
           c == 0x200D || c == 0x3099 || c == 0x309A || (c >= 0xE0100 && c <= 0xE01EF) || c == 0xE31 ||
           (c >= 0xE33 && c <= 0xE3A) || (c >= 0xE47 && c <= 0xE4E) || c == 0xEB1 || (c >= 0xEB3 && c <= 0xEBC) ||
           (c >= 0xEC8 && c <= 0xECE) || deva_sign(c);
}

int mv_units(std::string_view s)
{
    auto latin = [](uint32_t c) {
        return (c | 0x20) - 'a' < 26 || (c >= 0xC0 && c <= 0x24F && c != 0xD7 && c != 0xF7);
    };
    auto vowel = [](uint32_t c) {
        uint32_t l = c | 0x20;
        return l == 'a' || l == 'e' || l == 'i' || l == 'o' || l == 'u' || l == 'y' ||
               (c >= 0xC0 && c <= 0xFF && c != 0xD0 && c != 0xF0 && c != 0xD1 && c != 0xF1 && c != 0xC7 &&
                c != 0xE7 && c != 0xDF && c != 0xDE && c != 0xFE);
    };
    int n = 0, groups = 0;
    bool word = false, prev = false;
    for (const char *c = s.data(), *e = c + s.size(); c < e;) {
        uint32_t cp = utf8_next(c, e);
        if (mark_cp(cp))
            continue;
        if (latin(cp) || (cp == '\'' && word)) {
            if (cp != '\'') {
                bool v = vowel(cp);
                groups += v && !prev;
                prev = v;
            }
            word = true;
            continue;
        }
        if (word)
            n += std::max(1, groups);
        word = prev = false;
        groups = 0;
        n += cp != ' ' && cp != '\t' && cp != 0x3000;
    }
    return n + (word ? std::max(1, groups) : 0);
}

namespace {

struct MvRoleScan {
    std::vector<MvRoleLine>& L;
    const MvLook& k;
    std::vector<char> mark, intro;
    std::vector<int64_t> d;
    std::vector<int> sec;
    int64_t g = 0;
    int intros = 0;
};

std::vector<std::vector<int>> mv_role_runs(MvRoleScan& rs)
{
    std::vector<MvRoleLine>& L = rs.L;
    const MvLook& k = rs.k;
    int n = (int)L.size();
    auto keyed = [&](int i) { return !L[(size_t)i].key.empty(); };
    auto ms = [&](int i) { return L[(size_t)i].ms; };
    std::unordered_map<std::string, int> count;
    for (int i = 0; i < n; i++)
        if (keyed(i))
            count[L[(size_t)i].key]++;
    std::vector<char>& mark = rs.mark;
    mark.assign((size_t)n, 0);
    for (int i = 0; i < n; i++)
        if (keyed(i)) {
            int c = count[L[(size_t)i].key];
            mark[(size_t)i] = L[(size_t)i].lglyphs >= k.key_glyphs && c > 1;
        }
    int64_t g = rs.g = mv_gap_ms(k);
    std::vector<int64_t>& d = rs.d;
    std::vector<int64_t> inner;
    for (int i = 0; i + 1 < n; i++) {
        d.push_back(ms(i + 1) - ms(i));
        if (d.back() <= g)
            inner.push_back(d.back());
    }
    double med = median_of(inner), cut = 1.4 * med;
    auto gap = [&](int i) { return d[(size_t)i] > g; };
    std::vector<int>& sec = rs.sec;
    sec.assign((size_t)n, 0);
    for (int i = 1; i < n; i++)
        sec[(size_t)i] = sec[(size_t)i - 1] + (gap(i - 1) || (med > 0 && (double)d[(size_t)i - 1] >= cut));
    int nsec = sec.back() + 1;
    for (int i = 0; i < n; i++)
        L[(size_t)i].sec = sec[(size_t)i];
    std::vector<std::vector<int>> in_sec((size_t)nsec);
    for (int i = 0; i < n; i++)
        in_sec[(size_t)sec[(size_t)i]].push_back(i);
    std::vector<char> gap_before((size_t)nsec, 0);
    for (int s = 1; s < nsec; s++)
        gap_before[(size_t)s] = gap(in_sec[(size_t)s][0] - 1);
    int64_t ig = k.intro_gap_ms > 0 ? k.intro_gap_ms : g;
    std::vector<char>& intro = rs.intro;
    intro.assign((size_t)n, 0);
    int& intros = rs.intros;
    if (k.intro_lines) {
        if (k.intro_lines < n && d[(size_t)k.intro_lines - 1] > ig)
            intros = k.intro_lines;
    } else {
        for (int i = 0; i + 1 < n; i++)
            if (d[(size_t)i] > ig) {
                intros = i + 1;
                break;
            }
        if (intros > k.intro_cap)
            intros = 0;
    }
    if (intros && !k.intro_over_chorus && std::any_of(mark.begin(), mark.begin() + intros, [](char m) { return m; }))
        intros = 0;
    for (int i = 0; i < intros; i++)
        intro[(size_t)i] = 1;
    std::vector<char> marked((size_t)nsec, 0);
    for (int s = 0; s < nsec; s++)
        for (int i : in_sec[(size_t)s])
            marked[(size_t)s] = marked[(size_t)s] || (mark[(size_t)i] && !intro[(size_t)i]);
    std::vector<std::vector<int>> runs;
    for (int s = 0; s < nsec;) {
        if (!marked[(size_t)s]) {
            s++;
            continue;
        }
        int a = s, j = s;
        for (;;) {
            int c = j + 1;
            while (c < nsec && !marked[(size_t)c] && !gap_before[(size_t)c])
                c++;
            bool apart = false;
            for (int x = j + 1; x <= c && x < nsec; x++)
                apart = apart || gap_before[(size_t)x];
            if (c < nsec && marked[(size_t)c] && !apart && c - j - 1 <= k.join_sections) {
                j = c;
                continue;
            }
            break;
        }
        runs.emplace_back();
        for (int x = a; x <= j; x++)
            for (int i : in_sec[(size_t)x])
                if (!intro[(size_t)i])
                    runs.back().push_back(i);
        s = j + 1;
    }
    if (k.last_span_chorus) {
        int lastgap = -1;
        for (int i = 0; i + 1 < n; i++)
            if (gap(i))
                lastgap = i;
        std::vector<int> tail;
        for (int i = lastgap + 1; i < n; i++)
            if (!intro[(size_t)i])
                tail.push_back(i);
        if (tail.size() >= 4 && std::none_of(tail.begin(), tail.end(), [&](int i) { return mark[(size_t)i]; }))
            runs.push_back(tail);
    }
    for (std::vector<int>& r : runs)
        r.erase(std::remove_if(r.begin(), r.end(), [&](int i) { return intro[(size_t)i]; }), r.end());
    runs.erase(std::remove_if(runs.begin(), runs.end(), [](const std::vector<int>& r) { return r.empty(); }),
               runs.end());
    return runs;
}

struct MvKeyPair {
    std::string_view a, b;
    size_t from = 0, to = 0;
};

std::vector<MvKeyPair> mv_key_pairs(const MvRoleScan& rs, const std::vector<int>& p)
{
    std::vector<MvKeyPair> out;
    size_t prev = p.size();
    for (size_t x = 0; x < p.size(); x++) {
        if (!rs.mark[(size_t)p[x]])
            continue;
        if (prev < p.size())
            out.push_back({rs.L[(size_t)p[prev]].key, rs.L[(size_t)p[x]].key, prev, x});
        prev = x;
    }
    return out;
}

std::vector<std::vector<int>> mv_role_restart(const MvRoleScan& rs, const std::vector<std::vector<int>>& parts)
{
    std::vector<std::vector<MvKeyPair>> pairs;
    for (const std::vector<int>& u : parts)
        pairs.push_back(mv_key_pairs(rs, u));
    auto elsewhere = [&](size_t n, const MvKeyPair& q) {
        for (size_t m = 0; m < pairs.size(); m++)
            for (const MvKeyPair& o : pairs[m])
                if (m != n && o.a == q.a && o.b == q.b)
                    return true;
        return false;
    };
    std::vector<std::vector<int>> out;
    for (size_t n = 0; n < parts.size(); n++) {
        const std::vector<int>& u = parts[n];
        const std::vector<MvKeyPair>& own = pairs[n];
        std::vector<std::string_view> keys;
        if (!own.empty())
            keys.push_back(own[0].a);
        size_t start = 0;
        for (size_t j = 0; j < own.size(); j++) {
            if (keys.size() >= 2 && j + 1 < own.size() && own[j].b == keys[0] && own[j + 1].b == keys[1] &&
                !elsewhere(n, own[j])) {
                out.emplace_back(u.begin() + (std::ptrdiff_t)start, u.begin() + (std::ptrdiff_t)own[j].from + 1);
                start = own[j].to;
                keys.clear();
            }
            keys.push_back(own[j].b);
        }
        out.emplace_back(u.begin() + (std::ptrdiff_t)start, u.end());
    }
    out.erase(std::remove_if(out.begin(), out.end(), [](const std::vector<int>& p) { return p.empty(); }), out.end());
    return out;
}

std::vector<std::vector<int>> mv_role_align(const MvRoleScan& rs, const std::vector<std::vector<int>>& parts)
{
    std::vector<std::vector<int>> pieces = mv_role_restart(rs, parts);
    size_t np = pieces.size();
    std::vector<std::vector<MvKeyPair>> pairs(np);
    std::vector<size_t> lead(np, 0);
    std::vector<int> first(np, -1);
    for (size_t n = 0; n < np; n++) {
        pairs[n] = mv_key_pairs(rs, pieces[n]);
        for (size_t x = 0; x < pieces[n].size() && first[n] < 0; x++)
            if (rs.mark[(size_t)pieces[n][x]]) {
                first[n] = pieces[n][x];
                lead[n] = x;
            }
    }
    std::vector<std::vector<int>> out;
    for (size_t n = 0; n < np; n++) {
        const std::vector<int>& p = pieces[n];
        size_t start = 0;
        if (first[n] >= 0 && !rs.k.entry_at_marking) {
            size_t fewest = SIZE_MAX;
            for (size_t m = 0; m < np; m++)
                if (m != n && first[m] >= 0 && rs.L[(size_t)first[m]].key == rs.L[(size_t)first[n]].key)
                    fewest = std::min(fewest, lead[m]);
            if (lead[n] > fewest)
                start = lead[n];
        }
        for (const MvKeyPair& q : pairs[n]) {
            size_t shortest = SIZE_MAX;
            for (size_t m = 0; m < np; m++)
                for (const MvKeyPair& o : pairs[m])
                    if (m != n && o.a == q.a && o.b == q.b)
                        shortest = std::min(shortest, o.to - o.from - 1);
            if (q.to - q.from - 1 > shortest) {
                out.emplace_back(p.begin() + (std::ptrdiff_t)start, p.begin() + (std::ptrdiff_t)q.from + 1);
                start = q.to;
            }
        }
        out.emplace_back(p.begin() + (std::ptrdiff_t)start, p.end());
    }
    out.erase(std::remove_if(out.begin(), out.end(), [](const std::vector<int>& p) { return p.empty(); }), out.end());
    return out;
}

void mv_role_trim(MvRoleScan& rs, std::vector<std::vector<int>>& runs)
{
    std::vector<MvRoleLine>& L = rs.L;
    const MvLook& k = rs.k;
    int n = (int)L.size();
    const std::vector<char>& mark = rs.mark;
    const std::vector<int>& sec = rs.sec;
    const std::vector<char>& intro = rs.intro;
    auto short_of = [&](int i, int cap) { return L[(size_t)i].lglyphs <= cap; };
    auto ms = [&](int i) { return L[(size_t)i].ms; };
    auto gap = [&rs](int i) { return rs.d[(size_t)i] > rs.g; };
    auto any_mark = [&](const std::vector<int>& r) {
        return std::any_of(r.begin(), r.end(), [&](int i) { return mark[(size_t)i]; });
    };
    std::vector<std::vector<int>> trimmed;
    auto trim = [&](std::vector<int> r) {
        if (k.twin_entry) {
            std::set<std::string> opens;
            for (const std::vector<int>& t : trimmed)
                for (size_t x = 0; x < t.size(); x++)
                    if (mark[(size_t)t[x]] && (x == 0 || sec[(size_t)t[x]] != sec[(size_t)t[x - 1]]))
                        opens.insert(L[(size_t)t[x]].key);
            size_t from = 0;
            for (size_t x = 0; x < r.size(); x++)
                if (mark[(size_t)r[x]] && opens.count(L[(size_t)r[x]].key)) {
                    from = x;
                    break;
                }
            r.erase(r.begin(), r.begin() + (std::ptrdiff_t)from);
        }
        if (k.end_at_marking && !r.empty()) {
            size_t last = r.size() - 1;
            for (size_t x = r.size(); x-- > 0;)
                if (mark[(size_t)r[x]]) {
                    last = x;
                    break;
                }
            r.resize(std::min(r.size(), last + 1));
        }
        if (!r.empty())
            trimmed.push_back(r);
    };
    std::vector<std::vector<int>> parts;
    for (std::vector<int> r : runs) {
        std::sort(r.begin(), r.end());
        if (k.entry_at_marking) {
            size_t first = 0;
            for (size_t x = 0; x < r.size(); x++)
                if (mark[(size_t)r[x]]) {
                    first = x;
                    break;
                }
            size_t keep = first;
            while (keep > 0 && short_of(r[keep - 1], k.call_glyphs) && ms(r[keep]) - ms(r[keep - 1]) <= k.call_ms)
                keep--;
            r.erase(r.begin(), r.begin() + (std::ptrdiff_t)keep);
        }
        std::vector<std::vector<int>> pieces = {r};
        if (k.entry_glyphs && any_mark(r)) {
            pieces.assign(1, std::vector<int>());
            for (int i : r)
                if (short_of(i, k.entry_glyphs))
                    pieces.emplace_back();
                else
                    pieces.back().push_back(i);
            pieces.erase(std::remove_if(pieces.begin(), pieces.end(),
                                        [&](const std::vector<int>& p) { return !any_mark(p); }),
                         pieces.end());
        }
        for (std::vector<int>& p : pieces)
            parts.push_back(std::move(p));
    }
    for (const std::vector<int>& p : mv_role_align(rs, parts))
        trim(p);
    runs = std::move(trimmed);
    std::vector<char> took((size_t)n, 0);
    auto take = [&] {
        std::fill(took.begin(), took.end(), 0);
        for (const std::vector<int>& r : runs)
            for (int i : r)
                took[(size_t)i] = 1;
    };
    if (k.entry_lines) {
        take();
        for (std::vector<int>& r : runs) {
            std::vector<int> back;
            for (int j = r[0] - 1;
                 j >= 0 && (int)back.size() <= k.entry_lines && !took[(size_t)j] && !intro[(size_t)j] && !gap(j); j--) {
                if (short_of(j, k.entry_glyphs)) {
                    r.insert(r.begin(), back.begin(), back.end());
                    for (int i : back)
                        took[(size_t)i] = 1;
                    break;
                }
                back.insert(back.begin(), j);
            }
        }
    }
    if (k.pre_run) {
        std::vector<std::vector<int>> kept;
        for (size_t x = 0; x < runs.size(); x++)
            if (x + 1 == runs.size() || ms(runs[x + 1][0]) - ms(runs[x][0]) > k.pre_span_ms)
                kept.push_back(runs[x]);
        runs = std::move(kept);
    }
    if (k.tail_call) {
        take();
        for (std::vector<int>& r : runs) {
            int end = r.back();
            std::vector<int> add;
            for (int i = end + 1; i < std::min(n, end + 1 + k.tail_call); i++) {
                if (took[(size_t)i] || intro[(size_t)i] || gap(i - 1))
                    break;
                if (short_of(i, k.call_glyphs)) {
                    add.clear();
                    for (int x = end + 1; x <= i; x++)
                        add.push_back(x);
                }
            }
            r.insert(r.end(), add.begin(), add.end());
            for (int i : add)
                took[(size_t)i] = 1;
        }
    }
    if (k.last_line_outro && !runs.empty() &&
        std::find(runs.back().begin(), runs.back().end(), n - 1) != runs.back().end()) {
        runs.back().erase(std::remove(runs.back().begin(), runs.back().end(), n - 1), runs.back().end());
        L[(size_t)n - 1].role = MvRole::Outro;
        L[(size_t)n - 1].forced = true;
        if (runs.back().empty())
            runs.pop_back();
    }
}

void mv_role_spans(MvRoleScan& rs, const std::vector<std::vector<int>>& runs)
{
    std::vector<MvRoleLine>& L = rs.L;
    const MvLook& k = rs.k;
    int n = (int)L.size();
    const std::vector<char>& intro = rs.intro;
    int intros = rs.intros;
    int64_t g = rs.g;
    auto short_of = [&](int i, int cap) { return L[(size_t)i].lglyphs <= cap; };
    auto ms = [&](int i) { return L[(size_t)i].ms; };
    auto gap = [&rs](int i) { return rs.d[(size_t)i] > rs.g; };
    std::vector<int> inrun((size_t)n, 0);
    for (size_t x = 0; x < runs.size(); x++)
        for (int i : runs[x])
            inrun[(size_t)i] = (int)x + 1;
    for (int i = 0; i < intros; i++) {
        L[(size_t)i].role = MvRole::Intro;
        inrun[(size_t)i] = 0;
    }
    std::vector<std::pair<int, std::vector<int>>> spans;
    std::vector<int> cur;
    int kk = 0;
    for (int i = 0; i < n; i++) {
        if (inrun[(size_t)i]) {
            if (inrun[(size_t)i] != kk) {
                spans.push_back({kk, cur});
                cur.clear();
                kk = inrun[(size_t)i];
            }
            continue;
        }
        if (intro[(size_t)i] || L[(size_t)i].forced)
            continue;
        cur.push_back(i);
    }
    spans.push_back({kk, cur});
    int nruns = (int)runs.size();
    auto none = [&](int i) { return L[(size_t)i].role == MvRole::Count; };
    for (const auto& [sp, idx] : spans) {
        if (idx.empty())
            continue;
        for (int i : idx)
            L[(size_t)i].span = sp;
        if (sp < nruns) {
            int64_t e = ms(runs[(size_t)sp][0]), ps = k.pre_span_ms;
            std::vector<int> pre;
            for (size_t x = idx.size(); x-- > 0;) {
                if (!ps || e - ms(idx[x]) > ps)
                    break;
                pre.insert(pre.begin(), idx[x]);
            }
            if (pre.empty() && ps && e - ms(idx.back()) <= 2 * ps)
                pre.push_back(idx.back());
            for (int i : pre) {
                L[(size_t)i].role = MvRole::Pre;
                L[(size_t)i].run = sp + 1;
            }
            if (!pre.empty() && k.pre_end &&
                (!k.pre_end_glyphs || short_of(pre.back(), k.pre_end_glyphs)))
                L[(size_t)pre.back()].role = MvRole::PreEnd;
        }
        if (sp >= 1 && k.post) {
            int64_t last = ms(runs[(size_t)sp - 1].back());
            for (int i : idx) {
                if (!none(i) || ms(i) - last > k.post_span_ms)
                    break;
                L[(size_t)i].role = MvRole::Post;
                L[(size_t)i].run = sp;
            }
        }
        if (k.gap_end && sp < nruns) {
            int i = idx.back();
            if (none(i) && i + 1 < n && gap(i) && inrun[(size_t)i + 1])
                L[(size_t)i].role = MvRole::GapEnd;
        }
        for (const MvSpanRole& r : k.span_roles)
            if (r.span == sp && r.role != MvRole::Count)
                for (int i : idx)
                    if (none(i))
                        L[(size_t)i].role = r.role;
        if (nruns >= 2 && sp == nruns - 1) {
            std::vector<int> rest;
            for (int i : idx)
                if (none(i))
                    rest.push_back(i);
            size_t from = rest.size();
            if (!k.no_last_verse && !rest.empty()) {
                int64_t best = -1;
                for (size_t x = 0; x + 1 < rest.size(); x++) {
                    int64_t t = ms(rest[x + 1]) - ms(rest[x]);
                    if (t > g && t > best) {
                        best = t;
                        from = x + 1;
                    }
                }
                if (best < 0)
                    from = rest.size() / 2;
            }
            for (size_t x = 0; x < rest.size(); x++)
                L[(size_t)rest[x]].role = x >= from ? MvRole::LastVerse : MvRole::Bridge;
        }
        for (int i : idx)
            if (none(i))
                L[(size_t)i].role = sp == nruns && nruns ? MvRole::Outro : MvRole::Verse;
    }
    for (size_t x = 0; x < runs.size(); x++) {
        for (int i : runs[x]) {
            L[(size_t)i].role = MvRole::Chorus;
            L[(size_t)i].run = (int)x + 1;
        }
        int last = runs[x].back();
        if (k.tail && (!k.tail_glyphs || short_of(last, k.tail_glyphs)))
            L[(size_t)last].role = MvRole::Tail;
    }
}

}

std::vector<std::vector<int>> mv_roles(std::vector<MvRoleLine>& L, const MvLook& k)
{
    int n = (int)L.size();
    for (MvRoleLine& l : L) {
        l.role = MvRole::Count;
        l.run = 0;
        l.sec = 0;
        l.span = -1;
        l.forced = false;
    }
    if (n == 0)
        return {};
    MvRoleScan rs{L, k};
    std::vector<std::vector<int>> runs = mv_role_runs(rs);
    mv_role_trim(rs, runs);
    mv_role_spans(rs, runs);
    return runs;
}

}
