#include "server.h"

#include <algorithm>
#include <cstdio>
#include <sys/epoll.h>

#include "../core/log.h"
#include "../ui/app.h"

namespace fd {

LinkServer::~LinkServer()
{
    std::vector<std::unique_ptr<Peer>> peers;
    peers.swap(peers_);
    for (auto& p : peers) {
        if (ep_ >= 0 && !p->s->closed())
            epoll_ctl(ep_, EPOLL_CTL_DEL, p->fd, nullptr);
        p->s->on_close(nullptr);
    }
}

void LinkServer::unwatch(int fd)
{
    if (ep_ >= 0 && fd >= 0)
        epoll_ctl(ep_, EPOLL_CTL_DEL, fd, nullptr);
    gone_.push_back(fd);
    for (auto& p : peers_)
        if (p && p->fd == fd)
            p->events = 0;
}

void LinkServer::watch(Peer& p)
{
    if (ep_ < 0 || !p.s || p.s->closed())
        return;
    int want = EPOLLIN | (p.s->want_write() ? (int)EPOLLOUT : 0);
    if (p.events == want)
        return;
    epoll_event e{};
    e.events = (uint32_t)want;
    e.data.fd = p.fd;
    epoll_ctl(ep_, p.events ? EPOLL_CTL_MOD : EPOLL_CTL_ADD, p.fd, &e);
    p.events = want;
}

void LinkServer::open(int fd, const std::string& device, bool refused, int64_t now)
{
    auto p = std::make_unique<Peer>();
    p->device = device;
    p->refused = refused;
    p->gen = ++gen_;
    p->fd = fd;
    hello_.lib_rev = lib_rev();
    refresh(now, false, false);
    hello_.settings_rev = settings_rev_;
    p->s = std::make_unique<LinkSession>(fd, hello_, this, now);
    p->s->on_close([this](int f) { unwatch(f); });
    log_info("funeos: companion session %u from %s%s\n", p->gen, device.c_str(), refused ? ", refused" : "");
    if (refused) {
        p->s->bye(proto::val::BYE_REASON::refused, now);
    } else {
        for (auto& o : peers_)
            if (!o->refused && !o->s->closed())
                o->s->bye(proto::val::BYE_REASON::replaced, now);
    }
    peers_.push_back(std::move(p));
    poll(now);
}

void LinkServer::end(const std::string& device, const std::string& why)
{
    for (auto& p : peers_)
        if ((device.empty() || p->device == device) && !p->s->closed())
            p->s->close(why);
}

void LinkServer::bye(uint8_t reason, int64_t now)
{
    for (auto& p : peers_)
        if (!p->s->closed())
            p->s->bye(reason, now);
    poll(now);
}

bool LinkServer::owns(int fd) const
{
    for (auto& p : peers_)
        if (p->fd == fd && !p->s->closed())
            return true;
    return std::find(gone_.begin(), gone_.end(), fd) != gone_.end();
}

bool LinkServer::connected() const
{
    for (auto& p : peers_)
        if (p->hello && !p->refused && p->s->open())
            return true;
    return false;
}

uint32_t LinkServer::lib_rev()
{
    const Snapshot* s = app_.link_library();
    if (s != lib_) {
        lib_ = s;
        lib_rev_++;
    }
    return lib_rev_;
}

void LinkServer::tick(Peer& p, int64_t now)
{
    ticking_ = &p;
    int ms = p.s->tick(now);
    ticking_ = nullptr;
    watch(p);
    if (ms >= 0 && (next_at_ < 0 || now + ms < next_at_))
        next_at_ = now + ms;
}

void LinkServer::state(Peer& p, int64_t now)
{
    LinkSig sig = app_.link_sig(now);
    bool moved = sig.position != seen_;
    seen_ = sig.position;
    bool due = sent_at_ < 0 || !sig.same(sent_);
    if (!due && sig.playing) {
        int64_t expect = sent_.position + (sent_.playing ? now - sent_at_ : 0);
        due = now - sent_at_ >= proto::stateIntervalMs || (moved && std::llabs(sig.position - expect) > 2000);
    }
    if (!due && !sig.playing && sent_.position != sig.position)
        due = true;
    if (!due)
        return;
    LinkWriter w;
    app_.link_state(w, lib_rev(), now);
    if (!p.s->push(proto::msg::STATE, w, now))
        return;
    sent_ = sig;
    sent_at_ = now;
    tick(p, now);
}

void LinkServer::poll(int64_t now)
{
    next_at_ = -1;
    gone_.clear();
    if (draft_wait_ && !app_.link_draft_open()) {
        draft_wait_ = false;
        refresh(now, true, true);
    } else if (connected()) {
        refresh(now, false, false);
    }
    for (auto& p : peers_) {
        if (p->s->closed())
            continue;
        tick(*p, now);
        if (p->hello && !p->refused && p->s->open()) {
            state(*p, now);
            settings(*p, now);
        }
    }
    for (auto it = peers_.begin(); it != peers_.end();) {
        if ((*it)->s->closed()) {
            log_info("funeos: companion session %u closed: %s\n", (*it)->gen, (*it)->s->why().c_str());
            it = peers_.erase(it);
        } else {
            ++it;
        }
    }
    if (connected() && sent_.playing && sent_at_ >= 0) {
        int64_t t = sent_at_ + proto::stateIntervalMs;
        if (next_at_ < 0 || t < next_at_)
            next_at_ = t;
    }
}

void LinkServer::command(LinkCommand& c, int64_t now)
{
    Peer* p = ticking_;
    if (!p)
        return;
    namespace m = proto::msg;
    if (c.type == m::HELLO) {
        p->hello = true;
        sent_at_ = -1;
        log_info("funeos: companion session %u hello, app %s\n", p->gen, c.body.str("appVersion").c_str());
        if (!p->refused && !app_.link_hello(p->device, now)) {
            p->refused = true;
            p->s->bye(proto::val::BYE_REASON::refused, now);
        }
        return;
    }
    if (c.type == m::SET || c.type == m::DRAFT || c.type == m::EQ_SET) {
        settings_command(*p, c, now);
        return;
    }
    if (c.type != m::TRANSPORT && c.type != m::VOLUME)
        return;
    uint8_t code = p->refused ? (uint8_t)proto::err::refused : app_.link_command(c, now);
    log_info("funeos: companion %s seq %u, %s\n", c.type == m::TRANSPORT ? "TRANSPORT" : "VOLUME", c.seq,
             code ? "refused" : "ok");
    if (!code)
        p->s->reply(c, LinkWriter(), now);
    else
        p->s->fail(c, code, code == proto::err::badValue ? "bad value" : "refused", now);
}

void LinkServer::refresh(int64_t now, bool settings_due, bool schema_due)
{
    if (feature(proto::feature::settings)) {
        uint32_t pr = app_.link_prefs_rev();
        bool changed = !prefs_fresh_ || pr != prefs_seen_;
        prefs_fresh_ = true;
        prefs_seen_ = pr;
        if (changed || settings_due) {
            std::string text = app_.link_settings(now);
            if (settings_due || text != settings_text_ || settings_rev_ == 0) {
                settings_text_ = text;
                settings_rev_++;
            }
        }
        if (changed || schema_due || schema_at_ < 0 || now - schema_at_ >= 1000) {
            schema_at_ = now;
            std::vector<LinkPivot> pivots = app_.link_schema(now);
            std::string sig;
            for (const LinkPivot& pv : pivots) {
                sig += pv.name + '\n';
                for (const LinkWriter& w : pv.rows)
                    sig.append((const char*)w.data().data(), w.size()).push_back('\n');
            }
            if (sig != schema_sig_ || schema_rev_ == 0) {
                schema_sig_ = std::move(sig);
                schema_ = std::move(pivots);
                schema_rev_++;
            }
        }
    }
    if (feature(proto::feature::eq)) {
        uint32_t er = app_.link_eq_rev();
        if (eq_fresh_ && er == eq_seen_)
            return;
        eq_fresh_ = true;
        eq_seen_ = er;
        for (int o = 0; o < 2; o++) {
            eq_[o] = app_.link_eq(o);
            std::string sig = eq_[o].key + '\n';
            sig.append((const char*)eq_[o].ints.data().data(), eq_[o].ints.size());
            for (const auto& n : eq_[o].names)
                sig += '\n' + n.first + '\t' + n.second;
            eq_sig_[o] = std::move(sig);
        }
    }
}

void LinkServer::push_schema(Peer& p, int64_t now)
{
    namespace t = proto::tag::SCHEMA;
    size_t cap = (size_t)proto::maxPayload * proto::pageFillPct / 100;
    for (size_t pi = 0; pi < schema_.size(); pi++) {
        const std::vector<LinkWriter>& rows = schema_[pi].rows;
        auto page = [&](size_t at, size_t n) {
            LinkWriter w;
            w.str(t::pivot, schema_[pi].name).u32(t::offset, (uint32_t)at).u32(t::total, (uint32_t)rows.size());
            w.flag(t::more, at + n < rows.size());
            for (size_t i = at; i < at + n; i++)
                w.rec(t::row, rows[i]);
            w.u32(t::rev, schema_rev_).u8(t::pivotIndex, (uint8_t)pi).u8(t::pivotCount, (uint8_t)schema_.size());
            p.s->push(proto::msg::SCHEMA, w, now);
        };
        size_t fixed = schema_[pi].name.size() + 48, at = 0, used = 0, n = 0;
        for (size_t i = 0; i < rows.size(); i++) {
            if (n > 0 && fixed + used + 3 + rows[i].size() > cap) {
                page(at, n);
                at = i;
                used = n = 0;
            }
            used += 3 + rows[i].size();
            n++;
        }
        page(at, n);
    }
}

void LinkServer::push_eq(Peer& p, int o, int64_t now)
{
    namespace t = proto::tag::EQ;
    namespace e = proto::tag::EqName;
    const LinkEq& q = eq_[o];
    size_t cap = (size_t)proto::maxPayload * proto::pageFillPct / 100;
    size_t fixed = q.key.size() + q.ints.size() + 48, at = 0, used = 0;
    auto page = [&](size_t from, size_t to) {
        LinkWriter w;
        w.u8(t::output, (uint8_t)o).str(t::key, q.key);
        for (size_t i = from; i < to; i++) {
            LinkWriter n;
            n.str(e::key, q.names[i].first).str(e::name, q.names[i].second);
            w.rec(t::profile, n);
        }
        w.rec(t::ints, q.ints).u32(t::offset, (uint32_t)from).u32(t::total, (uint32_t)q.names.size());
        w.flag(t::more, to < q.names.size());
        p.s->push(proto::msg::EQ, w, now);
    };
    for (size_t i = 0; i < q.names.size(); i++) {
        size_t sz = 9 + q.names[i].first.size() + q.names[i].second.size();
        if (i > at && fixed + used + sz > cap) {
            page(at, i);
            at = i;
            used = 0;
        }
        used += sz;
    }
    page(at, q.names.size());
    p.eq[o] = eq_sig_[o];
}

void LinkServer::settings(Peer& p, int64_t now)
{
    bool sent = false;
    if (feature(proto::feature::settings)) {
        if (p.schema != schema_rev_) {
            push_schema(p, now);
            p.schema = schema_rev_;
            sent = true;
        }
        if (p.settings != settings_rev_) {
            LinkWriter w;
            w.u32(proto::tag::SETTINGS::rev, settings_rev_).str(proto::tag::SETTINGS::text, settings_text_);
            p.s->push(proto::msg::SETTINGS, w, now);
            p.settings = settings_rev_;
            sent = true;
        }
    }
    if (feature(proto::feature::eq))
        for (int o = 0; o < 2; o++)
            if (p.eq[o] != eq_sig_[o]) {
                if (p.s->queued() > kLinkQueueBytes / 8) {
                    if (next_at_ < 0 || now + 50 < next_at_)
                        next_at_ = now + 50;
                    break;
                }
                push_eq(p, o, now);
                sent = true;
            }
    if (sent && !ticking_ && p.s->open())
        tick(p, now);
}

void LinkServer::settings_command(Peer& p, LinkCommand& c, int64_t now)
{
    namespace m = proto::msg;
    const char* name = c.type == m::SET ? "SET" : c.type == m::DRAFT ? "DRAFT" : "EQ_SET";
    std::vector<std::string> kept, refused;
    bool pending = false;
    uint8_t code = proto::err::refused;
    if (!p.refused && c.type == m::SET)
        code = c.body.has("text") ? app_.link_set(c.body.str("text"), kept, refused, now) : (uint8_t)proto::err::badValue;
    else if (!p.refused && c.type == m::DRAFT)
        code = app_.link_draft(c.body, pending, now);
    else if (!p.refused)
        code = app_.link_eq_set(c.body, now);
    refresh(now, false, c.type == m::DRAFT);
    if (!code && c.type == m::EQ_SET)
        push_eq(p, (int)c.body.u("output"), now);
    settings(p, now);
    if (pending)
        draft_wait_ = true;
    log_info("funeos: companion %s seq %u, %s\n", name, c.seq, code ? "refused" : pending ? "pending" : "ok");
    if (code) {
        p.s->fail(c, code, code == proto::err::badValue ? "bad value" : code == proto::err::busy ? "busy" : "refused", now,
                  refused);
        return;
    }
    LinkWriter w;
    if (c.type == m::SET) {
        w.u32(proto::tag::SET_reply::rev, settings_rev_);
        for (const std::string& k : kept)
            w.str(proto::tag::SET_reply::kept, k);
        for (const std::string& k : refused)
            w.str(proto::tag::SET_reply::refused, k);
    } else if (c.type == m::DRAFT) {
        w.u8(proto::tag::DRAFT_reply::status,
             pending ? proto::val::DRAFT_STATUS::pending : proto::val::DRAFT_STATUS::done);
    }
    p.s->reply(c, w, now);
}

}
