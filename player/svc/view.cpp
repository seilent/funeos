#include "view.h"

#include <algorithm>
#include <cctype>
#include <cstring>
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

std::string svc_run_word(const SvcInfo& i, bool needs_card, bool login)
{
    if (i.clearing)
        return "clearing";
    if (i.refused && i.why == "prefs")
        return "settings unreadable";
    if (i.refused)
        return "broken";
    if (i.stopped)
        return "stopped";
    if (needs_card && !i.card)
        return i.unfinished ? "format not finished" : "no card";
    if (i.signed_in == 1)
        return i.account.empty() ? "signed in" : i.account;
    return login ? "not signed in" : "";
}

std::string svc_app_word(const SvcInfo& i, const SvcListed& l)
{
    if (i.clearing)
        return "clearing";
    if (i.removing_app)
        return "removing";
    if (i.installing)
        return "installing";
    if (i.update_pending)
        return "update pending";
    if (const char* w = svc_fit_word(l.manifest, l.fit))
        return w;
    if (i.refused && i.why == "host")
        return "firmware update needed";
    if (i.refused && i.why == "prefs")
        return "settings unreadable";
    if (i.refused)
        return "broken";
    if (i.stopped)
        return "stopped";
    if (l.manifest.needs_card && !i.card)
        return i.unfinished ? "format not finished" : "no card";
    return i.phase == SvcPhase::Hello || i.phase == SvcPhase::Ready ? "running" : "idle";
}

std::vector<SvcAppView> svc_apps(const SvcManager& svc, bool icons)
{
    std::vector<SvcAppView> out;
    if (!svc.listed())
        return out;
    for (const SvcListed& l : svc.builtin()) {
        if (l.why == "board")
            continue;
        SvcInfo i = svc.info(l.id);
        const SvcManifest* m = svc.manifest(l.id);
        const SvcManifest& mf = m ? *m : l.manifest;
        SvcAppView a;
        a.id = l.id;
        a.name = i.name.empty() ? upper(l.id) : i.name;
        a.state = svc_app_word(i, l);
        a.kind = mf.kind;
        a.home = mf.home;
        a.screen_hold = mf.screen_hold;
        a.keys = mf.keys;
        a.signed_in = i.signed_in;
        a.can_login = mf.can(svcproto::val::CAP::loginPkce) || mf.can(svcproto::val::CAP::loginDeviceCode);
        a.account = i.account;
        a.order = i.order;
        a.removing = i.removing_app;
        a.app = i.app;
        a.update_pending = i.update_pending;
        a.prefs_bad = i.refused && i.why == "prefs" && !i.clearing && !i.removing_app && !i.installing &&
                      !i.update_pending;
        a.done = i.progress_done;
        a.total = i.progress_total;
        if (icons && i.app)
            svc.app_icon(l.id, a.icon);
        out.push_back(std::move(a));
    }
    return out;
}

std::string svc_apps_word(const SvcAppView& a)
{
    if (a.state == "installing")
        return apps_progress_word(a.done, a.total);
    if (a.state == "running" || a.state == "idle") {
        if (a.kind != svcproto::val::KIND::pages)
            return "";
        return a.signed_in == 1 ? (a.account.empty() ? "signed in" : a.account) : a.can_login ? "not signed in" : "";
    }
    return a.state;
}

