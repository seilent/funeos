#include "app.h"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <unistd.h>

#include "../core/log.h"

namespace fd {

LinkLib App::link_lib(bool genres) const
{
    LinkLib l;
    if (!player_)
        return l;
    l.snap = player_->library();
    l.folders = hub_.folders();
    l.search = [this](const std::string& q) { return search_hits(q); };
    l.lists = shown_lists_;
    if (favs_ && favs_->ready()) {
        for (uint32_t t : favs_->list().tracks)
            if (!hearts_.moving(t))
                l.favorites.push_back(t);
        l.favorite = [h = &hearts_](uint32_t t) { return h->of(t) == Heart::Favorite; };
    }
    if (dislikes_ && dislikes_->ready())
        l.dislikes = dislikes_->list().tracks;
    l.genres = genres ? genre_cache_.get(l.snap) : genre_cache_.peek(l.snap);
    l.keys = keys_ && keys_->of(l.snap) ? keys_ : nullptr;
    l.artists = artists_ && artists_->of(l.snap) ? artists_ : nullptr;
    std::shared_ptr<const Snapshot> snap = l.snap;
    if (snap) {
        l.album_span = [this, snap](const std::vector<uint32_t>& albums) { album_span(snap, albums); };
        l.album_deletable = [this, snap](uint32_t album) {
            if (album >= snap->albums() || snap->book_album(album))
                return false;
            const LibAlbum& a = snap->album(album);
            std::vector<uint32_t> tracks;
            for (uint32_t i = 0; i < a.count; i++)
                tracks.push_back(snap->album_track(a.first + i));
            return album_deletable(snap, album, tracks);
        };
        l.book_spot = [this, snap](uint32_t album, uint32_t& chapter, uint32_t& ms) {
            return player_->library() == snap && player_->book_spot(album, chapter, ms);
        };
        l.through = [this, snap, folders = l.folders](uint32_t t, const std::string& list, bool held,
                                                       std::vector<uint32_t>& out) -> uint8_t {
            ThroughFrom f;
            f.mode = prefs().play_through;
            if (f.mode == PlayThrough::Off)
                return 0;
            f.origin = list == "favorites" ? std::string_view(kFavoritesFile)
                       : list == ":through"  ? (marks_ ? std::string_view(marks_->through()) : std::string_view())
                                             : std::string_view(list);
            f.books = books_on();
            f.track = [t] { return t; };
            f.library = [held] { return held; };
            f.list = [this] { return through_list(); };
            std::string origin;
            ThroughEnd e = through_tracks(*snap, folders.get(), f, out, origin);
            if (e == ThroughEnd::Wait)
                return proto::err::busy;
            if (e != ThroughEnd::Ready)
                out.clear();
            return 0;
        };
    }
    return l;
}

std::shared_ptr<const KeyTable> App::link_keys() const
{
    std::shared_ptr<const Snapshot> s = link_library();
    return keys_ && keys_->of(s) ? keys_ : nullptr;
}

std::shared_ptr<const AlbumArtistList> App::link_artist_list() const
{
    std::shared_ptr<const Snapshot> s = link_library();
    return artists_ && artists_->of(s) ? artists_ : nullptr;
}

bool App::link_library_artist(const std::string& name)
{
    std::shared_ptr<const Snapshot> s = link_library();
    if (!s)
        return false;
    if (row_keys_of_.lock() != s) {
        row_keys_ = keep_keys(*s);
        row_keys_of_ = s;
    }
    return std::binary_search(row_keys_.begin(), row_keys_.end(), artist_key(name));
}

LinkSlot App::link_slot(uint32_t& present) const
{
    bool fresh = present_ok_ && presents_ != present;
    present = presents_;
    if (!link_at_rest())
        return LinkSlot::None;
    if (!animating())
        return LinkSlot::Rest;
    return fresh && (saver_.visible(now_) || style_idle()) ? LinkSlot::Saver : LinkSlot::None;
}

void App::link_present(int64_t work_us, uint32_t budget_us)
{
    presents_++;
    present_ok_ = budget_us > 0 && work_us <= (int64_t)budget_us;
}

DelWhy App::link_delete(const std::shared_ptr<const Snapshot>& snap, bool album, uint32_t index, uint32_t count,
                        uint64_t& token)
{
    DelWhy w = delete_check(lib_card_, lib_gen_, snap && area_target(*snap, album, index));
    if (w != DelWhy::Ok)
        return w;
    if (!snap || index >= (album ? snap->albums() : snap->tracks()))
        return DelWhy::Missing;
    std::string title = snap->str(album ? snap->album(index).title : snap->track(index).title);
    return delete_run({snap, album, index, count, lib_card_, title}, DelOrigin::Link, token);
}

DelWhy App::link_trash(const std::shared_ptr<const Snapshot>& snap, bool album, uint32_t index, uint32_t count,
                       std::vector<uint32_t>& tracks, std::vector<std::string>& rel)
{
    DelWhy w = delete_check(lib_card_, lib_gen_, snap && area_target(*snap, album, index));
    if (w != DelWhy::Ok)
        return w;
    if (!snap || index >= (album ? snap->albums() : snap->tracks()))
        return DelWhy::Missing;
    return delete_paths({snap, album, index, count, lib_card_, std::string()}, DelOrigin::Link, tracks, rel);
}

bool App::link_bind_bonded(const std::string& device) const
{
    const BtDevice* d = link_bind_phone(device) ? bt_device(bt_, device) : nullptr;
    return d && d->bonded;
}

std::string App::link_phone_name(const std::string& device) const
{
    const BtDevice* d = bt_device(bt_, device);
    return d ? d->alias : std::string();
}

bool App::link_bind_pending(const std::string& device, int64_t now) const
{
    return !device.empty() && bind_ == device && bt_.companion_phone.empty() && now - bind_at_ < proto::svcReplyMs;
}

void App::remove_token_file(const std::string& path)
{
    for (const std::string& f : {path, path + ".tmp"})
        if (unlink(f.c_str()) != 0 && errno != ENOENT)
            fprintf(stderr, "funeos: companion token file %s not removed: %s\n", f.c_str(), strerror(errno));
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

void App::link_play_rows(PlayReq& r) const
{
    if (del_guard_.empty())
        return;
    std::vector<uint8_t> keep(r.tracks.size());
    for (size_t i = 0; i < r.tracks.size(); i++)
        keep[i] = !deleting(r.tracks[i]);
    keep_rows(r, keep);
}

LinkResult App::link_play(PlayReq r, int64_t now, uint32_t* gen)
{
    now = step_time(now);
    if (r.tracks.empty())
        return LinkResult(proto::err::badValue);
    if (!player_)
        return LinkResult(proto::err::busy);
    if (dac_held())
        return LinkResult(proto::err::refused, kLinkUsbDac);
    if (link_play_busy())
        return LinkResult(proto::err::busy, kCardUnavailable);
    idle_from_ = std::max(idle_from_, now);
    play_flush(now);
    std::shared_ptr<const Snapshot> lib = player_->library();
    uint32_t g = play_build(std::move(r));
    if (gen) {
        *gen = g;
        link_plays_.push_back({g});
    }
    local_commit(g, [this, g](bool ok, int64_t at) {
        if (!ok)
            log_info("funeos: nothing to play\n");
        else if (carry_gen_ == g)
            tracker_.arm_key(player_->key());
        poll_player(at);
        queue_.sync(at);
    }, now, [this, lib] {
        if (player_->library() == lib)
            return true;
        log_info("funeos: companion play dropped, the library changed\n");
        return false;
    });
    np_.invalidate("link_play");
    return LinkResult();
}

void App::play_carry_in(uint32_t gen, uint32_t peer, uint32_t play, PlayCarry c, bool join)
{
    PlayCarry old;
    if (carry_peer_ && link_ && tracker_.disarm(old))
        link_->carry_back(carry_peer_, carry_play_, std::move(old));
    c.key = !gen && !peer && player_ ? player_->key() : 0;
    carry_gen_ = gen;
    carry_peer_ = peer;
    carry_play_ = play;
    tracker_.arm(std::move(c), join);
}

bool App::play_carry_out(uint32_t gen, uint64_t track, PlayCarry& out)
{
    if (gen)
        return gen == carry_gen_ && tracker_.disarm(out);
    uint32_t ms = 0;
    return web_handoff(track, ms) && tracker_.carry(track, out);
}

bool App::web_handoff(uint64_t track, uint32_t& ms) const
{
    std::shared_ptr<const Snapshot> lib = player_ ? player_->library() : nullptr;
    uint32_t t = player_ ? player_->track() : kNone;
    if (!lib || phone_on() || t >= lib->tracks() || lib->track(t).id != track)
        return false;
    ms = (uint32_t)std::max<int64_t>(0, player_->position_ms());
    return true;
}

bool App::web_book_at(uint64_t track, bool live, uint32_t& ms) const
{
    std::shared_ptr<const Snapshot> lib = player_ ? player_->library() : nullptr;
    uint32_t t = lib ? link_tracks(*lib, {track})[0] : kNone;
    return t != kNone && player_->book_from(t, live, ms);
}

void App::web_spot(uint64_t track, int64_t ms, bool end, bool whole)
{
    std::shared_ptr<const Snapshot> lib = player_ ? player_->library() : nullptr;
    uint32_t t = lib ? link_tracks(*lib, {track})[0] : kNone;
    if (t != kNone)
        player_->web_spot(t, ms, end, whole);
}

bool App::link_play_done(uint32_t gen, uint32_t token, LinkResult& r)
{
    for (auto it = link_plays_.begin(); it != link_plays_.end(); ++it)
        if (it->gen == gen && it->token == token) {
            if (!it->ended)
                return false;
            r = LinkResult(it->code, it->text);
            link_plays_.erase(it);
            return true;
        }
    return false;
}

void App::link_play_drop(uint32_t gen, uint32_t token)
{
    link_plays_.erase(std::remove_if(link_plays_.begin(), link_plays_.end(),
                                     [gen, token](const LinkPlay& l) { return l.gen == gen && l.token == token; }),
                      link_plays_.end());
}

LinkResult App::link_play_service(const std::string& service, uint64_t key, int64_t now, uint32_t* token)
{
    now = step_time(now);
    if (!player_)
        return LinkResult(proto::err::busy);
    if (dac_held())
        return LinkResult(proto::err::refused, kLinkUsbDac);
    if (link_play_busy() || link_card_off())
        return LinkResult(proto::err::busy, kCardUnavailable);
    uint64_t id = svc_history_id(svc_track_path(service, key));
    const QpLists& l = qp_lists(true);
    if (std::none_of(l.history.begin(), l.history.end(), [id](const QpEntry& e) { return e.svc == id; }))
        return LinkResult(proto::err::notFound);
    std::string origin;
    uint32_t row = recent_row(id, origin);
    if (row == kNone)
        return LinkResult(proto::err::notFound);
    idle_from_ = std::max(idle_from_, now);
    play_flush(now);
    uint32_t t = 0;
    if (token) {
        if (!++play_token_)
            play_token_++;
        t = *token = play_token_;
        link_plays_.push_back({0, t});
    }
    local_play([this, row, origin, t](int64_t at) {
        if (uint32_t g = player_->building())
            play_veto(g, LinkResult(proto::err::refused, kLinkNewerPlay));
        bool ok = player_->play({row}, 0, PlayIntent::InOrder, origin);
        if (!ok)
            log_info("funeos: nothing to play\n");
        token_end(t, ok ? LinkResult()
                        : player_->card_ready() ? LinkResult(proto::err::refused, kLinkNothing)
                                                : LinkResult(proto::err::busy, kCardUnavailable));
        poll_player(at);
        queue_.sync(at);
    }, now, 0, t);
    np_.invalidate("link_play_service");
    return LinkResult();
}

namespace {

bool qp_phone(const QpEntry& e) { return e.svc && e.service.empty(); }

}

uint8_t App::link_qp_page(bool svc, LinkQpHead& h, bool full)
{
    h = LinkQpHead();
    if (!link_library())
        return proto::err::noLibrary;
    if (!marks_)
        return proto::err::busy;
    if (idx_wait_) {
        h.waiting = true;
        return 0;
    }
    const QpLists& l = qp_lists(true, full);
    h.counts[0] = (uint32_t)l.pins.size();
    const std::vector<QpEntry>& hist = svc ? l.history : l.local;
    link_qp_hist_.clear();
    for (uint32_t k = 0; k < hist.size(); k++)
        if (!qp_phone(hist[k]))
            link_qp_hist_.push_back(k);
    h.counts[1] = (uint32_t)link_qp_hist_.size();
    h.counts[2] = (uint32_t)l.fresh.size();
    h.total = h.counts[0] + h.counts[1] + h.counts[2];
    return 0;
}

void App::link_qp_item(bool svc, uint32_t i, LinkWriter& w, const KeyTable* keys, bool full) const
{
    namespace q = proto::tag::QpItem;
    namespace k = proto::val::QP_KIND;
    namespace sec = proto::val::QP_SECTION;
    const QpLists& l = full ? qp_full_ : qp_lists_;
    const std::vector<QpEntry>& hist = svc ? l.history : l.local;
    const QpEntry* e = nullptr;
    uint8_t section = sec::pins;
    if (i < l.pins.size()) {
        e = &l.pins[i];
    } else if (i - l.pins.size() < link_qp_hist_.size()) {
        uint32_t at = link_qp_hist_[i - l.pins.size()];
        e = at < hist.size() ? &hist[at] : nullptr;
        section = sec::history;
    } else if (i - l.pins.size() - link_qp_hist_.size() < l.fresh.size()) {
        e = &l.fresh[i - l.pins.size() - link_qp_hist_.size()];
        section = sec::newAlbums;
    }
    if (!e || (!e->svc && !l.snap))
        return;
    w.u8(q::section, section);
    if (e->svc) {
        w.u8(q::kind, k::service).str(q::name, e->title);
        if (!e->artist.empty())
            w.str(q::artist, e->artist);
        if (e->keyed)
            w.str(q::service, e->service).u64(q::serviceKey, e->svc_key);
        return;
    }
    LinkRow row;
    if (keys && !keys->of(l.snap))
        return;
    if (e->kind == Kind::Song)
        link_track_row(*l.snap, e->index, row, keys);
    else if (e->kind == Kind::Album)
        link_album_row(*l.snap, e->index, row, keys);
    else
        link_artist_row(*l.snap, l.artists.get(), e->index, row);
    w.u8(q::kind, e->kind == Kind::Song ? k::song : e->kind == Kind::Album ? k::album : k::artist);
    w.str(q::name, row.name).str(q::key, row.key);
    if (row.has_first)
        w.u64(q::first, row.first);
    w.u32(q::count, row.count);
    std::string artist = e->kind == Kind::Song ? row.track_artist : e->kind == Kind::Album ? row.artist : std::string();
    if (!artist.empty())
        w.str(q::artist, artist);
}

LinkResult App::link_pin(uint8_t kind, const std::string& key, bool on, bool same_snap, bool keyed, LogBy by)
{
    namespace k = proto::val::QP_KIND;
    std::shared_ptr<const Snapshot> s = link_library();
    if (!s)
        return LinkResult(proto::err::noLibrary);
    if (!marks_)
        return LinkResult(proto::err::busy);
    if (kind == k::album && !on && !same_snap)
        return LinkResult(proto::err::staleRev);
    Kind mk = kind == k::song ? Kind::Song : kind == k::album ? Kind::Album : Kind::Artist;
    uint32_t index = kNone;
    uint64_t id = 0;
    if (mk == Kind::Artist)
        index = link_artist_in(*s, link_artist_list().get(), key);
    else if (mk == Kind::Album)
        index = link_album_from(*s, link_keys().get(), key, keyed);
    else if (link_parse_id(key, id))
        index = link_tracks(*s, {id})[0];
    if (index == kNone)
        return LinkResult(proto::err::staleRev);
    uint64_t mkey = mark_key(*s, mk, index);
    if (on && !pin_room(mk, mkey))
        return LinkResult(proto::err::noSpace);
    qp_found(s.get(), mk, mkey, index);
    if (books_on() && mk == Kind::Album && s->book_album(index))
        marks_->pin_book(mkey, book_name(*s, index), on, by);
    else
        marks_->pin(mk, mkey, on, by);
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
    if (link_songs_off())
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
        link_jump((uint32_t)slot, (uint32_t)c.body.u("startMs"), c.body.u("paused") != 0, now);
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
        std::vector<uint32_t> kept = *tracks;
        drop_deleting(kept);
        if (kept.empty())
            return LinkResult(proto::err::badValue);
        if (!player_->card_ready())
            return LinkResult(proto::err::busy, kCardUnavailable);
        int n = player_->add(kept, cmd == q::playNext, origin);
        if (n <= 0)
            return LinkResult(proto::err::badValue);
        added = (uint32_t)n;
        break;
    }
    case q::clear:
        queue_clear(now);
        return LinkResult();
    default:
        return LinkResult(proto::err::badValue);
    }
    svc_fetch_ = SvcFetch();
    poll_player(now);
    queue_.sync(now);
    np_.invalidate("link_queue");
    return LinkResult();
}

