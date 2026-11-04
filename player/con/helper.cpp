#include "helper.h"

#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <deque>
#include <dirent.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

#include "../lib/md5.h"
#include "exec.h"
#include "proto.h"
#include "trust.h"

namespace fd::con {

int64_t clock_ms(clockid_t c)
{
    timespec t {};
    clock_gettime(c, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

int sock_queued(int family, int tiocoutq, int sndbuf)
{
    if (family == 31)
        return sndbuf > tiocoutq ? sndbuf - tiocoutq : 0;
    return tiocoutq;
}

Env real_env()
{
    Env e;
    e.clock = clock_ms;
    e.fs = [](const char* p, struct statvfs* s) { return statvfs(p, s); };
    e.random = [](void* b, size_t n) { return getrandom(b, n, 0); };
    e.readf = [](int fd, void* b, size_t n) { return ::read(fd, b, n); };
    e.queued = [](int fd) -> int {
        int q = 0;
        if (ioctl(fd, TIOCOUTQ, &q) != 0)
            return 0;
        sockaddr_storage ss;
        socklen_t sl = sizeof ss;
        int family = 0, sndbuf = 0;
        if (getsockname(fd, (sockaddr*)&ss, &sl) == 0)
            family = ss.ss_family;
        socklen_t bl = sizeof sndbuf;
        if (family == 31)
            getsockopt(fd, SOL_SOCKET, SO_SNDBUF, &sndbuf, &bl);
        return sock_queued(family, q, sndbuf);
    };
    return e;
}

namespace {

int64_t real_ms()
{
    timespec t {};
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

int read_volume(const Paths& p)
{
    int fd = ::open((p.data() + "/state.json").c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0)
        return 0;
    struct stat vst;
    if (fstat(fd, &vst) != 0 || !S_ISREG(vst.st_mode)) {
        ::close(fd);
        return 0;
    }
    std::string s;
    char b[1024];
    ssize_t n;
    while ((n = read(fd, b, sizeof b)) > 0) {
        s.append(b, (size_t)n);
        if (s.size() > 65536)
            break;
    }
    ::close(fd);
    size_t at = s.find("\"volume\"");
    if (at == std::string::npos)
        return 0;
    at = s.find(':', at);
    if (at == std::string::npos)
        return 0;
    at++;
    while (at < s.size() && (s[at] == ' ' || s[at] == '\t'))
        at++;
    int v = 0;
    bool any = false;
    while (at < s.size() && s[at] >= '0' && s[at] <= '9') {
        v = v * 10 + (s[at] - '0');
        any = true;
        at++;
    }
    return any ? v : 0;
}

bool ctrl_free(const std::string& s)
{
    for (unsigned char c : s)
        if (c < 0x20 || c == 0x7f)
            return false;
    return true;
}

bool nul_free(const std::string& s)
{
    for (char c : s)
        if (c == '\0')
            return false;
    return true;
}

struct RunJob {
    pid_t pid = -1;
    int out = -1, err = -1;
    bool out_open = false, err_open = false;
    int64_t start = 0, timeout_ms = 0;
    clockid_t clk = CLOCK_MONOTONIC;
    uint64_t cap = 0, sent = 0;
    bool capped = false, timed = false, killed = false, nohold = false, term_sent = false, reaped = false;
    int64_t kill_at = 0;
    int code = 0, sig = 0;
    uint16_t job = 0;
};

class Conn {
public:
    Conn(int sock, int status, const Env& e)
        : sock_(sock), status_(status), e_(e), p_ {e.root, geteuid()}
    {
    }

    int run()
    {
        int flags = fcntl(sock_, F_GETFL, 0);
        fcntl(sock_, F_SETFL, (flags < 0 ? 0 : flags) | O_NONBLOCK);
        real_start_ = real_ms();

        if (!read_key(p_.key(), p_.uid, key_))
            return bail("nokey");
        if (!seq_zero(p_.seq()))
            return bail("seq");
        if (e_.random(nd_, kNonce) != (ssize_t)kNonce)
            return bail("rng");

        Frame h;
        h.type = Hello;
        h.body += (char)kMajor;
        h.body += (char)kMinor;
        h.body.append((const char*)nd_, kNonce);
        send_plain(h);

        accept_ms_ = e_.clock(CLOCK_MONOTONIC);
        last_in_ms_ = accept_ms_;
        last_out_ms_ = accept_ms_;
        idle_since_ = accept_ms_;

        while (!closing_) {
            if (e_.cap_ms >= 0 && real_ms() - real_start_ > e_.cap_ms)
                break;
            deadlines();
            if (closing_)
                break;
            pump_run();
            pump_get();
            reap_bg();
            pollfd pf[4];
            int n = 0;
            int si = n;
            pf[n].fd = sock_;
            pf[n].events = POLLIN | (out_pending() ? POLLOUT : 0);
            pf[n].revents = 0;
            n++;
            bool want_child = run_.capped || out_pending() < (256u << 10);
            int oi = -1, ei = -1;
            if (run_.out_open && want_child) {
                oi = n;
                pf[n].fd = run_.out;
                pf[n].events = POLLIN;
                pf[n].revents = 0;
                n++;
            }
            if (run_.err_open && want_child) {
                ei = n;
                pf[n].fd = run_.err;
                pf[n].events = POLLIN;
                pf[n].revents = 0;
                n++;
            }
            int ti = -1;
            if (e_.term_fd >= 0) {
                ti = n;
                pf[n].fd = e_.term_fd;
                pf[n].events = POLLIN;
                pf[n].revents = 0;
                n++;
            }
            int pr = poll(pf, n, poll_timeout());
            if (pr < 0) {
                if (errno == EINTR)
                    continue;
                break;
            }
            if (ti >= 0 && (pf[ti].revents & (POLLIN | POLLHUP | POLLERR))) {
                closing_ = true;
                continue;
            }
            if (pf[si].revents & POLLOUT)
                flush();
            if (pf[si].revents & (POLLIN | POLLHUP | POLLERR))
                on_sock();
            if (oi >= 0 && (pf[oi].revents & (POLLIN | POLLHUP | POLLERR)))
                drain_child(run_.out, run_.out_open, false);
            if (ei >= 0 && (pf[ei].revents & (POLLIN | POLLHUP | POLLERR)))
                drain_child(run_.err, run_.err_open, true);
            idle_signal();
        }
        if (run_.pid > 0 && !run_.reaped) {
            stop_group(run_.pid, SIGTERM, run_.reaped);
            int64_t until = real_ms() + kKillGraceMs;
            while (!(run_.reaped = reap(run_.pid, run_.code, run_.sig)) && real_ms() < until)
                usleep(10000);
            if (!run_.reaped) {
                stop_group(run_.pid, SIGKILL, run_.reaped);
                int64_t kuntil = real_ms() + 1000;
                while (!(run_.reaped = reap(run_.pid, run_.code, run_.sig)) && real_ms() < kuntil)
                    usleep(10000);
            }
        }
        if (state_ == Putting)
            put_discard();
        if (get_fd_ >= 0) {
            ::close(get_fd_);
            get_fd_ = -1;
        }
        if (authed_)
            log_line(ts() + " close");
        flush_block();
        ::shutdown(sock_, SHUT_RDWR);
        return 0;
    }

private:
    int bail(const char* why)
    {
        Frame f;
        f.type = Err;
        f.body = why;
        send_plain(f);
        flush_block();
        ::shutdown(sock_, SHUT_RDWR);
        return 1;
    }

    size_t out_pending() const { return out_.size() - out_off_; }

    void send_plain(const Frame& f) { out_ += encode(f); }

    void send_sealed(const Frame& f)
    {
        out_ += seal(ks_, kDev, co_++, f);
    }

    void send(const Frame& f)
    {
        if (authed_)
            send_sealed(f);
        else
            send_plain(f);
    }

    void status(char b)
    {
        if (status_ >= 0) {
            ssize_t r = write(status_, &b, 1);
            if (r < 0 && errno == EPIPE)
                closing_ = true;
        }
    }

    void set_busy(bool b)
    {
        if (b && !authed_)
            return;
        if (b == busy_)
            return;
        busy_ = b;
        if (b) {
            status(kStBusy);
            idle_reported_ = false;
        } else {
            idle_since_ = e_.clock(CLOCK_MONOTONIC);
        }
    }

    bool fully_idle() const
    {
        if (!authed_ || out_pending())
            return false;
        if (state_ == Idle && run_.pid < 0 && queue_.empty())
            return true;
        return state_ == Running && run_.pid > 0 && run_.nohold && queue_.empty();
    }

    void idle_signal()
    {
        if (!fully_idle()) {
            set_busy(true);
            return;
        }
        set_busy(false);
        if (idle_reported_)
            return;
        int q = e_.queued ? e_.queued(sock_) : 0;
        int64_t now = e_.clock(CLOCK_MONOTONIC);
        if (q <= 0 || now - idle_since_ >= kDrainMs) {
            status(kStIdle);
            idle_reported_ = true;
        }
    }

    void done()
    {
        status(kStDone);
        idle_since_ = e_.clock(CLOCK_MONOTONIC);
        idle_reported_ = false;
    }

    std::string ts()
    {
        timespec r {}, b {};
        clock_gettime(CLOCK_REALTIME, &r);
        clock_gettime(CLOCK_BOOTTIME, &b);
        char buf[48];
        snprintf(buf, sizeof buf, "%lld %lld", (long long)(r.tv_sec * 1000 + r.tv_nsec / 1000000),
                 (long long)(b.tv_sec * 1000 + b.tv_nsec / 1000000));
        return buf;
    }

    int log_open(bool excl)
    {
        int flags = O_WRONLY | O_APPEND | O_CREAT | O_NOFOLLOW | O_CLOEXEC | (excl ? O_EXCL : 0);
        int fd = ::open(p_.log().c_str(), flags, 0600);
        if (fd < 0)
            return -1;
        struct stat st;
        if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_uid != p_.uid || (st.st_mode & 077) ||
            st.st_nlink != 1) {
            ::close(fd);
            return -1;
        }
        return fd;
    }

    void log_line(const std::string& s)
    {
        if (log_fd_ < 0)
            log_fd_ = log_open(false);
        if (log_fd_ < 0)
            return;
        struct stat st;
        if (fstat(log_fd_, &st) == 0 && st.st_size >= (off_t)kLogCap) {
            ::close(log_fd_);
            std::string old = p_.log() + ".0";
            unlink(old.c_str());
            if (rename(p_.log().c_str(), old.c_str()) != 0)
                unlink(p_.log().c_str());
            log_fd_ = log_open(true);
            if (log_fd_ < 0)
                return;
        }
        std::string line = s;
        line += '\n';
        ssize_t w = write(log_fd_, line.data(), line.size());
        (void)w;
    }

    static bool log_word_ok(const std::string& w)
    {
        if (w.empty())
            return false;
        for (unsigned char c : w) {
            bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' ||
                      c == '_' || c == '/' || c == '-';
            if (!ok)
                return false;
        }
        return true;
    }

    void log_cmd(const char* op, const std::string& text)
    {
        size_t sp = text.find_first_of(" \t\n");
        std::string word = text.substr(0, sp == std::string::npos ? text.size() : sp);
        if (!log_word_ok(word))
            word = "-";
        uint8_t h[kMac];
        sha256(text.data(), text.size(), h);
        log_line(ts() + " " + op + " " + word + " " + std::to_string(text.size()) + " " + hex(h, 8));
    }

    void compact()
    {
        if (out_off_ >= out_.size()) {
            out_.clear();
            out_off_ = 0;
        } else if (out_off_ > out_.size() / 2) {
            out_.erase(0, out_off_);
            out_off_ = 0;
        }
    }

    void flush()
    {
        while (out_off_ < out_.size()) {
            ssize_t w = write(sock_, out_.data() + out_off_, out_.size() - out_off_);
            if (w > 0) {
                out_off_ += (size_t)w;
                last_out_ms_ = e_.clock(CLOCK_MONOTONIC);
                continue;
            }
            if (w < 0 && errno == EINTR)
                continue;
            if (w < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
                break;
            closing_ = true;
            return;
        }
        compact();
    }

    void flush_block()
    {
        int64_t until = real_ms() + kDrainMs;
        while (out_off_ < out_.size() && real_ms() < until) {
            pollfd pf {sock_, POLLOUT, 0};
            int pr = poll(&pf, 1, (int)(until - real_ms()));
            if (pr <= 0)
                break;
            if (!(pf.revents & POLLOUT))
                break;
            ssize_t w = write(sock_, out_.data() + out_off_, out_.size() - out_off_);
            if (w > 0)
                out_off_ += (size_t)w;
            else if (w < 0 && errno == EINTR)
                continue;
            else
                break;
        }
        compact();
    }

    void on_sock()
    {
        set_busy(true);
        char b[4096];
        for (;;) {
            ssize_t r = read(sock_, b, sizeof b);
            if (r > 0) {
                in_.append(b, (size_t)r);
                if (in_.size() > kMaxPayload + kHeader + kTag + 4096) {
                    parse();
                    if (in_.size() > kMaxPayload + kHeader + kTag + 4096) {
                        closing_ = true;
                        return;
                    }
                }
                continue;
            }
            if (r == 0) {
                closing_ = true;
                return;
            }
            if (errno == EINTR)
                continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK)
                break;
            closing_ = true;
            return;
        }
        last_in_ms_ = e_.clock(CLOCK_MONOTONIC);
        parse();
    }

    void parse()
    {
        if (closing_)
            return;
        for (;;) {
            if (in_.size() < kHeader)
                return;
            uint32_t len;
            Frame f;
            parse_header((const uint8_t*)in_.data(), len, f);
            if (len > kMaxPayload) {
                closing_ = true;
                return;
            }
            size_t need = kHeader + len + (authed_ ? kTag : 0);
            if (in_.size() < need)
                return;
            f.body = in_.substr(kHeader, len);
            if (authed_) {
                uint8_t want[kTag];
                tag(ks_, kCli, ci_, (const uint8_t*)in_.data(), f.body.data(), f.body.size(), want);
                if (!same(want, (const uint8_t*)in_.data() + kHeader + len, kTag)) {
                    in_.clear();
                    closing_ = true;
                    return;
                }
                ci_++;
            }
            in_.erase(0, need);
            if (!authed_)
                pre_auth(f);
            else
                post_auth(f);
            if (closing_)
                return;
        }
    }

    void preauth_err()
    {
        Frame e;
        e.type = Err;
        e.body = "preauth";
        send_plain(e);
        closing_ = true;
    }

    void pre_auth(const Frame& f)
    {
        if (++pre_frames_ > kPreAuthFrames) {
            closing_ = true;
            return;
        }
        if (f.type == Ping) {
            if (!f.body.empty())
                preauth_err();
            return;
        }
        if (f.type == Auth) {
            if (f.body.size() != kNonce + kMac) {
                preauth_err();
                return;
            }
            const uint8_t* nc = (const uint8_t*)f.body.data();
            const uint8_t* mac = nc + kNonce;
            uint8_t want[kMac];
            proof(key_, "funecon cli", nd_, nc, want);
            if (!same(want, mac, kMac)) {
                status(kStMac);
                log_line(ts() + " authfail");
                Frame e;
                e.type = Err;
                e.body = "auth";
                send_plain(e);
                closing_ = true;
                return;
            }
            memcpy(nc_, nc, kNonce);
            proof(key_, "funecon session", nd_, nc_, ks_);
            Frame pr;
            pr.type = Proof;
            uint8_t dm[kMac];
            proof(key_, "funecon dev", nd_, nc_, dm);
            pr.body.append((const char*)dm, kMac);
            send_plain(pr);
            wipe(key_, sizeof key_);
            authed_ = true;
            idle_since_ = e_.clock(CLOCK_MONOTONIC);
            log_line(ts() + " connect");
            return;
        }
        preauth_err();
    }

    void err(uint16_t job, const char* why)
    {
        Frame f;
        f.type = Err;
        f.job = job;
        f.body = why;
        send(f);
    }

    void post_auth(const Frame& f)
    {
        last_in_ms_ = e_.clock(CLOCK_MONOTONIC);
        switch (f.type) {
        case Ping: {
            Frame p;
            p.type = Pong;
            send(p);
            done();
            return;
        }
        case Kill:
            if (run_.pid > 0 && (f.job == 0 || f.job == run_.job) && !run_.term_sent) {
                stop_group(run_.pid, SIGTERM, run_.reaped);
                run_.term_sent = true;
                run_.killed = true;
                run_.kill_at = e_.clock(run_.clk) + kKillGraceMs;
            }
            return;
        case Run:
        case Get:
        case Put:
        case Bg:
            if (state_ == Putting) {
                err(f.job, "putstate");
                abort_put();
                return;
            }
            if (run_.pid > 0 || state_ == Getting || !pending_empty()) {
                if (queue_.size() + 1 >= kBatch) {
                    closing_ = true;
                    return;
                }
                queue_.push_back(f);
                return;
            }
            start_request(f);
            return;
        case Data:
            if (state_ == Putting && f.job == put_job_)
                put_data(f);
            else
                closing_ = true;
            return;
        case End:
            if (state_ == Putting && f.job == put_job_)
                put_end(f);
            else
                closing_ = true;
            return;
        default:
            closing_ = true;
            return;
        }
    }

    bool pending_empty() const { return queue_.empty(); }

    void next()
    {
        while (!queue_.empty() && run_.pid < 0 && state_ == Idle) {
            Frame f = queue_.front();
            queue_.pop_front();
            start_request(f);
        }
    }

    void start_request(const Frame& f)
    {
        if (f.type == Run)
            start_run_req(f);
        else if (f.type == Bg)
            start_bg(f);
        else if (f.type == Get)
            start_get(f);
        else if (f.type == Put)
            start_put(f);
    }

    void start_run_req(const Frame& f)
    {
        if (f.body.size() < 8) {
            err(f.job, "runfmt");
            done();
            next();
            return;
        }
        uint32_t t = get_u32(f.body.data());
        uint32_t cap = get_u32(f.body.data() + 4);
        std::string cmd = f.body.substr(8);
        if (!nul_free(cmd)) {
            err(f.job, "fmt");
            done();
            next();
            return;
        }
        if (t == 0 || t > kRunMaxMs)
            t = t == 0 ? kRunDefaultMs : kRunMaxMs;
        if (cap == 0 || cap > kCapMax)
            cap = cap == 0 ? kCapDefault : kCapMax;
        run_ = RunJob {};
        run_.nohold = (f.flags & kNoHold) != 0;
        run_.clk = (f.flags & kNoHold) ? CLOCK_BOOTTIME : CLOCK_MONOTONIC;
        run_.timeout_ms = t;
        run_.cap = cap;
        run_.job = f.job;
        run_.pid = start_run(e_.shell, cmd, run_.out, run_.err);
        if (run_.pid < 0) {
            err(f.job, "spawn");
            run_ = RunJob {};
            done();
            next();
            return;
        }
        run_.out_open = run_.err_open = true;
        run_.start = e_.clock(run_.clk);
        state_ = Running;
        log_cmd("run", cmd);
    }

    void drain_child(int fd, bool& open, bool stderr_chan)
    {
        char b[16384];
        for (int reads = 0; reads < 4; reads++) {
            ssize_t r = read(fd, b, sizeof b);
            if (r > 0) {
                if (!run_.capped) {
                    size_t room = run_.sent < run_.cap ? (size_t)(run_.cap - run_.sent) : 0;
                    size_t take = (size_t)r <= room ? (size_t)r : room;
                    if (take) {
                        Frame o;
                        o.type = Out;
                        o.flags = stderr_chan ? kStderr : 0;
                        o.job = run_.job;
                        o.body.assign(b, take);
                        send(o);
                        run_.sent += take;
                    }
                    if ((size_t)r > room)
                        run_.capped = true;
                }
                if (out_pending() > (4u << 20))
                    flush();
                continue;
            }
            if (r == 0) {
                open = false;
                ::close(fd);
                return;
            }
            if (errno == EINTR)
                continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK)
                return;
            open = false;
            ::close(fd);
            return;
        }
    }

    void reap_bg()
    {
        for (size_t i = 0; i < bg_pids_.size();) {
            int c, s;
            if (reap(bg_pids_[i], c, s))
                bg_pids_.erase(bg_pids_.begin() + i);
            else
                i++;
        }
    }

    void pump_run()
    {
        if (run_.pid < 0)
            return;
        if (!run_.reaped && reap(run_.pid, run_.code, run_.sig))
            run_.reaped = true;
        if (run_.reaped && (run_.out_open || run_.err_open) && run_.term_sent && kill(-run_.pid, 0) != 0 &&
            errno == ESRCH) {
            if (run_.out_open) {
                ::close(run_.out);
                run_.out_open = false;
            }
            if (run_.err_open) {
                ::close(run_.err);
                run_.err_open = false;
            }
        }
        if (run_.reaped && !run_.out_open && !run_.err_open) {
            Frame e;
            e.type = Exit;
            put_u32(e.body, (uint32_t)run_.code);
            put_u32(e.body, (uint32_t)run_.sig);
            put_u32(e.body, (uint32_t)(e_.clock(run_.clk) - run_.start));
            put_u32(e.body, (uint32_t)read_volume(p_));
            uint16_t fl = (run_.timed ? 1 : 0) | (run_.capped ? 2 : 0) | (run_.killed ? 4 : 0);
            put_u16(e.body, fl);
            e.job = run_.job;
            send(e);
            log_line(ts() + " exit " + std::to_string(run_.code));
            run_ = RunJob {};
            state_ = Idle;
            done();
            next();
        }
    }

    void start_bg(const Frame& f)
    {
        if (f.body.size() < 2) {
            err(f.job, "bgfmt");
            done();
            next();
            return;
        }
        uint16_t ll = get_u16(f.body.data());
        if (f.body.size() < (size_t)2 + ll) {
            err(f.job, "bgfmt");
            done();
            next();
            return;
        }
        std::string logpath = f.body.substr(2, ll);
        std::string cmd = f.body.substr(2 + ll);
        if (!nul_free(cmd) || !ctrl_free(logpath)) {
            err(f.job, "fmt");
            done();
            next();
            return;
        }
        int logfd = create(logpath, p_.uid);
        if (logfd < 0) {
            err(f.job, "bglog");
            done();
            next();
            return;
        }
        pid_t pid = spawn_bg(e_.shell, cmd, logfd);
        ::close(logfd);
        if (pid < 0) {
            unlink(logpath.c_str());
            err(f.job, "spawn");
            done();
            next();
            return;
        }
        bg_pids_.push_back(pid);
        Frame o;
        o.type = Ok;
        o.job = f.job;
        put_u32(o.body, (uint32_t)pid);
        send(o);
        log_cmd("bg", cmd);
        done();
        next();
    }

    void start_get(const Frame& f)
    {
        std::string path = f.body;
        if (!ctrl_free(path)) {
            err(f.job, "fmt");
            done();
            next();
            return;
        }
        int fd = ::open(path.c_str(), O_PATH | O_NOFOLLOW | O_CLOEXEC);
        if (fd < 0) {
            err(f.job, "open");
            done();
            next();
            return;
        }
        struct stat st;
        if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
            ::close(fd);
            err(f.job, "notreg");
            done();
            next();
            return;
        }
        char proc[64];
        snprintf(proc, sizeof proc, "/proc/self/fd/%d", fd);
        int rfd = ::open(proc, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        ::close(fd);
        if (rfd < 0) {
            err(f.job, "open");
            done();
            next();
            return;
        }
        get_fd_ = rfd;
        get_job_ = f.job;
        get_size_ = 0;
        get_md5_ = Md5 {};
        state_ = Getting;
        log_line(ts() + " get " + path);
    }

    void pump_get()
    {
        if (state_ != Getting)
            return;
        while (out_pending() < (256u << 10)) {
            char b[16384];
            ssize_t r = e_.readf(get_fd_, b, sizeof b);
            if (r > 0) {
                get_md5_.update(b, (size_t)r);
                get_size_ += (uint64_t)r;
                Frame d;
                d.type = Data;
                d.job = get_job_;
                d.body.assign(b, (size_t)r);
                send(d);
                continue;
            }
            if (r < 0 && errno == EINTR)
                continue;
            if (r < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
                ::close(get_fd_);
                get_fd_ = -1;
                err(get_job_, "read");
                state_ = Idle;
                done();
                next();
                return;
            }
            ::close(get_fd_);
            get_fd_ = -1;
            Frame en;
            en.type = End;
            en.job = get_job_;
            put_u64(en.body, get_size_);
            std::string hx = get_md5_.hex();
            std::string raw;
            unhex(hx, raw);
            en.body.append(raw);
            send(en);
            state_ = Idle;
            done();
            next();
            return;
        }
    }

    void sweep_tmps(const std::string& dir)
    {
        DIR* d = opendir(dir.c_str());
        if (!d)
            return;
        int dfd = dirfd(d);
        struct dirent* de;
        while ((de = readdir(d)) != nullptr) {
            const char* name = de->d_name;
            size_t len = strlen(name);
            if (len < 14 || memcmp(name + len - 4, ".tmp", 4) != 0)
                continue;
            size_t e = len - 4, i = e;
            while (i > 0 && name[i - 1] >= '0' && name[i - 1] <= '9')
                i--;
            if (i == e || e - i > 10 || i < 9 || memcmp(name + i - 9, ".funecon.", 9) != 0)
                continue;
            long pid = 0;
            for (size_t k = i; k < e; k++)
                pid = pid * 10 + (name[k] - '0');
            if (pid == (long)getpid())
                continue;
            if (kill((pid_t)pid, 0) == 0 || errno != ESRCH)
                continue;
            struct stat st;
            if (fstatat(dfd, name, &st, AT_SYMLINK_NOFOLLOW) != 0)
                continue;
            if (!S_ISREG(st.st_mode) || st.st_uid != p_.uid || (st.st_mode & 07777) != 0600 || st.st_nlink != 1)
                continue;
            unlinkat(dfd, name, 0);
        }
        closedir(d);
    }

    void start_put(const Frame& f)
    {
        if (f.body.size() < 12) {
            err(f.job, "putfmt");
            done();
            next();
            return;
        }
        uint32_t mode = get_u32(f.body.data()) & 0777;
        uint64_t size = get_u64(f.body.data() + 4);
        std::string path = f.body.substr(12);
        if (!ctrl_free(path)) {
            err(f.job, "fmt");
            done();
            next();
            return;
        }
        std::string dir = path;
        size_t slash = dir.rfind('/');
        dir = slash == std::string::npos ? "." : slash == 0 ? "/" : dir.substr(0, slash);
        sweep_tmps(dir);
        struct statvfs vs;
        uint64_t avail = e_.fs(dir.c_str(), &vs) == 0 ? (uint64_t)vs.f_bavail * vs.f_bsize : 0;
        if (avail < kPutSpare || size > avail - kPutSpare) {
            err(f.job, "space");
            done();
            next();
            return;
        }
        char suf[64];
        snprintf(suf, sizeof suf, ".funecon.%d.tmp", (int)getpid());
        put_tmp_ = path + suf;
        put_path_ = path;
        put_mode_ = mode;
        put_size_ = size;
        put_recv_ = 0;
        put_job_ = f.job;
        put_md5_ = Md5 {};
        put_fd_ = create(put_tmp_, p_.uid);
        if (put_fd_ < 0) {
            err(f.job, "tmp");
            put_tmp_.clear();
            done();
            next();
            return;
        }
        state_ = Putting;
        log_line(ts() + " put " + path);
        Frame o;
        o.type = Ok;
        o.job = f.job;
        send(o);
    }

    void put_data(const Frame& f)
    {
        if (put_recv_ + f.body.size() > put_size_) {
            err(put_job_, "oversize");
            abort_put();
            return;
        }
        if (write(put_fd_, f.body.data(), f.body.size()) != (ssize_t)f.body.size()) {
            err(put_job_, "write");
            abort_put();
            return;
        }
        put_md5_.update(f.body.data(), f.body.size());
        put_recv_ += f.body.size();
    }

    void put_end(const Frame& f)
    {
        bool ok = f.body.size() == 8 + 16 && get_u64(f.body.data()) == put_size_ && put_recv_ == put_size_;
        if (ok) {
            std::string hx = put_md5_.hex(), raw;
            unhex(hx, raw);
            ok = memcmp(raw.data(), f.body.data() + 8, 16) == 0;
        }
        if (!ok) {
            err(put_job_, "verify");
            abort_put();
            return;
        }
        if (fchmod(put_fd_, (mode_t)put_mode_) != 0 || fsync(put_fd_) != 0) {
            err(put_job_, "commit");
            abort_put();
            return;
        }
        ::close(put_fd_);
        put_fd_ = -1;
        if (rename(put_tmp_.c_str(), put_path_.c_str()) != 0) {
            unlink(put_tmp_.c_str());
            err(put_job_, "rename");
            put_reset();
            done();
            next();
            return;
        }
        std::string dir = put_path_;
        size_t slash = dir.rfind('/');
        dir = slash == std::string::npos ? "." : slash == 0 ? "/" : dir.substr(0, slash);
        int d = ::open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (d >= 0) {
            fsync(d);
            ::close(d);
        }
        Frame o;
        o.type = Ok;
        o.job = put_job_;
        send(o);
        put_reset();
        done();
        next();
    }

    void put_discard()
    {
        if (put_fd_ >= 0)
            ::close(put_fd_);
        put_fd_ = -1;
        if (!put_tmp_.empty())
            unlink(put_tmp_.c_str());
        put_reset();
    }

    void abort_put()
    {
        put_discard();
        done();
        next();
    }

    void put_reset()
    {
        state_ = state_ == Putting ? Idle : state_;
        put_tmp_.clear();
        put_path_.clear();
        put_fd_ = -1;
        put_recv_ = put_size_ = 0;
    }

    void deadlines()
    {
        int64_t now = e_.clock(CLOCK_MONOTONIC);
        if (!authed_) {
            if (now - accept_ms_ >= kAuthMs)
                closing_ = true;
            return;
        }
        if (run_.pid > 0) {
            int64_t rn = e_.clock(run_.clk);
            if (!run_.term_sent && rn - run_.start >= run_.timeout_ms) {
                stop_group(run_.pid, SIGTERM, run_.reaped);
                run_.term_sent = true;
                run_.timed = true;
                run_.kill_at = rn + kKillGraceMs;
            } else if (run_.term_sent && rn >= run_.kill_at) {
                stop_group(run_.pid, SIGKILL, run_.reaped);
                run_.kill_at = rn + kKillGraceMs;
            }
            return;
        }
        if (state_ == Putting) {
            if (now - last_in_ms_ >= kIdleMs)
                closing_ = true;
            return;
        }
        if (state_ == Getting) {
            if (now - last_out_ms_ >= kIdleMs)
                closing_ = true;
            return;
        }
        if (state_ == Idle && pending_empty() && now - last_in_ms_ >= kIdleMs)
            closing_ = true;
    }

    int poll_timeout()
    {
        int64_t mono = e_.clock(CLOCK_MONOTONIC);
        int64_t rem = -1;
        auto soon = [&](int64_t r) {
            if (r >= 0 && (rem < 0 || r < rem))
                rem = r;
        };
        if (!authed_) {
            soon(accept_ms_ + kAuthMs - mono);
        } else if (run_.pid > 0) {
            int64_t rn = e_.clock(run_.clk);
            soon(run_.term_sent ? run_.kill_at - rn : run_.start + run_.timeout_ms - rn);
        } else if (state_ == Putting) {
            soon(last_in_ms_ + kIdleMs - mono);
        } else if (state_ == Getting) {
            soon(last_out_ms_ + kIdleMs - mono);
        } else if (state_ == Idle && pending_empty()) {
            soon(last_in_ms_ + kIdleMs - mono);
        }
        if (fully_idle() && !idle_reported_)
            soon(idle_since_ + kDrainMs - mono);
        int to = rem < 0 ? 150 : (rem > 0 ? (int)rem : 0);
        if (run_.pid > 0 && !run_.reaped && to > 150)
            to = 150;
        if (!bg_pids_.empty() && to > 150)
            to = 150;
        if (fully_idle() && !idle_reported_ && to > 100)
            to = 100;
        if (e_.cap_ms >= 0 && to > 150)
            to = 150;
        return to;
    }

    enum State { Idle, Running, Getting, Putting };

    int sock_, status_;
    const Env& e_;
    Paths p_;

    std::string in_, out_;
    size_t out_off_ = 0;
    bool authed_ = false, closing_ = false, busy_ = false, idle_reported_ = false;
    int pre_frames_ = 0;
    uint64_t ci_ = 0, co_ = 0;
    uint8_t key_[kKey], nd_[kNonce], nc_[kNonce], ks_[kKey];

    State state_ = Idle;
    RunJob run_;
    std::deque<Frame> queue_;
    std::vector<pid_t> bg_pids_;

    int get_fd_ = -1;
    uint16_t get_job_ = 0;
    uint64_t get_size_ = 0;
    Md5 get_md5_;

    int put_fd_ = -1;
    uint16_t put_job_ = 0;
    uint32_t put_mode_ = 0;
    uint64_t put_size_ = 0, put_recv_ = 0;
    std::string put_tmp_, put_path_;
    Md5 put_md5_;

    int64_t accept_ms_ = 0, last_in_ms_ = 0, last_out_ms_ = 0, idle_since_ = 0, real_start_ = 0;
    int log_fd_ = -1;
};

}

int serve(int sock, int status, const Env& e)
{
    Conn c(sock, status, e);
    return c.run();
}

}
