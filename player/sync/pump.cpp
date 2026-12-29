#include "pump.h"

#include <algorithm>
#include <arpa/inet.h>
#include <cerrno>
#include <climits>
#include <cstdio>
#include <cstring>
#include <net/if.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/ioctl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <unistd.h>

#include "../core/clock.h"
#include "../core/logevent.h"
#include "../lib/util.h"
#include "../link/webauth.h"
#include "group.h"

namespace fd {

namespace {

constexpr uint64_t kTagWake = 0, kTagTcp = 1, kTagUdp = 2;
constexpr int kSyncNice = 10;
constexpr size_t kReadStep = 16384;

bool again() { return errno == EAGAIN || errno == EWOULDBLOCK; }

bool ip_of(const std::string& text, uint32_t& ip)
{
    in_addr a{};
    char b[INET_ADDRSTRLEN] = {};
    if (inet_pton(AF_INET, text.c_str(), &a) != 1 || !inet_ntop(AF_INET, &a, b, sizeof b) || text != b)
        return false;
    ip = ntohl(a.s_addr);
    return true;
}

std::string ip_text(const sockaddr_in& a)
{
    char b[INET_ADDRSTRLEN] = {};
    return a.sin_family == AF_INET && inet_ntop(AF_INET, &a.sin_addr, b, sizeof b) ? b : "";
}

bool bind_to(int s, const std::string& ip, const std::string& dev, int port)
{
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)port);
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    if (!ip.empty() && inet_pton(AF_INET, ip.c_str(), &a.sin_addr) != 1) {
        errno = EINVAL;
        return false;
    }
    return (dev.empty() ||
            setsockopt(s, SOL_SOCKET, SO_BINDTODEVICE, dev.c_str(), (socklen_t)(dev.size() + 1)) == 0) &&
           bind(s, (sockaddr*)&a, sizeof a) == 0;
}

bool tcp_form(int s)
{
    int on = 1, buf = kSyncSockBuf;
    return setsockopt(s, IPPROTO_TCP, TCP_NODELAY, &on, sizeof on) == 0 &&
           setsockopt(s, SOL_SOCKET, SO_SNDBUF, &buf, sizeof buf) == 0 &&
           setsockopt(s, SOL_SOCKET, SO_RCVBUF, &buf, sizeof buf) == 0;
}

std::string hello_head(uint8_t kind, size_t len)
{
    std::string h = kSyncHello;
    h.push_back((char)kind);
    h.push_back((char)(len & 0xff));
    h.push_back((char)(len >> 8));
    return h;
}

bool same_key(const WebKey& a, const WebKey& b) { return web_same(a.data(), b.data(), a.size()); }

}

SyncSockets sync_open(const SyncServe& s, int port)
{
    SyncSockets o;
    auto bad = [&o] {
        o.error = errno ? errno : EINVAL;
        for (int* f : {&o.tcp, &o.udp})
            if (*f >= 0) {
                ::close(*f);
                *f = -1;
            }
        return o;
    };
    errno = 0;
    if (s.dev.empty() || s.dev.size() >= IFNAMSIZ)
        return bad();
    int on = 1;
    o.tcp = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (o.tcp < 0 || setsockopt(o.tcp, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on) != 0 ||
        !bind_to(o.tcp, s.ip, s.dev, port) || listen(o.tcp, 8) != 0)
        return bad();
    o.udp = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (o.udp < 0 || setsockopt(o.udp, SOL_SOCKET, SO_BROADCAST, &on, sizeof on) != 0 ||
        !bind_to(o.udp, "", s.dev, port))
        return bad();
    ifreq r{};
    memcpy(r.ifr_name, s.dev.c_str(), s.dev.size());
    if (ioctl(o.udp, SIOCGIFNETMASK, &r) != 0)
        return bad();
    sockaddr_in m{};
    memcpy(&m, &r.ifr_netmask, sizeof m);
    o.mask = ntohl(m.sin_addr.s_addr);
    return o;
}

bool sync_near_ip(const std::string& ip, const std::string& own, uint32_t mask)
{
    uint32_t a = 0, b = 0;
    if (!mask || !ip_of(ip, a) || !ip_of(own, b) || a == b || (a & mask) != (b & mask))
        return false;
    return !~mask || ((a & ~mask) != 0 && (a & ~mask) != ~mask) || !(~mask & ~1u);
}

SyncPump::SyncPump(SyncPumpOptions o) : o_(std::move(o)), keys_(o_.dir)
{
    if (!o_.open)
        o_.open = sync_open;
}

SyncPump::~SyncPump() { stop(); }

bool SyncPump::start(std::string& err)
{
    if (th_.joinable())
        return true;
    ep_ = epoll_create1(EPOLL_CLOEXEC);
    wake_ = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    epoll_event e{};
    e.events = EPOLLIN;
    e.data.u64 = kTagWake;
    if (ep_ < 0 || wake_ < 0 || epoll_ctl(ep_, EPOLL_CTL_ADD, wake_, &e) != 0) {
        err = strerror(errno);
        for (int* f : {&ep_, &wake_})
            if (*f >= 0) {
                ::close(*f);
                *f = -1;
            }
        return false;
    }
    quit_ = false;
    th_ = std::thread([this] { loop(); });
    pthread_setname_np(th_.native_handle(), "fd-sync");
    return true;
}

void SyncPump::stop()
{
    if (!th_.joinable())
        return;
    {
        std::lock_guard<std::mutex> l(mu_);
        quit_ = true;
    }
    poke();
    th_.join();
    ::close(ep_);
    ::close(wake_);
    ep_ = wake_ = -1;
}

void SyncPump::poke()
{
    uint64_t one = 1;
    ssize_t r = write(wake_, &one, sizeof one);
    (void)r;
}

void SyncPump::post(Cmd c)
{
    {
        std::lock_guard<std::mutex> l(mu_);
        cmds_.push_back(std::move(c));
    }
    poke();
}

void SyncPump::serve(const SyncServe& s)
{
    Cmd c;
    c.serve = s;
    post(std::move(c));
}

void SyncPump::put(const SyncPeer& p)
{
    Cmd c;
    c.type = Cmd::Put;
    c.peer = p;
    post(std::move(c));
}

void SyncPump::drop(const WebKey& key)
{
    Cmd c;
    c.type = Cmd::Drop;
    c.peer.key = key;
    post(std::move(c));
}

bool SyncPump::send(uint64_t link, const std::vector<uint8_t>& frame)
{
    Cmd c;
    c.type = Cmd::Send;
    c.link = link;
    c.data.reserve(frame.size() + 1);
    c.data.push_back((char)SyncPlain::Frame);
    c.data.append((const char*)frame.data(), frame.size());
    if (c.data.size() > kSyncRecordMax)
        return false;
    {
        std::lock_guard<std::mutex> l(mu_);
        auto it = queued_.find(link);
        if (it == queued_.end() || it->second + c.data.size() > kSyncQueueMax)
            return false;
        it->second += c.data.size();
        cmds_.push_back(std::move(c));
    }
    poke();
    return true;
}

