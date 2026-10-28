#include "tiles.h"

#include "../lib/util.h"

namespace fd {

namespace {

constexpr size_t kTrackSources = 64;

constexpr uint32_t track_sizes()
{
    uint32_t w = 0;
    for (int i = 0; i < kThumbCount; i++)
        if (kThumbSizes[i] == px(tok::npArt) || kThumbSizes[i] == px(tok::saverArt) || kThumbSizes[i] == px(tok::qpTile))
            w |= 1u << i;
    return w;
}

}

uint64_t TileCache::key(const ArtSource& s, int px) const
{
    uint64_t v[4] = {s.id, (uint64_t)s.mtime, (uint64_t)s.size, (uint64_t)px};
    return hash64(std::string_view((const char*)v, sizeof v));
}

void TileCache::set_library(std::shared_ptr<const Snapshot> s)
{
    snap_ = std::move(s);
    for (auto it = map_.begin(); it != map_.end();) {
        if (it->second.ok) {
            ++it;
            continue;
        }
        bytes_ -= it->second.img.mem.size() * sizeof(Pix) + 64;
        lru_.erase(it->second.lru);
        it = map_.erase(it);
    }
    sources_.clear();
    tracks_.clear();
    pending_.clear();
    first_key_ = 0;
    if (svc_)
        svc_->clear_requests();
}

void TileCache::reload()
{
    map_.clear();
    lru_.clear();
    bytes_ = 0;
    sources_.clear();
    tracks_.clear();
    pending_.clear();
    first_key_ = 0;
    if (svc_)
        svc_->clear_requests();
}

bool TileCache::source(uint32_t album, ArtSource& out)
{
    auto it = sources_.find(album);
    if (it != sources_.end()) {
        out = it->second;
        return out.kind != ArtKind::None;
    }
    ArtSource s;
    if (snap_ && album < snap_->albums()) {
        const LibAlbum& a = snap_->album(album);
        PathRec pr;
        if (a.art_track != kNone && a.art_kind && snap_->path(a.art_track, pr)) {
            std::string rel = pr.path;
            if (a.art_name != kNone) {
                size_t k = rel.rfind('/');
                rel = (k == std::string::npos ? "" : rel.substr(0, k + 1)) + snap_->str(a.art_name);
            }
            s.path = root_ + "/" + rel;
            s.off = a.art_off;
            s.len = a.art_len;
            s.kind = (ArtKind)a.art_kind;
            s.mtime = a.art_mtime;
            s.size = a.art_size;
            s.id = art_id(rel, a.art_off);
        }
    }
    sources_[album] = s;
    out = s;
    return s.kind != ArtKind::None;
}

const Image* TileCache::get(uint32_t album, int px)
{
    ArtSource s;
    if (!source(album, s))
        return nullptr;
    return fetch(s, px);
}

const Image* TileCache::track(uint32_t track, int px)
{
    if (!snap_ || track >= snap_->tracks())
        return nullptr;
    const LibTrack& t = snap_->track(track);
    if (!t.art_kind)
        return get(t.album, px);
    auto it = tracks_.find(track);
    if (it == tracks_.end()) {
        if (tracks_.size() >= kTrackSources)
            tracks_.clear();
        TrackArt a;
        PathRec pr;
        if (snap_->path(track, pr)) {
            a.src.path = root_ + "/" + pr.path;
            a.src.off = t.art_off;
            a.src.len = t.art_len;
            a.src.kind = (ArtKind)t.art_kind;
            a.src.mtime = pr.mtime;
            a.src.size = pr.size;
            a.src.id = art_id(pr.path, t.art_off);
            a.src.want = track_sizes();
            ArtSource s;
            if (source(t.album, s) && snap_->album(t.album).art_name == kNone) {
                if (s.id == a.src.id && s.mtime == a.src.mtime && s.size == a.src.size)
                    a.src = s;
                else if (s.kind == a.src.kind && s.len == a.src.len)
                    a.alt = s;
            }
        }
        it = tracks_.emplace(track, a).first;
    }
    const TrackArt& a = it->second;
    bool failed = false;
    const Image* img = a.src.kind != ArtKind::None ? fetch(a.src, px, &a.alt, &failed) : nullptr;
    if (img || a.src.kind == ArtKind::None || failed)
        return img ? img : get(t.album, px);
    ArtSource s;
    if (!source(t.album, s))
        return nullptr;
    auto e = map_.find(key(s, px));
    return e != map_.end() && e->second.ok ? &e->second.img : nullptr;
}

bool TileCache::first(uint32_t track, int px)
{
    uint64_t prev = first_key_;
    first_key_ = 0;
    asking_ = true;
    this->track(track, px);
    asking_ = false;
    auto it = prev && prev != first_key_ ? pending_.find(prev) : pending_.end();
    if (it != pending_.end()) {
        if (svc_)
            svc_->drop(it->second.id, first_px_);
        pending_.erase(it);
    }
    first_px_ = px;
    return first_key_ != 0;
}

const Image* TileCache::fetch(const ArtSource& s, int px, const ArtSource* alt, bool* failed)
{
    uint64_t k = key(s, px);
    auto it = map_.find(k);
    if (it != map_.end()) {
        lru_.splice(lru_.begin(), lru_, it->second.lru);
        if (failed)
            *failed = !it->second.ok;
        return it->second.ok ? &it->second.img : nullptr;
    }
    if (!svc_)
        return nullptr;
    if (!pending_.count(k)) {
        pending_[k] = s;
        svc_->request(s, px, alt, asking_);
    } else if (asking_) {
        svc_->promote(s.id, px);
    }
    if (asking_)
        first_key_ = k;
    return nullptr;
}

bool TileCache::pump()
{
    if (!svc_)
        return false;
    bool any = false;
    ArtResult r;
    while (svc_->take(r)) {
        uint64_t k = 0;
        bool found = false;
        for (auto it = pending_.begin(); it != pending_.end(); ++it)
            if (it->second.id == r.id && key(it->second, r.px) == it->first) {
                k = it->first;
                pending_.erase(it);
                found = true;
                break;
            }
        if (!found)
            continue;
        if (k == first_key_) {
            first_key_ = 0;
            first_done_ = true;
        }
        size_t cost = r.img.mem.size() * sizeof(Pix) + 64;
        while (bytes_ + cost > board::kTileCapBytes && !lru_.empty()) {
            auto old = map_.find(lru_.back());
            bytes_ -= old->second.img.mem.size() * sizeof(Pix) + 64;
            map_.erase(old);
            lru_.pop_back();
        }
        auto prev = map_.find(k);
        if (prev != map_.end()) {
            bytes_ -= prev->second.img.mem.size() * sizeof(Pix) + 64;
            lru_.erase(prev->second.lru);
            map_.erase(prev);
        }
        lru_.push_front(k);
        Entry e;
        e.ok = r.ok;
        e.img = std::move(r.img);
        e.lru = lru_.begin();
        map_.emplace(k, std::move(e));
        bytes_ += cost;
        any = true;
    }
    return any;
}

}
