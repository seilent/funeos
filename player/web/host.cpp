#include "host.h"

#include <arpa/inet.h>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <net/if.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/epoll.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "../core/log.h"
#include "../core/logevent.h"
#include "../lib/util.h"
#include "../link/server.h"
#include "../link/webauth.h"
#include "../sys/usbalias.h"
#include "cardfs.h"

namespace fd {

std::string web_exit_text(int st)
{
    if (st < 0)
        return strerror(ECHILD);
    if (WIFEXITED(st))
        return "exit " + std::to_string(WEXITSTATUS(st));
    if (WIFSIGNALED(st))
        return "signal " + std::to_string(WTERMSIG(st));
    return "gone";
}

std::string web_hex(const std::string& raw)
{
    static const char* d = "0123456789abcdef";
    std::string s;
    for (unsigned char ch : raw) {
        s += d[ch >> 4];
        s += d[ch & 15];
    }
    return s;
}

namespace {

bool stream_id(const std::string& hex, std::string& id)
{
    if (hex.size() != 32 || hex.find_first_not_of("0123456789abcdef") != std::string::npos)
        return false;
    id.clear();
    for (size_t i = 0; i < hex.size(); i += 2)
        id.push_back((char)strtol(hex.substr(i, 2).c_str(), nullptr, 16));
    return true;
}

bool left_line(const std::string& msg, std::string& id)
{
    return !msg.compare(0, 5, "left ") && stream_id(msg.substr(5), id);
}

bool served_line(const std::string& msg, std::string& id, uint64_t& bytes)
{
    if (msg.size() < 7 + 32 + 2 || msg.compare(0, 7, "served ") || msg[7 + 32] != ' ')
        return false;
    std::string n = msg.substr(7 + 33);
    if (n.empty() || n.size() > 19 || n.find_first_not_of("0123456789") != std::string::npos ||
        !stream_id(msg.substr(7, 32), id))
        return false;
    bytes = strtoull(n.c_str(), nullptr, 10);
    return true;
}

}

bool WebOps::reap(pid_t pid, int* st)
{
    pid_t r;
    while ((r = waitpid(pid, st, WNOHANG)) < 0 && errno == EINTR) {
    }
    if (r < 0 && errno == ECHILD) {
        fprintf(stderr, "funeos: web helper %d is no child: %s\n", (int)pid, strerror(errno));
        *st = -1;
        return true;
    }
    return r == pid;
}

void WebOps::signal(pid_t pid, int sig) { ::kill(pid, sig); }

int WebOps::listen(const std::string& ip, const std::string& dev, int port)
{
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)port);
    if (inet_pton(AF_INET, ip.c_str(), &a.sin_addr) != 1 || dev.empty() || dev.size() >= IFNAMSIZ)
        return -EINVAL;
    int s = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (s < 0)
        return -errno;
    int on = 1;
    if (setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on) != 0 ||
        setsockopt(s, SOL_SOCKET, SO_BINDTODEVICE, dev.c_str(), (socklen_t)(dev.size() + 1)) != 0 ||
        bind(s, (sockaddr*)&a, sizeof a) != 0 || ::listen(s, 16) != 0) {
        int e = errno;
        ::close(s);
        return -e;
    }
    return s;
}

int WebOps::sockopt(int fd, int opt, int value) { return setsockopt(fd, SOL_SOCKET, opt, &value, sizeof value); }

WebHost::WebHost(LinkServer& link, WebHostOptions o) : link_(link), o_(std::move(o)), ops_(o_.ops ? o_.ops : &own_ops_)
{
    link_.set_streams(this);
}

WebHost::~WebHost()
{
    link_.set_streams(nullptr);
    link_.set_web(nullptr);
    close_ctl();
    close_listen();
    if (pid_ > 0) {
        ops_->signal(pid_, SIGKILL);
        int st = 0;
        for (int i = 0; i < 100 && !ops_->reap(pid_, &st); i++)
            usleep(10000);
    }
}

bool WebHost::ready() const
{
    if (!auth_ || !auth_->ready() || !saved_)
        return false;
    std::lock_guard<std::mutex> l(saved_->mu);
    return saved_->done && saved_->ok;
}

