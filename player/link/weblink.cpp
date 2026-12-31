#include <algorithm>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <unistd.h>

#include "../board/board.h"
#include "../core/log.h"
#include "../core/logevent.h"
#include "../ui/app.h"
#include "../lib/playlists.h"
#include "../lib/tags.h"
#include "../sys/mtp.h"
#include "../ui/webmodel.h"
#include "../web/cardfs.h"
#include "../web/upload.h"
#include "../web/host.h"
#include "webop.h"
#include "server.h"

namespace fd {

namespace {

const uint8_t kBase25519[32] = {9};
constexpr int64_t kMovesRetryMs = 5000, kQuietLookMs = 500, kWebFileStallMs = 60000,
                  kWebPhotoStallMs = 10000;
constexpr const char* kWebFileMime = "application/octet-stream";
constexpr const char* kWebPhotoMime = "image/jpeg";

bool follow_failed(const WebCardJob& job) { return job.code == proto::err::busy || job.code == proto::err::noCard; }

uint32_t pairs(const std::vector<M3uMove>& v)
{
    return (uint32_t)std::count_if(v.begin(), v.end(), [](const M3uMove& m) { return !m.from.empty(); });
}

std::string bytes_of(const void* p, size_t n) { return std::string((const char*)p, n); }

template <class A> bool take(const LinkCommand& c, const char* field, A& out)
{
    const LinkField* f = c.body.get(field);
    if (!f || f->s.size() != out.size())
        return false;
    memcpy(out.data(), f->s.data(), out.size());
    return true;
}

std::string boot_le(uint64_t v)
{
    std::string s;
    for (int i = 0; i < 8; i++)
        s.push_back((char)(v >> (8 * i)));
    return s;
}

LinkWriter op_body(uint32_t done, uint32_t failed, const std::vector<std::string>& paths,
                   const std::vector<uint8_t>& whys, uint32_t dropped, uint32_t lists)
{
    namespace t = proto::tag::CARD_OP_reply;
    LinkWriter w;
    w.u32(t::done, done).u32(t::failed, failed);
    size_t used = w.size(), n = 0;
    for (; n < paths.size() && n < whys.size(); n++) {
        size_t more = paths[n].size() + 2 * proto::tlvHeaderBytes + 1;
        if (used + more + 2 * (proto::tlvHeaderBytes + 4) > (size_t)proto::maxPayload)
            break;
        used += more;
    }
    for (size_t i = 0; i < n; i++)
        w.str(t::failedPath, paths[i]);
    for (size_t i = 0; i < n; i++)
        w.u8(t::failedWhy, whys[i]);
    w.u32(t::dropped, dropped).u32(t::lists, lists);
    return w;
}

const char* web_mime(uint8_t codec)
{
    switch ((Codec)codec) {
    case Codec::Mp3:
        return "audio/mpeg";
    case Codec::Flac:
        return "audio/flac";
    case Codec::Aac:
        return "audio/mp4; codecs=\"mp4a.40.2\"";
    case Codec::Alac:
        return "audio/mp4; codecs=\"alac\"";
    case Codec::Wav:
        return "audio/wav";
    case Codec::Aiff:
        return "audio/aiff";
    case Codec::Caf:
        return "audio/x-caf";
    case Codec::Opus:
        return "audio/ogg; codecs=\"opus\"";
    case Codec::Vorbis:
        return "audio/ogg; codecs=\"vorbis\"";
    default:
        return nullptr;
    }
}

uint64_t web_want(const WebPlay& w, const PlayEntry& e)
{
    uint64_t own = e.played_ms > w.carried_heard ? e.played_ms - w.carried_heard : 0;
    return w.file_ms ? w.size * own / w.file_ms : w.size;
}

}

void LinkServer::set_web(WebAuth* w)
{
    web_ = w;
    uint64_t bit = 1ull << proto::feature::web;
    hello_.features = w ? hello_.features | bit : hello_.features & ~bit;
}

void LinkServer::set_cards(WebCards* c)
{
    cards_ = c;
    app_.set_streamed([this](bool area) {
        std::vector<std::string> out = store(area) ? store(area)->streamed() : std::vector<std::string>();
        for (const WebWait& w : web_waits_)
            if (web_area(w.play.rel) == area)
                out.push_back(w.play.rel);
        return out;
    });
    app_.set_web_spots([this] {
        int64_t boot = clock_().boot;
        for (WebPlay& w : plays_)
            web_spot(w, w.pos_ms + (w.playing ? std::min<int64_t>(boot - w.seen, proto::webSampleMs) : 0), false);
    });
    store_[0].drain_due = false;
    uint64_t bit = 1ull << proto::feature::cardFiles;
    hello_.features = c ? hello_.features | bit : hello_.features & ~bit;
}

void LinkServer::web_open(Peer& p)
{
    if (web_ && !web_->ready())
        p.s->close("store");
    else if (web_ && !web_->random(p.web->nonce.data(), p.web->nonce.size()))
        p.s->close("random");
}

void LinkServer::web_hello(Peer& p, LinkHello& reply)
{
    if (!web_ || !p.web)
        return;
    reply.web_nonce = bytes_of(p.web->nonce.data(), p.web->nonce.size());
    reply.web_id = bytes_of(web_->id().data(), web_->id().size());
    reply.web_account = web_->account() != nullptr;
    reply.web_usb_setup = web_usb_open(p);
    reply.logs = logs_offered();
    reply.web_internal = area_ != nullptr;
    reply.web_no_net = !board::kHasWifi;
    reply.web_sync = app_.link_sync_web();
}

bool LinkServer::web_command(Peer& p, LinkCommand& c, int64_t now)
{
    namespace m = proto::msg;
    if (!web_)
        return false;
    switch (c.type) {
    case m::WEB_PAIR_BEGIN:
        web_pair_begin(p, c, now);
        return true;
    case m::WEB_PAIR_END:
        web_pair_end(p, c, now);
        return true;
    case m::WEB_AUTH:
        web_auth(p, c, now);
        return true;
    case m::WEB_ACCOUNT:
        web_account(p, c, now);
        return true;
    case m::WEB_LOGIN_INFO:
        web_login_info(p, c, now);
        return true;
    case m::WEB_LOGIN_BEGIN:
        web_login_begin(p, c, now);
        return true;
    case m::WEB_LOGIN_END:
        web_login_end(p, c, now);
        return true;
    case m::CARD_LIST:
    case m::STORAGE_GET:
    case m::CARD_OP:
    case m::CARD_PLAN:
    case m::TRASH_LIST:
    case m::DEV_NAME:
        return card_command(p, c, now);
    case m::CARD_PUT:
    case m::CARD_DATA:
    case m::CARD_MARK:
    case m::CARD_END:
        return upload_command(p, c, now);
    case m::WEB_PLAY:
        web_play(p, c, now);
        return true;
    case m::WEB_PLAYED:
        web_played(p, c);
        return true;
    case m::WEB_PLAY_END:
        web_play_end(p, c);
        return true;
    case m::WEB_SCROB_GET:
        scrob_get(p, c, now);
        return true;
    case m::WEB_SCROB_LASTFM:
        scrob_lastfm(p, c, now);
        return true;
    case m::WEB_SCROB_LB:
        scrob_lb(p, c, now);
        return true;
    case m::WEB_SCROB_OUT:
        scrob_out(p, c, now);
        return true;
    case m::SYNC_INFO:
        sync_info(p, c, now);
        return true;
    case m::SYNC_CFG:
        sync_cfg(p, c, now);
        return true;
    case m::SYNC_RUN:
        sync_run(p, c, now);
        return true;
    case m::ADDR_OP:
        addr_op(p, c, now);
        return true;
    case m::CARD_GET:
        card_get(p, c, now);
        return true;
    case m::PHOTO_GET:
        photo_get(p, c, now);
        return true;
    case m::TAG_GET:
        tag_get(p, c, now);
        return true;
    case m::TAG_SET:
        tag_set(p, c, now);
        return true;
    case m::TAG_FIND:
        tag_find(p, c, now);
        return true;
    case m::TAG_SONGS:
        tag_list(p, c, now);
        return true;
    default:
        return false;
    }
}

void LinkServer::web_page(bool open)
{
    if (open == page_ && !open)
        return;
    page_ = open;
    if (!open && logs_.web)
        logs_end("the page left", clock_().mono);
    if (!cards_)
        return;
    if (open) {
        for (bool area : {false, true}) {
            if (store(area))
                store(area)->page_open();
            store_[area].prep_due = true;
            store_[area].sum_for.reset();
        }
        told_.clear();
        data_low_ = trashed_ = false;
        return;
    }
    end_plays([](const WebPlay&) { return true; }, "the page left");
    file_end(file_, "the page left");
    file_end(photo_, "the page left");
    run_end();
    map_gen_ = 0;
    for (bool area : {false, true}) {
        store_[area].prep_due = false;
        if (store(area))
            store(area)->page_close();
    }
}

std::string LinkServer::web_label(const Peer& p) const
{
    if (!p.web)
        return std::string();
    if (!p.web->label.empty())
        return p.web->label;
    WebToken* t = web_ && p.web->token ? web_->token(p.web->token) : nullptr;
    return t ? t->label : std::string();
}

void LinkServer::web_closed(const Peer& p, int64_t now)
{
    end_plays([&](const WebPlay& w) { return w.gen == p.gen; }, "its session closed");
    for (WebFile* f : {&file_, &photo_})
        if (f->gen == p.gen)
            file_end(*f, "its session closed");
    tag_closed(p.gen);
    if (!cards_)
        return;
    cards_->forget(p.gen);
    if (area_)
        area_->forget(p.gen);
    if (up_ && up_->gen == p.gen)
        up_end(proto::val::ABORT_CODE::busy, "", "session", now);
    up_gone_.erase(p.gen);
    up_waits_.erase(p.gen);
    quiet_waits_.erase(p.gen);
}

void LinkServer::web_play(Peer& p, LinkCommand& c, int64_t now)
{
    auto fail = [&](uint8_t code, const char* text) { p.s->fail(c, code, text, now); };
    const char* text = nullptr;
    if (!cards_ || !streams_)
        return fail(proto::err::busy, "no helper");
    if (!c.body.has("track") || !c.body.has("snapRev"))
        return fail(proto::err::badValue, "refused");
    if (std::count_if(web_waits_.begin(), web_waits_.end(), [&](const WebWait& x) { return x.gen == p.gen; }) +
            std::count_if(web_swept_.begin(), web_swept_.end(), [&](const WebSwept& x) { return x.gen == p.gen; }) >=
        proto::webStreamsMax + 2)
        return fail(proto::err::busy, "too many plays");
    std::shared_ptr<const Snapshot> s = app_.link_library();
    if (!s)
        return fail(proto::err::noLibrary, "no library");
    if (c.body.u("snapRev") != snap_rev())
        return fail(proto::err::staleRev, "library changed");
    uint32_t t = link_tracks(*s, {c.body.u("track")})[0];
    if (t == kNone)
        return fail(proto::err::notFound, "not found");
    const LibTrack& tr = s->track(t);
    const char* mime = web_mime(tr.codec);
    if (!mime)
        return fail(proto::err::badValue, "not playable");
    PathRec rec;
    bool read = read_path_rec(s->paths_fd(), tr.path, rec);
    rec.path.insert(0, s->prefix());
    bool area = read && web_area(rec.path);
    if (uint8_t e = card_gate(text, area))
        return fail(e, text);
    if (!read || !store(area))
        return fail(proto::err::notFound, "not found");
    if (app_.tag_writing(t))
        return fail(proto::err::busy, "tags");
    WebWait w;
    WebPlay& pl = w.play;
    pl.stream.assign((size_t)proto::webStreamIdBytes, '\0');
    if (!web_->random(&pl.stream[0], pl.stream.size()))
        return fail(proto::err::busy, "random");
    auto other = [&](const auto& x) { return x.gen != p.gen; };
    if (c.body.u("unasked")) {
        if (app_.dap_audible())
            return fail(proto::err::busy, "playing");
        int64_t boot = clock_().boot;
        if (std::any_of(web_waits_.begin(), web_waits_.end(), other) ||
            std::any_of(plays_.begin(), plays_.end(), [&](const WebPlay& x) { return other(x) && web_live(x, boot); }))
            return fail(proto::err::busy, "another browser");
    }
    LinkResult g = app_.web_play_gate(w.paused);
    if (g.code)
        return fail(g.code, g.text);
    w.handoff = c.body.u("handoff") != 0;
    pl.book = tr.kind != 0;
    pl.whole = pl.book && c.body.u("book") != 0;
    for (const WebPlay& x : plays_)
        if (Peer* q = other(x) ? peer(x.gen) : nullptr; q && q->s->open() && !q->s->ending()) {
            LinkWriter e;
            e.u32(proto::tag::WEB_PLAY_END::playId, x.id);
            q->s->push(proto::msg::WEB_PLAY_END, e, now);
        }
    end_plays(other, "another session plays");
    w.at = w.handoff && (pl.whole ? app_.web_book_at(tr.id, w.paused, w.handoff_ms) : app_.web_handoff(tr.id, w.handoff_ms));
    auto own = [&](const auto& x) { return x.gen == p.gen; };
    int64_t held = std::count_if(plays_.begin(), plays_.end(), own);
    int64_t mine = std::count_if(web_waits_.begin(), web_waits_.end(), own);
    for (size_t i = 0; i < web_waits_.size();) {
        WebWait& x = web_waits_[i];
        bool same = own(x);
        if (same && held + mine < proto::webStreamsMax) {
            i++;
            continue;
        }
        const char* why = same ? "a newer play" : "another browser";
        mine -= same;
        {
            std::lock_guard<std::mutex> l(x.job->mu);
            x.job->cancel = true;
        }
        Peer* q = peer(x.gen);
        if (q && q->web && q->s->open() && !q->s->ending())
            q->s->fail(x.c, proto::err::busy, why, now);
        log_info("funeos: web play %u superseded, %s\n", x.play.id, why);
        w.paused = w.paused || x.paused;
        web_swept_.push_back({x.gen, x.job, x.play.rel});
        web_waits_.erase(web_waits_.begin() + (long)i);
    }
    if (!++play_ids_)
        ++play_ids_;
    pl.gen = p.gen;
    pl.id = play_ids_;
    pl.play_gen = app_.audible_gen();
    pl.rel = rec.path;
    pl.mime = mime;
    pl.track = tr.id;
    pl.dur_ms = tr.dur_ms;
    pl.file_ms = tr.dur_ms;
    pl.cover = (Codec)tr.codec == Codec::Alac ? tr.art_len : 0;
    pl.channels = tr.channels;
    if (c.body.has("after")) {
        uint32_t before = link_tracks(*s, {c.body.u("after")})[0];
        pl.continues = before != kNone && app_.web_continues(*s, before, t);
    }
    pl.gain_track = replay_gain(tr, ReplayGain::Track);
    pl.gain_album = replay_gain(tr, ReplayGain::Album);
    pl.untagged = tr.track_gain == kNoGain && tr.album_gain == kNoGain;
    if (pl.untagged) {
        pl.gain_track = pl.gain_album = app_.web_level_gain(tr);
        pl.ref_track = pl.ref_album = app_.web_tube_ref(tr);
    }
    if (tr.track_gain != kNoGain)
        pl.ref_track = tr.track_gain;
    if (tr.album_gain != kNoGain)
        pl.ref_album = tr.album_gain;
    if (track_sub(tr)) {
        pl.begin_ms = tr.begin_ms;
        pl.end_ms = tr.begin_ms + tr.dur_ms;
        for (uint32_t i = 0; i < s->tracks(); i++)
            if (s->track(i).path == tr.path)
                pl.file_ms = std::max<uint64_t>(pl.file_ms, (uint64_t)s->track(i).begin_ms + s->track(i).dur_ms);
    }
    if (pl.book || !link_play_entry(*s, t, pl.text))
        pl.text.track = 0;
    pl.song = link_play_song(*s, t);
    pl.song.from = PlayFrom::Browser;
    w.gen = p.gen;
    w.holds = cards_->holds();
    w.c = c;
    w.c.body = LinkBody();
    w.job = store(area)->open_stream(pl.rel);
    log_info("funeos: web play %u for session %u queued%s\n", pl.id, p.gen,
             w.paused ? ", the card player paused" : "");
    web_waits_.push_back(std::move(w));
    c.deferred = true;
}

void LinkServer::web_waits(int64_t now)
{
    namespace t = proto::tag::WEB_PLAY_reply;
    auto unpaused = [&](const WebWait& d, bool moved) {
        if (!d.paused || moved)
            return;
        if (!web_waits_.empty())
            web_waits_.back().paused = true;
        else if (plays_.empty() && !up_ && !run_.open)
            app_.web_play_resume("web play failed");
    };
    for (size_t i = 0; i < web_swept_.size();) {
        WebSwept& x = web_swept_[i];
        if (!x.job->ready()) {
            i++;
            continue;
        }
        if (x.job->fd >= 0)
            store(web_area(x.rel))->close_stream(x.job->fd, x.rel);
        web_swept_.erase(web_swept_.begin() + (long)i);
    }
    for (size_t i = 0; i < web_waits_.size();) {
        if (!web_waits_[i].job->ready()) {
            i++;
            continue;
        }
        WebWait d = std::move(web_waits_[i]);
        web_waits_.erase(web_waits_.begin() + (long)i);
        Peer* p = peer(d.gen);
        bool live = p && p->web && p->s->open() && !p->s->ending(), moved = app_.audible_gen() != d.play.play_gen;
        WebOpenJob& job = *d.job;
        const char* why = job.code ? nullptr
                          : !live ? "its session closed"
                          : !p->s->owes(d.c) ? "its reply deadline"
                          : moved ? "playing"
                          : cards_->holds() != d.holds ? "hold"
                                                       : nullptr;
        if (job.code || why) {
            if (job.fd >= 0)
                store(web_area(d.play.rel))->close_stream(job.fd, d.play.rel);
            if (why)
                log_info("funeos: web play %u closed before its reply, %s\n", d.play.id, why);
            else
                log_info("funeos: web play %u not opened: %s\n", d.play.id, job.text.c_str());
            if (live)
                p->s->fail(d.c, why ? proto::err::busy : job.code, why ? std::string(why) : job.text, now);
            unpaused(d, moved);
            continue;
        }
        auto held = [&](const WebPlay& x) { return x.gen == d.gen; };
        while (std::count_if(plays_.begin(), plays_.end(), held) >= proto::webStreamsMax) {
            uint32_t old = std::find_if(plays_.begin(), plays_.end(), held)->id;
            end_plays([&](const WebPlay& x) { return held(x) && x.id == old; }, "a newer play");
        }
        if (!streams_ || !streams_->stream_open(d.play.stream, job.fd, job.size, p->web->ip, d.play.mime)) {
            store(web_area(d.play.rel))->close_stream(job.fd, d.play.rel);
            p->s->fail(d.c, proto::err::busy, "stopped", now);
            unpaused(d, moved);
            continue;
        }
        store(web_area(d.play.rel))->close_fd(job.fd);
        job.fd = -1;
        d.play.size = job.size > d.play.cover ? job.size - d.play.cover : job.size;
        LinkWriter r;
        r.bytes(t::stream, d.play.stream.data(), d.play.stream.size())
            .str(t::mime, d.play.mime)
            .u64(t::size, job.size)
            .u32(t::playId, d.play.id)
            .u32(t::durationMs, d.play.dur_ms);
        if (d.play.end_ms)
            r.u32(t::beginMs, d.play.begin_ms).u32(t::endMs, d.play.end_ms);
        if (d.play.gain_track)
            r.i32(t::gainTrack, d.play.gain_track);
        if (d.play.gain_album)
            r.i32(t::gainAlbum, d.play.gain_album);
        if (d.at)
            r.u32(t::handoffMs, d.handoff_ms);
        if (d.play.untagged)
            r.flag(t::untagged, true);
        if (d.play.channels)
            r.u8(t::channels, d.play.channels);
        if (d.play.ref_track)
            r.i32(t::refTrack, *d.play.ref_track);
        if (d.play.ref_album)
            r.i32(t::refAlbum, *d.play.ref_album);
        if (d.play.continues)
            r.flag(t::continues, true);
        PlayCarry carry;
        d.play.handoff = d.handoff;
        if (d.handoff && app_.play_carry_out(0, d.play.track, carry)) {
            d.play.carried = carry.played;
            d.play.carried_heard = carry.heard;
            carry.key = d.play.id;
            d.play.tracker.arm(std::move(carry), false);
            log_info("funeos: web play %u takes the card player's play log\n", d.play.id);
        }
        log_info("funeos: web play %u streams to session %u, %llu bytes\n", d.play.id, d.gen,
                 (unsigned long long)job.size);
        plays_.push_back(std::move(d.play));
        p->s->reply(d.c, r, now);
    }
}

void LinkServer::web_played(Peer& p, const LinkCommand& c)
{
    uint32_t id = (uint32_t)c.body.u("playId");
    auto it =
        std::find_if(plays_.begin(), plays_.end(), [&](const WebPlay& w) { return w.gen == p.gen && w.id == id; });
    if (it == plays_.end()) {
        log_info("funeos: web played sample for play %u of session %u with no stream, dropped\n", id, p.gen);
        return;
    }
    WebPlay& w = *it;
    PlaySample s;
    s.boot_ms = clock_().boot;
    s.key = w.id;
    s.track = w.track;
    s.pos_ms = (int64_t)c.body.u("positionMs");
    s.dur_ms = w.dur_ms;
    s.playing = c.body.u("playing") != 0;
    s.seek = c.body.u("seek") != 0;
    bool turned = s.playing != w.playing;
    w.playing = s.playing;
    w.seen = s.boot_ms;
    w.pos_ms = s.pos_ms;
    w.samples++;
    if (c.body.has("shuffle"))
        w.shuffle = c.body.u("shuffle") != 0;
    if (c.body.has("repeat") && c.body.u("repeat") <= proto::val::REPEAT::one)
        w.repeat = c.body.u("repeat") != proto::val::REPEAT::off;
    if (c.body.has("volumePct") && c.body.u("volumePct") <= 100)
        w.volume = (int)c.body.u("volumePct");
    if (w.seek_to >= 0 && (s.seek || --w.seek_left <= 0))
        w.seek_to = -1;
    if (w.frozen)
        return;
    w.heard = w.heard || s.playing;
    if (s.playing && heard_play_ != w.id) {
        for (WebPlay& o : plays_)
            if (o.gen == w.gen && o.playing)
                web_spot(o, o.dur_ms, true);
        heard_play_ = w.id;
    }
    if (turned || s.seek || s.boot_ms - w.spot_at >= kWebSpotMs)
        web_spot(w, w.pos_ms, false);
    for (WebPlay& o : plays_)
        if (s.playing && &o != &w && o.gen == w.gen && o.playing && !o.frozen) {
            PlaySample q;
            q.boot_ms = s.boot_ms;
            q.key = o.id;
            q.track = o.track;
            q.pos_ms = o.pos_ms;
            q.dur_ms = o.dur_ms;
            o.playing = false;
            o.tracker.sample(q);
        }
    w.tracker.sample(s);
    if (w.tracker.need_song())
        w.tracker.set_song(w.song);
    web_heard(w);
    if (w.size && w.file_ms)
        log_info("funeos: web play %u lead %lld ms, %llu of %llu bytes served\n", w.id,
                 (long long)((int64_t)(w.served * w.file_ms / w.size) - (int64_t)w.begin_ms - s.pos_ms),
                 (unsigned long long)w.served, (unsigned long long)w.size);
    if (w.tracker.need_text())
        w.tracker.text() = w.text;
    for (PlayEntry& e : w.tracker.take()) {
        if (!e.track) {
            log_info("funeos: browser play past the rule with no artist tag, not logged\n");
            continue;
        }
        e.web = true;
        w.owed.push_back(e);
    }
    web_owed(w);
}

void LinkServer::web_spot(WebPlay& w, int64_t ms, bool end)
{
    bool over = end && w.dur_ms && ms + kWebEndMs >= w.dur_ms;
    if (!w.book || w.frozen || w.id != heard_play_ || (!over && w.spot_ms == ms))
        return;
    w.spot_at = clock_().boot;
    w.spot_ms = ms;
    app_.web_spot(w.track, ms, over, w.whole);
}

void LinkServer::web_heard(WebPlay& w)
{
    for (const PlayHeard& h : w.tracker.take_heard())
        app_.listen(h, clock_().boot);
}

void LinkServer::web_heard_all()
{
    for (WebPlay& w : plays_) {
        w.tracker.close();
        web_heard(w);
    }
}

void LinkServer::web_owed(WebPlay& w)
{
    for (size_t i = 0; i < w.owed.size();) {
        if (w.served * 2 < web_want(w, w.owed[i])) {
            i++;
            continue;
        }
        app_.web_play_log(w.owed[i], clock_().boot);
        w.owed.erase(w.owed.begin() + (long)i);
    }
}

void LinkServer::web_play_end(Peer& p, const LinkCommand& c)
{
    uint32_t id = (uint32_t)c.body.u("playId");
    end_plays([&](const WebPlay& w) { return w.gen == p.gen && w.id == id; }, "its end");
}

void LinkServer::end_plays(const std::function<bool(const WebPlay&)>& which, const char* why, bool tell)
{
    for (size_t i = 0; i < plays_.size();) {
        if (!which(plays_[i])) {
            i++;
            continue;
        }
        WebPlay w = std::move(plays_[i]);
        plays_.erase(plays_.begin() + (long)i);
        log_info("funeos: web play %u of session %u closed, %s\n", w.id, w.gen, why);
        PlayCarry back;
        uint32_t ms = 0;
        bool back_ok = !w.heard || app_.audible_gen() != w.play_gen;
        if (w.handoff && !w.frozen && back_ok && app_.web_handoff(w.track, ms) && web_carry(w, back)) {
            log_info("funeos: web play %u hands its play log back to the card player\n", w.id);
            app_.play_carry_in(0, 0, 0, std::move(back), true);
        }
        web_spot(w, w.pos_ms, true);
        w.tracker.close();
        web_heard(w);
        for (const PlayEntry& e : w.owed)
            log_info("funeos: browser play past the rule with %llu of %llu bytes served, not logged\n",
                     (unsigned long long)w.served, (unsigned long long)web_want(w, e));
        if (tell && streams_)
            streams_->stream_end(w.stream);
        if (cards_)
            store(web_area(w.rel))->unstream(w.rel);
    }
}

void LinkServer::web_served(const std::string& id, uint64_t bytes)
{
    for (WebPlay& w : plays_)
        if (w.stream == id) {
            w.served = std::max(w.served, std::min(bytes, w.size));
            web_owed(w);
        }
    for (WebFile* f : {&file_, &photo_}) {
        if (!f->gen || f->stream != id)
            continue;
        f->moved = clock_().mono;
        f->sent = bytes >= f->size;
        f->left = false;
        if (Peer* p = peer(f->gen); p && p->web && f == &file_)
            p->web->used = f->moved;
    }
}

void LinkServer::web_left(const std::string& id)
{
    for (WebFile* f : {&file_, &photo_})
        if (f->gen && f->stream == id)
            f->left = true;
}

bool LinkServer::file_take(WebFile& f, const Peer& p, LinkCommand& c)
{
    WebFile n;
    n.stream.assign((size_t)proto::webStreamIdBytes, '\0');
    if (!web_->random(&n.stream[0], n.stream.size()))
        return false;
    n.gen = p.gen;
    n.c = c;
    n.c.body = LinkBody();
    f = std::move(n);
    c.deferred = true;
    return true;
}

void LinkServer::card_get(Peer& p, LinkCommand& c, int64_t now)
{
    auto fail = [&](uint8_t code, const char* text) { p.s->fail(c, code, text, now); };
    const char* text = nullptr;
    bool area = false;
    if (!cards_ || !streams_)
        return fail(proto::err::busy, "no helper");
    if (c.body.str("path").empty())
        return fail(proto::err::badValue, "refused");
    if (!store_of(c, area))
        return fail(proto::err::notFound, "other storage");
    if (uint8_t e = card_gate(text, area))
        return fail(e, text);
    if (file_.left)
        file_end(file_, "the browser left and another download was asked for");
    if (file_.gen)
        return fail(proto::err::busy, "download");
    if (!file_take(file_, p, c))
        return fail(proto::err::busy, "random");
    file_.holds = store(area)->holds();
    file_.rel = c.body.str("path");
    file_.job = store(area)->open_file(file_.rel);
}

void LinkServer::photo_get(Peer& p, LinkCommand& c, int64_t now)
{
    auto fail = [&](uint8_t code, const char* text) { p.s->fail(c, code, text, now); };
    const char* text = nullptr;
    std::string name = c.body.str("artist");
    if (!cards_ || !streams_ || !art_)
        return fail(proto::err::busy, "no helper");
    if (name.size() > kLinkNameMax)
        return fail(proto::err::badValue, "bad value");
    if (trim(name).empty() || !app_.prefs().artist_photo)
        return fail(proto::err::notFound, "not found");
    if (uint8_t e = card_gate(text))
        return fail(e, text);
    if (photo_.gen)
        return fail(proto::err::busy, "photo");
    uint32_t have = (uint32_t)c.body.u("have");
    if (!file_take(photo_, p, c))
        return fail(proto::err::busy, "random");
    photo_.have = have;
    photo_.ask = ++req_;
    GetJob j;
    j.id = photo_.ask;
    j.photo = artist_key(name);
    art_->art_get(std::move(j));
}

void LinkServer::photo_found(GetDone& d, int64_t now)
{
    photo_.ask = 0;
    Peer* p = peer(photo_.gen);
    if (!p || p->s->ending() || !p->s->owes(photo_.c)) {
        photo_ = WebFile();
        return;
    }
    const char* text = d.code == GetCode::Busy ? "busy" : "not found";
    uint8_t code = d.code == GetCode::Ok ? 0 : d.code == GetCode::Busy ? proto::err::busy : proto::err::notFound;
    bool same = !code && d.photo.crc && d.photo.crc == photo_.have;
    if (!code && !same)
        code = card_gate(text);
    if (!code && !same) {
        photo_.holds = cards_->holds();
        photo_.rel = d.file;
        photo_.photo = std::move(d);
        photo_.job = cards_->open_stream(photo_.rel);
        return;
    }
    if (same)
        p->s->reply(photo_.c, LinkWriter().u32(proto::tag::PHOTO_GET_reply::crc, d.photo.crc), now);
    else
        p->s->fail(photo_.c, code, text, now);
    photo_ = WebFile();
    tick(*p, now);
}

void LinkServer::file_tick(WebFile& f, int64_t now)
{
    if (!f.gen)
        return;
    Peer* p = peer(f.gen);
    if (f.ask) {
        if (!p || !p->s->owes(f.c))
            file_end(f, "no answer in time");
        return;
    }
    if (!f.job) {
        int64_t stall = &f == &photo_ ? kWebPhotoStallMs : kWebFileStallMs;
        if (f.sent)
            file_end(f, "all sent");
        else if (now - f.moved >= stall)
            file_end(f, "no byte moved");
        else if (next_at_ < 0 || f.moved + stall < next_at_)
            next_at_ = f.moved + stall;
        return;
    }
    if (!f.job->ready())
        return;
    std::shared_ptr<WebOpenJob> job = std::move(f.job);
    f.job.reset();
    WebCards& at = *store(web_area(f.rel));
    bool live = p && p->web && !p->s->ending() && p->s->owes(f.c), photo = &f == &photo_;
    uint8_t code = job->code;
    std::string text = job->text;
    if (!code && (job->fd < 0 || at.holds() != f.holds)) {
        code = proto::err::busy;
        text = "hold";
    } else if (!code && photo && job->size != f.photo.photo.size) {
        code = proto::err::busy;
        text = "photo changed";
    } else if (!code && live &&
               !streams_->stream_open(f.stream, job->fd, job->size, p->web->ip, photo ? kWebPhotoMime : kWebFileMime)) {
        code = proto::err::busy;
        text = "stopped";
    }
    if (code || !live) {
        if (job->fd >= 0)
            at.close_stream(job->fd, f.rel);
        if (live)
            p->s->fail(f.c, code, text, now);
        f = WebFile();
        return;
    }
    at.close_fd(job->fd);
    f.size = job->size;
    f.moved = now;
    LinkWriter r;
    if (photo) {
        namespace t = proto::tag::PHOTO_GET_reply;
        const ArtistEntry& e = f.photo.photo;
        r.u32(t::crc, e.crc)
            .bytes(t::stream, f.stream.data(), f.stream.size())
            .u32(t::size, (uint32_t)job->size)
            .u16(t::w, (uint16_t)f.photo.w)
            .u16(t::h, (uint16_t)f.photo.h);
        if (e.fx != kNoFocus && e.fy != kNoFocus)
            r.u16(t::focusX, e.fx).u16(t::focusY, e.fy);
        if (!e.credit.empty())
            r.str(t::credit, cap_meta(e.credit));
        log_info("funeos: web photo to session %u, %llu bytes\n", f.gen, (unsigned long long)f.size);
    } else {
        r.bytes(proto::tag::CARD_GET_reply::stream, f.stream.data(), f.stream.size())
            .u64(proto::tag::CARD_GET_reply::size, job->size);
        log_event("funeos: web download to session %u, %llu bytes\n", f.gen, (unsigned long long)f.size);
    }
    p->s->reply(f.c, r, now);
}

void LinkServer::file_end(WebFile& at, const char* why, bool tell)
{
    if (!at.gen)
        return;
    WebFile f = std::move(at);
    at = WebFile();
    if (f.ask) {
        art_->art_drop(f.ask);
        return;
    }
    if (f.job) {
        {
            std::lock_guard<std::mutex> l(f.job->mu);
            f.job->cancel = true;
        }
        web_swept_.push_back({f.gen, f.job, f.rel});
        return;
    }
    if (&at == &photo_)
        log_info("funeos: web photo to session %u ended, %s\n", f.gen, why);
    else
        log_event("funeos: web download to session %u ended, %s\n", f.gen, why);
    if (tell && streams_)
        streams_->stream_end(f.stream);
    store(web_area(f.rel))->unstream(f.rel);
}

void LinkServer::web_plays_dropped()
{
    end_plays([](const WebPlay&) { return true; }, "a card hold", false);
    for (WebFile* f : {&file_, &photo_}) {
        if (f->job && f->job->ready() && f->job->fd >= 0) {
            store(web_area(f->rel))->close_stream(f->job->fd, f->rel);
            f->job->fd = -1;
        } else if (!f->job && !f->ask) {
            file_end(*f, "a card hold", false);
        }
    }
    for (WebWait& w : web_waits_)
        if (cards_ && w.job->ready() && w.job->fd >= 0) {
            store(web_area(w.play.rel))->close_stream(w.job->fd, w.play.rel);
            w.job->fd = -1;
        }
    for (WebSwept& x : web_swept_)
        if (cards_ && x.job->ready() && x.job->fd >= 0) {
            store(web_area(x.rel))->close_stream(x.job->fd, x.rel);
            x.job->fd = -1;
        }
}

bool LinkServer::web_browser(std::string& label) const
{
    int64_t now = clock_().boot;
    for (const WebPlay& w : plays_)
        for (const auto& p : peers_)
            if (web_live(w, now) && p->gen == w.gen && p->web) {
                label = web_label(*p);
                return true;
            }
    label.clear();
    return false;
}

bool LinkServer::web_swap(int64_t now)
{
    if (!now_last_ || now - now_last_at_ >= kWebSwapMs)
        return false;
    auto open = [&](uint32_t gen) {
        Peer* p = peer(gen);
        return p && p->web && p->s->open() && !p->s->ending();
    };
    for (const WebPlay& x : plays_)
        if (x.seen == 0 && open(x.gen))
            return true;
    for (const WebWait& x : web_waits_)
        if (open(x.gen))
            return true;
    return false;
}

WebNow LinkServer::web_now()
{
    WebNow v;
    uint32_t snap = snap_rev();
    int64_t now = clock_().boot;
    const WebPlay* w = nullptr;
    for (const WebPlay& x : plays_)
        if (x.seen > 0 && (web_live(x, now) || (!x.playing && now - x.seen < kWebPauseHoldMs)) &&
            (!w || x.seen > w->seen))
            w = &x;
    if (!w) {
        if (web_swap(now))
            return *now_last_;
        now_last_.reset();
        return v;
    }
    v.gen = w->gen;
    v.play = w->id;
    v.track = w->track;
    v.dur_ms = w->dur_ms;
    v.samples = w->samples;
    v.playing = w->playing;
    v.shuffle = w->shuffle;
    v.repeat = w->repeat;
    v.volume = w->volume;
    v.held = w->seek_to >= 0;
    int64_t base = v.held ? w->seek_to : w->pos_ms, from = v.held ? w->seek_at : w->seen;
    v.pos_ms = std::max<int64_t>(0, w->playing ? base + now - from : base);
    if (w->dur_ms)
        v.pos_ms = std::min<int64_t>(v.pos_ms, w->dur_ms);
    for (const auto& p : peers_)
        if (p->gen == w->gen && p->web) {
            v.label = web_label(*p);
        }
    if (w->id != now_play_ || snap != now_snap_) {
        std::shared_ptr<const Snapshot> s = app_.link_library();
        now_play_ = w->id;
        now_snap_ = snap;
        now_index_ = s ? link_tracks(*s, {w->track})[0] : kNone;
    }
    v.index = now_index_;
    if (!now_last_)
        now_last_ = std::make_shared<WebNow>();
    *now_last_ = v;
    now_last_at_ = now;
    return v;
}

void LinkServer::web_remote(const WebRemote& r, int64_t now)
{
    namespace t = proto::tag::WEB_REMOTE;
    namespace tc = proto::val::TRANSPORT_CMD;
    WebNow n = web_now();
    Peer* p = n.play ? peer(n.gen) : nullptr;
    if (!p || !p->web || !p->s->open() || p->s->ending())
        return;
    bool own = std::any_of(plays_.begin(), plays_.end(),
                           [&](const WebPlay& x) { return x.gen == n.gen && (x.id == n.play || x.seen == 0); }) ||
               std::any_of(web_waits_.begin(), web_waits_.end(), [&](const WebWait& x) { return x.gen == n.gen; });
    if (!own)
        return;
    LinkWriter w;
    w.u32(t::playId, n.play);
    switch (r.cmd) {
    case WebCmd::Toggle:
        w.u8(t::cmd, tc::toggle);
        break;
    case WebCmd::Play:
        w.u8(t::cmd, tc::play);
        break;
    case WebCmd::Pause:
        w.u8(t::cmd, tc::pause);
        break;
    case WebCmd::Next:
        w.u8(t::cmd, tc::next);
        break;
    case WebCmd::Prev:
        w.u8(t::cmd, tc::prev);
        break;
    case WebCmd::Seek: {
        auto it = std::find_if(plays_.begin(), plays_.end(),
                               [&](const WebPlay& x) { return x.gen == n.gen && x.id == n.play; });
        if (it == plays_.end())
            return;
        w.u8(t::cmd, tc::seek).u32(t::seekMs, r.seek_ms);
        it->seek_to = r.seek_ms;
        it->seek_at = clock_().boot;
        it->seek_left = 2;
        break;
    }
    case WebCmd::Shuffle:
        w.u8(t::cmd, tc::shuffle).flag(t::on, r.on);
        break;
    case WebCmd::Repeat:
        w.u8(t::cmd, tc::repeat).u8(t::repeat, r.on ? proto::val::REPEAT::all : proto::val::REPEAT::off);
        break;
    case WebCmd::Volume:
        w.i32(t::volumeStep, r.step);
        break;
    }
    p->s->push(proto::msg::WEB_REMOTE, w, now);
}

std::vector<WebChange> LinkServer::web_changes() const
{
    std::vector<WebChange> out;
    for (const RunSess& r : run_.sess)
        out.push_back({r.label, r.ip, r.moved, r.made, r.trashed, r.uploading, r.uploaded});
    return out;
}

bool LinkServer::store_of(const LinkCommand& c, bool& area) const
{
    std::vector<const LinkField*> at = c.body.all("path");
    for (const char* n : {"dir", "to"})
        if (c.body.has(n) && (strcmp(n, "to") != 0 || c.body.u("op", 255) == proto::val::CARD_OP_KIND::move))
            at.push_back(c.body.get(n));
    bool said = c.body.u("internal") != 0;
    area = at.empty() ? said : web_area(at[0]->s);
    return store(area) && (area || !said) &&
           std::all_of(at.begin(), at.end(), [&](const LinkField* f) { return web_area(f->s) == area; });
}

uint8_t LinkServer::card_gate(const char*& text, bool area) const
{
    text = nullptr;
    if (area)
        return 0;
    if (app_.link_card_none()) {
        text = "no card";
        return proto::err::noCard;
    }
    if (app_.link_card_busy()) {
        text = "card";
        return proto::err::busy;
    }
    return 0;
}

size_t LinkServer::card_queued(uint32_t gen) const
{
    size_t n = 0;
    for (const CardWait& w : card_waits_)
        n += w.gen == gen;
    for (const UpJob& j : put_checks_)
        n += j.gen == gen;
    for (const UpJob& j : up_jobs_)
        n += j.gen == gen && (j.step == UpStep::Close || j.step == UpStep::Cancel);
    return n;
}

bool LinkServer::dry_held() const
{
    return std::any_of(card_waits_.begin(), card_waits_.end(), [](const CardWait& w) { return w.dry != nullptr; });
}

bool LinkServer::card_moving() const
{
    namespace k = proto::val::CARD_OP_KIND;
    return std::any_of(card_waits_.begin(), card_waits_.end(), [](const CardWait& w) {
        return w.c.type == proto::msg::CARD_OP && (w.op == k::rename || w.op == k::move);
    });
}

LinkResult LinkServer::card_quiet(bool moved, bool area) const
{
    if (area)
        return moved && app_.link_area_moves() ? LinkResult(proto::err::busy, "moves") : LinkResult();
    if (moved && (app_.link_mtp_moves() || (moves_due() && app_.link_mtp())))
        return LinkResult(proto::err::busy, "moves");
    if (!app_.link_mtp_quiet())
        return LinkResult(proto::err::busy, "mtp");
    return moved && moves_due() ? LinkResult(proto::err::busy, "cardfw") : LinkResult();
}

LinkResult LinkServer::card_change(Peer& p, int64_t now, bool work, bool moved, bool area)
{
    LinkResult r = card_quiet(moved, area);
    if (!r.code)
        return card_write(p, now, work, area);
    LinkResult g = card_write(p, now, false, area);
    if (!g.code && !strcmp(r.text, "mtp"))
        quiet_waits_.insert(p.gen);
    return g.code ? g : r;
}

void LinkServer::quiet_poll(int64_t now)
{
    if (((!up_ || !up_->held) && quiet_waits_.empty()) || card_quiet(false).code)
        return;
    if (up_ && up_->held) {
        namespace t = proto::tag::CARD_ACK;
        up_->held = false;
        up_->last = now;
        LinkWriter w;
        w.u32(t::id, up_->id).str(t::text, "quiet");
        if (Peer* p = peer(up_->gen); p && p->s->open())
            p->s->push(proto::msg::CARD_ACK, w, now);
    }
    up_waits_.insert(quiet_waits_.begin(), quiet_waits_.end());
    quiet_waits_.clear();
    if (!up_ && !copy_wait_)
        up_free("done", now);
}

bool LinkServer::up_wait(Peer& p, const LinkCommand& c, int64_t now)
{
    LinkResult r = card_quiet(false, up_->area);
    up_->held = r.code;
    if (r.code)
        p.s->fail(c, r.code, r.text, now);
    return r.code;
}

LinkResult LinkServer::card_write(Peer& p, int64_t now, bool work, bool area)
{
    const char* text = nullptr;
    if (uint8_t e = card_gate(text, area))
        return LinkResult(e, text);
    if (!area && cards_->cardfw_held())
        return LinkResult(proto::err::busy, "cardfw");
    if (!area && app_.link_card_ro())
        return LinkResult(proto::err::readOnly, "card read only");
    if (!work)
        return LinkResult();
    LinkResult r = app_.web_card_work(run_.work[area], area);
    if (r.code) {
        p.state_owed = p.state_owed || !p.sent.playing;
        return r;
    }
    if (!run_.open) {
        log_info("funeos: web write run from session %u\n", p.gen);
        run_.id = ++run_seq_;
    }
    run_.open = run_.work[area] = true;
    run_.last = now;
    std::string label = web_label(p);
    if (told_.insert(p.gen).second)
        app_.web_changing(label, now);
    if (std::none_of(run_.sess.begin(), run_.sess.end(), [&](const RunSess& x) { return x.gen == p.gen; }))
        run_.sess.push_back({p.gen, label, p.web->ip});
    return LinkResult();
}

bool LinkServer::card_command(Peer& p, LinkCommand& c, int64_t now)
{
    namespace m = proto::msg;
    namespace k = proto::val::CARD_OP_KIND;
    if (c.type == m::DEV_NAME) {
        if (c.body.has("name")) {
            std::string name = web_clean(c.body.str("name"));
            if (name.empty()) {
                p.s->fail(c, proto::err::badValue, "refused", now);
                return true;
            }
            app_.link_dev_name(name, now);
        }
        LinkWriter r;
        r.str(proto::tag::DEV_NAME_reply::name, app_.dev_name());
        p.s->reply(c, r, now);
        return true;
    }
    if (!cards_)
        return false;
    if (card_queued(p.gen) >= kWebCardWaits) {
        p.s->fail(c, proto::err::busy, "busy", now);
        return true;
    }
    CardWait w;
    w.gen = p.gen;
    w.by = link_by(p.cls);
    w.c = c;
    w.c.body = LinkBody();
    if (!store_of(c, w.area)) {
        p.s->fail(c, proto::err::notFound, "other storage", now);
        return true;
    }
    WebCards& at = *store(w.area);
    const char* text = nullptr;
    if (c.type == m::CARD_OP) {
        uint64_t op = c.body.u("op", 255);
        std::vector<const LinkField*> paths = c.body.all("path"), ids = c.body.all("trash");
        bool to = c.body.has("to");
        bool shape = (op == k::mkdir && paths.size() == 1 && !to) || (op == k::rename && paths.size() == 1 && to) ||
                     (op == k::move && !paths.empty() && to) || (op == k::trash && !paths.empty()) ||
                     (op == k::restore && !ids.empty()) || op == k::cancel || op == k::close;
        if (!shape || paths.size() > (size_t)proto::fileOpMax || ids.size() > (size_t)proto::fileOpMax) {
            p.s->fail(c, proto::err::badValue, "refused", now);
            return true;
        }
        if (op == k::cancel || op == k::close) {
            up_ops(p, c, op == k::cancel, w.area, now);
            return true;
        }
        bool dry = dry_held() || (!run_.work[w.area] && app_.web_store_playing(w.area));
        LinkResult g = card_change(p, now, !dry, op != k::mkdir, w.area);
        if (g.code) {
            p.s->fail(c, g.code, g.text ? g.text : link_err_text(g.code), now);
            return true;
        }
        WebOpReq q;
        q.op = (uint8_t)op;
        for (const LinkField* f : paths)
            q.paths.push_back(f->s);
        for (const LinkField* f : ids)
            q.ids.push_back((uint32_t)f->u);
        q.to = c.body.str("to");
        q.sides = true;
        q.has_rev = c.body.has("rev");
        q.rev = (uint32_t)c.body.u("rev");
        q.peer = p.gen;
        q.busy = app_.web_busy();
        q.snap = app_.link_library();
        q.queue = app_.web_queue();
        q.cached = app_.web_lists_held();
        q.dry = dry;
        w.op = q.op;
        w.run = dry ? 0 : run_.id;
        if (q.op == k::mkdir)
            w.made = q.paths[0];
        if (dry)
            w.dry = std::make_shared<WebOpReq>(q);
        w.seen = op_writes_;
        w.job = at.op(std::move(q));
        run_.jobs += !dry;
    } else if (uint8_t e = card_gate(text, w.area)) {
        p.s->fail(c, e, text, now);
        return true;
    } else if (c.type == m::CARD_PLAN) {
        if (!w.area && app_.link_card_ro()) {
            p.s->fail(c, proto::err::readOnly, "card read only", now);
            return true;
        }
        WebPlanReq q;
        q.dir = c.body.str("dir");
        q.bytes = c.body.u("bytes");
        q.files = (uint32_t)c.body.u("files");
        q.dirs = (uint32_t)c.body.u("dirs");
        q.booked = booked_ && !w.area ? booked_() : 0;
        q.snap = app_.link_library();
        w.job = at.plan(std::move(q));
    } else if (c.type == m::TRASH_LIST) {
        w.job = at.trash_list((uint32_t)c.body.u("offset"));
    } else if (c.type == m::CARD_LIST) {
        w.job = at.list(c.body.str("dir"), (uint32_t)c.body.u("offset"), c.body.has("rev"), (uint32_t)c.body.u("rev"),
                        p.gen, app_.link_library());
    } else {
        w.job = at.storage(app_.link_library());
    }
    card_waits_.push_back(std::move(w));
    c.deferred = true;
    return true;
}

void LinkServer::card_done(CardWait& cw, int64_t now)
{
    namespace m = proto::msg;
    namespace t = proto::tag::CARD_OP_reply;
    namespace k = proto::val::CARD_OP_KIND;
    uint32_t gen = cw.gen;
    uint8_t op = cw.op;
    const LinkCommand& c = cw.c;
    const WebCardJob& job = *cw.job;
    Peer* p = peer(gen);
    bool live = p && p->s->open();
    if (live && job.code == proto::err::busy && job.text == "mtp")
        quiet_waits_.insert(gen);
    if (c.type != m::CARD_OP && c.type != m::LIB_DELETE && c.type != m::PL_EDIT) {
        if (live && job.code)
            p->s->fail(c, job.code, job.text, now);
        else if (live)
            p->s->reply(c, job.body, now);
        return;
    }
    bool cur = run_.open && cw.run == run_.id;
    if (cur && run_.jobs)
        run_.jobs--;
    if (cur)
        run_.last = now;
    store_[cw.area].drain_due = store_[cw.area].drain_due || job.more;
    uint32_t refused = 0;
    uint32_t lists = job.lists;
    if (!job.moved.empty() && cw.area)
        area_moved(job.moved, cw.by, false);
    else if (!job.moved.empty())
        lists += app_.web_relink(job.moved, job.fold, cw.by, refused, job.wrote);
    std::vector<uint32_t> tracks = job.drop_tracks;
    if (c.type == m::LIB_DELETE && job.count)
        tracks.insert(tracks.end(), cw.tracks.begin(), cw.tracks.end());
    uint32_t dropped = job.drop_paths.empty() ? 0 : app_.web_drop(tracks, job.drop_paths);
    if (c.type == m::PL_EDIT && job.count)
        app_.web_list_gone(cw.source);
    if (((op == k::trash || op == k::restore) && job.lists) || (c.type == m::PL_EDIT && !job.count && cw.unlisted))
        app_.web_lists_changed();
    run_changed(job.changed, cw.by);
    for (RunSess& r : run_.sess) {
        if (!cur || r.gen != gen)
            continue;
        if (op == k::mkdir && !job.code) {
            r.made += job.count;
            r.dirs.push_back(cw.made);
        } else if (op == k::rename || op == k::move)
            r.moved += (uint32_t)job.moved.size();
        else if (op == k::trash)
            r.trashed += job.files;
    }
    if (run_.open && run_.paused && !run_.jobs && !up_ && up_jobs_.empty() && run_.paths.empty() && !run_.all &&
        plays_.empty() && web_waits_.empty() && !dry_held() && run_.audible == app_.audible_gen() &&
        run_.play == play_ids_) {
        run_end();
        app_.web_play_resume("web card op wrote nothing");
    }
    if (op == k::trash && !job.code && job.count)
        trashed_ = true;
    if (!live)
        return;
    if (job.code) {
        p->s->fail(c, job.code, job.text, now);
        return;
    }
    LinkWriter w;
    if (c.type == m::LIB_DELETE) {
        w.u32(proto::tag::LIB_DELETE_reply::deleted, job.count)
            .u32(proto::tag::LIB_DELETE_reply::failed, job.failed);
        p->s->reply(c, w, now);
        return;
    }
    if (c.type == m::PL_EDIT) {
        if (!job.count) {
            p->s->fail(c, proto::err::busy, "not moved to trash", now);
            return;
        }
        w.u32(proto::tag::PL_EDIT_reply::libRev, lib_rev(true));
        p->s->reply(c, w, now);
        return;
    }
    p->s->reply(c, op_body(job.count, job.failed + refused, job.failed_paths, job.failed_why, dropped, lists), now);
}

bool LinkServer::web_trash(Peer& p, LinkCommand& c, int64_t now)
{
    namespace m = proto::msg;
    auto fail = [&](const LinkResult& r) {
        if (r.text == kCardUnavailable)
            fail_card(p, c, now);
        else
            p.s->fail(c, r.code, r.text ? r.text : link_err_text(r.code), now);
        return true;
    };
    bool area = c.type == m::PL_EDIT && web_area(c.body.str("source"));
    if (card_cause() && (!area_ || (c.type != m::LIB_DELETE && !area)))
        return fail(LinkResult(proto::err::busy, kCardUnavailable));
    if (card_queued(p.gen) >= kWebCardWaits)
        return fail(LinkResult(proto::err::busy, "busy"));
    WebOpReq q;
    std::vector<uint32_t> tracks;
    std::string source;
    if (c.type == m::LIB_DELETE) {
        LinkLib lib;
        bool album = false;
        uint32_t index = kNone;
        if (LinkResult r = del_target(c, lib, album, index); r.code)
            return fail(r);
        if (LinkResult r = del_why(app_.link_trash(lib.snap, album, index, (uint32_t)c.body.u("count"), tracks,
                                                   q.paths));
            r.code)
            return fail(r);
        area = !q.paths.empty() && web_area(q.paths[0]);
        if (!area && card_cause())
            return fail(LinkResult(proto::err::busy, kCardUnavailable));
        if (!store(area))
            return fail(LinkResult(proto::err::notFound));
        q.origin = WebOrigin::Tracks;
        q.sides = true;
        q.album = album;
    } else {
        const LinkBody& b = c.body;
        source = b.str("source");
        if (!b.has("source") || b.u("favorites") || !b.has("libRev") || !b.has("bootId"))
            return fail(LinkResult(proto::err::badValue));
        if (!hello_.boot_id || b.u("bootId") != hello_.boot_id)
            return fail(LinkResult(proto::err::staleRev, "library changed"));
        app_.link_lists_current(now);
        if (b.u("libRev") != lib_rev(true))
            return fail(LinkResult(proto::err::staleRev));
        std::shared_ptr<const PlaylistSet> l = app_.link_lists();
        std::shared_ptr<const Snapshot> s = app_.link_library();
        bool shown = l && s && l->stamp == s->head().paths_stamp &&
                     std::any_of(l->lists.begin(), l->lists.end(), [&](const Playlist& x) { return x.source == source; });
        if (!shown)
            return fail(LinkResult(proto::err::staleRev));
        if (!writable_list(source))
            return fail(LinkResult(proto::err::refused));
        if (!store(area))
            return fail(LinkResult(proto::err::notFound));
        q.origin = WebOrigin::List;
        q.paths = {source};
    }
    std::vector<std::string> busy = app_.web_busy(), open = store(area)->streamed();
    busy.insert(busy.end(), open.begin(), open.end());
    for (const std::string& r : q.paths)
        for (const std::string& b : busy)
            if (b == r || (b.size() > r.size() && b.compare(0, r.size(), r) == 0 && b[r.size()] == '/'))
                return fail(LinkResult(proto::err::busy, "in use"));
    if (c.type == m::PL_EDIT && !area && card_moving())
        return fail(LinkResult(proto::err::busy, "in use"));
    bool dry = dry_held() || (!run_.work[area] && app_.web_store_playing(area));
    if (LinkResult g = card_change(p, now, !dry, true, area); g.code)
        return fail(g);
    if (LinkResult r =
            (dry || c.type == m::LIB_DELETE) ? LinkResult() : app_.web_list_drop(source, now, link_by(p.cls));
        r.code)
        return fail(r);
    CardWait w;
    q.op = proto::val::CARD_OP_KIND::trash;
    q.peer = p.gen;
    q.busy = std::move(busy);
    q.queue = app_.web_queue();
    q.snap = app_.link_library();
    q.dry = dry;
    w.gen = p.gen;
    w.by = link_by(p.cls);
    w.run = dry ? 0 : run_.id;
    w.op = q.op;
    w.source = source;
    w.unlisted = !dry && c.type == m::PL_EDIT;
    w.area = area;
    w.tracks = std::move(tracks);
    w.c = c;
    w.c.body = LinkBody();
    if (dry)
        w.dry = std::make_shared<WebOpReq>(q);
    w.seen = op_writes_;
    w.job = store(area)->op(std::move(q));
    card_waits_.push_back(std::move(w));
    run_.jobs += !dry;
    c.deferred = true;
    return true;
}

bool LinkServer::card_dry(CardWait& w, int64_t now)
{
    namespace m = proto::msg;
    WebCardJob& job = *w.job;
    Peer* p = peer(w.gen);
    if (!p || !p->s->open() || (!job.writes && w.seen == op_writes_))
        return false;
    WebOpReq q = *w.dry;
    if (job.writes) {
        bool moved = q.op != proto::val::CARD_OP_KIND::mkdir;
        LinkResult g = (w.c.type != m::CARD_OP && !w.area && card_cause())
                           ? LinkResult(proto::err::busy, kCardUnavailable)
                           : card_change(*p, now, false, moved, w.area);
        if (!g.code && w.c.type == m::PL_EDIT) {
            g = app_.web_list_drop(w.source, now, link_by(p->cls));
            w.unlisted = !g.code;
        }
        bool playing = app_.web_store_playing(w.area);
        if (!g.code)
            g = card_change(*p, now, true, moved, w.area);
        if (g.code) {
            if (g.text == kCardUnavailable) {
                card_state(*p, now);
                g.code = card_err(*p);
            }
            job.code = g.code;
            job.text = g.text ? g.text : link_err_text(g.code);
            return false;
        }
        if (playing && !app_.web_card_playing()) {
            run_.paused = true;
            run_.audible = app_.audible_gen();
            run_.play = play_ids_;
        }
        q.dry = false;
        w.dry.reset();
        w.run = run_.id;
        run_.jobs++;
        op_writes_++;
    }
    q.busy = app_.web_busy();
    q.queue = app_.web_queue();
    q.snap = app_.link_library();
    q.cached = app_.web_lists_held();
    w.seen = op_writes_;
    w.job = store(w.area)->op(std::move(q));
    return true;
}

void LinkServer::card_poll(int64_t now)
{
    bool held = false;
    for (size_t i = 0; i < card_waits_.size();) {
        CardWait& w = card_waits_[i];
        if (!w.job->ready() || (w.dry && (held || card_dry(w, now)))) {
            held = held || w.dry != nullptr;
            i++;
            continue;
        }
        w.dry.reset();
        card_done(w, now);
        card_waits_.erase(card_waits_.begin() + (long)i);
    }
}

void LinkServer::store_prep(bool area, int64_t now)
{
    StoreJobs& j = store_[area];
    WebCards& at = *store(area);
    if (j.prep && j.prep->ready()) {
        if (page_ && !j.prep->code && j.prep->data_low && !data_low_)
            app_.web_data_low(now);
        j.prep_due = j.prep_due || (page_ && j.prep->code == proto::err::busy);
        if (!j.prep->code && !area)
            data_low_ = j.prep->data_low;
        j.drain_due = j.drain_due || (!j.prep->code && j.prep->more);
        j.prep.reset();
    }
    if (page_ && j.prep_due && !j.prep && at.key() &&
        (area || (at.writable() && !app_.link_card_none() && !app_.link_card_busy() && !app_.link_card_ro() &&
                  app_.link_mtp_quiet() && !at.cardfw_held() && !at.held()))) {
        j.prep_due = false;
        j.prep = at.prep();
    }
}

void LinkServer::store_sum(bool area)
{
    StoreJobs& j = store_[area];
    WebCards& at = *store(area);
    if (j.sum && j.sum->ready())
        j.sum.reset();
    WebTrashSum t = at.trash_head();
    if (page_ && !j.prep && !j.sum && j.sum_for != at.key() && !(t.read && t.card == at.key()) &&
        (area || (!app_.link_card_none() && !app_.link_card_busy()))) {
        j.sum_for = at.key();
        j.sum = at.sum();
    }
}

void LinkServer::card_prep(int64_t now)
{
    if (cards_->take_resumed()) {
        store_[0].prep_due = store_[0].prep_due || page_;
        store_[0].drain_due = true;
        store_[0].sum_for.reset();
    }
    std::shared_ptr<const Snapshot> snap = app_.link_library();
    store_prep(false, now);
    if (area_)
        store_prep(true, now);
    if (map_ && map_->ready() && map_->code)
        map_gen_ = 0;
    if (map_ && map_->ready())
        map_.reset();
    if (page_ && !store_[0].prep && !store_[1].prep && !map_ && snap && snap->gen() != map_gen_ &&
        (area_ || (!app_.link_card_none() && !app_.link_card_busy()))) {
        map_gen_ = snap->gen();
        map_ = (area_ ? area_ : cards_)->map(snap);
    }
    std::shared_ptr<const WebPathMap> map = cards_->path_map();
    if (map && snap && map->gen == snap->gen() && map->gen != added_gen_) {
        added_gen_ = map->gen;
        web_rev_++;
    }
    store_sum(false);
    if (area_)
        store_sum(true);
    drain_tick(now);
    if (run_.open && !run_.jobs && !up_ && now - run_.last >= kBatchQuietMs)
        run_end();
}

void LinkServer::mtp_moved(const std::vector<M3uMove>& moves)
{
    uint64_t key = !cards_ ? 0 : cards_->key() ? cards_->key() : card_key_;
    if (!key) {
        uint32_t refused = 0;
        app_.mtp_lists_written(moves);
        app_.web_relink(moves, true, LogBy::Unknown, refused, {});
        return;
    }
    if (key != moves_key_)
        moves_.clear();
    moves_key_ = key;
    moves_.insert(moves_.end(), moves.begin(), moves.end());
    moves_owed();
    wake();
}

uint32_t LinkServer::moves_waiting() const
{
    return pairs(moves_) + (follow_ ? pairs(follow_->moved) : 0);
}

uint32_t LinkServer::area_waiting() const
{
    return pairs(area_moves_) + (area_follow_ ? pairs(area_follow_->moved) : 0);
}

bool LinkServer::moves_due() const
{
    return cards_ && (follow_ || !moves_.empty()) && cards_->key() == moves_key_;
}

void LinkServer::moves_owed()
{
    if (cards_)
        cards_->set_owed(moves_due());
}

void LinkServer::mtp_follow(int64_t now)
{
    uint64_t key = cards_->key();
    card_key_ = key ? key : card_key_;
    if (follow_ && follow_->ready() && key && !cards_->held()) {
        std::shared_ptr<WebCardJob> job = std::move(follow_);
        if (follow_failed(*job)) {
            if (follow_key_ == moves_key_)
                moves_.insert(moves_.begin(), job->moved.begin(), job->moved.end());
            moves_at_ = now + kMovesRetryMs;
        } else if (key == follow_key_) {
            if (job->code)
                fprintf(stderr, "funeos: mtp moves, the lists on the card not moved: %s\n", job->text.c_str());
            uint32_t refused = 0, lists = job->lists;
            lists += app_.web_relink(job->moved, job->fold, LogBy::Unknown, refused, job->wrote);
            log_event("funeos: mtp moves: %u lists moved with them, %u not\n", lists, job->failed + refused);
            run_changed(job->changed, LogBy::Unknown);
        }
    }
    if (key && key != moves_key_)
        moves_.clear();
    if (follow_ || moves_.empty() || !key || now < moves_at_ || cards_->held() || app_.link_mtp())
        return;
    app_.mtp_lists_written(moves_);
    if (!moves_waiting()) {
        moves_.clear();
        return;
    }
    follow_key_ = key;
    follow_ = cards_->follow(std::exchange(moves_, {}), app_.web_lists_held());
}

void LinkServer::area_moved(const std::vector<M3uMove>& moves, LogBy by, bool trash)
{
    if (trash)
        app_.mtp_lists_written(moves);
    if (!pairs(moves))
        return;
    if (area_ && trash) {
        area_own_.push_back(area_->follow(moves, app_.web_lists_held()));
        wake();
    }
    if (!cards_ || app_.link_card_none()) {
        uint32_t refused = 0;
        app_.web_relink(moves, false, by, refused, {});
        return;
    }
    if (pairs(area_moves_) + pairs(moves) > kMovesMax) {
        fprintf(stderr, "funeos: more than %u internal moves wait for the card, the later ones not followed\n",
                kMovesMax);
        return;
    }
    area_by_ = by == area_by_ || !area_waiting() ? by : LogBy::Unknown;
    area_moves_.insert(area_moves_.end(), moves.begin(), moves.end());
    wake();
}

void LinkServer::area_lists(int64_t now)
{
    uint32_t refused = 0;
    while (!area_own_.empty() && area_own_.front()->ready()) {
        std::shared_ptr<WebCardJob> job = std::move(area_own_.front());
        area_own_.pop_front();
        if (job->code)
            fprintf(stderr, "funeos: internal moves, the lists on the internal storage not moved: %s\n",
                    job->text.c_str());
        else if (job->lists || job->failed)
            log_event("funeos: internal moves: %u internal lists moved with them, %u not\n", job->lists, job->failed);
        run_changed(job->changed, LogBy::Unknown);
    }
    if (area_follow_ && area_follow_->ready()) {
        std::shared_ptr<WebCardJob> job = std::move(area_follow_);
        if (follow_failed(*job)) {
            area_moves_.insert(area_moves_.begin(), job->moved.begin(), job->moved.end());
            area_at_ = now + kMovesRetryMs;
        } else {
            if (job->code)
                fprintf(stderr, "funeos: internal moves, the lists on the card not moved: %s\n", job->text.c_str());
            uint32_t lists = job->lists + app_.web_relink(job->moved, job->fold, area_by_, refused, job->wrote);
            log_event("funeos: internal moves: %u lists moved with them, %u not\n", lists, job->failed + refused);
            run_changed(job->changed, area_by_);
        }
    }
    if (area_follow_ || area_moves_.empty() || now < area_at_)
        return;
    if (app_.link_card_none()) {
        app_.web_relink(std::exchange(area_moves_, {}), false, area_by_, refused, {});
        return;
    }
    if (!cards_->key() || cards_->held() || app_.link_card_busy() || cards_->cardfw_held() || card_quiet(true).code)
        return;
    if (app_.link_card_ro()) {
        fprintf(stderr, "funeos: internal moves, the lists on the card not moved: read only\n");
        area_moves_.clear();
        return;
    }
    area_follow_ = cards_->follow(std::exchange(area_moves_, {}), app_.web_lists_held());
}

void LinkServer::area_end()
{
    uint32_t refused = 0;
    std::vector<M3uMove> moves = std::exchange(area_moves_, {});
    if (area_follow_) {
        bool ran = area_follow_->ready();
        std::map<std::string, uint32_t> wrote;
        if (ran)
            wrote = area_follow_->wrote;
        if (ran && follow_failed(*area_follow_))
            moves.insert(moves.begin(), area_follow_->moved.begin(), area_follow_->moved.end());
        else
            app_.web_relink(area_follow_->moved, true, area_by_, refused, wrote);
        area_follow_.reset();
    }
    if (moves.empty())
        return;
    bool card = cards_ && cards_->key() && !cards_->held();
    if (card)
        cards_->follow(moves, app_.web_lists_held());
    app_.web_relink(moves, card, area_by_, refused, {});
}

void LinkServer::mtp_end()
{
    area_end();
    uint64_t key = cards_ ? cards_->key() : 0;
    if (!key || cards_->held())
        return;
    uint32_t refused = 0;
    if (follow_ && follow_key_ == key) {
        bool ran = follow_->ready();
        std::map<std::string, uint32_t> wrote;
        if (ran)
            wrote = follow_->wrote;
        if (ran && follow_failed(*follow_) && moves_key_ == key)
            moves_.insert(moves_.begin(), follow_->moved.begin(), follow_->moved.end());
        else
            app_.web_relink(follow_->moved, true, LogBy::Unknown, refused, wrote);
    }
    follow_.reset();
    if (moves_.empty() || moves_key_ != key)
        return;
    app_.mtp_lists_written(moves_);
    if (moves_waiting()) {
        cards_->follow(moves_, app_.web_lists_held());
        app_.web_relink(moves_, true, LogBy::Unknown, refused, {});
    }
    moves_.clear();
}

std::shared_ptr<const std::vector<int64_t>> LinkServer::web_added(const Snapshot& s) const
{
    std::shared_ptr<const WebPathMap> m = cards_ ? cards_->path_map() : nullptr;
    if (!m || m->gen != s.gen())
        return nullptr;
    return std::shared_ptr<const std::vector<int64_t>>(m, &m->added);
}

std::shared_ptr<const std::vector<uint32_t>> LinkServer::web_newest(const Snapshot& s) const
{
    std::shared_ptr<const WebPathMap> m = cards_ ? cards_->path_map() : nullptr;
    if (!m || m->gen != s.gen())
        return nullptr;
    return std::shared_ptr<const std::vector<uint32_t>>(m, &m->newest);
}

bool LinkServer::card_on() const
{
    return !area_ || (!app_.link_card_none() && !app_.link_card_busy());
}

WebTrashSum LinkServer::store_trash(bool area, bool ids) const
{
    const WebCards* at = store(area);
    if (!at || (!area && !card_on()))
        return WebTrashSum();
    WebTrashSum t = ids ? at->trash_sum() : at->trash_head();
    return t.read && t.card == at->key() ? t : WebTrashSum();
}

WebTrashSum LinkServer::web_trash_sum(std::vector<uint64_t>* ids) const
{
    WebTrashSum c = store_trash(false, ids != nullptr);
    if (ids)
        ids->assign(c.ids.begin(), c.ids.end());
    if (!area_)
        return c;
    WebTrashSum a = store_trash(true, ids != nullptr);
    for (uint32_t id : a.ids)
        ids->push_back(kWebTrashArea | id);
    auto tried = [&](bool area) {
        const StoreJobs& j = store_[area];
        return j.sum_for == store(area)->key() && !j.sum && !j.prep;
    };
    bool read = (a.read || tried(true)) && (c.read || !card_on() || tried(false)) && (a.read || c.read);
    WebTrashSum t;
    t.area = true;
    if (!read)
        return t;
    t.entries = a.entries + c.entries;
    t.files = a.files + c.files;
    t.gone = a.gone + c.gone;
    t.bytes = a.bytes + c.bytes;
    t.gone_bytes = a.gone_bytes + c.gone_bytes;
    t.card = c.card;
    t.gen = a.gen + c.gen;
    t.read = true;
    return t;
}

const LinkServer::TrashRun& LinkServer::trash_worst(const TrashRun& a, const TrashRun& b)
{
    return a.code || (!b.code && (a.failed || !b.failed)) ? a : b;
}

LinkResult LinkServer::web_restore_all()
{
    const char* text = nullptr;
    if (!cards_ || !page_)
        return LinkResult(proto::err::busy);
    if (store_[0].restore || store_[1].restore)
        return LinkResult(proto::err::busy, "queued");
    LinkResult g;
    if (!card_on())
        g = LinkResult();
    else if (uint8_t e = card_gate(text))
        g = LinkResult(e, text);
    else if (LinkResult r = card_quiet(true); r.code)
        g = r;
    else if (cards_->cardfw_held())
        g = LinkResult(proto::err::busy, "cardfw");
    else if (app_.link_card_ro())
        g = LinkResult(proto::err::readOnly);
    if (g.code && !area_)
        return g;
    for (bool area : {false, true}) {
        StoreJobs& j = store_[area];
        j.restore_run = TrashRun();
        if (!store(area) || (!area && !card_on()))
            continue;
        WebTrashSum t = store_trash(area, true);
        if (area_ && t.read && t.ids.empty())
            continue;
        LinkResult r = area ? LinkResult() : g;
        if (!r.code && !t.read)
            r = LinkResult(proto::err::busy, area ? nullptr : "card");
        if (r.code) {
            j.restore_run.code = r.code;
            j.restore_run.text = r.text ? r.text : "";
            continue;
        }
        j.restore_run.ids = t.ids;
        j.restore_run.key = t.card;
        if (!area || !app_.link_area_moves())
            j.restore = restore_step(area);
    }
    restoring_ = store_[0].restore || store_[1].restore || !store_[1].restore_run.ids.empty();
    const TrashRun& bad = trash_worst(store_[0].restore_run, store_[1].restore_run);
    return restoring_ || !bad.code ? LinkResult() : LinkResult(bad.code, bad.text.c_str());
}

std::shared_ptr<WebCardJob> LinkServer::restore_step(bool area)
{
    TrashRun& r = store_[area].restore_run;
    size_t n = std::min(r.ids.size(), (size_t)proto::fileOpMax);
    WebOpReq q;
    q.op = proto::val::CARD_OP_KIND::restore;
    q.ids.assign(r.ids.begin(), r.ids.begin() + (long)n);
    r.ids.erase(r.ids.begin(), r.ids.begin() + (long)n);
    q.keyed = true;
    q.key = r.key;
    q.busy = app_.web_busy();
    q.queue = app_.web_queue();
    q.snap = app_.link_library();
    return store(area)->op(std::move(q));
}

LinkResult LinkServer::web_empty(const std::vector<uint64_t>& ids, uint64_t key)
{
    const char* text = nullptr;
    if (!cards_ || !page_)
        return LinkResult(proto::err::busy);
    if (store_[0].empty || store_[1].empty)
        return LinkResult(proto::err::busy, "queued");
    TrashRun runs[2];
    for (uint64_t id : ids)
        runs[(id & kWebTrashArea) != 0].ids.push_back((uint32_t)id);
    bool card = !area_ || !runs[0].ids.empty();
    LinkResult g;
    if (!card)
        g = LinkResult();
    else if (uint8_t e = card_gate(text))
        g = LinkResult(e, text);
    else if (cards_->cardfw_held())
        g = LinkResult(proto::err::busy, "cardfw");
    else if (app_.link_card_ro())
        g = LinkResult(proto::err::readOnly);
    if (g.code && runs[1].ids.empty())
        return g;
    if (g.code) {
        runs[0].ids.clear();
        runs[0].code = g.code;
        runs[0].text = g.text ? g.text : "";
    }
    runs[0].key = key;
    runs[1].key = area_ ? area_->key() : 0;
    for (bool area : {false, true})
        store_[area].empty_run = std::move(runs[area]);
    if (card && !g.code)
        store_[0].empty = empty_step(false);
    if (area_ && !store_[1].empty_run.ids.empty())
        store_[1].empty = empty_step(true);
    emptying_ = true;
    return LinkResult();
}

std::shared_ptr<WebCardJob> LinkServer::empty_step(bool area)
{
    TrashRun& r = store_[area].empty_run;
    size_t n = std::min(r.ids.size(), (size_t)proto::fileOpMax);
    std::vector<uint32_t> ids(r.ids.begin(), r.ids.begin() + (long)n);
    r.ids.erase(r.ids.begin(), r.ids.begin() + (long)n);
    return store(area)->empty(std::move(ids), r.key);
}

void LinkServer::trash_steps(bool area)
{
    StoreJobs& j = store_[area];
    if (j.empty && j.empty->ready()) {
        j.empty_run.failed += j.empty->failed;
        if (j.empty->code) {
            fprintf(stderr, "funeos: web empty trash: %s\n", j.empty->text.c_str());
            j.empty_run.code = j.empty->code;
            j.empty_run.text = j.empty->text;
            j.empty_run.ids.clear();
        }
        j.drain_due = j.drain_due || j.empty->more;
        j.empty.reset();
    }
    if (!j.empty && !j.empty_run.ids.empty())
        j.empty = empty_step(area);
    if (j.restore && j.restore->ready()) {
        TrashRun& r = j.restore_run;
        if (!r.failed && !j.restore->failed_why.empty())
            r.why = j.restore->failed_why[0];
        r.done += j.restore->count;
        r.failed += j.restore->failed;
        if (j.restore->code) {
            fprintf(stderr, "funeos: web restore all: %s\n", j.restore->text.c_str());
            r.code = j.restore->code;
            r.text = j.restore->text;
            r.ids.clear();
        }
        if (j.restore->lists)
            app_.web_lists_changed();
        run_changed(j.restore->changed, LogBy::Unit);
        j.restore.reset();
    }
    if (!j.restore && !j.restore_run.ids.empty() &&
        (area ? !app_.link_area_moves() : app_.link_mtp_quiet() && !moves_due()))
        j.restore = restore_step(area);
}

void LinkServer::trash_notes(int64_t now)
{
    if (emptying_ && !store_[0].empty && !store_[1].empty) {
        const TrashRun& r = trash_worst(store_[0].empty_run, store_[1].empty_run);
        if (r.code || r.failed)
            app_.web_trash_note("trash not emptied", r.code, r.text, now);
        emptying_ = false;
    }
    if (!restoring_ || std::any_of(store_, store_ + 2, [](const StoreJobs& j) {
            return j.restore || !j.restore_run.ids.empty();
        }))
        return;
    restoring_ = false;
    const TrashRun& r = trash_worst(store_[0].restore_run, store_[1].restore_run);
    const char* what =
        store_[0].restore_run.done + store_[1].restore_run.done ? "trash partly restored" : "trash not restored";
    if (r.code) {
        app_.web_trash_note(what, r.code, r.text, now);
    } else if (r.failed) {
        namespace f = proto::val::CARD_OP_FAIL;
        uint8_t w = r.why;
        uint8_t code = w == f::exists                            ? proto::err::exists
                       : (w == f::notFound || w == f::recovered) ? proto::err::notFound
                       : w == f::io                              ? proto::err::unknown
                                                                 : proto::err::refused;
        app_.web_trash_note(what, code, "", now);
    }
}

void LinkServer::drain_tick(int64_t now)
{
    bool hold = app_.dap_audible() || up_ || web_streaming();
    cards_->set_hold(hold);
    if (area_)
        area_->set_hold(hold);
    trash_steps(false);
    if (area_)
        trash_steps(true);
    trash_notes(now);
    for (bool area : {false, true}) {
        StoreJobs& j = store_[area];
        if (j.drain && j.drain->ready()) {
            if (j.drain->code)
                fprintf(stderr, "funeos: web drain stopped: %s\n", j.drain->text.c_str());
            j.drain_due = j.drain->code ? j.drain->text == "cardfw" : j.drain->more;
            j.drain.reset();
        }
        if (store(area) && j.drain_due && !j.drain && !j.prep && !hold &&
            (area || (!app_.link_card_busy() && !cards_->cardfw_held()))) {
            j.drain_due = false;
            j.drain = store(area)->drain();
        }
    }
}

void LinkServer::run_end()
{
    if (!run_.open)
        return;
    log_info("funeos: web write run ended, %zu paths%s\n", run_.paths.size(), run_.all ? ", full rescan" : "");
    if (web_rescan_ && (run_.all || !run_.paths.empty()))
        web_rescan_(run_.paths, run_.all, run_.by);
    run_ = WebRun();
}

void LinkServer::run_changed(const std::vector<std::string>& changed, LogBy by)
{
    if (!run_.open) {
        bool all = changed.size() > kBatchMax;
        if (web_rescan_ && !changed.empty())
            web_rescan_(changed, all, std::vector<LogBy>(all ? 0 : changed.size(), by));
    } else if (run_.paths.size() + changed.size() > kBatchMax) {
        run_.all = true;
        std::vector<std::string>().swap(run_.paths);
        std::vector<LogBy>().swap(run_.by);
    } else if (!run_.all) {
        run_.paths.insert(run_.paths.end(), changed.begin(), changed.end());
        run_.by.insert(run_.by.end(), changed.size(), by);
    }
}

void LinkServer::web_defer(Peer& p, LinkCommand& c, WebPeer::Step step, std::shared_ptr<WebOp> op)
{
    p.web->step = step;
    p.web->op = std::move(op);
    p.web->c = c;
    p.web->c.body = LinkBody();
    c.deferred = true;
}

void LinkServer::web_signin()
{
    if (web_arm_) {
        web_signed_ = clock_().boot;
        web_waived_.clear();
    }
    web_arm_ = false;
}

bool LinkServer::web_pairing(const Peer& p) const
{
    for (const auto& o : peers_)
        if (o.get() != &p && o->web && !o->s->closed() && o->web->pairing())
            return true;
    return false;
}

bool LinkServer::web_usb_open(const Peer& p) const
{
    return board::kUsbWeb && p.web && web_ && !web_usb_host_.empty() && p.web->ip == web_usb_host_ &&
           web_->ready() && web_->loaded() && !web_->lost() && !web_->account();
}

void LinkServer::web_pair_begin(Peer& p, LinkCommand& c, int64_t now)
{
    WebPeer& w = *p.web;
    int64_t t = clock_().boot;
    if (w.step == WebPeer::idle && web_pairing(p)) {
        p.s->fail(c, proto::err::busy, "pairing", now);
        return;
    }
    if (w.step != WebPeer::idle) {
        p.s->fail(c, proto::err::refused, "refused", now);
        return;
    }
    if (web_->pair_cool.until(w.ip, t)) {
        p.s->fail(c, proto::err::busy, "wait", now);
        return;
    }
    bool usb = web_usb_open(p);
    if (!usb && !web_armed() && web_signed_ && t - web_signed_ < kWebPairCoolMs && web_waived_.size() < kWebIpsMax &&
        web_waived_.insert(w.ip).second) {
        p.s->fail(c, proto::err::refused, "refused", now);
        return;
    }
    if (!usb && !web_armed()) {
        int64_t until = web_->pair_cool.fail(w.ip, t);
        fprintf(stderr, "funeos: web pairing from %s refused, not armed, wait %lld s\n", w.ip.c_str(),
                (long long)(until > t ? until - t : 0) / 1000);
        p.s->fail(c, proto::err::refused, "refused", now);
        return;
    }
    if (!take(c, "commit", w.commit)) {
        p.s->fail(c, proto::err::badValue, "refused", now);
        return;
    }
    if (!usb)
        web_arm_ = false;
    w.usb = usb;
    web_defer(p, c, WebPeer::begin, web_->run([](WebOp& o) {
        WebRandom r;
        return r.fill(o.sk.data(), o.sk.size()) && r.fill(o.nd.data(), o.nd.size()) &&
               web_x25519(o.sk.data(), kBase25519, o.pd.data());
    }));
}

void LinkServer::web_pair_end(Peer& p, LinkCommand& c, int64_t now)
{
    WebPeer& w = *p.web;
    if (w.step != WebPeer::end) {
        p.s->fail(c, proto::err::refused, "refused", now);
        return;
    }
    WebOp& o = *w.op;
    uint8_t h[32];
    std::string m;
    bool ok = take(c, "key", o.pb) && take(c, "nonce", o.nb);
    if (ok) {
        m = bytes_of(o.pb.data(), o.pb.size()) + bytes_of(o.nb.data(), o.nb.size());
        if (!web_sha256(m.data(), m.size(), h)) {
            w.step = WebPeer::done;
            p.s->fail(c, proto::err::busy, "busy", now);
            return;
        }
        ok = web_same(h, w.commit.data(), sizeof h);
    }
    if (!ok) {
        w.step = WebPeer::done;
        int64_t t = clock_().boot, until = web_->pair_cool.fail(w.ip, t);
        fprintf(stderr, "funeos: web pairing from %s refused, commit, wait %lld s\n", w.ip.c_str(),
                (long long)(until > t ? until - t : 0) / 1000);
        p.s->fail(c, proto::err::refused, "refused", now);
        return;
    }
    w.label = web_clean(c.body.str("label"));
    web_defer(p, c, WebPeer::sas, web_->run(
                                      [](WebOp& o) {
                                          uint8_t shared[32];
                                          std::string ab = bytes_of(o.nb.data(), o.nb.size()) +
                                                           bytes_of(o.nd.data(), o.nd.size());
                                          std::string info = "funeos-web token 1" + bytes_of(o.pb.data(), o.pb.size()) +
                                                             bytes_of(o.pd.data(), o.pd.size());
                                          bool ok = web_x25519(o.sk.data(), o.pb.data(), shared) &&
                                                    web_derive((const uint8_t*)ab.data(), ab.size(), shared,
                                                               sizeof shared, info, o.token.data(), o.token.size()) &&
                                                    web_derive(nullptr, 0, o.token.data(), o.token.size(),
                                                               "funeos-web key 1" + ab, o.key.data(), o.key.size()) &&
                                                    web_pad(shared, o.pb, o.pd, o.nb, o.nd, o.pad);
                                          link_wipe(shared, sizeof shared);
                                          link_wipe(o.sk.data(), o.sk.size());
                                          ok = ok && web_sas(o.pb, o.pd, o.nb, o.nd, o.sas);
                                          if (!ok)
                                              link_wipe(o.pad.data(), o.pad.size());
                                          return ok;
                                      },
                                      w.op));
}

void LinkServer::web_answer(bool ok, int64_t now)
{
    if (!web_ask_.gen)
        return;
    Peer* p = peer(web_ask_.gen);
    std::string ip = web_ask_.ip;
    web_ask_ = WebAsk();
    bool live = p && p->web && p->web->step == WebPeer::ask;
    if (!ok || !live) {
        int64_t t = clock_().boot, until = web_->pair_cool.fail(ip, t);
        fprintf(stderr, "funeos: web pairing from %s %s, wait %lld s\n", ip.c_str(),
                live ? "not confirmed" : "closed before the press", (long long)(until > t ? until - t : 0) / 1000);
        if (!live)
            return;
        p->web->step = WebPeer::done;
        p->s->fail(p->web->c, proto::err::refused, "refused", now);
        return;
    }
    web_paired(*p, now);
}

void LinkServer::web_paired(Peer& p, int64_t now)
{
    WebPeer& w = *p.web;
    web_->pair_cool.clear(w.ip);
    w.token = web_->new_id();
    if (!w.token)
        return p.s->close("random");
    w.step = WebPeer::paired;
    auto seal = std::make_unique<WebSeal>(w.op->key, false);
    w.seal = seal.get();
    p.s->web_seal(std::move(seal));
    p.s->web_left(proto::webAccountMs, now);
    LinkWriter r;
    r.u32(proto::tag::WEB_PAIR_END_reply::tokenId, w.token);
    p.s->reply(w.c, r, now);
}

void LinkServer::web_account(Peer& p, LinkCommand& c, int64_t now)
{
    WebPeer& w = *p.web;
    auto wipe_body = [&] {
        for (LinkField& f : c.body.fields)
            link_wipe(&f.s[0], f.s.size());
    };
    if (!c.sealed || w.step != WebPeer::paired) {
        wipe_body();
        p.s->fail(c, proto::err::refused, "refused", now);
        return;
    }
    if (w.usb && !web_->committing() && !web_usb_open(p)) {
        wipe_body();
        w.step = WebPeer::done;
        link_wipe(w.op->pad.data(), w.op->pad.size());
        p.s->fail(c, proto::err::refused, "refused", now);
        return;
    }
    w.step = WebPeer::done;
    WebPad pad = w.op->pad, v{};
    link_wipe(w.op->pad.data(), w.op->pad.size());
    if (web_->committing() || !w.token || web_->token(w.token)) {
        wipe_body();
        link_wipe(pad.data(), pad.size());
        p.s->fail(c, proto::err::busy, "busy", now);
        return;
    }
    WebAccount a;
    const WebAccount* had = web_->account();
    a.user = c.body.str("user");
    a.iterations = (uint32_t)c.body.u("iterations");
    bool ok = !a.user.empty() && web_clean(a.user) == a.user && take(c, "salt", a.salt) &&
              (!had || had->salt != a.salt) && a.iterations >= (uint32_t)proto::webIterationsMin &&
              a.iterations <= (uint32_t)proto::webIterationsMax && take(c, "verifier", v);
    wipe_body();
    for (size_t i = 0; i < v.size(); i++)
        v[i] ^= pad[i];
    memcpy(a.w0.data(), v.data(), a.w0.size());
    memcpy(a.L.data(), v.data() + a.w0.size(), a.L.size());
    link_wipe(v.data(), v.size());
    link_wipe(pad.data(), pad.size());
    ok = ok && web_scalar(a.w0.data(), a.w0.size()) && web_point(a.L.data(), a.L.size());
    if (!ok) {
        p.s->fail(c, proto::err::badValue, "refused", now);
        return;
    }
    bool reset = had != nullptr;
    web_->keep();
    web_->set_account(a);
    if (reset)
        web_->drop_tokens();
    web_->add(w.token, w.op->token, w.label, app_.link_wall(), &w.evicted);
    w.reset = reset;
    web_defer(p, c, WebPeer::account, web_->commit(w.token));
}

void LinkServer::web_login_info(Peer& p, LinkCommand& c, int64_t now)
{
    if (p.web->step != WebPeer::idle) {
        p.s->fail(c, proto::err::refused, "refused", now);
        return;
    }
    std::string user = web_fold(c.body.str("user"));
    const WebAccount* a = web_->account();
    WebKey salt{}, w0{};
    WebPoint L{};
    uint32_t it = a ? a->iterations : (uint32_t)proto::webIterationsMin;
    bool ok = web_->fake(user, salt, w0, L);
    link_wipe(w0.data(), w0.size());
    if (!ok) {
        p.s->fail(c, proto::err::busy, "busy", now);
        return;
    }
    if (a && web_fold(a->user) == user)
        salt = a->salt;
    namespace t = proto::tag::WEB_LOGIN_INFO_reply;
    LinkWriter r;
    r.bytes(t::salt, salt.data(), salt.size()).u32(t::iterations, it);
    p.s->reply(c, r, now);
}

void LinkServer::web_login_begin(Peer& p, LinkCommand& c, int64_t now)
{
    WebPeer& w = *p.web;
    auto op = std::make_shared<WebOp>();
    if (w.step != WebPeer::idle) {
        p.s->fail(c, proto::err::refused, "refused", now);
        return;
    }
    if (!take(c, "share", op->x) || !web_point(op->x.data(), op->x.size())) {
        p.s->fail(c, proto::err::badValue, "refused", now);
        return;
    }
    if (!web_room(p, 0, now)) {
        p.s->fail(c, proto::err::busy, "full", now);
        return;
    }
    int64_t t = clock_().boot;
    if (web_->login_cool.until(w.ip, t) || web_->cap.until(t)) {
        p.s->fail(c, proto::err::busy, "wait", now);
        return;
    }
    if (web_->login_cool.full(w.ip, t)) {
        web_->cap.guess(t);
        p.s->fail(c, proto::err::busy, "wait", now);
        return;
    }
    WebKey salt{};
    op->id_p = web_fold(c.body.str("user"));
    if ((web_login_ && !web_login_->ready()) || !web_->fake(op->id_p, salt, op->w0, op->L)) {
        p.s->fail(c, proto::err::busy, "busy", now);
        return;
    }
    if (int64_t until = web_->cap.guess(t))
        fprintf(stderr, "funeos: web logins slowed for %lld s, %zu guesses in 10 min\n", (long long)(until - t) / 1000,
                web_->cap.guesses(t));
    if (int64_t until = web_->login_cool.fail(w.ip, t))
        fprintf(stderr, "funeos: web logins from %s wait %lld s\n", w.ip.c_str(), (long long)(until - t) / 1000);
    op->id_v = bytes_of(web_->id().data(), web_->id().size());
    const WebAccount* a = web_->account();
    w.known = a && web_fold(a->user) == op->id_p;
    if (w.known) {
        op->w0 = a->w0;
        op->L = a->L;
    }
    web_login_ = web_->run([](WebOp& o) { return web_spake(kWebContext, o, nullptr); }, op);
    web_defer(p, c, WebPeer::spake, op);
}

void LinkServer::web_login_end(Peer& p, LinkCommand& c, int64_t now)
{
    WebPeer& w = *p.web;
    if (!hello_.boot_id) {
        fprintf(stderr, "funeos: web: no boot id for this start, WEB_LOGIN_END refused\n");
        p.s->fail(c, proto::err::refused, "refused", now);
        return;
    }
    if (w.step != WebPeer::proof) {
        p.s->fail(c, proto::err::refused, "refused", now);
        return;
    }
    w.step = WebPeer::done;
    WebKey confirm{};
    if (!take(c, "confirm", confirm)) {
        p.s->fail(c, proto::err::badValue, "refused", now);
        return;
    }
    std::shared_ptr<WebOp> op = std::move(w.op);
    bool match = web_same(confirm.data(), op->confirm_p.data(), confirm.size());
    link_wipe(confirm.data(), confirm.size());
    const WebAccount* a = web_->account();
    WebKey none{};
    bool same = web_same((a ? a->w0 : none).data(), op->w0.data(), op->w0.size()) && w.known;
    if (!match || !same) {
        p.s->fail(c, proto::err::refused, "refused", now);
        return;
    }
    web_->login_cool.clear(w.ip);
    web_signin();
    std::string tail = bytes_of(w.nonce.data(), w.nonce.size()) + boot_le(hello_.boot_id);
    bool remember = c.body.u("remember");
    WebKey cur{};
    const uint8_t* k = op->shared.data();
    size_t kn = op->shared.size();
    bool ok = web_derive(nullptr, 0, k, kn, "funeos-web key 1" + tail, w.key.data(), w.key.size()) &&
              (!remember || web_derive(nullptr, 0, k, kn, "funeos-web token 1", cur.data(), cur.size()));
    link_wipe(op->shared.data(), op->shared.size());
    uint32_t id = ok && remember ? web_->new_id() : 0;
    if (!ok || (remember && !id)) {
        link_wipe(cur.data(), cur.size());
        link_wipe(w.key.data(), w.key.size());
        return p.s->close(ok ? "random" : "derive");
    }
    if (!remember) {
        web_key(p, w.key, false);
        w.step = WebPeer::authed;
        if (!web_seat(p, now))
            return web_full(p, c, now);
        LinkWriter r;
        r.str(proto::tag::WEB_LOGIN_END_reply::name, app_.dev_name());
        p.s->reply(c, r, now);
        return;
    }
    if (!web_room(p, 0, now)) {
        link_wipe(cur.data(), cur.size());
        link_wipe(w.key.data(), w.key.size());
        return web_full(p, c, now);
    }
    w.token = id;
    std::shared_ptr<WebOp> write = web_->admit(id, cur, web_clean(c.body.str("label")), app_.link_wall());
    link_wipe(cur.data(), cur.size());
    web_defer(p, c, WebPeer::remember, write);
}

void LinkServer::web_auth(Peer& p, LinkCommand& c, int64_t now)
{
    WebPeer& w = *p.web;
    if (!hello_.boot_id) {
        fprintf(stderr, "funeos: web: no boot id for this start, WEB_AUTH refused\n");
        p.s->fail(c, proto::err::refused, "refused", now);
        return;
    }
    if (w.step != WebPeer::idle) {
        p.s->fail(c, proto::err::refused, "refused", now);
        return;
    }
    WebKey proof{};
    if (!take(c, "proof", proof)) {
        p.s->fail(c, proto::err::badValue, "refused", now);
        return;
    }
    uint32_t id = (uint32_t)c.body.u("tokenId");
    if (!web_room(p, id, now)) {
        p.s->fail(c, proto::err::busy, "full", now);
        return;
    }
    WebToken* t = web_->token(id);
    const WebToken* held = t ? t : web_->evicting(id);
    uint8_t want[32];
    auto by = [&](const WebKey& k) {
        return web_proof(k, w.nonce.data(), hello_.boot_id, want) && web_same(want, proof.data(), sizeof want);
    };
    WebKey none{};
    bool cur = by(t ? t->cur : none), next = by(t && t->has_next ? t->next : none),
         old = by(held && held->has_old ? held->old : none);
    next = next && t && t->has_next;
    old = old && held && held->has_old;
    link_wipe(want, sizeof want);
    if (!t || (!cur && !next)) {
        if (old) {
            web_->drop(id);
            web_bye([id](const Peer& o) { return o.web->token == id; }, proto::val::BYE_REASON::refused, now);
            web_->save();
            fprintf(stderr, "funeos: web browser %u removed, old token\n", id);
        }
        p.s->fail(c, proto::err::refused, "refused", now);
        return;
    }
    web_signin();
    WebKey fresh{};
    const WebKey& base = next ? t->next : t->cur;
    if (!web_derive(nullptr, 0, base.data(), base.size(), "funeos-web rot 1" + bytes_of(w.nonce.data(), w.nonce.size()),
                    fresh.data(), fresh.size()))
        return p.s->close("derive");
    if (next) {
        t->old = t->cur;
        t->has_old = true;
        t->cur = t->next;
    }
    t->next = fresh;
    link_wipe(fresh.data(), fresh.size());
    t->has_next = true;
    t->last = app_.link_wall();
    web_->touched();
    w.next = t->next;
    w.token = id;
    web_defer(p, c, WebPeer::auth, web_->save());
}

void LinkServer::web_key(Peer& p, const WebKey& key, bool hold)
{
    auto seal = std::make_unique<WebSeal>(key, hold);
    p.web->seal = seal.get();
    p.s->web_seal(std::move(seal));
    p.s->web_authed();
    link_wipe(p.web->key.data(), p.web->key.size());
}

bool LinkServer::web_bound(Peer& p, uint32_t token, int64_t now)
{
    p.device = "web:" + std::to_string(token);
    web_bye([&](const Peer& o) { return &o != &p && o.web->token == token; }, proto::val::BYE_REASON::replaced, now);
    return web_seat(p, now);
}

bool LinkServer::web_room(const Peer& p, uint32_t token, int64_t now) const
{
    size_t n = 0;
    bool idle = false;
    for (const auto& o : peers_) {
        if (o.get() == &p || !o->web || o->s->ending() || o->s->web_pending() || (token && o->web->token == token))
            continue;
        n++;
        idle = idle || now - o->web->used >= kWebCapIdleMs;
    }
    return n < (size_t)board::kWebPeers || idle;
}

bool LinkServer::web_seat(Peer& p, int64_t now)
{
    Peer* idle = nullptr;
    size_t n = 0;
    for (auto& o : peers_) {
        if (o.get() == &p || !o->web || o->s->ending() || o->s->web_pending())
            continue;
        n++;
        if (now - o->web->used >= kWebCapIdleMs && (!idle || o->web->used < idle->web->used))
            idle = o.get();
    }
    if (n < (size_t)board::kWebPeers)
        return true;
    if (!idle) {
        log_event("funeos: web session %u refused, %d at the cap, none idle\n", p.gen, board::kWebPeers);
        return false;
    }
    log_event("funeos: web session %u closed for session %u, %d at the cap\n", idle->gen, p.gen, board::kWebPeers);
    idle->s->bye(proto::val::BYE_REASON::refused, now);
    return n <= (size_t)board::kWebPeers;
}

void LinkServer::web_evicted(WebPeer& w, int64_t now)
{
    uint32_t id = w.evicted.id;
    w.evicted = WebToken();
    if (id)
        web_bye([id](const Peer& o) { return o.web->token == id; }, proto::val::BYE_REASON::refused, now);
}

void LinkServer::web_full(Peer& p, const LinkCommand& c, int64_t now)
{
    p.s->fail(c, proto::err::busy, "full", now);
    p.s->bye(proto::val::BYE_REASON::refused, now);
}

void LinkServer::web_use(Peer& p, const LinkCommand& c, int64_t now)
{
    namespace m = proto::msg;
    switch (c.type) {
    case m::TRANSPORT:
    case m::VOLUME:
    case m::PLAY:
    case m::QUEUE_OP:
    case m::LIB_GET:
    case m::SET:
    case m::DRAFT:
    case m::EQ_SET:
    case m::PL_EDIT:
    case m::CARD_LIST:
    case m::CARD_OP:
    case m::CARD_PUT:
    case m::CARD_DATA:
    case m::CARD_MARK:
    case m::CARD_END:
    case m::CARD_PLAN:
    case m::WEB_PLAY:
    case m::LOGS_GET:
    case m::CARD_GET:
    case m::TAG_GET:
    case m::TAG_SET:
    case m::TAG_FIND:
    case m::TAG_SONGS:
    case m::SYNC_CFG:
    case m::SYNC_RUN:
        p.web->used = now;
        return;
    case m::WEB_PLAYED:
        if (c.body.u("playing"))
            p.web->used = now;
        return;
    case m::ADDR_OP:
        if (c.body.u("cmd") != proto::val::ADDR_CMD::page)
            p.web->used = now;
        return;
    default:
        return;
    }
}

bool LinkServer::web_admit(const std::string& ip, int64_t now)
{
    if (!web_ || !web_->ready() || board::kWebPeers <= 0)
        return false;
    for (auto it = web_opens_.begin(); it != web_opens_.end();) {
        std::deque<int64_t>& q = it->second;
        while (!q.empty() && now - q.front() >= proto::refuseWindowMs)
            q.pop_front();
        it = q.empty() ? web_opens_.erase(it) : std::next(it);
    }
    while (!web_all_.empty() && now - web_all_.front() >= proto::refuseWindowMs)
        web_all_.pop_front();
    if (web_all_.size() < kWebOpensMax)
        web_all_said_ = false;
    if (web_all_.size() >= kWebOpensMax || (!web_opens_.count(ip) && web_opens_.size() >= kWebIpsMax)) {
        if (!web_all_said_)
            fprintf(stderr, "funeos: web opens refused, %zu in %d s from %zu addresses\n", web_all_.size(),
                    (int)(proto::refuseWindowMs / 1000), web_opens_.size());
        web_all_said_ = true;
        return false;
    }
    std::deque<int64_t>& q = web_opens_[ip];
    q.push_back(now);
    if (q.size() > (size_t)proto::refuseCount) {
        if (q.size() == (size_t)proto::refuseCount + 1)
            fprintf(stderr, "funeos: web opens from %s refused, over %d in %d s\n", ip.c_str(), (int)proto::refuseCount,
                    (int)(proto::refuseWindowMs / 1000));
        return false;
    }
    web_all_.push_back(now);
    Peer* old = nullptr;
    size_t pending = 0;
    for (auto& o : peers_) {
        if (!o->web || o->s->ending() || !o->s->web_pending())
            continue;
        pending++;
        if (!o->web->spared() && (!old || o->gen < old->gen))
            old = o.get();
    }
    if (pending < kWebPending)
        return true;
    if (!old)
        return false;
    log_event("funeos: web session %u closed for a new open from %s, %zu pending\n", old->gen, ip.c_str(), pending);
    old->s->close("pending");
    return true;
}

void LinkServer::web_end(int64_t now)
{
    web_ask_ = WebAsk();
    web_arm_ = false;
    web_usb_host_.clear();
    web_bye([](const Peer&) { return true; }, proto::val::BYE_REASON::refused, now);
}

size_t LinkServer::web_sessions() const
{
    size_t n = 0;
    for (const auto& o : peers_)
        n += o->web && !o->s->ending() && !o->s->web_pending();
    return n;
}

bool LinkServer::web_slowed(size_t& tries, int64_t& wait, std::vector<std::string>& ips)
{
    int64_t t = clock_().boot, until = web_ ? web_->cap.until(t) : 0;
    if (!until)
        return false;
    wait = until - t;
    tries = web_->cap.guesses(t);
    ips = web_->login_cool.recent();
    if (ips.size() > kWebSlowIps)
        ips.resize(kWebSlowIps);
    return true;
}

int64_t LinkServer::web_used() const
{
    int64_t t = -1;
    for (const auto& o : peers_)
        if (o->web && !o->s->ending() && !o->s->web_pending())
            t = std::max(t, o->web->used);
    return t;
}

void LinkServer::web_bye(const std::function<bool(const Peer&)>& which, uint8_t reason, int64_t now)
{
    for (auto& o : peers_)
        if (o->web && !o->s->closed() && which(*o))
            o->s->bye(reason, now);
}

void LinkServer::web_forget(uint32_t id, int64_t now)
{
    if (!web_ || !id)
        return;
    web_->drop(id);
    web_bye([id](const Peer& o) { return o.web->token == id; }, proto::val::BYE_REASON::refused, now);
    web_->save();
}

void LinkServer::web_forget_all(int64_t now)
{
    if (!web_)
        return;
    web_->drop_tokens();
    web_bye([](const Peer& o) { return o.web->token != 0; }, proto::val::BYE_REASON::refused, now);
    web_->save();
}

void LinkServer::web_drop_account(int64_t now)
{
    if (!web_)
        return;
    web_->drop_account();
    web_->drop_tokens();
    web_usb_seen();
    web_bye([](const Peer&) { return true; }, proto::val::BYE_REASON::refused, now);
    web_->save();
}

void LinkServer::web_done(Peer& p, int64_t now)
{
    WebPeer& w = *p.web;
    WebOp& o = *w.op;
    if (!o.ok && w.step == WebPeer::sas) {
        w.step = WebPeer::done;
        int64_t t = clock_().boot, until = web_->pair_cool.fail(w.ip, t);
        fprintf(stderr, "funeos: web pairing from %s refused, key, wait %lld s\n", w.ip.c_str(),
                (long long)(until > t ? until - t : 0) / 1000);
        p.s->fail(w.c, proto::err::refused, "refused", now);
        return;
    }
    if (!o.ok && w.step == WebPeer::sealing)
        return p.s->close("store");
    if (!o.ok) {
        fprintf(stderr, "funeos: web session %u step %d failed\n", p.gen, (int)w.step);
        if (w.step == WebPeer::remember)
            link_wipe(w.key.data(), w.key.size());
        w.evicted = WebToken();
        w.step = WebPeer::done;
        p.s->fail(w.c, proto::err::busy, "busy", now);
        return;
    }
    LinkWriter r;
    switch (w.step) {
    case WebPeer::begin:
        w.step = WebPeer::end;
        r.bytes(proto::tag::WEB_PAIR_BEGIN_reply::key, o.pd.data(), o.pd.size())
            .bytes(proto::tag::WEB_PAIR_BEGIN_reply::nonce, o.nd.data(), o.nd.size());
        p.s->reply(w.c, r, now);
        p.s->web_left(proto::webPairEndMs, now);
        return;
    case WebPeer::sas: {
        if (w.usb && !web_usb_open(p)) {
            w.step = WebPeer::done;
            link_wipe(o.pad.data(), o.pad.size());
            p.s->fail(w.c, proto::err::refused, "refused", now);
            return;
        }
        if (w.usb) {
            web_paired(p, now);
            return;
        }
        if (web_ask_.gen) {
            w.step = WebPeer::done;
            p.s->fail(w.c, proto::err::busy, "busy", now);
            return;
        }
        char sas[16];
        snprintf(sas, sizeof sas, "%06u", (unsigned)o.sas);
        w.step = WebPeer::ask;
        web_ask_.gen = p.gen;
        web_ask_.label = w.label;
        web_ask_.ip = w.ip;
        web_ask_.sas = sas;
        web_ask_.reset = web_->account() != nullptr;
        web_ask_.until = now + proto::svcReplyMs - kLinkSvcMarginMs;
        return;
    }
    case WebPeer::account:
        w.step = WebPeer::authed;
        p.s->web_authed();
        if (w.usb) {
            web_usb_made_ = true;
            web_usb_label_ = w.label;
        }
        if (w.reset)
            web_bye([&](const Peer& x) { return &x != &p; }, proto::val::BYE_REASON::refused, now);
        web_evicted(w, now);
        if (!web_bound(p, w.token, now))
            return web_full(p, w.c, now);
        r.u32(proto::tag::WEB_ACCOUNT_reply::tokenId, w.token)
            .str(proto::tag::WEB_ACCOUNT_reply::name, app_.dev_name());
        p.s->reply(w.c, r, now);
        return;
    case WebPeer::spake:
        w.step = WebPeer::proof;
        r.bytes(proto::tag::WEB_LOGIN_BEGIN_reply::share, o.y.data(), o.y.size())
            .bytes(proto::tag::WEB_LOGIN_BEGIN_reply::confirm, o.confirm_v.data(), o.confirm_v.size());
        p.s->reply(w.c, r, now);
        return;
    case WebPeer::remember:
        w.step = WebPeer::authed;
        web_key(p, w.key, false);
        if (!web_bound(p, w.token, now)) {
            web_->unadmit(w.token);
            web_->save();
            return web_full(p, w.c, now);
        }
        r.str(proto::tag::WEB_LOGIN_END_reply::name, app_.dev_name())
            .u32(proto::tag::WEB_LOGIN_END_reply::tokenId, w.token);
        p.s->reply(w.c, r, now);
        return;
    case WebPeer::auth:
        w.step = WebPeer::authed;
        if (!web_derive(nullptr, 0, w.next.data(), w.next.size(),
                        "funeos-web key 1" + bytes_of(w.nonce.data(), w.nonce.size()) + boot_le(hello_.boot_id),
                        w.key.data(), w.key.size()))
            return p.s->close("derive");
        web_key(p, w.key, true);
        w.confirm = true;
        if (!web_bound(p, w.token, now))
            return web_full(p, w.c, now);
        r.str(proto::tag::WEB_AUTH_reply::name, app_.dev_name());
        p.s->reply(w.c, r, now);
        return;
    case WebPeer::sealing:
        w.step = WebPeer::authed;
        w.seal->release();
        return;
    default:
        return;
    }
}

LinkWriter LinkServer::scrob_body(const LinkScrobState& st, int64_t now) const
{
    namespace t = proto::tag::WEB_SCROB;
    namespace g = proto::tag::WEB_SCROB_GET_reply;
    namespace r = proto::tag::ScrobSvcRow;
    static_assert(t::svc == g::svc && t::pair == g::pair && t::online == g::online && t::sign == g::sign &&
                  t::tokenGen == g::tokenGen && t::leftMs == g::leftMs);
    LinkWriter w;
    for (int s = 0; s < 2; s++) {
        LinkWriter x;
        x.u8(r::service, (uint8_t)s).u8(r::row, st.svc[s].row);
        if (!st.svc[s].user.empty())
            x.str(r::user, st.svc[s].user);
        w.rec(t::svc, x);
    }
    w.flag(t::pair, st.pair).flag(t::online, st.online).u8(t::sign, st.sign).u32(t::tokenGen, st.token_gen);
    if (st.expires_at > now)
        w.u32(t::leftMs, (uint32_t)std::min<int64_t>(st.expires_at - now, UINT32_MAX));
    return w;
}

void LinkServer::scrob_get(Peer& p, LinkCommand& c, int64_t now)
{
    if (!sign_) {
        p.s->fail(c, proto::err::off, link_err_text(proto::err::off), now);
        return;
    }
    p.web->scrob_on = true;
    p.web->scrob_seq = sign_->web_seq();
    p.s->reply(c, scrob_body(sign_->web_state(), now), now);
}

void LinkServer::scrob_reply(Peer& p, const LinkCommand& c, int64_t now)
{
    namespace t = proto::tag::WEB_SCROB_LASTFM_reply;
    LinkScrobState st = sign_->web_state();
    LinkWriter w;
    w.u8(t::sign, st.sign).u32(t::tokenGen, st.token_gen);
    if (st.expires_at > now)
        w.u32(t::leftMs, (uint32_t)std::min<int64_t>(st.expires_at - now, UINT32_MAX));
    std::string key, token;
    if (st.sign == proto::val::WEB_SCROB_SIGN::pending && p.web && p.web->seal && sign_->web_link(key, token)) {
        std::string l;
        l.reserve(key.size() + token.size());
        l.append(key).append(token);
        if (l.size() <= kWebPadMax && p.web->seal->pad(1, c.ctr, t::link, (uint8_t*)&l[0], l.size()))
            w.bytes(t::link, l.data(), l.size());
        else
            fprintf(stderr, "funeos: web scrobble lastfm link not padded, sent without it\n");
        link_wipe(&l[0], l.size());
    }
    link_wipe(&key[0], key.size());
    link_wipe(&token[0], token.size());
    p.s->reply(c, w, now);
}

void LinkServer::scrob_lastfm(Peer& p, LinkCommand& c, int64_t now)
{
    if (!sign_) {
        p.s->fail(c, proto::err::off, link_err_text(proto::err::off), now);
        return;
    }
    bool start = c.body.u("start") != 0;
    uint8_t r = sign_->web_lastfm(start);
    if (r) {
        p.s->fail(c, r, link_err_text(r), now);
        return;
    }
    if (start && !lfm_ask_.gen && sign_->web_state().sign == proto::val::WEB_SCROB_SIGN::starting) {
        lfm_ask_.gen = p.gen;
        lfm_ask_.c = LinkCommand();
        lfm_ask_.c.type = c.type;
        lfm_ask_.c.flags = c.flags;
        lfm_ask_.c.seq = c.seq;
        lfm_ask_.c.ctr = c.ctr;
        lfm_ask_.drop_at = now + proto::svcReplyMs - kLinkSvcMarginMs;
        c.deferred = true;
        return;
    }
    scrob_reply(p, c, now);
}

void LinkServer::scrob_lb(Peer& p, LinkCommand& c, int64_t now)
{
    const LinkField* f = c.body.get("token");
    uint8_t code = 0;
    if (!sign_)
        code = proto::err::off;
    else if (!c.sealed || !p.web->seal)
        code = proto::err::refused;
    else if (!f || f->s.empty() || f->s.size() > kLinkScrobTokenMax)
        code = proto::err::badValue;
    else if (lb_ask_.gen)
        code = proto::err::busy;
    std::string token;
    if (!code) {
        token = f->s;
        if (!p.web->seal->pad(0, c.ctr, proto::tag::WEB_SCROB_LB::token, (uint8_t*)&token[0], token.size()))
            code = proto::err::refused;
    }
    for (LinkField& x : c.body.fields)
        link_wipe(&x.s[0], x.s.size());
    int r = code ? code : sign_->web_lb(token);
    link_wipe(&token[0], token.size());
    if (r == kLinkWait) {
        lb_ask_.gen = p.gen;
        lb_ask_.c = LinkCommand();
        lb_ask_.c.type = c.type;
        lb_ask_.c.flags = c.flags;
        lb_ask_.c.seq = c.seq;
        lb_ask_.drop_at = now + proto::svcReplyMs - kLinkSvcMarginMs;
        c.deferred = true;
        return;
    }
    if (r)
        p.s->fail(c, (uint8_t)r, link_err_text((uint8_t)r), now);
    else
        p.s->reply(c, LinkWriter(), now);
}

void LinkServer::scrob_out(Peer& p, LinkCommand& c, int64_t now)
{
    uint8_t r = sign_ ? sign_->web_out((int)c.body.u("service")) : proto::err::off;
    if (r)
        p.s->fail(c, r, link_err_text(r), now);
    else
        p.s->reply(c, LinkWriter(), now);
}

void LinkServer::scrob_web(int64_t now) { scrob_tick(now, true); }

void LinkServer::scrob_tick(int64_t now, bool flush)
{
    if (!sign_ || !web_)
        return;
    auto live = [&](uint32_t gen) {
        Peer* p = peer(gen);
        return p && !p->s->closed() ? p : nullptr;
    };
    auto sent = [&](Peer& p) {
        if (flush && !ticking_ && p.s->open())
            tick(p, now);
    };
    if (lfm_ask_.gen) {
        Peer* p = live(lfm_ask_.gen);
        if (!p || sign_->web_state().sign != proto::val::WEB_SCROB_SIGN::starting || now >= lfm_ask_.drop_at) {
            LinkCommand c = lfm_ask_.c;
            lfm_ask_ = ScrobAsk();
            if (p) {
                scrob_reply(*p, c, now);
                sent(*p);
            }
        }
    }
    if (lb_ask_.gen) {
        Peer* p = live(lb_ask_.gen);
        std::string user;
        int r = sign_->web_lb_result(user);
        if (r != kLinkWait || !p || now >= lb_ask_.drop_at) {
            LinkCommand c = lb_ask_.c;
            lb_ask_ = ScrobAsk();
            if (r == kLinkWait)
                r = proto::err::busy;
            if (p && r) {
                p->s->fail(c, (uint8_t)r, link_err_text((uint8_t)r), now);
                sent(*p);
            } else if (p) {
                LinkWriter w;
                w.str(proto::tag::WEB_SCROB_LB_reply::user, user);
                p->s->reply(c, w, now);
                sent(*p);
            }
        }
    }
    uint32_t seq = sign_->web_seq();
    LinkWriter w;
    bool made = false;
    std::vector<uint32_t> told;
    for (auto& p : peers_) {
        if (!p->web || !p->web->scrob_on || p->web->scrob_seq == seq || p->s->closed() || p->s->ending() ||
            p->s->web_pending())
            continue;
        if (!made) {
            w = scrob_body(sign_->web_state(), now);
            made = true;
        }
        p->s->push(proto::msg::WEB_SCROB, w, now);
        p->web->scrob_seq = seq;
        told.push_back(p->gen);
    }
    for (uint32_t g : told)
        if (Peer* p = live(g))
            sent(*p);
}

LinkWriter LinkServer::sync_body() const
{
    namespace t = proto::tag::SYNC_VIEW;
    namespace g = proto::tag::SYNC_INFO_reply;
    namespace sl = proto::tag::SyncLine;
    namespace sk = proto::tag::SyncKind;
    static_assert(t::grouped == g::grouped && t::goes == g::goes && t::held == g::held && t::now == g::now &&
                  t::mode == g::mode && t::from == g::from && t::removes == g::removes && t::differ == g::differ &&
                  t::line == g::line && t::kind == g::kind && t::no == g::no && t::noRev == g::noRev);
    LinkSyncView v = app_.link_sync();
    LinkWriter w;
    w.flag(t::grouped, v.grouped).flag(t::goes, v.goes).flag(t::held, v.held).str(t::now, v.now).u8(t::mode, v.mode);
    if (!v.from.empty())
        w.str(t::from, v.from);
    w.flag(t::removes, v.removes).u32(t::differ, v.differ);
    for (const LinkSyncLine& l : v.lines) {
        LinkWriter x;
        x.str(sl::name, l.name).str(sl::text, l.text);
        w.rec(t::line, x);
    }
    for (const LinkSyncKind& k : v.kinds) {
        LinkWriter x;
        x.str(sk::key, k.key).str(sk::title, k.title).flag(sk::on, k.on);
        w.rec(t::kind, x);
    }
    w.str(t::no, v.no).u32(t::noRev, v.no_rev);
    return w;
}

void LinkServer::sync_info(Peer& p, LinkCommand& c, int64_t now)
{
    if (!app_.link_sync_web()) {
        p.s->fail(c, proto::err::off, link_err_text(proto::err::off), now);
        return;
    }
    p.web->sync_on = c.body.u("watch") != 0;
    LinkWriter w = sync_body();
    p.web->sync_at = now;
    p.web->sync_sent = w.data();
    p.s->reply(c, w, now);
}

void LinkServer::sync_cfg(Peer& p, LinkCommand& c, int64_t now)
{
    LinkResult r = app_.link_sync_cfg(c.body);
    log_info("funeos: web sync settings, %s\n", r.code ? link_err_text(r.code) : "ok");
    if (r.code)
        p.s->fail(c, r.code, r.text ? r.text : link_err_text(r.code), now);
    else
        p.s->reply(c, LinkWriter(), now);
}

void LinkServer::sync_tick(int64_t now)
{
    auto watches = [](const Peer& p) { return p.web && p.web->sync_on && !p.s->closed() && !p.s->ending(); };
    bool any = false;
    for (const auto& p : peers_)
        any = any || watches(*p);
    app_.link_sync_watch(any);
    LinkWriter w;
    bool made = false;
    for (const auto& p : peers_) {
        if (!watches(*p))
            continue;
        if (now - p->web->sync_at >= proto::pushGateMs && !p->s->web_pending()) {
            if (!made)
                w = sync_body();
            made = true;
            p->web->sync_at = now;
            if (app_.link_sync_copies())
                p->web->used = now;
            if (w.data() != p->web->sync_sent && p->s->push(proto::msg::SYNC_VIEW, w, now))
                p->web->sync_sent = w.data();
        }
        int64_t at = std::max(p->web->sync_at, now - proto::pushGateMs + 1) + proto::pushGateMs;
        if (next_at_ < 0 || at < next_at_)
            next_at_ = at;
    }
}

LinkWriter LinkServer::addr_head(const LinkAddrView& v) const
{
    namespace t = proto::tag::ADDR_LIST;
    LinkWriter w;
    w.u8(t::kind, proto::val::ADDR_KIND::station).u32(t::rev, v.rev).flag(t::shown, v.shown);
    if (v.playing)
        w.u64(t::playing, v.playing);
    if (!v.line.empty())
        w.str(t::line, v.line);
    return w;
}

LinkResult LinkServer::addr_page(Peer& p, const LinkCommand& c, uint32_t& next, uint32_t& rev, int64_t now)
{
    namespace t = proto::tag::ADDR_LIST;
    namespace r = proto::tag::AddrRow;
    LinkAddrView v = app_.link_addr();
    uint64_t offset = c.body.u("offset");
    if ((offset || c.body.has("rev")) && c.body.u("rev") != v.rev)
        return LinkResult(proto::err::staleRev);
    if (offset > v.rows)
        return LinkResult(proto::err::badValue);
    LinkWriter head = addr_head(v);
    const uint8_t tags[4] = {t::offset, t::total, t::more, t::row};
    uint32_t at = (uint32_t)offset;
    bool ok = pages(p, proto::msg::ADDR_LIST, head, tags, at, v.rows, v.rows, [&](uint32_t i, LinkWriter& w) {
        LinkAddrRow row;
        if (!app_.link_addr_row(i, row))
            return;
        w.u64(r::id, row.id).str(r::name, row.name).str(r::address, row.address);
        if (row.read_only)
            w.flag(r::readOnly, true);
    }, now);
    if (!ok)
        return LinkResult(proto::err::busy);
    WebPeer& w = *p.web;
    w.addr_on = true;
    w.addr_rev = v.rev;
    w.addr_shown = v.shown;
    w.addr_at = now;
    w.addr_sent = head.data();
    next = at < v.rows ? at : 0;
    rev = v.rev;
    return LinkResult();
}

void LinkServer::addr_op(Peer& p, LinkCommand& c, int64_t now)
{
    namespace ac = proto::val::ADDR_CMD;
    namespace t = proto::tag::ADDR_OP_reply;
    const uint64_t cmd = c.body.u("cmd", 255);
    LinkResult r;
    LinkWriter w;
    uint32_t edit = 0;
    if (!app_.link_addr_ok()) {
        r = LinkResult(proto::err::off);
    } else if (cmd > ac::play || c.body.u("kind") != proto::val::ADDR_KIND::station) {
        r = LinkResult(proto::err::badValue);
    } else if (cmd == ac::page) {
        uint32_t next = 0, rev = 0;
        r = addr_page(p, c, next, rev, now);
        w.u32(t::rev, rev);
        if (next)
            w.u32(t::next, next);
    } else if (cmd == ac::play) {
        r = app_.link_addr_play(c.body.u("id"), now);
    } else if (addr_ask_.gen) {
        r = LinkResult(proto::err::busy);
    } else {
        const LinkField *name = c.body.get("name"), *address = c.body.get("address");
        r = app_.link_addr_edit((uint8_t)cmd, c.body.u("id"), name ? &name->s : nullptr,
                                address ? &address->s : nullptr, edit);
    }
    if (cmd != ac::page)
        log_info("funeos: web radio %s, %s\n",
                 cmd == ac::add      ? "add"
                 : cmd == ac::change ? "change"
                 : cmd == ac::remove ? "remove"
                                     : "play",
                 r.code ? r.text ? r.text : link_err_text(r.code) : edit ? "queued" : "ok");
    if (r.code) {
        p.s->fail(c, r.code, r.text ? r.text : link_err_text(r.code), now);
    } else if (edit) {
        addr_ask_.gen = p.gen;
        addr_ask_.token = edit;
        addr_ask_.drop_at = now + proto::svcReplyMs - kLinkSvcMarginMs;
        addr_ask_.c = LinkCommand();
        addr_ask_.c.type = c.type;
        addr_ask_.c.flags = c.flags;
        addr_ask_.c.seq = c.seq;
        c.deferred = true;
    } else {
        p.s->reply(c, w, now);
    }
}

void LinkServer::addr_tick(int64_t now)
{
    if (addr_ask_.gen) {
        Peer* p = peer(addr_ask_.gen);
        p = p && !p->s->closed() ? p : nullptr;
        LinkResult r;
        bool done = app_.link_addr_done(addr_ask_.token, r);
        if (!done && (!p || now >= addr_ask_.drop_at)) {
            app_.link_addr_drop(addr_ask_.token);
            r = LinkResult(proto::err::busy);
            done = true;
        }
        if (done) {
            LinkCommand c = addr_ask_.c;
            addr_ask_ = AddrAsk();
            if (p && r.code)
                p->s->fail(c, r.code, r.text ? r.text : link_err_text(r.code), now);
            else if (p)
                p->s->reply(c, LinkWriter(), now);
        } else if (next_at_ < 0 || addr_ask_.drop_at < next_at_) {
            next_at_ = addr_ask_.drop_at;
        }
    }
    auto watches = [](const Peer& p) {
        return p.web && p.web->addr_on && !p.s->closed() && !p.s->ending() && !p.s->web_pending();
    };
    bool any = false;
    for (const auto& p : peers_)
        any = any || watches(*p);
    app_.link_addr_watch(any);
    if (!any)
        return;
    LinkAddrView v = app_.link_addr();
    LinkWriter w = addr_head(v);
    for (const auto& p : peers_) {
        if (!watches(*p) || w.data() == p->web->addr_sent)
            continue;
        int64_t at = p->web->addr_at + proto::pushGateMs;
        if (v.rev == p->web->addr_rev && v.shown == p->web->addr_shown && now < at) {
            if (next_at_ < 0 || at < next_at_)
                next_at_ = at;
            continue;
        }
        if (!p->s->push(proto::msg::ADDR_LIST, w, now))
            continue;
        p->web->addr_rev = v.rev;
        p->web->addr_shown = v.shown;
        p->web->addr_at = now;
        p->web->addr_sent = w.data();
    }
}

void LinkServer::web_poll(int64_t now)
{
    sync_tick(now);
    addr_tick(now);
    if (cards_) {
        mtp_follow(now);
        area_lists(now);
        moves_owed();
    }
    if (!web_)
        return;
    card_poll(now);
    web_waits(now);
    scrob_tick(now, false);
    file_tick(file_, now);
    file_tick(photo_, now);
    tag_poll(now);
    if (!plays_.empty()) {
        uint32_t g = app_.audible_gen();
        end_plays([g](const WebPlay& w) { return w.play_gen != g; }, "a play start on the device");
    }
    if (cards_) {
        up_poll(now);
        card_prep(now);
    }
    web_->poll();
    if (web_login_ && web_login_->ready())
        web_login_.reset();
    if (web_ask_.gen && (!peer(web_ask_.gen) || now >= web_ask_.until))
        web_answer(false, now);
    for (auto& p : peers_) {
        if (!p->web || p->s->closed())
            continue;
        WebPeer& w = *p->web;
        if (!p->s->ending() && !p->s->web_pending() && now - w.used >= kWebIdleMs) {
            log_event("funeos: web session %u idle %lld min, closed\n", p->gen, (long long)(kWebIdleMs / 60000));
            p->s->bye(proto::val::BYE_REASON::refused, now);
            continue;
        }
        if (w.op && w.waits() && w.op->ready())
            web_done(*p, now);
        if (w.confirm && p->s->web_waiting()) {
            w.confirm = false;
            WebToken* t = web_->token(w.token);
            if (t && t->has_next && web_same(t->next.data(), w.next.data(), w.next.size())) {
                t->old = t->cur;
                t->has_old = true;
                t->cur = t->next;
                t->has_next = false;
                t->last = app_.link_wall();
                web_->touched();
                w.step = WebPeer::sealing;
                w.op = web_->save();
            } else {
                w.seal->release();
            }
        }
    }
    for (uint32_t id : web_->take_evicted())
        web_bye([id](const Peer& o) { return o.web->token == id; }, proto::val::BYE_REASON::refused, now);
}

void LinkServer::web_wake(int64_t now)
{
    if (moves_due()) {
        int64_t at = follow_ ? now + 50 : std::max(moves_at_, now + 1000);
        next_at_ = next_at_ < 0 ? at : std::min(next_at_, at);
    }
    if (area_follow_ || !area_own_.empty() || (!area_moves_.empty() && !app_.link_card_away())) {
        int64_t at = area_follow_ || !area_own_.empty() ? now + 50 : std::max(area_at_, now + 1000);
        next_at_ = next_at_ < 0 ? at : std::min(next_at_, at);
    }
    if (!tag_gets_.empty())
        next_at_ = next_at_ < 0 ? now + 50 : std::min(next_at_, now + 50);
    if (!web_)
        return;
    int64_t t = web_ask_.gen ? web_ask_.until : -1;
    bool drain = false, jobs = false, due = false;
    for (bool area : {false, true}) {
        const StoreJobs& j = store_[area];
        jobs = jobs || j.prep || j.drain || j.sum || j.empty || j.restore;
        due = due || (store(area) && j.drain_due);
        drain = drain || (store(area) && j.drain_due && !app_.dap_audible() && !up_ && !web_streaming() &&
                          (area || (!app_.link_card_busy() && !cards_->cardfw_held())));
    }
    if (web_->committing() || web_->saving() || web_->faking() || !card_waits_.empty() || !web_waits_.empty() ||
        !web_swept_.empty() || file_.job || file_.sent || photo_.job || photo_.sent || jobs || map_ || drain ||
        !up_jobs_.empty() || !put_checks_.empty() || copy_wait_)
        t = t < 0 ? now + 50 : std::min(t, now + 50);
    if (run_.open && !run_.jobs && !up_)
        t = t < 0 ? run_.last + kBatchQuietMs : std::min(t, run_.last + kBatchQuietMs);
    for (const ScrobAsk* a : {&lfm_ask_, &lb_ask_})
        if (a->gen)
            t = t < 0 ? a->drop_at : std::min(t, a->drop_at);
    if ((up_ && up_->held) || !quiet_waits_.empty() || !store_[0].restore_run.ids.empty() ||
        !store_[1].restore_run.ids.empty() ||
        (page_ && store_[0].prep_due && !store_[0].prep && !app_.link_mtp_quiet()))
        t = t < 0 ? now + kQuietLookMs : std::min(t, now + kQuietLookMs);
    if (up_ && up_->open)
        t = t < 0 ? up_->last + kWebUploadIdleMs : std::min(t, up_->last + kWebUploadIdleMs);
    for (const auto& p : peers_) {
        if (!p->web || p->s->closed())
            continue;
        if (!p->s->ending() && !p->s->web_pending())
            t = t < 0 ? p->web->used + kWebIdleMs : std::min(t, p->web->used + kWebIdleMs);
        if (p->state_owed)
            t = t < 0 ? now + proto::pushGateMs : std::min(t, now + proto::pushGateMs);
        if (p->web->confirm && p->s->web_waiting())
            t = now;
        else if (p->web->op && p->web->waits() && !p->web->op->ready())
            t = t < 0 ? now + 50 : std::min(t, now + 50);
    }
    if (due) {
        int64_t boot = clock_().boot;
        for (const WebPlay& w : plays_)
            if (web_live(w, boot)) {
                int64_t at = now + w.seen + proto::webSampleMs * proto::deadIntervals - boot;
                t = t < 0 ? at : std::min(t, at);
            }
    }
    if (t >= 0 && (next_at_ < 0 || t < next_at_))
        next_at_ = t;
}

namespace {

LinkWriter ack_body(uint32_t id, uint8_t code, const std::string& text)
{
    namespace t = proto::tag::CARD_ACK;
    LinkWriter w;
    w.u32(t::id, id).u8(t::code, code);
    if (!text.empty())
        w.str(t::text, text);
    return w;
}

uint8_t ack_code(uint8_t err)
{
    namespace a = proto::val::ABORT_CODE;
    switch (err) {
    case proto::err::noSpace:
        return a::noSpace;
    case proto::err::noCard:
        return a::noCard;
    case proto::err::busy:
        return a::busy;
    case proto::err::badValue:
        return a::offsetMismatch;
    default:
        return a::writeError;
    }
}

std::string ack_text(uint8_t err, const std::string& text)
{
    if (err == proto::err::readOnly)
        return "readOnly";
    if (err == proto::err::busy || err == proto::err::noSpace)
        return text;
    return err == proto::err::noCard ? std::string() : err == proto::err::badValue ? "offset" : "io";
}

const char* end_why(const WebCardJob& job)
{
    return job.code == proto::err::busy && job.text == "hold" ? "hold" : "done";
}

}

bool LinkServer::upload_command(Peer& p, LinkCommand& c, int64_t now)
{
    namespace m = proto::msg;
    if (!cards_)
        return false;
    switch (c.type) {
    case m::CARD_PUT:
        put_cmd(p, c, now);
        return true;
    case m::CARD_DATA:
        data_cmd(p, c, now);
        return true;
    case m::CARD_MARK:
        mark_cmd(p, c, now);
        return true;
    case m::CARD_END: {
        const LinkField* sha = c.body.get("sha256");
        if (!up_ || up_->gen != p.gen || up_->id != (uint32_t)c.body.u("id") || !up_->open) {
            p.s->fail(c, proto::err::refused, "upload stopped", now);
            return true;
        }
        if (!sha || sha->s.size() != 32 || up_->end || up_->sealing) {
            p.s->fail(c, proto::err::badValue, "refused", now);
            return true;
        }
        up_->last = now;
        if (up_->due) {
            up_->end = c;
            up_->end->body = LinkBody();
            up_->sha = sha->s;
            c.deferred = true;
            return true;
        }
        if (!up_wait(p, c, now))
            end_cmd(p, c, sha->s);
        return true;
    }
    default:
        return false;
    }
}

void LinkServer::put_cmd(Peer& p, LinkCommand& c, int64_t now)
{
    const char* text = nullptr;
    if (!c.body.has("path") || !c.body.has("size") || !c.body.has("mtime")) {
        p.s->fail(c, proto::err::badValue, "refused", now);
        return;
    }
    bool area = false;
    if (!store_of(c, area)) {
        p.s->fail(c, proto::err::notFound, "other storage", now);
        return;
    }
    if (uint8_t e = card_gate(text, area)) {
        p.s->fail(c, e, text, now);
        return;
    }
    if (!area && (cards_->cardfw_held() || app_.link_card_ro())) {
        bool ro = !cards_->cardfw_held();
        p.s->fail(c, ro ? proto::err::readOnly : proto::err::busy, ro ? "card read only" : "cardfw", now);
        return;
    }
    if (c.body.u("replace") && (area ? app_.link_area_moves() : app_.link_mtp_moves())) {
        p.s->fail(c, proto::err::busy, "moves", now);
        return;
    }
    if (up_) {
        up_waits_.insert(p.gen);
        p.s->fail(c, proto::err::busy, "upload running", now);
        return;
    }
    if (card_queued(p.gen) >= kWebCardWaits) {
        p.s->fail(c, proto::err::busy, "busy", now);
        return;
    }
    auto q = std::make_shared<WebPutReq>();
    q->path = c.body.str("path");
    q->size = c.body.u("size");
    q->mtime = c.body.i("mtime");
    q->replace = c.body.u("replace") != 0;
    q->restart = c.body.u("restart") != 0;
    q->busy = app_.web_busy();
    q->booked = booked_ && !area ? booked_() : 0;
    UpJob j;
    j.step = UpStep::Check;
    j.area = area;
    j.gen = p.gen;
    j.c = c;
    j.c.body = LinkBody();
    j.q = q;
    j.job = store(area)->put_check(*q);
    put_checks_.push_back(std::move(j));
    c.deferred = true;
}

void LinkServer::data_cmd(Peer& p, const LinkCommand& c, int64_t now)
{
    namespace a = proto::val::ABORT_CODE;
    uint32_t id = (uint32_t)c.body.u("id");
    if (!up_ || up_->gen != p.gen || up_->id != id || !up_->open) {
        log_info("funeos: web data for upload %u dropped, not open\n", id);
        return;
    }
    Upload& u = *up_;
    uint64_t offset = c.body.u("offset"), mark = (uint64_t)proto::fileMarkBytes;
    std::string data = c.body.str("data");
    uint64_t n = data.size();
    if (u.due) {
        up_end(a::badValue, "", "done", now);
        return;
    }
    if (offset != u.next) {
        up_end(a::offsetMismatch, "offset", "done", now);
        return;
    }
    if (!n || n > (uint64_t)proto::fileChunk || offset + n > u.size || offset / mark != (offset + n - 1) / mark) {
        up_end(a::badValue, "", "done", now);
        return;
    }
    u.last = now;
    u.next += n;
    up_data(offset, std::move(data));
}

void LinkServer::up_data(uint64_t offset, std::string data)
{
    Upload& u = *up_;
    uint64_t end = offset + data.size();
    UpJob j;
    j.step = UpStep::Data;
    j.area = u.area;
    j.gen = u.gen;
    j.id = u.id;
    j.part = u.part;
    j.job = store(u.area)->put_data(u.part, offset, std::move(data));
    up_jobs_.push_back(std::move(j));
    u.appends++;
    if (end % (uint64_t)proto::fileMarkBytes == 0)
        u.due = end;
}

void LinkServer::mark_cmd(Peer& p, LinkCommand& c, int64_t now)
{
    const LinkField* sha = c.body.get("sha256");
    if (!up_ || up_->gen != p.gen || up_->id != (uint32_t)c.body.u("id") || !up_->open) {
        p.s->fail(c, proto::err::refused, "upload stopped", now);
        return;
    }
    if (up_->marking) {
        p.s->fail(c, proto::err::busy, "mark running", now);
        return;
    }
    if (!sha || sha->s.size() != 32 || !up_->due || c.body.u("offset") != up_->due) {
        p.s->fail(c, proto::err::badValue, "no mark due", now);
        return;
    }
    up_->last = now;
    up_->marking = true;
    UpJob j;
    j.step = UpStep::Mark;
    j.area = up_->area;
    j.gen = p.gen;
    j.id = up_->id;
    j.c = c;
    j.c.body = LinkBody();
    j.part = up_->part;
    j.job = store(up_->area)->put_mark(up_->part, up_->due, sha->s);
    up_jobs_.push_back(std::move(j));
    c.deferred = true;
}

void LinkServer::end_cmd(Peer& p, LinkCommand& c, const std::string& sha)
{
    Upload& u = *up_;
    u.sealing = true;
    WebOpReq q;
    q.op = proto::val::CARD_OP_KIND::trash;
    q.origin = WebOrigin::Tracks;
    q.paths = {u.path};
    q.peer = p.gen;
    q.busy = app_.web_busy();
    q.queue = app_.web_queue();
    q.snap = app_.link_library();
    UpJob j;
    j.step = UpStep::End;
    j.area = u.area;
    j.gen = p.gen;
    j.id = u.id;
    j.c = c;
    j.c.body = LinkBody();
    j.part = u.part;
    j.job = store(u.area)->put_end(u.part, sha, std::move(q));
    up_jobs_.push_back(std::move(j));
    c.deferred = true;
}

void LinkServer::up_ops(Peer& p, LinkCommand& c, bool cancel, bool area, int64_t now)
{
    namespace f = proto::val::CARD_OP_FAIL;
    std::vector<const LinkField*> ids = c.body.all("upload"), paths = c.body.all("path");
    if (!cancel && (ids.empty() || !paths.empty())) {
        p.s->fail(c, proto::err::badValue, "refused", now);
        return;
    }
    std::vector<UpGone>& gone = up_gone_[p.gen];
    bool open = false, known = !paths.empty();
    std::vector<WebCancel> parts;
    std::vector<std::string> unknown;
    for (const LinkField* x : ids) {
        uint32_t id = (uint32_t)x->u;
        bool mine = up_ && up_->id == id && up_->gen == p.gen && up_->open;
        auto was = std::find_if(gone.begin(), gone.end(), [&](const UpGone& g) { return g.id == id; });
        if (!mine && !cancel) {
            p.s->fail(c, proto::err::refused, "already stopped", now);
            return;
        }
        open = open || mine;
        if (mine || was != gone.end()) {
            bool at = area_ && (mine ? up_->key : was->key) == area_->key();
            if (known && at != area) {
                p.s->fail(c, proto::err::notFound, "other storage", now);
                return;
            }
            area = at;
            known = true;
        }
        if (!mine && was == gone.end())
            unknown.push_back(std::to_string(id));
        else if (!mine)
            parts.push_back({was->name, id, was->key});
    }
    if (cancel) {
        const char* text = nullptr;
        if (uint8_t e = card_gate(text, area)) {
            p.s->fail(c, e, text, now);
            return;
        }
        if (!area && cards_->cardfw_held()) {
            p.s->fail(c, proto::err::busy, "cardfw", now);
            return;
        }
    }
    UpJob j;
    j.step = cancel ? UpStep::Cancel : UpStep::Close;
    j.area = area;
    j.gen = p.gen;
    j.c = c;
    j.c.body = LinkBody();
    if (open) {
        Upload& u = *up_;
        u.part->closed = 1;
        up_keep(p.gen, u.id, u.name, u.key);
        if (cancel)
            parts.push_back({u.name, u.id, u.key});
        log_info("funeos: web upload %s ended: %s\n", u.path.c_str(), cancel ? "cancel" : "close");
        for (RunSess& r : run_.sess)
            if (r.gen == u.gen)
                r.uploading.clear();
        if (u.end)
            p.s->fail(*u.end, proto::err::busy, cancel ? "cancelled" : "closed", now);
        j.part = u.part;
    }
    if (cancel) {
        const RunSess* mine = nullptr;
        for (const RunSess& r : run_.sess)
            if (run_.open && r.gen == p.gen)
                mine = &r;
        std::vector<std::string> dirs, named;
        for (const LinkField* x : paths) {
            named.push_back(x->s);
            if (mine && std::find(mine->dirs.begin(), mine->dirs.end(), x->s) != mine->dirs.end()) {
                dirs.push_back(x->s);
                continue;
            }
            j.paths.push_back(x->s);
            j.whys.push_back(f::notMade);
        }
        if (!dirs.empty() && card_quiet(false, area).code) {
            j.paths.insert(j.paths.end(), dirs.begin(), dirs.end());
            j.whys.insert(j.whys.end(), dirs.size(), f::busy);
            dirs.clear();
        }
        for (std::string& id : unknown) {
            j.paths.push_back(std::move(id));
            j.whys.push_back(f::notFound);
        }
        j.parts = std::make_shared<std::vector<WebCancel>>(std::move(parts));
        j.dirs = std::move(dirs);
        j.named = std::move(named);
        j.job = store(area)->put_cancel(*j.parts, j.dirs, j.named);
    } else {
        j.job = store(area)->put_close(j.part, true);
    }
    if (open) {
        up_.reset();
        run_.last = now;
    }
    up_jobs_.push_back(std::move(j));
    c.deferred = true;
}

void LinkServer::up_end(uint8_t code, const char* text, const char* why, int64_t now)
{
    if (!up_)
        return;
    Upload& u = *up_;
    u.part->closed = 1;
    if (!u.open) {
        if (u.ended.empty())
            u.ended = why;
        return;
    }
    Peer* p = peer(u.gen);
    bool live = p && p->s->open();
    if (u.end && live)
        p->s->fail(*u.end, proto::err::busy, why, now);
    auto seal = std::find_if(up_jobs_.begin(), up_jobs_.end(),
                             [&](const UpJob& x) { return u.sealing && x.step == UpStep::End && x.id == u.id; });
    if (seal != up_jobs_.end()) {
        seal->code = code;
        seal->text = text;
        seal->ended = why;
    } else {
        log_info("funeos: web upload %s ended: %s\n", u.path.c_str(), why);
        if (live && strcmp(why, "session") != 0) {
            p->s->push(proto::msg::CARD_ACK, ack_body(u.id, code, text), now);
            up_keep(u.gen, u.id, u.name, u.key);
        }
    }
    UpJob j;
    j.step = UpStep::Release;
    j.area = u.area;
    j.gen = u.gen;
    j.part = u.part;
    j.job = store(u.area)->put_close(u.part, false);
    up_jobs_.push_back(std::move(j));
    for (RunSess& r : run_.sess)
        if (r.gen == u.gen)
            r.uploading.clear();
    up_.reset();
    run_.last = now;
    up_free(why, now);
}

void LinkServer::up_keep(uint32_t gen, uint32_t id, const std::string& name, uint64_t key)
{
    std::vector<UpGone>& gone = up_gone_[gen];
    gone.push_back({id, name, key});
    if (gone.size() > kWebUpKept)
        gone.erase(gone.begin(), gone.end() - (long)kWebUpKept);
}

void LinkServer::up_free(const char* why, int64_t now)
{
    namespace t = proto::tag::CARD_ACK;
    for (uint32_t gen : up_waits_) {
        Peer* p = peer(gen);
        if (!p || !p->s->open())
            continue;
        LinkWriter w;
        w.u32(t::id, 0).str(t::text, why);
        p->s->push(proto::msg::CARD_ACK, w, now);
    }
    up_waits_.clear();
}

bool LinkServer::up_held(const Peer& p) const
{
    return up_ && up_->open && up_->gen == p.gen && up_->appends >= kWebUpQueue;
}

void LinkServer::up_poll(int64_t now)
{
    namespace a = proto::val::ABORT_CODE;
    if (copy_wait_ && !cards_->copying()) {
        copy_wait_ = false;
        if (!up_)
            up_free(app_.web_store_playing(false) ? "playing" : "done", now);
    } else if (copy_wait_ && app_.web_store_playing(false)) {
        copy_wait_ = false;
        cards_->copy_stop();
        for (uint32_t gen : up_waits_)
            if (Peer* p = peer(gen))
                p->state_owed = p->state_owed || !p->sent.playing;
        if (!up_)
            up_free("playing", now);
    }
    for (size_t i = 0; i < put_checks_.size();) {
        if (!put_checks_[i].job->ready() || dry_held()) {
            i++;
            continue;
        }
        UpJob j = std::move(put_checks_[i]);
        put_checks_.erase(put_checks_.begin() + (long)i);
        Peer* p = peer(j.gen);
        if (!p || !p->s->open())
            continue;
        const WebCardJob& job = *j.job;
        if (job.code) {
            p->s->fail(j.c, job.code, job.text, now);
            continue;
        }
        if (up_) {
            up_waits_.insert(p->gen);
            p->s->fail(j.c, proto::err::busy, "upload running", now);
            continue;
        }
        LinkResult g = card_write(*p, now, true, j.area);
        if (g.code) {
            p->s->fail(j.c, g.code, g.text ? g.text : link_err_text(g.code), now);
            continue;
        }
        up_ = std::make_unique<Upload>();
        Upload& u = *up_;
        if (++up_seq_ == 0)
            up_seq_ = 1;
        u.id = up_seq_;
        u.gen = p->gen;
        u.path = j.q->path;
        u.name = web_part_name(j.q->path, j.q->size, j.q->mtime);
        u.size = j.q->size;
        u.area = j.area;
        u.key = store(u.area)->key();
        u.usb = app_.link_usb();
        u.usb_mtp = app_.link_usb_mtp();
        u.part = std::make_shared<WebPart>();
        j.q->busy = app_.web_busy();
        j.q->booked = booked_ && !u.area ? booked_() : 0;
        UpJob o;
        o.step = UpStep::Open;
        o.area = u.area;
        o.gen = p->gen;
        o.id = u.id;
        o.c = j.c;
        o.part = u.part;
        o.q = j.q;
        o.job = store(u.area)->put_open(*j.q, u.part);
        up_jobs_.push_back(std::move(o));
    }
    while (!up_jobs_.empty() && up_jobs_.front().job->ready()) {
        UpJob j = std::move(up_jobs_.front());
        up_jobs_.erase(up_jobs_.begin());
        const WebCardJob& job = *j.job;
        Peer* p = peer(j.gen);
        bool live = p && p->s->open();
        bool cur = up_ && up_->id == j.id && j.id;
        store_[j.area].drain_due = store_[j.area].drain_due || job.more;
        switch (j.step) {
        case UpStep::Open: {
            std::string ended = cur ? up_->ended : std::string("session");
            if (ended.empty() && !job.code) {
                Upload& u = *up_;
                u.open = true;
                u.next = u.wrote = job.offset;
                u.last = now;
                for (auto& [gen, gone] : up_gone_)
                    gone.erase(std::remove_if(gone.begin(), gone.end(),
                                              [&](const UpGone& g) { return g.name == u.name && g.key == u.key; }),
                               gone.end());
                for (RunSess& r : run_.sess)
                    if (r.gen == u.gen)
                        r.uploading = web_clean(base_of(u.path), SIZE_MAX);
                LinkWriter w;
                w.u32(proto::tag::CARD_PUT_reply::id, u.id).u64(proto::tag::CARD_PUT_reply::offset, job.offset);
                if (live)
                    p->s->reply(j.c, w, now);
                break;
            }
            if (!job.code) {
                UpJob r;
                r.step = UpStep::Release;
                r.area = j.area;
                r.part = j.part;
                r.job = store(j.area)->put_close(j.part, false);
                up_jobs_.push_back(std::move(r));
            }
            if (live)
                p->s->fail(j.c, ended.empty() ? job.code : proto::err::busy, ended.empty() ? job.text : ended, now);
            if (job.copy) {
                up_waits_.insert(j.gen);
                copy_wait_ = true;
            }
            if (cur)
                up_.reset();
            if (!up_ && !copy_wait_)
                up_free(ended.empty() ? "done" : ended.c_str(), now);
            break;
        }
        case UpStep::Data: {
            if (!cur)
                break;
            Upload& u = *up_;
            u.appends -= std::min<uint32_t>(u.appends, 1);
            if (job.code) {
                up_end(ack_code(job.code), ack_text(job.code, job.text).c_str(), end_why(job), now);
                break;
            }
            if (!live || (!job.durable && job.offset < u.wrote + kWebWroteBytes))
                break;
            LinkWriter w;
            w.u32(proto::tag::CARD_ACK::id, j.id).u64(proto::tag::CARD_ACK::wrote, job.offset);
            if (job.durable)
                w.u64(proto::tag::CARD_ACK::durable, job.durable);
            p->s->push(proto::msg::CARD_ACK, w, now);
            u.wrote = job.offset;
            break;
        }
        case UpStep::Mark: {
            if (cur)
                up_->marking = false;
            if (job.code) {
                if (live)
                    p->s->fail(j.c, job.code, job.text, now);
                if (cur && job.code != proto::err::badValue)
                    up_end(ack_code(job.code), ack_text(job.code, job.text).c_str(), end_why(job), now);
                break;
            }
            if (live) {
                LinkWriter w;
                w.u64(proto::tag::CARD_MARK_reply::good, job.offset);
                p->s->reply(j.c, w, now);
            }
            if (!cur)
                break;
            Upload& u = *up_;
            u.due = 0;
            if (!job.count)
                u.next = u.wrote = job.offset;
            if (!u.end)
                break;
            LinkCommand held = std::move(*u.end);
            u.end.reset();
            if (live && job.count) {
                if (!up_wait(*p, held, now))
                    end_cmd(*p, held, u.sha);
            } else if (live)
                p->s->fail(held, proto::err::badValue, "not verified", now);
            break;
        }
        case UpStep::End: {
            if (cur && live && j.ended.empty() && job.code == proto::err::busy && job.text == "mtp") {
                up_->sealing = false;
                up_->held = true;
                p->s->fail(j.c, job.code, job.text, now);
                break;
            }
            bool told = job.code && !j.ended.empty() && j.ended != "session";
            if (live && told)
                p->s->push(proto::msg::CARD_ACK, ack_body(j.id, j.code, j.text), now);
            if (live && job.code)
                p->s->fail(j.c, job.code, job.text, now);
            else if (live)
                p->s->reply(j.c, job.body, now);
            if (live && (told || (cur && job.code)))
                up_keep(j.gen, j.id, j.part->name, j.part->key);
            for (RunSess& r : run_.sess)
                if (r.gen == j.gen) {
                    if (cur)
                        r.uploading.clear();
                    r.uploaded += !job.code;
                    r.trashed += job.trashed.empty() ? 0 : job.files;
                }
            if (!job.drop_paths.empty())
                app_.web_drop(job.drop_tracks, job.drop_paths);
            for (const std::string& f : job.changed)
                app_.link_mtp_list(f);
            const std::string& at = j.part->path;
            if (!job.code && at.size() > 5 && m3u_fold(at.substr(at.size() - 5)) == ".m3u8") {
                M3uMove list{"", at, true};
                if (!moves_.empty() && moves_key_ == j.part->key)
                    moves_.push_back(list);
                list.page = false;
                app_.mtp_lists_written({list});
            }
            run_changed(job.changed, link_by(LinkClass::web));
            if (!job.trashed.empty())
                trashed_ = true;
            run_.last = now;
            if (cur || !j.ended.empty())
                log_info("funeos: web upload %s ended: %s\n", j.part->path.c_str(),
                         !job.code ? "done" : told ? j.ended.c_str() : job.text.c_str());
            if (!cur)
                break;
            up_.reset();
            up_free("done", now);
            break;
        }
        case UpStep::Close:
        case UpStep::Cancel: {
            if (job.code == proto::err::busy && job.text == "mtp" && !j.dirs.empty()) {
                j.paths.insert(j.paths.end(), j.dirs.begin(), j.dirs.end());
                j.whys.insert(j.whys.end(), j.dirs.size(), proto::val::CARD_OP_FAIL::busy);
                j.dirs.clear();
                j.job = store(j.area)->put_cancel(*j.parts, j.dirs, j.named);
                up_jobs_.push_back(std::move(j));
                break;
            }
            auto kept = up_gone_.find(j.gen);
            if (j.step == UpStep::Cancel && kept != up_gone_.end()) {
                std::vector<UpGone>& gone = kept->second;
                for (uint32_t id : job.uploads)
                    gone.erase(std::remove_if(gone.begin(), gone.end(), [&](const UpGone& g) { return g.id == id; }),
                               gone.end());
            }
            if (live && job.code) {
                p->s->fail(j.c, job.code, job.text, now);
            } else if (live) {
                std::vector<std::string> paths = job.failed_paths;
                std::vector<uint8_t> whys = job.failed_why;
                paths.insert(paths.end(), j.paths.begin(), j.paths.end());
                whys.insert(whys.end(), j.whys.begin(), j.whys.end());
                uint32_t done = j.step == UpStep::Close ? 1 : job.count;
                p->s->reply(j.c, op_body(done, job.failed + (uint32_t)j.paths.size(), paths, whys, 0, 0), now);
            }
            if (!up_ && !copy_wait_)
                up_free("done", now);
            break;
        }
        case UpStep::Release:
        case UpStep::Check:
            break;
        }
    }
    quiet_poll(now);
    up_watch(now);
}

void LinkServer::up_watch(int64_t now)
{
    namespace a = proto::val::ABORT_CODE;
    if (up_ && !page_)
        up_end(a::busy, "", "session", now);
    if (!up_)
        return;
    Upload& u = *up_;
    if (!u.area && app_.link_card_none()) {
        up_end(a::noCard, "", "hold", now);
    } else if (!u.area && app_.link_card_busy()) {
        up_end(a::busy, "hold", "hold", now);
    } else if (!u.area && app_.link_usb() != u.usb && !u.usb_mtp && !app_.link_usb_mtp()) {
        up_end(a::busy, "usb", "usb", now);
    } else if (app_.web_store_playing(u.area)) {
        if (Peer* p = peer(u.gen))
            p->state_owed = p->state_owed || !p->sent.playing;
        up_end(a::busy, "playing", "playing", now);
    } else if (u.open) {
        u.usb = app_.link_usb();
        u.usb_mtp = app_.link_usb_mtp();
        Peer* p = peer(u.gen);
        if (u.appends || u.sealing || u.held || (p && up_held(*p)))
            u.last = now;
        else if (now - u.last >= kWebUploadIdleMs)
            up_end(a::busy, "idle", "idle", now);
    }
}

}