void App::link_jump(uint32_t slot, uint32_t ms, bool paused, int64_t now)
{
    play_flush(now);
    uint32_t key = player_->key_at(slot);
    if (carry_gen_ == kPlayAtCarry)
        tracker_.arm_key(key);
    play_drop(kLinkQueueJump);
    player_->supersede();
    local_play([this, key, ms, paused, rev = player_->queue_rev()](int64_t at) {
        if (!player_->play_entry(player_->queue_rev() == rev ? key : kNone, ms, paused)) {
            log_info("funeos: companion play at dropped, the queue changed\n");
            PlayCarry back;
            if (carry_gen_ == kPlayAtCarry && carry_peer_ && link_ && tracker_.disarm(back))
                link_->carry_back(carry_peer_, carry_play_, std::move(back));
        }
        poll_player(at);
        queue_.sync(at);
    }, now);
}

std::vector<uint32_t> App::link_upcoming(uint32_t n) const
{
    uint32_t end = player_ ? player_->end_key() : 0;
    if (!player_ || (end && end == player_->key()))
        return {};
    std::vector<uint32_t> up = player_->queue().upcoming(n);
    for (size_t i = 0; end && i < up.size(); i++)
        if (player_->key_at(up[i]) == end)
            up.resize(i + 1);
    return up;
}

