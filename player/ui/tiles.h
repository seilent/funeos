#pragma once
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <functional>
#include <iterator>
#include <list>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "../core/memledger.h"
#include "../gfx/canvas.h"
#include "../lib/art.h"
#include "../lib/index.h"
#include "../lib/shelf.h"
#include "svcmodel.h"

namespace fd {

using RemoteArt = std::function<bool(uint32_t track, std::string& id, std::string& ref)>;
using PhoneCover = std::function<bool(uint32_t track, ArtSource& out)>;
enum class CoverTile { None, Wait, Ready };
constexpr int kAheadRows = 2;
constexpr size_t kPendingSlots =
    (size_t)(kPortraitW / std_px(kGridTile)) *
    (2 * (2 * (size_t)((kPortraitH + std_px(kGridTile) - 1) / std_px(kGridTile)) + 1 + kAheadRows) + 2 * kAheadRows);
constexpr size_t kPreloadWindow = 4;
constexpr size_t preload_screen()
{
    size_t n = 0;
    for (int s : kThumbSizes)
        if (s != std_px(kGridTile))
            n += (size_t)(kPortraitW / s) * ((kPortraitH + s - 1) / s) *
                 std::max(page_round((size_t)s * s * sizeof(Pix)), kOwnMapBytes);
    return n;
}
constexpr size_t kPreloadReserve = preload_screen();
constexpr fx kPlayingArt = 2 * kQpTile + tok::qpGutter;

constexpr int nearest_thumb(int side)
{
    int best = kThumbSizes[0];
    for (int i = 0; i < kThumbBase; i++)
        if (int s = kThumbSizes[i]; (s > side ? s - side : side - s) < (best > side ? best - side : side - best))
            best = s;
    return best;
}

inline size_t tile_cost(const Image& img)
{
    if constexpr (board::kMem.ledger) {
        size_t n = img.mem.capacity() * sizeof(Pix);
        return n >= kOwnMapBytes ? page_round(img.mem.size() * sizeof(Pix)) : n + 64;
    } else {
        return img.mem.size() * sizeof(Pix) + 64;
    }
}

constexpr size_t thumb_cost(int px)
{
    size_t n = thumb_pixels(px) * sizeof(Pix);
    return board::kMem.ledger && n >= kOwnMapBytes ? page_round((size_t)px * px * sizeof(Pix)) : n + 64;
}

constexpr int ask_budget(int px, int per_row, size_t tiles = board::kMem.tiles)
{
    size_t held = thumb_cost(std_px(kNpArt)) * (board::kArtAhead ? 3 : 1) + thumb_cost(std_px(tok::saverArt));
    return held >= tiles ? 0 : (int)((tiles - held) / (thumb_cost(px) * (size_t)per_row));
}

inline bool tile_maps(const Image& img)
{
    size_t n = img.mem.capacity() * sizeof(Pix);
    return n >= (board::kMem.ledger ? kOwnMapBytes : mem::kMallocMapBytes);
}

inline std::shared_ptr<std::atomic<uint32_t>> tile_charge()
{
    if constexpr (board::kMem.ledger) {
        auto* c = new std::atomic<uint32_t>(0);
        mem::set(c, mem::Class::Tiles, board::kMem.tiles, 0);
        return std::shared_ptr<std::atomic<uint32_t>>(c, [](std::atomic<uint32_t>* p) {
            mem::drop(p);
            delete p;
        });
    } else {
        return std::make_shared<std::atomic<uint32_t>>(0);
    }
}

template <bool Ledger> struct TileSlot {};

template <> struct TileSlot<true> {
    ~TileSlot() { mem::drop(this); }
};

template <bool Charge> struct TileGive {
    static constexpr size_t room() { return board::kMem.tiles; }
    bool give_owed(bool) { return false; }
    bool give_moved() const { return false; }
    void give(size_t) {}

protected:
    bool walk_owed(size_t, uint32_t) { return true; }
};

template <> struct TileGive<true> {
    size_t room() const { return board::kMem.tiles - std::min(give_, board::kMem.tiles); }
    bool give_owed(bool still)
    {
        bool owed = still && (!still_ || give_moved());
        still_ = still;
        return owed;
    }
    bool give_moved() const { return from_ != mem::copies(); }
    void give(size_t copies)
    {
        from_ = copies;
        give_ = copies > board::kMem.copies ? copies - board::kMem.copies : 0;
        mem::g_tile_room.store(room(), std::memory_order_relaxed);
    }

protected:
    bool walk_owed(size_t charge, uint32_t gen)
    {
        if (charge == walk_charge_ && room() == walk_room_ && gen == walk_gen_)
            return false;
        walk_charge_ = charge;
        walk_room_ = room();
        walk_gen_ = gen;
        return true;
    }

private:
    size_t give_ = 0, from_ = 0, walk_charge_ = ~(size_t)0, walk_room_ = 0;
    uint32_t walk_gen_ = 0;
    bool still_ = false;
};

class TileCache : TileSlot<board::kMem.ledger>, public TileGive<mem::kChargeCopies> {
public:
    TileCache();
    void set_service(ArtService* s, const std::string& root)
    {
        svc_ = s;
        root_ = root;
        s->reserve_jobs(kPendingSlots);
    }
    void set_svc_art(SvcArt* a) { svc_art_ = a; }
    void set_remote(RemoteArt f) { remote_ = std::move(f); }
    void set_phone(PhoneCover f) { phone_ = std::move(f); }
    const Image* service(const std::string& id, const std::string& ref, int px, SvcArtPrio prio,
                         CoverTile* cover = nullptr, Rect at = {});
    const Image* service_held(const std::string& id, const std::string& ref, int px, uint32_t& gen);
    void set_library(std::shared_ptr<const Snapshot> s);
    void set_shelf(std::shared_ptr<const ShelfList> s);
    std::vector<uint64_t> take_lost() { return std::exchange(kept_lost_, {}); }
    const Snapshot* library() const { return snap_.get(); }
    size_t waiting() const { return pending_.size(); }
    uint32_t dropped() const { return dropped_; }
    uint32_t lost() const { return lost_; }
    void reload();
    const Image* get(uint32_t album, int px, CoverTile* cover = nullptr);
    uint64_t art_key(uint32_t album);
    bool read_ahead(uint32_t track, uint32_t album);
    uint64_t tracks_lost() const { return tracks_lost_; }
    const Image* peek(uint32_t album, int px);
    uint32_t entry_gen(uint32_t album, int px);
    const Image* get_list(uint32_t album, int px, const void* pane, int64_t now, int rank, CoverTile* cover = nullptr,
                          Rect at = {});
    CoverTile album_cover(uint32_t album, int px, uint32_t* gen = nullptr);
    bool album_source(uint32_t album) { return source(album) != nullptr; }
    bool stored_art(const Snapshot* s, uint32_t album, uint64_t& id);
    CoverTile service_cover(const std::string& id, const std::string& ref, int px, uint32_t* gen = nullptr);
    void ask(uint32_t album, int px, int rank);
    void keep(const void* pane, const char* name, int64_t now, int64_t offset, bool still);
    void leave(const void* pane);
    void log_panes() const;
    std::string sizes() const;
    const Image* track(uint32_t track, int px, SvcArtPrio prio = SvcArtPrio::Now, SvcArtState* svc = nullptr);
    CoverTile cover(uint32_t track, int px, bool ask, const Image*& tile, uint64_t& key, bool* lost = nullptr,
                    uint64_t* apart = nullptr);
    bool cover_stored(uint32_t track, int px, CoverAsk& a);
    bool lost(uint32_t id, bool track, int px);
    bool own_art(uint32_t track)
    {
        ArtSource song, album;
        return track_sources(track, song, album) && album.kind != ArtKind::None;
    }
    void show_photos(bool on, bool away)
    {
        photo_rev_ += on != photos_on_ || away != photos_away_;
        photos_on_ = on;
        photos_away_ = away;
    }
    uint32_t photo_rev() const { return photo_rev_; }
    uint64_t photo_id(uint64_t artist) const;
    const Image* photo(uint64_t id, int px, CoverTile* cover = nullptr);
    bool photo_lost(uint64_t id, int px) const;
    int photo_side(uint64_t id) const
    {
        auto s = sides_.find(id);
#ifndef FD_ALSA
        if (s != sides_.end() && shot_side)
            return shot_side;
#endif
        return s == sides_.end() ? -1 : s->second;
    }
#ifndef FD_ALSA
    static inline int shot_side = 0;
#endif
    bool first(uint32_t track, int px);
    void wake_ask(uint32_t track, int px);
    std::shared_ptr<const Image> stand(uint32_t track, int px) const
    {
        const Slot& s = stand_[stand_at(px)];
        return track == stand_track_ && s.ask.w == px ? s.img : nullptr;
    }
    void stand_drop(uint32_t keep = kNone);
    void dark_ask(uint32_t track, int px);
    void dark_end();
    bool take_first() { return std::exchange(first_done_, false); }
    struct LandedList {
        static constexpr int kCap = 16;
        uint64_t at[kCap] = {};
        int n = 0;
        bool all = false;
        bool match(uint64_t key) const
        {
            for (int i = 0; i < n && !all; i++)
                if (at[i] == key)
                    return true;
            return all;
        }
    };
    struct WaitTile {
        uint64_t key = 0;
        uint32_t album = 0;
        int px = 0;
        bool svc = false;
        Rect at;
        bool same(const WaitTile& o) const
        {
            return svc == o.svc && (svc ? key == o.key : album == o.album && px == o.px);
        }
    };
    LandedList take_landed() { return std::exchange(landed_, LandedList{}); }
    bool lands_wait(const LandedList& l, const WaitTile& w) const
    {
        return w.svc ? l.match(w.key) : lands_album(l, w.album, w.px);
    }
    bool lands_album(const LandedList& l, uint32_t album, int px) const;
    bool lands_track(const LandedList& l, uint32_t track, int px) const;
    bool lands_service(const LandedList& l, const std::string& id, const std::string& ref, int px) const;
    bool pump();
    size_t bytes() const { return bytes_; }
    const std::shared_ptr<std::atomic<uint32_t>>& charge() const { return charge_; }
    size_t charged() const { return charge_->load(std::memory_order_relaxed); }
    size_t make_room(bool preloaded = false);
    bool pending() const { return !pending_.empty(); }
    bool visible_pending() const;
    bool ahead_pending() const;
    void next_frame() { frame_++; }
    void mute(bool on) { mute_ = on; }
    bool muted() const { return mute_; }
    uint32_t waits() const { return waits_; }
    void wait_sink(std::vector<WaitTile>* out) { wait_sink_ = out; }
    void shown(bool full)
    {
        if (!full)
            return;
        mark_ = frame_;
        if (svc_art_)
            svc_art_->shown(frame_);
    }
    void showing(bool on) { showing_ = on; }
    uint64_t mark() const { return mark_; }
    void mark_now() { mark_ = frame_; }
    void mark_back(uint64_t was) { mark_ = was; }
    bool service_idle() const { return !svc_ || svc_->visible_idle(); }
    bool ahead_running() const { return svc_ && svc_->ahead_running(); }
    bool ahead_stopping() const { return svc_ && svc_->ahead_stopping(); }
    uint64_t ahead_stops() const { return stops_; }
    bool service_waiting() const { return !svc_ || svc_->idle(); }
    void hold_decodes(bool on)
    {
        if (svc_)
            svc_->hold_decodes(on);
    }
    bool decodes_held() const { return svc_ && svc_->decodes_held(); }
    uint64_t gen() const { return gen_; }
    uint64_t rev() const { return rev_; }
    void probe_begin()
    {
        probe_ = true;
        probe_svc_ = false;
        probe_gen_ = 0;
    }
    uint32_t probe_end()
    {
        probe_ = false;
        return probe_gen_;
    }
    bool probe_svc() const { return probe_svc_; }
    void quiet_begin() { quiet_ = true; }
    void quiet_end() { quiet_ = false; }
    void pin(uint32_t track);
    void keep_tile(const Image* img) { kept_tile_ = img; }
    uint32_t newest() const { return entry_gen_; }
    void upto(uint32_t gen = ~0u) { upto_ = gen; }
    const Image* kept_tile() const { return kept_tile_; }
    void ahead_set(const std::vector<uint32_t>& tracks, int px);
    bool ahead_want(const std::vector<uint32_t>& tracks, int px);
    bool ahead_send(const std::vector<uint32_t>& tracks, int px, const std::function<bool(size_t)>& admit);
    size_t yield(size_t want, const Image* keep, bool part = false, bool preloaded = false);
    size_t give_back();
    size_t fit(long spare_kb);
    size_t shed(size_t want, const Image* keep);
    void hold_cap() { cap_ = std::max(bytes_, board::kTilesLow); }
    size_t cap() const { return cap_; }
    int ask_rows(int px, int per_row) const { return ask_budget(px, per_row, cap_); }
    void ahead_suspend(bool on);
#ifndef FD_ALSA
    bool shot_drop(uint32_t album, int px);
    bool shot_land(uint32_t album, int px);
    bool shot_post(uint32_t index, int px, int side, bool track = false, ArtStatus status = ArtStatus::Ok);
    bool kept(const void* pane) const { return panes_.count(pane) > 0; }
    size_t pin_count() const { return pins_.size(); }
    bool pinned(const ArtSource& s, int px) const
    {
        return std::find(pins_.begin(), pins_.end(), key(s, px)) != pins_.end();
    }
    size_t set_count() const { return set_.size(); }
    size_t yieldable(const Image* keep) const
    {
        size_t n = 0;
        for (const auto& it : map_)
            if (yields(it.first, it.second, keep))
                n += tile_cost(it.second.img);
        return n;
    }
    bool cached(uint32_t track, int px)
    {
        ArtSource s, alt;
        return resolve(track, s, alt) && map_.count(key(s, px));
    }
    void shot_list_ranks(std::vector<std::pair<uint32_t, int>>* out) { list_ranks_ = out; }
#endif
    uint64_t saver_key(uint32_t track);
    static uint64_t saver_key(uint32_t serial, const std::string& handle, uint32_t crc);
    bool saver_ask(uint32_t track);
    bool saver_ask(uint64_t key, const std::vector<uint8_t>& jpg);
    bool saver_rush();
    void saver_drop();
    std::shared_ptr<const Image> saver_slot(uint64_t key) const
    {
        return key && key == slot_.want ? slot_.img : nullptr;
    }
    bool saver_pending(uint64_t key) const { return key && key == slot_.want && !slot_.img; }
    uint64_t saver_want() const { return slot_.want; }
    bool saver_held() const { return slot_.held; }
    bool saver_failed(uint64_t key) const { return key && key == slot_.failed; }
    static long saver_need_kb();
    long saver_room_kb() const { return std::max(saver_need_kb(), slot_.room); }
    bool cover_ask(uint32_t track, int px);
    std::shared_ptr<const Image> cover_slot(uint32_t track) const
    {
        return !cover_card_ && track != kNone && track == cover_track_ ? cover_slot_.img : nullptr;
    }
    bool cover_lost(uint32_t track) const
    {
        return !cover_card_ && track != kNone && track == cover_track_ &&
               (cover_slot_.held || cover_slot_.want == cover_slot_.failed);
    }
    bool photo_ask(uint64_t id, int px);
    std::shared_ptr<const Image> photo_slot(uint64_t id) const
    {
        return id && id == cover_photo_ ? cover_slot_.img : nullptr;
    }
    bool photo_slot_lost(uint64_t id) const
    {
        return id && id == cover_photo_ && (cover_slot_.held || cover_slot_.want == cover_slot_.failed);
    }
    bool card_ask(const std::string& name, int px);
    std::shared_ptr<const Image> card_slot() const { return cover_card_ ? cover_slot_.img : nullptr; }
    bool card_lost() const { return cover_card_ && (cover_slot_.held || cover_slot_.want == cover_slot_.failed); }
    bool card_none() const
    {
        const Slot& s = cover_slot_;
        return cover_card_ && s.want && s.want != s.failed && !s.asked && !s.held && !s.capped && !s.wait && !s.img;
    }
    uint64_t cover_held() const { return cover_slot_.held ? cover_slot_.want : 0; }
    long cover_need_kb() const { return std::max(cover_slot_.ask.need, cover_slot_.room); }
    void cover_retry();
    void cover_unfail() { cover_slot_.failed = 0; }
    void cover_drop();
    void set_preload(bool ok, bool idle, uint32_t top, int gap_ms);
    void stop_preload();
    void preload_resume();
    bool preload_left() const
    {
        return svc_ && svc_->running() && snap_ && (pre_i_ < 2 * snap_->music_albums() || svc_->preload_missed());
    }
    size_t preloaded() const;
    void mem_regions(std::vector<MemRegion>& out) const;

private:
    struct Entry {
        Image img;
        bool ok = false, ahead = false, preloaded = false;
        ArtStatus status = ArtStatus::Ok;
        uint32_t gen = 0;
        uint64_t seen = 0;
        ArtPath path = ArtPath::Decoded;
        std::list<uint64_t>::iterator lru;
    };
    struct Pending {
        ArtSource src, alt;
        bool ahead = false, dark = false;
        int px = 0;
        const void* pane = nullptr;
        uint32_t drawn = 0;
        bool in = true;
    };
    struct Pendings {
        std::vector<uint64_t> keys;
        std::vector<Pending> slots;
        size_t n = 0;

