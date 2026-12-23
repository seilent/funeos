#include "scrobsign.h"

#include <algorithm>
#include <cstdio>
#include <map>
#include <sys/eventfd.h>
#include <unistd.h>

#include "../core/log.h"
#include "../core/logevent.h"
#include "../link/proto.h"
#include "../net/api.h"
#include "../net/scrobkey.h"
#include "../svc/store.h"
#include "../ui/app.h"
#include "scrobsend.h"

namespace fd {

ScrobSignFacts scrob_sign_facts(const App& app, const NetService* net)
{
    ScrobSignFacts f;
    f.up = net && net->link_up() && !net->netoff();
    f.radio_ok = app.radio_possible();
    f.storage = app.storage_shown();
    f.screen_on = app.screen_on();
    f.sleep = app.sleep_facts().running;
    return f;
}

ScrobView scrob_ui_view(const ScrobSend& send, const ScrobSignIn& sign, bool online)
{
    static_assert(kScrobRowSvcs == kScrobSvcs && kScrobRowLastFm == kScrobLastFm &&
                  kScrobRowListenBrainz == kScrobListenBrainz);
    ScrobView v;
    v.pair = sign.pair();
    v.online = online;
    bool phone = !send.device_in_use();
    const ScrobAuthSet& d = send.device_set();
    const ScrobAuthSet& p = send.phone_set();
    uint8_t held = (uint8_t)(send.device_refused() | send.device_parked());
    auto dev = [&d](int s) { return d.login[s].has && (d.enabled >> s & 1); };
    for (int s = 0; s < kScrobSvcs; s++) {
        ScrobRowView& r = v.svc[s];
        bool mine = dev(s), lfm = s == kScrobLastFm;
        if (mine)
            r.user = d.login[s].user;
        if (lfm && sign.active()) {
            r.row = ScrobRow::SigningIn;
        } else if (phone && p.login[s].has && (p.enabled >> s & 1)) {
            r.row = ScrobRow::PhoneUser;
            r.user = p.login[s].user;
        } else if (mine && phone) {
            r.row = ScrobRow::PhoneInUse;
        } else if (mine && (send.device_refused() >> s & 1)) {
            r.row = ScrobRow::Again;
        } else if (mine && (send.device_parked() >> s & 1)) {
            r.row = ScrobRow::Paused;
        } else if (mine && dev(1 - s) && (held >> (1 - s) & 1)) {
            r.row = ScrobRow::Waiting;
        } else if (mine) {
            r.row = ScrobRow::User;
        } else if (lfm ? v.pair : kWebUi) {
            r.row = ScrobRow::SignedOut;
        }
    }
    SvcLogin& l = v.login;
    l.seq = sign.seq();
    switch (sign.state()) {
    case ScrobSignState::None:
        l.status = sign.why() == ScrobSignWhy::Cancelled ? SvcLoginStatus::Cancelled : SvcLoginStatus::None;
        break;
    case ScrobSignState::Starting:
        l.status = SvcLoginStatus::Starting;
        break;
    case ScrobSignState::Pending:
        l.status = SvcLoginStatus::Pending;
        l.uri = sign.url();
        l.expires_at = sign.expires_at();
        break;
    case ScrobSignState::Done:
        l.status = SvcLoginStatus::Done;
        break;
    case ScrobSignState::Failed:
        l.status = SvcLoginStatus::Failed;
        if (sign.why() == ScrobSignWhy::NoNetwork || sign.why() == ScrobSignWhy::Stopped)
            l.reason = "no network";
        break;
    }
    return v;
}

ScrobSignIn::Inbox::~Inbox()
{
    if (fd >= 0)
        ::close(fd);
}

ScrobSignIn::ScrobSignIn(const ScrobSignOptions& o) : o_(o), box_(std::make_shared<Inbox>())
{
    box_->fd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    std::string k, s;
    has_pair_ = scrob_lfm_pair(k, s);
    svc_wipe(k);
    svc_wipe(s);
}

ScrobSignIn::~ScrobSignIn()
{
    drop_req();
    if (lb_req_.id && !lb_req_.cancelled && o_.net)
        o_.net->cancel(lb_req_.id);
    set_hold(false);
    svc_wipe(token_);
    svc_wipe(key_);
    svc_wipe(lb_token_);
    svc_wipe(lb_user_);
}

void ScrobSignIn::drain()
{
    uint64_t v;
    if (box_ && box_->fd >= 0) {
        ssize_t r = read(box_->fd, &v, sizeof v);
        (void)r;
    }
}

bool ScrobSignIn::start(bool web)
{
    if (!has_pair_ || !o_.net || !o_.send)
        return false;
    kick_ = true;
    if (active()) {
        if (web && !web_) {
            web_ = true;
            changed();
        }
        return true;
    }
    drop_req();
    svc_wipe(token_);
    state_ = ScrobSignState::Starting;
    why_ = ScrobSignWhy::None;
    code_ = tries_ = unknown_ = 0;
    gen_++;
    tok_gen_++;
    web_ = web;
    renewed_ = paused_ = false;
    next_at_ = 0;
    got_at_ = -1;
    expires_at_ = 0;
    down_at_ = -1;
    back_ms_ = 0;
    changed();
    log_event("funeos: scrobble lastfm sign in started%s\n", web ? ", web" : "");
    return true;
}

void ScrobSignIn::cancel()
{
    if (!active())
        return;
    kick_ = true;
    end(ScrobSignState::None, ScrobSignWhy::Cancelled, 0, "cancelled");
}

std::string ScrobSignIn::url() const
{
    if (state_ != ScrobSignState::Pending || token_.empty() || key_.empty())
        return {};
    return std::string(kScrobLastFmAuthUrl) + "?api_key=" + api_enc(key_) + "&token=" + api_enc(token_);
}

bool ScrobSignIn::link(std::string& key, std::string& token) const
{
    if (state_ != ScrobSignState::Pending || token_.empty() || key_.empty())
        return false;
    key = key_;
    token = token_;
    return true;
}

ScrobLbStart ScrobSignIn::lb_check(std::string& token)
{
    bool ok = !token.empty() && token.size() <= kLinkScrobTokenMax &&
              std::all_of(token.begin(), token.end(), [](char c) { return c > 0x20 && c < 0x7f; });
    if (!ok || !o_.net || !o_.send || lb_state_ == ScrobLbState::Checking) {
        svc_wipe(token);
        return ok ? ScrobLbStart::Busy : ScrobLbStart::Bad;
    }
    svc_wipe(lb_token_);
    svc_wipe(lb_user_);
    lb_token_ = std::move(token);
    svc_wipe(token);
    lb_req_ = Req();
    lb_state_ = ScrobLbState::Checking;
    kick_ = true;
    log_event("funeos: scrobble listenbrainz token check started\n");
    return ScrobLbStart::Started;
}

bool ScrobSignIn::lb_take(ScrobLbState& st, std::string& user)
{
    if (lb_state_ == ScrobLbState::None || lb_state_ == ScrobLbState::Checking)
        return false;
    st = lb_state_;
    user = lb_user_;
    svc_wipe(lb_user_);
    lb_state_ = ScrobLbState::None;
    return true;
}

void ScrobSignIn::lb_end(ScrobLbState st)
{
    if (lb_req_.id && !lb_req_.cancelled && o_.net)
        o_.net->cancel(lb_req_.id);
    lb_req_ = Req();
    svc_wipe(lb_token_);
    lb_state_ = st;
    if (st == ScrobLbState::Ok)
        log_event("funeos: scrobble listenbrainz token checked, signed in\n");
    else if (st == ScrobLbState::Invalid)
        log_event("funeos: scrobble listenbrainz token not valid\n");
    else
        fprintf(stderr, "funeos: scrobble listenbrainz token check failed%s\n",
                st == ScrobLbState::NoNetwork ? ", no network"
                : st == ScrobLbState::Store   ? ", the login not stored"
                                              : "");
}

void ScrobSignIn::got_lb(const NetDone& d, ScrobAuthSink& s)
{
    lb_req_ = Req();
    ScrobLbAns a = scrob_lb_check_result(d, s);
    if (a == ScrobLbAns::Unknown)
        fprintf(stderr, "funeos: scrobble listenbrainz token check answer unknown, %s, http %d\n",
                net_result_name(d.result), d.resp.status);
    if (a != ScrobLbAns::Ok) {
        lb_end(a == ScrobLbAns::Invalid ? ScrobLbState::Invalid : ScrobLbState::Failed);
        return;
    }
    ScrobLogin l;
    l.has = true;
    l.user = s.user_name;
    l.secret = lb_token_;
    svc_wipe(lb_user_);
    lb_user_ = s.user_name;
    if (!o_.send->device_login(kScrobListenBrainz, std::move(l))) {
        lb_end(ScrobLbState::Store);
        return;
    }
    lb_end(ScrobLbState::Ok);
}

void ScrobSignIn::send_lb(int64_t now)
{
    HttpRequest r;
    r.method = "GET";
    r.url = o_.lb + "/1/validate-token";
    r.cls = NetClass::Api;
    r.prio = kPrioCatalog;
    r.same_host = true;
    r.connect_ms = 10000;
    r.first_byte_ms = 15000;
    r.total_ms = (int)kScrobSignRequestMs;
    r.redirects = 0;
    r.anchor = true;
    r.body_cap = kScrobSignCap;
    r.headers.emplace_back("User-Agent", scrob_agent(o_.version));
    r.headers.emplace_back("Authorization", "Token " + lb_token_);
    lb_req_ = Req();
    lb_req_.kind = Kind::Lb;
    lb_req_.id = submit(std::move(r));
    lb_req_.deadline = now + kScrobSignRequestMs + kScrobSignDeadlineMs;
}

void ScrobSignIn::lb_tick(int64_t now, const ScrobSignFacts& f)
{
    if (lb_state_ != ScrobLbState::Checking)
        return;
    if (quiet_) {
        log_info("funeos: scrobble listenbrainz token check sends nothing under dev/noscrob\n");
        lb_end(ScrobLbState::NoNetwork);
        return;
    }
    if (f.storage || !f.radio_ok || (!lb_req_.id && !f.up)) {
        lb_end(ScrobLbState::NoNetwork);
        return;
    }
    if (!lb_req_.id) {
        send_lb(now);
        return;
    }
    if (now < lb_req_.deadline)
        return;
    if (!lb_req_.cancelled) {
        o_.net->cancel(lb_req_.id);
        lb_req_.cancelled = true;
        lb_req_.deadline = now + kScrobSignDeadlineMs;
        fprintf(stderr, "funeos: scrobble listenbrainz token check past its deadline, cancelled\n");
        return;
    }
    lb_end(ScrobLbState::Failed);
}

void ScrobSignIn::set_hold(bool on)
{
    if (held_ == on)
        return;
    held_ = on;
    if (o_.hold)
        o_.hold(on);
}

void ScrobSignIn::drop_req()
{
    if (req_.id && !req_.cancelled && o_.net)
        o_.net->cancel(req_.id);
    req_ = Req();
}

void ScrobSignIn::end(ScrobSignState st, ScrobSignWhy why, int code, const char* note)
{
    drop_req();
    set_hold(false);
    svc_wipe(token_);
    svc_wipe(key_);
    state_ = st;
    why_ = why;
    code_ = code;
    paused_ = false;
    down_at_ = -1;
    back_ms_ = 0;
    changed();
    if (st == ScrobSignState::Done)
        log_event("funeos: scrobble lastfm signed in\n");
    else if (st == ScrobSignState::None)
        log_event("funeos: scrobble lastfm sign in %s\n", note);
    else if (why == ScrobSignWhy::Code)
        fprintf(stderr, "funeos: scrobble lastfm sign in failed, code %d\n", code);
    else
        fprintf(stderr, "funeos: scrobble lastfm sign in %s\n", note);
}

void ScrobSignIn::renew(int64_t now)
{
    drop_req();
    svc_wipe(token_);
    if (renewed_) {
        end(ScrobSignState::Failed, ScrobSignWhy::Expired, 0, "failed, token expired");
        return;
    }
    log_event("funeos: scrobble lastfm token expired, a new one\n");
    renewed_ = true;
    state_ = ScrobSignState::Starting;
    tok_gen_++;
    tries_ = unknown_ = 0;
    back_ms_ = 0;
    got_at_ = -1;
    expires_at_ = 0;
    next_at_ = now;
    changed();
}

void ScrobSignIn::back(int64_t now, int64_t wait_s)
{
    back_ms_ = back_ms_ ? std::min(back_ms_ * 2, kScrobSignBackMaxMs) : kScrobSignBackMs;
    next_at_ = now + std::max(back_ms_, wait_s * 1000);
}

int64_t ScrobSignIn::gap(int64_t now) const
{
    return got_at_ >= 0 && now - got_at_ < kScrobSignFastForMs ? kScrobSignFastMs : kScrobSignSlowMs;
}

uint64_t ScrobSignIn::submit(HttpRequest r)
{
    std::shared_ptr<ScrobAuthSink> sink = std::make_shared<ScrobAuthSink>();
    std::shared_ptr<Inbox> box = box_;
    return o_.net->submit(std::move(r), sink, [box, sink](const NetDone& d) {
        sink->end();
        {
            std::lock_guard<std::mutex> l(box->mu);
            box->done.emplace_back(d, sink);
        }
        uint64_t one = 1;
        if (box->fd >= 0) {
            ssize_t w = ::write(box->fd, &one, sizeof one);
            (void)w;
        }
    });
}

void ScrobSignIn::send(int64_t now, Kind k)
{
    std::string secret;
    if (!scrob_lfm_pair(key_, secret)) {
        svc_wipe(secret);
        end(ScrobSignState::Failed, ScrobSignWhy::Unknown, 0, "failed, no pair");
        return;
    }
    std::map<std::string, std::string> p;
    p["api_key"] = key_;
    p["method"] = k == Kind::Token ? "auth.getToken" : "auth.getSession";
    if (k == Kind::Session)
        p["token"] = token_;
    HttpRequest r;
    r.method = "POST";
    r.url = o_.lastfm;
    r.cls = NetClass::Api;
    r.prio = kPrioCatalog;
    r.same_host = true;
    r.connect_ms = 10000;
    r.first_byte_ms = 15000;
    r.total_ms = (int)kScrobSignRequestMs;
    r.redirects = 0;
    r.anchor = true;
    r.body_cap = kScrobSignCap;
    r.headers.emplace_back("User-Agent", scrob_agent(o_.version));
    r.headers.emplace_back("Content-Type", "application/x-www-form-urlencoded");
    r.body = scrob_lastfm_body(p, secret);
    svc_wipe(secret);
    req_ = Req();
    req_.id = submit(std::move(r));
    req_.kind = k;
    req_.gen = gen_;
    req_.tok = tok_gen_;
    req_.deadline = now + kScrobSignRequestMs + kScrobSignDeadlineMs;
}

void ScrobSignIn::got(int64_t now, const NetDone& d, ScrobAuthSink& s)
{
    if (lb_req_.id && d.id == lb_req_.id) {
        if (lb_state_ == ScrobLbState::Checking)
            got_lb(d, s);
        s.wipe();
        return;
    }
    if (!req_.id || d.id != req_.id || req_.gen != gen_ || req_.tok != tok_gen_ || !active()) {
        s.wipe();
        return;
    }
    Kind k = req_.kind;
    req_ = Req();
    ScrobAuthOut o = scrob_auth_result(d, s, k == Kind::Session);
    if (o.a == ScrobAuthAns::Unknown)
        fprintf(stderr, "funeos: scrobble lastfm sign in answer unknown, %s, error %d, http %d\n",
                net_result_name(d.result), o.code, d.resp.status);
    if (k == Kind::Token)
        got_token(now, o, s);
    else
        got_session(now, o, s);
    s.wipe();
}

void ScrobSignIn::got_token(int64_t now, const ScrobAuthOut& o, ScrobAuthSink& s)
{
    if (o.a == ScrobAuthAns::Ok) {
        svc_wipe(token_);
        token_ = s.token;
        state_ = ScrobSignState::Pending;
        got_at_ = now;
        expires_at_ = now + kScrobSignTokenMs - kScrobSignMarginMs;
        next_at_ = now + kScrobSignFastMs;
        tries_ = unknown_ = 0;
        back_ms_ = 0;
        changed();
        return;
    }
    if (o.a == ScrobAuthAns::Fail) {
        end(ScrobSignState::Failed, ScrobSignWhy::Code, o.code, nullptr);
        return;
    }
    if (++tries_ > kScrobSignTokenRetries) {
        if (o.code)
            end(ScrobSignState::Failed, ScrobSignWhy::Code, o.code, nullptr);
        else
            end(ScrobSignState::Failed, ScrobSignWhy::Unknown, 0, "failed, no token");
        return;
    }
    next_at_ = now + std::max(kScrobSignRetryMs, o.wait_s * 1000);
}

void ScrobSignIn::got_session(int64_t now, const ScrobAuthOut& o, ScrobAuthSink& s)
{
    if (o.a != ScrobAuthAns::Unknown)
        unknown_ = 0;
    if (o.a != ScrobAuthAns::Back)
        back_ms_ = 0;
    switch (o.a) {
    case ScrobAuthAns::Ok: {
        ScrobLogin l;
        l.has = true;
        l.user = s.name;
        l.secret = s.sk;
        scrob_lfm_pair(l.key, l.api_secret);
        s.wipe();
        if (!o_.send->device_login(kScrobLastFm, std::move(l))) {
            end(ScrobSignState::Failed, ScrobSignWhy::Store, 0, "failed, the login not stored");
            return;
        }
        end(ScrobSignState::Done, ScrobSignWhy::None, 0, nullptr);
        return;
    }
    case ScrobAuthAns::Wait:
    case ScrobAuthAns::Retry:
        next_at_ = now + gap(now);
        return;
    case ScrobAuthAns::Back:
        back(now, o.wait_s);
        return;
    case ScrobAuthAns::Expired:
        renew(now);
        return;
    case ScrobAuthAns::Fail:
        end(ScrobSignState::Failed, ScrobSignWhy::Code, o.code, nullptr);
        return;
    case ScrobAuthAns::Unknown:
        if (++unknown_ >= kScrobSignUnknown) {
            end(ScrobSignState::Failed, ScrobSignWhy::Unknown, o.code, "failed, 3 unknown answers");
            return;
        }
        next_at_ = now + gap(now);
        return;
    }
}

void ScrobSignIn::tick(int64_t now, const ScrobSignFacts& f)
{
    kick_ = false;
    up_ = f.up;
    for (;;) {
        std::pair<NetDone, std::shared_ptr<ScrobAuthSink>> d;
        {
            std::lock_guard<std::mutex> l(box_->mu);
            if (box_->done.empty())
                break;
            d = std::move(box_->done.front());
            box_->done.pop_front();
        }
        got(now, d.first, *d.second);
    }
    lb_tick(now, f);
    bool lb = lb_state_ == ScrobLbState::Checking;
    if (!active()) {
        set_hold(lb);
        return;
    }
    if (quiet_) {
        log_info("funeos: scrobble lastfm sign in sends nothing under dev/noscrob\n");
        end(ScrobSignState::Failed, ScrobSignWhy::NoNetwork, 0, "stopped, no network");
        return;
    }
    if (f.storage || !f.radio_ok) {
        end(ScrobSignState::Failed, ScrobSignWhy::Stopped, 0,
            f.storage ? "stopped, usb storage" : "stopped, wi-fi off");
        return;
    }
    bool pause = !web_ && (!f.screen_on || f.sleep);
    if (pause != paused_) {
        paused_ = pause;
        if (!pause && !back_ms_)
            next_at_ = std::min(next_at_, now);
        changed();
        log_event("funeos: scrobble lastfm sign in %s\n", pause ? "paused" : "resumed");
    }
    set_hold(!paused_ || lb);
    if (paused_ || f.up) {
        down_at_ = -1;
    } else if (down_at_ < 0) {
        down_at_ = now;
    } else if (now - down_at_ >= kScrobSignLinkMs) {
        end(ScrobSignState::Failed, ScrobSignWhy::NoNetwork, 0, "failed, no link for 45 s");
        return;
    }
    if (req_.id) {
        if (!req_.cancelled && now >= req_.deadline) {
            o_.net->cancel(req_.id);
            req_.cancelled = true;
            req_.deadline = now + kScrobSignDeadlineMs;
            fprintf(stderr, "funeos: scrobble lastfm sign in request past its deadline, cancelled\n");
        } else if (req_.cancelled && now >= req_.deadline) {
            Kind k = req_.kind;
            req_ = Req();
            ScrobAuthSink none;
            ScrobAuthOut o;
            o.a = ScrobAuthAns::Retry;
            if (k == Kind::Token)
                got_token(now, o, none);
            else
                got_session(now, o, none);
        }
        return;
    }
    if (paused_)
        return;
    if (state_ == ScrobSignState::Pending && now >= expires_at_) {
        renew(now);
        if (!active())
            return;
    }
    if (!f.up || now < next_at_)
        return;
    send(now, state_ == ScrobSignState::Starting ? Kind::Token : Kind::Session);
}

int64_t ScrobSignIn::due(int64_t now) const
{
    int64_t w = -1;
    auto take = [&](int64_t t) {
        t = std::max(t, now);
        if (w < 0 || t < w)
            w = t;
    };
    if (lb_req_.id)
        take(lb_req_.deadline);
    if (!active())
        return w;
    if (req_.id)
        take(req_.deadline);
    if (!paused_ && down_at_ >= 0)
        take(down_at_ + kScrobSignLinkMs);
    if (paused_ || req_.id)
        return w;
    if (state_ == ScrobSignState::Pending)
        take(expires_at_);
    if (up_)
        take(next_at_);
    return w;
}

namespace {

uint8_t web_row(ScrobRow r)
{
    namespace v = proto::val::WEB_SCROB_ROW;
    switch (r) {
    case ScrobRow::Hidden: return v::hidden;
    case ScrobRow::SignedOut: return v::signedOut;
    case ScrobRow::SigningIn: return v::signingIn;
    case ScrobRow::User: return v::user;
    case ScrobRow::Again: return v::again;
    case ScrobRow::Paused: return v::paused;
    case ScrobRow::PhoneInUse: return v::phoneInUse;
    case ScrobRow::Waiting: return v::waiting;
    case ScrobRow::PhoneUser: return v::phoneUser;
    }
    return v::hidden;
}

}

void ScrobWeb::note(const ScrobView& v)
{
    if (noted_ && v == view_)
        return;
    view_ = v;
    noted_ = true;
    seq_++;
}

LinkScrobState ScrobWeb::web_state() const
{
    namespace g = proto::val::WEB_SCROB_SIGN;
    LinkScrobState st;
    for (int s = 0; s < kScrobRowSvcs; s++) {
        st.svc[s].row = web_row(view_.svc[s].row);
        st.svc[s].user = view_.svc[s].user;
    }
    st.pair = view_.pair;
    st.online = view_.online;
    switch (sign_.state()) {
    case ScrobSignState::None:
        st.sign = sign_.why() == ScrobSignWhy::Cancelled ? g::cancelled : g::none;
        break;
    case ScrobSignState::Starting:
        st.sign = g::starting;
        break;
    case ScrobSignState::Pending:
        st.sign = g::pending;
        break;
    case ScrobSignState::Done:
        st.sign = g::done;
        break;
    case ScrobSignState::Failed:
        st.sign =
            sign_.why() == ScrobSignWhy::NoNetwork || sign_.why() == ScrobSignWhy::Stopped ? g::offline : g::failed;
        break;
    }
    st.token_gen = sign_.token_gen();
    st.expires_at = sign_.expires_at();
    return st;
}

uint8_t ScrobWeb::web_lastfm(bool start)
{
    if (!start) {
        sign_.cancel();
        return 0;
    }
    if (!sign_.pair())
        return proto::err::off;
    if (!view_.online)
        return proto::err::offline;
    return sign_.start(true) ? 0 : proto::err::busy;
}

int ScrobWeb::web_lb(std::string& token)
{
    if (!view_.online) {
        svc_wipe(token);
        return proto::err::offline;
    }
    switch (sign_.lb_check(token)) {
    case ScrobLbStart::Started: return kLinkWait;
    case ScrobLbStart::Busy: return proto::err::busy;
    case ScrobLbStart::Bad: return proto::err::badValue;
    }
    return proto::err::busy;
}

int ScrobWeb::web_lb_result(std::string& user)
{
    ScrobLbState st = ScrobLbState::None;
    if (!sign_.lb_take(st, user))
        return sign_.lb_state() == ScrobLbState::Checking ? kLinkWait : proto::err::busy;
    switch (st) {
    case ScrobLbState::Ok: return 0;
    case ScrobLbState::Invalid: return proto::err::badValue;
    case ScrobLbState::NoNetwork: return proto::err::offline;
    case ScrobLbState::None:
    case ScrobLbState::Checking:
    case ScrobLbState::Failed:
    case ScrobLbState::Store: break;
    }
    return proto::err::busy;
}

uint8_t ScrobWeb::web_out(int service)
{
    if (service < 0 || service >= kScrobSvcs)
        return proto::err::badValue;
    if (service == kScrobLastFm)
        sign_.cancel();
    return send_.device_logout(service) ? 0 : proto::err::notFound;
}

}
