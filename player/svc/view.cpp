#include "view.h"

#include <algorithm>
#include <cctype>
#include <iterator>
#include <set>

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
    for (const auto& e : svc.uids().all()) {
        if (have.count(e.second))
            continue;
        StreamRow r;
        r.id = e.second;
        r.name = upper(e.second);
        r.state = "not in firmware";
        m.rows.push_back(r);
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

uint32_t SvcStream::page_get(const std::string& id, const std::string& node, uint32_t offset, uint16_t count)
{
    return m && clock ? m->page_get(id, node, offset, count, clock()) : 0;
}

uint32_t SvcStream::search(const std::string& id, const std::string& query, uint32_t offset, uint16_t count)
{
    return m && clock ? m->search(id, query, offset, count, clock()) : 0;
}

void SvcStream::login_start(const std::string& id)
{
    if (m && clock)
        m->login_start(id, clock());
}

void SvcStream::login_cancel(const std::string& id)
{
    if (m && clock)
        m->login_cancel(id, clock());
}

void SvcStream::logout(const std::string& id)
{
    if (m && clock)
        m->logout(id, clock());
}

void SvcStream::set_pref(const std::string& id, const std::string& key, const std::string& value)
{
    std::map<std::string, std::string>& p = prefs[id];
    p[key] = value;
    prefs_rev++;
    if (m)
        m->set_prefs(id, std::vector<std::pair<std::string, std::string>>(p.begin(), p.end()));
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
                sh.pivots.push_back({p.node, p.label});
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
        v.pivots = sh.pivots;
        v.settings = sh.settings;
        auto pit = send.prefs.find(id);
        for (SvcSettingView& sv : v.settings) {
            if (pit == send.prefs.end())
                break;
            auto k = pit->second.find(sv.key);
            if (k == pit->second.end())
                continue;
            auto c = std::find(sv.choices.begin(), sv.choices.end(), k->second);
            if (c != sv.choices.end())
                sv.value = (int)(c - sv.choices.begin());
        }
        out.push_back(std::move(v));
    }
    return out;
}

}