uint32_t App::link_place(uint64_t id, uint32_t key, uint32_t& slot) const
{
    std::shared_ptr<const Snapshot> lib = player_->library();
    std::vector<uint32_t> up = player_->queue().upcoming(kLinkAheadSongs);
    auto at = std::find_if(up.begin(), up.end(), [&](uint32_t s) { return player_->key_at(s) == key; });
    uint32_t t = at == up.end() ? kNone : player_->track_at(*at);
    if (!lib || t >= lib->tracks() || lib->track(t).id != id)
        return 0;
    slot = *at;
    return (uint32_t)(at - up.begin()) + 1;
}

int App::link_heart(uint32_t slot) const
{
    std::shared_ptr<const Snapshot> lib = player_ ? player_->library() : nullptr;
    uint32_t t = player_ ? player_->track_at(slot) : kNone;
    return lib && t < lib->tracks() && hearts_.ready() && link_card_mounted() ? (int)hearts_.of(t) : -1;
}

bool App::link_queue_item(uint32_t slot, LinkQueueItem& out) const
{
    out = LinkQueueItem();
    std::shared_ptr<const Snapshot> lib = player_ ? player_->library() : nullptr;
    uint32_t t = player_ ? player_->track_at(slot) : kNone;
    if (player_) {
        out.row = player_->row_at(slot);
        out.origin = player_->origin_at(slot);
    }
    if (remote_track(t)) {
        TrackView v = player_->info(t);
        if (!v.valid)
            return false;
        out.title = play_text(v.title);
        out.album = play_text(v.album);
        out.dur_ms = v.dur_ms;
        link_item_names(v.artists, v.mbids, out.artists, out.mbids);
        if (svc_path_key(v.service, v.path, out.service_key))
            out.service = v.service;
        if (v.kind == RemoteKind::Phone)
            phone_parse(v.path, out.phone_address, out.phone_file);
        return true;
    }
    if (!lib || t >= lib->tracks()) {
        out.title = player_ ? player_->missing_name(slot) : std::string();
        return !out.title.empty();
    }
    const LibTrack& tr = lib->track(t);
    out.id = tr.id;
    out.title = play_text(lib->str(tr.title));
    if (tr.album < lib->albums())
        out.album = play_text(lib->str(lib->album(tr.album).title));
    out.dur_ms = tr.dur_ms;
    out.book = books_on() && tr.kind != 0;
    link_item_artists(*lib, t, out.artists, out.mbids);
    return true;
}

