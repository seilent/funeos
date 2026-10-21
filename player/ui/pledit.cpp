#include "pledit.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <sys/stat.h>

#include "../lib/persist.h"
#include "../lib/util.h"

namespace fd {

namespace {

bool taken(const std::string& path)
{
    struct stat st;
    return stat(path.c_str(), &st) == 0 || errno != ENOENT;
}

}

void PlaylistEdits::attach(Persist* p, const std::string& root, const std::string& data_dir)
{
    persist_ = p;
    root_ = root;
    data_ = data_dir;
}

void PlaylistEdits::attach_card(const std::string& dir)
{
    data_ = dir;
    edits_.clear();
    rev_++;
}

void PlaylistEdits::set_library(std::shared_ptr<const Snapshot> s)
{
    snap_ = std::move(s);
    for (auto& e : edits_)
        if (!e.second.gone)
            e.second.d.resolve(snap_.get(), data_);
    if (!edits_.empty())
        rev_++;
}

void PlaylistEdits::reread()
{
    if (edits_.empty())
        return;
    for (auto it = edits_.begin(); it != edits_.end();)
        it = fill(it->second) ? std::next(it) : edits_.erase(it);
    rev_++;
}

std::shared_ptr<const PlaylistSet> PlaylistEdits::merge(const std::shared_ptr<const PlaylistSet>& scanned) const
{
    if (edits_.empty())
        return scanned;
    auto out = std::make_shared<PlaylistSet>();
    out->stamp = scanned ? scanned->stamp : snap_ ? snap_->head().paths_stamp : 0;
    if (scanned)
        for (const Playlist& p : scanned->lists)
            if (edits_.find(m3u_fold(p.source)) == edits_.end())
                out->lists.push_back(p);
    for (const auto& e : edits_)
        if (!e.second.gone)
            out->lists.push_back(e.second.d.list);
    std::sort(out->lists.begin(), out->lists.end(), [](const Playlist& x, const Playlist& y) {
        std::string a = m3u_fold(x.name), b = m3u_fold(y.name);
        return a != b ? a < b : x.source < y.source;
    });
    return out;
}

void PlaylistEdits::init(Edit& e, const std::string& source) const
{
    e.d.dir = source.find('/') == std::string::npos ? "" : dir_of(source);
    e.d.expand = true;
    e.d.list.source = source;
    std::string base = base_of(source);
    e.d.list.name = base.substr(0, base.rfind('.'));
}

bool PlaylistEdits::fill(Edit& e)
{
    const std::string& source = e.d.list.source;
    std::vector<uint8_t> raw;
    int status = read_or_tmp(root_ + "/" + source, raw, 1u << 20);
    if (status < 0) {
        fprintf(stderr, "funeos: playlist %s: %s\n", source.c_str(), strerror(-status));
        return false;
    }
    e.gone = status == 0;
    e.adopted = status == 2;
    e.d.doc = status > 0 ? m3u_parse(raw, e.d.dir, root_) : M3u{};
    e.d.resolve(snap_.get(), data_);
    return true;
}

PlaylistEdits::Edit* PlaylistEdits::load(const std::string& source)
{
    auto it = edits_.find(m3u_fold(source));
    if (it != edits_.end())
        return it->second.gone ? nullptr : &it->second;
    if (!writable_list(source))
        return nullptr;
    Edit e;
    init(e, source);
    if (!fill(e))
        return nullptr;
    if (e.gone) {
        fprintf(stderr, "funeos: playlist %s: missing\n", source.c_str());
        return nullptr;
    }
    return &(edits_[m3u_fold(source)] = std::move(e));
}

void PlaylistEdits::save(Edit& e)
{
    rev_++;
    if (!persist_)
        return;
    std::string file = root_ + "/" + e.d.list.source;
    persist_->write(file, m3u_bytes(e.d.doc), e.adopted ? file + ".new" : "");
    if (e.adopted) {
        persist_->remove(file + ".tmp", file);
        persist_->remove(file + ".new", file);
        e.adopted = false;
    }
}

int PlaylistEdits::add(const std::string& source, const std::vector<uint32_t>& tracks)
{
    Edit* e = snap_ ? load(source) : nullptr;
    if (!e)
        return -1;
    int n = e->d.add(*snap_, tracks, false, false);
    if (n)
        save(*e);
    return n;
}

int PlaylistEdits::create(const PlaylistSet* shown, const std::vector<uint32_t>& tracks, std::string& name)
{
    if (!snap_)
        return -1;
    std::string dir = dir_of(kFavoritesFile);
    for (int n = 1; n < 10000; n++) {
        std::string nm = "playlist " + std::to_string(n), source = dir + "/" + nm + ".m3u8";
        auto it = edits_.find(m3u_fold(source));
        bool used = it != edits_.end() && !it->second.gone;
        if (shown)
            for (const Playlist& p : shown->lists)
                used = used || m3u_fold(p.source) == m3u_fold(source) || m3u_fold(p.name) == m3u_fold(nm);
        if (used || taken(root_ + "/" + source) || taken(root_ + "/" + source + ".tmp"))
            continue;
        Edit e;
        e.d.dir = dir;
        e.d.list.name = nm;
        e.d.list.source = source;
        int added = e.d.add(*snap_, tracks, false, false);
        if (added <= 0)
            return -1;
        name = nm;
        save(edits_[m3u_fold(source)] = std::move(e));
        return added;
    }
    return -1;
}

bool PlaylistEdits::remove_row(const std::string& source, size_t row, uint32_t track)
{
    Edit* e = load(source);
    if (!e || !e->d.remove_row(row, track))
        return false;
    save(*e);
    return true;
}

long PlaylistEdits::move_row(const std::string& source, size_t row, uint32_t track, int d)
{
    Edit* e = load(source);
    long to = e ? e->d.move_row(row, track, d) : -1;
    if (to < 0)
        return -1;
    save(*e);
    return to;
}

bool PlaylistEdits::drop(const std::string& source)
{
    if (!writable_list(source))
        return false;
    Edit& e = edits_[m3u_fold(source)];
    if (e.d.list.source.empty())
        init(e, source);
    e.gone = true;
    e.d.doc = M3u{};
    e.d.index();
    rev_++;
    if (persist_) {
        std::string file = root_ + "/" + e.d.list.source;
        persist_->remove(file, dir_of(file));
        persist_->remove(file + ".tmp", dir_of(file));
    }
    return true;
}

}
