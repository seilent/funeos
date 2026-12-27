#include "svclink.h"

#include <algorithm>
#include <functional>

#include "../core/log.h"
#include "../ui/app.h"
#include "server.h"

namespace fd {

namespace {

constexpr size_t kAppShaBytes = 32;

struct SvcSay {
    int code = kLinkWait;
    std::string text;
    uint32_t seq = 0;
};

void app_refuse(LinkSession& s, const LinkCommand& c, uint8_t code, const std::string& text, int64_t now)
{
    log_info("funeos: companion %s seq %u, refused %u %s\n", c.type == proto::msg::APP_BEGIN ? "APP_BEGIN" : "APP_END",
             c.seq, code, text.c_str());
    s.fail(c, code, text, now);
}

SvcSay svc_say(int code, const std::string& text = std::string())
{
    SvcSay a;
    a.code = code;
    a.text = text;
    return a;
}

SvcSay svc_start_end(const LinkSvcFacts& f)
{
    SvcSay a;
    if (f.login == LinkLogin::Starting)
        return a;
    if (f.login == LinkLogin::Pending || f.login == LinkLogin::Done) {
        a.code = 0;
        a.seq = f.seq;
    } else if (f.login == LinkLogin::Failed && f.reason == "signed in") {
        a = svc_say(proto::err::exists, "signed in");
    } else if (f.login == LinkLogin::Failed) {
        a = svc_say(proto::err::refused, f.reason);
    } else {
        a = f.on ? svc_say(proto::err::cancelled, "cancelled") : svc_say(proto::err::off, f.off);
    }
    return a;
}

SvcSay svc_out_end(const LinkSvcFacts& f, uint32_t gen)
{
    if (f.logout_gen == gen && f.logout_end == LinkLogoutEnd::Dropped)
        return svc_say(proto::err::noCard);
    if (f.logout_gen == gen && f.logout_end == LinkLogoutEnd::Failed)
        return svc_say(proto::err::refused, f.logout_why);
    if (!f.logging_out && f.signed_in == 0 && (!f.gated || f.removing || (f.counted && f.downloads == 0)))
        return svc_say(0);
    if (f.logout_gen == gen && !f.logging_out && f.logout_end == LinkLogoutEnd::Cleared)
        return svc_say(proto::err::refused, "stopped");
    return SvcSay();
}

std::string svc_text(const SvcSay& a)
{
    if (!a.text.empty())
        return a.text;
    return a.code == proto::err::noCard ? kCardUnavailable : link_err_text((uint8_t)a.code);
}

}

void LinkServer::set_svc(LinkSvc* s)
{
    svc_ = s;
    uint64_t bit = 1ull << proto::feature::svcLogin | 1ull << proto::feature::svcAccount |
                   1ull << proto::feature::appPkg;
    hello_.features = s ? hello_.features | bit : hello_.features & ~bit;
}

int64_t LinkServer::next_at() const
{
    if (svc_ && relay_gen_ && svc_->login_rev() != relay_rev_)
        return 0;
    return next_at_;
}

void LinkServer::hello(LinkHello& reply, uint64_t app_features)
{
    uint64_t books = 1ull << proto::feature::books;
    reply.features = (reply.features & ~books) | (hello_.features & books);
    reply.playlists_off = !lists_on_;
    if (ticking_ && ticking_->cls == LinkClass::web) {
#if FD_WEB
        web_hello(*ticking_, reply);
#endif
        return;
    }
    reply.book_max = board::kReader && app_.link_books() ? (uint32_t)proto::bookMaxBytes : 0;
    reply.about = app_.link_about(false);
    if constexpr (board::kPlayerPkg) {
        reply.pkg_min_seq = app_.link_pkg_min_seq();
        reply.pkg_go_min = app_.link_pkg_go_min();
        reply.pkg_armed = app_.link_pkg_armed();
        reply.pkg_prompt = app_.link_pkg_prompt();
        reply.pkg_went = app_.link_pkg_went();
        if (!ticking_ || ticking_->s->app_minor() < kLinkBackMinor) {
            namespace why = proto::val::PKG_WHY;
            uint8_t& w = reply.pkg_went.why;
            w = w == why::back ? why::kept : w == why::keep ? why::other : w;
        }
    }
    if (svc_)
        reply.services = svc_->services();
    bind_issue(reply, app_features);
    card_hello(reply, app_features);
    if (ticking_ && feature(proto::feature::settings) && row_pages(*ticking_) != LinkPages::None) {
        refresh(clock_().mono, false, false, false, row_pages(*ticking_));
        reply.settings_rev = rows(*ticking_).settings_rev;
    }
}

void LinkServer::set_scrob(LinkScrob* s)
{
    scrob_ = s;
    uint64_t bit = 1ull << proto::feature::scrobWifi;
    hello_.features = s && FD_NET ? hello_.features | bit : hello_.features & ~bit;
}

void LinkServer::scrob_auth(Peer& p, LinkCommand& c, int64_t now)
{
    uint8_t code = 0;
    if (p.refused || !scrob_bit(p) || bind_check(p, "SCROB_AUTH", p.token_said_scrob).code)
        code = proto::err::refused;
    std::vector<LinkScrobLogin> logins;
    for (const LinkField* f : c.body.all("auth")) {
        LinkBody a;
        a.fields = f->rec;
        LinkScrobLogin l;
        l.service = (uint8_t)a.u("service");
        l.user = a.str("user");
        l.secret = a.str("secret");
        l.key = a.str("apiKey");
        l.api_secret = a.str("apiSecret");
        logins.push_back(std::move(l));
        for (LinkField& r : a.fields)
            link_wipe(&r.s[0], r.s.size());
    }
    bool confirm = !c.body.has("enabled") && !c.body.has("auth");
    size_t n = logins.size();
    if (!code && !c.body.has("rev"))
        code = proto::err::badValue;
    if (!code && !confirm && !c.body.has("enabled"))
        code = proto::err::badValue;
    if (!code && scrob_gen_)
        code = proto::err::busy;
    int r = code ? code
                 : scrob_->auth(p.device, (uint32_t)c.body.u("rev"), confirm, (uint8_t)c.body.u("enabled"), logins);
    for (LinkScrobLogin& l : logins)
        for (std::string* x : {&l.user, &l.secret, &l.key, &l.api_secret})
            link_wipe(&(*x)[0], x->size());
    for (LinkField& f : c.body.fields) {
        link_wipe(&f.s[0], f.s.size());
        for (LinkField& x : f.rec)
            link_wipe(&x.s[0], x.s.size());
    }
    log_info("funeos: companion SCROB_AUTH seq %u, %zu services, %s\n", c.seq, n,
             r == kLinkWait ? "queued" : r ? link_err_text((uint8_t)r) : "ok");
    if (r == kLinkWait) {
        scrob_gen_ = p.gen;
        scrob_c_ = LinkCommand();
        scrob_c_.type = c.type;
        scrob_c_.flags = c.flags;
        scrob_c_.seq = c.seq;
        scrob_drop_at_ = now + proto::svcReplyMs - kLinkSvcMarginMs;
        c.deferred = true;
        return;
    }
    if (r)
        p.s->fail(c, (uint8_t)r, link_err_text((uint8_t)r), now);
    else
        p.s->reply(c, LinkWriter(), now);
}

void LinkServer::scrob_poll(int64_t now)
{
    if (!scrob_gen_ || !scrob_)
        return;
    Peer* p = peer(scrob_gen_);
    if (p && p->s->closed())
        p = nullptr;
    int r = scrob_->auth_result();
    if (r == kLinkWait && p && now < scrob_drop_at_)
        return;
    if (r == kLinkWait || r < 0)
        r = proto::err::busy;
    scrob_gen_ = 0;
    log_info("funeos: companion SCROB_AUTH reply %s\n", r ? link_err_text((uint8_t)r) : "ok");
    if (!p)
        return;
    if (r)
        p->s->fail(scrob_c_, (uint8_t)r, link_err_text((uint8_t)r), now);
    else
        p->s->reply(scrob_c_, LinkWriter(), now);
}

bool LinkServer::linked(uint32_t gen) const
{
    return std::any_of(peers_.begin(), peers_.end(), [&](const std::unique_ptr<Peer>& p) { return p->gen == gen; });
}

bool LinkServer::svc_open(const Peer& p) const
{
    return comp(p) && svc_ && feature(proto::feature::svcLogin) && p.hello && !p.refused && p.s->open() &&
           p.s->app_bit(proto::feature::svcLogin);
}

bool LinkServer::svc_account(const Peer& p) const
{
    return svc_open(p) && feature(proto::feature::svcAccount) && p.s->app_bit(proto::feature::svcAccount);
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
        std::string text = code == proto::err::off ? svc_->facts(id).off : std::string();
        if (text.empty())
            text = code == proto::err::notFound ? "not installed" : link_err_text(code);
        p.s->fail(c, code, text, now);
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

void LinkServer::svc_ask(Peer& p, LinkCommand& c, int64_t now)
{
    bool out = c.type == proto::msg::SVC_LOGOUT;
    std::string id = c.body.str("service");
    auto same = [&](const SvcDefer& d) { return d.id == id && d.out == out; };
    auto keys = [&](const SvcWait& w) { return w.id == id; };
    LinkSvcFacts f = !p.refused && !id.empty() ? svc_->facts(id) : LinkSvcFacts();
    SvcSay a;
    uint32_t gen = 0;
    if (p.refused)
        a = svc_say(proto::err::refused);
    else if (id.empty() || !f.id_ok)
        a = svc_say(proto::err::badValue);
    else if (!p.s->app_bit(proto::feature::svcLogin) || !p.s->app_bit(proto::feature::svcAccount))
        a = svc_say(proto::err::unknown);
    else if (!f.view)
        a = svc_say(proto::err::notFound, "not installed");
    else if (!f.on)
        a = svc_say(proto::err::off, f.off);
    else if (out && c.body.str("account") != f.account)
        a = svc_say(proto::err::staleRev, "stale");
    else if (out && f.signed_in == 0)
        a = svc_say(0);
    else if (!out && f.signed_in == 1)
        a = svc_say(proto::err::exists, "signed in");
    else if (std::any_of(svc_defers_.begin(), svc_defers_.end(), same) ||
             (out ? f.signed_in < 0 || f.logging_out
                  : !f.up || f.busy || f.other_login || (f.signed_in == 0 && f.removing) ||
                        std::any_of(svc_waits_.begin(), svc_waits_.end(), keys)))
        a = svc_say(proto::err::busy);
    else if ((out ? f.gated : f.needs_card) && !f.card)
        a = svc_say(proto::err::noCard);
    else if (out && f.gated && f.counted &&
             (c.body.has("downloads") ? c.body.u("downloads") != f.downloads : f.downloads > 0)) {
        a = svc_say(proto::err::staleRev, "downloads changed");
        p.svc_state_now = true;
    } else if (out && f.gated && !f.counted)
        a = svc_say(proto::err::busy, "downloads not counted");
    else if (out && f.other_run)
        a = svc_say(proto::err::busy);
    else if (f.stopped || f.refused)
        a = svc_say(proto::err::refused, out ? (f.refused ? "broken" : "stopped") : "");
    else if (!out && !f.can_login)
        a = svc_say(proto::err::refused);
    else if (!out && f.login == LinkLogin::Pending) {
        a = svc_say(0);
        a.seq = f.seq;
        if (!f.login_phone) {
            relay_.erase(id);
            relay_due_ = true;
        }
    } else if (out) {
        std::string why;
        uint8_t r = svc_->logout(id, why, gen);
        if (r)
            a = svc_say(r, why);
    } else {
        svc_->login_phone(id, f.login != LinkLogin::Starting, svc_phone() && f.pkce);
    }
    log_info("funeos: companion %s %s, %s\n", out ? "SVC_LOGOUT" : "SVC_LOGIN_START", id.c_str(),
             a.code == kLinkWait ? "deferred" : a.code ? link_err_text((uint8_t)a.code) : "ok");
    if (a.code > 0) {
        p.s->fail(c, (uint8_t)a.code, svc_text(a), now);
        return;
    }
    if (a.code == 0) {
        LinkWriter w;
        if (!out)
            w.u32(proto::tag::SVC_LOGIN_START_reply::seq, a.seq);
        p.s->reply(c, w, now);
        return;
    }
    SvcDefer d;
    d.gen = p.gen;
    d.out_gen = gen;
    d.id = id;
    d.out = out;
    d.drop_at = now + proto::svcReplyMs - kLinkSvcMarginMs;
    d.c.type = c.type;
    d.c.flags = c.flags;
    d.c.seq = c.seq;
    svc_defers_.push_back(std::move(d));
    c.deferred = true;
}

bool LinkServer::app_open(const Peer& p) const
{
    return comp(p) && svc_ && feature(proto::feature::appPkg) && p.hello && !p.refused && p.s->open() &&
           p.s->app_bit(proto::feature::appPkg);
}

bool LinkServer::app_held(const Peer& p) const
{
    if (!svc_ || !app_gen_ || p.gen != app_gen_)
        return false;
    LinkAppStage st = svc_->app_stage();
    return st.open && st.room < kLinkAppHoldRoom;
}

void LinkServer::app_cmd(Peer& p, LinkCommand& c, int64_t now)
{
    namespace m = proto::msg;
    if (c.type == m::APP_DATA) {
        const LinkField* d = c.body.get("data");
        if (!app_open(p) || p.gen != app_gen_ || app_ending_ || app_beginning_)
            return;
        latch(p, kLinkLatchApp, now);
        int code = !d || d->s.empty() || d->s.size() > (size_t)proto::updChunk
                       ? (int)proto::val::ABORT_CODE::badValue
                       : svc_->app_data((uint32_t)std::min<uint64_t>(c.body.u("offset"), UINT32_MAX), d->s);
        if (code < 0)
            return;
        LinkWriter w;
        w.u32(proto::tag::APP_ABORT::offset, svc_->app_stage().have).u8(proto::tag::APP_ABORT::code, (uint8_t)code);
        p.s->push(m::APP_ABORT, w, now);
        svc_->app_close();
        app_gen_ = 0;
        app_beginning_ = false;
        unlatch(p.device, kLinkLatchApp);
        return;
    }
    if (c.type != m::APP_BEGIN && c.type != m::APP_END)
        return;
    auto no = [&](uint8_t code, const std::string& t) {
        if (c.type == m::APP_BEGIN && code != proto::err::unknown)
            unlatch(p.device, kLinkLatchApp);
        app_refuse(*p.s, c, code, t.empty() ? link_err_text(code) : t, now);
    };
    if (!app_open(p))
        return no(proto::err::unknown, "unknown");
    const LinkField* sha = c.body.get("sha");
    if (!sha || sha->s.size() != kAppShaBytes)
        return no(proto::err::badValue, "");
    std::string text;
    if (c.type == m::APP_BEGIN) {
        if (app_gen_ == p.gen && !app_ending_ && !app_beginning_) {
            svc_->app_close();
            app_gen_ = 0;
            app_beginning_ = false;
        }
        if (app_ending_ || app_beginning_ || app_gen_ || app_.link_go_pending())
            return no(proto::err::busy, "");
        uint64_t version = c.body.u("version"), size = c.body.u("size");
        std::string id = c.body.str("id");
        uint32_t offset = 0;
        int code = id.empty() || !version || !size || version > UINT32_MAX || size > UINT32_MAX
                       ? (int)proto::err::badValue
                       : svc_->app_begin(id, (uint32_t)version, (uint32_t)size, sha->s, offset, text);
        if (code > 0)
            return no((uint8_t)code, text);
        app_gen_ = p.gen;
        app_device_ = p.device;
        latch(p, kLinkLatchApp, now);
        if (app_owner_.size() >= kLinkAppResultsMax)
            app_owner_.erase(app_owner_.begin());
        uint32_t stage = svc_->app_stage().stage;
        app_owner_.emplace_back(stage, p.device);
        if (code == kLinkWait) {
            log_info("funeos: companion APP_BEGIN %s version %u size %u seq %u, opening stage %u\n", id.c_str(),
                     (uint32_t)version, (uint32_t)size, c.seq, stage);
            app_begin_ = c;
            app_beginning_ = true;
            app_begin_by_ = now + proto::svcReplyMs - kLinkSvcMarginMs;
            c.deferred = true;
            return;
        }
        log_info("funeos: companion APP_BEGIN %s version %u size %u seq %u, offset %u stage %u\n", id.c_str(),
                 (uint32_t)version, (uint32_t)size, c.seq, offset, stage);
        LinkWriter w;
        w.u32(proto::tag::APP_BEGIN_reply::offset, offset).u32(proto::tag::APP_BEGIN_reply::stage, stage);
        p.s->reply(c, w, now);
        return;
    }
    if (p.gen != app_gen_ || app_ending_)
        return no(proto::err::badValue, "no stage");
    uint8_t code = svc_->app_end(sha->s, text);
    if (code)
        return no(code, text);
    log_info("funeos: companion APP_END seq %u, stage %u checking\n", c.seq, svc_->app_stage().stage);
    app_end_ = c;
    app_ending_ = true;
    app_end_by_ = now + proto::svcReplyMs - kLinkSvcMarginMs;
    c.deferred = true;
}

void LinkServer::app_poll(int64_t now)
{
    Peer* p = app_gen_ ? peer(app_gen_) : nullptr;
    if (p && p->s->closed())
        p = nullptr;
    LinkAppStage st = svc_->app_stage();
    if (app_gen_ && !p) {
        if (st.open || st.opening)
            svc_->app_close();
        app_gen_ = 0;
        app_ending_ = app_beginning_ = false;
    }
    if (p && app_beginning_ && st.opening && now >= app_begin_by_) {
        app_refuse(*p->s, app_begin_, proto::err::busy, "opening", now);
        svc_->app_close();
        app_beginning_ = false;
        app_gen_ = 0;
        unlatch(p->device, kLinkLatchApp);
        svc_touched_.push_back(p->gen);
    }
    if (p && app_beginning_ && !st.opening) {
        app_beginning_ = false;
        if (st.open) {
            log_info("funeos: companion APP_BEGIN seq %u, offset %u stage %u\n", app_begin_.seq, st.have, st.stage);
            LinkWriter w;
            w.u32(proto::tag::APP_BEGIN_reply::offset, st.have).u32(proto::tag::APP_BEGIN_reply::stage, st.stage);
            p->s->reply(app_begin_, w, now);
        } else {
            uint8_t code = st.code ? st.code : proto::err::refused;
            app_refuse(*p->s, app_begin_, code, st.text.empty() ? link_err_text(code) : st.text, now);
            app_gen_ = 0;
            app_beginning_ = false;
            unlatch(p->device, kLinkLatchApp);
        }
        svc_touched_.push_back(p->gen);
    }
    if (p && st.open && st.abort >= 0) {
        LinkWriter w;
        w.u32(proto::tag::APP_ABORT::offset, st.have).u8(proto::tag::APP_ABORT::code, (uint8_t)st.abort);
        p->s->push(proto::msg::APP_ABORT, w, now);
        svc_->app_close();
        app_gen_ = 0;
        app_beginning_ = false;
        unlatch(p->device, kLinkLatchApp);
        svc_touched_.push_back(p->gen);
    } else if (p && app_ending_ && (!st.ending || now >= app_end_by_)) {
        uint8_t code = st.code ? st.code : proto::err::refused;
        if (st.asked) {
            log_info("funeos: companion APP_END seq %u, ok, stage %u asks\n", app_end_.seq, st.stage);
            p->s->reply(app_end_, LinkWriter(), now);
        } else if (st.ending) {
            app_refuse(*p->s, app_end_, proto::err::busy, "checking", now);
        } else {
            app_refuse(*p->s, app_end_, code, st.text.empty() ? link_err_text(code) : st.text, now);
        }
        app_ending_ = false;
        app_gen_ = 0;
        app_beginning_ = false;
        unlatch(p->device, kLinkLatchApp);
        svc_touched_.push_back(p->gen);
    } else if (p && st.open && p->s->reading() == app_held(*p)) {
        svc_touched_.push_back(p->gen);
    }
    for (LinkAppState& a : svc_->app_states()) {
        auto own =
            std::find_if(app_owner_.begin(), app_owner_.end(), [&](const auto& x) { return x.first == a.stage; });
        std::string device = own != app_owner_.end() ? own->second : app_device_;
        app_out_.erase(std::remove_if(app_out_.begin(), app_out_.end(),
                                      [&](const AppOut& x) { return x.device == device && x.state.id == a.id; }),
                       app_out_.end());
        if (app_out_.size() >= kLinkAppResultsMax)
            app_out_.erase(app_out_.begin());
        app_out_.push_back(AppOut{device, std::move(a), 0});
    }
    for (auto it = app_out_.begin(); it != app_out_.end();) {
        if (it->gen) {
            Peer* q = peer(it->gen);
            if (q && !q->s->closed() && q->s->open() && !q->s->queued()) {
                it = app_out_.erase(it);
                continue;
            }
            if (q && !q->s->closed()) {
                ++it;
                continue;
            }
            it->gen = 0;
        }
        for (const std::unique_ptr<Peer>& q : peers_) {
            if (!app_open(*q) || q->device != it->device)
                continue;
            LinkWriter w;
            w.str(proto::tag::APP_STATE::id, it->state.id)
                .u32(proto::tag::APP_STATE::version, it->state.version)
                .u8(proto::tag::APP_STATE::state, it->state.state)
                .str(proto::tag::APP_STATE::text, it->state.text)
                .u32(proto::tag::APP_STATE::stage, it->state.stage);
            if (q->s->push(proto::msg::APP_STATE, w, now)) {
                log_info("funeos: companion APP_STATE %s version %u state %u %s, stage %u, session %u\n",
                         it->state.id.c_str(), it->state.version, it->state.state, it->state.text.c_str(),
                         it->state.stage, q->gen);
                it->gen = q->gen;
                svc_touched_.push_back(q->gen);
                break;
            }
        }
        ++it;
    }
    if (app_ending_ && (next_at_ < 0 || app_end_by_ < next_at_))
        next_at_ = app_end_by_;
    if (app_beginning_ && (next_at_ < 0 || app_begin_by_ < next_at_))
        next_at_ = app_begin_by_;
    if (app_gen_ && st.open && st.room < kLinkAppHoldRoom && (next_at_ < 0 || now + 10 < next_at_))
        next_at_ = now + 10;
}

void LinkServer::svc_poll(int64_t now)
{
    svc_waits(now);
    svc_defers(now);
    svc_relay(now);
    svc_state(now);
    app_poll(now);
    std::vector<uint32_t> touched;
    touched.swap(svc_touched_);
    for (uint32_t g : touched)
        if (Peer* p = peer(g))
            tick(*p, now);
    for (const AppOut& o : app_out_) {
        Peer* q = o.gen ? peer(o.gen) : nullptr;
        if (q && !q->s->closed() && (!q->s->queued() || !q->s->open()) && (next_at_ < 0 || now + 50 < next_at_))
            next_at_ = now + 50;
    }
    for (const SvcWait& w : svc_waits_)
        if (next_at_ < 0 || w.drop_at < next_at_)
            next_at_ = w.drop_at;
    for (const SvcDefer& d : svc_defers_)
        if (next_at_ < 0 || d.drop_at < next_at_)
            next_at_ = d.drop_at;
    if (state_due_ >= 0 && (next_at_ < 0 || state_due_ < next_at_))
        next_at_ = state_due_;
    for (const auto& a : asked_)
        if (a.second.held && !a.second.ended && (next_at_ < 0 || a.second.expires_at < next_at_))
            next_at_ = a.second.expires_at;
}

void LinkServer::svc_defers(int64_t now)
{
    for (auto it = svc_defers_.begin(); it != svc_defers_.end();) {
        Peer* p = peer(it->gen);
        if (!p || p->s->closed()) {
            it = svc_defers_.erase(it);
            continue;
        }
        LinkSvcFacts f = svc_->facts(it->id);
        SvcSay a = it->out ? svc_out_end(f, it->out_gen) : svc_start_end(f);
        if (a.code == kLinkWait && now < it->drop_at) {
            ++it;
            continue;
        }
        if (a.code == kLinkWait) {
            a.code = proto::err::busy;
            a.text = "timeout";
        }
        log_info("funeos: companion %s %s reply %s\n", it->out ? "SVC_LOGOUT" : "SVC_LOGIN_START", it->id.c_str(),
                 a.code ? link_err_text((uint8_t)a.code) : "ok");
        if (a.code) {
            p->s->fail(it->c, (uint8_t)a.code, svc_text(a), now);
        } else {
            LinkWriter w;
            if (!it->out)
                w.u32(proto::tag::SVC_LOGIN_START_reply::seq, a.seq);
            p->s->reply(it->c, w, now);
        }
        svc_touched_.push_back(p->gen);
        it = svc_defers_.erase(it);
    }
}

void LinkServer::svc_state(int64_t now)
{
    namespace si = proto::tag::SvcInfo;
    uint32_t rev = svc_->login_rev();
    bool fresh = std::any_of(peers_.begin(), peers_.end(), [&](const std::unique_ptr<Peer>& p) {
        return svc_account(*p) && (!p->svc_stated || p->svc_state_now);
    });
    if (rev == state_rev_ && !fresh && (state_due_ < 0 || now < state_due_))
        return;
    state_rev_ = rev;
    state_due_ = -1;
    std::vector<LinkSvcInfo> all;
    bool got = false;
    for (auto& p : peers_) {
        if (!svc_account(*p))
            continue;
        if (!got) {
            all = svc_->services();
            got = true;
        }
        LinkWriter w, k;
        for (const LinkSvcInfo& s : all) {
            LinkWriter r;
            r.str(si::id, s.id).str(si::name, s.name);
            for (const std::string& x : s.secrets)
                r.str(si::secret, x);
            r.flag(si::pkce, s.pkce);
            if (s.signed_in >= 0)
                r.flag(si::signedIn, s.signed_in == 1);
            if (s.signed_in == 1 && !s.account.empty())
                r.str(si::account, s.account);
            k.rec(proto::tag::SVC_STATE::service, r);
            if (s.counted)
                r.u32(si::downloads, s.downloads);
            w.rec(proto::tag::SVC_STATE::service, r);
        }
        if (p->svc_stated && !p->svc_state_now && w.data() == p->svc_state)
            continue;
        bool counts = p->svc_stated && !p->svc_state_now && k.data() == p->svc_state_key;
        if (counts && now < p->svc_state_at + proto::stateIntervalMs) {
            int64_t t = p->svc_state_at + proto::stateIntervalMs;
            if (state_due_ < 0 || t < state_due_)
                state_due_ = t;
            continue;
        }
        p->svc_state_now = false;
        if (!p->s->push(proto::msg::SVC_STATE, w, now))
            continue;
        p->svc_stated = true;
        p->svc_state = w.data();
        p->svc_state_key = k.data();
        p->svc_state_at = now;
        svc_touched_.push_back(p->gen);
    }
}

void LinkServer::svc_waits(int64_t now)
{
    for (auto it = svc_waits_.begin(); it != svc_waits_.end();) {
        Peer* p = peer(it->gen);
        if (p && p->s->closed())
            p = nullptr;
        std::string text;
        int r = p ? svc_->keys_result(it->id, text) : kLinkWait;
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
                p->s->fail(it->c, (uint8_t)r, text.empty() ? link_err_text((uint8_t)r) : text, now);
            else
                p->s->reply(it->c, LinkWriter(), now);
            svc_touched_.push_back(p->gen);
        }
        it = svc_waits_.erase(it);
    }
}

bool LinkServer::svc_end(Peer& p, const std::string& id, const SvcRelay& r, uint8_t result, const std::string& reason,
                         int64_t now)
{
    namespace res = proto::val::SVC_LOGIN_RESULT;
    if (result == res::failed && p.s->app_minor() < kLinkFailedMinor)
        result = res::cancelled;
    LinkWriter w;
    w.str(proto::tag::SVC_LOGIN_END::service, id)
        .u32(proto::tag::SVC_LOGIN_END::seq, r.seq)
        .u8(proto::tag::SVC_LOGIN_END::result, result);
    if (result == res::failed)
        w.str(proto::tag::SVC_LOGIN_END::reason, reason);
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
    bool due = std::any_of(asked_.begin(), asked_.end(), [&](const std::pair<const std::string, SvcAsked>& a) {
        return a.second.held && !a.second.ended && now >= a.second.expires_at;
    });
    if (p && p->gen == relay_gen_ && svc_->login_rev() == relay_rev_ && !pkce_due() && !relay_due_ && !due)
        return;
    relay_due_ = false;
    if (!p || p->gen != relay_gen_) {
        relay_.clear();
        relay_gen_ = 0;
    }
    if (!p)
        return;
    relay_gen_ = p->gen;
    relay_rev_ = svc_->login_rev();
    std::vector<LinkSvcLogin> all = svc_->logins();
    for (auto it = asked_.begin(); it != asked_.end();) {
        auto l = std::find_if(all.begin(), all.end(), [&](const LinkSvcLogin& x) {
            return x.service == it->first && x.seq == it->second.seq && x.open;
        });
        it = l == all.end() ? asked_.erase(it) : std::next(it);
    }
    bool sent = false;
    for (auto it = relay_.begin(); it != relay_.end();) {
        bool there = std::any_of(all.begin(), all.end(), [&](const LinkSvcLogin& l) { return l.service == it->first; });
        if (there) {
            ++it;
            continue;
        }
        if (it->second.open)
            sent = svc_end(*p, it->first, it->second, res::cancelled, std::string(), now) || sent;
        it = relay_.erase(it);
    }
    for (const LinkSvcLogin& l : all) {
        SvcRelay& r = relay_[l.service];
        if (r.open && (!l.open || l.seq != r.seq)) {
            sent = svc_end(*p, l.service, r, l.seq == r.seq ? l.result : (uint8_t)res::cancelled, l.reason, now) ||
                   sent;
            r = SvcRelay();
        }
        auto held = asked_.find(l.service);
        if (l.open && l.phone && held != asked_.end() && held->second.seq == l.seq && held->second.held &&
            !held->second.ended && now >= l.expires_at) {
            held->second.ended = true;
            log_info("funeos: companion SVC_PKCE %s seq %u, asked device gone, cancelled\n", l.service.c_str(), l.seq);
            svc_->login_cancel(l.service, l.seq);
            continue;
        }
        if (!l.open || (r.open && r.seq == l.seq && (!r.phone || r.asked)))
            continue;
        if (!r.open) {
            r.open = true;
            r.seq = l.seq;
            r.phone = l.phone;
            r.asked = false;
        }
        auto was = asked_.find(l.service);
        bool other = was != asked_.end() && was->second.seq == l.seq && was->second.device != p->device;
        if (l.phone && (l.redirected || other)) {
            r.asked = true;
            if (other) {
                was->second.held = true;
                was->second.expires_at = l.expires_at;
            }
            continue;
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
        SvcAsked& k = asked_[l.service];
        if (k.seq != l.seq)
            k = SvcAsked();
        k.seq = l.seq;
        k.device = p->device;
        k.held = false;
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
    if (a.kind == LinkAnswer::Closed) {
        log_info("funeos: companion SVC_PKCE %s seq %u, closed, the login waits for the next session\n", id.c_str(),
                 seq);
        return;
    }
    std::string url = a.kind == LinkAnswer::Reply ? a.body.str("redirect") : std::string();
    uint64_t h = std::hash<std::string>()(url);
    auto k = asked_.find(id);
    std::vector<LinkSvcLogin> all = svc_->logins();
    bool again = std::any_of(all.begin(), all.end(), [&](const LinkSvcLogin& l) {
        return l.service == id && l.seq == seq && l.redirected;
    });
    if (again && !url.empty()) {
        bool same = k != asked_.end() && k->second.seq == seq && k->second.url == h;
        link_wipe(&url[0], url.size());
        log_info("funeos: companion SVC_PKCE %s seq %u, %s\n", id.c_str(), seq,
                 same ? "the same redirect again" : "another redirect refused, the first one stays");
        return;
    }
    bool ok = !url.empty() && svc_->login_redirect(id, seq, url);
    link_wipe(&url[0], url.size());
    if (ok && k != asked_.end() && k->second.seq == seq)
        k->second.url = h;
    if (!ok)
        svc_->login_cancel(id, seq);
    log_info("funeos: companion SVC_PKCE %s seq %u, %s\n", id.c_str(), seq,
             ok ? "redirect" : a.kind == LinkAnswer::Timeout ? "timeout" : "cancelled");
}

}