void WebHost::opened()
{
    sticky_ = latched_ = served_ = false;
    busy_ip_.clear();
    bind_from_ = bind_at_ = -1;
    address_.clear();
    if (!auth_ || !auth_->loaded() || (saved_ && saved_->ready() && !saved_->ok)) {
        link_.set_web(nullptr);
        saved_.reset();
        auth_.reset();
        auth_ = std::make_unique<WebAuth>(o_.dir, o_.persist);
        builds_++;
    } else {
        save();
        auth_->remake();
    }
    if (!auth_->ready()) {
        address_ = "not ready";
        sticky_ = true;
        return;
    }
    if (!saved_) {
        link_.set_web(auth_.get());
        saved_ = auth_->save();
    }
}

void WebHost::tick(const WebWant& w, int64_t now)
{
    last_ = now;
    reap(now);
    if (dropping_ && drop_at_ < 0)
        drop_at_ = now + kWebDropMs;
    if (dropping_ && running_ && now >= drop_at_)
        fault("drop: no answer in " + std::to_string(kWebDropMs / 1000) + " s", now);
    if (stopping_ && pid_ > 0 && !killed_ && now >= kill_at_) {
        fprintf(stderr, "funeos: web helper %d stopped, no exit in %lld ms, killed\n", (int)pid_,
                (long long)kWebStopMs);
        ops_->signal(pid_, SIGKILL);
        killed_ = true;
        latch("no exit in " + std::to_string(kWebStopMs) + " ms, killed");
    }
    if (killed_ && pid_ > 0 && !reap_noted_ && now >= kill_at_ + kWebStopMs) {
        fprintf(stderr, "funeos: web helper %d not reaped %lld ms after the kill, the next serve waits\n", (int)pid_,
                (long long)kWebStopMs);
        reap_noted_ = true;
    }
    if (w.radio != radio_) {
        radio_ = w.radio;
        if (o_.hold)
            o_.hold(radio_);
    }
    if (w.hold != held_) {
        held_ = w.hold;
        if (!held_)
            link_.web_page(false);
    }
    if (sticky_ && served_ && pid_ <= 0 && w.hold && w.radio == serve_usb_) {
        sticky_ = served_ = false;
        busy_ip_.clear();
        address_.clear();
    }
    if (sticky_ && !busy_ip_.empty() && w.ip != busy_ip_) {
        sticky_ = false;
        busy_ip_.clear();
        address_.clear();
    }
    if (w.hold && w.opening != opening_) {
        opening_ = w.opening;
        if (running_)
            stop(now);
        opened();
        link_.web_page(true);
    }
    if (saved_ && !ready() && saved_->ready() && !sticky_) {
        address_ = "not ready";
        sticky_ = true;
    }
    bool want = w.hold && w.run && !w.ip.empty() && ready() && !sticky_ && (w.radio || !latched_);
    if (running_ && (!want || w.ip != ip_ || w.dev != dev_))
        stop(now);
    if (!running_ && !sticky_ && auth_ && auth_->ready())
        address_.clear();
    if (!running_ && want && !auth_->faking() && pid_ <= 0 && (bind_at_ < 0 || now >= bind_at_))
        start(w.ip, w.dev, w.ip == w.usb_ip && w.dev == w.usb_dev ? w.usb_host : std::string(), now);
}

