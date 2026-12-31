#include "server.h"

#include <algorithm>
#include <arpa/inet.h>
#include <cerrno>
#include <climits>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/epoll.h>
#include <sys/ioctl.h>
#include <sys/sendfile.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <string_view>
#include <unistd.h>

#include "../../core/clock.h"
#include "../../sys/usbalias.h"

namespace fd::web {

namespace {

constexpr uint64_t kAliasTag = ~0ull;

constexpr const char kSafe[] =
    "Content-Security-Policy: default-src 'self'; connect-src 'self'; img-src 'self' blob:; media-src 'self' blob:; "
    "base-uri 'none'; form-action 'none'; frame-ancestors 'none'\r\n"
    "Referrer-Policy: no-referrer\r\n"
    "X-Content-Type-Options: nosniff\r\n";

const char* reason(int code)
{
    switch (code) {
    case 200:
        return "OK";
    case 206:
        return "Partial Content";
    case 304:
        return "Not Modified";
    case 400:
        return "Bad Request";
    case 403:
        return "Forbidden";
    case 404:
        return "Not Found";
    case 405:
        return "Method Not Allowed";
    case 421:
        return "Misdirected Request";
    case 426:
        return "Upgrade Required";
    case 416:
        return "Range Not Satisfiable";
    case 431:
        return "Request Header Fields Too Large";
    case 500:
        return "Internal Server Error";
    default:
        return "Service Unavailable";
    }
}

std::string ip_text(uint32_t ip)
{
    in_addr a {};
    a.s_addr = ip;
    char b[INET_ADDRSTRLEN] = {};
    inet_ntop(AF_INET, &a, b, sizeof b);
    return b;
}

bool nonblock(int fd)
{
    int f = fcntl(fd, F_GETFL);
    return f >= 0 && fcntl(fd, F_SETFL, f | O_NONBLOCK) == 0;
}

bool again()
{
    return errno == EAGAIN || errno == EWOULDBLOCK;
}

bool hex_id(std::string_view s)
{
    if (s.size() != kStreamIdHex)
        return false;
    for (char c : s)
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')))
            return false;
    return true;
}

bool mime_ok(std::string_view s)
{
    if (s.empty() || s.size() > 127 || s.find('/') == std::string_view::npos)
        return false;
    for (unsigned char c : s)
        if (c < ' ' || c >= 0x7f)
            return false;
    return true;
}

bool read_at(int fd, uint8_t* p, size_t n, uint64_t at)
{
    return pread(fd, p, n, (off_t)at) == (ssize_t)n;
}

}

Server::Server(int listen, int ctl, int root, std::vector<File> files, Limits lim, int alias)
    : listen_(listen), ctl_(ctl), root_(root), alias_(alias), files_(std::move(files)), warned_(files_.size()),
      lim_(lim), scratch_(kBufMax)
{
    sockaddr_in a {};
    socklen_t al = sizeof a;
    if (getsockname(listen_, (sockaddr*)&a, &al) != 0 || a.sin_family != AF_INET || !a.sin_addr.s_addr) {
        fprintf(stderr, "funeos-web: the listen socket is not bound to an IPv4 address\n");
        return;
    }
    std::string ip = ip_text(a.sin_addr.s_addr);
    unsigned port = ntohs(a.sin_port);
    host_port_ = ip + ":" + std::to_string(port);
    host_ = port == 80 ? ip : host_port_;
    origin_ = "http://" + host_;
    if (alias_ >= 0) {
        sockaddr_in b {};
        socklen_t bl = sizeof b;
        if (getsockname(alias_, (sockaddr*)&b, &bl) != 0 || b.sin_family != AF_INET || !b.sin_addr.s_addr) {
            fprintf(stderr, "funeos-web: the alias socket is not bound to an IPv4 address\n");
            return;
        }
        std::string bip = ip_text(b.sin_addr.s_addr);
        unsigned bport = ntohs(b.sin_port);
        alias_host_port_ = bip + ":" + std::to_string(bport);
        alias_host_ = bport == 80 ? bip : alias_host_port_;
        moved_ = "HTTP/1.1 302 Found\r\nLocation: " + origin_ +
                 "/#usb\r\nCache-Control: no-store\r\nReferrer-Policy: no-referrer\r\nContent-Length: 0\r\n"
                 "Connection: close\r\n\r\n";
    }
    ep_ = epoll_create1(EPOLL_CLOEXEC);
    epoll_event e {};
    e.events = EPOLLIN;
    e.data.u64 = 0;
    bool on = ep_ >= 0 && nonblock(listen_) && epoll_ctl(ep_, EPOLL_CTL_ADD, listen_, &e) == 0;
    e.data.u64 = kAliasTag;
    on = on && (alias_ < 0 || (nonblock(alias_) && epoll_ctl(ep_, EPOLL_CTL_ADD, alias_, &e) == 0));
    e.data.u64 = 1;
    if (!on || epoll_ctl(ep_, EPOLL_CTL_ADD, ctl_, &e) != 0) {
        fprintf(stderr, "funeos-web: epoll: %s\n", strerror(errno));
        return;
    }
    ok_ = true;
}

Server::~Server()
{
    for (auto& c : conns_)
        kill(*c);
    for (Stream& s : streams_)
        ::close(s.fd);
    if (ep_ >= 0)
        ::close(ep_);
}

bool Server::step(int timeout_ms)
{
    if (!ok_ || stop_)
        return false;
    now_ = clock_ms(CLOCK_MONOTONIC);
    epoll_event ev[16];
    int n = epoll_wait(ep_, ev, 16, wait_ms(timeout_ms));
    if (n < 0 && errno != EINTR) {
        fault(std::string("epoll_wait: ") + strerror(errno));
        return false;
    }
    now_ = clock_ms(CLOCK_MONOTONIC);
    for (int i = 0; i < n && !stop_; i++) {
        uint64_t t = ev[i].data.u64;
        if (t == 0 || t == kAliasTag) {
            if (!accept_off_)
                accept_all(t ? alias_ : listen_, t != 0);
        } else if (t == 1) {
            ctl_read();
        } else if (Conn* c = find(t >> 1)) {
            if (t & 1)
                on_link(*c, ev[i].events);
            else
                on_tcp(*c, ev[i].events);
            if (!c->dead)
                drive(*c);
        }
    }
    expire();
    conns_.erase(std::remove_if(conns_.begin(), conns_.end(), [](const std::unique_ptr<Conn>& c) { return c->dead; }),
                 conns_.end());
    return !stop_;
}

int Server::run()
{
    while (step(-1)) {
    }
    return code_;
}

int Server::conns() const
{
    int n = 0;
    for (const auto& c : conns_)
        n += !c->dead && !c->refused;
    return n;
}

size_t Server::held() const
{
    size_t n = 0;
    for (const auto& c : conns_)
        if (!c->dead)
            n += c->rx.size() + c->tx.size() + c->up.size();
    return n;
}

Server::Conn* Server::find(uint64_t id)
{
    for (auto& c : conns_)
        if (c->id == id && !c->dead)
            return c.get();
    return nullptr;
}

int64_t Server::due(const Conn& c) const
{
    if (c.state == State::Closing)
        return c.since + lim_.linger_ms;
    int64_t t = c.last + (c.state == State::Http && c.shared ? lim_.stall_ms : lim_.idle_ms);
    return heading(c) ? std::min(t, c.head_at + lim_.head_ms) : t;
}

int Server::wait_ms(int timeout_ms) const
{
    int64_t t = timeout_ms < 0 ? INT64_MAX : timeout_ms;
    for (const auto& p : conns_) {
        const Conn& c = *p;
        if (c.dead || c.state == State::Ws)
            continue;
        t = std::min(t, std::max<int64_t>(0, due(c) - now_));
    }
    if (accept_off_)
        t = std::min(t, std::max<int64_t>(0, accept_at_ - now_));
    for (const Stream& s : streams_)
        if (s.owe)
            t = std::min<int64_t>(t, kTellRetryMs);
    return t == INT64_MAX ? -1 : (int)std::min<int64_t>(t, INT_MAX);
}

void Server::fault(const std::string& what)
{
    fprintf(stderr, "funeos-web: %s\n", what.c_str());
    code_ = 1;
    stop_ = true;
}

void Server::accept_all(int fd, bool alias)
{
    for (int i = 0; i < 16; i++) {
        sockaddr_in a {};
        socklen_t al = sizeof a;
        int s = accept4(fd, (sockaddr*)&a, &al, SOCK_NONBLOCK | SOCK_CLOEXEC);
        int e = errno;
        if (s < 0 && (e == EINTR || e == ECONNABORTED))
            continue;
        if (s < 0 && again())
            return;
        if (s < 0 && (e == EBADF || e == EINVAL || e == ENOTSOCK)) {
            fault(std::string("accept: ") + strerror(e));
            return;
        }
        if (s < 0) {
            if (e != accept_err_) {
                accept_err_ = e;
                fprintf(stderr, "funeos-web: accept: %s\n", strerror(e));
            }
            accept_at_ = now_ + kAcceptPauseMs;
            listen_on(false);
            return;
        }
        accept_err_ = 0;
        if (a.sin_family != AF_INET) {
            ::close(s);
            continue;
        }
        admit(s, a.sin_addr.s_addr, alias);
    }
}

void Server::listen_on(bool on)
{
    int op = on ? EPOLL_CTL_ADD : EPOLL_CTL_DEL;
    epoll_event e {};
    e.events = EPOLLIN;
    e.data.u64 = 0;
    bool ok = epoll_ctl(ep_, op, listen_, &e) == 0;
    e.data.u64 = kAliasTag;
    ok = ok && (alias_ < 0 || epoll_ctl(ep_, op, alias_, &e) == 0);
    if (!ok)
        fault(std::string("epoll: ") + strerror(errno));
    accept_off_ = !on;
}

void Server::admit(int s, uint32_t ip, bool alias)
{
    int b = kSockBuf;
    if (lim_.sockopt(s, SOL_SOCKET, SO_SNDBUF, &b, sizeof b) != 0 ||
        lim_.sockopt(s, SOL_SOCKET, SO_RCVBUF, &b, sizeof b) != 0) {
        if (errno != buf_err_) {
            buf_err_ = errno;
            fprintf(stderr, "funeos-web: socket buffers: %s\n", strerror(errno));
        }
        ::close(s);
        return;
    }
    buf_err_ = 0;
    int all = 0, same = 0, refused = 0;
    for (const auto& c : conns_)
        if (!c->dead && c->refused) {
            refused++;
        } else if (!c->dead) {
            all++;
            same += c->ip == ip;
        }
    bool full = false;
    if (same >= kConnPerIp) {
        full = !evict(ip, true);
        all -= !full;
    }
    if (!full && all >= lim_.conns)
        full = !evict(ip, false);
    if (full && refused >= kRefuseMax) {
        ::close(s);
        return;
    }
    auto c = std::make_unique<Conn>();
    c->refused = full;
    c->alias = alias;
    c->id = next_++;
    c->fd = s;
    c->ip = ip;
    c->last = now_;
    c->fd_mask = EPOLLIN;
    epoll_event e {};
    e.events = EPOLLIN;
    e.data.u64 = c->id << 1;
    if (epoll_ctl(ep_, EPOLL_CTL_ADD, s, &e) != 0) {
        ::close(s);
        return;
    }
    conns_.push_back(std::move(c));
    if (full) {
        Conn& r = *conns_.back();
        respond(r, 503, true);
        drive(r);
    }
}

bool Server::evict(uint32_t ip, bool same_ip)
{
    Conn* old = nullptr;
    int best = 0;
    for (auto& c : conns_) {
        int k = same_ip && c->ip != ip ? 0 : spare(*c);
        if (k > best) {
            old = c.get();
            best = k;
        }
    }
    if (old)
        kill(*old);
    return old;
}

void Server::ctl_read()
{
    for (;;) {
        char buf[256];
        alignas(cmsghdr) char cb[CMSG_SPACE(sizeof(int) * 4)];
        iovec iv {buf, sizeof buf};
        msghdr m {};
        m.msg_iov = &iv;
        m.msg_iovlen = 1;
        m.msg_control = cb;
        m.msg_controllen = sizeof cb;
        ssize_t n = recvmsg(ctl_, &m, MSG_DONTWAIT | MSG_CMSG_CLOEXEC);
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0 && again())
            return;
        if (n < 0) {
            fault(std::string("control socket: ") + strerror(errno));
            return;
        }
        std::vector<int> fds;
        for (cmsghdr* h = CMSG_FIRSTHDR(&m); h; h = CMSG_NXTHDR(&m, h))
            if (h->cmsg_level == SOL_SOCKET && h->cmsg_type == SCM_RIGHTS)
                for (size_t i = 0; i < (h->cmsg_len - CMSG_LEN(0)) / sizeof(int); i++) {
                    int f;
                    memcpy(&f, CMSG_DATA(h) + i * sizeof(int), sizeof f);
                    fds.push_back(f);
                }
        if (n == 0 && fds.empty()) {
            stop_ = true;
            return;
        }
        std::string msg(buf, (size_t)n);
        if (!(m.msg_flags & (MSG_TRUNC | MSG_CTRUNC)) &&
            (!msg.compare(0, 7, "stream ") || !msg.compare(0, 4, "end ") || msg == "drop")) {
            if (!ctl_stream(msg, fds)) {
                for (int f : fds)
                    ::close(f);
                fault("a stream message out of the protocol");
                return;
            }
            continue;
        }
        bool link = msg == "ok" && fds.size() == 1, full = msg == "full" && fds.empty();
        int type = 0;
        socklen_t tl = sizeof type;
        if (link && (getsockopt(fds[0], SOL_SOCKET, SO_TYPE, &type, &tl) != 0 || type != SOCK_STREAM ||
                     !nonblock(fds[0])))
            link = false;
        if ((m.msg_flags & (MSG_TRUNC | MSG_CTRUNC)) || opens_.empty() || (!link && !full)) {
            for (int f : fds)
                ::close(f);
            fault("a control message out of turn");
            return;
        }
        Conn* c = find(opens_.front());
        opens_.pop_front();
        if (!c || c->state != State::Open) {
            for (int f : fds)
                ::close(f);
            continue;
        }
        if (full) {
            c->state = State::Http;
            respond(*c, 503, true);
        } else {
            c->link = fds[0];
            c->state = State::Ws;
            c->tx += "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                     "Sec-WebSocket-Accept: " +
                     c->accept + "\r\nSec-WebSocket-Protocol: " + kSubprotocol + "\r\n\r\n";
        }
        drive(*c);
    }
}