bool App::link_scan_found(uint32_t& found) const
{
    if (!hub_.scan_shown())
        return false;
    found = (uint32_t)std::max(hub_.found(), 0);
    return true;
}

bool App::link_scan_any(uint32_t& found) const
{
    if (!hub_.scanning())
        return false;
    found = (uint32_t)std::max(hub_.found(), 0);
    return true;
}

bool App::link_svc_art(const std::string& id, uint64_t key, std::string& ref, bool& current) const
{
    ref.clear();
    current = false;
    if (!player_)
        return false;
    auto match = [&](const TrackView* v) {
        uint64_t k = 0;
        return v && v->valid && v->service == id && svc_path_key(v->service, v->path, k) && k == key;
    };
    uint32_t now_t = player_->track();
    const TrackView* cur = remote_track(now_t) ? player_->remote().get(now_t) : nullptr;
    if (match(cur)) {
        ref = cur->art;
        current = true;
        return !ref.empty();
    }
    for (uint32_t i = 0, n = player_->slots(); i < n; i++) {
        uint32_t t = player_->track_at(i);
        const TrackView* v = remote_track(t) ? player_->remote().get(t) : nullptr;
        if (match(v)) {
            ref = v->art;
            return !ref.empty();
        }
    }
    for (const QpLists* l : {&qp_lists_, &qp_full_}) {
        if (l == &qp_full_ && !qp_full_ok_)
            continue;
        for (const QpEntry& e : l->history)
            if (e.svc && e.keyed && e.service == id && e.svc_key == key) {
                ref = e.art;
                return !ref.empty();
            }
    }
    return false;
}

