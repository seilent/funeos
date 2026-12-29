#include "wrap.h"

#include <algorithm>
#include <climits>

#include "../lib/util.h"

namespace fd {

namespace {

using Ranges = std::vector<std::pair<size_t, size_t>>;
using Width = std::function<int(size_t, size_t)>;
using Step = std::function<size_t(size_t, size_t)>;

constexpr size_t kKeptLines = 128, kKeptText = 1024;
constexpr std::string_view kIdeoSpace = "\xE3\x80\x80";

bool same_face(const TextStyle& a, const TextStyle& b)
{
    return a.px == b.px && a.weight == b.weight && a.track64 == b.track64 && a.tcase == b.tcase && a.saver == b.saver &&
           a.serif == b.serif && a.tabular == b.tabular && a.lay_px == b.lay_px && a.lay_track64 == b.lay_track64;
}

size_t plain_next(std::string_view s, size_t p, size_t end)
{
    const char* q = s.data() + p;
    const char* e = s.data() + end;
    uint32_t c0 = utf8_next(q, e);
    while (q < e && (unsigned char)*q >= 0x80) {
        const char* r = q;
        uint32_t c = utf8_next(r, e);
        if (!bidi_mark(c) && !deva_tied(c0, c) && !thai_tied(s, (size_t)(q - s.data()), c))
            break;
        c0 = c;
        q = r;
    }
    return (size_t)(q - s.data());
}

bool cjk_break(uint32_t c)
{
    bool hangul = (c >= 0x1100 && c <= 0x11FF) || (c >= 0x3130 && c <= 0x318F) || (c >= 0xAC00 && c <= 0xD7AF);
    return cjk_cp(c) && !hangul && !bidi_mark(c);
}

size_t word_end(std::string_view s, size_t p, size_t end)
{
    if (p >= end)
        return end;
    const char* q = s.data() + p;
    const char* e = s.data() + end;
    if (cjk_break(utf8_next(q, e)))
        return plain_next(s, p, end);
    while (q < e) {
        const char* r = q;
        if (cjk_break(utf8_next(r, e)))
            break;
        q = r;
    }
    return (size_t)(q - s.data());
}

struct Even {
    std::string_view s;
    const Width& width;
    int limit;
    size_t rows;
    std::vector<size_t> cut, link;
    std::vector<int> wid, best;

    Even(std::string_view t, const Width& w, int lim, const WrapSpec& spec) : s(t), width(w), limit(lim)
    {
        for (size_t sp = s.find(' '); sp != std::string_view::npos; sp = s.find(' ', sp + 1))
            if (sp > 0 && sp + 1 < s.size() && s[sp - 1] != ' ' && s[sp + 1] != ' ' &&
                !(spec.gt && s[sp + 1] == '>') && !(spec.units && unit_gap(s, sp)))
                cut.push_back(sp);
        size_t n = cut.size() + 1;
        rows = std::min(spec.max_lines, n);
        wid.assign(n * n, INT_MIN);
        best.assign(rows * n, INT_MIN);
        link.assign(rows * n, 0);
    }

    size_t start(size_t a) const { return a ? cut[a - 1] + 1 : 0; }
    size_t stop(size_t j) const { return j < cut.size() ? cut[j] : s.size(); }

    int span(size_t a, size_t j)
    {
        int& v = wid[a * (cut.size() + 1) + j];
        if (v == INT_MIN)
            v = width(start(a), stop(j));
        return v;
    }

    int lines(size_t k, size_t a)
    {
        size_t m = cut.size();
        int& v = best[(k - 1) * (m + 1) + a];
        if (v != INT_MIN)
            return v;
        v = INT_MAX;
        if (k == 1) {
            int x = span(a, m);
            if (x <= limit)
                v = x;
            return v;
        }
        for (size_t j = a; j + k - 1 <= m; j++) {
            int head = span(a, j);
            if (head > limit || head >= v)
                continue;
            int x = std::max(head, lines(k - 1, j + 1));
            if (x < v) {
                v = x;
                link[(k - 1) * (m + 1) + a] = j;
            }
        }
        return v;
    }

    void take(size_t k, size_t a, Ranges& out, std::vector<int>& wide)
    {
        for (; k > 1; k--) {
            size_t j = link[(k - 1) * (cut.size() + 1) + a];
            out.push_back({start(a), stop(j)});
            wide.push_back(span(a, j));
            a = j + 1;
        }
        out.push_back({start(a), s.size()});
        wide.push_back(span(a, cut.size()));
    }

