#include "glclient.h"

#include <algorithm>
#include <cerrno>
#include <climits>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <dirent.h>
#include <fcntl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#include "../core/log.h"
#include "../lib/util.h"
#include "../svc/spawn.h"

namespace fd {

namespace gp = glproto;

namespace {

int64_t mono_ns()
{
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}

pid_t reap_nohang(pid_t pid, int* st) { return waitpid(pid, st, WNOHANG); }

bool exists(const std::string& p)
{
    struct stat st;
    return lstat(p.c_str(), &st) == 0;
}

bool galcore_open()
{
    DIR* d = opendir("/proc/self/fd");
    if (!d)
        return false;
    bool found = false;
    while (dirent* e = readdir(d)) {
        if (e->d_name[0] == '.')
            continue;
        char path[320], link[128] = {};
        snprintf(path, sizeof path, "/proc/self/fd/%s", e->d_name);
        if (readlink(path, link, sizeof link - 1) > 0 && strstr(link, "galcore"))
            found = true;
    }
    closedir(d);
    return found;
}

const char* fault_name(GlFault f)
{
    switch (f) {
    case GlFault::None:
        return "none";
    case GlFault::Refused:
        return "off";
    case GlFault::Init:
        return "init failed";
    case GlFault::Exit:
        return "helper exit";
    case GlFault::Hung:
        return "hung";
    case GlFault::Bad:
        return "bad reply";
    }
    return "?";
}

}

int gl_read_count(const std::string& path)
{
    std::vector<uint8_t> b;
    if (!read_file(path, b, 64))
        return 0;
    std::string s(b.begin(), b.end());
    char* end = nullptr;
    long v = strtol(s.c_str(), &end, 10);
    return end != s.c_str() && v > 0 && v < INT_MAX ? (int)v : 0;
}

bool gl_write_count(const std::string& path, int v)
{
    std::string s = std::to_string(v) + "\n";
    return write_atomic(path, s.data(), s.size());
}

namespace {

std::string first_line(const std::string& path)
{
    FILE* f = fopen(path.c_str(), "re");
    if (!f)
        return "";
    char b[256] = {};
    bool got = fgets(b, sizeof b, f) != nullptr;
    fclose(f);
    std::string s = got ? b : "";
    return s.substr(0, s.find('\n'));
}

bool fence_kind_ok(int fd, std::string& kind)
{
    char path[64], link[128] = {};
    snprintf(path, sizeof path, "/proc/self/fd/%d", fd);
    ssize_t n = readlink(path, link, sizeof link - 1);
    kind = n > 0 ? link : "";
    return kind.compare(0, 11, "anon_inode:") == 0;
}

}

GlClient::GlClient(GlConfig c) : cfg_(std::move(c))
{
    frames_.reserve(kGlInFlight);
    if (!cfg_.clock)
        cfg_.clock = mono_ns;
    if (!cfg_.reap)
        cfg_.reap = reap_nohang;
    pend_id_ = first_line(cfg_.boot_id) + "\n";
    fail_n_ = fails();
}

GlClient::~GlClient()
{
    stop();
    files();
    {
        std::lock_guard<std::mutex> l(wmu_);
        wquit_ = true;
    }
    wcv_.notify_all();
    if (wr_.joinable())
        wr_.join();
    close_fences();
    if (sock_ >= 0)
        ::close(sock_);
}

int64_t GlClient::now() const { return cfg_.clock(); }

bool GlClient::refuse(const std::string& why)
{
    state_ = GlState::Gone;
    fault_ = GlFault::Refused;
    why_ = why;
    fprintf(stderr, "funeos: gl off: %s\n", why.c_str());
    return false;
}

void GlClient::count_fail()
{
    if (counted_)
        return;
    counted_ = true;
    count_due_ = true;
}

int GlClient::fails() const
{
    std::string s = first_line(fail_path());
    size_t sp = s.find(' ');
    if (!cfg_.version.empty() && (sp == std::string::npos || s.substr(sp + 1) != cfg_.version))
        return 0;
    return gl_read_count(fail_path());
}

std::string GlClient::count_line(int n) const
{
    return std::to_string(n) + (cfg_.version.empty() ? "" : " " + cfg_.version) + "\n";
}

bool GlClient::write_pend()
{
    if (!write_atomic(pend_path(), pend_id_.data(), pend_id_.size()))
        return false;
    pend_on_ = true;
    return true;
}

void GlClient::files()
{
    int64_t t = now();
    int pend = -1;
    std::string fail;
    if (count_due_.exchange(false))
        fail = count_line(++fail_n_);
    if (pend_drop_.exchange(false) && pend_on_) {
        pend = 0;
        pend_on_ = false;
    }
    if (live_) {
        if (pend_on_ && inflight_ == 0 && t - busy_at_ >= cfg_.quiet_ns) {
            pend = 0;
            pend_on_ = false;
            pend_off_at_ = t;
        } else if (!pend_on_ && busy_at_ > pend_off_at_ && !pend_drop_) {
            pend = 1;
            pend_on_ = true;
        }
        int64_t f = first_done_;
        if (!decayed_ && f >= 0 && t - f >= cfg_.decay_ns) {
            decayed_ = true;
            if (fail_n_ > 0)
                fail = count_line(fail_n_ = 0);
        }
    }
    if (pend >= 0 || !fail.empty())
        put(pend, std::move(fail));
}

void GlClient::put(int pend, std::string fail)
{
    if (!cfg_.writer) {
        apply(pend, fail);
        return;
    }
    {
        std::lock_guard<std::mutex> l(wmu_);
        if (pend >= 0)
            want_pend_ = pend;
        if (!fail.empty())
            want_fail_ = std::move(fail);
        if (!wr_.joinable())
            wr_ = std::thread([this] { writer(); });
    }
    wcv_.notify_all();
}

void GlClient::apply(int pend, const std::string& fail)
{
    if (!fail.empty() && !write_atomic(fail_path(), fail.data(), fail.size()))
        fprintf(stderr, "funeos: gl %s not written: %s\n", fail_path().c_str(), strerror(errno));
    if (pend == 1 && !write_atomic(pend_path(), pend_id_.data(), pend_id_.size()))
        fprintf(stderr, "funeos: gl %s not written: %s\n", pend_path().c_str(), strerror(errno));
    if (pend == 0) {
        unlink(pend_path().c_str());
        fsync_dir(cfg_.data_dir);
    }
}

void GlClient::writer()
{
    std::unique_lock<std::mutex> l(wmu_);
    for (;;) {
        wcv_.wait(l, [this] { return wquit_ || want_pend_ >= 0 || !want_fail_.empty(); });
        if (want_pend_ < 0 && want_fail_.empty())
            return;
        int pend = want_pend_;
        std::string fail = std::move(want_fail_);
        want_pend_ = -1;
        want_fail_.clear();
        wbusy_ = true;
        l.unlock();
        apply(pend, fail);
        l.lock();
        wbusy_ = false;
        wcv_.notify_all();
    }
}

void GlClient::flush_files()
{
    std::unique_lock<std::mutex> l(wmu_);
    wcv_.wait(l, [this] { return want_pend_ < 0 && want_fail_.empty() && !wbusy_; });
}

bool GlClient::start(bool pend_written)
{
    if (state_ != GlState::Off)
        return false;
    if (exists(hung_path()))
        return refuse(hung_path() + " is set");
    if (!cfg_.nogpu.empty() && exists(cfg_.nogpu))
        return refuse(cfg_.nogpu + " is set");
    if (syscall(SYS_gettid) != getpid())
        return refuse("start off the main thread");
    flush_files();
    int fails = this->fails();
    if (!pend_written && exists(pend_path())) {
        if (first_line(pend_path()) + "\n" != pend_id_) {
            fails++;
            std::string s = count_line(fails);
            if (!write_atomic(fail_path(), s.data(), s.size()))
                return refuse(fail_path() + " not written: " + strerror(errno));
            fprintf(stderr, "funeos: gl %s left by an earlier boot, gpufail %d\n", pend_path().c_str(), fails);
        } else {
            log_info("funeos: gl %s left by a player of this boot, not counted\n", pend_path().c_str());
        }
        unlink(pend_path().c_str());
        fsync_dir(cfg_.data_dir);
    }
    fail_n_ = fails;
    if (fails >= 2)
        return refuse("gpufail " + std::to_string(fails) + ", echo 0 > " + fail_path() + " turns it on");
    if (galcore_open())
        return refuse("/dev/galcore is open in the player");
    int exe = ::open(cfg_.exe.c_str(), O_RDONLY | O_CLOEXEC);
    struct stat st;
    if (exe < 0 || fstat(exe, &st) != 0 || !S_ISREG(st.st_mode) ||
        (cfg_.root_owned && (st.st_uid != 0 || (st.st_mode & 022)))) {
        if (exe >= 0)
            ::close(exe);
        return refuse(cfg_.exe + " missing or not a root owned file closed to others");
    }
    std::string logp = cfg_.run_dir + "/funeos-gl.log";
    rename(logp.c_str(), (logp + ".1").c_str());
    int log = ::open(logp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0600);
    int sv[2] = {-1, -1};
    if (log < 0 || socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sv) != 0) {
        std::string e = strerror(errno);
        ::close(exe);
        if (log >= 0)
            ::close(log);
        return refuse("spawn setup: " + e);
    }
    if (pend_written) {
        pend_on_ = true;
    } else if (!write_pend()) {
        std::string e = strerror(errno);
        ::close(exe);
        ::close(log);
        ::close(sv[0]);
        ::close(sv[1]);
        return refuse(pend_path() + " not written: " + e);
    }
    SvcSpawn s;
    s.exe = exe;
    s.ctl = sv[1];
    s.log = log;
    s.uid = cfg_.uid;
    s.gid = cfg_.gid;
    s.drop = cfg_.drop;
    s.name = "funeos-gl";
    s.limits = {{RLIMIT_AS, cfg_.as_bytes}, {RLIMIT_NOFILE, kGlNofile}, {RLIMIT_CORE, 0}, {RLIMIT_FSIZE, kGlLogCap},
                {RLIMIT_NPROC, kGlNproc}};
    s.nice = 0;
    s.oom = 1000;
    s.env = {"FUNEOS_GL_PPID=" + std::to_string(getpid()), "FUNEOS_GL_LIBS=" + cfg_.libs};
    if (!cfg_.drop)
        s.env.push_back("FUNEOS_GL_ROOT=1");
    if (cfg_.debug)
        s.env.push_back("BGAL_DEBUG=1");
    s.env.insert(s.env.end(), cfg_.env.begin(), cfg_.env.end());
    int64_t t = now();
    pid_t pid = svc_spawn(s);
    int e = errno;
    ::close(exe);
    ::close(log);
    ::close(sv[1]);
    if (pid < 0) {
        ::close(sv[0]);
        unlink(pend_path().c_str());
        pend_on_ = false;
        return refuse(std::string("fork: ") + strerror(e));
    }
    sock_ = sv[0];
    pid_ = pid;
    reaped_ = false;
    hung_written_ = counted_ = decayed_ = false;
    first_done_ = -1;
    busy_at_ = t;
    inflight_ = 0;
    done_base_ = stats_.done;
    caps_ = 0;
    fault_ = GlFault::None;
    why_.clear();
    started_at_ = t;
    init_at_ = t + cfg_.init_ns;
    state_ = GlState::Starting;
    return true;
}

