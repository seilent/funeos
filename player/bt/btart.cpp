#include "btart.h"

#include <cerrno>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <deque>
#include <functional>
#include <mutex>
#include <poll.h>
#include <pthread.h>
#include <set>
#include <signal.h>
#include <sys/syscall.h>
#include <sys/eventfd.h>
#include <system_error>
#include <time.h>
#include <unistd.h>

#include "../core/log.h"
#include "../core/logevent.h"
#include "../lib/arena.h"
#include "../lib/art.h"
#include "../lib/util.h"
#include "sdp.h"

#ifndef sigev_notify_thread_id
#define sigev_notify_thread_id _sigev_un._tid
#endif

namespace fd {

namespace {

const size_t kCacheSize = 4;
const int kConnectMs = 5000;
const int kSdpMs = 5000;

int64_t now_ms()
{
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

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

class RealPort : public BtArtPort {
public:
    bool acl(const std::string& address) override { return bt_acl_up(address); }
    int connect(const std::string& address, uint16_t psm, L2capInfo& info, int stop) override
    {
        return bt_l2cap_connect(address, psm, true, kConnectMs, info, stop);
    }
    uint16_t obex_psm(const std::string& address, std::string& why, int stop) override
    {
        return bt_sdp_obex_psm(address, kSdpMs, why, stop);
    }
    void close(int fd) override { ::close(fd); }
};

int thumb_index(int px)
{
    for (int i = 0; i < kThumbCount; i++)
        if (kThumbSizes[i] == px)
            return i;
    return -1;
}

void woken(int) {}

int arm_signal()
{
    static int sig = [] {
        int s = SIGRTMIN + 4;
        struct sigaction sa = {};
        sa.sa_handler = woken;
        sigemptyset(&sa.sa_mask);
        sigaction(s, &sa, nullptr);
        return s;
    }();
    return sig;
}

}

bool bt_timer(timer_t& t)
{
    int sig = arm_signal();
    sigset_t m;
    sigemptyset(&m);
    sigaddset(&m, sig);
    pthread_sigmask(SIG_UNBLOCK, &m, nullptr);
    sigevent ev = {};
    ev.sigev_notify = SIGEV_THREAD_ID;
    ev.sigev_signo = sig;
    ev.sigev_notify_thread_id = (pid_t)syscall(SYS_gettid);
    return timer_create(CLOCK_MONOTONIC, &ev, &t) == 0;
}

bool bt_bounded(timer_t t, int ms, const std::function<void()>& f)
{
    itimerspec its = {};
    its.it_value.tv_sec = ms / 1000;
    its.it_value.tv_nsec = (ms % 1000) * 1000000L;
    its.it_interval.tv_nsec = 200 * 1000000L;
    if (timer_settime(t, 0, &its, nullptr) != 0) {
        int e = errno;
        f();
        errno = e;
        return false;
    }
    f();
    int e = errno;
    itimerspec off = {};
    bool ok = timer_settime(t, 0, &off, nullptr) == 0;
    errno = ok ? e : errno;
    return ok;
}

bool bt_jpeg_size(const uint8_t* d, size_t n, int& w, int& h)
{
    if (n < 4 || d[0] != 0xFF || d[1] != 0xD8)
        return false;
    size_t i = 2;
    for (;;) {
        while (i < n && d[i] != 0xFF)
            i++;
        while (i < n && d[i] == 0xFF)
            i++;
        if (i >= n)
            return false;
        uint8_t m = d[i++];
        if (m == 0x01 || (m >= 0xD0 && m <= 0xD8))
            continue;
        if (m == 0xD9 || m == 0xDA || i + 2 > n)
            return false;
        size_t len = (size_t)d[i] << 8 | d[i + 1];
        if (len < 2 || i + len > n)
            return false;
        if (m == 0xC0 || m == 0xC1 || m == 0xC2) {
            if (len < 7)
                return false;
            h = d[i + 3] << 8 | d[i + 4];
            w = d[i + 5] << 8 | d[i + 6];
            return w > 0 && h > 0;
        }
        i += len;
    }
}

struct BtArt::State {
    BtArtOptions o;
    std::mutex mu;
    BtArtTarget target;
    std::deque<BtArtEvent> out;
    bool quit = false, cleared = false;
    int wake = -1, efd = -1, stop = -1;
    timer_t timer{};

