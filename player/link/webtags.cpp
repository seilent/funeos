#include <algorithm>
#include <utility>

#include "../core/logevent.h"
#include "../lib/tagjob.h"
#include "../lib/util.h"
#include "../ui/app.h"
#include "server.h"

namespace fd {

namespace {

constexpr size_t kTagGets = 8, kTagSongs = 500, kTagTextMax = 1024;
constexpr int64_t kTagStateMs = 1000;

LinkResult tag_refusal(DelWhy w)
{
    switch (w) {
    case DelWhy::Ok:
        break;
    case DelWhy::Card:
        return LinkResult(proto::err::noCard, "no card");
    case DelWhy::ReadOnly:
        return LinkResult(proto::err::readOnly, "card read only");
    case DelWhy::Running:
        return LinkResult(proto::err::busy, "tags");
    case DelWhy::Changed:
        return LinkResult(proto::err::staleRev, "library changed");
    case DelWhy::Missing:
    case DelWhy::Count:
    case DelWhy::Cue:
    case DelWhy::Path:
        return LinkResult(proto::err::notFound, "not found");
    }
    return LinkResult();
}

uint32_t tag_ms(int64_t ms) { return (uint32_t)std::clamp<int64_t>(ms, 0, UINT32_MAX); }

bool tag_fits(const LinkWriter& w, const LinkWriter& row)
{
    return w.size() + (size_t)proto::tlvHeaderBytes + row.size() <= (size_t)proto::maxPayload;
}

LinkWriter tag_hits_body(const std::vector<TagHit>& hits)
{
    namespace t = proto::tag::TagHit;
    LinkWriter w;
    for (const TagHit& h : hits) {
        LinkWriter r;
        r.str(t::title, h.title)
            .str(t::artist, h.artist)
            .str(t::album, h.album)
            .str(t::albumArtist, h.album_artist)
            .str(t::date, h.date)
            .str(t::track, h.track)
            .str(t::tracks, h.tracks)
            .str(t::disc, h.disc)
            .str(t::discs, h.discs)
            .str(t::key, h.key)
            .u32(t::ms, tag_ms(h.ms))
            .u32(t::songs, h.songs);
        if (!tag_fits(w, r))
            break;
        w.rec(proto::tag::TAG_FIND_reply::row, r);
    }
    return w;
}

}

bool LinkServer::tag_track(Peer& p, const LinkCommand& c, bool& area, std::string& rel, int64_t now)
{
    auto fail = [&](const LinkResult& r) {
        p.s->fail(c, r.code, r.text, now);
        return false;
    };
    const char* text = nullptr;
    if (!cards_ || !c.body.has("track") || !c.body.has("snapRev"))
        return fail(LinkResult(proto::err::badValue, "refused"));
    std::shared_ptr<const Snapshot> s = app_.link_library();
    if (!s)
        return fail(LinkResult(proto::err::noLibrary, "no library"));
    if (c.body.u("snapRev") != snap_rev())
        return fail(LinkResult(proto::err::staleRev, "library changed"));
    LinkResult r = tag_refusal(app_.tag_song(link_tracks(*s, {c.body.u("track")})[0], area, rel));
    if (r.code)
        return fail(r);
    if (uint8_t e = card_gate(text, area))
        return fail(LinkResult(e, text));
    return true;
}

void LinkServer::tag_get(Peer& p, LinkCommand& c, int64_t now)
{
    bool area = false;
    std::string rel;
    if (!tag_track(p, c, area, rel, now))
        return;
    if (std::count_if(tag_gets_.begin(), tag_gets_.end(), [&](const WebTagGet& g) { return g.gen == p.gen; }) >= (long)kTagGets) {
        p.s->fail(c, proto::err::busy, "busy", now);
        return;
    }
    WebTagGet g;
    g.gen = p.gen;
    g.c = c;
    g.c.body = LinkBody();
    g.look = std::make_unique<TagLook>();
    if (!app_.tag_look(*g.look, area, {rel})) {
        p.s->fail(c, proto::err::busy, "card", now);
        return;
    }
    tag_gets_.push_back(std::move(g));
    c.deferred = true;
}

void LinkServer::tag_set(Peer& p, LinkCommand& c, int64_t now)
{
    bool area = false;
    TagAsk a;
    bool first = c.body.u("first") != 0;
    if (first)
        tag_songs_.clear();
    auto drop = [&] {
        if (!first && tag_songs_gen_ != p.gen)
            return;
        tag_songs_gen_ = 0;
        tag_songs_.clear();
    };
    auto fail = [&](uint8_t code, const char* text) {
        drop();
        p.s->fail(c, code, text, now);
    };
    if (!tag_track(p, c, area, a.rel, now))
        return drop();
    if (app_.tags_on())
        return fail(proto::err::busy, "tags");
    if (app_.tag_low())
        return fail(proto::err::busy, "low battery");
    if (first) {
        tag_songs_gen_ = p.gen;
        tag_area_ = area;
    }
    if (tag_songs_gen_ != p.gen)
        return fail(proto::err::busy, "another list");
    if (tag_songs_.size() >= kTagSongs)
        return fail(proto::err::badValue, "too many songs");
    if (tag_area_ != area || !c.body.has("size") || !c.body.has("mtime") ||
        c.body.has("trackNo") != c.body.has("trackCount") || c.body.has("discNo") != c.body.has("discCount"))
        return fail(proto::err::badValue, "refused");
    static constexpr struct {
        const char* name;
        std::string RawTags::*m;
        uint16_t f;
    } kFields[] = {{"title", &RawTags::title, kEditTitle},
                   {"artist", &RawTags::artist, kEditArtist},
                   {"album", &RawTags::album, kEditAlbum},
                   {"albumArtist", &RawTags::album_artist, kEditAlbumArtist},
                   {"genre", &RawTags::genre, kEditGenre},
                   {"date", &RawTags::date, kEditDate},
                   {"trackNo", &RawTags::track, kEditTrack},
                   {"trackCount", &RawTags::tracks, kEditTrack},
                   {"discNo", &RawTags::disc, kEditDisc},
                   {"discCount", &RawTags::discs, kEditDisc}};
    for (const auto& f : kFields) {
        if (!c.body.has(f.name))
            continue;
        std::string v = c.body.str(f.name);
        if (v.size() > kTagTextMax)
            return fail(proto::err::badValue, "refused");
        a.want.*f.m = std::move(v);
        a.set |= f.f;
    }
    a.size = c.body.u("size");
    a.mtime = c.body.i("mtime");
    a.drop_artist_id = a.set & kEditArtist;
    if (a.set)
        tag_songs_.push_back(std::move(a));
    if (c.body.u("last")) {
        size_t n = tag_songs_.size();
        tag_songs_gen_ = 0;
        LinkResult r = n ? tag_refusal(app_.tag_start(std::exchange(tag_songs_, {}), area, link_by(p.cls)))
                         : LinkResult(proto::err::badValue, "refused");
        if (r.code)
            return fail(r.code, r.text);
        tag_told_at_ = 0;
        tag_told_on_ = true;
        log_event("funeos: web tags of %zu songs from session %u\n", n, p.gen);
    }
    p.s->reply(c, LinkWriter(), now);
}

bool LinkServer::tag_find_free(Peer& p, const LinkCommand& c, int64_t now)
{
    if (!tag_finder_) {
        p.s->fail(c, proto::err::off, link_err_text(proto::err::off), now);
        return false;
    }
    for (size_t i = 0; i < tag_finds_.size();) {
        if (tag_finds_[i].gen != p.gen) {
            i++;
            continue;
        }
        tag_finder_->cancel(tag_finds_[i].id);
        if (p.s->owes(tag_finds_[i].c))
            p.s->fail(tag_finds_[i].c, proto::err::cancelled, "cancelled", now);
        tag_finds_.erase(tag_finds_.begin() + (long)i);
    }
    return true;
}

bool LinkServer::tag_find_take(uint32_t gen, WebTagFind& f)
{
    auto it = std::find_if(tag_finds_.begin(), tag_finds_.end(), [&](const WebTagFind& x) { return x.gen == gen; });
    if (it == tag_finds_.end())
        return false;
    f = std::move(*it);
    tag_finds_.erase(it);
    Peer* p = peer(gen);
    return p && !p->s->ending() && p->s->owes(f.c);
}

void LinkServer::tag_found(const WebTagFind& f, TagFound s, const LinkWriter& w)
{
    Peer* p = peer(f.gen);
    int64_t now = clock_().mono;
    if (s == TagFound::Found || s == TagFound::Nothing)
        p->s->reply(f.c, w, now);
    else if (s == TagFound::NoNetwork)
        p->s->fail(f.c, proto::err::offline, "no network", now);
    else
        p->s->fail(f.c, proto::err::unknown, "unavailable", now);
    tick(*p, now);
}

void LinkServer::tag_find(Peer& p, LinkCommand& c, int64_t now)
{
    TagQuery q;
    q.album = c.body.u("album") != 0;
    q.title = c.body.str("title");
    q.artist = c.body.str("artist");
    q.album_title = c.body.str("albumTitle");
    q.ms = (int64_t)c.body.u("ms");
    q.songs = (uint32_t)c.body.u("songs");
    bool none = trim(q.album ? q.album_title : q.title).empty();
    if (none && !tag_find_free(p, c, now))
        return;
    if (none || q.title.size() > kTagTextMax || q.artist.size() > kTagTextMax || q.album_title.size() > kTagTextMax) {
        p.s->fail(c, proto::err::badValue, "refused", now);
        return;
    }
    if (!tag_find_free(p, c, now))
        return;
    WebTagFind w;
    w.gen = p.gen;
    w.c = c;
    w.c.body = LinkBody();
    w.id = tag_finder_->search(q, [this, gen = p.gen](TagFound s, std::vector<TagHit> hits) {
        WebTagFind f;
        if (tag_find_take(gen, f))
            tag_found(f, s, tag_hits_body(hits));
    });
    tag_finds_.push_back(std::move(w));
    c.deferred = true;
}

LinkWriter LinkServer::tag_list_body(uint32_t offset) const
{
    namespace t = proto::tag::TAG_SONGS_reply;
    LinkWriter w;
    w.u32(t::total, (uint32_t)tag_list_.songs.size()).u32(t::offset, offset);
    for (size_t i = offset; i < tag_list_.songs.size(); i++) {
        const TagSong& s = tag_list_.songs[i];
        LinkWriter r;
        r.u16(proto::tag::TagSong::disc, (uint16_t)s.disc)
            .u16(proto::tag::TagSong::track, (uint16_t)s.track)
            .str(proto::tag::TagSong::title, s.title)
            .str(proto::tag::TagSong::artist, s.artist)
            .u32(proto::tag::TagSong::ms, tag_ms(s.ms));
        if (!tag_fits(w, r))
            break;
        w.rec(t::row, r);
    }
    return w;
}

void LinkServer::tag_list(Peer& p, LinkCommand& c, int64_t now)
{
    std::string key = c.body.str("key");
    uint32_t offset = (uint32_t)c.body.u("offset");
    if (!uuid_ok(key)) {
        p.s->fail(c, proto::err::badValue, "refused", now);
        return;
    }
    if (tag_list_.gen == p.gen && tag_list_.key == key) {
        p.s->reply(c, tag_list_body(offset), now);
        return;
    }
    if (!tag_find_free(p, c, now))
        return;
    WebTagFind w;
    w.gen = p.gen;
    w.offset = offset;
    w.key = key;
    w.c = c;
    w.c.body = LinkBody();
    w.id = tag_finder_->songs(key, [this, gen = p.gen](TagFound s, std::vector<TagSong> songs) {
        WebTagFind f;
        if (!tag_find_take(gen, f))
            return;
        LinkWriter body;
        if (s == TagFound::Found || s == TagFound::Nothing) {
            tag_list_ = {gen, f.key, std::move(songs)};
            body = tag_list_body(f.offset);
        }
        tag_found(f, s, body);
    });
    tag_finds_.push_back(std::move(w));
    c.deferred = true;
}

void LinkServer::tag_closed(uint32_t gen)
{
    if (auto it = std::find_if(tag_finds_.begin(), tag_finds_.end(), [&](const WebTagFind& x) { return x.gen == gen; });
        it != tag_finds_.end()) {
        tag_finder_->cancel(it->id);
        tag_finds_.erase(it);
    }
    if (tag_list_.gen == gen)
        tag_list_ = WebTagList();
    tag_gets_.erase(std::remove_if(tag_gets_.begin(), tag_gets_.end(), [&](const WebTagGet& g) { return g.gen == gen; }),
                    tag_gets_.end());
    if (tag_songs_gen_ == gen) {
        tag_songs_gen_ = 0;
        tag_songs_.clear();
    }
}

void LinkServer::tag_poll(int64_t now)
{
    for (size_t i = 0; i < tag_finds_.size();) {
        Peer* p = peer(tag_finds_[i].gen);
        if (p && p->s->owes(tag_finds_[i].c)) {
            i++;
            continue;
        }
        tag_finder_->cancel(tag_finds_[i].id);
        tag_finds_.erase(tag_finds_.begin() + (long)i);
    }
    for (size_t i = 0; i < tag_gets_.size();) {
        WebTagGet& g = tag_gets_[i];
        std::vector<TagForm> out;
        bool cut = false;
        if (!g.look->take(out, cut)) {
            i++;
            continue;
        }
        namespace t = proto::tag::TAG_GET_reply;
        if (Peer* p = peer(g.gen); p && p->s->owes(g.c)) {
            if (cut || out.empty()) {
                p->s->fail(g.c, proto::err::busy, "hold", now);
            } else if (!out[0].read) {
                p->s->fail(g.c, proto::err::notFound, "not read", now);
            } else {
                const TagForm& f = out[0];
                LinkWriter w;
                bool fits = true;
                for (auto m : {&RawTags::title, &RawTags::artist, &RawTags::album, &RawTags::album_artist, &RawTags::genre,
                               &RawTags::date, &RawTags::track, &RawTags::tracks, &RawTags::disc, &RawTags::discs})
                    fits = fits && (f.now.*m).size() <= kTagTextMax;
                w.flag(t::can, f.can && fits).u64(t::size, f.size).i64(t::mtime, f.mtime);
                auto put = [&w](uint8_t tag, const std::string& s) {
                    if (!s.empty() && s.size() <= kTagTextMax)
                        w.str(tag, s);
                };
                put(t::title, f.now.title);
                put(t::artist, f.now.artist);
                put(t::album, f.now.album);
                put(t::albumArtist, f.now.album_artist);
                put(t::genre, f.now.genre);
                put(t::date, f.now.date);
                put(t::trackNo, f.now.track);
                put(t::trackCount, f.now.tracks);
                put(t::discNo, f.now.disc);
                put(t::discCount, f.now.discs);
                p->s->reply(g.c, w, now);
            }
        }
        tag_gets_.erase(tag_gets_.begin() + (long)i);
    }
    TagView v = app_.tag_view();
    if (v.on ? tag_told_on_ && now - tag_told_at_ < kTagStateMs : !tag_told_on_)
        return;
    tag_told_on_ = v.on;
    tag_told_at_ = now;
    namespace t = proto::tag::TAG_STATE;
    LinkWriter w;
    w.flag(t::on, v.on)
        .u32(t::at, v.at)
        .u32(t::of, v.of)
        .u32(t::saved, v.saved + v.same)
        .u32(t::playing, v.playing)
        .u32(t::battery, v.low)
        .u32(t::changed, v.changed)
        .u32(t::full, v.full)
        .u32(t::failed, v.failed + v.unfinished)
        .flag(t::cut, v.cut)
        .u32(t::noPlace, v.no_place)
        .u64(t::done, v.done)
        .u64(t::total, v.total);
    for (auto& p : peers_)
        if (p->web && p->s->open() && !p->s->ending() && !p->s->web_pending())
            p->s->push(proto::msg::TAG_STATE, w, now);
}

}
