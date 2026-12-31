#include "net.h"

#include <algorithm>
#include <arpa/inet.h>
#include <cerrno>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <pthread.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "../core/log.h"
#include "../core/logevent.h"
#include "../core/rand.h"
#include "../lib/util.h"
#include "dns.h"
#include "tls.h"
#include "wifi.h"

namespace fd {

namespace {

constexpr uint64_t kTagWake = 1, kTagConn = 2, kTagDns = 3, kTagSntp = 4, kTagRandom = 5;
constexpr size_t kReadBytes = 16384;

uint64_t tag(uint64_t type, uint64_t id) { return type << 56 | id; }

void kick(int fd)
{
    uint64_t one = 1;
    ssize_t r = write(fd, &one, sizeof one);
    (void)r;
}

std::string slurp(const std::string& path)
{
    std::string out;
    int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return out;
    char buf[1024];
    ssize_t n;
    while (out.size() < 16384 && ((n = read(fd, buf, sizeof buf)) > 0 || (n < 0 && errno == EINTR)))
        if (n > 0)
            out.append(buf, (size_t)n);
    close(fd);
    return out;
}

sockaddr_in sock_addr(uint32_t addr, int port)
{
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)port);
    a.sin_addr.s_addr = htonl(addr);
    return a;
}

bool idempotent(const std::string& m) { return m == "GET" || m == "HEAD"; }

bool plain_ok(const HttpRequest& r)
{
    if (r.cls != NetClass::Stream || r.method != "GET" || !r.body.empty() || r.body_read)
        return false;
    for (const auto& h : r.headers)
        if (h.first != "Icy-MetaData")
            return false;
    return true;
}

bool same_origin(const Url& a, const Url& b) { return a.scheme == b.scheme && a.host == b.host && a.port == b.port; }

void scrub(std::string& s)
{
    s.resize(s.capacity());
    if (!s.empty())
        explicit_bzero(&s[0], s.size());
    s.clear();
}

}