void SyncPump::close(uint64_t link, SyncBye why)
{
    Cmd c;
    c.type = Cmd::Close;
    c.link = link;
    c.why = why;
    post(std::move(c));
}

void SyncPump::pair(const std::string& ip)
{
    Cmd c;
    c.type = Cmd::Pair;
    c.data = ip;
    post(std::move(c));
}

void SyncPump::remake()
{
    Cmd c;
    c.type = Cmd::Remake;
    post(std::move(c));
}

void SyncPump::pair_answer(bool ok, uint64_t id, uint32_t digits, const SyncBox& mine, bool busy)
{
    Cmd c;
    c.type = Cmd::Answer;
    c.ok = ok;
    c.link = id;
    c.digits = digits;
    c.box = mine;
    c.busy = busy;
    post(std::move(c));
}

size_t SyncPump::queued(uint64_t link) const
{
    std::lock_guard<std::mutex> l(mu_);
    auto it = queued_.find(link);
    return it == queued_.end() ? 0 : it->second;
}

void SyncPump::take(std::vector<SyncEvent>& out)
{
    out.clear();
    bool was;
    {
        std::lock_guard<std::mutex> l(mu_);
        out.swap(events_);
        was = waiting_ > kSyncQueueMax;
        waiting_ = 0;
    }
    if (was)
        poke();
}

SyncPumpState SyncPump::state() const
{
    std::lock_guard<std::mutex> l(mu_);
    return state_;
}

void SyncPump::tell(SyncEvent e)
{
    bool first;
    {
        std::lock_guard<std::mutex> l(mu_);
        first = events_.empty();
        if (e.what == SyncNote::Frame)
            waiting_ += e.frame.body.size() + sizeof e;
        else if (e.what == SyncNote::Near || e.what == SyncNote::Net || e.what == SyncNote::Keys)
            for (const SyncEvent& x : events_)
                if (x.what == e.what)
                    return;
        events_.push_back(std::move(e));
    }
    if (first && o_.wake)
        o_.wake();
}

bool SyncPump::full() const
{
    std::lock_guard<std::mutex> l(mu_);
    return waiting_ > kSyncQueueMax;
}

void SyncPump::show()
{
    SyncPumpState n;
    n.ready = loaded_ && keys_.ready();
    n.serving = socks_.tcp >= 0;
    n.keys = keys_.why();
    n.net = net_;
    n.key = keys_.key();
    n.peers = keys_.peers();
    for (SyncPeer& p : n.peers)
        std::string().swap(p.box);
    n.near = near_;
    std::lock_guard<std::mutex> l(mu_);
    std::swap(state_, n);
}

SyncPump::Conn* SyncPump::find(uint64_t id)
{
    for (auto& c : conns_)
        if (c->id == id && !c->dead)
            return c.get();
    return nullptr;
}

void SyncPump::arm(int fd, uint64_t tag, uint32_t ev, uint32_t& have)
{
    if (fd < 0 || ev == have)
        return;
    epoll_event e{};
    e.events = ev;
    e.data.u64 = tag;
    int op = !have ? EPOLL_CTL_ADD : !ev ? EPOLL_CTL_DEL : EPOLL_CTL_MOD;
    if (epoll_ctl(ep_, op, fd, &e) == 0)
        have = ev;
    else if (errno != epoll_err_) {
        epoll_err_ = errno;
        fprintf(stderr, "funeos: sync epoll: %s\n", strerror(errno));
    }
}

void SyncPump::arm(Conn& c)
{
    uint32_t ev = 0;
    if (c.st == St::Dial)
        ev = EPOLLOUT;
    else {
        if (c.st != St::Up || !full())
            ev |= EPOLLIN;
        if (c.sent < c.tx.size())
            ev |= EPOLLOUT;
    }
    arm(c.fd, c.id, ev, c.ev);
}

void SyncPump::loop()
{
    setpriority(PRIO_PROCESS, (id_t)self_tid(), kSyncNice);
    epoll_event evs[16];
    for (;;) {
        int64_t now = clock_ms(CLOCK_MONOTONIC);
        bool end;
        {
            std::lock_guard<std::mutex> l(mu_);
            end = quit_;
        }
        commands(now);
        if (end) {
            if (o_.work)
                o_.work(now);
            commands(now);
            break;
        }
        timers(now);
        if (o_.work)
            o_.work(now);
        for (auto& c : conns_)
            if (!c->dead)
                arm(*c);
        conns_.erase(std::remove_if(conns_.begin(), conns_.end(),
                                    [](const std::unique_ptr<Conn>& c) { return c->dead; }),
                     conns_.end());
        int n = epoll_wait(ep_, evs, 16, wait_ms(now, clock_ms(CLOCK_MONOTONIC)));
        now = clock_ms(CLOCK_MONOTONIC);
        for (int i = 0; i < n; i++) {
            uint64_t t = evs[i].data.u64;
            if (t == kTagWake) {
                uint64_t v;
                ssize_t r = read(wake_, &v, sizeof v);
                (void)r;
            } else if (t == kTagTcp) {
                accept_all(now);
            } else if (t == kTagUdp) {
                packets(now);
            } else if (Conn* c = find(t)) {
                on_conn(*c, evs[i].events, now);
            }
        }
    }
    close_all(SyncBye::End, clock_ms(CLOCK_MONOTONIC));
    close_sockets();
    conns_.clear();
    serve_ = SyncServe();
    near_.clear();
    rests_.clear();
    show();
}

void SyncPump::commands(int64_t now)
{
    std::deque<Cmd> cmds;
    {
        std::lock_guard<std::mutex> l(mu_);
        cmds.swap(cmds_);
    }
    for (Cmd& c : cmds) {
        switch (c.type) {
        case Cmd::Serve:
            serve_now(c.serve, now);
            break;
        case Cmd::Put: {
            SyncPeer p = c.peer;
            if (const SyncPeer* was = keys_.peer(p.key)) {
                p = *was;
                p.unit = c.peer.unit;
                p.name = c.peer.name;
                p.board = c.peer.board;
            }
            if (!keys_.put(p))
                fprintf(stderr, "funeos: sync player %s not stored\n", SyncKeys::ctr_name(p.key).c_str());
            members();
            break;
        }
        case Cmd::Drop: {
            WebKey key = c.peer.key;
            if (!keys_.drop(key)) {
                fprintf(stderr, "funeos: sync player %s not removed\n", SyncKeys::ctr_name(key).c_str());
                SyncEvent e;
                e.what = SyncNote::Keys;
                tell(e);
                show();
                break;
            }
            for (auto& x : conns_)
                if (!x->dead && x->st != St::Closing && same_key(x->key, key))
                    bye(*x, SyncBye::Left, now);
            members();
            break;
        }
        case Cmd::Send:
            if (Conn* x = find(c.link))
                if (x->st == St::Up) {
                    x->plain.push_back(std::move(c.data));
                    flush(*x, now);
                }
            break;
        case Cmd::Close:
            if (Conn* x = find(c.link))
                if (x->st == St::Up)
                    bye(*x, c.why, now);
            break;
        case Cmd::Pair:
            pair_now(c.data, now);
            break;
        case Cmd::Answer:
            pair_said(c, now);
            break;
        case Cmd::Remake:
            if (!keys_.remake())
                fprintf(stderr, "funeos: sync store: %s\n", keys_.why().c_str());
            members();
            break;
        }
    }
}

