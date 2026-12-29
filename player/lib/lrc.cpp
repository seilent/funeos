#include "lrc.h"

#include <algorithm>
#include <cctype>
#include <string_view>
#include <utility>

#include "util.h"

namespace fd {

static_assert(kLrcSylCost >= sizeof(LrcWord));
static_assert(kLrcLineCost >= sizeof(LrcLine));
static_assert(kLrcRoleCost >= sizeof(LrcRole));
static_assert(kLrcLineMax < (1u << 15));
static_assert(4 * kLrcTlvBytes + 8 + kLrcLineMax + kLrcSylMax * kLrcSylBytes <= kLrcRecMax);

namespace {

constexpr int64_t kMaxStampMs = 100LL * 3600 * 1000;
constexpr int64_t kMaxOffsetMs = 3600 * 1000;
constexpr size_t kMaxLines = 1024;

bool digits(std::string_view s, size_t lo, size_t hi, int64_t& v)
{
    if (s.size() < lo || s.size() > hi)
        return false;
    v = 0;
    for (char c : s) {
        if (c < '0' || c > '9')
            return false;
        v = v * 10 + (c - '0');
    }
    return true;
}

bool stamp(std::string_view t, int64_t& ms)
{
    size_t c = t.find(':');
    if (c == std::string_view::npos)
        return false;
    std::string_view rest = t.substr(c + 1);
    size_t f = rest.find_first_of(".:");
    int64_t m, s, frac = 0;
    if (!digits(t.substr(0, c), 1, 4, m) || !digits(rest.substr(0, f), 1, 2, s) || s >= 60)
        return false;
    if (f != std::string_view::npos) {
        std::string_view fs = rest.substr(f + 1);
        if (!digits(fs, 1, 3, frac))
            return false;
        for (size_t i = fs.size(); i < 3; i++)
            frac *= 10;
    }
    ms = (m * 60 + s) * 1000 + frac;
    return true;
}

bool offset(std::string_view t, int64_t& ms)
{
    if (t.size() < 7)
        return false;
    for (size_t i = 0; i < 7; i++)
        if (std::tolower((unsigned char)t[i]) != "offset:"[i])
            return false;
    std::string_view v = t.substr(7);
    while (!v.empty() && v.front() == ' ')
        v.remove_prefix(1);
    bool neg = !v.empty() && v.front() == '-';
    if (!v.empty() && (v.front() == '-' || v.front() == '+'))
        v.remove_prefix(1);
    int64_t n;
    if (!digits(v, 1, 7, n))
        return false;
    ms = std::clamp<int64_t>(neg ? -n : n, -kMaxOffsetMs, kMaxOffsetMs);
    return true;
}

size_t next_stamp(std::string_view line, size_t i)
{
    size_t j = i;
    while (j < line.size() && (unsigned char)line[j] <= ' ')
        j++;
    if (j == i || j >= line.size() || line[j] != '[')
        return i;
    size_t e = line.find(']', j);
    int64_t v;
    return e != std::string_view::npos && stamp(line.substr(j + 1, e - j - 1), v) ? j : i;
}

bool word_stamp(std::string_view s, size_t k, size_t& e, int64_t& ms)
{
    char close = s[k] == '<' ? '>' : ']';
    size_t j = k + 1;
    while (j < s.size() && ((s[j] >= '0' && s[j] <= '9') || s[j] == ':' || s[j] == '.'))
        j++;
    if (j >= s.size() || s[j] != close || !stamp(s.substr(k + 1, j - k - 1), ms))
        return false;
    e = j + 1;
    return true;
}

size_t singer_mark(std::string_view s, size_t k)
{
    size_t j = k + 1;
    if (k >= s.size() || std::string_view("vFMD").find(s[k]) == std::string_view::npos)
        return k;
    while (s[k] == 'v' && j < s.size() && s[j] >= '0' && s[j] <= '9')
        j++;
    if ((s[k] == 'v' && j == k + 1) || j - k > 5 || j >= s.size() || s[j] != ':')
        return k;
    j++;
    while (j < s.size() && (unsigned char)s[j] <= ' ')
        j++;
    size_t e;
    int64_t v;
    return j < s.size() && (s[j] == '<' || s[j] == '[') && word_stamp(s, j, e, v) ? j : k;
}

struct Syl {
    uint32_t byte = 0;
    int64_t ms = 0, end = -1;
    bool joins = false;
};

int64_t strip(std::string_view s, std::string& text, std::vector<Syl>& syls, int64_t& first)
{
    std::string gap;
    int64_t open = -1, last = -1;
    bool pend = false, headed = false;
    first = -1;
    size_t k = 0;
    while (k < s.size() && (unsigned char)s[k] <= ' ')
        k++;
    k = singer_mark(s, k);
    while (k < s.size()) {
        unsigned char c = (unsigned char)s[k];
        size_t e = 0;
        int64_t v = 0;
        if ((c == '<' || c == '[') && word_stamp(s, k, e, v)) {
            if (first < 0)
                first = v;
            if (!pend)
                open = v;
            last = v;
            pend = true;
            k = e;
            continue;
        }
        if (c <= ' ') {
            gap += (char)c;
            k++;
            continue;
        }
        if (pend && !syls.empty()) {
            syls.back().end = open;
            syls.back().joins = gap.empty();
        }
        if (!pend)
            text += gap;
        else if (!text.empty() && !gap.empty())
            text += ' ';
        gap.clear();
        if (pend && syls.size() < kLrcSylMax)
            syls.push_back({(uint32_t)text.size(), last, -1, false});
        else if (pend)
            syls.back().end = -1;
        else if (text.empty()) {
            syls.push_back({0, -1});
            headed = true;
        }
        pend = false;
        text += (char)c;
        k++;
    }
    if (syls.size() == 1 && headed)
        syls.clear();
    if (pend && !syls.empty())
        syls.back().end = open;
    return pend ? last : -1;
}

int64_t base_of(const std::vector<int64_t>& stamps, int64_t first)
{
    int64_t base = -1;
    for (int64_t v : stamps)
        if (v <= first && v > base)
            base = v;
    return base < 0 ? stamps[0] : base;
}

int32_t rel(int64_t v, int64_t base) { return (int32_t)std::clamp<int64_t>(v - base, 0, INT32_MAX); }

std::vector<LrcWord> place(const std::vector<Syl>& syls, int64_t base)
{
    std::vector<LrcWord> out;
    out.reserve(syls.size());
    int32_t prev = 0;
    for (const Syl& y : syls) {
        prev = std::max(prev, rel(y.ms, base));
        out.push_back({y.byte, y.joins, prev, y.end < 0 ? -1 : std::max(prev, rel(y.end, base))});
    }
    return out;
}

void move_words(std::vector<LrcWord>& words, int64_t by)
{
    for (LrcWord& w : words) {
        w.ms = (int32_t)std::clamp<int64_t>(w.ms + by, 0, INT32_MAX);
        w.end = (int32_t)std::clamp<int64_t>(w.end + by, 0, INT32_MAX);
    }
}

void rebase(LrcLine& l, int64_t by)
{
    move_words(l.words, by);
    for (LrcRole& r : l.roles)
        move_words(r.words, by);
    if (l.end_ms >= 0)
        l.end_ms = l.end_ms + by >= 0 ? (int32_t)(l.end_ms + by) : -1;
}

void ends(std::vector<LrcWord>& words, int32_t line_end, int64_t next)
{
    for (size_t k = 0; k < words.size(); k++) {
        LrcWord& w = words[k];
        int64_t e = w.end;
        if (e < 0)
            e = k + 1 < words.size() ? words[k + 1].ms : line_end >= 0 ? line_end : next >= 0 ? next : w.ms;
        int64_t cap = k + 1 < words.size() ? std::max(w.ms, words[k + 1].ms) : INT32_MAX;
        w.end = (int32_t)std::clamp<int64_t>(e, w.ms, cap);
    }
}

size_t role_bytes(const LrcRole& r)
{
    std::string_view t = lrc_cut(r.text);
    size_t n = lrc_kept(r.words, t.size());
    return 2 * kLrcTlvBytes + 1 + t.size() + (n ? kLrcTlvBytes + n * kLrcSylBytes : 0);
}

void put16(std::string& b, size_t v)
{
    b += (char)(v & 0xFF);
    b += (char)(v >> 8 & 0xFF);
}

void put32(std::string& b, uint32_t v)
{
    for (int k = 0; k < 4; k++)
        b += (char)(v >> (8 * k) & 0xFF);
}

bool role_kind(std::string_view line, size_t i, LrcRoleKind& kind, std::string_view& body)
{
    static const char* const kRoleTags[] = {"[ro:]", "[tr:]", "[bg:]"};
    static const LrcRoleKind kRoleKinds[] = {LrcRoleKind::Translit, LrcRoleKind::Translation, LrcRoleKind::Background};
    for (int k = 0; k < 3; k++)
        if (line.substr(i, 5) == kRoleTags[k]) {
            kind = kRoleKinds[k];
            body = line.substr(i + 5);
            return true;
        }
    size_t e = line.find_last_not_of(" \t");
    if (line.substr(i, 4) != "[bg:" || e == std::string_view::npos || line[e] != ']')
        return false;
    kind = LrcRoleKind::Background;
    body = line.substr(i + 4, e - i - 4);
    return true;
}

bool id_tag(std::string_view t)
{
    size_t c = t.find(':');
    if (c == 0 || c == std::string_view::npos)
        return false;
    for (size_t i = 0; i < c; i++)
        if (!std::isalpha((unsigned char)t[i]))
            return false;
    return true;
}


bool latin(std::string_view s)
{
    const char* p = s.data();
    const char* e = p + s.size();
    bool any = false;
    while (p < e) {
        uint32_t c = utf8_next(p, e);
        if (c >= 0x370 && !(c >= 0x1E00 && c < 0x1F00) && !(c >= 0x2000 && c < 0x2C00))
            return false;
        any = any || (c < 0x80 ? std::isalpha((int)c) != 0 : c >= 0xC0 && c < 0x250);
    }
    return any;
}

bool own_role(const LrcLine& l)
{
    return std::any_of(l.roles.begin(), l.roles.end(),
                       [](const LrcRole& r) { return r.kind != LrcRoleKind::Background; });
}

bool join_at(std::vector<LrcLine>& lines, size_t a, size_t b, LrcLine& out)
{
    std::vector<size_t> own;
    for (size_t i = a; i < b; i++) {
        if (!lines[i].text.empty())
            own.push_back(i);
        else if (!lines[i].roles.empty())
            return false;
    }
    if (own.empty()) {
        out = std::move(lines[a]);
        return true;
    }
    auto timed = [&lines](size_t i) { return !lines[i].words.empty(); };
    auto first = std::find_if(own.begin(), own.end(), timed);
    size_t main = first == own.end() ? own[0] : *first;
    std::vector<size_t> rows;
    size_t backed = lines[main].roles.empty() ? SIZE_MAX : main;
    for (size_t i : own) {
        if (i == main)
            continue;
        if (!lines[i].roles.empty()) {
            if (backed != SIZE_MAX)
                return false;
            backed = i;
        }
        auto same = [&](size_t k) { return lines[k].text == lines[i].text; };
        if (same(main))
            continue;
        auto at = std::find_if(rows.begin(), rows.end(), same);
        if (at == rows.end())
            rows.push_back(i);
        else if (timed(i) && !timed(*at))
            *at = i;
        if (rows.size() > 2)
            return false;
    }
    bool west = latin(lines[main].text);
    std::vector<LrcRoleKind> kinds;
    for (size_t i : rows) {
        bool roman = !west && latin(lines[i].text);
        kinds.push_back(!timed(i) ? LrcRoleKind::Translation
                        : roman   ? LrcRoleKind::Translit
                                  : LrcRoleKind::Background);
    }
    if (rows.size() == 2 && kinds[0] == LrcRoleKind::Translation && kinds[1] == LrcRoleKind::Translation) {
        bool second = !latin(lines[rows[0]].text) && latin(lines[rows[1]].text);
        kinds[second] = LrcRoleKind::Translit;
    }
    bool voice = std::count(kinds.begin(), kinds.end(), LrcRoleKind::Background) > 0;
    if ((voice && backed != SIZE_MAX) || (kinds.size() == 2 && kinds[0] == kinds[1]))
        return false;
    std::vector<LrcRole> roles;
    if (backed != SIZE_MAX)
        roles = std::move(lines[backed].roles);
    for (size_t k = 0; k < rows.size(); k++) {
        LrcLine& l = lines[rows[k]];
        LrcRole r;
        r.kind = kinds[k];
        r.line = true;
        r.text = std::move(l.text);
        if (r.kind != LrcRoleKind::Translation)
            r.words = std::move(l.words);
        roles.insert(std::find_if(roles.begin(), roles.end(), [&r](const LrcRole& x) { return x.kind > r.kind; }),
                     std::move(r));
    }
    out = std::move(lines[main]);
    out.roles = std::move(roles);
    return true;
}

void join(std::vector<LrcLine>& lines)
{
    if (std::any_of(lines.begin(), lines.end(), own_role))
        return;
    size_t to = 0;
    for (size_t a = 0, b; a < lines.size(); a = b) {
        for (b = a + 1; b < lines.size() && lines[b].ms == lines[a].ms;)
            b++;
        LrcLine one;
        if (b == a + 1 || !join_at(lines, a, b, one)) {
            for (size_t i = a; i < b; i++, to++)
                if (to != i)
                    lines[to] = std::move(lines[i]);
            continue;
        }
        lines[to++] = std::move(one);
    }
    lines.resize(to);
}

}

std::string lrc_path(const std::string& audio)
{
    size_t slash = audio.rfind('/'), dot = audio.rfind('.');
    if (dot == std::string::npos || (slash != std::string::npos && dot < slash))
        return audio + ".lrc";
    return audio.substr(0, dot) + ".lrc";
}

std::vector<LrcLine> lrc_parse(const uint8_t* p, size_t n, std::vector<std::string>* plain, bool* cut)
{
    struct Main {
        size_t at = 0, copies = 0;
        std::vector<int64_t> stamps;
        int64_t base = -1;
    };
    struct RoleLine {
        size_t main = 0;
        LrcRoleKind kind = LrcRoleKind::Translit;
        std::string_view body;
    };
    std::vector<LrcLine> out;
    if (plain)
        plain->clear();
    if (cut)
        *cut = false;
    if (!p || n > kLrcCap)
        return out;
    size_t skip = n >= 3 && p[0] == 0xEF && p[1] == 0xBB && p[2] == 0xBF ? 3 : 0;
    const char* s = (const char*)p + skip;
    size_t len = n - skip;
    std::string text = utf8_valid(s, len) ? std::string(s, len) : latin1_to_utf8(s, len);
    int64_t shift = 0;
    std::vector<int64_t> stamps;
    std::vector<Main> mains;
    std::vector<RoleLine> roles;
    size_t a = 0, kept = 0, parent = SIZE_MAX;
    bool stamped = false, over = false;
    while (a < text.size()) {
        size_t b = text.find_first_of("\r\n", a);
        std::string_view line = std::string_view(text).substr(a, b == std::string::npos ? std::string::npos : b - a);
        a = b == std::string::npos ? text.size() : b + 1 + (text.compare(b, 2, "\r\n") == 0);
        stamps.clear();
        size_t i = 0;
        while (i < line.size() && (line[i] == ' ' || line[i] == '\t'))
            i++;
        LrcRoleKind kind = LrcRoleKind::Translit;
        std::string_view body;
        if (stamped && role_kind(line, i, kind, body)) {
            if (parent != SIZE_MAX)
                roles.push_back({parent, kind, body});
            continue;
        }
        size_t tags = 0, ids = 0;
        while (i < line.size() && line[i] == '[') {
            size_t e = line.find(']', i);
            if (e == std::string_view::npos)
                break;
            std::string_view tag = line.substr(i + 1, e - i - 1);
            int64_t v;
            bool timed = stamp(tag, v);
            if (timed)
                stamps.push_back(v);
            else if (offset(tag, v))
                shift = v;
            i = e + 1;
            tags++;
            ids += id_tag(tag);
            if (timed)
                i = next_stamp(line, i);
        }
        if (stamps.empty()) {
            std::string rest = trim(line.substr(i));
            if (plain && (rest.size() || ids < tags || !tags) && plain->size() < kMaxLines)
                plain->push_back(tags ? trim(line) : rest);
            continue;
        }
        stamped = true;
        parent = SIZE_MAX;
        if (over)
            continue;
        std::string line_text;
        std::vector<Syl> syls;
        int64_t first = -1;
        int64_t trail = strip(line.substr(i), line_text, syls, first);
        int64_t base = first < 0 ? -1 : base_of(stamps, first);
        std::vector<LrcWord> words = place(syls, base);
        int32_t end_ms = trail < 0 ? -1 : std::max(words.empty() ? 0 : words.back().ms, rel(trail, base));
        size_t cost = (line_text.size() + words.size() * kLrcSylCost + kLrcLineCost) * stamps.size();
        if (out.size() + stamps.size() > kMaxLines || kept + cost > kLrcParseCap) {
            over = true;
            continue;
        }
        kept += cost;
        parent = mains.size();
        size_t at = out.size();
        for (int64_t v : stamps)
            out.push_back({v, line_text, words, end_ms});
        mains.push_back({at, out.size() - at, std::move(stamps), base});
    }
    for (LrcRoleKind k : {LrcRoleKind::Background, LrcRoleKind::Translit, LrcRoleKind::Translation}) {
        std::vector<LrcRole> made(mains.size());
        std::vector<uint8_t> have(mains.size());
        for (const RoleLine& r : roles) {
            if (r.kind != k)
                continue;
            const Main& m = mains[r.main];
            LrcRole x;
            x.kind = k;
            std::vector<Syl> syls;
            int64_t first = -1;
            strip(r.body, x.text, syls, first);
            if (x.text.empty())
                continue;
            x.words = place(syls, m.base >= 0 || first < 0 ? m.base : base_of(m.stamps, first));
            if (!have[r.main]) {
                made[r.main] = std::move(x);
                have[r.main] = 1;
                continue;
            }
            if (k != LrcRoleKind::Background)
                continue;
            LrcRole& g = made[r.main];
            if (syls.size() > 1 && syls[0].ms < 0) {
                int32_t from = 0;
                for (const LrcWord& w : g.words)
                    from = std::max({from, w.ms, w.end});
                x.words[0].ms = std::min(from, x.words[1].ms);
            }
            if (!g.words.empty()) {
                auto last = std::max_element(g.words.begin(), g.words.end(),
                                             [](const LrcWord& u, const LrcWord& v) { return u.byte < v.byte; });
                last->joins = 0;
            }
            uint32_t at = (uint32_t)g.text.size() + 1;
            g.text += ' ';
            g.text += x.text;
            for (LrcWord w : x.words) {
                w.byte += at;
                g.words.push_back(w);
            }
            std::stable_sort(g.words.begin(), g.words.end(),
                             [](const LrcWord& u, const LrcWord& v) { return u.ms < v.ms; });
            if (g.words.size() > kLrcSylMax) {
                int32_t e = -1;
                for (size_t q = kLrcSylMax - 1; q < g.words.size(); q++)
                    e = std::max(e, g.words[q].end);
                g.words.resize(kLrcSylMax);
                g.words.back().end = e;
            }
        }
        size_t total = 0;
        for (size_t q = 0; q < mains.size(); q++)
            if (have[q])
                total += (made[q].text.size() + made[q].words.size() * kLrcSylCost + kLrcRoleCost) * mains[q].copies;
        if (!total)
            continue;
        if (kept + total > kLrcParseCap) {
            over = true;
            continue;
        }
        kept += total;
        for (size_t q = 0; q < mains.size(); q++)
            for (size_t c = 0; have[q] && c < mains[q].copies; c++) {
                std::vector<LrcRole>& to = out[mains[q].at + c].roles;
                to.insert(std::find_if(to.begin(), to.end(), [k](const LrcRole& r) { return r.kind > k; }), made[q]);
            }
    }
    if (plain && !out.empty())
        plain->clear();
    while (plain && !plain->empty() && plain->back().empty())
        plain->pop_back();
    if (plain)
        plain->erase(plain->begin(), std::find_if(plain->begin(), plain->end(), [](const std::string& t) { return !t.empty(); }));
    for (LrcLine& l : out)
        l.ms = std::min<int64_t>(l.ms - shift, kMaxStampMs);
    std::stable_sort(out.begin(), out.end(), [](const LrcLine& x, const LrcLine& y) { return x.ms < y.ms; });
    join(out);
    for (size_t q = 0; q < out.size(); q++) {
        LrcLine& l = out[q];
        int64_t next = q + 1 < out.size() ? out[q + 1].ms - l.ms : -1;
        ends(l.words, l.end_ms, next);
        l.text.shrink_to_fit();
        l.words.shrink_to_fit();
        l.roles.shrink_to_fit();
        bool made = std::any_of(l.roles.begin(), l.roles.end(), [](const LrcRole& r) { return r.line; });
        for (LrcRole& r : l.roles) {
            bool past = made && !r.words.empty() && r.words.back().ms >= l.end_ms;
            ends(r.words, past ? -1 : l.end_ms, next);
            r.text.shrink_to_fit();
            r.words.shrink_to_fit();
        }
    }
    out.shrink_to_fit();
    if (cut)
        *cut = over;
    return out;
}

uint8_t lrc_level(const std::vector<LrcLine>& lines)
{
    bool words = false, roles = false;
    for (const LrcLine& l : lines) {
        words = words || !l.words.empty();
        roles = roles || !l.roles.empty();
    }
    return words ? (roles ? 2 : 1) : 0;
}

int lrc_at(const std::vector<LrcLine>& lines, int64_t ms)
{
    auto it = std::upper_bound(lines.begin(), lines.end(), ms, [](int64_t v, const LrcLine& l) { return v < l.ms; });
    return (int)(it - lines.begin()) - 1;
}

int64_t lrc_word_end(const LrcLine& l, const std::vector<LrcWord>& words, size_t i, int64_t next, bool role)
{
    int64_t ms = words[i].ms, end = words[i].end;
    if (i + 1 == words.size() && end >= next && (role || l.end_ms < 0))
        end = std::min(end, ms + kLrcLastWordMs);
    return end;
}

int64_t lrc_due(const std::vector<LrcLine>& lines, int64_t pos, int64_t seen_at, int64_t now)
{
    int i = lrc_at(lines, pos);
    if (i + 1 >= (int)lines.size())
        return -1;
    int64_t due = seen_at + std::max<int64_t>(1, lines[(size_t)i + 1].ms - pos);
    if (due > now)
        return due;
    return due + kLrcWakeSlackMs > now ? due + kLrcWakeSlackMs : -1;
}

LrcHave lrc_have(const std::vector<LrcLine>& lines, const std::vector<std::string>& plain)
{
    return !lines.empty() ? LrcHave::Synced : !plain.empty() ? LrcHave::Plain : LrcHave::None;
}

std::string_view lrc_cut(std::string_view text)
{
    if (text.size() <= kLrcLineMax)
        return text;
    size_t n = kLrcLineMax;
    while (n > 0 && ((unsigned char)text[n] & 0xC0) == 0x80)
        n--;
    return text.substr(0, n ? n : kLrcLineMax);
}

size_t lrc_kept(const std::vector<LrcWord>& words, size_t cut)
{
    return (size_t)std::count_if(words.begin(), words.end(), [cut](const LrcWord& w) { return (size_t)w.byte < cut; });
}

void lrc_pack(const std::vector<LrcWord>& words, size_t cut, std::string& out)
{
    for (const LrcWord& w : words)
        if ((size_t)w.byte < cut) {
            put16(out, (size_t)w.byte | (size_t)w.joins << 15);
            put32(out, (uint32_t)w.ms);
            put32(out, (uint32_t)w.end);
        }
}

LrcKeep lrc_keep(const LrcLine& l, size_t bound)
{
    LrcKeep k;
    k.text = lrc_cut(l.text);
    k.words = lrc_kept(l.words, k.text.size());
    k.bytes = 3 * kLrcTlvBytes + 8 + k.text.size() + (k.words ? kLrcTlvBytes + k.words * kLrcSylBytes : 0);
    size_t n = std::min<size_t>(l.roles.size(), 8);
    for (size_t i = 0; i < n; i++) {
        k.roles |= (uint8_t)(1u << i);
        k.bytes += kLrcTlvBytes + role_bytes(l.roles[i]);
    }
    for (LrcRoleKind kind : {LrcRoleKind::Translation, LrcRoleKind::Translit, LrcRoleKind::Background})
        for (size_t i = 0; i < n && k.bytes > bound; i++)
            if (l.roles[i].kind == kind && (k.roles >> i & 1)) {
                k.roles &= (uint8_t)~(1u << i);
                k.bytes -= kLrcTlvBytes + role_bytes(l.roles[i]);
            }
    return k;
}

std::vector<LrcLine> lyrics_shift(const std::vector<LrcLine>& lines, int64_t ms)
{
    std::vector<LrcLine> out = lines;
    for (LrcLine& l : out) {
        int64_t at = l.ms - ms;
        l.ms = std::clamp<int64_t>(at, 0, kMaxStampMs);
        if (at < 0)
            rebase(l, at);
    }
    return out;
}

std::vector<LrcLine> lyrics_span(const std::vector<LrcLine>& lines, int64_t begin, int64_t end)
{
    std::vector<LrcLine> out;
    for (const LrcLine& l : lines)
        if (l.ms >= begin && (end <= 0 || l.ms < end)) {
            out.push_back(l);
            out.back().ms -= begin;
        }
    int carry = lrc_at(lines, begin);
    if (carry >= 0 && lines[(size_t)carry].ms < begin && (out.empty() || out[0].ms > 0)) {
        LrcLine c = lines[(size_t)carry];
        rebase(c, c.ms - begin);
        c.ms = 0;
        out.insert(out.begin(), std::move(c));
    }
    out.shrink_to_fit();
    return out;
}

uint32_t lyrics_crc(const std::vector<LrcLine>& lines, const std::vector<std::string>& plain)
{
    LrcHave have = lrc_have(lines, plain);
    uint8_t kind = have == LrcHave::Synced ? 0 : 1;
    uint32_t crc = crc32(&kind, 1);
    auto line = [&crc](std::string_view text) {
        text = lrc_cut(text);
        crc = crc32(text.data(), text.size(), crc);
        crc = crc32("\n", 1, crc);
    };
    if (have == LrcHave::Synced)
        for (const LrcLine& l : lines) {
            uint32_t ms = (uint32_t)l.ms;
            uint8_t le[4] = {(uint8_t)ms, (uint8_t)(ms >> 8), (uint8_t)(ms >> 16), (uint8_t)(ms >> 24)};
            crc = crc32(le, 4, crc);
            line(l.text);
        }
    else
        for (const std::string& t : plain)
            line(t);
    return crc;
}

uint32_t lyrics_crc_full(const std::vector<LrcLine>& lines, const std::vector<std::string>& plain)
{
    if (lrc_have(lines, plain) != LrcHave::Synced)
        return lyrics_crc(lines, plain);
    uint8_t kind = 0;
    uint32_t crc = crc32(&kind, 1);
    std::string b;
    for (const LrcLine& l : lines) {
        LrcKeep k = lrc_keep(l, kLrcRecMax);
        b.clear();
        put32(b, (uint32_t)l.ms);
        put32(b, (uint32_t)l.end_ms);
        put16(b, k.text.size());
        b += k.text;
        put16(b, k.words);
        lrc_pack(l.words, k.text.size(), b);
        uint8_t roles = 0;
        for (size_t i = 0; i < 8; i++)
            roles += k.roles >> i & 1;
        b += (char)roles;
        for (size_t i = 0; i < l.roles.size() && i < 8; i++) {
            if (!(k.roles >> i & 1))
                continue;
            const LrcRole& r = l.roles[i];
            std::string_view t = lrc_cut(r.text);
            b += (char)r.kind;
            put16(b, t.size());
            b += t;
            put16(b, lrc_kept(r.words, t.size()));
            lrc_pack(r.words, t.size(), b);
        }
        crc = crc32(b.data(), b.size(), crc);
    }
    return crc;
}

}
