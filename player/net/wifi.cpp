#include "wifi.h"

#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <system_error>
#include <time.h>
#include <unistd.h>

#include "../bt/spawn.h"
#include "../core/log.h"
#include "../core/logevent.h"
#include "../lib/util.h"

namespace fd {

namespace {

constexpr int kWifiHelperNice = 10;

void kick(int fd)
{
    uint64_t one = 1;
    ssize_t r = write(fd, &one, sizeof one);
    (void)r;
}

void drain(int fd)
{
    uint64_t v;
    ssize_t r = read(fd, &v, sizeof v);
    (void)r;
}

constexpr size_t kSlurpCap = 1 << 16;

std::string slurp(const std::string& path, bool secret = false)
{
    std::string out;
    int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return out;
    char buf[1024];
    if (secret)
        out.reserve(kSlurpCap + sizeof buf);
    ssize_t n;
    while (out.size() < kSlurpCap && ((n = read(fd, buf, sizeof buf)) > 0 || (n < 0 && errno == EINTR)))
        if (n > 0)
            out.append(buf, (size_t)n);
    explicit_bzero(buf, sizeof buf);
    close(fd);
    return out;
}

std::string field(const std::string& text, const char* key)
{
    std::string k = std::string(key) + " ";
    size_t at = 0;
    while (at < text.size()) {
        size_t e = text.find('\n', at);
        if (e == std::string::npos)
            e = text.size();
        if (text.compare(at, k.size(), k) == 0)
            return text.substr(at + k.size(), e - at - k.size());
        at = e + 1;
    }
    return "";
}

bool same(const WifiModel& a, const WifiModel& b)
{
    auto nets = [](const std::vector<WpaNet>& x, const std::vector<WpaNet>& y) {
        if (x.size() != y.size())
            return false;
        for (size_t i = 0; i < x.size(); i++)
            if (x[i].id != y[i].id || x[i].ssid != y[i].ssid || x[i].current != y[i].current ||
                x[i].disabled != y[i].disabled || x[i].temp != y[i].temp || x[i].sec != y[i].sec)
                return false;
        return true;
    };
    return a.up == b.up && a.starting == b.starting && a.lost == b.lost && a.left == b.left &&
           a.connected == b.connected && a.no_address == b.no_address && a.only24 == b.only24 && a.scan == b.scan &&
           a.nets == b.nets && nets(a.saved, b.saved) && a.saved_count == b.saved_count && a.current == b.current &&
           a.freq == b.freq && a.signal == b.signal && a.ssid == b.ssid && a.ip == b.ip && a.join == b.join &&
           a.join_ssid == b.join_ssid && a.join_sec == b.join_sec && a.join_seq == b.join_seq && a.txt_seq == b.txt_seq;
}

}

int64_t wifi_now_ms()
{
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

bool Wifi::start()
{
    efd_ = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (efd_ >= 0)
        wake_ = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (efd_ < 0 || wake_ < 0) {
        fprintf(stderr, "funeos: wi-fi unavailable, eventfd: %s\n", strerror(errno));
        down_ = true;
        return false;
    }
    blocked_ = o_.blocked;
    kick(wake_);
    try {
        th_ = std::thread([this] { loop(); });
    } catch (const std::system_error& e) {
        fprintf(stderr, "funeos: wi-fi unavailable, thread: %s\n", e.what());
        down_ = true;
        return false;
    }
    pthread_setname_np(th_.native_handle(), "fd-wifi");
    return true;
}

void Wifi::stop()
{
    down_ = true;
    {
        std::lock_guard<std::mutex> l(mu_);
        quit_ = true;
    }
    stopping_ = true;
    if (wake_ >= 0)
        kick(wake_);
    if (th_.joinable())
        th_.join();
    {
        std::lock_guard<std::mutex> l(mu_);
        for (WifiCommand& c : cmds_)
            wipe_text(c.psk);
        cmds_.clear();
    }
    close_sock(cmd_);
    close_sock(ev_);
    if (hfd_ >= 0) {
        ::close(hfd_);
        hfd_ = -1;
    }
    for (int* f : {&efd_, &wake_})
        if (*f >= 0) {
            ::close(*f);
            *f = -1;
        }
}

void Wifi::post(const WifiCommand& c)
{
    if (down_)
        return;
    {
        std::lock_guard<std::mutex> l(mu_);
        if (quit_)
            return;
        cmds_.push_back(c);
    }
    kick(wake_);
}

void Wifi::card(bool in)
{
    card_ = in;
    if (!in)
        return;
    WifiCommand c;
    c.type = WifiCommand::Import;
    post(c);
}

bool Wifi::take(WifiModel& m)
{
    drain(efd_);
    std::lock_guard<std::mutex> l(mu_);
    if (!fresh_)
        return false;
    m = shown_;
    fresh_ = false;
    return true;
}

void Wifi::line(const char* fmt, ...)
{
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (o_.log)
        o_.log(buf);
    else
        log_event("funeos: wifi %s\n", buf);
}

bool Wifi::open_sock(Sock& s)
{
    close_sock(s);
    s.fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (s.fd < 0)
        return false;
    sockaddr_un a{};
    a.sun_family = AF_UNIX;
    s.path = o_.run + "/funeos-" + std::to_string(getpid()) + "-" + std::to_string(seq_++);
    std::string to = o_.run + "/ctrl/" + o_.iface;
    if (s.path.size() >= sizeof a.sun_path || to.size() >= sizeof a.sun_path) {
        close_sock(s);
        return false;
    }
    unlink(s.path.c_str());
    memcpy(a.sun_path, s.path.c_str(), s.path.size() + 1);
    if (bind(s.fd, (sockaddr*)&a, sizeof a) != 0) {
        close_sock(s);
        return false;
    }
    memset(a.sun_path, 0, sizeof a.sun_path);
    memcpy(a.sun_path, to.c_str(), to.size() + 1);
    if (connect(s.fd, (sockaddr*)&a, sizeof a) != 0) {
        close_sock(s);
        return false;
    }
    return true;
}

void Wifi::close_sock(Sock& s)
{
    if (s.fd >= 0)
        ::close(s.fd);
    if (!s.path.empty())
        unlink(s.path.c_str());
    s.fd = -1;
    s.path.clear();
}

bool Wifi::request(const std::string& cmd, std::string& reply)
{
    Sock& s = cmd == "ATTACH" ? ev_ : cmd_;
    reply.clear();
    if (stopping_ || (s.fd < 0 && !open_sock(s)))
        return false;
    char buf[8192];
    while (recv(s.fd, buf, sizeof buf, MSG_DONTWAIT) > 0) {
    }
    std::string shown = wpa_redact(cmd);
    if (cmd != "SIGNAL_POLL")
        line("> %s", shown.c_str());
    if (send(s.fd, cmd.data(), cmd.size(), 0) < 0) {
        int e = errno;
        line("%s send: %s", shown.c_str(), strerror(e));
        close_sock(s);
        if (e == ECONNREFUSED || e == ENOENT || e == EPERM)
            dead_ = true;
        return false;
    }
    int64_t end = wifi_now_ms() + o_.request_ms;
    for (;;) {
        int left = (int)(end - wifi_now_ms());
        if (stopping_)
            return false;
        if (left <= 0) {
            line("%s timed out", shown.c_str());
            close_sock(s);
            return false;
        }
        pollfd p[4] = {{s.fd, POLLIN, 0}, {&s == &ev_ ? -1 : ev_.fd, POLLIN, 0}, {hfd_, POLLIN, 0}, {wake_, POLLIN, 0}};
        if (poll(p, 4, left) <= 0)
            continue;
        if (p[1].revents)
            read_events();
        if (p[2].revents)
            read_helper();
        if (!(p[0].revents & (POLLIN | POLLERR)))
            continue;
        ssize_t n = recv(s.fd, buf, sizeof buf - 1, 0);
        if (n < 0) {
            if (errno == EAGAIN || errno == EINTR)
                continue;
            line("%s recv: %s", shown.c_str(), strerror(errno));
            close_sock(s);
            return false;
        }
        if (n > 0 && buf[0] == '<') {
            events_.push_back(std::string(buf, (size_t)n));
            continue;
        }
        reply.assign(buf, (size_t)n);
        return true;
    }
}

void Wifi::read_events()
{
    char buf[8192];
    while (ev_.fd >= 0) {
        ssize_t n = recv(ev_.fd, buf, sizeof buf, MSG_DONTWAIT);
        if (n <= 0)
            return;
        std::string s(buf, (size_t)n);
        while (!s.empty() && s.back() == '\n')
            s.pop_back();
        if (s == "PONG") {
            pong_by_ = 0;
            ping_fails_ = 0;
        } else if (!s.empty() && s[0] == '<') {
            if (events_.size() >= 2000)
                events_.pop_front();
            events_.push_back(s);
        }
    }
}

void Wifi::read_helper()
{
    char buf[512];
    while (hfd_ >= 0) {
        ssize_t n = read(hfd_, buf, sizeof buf);
        if (n > 0) {
            hout_.append(buf, (size_t)n);
            continue;
        }
        if (n < 0 && (errno == EAGAIN || errno == EINTR))
            return;
        ::close(hfd_);
        hfd_ = -1;
    }
}

void Wifi::helper(const char* verb)
{
    if (!strcmp(verb, "up")) {
        raised_ = true;
        m_.starting = true;
        ping_at_ = pong_by_ = 0;
    }
    helpers_.push_back(verb);
}

void Wifi::pump_helper(int64_t now)
{
    if (hpid_ > 0 && hfd_ < 0) {
        int st = 0;
        while (waitpid(hpid_, &st, 0) < 0 && errno == EINTR) {
        }
        hpid_ = -1;
        helper_done(hout_);
    } else if (hpid_ > 0 && now >= hend_) {
        line("helper %s past %d ms, killed", hverb_.c_str(), o_.helper_ms);
        kill(-hpid_, SIGKILL);
        kill(hpid_, SIGKILL);
        while (waitpid(hpid_, nullptr, 0) < 0 && errno == EINTR) {
        }
        hpid_ = -1;
        if (hfd_ >= 0) {
            ::close(hfd_);
            hfd_ = -1;
        }
        helper_done("");
    }
    if (hpid_ > 0 || helpers_.empty())
        return;
    hverb_ = helpers_.front();
    helpers_.erase(helpers_.begin());
    if (hverb_ == "up") {
        mend_conf();
        now = wifi_now_ms();
    }
    hout_.clear();
    int p[2];
    if (pipe2(p, O_CLOEXEC) != 0) {
        helper_done("");
        return;
    }
    hpid_ = spawn({o_.shell, o_.tool, hverb_}, p[1], -1, kWifiHelperNice);
    ::close(p[1]);
    if (hpid_ < 0) {
        ::close(p[0]);
        line("helper %s did not start", hverb_.c_str());
        helper_done("");
        return;
    }
    fcntl(p[0], F_SETFL, O_NONBLOCK);
    hfd_ = p[0];
    hend_ = now + o_.helper_ms;
    line("helper %s", hverb_.c_str());
}

void Wifi::helper_done(const std::string& out)
{
    std::string v = hverb_;
    hverb_.clear();
    line("helper %s: %s", v.c_str(), trim(out).c_str());
    if (v == "up") {
        m_.starting = false;
        if (out.find("up done") == std::string::npos) {
            std::string why = "helper " + o_.tool + " up failed";
            if (o_.log)
                o_.log(why);
            else
                printf("funeos: wifi %s\n", why.c_str());
            m_.lost = true;
            m_.left = out.find("left out") != std::string::npos;
            m_.scan = WifiScan::Idle;
            return;
        }
        if (!attach())
            ping_at_ = wifi_now_ms() + 500;
    } else if (v == "down") {
        raised_ = false;
        down_again_ = !down_again_ && !want_ && out.find("down done") == std::string::npos;
        if (down_again_)
            helper("down");
        attached_ = false;
        m_.up = m_.connected = m_.no_address = false;
        m_.current = -1;
        m_.ip.clear();
        count_conf();
    }
}

bool Wifi::attach()
{
    close_sock(cmd_);
    close_sock(ev_);
    attached_ = false;
    std::string r;
    if (!request("PING", r) || trim(r) != "PONG" || !request("ATTACH", r) || trim(r) != "OK") {
        close_sock(cmd_);
        close_sock(ev_);
        dead_ = false;
        return false;
    }
    attached_ = true;
    m_.up = true;
    m_.lost = false;
    pong_by_ = 0;
    ping_at_ = wifi_now_ms() + ping_wait();
    line("attached");
    m_.only24 = request("GET_CAPABILITY freq", r) && wpa_only_24(r);
    resync();
    if (scan_wanted_)
        scan();
    else if (m_.scan == WifiScan::Scanning && !retry_at_)
        m_.scan = WifiScan::Idle;
    return true;
}

void Wifi::fail_once()
{
    ping_fails_++;
    pong_by_ = 0;
    if (ping_fails_ >= 3 && daemon_alive()) {
        line("no answer %d times with the daemon alive, restart", ping_fails_);
        ping_fails_ = 0;
        close_sock(cmd_);
        close_sock(ev_);
        attached_ = false;
        helper("down");
        return;
    }
    if (attach())
        return;
    if (!daemon_alive()) {
        line("daemon gone");
        attached_ = false;
        m_.up = false;
        ping_fails_ = 0;
        if (want_)
            helper("up");
        return;
    }
    ping_at_ = wifi_now_ms() + o_.ping_ms;
}

void Wifi::resync()
{
    if (!status() || !networks() || !walk())
        return;
    order();
    if (m_.connected && slurp(o_.run + "/net") != net_text(m_.current))
        connected(m_.current);
    lease();
}

bool Wifi::status()
{
    std::string r;
    if (!request("STATUS", r))
        return false;
    bool was = m_.connected;
    m_.connected = wpa_kv(r, "wpa_state") == "COMPLETED";
    if (m_.connected) {
        std::string id = wpa_kv(r, "id");
        m_.current = id.empty() ? -1 : atoi(id.c_str());
        wpa_unescape(wpa_kv(r, "ssid"), m_.ssid);
        m_.freq = atoi(wpa_kv(r, "freq").c_str());
        if (!was) {
            assoc_at_ = wifi_now_ms();
            signal_at_ = 0;
        }
        signal();
    } else {
        m_.current = -1;
        m_.ssid.clear();
        m_.ip.clear();
        m_.no_address = false;
    }
    return true;
}

void Wifi::signal()
{
    std::string r;
    if (!request("SIGNAL_POLL", r) || wpa_kv(r, "RSSI").empty())
        return;
    m_.signal = atoi(wpa_kv(r, "RSSI").c_str());
    int64_t now = wifi_now_ms();
    if (signal_at_ && (now - signal_at_ < 30000 || std::abs(m_.signal - signal_said_) < 6))
        return;
    signal_at_ = now;
    signal_said_ = m_.signal;
    line("signal %d dBm, link %s Mbps, %s MHz", m_.signal, wpa_kv(r, "LINKSPEED").c_str(),
         wpa_kv(r, "FREQUENCY").c_str());
}

bool Wifi::networks()
{
    std::string r;
    if (!request("LIST_NETWORKS", r))
        return false;
    m_.saved = wpa_networks(r);
    for (WpaNet& n : m_.saved)
        if (request("GET_NETWORK " + std::to_string(n.id) + " key_mgmt", r) && trim(r) == "NONE")
            n.sec = WifiSec::Open;
    m_.saved_count = (int)m_.saved.size();
    return true;
}

bool Wifi::walk()
{
    std::vector<WpaBss> got;
    std::string cmd = "BSS FIRST MASK=0x1887", r, last;
    int restarts = 0;
    for (int guard = 0; guard < 512; guard++) {
        if (!request(cmd, r))
            return false;
        WpaBss b;
        if (r.empty() || !wpa_bss(r, b)) {
            std::string tail;
            WpaBss lb;
            if (restarts < 2 && request("BSS LAST MASK=0x1", tail) && wpa_bss(tail, lb) &&
                std::to_string(lb.id) != last) {
                restarts++;
                got.clear();
                last.clear();
                cmd = "BSS FIRST MASK=0x1887";
                continue;
            }
            break;
        }
        got.push_back(b);
        last = std::to_string(b.id);
        cmd = "BSS NEXT-" + last + " MASK=0x1887";
    }
    bss_ = std::move(got);
    line("walk %zu bss %d restarts", bss_.size(), restarts);
    return true;
}

void Wifi::order()
{
    std::vector<WifiNet> v;
    for (const WpaBss& b : bss_) {
        if (wpa_hidden(b.ssid))
            continue;
        WifiNet n;
        n.ssid = b.ssid;
        n.sec = wpa_security(b.flags);
        n.level = b.level;
        n.freq = b.freq;
        auto it = std::find_if(v.begin(), v.end(), [&](const WifiNet& x) { return x.ssid == n.ssid && x.sec == n.sec; });
        if (it == v.end())
            v.push_back(n);
        else if (n.level > it->level)
            *it = n;
    }
    for (WifiNet& n : v)
        for (const WpaNet& s : m_.saved)
            if (s.ssid == n.ssid && s.sec == n.sec) {
                n.saved = s.id;
                break;
            }
    auto rank = [&](const WifiNet& n) {
        if (m_.connected && n.saved >= 0 && n.saved == m_.current)
            return 0;
        return n.saved >= 0 ? 1 : 2;
    };
    std::stable_sort(v.begin(), v.end(), [&](const WifiNet& a, const WifiNet& b) {
        int ra = rank(a), rb = rank(b);
        return ra != rb ? ra < rb : a.level > b.level;
    });
    m_.nets = std::move(v);
}

void Wifi::scan()
{
    if (!attached_) {
        scan_wanted_ = true;
        return;
    }
    std::string r;
    bool ok = request(m_.connected ? "SCAN TYPE=ONLY" : "SCAN", r) && trim(r) == "OK";
    if (ok) {
        scan_wanted_ = false;
        m_.scan = WifiScan::Scanning;
        return;
    }
    if (retries_ == 0) {
        retries_ = 1;
        retry_at_ = wifi_now_ms() + o_.retry_ms;
        m_.scan = WifiScan::Scanning;
        return;
    }
    retries_ = 0;
    retry_at_ = 0;
    scan_wanted_ = false;
    m_.scan = WifiScan::Failed;
}

void Wifi::join(const WifiCommand& c)
{
    if (join_.on)
        return;
    m_.join_seq++;
    if (!attached_) {
        line("join refused: not attached");
        m_.join = WifiJoin::Failed;
        m_.join_ssid = c.ssid;
        m_.join_sec = c.sec;
        return;
    }
    m_.join = WifiJoin::Connecting;
    m_.join_ssid = c.ssid;
    m_.join_sec = c.sec;
    join_ = Pending{};
    join_.on = true;
    join_.saved = c.type == WifiCommand::Select;
    join_.replace = c.replace;
    join_.end = wifi_now_ms() + o_.join_ms;
    std::string r;
    auto ok = [&](const std::string& cmd) { return request(cmd, r) && trim(r) == "OK"; };
    if (join_.saved) {
        join_.id = c.n;
        if (!ok("SELECT_NETWORK " + std::to_string(c.n)))
            join_end(false, WifiJoin::Failed);
        return;
    }
    if (!request("ADD_NETWORK", r) || trim(r).empty() || trim(r).find_first_not_of("0123456789") != std::string::npos) {
        join_end(false, WifiJoin::Failed);
        return;
    }
    join_.id = atoi(r.c_str());
    std::string id = std::to_string(join_.id);
    bool good = ok("SET_NETWORK " + id + " ssid " + wpa_ssid_arg(c.ssid));
    if (good && c.sec == WifiSec::Open)
        good = ok("SET_NETWORK " + id + " key_mgmt NONE");
    else if (good) {
        std::string cmd;
        good = wpa_psk_cmd(id, c.ssid, c.psk, cmd) && ok(cmd);
        wipe_text(cmd);
    }
    if (good && c.hidden)
        good = ok("SET_NETWORK " + id + " scan_ssid 1");
    if (good)
        good = ok("SELECT_NETWORK " + id);
    if (!good)
        join_end(false, WifiJoin::Failed);
}

void Wifi::join_end(bool good, WifiJoin why)
{
    if (!join_.on)
        return;
    join_.on = false;
    std::string r;
    if (good) {
        request("ENABLE_NETWORK all", r);
        if (join_.replace >= 0 && join_.replace != join_.id)
            request("REMOVE_NETWORK " + std::to_string(join_.replace), r);
        if (request("SAVE_CONFIG", r) && trim(r) == "OK")
            persist();
        m_.join = WifiJoin::None;
        line("join %d saved", join_.id);
    } else {
        if (!join_.saved && join_.id >= 0)
            request("REMOVE_NETWORK " + std::to_string(join_.id), r);
        request("ENABLE_NETWORK all", r);
        m_.join = why;
        line("join %d failed: %s", join_.id, why == WifiJoin::WrongKey ? "wrong key" : "not connected");
    }
    networks();
    order();
}

std::string Wifi::net_text(int id) const { return "ssid " + wpa_hex(m_.ssid) + "\nid " + std::to_string(id) + "\n"; }

void Wifi::connected(int id)
{
    std::string ident = wpa_hex(m_.ssid) + " " + std::to_string(id);
    std::string net = net_text(id);
    bool queued = hverb_ == "dhcp" || std::find(helpers_.begin(), helpers_.end(), "dhcp") != helpers_.end();
    if (queued && slurp(o_.run + "/net") == net)
        return;
    write_atomic(o_.run + "/net", net.data(), net.size());
    std::string l = slurp(o_.run + "/lease");
    pid_t u = pid_file("udhcpc");
    if (!l.empty() && field(l, "ssid") + " " + field(l, "id") == ident && alive(u, "udhcpc")) {
        kill(u, SIGUSR1);
        line("dhcp renew");
    } else {
        helper("dhcp");
    }
    lease_at_ = 0;
}

void Wifi::lease()
{
    if (!m_.connected) {
        m_.ip.clear();
        return;
    }
    std::string l = slurp(o_.run + "/lease");
    std::string ident = wpa_hex(m_.ssid) + " " + std::to_string(m_.current);
    bool mine = !l.empty() && field(l, "ssid") + " " + field(l, "id") == ident;
    m_.ip = mine ? field(l, "ip") : "";
    if (!m_.ip.empty())
        m_.no_address = false;
}

void Wifi::timers(int64_t now)
{
    if (attached_ && pong_by_ && now >= pong_by_) {
        line("no PONG");
        fail_once();
    }
    if (attached_ && now >= ping_at_) {
        ping_at_ = now + ping_wait();
        if (send(ev_.fd, "PING", 4, 0) < 0) {
            line("PING send: %s", strerror(errno));
            fail_once();
        } else {
            pong_by_ = now + o_.pong_ms;
        }
        if (attached_ && m_.connected) {
            signal();
            lease();
        }
    } else if (!attached_ && raised_ && want_ && hpid_ < 0 && helpers_.empty() && !m_.lost && ping_at_ &&
               now >= ping_at_) {
        fail_once();
    }
    if (join_.on && now >= join_.end)
        join_end(false, WifiJoin::Failed);
    if (retry_at_ && now >= retry_at_) {
        retry_at_ = 0;
        scan();
    }
    if (m_.connected && m_.ip.empty() && now >= lease_at_) {
        lease_at_ = now + o_.lease_ms;
        lease();
        if (m_.ip.empty() && now - assoc_at_ >= o_.address_ms)
            m_.no_address = true;
    }
}

int Wifi::next_wait(int64_t now) const
{
    if (!events_.empty())
        return 0;
    int64_t at = -1;
    auto at_most = [&](int64_t t) {
        if (t > 0 && (at < 0 || t < at))
            at = t;
    };
    if (attached_ || (raised_ && want_ && hpid_ < 0 && helpers_.empty() && !m_.lost))
        at_most(ping_at_);
    if (attached_)
        at_most(pong_by_);
    if (join_.on)
        at_most(join_.end);
    at_most(retry_at_);
    if (m_.connected && m_.ip.empty())
        at_most(std::max(lease_at_, now + 1));
    if (hpid_ > 0)
        at_most(hend_);
    if (!helpers_.empty())
        at_most(now + 1);
    if (at < 0)
        return -1;
    return (int)std::max<int64_t>(0, std::min<int64_t>(at - now, 60000));
}

void Wifi::handle(const WpaEvent& e)
{
    switch (e.type) {
    case WpaEvent::Connected: {
        status();
        if (m_.connected && e.id >= 0)
            m_.current = e.id;
        int id = e.id >= 0 ? e.id : m_.current;
        if (!m_.connected)
            break;
        assoc_at_ = wifi_now_ms();
        m_.no_address = false;
        m_.ip.clear();
        if (join_.on && id == join_.id)
            join_end(true, WifiJoin::None);
        connected(m_.current);
        lease();
        order();
        break;
    }
    case WpaEvent::Disconnected:
        m_.connected = m_.no_address = false;
        m_.current = -1;
        m_.ip.clear();
        break;
    case WpaEvent::TempDisabled:
        if (join_.on && e.id == join_.id) {
            join_end(false, e.reason == "WRONG_KEY" ? WifiJoin::WrongKey : WifiJoin::Failed);
        } else if (!join_.on && e.reason == "WRONG_KEY") {
            for (const WpaNet& s : m_.saved)
                if (s.id == e.id) {
                    m_.join = WifiJoin::WrongKey;
                    m_.join_ssid = s.ssid;
                    m_.join_sec = s.sec;
                }
        }
        break;
    case WpaEvent::NotFound:
        if (join_.on && join_.scans >= 2)
            join_end(false, WifiJoin::Failed);
        break;
    case WpaEvent::ScanResults:
        if (join_.on)
            join_.scans++;
        walk();
        order();
        m_.scan = WifiScan::Idle;
        scan_wanted_ = false;
        retry_at_ = 0;
        retries_ = 0;
        break;
    case WpaEvent::ScanFailed:
        if (m_.scan == WifiScan::Scanning && !retry_at_) {
            if (retries_ == 0) {
                retries_ = 1;
                retry_at_ = wifi_now_ms() + o_.retry_ms;
            } else {
                retries_ = 0;
                m_.scan = WifiScan::Failed;
            }
        }
        break;
    case WpaEvent::Terminating:
        line("daemon terminating");
        close_sock(cmd_);
        close_sock(ev_);
        attached_ = false;
        ping_at_ = wifi_now_ms() + 200;
        break;
    case WpaEvent::None:
        break;
    }
}

void Wifi::command(const WifiCommand& c)
{
    std::string r;
    switch (c.type) {
    case WifiCommand::Hold:
    case WifiCommand::Block:
        if (c.type == WifiCommand::Block)
            blocked_ = c.n != 0;
        else
            holds_ = (uint8_t)(c.n ? holds_ | c.reason : holds_ & ~c.reason);
        want_ = holds_ && !blocked_;
        if (!want_) {
            scan_wanted_ = false;
            retry_at_ = 0;
            retries_ = 0;
        }
        break;
    case WifiCommand::Scan:
        if (m_.lost) {
            m_.lost = false;
            if (raised_ && want_)
                helper("up");
        }
        scan_wanted_ = true;
        if (attached_)
            scan();
        break;
    case WifiCommand::Join:
    case WifiCommand::Select:
        join(c);
        break;
    case WifiCommand::Disconnect:
        if (!attached_)
            break;
        join_end(false, WifiJoin::Failed);
        request("DISCONNECT", r);
        status();
        break;
    case WifiCommand::Forget:
        if (!attached_ || join_.on)
            break;
        if (request("REMOVE_NETWORK " + std::to_string(c.n), r) && trim(r) == "OK" && request("SAVE_CONFIG", r) &&
            trim(r) == "OK")
            persist();
        if (m_.join != WifiJoin::Connecting)
            m_.join = WifiJoin::None;
        status();
        networks();
        order();
        break;
    case WifiCommand::Import:
        txt_ = true;
        break;
    case WifiCommand::Screen:
        lit_ = c.n != 0;
        if (lit_ && attached_ && !pong_by_)
            ping_at_ = wifi_now_ms();
        break;
    }
}

bool Wifi::import_live(const std::vector<WifiTxtNet>& nets)
{
    std::string r;
    auto ok = [&](const std::string& cmd) { return request(cmd, r) && trim(r) == "OK"; };
    if (!networks())
        return false;
    std::vector<int> added;
    bool good = true;
    for (const WifiTxtNet& n : nets) {
        WifiSec sec = n.psk.empty() ? WifiSec::Open : WifiSec::Psk;
        auto it = std::find_if(m_.saved.begin(), m_.saved.end(),
                               [&](const WpaNet& s) { return s.ssid == n.ssid && s.sec == sec; });
        if (it != m_.saved.end()) {
            good = true;
            if (sec != WifiSec::Open) {
                std::string cmd;
                good = wpa_psk_cmd(std::to_string(it->id), n.ssid, n.psk, cmd) && ok(cmd);
                wipe_text(cmd);
            }
        } else if (request("ADD_NETWORK", r) && !trim(r).empty() &&
                   trim(r).find_first_not_of("0123456789") == std::string::npos) {
            WpaNet w;
            w.id = atoi(r.c_str());
            w.ssid = n.ssid;
            w.sec = sec;
            added.push_back(w.id);
            m_.saved.push_back(w);
            std::string id = std::to_string(w.id);
            good = ok("SET_NETWORK " + id + " ssid " + wpa_ssid_arg(n.ssid));
            if (good && sec == WifiSec::Open) {
                good = ok("SET_NETWORK " + id + " key_mgmt NONE");
            } else if (good) {
                std::string cmd;
                good = wpa_psk_cmd(id, n.ssid, n.psk, cmd) && ok(cmd);
                wipe_text(cmd);
            }
            good = good && ok("ENABLE_NETWORK " + id);
        } else {
            good = false;
        }
        if (!good)
            break;
    }
    good = good && ok("SAVE_CONFIG");
    if (good)
        persist();
    else
        for (int id : added)
            request("REMOVE_NETWORK " + std::to_string(id), r);
    networks();
    order();
    return good;
}

bool Wifi::import_conf(const std::vector<WifiTxtNet>& nets)
{
    std::string dir = dir_of(o_.conf);
    mkdir(dir.c_str(), 0700);
    struct stat st;
    bool have = stat(o_.conf.c_str(), &st) == 0;
    std::string old = slurp(o_.conf, true);
    if (have && (off_t)old.size() != st.st_size) {
        wipe_text(old);
        return false;
    }
    std::string out;
    bool good = wpa_conf_add(old, nets, o_.run, out);
    wipe_text(old);
    good = good && write_atomic(o_.conf, out.data(), out.size(), "", 0600);
    wipe_text(out);
    if (!good)
        return false;
    count_conf();
    return true;
}

void Wifi::mend_conf()
{
    struct stat st;
    if (stat(o_.conf.c_str(), &st) != 0)
        return;
    std::string old = slurp(o_.conf, true);
    if ((off_t)old.size() != st.st_size) {
        wipe_text(old);
        fprintf(stderr, "funeos: wi-fi config not read whole, not mended\n");
        return;
    }
    std::string out;
    std::vector<int> kept;
    int done = wpa_conf_mend(old, out, kept);
    wipe_text(old);
    for (int n : kept)
        fprintf(stderr, "funeos: wi-fi config network %d keeps its passphrase, no key made\n", n);
    if (done && !write_atomic(o_.conf, out.data(), out.size(), "", 0600))
        fprintf(stderr, "funeos: wi-fi config not mended: %s\n", strerror(errno));
    else if (done)
        line("config: %d lines mended", done);
    wipe_text(out);
}

void Wifi::import_txt()
{
    if (!txt_ || join_.on || hpid_ > 0 || !helpers_.empty() || (raised_ && !attached_))
        return;
    txt_ = false;
    std::string text;
    off_t size = 0;
    reading_ = true;
    struct stat st;
    bool got = card_ && !o_.txt.empty() && stat(o_.txt.c_str(), &st) == 0;
    if (got) {
        text = slurp(o_.txt, true);
        size = st.st_size;
    }
    reading_ = false;
    if (!got)
        return;
    std::vector<WifiTxtNet> nets;
    int bad = wifi_txt(text, nets);
    if (!bad && (off_t)text.size() != size)
        bad = (int)std::count(text.begin(), text.end(), '\n') + 1;
    wipe_text(text);
    m_.txt_seq++;
    bool saved = !bad && (attached_ ? import_live(nets) : import_conf(nets));
    std::vector<std::pair<std::string, bool>> seen;
    for (WifiTxtNet& n : nets) {
        if (std::find(seen.begin(), seen.end(), std::make_pair(n.ssid, n.psk.empty())) == seen.end())
            seen.emplace_back(n.ssid, n.psk.empty());
        wipe_text(n.psk);
    }
    if (bad) {
        m_.txt = WifiImport::Bad;
        m_.txt_n = bad;
        line("wifi.txt line %d not read", bad);
        return;
    }
    if (!saved) {
        m_.txt = WifiImport::Failed;
        line("wifi.txt not saved");
        return;
    }
    m_.txt = WifiImport::Saved;
    m_.txt_n = (int)seen.size();
    line("wifi.txt %zu networks saved", seen.size());
    reading_ = true;
    bool gone = card_ && unlink(o_.txt.c_str()) == 0 && fsync_dir(dir_of(o_.txt));
    reading_ = false;
    if (!gone)
        line("wifi.txt not removed");
}

void Wifi::reconcile()
{
    if (hpid_ > 0 || !helpers_.empty())
        return;
    if (!want_ && raised_) {
        join_end(false, WifiJoin::Failed);
        close_sock(cmd_);
        close_sock(ev_);
        attached_ = false;
        m_.up = m_.connected = m_.no_address = m_.starting = m_.lost = false;
        m_.ip.clear();
        m_.scan = WifiScan::Idle;
        m_.nets.clear();
        m_.saved.clear();
        m_.join = WifiJoin::None;
        bss_.clear();
        events_.clear();
        ping_at_ = pong_by_ = 0;
        helper("down");
    } else if (want_ && !raised_ && !m_.lost) {
        helper("up");
    }
}

void Wifi::persist()
{
    int f = open(o_.conf.c_str(), O_RDONLY | O_CLOEXEC);
    if (f >= 0) {
        fsync(f);
        ::close(f);
    }
    fsync_dir(dir_of(o_.conf));
}

void Wifi::count_conf()
{
    if (!attached_) {
        std::string conf = slurp(o_.conf, true);
        m_.saved_count = wpa_conf_networks(conf);
        wipe_text(conf);
    }
}

pid_t Wifi::pid_file(const char* name) const
{
    std::string s = slurp(o_.run + "/" + name + ".pid");
    return s.empty() ? -1 : (pid_t)atoi(s.c_str());
}

bool Wifi::daemon_alive() const { return alive(pid_file("wpa_supplicant"), o_.daemon.c_str()); }

bool Wifi::alive(pid_t p, const char* name) const
{
    if (p <= 0)
        return false;
    std::string c = slurp("/proc/" + std::to_string(p) + "/cmdline");
    std::replace(c.begin(), c.end(), '\0', ' ');
    std::string st = slurp("/proc/" + std::to_string(p) + "/stat");
    size_t rp = st.rfind(')');
    if (rp != std::string::npos && rp + 2 < st.size() && st[rp + 2] == 'Z')
        return false;
    return c.find(name) != std::string::npos;
}

void Wifi::publish()
{
    if (attached_)
        m_.saved_count = (int)m_.saved.size();
    if (m_.ip != link_ip_) {
        link_ip_ = m_.ip;
        link_gen_++;
        if (o_.link)
            o_.link(link_ip_, link_gen_);
    }
    if (same(m_, shown_) && !first_)
        return;
    if (o_.news)
        o_.news(m_);
    std::lock_guard<std::mutex> l(mu_);
    first_ = false;
    shown_ = m_;
    fresh_ = true;
    kick(efd_);
}

void Wifi::loop()
{
    tid_ = self_tid();
    if (DIR* d = opendir(o_.run.c_str())) {
        while (dirent* e = readdir(d))
            if (!strncmp(e->d_name, "funeos-", sizeof("funeos-") - 1))
                unlink((o_.run + "/" + e->d_name).c_str());
        closedir(d);
    }
    struct stat st;
    raised_ = stat((o_.run + "/wpa_supplicant.pid").c_str(), &st) == 0 ||
              stat((o_.run + "/udhcpc.pid").c_str(), &st) == 0 || stat((o_.run + "/lock").c_str(), &st) == 0;
    if (raised_)
        line("daemons left from before, down");
    count_conf();
    for (;;) {
        int64_t now = wifi_now_ms();
        reconcile();
        pump_helper(now);
        import_txt();
        publish();
        pollfd p[3] = {{wake_, POLLIN, 0}, {ev_.fd, POLLIN, 0}, {hfd_, POLLIN, 0}};
        poll(p, 3, next_wait(wifi_now_ms()));
        drain(wake_);
        std::deque<WifiCommand> cmds;
        {
            std::lock_guard<std::mutex> l(mu_);
            if (quit_)
                return;
            cmds.swap(cmds_);
        }
        if (p[1].revents)
            read_events();
        if (p[2].revents)
            read_helper();
        pump_helper(wifi_now_ms());
        for (WifiCommand& c : cmds) {
            command(c);
            wipe_text(c.psk);
        }
        while (!events_.empty()) {
            std::string s = events_.front();
            events_.pop_front();
            handle(wpa_event(s));
        }
        if (dead_) {
            dead_ = false;
            if (attached_ || raised_)
                fail_once();
        }
        timers(wifi_now_ms());
    }
}

}