SvcArtState App::link_svc_peek(const std::string& id, const std::string& ref, SvcArtFile& out) const
{
    return svc_art_ ? svc_art_->peek(id, ref, out) : SvcArtState::Missed;
}

SvcArtState App::link_svc_want(const std::string& id, const std::string& ref, SvcArtFile& out)
{
    return svc_art_ ? svc_art_->cover(id, ref, SvcArtPrio::Now, 0, out) : SvcArtState::Missed;
}

SvcArtState App::link_svc_next(const std::string& id, const std::string& ref, SvcArtFile& out)
{
    return svc_art_ ? svc_art_->cover(id, ref, SvcArtPrio::Queue, 0, out) : SvcArtState::Missed;
}

void App::link_svc_unwant(const std::string& id, const std::string& ref)
{
    if (svc_art_)
        svc_art_->unwant(id, ref);
}

LinkResult App::link_svc_favorite(const std::string& id, uint64_t key, int want, int64_t now)
{
    now = step_time(now);
    if (!player_)
        return LinkResult(proto::err::busy);
    uint32_t t = player_->track();
    const TrackView* v = remote_track(t) ? player_->remote().get(t) : nullptr;
    uint64_t k = 0;
    if (!v || !v->valid || v->service != id || !svc_path_key(v->service, v->path, k) || k != key ||
        np_fav_.path != v->path || np_fav_.id != id || np_fav_.key != key)
        return LinkResult(proto::err::staleRev);
    if (np_fav_.state < 0)
        return LinkResult(proto::err::busy);
    if (np_fav_.state == want)
        return LinkResult();
    for (const auto& w : fav_writes_)
        if (w.second.id == id && w.second.key == key)
            return LinkResult(proto::err::busy);
    const SvcView* sv = svc_view(id);
    if (sv && sv->needs_card && !card_mounted())
        return LinkResult(proto::err::noCard, kCardUnavailable);
    if (!svc_send_)
        return LinkResult(proto::err::busy);
    idle_from_ = std::max(idle_from_, now);
    bool on = np_fav_.state != 1;
    uint32_t a = svc_send_->favorite_set(id, key, on);
    if (!a)
        return LinkResult(proto::err::busy);
    fav_writes_[a] = SvcFavWrite{id, v->path, v->title, key, on, true};
    svc_fav_show(on);
    return LinkResult();
}