AppsModel svc_apps_model(const SvcManager& svc, AppsIcons& icons)
{
    AppsModel m;
    AppsIcons kept;
    std::vector<SvcAppView> apps = svc_apps(svc, false);
    std::stable_sort(apps.begin(), apps.end(),
                     [](const SvcAppView& x, const SvcAppView& y) { return x.order < y.order; });
    for (const SvcAppView& a : apps) {
        AppsRow r;
        r.id = a.id;
        r.name = a.name;
        r.word = svc_apps_word(a);
        r.prefs_bad = a.prefs_bad;
        r.account = a.account;
        r.kind = a.kind;
        r.pages = a.kind == svcproto::val::KIND::pages;
        r.order = a.order;
        r.fits = a.state != "firmware update needed" && a.state != "app update needed";
        r.removable = a.app;
        r.update_pending = a.update_pending;
        r.installing = a.state == "installing";
        r.removing = a.removing;
        if (r.removable) {
            const SvcManifest* mf = svc.manifest(a.id);
            uint32_t ver = mf ? mf->version : 0;
            auto it = icons.find(a.id);
            if (it != icons.end() && it->second.first == ver) {
                kept[a.id] = it->second;
            } else {
                std::string png;
                std::shared_ptr<const std::string> p;
                if (svc.app_icon(a.id, png) && !png.empty())
                    p = std::make_shared<const std::string>(std::move(png));
                kept[a.id] = {ver, p};
            }
            r.icon = kept[a.id].second;
        }
        m.rows.push_back(std::move(r));
    }
    icons = std::move(kept);
    for (const SvcOffer& o : svc.offers()) {
        if (o.rel == SvcOfferRel::NotNewer)
            continue;
        SvcInfo oi = svc.info(o.id);
        bool listed = false;
        for (const AppsRow& x : m.rows)
            listed = listed || (x.installed && x.id == o.id);
        if (listed && (oi.installing || oi.removing_app || oi.update_pending))
            continue;
        AppsRow r;
        r.id = o.id;
        r.name = o.name;
        r.file = o.file;
        r.installed = false;
        r.update = o.rel == SvcOfferRel::Newer;
        r.fits = o.misfit.empty();
        r.word = !r.fits ? o.misfit : r.update ? "update" : "install";
        if (oi.installing) {
            r.word = apps_progress_word(oi.progress_done, oi.progress_total);
            r.installing = true;
        }
        r.kind = o.kind;
        r.pages = o.kind == svcproto::val::KIND::pages;
        r.version = o.version;
        r.size = o.size;
        r.sha.assign(o.sha, o.sha + sizeof o.sha);
        m.rows.push_back(std::move(r));
    }
    for (const SvcAsk& a : svc.asks()) {
        AppsAsk k;
        k.id = a.id;
        k.name = a.name;
        k.version = a.version;
        k.size = a.size;
        k.until = a.until;
        k.sha.assign(a.sha, a.sha + sizeof a.sha);
        m.asks.push_back(std::move(k));
    }
    return m;
}

