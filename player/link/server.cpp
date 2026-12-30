#include "server.h"

#include <algorithm>
#include <cerrno>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <sys/epoll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>
#include <utility>

#include "../board/board.h"
#include "../core/clock.h"
#include "../core/log.h"
#include "../core/logevent.h"
#include "../core/rand.h"
#include "../lib/art.h"
#include "../lib/index.h"
#include "../lib/persist.h"
#include "../lib/section.h"
#include "../lib/util.h"
#if FD_NET
#include "../svc/sinks.h"
#endif
#include "../ui/app.h"
#include "library.h"
#include "webop.h"

namespace fd {

namespace {

constexpr uint8_t kLinkSyncPaused = 0x80;

class PeerPort : public PhonePort {
public:
    explicit PeerPort(LinkSession& s) : s_(s) {}
    uint16_t read(uint64_t file, uint64_t rev, uint64_t off, uint32_t len, int64_t now) override
    {
        return s_.read(file, rev, off, len, now);
    }
    void cancel(const std::vector<uint16_t>& seqs, int64_t now) override { s_.cancel(seqs, now); }
    size_t reads_open() const override { return s_.reads_open(); }
    bool held() const override { return !s_.reading(); }
    void pause(bool on, int64_t now) override { s_.pause_reads(on, now); }
    void close(const std::string& why) override { s_.close(why); }

private:
    LinkSession& s_;
};

std::string pivot_sig(const std::vector<LinkPivot>& pivots)
{
    std::string sig;
    for (const LinkPivot& pv : pivots) {
        sig += pv.name + '\n';
        for (const LinkWriter& w : pv.rows)
            sig.append((const char*)w.data().data(), w.size()).push_back('\n');
    }
    return sig;
}

bool acts(const LinkCommand& c)
{
    namespace m = proto::msg;
    switch (c.type) {
    case m::TRANSPORT:
    case m::VOLUME:
    case m::SET:
    case m::DRAFT:
    case m::EQ_SET:
    case m::EQ_PRESET:
    case m::PLAY:
    case m::ACTION:
    case m::LIB_DELETE:
    case m::QP_PIN:
    case m::PL_EDIT:
        return true;
    case m::QUEUE_OP:
        return c.body.u("cmd", 255) != proto::val::QUEUE_CMD::page;
    default:
        return false;
    }
}

}

LinkServer::LinkServer(App& app, const LinkHello& hello, LinkClock clock)
    : app_(app), hello_(hello), clock_(std::move(clock))
{
    bind_ready();
}

bool LinkServer::bind_ready()
{
    while (bind_bytes_.size() < (size_t)proto::bindTokenBytes) {
        uint64_t v;
        if (!rand64(v))
            return false;
        bind_bytes_.append((const char*)&v, sizeof v);
    }
    return true;
}

LinkServer::~LinkServer()
{
    std::vector<std::unique_ptr<Peer>> peers;
    peers.swap(peers_);
    for (auto& p : peers) {
        if (ep_ >= 0 && !p->s->closed())
            epoll_ctl(ep_, EPOLL_CTL_DEL, p->fd, nullptr);
        p->s->on_close(nullptr);
    }
}

void LinkServer::unwatch(int fd)
{
    if (ep_ >= 0 && fd >= 0)
        epoll_ctl(ep_, EPOLL_CTL_DEL, fd, nullptr);
    gone_.push_back(fd);
    for (auto& p : peers_)
        if (p && p->fd == fd)
            p->events = -1;
}

void LinkServer::watch(Peer& p, bool out)
{
    if (ep_ < 0 || !p.s || p.s->closed())
        return;
    int want = (p.s->reading() ? (int)EPOLLIN : 0) | (out && p.s->want_write() ? (int)EPOLLOUT : 0);
    if (p.events == want)
        return;
    epoll_event e{};
    e.events = (uint32_t)want;
    e.data.fd = p.fd;
    epoll_ctl(ep_, p.events >= 0 ? EPOLL_CTL_MOD : EPOLL_CTL_ADD, p.fd, &e);
    p.events = want;
}

void LinkServer::open(int fd, const std::string& device, bool refused, int64_t now)
{
    open_peer(fd, device, std::string(), refused, now);
}

void LinkServer::open_web(int fd, const std::string& ip, int64_t now)
{
    open_peer(fd, "web:" + std::to_string(++web_n_), ip, false, now);
}

void LinkServer::open_peer(int fd, const std::string& device, const std::string& ip, bool refused, int64_t now)
{
    App::System sys(app_);
    auto p = std::make_unique<Peer>();
    p->device = device;
    p->cls = device == kLinkDevDevice           ? LinkClass::dev
             : device.compare(0, 4, "web:") == 0 ? LinkClass::web
                                                 : LinkClass::bt;
    p->refused = refused;
    p->gen = ++gen_;
    p->fd = fd;
    hello_.lib_rev = lib_rev(p->cls == LinkClass::web);
    hello_.snap_rev = snap_rev_;
    refresh(now, false, false, p->cls == LinkClass::web);
    hello_.settings_rev = rows_[p->cls == LinkClass::web].settings_rev;
    if (feature(proto::feature::eq)) {
        hello_.band_types = app_.link_band_types();
        if (feature(proto::feature::eqSlots))
            hello_.eq_slots = app_.link_eq_slots();
    }
    uint64_t bit = 1ull << proto::feature::phoneFiles;
    auto flag = [](const std::string& f) { return !f.empty() && access(f.c_str(), F_OK) == 0; };
    p->pull = board::kPhoneRingKb > 0 && flag(pull_flag_);
    p->phone = p->pull || (board::kPhoneRingKb > 0 && (board::kPhoneAdvert || flag(phone_flag_)));
    hello_.features = p->phone ? hello_.features | bit : hello_.features & ~bit;
    hello_.phone_mime = phone_mime();
    hello_.phone_max_rate = kPhoneMaxRate;
    hello_.phone_max_bits = kPhoneMaxBits;
    LinkHello h = hello_;
    if (p->cls != LinkClass::web) {
        h.idle_ms = kLinkIdleMs;
        h.features2 = (uint64_t)app_.link_sync_ok() << proto::val::FEATURE2::syncRun;
    } else {
        h.image_left.clear();
    }
    uint64_t web = 1ull << proto::feature::web | 1ull << proto::feature::cardFiles;
    h.features = p->cls == LinkClass::web ? h.features & link_web_features() : h.features & ~web;
    p->s = std::make_unique<LinkSession>(fd, h, this, now);
    p->s->on_close([this](int f) { unwatch(f); });
    if (p->cls != LinkClass::web)
        p->s->on_answer([this, gen = p->gen](const LinkCommand& c, bool error, const std::vector<uint8_t>& body) {
            cmd_done(gen, c, error, body);
        });
    p->s->hold_tx(late_);
    if (p->cls == LinkClass::web) {
        p->s->web();
        p->web = std::make_unique<WebPeer>();
        p->web->ip = ip;
        p->web->used = now;
#if FD_WEB
        web_open(*p);
#endif
    }
    log_event("funeos: companion session %u from %s%s\n", p->gen, bt_masked(device).c_str(), refused ? ", refused" : "");
    if (refused)
        p->s->bye(proto::val::BYE_REASON::refused, now);
    peers_.push_back(std::move(p));
    poll(now);
}

void LinkServer::replace(const std::string& device, int64_t now)
{
    for (auto& p : peers_)
        if (p->cls == LinkClass::bt && p->device != device && !p->refused && !p->s->closed()) {
            if (p->gen == phone_gen_)
                phone_quiet_ = true;
            p->s->bye(proto::val::BYE_REASON::replaced, now);
        }
}

void LinkServer::end(const std::string& device, const std::string& why)
{
    for (auto& p : peers_)
        if ((device.empty() || p->device == device) && !p->s->closed()) {
            if (p->gen == phone_gen_ && why != kBtStackLost)
                phone_quiet_ = true;
            p->s->close(why);
        }
}

void LinkServer::bye(uint8_t reason, int64_t now)
{
    for (auto& p : peers_)
        if (!p->s->closed() && (reason != proto::val::BYE_REASON::companionOff || comp(*p)) &&
            (reason != proto::val::BYE_REASON::bluetoothOff ||
             (p->cls == LinkClass::bt && p->s->app_minor() >= kLinkBtOffMinor))) {
            if (p->gen == phone_gen_)
                phone_quiet_ = true;
            bool known = reason != proto::val::BYE_REASON::install ||
                         (p->cls == LinkClass::bt && p->s->app_minor() >= kLinkInstallMinor);
            p->s->bye(known ? reason : proto::val::BYE_REASON::shutdown, now);
        }
    poll(now);
    flush(now);
}

void LinkServer::set_books(bool on)
{
    if (on == feature(proto::feature::books))
        return;
    uint64_t bit = 1ull << proto::feature::books;
    hello_.features = on ? hello_.features | bit : hello_.features & ~bit;
    log_info("funeos: companion books %s\n", on ? "on" : "off");
    for (auto& p : peers_)
        if (p->cls == LinkClass::bt && p->hello && !p->refused && !p->s->closed() &&
            p->s->app_offer(proto::feature::books))
            p->bye_owed = true;
    wake();
}

void LinkServer::set_playlists(bool on)
{
    if (on == lists_on_)
        return;
    lists_on_ = on;
    log_info("funeos: companion playlists %s\n", on ? "on" : "off");
    for (auto& p : peers_)
        if (p->cls == LinkClass::bt && p->hello && !p->refused && !p->s->closed() &&
            p->s->app_minor() >= kLinkFeaturesMinor)
            p->bye_owed = true;
    wake();
}

void LinkServer::set_late(bool on)
{
    late_ = on;
    for (auto& p : peers_)
        p->s->hold_tx(on);
}

void LinkServer::flush(int64_t now)
{
    for (auto& p : peers_)
        if (!p->s->closed() && p->s->want_write()) {
            p->s->flush(now);
            watch(*p);
        }
}

void LinkServer::ready(int fd)
{
    for (auto& p : peers_)
        if (p->fd == fd)
            p->ready = true;
}

void LinkServer::set_phone(PhoneHub* h)
{
    phone_ = h;
    if (h && !tag_job_)
        tag_job_ = std::make_unique<PhoneTagJob>();
}

void LinkServer::phone_tags(const std::string& path, bool current)
{
    if (!phone_ || !tag_job_ || tag_job_->asked(path))
        return;
    std::shared_ptr<fa::StreamSource> r = phone_->reader(path);
    const LinkSource* src = dynamic_cast<const LinkSource*>(r.get());
    if (src)
        tag_job_->ask(r, path, phone_format(src->seg()->item.mime), current);
}

void LinkServer::phone_queue(std::vector<std::string> paths)
{
    std::sort(paths.begin(), paths.end());
    paths.erase(std::unique(paths.begin(), paths.end()), paths.end());
    if (!phone_)
        return;
    std::vector<uint64_t> revs = app_.link_phone_revs(paths);
    if (paths == phone_paths_ && revs == phone_revs_)
        return;
    phone_->queued(app_.link_phone_items(paths));
    phone_paths_ = std::move(paths);
    phone_revs_ = std::move(revs);
}

bool LinkServer::owns(int fd) const
{
    if (phone_ && fd == phone_->fd())
        return true;
    if (tag_job_ && fd == tag_job_->fd())
        return true;
    for (auto& p : peers_)
        if (p->fd == fd && !p->s->closed())
            return true;
    return std::find(gone_.begin(), gone_.end(), fd) != gone_.end();
}

bool LinkServer::connected() const
{
    for (auto& p : peers_)
        if (p->hello && !p->refused && p->s->open() && !p->s->web_pending())
            return true;
    return false;
}

const LinkServer::Peer* LinkServer::phone_peer() const
{
    for (auto it = peers_.rbegin(); it != peers_.rend(); ++it)
        if ((*it)->cls == LinkClass::bt && (*it)->hello && !(*it)->refused && (*it)->s->open())
            return it->get();
    return nullptr;
}

void LinkServer::phone_edge(int64_t now)
{
    const Peer* p = phone_peer();
    uint32_t gen = p ? p->gen : 0;
    if (gen == phone_gen_)
        return;
    bool quiet = phone_quiet_;
    std::string dev = p ? p->device : std::string();
    phone_gen_ = gen;
    phone_quiet_ = false;
    if (dev == phone_dev_)
        return;
    bool held = latch_.count(dev.empty() ? phone_dev_ : dev) != 0 ||
                (!dev.empty() && dev == phone_owed_ && phone_owed_until_ > now);
    phone_owed_ = dev.empty() && held && !quiet ? phone_dev_ : std::string();
    phone_owed_until_ = -1;
    phone_dev_ = dev;
    app_.link_live(dev, held || (dev.empty() && quiet), now);
}

void LinkServer::latch(Peer& p, uint8_t kind, int64_t now)
{
    p.frame_at = now;
    auto it = latch_.find(p.device);
    if (it == latch_.end()) {
        auto g = latch_gap_.find(p.device);
        if (g != latch_gap_.end()) {
            g->second = now;
            return;
        }
        it = latch_.emplace(p.device, Latch{}).first;
        it->second.since = now;
    } else if (now - it->second.since >= kLinkLatchCapMs) {
        it->second.capped = true;
        return;
    }
    it->second.until = now + kLinkLatchMs;
    it->second.kinds |= kind;
}

void LinkServer::unlatch(const std::string& device, uint8_t kinds)
{
    auto it = latch_.find(device);
    if (it == latch_.end())
        return;
    it->second.kinds &= (uint8_t)~kinds;
    if (it->second.kinds)
        return;
    if (device == phone_owed_)
        phone_owed_until_ = it->second.until;
    bool capped = it->second.capped;
    latch_.erase(it);
    if (capped)
        latch_gap_[device] = -1;
}

void LinkServer::rx_ask(Peer& p, LinkCommand& c, int64_t now)
{
    bool on = c.body.u("on") != 0;
    LinkResult r;
    if (!c.body.has("on"))
        r = LinkResult(proto::err::badValue);
    else if (p.refused || !comp(p))
        r = LinkResult(proto::err::refused);
    if (!r.code && rx_defer_.gen) {
        LinkResult o;
        if (!app_.link_receiver_done(rx_defer_.gen, o)) {
            app_.link_receiver_cancel(rx_defer_.gen);
            o = LinkResult(proto::err::cancelled);
        }
        if (Peer* q = peer(rx_defer_.gen)) {
            rx_reply(*q, rx_defer_.c, o, now);
            if (q != &p)
                next_at_ = now;
        }
        rx_defer_ = RxDefer();
    }
    if (!r.code) {
        app_.link_receiver(on, p.device, p.gen);
        if (!app_.link_receiver_done(p.gen, r)) {
            log_info("funeos: companion RECEIVER_MODE seq %u %s, deferred\n", c.seq, on ? "on" : "off");
            rx_defer_.gen = p.gen;
            rx_defer_.drop_at = now + proto::requestTimeoutMs - kLinkSvcMarginMs;
            rx_defer_.c.type = c.type;
            rx_defer_.c.flags = c.flags;
            rx_defer_.c.seq = c.seq;
            c.deferred = true;
            return;
        }
    }
    rx_reply(p, c, r, now);
}

void LinkServer::rx_poll(int64_t now)
{
    if (!rx_defer_.gen)
        return;
    Peer* p = peer(rx_defer_.gen);
    if (!p) {
        log_info("funeos: companion RECEIVER_MODE seq %u dropped, session gone\n", rx_defer_.c.seq);
        app_.link_receiver_cancel(rx_defer_.gen);
        rx_defer_ = RxDefer();
        return;
    }
    LinkResult r;
    if (!app_.link_receiver_done(rx_defer_.gen, r)) {
        if (now < rx_defer_.drop_at) {
            if (next_at_ < 0 || rx_defer_.drop_at < next_at_)
                next_at_ = rx_defer_.drop_at;
            return;
        }
        app_.link_receiver_cancel(rx_defer_.gen);
        r = LinkResult(proto::err::busy, "timeout");
    }
    LinkCommand c = std::move(rx_defer_.c);
    rx_defer_ = RxDefer();
    rx_reply(*p, c, r, now);
    tick(*p, now);
}

void LinkServer::rx_reply(Peer& p, const LinkCommand& c, const LinkResult& r, int64_t now)
{
    const char* text = r.text ? r.text : link_err_text(r.code);
    log_info("funeos: companion RECEIVER_MODE seq %u, %s\n", c.seq, r.code ? text : "ok");
    if (!r.code)
        p.s->reply(c, LinkWriter(), now);
    else if (r.text == kCardUnavailable)
        fail_card(p, c, now);
    else
        p.s->fail(c, r.code, text, now);
}

int64_t LinkServer::hold_until(int64_t now)
{
    int64_t t = -1;
    for (auto& p : peers_) {
        t = std::max(t, p->s->hold_until(now, quiet(*p) ? kLinkDarkHoldMs : proto::keepaliveBusyMs));
        if (p->wait_at >= 0 && p->s->open())
            t = std::max(t, std::max(p->wait_at + kLinkBundleMs, now + 1));
    }
    if (!art_ || art_->push_backlog() == 0) {
        art_from_ = -1;
        return t;
    }
    uint32_t done = art_->link_jobs_done();
    if (art_from_ < 0 || done != art_done_) {
        art_from_ = now;
        art_done_ = done;
    }
    if (now - art_from_ < kLinkArtStallMs)
        t = std::max(t, art_from_ + kLinkArtStallMs);
    return t;
}

bool LinkServer::working(int64_t now) { return hold_until(now) > now; }

bool LinkServer::has_session() const
{
    for (auto& p : peers_)
        if (comp(*p) && !p->s->closed())
            return true;
    return false;
}

bool LinkServer::phone_lately(int64_t now) const
{
    return (phone_left_at_ >= 0 && now - phone_left_at_ < kLinkLatelyMs) ||
           std::any_of(peers_.begin(), peers_.end(), [](const auto& p) { return comp(*p); });
}

std::vector<int> LinkServer::session_fds() const
{
    std::vector<int> fds;
    for (auto& p : peers_)
        if (p->s->listening())
            fds.push_back(p->s->fd());
    return fds;
}

uint32_t LinkServer::lib_rev()
{
    std::shared_ptr<const Snapshot> s = app_.link_library();
    std::shared_ptr<const PlaylistSet> l = app_.link_lists();
    std::shared_ptr<const AlbumArtistList> a = app_.link_artist_list();
    uint32_t f = app_.link_favorites_rev(), d = app_.link_dislikes_rev();
    bool swap = s != lib_.lock() || a != artists_.lock() || (!a && by_album_);
    if (swap || l != lists_.lock() || f != fav_rev_ || d != dislike_rev_) {
        if (swap)
            settings_first();
        lib_ = s;
        lists_ = l;
        artists_ = a;
        by_album_ = a != nullptr;
        fav_rev_ = f;
        dislike_rev_ = d;
        lib_rev_++;
        if (swap)
            snap_rev_++;
        if (polling_) {
            once_.rev = false;
            bodies_.clear();
        }
    }
    return lib_rev_;
}

uint32_t LinkServer::qp_rev()
{
    LinkQpSig q = app_.link_qp_sig();
    if (!qp_rev_ || !q.same(qp_sig_)) {
        qp_sig_ = q;
        qp_rev_++;
    }
    return qp_rev_;
}

uint32_t LinkServer::snap_rev()
{
    lib_rev();
    return snap_rev_;
}

uint8_t LinkServer::rev_code(const LinkBody& b, bool list, bool need, bool web)
{
    bool snap = b.has("snapRev");
    if (snap && list && !b.has("libRev"))
        return proto::err::badValue;
    if (snap && !list)
        return b.u("snapRev") == snap_rev() ? 0 : proto::err::staleRev;
    if (!b.has("libRev"))
        return need ? proto::err::staleRev : 0;
    return b.u("libRev") == lib_rev(web) ? 0 : proto::err::staleRev;
}

void LinkServer::tick(Peer& p, int64_t now)
{
    bool held = (art_ && art_->push_backlog() > kLinkQueueBytes) || app_held(p);
#if FD_WEB
    held = held || up_held(p);
#endif
    if (held == p.s->reading())
        log_info("funeos: companion read %s at %lld ms, backlog %zu\n", held ? "held" : "resumed",
                 (long long)clock_ms(CLOCK_MONOTONIC), art_ ? art_->push_backlog() : (size_t)0);
    p.s->hold_read(held, now);
    bool timed = pull_.running() && p.gen == pull_gen_;
    timespec a{}, b{};
    if (timed)
        clock_gettime(CLOCK_MONOTONIC, &a);
    ticking_ = &p;
    p.ready = false;
    int ms = p.s->tick(now);
    ticking_ = nullptr;
    if (timed) {
        clock_gettime(CLOCK_MONOTONIC, &b);
        pull_.loop_us((b.tv_sec - a.tv_sec) * 1000000 + (b.tv_nsec - a.tv_nsec) / 1000);
    }
    watch(p, !late_);
    if (ms >= 0 && (next_at_ < 0 || now + ms < next_at_))
        next_at_ = now + ms;
}

LinkSig LinkServer::sig(int64_t now)
{
    LinkSig s = app_.link_sig(now, card_cause());
    if (scrob_) {
        s.scrob_rev = scrob_->auth_rev();
        s.scrob_refused = scrob_->refused();
    }
    if (!(hello_.features >> proto::feature::art & 1)) {
        s.art = false;
        s.art_crc = 0;
    }
    if (phone_)
        s.img_hold = phone_->img_hold();
    uint32_t free_mib = 0, total_mib = 0;
    if (art_ && art_->card(free_mib, total_mib)) {
        s.card_free = free_mib;
        s.card_total = total_mib;
    }
    if (art_)
        s.art_rev = art_->art_rev();
    return s;
}

LinkSig LinkServer::poll_sig(int64_t now)
{
    if (!polling_)
        return sig(now);
    if (!once_.sig) {
        once_.s = sig(now);
        once_.sig = true;
    }
    return once_.s;
}

uint32_t LinkServer::poll_rev()
{
    if (!polling_)
        return lib_rev();
    if (!once_.rev) {
        once_.lib = lib_rev();
        once_.rev = true;
    }
    return once_.lib;
}

uint32_t LinkServer::poll_qp()
{
    if (!polling_)
        return qp_rev();
    if (!once_.qp) {
        once_.qrev = qp_rev();
        once_.qp = true;
    }
    return once_.qrev;
}

int64_t LinkServer::poll_scan(bool any)
{
    uint32_t found = 0;
    auto read = [&] { return (any ? app_.link_scan_any(found) : app_.link_scan_found(found)) ? (int64_t)found : -1; };
    if (!polling_)
        return read();
    bool& done = any ? once_.scan_any : once_.scan;
    int64_t& v = any ? once_.any : once_.found;
    if (!done) {
        v = read();
        done = true;
    }
    return v;
}

bool LinkServer::card_cause() { return app_.link_card_busy() || (art_ && art_->holding()); }

bool LinkServer::songs_cause() { return app_.link_songs_off() || (!app_.link_area_only() && art_ && art_->holding()); }

bool LinkServer::list_area(uint64_t op, const std::string& source, bool favorites) const
{
    return !favorites && (op == proto::val::PL_OP::create ? app_.link_lists_area() : area_rel(source));
}

bool LinkServer::play_cause() { return app_.link_play_busy() || (!app_.link_area_only() && art_ && art_->holding()); }

uint8_t LinkServer::card_err(const Peer& p) const
{
    return p.s->app_minor() >= kLinkNoCardMinor ? (uint8_t)proto::err::noCard : (uint8_t)proto::err::busy;
}

void LinkServer::card_state(Peer& p, int64_t now)
{
    if (p.hello && !p.refused && p.s->open())
        state_push(p, now);
}

uint8_t LinkServer::card_abort(const Peer& p) const
{
    namespace a = proto::val::ABORT_CODE;
    return p.s->app_minor() >= kLinkNoCardMinor ? (uint8_t)a::noCard : (uint8_t)a::busy;
}

void LinkServer::fail_card(Peer& p, const LinkCommand& c, int64_t now)
{
    card_state(p, now);
    p.s->fail(c, card_err(p), kCardUnavailable, now);
}

void LinkServer::state(Peer& p, int64_t now)
{
    if (state_push(p, now))
        tick(p, now);
}

bool LinkServer::state_push(Peer& p, int64_t now)
{
    LinkSig sig = poll_sig(now);
    bool moved = sig.position != p.seen;
    p.seen = sig.position;
    uint32_t base = poll_rev(), rev = base + (p.cls == LinkClass::web ? web_rev_ : 0);
    if (art_ && p.sent_at >= 0 && rev != p.sent_rev && base != stat_rev_) {
        stat_rev_ = base;
        art_->card_stat();
    }
    bool qp = qp_bit(p);
    uint32_t qrev = qp ? poll_qp() : 0;
    bool now_scan = now_bit(p), sect = sect_bit(p) || now_scan;
    int64_t scan = sect ? poll_scan(now_scan) : -1;
    bool scan_due = sect && ((scan < 0) != (p.sent_scan < 0) ||
                             (scan != p.sent_scan && now - p.sent_scan_at >= proto::pushGateMs));
    if (sect && scan >= 0 && scan != p.sent_scan && !scan_due &&
        (next_at_ < 0 || p.sent_scan_at + proto::pushGateMs < next_at_))
        next_at_ = p.sent_scan_at + proto::pushGateMs;
    bool owed = p.state_owed && !app_.web_card_playing(), own = log_owner(p);
    if (!own)
        sig.play_log = 0;
    if (!sync_bit(p)) {
        sig.sync_run = 0;
    } else if (app_.link_sync_paused()) {
        sig.sync_run |= kLinkSyncPaused;
        const int64_t at = now + (int64_t)app_.link_sync_left() * 1000;
        if (next_at_ < 0 || at < next_at_)
            next_at_ = at;
    }
    if (p.cls != LinkClass::web && !sig.service.empty()) {
        sig.lyrics = -1;
        sig.lyrics_crc = 0;
    }
    bool low = p.low.on;
    low_step(p, sig, now);
    bool rest = quiet(p) && p.sent_at >= 0;
    bool must = p.sent_at < 0 || owed || p.copy_owed || own != p.sent_log_owner || low != p.low.on;
    bool more = rev != p.sent_rev || (qp && qrev != p.sent_qp) || scan_due ||
                (made_bit(p) && sig.art_rev != p.sent.art_rev);
    bool due = must || more || !sig.same(p.sent), asked = p.asked_at >= 0 && now - p.asked_at < kLinkAskedMs;
    if (p.low.on && !must) {
        int64_t at = low_at(p, sig, moved, due, now);
        if (now < at) {
            if (at != INT64_MAX && (next_at_ < 0 || at < next_at_))
                next_at_ = at;
            return false;
        }
        due = must = true;
    }
    bool slow = rest && !must && !more && sig.slow(p.sent, p.asked_at < 0 || now - p.asked_at >= kLinkAfterMs);
    if (!due || (rest && !must && sig.track == p.sent.track && sig.slot == p.sent.slot)) {
        if (sig.playing)
            must = (!rest && now - p.sent_at >= proto::stateIntervalMs) || (moved && drifted(p, sig.position, now));
        else
            must = p.sent.position != sig.position;
        due |= must;
    }
    if (due && rest && !must && !asked && !sig.urgent(p.sent) && !cut(p, sig, now)) {
        if (slow)
            p.wait_at = -1;
        else if (p.wait_at < 0)
            p.wait_at = now;
        int64_t at = slow ? now + kLinkSlowMs - since(p, now) : p.wait_at + kLinkBundleMs;
        if (now < at) {
            if (next_at_ < 0 || at < next_at_)
                next_at_ = at;
            return false;
        }
    }
    p.wait_at = -1;
    if (!due)
        return false;
    bool phone = phone_bit(p), img = sig.img_hold && phone;
    bool owner = phone && !sig.phone_address.empty() && phone_address(p.device) == sig.phone_address;
    uint32_t key = (uint32_t)p.cls | (uint32_t)svc_open(p) << 2 | (uint32_t)kinds_bit(p) << 3 |
                   (uint32_t)slots(p) << 4 | (uint32_t)p.card_log << 5 | (uint32_t)scrob_bit(p) << 6 |
                   (uint32_t)qp << 7 | (uint32_t)img << 8 | (uint32_t)books_bit(p) << 9 | (uint32_t)eq_slots(p) << 10 |
                   (uint32_t)now_scan << 13 | (uint32_t)pages_bit(p) << 14 | (uint32_t)about_bit(p) << 15 |
                   (uint32_t)syl_bit(p) << 16 | (uint32_t)fetch_bit(p) << 17 | (uint32_t)phone << 18 |
                   (uint32_t)made_bit(p) << 19 | (uint32_t)owner << 20 | (uint32_t)own << 21;
    StateBody one;
    StateBody* b = nullptr;
    for (StateBody& x : bodies_)
        if (x.key == key && x.rev == rev && x.qrev == qrev && x.scan == scan && x.sig.same(sig) &&
            x.sig.position == sig.position && (!made_bit(p) || x.sig.art_rev == sig.art_rev))
            b = &x;
    if (!b) {
        b = polling_ ? &bodies_.emplace_back() : &one;
        b->key = key;
        b->rev = rev;
        b->qrev = qrev;
        b->scan = scan;
        b->sig = sig;
        LinkTime at = clock_();
        b->sample = at.boot;
        b->off = at.boot - at.mono;
        LinkWriter& w = b->w;
        LinkSig& s = b->s;
        s = app_.link_state(w, rev, at, card_cause(), svc_open(p), kinds_bit(p), books_bit(p), now_scan,
                            pages_bit(p), syl_bit(p), fetch_bit(p), phone, owner);
        if (slots(p) && (size_t)s.eq_out < hello_.eq_slots.size())
            w.str(proto::tag::STATE::eqSlot, hello_.eq_slots[(size_t)s.eq_out].key);
        if (eq_slots(p) > 2 && (size_t)s.eq_out + 2 < hello_.eq_slots.size())
            w.str(proto::tag::STATE::eqEarSlot, hello_.eq_slots[(size_t)s.eq_out + 2].key);
        w.u32(proto::tag::STATE::snapRev, snap_rev_);
        if (sig.art)
            w.u32(proto::tag::STATE::phoneArtCrc, sig.art_crc);
        if (s.play_log && own)
            w.u32(proto::tag::STATE::playLogSeq, s.play_log);
        if (s.card_log && p.card_log)
            w.u32(proto::tag::STATE::cardLogSeq, s.card_log);
        if (owner && s.phone_file)
            w.u32(proto::tag::STATE::aheadMs,
                  (uint32_t)std::min<uint64_t>((uint64_t)s.ahead_ms + (phone_ ? phone_->ahead_ms() : 0), UINT32_MAX));
        if (p.cls == LinkClass::web && (s.phone_file || !s.service.empty())) {
            if (s.phone_file)
                w.u64(proto::tag::STATE::phoneFile, s.phone_file);
            else
                w.str(proto::tag::STATE::service, s.service).u64(proto::tag::STATE::serviceKey, s.service_key);
            if (s.lyrics >= 0)
                w.flag(proto::tag::STATE::lyrics, s.lyrics == (int)LrcHave::Synced)
                    .flag(proto::tag::STATE::lyricsPlain, s.lyrics == (int)LrcHave::Plain);
            if (s.lyrics > (int)LrcHave::None)
                w.u32(proto::tag::STATE::lyricsCrc, s.lyrics_crc);
        }
        if (scrob_bit(p))
            w.u32(proto::tag::STATE::scrobAuthRev, sig.scrob_rev)
                .u8(proto::tag::STATE::scrobRefused, sig.scrob_refused);
        if (qp)
            w.u32(proto::tag::STATE::qpRev, qrev);
        if (img)
            w.flag(proto::tag::STATE::imgHold, true);
        if (sig.upd_hold && phone)
            w.flag(proto::tag::STATE::updHold, true);
        if (scan >= 0)
            w.u32(proto::tag::STATE::scanFound, (uint32_t)scan);
        if (made_bit(p))
            w.u32(proto::tag::STATE::artRev, sig.art_rev);
        if (sig.card_free >= 0)
            w.u32(proto::tag::STATE::cardFreeMiB, (uint32_t)sig.card_free)
                .u32(proto::tag::STATE::cardTotalMiB, (uint32_t)sig.card_total);
        if (about_bit(p)) {
            for (const LinkAboutLine& a : app_.link_about(true))
                w.rec(proto::tag::STATE::aboutLine, link_about_rec(a));
            if constexpr (board::kHasWifi && board::kSvcBoard != 0)
                w.str(proto::tag::STATE::appsWord, app_.link_apps_word());
            if (sig.scrob_parked) {
                Scrobble mode = (Scrobble)sig.scrob_mode;
                std::string word = scrobble_shown(mode, true);
                w.u8(proto::tag::STATE::scrobParked, sig.scrob_parked);
                if (word != scrobble_shown(mode))
                    w.str(proto::tag::STATE::scrobWord, word);
            }
        }
    }
    LinkWriter w = b->w;
    w.u32(proto::tag::STATE::volRev, level(p, now).rev);
    if (sync_bit(p))
        w.rec(proto::tag::STATE::syncRun, sync_run_rec());
    std::vector<Ahead> ahead;
    int64_t plays = 0;
    if (p.low.on) {
        w.u8(proto::tag::STATE::lowPower, proto::val::LOW_POWER::linked)
            .u32(proto::tag::STATE::waitMs, kLinkLowWaitMs);
        plays = low_plays(sig);
        if (plays != sig.length)
            w.u32(proto::tag::STATE::playMs, (uint32_t)plays);
        ahead = low_ahead(p, &w);
    }
    int64_t sent = clock_().boot;
    w.u64(proto::tag::STATE::sentMs, (uint64_t)sent);
    p.copy_owed = false;
    if (!p.s->push(proto::msg::STATE, w, now)) {
        if (p.low.on)
            log_event("funeos: companion session %u low power off, state not sent, %zu bytes\n", p.gen, w.size());
        p.low.on = false;
        p.low.from = -1;
        return false;
    }
    if (log_info_on()) {
        timespec real{};
        clock_gettime(CLOCK_REALTIME, &real);
        log_info("funeos: link state sample %lld sent %lld real %lld.%06ld pos %lld held %d playing %d bytes %zu\n",
                 (long long)b->sample, (long long)sent, (long long)real.tv_sec, real.tv_nsec / 1000,
                 (long long)b->s.position, (int)b->s.held, (int)b->s.playing, w.data().size());
    }
    p.sent = sig;
    p.low.ahead = std::move(ahead);
    p.low.ms = plays;
    p.low.at = 0;
    p.low.renew = false;
    p.sent_rev = rev;
    p.sent_log_owner = own;
    if (qp)
        p.sent_qp = qrev;
    if (sect && scan != p.sent_scan) {
        p.sent_scan = scan;
        p.sent_scan_at = now;
    }
    p.sent_at = now;
    if (owed)
        p.state_owed = false;
    if constexpr (board::kLpaSleep)
        p.sent_off = p.seen_off = b->off;
    return true;
}

bool LinkServer::stale(Peer& p, int64_t now)
{
    if constexpr (board::kLpaSleep) {
        LinkTime t = clock_();
        int64_t off = t.boot - t.mono;
        if (off - p.seen_off > kLinkWakeJumpMs)
            woke_at_ = now;
        p.seen_off = off;
        if (woke_at_ >= 0 && now - woke_at_ < (int64_t)board::kLpaNoStepMs && lpa_fresh_ && !lpa_fresh_())
            return true;
        woke_at_ = -1;
    }
    return false;
}

bool LinkServer::drifted(Peer& p, int64_t position, int64_t now, int64_t loop)
{
    if (stale(p, now))
        return false;
    int64_t expect = p.sent.position + (p.sent.playing ? since(p, now) * (int64_t)p.sent.speed / 100 : 0);
    int64_t off = std::llabs(position - expect);
    if (loop > 0) {
        off %= loop;
        off = std::min(off, loop - off);
    }
    return off > 2000;
}

bool LinkServer::quiet(const Peer& p) const
{
    return p.cls != LinkClass::web && !p.sent.phone_file && p.sent.source != proto::val::SOURCE::phone &&
           p.s->app_bit(proto::feature::playLog) &&
           (board::kBtRidesSleep || low_bit(p) || p.sent.speed == 100) && !app_.screen_on();
}

int64_t LinkServer::since(const Peer& p, int64_t now) const
{
    int64_t ms = now - p.sent_at;
    if constexpr (board::kLpaSleep) {
        LinkTime t = clock_();
        ms += t.boot - t.mono - p.sent_off;
    }
    return ms;
}

bool LinkServer::cut(const Peer& p, const LinkSig& sig, int64_t now) const
{
    if (sig.track == p.sent.track && sig.slot == p.sent.slot)
        return false;
    int64_t ran = p.sent.playing && !p.sent.held ? since(p, now) * (int64_t)p.sent.speed / 100 : 0;
    return p.sent.position + ran + kLinkCutMs < p.sent.length;
}

bool LinkServer::low_fit(const Peer& p, const LinkSig& sig) const
{
    return p.sent_at >= 0 && quiet(p) && sig.playing && sig.track && sig.source == proto::val::SOURCE::local &&
           !app_.phone_plays() && p.s->idle() && !p.upd && !p.pkg && !p.book &&
           !(app_gen_ && p.gen == app_gen_) && latch_.empty() && !(art_ && art_->push_backlog()) && !web_peer() &&
           !web_active() && !app_.link_downloads();
}

void LinkServer::low_step(Peer& p, const LinkSig& sig, int64_t now)
{
    if (!low_bit(p))
        return;
    Low& l = p.low;
    int64_t boot = clock_().boot;
    bool fit = low_fit(p, sig);
    if (l.on) {
        if (fit && boot >= l.floor)
            return;
        l.on = false;
        log_event("funeos: companion session %u low power off, %s\n", p.gen,
                  app_.screen_on() ? "screen on"
                  : !sig.playing   ? "not playing"
                  : boot < l.floor ? "a request"
                  : p.s->idle()    ? "other work"
                                   : "a transfer");
    }
    if (p.s->worked() != l.worked) {
        l.worked = p.s->worked();
        l.quiet = boot - (now - l.worked);
    }
    if (!fit) {
        l.from = -1;
        return;
    }
    if (l.from < 0)
        l.from = boot;
    int64_t at = std::max(std::max(l.from, l.quiet) + kLinkLowMs, l.floor);
    if (boot < at) {
        if (next_at_ < 0 || now + at - boot < next_at_)
            next_at_ = now + at - boot;
        return;
    }
    if (sig.held || stale(p, now))
        return;
    l.on = true;
    log_event("funeos: companion session %u low power on\n", p.gen);
}

int64_t LinkServer::low_at(Peer& p, const LinkSig& sig, bool moved, bool changed, int64_t now)
{
    Low& l = p.low;
    size_t n = 0;
    int64_t line = sig.position;
    if (sig.key != p.sent.key) {
        line += l.ms;
        while (n < l.ahead.size() && l.ahead[n].key != sig.key)
            line += l.ahead[n++].ms;
        n++;
    }
    bool one = sig.repeat == proto::val::REPEAT::one;
    if (n > l.ahead.size() || (one && n) || sig.urgent(p.sent) || (moved && drifted(p, line, now, one ? l.ms : 0)))
        return now;
    if (n != l.at) {
        size_t left = l.ahead.size() - n;
        l.at = n;
        l.renew = l.renew || (left <= 1 && low_ahead(p).size() > left);
    }
    if (!n && (sig.lyrics != p.sent.lyrics || sig.lyrics_crc != p.sent.lyrics_crc ||
               sig.lyrics_crc_full != p.sent.lyrics_crc_full))
        l.renew = true;
    if (l.renew) {
        if (p.wait_at < 0)
            p.wait_at = now;
        return p.wait_at + kLinkBundleMs;
    }
    return changed ? now + kLinkAheadMs - since(p, now) : INT64_MAX;
}

int64_t LinkServer::low_plays(const LinkSig& sig) const
{
    std::vector<uint32_t> up = app_.link_upcoming(1);
    int64_t end = sig.length - (up.empty() ? 0 : (int64_t)app_.link_fade_ms(sig.slot, up[0]));
    return sig.position > end ? sig.length : end;
}

std::vector<LinkServer::Ahead> LinkServer::low_ahead(const Peer& p, LinkWriter* w) const
{
    namespace q = proto::tag::QueueItem;
    std::vector<Ahead> out;
    std::shared_ptr<const Snapshot> snap = app_.link_library();
    std::shared_ptr<const KeyTable> keys = w && pages_bit(p) ? app_.link_keys() : nullptr;
    std::function<void(const LinkQueueItem&, LinkWriter&)> rec;
    if (w)
        rec = queue_rec(p, snap_rev_);
    int64_t ms = 0;
    LinkQueueItem it;
    std::vector<uint32_t> up = app_.link_upcoming(kLinkAheadSongs + 1);
    for (size_t i = 0; i < up.size() && i < kLinkAheadSongs; i++) {
        uint32_t slot = up[i];
        if (ms >= kLinkAheadMs || !app_.link_queue_item(slot, it) || !it.id || !it.dur_ms)
            break;
        uint32_t fade = i + 1 < up.size() ? app_.link_fade_ms(slot, up[i + 1]) : 0, entry = app_.link_key_at(slot);
        if (w) {
            LinkWriter r;
            rec(it, r);
            uint32_t t = app_.link_track_at(slot), album = t < snap->tracks() ? snap->track(t).album : kNone;
            std::string key = keys && album < snap->albums() ? link_album_key(*snap, *keys, album) : std::string();
            if (!key.empty())
                r.str(q::albumKey, key);
            auto lf = lyr_rev_ == snap_rev_ && !it.book ? lyr_.find(it.id) : lyr_.end();
            if (lf != lyr_.end() && lf->second.have != LrcHave::None && lf->second.crc && !app_.lyric_offset(it.id)) {
                r.u32(q::lyricsCrc, lf->second.crc);
                if (syl_bit(p))
                    r.u32(q::lyricsCrcFull, lf->second.crc_full);
            }
            if (fade)
                r.u32(q::playMs, it.dur_ms - fade);
            if (int heart = app_.link_heart(slot); heart >= 0)
                r.u8(q::heart, (uint8_t)heart);
            r.u32(q::key, entry);
            if (w->size() + proto::tlvHeaderBytes + r.size() + kLinkStateTail > (size_t)proto::maxPayload)
                break;
            w->rec(proto::tag::STATE::ahead, r);
        }
        ms += it.dur_ms - fade;
        out.push_back({entry, (int64_t)it.dur_ms - fade});
    }
    return out;
}

void LinkServer::forget(const std::string& device)
{
    cmds_.erase(std::remove_if(cmds_.begin(), cmds_.end(), [&](const CmdPhone& d) { return d.device == device; }),
                cmds_.end());
    levels_.erase(std::remove_if(levels_.begin(), levels_.end(), [&](const Level& l) { return l.device == device; }),
                  levels_.end());
}

uint32_t LinkServer::level_now(const Peer& p) const { return comp(p) ? app_.link_level() : 0; }

LinkServer::Level& LinkServer::level(const Peer& p, int64_t now)
{
    if (!level_rev_)
        level_rev_ = ((uint32_t)hello_.boot_id << 16) + (uint32_t)(now / 1000);
    uint32_t is = level_now(p), out = app_.link_out();
    std::string who = comp(p) ? p.device : "web";
    auto at = std::find_if(levels_.begin(), levels_.end(), [&](const Level& l) { return l.device == who; });
    if (at != levels_.end()) {
        std::rotate(at, at + 1, levels_.end());
        Level& l = levels_.back();
        if (l.level != is || l.out != out) {
            l.level = is;
            l.out = out;
            l.rev = ++level_rev_;
            l.at = now;
        }
        return l;
    }
    if (levels_.size() > kLinkCmdPhones)
        levels_.erase(levels_.begin());
    Level l;
    l.device = std::move(who);
    l.level = is;
    l.out = out;
    l.rev = ++level_rev_;
    levels_.push_back(std::move(l));
    return levels_.back();
}

void LinkServer::level_hello(const Peer& p, int64_t now)
{
    Level& l = level(p, now);
    for (const auto& o : peers_)
        if (o.get() != &p && o->hello && o->device == p.device)
            l.heard = std::max(l.heard, o->s->heard());
    l.late = l.at > l.heard ? now + kLinkLateMs : INT64_MIN / 2;
}

LinkResult LinkServer::take_volume(Peer& p, const LinkCommand& c, int64_t now)
{
    Level& l = level(p, now);
    bool old = c.body.has("volRev") ? c.body.u("volRev") != l.rev : now < l.late || now - l.at < kLinkLevelMs;
    if (old && app_.link_raises(c)) {
        p.state_owed = true;
        wake();
        return LinkResult(proto::err::expired, link_err_text(proto::err::expired));
    }
    LinkResult r = app_.link_command(c, now);
    l.level = level_now(p);
    return r;
}

bool LinkServer::cmd_again(Peer& p, LinkCommand& c, int64_t now)
{
    if (!comp(p) || p.refused || !c.body.has("cmdId") || !acts(c))
        return false;
    uint64_t id = c.body.u("cmdId");
    auto at = std::find_if(cmds_.begin(), cmds_.end(), [&](const CmdPhone& d) { return d.device == p.device; });
    if (at != cmds_.end()) {
        std::rotate(at, at + 1, cmds_.end());
    } else {
        if (cmds_.size() >= kLinkCmdPhones) {
            auto rest = std::find_if(cmds_.begin(), cmds_.end(), [](const CmdPhone& d) {
                return std::all_of(d.seen.begin(), d.seen.end(), [](const CmdSeen& s) { return s.done; });
            });
            if (rest == cmds_.end())
                return cmd_full(p, c, now);
            cmds_.erase(rest);
        }
        cmds_.push_back({p.device, {}});
    }
    std::deque<CmdSeen>& seen = cmds_.back().seen;
    LinkCommand head;
    head.type = c.type;
    head.flags = c.flags;
    head.seq = c.seq;
    for (CmdSeen& s : seen) {
        if (s.id != id || s.type != c.type)
            continue;
        log_info("funeos: companion %s seq %u, sent again, %s\n", link_msg(c.type)->name, c.seq,
                 s.done ? "answered before" : "still being done");
        if (s.done) {
            p.s->again(c, s.error, s.body, now);
        } else {
            LinkCommand old;
            s.again.erase(std::remove_if(s.again.begin(), s.again.end(),
                                         [&](const std::pair<uint32_t, LinkCommand>& a) {
                                             if (a.first == p.gen)
                                                 old = a.second;
                                             return a.first == p.gen || !peer(a.first);
                                         }),
                          s.again.end());
            s.again.push_back({p.gen, std::move(head)});
            c.deferred = true;
            if (old.type)
                p.s->fail(old, proto::err::busy, link_err_text(proto::err::busy), now);
        }
        return true;
    }
    if (seen.size() >= kLinkCmdsKept) {
        auto rest = std::find_if(seen.begin(), seen.end(), [](const CmdSeen& s) { return s.done; });
        if (rest == seen.end())
            return cmd_full(p, c, now);
        seen.erase(rest);
    }
    CmdSeen s;
    s.id = id;
    s.gen = p.gen;
    s.seq = c.seq;
    s.type = c.type;
    seen.push_back(std::move(s));
    return false;
}

bool LinkServer::cmd_full(Peer& p, const LinkCommand& c, int64_t now)
{
    log_info("funeos: companion %s seq %u refused, too many open\n", link_msg(c.type)->name, c.seq);
    p.s->fail(c, proto::err::busy, link_err_text(proto::err::busy), now);
    return true;
}

LinkServer::CmdSeen* LinkServer::cmd_open(uint32_t gen, const LinkCommand& c)
{
    for (CmdPhone& d : cmds_)
        for (CmdSeen& s : d.seen)
            if (!s.done && s.gen == gen && s.seq == c.seq && s.type == c.type)
                return &s;
    return nullptr;
}

void LinkServer::cmd_done(uint32_t gen, const LinkCommand& c, bool error, const std::vector<uint8_t>& body)
{
    CmdSeen* s = cmd_open(gen, c);
    if (!s)
        return;
    size_t keep = body.size() <= kLinkCmdBytes ? body.size() : error ? (size_t)proto::tlvHeaderBytes + 1 : 0;
    s->done = true;
    s->error = error;
    s->body.assign(body.begin(), body.begin() + (long)keep);
    for (const auto& a : std::exchange(s->again, {}))
        if (Peer* p = peer(a.first)) {
            p->s->again(a.second, error, body, clock_().mono);
            wake();
        }
}

void LinkServer::cmd_drop(uint32_t gen, const LinkCommand& c)
{
    CmdSeen* s = cmd_open(gen, c);
    if (!s)
        return;
    uint64_t id = s->id;
    cmd_done(gen, c, true, link_error_body(proto::err::busy, link_err_text(proto::err::busy)));
    for (CmdPhone& d : cmds_)
        d.seen.erase(std::remove_if(d.seen.begin(), d.seen.end(),
                                    [&](const CmdSeen& x) { return x.id == id && x.gen == gen && x.type == c.type; }),
                     d.seen.end());
}

void LinkServer::poll(int64_t now)
{
    App::System sys(app_);
    next_at_ = -1;
    gone_.clear();
    if (draft_wait_ && !app_.link_draft_open()) {
        draft_wait_ = false;
        refresh(now, true, true);
    } else if (connected()) {
        refresh(now, false, false);
    }
    int64_t card_ms = app_.screen_on() || web_peer() ? kLinkCardMs : kLinkSlowMs;
    if (art_ && connected() && (card_at_ < 0 || now - card_at_ >= card_ms)) {
        card_at_ = now;
        art_->card_stat();
    }
    del_poll(now);
    pl_poll(now);
    play_poll(now);
    ren_poll(now);
    svc_art_poll(now);
    scrob_poll(now);
    book_poll(now);
    idx_poll(now);
    logs_tick(now);
#if FD_WEB
    web_poll(now);
#endif
    bodies_.clear();
    once_ = {};
    polling_ = true;
    bool backlog = art_ && art_->push_backlog() > kLinkQueueBytes;
    bool copying = art_ && art_->copying();
    for (auto& p : peers_)
        if (p->copy_wait && !copying && !p->s->closed()) {
            p->copy_wait = false;
            p->copy_owed = true;
        }
    for (auto& p : peers_) {
        if (p->s->closed())
            continue;
        if (p->bye_owed && !(p->pkg || p->upd || p->book || (app_gen_ && p->gen == app_gen_))) {
            namespace why = proto::val::BYE_REASON;
            p->bye_owed = false;
            if (p->gen == phone_gen_)
                phone_quiet_ = true;
            p->s->bye(p->s->app_minor() >= kLinkFeaturesMinor ? why::features : why::shutdown, now);
        }
        p->stage.expire(now);
        bool held = app_held(*p);
#if FD_WEB
        held = held || up_held(*p);
#endif
        int64_t quiet = ep_ >= 0 && p->events >= 0 && !p->ready && !backlog && !held ? p->s->quiet_until(now) : -1;
        if (quiet > now) {
            if (next_at_ < 0 || quiet < next_at_)
                next_at_ = quiet;
        } else {
            tick(*p, now);
        }
        if (p->hello && !p->refused && p->s->open() && !p->s->web_pending()) {
            ran_ = false;
            bool first = p->sent_at < 0;
            if (first)
                settings(*p, now);
            state(*p, now);
            if (!first)
                settings(*p, now);
            if (ran_)
                next_at_ = now;
        }
    }
#if FD_WEB
    if (cards_)
        up_watch(now);
#endif
    if (art_ && connected() && feature(proto::feature::lyrics))
        probe_lyrics(now);
    polling_ = false;
    bodies_.clear();
    once_ = {};
    pl_poll(now);
    play_poll(now);
    answers(now);
    pull_poll(now);
    auto unwanted = [&](const Pending& q) {
        const Peer* p = peer(q.gen);
        return q.c.type == proto::msg::ART_GET && !(p && p->s->owes(q.c));
    };
    for (auto q = pending_.begin(); art_ && q != pending_.end();)
        if (unwanted(*q) && art_->art_drop(q->id))
            q = pending_.erase(q);
        else
            ++q;
    for (auto it = peers_.begin(); it != peers_.end();) {
        if ((*it)->s->closed()) {
            log_event("funeos: companion session %u closed: %s\n", (*it)->gen, (*it)->s->why().c_str());
            if (phone_ && (*it)->port)
                phone_->detach((*it)->port.get(), now);
            bool was = comp(**it);
            for (Level& v : levels_)
                if (was && (*it)->hello && v.device == (*it)->device)
                    v.heard = std::max(v.heard, (*it)->s->heard());
            if (logs_.gen == (*it)->gen)
                logs_end("its session closed", now);
#if FD_WEB
            if ((*it)->web)
                web_closed(**it, now);
#endif
            uint8_t kinds = ((*it)->pkg ? kLinkLatchPkg : 0) | ((*it)->upd ? kLinkLatchUpd : 0) |
                            ((*it)->book ? kLinkLatchBook : 0) |
                            (app_gen_ && (*it)->gen == app_gen_ ? kLinkLatchApp : 0);
            auto l = latch_.find((*it)->device);
            if (kinds && now - (*it)->frame_at < kLinkLatchMs && l != latch_.end()) {
                if (now - l->second.since < kLinkLatchCapMs) {
                    l->second.until = std::max(l->second.until, now + kLinkLatchMs);
                    l->second.kinds |= kinds;
                } else {
                    l->second.capped = true;
                }
            }
            it = peers_.erase(it);
            if (was)
                phone_left_at_ = now;
            if (was && std::none_of(peers_.begin(), peers_.end(), [](const auto& o) { return comp(*o); })) {
                app_.link_queue_served(0, 0);
                app_.link_closed();
            }
        } else {
            ++it;
        }
    }
    for (const auto& p : peers_) {
        auto l = latch_.find(p->device);
        if (l == latch_.end() || !(p->pkg || p->upd || p->book || (app_gen_ && p->gen == app_gen_)) ||
            p->s->reading())
            continue;
        if (now - l->second.since < kLinkLatchCapMs)
            l->second.until = std::max(l->second.until, now + kLinkLatchMs);
        else
            l->second.capped = true;
    }
    for (auto it = latch_.begin(); it != latch_.end();) {
        auto at = it++;
        if (at->second.until > now)
            continue;
        if (now - at->second.since >= kLinkLatchCapMs)
            at->second.capped = true;
        unlatch(std::string(at->first), at->second.kinds);
    }
    for (auto it = latch_gap_.begin(); it != latch_gap_.end();) {
        if (it->second < 0)
            it->second = now;
        if (now - it->second >= kLinkLatchGapMs)
            it = latch_gap_.erase(it);
        else
            ++it;
    }
    phone_edge(now);
    if (!phone_owed_.empty() && phone_owed_until_ >= 0 && phone_dev_.empty()) {
        if (now >= phone_owed_until_) {
            phone_owed_.clear();
            phone_owed_until_ = -1;
            app_.link_live("", false, now);
        } else if (next_at_ < 0 || phone_owed_until_ < next_at_) {
            next_at_ = phone_owed_until_;
        }
    }
    for (const auto& l : latch_)
        if (next_at_ < 0 || l.second.until < next_at_)
            next_at_ = l.second.until;
    rx_poll(now);
    if (svc_)
        svc_poll(now);
    for (const auto& p : peers_)
        if (p->hello && !p->refused && p->s->open() && p->sent.playing && p->sent_at >= 0 && !quiet(*p)) {
            int64_t t = p->sent_at + proto::stateIntervalMs;
            if (next_at_ < 0 || t < next_at_)
                next_at_ = t;
        }
    if constexpr (board::kLpaSleep) {
        int64_t t = woke_at_ + (int64_t)board::kLpaNoStepMs;
        if (woke_at_ >= 0 && t > now && (next_at_ < 0 || t < next_at_))
            next_at_ = t;
    }
    if (art_ && connected() && (next_at_ < 0 || card_at_ + card_ms < next_at_))
        next_at_ = card_at_ + card_ms;
    for (const auto& p : peers_) {
        int64_t t = p->stage.until();
        if (t >= 0 && (next_at_ < 0 || t < next_at_))
            next_at_ = t;
    }
    for (const auto& p : peers_)
        if (p->hello && !p->refused && p->s->open() && live_rows(*p) && !quiet(*p)) {
            int64_t t = now + (60 - app_.link_wall() % 60) * 1000 + 50;
            if (next_at_ < 0 || t < next_at_)
                next_at_ = t;
            break;
        }
    if (board::kBtRidesSleep && !app_.screen_on()) {
        int64_t t = hold_until(now);
        if (t > now && (next_at_ < 0 || t < next_at_))
            next_at_ = t;
    }
    logs_wake(now);
#if FD_WEB
    web_wake(now);
#endif
}

bool LinkServer::old_peer(bool web) const
{
    for (const auto& p : peers_)
        if ((p->cls == LinkClass::web) == web && p->hello && !p->refused && p->s->open() && !live_rows(*p))
            return true;
    return false;
}

bool LinkServer::pages_peer(LinkPages v) const
{
    for (const auto& p : peers_)
        if (p->hello && !p->refused && p->s->open() && row_pages(*p) == v)
            return true;
    return false;
}

bool LinkServer::web_peer() const
{
    for (const auto& p : peers_)
        if (p->cls == LinkClass::web && !p->s->closed())
            return true;
    return false;
}

bool LinkServer::live_peer(const std::string& device) const
{
    if (device.empty())
        return false;
    for (const auto& p : peers_)
        if (comp(*p) && p->device == device && p->hello && !p->refused && p->s->open() &&
            !p->s->app_bit(proto::feature::playLog))
            return true;
    return false;
}

bool LinkServer::card_linked() const
{
    for (const auto& p : peers_)
        if (comp(*p) && p->card_log && p->hello && !p->refused && p->s->open())
            return true;
    return false;
}

bool LinkServer::card_reader() const
{
    for (const auto& p : peers_)
        if (comp(*p) && p->card_read && p->hello && !p->refused && p->s->open())
            return true;
    return false;
}

bool LinkServer::about_linked() const
{
    for (const auto& p : peers_)
        if (about_bit(*p) && p->hello && !p->refused && p->s->open())
            return true;
    return false;
}

bool LinkServer::window_linked(int bit) const
{
    for (const auto& p : peers_)
        if (comp(*p) && feature(bit) && p->s->app_bit(bit) && p->hello && !p->refused && p->s->open())
            return true;
    return false;
}

bool LinkServer::scrob_defer(int64_t now) const
{
    for (const auto& p : peers_)
        if (comp(*p) && p->card_log && p->hello && !p->refused && p->s->open() &&
            (p->card_read || (p->hello_at >= 0 && now - p->hello_at < kScrobPhoneGraceMs)))
            return true;
    return false;
}

LinkServer::Peer* LinkServer::ask_peer(uint8_t type) const
{
    for (auto it = peers_.rbegin(); it != peers_.rend(); ++it) {
        Peer& p = **it;
        if (comp(p) && p.hello && !p.refused && p.s->open())
            return p.s->can_ask(type) ? &p : nullptr;
    }
    return nullptr;
}

bool LinkServer::ask(uint8_t type, const LinkWriter& w, const std::string& name, int64_t now, int64_t timeout_ms)
{
    Peer* p = ask_gen_ ? nullptr : ask_peer(type);
    if (!p)
        return false;
    uint16_t seq = p->s->ask(type, w, now, timeout_ms);
    if (!seq)
        return false;
    ask_gen_ = p->gen;
    ask_seq_ = seq;
    ask_type_ = type;
    log_info("funeos: companion %s %s seq %u, session %u\n", link_msg(type)->name, name.c_str(), seq, p->gen);
    return true;
}

bool LinkServer::art_block(uint8_t cmd, const std::string& name, const std::string& mbid, uint32_t crc, int64_t now)
{
    namespace t = proto::tag::ART_BLOCK;
    LinkWriter w;
    w.u8(t::cmd, cmd).str(t::name, name);
    if (!mbid.empty())
        w.str(t::mbid, mbid);
    w.u32(t::crc, crc);
    return ask(proto::msg::ART_BLOCK, w, name, now);
}

bool LinkServer::art_pick(const std::string& name, const std::string& mbid, int64_t now)
{
    namespace t = proto::tag::ART_PICK;
    LinkWriter w;
    w.str(t::name, name);
    if (!mbid.empty())
        w.str(t::mbid, mbid);
    return ask(proto::msg::ART_PICK, w, name, now);
}

void LinkServer::answers(int64_t now)
{
    for (auto& p : peers_) {
        LinkAnswer a;
        while (p->s->take_answer(a)) {
            if (!ask_gen_ || p->gen != ask_gen_ || a.seq != ask_seq_ || a.type != ask_type_)
                continue;
            ask_gen_ = 0;
            log_info("funeos: companion %s seq %u, %s %u\n", link_msg(a.type)->name, a.seq,
                     a.kind == LinkAnswer::Reply     ? "ok"
                     : a.kind == LinkAnswer::Error   ? "error"
                     : a.kind == LinkAnswer::Timeout ? "timeout"
                                                     : "closed",
                     a.code);
            if (a.type == proto::msg::SVC_PKCE) {
                svc_answer(a);
            } else if (a.type == proto::msg::PHONE_ART) {
                phone_art_done(a, now);
            } else if (a.type == proto::msg::UPD_WANT) {
                want_answer(a);
            } else {
                if (a.kind == LinkAnswer::Closed && p->gen == phone_gen_)
                    phone_quiet_ = true;
                app_.link_ask_done(a, now);
            }
        }
    }
    if (ask_gen_ && !peer(ask_gen_)) {
        LinkAnswer a;
        a.type = ask_type_;
        a.seq = ask_seq_;
        a.kind = LinkAnswer::Closed;
        ask_gen_ = 0;
        if (a.type == proto::msg::SVC_PKCE)
            svc_answer(a);
        else if (a.type == proto::msg::PHONE_ART)
            phone_art_done(a, now);
        else if (a.type == proto::msg::UPD_WANT)
            want_answer(a);
        else
            app_.link_ask_done(a, now);
    }
    if (want_.gen && !peer(want_.gen)) {
        LinkAnswer a;
        a.type = proto::msg::UPD_WANT;
        a.kind = LinkAnswer::Closed;
        want_end(a);
    }
}

bool LinkServer::ask_on(Peer& p, uint8_t type, const LinkWriter& w, const std::string& name, int64_t now)
{
    if (ask_gen_ || !p.hello || p.refused || !p.s->can_ask(type))
        return false;
    uint16_t seq = p.s->ask(type, w, now);
    if (!seq)
        return false;
    ask_gen_ = p.gen;
    ask_seq_ = seq;
    ask_type_ = type;
    log_info("funeos: companion %s %s seq %u, session %u\n", link_msg(type)->name, name.c_str(), seq, p.gen);
    return true;
}

void LinkServer::command(LinkCommand& c, int64_t now)
{
    Peer* p = ticking_;
    if (!p)
        return;
    ran_ = true;
    p->asked_at = now;
    app_.ask_whole();
    once_ = {};
    namespace m = proto::msg;
    if (const char* why = link_gate(p->cls == LinkClass::web, c.type, !p->s->web_pending(), c.sealed)) {
        log_info("funeos: companion %s seq %u refused, %s\n", link_msg(c.type)->name, c.seq, why);
        if (c.want())
            p->s->fail(c, proto::err::refused, "refused", now);
        return;
    }
    if (low_bit(*p))
        p->low.floor = std::max(p->low.floor, clock_().boot + (acts(c) ? kLinkAfterMs : kLinkLowMs));
    if (c.type == m::HELLO)
        return hello_peer(*p, c, now);
    if (cmd_again(*p, c, now))
        return;
#if FD_WEB
    if (p->web)
        web_use(*p, c, now);
    if (p->web && web_command(*p, c, now))
        return;
#endif
    if (c.type == m::LOGS_GET)
        return logs_get(*p, c, now);
    if (c.type == m::PHONE_LIST)
        return phone_list(*p, c, now);
    if (c.type == m::SET || c.type == m::DRAFT || c.type == m::EQ_SET || c.type == m::EQ_PRESET) {
        settings_command(*p, c, now);
        return;
    }
    if (c.type == m::LRC_PUT || c.type == m::LRC_DEL || c.type == m::LRC_DOC)
        return lyrics(*p, c, now);
    if (c.type == m::FETCH_SKIP)
        return fetch_skip(*p, c, now);
    if (c.type == m::ART_GET)
        return art_get(*p, c, now);
    if (c.type == m::LYR_GET)
        return lyr_get(*p, c, now);
    if (c.type == m::LYR_OFFSET)
        return lyr_offset(*p, c, now);
    if (c.type == m::SVC_KEYS)
        return svc_keys(*p, c, now);
    if (c.type == m::SVC_LOGIN_START || c.type == m::SVC_LOGOUT)
        return svc_ask(*p, c, now);
    if (c.type == m::RECEIVER_MODE)
        return rx_ask(*p, c, now);
    if (c.type >= m::UPD_BEGIN && c.type <= m::UPD_ABORT)
        return update(*p, c, now);
    if (c.type == m::UPD_WANT_FAIL)
        return want_fail(*p, c);
#ifdef FD_IMAGE_NOTICE
    if (c.type == m::UPD_NOTICE)
        return image_notice(*p, c, now);
#endif
    if (c.type >= m::PKG_BEGIN && c.type <= m::PKG_END)
        return pkg_cmd(*p, c, now);
    if (c.type >= m::BOOK_BEGIN && c.type <= m::BOOK_END)
        return book_cmd(*p, c, now);
    if (c.type >= m::APP_BEGIN && c.type <= m::APP_STATE)
        return app_cmd(*p, c, now);
    if (c.type == m::BIND_ASK)
        return bind_ask(*p, c, now);
    if (c.type == m::SCROB_AUTH)
        return scrob_auth(*p, c, now);
    if (c.type == m::SYNC_RUN)
        return sync_run(*p, c, now);
    if (library(*p, c, now))
        return;
    if (play_log(*p, c, now))
        return;
    if ((c.type >= m::IMG_BEGIN && c.type <= m::IMG_ABORT) || c.type == m::IMG_TAG)
        return image(*p, c, now);
    if (c.type != m::TRANSPORT && c.type != m::VOLUME)
        return;
    uint64_t cmd = c.type == m::TRANSPORT ? c.body.u("cmd") : 0;
    bool book = cmd == proto::val::TRANSPORT_CMD::skip || cmd == proto::val::TRANSPORT_CMD::speed;
    LinkResult r = p->refused || (book && !books_bit(*p)) ? LinkResult(proto::err::refused)
                   : c.type == m::VOLUME                  ? take_volume(*p, c, now)
                                                          : app_.link_command(c, now);
    const char* name = c.type == m::TRANSPORT ? "TRANSPORT" : "VOLUME";
    if (r.text == kLinkReceiver || r.text == kLinkUsbDac)
        printf("funeos: companion %s refused, %s\n", name, r.text);
    else
        log_info("funeos: companion %s seq %u, %s\n", name, c.seq, r.code ? "refused" : "ok");
    if (!r.code)
        p->s->reply(c, LinkWriter(), now);
    else if (r.text == kCardUnavailable)
        fail_card(*p, c, now);
    else
        p->s->fail(c, r.code, r.text ? r.text : r.code == proto::err::badValue ? "bad value" : "refused", now);
}

void LinkServer::hello_peer(Peer& p, const LinkCommand& c, int64_t now)
{
    namespace br = proto::val::BYE_REASON;
    p.hello = true;
    p.hello_at = now;
    p.sent_at = -1;
    card_at_ = -1;
    log_event("funeos: companion session %u hello, app %s\n", p.gen, c.body.str("appVersion").c_str());
    bool dev = p.cls == LinkClass::dev;
    if (!p.refused && comp(p) && (dev ? app_.prefs().companion : !app_.link_hello_ok(p.device))) {
        p.refused = true;
        p.s->bye(br::refused, now);
    }
    if (p.refused)
        return;
    std::string owner = stream_owner_ ? stream_owner_() : std::string();
    bool held = false;
    for (auto& o : peers_)
        held |= comp(p) && comp(*o) && !owner.empty() && p.device != owner && o.get() != &p && o->device == owner &&
                o->hello && !o->refused && o->s->open();
    if (held) {
        p.refused = true;
        printf("funeos: companion session %u refused, streaming from %s\n", p.gen, bt_masked(owner).c_str());
        p.s->bye(p.s->app_bit(proto::feature::phoneFiles) ? br::streaming : br::refused, now);
        return;
    }
    if (comp(p) && !dev)
        app_.link_hello_bind(p.device, now);
    if (comp(p))
        level_hello(p, now);
    size_t kept = 0;
    for (auto it = peers_.rbegin(); it != peers_.rend(); ++it) {
        Peer& o = **it;
        if (&o == &p || o.cls != p.cls || !(o.hello || o.gen < p.gen) || o.refused || o.s->closed())
            continue;
        if (p.cls == LinkClass::bt || (p.cls == LinkClass::dev && ++kept >= kLinkDevPeers))
            o.s->bye(br::replaced, now);
    }
    namespace f = proto::feature;
    if (comp(p))
        app_.link_comp(p.device, !p.s->app_bit(f::playLog) ? 3 : p.s->app_bit(f::cardLog) ? 2 : 1);
}

void LinkServer::phone_list(Peer& p, LinkCommand& c, int64_t now)
{
    if (p.refused) {
        p.s->fail(c, proto::err::refused, "refused", now);
        return;
    }
    uint8_t code = p.stage.page(c.body, now);
    log_info("funeos: companion PHONE_LIST seq %u list %llu offset %llu, %s %u\n", c.seq,
             (unsigned long long)c.body.u("list"), (unsigned long long)c.body.u("offset"), code ? "error" : "ok", code);
    if (code) {
        p.s->fail(c, code, link_err_text(code), now);
        return;
    }
    p.s->reply(c, LinkWriter(), now);
    std::string address = phone_address(p.device);
    if (p.stage.complete() && phone_ && p.phone && p.s->app_bit(proto::feature::phoneFiles) && !address.empty())
        phone_->offer(address, p.stage.items());
    if (p.stage.complete() && p.pull) {
        pull_list_ = p.stage.items();
        pull_list_gen_ = p.gen;
        pull_list_id_ = p.stage.list();
        pull_at_ = -1;
    }
}

void LinkServer::pull_stop(int64_t now)
{
    Peer* pp = pull_gen_ ? peer(pull_gen_) : nullptr;
    pull_.stop(pp ? pp->s.get() : nullptr, now);
    pull_gen_ = 0;
    pull_key_.clear();
}

void LinkServer::pull_check(int64_t now)
{
    pull_at_ = now;
    std::string spec;
    FILE* f = fopen(pull_flag_.c_str(), "r");
    if (f) {
        char b[64];
        size_t n = fread(b, 1, sizeof b - 1, f);
        fclose(f);
        spec.assign(b, n);
    }
    if (!f) {
        pull_stop(now);
        pull_spec_.clear();
        std::vector<PhoneItem>().swap(pull_list_);
        pull_list_gen_ = 0;
        return;
    }
    unsigned long long file = 0;
    int window = kStreamWindow;
    sscanf(spec.c_str(), "%llu %d", &file, &window);
    Peer* owner = pull_list_gen_ ? peer(pull_list_gen_) : nullptr;
    const PhoneItem* item = nullptr;
    if (owner && owner->s->open())
        for (const PhoneItem& it : pull_list_)
            if (!file || it.file == file) {
                item = &it;
                break;
            }
    if (!item) {
        if (spec != pull_spec_)
            printf("funeos: dev pull file %llu not in a staged list\n", file);
        pull_spec_ = spec;
        pull_stop(now);
        return;
    }
    pull_spec_ = spec;
    char key[96];
    snprintf(key, sizeof key, "%u %u %llu %d", pull_list_gen_, pull_list_id_, (unsigned long long)item->file, window);
    if (key == pull_key_)
        return;
    if (pull_gen_ != owner->gen)
        pull_stop(now);
    pull_key_ = key;
    pull_gen_ = owner->gen;
    pull_.start(*owner->s, *item, window, now);
}

void LinkServer::pull_poll(int64_t now)
{
    bool watch = false;
    for (const auto& p : peers_)
        watch |= p->pull && p->hello && !p->refused && p->s->open();
    for (auto& p : peers_)
        phone_take(*p, now);
    if (pull_list_gen_ && !peer(pull_list_gen_)) {
        std::vector<PhoneItem>().swap(pull_list_);
        pull_list_gen_ = 0;
    }
    if (pull_.running() && !peer(pull_gen_))
        pull_stop(now);
    else if (!pull_.running())
        pull_gen_ = 0;
    if (!pull_flag_.empty() && watch && (pull_at_ < 0 || now - pull_at_ >= 1000))
        pull_check(now);
    Peer* pp = pull_.running() ? peer(pull_gen_) : nullptr;
    int64_t t = -1;
    if (pp) {
        pull_.fill(*pp->s, now);
        pull_.tick(now);
        tick(*pp, now);
        bool more = pp->s->read_ready();
        phone_take(*pp, now);
        if (pp->s->closed())
            pull_stop(now);
        t = more ? now : pull_.next_at();
    }
    if (watch && !pull_flag_.empty() && (t < 0 || pull_at_ + 1000 < t))
        t = pull_at_ + 1000;
    if (t >= 0 && (next_at_ < 0 || t < next_at_))
        next_at_ = t;
    phone_poll(now);
}

std::string phone_art_path(const std::string& card_dir, const std::string& address, const std::string& key)
{
#if FD_NET
    if (card_dir.empty())
        return "";
    std::string name = svc_art_name(key, kThumbMax);
    return card_dir + "/phonesink/" + address + "/art/" + name.substr(14, 2) + "/" + name;
#else
    (void)card_dir;
    (void)address;
    (void)key;
    return "";
#endif
}

void LinkServer::phone_art(int64_t now)
{
    std::string addr, key;
    if (pa_open_ || ask_gen_ || !phone_->art_ready(addr, key))
        return;
    Peer* owner = nullptr;
    for (auto& p : peers_)
        if (p->port && p->s->open() && phone_address(p->device) == addr)
            owner = p.get();
    if (!owner)
        return;
    if (pa_gen_ != owner->gen) {
        pa_done_.clear();
        pa_wait_ = false;
        pa_gen_ = owner->gen;
    }
    std::string id = addr + "/" + key;
    if (pa_done_.count(id) || (pa_wait_ && id == pa_addr_ + "/" + pa_key_ && phone_->img_flips() < pa_flips_ + 2))
        return;
    std::string path = phone_art_path(phone_card_ ? phone_card_() : app_.card_dir(), addr, key);
    if (path.empty())
        return;
    if (access(path.c_str(), F_OK) == 0) {
        pa_done_.insert(id);
        return;
    }
    namespace t = proto::tag::PHONE_ART;
    LinkWriter w;
    w.str(t::art, key).u16(t::px, (uint16_t)kThumbMax).u32(t::offset, 0);
    pa_addr_ = addr;
    pa_key_ = key;
    pa_buf_.clear();
    pa_total_ = pa_crc_ = 0;
    pa_wait_ = false;
    pa_open_ = ask_on(*owner, proto::msg::PHONE_ART, w, key, now);
}

void LinkServer::phone_art_done(const LinkAnswer& a, int64_t now)
{
    pa_open_ = false;
    std::string id = pa_addr_ + "/" + pa_key_;
    auto done = [&] {
        pa_done_.insert(id);
        std::vector<uint8_t>().swap(pa_buf_);
    };
    if (a.kind == LinkAnswer::Error) {
        if (a.code == proto::err::busy) {
            pa_wait_ = true;
            pa_flips_ = phone_ ? phone_->img_flips() : 0;
        } else {
            done();
        }
        return;
    }
    if (a.kind != LinkAnswer::Reply)
        return;
    uint32_t off = (uint32_t)a.body.u("offset");
    if (off == 0) {
        pa_total_ = (uint32_t)a.body.u("total");
        pa_crc_ = (uint32_t)a.body.u("crc");
        pa_buf_.clear();
        if (!pa_total_ || pa_total_ > kPhoneArtMax) {
            log_info("funeos: phone art %s total %u, not asked again\n", pa_key_.c_str(), pa_total_);
            return done();
        }
    }
    const LinkField* d = a.body.get("data");
    if (off != pa_buf_.size() || !d || pa_buf_.size() + d->s.size() > pa_total_)
        return done();
    pa_buf_.insert(pa_buf_.end(), d->s.begin(), d->s.end());
    if (pa_buf_.size() < pa_total_) {
        Peer* owner = peer(pa_gen_);
        namespace t = proto::tag::PHONE_ART;
        LinkWriter w;
        w.str(t::art, pa_key_).u16(t::px, (uint16_t)kThumbMax).u32(t::offset, (uint32_t)pa_buf_.size()).u32(t::have, pa_crc_);
        pa_open_ = owner && ask_on(*owner, proto::msg::PHONE_ART, w, pa_key_, now);
        if (!pa_open_)
            std::vector<uint8_t>().swap(pa_buf_);
        return;
    }
    std::string path = phone_art_path(phone_card_ ? phone_card_() : app_.card_dir(), pa_addr_, pa_key_);
    bool off_card = !nophonecard_.empty() && access(nophonecard_.c_str(), F_OK) == 0;
    if (phone_put_ && !path.empty() && !off_card) {
        phone_put_(path, std::move(pa_buf_));
        return done();
    }
#if FD_NET
    if (art_ && !path.empty() && !off_card) {
        CardPut j;
        j.path = path;
        j.bytes = std::move(pa_buf_);
        j.put = [](const std::string& p, const std::vector<uint8_t>& b) {
            int64_t mt = 0;
            return svc_art_put(p, b, (int64_t)time(nullptr), mt);
        };
        art_->card_put(std::move(j));
    }
#else
    (void)off_card;
#endif
    done();
}

bool LinkServer::phone_take(Peer& p, int64_t now)
{
    bool took = false;
    LinkRead r;
    while (p.s->take_read(r)) {
        if (phone_ && p.port && phone_->reply(p.port.get(), r, now)) {
            took = true;
            continue;
        }
        if (p.gen == pull_gen_ || r.cancelled)
            pull_.reply(*p.s, r, now);
    }
    return took;
}

void LinkServer::phone_poll(int64_t now)
{
    if (!phone_)
        return;
    PhoneTagDone d;
    while (tag_job_ && tag_job_->take(d))
        app_.phone_tagged(d.path, d.read ? &d.tags : nullptr);
    uint32_t qrev = app_.link_phone_rev();
    if (qrev != phone_qrev_) {
        phone_qrev_ = qrev;
        phone_queue(app_.link_phone_paths());
        std::vector<std::string> kept = app_.link_phone_window();
        if (kept != phone_kept_) {
            phone_->keep(kept);
            tag_job_->keep(kept);
            phone_kept_ = std::move(kept);
        }
    }
    for (auto& p : peers_) {
        std::string address = phone_address(p->device);
        bool live = p->phone && p->hello && !p->refused && p->s->open() &&
                    p->s->app_bit(proto::feature::phoneFiles) && !address.empty();
        if (live && !p->port) {
            p->port = std::make_unique<PeerPort>(*p->s);
            phone_->attach(address, p->port.get(), now);
        } else if (!live && p->port) {
            phone_->detach(p->port.get(), now);
            p->port.reset();
        }
    }
    phone_->tick(now);
    if (phone_->img_flips() != img_seen_) {
        img_seen_ = phone_->img_flips();
        next_at_ = now;
        if (phone_->img_hold())
            for (auto& p : peers_)
                if (p->push && p->phone && p->s->app_bit(proto::feature::phoneFiles)) {
                    log_info("funeos: companion push %u aborted, phone imgHold\n", p->push);
                    p->s->abort_image(proto::val::ABORT_CODE::busy, now);
                    p->push = 0;
                }
    }
    for (size_t i = 0; i < page_waits_.size();) {
        if (phone_->img_hold() && now < page_waits_[i].until) {
            i++;
            continue;
        }
        PageWait w = std::move(page_waits_[i]);
        page_waits_.erase(page_waits_.begin() + (long)i);
        Peer* p = peer(w.gen);
        if (!p || !p->s->open())
            continue;
        page_now_ = true;
        library(*p, w.c, now);
        page_now_ = false;
    }
    for (const PageWait& w : page_waits_)
        if (next_at_ < 0 || w.until < next_at_)
            next_at_ = w.until;
    phone_art(now);
    bool more = false;
    for (auto& p : peers_)
        if (p->port) {
            tick(*p, now);
            more |= phone_take(*p, now);
        }
    int64_t t = more ? now : phone_->next_at();
    if (t >= 0 && (next_at_ < 0 || t < next_at_))
        next_at_ = t;
}

void LinkServer::refresh(int64_t now, bool settings_due, bool schema_due, bool web, LinkPages page)
{
    if (feature(proto::feature::settings)) {
        uint32_t pr = app_.link_prefs_rev();
        int64_t minute = app_.link_wall() / 60;
        bool stale = schema_at_ < 0 || now - schema_at_ >= 1000 || minute != schema_min_, any = false;
        web |= web_peer();
        for (int k = 0; k < kLinkRowSets; k++) {
            LinkPages pg = k < 2 ? LinkPages::None : LinkPages(k - 1);
            bool paged = pg != LinkPages::None;
            if ((k == 1 && !web) || (paged && pg != page && !pages_peer(pg)))
                continue;
            RowBuild& r = rows_[k];
            uint64_t pick = k == 1 ? app_.link_through() : 0;
            bool changed = !r.made || pr != r.prefs || pick != r.pick;
            r.made = true;
            r.prefs = pr;
            r.pick = pick;
            bool old = !paged && old_peer(k == 1);
            bool due = changed || schema_due || stale || (old && !r.legacy_on);
            any |= due;
            uint32_t gen = due || settings_due ? app_.link_gen(now) : r.gen;
            bool led = paged && app_.link_led_rows();
            if (changed || settings_due || led != r.led) {
                r.led = led;
                std::string text = app_.link_settings(now, k == 1, pg);
                if (settings_due || text != r.text || r.settings_rev == 0) {
                    r.text = text;
                    r.settings_rev++;
                }
            }
            if (due && (gen != r.gen || old != r.legacy_on)) {
                r.gen = gen;
                r.legacy_on = old;
                const LinkSchema& sc = app_.link_schema(now, old, k == 1, pg);
                if (sc.defs != r.defs || r.schema_rev == 0) {
                    r.defs = sc.defs;
                    std::string sig = pivot_sig(sc.rows);
                    if (sig != r.schema_sig || r.schema_rev == 0) {
                        r.schema_sig = std::move(sig);
                        r.schema = sc.rows;
                        r.schema_rev++;
                        size_t bytes = 0;
                        for (const LinkPivot& pv : r.schema)
                            for (const LinkWriter& w : pv.rows)
                                bytes += w.size();
                        log_info("funeos: companion settings set %d rev %u, schema %zu bytes, text %zu bytes\n", k,
                                 r.schema_rev, bytes, r.text.size());
                    }
                }
                std::string legacy = old ? pivot_sig(sc.legacy) : std::string();
                if (old && (legacy != r.legacy_sig || r.legacy_rev == 0)) {
                    r.legacy_sig = std::move(legacy);
                    r.legacy = sc.legacy;
                    r.legacy_rev++;
                }
                if (sc.live != r.live || r.live_rev == 0) {
                    r.live = sc.live;
                    r.live_rev++;
                }
            }
        }
        if (any) {
            schema_at_ = now;
            schema_min_ = minute;
        }
    }
    if (feature(proto::feature::eq)) {
        uint32_t er = app_.link_eq_rev(), lr = app_.link_eq_levels_rev();
        if (eq_fresh_ && er == eq_seen_ && lr == eq_levels_)
            return;
        bool names = !eq_fresh_ || er != eq_seen_;
        eq_fresh_ = true;
        eq_seen_ = er;
        eq_levels_ = lr;
        bool graphic = feature(proto::feature::eqGraphic);
        for (int o = 0; o < 4; o++) {
            std::string& sig = eq_sig_[o];
            if (names) {
                app_.link_eq_names(o, eq_[o]);
                sig.clear();
                for (const LinkEqName& n : eq_[o].names)
                    sig += '\n' + n.key + '\t' + n.name + (n.preset ? "\t1" : "");
                if (graphic) {
                    sig += "\ng";
                    for (const LinkEqName& n : eq_[o].graphic_names)
                        sig += '\n' + n.key + '\t' + n.name;
                }
                eq_names_[o] = sig.size();
            }
            sig.resize(eq_names_[o]);
            app_.link_eq_values(o, eq_[o]);
            sig += "\nk" + eq_[o].key + (eq_[o].on ? "\n1\n" : "\n0\n") + std::to_string(eq_[o].target) + '\t' +
                   eq_[o].headset + '\n';
            sig.append((const char*)eq_[o].ints.data().data(), eq_[o].ints.size());
            if (graphic) {
                sig += std::string("\n") + (eq_[o].graphic ? "g" : "p") + eq_[o].graphic_key + '\n';
                sig.append((const char*)eq_[o].gains.data().data(), eq_[o].gains.size());
            }
            sig += "\nt" + (eq_[o].has_total ? std::to_string(eq_[o].total10) : "") + '\t' + eq_[o].total_off +
                   "\np" + (eq_[o].has_peak ? std::to_string(eq_[o].peak10) : "") + "\no" + eq_[o].origin + "\na";
            sig.append(eq_[o].act.begin(), eq_[o].act.end());
        }
    }
}

void LinkServer::push_schema(Peer& p, const std::vector<LinkPivot>& pivots, uint32_t rev, int64_t now)
{
    namespace t = proto::tag::SCHEMA;
    size_t cap = (size_t)proto::maxPayload * proto::pageFillPct / 100;
    for (size_t pi = 0; pi < pivots.size(); pi++) {
        const std::vector<LinkWriter>& rows = pivots[pi].rows;
        auto page = [&](size_t at, size_t n) {
            LinkWriter w;
            w.str(t::pivot, pivots[pi].name).u32(t::offset, (uint32_t)at).u32(t::total, (uint32_t)rows.size());
            w.flag(t::more, at + n < rows.size());
            for (size_t i = at; i < at + n; i++)
                w.rec(t::row, rows[i]);
            w.u32(t::rev, rev).u8(t::pivotIndex, (uint8_t)pi).u8(t::pivotCount, (uint8_t)pivots.size());
            p.s->push(proto::msg::SCHEMA, w, now);
        };
        size_t fixed = pivots[pi].name.size() + 48, at = 0, used = 0, n = 0;
        for (size_t i = 0; i < rows.size(); i++) {
            if (n > 0 && fixed + used + 3 + rows[i].size() > cap) {
                page(at, n);
                at = i;
                used = n = 0;
            }
            used += 3 + rows[i].size();
            n++;
        }
        page(at, n);
    }
}

void LinkServer::push_eq(Peer& p, int o, int64_t now)
{
    namespace t = proto::tag::EQ;
    namespace e = proto::tag::EqName;
    const LinkEq& q = eq_[o];
    bool graphic = feature(proto::feature::eqGraphic);
    size_t cap = (size_t)proto::maxPayload * proto::pageFillPct / 100;
    size_t fixed = q.key.size() + q.ints.size() + 48 + (slots(p) ? hello_.eq_slots[(size_t)o].key.size() : 0) +
                   (graphic ? q.graphic_key.size() + q.gains.size() + 32 : 0) + q.origin.size() +
                   q.total_off.size() + (4 + q.act.size()) * proto::tlvHeaderBytes + 8 + q.act.size();
    auto name = [&](LinkWriter& w, uint8_t tag, const LinkEqName& x) {
        LinkWriter n;
        n.str(e::key, x.key).str(e::name, x.name);
        if (x.preset)
            n.flag(e::preset, true);
        w.rec(tag, n);
    };
    auto head = [&](LinkWriter& w) {
        if (slots(p))
            w.str(t::slot, hello_.eq_slots[(size_t)o].key);
        else
            w.u8(t::output, (uint8_t)o);
        bool shown = eq_slots(p) > 2 || q.on;
        w.str(t::key, shown ? q.key : "off");
        if (eq_slots(p) > 2) {
            w.flag(t::on, q.on).u32(t::target, q.target);
            if (!q.headset.empty())
                w.str(t::headset, q.headset);
        }
        if (p.cls == LinkClass::web)
            w.i32(t::gainMin10, kEqGainMin10).i32(t::gainMax10, kEqGainMax10);
        if (!q.origin.empty())
            w.str(t::origin, q.origin);
        if (q.has_total)
            w.i32(t::total10, q.total10);
        if (!q.total_off.empty())
            w.str(t::totalOff, q.total_off);
        if (q.has_peak)
            w.i32(t::peak10, q.peak10);
        for (uint8_t a : q.act)
            w.u8(t::act, a);
    };
    auto tail = [&](LinkWriter& w, uint32_t offset, bool more) {
        w.rec(t::ints, q.ints).u32(t::offset, offset).u32(t::total, (uint32_t)q.names.size()).flag(t::more, more);
        if (!graphic)
            return;
        w.u8(t::mode, q.graphic ? proto::val::EQ_MODE::graphic : proto::val::EQ_MODE::parametric)
            .str(t::graphicKey, eq_slots(p) > 2 || q.on ? q.graphic_key : "off");
        if (q.gains.size())
            w.rec(t::gains, q.gains);
    };
    EqPush& ep = p.eq_push[o];
    size_t split = eq_names_[o];
    if (ep.names.empty() && p.eq_names[o].size() == split && eq_sig_[o].compare(0, split, p.eq_names[o]) == 0) {
        LinkWriter w;
        head(w);
        tail(w, (uint32_t)q.names.size(), false);
        if (graphic)
            w.u32(t::graphicOffset, (uint32_t)q.graphic_names.size())
                .u32(t::graphicTotal, (uint32_t)q.graphic_names.size());
        if (p.s->push(proto::msg::EQ, w, now))
            p.eq[o] = eq_sig_[o];
        return;
    }
    if (ep.names.size() != split || eq_sig_[o].compare(0, split, ep.names) != 0) {
        p.eq_names[o].clear();
        ep = EqPush();
        ep.names = eq_sig_[o].substr(0, split);
    }
    bool first = true;
    auto paced = [&] {
        if (first || p.s->queued() <= kLinkQueueBytes / 8) {
            first = false;
            return true;
        }
        if (next_at_ < 0 || now + 50 < next_at_)
            next_at_ = now + 50;
        return false;
    };
    auto run = [&](const std::vector<LinkEqName>& names, const std::function<void(size_t, size_t)>& page) {
        size_t at = ep.at, used = 0;
        for (size_t i = at; i < names.size(); i++) {
            size_t sz = 9 + names[i].key.size() + names[i].name.size() + (names[i].preset ? 4 : 0);
            if (i > at && fixed + used + sz > cap) {
                if (!paced()) {
                    ep.at = at;
                    return false;
                }
                page(at, i);
                at = i;
                used = 0;
            }
            used += sz;
        }
        if (!paced()) {
            ep.at = at;
            return false;
        }
        page(at, names.size());
        ep.at = 0;
        return true;
    };
    auto parametric = [&](size_t from, size_t to) {
        LinkWriter w;
        head(w);
        for (size_t i = from; i < to; i++)
            name(w, t::profile, q.names[i]);
        tail(w, (uint32_t)from, to < q.names.size() || graphic);
        if (!p.s->push(proto::msg::EQ, w, now))
            ep.lost = true;
    };
    auto graphics = [&](size_t from, size_t to) {
        LinkWriter w;
        head(w);
        tail(w, (uint32_t)q.names.size(), to < q.graphic_names.size());
        for (size_t i = from; i < to; i++)
            name(w, t::graphicName, q.graphic_names[i]);
        w.u32(t::graphicOffset, (uint32_t)from).u32(t::graphicTotal, (uint32_t)q.graphic_names.size());
        if (!p.s->push(proto::msg::EQ, w, now))
            ep.lost = true;
    };
    if (!ep.graphic && !run(q.names, parametric))
        return;
    ep.graphic = true;
    if (graphic && !run(q.graphic_names, graphics))
        return;
    if (!ep.lost) {
        p.eq[o] = eq_sig_[o];
        p.eq_names[o] = std::move(ep.names);
    }
    ep = EqPush();
}

bool LinkServer::slots(const Peer& p) const
{
    return feature(proto::feature::eqSlots) && p.s->app_bit(proto::feature::eqSlots) &&
           hello_.eq_slots.size() >= (size_t)kEqOutputs;
}

int LinkServer::eq_slots(const Peer& p) const
{
    bool stages = slots(p) && feature(proto::feature::eqStages) && p.s->app_bit(proto::feature::eqStages) &&
                  hello_.eq_slots.size() >= (size_t)kEqSlots;
    return stages ? kEqSlots : kEqOutputs;
}

int LinkServer::eq_out(const Peer& p, const LinkBody& b) const
{
    if (!slots(p)) {
        if (b.has("slot"))
            return -1;
        if (!b.has("output"))
            return -2;
        return b.u("output") < (uint64_t)kEqOutputs ? (int)b.u("output") : -1;
    }
    if (b.has("output"))
        return -1;
    if (!b.has("slot"))
        return -2;
    for (size_t i = 0; i < hello_.eq_slots.size() && i < (size_t)eq_slots(p); i++)
        if (hello_.eq_slots[i].key == b.str("slot"))
            return (int)i;
    return -1;
}

void LinkServer::settings(Peer& p, int64_t now)
{
    if (settings_push(p, now) && !ticking_ && p.s->open())
        tick(p, now);
}

bool LinkServer::settings_push(Peer& p, int64_t now)
{
    bool sent = false;
    if (feature(proto::feature::settings)) {
        RowBuild& r = rows(p);
        bool live = live_rows(p);
        if (!live && !r.legacy_on)
            refresh(now, false, false);
        bool with = p.live_rev == 0 || p.sent_at == now || p.settings != r.settings_rev || !quiet(p) ||
                    (p.asked_at >= 0 && now - p.asked_at < kLinkAskedMs);
        if (live && p.live_rev != r.live_rev && with) {
            LinkWriter w;
            w.u32(proto::tag::LIVE::rev, r.live_rev).str(proto::tag::LIVE::text, r.live);
            p.s->push(proto::msg::LIVE, w, now);
            p.live_rev = r.live_rev;
            sent = true;
        }
        uint32_t rev = live ? r.schema_rev : r.legacy_rev;
        if (p.schema != rev) {
            push_schema(p, live ? r.schema : r.legacy, rev, now);
            p.schema = rev;
            sent = true;
        }
        if (p.settings != r.settings_rev) {
            LinkWriter w;
            w.u32(proto::tag::SETTINGS::rev, r.settings_rev).str(proto::tag::SETTINGS::text, r.text);
            p.s->push(proto::msg::SETTINGS, w, now);
            p.settings = r.settings_rev;
            sent = true;
        }
    }
    if (feature(proto::feature::eq))
        for (int o = 0; o < eq_slots(p); o++)
            if (p.eq[o] != eq_sig_[o]) {
                if (p.s->queued() > kLinkQueueBytes / 8) {
                    if (next_at_ < 0 || now + 50 < next_at_)
                        next_at_ = now + 50;
                    break;
                }
                push_eq(p, o, now);
                sent = true;
            }
    return sent;
}

void LinkServer::settings_first()
{
    int64_t now = clock_().mono;
    for (RowBuild& r : rows_)
        r.made = false;
    refresh(now, false, false);
    for (auto& p : peers_)
        if (p->hello && !p->refused && p->s->open() && !p->s->web_pending()) {
            settings_push(*p, now);
            p->s->keep_last(proto::msg::SETTINGS);
        }
}

void LinkServer::settings_command(Peer& p, LinkCommand& c, int64_t now)
{
    namespace m = proto::msg;
    const char* name = c.type == m::SET     ? "SET"
                       : c.type == m::DRAFT  ? "DRAFT"
                       : c.type == m::EQ_SET ? "EQ_SET"
                                             : "EQ_PRESET";
    std::vector<std::string> kept, refused;
    std::string key;
    bool pending = false;
    bool sleep_end = c.body.has("sleepEnd") && c.body.u("kind", 255) == proto::val::DRAFT_KIND::sleep;
    uint8_t code = proto::err::refused;
    LinkResult res;
    uint64_t made = 0;
    bool web = p.cls == LinkClass::web;
    LogBy by = link_by(p.cls);
    app_.eq_store().set_by(by);
    if (!p.refused && c.type == m::SET)
        code = c.body.has("text") ? app_.link_set(c.body.str("text"), kept, refused, now, web, row_pages(p), by)
                                  : (uint8_t)proto::err::badValue;
    else if (!p.refused && c.type == m::DRAFT)
        code = sleep_end && !books_bit(p) ? (uint8_t)proto::err::refused : app_.link_draft(c.body, pending, now, web);
    else if (!p.refused && (c.type == m::EQ_SET || c.type == m::EQ_PRESET) && eq_out(p, c.body) >= 0 &&
             eq_slots(p) > 2 && c.body.has("target") && c.body.u("target") != app_.link_eq_target(eq_out(p, c.body)))
        code = proto::err::staleRev;
    else if (!p.refused && c.type == m::EQ_SET)
        code = app_.link_eq_set(c.body, eq_out(p, c.body), now, eq_slots(p) > 2);
    else if (!p.refused && c.type == m::EQ_PRESET &&
             c.body.u("op", UINT64_MAX) == proto::val::EQ_PRESET_OP::exportPreset &&
             std::any_of(eq_exports_.begin(), eq_exports_.end(), [&](const EqExportWait& w) { return w.gen == p.gen; }))
        code = proto::err::busy;
    else if (!p.refused) {
        res = app_.link_eq_preset(c.body, eq_out(p, c.body), key, made, now);
        code = res.code;
    }
    if (code == proto::err::refused && c.type == m::SET && !p.refused && app_.overlay_refusals())
        res.text = kLinkSwitchHeld;
    app_.eq_store().set_by(LogBy::Unit);
    refresh(now, false, c.type == m::DRAFT);
    if (!code && c.type == m::EQ_SET)
        push_eq(p, eq_out(p, c.body), now);
    settings(p, now);
    if (pending)
        draft_wait_ = true;
    log_info("funeos: companion %s seq %u, %s\n", name, c.seq, code ? "refused" : pending || made ? "pending" : "ok");
    if (code && res.text == kCardUnavailable) {
        fail_card(p, c, now);
        return;
    }
    if (code) {
        p.s->fail(c, code, res.text ? res.text : link_err_text(code), now, refused, res.detail);
        return;
    }
    if (made) {
        EqExportWait e;
        e.gen = p.gen;
        e.seq = made;
        e.c.type = c.type;
        e.c.flags = c.flags;
        e.c.seq = c.seq;
        eq_exports_.push_back(std::move(e));
        c.deferred = true;
        return;
    }
    LinkWriter w;
    if (c.type == m::SET) {
        w.u32(proto::tag::SET_reply::rev, rows(p).settings_rev);
        for (const std::string& k : kept)
            w.str(proto::tag::SET_reply::kept, k);
        for (const std::string& k : refused)
            w.str(proto::tag::SET_reply::refused, k);
    } else if (c.type == m::DRAFT) {
        w.u8(proto::tag::DRAFT_reply::status,
             pending ? proto::val::DRAFT_STATUS::pending : proto::val::DRAFT_STATUS::done);
    } else if (!key.empty()) {
        w.str(proto::tag::EQ_PRESET_reply::key, key);
    }
    p.s->reply(c, w, now);
}

void LinkServer::eq_exported(const PersistMade& m, int64_t now)
{
    auto it =
        std::find_if(eq_exports_.begin(), eq_exports_.end(), [&](const EqExportWait& w) { return w.seq == m.seq; });
    if (it == eq_exports_.end())
        return;
    EqExportWait w = std::move(*it);
    eq_exports_.erase(it);
    Peer* p = peer(w.gen);
    LinkWriter r;
    r.str(proto::tag::EQ_PRESET_reply::file, "EQ/" + m.name);
    if (!p) {
        uint8_t code = m.err == EROFS    ? proto::err::readOnly
                       : m.err == ENOSPC ? proto::err::noSpace
                                         : proto::err::noCard;
        cmd_done(w.gen, w.c, m.err != 0, m.err ? link_error_body(code, link_err_text(code)) : r.data());
        return;
    }
    log_info("funeos: companion EQ_PRESET seq %u, export %s, err %d\n", w.c.seq, m.name.c_str(), m.err);
    if (!m.err) {
        p->s->reply(w.c, r, now);
    } else if (m.err == EROFS) {
        p->s->fail(w.c, proto::err::readOnly, "card read only", now, {}, "check it on a computer");
    } else if (m.err == ENOSPC) {
        p->s->fail(w.c, proto::err::noSpace, "card full", now);
    } else {
        fail_card(*p, w.c, now);
    }
    tick(*p, now);
}

namespace {

const char* err_text(uint8_t code)
{
    for (const proto::Code& e : proto::kErrs)
        if (e.value == code)
            return e.name;
    return "error";
}

constexpr uint8_t kReplied = 255;

LinkResult lists_result(uint8_t code) { return LinkResult(code, code == proto::err::off ? kLinkListsOff : nullptr); }

bool list_view(uint8_t view)
{
    return view == proto::val::VIEW::playlists || view == proto::val::VIEW::favorites ||
           view == proto::val::VIEW::through || view == proto::val::VIEW::disliked;
}

bool edit_view(uint8_t view, const std::string& parent)
{
    namespace v = proto::val::VIEW;
    return view == v::artistAlbums || view == v::artistSongs || view == v::albumTracks || view == v::genreAlbums ||
           ((view == v::folders || view == v::genres || view == v::folderTracks) && !parent.empty());
}

bool paged_view(uint8_t view)
{
    namespace v = proto::val::VIEW;
    return view == v::genreAlbums || view == v::folderTracks || view == v::books;
}

bool web_view(bool web, uint8_t view)
{
    namespace v = proto::val::VIEW;
    return web && paged_view(view);
}

bool whole_view(uint8_t view, const std::string& parent)
{
    namespace v = proto::val::VIEW;
    return view == v::artistAlbums || view == v::artistSongs || view == v::albumTracks || view == v::favorites ||
           (view == v::playlists && !parent.empty());
}

}

bool LinkServer::library(Peer& p, LinkCommand& c, int64_t now)
{
    namespace m = proto::msg;
    const char* name = c.type == m::LIB_GET      ? "LIB_GET"
                       : c.type == m::PLAY       ? "PLAY"
                       : c.type == m::QUEUE_OP   ? "QUEUE_OP"
                       : c.type == m::ACTION     ? "ACTION"
                       : c.type == m::LIB_DELETE ? "LIB_DELETE"
                       : c.type == m::QP_GET     ? "QP_GET"
                       : c.type == m::QP_PIN     ? "QP_PIN"
                       : c.type == m::PL_EDIT    ? "PL_EDIT"
                       : c.type == m::TRACK_INFO ? "TRACK_INFO"
                       : c.type == m::LIB_INDEX  ? "LIB_INDEX"
                                                 : nullptr;
    if (!name)
        return false;
    uint64_t qcmd = c.body.u("cmd", 255);
    bool page = c.type == m::LIB_GET || c.type == m::LIB_INDEX ||
                (c.type == m::QUEUE_OP && qcmd == proto::val::QUEUE_CMD::page);
    if (page && !page_now_ && c.want() && !p.refused && phone_ && phone_->img_hold()) {
        c.deferred = true;
        page_waits_.push_back({p.gen, c, now + kLinkPageWaitMs});
        return true;
    }
    bool waited = c.deferred;
    bool qp = c.type == m::QP_GET || c.type == m::QP_PIN;
    bool pl = c.type == m::PL_EDIT, info = c.type == m::TRACK_INFO, idx = c.type == m::LIB_INDEX;
    bool drop = pl && lists_on_ && c.body.has("op") && c.body.u("op") == proto::val::PL_OP::drop;
    bool card_cmd = c.type == m::PLAY || c.type == m::ACTION || c.type == m::LIB_DELETE || c.type == m::QP_PIN || pl ||
                    (c.type == m::QUEUE_OP && qcmd != proto::val::QUEUE_CMD::page);
    bool area = pl && list_area(c.body.u("op"), c.body.str("source"), c.body.u("favorites") != 0);
    bool web = p.cls == LinkClass::web;
    bool heart = ((c.type == m::LIB_GET || idx) && c.body.u("view", 255) == proto::val::VIEW::disliked) ||
                 (c.type == m::ACTION && qcmd == proto::val::ACTION_CMD::heart);
#if FD_WEB
    if (web && cards_ && !p.refused && (c.type == m::LIB_DELETE || (drop && pl_bit(p))))
        return web_trash(p, c, now);
#endif
    LinkResult r, token;
    if (c.type == m::LIB_DELETE && !p.refused)
        token = web ? LinkResult(proto::err::refused, kLinkNoTrash) : bind_check(p, "LIB_DELETE", p.token_said_del);
    if (drop && !p.refused && pl_bit(p))
        token = web                 ? LinkResult(proto::err::refused, kLinkNoTrash)
                : lib_delete_bit(p) ? bind_check(p, "PL_EDIT", p.token_said_pl)
                                    : LinkResult(proto::err::refused, "not allowed");
    if ((qp && !qp_bit(p)) || (pl && !pl_bit(p)) || (info && !info_bit(p)) || (idx && !pages_bit(p)) ||
        (heart && !heart_bit(p)))
        r = LinkResult(proto::err::unknown);
    else if (p.refused)
        r = LinkResult(proto::err::refused);
    else if (token.code)
        r = token;
    else if (c.type == m::LIB_DELETE && del_wait_)
        r = LinkResult(proto::err::busy, "delete waiting");
    else if (card_cmd && !area && (c.type == m::PLAY ? play_cause() : songs_cause()))
        r = LinkResult(proto::err::busy, kCardUnavailable);
    else if (c.type == m::LIB_GET)
        r = lists_result(lib_get(p, c, now));
    else if (idx)
        r = lib_index(p, c, now);
    else if (c.type == m::QP_GET)
        r = LinkResult(qp_get(p, c, now));
    else if (c.type == m::QP_PIN)
        r = qp_pin(p, c, now);
    else if (pl)
        r = pl_edit(p, c, now);
    else if (info)
        r = track_info(p, c, now);
    else if (c.type == m::LIB_DELETE)
        r = lib_delete(p, c);
    else if (c.type == m::PLAY)
        r = play(p, c, now);
    else if (c.type == m::QUEUE_OP && c.body.u("cmd", 255) == proto::val::QUEUE_CMD::page)
        r = LinkResult(queue_page(p, c, now));
    else if (c.type == m::QUEUE_OP && (c.body.u("cmd", 255) == proto::val::QUEUE_CMD::add ||
                                       c.body.u("cmd", 255) == proto::val::QUEUE_CMD::playNext))
        r = queue_add(p, c, now);
    else if (c.type == m::QUEUE_OP && c.body.u("cmd", 255) == proto::val::QUEUE_CMD::playAt && app_.receiver_sole())
        r = LinkResult(proto::err::refused, kLinkReceiver);
    else if (c.type == m::QUEUE_OP && c.body.u("cmd", 255) == proto::val::QUEUE_CMD::playAt && app_.dac_held())
        r = LinkResult(proto::err::refused, kLinkUsbDac);
    else if (c.type == m::QUEUE_OP && c.body.u("cmd", 255) == proto::val::QUEUE_CMD::playAt)
        r = play_at(p, c, now);
    else if (c.type == m::QUEUE_OP) {
        uint32_t added;
        r = app_.link_queue(c, nullptr, added, now);
    } else if (c.body.has("service") || c.body.has("serviceKey"))
        r = svc_favorite(p, c, now);
    else
        r = app_.link_action(c, now, link_by(p.cls));
    bool replied = r.code == kReplied;
    if (replied)
        r.code = 0;
    const char* text = r.text ? r.text : err_text(r.code);
    if (r.text == kLinkReceiver || r.text == kLinkUsbDac)
        printf("funeos: companion %s refused, %s\n", name, r.text);
    else
        log_info("funeos: companion %s seq %u, %s\n", name, c.seq,
                 r.code ? text : c.deferred && !waited ? "pending" : "ok");
    if (replied)
        return true;
    if (!r.code)
        p.s->reply(c, LinkWriter(), now);
    else if (r.text == kCardUnavailable)
        fail_card(p, c, now);
    else
        p.s->fail(c, r.code, text, now, {}, r.detail);
    return true;
}

uint8_t LinkServer::source(const LinkCommand& c, std::vector<uint32_t>& tracks, std::string& origin, bool songs,
                           bool edit, bool play, bool keyed, bool web, std::vector<uint8_t>* kept)
{
    namespace v = proto::val::VIEW;
    origin.clear();
    seen_.clear();
    LinkLib lib = app_.link_lib();
    if (!lib.snap)
        return proto::err::noLibrary;
    std::vector<const LinkField*> ids = c.body.all("track");
    if (!ids.empty()) {
        if (ids.size() > (size_t)proto::playMaxTracks)
            return proto::err::tooBig;
        std::vector<uint64_t> want;
        for (const LinkField* f : ids)
            want.push_back(f->u);
        tracks = link_tracks(*lib.snap, want);
        if (kept) {
            kept->resize(tracks.size());
            for (size_t i = 0; i < tracks.size(); i++)
                (*kept)[i] = tracks[i] != kNone;
        } else if (std::find(tracks.begin(), tracks.end(), kNone) != tracks.end()) {
            return proto::err::staleRev;
        }
        auto first = std::find_if(tracks.begin(), tracks.end(), [](uint32_t t) { return t != kNone; });
        uint32_t al = first == tracks.end() ? kNone : lib.snap->track(*first).album;
        bool book = play && al < lib.snap->albums() && lib.snap->book_album(al);
        for (uint32_t t : tracks)
            book = book && (t == kNone || lib.snap->track(t).album == al);
        if (book)
            origin = book_origin(album_key(*lib.snap, al));
        return 0;
    }
    if (!c.body.has("view"))
        return proto::err::badValue;
    uint8_t view = (uint8_t)c.body.u("view");
    std::string parent = c.body.str("parent");
    if ((view == v::artistSongs && !songs) || (paged_view(view) && !keyed && !web_view(web, view)) ||
        view == v::through || view == v::books || view == v::disliked)
        return proto::err::badValue;
    if (edit && !edit_view(view, parent))
        return proto::err::badValue;
    if (view == v::playlists && !lists_on_)
        return proto::err::off;
    if (uint8_t e = rev_code(c.body, list_view(view), true, web))
        return e;
    LinkView lv;
    if (uint8_t e = lv.open(lib, view, parent, keyed))
        return e;
    tracks = lv.tracks();
    if (view == v::favorites && app_.link_favorites_wait()) {
        app_.link_favorites_finish();
        LinkLib whole = app_.link_lib();
        LinkView all;
        if (uint8_t e = all.open(whole, view, parent, keyed))
            return e;
        seen_ = std::exchange(tracks, all.tracks());
    }
    if (view == proto::val::VIEW::favorites)
        origin = kFavoritesFile;
    else if (view == proto::val::VIEW::playlists)
        origin = parent;
    else if (view == proto::val::VIEW::songs)
        origin = kLibraryOrigin;
    else if (play && lv.book() != kNone)
        origin = book_origin(album_key(*lib.snap, lv.book()));
    return 0;
}

LinkResult LinkServer::phone_rows(const Peer& p, const LinkCommand& c, bool replace, std::vector<uint32_t>& rows)
{
    if (!phone_bit(p) || c.body.has("view") || c.body.has("track"))
        return LinkResult(proto::err::badValue);
    if (!p.stage.complete() || p.stage.list() != c.body.u("phoneList"))
        return LinkResult(proto::err::staleRev);
    if (app_.headset_out() && !app_.phone_jack())
        return LinkResult(proto::err::refused, kLinkHeadset);
    std::vector<std::string> mime = phone_mime();
    for (const PhoneItem& it : p.stage.items()) {
        bool depth = it.mime == "audio/flac" || it.mime == "audio/wav" || it.mime == "audio/mp4";
        if (std::find(mime.begin(), mime.end(), it.mime) == mime.end() || it.rate > kPhoneMaxRate ||
            (depth && it.bits > kPhoneMaxBits))
            return LinkResult(proto::err::refused, kLinkPhoneFormat);
    }
    std::string address = phone_address(p.device);
    if (address.empty())
        return LinkResult(proto::err::badValue);
    return LinkResult(app_.link_phone_rows(address, p.stage.items(), replace, rows));
}

LinkResult LinkServer::phone_play(const Peer& p, LinkCommand& c, int64_t now)
{
    if (p.stage.complete() && c.body.u("start") >= p.stage.items().size())
        return LinkResult(proto::err::badValue);
    if (app_.link_play_busy() || app_.link_card_off())
        return LinkResult(proto::err::busy, kCardUnavailable);
    PlayReq r;
    LinkResult res = phone_rows(p, c, true, r.tracks);
    if (res.code)
        return res;
    r.start = (uint32_t)c.body.u("start");
    r.intent = c.body.u("shuffle") != 0 ? PlayIntent::Shuffle : PlayIntent::InOrder;
    r.keep_shuffle = p.s->app_minor() < kLinkPlayOrderMinor;
    uint32_t gen = 0;
    res = app_.link_play(std::move(r), now, &gen);
    if (!res.code) {
        app_.link_phone_keep(phone_address(p.device), p.stage.items(), true);
        phone_paths_.clear();
        phone_queue(app_.link_phone_paths());
    }
    return play_hold(p, c, gen, 0, res);
}

LinkResult LinkServer::phone_add(Peer& p, const LinkCommand& c, int64_t now)
{
    namespace t = proto::tag::QUEUE_OP_reply;
    namespace q = proto::val::QUEUE_CMD;
    if (app_.link_card_busy())
        return LinkResult(proto::err::busy, kCardUnavailable);
    if (c.body.u("cmd", 255) != q::add &&
        (!c.body.has("rev") || c.body.u("rev") != app_.link_sig(now, card_cause()).queue_rev))
        return LinkResult(proto::err::staleRev);
    std::vector<uint32_t> rows;
    LinkResult res = phone_rows(p, c, false, rows);
    if (res.code)
        return res;
    uint32_t added = 0;
    res = app_.link_queue(c, &rows, added, now);
    if (res.code)
        return res;
    app_.link_phone_keep(phone_address(p.device), p.stage.items(), false);
    phone_paths_.clear();
    phone_queue(app_.link_phone_paths());
    LinkWriter w;
    w.u32(t::added, added).u32(t::rev, app_.link_sig(now, card_cause()).queue_rev);
    p.s->reply(c, w, now);
    return LinkResult(kReplied);
}

LinkResult LinkServer::queue_add(Peer& p, const LinkCommand& c, int64_t now)
{
    namespace t = proto::tag::QUEUE_OP_reply;
    if (c.body.has("phoneList"))
        return phone_add(p, c, now);
    std::vector<uint32_t> tracks;
    std::string origin;
    bool from = c.body.has("track") || c.body.has("view");
    if (from)
        if (uint8_t e = source(c, tracks, origin, songs_bit(p), false, false, pages_bit(p), p.cls == LinkClass::web))
            return lists_result(e);
    uint32_t added = 0;
    LinkResult r = app_.link_queue(c, from ? &tracks : nullptr, added, now, origin);
    if (r.code)
        return r;
    LinkWriter w;
    if (from)
        w.u32(t::added, added);
    w.u32(t::rev, app_.link_sig(now, card_cause()).queue_rev);
    p.s->reply(c, w, now);
    return LinkResult(kReplied);
}

bool LinkServer::pages(Peer& p, uint8_t type, const LinkWriter& head, const uint8_t tags[4], uint32_t& at,
                       uint32_t end, uint32_t total, const std::function<void(uint32_t, LinkWriter&)>& rec, int64_t now,
                       uint8_t first_tag, const std::vector<LinkWriter>* first_recs)
{
    const size_t fill = (size_t)proto::maxPayload * proto::pageFillPct / 100;
    const size_t fixed = head.size() + 3 * proto::tlvHeaderBytes + 9;
    size_t extra = 0;
    if (first_recs)
        for (const LinkWriter& w : *first_recs)
            extra += proto::tlvHeaderBytes + w.size();
    bool first = true;
    do {
        if (!first && p.s->queued() > kLinkQueueBytes / 2)
            return true;
        std::vector<LinkWriter> recs;
        size_t used = fixed + (first ? extra : 0);
        while (at + recs.size() < end) {
            LinkWriter w;
            rec(at + (uint32_t)recs.size(), w);
            size_t n = proto::tlvHeaderBytes + w.size();
            if (!recs.empty() && used + n > fill)
                break;
            used += n;
            recs.push_back(std::move(w));
        }
        if (p.s->queued() + used + proto::headerBytes > kLinkQueueBytes)
            return false;
        uint32_t n = (uint32_t)recs.size();
        LinkWriter body = head;
        if (first && first_recs)
            for (const LinkWriter& w : *first_recs)
                body.rec(first_tag, w);
        body.u32(tags[0], at).u32(tags[1], total).flag(tags[2], at + n < total);
        for (const LinkWriter& w : recs)
            body.rec(tags[3], w);
        if (!p.s->push(type, body, now))
            return false;
        at += n;
        first = false;
    } while (at < end);
    return true;
}

uint8_t LinkServer::lib_get(Peer& p, const LinkCommand& c, int64_t now)
{
    namespace t = proto::tag::LIB;
    namespace r = proto::tag::LibRow;
    if (!c.body.has("view"))
        return proto::err::badValue;
    uint8_t view = (uint8_t)c.body.u("view");
    bool keyed = pages_bit(p), web = p.cls == LinkClass::web;
    if ((view == proto::val::VIEW::artistSongs && !songs_bit(p)) ||
        (paged_view(view) && !keyed && !web_view(web, view)) || (view == proto::val::VIEW::through && !web) ||
        (view == proto::val::VIEW::books && !books_bit(p)))
        return proto::err::badValue;
    if (view == proto::val::VIEW::playlists && !lists_on_)
        return proto::err::off;
    if (uint8_t e = rev_code(c.body, list_view(view), false, web))
        return e;
    uint32_t rev = lib_rev(web);
    LinkLib lib = app_.link_lib();
    if (!lib.snap || (keyed && !lib.keys))
        return proto::err::noLibrary;
    std::string parent = c.body.str("parent");
    std::shared_ptr<const std::vector<uint32_t>> newest;
#if FD_WEB
    if (web && view == proto::val::VIEW::albumsAdded) {
        newest = web_newest(*lib.snap);
        if (!newest)
            return proto::err::busy;
    }
#endif
    LinkView v;
    if (uint8_t e = v.open(lib, view, parent, keyed, newest.get()))
        return e;
    uint64_t offset = c.body.u("offset");
    if (offset > v.total())
        return proto::err::badValue;
    uint64_t count = c.body.has("count") ? c.body.u("count") : v.total();
    uint32_t end = (uint32_t)std::min<uint64_t>(v.total(), offset + count);
    LinkWriter head;
    head.u32(t::libRev, rev).u8(t::view, view).str(t::parent, parent).u32(t::snapRev, snap_rev_);
    const uint8_t tags[4] = {t::offset, t::total, t::more, t::row};
    std::vector<LinkWriter> sects;
    namespace vw = proto::val::VIEW;
    bool sectioned = view == vw::artists || view == vw::albums || view == vw::songs || view == vw::folders ||
                     view == vw::searchArtists || view == vw::searchAlbums || view == vw::searchSongs;
    std::vector<LinkSection> runs;
    if (sect_bit(p) && offset == 0 && sectioned && v.total() > 0) {
        if (!v.sections(runs))
            log_info("funeos: companion LIB view %u has more than %d sections, none sent\n", view, kSectionCount);
        else
            for (const LinkSection& s : runs) {
                LinkWriter w;
                w.str(proto::tag::LibSection::letter, section_letter(s.letter))
                    .u32(proto::tag::LibSection::rows, s.rows);
                sects.push_back(std::move(w));
            }
    }
    LinkRow row;
    uint32_t at = (uint32_t)offset;
    bool artists = track_artist(p);
    bool ids = art_bit(p);
    bool albums = songs_bit(p) && view != proto::val::VIEW::albumTracks;
    bool lists = pl_bit(p) && view == proto::val::VIEW::playlists && parent.empty();
    bool del = lib_delete_bit(p) && lib.album_span && lib.album_deletable;
    bool years = (keyed || web) && (view == vw::albums || view == vw::artistAlbums || view == vw::searchAlbums ||
                                    view == vw::genreAlbums || view == vw::albumsAdded);
    bool times = (keyed && view == vw::albumTracks) || view == vw::books;
    std::shared_ptr<const std::vector<int64_t>> added;
#if FD_WEB
    if (web)
        added = web_added(*lib.snap);
#endif
    if (del) {
        std::vector<uint32_t> albums;
        for (uint32_t i = at; i < end; i++)
            if (v.album_at(i) != kNone)
                albums.push_back(v.album_at(i));
        if (!albums.empty())
            lib.album_span(albums);
    }
    bool ok = pages(p, proto::msg::LIB, head, tags, at, end, v.total(), [&](uint32_t i, LinkWriter& w) {
        v.row(i, row);
        w.str(r::name, row.name).u32(r::count, row.count);
        if (row.has_first)
            w.u64(r::first, row.first);
        w.str(r::key, row.key);
        if (!row.mbid.empty())
            w.str(r::mbid, row.mbid);
        if (!row.artist.empty())
            w.str(r::artist, row.artist);
        else if (artists && !row.track_artist.empty())
            w.str(r::artist, row.track_artist);
        if (ids && row.track == kNone && v.album_at(i) != kNone &&
            (row.has_art || app_.link_stored_art(lib.snap.get(), v.album_at(i), row.art)))
            w.u64(r::art, row.art);
        if (del && v.album_at(i) != kNone && !lib.album_deletable(v.album_at(i)))
            w.flag(r::noDelete, true);
        if (albums && row.has_album)
            w.str(r::album, row.album).str(r::albumKey, row.album_key).str(r::albumArtist, row.album_artist);
        if (lists && writable_list(row.key))
            w.flag(r::writable, true);
        if (row.dur_ms && (times || (web && row.track != kNone)))
            w.u32(r::durationMs, row.dur_ms);
        if (row.has_spot && (web || view == vw::books))
            w.u32(r::spotMs, row.spot_ms);
        if (keyed && !web && view == vw::albumTracks && row.track != kNone) {
            const LibTrack& tr = lib.snap->track(row.track);
            if (tr.track_no && !lib.snap->book_album(tr.album))
                w.u16(r::trackNo, tr.track_no);
        }
        if (web && row.track != kNone) {
            const LibTrack& tr = lib.snap->track(row.track);
            w.u8(r::codec, tr.codec);
            if (tr.kind)
                w.flag(r::book, true);
            else if (tr.track_no)
                w.u16(r::trackNo, tr.track_no);
            if (tr.genre)
                w.str(r::genre, play_text(lib.snap->str(tr.genre)));
        }
        if (web && row.track == kNone && v.album_at(i) != kNone) {
            const LibAlbum& ab = lib.snap->album(v.album_at(i));
            uint8_t codec = 0;
            bool same = ab.count > 0;
            for (uint32_t k = 0; same && k < ab.count; k++) {
                uint8_t tc = lib.snap->track(lib.snap->album_track(ab.first + k)).codec;
                same = k == 0 || tc == codec;
                codec = tc;
            }
            if (same)
                w.u8(r::codec, codec);
        }
        if (years && row.year)
            w.u16(r::year, row.year);
        uint32_t al = added ? v.album_at(i) : kNone;
        if (added && al < added->size() && (*added)[al] != INT64_MIN)
            w.i64(r::added, (*added)[al]);
        if (keyed && row.track != kNone && lib.favorite && lib.favorite(row.track))
            w.flag(r::favorite, true);
    }, now, t::section, sects.empty() ? nullptr : &sects);
    log_info("funeos: companion LIB view %u parent '%s' rows %u to %u of %u\n", view, parent.c_str(),
             (unsigned)offset, at, v.total());
    if (!ok)
        return proto::err::busy;
    if (!lib_next(p))
        return 0;
    LinkWriter w;
    w.u32(proto::tag::LIB_GET_reply::next, at);
    p.s->reply(c, w, now);
    return kReplied;
}

LinkResult LinkServer::svc_favorite(Peer& p, const LinkCommand& c, int64_t now)
{
    namespace h = proto::val::HEART;
    const LinkBody& b = c.body;
    uint64_t cmd = b.u("cmd", 255), heart = b.u("heart", 255);
    bool set = cmd == proto::val::ACTION_CMD::heart;
    if (!now_bit(p) || (!set && cmd != proto::val::ACTION_CMD::favorite) ||
        (set && heart != h::none && heart != h::favorite) || !b.has("service") || !b.has("serviceKey") ||
        b.has("track"))
        return LinkResult(proto::err::badValue);
    return app_.link_svc_favorite(b.str("service"), b.u("serviceKey"), set ? (int)heart : -1, now);
}

LinkResult LinkServer::lib_index(Peer& p, LinkCommand& c, int64_t now)
{
    const LinkBody& b = c.body;
    if (!b.has("view") || !b.has("key") || (!b.has("libRev") && !b.has("snapRev")))
        return LinkResult(proto::err::badValue);
    uint8_t view = (uint8_t)b.u("view");
    if (view == proto::val::VIEW::artistSongs && !songs_bit(p))
        return LinkResult(proto::err::badValue);
    if (view == proto::val::VIEW::playlists && !lists_on_)
        return LinkResult(proto::err::off, kLinkListsOff);
    if (p.idx)
        return LinkResult(proto::err::busy, "index waiting");
    if (uint8_t e = rev_code(b, list_view(view), true))
        return LinkResult(e);
    auto q = std::make_unique<IndexReq>();
    if (uint8_t e = q->walk.start(app_.link_lib(false), view, b.str("parent"), b.str("key")))
        return LinkResult(e);
    q->rev = lib_rev();
    q->snap = snap_rev_;
    q->deadline = now + kLinkPageWaitMs;
    q->c = c;
    p.idx = std::move(q);
    c.deferred = true;
    if (next_at_ < 0 || now < next_at_)
        next_at_ = now;
    return LinkResult(kReplied);
}

void LinkServer::idx_poll(int64_t now)
{
    Peer* run = nullptr;
    int64_t due = -1;
    for (auto& pp : peers_) {
        Peer& p = *pp;
        if (!p.idx)
            continue;
        if (!p.s->open() || p.refused) {
            p.idx.reset();
            continue;
        }
        if (now >= p.idx->deadline) {
            log_info("funeos: companion LIB_INDEX seq %u, index waiting\n", p.idx->c.seq);
            p.s->fail(p.idx->c, proto::err::busy, "index waiting", now);
            p.idx.reset();
            continue;
        }
        if (!run)
            run = &p;
        if (due < 0 || p.idx->deadline < due)
            due = p.idx->deadline;
    }
    if (!run)
        return;
    LinkSlot slot = app_.link_slot(idx_present_);
    bool rest = slot == LinkSlot::Rest && (idx_next_ < 0 || now >= idx_next_);
    if (rest || slot == LinkSlot::Saver) {
        IndexReq& q = *run->idx;
        uint32_t budget = kLinkIndexSlice;
        int64_t t0 = clock_ms(CLOCK_MONOTONIC);
        LinkIndex::Step r = LinkIndex::Running;
        if (app_.link_library() != q.walk.lib().snap || lib_rev() != q.rev)
            r = LinkIndex::Stale;
        else if (q.walk.cold() && rest)
            q.walk.warm(app_.link_genres());
        else if (!q.walk.cold())
            r = q.walk.step(budget);
        log_info("funeos: companion LIB_INDEX seq %u slice %s, %u steps in %lld ms\n", q.c.seq,
                 rest ? "rest" : "saver", kLinkIndexSlice - budget, (long long)(clock_ms(CLOCK_MONOTONIC) - t0));
        if (rest)
            idx_next_ = now + kLinkIndexGapMs;
        if (r == LinkIndex::Found) {
            namespace t = proto::tag::LIB_INDEX_reply;
            LinkWriter w;
            w.u32(t::offset, q.walk.offset()).u32(t::total, q.walk.total()).u32(t::libRev, q.rev).u32(t::snapRev, q.snap);
            run->s->reply(q.c, w, now);
        } else if (r != LinkIndex::Running) {
            uint8_t code = r == LinkIndex::Missing ? proto::err::notFound : proto::err::staleRev;
            run->s->fail(q.c, code, err_text(code), now);
        }
        if (r != LinkIndex::Running) {
            log_info("funeos: companion LIB_INDEX seq %u, %s\n", q.c.seq,
                     r == LinkIndex::Found ? "ok" : r == LinkIndex::Missing ? "notFound" : "staleRev");
            run->idx.reset();
        }
        tick(*run, now);
    }
    int64_t t = slot == LinkSlot::Rest && idx_next_ > now && idx_next_ < due ? idx_next_ : due;
    if (next_at_ < 0 || t < next_at_)
        next_at_ = t;
}

uint8_t LinkServer::qp_get(Peer& p, const LinkCommand& c, int64_t now)
{
    namespace t = proto::tag::QP_GET_reply;
    uint32_t rev = qp_rev(), snap = snap_rev();
    bool svc = svc_open(p), full = now_bit(p) && c.body.u("full");
    LinkQpHead h;
    if (uint8_t e = app_.link_qp_page(svc, h, full))
        return e;
    std::shared_ptr<const KeyTable> keys = pages_bit(p) ? app_.link_keys() : nullptr;
    if (pages_bit(p) && !keys)
        return proto::err::noLibrary;
    LinkWriter w;
    w.u32(t::rev, rev).u32(t::snapRev, snap);
    if (h.waiting) {
        w.u32(t::offset, 0).u32(t::total, 0).flag(t::more, false).flag(t::waiting, true);
        p.s->reply(c, w, now);
        return kReplied;
    }
    uint64_t offset = c.body.u("offset");
    if (offset > 0 && (!c.body.has("rev") || c.body.u("rev") != rev))
        return proto::err::staleRev;
    if (offset > h.total)
        return proto::err::badValue;
    uint64_t count = c.body.has("count") ? c.body.u("count") : h.total;
    uint32_t end = (uint32_t)std::min<uint64_t>(h.total, offset + count), at = (uint32_t)offset;
    const size_t fill = (size_t)proto::maxPayload * proto::pageFillPct / 100;
    size_t used = w.size() + 5 * (proto::tlvHeaderBytes + 4) + proto::tlvHeaderBytes + 1;
    std::vector<LinkWriter> items;
    while (at < end) {
        LinkWriter r;
        app_.link_qp_item(svc, at, r, keys.get(), full);
        size_t n = proto::tlvHeaderBytes + r.size();
        if (!items.empty() && used + n > fill)
            break;
        used += n;
        items.push_back(std::move(r));
        at++;
    }
    w.u32(t::offset, (uint32_t)offset).u32(t::total, h.total).flag(t::more, at < h.total);
    for (const LinkWriter& r : items)
        w.rec(t::item, r);
    for (uint32_t n : h.counts)
        w.u32(t::counts, n);
    log_info("funeos: companion QP items %u to %u of %u, rev %u\n", (unsigned)offset, at, h.total, rev);
    p.s->reply(c, w, now);
    return kReplied;
}

LinkResult LinkServer::qp_pin(Peer& p, const LinkCommand& c, int64_t now)
{
    if (!c.body.has("kind") || !c.body.has("key") || !c.body.has("on") ||
        c.body.u("kind") == proto::val::QP_KIND::service)
        return LinkResult(proto::err::badValue);
    uint64_t snap = c.body.u("snapRev", UINT64_MAX);
    uint32_t cur = snap_rev();
    log_info("funeos: companion QP_PIN kind %u on %u snapRev %lld of %u\n", (unsigned)c.body.u("kind"),
             (unsigned)c.body.u("on"), snap == UINT64_MAX ? -1ll : (long long)snap, cur);
    LinkResult r = app_.link_pin((uint8_t)c.body.u("kind"), c.body.str("key"), c.body.u("on") != 0, snap == cur,
                                 pages_bit(p), link_by(p.cls));
    if (r.code)
        return r;
    LinkWriter w;
    w.u32(proto::tag::QP_PIN_reply::rev, qp_rev());
    p.s->reply(c, w, now);
    return LinkResult(kReplied);
}

LinkResult LinkServer::del_target(const LinkCommand& c, LinkLib& lib, bool& album, uint32_t& index)
{
    bool track = c.body.has("track");
    album = c.body.has("album");
    if (!c.body.has("snapRev") || !c.body.has("bootId") || track == album || (album && !c.body.has("count")))
        return LinkResult(proto::err::badValue);
    if (!hello_.boot_id || c.body.u("bootId") != hello_.boot_id)
        return LinkResult(proto::err::staleRev, "library changed");
    lib = app_.link_lib();
    if (!lib.snap)
        return LinkResult(proto::err::noLibrary);
    if (c.body.u("snapRev") != snap_rev())
        return LinkResult(proto::err::staleRev, "library changed");
    const Snapshot& s = *lib.snap;
    uint64_t id = c.body.u(album ? "album" : "track");
    index = kNone;
    if (album) {
        for (uint32_t a = 0; a < s.albums() && index == kNone; a++)
            if (s.album(a).count && s.track(s.album_track(s.album(a).first)).id == id)
                index = a;
    } else {
        index = link_tracks(s, {id})[0];
    }
    if (index == kNone)
        return LinkResult(proto::err::notFound);
    return LinkResult();
}

LinkResult LinkServer::del_why(DelWhy w)
{
    switch (w) {
    case DelWhy::Ok:
        return LinkResult();
    case DelWhy::Changed:
        return LinkResult(proto::err::staleRev, "library changed");
    case DelWhy::Card:
        return LinkResult(proto::err::busy, kCardUnavailable);
    case DelWhy::ReadOnly:
        return LinkResult(proto::err::readOnly, "card read only");
    case DelWhy::Missing:
        return LinkResult(proto::err::notFound);
    case DelWhy::Count:
        return LinkResult(proto::err::staleRev, "count changed");
    case DelWhy::Cue:
        return LinkResult(proto::err::refused, "part of a cue image");
    case DelWhy::Path:
        return LinkResult(proto::err::refused);
    case DelWhy::Running:
        return LinkResult(proto::err::busy, "delete waiting");
    }
    return LinkResult(proto::err::refused);
}

LinkResult LinkServer::lib_delete(Peer& p, LinkCommand& c)
{
    LinkLib lib;
    bool album = false;
    uint32_t index = kNone;
    if (LinkResult r = del_target(c, lib, album, index); r.code)
        return r;
    uint64_t token = 0;
    if (LinkResult r = del_why(app_.link_delete(lib.snap, album, index, (uint32_t)c.body.u("count"), token)); r.code)
        return r;
    del_.gen = p.gen;
    del_.token = token;
    del_.c = c;
    del_.c.body = LinkBody();
    del_wait_ = true;
    c.deferred = true;
    return LinkResult(kReplied);
}

void LinkServer::del_poll(int64_t now)
{
    uint32_t done = 0, failed = 0;
    if (!del_wait_ || !app_.link_delete_done(del_.token, done, failed))
        return;
    Peer* p = peer(del_.gen);
    log_info("funeos: companion LIB_DELETE seq %u, %u deleted, %u failed%s\n", del_.c.seq, done, failed,
             p && p->s->open() ? "" : ", session gone");
    LinkWriter w;
    w.u32(proto::tag::LIB_DELETE_reply::deleted, done).u32(proto::tag::LIB_DELETE_reply::failed, failed);
    if (p && p->s->open())
        p->s->reply(del_.c, w, now);
    else
        cmd_done(del_.gen, del_.c, false, w.data());
    del_ = DelWait();
    del_wait_ = false;
}

LinkResult LinkServer::pl_edit(Peer& p, LinkCommand& c, int64_t now)
{
    namespace o = proto::val::PL_OP;
    const LinkBody& b = c.body;
    if (!b.has("op"))
        return LinkResult(proto::err::badValue);
    uint64_t op = b.u("op");
    bool src = b.has("source"), fav = b.u("favorites") != 0, track = b.has("track"), view = b.has("view");
    bool one = (src && !fav) || (!src && fav), keyed = pages_bit(p), to = b.has("to");
    bool keyed_web = keyed || p.cls == LinkClass::web;
    bool rows = b.has("row") && b.all("track").size() == 1 && !view && b.has("libRev");
    bool step = b.has("step") && (b.i("step") == -1 || b.i("step") == 1);
    bool shape = (op == o::add && one && (track || view) && !(track && view)) ||
                 (op == o::create && !src && !fav && !(track && view)) ||
                 (op == o::remove && one && rows) ||
                 (op == o::move && one && rows && (to ? keyed_web && !b.has("step") : step)) ||
                 (op == o::drop && src && !fav && b.has("libRev") && b.has("bootId")) ||
                 (op == o::rename && keyed_web && src && !fav && b.has("name") && b.has("libRev"));
    if (!shape)
        return LinkResult(proto::err::badValue);
    if (!fav && !lists_on_)
        return LinkResult(proto::err::off, kLinkListsOff);
    if (op == o::rename && (b.str("name").empty() || b.str("name").size() > kLinkNameBytes))
        return LinkResult(proto::err::badValue, "name not allowed");
    if (op == o::drop && (!hello_.boot_id || b.u("bootId") != hello_.boot_id))
        return LinkResult(proto::err::staleRev, "library changed");
    if (!app_.link_library())
        return LinkResult(proto::err::noLibrary);
    if (pl_wait_)
        return LinkResult(proto::err::busy, "edit waiting");
    pl_ = PlEditReq();
    pl_.gen = p.gen;
    pl_.op = (uint8_t)op;
    pl_.source = b.str("source");
    pl_.favorites = fav;
    pl_.row = (uint32_t)b.u("row");
    pl_.step = (int)b.i("step");
    pl_.dest = to ? (long)std::min<uint64_t>(b.u("to"), LONG_MAX) : -1;
    pl_.keyed = keyed;
    pl_.name = b.str("name");
    pl_.track = b.u("track");
    pl_.lib = (uint32_t)b.u("libRev");
    pl_.snap = snap_rev();
    pl_.at = now;
    if (op == o::add || op == o::create)
        for (const LinkField& f : b.fields)
            if (f.def && std::string_view(f.def->field) != "bindToken")
                pl_.songs.fields.push_back(f);
    pl_.c = c;
    pl_.c.body = LinkBody();
    pl_wait_ = true;
    c.deferred = true;
    return LinkResult(kReplied);
}

void LinkServer::pl_poll(int64_t now)
{
    if (!pl_wait_)
        return;
    Peer* p = peer(pl_.gen);
    if (!p || !p->s->open() || p->refused) {
        log_info("funeos: companion PL_EDIT seq %u, %s\n", pl_.c.seq, p && p->refused ? "refused" : "session gone");
        cmd_drop(pl_.gen, pl_.c);
        pl_ = PlEditReq();
        pl_wait_ = false;
        return;
    }
    int64_t by = pl_.at + kPlEditWaitMs;
    if (now < by && !app_.link_at_rest()) {
        if (next_at_ < 0 || by < next_at_)
            next_at_ = by;
        return;
    }
    PlEditReq q = std::move(pl_);
    pl_ = PlEditReq();
    pl_wait_ = false;
    int64_t t0 = clock_ms(CLOCK_MONOTONIC);
    LinkWriter w;
    LinkResult r = pl_run(*p, q, w, now);
    if (r.code == kReplied) {
        log_info("funeos: companion PL_EDIT seq %u, rename to %s waits for the move\n", q.c.seq, ren_.to.c_str());
        return;
    }
    const char* text = r.text ? r.text : err_text(r.code);
    log_info("funeos: companion PL_EDIT seq %u, %s\n", q.c.seq, r.code ? text : "ok");
    log_info("funeos: companion PL_EDIT op %u %s, wait %lld ms, run %lld ms\n", q.op,
             q.favorites ? "favorites" : q.source.empty() ? "new list" : "playlist", (long long)(now - q.at),
             (long long)(clock_ms(CLOCK_MONOTONIC) - t0));
    if (!r.code)
        p->s->reply(q.c, w, now);
    else if (r.text == kCardUnavailable)
        fail_card(*p, q.c, now);
    else
        p->s->fail(q.c, r.code, text, now, {}, r.detail);
    tick(*p, now);
}

void LinkServer::ren_poll(int64_t now)
{
    if (!ren_wait_)
        return;
    Peer* p = peer(ren_.gen);
    bool ok = false, open = p && p->s->open();
    if ((open || cmd_open(ren_.gen, ren_.c)) && !app_.link_renamed(ren_.to, ok))
        return;
    log_info("funeos: companion PL_EDIT seq %u, rename %s%s\n", ren_.c.seq, ok ? "moved" : "not moved",
             open ? "" : ", session gone");
    LinkWriter w;
    if (ok)
        w.str(proto::tag::PL_EDIT_reply::source, ren_.to)
            .u32(proto::tag::PL_EDIT_reply::libRev, lib_rev(p && p->cls == LinkClass::web));
    const char* text = "playlist not renamed";
    if (!open)
        cmd_done(ren_.gen, ren_.c, !ok, ok ? w.data() : link_error_body(proto::err::busy, text));
    else if (ok)
        p->s->reply(ren_.c, w, now);
    else
        p->s->fail(ren_.c, proto::err::busy, text, now);
    ren_ = RenWait();
    ren_wait_ = false;
}

LinkResult LinkServer::pl_run(Peer& p, PlEditReq& q, LinkWriter& w, int64_t now)
{
    namespace o = proto::val::PL_OP;
    namespace t = proto::tag::PL_EDIT_reply;
    if (!list_area(q.op, q.source, q.favorites) && card_cause())
        return LinkResult(proto::err::busy, kCardUnavailable);
#if FD_WEB
    if (run_.jobs || dry_held())
        return LinkResult(proto::err::busy, "card work");
#endif
    if (!q.favorites && !lists_on_)
        return LinkResult(proto::err::off, kLinkListsOff);
    app_.link_lists_current(now);
    if (q.favorites)
        if (LinkResult r = app_.link_favs_ready(); r.code)
            return r;
    bool add = q.op == o::add || q.op == o::create;
    if (!add && q.lib != lib_rev(p.cls == LinkClass::web))
        return LinkResult(proto::err::staleRev);
    LinkListEdit e;
    e.op = q.op;
    e.source = q.source;
    e.favorites = q.favorites;
    e.row = q.row;
    e.step = q.step;
    e.dest = q.dest;
    bool songs = q.songs.has("track") || q.songs.has("view");
    if (add && (songs || q.op == o::add)) {
        if (!q.songs.has("track") && !edit_view((uint8_t)q.songs.u("view"), q.songs.str("parent")))
            return LinkResult(proto::err::badValue);
        if (snap_rev() != q.snap)
            return LinkResult(proto::err::staleRev);
        LinkCommand sc;
        sc.body = q.songs;
        std::string origin;
        if (uint8_t err = source(sc, e.tracks, origin, songs_bit(p), true, false, q.keyed, p.cls == LinkClass::web))
            return lists_result(err);
        if (e.tracks.empty())
            return LinkResult(proto::err::badValue);
    }
    if (!q.favorites && q.op != o::create) {
        std::shared_ptr<const PlaylistSet> l = app_.link_lists();
        std::shared_ptr<const Snapshot> s = app_.link_library();
        bool shown = l && s && l->stamp == s->head().paths_stamp &&
                     std::any_of(l->lists.begin(), l->lists.end(), [&](const Playlist& x) { return x.source == q.source; });
        if (!shown)
            return LinkResult(proto::err::staleRev);
        if (!writable_list(q.source))
            return LinkResult(proto::err::refused);
    }
    if (q.op == o::rename) {
        if (ren_wait_)
            return LinkResult(proto::err::busy, "rename waiting");
        std::string to;
        bool moving = false;
        if (LinkResult r = app_.link_list_rename(q.source, q.name, to, moving, now, link_by(p.cls)); r.code)
            return r;
        if (moving) {
            ren_.gen = p.gen;
            ren_.to = to;
            ren_.c = q.c;
            ren_wait_ = true;
            return LinkResult(kReplied);
        }
        w.str(t::source, q.source).u32(t::libRev, lib_rev(p.cls == LinkClass::web));
        return LinkResult();
    }
    if (!add) {
        std::shared_ptr<const Snapshot> s = app_.link_library();
        e.track = s ? link_tracks(*s, {q.track})[0] : kNone;
    }
    if (LinkResult r = app_.link_list_edit(e, now, link_by(p.cls)); r.code)
        return r;
    if (add)
        w.u32(t::added, e.added).str(t::name, e.name);
    if (q.op == o::create)
        w.str(t::source, e.made);
    if (q.op == o::move)
        w.u32(t::row, e.to);
    w.u32(t::libRev, lib_rev(p.cls == LinkClass::web));
    return LinkResult();
}

LinkResult LinkServer::track_info(Peer& p, const LinkCommand& c, int64_t now)
{
    namespace t = proto::tag::TRACK_INFO_reply;
    if (!c.body.has("track"))
        return LinkResult(proto::err::badValue);
    std::vector<std::string> lines, keys;
    uint32_t row = UINT32_MAX, genre = UINT32_MAX;
    if (uint8_t e = app_.link_track_info(c.body.u("track"), lines, keys, row, genre))
        return LinkResult(e);
    uint32_t snap = snap_rev();
    log_info("funeos: companion TRACK_INFO snapRev %lld of %u, %zu lines\n",
             c.body.has("snapRev") ? (long long)c.body.u("snapRev") : -1ll, snap, lines.size());
    LinkWriter w;
    for (const std::string& l : lines)
        w.str(t::line, l);
    for (const std::string& k : keys)
        w.str(t::key, k);
    if (row != UINT32_MAX)
        w.u32(t::pathRow, row);
    w.u32(t::snapRev, snap);
    if (pages_bit(p) && genre != UINT32_MAX)
        w.u32(t::genreRow, genre);
    p.s->reply(c, w, now);
    return LinkResult(kReplied);
}

void LinkServer::bind_issue(LinkHello& reply, uint64_t app_features)
{
    namespace f = proto::feature;
    Peer* p = ticking_;
    bool del = feature(f::libDelete) && (app_features >> f::libDelete & 1);
    bool scrob = scrob_ && feature(f::scrobWifi) && (app_features >> f::scrobWifi & 1);
    if (p && !p->refused && (del || scrob) && app_.link_bind_bonded(p->device) && bind_ready())
        reply.bind_token = bind_bytes_;
}

bool LinkServer::log_owner(const Peer& p) const { return app_.link_bind_phone(p.device); }

void LinkServer::card_hello(LinkHello& reply, uint64_t app_features)
{
    uint64_t bit = 1ull << proto::feature::cardLog;
    Peer* p = ticking_;
    if (!p || p->refused || !app_.link_bind_phone(p->device))
        reply.features &= ~bit;
    if (p)
        p->card_log = (reply.features & bit) && (app_features & bit);
}

LinkResult LinkServer::bind_check(Peer& p, const char* name, bool& said)
{
    if (app_.link_bind_bonded(p.device))
        return LinkResult();
    if (!said) {
        said = true;
        fprintf(stderr, "funeos: companion %s refused, not the bound phone\n", name);
    }
    return LinkResult(proto::err::refused, "not allowed");
}

bool LinkServer::sync_bit(const Peer& p) const
{
    return comp(p) && p.s->app_bit2(proto::val::FEATURE2::syncRun) && app_.link_bind_bonded(p.device);
}

LinkWriter LinkServer::sync_run_rec() const
{
    namespace t = proto::tag::SyncRun;
    LinkWriter w;
    w.u8(t::state, app_.link_sync_run()).u32(t::leftS, app_.link_sync_left()).flag(t::paused, app_.link_sync_paused());
    return w;
}

void LinkServer::sync_run(Peer& p, LinkCommand& c, int64_t now)
{
    const bool start = c.body.u("start") != 0;
    LinkResult r;
    if (p.web)
        r = start ? app_.link_sync_go() : LinkResult(proto::err::badValue);
    else if (p.refused || !p.s->app_bit2(proto::val::FEATURE2::syncRun))
        r = LinkResult(proto::err::refused);
    else if (r = bind_check(p, "SYNC_RUN", p.token_said_sync); !r.code)
        r = app_.link_sync_window(start, app_.link_phone_name(p.device), now);
    log_info("funeos: companion SYNC_RUN seq %u, %s, %s\n", c.seq, start ? "start" : "stop",
             r.code ? link_err_text(r.code) : "ok");
    if (r.code) {
        p.s->fail(c, r.code, r.text ? r.text : link_err_text(r.code), now);
        return;
    }
    LinkWriter w;
    if (!p.web)
        w.rec(proto::tag::SYNC_RUN_reply::run, sync_run_rec());
    p.s->reply(c, w, now);
}

void LinkServer::bind_ask(Peer& p, LinkCommand& c, int64_t now)
{
    const char* text = "refused";
    uint8_t code = proto::err::refused;
    if (!p.refused && app_.link_bind_bonded(p.device) && bind_ready()) {
        code = 0;
    } else if (!p.refused && (app_.link_bind_bonded(p.device) || app_.link_bind_pending(p.device, now))) {
        text = "busy";
        code = proto::err::busy;
    }
    log_info("funeos: companion BIND_ASK seq %u, %s\n", c.seq, code ? text : "allowed");
    if (code) {
        p.s->fail(c, code, text, now);
        return;
    }
    LinkWriter w;
    w.bytes(proto::tag::BIND_ASK_reply::bindToken, bind_bytes_.data(), bind_bytes_.size());
    p.s->reply(c, w, now);
}

LinkResult LinkServer::play(const Peer& p, LinkCommand& c, int64_t now)
{
    if (app_.receiver_sole())
        return LinkResult(proto::err::refused, kLinkReceiver);
    if (app_.dac_held())
        return LinkResult(proto::err::refused, kLinkUsbDac);
    bool whole = c.body.u("whole") != 0;
    if (whole && (!p.s->offered(proto::feature::playWhole) || !c.body.has("view") ||
                  !whole_view((uint8_t)c.body.u("view"), c.body.str("parent")) || c.body.has("start") ||
                  c.body.has("order") || c.body.has("startMs") || c.body.has("fromPlay") || c.body.has("entryOrigin")))
        return LinkResult(proto::err::badValue);
    if (c.body.has("phoneList"))
        return phone_play(p, c, now);
    if (qp_bit(p) && (c.body.has("service") || c.body.has("serviceKey"))) {
        if (!c.body.has("service") || !c.body.has("serviceKey") || c.body.has("track") || c.body.has("view"))
            return LinkResult(proto::err::badValue);
        if (!svc_open(p))
            return LinkResult(proto::err::notFound);
        log_info("funeos: companion PLAY %s history entry\n", c.body.str("service").c_str());
        uint32_t token = 0;
        LinkResult r = app_.link_play_service(c.body.str("service"), c.body.u("serviceKey"), now, &token);
        return play_hold(p, c, 0, token, r);
    }
    bool web = p.cls == LinkClass::web;
    bool drop = c.body.u("dropMissing") != 0 && c.body.has("track");
    PlayReq r;
    std::vector<uint8_t> kept;
    if (uint8_t e = source(c, r.tracks, r.origin, songs_bit(p), false, true, pages_bit(p), web, drop ? &kept : nullptr))
        return lists_result(e);
    uint64_t start = c.body.u("start");
    if (!seen_.empty() && start >= seen_.size())
        return LinkResult(proto::err::badValue);
    if (!seen_.empty() && c.body.has("start"))
        start = (uint64_t)(std::find(r.tracks.begin(), r.tracks.end(), seen_[start]) - r.tracks.begin());
    if (r.tracks.empty() || start >= r.tracks.size())
        return LinkResult(proto::err::badValue);
    if (drop && !whole && !kept[start])
        return LinkResult(proto::err::staleRev);
    r.start = (uint32_t)start;
    r.whole = whole;
    LinkLib lib = app_.link_lib();
    bool book = is_book_origin(r.origin);
    r.from_start = c.body.u("fromStart") != 0;
    if (r.from_start && !book)
        return LinkResult(proto::err::badValue);
    r.from_start = r.from_start || (web && book && c.body.has("startMs"));
    if (!book)
        if (uint8_t e = play_tags(c, r, lib))
            return LinkResult(e);
    if (r.from_start)
        if (uint8_t e = play_from(c, r, lib))
            return LinkResult(e);
    if (drop)
        keep_rows(r, kept);
    app_.link_play_rows(r);
    if (r.tracks.empty())
        return LinkResult(proto::err::badValue);
    if (book && !r.from_start)
        r.start = 0;
    r.intent = !book && c.body.u("shuffle") != 0 ? PlayIntent::Shuffle : PlayIntent::InOrder;
    r.keep_shuffle = p.s->app_minor() < kLinkPlayOrderMinor && !c.body.has("startMs");
    if (r.origin.empty() && r.start < r.entry_origin.size() && r.entry_origin[r.start] < r.origins.size())
        r.origin = r.origins[r.entry_origin[r.start]];
    if (log_info_on()) {
        PathRec pr;
        lib.snap->path(r.tracks[r.start], pr);
        log_info("funeos: companion PLAY %zu tracks, start %u %s\n", r.tracks.size(), r.start, pr.path.c_str());
    }
    PlayCarry carry;
    uint32_t from = web ? carry_from(p, c, lib.snap->track(r.tracks[r.start]).id, carry) : 0;
    uint32_t gen = 0;
    LinkResult res = app_.link_play(std::move(r), now, &gen);
    if (from && res.code)
        carry_back(p.gen, from, std::move(carry));
    else if (from)
        app_.play_carry_in(gen, p.gen, from, std::move(carry));
    return play_hold(p, c, gen, 0, res, from);
}

uint8_t LinkServer::play_tags(const LinkCommand& c, PlayReq& r, const LinkLib& lib)
{
    size_t n = r.tracks.size();
    std::vector<const LinkField*> order = c.body.all("order"), origins = c.body.all("origins"),
                                  entries = c.body.all("entryOrigin");
    if (!order.empty()) {
        if (order.size() != n)
            return proto::err::badValue;
        std::vector<uint8_t> seen(n);
        for (const LinkField* f : order) {
            if (f->u >= n || seen[f->u])
                return proto::err::badValue;
            seen[f->u] = 1;
            r.order.push_back((uint32_t)f->u);
        }
    }
    if (origins.size() > (size_t)proto::playOriginsMax)
        return proto::err::badValue;
    std::vector<uint16_t> at;
    for (const LinkField* f : origins) {
        const std::string& o = f->s;
        bool listed = lib.lists && std::any_of(lib.lists->lists.begin(), lib.lists->lists.end(),
                                               [&](const auto& l) { return l.source == o; });
        if (o.size() > kLinkKeyMax || is_book_origin(o) ||
            !(o.empty() || o == kLibraryOrigin || o == kFavoritesFile || listed))
            return proto::err::badValue;
        auto it = std::find(r.origins.begin(), r.origins.end(), o);
        if (!o.empty() && it == r.origins.end())
            it = r.origins.insert(r.origins.end(), o);
        at.push_back(o.empty() ? fa::kNoOrigin : (uint16_t)(it - r.origins.begin()));
    }
    if (!origins.empty() || !entries.empty()) {
        if (entries.size() != n)
            return proto::err::badValue;
        for (const LinkField* f : entries) {
            if (f->u >= at.size())
                return proto::err::badValue;
            r.entry_origin.push_back(at[f->u]);
        }
    }
    return play_from(c, r, lib);
}

uint8_t LinkServer::play_from(const LinkCommand& c, PlayReq& r, const LinkLib& lib)
{
    if (c.body.has("startMs")) {
        uint64_t ms = c.body.u("startMs");
        uint32_t dur = lib.snap->track(r.tracks[r.start]).dur_ms;
        if (ms && dur && ms >= dur)
            return proto::err::badValue;
        r.start_ms = (uint32_t)ms;
    }
    r.paused = c.body.u("paused") != 0;
    return 0;
}

uint32_t LinkServer::carry_from(const Peer& p, const LinkCommand& c, uint64_t track, PlayCarry& out)
{
    uint32_t id = (uint32_t)c.body.u("fromPlay");
    auto it = std::find_if(plays_.begin(), plays_.end(),
                           [&](const WebPlay& w) { return id && w.gen == p.gen && w.id == id && !w.frozen; });
    if (it == plays_.end() || it->track != track || !web_carry(*it, out))
        return 0;
    it->frozen = true;
    log_info("funeos: web play %u hands its play log to the card player\n", it->id);
    return it->id;
}

bool LinkServer::web_carry(WebPlay& w, PlayCarry& out)
{
    if (!w.tracker.carry(w.track, out))
        return false;
    if (!w.owed.empty())
        out.crossed = false;
    w.owed.clear();
    uint64_t covered = w.size ? w.served * w.file_ms / w.size : 0;
    uint32_t own = out.played > w.carried ? out.played - w.carried : 0;
    uint32_t kept = (uint32_t)std::min<uint64_t>(own, covered);
    out.heard -= std::min(out.heard, own - kept);
    out.played = w.carried + kept;
    return true;
}

void LinkServer::carry_back(uint32_t gen, uint32_t play, PlayCarry c)
{
    for (WebPlay& w : plays_)
        if (w.gen == gen && w.id == play) {
            w.frozen = false;
            c.key = w.id;
            w.tracker.arm(std::move(c), true);
            log_info("funeos: web play %u takes its play log back\n", w.id);
            return;
        }
}

LinkResult LinkServer::play_at(const Peer& p, const LinkCommand& c, int64_t now)
{
    if (!c.body.has("rev") || c.body.u("rev") != app_.link_sig(now, card_cause()).queue_rev)
        return LinkResult(proto::err::staleRev);
    LinkQueueItem it;
    uint64_t slot = c.body.u("slot", UINT64_MAX), ms = c.body.u("startMs");
    bool item = slot < UINT32_MAX && app_.link_queue_item((uint32_t)slot, it);
    if (item && it.book && (c.body.has("startMs") || c.body.has("paused")))
        return LinkResult(proto::err::badValue);
    if (item && ms && it.dur_ms && ms >= it.dur_ms)
        return LinkResult(proto::err::badValue);
    PlayCarry carry;
    uint32_t from = p.cls == LinkClass::web && item && it.id ? carry_from(p, c, it.id, carry) : 0;
    if (from)
        app_.play_carry_in(kPlayAtCarry, p.gen, from, std::move(carry));
    uint32_t added;
    LinkResult r = app_.link_queue(c, nullptr, added, now);
    PlayCarry back;
    if (from && r.code && app_.play_carry_out(kPlayAtCarry, 0, back))
        carry_back(p.gen, from, std::move(back));
    return r;
}

LinkResult LinkServer::play_hold(const Peer& p, LinkCommand& c, uint32_t build, uint32_t token, LinkResult r,
                                 uint32_t from)
{
    if (r.code)
        return r;
    if (app_.link_play_done(build, token, r)) {
        PlayCarry back;
        if (r.code && from && app_.play_carry_out(build, 0, back))
            carry_back(p.gen, from, std::move(back));
        return r;
    }
    play_waits_.push_back({p.gen, build, token, from, c});
    play_waits_.back().c.body = LinkBody();
    c.deferred = true;
    return LinkResult(kReplied);
}

void LinkServer::play_poll(int64_t now)
{
    for (size_t i = 0; i < play_waits_.size();) {
        Peer* p = peer(play_waits_[i].gen);
        bool open = p && p->s->open(), kept = open || cmd_open(play_waits_[i].gen, play_waits_[i].c);
        LinkResult r;
        if (kept && !app_.link_play_done(play_waits_[i].build, play_waits_[i].token, r)) {
            i++;
            continue;
        }
        PlayWait w = std::move(play_waits_[i]);
        play_waits_.erase(play_waits_.begin() + (long)i);
        PlayCarry back;
        if (open && r.code && w.from && app_.play_carry_out(w.build, 0, back))
            carry_back(w.gen, w.from, std::move(back));
        const char* text = r.text ? r.text : err_text(r.code);
        if (!open) {
            uint8_t code = r.text == kCardUnavailable ? (uint8_t)proto::err::noCard : r.code;
            if (kept)
                cmd_done(w.gen, w.c, code != 0, code ? link_error_body(code, text) : std::vector<uint8_t>());
            else
                app_.link_play_drop(w.build, w.token);
            log_info("funeos: companion PLAY seq %u, session gone\n", w.c.seq);
            continue;
        }
        if (r.text == kLinkUsbDac)
            printf("funeos: companion PLAY refused, %s\n", r.text);
        else
            log_info("funeos: companion PLAY seq %u, %s\n", w.c.seq, r.code ? text : "ok");
        if (!r.code)
            p->s->reply(w.c, LinkWriter(), now);
        else if (r.text == kCardUnavailable)
            fail_card(*p, w.c, now);
        else
            p->s->fail(w.c, r.code, text, now);
        tick(*p, now);
    }
}

std::function<void(const LinkQueueItem&, LinkWriter&)> LinkServer::queue_rec(const Peer& p, uint32_t snap) const
{
    bool fresh = lyr_rev_ == snap, books = books_bit(p), web = p.cls == LinkClass::web, syl = syl_bit(p),
         fetch = fetch_bit(p);
    std::string self = phone_bit(p) ? phone_address(p.device) : std::string();
    return [this, fresh, books, web, syl, fetch, self = std::move(self)](const LinkQueueItem& it, LinkWriter& w) {
        namespace q = proto::tag::QueueItem;
        if (it.service.empty() && !it.phone_file)
            w.u64(q::track, it.id);
        w.str(q::title, it.title);
        for (const std::string& a : it.artists)
            w.str(q::artists, a);
        for (const std::string& m : it.mbids)
            w.str(q::mbids, m);
        if (!it.album.empty())
            w.str(q::album, it.album);
        if (it.dur_ms)
            w.u32(q::durationMs, it.dur_ms);
        if (!it.service.empty())
            w.str(q::service, it.service).u64(q::serviceKey, it.service_key);
        if (it.phone_file && !self.empty() && it.phone_address == self)
            w.u64(q::phoneFile, it.phone_file);
        auto lf = fresh && it.service.empty() && !it.phone_file && !(it.book && books) ? lyr_.find(it.id) : lyr_.end();
        if (lf != lyr_.end()) {
            LrcHave have = lf->second.have;
            w.flag(q::lyrics, have == LrcHave::Synced).flag(q::lyricsPlain, have == LrcHave::Plain);
        }
        if (lf != lyr_.end() && syl && lf->second.level >= 0)
            w.u8(q::lyricsSyl, (uint8_t)lf->second.level);
        if (lf != lyr_.end() && syl && !lf->second.isrc.empty())
            w.str(q::isrc, lf->second.isrc);
        if (lf != lyr_.end() && fetch && lf->second.from != FetchSrc::None)
            w.u8(q::lyricsFrom, (uint8_t)lf->second.from).flag(q::lyricsWant, lf->second.want);
        if (it.book && books)
            w.flag(q::book, true);
        if (web)
            w.u32(q::row, it.row);
        if (web && !it.origin.empty())
            w.str(q::origin, it.origin);
    };
}

uint8_t LinkServer::queue_page(Peer& p, const LinkCommand& c, int64_t now)
{
    namespace t = proto::tag::QUEUE;
    LinkSig sig = app_.link_sig(now, card_cause());
    if (c.body.has("rev") && c.body.u("rev") != sig.queue_rev)
        return proto::err::staleRev;
    uint64_t offset = c.body.u("offset");
    if (offset > sig.slots)
        return proto::err::badValue;
    uint64_t count = c.body.has("count") ? c.body.u("count") : sig.slots;
    uint32_t end = (uint32_t)std::min<uint64_t>(sig.slots, offset + count);
    LinkWriter head;
    head.u32(t::rev, sig.queue_rev);
    const uint8_t tags[4] = {t::offset, t::total, t::more, t::item};
    LinkQueueItem it;
    auto rec = queue_rec(p, snap_rev());
    uint32_t at = (uint32_t)offset;
    bool ok = pages(p, proto::msg::QUEUE, head, tags, at, end, sig.slots, [&](uint32_t i, LinkWriter& w) {
        app_.link_queue_item(i, it);
        rec(it, w);
    }, now);
    if (at > (uint32_t)offset)
        app_.link_queue_served((uint32_t)offset, at);
    return ok ? 0 : proto::err::busy;
}

void link_play_entry_rec(const PlayEntry& e, LinkWriter& w, const std::string& peer)
{
    namespace t = proto::tag::PlayEntry;
    w.u32(t::seq, e.seq);
    if (e.timed)
        w.i64(t::startLocalS, e.start_local_s);
    w.u32(t::playedMs, e.played_ms).u32(t::durationMs, e.dur_ms);
    if (e.service.empty() && e.phone_address.empty())
        w.u64(t::track, e.track);
    w.str(t::title, e.title).str(t::artist, e.artist);
    for (const std::string& a : e.artists)
        w.str(t::artists, a);
    if (std::all_of(e.mbids.begin(), e.mbids.end(), uuid_ok))
        for (const std::string& m : e.mbids)
            w.str(t::mbids, m);
    if (!e.album.empty())
        w.str(t::album, e.album);
    if (!e.album_artist.empty())
        w.str(t::albumArtist, e.album_artist);
    if (e.track_no)
        w.u16(t::trackNo, e.track_no);
    if (e.timed && e.has_zone)
        w.i32(t::zoneS, e.zone_s);
    if (e.live_seen)
        w.flag(t::liveSeen, true);
    if (!e.service.empty())
        w.str(t::service, e.service).u64(t::serviceKey, e.service_key);
    if (!e.phone_address.empty() && e.phone_address == peer)
        w.u64(t::phoneFile, e.phone_file);
}

bool LinkServer::play_log(Peer& p, LinkCommand& c, int64_t now)
{
    namespace m = proto::msg;
    if (c.type != m::PLAYLOG_GET && c.type != m::PLAYLOG_ACK)
        return false;
    const char* name = c.type == m::PLAYLOG_GET ? "PLAYLOG_GET" : "PLAYLOG_ACK";
    if (c.body.u("card")) {
        if (p.card_log && app_.link_bind_phone(p.device)) {
            card_log(p, c, now);
            return true;
        }
        log_info("funeos: companion %s seq %u, card log not granted\n", name, c.seq);
        p.s->fail(c, proto::err::refused, err_text(proto::err::refused), now);
        return true;
    }
    PlayLog* log = app_.link_play_log();
    uint8_t code = p.refused ? (uint8_t)proto::err::refused : !log ? (uint8_t)proto::err::busy : 0;
    bool own = log_owner(p);
    if (!code && c.type == m::PLAYLOG_ACK) {
        if (!own) {
            code = proto::err::refused;
        } else if (!c.body.has("log") || !c.body.has("upTo")) {
            code = proto::err::badValue;
        } else {
            PlayAck a = log->ack(c.body.u("log"), (uint32_t)std::min<uint64_t>(c.body.u("upTo"), UINT32_MAX));
            code = a == PlayAck::WrongLog ? proto::err::staleRev : a == PlayAck::BadValue ? proto::err::badValue : 0;
        }
        log_info("funeos: companion %s seq %u up to %llu, %s, session %u%s\n", name, c.seq,
                 (unsigned long long)c.body.u("upTo"), code ? err_text(code) : "ok", p.gen,
                 own ? "" : ", not the bound phone");
        if (code)
            p.s->fail(c, code, err_text(code), now);
        else
            p.s->reply(c, LinkWriter(), now);
        return true;
    }
    if (code) {
        p.s->fail(c, code, err_text(code), now);
        return true;
    }
    namespace t = proto::tag::PLAYLOG_GET_reply;
    const size_t fill = (size_t)proto::maxPayload * proto::pageFillPct / 100;
    uint64_t after = c.body.u("after"), count = c.body.has("count") ? c.body.u("count") : UINT64_MAX;
    uint32_t newest = own ? log->newest() : 0, first = own ? log->first() : 0;
    LinkWriter w;
    w.u64(t::log, log->id());
    if (newest)
        w.u32(t::newest, newest);
    if (first)
        w.u32(t::first, first);
    if (own && log->has_zone())
        w.i32(t::zoneS, log->zone_s());
    size_t used = w.size() + proto::tlvHeaderBytes + 1;
    uint32_t sent = 0, last = (uint32_t)after;
    bool more = false;
    std::string self = phone_bit(p) ? phone_address(p.device) : std::string();
    for (const PlayEntry& e : log->entries()) {
        if (!newest || e.seq > newest)
            break;
        if (e.seq <= after)
            continue;
        if (sent >= count) {
            more = true;
            break;
        }
        LinkWriter r;
        link_play_entry_rec(e, r, self);
        size_t n = proto::tlvHeaderBytes + r.size();
        if (sent && used + n > fill) {
            more = true;
            break;
        }
        used += n;
        w.rec(t::entry, r);
        sent++;
        last = e.seq;
    }
    w.flag(t::more, more);
    log_info("funeos: companion PLAYLOG_GET seq %u after %llu: %u entries to %u of %u, session %u%s\n", c.seq,
             (unsigned long long)after, sent, last, newest, p.gen, own ? "" : ", not the bound phone");
    p.s->reply(c, w, now);
    return true;
}

void LinkServer::card_log(Peer& p, LinkCommand& c, int64_t now)
{
    namespace m = proto::msg;
    const char* name = c.type == m::PLAYLOG_GET ? "PLAYLOG_GET" : "PLAYLOG_ACK";
    CardLog* log = app_.link_card_log();
    std::string key;
    bool card = app_.link_log_key(key);
    uint8_t code = p.refused ? (uint8_t)proto::err::refused : !log ? (uint8_t)proto::err::busy : 0;
    if (!code && c.type == m::PLAYLOG_ACK) {
        uint64_t id = c.body.u("log"), up = c.body.u("upTo"), done = c.body.u("doneUpTo");
        bool has_up = c.body.has("upTo"), has_done = scrob_bit(p) && c.body.has("doneUpTo");
        std::string adopted;
        app_.link_card_key(adopted);
        auto it = p.card_newest.find(id);
        auto dt = p.card_done.find(id);
        if (!c.body.has("log") || (!has_up && !has_done))
            code = proto::err::badValue;
        else if (!log->sub_key(id, adopted, key))
            code = proto::err::staleRev;
        else if (has_up && up > (it == p.card_newest.end() ? 0 : it->second))
            code = proto::err::badValue;
        else if (has_done && done > (dt == p.card_done.end() ? 0 : dt->second))
            code = proto::err::badValue;
        if (!code && has_done) {
            log->done_ack(key, (uint32_t)done, p.card_lost.count(id) != 0);
            p.card_lost.erase(id);
        }
        if (!code && has_up) {
            if (scrob_)
                scrob_->phone_ack(key, (uint32_t)up);
            log->ack(key, (uint32_t)up);
        }
        log_info("funeos: companion %s card seq %u up to %llu, done %llu, %s\n", name, c.seq, (unsigned long long)up,
                 (unsigned long long)done, code ? err_text(code) : "ok");
        if (code)
            p.s->fail(c, code, err_text(code), now);
        else
            p.s->reply(c, LinkWriter(), now);
        return;
    }
    if (code) {
        p.s->fail(c, code, err_text(code), now);
        return;
    }
    if (!card) {
        log_info("funeos: companion PLAYLOG_GET card seq %u, no card\n", c.seq);
        fail_card(p, c, now);
        return;
    }
    bool wifi = scrob_bit(p);
    if (wifi && !key.empty() && !log->newest(key) && (log->done(kCardNone) || log->done_lost(kCardNone)))
        key = kCardNone;
    app_.link_card_read();
    p.card_read = true;
    namespace t = proto::tag::PLAYLOG_GET_reply;
    const size_t fill = (size_t)proto::maxPayload * proto::pageFillPct / 100;
    uint64_t after = c.body.u("after"), count = c.body.has("count") ? c.body.u("count") : UINT64_MAX;
    uint32_t newest = log->newest(key), held = log->held(key);
    uint64_t id = log->sub_id(key);
    LinkWriter w;
    w.u64(t::log, id);
    w.u32(t::newest, newest);
    if (held)
        w.u32(t::held, held);
    if (log->store().has_zone())
        w.i32(t::zoneS, log->store().zone_s());
    size_t used = w.size() + proto::tlvHeaderBytes + 1;
    uint32_t sent = 0, last = (uint32_t)std::min<uint64_t>(after, UINT32_MAX);
    bool more = false;
    log->serve(key, last, [&](const PlayEntry& e) {
        if (sent >= count) {
            more = true;
            return false;
        }
        LinkWriter r;
        link_play_entry_rec(e, r);
        if (log->exposed(e) || (scrob_ && (scrob_->uncertain(id, e.seq) || (!wifi && scrob_->sent_to(id, e.seq)))))
            r.flag(proto::tag::PlayEntry::exposed, true);
        uint8_t to = wifi ? scrob_->sent_to(id, e.seq) : 0;
        if (to)
            r.u8(proto::tag::PlayEntry::sentTo, to);
        size_t n = proto::tlvHeaderBytes + r.size();
        if (sent && used + n > fill) {
            more = true;
            return false;
        }
        used += n;
        w.rec(t::entry, r);
        sent++;
        last = e.seq;
        return true;
    });
    uint32_t items = 0;
    bool lost = false;
    if (wifi) {
        if (const std::deque<ScrobDoneItem>* done = log->done(key)) {
            uint32_t& dtop = p.card_done[id];
            for (const ScrobDoneItem& d : *done) {
                if (more)
                    break;
                namespace sd = proto::tag::ScrobDone;
                LinkWriter r;
                r.u32(sd::seq, d.seq).i64(sd::startS, d.start_s).str(sd::artist, d.artist).str(sd::title, d.title)
                    .u8(sd::sentTo, d.sent_to);
                size_t n = proto::tlvHeaderBytes + r.size();
                if ((sent || items) && used + n > fill) {
                    more = true;
                    break;
                }
                used += n;
                w.rec(t::done, r);
                items++;
                dtop = std::max(dtop, d.seq);
            }
        }
        if (log->done_lost(key)) {
            w.flag(t::doneLost, true);
            p.card_lost.insert(id);
            lost = true;
        }
    }
    std::string in;
    if (key == kCardNone && (sent || items || lost) && app_.link_card_key(in) &&
        (log->newest(in) || (wifi && (log->done(in) || log->done_lost(in)))))
        more = true;
    w.flag(t::more, more);
    if (scrob_ && sent)
        scrob_->served(id, last);
    uint32_t& top = p.card_newest[id];
    top = std::max(top, newest);
    log_info("funeos: companion PLAYLOG_GET card seq %u after %llu: %u entries to %u of %u, %u done\n", c.seq,
             (unsigned long long)after, sent, last, newest, items);
    p.s->reply(c, w, now);
}

uint64_t link_features(bool art, bool writer)
{
    namespace f = proto::feature;
    uint64_t m = 1ull << f::settings | 1ull << f::eq | 1ull << f::library | 1ull << f::queue | 1ull << f::clockAuto |
                 1ull << f::eqPresets | 1ull << f::stateClock | 1ull << f::eqSlots | 1ull << f::eqGraphic |
                 1ull << f::search | 1ull << f::receiver | 1ull << f::playLog | 1ull << f::genres |
                 1ull << f::queueAdd | 1ull << f::eqStages | 1ull << f::liveRows | 1ull << f::trackArtist |
                 1ull << f::libNext | 1ull << f::libDelete | 1ull << f::cardLog | 1ull << f::quickplay |
                 1ull << f::outputKinds | 1ull << f::libSections | 1ull << f::playlistEdit | 1ull << f::trackInfo |
                 1ull << f::artistSongs | 1ull << f::libPages | 1ull << f::nowState | 1ull << f::rowPages |
                 1ull << f::about | 1ull << f::playWhole | 1ull << f::heartState;
    if (FD_NET)
        m |= 1ull << f::scrobWifi;
    if (FD_NET && art)
        m |= 1ull << f::fetchShare;
    if (art)
        m |= 1ull << f::image | 1ull << f::lyrics | 1ull << f::art | 1ull << f::update | 1ull << f::artBlock |
             1ull << f::lyricsGet | 1ull << f::artPick | 1ull << f::imgOrigin | 1ull << f::updSig |
             1ull << f::lyricsOffset | 1ull << f::imgSource | 1ull << f::imgFocusX | 1ull << f::lyricsSyl |
             1ull << f::srcMade | 1ull << f::lyricsExact;
    if (art && board::kCompanionCleared)
        m |= 1ull << f::artId;
    if (!board::image_intake(board::kUpdateKind, writer))
        m &= ~(1ull << f::update | 1ull << f::updSig);
    if (m >> f::update & 1)
        m |= 1ull << f::updWant;
    if (art && board::kImageNotice)
        m |= 1ull << f::updNotice;
    if (books_on())
        m |= 1ull << f::books;
    if (board::kPlayerPkg)
        m |= 1ull << f::playerPkg | 1ull << f::pkgGo;
    if (board::kBtCleared && board::kCompanionCleared)
        m |= 1ull << f::receiverMode;
    return m;
}

uint64_t link_web_features()
{
    namespace f = proto::feature;
    return 1ull << f::settings | 1ull << f::eq | 1ull << f::library | 1ull << f::queue | 1ull << f::art |
           1ull << f::lyrics | 1ull << f::eqPresets | 1ull << f::lyricsGet | 1ull << f::stateClock |
           1ull << f::eqSlots | 1ull << f::eqGraphic | 1ull << f::eqPass | 1ull << f::outputKinds |
           1ull << f::rowConfirm | 1ull << f::search | 1ull << f::lyricsOffset | 1ull << f::genres |
           1ull << f::queueAdd | 1ull << f::eqStages | 1ull << f::liveRows | 1ull << f::libSections |
           1ull << f::trackArtist | 1ull << f::libNext | 1ull << f::libDelete | 1ull << f::quickplay |
           1ull << f::playlistEdit | 1ull << f::trackInfo | 1ull << f::artistSongs | 1ull << f::books |
           1ull << f::web | 1ull << f::cardFiles | 1ull << f::lyricsSyl | 1ull << f::heartState;
}

int link_listen(const std::string& path)
{
    sockaddr_un sa{};
    if (path.size() >= sizeof sa.sun_path)
        return -1;
    sa.sun_family = AF_UNIX;
    memcpy(sa.sun_path, path.c_str(), path.size() + 1);
    unlink(path.c_str());
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd >= 0 && (bind(fd, (sockaddr*)&sa, sizeof sa) != 0 || chmod(path.c_str(), 0600) != 0 || listen(fd, 2) != 0)) {
        close(fd);
        fd = -1;
    }
    return fd;
}

