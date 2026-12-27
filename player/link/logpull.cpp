#include <algorithm>

#include "../core/log.h"
#include "../core/logevent.h"
#include "../sys/logstream.h"
#include "../ui/app.h"
#include "server.h"

namespace fd {

namespace {

constexpr int64_t kLogsGapMs = 30000;
constexpr size_t kLogsPiece = 16000;

}

bool LinkServer::logs_offered() const { return log_stream_ && LogStream::offered(); }

bool LinkServer::logs_may(const Peer& p) const
{
    return !p.refused && (p.cls != LinkClass::bt || app_.link_bind_bonded(p.device));
}

std::string LinkServer::logs_label(const Peer& p) const
{
    std::string label;
#if FD_WEB
    if (p.cls == LinkClass::web)
        label = web_label(p);
#endif
    if (p.cls == LinkClass::web)
        return label.empty() ? "in browser" : label;
    label = app_.link_phone_name(p.device);
    return label.empty() ? "on phone" : label;
}

void LinkServer::logs_get(Peer& p, LinkCommand& c, int64_t now)
{
    auto fail = [&](uint8_t code, const char* text) { p.s->fail(c, code, text, now); };
    if (!logs_may(p)) {
        log_info("funeos: logs to session %u refused, not the bound phone\n", p.gen);
        if (logs_.gen == p.gen)
            logs_end("not the bound phone", now);
        return fail(proto::err::refused, "not allowed");
    }
    if (!log_stream_ || !LogStream::offered())
        return fail(proto::err::off, link_err_text(proto::err::off));
    if (!c.body.has("id") || !c.body.has("at"))
        return fail(proto::err::badValue, "refused");
    uint32_t id = (uint32_t)c.body.u("id"), at = (uint32_t)c.body.u("at");
    if (!id) {
        if (at)
            return fail(proto::err::badValue, "refused");
        if (logs_.waits || now < logs_next_ || app_.link_logs_copying() || !log_stream_->start())
            return fail(proto::err::busy, "logs");
        logs_ = LogsPull();
        if (!++logs_ids_)
            ++logs_ids_;
        logs_.gen = p.gen;
        logs_.web = p.cls == LinkClass::web;
        logs_.id = logs_ids_;
        logs_next_ = now + kLogsGapMs;
    } else if (id == logs_over_id_ && p.gen == logs_over_gen_) {
        return fail(proto::err::cancelled, "stopped");
    } else if (logs_.gen != p.gen || logs_.id != id || logs_.at != at || logs_.waits) {
        return fail(proto::err::badValue, "refused");
    }
    if (logs_serve(p, c, now))
        return;
    logs_.c = LinkCommand();
    logs_.c.type = c.type;
    logs_.c.flags = c.flags;
    logs_.c.seq = c.seq;
    logs_.drop_at = now + proto::svcReplyMs - kLinkSvcMarginMs;
    logs_.waits = true;
    c.deferred = true;
}

bool LinkServer::logs_serve(Peer& p, const LinkCommand& c, int64_t now)
{
    namespace t = proto::tag::LOGS_GET_reply;
    std::string piece;
    LogStream::Pull r = log_stream_->pull(kLogsPiece, piece);
    if (r == LogStream::Pull::Wait)
        return false;
    if (r == LogStream::Pull::Failed) {
        bool busy = log_stream_->busy() || app_.link_logs_copying();
        p.s->fail(c, busy ? proto::err::busy : proto::err::cancelled, busy ? "logs" : "stopped", now);
        logs_ = LogsPull();
        return true;
    }
    bool last = r == LogStream::Pull::Last;
    LinkWriter w;
    w.u32(t::id, logs_.id).u32(t::at, logs_.at).bytes(t::data, piece.data(), piece.size()).flag(t::last, last);
    p.s->reply(c, w, now);
    if (!logs_.at) {
        log_event("funeos: logs to session %u\n", p.gen);
        app_.link_logs(logs_label(p), now);
    }
    logs_.at += (uint32_t)piece.size();
    logs_.waits = false;
    if (last) {
        log_event("funeos: logs to session %u done, %u bytes\n", p.gen, logs_.at);
        logs_ = LogsPull();
    }
    return true;
}

void LinkServer::logs_tick(int64_t now)
{
    if (!logs_.gen)
        return;
    Peer* p = peer(logs_.gen);
    if (!p || p->s->closed() || p->s->ending())
        return logs_end("its session closed", now);
    if (!logs_may(*p))
        return logs_end("not the bound phone", now);
    if (!logs_.waits) {
        if (!log_stream_->live())
            logs_end(app_.link_logs_copying() ? "the logs are copied on the player" : "no request came", now);
        return;
    }
    if (now >= logs_.drop_at)
        return logs_end("no piece in time", now);
    LinkCommand c = logs_.c;
    logs_serve(*p, c, now);
}

void LinkServer::logs_end(const char* why, int64_t now)
{
    if (!logs_.gen)
        return;
    LogsPull d = std::move(logs_);
    logs_ = LogsPull();
    logs_over_gen_ = d.gen;
    logs_over_id_ = d.id;
    log_stream_->cancel();
    log_event("funeos: logs to session %u ended at %u bytes, %s\n", d.gen, d.at, why);
    Peer* p = d.waits ? peer(d.gen) : nullptr;
    if (p && p->s->open() && !p->s->ending())
        p->s->fail(d.c, proto::err::cancelled, "stopped", now);
}

void LinkServer::logs_wake(int64_t now)
{
    if (!logs_.gen)
        return;
    int64_t t = now + (logs_.waits ? 50 : 1000);
    next_at_ = next_at_ < 0 ? t : std::min(next_at_, t);
}

}
