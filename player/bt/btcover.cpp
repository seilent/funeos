#include "btcover.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <poll.h>
#include <pthread.h>
#include <strings.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "../core/log.h"
#include "../core/logevent.h"
#include "../lib/util.h"
#include "bipsrv.h"
#include "btart.h"
#include "l2cap.h"

namespace fd {

namespace {

const int kResponseMs = 3000;
const int kCloseMs = 1000;
const int kStopMs = 500;
const int kListenMs = 5000;
const int kMisses = 16;
const uint16_t kObexFloor = 255;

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

bool same(const std::string& a, const std::string& b) { return !a.empty() && !strcasecmp(a.c_str(), b.c_str()); }

bool listed(const std::vector<std::string>& v, const std::string& a)
{
    return std::any_of(v.begin(), v.end(), [&](const std::string& s) { return same(s, a); });
}

}

struct BtCover::State {
    std::mutex mu;
    bool quit = false, on = false;
    std::vector<std::string> bonds, avrcp;
    std::string sink;
    std::vector<BtCoverEntry> covers;
    std::deque<bool> out;
    int wake = -1, efd = -1, stop = -1;
    timer_t timer{};
    int lfd = -1, fd = -1, listen_err = 0, options_err = 0;
    int64_t listen_at = 0;
    std::string peer;
    bool seen = false;
    std::unique_ptr<BipServer> bip;
    std::vector<uint8_t> buf;

    ~State()
    {
        for (int f : {wake, efd, stop})
            if (f >= 0)
                ::close(f);
    }

    bool quitting()
    {
        std::lock_guard<std::mutex> l(mu);
        return quit;
    }

    void post(bool up)
    {
        {
            std::lock_guard<std::mutex> l(mu);
            if (quit)
                return;
            out.push_back(up);
        }
        kick(efd);
    }

    void close_fd(int& f)
    {
        int ms = quitting() ? kStopMs : kCloseMs;
        int64_t t0 = now_ms();
        if (!bt_bounded(timer, ms, [&f] { ::close(f); }))
            printf("funeos: bluetooth cover timer: %s\n", strerror(errno));
        else if (now_ms() - t0 >= ms)
            printf("funeos: bluetooth cover close bound %d ms\n", ms);
        f = -1;
    }

    void end(const std::string& why)
    {
        log_event("funeos: bluetooth cover session down, %s\n", why.c_str());
        bip.reset();
        close_fd(fd);
        peer.clear();
        seen = false;
        post(false);
    }

    BipImage find(const std::string& h)
    {
        std::lock_guard<std::mutex> l(mu);
        for (const BtCoverEntry& e : covers)
            if (e.handle == h)
                return BipImage{e.jpg, e.side};
        return BipImage();
    }

    void take()
    {
        std::string a;
        L2capInfo li;
        int c = bt_l2cap_accept(lfd, a, li);
        if (c < 0 && !a.empty()) {
            if (li.error != options_err)
                printf("funeos: bluetooth cover channel options: %s\n", strerror(li.error));
            options_err = li.error;
            return;
        }
        if (c < 0) {
            if (li.error == EAGAIN || li.error == EINTR || li.error == ECONNABORTED)
                return;
            printf("funeos: bluetooth cover accept failed: %s\n", strerror(li.error));
            close_fd(lfd);
            listen_at = now_ms() + kListenMs;
            return;
        }
        bool on_now = false;
        std::vector<std::string> bonds_now;
        std::string sink_now;
        {
            std::lock_guard<std::mutex> l(mu);
            on_now = on;
            bonds_now = bonds;
            sink_now = sink;
        }
        options_err = 0;
        bool to_sink = same(a, sink_now);
        const char* refused = !on_now                                  ? "headphones role off"
                              : !bt_acl_encrypted(a)                   ? "link not encrypted"
                              : !listed(bonds_now, a)                  ? "peer not bonded"
                              : li.omtu < kObexFloor                   ? "omtu under 255"
                              : fd >= 0 && (!to_sink || same(peer, a)) ? "a session runs"
                                                                       : nullptr;
        if (refused) {
            log_event("funeos: bluetooth cover refused, %s\n", refused);
            close_fd(c);
            return;
        }
        if (fd >= 0)
            end("the sink took the session");
        fd = c;
        peer = a;
        bip.reset(new BipServer(uint16_t(std::min<size_t>(li.imtu, kBipBuffer - 1)),
                                std::min<size_t>(kBtCoverChunk, li.omtu)));
        log_event("funeos: bluetooth cover session up, %s, imtu %u omtu %u\n", to_sink ? "sink" : "not the sink",
                  li.imtu, li.omtu);
        post(true);
    }

