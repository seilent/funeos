#include "wrap.h"

#include <algorithm>

#include "../lib/util.h"

namespace fd {

void wrap_ranges(std::vector<std::pair<size_t, size_t>>& out, std::string_view s, int width64, size_t max_rows,
                 const std::function<int(size_t, size_t)>& width, const std::function<size_t(size_t, size_t)>& step)
{
    out.clear();
    size_t lb = 0, le = 0, i = 0;
    bool line = false;
    while (i < s.size() && out.size() < max_rows) {
        size_t sp = s.find(' ', i);
        size_t we = sp == std::string_view::npos ? s.size() : sp;
        size_t next = sp == std::string_view::npos ? s.size() : sp + 1;
        size_t cb = line ? lb : i;
        if (width(cb, we) <= width64) {
            lb = cb;
            le = we;
            line = le > lb;
            i = next;
            continue;
        }
        if (line) {
            out.push_back({lb, le});
            line = false;
            if (out.size() >= max_rows)
                break;
        }
        size_t p = i, pb = i, pe = i;
        bool part = false;
        while (p < we) {
            size_t q = step(p, we);
            if (part && width(pb, q) > width64) {
                out.push_back({pb, pe});
                part = false;
                if (out.size() >= max_rows)
                    break;
                continue;
            }
            if (!part)
                pb = p;
            part = true;
            pe = q;
            p = q;
        }
        lb = pb;
        le = pe;
        line = part;
        i = next;
    }
    if (line && out.size() < max_rows)
        out.push_back({lb, le});
}

std::vector<std::pair<size_t, size_t>> wrap_ranges(std::string_view s, int width64, size_t max_rows,
                                                   const std::function<int(size_t, size_t)>& width,
                                                   const std::function<size_t(size_t, size_t)>& step)
{
    std::vector<std::pair<size_t, size_t>> out;
    wrap_ranges(out, s, width64, max_rows, width, step);
    return out;
}

size_t cluster_next(const TextLayout& l, size_t p, size_t end)
{
    size_t i = (size_t)(std::lower_bound(l.g.begin(), l.g.end(), p + 1,
                                         [](const TextLayout::G& g, size_t b) { return g.byte < b; }) -
                        l.g.begin());
    return std::max(p + 1, std::min(end, i < l.g.size() ? (size_t)l.g[i].byte : end));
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
    auto step = [&](size_t p, size_t end) {
        const char* q = s.data() + p;
        utf8_next(q, s.data() + end);
        return (size_t)(q - s.data());
    };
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

std::vector<GlyphRun> wrap_runs(Fonts& f, const TextStyle& st, const std::string& s, Dir d, int width64, size_t max_rows)
{
    std::vector<GlyphRun> out;
    uint32_t d0 = f.deferrals();
    if (bidi_plain(s, d)) {
        for (std::string& row : wrap_lines(f, st, s, width64, max_rows)) {
            GlyphRun r;
            r.st = st;
            r.is_plain = true;
            r.width64 = f.width64(st, row.c_str());
            r.plain = std::move(row);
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
                return pre.span64(*l, b, e, w) ? w : f.span64(st, *l, b, e);
            };
            auto step = [&](size_t p, size_t end) { return cluster_next(*l, p, end); };
            for (const std::pair<size_t, size_t>& r : wrap_ranges(piece, width64, max_rows - out.size(), width, step))
                out.push_back(f.run(st, *l, r.first, r.second));
        }
    }
    if (f.deferrals() != d0)
        for (GlyphRun& r : out)
            r.complete = false;
    return out;
}

}