void WebHost::start(const std::string& ip, const std::string& dev, const std::string& usb_host, int64_t now)
{
    serve_usb_ = !radio_;
    served_ = true;
    int lfd = ops_->listen(ip, dev, o_.port), afd = -1;
    const char* at = ip.c_str();
    if (lfd >= 0 && !usb_host.empty() && (afd = ops_->listen(kUsbAlias, dev, o_.port)) < 0) {
        ::close(lfd);
        lfd = afd;
        at = kUsbAlias;
    }
    if (lfd < 0) {
        if (bind_from_ < 0)
            bind_from_ = now;
        bind_at_ = now + kWebBindStepMs;
        if (now - bind_from_ < kWebBindMs)
            return;
        fprintf(stderr, "funeos: web port %d on %s %s not bound in %lld ms: %s\n", o_.port, at, dev.c_str(),
                (long long)kWebBindMs, strerror(-lfd));
        address_ = lfd == -EADDRINUSE ? "port " + std::to_string(o_.port) + " busy" : "stopped";
        sticky_ = true;
        latch("port " + std::to_string(o_.port) + " " + strerror(-lfd));
        busy_ip_ = ip;
        bind_from_ = bind_at_ = -1;
        return;
    }
    bind_from_ = bind_at_ = -1;
    int exe = ::open(o_.exe.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    int sv[2] = {-1, -1};
    struct stat st;
    std::string why;
    if (exe < 0 || fstat(exe, &st) != 0)
        why = strerror(errno);
    else if (!S_ISREG(st.st_mode))
        why = "not a regular file";
    else if (o_.drop && (st.st_uid != 0 || (st.st_mode & (S_IWGRP | S_IWOTH))))
        why = "not root owned or group or world writable";
    else if (!board::kExecveat && !o_.root.empty() && !web_in_root(o_.exe.c_str(), o_.root.c_str()))
        why = "not one name under its root " + o_.root;
    else if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sv) != 0)
        why = strerror(errno);
    if (!why.empty()) {
        fprintf(stderr, "funeos: web helper %s not started: %s\n", o_.exe.c_str(), why.c_str());
        if (exe >= 0)
            ::close(exe);
        ::close(lfd);
        if (afd >= 0)
            ::close(afd);
        address_ = "stopped";
        sticky_ = true;
        latch(why);
        return;
    }
    SvcSpawn s;
    s.exe = exe;
    s.ctl = sv[1];
    s.data = lfd;
    s.payload = afd;
    s.log = o_.log;
    s.uid = o_.uid;
    s.gid = o_.gid;
    s.drop = o_.drop;
    s.pdeath = true;
    s.root = o_.root;
    if (web_in_root(o_.exe.c_str(), o_.root.c_str()))
        s.path = o_.exe.substr(o_.root.size());
    s.name = "funeos-web";
    s.limits = {{RLIMIT_AS, kWebHelperAs}, {RLIMIT_NPROC, 1}};
    s.nice = 10;
    s.oom = 500;
    s.no_net = board::kWebNoNet;
    pid_t pid = ops_->spawn(s);
    int e = errno;
    ::close(exe);
    ::close(sv[1]);
    if (pid <= 0) {
        fprintf(stderr, "funeos: web helper not started: fork: %s\n", strerror(e));
        ::close(sv[0]);
        ::close(lfd);
        if (afd >= 0)
            ::close(afd);
        address_ = "stopped";
        sticky_ = true;
        latch(std::string("fork ") + strerror(e));
        return;
    }
    pid_ = pid;
    lfd_ = lfd;
    afd_ = afd;
    ctl_ = sv[0];
    ip_ = ip;
    dev_ = dev;
    running_ = true;
    link_.web_usb(serve_usb_ ? usb_host : std::string());
    stopping_ = killed_ = reap_noted_ = false;
    address_ = "http://" + ip;
    epoll_event ev{};
    ev.events = EPOLLIN;
    ev.data.fd = ctl_;
    if (o_.epoll >= 0 && epoll_ctl(o_.epoll, EPOLL_CTL_ADD, ctl_, &ev) != 0) {
        std::string e = strerror(errno);
        ::close(ctl_);
        ctl_ = -1;
        fault("epoll: " + e, now);
        return;
    }
    log_event("funeos: web helper %d on %s:%d %s\n", (int)pid_, ip.c_str(), o_.port, dev.c_str());
}

void WebHost::close_ctl()
{
    if (ctl_ < 0)
        return;
    if (o_.epoll >= 0)
        epoll_ctl(o_.epoll, EPOLL_CTL_DEL, ctl_, nullptr);
    ::close(ctl_);
    ctl_ = -1;
}

void WebHost::close_listen()
{
    for (int* f : {&lfd_, &afd_})
        if (*f >= 0) {
            ::close(*f);
            *f = -1;
        }
}

