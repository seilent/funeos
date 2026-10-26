#include "svclink.h"

#include <algorithm>

#include "../core/log.h"
#include "server.h"

namespace fd {

void LinkServer::set_svc(LinkSvc* s)
{
    svc_ = s;
    uint64_t bit = 1ull << proto::feature::svcLogin;
    hello_.features = s ? hello_.features | bit : hello_.features & ~bit;
}

int64_t LinkServer::next_at() const
{
    if (svc_ && relay_gen_ && svc_->login_rev() != relay_rev_)
        return 0;
    return next_at_;
}

void LinkServer::hello(LinkHello& reply, uint64_t)
{
    if (svc_)
        reply.services = svc_->services();
}

bool LinkServer::linked(uint32_t gen) const
{
    return std::any_of(peers_.begin(), peers_.end(), [&](const std::unique_ptr<Peer>& p) { return p->gen == gen; });
}

bool LinkServer::svc_open(const Peer& p) const
{
    return svc_ && feature(proto::feature::svcLogin) && p.hello && !p.refused && p.s->open() &&
           p.s->app_bit(proto::feature::svcLogin);
}

LinkServer::Peer* LinkServer::svc_peer()
{
    for (auto it = peers_.rbegin(); it != peers_.rend(); ++it)
        if (svc_open(**it))
            return it->get();
    return nullptr;
}

bool LinkServer::svc_phone() const
{
    const Peer* p = ask_peer(proto::msg::SVC_PKCE);
    return p && svc_open(*p);
}

void LinkServer::svc_keys(Peer& p, LinkCommand& c, int64_t now)
{
    uint8_t code = p.refused ? (uint8_t)proto::err::refused : !svc_ ? (uint8_t)proto::err::busy : 0;
    std::string id = c.body.str("service");
    std::vector<std::pair<std::string, std::string>> kv;
    for (const LinkField* f : c.body.all("key")) {
        LinkBody k;
        k.fields = f->rec;
        kv.push_back({k.str("name"), k.str("value")});
        for (LinkField& r : k.fields)
            link_wipe(&r.s[0], r.s.size());
        if (!code && (kv.back().first.empty() || kv.back().second.empty()))
            code = proto::err::badValue;
    }
    size_t n = kv.size();
    if (!code && (id.empty() || kv.empty()))
        code = proto::err::badValue;
    auto same = [&](const SvcWait& w) { return w.id == id; };
    if (!code && std::any_of(svc_waits_.begin(), svc_waits_.end(), same))
        code = proto::err::busy;
    int64_t drop_at = now + proto::svcReplyMs - kLinkSvcMarginMs;
    if (!code)
        code = svc_->keys(p.gen, id, std::move(kv), drop_at);
    for (auto& f : kv)
        link_wipe(&f.second[0], f.second.size());
    for (LinkField& f : c.body.fields)
        for (LinkField& r : f.rec)
            link_wipe(&r.s[0], r.s.size());
    log_info("funeos: companion SVC_KEYS seq %u, %zu keys, %s\n", c.seq, n, code ? link_err_text(code) : "queued");
    if (code) {
        p.s->fail(c, code, link_err_text(code), now);
        return;
    }
    SvcWait w;
    w.gen = p.gen;
    w.id = id;
    w.drop_at = drop_at;
    w.c.type = c.type;
    w.c.flags = c.flags;
    w.c.seq = c.seq;
    svc_waits_.push_back(std::move(w));
    c.deferred = true;
}

void LinkServer::svc_poll(int64_t now)
{
    svc_waits(now);
    svc_relay(now);
    std::vector<uint32_t> touched;
    touched.swap(svc_touched_);
    for (uint32_t g : touched)
        if (Peer* p = peer(g))
            tick(*p, now);
    for (const SvcWait& w : svc_waits_)
        if (next_at_ < 0 || w.drop_at < next_at_)
            next_at_ = w.drop_at;
}

void LinkServer::svc_waits(int64_t now)
{
    for (auto it = svc_waits_.begin(); it != svc_waits_.end();) {
        Peer* p = peer(it->gen);
        if (p && p->s->closed())
            p = nullptr;
        int r = p ? svc_->keys_result(it->id) : kLinkWait;
        if (r == kLinkWait && p && now < it->drop_at) {
            ++it;
            continue;
        }
        if (r == kLinkWait) {
            svc_->keys_drop(it->id);
            r = proto::err::refused;
        }
        log_info("funeos: companion SVC_KEYS reply %s\n", r ? link_err_text((uint8_t)r) : "ok");
        if (p) {
            if (r)
                p->s->fail(it->c, (uint8_t)r, link_err_text((uint8_t)r), now);
            else
                p->s->reply(it->c, LinkWriter(), now);
            svc_touched_.push_back(p->gen);
        }
        it = svc_waits_.erase(it);
    }
}

bool LinkServer::svc_end(Peer& p, const std::string& id, const SvcRelay& r, uint8_t result, int64_t now)
{
    LinkWriter w;
    w.str(proto::tag::SVC_LOGIN_END::service, id)
        .u32(proto::tag::SVC_LOGIN_END::seq, r.seq)
        .u8(proto::tag::SVC_LOGIN_END::result, result);
    log_info("funeos: companion SVC_LOGIN_END %s seq %u\n", id.c_str(), r.seq);
    bool sent = p.s->push(proto::msg::SVC_LOGIN_END, w, now);
    if (r.phone && r.asked && ask_gen_ == p.gen && ask_type_ == proto::msg::SVC_PKCE && pkce_id_ == id &&
        pkce_seq_ == r.seq) {
        p.s->drop_ask();
        ask_gen_ = 0;
        pkce_id_.clear();
        pkce_seq_ = 0;
    }
    return sent;
}

void LinkServer::svc_relay(int64_t now)
{
    namespace res = proto::val::SVC_LOGIN_RESULT;
    Peer* p = svc_peer();
    if (p && p->gen == relay_gen_ && svc_->login_rev() == relay_rev_ && !pkce_due())
        return;
    if (!p || p->gen != relay_gen_) {
        relay_.clear();
        relay_gen_ = 0;
    }
    if (!p)
        return;
    relay_gen_ = p->gen;
    relay_rev_ = svc_->login_rev();
    std::vector<LinkSvcLogin> all = svc_->logins();
    bool sent = false;
    for (auto it = relay_.begin(); it != relay_.end();) {
        bool there = std::any_of(all.begin(), all.end(), [&](const LinkSvcLogin& l) { return l.service == it->first; });
        if (there) {
            ++it;
            continue;
        }
        if (it->second.open)
            sent = svc_end(*p, it->first, it->second, res::cancelled, now) || sent;
        it = relay_.erase(it);
    }
    for (const LinkSvcLogin& l : all) {
        SvcRelay& r = relay_[l.service];
        if (r.open && (!l.open || l.seq != r.seq)) {
            sent = svc_end(*p, l.service, r, l.seq == r.seq ? l.result : (uint8_t)res::cancelled, now) || sent;
            r = SvcRelay();
        }
        if (!l.open || (r.open && r.seq == l.seq && (!r.phone || r.asked)))
            continue;
        if (!r.open) {
            r.open = true;
            r.seq = l.seq;
            r.phone = l.phone;
            r.asked = false;
        }
        if (!l.phone) {
            LinkWriter w;
            int64_t left = std::max<int64_t>(0, (l.expires_at - now + 999) / 1000);
            w.str(proto::tag::SVC_LOGIN::service, l.service)
                .str(proto::tag::SVC_LOGIN::uri, l.uri)
                .str(proto::tag::SVC_LOGIN::host, l.host)
                .str(proto::tag::SVC_LOGIN::userCode, l.code)
                .u32(proto::tag::SVC_LOGIN::expiresS, (uint32_t)std::min<int64_t>(left, UINT32_MAX))
                .u32(proto::tag::SVC_LOGIN::seq, l.seq);
            log_info("funeos: companion SVC_LOGIN %s seq %u\n", l.service.c_str(), l.seq);
            sent = p->s->push(proto::msg::SVC_LOGIN, w, now) || sent;
            continue;
        }
        LinkWriter w;
        w.str(proto::tag::SVC_PKCE::service, l.service)
            .str(proto::tag::SVC_PKCE::authorizeUrl, l.authorize)
            .str(proto::tag::SVC_PKCE::host, l.host)
            .str(proto::tag::SVC_PKCE::redirectPrefix, l.redirect_prefix)
            .u32(proto::tag::SVC_PKCE::seq, l.seq);
        if (!ask(proto::msg::SVC_PKCE, w, l.service, now, proto::svcPkceMs))
            continue;
        r.asked = true;
        pkce_id_ = l.service;
        pkce_seq_ = l.seq;
        sent = true;
    }
    if (sent)
        svc_touched_.push_back(p->gen);
}

bool LinkServer::pkce_due() const
{
    for (const auto& r : relay_)
        if (r.second.open && r.second.phone && !r.second.asked)
            return true;
    return false;
}

void LinkServer::svc_answer(const LinkAnswer& a)
{
    std::string id = pkce_id_;
    uint32_t seq = pkce_seq_;
    pkce_id_.clear();
    pkce_seq_ = 0;
    if (id.empty() || !svc_)
        return;
    std::string url = a.kind == LinkAnswer::Reply ? a.body.str("redirect") : std::string();
    bool ok = !url.empty() && svc_->login_redirect(id, seq, url);
    link_wipe(&url[0], url.size());
    if (!ok)
        svc_->login_cancel(id, seq);
    log_info("funeos: companion SVC_PKCE %s seq %u, %s\n", id.c_str(), seq,
             ok ? "redirect" : a.kind == LinkAnswer::Timeout ? "timeout" : "cancelled");
}

}
