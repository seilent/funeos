#include "ctl.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <poll.h>
#include <sstream>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

namespace fd {

bool ctl_target(const std::string& t)
{
    if (t.empty() || !((t[0] >= 'a' && t[0] <= 'z') || (t[0] >= '0' && t[0] <= '9')))
        return false;
    for (char c : t)
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-'))
            return false;
    return true;
}

CtlReq ctl_parse(const std::string& line)
{
    CtlReq r;
    std::string text = line;
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r'))
        text.pop_back();
    std::istringstream in(text);
    std::vector<std::string> w;
    for (std::string s; in >> s;)
        w.push_back(s);
    if (w.empty() || text.size() > kCtlLineMax)
        return r;
    const std::string& c = w[0];
    if (w.size() == 1 && c == "overlay")
        r.cmd = CtlCmd::Overlay;
    else if (w.size() == 1 && c == "hide")
        r.cmd = CtlCmd::Hide;
    else if (w.size() == 1 && c == "blank")
        r.cmd = CtlCmd::Blank;
    else if (w.size() == 1 && c == "wake")
        r.cmd = CtlCmd::Wake;
    else if (w.size() == 2 && c == "wake" && w[1] == "lit") {
        r.cmd = CtlCmd::Wake;
        r.lit = true;
    } else if (w.size() == 1 && c == "menu")
        r.cmd = CtlCmd::Menu;
    else if (w.size() == 3 && c == "leave" && ctl_target(w[1]) && w[2] == "requested")
        r.cmd = CtlCmd::Leave;
    else if (w.size() == 3 && c == "switched" && ctl_target(w[1])) {
        static const char* const kResults[] = {"ok", "failed", "cancelled", "dropped"};
        for (int i = 0; i < 4; i++)
            if (w[2] == kResults[i]) {
                r.cmd = CtlCmd::Switched;
                r.result = (SwitchResult)i;
            }
    }
    if (r.cmd == CtlCmd::Leave || r.cmd == CtlCmd::Switched)
        r.target = w[1];
    return r;
}

std::string ctl_socket(const std::string& run_dir, const char* xdg_runtime)
{
    if (!run_dir.empty())
        return run_dir + "/ctl.sock";
    if (xdg_runtime && *xdg_runtime)
        return std::string(xdg_runtime) + "/funeos/ctl.sock";
    return "";
}

bool CtlServer::open(const std::string& run_dir, std::string& err)
{
    close();
    struct stat st;
    if (lstat(run_dir.c_str(), &st) != 0 || !S_ISDIR(st.st_mode) || st.st_uid != getuid() ||
        (st.st_mode & 0777) != 0700) {
        err = run_dir + " is not a 0700 dir of ours";
        return false;
    }
    std::string path = run_dir + "/" + name_;
    sockaddr_un a{};
    if (path.size() >= sizeof a.sun_path) {
        err = path + " is over " + std::to_string(sizeof a.sun_path - 1) + " bytes";
        return false;
    }
    a.sun_family = AF_UNIX;
    memcpy(a.sun_path, path.c_str(), path.size() + 1);
    if (lstat(path.c_str(), &st) == 0) {
        if (!S_ISSOCK(st.st_mode) || st.st_uid != getuid()) {
            err = path + " is there and is not our socket";
            return false;
        }
        int t = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
        if (t < 0) {
            err = path + ": " + strerror(errno);
            return false;
        }
        int e = connect(t, reinterpret_cast<sockaddr*>(&a), sizeof a) == 0 ? 0 : errno;
        ::close(t);
        if (e != ECONNREFUSED) {
            err = path + (e ? std::string(": ") + strerror(e) : std::string(" is a live socket"));
            return false;
        }
        unlink(path.c_str());
    }
    int s = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    bool ok = s >= 0 && bind(s, reinterpret_cast<sockaddr*>(&a), sizeof a) == 0;
    if (!ok || chmod(path.c_str(), 0600) != 0 || listen(s, (int)slots_) != 0 || lstat(path.c_str(), &st) != 0) {
        err = path + ": " + strerror(errno);
        if (s >= 0)
            ::close(s);
        return false;
    }
    fd_ = s;
    dev_ = st.st_dev;
    ino_ = st.st_ino;
    path_ = path;
    conns_.reserve(slots_);
    return true;
}

void CtlServer::close()
{
    for (const Conn& c : conns_)
        ::close(c.fd);
    conns_.clear();
    if (fd_ >= 0) {
        ::close(fd_);
        struct stat st;
        if (lstat(path_.c_str(), &st) == 0 && S_ISSOCK(st.st_mode) && st.st_dev == dev_ && st.st_ino == ino_)
            unlink(path_.c_str());
    }
    fd_ = -1;
}

int CtlServer::accept(int64_t now)
{
    if (fd_ < 0)
        return -1;
    int c = accept4(fd_, nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC);
    if (c < 0)
        return -1;
    ucred cr{};
    socklen_t n = sizeof cr;
    if (getsockopt(c, SOL_SOCKET, SO_PEERCRED, &cr, &n) != 0 || (cr.uid != getuid() && cr.uid != 0)) {
        ::close(c);
        return -1;
    }
    if (conns_.size() >= slots_) {
        static const char kBusy[] = "err busy\n";
        ::send(c, kBusy, sizeof kBusy - 1, MSG_NOSIGNAL | MSG_DONTWAIT);
        ::close(c);
        return -1;
    }
    conns_.push_back({c, now, now + deadline_});
    return c;
}

bool CtlServer::owns(int fd) const
{
    return std::any_of(conns_.begin(), conns_.end(), [fd](const Conn& c) { return c.fd == fd; });
}

void CtlServer::drop(int fd)
{
    for (size_t i = 0; i < conns_.size(); i++)
        if (conns_[i].fd == fd) {
            ::close(fd);
            conns_.erase(conns_.begin() + (long)i);
            return;
        }
}

bool CtlServer::read(int fd, int64_t now, CtlReq& out)
{
    auto it = std::find_if(conns_.begin(), conns_.end(), [fd](const Conn& c) { return c.fd == fd; });
    if (it == conns_.end())
        return false;
    char buf[kCtlLineMax + 2];
    ssize_t n = recv(fd, buf, sizeof buf, MSG_TRUNC);
    if (n < 0 && (errno == EAGAIN || errno == EINTR))
        return false;
    int64_t at = it->at;
    if (n <= 0) {
        drop(fd);
        return false;
    }
    if ((size_t)n > kCtlLineMax) {
        out = CtlReq{};
    } else {
        out = ctl_parse(std::string(buf, (size_t)n));
    }
    out.late = now - at > kCtlLateMs;
    return true;
}

int CtlServer::read_raw(int fd, char* buf, size_t cap, size_t& n)
{
    n = 0;
    if (!owns(fd))
        return -1;
    ssize_t r = recv(fd, buf, cap, MSG_TRUNC);
    if (r < 0 && (errno == EAGAIN || errno == EINTR))
        return 0;
    if (r <= 0) {
        drop(fd);
        return -1;
    }
    n = (size_t)r;
    return 1;
}

bool CtlServer::reply(int fd, const std::string& text)
{
    std::string line = text + "\n";
    return answer(fd, line.data(), line.size(), false);
}

bool CtlServer::answer(int fd, const char* text, size_t n, bool keep)
{
    if (!owns(fd))
        return false;
    bool sent = ::send(fd, text, n, MSG_NOSIGNAL | MSG_DONTWAIT) == (ssize_t)n;
    int e = errno;
    if (!sent && (keep || (e != EPIPE && e != ECONNRESET))) {
        int w = 0;
        while ((size_t)w < n && w < 120 && text[w] != '\n')
            w++;
        fprintf(stderr, "funeos: %.*s reply %.*s: %s\n", (int)strcspn(name_, "."), name_, w, text, strerror(e));
    }
    if (!sent || !keep)
        drop(fd);
    return sent;
}

void CtlServer::extend(int fd, int64_t until)
{
    for (Conn& c : conns_)
        if (c.fd == fd)
            c.due = until;
}

void CtlServer::expire(int64_t now, const std::function<void(int fd)>& late)
{
    int due[kCtlSlotsMax];
    size_t n = 0;
    for (const Conn& c : conns_)
        if (now > c.due)
            due[n++] = c.fd;
    for (size_t i = 0; i < n; i++) {
        if (late)
            late(due[i]);
        if (owns(due[i]))
            drop(due[i]);
    }
}

int64_t CtlServer::next_at() const
{
    int64_t t = -1;
    for (const Conn& c : conns_)
        if (t < 0 || c.due + 1 < t)
            t = c.due + 1;
    return t;
}

int ctl_send(const std::string& sock, const std::string& line, std::string& reply, int wait_ms)
{
    reply.clear();
    sockaddr_un a{};
    if (sock.empty() || sock.size() >= sizeof a.sun_path)
        return 2;
    int s = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (s < 0)
        return 2;
    a.sun_family = AF_UNIX;
    memcpy(a.sun_path, sock.c_str(), sock.size() + 1);
    if (connect(s, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0 ||
        send(s, line.data(), line.size(), MSG_NOSIGNAL) != (ssize_t)line.size()) {
        ::close(s);
        return 2;
    }
    pollfd p{s, POLLIN, 0};
    char buf[kCtlLineMax + 1];
    ssize_t n = poll(&p, 1, wait_ms) == 1 ? recv(s, buf, sizeof buf - 1, 0) : -1;
    ::close(s);
    if (n <= 0)
        return 2;
    reply.assign(buf, (size_t)n);
    while (!reply.empty() && reply.back() == '\n')
        reply.pop_back();
    return reply == "ok" ? 0 : reply == "err busy" ? 2 : 1;
}

}
