#include "app.h"

#include <algorithm>

#include "../core/log.h"

namespace fd {

LinkLib App::link_lib() const
{
    LinkLib l;
    if (!player_)
        return l;
    l.snap = player_->library();
    l.folders = hub_.folders();
    l.search = [this](const std::string& q) { return search_hits(q); };
    l.lists = shown_lists_;
    if (favs_ && favs_->ready())
        l.favorites = favs_->list().tracks;
    return l;
}

uint8_t App::link_play(std::vector<uint32_t> tracks, uint32_t start, bool shuffle, int64_t now)
{
    if (!player_ || storage_ || !player_->card_ready())
        return proto::err::busy;
    idle_from_ = std::max(idle_from_, now);
    std::shared_ptr<const Snapshot> lib = player_->library();
    local_play([this, lib, tracks = std::move(tracks), start, shuffle](int64_t at) {
        if (player_->library() != lib) {
            log_info("funeos: companion play dropped, the library changed\n");
            return;
        }
        if (!player_->play(tracks, start, shuffle))
            log_info("funeos: nothing to play\n");
        poll_player(at);
        queue_.sync(at);
    }, now);
    np_.invalidate();
    return 0;
}

uint8_t App::link_queue(const LinkCommand& c, int64_t now)
{
    namespace q = proto::val::QUEUE_CMD;
    if (!player_ || storage_)
        return proto::err::busy;
    if (!c.body.has("rev") || c.body.u("rev") != player_->queue_rev())
        return proto::err::staleRev;
    idle_from_ = std::max(idle_from_, now);
    uint64_t slot = c.body.u("slot", UINT64_MAX);
    bool in = slot < player_->slots();
    switch (c.body.u("cmd", 255)) {
    case q::playAt:
        if (!in)
            return proto::err::badValue;
        if (!player_->card_ready())
            return proto::err::busy;
        local_play([this, slot, rev = player_->queue_rev()](int64_t at) {
            if (player_->queue_rev() != rev) {
                log_info("funeos: companion play at dropped, the queue changed\n");
                return;
            }
            player_->play_at((uint32_t)slot);
            poll_player(at);
            queue_.sync(at);
        }, now);
        return 0;
    case q::remove:
        if (!in || !player_->remove_at((uint32_t)slot))
            return proto::err::badValue;
        break;
    case q::move:
        if (!in || c.body.u("to", UINT64_MAX) >= player_->slots() ||
            !player_->move_to((uint32_t)slot, (uint32_t)c.body.u("to")))
            return proto::err::badValue;
        break;
    case q::playNext: {
        std::vector<const LinkField*> ids = c.body.all("track");
        if (ids.empty()) {
            if (!in || !player_->play_next_at((uint32_t)slot))
                return proto::err::badValue;
            break;
        }
        std::shared_ptr<const Snapshot> lib = player_->library();
        if (!lib)
            return proto::err::noLibrary;
        if (ids.size() > (size_t)proto::playMaxTracks)
            return proto::err::tooBig;
        std::vector<uint64_t> want;
        for (const LinkField* f : ids)
            want.push_back(f->u);
        std::vector<uint32_t> tracks = link_tracks(*lib, want);
        if (std::find(tracks.begin(), tracks.end(), kNone) != tracks.end())
            return proto::err::staleRev;
        if (player_->add(tracks, true) <= 0)
            return proto::err::badValue;
        break;
    }
    case q::clear:
        player_->clear();
        break;
    default:
        return proto::err::badValue;
    }
    poll_player(now);
    queue_.sync(now);
    np_.invalidate();
    return 0;
}

bool App::link_queue_item(uint32_t slot, LinkQueueItem& out) const
{
    out = LinkQueueItem();
    std::shared_ptr<const Snapshot> lib = player_ ? player_->library() : nullptr;
    uint32_t t = player_ ? player_->track_at(slot) : kNone;
    if (!lib || t >= lib->tracks())
        return false;
    const LibTrack& tr = lib->track(t);
    out.id = tr.id;
    out.title = lib->str(tr.title);
    if (tr.album < lib->albums())
        out.album = lib->str(lib->album(tr.album).title);
    out.dur_ms = tr.dur_ms;
    std::vector<std::string> names, ids;
    link_artists(*lib, t, names, ids);
    for (size_t i = 0; i < names.size() && out.artists.size() < kLinkQueueArtists; i++) {
        if (names[i].size() > kLinkNameMax)
            continue;
        out.artists.push_back(names[i]);
        if (!ids.empty())
            out.mbids.push_back(ids[i]);
    }
    return true;
}

LinkResult App::link_action(const LinkCommand& c, int64_t now)
{
    namespace a = proto::val::ACTION_CMD;
    std::shared_ptr<const Snapshot> lib = player_ ? player_->library() : nullptr;
    uint64_t cmd = c.body.u("cmd", 255);
    if (!player_ || storage_)
        return LinkResult{proto::err::busy, storage_ && cmd == a::favorite ? kCardUnavailable : nullptr};
    idle_from_ = std::max(idle_from_, now);
    switch (cmd) {
    case a::rescan:
        if (!rescan_)
            return LinkResult{proto::err::busy};
        rescan_();
        return LinkResult{};
    case a::shuffleLibrary:
        if (!lib || !lib->tracks())
            return LinkResult{proto::err::noLibrary};
        if (!player_->card_ready())
            return LinkResult{proto::err::busy, kCardUnavailable};
        shuffle_library(now);
        return LinkResult{};
    case a::favorite: {
        if (!c.body.has("track"))
            return LinkResult{proto::err::badValue};
        if (!lib)
            return LinkResult{proto::err::noLibrary};
        uint32_t t = link_tracks(*lib, {c.body.u("track")})[0];
        if (t == kNone)
            return LinkResult{proto::err::staleRev};
        if (!favs_)
            return LinkResult{proto::err::busy};
        if (sys_ && !sys_->mounted())
            return LinkResult{proto::err::busy, kCardUnavailable};
        if (favs_->failed()) {
            favs_->retry();
            return LinkResult{proto::err::busy, kFavsUnreadable};
        }
        bool on = false;
        if (!favs_->toggle(t, on))
            return LinkResult{proto::err::busy, kCardUnavailable};
        if (t == np_.shown_track())
            np_.favorite_changed(now);
        return LinkResult{};
    }
    }
    return LinkResult{proto::err::badValue};
}

}