bool Server::ctl_stream(const std::string& msg, const std::vector<int>& fds)
{
    if (msg == "drop") {
        if (!fds.empty())
            return false;
        while (!streams_.empty())
            end_stream(streams_.front().id);
        ssize_t n = send(ctl_, "dropped", 7, MSG_DONTWAIT | MSG_NOSIGNAL);
        if (n < 0 && (errno == EPIPE || errno == ECONNRESET))
            stop_ = true;
        else if (n != 7)
            fault(std::string("control socket: ") + (n < 0 ? strerror(errno) : "short send"));
        return true;
    }
    if (!msg.compare(0, 4, "end ")) {
        if (!fds.empty() || !hex_id(std::string_view(msg).substr(4)))
            return false;
        end_stream(msg.substr(4));
        return true;
    }
    std::string_view v(msg);
    v.remove_prefix(7);
    size_t a = v.find(' '), b = a == std::string_view::npos ? a : v.find(' ', a + 1);
    size_t e = b == std::string_view::npos ? b : v.find(' ', b + 1);
    if (fds.size() != 1 || e == std::string_view::npos)
        return false;
    std::string id(v.substr(0, a)), size(v.substr(a + 1, b - a - 1)), ip(v.substr(b + 1, e - b - 1));
    std::string mime(v.substr(e + 1));
    in_addr addr {};
    char text[INET_ADDRSTRLEN] = {};
    struct stat st;
    if (!hex_id(id) || size.empty() || size.size() > 19 || size.find_first_not_of("0123456789") != std::string::npos ||
        !mime_ok(mime) || inet_pton(AF_INET, ip.c_str(), &addr) != 1 || !inet_ntop(AF_INET, &addr, text, sizeof text) ||
        ip != text || stream(id) || (int)streams_.size() >= kStreamMax || fstat(fds[0], &st) != 0 ||
        !S_ISREG(st.st_mode) || std::to_string((uint64_t)st.st_size) != size ||
        (fcntl(fds[0], F_GETFL) & O_ACCMODE) != O_RDONLY)
        return false;
    Stream s;
    s.id = id;
    s.mime = mime;
    s.fd = fds[0];
    s.ip = addr.s_addr;
    s.size = (uint64_t)st.st_size;
    s.save = mime == kFileMime;
    s.file = s.save || mime == kPhotoMime;
    cut(s);
    streams_.push_back(s);
    return true;
}