bool GlClient::retry_prep()
{
    if (state_ != GlState::Gone || fault_ != GlFault::Init || sock_ >= 0 || (pid_ > 0 && !reaped_))
        return false;
    files();
    pend_on_ = true;
    put(1, "");
    prepped_ = true;
    return true;
}

bool GlClient::retry_ready()
{
    if (!cfg_.writer)
        return true;
    std::lock_guard<std::mutex> l(wmu_);
    return want_pend_ < 0 && want_fail_.empty() && !wbusy_;
}

bool GlClient::retry()
{
    if (!prepped_)
        return false;
    prepped_ = false;
    state_ = GlState::Off;
    if (start(true))
        return true;
    pend_drop_ = true;
    files();
    return false;
}

bool GlClient::send(const void* m, size_t n, int fd)
{
    iovec io{const_cast<void*>(m), n};
    msghdr h{};
    h.msg_iov = &io;
    h.msg_iovlen = 1;
    alignas(cmsghdr) char ctl[CMSG_SPACE(sizeof(int))] = {};
    if (fd >= 0) {
        h.msg_control = ctl;
        h.msg_controllen = sizeof ctl;
        cmsghdr* c = CMSG_FIRSTHDR(&h);
        c->cmsg_level = SOL_SOCKET;
        c->cmsg_type = SCM_RIGHTS;
        c->cmsg_len = CMSG_LEN(sizeof(int));
        memcpy(CMSG_DATA(c), &fd, sizeof fd);
    }
    ssize_t r;
    do
        r = sendmsg(sock_, &h, MSG_DONTWAIT | MSG_NOSIGNAL);
    while (r < 0 && errno == EINTR);
    if (r == (ssize_t)n)
        return true;
    if (r < 0 && errno != EAGAIN && errno != EWOULDBLOCK)
        fail(GlFault::Exit, std::string("send: ") + strerror(errno));
    return false;
}