void SyncPump::load()
{
    if (!keys_.load())
        fprintf(stderr, "funeos: sync store: %s\n", keys_.why().c_str());
    loaded_ = true;
    members();
}

void SyncPump::members()
{
    std::vector<WebKey> v;
    for (const SyncPeer& p : keys_.peers())
        v.push_back(p.key);
    if (keys_.ready() && v != member_keys_) {
        member_keys_ = v;
        if (!beacons_.members(v)) {
            fprintf(stderr, "funeos: sync discovery keys not made\n");
            member_keys_.clear();
        }
    }
    for (SyncNear& n : near_)
        n.member = n.member && keys_.peer(n.key);
    SyncEvent e;
    e.what = SyncNote::Keys;
    tell(e);
    show();
}

void SyncPump::serve_now(const SyncServe& s, int64_t now)
{
    bool moved = s.on != serve_.on || s.ip != serve_.ip || s.dev != serve_.dev || s.grouped != serve_.grouped ||
                 s.group != serve_.group;
    bool seen = s.visible != serve_.visible;
    if (moved && serve_.on) {
        close_all(SyncBye::End, now);
        close_sockets();
        near_.clear();
        rests_.clear();
    }
    if (pair_ && serve_.page && !s.page)
        pair_over(SyncPairEnd::Lost, !pair_->pressed(), now);
    serve_ = s;
    if (moved) {
        net_.clear();
        bad_net_ = false;
        bind_from_ = bind_at_ = -1;
        since_ = now;
        in_ = SyncTries();
        out_ = SyncTries();
        if (s.on)
            bind_at_ = now;
        show();
    }
    if ((s.on || s.open) && (!loaded_ || (moved && !keys_.ready() && keys_.why() != kSyncNewer)))
        load();
    if (moved || seen)
        beacon_at_ = now;
}

void SyncPump::open_now(int64_t now)
{
    if (!serve_.on || socks_.tcp >= 0 || bad_net_ || !keys_.ready() || serve_.ip.empty() || now < bind_at_)
        return;
    socks_ = o_.open(serve_, o_.port);
    if (socks_.tcp < 0) {
        if (bind_from_ < 0)
            bind_from_ = now;
        bind_at_ = now + kSyncBindStepMs;
        if (now - bind_from_ < kSyncBindMs)
            return;
        bad_net_ = true;
        net_ = socks_.error == EADDRINUSE ? "port " + std::to_string(o_.port) + " busy" : strerror(socks_.error);
        fprintf(stderr, "funeos: sync port %d on %s %s not opened in %lld ms: %s\n", o_.port, serve_.ip.c_str(),
                serve_.dev.c_str(), (long long)kSyncBindMs, strerror(socks_.error));
    } else {
        tcp_ev_ = udp_ev_ = 0;
        tcp_at_ = udp_at_ = -1;
        since_ = beacon_at_ = now;
        log_event("funeos: sync on %s:%d %s\n", serve_.ip.c_str(), o_.port, serve_.dev.c_str());
        arm(socks_.tcp, kTagTcp, EPOLLIN, tcp_ev_);
        arm(socks_.udp, kTagUdp, EPOLLIN, udp_ev_);
    }
    SyncEvent e;
    e.what = SyncNote::Net;
    tell(e);
    show();
}

void SyncPump::close_sockets()
{
    for (int* f : {&socks_.tcp, &socks_.udp})
        if (*f >= 0) {
            ::close(*f);
            *f = -1;
        }
    tcp_ev_ = udp_ev_ = 0;
}

void SyncPump::close_all(SyncBye why, int64_t now)
{
    if (pair_)
        pair_over(SyncPairEnd::Lost, !pair_->pressed(), now);
    for (auto& c : conns_) {
        if (c->dead)
            continue;
        c->plain.clear();
        if (c->st == St::Up)
            bye(*c, why, now);
        if (!c->dead)
            drop(*c, "");
    }
}

void SyncPump::drop(Conn& c, const std::string& why, bool told, SyncBye bye)
{
    if (c.dead)
        return;
    c.dead = true;
    if (c.fd >= 0)
        ::close(c.fd);
    c.fd = -1;
    {
        std::lock_guard<std::mutex> l(mu_);
        queued_.erase(c.id);
    }
    if (!c.proven || c.st == St::Closing)
        return;
    SyncEvent e;
    e.what = SyncNote::Down;
    e.link = c.id;
    e.key = c.key;
    e.ip = c.ip;
    e.text = why;
    e.told = told;
    e.bye = bye;
    log_event("funeos: sync session %s ended%s%s\n", c.ip.c_str(), why.empty() ? "" : ", ", why.c_str());
    tell(e);
}

void SyncPump::bye(Conn& c, SyncBye why, int64_t now)
{
    if (c.st != St::Up) {
        drop(c, "");
        return;
    }
    if (why == SyncBye::End)
        rest(c.key, "", now + kSyncRestMs);
    else
        c.plain.clear();
    c.plain.push_back({(char)SyncPlain::Bye, (char)why});
    bool was = c.proven;
    flush(c, now);
    if (c.dead)
        return;
    if (was) {
        SyncEvent e;
        e.what = SyncNote::Down;
        e.link = c.id;
        e.key = c.key;
        e.ip = c.ip;
        e.bye = why;
        tell(e);
    }
    std::lock_guard<std::mutex> l(mu_);
    queued_.erase(c.id);
    c.st = St::Closing;
    c.end_at = now + kSyncByeMs;
}

void SyncPump::accept_all(int64_t now)
{
    for (int i = 0; i < 16; i++) {
        sockaddr_in a{};
        socklen_t al = sizeof a;
        int s = accept4(socks_.tcp, (sockaddr*)&a, &al, SOCK_NONBLOCK | SOCK_CLOEXEC);
        if (s < 0 && (errno == EINTR || errno == ECONNABORTED))
            continue;
        if (s < 0) {
            if (again())
                return;
            if (errno != accept_err_) {
                accept_err_ = errno;
                fprintf(stderr, "funeos: sync accept: %s\n", strerror(errno));
            }
            break;
        }
        accept_err_ = 0;
        std::string ip = ip_text(a);
        size_t guests = 0, same = 0;
        for (const auto& c : conns_)
            if (!c->dead && !c->out && !c->proven) {
                guests++;
                same += c->ip == ip;
            }
        bool known = false;
        for (const SyncNear& n : near_)
            known = known || (n.member && n.ip == ip);
        for (const SyncPeer& p : keys_.peers())
            known = known || p.addr == ip;
        if (!sync_near_ip(ip, serve_.ip, socks_.mask) || guests >= (known ? kSyncGuests : kSyncGuests - 2) ||
            same >= kSyncGuestsPerIp ||
            !in_.take(ip, known, now, serve_.visible) || !tcp_form(s)) {
            ::close(s);
            continue;
        }
        auto c = std::make_unique<Conn>();
        c->id = next_++;
        c->fd = s;
        c->ip = ip;
        c->again = known;
        c->born = now;
        c->end_at = now + kSyncProveMs;
        conns_.push_back(std::move(c));
    }
    tcp_at_ = now + kSyncFloodMs;
    arm(socks_.tcp, kTagTcp, 0, tcp_ev_);
}

