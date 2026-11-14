#include <algorithm>

#include "../core/log.h"
#include "../lib/art.h"
#include "../lib/index.h"
#include "../ui/app.h"
#include "library.h"
#include "server.h"

namespace fd {

void LinkServer::art_reply(Peer& p, const LinkCommand& c, uint32_t offset, bool has_have, uint32_t have,
                           int64_t now)
{
    const ArtJpeg& j = art_cache_.jpg;
    art_reply(p, c, j.bytes, j.crc, j.side, j.side, offset, has_have, have, now);
}

void LinkServer::art_reply(Peer& p, const LinkCommand& c, const std::vector<uint8_t>& bytes, uint32_t crc, int wpx,
                           int hpx, uint32_t offset, bool has_have, uint32_t have, int64_t now)
{
    namespace t = proto::tag::ART_GET_reply;
    uint32_t total = (uint32_t)bytes.size();
    if (offset > 0 && has_have && have != crc)
        offset = 0;
    if (offset > total) {
        p.s->fail(c, proto::err::badValue, "bad value", now);
        return;
    }
    LinkWriter w;
    if (offset == 0)
        w.u32(t::crc, crc).u32(t::total, total).u16(t::w, (uint16_t)wpx).u16(t::h, (uint16_t)hpx);
    w.u32(t::offset, offset);
    if (!(offset == 0 && has_have && have == crc)) {
        size_t n = std::min<size_t>((size_t)proto::artChunk, total - offset);
        w.bytes(t::data, bytes.data() + offset, n);
    }
    p.s->reply(c, w, now);
}

void LinkServer::art_get(Peer& p, LinkCommand& c, int64_t now)
{
    std::shared_ptr<const Snapshot> snap = app_.link_snapshot();
    uint8_t code = 0;
    uint32_t t = kNone;
    if (p.refused) {
        code = proto::err::refused;
    } else if (phone_ && phone_->img_hold()) {
        code = proto::err::busy;
    } else if (c.body.has("track") && c.body.u("track") == 0) {
        const PhoneArt* a = app_.link_phone_art();
        if (!c.body.has("px"))
            code = proto::err::badValue;
        else if (!app_.link_phone())
            code = proto::err::staleRev;
        else if (!a)
            code = proto::err::notFound;
        if (!code) {
            uint32_t offset = (uint32_t)std::min<uint64_t>(c.body.u("offset"), UINT32_MAX);
            art_reply(p, c, a->jpg, a->crc, a->w, a->h, offset, c.body.has("have"), (uint32_t)c.body.u("have"), now);
            return;
        }
    } else if (!art_)
        code = proto::err::busy;
    else if (!c.body.has("track") || !c.body.has("px"))
        code = proto::err::badValue;
    else if (!snap)
        code = proto::err::noLibrary;
    else if ((t = link_tracks(*snap, {c.body.u("track")})[0]) == kNone)
        code = proto::err::staleRev;
    if (code) {
        p.s->fail(c, code, code == proto::err::badValue    ? "bad value"
                           : code == proto::err::refused   ? "refused"
                           : code == proto::err::noLibrary ? "no library"
                           : code == proto::err::staleRev  ? "stale rev"
                           : code == proto::err::notFound  ? "not found"
                                                           : "busy",
                  now);
        return;
    }
    int px = (int)std::clamp<uint64_t>(c.body.u("px"), (uint64_t)proto::artMinPx, (uint64_t)proto::artMaxPx);
    uint64_t id = c.body.u("track");
    uint32_t offset = (uint32_t)std::min<uint64_t>(c.body.u("offset"), UINT32_MAX);
    bool has_have = c.body.has("have");
    uint32_t have = (uint32_t)c.body.u("have");
    if (art_cache_.ok && art_cache_.track == id && art_cache_.px == px && art_cache_.rev == snap_rev()) {
        art_reply(p, c, offset, has_have, have, now);
        return;
    }
    GetJob j;
    j.id = ++req_;
    j.snap = std::move(snap);
    j.track = t;
    j.px = px;
    Pending q;
    q.id = j.id;
    q.gen = p.gen;
    q.offset = offset;
    q.have = have;
    q.has_have = has_have;
    q.rev = snap_rev();
    q.c.type = c.type;
    q.c.flags = c.flags;
    q.c.seq = c.seq;
    pending_.push_back(std::move(q));
    c.deferred = true;
    log_info("funeos: companion ART_GET %016llx %d px, encode\n", (unsigned long long)id, px);
    art_->art_get(std::move(j));
}

void LinkServer::art_get_done(GetDone& d, int64_t now)
{
    auto it = std::find_if(pending_.begin(), pending_.end(), [&](const Pending& q) { return q.id == d.id; });
    if (it == pending_.end())
        return;
    Pending q = std::move(*it);
    pending_.erase(it);
    if (d.code == GetCode::Ok) {
        art_cache_.ok = true;
        art_cache_.track = d.track;
        art_cache_.rev = q.rev;
        art_cache_.px = d.px;
        art_cache_.jpg = std::move(d.jpg);
    }
    Peer* p = peer(q.gen);
    if (!p)
        return;
    if (d.code == GetCode::NotFound)
        p->s->fail(q.c, proto::err::notFound, "not found", now);
    else if (d.code == GetCode::Busy)
        p->s->fail(q.c, proto::err::busy, "busy", now);
    else
        art_reply(*p, q.c, q.offset, q.has_have, q.have, now);
    tick(*p, now);
}

}
