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
        out.push_back(m3u_rel(line, dir, root));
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
            auto f = folded.emplace(m3u_fold(rec.path), it->second);
            if (!f.second)
                f.first->second = kNone;
        }
    for (const std::string& rel : files) {
        if (m3u_fold(rel) == m3u_fold(kFavoritesFile))
            continue;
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
            auto f = folded.find(m3u_fold(e));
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
        std::string a = m3u_fold(x.name), b = m3u_fold(y.name);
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