void GlClient::fail(GlFault f, const std::string& why)
{
    if (state_ == GlState::Gone)
        return;
    bool init = state_ == GlState::Starting;
    state_ = GlState::Gone;
    fault_ = f;
    why_ = why;
    fprintf(stderr, "funeos: gl %s%s: %s\n", fault_name(f), init ? " at start" : "", why.c_str());
    if (f == GlFault::Hung) {
        stats_.hung++;
        hung_written_ = true;
        std::string one = "1\n";
        write_atomic(hung_path(), one.data(), one.size());
    } else if (f == GlFault::Exit) {
        stats_.exits++;
    } else if (f == GlFault::Bad) {
        stats_.bad++;
    }
    if (f != GlFault::Init)
        count_fail();
    live_ = false;
    pend_drop_ = true;
    close_fences();
    frames_.clear();
    inflight_ = 0;
    imps_.clear();
    if (sock_ >= 0) {
        ::close(sock_);
        sock_ = -1;
    }
    if (pid_ > 0 && !reaped_)
        ::kill(pid_, SIGKILL);
    reap_win_ = f == GlFault::Init ? cfg_.init_reap_ns : cfg_.reap_ns;
    reap_until_ = now() + reap_win_;
}

void GlClient::close_fences()
{
    for (Pend& p : frames_)
        if (p.fence >= 0) {
            ::close(p.fence);
            p.fence = -1;
            stats_.fences--;
        }
}