    struct Cached {
        std::string handle;
        Image np, np_row, saver;
        std::vector<uint8_t> jpg;
        uint32_t crc = 0;
        int w = 0, h = 0;
    };

    int fd = -1;
    std::string fd_addr;
    std::unique_ptr<BipSession> bip;
    BtArtTarget cur;
    uint32_t serial = 0;
    std::deque<Cached> cache;
    std::set<std::string> none;
    std::string posted;
    int tries = 0;
    int64_t retry_at = 0, opened_at = 0, rearm_at = -1;
    std::string retry_key, seen_track, live_addr;
    uint16_t live = 0;
    bool queried = false, rearmed = false;
    Arena arena;

    ~State()
    {
        if (wake >= 0)
            ::close(wake);
        if (efd >= 0)
            ::close(efd);
        if (stop >= 0)
            ::close(stop);
    }

    bool quitting()
    {
        std::lock_guard<std::mutex> l(mu);
        return quit;
    }

    BtArtTarget snapshot(bool& q, bool* was_cleared = nullptr)
    {
        std::lock_guard<std::mutex> l(mu);
        q = quit;
        if (was_cleared) {
            *was_cleared = cleared;
            cleared = false;
        }
        return target;
    }

    void post(BtArtEvent e)
    {
        {
            std::lock_guard<std::mutex> l(mu);
            if (quit)
                return;
            out.push_back(std::move(e));
        }
        kick(efd);
    }

    void post_simple(BtArtEvent::Type t)
    {
        BtArtEvent e;
        e.type = t;
        e.serial = serial;
        e.address = cur.address;
        post(std::move(e));
    }

    void close_port(int ms)
    {
        int64_t t0 = now_ms();
        if (!bt_bounded(timer, ms, [this] { o.port->close(fd); }))
            printf("funeos: btart timer: %s\n", strerror(errno));
        else if (now_ms() - t0 >= ms)
            printf("funeos: btart close bound %d ms, %s\n", ms, bt_masked(fd_addr).c_str());
        fd = -1;
    }

    void close_fd()
    {
        if (fd < 0)
            return;
        int64_t t0 = now_ms();
        close_port(quitting() ? o.stop_ms : o.close_ms);
        log_event("funeos: btart close serial %u in %lld ms\n", serial, (long long)(now_ms() - t0));
    }

    void end_session(bool orderly, const char* why)
    {
        if (orderly && !quitting() && bip && bip->alive()) {
            if (bip->busy() && !bip->outstanding())
                bip->abort();
            bip->disconnect();
        }
        log_event("funeos: btart end serial %u %s\n", serial, why);
        bip.reset();
        close_fd();
        cache.clear();
        none.clear();
        posted.clear();
        arena.reset();
        if (!quitting())
            post_simple(BtArtEvent::Closed);
        cur = BtArtTarget();
    }

    int64_t session_ms() const { return o.clock ? o.clock() : now_ms(); }

    void failed(const char* why)
    {
        if (session_ms() - opened_at >= o.steady_ms)
            tries = 0;
        std::string address = cur.address;
        end_session(false, why);
        schedule(address);
    }

    void report(const char* fmt, ...) __attribute__((format(printf, 2, 3)))
    {
        if (quitting() || (rearmed && !log_info_on()))
            return;
        va_list a;
        va_start(a, fmt);
        vprintf(fmt, a);
        va_end(a);
    }