SyncPump::Conn* SyncPump::call(const std::string& ip, uint16_t port, int64_t now)
{
    int s = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    if (s < 0 || inet_pton(AF_INET, ip.c_str(), &a.sin_addr) != 1 || !tcp_form(s) ||
        !bind_to(s, serve_.ip, serve_.dev, 0) ||
        (connect(s, (sockaddr*)&a, sizeof a) != 0 && errno != EINPROGRESS)) {
        fprintf(stderr, "funeos: sync connect to %s: %s\n", ip.c_str(), strerror(errno));
        if (s >= 0)
            ::close(s);
        return nullptr;
    }
    auto c = std::make_unique<Conn>();
    c->id = next_++;
    c->fd = s;
    c->st = St::Dial;
    c->out = true;
    c->ip = ip;
    c->port = port;
    c->born = now;
    c->end_at = now + kSyncDialMs;
    conns_.push_back(std::move(c));
    return conns_.back().get();
}

bool SyncPump::dial(const SyncPeer& p, const std::string& ip, uint16_t port, bool second, int64_t now)
{
    if (!sync_near_ip(ip, serve_.ip, socks_.mask) || (!second && !out_.take(ip, true, now)))
        return false;
    Conn* c = call(ip, port, now);
    if (!c)
        return false;
    c->again = second;
    c->key = p.key;
    return true;
}

bool SyncPump::hello(Conn& c)
{
    WebKey e{};
    std::string payload, msg;
    c.hs = keys_.handshake(true, serve_.group);
    bool ok = c.hs && keys_.random(e.data(), e.size()) && keys_.payload(c.key, o_.time().wall, payload) &&
              c.hs->write1(c.key, e, payload, msg);
    link_wipe(e.data(), e.size());
    if (ok)
        c.tx = hello_head((uint8_t)SyncHi::Session, msg.size()) + msg;
    return ok;
}

bool SyncPump::fill(Conn& c, size_t want, int64_t now)
{
    uint8_t b[2048];
    while (c.in.size() < want) {
        ssize_t n = recv(c.fd, b, std::min(sizeof b, want - c.in.size()), 0);
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0 && again())
            return false;
        if (n <= 0) {
            drop(c, n < 0 ? strerror(errno) : "closed");
            return false;
        }
        c.in.append((const char*)b, (size_t)n);
        c.rx_at = now;
    }
    return true;
}

void SyncPump::say(Conn& c, SyncSaid code, const std::string& msg)
{
    c.tx += hello_head((uint8_t)code, msg.size()) + msg;
}

void SyncPump::greet(Conn& c, int64_t now)
{
    if (!fill(c, kSyncHelloHead, now))
        return;
    size_t len = (uint8_t)c.in[5] | (size_t)(uint8_t)c.in[6] << 8;
    if (memcmp(c.in.data(), kSyncHello, 3)) {
        drop(c, "");
        return;
    }
    int64_t wall = o_.time().wall;
    const SyncPending* pd = keys_.pending(wall);
    auto refuse = [&](SyncSaid code) {
        say(c, code, "");
        c.st = St::Closing;
        c.end_at = now + kSyncByeMs;
        flush(c, now);
    };
    if (c.in[3] != kSyncHello[3]) {
        refuse(c.in[3] > kSyncHello[3] ? SyncSaid::Newer : SyncSaid::Stranger);
        return;
    }
    bool box = c.again || pd;
    if (c.in[4] == (char)SyncHi::Pair) {
        WebKey commit{};
        if (len != commit.size()) {
            refuse(SyncSaid::Stranger);
            return;
        }
        if (!fill(c, kSyncHelloHead + len, now))
            return;
        if (!serve_.visible || pair_ || now < pair_shut_ || keys_.peers().size() + 1 >= kSyncMembers ||
            cool_.until(c.ip, now) || cool_.full(c.ip, now)) {
            refuse(SyncSaid::Busy);
            return;
        }
        std::string side, in = c.in.substr(kSyncHelloHead);
        c.in.clear();
        pair_ = std::make_unique<SyncPairing>(keys_);
        if (!pair_->called(me(), in, side)) {
            pair_.reset();
            refuse(SyncSaid::Busy);
            return;
        }
        pair_begin(c, true);
        c.st = St::Pair;
        c.end_at = std::min(c.end_at, now + kSyncShowMs);
        say(c, SyncSaid::Ok, side);
        flush(c, now);
        return;
    }
    if (c.in[4] != (char)SyncHi::Session || len < kSyncMsg1Bytes || len > (box ? kSyncMsg1Max : kSyncMsg1Bytes)) {
        refuse(SyncSaid::Stranger);
        return;
    }
    if (!fill(c, kSyncHelloHead + len, now))
        return;
    std::string msg = c.in.substr(kSyncHelloHead), payload;
    c.in.clear();
    WebKey rs{}, e{};
    c.hs = serve_.grouped ? keys_.handshake(false, serve_.group) : nullptr;
    if (c.hs && c.hs->read1(msg, rs, payload) && keys_.peer(rs)) {
        if (keys_.admit(rs, payload, wall, nullptr) != SyncAdmit::member) {
            refuse(SyncSaid::Again);
            return;
        }
    } else {
        SyncBox got;
        SyncGroupId group{};
        if (pd)
            group = pd->group;
        c.hs = pd && !owed_ && !pair_ ? keys_.handshake(false, group) : nullptr;
        auto good = [&](const SyncBox& b) {
            got = b;
            return box_good(b) == SyncPairEnd::None;
        };
        if (!c.hs || !c.hs->read1(msg, rs, payload) || keys_.peer(rs) ||
            keys_.admit(rs, payload, wall, good) != SyncAdmit::paired) {
            refuse(SyncSaid::Stranger);
            return;
        }
        SyncEvent e;
        e.what = SyncNote::Paired;
        e.key = rs;
        e.ip = c.ip;
        e.box = got;
        e.group = group;
        members();
        tell(e);
    }
    std::string back;
    bool ok = keys_.random(e.data(), e.size()) && c.hs->write2(e, "", back) && c.hs->split(c.seal, c.open);
    link_wipe(e.data(), e.size());
    if (!ok) {
        drop(c, "");
        return;
    }
    c.key = rs;
    say(c, SyncSaid::Ok, back);
    up(c, now);
}