uint64_t link_boot_id(const std::string& counter, const std::string& kernel)
{
    std::vector<uint8_t> raw;
    unsigned long long n = 0;
    if (read_file(counter, raw, 32))
        n = strtoull(std::string(raw.begin(), raw.end()).c_str(), nullptr, 10);
    std::string next = std::to_string(n + 1) + "\n";
    if (!write_atomic(counter, next.data(), next.size(), "", board::kDataMode)) {
        fprintf(stderr, "funeos: link boot id: %s not written, no id for this start\n", counter.c_str());
        return 0;
    }
    std::vector<uint8_t> boot;
    if (!read_file(kernel, boot, 64) || boot.empty()) {
        fprintf(stderr, "funeos: link boot id: no kernel boot id in %s, no id for this start\n", kernel.c_str());
        return 0;
    }
    uint64_t v = hash64(std::string(boot.begin(), boot.end()) + " " + std::to_string(n));
    return v ? v : 1;
}

LinkTime link_time()
{
    LinkTime t;
    t.mono = clock_ms(CLOCK_MONOTONIC);
    t.boot = clock_ms(CLOCK_BOOTTIME);
    return t;
}

bool companion_route(const BtEvent& e, LinkServer& companion, App& app, int64_t now)
{
    if (e.type == BtEvent::Companion) {
        companion.open(e.pcm_fd, e.path, e.value == "refused", now);
        if (e.value == "rebind")
            app.bt_event(e, now);
        return true;
    }
    if (e.type == BtEvent::Rebind) {
        companion.replace(e.path, now);
        app.bt_event(e, now);
        return true;
    }
    if (e.type == BtEvent::CompanionEnd) {
        companion.end(e.path, e.value);
        return true;
    }
    if (e.type == BtEvent::Removed)
        companion.forget(e.path);
    return false;
}

}