    bool send(const std::vector<uint8_t>& p)
    {
        int64_t until = now_ms() + kResponseMs;
        for (;;) {
            ssize_t w = ::send(fd, p.data(), p.size(), MSG_NOSIGNAL | MSG_DONTWAIT);
            if (w == ssize_t(p.size()))
                return true;
            if (w >= 0 || (errno != EAGAIN && errno != EINTR)) {
                printf("funeos: bluetooth cover send failed: %s\n", w >= 0 ? "short write" : strerror(errno));
                return false;
            }
            int64_t left = until - now_ms();
            if (left <= 0) {
                printf("funeos: bluetooth cover response over %d ms\n", kResponseMs);
                return false;
            }
            pollfd q[2] = {{fd, POLLOUT, 0}, {stop, POLLIN, 0}};
            if (poll(q, 2, int(left)) > 0 && q[1].revents)
                return false;
        }
    }

    void serve()
    {
        iovec io = {buf.data(), buf.size()};
        msghdr m = {};
        m.msg_iov = &io;
        m.msg_iovlen = 1;
        ssize_t n = recvmsg(fd, &m, MSG_DONTWAIT);
        if (n < 0 && (errno == EAGAIN || errno == EINTR))
            return;
        if (n <= 0 || (m.msg_flags & MSG_TRUNC)) {
            end(n == 0 ? "closed by the peer" : n < 0 ? strerror(errno) : "packet over the buffer");
            return;
        }
        std::vector<uint8_t> r = bip->answer(buf.data(), size_t(n), [this](const std::string& h) { return find(h); });
        if (!send(r))
            end("no response sent");
        else if (bip->closed())
            end("disconnect");
    }