        Pendings()
        {
            keys.reserve(kPendingSlots);
            slots.reserve(kPendingSlots);
        }
        size_t size() const { return n; }
        bool empty() const { return n == 0; }
        Pending& operator[](size_t i) { return slots[i]; }
        const Pending* begin() const { return slots.data(); }
        const Pending* end() const { return slots.data() + n; }
        uint64_t key(size_t i) const { return keys[i]; }
        size_t find(uint64_t k) const
        {
            size_t i = 0;
            while (i < n && keys[i] != k)
                i++;
            return i;
        }
        bool count(uint64_t k) const { return find(k) < n; }
        Pending& add(uint64_t k, const ArtSource& src, const ArtSource* alt, bool ahead, int px,
                     const void* pane = nullptr);
        void erase(size_t i)
        {
            if (i != --n) {
                std::swap(keys[i], keys[n]);
                std::swap(slots[i], slots[n]);
            }
        }
        void clear() { n = 0; }
    };
    struct Ask {
        uint64_t k;
        uint32_t album, seq;
        int px, rank;
    };
    struct Cell {
        int64_t gap = -1, seen = -1, art = -1, worst = 0;
        uint32_t last = ~0u;
        bool hit = false;
        ArtPath path = ArtPath::Decoded;
    };
    struct Pane {
        const char* name = "";
        std::unordered_map<uint64_t, Cell> cells;
        std::vector<int64_t> settles;
        int64_t offset = 0, moved = -1;
        bool settling = false, still = false, gaps = false, clean = false;
        uint32_t frames = 0, cancelled = 0, stale = 0, draws = 0;
        size_t queue = 0;
    };
    struct TrackArt {
        ArtSource src, alt;
        uint64_t used = 0;
    };
    struct Slot {
        uint64_t want = 0, failed = 0;
        int64_t failed_mtime = 0, failed_size = 0;
        DecodeAsk ask;
        bool asked = false, held = false, capped = false;
        std::shared_ptr<const Image> img, wait;
        size_t cost = 0;
        int64_t at = 0;
        long room = 0;
    };
    bool saver_source(uint32_t track, ArtSource& out);
    bool slot_want(DecodeAsk a);
    void slot_send(Slot& s, size_t cost);
    bool slot_settle();
    bool slot_settle(Slot& s, size_t cost, const char* what);
    bool slot_take(Slot& s, DecodeFor kind);
    void slot_drop(Slot& s, DecodeFor kind);
    void slot_reset();
    static constexpr DecodeFor kStands[] = {DecodeFor::Stand, DecodeFor::StandSmall};
    static constexpr int stand_at(int px) { return px == std_px(tok::lockArt); }
    void ahead_drop();
    const ArtSource* source(uint32_t album);
    bool stored_source(uint64_t key, uint32_t album, ArtSource& out);
    bool phone_ready(uint32_t track, int px, ArtSource& out);
    bool svc_ready(const std::string& id, const std::string& ref, int px, SvcArtPrio prio, ArtSource& out,
                   SvcArtState* state = nullptr, bool large = false);
    const TrackArt* track_art(uint32_t track);
    bool resolve(uint32_t track, ArtSource& src, ArtSource& alt);
    bool track_sources(uint32_t track, ArtSource& src, ArtSource& album);
    bool evictable(uint64_t k, const Entry& e) const;
    void see(Entry& e);
    bool late(const Entry& e) const { return e.gen > upto_; }
    void hold_album(uint32_t track, uint64_t own, int px, std::vector<std::pair<uint64_t, uint64_t>>& to);
    bool yields(uint64_t k, const Entry& e, const Image* keep, bool preloaded = false) const;
    bool ahead_room(size_t cost, bool evict);
    void drop(std::unordered_map<uint64_t, Entry>::iterator it);
    uint64_t key(const ArtSource& s, int px) const;
    const Entry* svc_entry(const std::string& id, const std::string& ref, int px, SvcArtState& st,
                           uint64_t* tile = nullptr);
    bool album_for(const ArtSource& s, int px) const;
    const Image* fetch(const ArtSource& s, int px, const ArtSource* alt = nullptr, bool* failed = nullptr);
    void note(const void* pane, uint64_t k, int64_t now);
    void log_pane(const Pane& p) const;
    uint32_t pre_album(uint32_t pos) const;
    void feed();
    void quiet(ArtResult& r);