void Server::cut(Stream& s)
{
    s.length = s.size;
    uint8_t h[10];
    if (!read_at(s.fd, h, sizeof h, 0))
        return;
    std::vector<std::pair<uint64_t, uint64_t>> keep;
    auto add = [&](uint64_t a, uint64_t n) {
        if (!keep.empty() && keep.back().first + keep.back().second == a)
            keep.back().second += n;
        else
            keep.push_back({a, n});
    };
    uint64_t at = 0, flag_at = 0;
    uint8_t flag = 0, mask = 0xe0, sync = 0xe0;
    bool patch = false;
    if (s.mime == "audio/mpeg") {
        if (memcmp(h, "ID3", 3) || h[3] < 2 || h[3] > 4 || h[4] == 0xff || ((h[6] | h[7] | h[8] | h[9]) & 0x80))
            return;
        at = 10 + ((uint64_t)h[6] << 21 | (uint64_t)h[7] << 14 | (uint64_t)h[8] << 7 | h[9]) +
             (h[3] == 4 && (h[5] & 0x10) ? 10 : 0);
    } else if (s.mime == "audio/flac") {
        if (memcmp(h, "fLaC", 4))
            return;
        add(0, 4);
        at = 4;
        mask = 0xfe;
        sync = 0xf8;
        bool last = false, dropped = false, gone = false;
        for (int i = 0; !last; i++) {
            uint8_t b[4];
            if (i == kHeadBlocks || !read_at(s.fd, b, sizeof b, at))
                return;
            int type = b[0] & 0x7f;
            uint64_t n = 4 + ((uint64_t)b[1] << 16 | (uint64_t)b[2] << 8 | b[3]);
            if ((type == 0) != (i == 0) || type == 127 || n > s.size - at)
                return;
            last = b[0] & 0x80;
            gone = type == 1 || type == 6;
            dropped = dropped || gone;
            if (!gone) {
                add(at, n);
                flag_at = at;
                flag = b[0] | 0x80;
            }
            at += n;
        }
        if (!dropped)
            return;
        patch = gone;
    } else {
        return;
    }
    uint8_t b[2];
    if (at >= s.size || !read_at(s.fd, b, sizeof b, at) || b[0] != 0xff || (b[1] & mask) != sync)
        return;
    uint64_t head = 0;
    for (const auto& k : keep)
        head += k.second;
    add(at, s.size - at);
    s.keep = std::move(keep);
    s.head = head;
    s.length = head + s.size - at;
    s.patch = patch;
    s.flag_at = flag_at;
    s.flag = flag;
}