void SyncPump::answered(Conn& c, int64_t now)
{
    if (!fill(c, kSyncHelloHead, now))
        return;
    size_t len = (uint8_t)c.in[5] | (size_t)(uint8_t)c.in[6] << 8;
    uint8_t code = (uint8_t)c.in[4];
    WebKey key = c.key;
    SyncEvent e;
    e.key = key;
    e.ip = c.ip;
    if (memcmp(c.in.data(), kSyncHello, 3)) {
        drop(c, "");
        return;
    }
    if (c.in[3] != kSyncHello[3] || code == (uint8_t)SyncSaid::Newer) {
        e.what = SyncNote::Newer;
        e.told = c.in[3] > kSyncHello[3];
        drop(c, "");
        rest(key, e.ip, now + kSyncRestMs);
        tell(e);
        return;
    }
    if (code == (uint8_t)SyncSaid::Stranger) {
        e.what = SyncNote::Stranger;
        drop(c, "");
        rest(key, e.ip, now + kSyncRestMs);
        tell(e);
        return;
    }
    if (code == (uint8_t)SyncSaid::Again) {
        uint16_t port = c.port;
        bool second = c.again;
        drop(c, "");
        const SyncPeer* p = keys_.peer(key);
        if (p && !second) {
            keys_.skip(key);
            if (dial(*p, e.ip, port, true, now))
                return;
        }
        rest(key, e.ip, now + kSyncRestMs);
        return;
    }
    if (code != (uint8_t)SyncSaid::Ok || len != kSyncMsg2Bytes) {
        drop(c, "");
        rest(key, e.ip, now + kSyncRestMs);
        return;
    }
    if (!fill(c, kSyncHelloHead + len, now))
        return;
    std::string payload;
    if (!c.hs->read2(c.in.substr(kSyncHelloHead), payload) || !payload.empty() || !c.hs->split(c.seal, c.open)) {
        drop(c, "");
        rest(key, e.ip, now + kSyncRestMs);
        return;
    }
    c.in.clear();
    up(c, now);
}

void SyncPump::up(Conn& c, int64_t now)
{
    c.hs.reset();
    c.reader = std::make_unique<SyncReader>(c.open);
    c.st = St::Up;
    c.rx_at = now;
    c.plain.push_back({(char)SyncPlain::Alive});
    flush(c, now);
}

void SyncPump::proven(Conn& c, int64_t now)
{
    c.proven = true;
    WebKey key = c.key, me = keys_.key();
    bool lower = memcmp(me.data(), key.data(), me.size()) < 0;
    for (auto& x : conns_) {
        Conn& o = *x;
        if (&o == &c || o.dead || o.st == St::Closing || !same_key(o.key, key))
            continue;
        if (o.out && o.st != St::Up) {
            drop(o, "");
        } else if (o.proven) {
            bool keep = o.out != c.out && o.out == lower && c.born - o.born < kSyncProveMs;
            if (keep) {
                c.proven = false;
                bye(c, SyncBye::Twice, now);
                return;
            }
            bye(o, SyncBye::Twice, now);
        }
    }
    if (const SyncPeer* was = keys_.peer(key)) {
        SyncPeer p = *was;
        int64_t wall = o_.time().wall;
        p.addr = c.ip;
        if (wall >= 0)
            p.seen = wall;
        if (!keys_.put(p))
            fprintf(stderr, "funeos: sync address of %s not stored\n", SyncKeys::ctr_name(key).c_str());
    }
    {
        std::lock_guard<std::mutex> l(mu_);
        queued_[c.id] = 0;
    }
    log_event("funeos: sync session with %s at %s\n", SyncKeys::ctr_name(key).c_str(), c.ip.c_str());
    show();
    SyncEvent e;
    e.what = SyncNote::Up;
    e.link = c.id;
    e.key = key;
    e.ip = c.ip;
    tell(e);
}

void SyncPump::plain(Conn& c, std::string& p, int64_t now)
{
    uint8_t kind = p.empty() ? 0xff : (uint8_t)p[0];
    if (kind > (uint8_t)SyncPlain::Bye || (kind == (uint8_t)SyncPlain::Alive && p.size() != 1) ||
        (kind == (uint8_t)SyncPlain::Bye && p.size() != 2)) {
        drop(c, "bad record");
        return;
    }
    c.rx_at = now;
    if (!c.proven) {
        proven(c, now);
        if (c.dead || c.st != St::Up)
            return;
    }
    if (kind == (uint8_t)SyncPlain::Bye) {
        uint8_t why = (uint8_t)p[1];
        bool good = why >= (uint8_t)SyncBye::End && why <= (uint8_t)SyncBye::Left;
        if (good && why != (uint8_t)SyncBye::Twice) {
            WebKey key = c.key;
            near_.erase(std::remove_if(near_.begin(), near_.end(),
                                       [&key](const SyncNear& n) { return n.member && same_key(n.key, key); }),
                        near_.end());
            rest(key, "", now + kSyncByeRestMs);
        }
        drop(c, good ? "" : "bad record", good, good ? (SyncBye)why : SyncBye::End);
        return;
    }
    if (kind == (uint8_t)SyncPlain::Frame) {
        LinkReader r;
        SyncEvent e;
        r.feed((const uint8_t*)p.data() + 1, p.size() - 1);
        if (r.next(e.frame) != 1 || r.pending()) {
            drop(c, "bad frame");
            return;
        }
        e.what = SyncNote::Frame;
        e.link = c.id;
        e.key = c.key;
        tell(std::move(e));
    }
}

void SyncPump::records(Conn& c, int64_t now)
{
    uint8_t b[kReadStep];
    for (int i = 0; i < kSyncReads && !c.dead && c.st == St::Up && !full(); i++) {
        ssize_t n = recv(c.fd, b, sizeof b, 0);
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0 && again())
            return;
        if (n <= 0) {
            drop(c, n < 0 ? strerror(errno) : "closed");
            return;
        }
        c.reader->feed(b, (size_t)n);
        std::string p;
        int r = 0;
        while (!c.dead && c.st == St::Up && (r = c.reader->next(p)) == 1)
            plain(c, p, now);
        if (!c.dead && r < 0)
            drop(c, c.reader->why());
    }
}

void SyncPump::flush(Conn& c, int64_t now)
{
    for (;;) {
        while (!c.plain.empty() && c.tx.size() - c.sent < kSyncSealAhead) {
            if (c.sent) {
                c.tx.erase(0, c.sent);
                c.sent = 0;
            }
            std::string p = std::move(c.plain.front());
            c.plain.pop_front();
            if (!sync_record(c.seal, p, c.tx)) {
                drop(c, "not sealed");
                return;
            }
            if (p[0] == (char)SyncPlain::Frame) {
                std::lock_guard<std::mutex> l(mu_);
                auto it = queued_.find(c.id);
                if (it != queued_.end())
                    it->second -= std::min(it->second, p.size());
            }
        }
        if (c.sent >= c.tx.size()) {
            c.tx.clear();
            c.sent = 0;
            return;
        }
        ssize_t n = ::send(c.fd, c.tx.data() + c.sent, c.tx.size() - c.sent, MSG_NOSIGNAL);
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0 && again())
            return;
        if (n < 0) {
            drop(c, strerror(errno));
            return;
        }
        c.sent += (size_t)n;
        c.tx_at = now;
    }
}