    ArtService* svc_ = nullptr;
    SvcArt* svc_art_ = nullptr;
    RemoteArt remote_;
    PhoneCover phone_;
    std::unordered_map<uint64_t, std::pair<std::string, std::string>> svc_refs_;
    size_t svc_sweep_at_ = 0;
    uint32_t pin_track_ = kNone;
    const Image* kept_tile_ = nullptr;
    std::shared_ptr<const Snapshot> snap_;
    std::shared_ptr<const ShelfList> shelf_;
    std::vector<uint64_t> kept_lost_, kept_out_;
    std::string root_;
    std::unordered_map<uint32_t, ArtSource> sources_;
    std::unordered_map<uint32_t, TrackArt> tracks_;
    uint64_t tracks_use_ = 0, tracks_lost_ = 0;
    std::vector<CoverNote> covers_;
    std::vector<ArtPhoto> photos_[2];
    const ArtPhoto* photo_at(uint64_t id) const;
    std::unordered_map<uint64_t, int> sides_;
    uint32_t photo_rev_ = 0;
    bool photos_on_ = false, photos_away_ = false;
    std::unordered_multimap<uint64_t, uint32_t> cover_albums_;
    std::string card_dir_;
    std::unordered_map<uint64_t, Entry> map_;
    Pendings pending_;
    std::unordered_map<const void*, Pane> panes_;
    std::vector<Ask> asks_;
    std::vector<std::pair<const ArtSource*, int>> reqs_;
    std::list<uint64_t> lru_;
    std::vector<uint64_t> pins_, set_;
    std::vector<std::pair<uint64_t, uint64_t>> pin_albums_, set_albums_;
    size_t cap_ = board::kTilesFreeKb > 0 ? board::kTilesLow : board::kMem.tiles;
    size_t bytes_ = 0, room_charge_ = 0, maps_ = 0, pre_stop_share_ = 0;
    std::shared_ptr<std::atomic<uint32_t>> charge_ = tile_charge();
    Slot slot_, cover_slot_, stand_[std::size(kStands)];
    uint32_t cover_track_ = kNone, stand_track_ = kNone;
    uint64_t cover_photo_ = 0;
    bool cover_card_ = false;
    std::string card_name_;
    uint64_t frame_ = 1, mark_ = 0, rev_ = 0, gen_ = 0, stops_ = 0, dry_mark_ = ~0ull, dry_rev_ = ~0ull;
    uint32_t dropped_ = 0, lost_ = 0;
    uint64_t room_mark_ = ~0ull, room_rev_ = ~0ull;
    uint64_t first_key_ = 0;
    LandedList landed_;
    bool asking_ = false, first_done_ = false, mute_ = false;
    uint32_t draw_ = 0, pre_i_ = 0, pre_from_ = kNone, pre_stop_ = kNone, entry_gen_ = 0, probe_gen_ = 0, waits_ = 0,
             upto_ = ~0u;
    bool probe_ = false, probe_svc_ = false, quiet_ = false, showing_ = false;
    int pre_gap_ = -1;
    bool pre_on_ = false, pre_said_ = false, pre_idle_ = false;
    std::vector<WaitTile>* wait_sink_ = nullptr;
#ifndef FD_ALSA
    std::vector<std::pair<uint32_t, int>>* list_ranks_ = nullptr;
#endif
};

}
