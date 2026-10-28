#pragma once
#include <cstdint>
#include <list>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>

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

private:
    struct Entry {
        Image img;
        bool ok = false;
        std::list<uint64_t>::iterator lru;
    };
    struct TrackArt {
        ArtSource src, alt;
    };
    bool source(uint32_t album, ArtSource& out);
    uint64_t key(const ArtSource& s, int px) const;
    const Image* fetch(const ArtSource& s, int px, const ArtSource* alt = nullptr, bool* failed = nullptr);

    ArtService* svc_ = nullptr;
    std::shared_ptr<const Snapshot> snap_;
    std::string root_;
    std::unordered_map<uint32_t, ArtSource> sources_;
    std::unordered_map<uint32_t, TrackArt> tracks_;
    std::unordered_map<uint64_t, Entry> map_;
    std::unordered_map<uint64_t, ArtSource> pending_;
    std::list<uint64_t> lru_;
    size_t bytes_ = 0;
    uint64_t first_key_ = 0;
    int first_px_ = 0;
    bool asking_ = false, first_done_ = false;
};

}