void App::link_lists_current(int64_t now)
{
    if (pled_.rev() != pled_rev_)
        show_lists(now);
}

LinkResult App::link_favs_ready()
{
    if (favs_ && favs_->unreadable()) {
        if (favs_->failed())
            favs_->retry();
        return LinkResult(proto::err::busy, "favorites not readable");
    }
    if (!favs_ || !favs_->ready())
        return LinkResult(proto::err::busy, kCardUnavailable);
    return LinkResult();
}

namespace {

LinkResult list_result(ListEdit w, const char* ro)
{
    switch (w) {
    case ListEdit::Ok:
        return LinkResult();
    case ListEdit::Card:
        return LinkResult(proto::err::busy, kCardUnavailable);
    case ListEdit::ReadOnly:
        return LinkResult(proto::err::readOnly, "card read only", ro);
    case ListEdit::AreaReadOnly:
        return LinkResult(proto::err::readOnly, "internal storage read only");
    case ListEdit::FavsUnreadable:
        return LinkResult(proto::err::busy, "favorites not readable");
    case ListEdit::DislikesUnreadable:
        return LinkResult(proto::err::busy, "dislikes not readable");
    case ListEdit::Unreadable:
        return LinkResult(proto::err::busy, "playlist not readable");
    case ListEdit::FavsFull:
        return LinkResult(proto::err::tooBig, kFavsFull);
    case ListEdit::DislikesFull:
        return LinkResult(proto::err::tooBig, kDislikesFull);
    case ListEdit::Full:
        return LinkResult(proto::err::tooBig, kPlaylistFull);
    case ListEdit::NoSongs:
    case ListEdit::End:
        return LinkResult(proto::err::badValue);
    case ListEdit::Gone:
        return LinkResult(proto::err::staleRev);
    case ListEdit::Failed:
        break;
    }
    return LinkResult(proto::err::busy);
}

}

