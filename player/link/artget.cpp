#include <algorithm>

#include "../core/log.h"
#include "../lib/art.h"
#include "../lib/index.h"
#include "../ui/app.h"
#include "library.h"
#include "server.h"

namespace fd {

namespace {

bool same_art(const Snapshot& was, const Snapshot& now, uint64_t id)
{
    uint32_t a = link_tracks(was, {id})[0], b = link_tracks(now, {id})[0];
    if (a == kNone || b == kNone)
        return false;
    std::vector<ArtSource> x = art_sources(was, a, std::string()), y = art_sources(now, b, std::string());
    return std::equal(x.begin(), x.end(), y.begin(), y.end(), [](const ArtSource& l, const ArtSource& r) {
        return l.key == r.key && l.kind == r.kind && l.cid == r.cid;
    });
}

}

void LinkServer::art_reply(Peer& p, const LinkCommand& c, uint32_t offset, bool has_have, uint32_t have,
                           int64_t now)
{
    const ArtJpeg& j = art_cache_.jpg;
    art_reply(p, c, j.bytes, j.crc, j.side, j.side, art_cache_.cid, offset, has_have, have, now);
}

void LinkServer::art_reply(Peer& p, const LinkCommand& c, const std::vector<uint8_t>& bytes, uint32_t crc, int wpx,
                           int hpx, uint64_t cid, uint32_t offset, bool has_have, uint32_t have, int64_t now)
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
    if (offset == 0 && cid && art_bit(p))
        w.u64(t::art, cid);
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
    } else if (p.cls == LinkClass::web && std::count_if(pending_.begin(), pending_.end(), [&](const Pending& q) {
                   return q.gen == p.gen && q.c.type == proto::msg::ART_GET;
               }) + std::count_if(svc_arts_.begin(), svc_arts_.end(), [&](const SvcArtWait& w) {
                   return w.gen == p.gen;
               }) >= kLinkWebArtGets) {
        code = proto::err::busy;
    } else if (c.body.has("service") || c.body.has("serviceKey")) {
        svc_art_get(p, c, now);
        return;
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
            art_reply(p, c, a->jpg, a->crc, a->w, a->h, 0, offset, c.body.has("have"), (uint32_t)c.body.u("have"),
                      now);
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
    if (art_cache_.ok && !art_cache_.svc && art_cache_.track == id && art_cache_.px == px &&
        art_cache_.rev == snap_rev()) {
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
    q.snap = j.snap;
    q.c.type = c.type;
    q.c.flags = c.flags;
    q.c.seq = c.seq;
    pending_.push_back(std::move(q));
    c.deferred = true;
    log_info("funeos: companion ART_GET %016llx %d px, encode\n", (unsigned long long)id, px);
    art_->art_get(std::move(j));
}

void LinkServer::art_get_started(uint32_t id, int64_t now)
{
    auto it = std::find_if(pending_.begin(), pending_.end(),
                           [&](const Pending& q) { return q.id == id && q.c.type == proto::msg::ART_GET; });
    if (it == pending_.end())
        return;
    if (Peer* p = peer(it->gen))
        p->s->started(it->c, now);
}

void LinkServer::art_get_done(GetDone& d, int64_t now)
{
#if FD_WEB
    if (photo_.ask && photo_.ask == d.id) {
        photo_found(d, now);
        return;
    }
#endif
    auto it = std::find_if(pending_.begin(), pending_.end(), [&](const Pending& q) { return q.id == d.id; });
    if (it == pending_.end())
        return;
    Pending q = std::move(*it);
    pending_.erase(it);
    bool moved = false;
    if (!q.svc && q.snap && (d.code == GetCode::Ok || d.code == GetCode::NotFound) && q.rev != snap_rev()) {
        std::shared_ptr<const Snapshot> cur = app_.link_snapshot();
        moved = !cur || !same_art(*q.snap, *cur, d.track);
    }
    if (d.code == GetCode::Ok && !moved) {
        art_cache_.ok = true;
        art_cache_.svc = q.svc;
        art_cache_.track = q.svc ? 0 : d.track;
        art_cache_.cid = q.svc ? 0 : d.cid;
        art_cache_.service = q.service;
        art_cache_.key = q.key;
        art_cache_.size = q.size;
        art_cache_.mtime = q.mtime;
        art_cache_.rev = q.rev;
        art_cache_.px = d.px;
        art_cache_.jpg = std::move(d.jpg);
    }
    Peer* p = peer(q.gen);
    if (!p)
        return;
    if (moved) {
        log_info("funeos: companion ART_GET %016llx, art moved in a rescan, stale rev\n", (unsigned long long)d.track);
        p->s->fail(q.c, proto::err::staleRev, "stale rev", now);
    } else if (d.code == GetCode::NotFound)
        p->s->fail(q.c, proto::err::notFound, "not found", now);
    else if (d.code == GetCode::Busy)
        p->s->fail(q.c, proto::err::busy, "busy", now);
    else
        art_reply(*p, q.c, q.offset, q.has_have, q.have, now);
    tick(*p, now);
}

bool LinkServer::svc_art_job(uint32_t gen, const LinkCommand& c, const std::string& id, uint64_t key,
                             const SvcArtFile& f, uint32_t offset, bool has_have, uint32_t have, int64_t now)
{
    Peer* p = peer(gen);
    if (!p || !p->s->open())
        return false;
    if (art_cache_.ok && art_cache_.svc && art_cache_.service == id && art_cache_.key == key &&
        art_cache_.size == f.size && art_cache_.mtime == f.mtime && art_cache_.px == f.px) {
        art_reply(*p, c, offset, has_have, have, now);
        return true;
    }
    GetJob j;
    j.id = ++req_;
    j.px = f.px;
    j.file = f.path;
    j.size = f.size;
    j.mtime = f.mtime;
    Pending q;
    q.id = j.id;
    q.gen = gen;
    q.offset = offset;
    q.have = have;
    q.has_have = has_have;
    q.svc = true;
    q.service = id;
    q.key = key;
    q.size = f.size;
    q.mtime = f.mtime;
    q.c.type = c.type;
    q.c.flags = c.flags;
    q.c.seq = c.seq;
    pending_.push_back(std::move(q));
    log_info("funeos: companion ART_GET %s %016llx, read %s\n", id.c_str(), (unsigned long long)key, f.path.c_str());
    art_->art_get(std::move(j));
    return true;
}

void LinkServer::svc_art_get(Peer& p, LinkCommand& c, int64_t now)
{
    const LinkBody& b = c.body;
    std::string id = b.str("service"), ref;
    uint64_t key = b.u("serviceKey");
    uint32_t offset = (uint32_t)std::min<uint64_t>(b.u("offset"), UINT32_MAX);
    bool current = false;
    uint8_t code = 0;
    SvcArtFile f;
    SvcArtState st = SvcArtState::Missed;
    if (!(now_bit(p) || p.cls == LinkClass::web) || !b.has("service") || !b.has("serviceKey") || b.has("track") || b.has("px"))
        code = proto::err::badValue;
    else if (!art_)
        code = proto::err::busy;
    else if (!app_.link_svc_art(id, key, ref, current))
        code = proto::err::notFound;
    else if ((st = app_.link_svc_peek(id, ref, f)) == SvcArtState::Wanted && current)
        st = app_.link_svc_want(id, ref, f);
    if (!code && (st == SvcArtState::Missed || (st == SvcArtState::Wanted && !current)))
        code = proto::err::notFound;
    if (code) {
        p.s->fail(c, code, link_err_text(code), now);
        return;
    }
    if (st == SvcArtState::Wanted) {
        SvcArtWait w;
        w.gen = p.gen;
        w.offset = offset;
        w.have = (uint32_t)b.u("have");
        w.has_have = b.has("have");
        w.id = id;
        w.ref = ref;
        w.key = key;
        w.drop_at = now + proto::requestTimeoutMs;
        w.c.type = c.type;
        w.c.flags = c.flags;
        w.c.seq = c.seq;
        svc_arts_.push_back(std::move(w));
        c.deferred = true;
        log_info("funeos: companion ART_GET %s %016llx, waits for the cover\n", id.c_str(), (unsigned long long)key);
        return;
    }
    if (svc_art_job(p.gen, c, id, key, f, offset, b.has("have"), (uint32_t)b.u("have"), now))
        c.deferred = true;
}

void LinkServer::svc_art_poll(int64_t now)
{
    for (size_t i = 0; i < svc_arts_.size();) {
        SvcArtWait& w = svc_arts_[i];
        Peer* p = peer(w.gen);
        SvcArtFile f;
        SvcArtState st = p && p->s->open() && now < w.drop_at ? app_.link_svc_peek(w.id, w.ref, f) : SvcArtState::Missed;
        if (st == SvcArtState::Wanted) {
            if (next_at_ < 0 || w.drop_at < next_at_)
                next_at_ = w.drop_at;
            i++;
            continue;
        }
        SvcArtWait done = std::move(w);
        svc_arts_.erase(svc_arts_.begin() + (long)i);
        if (!p || !p->s->owes(done.c))
            continue;
        if (now >= done.drop_at)
            p->s->fail(done.c, proto::err::busy, link_err_text(proto::err::busy), now);
        else if (st == SvcArtState::Ready)
            svc_art_job(done.gen, done.c, done.id, done.key, f, done.offset, done.has_have, done.have, now);
        else
            p->s->fail(done.c, proto::err::notFound, link_err_text(proto::err::notFound), now);
        tick(*p, now);
    }
}

}