std::vector<AppsDone> svc_apps_done(SvcManager& svc)
{
    std::vector<AppsDone> out;
    for (const SvcInstallResult& r : svc.take_installs()) {
        AppsDone d;
        d.id = r.id;
        d.word = r.word;
        d.fit_word = r.fit_word;
        d.ok = r.ok;
        d.update = r.update;
        SvcInfo i = svc.info(r.id);
        d.name = i.name.empty() ? upper(r.id) : i.name;
        out.push_back(std::move(d));
    }
    for (const SvcAppEvent& e : svc.take_app_events()) {
        if (e.kind != SvcAppEventKind::Installed)
            continue;
        AppsDone d;
        d.id = e.id;
        d.ok = true;
        d.link = true;
        SvcInfo i = svc.info(e.id);
        d.name = !e.reason.empty() ? e.reason : i.name.empty() ? upper(e.id) : i.name;
        out.push_back(std::move(d));
    }
    return out;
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
        r.can_login =
            l.manifest.can(svcproto::val::CAP::loginPkce) || l.manifest.can(svcproto::val::CAP::loginDeviceCode);
        r.state = svc_run_word(i, l.manifest.needs_card, r.can_login);
        m.rows.push_back(r);
        have.insert(l.id);
    }
    auto lone = [&](const std::string& id) {
        if (!have.insert(id).second)
            return;
        StreamRow r;
        r.id = id;
        r.name = upper(id);
        r.state = "not installed";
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

bool SvcStream::sync(bool streaming, bool apps, StreamModel& out, int64_t now)
{
    if (!m)
        return false;
    if (m->apps() != apps)
        m->set_apps(apps);
    if (m->enabled() != streaming)
        m->set_enabled(streaming, now);
    if (m->rev() == rev)
        return false;
    rev = m->rev();
    out = svc_stream(*m);
    return true;
}

std::string SvcStream::install(const std::string& file)
{
    if (!m || !clock)
        return "gone";
    std::string why;
    if (m->install_card(file, clock(), &why))
        return "";
    if (why == "removing")
        return "removing";
    if (why == "pending")
        return "busy";
    if (why == "off")
        return kSvcAppsOff;
    if (why == "misfit")
        return "fit";
    return "gone";
}

void SvcStream::confirm(const std::string& id, const std::vector<uint8_t>& sha, bool yes)
{
    if (m && clock && sha.size() == sig::kShaLen)
        m->confirm(id, sha.data(), yes, clock());
}

void SvcStream::remove(const std::string& id)
{
    if (m && clock)
        m->remove_app(id, false, clock());
}

void SvcStream::restart(const std::string& id)
{
    if (m)
        m->restart(id);
}

void SvcStream::clear(const std::string& id)
{
    if (m)
        m->clear(id);
}

void SvcStream::reset_prefs(const std::string& id)
{
    if (m)
        m->reset_prefs(id);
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
                             SvcArtFile& out, bool large)
{
    return m ? m->art_cover(id, ref, prio, frame, out, large) : SvcArtState::Missed;
}

SvcArtState SvcStream::peek(const std::string& id, const std::string& ref, SvcArtFile& out, bool large) const
{
    return m ? m->art_peek(id, ref, out, large) : SvcArtState::Missed;
}

void SvcStream::unwant(const std::string& id, const std::string& ref)
{
    if (m)
        m->art_unwant(id, ref);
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

bool svc_view_stopped(const SvcInfo& i) { return i.stopped && !i.refused; }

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
        v.can_login =
            man && (man->can(svcproto::val::CAP::loginPkce) || man->can(svcproto::val::CAP::loginDeviceCode));
        v.favorites = man && man->can(svcproto::val::CAP::favorites) &&
                      !svc.helper_lacks(id, svcproto::feature::favoriteKeys);
        v.download = man && man->can(svcproto::val::CAP::download);
        v.downloads = i.downloads;
        v.queued = i.queued;
        v.removing = i.removing;
        v.logging_out = i.logging_out;
        v.prefs_bad = i.refused && i.why == "prefs" && !i.clearing;
        v.counted = i.counted;
        v.stopped = svc_view_stopped(i);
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

uint8_t stage_code(SvcStageErr e)
{
    switch (e) {
    case SvcStageErr::NoCard:
        return proto::err::noCard;
    case SvcStageErr::Off:
        return proto::err::off;
    case SvcStageErr::Busy:
    case SvcStageErr::Queue:
        return proto::err::busy;
    case SvcStageErr::Size:
        return proto::err::tooBig;
    case SvcStageErr::CardFull:
        return proto::err::noSpace;
    case SvcStageErr::Claim:
    case SvcStageErr::Offset:
        return proto::err::badValue;
    default:
        return proto::err::refused;
    }
}

uint8_t sig_code(SvcSig s)
{
    switch (s) {
    case SvcSig::Key:
    case SvcSig::Signature:
        return proto::err::badSignature;
    case SvcSig::Room:
        return proto::err::noSpace;
    default:
        return proto::err::refused;
    }
}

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
    case SvcKeysResult::Absent:
        return proto::err::notFound;
    default:
        return proto::err::refused;
    }
}

}