void GlClient::on_msg(const unsigned char* m, ssize_t n, int fd)
{
    uint32_t type = 0;
    if (n >= (ssize_t)sizeof type)
        memcpy(&type, m, sizeof type);
    auto bad = [&](const char* what) {
        if (fd >= 0)
            ::close(fd);
        fail(GlFault::Bad, std::string(what) + " type " + std::to_string(type) + " size " + std::to_string(n));
    };
    if (state_ == GlState::Starting) {
        if (type != gp::kHello || n != (ssize_t)sizeof(gp::Hello) || fd >= 0)
            return bad("no HELLO first");
        gp::Hello h;
        memcpy(&h, m, sizeof h);
        h.why[sizeof h.why - 1] = 0;
        if (h.proto != gp::kProto)
            return fail(GlFault::Init, "proto " + std::to_string(h.proto) + ", want " + std::to_string(gp::kProto));
        if (h.err)
            return fail(GlFault::Init, "helper " + std::to_string(h.err) + ": " + h.why);
        if ((h.caps & gp::kCapNeed) != gp::kCapNeed)
            return fail(GlFault::Init, "caps " + std::to_string(h.caps));
        caps_ = h.caps;
        state_ = GlState::Up;
        live_ = true;
        log_info("funeos: gl up pid %d caps %u in %.1f ms\n", (int)pid_, caps_, (now() - started_at_) / 1e6);
        return;
    }
    if ((type == gp::kImported || type == gp::kForgotten) && n == (ssize_t)sizeof(gp::Ack) && fd < 0) {
        gp::Ack a;
        memcpy(&a, m, sizeof a);
        auto it = imps_.find(a.id);
        bool forget = type == gp::kForgotten;
        if (it == imps_.end() || it->second.acked != forget || it->second.forgetting != forget)
            return bad("ack for no pending id");
        if (forget) {
            imps_.erase(it);
            return;
        }
        if (!a.ok)
            return fail(GlFault::Init, "import " + std::to_string(a.id) + " refused");
        it->second.acked = true;
        return;
    }
    if (type == gp::kDone && n == (ssize_t)sizeof(gp::Done)) {
        gp::Done d;
        memcpy(&d, m, sizeof d);
        auto it = std::find_if(frames_.begin(), frames_.end(), [&](const Pend& p) { return !p.done; });
        if (it == frames_.end() || it->seq != d.seq)
            return bad("DONE out of order");
        bool want = caps_ & gp::kCapFence;
        if (want && (!(d.flags & gp::kDoneFence) || fd < 0))
            return bad("DONE without its fence");
        if (!want && fd >= 0) {
            ::close(fd);
            fd = -1;
            stats_.extra_fds++;
        }
        std::string kind;
        if (fd >= 0 && !fence_kind_ok(fd, kind))
            return bad(("fence fd " + kind + " is not an anon inode, DONE").c_str());
        if (fd >= 0 && !fence_named_) {
            fence_named_ = true;
            log_info("funeos: gl fence fd %s\n", kind.c_str());
        }
        if (d.err) {
            if (fd >= 0)
                ::close(fd);
            return fail(GlFault::Bad, "frame " + std::to_string(d.seq) + " error " + std::to_string(d.err));
        }
        it->done = true;
        if (!it->late && now() >= it->late_at) {
            it->late = true;
            stats_.late++;
        }
        it->fence = fd;
        if (fd >= 0)
            stats_.fences++;
        it->signaled = fd < 0;
        stats_.done++;
        return;
    }
    bad("unexpected");
}

