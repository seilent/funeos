#include "folders.h"

#include <algorithm>
#include <cstring>
#include <strings.h>
#include <unordered_map>

#include "section.h"

namespace fd {

namespace {

struct Node {
    uint32_t name, parent;
    std::vector<uint32_t> kids;
    std::vector<std::pair<uint32_t, uint32_t>> files;
};

uint32_t put(std::vector<char>& pool, const char* s, size_t n)
{
    uint32_t at = (uint32_t)pool.size();
    pool.insert(pool.end(), s, s + n);
    pool.push_back(0);
    return at;
}

}

bool folder_less(const char* a, const char* b)
{
    int c = strcasecmp(a, b);
    return c ? c < 0 : strcmp(a, b) < 0;
}

bool folder_order(const char* a, const char* b)
{
    int c = strcmp(section_key(a, false).sort.c_str(), section_key(b, false).sort.c_str());
    return c ? c < 0 : folder_less(a, b);
}

std::shared_ptr<const Folders> Folders::build(const Snapshot& s, const std::string& paths_file)
{
    std::shared_ptr<Folders> f(new Folders);
    f->stamp_ = s.head().paths_stamp;
    std::vector<std::pair<uint32_t, uint32_t>> at;
    at.reserve(s.music_tracks());
    for (uint32_t i = 0; i < s.tracks(); i++)
        if (!s.track(i).kind || s.music_tracks() == s.tracks())
            at.push_back({s.track(i).path, i});
    std::sort(at.begin(), at.end());
    std::vector<Node> nodes(1);
    nodes[0].name = 0;
    nodes[0].parent = kNone;
    std::vector<char> pool(1, 0);
    std::unordered_map<std::string, uint32_t> ids;
    std::string last;
    uint32_t last_id = 0;
    PathsReader r;
    PathRec rec;
    uint32_t off;
    if (s.tracks() && r.open(paths_file, s.head().paths_stamp))
        while (r.next(rec, off)) {
            auto it = std::lower_bound(at.begin(), at.end(), std::make_pair(off, 0u));
            if (it == at.end() || it->first != off || s.track(it->second).id != rec.id)
                continue;
            if (!s.prefix().empty())
                rec.path.insert(0, s.prefix());
            size_t slash = rec.path.rfind('/');
            uint32_t d = 0;
            if (slash != std::string::npos) {
                if (slash == last.size() && rec.path.compare(0, slash, last) == 0) {
                    d = last_id;
                } else {
                    size_t a = 0;
                    while (a <= slash) {
                        size_t b = rec.path.find('/', a);
                        auto k = ids.find(rec.path.substr(0, b));
                        if (k == ids.end()) {
                            uint32_t n = (uint32_t)nodes.size();
                            nodes.push_back({put(pool, rec.path.data() + a, b - a), d, {}, {}});
                            nodes[d].kids.push_back(n);
                            ids.emplace(rec.path.substr(0, b), n);
                            d = n;
                        } else {
                            d = k->second;
                        }
                        a = b + 1;
                    }
                    last.assign(rec.path, 0, slash);
                    last_id = d;
                }
            }
            size_t a = slash == std::string::npos ? 0 : slash + 1;
            uint32_t name = put(pool, rec.path.data() + a, rec.path.size() - a);
            for (; it != at.end() && it->first == off; ++it)
                nodes[d].files.push_back({name, it->second});
        }
    std::vector<char> keys;
    std::vector<uint32_t> key_at(nodes.size());
    std::vector<uint8_t> sec(nodes.size());
    for (size_t i = 1; i < nodes.size(); i++) {
        SectionKey k = section_key(pool.data() + nodes[i].name, false);
        key_at[i] = (uint32_t)keys.size();
        keys.insert(keys.end(), k.sort.begin(), k.sort.end());
        keys.push_back(0);
        sec[i] = (uint8_t)k.letter;
    }
    for (Node& n : nodes) {
        std::sort(n.kids.begin(), n.kids.end(), [&](uint32_t x, uint32_t y) {
            int c = strcmp(keys.data() + key_at[x], keys.data() + key_at[y]);
            return c ? c < 0 : folder_less(pool.data() + nodes[x].name, pool.data() + nodes[y].name);
        });
        std::sort(n.files.begin(), n.files.end(), [&](const auto& x, const auto& y) {
            const char *p = pool.data() + x.first, *q = pool.data() + y.first;
            return folder_less(p, q) || (!folder_less(q, p) && x.second < y.second);
        });
    }
    std::vector<uint32_t> order{0}, idx(nodes.size());
    for (size_t i = 0; i < order.size(); i++)
        for (uint32_t k : nodes[order[i]].kids)
            order.push_back(k);
    for (uint32_t i = 0; i < order.size(); i++)
        idx[order[i]] = i;
    f->dirs_.resize(order.size());
    f->names_.assign(1, 0);
    for (uint32_t i = 0; i < order.size(); i++) {
        const Node& n = nodes[order[i]];
        FolderDir& d = f->dirs_[i];
        d.name = i ? put(f->names_, pool.data() + n.name, strlen(pool.data() + n.name)) : 0;
        d.parent = i ? idx[n.parent] : kNone;
        d.children = (uint32_t)n.kids.size();
        d.child = n.kids.empty() ? 0 : idx[n.kids[0]];
        d.own = d.total = (uint32_t)n.files.size();
        d.first = 0;
        d.section = sec[order[i]];
    }
    for (size_t i = order.size(); i-- > 1;)
        f->dirs_[f->dirs_[i].parent].total += f->dirs_[i].total;
    f->tracks_.resize(f->dirs_[0].total);
    for (uint32_t i = 0; i < order.size(); i++) {
        FolderDir& d = f->dirs_[i];
        uint32_t run = d.first;
        for (uint32_t k = 0; k < d.children; k++) {
            f->dirs_[d.child + k].first = run;
            run += f->dirs_[d.child + k].total;
        }
        const Node& n = nodes[order[i]];
        for (uint32_t k = 0; k < n.files.size(); k++)
            f->tracks_[run + k] = n.files[k].second;
    }
    return f;
}

std::vector<uint32_t> Folders::tracks(uint32_t d) const
{
    if (d >= dirs_.size())
        return {};
    const FolderDir& x = dirs_[d];
    return std::vector<uint32_t>(tracks_.begin() + x.first, tracks_.begin() + x.first + x.total);
}

std::string Folders::path(uint32_t d) const
{
    std::string p;
    for (uint32_t x = d; x && x < dirs_.size(); x = dirs_[x].parent)
        p = p.empty() ? std::string(name(x)) : std::string(name(x)) + "/" + p;
    return p;
}

uint32_t Folders::find(const std::string& dir) const
{
    uint32_t d = 0;
    size_t a = 0;
    while (!dir.empty() && a <= dir.size()) {
        size_t b = std::min(dir.find('/', a), dir.size());
        std::string part = dir.substr(a, b - a);
        const FolderDir& x = dirs_[d];
        uint32_t lo = x.child, hi = x.child + x.children;
        while (lo < hi) {
            uint32_t m = lo + (hi - lo) / 2;
            if (folder_order(name(m), part.c_str()))
                lo = m + 1;
            else
                hi = m;
        }
        if (lo == x.child + x.children || part != name(lo))
            return kNone;
        d = lo;
        a = b + 1;
    }
    return d;
}

uint32_t Folders::next(uint32_t d) const
{
    for (uint32_t x = d; x && x < dirs_.size(); x = dirs_[x].parent) {
        const FolderDir& p = dirs_[dirs_[x].parent];
        if (x + 1 < p.child + p.children) {
            uint32_t y = x + 1;
            while (dirs_[y].children)
                y = dirs_[y].child;
            return y;
        }
        if (p.own)
            return dirs_[x].parent;
    }
    return kNone;
}

size_t Folders::bytes() const
{
    return dirs_.capacity() * sizeof(FolderDir) + names_.capacity() + tracks_.capacity() * sizeof(uint32_t);
}

}
