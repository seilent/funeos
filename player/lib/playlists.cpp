#include "playlists.h"

#include <algorithm>
#include <cstdint>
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
        if (read_or_tmp(root + "/" + rel, raw, 1u << 20) <= 0)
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

bool writable_list(const std::string& source)
{
    return ends_with_ci(source.c_str(), ".m3u8") && m3u_fold(source) != m3u_fold(kFavoritesFile);
}

void ListDoc::resolve(const Snapshot* snap, const std::string& data_dir)
{
    std::unordered_map<uint64_t, std::vector<size_t>> want;
    auto alias = [this](const M3uItem& it) {
        auto a = alias_.find(m3u_fold(it.rel));
        return a == alias_.end() ? std::string() : a->second;
    };
    for (size_t i = 0; i < doc.items.size(); i++) {
        M3uItem& it = doc.items[i];
        it.ref = kNone;
        if (!it.entry || it.rel.empty())
            continue;
        std::string other = alias(it);
        for (const std::string* p : {&it.rel, &other})
            if (!p->empty())
                for (uint64_t salt = 0; salt < 4; salt++)
                    want[hash64(*p, salt)].push_back(i);
    }
    PathRec rec;
    for (uint32_t t = 0; snap && !want.empty() && t < snap->tracks(); t++) {
        auto it = want.find(snap->track(t).id);
        if (it == want.end())
            continue;
        bool read = false;
        for (size_t i : it->second)
            if (doc.items[i].ref == kNone) {
                if (!read && !snap->path(t, rec))
                    break;
                read = true;
                if (rec.path == doc.items[i].rel || rec.path == alias(doc.items[i]))
                    doc.items[i].ref = t;
            }
    }
    std::unordered_map<std::string, std::vector<size_t>> folded;
    bool fresh = false;
    uint64_t stamp = snap ? snap->head().paths_stamp : 0;
    if (stamp != fold_stamp_) {
        tried_.clear();
        fold_stamp_ = stamp;
    }
    for (size_t i = 0; i < doc.items.size(); i++)
        if (doc.items[i].entry && !doc.items[i].rel.empty() && doc.items[i].ref == kNone) {
            std::string k = m3u_fold(doc.items[i].rel);
            fresh = fresh || !tried_.count(k);
            folded[k].push_back(i);
        }
    PathsReader r;
    uint32_t off;
    if (snap && fresh && !data_dir.empty() && r.open(data_dir + "/" + kPathsFile, stamp)) {
        fold_passes_++;
        std::vector<std::pair<uint32_t, uint32_t>> at(snap->tracks());
        for (uint32_t i = 0; i < snap->tracks(); i++)
            at[i] = {snap->track(i).path, i};
        std::sort(at.begin(), at.end());
        std::unordered_map<std::string, std::pair<uint32_t, std::string>> hit;
        while (r.next(rec, off)) {
            auto f = folded.find(m3u_fold(rec.path));
            if (f == folded.end())
                continue;
            auto a = std::lower_bound(at.begin(), at.end(), std::make_pair(off, 0u));
            if (a == at.end() || a->first != off || snap->track(a->second).id != rec.id)
                continue;
            auto h = hit.emplace(f->first, std::make_pair(a->second, rec.path));
            if (!h.second && h.first->second.first != a->second)
                h.first->second.first = kNone;
        }
        for (const auto& f : folded)
            tried_.insert(f.first);
        for (const auto& h : hit)
            if (h.second.first != kNone) {
                alias_[h.first] = h.second.second;
                for (size_t i : folded[h.first])
                    doc.items[i].ref = h.second.first;
            }
    }
    index();
}

void ListDoc::index()
{
    list.tracks.clear();
    list.skipped = 0;
    for (const M3uItem& it : doc.items)
        if (it.entry) {
            if (it.ref != kNone)
                list.tracks.push_back(it.ref);
            else
                list.skipped++;
        }
}

int ListDoc::add(const Snapshot& s, const std::vector<uint32_t>& tracks, bool top, bool unique)
{
    std::unordered_set<uint32_t> have;
    if (unique)
        have.insert(list.tracks.begin(), list.tracks.end());
    int n = 0;
    PathRec rec;
    for (uint32_t t : tracks) {
        if (t >= s.tracks() || (unique && !have.insert(t).second) || !s.path(t, rec))
            continue;
        doc.items[m3u_insert(doc, top ? (size_t)n : SIZE_MAX, rec.path, dir)].ref = t;
        n++;
    }
    if (n)
        index();
    return n;
}

long ListDoc::entry_of(size_t row, uint32_t track) const
{
    size_t k = 0;
    for (size_t i = 0; i < doc.items.size(); i++)
        if (doc.items[i].entry && doc.items[i].ref != kNone && k++ == row) {
            if (doc.items[i].ref == track)
                return (long)i;
            break;
        }
    for (size_t i = 0; i < doc.items.size(); i++)
        if (doc.items[i].entry && doc.items[i].ref == track)
            return (long)i;
    return -1;
}

bool ListDoc::remove_row(size_t row, uint32_t track)
{
    long i = entry_of(row, track);
    if (i < 0)
        return false;
    m3u_erase(doc, (size_t)i);
    index();
    return true;
}

bool ListDoc::move_row(size_t row, uint32_t track, int d)
{
    long i = entry_of(row, track);
    if (i < 0 || d == 0)
        return false;
    for (long j = i + (d > 0 ? 1 : -1); j >= 0 && j < (long)doc.items.size(); j += d > 0 ? 1 : -1)
        if (doc.items[(size_t)j].entry && doc.items[(size_t)j].ref != kNone) {
            m3u_swap(doc, (size_t)i, (size_t)j);
            index();
            return true;
        }
    return false;
}

}