void GlClient::read_all()
{
    alignas(8) unsigned char buf[gp::kMsgMax];
    while (sock_ >= 0) {
        iovec io{buf, sizeof buf};
        msghdr h{};
        h.msg_iov = &io;
        h.msg_iovlen = 1;
        alignas(cmsghdr) char ctl[CMSG_SPACE(sizeof(int) * 4)];
        h.msg_control = ctl;
        h.msg_controllen = sizeof ctl;
        ssize_t n = recvmsg(sock_, &h, MSG_DONTWAIT | MSG_CMSG_CLOEXEC);
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
            return;
        if (n <= 0) {
            fail(GlFault::Exit, n == 0 ? "socket closed" : std::string("recv: ") + strerror(errno));
            return;
        }
        int fd = -1;
        for (cmsghdr* c = CMSG_FIRSTHDR(&h); c; c = CMSG_NXTHDR(&h, c)) {
            if (c->cmsg_level != SOL_SOCKET || c->cmsg_type != SCM_RIGHTS)
                continue;
            size_t k = (c->cmsg_len - CMSG_LEN(0)) / sizeof(int);
            for (size_t i = 0; i < k; i++) {
                int f;
                memcpy(&f, CMSG_DATA(c) + i * sizeof(int), sizeof f);
                if (fd < 0) {
                    fd = f;
                } else {
                    ::close(f);
                    stats_.extra_fds++;
                }
            }
        }
        if (h.msg_flags & (MSG_CTRUNC | MSG_TRUNC)) {
            if (fd >= 0)
                ::close(fd);
            fail(GlFault::Bad, "truncated message");
            return;
        }
        on_msg(buf, n, fd);
    }
}

