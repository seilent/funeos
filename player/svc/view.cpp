#include "view.h"

#include <algorithm>
#include <cctype>
#include <iterator>
#include <set>

#include "../link/proto.h"
#include "../net/url.h"
#include "../ui/marks.h"
#include "../ui/player.h"

namespace fd {

namespace {

std::string upper(std::string s)
{
    for (char& c : s)
        c = (char)toupper((unsigned char)c);
    return s;
}

}

std::string svc_run_word(const SvcInfo& i, bool needs_card)
{
    if (i.clearing)
        return "clearing";
    if (i.refused)
        return "broken";
    if (i.stopped)
        return "stopped";
    if (needs_card && !i.card)
        return "no card";
    if (i.signed_in == 1)
        return i.account.empty() ? "signed in" : i.account;
    return "not signed in";
}

StreamModel svc_stream(const SvcManager& svc)
{
    StreamModel m;
    if (!svc.listed())
        return m;
    std::set<std::string> have;
    for (const SvcListed& l : svc.builtin()) {
        if (l.why == "board")
            continue;
        SvcInfo i = svc.info(l.id);
        StreamRow r;
        r.id = l.id;
        r.name = i.name.empty() ? upper(l.id) : i.name;
        r.signed_in = i.signed_in;
        r.state = svc_run_word(i, l.manifest.needs_card);
        m.rows.push_back(r);
        have.insert(l.id);
    }
    auto lone = [&](const std::string& id) {
        if (!have.insert(id).second)
            return;
        StreamRow r;
        r.id = id;
        r.name = upper(id);
        r.state = "not in firmware";
        m.rows.push_back(r);
    };
    for (const auto& e : svc.uids().all())
        lone(e.second);
    for (const std::string& id : svc.prefs_ids())
        lone(id);
    SvcKeysAsk k = svc.keys_asking();
    if (!k.id.empty()) {
        m.keys.id = k.id;
        m.keys.name = k.name.empty() ? upper(k.id) : k.name;
        m.keys.fields = k.fields;
        m.keys.session = k.session;
    }
    return m;
}

bool SvcStream::sync(bool streaming, StreamModel& out, int64_t now)
{
    if (!m)
        return false;
    if (m->enabled() != streaming)
        m->set_enabled(streaming, now);
    if (m->rev() == rev)
        return false;
    rev = m->rev();
    out = svc_stream(*m);
    return true;
}

void SvcStream::clear(const std::string& id)
{
    if (m)
        m->clear(id);
}

void SvcStream::keys_shown(const std::string& id)
{
    if (m)
        m->keys_shown(id);
}

void SvcStream::keys_confirm(const std::string& id, bool yes)
{
    if (m && clock)
        m->keys_confirm(id, yes, clock());
}

uint32_t SvcStream::page_get(const std::string& id, const std::string& node, uint32_t offset, uint16_t count,
                             bool local)
{
    return m && clock ? m->page_get(id, node, offset, count, clock(), local) : 0;
}

uint32_t SvcStream::action(const std::string& id, const std::string& node, uint64_t key, uint8_t verb)
{
    return m && clock ? m->action(id, node, key, verb, clock()) : 0;
}

uint32_t SvcStream::search(const std::string& id, const std::string& query, uint32_t offset, uint16_t count)
{
    return m && clock ? m->search(id, query, offset, count, clock()) : 0;
}

void SvcStream::pages_gone(const std::string& id)
{
    if (m && clock)
        m->pages_gone(id, clock());
}

uint32_t SvcStream::favorite_get(const std::string& id, uint64_t key)
{
    return m && clock ? m->favorite_get(id, {key}, clock()) : 0;
}

uint32_t SvcStream::favorite_set(const std::string& id, uint64_t key, bool on)
{
    return m && clock ? m->favorite_set(id, key, on, clock()) : 0;
}

void SvcStream::play_event(const std::string& id, const SvcEvent& e, bool quit)
{
    if (m)
        m->play_event(id, e, quit);
}

void SvcStream::lyrics_get(const std::string& id, uint64_t key)
{
    if (m)
        m->lyrics_get(id, key);
}

SvcArtState SvcStream::cover(const std::string& id, const std::string& ref, SvcArtPrio prio, uint64_t frame,
                             SvcArtFile& out)
{
    return m ? m->art_cover(id, ref, prio, frame, out) : SvcArtState::Missed;
}

bool SvcStream::artist(const std::string& id, const std::string& ref, const std::string& name)
{
    return m && m->art_artist(id, ref, name);
}

void SvcStream::bad(const std::string& id, const std::string& ref)
{
    if (m)
        m->art_bad(id, ref);
}

void SvcStream::good(const std::string& id, const std::string& ref)
{
    if (m)
        m->art_good(id, ref);
}

void SvcStream::shown(uint64_t frame)
{
    if (m)
        m->art_shown(frame);
}

void SvcStream::login_start(const std::string& id)
{
    if (m && clock)
        m->login_start(id, clock());
}

void SvcStream::login_phone(const std::string& id)
{
    if (m && clock)
        m->login_start(id, clock(), true);
}

void SvcStream::login_cancel(const std::string& id)
{
    if (m && clock)
        m->login_cancel(id, clock());
}

SvcLogout SvcStream::logout(const std::string& id)
{
    return m && clock ? m->logout(id, clock()) : SvcLogout::Off;
}

void SvcStream::set_pref(const std::string& id, const std::string& key, const std::string& value)
{
    if (!m)
        return;
    std::vector<std::pair<std::string, std::string>> have = m->prefs(id);
    std::map<std::string, std::string> p(have.begin(), have.end());
    p[key] = value;
    prefs_rev++;
    m->set_prefs(id, std::vector<std::pair<std::string, std::string>>(p.begin(), p.end()));
}

void svc_keep(SvcManager& m, const Player& player, const Marks& marks)
{
    std::vector<std::string> paths = player.remote_paths();
    const std::vector<uint64_t>& h = marks.history();
    m.keep_tracks(std::set<std::string>(paths.begin(), paths.end()),
                  std::vector<uint64_t>(h.begin(), h.begin() + (long)std::min(h.size(), kSvcHistoryIds)));
}

std::vector<SvcView> svc_views(const SvcManager& svc, SvcStream& send)
{
    std::vector<SvcView> out;
    std::vector<std::string> ids;
    for (const SvcListed& l : svc.builtin())
        if (l.why != "board")
            ids.push_back(l.id);
    for (auto it = send.shapes.begin(); it != send.shapes.end();)
        it = std::find(ids.begin(), ids.end(), it->first) == ids.end() ? send.shapes.erase(it) : std::next(it);
    for (const std::string& id : ids) {
        SvcInfo i = svc.info(id);
        const SvcManifest* man = svc.manifest(id);
        SvcStream::Shape& sh = send.shapes[id];
        if (!man) {
            sh = SvcStream::Shape();
        } else if (!sh.known || sh.version != man->version) {
            sh = SvcStream::Shape();
            sh.known = true;
            sh.version = man->version;
            sh.needs_card = man->needs_card;
            for (const SvcPivot& p : man->pivots)
                sh.pivots.push_back({p.node, p.label, p.local});
            for (const SvcSetting& st : man->settings)
                sh.settings.push_back({st.key, st.label, st.choices, st.initial < st.choices.size() ? (int)st.initial : 0});
        }
        SvcView v;
        v.id = id;
        v.name = i.name.empty() ? upper(id) : i.name;
        v.signed_in = i.signed_in;
        v.account = i.account;
        v.login = svc.login(id);
        v.needs_card = sh.needs_card;
        v.phone = man && man->can(svcproto::val::CAP::loginPkce) &&
                  !svc.helper_lacks(id, svcproto::feature::loginRedirect);
        v.favorites = man && man->can(svcproto::val::CAP::favorites) &&
                      !svc.helper_lacks(id, svcproto::feature::favoriteKeys);
        v.download = man && man->can(svcproto::val::CAP::download);
        v.downloads = i.downloads;
        v.queued = i.queued;
        v.removing = i.removing;
        v.online = svc.link_up();
        v.pivots = sh.pivots;
        v.settings = sh.settings;
        std::vector<std::pair<std::string, std::string>> picks = svc.prefs(id);
        for (SvcSettingView& sv : v.settings) {
            auto k = std::find_if(picks.begin(), picks.end(), [&](const auto& p) { return p.first == sv.key; });
            if (k == picks.end())
                continue;
            auto c = std::find(sv.choices.begin(), sv.choices.end(), k->second);
            if (c != sv.choices.end())
                sv.value = (int)(c - sv.choices.begin());
        }
        out.push_back(std::move(v));
    }
    return out;
}

namespace {

int keys_code(SvcKeysResult r)
{
    switch (r) {
    case SvcKeysResult::Wait:
        return kLinkWait;
    case SvcKeysResult::Ok:
        return 0;
    case SvcKeysResult::BadValue:
        return proto::err::badValue;
    case SvcKeysResult::Busy:
        return proto::err::busy;
    case SvcKeysResult::Off:
        return proto::err::off;
    default:
        return proto::err::refused;
    }
}

}

uint8_t SvcLink::keys(uint32_t session, const std::string& id, std::vector<std::pair<std::string, std::string>>&& kv,
                      int64_t until)
{
    if (!m || !clock)
        return proto::err::busy;
    int r = keys_code(m->keys_set(id, session, std::move(kv), clock(), until));
    return r == kLinkWait ? 0 : (uint8_t)r;
}

int SvcLink::keys_result(const std::string& id) { return m ? keys_code(m->keys_result(id)) : (int)proto::err::busy; }

void SvcLink::keys_drop(const std::string& id)
{
    if (m && clock)
        m->keys_drop(id, clock());
}

uint32_t SvcLink::login_rev() const { return m ? m->rev() : 0; }

std::vector<LinkSvcLogin> SvcLink::logins() const
{
    namespace r = proto::val::SVC_LOGIN_RESULT;
    std::vector<LinkSvcLogin> out;
    if (!m)
        return out;
    for (const SvcListed& b : m->builtin()) {
        if (b.why == "board")
            continue;
        SvcLogin l = m->login(b.id);
        if (!l.seq)
            continue;
        LinkSvcLogin x;
        x.service = b.id;
        x.seq = l.seq;
        x.phone = l.phone;
        x.open = l.status == SvcLoginStatus::Pending;
        x.result = l.status == SvcLoginStatus::Done                                 ? r::done
                   : l.status == SvcLoginStatus::Failed && l.reason == "expired" ? r::expired
                                                                                 : r::cancelled;
        if (x.open) {
            x.uri = l.uri;
            x.code = l.code;
            x.authorize = l.authorize;
            x.expires_at = l.expires_at;
            Url u;
            if (url_parse(l.phone ? l.authorize : l.uri, u))
                x.host = u.host;
            const SvcManifest* man = m->manifest(b.id);
            if (man)
                x.redirect_prefix = man->redirect_prefix;
        }
        out.push_back(std::move(x));
    }
    return out;
}

bool SvcLink::login_redirect(const std::string& id, uint32_t seq, const std::string& url)
{
    return m && clock && m->login_redirect(id, seq, url, clock());
}

void SvcLink::login_cancel(const std::string& id, uint32_t seq)
{
    if (!m || !clock)
        return;
    SvcLogin l = m->login(id);
    if (l.status == SvcLoginStatus::Pending && l.seq == seq)
        m->login_cancel(id, clock());
}

std::vector<LinkSvcInfo> SvcLink::services() const
{
    std::vector<LinkSvcInfo> out;
    if (!m)
        return out;
    for (const SvcListed& b : m->builtin()) {
        if (b.why == "board" || b.manifest.id.empty())
            continue;
        LinkSvcInfo s;
        s.id = b.id;
        s.name = b.manifest.name;
        s.secrets = b.manifest.secrets;
        s.pkce = b.manifest.can(svcproto::val::CAP::loginPkce);
        out.push_back(std::move(s));
    }
    return out;
}

}