LinkResult App::link_list_edit(LinkListEdit& e, int64_t now, LogBy by)
{
    namespace op = proto::val::PL_OP;
    now = step_time(now);
    idle_from_ = std::max(idle_from_, now);
    if (e.favorites && !favs_)
        return LinkResult(proto::err::busy, kCardUnavailable);
    std::string src = e.favorites && favs_ ? favs_->list().source : e.source;
    const Playlist* shown = e.favorites ? nullptr : shown_list(src);
    e.name = e.favorites ? std::string(favs_ ? favs_->list().name : "") : shown ? shown->name : std::string();
    ListEdit w = ListEdit::Failed;
    int added = 0;
    long to = 0;
    if (e.favorites && favs_->matching() && (e.op == op::remove || e.op == op::move)) {
        std::vector<uint32_t> was = favs_->list().tracks;
        favs_finish(now);
        const std::vector<uint32_t>& l = favs_->list().tracks;
        auto at = [&](size_t row) { return std::find(l.begin(), l.end(), was[row]) - l.begin(); };
        if (e.row < was.size() && was[e.row] == e.track) {
            e.row = at(e.row);
            if (e.dest >= 0 && (size_t)e.dest < was.size())
                e.dest = at((size_t)e.dest);
        }
    }
    if (e.op == op::add || e.op == op::create)
        w = list_add(e.op == op::create ? std::string() : src, e.tracks, e.name, added, by);
    else if (e.op == op::remove || e.op == op::move)
        w = list_row(src, e.row, e.track, e.op == op::move ? e.step : 0, true, to, by, e.op == op::move ? e.dest : -1);
    else if (e.op == op::drop)
        w = list_drop(src, by);
    if (pled_.rev() != pled_rev_)
        show_lists(now);
    if (w == ListEdit::Ok && e.op == op::create && shown_lists_)
        for (const Playlist& l : shown_lists_->lists)
            if (l.name == e.name)
                e.made = l.source;
    e.added = (uint32_t)std::max(added, 0);
    e.to = (uint32_t)std::max(to, 0l);
    return list_result(w, card_ro_sub());
}

LinkResult App::web_list_drop(const std::string& source, int64_t now, LogBy by)
{
    ListEdit w = list_check(source, false);
    if (w == ListEdit::Ok && !pled_.drop(source, by, false))
        w = ListEdit::Failed;
    if (pled_.rev() != pled_rev_)
        show_lists(now);
    return list_result(w, card_ro_sub());
}

void App::web_list_gone(const std::string& source)
{
    if (player_)
        player_->clear_origin(source);
}

LinkResult App::link_list_rename(const std::string& source, const std::string& name, std::string& to, bool& moving,
                                 int64_t now, LogBy by)
{
    now = step_time(now);
    moving = false;
    switch (list_check(source)) {
    case ListEdit::Ok:
        break;
    case ListEdit::Card:
        return LinkResult(proto::err::busy, kCardUnavailable);
    case ListEdit::ReadOnly:
        return LinkResult(proto::err::readOnly, "card read only", card_ro_sub());
    case ListEdit::AreaReadOnly:
        return LinkResult(proto::err::readOnly, "internal storage read only");
    default:
        return LinkResult(proto::err::busy, "playlist not readable");
    }
    const Playlist* shown = shown_list(source);
    if (!shown)
        return LinkResult(proto::err::staleRev);
    if (name == shown->name)
        return LinkResult();
    if (pled_.renaming(source))
        return LinkResult(proto::err::busy, "rename waiting");
    std::string why = pled_.rename_refusal(shown_lists_.get(), source, name);
    if (why == "name taken")
        return LinkResult(proto::err::exists, "name taken");
    if (!why.empty())
        return LinkResult(proto::err::badValue, "name not allowed");
    idle_from_ = std::max(idle_from_, now);
    std::string id = sys_ ? sys_->card_id() : "", was = shown->name;
    std::function<std::string()> cid = sys_ ? sys_->card_cid() : nullptr;
    if (pled_.rename(shown_lists_.get(), source, name, [id, cid] { return !cid || cid() == id; }, to, by) < 0)
        return LinkResult(proto::err::busy, "playlist not readable");
    link_ren_to_ = to;
    link_ren_done_ = link_ren_ok_ = false;
    moving = true;
    repoint_list(source, to, name, now);
    return LinkResult();
}