LinkSvcFacts SvcLink::facts(const std::string& id) const
{
    LinkSvcFacts f;
    if (!m)
        return f;
    f.id_ok = svc_id_ok(id);
    const SvcManifest* man = f.id_ok ? m->manifest(id) : nullptr;
    f.view = man && std::any_of(m->builtin().begin(), m->builtin().end(),
                                [&](const SvcListed& b) { return b.id == id && b.why != "board"; });
    SvcInfo i = m->info(id);
    f.on = i.on;
    if (!m->apps())
        f.off = kSvcAppsOff;
    f.up = i.up;
    f.busy = i.clearing || i.forgetting;
    f.stopped = i.stopped;
    f.refused = i.refused;
    f.can_login = man && (man->can(svcproto::val::CAP::loginPkce) || man->can(svcproto::val::CAP::loginDeviceCode));
    f.pkce = man && man->can(svcproto::val::CAP::loginPkce) &&
             !m->helper_lacks(id, svcproto::feature::loginRedirect);
    f.needs_card = man && man->needs_card;
    f.card = i.card;
    f.gated = man && man->needs_card && man->can(svcproto::val::CAP::download);
    f.removing = i.removing;
    f.logging_out = i.logging_out;
    f.other_run = i.other_run;
    f.other_login = i.other_login;
    f.counted = i.counted;
    f.signed_in = i.signed_in;
    f.downloads = i.downloads;
    f.account = i.account;
    f.logout_gen = i.logout_gen;
    f.logout_why = i.logout_why;
    f.logout_end = (LinkLogoutEnd)i.logout_end;
    SvcLogin l = m->login(id);
    f.seq = l.seq;
    f.reason = l.reason;
    f.login_phone = l.phone;
    f.login = l.status == SvcLoginStatus::Starting    ? LinkLogin::Starting
              : l.status == SvcLoginStatus::Pending   ? LinkLogin::Pending
              : l.status == SvcLoginStatus::Done      ? LinkLogin::Done
              : l.status == SvcLoginStatus::Failed    ? LinkLogin::Failed
              : l.status == SvcLoginStatus::Cancelled ? LinkLogin::Cancelled
                                                      : LinkLogin::None;
    return f;
}

void SvcLink::login_phone(const std::string& id, bool start, bool pkce)
{
    if (m && clock)
        m->phone_login(id, start, pkce, clock());
}

uint8_t SvcLink::logout(const std::string& id, std::string& text, uint32_t& gen)
{
    SvcLogout r = m && clock ? m->logout(id, clock()) : SvcLogout::Off;
    text = r == SvcLogout::Stopped ? "stopped" : r == SvcLogout::Refused ? "broken" : "";
    if (r == SvcLogout::Queued) {
        gen = m->info(id).logout_gen;
        return 0;
    }
    return r == SvcLogout::NoCard                               ? (uint8_t)proto::err::noCard
           : r == SvcLogout::Stopped || r == SvcLogout::Refused ? (uint8_t)proto::err::refused
                                                                : (uint8_t)proto::err::busy;
}

uint8_t SvcLink::keys(uint32_t session, const std::string& id, std::vector<std::pair<std::string, std::string>>&& kv,
                      int64_t until)
{
    if (!m || !clock)
        return proto::err::busy;
    int r = keys_code(m->keys_set(id, session, std::move(kv), clock(), until));
    return r == kLinkWait ? 0 : (uint8_t)r;
}

int SvcLink::keys_result(const std::string& id, std::string& text)
{
    if (!m)
        return proto::err::busy;
    SvcKeysResult r = m->keys_result(id);
    text = r == SvcKeysResult::NoStatus             ? "keys not saved"
           : r == SvcKeysResult::Off && !m->apps() ? kSvcAppsOff
                                                   : "";
    return keys_code(r);
}

void SvcLink::keys_drop(const std::string& id)
{
    if (m && clock)
        m->keys_drop(id, clock());
}

int SvcLink::app_begin(const std::string& id, uint32_t version, uint32_t size, const std::string& sha,
                       uint32_t& offset, std::string& text)
{
    offset = 0;
    if (!m)
        return proto::err::busy;
    SvcClaim c;
    c.id = id;
    c.version = version;
    c.size = size;
    c.has_sha = true;
    memcpy(c.sha, sha.data(), std::min(sha.size(), sizeof c.sha));
    SvcStageErr e = m->stage_begin(c);
    if (e != SvcStageErr::Ok) {
        text = svc_stage_error_name(e);
        return stage_code(e);
    }
    app_sha = sha;
    return kLinkWait;
}