uint64_t Server::place(const Stream& s, uint64_t at, uint64_t& run) const
{
    if (s.keep.empty()) {
        run = s.size - at;
        return at;
    }
    for (const auto& k : s.keep) {
        if (at < k.second) {
            uint64_t f = k.first + at;
            run = k.second - at;
            if (s.patch && s.flag_at >= f && s.flag_at - f < run)
                run = s.flag_at == f ? 1 : s.flag_at - f;
            return f;
        }
        at -= k.second;
    }
    run = 0;
    return s.size;
}

Server::Stream* Server::stream(const std::string& id)
{
    for (Stream& s : streams_)
        if (s.id == id)
            return &s;
    return nullptr;
}

bool Server::live(const Conn& c) const
{
    for (const Stream& s : streams_)
        if (!c.stream.empty() && s.id == c.stream)
            return true;
    return false;
}

bool Server::heading(const Conn& c) const
{
    return c.state == State::Http && !c.rx.empty() && c.tx.empty() && c.file < 0;
}

int Server::spare(const Conn& c) const
{
    if (c.dead || c.refused || c.state == State::Ws || live(c))
        return 0;
    if (c.state == State::Closing)
        return c.tx.empty() && c.file < 0 ? 2 : 0;
    if (c.state == State::Open)
        return now_ - c.since >= lim_.head_ms;
    if (!c.tx.empty() || c.file >= 0)
        return now_ - c.serve_at >= lim_.serve_ms;
    if (!c.rx.empty())
        return now_ - c.head_at >= lim_.head_ms;
    int queued = 0;
    if (ioctl(c.fd, FIONREAD, &queued) != 0 || queued > 0)
        return 0;
    return c.answered || now_ - c.last >= lim_.quiet_ms ? 2 : 0;
}