void SyncPump::on_conn(Conn& c, uint32_t ev, int64_t now)
{
    if (c.st == St::Dial) {
        int err = 0;
        socklen_t n = sizeof err;
        if (getsockopt(c.fd, SOL_SOCKET, SO_ERROR, &err, &n) != 0)
            err = errno;
        if (!err && !(ev & EPOLLOUT))
            return;
        if (c.pair) {
            std::string commit;
            if (err || !pair_ || !pair_->call(me(), commit)) {
                pair_over(SyncPairEnd::Lost, false, now);
                return;
            }
            c.tx = hello_head((uint8_t)SyncHi::Pair, commit.size()) + commit;
            c.st = St::Pair;
            c.end_at = now + kSyncProveMs;
            flush(c, now);
            return;
        }
        if (err || !hello(c)) {
            rest(c.key, c.ip, now + kSyncRestMs);
            drop(c, "");
            return;
        }
        c.st = St::Answer;
        c.end_at = now + kSyncProveMs;
        flush(c, now);
        return;
    }
    if (ev & EPOLLOUT)
        flush(c, now);
    if (c.dead || !(ev & (EPOLLIN | EPOLLHUP | EPOLLERR)))
        return;
    if (c.st == St::Hello)
        greet(c, now);
    else if (c.st == St::Answer)
        answered(c, now);
    else if (c.st == St::Up)
        records(c, now);
    else if (c.st == St::Pair)
        pair_read(c, now);
    else {
        char b[512];
        ssize_t n = recv(c.fd, b, sizeof b, 0);
        if (n == 0 || (n < 0 && !again() && errno != EINTR))
            drop(c, "");
    }
}

SyncPairMe SyncPump::me() const
{
    SyncPairMe m;
    m.name = serve_.name;
    m.board = serve_.board;
    m.grouped = serve_.grouped;
    m.group = serve_.group;
    return m;
}

SyncPairEnd SyncPump::box_good(const SyncBox& b) const
{
    SyncTime t;
    SyncGroup g;
    t.wall = b.wall;
    t.highest = b.highest;
    if (!sync_time_ok(t) || !b.unit || b.unit == serve_.unit || owed_ ||
        (!b.record.empty() && !sync_group_parse(b.record, g)))
        return SyncPairEnd::Failed;
    if (g.members.size() >= kSyncMembers && !g.live(keys_.key()))
        return SyncPairEnd::Full;
    return sync_clash(o_.time(), t) == SyncClash::None ? SyncPairEnd::None : SyncPairEnd::Clocks;
}

void SyncPump::pair_now(const std::string& ip, int64_t now)
{
    SyncPairEnd bad = SyncPairEnd::None;
    uint16_t port = (uint16_t)o_.port;
    if (pair_ && pair_in_ && pair_->step() == SyncPairStep::Answered)
        pair_over(SyncPairEnd::Busy, true, now);
    if (pair_)
        bad = SyncPairEnd::Busy;
    else if (keys_.peers().size() + 1 >= kSyncMembers)
        bad = SyncPairEnd::Full;
    else if (socks_.tcp < 0 || !keys_.ready() || owed_ || !sync_near_ip(ip, serve_.ip, socks_.mask))
        bad = SyncPairEnd::Failed;
    for (const SyncNear& n : near_)
        if (n.ip == ip)
            port = n.port;
    Conn* c = bad == SyncPairEnd::None ? call(ip, port, now) : nullptr;
    if (!c) {
        SyncEvent e;
        e.what = SyncNote::PairEnd;
        e.ip = ip;
        e.end = bad == SyncPairEnd::None ? SyncPairEnd::Lost : bad;
        tell(e);
        return;
    }
    pair_ = std::make_unique<SyncPairing>(keys_);
    pair_begin(*c, false);
}

void SyncPump::pair_begin(Conn& c, bool in)
{
    c.pair = true;
    pair_conn_ = c.id;
    pair_ip_ = c.ip;
    pair_in_ = in;
    pair_shown_ = false;
    pair_box_.clear();
}

void SyncPump::pair_over(SyncPairEnd why, bool say, int64_t now)
{
    if (!pair_)
        return;
    std::unique_ptr<SyncPairing> p = std::move(pair_);
    bool pressed = p->pressed(), early = pair_in_ && !pair_shown_;
    pair_box_.clear();
    p->end(why);
    owed_ = owed_ || p->owed();
    SyncEvent e;
    e.what = SyncNote::PairEnd;
    e.end = p->why() == SyncPairEnd::None ? why : p->why();
    e.text = p->them().name;
    if (e.end == SyncPairEnd::Clocks) {
        e.box.wall = their_time_.wall;
        e.box.highest = their_time_.highest;
    }
    e.ip = pair_ip_;
    if (pair_in_ && e.end != SyncPairEnd::OtherGroup && e.end != SyncPairEnd::Clocks &&
        e.end != SyncPairEnd::Busy && !(pressed && e.end == SyncPairEnd::Lost))
        cool_.fail(pair_ip_, now);
    if (early && e.end != SyncPairEnd::Busy && e.end != SyncPairEnd::OtherGroup) {
        pair_early_.erase(std::remove_if(pair_early_.begin(), pair_early_.end(),
                                         [now](int64_t t) { return now - t >= kSyncEarlyMs; }),
                          pair_early_.end());
        pair_early_.push_back(now);
        if (pair_early_.size() >= kSyncEarlyMax) {
            pair_early_.clear();
            pair_shut_ = now + kSyncCoolMs;
        }
    }
    if (Conn* c = find(pair_conn_)) {
        if (say && c->st == St::Pair) {
            c->tx += hello_head((uint8_t)SyncHi::No, 1) + std::string(1, (char)e.end);
            c->st = St::Closing;
            c->end_at = now + kSyncByeMs;
            flush(*c, now);
        } else {
            drop(*c, "");
        }
    }
    log_event("funeos: sync pairing with %s ended, reason %d\n", e.ip.c_str(), (int)e.end);
    if (!early || e.end == SyncPairEnd::OtherGroup)
        tell(e);
}

void SyncPump::pair_show(Conn& c, int64_t now)
{
    c.end_at = now + kSyncDigitsMs;
    pair_shown_ = true;
    SyncEvent e;
    e.what = SyncNote::Digits;
    e.ip = c.ip;
    e.text = pair_->them().name;
    e.digits = pair_->digits();
    e.link = c.id;
    e.told = c.out;
    tell(e);
}

void SyncPump::pair_settle(Conn& c, int64_t now)
{
    int64_t wall = o_.time().wall;
    if (!pair_->pressed() || !pair_->has_box())
        return;
    if (!pair_->settle(wall)) {
        pair_over(SyncPairEnd::Failed, true, now);
        return;
    }
    owed_ = owed_ || pair_->owed();
    SyncEvent e;
    e.what = SyncNote::Paired;
    e.key = pair_->theirs().key;
    e.ip = c.ip;
    e.text = pair_->them().name;
    e.box = pair_->theirs();
    e.group = pair_->group();
    pair_.reset();
    cool_.clear(c.ip);
    c.st = St::Closing;
    c.end_at = now + kSyncByeMs;
    log_event("funeos: sync paired with %s at %s\n", SyncKeys::ctr_name(e.key).c_str(), c.ip.c_str());
    members();
    tell(e);
}

