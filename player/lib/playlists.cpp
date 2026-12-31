#include "playlists.h"

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unordered_map>
#include <utility>

#include "../core/ifaces.h"
#include "../core/log.h"
#include "../core/logevent.h"
#include "library.h"
#include "scan.h"
#include "section.h"
#include "treefs.h"
#include "util.h"

namespace fd {

namespace {

constexpr uint32_t kHeld = kNone - 1, kLookupSteps = 16;
constexpr int kNameRank = INT32_MAX / 2;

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

bool ascii(const std::string& s)
{
    return std::all_of(s.begin(), s.end(), [](char c) { return (unsigned char)c < 0x80; });
}

int fs_read(const TreeFs& fs, const std::string& path, std::vector<uint8_t>& out, size_t cap)
{
    TreeRes r = fs.read(path, out, cap);
    if (r.cls == TreeErr::Gone)
        r = fs.read(path + ".tmp", out, cap);
    if (r.cls == TreeErr::Gone)
        return 0;
    if (r.cls != TreeErr::Ok)
        return -(r.err ? r.err : EIO);
    return out.size() <= cap ? 1 : -EFBIG;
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

class Tails {
public:
    bool empty() const { return wants_.empty(); }
    bool ascii_only() const { return ascii_; }
    uint32_t best(size_t w) const { return wants_[w].tied ? kNone : wants_[w].best; }

    size_t want(const std::string& dir, const std::string& tail)
    {
        auto at = index_.emplace(dir + '\n' + tail, wants_.size());
        if (!at.second)
            return at.first->second;
        auto d = folder_of_.emplace(dir, folders_.size());
        if (d.second) {
            Folder f;
            f.fdir = m3u_fold(dir);
            f.ndir = m3u_name_key(dir);
            for (std::string up = dir; !up.empty();) {
                size_t k = up.rfind('/');
                up = k == std::string::npos ? "" : up.substr(0, k);
                f.ups.push_back(up);
                f.fups.push_back(m3u_fold(up));
                f.nups.push_back(m3u_name_key(up));
            }
            folders_.push_back(std::move(f));
        }
        Want w;
        w.tail = tail;
        w.ftail = m3u_fold(tail);
        w.ntail = m3u_name_key(tail);
        ascii_ = ascii_ && ascii(w.ntail);
        w.folder = d.first->second;
        base_[base_of(w.ntail)].push_back(wants_.size());
        wants_.push_back(std::move(w));
        return at.first->second;
    }

    const std::vector<size_t>* bucket(const std::string& name) const
    {
        if (wants_.empty())
            return nullptr;
        auto b = base_.find(base_of(name));
        return b == base_.end() ? nullptr : &b->second;
    }

    void hold(const std::vector<std::string>& set, bool area)
    {
        for (const std::string& e : set) {
            if (area_rel(e) != area)
                continue;
            if (e.empty() || e.back() != '/') {
                std::string name = m3u_name_key(e);
                if (const std::vector<size_t>* b = bucket(name))
                    offer(*b, e, name, kHeld);
                continue;
            }
            for (size_t i = 0; i < wants_.size(); i++)
                offer({i}, e + wants_[i].tail, m3u_name_key(e + wants_[i].tail), kHeld);
        }
    }

    void offer(const std::vector<size_t>& bucket, const std::string& path, const std::string& name, uint32_t t)
    {
        std::string fpath = m3u_fold(path);
        for (size_t i : bucket) {
            Want& w = wants_[i];
            const Folder& d = folders_[w.folder];
            size_t step = steps(fpath, w.ftail, d.fdir, d.fups);
            bool named = step == SIZE_MAX;
            if (named)
                step = steps(name, w.ntail, d.ndir, d.nups);
            if (step == SIZE_MAX)
                continue;
            size_t n = w.tail.size(), m = path.size(), x = m > n ? m - n - 1 : 0;
            bool exact = !named && path.compare(m - n, n, w.tail) == 0 &&
                         (step >= d.ups.size() || path.compare(0, x, d.ups[step]) == 0);
            int rank = named ? kNameRank + (int)step : (int)step * 2 + !exact;
            if (rank < w.rank) {
                w.rank = rank;
                w.best = t;
                w.tied = false;
            } else if (rank == w.rank && t != w.best && (named || step >= d.ups.size())) {
                w.tied = true;
            }
        }
    }

private:
    struct Folder {
        std::string fdir, ndir;
        std::vector<std::string> ups, fups, nups;
    };
    struct Want {
        std::string tail, ftail, ntail;
        size_t folder = 0;
        uint32_t best = kNone;
        int rank = INT32_MAX;
        bool tied = false;
    };

    static size_t steps(const std::string& path, const std::string& tail, const std::string& dir,
                        const std::vector<std::string>& ups)
    {
        size_t n = tail.size(), m = path.size();
        if (m < n || (m > n && path[m - n - 1] != '/') || path.compare(m - n, n, tail) != 0)
            return SIZE_MAX;
        std::string from = path.substr(0, m > n ? m - n - 1 : 0);
        if (from == dir)
            return SIZE_MAX;
        size_t step = (size_t)(std::find(ups.begin(), ups.end(), from) - ups.begin());
        return step + (step == ups.size() && from.find('/') != std::string::npos);
    }

    bool ascii_ = true;
    std::vector<Folder> folders_;
    std::vector<Want> wants_;
    std::unordered_map<std::string, size_t> index_, folder_of_;
    std::unordered_map<std::string, std::vector<size_t>> base_;
};

std::vector<std::string> fold_set(const std::vector<std::string>& set)
{
    std::vector<std::string> out;
    for (const std::string& e : set)
        out.push_back(m3u_fold(e));
    std::sort(out.begin(), out.end());
    return out;
}

std::vector<std::string> name_set(const std::vector<std::string>& set)
{
    std::vector<std::string> out;
    for (const std::string& e : set)
        out.push_back(m3u_name_key(e));
    std::sort(out.begin(), out.end());
    return out;
}

}

std::vector<std::string> lost_set(const std::vector<std::string>& set)
{
    std::vector<std::string> out;
    for (const std::string& e : set)
        if (m3u_can_lose(e))
            out.push_back(m3u_fold(m3u_lost(e)));
    std::sort(out.begin(), out.end());
    return out;
}

bool is_playlist(const char* name) { return ends_with_ci(name, ".m3u") || ends_with_ci(name, ".m3u8"); }

std::string book_origin(uint64_t key)
{
    char hex[17];
    snprintf(hex, sizeof hex, "%016llx", (unsigned long long)key);
    return kBookOrigin + std::string(hex);
}

bool is_book_origin(const std::string& origin) { return origin.compare(0, strlen(kBookOrigin), kBookOrigin) == 0; }

std::string m3u_text(const std::vector<uint8_t>& raw, bool m3u8)
{
    size_t skip = raw.size() >= 3 && raw[0] == 0xEF && raw[1] == 0xBB && raw[2] == 0xBF ? 3 : 0;
    const char* p = (const char*)raw.data() + skip;
    size_t n = raw.size() - skip;
    if (m3u8 || utf8_valid(p, n))
        return std::string(p, n);
    return latin1_to_utf8(p, n);
}

std::vector<M3uEntry> m3u_entries(const std::string& text, const std::string& dir, const std::string& root)
{
    std::vector<M3uEntry> out;
    size_t a = 0;
    int cue = 0;
    while (a < text.size()) {
        size_t b = text.find('\n', a);
        std::string line = trim(std::string_view(text).substr(a, b == std::string::npos ? std::string::npos : b - a));
        a = b == std::string::npos ? text.size() : b + 1;
        if (line.empty())
            cue = 0;
        else if (line[0] == '#')
            cue = m3u_cue(line) ? m3u_cue(line) : cue;
        else
            out.push_back({m3u_rel(line, dir, root), line, std::exchange(cue, 0)});
    }
    return out;
}

PlaylistSet build_playlists(const Snapshot& s, const std::string& data_dir, const std::string& root,
                            const std::vector<std::string>& files, const TreeFs* fs,
                            const std::vector<std::string>& not_read)
{
    PlaylistSet set;
    set.stamp = s.head().paths_stamp;
    set.scanned = true;
    set.not_read = not_read;
    std::vector<std::pair<uint32_t, uint32_t>> at(s.tracks());
    for (uint32_t i = 0; i < s.tracks(); i++)
        at[i] = {s.track(i).path, i};
    std::sort(at.begin(), at.end());
    std::unordered_map<std::string, uint32_t> exact, folded, lost;
    PathsReader r;
    PathRec rec;
    uint32_t off;
    if (!files.empty() && r.open(data_dir + "/" + kPathsFile, s.head().paths_stamp))
        while (r.next(rec, off)) {
            auto it = std::lower_bound(at.begin(), at.end(), std::make_pair(off, 0u));
            if (it == at.end() || it->first != off || s.track(it->second).id != rec.id)
                continue;
            uint32_t k = (uint32_t)(it - at.begin());
            exact[rec.path] = k;
            auto f = folded.emplace(m3u_fold(rec.path), k);
            if (!f.second)
                f.first->second = kNone;
            if (!m3u_can_lose(rec.path))
                continue;
            auto l = lost.emplace(m3u_fold(m3u_lost(rec.path)), k);
            if (!l.second)
                l.first->second = kNone;
        }
    struct Entry {
        uint32_t k;
        int cue;
        size_t tail;
        uint32_t lost;
        const uint32_t* named;
    };
    std::vector<std::vector<Entry>> entries;
    Tails tails;
    std::unordered_map<std::string, uint32_t> named;
    std::vector<std::string> unread = fold_set(not_read), unread_lost = lost_set(not_read),
                             unread_name = name_set(not_read);
    for (const std::string& rel : files) {
        if (m3u_fold(rel) == m3u_fold(kFavoritesFile))
            continue;
        std::vector<uint8_t> raw;
        std::string path = root + "/" + rel;
        int st = fs ? fs_read(*fs, path, raw, kListReadMax) : read_or_tmp(path, raw, kListReadMax);
        if (st == 0 || (st > 0 && m3u_stations(rel, raw)))
            continue;
        Playlist pl;
        pl.source = rel;
        std::string base = base_of(rel);
        size_t dot = base.rfind('.');
        pl.name = dot == std::string::npos ? base : base.substr(0, dot);
        if (st < 0) {
            fprintf(stderr, "funeos: playlist %s: %s\n", rel.c_str(), strerror(-st));
            set.unread.push_back({pl.name, rel, -st});
            continue;
        }
        std::string dir = rel.find('/') == std::string::npos ? "" : dir_of(rel);
        std::vector<Entry> es;
        for (const M3uEntry& e : m3u_entries(m3u_text(raw, ends_with_ci(rel.c_str(), ".m3u8")), dir, root)) {
            auto x = exact.find(e.rel);
            bool held = x == exact.end() && not_read_has(unread, m3u_fold(e.rel));
            auto f = x == exact.end() && !held ? folded.find(m3u_fold(e.rel)) : folded.end();
            uint32_t k = x != exact.end() ? x->second : f != folded.end() ? f->second : kNone;
            std::string tail = k == kNone && !held ? m3u_tail(e.line) : "";
            uint32_t l = kNone;
            if (k == kNone && !held && !lost.empty() && m3u_is_lost(e.rel)) {
                std::string key = m3u_fold(e.rel);
                auto at_lost = lost.find(key);
                if (at_lost != lost.end() && folded.find(key) == folded.end() && !not_read_has(unread_lost, key))
                    l = at_lost->second;
            }
            const uint32_t* n = nullptr;
            if (x == exact.end() && !held && f == folded.end() && !e.rel.empty()) {
                std::string key = m3u_name_key(e.rel);
                if (!not_read_has(unread_name, key))
                    n = &named.emplace(key, kNone).first->second;
            }
            es.push_back({k, e.cue, tail.empty() ? SIZE_MAX : tails.want(dir, tail), l, n});
        }
        entries.push_back(std::move(es));
        set.lists.push_back(std::move(pl));
    }
    PathsReader r2;
    bool folds = tails.ascii_only() &&
                 std::all_of(named.begin(), named.end(), [](const auto& n) { return ascii(n.first); });
    if (!(tails.empty() && named.empty()) && r2.open(data_dir + "/" + kPathsFile, s.head().paths_stamp))
        while (r2.next(rec, off)) {
            std::string name = folds ? m3u_fold(rec.path) : m3u_name_key(rec.path);
            const std::vector<size_t>* b = tails.bucket(name);
            auto n = named.find(name);
            if (!b && n == named.end())
                continue;
            auto it = std::lower_bound(at.begin(), at.end(), std::make_pair(off, 0u));
            if (it == at.end() || it->first != off || s.track(it->second).id != rec.id)
                continue;
            uint32_t k = (uint32_t)(it - at.begin());
            if (b)
                tails.offer(*b, rec.path, name, k);
            if (n != named.end())
                n->second = n->second == kNone || n->second == k ? k : kHeld;
        }
    tails.hold(not_read, false);
    for (size_t i = 0; i < set.lists.size(); i++) {
        Playlist& pl = set.lists[i];
        auto add = [&](uint32_t k, int cue) {
            uint32_t off = at[k].first;
            bool whole = track_sub(s.track(at[k].second)) == 0;
            size_t was = pl.tracks.size();
            for (; k < at.size() && at[k].first == off; k++)
                if (whole || !cue || track_sub(s.track(at[k].second)) == cue)
                    pl.tracks.push_back(at[k].second);
            return pl.tracks.size() > was;
        };
        for (const Entry& e : entries[i]) {
            uint32_t k = e.k == kNone && e.named && *e.named != kHeld ? *e.named : e.k;
            if (k == kNone && e.tail != SIZE_MAX)
                k = tails.best(e.tail);
            if (k == kNone)
                k = e.lost;
            if (k == kNone || k == kHeld || !add(k, e.cue))
                pl.skipped++;
        }
        if (pl.skipped)
            log_event("funeos: playlist %s: %u entries not in the library\n", pl.name.c_str(), pl.skipped);
    }
    place_lists(set, read_list_order(root, fs));
    return set;
}

bool list_before(const std::string& name, const std::string& source, const std::string& other_name,
                 const std::string& other_source)
{
    std::string a = section_key(name, false).sort, b = section_key(other_name, false).sort;
    bool area = area_rel(source), other_area = area_rel(other_source);
    return a != b ? a < b : area != other_area ? other_area : source < other_source;
}

bool list_twin(const PlaylistSet& set, const std::string& source, const std::string& name)
{
    auto same = [&](const auto& l) { return l.source != source && m3u_fold(l.name) == m3u_fold(name); };
    return area_rel(source) && (std::any_of(set.lists.begin(), set.lists.end(), same) ||
                                std::any_of(set.unread.begin(), set.unread.end(), same));
}

void area_sources(PlaylistSet& set, const std::string& prefix)
{
    auto put = [&prefix](auto& lists) {
        for (auto& l : lists)
            if (!area_rel(l.source))
                l.source.insert(0, prefix);
    };
    put(set.lists);
    put(set.unread);
}

void sort_lists(PlaylistSet& set)
{
    std::sort(set.lists.begin(), set.lists.end(),
              [](const Playlist& x, const Playlist& y) { return list_before(x, y); });
    std::sort(set.unread.begin(), set.unread.end(),
              [](const UnreadList& x, const UnreadList& y) { return list_before(x, y); });
}

void place_lists(PlaylistSet& set, std::vector<std::string> order)
{
    std::unordered_map<std::string, uint32_t> at;
    for (const std::string& source : order)
        at.emplace(m3u_fold(source), (uint32_t)at.size());
    auto place = [&at](auto& lists) {
        for (auto& l : lists) {
            auto it = at.find(m3u_fold(l.source));
            l.place = it == at.end() ? kNone : it->second;
        }
    };
    place(set.lists);
    place(set.unread);
    set.order = std::move(order);
    sort_lists(set);
}

std::vector<std::string> read_list_order(const std::string& root, const TreeFs* fs, int* got)
{
    std::vector<uint8_t> raw;
    std::string path = root + "/" + kListOrderFile;
    int st = fs ? fs_read(*fs, path, raw, kListReadMax) : read_or_tmp(path, raw, kListReadMax);
    if (st < 0)
        fprintf(stderr, "funeos: playlist order: %s\n", strerror(-st));
    if (got)
        *got = st;
    std::vector<std::string> order;
    std::unordered_set<std::string> seen;
    std::string text = st > 0 ? m3u_text(raw, true) : "";
    for (size_t a = 0; a < text.size();) {
        size_t b = std::min(text.find('\n', a), text.size());
        std::string line = text.substr(a, b - a);
        a = b + 1;
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (!line.empty() && seen.insert(m3u_fold(line)).second)
            order.push_back(std::move(line));
    }
    return order;
}

std::vector<uint8_t> list_order_bytes(const std::vector<std::string>& order)
{
    std::vector<uint8_t> out;
    for (const std::string& source : order) {
        out.insert(out.end(), source.begin(), source.end());
        out.push_back('\n');
    }
    return out;
}

std::vector<uint8_t> playlists_bytes(const PlaylistSet& set)
{
    std::vector<uint8_t> out(kPlaylistsMagic, kPlaylistsMagic + 8);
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
    if (in.size() < 24 || memcmp(in.data(), kPlaylistsMagic, 8) != 0)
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
        if (k)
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
    return ends_with_ci(source.c_str(), ".m3u8") &&
           m3u_fold(area_rel(source) ? source.substr(kAreaPrefixLen) : source) != m3u_fold(kFavoritesFile);
}

void ListDoc::land(const ListDoc& d)
{
    if (d.fold_stamp_ != fold_stamp_)
        return;
    tried_.insert(d.tried_.begin(), d.tried_.end());
    for (const auto& f : d.first_)
        first_[f.first] = f.second;
    for (const auto& a : d.alias_)
        alias_[a.first] = a.second;
    for (const auto& t : d.tail_)
        tail_[t.first] = t.second;
    was_.clear();
    fold_passes_ += d.fold_passes_;
}

std::string list_tail(const Playlist& p, bool counted)
{
    std::string s;
    if (p.tracks.empty())
        return s;
    if (counted && p.skipped)
        s = ", " + std::to_string(p.skipped) + " not found";
    if (!writable_list(p.source) && m3u_fold(p.source) != m3u_fold(kFavoritesFile))
        s += ", read only";
    return s;
}

void ListDoc::resolve(const Snapshot* snap, const std::string& data_dir, const std::vector<std::string>& not_read,
                      const KeyTable* keys, std::vector<M3uItem>* owed)
{
    snap_ = snap;
    uint64_t stamp = snap ? snap->head().paths_stamp : 0;
    if (stamp != fold_stamp_) {
        for (auto* m : {&tail_, &alias_})
            for (auto& a : *m)
                was_[a.first] = std::move(a.second);
        tried_.clear();
        first_.clear();
        alias_.clear();
        tail_.clear();
        fold_stamp_ = stamp;
    }
    std::unordered_map<uint64_t, std::vector<size_t>> want;
    auto known = [this](const M3uItem& it) {
        auto a = alias_.find(m3u_fold(it.rel));
        return a == alias_.end() ? it.rel : a->second;
    };
    for (size_t i = 0; i < doc.items.size(); i++) {
        M3uItem& it = doc.items[i];
        it.ref = kNone;
        it.run = 1;
        if (!it.entry || it.rel.empty())
            continue;
        std::string key = known(it) + (it.cue ? "#" + std::to_string(it.cue) : "");
        for (uint64_t salt = 0; salt < 4; salt++)
            want[hash64(key, salt)].push_back(i);
    }
    PathRec rec;
    auto offer = [&](uint32_t t, const std::vector<size_t>& items) {
        bool read = false;
        for (size_t i : items)
            if (doc.items[i].ref == kNone) {
                if (!read && !snap->path(t, rec))
                    break;
                read = true;
                if (rec.path == known(doc.items[i]) && track_sub(snap->track(t)) == doc.items[i].cue)
                    doc.items[i].ref = t;
            }
    };
    if (snap && keys && want.size() < snap->tracks() / kLookupSteps) {
        std::vector<std::pair<uint32_t, const std::vector<size_t>*>> hits;
        for (const auto& w : want)
            for (auto r = keys->tracks(w.first); r.first != r.second; ++r.first)
                hits.push_back({*r.first, &w.second});
        std::sort(hits.begin(), hits.end());
        for (const auto& h : hits)
            offer(h.first, *h.second);
    } else {
        for (uint32_t t = 0; snap && !want.empty() && t < snap->tracks(); t++)
            if (auto it = want.find(snap->track(t).id); it != want.end())
                offer(t, it->second);
    }
    auto pick = [snap](uint32_t first, int cue) {
        if (!cue || !track_sub(snap->track(first)))
            return first;
        for (uint32_t t = first; t < snap->tracks() && snap->track(t).path == snap->track(first).path; t++)
            if (track_sub(snap->track(t)) == cue)
                return t;
        return kNone;
    };
    std::unordered_map<std::string, std::vector<size_t>> folded;
    std::unordered_map<std::string, std::pair<std::string, std::vector<size_t>>> tailed;
    std::vector<std::string> unread = fold_set(not_read);
    std::unordered_set<std::string> names;
    auto held = [&](const std::string& k, const std::string& tk, int cue) {
        auto w = tk.empty() ? was_.end() : was_.find(tk);
        w = w == was_.end() ? was_.find(k) : w;
        if (w == was_.end())
            return kNone;
        std::string key = w->second + (cue ? "#" + std::to_string(cue) : "");
        for (uint64_t salt = 0; salt < 4; salt++)
            for (auto r = keys->tracks(hash64(key, salt)); r.first != r.second; ++r.first)
                if (track_sub(snap->track(*r.first)) == cue && snap->path(*r.first, rec) && rec.path == w->second)
                    return *r.first;
        return kNone;
    };
    bool fresh = false, area = area_rel(dir + "/"), can = snap && (area || !data_dir.empty());
    for (size_t i = 0; i < doc.items.size(); i++)
        if (doc.items[i].entry && !doc.items[i].rel.empty() && doc.items[i].ref == kNone &&
            !not_read_has(unread, m3u_fold(doc.items[i].rel))) {
            std::string k = m3u_fold(doc.items[i].rel);
            auto f = first_.find(k);
            if (snap && f != first_.end()) {
                doc.items[i].ref = pick(f->second, doc.items[i].cue);
                continue;
            }
            std::string tail = m3u_tail(doc.items[i].text), tk = tail.empty() ? "" : k + '\n' + tail;
            auto g = tk.empty() ? first_.end() : first_.find(tk);
            if (snap && g != first_.end()) {
                doc.items[i].ref = pick(g->second, doc.items[i].cue);
                continue;
            }
            bool untried = !tried_.count(k) || (!tk.empty() && !tried_.count(tk));
            fresh = fresh || untried;
            if (owed) {
                owed->push_back(doc.items[i]);
                if (can && keys && untried)
                    doc.items[i].ref = held(k, tk, doc.items[i].cue);
                continue;
            }
            folded[k].push_back(i);
            names.insert(m3u_name_key(k));
            if (!tk.empty()) {
                auto& t = tailed[tk];
                t.first = tail;
                t.second.push_back(i);
            }
        }
    PathsReader r;
    uint32_t off;
    if (owed && !(can && fresh))
        owed->clear();
    int fd = can && fresh && !owed ? fcntl(snap->paths_fd(), F_DUPFD_CLOEXEC, 0) : -1;
    if (fd >= 0 && r.open(fd, stamp)) {
        fold_passes_++;
        was_.clear();
        std::vector<std::pair<uint32_t, uint32_t>> at(snap->tracks());
        for (uint32_t i = 0; i < snap->tracks(); i++)
            at[i] = {snap->track(i).path, i};
        std::sort(at.begin(), at.end());
        std::unordered_map<std::string, std::pair<uint32_t, std::string>> hit, lost, named;
        bool any_lost =
            std::any_of(folded.begin(), folded.end(), [](const auto& f) { return m3u_is_lost(f.first); });
        Tails tails;
        std::unordered_map<std::string, size_t> wants;
        for (const auto& t : tailed)
            wants[t.first] = tails.want(dir, t.second.first);
        bool folds = tails.ascii_only() && std::all_of(names.begin(), names.end(), ascii);
        while (r.next(rec, off)) {
            rec.path.insert(0, snap->prefix());
            auto f = folded.find(m3u_fold(rec.path));
            auto l = any_lost && m3u_can_lose(rec.path) ? folded.find(m3u_fold(m3u_lost(rec.path))) : folded.end();
            std::string name = folds ? m3u_fold(rec.path) : m3u_name_key(rec.path);
            const std::vector<size_t>* b = area_rel(rec.path) != area ? nullptr : tails.bucket(name);
            bool n = names.count(name) > 0 && (!area || area_rel(rec.path));
            if (f == folded.end() && l == folded.end() && !b && !n)
                continue;
            auto a = std::lower_bound(at.begin(), at.end(), std::make_pair(off, 0u));
            if (a == at.end() || a->first != off || snap->track(a->second).id != rec.id)
                continue;
            if (b)
                tails.offer(*b, rec.path, name, a->second);
            if (n) {
                auto h = named.emplace(name, std::make_pair(a->second, rec.path));
                if (!h.second && h.first->second.first != a->second)
                    h.first->second.first = kNone;
            }
            if (l != folded.end()) {
                auto h = lost.emplace(l->first, std::make_pair(a->second, rec.path));
                if (!h.second)
                    h.first->second.first = kNone;
            }
            if (f == folded.end())
                continue;
            auto h = hit.emplace(f->first, std::make_pair(a->second, rec.path));
            if (!h.second && h.first->second.first != a->second)
                h.first->second.first = kNone;
        }
        tails.hold(not_read, area);
        std::vector<std::string> unread_name = named.empty() ? std::vector<std::string>() : name_set(not_read);
        for (const auto& f : folded) {
            tried_.insert(f.first);
            auto h = hit.find(f.first);
            if (h == hit.end()) {
                std::string name = m3u_name_key(f.first);
                h = named.find(name);
                if (h == named.end() || not_read_has(unread_name, name))
                    continue;
            }
            if (h->second.first == kNone)
                continue;
            alias_[f.first] = h->second.second;
            first_[f.first] = h->second.first;
            for (size_t i : f.second)
                doc.items[i].ref = pick(h->second.first, doc.items[i].cue);
        }
        for (const auto& t : tailed) {
            tried_.insert(t.first);
            uint32_t best = tails.best(wants[t.first]);
            if (best == kNone || best == kHeld || first_.count(t.first.substr(0, t.first.find('\n'))))
                continue;
            first_[t.first] = best;
            if (snap->path(best, rec))
                tail_[t.first] = rec.path;
            for (size_t i : t.second.second)
                doc.items[i].ref = pick(best, doc.items[i].cue);
        }
        std::vector<std::string> unread_lost = lost.empty() ? std::vector<std::string>() : lost_set(not_read);
        for (const auto& l : lost) {
            const std::vector<size_t>& rows = folded.at(l.first);
            if (l.second.first == kNone || hit.count(l.first) || not_read_has(unread_lost, l.first) ||
                std::any_of(rows.begin(), rows.end(), [this](size_t i) { return doc.items[i].ref != kNone; }))
                continue;
            alias_[l.first] = l.second.second;
            first_[l.first] = l.second.first;
            for (size_t i : rows)
                doc.items[i].ref = pick(l.second.first, doc.items[i].cue);
        }
    }
    for (M3uItem& it : doc.items)
        if (expand && snap && it.entry && !it.cue && it.ref != kNone && track_sub(snap->track(it.ref)))
            while (it.ref + it.run < snap->tracks() && snap->track(it.ref + it.run).path == snap->track(it.ref).path)
                it.run++;
    index();
}

bool resolve_area(Playlist& pl, const Snapshot& s, const std::string& data_dir, const std::string& root,
                  const TreeFs* fs, const std::vector<std::string>& not_read)
{
    std::vector<uint8_t> raw;
    std::string path = root + "/" + pl.source;
    if ((fs ? fs_read(*fs, path, raw, kListReadMax) : read_or_tmp(path, raw, kListReadMax)) <= 0)
        return false;
    std::string text = m3u_text(raw, ends_with_ci(pl.source.c_str(), ".m3u8"));
    raw.assign(text.begin(), text.end());
    ListDoc d;
    d.dir = pl.source.find('/') == std::string::npos ? "" : dir_of(pl.source);
    d.expand = true;
    d.doc = m3u_parse(raw, d.dir, root);
    if (std::none_of(d.doc.items.begin(), d.doc.items.end(),
                     [](const M3uItem& it) { return it.entry && area_rel(it.rel); }))
        return true;
    d.resolve(&s, data_dir, not_read);
    pl.tracks = std::move(d.list.tracks);
    pl.skipped = d.list.skipped;
    log_event("funeos: playlist %s: %zu songs with internal storage, %u entries not in the library\n",
              pl.name.c_str(), pl.tracks.size(), pl.skipped);
    return true;
}

void ListDoc::index()
{
    list.tracks.clear();
    list.skipped = 0;
    for (const M3uItem& it : doc.items)
        if (it.entry) {
            for (uint32_t k = 0; it.ref != kNone && k < it.run; k++)
                list.tracks.push_back(it.ref + k);
            if (it.ref == kNone)
                list.skipped++;
        }
}

bool ListDoc::there(const PathRec& rec) const
{
    struct stat st;
    return stat(media_path(gap_->root(), gap_->area_root(), rec.path).c_str(), &st) == 0 &&
           (int64_t)st.st_size == rec.size && (int64_t)st.st_mtime == rec.mtime;
}

uint32_t ListDoc::since(const PathRec& rec) const
{
    uint32_t n = gap_ ? gap_->waiting(area_rel(rec.path)) : 0;
    return n && there(rec) ? n : 0;
}

size_t ListDoc::row_bytes(const PathRec& rec) const
{
    size_t n = m3u_relative(rec.path, dir).size();
    return gap_ ? std::max(n, m3u_relative(gap_->now(rec.path), dir).size()) : n;
}

std::string ListDoc::place(const PathRec& rec)
{
    std::string to = gap_ ? gap_->now(rec.path) : rec.path;
    if (fold_lower(to) == fold_lower(rec.path))
        return to;
    if (there(rec))
        return rec.path;
    struct stat st;
    if (stat(media_path(gap_->root(), gap_->area_root(), to).c_str(), &st) != 0 || (int64_t)st.st_size != rec.size)
        return rec.path;
    alias_[m3u_fold(to)] = rec.path;
    return to;
}

void ListDoc::take(M3u next)
{
    PathRec rec;
    for (size_t i = 0; gap_ && snap_ && i < doc.items.size() && i < next.items.size(); i++)
        if (const M3uItem& was = doc.items[i];
            was.ref != kNone && was.rel != next.items[i].rel && snap_->path(was.ref, rec) && !there(rec))
            alias_[m3u_fold(next.items[i].rel)] = rec.path;
    doc = std::move(next);
}

bool ListDoc::claim(const std::string& rel, int cue, uint32_t track)
{
    for (M3uItem& it : doc.items)
        if (it.entry && it.ref == kNone && it.cue == cue && it.rel == rel) {
            it.ref = track;
            return true;
        }
    return false;
}

int ListDoc::add(const Snapshot& s, const std::vector<uint32_t>& tracks, bool top, bool unique)
{
    std::unordered_set<uint32_t> have;
    if (unique)
        have.insert(list.tracks.begin(), list.tracks.end());
    int n = 0;
    bool any = false;
    PathRec rec;
    for (uint32_t t : tracks) {
        if (t >= s.tracks() || (unique && !have.insert(t).second) || !s.path(t, rec))
            continue;
        std::string rel = place(rec);
        int cue = track_sub(s.track(t));
        any = true;
        if (unique && claim(rel, cue, t))
            continue;
        M3uItem& it = doc.items[m3u_insert(doc, top ? (size_t)n : SIZE_MAX, rel, dir, cue)];
        it.ref = t;
        it.at = since(rec);
        n++;
    }
    if (any)
        index();
    return n;
}

long ListDoc::entry_of(size_t row, uint32_t track) const
{
    size_t k = 0;
    for (size_t i = 0; i < doc.items.size(); i++) {
        const M3uItem& it = doc.items[i];
        if (!it.entry || it.ref == kNone)
            continue;
        if (row < k + it.run) {
            if (it.ref + (row - k) == track)
                return (long)i;
            break;
        }
        k += it.run;
    }
    for (size_t i = 0; i < doc.items.size(); i++) {
        const M3uItem& it = doc.items[i];
        if (it.entry && it.ref != kNone && track >= it.ref && track - it.ref < it.run)
            return (long)i;
    }
    return -1;
}

std::vector<int> ListDoc::cues_of(long i) const
{
    const M3uItem& it = doc.items[(size_t)i];
    std::vector<int> cues;
    for (uint32_t k = 0; k < it.run; k++)
        cues.push_back(track_sub(snap_->track(it.ref + k)));
    return cues;
}

long ListDoc::unfold(long i, uint32_t track)
{
    const M3uItem& it = doc.items[(size_t)i];
    if (it.run <= 1 || !snap_)
        return i;
    uint32_t ref = it.ref, run = it.run;
    m3u_split(doc, (size_t)i, cues_of(i));
    for (uint32_t k = 0; k < run; k++)
        doc.items[(size_t)i + k].ref = ref + k;
    return i + (long)(track - ref);
}

long ListDoc::cut_at(size_t row, uint32_t track, bool below, size_t& from)
{
    long j = entry_of(row, track);
    if (j < 0 || track - doc.items[(size_t)j].ref == (below ? doc.items[(size_t)j].run - 1 : 0))
        return j;
    size_t n = doc.items.size();
    bool above = (size_t)j < from;
    j = unfold(j, track);
    if (above)
        from += doc.items.size() - n;
    return j;
}

size_t ListDoc::split_grow(long i) const
{
    const M3uItem& it = doc.items[(size_t)i];
    if (it.run <= 1 || !snap_)
        return 0;
    M3u s;
    s.eol = doc.eol;
    s.items.push_back(it);
    m3u_split(s, 0, cues_of(i));
    size_t n = m3u_size(s);
    return n > it.text.size() ? n - it.text.size() : 0;
}

template <class F> long ListDoc::capped(long i, long to, F edit)
{
    const std::string& last = doc.items.back().text;
    size_t end = to >= 0 && !last.empty() && last.back() != '\n' ? doc.eol.size() : 0;
    size_t grow = split_grow(i) + (to >= 0 && to != i ? split_grow(to) : 0);
    if (m3u_size(doc) + grow + end <= kListReadMax) {
        long r = edit(*this);
        index();
        return r;
    }
    ListDoc t = *this;
    long r = edit(t);
    if (r < 0)
        return r;
    if (m3u_size(t.doc) > kListReadMax)
        return kListFull;
    *this = std::move(t);
    index();
    return r;
}

size_t ListDoc::row_of(size_t i) const
{
    size_t row = 0;
    for (size_t k = 0; k < i; k++)
        if (doc.items[k].entry && doc.items[k].ref != kNone)
            row += doc.items[k].run;
    return row;
}

long ListDoc::remove_row(size_t row, uint32_t track)
{
    long i = entry_of(row, track);
    if (i < 0)
        return -1;
    return capped(i, -1, [&](ListDoc& d) {
        m3u_erase(d.doc, (size_t)d.unfold(i, track));
        return 0L;
    });
}

long ListDoc::move_row(size_t row, uint32_t track, int d)
{
    long i = entry_of(row, track);
    if (i < 0 || d == 0)
        return -1;
    size_t at = row_of((size_t)i) + (track - doc.items[(size_t)i].ref);
    if ((d > 0 && at + 1 >= list.tracks.size()) || (d < 0 && at == 0))
        return -1;
    size_t to = d > 0 ? at + 1 : at - 1;
    uint32_t next = list.tracks[to];
    long spot = entry_of(to, next);
    if (spot < 0)
        return -1;
    return capped(i, spot, [&](ListDoc& l) -> long {
        size_t from = (size_t)l.unfold(i, track);
        size_t j = (size_t)l.cut_at(to, next, d > 0, from);
        size_t step = l.doc.items[j].run;
        m3u_swap(l.doc, from, j);
        return (long)(d > 0 ? at + step : at - step);
    });
}

long ListDoc::move_to(size_t row, uint32_t track, size_t to)
{
    long i = entry_of(row, track);
    if (i < 0 || to >= list.tracks.size())
        return -1;
    size_t at = row_of((size_t)i) + (track - doc.items[(size_t)i].ref);
    if (to == at)
        return (long)at;
    uint32_t next = list.tracks[to];
    long spot = entry_of(to, next);
    if (spot < 0)
        return -1;
    return capped(i, spot, [&](ListDoc& l) -> long {
        M3u& m = l.doc;
        size_t from = (size_t)l.unfold(i, track);
        size_t j = (size_t)l.cut_at(to, next, to > at, from);
        for (size_t x : {from, j}) {
            std::string& t = m.items[x].text;
            if (!t.empty() && t.back() != '\n')
                t += m.eol;
        }
        size_t ms = m3u_unit(m, from), me = from + 1, n = me - ms;
        size_t moved;
        if (to > at) {
            std::rotate(m.items.begin() + (long)ms, m.items.begin() + (long)me, m.items.begin() + (long)j + 1);
            moved = j;
        } else {
            size_t ts = m3u_unit(m, j);
            std::rotate(m.items.begin() + (long)ts, m.items.begin() + (long)ms, m.items.begin() + (long)me);
            moved = ts + n - 1;
        }
        return (long)l.row_of(moved);
    });
}

}