void Server::end_stream(const std::string& id)
{
    for (auto& c : conns_)
        if (!c->dead && c->stream == id) {
            if (c->shared && c->file >= 0)
                kill(*c);
            c->stream.clear();
        }
    for (size_t i = 0; i < streams_.size(); i++)
        if (streams_[i].id == id) {
            ::close(streams_[i].fd);
            streams_.erase(streams_.begin() + (long)i);
            return;
        }
}

void Server::count(Stream& s, uint64_t a, uint64_t b)
{
    if (s.file) {
        s.served = b;
        return;
    }
    std::vector<std::pair<uint64_t, uint64_t>>& g = s.got;
    size_t i = 0;
    while (i < g.size() && g[i].second < a)
        i++;
    size_t j = i;
    uint64_t lo = a, hi = b, was = 0;
    for (; j < g.size() && g[j].first <= b; j++) {
        lo = std::min(lo, g[j].first);
        hi = std::max(hi, g[j].second);
        was += g[j].second - g[j].first;
    }
    if (i == j && g.size() >= kStreamSpans) {
        size_t k = i == g.size() || (i > 0 && a - g[i - 1].second <= g[i].first - b) ? i - 1 : i;
        g[k].first = std::min(g[k].first, a);
        g[k].second = std::max(g[k].second, b);
        s.served += b - a;
        return;
    }
    g.erase(g.begin() + (long)i, g.begin() + (long)j);
    g.insert(g.begin() + (long)i, {lo, hi});
    s.served += hi - lo - was;
}

bool Server::report(Stream& s, const std::string& msg)
{
    ssize_t n = send(ctl_, msg.data(), msg.size(), MSG_DONTWAIT | MSG_NOSIGNAL);
    s.owe = n != (ssize_t)msg.size();
    if (n < 0 && (errno == EPIPE || errno == ECONNRESET))
        stop_ = true;
    else if (n < 0 && !again())
        fault(std::string("control socket: ") + strerror(errno));
    return !s.owe;
}

void Server::tell(Stream& s)
{
    bool head = !s.got.empty() && !s.got[0].first && s.got[0].second >= s.head;
    s.told_at = now_;
    if (report(s, "served " + s.id + " " + std::to_string(s.served + (head ? s.size - s.length : 0))))
        s.told = s.served;
}

void Server::on_tcp(Conn& c, uint32_t ev)
{
    if (ev & (EPOLLHUP | EPOLLERR))
        kill(c);
    else if (ev & EPOLLIN)
        read_tcp(c);
}

void Server::on_link(Conn& c, uint32_t ev)
{
    if (c.state != State::Ws)
        return;
    if (ev & EPOLLOUT)
        pump(c);
    if (ev & (EPOLLIN | EPOLLHUP | EPOLLERR))
        read_link(c);
}

void Server::drive(Conn& c)
{
    while (!c.dead && !stop_) {
        bool again = false;
        if (c.state == State::Http && c.tx.empty() && c.file < 0) {
            if (c.close)
                closing(c);
            else if (!(again = next_request(c)) && c.eof)
                closing(c);
        }
        if (c.state == State::Ws)
            pump(c);
        if (c.dead || stop_)
            return;
        size_t tx = c.tx.size();
        bool sending = c.file >= 0;
        write_tcp(c);
        if (!c.dead && (tx || sending) && c.tx.empty() && c.file < 0 && !c.rx.empty())
            c.head_at = now_;
        if (c.tx.size() < tx || (sending && c.file < 0))
            again = true;
        if (!again)
            break;
    }
    if (c.dead)
        return;
    if (c.state == State::Closing && c.tx.empty() && c.file < 0) {
        if (c.eof) {
            kill(c);
            return;
        }
        if (!c.shut)
            shutdown(c.fd, SHUT_WR);
        c.shut = true;
    }
    arm(c);
}