void GlClient::service()
{
    if (sock_ >= 0)
        read_all();
    int64_t t = now();
    for (Pend& p : frames_)
        if (p.done && !p.signaled) {
            pollfd q = {p.fence, POLLIN, 0};
            p.signaled = ::poll(&q, 1, 0) == 1 && (q.revents & POLLIN);
        }
    if (state_ == GlState::Starting && t >= init_at_)
        fail(GlFault::Init, "no HELLO in " + std::to_string(cfg_.init_ns / 1000000) + " ms");
    if (state_ == GlState::Up) {
        for (auto& [id, imp] : imps_)
            if ((!imp.acked || imp.forgetting) && t >= imp.deadline) {
                fail(GlFault::Hung, std::string(imp.forgetting ? "FORGET " : "IMPORT ") + std::to_string(id) +
                                        " not acked in " + std::to_string(cfg_.ack_ns / 1000000) + " ms");
                break;
            }
    }
    if (state_ == GlState::Up) {
        for (Pend& p : frames_) {
            if (p.done && p.signaled)
                continue;
            if (!p.late && t >= p.late_at) {
                p.late = true;
                stats_.late++;
            }
            if (t >= p.hung_at) {
                fail(GlFault::Hung, "frame " + std::to_string(p.seq) + " not done in " +
                                        std::to_string(cfg_.hung_ns / 1000000) + " ms");
                break;
            }
        }
    }
    if (state_ == GlState::Up && first_done_ < 0 && stats_.done > done_base_)
        first_done_ = t;
    if (sock_ < 0 && pid_ > 0 && !reaped_) {
        int st = 0;
        if (cfg_.reap(pid_, &st) == pid_) {
            reaped_ = true;
            log_info("funeos: gl helper %d reaped, exit %d signal %d\n", (int)pid_,
                     WIFEXITED(st) ? WEXITSTATUS(st) : -1, WIFSIGNALED(st) ? WTERMSIG(st) : 0);
        } else if (t >= reap_until_ && !hung_written_) {
            hung_written_ = true;
            ::kill(pid_, SIGKILL);
            pend_drop_ = true;
            stats_.hung++;
            std::string one = "1\n";
            write_atomic(hung_path(), one.data(), one.size());
            count_fail();
            fprintf(stderr, "funeos: gl helper %d not reaped in %lld ms, GPU off for the boot\n", (int)pid_,
                    (long long)(reap_win_ / 1000000));
        }
    }
}

int64_t GlClient::next_deadline() const
{
    int64_t d = INT64_MAX;
    if (state_ == GlState::Starting)
        d = std::min(d, init_at_);
    if (state_ == GlState::Up) {
        for (const auto& kv : imps_)
            if (!kv.second.acked || kv.second.forgetting)
                d = std::min(d, kv.second.deadline);
        for (const Pend& p : frames_)
            if (!(p.done && p.signaled))
                d = std::min(d, p.late ? p.hung_at : p.late_at);
    }
    if (sock_ < 0 && pid_ > 0 && !reaped_ && !hung_written_)
        d = std::min(d, reap_until_);
    return d;
}

void GlClient::poll_fds(std::vector<pollfd>& out) const
{
    if (sock_ >= 0)
        out.push_back({sock_, POLLIN, 0});
    for (const Pend& p : frames_)
        if (p.done && !p.signaled && p.fence >= 0)
            out.push_back({p.fence, POLLIN, 0});
}

void GlClient::pump(int max_ms)
{
    std::vector<pollfd> fds;
    poll_fds(fds);
    int64_t d = next_deadline(), t = now();
    int ms = max_ms;
    if (d != INT64_MAX)
        ms = (int)std::max<int64_t>(0, std::min<int64_t>(max_ms, (d - t + 999999) / 1000000));
    if (sock_ < 0 && (reaped_ || pid_ <= 0) && fds.empty())
        ms = 0;
    if (pid_ > 0 && !reaped_ && sock_ < 0)
        ms = std::min(ms, 2);
    int r;
    do
        r = ::poll(fds.data(), fds.size(), ms);
    while (r < 0 && errno == EINTR);
    service();
}

bool GlClient::wait_up()
{
    while (state_ == GlState::Starting)
        pump(1000);
    return state_ == GlState::Up;
}

bool GlClient::wait_acks()
{
    auto pending = [&] {
        for (const auto& kv : imps_)
            if (!kv.second.acked || kv.second.forgetting)
                return true;
        return false;
    };
    while (state_ == GlState::Up && pending())
        pump(1000);
    return state_ == GlState::Up;
}

bool GlClient::wait_frame(uint32_t seq)
{
    while (state_ == GlState::Up && find(seq) && !complete(seq))
        pump(1000);
    return state_ == GlState::Up && complete(seq);
}