void WebHost::stop(int64_t now)
{
    link_.web_end(now);
    close_ctl();
    close_listen();
    running_ = false;
    if (pid_ > 0 && !stopping_) {
        ops_->signal(pid_, SIGTERM);
        stopping_ = true;
        killed_ = false;
        kill_at_ = now + kWebStopMs;
    }
}

void WebHost::shutdown(int64_t now)
{
    if (running_)
        stop(now);
    if (radio_ && o_.hold)
        o_.hold(false);
    if (held_)
        link_.web_page(false);
    held_ = radio_ = false;
}

void WebHost::on_child(int64_t now) { reap(now); }

void WebHost::reap(int64_t now)
{
    int st = 0;
    if (pid_ > 0 && ops_->reap(pid_, &st))
        exited(st, now);
}

void WebHost::exited(int st, int64_t now)
{
    pid_t was = pid_;
    pid_ = 0;
    dropping_ = late_ = false;
    drops_ = 0;
    drop_at_ = -1;
    bool asked = stopping_;
    stopping_ = killed_ = reap_noted_ = false;
    kill_at_ = -1;
    if (asked)
        return;
    std::string why = web_exit_text(st);
    fprintf(stderr, "funeos: web helper %d stopped, %s\n", (int)was, why.c_str());
    link_.web_end(now);
    close_ctl();
    close_listen();
    running_ = false;
    address_ = "stopped";
    sticky_ = true;
    latch(why);
}

void WebHost::fault(const std::string& why, int64_t now, const char* detail)
{
    fprintf(stderr, "funeos: web helper %d stopped, %s%s%s\n", (int)pid_, why.c_str(), detail ? ", " : "",
            detail ? detail : "");
    stop(now);
    address_ = "stopped";
    sticky_ = true;
    latch(why);
}

void WebHost::latch(const std::string& why)
{
    latched_ = latched_ || serve_usb_;
    fail_record(o_.fail, "web", "helper " + why);
}

bool WebHost::reply(const char* msg, int fd)
{
    iovec io{const_cast<char*>(msg), strlen(msg)};
    msghdr h{};
    h.msg_iov = &io;
    h.msg_iovlen = 1;
    alignas(cmsghdr) char cb[CMSG_SPACE(sizeof(int))] = {};
    if (fd >= 0) {
        h.msg_control = cb;
        h.msg_controllen = sizeof cb;
        cmsghdr* c = CMSG_FIRSTHDR(&h);
        c->cmsg_level = SOL_SOCKET;
        c->cmsg_type = SCM_RIGHTS;
        c->cmsg_len = CMSG_LEN(sizeof(int));
        memcpy(CMSG_DATA(c), &fd, sizeof fd);
    }
    ssize_t r;
    do
        r = sendmsg(ctl_, &h, MSG_DONTWAIT | MSG_NOSIGNAL);
    while (r < 0 && errno == EINTR);
    return r == (ssize_t)io.iov_len;
}

void WebHost::admit(const std::string& ip, int64_t now)
{
    int sv[2] = {-1, -1};
    if (!link_.web_admit(ip, now)) {
        if (!reply("full", -1))
            fault("control socket: " + std::string(strerror(errno)), now);
        return;
    }
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) != 0) {
        fprintf(stderr, "funeos: web session from %s not opened: %s\n", ip.c_str(), strerror(errno));
        if (!reply("full", -1))
            fault("control socket: " + std::string(strerror(errno)), now);
        return;
    }
    for (int k = 0; k < 2; k++)
        for (int opt : {SO_SNDBUF, SO_RCVBUF})
            if (ops_->sockopt(sv[k], opt, kWebSockBuf) != 0) {
                fprintf(stderr, "funeos: web session from %s closed, %s %d: %s\n", ip.c_str(),
                        opt == SO_SNDBUF ? "SO_SNDBUF" : "SO_RCVBUF", kWebSockBuf, strerror(errno));
                ::close(sv[0]);
                ::close(sv[1]);
                if (!reply("full", -1))
                    fault("control socket: " + std::string(strerror(errno)), now);
                return;
            }
    if (!reply("ok", sv[1])) {
        std::string e = strerror(errno);
        ::close(sv[0]);
        ::close(sv[1]);
        fault("control socket: " + e, now);
        return;
    }
    ::close(sv[1]);
    link_.open_web(sv[0], ip, now);
}