int64_t net_now_ms()
{
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

const char* net_result_name(NetResult r)
{
    switch (r) {
    case NetResult::Ok:
        return "ok";
    case NetResult::Cancelled:
        return "cancelled";
    case NetResult::NoNetwork:
        return "no network";
    case NetResult::Timeout:
        return "timeout";
    case NetResult::TlsError:
        return "tls error";
    case NetResult::BadReply:
        return "bad reply";
    case NetResult::Failed:
        return "failed";
    }
    return "?";
}

struct NetService::Conn {
    enum class St : uint8_t { Resolve, Connect, Handshake, Ready };
    uint64_t id = 0;
    int fd = -1, port = 0;
    std::string host;
    bool tls = true, bootstrap = false, anchor = false, raw = false;
    St st = St::Resolve;
    std::unique_ptr<TlsConn> t;
    uint32_t ev = 0;
    Req* owner = nullptr;
    int64_t idle_at = -1;
};

struct NetService::Req {
    enum class St : uint8_t { Queued, Conn, Send, Recv, Parked };
    uint64_t id = 0, seq = 0;
    HttpRequest r;
    NetConnect rc;
    bool raw = false;
    Url u, next;
    std::shared_ptr<NetSink> sink;
    NetDoneFn done;
    int slot = -1;
    Conn* c = nullptr;
    St st = St::Queued;
    std::string out;
    size_t out_at = 0;
    int64_t body_left = 0;
    HttpParser parser;
    std::vector<uint8_t> in;
    size_t in_at = 0, in_n = 0;
    bool redirecting = false, reused = false, retried = false, headed = false, bounced = false;
    int redirects = 0, redirect_status = 0;
    uint64_t bytes = 0;
    int64_t until = -1, queued_at = 0, started_at = -1;
    std::string why;
    std::deque<std::string> sendq;
    HttpResponse resp;
    std::string suite, version;
    bool resumed = false, over_cap = false, wrote = false, resend_refused = false, peer_closed = false;
    bool dated = false;
    bool tls() const { return raw ? rc.tls : u.tls(); }
    ~Req()
    {
        scrub(r.body);
        for (auto& h : r.headers)
            scrub(h.second);
        scrub(out);
        for (std::string& q : sendq)
            scrub(q);
        if (!in.empty())
            explicit_bzero(in.data(), in.size());
    }
};

struct NetService::Lookup {
    uint64_t id = 0;
    std::string name, q;
    size_t si = 0;
    int tries = 0, depth = 0, fd = -1;
    uint32_t ev = 0;
    bool tcp = false;
    uint16_t qid = 0;
    int64_t until = -1;
    std::vector<uint8_t> out, in;
    size_t out_at = 0;
    std::vector<std::function<void(int, uint32_t, const std::string&)>> cbs;
};

NetService::NetService(const NetOptions& o) : o_(o)
{
    if (!o_.clock)
        own_clock_.reset(new NetClock());
    clock_ = o_.clock ? o_.clock : own_clock_.get();
}

NetService::~NetService() { stop(); }

void NetService::line(const char* fmt, ...)
{
    char b[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    if (o_.log)
        o_.log(b);
    else
        log_event("funeos: net %s\n", b);
}

bool NetService::start(std::string& err)
{
    tls_.reset(new TlsContext());
    bool entropy = false;
    tls_up_ = tls_->open(o_.ca_der, o_.ca_idx, clock_, err, &entropy);
    if (!tls_up_ && !entropy) {
        down_ = true;
        return false;
    }
    random_from_ = mono_ms();
    if (!tls_up_)
        line("tls waits for the kernel entropy pool: %s", err.c_str());
    err.clear();
    tls_set_clock(clock_);
    ep_ = epoll_create1(EPOLL_CLOEXEC);
    wake_ = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (ep_ < 0 || wake_ < 0) {
        err = strerror(errno);
        down_ = true;
        return false;
    }
    epoll_event e{};
    e.events = EPOLLIN;
    e.data.u64 = tag(kTagWake, 0);
    epoll_ctl(ep_, EPOLL_CTL_ADD, wake_, &e);
    random_watch();
    reload();
    kick(wake_);
    th_ = std::thread([this] { loop(); });
    pthread_setname_np(th_.native_handle(), "fd-net");
    return true;
}

void NetService::stop()
{
    down_ = true;
    {
        std::lock_guard<std::mutex> l(mu_);
        quit_ = true;
    }
    if (wake_ >= 0)
        kick(wake_);
    if (th_.joinable())
        th_.join();
    for (int* f : {&ep_, &wake_, &random_fd_})
        if (*f >= 0) {
            ::close(*f);
            *f = -1;
        }
    tls_set_clock(nullptr);
}

int64_t NetService::mono_ms() const { return o_.mono ? o_.mono() : net_now_ms(); }

void NetService::poke()
{
    if (wake_ >= 0)
        kick(wake_);
}

void NetService::post(Cmd c)
{
    if (down_)
        return;
    {
        std::lock_guard<std::mutex> l(mu_);
        cmds_.push_back(std::move(c));
    }
    if (wake_ >= 0)
        kick(wake_);
}

uint64_t NetService::new_id()
{
    std::lock_guard<std::mutex> l(mu_);
    return next_id_++;
}

uint64_t NetService::submit(HttpRequest r, std::shared_ptr<NetSink> sink, NetDoneFn done)
{
    Cmd c;
    c.type = Cmd::Submit;
    c.req.reset(new Req);
    c.id = c.req->id = new_id();
    c.req->r = std::move(r);
    c.req->sink = std::move(sink);
    c.req->done = std::move(done);
    uint64_t id = c.id;
    post(std::move(c));
    return id;
}

uint64_t NetService::connect(const NetConnect& rc, std::shared_ptr<NetSink> sink, NetDoneFn done)
{
    Cmd c;
    c.type = Cmd::Submit;
    c.req.reset(new Req);
    c.id = c.req->id = new_id();
    c.req->raw = true;
    c.req->rc = rc;
    c.req->r.cls = rc.cls;
    c.req->r.prio = rc.prio;
    c.req->r.connect_ms = rc.connect_ms;
    c.req->r.idle_ms = rc.idle_ms;
    c.req->sink = std::move(sink);
    c.req->done = std::move(done);
    uint64_t id = c.id;
    post(std::move(c));
    return id;
}

void NetService::send(uint64_t id, std::string data)
{
    Cmd c;
    c.type = Cmd::Send;
    c.id = id;
    c.text = std::move(data);
    post(std::move(c));
}

void NetService::cancel(uint64_t id)
{
    Cmd c;
    c.type = Cmd::Cancel;
    c.id = id;
    post(std::move(c));
}

void NetService::resume(uint64_t id)
{
    Cmd c;
    c.type = Cmd::Resume;
    c.id = id;
    post(std::move(c));
}

void NetService::reprio(uint64_t id, int prio)
{
    Cmd c;
    c.type = Cmd::Prio;
    c.id = id;
    c.prio = prio;
    post(std::move(c));
}

void NetService::set_link(const std::string& ip, uint32_t gen)
{
    Cmd c;
    c.type = Cmd::Link;
    c.text = ip;
    c.gen = gen;
    post(std::move(c));
}

void NetService::pause_bulk(bool on)
{
    Cmd c;
    c.type = Cmd::Pause;
    c.on = on;
    post(std::move(c));
}

void NetService::hold(uint32_t who, bool on)
{
    std::lock_guard<std::mutex> l(mu_);
    holds_ = on ? holds_ | who : holds_ & ~who;
    post_hold();
}

bool NetService::hold_beside(uint32_t who)
{
    std::lock_guard<std::mutex> l(mu_);
    if (!(holds_ & ~who) && !page_)
        return false;
    holds_ |= who;
    post_hold();
    return true;
}

void NetService::set_page(bool on)
{
    std::lock_guard<std::mutex> l(mu_);
    page_ = on;
}

void NetService::post_hold()
{
    bool want = holds_ && !netoff_.load();
    if (want == held_)
        return;
    held_ = want;
    if (o_.wifi) {
        WifiCommand c;
        c.type = WifiCommand::Hold;
        c.reason = WifiCommand::HoldClient;
        c.n = want ? 1 : 0;
        o_.wifi->post(c);
    }
}

void NetService::set_wifi(WifiSend* w)
{
    std::lock_guard<std::mutex> l(mu_);
    o_.wifi = w;
    if (held_ && w) {
        WifiCommand c;
        c.type = WifiCommand::Hold;
        c.reason = WifiCommand::HoldClient;
        c.n = 1;
        w->post(c);
    }
}

bool NetService::client_hold() const
{
    std::lock_guard<std::mutex> l(mu_);
    return held_;
}

uint32_t NetService::holds() const
{
    std::lock_guard<std::mutex> l(mu_);
    return holds_;
}

bool NetService::page() const
{
    std::lock_guard<std::mutex> l(mu_);
    return page_;
}

int64_t NetService::sntp_wait_ms() const
{
    return o_.sntp_ms + (o_.sntp_retry_ms.empty() ? 0 : o_.sntp_retry_ms.back() + o_.sntp_ms);
}

bool NetService::time_waits(int64_t up_ms) const { return clock_->wants_sntp() && up_ms < sntp_wait_ms(); }

void NetService::reload()
{
    struct stat s;
    bool off = !o_.netoff.empty() && stat(o_.netoff.c_str(), &s) == 0;
    bool was = netoff_.exchange(off);
    if (was != off)
        line("netoff %s", off ? "on" : "off");
    {
        std::lock_guard<std::mutex> l(mu_);
        bool want = holds_ && !off;
        if (want != held_) {
            held_ = want;
            if (o_.wifi) {
                WifiCommand c;
                c.type = WifiCommand::Hold;
                c.reason = WifiCommand::HoldClient;
                c.n = want ? 1 : 0;
                o_.wifi->post(c);
            }
        }
    }
    Cmd c;
    c.type = Cmd::Netoff;
    c.on = off;
    post(std::move(c));
}

NetStats NetService::stats() const
{
    std::lock_guard<std::mutex> l(smu_);
    return st_;
}

size_t NetService::roots() const { return tls_ ? tls_->roots() : 0; }

void NetService::stat_conns()
{
    int idle = 0, active = 0;
    for (auto& c : conns_)
        idle += c.second->owner == nullptr;
    for (Req* r : slots_)
        active += r != nullptr;
    std::lock_guard<std::mutex> l(smu_);
    st_.conns = (int)conns_.size();
    st_.max_conns = std::max(st_.max_conns, st_.conns);
    st_.idle = idle;
    st_.active = active;
    st_.queued = (int)queue_.size();
}

void NetService::arm(int fd, uint64_t t, uint32_t ev, uint32_t& have)
{
    if (fd < 0 || ev == have)
        return;
    epoll_event e{};
    e.events = ev;
    e.data.u64 = t;
    if (have == 0 && ev != 0)
        epoll_ctl(ep_, EPOLL_CTL_ADD, fd, &e);
    else if (ev == 0)
        epoll_ctl(ep_, EPOLL_CTL_DEL, fd, nullptr);
    else
        epoll_ctl(ep_, EPOLL_CTL_MOD, fd, &e);
    have = ev;
}

void NetService::loop()
{
    tid_ = self_tid();
    if (o_.nice)
        setpriority(PRIO_PROCESS, (id_t)tid_.load(), o_.nice);
    tls_heap_count_thread();
    epoll_event evs[16];
    for (;;) {
        commands();
        {
            std::lock_guard<std::mutex> l(mu_);
            if (quit_)
                break;
        }
        if (random_fd_ >= 0 && !random_waits())
            random_read();
        seed(mono_ms());
        schedule();
        for (Req* r : slots_)
            if (r && r->st == Req::St::Parked && r->sink && r->sink->room() > 0) {
                r->st = Req::St::Recv;
                drive(r);
            }
        stat_conns();
        int64_t now = mono_ms(), at = next_deadline();
        int ms = at < 0 ? -1 : (int)std::max<int64_t>(0, std::min<int64_t>(at - now, 60000));
        if (o_.on_poll)
            o_.on_poll();
        int n = epoll_wait(ep_, evs, 16, ms);
        for (int i = 0; i < n; i++) {
            uint64_t t = evs[i].data.u64, type = t >> 56, id = t & ((1ull << 56) - 1);
            if (type == kTagWake) {
                uint64_t v;
                ssize_t k = read(wake_, &v, sizeof v);
                (void)k;
            } else if (type == kTagConn) {
                auto it = conns_.find(id);
                if (it != conns_.end())
                    conn_event(it->second.get(), evs[i].events);
            } else if (type == kTagDns) {
                auto it = lookups_.find(id);
                if (it != lookups_.end())
                    lookup_read(it->second.get());
            } else if (type == kTagSntp) {
                sntp_read();
            } else if (type == kTagRandom) {
                random_read();
            }
        }
        timers(mono_ms());
    }
    std::vector<uint64_t> ids;
    for (auto& r : reqs_)
        ids.push_back(r.first);
    for (uint64_t id : ids) {
        auto it = reqs_.find(id);
        if (it != reqs_.end())
            finish(it->second.get(), NetResult::Cancelled, "stopped");
    }
    std::deque<Cmd> left;
    {
        std::lock_guard<std::mutex> l(mu_);
        left.swap(cmds_);
    }
    for (Cmd& c : left)
        if (c.type == Cmd::Submit && c.req && c.req->done) {
            NetDone d;
            d.id = c.id;
            d.result = NetResult::Cancelled;
            d.error = "stopped";
            c.req->done(d);
        }
    while (!conns_.empty())
        close_conn(conns_.begin()->second.get());
    for (auto& l : lookups_)
        if (l.second->fd >= 0)
            ::close(l.second->fd);
    lookups_.clear();
    if (sntp_fd_ >= 0) {
        ::close(sntp_fd_);
        sntp_fd_ = -1;
    }
}

void NetService::commands()
{
    std::deque<Cmd> cmds;
    {
        std::lock_guard<std::mutex> l(mu_);
        cmds.swap(cmds_);
    }
    for (Cmd& c : cmds) {
        switch (c.type) {
        case Cmd::Submit: {
            Req* r = c.req.get();
            r->seq = seq_++;
            reqs_[r->id] = std::move(c.req);
            if (!link_.load() || off_) {
                finish(r, NetResult::NoNetwork, off_ ? "netoff" : "no link");
                break;
            }
            if (!r->raw && (!url_parse(r->r.url, r->u) || (!r->u.tls() && !r->r.plain))) {
                finish(r, NetResult::BadReply, "not an https url");
                break;
            }
            if (!r->raw && r->r.plain && !plain_ok(r->r)) {
                finish(r, NetResult::BadReply, "a request that http is not for");
                break;
            }
            if (!r->raw && !r->r.hosts.empty() && !url_in(r->u, r->r.hosts)) {
                finish(r, NetResult::BadReply, "host not in the request's set");
                break;
            }
            bool method_ok = !r->r.method.empty() && r->r.method.size() <= 16;
            for (char ch : r->r.method)
                method_ok = method_ok && ((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') ||
                                          (ch >= '0' && ch <= '9') || (ch && strchr("!#$%&'*+-.^_`|~", ch)));
            if (!r->raw && !method_ok) {
                finish(r, NetResult::BadReply, "bad method");
                break;
            }
            if (!r->raw && r->r.bootstrap && r->r.method != "GET") {
                finish(r, NetResult::BadReply, "bootstrap is a GET");
                break;
            }
            bool bad = false;
            for (const auto& h : r->r.headers)
                bad = bad || !http_header_ok(h.first, h.second);
            if (!r->raw && bad) {
                finish(r, NetResult::BadReply, "bad header");
                break;
            }
            if (r->raw && (!dns_name_ok(r->rc.host) || r->rc.port < 1 || r->rc.port > 65535)) {
                finish(r, NetResult::BadReply, "bad host");
                break;
            }
            r->queued_at = mono_ms();
            queue_.push_back(r);
            break;
        }
        case Cmd::Cancel: {
            auto it = reqs_.find(c.id);
            if (it != reqs_.end())
                finish(it->second.get(), NetResult::Cancelled, "cancelled");
            break;
        }
        case Cmd::Resume: {
            auto it = reqs_.find(c.id);
            if (it != reqs_.end() && it->second->st == Req::St::Parked) {
                it->second->st = Req::St::Recv;
                drive(it->second.get());
            }
            break;
        }
        case Cmd::Prio: {
            auto it = reqs_.find(c.id);
            if (it != reqs_.end() && it->second->st == Req::St::Queued)
                it->second->r.prio = c.prio;
            break;
        }
        case Cmd::Send: {
            auto it = reqs_.find(c.id);
            if (it != reqs_.end() && it->second->raw) {
                it->second->sendq.push_back(std::move(c.text));
                if (it->second->c && it->second->c->st == Conn::St::Ready)
                    drive(it->second.get());
            }
            break;
        }
        case Cmd::Link: {
            if (c.text != ip_) {
                if (!ip_.empty() || !reqs_.empty())
                    fail_all(NetResult::NoNetwork, "link changed");
                cache_.clear();
                ip_ = c.text;
                sntp_reset();
                clock_->new_link();
                line("link %s gen %u", ip_.empty() ? "down" : "up", c.gen);
            }
            gen_ = c.gen;
            link_ = !ip_.empty();
            servers_ = resolv_servers(slurp(o_.resolv));
            if (link_.load() && !off_)
                sntp_start();
            break;
        }
        case Cmd::Pause:
            paused_ = c.on;
            break;
        case Cmd::Netoff:
            if (c.on && !off_)
                fail_all(NetResult::NoNetwork, "netoff");
            if (!c.on && off_ && !sntp_got_)
                sntp_reset();
            off_ = c.on;
            if (!off_ && link_.load())
                sntp_start();
            break;
        }
    }
}

NetService::Req* NetService::pick(int slot)
{
    if (random_fd_ >= 0)
        return nullptr;
    auto best = [&](auto pred) -> Req* {
        Req* b = nullptr;
        for (Req* r : queue_)
            if (pred(r) && (tls_up_ || !r->tls()) && (!b || r->r.prio < b->r.prio))
                b = r;
        return b;
    };
    Req* r = nullptr;
    switch (slot) {
    case 0:
        r = best([](Req* q) { return q->r.cls == NetClass::Stream && q->r.prio == kStreamCurrent; });
        break;
    case 1:
        r = best([](Req* q) { return q->r.cls == NetClass::Api && q->r.prio <= kPrioManifest; });
        if (!r)
            r = best([](Req* q) { return q->r.cls == NetClass::Stream && q->r.prio != kStreamCurrent; });
        if (!r && slots_[0] && slots_[0]->r.cls == NetClass::Stream && slots_[0]->r.prio == kStreamCurrent)
            r = best([](Req* q) { return q->r.cls == NetClass::Stream && q->r.prio == kStreamCurrent; });
        break;
    case 2:
        r = best([](Req* q) { return q->r.cls == NetClass::Api; });
        break;
    default:
        r = best([](Req* q) { return q->r.cls == NetClass::Art; });
        if (!r && !paused_)
            r = best([](Req* q) { return q->r.cls == NetClass::Download; });
        break;
    }
    return r;
}

void NetService::random_watch()
{
    if (!random_waits())
        return;
    random_fd_ = open("/dev/random", O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    epoll_event e{};
    e.events = EPOLLIN;
    e.data.u64 = tag(kTagRandom, 0);
    if (random_fd_ >= 0 && epoll_ctl(ep_, EPOLL_CTL_ADD, random_fd_, &e) == 0)
        return;
    fprintf(stderr, "funeos: net random not watched: %s\n", strerror(errno));
    if (random_fd_ >= 0)
        ::close(random_fd_);
    random_fd_ = -1;
}

void NetService::random_read()
{
    if (!random_gather() && errno == EAGAIN)
        return;
    bool ready = !random_waits();
    if (ready)
        line("random ready after %lld ms", (long long)(mono_ms() - random_from_));
    else
        fprintf(stderr, "funeos: net random not ready: %s\n", strerror(errno));
    epoll_ctl(ep_, EPOLL_CTL_DEL, random_fd_, nullptr);
    ::close(random_fd_);
    random_fd_ = -1;
    seed_at_ = -1;
    if (sntp_held_ && link_.load() && !off_ && sntp_fd_ < 0)
        sntp_send();
}

bool NetService::tls_waits() const
{
    return !tls_up_ && std::any_of(queue_.begin(), queue_.end(), [](Req* q) { return q->tls(); });
}

void NetService::seed(int64_t now)
{
    if (!tls_waits() || random_fd_ >= 0 || now < seed_at_)
        return;
    std::string err;
    bool entropy = false;
    tls_up_ = tls_->open(o_.ca_der, o_.ca_idx, clock_, err, &entropy);
    if (tls_up_) {
        line("tls seeded");
        return;
    }
    if (entropy) {
        seed_at_ = now + kNetSeedWaitMs;
        return;
    }
    fprintf(stderr, "funeos: net tls not started: %s\n", err.c_str());
    down_ = true;
    fail_all(NetResult::TlsError, "tls " + err);
}

void NetService::schedule()
{
    for (int pass = 0; pass < 4; pass++) {
        bool moved = false;
        for (int s = 0; s < kNetSlots; s++) {
            if (slots_[s])
                continue;
            Req* r = pick(s);
            if (!r)
                continue;
            begin(r, s);
            moved = true;
        }
        if (!moved)
            break;
    }
}

void NetService::begin(Req* r, int slot)
{
    queue_.erase(std::find(queue_.begin(), queue_.end(), r));
    r->slot = slot;
    slots_[slot] = r;
    if (r->started_at < 0)
        r->started_at = mono_ms();
    {
        std::lock_guard<std::mutex> l(smu_);
        st_.started[slot]++;
    }
    acquire(r);
}

void NetService::acquire(Req* r)
{
    const std::string& host = r->raw ? r->rc.host : r->u.host;
    int port = r->raw ? r->rc.port : r->u.port;
    bool tls = r->tls();
    r->st = Req::St::Conn;
    if (!r->raw) {
        for (auto& it : conns_) {
            Conn* c = it.second.get();
            if (c->owner || c->raw || c->st != Conn::St::Ready || c->host != host || c->port != port || c->tls != tls ||
                (c->bootstrap && !r->r.bootstrap) ||
                (r->r.max_idle_ms > 0 && c->idle_at >= 0 && mono_ms() - c->idle_at > r->r.max_idle_ms))
                continue;
            c->owner = r;
            c->idle_at = -1;
            r->c = c;
            r->reused = true;
            r->bounced = false;
            {
                std::lock_guard<std::mutex> l(smu_);
                st_.reused++;
            }
            conn_ready(c);
            return;
        }
    }
    if ((int)conns_.size() >= o_.cap) {
        Conn* old = nullptr;
        for (auto& it : conns_)
            if (!it.second->owner && (!old || it.second->idle_at < old->idle_at))
                old = it.second.get();
        if (old)
            close_conn(old, true);
    }
    if ((int)conns_.size() >= o_.cap) {
        slots_[r->slot] = nullptr;
        r->slot = -1;
        r->st = Req::St::Queued;
        if (!r->bounced) {
            r->queued_at = mono_ms();
            r->bounced = true;
        }
        queue_.insert(std::find_if(queue_.begin(), queue_.end(), [&](Req* q) { return q->seq > r->seq; }), r);
        return;
    }
    make_conn(r);
}

NetService::Conn* NetService::make_conn(Req* r)
{
    std::unique_ptr<Conn> up(new Conn);
    Conn* c = up.get();
    c->id = obj_++;
    c->host = r->raw ? r->rc.host : r->u.host;
    c->port = r->raw ? r->rc.port : r->u.port;
    c->tls = r->tls();
    c->raw = r->raw;
    c->bootstrap = !r->raw && r->r.bootstrap;
    c->anchor = !r->raw && r->r.anchor && r->redirects == 0;
    c->owner = r;
    r->c = c;
    r->reused = false;
    r->bounced = false;
    r->until = mono_ms() + r->r.connect_ms;
    r->why = "connect";
    conns_[c->id] = std::move(up);
    {
        std::lock_guard<std::mutex> l(smu_);
        st_.opened++;
    }
    uint64_t cid = c->id;
    resolve(c->host, [this, cid](int rc, uint32_t addr, const std::string& why) { resolved(cid, rc, addr, why); });
    return conns_.count(cid) ? c : nullptr;
}

void NetService::close_conn(Conn* c, bool idle_close)
{
    if (c->fd >= 0) {
        if (c->t && c->st == Conn::St::Ready)
            c->t->close_notify();
        if (c->ev)
            epoll_ctl(ep_, EPOLL_CTL_DEL, c->fd, nullptr);
        c->t.reset();
        ::close(c->fd);
        c->fd = -1;
    }
    if (c->owner) {
        c->owner->c = nullptr;
        c->owner = nullptr;
    }
    if (idle_close) {
        std::lock_guard<std::mutex> l(smu_);
        st_.idle_closed++;
    }
    conns_.erase(c->id);
}

void NetService::resolved(uint64_t cid, int rc, uint32_t addr, const std::string& why)
{
    auto it = conns_.find(cid);
    if (it == conns_.end())
        return;
    Conn* c = it->second.get();
    if (rc) {
        conn_fail(c, rc == 2 ? NetResult::Timeout : NetResult::Failed, "dns: " + why);
        return;
    }
    c->fd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (c->fd < 0) {
        conn_fail(c, NetResult::Failed, std::string("socket: ") + strerror(errno));
        return;
    }
    int one = 1;
    setsockopt(c->fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    sockaddr_in a = sock_addr(addr, c->port);
    c->st = Conn::St::Connect;
    if (::connect(c->fd, (sockaddr*)&a, sizeof a) != 0 && errno != EINPROGRESS) {
        conn_fail(c, NetResult::Failed, std::string("connect: ") + strerror(errno));
        return;
    }
    arm(c->fd, tag(kTagConn, c->id), EPOLLOUT, c->ev);
}

void NetService::conn_fail(Conn* c, NetResult res, const std::string& why)
{
    Req* r = c->owner;
    close_conn(c);
    if (r)
        finish(r, res, why);
}

void NetService::conn_event(Conn* c, uint32_t ev)
{
    switch (c->st) {
    case Conn::St::Resolve:
        return;
    case Conn::St::Connect: {
        int err = 0;
        socklen_t len = sizeof err;
        getsockopt(c->fd, SOL_SOCKET, SO_ERROR, &err, &len);
        if (err) {
            conn_fail(c, NetResult::Failed, std::string("connect: ") + strerror(err));
            return;
        }
        if (!(ev & EPOLLOUT))
            return;
        if (c->tls) {
            c->t.reset(new TlsConn(*tls_, c->fd, c->host, c->bootstrap));
            if (!c->t->ok()) {
                conn_fail(c, NetResult::TlsError, "tls setup " + tls_error_text(c->t->error()));
                return;
            }
            c->st = Conn::St::Handshake;
            handshake(c);
        } else {
            c->st = Conn::St::Ready;
            conn_ready(c);
        }
        return;
    }
    case Conn::St::Handshake:
        handshake(c);
        return;
    case Conn::St::Ready:
        break;
    }
    if (c->owner) {
        drive(c->owner);
        return;
    }
    uint8_t b[256];
    bool gone = false;
    for (;;) {
        if (c->t) {
            size_t got = 0;
            TlsIo io = c->t->read(b, sizeof b, got);
            if (io == TlsIo::WantRead || io == TlsIo::WantWrite)
                break;
            gone = true;
            break;
        }
        ssize_t n = recv(c->fd, b, sizeof b, 0);
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
            break;
        if (n < 0 && errno == EINTR)
            continue;
        gone = true;
        break;
    }
    if (gone || (ev & (EPOLLHUP | EPOLLERR))) {
        {
            std::lock_guard<std::mutex> l(smu_);
            st_.peer_closed++;
        }
        close_conn(c);
    }
}

void NetService::handshake(Conn* c)
{
    TlsIo io = c->t->handshake();
    if (io == TlsIo::WantRead) {
        arm(c->fd, tag(kTagConn, c->id), EPOLLIN, c->ev);
        return;
    }
    if (io == TlsIo::WantWrite) {
        arm(c->fd, tag(kTagConn, c->id), EPOLLOUT, c->ev);
        return;
    }
    if (io != TlsIo::Done) {
        char f[24];
        snprintf(f, sizeof f, " flags 0x%08x", c->t->flags());
        bool dates = !c->bootstrap && c->t->time_only(), dated = false;
        if (dates && c->anchor && clock_->distrust()) {
            line("tls time refused by %s, back to the floor", c->host.c_str());
        } else if (dates && clock_->doubt()) {
            dated = true;
            line("tls time refused by %s, wall clock in doubt", c->host.c_str());
        }
        if (c->owner) {
            c->owner->peer_closed = io == TlsIo::Closed && !c->t->flags();
            c->owner->dated = dated;
        }
        conn_fail(c, NetResult::TlsError,
                  "handshake " + (io == TlsIo::Closed ? std::string("closed") : tls_error_text(c->t->error())) + f);
        return;
    }
    {
        std::lock_guard<std::mutex> l(smu_);
        st_.handshakes++;
        st_.resumed += c->t->resumed();
    }
    c->st = Conn::St::Ready;
    conn_ready(c);
}

void NetService::conn_ready(Conn* c)
{
    Req* r = c->owner;
    if (!r) {
        c->idle_at = mono_ms();
        arm(c->fd, tag(kTagConn, c->id), EPOLLIN | EPOLLRDHUP, c->ev);
        return;
    }
    if (c->t) {
        r->suite = c->t->suite();
        r->version = c->t->version();
        r->resumed = c->t->resumed();
    }
    r->in.resize(kReadBytes);
    r->in_at = r->in_n = 0;
    r->until = mono_ms() + r->r.first_byte_ms;
    r->why = "send";
    if (r->raw) {
        r->until = -1;
        r->st = Req::St::Recv;
        r->headed = true;
        HttpResponse open;
        open.url = c->host;
        if (r->sink)
            r->sink->head(open);
        if (r->rc.idle_ms > 0) {
            r->until = mono_ms() + r->rc.idle_ms;
            r->why = "idle";
        }
        drive(r);
        return;
    }
    const HttpRequest& q = r->r;
    int64_t size = q.body_read ? q.body_size : (int64_t)q.body.size();
    r->out = http_request(q.method, r->u.authority(), r->u.target, q.headers, q.range_from, q.range_to,
                          q.body_read || !q.body.empty() || q.method == "POST" || q.method == "PUT" ? size : -1);
    if (!q.body_read)
        r->out += q.body;
    r->body_left = q.body_read ? q.body_size : 0;
    r->out_at = 0;
    r->parser.reset(q.method == "HEAD", q.plain);
    r->headed = false;
    r->st = Req::St::Send;
    drive(r);
}

void NetService::drive(Req* r)
{
    uint64_t id = r->id;
    auto alive = [&] { return reqs_.count(id) != 0; };
    if (r->raw) {
        if (!send_some(r) && !alive())
            return;
        if (!r->c)
            return;
        if (r->st == Req::St::Parked) {
            if (!r->sink || r->sink->room() == 0) {
                arm(r->c->fd, tag(kTagConn, r->c->id), r->out_at < r->out.size() ? (uint32_t)EPOLLOUT : 0u, r->c->ev);
                return;
            }
            r->st = Req::St::Recv;
        }
        recv_some(r);
        return;
    }
    if (r->st == Req::St::Send) {
        if (!send_some(r))
            return;
        r->wrote = true;
        r->st = Req::St::Recv;
        r->until = mono_ms() + r->r.first_byte_ms;
        r->why = "first byte";
    }
    if (r->st == Req::St::Parked) {
        if (!r->sink || r->sink->room() == 0)
            return;
        r->st = Req::St::Recv;
    }
    if (r->st == Req::St::Recv)
        recv_some(r);
}

bool NetService::send_some(Req* r)
{
    Conn* c = r->c;
    for (;;) {
        if (r->out_at == r->out.size()) {
            scrub(r->out);
            r->out_at = 0;
            if (r->raw && !r->sendq.empty()) {
                r->out = std::move(r->sendq.front());
                r->sendq.pop_front();
                continue;
            }
            if (!r->raw && r->body_left > 0 && r->r.body_read) {
                r->out.resize((size_t)std::min<int64_t>(r->body_left, kReadBytes));
                size_t got = r->r.body_read((uint8_t*)&r->out[0], r->out.size());
                if (got == 0 || got > r->out.size()) {
                    finish(r, NetResult::BadReply, "request body short");
                    return false;
                }
                r->out.resize(got);
                r->body_left -= (int64_t)got;
                continue;
            }
            return true;
        }
        const uint8_t* p = (const uint8_t*)r->out.data() + r->out_at;
        size_t n = r->out.size() - r->out_at, done = 0;
        if (c->t) {
            TlsIo io = c->t->write(p, n, done);
            if (io == TlsIo::WantWrite || io == TlsIo::WantRead) {
                arm(c->fd, tag(kTagConn, c->id), io == TlsIo::WantWrite ? EPOLLOUT : EPOLLIN, c->ev);
                return false;
            }
            if (io != TlsIo::Done) {
                if (r->reused && !r->retried && !r->raw && idempotent(r->r.method)) {
                    restart(r);
                    return false;
                }
                finish(r, NetResult::Failed, "send " + tls_error_text(c->t->error()));
                return false;
            }
        } else {
            ssize_t k = ::send(c->fd, p, n, MSG_NOSIGNAL);
            if (k < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                arm(c->fd, tag(kTagConn, c->id), EPOLLOUT, c->ev);
                return false;
            }
            if (k < 0 && errno == EINTR)
                continue;
            if (k < 0) {
                finish(r, NetResult::Failed, std::string("send: ") + strerror(errno));
                return false;
            }
            done = (size_t)k;
        }
        r->out_at += done;
    }
}

bool NetService::on_head(Req* r)
{
    r->resp = r->parser.response();
    r->resp.url = r->u.text();
    r->headed = true;
    const std::string *d = r->resp.header("date"), *age = r->resp.header("age");
    int64_t utc;
    if (!r->r.bootstrap && r->c && r->c->t && !r->c->t->cleared() && !r->c->t->resumed())
        clock_->trust();
    if (d && http_date(*d, utc) && r->c && r->c->t) {
        bool first = r->redirects == 0, sure = !r->r.bootstrap && !r->c->t->cleared(), fresh = !age || *age == "0";
        if (r->r.bootstrap && first)
            clock_->bootstrap(utc);
        else if (sure && r->r.anchor && first)
            clock_->anchor(utc);
        else if (sure && fresh && clock_->confirm(utc))
            line("time agreed by %s", r->u.host.c_str());
        if (sure && fresh && o_.on_date)
            o_.on_date(utc);
    }
    int s = r->resp.status;
    if (s == 301 || s == 302 || s == 303 || s == 307 || s == 308) {
        const std::string* loc = r->resp.header("location");
        if (loc) {
            if (r->redirects >= r->r.redirects) {
                finish(r, NetResult::BadReply, "redirect limit");
                return false;
            }
            Url n;
            if (!url_resolve(r->u, *loc, n)) {
                finish(r, NetResult::BadReply, "bad redirect");
                return false;
            }
            if (!n.tls() && !r->r.plain) {
                finish(r, NetResult::BadReply, "redirect to http refused");
                return false;
            }
            if (r->r.same_host && !same_origin(r->u, n)) {
                finish(r, NetResult::BadReply, "redirect off the host refused");
                return false;
            }
            if (!r->r.hosts.empty() && !url_in(n, r->r.hosts)) {
                finish(r, NetResult::BadReply, "redirect off the host set refused");
                return false;
            }
            if (r->r.body_read) {
                finish(r, NetResult::BadReply, "redirect of a streamed body refused");
                return false;
            }
            bool to_get = s == 303 || ((s == 301 || s == 302) && r->r.method == "POST");
            if (!to_get && !r->r.body.empty() && !same_origin(r->u, n)) {
                finish(r, NetResult::BadReply, "cross origin redirect of a body refused");
                return false;
            }
            r->next = n;
            r->redirecting = true;
            r->redirect_status = s;
            r->until = mono_ms() + r->r.idle_ms;
            r->why = "idle";
            return true;
        }
    }
    if (r->resp.length >= 0 && (uint64_t)r->resp.length > r->r.body_cap) {
        r->over_cap = true;
        finish(r, NetResult::BadReply, "body over its cap");
        return false;
    }
    if (r->r.range_from > 0 && s == 200) {
        finish(r, NetResult::BadReply, "a 200 to a range request");
        return false;
    }
    if (r->r.range_from >= 0 && s == 206) {
        const HttpResponse& h = r->resp;
        if (h.range_start != r->r.range_from || (r->r.range_to >= 0 && h.range_end > r->r.range_to) ||
            (h.length >= 0 && h.length != h.range_end - h.range_start + 1)) {
            finish(r, NetResult::BadReply, "content-range does not match the range");
            return false;
        }
    }
    r->until = mono_ms() + r->r.idle_ms;
    r->why = "idle";
    if (r->sink)
        r->sink->head(r->resp);
    return reqs_.count(r->id) != 0;
}

void NetService::recv_some(Req* r)
{
    uint64_t id = r->id;
    for (;;) {
        Conn* c = r->c;
        if (!c)
            return;
        if (!r->raw) {
            size_t room = r->headed && !r->redirecting && r->sink ? r->sink->room() : SIZE_MAX;
            if (r->headed && room == 0) {
                r->st = Req::St::Parked;
                r->until = -1;
                arm(c->fd, tag(kTagConn, c->id), 0, c->ev);
                return;
            }
            size_t used = 0, bn = 0;
            const uint8_t* body = nullptr;
            HttpParser::Ev ev = r->parser.feed(r->in.data() + r->in_at, r->in_n - r->in_at, room, used, body, bn);
            r->in_at += used;
            if (ev == HttpParser::Ev::Head) {
                if (!on_head(r))
                    return;
                continue;
            }
            if (ev == HttpParser::Ev::Body) {
                r->bytes += bn;
                if (r->bytes > r->r.body_cap) {
                    r->over_cap = true;
                    finish(r, NetResult::BadReply, "body over its cap");
                    return;
                }
                if (!r->redirecting && r->sink) {
                    r->sink->put(body, bn);
                    if (!reqs_.count(id))
                        return;
                }
                continue;
            }
            if (ev == HttpParser::Ev::Done) {
                if (r->redirecting)
                    restart(r);
                else
                    finish(r, NetResult::Ok);
                return;
            }
            if (ev == HttpParser::Ev::Error) {
                finish(r, NetResult::BadReply, r->parser.error());
                return;
            }
        } else if (r->in_at < r->in_n) {
            size_t room = r->sink ? r->sink->room() : SIZE_MAX;
            if (room == 0) {
                r->st = Req::St::Parked;
                arm(c->fd, tag(kTagConn, c->id), r->out_at < r->out.size() ? (uint32_t)EPOLLOUT : 0u, c->ev);
                return;
            }
            size_t k = std::min(room, r->in_n - r->in_at);
            r->bytes += k;
            if (r->sink)
                r->sink->put(r->in.data() + r->in_at, k);
            if (!reqs_.count(id))
                return;
            r->in_at += k;
            continue;
        }
        size_t want = kReadBytes;
        if (r->headed && !r->redirecting && r->sink)
            want = std::max<size_t>(1, std::min(want, r->sink->room()));
        r->in_at = r->in_n = 0;
        size_t got = 0;
        TlsIo io;
        if (c->t) {
            io = c->t->read(r->in.data(), want, got);
        } else {
            ssize_t k = recv(c->fd, r->in.data(), want, 0);
            if (k > 0) {
                got = (size_t)k;
                io = TlsIo::Done;
            } else if (k == 0) {
                io = TlsIo::Closed;
            } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
                io = TlsIo::WantRead;
            } else if (errno == EINTR) {
                continue;
            } else {
                io = TlsIo::Error;
            }
        }
        if (io == TlsIo::Done) {
            r->in_n = got;
            if (r->raw || r->headed) {
                int64_t ms = r->raw ? r->rc.idle_ms : r->r.idle_ms;
                r->until = ms > 0 ? mono_ms() + ms : -1;
                r->why = "idle";
            }
            continue;
        }
        if (io == TlsIo::WantRead || io == TlsIo::WantWrite) {
            uint32_t ev = io == TlsIo::WantRead ? EPOLLIN : EPOLLOUT;
            if (r->raw && r->out_at < r->out.size())
                ev |= EPOLLOUT;
            arm(c->fd, tag(kTagConn, c->id), ev, c->ev);
            return;
        }
        if (r->raw) {
            finish(r, io == TlsIo::Closed ? NetResult::Ok : NetResult::Failed, io == TlsIo::Closed ? "" : "reset");
            return;
        }
        bool fresh = !r->parser.started();
        if (fresh && r->reused && !r->retried && idempotent(r->r.method)) {
            restart(r);
            return;
        }
        if (io == TlsIo::Closed) {
            HttpParser::Ev ev = r->parser.eof();
            if (ev == HttpParser::Ev::Done) {
                if (r->redirecting) {
                    close_conn(c);
                    restart(r);
                } else {
                    close_conn(c);
                    finish(r, NetResult::Ok);
                }
                return;
            }
            finish(r, NetResult::BadReply, r->parser.error());
            return;
        }
        finish(r, NetResult::Failed, c->t ? "reset " + tls_error_text(c->t->error()) : "reset");
        return;
    }
}

void NetService::restart(Req* r)
{
    Conn* c = r->c;
    bool redirect = r->redirecting;
    if (c) {
        bool keep = redirect && r->parser.keep_alive() && r->in_at == r->in_n && !(c->t && c->t->pending());
        c->owner = nullptr;
        r->c = nullptr;
        if (keep) {
            c->idle_at = mono_ms();
            arm(c->fd, tag(kTagConn, c->id), EPOLLIN | EPOLLRDHUP, c->ev);
        } else {
            close_conn(c);
        }
    }
    if (redirect) {
        r->redirects++;
        if (!same_origin(r->u, r->next)) {
            HttpHeaders kept;
            for (const auto& h : r->r.headers) {
                std::string l;
                for (char ch : h.first)
                    l += (char)(ch >= 'A' && ch <= 'Z' ? ch + 32 : ch);
                if (l != "authorization" && l != "cookie" && l != "proxy-authorization")
                    kept.push_back(h);
            }
            r->r.headers.swap(kept);
            for (auto& h : kept)
                scrub(h.second);
        }
        r->u = r->next;
        r->redirecting = false;
        if (r->r.log_hops)
            log_info("funeos: fetch hop %llu %s\n", (unsigned long long)r->id, r->u.host.c_str());
        int s = r->redirect_status;
        if (s == 303 || ((s == 301 || s == 302) && r->r.method == "POST")) {
            r->r.method = "GET";
            scrub(r->r.body);
            r->r.body_read = nullptr;
            r->r.body_size = -1;
        }
    } else {
        if (r->r.no_resend) {
            r->resend_refused = true;
            r->resp = HttpResponse();
            finish(r, NetResult::Failed, "resend refused");
            return;
        }
        if (r->r.log_hops)
            log_info("funeos: fetch resend %llu %s\n", (unsigned long long)r->id, r->u.host.c_str());
        r->retried = true;
        std::lock_guard<std::mutex> l(smu_);
        st_.retried++;
    }
    r->bytes = 0;
    r->headed = false;
    r->in_at = r->in_n = 0;
    if (r->tls() && !tls_up_) {
        slots_[r->slot] = nullptr;
        r->slot = -1;
        r->st = Req::St::Queued;
        r->until = -1;
        r->queued_at = mono_ms();
        queue_.push_back(r);
        return;
    }
    acquire(r);
}

void NetService::finish(Req* r, NetResult res, const std::string& why)
{
    NetDone d;
    d.id = r->id;
    d.result = res;
    d.resp = r->resp;
    d.bytes = r->bytes;
    d.error = why;
    d.suite = r->suite;
    d.version = r->version;
    d.resumed = r->resumed;
    d.reused = r->reused;
    d.over_cap = r->over_cap;
    d.wrote = r->wrote;
    d.resend_refused = r->resend_refused;
    d.peer_closed = r->peer_closed;
    d.dated = r->dated;
    if (r->st == Req::St::Queued) {
        auto it = std::find(queue_.begin(), queue_.end(), r);
        if (it != queue_.end())
            queue_.erase(it);
    }
    if (r->slot >= 0)
        slots_[r->slot] = nullptr;
    Conn* c = r->c;
    if (c) {
        c->owner = nullptr;
        r->c = nullptr;
        bool keep = res == NetResult::Ok && !r->raw && c->st == Conn::St::Ready && r->parser.keep_alive() &&
                    r->in_at == r->in_n && !(c->t && c->t->pending());
        if (keep) {
            for (auto& it : conns_) {
                Conn* o = it.second.get();
                if (o != c && !o->owner && !o->raw && o->st == Conn::St::Ready && o->host == c->host &&
                    o->port == c->port && o->bootstrap == c->bootstrap) {
                    close_conn(o, true);
                    break;
                }
            }
            c->idle_at = mono_ms();
            arm(c->fd, tag(kTagConn, c->id), EPOLLIN | EPOLLRDHUP, c->ev);
        } else {
            line("conn %llu %s closed: %s, keep alive %d, %zu bytes left", (unsigned long long)c->id, c->host.c_str(),
                 net_result_name(res), r->parser.keep_alive(), r->in_n - r->in_at);
            close_conn(c);
        }
    }
    if (res != NetResult::Ok && res != NetResult::Cancelled) {
        const char* host = r->raw ? r->rc.host.c_str() : r->u.host.c_str();
        if (res == NetResult::NoNetwork || o_.log)
            line("request %llu %s: %s %s", (unsigned long long)r->id, host, net_result_name(res), why.c_str());
        else
            printf("funeos: net request %llu %s: %s %s\n", (unsigned long long)r->id, host, net_result_name(res),
                   why.c_str());
    }
    NetDoneFn done = std::move(r->done);
    std::shared_ptr<NetSink> sink = std::move(r->sink);
    reqs_.erase(r->id);
    sink.reset();
    if (done)
        done(d);
}

void NetService::fail_all(NetResult res, const std::string& why)
{
    std::vector<uint64_t> ids;
    for (auto& r : reqs_)
        ids.push_back(r.first);
    for (uint64_t id : ids) {
        auto it = reqs_.find(id);
        if (it != reqs_.end())
            finish(it->second.get(), res, why);
    }
    while (!conns_.empty())
        close_conn(conns_.begin()->second.get());
    for (auto& l : lookups_)
        if (l.second->fd >= 0)
            ::close(l.second->fd);
    lookups_.clear();
    if (sntp_fd_ >= 0) {
        ::close(sntp_fd_);
        sntp_fd_ = -1;
        sntp_ev_ = 0;
        sntp_until_ = -1;
    }
}

void NetService::resolve(const std::string& name, std::function<void(int, uint32_t, const std::string&)> cb)
{
    uint32_t ip;
    if (ipv4_parse(name, ip)) {
        cb(0, ip, "");
        return;
    }
    if (!dns_name_ok(name)) {
        cb(1, 0, "bad name");
        return;
    }
    auto hit = cache_.find(name);
    if (hit != cache_.end() && hit->second.until > mono_ms() && !hit->second.addrs.empty()) {
        {
            std::lock_guard<std::mutex> l(smu_);
            st_.dns_cached++;
        }
        cb(0, hit->second.addrs[0], "");
        return;
    }
    for (auto& it : lookups_)
        if (it.second->name == name) {
            it.second->cbs.push_back(std::move(cb));
            return;
        }
    if (servers_.empty())
        servers_ = resolv_servers(slurp(o_.resolv));
    if (servers_.empty()) {
        cb(1, 0, "no nameserver");
        return;
    }
    std::unique_ptr<Lookup> l(new Lookup);
    l->id = obj_++;
    l->name = l->q = name;
    l->cbs.push_back(std::move(cb));
    Lookup* p = l.get();
    lookups_[p->id] = std::move(l);
    lookup_send(p);
}

void NetService::lookup_send(Lookup* l)
{
    if (l->fd >= 0) {
        if (l->ev)
            epoll_ctl(ep_, EPOLL_CTL_DEL, l->fd, nullptr);
        ::close(l->fd);
        l->fd = -1;
        l->ev = 0;
    }
    l->tcp = false;
    uint64_t v;
    if (!rand64(v)) {
        lookup_end(l, 1, 0, "no random bytes");
        return;
    }
    l->qid = (uint16_t)v;
    uint8_t q[512];
    size_t n = dns_query(q, sizeof q, l->qid, l->q);
    l->out.assign(q, q + n);
    l->fd = socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (l->fd < 0 || !n) {
        lookup_end(l, 1, 0, "socket");
        return;
    }
    for (int i = 0; i < 8; i++) {
        if (!rand64(v)) {
            lookup_end(l, 1, 0, "no random bytes");
            return;
        }
        sockaddr_in me = sock_addr(INADDR_ANY, 1024 + (int)(v % 64512));
        if (bind(l->fd, (sockaddr*)&me, sizeof me) == 0)
            break;
    }
    sockaddr_in a = sock_addr(servers_[l->si % servers_.size()], o_.dns_port);
    if (::connect(l->fd, (sockaddr*)&a, sizeof a) != 0 || ::send(l->fd, q, n, 0) != (ssize_t)n) {
        l->until = mono_ms();
        return;
    }
    {
        std::lock_guard<std::mutex> g(smu_);
        st_.dns_queries++;
    }
    l->until = mono_ms() + o_.dns_try_ms;
    arm(l->fd, tag(kTagDns, l->id), EPOLLIN, l->ev);
}

void NetService::lookup_tcp(Lookup* l)
{
    if (l->fd >= 0) {
        if (l->ev)
            epoll_ctl(ep_, EPOLL_CTL_DEL, l->fd, nullptr);
        ::close(l->fd);
        l->ev = 0;
    }
    l->tcp = true;
    std::vector<uint8_t> q = l->out;
    l->out.clear();
    l->out.push_back((uint8_t)(q.size() >> 8));
    l->out.push_back((uint8_t)q.size());
    l->out.insert(l->out.end(), q.begin(), q.end());
    l->out_at = 0;
    l->in.clear();
    l->fd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (l->fd < 0) {
        lookup_end(l, 1, 0, "socket");
        return;
    }
    sockaddr_in a = sock_addr(servers_[l->si % servers_.size()], o_.dns_port);
    if (::connect(l->fd, (sockaddr*)&a, sizeof a) != 0 && errno != EINPROGRESS) {
        l->until = mono_ms();
        return;
    }
    {
        std::lock_guard<std::mutex> g(smu_);
        st_.dns_tcp++;
    }
    l->until = mono_ms() + o_.dns_try_ms;
    arm(l->fd, tag(kTagDns, l->id), EPOLLOUT, l->ev);
}

void NetService::lookup_read(Lookup* l)
{
    uint8_t b[4096];
    const uint8_t* msg = nullptr;
    size_t mn = 0;
    if (l->tcp) {
        if (l->out_at < l->out.size()) {
            int err = 0;
            socklen_t len = sizeof err;
            getsockopt(l->fd, SOL_SOCKET, SO_ERROR, &err, &len);
            if (err) {
                l->until = mono_ms();
                return;
            }
            ssize_t k = ::send(l->fd, l->out.data() + l->out_at, l->out.size() - l->out_at, MSG_NOSIGNAL);
            if (k > 0)
                l->out_at += (size_t)k;
            if (l->out_at == l->out.size())
                arm(l->fd, tag(kTagDns, l->id), EPOLLIN, l->ev);
            return;
        }
        bool eof = false;
        for (;;) {
            ssize_t k = recv(l->fd, b, sizeof b, 0);
            if (k > 0) {
                l->in.insert(l->in.end(), b, b + k);
                if (l->in.size() > 65537) {
                    eof = true;
                    break;
                }
                continue;
            }
            if (k < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
                break;
            if (k < 0 && errno == EINTR)
                continue;
            eof = true;
            break;
        }
        if (l->in.size() < 2 || l->in.size() < 2 + (size_t)(l->in[0] << 8 | l->in[1])) {
            if (eof) {
                arm(l->fd, tag(kTagDns, l->id), 0, l->ev);
                l->until = mono_ms();
            }
            return;
        }
        msg = l->in.data() + 2;
        mn = (size_t)(l->in[0] << 8 | l->in[1]);
    }
    for (;;) {
        if (!l->tcp) {
            ssize_t k = recv(l->fd, b, sizeof b, 0);
            if (k < 0 && errno == EINTR)
                continue;
            if (k <= 0) {
                if (k < 0 && errno == ECONNREFUSED)
                    l->until = mono_ms();
                return;
            }
            msg = b;
            mn = (size_t)k;
        }
        DnsAnswer a;
        if (!dns_parse(msg, mn, l->qid, l->q, a)) {
            {
                std::lock_guard<std::mutex> g(smu_);
                st_.dns_ignored++;
            }
            if (l->tcp) {
                l->until = mono_ms();
                return;
            }
            continue;
        }
        if (a.truncated && !l->tcp) {
            lookup_tcp(l);
            return;
        }
        if (a.rcode == 3) {
            lookup_end(l, 1, 0, "no such host");
            return;
        }
        if (a.rcode != 0) {
            l->tries = o_.dns_tries;
            l->until = mono_ms();
            return;
        }
        if (!a.addrs.empty()) {
            if (a.ttl > 0)
                cache_[l->name] = {a.addrs, mono_ms() + (int64_t)std::min(a.ttl, kDnsTtlCapS) * 1000};
            lookup_end(l, 0, a.addrs[0], "");
            return;
        }
        if (!a.tail.empty()) {
            if (++l->depth > 8) {
                lookup_end(l, 1, 0, "cname chain too long");
                return;
            }
            l->q = a.tail;
            l->tries = 0;
            lookup_send(l);
            return;
        }
        lookup_end(l, 1, 0, "no address");
        return;
    }
}

void NetService::lookup_end(Lookup* l, int rc, uint32_t addr, const std::string& why)
{
    if (l->fd >= 0) {
        if (l->ev)
            epoll_ctl(ep_, EPOLL_CTL_DEL, l->fd, nullptr);
        ::close(l->fd);
    }
    auto cbs = std::move(l->cbs);
    std::string name = l->name;
    lookups_.erase(l->id);
    if (rc && !(sntp_late_ && name == o_.sntp_host))
        line("dns %s: %s", name.c_str(), why.c_str());
    for (auto& cb : cbs)
        cb(rc, addr, why);
}

void NetService::sntp_start()
{
    if (o_.sntp_host.empty() || sntp_done_)
        return;
    sntp_done_ = true;
    sntp_send();
}

void NetService::sntp_reset()
{
    sntp_done_ = false;
    sntp_got_ = false;
    sntp_held_ = false;
    sntp_retry_at_ = -1;
    sntp_miss_at_ = -1;
    sntp_retries_ = 0;
    sntp_late_ = 0;
}

void NetService::sntp_send()
{
    sntp_held_ = random_fd_ >= 0;
    if (sntp_held_)
        return;
    resolve(o_.sntp_host, [this](int rc, uint32_t addr, const std::string& why) {
        if (rc) {
            sntp_end(false, "dns " + why);
            return;
        }
        auto hit = cache_.find(o_.sntp_host);
        if (hit != cache_.end() && !hit->second.addrs.empty())
            addr = hit->second.addrs[sntp_retries_ % hit->second.addrs.size()];
        sntp_fd_ = socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
        sockaddr_in a = sock_addr(addr, o_.sntp_port);
        uint8_t q[kSntpBytes];
        if (!rand64(sntp_x_)) {
            sntp_end(false, "no random bytes");
            return;
        }
        sntp_request(q, sntp_x_);
        if (sntp_fd_ < 0 || ::connect(sntp_fd_, (sockaddr*)&a, sizeof a) != 0 ||
            ::send(sntp_fd_, q, sizeof q, 0) != (ssize_t)sizeof q) {
            sntp_end(false, "send");
            return;
        }
        sntp_until_ = mono_ms() + o_.sntp_ms;
        sntp_ev_ = 0;
        arm(sntp_fd_, tag(kTagSntp, 0), EPOLLIN, sntp_ev_);
    });
}

void NetService::sntp_read()
{
    if (sntp_fd_ < 0)
        return;
    uint8_t b[256];
    ssize_t k = recv(sntp_fd_, b, sizeof b, 0);
    if (k < 0 && (errno == EAGAIN || errno == EINTR))
        return;
    int64_t ms = 0;
    std::string why;
    if (k > 0 && sntp_parse(b, (size_t)k, sntp_x_, ms, why)) {
        if (clock_->sntp(ms))
            sntp_end(true, "");
        else
            sntp_end(false, "refused by the clock");
        return;
    }
    if (k > 0 && why == "originate")
        return;
    sntp_end(false, k > 0 ? why : "recv");
}

void NetService::sntp_end(bool ok, const std::string& why)
{
    if (sntp_fd_ >= 0) {
        if (sntp_ev_)
            epoll_ctl(ep_, EPOLL_CTL_DEL, sntp_fd_, nullptr);
        ::close(sntp_fd_);
        sntp_fd_ = -1;
    }
    sntp_ev_ = 0;
    sntp_until_ = -1;
    sntp_retry_at_ = -1;
    sntp_got_ = sntp_got_ || ok;
    if (!ok && (why == "no random bytes" || why == "dns no random bytes")) {
        sntp_retry_at_ = mono_ms() + kNetRandWaitMs;
    } else if (!ok) {
        bool miss = why == "no answer" || why == "send" || why == "recv" || why.compare(0, 4, "dns ") == 0;
        int64_t now = mono_ms();
        if (sntp_miss_at_ < 0)
            sntp_miss_at_ = now;
        if (miss && sntp_late_ == 0 && sntp_retries_ < o_.sntp_retry_ms.size()) {
            sntp_retry_at_ = std::max(now, sntp_miss_at_ + o_.sntp_retry_ms[sntp_retries_]);
        } else if (!o_.sntp_late_ms.empty()) {
            if (sntp_late_ == 0)
                line("no internet time at try %zu: %s", sntp_retries_ + 1, why.c_str());
            sntp_retry_at_ = now + o_.sntp_late_ms[std::min(sntp_late_, o_.sntp_late_ms.size() - 1)];
            sntp_late_++;
        }
        sntp_retries_++;
    }
    std::lock_guard<std::mutex> l(smu_);
    if (ok) {
        st_.sntp_ok++;
    } else {
        st_.sntp_bad++;
        st_.sntp_why = why;
    }
}

int64_t NetService::next_deadline() const
{
    int64_t at = -1;
    auto at_most = [&](int64_t t) {
        if (t >= 0 && (at < 0 || t < at))
            at = t;
    };
    for (auto& r : reqs_) {
        const Req& q = *r.second;
        at_most(q.until);
        if (q.r.queue_ms > 0 && q.slot < 0)
            at_most(q.queued_at + q.r.queue_ms);
        if (q.r.total_ms > 0 && q.started_at >= 0)
            at_most(q.started_at + q.r.total_ms);
    }
    for (auto& c : conns_)
        if (!c.second->owner && c.second->idle_at >= 0)
            at_most(c.second->idle_at + o_.idle_keep_ms);
    for (auto& l : lookups_)
        at_most(l.second->until);
    at_most(sntp_until_);
    at_most(sntp_retry_at_);
    if (tls_waits() && random_fd_ < 0)
        at_most(std::max<int64_t>(seed_at_, 0));
    return at;
}

void NetService::timers(int64_t now)
{
    std::vector<std::pair<uint64_t, const char*>> late;
    for (auto& r : reqs_) {
        const Req& q = *r.second;
        if (q.r.queue_ms > 0 && q.slot < 0 && now >= q.queued_at + q.r.queue_ms)
            late.push_back({r.first, "slot wait"});
        else if (q.r.total_ms > 0 && q.started_at >= 0 && now >= q.started_at + q.r.total_ms)
            late.push_back({r.first, "total"});
        else if (q.until >= 0 && now >= q.until)
            late.push_back({r.first, nullptr});
    }
    for (const auto& l : late) {
        auto it = reqs_.find(l.first);
        if (it != reqs_.end())
            finish(it->second.get(), NetResult::Timeout, l.second ? std::string(l.second) : it->second->why);
    }
    std::vector<uint64_t> idle;
    for (auto& c : conns_)
        if (!c.second->owner && c.second->idle_at >= 0 && now - c.second->idle_at >= o_.idle_keep_ms)
            idle.push_back(c.first);
    for (uint64_t id : idle) {
        auto it = conns_.find(id);
        if (it != conns_.end())
            close_conn(it->second.get(), true);
    }
    std::vector<uint64_t> dns;
    for (auto& l : lookups_)
        if (l.second->until >= 0 && now >= l.second->until)
            dns.push_back(l.first);
    for (uint64_t id : dns) {
        auto it = lookups_.find(id);
        if (it == lookups_.end())
            continue;
        Lookup* l = it->second.get();
        if (++l->tries >= o_.dns_tries) {
            l->tries = 0;
            if (++l->si >= servers_.size()) {
                lookup_end(l, 2, 0, "no answer");
                continue;
            }
        }
        lookup_send(l);
    }
    if (sntp_until_ >= 0 && now >= sntp_until_)
        sntp_end(false, "no answer");
    if (sntp_retry_at_ >= 0 && now >= sntp_retry_at_) {
        sntp_retry_at_ = -1;
        if (link_.load() && !off_ && sntp_fd_ < 0)
            sntp_send();
    }
}

}