bool SyncPump::pair_box(int64_t now)
{
    if (pair_box_.empty() || !pair_->pressed())
        return true;
    std::string in = std::move(pair_box_);
    pair_box_.clear();
    if (pair_->box(in, [this](const SyncBox& b) {
            their_time_.wall = b.wall;
            their_time_.highest = b.highest;
            return box_good(b);
        }))
        return true;
    pair_over(SyncPairEnd::Failed, true, now);
    return false;
}

void SyncPump::pair_said(const Cmd& a, int64_t now)
{
    const SyncPairEnd no = a.busy ? SyncPairEnd::Busy : SyncPairEnd::Cancelled;
    if (!a.ok && !a.link && pair_ && !pair_in_ && !pair_shown_) {
        pair_over(no, true, now);
        return;
    }
    Conn* c = pair_ && a.link == pair_conn_ ? find(pair_conn_) : nullptr;
    if (!c || (a.ok && a.digits != pair_->digits()))
        return;
    if (!a.ok) {
        pair_over(no, true, now);
        return;
    }
    std::string box;
    if (pair_->step() != SyncPairStep::Digits || pair_->pressed())
        return;
    if (!pair_->ok(a.box, c->ip, o_.time().wall, box)) {
        pair_over(SyncPairEnd::Failed, true, now);
        return;
    }
    c->tx += hello_head((uint8_t)SyncHi::Box, box.size()) + box;
    flush(*c, now);
    if (pair_ && !c->dead && pair_box(now))
        pair_settle(*c, now);
}

void SyncPump::pair_read(Conn& c, int64_t now)
{
    while (!c.dead && c.st == St::Pair && pair_ && fill(c, kSyncHelloHead, now)) {
        size_t len = (uint8_t)c.in[5] | (size_t)(uint8_t)c.in[6] << 8;
        uint8_t kind = (uint8_t)c.in[4];
        SyncPairStep step = pair_->step();
        size_t most = step == SyncPairStep::Digits && kind == (uint8_t)SyncHi::Box ? kSyncBoxMax
                      : step == SyncPairStep::Called && kind != (uint8_t)SyncSaid::Ok ? 0
                                                                                      : kSyncSideBytes;
        if (memcmp(c.in.data(), kSyncHello, 3) || len > most) {
            pair_over(SyncPairEnd::Failed, false, now);
            return;
        }
        if (c.in[3] != kSyncHello[3]) {
            pair_over(c.in[3] > kSyncHello[3] ? SyncPairEnd::Newer : SyncPairEnd::Older, false, now);
            return;
        }
        if (!fill(c, kSyncHelloHead + len, now))
            break;
        std::string in = c.in.substr(kSyncHelloHead), show;
        c.in.clear();
        if (step == SyncPairStep::Called) {
            if (kind != (uint8_t)SyncSaid::Ok) {
                pair_over(kind == (uint8_t)SyncSaid::Newer ? SyncPairEnd::Older : SyncPairEnd::Busy, false, now);
                return;
            }
            bool ok = pair_->answered(in, show);
            if (!show.empty())
                c.tx += hello_head((uint8_t)SyncHi::Show, show.size()) + show;
            if (!ok) {
                pair_over(SyncPairEnd::Failed, true, now);
                return;
            }
            pair_show(c, now);
            flush(c, now);
        } else if (kind == (uint8_t)SyncHi::No && len == 1) {
            uint8_t why = (uint8_t)in[0];
            pair_over(why == (uint8_t)SyncPairEnd::Lost || why == (uint8_t)SyncPairEnd::Late ||
                              why == (uint8_t)SyncPairEnd::Failed || why == (uint8_t)SyncPairEnd::OtherGroup ||
                              why == (uint8_t)SyncPairEnd::Clocks ||
                              why == (uint8_t)SyncPairEnd::Full || (why == (uint8_t)SyncPairEnd::Busy && !pair_in_)
                          ? (SyncPairEnd)why
                      : why == (uint8_t)SyncPairEnd::Busy ? SyncPairEnd::Lost
                                                          : SyncPairEnd::Refused,
                      false, now);
            return;
        } else if (step == SyncPairStep::Answered && kind == (uint8_t)SyncHi::Show) {
            if (!pair_->shown(in)) {
                pair_over(SyncPairEnd::Failed, true, now);
                return;
            }
            pair_show(c, now);
        } else if (step == SyncPairStep::Digits && kind == (uint8_t)SyncHi::Box) {
            if (in.empty() || !pair_box_.empty() || pair_->has_box()) {
                pair_over(SyncPairEnd::Failed, true, now);
                return;
            }
            pair_box_ = std::move(in);
            if (!pair_box(now))
                return;
            pair_settle(c, now);
        } else {
            pair_over(SyncPairEnd::Failed, false, now);
            return;
        }
    }
    if (c.dead && pair_ && pair_conn_ == c.id)
        pair_over(SyncPairEnd::Lost, false, now);
}

void SyncPump::packets(int64_t now)
{
    bool fresh = false;
    for (int i = 0; i < kSyncPackets; i++) {
        char b[256];
        sockaddr_in a{};
        socklen_t al = sizeof a;
        ssize_t n = recvfrom(socks_.udp, b, sizeof b, MSG_TRUNC, (sockaddr*)&a, &al);
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0)
            break;
        std::string ip = ip_text(a);
        SyncBeacon v;
        if ((size_t)n > sizeof b || !sync_near_ip(ip, serve_.ip, socks_.mask) ||
            !beacons_.parse(ip, serve_.ip, std::string(b, (size_t)n), v) || v.port < 1024)
            continue;
        SyncNear x;
        x.member = beacons_.match(ip, v, x.key);
        if (!x.member && !v.visible) {
            size_t had = near_.size();
            near_.erase(std::remove_if(near_.begin(), near_.end(),
                                       [&ip](const SyncNear& y) { return !y.member && y.ip == ip; }),
                        near_.end());
            fresh = fresh || near_.size() != had;
            continue;
        }
        x.ip = ip;
        x.port = v.port;
        x.visible = v.visible;
        x.name = v.name;
        x.board = v.board;
        x.first = x.at = now;
        SyncNear* at = nullptr;
        for (SyncNear& y : near_)
            if (y.ip == ip)
                at = &y;
        if (!at && near_.size() >= kSyncNearMax) {
            for (SyncNear& y : near_)
                if (!y.member && (!at || y.at < at->at))
                    at = &y;
            if (!at || (!x.member && now - at->at < kSyncNearMs))
                continue;
            *at = x;
            fresh = true;
            continue;
        }
        if (!at) {
            near_.push_back(x);
            fresh = true;
            continue;
        }
        bool same = at->member == x.member && at->visible == x.visible && at->name == x.name && at->board == x.board &&
                    at->port == x.port && at->key == x.key;
        if (at->member && !x.member)
            continue;
        x.first = at->first;
        *at = x;
        fresh = fresh || !same;
    }
    if (fresh) {
        SyncEvent e;
        e.what = SyncNote::Near;
        show();
        tell(e);
    }
    udp_at_ = now + kSyncFloodMs;
    arm(socks_.udp, kTagUdp, 0, udp_ev_);
}