void WebHost::ctl_read(int64_t now)
{
    last_ = now;
    for (int k = 0; k < kWebCtlBatch && ctl_ >= 0; k++) {
        char buf[64];
        alignas(cmsghdr) char cb[CMSG_SPACE(sizeof(int) * 4)];
        iovec io{buf, sizeof buf};
        msghdr m{};
        m.msg_iov = &io;
        m.msg_iovlen = 1;
        m.msg_control = cb;
        m.msg_controllen = sizeof cb;
        ssize_t n = recvmsg(ctl_, &m, MSG_DONTWAIT | MSG_CMSG_CLOEXEC);
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
            return;
        if (n < 0) {
            fault("control socket: " + std::string(strerror(errno)), now);
            return;
        }
        bool fds = false;
        for (cmsghdr* h = CMSG_FIRSTHDR(&m); h; h = CMSG_NXTHDR(&m, h))
            if (h->cmsg_level == SOL_SOCKET && h->cmsg_type == SCM_RIGHTS)
                for (size_t i = 0; i < (h->cmsg_len - CMSG_LEN(0)) / sizeof(int); i++) {
                    int f;
                    memcpy(&f, CMSG_DATA(h) + i * sizeof(int), sizeof f);
                    ::close(f);
                    fds = true;
                }
        pollfd pf{ctl_, POLLRDHUP, 0};
        if (n == 0 && !fds && poll(&pf, 1, 0) == 1 && (pf.revents & (POLLRDHUP | POLLHUP))) {
            close_ctl();
            return;
        }
        std::string msg(buf, (size_t)n), ip = msg.size() > 5 ? msg.substr(5) : "", id;
        uint64_t bytes = 0;
        bool whole = n > 0 && !fds && !(m.msg_flags & (MSG_TRUNC | MSG_CTRUNC));
        if (whole && msg == "dropped" && dropping_) {
            if (--drops_ > 0)
                continue;
            dropping_ = false;
            drop_at_ = -1;
            log_event("funeos: web helper dropped its streams\n");
            continue;
        }
        if (whole && served_line(msg, id, bytes)) {
            link_.web_served(id, bytes);
            continue;
        }
        if (whole && left_line(msg, id)) {
            link_.web_left(id);
            continue;
        }
        in_addr a{};
        char text[INET_ADDRSTRLEN] = {};
        if (n == 0 || fds || (m.msg_flags & (MSG_TRUNC | MSG_CTRUNC)) || msg.compare(0, 5, "open ") != 0 ||
            ip.size() > 15 || ip.find('\0') != std::string::npos || inet_pton(AF_INET, ip.c_str(), &a) != 1 ||
            !inet_ntop(AF_INET, &a, text, sizeof text) || ip != text) {
            fault("protocol", now, n == 0 ? "an empty message" : fds ? "fds" : "a line out of the protocol");
            return;
        }
        admit(text, now);
    }
}

int64_t WebHost::next_at(int64_t now) const
{
    int64_t t = -1;
    auto at = [&](int64_t v) {
        if (v >= 0 && (t < 0 || v < t))
            t = v;
    };
    if (stopping_ && !killed_)
        at(kill_at_);
    if (dropping_ && running_)
        at(drop_at_ >= 0 ? drop_at_ : now);
    at(bind_at_);
    if (held_ && saved_ && !saved_->ready())
        at(now + kWebSaveStepMs);
    return t;
}

static WebTrash web_trash_of(const WebTrashSum& t)
{
    return {t.entries, t.files, t.gone, t.bytes, t.card, t.gen, t.read, t.area};
}

