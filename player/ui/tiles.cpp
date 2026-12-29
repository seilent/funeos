#include "tiles.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <unordered_set>

#include "../core/clock.h"
#include "../core/log.h"
#include "../lib/library.h"
#include "../lib/util.h"
#include "qppan.h"

namespace fd {

namespace {

constexpr size_t kTrackSources = 96, kRefSweep = 64;
constexpr int kThumbMin = *std::min_element(std::begin(kThumbSizes), std::end(kThumbSizes));
static_assert(!board::kMem.ledger || thumb_pixels(kThumbMin) * sizeof(Pix) >= kOwnMapBytes,
              "every thumbnail image is page backed on ledger boards");
static_assert(!board::kArtPreload || board::kMem.tiles > kPreloadReserve, "a preload board has a preload share");
constexpr size_t kPreloadShare = board::kMem.tiles - kPreloadReserve;
constexpr size_t kMapCountDefault = 65530;
constexpr long kFitGapKb = 2048;
static_assert(!board::kTilesFreeKb || board::kTilesFreeKb >= board::kAheadFloorKb + (long)(kArtArena >> 10) + 21,
              "the covers leave free what the largest grid cover decode asks for");
constexpr size_t kTileMaps = std::min<size_t>(board::kMem.tiles / 4096, 16384);
static_assert(kTileMaps * 3 <= kMapCountDefault, "the tile cache's own maps stay under a third of the map count");
constexpr size_t kGridCost = thumb_cost(std_px(kGridTile));
constexpr size_t kRowCost = thumb_cost(std_px(tok::rowThumb));
constexpr size_t kSlotBytes = (size_t)kSaverSlot * kSaverSlot * sizeof(Pix);
constexpr size_t kSlotPages = board::kMem.ledger && kSlotBytes >= kOwnMapBytes ? page_round(kSlotBytes) : kSlotBytes;
constexpr size_t kSlotCost = kSlotPages == kSlotBytes ? kSlotBytes + 64 : kSlotPages;

constexpr size_t preload_share(size_t room)
{
    if constexpr (mem::kChargeCopies)
        return room > kPreloadReserve ? room - kPreloadReserve : 0;
    else
        return kPreloadShare;
}

inline void publish(const TileCache* t, size_t bytes) { mem::set(t, mem::Class::Tiles, board::kMem.tiles, bytes); }

uint64_t svc_art_id(const std::string& id, const std::string& ref) { return hash64("svc\n" + id + "\n" + ref); }

inline void drawn(int got)
{
    if (got > 0) {
        mem::count(mem::Count::TileHits);
    } else if (got == 0) {
        mem::count(mem::Count::TileMisses);
        mem::pending();
    }
}

constexpr uint32_t track_sizes()
{
    uint32_t w = 0;
    for (int i = 0; i < kThumbCount; i++)
        if (i >= kThumbBase || kThumbSizes[i] == std_px(kNpArt) || kThumbSizes[i] == std_px(tok::saverArt) ||
            kThumbSizes[i] == std_px(kQpTile) || kThumbSizes[i] == nearest_thumb(kPlayingPx))
            w |= 1u << i;
    return w;
}

constexpr uint32_t photo_sizes()
{
    uint32_t w = 0;
    for (int i = 0; i < kThumbCount; i++)
        if (kThumbSizes[i] == std_px(kGridTile) || kThumbSizes[i] == std_px(tok::tileL))
            w |= 1u << i;
    return w;
}
constexpr uint32_t kPhotoSizes = photo_sizes();

std::vector<CoverNote>::iterator cover_at(std::vector<CoverNote>& v, uint64_t key, bool area)
{
    return std::lower_bound(v.begin(), v.end(), std::make_pair(key, area), [](const CoverNote& n, auto k) {
        return n.key < k.first || (n.key == k.first && n.area < k.second);
    });
}

bool cover_is(std::vector<CoverNote>::iterator c, const std::vector<CoverNote>& v, uint64_t key, bool area)
{
    return c != v.end() && c->key == key && c->area == area;
}

long long pct(std::vector<int64_t> v, int q)
{
    if (v.empty())
        return 0;
    std::sort(v.begin(), v.end());
    size_t i = (v.size() * (size_t)q + 99) / 100;
    return (long long)v[i ? i - 1 : 0];
}

}

TileCache::TileCache()
{
    asks_.reserve(kPendingSlots);
    reqs_.reserve(kPendingSlots);
}

TileCache::Pending& TileCache::Pendings::add(uint64_t k, const ArtSource& src, const ArtSource* alt, bool ahead, int px,
                                             const void* pane)
{
    if (n == slots.size()) {
        keys.emplace_back();
        slots.emplace_back();
    }
    keys[n] = k;
    Pending& p = slots[n++];
    p.src = src;
    if (alt)
        p.alt = *alt;
    else
        p.alt = ArtSource();
    p.ahead = ahead;
    p.dark = false;
    p.px = px;
    p.pane = pane;
    p.drawn = 0;
    p.in = true;
    return p;
}

uint64_t TileCache::key(const ArtSource& s, int px) const
{
    uint64_t v[4] = {s.id, (uint64_t)s.mtime, (uint64_t)s.size, (uint64_t)px};
    return hash64(std::string_view((const char*)v, sizeof v));
}

void TileCache::set_library(std::shared_ptr<const Snapshot> s)
{
    slot_reset();
    snap_ = std::move(s);
    for (auto it = map_.begin(); it != map_.end();) {
        if (it->second.ok) {
            ++it;
            continue;
        }
        bytes_ -= tile_cost(it->second.img);
        maps_ -= tile_maps(it->second.img);
        lru_.erase(it->second.lru);
        it = map_.erase(it);
    }
    if constexpr (board::kMem.ledger)
        publish(this, bytes_);
    sources_.clear();
    cover_albums_.clear();
    tracks_.clear();
    pending_.clear();
    asks_.clear();
    dropped_++;
    set_.clear();
    set_albums_.clear();
    rev_++;
    gen_++;
    first_key_ = 0;
    if constexpr (board::kArtPreload) {
        pre_i_ = 0;
        pre_from_ = pre_stop_ = kNone;
        pre_gap_ = -1;
        pre_on_ = pre_said_ = false;
    }
    if (svc_)
        svc_->clear_requests();
}

void TileCache::reload()
{
    slot_reset();
    kept_tile_ = nullptr;
    map_.clear();
    lru_.clear();
    bytes_ = maps_ = 0;
    if constexpr (board::kMem.ledger)
        publish(this, bytes_);
    sources_.clear();
    cover_albums_.clear();
    tracks_.clear();
    pending_.clear();
    asks_.clear();
    dropped_++;
    set_.clear();
    pins_.clear();
    pin_albums_.clear();
    set_albums_.clear();
    rev_++;
    gen_++;
    first_key_ = 0;
    if constexpr (board::kArtPreload) {
        pre_i_ = 0;
        pre_from_ = pre_stop_ = kNone;
        pre_gap_ = -1;
        pre_on_ = pre_said_ = false;
    }
    if (svc_)
        svc_->clear_requests();
}

uint64_t TileCache::art_key(uint32_t album)
{
    uint64_t key = 0;
    if (const ArtSource* s = source(album))
        for (uint64_t v : {s->id, (uint64_t)s->mtime, (uint64_t)s->size})
            key = (key ^ v) * 0x100000001b3ull;
    return key;
}

void TileCache::set_shelf(std::shared_ptr<const ShelfList> s)
{
    shelf_ = std::move(s);
    for (auto it = sources_.begin(); it != sources_.end();)
        it = shelf_album(it->first) ? sources_.erase(it) : std::next(it);
    asks_.erase(std::remove_if(asks_.begin(), asks_.end(), [](const auto& a) { return shelf_album(a.album); }),
                asks_.end());
    for (auto it = kept_out_.begin(); it != kept_out_.end();) {
        auto e = map_.find(*it);
        if (e != map_.end() && !e->second.ok)
            drop(e);
        it = kept_out_.erase(it);
    }
    rev_++;
}

bool TileCache::stored_source(uint64_t key, uint32_t album, ArtSource& out)
{
    bool area = *board::kUserArea && album_area(*snap_, album);
    auto c = cover_at(covers_, key, area);
    if (!cover_is(c, covers_, key, area))
        return false;
    if (card_dir_.empty() && !area)
        card_dir_ = svc_->card_dir();
    out.path = cover_store_path(area ? svc_->area_dir() : card_dir_, key);
    out.len = c->size;
    out.kind = ArtKind::Jpeg;
    out.mtime = c->mtime;
    out.size = c->size;
    out.id = store_art_id(out.path, out.mtime, out.size);
    return true;
}

const ArtSource* TileCache::source(uint32_t album)
{
    auto it = sources_.find(album);
    if (it != sources_.end())
        return it->second.kind != ArtKind::None ? &it->second : nullptr;
    ArtSource s;
    if (const ShelfBook* b = shelf_ ? shelf_->of(album) : nullptr; b && b->art) {
        s.id = b->art;
        s.path = b->path;
        s.kind = ArtKind::Jpeg;
        s.mtime = b->mtime;
        s.size = b->size;
        s.kept = true;
    } else if (snap_ && album < snap_->albums()) {
        const LibAlbum& a = snap_->album(album);
        PathRec pr;
        if (a.art_track != kNone && a.art_kind && snap_->path(a.art_track, pr)) {
            std::string rel = pr.path;
            if (a.art_name != kNone) {
                size_t k = rel.rfind('/');
                rel = (k == std::string::npos ? "" : rel.substr(0, k + 1)) + snap_->str(a.art_name);
            }
            s.path = media_path(root_, board::kUserArea, rel);
            s.off = a.art_off;
            s.len = a.art_len;
            s.kind = (ArtKind)a.art_kind;
            s.mtime = a.art_mtime;
            s.size = a.art_size;
            s.id = art_id(rel, a.art_off);
        } else if (!a.art_kind && svc_ && !covers_.empty()) {
            uint64_t k = album_key(*snap_, album);
            cover_albums_.emplace(k, album);
            stored_source(k, album, s);
        }
    }
    it = sources_.emplace(album, std::move(s)).first;
    return it->second.kind != ArtKind::None ? &it->second : nullptr;
}

bool TileCache::stored_art(const Snapshot* s, uint32_t album, uint64_t& id)
{
    ArtSource a;
    if (!s || s != snap_.get() || !svc_ || covers_.empty() || album >= s->albums() || s->album(album).art_kind ||
        !stored_source(album_key(*s, album), album, a))
        return false;
    id = a.id;
    return true;
}

const Image* TileCache::get(uint32_t album, int px, CoverTile* cover)
{
    if (cover)
        *cover = CoverTile::None;
    const ArtSource* s = source(album);
    if (!s)
        return nullptr;
    bool failed = false;
    const Image* img = fetch(*s, px, nullptr, &failed);
    if (cover)
        *cover = img ? CoverTile::Ready : failed ? CoverTile::None : CoverTile::Wait;
    return img;
}

const Image* TileCache::peek(uint32_t album, int px)
{
    const ArtSource* s = source(album);
    if (!s)
        return nullptr;
    auto it = map_.find(key(*s, px));
    return it != map_.end() && it->second.ok && !late(it->second) ? &it->second.img : nullptr;
}

uint32_t TileCache::entry_gen(uint32_t album, int px)
{
    const ArtSource* s = source(album);
    if (!s)
        return 0;
    auto it = map_.find(key(*s, px));
    return it != map_.end() && it->second.ok ? it->second.gen : 0;
}

const Image* TileCache::get_list(uint32_t album, int px, const void* pane, int64_t now, int rank, CoverTile* cover,
                                 Rect at)
{
#ifndef FD_ALSA
    if (list_ranks_)
        list_ranks_->push_back({album, rank});
#endif
    if (mute_) {
        CoverTile t = album_cover(album, px);
        if (cover)
            *cover = t;
        waits_ += t == CoverTile::Wait;
        if (t == CoverTile::Wait && wait_sink_)
            wait_sink_->push_back({0, album, px, false, at});
        return peek(album, px);
    }
    if (cover)
        *cover = CoverTile::None;
    const ArtSource* s = source(album);
    if (!s)
        return nullptr;
    uint64_t k = key(*s, px);
    auto it = map_.find(k);
    if (it != map_.end() && late(it->second)) {
        if (cover)
            *cover = CoverTile::Wait;
        return nullptr;
    }
    if (it == map_.end()) {
        asks_.push_back({k, album, (uint32_t)asks_.size(), px, rank});
    } else {
        lru_.splice(lru_.begin(), lru_, it->second.lru);
        it->second.seen = frame_;
        it->second.ahead = false;
        if constexpr (board::kArtPreload)
            it->second.preloaded = false;
    }
    if (log_info_on())
        note(pane, k, now);
    if constexpr (board::kMem.ledger)
        drawn(it == map_.end() ? 0 : it->second.ok ? 1 : -1);
    if (cover)
        *cover = it == map_.end() ? CoverTile::Wait : it->second.ok ? CoverTile::Ready : CoverTile::None;
    return it != map_.end() && it->second.ok ? &it->second.img : nullptr;
}

const TileCache::Entry* TileCache::svc_entry(const std::string& id, const std::string& ref, int px, SvcArtState& st,
                                             uint64_t* tile)
{
    SvcArtFile f;
    st = !svc_art_ || ref.empty() ? SvcArtState::Missed : svc_art_->peek(id, ref, f);
    if (st != SvcArtState::Ready)
        return nullptr;
    ArtSource s;
    s.id = svc_art_id(id, ref);
    s.mtime = f.mtime;
    s.size = f.size;
    uint64_t k = key(s, px);
    if (tile)
        *tile = k;
    auto it = map_.find(k);
    if (showing_ && it != map_.end())
        see(it->second);
    return it == map_.end() || late(it->second) ? nullptr : &it->second;
}

CoverTile TileCache::service_cover(const std::string& id, const std::string& ref, int px, uint32_t* gen)
{
    SvcArtState st = SvcArtState::Missed;
    const Entry* e = svc_entry(id, ref, px, st);
    if (gen)
        *gen = e ? e->gen : 0;
    if (st != SvcArtState::Ready)
        return st == SvcArtState::Missed ? CoverTile::None : CoverTile::Wait;
    return !e ? CoverTile::Wait : e->ok ? CoverTile::Ready : CoverTile::None;
}

const Image* TileCache::service_held(const std::string& id, const std::string& ref, int px, uint32_t& gen)
{
    SvcArtState st = SvcArtState::Missed;
    const Entry* e = svc_entry(id, ref, px, st);
    gen = e && e->ok ? e->gen : 0;
    return gen ? &e->img : nullptr;
}

CoverTile TileCache::album_cover(uint32_t album, int px, uint32_t* gen)
{
    const ArtSource* s = source(album);
    if (!s)
        return CoverTile::None;
    auto it = map_.find(key(*s, px));
    if (showing_ && it != map_.end())
        see(it->second);
    if (it != map_.end() && late(it->second))
        it = map_.end();
    if (gen)
        *gen = it == map_.end() ? 0 : it->second.gen;
    return it == map_.end() ? CoverTile::Wait : it->second.ok ? CoverTile::Ready : CoverTile::None;
}

void TileCache::ask(uint32_t album, int px, int rank)
{
    if (mute_)
        return;
    const ArtSource* s = source(album);
    if (!s)
        return;
    uint64_t k = key(*s, px);
    auto it = map_.find(k);
    if (it == map_.end()) {
        asks_.push_back({k, album, (uint32_t)asks_.size(), px, rank});
        return;
    }
    lru_.splice(lru_.begin(), lru_, it->second.lru);
    it->second.seen = frame_;
    it->second.ahead = false;
}

void TileCache::note(const void* pane, uint64_t k, int64_t now)
{
    auto e = map_.find(k);
    if (e != map_.end() && !e->second.ok)
        return;
    Pane& st = panes_[pane];
    Cell& c = st.cells[k];
    bool run = c.last != ~0u && c.last + 1 >= st.draws;
    c.last = st.draws;
    if (e == map_.end()) {
        st.gaps = true;
        if (c.art < 0) {
            if (c.gap < 0 || !run)
                c.gap = now;
            c.seen = now;
            c.worst = std::max(c.worst, now - c.gap);
        }
    } else if (c.art < 0) {
        c.art = now;
        c.hit = c.gap < 0;
        if (run && c.gap >= 0)
            c.worst = std::max(c.worst, now - c.gap);
        c.path = e->second.path;
    }
}

void TileCache::keep(const void* pane, const char* name, int64_t now, int64_t offset, bool still)
{
    if (mute_)
        return;
    uint32_t d = draw_++;
    Pane* sp = log_info_on() ? &panes_[pane] : nullptr;
    size_t queued = 0;
    if (svc_) {
        std::sort(asks_.begin(), asks_.end(),
                  [](const Ask& a, const Ask& b) { return a.rank != b.rank ? a.rank > b.rank : a.seq < b.seq; });
        reqs_.clear();
        for (const Ask& a : asks_) {
            const ArtSource& src = sources_.find(a.album)->second;
            size_t i = pending_.find(a.k);
            if (i == pending_.size())
                pending_.add(a.k, src, nullptr, false, a.px, pane);
            else if (pending_[i].pane)
                pending_[i].pane = pane;
            Pending& p = pending_[i];
            p.ahead = false;
            p.drawn = d;
            reqs_.push_back({&src, a.px});
        }
        if (!reqs_.empty())
            svc_->request(reqs_.data(), reqs_.size());
        for (size_t i = 0; i < pending_.size();) {
            Pending& p = pending_[i];
            if (p.pane != pane) {
                i++;
                continue;
            }
            p.in = p.drawn == d;
            if (!p.in && svc_->cancel(p.src.id, p.px)) {
                if (sp)
                    sp->cancelled++;
                dropped_++;
                pending_.erase(i);
                continue;
            }
            queued++;
            i++;
        }
    }
    asks_.clear();
    if (!sp)
        return;
    Pane& st = *sp;
    st.name = name;
    st.queue = std::max(st.queue, queued);
    if (st.gaps)
        st.frames++;
    if (st.moved < 0 || offset != st.offset) {
        if (st.settling && st.still) {
            st.settles.push_back(now - st.moved);
            log_info("funeos: %s settle %lld ms, cut by a move\n", name, (long long)(now - st.moved));
        }
        st.offset = offset;
        st.moved = now;
        st.settling = true;
        st.clean = !st.gaps;
    }
    if (st.settling && still && (st.clean || !st.gaps)) {
        int64_t ms = st.clean ? 0 : now - st.moved;
        st.settles.push_back(ms);
        log_info("funeos: %s settle %lld ms\n", name, (long long)ms);
        st.settling = false;
    }
    st.still = still;
    st.gaps = false;
    st.draws++;
}

void TileCache::leave(const void* pane)
{
    auto at = panes_.find(pane);
    for (size_t i = 0; svc_ && i < pending_.size();) {
        Pending& p = pending_[i];
        if (p.pane != pane) {
            i++;
            continue;
        }
        if (svc_->cancel(p.src.id, p.px)) {
            if (at != panes_.end())
                at->second.cancelled++;
            dropped_++;
            pending_.erase(i);
            continue;
        }
        p.in = false;
        i++;
    }
    if (at == panes_.end())
        return;
    if (log_info_on())
        log_pane(at->second);
    panes_.erase(at);
}

void TileCache::log_panes() const
{
    for (const auto& it : panes_)
        log_pane(it.second);
}

std::string TileCache::sizes() const
{
    size_t cells = 0, settles = 0;
    for (const auto& it : panes_) {
        cells += it.second.cells.size();
        settles += it.second.settles.size();
    }
    char b[160];
    snprintf(b, sizeof b, "tiles %zu, sources %zu, tracks %zu, pending %zu, pane cells %zu, settles %zu", map_.size(),
             sources_.size(), tracks_.size(), pending_.size(), cells, settles);
    return b;
}

void TileCache::log_pane(const Pane& p) const
{
    if (p.cells.empty())
        return;
    std::vector<int64_t> waits, shown;
    uint32_t cold = 0, warm = 0, hot = 0, hits = 0;
    for (const auto& it : p.cells) {
        const Cell& c = it.second;
        if (c.art < 0) {
            if (c.gap >= 0)
                shown.push_back(c.worst);
            continue;
        }
        if (!c.hit)
            waits.push_back(c.worst);
        if (c.hit)
            hits++;
        else if (c.path == ArtPath::Decoded)
            cold++;
        else if (c.path == ArtPath::Card)
            warm++;
        else
            hot++;
    }
    log_info("funeos: %s art cells %zu wait p50 %lld p95 %lld max %lld ms, unserved %zu on screen p95 %lld max %lld "
             "ms, settle p95 %lld max %lld ms, cold %u warm %u hot %u cached %u, queue max %zu, cancelled %u, stale "
             "decodes %u, placeholder frames %u\n",
             p.name, p.cells.size(), pct(waits, 50), pct(waits, 95), pct(waits, 100), shown.size(), pct(shown, 95),
             pct(shown, 100), pct(p.settles, 95), pct(p.settles, 100), cold, warm, hot, hits, p.queue, p.cancelled,
             p.stale, p.frames);
}

const TileCache::TrackArt* TileCache::track_art(uint32_t track)
{
    const LibTrack& t = snap_->track(track);
    auto it = tracks_.find(track);
    if (it == tracks_.end()) {
        if (tracks_.size() >= kTrackSources) {
            tracks_.erase(std::min_element(tracks_.begin(), tracks_.end(), [](const auto& x, const auto& y) {
                return x.second.used < y.second.used;
            }));
            tracks_lost_++;
        }
        TrackArt a;
        PathRec pr;
        if (snap_->path(track, pr)) {
            a.src.path = media_path(root_, board::kUserArea, pr.path);
            a.src.off = t.art_off;
            a.src.len = t.art_len;
            a.src.kind = (ArtKind)t.art_kind;
            a.src.mtime = pr.mtime;
            a.src.size = pr.size;
            a.src.id = art_id(pr.path, t.art_off);
            a.src.want = track_sizes();
            const ArtSource* s = source(t.album);
            if (s && snap_->album(t.album).art_name == kNone) {
                if (s->id == a.src.id && s->mtime == a.src.mtime && s->size == a.src.size)
                    a.src = *s;
                else if (s->kind == a.src.kind && s->len == a.src.len && svc_ && svc_->same_as(a.src, *s))
                    a.src = *s;
                else if (s->kind == a.src.kind && s->len == a.src.len)
                    a.alt = *s;
            }
        }
        it = tracks_.emplace(track, a).first;
    }
    it->second.used = ++tracks_use_;
    return &it->second;
}

bool TileCache::read_ahead(uint32_t track, uint32_t album)
{
    if (!snap_)
        return false;
    bool read = false;
    if (track != kNone) {
        if (remote_track(track) || track >= snap_->tracks())
            return false;
        const LibTrack& t = snap_->track(track);
        if (t.art_kind && !tracks_.count(track)) {
            track_art(track);
            read = true;
        }
        album = t.album;
    }
    if (album < snap_->albums() && !sources_.count(album)) {
        source(album);
        read = true;
    }
    return read;
}

bool TileCache::resolve(uint32_t track, ArtSource& src, ArtSource& alt)
{
    if (!snap_ || track >= snap_->tracks())
        return false;
    const LibTrack& t = snap_->track(track);
    alt = ArtSource();
    if (t.art_kind) {
        const TrackArt* a = track_art(track);
        if (a->src.kind != ArtKind::None) {
            src = a->src;
            alt = a->alt;
            return true;
        }
    }
    const ArtSource* s = source(t.album);
    if (!s)
        return false;
    src = *s;
    return true;
}

bool TileCache::phone_ready(uint32_t track, int px, ArtSource& out)
{
    if (!phone_ || !phone_(track, out))
        return false;
    probe_svc_ = probe_svc_ || probe_;
    out.want = 0;
    for (int i = 0; i < kThumbCount; i++)
        if (kThumbSizes[i] == px)
            out.want |= 1u << i;
    out.thumbs = false;
    return true;
}

bool TileCache::svc_ready(const std::string& id, const std::string& ref, int px, SvcArtPrio prio, ArtSource& out,
                          SvcArtState* state, bool large)
{
    SvcArtFile f;
    probe_svc_ = probe_svc_ || probe_;
    SvcArtState st = !svc_art_ || ref.empty()       ? SvcArtState::Missed
                     : probe_ || quiet_ || showing_ ? svc_art_->peek(id, ref, f, large)
                                                    : svc_art_->cover(id, ref, prio, frame_, f, large);
    if (state)
        *state = st;
    if (st != SvcArtState::Ready)
        return false;
    out = ArtSource();
    out.id = svc_art_id(id, ref);
    out.path = f.path;
    out.kind = ArtKind::Jpeg;
    out.mtime = f.mtime;
    out.size = f.size;
    out.want = 0;
    for (int i = 0; i < kThumbCount; i++)
        if (kThumbSizes[i] == px)
            out.want |= 1u << i;
    out.thumbs = false;
    if (probe_ || showing_)
        return true;
    if (svc_refs_.size() >= std::max(kRefSweep * 4, svc_sweep_at_)) {
        std::unordered_set<uint64_t> busy;
        for (const Pending& p : pending_)
            busy.insert(p.src.id);
        for (auto it = svc_refs_.begin(); it != svc_refs_.end();)
            it = busy.count(it->first) ? std::next(it) : svc_refs_.erase(it);
        svc_sweep_at_ = svc_refs_.size() + kRefSweep * 2;
    }
    svc_refs_[out.id] = {id, ref};
    return true;
}

const Image* TileCache::service(const std::string& id, const std::string& ref, int px, SvcArtPrio prio,
                                CoverTile* cover, Rect at)
{
    if (mute_) {
        SvcArtState st = SvcArtState::Missed;
        uint64_t k = 0;
        const Entry* e = svc_entry(id, ref, px, st, &k);
        const Image* img = e && e->ok ? &e->img : nullptr;
        CoverTile t = img ? CoverTile::Ready : st == SvcArtState::Missed || e ? CoverTile::None : CoverTile::Wait;
        if (cover)
            *cover = t;
        waits_ += t == CoverTile::Wait;
        if (t == CoverTile::Wait && st == SvcArtState::Ready && wait_sink_)
            wait_sink_->push_back({k, 0, px, true, at});
        return img;
    }
    ArtSource s;
    SvcArtState st = SvcArtState::Missed;
    bool failed = false;
    const Image* img = svc_ready(id, ref, px, prio, s, &st) ? fetch(s, px, nullptr, &failed) : nullptr;
    if (cover)
        *cover = img ? CoverTile::Ready : st == SvcArtState::Missed || failed ? CoverTile::None : CoverTile::Wait;
    return img;
}

const Image* TileCache::track(uint32_t track, int px, SvcArtPrio prio, SvcArtState* svc)
{
    if (remote_track(track)) {
        std::string id, ref;
        ArtSource s;
        if (!phone_ready(track, px, s) &&
            (!remote_ || !remote_(track, id, ref) || !svc_ready(id, ref, px, prio, s, svc)))
            return nullptr;
        uint64_t k = key(s, px);
        if (track == pin_track_ && (px == np_art_px() || px == fd::std_px(tok::saverArt)) &&
            std::find(pins_.begin(), pins_.end(), k) == pins_.end())
            pins_.push_back(k);
        return fetch(s, px);
    }
    if (!snap_ || track >= snap_->tracks())
        return nullptr;
    const LibTrack& t = snap_->track(track);
    if (!t.art_kind)
        return get(t.album, px);
    const TrackArt& a = *track_art(track);
    bool failed = false;
    const Image* img = a.src.kind != ArtKind::None ? fetch(a.src, px, &a.alt, &failed) : nullptr;
    if (img || a.src.kind == ArtKind::None || (failed && album_for(a.src, px)))
        return img ? img : get(t.album, px);
    return nullptr;
}

bool TileCache::track_sources(uint32_t track, ArtSource& src, ArtSource& album)
{
    if (!snap_ || track >= snap_->tracks())
        return false;
    const LibTrack& t = snap_->track(track);
    if (t.art_kind) {
        const TrackArt* a = track_art(track);
        if (a->src.kind != ArtKind::None)
            src = a->src;
    }
    if (const ArtSource* s = source(t.album)) {
        if (src.kind == ArtKind::None)
            src = *s;
        else if (s->id != src.id)
            album = *s;
    }
    return src.kind != ArtKind::None;
}

bool TileCache::lands_album(const LandedList& l, uint32_t album, int px) const
{
    auto it = sources_.find(album);
    return it != sources_.end() && it->second.kind != ArtKind::None && l.match(key(it->second, px));
}

bool TileCache::lands_track(const LandedList& l, uint32_t track, int px) const
{
    if (remote_track(track)) {
        std::string id, ref;
        return remote_ && remote_(track, id, ref) && lands_service(l, id, ref, px);
    }
    if (!snap_ || track >= snap_->tracks())
        return false;
    const LibTrack& t = snap_->track(track);
    if (auto a = t.art_kind ? tracks_.find(track) : tracks_.end();
        a != tracks_.end() && a->second.src.kind != ArtKind::None && l.match(key(a->second.src, px)))
        return true;
    return lands_album(l, t.album, px);
}

bool TileCache::lands_service(const LandedList& l, const std::string& id, const std::string& ref, int px) const
{
    SvcArtFile f;
    if (!svc_art_ || ref.empty() || svc_art_->peek(id, ref, f) != SvcArtState::Ready)
        return false;
    ArtSource s;
    s.id = svc_art_id(id, ref);
    s.mtime = f.mtime;
    s.size = f.size;
    return l.match(key(s, px));
}

CoverTile TileCache::cover(uint32_t track, int px, bool ask, const Image*& tile, uint64_t& key, bool* lost,
                           uint64_t* apart)
{
    if (lost)
        *lost = false;
    tile = nullptr;
    key = 0;
    ArtSource src, album;
    if (remote_track(track)) {
        std::string id, ref;
        SvcArtState st = SvcArtState::Missed;
        if (!phone_ready(track, px, src) &&
            (!remote_ || !remote_(track, id, ref) || !svc_ready(id, ref, px, SvcArtPrio::Queue, src, &st)))
            return lost && st == SvcArtState::Wanted ? CoverTile::Wait : CoverTile::None;
    } else if (!track_sources(track, src, album)) {
        return CoverTile::None;
    }
    auto mix = [](const ArtSource& a, const ArtSource& b) {
        uint64_t h = 0;
        for (uint64_t v : {a.id, (uint64_t)a.mtime, (uint64_t)a.size, b.id, (uint64_t)b.mtime, (uint64_t)b.size})
            h = (h ^ v) * 0x100000001b3ull;
        return h;
    };
    const bool one = album.kind != ArtKind::None && album.kind == src.kind && album.len == src.len && svc_ &&
                     svc_->same_as(src, album);
    key = one ? mix(album, ArtSource()) : mix(src, album);
    if (apart)
        *apart = one ? mix(src, album) : key;
    if (ask) {
        tile = this->track(track, px);
    } else {
        auto have = [&](const ArtSource& a, bool& failed) -> const Image* {
            auto e = map_.find(this->key(a, px));
            if (e != map_.end() && late(e->second))
                e = map_.end();
            failed = e != map_.end() && !e->second.ok;
            return e != map_.end() && e->second.ok ? &e->second.img : nullptr;
        };
        bool failed = false, unused = false;
        tile = have(src, failed);
        if (!tile && failed && album.kind != ArtKind::None && album_for(src, px))
            tile = have(album, unused);
    }
    if (tile)
        return CoverTile::Ready;
    auto own = map_.find(this->key(src, px));
    bool wait = pending_.count(this->key(src, px)) || (own != map_.end() && late(own->second)) ||
                (album.kind != ArtKind::None && album_for(src, px) && pending_.count(this->key(album, px)));
    if (wait || (probe_ && own == map_.end()))
        return CoverTile::Wait;
    if (lost) {
        *lost = remote_track(track) ? own != map_.end() && !own->second.ok : this->lost(track, true, px);
    }
    return CoverTile::None;
}

bool TileCache::cover_stored(uint32_t track, int px, CoverAsk& a)
{
    if (!svc_ || remote_track(track) || !resolve(track, a.src, a.alt) || !a.src.thumbs)
        return false;
    a.px = px;
    return true;
}

bool TileCache::lost(uint32_t id, bool track, int px)
{
    ArtSource src, album;
    if (track && !remote_track(id) && track_sources(id, src, album)) {
        auto e = map_.find(key(src, px));
        if (e == map_.end() || e->second.ok)
            return false;
        auto a = album.kind != ArtKind::None ? map_.find(key(album, px)) : map_.end();
        return album.kind == ArtKind::None || (a != map_.end() && !a->second.ok);
    }
    const ArtSource* s = track ? nullptr : source(id);
    if (!s || s->kind == ArtKind::None)
        return false;
    auto e = map_.find(key(*s, px));
    return e != map_.end() && !e->second.ok;
}

uint64_t TileCache::photo_id(uint64_t artist) const
{
    const std::vector<ArtPhoto>& v = photos_[photos_away_];
    auto p = std::lower_bound(v.begin(), v.end(), artist, [](const ArtPhoto& a, uint64_t k) { return a.artist < k; });
    return photos_on_ && p != v.end() && p->artist == artist ? p->id : 0;
}

const ArtPhoto* TileCache::photo_at(uint64_t id) const
{
    const std::vector<ArtPhoto>& v = photos_[photos_away_];
    auto p = std::find_if(v.begin(), v.end(), [id](const ArtPhoto& a) { return a.id == id; });
    return p == v.end() ? nullptr : &*p;
}

const Image* TileCache::photo(uint64_t id, int px, CoverTile* cover)
{
    if (cover)
        *cover = CoverTile::None;
    const ArtPhoto* p = photo_at(id);
    if (!p)
        return nullptr;
    ArtSource s;
    s.id = id;
    s.photo = p->artist;
    s.kind = ArtKind::Jpeg;
    s.want = kPhotoSizes;
    bool failed = false;
    const Image* img = fetch(s, px, nullptr, &failed);
    if (cover)
        *cover = img ? CoverTile::Ready : failed ? CoverTile::None : CoverTile::Wait;
    return img;
}

bool TileCache::photo_lost(uint64_t id, int px) const
{
    ArtSource s;
    s.id = id;
    auto e = map_.find(key(s, px));
    return e != map_.end() && !e->second.ok;
}

bool TileCache::first(uint32_t track, int px)
{
    uint64_t prev = first_key_;
    first_key_ = 0;
    asking_ = true;
    this->track(track, px);
    asking_ = false;
    size_t i = prev && prev != first_key_ ? pending_.find(prev) : pending_.size();
    if (i < pending_.size()) {
        if (svc_)
            svc_->drop(pending_[i].src.id, pending_[i].px);
        dropped_++;
        lost_++;
        pending_.erase(i);
    }
    return first_key_ != 0;
}

void TileCache::wake_ask(uint32_t track, int px)
{
    if (!svc_ || track == kNone)
        return;
    stand_drop(track);
    int i = stand_at(px);
    Slot& s = stand_[i];
    ArtSource src, alt;
    uint64_t k = !remote_track(track) && resolve(track, src, alt) && src.thumbs ? key(src, px) : 0;
    auto e = k ? map_.find(k) : map_.end();
    bool have = e != map_.end() && e->second.ok;
    if (s.want && (s.want != k || have))
        slot_drop(s, kStands[i]);
    if (k && !have && !s.want) {
        stand_track_ = track;
        s.want = s.ask.id = k;
        s.ask.kind = kStands[i];
        s.ask.src = std::move(src);
        s.ask.alt = std::move(alt);
        s.ask.w = s.ask.h = px;
        s.ask.urgent = true;
        s.at = clock_ms(CLOCK_MONOTONIC);
        slot_send(s, thumb_cost(px));
    }
    if (std::find(kThumbSizes.begin(), kThumbSizes.end(), px) == kThumbSizes.end())
        return;
    uint64_t was = first_key_;
    asking_ = true;
    this->track(track, px);
    asking_ = false;
    first_key_ = was;
}

void TileCache::stand_drop(uint32_t keep)
{
    if (stand_track_ == kNone || stand_track_ == keep)
        return;
    for (size_t i = 0; i < std::size(kStands); i++)
        if (stand_[i].want)
            slot_drop(stand_[i], kStands[i]);
    stand_track_ = kNone;
}

void TileCache::dark_ask(uint32_t track, int px)
{
    ArtSource s, alt;
    if (!svc_ || !resolve(track, s, alt) || !s.thumbs)
        return;
    uint64_t k = key(s, px);
    if (map_.count(k) || pending_.count(k))
        return;
    ahead_drop();
    pending_.add(k, s, &alt, true, px).dark = true;
    std::vector<AheadJob> jobs{{s, px, alt, true}};
    svc_->ahead(jobs);
}

void TileCache::dark_end()
{
    for (size_t i = 0; i < pending_.size(); i++)
        pending_[i].dark = false;
    if (svc_)
        svc_->dark_end();
}

bool TileCache::album_for(const ArtSource& s, int px) const
{
    auto it = map_.find(key(s, px));
    return it != map_.end() && !it->second.ok &&
           (it->second.status == ArtStatus::Failed || it->second.status == ArtStatus::Capped);
}

const Image* TileCache::fetch(const ArtSource& s, int px, const ArtSource* alt, bool* failed)
{
    uint64_t k = key(s, px);
    auto it = map_.find(k);
    if (showing_ && it != map_.end())
        see(it->second);
    if (it != map_.end() && late(it->second)) {
        if (failed)
            *failed = false;
        return nullptr;
    }
    if (probe_ || showing_) {
        if (failed)
            *failed = it != map_.end() && !it->second.ok;
        if (it == map_.end() || !it->second.ok)
            return nullptr;
        probe_gen_ = it->second.gen;
        return &it->second.img;
    }
    if (quiet_) {
        if (failed)
            *failed = it != map_.end() && !it->second.ok;
        if (it == map_.end() && svc_ && !pending_.count(k) && ahead_room((size_t)px * px * sizeof(Pix) + 64, false)) {
            pending_.add(k, s, alt, true, px);
            svc_->request(s, px, alt, false);
        }
        return it != map_.end() && it->second.ok ? &it->second.img : nullptr;
    }
    if (it != map_.end()) {
        lru_.splice(lru_.begin(), lru_, it->second.lru);
        it->second.seen = frame_;
        it->second.ahead = false;
        if constexpr (board::kArtPreload)
            it->second.preloaded = false;
        if (failed)
            *failed = !it->second.ok;
        if constexpr (board::kMem.ledger)
            drawn(it->second.ok ? 1 : -1);
        return it->second.ok ? &it->second.img : nullptr;
    }
    if (!svc_)
        return nullptr;
    if constexpr (board::kMem.ledger)
        drawn(0);
    size_t i = pending_.find(k);
    if (i == pending_.size()) {
        pending_.add(k, s, alt, false, px);
        svc_->request(s, px, alt, asking_);
    } else if (pending_[i].ahead) {
        pending_[i].ahead = false;
        svc_->request(s, px, alt, asking_);
    } else {
        if (!pending_[i].in)
            svc_->request(s, px, alt, asking_);
        pending_[i].pane = nullptr;
        pending_[i].in = true;
        if (asking_)
            svc_->promote(s.id, px);
    }
    if (asking_)
        first_key_ = k;
    return nullptr;
}

void TileCache::mem_regions(std::vector<MemRegion>& out) const
{
    for (const auto& e : map_)
        mem_region(out, "tiles", e.second.img.mem);
    for (const std::shared_ptr<const Image>& i : {slot_.img, slot_.wait})
        if (i)
            mem_region(out, "tiles.saver", i->mem);
    for (const std::shared_ptr<const Image>& i : {cover_slot_.img, cover_slot_.wait})
        if (i)
            mem_region(out, "tiles.cover", i->mem);
    for (const Slot& s : stand_)
        for (const std::shared_ptr<const Image>& i : {s.img, s.wait})
            if (i)
                mem_region(out, "tiles.stand", i->mem);
    if (snap_)
        snapshot_regions(*snap_, out);
}

bool TileCache::pump()
{
    if (!svc_)
        return false;
    bool any = false;
    slot_take(slot_, DecodeFor::Saver);
    if (cover_slot_.asked)
        any = slot_take(cover_slot_, DecodeFor::Cover);
    for (size_t i = 0; i < std::size(kStands); i++)
        if (stand_[i].asked)
            slot_take(stand_[i], kStands[i]);
    ArtResult r;
    while (svc_->take(r)) {
        if (r.ok && (r.img.w != r.px || r.img.h != r.px)) {
            fprintf(stderr, "funeos: art %016llx came %dx%d for a %d px tile, refused\n", (unsigned long long)r.id,
                    r.img.w, r.img.h, r.px);
            r.ok = false;
            r.img = Image();
        }
        size_t i = 0;
        while (i < pending_.size() &&
               !(pending_[i].src.id == r.id && key(pending_[i].src, r.px) == pending_.key(i)))
            i++;
        if (i == pending_.size()) {
            if constexpr (board::kArtPreload)
                if (r.preload && r.ok && r.gen == (uint32_t)gen_)
                    quiet(r);
            continue;
        }
        Pending& p = pending_[i];
        uint64_t k = pending_.key(i);
        bool ahead = p.ahead;
        if (r.stopped) {
            if (ahead) {
                pending_.erase(i);
                stops_ += !r.kept;
            } else if (!r.ahead) {
                auto st = panes_.find(p.pane);
                if (st != panes_.end())
                    st->second.cancelled++;
                any = any || p.in;
                lost_ += !p.pane;
                pending_.erase(i);
            }
            continue;
        }
        if (r.ok && r.path == ArtPath::Decoded && p.pane && !p.in && log_info_on()) {
            auto st = panes_.find(p.pane);
            if (st != panes_.end())
                st->second.stale++;
        }
        if (p.src.kept && !r.ok) {
            kept_lost_.push_back(r.id);
            kept_out_.push_back(k);
        }
        const void* asker = p.pane;
        pending_.erase(i);
        auto ref = svc_refs_.find(r.id);
        if (ref != svc_refs_.end() && r.ok && svc_art_)
            svc_art_->good(ref->second.first, ref->second.second);
        if (ref != svc_refs_.end() && r.bad) {
            if (k == first_key_) {
                first_key_ = 0;
                first_done_ = true;
            }
            if (svc_art_)
                svc_art_->bad(ref->second.first, ref->second.second);
            svc_refs_.erase(ref);
            rev_++;
            landed_.all = true;
            any = true;
            continue;
        }
        if (k == first_key_) {
            first_key_ = 0;
            first_done_ = true;
        }
        auto prev = map_.find(k);
        if (prev != map_.end())
            drop(prev);
        size_t cost = tile_cost(r.img), own = tile_maps(r.img), freed = 0;
        if (ahead && !ahead_room(cost, true))
            continue;
        while (!lru_.empty() && (bytes_ + cost > cap_ || maps_ + own > kTileMaps ||
                                 (bytes_ + cost > room() && freed < cost))) {
            auto it = map_.find(lru_.back());
            freed += tile_cost(it->second.img);
            drop(it);
        }
        lru_.push_front(k);
        Entry e;
        e.ok = r.ok;
        e.status = r.status;
        e.ahead = ahead;
        e.gen = ++entry_gen_;
        e.seen = ahead ? 0 : frame_;
        e.path = r.path;
        e.img = std::move(r.img);
        e.img.id = e.gen;
        e.lru = lru_.begin();
        map_.emplace(k, std::move(e));
        bytes_ += cost;
        maps_ += own;
        if constexpr (board::kMem.ledger)
            publish(this, bytes_);
        rev_++;
        if (!ahead) {
            if (landed_.n < LandedList::kCap)
                landed_.at[landed_.n++] = k;
            else
                landed_.all = true;
        }
        if (log_info_on()) {
            auto st = panes_.find(asker);
            log_info("funeos: tile land pane %s at %lld\n", st != panes_.end() ? st->second.name : "none",
                     (long long)clock_ms(CLOCK_MONOTONIC));
        }
        any = any || !ahead;
    }
    if constexpr (board::kStyleUi)
    {
        any = svc_->take_sides(sides_) || any;
        photo_rev_ += svc_->take_photos(photos_);
    }
    std::vector<CoverNote> notes;
    bool reset = false;
    if (svc_->take_covers(notes, reset)) {
        bool all = reset || covers_.empty();
        if (reset)
            covers_.clear();
        for (const CoverNote& n : notes) {
            auto c = cover_at(covers_, n.key, n.area);
            bool had = cover_is(c, covers_, n.key, n.area);
            if (had && !n.size)
                covers_.erase(c);
            else if (had)
                *c = n;
            else if (n.size)
                covers_.insert(c, n);
        }
        bool dropped = false;
        for (auto it = sources_.begin(); all && snap_ && it != sources_.end();) {
            bool drop = it->first < snap_->albums() && !snap_->album(it->first).art_kind;
            dropped = dropped || drop;
            it = drop ? sources_.erase(it) : std::next(it);
        }
        for (size_t i = 0; !all && i < notes.size(); i++) {
            auto r = cover_albums_.equal_range(notes[i].key);
            for (auto it = r.first; it != r.second; ++it)
                dropped = sources_.erase(it->second) > 0 || dropped;
            cover_albums_.erase(r.first, r.second);
        }
        if (all)
            cover_albums_.clear();
        if (dropped) {
            asks_.clear();
            rev_++;
            gen_++;
            landed_.all = true;
            any = true;
        }
    }
    if constexpr (board::kArtPreload)
        feed();
    return slot_settle() || any;
}

void TileCache::drop(std::unordered_map<uint64_t, Entry>::iterator it)
{
    if (&it->second.img == kept_tile_)
        kept_tile_ = nullptr;
    bytes_ -= tile_cost(it->second.img);
    maps_ -= tile_maps(it->second.img);
    lru_.erase(it->second.lru);
    map_.erase(it);
    if constexpr (board::kMem.ledger)
        publish(this, bytes_);
    rev_++;
}

#ifndef FD_ALSA
bool TileCache::shot_drop(uint32_t album, int px)
{
    const ArtSource* s = source(album);
    auto it = s ? map_.find(key(*s, px)) : map_.end();
    if (it == map_.end())
        return false;
    drop(it);
    return true;
}

bool TileCache::shot_land(uint32_t album, int px)
{
    const ArtSource* s = source(album);
    if (!s)
        return false;
    ArtResult r;
    r.key = key(*s, px);
    r.px = px;
    r.img.w = r.img.h = px;
    r.img.mem.assign((size_t)px * px, {});
    size_t n = map_.size();
    quiet(r);
    rev_++;
    return map_.size() > n;
}

bool TileCache::shot_post(uint32_t index, int px, int side, bool track, ArtStatus status)
{
    const ArtSource* s = nullptr;
    if (track && snap_ && index < snap_->tracks() && snap_->track(index).art_kind)
        s = &track_art(index)->src;
    else if (!track)
        s = source(index);
    if (!svc_ || !s || s->kind == ArtKind::None)
        return false;
    ArtResult r;
    r.id = s->id;
    r.px = px;
    r.ok = status == ArtStatus::Ok;
    r.status = status;
    if (r.ok) {
        r.img.w = r.img.h = side;
        r.img.mem.assign((size_t)side * side, {});
    }
    svc_->shot_post(std::move(r));
    return true;
}
#endif

bool TileCache::visible_pending() const
{
    for (const Pending& p : pending_)
        if (!p.ahead)
            return true;
    return false;
}

bool TileCache::ahead_pending() const
{
    for (const Pending& p : pending_)
        if (p.ahead)
            return true;
    return false;
}

bool TileCache::evictable(uint64_t k, const Entry& e) const
{
    if (e.seen >= mark_ || &e.img == kept_tile_ || std::find(pins_.begin(), pins_.end(), k) != pins_.end())
        return false;
    auto stands = [&](const std::pair<uint64_t, uint64_t>& a) {
        auto own = a.second == k ? map_.find(a.first) : map_.end();
        return own != map_.end() && !own->second.ok;
    };
    if (std::any_of(pin_albums_.begin(), pin_albums_.end(), stands) ||
        std::any_of(set_albums_.begin(), set_albums_.end(), stands))
        return false;
    return !e.ahead || std::find(set_.begin(), set_.end(), k) == set_.end();
}

bool TileCache::yields(uint64_t k, const Entry& e, const Image* keep, bool preloaded) const
{
    return &e.img != keep && e.preloaded == preloaded && tile_maps(e.img) && evictable(k, e) &&
           std::find(set_.begin(), set_.end(), k) == set_.end();
}

size_t TileCache::yield(size_t want, const Image* keep, bool part, bool preloaded)
{
    size_t freed = 0;
    std::vector<uint64_t> out;
    for (int pass = 0; pass < (preloaded ? 2 : 1) && freed < want; pass++)
        for (auto it = lru_.rbegin(); it != lru_.rend() && freed < want; ++it) {
            const Entry& e = map_.at(*it);
            if (!yields(*it, e, keep, pass == 1))
                continue;
            freed += tile_cost(e.img);
            out.push_back(*it);
        }
    if (part ? out.empty() : freed < want)
        return 0;
    for (uint64_t k : out)
        drop(map_.find(k));
    slot_settle();
    return freed;
}

void TileCache::see(Entry& e)
{
    lru_.splice(lru_.begin(), lru_, e.lru);
    e.seen = frame_;
}

size_t TileCache::give_back()
{
    size_t was = bytes_;
    std::vector<uint64_t> out;
    for (uint64_t k : lru_)
        if (evictable(k, map_.at(k)) && std::find(set_.begin(), set_.end(), k) == set_.end())
            out.push_back(k);
    for (uint64_t k : out)
        drop(map_.find(k));
    slot_settle();
    return was - bytes_;
}

size_t TileCache::fit(long spare_kb)
{
    long over = spare_kb > 0 ? std::max(0L, spare_kb - kFitGapKb) : spare_kb;
    long long want = (long long)bytes_ + (long long)over * 1024;
    cap_ = (size_t)std::clamp<long long>(want, board::kTilesLow, board::kMem.tiles);
    return bytes_ - std::min(bytes_, cap_);
}

size_t TileCache::shed(size_t want, const Image* keep)
{
    size_t was = bytes_, to = was - std::min(was, want);
    for (auto it = lru_.end(); bytes_ > to && it != lru_.begin();) {
        auto at = std::prev(it);
        auto e = map_.find(*at);
        if (&e->second.img != keep && evictable(*at, e->second) &&
            std::find(set_.begin(), set_.end(), *at) == set_.end())
            drop(e);
        else
            it = at;
    }
    if (bytes_ < was)
        slot_settle();
    return was - bytes_;
}

size_t TileCache::make_room(bool preloaded)
{
    size_t c = charged() + (board::kMem.tiles - room());
    if (bytes_ + c <= board::kMem.tiles ||
        (preloaded ? !walk_owed(c, entry_gen_) : (room_mark_ == mark_ && room_rev_ == rev_ && c <= room_charge_)))
        return 0;
    size_t was = bytes_, n = map_.size();
    size_t freed = yield(bytes_ + c - board::kMem.tiles, nullptr, true, preloaded);
    if (!freed) {
        room_mark_ = mark_;
        room_rev_ = rev_;
        room_charge_ = c;
        log_info("funeos: tiles room charge %zu, bytes %zu of %zu, none yields at %lld\n", c, was, room(),
                 (long long)clock_ms(CLOCK_MONOTONIC));
        return 0;
    }
    log_info("funeos: tiles room charge %zu, bytes %zu of %zu, yielded %zu in %zu entries at %lld\n", c, was, room(),
             freed, n - map_.size(), (long long)clock_ms(CLOCK_MONOTONIC));
    return freed;
}

bool TileCache::ahead_room(size_t cost, bool evict)
{
    if (bytes_ + cost <= cap_)
        return true;
    if (dry_mark_ == mark_ && dry_rev_ == rev_)
        return false;
    size_t freed = 0;
    std::vector<uint64_t> out;
    for (auto it = lru_.rbegin(); it != lru_.rend() && bytes_ + cost - freed > cap_; ++it) {
        const Entry& e = map_.at(*it);
        if (!evictable(*it, e))
            continue;
        freed += tile_cost(e.img);
        out.push_back(*it);
    }
    if (bytes_ + cost - freed > cap_) {
        dry_mark_ = mark_;
        dry_rev_ = rev_;
        return false;
    }
    for (uint64_t k : out)
        if (evict)
            drop(map_.find(k));
    return true;
}

long TileCache::saver_need_kb() { return 256 + (long)((kSlotPages + 512) >> 10); }

bool TileCache::saver_source(uint32_t track, ArtSource& out)
{
    if (remote_track(track)) {
        std::string id, ref;
        if (phone_ready(track, kSaverSlot, out))
            return true;
        SvcArtState st = SvcArtState::Missed;
        return remote_ && remote_(track, id, ref) &&
               (svc_ready(id, ref, kSaverSlot, SvcArtPrio::Queue, out, &st, true) ||
                (st == SvcArtState::Missed && svc_ready(id, ref, kSaverSlot, SvcArtPrio::Queue, out)));
    }
    ArtSource alt;
    return resolve(track, out, alt) && out.kind != ArtKind::None;
}

uint64_t TileCache::saver_key(uint32_t track)
{
    ArtSource s;
    return saver_source(track, s) ? key(s, kSaverSlot) : 0;
}

uint64_t TileCache::saver_key(uint32_t serial, const std::string& handle, uint32_t crc)
{
    uint64_t v[3] = {serial, crc, hash64(handle)};
    uint64_t k = hash64(std::string_view((const char*)v, sizeof v));
    return k ? k : 1;
}

bool TileCache::saver_ask(uint32_t track)
{
    ArtSource s;
    if (!svc_ || !saver_source(track, s))
        return false;
    DecodeAsk a;
    a.id = key(s, kSaverSlot);
    a.src = std::move(s);
    return slot_want(std::move(a));
}

bool TileCache::saver_ask(uint64_t key, const std::vector<uint8_t>& jpg)
{
    if (!svc_ || !key || jpg.empty())
        return false;
    DecodeAsk a;
    a.id = key;
    a.bytes = jpg;
    return slot_want(std::move(a));
}

bool TileCache::slot_want(DecodeAsk a)
{
    if (a.id == slot_.failed)
        return false;
    if (a.id != slot_.want) {
        saver_drop();
        a.kind = DecodeFor::Saver;
        a.w = a.h = kSaverSlot;
        a.need = saver_need_kb();
        slot_.want = a.id;
        slot_.ask = std::move(a);
        slot_.at = clock_ms(CLOCK_MONOTONIC);
    } else if (slot_.img || slot_.wait || slot_.asked) {
        return true;
    }
    slot_.held = false;
    slot_send(slot_, kSlotCost);
    return true;
}

void TileCache::slot_send(Slot& s, size_t cost)
{
    s.capped = !ahead_room(cost, false);
    if (s.capped)
        return;
    s.asked = true;
    svc_->decode(s.ask);
}

bool TileCache::slot_settle()
{
    bool any = slot_settle(slot_, kSlotCost, "saver slot");
    any = slot_settle(cover_slot_, thumb_cost(cover_slot_.ask.w), "style cover") || any;
    for (size_t i = 0; i < std::size(kStands); i++) {
        Slot& s = stand_[i];
        auto e = s.want ? map_.find(s.want) : map_.end();
        if ((e != map_.end() && e->second.ok) || (s.want && s.want == cover_slot_.want && cover_slot_.img))
            slot_drop(s, kStands[i]);
        else
            any = slot_settle(s, thumb_cost(s.ask.w), "stand-in") || any;
    }
    return any;
}

bool TileCache::slot_settle(Slot& s, size_t cost, const char* what)
{
    if (!s.wait) {
        if (s.capped && !s.asked && svc_)
            slot_send(s, cost);
        return false;
    }
    size_t c = tile_cost(*s.wait);
    s.capped = !ahead_room(c, true);
    if (s.capped)
        return false;
    s.img = std::move(s.wait);
    s.cost = c;
    bytes_ += c;
    log_info("funeos: %s settled %lld ms after the ask, %zu B\n", what, (long long)(clock_ms(CLOCK_MONOTONIC) - s.at),
             c);
    if constexpr (board::kMem.ledger)
        publish(this, bytes_);
    rev_++;
    return true;
}

bool TileCache::slot_take(Slot& s, DecodeFor kind)
{
    DecodeDone d;
    d.kind = kind;
    if (!svc_->take_decode(d) || !s.asked || d.id != s.want)
        return false;
    s.asked = false;
    s.room = d.need;
    if (d.ok && d.img) {
        s.wait = std::move(d.img);
        if (s.failed == d.id)
            s.failed = 0;
        return false;
    }
    if (d.held || d.room) {
        s.held = true;
    } else if (!d.none) {
        s.failed = d.id;
        s.failed_mtime = d.mtime;
        s.failed_size = d.size;
    } else if (s.failed == d.id) {
        s.failed = 0;
    }
    return true;
}

bool TileCache::saver_rush()
{
    if (!svc_ || !slot_.asked)
        return false;
    svc_->rush(DecodeFor::Saver, slot_.want);
    return true;
}

void TileCache::saver_drop() { slot_drop(slot_, DecodeFor::Saver); }

void TileCache::slot_drop(Slot& s, DecodeFor kind)
{
    if (svc_ && s.asked)
        svc_->decode(DecodeAsk{kind});
    if (s.img) {
        bytes_ -= s.cost;
        if constexpr (board::kMem.ledger)
            publish(this, bytes_);
        rev_++;
    }
    s = Slot{0, s.failed, s.failed_mtime, s.failed_size};
}

bool TileCache::cover_ask(uint32_t track, int px)
{
    if (cover_slot_.want && track == cover_track_)
        return true;
    ArtSource s;
    if (!svc_ || !saver_source(track, s))
        return false;
    cover_drop();
    uint64_t k = key(s, px);
    cover_slot_.want = k;
    cover_track_ = track;
    if (k == cover_slot_.failed)
        return true;
    DecodeAsk& a = cover_slot_.ask;
    a.kind = DecodeFor::Cover;
    a.id = k;
    a.src = std::move(s);
    a.w = a.h = px;
    a.need = 256 + (long)(((size_t)px * px * sizeof(Pix) + 512) >> 10);
    cover_slot_.at = clock_ms(CLOCK_MONOTONIC);
    slot_send(cover_slot_, thumb_cost(px));
    return true;
}

bool TileCache::photo_ask(uint64_t id, int px)
{
    if (cover_slot_.want && id == cover_photo_)
        return true;
    const ArtPhoto* p = photo_at(id);
    if (!svc_ || !id || !p)
        return false;
    cover_drop();
    ArtSource s;
    s.id = id;
    s.photo = p->artist;
    s.kind = ArtKind::Jpeg;
    uint64_t k = key(s, px);
    cover_slot_.want = k;
    cover_photo_ = id;
    if (k == cover_slot_.failed)
        return true;
    DecodeAsk& a = cover_slot_.ask;
    a.kind = DecodeFor::Cover;
    a.id = k;
    a.src = std::move(s);
    a.w = a.h = px;
    a.need = 256 + (long)(((size_t)px * px * sizeof(Pix) + 512) >> 10);
    cover_slot_.at = clock_ms(CLOCK_MONOTONIC);
    slot_send(cover_slot_, thumb_cost(px));
    return true;
}

bool TileCache::card_ask(const std::string& name, int px)
{
    if (cover_card_ && cover_slot_.want && name == card_name_ && px == cover_slot_.ask.w)
        return true;
    if (!svc_ || name.empty())
        return false;
    cover_drop();
    size_t dot = name.rfind('.');
    std::string ext = dot == std::string::npos ? "" : name.substr(dot + 1);
    for (char& ch : ext)
        ch = (char)tolower((unsigned char)ch);
    ArtSource s;
    s.path = root_ + "/Pictures/" + name;
    s.id = art_id(s.path, 0);
    s.kind = ext == "jpg" || ext == "jpeg" ? ArtKind::Jpeg : ext == "png" ? ArtKind::Png : ArtKind::None;
    uint64_t k = key(s, px);
    cover_slot_.want = k;
    cover_card_ = true;
    card_name_ = name;
    DecodeAsk& a = cover_slot_.ask;
    a.kind = DecodeFor::Cover;
    a.id = k;
    a.src = std::move(s);
    a.w = a.h = px;
    a.need = 256 + (long)(((size_t)px * px * sizeof(Pix) + 512) >> 10);
    a.unindexed = true;
    if (k == cover_slot_.failed) {
        a.failed = true;
        a.src.mtime = cover_slot_.failed_mtime;
        a.src.size = cover_slot_.failed_size;
    }
    cover_slot_.at = clock_ms(CLOCK_MONOTONIC);
    slot_send(cover_slot_, thumb_cost(px));
    return true;
}

void TileCache::cover_retry()
{
    if (!cover_slot_.held)
        return;
    cover_slot_.held = false;
    slot_send(cover_slot_, thumb_cost(cover_slot_.ask.w));
}

void TileCache::cover_drop()
{
    if (!cover_slot_.want)
        return;
    slot_drop(cover_slot_, DecodeFor::Cover);
    cover_track_ = kNone;
    cover_photo_ = 0;
    cover_card_ = false;
}

void TileCache::slot_reset()
{
    saver_drop();
    slot_.failed = 0;
    cover_drop();
    cover_slot_.failed = 0;
    stand_drop();
}

void TileCache::hold_album(uint32_t track, uint64_t own, int px, std::vector<std::pair<uint64_t, uint64_t>>& to)
{
    if (!snap_ || track >= snap_->tracks() || !snap_->track(track).art_kind)
        return;
    if (const ArtSource* s = source(snap_->track(track).album))
        to.push_back({own, key(*s, px)});
}

void TileCache::pin(uint32_t track)
{
    pins_.clear();
    pin_albums_.clear();
    pin_track_ = track;
    ArtSource s, alt;
    std::string id, ref;
    if (remote_track(track) && phone_ && phone_(track, s)) {
        for (int p : {np_art_px(), std_px(tok::saverArt)})
            if (phone_ready(track, p, s))
                pins_.push_back(key(s, p));
        return;
    }
    if (remote_track(track) && remote_ && remote_(track, id, ref)) {
        for (int p : {np_art_px(), std_px(tok::saverArt)})
            if (svc_ready(id, ref, p, SvcArtPrio::Queue, s))
                pins_.push_back(key(s, p));
        return;
    }
    if (track == kNone || !resolve(track, s, alt))
        return;
    for (int p : {np_art_px(), std_px(tok::saverArt)}) {
        pins_.push_back(key(s, p));
        hold_album(track, key(s, p), p, pin_albums_);
    }
}

void TileCache::ahead_set(const std::vector<uint32_t>& tracks, int px)
{
    set_.clear();
    set_albums_.clear();
    for (uint32_t t : tracks) {
        ArtSource s, alt;
        if (!resolve(t, s, alt))
            continue;
        set_.push_back(key(s, px));
        hold_album(t, key(s, px), px, set_albums_);
    }
    std::vector<AheadJob> jobs;
    for (size_t i = 0; i < pending_.size();) {
        if (!pending_[i].ahead) {
            i++;
        } else if (std::find(set_.begin(), set_.end(), pending_.key(i)) == set_.end()) {
            dropped_++;
            pending_.erase(i);
        } else {
            jobs.push_back({pending_[i].src, px, pending_[i].alt, pending_[i].dark});
            i++;
        }
    }
    for (auto& e : map_)
        if (e.second.ahead && std::find(set_.begin(), set_.end(), e.first) == set_.end())
            e.second.ahead = false;
    if (svc_)
        svc_->ahead(jobs);
}

bool TileCache::ahead_want(const std::vector<uint32_t>& tracks, int px)
{
    for (uint32_t t : tracks) {
        ArtSource s, alt;
        if (!resolve(t, s, alt))
            continue;
        uint64_t k = key(s, px);
        if (!map_.count(k) && !pending_.count(k))
            return true;
    }
    return false;
}

bool TileCache::ahead_send(const std::vector<uint32_t>& tracks, int px, const std::function<bool(size_t)>& admit)
{
    if (!svc_ || ahead_pending())
        return false;
    for (uint32_t t : tracks) {
        ArtSource s, alt;
        if (!resolve(t, s, alt))
            continue;
        uint64_t k = key(s, px);
        if (map_.count(k) || pending_.count(k))
            continue;
        size_t cost = (size_t)px * px * sizeof(Pix) + 64;
        if (!ahead_room(cost, false))
            continue;
        size_t room = cap_ > bytes_ ? cap_ - bytes_ : 0;
        if (!admit(std::min(cost, room)))
            return false;
        pending_.add(k, s, &alt, true, px);
        std::vector<AheadJob> jobs{{s, px, alt}};
        svc_->ahead(jobs);
        return true;
    }
    return false;
}

void TileCache::ahead_drop()
{
    for (size_t i = 0; i < pending_.size();)
        if (pending_[i].ahead)
            pending_.erase(i);
        else
            i++;
}

void TileCache::ahead_suspend(bool on)
{
    if (on) {
        ahead_drop();
        dropped_++;
    }
    if (svc_)
        svc_->ahead_suspend(on);
}

void TileCache::quiet(ArtResult& r)
{
    size_t cost = tile_cost(r.img), own = tile_maps(r.img);
    if (map_.count(r.key) || bytes_ + cost > preload_share(room()) || maps_ + own > kTileMaps)
        return;
    lru_.push_back(r.key);
    Entry e;
    e.ok = e.preloaded = true;
    e.gen = ++entry_gen_;
    e.path = r.path;
    e.img = std::move(r.img);
    e.img.id = e.gen;
    e.lru = std::prev(lru_.end());
    map_.emplace(r.key, std::move(e));
    bytes_ += cost;
    maps_ += own;
    if constexpr (board::kMem.ledger)
        publish(this, bytes_);
}

void TileCache::set_preload(bool ok, bool idle, uint32_t top, int gap_ms)
{
    ok = ok && svc_ && snap_ && svc_->running() && !svc_->holding();
    if (!ok) {
        if (pre_on_)
            stop_preload();
        return;
    }
    if (pre_from_ == kNone) {
        pre_from_ = 0;
        for (uint32_t i = 0; top != kNone && i < snap_->music_albums(); i++)
            if (snap_->album_order(i) == top) {
                pre_from_ = i;
                break;
            }
    }
    if (pre_on_ && gap_ms == pre_gap_ && idle == pre_idle_)
        return;
    pre_on_ = true;
    pre_gap_ = gap_ms;
    pre_idle_ = idle;
    pre_i_ = std::min(pre_i_, svc_->set_preload(true, gap_ms, idle));
    feed();
}

void TileCache::stop_preload()
{
    pre_on_ = false;
    pre_gap_ = -1;
    if (svc_)
        pre_i_ = std::min(pre_i_, svc_->set_preload(false, 0, false));
}

void TileCache::preload_resume()
{
    if (pre_stop_ == kNone || preload_share(room()) <= pre_stop_share_)
        return;
    pre_i_ = std::min(pre_i_, pre_stop_);
    pre_stop_ = kNone;
    feed();
}

size_t TileCache::preloaded() const
{
    size_t n = 0;
    for (const auto& it : map_)
        n += it.second.preloaded;
    return n;
}

uint32_t TileCache::pre_album(uint32_t pos) const
{
    uint32_t n = snap_->music_albums(), from = pre_from_ < n ? pre_from_ : 0;
    return snap_->album_order(pos < n - from ? from + pos : from - 1 - (pos - (n - from)));
}

void TileCache::feed()
{
    if (!pre_on_ || !svc_ || !snap_)
        return;
    uint32_t n = snap_->music_albums();
    size_t q = svc_->preloads();
    while (q < kPreloadWindow && pre_i_ < 2 * n) {
        bool grid = pre_i_ < n;
        if (bytes_ + (grid ? kGridCost : kRowCost) > preload_share(room()) || maps_ >= kTileMaps) {
            pre_stop_ = std::min(pre_stop_, pre_i_);
            pre_stop_share_ = preload_share(room());
            pre_i_ = 2 * n;
            break;
        }
        uint32_t pos = pre_i_++;
        int tile = grid ? std_px(kGridTile) : std_px(tok::rowThumb);
        const ArtSource* s = source(pre_album(pos % n));
        if (!s)
            continue;
        uint64_t k = key(*s, tile);
        if (map_.count(k) || pending_.count(k))
            continue;
        if (svc_->preload(*s, tile, k, (uint32_t)gen_, pos)) {
            q++;
        } else if (svc_->holding()) {
            pre_i_ = pos;
            break;
        }
    }
    if (pre_i_ < 2 * n || q || pre_said_)
        return;
    pre_said_ = true;
    size_t bytes = 0;
    for (const auto& it : map_)
        if (it.second.preloaded)
            bytes += tile_cost(it.second.img);
    log_info("funeos: preload memory tiles %zu, bytes %zu of %zu\n", preloaded(), bytes, preload_share(room()));
}

}