    void schedule(const std::string& address)
    {
        if (tries < 3) {
            retry_at = now_ms() + o.retry_ms[tries];
            log_event("funeos: btart retry %d in %d ms\n", tries + 1, o.retry_ms[tries]);
        } else {
            retry_at = -1;
            report("funeos: btart gave up\n");
            BtArtEvent e;
            e.type = BtArtEvent::GaveUp;
            e.serial = serial;
            e.address = address;
            post(std::move(e));
        }
        tries++;
    }

    void forget()
    {
        live = 0;
        queried = false;
        live_addr.clear();
    }

    bool still(const BtArtTarget& t)
    {
        bool q = false;
        BtArtTarget n = snapshot(q);
        return !q && !n.empty() && n.address == t.address && n.psm == t.psm && o.port->acl(t.address);
    }

    uint16_t query(const BtArtTarget& t, uint16_t failed = 0)
    {
        std::string why;
        uint16_t got = o.port->obex_psm(t.address, why, stop);
        if (!got)
            log_event("funeos: btart sdp failed: %s, ObexPort 0x%04x\n", why.c_str(), t.psm);
        if (got || live == failed)
            live = got;
        queried = true;
        live_addr = t.address;
        if (live && live != t.psm)
            log_event("funeos: btart live psm 0x%04x (ObexPort 0x%04x)\n", live, t.psm);
        return live ? live : t.psm;
    }

    enum Try { Up, Refused, Down };

    Try attempt(const BtArtTarget& t, uint16_t psm)
    {
        int64_t t0 = now_ms();
        L2capInfo li;
        int f = o.port->connect(t.address, psm, li, stop);
        if (f < 0) {
            if (li.error == ECONNREFUSED) {
                report("funeos: btart connect refused psm 0x%04x\n", psm);
                return Refused;
            }
            report("funeos: btart connect psm 0x%04x failed: %s\n", psm, strerror(li.error));
            return Down;
        }
        fd = f;
        fd_addr = t.address;
        if (!arena.cap() && !arena.init(kBtArtArena)) {
            close_fd();
            return Down;
        }
        bip.reset(new BipSession(fd, li.imtu, o.times, stop));
        if (!bip->connect()) {
            report("funeos: btart obex connect psm 0x%04x failed code 0x%02x: %s\n", psm, bip->code(),
                   bip->error().c_str());
            bip.reset();
            close_fd();
            return Refused;
        }
        serial++;
        opened_at = session_ms();
        rearmed = false;
        cur = t;
        cur.handle.clear();
        log_event("funeos: btart open serial %u psm 0x%04x imtu %u omtu %u max %u in %lld ms\n", serial, psm, li.imtu,
                li.omtu, bip->peer_max(), (long long)(now_ms() - t0));
        post_simple(BtArtEvent::Opened);
        return Up;
    }

    void open(const BtArtTarget& t)
    {
        uint16_t psm = live ? live : t.psm;
        if (!queried || live_addr != t.address) {
            if (!still(t))
                return;
            psm = query(t);
        }
        if (!still(t))
            return;
        Try r = attempt(t, psm);
        if (r == Refused) {
            if (!still(t))
                return;
            uint16_t again = query(t, psm);
            if (again != psm) {
                if (!still(t))
                    return;
                r = attempt(t, again);
            }
        }
        if (r != Up)
            schedule(t.address);
    }

    const Cached* cached(const std::string& h) const
    {
        for (auto& c : cache)
            if (c.handle == h)
                return &c;
        return nullptr;
    }

    void post_art(const std::string& h, const Cached* c)
    {
        BtArtEvent e;
        e.type = BtArtEvent::Art;
        e.serial = serial;
        e.address = cur.address;
        e.handle = h;
        e.ok = c != nullptr;
        if (c) {
            e.np = c->np;
            e.np_row = c->np_row;
            e.saver = c->saver;
            e.jpg = c->jpg;
            e.crc = c->crc;
            e.w = c->w;
            e.h = c->h;
        }
        posted = h;
        post(std::move(e));
    }