void WebHost::model(WebModel& m)
{
    bool ready = held_ && auth_ && auth_->ready();
    if (!ready && m.ready)
        m = WebModel();
    m.address = address_;
    m.running = running_;
    m.latched = latched_;
    if (!ready)
        return;
    m.ready = true;
    m.unsaved = auth_->unsaved();
    if (const WebAccount* a = auth_->account())
        m.user = a->user;
    else
        m.user.clear();
    const std::vector<WebToken>& ts = auth_->tokens();
    m.browsers.resize(ts.size());
    for (size_t i = 0; i < ts.size(); i++) {
        m.browsers[i].id = ts[i].id;
        m.browsers[i].label = ts[i].label;
    }
    size_t tries = 0;
    m.wait = 0;
    m.ips.clear();
    m.slowed = link_.web_slowed(tries, m.wait, m.ips);
    m.tries = (int)tries;
    m.armed = link_.web_armed();
    m.sessions = (int)link_.web_sessions();
    m.used = link_.web_used();
    m.changes = link_.web_changes();
    m.data_low = link_.web_data_low();
    m.browsing = link_.web_browser(m.browser);
    m.now = link_.web_now();
    m.trash = web_trash_of(link_.web_trash_sum());
    m.trashed = link_.web_trashed();
    m.usb_made = link_.web_usb_made();
    m.usb_label = link_.web_usb_label();
    if (const WebAsk* k = link_.web_ask()) {
        m.ask.gen = k->gen;
        m.ask.label = k->label;
        m.ask.ip = k->ip;
        m.ask.sas = k->sas;
        m.ask.reset = k->reset;
    } else {
        m.ask = WebPairAsk();
    }
}

void WebHost::arm()
{
    if (running_)
        link_.web_arm();
}

void WebHost::page(bool open)
{
    if (!open) {
        link_.web_disarm();
        link_.web_usb_seen();
    } else if (auth_) {
        auth_->pair_cool.clear();
    }
}

void WebHost::answer(uint32_t gen, bool ok, int64_t now)
{
    const WebAsk* k = link_.web_ask();
    if (k && k->gen == gen)
        link_.web_answer(ok, now);
}

void WebHost::forget(uint32_t id, int64_t now) { link_.web_forget(id, now); }

void WebHost::forget_all(int64_t now) { link_.web_forget_all(now); }

void WebHost::drop_account(int64_t now) { link_.web_drop_account(now); }

WebAnswer WebHost::empty_trash(const std::vector<uint64_t>& ids, uint64_t card)
{
    LinkResult r = link_.web_empty(ids, card);
    return {!r.code, r.code, r.text ? r.text : ""};
}

WebAnswer WebHost::restore_all()
{
    LinkResult r = link_.web_restore_all();
    return {!r.code, r.code, r.text ? r.text : ""};
}

std::vector<uint64_t> WebHost::trash_ids(WebTrash& sum)
{
    std::vector<uint64_t> ids;
    sum = web_trash_of(link_.web_trash_sum(&ids));
    return ids;
}

void WebHost::remote(const WebRemote& r, int64_t now)
{
    link_.web_remote(r, now);
}

bool WebHost::stream_open(const std::string& id, int fd, uint64_t size, const std::string& ip,
                          const std::string& mime)
{
    if (!running_ || ctl_ < 0)
        return false;
    std::string msg = "stream " + web_hex(id) + " " + std::to_string(size) + " " + ip + " " + mime;
    if (reply(msg.c_str(), fd)) {
        late_ = late_ || dropping_;
        return true;
    }
    fault("control socket: " + std::string(strerror(errno)), last_);
    return false;
}

void WebHost::stream_end(const std::string& id)
{
    if (!running_ || ctl_ < 0)
        return;
    std::string msg = "end " + web_hex(id);
    if (!reply(msg.c_str(), -1))
        fault("control socket: " + std::string(strerror(errno)), last_);
}

void WebHost::streams_drop()
{
    link_.web_plays_dropped();
    if (pid_ <= 0 || (dropping_ && !late_))
        return;
    dropping_ = true;
    late_ = false;
    drops_++;
    drop_at_ = -1;
    if (running_ && ctl_ >= 0 && !reply("drop", -1))
        fault("control socket: " + std::string(strerror(errno)), last_);
}

void WebHost::save()
{
    if (auth_ && auth_->loaded() && auth_->unsaved())
        auth_->save();
}

}