bool App::link_renamed(const std::string& to, bool& ok)
{
    ok = false;
    if (link_ren_done_ && m3u_fold(link_ren_to_) == m3u_fold(to)) {
        ok = link_ren_ok_;
        link_ren_to_.clear();
        link_ren_done_ = link_ren_ok_ = false;
        return true;
    }
    if (pled_.renaming(to))
        return false;
    if (m3u_fold(link_ren_to_) == m3u_fold(to))
        link_ren_to_.clear();
    return true;
}

uint8_t App::link_track_info(uint64_t id, std::vector<std::string>& lines, std::vector<std::string>& keys,
                             uint32_t& path_row, uint32_t& genre_row) const
{
    std::shared_ptr<const Snapshot> s = link_library();
    if (!s)
        return proto::err::noLibrary;
    uint32_t t = link_tracks(*s, {id})[0];
    if (t == kNone)
        return proto::err::staleRev;
    int row = -1, genre = -1;
    lines = info_text(*s, t, row, &genre, &keys);
    for (std::string& l : lines)
        if (l.size() > kLinkInfoLineMax) {
            size_t n = kLinkInfoLineMax;
            while (n > 0 && ((unsigned char)l[n] & 0xC0) == 0x80)
                n--;
            l.resize(n);
        }
    path_row = row < 0 ? UINT32_MAX : (uint32_t)row;
    genre_row = genre < 0 ? UINT32_MAX : (uint32_t)genre;
    return 0;
}

LinkResult App::link_action(const LinkCommand& c, int64_t now, LogBy by)
{
    now = step_time(now);
    namespace a = proto::val::ACTION_CMD;
    std::shared_ptr<const Snapshot> lib = player_ ? player_->library() : nullptr;
    uint64_t cmd = c.body.u("cmd", 255);
    if (!player_)
        return LinkResult{proto::err::busy};
    if (cmd == a::rescan ? link_card_busy() : link_songs_off())
        return LinkResult{proto::err::busy, kCardUnavailable};
    idle_from_ = std::max(idle_from_, now);
    switch (cmd) {
    case a::rescan:
        if (!rescan_)
            return LinkResult{proto::err::busy};
        if (uint32_t n = ask_rescan(); n > rescan_n_)
            rescan_n_ = n;
        return LinkResult{};
    case a::shuffleLibrary:
        if (receiver_sole())
            return LinkResult{proto::err::refused, kLinkReceiver};
        if (dac_held())
            return LinkResult{proto::err::refused, kLinkUsbDac};
        if (!lib || !lib->music_tracks())
            return LinkResult{proto::err::noLibrary};
        if (!player_->card_ready())
            return LinkResult{proto::err::busy, kCardUnavailable};
        play_flush(now);
        shuffle_library(now, false);
        return LinkResult{};
    case a::favorite:
    case a::heart: {
        if (!c.body.has("track") ||
            (cmd == a::heart && (!c.body.has("heart") || c.body.u("heart") > proto::val::HEART::disliked)))
            return LinkResult{proto::err::badValue};
        if (!lib)
            return LinkResult{proto::err::noLibrary};
        uint32_t t = link_tracks(*lib, {c.body.u("track")})[0];
        if (t == kNone)
            return LinkResult{proto::err::staleRev};
        if (books_on() && lib->track(t).kind)
            return LinkResult{proto::err::refused};
        if (!favs_)
            return LinkResult{proto::err::busy};
        Heart to = cmd == a::heart                      ? (Heart)c.body.u("heart")
                   : hearts_.of(t) == Heart::Favorite ? Heart::None
                                                      : Heart::Favorite;
        return list_result(set_heart(t, to, by), card_ro_sub());
    }
    }
    return LinkResult{proto::err::badValue};
}

}
