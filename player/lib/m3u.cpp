#include "m3u.h"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <string_view>
#include <strings.h>
#include <unistd.h>
#include <utility>

#include "index.h"
#include "tags.h"
#include "uni.h"
#include "util.h"

namespace fd {

namespace {

std::string lead(const std::string& s) { return !s.empty() && (s[0] == '#' || (unsigned char)s[0] <= ' ') ? "./" + s : s; }

bool extinf(const std::string& line) { return m3u_fold(line.substr(0, 7)) == "#extinf"; }

std::string uri_path(const std::string& s)
{
    std::string rest = s.substr(7);
    if (rest.compare(0, 9, "localhost") == 0)
        rest = rest.substr(9);
    return pct_decode(rest);
}

bool ascii(const std::string& s)
{
    return std::all_of(s.begin(), s.end(), [](char c) { return (unsigned char)c < 0x80; });
}

constexpr size_t kGapMoves = 2048;

}

M3uRoute::M3uRoute(const std::vector<M3uMove>& moved, bool fold, There there) : fold_(fold), there_(std::move(there))
{
    for (const M3uMove& m : moved)
        add(m);
}

void M3uRoute::add(const M3uMove& m)
{
    if (m.from.empty()) {
        written_[m3u_fold(m.to)] = to_.size();
        return;
    }
    area_ = area_ || area_rel(m.to);
    if (m.from != m.to)
        from_[fold_ ? m3u_fold(m.from) : m.from].push_back((uint32_t)to_.size());
    if (m.from != m.to && there_) {
        std::string key = m3u_name_key(m.from);
        wide_ = wide_ || !ascii(key);
        forms_[std::move(key)].push_back((uint32_t)to_.size());
    }
    to_.push_back(m.to);
    auto w = written_.find(m3u_fold(m.from));
    size_t at = w == written_.end() ? 0 : w->second;
    if (w != written_.end())
        written_.erase(w);
    written_.erase(m3u_fold(m.to));
    if (at)
        written_[m3u_fold(m.to)] = at;
}

bool M3uRoute::walk(const Froms& from, std::string& rel, bool form, bool inside, size_t at) const
{
    bool hit = false;
    while (at < to_.size()) {
        std::string was = form ? m3u_name_key(rel) : fold_ ? m3u_fold(rel) : rel;
        if (form && std::count(was.begin(), was.end(), '/') != std::count(rel.begin(), rel.end(), '/'))
            break;
        size_t next = to_.size(), cut = 0;
        size_t n = inside ? rel.rfind('/') : rel.size(), k = inside ? was.rfind('/') : was.size();
        while (n && n != std::string::npos) {
            auto f = from.find(was.substr(0, k));
            if (f != from.end()) {
                auto i = std::lower_bound(f->second.begin(), f->second.end(), (uint32_t)at);
                if (i != f->second.end() && *i < next) {
                    next = *i;
                    cut = n;
                }
            }
            n = rel.rfind('/', n - 1);
            k = k ? was.rfind('/', k - 1) : k;
        }
        if (next == to_.size())
            break;
        rel = to_[next] + rel.substr(cut);
        at = next + 1;
        hit = true;
    }
    return hit;
}

bool M3uRoute::go(std::string& rel, bool inside, size_t at) const
{
    std::string form = rel;
    bool hit = walk(from_, rel, false, inside, at);
    if (!wide_ || ascii(form) || !walk(forms_, form, true, inside, at) || form == rel || there_(rel))
        return hit;
    rel = std::move(form);
    return true;
}

size_t M3uRoute::after(const std::string& list) const
{
    auto w = written_.find(m3u_fold(list));
    return w == written_.end() ? 0 : w->second;
}

void M3uMoves::add(const std::string& root, const std::vector<M3uMove>& moved, bool fold)
{
    root_ = root;
    bool was_fold = fold_;
    fold_ = fold || (fold_ && !moves_.empty());
    if (moves_.empty() || fold_ != was_fold)
        route_ = M3uRoute(moves_, fold_);
    size_t was = moves_.size();
    for (const M3uMove& m : moved)
        if (!m.from.empty()) {
            moves_.push_back(m);
            route_.add(m);
        }
    size_t keep = std::max(kGapMoves / 2, moves_.size() - was);
    if (moves_.size() <= std::max(kGapMoves, keep))
        return;
    moves_.erase(moves_.begin(), moves_.end() - (long)keep);
    route_ = M3uRoute(moves_, fold_);
}

void M3uMoves::wait(const std::string& root, uint32_t moves, uint32_t area)
{
    if (moves || area)
        root_ = root;
    waiting_ = moves;
    area_waiting_ = area;
}

void M3uMoves::clear()
{
    moves_.clear();
    route_ = M3uRoute({}, true);
}

std::string M3uMoves::now(std::string rel) const
{
    route_.go(rel);
    return rel;
}

std::string m3u_name_key(const std::string& path)
{
    std::string f = m3u_fold(path);
    if (ascii(f))
        return f;
    if (utf8_valid(f.data(), f.size()))
        return uni_name(f);
    std::string out;
    for (size_t a = 0; a < f.size();) {
        size_t b = std::min(f.find('/', a), f.size() - 1) + 1;
        std::string part = f.substr(a, b - a);
        out += utf8_valid(part.data(), part.size()) ? uni_name(part) : part;
        a = b;
    }
    return out;
}

std::string m3u_fold(std::string s)
{
    for (char& c : s)
        if (c >= 'A' && c <= 'Z')
            c = (char)(c - 'A' + 'a');
    return s;
}

bool m3u_there(const std::string& path)
{
    return access(path.c_str(), F_OK) == 0 || (errno != ENOENT && errno != ENOTDIR);
}

bool m3u_web_line(std::string_view line)
{
    return (line.size() > 7 && strncasecmp(line.data(), "http://", 7) == 0) ||
           (line.size() > 8 && strncasecmp(line.data(), "https://", 8) == 0);
}

bool m3u_in_radio(std::string_view rel)
{
    size_t n = strlen(kRadioDir);
    return rel.size() > n + 1 && rel[n] == '/' && strncasecmp(rel.data(), kRadioDir, n) == 0 &&
           rel.find('/', n + 1) == std::string_view::npos;
}

bool m3u_stations(std::string_view rel, const std::vector<uint8_t>& raw)
{
    if (!m3u_in_radio(rel))
        return false;
    std::string_view text((const char*)raw.data(), raw.size());
    if (text.compare(0, 3, "\xEF\xBB\xBF") == 0)
        text.remove_prefix(3);
    while (!text.empty()) {
        size_t b = text.find_first_of("\r\n"), at = text.find_first_not_of(" \t");
        if (at != std::string_view::npos && m3u_web_line(text.substr(at, b == std::string_view::npos ? b : b - at)))
            return true;
        text.remove_prefix(b == std::string_view::npos ? text.size() : b + 1);
    }
    return false;
}

bool m3u_is_lost(std::string_view rel) { return rel.find("??") != std::string_view::npos; }

bool m3u_can_lose(const std::string& path)
{
    return std::any_of(path.begin(), path.end(), [](char c) { return ((unsigned char)c & 0xF8) == 0xF0; });
}

std::string m3u_lost(const std::string& path)
{
    std::string out;
    for (size_t i = 0; i < path.size();) {
        bool wide = ((unsigned char)path[i] & 0xF8) == 0xF0;
        size_t n = wide ? std::min<size_t>(4, path.size() - i) : 1;
        if (wide)
            out += "??";
        else
            out += path[i];
        i += n;
    }
    return out;
}

int m3u_cue(const std::string& line)
{
    size_t n = strlen(kCueDirective);
    if (line.size() <= n || m3u_fold(line.substr(0, n)) != m3u_fold(kCueDirective))
        return 0;
    std::string v = trim(std::string_view(line).substr(n));
    if (v.empty() || v.size() > 4 || !std::all_of(v.begin(), v.end(), [](char c) { return c >= '0' && c <= '9'; }))
        return 0;
    int c = std::stoi(v);
    return c <= (int)kChapterCap ? c : 0;
}

std::string clean_rel(const std::string& path)
{
    std::vector<std::string> parts;
    size_t a = 0;
    while (a <= path.size()) {
        size_t b = path.find('/', a);
        if (b == std::string::npos)
            b = path.size();
        std::string seg = path.substr(a, b - a);
        a = b + 1;
        if (seg.empty() || seg == ".")
            continue;
        if (seg == "..") {
            if (parts.empty())
                return "";
            parts.pop_back();
            continue;
        }
        parts.push_back(seg);
    }
    std::string out;
    for (const std::string& s : parts)
        out += (out.empty() ? "" : "/") + s;
    return out;
}

std::string m3u_rel(std::string line, const std::string& dir, const std::string& root)
{
    if (line.size() > 7 && m3u_fold(line.substr(0, 7)) == "file://")
        line = uri_path(line);
    std::replace(line.begin(), line.end(), '\\', '/');
    if (line.empty())
        return "";
    bool area = area_rel(dir + "/");
    if (line[0] == '/') {
        std::string r = root + "/";
        std::string in = line.compare(0, r.size(), r) == 0 ? clean_rel(line.substr(r.size())) : "";
        return in.empty() || !area ? in : kAreaPrefix + in;
    }
    std::string rel = clean_rel(dir.empty() ? line : dir + "/" + line);
    return area && !area_rel(rel) ? "" : rel;
}

std::string m3u_tail(const std::string& text)
{
    std::string line = trim(text);
    size_t nl = line.rfind('\n');
    if (nl != std::string::npos)
        line = trim(std::string_view(line).substr(nl + 1));
    std::replace(line.begin(), line.end(), '\\', '/');
    if (line.empty() || line[0] == '/' || line[0] == '#' || m3u_fold(line.substr(0, 7)) == "file://")
        return "";
    for (size_t a = 0; a <= line.size();) {
        size_t b = std::min(line.find('/', a), line.size());
        if (line.compare(a, b - a, "..") == 0)
            return "";
        a = b + 1;
    }
    return clean_rel(line);
}

M3u m3u_parse(const std::vector<uint8_t>& raw, const std::string& dir, const std::string& root)
{
    M3u m;
    size_t skip = raw.size() >= 3 && raw[0] == 0xEF && raw[1] == 0xBB && raw[2] == 0xBF ? 3 : 0;
    m.bom.assign((const char*)raw.data(), skip);
    std::string text((const char*)raw.data() + skip, raw.size() - skip);
    size_t nl = text.find('\n');
    if (nl != std::string::npos && nl > 0 && text[nl - 1] == '\r')
        m.eol = "\r\n";
    std::string group;
    int cue = 0;
    auto flush = [&] {
        size_t a = 0;
        while (a < group.size()) {
            size_t b = group.find('\n', a);
            b = b == std::string::npos ? group.size() : b + 1;
            m.items.push_back({group.substr(a, b - a), "", false, 0xFFFFFFFFu});
            a = b;
        }
        group.clear();
    };
    size_t a = 0;
    while (a < text.size()) {
        size_t b = text.find('\n', a);
        b = b == std::string::npos ? text.size() : b + 1;
        std::string raw_line = text.substr(a, b - a);
        a = b;
        std::string line = trim(raw_line);
        if (line.empty()) {
            flush();
            cue = 0;
            m.items.push_back({raw_line, "", false, 0xFFFFFFFFu});
        } else if (line[0] == '#') {
            int c = m3u_cue(line);
            if (extinf(line))
                flush();
            if (!group.empty() || extinf(line) || c)
                group += raw_line;
            else
                m.items.push_back({raw_line, "", false, 0xFFFFFFFFu});
            if (c)
                cue = c;
        } else {
            m.items.push_back({group + raw_line, m3u_rel(line, dir, root), true, 0xFFFFFFFFu});
            m.items.back().cue = (uint16_t)cue;
            cue = 0;
            group.clear();
        }
    }
    flush();
    return m;
}

std::vector<std::string> m3u_rows(const M3u& m)
{
    std::vector<std::string> out;
    for (const M3uItem& it : m.items)
        if (it.entry && !it.rel.empty())
            out.push_back(track_key(it.rel, it.cue));
    return out;
}

std::vector<uint8_t> m3u_bytes(const M3u& m)
{
    std::vector<uint8_t> out(m.bom.begin(), m.bom.end());
    for (const M3uItem& it : m.items)
        out.insert(out.end(), it.text.begin(), it.text.end());
    return out;
}

size_t m3u_size(const M3u& m)
{
    size_t n = m.bom.size();
    for (const M3uItem& it : m.items)
        n += it.text.size();
    return n;
}

std::string m3u_relative(const std::string& rel, const std::string& dir)
{
    std::string d = clean_rel(dir), up;
    while (!d.empty()) {
        std::string head = d + "/";
        if (rel.compare(0, head.size(), head) == 0)
            return lead(up + rel.substr(head.size()));
        size_t k = d.rfind('/');
        d = k == std::string::npos ? "" : d.substr(0, k);
        up += "../";
    }
    return lead(up + rel);
}

bool m3u_relink(M3u& m, const std::string& dir, const M3uRoute& route, size_t at)
{
    bool hit = false;
    for (M3uItem& it : m.items) {
        if (!it.entry || area_rel(it.rel) != route.area() ||
            !route.go(it.rel, false, std::max(at, (size_t)std::exchange(it.at, 0))))
            continue;
        std::string& t = it.text;
        size_t end = t.size();
        while (end && (t[end - 1] == '\n' || t[end - 1] == '\r'))
            end--;
        size_t start = end ? t.rfind('\n', end - 1) : std::string::npos;
        start = start == std::string::npos ? 0 : start + 1;
        t = t.substr(0, start) + m3u_relative(it.rel, dir) + t.substr(end);
        hit = true;
    }
    return hit;
}

size_t m3u_unit(const M3u& m, size_t i)
{
    size_t at = i;
    for (size_t k = i; k-- > 0;) {
        std::string line = trim(m.items[k].text);
        if (m.items[k].entry || line.empty() || line[0] != '#')
            break;
        if (extinf(line) || m3u_cue(line))
            at = k;
    }
    return at;
}

size_t m3u_insert(M3u& m, size_t before, const std::string& rel, const std::string& dir, int cue)
{
    if (m.items.empty() && m.bom.empty())
        m.items.push_back({"#EXTM3U" + m.eol, "", false, 0xFFFFFFFFu});
    size_t at = m.items.size(), n = 0;
    for (size_t i = 0; before != SIZE_MAX && i < m.items.size(); i++)
        if (m.items[i].entry && n++ == before) {
            at = i;
            break;
        }
    if (at == m.items.size() && at > 0) {
        std::string& last = m.items[at - 1].text;
        if (!last.empty() && last.back() != '\n')
            last += m.eol;
    }
    at = m3u_unit(m, at);
    M3uItem it;
    it.text = (cue ? kCueDirective + std::to_string(cue) + m.eol : "") + m3u_relative(rel, dir) + m.eol;
    it.rel = rel;
    it.entry = true;
    it.cue = (uint16_t)cue;
    m.items.insert(m.items.begin() + (long)at, it);
    return at;
}

void m3u_erase(M3u& m, size_t i)
{
    m.items.erase(m.items.begin() + (long)m3u_unit(m, i), m.items.begin() + (long)i + 1);
}

size_t m3u_remove(M3u& m, const std::string& rel)
{
    size_t n = 0;
    for (size_t i = m.items.size(); i-- > 0;)
        if (m.items[i].entry && m.items[i].rel == rel) {
            size_t u = m3u_unit(m, i);
            m3u_erase(m, i);
            i = u;
            n++;
        }
    return n;
}

void m3u_swap(M3u& m, size_t a, size_t b)
{
    if (a == b)
        return;
    if (a > b)
        std::swap(a, b);
    for (size_t i : {a, b}) {
        std::string& t = m.items[i].text;
        if (!t.empty() && t.back() != '\n')
            t += m.eol;
    }
    size_t sa = m3u_unit(m, a), sb = m3u_unit(m, b);
    std::vector<M3uItem> out(m.items.begin(), m.items.begin() + (long)sa);
    out.insert(out.end(), m.items.begin() + (long)sb, m.items.begin() + (long)b + 1);
    out.insert(out.end(), m.items.begin() + (long)a + 1, m.items.begin() + (long)sb);
    out.insert(out.end(), m.items.begin() + (long)sa, m.items.begin() + (long)a + 1);
    out.insert(out.end(), m.items.begin() + (long)b + 1, m.items.end());
    m.items = std::move(out);
}

void m3u_split(M3u& m, size_t i, const std::vector<int>& cues)
{
    const std::string& text = m.items[i].text;
    std::vector<std::string> lines;
    for (size_t a = 0; a < text.size();) {
        size_t b = text.find('\n', a);
        b = b == std::string::npos ? text.size() : b + 1;
        lines.push_back(text.substr(a, b - a));
        a = b;
    }
    if (lines.empty() || cues.empty())
        return;
    std::string keep;
    for (size_t k = 0; k + 1 < lines.size(); k++) {
        std::string line = trim(lines[k]);
        if (!extinf(line) && !m3u_cue(line))
            keep += lines[k];
    }
    std::vector<M3uItem> out;
    for (size_t k = 0; k < cues.size(); k++) {
        M3uItem n = m.items[i];
        std::string path = lines.back();
        if (k + 1 < cues.size() && path.back() != '\n')
            path += m.eol;
        n.text = (k ? "" : keep) + kCueDirective + std::to_string(cues[k]) + m.eol + path;
        n.cue = (uint16_t)cues[k];
        n.run = 1;
        out.push_back(n);
    }
    m.items.erase(m.items.begin() + (long)i);
    m.items.insert(m.items.begin() + (long)i, out.begin(), out.end());
}

}
