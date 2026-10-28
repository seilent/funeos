#pragma once
#include <cstdint>
#include <functional>
#include <list>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "../gfx/canvas.h"
#include "../lib/art.h"
#include "../lib/index.h"

namespace fd {

class TileCache {
public:
    void set_service(ArtService* s, const std::string& root)
    {
        svc_ = s;
        root_ = root;
    }
    void set_library(std::shared_ptr<const Snapshot> s);
    void reload();
    const Image* get(uint32_t album, int px);
    const Image* track(uint32_t track, int px);
    bool first(uint32_t track, int px);
    bool take_first() { return std::exchange(first_done_, false); }
    bool pump();
    size_t bytes() const { return bytes_; }
    bool pending() const { return !pending_.empty(); }
    bool visible_pending() const;
    bool ahead_pending() const;
    void next_frame() { frame_++; }
    void shown(bool full)
    {
        if (full)
            mark_ = frame_;
    }
    bool service_idle() const { return !svc_ || svc_->visible_idle(); }
    bool ahead_running() const { return svc_ && svc_->ahead_running(); }
    uint64_t ahead_stops() const { return stops_; }
    bool service_waiting() const { return !svc_ || svc_->idle(); }
    uint64_t gen() const { return gen_; }
    void pin(uint32_t track);
    void ahead_set(const std::vector<uint32_t>& tracks, int px);
    bool ahead_want(const std::vector<uint32_t>& tracks, int px);
    bool ahead_send(const std::vector<uint32_t>& tracks, int px, const std::function<bool(size_t)>& admit);
    void ahead_suspend(bool on);
#ifndef FD_ALSA
    size_t pin_count() const { return pins_.size(); }
    size_t set_count() const { return set_.size(); }
#endif

private:
    struct Entry {
        Image img;
        bool ok = false, ahead = false;
        uint64_t seen = 0;
        std::list<uint64_t>::iterator lru;
    };
    struct Pend {
        ArtSource src, alt;
        bool ahead = false;
    };
    struct TrackArt {
        ArtSource src, alt;
    };
    bool source(uint32_t album, ArtSource& out);
    const TrackArt* track_art(uint32_t track);
    bool resolve(uint32_t track, ArtSource& src, ArtSource& alt);
    bool evictable(uint64_t k, const Entry& e) const;
    bool ahead_room(size_t cost, bool evict);
    void drop(std::unordered_map<uint64_t, Entry>::iterator it);
    uint64_t key(const ArtSource& s, int px) const;
    const Image* fetch(const ArtSource& s, int px, const ArtSource* alt = nullptr, bool* failed = nullptr);

    ArtService* svc_ = nullptr;
    std::shared_ptr<const Snapshot> snap_;
    std::string root_;
    std::unordered_map<uint32_t, ArtSource> sources_;
    std::unordered_map<uint32_t, TrackArt> tracks_;
    std::unordered_map<uint64_t, Entry> map_;
    std::unordered_map<uint64_t, Pend> pending_;
    std::list<uint64_t> lru_;
    std::vector<uint64_t> pins_, set_;
    size_t bytes_ = 0;
    uint64_t frame_ = 1, mark_ = 0, rev_ = 0, gen_ = 0, stops_ = 0, dry_mark_ = ~0ull, dry_rev_ = ~0ull;
    uint64_t first_key_ = 0;
    int first_px_ = 0;
    bool asking_ = false, first_done_ = false;
};

}
