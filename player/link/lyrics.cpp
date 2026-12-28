#include <algorithm>
#include <unistd.h>

#include "../core/log.h"
#include "../lib/art.h"
#include "../lib/index.h"
#include "../lib/library.h"
#include "../lib/lrcstore.h"
#include "../lib/section.h"
#include "../lib/util.h"
#include "../ui/app.h"
#include "library.h"
#include "server.h"

namespace fd {

static_assert(proto::lyrLineMax == kLrcLineMax);
static_assert(proto::lyrOffsetMaxMs == kLyrOffsetMax);
static_assert(proto::lyrRecMax == kLrcRecMax);
static_assert(proto::tlvHeaderBytes == kLrcTlvBytes);
static_assert(proto::lrcDocMaxBytes == kLrcCap);
static_assert(kLrcSylBytes == 2 + 4 + 4);
static_assert(6 * proto::tlvHeaderBytes + 8 + 4 + 4 + 4 + proto::lrcDocMaxZ + 4 <= proto::maxPayload);
static_assert(proto::val::LYR_ROLE::translit == (uint8_t)LrcRoleKind::Translit);
static_assert(proto::val::LYR_ROLE::translation == (uint8_t)LrcRoleKind::Translation);
static_assert(proto::val::LYR_ROLE::background == (uint8_t)LrcRoleKind::Background);
static_assert(proto::val::FETCH_KIND::lyrics == (uint8_t)FetchKind::Lyrics);
static_assert(proto::val::FETCH_KIND::artist == (uint8_t)FetchKind::Artist);
static_assert(proto::val::FETCH_KIND::cover == (uint8_t)FetchKind::Cover);
static_assert(proto::val::FETCH_SRC::lrclib == (uint8_t)FetchSrc::Lrclib);
static_assert(proto::val::FETCH_SRC::netease == (uint8_t)FetchSrc::Netease);
static_assert(proto::val::FETCH_SRC::lrcred == (uint8_t)FetchSrc::Lrcred);
static_assert(proto::val::FETCH_SRC::musicbrainz == (uint8_t)FetchSrc::Musicbrainz);
static_assert(proto::val::FETCH_SRC::wikimedia == (uint8_t)FetchSrc::Wikimedia);
static_assert(proto::val::FETCH_SRC::theaudiodb == (uint8_t)FetchSrc::Theaudiodb);
static_assert(proto::val::FETCH_SRC::discogs == (uint8_t)FetchSrc::Discogs);
static_assert(proto::val::FETCH_SRC::deezer == (uint8_t)FetchSrc::Deezer);
static_assert(proto::val::FETCH_SRC::hand == (uint8_t)FetchSrc::Hand);
static_assert(proto::fetchSkipS == kFetchSkipDays * 86400);
static_assert(proto::val::PROV_BY::unknown == (uint8_t)LogBy::Unknown);
static_assert(proto::val::PROV_BY::phone == (uint8_t)LogBy::Phone);
static_assert(proto::val::PROV_BY::unit == (uint8_t)LogBy::Unit);
static_assert(proto::val::PROV_BY::service == (uint8_t)LogBy::Service);
static_assert(proto::val::PROV_BY::dev == (uint8_t)LogBy::Dev);
static_assert(proto::val::PROV_BY::web == (uint8_t)LogBy::Web);

namespace {

uint8_t err_of(LrcCode c, bool named)
{
    switch (c) {
    case LrcCode::Ok:
        return 0;
    case LrcCode::BadValue:
        return proto::err::badValue;
    case LrcCode::NoSpace:
        return proto::err::noSpace;
    case LrcCode::ReadOnly:
        return proto::err::readOnly;
    case LrcCode::WriteError:
        return named ? proto::err::readOnly : proto::err::busy;
    case LrcCode::Busy:
        return proto::err::busy;
    case LrcCode::Synced:
    case LrcCode::Syllable:
        return proto::err::refused;
    case LrcCode::TooBig:
        return proto::err::tooBig;
    case LrcCode::Crc:
        return proto::err::crc;
    case LrcCode::Own:
        return proto::err::ownLyrics;
    case LrcCode::Stale:
        return proto::err::busy;
    }
    return proto::err::unknown;
}

const char* text_of(LrcCode c, uint8_t code)
{
    return c == LrcCode::WriteError && code == proto::err::readOnly ? kLinkWriteError : link_err_text(code);
}

const char* put_name(uint8_t type)
{
    namespace m = proto::msg;
    return type == m::LRC_DOC ? "LRC_DOC" : type == m::LRC_PUT ? "LRC_PUT" : "LRC_DEL";
}

}

void LinkServer::lyrics(Peer& p, LinkCommand& c, int64_t now)
{
    namespace m = proto::msg;
    bool doc = c.type == m::LRC_DOC;
    bool put = c.type == m::LRC_PUT || doc;
    std::shared_ptr<const Snapshot> snap = app_.link_snapshot();
    const LinkField* text = c.body.get(doc ? "data" : "text");
    int64_t off = c.body.i("offsetMs");
    uint8_t code = 0;
    uint32_t t = kNone;
    bool card = false;
    std::string rel;
    if (p.refused || (doc && !syl_bit(p)))
        code = proto::err::refused;
    else if (!art_)
        code = proto::err::busy;
    else if ((card = c.body.has("phoneFile") ? card_cause() : songs_cause()))
        code = card_err(p);
    else if (put && c.body.has("src") && c.body.u("src") > (uint64_t)FetchSrc::Hand)
        code = proto::err::badValue;
    else if (c.body.has("phoneFile"))
        code = doc || off < -proto::lyrOffsetMaxMs || off > proto::lyrOffsetMaxMs ? (uint8_t)proto::err::badValue
                                                                                   : phone_lrc(p, c, put, rel);
    else if (!c.body.has("track") ||
             (put && (!text || (!c.body.has("libRev") && !c.body.has("snapRev")) || !c.body.has("crc"))) ||
             (doc && !c.body.has("rawBytes")) || off < -proto::lyrOffsetMaxMs || off > proto::lyrOffsetMaxMs)
        code = proto::err::badValue;
    else if (doc ? c.body.u("rawBytes") > (uint64_t)proto::lrcDocMaxBytes || text->s.size() > (size_t)proto::lrcDocMaxZ
                 : put && text->s.size() > (size_t)proto::lrcMaxBytes)
        code = proto::err::tooBig;
    else if (uint8_t e = put ? rev_code(c.body, false, true, p.cls == LinkClass::web) : 0)
        code = e;
    else if (put && !doc && crc32((const uint8_t*)text->s.data(), text->s.size()) != (uint32_t)c.body.u("crc"))
        code = proto::err::crc;
    else if (!snap)
        code = proto::err::noLibrary;
    else if ((t = link_tracks(*snap, {c.body.u("track")})[0]) == kNone)
        code = proto::err::staleRev;
    log_info("funeos: companion %s seq %u track %016llx, %s\n", put_name(c.type), c.seq,
             (unsigned long long)c.body.u("track"), code ? link_err_text(code) : "queued");
    if (card) {
        fail_card(p, c, now);
        return;
    }
    if (code) {
        p.s->fail(c, code, link_err_text(code), now);
        return;
    }
    LrcJob j;
    j.kind = put ? LrcJob::Put : LrcJob::Del;
    j.id = ++req_;
    j.by = link_by(p.cls);
    j.snap = snap;
    if (rel.empty())
        j.tracks.push_back(t);
    j.rel = rel;
    if (put && c.body.has("src"))
        j.src = (FetchSrc)c.body.u("src");
    if (doc) {
        j.doc = true;
        j.data = text->s;
        j.raw = (uint32_t)c.body.u("rawBytes");
        j.crc = (uint32_t)c.body.u("crc");
    } else if (put) {
        j.text = text->s;
    } else if (c.body.has("crc")) {
        j.check = true;
        j.crc = (uint32_t)c.body.u("crc");
        j.offsets.push_back((int32_t)off);
    }
    int64_t wall = app_.link_wall();
    j.wall = App::wall_known(wall) ? wall : 0;
    Pending q;
    q.id = j.id;
    q.gen = p.gen;
    q.phone = rel;
    q.c.type = c.type;
    q.c.flags = c.flags;
    q.c.seq = c.seq;
    pending_.push_back(std::move(q));
    c.deferred = true;
    art_->lyrics(std::move(j));
}

void LinkServer::fetch_skip(Peer& p, LinkCommand& c, int64_t now)
{
    std::shared_ptr<const Snapshot> snap = app_.link_snapshot();
    std::vector<const LinkField*> gives = c.body.all("give"), tracks = c.body.all("track"), names = c.body.all("name"),
                                   albums = c.body.all("album");
    bool need = !tracks.empty();
    for (const LinkField* g : gives) {
        LinkBody r;
        r.fields = g->rec;
        need = need || r.u("kind") == proto::val::FETCH_KIND::lyrics;
    }
    std::string card;
    uint8_t code = 0;
    bool held = false;
    if (p.refused || !fetch_bit(p))
        code = proto::err::refused;
    else if (!art_)
        code = proto::err::busy;
    else if ((held = card_cause()))
        code = card_err(p);
    else if (gives.size() > (size_t)proto::fetchGiveMax ||
             tracks.size() + names.size() + albums.size() > (size_t)proto::fetchAskMax)
        code = proto::err::tooBig;
    else if (uint8_t e = need ? rev_code(c.body, false, true) : 0)
        code = e;
    else if (!snap)
        code = proto::err::noLibrary;
    else if (!app_.link_card_key(card))
        code = proto::err::noCard;
    if (held) {
        fail_card(p, c, now);
        return;
    }
    if (code) {
        p.s->fail(c, code, link_err_text(code), now);
        return;
    }
    std::shared_ptr<const KeyTable> keys = app_.link_keys();
    std::vector<uint64_t> ids;
    for (const LinkField* f : tracks)
        ids.push_back(f->u);
    for (const LinkField* g : gives) {
        LinkBody r;
        r.fields = g->rec;
        ids.push_back(r.u("track"));
    }
    std::vector<uint32_t> at = link_tracks(*snap, ids);
    auto key = [&](uint8_t kind, uint32_t t, const std::string& text) -> uint64_t {
        if (kind == proto::val::FETCH_KIND::lyrics)
            return t;
        if (kind == proto::val::FETCH_KIND::artist)
            return text.empty() ? 0 : artist_key(text);
        if (kind != proto::val::FETCH_KIND::cover)
            return 0;
        uint32_t a = link_album_from(*snap, keys.get(), text, true);
        return a == kNone ? 0 : album_key(*snap, a);
    };
    LrcJob j;
    j.kind = LrcJob::Skip;
    j.id = ++req_;
    j.snap = snap;
    j.card = card;
    int64_t wall = app_.link_wall();
    j.wall = App::wall_known(wall) ? wall : 0;
    Pending q;
    q.id = j.id;
    q.gen = p.gen;
    q.c.type = c.type;
    q.c.flags = c.flags;
    q.c.seq = c.seq;
    auto ask = [&](uint8_t kind, uint64_t track, uint32_t t, const std::string& text) {
        uint64_t k = key(kind, t, text);
        if (kind == proto::val::FETCH_KIND::lyrics ? t == kNone : !k)
            return;
        FetchRec r;
        r.kind = kind;
        r.key = k;
        j.asks.push_back(r);
        q.asks.push_back({kind, track, text});
    };
    for (size_t i = 0; i < tracks.size(); i++)
        ask(proto::val::FETCH_KIND::lyrics, tracks[i]->u, at[i], std::string());
    for (const LinkField* f : names)
        ask(proto::val::FETCH_KIND::artist, 0, kNone, f->s);
    for (const LinkField* f : albums)
        ask(proto::val::FETCH_KIND::cover, 0, kNone, f->s);
    int today = fetch_day(j.wall);
    for (size_t i = 0; i < gives.size(); i++) {
        LinkBody r;
        r.fields = gives[i]->rec;
        uint8_t kind = (uint8_t)r.u("kind");
        std::string text = kind == proto::val::FETCH_KIND::artist ? r.str("name") : r.str("album");
        FetchRec g;
        g.kind = kind;
        g.key = key(kind, at[tracks.size() + i], text);
        g.req = r.u("req");
        g.src = (uint8_t)r.u("src", (uint8_t)FetchSrc::None);
        int age = (int)(r.u("ageS") / 86400);
        g.day = (uint16_t)std::max(today - age, 0);
        j.gives.push_back(g);
    }
    log_info("funeos: companion FETCH_SKIP seq %u, %zu asks, %zu gives\n", c.seq, j.asks.size(), j.gives.size());
    pending_.push_back(std::move(q));
    c.deferred = true;
    art_->lyrics(std::move(j));
}

void LinkServer::skip_done(LrcDone& d, int64_t now)
{
    namespace sr = proto::tag::FETCH_SKIP_reply;
    namespace sk = proto::tag::SkipRec;
    auto it = std::find_if(pending_.begin(), pending_.end(), [&](const Pending& q) { return q.id == d.id; });
    if (it == pending_.end())
        return;
    Pending q = std::move(*it);
    pending_.erase(it);
    Peer* p = peer(q.gen);
    if (!p)
        return;
    if (d.code != LrcCode::Ok) {
        if (d.code == LrcCode::Busy && card_cause()) {
            fail_card(*p, q.c, now);
        } else {
            uint8_t code = err_of(d.code, true);
            p->s->fail(q.c, code, link_err_text(code), now);
        }
        tick(*p, now);
        return;
    }
    int today = fetch_day(app_.link_wall());
    const size_t fill = (size_t)proto::maxPayload * proto::pageFillPct / 100;
    LinkWriter w;
    w.u32(sr::taken, d.taken);
    bool more = false;
    for (size_t i = 0; i < d.recs.size() && i < d.of.size(); i++) {
        const FetchRec& r = d.recs[i];
        if (d.of[i] >= q.asks.size())
            continue;
        const SkipAsk& a = q.asks[d.of[i]];
        LinkWriter e;
        e.u8(sk::kind, a.kind);
        if (a.kind == proto::val::FETCH_KIND::lyrics)
            e.u64(sk::track, a.track);
        else
            e.str(a.kind == proto::val::FETCH_KIND::artist ? sk::name : sk::album, a.text);
        if (r.src != (uint8_t)FetchSrc::None)
            e.u8(sk::src, r.src);
        e.u64(sk::req, r.req).u32(sk::ageS, (uint32_t)std::max(today - (int)r.day, 0) * 86400u);
        if (w.size() + e.size() + 2 * proto::tlvHeaderBytes + 1 > fill) {
            more = true;
            break;
        }
        w.rec(sr::skip, e);
    }
    if (more)
        w.flag(sr::more, true);
    log_info("funeos: companion FETCH_SKIP seq %u, taken %u, %zu skips%s\n", q.c.seq, d.taken, d.recs.size(),
             more ? ", cut" : "");
    p->s->reply(q.c, w, now);
    tick(*p, now);
}

uint8_t LinkServer::phone_lrc(const Peer& p, const LinkCommand& c, bool put, std::string& rel)
{
    namespace e = proto::err;
    const LinkField* text = c.body.get("text");
    if (c.body.has("track") || !phone_bit(p) || (put && (!text || !c.body.has("crc"))))
        return e::badValue;
    if (put && text->s.size() > (size_t)proto::lrcMaxBytes)
        return e::tooBig;
    if (put && crc32((const uint8_t*)text->s.data(), text->s.size()) != (uint32_t)c.body.u("crc"))
        return e::crc;
    std::string path = phone_path(phone_address(p.device), c.body.u("phoneFile"));
    if (!app_.link_phone_known(path))
        return e::notFound;
    if (c.type != proto::msg::LYR_GET && !nophonecard_.empty() && access(nophonecard_.c_str(), F_OK) == 0)
        return e::refused;
    rel = std::move(path);
    return 0;
}

void LinkServer::fill_offsets(LrcJob& j) const
{
    j.offsets.clear();
    for (uint32_t t : j.tracks)
        j.offsets.push_back(j.snap && t < j.snap->tracks() ? app_.lyric_offset(j.snap->track(t).id) : 0);
}

bool LinkServer::offset_fresh(const LrcDone& d, uint64_t id) const
{
    for (size_t i = 0; i < d.asked.size() && i < d.offsets.size(); i++)
        if (d.asked[i] == id)
            return d.offsets[i] == app_.lyric_offset(id);
    return true;
}

void LinkServer::lyrics_offset_set(uint64_t id)
{
    if (lyr_cache_.track == id)
        lyr_cache_ = LyrCache();
}

void LinkServer::lyrics_done(LrcDone& d, int64_t now)
{
    if (d.kind == LrcJob::Skip) {
        skip_done(d, now);
        return;
    }
    if (d.kind == LrcJob::Put && d.code == LrcCode::Ok && !d.same && d.asked.size() == 1)
        if (std::shared_ptr<const Snapshot> snap = app_.link_snapshot()) {
            uint32_t t = link_tracks(*snap, {d.asked[0]})[0];
            if (t != kNone)
                app_.set_lyric_offset(t, 0, true, now, d.by);
        }
    if (lyr_rev_ == snap_rev()) {
        if (d.code == LrcCode::Ok)
            for (uint64_t id : d.asked)
                lyr_.erase(id);
        for (const LrcFlag& f : d.flags)
            lyr_[f.id] = f;
    }
    if (d.kind == LrcJob::Get) {
        lyr_get_done(d, now);
        return;
    }
    if (d.kind == LrcJob::Probe) {
        if (d.code == LrcCode::Busy)
            for (uint64_t id : d.asked)
                lyr_asked_.erase(id);
        return;
    }
    lyr_cache_ = LyrCache();
    for (uint64_t id : d.asked)
        app_.link_lyrics_changed(id);
    if (d.fetch)
        return;
    auto it = std::find_if(pending_.begin(), pending_.end(), [&](const Pending& q) { return q.id == d.id; });
    if (it == pending_.end())
        return;
    Pending q = std::move(*it);
    pending_.erase(it);
    if (!q.phone.empty() && d.code == LrcCode::Ok)
        app_.svc_lyrics_ready(q.phone);
    Peer* p = peer(q.gen);
    if (!p)
        return;
    uint8_t code = d.code == LrcCode::Ok      ? 0
                   : d.code == LrcCode::Stale ? (uint8_t)proto::err::staleRev
                                              : err_of(d.code, p->s->app_minor() >= kLinkErrMinor);
    log_info("funeos: companion %s seq %u, %s\n", put_name(q.c.type), q.c.seq, code ? link_err_text(code) : "ok");
    LinkWriter w;
    if (!code && !d.flags.empty()) {
        namespace pr = proto::tag::LRC_PUT_reply;
        namespace dr = proto::tag::LRC_DEL_reply;
        namespace cr = proto::tag::LRC_DOC_reply;
        bool doc = q.c.type == proto::msg::LRC_DOC, put = d.kind == LrcJob::Put;
        LrcHave have = d.flags[0].have;
        w.flag(doc ? cr::lyrics : put ? pr::lyrics : dr::lyrics, have == LrcHave::Synced)
            .flag(doc ? cr::lyricsPlain : put ? pr::lyricsPlain : dr::lyricsPlain, have == LrcHave::Plain);
        if (put && d.flags[0].level >= 0 && syl_bit(*p))
            w.u8(doc ? cr::lyricsSyl : pr::lyricsSyl, (uint8_t)d.flags[0].level);
    }
    if (code && d.code == LrcCode::Busy && card_cause())
        fail_card(*p, q.c, now);
    else if (code)
        p->s->fail(q.c, code, text_of(d.code, code), now);
    else
        p->s->reply(q.c, w, now);
    tick(*p, now);
}

void LinkServer::lyrics_gone(const LrcDone& d, int64_t now)
{
    std::shared_ptr<const Snapshot> snap = app_.link_snapshot();
    std::vector<uint64_t> shown;
    for (const auto& g : d.gone)
        if (g.second)
            shown.push_back(g.first);
    if (snap && !shown.empty())
        for (uint32_t t : link_tracks(*snap, shown))
            if (t != kNone)
                app_.set_lyric_offset(t, 0, true, now, LogBy::Unit);
    for (const auto& g : d.gone) {
        lyr_.erase(g.first);
        lyr_asked_.erase(g.first);
        lyrics_offset_set(g.first);
        app_.link_lyrics_changed(g.first);
    }
}

void LinkServer::probe_lyrics(int64_t now)
{
    if (songs_cause()) {
        lyr_held_ = true;
        lyr_cache_ = LyrCache();
        return;
    }
    if (lyr_held_) {
        lyr_held_ = false;
        lyr_asked_.clear();
    }
    uint32_t rev = snap_rev();
    if (rev != lyr_rev_) {
        lyr_rev_ = rev;
        lyr_.clear();
        lyr_asked_.clear();
    }
    std::shared_ptr<const Snapshot> snap = app_.link_snapshot();
    if (!snap)
        return;
    LinkSig s = poll_sig(now);
    LrcJob j;
    j.kind = LrcJob::Probe;
    for (uint32_t slot = s.slot; slot < s.slots && slot < s.slot + kLinkLyricsAhead; slot++) {
        uint32_t t = app_.link_track_at(slot);
        if (t >= snap->tracks())
            continue;
        uint64_t id = snap->track(t).id;
        if (lyr_.count(id) || !lyr_asked_.insert(id).second)
            continue;
        j.tracks.push_back(t);
    }
    if (j.tracks.empty())
        return;
    j.id = ++req_;
    j.snap = std::move(snap);
    art_->lyrics(std::move(j));
}

void LinkServer::lyr_reply(Peer& p, const LinkCommand& c, const std::vector<LrcLine>& lines,
                           const std::vector<std::string>& plain, const LrcCredit& credit, uint32_t crc,
                           uint32_t crc_full, int32_t shift, bool timed, uint32_t offset, bool has_have, uint32_t have,
                           bool has_full, uint32_t have_full, int64_t now)
{
    namespace t = proto::tag::LYR_GET_reply;
    namespace l = proto::tag::LyrLine;
    namespace o = proto::tag::LyrRole;
    bool synced = !lines.empty() || (timed && exact_bit(p)), syl = syl_bit(p), full = syl && has_full;
    uint32_t total = (uint32_t)(synced ? lines.size() : plain.size());
    if (!total && !synced) {
        p.s->fail(c, proto::err::notFound, "not found", now);
        return;
    }
    if (offset > 0 && (full ? have_full != crc_full : has_have && have != crc))
        offset = 0;
    if (offset > total) {
        p.s->fail(c, proto::err::badValue, "bad value", now);
        return;
    }
    bool head = offset == 0 && (full ? have_full == crc_full : has_have && have == crc);
    LinkWriter w;
    if (offset == 0)
        w.u32(t::crc, crc)
            .u8(t::kind, synced ? proto::val::LYRICS_KIND::synced : proto::val::LYRICS_KIND::plain)
            .u32(t::total, total);
    if (offset == 0 && syl)
        w.u32(t::crcFull, crc_full);
    if (offset == 0 && shift)
        w.i32(t::offsetMs, shift);
    if (offset == 0 && credit.on())
        w.str(t::credit, lrc_credit_text(credit));
    const size_t fill = (size_t)proto::maxPayload * proto::pageFillPct / 100;
    size_t used = w.size() + 2 * proto::tlvHeaderBytes + 5;
    std::vector<LinkWriter> recs;
    std::string packed;
    while (!head && offset + recs.size() < total) {
        size_t i = offset + recs.size();
        LinkWriter r;
        if (synced && syl) {
            const LrcLine& x = lines[i];
            LrcKeep k = lrc_keep(x, kLrcRecMax);
            r.u32(l::ms, (uint32_t)x.ms).str(l::text, k.text).i32(l::endMs, x.end_ms);
            packed.clear();
            lrc_pack(x.words, k.text.size(), packed);
            if (!packed.empty())
                r.bytes(l::words, packed.data(), packed.size());
            for (size_t j = 0; j < x.roles.size() && j < 8; j++) {
                if (!(k.roles >> j & 1))
                    continue;
                std::string_view rt = lrc_cut(x.roles[j].text);
                LinkWriter y;
                y.u8(o::kind, (uint8_t)x.roles[j].kind).str(o::text, rt);
                packed.clear();
                lrc_pack(x.roles[j].words, rt.size(), packed);
                if (!packed.empty())
                    y.bytes(o::words, packed.data(), packed.size());
                r.rec(l::role, y);
            }
        } else {
            if (synced)
                r.u32(l::ms, (uint32_t)lines[i].ms);
            r.str(l::text, lrc_cut(synced ? lines[i].text : plain[i]));
        }
        size_t n = proto::tlvHeaderBytes + r.size();
        if (!recs.empty() && used + n > fill)
            break;
        used += n;
        recs.push_back(std::move(r));
    }
    w.u32(t::offset, offset).flag(t::more, offset + recs.size() < total && !head);
    for (const LinkWriter& r : recs)
        w.rec(t::line, r);
    p.s->reply(c, w, now);
}

void LinkServer::lyr_svc(Peer& p, const LinkCommand& c, int64_t now)
{
    const LinkBody& b = c.body;
    std::string id = b.str("service");
    uint64_t key = b.u("serviceKey");
    uint8_t code = 0;
    if (p.refused)
        code = proto::err::refused;
    else if (!b.has("service") || !b.has("serviceKey") || b.has("track") || b.has("phoneFile"))
        code = proto::err::badValue;
    const Lyrics* l = code ? nullptr : app_.link_svc_lyrics(id, key);
    if (!l) {
        code = code ? code : proto::err::notFound;
        p.s->fail(c, code, link_err_text(code), now);
        return;
    }
    lyr_reply(p, c, l->lines, l->plain, l->credit, l->crc, l->crc_full, l->offset_ms, l->timed,
              (uint32_t)std::min<uint64_t>(b.u("offset"), UINT32_MAX), b.has("have"), (uint32_t)b.u("have"),
              b.has("haveFull"), (uint32_t)b.u("haveFull"), now);
}

void LinkServer::lyr_get(Peer& p, LinkCommand& c, int64_t now)
{
    if (p.cls == LinkClass::web && (c.body.has("service") || c.body.has("serviceKey")))
        return lyr_svc(p, c, now);
    std::shared_ptr<const Snapshot> snap = app_.link_snapshot();
    uint8_t code = 0;
    uint32_t t = kNone;
    bool card = false, phone = c.body.has("phoneFile");
    std::string rel;
    if (p.refused)
        code = proto::err::refused;
    else if (!art_)
        code = proto::err::busy;
    else if (phone && p.cls == LinkClass::web) {
        LinkSig sig = app_.link_sig(now, card_cause());
        if (c.body.has("track"))
            code = proto::err::badValue;
        else if (!sig.phone_file || sig.phone_address.empty() || c.body.u("phoneFile") != sig.phone_file)
            code = proto::err::notFound;
        else
            rel = phone_path(sig.phone_address, sig.phone_file);
    } else if (phone)
        code = phone_lrc(p, c, false, rel);
    else if (!c.body.has("track"))
        code = proto::err::badValue;
    if (!code)
        card = phone ? card_cause() : songs_cause();
    if (!code && !card && !phone && !snap)
        code = proto::err::noLibrary;
    else if (!code && !card && !phone && (t = link_tracks(*snap, {c.body.u("track")})[0]) == kNone)
        code = proto::err::staleRev;
    uint64_t id = phone ? hash64(rel) : c.body.u("track");
    uint32_t offset = (uint32_t)std::min<uint64_t>(c.body.u("offset"), UINT32_MAX);
    bool has_have = c.body.has("have"), has_full = c.body.has("haveFull");
    uint32_t have = (uint32_t)c.body.u("have"), have_full = (uint32_t)c.body.u("haveFull");
    const Lyrics* mem = code ? nullptr : app_.link_lyrics(id);
    if (card && !mem) {
        lyr_cache_ = LyrCache();
        log_info("funeos: companion LYR_GET %016llx, %s\n", (unsigned long long)id, kCardUnavailable);
        fail_card(p, c, now);
        return;
    }
    if (mem) {
        log_info("funeos: companion LYR_GET %016llx offset %u, playing\n", (unsigned long long)id, offset);
        lyr_reply(p, c, mem->lines, mem->plain, mem->credit, mem->crc, mem->crc_full, mem->offset_ms, mem->timed,
                  offset, has_have, have, has_full, have_full, now);
        return;
    }
    if (!code && offset > 0 && lyr_cache_.ok && lyr_cache_.track == id && lyr_cache_.rev == snap_rev()) {
        lyr_reply(p, c, lyr_cache_.lines, lyr_cache_.plain, lyr_cache_.credit, lyr_cache_.crc, lyr_cache_.crc_full,
                  lyr_cache_.shift, lyr_cache_.timed, offset, has_have, have, has_full, have_full, now);
        return;
    }
    if (!code && lyr_get_)
        code = proto::err::busy;
    if (code) {
        log_info("funeos: companion LYR_GET %016llx, %s\n", (unsigned long long)id, link_err_text(code));
        p.s->fail(c, code, link_err_text(code), now);
        return;
    }
    LrcJob j;
    j.kind = LrcJob::Get;
    j.id = ++req_;
    j.snap = std::move(snap);
    if (!phone)
        j.tracks.push_back(t);
    j.rel = rel;
    fill_offsets(j);
    Pending q;
    q.id = j.id;
    q.gen = p.gen;
    q.offset = offset;
    q.have = have;
    q.has_have = has_have;
    q.have_full = have_full;
    q.has_full = has_full;
    q.rev = snap_rev();
    q.c.type = c.type;
    q.c.flags = c.flags;
    q.c.seq = c.seq;
    pending_.push_back(std::move(q));
    c.deferred = true;
    lyr_get_ = j.id;
    log_info("funeos: companion LYR_GET %016llx offset %u, read\n", (unsigned long long)id, offset);
    art_->lyrics(std::move(j));
}

void LinkServer::lyr_get_done(LrcDone& d, int64_t now)
{
    if (lyr_get_ == d.id)
        lyr_get_ = 0;
    auto it = std::find_if(pending_.begin(), pending_.end(), [&](const Pending& q) { return q.id == d.id; });
    if (it == pending_.end())
        return;
    Pending q = std::move(*it);
    pending_.erase(it);
    bool ok = d.code == LrcCode::Ok && d.asked.size() == 1;
    uint32_t crc = ok ? lyrics_crc(d.lines, d.plain) : 0, crc_full = ok ? lyrics_crc_full(d.lines, d.plain) : 0;
    int32_t shift = ok && !d.offsets.empty() ? d.offsets[0] : 0;
    bool timed = ok && !d.flags.empty() && d.flags[0].have == LrcHave::Synced;
    if (ok && q.rev == snap_rev() && offset_fresh(d, d.asked[0])) {
        lyr_cache_.ok = true;
        lyr_cache_.track = d.asked[0];
        lyr_cache_.rev = q.rev;
        lyr_cache_.crc = crc;
        lyr_cache_.crc_full = crc_full;
        lyr_cache_.shift = shift;
        lyr_cache_.timed = timed;
        lyr_cache_.lines = d.lines;
        lyr_cache_.plain = d.plain;
        lyr_cache_.credit = d.credit;
    } else {
        lyr_cache_ = LyrCache();
    }
    Peer* p = peer(q.gen);
    if (!p)
        return;
    if (!ok && d.code == LrcCode::Busy && card_cause()) {
        fail_card(*p, q.c, now);
    } else if (!ok) {
        uint8_t code =
            d.code == LrcCode::Ok ? (uint8_t)proto::err::busy : err_of(d.code, p->s->app_minor() >= kLinkErrMinor);
        p->s->fail(q.c, code, text_of(d.code, code), now);
    } else {
        lyr_reply(*p, q.c, d.lines, d.plain, d.credit, crc, crc_full, shift, timed, q.offset, q.has_have, q.have,
                  q.has_full, q.have_full, now);
    }
    tick(*p, now);
}

void LinkServer::lyr_offset(Peer& p, LinkCommand& c, int64_t now)
{
    std::shared_ptr<const Snapshot> snap = app_.link_snapshot();
    bool set = c.body.has("ms");
    int64_t ms = c.body.i("ms");
    uint8_t code = 0;
    uint32_t t = kNone;
    bool card = false;
    if (p.refused)
        code = proto::err::refused;
    else if ((card = songs_cause()))
        code = card_err(p);
    else if (!c.body.has("track") || (set && (ms < -proto::lyrOffsetMaxMs || ms > proto::lyrOffsetMaxMs)))
        code = proto::err::badValue;
    else if (!snap)
        code = proto::err::noLibrary;
    else if ((t = link_tracks(*snap, {c.body.u("track")})[0]) == kNone)
        code = proto::err::staleRev;
    log_info("funeos: companion LYR_OFFSET seq %u track %016llx %s, %s\n", c.seq, (unsigned long long)c.body.u("track"),
             set ? "set" : "read", code ? link_err_text(code) : "ok");
    if (card) {
        fail_card(p, c, now);
        return;
    }
    if (code) {
        p.s->fail(c, code, link_err_text(code), now);
        return;
    }
    if (set)
        app_.set_lyric_offset(t, (int32_t)ms, true, now, link_by(p.cls));
    LinkWriter w;
    if (int32_t v = app_.lyric_offset(snap->track(t).id))
        w.i32(proto::tag::LYR_OFFSET_reply::ms, v);
    p.s->reply(c, w, now);
}

}