    void decoded(const std::string& h)
    {
        Thumbs th;
        std::string why;
        int a = thumb_index(std_px(kNpArt)), b = thumb_index(std_px(tok::saverArt));
        if (a >= 0 && b >= 0)
            th.want = 1u << a | 1u << b | (kNpThumbs ? 1u << kThumbBase : 0);
        ArtStatus st = decode_art_mem(bip->body().data(), bip->body().size(), arena, th, &why);
        if (st != ArtStatus::Ok || a < 0 || b < 0) {
            printf("funeos: btart decode %s: %s\n", h.c_str(), why.c_str());
            none.insert(h);
            post_art(h, nullptr);
            return;
        }
        Cached c;
        c.handle = h;
        thumb_image(th.mem[a].data(), th.px[a], c.np);
        if constexpr (kNpThumbs)
            thumb_image(th.mem[kThumbBase].data(), th.px[kThumbBase], c.np_row);
        thumb_image(th.mem[b].data(), th.px[b], c.saver);
        const std::vector<uint8_t>& body = bip->body();
        if (bt_jpeg_size(body.data(), body.size(), c.w, c.h)) {
            c.jpg = body;
            c.crc = crc32(c.jpg.data(), c.jpg.size());
        } else {
            c.w = c.h = 0;
        }
        if (cache.size() >= kCacheSize)
            cache.pop_front();
        cache.push_back(std::move(c));
        post_art(h, &cache.back());
    }

    bool fetch(const std::string& h)
    {
        int64_t t0 = now_ms();
        if (!arena.cap() && !arena.init(kBtArtArena)) {
            printf("funeos: btart get %s not sent: arena not mapped\n", h.c_str());
            post_art(h, nullptr);
            return true;
        }
        if (!bip->start(h)) {
            if (!quitting())
                printf("funeos: btart get %s not sent: %s\n", h.c_str(), bip->error().c_str());
            failed("send");
            return true;
        }
        bool stale = false;
        for (;;) {
            BipSession::Step st = bip->step(stale ? -1 : wake);
            if (st == BipSession::Woken) {
                drain(wake);
                bool q = false;
                BtArtTarget t = snapshot(q);
                if (q)
                    return false;
                stale = t.empty() || t.address != cur.address || t.psm != cur.psm || t.handle != h;
                continue;
            }
            if (st == BipSession::Fail) {
                if (!quitting())
                    printf("funeos: btart get %s failed after %lld ms: %s\n", h.c_str(), (long long)(now_ms() - t0),
                           bip->error().c_str());
                failed("channel error");
                return true;
            }
            if (st == BipSession::More) {
                if (stale) {
                    bool ok = bip->abort();
                    log_event("funeos: btart get %s aborted after %lld ms\n", h.c_str(), (long long)(now_ms() - t0));
                    if (!ok)
                        failed("abort");
                    return true;
                }
                if (!bip->next()) {
                    failed("send");
                    return true;
                }
                continue;
            }
            break;
        }
        log_event("funeos: btart get %s code 0x%02x %zu bytes in %lld ms%s\n", h.c_str(), bip->code(),
                bip->body().size(), (long long)(now_ms() - t0), bip->oversize() ? " oversize" : "");
        if (bip->code() == kObexOk && !bip->oversize() && !bip->body().empty()) {
            decoded(h);
        } else {
            none.insert(h);
            post_art(h, nullptr);
        }
        return true;
    }

    bool idle_broken()
    {
        pollfd q = {fd, POLLIN, 0};
        return poll(&q, 1, 0) > 0;
    }

