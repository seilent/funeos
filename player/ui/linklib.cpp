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
    l.genres = genre_cache_.get(l.snap);
    std::shared_ptr<const Snapshot> snap = l.snap;
    if (snap) {
        l.album_span = [this, snap](const std::vector<uint32_t>& albums) { album_span(snap, albums); };
        l.album_deletable = [this, snap](uint32_t album) {
            if (album >= snap->albums())
                return false;
            const LibAlbum& a = snap->album(album);
            std::vector<uint32_t> tracks;
            for (uint32_t i = 0; i < a.count; i++)
                tracks.push_back(snap->album_track(a.first + i));
            return album_deletable(snap, album, tracks);
        };
    }
    return l;
}

DelWhy App::link_delete(const std::shared_ptr<const Snapshot>& snap, bool album, uint32_t index, uint32_t count,
                        uint64_t& token)
{
    DelWhy w = delete_check(lib_card_, lib_gen_);
    if (w != DelWhy::Ok)
        return w;
    if (!snap || index >= (album ? snap->albums() : snap->tracks()))
        return DelWhy::Missing;
    std::string title = snap->str(album ? snap->album(index).title : snap->track(index).title);
    return delete_run({snap, album, index, count, lib_card_, title}, DelOrigin::Link, token);
}

bool App::link_delete_done(uint64_t token, uint32_t& deleted, uint32_t& failed)
{
    for (auto it = link_dels_.begin(); it != link_dels_.end(); ++it)
        if (it->token == token) {
            deleted = it->deleted;
            failed = it->failed;
            link_dels_.erase(it);
            return true;
        }
    return false;
}

LinkResult App::link_play(std::vector<uint32_t> tracks, uint32_t start, bool shuffle, int64_t now,
                          const std::string& origin)
{
    now = step_time(now);
    if (!player_)
        return LinkResult(proto::err::busy);
    if (dac_held())
        return LinkResult(proto::err::refused, kLinkUsbDac);
    if (link_card_busy() || !player_->card_ready())
        return LinkResult(proto::err::busy, kCardUnavailable);
    idle_from_ = std::max(idle_from_, now);
    std::shared_ptr<const Snapshot> lib = player_->library();
    local_play({std::move(tracks), start, shuffle, false, origin}, [this](bool ok, int64_t at) {
        if (!ok)
            log_info("funeos: nothing to play\n");
        poll_player(at);
        queue_.sync(at);
    }, now, [this, lib] {
        if (player_->library() == lib)
            return true;
        log_info("funeos: companion play dropped, the library changed\n");
        return false;
    });
    np_.invalidate();
    return LinkResult();
}

LinkResult App::link_queue(const LinkCommand& c, const std::vector<uint32_t>* tracks, uint32_t& added, int64_t now,
                           const std::string& origin)
{
    now = step_time(now);
    namespace q = proto::val::QUEUE_CMD;
    added = 0;
    if (!player_)
        return LinkResult(proto::err::busy);
    if (link_card_busy())
        return LinkResult(proto::err::busy, kCardUnavailable);
    uint64_t cmd = c.body.u("cmd", 255);
    if (cmd != q::add && (!c.body.has("rev") || c.body.u("rev") != player_->link_queue_rev()))
        return LinkResult(proto::err::staleRev);
    idle_from_ = std::max(idle_from_, now);
    uint64_t slot = c.body.u("slot", UINT64_MAX);
    bool in = slot < player_->slots();
    switch (cmd) {
    case q::playAt: {
        if (!in)
            return LinkResult(proto::err::badValue);
        if (!player_->card_ready())
            return LinkResult(proto::err::busy, kCardUnavailable);
        uint32_t key = player_->key_at((uint32_t)slot);
        player_->supersede();
        local_play([this, key, rev = player_->queue_rev()](int64_t at) {
            if (!player_->play_entry(player_->queue_rev() == rev ? key : kNone))
                log_info("funeos: companion play at dropped, the queue changed\n");
            poll_player(at);
            queue_.sync(at);
        }, now);
        return LinkResult();
    }
    case q::remove:
        if (!in || !player_->remove_at((uint32_t)slot))
            return LinkResult(proto::err::badValue);
        break;
    case q::move:
        if (!in || c.body.u("to", UINT64_MAX) >= player_->slots() ||
            !player_->move_to((uint32_t)slot, (uint32_t)c.body.u("to")))
            return LinkResult(proto::err::badValue);
        break;
    case q::playNext:
    case q::add: {
        if (!tracks) {
            if (cmd == q::add || !in || !player_->play_next_at((uint32_t)slot))
                return LinkResult(proto::err::badValue);
            break;
        }
        if (tracks->empty())
            return LinkResult(proto::err::badValue);
        if (!player_->card_ready())
            return LinkResult(proto::err::busy, kCardUnavailable);
        int n = player_->add(*tracks, cmd == q::playNext, origin);
        if (n <= 0)
            return LinkResult(proto::err::badValue);
        added = (uint32_t)n;
        break;
    }
    case q::clear:
        player_->clear();
        break;
    default:
        return LinkResult(proto::err::badValue);
    }
    svc_fetch_ = SvcFetch();
    poll_player(now);
    queue_.sync(now);
    np_.invalidate();
    return LinkResult();
}

bool App::link_queue_item(uint32_t slot, LinkQueueItem& out) const
{
    out = LinkQueueItem();
    std::shared_ptr<const Snapshot> lib = player_ ? player_->library() : nullptr;
    uint32_t t = player_ ? player_->track_at(slot) : kNone;
    if (remote_track(t)) {
        TrackView v = player_->info(t);
        if (!v.valid)
            return false;
        out.title = v.title;
        out.album = v.album;
        out.dur_ms = v.dur_ms;
        out.artists = v.artists;
        out.mbids = v.mbids;
        if (svc_path_key(v.service, v.path, out.service_key))
            out.service = v.service;
        return true;
    }
    if (!lib || t >= lib->tracks())
        return false;
    const LibTrack& tr = lib->track(t);
    out.id = tr.id;
    out.title = lib->str(tr.title);
    if (tr.album < lib->albums())
        out.album = lib->str(lib->album(tr.album).title);
    out.dur_ms = tr.dur_ms;
    link_item_artists(*lib, t, out.artists, out.mbids);
    return true;
}

LinkResult App::link_action(const LinkCommand& c, int64_t now)
{
    now = step_time(now);
    namespace a = proto::val::ACTION_CMD;
    std::shared_ptr<const Snapshot> lib = player_ ? player_->library() : nullptr;
    uint64_t cmd = c.body.u("cmd", 255);
    if (!player_)
        return LinkResult{proto::err::busy};
    if (link_card_busy())
        return LinkResult{proto::err::busy, kCardUnavailable};
    idle_from_ = std::max(idle_from_, now);
    switch (cmd) {
    case a::rescan:
        if (!rescan_)
            return LinkResult{proto::err::busy};
        if (uint32_t n = ask_rescan(); rescan_n_ && n > rescan_n_)
            rescan_n_ = n;
        return LinkResult{};
    case a::shuffleLibrary:
        if (receiver_hold())
            return LinkResult{proto::err::refused, kLinkReceiver};
        if (dac_held())
            return LinkResult{proto::err::refused, kLinkUsbDac};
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
            np_.favorite_changed();
        return LinkResult{};
    }
    }
    return LinkResult{proto::err::badValue};
}

}
