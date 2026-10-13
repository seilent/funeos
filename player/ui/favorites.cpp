#include "favorites.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "../lib/art.h"
#include "../lib/persist.h"
#include "../lib/util.h"

namespace fd {

void Favorites::attach(Persist* p, const std::string& root, const std::string& data_dir)
{
    persist_ = p;
    root_ = root;
    data_ = data_dir;
    dir_ = dir_of(kFavoritesFile);
    list_.name = "favorites";
    list_.source = kFavoritesFile;
}

void Favorites::reload() { waiting_++; }

void Favorites::reread(ArtService* art)
{
    art_ = art;
    reload();
    if (art && art->running()) {
        art->fetch(file());
        return;
    }
    std::vector<uint8_t> raw;
    loaded(read_or_tmp(file(), raw, 1u << 20), raw);
}

void Favorites::loaded(int status, const std::vector<uint8_t>& raw)
{
    if (waiting_ > 0)
        waiting_--;
    if (waiting_ > 0)
        return;
    if (status < 0) {
        fprintf(stderr, "funeos: favorites %s: %s\n", file().c_str(), strerror(-status));
        ready_ = false;
        failed_ = true;
        return;
    }
    failed_ = false;
    doc_ = status > 0 ? m3u_parse(raw, dir_, root_) : M3u{};
    ready_ = true;
    adopted_ = status == 2;
    if (persist_ && status == 2)
        save();
    if (persist_ && status > 0) {
        persist_->remove(file() + ".tmp", file());
        persist_->remove(file() + ".new", file());
    }
    resolve();
}

void Favorites::save()
{
    if (persist_)
        persist_->write(file(), m3u_bytes(doc_), adopted_ ? file() + ".new" : "");
}

void Favorites::set_library(std::shared_ptr<const Snapshot> s)
{
    snap_ = std::move(s);
    resolve();
}

void Favorites::resolve()
{
    std::unordered_map<uint64_t, std::vector<size_t>> want;
    auto alias = [this](const M3uItem& it) {
        auto a = alias_.find(m3u_fold(it.rel));
        return a == alias_.end() ? std::string() : a->second;
    };
    for (size_t i = 0; i < doc_.items.size(); i++) {
        M3uItem& it = doc_.items[i];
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
    for (uint32_t t = 0; snap_ && !want.empty() && t < snap_->tracks(); t++) {
        auto it = want.find(snap_->track(t).id);
        if (it == want.end())
            continue;
        bool read = false;
        for (size_t i : it->second)
            if (doc_.items[i].ref == kNone) {
                if (!read && !snap_->path(t, rec))
                    break;
                read = true;
                if (rec.path == doc_.items[i].rel || rec.path == alias(doc_.items[i]))
                    doc_.items[i].ref = t;
            }
    }
    std::unordered_map<std::string, std::vector<size_t>> folded;
    bool fresh = false;
    uint64_t stamp = snap_ ? snap_->head().paths_stamp : 0;
    if (stamp != fold_stamp_) {
        tried_.clear();
        fold_stamp_ = stamp;
    }
    for (size_t i = 0; i < doc_.items.size(); i++)
        if (doc_.items[i].entry && !doc_.items[i].rel.empty() && doc_.items[i].ref == kNone) {
            std::string k = m3u_fold(doc_.items[i].rel);
            fresh = fresh || !tried_.count(k);
            folded[k].push_back(i);
        }
    PathsReader r;
    uint32_t off;
    if (snap_ && fresh && !data_.empty() && r.open(data_ + "/" + kPathsFile, stamp)) {
        fold_passes_++;
        std::vector<std::pair<uint32_t, uint32_t>> at(snap_->tracks());
        for (uint32_t i = 0; i < snap_->tracks(); i++)
            at[i] = {snap_->track(i).path, i};
        std::sort(at.begin(), at.end());
        std::unordered_map<std::string, std::pair<uint32_t, std::string>> hit;
        while (r.next(rec, off)) {
            auto f = folded.find(m3u_fold(rec.path));
            if (f == folded.end())
                continue;
            auto a = std::lower_bound(at.begin(), at.end(), std::make_pair(off, 0u));
            if (a == at.end() || a->first != off || snap_->track(a->second).id != rec.id)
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
                    doc_.items[i].ref = h.second.first;
            }
    }
    index();
}

void Favorites::index()
{
    list_.tracks.clear();
    list_.skipped = 0;
    for (const M3uItem& it : doc_.items)
        if (it.entry) {
            if (it.ref != kNone)
                list_.tracks.push_back(it.ref);
            else
                list_.skipped++;
        }
    sorted_ = list_.tracks;
    std::sort(sorted_.begin(), sorted_.end());
    rev_++;
}

bool Favorites::has(uint32_t track) const { return std::binary_search(sorted_.begin(), sorted_.end(), track); }

bool Favorites::toggle(uint32_t track, bool& on)
{
    PathRec rec;
    if (!ready() || !snap_ || track >= snap_->tracks() || !snap_->path(track, rec))
        return false;
    on = !has(track);
    if (on) {
        doc_.items[m3u_insert(doc_, 0, rec.path, dir_)].ref = track;
    } else {
        doc_.items.erase(std::remove_if(doc_.items.begin(), doc_.items.end(),
                                        [track](const M3uItem& it) { return it.entry && it.ref == track; }),
                         doc_.items.end());
    }
    save();
    index();
    return true;
}

}
