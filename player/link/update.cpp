#include <algorithm>

#include "../board/board.h"
#include "../core/log.h"
#include "../lib/art.h"
#include "../ui/app.h"
#include "server.h"

namespace fd {

namespace {

bool hex32(const std::string& s)
{
    return s.size() == 32 && std::all_of(s.begin(), s.end(), [](char c) {
               return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
           });
}

uint8_t err_of(UpdCode c, bool named)
{
    switch (c) {
    case UpdCode::Ok:
        return 0;
    case UpdCode::BadValue:
    case UpdCode::Other:
    case UpdCode::Kept:
        return proto::err::badValue;
    case UpdCode::Offset:
        return named ? proto::err::badValue : proto::err::busy;
    case UpdCode::NoSpace:
        return proto::err::noSpace;
    case UpdCode::ReadOnly:
        return proto::err::readOnly;
    case UpdCode::WriteError:
        return named ? proto::err::readOnly : proto::err::busy;
    case UpdCode::Busy:
        return proto::err::busy;
    case UpdCode::Md5:
        return proto::err::crc;
    case UpdCode::Signature:
    case UpdCode::Older:
        return proto::err::badSignature;
    }
    return proto::err::unknown;
}

uint8_t abort_of(UpdCode c)
{
    namespace a = proto::val::ABORT_CODE;
    switch (c) {
    case UpdCode::Offset:
        return a::offsetMismatch;
    case UpdCode::BadValue:
        return a::badValue;
    case UpdCode::NoSpace:
        return a::noSpace;
    case UpdCode::Busy:
        return a::busy;
    default:
        return a::writeError;
    }
}

std::string sig_reason(const std::string& bytes, const std::string& board, uint64_t size)
{
    if (bytes.empty())
        return "unsigned";
    sig::FwStatement st;
    if (!sig::parse_fw((const uint8_t*)bytes.data(), bytes.size(), st))
        return "signature";
    sig::FwCheck c = sig::check_fw(st, board.c_str(), size);
    return c == sig::FwCheck::Ok ? "" : sig::fw_reason(c);
}

std::string text_of(UpdCode c, uint8_t code)
{
    if (c == UpdCode::Other)
        return std::string("remove ") + board::kUpdateOther;
    if (c == UpdCode::Kept)
        return "card firmware kept on this player";
    if (c == UpdCode::Md5)
        return "md5";
    if (c == UpdCode::Signature)
        return "signature";
    if (c == UpdCode::Older)
        return "older";
    if (c == UpdCode::WriteError && code == proto::err::readOnly)
        return kLinkWriteError;
    return link_err_text(code);
}

}

void LinkServer::update(Peer& p, LinkCommand& c, int64_t now)
{
    namespace m = proto::msg;
    if (c.type == m::UPD_ABORT)
        return;
    UpdJob j;
    j.id = ++req_;
    if (c.type == m::UPD_DATA) {
        const LinkField* d = c.body.get("data");
        if (p.refused || !art_ || !p.upd || !d || d->s.size() > (size_t)proto::updChunk)
            return;
        if (card_cause()) {
            card_state(p, now);
            LinkWriter w;
            w.u32(proto::tag::UPD_ABORT::offset, (uint32_t)std::min<uint64_t>(c.body.u("offset"), UINT32_MAX))
                .u8(proto::tag::UPD_ABORT::code, card_abort(p));
            log_info("funeos: companion update aborted, %s\n", kCardUnavailable);
            p.s->push(proto::msg::UPD_ABORT, w, now);
            p.upd = false;
            return;
        }
        j.kind = UpdJob::Data;
        j.offset = (uint32_t)std::min<uint64_t>(c.body.u("offset"), UINT32_MAX);
        j.bytes.assign(d->s.begin(), d->s.end());
        art_->update(std::move(j));
        return;
    }
    uint8_t code = 0;
    std::string why;
    if (p.refused)
        code = proto::err::refused;
    else if (!art_)
        code = proto::err::busy;
    else if (card_cause()) {
        p.upd = false;
        fail_card(p, c, now);
        return;
    }
    if (c.type == m::UPD_BEGIN && !code && in_flight(p, m::UPD_BEGIN)) {
        log_info("funeos: companion UPD_BEGIN seq %u, busy, one in flight\n", c.seq);
        p.s->fail(c, proto::err::busy, link_err_text(proto::err::busy), now);
        return;
    }
    if (c.type == m::UPD_BEGIN && !code) {
        const LinkField* sf = c.body.get("sig");
        if (sf)
            j.sig.assign(sf->s.begin(), sf->s.end());
        if (art_->update_held())
            code = proto::err::busy;
        else if (c.body.str("board") != hello_.board || !c.body.has("size") || c.body.u("size") == 0 ||
                 c.body.u("size") > UINT32_MAX || !hex32(c.body.str("md5")))
            code = proto::err::badValue;
        else if (!(why = sig_reason(j.sig, hello_.board, c.body.u("size"))).empty())
            code = proto::err::badSignature;
        else if (!app_.link_battery_ok())
            code = proto::err::refused;
        j.kind = UpdJob::Begin;
        j.size = (uint32_t)c.body.u("size");
        j.md5 = c.body.str("md5");
    } else if (c.type == m::UPD_END && !code) {
        if (art_->update_held())
            code = proto::err::busy;
        else if (!p.upd || !hex32(c.body.str("md5")))
            code = proto::err::badValue;
        j.kind = UpdJob::End;
        j.md5 = c.body.str("md5");
    }
    if (code && why.empty())
        why = text_of(UpdCode::Ok, code);
    log_info("funeos: companion %s seq %u, %s\n", c.type == m::UPD_BEGIN ? "UPD_BEGIN" : "UPD_END", c.seq,
             code ? why.c_str() : "queued");
    if (code) {
        if (c.type == m::UPD_BEGIN)
            p.upd = false;
        p.s->fail(c, code, why, now);
        return;
    }
    p.upd = c.type == m::UPD_BEGIN;
    Pending q;
    q.id = j.id;
    q.gen = p.gen;
    q.c.type = c.type;
    q.c.flags = c.flags;
    q.c.seq = c.seq;
    pending_.push_back(std::move(q));
    c.deferred = true;
    art_->update(std::move(j));
}

void LinkServer::update_done(UpdDone& d, int64_t now)
{
    if (d.kind == UpdJob::Data) {
        for (auto& p : peers_)
            if (p->upd && !p->s->closed()) {
                bool card = d.code == UpdCode::Busy && card_cause();
                if (card)
                    card_state(*p, now);
                LinkWriter w;
                w.u32(proto::tag::UPD_ABORT::offset, d.offset)
                    .u8(proto::tag::UPD_ABORT::code, card ? card_abort(*p) : abort_of(d.code));
                log_info("funeos: companion update aborted at %u, code %d\n", d.offset, (int)d.code);
                p->s->push(proto::msg::UPD_ABORT, w, now);
                p->upd = false;
                tick(*p, now);
            }
        return;
    }
    if (d.kind == UpdJob::End && d.code == UpdCode::Ok)
        app_.link_update_ready(now);
    auto it = std::find_if(pending_.begin(), pending_.end(), [&](const Pending& q) { return q.id == d.id; });
    if (it == pending_.end())
        return;
    Pending q = std::move(*it);
    pending_.erase(it);
    Peer* p = peer(q.gen);
    if (!p)
        return;
    if (d.code != UpdCode::Ok || d.kind == UpdJob::End)
        p->upd = false;
    log_info("funeos: companion %s reply %d, offset %u\n", d.kind == UpdJob::Begin ? "UPD_BEGIN" : "UPD_END",
             (int)d.code, d.offset);
    if (d.code == UpdCode::Busy && card_cause()) {
        fail_card(*p, q.c, now);
    } else if (d.code != UpdCode::Ok) {
        uint8_t code = err_of(d.code, p->s->app_minor() >= kLinkErrMinor);
        p->s->fail(q.c, code, text_of(d.code, code), now);
    } else {
        LinkWriter w;
        if (d.kind == UpdJob::Begin)
            w.u32(proto::tag::UPD_BEGIN_reply::offset, d.offset);
        p->s->reply(q.c, w, now);
    }
    tick(*p, now);
}

}