    void run()
    {
        lower_priority(10, true);
        if (!bt_timer(timer)) {
            printf("funeos: btart timer: %s\n", strerror(errno));
            return;
        }
        int64_t acl_at = 0;
        for (;;) {
            bool q = false, was_cleared = false;
            BtArtTarget t = snapshot(q, &was_cleared);
            if (q)
                break;
            std::string key = t.empty() ? "" : t.address + "|" + std::to_string(t.psm);
            if (key != retry_key || was_cleared) {
                retry_key = key;
                tries = 0;
                retry_at = 0;
                rearmed = false;
                forget();
            }
            if (!t.track.empty() && t.track != seen_track) {
                seen_track = t.track;
                int64_t now = now_ms();
                if (retry_at < 0 && !t.empty() && (rearm_at < 0 || now - rearm_at >= o.rearm_ms)) {
                    rearm_at = now;
                    retry_at = 0;
                    rearmed = true;
                    forget();
                    log_event("funeos: btart new track after the give up, one more try\n");
                }
            }
            if (bip && (t.empty() || t.address != cur.address || t.psm != cur.psm))
                end_session(true, t.empty() ? "target empty" : "target moved");
            if (bip && idle_broken())
                failed("channel closed");
            int64_t now = now_ms();
            if (!bip && !t.empty() && retry_at >= 0 && now >= retry_at && now >= acl_at) {
                if (o.port->acl(t.address)) {
                    open(t);
                } else {
                    acl_at = now + o.acl_ms;
                    forget();
                }
            }
            if (bip && bip_handle_ok(t.handle) && t.handle != posted) {
                if (const Cached* c = cached(t.handle))
                    post_art(t.handle, c);
                else if (none.count(t.handle))
                    posted = t.handle;
                else if (!fetch(t.handle))
                    break;
                continue;
            }
            int timeout = -1;
            now = now_ms();
            if (!bip && !t.empty() && retry_at >= 0)
                timeout = (int)std::max<int64_t>(0, std::max(retry_at, acl_at) - now);
            pollfd p[2] = {{wake, POLLIN, 0}, {bip ? fd : -1, POLLIN, 0}};
            poll(p, 2, timeout);
            if (p[0].revents)
                drain(wake);
        }
        bip.reset();
        if (fd >= 0)
            close_port(o.stop_ms);
        timer_delete(timer);
    }
};

BtArt::BtArt(const BtArtOptions& o) : s_(std::make_shared<State>())
{
    s_->o = o;
    if (!s_->o.port)
        s_->o.port = std::make_shared<RealPort>();
}

bool BtArt::start()
{
    s_->wake = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (s_->wake >= 0)
        s_->efd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (s_->efd >= 0)
        s_->stop = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (s_->wake < 0 || s_->efd < 0 || s_->stop < 0) {
        fprintf(stderr, "funeos: bluetooth art unavailable, eventfd: %s\n", strerror(errno));
        return false;
    }
    arm_signal();
    std::shared_ptr<State> s = s_;
    try {
        th_ = std::thread([s] { s->run(); });
    } catch (const std::system_error& e) {
        fprintf(stderr, "funeos: bluetooth art unavailable, thread: %s\n", e.what());
        return false;
    }
    pthread_setname_np(th_.native_handle(), "fd-btart");
    return true;
}

void BtArt::stop()
{
    if (!s_)
        return;
    if (th_.joinable()) {
        {
            std::lock_guard<std::mutex> l(s_->mu);
            s_->quit = true;
        }
        kick(s_->stop);
        kick(s_->wake);
        th_.join();
    }
    s_.reset();
}

int BtArt::event_fd() const { return s_ ? s_->efd : -1; }

void BtArt::want(const BtArtTarget& t)
{
    if (!s_)
        return;
    {
        std::lock_guard<std::mutex> l(s_->mu);
        if (s_->target == t)
            return;
        s_->target = t;
        if (t.empty())
            s_->cleared = true;
    }
    kick(s_->wake);
}

bool BtArt::take(BtArtEvent& e)
{
    if (!s_)
        return false;
    std::lock_guard<std::mutex> l(s_->mu);
    if (s_->out.empty()) {
        drain(s_->efd);
        return false;
    }
    e = std::move(s_->out.front());
    s_->out.pop_front();
    return true;
}

}
