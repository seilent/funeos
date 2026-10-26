#include "view.h"

#include <cctype>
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

}