void SyncPump::beacon(int64_t now)
{
    beacon_at_ = now + (now - since_ < kSyncFastForMs ? kSyncBeaconFastMs : kSyncBeaconSlowMs);
    std::string d;
    if (!beacons_.build(serve_.ip, (uint16_t)o_.port, serve_.visible, serve_.name, serve_.board, d)) {
        fprintf(stderr, "funeos: sync discovery packet not made\n");
        return;
    }
    std::string bad;
    for (const std::string& to : o_.beacon_to) {
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_port = htons((uint16_t)o_.port);
        if (inet_pton(AF_INET, to.c_str(), &a.sin_addr) == 1 &&
            sendto(socks_.udp, d.data(), d.size(), MSG_NOSIGNAL, (sockaddr*)&a, sizeof a) < 0 && !again() &&
            errno != EINTR)
            bad = strerror(errno);
    }
    if (bad == net_)
        return;
    net_ = bad;
    if (!bad.empty())
        fprintf(stderr, "funeos: sync discovery packet not sent: %s\n", bad.c_str());
    show();
    SyncEvent e;
    e.what = SyncNote::Net;
    tell(e);
}

void SyncPump::rest(const WebKey& key, const std::string& ip, int64_t until)
{
    for (Rest& r : rests_)
        if (same_key(r.key, key)) {
            r.until = until;
            r.ip = ip;
            return;
        }
    if (rests_.size() >= kSyncMembers)
        rests_.erase(rests_.begin());
    rests_.push_back(Rest{key, ip, until});
}

bool SyncPump::resting(const WebKey& key, const std::string& ip, int64_t now) const
{
    for (const Rest& r : rests_)
        if (same_key(r.key, key))
            return now < r.until && (r.ip.empty() || r.ip == ip);
    return false;
}

void SyncPump::look(int64_t now)
{
    if (!serve_.grouped || socks_.tcp < 0)
        return;
    for (const SyncPeer& p : keys_.peers()) {
        const SyncNear* n = nullptr;
        for (const SyncNear& x : near_)
            if (x.member && same_key(x.key, p.key) && (!n || x.at > n->at))
                n = &x;
        const std::string ip = n ? n->ip : p.addr;
        bool busy = resting(p.key, ip, now);
        for (const auto& c : conns_)
            busy = busy || (!c->dead && !c->pair && c->st != St::Closing && same_key(c->key, p.key));
        if (busy)
            continue;
        bool lower = memcmp(keys_.key().data(), p.key.data(), p.key.size()) < 0;
        if (n ? !lower && now - n->first < kSyncWaitMs : p.addr.empty() || now - since_ < kSyncWaitMs)
            continue;
        if (!dial(p, ip, n ? n->port : (uint16_t)o_.port, false, now))
            rest(p.key, ip, now + kSyncRestMs);
    }
}

void SyncPump::timers(int64_t now)
{
    if (socks_.tcp >= 0 && !keys_.ready()) {
        close_all(SyncBye::End, now);
        close_sockets();
        show();
        SyncEvent e;
        e.what = SyncNote::Keys;
        tell(e);
    }
    open_now(now);
    if (socks_.tcp < 0)
        return;
    if (tcp_at_ >= 0 && now >= tcp_at_) {
        arm(socks_.tcp, kTagTcp, EPOLLIN, tcp_ev_);
        tcp_at_ = tcp_ev_ ? -1 : now + kSyncFloodMs;
    }
    if (udp_at_ >= 0 && now >= udp_at_) {
        arm(socks_.udp, kTagUdp, EPOLLIN, udp_ev_);
        udp_at_ = udp_ev_ ? -1 : now + kSyncFloodMs;
    }
    if (now >= beacon_at_)
        beacon(now);
    if (now >= expire_at_) {
        expire_at_ = now + kSyncExpireMs;
        keys_.expire(o_.time().wall);
    }
    size_t had = near_.size();
    near_.erase(std::remove_if(near_.begin(), near_.end(),
                               [now](const SyncNear& n) { return now - n.at >= kSyncNearMs; }),
                near_.end());
    if (near_.size() != had) {
        SyncEvent e;
        e.what = SyncNote::Near;
        show();
        tell(e);
    }
    if (owed_)
        owed_ = !keys_.unkeep();
    if (pair_ && !find(pair_conn_))
        pair_over(SyncPairEnd::Lost, false, now);
    bool stuck = full();
    for (auto& p : conns_) {
        Conn& c = *p;
        if (c.dead)
            continue;
        if (c.st == St::Pair || (c.pair && c.st == St::Dial)) {
            if (now >= c.end_at)
                pair_over(pair_->step() == SyncPairStep::Digits && !pair_->pressed() ? SyncPairEnd::Late
                                                                                    : SyncPairEnd::Lost, true, now);
            continue;
        }
        if (stuck && c.st == St::Up && c.proven)
            c.rx_at = now;
        if (c.st == St::Up && c.proven ? now - c.rx_at >= kSyncGoneMs : now >= c.end_at) {
            if (c.out && c.st != St::Closing)
                rest(c.key, c.ip, now + kSyncRestMs);
            drop(c, "no answer");
        } else if (c.st == St::Up && c.plain.empty() && c.tx.empty() && now - c.tx_at >= kSyncAliveMs) {
            c.plain.push_back({(char)SyncPlain::Alive});
            flush(c, now);
        }
    }
    look(now);
}

int SyncPump::wait_ms(int64_t pass, int64_t now) const
{
    int64_t t = INT64_MAX;
    auto at = [&t](int64_t v) { t = std::min(t, v); };
    if (serve_.on && socks_.tcp < 0 && !bad_net_ && keys_.ready() && !serve_.ip.empty())
        at(bind_at_);
    if (o_.work && (socks_.tcp >= 0 || serve_.open))
        at(now + kSyncWorkMs);
    if (socks_.tcp >= 0) {
        at(beacon_at_);
        at(expire_at_);
        if (tcp_at_ >= 0)
            at(tcp_at_);
        if (udp_at_ >= 0)
            at(udp_at_);
        for (const SyncNear& n : near_)
            at(n.at + kSyncNearMs);
        auto later = [&](int64_t v) {
            if (v > pass)
                at(v);
        };
        if (serve_.grouped) {
            later(since_ + kSyncWaitMs);
            for (const Rest& x : rests_)
                later(x.until);
            for (const SyncNear& n : near_)
                if (n.member)
                    later(n.first + kSyncWaitMs);
        }
        for (const auto& c : conns_) {
            if (c->dead)
                continue;
            at(c->st == St::Up && c->proven ? c->rx_at + kSyncGoneMs : c->end_at);
            if (c->st == St::Up && c->plain.empty() && c->tx.empty())
                at(c->tx_at + kSyncAliveMs);
        }
    }
    return t == INT64_MAX ? -1 : (int)std::min<int64_t>(std::max<int64_t>(0, t - now), 60000);
}

}
