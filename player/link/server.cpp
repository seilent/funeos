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
    for (auto& p : peers_) {
        if (p->s->closed())
            continue;
        tick(*p, now);
        if (p->hello && !p->refused && p->s->open())
            state(*p, now);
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

}
