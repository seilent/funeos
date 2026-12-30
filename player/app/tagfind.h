#pragma once
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "../lib/tagfind.h"
#include "../link/svclink.h"
#include "handnet.h"

namespace fd {

constexpr int64_t kTagFindGapMs = 2000, kTagFindBusyMs = 20000, kTagFindHoldMs = 60000;
constexpr size_t kTagFindWait = 4, kTagFindAsks = 9;

struct TagFindOptions : HandOptions {
    std::string version;
    std::function<int64_t()> free_at;
    std::function<void(int64_t)> used;
};

class TagFind : public LinkTagFind {
public:
    explicit TagFind(const TagFindOptions& o)
        : version_(o.version), free_at_(o.free_at), used_(o.used), net_("tag lookup", o)
    {
    }
    TagFind(const TagFind&) = delete;
    TagFind& operator=(const TagFind&) = delete;

    uint64_t search(const TagQuery& q, TagHitsFn done) override;
    uint64_t songs(const std::string& key, TagSongsFn done) override;
    void cancel(uint64_t id) override;
    void app_search(const TagQuery& q);
    void app_stop();
    void set_quiet(bool q) { net_.set_quiet(q); }
    void tick(int64_t now, const HandFacts& f);
    int64_t due(int64_t now) const;
    bool kicked() const { return kick_; }
    int event_fd() const { return net_.event_fd(); }
    void drain() { net_.drain(); }
    const TagFindView& view() const { return view_; }

private:
    struct Ask {
        uint64_t id = 0;
        bool screen = false, loose = false, busy = false;
        size_t asked = 0;
        TagQuery q;
        std::string key;
        TagHitsFn hits;
        TagSongsFn songs;
    };

    uint64_t add(Ask a, bool empty);
    void end(Ask& a, TagFound s, std::vector<TagHit> hits = {}, std::vector<TagSong> songs = {});
    void finish(TagFound s, std::vector<TagHit> hits = {}, std::vector<TagSong> songs = {});
    void remove(size_t i);
    bool busy(const NetDone& d, int64_t now);
    void got(int64_t now, const NetDone& d, NetSink& sink);
    void step(int64_t now, const HandFacts& f);
    void show(TagFound s, std::vector<TagHit> hits);

    std::string version_;
    std::function<int64_t()> free_at_;
    std::function<void(int64_t)> used_;
    HandNet net_;
    std::deque<Ask> asks_;
    std::deque<std::pair<uint64_t, std::function<void()>>> ended_;
    TagFindView view_;
    uint64_t ids_ = 0, app_id_ = 0;
    int64_t sent_at_ = -1, busy_from_ = -1, again_at_ = -1;
    bool kick_ = false;
};

}