int SvcLink::app_data(uint32_t offset, const std::string& data)
{
    namespace a = proto::val::ABORT_CODE;
    if (!m)
        return a::busy;
    SvcStageErr e = m->stage_data(offset, (const uint8_t*)data.data(), data.size());
    return e == SvcStageErr::Ok         ? -1
           : e == SvcStageErr::Offset   ? (int)a::offsetMismatch
           : e == SvcStageErr::Queue    ? (int)a::busy
           : e == SvcStageErr::Busy     ? (int)a::busy
           : e == SvcStageErr::NoCard   ? (int)a::noCard
           : e == SvcStageErr::CardFull ? (int)a::noSpace
           : e == SvcStageErr::Io       ? (int)a::writeError
                                        : (int)a::badValue;
}

uint8_t SvcLink::app_end(const std::string& sha, std::string& text)
{
    if (!m || !clock)
        return proto::err::busy;
    if (sha != app_sha) {
        text = "sha";
        return proto::err::badValue;
    }
    SvcStageErr e = m->stage_end(clock());
    if (e == SvcStageErr::Ok)
        return 0;
    text = svc_stage_error_name(e);
    return stage_code(e);
}

void SvcLink::app_close()
{
    if (m)
        m->stage_close();
}

LinkAppStage SvcLink::app_stage() const
{
    namespace a = proto::val::ABORT_CODE;
    LinkAppStage st;
    if (!m)
        return st;
    SvcStageView v = m->stage_view();
    st.opening = v.opening;
    st.open = v.open;
    st.ending = v.ending;
    st.asked = v.asked;
    st.have = (uint32_t)std::min<uint64_t>(v.have, UINT32_MAX);
    st.room = kSvcStageQueueMax - std::min(v.queued, kSvcStageQueueMax);
    if (v.fault != SvcStageErr::Ok)
        st.abort = v.fault == SvcStageErr::NoCard     ? (int)a::noCard
                   : v.fault == SvcStageErr::Offset   ? (int)a::offsetMismatch
                   : v.fault == SvcStageErr::CardFull ? (int)a::noSpace
                   : v.fault == SvcStageErr::Busy     ? (int)a::busy
                                                      : (int)a::writeError;
    st.stage = v.seq;
    if (v.err != SvcStageErr::Ok)
        st.code = stage_code(v.err);
    else if (v.sig != SvcSig::Ok)
        st.code = sig_code(v.sig);
    st.text = v.word;
    return st;
}

std::vector<LinkAppState> SvcLink::app_states()
{
    namespace r = proto::val::APP_RESULT;
    std::vector<LinkAppState> out;
    if (!m)
        return out;
    for (const SvcStageResult& x : m->take_stage_results()) {
        LinkAppState s;
        s.id = x.id;
        s.version = x.version;
        s.stage = x.stage;
        s.text = x.word;
        s.state = x.end == SvcStageEnd::Installed  ? r::installed
                  : x.end == SvcStageEnd::Declined ? r::declined
                  : x.end == SvcStageEnd::Refused  ? r::refused
                                                   : r::updatePending;
        out.push_back(std::move(s));
    }
    return out;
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
        x.redirected = m->redirected(b.id);
        x.open = l.status == SvcLoginStatus::Pending;
        x.result = l.status == SvcLoginStatus::Done                              ? r::done
                   : l.status == SvcLoginStatus::Failed && l.reason == "expired" ? r::expired
                   : l.status == SvcLoginStatus::Failed                          ? r::failed
                                                                                 : r::cancelled;
        if (x.result == r::failed)
            x.reason = l.reason;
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
        SvcInfo i = m->info(b.id);
        s.signed_in = i.signed_in;
        s.account = i.account;
        s.counted = i.counted;
        s.downloads = i.downloads;
        out.push_back(std::move(s));
    }
    return out;
}

}