bool GlClient::import(uint32_t id, int dmabuf, uint32_t w, uint32_t h, uint32_t pitch, uint32_t fourcc, gp::Role role)
{
    if (state_ != GlState::Up || id == 0 || dmabuf < 0 || imps_.count(id))
        return false;
    gp::Import m;
    m.id = id;
    m.w = w;
    m.h = h;
    m.pitch = pitch;
    m.fourcc = fourcc;
    m.role = role;
    if (!send(&m, sizeof m, dmabuf))
        return false;
    Imp& i = imps_[id];
    i.role = role;
    i.deadline = now() + cfg_.ack_ns;
    return true;
}

bool GlClient::imported(uint32_t id) const
{
    auto it = imps_.find(id);
    return it != imps_.end() && it->second.acked && !it->second.forgetting;
}

bool GlClient::forget(uint32_t id)
{
    auto it = imps_.find(id);
    if (state_ != GlState::Up || it == imps_.end() || !it->second.acked || it->second.forgetting)
        return false;
    gp::Forget m;
    m.id = id;
    if (!send(&m, sizeof m))
        return false;
    it->second.forgetting = true;
    it->second.deadline = now() + cfg_.ack_ns;
    return true;
}

bool GlClient::frame(uint32_t seq, const GlFrameCmd& cmd)
{
    if (state_ != GlState::Up || frames_.size() >= kGlInFlight || find(seq))
        return false;
    auto role_of = [&](uint32_t id) { return imported(id) ? imps_.at(id).role : gp::Role{}; };
    gp::Frame f;
    f.seq = seq;
    f.cmd = cmd;
    size_t n = gp::frame_bytes(cmd.count);
    if (cmd.count > kGlMaxDraws || !gp::frame_ok(f, n, role_of))
        return false;
    if (!send(&f, n))
        return false;
    int64_t t = now();
    Pend p;
    p.seq = seq;
    p.late_at = t + cfg_.late_ns;
    p.hung_at = t + cfg_.hung_ns;
    frames_.push_back(p);
    stats_.frames++;
    inflight_++;
    busy_at_ = t;
    return true;
}

const GlClient::Pend* GlClient::find(uint32_t seq) const
{
    for (const Pend& p : frames_)
        if (p.seq == seq)
            return &p;
    return nullptr;
}

bool GlClient::complete(uint32_t seq) const
{
    const Pend* p = find(seq);
    return p && p->done && p->signaled;
}

int GlClient::fence(uint32_t seq) const
{
    const Pend* p = find(seq);
    return p ? p->fence : -1;
}

void GlClient::release(uint32_t seq)
{
    for (auto it = frames_.begin(); it != frames_.end(); ++it)
        if (it->seq == seq && it->done) {
            if (it->fence >= 0) {
                ::close(it->fence);
                stats_.fences--;
            }
            frames_.erase(it);
            inflight_--;
            busy_at_ = now();
            return;
        }
}

void GlClient::stop()
{
    if (state_ == GlState::Starting)
        fail(GlFault::Init, "stopped before HELLO");
    if (state_ == GlState::Up) {
        while (state_ == GlState::Up &&
               std::any_of(frames_.begin(), frames_.end(), [](const Pend& p) { return !(p.done && p.signaled); }))
            pump(1000);
        std::vector<uint32_t> ids;
        for (const auto& kv : imps_)
            ids.push_back(kv.first);
        for (uint32_t id : ids)
            forget(id);
        wait_acks();
    }
    if (state_ == GlState::Up) {
        gp::Quit q;
        send(&q, sizeof q);
        close_fences();
        frames_.clear();
        ::close(sock_);
        sock_ = -1;
        state_ = GlState::Off;
        live_ = false;
        inflight_ = 0;
        reap_win_ = cfg_.reap_ns;
        reap_until_ = now() + reap_win_;
        while (!reaped_ && !hung_written_)
            pump(2);
        if (reaped_)
            pend_drop_ = true;
        return;
    }
    int64_t end = now() + cfg_.reap_ns;
    if (reap_until_ > end) {
        while (pid_ > 0 && !reaped_ && now() < end)
            pump(2);
        return;
    }
    while (pid_ > 0 && !reaped_ && !hung_written_)
        pump(2);
}

}