    void run()
    {
        lower_priority(10, true);
        if (!bt_timer(timer)) {
            printf("funeos: bluetooth cover timer: %s\n", strerror(errno));
            return;
        }
        buf.resize(kBipBuffer);
        for (;;) {
            bool q = false, on_now = false;
            std::vector<std::string> bonds_now, avrcp_now;
            {
                std::lock_guard<std::mutex> l(mu);
                q = quit;
                on_now = on;
                bonds_now = bonds;
                avrcp_now = avrcp;
            }
            if (q)
                break;
            if (lfd >= 0 && !on_now) {
                close_fd(lfd);
                listen_err = 0;
            }
            if (on_now && lfd < 0 && now_ms() >= listen_at) {
                L2capInfo li;
                lfd = bt_l2cap_listen(kBtCoverPsm, li);
                if (lfd < 0) {
                    listen_at = now_ms() + kListenMs;
                    if (li.error != listen_err)
                        printf("funeos: bluetooth cover psm 0x%04x bind failed: %s\n", kBtCoverPsm,
                               strerror(li.error));
                }
                listen_err = lfd < 0 ? li.error : 0;
            }
            if (fd >= 0 && !on_now)
                end("headphones role off");
            if (fd >= 0 && !listed(bonds_now, peer))
                end("peer not bonded");
            if (fd >= 0 && listed(avrcp_now, peer))
                seen = true;
            else if (fd >= 0 && seen)
                end("avrcp down");
            int timeout = on_now && lfd < 0 ? int(std::max<int64_t>(0, listen_at - now_ms())) : -1;
            pollfd p[3] = {{wake, POLLIN, 0}, {lfd, POLLIN, 0}, {fd, POLLIN, 0}};
            poll(p, 3, timeout);
            if (p[0].revents)
                drain(wake);
            if (fd >= 0 && p[2].fd == fd && p[2].revents)
                serve();
            if (lfd >= 0 && p[1].fd == lfd && p[1].revents)
                take();
        }
        bip.reset();
        if (fd >= 0)
            close_fd(fd);
        if (lfd >= 0)
            close_fd(lfd);
        timer_delete(timer);
    }
};

BtCover::BtCover() : s_(std::make_shared<State>())
{
    timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    seq_ = uint32_t(((uint64_t)t.tv_sec + hash64(read_small("/proc/sys/kernel/random/boot_id"))) % 10000000);
}

bool BtCover::start()
{
    s_->wake = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    s_->efd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    s_->stop = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (s_->wake < 0 || s_->efd < 0 || s_->stop < 0)
        return false;
    std::shared_ptr<State> s = s_;
    th_ = std::thread([s] { s->run(); });
    pthread_setname_np(th_.native_handle(), "fd-btcover");
    return true;
}

void BtCover::stop()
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

int BtCover::event_fd() const { return s_ ? s_->efd : -1; }

void BtCover::set_model(const BtModel& m, ArtService& art)
{
    bool on = m.up && m.role == BtRole::Headphones;
    std::vector<std::string> bonds, avrcp;
    for (const BtDevice& d : m.devices) {
        if (!d.shut && (d.bonded || (!d.path.empty() && (d.path == m.pair_target || d.path == m.bonding))))
            bonds.push_back(d.address);
        if (d.connected && d.avrcp)
            avrcp.push_back(d.address);
    }
    if (!s_ || (on == on_ && bonds == bonds_ && avrcp == avrcp_))
        return;
    on_ = on;
    bonds_ = bonds;
    avrcp_ = avrcp;
    if (!on) {
        session_ = false;
        shown_.clear();
        kept_.clear();
        for (const Want& w : wants_)
            if (w.id)
                art.art_drop(w.id, GetOwner::Bt);
        wants_.clear();
        publish();
    }
    {
        std::lock_guard<std::mutex> l(s_->mu);
        s_->on = on;
        s_->bonds = std::move(bonds);
        s_->avrcp = std::move(avrcp);
    }
    kick(s_->wake);
}

void BtCover::set_sink(const std::string& address)
{
    if (!s_ || address == sink_)
        return;
    sink_ = address;
    std::lock_guard<std::mutex> l(s_->mu);
    s_->sink = address;
}

void BtCover::events()
{
    if (!s_)
        return;
    std::deque<bool> out;
    {
        std::lock_guard<std::mutex> l(s_->mu);
        out.swap(s_->out);
        drain(s_->efd);
    }
    for (bool up : out) {
        if (up && !session_)
            for (Want& w : wants_)
                w.missed = false;
        session_ = up;
        due_ = true;
    }
    if (!session_)
        shown_.clear();
}

std::string BtCover::handle(uint64_t key) const
{
    for (const BtCoverEntry& e : kept_)
        if (key && e.key == key)
            return e.handle;
    return "";
}

bool BtCover::due(uint32_t track, uint32_t next, int64_t now)
{
    if (!session_ || (!due_ && track == track_ && next == next_track_ && (retry_at_ < 0 || now < retry_at_)))
        return false;
    if (track != track_)
        for (Want& w : wants_) {
            w.tries = 0;
            w.retry_at = 0;
            w.missed = false;
        }
    due_ = false;
    track_ = track;
    next_track_ = next;
    return true;
}

void BtCover::ask(const BtCoverRow& cur, const BtCoverRow* next, ArtService& art, int64_t now)
{
    cur_ = cur.key;
    next_ = next ? next->key : 0;
    for (auto it = wants_.begin(); it != wants_.end();) {
        if (it->none || it->key == cur_ || it->key == next_) {
            ++it;
            continue;
        }
        if (it->id)
            art.art_drop(it->id, GetOwner::Bt);
        it = wants_.erase(it);
    }
    for (const BtCoverRow* r : {&cur, next}) {
        if (!r || !r->key || !r->ready || (r->job.file.empty() && !r->job.snap) || !handle(r->key).empty())
            continue;
        auto it = std::find_if(wants_.begin(), wants_.end(), [&](const Want& w) { return w.key == r->key; });
        if (it == wants_.end()) {
            Want w;
            w.key = r->key;
            it = wants_.insert(wants_.end(), w);
        }
        if (it->id || it->none || it->missed || it->tries >= kBtCoverTries || now < it->retry_at)
            continue;
        if (!++ids_)
            ids_ = 1;
        GetJob j = r->job;
        j.owner = GetOwner::Bt;
        j.id = it->id = ids_;
        j.px = kBtCoverPx;
        it->tries++;
        art.art_get(std::move(j));
    }
    shown_ = handle(cur.key);
    retry_at_ = -1;
    for (const Want& w : wants_)
        if (!w.id && !w.none && !w.missed && w.tries < kBtCoverTries && w.retry_at > now &&
            (retry_at_ < 0 || w.retry_at < retry_at_))
            retry_at_ = w.retry_at;
}

void BtCover::got(GetDone& d, int64_t now)
{
    due_ = true;
    auto it = std::find_if(wants_.begin(), wants_.end(), [&](const Want& w) { return w.id && w.id == d.id; });
    if (it == wants_.end())
        return;
    it->id = 0;
    if (d.code == GetCode::Busy) {
        it->retry_at = now + (d.soon ? kBtCoverSoonMs : kBtCoverRetryMs);
        it->tries -= d.soon;
        if (d.soon)
            return;
        log_event("funeos: bluetooth cover %016llx busy, try %d\n", (unsigned long long)it->key, it->tries);
        return;
    }
    int w = 0, h = 0;
    const std::vector<uint8_t>& b = d.jpg.bytes;
    const char* why = d.code != GetCode::Ok                     ? "no picture"
                      : b.size() > kBtCoverMax                  ? "over 64 KiB"
                      : !bt_jpeg_size(b.data(), b.size(), w, h) ? "no jpeg size"
                      : w != kBtCoverPx || h != kBtCoverPx      ? "not 200 px square"
                                                                : nullptr;
    if (why) {
        it->none = d.code == GetCode::Ok;
        it->missed = !it->none;
        log_event("funeos: bluetooth cover %016llx not served, %s\n", (unsigned long long)it->key, why);
        if (std::count_if(wants_.begin(), wants_.end(), [](const Want& x) { return x.none; }) > kMisses) {
            auto old = std::find_if(wants_.begin(), wants_.end(),
                                    [&](const Want& x) { return x.none && x.key != cur_ && x.key != next_; });
            if (old != wants_.end())
                wants_.erase(old);
        }
        return;
    }
    uint64_t key = it->key;
    wants_.erase(it);
    if ((key != cur_ && key != next_) || !handle(key).empty())
        return;
    while (kept_.size() >= kBtCoverKept) {
        auto old = std::find_if(kept_.begin(), kept_.end(),
                                [&](const BtCoverEntry& e) { return e.key != cur_ && e.key != next_; });
        kept_.erase(old != kept_.end() ? old : kept_.begin());
    }
    seq_ = (seq_ + 1) % 10000000;
    char name[12];
    snprintf(name, sizeof name, "%07u", seq_);
    BtCoverEntry e;
    e.key = key;
    e.handle = name;
    e.jpg = std::make_shared<const std::vector<uint8_t>>(std::move(d.jpg.bytes));
    e.side = w;
    log_event("funeos: bluetooth cover %s for %016llx, %d px, %zu bytes\n", name, (unsigned long long)e.key, w,
              e.jpg->size());
    kept_.push_back(std::move(e));
    publish();
}

void BtCover::publish()
{
    if (!s_)
        return;
    std::vector<BtCoverEntry> v(kept_.begin(), kept_.end());
    std::lock_guard<std::mutex> l(s_->mu);
    s_->covers.swap(v);
}

}
