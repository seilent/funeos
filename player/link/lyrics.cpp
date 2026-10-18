#include <algorithm>

#include "../core/log.h"
#include "../lib/art.h"
#include "../lib/index.h"
#include "../lib/util.h"
#include "../ui/app.h"
#include "server.h"

namespace fd {

namespace {

uint8_t err_of(LrcCode c)
{
    switch (c) {
    case LrcCode::BadValue:
        return proto::err::badValue;
    case LrcCode::NoSpace:
        return proto::err::noSpace;
    case LrcCode::ReadOnly:
        return proto::err::readOnly;
    case LrcCode::Synced:
        return proto::err::refused;
    default:
        return proto::err::busy;
    }
}

const char* text_of(uint8_t code)
{
    namespace e = proto::err;
    switch (code) {
    case e::badValue:
        return "bad value";
    case e::tooBig:
        return "too big";
    case e::crc:
        return "crc";
    case e::staleRev:
        return "stale rev";
    case e::noLibrary:
        return "no library";
    case e::noSpace:
        return "no space";
    case e::readOnly:
        return "read only";
    case e::refused:
        return "refused";
    default:
        return "busy";
    }
}

}

void LinkServer::lyrics(Peer& p, LinkCommand& c, int64_t now)
{
    namespace m = proto::msg;
    bool put = c.type == m::LRC_PUT;
    std::shared_ptr<const Snapshot> snap = app_.link_snapshot();
    const LinkField* text = c.body.get("text");
    uint8_t code = 0;
    uint32_t t = kNone;
    if (p.refused)
        code = proto::err::refused;
    else if (!art_)
        code = proto::err::busy;
    else if (!c.body.has("track") ||
             (put && (!text || (!c.body.has("libRev") && !c.body.has("snapRev")) || !c.body.has("crc"))))
        code = proto::err::badValue;
    else if (put && text->s.size() > (size_t)proto::lrcMaxBytes)
        code = proto::err::tooBig;
    else if (uint8_t e = put ? rev_code(c.body, false, true) : 0)
        code = e;
    else if (put && crc32((const uint8_t*)text->s.data(), text->s.size()) != (uint32_t)c.body.u("crc"))
        code = proto::err::crc;
    else if (!snap)
        code = proto::err::noLibrary;
    else if ((t = link_tracks(*snap, {c.body.u("track")})[0]) == kNone)
        code = proto::err::staleRev;
    else if (put && snap->track(t).sub)
        code = proto::err::badValue;
    log_info("funeos: companion %s seq %u track %016llx, %s\n", put ? "LRC_PUT" : "LRC_DEL", c.seq,
             (unsigned long long)c.body.u("track"), code ? text_of(code) : "queued");
    if (code) {
        p.s->fail(c, code, text_of(code), now);
        return;
    }
    if (snap->track(t).sub) {
        p.s->reply(c, LinkWriter(), now);
        return;
    }
    LrcJob j;
    j.kind = put ? LrcJob::Put : LrcJob::Del;
    j.id = ++req_;
    j.snap = snap;
    j.tracks.push_back(t);
    if (put)
        j.text = text->s;
    Pending q;
    q.id = j.id;
    q.gen = p.gen;
    q.c.type = c.type;
    q.c.flags = c.flags;
    q.c.seq = c.seq;
    pending_.push_back(std::move(q));
    c.deferred = true;
    art_->lyrics(std::move(j));
}

void LinkServer::lyrics_done(LrcDone& d, int64_t now)
{
    if (lyr_rev_ == snap_rev())
        for (const auto& f : d.flags)
            lyr_[f.first] = f.second;
    if (d.kind == LrcJob::Probe) {
        if (d.code == LrcCode::Busy)
            for (uint64_t id : d.asked)
                lyr_asked_.erase(id);
        return;
    }
    for (uint64_t id : d.asked)
        app_.link_lyrics_changed(id);
    auto it = std::find_if(pending_.begin(), pending_.end(), [&](const Pending& q) { return q.id == d.id; });
    if (it == pending_.end())
        return;
    Pending q = std::move(*it);
    pending_.erase(it);
    Peer* p = peer(q.gen);
    if (!p)
        return;
    uint8_t code = d.code == LrcCode::Ok ? 0 : err_of(d.code);
    log_info("funeos: companion %s seq %u, %s\n", d.kind == LrcJob::Put ? "LRC_PUT" : "LRC_DEL", q.c.seq,
             code ? text_of(code) : "ok");
    if (code)
        p->s->fail(q.c, code, text_of(code), now);
    else
        p->s->reply(q.c, LinkWriter(), now);
    tick(*p, now);
}

void LinkServer::probe_lyrics()
{
    if (!app_.link_card_mounted() || art_->held()) {
        lyr_held_ = true;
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
    LinkSig s = app_.link_sig(0);
    LrcJob j;
    j.kind = LrcJob::Probe;
    for (uint32_t slot = s.slot; slot < s.slots && slot < s.slot + kLinkLyricsAhead; slot++) {
        uint32_t t = app_.link_track_at(slot);
        if (t >= snap->tracks() || snap->track(t).sub)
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

}