bool Server::next_request(Conn& c)
{
    Request r;
    size_t used = 0;
    Head h = head_parse(c.rx.data(), c.rx.size(), r, used);
    if (h == Head::More)
        return false;
    if (h == Head::Big) {
        respond(c, 431, true);
    } else if (h == Head::Bad) {
        respond(c, 400, true);
    } else {
        c.rx.erase(0, used);
        c.answered = true;
        c.serve_at = now_;
        c.head_at = c.rx.empty() ? 0 : now_;
        if (c.alias)
            redirect(c, r);
        else
            serve(c, r);
    }
    return true;
}

void Server::redirect(Conn& c, const Request& r)
{
    if ((r.method != "GET" && r.method != "HEAD") || r.body) {
        respond(c, 405, true, "Allow: GET, HEAD\r\n");
    } else if (r.host != alias_host_ && r.host != alias_host_port_ && r.host != kUsbName) {
        respond(c, 421, true);
    } else if (!r.upgrade.empty()) {
        respond(c, 400, true);
    } else {
        c.tx += moved_;
        c.close = true;
    }
}

void Server::serve(Conn& c, const Request& r)
{
    bool head = r.method == "HEAD", close = !r.minor || has_token(r.connection, "close");
    if ((r.method != "GET" && !head) || r.body) {
        respond(c, 405, true, "Allow: GET, HEAD\r\n");
        return;
    }
    if (r.host != host_ && r.host != host_port_) {
        respond(c, 421, true);
        return;
    }
    if (!r.upgrade.empty()) {
        if (r.target != "/link" || !has_token(r.upgrade, "websocket"))
            respond(c, 404, true);
        else if (head || !r.minor || !has_token(r.connection, "upgrade"))
            respond(c, 400, true);
        else if (r.origin != origin_)
            respond(c, 403, true);
        else if (r.version != "13")
            respond(c, 426, true, "Sec-WebSocket-Version: 13\r\n");
        else if (!ws_key_ok(r.key) || !has_token(r.protocol, kSubprotocol))
            respond(c, 400, true);
        else
            upgrade(c, r);
        return;
    }
    if (!r.target.compare(0, 3, "/s/")) {
        serve_stream(c, r, head, close);
        return;
    }
    size_t i = 0;
    while (i < files_.size() && files_[i].name != r.target)
        i++;
    if (i == files_.size()) {
        respond(c, 404, close);
        return;
    }
    const File* f = &files_[i];
    std::string tag = "ETag: \"" + f->etag + "\"\r\nCache-Control: no-cache\r\n" + kSafe;
    if (close)
        tag += "Connection: close\r\n";
    c.close = close;
    if (etag_match(r.match, f->etag)) {
        c.tx += "HTTP/1.1 304 Not Modified\r\n" + tag + "\r\n";
        return;
    }
    int fd = openat(root_, f->path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    struct stat st;
    if (fd < 0 || fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || (uint64_t)st.st_size != f->size) {
        if (!warned_[i])
            fprintf(stderr, "funeos-web: %s does not match web/manifest\n", f->path.c_str());
        warned_[i] = true;
        if (fd >= 0)
            ::close(fd);
        respond(c, 404, close);
        return;
    }
    c.tx += "HTTP/1.1 200 OK\r\nContent-Type: " + f->type + "\r\nContent-Length: " + std::to_string(f->size) + "\r\n";
    if (f->path.size() > 3 && !f->path.compare(f->path.size() - 3, 3, ".gz"))
        c.tx += "Content-Encoding: gzip\r\n";
    c.tx += tag + "\r\n";
    if (head) {
        ::close(fd);
        return;
    }
    c.file = fd;
    c.file_off = 0;
    c.file_left = f->size;
}

void Server::serve_stream(Conn& c, const Request& r, bool head, bool close)
{
    Stream* s = stream(r.target.substr(3));
    if (!s || s->ip != c.ip) {
        respond(c, 404, close);
        return;
    }
    uint64_t from = 0, to = 0;
    Range k = range_parse(r.range, s->length, from, to);
    std::string tag = std::string("Accept-Ranges: bytes\r\nCache-Control: no-store\r\n") + kSafe;
    if (s->save)
        tag += "Content-Disposition: attachment\r\n";
    if (close)
        tag += "Connection: close\r\n";
    c.close = close;
    if (k == Range::Bad) {
        c.tx += "HTTP/1.1 416 Range Not Satisfiable\r\nContent-Range: bytes */" + std::to_string(s->length) +
                "\r\nContent-Length: 0\r\n" + tag + "\r\n";
        return;
    }
    if (k == Range::Whole) {
        from = 0;
        to = s->length ? s->length - 1 : 0;
    }
    uint64_t n = s->length ? to - from + 1 : 0;
    c.tx += k == Range::Part ? "HTTP/1.1 206 Partial Content\r\nContent-Range: bytes " + std::to_string(from) + "-" +
                                   std::to_string(to) + "/" + std::to_string(s->length) + "\r\n"
                             : std::string("HTTP/1.1 200 OK\r\n");
    c.tx += "Content-Type: " + s->mime + "\r\nContent-Length: " + std::to_string(n) + "\r\n" + tag + "\r\n";
    if (head || !n)
        return;
    Conn* old = nullptr;
    int serving = 0;
    for (auto& o : conns_)
        if (o.get() != &c && !o->dead && o->shared && o->stream == s->id) {
            serving++;
            if (!old || o->id < old->id)
                old = o.get();
        }
    if (serving >= (s->file ? kFileConns : kStreamConns))
        kill(*old);
    if (s->file) {
        s->served = from;
        s->told = UINT64_MAX;
        s->told_at = 0;
        s->open = true;
    }
    c.stream = s->id;
    c.file = s->fd;
    c.shared = true;
    c.file_off = from;
    c.file_left = n;
}

void Server::upgrade(Conn& c, const Request& r)
{
    std::string accept = ws_accept(r.key);
    if (accept.empty()) {
        fprintf(stderr, "funeos-web: the WebSocket accept hash failed\n");
        respond(c, 500, true);
        return;
    }
    std::string msg = "open " + ip_text(c.ip);
    ssize_t n = send(ctl_, msg.data(), msg.size(), MSG_DONTWAIT | MSG_NOSIGNAL);
    if (n == (ssize_t)msg.size()) {
        c.accept = std::move(accept);
        c.state = State::Open;
        c.since = now_;
        opens_.push_back(c.id);
    } else if (n < 0 && (errno == EPIPE || errno == ECONNRESET)) {
        stop_ = true;
    } else if (n < 0 && !again()) {
        fault(std::string("control socket: ") + strerror(errno));
    } else {
        respond(c, 503, true);
    }
}

void Server::respond(Conn& c, int code, bool close, const char* extra)
{
    c.tx += "HTTP/1.1 " + std::to_string(code) + " " + reason(code) + "\r\n" + kSafe + "Content-Length: 0\r\n" + extra;
    if (close)
        c.tx += "Connection: close\r\n";
    c.tx += "\r\n";
    c.close = c.close || close;
}

void Server::frame(Conn& c, uint8_t op, const void* p, size_t n)
{
    uint8_t h[10];
    c.tx.append((const char*)h, ws_frame(h, op, n));
    c.tx.append((const char*)p, n);
}

void Server::pump(Conn& c)
{
    for (;;) {
        size_t sent = flush_up(c), used = 0;
        if (c.state != State::Ws)
            return;
        if (c.tx.size() < kBufMax) {
            WsIn in;
            used = c.ws.feed((const uint8_t*)c.rx.data(), c.rx.size(), kBufMax - c.up.size(), in);
            c.rx.erase(0, used);
            c.up += in.data;
            for (const std::string& p : in.pings)
                frame(c, kWsPong, p.data(), p.size());
            if (in.fail || in.closed) {
                ws_close(c, in.fail ? in.fail : 1000);
                return;
            }
        }
        if (!used && !sent)
            return;
    }
}

size_t Server::flush_up(Conn& c)
{
    size_t sent = 0;
    while (!c.up.empty()) {
        ssize_t n = send(c.link, c.up.data(), c.up.size(), MSG_DONTWAIT | MSG_NOSIGNAL);
        if (n > 0) {
            c.up.erase(0, (size_t)n);
            sent += (size_t)n;
        } else if (n < 0 && again()) {
            break;
        } else if (!(n < 0 && errno == EINTR)) {
            ws_close(c, 1000);
            break;
        }
    }
    return sent;
}

void Server::read_tcp(Conn& c)
{
    for (;;) {
        bool discard = c.state == State::Closing;
        if (!discard && (c.state == State::Open || c.rx.size() >= kRxMax))
            return;
        size_t want = discard ? scratch_.size() : kRxMax - c.rx.size();
        ssize_t n = recv(c.fd, scratch_.data(), want, MSG_DONTWAIT);
        if (n > 0) {
            if (!discard && c.rx.empty())
                c.head_at = now_;
            if (!discard)
                c.rx.append((const char*)scratch_.data(), (size_t)n);
            c.last = now_;
        } else if (n < 0 && again()) {
            return;
        } else if (n == 0 && c.state == State::Http) {
            c.eof = true;
            return;
        } else if (!(n < 0 && errno == EINTR)) {
            kill(c);
            return;
        }
    }
}

void Server::read_link(Conn& c)
{
    while (c.state == State::Ws && c.tx.size() < kBufMax) {
        size_t want = std::min<size_t>(kBufMax - c.tx.size(), 0xffff);
        ssize_t n = recv(c.link, scratch_.data(), want, MSG_DONTWAIT);
        if (n > 0)
            frame(c, kWsBinary, scratch_.data(), (size_t)n);
        else if (n < 0 && again())
            return;
        else if (!(n < 0 && errno == EINTR))
            ws_close(c, 1000);
    }
}

void Server::write_tcp(Conn& c)
{
    while (!c.tx.empty()) {
        ssize_t n = send(c.fd, c.tx.data(), c.tx.size(), MSG_DONTWAIT | MSG_NOSIGNAL);
        if (n > 0) {
            c.tx.erase(0, (size_t)n);
            c.last = now_;
        } else if (n < 0 && again()) {
            return;
        } else if (!(n < 0 && errno == EINTR)) {
            kill(c);
            return;
        }
    }
    while (c.file >= 0) {
        if (!c.file_left) {
            if (!c.shared)
                ::close(c.file);
            c.file = -1;
            c.shared = false;
            c.stream.clear();
            return;
        }
        Stream* s = c.shared ? stream(c.stream) : nullptr;
        uint64_t run = c.file_left, at = s ? place(*s, c.file_off, run) : c.file_off;
        off_t o = (off_t)at;
        ssize_t n = s && s->patch && at == s->flag_at
                        ? send(c.fd, &s->flag, 1, MSG_DONTWAIT | MSG_NOSIGNAL)
                        : sendfile(c.fd, c.file, &o, (size_t)std::min<uint64_t>(std::min(run, c.file_left), kBufMax));
        if (n > 0) {
            if (s)
                count(*s, c.file_off, c.file_off + (uint64_t)n);
            c.file_off += (uint64_t)n;
            c.file_left -= (uint64_t)n;
            c.last = now_;
        } else if (n < 0 && again()) {
            return;
        } else if (!(n < 0 && errno == EINTR)) {
            kill(c);
            return;
        }
    }
}

void Server::ws_close(Conn& c, uint16_t code)
{
    if (c.link >= 0)
        ::close(c.link);
    c.link = -1;
    c.link_armed = false;
    c.up.clear();
    uint8_t p[2] = {(uint8_t)(code >> 8), (uint8_t)code};
    frame(c, kWsClose, p, sizeof p);
    closing(c);
}

void Server::closing(Conn& c)
{
    c.state = State::Closing;
    c.since = now_;
    c.rx.clear();
}

void Server::kill(Conn& c)
{
    if (c.shared)
        c.file = -1;
    c.shared = false;
    c.stream.clear();
    for (int* f : {&c.fd, &c.link, &c.file})
        if (*f >= 0) {
            ::close(*f);
            *f = -1;
        }
    c.dead = true;
}

void Server::arm(Conn& c)
{
    uint32_t m = 0;
    if (!c.eof && (c.state == State::Closing ||
                   ((c.state == State::Http || c.state == State::Ws) && c.rx.size() < kRxMax)))
        m |= EPOLLIN;
    if (!c.tx.empty() || c.file >= 0)
        m |= EPOLLOUT;
    epoll_event e {};
    if (m != c.fd_mask) {
        e.events = m;
        e.data.u64 = c.id << 1;
        if (epoll_ctl(ep_, EPOLL_CTL_MOD, c.fd, &e) != 0) {
            kill(c);
            return;
        }
        c.fd_mask = m;
    }
    if (c.link < 0)
        return;
    uint32_t l = 0;
    if (c.tx.size() < kBufMax)
        l |= EPOLLIN;
    if (!c.up.empty())
        l |= EPOLLOUT;
    e.events = l;
    e.data.u64 = c.id << 1 | 1;
    int rc = 0;
    if (!l && c.link_armed)
        rc = epoll_ctl(ep_, EPOLL_CTL_DEL, c.link, &e);
    else if (l && !c.link_armed)
        rc = epoll_ctl(ep_, EPOLL_CTL_ADD, c.link, &e);
    else if (l && l != c.link_mask)
        rc = epoll_ctl(ep_, EPOLL_CTL_MOD, c.link, &e);
    if (rc != 0) {
        kill(c);
        return;
    }
    c.link_armed = l;
    c.link_mask = l;
}

void Server::expire()
{
    if (accept_off_ && now_ >= accept_at_)
        listen_on(true);
    for (auto& p : conns_) {
        Conn& c = *p;
        if (c.dead || c.state == State::Ws)
            continue;
        if (now_ >= due(c))
            kill(c);
    }
    for (Stream& s : streams_) {
        bool sending = false;
        for (const auto& c : conns_)
            sending = sending || (!c->dead && c->shared && c->stream == s.id);
        bool due = s.file ? now_ - s.told_at >= kFileTellMs : s.served - s.told >= kServedStep;
        if (s.served != s.told && (!sending || due) && !stop_)
            tell(s);
        if (s.open && !sending && s.served == s.told && !stop_)
            s.open = !report(s, "left " + s.id);
    }
}

}
