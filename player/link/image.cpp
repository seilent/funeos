#include <algorithm>

#include "../core/log.h"
#include "../lib/art.h"
#include "../ui/app.h"
#include "server.h"

namespace fd {

static_assert(kSrcMaxSide == proto::imgSrcMaxSide && kSrcMaxBytes == proto::imgSrcMaxBytes, "image source limits");

namespace {

uint8_t err_of(PushCode c, bool named)
{
    switch (c) {
    case PushCode::Ok:
        return 0;
    case PushCode::Crc:
        return proto::err::crc;
    case PushCode::TooBig:
        return proto::err::tooBig;
    case PushCode::BadValue:
        return proto::err::badValue;
    case PushCode::NoSpace:
        return proto::err::noSpace;
    case PushCode::Busy:
        return proto::err::busy;
    case PushCode::WriteError:
        return named ? proto::err::readOnly : proto::err::busy;
    case PushCode::Refused:
        return proto::err::refused;
    case PushCode::NotFound:
        return proto::err::notFound;
    case PushCode::Failed:
        return proto::err::unknown;
    case PushCode::ReadOnly:
        return named ? proto::err::readOnly : proto::err::unknown;
    }
    return proto::err::unknown;
}

uint8_t origin_bit(const LinkBody& b)
{
    if (!b.has("origin"))
        return 0;
    return b.u("origin") == proto::val::IMG_ORIGIN::phone ? kOriginPhone : kOriginLibrary;
}

uint8_t abort_of(PushCode c)
{
    namespace a = proto::val::ABORT_CODE;
    switch (c) {
    case PushCode::Crc:
        return a::crc;
    case PushCode::BadValue:
        return a::badValue;
    case PushCode::NoSpace:
        return a::noSpace;
    case PushCode::Busy:
        return a::busy;
    default:
        return a::writeError;
    }
}

}

LinkServer::Peer* LinkServer::peer(uint32_t gen)
{
    for (auto& p : peers_)
        if (p->gen == gen && !p->s->closed())
            return p.get();
    return nullptr;
}

bool LinkServer::in_flight(const Peer& p, uint8_t type) const
{
    return std::any_of(pending_.begin(), pending_.end(),
                       [&](const Pending& q) { return q.gen == p.gen && q.c.type == type; });
}

void LinkServer::image(Peer& p, LinkCommand& c, int64_t now)
{
    namespace m = proto::msg;
    if (c.type == m::IMG_ABORT)
        return;
    if (!art_ || p.refused) {
        if (c.want())
            p.s->fail(c, p.refused ? (uint8_t)proto::err::refused : (uint8_t)proto::err::busy,
                      p.refused ? "refused" : "busy", now);
        return;
    }
    if (c.type == m::IMG_BEGIN && phone_ && phone_->img_hold()) {
        p.push = 0;
        p.s->fail(c, proto::err::busy, "busy", now);
        return;
    }
    if (c.type != m::IMG_LIST && card_cause()) {
        if (c.type == m::IMG_DATA) {
            if (p.push && c.body.get("data")) {
                log_info("funeos: companion push %u aborted, %s\n", p.push, kCardUnavailable);
                card_state(p, now);
                p.s->abort_image(card_abort(p), now);
                p.push = 0;
            }
            return;
        }
        if (c.type == m::IMG_BEGIN || c.type == m::IMG_END)
            p.push = 0;
        if (c.want())
            fail_card(p, c, now);
        return;
    }
    PushJob j;
    j.id = ++req_;
    j.by = link_by(p.cls);
    switch (c.type) {
    case m::IMG_BEGIN:
        if (!c.body.has("name") || !c.body.has("total") || !c.body.has("crc") || !c.body.has("kind")) {
            p.push = 0;
            p.s->fail(c, proto::err::badValue, "bad value", now);
            return;
        }
        j.kind = PushJob::Begin;
        j.push = p.push = ++push_;
        j.head.name = c.body.str("name");
        j.head.mbid = c.body.str("mbid");
        j.head.total = (uint32_t)std::min<uint64_t>(c.body.u("total"), UINT32_MAX);
        j.head.crc = (uint32_t)c.body.u("crc");
        j.head.w = (int)c.body.u("w");
        j.head.h = (int)c.body.u("h");
        j.head.wrong = c.body.u("wrongArtist") != 0;
        j.head.source = c.body.str("source");
        j.head.credit = c.body.str("credit");
        j.head.origin = origin_bit(c.body);
        j.head.full = c.body.u("full") != 0;
        if ((j.head.full && !p.s->app_bit(proto::feature::imgSource)) || svc_source(j.head.source) ||
            unit_source(j.head.source)) {
            p.push = 0;
            p.s->fail(c, proto::err::badValue, "bad value", now);
            return;
        }
        if (j.head.full) {
            j.head.fx = c.body.has("focusX") ? (uint16_t)std::min<uint64_t>(c.body.u("focusX"), 0xFFFE) : kNoFocus;
            j.head.fy = c.body.has("focusY") ? (uint16_t)std::min<uint64_t>(c.body.u("focusY"), 0xFFFE) : kNoFocus;
        }
        log_info("funeos: companion IMG_BEGIN %s %u bytes%s, push %u\n", j.head.name.c_str(), j.head.total,
                 j.head.full ? " full" : "", j.push);
        break;
    case m::IMG_DATA: {
        const LinkField* d = c.body.get("data");
        if (!p.push || !d)
            return;
        j.kind = PushJob::Data;
        j.push = p.push;
        j.offset = (uint32_t)c.body.u("offset");
        j.bytes.assign(d->s.begin(), d->s.end());
        break;
    }
    case m::IMG_END:
        j.kind = PushJob::End;
        j.push = p.push;
        j.crc = (uint32_t)c.body.u("crc");
        p.push = 0;
        break;
    case m::IMG_LIST:
        if (!c.want())
            return;
        if (in_flight(p, m::IMG_LIST)) {
            log_info("funeos: companion IMG_LIST seq %u, busy, one in flight\n", c.seq);
            p.s->fail(c, proto::err::busy, "busy", now);
            return;
        }
        j.kind = PushJob::List;
        break;
    case m::IMG_DEL:
        if (!c.want())
            return;
        if (c.body.str("name").empty()) {
            p.s->fail(c, proto::err::badValue, "bad value", now);
            return;
        }
        if (in_flight(p, m::IMG_DEL)) {
            log_info("funeos: companion IMG_DEL seq %u, busy, one in flight\n", c.seq);
            p.s->fail(c, proto::err::busy, "busy", now);
            return;
        }
        j.kind = PushJob::Del;
        j.name = c.body.str("name");
        j.hide = !fetch_bit(p);
        break;
    case m::IMG_TAG:
        if (!c.want())
            return;
        if (c.body.str("name").empty() || !c.body.has("origin")) {
            p.s->fail(c, proto::err::badValue, "bad value", now);
            return;
        }
        if (origin_bit(c.body) == kOriginPhone && app_.link_library_artist(c.body.str("name"))) {
            p.s->fail(c, proto::err::refused, "refused", now);
            return;
        }
        if (in_flight(p, m::IMG_TAG)) {
            log_info("funeos: companion IMG_TAG seq %u, busy, one in flight\n", c.seq);
            p.s->fail(c, proto::err::busy, "busy", now);
            return;
        }
        j.kind = PushJob::Tag;
        j.name = c.body.str("name");
        j.head.origin = origin_bit(c.body);
        j.hide = !fetch_bit(p);
        break;
    default:
        return;
    }
    if (c.want() && c.type != m::IMG_DATA) {
        Pending q;
        q.id = j.id;
        q.gen = p.gen;
        q.offset = (uint32_t)c.body.u("offset");
        q.count = (uint32_t)c.body.u("count", UINT32_MAX);
        q.c.type = c.type;
        q.c.flags = c.flags;
        q.c.seq = c.seq;
        pending_.push_back(std::move(q));
        c.deferred = true;
    }
    art_->push(std::move(j));
}

void LinkServer::image_done(PushDone& d, int64_t now)
{
    if (d.kind == PushJob::Data) {
        for (auto& p : peers_)
            if (p->push == d.push && !p->s->closed()) {
                log_info("funeos: companion push %u aborted, code %d\n", d.push, (int)d.code);
                bool card = d.code == PushCode::Busy && card_cause();
                if (card)
                    card_state(*p, now);
                p->s->abort_image(card ? card_abort(*p) : abort_of(d.code), now);
                p->push = 0;
                tick(*p, now);
            }
        return;
    }
    auto it = std::find_if(pending_.begin(), pending_.end(), [&](const Pending& q) { return q.id == d.id; });
    if (it == pending_.end())
        return;
    Pending q = std::move(*it);
    pending_.erase(it);
    Peer* p = peer(q.gen);
    if (!p)
        return;
    if (d.kind == PushJob::Begin && d.code != PushCode::Ok && p->push == d.push)
        p->push = 0;
    if (d.code == PushCode::Busy && card_cause()) {
        fail_card(*p, q.c, now);
        tick(*p, now);
        return;
    }
    if (d.code != PushCode::Ok) {
        uint8_t code = err_of(d.code, p->s->app_minor() >= kLinkErrMinor);
        const char* text = d.code == PushCode::ReadOnly   ? "card read only"
                           : d.code == PushCode::NoSpace  ? "card full"
                           : code == proto::err::unknown  ? "card error"
                           : code == proto::err::readOnly ? kLinkWriteError
                                                          : link_err_text(code);
        log_info("funeos: companion image request seq %u failed: %s\n", q.c.seq, text);
        p->s->fail(q.c, code, text, now);
        tick(*p, now);
        return;
    }
    LinkWriter w;
    if (d.kind == PushJob::Begin) {
        namespace t = proto::tag::IMG_BEGIN_reply;
        w.u32(t::offset, d.offset).u32(t::crc, d.crc);
        log_info("funeos: companion IMG_BEGIN reply offset %u\n", d.offset);
    } else if (d.kind == PushJob::End) {
        log_info("funeos: companion IMG_END ok, push %u\n", d.push);
    } else if (d.kind == PushJob::List) {
        namespace t = proto::tag::IMG_LIST_reply;
        namespace e = proto::tag::ImgEntry;
        namespace v = proto::tag::Prov;
        bool src = p->s->app_bit(proto::feature::imgSource), made = made_bit(*p), share = fetch_bit(*p);
        auto made_s = [&](const ArtistEntry& a) {
            return made && a.made >= kTouchFrom && a.made <= (int64_t)UINT32_MAX;
        };
        if (!share) {
            uint64_t unit = 0;
            for (const ArtistEntry& a : d.entries)
                if (unit_source(a.source))
                    unit += a.size;
            d.entries.erase(std::remove_if(d.entries.begin(), d.entries.end(),
                                           [](const ArtistEntry& a) { return unit_source(a.source); }),
                            d.entries.end());
            d.bytes -= std::min(d.bytes, unit);
            d.cap -= std::min(d.cap, unit);
        }
        size_t cap = (size_t)proto::maxPayload * proto::pageFillPct / 100, used = src ? 51 : 40;
        uint32_t total = (uint32_t)d.entries.size(), from = std::min(q.offset, total), n = 0;
        while (from + n < total && n < q.count) {
            const ArtistEntry& a = d.entries[from + n];
            size_t size = 6 + a.name.size() + (a.mbid.empty() ? 0 : 3 + a.mbid.size()) +
                          4 * (size_t)(((a.origin & kOriginLibrary) != 0) + ((a.origin & kOriginPhone) != 0)) +
                          (src ? (a.held ? 25 : 18) + (made_s(a) ? 7 : 0) : 0) +
                          (share && unit_source(a.source)
                               ? 10 + a.source.size() + (a.credit.empty() ? 0 : 3 + a.credit.size())
                               : 0);
            if (n > 0 && used + size > cap)
                break;
            used += size;
            n++;
        }
        w.u32(t::offset, from).u32(t::total, total).flag(t::more, from + n < total);
        for (uint32_t i = from; i < from + n; i++) {
            LinkWriter r;
            r.str(e::name, d.entries[i].name);
            if (!d.entries[i].mbid.empty())
                r.str(e::mbid, d.entries[i].mbid);
            if (d.entries[i].origin & kOriginLibrary)
                r.u8(e::origin, proto::val::IMG_ORIGIN::library);
            if (d.entries[i].origin & kOriginPhone)
                r.u8(e::origin, proto::val::IMG_ORIGIN::phone);
            if (src) {
                const ArtistEntry& a = d.entries[i];
                r.flag(e::full, a.full).u32(e::shownS, a.mtime >= kTouchFrom ? (uint32_t)a.mtime : 0);
                if (a.drawn)
                    r.u32(e::crc, a.crc);
                if (a.held)
                    r.u32(e::srcCrc, a.held_crc);
                if (made_s(a))
                    r.u32(e::srcMadeS, (uint32_t)a.made);
            }
            if (share && unit_source(d.entries[i].source)) {
                LinkWriter pv;
                pv.u8(v::by, proto::val::PROV_BY::unit).str(v::source, d.entries[i].source);
                if (!d.entries[i].credit.empty())
                    pv.str(v::credit, d.entries[i].credit);
                r.rec(e::prov, pv);
            }
            w.rec(t::entry, r);
        }
        if (!src) {
            w.u64(t::bytes, d.bytes).u64(t::cap, d.cap);
        } else {
            uint64_t bytes = d.bytes + d.src_bytes, room = d.free > 0 ? (uint64_t)d.free : 0;
            w.u64(t::bytes, bytes).u64(t::cap, bytes + room).u64(t::srcRoom, room);
        }
    }
    p->s->reply(q.c, w, now);
    tick(*p, now);
}

void LinkServer::art_done(int64_t now)
{
    App::System sys(app_);
    if (!art_)
        return;
    PushDone d;
    while (art_->take_push(d))
        image_done(d, now);
    LrcDone ld;
    while (art_->take_lyrics(ld)) {
        if (!ld.gone.empty())
            lyrics_gone(ld, now);
        if (ld.fetch && fetch_done_) {
            fetch_done_(ld);
            if (ld.kind != LrcJob::PutIfAbsent)
                continue;
        }
        if (ld.kind == LrcJob::CoverPut)
            continue;
        lyrics_done(ld, now);
    }
    uint32_t started = 0;
    while (art_->take_started(started))
        art_get_started(started, now);
    GetDone gd;
    while (art_->take_get(GetOwner::Link, gd))
        art_get_done(gd, now);
    UpdDone ud;
    while (art_->take_update(ud, UpdFrom::Phone))
        if (ud.book)
            book_done(ud, now);
        else if (ud.pkg)
            pkg_done(ud, now);
        else
            update_done(ud, now);
    poll(now);
}

}