    void pack(size_t k, size_t a, int w64, Ranges& out, std::vector<int>& wide)
    {
        size_t m = cut.size();
        for (; k > 1; k--) {
            size_t j = a;
            while (j + k - 1 < m && span(a, j + 1) <= w64)
                j++;
            out.push_back({start(a), stop(j)});
            wide.push_back(span(a, j));
            a = j + 1;
        }
        out.push_back({start(a), s.size()});
        wide.push_back(span(a, m));
    }
};

bool comma_lines(std::string_view s, int width64, const WrapSpec& w, const Width& width, Ranges& out,
                 std::vector<int>& wide, size_t most)
{
    Even e(s, width, std::min(width64, w.comma64), w);
    size_t m = e.cut.size(), bj = 0, bk = 0;
    int top = INT_MAX;
    for (size_t j = 0; j < m; j++) {
        if (s[e.cut[j] - 1] != ',' && !(w.dots && e.cut[j] >= 3 && s.compare(e.cut[j] - 3, 3, "...") == 0))
            continue;
        int head = e.span(0, j);
        if (head > e.limit || head >= top)
            continue;
        for (size_t k = 1; k < most && j + k <= m; k++) {
            int rest = e.lines(k, j + 1);
            if (rest == INT_MAX)
                continue;
            if (std::max(head, rest) < top) {
                top = std::max(head, rest);
                bj = j;
                bk = k;
            }
            break;
        }
    }
    if (top == INT_MAX)
        return false;
    out.push_back({0, e.cut[bj]});
    wide.push_back(e.span(0, bj));
    if (w.pack)
        e.pack(bk, bj + 1, top, out, wide);
    else
        e.take(bk, bj + 1, out, wide);
    return true;
}

void block_ranges(Ranges& out, std::vector<int>& wide, std::string_view s, int width64, const WrapSpec& w,
                  const Width& width, const Step& step, bool fill)
{
    out.clear();
    wide.clear();
    if (s.find_first_not_of(' ') == std::string_view::npos)
        return;
    int all = 0;
    bool known = false;
    auto full = [&]() {
        if (!known)
            all = width(0, s.size());
        known = true;
        return all;
    };
    bool fits = width64 == INT_MAX || full() <= width64;
    if (fits && w.min_lines <= 1) {
        out.push_back({0, s.size()});
        wide.push_back(full());
        return;
    }
    if (w.mode == Break::Even && w.max_lines >= 2) {
        Even e(s, width, width64, w);
        size_t k = std::max<size_t>(2, w.min_lines);
        while (k <= e.rows && e.lines(k, 0) == INT_MAX)
            k++;
        if (k <= e.rows && w.comma64 > 0 &&
            (s.find(", ") != std::string_view::npos || s.find("... ") != std::string_view::npos) &&
            comma_lines(s, width64, w, width, out, wide, k))
            return;
        if (k <= e.rows) {
            if (w.pack)
                e.pack(k, 0, e.lines(k, 0), out, wide);
            else
                e.take(k, 0, out, wide);
            return;
        }
        if (fits || w.whole) {
            out.push_back({0, s.size()});
            wide.push_back(full());
            return;
        }
    }
    wrap_ranges(out, s, width64, w.max_lines, width, step, w.path, w.gt);
    size_t end = s.find_last_not_of(' ') + 1;
    if (!out.empty() && out.size() >= w.max_lines && out.back().second < end)
        out.back().second = fit_end(s, out.back().first, out.back().second, width64, width, step);
    for (size_t k = 0; fill && k < out.size(); k++)
        wide.push_back(width(out[k].first, out[k].second));
}

}

size_t fit_end(std::string_view s, size_t b, size_t e, int width64, const std::function<int(size_t, size_t)>& width,
               const std::function<size_t(size_t, size_t)>& step, bool right)
{
    size_t end = s.find_last_not_of(' ') + 1;
    if (e >= end || (!right && !bidi_first_rtl(s.substr(b))))
        return end;
    while (e < end) {
        size_t q = step(e, end);
        if (width(b, q) > width64)
            break;
        e = q;
    }
    return s.substr(0, e).find_last_not_of(' ') + 1;
}

bool unit_gap(std::string_view s, size_t space)
{
    size_t from = space ? s.rfind(' ', space - 1) : std::string_view::npos;
    from = from == std::string_view::npos ? 0 : from + 1;
    if (from < space && (s[from] == '+' || s[from] == '-'))
        from++;
    if (from >= space || s[from] < '0' || s[from] > '9')
        return false;
    std::string_view unit = s.substr(space + 1);
    unit = unit.substr(0, unit.find(' '));
    for (std::string_view u : {"s", "min", "ms", "v", "db", "hz", "khz", "bit", "kbps", "ma", "kb", "mb", "gb"})
        if (std::equal(unit.begin(), unit.end(), u.begin(), u.end(),
                       [](char a, char b) { return (a >= 'A' && a <= 'Z' ? a + ('a' - 'A') : a) == b; }))
            return true;
    return false;
}

void wrap_ranges(std::vector<std::pair<size_t, size_t>>& out, std::string_view s, int width64, size_t max_rows,
                 const std::function<int(size_t, size_t)>& width, const std::function<size_t(size_t, size_t)>& step,
                 bool path, bool gt, const std::function<bool(size_t)>& breaks)
{
    out.clear();
    auto first = [&](size_t i) {
        const char* q = s.data() + i;
        return utf8_next(q, s.data() + s.size());
    };
    auto before = [&](size_t i) {
        uint32_t c = 0;
        while (i > 0) {
            size_t b = i - 1;
            while (b > 0 && ((unsigned char)s[b] & 0xC0) == 0x80)
                b--;
            const char* q = s.data() + b;
            c = utf8_next(q, s.data() + i);
            i = b;
            if (!bidi_mark(c))
                break;
        }
        return c;
    };
    auto tight = [&](size_t i) {
        if (i == 0 || s[i - 1] == ' ' || (i >= 3 && s.substr(i - 3, 3) == kIdeoSpace))
            return false;
        return cjk_break(before(i)) || cjk_break(first(i));
    };
    size_t lead = 0;
    while (s.substr(lead, kIdeoSpace.size()) == kIdeoSpace)
        lead += kIdeoSpace.size();
    auto allowed = [&](size_t i) {
        return breaks || (i > lead && (!tight(i) || (!sticks(first(i)) && !opens(before(i)))));
    };
    auto word = [&](size_t i) {
        size_t sp = s.find(' ', i);
        if (!breaks)
            sp = std::min(sp, s.find(kIdeoSpace, std::max(i, lead)));
        bool last = sp == std::string_view::npos;
        size_t gap = last ? s.size() : sp, end = breaks ? gap : word_end(s, i, gap);
        size_t sl = path && i + 1 < end ? s.substr(0, end).find('/', i + 1) : std::string_view::npos;
        if (sl != std::string_view::npos && sl + 1 < end)
            return std::make_pair(sl + 1, sl + 1);
        return std::make_pair(end, end < gap || last ? end : sp + (s[sp] == ' ' ? 1 : kIdeoSpace.size()));
    };
    size_t lb = 0, le = 0, lw = 0, lp = 0, i = 0;
    bool line = false;
    auto moves = [&](std::pair<size_t, size_t> w) {
        while (width(lw, w.first) <= width64) {
            if (w.second >= s.size() || allowed(w.second))
                return true;
            w = word(w.second);
        }
        return false;
    };
    while (i < s.size() && out.size() < max_rows) {
        std::pair<size_t, size_t> w = word(i);
        size_t we = w.first, next = w.second;
        size_t cb = line ? lb : i;
        if (width(cb, we) <= width64) {
            if (!line)
                lw = cb;
            else if (we > i && allowed(i)) {
                lw = i;
                lp = le;
            }
            lb = cb;
            le = we;
            line = le > lb;
            i = next;
            continue;
        }
        bool seed = line && breaks;
        if (line && !seed) {
            if (lw > lb && ((gt && s[i] == '>') || (!allowed(i) && out.size() + 1 < max_rows && moves(w)))) {
                out.push_back({lb, lp});
                line = false;
                i = lw;
                continue;
            }
            out.push_back({lb, le});
            line = false;
            if (out.size() >= max_rows)
                break;
        }
        size_t p = i, pb = seed ? lb : i, pe = seed ? le : i, bp = i, mp = pb;
        bool part = seed;
        while (p < we) {
            size_t q = step(p, we);
            if (part && width(pb, q) > width64) {
                size_t be = mp > pb && out.size() + 1 < max_rows ? mp : bp > pb ? bp : pe;
                out.push_back({pb, pb < i && be == i ? le : be});
                part = false;
                p = be;
                if (out.size() >= max_rows)
                    break;
                continue;
            }
            if (!part)
                pb = p;
            part = true;
            pe = q;
            p = q;
            if (!breaks || breaks(q))
                bp = q;
            if (!breaks && q - 1 > pb && (s[q - 1] == '.' || s[q - 1] == '_' || s[q - 1] == '-' ||
                                          (s[q - 1] == '/' && s.substr(q, 1) != "/")))
                mp = q;
        }
        lb = pb;
        le = pe;
        lw = pb;
        line = part;
        i = next;
    }
    if (line && out.size() < max_rows)
        out.push_back({lb, le});
}

std::vector<std::pair<size_t, size_t>> wrap_ranges(std::string_view s, int width64, size_t max_rows,
                                                   const std::function<int(size_t, size_t)>& width,
                                                   const std::function<size_t(size_t, size_t)>& step, bool path,
                                                   bool gt, const std::function<bool(size_t)>& breaks)
{
    std::vector<std::pair<size_t, size_t>> out;
    wrap_ranges(out, s, width64, max_rows, width, step, path, gt, breaks);
    return out;
}

size_t letter_next(std::string_view s, size_t p, size_t end) { return plain_next(s, p, end); }

size_t cluster_next(const TextLayout& l, size_t p, size_t end)
{
    auto next = [&](size_t from) {
        size_t i = (size_t)(std::lower_bound(l.g.begin(), l.g.end(), from + 1,
                                             [](const TextLayout::G& g, size_t b) { return g.byte < b; }) -
                            l.g.begin());
        return std::max(from + 1, std::min(end, i < l.g.size() ? (size_t)l.g[i].byte : end));
    };
    size_t q = next(p);
    const char* t = l.text.data();
    const char* te = t + l.text.size();
    auto at = [&](size_t b) {
        const char* c = t + b;
        return b < l.text.size() ? utf8_next(c, te) : 0u;
    };
    while (q < end && (deva_tied(cp_before(l.text, q), at(q)) || thai_tied(l.text, q, at(q))))
        q = next(q);
    return q;
}

std::string ellipsis_cut(Fonts& f, const TextStyle& st, const TextLayout& l, std::string_view s, size_t from,
                         int width64)
{
    constexpr const char* kEllipsis = "\xE2\x80\xA6";
    std::string probe;
    size_t cut = from;
    for (size_t p = from; p < s.size();) {
        size_t q = cluster_next(l, p, s.size());
        probe.assign(s.substr(from, q - from));
        probe += kEllipsis;
        if (f.width64(st, probe.c_str()) > width64)
            break;
        cut = q;
        p = q;
    }
    while (cut > from && s[cut - 1] == ' ')
        cut--;
    probe.assign(s.substr(from, cut - from));
    return probe + kEllipsis;
}

size_t wrap_lines(std::vector<std::string>& out, Fonts& f, const TextStyle& st, std::string_view s, int width64,
                  size_t max_lines)
{
    thread_local std::string probe;
    thread_local std::vector<std::pair<size_t, size_t>> rows;
    if (!rows.capacity()) {
        probe.reserve(kRunReserve);
        rows.reserve(kRunReserve);
    }
    auto width = [&](size_t b, size_t e) {
        probe.assign(s.substr(b, e - b));
        return f.width64(st, probe.c_str());
    };
    auto step = [&](size_t p, size_t end) { return plain_next(s, p, end); };
    wrap_ranges(rows, s, width64, max_lines, std::cref(width), std::cref(step));
    while (out.size() < rows.size()) {
        out.emplace_back();
        out.back().reserve(kRunReserve);
    }
    for (size_t i = 0; i < rows.size(); i++)
        out[i].assign(s.substr(rows[i].first, rows[i].second - rows[i].first));
    return rows.size();
}

std::vector<std::string> wrap_lines(Fonts& f, const TextStyle& st, const std::string& s, int width64, size_t max_lines)
{
    std::vector<std::string> out;
    out.resize(wrap_lines(out, f, st, s, width64, max_lines));
    return out;
}

static int turns(const TextLayout& l, size_t b, size_t e)
{
    auto at = [&](size_t v) {
        return std::lower_bound(l.g.begin(), l.g.end(), v, [](const TextLayout::G& g, size_t x) { return g.byte < x; });
    };
    int n = 0;
    auto g = at(b), end = at(e);
    for (; g != end && g + 1 != end; ++g)
        n += g[0].level != g[1].level;
    return n;
}

std::vector<GlyphRun> wrap_runs(Fonts& f, const TextStyle& st, const std::string& s, Dir d, int width64, size_t max_rows,
                                int max_turns)
{
    std::vector<GlyphRun> out;
    uint32_t d0 = f.deferrals();
    if (bidi_plain(s, d)) {
        std::string probe;
        auto width = [&](size_t b, size_t e) {
            probe.assign(s, b, e - b);
            return f.width64(st, probe.c_str());
        };
        auto step = [&](size_t p, size_t end) { return plain_next(s, p, end); };
        for (const std::pair<size_t, size_t>& row : wrap_ranges(s, width64, max_rows, std::cref(width), std::cref(step))) {
            GlyphRun r;
            r.st = st;
            r.is_plain = true;
            r.width64 = width(row.first, row.second);
            r.plain.assign(s, row.first, row.second - row.first);
            r.at = (uint32_t)row.first;
            out.push_back(std::move(r));
        }
    } else {
        for (std::string_view piece : bidi_pieces(s)) {
            if (out.size() >= max_rows)
                break;
            std::shared_ptr<const TextLayout> l = f.layout(st, piece, d);
            TextPrefix pre;
            f.prefix64(st, *l, pre);
            auto width = [&](size_t b, size_t e) {
                int w = 0;
                if (max_turns != INT_MAX && piece.substr(b, e - b).find(' ') != std::string_view::npos &&
                    turns(*l, b, e) > max_turns)
                    return INT_MAX;
                return pre.span64(*l, b, e, w) ? w : f.span64(st, *l, b, e);
            };
            auto step = [&](size_t p, size_t end) { return cluster_next(*l, p, end); };
            for (const std::pair<size_t, size_t>& r : wrap_ranges(piece, width64, max_rows - out.size(), width, step)) {
                out.push_back(f.run(st, *l, r.first, r.second));
                out.back().at = (uint32_t)(piece.data() - s.data());
            }
        }
    }
    if (f.deferrals() != d0)
        for (GlyphRun& r : out)
            r.complete = false;
    return out;
}

void wrap_block(Fonts& f, const TextStyle& st, std::string_view s, int width64, const WrapSpec& w, TextBlock& out,
                int keep)
{
    out.lines.clear();
    out.width64.clear();
    out.runs.clear();
    out.complete = true;
    uint32_t d0 = f.deferrals();
    if (w.alone || bidi_plain(s, Dir::Auto)) {
        thread_local std::string probe;
        auto width = [&](size_t b, size_t e) {
            probe.assign(s.substr(b, e - b));
            return f.width64(st, probe.c_str());
        };
        auto step = [&](size_t p, size_t end) { return plain_next(s, p, end); };
        block_ranges(out.lines, out.width64, s, width64, w, std::cref(width), std::cref(step), true);
    } else {
        Ranges rows;
        std::vector<int> wide;
        for (std::string_view piece : bidi_pieces(s)) {
            if (out.lines.size() >= w.max_lines)
                break;
            size_t at = (size_t)(piece.data() - s.data());
            std::shared_ptr<const TextLayout> l = f.layout(st, piece, Dir::Auto, keep);
            TextPrefix pre;
            f.prefix64(st, *l, pre);
            auto width = [&](size_t b, size_t e) {
                int v = 0;
                return pre.span64(*l, b, e, v) ? v : f.span64(st, *l, b, e);
            };
            auto step = [&](size_t p, size_t end) { return cluster_next(*l, p, end); };
            WrapSpec pw = w;
            pw.min_lines = out.lines.empty() ? w.min_lines : 1;
            pw.max_lines = w.max_lines - out.lines.size();
            block_ranges(rows, wide, piece, width64, pw, std::cref(width), std::cref(step), false);
            for (const std::pair<size_t, size_t>& r : rows) {
                out.lines.push_back({at + r.first, at + r.second});
                out.runs.push_back(f.run(st, *l, r.first, r.second));
                out.width64.push_back(out.runs.back().width64);
            }
            out.complete = out.complete && l->complete;
        }
    }
    if (f.deferrals() != d0) {
        out.complete = false;
        for (GlyphRun& r : out.runs)
            r.complete = false;
    }
}

const std::vector<std::pair<size_t, size_t>>& kept_lines(Fonts& f, const TextStyle& st, std::string_view s, int width64,
                                                         size_t max_lines)
{
    struct Kept {
        const Fonts* f = nullptr;
        TextStyle st;
        std::string s;
        int width64 = 0;
        size_t max = 0;
        bool ready = false;
        uint64_t used = 0;
        Ranges lines;
    };
    thread_local std::vector<Kept> kept(kKeptLines);
    thread_local TextBlock b;
    thread_local uint64_t tick = 0;
    bool ready = f.faces_ready();
    Kept* old = &kept[0];
    tick++;
    for (Kept& k : kept) {
        if (k.f == &f && k.width64 == width64 && k.max == max_lines && k.ready == ready && same_face(k.st, st) &&
            k.s == s) {
            k.used = tick;
            return k.lines;
        }
        if (k.used < old->used)
            old = &k;
    }
    wrap_block(f, st, s, width64, {1, max_lines}, b, 0);
    if (!b.complete || s.size() > kKeptText)
        return b.lines;
    old->f = &f;
    old->st = st;
    old->s.assign(s);
    old->width64 = width64;
    old->max = max_lines;
    old->ready = ready;
    old->used = tick;
    old->lines = b.lines;
    return old->lines;
}

std::string one_line(Fonts& f, const TextStyle& st, const std::string& s, int width64)
{
    if (!bidi_first_rtl(s))
        return s;
    const Ranges& rows = kept_lines(f, st, s, width64, 1);
    return rows.empty() ? s : s.substr(rows[0].first, rows[0].second - rows[0].first);
}

void line_run(GlyphRun& out, Fonts& f, const TextStyle& st, std::string_view s, size_t b, size_t e)
{
    size_t at = 0;
    while (s.size() > kBidiParaMax) {
        std::string_view h = bidi_head(s);
        size_t skip = s[h.size()] == ' ' ? h.size() + 1 : h.size();
        if (b < at + skip) {
            s = h;
            break;
        }
        at += skip;
        s.remove_prefix(skip);
    }
    f.run_into(out, st, s, b - at, e - at, Dir::Auto);
}

void row_letters(Fonts& f, const GlyphRun& r, std::vector<LetterBox>& boxes, std::vector<LetterSpan>& out)
{
    out.clear();
    auto add = [&](uint32_t b, int x, int left, int right, bool same) {
        if (same && !out.empty()) {
            out.back().left = std::min(out.back().left, left);
            out.back().right = std::max(out.back().right, right);
            return;
        }
        out.push_back({b, x, x, left, right});
    };
    if (r.is_plain) {
        f.letters(r.st, r.plain.c_str(), boxes);
        size_t end = 0;
        for (const LetterBox& g : boxes) {
            add(r.at + g.byte, g.x64, g.left64, g.right64, g.byte < end);
            if (g.byte >= end)
                end = letter_next(r.plain, g.byte, r.plain.size());
        }
    } else {
        for (const GlyphRun::G& g : r.g) {
            int left = 0, right = 0, x = g.x64 + g.dx64;
            f.glyph_hbox(g.face, r.st.px, (int)g.gid, left, right);
            add(r.at + g.byte, g.x64, x + left, x + right, !out.empty() && out.back().byte == r.at + g.byte);
        }
    }
    for (size_t k = 0; k < out.size(); k++)
        out[k].x1 = k + 1 < out.size() ? out[k + 1].x0 : r.width64;
}

size_t wrap_text(std::vector<std::string>& out, Fonts& f, const TextStyle& st, std::string_view s, int width64,
                 size_t max_lines)
{
    const Ranges& rows = kept_lines(f, st, s, width64, max_lines);
    while (out.size() < rows.size()) {
        out.emplace_back();
        out.back().reserve(kRunReserve);
    }
    for (size_t i = 0; i < rows.size(); i++)
        out[i].assign(s.substr(rows[i].first, rows[i].second - rows[i].first));
    return rows.size();
}

void block_room(TextBlock& b, size_t n)
{
    b.lines.reserve(n);
    b.width64.reserve(n);
    b.runs.reserve(n);
}

bool draw_block(Canvas& c, Fonts& f, const TextStyle& st, std::string_view s, const TextBlock& b, int x64,
                int first_base, int gap, Rect clip, bool right, uint32_t rgb, int a256)
{
    thread_local std::string probe;
    Rect keep = c.clip();
    c.set_clip(clip.intersect(keep));
    bool ok = b.complete;
    for (size_t i = 0; i < b.lines.size(); i++) {
        int x = right ? x64 - b.width64[i] : x64, base = first_base + (int)i * gap;
        if (i < b.runs.size()) {
            ok = f.draw(c, b.runs[i], x, base, rgb, a256) && ok;
            continue;
        }
        probe.assign(s.substr(b.lines[i].first, b.lines[i].second - b.lines[i].first));
        ok = f.draw(c, st, probe.c_str(), x, base, rgb, a256) && ok;
    }
    c.set_clip(keep);
    return ok;
}

}
