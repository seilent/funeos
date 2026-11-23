#include <algorithm>
#include <cstdio>
#include <cstring>
#include <iterator>

#include "../board/board.h"
#include "../core/log.h"
#include "../ui/app.h"
#include "../ui/webmodel.h"
#include "../web/cardfs.h"
#include "server.h"

namespace fd {

namespace {

const uint8_t kBase25519[32] = {9};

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
    case m::DEV_NAME:
        return card_command(p, c, now);
    default:
        return false;
    }
}

void LinkServer::web_page()
{
    if (cards_)
        cards_->page_open();
}

uint8_t LinkServer::card_gate(const char*& text) const
{
    text = nullptr;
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

bool LinkServer::card_command(Peer& p, LinkCommand& c, int64_t now)
{
    namespace m = proto::msg;
    if (c.type == m::DEV_NAME) {
        if (c.body.has("name")) {
            std::string name = web_clean(c.body.str("name"));
            if (name.empty()) {
                p.s->fail(c, proto::err::badValue, "bad value", now);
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
    const char* text = nullptr;
    if (uint8_t e = card_gate(text)) {
        p.s->fail(c, e, text, now);
        return true;
    }
    std::shared_ptr<WebCardJob> job;
    if (c.type == m::CARD_LIST)
        job = cards_->list(c.body.str("dir"), (uint32_t)c.body.u("offset"), c.body.has("rev"),
                           (uint32_t)c.body.u("rev"), p.gen, app_.link_library());
    else
        job = cards_->storage(app_.link_library());
    CardWait w;
    w.gen = p.gen;
    w.c = c;
    w.c.body = LinkBody();
    w.job = std::move(job);
    card_waits_.push_back(std::move(w));
    c.deferred = true;
    return true;
}

void LinkServer::card_poll(int64_t now)
{
    for (auto it = card_waits_.begin(); it != card_waits_.end();) {
        if (!it->job->ready()) {
            ++it;
            continue;
        }
        Peer* p = peer(it->gen);
        if (p && p->s->open()) {
            std::lock_guard<std::mutex> l(it->job->mu);
            if (it->job->code)
                p->s->fail(it->c, it->job->code, it->job->text.c_str(), now);
            else
                p->s->reply(it->c, it->job->body, now);
        }
        it = card_waits_.erase(it);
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

bool LinkServer::web_pairing(const Peer& p) const
{
    for (const auto& o : peers_)
        if (o.get() != &p && o->web && !o->s->closed() && o->web->pairing())
            return true;
    return false;
}

void LinkServer::web_pair_begin(Peer& p, LinkCommand& c, int64_t now)
{
    WebPeer& w = *p.web;
    int64_t t = clock_().boot;
    if (w.step == WebPeer::idle && web_pairing(p)) {
        p.s->fail(c, proto::err::busy, "pairing", now);
        return;
    }
    if (w.step != WebPeer::idle || !web_armed(now) || web_->pair_cool.until(w.ip, t) ||
        web_->pair_cool.full(w.ip, t)) {
        p.s->fail(c, proto::err::refused, "refused", now);
        return;
    }
    if (!take(c, "commit", w.commit)) {
        p.s->fail(c, proto::err::badValue, "bad value", now);
        return;
    }
    web_arm_ = 0;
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
                (long long)(until - t) / 1000);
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
                live ? "not confirmed" : "closed before the press", (long long)(until - t) / 1000);
        if (!live)
            return;
        p->web->step = WebPeer::done;
        p->s->fail(p->web->c, proto::err::refused, "refused", now);
        return;
    }
    WebPeer& w = *p->web;
    w.token = web_->new_id();
    if (!w.token)
        return p->s->close("random");
    w.step = WebPeer::paired;
    auto seal = std::make_unique<WebSeal>(w.op->key, false);
    w.seal = seal.get();
    p->s->web_seal(std::move(seal));
    p->s->web_left(proto::webAccountMs, now);
    LinkWriter r;
    r.u32(proto::tag::WEB_PAIR_END_reply::tokenId, w.token);
    p->s->reply(w.c, r, now);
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
        p.s->fail(c, proto::err::badValue, "bad value", now);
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
        p.s->fail(c, proto::err::badValue, "bad value", now);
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
        p.s->fail(c, proto::err::badValue, "bad value", now);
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
        p.s->fail(c, proto::err::badValue, "bad value", now);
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
        log_info("funeos: web session %u refused, %d at the cap, none idle\n", p.gen, board::kWebPeers);
        return false;
    }
    log_info("funeos: web session %u closed for session %u, %d at the cap\n", idle->gen, p.gen, board::kWebPeers);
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
        p.web->used = now;
        return;
    case m::WEB_PLAYED:
        if (c.body.u("playing"))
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
    log_info("funeos: web session %u closed for a new open from %s, %zu pending\n", old->gen, ip.c_str(), pending);
    old->s->close("pending");
    return true;
}

void LinkServer::web_end(int64_t now)
{
    web_ask_ = WebAsk();
    web_arm_ = 0;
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
                (long long)(until - t) / 1000);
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
        if (w.reset)
            web_bye([&](const Peer& x) { return &x != &p; }, proto::val::BYE_REASON::refused, now);
        web_evicted(w, now);
        if (!web_bound(p, w.token, now))
            return web_full(p, w.c, now);
        r.u32(proto::tag::WEB_ACCOUNT_reply::tokenId, w.token);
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

void LinkServer::web_poll(int64_t now)
{
    if (!web_)
        return;
    card_poll(now);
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
            log_info("funeos: web session %u idle %lld min, closed\n", p->gen, (long long)(kWebIdleMs / 60000));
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
    if (!web_)
        return;
    int64_t t = web_ask_.gen ? web_ask_.until : -1;
    if (web_->committing() || web_->saving() || web_->faking() || !card_waits_.empty())
        t = t < 0 ? now + 50 : std::min(t, now + 50);
    for (const auto& p : peers_) {
        if (!p->web || p->s->closed())
            continue;
        if (!p->s->ending() && !p->s->web_pending())
            t = t < 0 ? p->web->used + kWebIdleMs : std::min(t, p->web->used + kWebIdleMs);
        if (p->web->confirm && p->s->web_waiting())
            t = now;
        else if (p->web->op && p->web->waits() && !p->web->op->ready())
            t = t < 0 ? now + 50 : std::min(t, now + 50);
    }
    if (t >= 0 && (next_at_ < 0 || t < next_at_))
        next_at_ = t;
}

}
