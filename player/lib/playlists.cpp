#include "playlists.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <unordered_map>

#include "../core/log.h"
#include "util.h"

namespace fd {

namespace {

constexpr char kMagic[8] = {'F', 'D', 'P', 'L', 'S', 'T', '1', 0};

std::string fold(std::string s)
{
    for (char& c : s)
        if (c >= 'A' && c <= 'Z')
            c = (char)(c - 'A' + 'a');
    return s;
}

bool ends_with_ci(const char* s, const char* tail)
{
    size_t n = strlen(s), m = strlen(tail);
    if (n < m)
        return false;
    for (size_t i = 0; i < m; i++) {
        char a = s[n - m + i];
        if (a >= 'A' && a <= 'Z')
            a = (char)(a - 'A' + 'a');
        if (a != tail[i])
            return false;
    }
    return true;
}

int hex(char c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

std::string uri_path(const std::string& s)
{
    std::string rest = s.substr(7);
    if (rest.compare(0, 9, "localhost") == 0)
        rest = rest.substr(9);
    std::string out;
    for (size_t i = 0; i < rest.size(); i++) {
        int h, l;
        if (rest[i] == '%' && i + 2 < rest.size() && (h = hex(rest[i + 1])) >= 0 && (l = hex(rest[i + 2])) >= 0) {
            out += (char)(h * 16 + l);
            i += 2;
        } else {
            out += rest[i];
        }
    }
    return out;
}

template <class T> void put(std::vector<uint8_t>& out, const T& v)
{
    const uint8_t* p = (const uint8_t*)&v;
    out.insert(out.end(), p, p + sizeof v);
}

void put_str(std::vector<uint8_t>& out, const std::string& s)
{
    put(out, (uint32_t)s.size());
    out.insert(out.end(), s.begin(), s.end());
}

struct Reader {
    const std::vector<uint8_t>& in;
    size_t at = 0;
    bool ok = true;
    template <class T> T get()
    {
        T v{};
        if (at + sizeof v > in.size()) {
            ok = false;
            return v;
        }
        memcpy(&v, in.data() + at, sizeof v);
        at += sizeof v;
        return v;
    }
    std::string str()
    {
        uint32_t n = get<uint32_t>();
        if (!ok || n > in.size() - at) {
            ok = false;
            return "";
        }
        std::string s((const char*)in.data() + at, n);
        at += n;
        return s;
    }
};

}

bool is_playlist(const char* name) { return ends_with_ci(name, ".m3u") || ends_with_ci(name, ".m3u8"); }

std::string m3u_text(const std::vector<uint8_t>& raw, bool m3u8)
{
    size_t skip = raw.size() >= 3 && raw[0] == 0xEF && raw[1] == 0xBB && raw[2] == 0xBF ? 3 : 0;
    const char* p = (const char*)raw.data() + skip;
    size_t n = raw.size() - skip;
    if (m3u8 || utf8_valid(p, n))
        return std::string(p, n);
    return latin1_to_utf8(p, n);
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

std::vector<std::string> m3u_entries(const std::string& text, const std::string& dir, const std::string& root)
{
    std::vector<std::string> out;
    size_t a = 0;
    while (a < text.size()) {
        size_t b = text.find('\n', a);
        std::string line = trim(std::string_view(text).substr(a, b == std::string::npos ? std::string::npos : b - a));
        a = b == std::string::npos ? text.size() : b + 1;
        if (line.empty() || line[0] == '#')
            continue;
        if (line.size() > 7 && fold(line.substr(0, 7)) == "file://")
            line = uri_path(line);
        std::replace(line.begin(), line.end(), '\\', '/');
        std::string rel;
        if (line[0] == '/') {
            std::string r = root + "/";
            rel = line.compare(0, r.size(), r) == 0 ? clean_rel(line.substr(r.size())) : "";
        } else {
            rel = clean_rel(dir.empty() ? line : dir + "/" + line);
        }
        out.push_back(rel);
    }
    return out;
}

PlaylistSet build_playlists(const Snapshot& s, const std::string& data_dir, const std::string& root,
                            const std::vector<std::string>& files)
{
    PlaylistSet set;
    set.stamp = s.head().paths_stamp;
    std::vector<std::pair<uint32_t, uint32_t>> at(s.tracks());
    for (uint32_t i = 0; i < s.tracks(); i++)
        at[i] = {s.track(i).path, i};
    std::sort(at.begin(), at.end());
    std::unordered_map<std::string, uint32_t> exact, folded;
    PathsReader r;
    PathRec rec;
    uint32_t off;
    if (!files.empty() && r.open(data_dir + "/" + kPathsFile, s.head().paths_stamp))
        while (r.next(rec, off)) {
            auto it = std::lower_bound(at.begin(), at.end(), std::make_pair(off, 0u));
            if (it == at.end() || it->first != off || s.track(it->second).id != rec.id)
                continue;
            exact[rec.path] = it->second;
            auto f = folded.emplace(fold(rec.path), it->second);
            if (!f.second)
                f.first->second = kNone;
        }
    for (const std::string& rel : files) {
        std::vector<uint8_t> raw;
        if (!read_file(root + "/" + rel, raw, 1u << 20))
            continue;
        Playlist pl;
        pl.source = rel;
        std::string base = base_of(rel);
        size_t dot = base.rfind('.');
        pl.name = dot == std::string::npos ? base : base.substr(0, dot);
        std::string dir = rel.find('/') == std::string::npos ? "" : dir_of(rel);
        for (const std::string& e : m3u_entries(m3u_text(raw, ends_with_ci(rel.c_str(), ".m3u8")), dir, root)) {
            auto x = exact.find(e);
            if (x != exact.end()) {
                pl.tracks.push_back(x->second);
                continue;
            }
            auto f = folded.find(fold(e));
            if (f != folded.end() && f->second != kNone)
                pl.tracks.push_back(f->second);
            else
                pl.skipped++;
        }
        if (pl.skipped)
            log_info("funeos: playlist %s: %u entries not in the library\n", pl.name.c_str(), pl.skipped);
        set.lists.push_back(std::move(pl));
    }
    std::sort(set.lists.begin(), set.lists.end(), [](const Playlist& x, const Playlist& y) {
        std::string a = fold(x.name), b = fold(y.name);
        return a != b ? a < b : x.source < y.source;
    });
    return set;
}

std::vector<uint8_t> playlists_bytes(const PlaylistSet& set)
{
    std::vector<uint8_t> out(kMagic, kMagic + 8);
    put(out, set.stamp);
    put(out, (uint32_t)set.lists.size());
    for (const Playlist& p : set.lists) {
        put_str(out, p.name);
        put_str(out, p.source);
        put(out, p.skipped);
        put(out, (uint32_t)p.tracks.size());
        for (uint32_t t : p.tracks)
            put(out, t);
    }
    put(out, crc32(out.data(), out.size()));
    return out;
}

bool parse_playlists(const std::vector<uint8_t>& in, PlaylistSet& out)
{
    if (in.size() < 24 || memcmp(in.data(), kMagic, 8) != 0)
        return false;
    uint32_t crc;
    memcpy(&crc, in.data() + in.size() - 4, 4);
    if (crc != crc32(in.data(), in.size() - 4))
        return false;
    Reader r{in, 8};
    PlaylistSet set;
    set.stamp = r.get<uint64_t>();
    uint32_t n = r.get<uint32_t>();
    for (uint32_t i = 0; r.ok && i < n; i++) {
        Playlist p;
        p.name = r.str();
        p.source = r.str();
        p.skipped = r.get<uint32_t>();
        uint32_t k = r.get<uint32_t>();
        if (!r.ok || k > (in.size() - r.at) / 4)
            return false;
        p.tracks.resize(k);
        memcpy(p.tracks.data(), in.data() + r.at, (size_t)k * 4);
        r.at += (size_t)k * 4;
        set.lists.push_back(std::move(p));
    }
    if (!r.ok || r.at != in.size() - 4)
        return false;
    out = std::move(set);
    return true;
}

bool load_playlists(const std::string& data_dir, uint64_t stamp, PlaylistSet& out)
{
    std::vector<uint8_t> in;
    PlaylistSet set;
    if (!read_file(data_dir + "/" + kPlaylistsFile, in, 16u << 20) || !parse_playlists(in, set) || set.stamp != stamp)
        return false;
    out = std::move(set);
    return true;
}

}
